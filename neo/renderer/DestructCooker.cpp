/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "DestructCooker.h"
#include "../idlib/MapFile.h"
#include "../idlib/hashing/FNV64.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

namespace
{

constexpr float DSTR_KG_TO_LB            = 2.20462262f;
constexpr float DSTR_MIN_PIECE_VOLUME_U3 = 0.25f;
constexpr float DSTR_WELD_EPSILON_U      = 0.02f;
constexpr float DSTR_COPLANAR_DOT_MAX    = -0.995f;
constexpr float DSTR_COPLANAR_DIST_MAX   = 0.15f;
constexpr float DSTR_MIN_OVERLAP_AREA_U2 = 0.05f;
constexpr float DSTR_BOX_UV_SCALE        = ( 1.0f / 64.0f );

static std::mutex              g_dstrCacheMutex;
static idList<destructObject_t> g_dstrLoadedObjects;

// Deterministic SplitMix64 PRNG for reproducible Voronoi seed placement.
struct splitMix64_t
{
	uint64_t state;

	explicit splitMix64_t( uint32_t seed ) noexcept
		: state( ( uint64_t )seed * 0x9E3779B97F4A7C15ULL + 0xBF58476D1CE4E5B9ULL )
	{
	}

	uint64_t NextU64() noexcept
	{
		uint64_t z = ( state += 0x9E3779B97F4A7C15ULL );
		z = ( z ^ ( z >> 30 ) ) * 0xBF58476D1CE4E5B9ULL;
		z = ( z ^ ( z >> 27 ) ) * 0x94D049BB133111EBULL;
		return z ^ ( z >> 31 );
	}

	float NextUnitFloat() noexcept
	{
		// 24-bit mantissa in [0, 1)
		return ( float )( NextU64() >> 40 ) * ( 1.0f / 16777216.0f );
	}
};

struct texProjInfo_t
{
	bool    valid = false;
	bool    isValve220 = false;
	idVec4  texVec[2] = { vec4_zero, vec4_zero };
	idVec2i texSize = idVec2i( 32, 32 );
};

struct polyFace_t
{
	idPlane       plane = idPlane( 0.0f, 0.0f, 1.0f, 0.0f ); // Outward normal: interior satisfies plane.Distance(x) <= 0
	idWinding     w;
	idStr         materialName;
	bool          isExterior = true;
	uint16_t      origBrushIdx = 0;
	texProjInfo_t texProj;

