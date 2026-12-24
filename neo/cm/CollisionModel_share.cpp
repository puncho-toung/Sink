/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024-2026 Robert Beckebans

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

#include "CollisionModel_share.h"
#include "CollisionModel_ubc.h"
#include "CollisionModel_load_local.h"
#include "../framework/BinaryContainer.h"
#include "../idlib/hashing/FNV64.h"
#include "../idlib/geometry/BrushFrame.h"
#include "../idlib/geometry/DWinding.h"

#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

extern idCollisionModelManagerLocal collisionModelManagerLocal;
extern idCVar cm_brushWindingsDouble;
extern idCVar cm_mapPointsDouble;

idCVar cm_shareWrite( "cm_shareWrite", "1", CVAR_TOOL | CVAR_BOOL,
					  "WP-SL4: emit 'CMSH' section in CMBF v2 when world model has sharelocked copies (0 = write all-unique whole)" );
idCVar cm_shareVerify( "cm_shareVerify", "1", CVAR_TOOL | CVAR_BOOL,
					   "WP-SL4: immediately decode written 'CMSH' into scratch model and verify field-by-field + 64-bit digest match against M_U" );

namespace
{

static constexpr float CM_SH_DUP_NORMAL_EPSILON  = 0.00001f;
static constexpr float CM_SH_DUP_DIST_EPSILON    = 0.01f;
static constexpr float CM_SH_NEAR_NORMAL_EPSILON = 0.0001f;
static constexpr float CM_SH_SHARP_EDGE_DOT      = -0.7f;

static cmShareStats_t s_lastShareStats;

void SetShareErrFmt( idStr* outError, const char* fmt, ... )
{
	if( outError == NULL )
	{
		return;
	}
	char buf[ 512 ];
	va_list args;
	va_start( args, fmt );
	idStr::vsnPrintf( buf, sizeof( buf ), fmt, args );
	va_end( args );
	buf[ sizeof( buf ) - 1 ] = '\0';
	*outError = buf;
}

template< typename T >
ID_INLINE T ReadPodAt( const byte* base, uint32_t index ) noexcept
{
	T val;
	std::memcpy( &val, base + ( size_t )index * sizeof( T ), sizeof( T ) );
	return val;
}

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

bool AllFiniteF64( const double* v, int count ) noexcept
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

ID_INLINE uint32_t FloatBitsNormalized( float v ) noexcept
{
	if( v == 0.0f )
	{
		v = 0.0f;
	}
	uint32_t bits = 0u;
	std::memcpy( &bits, &v, sizeof( bits ) );
	return bits;
}

ID_INLINE uint32_t FloatBitsExact( float v ) noexcept
{
	uint32_t bits = 0u;
	std::memcpy( &bits, &v, sizeof( bits ) );
	return bits;
}

// Exact match to FS_WriteFloatString("%f") + idToken::NumberValue() (for text-canonicalized CM models).
float ParseCmTokenFloat( const char* s ) noexcept
{
	if( s == NULL || s[ 0 ] == '\0' )
	{
		return 0.0f;
	}
	const char* p = s;
	bool neg = false;
	if( *p == '-' )
	{
		neg = true;
		++p;
	}
	else if( *p == '+' )
	{
		++p;
	}

	bool hasFloatSyntax = false;
	for( const char* q = p; *q != '\0'; ++q )
	{
		if( *q == '.' || *q == 'e' || *q == 'E' )
		{
			hasFloatSyntax = true;
			break;
		}
	}

	if( hasFloatSyntax )
	{
		double fv = 0.0;
		while( *p && *p != '.' && *p != 'e' && *p != 'E' )
		{
			fv = fv * 10.0 + ( double )( *p - '0' );
			++p;
		}
		if( *p == '.' )
		{
			++p;
			double m = 0.1;
			for( ; *p && *p != 'e' && *p != 'E'; ++p )
			{
				fv = fv + ( double )( *p - '0' ) * m;
				m *= 0.1;
			}
		}
		if( *p == 'e' || *p == 'E' )
		{
			++p;
			bool div = false;
			if( *p == '-' ) { div = true; ++p; }
			else if( *p == '+' ) { ++p; }
			int powVal = 0;
			for( ; *p; ++p )
			{
				powVal = powVal * 10 + ( int )( *p - '0' );
			}
			double m = 1.0;
			for( int i = 0; i < powVal; ++i )
			{
				m *= 10.0;
			}
			fv = div ? ( fv / m ) : ( fv * m );
		}
		const float res = ( float )fv;
		return neg ? -res : res;
	}

	uint32_t iv = 0u;
	while( *p )
	{
		iv = iv * 10u + ( uint32_t )( *p - '0' );
		++p;
	}
	const float res = ( float )( double )iv;
	return neg ? -res : res;
}

float CM_CanonTextFloat( float v ) noexcept
{
	if( !std::isfinite( v ) )
	{
		return v;
	}
	char buf[ 64 ];
	const int n = idStr::snPrintf( buf, sizeof( buf ), "%1.10f", ( double )v );
	if( n <= 0 || n >= ( int )sizeof( buf ) )
	{
		return v;
	}
	int len = n;
	while( len > 0 && buf[ len - 1 ] == '0' )
	{
		buf[ --len ] = '\0';
	}
	while( len > 0 && buf[ len - 1 ] == '.' )
	{
		buf[ --len ] = '\0';
	}
	return ParseCmTokenFloat( buf );
}

ID_INLINE idPlane CanonTextPlane( const idPlane& p ) noexcept
{
	return idPlane( CM_CanonTextFloat( p[ 0 ] ), CM_CanonTextFloat( p[ 1 ] ),
					CM_CanonTextFloat( p[ 2 ] ), CM_CanonTextFloat( p[ 3 ] ) );
}

ID_INLINE idBounds CanonTextBounds( const idBounds& b ) noexcept
{
	idBounds out;
	for( int i = 0; i < 2; ++i )
	{
		for( int j = 0; j < 3; ++j )
		{
			out[ i ][ j ] = CM_CanonTextFloat( b[ i ][ j ] );
		}
	}
	return out;
}

// ============================================================================
// LEB128 & ZigZag Serialization Helpers (zero UB, strict bounds checks)
// ============================================================================

void WriteBytes( std::vector<byte>& out, const void* data, size_t len )
{
	if( len > 0u )
	{
		const byte* p = static_cast<const byte*>( data );
		out.insert( out.end(), p, p + len );
	}
}

template< typename T >
void WritePOD( std::vector<byte>& out, const T& val )
{
	WriteBytes( out, &val, sizeof( T ) );
}

void WriteVarU32( std::vector<byte>& out, uint32_t v )
{
	while( v >= 0x80u )
	{
		out.push_back( ( byte )( ( v & 0x7Fu ) | 0x80u ) );
		v >>= 7;
	}
	out.push_back( ( byte )v );
}

void WriteVarU64( std::vector<byte>& out, uint64_t v )
{
	while( v >= 0x80ULL )
	{
		out.push_back( ( byte )( ( v & 0x7FULL ) | 0x80ULL ) );
		v >>= 7;
	}
	out.push_back( ( byte )v );
}

bool ReadVarU32( idBinSpanReader& sr, uint32_t& out ) noexcept
{
	uint32_t result = 0u;
	uint32_t shift  = 0u;
	for( int i = 0; i < 5; ++i )
	{
		uint8_t b = 0u;
		if( !sr.ReadU8( b ) )
		{
			return false;
		}
		if( i == 4 && ( b & 0xF0u ) != 0u )
		{
			return false; // 32-bit overflow
		}
		result |= ( uint32_t )( b & 0x7Fu ) << shift;
		if( ( b & 0x80u ) == 0u )
		{
			out = result;
			return true;
		}
		shift += 7u;
	}
	return false;
}

bool ReadVarU64( idBinSpanReader& sr, uint64_t& out ) noexcept
{
	uint64_t result = 0ULL;
	uint32_t shift  = 0u;
	for( int i = 0; i < 10; ++i )
	{
		uint8_t b = 0u;
		if( !sr.ReadU8( b ) )
		{
			return false;
		}
		if( i == 9 && ( b & 0xFEu ) != 0u )
		{
			return false; // 64-bit overflow
		}
		result |= ( uint64_t )( b & 0x7Fu ) << shift;
		if( ( b & 0x80u ) == 0u )
		{
			out = result;
			return true;
		}
		shift += 7u;
	}
	return false;
}

ID_INLINE uint64_t ZigZagEncode64( int64_t v ) noexcept
{
	return ( ( uint64_t )v << 1 ) ^ ( ( v < 0 ) ? ~0ULL : 0ULL );
}

ID_INLINE int64_t ZigZagDecode64( uint64_t u ) noexcept
{
	return ( int64_t )( ( u >> 1 ) ^ ( 0ULL - ( u & 1ULL ) ) );
}

void WriteVarI64( std::vector<byte>& out, int64_t v )
{
	WriteVarU64( out, ZigZagEncode64( v ) );
}

bool ReadVarI64( idBinSpanReader& sr, int64_t& out ) noexcept
{
	uint64_t u = 0ULL;
	if( !ReadVarU64( sr, u ) )
	{
		return false;
	}
	out = ZigZagDecode64( u );
	return true;
}

void WriteStrictAscSlots( std::vector<byte>& out, const std::vector<uint32_t>& slots )
{
	for( size_t i = 0; i < slots.size(); ++i )
	{
		if( i == 0u )
		{
			WriteVarU32( out, slots[ 0 ] );
		}
		else
		{
			WriteVarU32( out, slots[ i ] - slots[ i - 1u ] - 1u );
		}
	}
}

bool ReadStrictAscSlots( idBinSpanReader& sr, uint32_t count, uint32_t totalLimit, std::vector<uint32_t>& outSlots )
{
	outSlots.resize( count );
	uint32_t prev = 0u;
	for( uint32_t i = 0; i < count; ++i )
	{
		uint32_t delta = 0u;
		if( !ReadVarU32( sr, delta ) )
		{
			return false;
		}
		uint32_t slot = 0u;
		if( i == 0u )
		{
			slot = delta;
		}
		else
		{
			if( prev >= totalLimit || delta >= totalLimit - prev - 1u )
			{
				return false;
			}
			slot = prev + 1u + delta;
		}
		if( slot >= totalLimit )
		{
			return false;
		}
		outSlots[ i ] = slot;
		prev = slot;
	}
	return true;
}

// ============================================================================
// Self-Contained Brush & Side Winding Predictor (mirrors CollisionModel_convert.cpp)
// ============================================================================

bool ShareSidePlanesAgree( const idPlane& a, const idPlane& b,
						   const idPlane& localA, const idPlane& localB,
						   float halfSize, int32_t matIdxA, int32_t matIdxB,
						   bool nearClause ) noexcept
{
	if( a.Compare( b, CM_SH_DUP_NORMAL_EPSILON, CM_SH_DUP_DIST_EPSILON ) )
	{
		return true;
	}
	if( !nearClause )
	{
		return false;
	}
	if( matIdxA != matIdxB || !localA.Compare( localB, CM_SH_NEAR_NORMAL_EPSILON, CM_SH_DUP_DIST_EPSILON ) )
	{
		return false;
	}
	const float dn = ( localA.Normal() - localB.Normal() ).Length();
	const float dd = idMath::Fabs( localA[ 3 ] - localB[ 3 ] );
	return dn * ( 0.5f * halfSize + 1.0f ) + dd <= CM_MERGE_PLANE_EPSILON;
}

bool ShareLocalWindingDouble( const idDPlane* localPlanes, int numPlanes, int side,
							  const bool* skip, const idBrushFrame& frame, idFixedWinding& w )
{
	idDWinding dw;
	dw.BaseForPlane( -localPlanes[ side ], frame.HalfSize() );
	bool left = true;
	for( int j = 0; j < numPlanes && left; ++j )
	{
		if( j == side || ( skip != NULL && skip[ j ] ) )
		{
			continue;
		}
		left = dw.Clip( -localPlanes[ j ], 0.0, false );
	}
	if( dw.Overflowed() || dw.GetNumPoints() > MAX_POINTS_ON_WINDING )
	{
		return false;
	}
	dw.ToFixedWinding( frame.Centre(), w );
	return true;
}

struct cmPredBrush_t
{
	int32_t              contents = 0;
	idBounds             bounds;
	std::vector<idPlane> planes;
};

struct cmPredEdge_t
{
	uint32_t ptA = 0u;
	uint32_t ptB = 0u;
};

struct cmPredSide_t
{
	idPlane  plane;
	int32_t  materialIdx = -1;
	uint32_t firstPoint  = 0u;
	uint32_t numPoints   = 0u;
	uint32_t firstEdge   = 0u;
	uint32_t numEdges    = 0u;
};

struct cmPredRecordResult_t
{
	std::vector<cmPredBrush_t> brushes;
	std::vector<idVec3>        points;
	std::vector<cmPredEdge_t>  edges;
	std::vector<cmPredSide_t>  sides;
};

void CM_SharePredictRecord( const cmShareChunkDef_t& chunk,
							const double origin[ 3 ],
							const double rotation[ 9 ],
							uint32_t cmshFlags,
							cmPredRecordResult_t& out )
{
	out.brushes.clear();
	out.points.clear();
	out.edges.clear();
	out.sides.clear();

	const bool textCanon       = ( cmshFlags & CMSH_FLAG_TEXT_CANON_FLOATS ) != 0u;
	const bool useLocalWinding = ( cmshFlags & CMSH_FLAG_LOCAL_WINDINGS ) != 0u;
	const bool useDblWinding   = ( cmshFlags & CMSH_FLAG_DOUBLE_WINDINGS ) != 0u;
	const bool useMapPtsDbl    = ( cmshFlags & CMSH_FLAG_MAP_POINTS_DOUBLE ) != 0u;

	out.brushes.resize( chunk.brushes.size() );

	std::vector<double>   xformPts; // numSides * 9
	std::vector<idPlane>  planes;
	std::vector<idPlane>  localPlanes;
	std::vector<idDPlane> dPlanes;
	std::vector<uint8_t>  kept;

	for( size_t bi = 0; bi < chunk.brushes.size(); ++bi )
	{
		const cmShareChunkBrush_t& cb = chunk.brushes[ bi ];
		const int numSides = ( int )cb.sides.size();
		cmPredBrush_t& pb = out.brushes[ bi ];
		pb.contents = cb.contents;
		pb.bounds.Clear();
		pb.planes.resize( ( size_t )numSides );

		if( numSides <= 0 )
		{
			continue;
		}

		xformPts.resize( ( size_t )numSides * 9u );
		planes.resize( ( size_t )numSides );
		localPlanes.resize( ( size_t )numSides );

		for( int s = 0; s < numSides; ++s )
		{
			const cmShareChunkSide_t& side = cb.sides[ ( size_t )s ];
			double* q = &xformPts[ ( size_t )s * 9u ];
			idVec3 fp[ 3 ];
			for( int k = 0; k < 3; ++k )
			{
				MapShare_TransformPoint( rotation, origin, side.pts[ k ], q + k * 3 );
				fp[ k ].Set( ( float )q[ k * 3 + 0 ], ( float )q[ k * 3 + 1 ], ( float )q[ k * 3 + 2 ] );
				if( !useMapPtsDbl )
				{
					q[ k * 3 + 0 ] = ( double )fp[ k ].x;
					q[ k * 3 + 1 ] = ( double )fp[ k ].y;
					q[ k * 3 + 2 ] = ( double )fp[ k ].z;
				}
			}
			planes[ ( size_t )s ].FromPoints( fp[ 0 ], fp[ 1 ], fp[ 2 ] );
			planes[ ( size_t )s ].FixDegeneracies( DEGENERATE_DIST_EPSILON );
		}

		// Determine brush-local frame identically to CM_BrushLocalFrame
		bool local = false;
		idBrushFrame localFrame;
		if( useLocalWinding )
		{
			bool anyNonAxial = false;
			for( int s = 0; s < numSides; ++s )
			{
				if( planes[ ( size_t )s ].Type() >= PLANETYPE_TRUEAXIAL )
				{
					anyNonAxial = true;
					break;
				}
			}
			if( anyNonAxial )
			{
				idBounds stockBounds;
				stockBounds.Clear();
				idFixedWinding sw;
				for( int s = 0; s < numSides - 1; ++s )
				{
					sw.BaseForPlane( -planes[ ( size_t )s ] );
					for( int j = 0; j < numSides && sw.GetNumPoints(); ++j )
					{
						if( s == j ) { continue; }
						sw.ClipInPlace( -planes[ ( size_t )j ], 0 );
					}
					for( int j = 0; j < sw.GetNumPoints(); ++j )
					{
						stockBounds.AddPoint( sw[ j ].ToVec3() );
					}
				}
				if( !stockBounds.IsCleared() )
				{
					local = true;
					localFrame.FromBounds( stockBounds );
					for( int s = 0; s < numSides; ++s )
					{
						const cmShareChunkSide_t& side = cb.sides[ ( size_t )s ];
						double pts3[ 3 ][ 3 ];
						std::memcpy( pts3, &xformPts[ ( size_t )s * 9u ], sizeof( pts3 ) );
						if( ( side.sideFlags & CMSH_SIDE_VALVE220 ) != 0u &&
							localFrame.PlaneFromPoints( pts3, vec3_origin, planes[ ( size_t )s ], localPlanes[ ( size_t )s ] ) )
						{
							continue;
						}
						localPlanes[ ( size_t )s ] = localFrame.MovePlane( planes[ ( size_t )s ] );
					}
				}
			}
		}

		const bool dbl = local && useDblWinding;
		if( dbl )
		{
			dPlanes.resize( ( size_t )numSides );
			for( int s = 0; s < numSides; ++s )
			{
				const cmShareChunkSide_t& side = cb.sides[ ( size_t )s ];
				double pts3[ 3 ][ 3 ];
				std::memcpy( pts3, &xformPts[ ( size_t )s * 9u ], sizeof( pts3 ) );
				if( ( side.sideFlags & CMSH_SIDE_VALVE220 ) != 0u &&
					localFrame.PlaneFromPointsDouble( pts3, vec3_origin, planes[ ( size_t )s ], dPlanes[ ( size_t )s ] ) )
				{
					continue;
				}
				dPlanes[ ( size_t )s ] = localFrame.MovePlaneDouble( planes[ ( size_t )s ] );
			}
		}

		// Predict cm_brush_t bounds identically to ConvertBrush (sides 0 .. numSides - 2)
		idFixedWinding bw;
		for( int s = 0; s < numSides - 1; ++s )
		{
			if( local )
			{
				if( dbl && ShareLocalWindingDouble( dPlanes.data(), numSides, s, NULL, localFrame, bw ) )
				{
					for( int j = 0; j < bw.GetNumPoints(); ++j )
					{
						pb.bounds.AddPoint( bw[ j ].ToVec3() );
					}
					continue;
				}
				bw.BaseForPlane( -localPlanes[ ( size_t )s ], localFrame.HalfSize() );
				for( int j = 0; j < numSides && bw.GetNumPoints(); ++j )
				{
					if( s == j ) { continue; }
					bw.ClipInPlace( -localPlanes[ ( size_t )j ], 0 );
				}
				for( int j = 0; j < bw.GetNumPoints(); ++j )
				{
					pb.bounds.AddPoint( localFrame.Centre() + bw[ j ].ToVec3() );
				}
				continue;
			}
			bw.BaseForPlane( -planes[ ( size_t )s ] );
			for( int j = 0; j < numSides && bw.GetNumPoints(); ++j )
			{
				if( s == j ) { continue; }
				bw.ClipInPlace( -planes[ ( size_t )j ], 0 );
			}
			for( int j = 0; j < bw.GetNumPoints(); ++j )
			{
				pb.bounds.AddPoint( bw[ j ].ToVec3() );
			}
		}

		for( int s = 0; s < numSides; ++s )
		{
			pb.planes[ ( size_t )s ] = textCanon ? CanonTextPlane( planes[ ( size_t )s ] ) : planes[ ( size_t )s ];
		}
		if( textCanon && !pb.bounds.IsCleared() )
		{
			pb.bounds = CanonTextBounds( pb.bounds );
		}

		// Predict side windings identically to ConvertBrushSides
		kept.assign( ( size_t )numSides, 0u );
		idFixedWinding w;

		for( int s = 0; s < numSides; ++s )
		{
			const cmShareChunkSide_t& side = cb.sides[ ( size_t )s ];
			if( ( side.sideFlags & CMSH_SIDE_SOLID ) == 0u )
			{
				continue;
			}
			if( local )
			{
				bool dupSide = false;
				for( int j = 0; j < s; ++j )
				{
					if( kept[ ( size_t )j ] &&
						ShareSidePlanesAgree( planes[ ( size_t )j ], planes[ ( size_t )s ],
											  localPlanes[ ( size_t )j ], localPlanes[ ( size_t )s ],
											  localFrame.HalfSize(),
											  cb.sides[ ( size_t )j ].materialIdx, side.materialIdx, !dbl ) )
					{
						dupSide = true;
						break;
					}
				}
				if( dupSide )
				{
					continue;
				}
				bool made = false;
				if( dbl )
				{
					bool stackSkip[ 64 ];
					bool* skipPtr = ( numSides <= 64 ) ? stackSkip : NULL;
					std::unique_ptr<bool[]> heapSkip;
					if( skipPtr == NULL )
					{
						heapSkip.reset( new bool[ numSides ] );
						skipPtr = heapSkip.get();
					}
					for( int j = 0; j < numSides; ++j )
					{
						skipPtr[ j ] = ShareSidePlanesAgree( planes[ ( size_t )j ], planes[ ( size_t )s ],
															 localPlanes[ ( size_t )j ], localPlanes[ ( size_t )s ],
															 localFrame.HalfSize(),
															 cb.sides[ ( size_t )j ].materialIdx, side.materialIdx, false );
					}
					made = ShareLocalWindingDouble( dPlanes.data(), numSides, s, skipPtr, localFrame, w );
				}
				if( !made )
				{
					w.BaseForPlane( -localPlanes[ ( size_t )s ], localFrame.HalfSize() );
					for( int j = 0; j < numSides && w.GetNumPoints(); ++j )
					{
						if( s == j || ShareSidePlanesAgree( planes[ ( size_t )j ], planes[ ( size_t )s ],
															localPlanes[ ( size_t )j ], localPlanes[ ( size_t )s ],
															localFrame.HalfSize(),
															cb.sides[ ( size_t )j ].materialIdx, side.materialIdx, true ) )
						{
							continue;
						}
						w.ClipInPlace( -localPlanes[ ( size_t )j ], 0 );
					}
					localFrame.ToWorld( w );
				}
				w.RemoveEqualPoints( VERTEX_EPSILON );
			}
			else
			{
				w.BaseForPlane( -planes[ ( size_t )s ] );
				for( int j = 0; j < numSides && w.GetNumPoints(); ++j )
				{
					if( s == j ) { continue; }
					w.ClipInPlace( -planes[ ( size_t )j ], 0 );
				}
			}

			const int numPts = w.GetNumPoints();
			if( numPts >= 3 )
			{
				kept[ ( size_t )s ] = 1u;
				cmPredSide_t ps;
				ps.plane       = pb.planes[ ( size_t )s ];
				ps.materialIdx = side.materialIdx;
				ps.firstPoint  = ( uint32_t )out.points.size();
				ps.numPoints   = ( uint32_t )numPts;
				ps.firstEdge   = ( uint32_t )out.edges.size();
				ps.numEdges    = ( uint32_t )numPts;

				for( int k = 0; k < numPts; ++k )
				{
					idVec3 v = w[ k ].ToVec3();
					for( int ax = 0; ax < 3; ++ax )
					{
						if( idMath::Fabs( v[ ax ] - idMath::Rint( v[ ax ] ) ) < INTEGRAL_EPSILON )
						{
							v[ ax ] = idMath::Rint( v[ ax ] );
						}
						if( textCanon )
						{
							v[ ax ] = CM_CanonTextFloat( v[ ax ] );
						}
					}
					out.points.push_back( v );
				}
				for( int k = 0; k < numPts; ++k )
				{
					cmPredEdge_t pe;
					pe.ptA = ps.firstPoint + ( uint32_t )k;
					pe.ptB = ps.firstPoint + ( uint32_t )( ( k + 1 ) % numPts );
					out.edges.push_back( pe );
				}
				out.sides.push_back( ps );
			}
		}
	}
}

// Read-only mirror of idCollisionModelManagerLocal::CalculateEdgeNormals_r for encoder override detection.
void SimulateCalculateEdgeNormals_r( const cm_model_t* model, const cm_node_t* node,
									 cmVisitedSet_t& visited, std::vector<idVec3>& edgeNormals, int& sharpEdges )
{
	while( node != NULL )
	{
		for( const cm_polygonRef_t* pref = node->polygons; pref != NULL; pref = pref->next )
		{
			const cm_polygon_t* p = pref->p;
			if( p == NULL || !visited.Visit( p ) )
			{
				continue;
			}
			for( int i = 0; i < p->numEdges; ++i )
			{
				const int edgeNum = p->edges[ i ];
				const int absE = abs( edgeNum );
				const cm_edge_t& edge = model->edges[ absE ];
				idVec3& en = edgeNormals[ ( size_t )absE ];
				if( en[ 0 ] == 0.0f && en[ 1 ] == 0.0f && en[ 2 ] == 0.0f )
				{
					if( edge.numUsers == 1 )
					{
						const idVec3 dir = model->vertices[ edge.vertexNum[ edgeNum < 0 ] ].p -
										   model->vertices[ edge.vertexNum[ edgeNum > 0 ] ].p;
						en = p->plane.Normal().Cross( dir );
						en.Normalize();
					}
					else
					{
						en = p->plane.Normal();
					}
				}
				else
				{
					const float dot = en * p->plane.Normal();
					if( dot < CM_SH_SHARP_EDGE_DOT )
					{
						const idVec3 dir = model->vertices[ edge.vertexNum[ edgeNum > 0 ] ].p -
										   model->vertices[ edge.vertexNum[ edgeNum < 0 ] ].p;
						en = en.Cross( dir ) + p->plane.Normal().Cross( -dir );
						en *= ( 0.5f / ( 0.5f + 0.5f * CM_SH_SHARP_EDGE_DOT ) ) / en.Length();
						sharpEdges++;
					}
					else
					{
						const float s = 0.5f / ( 0.5f + 0.5f * dot );
						en = s * ( en + p->plane.Normal() );
					}
				}
			}
		}
		if( node->planeType == -1 )
		{
			break;
		}
		SimulateCalculateEdgeNormals_r( model, node->children[ 1 ], visited, edgeNormals, sharpEdges );
		node = node->children[ 0 ];
	}
}

void SynthesizePlanePointsDouble( const idPlane& plane, double outPts[ 3 ][ 3 ] )
{
	double nx = ( double )plane[ 0 ];
	double ny = ( double )plane[ 1 ];
	double nz = ( double )plane[ 2 ];
	const double nLen = std::sqrt( nx * nx + ny * ny + nz * nz );
	if( nLen > 1e-12 )
	{
		nx /= nLen; ny /= nLen; nz /= nLen;
	}
	else
	{
		nx = 0.0; ny = 0.0; nz = 1.0;
	}
	const double dist = -( double )plane[ 3 ];
	const double p0[ 3 ] = { nx * dist, ny * dist, nz * dist };

	// Pick an orthogonal tangent u, then v = u x n so (p0-p1) x (p2-p1) = -(u x v) = +n
	double ax = ( std::fabs( nx ) < 0.9 ) ? 1.0 : 0.0;
	double ay = ( std::fabs( nx ) < 0.9 ) ? 0.0 : 1.0;
	double az = 0.0;
	double ux = ny * az - nz * ay;
	double uy = nz * ax - nx * az;
	double uz = nx * ay - ny * ax;
	const double uLen = std::sqrt( ux * ux + uy * uy + uz * uz );
	if( uLen > 1e-12 )
	{
		ux /= uLen; uy /= uLen; uz /= uLen;
	}
	const double vx = uy * nz - uz * ny;
	const double vy = uz * nx - ux * nz;
	const double vz = ux * ny - uy * nx;

	constexpr double kScale = 64.0;
	for( int k = 0; k < 3; ++k )
	{
		outPts[ 0 ][ k ] = p0[ k ];
	}
	outPts[ 1 ][ 0 ] = p0[ 0 ] + ux * kScale;
	outPts[ 1 ][ 1 ] = p0[ 1 ] + uy * kScale;
	outPts[ 1 ][ 2 ] = p0[ 2 ] + uz * kScale;
	outPts[ 2 ][ 0 ] = p0[ 0 ] + vx * kScale;
	outPts[ 2 ][ 1 ] = p0[ 1 ] + vy * kScale;
	outPts[ 2 ][ 2 ] = p0[ 2 ] + vz * kScale;
}

// ============================================================================
// Hash Keys for Fast O(1) Encoder Matching Against M_U
// ============================================================================

struct vertKey_t
{
	uint32_t bx, by, bz;
	bool operator==( const vertKey_t& o ) const noexcept { return bx == o.bx && by == o.by && bz == o.bz; }
};
struct vertKeyHash_t
{
	size_t operator()( const vertKey_t& k ) const noexcept
	{
		uint64_t h = FNV64_Init();
		h = FNV64_UpdateU32( h, k.bx );
		h = FNV64_UpdateU32( h, k.by );
		h = FNV64_UpdateU32( h, k.bz );
		return ( size_t )h;
	}
};

struct polyPlaneMatKey_t
{
	int32_t  matIdx;
	uint32_t pa, pb, pc, pd;
	bool operator==( const polyPlaneMatKey_t& o ) const noexcept
	{
		return matIdx == o.matIdx && pa == o.pa && pb == o.pb && pc == o.pc && pd == o.pd;
	}
};
struct polyPlaneMatKeyHash_t
{
	size_t operator()( const polyPlaneMatKey_t& k ) const noexcept
	{
		uint64_t h = FNV64_Init();
		h = FNV64_UpdateI32( h, k.matIdx );
		h = FNV64_UpdateU32( h, k.pa );
		h = FNV64_UpdateU32( h, k.pb );
		h = FNV64_UpdateU32( h, k.pc );
		h = FNV64_UpdateU32( h, k.pd );
		return ( size_t )h;
	}
};

struct brushKey_t
{
	int32_t  contents;
	uint32_t numPlanes;
	uint64_t geomHash;
	bool operator==( const brushKey_t& o ) const noexcept
	{
		return contents == o.contents && numPlanes == o.numPlanes && geomHash == o.geomHash;
	}
};
struct brushKeyHash_t
{
	size_t operator()( const brushKey_t& k ) const noexcept
	{
		uint64_t h = FNV64_Init();
		h = FNV64_UpdateI32( h, k.contents );
		h = FNV64_UpdateU32( h, k.numPlanes );
		h = FNV64_UpdateU64( h, k.geomHash );
		return ( size_t )h;
	}
};

uint64_t HashBrushGeom( const idBounds& b, const idPlane* planes, int numPlanes ) noexcept
{
	uint64_t h = FNV64_Init();
	for( int i = 0; i < 2; ++i )
	{
		for( int j = 0; j < 3; ++j )
		{
			h = FNV64_UpdateU32( h, FloatBitsExact( b[ i ][ j ] ) );
		}
	}
	for( int p = 0; p < numPlanes; ++p )
	{
		for( int k = 0; k < 4; ++k )
		{
			h = FNV64_UpdateU32( h, FloatBitsExact( planes[ p ][ k ] ) );
		}
	}
	return h;
}

bool BrushGeomBitEqual( const cm_brush_t* b, const cmPredBrush_t& pred ) noexcept
{
	if( b->contents != pred.contents || b->numPlanes != ( int )pred.planes.size() )
	{
		return false;
	}
	if( std::memcmp( &b->bounds, &pred.bounds, sizeof( idBounds ) ) != 0 )
	{
		return false;
	}
	for( int p = 0; p < b->numPlanes; ++p )
	{
		if( std::memcmp( &b->planes[ p ], &pred.planes[ ( size_t )p ], sizeof( idPlane ) ) != 0 )
		{
			return false;
		}
	}
	return true;
}

struct edgeVertPairKey_t
{
	int32_t vMin;
	int32_t vMax;
	bool operator==( const edgeVertPairKey_t& o ) const noexcept { return vMin == o.vMin && vMax == o.vMax; }
};
struct edgeVertPairHash_t
{
	size_t operator()( const edgeVertPairKey_t& k ) const noexcept
	{
		uint64_t h = FNV64_Init();
		h = FNV64_UpdateI32( h, k.vMin );
		h = FNV64_UpdateI32( h, k.vMax );
		return ( size_t )h;
	}
};

void ComputePolyTightBounds( const cm_model_t* model, const int* edges, int numEdges, idBounds& outBounds ) noexcept
{
	if( numEdges <= 0 )
	{
		outBounds.Zero();
		return;
	}
	outBounds.Clear();
	for( int k = 0; k < numEdges; ++k )
	{
		const int eIdx = abs( edges[ k ] );
		const cm_edge_t& e = model->edges[ eIdx ];
		outBounds.AddPoint( model->vertices[ e.vertexNum[ 0 ] ].p );
		outBounds.AddPoint( model->vertices[ e.vertexNum[ 1 ] ].p );
	}
	if( outBounds.IsCleared() )
	{
		outBounds.Zero();
	}
}

} // namespace

