/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2016 Robert Beckebans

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "CollisionModel_local.h"
#include "CollisionModel_load_local.h"
#include "CollisionModel_ubc.h"
#include "../framework/BinaryContainer.h"
#include "../framework/Prefetch.h"
#include "../renderer/Model_gltf.h"
#include <climits>
#include <cstdint>
#include <cstring>

/*
=================
idCollisionModelManagerLocal::CreatePatchPolygons
=================
*/
void idCollisionModelManagerLocal::CreatePatchPolygons( cm_model_t* model, idSurface_Patch& mesh, const idMaterial* material, int primitiveNum )
{
	int i, j;
	float dot;
	int v1, v2, v3, v4;
	idFixedWinding w;
	idPlane plane;
	idVec3 d1, d2;

	for( i = 0; i < mesh.GetWidth() - 1; i++ )
	{
		for( j = 0; j < mesh.GetHeight() - 1; j++ )
		{

			v1 = j * mesh.GetWidth() + i;
			v2 = v1 + 1;
			v3 = v1 + mesh.GetWidth() + 1;
			v4 = v1 + mesh.GetWidth();

			d1 = mesh[v2].xyz - mesh[v1].xyz;
			d2 = mesh[v3].xyz - mesh[v1].xyz;
			plane.SetNormal( d1.Cross( d2 ) );
			if( plane.Normalize() != 0.0f )
			{
				plane.FitThroughPoint( mesh[v1].xyz );
				dot = plane.Distance( mesh[v4].xyz );
				// if we can turn it into a quad
				if( idMath::Fabs( dot ) < 0.1f )
				{
					w.Clear();
					w += mesh[v1].xyz;
					w += mesh[v2].xyz;
					w += mesh[v3].xyz;
					w += mesh[v4].xyz;

					PolygonFromWinding( model, &w, plane, material, -primitiveNum );
					continue;
				}
				else
				{
					// create one of the triangles
					w.Clear();
					w += mesh[v1].xyz;
					w += mesh[v2].xyz;
					w += mesh[v3].xyz;

					PolygonFromWinding( model, &w, plane, material, -primitiveNum );
				}
			}
			// create the other triangle
			d1 = mesh[v3].xyz - mesh[v1].xyz;
			d2 = mesh[v4].xyz - mesh[v1].xyz;
			plane.SetNormal( d1.Cross( d2 ) );
			if( plane.Normalize() != 0.0f )
			{
				plane.FitThroughPoint( mesh[v1].xyz );

				w.Clear();
				w += mesh[v1].xyz;
				w += mesh[v3].xyz;
				w += mesh[v4].xyz;

				PolygonFromWinding( model, &w, plane, material, -primitiveNum );
			}
		}
	}
}

/*
=================
CM_EstimateVertsAndEdges
=================
*/
static void CM_EstimateVertsAndEdges( const idMapEntity* mapEnt, int* numVerts, int* numEdges )
{
	int j, width, height;

	*numVerts = *numEdges = 0;
	for( j = 0; j < mapEnt->GetNumPrimitives(); j++ )
	{
		const idMapPrimitive* mapPrim;
		mapPrim = mapEnt->GetPrimitive( j );
		if( mapPrim->GetType() == idMapPrimitive::TYPE_PATCH )
		{
			// assume maximum tesselation without adding verts
			width = static_cast<const idMapPatch*>( mapPrim )->GetWidth();
			height = static_cast<const idMapPatch*>( mapPrim )->GetHeight();
			*numVerts += width * height;
			*numEdges += ( width - 1 ) * height + width * ( height - 1 ) + ( width - 1 ) * ( height - 1 );
			continue;
		}
		if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
		{
			// assume cylinder with a polygon with (numSides - 2) edges ontop and on the bottom
			*numVerts += ( static_cast<const idMapBrush*>( mapPrim )->GetNumSides() - 2 ) * 2;
			*numEdges += ( static_cast<const idMapBrush*>( mapPrim )->GetNumSides() - 2 ) * 3;
			continue;
		}
		// RB begin
		if( mapPrim->GetType() == idMapPrimitive::TYPE_MESH )
		{
			const MapPolygonMesh* mesh = static_cast<const MapPolygonMesh*>( mapPrim );

			// assume cylinder with a polygon with (numSides - 2) edges ontop and on the bottom
			*numVerts += mesh->GetNumVertices();

			for( int i = 0; i < mesh->GetNumPolygons(); i++ )
			{
				const MapPolygon& poly = mesh->GetFace( i );

				*numEdges += ( poly.GetIndexes().Num() - 2 ) * 3;
			}
			continue;
		}
		// RB end
	}
}

/*
=================
idCollisionModelManagerLocal::ConverPatch
=================
*/
void idCollisionModelManagerLocal::ConvertPatch( cm_model_t* model, const idMapPatch* patch, int primitiveNum )
{
	const idMaterial* material;
	idSurface_Patch* cp;

	material = declManager->FindMaterial( patch->GetMaterial() );
	if( !( material->GetContentFlags() & CONTENTS_REMOVE_UTIL ) )
	{
		return;
	}

	// copy the patch
	cp = new( TAG_COLLISION ) idSurface_Patch( *patch );

	// if the patch has an explicit number of subdivisions use it to avoid cracks
	if( patch->GetExplicitlySubdivided() )
	{
		cp->SubdivideExplicit( patch->GetHorzSubdivisions(), patch->GetVertSubdivisions(), false, true );
	}
	else
	{
		cp->Subdivide( DEFAULT_CURVE_MAX_ERROR_CD, DEFAULT_CURVE_MAX_ERROR_CD, DEFAULT_CURVE_MAX_LENGTH_CD, false );
	}

	// create collision polygons for the patch
	CreatePatchPolygons( model, *cp, material, primitiveNum );

	delete cp;
}

#define CM_DUP_NORMAL_EPSILON	0.00001f	//puncho - Phase 2C P2 (F1c): dmap's FindFloatPlane tolerances
#define CM_DUP_DIST_EPSILON		0.01f
//puncho start - Phase 2C P2 (F1b)
idCVar cm_brushLocalWindings( "cm_brushLocalWindings", "1", CVAR_SYSTEM | CVAR_BOOL, "1 = a non-axial brush's collision polygons and bounds are clipped from a square sized to the brush in a brush-local frame (as dmap_brushBaseWindings, a Valve 220 side's plane from its map points as dmap_brushSourcePlanes; duplicate side planes make one polygon), so copies of one corner merge at any distance from the origin; 0 = stock windings from 2^18 squares" );
//puncho start - Phase 2C P2.4
idCVar cm_mapPointsDouble( "cm_mapPointsDouble", "1", CVAR_SYSTEM | CVAR_BOOL, "with cm_brushLocalWindings 1: a Valve 220 side's local plane is made from its map points as the map's text has them (the parser keeps them in double where float does not hold them); 0 = the points rounded to float, as in v0001.7l" );
//puncho end

/*
================
CM_LocalSourcePlane

As dmap's LocalSourcePlane (S5b): a non-axial Valve 220 side whose three map points, moved by -offset and by the entity
origin the parser took off before making the plane (Phase 2C P2.1, Opus A review), each lie within
BRUSHFRAME_SOURCE_PLANE_EPSILON of its plane gets its local plane (for p = c + q) from those points in double, without
the float rounding of the stored plane (off by an ulp of its distance far from the origin); the rule is
idBrushFrame::PlaneFromPoints (Phase 2C P2.1). Returns false, leaving `local` unset, otherwise (another format, an
axial plane, points that do not define the plane, collinear points).
================
*/
static bool CM_LocalSourcePlane( const idMapBrushSide* side, const idPlane& plane, const idVec3& offset, const idBrushFrame& frame, idPlane& local )
{
	if( side->GetProjectionType() != idMapBrushSide::PROJECTION_VALVE220 )
	{
		return false;
	}
	//puncho start - Phase 2C P2.4: the points as the map's text has them
	double points[3][3];
	side->GetPlanePoints( points, cm_mapPointsDouble.GetBool() );
	return frame.PlaneFromPoints( points, offset + side->GetOrigin(), plane, local );
	//puncho end
}

/*
================
CM_SidePlanesAgree

Phase 2C P2.1, Opus A review: two sides of one brush make one collision face when their stored planes agree within
dmap's plane-set tolerances (F1c), or when they have the same material and their local planes agree within
CM_NEAR_NORMAL_EPSILON per normal component and CM_DUP_DIST_EPSILON in distance and so lie within CM_MERGE_PLANE_EPSILON
of each other everywhere in the brush (the frame's bounds hold the brush, so a brush point q has |q| <= diagonal / 2 +
0.87 <= h / 2 + 1 in the frame, and the two planes differ there by at most |dn| |q| + |dd|). Clipped in float, two sides
a few thousandths of a degree apart meet along an ill-conditioned edge whose ends land up to a unit off, and the gap
between the two polygons let traces through (generated rock sets g_vi_s2, g_vq_s2: 230 and 409 probe rays).
================
*/
#define CM_NEAR_NORMAL_EPSILON	0.0001f
static bool CM_SidePlanesAgree( const idPlane& a, const idPlane& b, const idPlane& localA, const idPlane& localB, const float halfSize, const idMaterial* materialA, const idMaterial* materialB, const bool nearClause )	//puncho - Phase 2C P2.2: nearClause
{
	if( a.Compare( b, CM_DUP_NORMAL_EPSILON, CM_DUP_DIST_EPSILON ) )
	{
		return true;
	}
	//puncho start - Phase 2C P2.2: windings clipped in double (cm_brushWindingsDouble) meet two near-coplanar sides along an
	// edge exact to the final rounding, so both polygons are kept and nothing passes between them (inv B: 0 holes on 50
	// maps with the clause off; float windings with it off: up to 1,280)
	if( !nearClause )
	{
		return false;
	}
	//puncho end
	if( materialA != materialB || !localA.Compare( localB, CM_NEAR_NORMAL_EPSILON, CM_DUP_DIST_EPSILON ) )
	{
		return false;
	}
	const float dn = ( localA.Normal() - localB.Normal() ).Length();
	const float dd = idMath::Fabs( localA[3] - localB[3] );
	return dn * ( 0.5f * halfSize + 1.0f ) + dd <= CM_MERGE_PLANE_EPSILON;
}

/*
================
CM_LocalPlanes

The brush's planes re-expressed for p = c + q: a Valve 220 side's from its map points (CM_LocalSourcePlane), any
other plane moved with the large terms summed in double.
================
*/
static void CM_LocalPlanes( const idMapBrush* mapBrush, const idVec3& offset, const idPlane* planes, const int numPlanes, const idBrushFrame& frame, idPlane* localPlanes )
{
	for( int i = 0; i < numPlanes; i++ )
	{
		if( CM_LocalSourcePlane( mapBrush->GetSide( i ), planes[i], offset, frame, localPlanes[i] ) )
		{
			continue;
		}
		localPlanes[i] = frame.MovePlane( planes[i] );
	}
}