	polyFace_t() = default;
	polyFace_t( const polyFace_t& rhs )
		: plane( rhs.plane ), materialName( rhs.materialName ), isExterior( rhs.isExterior ), origBrushIdx( rhs.origBrushIdx ), texProj( rhs.texProj )
	{
		w = rhs.w;
	}
	polyFace_t& operator=( const polyFace_t& rhs )
	{
		if( this != &rhs )
		{
			plane = rhs.plane;
			w = rhs.w;
			materialName = rhs.materialName;
			isExterior = rhs.isExterior;
			origBrushIdx = rhs.origBrushIdx;
			texProj = rhs.texProj;
		}
		return *this;
	}
};

struct convexPoly_t
{
	uint16_t               origBrushIdx = 0;
	int                    authoredSeedIdx = -1;
	idBounds               bounds;
	std::vector<polyFace_t> faces;
};

struct hullFaceBuild_t
{
	idPlane               plane;
	idStr                 materialName;
	bool                  isExterior = true;
	uint16_t              origBrushIdx = 0;
	texProjInfo_t         texProj;
	std::vector<uint16_t> ringVerts; // CCW outward local indices [0 .. hullVerts.size() - 1]
	idVec3                center = vec3_origin;
	float                 area = 0.0f;
};

struct cookedPieceBuild_t
{
	destructPiece_t              piece;
	int                          authoredSeedIdx = -1;
	std::vector<idVec3>          hullVerts;
	std::vector<hullFaceBuild_t> hullFaces;
};

bool AllFiniteF32( const float* v, int count ) noexcept
{
	for( int i = 0; i < count; ++i )
	{
		if( !std::isfinite( v[ i ] ) )
		{
			return false;
		}
	}
	return true;
}

bool IsIgnoredCutFallbackMaterial( const char* matName )
{
	if( matName == NULL || matName[ 0 ] == '\0' )
	{
		return true;
	}
	if( idStr::Icmp( matName, "textures/common/caulk" ) == 0 ||
		idStr::Icmp( matName, "textures/common/nodraw" ) == 0 ||
		idStr::Icmp( matName, "textures/common/nodrawnonsolid" ) == 0 ||
		idStr::Icmp( matName, "textures/common/clip" ) == 0 ||
		idStr::Icmp( matName, "textures/common/playerclip" ) == 0 ||
		idStr::Icmp( matName, "textures/common/weapclip" ) == 0 ||
		idStr::Icmp( matName, "textures/common/monsterclip" ) == 0 ||
		idStr::Icmp( matName, "textures/common/origin" ) == 0 ||
		idStr::Icmp( matName, "textures/common/trigger" ) == 0 ||
		idStr::Icmpn( matName, "textures/editor/", 16 ) == 0 )
	{
		return true;
	}
	if( declManager != NULL )
	{
		const idMaterial* mat = declManager->FindMaterial( matName, false );
		if( mat != NULL && !mat->IsDrawn() )
		{
			return true;
		}
	}
	return false;
}

void ComputeBoxPlanarAxes( const idVec3& normal, idVec3& outU, idVec3& outV )
{
	const float ax = idMath::Fabs( normal.x );
	const float ay = idMath::Fabs( normal.y );
	const float az = idMath::Fabs( normal.z );
	if( az >= ax && az >= ay )
	{
		outU.Set( 1.0f, 0.0f, 0.0f );
		outV.Set( 0.0f, -1.0f, 0.0f );
	}
	else if( ax >= ay && ax >= az )
	{
		outU.Set( 0.0f, 1.0f, 0.0f );
		outV.Set( 0.0f, 0.0f, -1.0f );
	}
	else
	{
		outU.Set( 1.0f, 0.0f, 0.0f );
		outV.Set( 0.0f, 0.0f, -1.0f );
	}
}

idVec2 EvaluateFaceUV( const idVec3& xyz, const idVec3& normal, const texProjInfo_t& proj )
{
	if( proj.valid )
	{
		idVec2 st;
		st.x = ( xyz * proj.texVec[ 0 ].ToVec3() ) + proj.texVec[ 0 ][ 3 ];
		st.y = ( xyz * proj.texVec[ 1 ].ToVec3() ) + proj.texVec[ 1 ][ 3 ];
		if( proj.isValve220 )
		{
			const float sx = ( proj.texSize.x > 0 ) ? ( float )proj.texSize.x : 32.0f;
			const float sy = ( proj.texSize.y > 0 ) ? ( float )proj.texSize.y : 32.0f;
			st.x /= sx;
			st.y /= sy;
		}
		return st;
	}

	idVec3 uAxis, vAxis;
	ComputeBoxPlanarAxes( normal, uAxis, vAxis );
	return idVec2( ( xyz * uAxis ) * DSTR_BOX_UV_SCALE, ( xyz * vAxis ) * DSTR_BOX_UV_SCALE );
}

void RecomputePolyBounds( convexPoly_t& poly )
{
	poly.bounds.Clear();
	for( size_t i = 0; i < poly.faces.size(); ++i )
	{
		const idWinding& w = poly.faces[ i ].w;
		for( int p = 0; p < w.GetNumPoints(); ++p )
		{
			poly.bounds.AddPoint( w[ p ].ToVec3() );
		}
	}
}

bool IsDestructOriginBrush( const idMapBrush* mapBrush )
{
	if( mapBrush == NULL )
	{
		return false;
	}
	for( int s = 0; s < mapBrush->GetNumSides(); ++s )
	{
		const idMapBrushSide* side = mapBrush->GetSide( s );
		if( side == NULL )
		{
			continue;
		}
		const char* matName = side->GetMaterial();
		if( matName != NULL && matName[ 0 ] != '\0' )
		{
			if( idStr::Icmp( matName, "textures/common/origin" ) == 0 ||
				idStr::Icmp( matName, "common/origin" ) == 0 ||
				idStr::FindText( matName, "common/origin", false ) >= 0 )
			{
				return true;
			}
			if( declManager != NULL )
			{
				const idMaterial* mat = declManager->FindMaterial( matName, false );
				if( mat != NULL && ( mat->GetContentFlags() & CONTENTS_ORIGIN ) != 0 )
				{
					return true;
				}
			}
		}
	}
	return false;
}

bool ExtractBrushPolyhedronInternal(
	const idMapBrush* mapBrush,
	uint16_t brushIdx,
	const idVec3& entityOrigin,
	bool allowOriginBrush,
	convexPoly_t& outPoly )
{
	if( mapBrush == NULL || mapBrush->GetNumSides() < 4 )
	{
		return false;
	}
	if( !allowOriginBrush && IsDestructOriginBrush( mapBrush ) )
	{
		return false;
	}

	const int numSides = mapBrush->GetNumSides();
	std::vector<idPlane> planes( ( size_t )numSides );
	std::vector<texProjInfo_t> texProjs( ( size_t )numSides );

	for( int s = 0; s < numSides; ++s )
	{
		const idMapBrushSide* side = mapBrush->GetSide( s );
		idPlane p = side->GetPlane();
		if( p.Normalize() == 0.0f )
		{
			return false;
		}
		// idMapEntity::Parse stores planes relative to side->GetOrigin(); translate into entityOrigin-local space.
		const idVec3 sideOrigin = side->GetOrigin();
		if( sideOrigin != entityOrigin )
		{
			p.TranslateSelf( sideOrigin - entityOrigin );
		}
		planes[ ( size_t )s ] = p;

		texProjInfo_t tp;
		tp.valid = true;
		tp.isValve220 = ( side->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 );
		side->GetTextureVectors( tp.texVec );
		if( tp.isValve220 )
		{
			tp.texSize = side->GetTextureSize();
			if( declManager != NULL )
			{
				const idMaterial* mat = declManager->FindMaterial( side->GetMaterial(), false );
				if( mat != NULL )
				{
					idImage* img = mat->GetEditorImage();
					if( img != NULL && img->GetUploadWidth() > 0 && img->GetUploadHeight() > 0 )
					{
						tp.texSize.x = img->GetUploadWidth();
						tp.texSize.y = img->GetUploadHeight();
					}
				}
			}
			if( tp.texSize.x <= 0 ) { tp.texSize.x = 32; }
			if( tp.texSize.y <= 0 ) { tp.texSize.y = 32; }
		}
		texProjs[ ( size_t )s ] = tp;
	}

	outPoly.origBrushIdx = brushIdx;
	outPoly.faces.clear();
	outPoly.bounds.Clear();

	for( int i = 0; i < numSides; ++i )
	{
		idWinding w( planes[ ( size_t )i ] );
		bool ok = true;
		for( int j = 0; j < numSides; ++j )
		{
			if( i == j )
			{
				continue;
			}
			if( !w.ClipInPlace( -planes[ ( size_t )j ], 0.0f, false ) )
			{
				ok = false;
				break;
			}
		}
		if( !ok || w.GetNumPoints() < 3 )
		{
			continue;
		}
		w.RemoveEqualPoints( 0.01f );
		if( w.GetNumPoints() < 3 || w.GetArea() <= 1e-4f )
		{
			continue;
		}

		polyFace_t face;
		face.plane = planes[ ( size_t )i ];
		face.w = w;
		face.materialName = mapBrush->GetSide( i )->GetMaterial();
		if( face.materialName.IsEmpty() )
		{
			face.materialName = "_default";
		}
		face.isExterior = true;
		face.origBrushIdx = brushIdx;
		face.texProj = texProjs[ ( size_t )i ];
		outPoly.faces.push_back( std::move( face ) );
	}

	if( outPoly.faces.size() < 4 )
	{
		return false;
	}
	RecomputePolyBounds( outPoly );
	return !outPoly.bounds.IsCleared();
}

bool ExtractBrushPolyhedron( const idMapBrush* mapBrush, uint16_t brushIdx, const idVec3& entityOrigin, convexPoly_t& outPoly )
{
	return ExtractBrushPolyhedronInternal( mapBrush, brushIdx, entityOrigin, /*allowOriginBrush=*/false, outPoly );
}

bool BuildBoxPolyhedron( const idBounds& boxBounds, uint16_t brushIdx, const idStr& materialName, convexPoly_t& outPoly )
{
	if( boxBounds.IsCleared() )
	{
		return false;
	}
	const idVec3 size = boxBounds[ 1 ] - boxBounds[ 0 ];
	if( size.x <= 1e-3f || size.y <= 1e-3f || size.z <= 1e-3f )
	{
		return false;
	}

	const idPlane boxPlanes[ 6 ] =
	{
		idPlane(  1.0f,  0.0f,  0.0f, -boxBounds[ 1 ].x ),
		idPlane( -1.0f,  0.0f,  0.0f,  boxBounds[ 0 ].x ),
		idPlane(  0.0f,  1.0f,  0.0f, -boxBounds[ 1 ].y ),
		idPlane(  0.0f, -1.0f,  0.0f,  boxBounds[ 0 ].y ),
		idPlane(  0.0f,  0.0f,  1.0f, -boxBounds[ 1 ].z ),
		idPlane(  0.0f,  0.0f, -1.0f,  boxBounds[ 0 ].z )
	};

	outPoly.origBrushIdx = brushIdx;
	outPoly.faces.clear();
	outPoly.bounds = boxBounds;

	for( int i = 0; i < 6; ++i )
	{
		idWinding w( boxPlanes[ i ] );
		for( int j = 0; j < 6; ++j )
		{
			if( i != j )
			{
				if( !w.ClipInPlace( -boxPlanes[ j ], 0.0f, false ) )
				{
					return false;
				}
			}
		}
		if( w.GetNumPoints() < 3 )
		{
			return false;
		}
		polyFace_t face;
		face.plane = boxPlanes[ i ];
		face.w = w;
		face.materialName = materialName;
		face.isExterior = true;
		face.origBrushIdx = brushIdx;
		face.texProj.valid = false;
		outPoly.faces.push_back( std::move( face ) );
	}
	return true;
}

bool IsPointInsideConvexPoly( const idVec3& pt, const convexPoly_t& poly, float epsilon ) noexcept
{
	if( !poly.bounds.ContainsPoint( pt ) )
	{
		return false;
	}
	for( size_t i = 0; i < poly.faces.size(); ++i )
	{
		if( poly.faces[ i ].plane.Distance( pt ) > epsilon )
		{
			return false;
		}
	}
	return true;
}

bool IsPointInsideAnyPoly( const idVec3& pt, const std::vector<convexPoly_t>& polys, float epsilon ) noexcept
{
	for( size_t i = 0; i < polys.size(); ++i )
	{
		if( IsPointInsideConvexPoly( pt, polys[ i ], epsilon ) )
		{
			return true;
		}
	}
	return false;
}

// Clips poly in-place by half-space bisectorPlane.Distance(x) <= 0.
// Returns false if poly becomes empty (entirely clipped away).
bool ClipPolyhedronByHalfSpace( convexPoly_t& poly, const idPlane& bisectorPlane, const idStr& cutMaterial )
{
	if( !poly.bounds.IsCleared() )
	{
		const int side = poly.bounds.PlaneSide( bisectorPlane, 0.001f );
		if( side == PLANESIDE_BACK )
		{
			return true; // Entire AABB lies in bisectorPlane.Distance(x) < -0.001; untouched.
		}
		if( side == PLANESIDE_FRONT )
		{
			poly.faces.clear();
			return false; // Entire AABB lies in bisectorPlane.Distance(x) > 0.001; clipped away.
		}
	}

	bool anyFront = false; // strictly > 0.001 (outside / clipped away)
	bool anyBack = false;  // strictly < -0.001 (inside / kept)

	for( size_t f = 0; f < poly.faces.size(); ++f )
	{
		const idWinding& w = poly.faces[ f ].w;
		for( int p = 0; p < w.GetNumPoints(); ++p )
		{
			const float d = bisectorPlane.Distance( w[ p ].ToVec3() );
			if( d > 0.001f )
			{
				anyFront = true;
			}
			else if( d < -0.001f )
			{
				anyBack = true;
			}
		}
	}

	if( !anyFront )
	{
		return true; // Entire polyhedron is inside half-space; untouched.
	}
	if( !anyBack )
	{
		poly.faces.clear();
		return false; // Entire polyhedron is clipped away.
	}

	// Build exact cap winding on bisectorPlane by clipping against all existing poly faces.
	// NB-7: Include distance from origin so brushes > 1024u from (0,0,0) always lie inside the base winding.
	const float halfExtent = Max( 1024.0f, poly.bounds.GetCenter().Length() + ( poly.bounds[ 1 ] - poly.bounds[ 0 ] ).Length() * 4.0f );
	idWinding capW;
	capW.BaseForPlane( bisectorPlane, halfExtent );
	for( size_t f = 0; f < poly.faces.size(); ++f )
	{
		if( !capW.ClipInPlace( -poly.faces[ f ].plane, 0.0f, false ) )
		{
			capW.Clear();
			break;
		}
	}
	if( capW.GetNumPoints() >= 3 )
	{
		capW.RemoveEqualPoints( 0.01f );
	}

	// Clip all existing faces against -bisectorPlane (keeping bisectorPlane.Distance(x) <= 0).
	const idPlane keepPlane = -bisectorPlane;
	std::vector<polyFace_t> keptFaces;
	keptFaces.reserve( poly.faces.size() + 1 );

	for( size_t f = 0; f < poly.faces.size(); ++f )
	{
		polyFace_t& face = poly.faces[ f ];
		if( !face.w.ClipInPlace( keepPlane, 0.0f, false ) )
		{
			continue;
		}
		face.w.RemoveEqualPoints( 0.01f );
		if( face.w.GetNumPoints() < 3 || face.w.GetArea() <= 1e-4f )
		{
			continue;
		}
		keptFaces.push_back( std::move( face ) );
	}

	if( capW.GetNumPoints() >= 3 && capW.GetArea() > 1e-4f )
	{
		polyFace_t capFace;
		capFace.plane = bisectorPlane;
		capFace.w = capW;
		capFace.materialName = cutMaterial;
		capFace.isExterior = false;
		capFace.origBrushIdx = poly.origBrushIdx;
		capFace.texProj.valid = false;
		keptFaces.push_back( std::move( capFace ) );
	}

	poly.faces = std::move( keptFaces );
	if( poly.faces.size() < 4 )
	{
		poly.faces.clear();
		return false;
	}
	RecomputePolyBounds( poly );
	return !poly.bounds.IsCleared();
}

void GenerateVoronoiSeeds(
	const std::vector<convexPoly_t>& polys,
	int targetCount,
	uint32_t fractureSeed,
	std::vector<idVec3>& outSeeds )
{
	outSeeds.clear();
	if( polys.empty() || targetCount <= 0 )
	{
		return;
	}

	idBounds unionBounds;
	unionBounds.Clear();
	for( size_t i = 0; i < polys.size(); ++i )
	{
		unionBounds.AddBounds( polys[ i ].bounds );
	}
	const idVec3 bSize = unionBounds[ 1 ] - unionBounds[ 0 ];

	if( targetCount == 1 )
	{
		outSeeds.push_back( unionBounds.GetCenter() );
		return;
	}

	// Aspect-ratio-aware 3D grid subdivisions so thin walls split across their broad dimensions.
	int dims[ 3 ] = { 1, 1, 1 };
	while( dims[ 0 ] * dims[ 1 ] * dims[ 2 ] < targetCount )
	{
		int bestAxis = 0;
		float bestSpacing = -1.0f;
		for( int a = 0; a < 3; ++a )
		{
			const float spacing = Max( bSize[ a ], 1e-3f ) / ( float )dims[ a ];
			if( spacing > bestSpacing )
			{
				bestSpacing = spacing;
				bestAxis = a;
			}
		}
		dims[ bestAxis ]++;
	}

	const int totalCells = dims[ 0 ] * dims[ 1 ] * dims[ 2 ];
	std::vector<int> cellOrder( ( size_t )totalCells );
	for( int i = 0; i < totalCells; ++i )
	{
		cellOrder[ ( size_t )i ] = i;
	}

	splitMix64_t rng( fractureSeed );
	for( int i = totalCells - 1; i > 0; --i )
	{
		const int j = ( int )( rng.NextU64() % ( uint64_t )( i + 1 ) );
		std::swap( cellOrder[ ( size_t )i ], cellOrder[ ( size_t )j ] );
	}

	const idVec3 cellStep(
		bSize.x / ( float )dims[ 0 ],
		bSize.y / ( float )dims[ 1 ],
		bSize.z / ( float )dims[ 2 ] );

	outSeeds.reserve( ( size_t )targetCount );
	for( int k = 0; k < targetCount; ++k )
	{
		const int cellIdx = cellOrder[ ( size_t )k ];
		const int ix = cellIdx % dims[ 0 ];
		const int iy = ( cellIdx / dims[ 0 ] ) % dims[ 1 ];
		const int iz = cellIdx / ( dims[ 0 ] * dims[ 1 ] );

		const idVec3 jMin(
			unionBounds[ 0 ].x + ( ( float )ix + 0.15f ) * cellStep.x,
			unionBounds[ 0 ].y + ( ( float )iy + 0.15f ) * cellStep.y,
			unionBounds[ 0 ].z + ( ( float )iz + 0.15f ) * cellStep.z );
		const idVec3 candidate(
			jMin.x + rng.NextUnitFloat() * 0.70f * cellStep.x,
			jMin.y + rng.NextUnitFloat() * 0.70f * cellStep.y,
			jMin.z + rng.NextUnitFloat() * 0.70f * cellStep.z );

		if( IsPointInsideAnyPoly( candidate, polys, 0.05f ) )
		{
			outSeeds.push_back( candidate );
			continue;
		}

		// Rejection-sample inside one of the input brushes so hollow vessels/L-shapes get valid interior seeds.
		bool found = false;
		const size_t startBrush = ( size_t )( k % ( int )polys.size() );
		for( size_t attempt = 0; attempt < 24 && !found; ++attempt )
		{
			const convexPoly_t& bp = polys[ ( startBrush + attempt ) % polys.size() ];
			const idVec3 bs = bp.bounds[ 1 ] - bp.bounds[ 0 ];
			const idVec3 p(
				bp.bounds[ 0 ].x + ( 0.1f + 0.8f * rng.NextUnitFloat() ) * bs.x,
				bp.bounds[ 0 ].y + ( 0.1f + 0.8f * rng.NextUnitFloat() ) * bs.y,
				bp.bounds[ 0 ].z + ( 0.1f + 0.8f * rng.NextUnitFloat() ) * bs.z );
			if( IsPointInsideConvexPoly( p, bp, 0.05f ) )
			{
				outSeeds.push_back( p );
				found = true;
			}
		}
		if( !found )
		{
			const convexPoly_t& bp = polys[ startBrush ];
			const idVec3 bs = bp.bounds[ 1 ] - bp.bounds[ 0 ];
			outSeeds.push_back( bp.bounds.GetCenter() + idVec3(
				( rng.NextUnitFloat() - 0.5f ) * 0.2f * bs.x,
				( rng.NextUnitFloat() - 0.5f ) * 0.2f * bs.y,
				( rng.NextUnitFloat() - 0.5f ) * 0.2f * bs.z ) );
		}
	}

	// Ensure no two seeds coincide so bisector planes always have non-zero direction.
	for( size_t i = 0; i < outSeeds.size(); ++i )
	{
		for( size_t j = 0; j < i; ++j )
		{
			if( ( outSeeds[ i ] - outSeeds[ j ] ).LengthSqr() < 0.04f )
			{
				outSeeds[ i ] += idVec3(
					( rng.NextUnitFloat() - 0.5f ) * 0.5f,
					( rng.NextUnitFloat() - 0.5f ) * 0.5f,
					( rng.NextUnitFloat() - 0.5f ) * 0.5f );
			}
		}
	}
}

uint16_t AddWeldedVertex( std::vector<idVec3>& verts, const idVec3& p, float eps )
{
	const float epsSqr = eps * eps;
	for( size_t i = 0; i < verts.size(); ++i )
	{
		if( ( verts[ i ] - p ).LengthSqr() <= epsSqr )
		{
			return ( uint16_t )i;
		}
	}
	verts.push_back( p );
	return ( uint16_t )( verts.size() - 1 );
}

bool BuildHullWithWeldEpsilon( const convexPoly_t& poly, float weldEps, cookedPieceBuild_t& outBuild )
{
	outBuild.hullVerts.clear();
	outBuild.hullFaces.clear();

	std::vector<idVec3> rawVerts;
	std::vector<hullFaceBuild_t> rawFaces;
	rawFaces.reserve( poly.faces.size() );

	for( size_t f = 0; f < poly.faces.size(); ++f )
	{
		const polyFace_t& src = poly.faces[ f ];
		idWinding cleanW;
		cleanW = src.w;
		cleanW.RemoveColinearPoints( src.plane.Normal(), 0.01f );
		if( cleanW.GetNumPoints() < 3 )
		{
			continue;
		}

		// idWinding points are CW when viewed from +normal; reverse to CCW outward for hullFaceVerts.
		std::vector<uint16_t> ring;
		ring.reserve( ( size_t )cleanW.GetNumPoints() );
		for( int p = cleanW.GetNumPoints() - 1; p >= 0; --p )
		{
			const uint16_t vIdx = AddWeldedVertex( rawVerts, cleanW[ p ].ToVec3(), weldEps );
			if( ring.empty() || ring.back() != vIdx )
			{
				ring.push_back( vIdx );
			}
		}
		if( ring.size() >= 2 && ring.front() == ring.back() )
		{
			ring.pop_back();
		}
		if( ring.size() < 3 )
		{
			continue;
		}

		hullFaceBuild_t hf;
		hf.plane = src.plane;
		hf.materialName = src.materialName;
		hf.isExterior = src.isExterior;
		hf.origBrushIdx = src.origBrushIdx;
		hf.texProj = src.texProj;
		hf.ringVerts = std::move( ring );
		rawFaces.push_back( std::move( hf ) );
	}

	if( rawFaces.size() < 4 || rawVerts.size() < 4 )
	{
		return false;
	}

	// Compact unreferenced vertices and remap ring indices.
	std::vector<int> remap( rawVerts.size(), -1 );
	for( size_t f = 0; f < rawFaces.size(); ++f )
	{
		for( size_t k = 0; k < rawFaces[ f ].ringVerts.size(); ++k )
		{
			const uint16_t idx = rawFaces[ f ].ringVerts[ k ];
			if( remap[ idx ] < 0 )
			{
				remap[ idx ] = ( int )outBuild.hullVerts.size();
				outBuild.hullVerts.push_back( rawVerts[ idx ] );
			}
		}
	}
	for( size_t f = 0; f < rawFaces.size(); ++f )
	{
		for( size_t k = 0; k < rawFaces[ f ].ringVerts.size(); ++k )
		{
			rawFaces[ f ].ringVerts[ k ] = ( uint16_t )remap[ rawFaces[ f ].ringVerts[ k ] ];
		}
	}

	outBuild.hullFaces = std::move( rawFaces );
	return outBuild.hullVerts.size() >= 4 && outBuild.hullFaces.size() >= 4;
}

uint32_t CountHullUniqueEdges( const std::vector<hullFaceBuild_t>& faces )
{
	std::vector<uint32_t> keys;
	keys.reserve( faces.size() * 4u );
	for( size_t f = 0; f < faces.size(); ++f )
	{
		const std::vector<uint16_t>& ring = faces[ f ].ringVerts;
		const size_t n = ring.size();
		for( size_t k = 0; k < n; ++k )
		{
			const uint16_t a = ring[ k ];
			const uint16_t b = ring[ ( k + 1u ) % n ];
			const uint16_t lo = ( a < b ) ? a : b;
			const uint16_t hi = ( a < b ) ? b : a;
			keys.push_back( ( uint32_t( lo ) << 16 ) | uint32_t( hi ) );
		}
	}
	std::sort( keys.begin(), keys.end() );
	keys.erase( std::unique( keys.begin(), keys.end() ), keys.end() );
	return ( uint32_t )keys.size();
}

bool IsValidClosedManifoldHull( const cookedPieceBuild_t& build, uint32_t& outUniqueEdges )
{
	outUniqueEdges = 0u;
	if( build.hullVerts.size() < 4 || build.hullFaces.size() < 4 )
	{
		return false;
	}
	struct dirEdge_t
	{
		uint16_t lo;
		uint16_t hi;
		uint8_t dir; // 0 = lo->hi, 1 = hi->lo
	};
	std::vector<dirEdge_t> edges;
	edges.reserve( build.hullFaces.size() * 4u );
	std::vector<uint8_t> vertUsed( build.hullVerts.size(), 0u );

	for( size_t f = 0; f < build.hullFaces.size(); ++f )
	{
		const std::vector<uint16_t>& ring = build.hullFaces[ f ].ringVerts;
		const size_t n = ring.size();
		if( n < 3 || n > 16 )
		{
			return false;
		}
		for( size_t k = 0; k < n; ++k )
		{
			const uint16_t a = ring[ k ];
			const uint16_t b = ring[ ( k + 1u ) % n ];
			if( a >= build.hullVerts.size() || b >= build.hullVerts.size() || a == b )
			{
				return false;
			}
			for( size_t m = k + 1u; m < n; ++m )
			{
				if( ring[ m ] == a )
				{
					return false; // repeated vertex in single face ring
				}
			}
			vertUsed[ a ] = 1u;
			vertUsed[ b ] = 1u;
			const uint16_t lo = ( a < b ) ? a : b;
			const uint16_t hi = ( a < b ) ? b : a;
			const uint8_t dir = ( a < b ) ? 0u : 1u;
			edges.push_back( { lo, hi, dir } );
		}
	}
	for( size_t v = 0; v < vertUsed.size(); ++v )
	{
		if( !vertUsed[ v ] )
		{
			return false;
		}
	}
	std::sort( edges.begin(), edges.end(), []( const dirEdge_t& x, const dirEdge_t& y )
	{
		if( x.lo != y.lo ) return x.lo < y.lo;
		if( x.hi != y.hi ) return x.hi < y.hi;
		return x.dir < y.dir;
	} );
	if( ( edges.size() & 1u ) != 0u )
	{
		return false;
	}
	for( size_t i = 0; i < edges.size(); i += 2u )
	{
		if( edges[ i ].lo != edges[ i + 1u ].lo ||
			edges[ i ].hi != edges[ i + 1u ].hi ||
			edges[ i ].dir != 0u ||
			edges[ i + 1u ].dir != 1u )
		{
			return false;
		}
		if( i >= 2u && edges[ i ].lo == edges[ i - 2u ].lo && edges[ i ].hi == edges[ i - 2u ].hi )
		{
			return false;
		}
	}
	outUniqueEdges = ( uint32_t )( edges.size() / 2u );
	const int euler = ( int )build.hullVerts.size() - ( int )outUniqueEdges + ( int )build.hullFaces.size();
	return euler == 2;
}

bool HullWithinTraceLimits( const cookedPieceBuild_t& build )
{
	uint32_t uniqueEdges = 0u;
	return build.hullVerts.size() >= 4 && build.hullVerts.size() <= DSTR_MAX_HULL_VERTS &&
		   build.hullFaces.size() >= 4 && build.hullFaces.size() <= DSTR_MAX_HULL_PLANES &&
		   IsValidClosedManifoldHull( build, uniqueEdges ) &&
		   uniqueEdges <= DSTR_MAX_HULL_EDGES;
}

bool RebuildPolyDroppingFace( const convexPoly_t& src, size_t dropFaceIdx, convexPoly_t& outPoly )
{
	if( src.faces.size() <= 4 )
	{
		return false;
	}
	// NB-7: Keep base winding enclosing src regardless of distance from world origin, and test unbounded vertices relative to localHalfExtent.
	const float localHalfExtent = Max( 2048.0f, ( src.bounds[ 1 ] - src.bounds[ 0 ] ).Length() * 8.0f );
	const float clipHalfExtent = src.bounds.GetCenter().Length() + localHalfExtent;
	outPoly.origBrushIdx = src.origBrushIdx;
	outPoly.authoredSeedIdx = src.authoredSeedIdx;
	outPoly.faces.clear();
	outPoly.faces.reserve( src.faces.size() - 1u );

	for( size_t i = 0; i < src.faces.size(); ++i )
	{
		if( i == dropFaceIdx )
		{
			continue;
		}
		idWinding w;
		w.BaseForPlane( src.faces[ i ].plane, clipHalfExtent );
		bool ok = true;
		for( size_t j = 0; j < src.faces.size(); ++j )
		{
			if( j == i || j == dropFaceIdx )
			{
				continue;
			}
			if( !w.ClipInPlace( -src.faces[ j ].plane, 0.0f, false ) )
			{
				ok = false;
				break;
			}
		}
		if( !ok || w.GetNumPoints() < 3 )
		{
			continue;
		}
		// Reject unbounded polygons (vertices still sitting on the base winding boundary).
		for( int p = 0; p < w.GetNumPoints(); ++p )
		{
			if( ( w[ p ].ToVec3() - src.bounds.GetCenter() ).Length() > localHalfExtent * 0.5f )
			{
				return false;
			}
		}
		w.RemoveEqualPoints( 0.01f );
		if( w.GetNumPoints() < 3 || w.GetArea() <= 1e-4f )
		{
			continue;
		}
		polyFace_t nf = src.faces[ i ];
		nf.w = w;
		outPoly.faces.push_back( std::move( nf ) );
	}
	if( outPoly.faces.size() < 4 )
	{
		return false;
	}
	RecomputePolyBounds( outPoly );
	return !outPoly.bounds.IsCleared();
}

bool FinalizePiecePhysicsAndHull( const convexPoly_t& poly, float defaultDensityLbPerU3, cookedPieceBuild_t& outBuild )
{
	outBuild.authoredSeedIdx = poly.authoredSeedIdx;
	// Keep vertex weld strictly within SJ_TraceShape::BrushCorners's 0.01 u convex front tolerance;
	// cells exceeding trace limits must drop half-space planes via RebuildPolyDroppingFace rather than warping faces.
	static const float kEpsSteps[] = { 0.002f, 0.005f, 0.008f };
	bool built = false;
	for( size_t s = 0; s < sizeof( kEpsSteps ) / sizeof( kEpsSteps[ 0 ] ); ++s )
	{
		if( BuildHullWithWeldEpsilon( poly, kEpsSteps[ s ], outBuild ) && HullWithinTraceLimits( outBuild ) )
		{
			built = true;
			break;
		}
	}

	// Iteratively drop the smallest-area clipping plane when a Voronoi cell exceeds
	// idTraceModel / sjTraceInput_t limits (<= 12 faces, <= 32 verts, <= 32 edges).
	if( !built )
	{
		convexPoly_t simplified = poly;
		for( int iter = 0; iter < 64 && !built && simplified.faces.size() > 4; ++iter )
		{
			std::vector<size_t> order( simplified.faces.size() );
			for( size_t f = 0; f < simplified.faces.size(); ++f )
			{
				order[ f ] = f;
			}
			std::sort( order.begin(), order.end(), [&]( size_t a, size_t b )
			{
				const polyFace_t& fa = simplified.faces[ a ];
				const polyFace_t& fb = simplified.faces[ b ];
				if( fa.isExterior != fb.isExterior )
				{
					return !fa.isExterior; // prefer dropping interior cut slivers before exterior walls
				}
				return fa.w.GetArea() < fb.w.GetArea();
			} );

			bool dropped = false;
			for( size_t k = 0; k < order.size(); ++k )
			{
				convexPoly_t nextPoly;
				if( RebuildPolyDroppingFace( simplified, order[ k ], nextPoly ) )
				{
					simplified = std::move( nextPoly );
					dropped = true;
					break;
				}
			}
			if( !dropped )
			{
				break;
			}
			for( size_t s = 0; s < sizeof( kEpsSteps ) / sizeof( kEpsSteps[ 0 ] ); ++s )
			{
				if( BuildHullWithWeldEpsilon( simplified, kEpsSteps[ s ], outBuild ) && HullWithinTraceLimits( outBuild ) )
				{
					built = true;
					break;
				}
			}
		}
	}

	if( !built )
	{
		common->Warning( "DestructCooker: piece hull exceeded trace limits (verts=%zu, faces=%zu, edges=%u); using coarse box fallback",
			outBuild.hullVerts.size(), outBuild.hullFaces.size(), CountHullUniqueEdges( outBuild.hullFaces ) );
		convexPoly_t boxPoly;
		if( poly.bounds.IsCleared() || !BuildBoxPolyhedron( poly.bounds, poly.origBrushIdx, poly.faces.empty() ? idStr( "_default" ) : poly.faces[ 0 ].materialName, boxPoly ) )
		{
			return false;
		}
		if( !BuildHullWithWeldEpsilon( boxPoly, DSTR_WELD_EPSILON_U, outBuild ) )
		{
			return false;
		}
	}

	// Interior reference point + piece bounds.
	idVec3 interiorPt = vec3_origin;
	outBuild.piece.boundsLocal.Clear();
	for( size_t i = 0; i < outBuild.hullVerts.size(); ++i )
	{
		interiorPt += outBuild.hullVerts[ i ];
		outBuild.piece.boundsLocal.AddPoint( outBuild.hullVerts[ i ] );
	}
	interiorPt /= ( float )outBuild.hullVerts.size();

	// Verify outward face normals and CCW outward face ring winding.
	for( size_t f = 0; f < outBuild.hullFaces.size(); ++f )
	{
		hullFaceBuild_t& hf = outBuild.hullFaces[ f ];
		idVec3 faceCenter = vec3_origin;
		for( size_t k = 0; k < hf.ringVerts.size(); ++k )
		{
			faceCenter += outBuild.hullVerts[ hf.ringVerts[ k ] ];
		}
		faceCenter /= ( float )hf.ringVerts.size();
		hf.center = faceCenter;

		if( hf.plane.Normal() * ( faceCenter - interiorPt ) < 0.0f )
		{
			hf.plane = -hf.plane;
		}
		hf.plane.Normalize();

		idVec3 areaVec = vec3_origin;
		const idVec3& v0 = outBuild.hullVerts[ hf.ringVerts[ 0 ] ];
		for( size_t k = 1; k + 1 < hf.ringVerts.size(); ++k )
		{
			const idVec3& v1 = outBuild.hullVerts[ hf.ringVerts[ k ] ];
			const idVec3& v2 = outBuild.hullVerts[ hf.ringVerts[ k + 1 ] ];
			areaVec += ( v1 - v0 ).Cross( v2 - v0 );
		}
		if( areaVec * hf.plane.Normal() < 0.0f )
		{
			std::reverse( hf.ringVerts.begin(), hf.ringVerts.end() );
			hf.area = areaVec.Length() * 0.5f;
		}
		else
		{
			hf.area = areaVec.Length() * 0.5f;
		}

		// Guarantee (v1 - v0).Cross(v2 - v0) * plane.Normal() > 0 on first triangle.
		if( hf.ringVerts.size() >= 3 )
		{
			const idVec3& a = outBuild.hullVerts[ hf.ringVerts[ 0 ] ];
			const idVec3& b = outBuild.hullVerts[ hf.ringVerts[ 1 ] ];
			const idVec3& c = outBuild.hullVerts[ hf.ringVerts[ 2 ] ];
			if( ( b - a ).Cross( c - a ) * hf.plane.Normal() <= 0.0f )
			{
				// Rotate ring to a non-collinear corner if numerical precision put vertex 0..2 collinear.
				for( size_t rot = 1; rot < hf.ringVerts.size(); ++rot )
				{
					const idVec3& ra = outBuild.hullVerts[ hf.ringVerts[ rot ] ];
					const idVec3& rb = outBuild.hullVerts[ hf.ringVerts[ ( rot + 1 ) % hf.ringVerts.size() ] ];
					const idVec3& rc = outBuild.hullVerts[ hf.ringVerts[ ( rot + 2 ) % hf.ringVerts.size() ] ];
					if( ( rb - ra ).Cross( rc - ra ) * hf.plane.Normal() > 0.0f )
					{
						std::rotate( hf.ringVerts.begin(), hf.ringVerts.begin() + ( ptrdiff_t )rot, hf.ringVerts.end() );
						break;
					}
				}
			}
		}
	}

	// Tetrahedral volume & COM in double precision.
	double totalVol = 0.0;
	double comAcc[ 3 ] = { 0.0, 0.0, 0.0 };
	for( size_t f = 0; f < outBuild.hullFaces.size(); ++f )
	{
		const hullFaceBuild_t& hf = outBuild.hullFaces[ f ];
		const idVec3& v0 = outBuild.hullVerts[ hf.ringVerts[ 0 ] ];
		for( size_t k = 1; k + 1 < hf.ringVerts.size(); ++k )
		{
			const idVec3& v1 = outBuild.hullVerts[ hf.ringVerts[ k ] ];
			const idVec3& v2 = outBuild.hullVerts[ hf.ringVerts[ k + 1 ] ];
			const idVec3 e0 = v0 - interiorPt;
			const idVec3 e1 = v1 - interiorPt;
			const idVec3 e2 = v2 - interiorPt;
			const double tetVol = ( double )( e0 * ( e1.Cross( e2 ) ) ) / 6.0;
			if( tetVol <= 0.0 )
			{
				continue;
			}
			totalVol += tetVol;
			const idVec3 tetCen = ( interiorPt + v0 + v1 + v2 ) * 0.25f;
			comAcc[ 0 ] += tetVol * ( double )tetCen.x;
			comAcc[ 1 ] += tetVol * ( double )tetCen.y;
			comAcc[ 2 ] += tetVol * ( double )tetCen.z;
		}
	}

	if( totalVol < ( double )DSTR_MIN_PIECE_VOLUME_U3 )
	{
		return false;
	}

	const idVec3 comLocal(
		( float )( comAcc[ 0 ] / totalVol ),
		( float )( comAcc[ 1 ] / totalVol ),
		( float )( comAcc[ 2 ] / totalVol ) );

	// Unit-density covariance about comLocal via exact tetrahedral integration (Tonon 2004).
	double cxx = 0.0, cyy = 0.0, czz = 0.0, cxy = 0.0, cxz = 0.0, cyz = 0.0;
	for( size_t f = 0; f < outBuild.hullFaces.size(); ++f )
	{
		const hullFaceBuild_t& hf = outBuild.hullFaces[ f ];
		const idVec3& v0 = outBuild.hullVerts[ hf.ringVerts[ 0 ] ];
		for( size_t k = 1; k + 1 < hf.ringVerts.size(); ++k )
		{
			const idVec3& v1 = outBuild.hullVerts[ hf.ringVerts[ k ] ];
			const idVec3& v2 = outBuild.hullVerts[ hf.ringVerts[ k + 1 ] ];
			const idVec3 p0 = interiorPt - comLocal;
			const idVec3 p1 = v0 - comLocal;
			const idVec3 p2 = v1 - comLocal;
			const idVec3 p3 = v2 - comLocal;
			const double tetVol = ( double )( ( v0 - interiorPt ) * ( ( v1 - interiorPt ).Cross( v2 - interiorPt ) ) ) / 6.0;
			if( tetVol <= 0.0 )
			{
				continue;
			}

			const double x[ 4 ] = { p0.x, p1.x, p2.x, p3.x };
			const double y[ 4 ] = { p0.y, p1.y, p2.y, p3.y };
			const double z[ 4 ] = { p0.z, p1.z, p2.z, p3.z };

			const double wDiag = tetVol / 10.0;
			const double wOff  = tetVol / 20.0;

			auto sumDiag = []( const double a[ 4 ] ) -> double
			{
				return a[ 0 ] * a[ 0 ] + a[ 1 ] * a[ 1 ] + a[ 2 ] * a[ 2 ] + a[ 3 ] * a[ 3 ] +
					   a[ 0 ] * a[ 1 ] + a[ 0 ] * a[ 2 ] + a[ 0 ] * a[ 3 ] +
					   a[ 1 ] * a[ 2 ] + a[ 1 ] * a[ 3 ] + a[ 2 ] * a[ 3 ];
			};
			auto sumCross = []( const double a[ 4 ], const double b[ 4 ] ) -> double
			{
				return 2.0 * ( a[ 0 ] * b[ 0 ] + a[ 1 ] * b[ 1 ] + a[ 2 ] * b[ 2 ] + a[ 3 ] * b[ 3 ] ) +
					   a[ 0 ] * ( b[ 1 ] + b[ 2 ] + b[ 3 ] ) +
					   a[ 1 ] * ( b[ 0 ] + b[ 2 ] + b[ 3 ] ) +
					   a[ 2 ] * ( b[ 0 ] + b[ 1 ] + b[ 3 ] ) +
					   a[ 3 ] * ( b[ 0 ] + b[ 1 ] + b[ 2 ] );
			};

			cxx += wDiag * sumDiag( x );
			cyy += wDiag * sumDiag( y );
			czz += wDiag * sumDiag( z );
			cxy += wOff  * sumCross( x, y );
			cxz += wOff  * sumCross( x, z );
			cyz += wOff  * sumCross( y, z );
		}
	}

	outBuild.piece.volumeU3 = ( float )totalVol;
	outBuild.piece.comLocal = comLocal;
	outBuild.piece.massLb = Max( 0.05f, ( float )totalVol * defaultDensityLbPerU3 );

	const double density = ( double )outBuild.piece.massLb / totalVol;
	const float minDiag = Max( 1e-3f, 1e-3f * outBuild.piece.massLb );
	const float ixx = Max( minDiag, ( float )( density * ( cyy + czz ) ) );
	const float iyy = Max( minDiag, ( float )( density * ( cxx + czz ) ) );
	const float izz = Max( minDiag, ( float )( density * ( cxx + cyy ) ) );
	const float ixy = ( float )( -density * cxy );
	const float ixz = ( float )( -density * cxz );
	const float iyz = ( float )( -density * cyz );

	outBuild.piece.inertiaLocal[ 0 ].Set( ixx, ixy, ixz );
	outBuild.piece.inertiaLocal[ 1 ].Set( ixy, iyy, iyz );
	outBuild.piece.inertiaLocal[ 2 ].Set( ixz, iyz, izz );
	return true;
}

void RecomputePieceInertiaForMass( destructPiece_t& piece, float newMassLb )
{
	const float oldMass = ( piece.massLb > 1e-6f ) ? piece.massLb : 1.0f;
	const float scale = Max( 0.01f, newMassLb ) / oldMass;
	piece.massLb = Max( 0.01f, newMassLb );
	for( int r = 0; r < 3; ++r )
	{
		for( int c = 0; c < 3; ++c )
		{
			piece.inertiaLocal[ r ][ c ] *= scale;
		}
	}
	const float minDiag = Max( 1e-3f, 1e-3f * piece.massLb );
	for( int d = 0; d < 3; ++d )
	{
		if( piece.inertiaLocal[ d ][ d ] < minDiag )
		{
			piece.inertiaLocal[ d ][ d ] = minDiag;
		}
	}
}

// 2D convex polygon signed area and Sutherland-Hodgman intersection for coplanar face adjacency.
float Poly2DArea( const std::vector<idVec2>& poly )
{
	if( poly.size() < 3 )
	{
		return 0.0f;
	}
	double area2 = 0.0;
	for( size_t i = 0; i < poly.size(); ++i )
	{
		const idVec2& a = poly[ i ];
		const idVec2& b = poly[ ( i + 1 ) % poly.size() ];
		area2 += ( double )a.x * ( double )b.y - ( double )a.y * ( double )b.x;
	}
	return ( float )( 0.5 * std::fabs( area2 ) );
}

void EnsureCCW2D( std::vector<idVec2>& poly )
{
	if( poly.size() < 3 )
	{
		return;
	}
	double area2 = 0.0;
	for( size_t i = 0; i < poly.size(); ++i )
	{
		const idVec2& a = poly[ i ];
		const idVec2& b = poly[ ( i + 1 ) % poly.size() ];
		area2 += ( double )a.x * ( double )b.y - ( double )a.y * ( double )b.x;
	}
	if( area2 < 0.0 )
	{
		std::reverse( poly.begin(), poly.end() );
	}
}

float ComputeCoplanarOverlapArea2D(
	const cookedPieceBuild_t& pieceA, const hullFaceBuild_t& faceA,
	const cookedPieceBuild_t& pieceB, const hullFaceBuild_t& faceB )
{
	idVec3 uAxis, vAxis;
	faceA.plane.Normal().NormalVectors( uAxis, vAxis );
	const idVec3 origin = faceA.center;

	std::vector<idVec2> polyA;
	polyA.reserve( faceA.ringVerts.size() );
	for( size_t i = 0; i < faceA.ringVerts.size(); ++i )
	{
		const idVec3 d = pieceA.hullVerts[ faceA.ringVerts[ i ] ] - origin;
		polyA.push_back( idVec2( d * uAxis, d * vAxis ) );
	}
	EnsureCCW2D( polyA );

	std::vector<idVec2> polyB;
	polyB.reserve( faceB.ringVerts.size() );
	for( size_t i = 0; i < faceB.ringVerts.size(); ++i )
	{
		const idVec3 d = pieceB.hullVerts[ faceB.ringVerts[ i ] ] - origin;
		polyB.push_back( idVec2( d * uAxis, d * vAxis ) );
	}
	EnsureCCW2D( polyB );

	if( polyA.size() < 3 || polyB.size() < 3 )
	{
		return 0.0f;
	}

	std::vector<idVec2> clipped = std::move( polyA );
	std::vector<idVec2> next;

	for( size_t e = 0; e < polyB.size() && clipped.size() >= 3; ++e )
	{
		const idVec2& p0 = polyB[ e ];
		const idVec2& p1 = polyB[ ( e + 1 ) % polyB.size() ];
		const idVec2 edge = p1 - p0;

		auto isInside = [&]( const idVec2& q ) -> float
		{
			return edge.x * ( q.y - p0.y ) - edge.y * ( q.x - p0.x );
		};

		next.clear();
		for( size_t i = 0; i < clipped.size(); ++i )
		{
			const idVec2& cur = clipped[ i ];
			const idVec2& nxt = clipped[ ( i + 1 ) % clipped.size() ];
			const float dCur = isInside( cur );
			const float dNxt = isInside( nxt );
			const bool inCur = ( dCur >= -1e-4f );
			const bool inNxt = ( dNxt >= -1e-4f );

			if( inCur && inNxt )
			{
				next.push_back( nxt );
			}
			else if( inCur && !inNxt )
			{
				const float denom = dCur - dNxt;
				if( idMath::Fabs( denom ) > 1e-8f )
				{
					const float t = dCur / denom;
					next.push_back( cur + ( nxt - cur ) * t );
				}
			}
			else if( !inCur && inNxt )
			{
				const float denom = dCur - dNxt;
				if( idMath::Fabs( denom ) > 1e-8f )
				{
					const float t = dCur / denom;
					next.push_back( cur + ( nxt - cur ) * t );
				}
				next.push_back( nxt );
			}
		}
		clipped.swap( next );
	}

	return Poly2DArea( clipped );
}

void ComputeFaceTangentFrame(
	const idVec3& normal,
	const std::vector<idDrawVert>& faceVerts,
	const std::vector<uint32_t>& localTriIndices,
	idVec3& outTangent,
	idVec3& outBitangent )
{
	bool got = false;
	for( size_t t = 0; t + 2 < localTriIndices.size(); t += 3 )
	{
		const idDrawVert& a = faceVerts[ localTriIndices[ t + 0 ] ];
		const idDrawVert& b = faceVerts[ localTriIndices[ t + 1 ] ];
		const idDrawVert& c = faceVerts[ localTriIndices[ t + 2 ] ];
		const idVec2 aST = a.GetTexCoord();
		const idVec2 bST = b.GetTexCoord();
		const idVec2 cST = c.GetTexCoord();

		const idVec3 d0 = b.xyz - a.xyz;
		const idVec3 d1 = c.xyz - a.xyz;
		const float ds0 = bST.x - aST.x;
		const float dt0 = bST.y - aST.y;
		const float ds1 = cST.x - aST.x;
		const float dt1 = cST.y - aST.y;
		const float area = ds0 * dt1 - dt0 * ds1;
		if( std::fabs( area ) < 1e-12f )
		{
			continue;
		}
		const float sign = ( area < 0.0f ) ? -1.0f : 1.0f;
		idVec3 tang = ( d0 * dt1 - d1 * dt0 ) * sign;
		idVec3 bitang = ( d1 * ds0 - d0 * ds1 ) * sign;

		tang -= normal * ( tang * normal );
		bitang -= normal * ( bitang * normal );
		if( tang.Normalize() > 1e-6f && bitang.Normalize() > 1e-6f )
		{
			outTangent = tang;
			outBitangent = bitang;
			got = true;
			break;
		}
	}

	if( !got )
	{
		normal.NormalVectors( outTangent, outBitangent );
	}
}

void EmitCookedDestructObject(
	const idDict& spawnArgs,
	int mapEntityOrdinal,
	uint64_t sourceHash64,
	const idVec3& entityOrigin,
	const idList<idBounds>* worldAnchorBounds,
	const idStr& cutMatName,
	std::vector<cookedPieceBuild_t>& builds,
	destructObject_t& outObj )
{
	outObj = destructObject_t{};
	outObj.name = spawnArgs.GetString( "name", "" );
	outObj.mapEntityOrdinal = mapEntityOrdinal;
	outObj.sourceHash64 = sourceHash64;
	outObj.entityOrigin = entityOrigin;

	const char* breakModeStr = spawnArgs.GetString( "break_mode", "all" );
	outObj.breakMode = ( idStr::Icmp( breakModeStr, "supported" ) == 0 ) ? DSTR_BREAK_SUPPORTED : DSTR_BREAK_ALL;
	outObj.fractureSeed = ( uint32_t )Max( 0, spawnArgs.GetInt( "fracture_seed", "1" ) );
	outObj.health = Max( 1, spawnArgs.GetInt( "health", "40" ) );
	outObj.minDamage = Max( 0, spawnArgs.GetInt( "min_damage", "10" ) );
	outObj.chunkHealth = Max( 1, spawnArgs.GetInt( "chunk_health", "40" ) );
	outObj.chunkDecay = Max( 0.0f, spawnArgs.GetFloat( "chunk_decay", "0" ) );
	outObj.lightVolumeU3 = Max( 0.0f, spawnArgs.GetFloat( "light_volume_u3", "512" ) );

	if( spawnArgs.FindKey( "friction" ) != NULL )
	{
		const float fr = spawnArgs.GetFloat( "friction", "-1" );
		if( fr >= 0.0f )
		{
			outObj.frictionStatic = fr;
			outObj.frictionKinetic = fr;
		}
	}
	if( spawnArgs.FindKey( "friction_static" ) != NULL )
	{
		outObj.frictionStatic = spawnArgs.GetFloat( "friction_static", "-1" );
	}
	if( spawnArgs.FindKey( "friction_kinetic" ) != NULL )
	{
		outObj.frictionKinetic = spawnArgs.GetFloat( "friction_kinetic", "-1" );
	}

	outObj.cutMaterial = cutMatName;
	outObj.physicsMaterial = spawnArgs.GetString( "physics_material", "" );
	outObj.fixedMask[ 0 ] = 0ull;
	outObj.fixedMask[ 1 ] = 0ull;
	outObj.localBounds.Clear();

	for( size_t i = 0; i < builds.size(); ++i )
	{
		builds[ i ].piece.id = ( uint16_t )i;
		outObj.localBounds.AddBounds( builds[ i ].piece.boundsLocal );
	}
	outObj.pieceCount = ( uint16_t )builds.size();

	double totalVolumeU3 = 0.0;
	for( size_t i = 0; i < builds.size(); ++i )
	{
		totalVolumeU3 += ( double )builds[ i ].piece.volumeU3;
	}

	// Total mass distribution + pNNN_mass_kg / pNNN_mass overrides.
	// When mass and mass_kg are omitted, derive total mass from totalVolumeU3 and material density
	// so masonry/concrete/glass chunks sink in water (default 1.8x water) rather than floating.
	float totalMassLb = 0.0f;
	if( spawnArgs.FindKey( "mass" ) != NULL )
	{
		const float m = spawnArgs.GetFloat( "mass", "0" );
		if( m > 0.0f )
		{
			totalMassLb = m;
		}
	}
	else if( spawnArgs.FindKey( "mass_kg" ) != NULL )
	{
		const float kg = spawnArgs.GetFloat( "mass_kg", "0" );
		if( kg > 0.0f )
		{
			totalMassLb = kg * DSTR_KG_TO_LB;
		}
	}
	if( !( totalMassLb > 0.0f ) )
	{
		float relDensity = 1.8f;
		if( spawnArgs.FindKey( "density" ) != NULL )
		{
			const float d = spawnArgs.GetFloat( "density", "1.8" );
			if( d > 0.0f )
			{
				relDensity = d;
			}
		}
		else
		{
			auto classifyMat = []( const char* mat ) -> float
			{
				if( mat == NULL || mat[ 0 ] == '\0' )
				{
					return -1.0f;
				}
				if( idStr::FindText( mat, "glass", false ) >= 0 || idStr::FindText( mat, "window", false ) >= 0 )
				{
					return 2.4f;
				}
				if( idStr::FindText( mat, "wood", false ) >= 0 || idStr::FindText( mat, "plank", false ) >= 0 ||
					idStr::FindText( mat, "crate", false ) >= 0 || idStr::FindText( mat, "timber", false ) >= 0 )
				{
					return 0.65f;
				}
				return -1.0f;
			};
			float detected = classifyMat( outObj.physicsMaterial.c_str() );
			if( detected < 0.0f )
			{
				detected = classifyMat( cutMatName.c_str() );
			}
			if( detected < 0.0f )
			{
				for( size_t i = 0; i < builds.size() && detected < 0.0f; ++i )
				{
					for( size_t f = 0; f < builds[ i ].hullFaces.size() && detected < 0.0f; ++f )
					{
						if( builds[ i ].hullFaces[ f ].isExterior )
						{
							detected = classifyMat( builds[ i ].hullFaces[ f ].materialName.c_str() );
						}
					}
				}
			}
			if( detected > 0.0f )
			{
				relDensity = detected;
			}
		}
		constexpr float WATER_LB_PER_U3 = 0.0361273f;
		totalMassLb = Max( 2.0f, ( float )totalVolumeU3 * relDensity * WATER_LB_PER_U3 );
	}

	double nonExplicitVolU3 = 0.0;
	double explicitMassSumLb = 0.0;
	std::vector<float> explicitMassLb( builds.size(), -1.0f );

	for( size_t i = 0; i < builds.size(); ++i )
	{
		const int propIdx = ( builds[ i ].authoredSeedIdx >= 0 ) ? builds[ i ].authoredSeedIdx : ( int )i;
		const idStr keyKg = va( "p%03d_mass_kg", propIdx );
		const idStr keyLb = va( "p%03d_mass", propIdx );
		float mLb = -1.0f;
		if( spawnArgs.FindKey( keyKg.c_str() ) != NULL )
		{
			const float kg = spawnArgs.GetFloat( keyKg.c_str(), "0" );
			if( kg > 0.0f )
			{
				mLb = kg * DSTR_KG_TO_LB;
			}
		}
		else if( spawnArgs.FindKey( keyLb.c_str() ) != NULL )
		{
			const float lb = spawnArgs.GetFloat( keyLb.c_str(), "0" );
			if( lb > 0.0f )
			{
				mLb = lb;
			}
		}
		if( mLb > 0.0f )
		{
			explicitMassLb[ i ] = mLb;
			explicitMassSumLb += ( double )mLb;
		}
		else
		{
			nonExplicitVolU3 += ( double )builds[ i ].piece.volumeU3;
		}
	}

	const float defaultDensity = ( totalVolumeU3 > 1e-6 ) ? ( float )( ( double )totalMassLb / totalVolumeU3 ) : 0.01f;
	const double remMassLb = ( double )totalMassLb - explicitMassSumLb;
	const float nonExplicitDensity = ( nonExplicitVolU3 > 1e-6 && remMassLb > 0.05 )
		? ( float )( remMassLb / nonExplicitVolU3 )
		: defaultDensity;

	const bool fluidSeal = spawnArgs.GetBool( "fluid_seal", "1" );
	const idStr anchorSidesStr = spawnArgs.GetString( "anchor_sides", "" );

	bool anchorNone = false;
	bool anchorBottom = false;
	bool anchorTop = false;
	bool anchorXEnds = false;
	bool anchorYEnds = false;
	if( !anchorSidesStr.IsEmpty() )
	{
		idLexer lex( anchorSidesStr.c_str(), anchorSidesStr.Length(), "anchor_sides", LEXFL_NOERRORS );
		idToken tok;
		while( lex.ReadToken( &tok ) )
		{
			if( tok == "," )
			{
				continue;
			}
			if( tok.Icmp( "none" ) == 0 )        { anchorNone = true; }
			else if( tok.Icmp( "bottom" ) == 0 ) { anchorBottom = true; }
			else if( tok.Icmp( "top" ) == 0 )    { anchorTop = true; }
			else if( tok.Icmp( "sides" ) == 0 )  { anchorXEnds = true; anchorYEnds = true; }
			else if( tok.Icmp( "x_ends" ) == 0 ) { anchorXEnds = true; }
			else if( tok.Icmp( "y_ends" ) == 0 ) { anchorYEnds = true; }
		}
	}

	const bool isDynamicVessel = spawnArgs.GetBool( "dynamic_vessel", "0" );
	bool anyExplicitOrWorldFixed = false;

	for( size_t i = 0; i < builds.size(); ++i )
	{
		destructPiece_t& pc = builds[ i ].piece;
		const int propIdx = ( builds[ i ].authoredSeedIdx >= 0 ) ? builds[ i ].authoredSeedIdx : ( int )i;
		const float targetMassLb = ( explicitMassLb[ i ] > 0.0f )
			? explicitMassLb[ i ]
			: Max( 0.05f, pc.volumeU3 * nonExplicitDensity );
		RecomputePieceInertiaForMass( pc, targetMassLb );

		pc.flags = 0u;
		if( explicitMassLb[ i ] > 0.0f )
		{
			pc.flags |= DSTR_PIECE_FLAG_EXPLICIT_MASS;
		}
		if( fluidSeal )
		{
			pc.flags |= DSTR_PIECE_FLAG_FLUID_SEAL;
		}

		// Light debris classification (overridable via pNNN_class).
		const idStr classKey = va( "p%03d_class", propIdx );
		const char* classVal = spawnArgs.GetString( classKey.c_str(), "" );
		if( idStr::Icmp( classVal, "debris" ) == 0 )
		{
			pc.flags |= DSTR_PIECE_FLAG_LIGHT_DEBRIS;
		}
		else if( idStr::Icmp( classVal, "chunk" ) != 0 && pc.volumeU3 < outObj.lightVolumeU3 )
		{
			pc.flags |= DSTR_PIECE_FLAG_LIGHT_DEBRIS;
		}

		// Health overrides.
		const idStr healthKey = va( "p%03d_health", propIdx );
		const idStr chunkHealthKey = va( "p%03d_chunk_health", propIdx );
		pc.structuralHealth = ( spawnArgs.FindKey( healthKey.c_str() ) != NULL )
			? Max( 1, spawnArgs.GetInt( healthKey.c_str(), "40" ) )
			: outObj.health;
		pc.chunkHealth = ( spawnArgs.FindKey( chunkHealthKey.c_str() ) != NULL )
			? Max( 1, spawnArgs.GetInt( chunkHealthKey.c_str(), "40" ) )
			: outObj.chunkHealth;

		// Fixed anchor detection: pNNN_support, pNNN_fixed, worldAnchorBounds, anchor_sides.
		bool fixed = false;
		const idStr supportKey = va( "p%03d_support", propIdx );
		const idStr fixedKey = va( "p%03d_fixed", propIdx );
		if( idStr::Icmp( spawnArgs.GetString( supportKey.c_str(), "" ), "fixed" ) == 0 ||
			spawnArgs.GetBool( fixedKey.c_str(), "0" ) )
		{
			fixed = true;
			anyExplicitOrWorldFixed = true;
		}
		if( !fixed && !anchorNone && !isDynamicVessel && worldAnchorBounds != NULL && worldAnchorBounds->Num() > 0 )
		{
			idBounds worldBox = pc.boundsLocal;
			worldBox.TranslateSelf( outObj.entityOrigin );
			worldBox.ExpandSelf( 0.25f );
			for( int wb = 0; wb < worldAnchorBounds->Num(); ++wb )
			{
				if( ( *worldAnchorBounds )[ wb ].IntersectsBounds( worldBox ) )
				{
					fixed = true;
					anyExplicitOrWorldFixed = true;
					break;
				}
			}
		}
		if( !fixed && !anchorNone && !anchorSidesStr.IsEmpty() )
		{
			if( anchorBottom && pc.boundsLocal[ 0 ].z <= outObj.localBounds[ 0 ].z + 0.5f ) { fixed = true; }
			if( anchorTop    && pc.boundsLocal[ 1 ].z >= outObj.localBounds[ 1 ].z - 0.5f ) { fixed = true; }
			if( anchorXEnds  && ( pc.boundsLocal[ 0 ].x <= outObj.localBounds[ 0 ].x + 0.5f ||
								  pc.boundsLocal[ 1 ].x >= outObj.localBounds[ 1 ].x - 0.5f ) ) { fixed = true; }
			if( anchorYEnds  && ( pc.boundsLocal[ 0 ].y <= outObj.localBounds[ 0 ].y + 0.5f ||
								  pc.boundsLocal[ 1 ].y >= outObj.localBounds[ 1 ].y - 0.5f ) ) { fixed = true; }
		}
		if( fixed )
		{
			pc.flags |= DSTR_PIECE_FLAG_FIXED;
			outObj.fixedMask[ i >> 6 ] |= ( 1ull << ( i & 63 ) );
		}
	}

	// Supported mode default: anchor bottom base when no pNNN_support / worldAnchorBounds / anchor_sides anchored anything.
	if( outObj.breakMode == DSTR_BREAK_SUPPORTED && !anchorNone && !isDynamicVessel && anchorSidesStr.IsEmpty() && !anyExplicitOrWorldFixed )
	{
		for( size_t i = 0; i < builds.size(); ++i )
		{
			destructPiece_t& pc = builds[ i ].piece;
			if( pc.boundsLocal[ 0 ].z <= outObj.localBounds[ 0 ].z + 0.5f )
			{
				pc.flags |= DSTR_PIECE_FLAG_FIXED;
				outObj.fixedMask[ i >> 6 ] |= ( 1ull << ( i & 63 ) );
			}
		}
	}

	// Match opposing coplanar cut/seam faces across pieces to populate neighbourPiece & adjMask[2].
	struct faceMatch_t
	{
		uint16_t neighbour = DSTR_NEIGHBOUR_EXTERIOR;
		float    bestOverlap = 0.0f;
	};
	std::vector<std::vector<faceMatch_t>> faceMatches( builds.size() );
	for( size_t i = 0; i < builds.size(); ++i )
	{
		faceMatches[ i ].resize( builds[ i ].hullFaces.size() );
	}

	for( size_t i = 0; i < builds.size(); ++i )
	{
		for( size_t j = i + 1; j < builds.size(); ++j )
		{
			idBounds eb = builds[ i ].piece.boundsLocal;
			eb.ExpandSelf( 0.35f );
			if( !eb.IntersectsBounds( builds[ j ].piece.boundsLocal ) )
			{
				continue;
			}

			for( size_t fa = 0; fa < builds[ i ].hullFaces.size(); ++fa )
			{
				const hullFaceBuild_t& fA = builds[ i ].hullFaces[ fa ];
				for( size_t fb = 0; fb < builds[ j ].hullFaces.size(); ++fb )
				{
					const hullFaceBuild_t& fB = builds[ j ].hullFaces[ fb ];
					// Match interior cut faces, or seam faces between distinct input brushes.
					if( fA.isExterior && fB.isExterior && fA.origBrushIdx == fB.origBrushIdx )
					{
						continue;
					}
					if( ( fA.plane.Normal() * fB.plane.Normal() ) >= DSTR_COPLANAR_DOT_MAX )
					{
						continue;
					}
					if( idMath::Fabs( fA.plane.Distance( fB.center ) ) > DSTR_COPLANAR_DIST_MAX ||
						idMath::Fabs( fB.plane.Distance( fA.center ) ) > DSTR_COPLANAR_DIST_MAX )
					{
						continue;
					}
					const float overlap = ComputeCoplanarOverlapArea2D( builds[ i ], fA, builds[ j ], fB );
					if( overlap > DSTR_MIN_OVERLAP_AREA_U2 )
					{
						builds[ i ].piece.adjMask[ j >> 6 ] |= ( 1ull << ( j & 63 ) );
						builds[ j ].piece.adjMask[ i >> 6 ] |= ( 1ull << ( i & 63 ) );
						if( !fA.isExterior && overlap > faceMatches[ i ][ fa ].bestOverlap )
						{
							faceMatches[ i ][ fa ].bestOverlap = overlap;
							faceMatches[ i ][ fa ].neighbour = ( uint16_t )j;
						}
						if( !fB.isExterior && overlap > faceMatches[ j ][ fb ].bestOverlap )
						{
							faceMatches[ j ][ fb ].bestOverlap = overlap;
							faceMatches[ j ][ fb ].neighbour = ( uint16_t )i;
						}
					}
				}
			}
		}
	}

	// Emit flat arrays: pieces, hullVerts, hullFaces, hullFaceVerts, ranges, verts, indexes.
	outObj.pieces.SetNum( ( int )builds.size() );
	for( size_t i = 0; i < builds.size(); ++i )
	{
		cookedPieceBuild_t& b = builds[ i ];
		destructPiece_t& dst = outObj.pieces[ ( int )i ];
		dst = b.piece;

		dst.firstHullVert = ( uint32_t )outObj.hullVerts.Num();
		dst.numHullVerts  = ( uint32_t )b.hullVerts.size();
		for( size_t v = 0; v < b.hullVerts.size(); ++v )
		{
			outObj.hullVerts.Append( b.hullVerts[ v ] );
		}

		dst.firstHullFace = ( uint32_t )outObj.hullFaces.Num();
		dst.numHullFaces  = ( uint32_t )b.hullFaces.size();
		dst.firstRange    = ( uint32_t )outObj.ranges.Num();
		dst.numRanges     = 0u;

		for( size_t f = 0; f < b.hullFaces.size(); ++f )
		{
			const hullFaceBuild_t& hf = b.hullFaces[ f ];

			destructHullFace_t dhf;
			dhf.plane = hf.plane;
			dhf.firstRingVert = ( uint32_t )outObj.hullFaceVerts.Num();
			dhf.numRingVerts  = ( uint32_t )hf.ringVerts.size();
			for( size_t k = 0; k < hf.ringVerts.size(); ++k )
			{
				outObj.hullFaceVerts.Append( hf.ringVerts[ k ] );
			}
			outObj.hullFaces.Append( dhf );

			// Visual range for this face (CW outward indexes for Doom 3 CT_FRONT_SIDED).
			const uint32_t firstVert = ( uint32_t )outObj.verts.Num();
			const uint32_t numVerts  = ( uint32_t )hf.ringVerts.size();
			const uint32_t firstIdx  = ( uint32_t )outObj.indexes.Num();

			std::vector<idDrawVert> faceVerts( numVerts );
			for( uint32_t k = 0; k < numVerts; ++k )
			{
				idDrawVert& dv = faceVerts[ k ];
				dv.Clear();
				dv.xyz = b.hullVerts[ hf.ringVerts[ k ] ];
				const idVec2 st = EvaluateFaceUV( dv.xyz, hf.plane.Normal(), hf.texProj );
				dv.SetTexCoord( st );
				dv.SetNormal( hf.plane.Normal() );
				dv.SetColor( 0xFFFFFFFFu );
			}

			// hf.ringVerts is CCW outward; (0, k+1, k) is CW outward matching Doom 3 / R_DeriveNormalsAndTangents.
			std::vector<uint32_t> localTris;
			localTris.reserve( ( size_t )( numVerts - 2u ) * 3u );
			for( uint32_t k = 1u; k + 1u < numVerts; ++k )
			{
				localTris.push_back( 0u );
				localTris.push_back( k + 1u );
				localTris.push_back( k );
			}

			idVec3 tangent, bitangent;
			ComputeFaceTangentFrame( hf.plane.Normal(), faceVerts, localTris, tangent, bitangent );
			for( uint32_t k = 0; k < numVerts; ++k )
			{
				faceVerts[ k ].SetTangent( tangent );
				faceVerts[ k ].SetBiTangent( bitangent );
				outObj.verts.Append( faceVerts[ k ] );
			}
			for( size_t k = 0; k < localTris.size(); ++k )
			{
				outObj.indexes.Append( ( triIndex_t )( firstVert + localTris[ k ] ) );
			}

			destructRange_t range;
			range.materialName   = hf.materialName;
			range.ownerPiece     = ( uint16_t )i;
			range.neighbourPiece = hf.isExterior ? DSTR_NEIGHBOUR_EXTERIOR : faceMatches[ i ][ f ].neighbour;
			range.firstVert      = firstVert;
			range.numVerts       = numVerts;
			range.firstIndex     = firstIdx;
			range.numIndexes     = ( uint32_t )localTris.size();
			range.plane          = hf.plane;
			range.area           = hf.area;
			outObj.ranges.Append( range );
			dst.numRanges++;
		}
	}
}

double ComputeConvexPolyVolume( const convexPoly_t& poly ) noexcept
{
	if( poly.faces.size() < 4 )
	{
		return 0.0;
	}
	idVec3 interior = vec3_origin;
	int vertCount = 0;
	for( size_t f = 0; f < poly.faces.size(); ++f )
	{
		const idWinding& w = poly.faces[ f ].w;
		for( int p = 0; p < w.GetNumPoints(); ++p )
		{
			interior += w[ p ].ToVec3();
			vertCount++;
		}
	}
	if( vertCount <= 0 )
	{
		return 0.0;
	}
	interior /= ( float )vertCount;

	double totalVol = 0.0;
	for( size_t f = 0; f < poly.faces.size(); ++f )
	{
		const idWinding& w = poly.faces[ f ].w;
		if( w.GetNumPoints() < 3 )
		{
			continue;
		}
		// idWinding is CW viewed from +normal; reverse triangle orientation for positive outward signed tetrahedron volume.
		const idVec3 v0 = w[ 0 ].ToVec3();
		for( int p = 1; p + 1 < w.GetNumPoints(); ++p )
		{
			const idVec3 e0 = v0 - interior;
			const idVec3 e1 = w[ p + 1 ].ToVec3() - interior;
			const idVec3 e2 = w[ p ].ToVec3() - interior;
			const double tetVol = ( double )( e0 * ( e1.Cross( e2 ) ) ) / 6.0;
			if( tetVol > 0.0 )
			{
				totalVol += tetVol;
			}
		}
	}
	if( totalVol <= 1e-6 && !poly.bounds.IsCleared() )
	{
		const idVec3 sz = poly.bounds[ 1 ] - poly.bounds[ 0 ];
		totalVol = ( double )Max( 0.0f, sz.x ) * ( double )Max( 0.0f, sz.y ) * ( double )Max( 0.0f, sz.z );
	}
	return totalVol;
}

void ClipPolyListAgainstSeeds(
	const std::vector<convexPoly_t>& polys,
	const std::vector<idVec3>& seeds,
	const idStr& cutMatName,
	bool tagAuthoredSeedIndex,
	std::vector<convexPoly_t>& outCells )
{
	for( size_t i = 0; i < seeds.size(); ++i )
	{
		for( size_t b = 0; b < polys.size(); ++b )
		{
			convexPoly_t cell = polys[ b ];
			cell.authoredSeedIdx = tagAuthoredSeedIndex ? ( int )i : -1;
			bool alive = true;
			for( size_t j = 0; j < seeds.size() && alive; ++j )
			{
				if( i == j )
				{
					continue;
				}
				idVec3 dir = seeds[ j ] - seeds[ i ];
				if( dir.Normalize() <= 1e-5f )
				{
					continue;
				}
				const idVec3 mid = 0.5f * ( seeds[ i ] + seeds[ j ] );
				const idPlane bisector( dir, dir * mid );
				alive = ClipPolyhedronByHalfSpace( cell, bisector, cutMatName );
			}
			if( alive )
			{
				outCells.push_back( std::move( cell ) );
			}
		}
	}
}

bool CookPolyListWithVoronoi(
	const idDict& spawnArgs,
	int mapEntityOrdinal,
	uint64_t sourceHash64,
	const idVec3& entityOrigin,
	const idList<idBounds>* worldAnchorBounds,
	const std::vector<convexPoly_t>& inputPolys,
	const idStr& cutMatName,
	destructObject_t& outObj,
	idStr& outError )
{
	if( inputPolys.empty() )
	{
		outError = "no valid convex brushes";
		return false;
	}

	// Collect authored pNNN_inside seeds if present.
	std::vector<idVec3> authoredSeeds;
	if( spawnArgs.FindKey( "p000_inside" ) != NULL )
	{
		for( int idx = 0; idx < ( int )DSTR_MAX_PIECES; ++idx )
		{
			const idStr key = va( "p%03d_inside", idx );
			if( spawnArgs.FindKey( key.c_str() ) == NULL )
			{
				break;
			}
			authoredSeeds.push_back( spawnArgs.GetVector( key.c_str(), "0 0 0" ) );
		}
		const idStr overflowKey = va( "p%03d_inside", ( int )DSTR_MAX_PIECES );
		if( spawnArgs.FindKey( overflowKey.c_str() ) != NULL )
		{
			common->Warning( "DestructCooker: '%s' exceeds %u authored seeds; truncating",
				spawnArgs.GetString( "name", "" ), DSTR_MAX_PIECES );
		}
	}

	const bool useVoronoi = spawnArgs.GetBool( "voronoi", "1" );
	const uint32_t fractureSeed = ( uint32_t )Max( 0, spawnArgs.GetInt( "fracture_seed", "1" ) );

	std::vector<convexPoly_t> cellPolys;
	if( !authoredSeeds.empty() )
	{
		ClipPolyListAgainstSeeds( inputPolys, authoredSeeds, cutMatName, true, cellPolys );
	}
	else if( !useVoronoi && inputPolys.size() > 1 )
	{
		if( inputPolys.size() > DSTR_MAX_PIECES )
		{
			common->Warning( "DestructCooker: '%s' has %zu brushes (> %u limit); truncating",
				spawnArgs.GetString( "name", "" ), inputPolys.size(), DSTR_MAX_PIECES );
		}
		for( size_t b = 0; b < inputPolys.size() && cellPolys.size() < DSTR_MAX_PIECES; ++b )
		{
			cellPolys.push_back( inputPolys[ b ] );
		}
	}
	else
	{
		const int pieceCount = idMath::ClampInt( 1, ( int )DSTR_MAX_PIECES, spawnArgs.GetInt( "piece_count", "12" ) );
		if( pieceCount == 1 || ( inputPolys.size() > 1 && ( int )inputPolys.size() >= pieceCount ) )
		{
			if( inputPolys.size() > DSTR_MAX_PIECES )
			{
				common->Warning( "DestructCooker: '%s' has %zu brushes (> %u limit); truncating",
					spawnArgs.GetString( "name", "" ), inputPolys.size(), DSTR_MAX_PIECES );
			}
			for( size_t b = 0; b < inputPolys.size() && cellPolys.size() < DSTR_MAX_PIECES; ++b )
			{
				cellPolys.push_back( inputPolys[ b ] );
			}
		}
		else if( inputPolys.size() == 1 )
		{
			std::vector<idVec3> seeds;
			GenerateVoronoiSeeds( inputPolys, pieceCount, fractureSeed, seeds );
			ClipPolyListAgainstSeeds( inputPolys, seeds, cutMatName, false, cellPolys );
		}
		else
		{
			// Multi-brush Voronoi partitioning (C1-MINOR-5): allocate piece_count seeds proportionally
			// by brush volume (k_b >= 1 per brush) and fracture each brush solely against its own seeds
			// so sum(k_b) <= piece_count <= DSTR_MAX_PIECES with zero dropped wall pieces.
			const int numBrushes = ( int )inputPolys.size();
			std::vector<int> counts( ( size_t )numBrushes, 1 );
			std::vector<double> vols( ( size_t )numBrushes, 0.0 );
			double totalVol = 0.0;
			for( int b = 0; b < numBrushes; ++b )
			{
				vols[ ( size_t )b ] = Max( 1e-3, ComputeConvexPolyVolume( inputPolys[ ( size_t )b ] ) );
				totalVol += vols[ ( size_t )b ];
			}

			const int remaining = pieceCount - numBrushes;
			if( remaining > 0 && totalVol > 0.0 )
			{
				std::vector<double> frac( ( size_t )numBrushes, 0.0 );
				std::vector<int> order( ( size_t )numBrushes );
				int assignedExtra = 0;
				for( int b = 0; b < numBrushes; ++b )
				{
					const double share = ( double )remaining * ( vols[ ( size_t )b ] / totalVol );
					const int extra = ( int )std::floor( share );
					counts[ ( size_t )b ] += extra;
					frac[ ( size_t )b ] = share - ( double )extra;
					order[ ( size_t )b ] = b;
					assignedExtra += extra;
				}
				const int leftover = remaining - assignedExtra;
				std::sort( order.begin(), order.end(), [&]( int a, int b )
				{
					if( frac[ ( size_t )a ] != frac[ ( size_t )b ] )
					{
						return frac[ ( size_t )a ] > frac[ ( size_t )b ];
					}
					return a < b;
				} );
				for( int i = 0; i < leftover && i < numBrushes; ++i )
				{
					counts[ ( size_t )order[ ( size_t )i ] ]++;
				}
			}

			std::vector<convexPoly_t> singleBrush( 1 );
			std::vector<idVec3> brushSeeds;
			for( int b = 0; b < numBrushes; ++b )
			{
				const int kb = counts[ ( size_t )b ];
				if( kb <= 1 )
				{
					cellPolys.push_back( inputPolys[ ( size_t )b ] );
					continue;
				}
				singleBrush[ 0 ] = inputPolys[ ( size_t )b ];
				const uint32_t brushRngSeed = fractureSeed ^ ( ( uint32_t )( b + 1 ) * 0x9E3779B9u );
				GenerateVoronoiSeeds( singleBrush, kb, brushRngSeed, brushSeeds );
				ClipPolyListAgainstSeeds( singleBrush, brushSeeds, cutMatName, false, cellPolys );
			}
		}
	}

	// Build physical pieces & hulls, discarding degenerate slivers.
	std::vector<cookedPieceBuild_t> builds;
	builds.reserve( cellPolys.size() );
	for( size_t c = 0; c < cellPolys.size(); ++c )
	{
		cookedPieceBuild_t b;
		if( FinalizePiecePhysicsAndHull( cellPolys[ c ], 0.01f, b ) )
		{
			builds.push_back( std::move( b ) );
		}
	}

	if( builds.empty() )
	{
		outError = "all fracture cells degenerated (volume < 0.25 u^3)";
		return false;
	}

	if( builds.size() > DSTR_MAX_PIECES )
	{
		common->Warning( "DestructCooker: '%s' produced %zu pieces (> %u limit); keeping largest",
			spawnArgs.GetString( "name", "" ), builds.size(), DSTR_MAX_PIECES );
		std::sort( builds.begin(), builds.end(), []( const cookedPieceBuild_t& a, const cookedPieceBuild_t& b )
		{
			return a.piece.volumeU3 > b.piece.volumeU3;
		} );
		builds.resize( DSTR_MAX_PIECES );
	}

	EmitCookedDestructObject(
		spawnArgs, mapEntityOrdinal, sourceHash64, entityOrigin, worldAnchorBounds,
		cutMatName, builds, outObj );

	const size_t maxVerts = ( std::min )( ( size_t )65535u, ( size_t )std::numeric_limits<triIndex_t>::max() );
	if( ( size_t )outObj.verts.Num() > maxVerts )
	{
		outError.Format( "destruct object vertex count %d exceeds 16-bit triIndex_t limit (%u)",
						 outObj.verts.Num(), ( unsigned int )maxVerts );
		outObj = destructObject_t{};
		return false;
	}

	return true;
}

idStr ResolveDefaultCutMaterial( const idDict& spawnArgs, const std::vector<convexPoly_t>& polys )
{
	const char* explicitCut = spawnArgs.GetString( "cut_material", "" );
	if( explicitCut != NULL && explicitCut[ 0 ] != '\0' )
	{
		return idStr( explicitCut );
	}
	for( size_t p = 0; p < polys.size(); ++p )
	{
		for( size_t f = 0; f < polys[ p ].faces.size(); ++f )
		{
			const idStr& mat = polys[ p ].faces[ f ].materialName;
			if( !IsIgnoredCutFallbackMaterial( mat.c_str() ) )
			{
				return mat;
			}
		}
	}
	return idStr( "_default" );
}

void WriteU16( std::vector<uint8_t>& buf, uint16_t v )
{
	const uint8_t b[ 2 ] = { ( uint8_t )( v & 0xFFu ), ( uint8_t )( ( v >> 8 ) & 0xFFu ) };
	buf.insert( buf.end(), b, b + 2 );
}

void WriteU32( std::vector<uint8_t>& buf, uint32_t v )
{
	const uint8_t b[ 4 ] =
	{
		( uint8_t )( v & 0xFFu ),
		( uint8_t )( ( v >> 8 ) & 0xFFu ),
		( uint8_t )( ( v >> 16 ) & 0xFFu ),
		( uint8_t )( ( v >> 24 ) & 0xFFu )
	};
	buf.insert( buf.end(), b, b + 4 );
}

void WriteI32( std::vector<uint8_t>& buf, int32_t v )
{
	WriteU32( buf, ( uint32_t )v );
}

void WriteU64( std::vector<uint8_t>& buf, uint64_t v )
{
	const uint8_t b[ 8 ] =
	{
		( uint8_t )( v & 0xFFu ),
		( uint8_t )( ( v >> 8 ) & 0xFFu ),
		( uint8_t )( ( v >> 16 ) & 0xFFu ),
		( uint8_t )( ( v >> 24 ) & 0xFFu ),
		( uint8_t )( ( v >> 32 ) & 0xFFu ),
		( uint8_t )( ( v >> 40 ) & 0xFFu ),
		( uint8_t )( ( v >> 48 ) & 0xFFu ),
		( uint8_t )( ( v >> 56 ) & 0xFFu )
	};
	buf.insert( buf.end(), b, b + 8 );
}

void WriteF32( std::vector<uint8_t>& buf, float v )
{
	uint32_t bits = 0u;
	std::memcpy( &bits, &v, sizeof( bits ) );
	WriteU32( buf, bits );
}

void WriteStr( std::vector<uint8_t>& buf, const idStr& s )
{
	const uint32_t len = ( uint32_t )s.Length();
	WriteU32( buf, len );
	if( len > 0u )
	{
		const uint8_t* p = reinterpret_cast<const uint8_t*>( s.c_str() );
		buf.insert( buf.end(), p, p + len );
	}
}

bool ReadStr( ubcSpanReader_t& r, idStr& outStr, idStr& outError, const char* fieldName )
{
	uint32_t len = 0u;
	if( !r.ReadU32( len ) || len > 65536u )
	{
		outError.Format( "invalid string length for '%s'", fieldName );
		return false;
	}
	if( len == 0u )
	{
		outStr.Clear();
		return true;
	}
	const uint8_t* ptr = r.View( len );
	if( ptr == NULL )
	{
		outError.Format( "truncated string '%s'", fieldName );
		return false;
	}
	outStr.Clear();
	outStr.Append( reinterpret_cast<const char*>( ptr ), ( int )len );
	return true;
}

bool IsSolidDrawnWorldAnchorBrush( const idMapBrush* brush )
{
	if( brush == NULL || brush->GetNumSides() < 4 || IsDestructOriginBrush( brush ) )
	{
		return false;
	}
	bool hasSolid = false;
	bool hasDrawn = false;
	for( int s = 0; s < brush->GetNumSides(); ++s )
	{
		const idMapBrushSide* side = brush->GetSide( s );
		const char* matName = side ? side->GetMaterial() : NULL;
		if( matName == NULL || matName[ 0 ] == '\0' )
		{
			hasSolid = true;
			continue;
		}
		if( idStr::FindText( matName, "visportal", false ) >= 0 ||
			idStr::FindText( matName, "playerclip", false ) >= 0 ||
			idStr::FindText( matName, "monsterclip", false ) >= 0 ||
			idStr::FindText( matName, "common/trigger", false ) >= 0 ||
			idStr::FindText( matName, "common/nodrawnonsolid", false ) >= 0 ||
			idStr::FindText( matName, "common/clip", false ) >= 0 ||
			idStr::FindText( matName, "common/weapclip", false ) >= 0 )
		{
			return false;
		}
		if( idStr::Icmp( matName, "textures/common/nodraw" ) == 0 ||
			idStr::Icmp( matName, "common/nodraw" ) == 0 )
		{
			continue;
		}
		if( declManager != NULL )
		{
			const idMaterial* mat = declManager->FindMaterial( matName, false );
			if( mat != NULL )
			{
				const int cf = mat->GetContentFlags();
				if( ( cf & ( CONTENTS_AREAPORTAL | CONTENTS_PLAYERCLIP | CONTENTS_MONSTERCLIP | CONTENTS_TRIGGER ) ) != 0 )
				{
					return false;
				}
				if( ( cf & CONTENTS_SOLID ) != 0 )
				{
					hasSolid = true;
				}
				if( mat->IsDrawn() )
				{
					hasDrawn = true;
				}
			}
			else
			{
				hasSolid = true;
				hasDrawn = true;
			}
		}
		else
		{
			hasSolid = true;
			if( !IsIgnoredCutFallbackMaterial( matName ) )
			{
				hasDrawn = true;
			}
		}
	}
	return hasSolid && hasDrawn;
}
} // namespace