/*
===============================================================================
	CM_ComputeModelDigest64
	Deterministic canonical FNV-1a 64-bit hash over all observable fields of
	cm_model_t (counts, bounds, contents, isConvex, vertices, edges+normals,
	canonical pre-order polygons, brushes, and full BSP tree + ref order).
===============================================================================
*/
uint64_t CM_ComputeModelDigest64( const cm_model_t* model )
{
	if( model == NULL )
	{
		return 0ULL;
	}

	uint64_t h = FNV64_Init();
	static const char kTag[] = "CMSH_DIGEST_V1";
	h = FNV64_Update( h, kTag, sizeof( kTag ) );

	h = FNV64_UpdateI32( h, model->numVertices );
	h = FNV64_UpdateI32( h, model->numEdges );
	h = FNV64_UpdateI32( h, model->numPolygons );
	h = FNV64_UpdateI32( h, model->numBrushes );
	h = FNV64_UpdateI32( h, model->numNodes );
	h = FNV64_UpdateI32( h, model->numPolygonRefs );
	h = FNV64_UpdateI32( h, model->numBrushRefs );
	h = FNV64_UpdateI32( h, model->numInternalEdges );
	h = FNV64_UpdateI32( h, model->numSharpEdges );
	h = FNV64_UpdateI32( h, model->numRemovedPolys );
	h = FNV64_UpdateI32( h, model->numMergedPolys );
	h = FNV64_UpdateI32( h, model->contents );
	h = FNV64_UpdateU8( h, model->isConvex ? 1u : 0u );

	for( int i = 0; i < 2; ++i )
	{
		for( int j = 0; j < 3; ++j )
		{
			h = FNV64_UpdateFloat( h, model->bounds[ i ][ j ] );
		}
	}

	// Vertices
	for( int i = 0; i < model->numVertices; ++i )
	{
		const idVec3& p = model->vertices[ i ].p;
		h = FNV64_UpdateFloat( h, p.x );
		h = FNV64_UpdateFloat( h, p.y );
		h = FNV64_UpdateFloat( h, p.z );
	}

	// Edges
	for( int i = 0; i < model->numEdges; ++i )
	{
		const cm_edge_t& e = model->edges[ i ];
		h = FNV64_UpdateI32( h, e.vertexNum[ 0 ] );
		h = FNV64_UpdateI32( h, e.vertexNum[ 1 ] );
		h = FNV64_UpdateU16( h, e.internal );
		h = FNV64_UpdateU16( h, e.numUsers );
		h = FNV64_UpdateFloat( h, e.normal.x );
		h = FNV64_UpdateFloat( h, e.normal.y );
		h = FNV64_UpdateFloat( h, e.normal.z );
	}

	// Canonical iterative pre-order primitive collection (matches OQ-B4 / CollectModelPrimitives)
	std::vector<const cm_polygon_t*>                  polys;
	std::unordered_map<const cm_polygon_t*, uint32_t> polyIdxMap;
	std::vector<const cm_brush_t*>                    brushes;
	std::unordered_map<const cm_brush_t*, uint32_t>   brushIdxMap;

	if( model->node != NULL )
	{
		std::vector<const cm_node_t*> stack;
		stack.reserve( 64 );
		stack.push_back( model->node );
		while( !stack.empty() )
		{
			const cm_node_t* node = stack.back();
			stack.pop_back();
			for( const cm_polygonRef_t* pref = node->polygons; pref != NULL; pref = pref->next )
			{
				if( pref->p != NULL && polyIdxMap.find( pref->p ) == polyIdxMap.end() )
				{
					const uint32_t id = ( uint32_t )polys.size();
					polys.push_back( pref->p );
					polyIdxMap.emplace( pref->p, id );
				}
			}
			for( const cm_brushRef_t* bref = node->brushes; bref != NULL; bref = bref->next )
			{
				if( bref->b != NULL && brushIdxMap.find( bref->b ) == brushIdxMap.end() )
				{
					const uint32_t id = ( uint32_t )brushes.size();
					brushes.push_back( bref->b );
					brushIdxMap.emplace( bref->b, id );
				}
			}
			if( node->planeType != -1 )
			{
				if( node->children[ 1 ] != NULL ) { stack.push_back( node->children[ 1 ] ); }
				if( node->children[ 0 ] != NULL ) { stack.push_back( node->children[ 0 ] ); }
			}
		}
	}

	// Polygons in canonical OQ-B4 slot order
	h = FNV64_UpdateU32( h, ( uint32_t )polys.size() );
	for( size_t i = 0; i < polys.size(); ++i )
	{
		const cm_polygon_t* p = polys[ i ];
		for( int k = 0; k < 4; ++k ) { h = FNV64_UpdateFloat( h, p->plane[ k ] ); }
		for( int a = 0; a < 2; ++a )
		{
			for( int b = 0; b < 3; ++b )
			{
				h = FNV64_UpdateFloat( h, p->bounds[ a ][ b ] );
			}
		}
		h = FNV64_UpdateI32( h, p->contents );
		if( p->material != NULL )
		{
			h = FNV64_UpdateU8( h, 1u );
			const char* mn = p->material->GetName();
			h = FNV64_Update( h, mn, std::strlen( mn ) + 1u );
		}
		else
		{
			h = FNV64_UpdateU8( h, 0u );
		}
		h = FNV64_UpdateI32( h, p->numEdges );
		for( int e = 0; e < p->numEdges; ++e )
		{
			h = FNV64_UpdateI32( h, p->edges[ e ] );
		}
	}

	// Brushes in canonical pre-order
	h = FNV64_UpdateU32( h, ( uint32_t )brushes.size() );
	for( size_t i = 0; i < brushes.size(); ++i )
	{
		const cm_brush_t* b = brushes[ i ];
		for( int a = 0; a < 2; ++a )
		{
			for( int c = 0; c < 3; ++c )
			{
				h = FNV64_UpdateFloat( h, b->bounds[ a ][ c ] );
			}
		}
		h = FNV64_UpdateI32( h, b->contents );
		h = FNV64_UpdateI32( h, b->primitiveNum );
		if( b->material != NULL )
		{
			h = FNV64_UpdateU8( h, 1u );
			const char* mn = b->material->GetName();
			h = FNV64_Update( h, mn, std::strlen( mn ) + 1u );
		}
		else
		{
			h = FNV64_UpdateU8( h, 0u );
		}
		h = FNV64_UpdateI32( h, b->numPlanes );
		for( int p = 0; p < b->numPlanes; ++p )
		{
			for( int k = 0; k < 4; ++k )
			{
				h = FNV64_UpdateFloat( h, b->planes[ p ][ k ] );
			}
		}
	}

	// Nodes + exact P2b.7.0 polygon & brush reference lists in iterative pre-order
	if( model->node != NULL )
	{
		std::vector<const cm_node_t*> stack;
		stack.reserve( 64 );
		stack.push_back( model->node );
		while( !stack.empty() )
		{
			const cm_node_t* node = stack.back();
			stack.pop_back();
			h = FNV64_UpdateI32( h, node->planeType );
			h = FNV64_UpdateFloat( h, node->planeDist );

			uint32_t prCount = 0u;
			for( const cm_polygonRef_t* pref = node->polygons; pref != NULL; pref = pref->next )
			{
				if( pref->p != NULL )
				{
					++prCount;
				}
			}
			h = FNV64_UpdateU32( h, prCount );
			for( const cm_polygonRef_t* pref = node->polygons; pref != NULL; pref = pref->next )
			{
				if( pref->p != NULL )
				{
					h = FNV64_UpdateU32( h, polyIdxMap[ pref->p ] );
				}
			}

			uint32_t brCount = 0u;
			for( const cm_brushRef_t* bref = node->brushes; bref != NULL; bref = bref->next )
			{
				if( bref->b != NULL )
				{
					++brCount;
				}
			}
			h = FNV64_UpdateU32( h, brCount );
			for( const cm_brushRef_t* bref = node->brushes; bref != NULL; bref = bref->next )
			{
				if( bref->b != NULL )
				{
					h = FNV64_UpdateU32( h, brushIdxMap[ bref->b ] );
				}
			}

			if( node->planeType != -1 )
			{
				if( node->children[ 1 ] != NULL ) { stack.push_back( node->children[ 1 ] ); }
				if( node->children[ 0 ] != NULL ) { stack.push_back( node->children[ 0 ] ); }
			}
		}
	}

	return h;
}