//puncho start - Phase 2C P2.2: the collision windings in double
idCVar cm_brushWindingsDouble( "cm_brushWindingsDouble", "1", CVAR_SYSTEM | CVAR_BOOL, "with cm_brushLocalWindings 1: a non-axial brush's collision polygons and bounds are clipped in double in its frame (the planes kept in double, a Valve 220 side's from its map points) and rounded once per coordinate, and near-coplanar sides each keep their polygon; 0 = float clipping, near-coplanar sides of one material merged" );

/*
================
CM_LocalPlanesDouble

CM_LocalPlanes with the planes kept in double (idBrushFrame::PlaneFromPointsDouble, MovePlaneDouble).
================
*/
static void CM_LocalPlanesDouble( const idMapBrush* mapBrush, const idVec3& offset, const idPlane* planes, const int numPlanes, const idBrushFrame& frame, idDPlane* localPlanes )
{
	for( int i = 0; i < numPlanes; i++ )
	{
		const idMapBrushSide* side = mapBrush->GetSide( i );
		//puncho start - Phase 2C P2.4: the points as the map's text has them (only a Valve 220 side has points)
		if( side->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 )
		{
			double points[3][3];
			side->GetPlanePoints( points, cm_mapPointsDouble.GetBool() );
			if( frame.PlaneFromPointsDouble( points, offset + side->GetOrigin(), planes[i], localPlanes[i] ) )
			{
				continue;
			}
		}
		//puncho end
		localPlanes[i] = frame.MovePlaneDouble( planes[i] );
	}
}

/*
================
CM_LocalWindingDouble

The local winding of side `side`, as BaseForPlane( -localPlanes[side], halfSize ) and ClipInPlace( -localPlanes[j], 0 )
for every other side not in `skip` (NULL: none) make it, clipped in double (idDWinding); the points written to `w`
in world coordinates (c + q rounded once). Returns false, leaving `w` unchanged, when a clip overflows: the caller then
takes its float path.
================
*/
static bool CM_LocalWindingDouble( const idDPlane* localPlanes, const int numPlanes, const int side, const bool* skip, const idBrushFrame& frame, idFixedWinding& w )
{
	idDWinding dw;
	dw.BaseForPlane( -localPlanes[side], frame.HalfSize() );
	bool left = true;
	for( int j = 0; j < numPlanes && left; j++ )
	{
		if( j == side || ( skip != NULL && skip[j] ) )
		{
			continue;
		}
		left = dw.Clip( -localPlanes[j], 0.0, false );
	}
	// an idFixedWinding holds at most MAX_POINTS_ON_WINDING points and drops the rest (Opus A review: a 72-sided prism
	// lost a wedge of its caps, 8,538 collision holes): such a face takes the float path, as before
	if( dw.Overflowed() || dw.GetNumPoints() > MAX_POINTS_ON_WINDING )
	{
		return false;
	}
	dw.ToFixedWinding( frame.Centre(), w );
	return true;
}
//puncho end

/*
================
CM_BrushLocalFrame

For a brush with a non-axial plane: the bounds of its stock windings (every side but the last, as ConvertBrush
takes them), the frame they give (idBrushFrame::FromBounds: their rounded centre c, a base half size h, a power of two
at least the bounds' diagonal) and the planes re-expressed for p = c + q, the large terms summed in double (a Valve 220
side's from its map points, as CM_LocalSourcePlane). `planes` are the brush's planes after the degeneracy fix and the
move by -offset. Returns false, leaving the outputs unset, when every plane is axial (the stock clip is exact there) or
the stock windings bound nothing.
================
*/
static bool CM_BrushLocalFrame( const idMapBrush* mapBrush, const idVec3& offset, const idPlane* planes, const int numPlanes, idBrushFrame& frame, idPlane* localPlanes )
{
	int i, j;

	for( i = 0; i < numPlanes; i++ )
	{
		if( planes[i].Type() >= PLANETYPE_TRUEAXIAL )
		{
			break;
		}
	}
	if( i == numPlanes )
	{
		return false;
	}

	idBounds bounds;
	bounds.Clear();
	idFixedWinding w;
	for( i = 0; i < numPlanes - 1; i++ )
	{
		w.BaseForPlane( -planes[i] );
		for( j = 0; j < numPlanes && w.GetNumPoints(); j++ )
		{
			if( i == j )
			{
				continue;
			}
			w.ClipInPlace( -planes[j], 0 );
		}
		for( j = 0; j < w.GetNumPoints(); j++ )
		{
			bounds.AddPoint( w[j].ToVec3() );
		}
	}
	if( bounds.IsCleared() )
	{
		return false;
	}

	frame.FromBounds( bounds );
	CM_LocalPlanes( mapBrush, offset, planes, numPlanes, frame, localPlanes );
	return true;
}

// ConvertBrush's frame of a brush, by primitive number, for ConvertBrushSides of the same entity:
// CollisionModelForMapEntity converts every brush before any brush's sides, from the same planes, so the frame
// (one more stock windings pass) is not made twice
struct cmBrushFrame_t
{
	const idMapBrush*	brush;
	bool				local;
	idBrushFrame		frame;
};
static idList<cmBrushFrame_t> cm_brushFrames;
//puncho end

/*
================
idCollisionModelManagerLocal::ConvertBrushSides
================
*/
void idCollisionModelManagerLocal::ConvertBrushSides( cm_model_t* model, const idMapBrush* mapBrush, int primitiveNum, const idVec3& originOffset )
{
	int i, j;
	idMapBrushSide* mapSide;
	idFixedWinding w;
	idPlane* planes;
	const idMaterial* material;

	// fix degenerate planes
	planes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( planes[0] ) );
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		planes[i] = mapBrush->GetSide( i )->GetPlane();
		planes[i].FixDegeneracies( DEGENERATE_DIST_EPSILON );

		// Admer: also offset em
		idVec3 reverseOriginOffset = originOffset * -1.0f;
		planes[i].TranslateSelf( reverseOriginOffset );
	}

	//puncho start - Phase 2C P2 (F1b): a non-axial brush's windings in a brush-local frame (ConvertBrush's, when it made it)
	idBrushFrame localFrame;	//puncho - Phase 2C P2.1: the frame rule is idlib's (geometry/BrushFrame.h)
	idPlane* localPlanes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( localPlanes[0] ) );
	bool local;
	if( cm_brushLocalWindings.GetBool() && primitiveNum >= 0 && primitiveNum < cm_brushFrames.Num() && cm_brushFrames[primitiveNum].brush == mapBrush )
	{
		const cmBrushFrame_t& slot = cm_brushFrames[primitiveNum];
		local = slot.local;
		if( local )
		{
			localFrame = slot.frame;
			CM_LocalPlanes( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, localPlanes );
		}
	}
	else
	{
		local = cm_brushLocalWindings.GetBool() && CM_BrushLocalFrame( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, localPlanes );
	}
	//puncho end
	//puncho start - Phase 2C P2.1: each side's material, and whether the side made a polygon (CM_SidePlanesAgree's users)
	const idMaterial** sideMaterials = ( const idMaterial** ) _alloca16( mapBrush->GetNumSides() * sizeof( sideMaterials[0] ) );
	bool* kept = ( bool* ) _alloca16( mapBrush->GetNumSides() * sizeof( kept[0] ) );
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		sideMaterials[i] = declManager->FindMaterial( mapBrush->GetSide( i )->GetMaterial() );
		kept[i] = false;
	}
	//puncho end
	//puncho start - Phase 2C P2.2: the local planes kept in double, and per side the sides it is not clipped by
	const bool dbl = local && cm_brushWindingsDouble.GetBool();
	idDPlane* dPlanes = NULL;
	bool* skip = NULL;
	if( dbl )
	{
		dPlanes = ( idDPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( dPlanes[0] ) );
		skip = ( bool* ) _alloca16( mapBrush->GetNumSides() * sizeof( skip[0] ) );
		CM_LocalPlanesDouble( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, dPlanes );
	}
	//puncho end

	// F1-02: closed brushes already have opposing outer faces; skip inward SURF_ACOUSTIC_THIN back-sides on them
	// so closed hulls don't double polygons or break TrmFromModel volume/convexity/limits.
	int solidSides = 0;
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		material = declManager->FindMaterial( mapBrush->GetSide( i )->GetMaterial() );
		if( material->GetContentFlags() & CONTENTS_REMOVE_UTIL )
		{
			solidSides++;
		}
	}
	const bool closedBrush = ( solidSides == mapBrush->GetNumSides() );

	// create a collision polygon for each brush side
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		mapSide = mapBrush->GetSide( i );
		material = declManager->FindMaterial( mapSide->GetMaterial() );
		if( !( material->GetContentFlags() & CONTENTS_REMOVE_UTIL ) )
		{
			continue;
		}
		//puncho start - Phase 2C P2 (F1b)
		if( local )
		{
			//puncho start - Phase 2C P2 (F1c): a side whose plane repeats an earlier side's (collinear map points) makes no second polygon,
			// and no side is clipped by a copy of its own plane (float noise kept or removed the polygon at random)
			// Phase 2C P2.1, Opus A review: only an earlier side that made a polygon stands in for this one; with three
			// near-coplanar sides A ~ B ~ C (A and C not agreeing) C was dropped for B, which had itself been dropped for A,
			// and nothing covered C's part of the face
			for( j = 0; j < i; j++ )
			{
				if( kept[j] && CM_SidePlanesAgree( planes[j], planes[i], localPlanes[j], localPlanes[i], localFrame.HalfSize(), sideMaterials[j], material, !dbl ) )	//puncho - Phase 2C P2.1, P2.2
				{
					break;
				}
			}
			if( j < i )
			{
				continue;
			}
			//puncho end
			//puncho start - Phase 2C P2.2: in double, the float clip below only if a clip overflows
			bool made = false;
			if( dbl )
			{
				for( j = 0; j < mapBrush->GetNumSides(); j++ )
				{
					skip[j] = CM_SidePlanesAgree( planes[j], planes[i], localPlanes[j], localPlanes[i], localFrame.HalfSize(), sideMaterials[j], material, false );
				}
				made = CM_LocalWindingDouble( dPlanes, mapBrush->GetNumSides(), i, skip, localFrame, w );
			}
			if( !made )
			{
			//puncho end
			w.BaseForPlane( -localPlanes[i], localFrame.HalfSize() );
			for( j = 0; j < mapBrush->GetNumSides() && w.GetNumPoints(); j++ )
			{
				if( i == j || CM_SidePlanesAgree( planes[j], planes[i], localPlanes[j], localPlanes[i], localFrame.HalfSize(), sideMaterials[j], material, true ) )	//puncho - Phase 2C P2 (F1c), P2.1, P2.2: the float clip keeps the near clause (Opus A review)
				{
					continue;
				}
				w.ClipInPlace( -localPlanes[j], 0 );
			}
			localFrame.ToWorld( w );
			}	//puncho - Phase 2C P2.2
			// the tip of a cone or many-sided spire is cut by every side plane that meets there: a cluster of points closer
			// than the cm vertex weld, which CreatePolygon turns into a repeated edge and drops the polygon silently
			w.RemoveEqualPoints( VERTEX_EPSILON );	//puncho - Phase 2C P2 (F1c)
		}
		else
		{
			w.BaseForPlane( -planes[i] );
			for( j = 0; j < mapBrush->GetNumSides() && w.GetNumPoints(); j++ )
			{
				if( i == j )
				{
					continue;
				}
				w.ClipInPlace( -planes[j], 0 );
			}
		}
		//puncho end

		if( w.GetNumPoints() )
		{
			PolygonFromWinding( model, &w, planes[i], material, primitiveNum, !closedBrush );
			kept[i] = true;	//puncho - Phase 2C P2.1
		}
	}
}