/*
===============================================================================
	Destruct_ComputeEntitySourceHash
===============================================================================
*/
uint64_t Destruct_ComputeEntitySourceHash( const idMapEntity* mapEnt )
{
	if( mapEnt == NULL )
	{
		return 0ull;
	}

	static const char* const kHashKeys[] =
	{
		"name",
		"origin",
		"piece_count",
		"fracture_seed",
		"break_mode",
		"voronoi",
		"health",
		"min_damage",
		"chunk_health",
		"chunk_decay",
		"light_volume_u3",
		"mass_kg",
		"mass",
		"cut_material",
		"physics_material",
		"friction",
		"friction_static",
		"friction_kinetic",
		"anchor_sides",
		"fluid_seal",
		"dynamic_vessel",
		"density"
	};

	uint64_t h = FNV64_Init();
	const int numKeys = ( int )( sizeof( kHashKeys ) / sizeof( kHashKeys[ 0 ] ) );
	for( int i = 0; i < numKeys; ++i )
	{
		const char* key = kHashKeys[ i ];
		const idKeyValue* kv = mapEnt->epairs.FindKey( key );
		h = FNV64_Update( h, key, std::strlen( key ) + 1u );
		if( kv != NULL )
		{
			h = FNV64_UpdateU8( h, 1u );
			h = FNV64_Update( h, kv->GetValue().c_str(), ( size_t )kv->GetValue().Length() + 1u );
		}
		else
		{
			h = FNV64_UpdateU8( h, 0u );
		}
	}

	// Deterministic sorted hash of pNNN_* per-piece override epairs.
	std::vector<const idKeyValue*> pieceKvs;
	const int totalKvs = mapEnt->epairs.GetNumKeyVals();
	for( int i = 0; i < totalKvs; ++i )
	{
		const idKeyValue* kv = mapEnt->epairs.GetKeyVal( i );
		const idStr& k = kv->GetKey();
		if( k.Length() >= 5 &&
			( k[ 0 ] == 'p' || k[ 0 ] == 'P' ) &&
			( k[ 1 ] >= '0' && k[ 1 ] <= '9' ) &&
			( k[ 2 ] >= '0' && k[ 2 ] <= '9' ) &&
			( k[ 3 ] >= '0' && k[ 3 ] <= '9' ) &&
			k[ 4 ] == '_' )
		{
			pieceKvs.push_back( kv );
		}
	}
	std::sort( pieceKvs.begin(), pieceKvs.end(), []( const idKeyValue* a, const idKeyValue* b )
	{
		return idStr::Icmp( a->GetKey().c_str(), b->GetKey().c_str() ) < 0;
	} );
	h = FNV64_UpdateU32( h, ( uint32_t )pieceKvs.size() );
	for( size_t i = 0; i < pieceKvs.size(); ++i )
	{
		const idKeyValue* kv = pieceKvs[ i ];
		h = FNV64_Update( h, kv->GetKey().c_str(), ( size_t )kv->GetKey().Length() + 1u );
		h = FNV64_Update( h, kv->GetValue().c_str(), ( size_t )kv->GetValue().Length() + 1u );
	}

	// Hash all brush primitives' side planes and materials.
	uint32_t brushCount = 0u;
	for( int p = 0; p < mapEnt->GetNumPrimitives(); ++p )
	{
		const idMapPrimitive* prim = mapEnt->GetPrimitive( p );
		if( prim->GetType() != idMapPrimitive::TYPE_BRUSH )
		{
			continue;
		}
		brushCount++;
		const idMapBrush* brush = static_cast<const idMapBrush*>( prim );
		h = FNV64_UpdateU8( h, IsDestructOriginBrush( brush ) ? 1u : 0u );
		const int nSides = brush->GetNumSides();
		h = FNV64_UpdateI32( h, nSides );
		for( int s = 0; s < nSides; ++s )
		{
			const idMapBrushSide* side = brush->GetSide( s );
			const idPlane& pl = side->GetPlane();
			h = FNV64_UpdateFloat( h, pl[ 0 ] );
			h = FNV64_UpdateFloat( h, pl[ 1 ] );
			h = FNV64_UpdateFloat( h, pl[ 2 ] );
			h = FNV64_UpdateFloat( h, pl[ 3 ] );
			const char* mat = side->GetMaterial();
			h = FNV64_Update( h, mat ? mat : "", mat ? ( std::strlen( mat ) + 1u ) : 1u );
		}
	}
	h = FNV64_UpdateU32( h, brushCount );
	return h;
}