/*
===============================================================================
	CM_BuildShareEncodeInputFromMap
===============================================================================
*/
bool CM_BuildShareEncodeInputFromMap( const idMapFile* mapFile,
									  bool textCanonFloats,
									  cmShareEncodeInput_t& outInput,
									  idStr* outError )
{
	outInput = cmShareEncodeInput_t{};
	if( mapFile == NULL || mapFile->GetNumSharePlaces() <= 0 || mapFile->GetNumShareChunks() <= 0 )
	{
		SetShareErrFmt( outError, "mapFile has no share chunks/places" );
		return false;
	}

	outInput.textCanonFloats = textCanonFloats;
	outInput.localWindings   = cm_brushLocalWindings.GetBool();
	outInput.doubleWindings  = cm_brushWindingsDouble.GetBool();
	outInput.mapPointsDouble = cm_mapPointsDouble.GetBool();

	const int numChunks = mapFile->GetNumShareChunks();
	outInput.chunks.resize( ( size_t )numChunks );

	for( int c = 0; c < numChunks; ++c )
	{
		const idMapShareChunk& sc = mapFile->GetShareChunk( c );
		if( sc.entity == NULL )
		{
			SetShareErrFmt( outError, "share chunk[%d] '%s' has NULL entity", c, sc.name.c_str() );
			return false;
		}
		const idMapEntity* ent = sc.entity;
		const idVec3 entOffset = ent->originOffset;
		cmShareChunkDef_t& dstChunk = outInput.chunks[ ( size_t )c ];

		for( int p = 0; p < ent->GetNumPrimitives(); ++p )
		{
			const idMapPrimitive* prim = ent->GetPrimitive( p );
			if( prim == NULL || prim->GetType() != idMapPrimitive::TYPE_BRUSH )
			{
				continue;
			}
			const idMapBrush* mb = static_cast<const idMapBrush*>( prim );
			const int numSides = mb->GetNumSides();
			if( numSides <= 0 || numSides > CM_MAX_BRUSH_PLANES )
			{
				continue;
			}

			cmShareChunkBrush_t dstBrush;
			dstBrush.sides.resize( ( size_t )numSides );
			int32_t brushContents = 0;

			for( int s = 0; s < numSides; ++s )
			{
				const idMapBrushSide* side = mb->GetSide( s );
				cmShareChunkSide_t& dstSide = dstBrush.sides[ ( size_t )s ];
				const char* matName = side->GetMaterial();
				dstSide.materialName = ( matName != NULL ) ? matName : "";
				const idMaterial* mat = ( declManager != NULL && !dstSide.materialName.IsEmpty() )
					? declManager->FindMaterial( dstSide.materialName.c_str() )
					: NULL;
				const int sideSolid = ( mat != NULL ) ? ( mat->GetContentFlags() & CONTENTS_REMOVE_UTIL ) : 0;
				if( s < numSides - 1 )
				{
					brushContents |= sideSolid;
				}

				dstSide.sideFlags = 0u;
				if( sideSolid != 0 )
				{
					dstSide.sideFlags |= CMSH_SIDE_SOLID;
				}

				if( side->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 )
				{
					dstSide.sideFlags |= CMSH_SIDE_VALVE220;
					// Match MapShare_ExpandBrush: always extract chunk-local double points verbatim
					side->GetPlanePoints( dstSide.pts, true );
				}
				else
				{
					idPlane pl = side->GetPlane();
					pl.TranslateSelf( -entOffset );
					SynthesizePlanePointsDouble( pl, dstSide.pts );
				}
			}

			dstBrush.contents = brushContents;
			dstChunk.brushes.push_back( std::move( dstBrush ) );
		}
	}

	const int numPlaces = mapFile->GetNumSharePlaces();
	outInput.records.resize( ( size_t )numPlaces );
	for( int r = 0; r < numPlaces; ++r )
	{
		const idMapSharePlace& sp = mapFile->GetSharePlace( r );
		if( sp.chunkIndex < 0 || sp.chunkIndex >= numChunks )
		{
			SetShareErrFmt( outError, "share place[%d] invalid chunkIndex %d", r, sp.chunkIndex );
			return false;
		}
		cmShareRecordDef_t& dstRec = outInput.records[ ( size_t )r ];
		dstRec.chunkIndex = ( uint32_t )sp.chunkIndex;
		for( int k = 0; k < 3; ++k ) { dstRec.origin[ k ]   = sp.origin[ k ]; }
		for( int k = 0; k < 9; ++k ) { dstRec.rotation[ k ] = sp.rotation[ k ]; }
	}

	return true;
}