/*
================
idCollisionModelManagerLocal::ConvertBrush
================
*/
void idCollisionModelManagerLocal::ConvertBrush( cm_model_t* model, const idMapBrush* mapBrush, int primitiveNum, const idVec3& originOffset )
{
	int i, j, contents;
	idBounds bounds;
	idMapBrushSide* mapSide;
	cm_brush_t* brush;
	idPlane* planes;
	idFixedWinding w;
	const idMaterial* material = NULL;

	contents = 0;
	bounds.Clear();

	// fix degenerate planes
	planes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( planes[0] ) );
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		planes[i] = mapBrush->GetSide( i )->GetPlane();
		planes[i].FixDegeneracies( DEGENERATE_DIST_EPSILON );

		// Admer: also offset em
		idVec3 reverseOriginOffset = originOffset * -1.0f;
		planes[i].TranslateSelf( reverseOriginOffset );
	}

	//puncho start - Phase 2C P2 (F1b): a non-axial brush's bounds from windings in a brush-local frame; the frame is kept
	// for ConvertBrushSides
	idBrushFrame localFrame;	//puncho - Phase 2C P2.1: the frame rule is idlib's (geometry/BrushFrame.h)
	idPlane* localPlanes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( localPlanes[0] ) );
	const bool local = cm_brushLocalWindings.GetBool() && CM_BrushLocalFrame( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, localPlanes );
	if( primitiveNum >= 0 && primitiveNum < cm_brushFrames.Num() )
	{
		cmBrushFrame_t& slot = cm_brushFrames[primitiveNum];
		slot.brush = mapBrush;
		slot.local = local;
		slot.frame = localFrame;
	}
	//puncho end
	//puncho start - Phase 2C P2.2: the local planes kept in double for the bounds windings
	idDPlane* dPlanes = NULL;
	if( local && cm_brushWindingsDouble.GetBool() )
	{
		dPlanes = ( idDPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( dPlanes[0] ) );
		CM_LocalPlanesDouble( mapBrush, originOffset, planes, mapBrush->GetNumSides(), localFrame, dPlanes );
	}
	//puncho end

	// we are only getting the bounds for the brush so there's no need
	// to create a winding for the last brush side
	for( i = 0; i < mapBrush->GetNumSides() - 1; i++ )
	{
		mapSide = mapBrush->GetSide( i );
		material = declManager->FindMaterial( mapSide->GetMaterial() );
		contents |= ( material->GetContentFlags() & CONTENTS_REMOVE_UTIL );
		//puncho start - Phase 2C P2 (F1b)
		if( local )
		{
			//puncho start - Phase 2C P2.2: in double (the points come back in world coordinates), the float clip below only
			// if a clip overflows
			if( dPlanes != NULL && CM_LocalWindingDouble( dPlanes, mapBrush->GetNumSides(), i, NULL, localFrame, w ) )
			{
				for( j = 0; j < w.GetNumPoints(); j++ )
				{
					bounds.AddPoint( w[j].ToVec3() );
				}
				continue;
			}
			//puncho end
			w.BaseForPlane( -localPlanes[i], localFrame.HalfSize() );
			for( j = 0; j < mapBrush->GetNumSides() && w.GetNumPoints(); j++ )
			{
				if( i == j )
				{
					continue;
				}
				w.ClipInPlace( -localPlanes[j], 0 );
			}
			for( j = 0; j < w.GetNumPoints(); j++ )
			{
				bounds.AddPoint( localFrame.Centre() + w[j].ToVec3() );
			}
			continue;
		}
		//puncho end
		w.BaseForPlane( -planes[i] );
		for( j = 0; j < mapBrush->GetNumSides() && w.GetNumPoints(); j++ )
		{
			if( i == j )
			{
				continue;
			}
			w.ClipInPlace( -planes[j], 0 );
		}

		for( j = 0; j < w.GetNumPoints(); j++ )
		{
			bounds.AddPoint( w[j].ToVec3() );
		}
	}
	if( !contents )
	{
		return;
	}
	// create brush for position test
	brush = AllocBrush( model, mapBrush->GetNumSides() );
	brush->checkIndex = -1;
	brush->contents = contents;
	brush->material = material;
	brush->primitiveNum = primitiveNum;
	brush->bounds = bounds;
	brush->numPlanes = mapBrush->GetNumSides();
	for( i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		brush->planes[i] = planes[i];
	}
	AddBrushToNode( model, model->node, brush );
}

// RB begin
void idCollisionModelManagerLocal::ConvertMesh( cm_model_t* model, const MapPolygonMesh* mesh, int primitiveNum )
{
	const idList<idDrawVert>& verts = mesh->GetDrawVerts();

	int numVerts = 0;

	idFixedWinding w;
	for( int i = 0; i < mesh->GetNumPolygons(); i++ )
	{
		const MapPolygon& poly = mesh->GetFace( i );

		const idMaterial* material = declManager->FindMaterial( poly.GetMaterial() );

		const idList<int>& indexes = poly.GetIndexes();

		w.SetNumPoints( indexes.Num() );

		//for( int j = indexes.Num() -1; j >= 0; j-- )

		for( int j = 0; j < indexes.Num(); j++ )
		{
			int index = indexes[j];

			// reverse order
			w[ indexes.Num() - 1 - j ] = verts[index].xyz;
		}

		if( w.GetNumPoints() )
		{
			idPlane plane;
			w.GetPlane( plane );

			PolygonFromWinding( model, &w, -plane, material, primitiveNum );
		}
	}
}
// RB end

/*
================
CM_CountNodeBrushes
================
*/
static int CM_CountNodeBrushes( const cm_node_t* node )
{
	int count;
	cm_brushRef_t* bref;

	count = 0;
	for( bref = node->brushes; bref; bref = bref->next )
	{
		count++;
	}
	return count;
}

/*
================
CM_R_GetModelBounds
================
*/
static void CM_R_GetNodeBounds( idBounds* bounds, cm_node_t* node )
{
	cm_polygonRef_t* pref;
	cm_brushRef_t* bref;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			bounds->AddPoint( pref->p->bounds[0] );
			bounds->AddPoint( pref->p->bounds[1] );
		}
		for( bref = node->brushes; bref; bref = bref->next )
		{
			bounds->AddPoint( bref->b->bounds[0] );
			bounds->AddPoint( bref->b->bounds[1] );
		}
		if( node->planeType == -1 )
		{
			break;
		}
		CM_R_GetNodeBounds( bounds, node->children[1] );
		node = node->children[0];
	}
}

/*
================
CM_GetNodeBounds
================
*/
void CM_GetNodeBounds( idBounds* bounds, cm_node_t* node )
{
	bounds->Clear();
	CM_R_GetNodeBounds( bounds, node );
	if( bounds->IsCleared() )
	{
		bounds->Zero();
	}
}

/*
================
CM_GetNodeContents
================
*/
int CM_GetNodeContents( cm_node_t* node )
{
	int contents;
	cm_polygonRef_t* pref;
	cm_brushRef_t* bref;

	contents = 0;
	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			contents |= pref->p->contents;
		}
		for( bref = node->brushes; bref; bref = bref->next )
		{
			contents |= bref->b->contents;
		}
		if( node->planeType == -1 )
		{
			break;
		}
		contents |= CM_GetNodeContents( node->children[1] );
		node = node->children[0];
	}
	return contents;
}

/*
==================
idCollisionModelManagerLocal::RemapEdges_r
==================
*/
void idCollisionModelManagerLocal::RemapEdges_r( cm_node_t* node, int* edgeRemap, cmVisitedSet_t& visited )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	int i;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			// if we checked this polygon already
			if( !visited.Visit( p ) )
			{
				continue;
			}
			for( i = 0; i < p->numEdges; i++ )
			{
				if( p->edges[i] < 0 )
				{
					p->edges[i] = -edgeRemap[ abs( p->edges[i] ) ];
				}
				else
				{
					p->edges[i] = edgeRemap[ p->edges[i] ];
				}
			}
		}
		if( node->planeType == -1 )
		{
			break;
		}

		RemapEdges_r( node->children[1], edgeRemap, visited );
		node = node->children[0];
	}
}

/*
==================
idCollisionModelManagerLocal::RemapEdges
==================
*/
void idCollisionModelManagerLocal::RemapEdges( cm_node_t* node, int* edgeRemap, int expectedPolygons )
{
	if( node == NULL )
	{
		return;
	}
	cmVisitedSet_t visited;
	visited.Reserve( expectedPolygons );
	RemapEdges_r( node, edgeRemap, visited );
}

/*
==================
idCollisionModelManagerLocal::OptimizeArrays

  due to polygon merging and polygon removal the vertex and edge array
  can have a lot of unused entries.
==================
*/
void idCollisionModelManagerLocal::OptimizeArrays( cm_model_t* model )
{
	int i, newNumVertices, newNumEdges, *v;
	int* remap;
	cm_edge_t* oldEdges;
	cm_vertex_t* oldVertices;

	remap = ( int* ) Mem_ClearedAlloc( Max( model->numVertices, model->numEdges ) * sizeof( int ), TAG_COLLISION );
	// get all used vertices
	for( i = 0; i < model->numEdges; i++ )
	{
		remap[ model->edges[i].vertexNum[0] ] = true;
		remap[ model->edges[i].vertexNum[1] ] = true;
	}
	// create remap index and move vertices
	newNumVertices = 0;
	for( i = 0; i < model->numVertices; i++ )
	{
		if( remap[ i ] )
		{
			remap[ i ] = newNumVertices;
			model->vertices[ newNumVertices ] = model->vertices[ i ];
			newNumVertices++;
		}
	}
	model->numVertices = newNumVertices;
	// change edge vertex indexes
	for( i = 1; i < model->numEdges; i++ )
	{
		v = model->edges[i].vertexNum;
		v[0] = remap[ v[0] ];
		v[1] = remap[ v[1] ];
	}

	// create remap index and move edges
	newNumEdges = 1;
	for( i = 1; i < model->numEdges; i++ )
	{
		// if the edge is used
		if( model->edges[ i ].numUsers )
		{
			remap[ i ] = newNumEdges;
			model->edges[ newNumEdges ] = model->edges[ i ];
			newNumEdges++;
		}
	}
	// change polygon edge indexes
	RemapEdges( model->node, remap, model->numPolygons );
	model->numEdges = newNumEdges;

	Mem_Free( remap );

	// realloc vertices
	oldVertices = model->vertices;
	model->maxVertices = model->numVertices;
	model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->numVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	if( oldVertices )
	{
		memcpy( model->vertices, oldVertices, model->numVertices * sizeof( cm_vertex_t ) );
		Mem_Free( oldVertices );
	}

	// realloc edges
	oldEdges = model->edges;
	model->maxEdges = model->numEdges;
	model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->numEdges * sizeof( cm_edge_t ), TAG_COLLISION );
	if( oldEdges )
	{
		memcpy( model->edges, oldEdges, model->numEdges * sizeof( cm_edge_t ) );
		Mem_Free( oldEdges );
	}
}