/*
===============================================================================
	Destruct_CookMapEntity
===============================================================================
*/
bool Destruct_CookMapEntity(
	const idMapEntity* mapEnt,
	int mapEntityOrdinal,
	const idList<idBounds>* worldAnchorBounds,
	destructObject_t& outObj,
	idStr& outError )
{
	outObj = destructObject_t{};
	outError.Clear();

	if( mapEnt == NULL )
	{
		outError = "null mapEnt";
		return false;
	}

	idVec3 entityOrigin = vec3_zero;
	if( mapEnt->epairs.FindKey( "origin" ) != NULL )
	{
		entityOrigin = mapEnt->epairs.GetVector( "origin", "0 0 0" );
	}
	else
	{
		idVec3 originSum = vec3_zero;
		int originBrushCount = 0;
		for( int p = 0; p < mapEnt->GetNumPrimitives(); ++p )
		{
			const idMapPrimitive* prim = mapEnt->GetPrimitive( p );
			if( prim->GetType() != idMapPrimitive::TYPE_BRUSH )
			{
				continue;
			}
			const idMapBrush* brush = static_cast<const idMapBrush*>( prim );
			if( !IsDestructOriginBrush( brush ) )
			{
				continue;
			}
			convexPoly_t originPoly;
			if( ExtractBrushPolyhedronInternal( brush, 0u, vec3_zero, /*allowOriginBrush=*/true, originPoly ) )
			{
				originSum += originPoly.bounds.GetCenter();
				originBrushCount++;
			}
		}
		if( originBrushCount > 0 )
		{
			entityOrigin = originSum / ( float )originBrushCount;
		}
	}

	std::vector<convexPoly_t> inputPolys;
	uint16_t brushIdx = 0u;
	for( int p = 0; p < mapEnt->GetNumPrimitives(); ++p )
	{
		const idMapPrimitive* prim = mapEnt->GetPrimitive( p );
		if( prim->GetType() != idMapPrimitive::TYPE_BRUSH )
		{
			continue;
		}
		convexPoly_t poly;
		if( ExtractBrushPolyhedron( static_cast<const idMapBrush*>( prim ), brushIdx, entityOrigin, poly ) )
		{
			brushIdx++;
			inputPolys.push_back( std::move( poly ) );
		}
	}

	if( inputPolys.empty() )
	{
		outError = "func_destruct entity has no valid brush primitives";
		return false;
	}

	idDict mergedArgs = mapEnt->epairs;
	if( declManager != NULL )
	{
		const char* classname = mapEnt->epairs.GetString( "classname", "" );
		if( classname[ 0 ] != '\0' )
		{
			const idDeclEntityDef* def = static_cast<const idDeclEntityDef*>(
				declManager->FindType( DECL_ENTITYDEF, classname, false ) );
			if( def != NULL )
			{
				mergedArgs.SetDefaults( &def->dict );
				// Keep density material-derived (classifyMat) unless explicitly authored on the map entity,
				// so entityDef func_destruct's FGD default ("density" "0.5") never overrides stone/glass mass.
				if( mapEnt->epairs.FindKey( "density" ) == NULL )
				{
					mergedArgs.Delete( "density" );
				}
			}
		}
	}

	const uint64_t sourceHash64 = Destruct_ComputeEntitySourceHash( mapEnt );
	const idStr cutMat = ResolveDefaultCutMaterial( mergedArgs, inputPolys );

	return CookPolyListWithVoronoi(
		mergedArgs, mapEntityOrdinal, sourceHash64, entityOrigin, worldAnchorBounds,
		inputPolys, cutMat, outObj, outError );
}