/*
===============================================================================
	CM_ShareEncodeModel0
	Encodes world model 0 into Base indices + self-contained 'CMSH' Form (b)
	predictive payload. Guarantees 100% slot coverage of M_U.
===============================================================================
*/
bool CM_ShareEncodeModel0( const cm_model_t* model,
						   const std::vector<const cm_polygon_t*>& modelPolys,
						   const std::vector<const cm_brush_t*>& modelBrushes,
						   uint32_t mapCRC,
						   const cmShareEncodeInput_t& input,
						   const std::function<bool( const idMaterial*, int32_t& )>& addMaterialFn,
						   cmShareEncodedModel_t& outEncoded,
						   idStr* outError )
{
	outEncoded = cmShareEncodedModel_t{};

	if( model == NULL || input.chunks.empty() || input.records.empty() )
	{
		SetShareErrFmt( outError, "CM_ShareEncodeModel0: invalid model or empty chunks/records" );
		return false;
	}

	const uint32_t totalVertices = ( uint32_t )model->numVertices;
	const uint32_t totalEdges    = ( uint32_t )model->numEdges;
	const uint32_t totalPolygons = ( uint32_t )modelPolys.size();
	const uint32_t totalBrushes  = ( uint32_t )modelBrushes.size();

	// Resolve chunk side material indices into container MATS table (self-contained C-11)
	std::vector<cmShareChunkDef_t> resolvedChunks = input.chunks;
	for( size_t c = 0; c < resolvedChunks.size(); ++c )
	{
		for( size_t bi = 0; bi < resolvedChunks[ c ].brushes.size(); ++bi )
		{
			cmShareChunkBrush_t& cb = resolvedChunks[ c ].brushes[ bi ];
			for( size_t si = 0; si < cb.sides.size(); ++si )
			{
				cmShareChunkSide_t& side = cb.sides[ si ];
				const idMaterial* mat = ( declManager != NULL && !side.materialName.IsEmpty() )
					? declManager->FindMaterial( side.materialName.c_str() )
					: NULL;
				int32_t matIdx = -1;
				if( !addMaterialFn( mat, matIdx ) )
				{
					SetShareErrFmt( outError, "CM_ShareEncodeModel0: addMaterial failed for chunk side" );
					return false;
				}
				side.materialIdx = matIdx;
			}
		}
	}

	// Pre-resolve every polygon and brush material index in M_U
	std::vector<int32_t> polyMatIdx( totalPolygons, -1 );
	for( uint32_t pi = 0; pi < totalPolygons; ++pi )
	{
		if( !addMaterialFn( modelPolys[ pi ]->material, polyMatIdx[ pi ] ) )
		{
			SetShareErrFmt( outError, "CM_ShareEncodeModel0: addMaterial failed for polygon %u", ( unsigned int )pi );
			return false;
		}
	}
	std::vector<int32_t> brushMatIdx( totalBrushes, -1 );
	for( uint32_t bi = 0; bi < totalBrushes; ++bi )
	{
		if( !addMaterialFn( modelBrushes[ bi ]->material, brushMatIdx[ bi ] ) )
		{
			SetShareErrFmt( outError, "CM_ShareEncodeModel0: addMaterial failed for brush %u", ( unsigned int )bi );
			return false;
		}
	}

	// Build O(1) lookup tables over M_U's vertices, brushes, edges, and polygons
	std::unordered_map<vertKey_t, std::vector<uint32_t>, vertKeyHash_t> vertLookup;
	vertLookup.reserve( totalVertices );
	for( uint32_t vi = 0; vi < totalVertices; ++vi )
	{
		const idVec3& p = model->vertices[ vi ].p;
		vertKey_t k = { FloatBitsExact( p.x ), FloatBitsExact( p.y ), FloatBitsExact( p.z ) };
		vertLookup[ k ].push_back( vi );
	}

	std::unordered_map<brushKey_t, std::vector<uint32_t>, brushKeyHash_t> brushLookup;
	brushLookup.reserve( totalBrushes );
	for( uint32_t bi = 0; bi < totalBrushes; ++bi )
	{
		const cm_brush_t* b = modelBrushes[ bi ];
		brushKey_t k = { b->contents, ( uint32_t )b->numPlanes, HashBrushGeom( b->bounds, b->planes, b->numPlanes ) };
		brushLookup[ k ].push_back( bi );
	}

	std::unordered_map<edgeVertPairKey_t, std::vector<uint32_t>, edgeVertPairHash_t> edgeLookup;
	edgeLookup.reserve( totalEdges );
	// Keep dummy edge 0 in Base
	for( uint32_t ei = 1u; ei < totalEdges; ++ei )
	{
		const int32_t a = model->edges[ ei ].vertexNum[ 0 ];
		const int32_t b = model->edges[ ei ].vertexNum[ 1 ];
		edgeVertPairKey_t k = { ( a < b ) ? a : b, ( a < b ) ? b : a };
		edgeLookup[ k ].push_back( ei );
	}

	std::unordered_map<polyPlaneMatKey_t, std::vector<uint32_t>, polyPlaneMatKeyHash_t> polyLookup;
	polyLookup.reserve( totalPolygons );
	for( uint32_t pi = 0; pi < totalPolygons; ++pi )
	{
		const cm_polygon_t* p = modelPolys[ pi ];
		polyPlaneMatKey_t k =
		{
			polyMatIdx[ pi ],
			FloatBitsExact( p->plane[ 0 ] ), FloatBitsExact( p->plane[ 1 ] ),
			FloatBitsExact( p->plane[ 2 ] ), FloatBitsExact( p->plane[ 3 ] )
		};
		polyLookup[ k ].push_back( pi );
	}

	uint32_t cmshFlags = 0u;
	if( input.textCanonFloats ) { cmshFlags |= CMSH_FLAG_TEXT_CANON_FLOATS; }
	if( input.localWindings )   { cmshFlags |= CMSH_FLAG_LOCAL_WINDINGS; }
	if( input.doubleWindings )  { cmshFlags |= CMSH_FLAG_DOUBLE_WINDINGS; }
	if( input.mapPointsDouble ) { cmshFlags |= CMSH_FLAG_MAP_POINTS_DOUBLE; }

	std::vector<uint8_t> vertClaimed( totalVertices, 0u );
	std::vector<uint8_t> edgeClaimed( totalEdges, 0u );
	std::vector<uint8_t> polyClaimed( totalPolygons, 0u );
	std::vector<uint8_t> brushClaimed( totalBrushes, 0u );

	std::vector<cmShareParsedRecord_t> encodedRecords( input.records.size() );
	cmShareStats_t stats;
	stats.valid         = true;
	stats.wasEncode     = true;
	stats.numChunks     = ( uint32_t )resolvedChunks.size();
	stats.numRecords    = ( uint32_t )input.records.size();
	stats.totalVertices = totalVertices;
	stats.totalEdges    = totalEdges;
	stats.totalPolygons = totalPolygons;
	stats.totalBrushes  = totalBrushes;

	cmPredRecordResult_t pred;
	std::vector<uint32_t> predPointSlot;

	// Replay records serially in record order (B-40)
	for( size_t ri = 0; ri < input.records.size(); ++ri )
	{
		const cmShareRecordDef_t& rec = input.records[ ri ];
		if( rec.chunkIndex >= resolvedChunks.size() )
		{
			SetShareErrFmt( outError, "CM_ShareEncodeModel0: record[%llu] chunkIndex %u OOB",
							( unsigned long long )ri, ( unsigned int )rec.chunkIndex );
			return false;
		}
		if( !AllFiniteF64( rec.origin, 3 ) || !AllFiniteF64( rec.rotation, 9 ) )
		{
			SetShareErrFmt( outError, "CM_ShareEncodeModel0: record[%llu] non-finite transform", ( unsigned long long )ri );
			return false;
		}

		cmShareParsedRecord_t& dstRec = encodedRecords[ ri ];
		dstRec.chunkIndex = rec.chunkIndex;
		for( int k = 0; k < 3; ++k ) { dstRec.origin[ k ]   = rec.origin[ k ]; }
		for( int k = 0; k < 9; ++k ) { dstRec.rotation[ k ] = rec.rotation[ k ]; }

		const cmShareChunkDef_t& chunk = resolvedChunks[ rec.chunkIndex ];
		CM_SharePredictRecord( chunk, rec.origin, rec.rotation, cmshFlags, pred );

		// 1. Match predicted brushes bit-for-bit against M_U's unclaimed brushes
		for( size_t cb = 0; cb < pred.brushes.size(); ++cb )
		{
			const cmPredBrush_t& pb = pred.brushes[ cb ];
			if( pb.contents == 0 || pb.planes.empty() )
			{
				continue;
			}
			brushKey_t bk = { pb.contents, ( uint32_t )pb.planes.size(),
							  HashBrushGeom( pb.bounds, pb.planes.data(), ( int )pb.planes.size() ) };
			auto it = brushLookup.find( bk );
			if( it == brushLookup.end() )
			{
				continue;
			}
			for( size_t idx = 0; idx < it->second.size(); ++idx )
			{
				const uint32_t bSlot = it->second[ idx ];
				if( brushClaimed[ bSlot ] )
				{
					continue;
				}
				const cm_brush_t* b = modelBrushes[ bSlot ];
				if( BrushGeomBitEqual( b, pb ) )
				{
					brushClaimed[ bSlot ] = 1u;
					cmShareParsedBrushRec_t br;
					br.flags          = CMSH_BRUSH_PREDICTED;
					br.chunkBrushIdx  = ( uint32_t )cb;
					br.finalBrushSlot = bSlot;
					br.numPlanes      = ( uint32_t )b->numPlanes;
					if( b->primitiveNum != 0 )
					{
						br.flags |= CMSH_BRUSH_HAS_PRIM_NUM;
						br.primitiveNum = b->primitiveNum;
					}
					if( brushMatIdx[ bSlot ] >= 0 )
					{
						br.flags |= CMSH_BRUSH_HAS_MATERIAL;
						br.materialIdx = brushMatIdx[ bSlot ];
					}
					dstRec.brushes.push_back( std::move( br ) );
					stats.brushPredHits++;
					break;
				}
			}
		}

		// 2. Match predicted winding vertices bit-for-bit against M_U's unclaimed vertices
		predPointSlot.assign( pred.points.size(), UINT32_MAX );
		for( size_t ptIdx = 0; ptIdx < pred.points.size(); ++ptIdx )
		{
			const idVec3& pt = pred.points[ ptIdx ];
			vertKey_t vk = { FloatBitsExact( pt.x ), FloatBitsExact( pt.y ), FloatBitsExact( pt.z ) };
			auto it = vertLookup.find( vk );
			if( it == vertLookup.end() )
			{
				continue;
			}
			// First try claiming an unclaimed vertex at this exact position
			uint32_t matchedSlot = UINT32_MAX;
			for( size_t j = 0; j < it->second.size(); ++j )
			{
				const uint32_t vSlot = it->second[ j ];
				if( !vertClaimed[ vSlot ] )
				{
					vertClaimed[ vSlot ] = 1u;
					matchedSlot = vSlot;
					cmShareParsedVertRec_t vr;
					vr.predPointId   = ( uint32_t )ptIdx;
					vr.finalVertSlot = vSlot;
					dstRec.verts.push_back( vr );
					stats.vertPredHits++;
					break;
				}
			}
			if( matchedSlot != UINT32_MAX )
			{
				predPointSlot[ ptIdx ] = matchedSlot;
			}
			else
			{
				// Already claimed by this record's earlier side? Record its slot for edge prediction ONLY if claimed in THIS record!
				for( size_t v = 0; v < dstRec.verts.size(); ++v )
				{
					const uint32_t prevSlot = dstRec.verts[ v ].finalVertSlot;
					const idVec3& prevP = model->vertices[ prevSlot ].p;
					if( FloatBitsExact( prevP.x ) == vk.bx &&
						FloatBitsExact( prevP.y ) == vk.by &&
						FloatBitsExact( prevP.z ) == vk.bz )
					{
						predPointSlot[ ptIdx ] = prevSlot;
						break;
					}
				}
			}
		}

		// 3. Match predicted edges whose endpoints were both resolved within this record
		for( size_t peIdx = 0; peIdx < pred.edges.size(); ++peIdx )
		{
			const cmPredEdge_t& pe = pred.edges[ peIdx ];
			const uint32_t vA = predPointSlot[ pe.ptA ];
			const uint32_t vB = predPointSlot[ pe.ptB ];
			if( vA == UINT32_MAX || vB == UINT32_MAX || vA == vB )
			{
				continue;
			}
			const int32_t ia = ( int32_t )vA;
			const int32_t ib = ( int32_t )vB;
			edgeVertPairKey_t ek = { ( ia < ib ) ? ia : ib, ( ia < ib ) ? ib : ia };
			auto it = edgeLookup.find( ek );
			if( it == edgeLookup.end() )
			{
				continue;
			}
			for( size_t j = 0; j < it->second.size(); ++j )
			{
				const uint32_t eSlot = it->second[ j ];
				if( edgeClaimed[ eSlot ] )
				{
					continue;
				}
				const cm_edge_t& e = model->edges[ eSlot ];
				const bool fwd = ( e.vertexNum[ 0 ] == ia && e.vertexNum[ 1 ] == ib );
				const bool rev = ( e.vertexNum[ 0 ] == ib && e.vertexNum[ 1 ] == ia );
				if( !fwd && !rev )
				{
					continue;
				}
				edgeClaimed[ eSlot ] = 1u;
				cmShareParsedEdgeRec_t er;
				er.finalEdgeSlot = eSlot;
				er.numUsers      = e.numUsers;
				er.internal      = e.internal;
				er.predEdgeId    = ( uint32_t )peIdx;
				er.flags         = CMSH_EDGE_VERTS_PREDICTED | ( rev ? CMSH_EDGE_PRED_REVERSED : 0u );
				if( e.numUsers <= 2u )
				{
					er.flags |= ( uint8_t )( e.numUsers & CMSH_EDGE_USERS_MASK );
				}
				else
				{
					er.flags |= CMSH_EDGE_USERS_MASK;
				}
				if( e.internal == 1u )
				{
					er.flags |= CMSH_EDGE_INTERNAL_BIT;
				}
				else if( e.internal > 1u )
				{
					er.flags |= CMSH_EDGE_INTERNAL_EXT;
				}
				dstRec.edges.push_back( er );
				stats.edgePredHits++;
				break;
			}
		}

		// 4. Match predicted brush sides against M_U's unclaimed polygons (plane + material bit-exact)
		for( size_t psIdx = 0; psIdx < pred.sides.size(); ++psIdx )
		{
			const cmPredSide_t& ps = pred.sides[ psIdx ];
			polyPlaneMatKey_t pk =
			{
				ps.materialIdx,
				FloatBitsExact( ps.plane[ 0 ] ), FloatBitsExact( ps.plane[ 1 ] ),
				FloatBitsExact( ps.plane[ 2 ] ), FloatBitsExact( ps.plane[ 3 ] )
			};
			auto it = polyLookup.find( pk );
			if( it == polyLookup.end() )
			{
				continue;
			}
			// Compute bounding box of the predicted side winding to prefer the polygon belonging to THIS copy
			idBounds psBounds;
			psBounds.Clear();
			for( uint32_t k = 0; k < ps.numPoints; ++k )
			{
				psBounds.AddPoint( pred.points[ ps.firstPoint + k ] );
			}
			psBounds.ExpandSelf( 1.0f );

			for( size_t j = 0; j < it->second.size(); ++j )
			{
				const uint32_t pSlot = it->second[ j ];
				if( polyClaimed[ pSlot ] )
				{
					continue;
				}
				const cm_polygon_t* p = modelPolys[ pSlot ];
				if( !psBounds.IntersectsBounds( p->bounds ) )
				{
					continue;
				}
				polyClaimed[ pSlot ] = 1u;

				// Also claim any unclaimed edges referenced by this polygon via compact delta encoding (no normal stored!)
				for( int ek = 0; ek < p->numEdges; ++ek )
				{
					const uint32_t eSlot = ( uint32_t )abs( p->edges[ ek ] );
					if( eSlot > 0u && eSlot < totalEdges && !edgeClaimed[ eSlot ] )
					{
						edgeClaimed[ eSlot ] = 1u;
						const cm_edge_t& e = model->edges[ eSlot ];
						cmShareParsedEdgeRec_t er;
						er.finalEdgeSlot = eSlot;
						er.numUsers      = e.numUsers;
						er.internal      = e.internal;
						er.v0            = e.vertexNum[ 0 ];
						er.v1            = e.vertexNum[ 1 ];
						er.flags         = 0u; // explicit delta v0, v1
						if( e.numUsers <= 2u )
						{
							er.flags |= ( uint8_t )( e.numUsers & CMSH_EDGE_USERS_MASK );
						}
						else
						{
							er.flags |= CMSH_EDGE_USERS_MASK;
						}
						if( e.internal == 1u )
						{
							er.flags |= CMSH_EDGE_INTERNAL_BIT;
						}
						else if( e.internal > 1u )
						{
							er.flags |= CMSH_EDGE_INTERNAL_EXT;
						}
						dstRec.edges.push_back( er );
						stats.edgeLiterals++;
					}
				}

				cmShareParsedPolyRec_t pr;
				pr.predSideId    = ( uint32_t )psIdx;
				pr.finalPolySlot = pSlot;
				if( p->numEdges < 0 || p->numEdges > CM_MAX_POLYGON_EDGES )
				{
					SetShareErrFmt( outError, "CM_ShareEncodeModel0: polygon %u has %d edges (max %d)",
									( unsigned int )pSlot, p->numEdges, CM_MAX_POLYGON_EDGES );
					return false;
				}
				pr.numEdges      = ( uint16_t )p->numEdges;
				pr.flags         = 0u;
				for( int ek = 0; ek < p->numEdges; ++ek )
				{
					pr.edges[ ek ] = p->edges[ ek ];
				}

				const int defaultContents = ( p->material != NULL ) ? p->material->GetContentFlags() : 0;
				if( p->contents != defaultContents )
				{
					pr.flags |= CMSH_POLY_CONTENTS_OVERRIDE;
					pr.contents = p->contents;
				}

				idBounds tightB;
				ComputePolyTightBounds( model, p->edges, p->numEdges, tightB );
				if( std::memcmp( &tightB, &p->bounds, sizeof( idBounds ) ) == 0 )
				{
					pr.flags |= CMSH_POLY_BOUNDS_FROM_EDGES;
					stats.polyBoundsHits++;
				}
				else
				{
					pr.bounds[ 0 ] = p->bounds[ 0 ][ 0 ];
					pr.bounds[ 1 ] = p->bounds[ 0 ][ 1 ];
					pr.bounds[ 2 ] = p->bounds[ 0 ][ 2 ];
					pr.bounds[ 3 ] = p->bounds[ 1 ][ 0 ];
					pr.bounds[ 4 ] = p->bounds[ 1 ][ 1 ];
					pr.bounds[ 5 ] = p->bounds[ 1 ][ 2 ];
				}

				dstRec.polys.push_back( pr );
				stats.polyPredHits++;
				break;
			}
		}
	}

	// Collect all unclaimed elements into strictly ascending Base slot arrays
	outEncoded.baseVertIndices.reserve( totalVertices );
	for( uint32_t vi = 0; vi < totalVertices; ++vi )
	{
		if( !vertClaimed[ vi ] ) { outEncoded.baseVertIndices.push_back( vi ); }
	}
	outEncoded.baseEdgeIndices.reserve( totalEdges );
	for( uint32_t ei = 0; ei < totalEdges; ++ei )
	{
		if( !edgeClaimed[ ei ] ) { outEncoded.baseEdgeIndices.push_back( ei ); }
	}
	outEncoded.basePolyIndices.reserve( totalPolygons );
	for( uint32_t pi = 0; pi < totalPolygons; ++pi )
	{
		if( !polyClaimed[ pi ] ) { outEncoded.basePolyIndices.push_back( pi ); }
	}
	outEncoded.baseBrushIndices.reserve( totalBrushes );
	for( uint32_t bi = 0; bi < totalBrushes; ++bi )
	{
		if( !brushClaimed[ bi ] ) { outEncoded.baseBrushIndices.push_back( bi ); }
	}

	// Simulate CalculateEdgeNormals to find any 1-bit edge normal overrides
	std::vector<idVec3> recomputedNormals( totalEdges, vec3_origin );
	int recomputedSharpEdges = 0;
	if( model->node != NULL && totalEdges > 0u )
	{
		cmVisitedSet_t visited;
		visited.Reserve( ( int )totalPolygons );
		SimulateCalculateEdgeNormals_r( model, model->node, visited, recomputedNormals, recomputedSharpEdges );
	}
	std::vector<cmShareNormalOverride_t> normalOverrides;
	for( uint32_t ei = 0; ei < totalEdges; ++ei )
	{
		if( std::memcmp( &recomputedNormals[ ei ], &model->edges[ ei ].normal, sizeof( idVec3 ) ) != 0 )
		{
			cmShareNormalOverride_t ov;
			ov.edgeIdx     = ei;
			ov.normal[ 0 ] = model->edges[ ei ].normal.x;
			ov.normal[ 1 ] = model->edges[ ei ].normal.y;
			ov.normal[ 2 ] = model->edges[ ei ].normal.z;
			normalOverrides.push_back( ov );
		}
	}

	uint32_t actualInternalEdges = 0u;
	for( uint32_t ei = 0; ei < totalEdges; ++ei )
	{
		actualInternalEdges += ( uint32_t )model->edges[ ei ].internal;
	}

	const uint64_t fullDigest64 = CM_ComputeModelDigest64( model );

	cmshHeader_t hdr;
	std::memset( &hdr, 0, sizeof( hdr ) );
	std::memcpy( hdr.magic, CMSH_MAGIC, 4 );
	hdr.version                  = CMSH_VERSION;
	hdr.flags                    = cmshFlags;
	hdr.mapCRC                   = mapCRC;
	hdr.fullModelDigest64        = fullDigest64;
	hdr.totalVertices            = totalVertices;
	hdr.totalEdges               = totalEdges;
	hdr.totalPolygons            = totalPolygons;
	hdr.totalBrushes             = totalBrushes;
	hdr.numBaseVertices          = ( uint32_t )outEncoded.baseVertIndices.size();
	hdr.numBaseEdges             = ( uint32_t )outEncoded.baseEdgeIndices.size();
	hdr.numBasePolygons          = ( uint32_t )outEncoded.basePolyIndices.size();
	hdr.numBaseBrushes           = ( uint32_t )outEncoded.baseBrushIndices.size();
	hdr.numChunks                = ( uint32_t )resolvedChunks.size();
	hdr.numRecords               = ( uint32_t )encodedRecords.size();
	hdr.expectedNumSharpEdges    = ( uint32_t )model->numSharpEdges;
	hdr.expectedNumInternalEdges = actualInternalEdges;
	hdr.numEdgeNormalOverrides   = ( uint32_t )normalOverrides.size();
	hdr.reserved                 = 0u;

	// Serialize 'CMSH' payload
	std::vector<byte>& buf = outEncoded.cmshPayload;
	buf.clear();
	buf.reserve( sizeof( cmshHeader_t ) + encodedRecords.size() * 256u + 4096u );

	// 1. Header
	WritePOD( buf, hdr );

	// 2. Self-contained chunk brush geometry (C-11)
	for( size_t c = 0; c < resolvedChunks.size(); ++c )
	{
		const cmShareChunkDef_t& ch = resolvedChunks[ c ];
		WriteVarU32( buf, ( uint32_t )ch.brushes.size() );
		for( size_t bi = 0; bi < ch.brushes.size(); ++bi )
		{
			const cmShareChunkBrush_t& cb = ch.brushes[ bi ];
			WriteVarU32( buf, ( uint32_t )cb.sides.size() );
			WritePOD( buf, cb.contents );
			for( size_t si = 0; si < cb.sides.size(); ++si )
			{
				const cmShareChunkSide_t& sd = cb.sides[ si ];
				WritePOD( buf, sd.materialIdx );
				WriteVarU32( buf, sd.sideFlags );
				WriteBytes( buf, sd.pts, sizeof( sd.pts ) );
			}
		}
	}

	// 3. Base slot maps (delta-varint strictly ascending)
	WriteStrictAscSlots( buf, outEncoded.baseVertIndices );
	WriteStrictAscSlots( buf, outEncoded.baseEdgeIndices );
	WriteStrictAscSlots( buf, outEncoded.basePolyIndices );
	WriteStrictAscSlots( buf, outEncoded.baseBrushIndices );

	// 4. Per-record predictive stream
	for( size_t ri = 0; ri < encodedRecords.size(); ++ri )
	{
		const cmShareParsedRecord_t& r = encodedRecords[ ri ];
		WriteVarU32( buf, r.chunkIndex );
		WriteBytes( buf, r.origin, sizeof( r.origin ) );
		WriteBytes( buf, r.rotation, sizeof( r.rotation ) );

		// Brushes
		WriteVarU32( buf, ( uint32_t )r.brushes.size() );
		int64_t prevBSlot = 0;
		for( size_t i = 0; i < r.brushes.size(); ++i )
		{
			const cmShareParsedBrushRec_t& b = r.brushes[ i ];
			WritePOD( buf, b.flags );
			if( ( b.flags & CMSH_BRUSH_PREDICTED ) != 0u )
			{
				WriteVarU32( buf, b.chunkBrushIdx );
			}
			WriteVarI64( buf, ( int64_t )b.finalBrushSlot - prevBSlot );
			prevBSlot = ( int64_t )b.finalBrushSlot;
			if( ( b.flags & CMSH_BRUSH_HAS_PRIM_NUM ) != 0u )
			{
				WritePOD( buf, b.primitiveNum );
			}
			if( ( b.flags & CMSH_BRUSH_HAS_MATERIAL ) != 0u )
			{
				WritePOD( buf, b.materialIdx );
			}
			if( ( b.flags & CMSH_BRUSH_PREDICTED ) == 0u )
			{
				WritePOD( buf, b.contents );
				WriteBytes( buf, b.bounds, sizeof( b.bounds ) );
				WriteVarU32( buf, b.numPlanes );
				if( b.numPlanes > 0u )
				{
					WriteBytes( buf, b.planes.data(), ( size_t )b.numPlanes * 4u * sizeof( float ) );
				}
			}
		}

		// Vertices
		WriteVarU32( buf, ( uint32_t )r.verts.size() );
		int64_t prevVSlot = 0;
		for( size_t i = 0; i < r.verts.size(); ++i )
		{
			const cmShareParsedVertRec_t& v = r.verts[ i ];
			WriteVarU32( buf, v.predPointId );
			WriteVarI64( buf, ( int64_t )v.finalVertSlot - prevVSlot );
			prevVSlot = ( int64_t )v.finalVertSlot;
		}

		// Edges
		WriteVarU32( buf, ( uint32_t )r.edges.size() );
		int64_t prevESlot = 0;
		int64_t prevEV0   = 0;
		for( size_t i = 0; i < r.edges.size(); ++i )
		{
			const cmShareParsedEdgeRec_t& e = r.edges[ i ];
			WritePOD( buf, e.flags );
			WriteVarI64( buf, ( int64_t )e.finalEdgeSlot - prevESlot );
			prevESlot = ( int64_t )e.finalEdgeSlot;
			if( ( e.flags & CMSH_EDGE_USERS_MASK ) == CMSH_EDGE_USERS_MASK )
			{
				WritePOD( buf, e.numUsers );
			}
			if( ( e.flags & CMSH_EDGE_INTERNAL_EXT ) != 0u )
			{
				WritePOD( buf, e.internal );
			}
			if( ( e.flags & CMSH_EDGE_VERTS_PREDICTED ) != 0u )
			{
				WriteVarU32( buf, e.predEdgeId );
			}
			else
			{
				WriteVarI64( buf, ( int64_t )e.v0 - prevEV0 );
				WriteVarI64( buf, ( int64_t )e.v1 - ( int64_t )e.v0 );
				prevEV0 = ( int64_t )e.v0;
			}
		}

		// Polygons
		WriteVarU32( buf, ( uint32_t )r.polys.size() );
		int64_t prevPSlot = 0;
		for( size_t i = 0; i < r.polys.size(); ++i )
		{
			const cmShareParsedPolyRec_t& p = r.polys[ i ];
			WritePOD( buf, p.flags );
			WriteVarU32( buf, p.predSideId );
			WriteVarI64( buf, ( int64_t )p.finalPolySlot - prevPSlot );
			prevPSlot = ( int64_t )p.finalPolySlot;
			if( ( p.flags & CMSH_POLY_CONTENTS_OVERRIDE ) != 0u )
			{
				WritePOD( buf, p.contents );
			}
			WriteVarU32( buf, ( uint32_t )p.numEdges );
			int64_t prevEdgeNum = 0;
			for( uint16_t ek = 0; ek < p.numEdges; ++ek )
			{
				WriteVarI64( buf, ( int64_t )p.edges[ ek ] - prevEdgeNum );
				prevEdgeNum = ( int64_t )p.edges[ ek ];
			}
			if( ( p.flags & CMSH_POLY_BOUNDS_FROM_EDGES ) == 0u )
			{
				WriteBytes( buf, p.bounds, sizeof( p.bounds ) );
			}
		}
	}

	// 5. Edge normal overrides
	for( size_t i = 0; i < normalOverrides.size(); ++i )
	{
		WriteVarU32( buf, normalOverrides[ i ].edgeIdx );
		WriteBytes( buf, normalOverrides[ i ].normal, sizeof( normalOverrides[ i ].normal ) );
	}

	stats.baseVertices        = hdr.numBaseVertices;
	stats.baseEdges           = hdr.numBaseEdges;
	stats.basePolygons        = hdr.numBasePolygons;
	stats.baseBrushes         = hdr.numBaseBrushes;
	stats.edgeNormalOverrides = hdr.numEdgeNormalOverrides;
	stats.cmshSectionBytes    = ( uint64_t )buf.size();
	stats.digest64            = fullDigest64;
	outEncoded.stats          = stats;
	CM_ShareRecordStats( stats );
	return true;
}