/*
===============================================================================

Polygon ids

OQ-B4: a contact with a model polygon (CONTACT_TRMVERTEX, and CONTACT_TRMEDGE, the position test's trm edge in a polygon)
names it in modelFeature by an id, its index in polygonsById. It was the polygon's address cast to int,
which a 64-bit build truncates. The ids are rebuilt at every load and never stored, so no file changes;
the address hash stands in for an id field, since a bigger cm_polygon_t would change the polygonMemory
that the .cm and .bcm files record.

===============================================================================
*/

//puncho start - OQ-B4
/*
================
CM_PolygonIdKey

The low bits of a polygon address are alignment. A multiply by the golden ratio mixes every address bit into the high
half of the product, and the key is that half, which the hash then masks to its size.
================
*/
static ID_INLINE int CM_PolygonIdKey( const cm_polygon_t* p )
{
	return ( int )( ( ( uint64 )( uintptr_t )p * 0x9E3779B97F4A7C15ULL ) >> 32 );
}

/*
================
idCollisionModelManagerLocal::AllocPolygonIds
================
*/
void idCollisionModelManagerLocal::AllocPolygonIds( cm_model_t* model, int numPolygons ) const
{
	numPolygons = Max( numPolygons, 1 );
	Mem_Free( model->polygonsById );
	model->polygonsById = ( cm_polygon_t** ) Mem_ClearedAlloc( numPolygons * sizeof( cm_polygon_t* ), TAG_COLLISION );
	model->maxPolygonIds = numPolygons;
	model->numPolygonIds = 0;
	model->polygonIdHash.Clear( idMath::CeilPowerOfTwo( numPolygons ), numPolygons );
}

/*
================
idCollisionModelManagerLocal::AddPolygonId
================
*/
void idCollisionModelManagerLocal::AddPolygonId( cm_model_t* model, cm_polygon_t* p ) const
{
	if( model->numPolygonIds >= model->maxPolygonIds )
	{
		common->Error( "AddPolygonId: model '%s' has more polygons than its %d ids", model->GetName(), model->maxPolygonIds );
	}
	model->polygonsById[ model->numPolygonIds ] = p;
	model->polygonIdHash.Add( CM_PolygonIdKey( p ), model->numPolygonIds );
	model->numPolygonIds++;
}

/*
================
idCollisionModelManagerLocal::NumberPolygons_r

The walk of BuildUniqueLists in WriteBinaryModelToFile: a node's references in list order, then children[0],
then children[1], each polygon numbered where it is first seen. It leaves every checkcount alone, since the
.bcm stores them.
================
*/
void idCollisionModelManagerLocal::NumberPolygons_r( cm_model_t* model, cm_node_t* node )
{
	for( cm_polygonRef_t* pref = node->polygons; pref != NULL; pref = pref->next )
	{
		if( PolygonId( model, pref->p ) == -1 )
		{
			AddPolygonId( model, pref->p );
		}
	}
	if( node->planeType != -1 )
	{
		NumberPolygons_r( model, node->children[0] );
		NumberPolygons_r( model, node->children[1] );
	}
}

/*
================
idCollisionModelManagerLocal::NumberPolygons

For a model whose polygons are final: built (FinishModel) or parsed from a .cm file. A model read from a .bcm
takes each polygon's file index instead, which is the same id.
================
*/
void idCollisionModelManagerLocal::NumberPolygons( cm_model_t* model )
{
	AllocPolygonIds( model, model->numPolygons );
	if( model->node != NULL )
	{
		NumberPolygons_r( model, model->node );
	}
}

/*
================
idCollisionModelManagerLocal::PolygonId

-1 for a polygon the model never numbered.
================
*/
int idCollisionModelManagerLocal::PolygonId( const cm_model_t* model, const cm_polygon_t* p ) const
{
	if( model->fileSlab != NULL )
	{
		int lo = 0;
		int hi = model->numPolygonIds - 1;
		const uintptr_t target = ( uintptr_t )p;
		while( lo <= hi )
		{
			const int mid = lo + ( ( hi - lo ) >> 1 );
			const uintptr_t addr = ( uintptr_t )model->polygonsById[ mid ];
			if( addr == target )
			{
				return mid;
			}
			if( addr < target )
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid - 1;
			}
		}
		return -1;
	}
	for( int id = model->polygonIdHash.First( CM_PolygonIdKey( p ) ); id != -1; id = model->polygonIdHash.Next( id ) )
	{
		if( model->polygonsById[ id ] == p )
		{
			return id;
		}
	}
	return -1;
}
//puncho end

/*
================
idCollisionModelManagerLocal::FinishModel
================
*/
void idCollisionModelManagerLocal::FinishModel( cm_model_t* model )
{
	// try to merge polygons
	MergeTreePolygons( model, model->node );
	// find internal edges (no mesh can ever collide with internal edges)
	FindInternalEdges( model, model->node );
	// calculate edge normals
	CalculateEdgeNormals( model, model->node );

	//common->Printf( "%s vertex hash spread is %d\n", model->name.c_str(), cm_vertexHash->GetSpread() );
	//common->Printf( "%s edge hash spread is %d\n", model->name.c_str(), cm_edgeHash->GetSpread() );

	// remove all unused vertices and edges
	OptimizeArrays( model );
	// get model bounds from brush and polygon bounds
	CM_GetNodeBounds( &model->bounds, model->node );
	// get model contents
	model->contents = CM_GetNodeContents( model->node );
	// total memory used by this model
	model->usedMemory = model->numVertices * sizeof( cm_vertex_t ) +
						model->numEdges * sizeof( cm_edge_t ) +
						model->polygonMemory +
						model->brushMemory +
						model->numNodes * sizeof( cm_node_t ) +
						model->numPolygonRefs * sizeof( cm_polygonRef_t ) +
						model->numBrushRefs * sizeof( cm_brushRef_t );

	NumberPolygons( model );	//puncho - OQ-B4: after the merges, when the polygons are final
	AssignCheckIndices( model );
}

static const byte BCM_VERSION = 100;
static const unsigned int BCM_MAGIC = ( 'B' << 24 ) | ( 'C' << 16 ) | ( 'M' << 16 ) | BCM_VERSION;