/*
===============================================================================
	Destruct_CookBoxOrVessel
===============================================================================
*/
bool Destruct_CookBoxOrVessel(
	const idDict& spawnArgs,
	const idBounds& localBounds,
	float wallThickness,
	bool openTop,
	destructObject_t& outObj,
	idStr& outError )
{
	outObj = destructObject_t{};
	outError.Clear();

	if( localBounds.IsCleared() )
	{
		outError = "cleared localBounds";
		return false;
	}
	const idVec3 mins = localBounds[ 0 ];
	const idVec3 maxs = localBounds[ 1 ];
	const idVec3 size = maxs - mins;
	if( !AllFiniteF32( mins.ToFloatPtr(), 3 ) || !AllFiniteF32( maxs.ToFloatPtr(), 3 ) ||
		size.x < 0.5f || size.y < 0.5f || size.z < 0.5f )
	{
		outError = "degenerate localBounds";
		return false;
	}

	idStr extMat = spawnArgs.GetString( "material", "" );
	if( extMat.IsEmpty() )
	{
		extMat = spawnArgs.GetString( "cut_material", "_default" );
	}
	if( extMat.IsEmpty() )
	{
		extMat = "_default";
	}
	const idStr cutMat = spawnArgs.GetString( "cut_material", extMat.c_str() );

	std::vector<convexPoly_t> inputPolys;
	const bool hollow = ( wallThickness > 0.0f ) &&
		( 2.0f * wallThickness < size.x - 0.1f ) &&
		( 2.0f * wallThickness < size.y - 0.1f ) &&
		( ( openTop ? wallThickness : ( 2.0f * wallThickness ) ) < size.z - 0.1f );

	if( !hollow )
	{
		convexPoly_t box;
		if( !BuildBoxPolyhedron( localBounds, 0u, extMat, box ) )
		{
			outError = "failed to build solid box polyhedron";
			return false;
		}
		inputPolys.push_back( std::move( box ) );
	}
	else
	{
		const float t = wallThickness;
		const float zBot = mins.z + t;
		const float zTop = openTop ? maxs.z : ( maxs.z - t );

		idList<idBounds> slabs;
		slabs.Append( idBounds( mins, idVec3( maxs.x, maxs.y, zBot ) ) ); // Bottom
		if( !openTop )
		{
			slabs.Append( idBounds( idVec3( mins.x, mins.y, zTop ), maxs ) ); // Top
		}
		slabs.Append( idBounds( idVec3( mins.x, mins.y, zBot ), idVec3( mins.x + t, maxs.y, zTop ) ) ); // -X
		slabs.Append( idBounds( idVec3( maxs.x - t, mins.y, zBot ), idVec3( maxs.x, maxs.y, zTop ) ) ); // +X
		slabs.Append( idBounds( idVec3( mins.x + t, mins.y, zBot ), idVec3( maxs.x - t, mins.y + t, zTop ) ) ); // -Y
		slabs.Append( idBounds( idVec3( mins.x + t, maxs.y - t, zBot ), idVec3( maxs.x - t, maxs.y, zTop ) ) ); // +Y

		for( int i = 0; i < slabs.Num(); ++i )
		{
			convexPoly_t slabPoly;
			if( BuildBoxPolyhedron( slabs[ i ], ( uint16_t )i, extMat, slabPoly ) )
			{
				inputPolys.push_back( std::move( slabPoly ) );
			}
		}
	}

	const idVec3 entityOrigin = spawnArgs.GetVector( "origin", "0 0 0" );
	return CookPolyListWithVoronoi(
		spawnArgs, -1, 0ull, entityOrigin, NULL,
		inputPolys, cutMat.IsEmpty() ? extMat : cutMat, outObj, outError );
}