/*
===============================================================================
	CM_ShareParseAndValidate (Pass 1 — Zero Slab Allocation)
	Strictly validates every byte, count, offset, slot uniqueness/coverage,
	and precomputes exact per-slot polygon/brush byte sizes for Pass 2.
===============================================================================
*/
bool CM_ShareParseAndValidate( const byte* cmshPtr,
							   uint64_t cmshSize,
							   const cmUbcModelDesc_t& desc0,
							   const byte* polySecPtr,
							   const byte* brshSecPtr,
							   uint32_t numMaterials,
							   uint32_t expectedMapCRC,
							   cmShareDecodedPlan_t& outPlan,
							   idStr* outError )
{
	outPlan = cmShareDecodedPlan_t{};
	if( cmshPtr == NULL || cmshSize < sizeof( cmshHeader_t ) )
	{
		SetShareErrFmt( outError, "CMSH section truncated (< %zu bytes)", sizeof( cmshHeader_t ) );
		return false;
	}

	idBinSpanReader sr( cmshPtr, ( size_t )cmshSize );
	cmshHeader_t& hdr = outPlan.header;
	if( !sr.ReadPOD( hdr ) )
	{
		SetShareErrFmt( outError, "CMSH failed reading header" );
		return false;
	}
	if( std::memcmp( hdr.magic, CMSH_MAGIC, 4 ) != 0 )
	{
		SetShareErrFmt( outError, "CMSH bad magic" );
		return false;
	}
	if( hdr.version != CMSH_VERSION )
	{
		SetShareErrFmt( outError, "CMSH unsupported version %u", ( unsigned int )hdr.version );
		return false;
	}
	if( ( hdr.flags & ~CMSH_KNOWN_FLAGS ) != 0u || hdr.reserved != 0u )
	{
		SetShareErrFmt( outError, "CMSH unknown flags 0x%x or non-zero reserved %u",
						( unsigned int )hdr.flags, ( unsigned int )hdr.reserved );
		return false;
	}
	if( expectedMapCRC != 0u && hdr.mapCRC != expectedMapCRC )
	{
		SetShareErrFmt( outError, "CMSH mapCRC 0x%08x != expected 0x%08x",
						( unsigned int )hdr.mapCRC, ( unsigned int )expectedMapCRC );
		return false;
	}

	if( hdr.totalVertices > ( uint32_t )INT_MAX || hdr.totalEdges > ( uint32_t )INT_MAX ||
		hdr.totalPolygons > ( uint32_t )INT_MAX || hdr.totalBrushes > ( uint32_t )INT_MAX ||
		hdr.expectedNumSharpEdges > ( uint32_t )INT_MAX || hdr.expectedNumInternalEdges > ( uint32_t )INT_MAX ||
		hdr.numBaseVertices != desc0.numVertices || hdr.numBaseEdges != desc0.numEdges ||
		hdr.numBasePolygons != desc0.numPolygons || hdr.numBaseBrushes != desc0.numBrushes ||
		hdr.numBaseVertices > hdr.totalVertices || hdr.numBaseEdges > hdr.totalEdges ||
		hdr.numBasePolygons > hdr.totalPolygons || hdr.numBaseBrushes > hdr.totalBrushes )
	{
		SetShareErrFmt( outError, "CMSH header counts inconsistent with MODL[0] base counts" );
		return false;
	}
	if( hdr.numChunks == 0u || hdr.numChunks > ( 1u << 16 ) ||
		hdr.numRecords == 0u || hdr.numRecords > ( 1u << 22 ) ||
		hdr.numEdgeNormalOverrides > hdr.totalEdges )
	{
		SetShareErrFmt( outError, "CMSH invalid chunks/records/overrides count" );
		return false;
	}

	// WP-SL4 (Fable M1): prevent Pass-1 allocation amplification bombs before reading the stream.
	// Minimum encoded bytes per stamped item: vert 2, edge 3, poly 4, brush 2, record 101, override 13, chunk 1.
	{
		const uint64_t sv = ( uint64_t )( hdr.totalVertices - hdr.numBaseVertices );
		const uint64_t se = ( uint64_t )( hdr.totalEdges - hdr.numBaseEdges );
		const uint64_t sp = ( uint64_t )( hdr.totalPolygons - hdr.numBasePolygons );
		const uint64_t sb = ( uint64_t )( hdr.totalBrushes - hdr.numBaseBrushes );
		const uint64_t minPayloadBytes = sizeof( cmshHeader_t )
			+ sv * 2ULL + se * 3ULL + sp * 4ULL + sb * 2ULL
			+ ( uint64_t )hdr.numRecords * 101ULL
			+ ( uint64_t )hdr.numEdgeNormalOverrides * 13ULL
			+ ( uint64_t )hdr.numChunks;
		if( minPayloadBytes > cmshSize )
		{
			SetShareErrFmt( outError, "CMSH header counts exceed section size (%llu min bytes > %llu)",
							( unsigned long long )minPayloadBytes, ( unsigned long long )cmshSize );
			return false;
		}
	}

	auto safeAddDelta = []( int64_t prev, int64_t delta, int64_t& out ) -> bool
	{
		static constexpr int64_t kMaxAbsDelta = ( int64_t )INT32_MAX * 2LL;
		if( delta < -kMaxAbsDelta || delta > kMaxAbsDelta )
		{
			return false;
		}
		out = prev + delta;
		return true;
	};

	// 1. Parse self-contained chunk geometry
	outPlan.chunks.resize( hdr.numChunks );
	for( uint32_t c = 0; c < hdr.numChunks; ++c )
	{
		uint32_t numBrushes = 0u;
		if( !ReadVarU32( sr, numBrushes ) || numBrushes > ( 1u << 16 ) )
		{
			SetShareErrFmt( outError, "CMSH chunk[%u] invalid numBrushes", ( unsigned int )c );
			return false;
		}
		outPlan.chunks[ c ].brushes.resize( numBrushes );
		for( uint32_t bi = 0; bi < numBrushes; ++bi )
		{
			cmShareChunkBrush_t& cb = outPlan.chunks[ c ].brushes[ bi ];
			uint32_t numSides = 0u;
			if( !ReadVarU32( sr, numSides ) || numSides > ( uint32_t )CM_MAX_BRUSH_PLANES || !sr.ReadPOD( cb.contents ) )
			{
				SetShareErrFmt( outError, "CMSH chunk[%u].brush[%u] invalid header", ( unsigned int )c, ( unsigned int )bi );
				return false;
			}
			cb.sides.resize( numSides );
			for( uint32_t si = 0; si < numSides; ++si )
			{
				cmShareChunkSide_t& sd = cb.sides[ si ];
				if( !sr.ReadPOD( sd.materialIdx ) || !ReadVarU32( sr, sd.sideFlags ) ||
					!sr.Bytes( sd.pts, sizeof( sd.pts ) ) )
				{
					SetShareErrFmt( outError, "CMSH chunk[%u].brush[%u].side[%u] truncated",
									( unsigned int )c, ( unsigned int )bi, ( unsigned int )si );
					return false;
				}
				if( sd.materialIdx < -1 || ( sd.materialIdx >= 0 && ( uint32_t )sd.materialIdx >= numMaterials ) ||
					( sd.sideFlags & ~CMSH_KNOWN_SIDE_FLAGS ) != 0u ||
					!AllFiniteF64( &sd.pts[ 0 ][ 0 ], 9 ) )
				{
					SetShareErrFmt( outError, "CMSH chunk[%u].brush[%u].side[%u] invalid fields",
									( unsigned int )c, ( unsigned int )bi, ( unsigned int )si );
					return false;
				}
			}
		}
	}

	// 2. Parse strictly ascending base slot maps
	if( !ReadStrictAscSlots( sr, hdr.numBaseVertices, hdr.totalVertices, outPlan.baseVertSlots ) ||
		!ReadStrictAscSlots( sr, hdr.numBaseEdges,    hdr.totalEdges,    outPlan.baseEdgeSlots ) ||
		!ReadStrictAscSlots( sr, hdr.numBasePolygons, hdr.totalPolygons, outPlan.basePolySlots ) ||
		!ReadStrictAscSlots( sr, hdr.numBaseBrushes,  hdr.totalBrushes,  outPlan.baseBrushSlots ) )
	{
		SetShareErrFmt( outError, "CMSH invalid base slot map" );
		return false;
	}

	std::vector<uint8_t> vertSeen( hdr.totalVertices, 0u );
	std::vector<uint8_t> edgeSeen( hdr.totalEdges, 0u );
	std::vector<uint8_t> polySeen( hdr.totalPolygons, 0u );
	std::vector<uint8_t> brushSeen( hdr.totalBrushes, 0u );

	outPlan.polyEdgeCounts.assign( hdr.totalPolygons, 0u );
	outPlan.brushPlaneCounts.assign( hdr.totalBrushes, 0u );

	for( uint32_t i = 0; i < hdr.numBaseVertices; ++i ) { vertSeen[ outPlan.baseVertSlots[ i ] ] = 1u; }
	for( uint32_t i = 0; i < hdr.numBaseEdges; ++i )    { edgeSeen[ outPlan.baseEdgeSlots[ i ] ] = 1u; }
	for( uint32_t i = 0; i < hdr.numBasePolygons; ++i )
	{
		const uint32_t slot = outPlan.basePolySlots[ i ];
		polySeen[ slot ] = 1u;
		const cmUbcPolygon_t dp = ReadPodAt<cmUbcPolygon_t>( polySecPtr, desc0.firstPolygon + i );
		outPlan.polyEdgeCounts[ slot ] = dp.numEdges;
	}
	for( uint32_t i = 0; i < hdr.numBaseBrushes; ++i )
	{
		const uint32_t slot = outPlan.baseBrushSlots[ i ];
		brushSeen[ slot ] = 1u;
		const cmUbcBrush_t db = ReadPodAt<cmUbcBrush_t>( brshSecPtr, desc0.firstBrush + i );
		outPlan.brushPlaneCounts[ slot ] = db.numPlanes;
	}

	// 3. Parse per-record predictive entries
	static constexpr double kMaxShareOriginCoord = ( double )MAX_WORLD_COORD * 4.0;
	outPlan.records.resize( hdr.numRecords );
	for( uint32_t ri = 0; ri < hdr.numRecords; ++ri )
	{
		cmShareParsedRecord_t& r = outPlan.records[ ri ];
		if( !ReadVarU32( sr, r.chunkIndex ) || r.chunkIndex >= hdr.numChunks ||
			!sr.Bytes( r.origin, sizeof( r.origin ) ) ||
			!sr.Bytes( r.rotation, sizeof( r.rotation ) ) ||
			!AllFiniteF64( r.origin, 3 ) || !AllFiniteF64( r.rotation, 9 ) ||
			std::fabs( r.origin[ 0 ] ) > kMaxShareOriginCoord ||
			std::fabs( r.origin[ 1 ] ) > kMaxShareOriginCoord ||
			std::fabs( r.origin[ 2 ] ) > kMaxShareOriginCoord ||
			!MapShare_CheckRigid( r.rotation ) )
		{
			SetShareErrFmt( outError, "CMSH record[%u] invalid header/transform", ( unsigned int )ri );
			return false;
		}
		const cmShareChunkDef_t& chunk = outPlan.chunks[ r.chunkIndex ];

		// Brushes
		uint32_t numRecBrushes = 0u;
		if( !ReadVarU32( sr, numRecBrushes ) || numRecBrushes > hdr.totalBrushes )
		{
			SetShareErrFmt( outError, "CMSH record[%u] invalid numRecBrushes", ( unsigned int )ri );
			return false;
		}
		r.brushes.resize( numRecBrushes );
		int64_t prevBSlot = 0;
		for( uint32_t i = 0; i < numRecBrushes; ++i )
		{
			cmShareParsedBrushRec_t& b = r.brushes[ i ];
			if( !sr.ReadU8( b.flags ) || ( b.flags & ~CMSH_KNOWN_BRUSH_FLAGS ) != 0u )
			{
				SetShareErrFmt( outError, "CMSH record[%u].brush[%u] invalid flags", ( unsigned int )ri, ( unsigned int )i );
				return false;
			}
			if( ( b.flags & CMSH_BRUSH_PREDICTED ) != 0u )
			{
				if( !ReadVarU32( sr, b.chunkBrushIdx ) || b.chunkBrushIdx >= chunk.brushes.size() )
				{
					SetShareErrFmt( outError, "CMSH record[%u].brush[%u] chunkBrushIdx OOB", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
				b.numPlanes = ( uint32_t )chunk.brushes[ b.chunkBrushIdx ].sides.size();
			}
			int64_t slotDelta = 0;
			int64_t slot64 = 0;
			if( !ReadVarI64( sr, slotDelta ) || !safeAddDelta( prevBSlot, slotDelta, slot64 ) )
			{
				SetShareErrFmt( outError, "CMSH record[%u].brush[%u] invalid slot delta", ( unsigned int )ri, ( unsigned int )i );
				return false;
			}
			if( slot64 < 0 || slot64 >= ( int64_t )hdr.totalBrushes )
			{
				SetShareErrFmt( outError, "CMSH record[%u].brush[%u] finalBrushSlot OOB", ( unsigned int )ri, ( unsigned int )i );
				return false;
			}
			b.finalBrushSlot = ( uint32_t )slot64;
			prevBSlot = slot64;
			if( brushSeen[ b.finalBrushSlot ] != 0u )
			{
				SetShareErrFmt( outError, "CMSH duplicate brush slot %u", ( unsigned int )b.finalBrushSlot );
				return false;
			}
			brushSeen[ b.finalBrushSlot ] = 1u;

			if( ( b.flags & CMSH_BRUSH_HAS_PRIM_NUM ) != 0u )
			{
				if( !sr.ReadPOD( b.primitiveNum ) )
				{
					SetShareErrFmt( outError, "CMSH record[%u].brush[%u] truncated primitiveNum", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
			}
			if( ( b.flags & CMSH_BRUSH_HAS_MATERIAL ) != 0u )
			{
				if( !sr.ReadPOD( b.materialIdx ) || b.materialIdx < 0 || ( uint32_t )b.materialIdx >= numMaterials )
				{
					SetShareErrFmt( outError, "CMSH record[%u].brush[%u] invalid materialIdx", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
			}
			if( ( b.flags & CMSH_BRUSH_PREDICTED ) == 0u )
			{
				if( !sr.ReadPOD( b.contents ) || !sr.Bytes( b.bounds, sizeof( b.bounds ) ) ||
					!ReadVarU32( sr, b.numPlanes ) || b.numPlanes > ( uint32_t )CM_MAX_BRUSH_PLANES ||
					!AllFiniteF32( b.bounds, 6 ) )
				{
					SetShareErrFmt( outError, "CMSH record[%u].brush[%u] invalid literal header", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
				b.planes.resize( ( size_t )b.numPlanes * 4u );
				if( b.numPlanes > 0u )
				{
					if( !sr.Bytes( b.planes.data(), b.planes.size() * sizeof( float ) ) ||
						!AllFiniteF32( b.planes.data(), ( int )b.planes.size() ) )
					{
						SetShareErrFmt( outError, "CMSH record[%u].brush[%u] invalid literal planes", ( unsigned int )ri, ( unsigned int )i );
						return false;
					}
				}
			}
			outPlan.brushPlaneCounts[ b.finalBrushSlot ] = b.numPlanes;
		}

		// Vertices
		uint32_t numRecVerts = 0u;
		if( !ReadVarU32( sr, numRecVerts ) || numRecVerts > hdr.totalVertices )
		{
			SetShareErrFmt( outError, "CMSH record[%u] invalid numRecVerts", ( unsigned int )ri );
			return false;
		}
		r.verts.resize( numRecVerts );
		int64_t prevVSlot = 0;
		for( uint32_t i = 0; i < numRecVerts; ++i )
		{
			cmShareParsedVertRec_t& v = r.verts[ i ];
			int64_t slotDelta = 0;
			int64_t slot64 = 0;
			if( !ReadVarU32( sr, v.predPointId ) || !ReadVarI64( sr, slotDelta ) || !safeAddDelta( prevVSlot, slotDelta, slot64 ) )
			{
				SetShareErrFmt( outError, "CMSH record[%u].vert[%u] invalid/truncated", ( unsigned int )ri, ( unsigned int )i );
				return false;
			}
			if( slot64 < 0 || slot64 >= ( int64_t )hdr.totalVertices )
			{
				SetShareErrFmt( outError, "CMSH record[%u].vert[%u] finalVertSlot OOB", ( unsigned int )ri, ( unsigned int )i );
				return false;
			}
			v.finalVertSlot = ( uint32_t )slot64;
			prevVSlot = slot64;
			if( vertSeen[ v.finalVertSlot ] != 0u )
			{
				SetShareErrFmt( outError, "CMSH duplicate vertex slot %u", ( unsigned int )v.finalVertSlot );
				return false;
			}
			vertSeen[ v.finalVertSlot ] = 1u;
		}

		// Edges
		uint32_t numRecEdges = 0u;
		if( !ReadVarU32( sr, numRecEdges ) || numRecEdges > hdr.totalEdges )
		{
			SetShareErrFmt( outError, "CMSH record[%u] invalid numRecEdges", ( unsigned int )ri );
			return false;
		}
		r.edges.resize( numRecEdges );
		int64_t prevESlot = 0;
		int64_t prevEV0   = 0;
		for( uint32_t i = 0; i < numRecEdges; ++i )
		{
			cmShareParsedEdgeRec_t& e = r.edges[ i ];
			int64_t slotDelta = 0;
			int64_t slot64 = 0;
			if( !sr.ReadU8( e.flags ) || ( e.flags & ~CMSH_KNOWN_EDGE_FLAGS ) != 0u ||
				!ReadVarI64( sr, slotDelta ) || !safeAddDelta( prevESlot, slotDelta, slot64 ) )
			{
				SetShareErrFmt( outError, "CMSH record[%u].edge[%u] invalid header", ( unsigned int )ri, ( unsigned int )i );
				return false;
			}
			if( slot64 < 0 || slot64 >= ( int64_t )hdr.totalEdges )
			{
				SetShareErrFmt( outError, "CMSH record[%u].edge[%u] finalEdgeSlot OOB", ( unsigned int )ri, ( unsigned int )i );
				return false;
			}
			e.finalEdgeSlot = ( uint32_t )slot64;
			prevESlot = slot64;
			if( edgeSeen[ e.finalEdgeSlot ] != 0u )
			{
				SetShareErrFmt( outError, "CMSH duplicate edge slot %u", ( unsigned int )e.finalEdgeSlot );
				return false;
			}
			edgeSeen[ e.finalEdgeSlot ] = 1u;

			const uint8_t uBits = e.flags & CMSH_EDGE_USERS_MASK;
			if( uBits == CMSH_EDGE_USERS_MASK )
			{
				if( !sr.ReadU16( e.numUsers ) )
				{
					SetShareErrFmt( outError, "CMSH record[%u].edge[%u] truncated numUsers", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
			}
			else
			{
				e.numUsers = ( uint16_t )uBits;
			}
			if( ( e.flags & CMSH_EDGE_INTERNAL_EXT ) != 0u )
			{
				if( !sr.ReadU16( e.internal ) )
				{
					SetShareErrFmt( outError, "CMSH record[%u].edge[%u] truncated internal", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
			}
			else
			{
				e.internal = ( ( e.flags & CMSH_EDGE_INTERNAL_BIT ) != 0u ) ? 1u : 0u;
			}

			if( ( e.flags & CMSH_EDGE_VERTS_PREDICTED ) != 0u )
			{
				if( !ReadVarU32( sr, e.predEdgeId ) )
				{
					SetShareErrFmt( outError, "CMSH record[%u].edge[%u] truncated predEdgeId", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
			}
			else
			{
				int64_t dv0 = 0, dv1 = 0;
				int64_t v0 = 0, v1 = 0;
				if( !ReadVarI64( sr, dv0 ) || !ReadVarI64( sr, dv1 ) ||
					!safeAddDelta( prevEV0, dv0, v0 ) || !safeAddDelta( v0, dv1, v1 ) )
				{
					SetShareErrFmt( outError, "CMSH record[%u].edge[%u] invalid/truncated verts", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
				if( v0 < 0 || v0 >= ( int64_t )hdr.totalVertices || v1 < 0 || v1 >= ( int64_t )hdr.totalVertices )
				{
					SetShareErrFmt( outError, "CMSH record[%u].edge[%u] vertex OOB", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
				e.v0 = ( int32_t )v0;
				e.v1 = ( int32_t )v1;
				prevEV0 = v0;
			}
		}

		// Polygons
		uint32_t numRecPolys = 0u;
		if( !ReadVarU32( sr, numRecPolys ) || numRecPolys > hdr.totalPolygons )
		{
			SetShareErrFmt( outError, "CMSH record[%u] invalid numRecPolys", ( unsigned int )ri );
			return false;
		}
		r.polys.resize( numRecPolys );
		int64_t prevPSlot = 0;
		for( uint32_t i = 0; i < numRecPolys; ++i )
		{
			cmShareParsedPolyRec_t& p = r.polys[ i ];
			int64_t slotDelta = 0;
			int64_t slot64 = 0;
			if( !sr.ReadU8( p.flags ) || ( p.flags & ~CMSH_KNOWN_POLY_FLAGS ) != 0u ||
				!ReadVarU32( sr, p.predSideId ) || !ReadVarI64( sr, slotDelta ) ||
				!safeAddDelta( prevPSlot, slotDelta, slot64 ) )
			{
				SetShareErrFmt( outError, "CMSH record[%u].poly[%u] invalid header", ( unsigned int )ri, ( unsigned int )i );
				return false;
			}
			if( slot64 < 0 || slot64 >= ( int64_t )hdr.totalPolygons )
			{
				SetShareErrFmt( outError, "CMSH record[%u].poly[%u] finalPolySlot OOB", ( unsigned int )ri, ( unsigned int )i );
				return false;
			}
			p.finalPolySlot = ( uint32_t )slot64;
			prevPSlot = slot64;
			if( polySeen[ p.finalPolySlot ] != 0u )
			{
				SetShareErrFmt( outError, "CMSH duplicate polygon slot %u", ( unsigned int )p.finalPolySlot );
				return false;
			}
			polySeen[ p.finalPolySlot ] = 1u;

			if( ( p.flags & CMSH_POLY_CONTENTS_OVERRIDE ) != 0u )
			{
				if( !sr.ReadPOD( p.contents ) )
				{
					SetShareErrFmt( outError, "CMSH record[%u].poly[%u] truncated contents", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
			}

			uint32_t numEdges = 0u;
			if( !ReadVarU32( sr, numEdges ) || numEdges > ( uint32_t )CM_MAX_POLYGON_EDGES )
			{
				SetShareErrFmt( outError, "CMSH record[%u].poly[%u] invalid numEdges %u",
								( unsigned int )ri, ( unsigned int )i, ( unsigned int )numEdges );
				return false;
			}
			p.numEdges = ( uint16_t )numEdges;
			int64_t prevEdgeNum = 0;
			for( uint32_t ek = 0; ek < numEdges; ++ek )
			{
				int64_t eDelta = 0;
				int64_t eVal = 0;
				if( !ReadVarI64( sr, eDelta ) || !safeAddDelta( prevEdgeNum, eDelta, eVal ) )
				{
					SetShareErrFmt( outError, "CMSH record[%u].poly[%u] invalid/truncated edge", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
				if( eVal <= -( int64_t )hdr.totalEdges || eVal >= ( int64_t )hdr.totalEdges || eVal == ( int64_t )INT32_MIN )
				{
					SetShareErrFmt( outError, "CMSH record[%u].poly[%u] edge[%u]=%lld OOB (%u)",
									( unsigned int )ri, ( unsigned int )i, ( unsigned int )ek,
									( long long )eVal, ( unsigned int )hdr.totalEdges );
					return false;
				}
				p.edges[ ek ] = ( int32_t )eVal;
				prevEdgeNum = eVal;
			}
			if( ( p.flags & CMSH_POLY_BOUNDS_FROM_EDGES ) == 0u )
			{
				if( !sr.Bytes( p.bounds, sizeof( p.bounds ) ) || !AllFiniteF32( p.bounds, 6 ) )
				{
					SetShareErrFmt( outError, "CMSH record[%u].poly[%u] invalid literal bounds", ( unsigned int )ri, ( unsigned int )i );
					return false;
				}
			}
			outPlan.polyEdgeCounts[ p.finalPolySlot ] = p.numEdges;
		}
	}

	// 4. Edge normal overrides
	outPlan.normalOverrides.resize( hdr.numEdgeNormalOverrides );
	for( uint32_t i = 0; i < hdr.numEdgeNormalOverrides; ++i )
	{
		cmShareNormalOverride_t& ov = outPlan.normalOverrides[ i ];
		if( !ReadVarU32( sr, ov.edgeIdx ) || ov.edgeIdx >= hdr.totalEdges ||
			!sr.Bytes( ov.normal, sizeof( ov.normal ) ) || !AllFiniteF32( ov.normal, 3 ) )
		{
			SetShareErrFmt( outError, "CMSH edgeNormalOverride[%u] invalid", ( unsigned int )i );
			return false;
		}
	}

	if( sr.Remaining() != 0u )
	{
		SetShareErrFmt( outError, "CMSH has %zu unexpected trailing bytes", sr.Remaining() );
		return false;
	}

	// 5. Verify 100% slot coverage (no unwritten holes)
	for( uint32_t i = 0; i < hdr.totalVertices; ++i )
	{
		if( vertSeen[ i ] == 0u ) { SetShareErrFmt( outError, "CMSH uncovered vertex slot %u", ( unsigned int )i ); return false; }
	}
	for( uint32_t i = 0; i < hdr.totalEdges; ++i )
	{
		if( edgeSeen[ i ] == 0u ) { SetShareErrFmt( outError, "CMSH uncovered edge slot %u", ( unsigned int )i ); return false; }
	}
	for( uint32_t i = 0; i < hdr.totalPolygons; ++i )
	{
		if( polySeen[ i ] == 0u ) { SetShareErrFmt( outError, "CMSH uncovered polygon slot %u", ( unsigned int )i ); return false; }
	}
	for( uint32_t i = 0; i < hdr.totalBrushes; ++i )
	{
		if( brushSeen[ i ] == 0u ) { SetShareErrFmt( outError, "CMSH uncovered brush slot %u", ( unsigned int )i ); return false; }
	}

	// 6. Compute exact slab polygon & brush bytes
	size_t polyBytes = 0u;
	for( uint32_t i = 0; i < hdr.totalPolygons; ++i )
	{
		const size_t sz = CM_AlignedPolygonSize( ( int )outPlan.polyEdgeCounts[ i ] );
		if( polyBytes > ( size_t )INT_MAX - sz )
		{
			SetShareErrFmt( outError, "CMSH polygonMemory exceeds INT_MAX" );
			return false;
		}
		polyBytes += sz;
	}
	size_t brushBytes = 0u;
	for( uint32_t i = 0; i < hdr.totalBrushes; ++i )
	{
		const size_t sz = CM_AlignedBrushSize( ( int )outPlan.brushPlaneCounts[ i ] );
		if( brushBytes > ( size_t )INT_MAX - sz )
		{
			SetShareErrFmt( outError, "CMSH brushMemory exceeds INT_MAX" );
			return false;
		}
		brushBytes += sz;
	}
	outPlan.totalPolyBytes  = polyBytes;
	outPlan.totalBrushBytes = brushBytes;
	return true;
}

/*
===============================================================================
	CM_ShareStampAndVerifyModel0 (Pass 2 — Single-Slab Stamp + Mandatory B-30 Digest)
===============================================================================
*/
bool CM_ShareStampAndVerifyModel0( const cmShareDecodedPlan_t& plan,
								   cm_model_t* model,
								   cm_brush_t** brushTable,
								   const idMaterial* const* matTable,
								   const cmUbcModelDesc_t& desc0,
								   const byte* vertSecPtr,
								   const byte* edgeSecPtr,
								   const byte* polySecPtr,
								   const byte* pedgSecPtr,
								   const byte* brshSecPtr,
								   const byte* bplnSecPtr,
								   uint64_t cmshSize,
								   idStr* outError )
{
	const cmshHeader_t& hdr = plan.header;

	// 1. Populate Base vertices into their final slots
	for( uint32_t i = 0; i < hdr.numBaseVertices; ++i )
	{
		const cmUbcVertex_t v = ReadPodAt<cmUbcVertex_t>( vertSecPtr, desc0.firstVertex + i );
		model->vertices[ plan.baseVertSlots[ i ] ].p.Set( v.p[ 0 ], v.p[ 1 ], v.p[ 2 ] );
	}

	// 2. Populate Base edges into their final slots (normals zeroed before CalculateEdgeNormals)
	for( uint32_t i = 0; i < hdr.numBaseEdges; ++i )
	{
		const cmUbcEdge_t e = ReadPodAt<cmUbcEdge_t>( edgeSecPtr, desc0.firstEdge + i );
		cm_edge_t& dstE = model->edges[ plan.baseEdgeSlots[ i ] ];
		dstE.internal       = e.internal;
		dstE.numUsers       = e.numUsers;
		dstE.vertexNum[ 0 ] = e.vertexNum[ 0 ];
		dstE.vertexNum[ 1 ] = e.vertexNum[ 1 ];
		dstE.normal.Zero();
	}

	// 3. Populate Base polygons into their pre-laid-out ascending slab slots
	{
		uint32_t pedgCursor = 0u;
		for( uint32_t i = 0; i < hdr.numBasePolygons; ++i )
		{
			const cmUbcPolygon_t dp = ReadPodAt<cmUbcPolygon_t>( polySecPtr, desc0.firstPolygon + i );
			const uint32_t slot = plan.basePolySlots[ i ];
			cm_polygon_t* p = model->polygonsById[ slot ];
			p->bounds[ 0 ].Set( dp.bounds[ 0 ], dp.bounds[ 1 ], dp.bounds[ 2 ] );
			p->bounds[ 1 ].Set( dp.bounds[ 3 ], dp.bounds[ 4 ], dp.bounds[ 5 ] );
			p->checkIndex = ( int )slot;
			p->material   = ( dp.materialIndex >= 0 ) ? matTable[ dp.materialIndex ] : NULL;
			p->contents   = ( p->material != NULL ) ? p->material->GetContentFlags() : dp.contents;
			p->plane[ 0 ] = dp.plane[ 0 ];
			p->plane[ 1 ] = dp.plane[ 1 ];
			p->plane[ 2 ] = dp.plane[ 2 ];
			p->plane[ 3 ] = dp.plane[ 3 ];
			p->numEdges   = ( int )dp.numEdges;
			if( dp.numEdges == 0u )
			{
				p->edges[ 0 ] = 0;
			}
			else
			{
				for( uint16_t k = 0; k < dp.numEdges; ++k )
				{
					p->edges[ k ] = ReadPodAt<int32_t>( pedgSecPtr, desc0.firstPolyEdge + pedgCursor + ( uint32_t )k );
				}
				pedgCursor += ( uint32_t )dp.numEdges;
			}
		}
	}

	// 4. Populate Base brushes into their pre-laid-out slab slots
	{
		uint32_t bplnCursor = 0u;
		for( uint32_t i = 0; i < hdr.numBaseBrushes; ++i )
		{
			const cmUbcBrush_t db = ReadPodAt<cmUbcBrush_t>( brshSecPtr, desc0.firstBrush + i );
			const uint32_t slot = plan.baseBrushSlots[ i ];
			cm_brush_t* b = brushTable[ slot ];
			b->checkIndex   = ( int )slot;
			b->bounds[ 0 ].Set( db.bounds[ 0 ], db.bounds[ 1 ], db.bounds[ 2 ] );
			b->bounds[ 1 ].Set( db.bounds[ 3 ], db.bounds[ 4 ], db.bounds[ 5 ] );
			b->contents     = db.contents;
			b->material     = ( db.materialIndex >= 0 ) ? matTable[ db.materialIndex ] : NULL;
			b->primitiveNum = db.primitiveNum;
			b->numPlanes    = ( int )db.numPlanes;
			if( db.numPlanes == 0u )
			{
				b->planes[ 0 ].Zero();
			}
			else
			{
				for( uint32_t k = 0; k < db.numPlanes; ++k )
				{
					float pl[ 4 ];
					std::memcpy( pl, bplnSecPtr + ( size_t )( desc0.firstBrushPlane + bplnCursor + k ) * ( 4u * sizeof( float ) ), sizeof( pl ) );
					b->planes[ k ] = idPlane( pl[ 0 ], pl[ 1 ], pl[ 2 ], pl[ 3 ] );
				}
				bplnCursor += db.numPlanes;
			}
		}
	}

	// 5. Replay records serially in record order (B-40)
	cmShareStats_t stats;
	stats.valid               = true;
	stats.wasEncode           = false;
	stats.numChunks           = hdr.numChunks;
	stats.numRecords          = hdr.numRecords;
	stats.totalVertices       = hdr.totalVertices;
	stats.baseVertices        = hdr.numBaseVertices;
	stats.totalEdges          = hdr.totalEdges;
	stats.baseEdges           = hdr.numBaseEdges;
	stats.totalPolygons       = hdr.totalPolygons;
	stats.basePolygons        = hdr.numBasePolygons;
	stats.totalBrushes        = hdr.totalBrushes;
	stats.baseBrushes         = hdr.numBaseBrushes;
	stats.edgeNormalOverrides = hdr.numEdgeNormalOverrides;
	stats.cmshSectionBytes    = cmshSize;
	stats.digest64            = hdr.fullModelDigest64;

	cmPredRecordResult_t pred;
	std::vector<uint32_t> predPointSlot;

	// Deferred polygons whose bounds need computing AFTER all vertices & edges are placed
	std::vector<uint32_t> polySlotsNeedingBounds;

	for( uint32_t ri = 0; ri < hdr.numRecords; ++ri )
	{
		const cmShareParsedRecord_t& rec = plan.records[ ri ];
		const cmShareChunkDef_t& chunk = plan.chunks[ rec.chunkIndex ];
		CM_SharePredictRecord( chunk, rec.origin, rec.rotation, hdr.flags, pred );

		// 5a. Stamp copy vertices
		predPointSlot.assign( pred.points.size(), UINT32_MAX );
		for( size_t i = 0; i < rec.verts.size(); ++i )
		{
			const cmShareParsedVertRec_t& vr = rec.verts[ i ];
			if( vr.predPointId >= pred.points.size() )
			{
				SetShareErrFmt( outError, "CMSH record[%u].vert[%llu] predPointId %u OOB (%llu)",
								( unsigned int )ri, ( unsigned long long )i,
								( unsigned int )vr.predPointId, ( unsigned long long )pred.points.size() );
				return false;
			}
			model->vertices[ vr.finalVertSlot ].p = pred.points[ vr.predPointId ];
			predPointSlot[ vr.predPointId ] = vr.finalVertSlot;
			stats.vertPredHits++;
		}
		// Fill in any duplicate predPoint coordinates that map to the same vertex placed by THIS record
		if( !rec.verts.empty() && !pred.points.empty() )
		{
			std::unordered_map<vertKey_t, uint32_t, vertKeyHash_t> recVertByPos;
			recVertByPos.reserve( rec.verts.size() );
			for( size_t i = 0; i < rec.verts.size(); ++i )
			{
				const idVec3& p = pred.points[ rec.verts[ i ].predPointId ];
				vertKey_t vk = { FloatBitsExact( p.x ), FloatBitsExact( p.y ), FloatBitsExact( p.z ) };
				recVertByPos.emplace( vk, rec.verts[ i ].finalVertSlot );
			}
			for( size_t ptIdx = 0; ptIdx < pred.points.size(); ++ptIdx )
			{
				if( predPointSlot[ ptIdx ] == UINT32_MAX )
				{
					const idVec3& p = pred.points[ ptIdx ];
					vertKey_t vk = { FloatBitsExact( p.x ), FloatBitsExact( p.y ), FloatBitsExact( p.z ) };
					auto it = recVertByPos.find( vk );
					if( it != recVertByPos.end() )
					{
						predPointSlot[ ptIdx ] = it->second;
					}
				}
			}
		}

		// 5b. Stamp copy brushes
		for( size_t i = 0; i < rec.brushes.size(); ++i )
		{
			const cmShareParsedBrushRec_t& br = rec.brushes[ i ];
			cm_brush_t* b = brushTable[ br.finalBrushSlot ];
			b->checkIndex   = ( int )br.finalBrushSlot;
			b->primitiveNum = br.primitiveNum;
			b->material     = ( br.materialIdx >= 0 ) ? matTable[ br.materialIdx ] : NULL;
			b->numPlanes    = ( int )br.numPlanes;

			if( ( br.flags & CMSH_BRUSH_PREDICTED ) != 0u )
			{
				if( br.chunkBrushIdx >= pred.brushes.size() ||
					pred.brushes[ br.chunkBrushIdx ].planes.size() != ( size_t )br.numPlanes )
				{
					SetShareErrFmt( outError, "CMSH record[%u].brush[%llu] predicted brush mismatch",
									( unsigned int )ri, ( unsigned long long )i );
					return false;
				}
				const cmPredBrush_t& pb = pred.brushes[ br.chunkBrushIdx ];
				b->contents = pb.contents;
				b->bounds   = pb.bounds;
				for( uint32_t k = 0; k < br.numPlanes; ++k )
				{
					b->planes[ k ] = pb.planes[ k ];
				}
				stats.brushPredHits++;
			}
			else
			{
				b->contents = br.contents;
				b->bounds[ 0 ].Set( br.bounds[ 0 ], br.bounds[ 1 ], br.bounds[ 2 ] );
				b->bounds[ 1 ].Set( br.bounds[ 3 ], br.bounds[ 4 ], br.bounds[ 5 ] );
				for( uint32_t k = 0; k < br.numPlanes; ++k )
				{
					b->planes[ k ] = idPlane( br.planes[ k * 4u + 0u ], br.planes[ k * 4u + 1u ],
											  br.planes[ k * 4u + 2u ], br.planes[ k * 4u + 3u ] );
				}
				stats.brushLiterals++;
			}
			if( br.numPlanes == 0u )
			{
				b->planes[ 0 ].Zero();
			}
		}

		// 5c. Stamp copy edges
		for( size_t i = 0; i < rec.edges.size(); ++i )
		{
			const cmShareParsedEdgeRec_t& er = rec.edges[ i ];
			cm_edge_t& dstE = model->edges[ er.finalEdgeSlot ];
			dstE.internal = er.internal;
			dstE.numUsers = er.numUsers;
			dstE.normal.Zero();
			if( ( er.flags & CMSH_EDGE_VERTS_PREDICTED ) != 0u )
			{
				if( er.predEdgeId >= pred.edges.size() )
				{
					SetShareErrFmt( outError, "CMSH record[%u].edge[%llu] predEdgeId %u OOB (%llu)",
									( unsigned int )ri, ( unsigned long long )i,
									( unsigned int )er.predEdgeId, ( unsigned long long )pred.edges.size() );
					return false;
				}
				const cmPredEdge_t& pe = pred.edges[ er.predEdgeId ];
				const uint32_t vA = predPointSlot[ pe.ptA ];
				const uint32_t vB = predPointSlot[ pe.ptB ];
				if( vA >= hdr.totalVertices || vB >= hdr.totalVertices )
				{
					SetShareErrFmt( outError, "CMSH record[%u].edge[%llu] predicted endpoint unresolved",
									( unsigned int )ri, ( unsigned long long )i );
					return false;
				}
				if( ( er.flags & CMSH_EDGE_PRED_REVERSED ) != 0u )
				{
					dstE.vertexNum[ 0 ] = ( int )vB;
					dstE.vertexNum[ 1 ] = ( int )vA;
				}
				else
				{
					dstE.vertexNum[ 0 ] = ( int )vA;
					dstE.vertexNum[ 1 ] = ( int )vB;
				}
				stats.edgePredHits++;
			}
			else
			{
				dstE.vertexNum[ 0 ] = er.v0;
				dstE.vertexNum[ 1 ] = er.v1;
				stats.edgeLiterals++;
			}
		}

		// 5d. Stamp copy polygons
		for( size_t i = 0; i < rec.polys.size(); ++i )
		{
			const cmShareParsedPolyRec_t& pr = rec.polys[ i ];
			if( pr.predSideId >= pred.sides.size() )
			{
				SetShareErrFmt( outError, "CMSH record[%u].poly[%llu] predSideId %u OOB (%llu)",
								( unsigned int )ri, ( unsigned long long )i,
								( unsigned int )pr.predSideId, ( unsigned long long )pred.sides.size() );
				return false;
			}
			const cmPredSide_t& ps = pred.sides[ pr.predSideId ];
			cm_polygon_t* p = model->polygonsById[ pr.finalPolySlot ];
			p->checkIndex = ( int )pr.finalPolySlot;
			p->plane      = ps.plane;
			p->material   = ( ps.materialIdx >= 0 ) ? matTable[ ps.materialIdx ] : NULL;
			p->contents   = ( ( pr.flags & CMSH_POLY_CONTENTS_OVERRIDE ) != 0u )
				? pr.contents
				: ( ( p->material != NULL ) ? p->material->GetContentFlags() : 0 );
			p->numEdges   = ( int )pr.numEdges;
			if( pr.numEdges == 0u )
			{
				p->edges[ 0 ] = 0;
			}
			else
			{
				for( uint16_t ek = 0; ek < pr.numEdges; ++ek )
				{
					p->edges[ ek ] = pr.edges[ ek ];
				}
			}

			if( ( pr.flags & CMSH_POLY_BOUNDS_FROM_EDGES ) != 0u )
			{
				polySlotsNeedingBounds.push_back( pr.finalPolySlot );
				stats.polyBoundsHits++;
			}
			else
			{
				p->bounds[ 0 ].Set( pr.bounds[ 0 ], pr.bounds[ 1 ], pr.bounds[ 2 ] );
				p->bounds[ 1 ].Set( pr.bounds[ 3 ], pr.bounds[ 4 ], pr.bounds[ 5 ] );
			}
			stats.polyPredHits++;
		}
	}

	// 6. Validate all edge vertex references before computing polygon bounds & edge normals
	for( uint32_t ei = 0; ei < hdr.totalEdges; ++ei )
	{
		const cm_edge_t& e = model->edges[ ei ];
		if( hdr.totalVertices > 0u )
		{
			if( e.vertexNum[ 0 ] < 0 || ( uint32_t )e.vertexNum[ 0 ] >= hdr.totalVertices ||
				e.vertexNum[ 1 ] < 0 || ( uint32_t )e.vertexNum[ 1 ] >= hdr.totalVertices )
			{
				SetShareErrFmt( outError, "CMSH decoded edge[%u] vertexNum (%d,%d) OOB (%u)",
								( unsigned int )ei, e.vertexNum[ 0 ], e.vertexNum[ 1 ], ( unsigned int )hdr.totalVertices );
				return false;
			}
		}
		else if( !( hdr.totalEdges == 1u && ei == 0u && e.vertexNum[ 0 ] == 0 && e.vertexNum[ 1 ] == 0 ) )
		{
			SetShareErrFmt( outError, "CMSH decoded edge[%u] with totalVertices == 0", ( unsigned int )ei );
			return false;
		}
	}

	// 7. Compute tight AABB bounds for all POLY_BOUNDS_FROM_EDGES polygons (now that all vertices & edges exist!)
	for( size_t i = 0; i < polySlotsNeedingBounds.size(); ++i )
	{
		cm_polygon_t* p = model->polygonsById[ polySlotsNeedingBounds[ i ] ];
		ComputePolyTightBounds( model, p->edges, p->numEdges, p->bounds );
	}

	// 8. Recompute edge normals cleanly (C-7: zero numSharpEdges first!), then apply literal overrides
	model->numSharpEdges = 0;
	for( uint32_t ei = 0; ei < hdr.totalEdges; ++ei )
	{
		model->edges[ ei ].normal.Zero();
	}
	collisionModelManagerLocal.CalculateEdgeNormalsPublic( model, model->node );

	for( size_t i = 0; i < plan.normalOverrides.size(); ++i )
	{
		const cmShareNormalOverride_t& ov = plan.normalOverrides[ i ];
		model->edges[ ov.edgeIdx ].normal.Set( ov.normal[ 0 ], ov.normal[ 1 ], ov.normal[ 2 ] );
	}

	uint32_t actualInternalEdges = 0u;
	for( uint32_t ei = 0; ei < hdr.totalEdges; ++ei )
	{
		actualInternalEdges += ( uint32_t )model->edges[ ei ].internal;
	}
	model->numInternalEdges = ( int )actualInternalEdges;

	if( actualInternalEdges != hdr.expectedNumInternalEdges ||
		model->numSharpEdges != ( int )hdr.expectedNumSharpEdges )
	{
		SetShareErrFmt( outError, "CMSH edge stats mismatch (internal %u/%u sharp %d/%u) — collision file is corrupt or incompatible; recompile map with rbdmap",
						( unsigned int )actualInternalEdges, ( unsigned int )hdr.expectedNumInternalEdges,
						model->numSharpEdges, ( unsigned int )hdr.expectedNumSharpEdges );
		return false;
	}

	// 9. MANDATORY B-30 / Gate SL4-F load-time canonical 64-bit digest verification
	const uint64_t computedDigest = CM_ComputeModelDigest64( model );
	if( computedDigest != hdr.fullModelDigest64 )
	{
		SetShareErrFmt( outError, "CMSH digest mismatch (stored=0x%016llx computed=0x%016llx) — collision file is corrupt or incompatible; recompile map with rbdmap",
						( unsigned long long )hdr.fullModelDigest64, ( unsigned long long )computedDigest );
		return false;
	}

	CM_ShareRecordStats( stats );
	return true;
}

/*
===============================================================================
	Stats & Console Command (`cm_shareStats`)
===============================================================================
*/
void CM_ShareRecordStats( const cmShareStats_t& stats )
{
	s_lastShareStats = stats;
}

const cmShareStats_t& CM_ShareGetLastStats()
{
	return s_lastShareStats;
}

CONSOLE_COMMAND( cm_shareStats, "WP-SL4: print last encoded/decoded 'CMSH' collision sharelock statistics", NULL )
{
	( void )args;
	const cmShareStats_t& st = CM_ShareGetLastStats();
	if( !st.valid )
	{
		common->Printf( "cm_shareStats: no 'CMSH' section encoded or decoded yet\n" );
		return;
	}
	common->Printf( "=== cm_shareStats (last %s) ===\n", st.wasEncode ? "ENCODE" : "DECODE" );
	common->Printf( "  chunks=%u records=%u cmshBytes=%llu (%.2f KB) digest64=0x%016llx\n",
					( unsigned int )st.numChunks, ( unsigned int )st.numRecords,
					( unsigned long long )st.cmshSectionBytes, ( double )st.cmshSectionBytes / 1024.0,
					( unsigned long long )st.digest64 );
	common->Printf( "  vertices : base=%u / total=%u (stamped=%u, predHits=%u)\n",
					( unsigned int )st.baseVertices, ( unsigned int )st.totalVertices,
					( unsigned int )( st.totalVertices - st.baseVertices ), ( unsigned int )st.vertPredHits );
	common->Printf( "  edges    : base=%u / total=%u (stamped=%u, predHits=%u, deltaLit=%u, normOverrides=%u)\n",
					( unsigned int )st.baseEdges, ( unsigned int )st.totalEdges,
					( unsigned int )( st.totalEdges - st.baseEdges ),
					( unsigned int )st.edgePredHits, ( unsigned int )st.edgeLiterals,
					( unsigned int )st.edgeNormalOverrides );
	common->Printf( "  polygons : base=%u / total=%u (stamped=%u, predHits=%u, boundsHits=%u)\n",
					( unsigned int )st.basePolygons, ( unsigned int )st.totalPolygons,
					( unsigned int )( st.totalPolygons - st.basePolygons ),
					( unsigned int )st.polyPredHits, ( unsigned int )st.polyBoundsHits );
	common->Printf( "  brushes  : base=%u / total=%u (stamped=%u, predHits=%u, literals=%u)\n",
					( unsigned int )st.baseBrushes, ( unsigned int )st.totalBrushes,
					( unsigned int )( st.totalBrushes - st.baseBrushes ),
					( unsigned int )st.brushPredHits, ( unsigned int )st.brushLiterals );
}