/*
================
idCollisionModelManagerLocal::LoadLegacyBinaryModelFromFile

Hardened read-only loader for retail 0x424F0064 .bcm/.bcmodel streams.
Validates every read, count, index, and iterative tree structure so corrupt
streams cleanly return NULL with zero crashes, leaks, or debug asserts.
================
*/
cm_model_t* idCollisionModelManagerLocal::LoadLegacyBinaryModelFromFile( idFile* file, ID_TIME_T sourceTimeStamp, bool checkTimestamp )
{
	if( file == NULL )
	{
		return NULL;
	}

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) || magic != BCM_MAGIC )
	{
		return NULL;
	}

	ID_TIME_T storedTimeStamp = FILE_NOT_FOUND_TIMESTAMP;
	if( file->ReadBig( storedTimeStamp ) != sizeof( storedTimeStamp ) )
	{
		return NULL;
	}

	// RB: source might be from .resources, so we ignore the time stamp and assume a release build
	if( checkTimestamp && !fileSystem->InProductionMode() && ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 ) && ( sourceTimeStamp != storedTimeStamp ) )
	{
		return NULL;
	}
	// RB end

	idStr modelName;
	if( !CacheFile_ReadString( file, modelName, MAX_OSPATH ) )
	{
		return NULL;
	}

	idBounds bounds;
	int contents = 0;
	byte isConvexByte = 0;
	int expectedVertices = 0;
	int expectedEdges = 0;
	int expectedPolygons = 0;
	int expectedBrushes = 0;
	int expectedNodes = 0;
	int expectedBrushRefs = 0;
	int expectedPolygonRefs = 0;
	int numInternalEdges = 0;
	int numSharpEdges = 0;
	int numRemovedPolys = 0;
	int numMergedPolys = 0;

	if( file->ReadBig( bounds ) != sizeof( bounds ) ||
		file->ReadBig( contents ) != sizeof( contents ) ||
		file->Read( &isConvexByte, sizeof( isConvexByte ) ) != ( int )sizeof( isConvexByte ) ||
		file->ReadBig( expectedVertices ) != sizeof( expectedVertices ) ||
		file->ReadBig( expectedEdges ) != sizeof( expectedEdges ) ||
		file->ReadBig( expectedPolygons ) != sizeof( expectedPolygons ) ||
		file->ReadBig( expectedBrushes ) != sizeof( expectedBrushes ) ||
		file->ReadBig( expectedNodes ) != sizeof( expectedNodes ) ||
		file->ReadBig( expectedBrushRefs ) != sizeof( expectedBrushRefs ) ||
		file->ReadBig( expectedPolygonRefs ) != sizeof( expectedPolygonRefs ) ||
		file->ReadBig( numInternalEdges ) != sizeof( numInternalEdges ) ||
		file->ReadBig( numSharpEdges ) != sizeof( numSharpEdges ) ||
		file->ReadBig( numRemovedPolys ) != sizeof( numRemovedPolys ) ||
		file->ReadBig( numMergedPolys ) != sizeof( numMergedPolys ) )
	{
		return NULL;
	}

	// Sanity bounds against remaining stream bytes before any heap allocation
	if( !CacheFile_Fits( file, expectedVertices, 24, 10000000 ) ||
		!CacheFile_Fits( file, expectedEdges, 36, 10000000 ) ||
		!CacheFile_Fits( file, expectedPolygons, 56, 10000000 ) ||
		!CacheFile_Fits( file, expectedBrushes, 44, 10000000 ) ||
		expectedNodes < 0 || expectedNodes >= 10000000 ||
		!CacheFile_Fits( file, expectedNodes, 16, 10000000 ) ||
		!CacheFile_Fits( file, expectedPolygonRefs, 4, 50000000 ) ||
		!CacheFile_Fits( file, expectedBrushRefs, 4, 50000000 ) )
	{
		return NULL;
	}

	cm_model_t* model = AllocModel();
	model->name = modelName;
	model->bounds = bounds;
	model->contents = contents;
	model->isConvex = ( isConvexByte != 0 );
	model->numInternalEdges = numInternalEdges;
	model->numSharpEdges = numSharpEdges;
	model->numRemovedPolys = numRemovedPolys;
	model->numMergedPolys = numMergedPolys;

	idList< cm_polygon_t* > polys;
	idList< cm_brush_t* > brushes;

	// Cleanly releases all allocated polygons/brushes without traversing a potentially corrupt tree
	auto failCleanup = [&]() -> cm_model_t*
	{
		model->node = NULL;
		for( int i = 0; i < polys.Num(); i++ )
		{
			if( polys[ i ] != NULL )
			{
				FreePolygon( model, polys[ i ] );
				polys[ i ] = NULL;
			}
		}
		for( int i = 0; i < brushes.Num(); i++ )
		{
			if( brushes[ i ] != NULL )
			{
				FreeBrush( model, brushes[ i ] );
				brushes[ i ] = NULL;
			}
		}
		FreeModel( model );
		return NULL;
	};

	model->maxVertices = expectedVertices;
	model->numVertices = expectedVertices;
	if( expectedVertices > 0 )
	{
		model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( ( size_t )expectedVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
		for( int i = 0; i < expectedVertices; i++ )
		{
			unsigned int dummyCheck = 0u;
			unsigned int dummySide = 0u;
			unsigned int dummySideSet = 0u;
			if( file->ReadBig( model->vertices[ i ].p ) != sizeof( model->vertices[ i ].p ) ||
				file->ReadBig( dummyCheck ) != sizeof( dummyCheck ) ||
				file->ReadBig( dummySide ) != sizeof( dummySide ) ||
				file->ReadBig( dummySideSet ) != sizeof( dummySideSet ) )
			{
				return failCleanup();
			}
		}
	}

	model->maxEdges = expectedEdges;
	model->numEdges = expectedEdges;
	if( expectedEdges > 0 )
	{
		model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( ( size_t )expectedEdges * sizeof( cm_edge_t ), TAG_COLLISION );
		for( int i = 0; i < expectedEdges; i++ )
		{
			unsigned int dummyCheck = 0u;
			unsigned int dummySide = 0u;
			unsigned int dummySideSet = 0u;
			if( file->ReadBig( dummyCheck ) != sizeof( dummyCheck ) ||
				file->ReadBig( model->edges[ i ].internal ) != sizeof( model->edges[ i ].internal ) ||
				file->ReadBig( model->edges[ i ].numUsers ) != sizeof( model->edges[ i ].numUsers ) ||
				file->ReadBig( dummySide ) != sizeof( dummySide ) ||
				file->ReadBig( dummySideSet ) != sizeof( dummySideSet ) ||
				file->ReadBig( model->edges[ i ].vertexNum[ 0 ] ) != sizeof( model->edges[ i ].vertexNum[ 0 ] ) ||
				file->ReadBig( model->edges[ i ].vertexNum[ 1 ] ) != sizeof( model->edges[ i ].vertexNum[ 1 ] ) ||
				file->ReadBig( model->edges[ i ].normal ) != sizeof( model->edges[ i ].normal ) )
			{
				return failCleanup();
			}

			const int v0 = model->edges[ i ].vertexNum[ 0 ];
			const int v1 = model->edges[ i ].vertexNum[ 1 ];
			if( expectedVertices > 0 )
			{
				if( v0 < 0 || v0 >= expectedVertices || v1 < 0 || v1 >= expectedVertices )
				{
					return failCleanup();
				}
			}
			else
			{
				// Allow only dummy edge 0 (0, 0) on 0-vertex models (matching OptimizeArrays)
				if( !( i == 0 && v0 == 0 && v1 == 0 ) )
				{
					return failCleanup();
				}
			}
		}
	}

	int diskPolyMem = 0;
	if( file->ReadBig( diskPolyMem ) != sizeof( diskPolyMem ) || diskPolyMem < 0 )
	{
		return failCleanup();
	}
	{
		const size_t ptrBoost = ( sizeof( idMaterial* ) > sizeof( int ) )
			? ( sizeof( idMaterial* ) - sizeof( int ) ) * ( size_t )expectedPolygons
			: 0u;
		const size_t alignBoost = ( size_t )expectedPolygons * alignof( cm_polygon_t );
		const size_t maxBlock = ( size_t )INT_MAX - sizeof( cm_polygonBlock_t );
		if( ( size_t )diskPolyMem > maxBlock ||
			ptrBoost > maxBlock - ( size_t )diskPolyMem ||
			alignBoost > maxBlock - ( size_t )diskPolyMem - ptrBoost )
		{
			return failCleanup();
		}
		const size_t allocPolyMem = ( size_t )diskPolyMem + ptrBoost + alignBoost;
		if( allocPolyMem > 0 )
		{
			model->polygonBlock = ( cm_polygonBlock_t* ) Mem_ClearedAlloc( sizeof( cm_polygonBlock_t ) + allocPolyMem, TAG_COLLISION );
			model->polygonBlock->bytesRemaining = ( int )allocPolyMem;
			model->polygonBlock->next = ( ( byte* ) model->polygonBlock ) + sizeof( cm_polygonBlock_t );
			model->polygonBlock->end = model->polygonBlock->next + allocPolyMem;
		}
	}

	int diskBrushMem = 0;
	if( file->ReadBig( diskBrushMem ) != sizeof( diskBrushMem ) || diskBrushMem < 0 )
	{
		return failCleanup();
	}
	{
		const size_t ptrBoost = ( sizeof( idMaterial* ) > sizeof( int ) )
			? ( sizeof( idMaterial* ) - sizeof( int ) ) * ( size_t )expectedBrushes
			: 0u;
		const size_t alignBoost = ( size_t )expectedBrushes * alignof( cm_brush_t );
		const size_t maxBlock = ( size_t )INT_MAX - sizeof( cm_brushBlock_t );
		if( ( size_t )diskBrushMem > maxBlock ||
			ptrBoost > maxBlock - ( size_t )diskBrushMem ||
			alignBoost > maxBlock - ( size_t )diskBrushMem - ptrBoost )
		{
			return failCleanup();
		}
		const size_t allocBrushMem = ( size_t )diskBrushMem + ptrBoost + alignBoost;
		if( allocBrushMem > 0 )
		{
			model->brushBlock = ( cm_brushBlock_t* ) Mem_ClearedAlloc( sizeof( cm_brushBlock_t ) + allocBrushMem, TAG_COLLISION );
			model->brushBlock->bytesRemaining = ( int )allocBrushMem;
			model->brushBlock->next = ( ( byte* ) model->brushBlock ) + sizeof( cm_brushBlock_t );
			model->brushBlock->end = model->brushBlock->next + allocBrushMem;
		}
	}

	int numMaterials = 0;
	if( file->ReadBig( numMaterials ) != sizeof( numMaterials ) || !CacheFile_Fits( file, numMaterials, 4, 1000000 ) )
	{
		return failCleanup();
	}

	idList< const idMaterial* > materials;
	materials.SetNum( numMaterials );
	idStr materialName;
	for( int i = 0; i < materials.Num(); i++ )
	{
		if( !CacheFile_ReadString( file, materialName, MAX_OSPATH ) )
		{
			return failCleanup();
		}
		if( materialName.IsEmpty() )
		{
			materials[ i ] = NULL;
		}
		else
		{
			materials[ i ] = declManager->FindMaterial( materialName );
		}
	}

	// Reset counters before AllocPolygon / AllocBrush so numPolygons / polygonMemory are exact
	model->numPolygons = 0;
	model->polygonMemory = 0;
	model->numBrushes = 0;
	model->brushMemory = 0;

	polys.SetNum( expectedPolygons );
	for( int i = 0; i < expectedPolygons; i++ )
	{
		polys[ i ] = NULL;
	}
	brushes.SetNum( expectedBrushes );
	for( int i = 0; i < expectedBrushes; i++ )
	{
		brushes[ i ] = NULL;
	}

	for( int i = 0; i < expectedPolygons; i++ )
	{
		int materialIndex = 0;
		int numEdges = 0;
		if( file->ReadBig( materialIndex ) != sizeof( materialIndex ) ||
			file->ReadBig( numEdges ) != sizeof( numEdges ) )
		{
			return failCleanup();
		}
		if( materialIndex < -1 || materialIndex >= materials.Num() )
		{
			return failCleanup();
		}
		if( numEdges < 0 || numEdges > CM_MAX_POLYGON_EDGES ||
			!CacheFile_Fits( file, numEdges, 4, CM_MAX_POLYGON_EDGES ) )
		{
			numPolygonsRefused++;
			common->Warning( "collision polygon has %d edges (maximum %d), rejecting binary model", numEdges, CM_MAX_POLYGON_EDGES );
			return failCleanup();
		}
		cm_polygon_t* poly = AllocPolygon( model, numEdges );
		polys[ i ] = poly;
		poly->numEdges = numEdges;
		poly->material = ( materialIndex >= 0 ) ? materials[ materialIndex ] : NULL;
		unsigned int dummyCheck = 0u;
		if( file->ReadBig( poly->bounds ) != sizeof( poly->bounds ) ||
			file->ReadBig( dummyCheck ) != sizeof( dummyCheck ) ||
			file->ReadBig( poly->contents ) != sizeof( poly->contents ) ||
			file->ReadBig( poly->plane ) != sizeof( poly->plane ) )
		{
			return failCleanup();
		}
		poly->checkIndex = -1;
		if( numEdges > 0 )
		{
			if( file->ReadBigArray( poly->edges, numEdges ) != ( size_t )numEdges * sizeof( poly->edges[ 0 ] ) )
			{
				return failCleanup();
			}
			for( int e = 0; e < numEdges; e++ )
			{
				const int edgeNum = poly->edges[ e ];
				if( edgeNum == INT32_MIN || abs( edgeNum ) >= expectedEdges )
				{
					return failCleanup();
				}
			}
		}
	}

	for( int i = 0; i < expectedBrushes; i++ )
	{
		int materialIndex = 0;
		int numPlanes = 0;
		if( file->ReadBig( materialIndex ) != sizeof( materialIndex ) ||
			file->ReadBig( numPlanes ) != sizeof( numPlanes ) )
		{
			return failCleanup();
		}
		if( materialIndex < -1 || materialIndex >= materials.Num() )
		{
			return failCleanup();
		}
		if( numPlanes < 0 || numPlanes > CM_MAX_BRUSH_PLANES ||
			!CacheFile_Fits( file, numPlanes, 16, CM_MAX_BRUSH_PLANES ) )
		{
			return failCleanup();
		}
		cm_brush_t* brush = AllocBrush( model, numPlanes );
		brushes[ i ] = brush;
		brush->numPlanes = numPlanes;
		brush->material = ( materialIndex >= 0 ) ? materials[ materialIndex ] : NULL;
		unsigned int dummyCheck = 0u;
		if( file->ReadBig( dummyCheck ) != sizeof( dummyCheck ) ||
			file->ReadBig( brush->bounds ) != sizeof( brush->bounds ) ||
			file->ReadBig( brush->contents ) != sizeof( brush->contents ) ||
			file->ReadBig( brush->primitiveNum ) != sizeof( brush->primitiveNum ) )
		{
			return failCleanup();
		}
		brush->checkIndex = -1;
		if( numPlanes > 0 )
		{
			if( file->ReadBigArray( brush->planes, numPlanes ) != ( size_t )numPlanes * sizeof( brush->planes[ 0 ] ) )
			{
				return failCleanup();
			}
		}
	}

	// Iterative bounded-stack BSP node reconstruction (no recursion, exact P2b.7.0 ref order).
	// Retail .bcm files stored odd actualNodes (ParseNodes counted root); retail .bcmodel files
	// from old LoadRenderModel stored even (actualNodes - 1) because root was not counted.
	// Reject 0-node truncated files so model->node is never NULL (PointNode/TrmFromModel invariant).
	if( expectedNodes == 0 && CacheFile_BytesLeft( file ) == 0 )
	{
		return failCleanup();
	}
	{
		const int maxAllowedNodes = ( ( expectedNodes & 1 ) == 0 ) ? ( expectedNodes + 1 ) : expectedNodes;
		const int nodeBlockSize = Max( 1, maxAllowedNodes );
		const int polyRefBlockSize = Max( 1, expectedPolygonRefs );
		const int brushRefBlockSize = Max( 1, expectedBrushRefs );

		model->node = AllocNode( model, nodeBlockSize );
		model->node->planeType = -1;
		model->node->planeDist = 0.0f;
		model->node->polygons = NULL;
		model->node->brushes = NULL;
		model->node->parent = NULL;
		model->node->children[ 0 ] = NULL;
		model->node->children[ 1 ] = NULL;

		int nodesUsed = 1;
		int polyRefsRead = 0;
		int brushRefsRead = 0;

		struct legacyNodeEntry_t
		{
			cm_node_t* node;
			int depth;
		};
		idList< legacyNodeEntry_t > nodeStack;
		nodeStack.Append( { model->node, 0 } );

		while( nodeStack.Num() > 0 )
		{
			const legacyNodeEntry_t curEntry = nodeStack[ nodeStack.Num() - 1 ];
			nodeStack.SetNum( nodeStack.Num() - 1 );
			if( curEntry.depth > CM_MAX_BSP_TREE_DEPTH )
			{
				return failCleanup();
			}
			cm_node_t* node = curEntry.node;

			int planeType = -1;
			float planeDist = 0.0f;
			if( file->ReadBig( planeType ) != sizeof( planeType ) ||
				file->ReadBig( planeDist ) != sizeof( planeDist ) )
			{
				return failCleanup();
			}
			if( planeType < -1 || planeType > 2 )
			{
				return failCleanup();
			}
			node->planeDist = planeDist;

			// Preserve exact P2b.7.0 head-to-tail polygon reference order
			cm_polygonRef_t** polygonTail = &node->polygons;
			for( ;; )
			{
				int idx = -1;
				if( file->ReadBig( idx ) != sizeof( idx ) )
				{
					return failCleanup();
				}
				if( idx == -1 )
				{
					break;
				}
				if( idx < 0 || idx >= polys.Num() || polyRefsRead >= expectedPolygonRefs )
				{
					return failCleanup();
				}
				cm_polygonRef_t* pref = AllocPolygonReference( model, polyRefBlockSize );
				pref->p = polys[ idx ];
				pref->next = NULL;
				*polygonTail = pref;
				polygonTail = &pref->next;
				polyRefsRead++;
			}

			// Preserve exact P2b.7.0 head-to-tail brush reference order
			cm_brushRef_t** brushTail = &node->brushes;
			for( ;; )
			{
				int idx = -1;
				if( file->ReadBig( idx ) != sizeof( idx ) )
				{
					return failCleanup();
				}
				if( idx == -1 )
				{
					break;
				}
				if( idx < 0 || idx >= brushes.Num() || brushRefsRead >= expectedBrushRefs )
				{
					return failCleanup();
				}
				cm_brushRef_t* bref = AllocBrushReference( model, brushRefBlockSize );
				bref->b = brushes[ idx ];
				bref->next = NULL;
				*brushTail = bref;
				brushTail = &bref->next;
				brushRefsRead++;
			}

			if( planeType != -1 )
			{
				if( nodesUsed > maxAllowedNodes - 2 || curEntry.depth >= CM_MAX_BSP_TREE_DEPTH )
				{
					return failCleanup();
				}
				cm_node_t* child0 = AllocNode( model, nodeBlockSize );
				cm_node_t* child1 = AllocNode( model, nodeBlockSize );
				child0->planeType = -1;
				child0->planeDist = 0.0f;
				child0->polygons = NULL;
				child0->brushes = NULL;
				child0->parent = node;
				child0->children[ 0 ] = NULL;
				child0->children[ 1 ] = NULL;

				child1->planeType = -1;
				child1->planeDist = 0.0f;
				child1->polygons = NULL;
				child1->brushes = NULL;
				child1->parent = node;
				child1->children[ 0 ] = NULL;
				child1->children[ 1 ] = NULL;

				node->planeType = planeType;
				node->children[ 0 ] = child0;
				node->children[ 1 ] = child1;
				nodesUsed += 2;

				// Push child1 first so child0 is popped and read first (pre-order)
				nodeStack.Append( { child1, curEntry.depth + 1 } );
				nodeStack.Append( { child0, curEntry.depth + 1 } );
			}
			else
			{
				node->planeType = -1;
			}
		}

		if( polyRefsRead != expectedPolygonRefs || brushRefsRead != expectedBrushRefs || nodesUsed != maxAllowedNodes )
		{
			return failCleanup();
		}

		model->numNodes = nodesUsed;
		model->numPolygonRefs = polyRefsRead;
		model->numBrushRefs = brushRefsRead;
	}

	//puncho start - OQ-B4: the writer stores the polygons in NumberPolygons' order, so the file index is the id. The tree
	// reference lists keep the written order (P2b.7.0); polygon IDs stay in file order.
	AllocPolygonIds( model, polys.Num() );
	for( int i = 0; i < polys.Num(); i++ )
	{
		AddPolygonId( model, polys[ i ] );
	}
	//puncho end
	AssignCheckIndices( model );

	model->usedMemory = model->numVertices * sizeof( cm_vertex_t ) +
						model->numEdges * sizeof( cm_edge_t ) +
						model->polygonMemory +
						model->brushMemory +
						model->numNodes * sizeof( cm_node_t ) +
						model->numPolygonRefs * sizeof( cm_polygonRef_t ) +
						model->numBrushRefs * sizeof( cm_brushRef_t );
	return model;
}