/*
===============================================================================
	Destruct_CookMap
===============================================================================
*/
void Destruct_CookMap( const idMapFile* mapFile, idList<destructObject_t>& outObjects )
{
	outObjects.Clear();
	if( mapFile == NULL || mapFile->GetNumEntities() <= 0 )
	{
		return;
	}

	// Quick pre-check & union bounds of anchor-eligible func_destruct entities.
	bool hasDestruct = false;
	bool needWorldAnchors = false;
	idBounds destructUnionBounds;
	destructUnionBounds.Clear();
	for( int e = 1; e < mapFile->GetNumEntities(); ++e )
	{
		const idMapEntity* ent = mapFile->GetEntity( e );
		if( ent == NULL || !idDeclEntityDef::IsDestructClass( ent->epairs.GetString( "classname", "" ) ) )
		{
			continue;
		}
		hasDestruct = true;
		if( ent->epairs.GetBool( "dynamic_vessel", "0" ) ||
			idStr::Icmp( ent->epairs.GetString( "anchor_sides", "" ), "none" ) == 0 )
		{
			continue;
		}
		for( int p = 0; p < ent->GetNumPrimitives(); ++p )
		{
			const idMapPrimitive* prim = ent->GetPrimitive( p );
			if( prim == NULL || prim->GetType() != idMapPrimitive::TYPE_BRUSH )
			{
				continue;
			}
			convexPoly_t poly;
			// NB-8: ExtractBrushPolyhedron(..., vec3_zero, ...) already translates sideOrigin into world space.
			if( ExtractBrushPolyhedron( static_cast<const idMapBrush*>( prim ), 0u, vec3_zero, poly ) )
			{
				destructUnionBounds.AddBounds( poly.bounds );
				needWorldAnchors = true;
			}
		}
	}
	if( !hasDestruct )
	{
		return;
	}
	if( needWorldAnchors )
	{
		destructUnionBounds.ExpandSelf( 2.0f );
	}

	idList<idBounds> worldAnchorBounds;
	const idMapEntity* worldEnt = mapFile->GetEntity( 0 );
	if( needWorldAnchors && worldEnt != NULL )
	{
		for( int p = 0; p < worldEnt->GetNumPrimitives(); ++p )
		{
			const idMapPrimitive* prim = worldEnt->GetPrimitive( p );
			if( prim->GetType() != idMapPrimitive::TYPE_BRUSH )
			{
				continue;
			}
			const idMapBrush* brush = static_cast<const idMapBrush*>( prim );
			if( !IsSolidDrawnWorldAnchorBrush( brush ) )
			{
				continue;
			}
			convexPoly_t poly;
			if( ExtractBrushPolyhedron( brush, 0u, vec3_zero, poly ) )
			{
				if( poly.bounds.IntersectsBounds( destructUnionBounds ) )
				{
					worldAnchorBounds.Append( poly.bounds );
				}
			}
		}
	}

	for( int e = 1; e < mapFile->GetNumEntities(); ++e )
	{
		const idMapEntity* ent = mapFile->GetEntity( e );
		if( ent == NULL || !idDeclEntityDef::IsDestructClass( ent->epairs.GetString( "classname", "" ) ) )
		{
			continue;
		}
		bool hasBrush = false;
		for( int p = 0; p < ent->GetNumPrimitives(); ++p )
		{
			if( ent->GetPrimitive( p )->GetType() == idMapPrimitive::TYPE_BRUSH )
			{
				hasBrush = true;
				break;
			}
		}
		if( !hasBrush )
		{
			continue;
		}

		const bool skipWorldAnchors = ent->epairs.GetBool( "dynamic_vessel", "0" ) ||
			idStr::Icmp( ent->epairs.GetString( "anchor_sides", "" ), "none" ) == 0;
		destructObject_t obj;
		idStr err;
		if( Destruct_CookMapEntity( ent, e, skipWorldAnchors ? NULL : &worldAnchorBounds, obj, err ) )
		{
			outObjects.Alloc() = std::move( obj );
		}
		else
		{
			common->Warning( "Destruct_CookMap: func_destruct entity %d ('%s') failed: %s",
							 e, ent->epairs.GetString( "name", "" ), err.c_str() );
		}
	}
}

/*
===============================================================================
	Destruct_SerializeDstrSection / Destruct_DeserializeDstrSection
===============================================================================
*/
bool Destruct_SerializeDstrSection( const idList<destructObject_t>& objects, std::vector<uint8_t>& outBytes )
{
	outBytes.clear();
	if( objects.Num() <= 0 )
	{
		return true;
	}

	outBytes.reserve( ( size_t )objects.Num() * 4096u );

	// 16-byte section header: "DSTR" + version + numObjects + reserved
	outBytes.push_back( 'D' );
	outBytes.push_back( 'S' );
	outBytes.push_back( 'T' );
	outBytes.push_back( 'R' );
	WriteU32( outBytes, DSTR_SECTION_VERSION );
	WriteU32( outBytes, ( uint32_t )objects.Num() );
	WriteU32( outBytes, 0u );

	for( int oi = 0; oi < objects.Num(); ++oi )
	{
		const destructObject_t& obj = objects[ oi ];
		if( obj.pieces.Num() != ( int )obj.pieceCount ||
			obj.pieces.Num() <= 0 ||
			obj.pieces.Num() > ( int )DSTR_MAX_PIECES )
		{
			outBytes.clear();
			return false;
		}

		WriteStr( outBytes, obj.name );
		WriteI32( outBytes, obj.mapEntityOrdinal );
		WriteU64( outBytes, obj.sourceHash64 );
		WriteF32( outBytes, obj.entityOrigin.x );
		WriteF32( outBytes, obj.entityOrigin.y );
		WriteF32( outBytes, obj.entityOrigin.z );
		WriteU16( outBytes, obj.pieceCount );
		WriteU16( outBytes, obj.breakMode );
		WriteU32( outBytes, obj.fractureSeed );
		WriteI32( outBytes, obj.health );
		WriteI32( outBytes, obj.minDamage );
		WriteI32( outBytes, obj.chunkHealth );
		WriteF32( outBytes, obj.chunkDecay );
		WriteF32( outBytes, obj.lightVolumeU3 );
		WriteF32( outBytes, obj.frictionStatic );
		WriteF32( outBytes, obj.frictionKinetic );
		WriteStr( outBytes, obj.cutMaterial );
		WriteStr( outBytes, obj.physicsMaterial );
		WriteU64( outBytes, obj.fixedMask[ 0 ] );
		WriteU64( outBytes, obj.fixedMask[ 1 ] );
		for( int b = 0; b < 2; ++b )
		{
			WriteF32( outBytes, obj.localBounds[ b ].x );
			WriteF32( outBytes, obj.localBounds[ b ].y );
			WriteF32( outBytes, obj.localBounds[ b ].z );
		}

		WriteU32( outBytes, ( uint32_t )obj.pieces.Num() );
		WriteU32( outBytes, ( uint32_t )obj.ranges.Num() );
		WriteU32( outBytes, ( uint32_t )obj.hullVerts.Num() );
		WriteU32( outBytes, ( uint32_t )obj.hullFaces.Num() );
		WriteU32( outBytes, ( uint32_t )obj.hullFaceVerts.Num() );
		WriteU32( outBytes, ( uint32_t )obj.verts.Num() );
		WriteU32( outBytes, ( uint32_t )obj.indexes.Num() );

		for( int i = 0; i < obj.pieces.Num(); ++i )
		{
			const destructPiece_t& pc = obj.pieces[ i ];
			WriteU16( outBytes, pc.id );
			WriteU16( outBytes, pc.flags );
			WriteI32( outBytes, pc.structuralHealth );
			WriteI32( outBytes, pc.chunkHealth );
			WriteF32( outBytes, pc.volumeU3 );
			WriteF32( outBytes, pc.massLb );
			WriteF32( outBytes, pc.comLocal.x );
			WriteF32( outBytes, pc.comLocal.y );
			WriteF32( outBytes, pc.comLocal.z );
			for( int r = 0; r < 3; ++r )
			{
				for( int c = 0; c < 3; ++c )
				{
					WriteF32( outBytes, pc.inertiaLocal[ r ][ c ] );
				}
			}
			for( int b = 0; b < 2; ++b )
			{
				WriteF32( outBytes, pc.boundsLocal[ b ].x );
				WriteF32( outBytes, pc.boundsLocal[ b ].y );
				WriteF32( outBytes, pc.boundsLocal[ b ].z );
			}
			WriteU32( outBytes, pc.firstHullVert );
			WriteU32( outBytes, pc.numHullVerts );
			WriteU32( outBytes, pc.firstHullFace );
			WriteU32( outBytes, pc.numHullFaces );
			WriteU32( outBytes, pc.firstRange );
			WriteU32( outBytes, pc.numRanges );
			WriteU64( outBytes, pc.adjMask[ 0 ] );
			WriteU64( outBytes, pc.adjMask[ 1 ] );
		}

		for( int i = 0; i < obj.ranges.Num(); ++i )
		{
			const destructRange_t& rng = obj.ranges[ i ];
			WriteStr( outBytes, rng.materialName );
			WriteU16( outBytes, rng.ownerPiece );
			WriteU16( outBytes, rng.neighbourPiece );
			WriteU32( outBytes, rng.firstVert );
			WriteU32( outBytes, rng.numVerts );
			WriteU32( outBytes, rng.firstIndex );
			WriteU32( outBytes, rng.numIndexes );
			WriteF32( outBytes, rng.plane[ 0 ] );
			WriteF32( outBytes, rng.plane[ 1 ] );
			WriteF32( outBytes, rng.plane[ 2 ] );
			WriteF32( outBytes, rng.plane[ 3 ] );
			WriteF32( outBytes, rng.area );
		}

		for( int i = 0; i < obj.hullVerts.Num(); ++i )
		{
			WriteF32( outBytes, obj.hullVerts[ i ].x );
			WriteF32( outBytes, obj.hullVerts[ i ].y );
			WriteF32( outBytes, obj.hullVerts[ i ].z );
		}

		for( int i = 0; i < obj.hullFaces.Num(); ++i )
		{
			const destructHullFace_t& hf = obj.hullFaces[ i ];
			WriteF32( outBytes, hf.plane[ 0 ] );
			WriteF32( outBytes, hf.plane[ 1 ] );
			WriteF32( outBytes, hf.plane[ 2 ] );
			WriteF32( outBytes, hf.plane[ 3 ] );
			WriteU32( outBytes, hf.firstRingVert );
			WriteU32( outBytes, hf.numRingVerts );
		}

		for( int i = 0; i < obj.hullFaceVerts.Num(); ++i )
		{
			WriteU16( outBytes, obj.hullFaceVerts[ i ] );
		}

		if( obj.verts.Num() > 0 )
		{
			const uint8_t* vp = reinterpret_cast<const uint8_t*>( obj.verts.Ptr() );
			outBytes.insert( outBytes.end(), vp, vp + ( size_t )obj.verts.Num() * sizeof( idDrawVert ) );
		}

		for( int i = 0; i < obj.indexes.Num(); ++i )
		{
			WriteU32( outBytes, ( uint32_t )obj.indexes[ i ] );
		}
	}

	return true;
}