/*
================
idCollisionModelManagerLocal::LoadBinaryModelFromFile
================
*/
cm_model_t* idCollisionModelManagerLocal::LoadBinaryModelFromFile( idFile* file, ID_TIME_T sourceTimeStamp )
{
	return LoadLegacyBinaryModelFromFile( file, sourceTimeStamp, true );
}

/*
================
idCollisionModelManagerLocal::LoadBinaryModelWithSource
================
*/
cm_model_t* idCollisionModelManagerLocal::LoadBinaryModelWithSource( const char* fileName, const char* sourceRelPath, ID_TIME_T sourceTimeStamp, uint64 sourceLength, const char* expectedModelName )
{
	( void )sourceLength;

	idFileLocal file( fileSystem->OpenFileReadMemory( fileName ) );
	if( file == NULL )
	{
		return NULL;
	}

	resolvedFile_t cacheLoc;
	memset( &cacheLoc, 0, sizeof( cacheLoc ) );
	const bool located = fileSystem->LocateFile( fileName, cacheLoc, FSFLAG_SEARCH_DIRS );
	const bool cachedFromPack = located && ( cacheLoc.kind != 0 );
	const int cacheLayer = fileSystem->GetFileLayer( fileName );
	const char* cachedLooseOSPath = ( located && cacheLoc.kind == 0 && cacheLoc.osPath[ 0 ] != '\0' ) ? cacheLoc.osPath : NULL;

	int64 memLen = 0;
	const byte* memPtr = file->GetMemoryBuffer( &memLen );
	bool startsWithUbc = false;
	bool hasUbcHdr = false;
	ubcHeader_t hdr;
	memset( &hdr, 0, sizeof( hdr ) );

	if( memPtr != NULL )
	{
		if( memLen >= 4 && memcmp( memPtr, UBC_MAGIC, 4 ) == 0 )
		{
			startsWithUbc = true;
			if( memLen >= ( int64 )sizeof( ubcHeader_t ) )
			{
				memcpy( &hdr, memPtr, sizeof( hdr ) );
				hasUbcHdr = true;
			}
		}
	}
	else
	{
		byte sniff[ 4 ] = {};
		if( file->Read( sniff, 4 ) == 4 && memcmp( sniff, UBC_MAGIC, 4 ) == 0 )
		{
			startsWithUbc = true;
			file->Seek64( 0, FS_SEEK_SET );
			if( file->Read( &hdr, ( int )sizeof( hdr ) ) == ( int )sizeof( hdr ) )
			{
				hasUbcHdr = true;
			}
		}
		file->Seek64( 0, FS_SEEK_SET );
	}

	if( startsWithUbc )
	{
		bcCacheFreshness_t fresh;
		BC_EvaluateCacheFreshness( fileName, sourceRelPath, hasUbcHdr ? &hdr : NULL,
								   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
		if( !hasUbcHdr )
		{
			if( !fresh.deletedStaleLoose && !cachedFromPack && fresh.hasSource && cachedLooseOSPath != NULL )
			{
				FS_RemoveExplicitOSFile( cachedLooseOSPath );
			}
			return NULL;
		}
		if( !fresh.useCached )
		{
			return NULL;
		}
		// 2-arg LoadBinaryModel compatibility: when sourceRelPath == NULL but caller supplied a timestamp,
		// still enforce timestamp freshness in dev mode (not in production/packed fallback).
		if( sourceRelPath == NULL && !cachedFromPack && !fileSystem->InProductionMode() &&
			sourceTimeStamp != 0 && sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP &&
			hdr.sourceTimestamp != ( int64_t )sourceTimeStamp )
		{
			if( cachedLooseOSPath != NULL )
			{
				FS_RemoveExplicitOSFile( cachedLooseOSPath );
			}
			return NULL;
		}

		cm_model_t* loadedModel = NULL;
		int loadedCount = 0;
		idStr err;
		if( !LoadUbcCollisionModelsFromFile( file, CM_UBC_ASSET_MODEL, 0, &loadedModel, 1, loadedCount, &err ) ||
			loadedCount != 1 || loadedModel == NULL )
		{
			if( loadedModel != NULL )
			{
				FreeModel( loadedModel );
			}
			if( !cachedFromPack && fresh.hasSource && cachedLooseOSPath != NULL )
			{
				FS_RemoveExplicitOSFile( cachedLooseOSPath );
			}
			return NULL;
		}
		// Stem-collision guard for ALL UBC1 CMBM caches (including packed & InProductionMode)
		if( expectedModelName != NULL && expectedModelName[ 0 ] != '\0' &&
			idStr::IcmpPath( loadedModel->GetName(), expectedModelName ) != 0 )
		{
			FreeModel( loadedModel );
			if( !cachedFromPack && !fileSystem->InProductionMode() && fresh.hasSource && cachedLooseOSPath != NULL )
			{
				FS_RemoveExplicitOSFile( cachedLooseOSPath );
			}
			return NULL;
		}
		return loadedModel;
	}

	// Legacy 0x424F0064 retail fallback
	bcCacheFreshness_t fresh;
	BC_EvaluateCacheFreshness( fileName, sourceRelPath, NULL, cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
	if( fresh.useLegacyOrPackedFallback )
	{
		const bool checkLegacyTs = ( sourceRelPath == NULL && !cachedFromPack && !fileSystem->InProductionMode() &&
									 sourceTimeStamp != 0 && sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP );
		cm_model_t* legacyModel = LoadLegacyBinaryModelFromFile( file, sourceTimeStamp, checkLegacyTs );
		if( legacyModel != NULL && expectedModelName != NULL && expectedModelName[ 0 ] != '\0' &&
			!cachedFromPack && !fileSystem->InProductionMode() &&
			idStr::IcmpPath( legacyModel->GetName(), expectedModelName ) != 0 )
		{
			FreeModel( legacyModel );
			return NULL;
		}
		return legacyModel;
	}

	// Dev mode with loose source: honor bc_upgradeCaches (default 0 keeps valid legacy dev caches;
	// stale/corrupt/name-mismatched caches or bc_upgradeCaches 1 unlink and regenerate UBC1 'CMBM' v2).
	if( !cachedFromPack && fresh.hasSource && !bc_upgradeCaches.GetBool() )
	{
		const ID_TIME_T effTs = ( fresh.sourceTimestamp != 0 && fresh.sourceTimestamp != FILE_NOT_FOUND_TIMESTAMP )
									? fresh.sourceTimestamp
									: sourceTimeStamp;
		cm_model_t* legacyModel = LoadLegacyBinaryModelFromFile( file, effTs, true );
		if( legacyModel != NULL )
		{
			if( expectedModelName == NULL || expectedModelName[ 0 ] == '\0' ||
				idStr::IcmpPath( legacyModel->GetName(), expectedModelName ) == 0 )
			{
				return legacyModel;
			}
			FreeModel( legacyModel );
		}
	}

	if( !cachedFromPack && fresh.hasSource && cachedLooseOSPath != NULL )
	{
		FS_RemoveExplicitOSFile( cachedLooseOSPath );
	}
	return NULL;
}

/*
================
idCollisionModelManagerLocal::LoadBinaryModel
================
*/
cm_model_t* idCollisionModelManagerLocal::LoadBinaryModel( const char* fileName, ID_TIME_T sourceTimeStamp )
{
	return LoadBinaryModelWithSource( fileName, NULL, sourceTimeStamp, 0 );
}

//puncho start - TC1b: hashes only find indices; the list still assigns first-encounter numbering.
static int CM_WritePointerKey( const void* pointer, const idHashIndex& hash )
{
	const uint64 bits = ( uint64 )( uintptr_t )pointer;
	return hash.GenerateKey( ( int )( ( bits * 0x9E3779B97F4A7C15ULL ) >> 32 ) );
}

template< typename T >
static int CM_WriteFindIndex( const idList< T* >& list, const idHashIndex& hash, T* pointer )
{
	if( list.Num() < 64 )
	{
		return list.FindIndex( pointer );
	}
	for( int i = hash.First( CM_WritePointerKey( pointer, hash ) ); i != -1; i = hash.Next( i ) )
	{
		if( list[i] == pointer )
		{
			return i;
		}
	}
	return -1;
}

template< typename T >
static void CM_WriteAddUnique( idList< T* >& list, idHashIndex& hash, T* pointer )
{
	if( CM_WriteFindIndex( list, hash, pointer ) != -1 )
	{
		return;
	}
	const int index = list.Append( pointer );
	if( list.Num() == 64 )
	{
		// The first 63 entries use no hash allocation or initialization.
		for( int i = 0; i < list.Num(); i++ )
		{
			hash.Add( CM_WritePointerKey( list[i], hash ), i );
		}
	}
	else if( list.Num() > 64 )
	{
		hash.Add( CM_WritePointerKey( pointer, hash ), index );
	}
}
//puncho end

/*
================
idCollisionModelManagerLocal::WriteBinaryModel
================
*/
void idCollisionModelManagerLocal::WriteBinaryModelToFile( cm_model_t* model, idFile* file, ID_TIME_T sourceTimeStamp )
{

	file->WriteBig( BCM_MAGIC );
	file->WriteBig( sourceTimeStamp );
	file->WriteString( model->GetName() );
	file->WriteBig( model->bounds );
	file->WriteBig( model->contents );
	file->WriteBig( model->isConvex );
	file->WriteBig( model->numVertices );
	file->WriteBig( model->numEdges );
	file->WriteBig( model->numPolygons );
	file->WriteBig( model->numBrushes );
	file->WriteBig( model->numNodes );
	file->WriteBig( model->numBrushRefs );
	file->WriteBig( model->numPolygonRefs );
	file->WriteBig( model->numInternalEdges );
	file->WriteBig( model->numSharpEdges );
	file->WriteBig( model->numRemovedPolys );
	file->WriteBig( model->numMergedPolys );

	const unsigned int zeroU32 = 0u;
	for( int i = 0; i < model->numVertices; i++ )
	{
		file->WriteBig( model->vertices[i].p );
		file->WriteBig( zeroU32 );
		file->WriteBig( zeroU32 );
		file->WriteBig( zeroU32 );
	}
	for( int i = 0; i < model->numEdges; i++ )
	{
		file->WriteBig( zeroU32 );
		file->WriteBig( model->edges[i].internal );
		file->WriteBig( model->edges[i].numUsers );
		file->WriteBig( zeroU32 );
		file->WriteBig( zeroU32 );
		file->WriteBig( model->edges[i].vertexNum[0] );
		file->WriteBig( model->edges[i].vertexNum[1] );
		file->WriteBig( model->edges[i].normal );
	}
	file->WriteBig( model->polygonMemory );
	file->WriteBig( model->brushMemory );
	struct local
	{
		static void BuildUniqueLists( cm_node_t* node, idList< cm_polygon_t* >& polys, idList< cm_brush_t* >& brushes, idHashIndex& polyIndex, idHashIndex& brushIndex )
		{
			for( cm_polygonRef_t* pr = node->polygons; pr != NULL; pr = pr->next )
			{
				CM_WriteAddUnique( polys, polyIndex, pr->p );
			}
			for( cm_brushRef_t* br = node->brushes; br != NULL; br = br->next )
			{
				CM_WriteAddUnique( brushes, brushIndex, br->b );
			}
			if( node->planeType != -1 )
			{
				BuildUniqueLists( node->children[0], polys, brushes, polyIndex, brushIndex );
				BuildUniqueLists( node->children[1], polys, brushes, polyIndex, brushIndex );
			}
		}
		static void WriteNodeTree( idFile* file, cm_node_t* node, idList< cm_polygon_t* >& polys, idList< cm_brush_t* >& brushes, idHashIndex& polyIndex, idHashIndex& brushIndex )
		{
			file->WriteBig( node->planeType );
			file->WriteBig( node->planeDist );
			for( cm_polygonRef_t* pr = node->polygons; pr != NULL; pr = pr->next )
			{
				file->WriteBig( CM_WriteFindIndex( polys, polyIndex, pr->p ) );
			}
			file->WriteBig( -1 );
			for( cm_brushRef_t* br = node->brushes; br != NULL; br = br->next )
			{
				file->WriteBig( CM_WriteFindIndex( brushes, brushIndex, br->b ) );
			}
			file->WriteBig( -1 );
			if( node->planeType != -1 )
			{
				WriteNodeTree( file, node->children[0], polys, brushes, polyIndex, brushIndex );
				WriteNodeTree( file, node->children[1], polys, brushes, polyIndex, brushIndex );
			}
		}
	};
	//puncho - TC1b: power-of-two buckets plus one chain index, at most 8 bytes per primitive.
	idHashIndex polyIndex( idMath::FloorPowerOfTwo( Max( 1, model->numPolygons ) ), Max( 64, model->numPolygons ) );
	idHashIndex brushIndex( idMath::FloorPowerOfTwo( Max( 1, model->numBrushes ) ), Max( 64, model->numBrushes ) );
	idList< cm_polygon_t* > polys;
	idList< cm_brush_t* > brushes;
	local::BuildUniqueLists( model->node, polys, brushes, polyIndex, brushIndex );
	assert( polys.Num() == model->numPolygons );
	assert( brushes.Num() == model->numBrushes );

	idList< const idMaterial* > materials;
	idHashIndex materialIndex( 256, 256 );
	for( int i = 0; i < polys.Num(); i++ )
	{
		CM_WriteAddUnique( materials, materialIndex, polys[i]->material );
	}
	for( int i = 0; i < brushes.Num(); i++ )
	{
		CM_WriteAddUnique( materials, materialIndex, brushes[i]->material );
	}
	file->WriteBig( materials.Num() );
	for( int i = 0; i < materials.Num(); i++ )
	{
		if( materials[i] == NULL )
		{
			file->WriteString( "" );
		}
		else
		{
			file->WriteString( materials[i]->GetName() );
		}
	}
	for( int i = 0; i < polys.Num(); i++ )
	{
		file->WriteBig( ( int )CM_WriteFindIndex( materials, materialIndex, polys[i]->material ) );
		file->WriteBig( polys[i]->numEdges );
		file->WriteBig( polys[i]->bounds );
		file->WriteBig( zeroU32 );
		file->WriteBig( polys[i]->contents );
		file->WriteBig( polys[i]->plane );
		file->WriteBigArray( polys[i]->edges, polys[i]->numEdges );
	}
	for( int i = 0; i < brushes.Num(); i++ )
	{
		file->WriteBig( ( int )CM_WriteFindIndex( materials, materialIndex, brushes[i]->material ) );
		file->WriteBig( brushes[i]->numPlanes );
		file->WriteBig( zeroU32 );
		file->WriteBig( brushes[i]->bounds );
		file->WriteBig( brushes[i]->contents );
		file->WriteBig( brushes[i]->primitiveNum );
		file->WriteBigArray( brushes[i]->planes, brushes[i]->numPlanes );
	}
	local::WriteNodeTree( file, model->node, polys, brushes, polyIndex, brushIndex );
}

/*
================
idCollisionModelManagerLocal::WriteBinaryModelWithSource
================
*/
void idCollisionModelManagerLocal::WriteBinaryModelWithSource( cm_model_t* model, const char* fileName, const char* sourceRelPath, ID_TIME_T sourceTimeStamp, uint64 sourceLength )
{
	if( model == NULL || fileName == NULL || fileName[ 0 ] == '\0' )
	{
		return;
	}

	bcCacheFreshness_t fresh;
	BC_EvaluateCacheFreshness( fileName, sourceRelPath, NULL, false, -1, NULL, fresh );
	if( fresh.suppressLooseWrite || fileSystem->InProductionMode() )
	{
		return;
	}

	const ID_TIME_T ts = fresh.hasSource ? fresh.sourceTimestamp : sourceTimeStamp;
	const uint64 len = fresh.hasSource ? ( uint64 )fresh.sourceLength : sourceLength;

	idStr err;
	if( !WriteUbcCollisionModelsFile( fileName, "fs_basepath", CM_UBC_ASSET_MODEL,
									  &model, 1, 0, true /* fromSourceCache */, ts, len,
									  false /* durableSync=false for runtime cache */, &err ) )
	{
		common->Warning( "Error writing %s: %s", fileName, err.c_str() );
	}
}

/*
================
idCollisionModelManagerLocal::WriteBinaryModel
================
*/
void idCollisionModelManagerLocal::WriteBinaryModel( cm_model_t* model, const char* fileName, ID_TIME_T sourceTimeStamp )
{
	WriteBinaryModelWithSource( model, fileName, NULL, sourceTimeStamp, 0 );
}

idStr CM_BuildGeneratedCollisionFileName( const char* modelName )
{
	idStr generatedFileName = "generated/collision/";
	if( gltfManager::IsGltfFile( modelName ) )
	{
		idStr baseFile = modelName;
		int meshId = -1;
		idStr meshName;
		const bool hasIdent = gltfManager::ExtractIdentifier( baseFile, meshId, meshName );
		baseFile.StripFileExtension();
		generatedFileName.AppendPath( baseFile );
		if( hasIdent )
		{
			if( !meshName.IsEmpty() )
			{
				idStr safeName = meshName;
				for( int c = 0; c < safeName.Length(); c++ )
				{
					const char ch = safeName[c];
					if( ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '\"' || ch == '<' || ch == '>' || ch == '|' || ch == '#' || ch == ' ' )
					{
						safeName[c] = '_';
					}
				}
				generatedFileName += ".";
				generatedFileName += safeName;
			}
			else if( meshId >= 0 )
			{
				generatedFileName += va( ".%d", meshId );
			}
		}
		generatedFileName += ".";
		generatedFileName += CMODEL_BINARYFILE_EXT;
		return generatedFileName;
	}
	generatedFileName.AppendPath( modelName );
	generatedFileName.SetFileExtension( CMODEL_BINARYFILE_EXT );
	return generatedFileName;
}

/*
================
idCollisionModelManagerLocal::LoadRenderModel
================
*/
cm_model_t* idCollisionModelManagerLocal::LoadRenderModel( const char* fileName, bool checkBinaryCache )
{
	int i, j;
	idRenderModel* renderModel;
	const modelSurface_t* surf;
	idFixedWinding w;
	cm_node_t* node;
	cm_model_t* model;
	idPlane plane;
	idBounds bounds;
	bool collisionSurface;
	idStr extension;

	// only load ASE and LWO models (strip optional #identifier for glTF fragments)
	idStr extPath( fileName );
	gltfManager::StripIdentifier( extPath );
	extPath.ExtractFileExtension( extension );

	// RB: DAE and OBJ support
	if( ( extension.Icmp( "glb" ) != 0 ) && ( extension.Icmp( "gltf" ) != 0 ) && ( extension.Icmp( "ase" ) != 0 ) && ( extension.Icmp( "lwo" ) != 0 ) && ( extension.Icmp( "ma" ) != 0 ) && ( extension.Icmp( "dae" ) != 0 ) && ( extension.Icmp( "obj" ) != 0 ) )
	{
		return NULL;
	}

	renderModel = renderModelManager->CheckModelLegacy( fileName );
	if( !renderModel )
	{
		return NULL;
	}

	idStr generatedFileName = CM_BuildGeneratedCollisionFileName( fileName );

	idStr sourceRelPath;
	if( gltfManager::IsGltfFile( fileName ) )
	{
		int gltfId = -1;
		idStr gltfTmp;
		idStr gltfFile = fileName;
		gltfManager::ExtractIdentifier( gltfFile, gltfId, gltfTmp );
		sourceRelPath = gltfFile;
	}
	else
	{
		sourceRelPath = extPath;
	}

	ID_TIME_T srcTimeStamp = renderModel->Timestamp();
	uint64 srcLen = 0;
	resolvedFile_t srcLoc;
	memset( &srcLoc, 0, sizeof( srcLoc ) );
	if( fileSystem->LocateFile( sourceRelPath.c_str(), srcLoc, FSFLAG_SEARCH_DIRS ) )
	{
		srcTimeStamp = srcLoc.timestamp;
		srcLen = srcLoc.length;
	}

	if( checkBinaryCache )
	{
		model = LoadBinaryModelWithSource( generatedFileName, sourceRelPath.c_str(), srcTimeStamp, srcLen, fileName );
		if( model != NULL )
		{
			return model;
		}
	}
	idLib::Printf( "Writing %s\n", generatedFileName.c_str() );

	model = AllocModel();
	model->name = fileName;
	node = AllocNode( model, NODE_BLOCK_SIZE_SMALL );
	node->planeType = -1;
	model->node = node;
	model->numNodes = 1;

	model->maxVertices = 0;
	model->numVertices = 0;
	model->maxEdges = 0;
	model->numEdges = 0;

	bounds = renderModel->Bounds( NULL );

	collisionSurface = false;
	for( i = 0; i < renderModel->NumSurfaces(); i++ )
	{
		surf = renderModel->Surface( i );
		if( surf->shader->GetSurfaceFlags() & SURF_COLLISION )
		{
			collisionSurface = true;
		}
	}

	for( i = 0; i < renderModel->NumSurfaces(); i++ )
	{
		surf = renderModel->Surface( i );
		// if this surface has no contents
		if( !( surf->shader->GetContentFlags() & CONTENTS_REMOVE_UTIL ) )
		{
			continue;
		}
		// if the model has a collision surface and this surface is not a collision surface
		if( collisionSurface && !( surf->shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			continue;
		}
		// get max verts and edges
		model->maxVertices += surf->geometry->numVerts;
		model->maxEdges += surf->geometry->numIndexes;
	}

	model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );

	// setup hash to speed up finding shared vertices and edges
	SetupHash();

	cm_vertexHash->ResizeIndex( model->maxVertices );
	cm_edgeHash->ResizeIndex( model->maxEdges );

	ClearHash( bounds );

	for( i = 0; i < renderModel->NumSurfaces(); i++ )
	{
		surf = renderModel->Surface( i );
		// if this surface has no contents
		if( !( surf->shader->GetContentFlags() & CONTENTS_REMOVE_UTIL ) )
		{
			continue;
		}
		// if the model has a collision surface and this surface is not a collision surface
		if( collisionSurface && !( surf->shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			continue;
		}

		for( j = 0; j < surf->geometry->numIndexes; j += 3 )
		{
			w.Clear();
			w += surf->geometry->verts[ surf->geometry->indexes[ j + 2 ] ].xyz;
			w += surf->geometry->verts[ surf->geometry->indexes[ j + 1 ] ].xyz;
			w += surf->geometry->verts[ surf->geometry->indexes[ j + 0 ] ].xyz;
			w.GetPlane( plane );
			plane = -plane;
			PolygonFromWinding( model, &w, plane, surf->shader, 1 );
		}
	}

	// create a BSP tree for the model
	model->node = CreateAxialBSPTree( model, model->node );

	model->isConvex = false;

	FinishModel( model );

	// shutdown the hash
	ShutdownHash();

	WriteBinaryModelWithSource( model, generatedFileName, sourceRelPath.c_str(), srcTimeStamp, srcLen );

	return model;
}

/*
================
idCollisionModelManagerLocal::CollisionModelForMapEntity
================
*/
cm_model_t* idCollisionModelManagerLocal::CollisionModelForMapEntity( const idMapEntity* mapEnt )
{

	cm_model_t* model;
	idBounds bounds;
	idVec3 originOffset = mapEnt->originOffset;
	const char* name;
	int i, brushCount;

	// if the entity has no primitives
	if( mapEnt->GetNumPrimitives() < 1 )
	{
		return NULL;
	}

	// get a name for the collision model
	mapEnt->epairs.GetString( "model", "", &name );
	if( !name[0] )
	{
		mapEnt->epairs.GetString( "name", "", &name );
		if( !name[0] )
		{
			if( !numModels )
			{
				// first model is always the world
				name = "worldMap";
			}
			else
			{
				name = "unnamed inline model";
			}
		}
	}

	model = AllocModel();
	model->node = AllocNode( model, NODE_BLOCK_SIZE_SMALL );
	model->numNodes = 1;

	CM_EstimateVertsAndEdges( mapEnt, &model->maxVertices, &model->maxEdges );
	model->numVertices = 0;
	model->numEdges = 0;
	model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );

	cm_vertexHash->ResizeIndex( model->maxVertices );
	cm_edgeHash->ResizeIndex( model->maxEdges );

	model->name = name;
	model->isConvex = false;

	// convert brushes
	bool hasMeshes = false;

	//puncho start - Phase 2C P2 (F1b): one frame slot a primitive, filled by ConvertBrush, read by ConvertBrushSides
	cm_brushFrames.SetNum( mapEnt->GetNumPrimitives() );
	for( int k = 0; k < cm_brushFrames.Num(); k++ )	//puncho - Phase 2C P2.1: no memset over a class (GCC -Wclass-memaccess)
	{
		cm_brushFrames[k].brush = NULL;
		cm_brushFrames[k].local = false;
	}
	//puncho end

	bounds.Clear();
	for( i = 0; i < mapEnt->GetNumPrimitives(); i++ )
	{
		idMapPrimitive*	mapPrim;

		mapPrim = mapEnt->GetPrimitive( i );
		if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
		{
			ConvertBrush( model, static_cast<idMapBrush*>( mapPrim ), i, originOffset );
			continue;
		}

		// RB: support new map format
		if( mapPrim->GetType() == idMapPrimitive::TYPE_MESH )
		{
			idBounds primBounds;

			static_cast<MapPolygonMesh*>( mapPrim )->GetBounds( primBounds );

			bounds.AddBounds( primBounds );

			hasMeshes = true;
			continue;
		}
	}

	// create an axial bsp tree for the model if it has more than just a bunch brushes
	brushCount = CM_CountNodeBrushes( model->node );

	if( brushCount > 4 )
	{
		model->node = CreateAxialBSPTree( model, model->node );
	}
	else
	{
		model->node->planeType = -1;
	}

	// get bounds for hash
	if( !hasMeshes )
	{
		if( brushCount )
		{
			CM_GetNodeBounds( &bounds, model->node );
		}
		else
		{
			bounds[0].Set( -256, -256, -256 );
			bounds[1].Set( 256, 256, 256 );
		}
	}

	// different models do not share edges and vertices with each other, so clear the hash
	ClearHash( bounds );

	// create polygons from patches and brushes
	for( i = 0; i < mapEnt->GetNumPrimitives(); i++ )
	{
		idMapPrimitive*	mapPrim;

		mapPrim = mapEnt->GetPrimitive( i );
		if( mapPrim->GetType() == idMapPrimitive::TYPE_PATCH )
		{
			ConvertPatch( model, static_cast<idMapPatch*>( mapPrim ), i );
			continue;
		}
		if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
		{
			ConvertBrushSides( model, static_cast<idMapBrush*>( mapPrim ), i, originOffset );
			continue;
		}

		// RB: support new map format
		if( mapPrim->GetType() == idMapPrimitive::TYPE_MESH )
		{
			ConvertMesh( model, static_cast<MapPolygonMesh*>( mapPrim ), i );
			hasMeshes = true;
			continue;
		}
	}
	cm_brushFrames.Clear();	//puncho - Phase 2C P2 (F1b)

	// RB: always create axial BSP tree for mesh based entities
	if( hasMeshes )
	{
		model->node = CreateAxialBSPTree( model, model->node );
	}

	FinishModel( model );

	return model;
}