bool Destruct_DeserializeDstrSection( const uint8_t* data, size_t size, idList<destructObject_t>& outObjects, idStr& outError )
{
	outObjects.Clear();
	outError.Clear();

	if( data == NULL || size < 16u )
	{
		outError = "DSTR section truncated";
		return false;
	}

	ubcSpanReader_t r( data, size );
	uint8_t magic[ 4 ] = {};
	uint32_t version = 0u;
	uint32_t numObjects = 0u;
	uint32_t reserved = 0u;
	if( !r.Bytes( magic, 4 ) || !r.ReadU32( version ) || !r.ReadU32( numObjects ) || !r.ReadU32( reserved ) )
	{
		outError = "DSTR header read failed";
		return false;
	}
	if( magic[ 0 ] != 'D' || magic[ 1 ] != 'S' || magic[ 2 ] != 'T' || magic[ 3 ] != 'R' )
	{
		outError = "DSTR magic mismatch";
		return false;
	}
	if( version != DSTR_SECTION_VERSION )
	{
		outError.Format( "unsupported DSTR version %u", ( unsigned int )version );
		return false;
	}
	if( reserved != 0u || numObjects > 65536u )
	{
		outError = "invalid DSTR header fields";
		return false;
	}

	outObjects.SetNum( ( int )numObjects );
	for( uint32_t oi = 0u; oi < numObjects; ++oi )
	{
		destructObject_t& obj = outObjects[ ( int )oi ];
		if( !ReadStr( r, obj.name, outError, "object.name" ) )
		{
			outObjects.Clear();
			return false;
		}
		if( !r.ReadI32( obj.mapEntityOrdinal ) ||
			!r.ReadU64( obj.sourceHash64 ) ||
			!r.ReadF32( obj.entityOrigin.x ) || !r.ReadF32( obj.entityOrigin.y ) || !r.ReadF32( obj.entityOrigin.z ) ||
			!r.ReadPOD( obj.pieceCount ) || !r.ReadPOD( obj.breakMode ) ||
			!r.ReadU32( obj.fractureSeed ) ||
			!r.ReadI32( obj.health ) || !r.ReadI32( obj.minDamage ) || !r.ReadI32( obj.chunkHealth ) ||
			!r.ReadF32( obj.chunkDecay ) || !r.ReadF32( obj.lightVolumeU3 ) ||
			!r.ReadF32( obj.frictionStatic ) || !r.ReadF32( obj.frictionKinetic ) )
		{
			outError.Format( "DSTR object[%u] truncated metadata", ( unsigned int )oi );
			outObjects.Clear();
			return false;
		}
		if( !ReadStr( r, obj.cutMaterial, outError, "object.cutMaterial" ) ||
			!ReadStr( r, obj.physicsMaterial, outError, "object.physicsMaterial" ) )
		{
			outObjects.Clear();
			return false;
		}
		if( !r.ReadU64( obj.fixedMask[ 0 ] ) || !r.ReadU64( obj.fixedMask[ 1 ] ) ||
			!r.ReadF32( obj.localBounds[ 0 ].x ) || !r.ReadF32( obj.localBounds[ 0 ].y ) || !r.ReadF32( obj.localBounds[ 0 ].z ) ||
			!r.ReadF32( obj.localBounds[ 1 ].x ) || !r.ReadF32( obj.localBounds[ 1 ].y ) || !r.ReadF32( obj.localBounds[ 1 ].z ) )
		{
			outError.Format( "DSTR object[%u] truncated bounds/masks", ( unsigned int )oi );
			outObjects.Clear();
			return false;
		}

		if( !AllFiniteF32( obj.entityOrigin.ToFloatPtr(), 3 ) ||
			!AllFiniteF32( obj.localBounds[ 0 ].ToFloatPtr(), 3 ) ||
			!AllFiniteF32( obj.localBounds[ 1 ].ToFloatPtr(), 3 ) ||
			!std::isfinite( obj.chunkDecay ) || !std::isfinite( obj.lightVolumeU3 ) ||
			!std::isfinite( obj.frictionStatic ) || !std::isfinite( obj.frictionKinetic ) )
		{
			outError.Format( "DSTR object[%u] non-finite float", ( unsigned int )oi );
			outObjects.Clear();
			return false;
		}

		uint32_t numPieces = 0u, numRanges = 0u, numHullVerts = 0u, numHullFaces = 0u, numHullFaceVerts = 0u, numVerts = 0u, numIndexes = 0u;
		if( !r.ReadU32( numPieces ) || !r.ReadU32( numRanges ) ||
			!r.ReadU32( numHullVerts ) || !r.ReadU32( numHullFaces ) || !r.ReadU32( numHullFaceVerts ) ||
			!r.ReadU32( numVerts ) || !r.ReadU32( numIndexes ) )
		{
			outError.Format( "DSTR object[%u] truncated array counts", ( unsigned int )oi );
			outObjects.Clear();
			return false;
		}

		if( numPieces == 0u || numPieces != ( uint32_t )obj.pieceCount || numPieces > DSTR_MAX_PIECES ||
			numRanges > ( 1u << 16 ) ||
			numHullVerts > numPieces * DSTR_MAX_HULL_VERTS ||
			numHullFaces > numPieces * DSTR_MAX_HULL_PLANES ||
			numHullFaceVerts > ( 1u << 20 ) ||
			numVerts > 65535u ||
			numVerts > ( uint32_t )std::numeric_limits<triIndex_t>::max() ||
			numIndexes > ( 1u << 22 ) || ( numIndexes % 3u ) != 0u )
		{
			outError.Format( "DSTR object[%u] invalid array counts", ( unsigned int )oi );
			outObjects.Clear();
			return false;
		}

		obj.pieces.SetNum( ( int )numPieces );
		for( uint32_t i = 0u; i < numPieces; ++i )
		{
			destructPiece_t& pc = obj.pieces[ ( int )i ];
			if( !r.ReadPOD( pc.id ) || !r.ReadPOD( pc.flags ) ||
				!r.ReadI32( pc.structuralHealth ) || !r.ReadI32( pc.chunkHealth ) ||
				!r.ReadF32( pc.volumeU3 ) || !r.ReadF32( pc.massLb ) ||
				!r.ReadF32( pc.comLocal.x ) || !r.ReadF32( pc.comLocal.y ) || !r.ReadF32( pc.comLocal.z ) )
			{
				outError.Format( "DSTR object[%u] piece[%u] truncated", ( unsigned int )oi, ( unsigned int )i );
				outObjects.Clear();
				return false;
			}
			for( int row = 0; row < 3; ++row )
			{
				for( int col = 0; col < 3; ++col )
				{
					if( !r.ReadF32( pc.inertiaLocal[ row ][ col ] ) )
					{
						outError.Format( "DSTR object[%u] piece[%u] inertia truncated", ( unsigned int )oi, ( unsigned int )i );
						outObjects.Clear();
						return false;
					}
				}
			}
			if( !r.ReadF32( pc.boundsLocal[ 0 ].x ) || !r.ReadF32( pc.boundsLocal[ 0 ].y ) || !r.ReadF32( pc.boundsLocal[ 0 ].z ) ||
				!r.ReadF32( pc.boundsLocal[ 1 ].x ) || !r.ReadF32( pc.boundsLocal[ 1 ].y ) || !r.ReadF32( pc.boundsLocal[ 1 ].z ) ||
				!r.ReadU32( pc.firstHullVert ) || !r.ReadU32( pc.numHullVerts ) ||
				!r.ReadU32( pc.firstHullFace ) || !r.ReadU32( pc.numHullFaces ) ||
				!r.ReadU32( pc.firstRange ) || !r.ReadU32( pc.numRanges ) ||
				!r.ReadU64( pc.adjMask[ 0 ] ) || !r.ReadU64( pc.adjMask[ 1 ] ) )
			{
				outError.Format( "DSTR object[%u] piece[%u] slices truncated", ( unsigned int )oi, ( unsigned int )i );
				outObjects.Clear();
				return false;
			}
			if( !std::isfinite( pc.volumeU3 ) || !std::isfinite( pc.massLb ) ||
				!AllFiniteF32( pc.comLocal.ToFloatPtr(), 3 ) ||
				!AllFiniteF32( pc.inertiaLocal.ToFloatPtr(), 9 ) ||
				!AllFiniteF32( pc.boundsLocal[ 0 ].ToFloatPtr(), 3 ) ||
				!AllFiniteF32( pc.boundsLocal[ 1 ].ToFloatPtr(), 3 ) ||
				pc.id != ( uint16_t )i ||
				pc.numHullVerts > DSTR_MAX_HULL_VERTS ||
				pc.numHullFaces > DSTR_MAX_HULL_PLANES ||
				pc.firstHullVert > numHullVerts || pc.numHullVerts > numHullVerts - pc.firstHullVert ||
				pc.firstHullFace > numHullFaces || pc.numHullFaces > numHullFaces - pc.firstHullFace ||
				pc.firstRange > numRanges || pc.numRanges > numRanges - pc.firstRange )
			{
				outError.Format( "DSTR object[%u] piece[%u] invalid fields or OOB slice", ( unsigned int )oi, ( unsigned int )i );
				outObjects.Clear();
				return false;
			}
		}

		obj.ranges.SetNum( ( int )numRanges );
		for( uint32_t i = 0u; i < numRanges; ++i )
		{
			destructRange_t& rng = obj.ranges[ ( int )i ];
			if( !ReadStr( r, rng.materialName, outError, "range.materialName" ) )
			{
				outObjects.Clear();
				return false;
			}
			if( !r.ReadPOD( rng.ownerPiece ) || !r.ReadPOD( rng.neighbourPiece ) ||
				!r.ReadU32( rng.firstVert ) || !r.ReadU32( rng.numVerts ) ||
				!r.ReadU32( rng.firstIndex ) || !r.ReadU32( rng.numIndexes ) ||
				!r.ReadF32( rng.plane[ 0 ] ) || !r.ReadF32( rng.plane[ 1 ] ) || !r.ReadF32( rng.plane[ 2 ] ) || !r.ReadF32( rng.plane[ 3 ] ) ||
				!r.ReadF32( rng.area ) )
			{
				outError.Format( "DSTR object[%u] range[%u] truncated", ( unsigned int )oi, ( unsigned int )i );
				outObjects.Clear();
				return false;
			}
			if( rng.ownerPiece >= ( uint16_t )numPieces ||
				( rng.neighbourPiece != DSTR_NEIGHBOUR_EXTERIOR && rng.neighbourPiece >= ( uint16_t )numPieces ) ||
				rng.firstVert > numVerts || rng.numVerts > numVerts - rng.firstVert ||
				rng.firstIndex > numIndexes || rng.numIndexes > numIndexes - rng.firstIndex ||
				( rng.numIndexes % 3u ) != 0u ||
				!AllFiniteF32( rng.plane.ToFloatPtr(), 4 ) || !std::isfinite( rng.area ) )
			{
				outError.Format( "DSTR object[%u] range[%u] invalid fields or OOB slice", ( unsigned int )oi, ( unsigned int )i );
				outObjects.Clear();
				return false;
			}
		}

		obj.hullVerts.SetNum( ( int )numHullVerts );
		for( uint32_t i = 0u; i < numHullVerts; ++i )
		{
			if( !r.ReadF32( obj.hullVerts[ ( int )i ].x ) ||
				!r.ReadF32( obj.hullVerts[ ( int )i ].y ) ||
				!r.ReadF32( obj.hullVerts[ ( int )i ].z ) ||
				!AllFiniteF32( obj.hullVerts[ ( int )i ].ToFloatPtr(), 3 ) )
			{
				outError.Format( "DSTR object[%u] invalid hullVert[%u]", ( unsigned int )oi, ( unsigned int )i );
				outObjects.Clear();
				return false;
			}
		}

		obj.hullFaces.SetNum( ( int )numHullFaces );
		for( uint32_t i = 0u; i < numHullFaces; ++i )
		{
			destructHullFace_t& hf = obj.hullFaces[ ( int )i ];
			if( !r.ReadF32( hf.plane[ 0 ] ) || !r.ReadF32( hf.plane[ 1 ] ) ||
				!r.ReadF32( hf.plane[ 2 ] ) || !r.ReadF32( hf.plane[ 3 ] ) ||
				!r.ReadU32( hf.firstRingVert ) || !r.ReadU32( hf.numRingVerts ) ||
				!AllFiniteF32( hf.plane.ToFloatPtr(), 4 ) ||
				hf.numRingVerts < 3u ||
				hf.firstRingVert > numHullFaceVerts ||
				hf.numRingVerts > numHullFaceVerts - hf.firstRingVert )
			{
				outError.Format( "DSTR object[%u] invalid hullFace[%u]", ( unsigned int )oi, ( unsigned int )i );
				outObjects.Clear();
				return false;
			}
		}

		obj.hullFaceVerts.SetNum( ( int )numHullFaceVerts );
		for( uint32_t i = 0u; i < numHullFaceVerts; ++i )
		{
			if( !r.ReadPOD( obj.hullFaceVerts[ ( int )i ] ) )
			{
				outError.Format( "DSTR object[%u] hullFaceVerts truncated", ( unsigned int )oi );
				outObjects.Clear();
				return false;
			}
		}

		// Validate piece hullFaceVerts bounds against each piece's numHullVerts.
		for( uint32_t p = 0u; p < numPieces; ++p )
		{
			const destructPiece_t& pc = obj.pieces[ ( int )p ];
			for( uint32_t f = 0u; f < pc.numHullFaces; ++f )
			{
				const destructHullFace_t& hf = obj.hullFaces[ ( int )( pc.firstHullFace + f ) ];
				for( uint32_t k = 0u; k < hf.numRingVerts; ++k )
				{
					if( ( uint32_t )obj.hullFaceVerts[ ( int )( hf.firstRingVert + k ) ] >= pc.numHullVerts )
					{
						outError.Format( "DSTR object[%u] piece[%u] hullFaceVert OOB", ( unsigned int )oi, ( unsigned int )p );
						outObjects.Clear();
						return false;
					}
				}
			}
		}

		obj.verts.SetNum( ( int )numVerts );
		if( numVerts > 0u )
		{
			if( !r.Bytes( obj.verts.Ptr(), ( size_t )numVerts * sizeof( idDrawVert ) ) )
			{
				outError.Format( "DSTR object[%u] verts truncated", ( unsigned int )oi );
				outObjects.Clear();
				return false;
			}
			for( uint32_t i = 0u; i < numVerts; ++i )
			{
				if( !AllFiniteF32( obj.verts[ ( int )i ].xyz.ToFloatPtr(), 3 ) )
				{
					outError.Format( "DSTR object[%u] vert[%u] non-finite", ( unsigned int )oi, ( unsigned int )i );
					outObjects.Clear();
					return false;
				}
			}
		}

		obj.indexes.SetNum( ( int )numIndexes );
		for( uint32_t i = 0u; i < numIndexes; ++i )
		{
			uint32_t idx = 0u;
			if( !r.ReadU32( idx ) || idx >= numVerts )
			{
				outError.Format( "DSTR object[%u] index[%u] OOB", ( unsigned int )oi, ( unsigned int )i );
				outObjects.Clear();
				return false;
			}
			obj.indexes[ ( int )i ] = ( triIndex_t )idx;
		}

		for( uint32_t ri = 0u; ri < numRanges; ++ri )
		{
			const destructRange_t& rng = obj.ranges[ ( int )ri ];
			for( uint32_t k = 0u; k < rng.numIndexes; ++k )
			{
				const uint32_t idx = ( uint32_t )obj.indexes[ ( int )( rng.firstIndex + k ) ];
				if( idx < rng.firstVert || idx >= rng.firstVert + rng.numVerts )
				{
					outError.Format( "DSTR object[%u] range[%u] index OOB for range verts", ( unsigned int )oi, ( unsigned int )ri );
					outObjects.Clear();
					return false;
				}
			}
		}
	}

	if( r.Remaining() != 0u )
	{
		outError = "trailing bytes in DSTR section";
		outObjects.Clear();
		return false;
	}

	return true;
}

/*
===============================================================================
	Loaded 'BPRC' 'DSTR' Cache
===============================================================================
*/
void Destruct_ClearLoadedBprocObjects()
{
	std::lock_guard<std::mutex> lock( g_dstrCacheMutex );
	g_dstrLoadedObjects.Clear();
}

void Destruct_SetLoadedBprocObjects( idList<destructObject_t>&& objects )
{
	std::lock_guard<std::mutex> lock( g_dstrCacheMutex );
	g_dstrLoadedObjects = std::move( objects );
}

const destructObject_t* Destruct_FindLoadedBprocObject( const char* entityName, uint64_t expectedSourceHash64 )
{
	if( entityName == NULL || entityName[ 0 ] == '\0' )
	{
		return NULL;
	}
	std::lock_guard<std::mutex> lock( g_dstrCacheMutex );
	for( int i = 0; i < g_dstrLoadedObjects.Num(); ++i )
	{
		const destructObject_t& obj = g_dstrLoadedObjects[ i ];
		if( idStr::Icmp( obj.name.c_str(), entityName ) != 0 )
		{
			continue;
		}
		if( expectedSourceHash64 != 0ull && obj.sourceHash64 != 0ull && obj.sourceHash64 != expectedSourceHash64 )
		{
			continue;
		}
		return &obj;
	}
	return NULL;
}
