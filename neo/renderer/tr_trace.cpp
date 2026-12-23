/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2014 Robert Beckebans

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

#include "RenderCommon.h"
#include "Model_local.h"
#include "TraceSkinCache.h"

#include "../idlib/geometry/DrawVert_intrinsics.h"

extern idCVar com_simdMode;
extern idCVar com_forceGenericSIMD;

idCVar r_traceSurfaceCull( "r_traceSurfaceCull", "1", CVAR_RENDERER | CVAR_BOOL, "WP-CQ3: cull render-model surfaces by local AABB before line tracing" );
idCVar r_traceSkinCache( "r_traceSkinCache", "1", CVAR_RENDERER | CVAR_BOOL, "WP-CQ3: cache position-only skinned vertices for render-model line tracing" );
idCVar r_traceSkinCacheMaxMB( "r_traceSkinCacheMaxMB", "8", CVAR_RENDERER | CVAR_INTEGER, "WP-CQ3: maximum memory in MB for the render-model trace position skinning cache", 1, 128 );
idCVar r_traceSkinZeroWeight( "r_traceSkinZeroWeight", "1", CVAR_RENDERER | CVAR_BOOL, "WP-CQ3: validate active joint indices and skip zero-weight lanes during trace position skinning" );
idCVar r_traceVerify( "r_traceVerify", "0", CVAR_RENDERER | CVAR_BOOL, "WP-CQ3: A/B verify ModelTrace against unculled baseline (0 mismatches allowed)" );

/*
====================
R_TracePointCullStatic
====================
*/
static void R_TracePointCullStatic( byte* cullBits, byte& totalOr, const float radius, const idPlane* planes, const idDrawVert* verts, const int numVerts )
{
	assert_16_byte_aligned( cullBits );
	assert_16_byte_aligned( verts );

#if defined(USE_INTRINSICS_SSE)
	idODSStreamedArray< idDrawVert, 16, SBT_DOUBLE, 4 > vertsODS( verts, numVerts );

	const __m128 vector_float_radius	= _mm_splat_ps( _mm_load_ss( &radius ), 0 );
	const __m128 vector_float_zero		= { 0.0f, 0.0f, 0.0f, 0.0f };
	const __m128i vector_int_mask0		= _mm_set1_epi32( 1 << 0 );
	const __m128i vector_int_mask1		= _mm_set1_epi32( 1 << 1 );
	const __m128i vector_int_mask2		= _mm_set1_epi32( 1 << 2 );
	const __m128i vector_int_mask3		= _mm_set1_epi32( 1 << 3 );
	const __m128i vector_int_mask4		= _mm_set1_epi32( 1 << 4 );
	const __m128i vector_int_mask5		= _mm_set1_epi32( 1 << 5 );
	const __m128i vector_int_mask6		= _mm_set1_epi32( 1 << 6 );
	const __m128i vector_int_mask7		= _mm_set1_epi32( 1 << 7 );

	const __m128 p0 = _mm_loadu_ps( planes[0].ToFloatPtr() );
	const __m128 p1 = _mm_loadu_ps( planes[1].ToFloatPtr() );
	const __m128 p2 = _mm_loadu_ps( planes[2].ToFloatPtr() );
	const __m128 p3 = _mm_loadu_ps( planes[3].ToFloatPtr() );

	const __m128 p0X = _mm_splat_ps( p0, 0 );
	const __m128 p0Y = _mm_splat_ps( p0, 1 );
	const __m128 p0Z = _mm_splat_ps( p0, 2 );
	const __m128 p0W = _mm_splat_ps( p0, 3 );

	const __m128 p1X = _mm_splat_ps( p1, 0 );
	const __m128 p1Y = _mm_splat_ps( p1, 1 );
	const __m128 p1Z = _mm_splat_ps( p1, 2 );
	const __m128 p1W = _mm_splat_ps( p1, 3 );

	const __m128 p2X = _mm_splat_ps( p2, 0 );
	const __m128 p2Y = _mm_splat_ps( p2, 1 );
	const __m128 p2Z = _mm_splat_ps( p2, 2 );
	const __m128 p2W = _mm_splat_ps( p2, 3 );

	const __m128 p3X = _mm_splat_ps( p3, 0 );
	const __m128 p3Y = _mm_splat_ps( p3, 1 );
	const __m128 p3Z = _mm_splat_ps( p3, 2 );
	const __m128 p3W = _mm_splat_ps( p3, 3 );

	__m128i vecTotalOrInt = _mm_set_epi32( 0, 0, 0, 0 );

	for( int i = 0; i < numVerts; )
	{

		const int nextNumVerts = vertsODS.FetchNextBatch() - 4;

		for( ; i <= nextNumVerts; i += 4 )
		{
			const __m128 v0 = _mm_load_ps( vertsODS[i + 0].xyz.ToFloatPtr() );
			const __m128 v1 = _mm_load_ps( vertsODS[i + 1].xyz.ToFloatPtr() );
			const __m128 v2 = _mm_load_ps( vertsODS[i + 2].xyz.ToFloatPtr() );
			const __m128 v3 = _mm_load_ps( vertsODS[i + 3].xyz.ToFloatPtr() );

			const __m128 r0 = _mm_unpacklo_ps( v0, v2 );	// v0.x, v2.x, v0.z, v2.z
			const __m128 r1 = _mm_unpackhi_ps( v0, v2 );	// v0.y, v2.y, v0.w, v2.w
			const __m128 r2 = _mm_unpacklo_ps( v1, v3 );	// v1.x, v3.x, v1.z, v3.z
			const __m128 r3 = _mm_unpackhi_ps( v1, v3 );	// v1.y, v3.y, v1.w, v3.w

			const __m128 vX = _mm_unpacklo_ps( r0, r2 );	// v0.x, v1.x, v2.x, v3.x
			const __m128 vY = _mm_unpackhi_ps( r0, r2 );	// v0.y, v1.y, v2.y, v3.y
			const __m128 vZ = _mm_unpacklo_ps( r1, r3 );	// v0.z, v1.z, v2.z, v3.z

			const __m128 d0 = _mm_madd_ps( vX, p0X, _mm_madd_ps( vY, p0Y, _mm_madd_ps( vZ, p0Z, p0W ) ) );
			const __m128 d1 = _mm_madd_ps( vX, p1X, _mm_madd_ps( vY, p1Y, _mm_madd_ps( vZ, p1Z, p1W ) ) );
			const __m128 d2 = _mm_madd_ps( vX, p2X, _mm_madd_ps( vY, p2Y, _mm_madd_ps( vZ, p2Z, p2W ) ) );
			const __m128 d3 = _mm_madd_ps( vX, p3X, _mm_madd_ps( vY, p3Y, _mm_madd_ps( vZ, p3Z, p3W ) ) );

			const __m128 t0 = _mm_add_ps( d0, vector_float_radius );
			const __m128 t1 = _mm_add_ps( d1, vector_float_radius );
			const __m128 t2 = _mm_add_ps( d2, vector_float_radius );
			const __m128 t3 = _mm_add_ps( d3, vector_float_radius );

			const __m128 t4 = _mm_sub_ps( d0, vector_float_radius );
			const __m128 t5 = _mm_sub_ps( d1, vector_float_radius );
			const __m128 t6 = _mm_sub_ps( d2, vector_float_radius );
			const __m128 t7 = _mm_sub_ps( d3, vector_float_radius );

			__m128i c0 = __m128c( _mm_cmpgt_ps( t0, vector_float_zero ) );
			__m128i c1 = __m128c( _mm_cmpgt_ps( t1, vector_float_zero ) );
			__m128i c2 = __m128c( _mm_cmpgt_ps( t2, vector_float_zero ) );
			__m128i c3 = __m128c( _mm_cmpgt_ps( t3, vector_float_zero ) );

			__m128i c4 = __m128c( _mm_cmplt_ps( t4, vector_float_zero ) );
			__m128i c5 = __m128c( _mm_cmplt_ps( t5, vector_float_zero ) );
			__m128i c6 = __m128c( _mm_cmplt_ps( t6, vector_float_zero ) );
			__m128i c7 = __m128c( _mm_cmplt_ps( t7, vector_float_zero ) );

			c0 = _mm_and_si128( c0, vector_int_mask0 );
			c1 = _mm_and_si128( c1, vector_int_mask1 );
			c2 = _mm_and_si128( c2, vector_int_mask2 );
			c3 = _mm_and_si128( c3, vector_int_mask3 );

			c4 = _mm_and_si128( c4, vector_int_mask4 );
			c5 = _mm_and_si128( c5, vector_int_mask5 );
			c6 = _mm_and_si128( c6, vector_int_mask6 );
			c7 = _mm_and_si128( c7, vector_int_mask7 );

			c0 = _mm_or_si128( c0, c1 );
			c2 = _mm_or_si128( c2, c3 );
			c4 = _mm_or_si128( c4, c5 );
			c6 = _mm_or_si128( c6, c7 );

			c0 = _mm_or_si128( c0, c2 );
			c4 = _mm_or_si128( c4, c6 );
			c0 = _mm_or_si128( c0, c4 );

			vecTotalOrInt = _mm_or_si128( vecTotalOrInt, c0 );

			__m128i s0 = _mm_packs_epi32( c0, c0 );
			__m128i b0 = _mm_packus_epi16( s0, s0 );

			const uint32 packed4 = ( uint32 )_mm_cvtsi128_si32( b0 );
			memcpy( &cullBits[i], &packed4, sizeof( packed4 ) );
		}
	}

	vecTotalOrInt = _mm_or_si128( vecTotalOrInt, _mm_shuffle_epi32( vecTotalOrInt, _MM_SHUFFLE( 1, 0, 3, 2 ) ) );
	vecTotalOrInt = _mm_or_si128( vecTotalOrInt, _mm_shuffle_epi32( vecTotalOrInt, _MM_SHUFFLE( 2, 3, 0, 1 ) ) );

	__m128i vecTotalOrShort = _mm_packs_epi32( vecTotalOrInt, vecTotalOrInt );
	__m128i vecTotalOrByte = _mm_packus_epi16( vecTotalOrShort, vecTotalOrShort );

	totalOr = ( byte ) _mm_cvtsi128_si32( vecTotalOrByte );

#else

	idODSStreamedArray< idDrawVert, 16, SBT_DOUBLE, 1 > vertsODS( verts, numVerts );

	byte tOr = 0;
	for( int i = 0; i < numVerts; )
	{

		const int nextNumVerts = vertsODS.FetchNextBatch() - 1;

		for( ; i <= nextNumVerts; i++ )
		{
			const idVec3& v = vertsODS[i].xyz;

			const float d0 = planes[0].Distance( v );
			const float d1 = planes[1].Distance( v );
			const float d2 = planes[2].Distance( v );
			const float d3 = planes[3].Distance( v );

			const float t0 = d0 + radius;
			const float t1 = d1 + radius;
			const float t2 = d2 + radius;
			const float t3 = d3 + radius;

			const float s0 = d0 - radius;
			const float s1 = d1 - radius;
			const float s2 = d2 - radius;
			const float s3 = d3 - radius;

			byte bits;
			bits  = IEEE_FLT_SIGNBITSET( t0 ) << 0;
			bits |= IEEE_FLT_SIGNBITSET( t1 ) << 1;
			bits |= IEEE_FLT_SIGNBITSET( t2 ) << 2;
			bits |= IEEE_FLT_SIGNBITSET( t3 ) << 3;

			bits |= IEEE_FLT_SIGNBITSET( s0 ) << 4;
			bits |= IEEE_FLT_SIGNBITSET( s1 ) << 5;
			bits |= IEEE_FLT_SIGNBITSET( s2 ) << 6;
			bits |= IEEE_FLT_SIGNBITSET( s3 ) << 7;

			bits ^= 0x0F;		// flip lower four bits

			tOr |= bits;
			cullBits[i] = bits;
		}
	}

	totalOr = tOr;

#endif
}

/*
====================
R_TracePointCullSkinned
====================
*/
static void R_TracePointCullSkinned( byte* cullBits, byte& totalOr, const float radius, const idPlane* planes, const idDrawVert* verts, const int numVerts, const idJointMat* joints )
{
	assert_16_byte_aligned( cullBits );
	assert_16_byte_aligned( verts );

#if defined(USE_INTRINSICS_SSE)
	idODSStreamedArray< idDrawVert, 16, SBT_DOUBLE, 4 > vertsODS( verts, numVerts );

	const __m128 vector_float_radius	= _mm_splat_ps( _mm_load_ss( &radius ), 0 );
	const __m128 vector_float_zero		= { 0.0f, 0.0f, 0.0f, 0.0f };
	const __m128i vector_int_mask0		= _mm_set1_epi32( 1 << 0 );
	const __m128i vector_int_mask1		= _mm_set1_epi32( 1 << 1 );
	const __m128i vector_int_mask2		= _mm_set1_epi32( 1 << 2 );
	const __m128i vector_int_mask3		= _mm_set1_epi32( 1 << 3 );
	const __m128i vector_int_mask4		= _mm_set1_epi32( 1 << 4 );
	const __m128i vector_int_mask5		= _mm_set1_epi32( 1 << 5 );
	const __m128i vector_int_mask6		= _mm_set1_epi32( 1 << 6 );
	const __m128i vector_int_mask7		= _mm_set1_epi32( 1 << 7 );

	const __m128 p0 = _mm_loadu_ps( planes[0].ToFloatPtr() );
	const __m128 p1 = _mm_loadu_ps( planes[1].ToFloatPtr() );
	const __m128 p2 = _mm_loadu_ps( planes[2].ToFloatPtr() );
	const __m128 p3 = _mm_loadu_ps( planes[3].ToFloatPtr() );

	const __m128 p0X = _mm_splat_ps( p0, 0 );
	const __m128 p0Y = _mm_splat_ps( p0, 1 );
	const __m128 p0Z = _mm_splat_ps( p0, 2 );
	const __m128 p0W = _mm_splat_ps( p0, 3 );

	const __m128 p1X = _mm_splat_ps( p1, 0 );
	const __m128 p1Y = _mm_splat_ps( p1, 1 );
	const __m128 p1Z = _mm_splat_ps( p1, 2 );
	const __m128 p1W = _mm_splat_ps( p1, 3 );

	const __m128 p2X = _mm_splat_ps( p2, 0 );
	const __m128 p2Y = _mm_splat_ps( p2, 1 );
	const __m128 p2Z = _mm_splat_ps( p2, 2 );
	const __m128 p2W = _mm_splat_ps( p2, 3 );

	const __m128 p3X = _mm_splat_ps( p3, 0 );
	const __m128 p3Y = _mm_splat_ps( p3, 1 );
	const __m128 p3Z = _mm_splat_ps( p3, 2 );
	const __m128 p3W = _mm_splat_ps( p3, 3 );

	__m128i vecTotalOrInt = _mm_set_epi32( 0, 0, 0, 0 );

	for( int i = 0; i < numVerts; )
	{

		const int nextNumVerts = vertsODS.FetchNextBatch() - 4;

		for( ; i <= nextNumVerts; i += 4 )
		{
			const __m128 v0 = LoadSkinnedDrawVertPosition( vertsODS[i + 0], joints );
			const __m128 v1 = LoadSkinnedDrawVertPosition( vertsODS[i + 1], joints );
			const __m128 v2 = LoadSkinnedDrawVertPosition( vertsODS[i + 2], joints );
			const __m128 v3 = LoadSkinnedDrawVertPosition( vertsODS[i + 3], joints );

			const __m128 r0 = _mm_unpacklo_ps( v0, v2 );	// v0.x, v2.x, v0.z, v2.z
			const __m128 r1 = _mm_unpackhi_ps( v0, v2 );	// v0.y, v2.y, v0.w, v2.w
			const __m128 r2 = _mm_unpacklo_ps( v1, v3 );	// v1.x, v3.x, v1.z, v3.z
			const __m128 r3 = _mm_unpackhi_ps( v1, v3 );	// v1.y, v3.y, v1.w, v3.w

			const __m128 vX = _mm_unpacklo_ps( r0, r2 );	// v0.x, v1.x, v2.x, v3.x
			const __m128 vY = _mm_unpackhi_ps( r0, r2 );	// v0.y, v1.y, v2.y, v3.y
			const __m128 vZ = _mm_unpacklo_ps( r1, r3 );	// v0.z, v1.z, v2.z, v3.z

			const __m128 d0 = _mm_madd_ps( vX, p0X, _mm_madd_ps( vY, p0Y, _mm_madd_ps( vZ, p0Z, p0W ) ) );
			const __m128 d1 = _mm_madd_ps( vX, p1X, _mm_madd_ps( vY, p1Y, _mm_madd_ps( vZ, p1Z, p1W ) ) );
			const __m128 d2 = _mm_madd_ps( vX, p2X, _mm_madd_ps( vY, p2Y, _mm_madd_ps( vZ, p2Z, p2W ) ) );
			const __m128 d3 = _mm_madd_ps( vX, p3X, _mm_madd_ps( vY, p3Y, _mm_madd_ps( vZ, p3Z, p3W ) ) );

			const __m128 t0 = _mm_add_ps( d0, vector_float_radius );
			const __m128 t1 = _mm_add_ps( d1, vector_float_radius );
			const __m128 t2 = _mm_add_ps( d2, vector_float_radius );
			const __m128 t3 = _mm_add_ps( d3, vector_float_radius );

			const __m128 t4 = _mm_sub_ps( d0, vector_float_radius );
			const __m128 t5 = _mm_sub_ps( d1, vector_float_radius );
			const __m128 t6 = _mm_sub_ps( d2, vector_float_radius );
			const __m128 t7 = _mm_sub_ps( d3, vector_float_radius );

			__m128i c0 = __m128c( _mm_cmpgt_ps( t0, vector_float_zero ) );
			__m128i c1 = __m128c( _mm_cmpgt_ps( t1, vector_float_zero ) );
			__m128i c2 = __m128c( _mm_cmpgt_ps( t2, vector_float_zero ) );
			__m128i c3 = __m128c( _mm_cmpgt_ps( t3, vector_float_zero ) );

			__m128i c4 = __m128c( _mm_cmplt_ps( t4, vector_float_zero ) );
			__m128i c5 = __m128c( _mm_cmplt_ps( t5, vector_float_zero ) );
			__m128i c6 = __m128c( _mm_cmplt_ps( t6, vector_float_zero ) );
			__m128i c7 = __m128c( _mm_cmplt_ps( t7, vector_float_zero ) );

			c0 = _mm_and_si128( c0, vector_int_mask0 );
			c1 = _mm_and_si128( c1, vector_int_mask1 );
			c2 = _mm_and_si128( c2, vector_int_mask2 );
			c3 = _mm_and_si128( c3, vector_int_mask3 );

			c4 = _mm_and_si128( c4, vector_int_mask4 );
			c5 = _mm_and_si128( c5, vector_int_mask5 );
			c6 = _mm_and_si128( c6, vector_int_mask6 );
			c7 = _mm_and_si128( c7, vector_int_mask7 );

			c0 = _mm_or_si128( c0, c1 );
			c2 = _mm_or_si128( c2, c3 );
			c4 = _mm_or_si128( c4, c5 );
			c6 = _mm_or_si128( c6, c7 );

			c0 = _mm_or_si128( c0, c2 );
			c4 = _mm_or_si128( c4, c6 );
			c0 = _mm_or_si128( c0, c4 );

			vecTotalOrInt = _mm_or_si128( vecTotalOrInt, c0 );

			__m128i s0 = _mm_packs_epi32( c0, c0 );
			__m128i b0 = _mm_packus_epi16( s0, s0 );

			const uint32 packed4 = ( uint32 )_mm_cvtsi128_si32( b0 );
			memcpy( &cullBits[i], &packed4, sizeof( packed4 ) );
		}
	}

	vecTotalOrInt = _mm_or_si128( vecTotalOrInt, _mm_shuffle_epi32( vecTotalOrInt, _MM_SHUFFLE( 1, 0, 3, 2 ) ) );
	vecTotalOrInt = _mm_or_si128( vecTotalOrInt, _mm_shuffle_epi32( vecTotalOrInt, _MM_SHUFFLE( 2, 3, 0, 1 ) ) );

	__m128i vecTotalOrShort = _mm_packs_epi32( vecTotalOrInt, vecTotalOrInt );
	__m128i vecTotalOrByte = _mm_packus_epi16( vecTotalOrShort, vecTotalOrShort );

	totalOr = ( byte ) _mm_cvtsi128_si32( vecTotalOrByte );

#else

	idODSStreamedArray< idDrawVert, 16, SBT_DOUBLE, 1 > vertsODS( verts, numVerts );

	byte tOr = 0;
	for( int i = 0; i < numVerts; )
	{

		const int nextNumVerts = vertsODS.FetchNextBatch() - 1;

		for( ; i <= nextNumVerts; i++ )
		{
			const idVec3 v = Scalar_LoadSkinnedDrawVertPosition( vertsODS[i], joints );

			const float d0 = planes[0].Distance( v );
			const float d1 = planes[1].Distance( v );
			const float d2 = planes[2].Distance( v );
			const float d3 = planes[3].Distance( v );

			const float t0 = d0 + radius;
			const float t1 = d1 + radius;
			const float t2 = d2 + radius;
			const float t3 = d3 + radius;

			const float s0 = d0 - radius;
			const float s1 = d1 - radius;
			const float s2 = d2 - radius;
			const float s3 = d3 - radius;

			byte bits;
			bits  = IEEE_FLT_SIGNBITSET( t0 ) << 0;
			bits |= IEEE_FLT_SIGNBITSET( t1 ) << 1;
			bits |= IEEE_FLT_SIGNBITSET( t2 ) << 2;
			bits |= IEEE_FLT_SIGNBITSET( t3 ) << 3;

			bits |= IEEE_FLT_SIGNBITSET( s0 ) << 4;
			bits |= IEEE_FLT_SIGNBITSET( s1 ) << 5;
			bits |= IEEE_FLT_SIGNBITSET( s2 ) << 6;
			bits |= IEEE_FLT_SIGNBITSET( s3 ) << 7;

			bits ^= 0x0F;		// flip lower four bits

			tOr |= bits;
			cullBits[i] = bits;
		}
	}

	totalOr = tOr;

#endif
}

/*
====================
R_LineIntersectsTriangleExpandedWithCircle

The triangle is expanded in the plane with a circle of the given radius.
====================
*/
static bool R_LineIntersectsTriangleExpandedWithCircle( localTrace_t& hit, const idVec3& start, const idVec3& end, const float circleRadius, const idVec3& triVert0, const idVec3& triVert1, const idVec3& triVert2 )
{
	const idPlane plane( triVert0, triVert1, triVert2 );

	const float planeDistStart = plane.Distance( start );
	const float planeDistEnd = plane.Distance( end );

	if( planeDistStart < 0.0f )
	{
		return false;		// starts past the triangle
	}

	if( planeDistEnd > 0.0f )
	{
		return false;		// finishes in front of the triangle
	}

	const float planeDelta = planeDistStart - planeDistEnd;

	if( planeDelta < idMath::FLT_SMALLEST_NON_DENORMAL )
	{
		return false;		// coming at the triangle from behind or parallel
	}

	const float fraction = planeDistStart / planeDelta;

	if( fraction < 0.0f )
	{
		return false;		// shouldn't happen
	}

	if( fraction >= hit.fraction )
	{
		return false;		// have already hit something closer
	}

	// find the exact point of impact with the plane
	const idVec3 point = start + fraction * ( end - start );

	// see if the point is within the three edges
	// if radius > 0 the triangle is expanded with a circle in the triangle plane

	const float radiusSqr = circleRadius * circleRadius;

	const idVec3 dir0 = triVert0 - point;
	const idVec3 dir1 = triVert1 - point;

	const idVec3 cross0 = dir0.Cross( dir1 );
	float d0 = plane.Normal() * cross0;
	if( d0 > 0.0f )
	{
		if( radiusSqr <= 0.0f )
		{
			return false;
		}
		idVec3 edge = triVert0 - triVert1;
		const float edgeLengthSqr = edge.LengthSqr();
		if( cross0.LengthSqr() > edgeLengthSqr * radiusSqr )
		{
			return false;
		}
		d0 = edge * dir0;
		if( d0 < 0.0f )
		{
			edge = triVert0 - triVert2;
			d0 = edge * dir0;
			if( d0 < 0.0f )
			{
				if( dir0.LengthSqr() > radiusSqr )
				{
					return false;
				}
			}
		}
		else if( d0 > edgeLengthSqr )
		{
			edge = triVert1 - triVert2;
			d0 = edge * dir1;
			if( d0 < 0.0f )
			{
				if( dir1.LengthSqr() > radiusSqr )
				{
					return false;
				}
			}
		}
	}

	const idVec3 dir2 = triVert2 - point;

	const idVec3 cross1 = dir1.Cross( dir2 );
	float d1 = plane.Normal() * cross1;
	if( d1 > 0.0f )
	{
		if( radiusSqr <= 0.0f )
		{
			return false;
		}
		idVec3 edge = triVert1 - triVert2;
		const float edgeLengthSqr = edge.LengthSqr();
		if( cross1.LengthSqr() > edgeLengthSqr * radiusSqr )
		{
			return false;
		}
		d1 = edge * dir1;
		if( d1 < 0.0f )
		{
			edge = triVert1 - triVert0;
			d1 = edge * dir1;
			if( d1 < 0.0f )
			{
				if( dir1.LengthSqr() > radiusSqr )
				{
					return false;
				}
			}
		}
		else if( d1 > edgeLengthSqr )
		{
			edge = triVert2 - triVert0;
			d1 = edge * dir2;
			if( d1 < 0.0f )
			{
				if( dir2.LengthSqr() > radiusSqr )
				{
					return false;
				}
			}
		}
	}

	const idVec3 cross2 = dir2.Cross( dir0 );
	float d2 = plane.Normal() * cross2;
	if( d2 > 0.0f )
	{
		if( radiusSqr <= 0.0f )
		{
			return false;
		}
		idVec3 edge = triVert2 - triVert0;
		const float edgeLengthSqr = edge.LengthSqr();
		if( cross2.LengthSqr() > edgeLengthSqr * radiusSqr )
		{
			return false;
		}
		d2 = edge * dir2;
		if( d2 < 0.0f )
		{
			edge = triVert2 - triVert1;
			d2 = edge * dir2;
			if( d2 < 0.0f )
			{
				if( dir2.LengthSqr() > radiusSqr )
				{
					return false;
				}
			}
		}
		else if( d2 > edgeLengthSqr )
		{
			edge = triVert0 - triVert1;
			d2 = edge * dir0;
			if( d2 < 0.0f )
			{
				if( dir0.LengthSqr() > radiusSqr )
				{
					return false;
				}
			}
		}
	}

	// we hit this triangle
	hit.fraction = fraction;
	hit.normal = plane.Normal();
	hit.point = point;

	return true;
}

//puncho start - WP-U0: what R_LocalTrace does inside one ModelTrace, for clipCensus. idClip::TraceRenderModel (d3xp/physics/
// Clip.cpp, which declares the two functions) clears the counts before the trace and reads them after it, on one thread, so
// they are per thread. R_LocalTrace adds to them while g_clipProfile is on: nothing is opened that an error could leave open
extern idCVar g_clipProfile;

struct localTraceCounts_t
{
	int			surfaces;			// R_LocalTrace calls
	int			surfacesCulled;		// every point on one side of a trace plane, so no triangle was looked at
	int			surfacesHit;
	uint64		verts;				// points put against the trace planes, skinned here for a GPU skinned model
	uint64		ticks;				// in R_LocalTrace; the rest of ModelTrace is mostly the dynamic model
};
static thread_local localTraceCounts_t localTraceCounts;

void R_ClearLocalTraceCounts()
{
	memset( &localTraceCounts, 0, sizeof( localTraceCounts ) );
}

void R_GetLocalTraceCounts( int& surfaces, int& surfacesCulled, int& surfacesHit, uint64& verts, uint64& ticks )
{
	surfaces = localTraceCounts.surfaces;
	surfacesCulled = localTraceCounts.surfacesCulled;
	surfacesHit = localTraceCounts.surfacesHit;
	verts = localTraceCounts.verts;
	ticks = localTraceCounts.ticks;
}

static void R_CountLocalTraceVerts( const uint64 startTicks, const int numVerts, const bool culled, const bool hit )
{
	localTraceCounts.ticks += ( uint64 )Sys_GetClockTicks() - startTicks;
	localTraceCounts.surfaces++;
	localTraceCounts.surfacesCulled += culled ? 1 : 0;
	localTraceCounts.surfacesHit += hit ? 1 : 0;
	localTraceCounts.verts += ( uint64 )numVerts;
}

static void R_CountLocalTrace( const uint64 startTicks, const srfTriangles_t* tri, const bool culled, const bool hit )
{
	R_CountLocalTraceVerts( startTicks, tri->numVerts, culled, hit );
}
//puncho end

/*
===============================================================================

	WP-CQ3: Bounded Thread-Safe Position-Only Skinning Cache

===============================================================================
*/

struct traceSkinCacheEntry_t
{
	const idRenderEntityLocal*	owner;
	const idRenderModel*		model;
	uint64						poseVersion;
	int							surfaceNum;
	int							numVerts;
	size_t						bytes;
	idVec3*						positions;
	idBounds					exactBounds;
	int							pinCount;
	bool						inCache;
	traceSkinCacheEntry_t*		hashNext;
	traceSkinCacheEntry_t*		ownerPrev;
	traceSkinCacheEntry_t*		ownerNext;
	traceSkinCacheEntry_t*		lruPrev;
	traceSkinCacheEntry_t*		lruNext;
	traceSkinCacheEntry_t*		freeNext;
};

static ID_INLINE uint32 TraceSkinCacheHash( const idRenderEntityLocal* owner, const idRenderModel* model, int surfaceNum )
{
	uint64 h = ( uint64 )( uintptr_t )owner;
	h ^= ( ( uint64 )( uintptr_t )model ) * 0x9E3779B97F4A7C15ULL;
	h ^= ( uint64 )( uint32 )surfaceNum * 0x94D049BB133111EBULL;
	h ^= h >> 30;
	h *= 0xBF58476D1CE4E5B9ULL;
	h ^= h >> 27;
	h *= 0x94D049BB133111EBULL;
	h ^= h >> 31;
	return ( uint32 )h;
}

static ID_INLINE uint32 TraceSkinOwnerBucket( const idRenderEntityLocal* owner )
{
	uint64 h = ( ( uint64 )( uintptr_t )owner ) >> 6;
	h ^= h >> 16;
	h *= 0x9E3779B97F4A7C15ULL;
	return ( uint32 )( h >> 32 );
}

static ID_INLINE idBounds ComputePositionsBounds( const idVec3* positions, int numVerts )
{
	idBounds b;
	b.Clear();
	if( positions == NULL || numVerts <= 0 )
	{
		return b;
	}
	float minX = positions[0].x, minY = positions[0].y, minZ = positions[0].z;
	float maxX = minX, maxY = minY, maxZ = minZ;
	for( int i = 1; i < numVerts; i++ )
	{
		const idVec3& v = positions[i];
		if( v.x < minX ) { minX = v.x; } else if( v.x > maxX ) { maxX = v.x; }
		if( v.y < minY ) { minY = v.y; } else if( v.y > maxY ) { maxY = v.y; }
		if( v.z < minZ ) { minZ = v.z; } else if( v.z > maxZ ) { maxZ = v.z; }
	}
	b[0].Set( minX, minY, minZ );
	b[1].Set( maxX, maxY, maxZ );
	return b;
}

class traceSkinCache_t
{
public:
	static const int HASH_BUCKETS = 1024;
	static const int HASH_MASK = HASH_BUCKETS - 1;
	static const int OWNER_BUCKETS = 256;
	static const int OWNER_MASK = OWNER_BUCKETS - 1;

	traceSkinCache_t()
		: lruHead( NULL )
		, lruTail( NULL )
		, totalCachedBytes( 0 )
		, activeEntries( 0 )
		, statHits( 0 )
		, statMisses( 0 )
		, statEvictions( 0 )
		, statFallbacks( 0 )
	{
		memset( buckets, 0, sizeof( buckets ) );
		memset( ownerBuckets, 0, sizeof( ownerBuckets ) );
	}

	~traceSkinCache_t()
	{
		traceSkinCacheEntry_t* freeHead = NULL;
		{
			idScopedCriticalSection lock( mutex );
			traceSkinCacheEntry_t* e = lruHead;
			while( e != NULL )
			{
				traceSkinCacheEntry_t* next = e->lruNext;
				e->inCache = false;
				e->hashNext = NULL;
				e->ownerPrev = NULL;
				e->ownerNext = NULL;
				e->lruPrev = NULL;
				e->lruNext = NULL;
				if( e->pinCount == 0 )
				{
					e->freeNext = freeHead;
					freeHead = e;
				}
				e = next;
			}
			memset( buckets, 0, sizeof( buckets ) );
			memset( ownerBuckets, 0, sizeof( ownerBuckets ) );
			lruHead = NULL;
			lruTail = NULL;
			totalCachedBytes = 0;
			activeEntries = 0;
		}
		DestroyEntryList( freeHead );
	}

	bool TryPin( const idRenderEntityLocal* owner, const idRenderModel* model,
				 uint64 poseVersion, int surfaceNum, int numVerts, traceSkinPin_t& outPin )
	{
		// Always release any prior pin BEFORE acquiring mutex (non-recursive ERRORCHECK mutex on Linux).
		outPin.Release();
		if( owner == NULL || model == NULL || poseVersion == 0 || numVerts <= 0 )
		{
			return false;
		}

		const size_t capBytes = GetCapBytes();
		traceSkinCacheEntry_t* freeHead = NULL;
		traceSkinCacheEntry_t* found = NULL;
		const idVec3* foundPositions = NULL;
		int foundNumVerts = 0;
		idBounds foundBounds;
		foundBounds.Clear();

		{
			idScopedCriticalSection lock( mutex );
			const uint32 bucket = TraceSkinCacheHash( owner, model, surfaceNum ) & HASH_MASK;
			traceSkinCacheEntry_t* e = FindEntry_Locked( owner, model, surfaceNum, bucket );
			if( e != NULL && e->poseVersion == poseVersion && e->numVerts == numVerts )
			{
				e->pinCount++;
				PromoteToMRU_Locked( e );
				found = e;
				foundPositions = e->positions;
				foundNumVerts = e->numVerts;
				foundBounds = e->exactBounds;
			}
			if( totalCachedBytes > capBytes )
			{
				EvictToBudget_Locked( capBytes, freeHead );
			}
		}

		DestroyEntryList( freeHead );

		if( found != NULL )
		{
			statHits.fetch_add( 1, std::memory_order_relaxed );
			outPin.BindCacheEntry( found, foundPositions, foundNumVerts, foundBounds );
			return true;
		}
		return false;
	}

	bool InsertOrPin( const idRenderEntityLocal* owner, const idRenderModel* model,
					  uint64 poseVersion, int surfaceNum, int numVerts,
					  idVec3* computedPositions, size_t allocBytes, const idBounds& exactBounds, traceSkinPin_t& outPin )
	{
		if( computedPositions == NULL || numVerts <= 0 )
		{
			return false;
		}

		statMisses.fetch_add( 1, std::memory_order_relaxed );
		const size_t entryBytes = sizeof( traceSkinCacheEntry_t ) + allocBytes;
		const size_t capBytes = GetCapBytes();

		traceSkinCacheEntry_t* newEntry = NULL;
		if( entryBytes <= capBytes )
		{
			newEntry = ( traceSkinCacheEntry_t* )Mem_Alloc( sizeof( traceSkinCacheEntry_t ), TAG_RENDER );
		}

		traceSkinCacheEntry_t* freeHead = NULL;
		traceSkinCacheEntry_t* pinned = NULL;
		const idVec3* pinnedPositions = NULL;
		int pinnedNumVerts = 0;
		idBounds pinnedBounds;
		pinnedBounds.Clear();
		bool keepAsOwnedFallback = false;

		{
			idScopedCriticalSection lock( mutex );
			const uint32 bucket = TraceSkinCacheHash( owner, model, surfaceNum ) & HASH_MASK;
			traceSkinCacheEntry_t* existing = FindEntry_Locked( owner, model, surfaceNum, bucket );
			if( existing != NULL && existing->poseVersion == poseVersion && existing->numVerts == numVerts )
			{
				existing->pinCount++;
				PromoteToMRU_Locked( existing );
				pinned = existing;
				pinnedPositions = existing->positions;
				pinnedNumVerts = existing->numVerts;
				pinnedBounds = existing->exactBounds;
			}
			else if( existing != NULL && existing->pinCount == 0 && existing->numVerts == numVerts && entryBytes <= capBytes )
			{
				// In-place overwrite for same (owner, model, surfaceNum): zero entry alloc/relink churn
				// and zero stale-pose cache bloat.
				idVec3* oldPos = existing->positions;
				existing->positions = computedPositions;
				computedPositions = oldPos;
				existing->poseVersion = poseVersion;
				existing->exactBounds = exactBounds;
				existing->pinCount = 1;
				PromoteToMRU_Locked( existing );
				if( totalCachedBytes > capBytes )
				{
					EvictToBudget_Locked( capBytes, freeHead );
				}
				pinned = existing;
				pinnedPositions = existing->positions;
				pinnedNumVerts = existing->numVerts;
				pinnedBounds = existing->exactBounds;
			}
			else
			{
				if( existing != NULL )
				{
					UnlinkEntry_Locked( existing, bucket );
					if( existing->pinCount == 0 )
					{
						existing->freeNext = freeHead;
						freeHead = existing;
					}
				}

				if( entryBytes <= capBytes && newEntry != NULL )
				{
					const size_t targetBeforeInsert = capBytes - entryBytes;
					if( totalCachedBytes > targetBeforeInsert )
					{
						EvictToBudget_Locked( targetBeforeInsert, freeHead );
					}

					if( totalCachedBytes + entryBytes <= capBytes )
					{
						newEntry->owner = owner;
						newEntry->model = model;
						newEntry->poseVersion = poseVersion;
						newEntry->surfaceNum = surfaceNum;
						newEntry->numVerts = numVerts;
						newEntry->bytes = entryBytes;
						newEntry->positions = computedPositions;
						newEntry->exactBounds = exactBounds;
						newEntry->pinCount = 1;
						newEntry->inCache = false;
						newEntry->hashNext = NULL;
						newEntry->ownerPrev = NULL;
						newEntry->ownerNext = NULL;
						newEntry->lruPrev = NULL;
						newEntry->lruNext = NULL;
						newEntry->freeNext = NULL;

						LinkEntry_Locked( newEntry, bucket );
						pinned = newEntry;
						pinnedPositions = newEntry->positions;
						pinnedNumVerts = newEntry->numVerts;
						pinnedBounds = newEntry->exactBounds;
						newEntry = NULL;
						computedPositions = NULL;
					}
					else
					{
						keepAsOwnedFallback = true;
					}
				}
				else
				{
					if( totalCachedBytes > capBytes )
					{
						EvictToBudget_Locked( capBytes, freeHead );
					}
					keepAsOwnedFallback = true;
				}
			}
		}

		DestroyEntryList( freeHead );
		if( newEntry != NULL )
		{
			Mem_Free( newEntry );
		}

		if( pinned != NULL )
		{
			if( computedPositions != NULL )
			{
				Mem_Free16( computedPositions );
			}
			outPin.BindCacheEntry( pinned, pinnedPositions, pinnedNumVerts, pinnedBounds );
			return true;
		}

		if( keepAsOwnedFallback )
		{
			statFallbacks.fetch_add( 1, std::memory_order_relaxed );
			outPin.BindOwnedFallback( computedPositions, numVerts, exactBounds );
			return true;
		}

		if( computedPositions != NULL )
		{
			Mem_Free16( computedPositions );
		}
		return false;
	}

	void Unpin( traceSkinCacheEntry_t* entry )
	{
		if( entry == NULL )
		{
			return;
		}

		traceSkinCacheEntry_t* toDestroy = NULL;
		{
			idScopedCriticalSection lock( mutex );
			assert( entry->pinCount > 0 );
			entry->pinCount--;
			if( entry->pinCount == 0 && !entry->inCache )
			{
				entry->freeNext = NULL;
				toDestroy = entry;
			}
		}
		DestroyEntryList( toDestroy );
	}

	void InvalidateEntity( const idRenderEntityLocal* owner )
	{
		if( owner == NULL )
		{
			return;
		}

		traceSkinCacheEntry_t* freeHead = NULL;
		{
			idScopedCriticalSection lock( mutex );
			const uint32 ob = TraceSkinOwnerBucket( owner ) & OWNER_MASK;
			traceSkinCacheEntry_t* e = ownerBuckets[ob];
			while( e != NULL )
			{
				traceSkinCacheEntry_t* next = e->ownerNext;
				if( e->owner == owner )
				{
					const uint32 bucket = TraceSkinCacheHash( e->owner, e->model, e->surfaceNum ) & HASH_MASK;
					UnlinkEntry_Locked( e, bucket );
					if( e->pinCount == 0 )
					{
						e->freeNext = freeHead;
						freeHead = e;
					}
				}
				e = next;
			}
		}
		DestroyEntryList( freeHead );
	}

	void PurgeModel( const idRenderModel* model )
	{
		if( model == NULL )
		{
			return;
		}

		traceSkinCacheEntry_t* freeHead = NULL;
		{
			idScopedCriticalSection lock( mutex );
			traceSkinCacheEntry_t* e = lruHead;
			while( e != NULL )
			{
				traceSkinCacheEntry_t* next = e->lruNext;
				if( e->model == model )
				{
					const uint32 bucket = TraceSkinCacheHash( e->owner, e->model, e->surfaceNum ) & HASH_MASK;
					UnlinkEntry_Locked( e, bucket );
					if( e->pinCount == 0 )
					{
						e->freeNext = freeHead;
						freeHead = e;
					}
				}
				e = next;
			}
		}
		DestroyEntryList( freeHead );
	}

	void PurgeAll()
	{
		traceSkinCacheEntry_t* freeHead = NULL;
		{
			idScopedCriticalSection lock( mutex );
			traceSkinCacheEntry_t* e = lruHead;
			while( e != NULL )
			{
				traceSkinCacheEntry_t* next = e->lruNext;
				e->inCache = false;
				e->hashNext = NULL;
				e->ownerPrev = NULL;
				e->ownerNext = NULL;
				e->lruPrev = NULL;
				e->lruNext = NULL;
				if( e->pinCount == 0 )
				{
					e->freeNext = freeHead;
					freeHead = e;
				}
				e = next;
			}
			memset( buckets, 0, sizeof( buckets ) );
			memset( ownerBuckets, 0, sizeof( ownerBuckets ) );
			lruHead = NULL;
			lruTail = NULL;
			totalCachedBytes = 0;
			activeEntries = 0;
		}
		DestroyEntryList( freeHead );
	}

	void PrintStats( bool reset )
	{
		size_t bytesNow = 0;
		int entriesNow = 0;
		{
			idScopedCriticalSection lock( mutex );
			bytesNow = totalCachedBytes;
			entriesNow = activeEntries;
		}
		const uint64 hits = statHits.load( std::memory_order_relaxed );
		const uint64 misses = statMisses.load( std::memory_order_relaxed );
		const uint64 evictions = statEvictions.load( std::memory_order_relaxed );
		const uint64 fallbacks = statFallbacks.load( std::memory_order_relaxed );
		const uint64 total = hits + misses;
		const double hitPct = ( total > 0 ) ? ( 100.0 * ( double )hits / ( double )total ) : 0.0;
		common->Printf( "traceSkinCacheStats: hits=%llu misses=%llu (%.1f%%) evictions=%llu fallbacks=%llu entries=%d bytes=%zu / %zu\n",
						( unsigned long long )hits, ( unsigned long long )misses, hitPct,
						( unsigned long long )evictions, ( unsigned long long )fallbacks,
						entriesNow, bytesNow, GetCapBytes() );
		if( reset )
		{
			statHits.store( 0, std::memory_order_relaxed );
			statMisses.store( 0, std::memory_order_relaxed );
			statEvictions.store( 0, std::memory_order_relaxed );
			statFallbacks.store( 0, std::memory_order_relaxed );
		}
	}

private:
	static size_t GetCapBytes()
	{
		const int maxMB = idMath::ClampInt( 1, 128, r_traceSkinCacheMaxMB.GetInteger() );
		return ( size_t )maxMB * 1024u * 1024u;
	}

	static void DestroyEntryList( traceSkinCacheEntry_t* head )
	{
		while( head != NULL )
		{
			traceSkinCacheEntry_t* next = head->freeNext;
			if( head->positions != NULL )
			{
				Mem_Free16( head->positions );
				head->positions = NULL;
			}
			Mem_Free( head );
			head = next;
		}
	}

	traceSkinCacheEntry_t* FindEntry_Locked( const idRenderEntityLocal* owner, const idRenderModel* model,
											 int surfaceNum, uint32 bucket ) const
	{
		for( traceSkinCacheEntry_t* e = buckets[bucket]; e != NULL; e = e->hashNext )
		{
			if( e->owner == owner && e->model == model && e->surfaceNum == surfaceNum )
			{
				return e;
			}
		}
		return NULL;
	}

	void PromoteToMRU_Locked( traceSkinCacheEntry_t* e )
	{
		if( e == lruHead )
		{
			return;
		}
		if( e->lruPrev != NULL )
		{
			e->lruPrev->lruNext = e->lruNext;
		}
		if( e->lruNext != NULL )
		{
			e->lruNext->lruPrev = e->lruPrev;
		}
		else
		{
			lruTail = e->lruPrev;
		}
		e->lruPrev = NULL;
		e->lruNext = lruHead;
		if( lruHead != NULL )
		{
			lruHead->lruPrev = e;
		}
		else
		{
			lruTail = e;
		}
		lruHead = e;
	}

	void LinkEntry_Locked( traceSkinCacheEntry_t* e, uint32 bucket )
	{
		e->hashNext = buckets[bucket];
		buckets[bucket] = e;

		const uint32 ob = TraceSkinOwnerBucket( e->owner ) & OWNER_MASK;
		e->ownerPrev = NULL;
		e->ownerNext = ownerBuckets[ob];
		if( ownerBuckets[ob] != NULL )
		{
			ownerBuckets[ob]->ownerPrev = e;
		}
		ownerBuckets[ob] = e;

		e->lruPrev = NULL;
		e->lruNext = lruHead;
		if( lruHead != NULL )
		{
			lruHead->lruPrev = e;
		}
		else
		{
			lruTail = e;
		}
		lruHead = e;

		e->inCache = true;
		totalCachedBytes += e->bytes;
		activeEntries++;
	}

	void UnlinkEntry_Locked( traceSkinCacheEntry_t* e, uint32 bucket )
	{
		traceSkinCacheEntry_t** link = &buckets[bucket];
		while( *link != NULL )
		{
			if( *link == e )
			{
				*link = e->hashNext;
				break;
			}
			link = &( *link )->hashNext;
		}
		e->hashNext = NULL;

		const uint32 ob = TraceSkinOwnerBucket( e->owner ) & OWNER_MASK;
		if( e->ownerPrev != NULL )
		{
			e->ownerPrev->ownerNext = e->ownerNext;
		}
		else
		{
			ownerBuckets[ob] = e->ownerNext;
		}
		if( e->ownerNext != NULL )
		{
			e->ownerNext->ownerPrev = e->ownerPrev;
		}
		e->ownerPrev = NULL;
		e->ownerNext = NULL;

		if( e->lruPrev != NULL )
		{
			e->lruPrev->lruNext = e->lruNext;
		}
		else
		{
			lruHead = e->lruNext;
		}
		if( e->lruNext != NULL )
		{
			e->lruNext->lruPrev = e->lruPrev;
		}
		else
		{
			lruTail = e->lruPrev;
		}
		e->lruPrev = NULL;
		e->lruNext = NULL;

		e->inCache = false;
		assert( totalCachedBytes >= e->bytes );
		totalCachedBytes -= e->bytes;
		assert( activeEntries > 0 );
		activeEntries--;
	}

	void EvictToBudget_Locked( size_t targetBytes, traceSkinCacheEntry_t*& freeHead )
	{
		traceSkinCacheEntry_t* e = lruTail;
		while( e != NULL && totalCachedBytes > targetBytes )
		{
			traceSkinCacheEntry_t* prev = e->lruPrev;
			if( e->pinCount == 0 )
			{
				const uint32 bucket = TraceSkinCacheHash( e->owner, e->model, e->surfaceNum ) & HASH_MASK;
				UnlinkEntry_Locked( e, bucket );
				e->freeNext = freeHead;
				freeHead = e;
				statEvictions.fetch_add( 1, std::memory_order_relaxed );
			}
			e = prev;
		}
	}

	idSysMutex				mutex;
	traceSkinCacheEntry_t*	buckets[HASH_BUCKETS];
	traceSkinCacheEntry_t*	ownerBuckets[OWNER_BUCKETS];
	traceSkinCacheEntry_t*	lruHead;
	traceSkinCacheEntry_t*	lruTail;
	size_t					totalCachedBytes;
	int						activeEntries;
	std::atomic<uint64>		statHits;
	std::atomic<uint64>		statMisses;
	std::atomic<uint64>		statEvictions;
	std::atomic<uint64>		statFallbacks;
};

static traceSkinCache_t s_traceSkinCache;

void traceSkinPin_t::Release()
{
	if( entry != NULL )
	{
		traceSkinCacheEntry_t* e = entry;
		entry = NULL;
		positions = NULL;
		numVerts = 0;
		hasBounds = false;
		bounds.Clear();
		s_traceSkinCache.Unpin( e );
	}
	else if( ownedPositions != NULL )
	{
		idVec3* p = ownedPositions;
		ownedPositions = NULL;
		positions = NULL;
		numVerts = 0;
		hasBounds = false;
		bounds.Clear();
		Mem_Free16( p );
	}
	else
	{
		positions = NULL;
		numVerts = 0;
		hasBounds = false;
		bounds.Clear();
	}
}

void traceSkinPin_t::BindCacheEntry( traceSkinCacheEntry_t* inEntry, const idVec3* inPositions, int inNumVerts, const idBounds& inBounds )
{
	Release();
	entry = inEntry;
	ownedPositions = NULL;
	positions = inPositions;
	numVerts = inNumVerts;
	bounds = inBounds;
	hasBounds = !inBounds.IsCleared();
}

void traceSkinPin_t::BindOwnedFallback( idVec3* inOwnedPositions, int inNumVerts, const idBounds& inBounds )
{
	Release();
	entry = NULL;
	ownedPositions = inOwnedPositions;
	positions = inOwnedPositions;
	numVerts = inNumVerts;
	bounds = inBounds;
	hasBounds = !inBounds.IsCleared();
}

/*
====================
R_TraceSkinComputeJoints

Computes outSkinMats[j] = posedJoints[j] * invDefaultPose[j] matching MD5/glTF
TransformJoints, respecting com_simdMode and safely handling odd numJoints.
====================
*/
void R_TraceSkinComputeJoints( idJointMat* outSkinMats, int numJoints,
							   const idJointMat* posedJoints, const idJointMat* invDefaultPose )
{
	if( outSkinMats == NULL || posedJoints == NULL || invDefaultPose == NULL || numJoints <= 0 )
	{
		return;
	}

	int i = 0;
#if defined(USE_INTRINSICS_SSE)
	if( !com_forceGenericSIMD.GetBool() && com_simdMode.GetInteger() > 0 )
	{
		const __m128 mask_keep_last = __m128c( _mm_set_epi32( ( int )0xFFFFFFFF, 0, 0, 0 ) );
		float* outFloats = outSkinMats->ToFloatPtr();
		const float* inFloats1 = posedJoints->ToFloatPtr();
		const float* inFloats2 = invDefaultPose->ToFloatPtr();

		for( ; i + 1 < numJoints; i += 2, inFloats1 += 2 * 12, inFloats2 += 2 * 12, outFloats += 2 * 12 )
		{
			__m128 m1a0 = _mm_loadu_ps( inFloats1 + 0 * 12 + 0 );
			__m128 m1b0 = _mm_loadu_ps( inFloats1 + 0 * 12 + 4 );
			__m128 m1c0 = _mm_loadu_ps( inFloats1 + 0 * 12 + 8 );
			__m128 m1a1 = _mm_loadu_ps( inFloats1 + 1 * 12 + 0 );
			__m128 m1b1 = _mm_loadu_ps( inFloats1 + 1 * 12 + 4 );
			__m128 m1c1 = _mm_loadu_ps( inFloats1 + 1 * 12 + 8 );

			__m128 m2a0 = _mm_loadu_ps( inFloats2 + 0 * 12 + 0 );
			__m128 m2b0 = _mm_loadu_ps( inFloats2 + 0 * 12 + 4 );
			__m128 m2c0 = _mm_loadu_ps( inFloats2 + 0 * 12 + 8 );
			__m128 m2a1 = _mm_loadu_ps( inFloats2 + 1 * 12 + 0 );
			__m128 m2b1 = _mm_loadu_ps( inFloats2 + 1 * 12 + 4 );
			__m128 m2c1 = _mm_loadu_ps( inFloats2 + 1 * 12 + 8 );

			__m128 tj0 = _mm_and_ps( m1a0, mask_keep_last );
			__m128 tk0 = _mm_and_ps( m1b0, mask_keep_last );
			__m128 tl0 = _mm_and_ps( m1c0, mask_keep_last );
			__m128 tj1 = _mm_and_ps( m1a1, mask_keep_last );
			__m128 tk1 = _mm_and_ps( m1b1, mask_keep_last );
			__m128 tl1 = _mm_and_ps( m1c1, mask_keep_last );

			__m128 ta0 = _mm_splat_ps( m1a0, 0 );
			__m128 td0 = _mm_splat_ps( m1b0, 0 );
			__m128 tg0 = _mm_splat_ps( m1c0, 0 );
			__m128 ta1 = _mm_splat_ps( m1a1, 0 );
			__m128 td1 = _mm_splat_ps( m1b1, 0 );
			__m128 tg1 = _mm_splat_ps( m1c1, 0 );

			__m128 ra0 = _mm_add_ps( tj0, _mm_mul_ps( ta0, m2a0 ) );
			__m128 rd0 = _mm_add_ps( tk0, _mm_mul_ps( td0, m2a0 ) );
			__m128 rg0 = _mm_add_ps( tl0, _mm_mul_ps( tg0, m2a0 ) );
			__m128 ra1 = _mm_add_ps( tj1, _mm_mul_ps( ta1, m2a1 ) );
			__m128 rd1 = _mm_add_ps( tk1, _mm_mul_ps( td1, m2a1 ) );
			__m128 rg1 = _mm_add_ps( tl1, _mm_mul_ps( tg1, m2a1 ) );

			__m128 tb0 = _mm_splat_ps( m1a0, 1 );
			__m128 te0 = _mm_splat_ps( m1b0, 1 );
			__m128 th0 = _mm_splat_ps( m1c0, 1 );
			__m128 tb1 = _mm_splat_ps( m1a1, 1 );
			__m128 te1 = _mm_splat_ps( m1b1, 1 );
			__m128 th1 = _mm_splat_ps( m1c1, 1 );

			__m128 rb0 = _mm_add_ps( ra0, _mm_mul_ps( tb0, m2b0 ) );
			__m128 re0 = _mm_add_ps( rd0, _mm_mul_ps( te0, m2b0 ) );
			__m128 rh0 = _mm_add_ps( rg0, _mm_mul_ps( th0, m2b0 ) );
			__m128 rb1 = _mm_add_ps( ra1, _mm_mul_ps( tb1, m2b1 ) );
			__m128 re1 = _mm_add_ps( rd1, _mm_mul_ps( te1, m2b1 ) );
			__m128 rh1 = _mm_add_ps( rg1, _mm_mul_ps( th1, m2b1 ) );

			__m128 tc0 = _mm_splat_ps( m1a0, 2 );
			__m128 tf0 = _mm_splat_ps( m1b0, 2 );
			__m128 ti0 = _mm_splat_ps( m1c0, 2 );
			__m128 tf1 = _mm_splat_ps( m1b1, 2 );
			__m128 ti1 = _mm_splat_ps( m1c1, 2 );
			__m128 tc1 = _mm_splat_ps( m1a1, 2 );

			__m128 rc0 = _mm_add_ps( rb0, _mm_mul_ps( tc0, m2c0 ) );
			__m128 rf0 = _mm_add_ps( re0, _mm_mul_ps( tf0, m2c0 ) );
			__m128 ri0 = _mm_add_ps( rh0, _mm_mul_ps( ti0, m2c0 ) );
			__m128 rc1 = _mm_add_ps( rb1, _mm_mul_ps( tc1, m2c1 ) );
			__m128 rf1 = _mm_add_ps( re1, _mm_mul_ps( tf1, m2c1 ) );
			__m128 ri1 = _mm_add_ps( rh1, _mm_mul_ps( ti1, m2c1 ) );

			_mm_storeu_ps( outFloats + 0 * 12 + 0, rc0 );
			_mm_storeu_ps( outFloats + 0 * 12 + 4, rf0 );
			_mm_storeu_ps( outFloats + 0 * 12 + 8, ri0 );
			_mm_storeu_ps( outFloats + 1 * 12 + 0, rc1 );
			_mm_storeu_ps( outFloats + 1 * 12 + 4, rf1 );
			_mm_storeu_ps( outFloats + 1 * 12 + 8, ri1 );
		}
	}
#endif

	for( ; i < numJoints; i++ )
	{
		idJointMat::Multiply( outSkinMats[i], posedJoints[i], invDefaultPose[i] );
	}
}

void R_TraceSkinPositions( idVec3* outPositions, const idDrawVert* verts, int numVerts,
						   const idJointMat* skinMats, int numJoints )
{
	if( outPositions == NULL || verts == NULL || skinMats == NULL || numVerts <= 0 || numJoints <= 0 )
	{
		return;
	}
	const bool count = g_clipProfile.GetInteger() > 0;
	const uint64 startTicks = count ? ( uint64 )Sys_GetClockTicks() : 0;
	SkinDrawVertPositions( outPositions, verts, numVerts, skinMats, numJoints,
						   !com_forceGenericSIMD.GetBool() && com_simdMode.GetInteger() > 0, r_traceSkinZeroWeight.GetBool() );
	if( count )
	{
		localTraceCounts.ticks += ( uint64 )Sys_GetClockTicks() - startTicks;
	}
}

bool R_TraceSkinCache_TryPinSurface( const idRenderEntityLocal* owner, const idRenderModel* model,
									 uint64 poseVersion, int surfaceNum, int numVerts,
									 traceSkinPin_t& outPin )
{
	if( !r_traceSkinCache.GetBool() )
	{
		outPin.Release();
		return false;
	}
	return s_traceSkinCache.TryPin( owner, model, poseVersion, surfaceNum, numVerts, outPin );
}

bool R_TraceSkinCache_AcquireSurface( const idRenderEntityLocal* owner, const idRenderModel* model,
									  uint64 poseVersion, int surfaceNum,
									  const idDrawVert* verts, int numVerts,
									  const idJointMat* skinMats,
									  int numJoints, traceSkinPin_t& outPin )
{
	outPin.Release();
	if( verts == NULL || skinMats == NULL || numVerts <= 0 || numJoints <= 0 || numJoints > 256 )
	{
		return false;
	}

	const bool cacheEligible = ( owner != NULL && model != NULL && poseVersion != 0 && r_traceSkinCache.GetBool() );

	const size_t allocBytes = ( size_t )numVerts * sizeof( idVec3 );
	idVec3* computedPositions = ( idVec3* )Mem_Alloc16( allocBytes, TAG_RENDER );
	if( computedPositions == NULL )
	{
		return false;
	}

	R_TraceSkinPositions( computedPositions, verts, numVerts, skinMats, numJoints );
	const idBounds exactBounds = ComputePositionsBounds( computedPositions, numVerts );

	if( !cacheEligible )
	{
		outPin.BindOwnedFallback( computedPositions, numVerts, exactBounds );
		return true;
	}

	return s_traceSkinCache.InsertOrPin( owner, model, poseVersion, surfaceNum, numVerts, computedPositions, allocBytes, exactBounds, outPin );
}

void R_TraceSkinCache_InvalidateEntity( const idRenderEntityLocal* owner )
{
	s_traceSkinCache.InvalidateEntity( owner );
}

void R_TraceSkinCache_PurgeModel( const idRenderModel* model )
{
	s_traceSkinCache.PurgeModel( model );
}

void R_TraceSkinCache_PurgeAll()
{
	s_traceSkinCache.PurgeAll();
}

void R_TraceSkinCacheStats_f( const idCmdArgs& args )
{
	const bool reset = ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "reset" ) == 0 );
	s_traceSkinCache.PrintStats( reset );
}

/*
====================
R_TracePointCullPositions

WP-CQ3: Four-plane ray cull over contiguous local-space idVec3 positions.
Reads exact 48-byte (4 x idVec3) chunks in SSE2 with zero tail overread and
scalar fallback for tail vertices or com_simdMode == 0.
====================
*/
static void R_TracePointCullPositions( byte* cullBits, byte& totalOr, const float radius, const idPlane* planes,
									   const idVec3* positions, const int numVerts, const bool useSIMD )
{
	byte tOr = 0;
	int i = 0;

#if defined(USE_INTRINSICS_SSE)
	if( useSIMD && numVerts >= 4 )
	{
		const __m128 vector_float_radius = _mm_splat_ps( _mm_load_ss( &radius ), 0 );
		const __m128 vector_float_zero = _mm_setzero_ps();
		const __m128i vector_int_mask0 = _mm_set1_epi32( 1 << 0 );
		const __m128i vector_int_mask1 = _mm_set1_epi32( 1 << 1 );
		const __m128i vector_int_mask2 = _mm_set1_epi32( 1 << 2 );
		const __m128i vector_int_mask3 = _mm_set1_epi32( 1 << 3 );
		const __m128i vector_int_mask4 = _mm_set1_epi32( 1 << 4 );
		const __m128i vector_int_mask5 = _mm_set1_epi32( 1 << 5 );
		const __m128i vector_int_mask6 = _mm_set1_epi32( 1 << 6 );
		const __m128i vector_int_mask7 = _mm_set1_epi32( 1 << 7 );

		const __m128 pl0 = _mm_loadu_ps( planes[0].ToFloatPtr() );
		const __m128 pl1 = _mm_loadu_ps( planes[1].ToFloatPtr() );
		const __m128 pl2 = _mm_loadu_ps( planes[2].ToFloatPtr() );
		const __m128 pl3 = _mm_loadu_ps( planes[3].ToFloatPtr() );

		const __m128 p0X = _mm_splat_ps( pl0, 0 );
		const __m128 p0Y = _mm_splat_ps( pl0, 1 );
		const __m128 p0Z = _mm_splat_ps( pl0, 2 );
		const __m128 p0W = _mm_splat_ps( pl0, 3 );

		const __m128 p1X = _mm_splat_ps( pl1, 0 );
		const __m128 p1Y = _mm_splat_ps( pl1, 1 );
		const __m128 p1Z = _mm_splat_ps( pl1, 2 );
		const __m128 p1W = _mm_splat_ps( pl1, 3 );

		const __m128 p2X = _mm_splat_ps( pl2, 0 );
		const __m128 p2Y = _mm_splat_ps( pl2, 1 );
		const __m128 p2Z = _mm_splat_ps( pl2, 2 );
		const __m128 p2W = _mm_splat_ps( pl2, 3 );

		const __m128 p3X = _mm_splat_ps( pl3, 0 );
		const __m128 p3Y = _mm_splat_ps( pl3, 1 );
		const __m128 p3Z = _mm_splat_ps( pl3, 2 );
		const __m128 p3W = _mm_splat_ps( pl3, 3 );

		__m128i vecTotalOrInt = _mm_setzero_si128();
		const float* posFloats = positions->ToFloatPtr();

		for( ; i + 4 <= numVerts; i += 4, posFloats += 12 )
		{
			// Exact 48-byte AoS-to-SoA transpose for 4 contiguous idVec3s (zero tail overread):
			// q0 = [x0, y0, z0, x1], q1 = [y1, z1, x2, y2], q2 = [z2, x3, y3, z3]
			const __m128 q0 = _mm_loadu_ps( posFloats + 0 );
			const __m128 q1 = _mm_loadu_ps( posFloats + 4 );
			const __m128 q2 = _mm_loadu_ps( posFloats + 8 );

			const __m128 s0 = _mm_shuffle_ps( q1, q2, _MM_SHUFFLE( 2, 1, 3, 2 ) );	// x2, y2, x3, y3
			const __m128 s1 = _mm_shuffle_ps( q0, q1, _MM_SHUFFLE( 1, 0, 2, 1 ) );	// y0, z0, y1, z1

			const __m128 vX = _mm_shuffle_ps( q0, s0, _MM_SHUFFLE( 2, 0, 3, 0 ) );	// x0, x1, x2, x3
			const __m128 vY = _mm_shuffle_ps( s1, s0, _MM_SHUFFLE( 3, 1, 2, 0 ) );	// y0, y1, y2, y3
			const __m128 vZ = _mm_shuffle_ps( s1, q2, _MM_SHUFFLE( 3, 0, 3, 1 ) );	// z0, z1, z2, z3

			const __m128 d0 = _mm_madd_ps( vX, p0X, _mm_madd_ps( vY, p0Y, _mm_madd_ps( vZ, p0Z, p0W ) ) );
			const __m128 d1 = _mm_madd_ps( vX, p1X, _mm_madd_ps( vY, p1Y, _mm_madd_ps( vZ, p1Z, p1W ) ) );
			const __m128 d2 = _mm_madd_ps( vX, p2X, _mm_madd_ps( vY, p2Y, _mm_madd_ps( vZ, p2Z, p2W ) ) );
			const __m128 d3 = _mm_madd_ps( vX, p3X, _mm_madd_ps( vY, p3Y, _mm_madd_ps( vZ, p3Z, p3W ) ) );

			const __m128 t0 = _mm_add_ps( d0, vector_float_radius );
			const __m128 t1 = _mm_add_ps( d1, vector_float_radius );
			const __m128 t2 = _mm_add_ps( d2, vector_float_radius );
			const __m128 t3 = _mm_add_ps( d3, vector_float_radius );

			const __m128 t4 = _mm_sub_ps( d0, vector_float_radius );
			const __m128 t5 = _mm_sub_ps( d1, vector_float_radius );
			const __m128 t6 = _mm_sub_ps( d2, vector_float_radius );
			const __m128 t7 = _mm_sub_ps( d3, vector_float_radius );

			__m128i c0 = __m128c( _mm_cmpgt_ps( t0, vector_float_zero ) );
			__m128i c1 = __m128c( _mm_cmpgt_ps( t1, vector_float_zero ) );
			__m128i c2 = __m128c( _mm_cmpgt_ps( t2, vector_float_zero ) );
			__m128i c3 = __m128c( _mm_cmpgt_ps( t3, vector_float_zero ) );

			__m128i c4 = __m128c( _mm_cmplt_ps( t4, vector_float_zero ) );
			__m128i c5 = __m128c( _mm_cmplt_ps( t5, vector_float_zero ) );
			__m128i c6 = __m128c( _mm_cmplt_ps( t6, vector_float_zero ) );
			__m128i c7 = __m128c( _mm_cmplt_ps( t7, vector_float_zero ) );

			c0 = _mm_and_si128( c0, vector_int_mask0 );
			c1 = _mm_and_si128( c1, vector_int_mask1 );
			c2 = _mm_and_si128( c2, vector_int_mask2 );
			c3 = _mm_and_si128( c3, vector_int_mask3 );

			c4 = _mm_and_si128( c4, vector_int_mask4 );
			c5 = _mm_and_si128( c5, vector_int_mask5 );
			c6 = _mm_and_si128( c6, vector_int_mask6 );
			c7 = _mm_and_si128( c7, vector_int_mask7 );

			c0 = _mm_or_si128( c0, c1 );
			c2 = _mm_or_si128( c2, c3 );
			c4 = _mm_or_si128( c4, c5 );
			c6 = _mm_or_si128( c6, c7 );

			c0 = _mm_or_si128( c0, c2 );
			c4 = _mm_or_si128( c4, c6 );
			c0 = _mm_or_si128( c0, c4 );

			vecTotalOrInt = _mm_or_si128( vecTotalOrInt, c0 );

			__m128i pack16 = _mm_packs_epi32( c0, c0 );
			__m128i pack8 = _mm_packus_epi16( pack16, pack16 );
			const uint32 packed4 = ( uint32 )_mm_cvtsi128_si32( pack8 );
			memcpy( &cullBits[i], &packed4, sizeof( packed4 ) );
		}

		vecTotalOrInt = _mm_or_si128( vecTotalOrInt, _mm_shuffle_epi32( vecTotalOrInt, _MM_SHUFFLE( 1, 0, 3, 2 ) ) );
		vecTotalOrInt = _mm_or_si128( vecTotalOrInt, _mm_shuffle_epi32( vecTotalOrInt, _MM_SHUFFLE( 2, 3, 0, 1 ) ) );
		__m128i vecTotalOrShort = _mm_packs_epi32( vecTotalOrInt, vecTotalOrInt );
		__m128i vecTotalOrByte = _mm_packus_epi16( vecTotalOrShort, vecTotalOrShort );
		tOr = ( byte )_mm_cvtsi128_si32( vecTotalOrByte );
	}
#else
	( void )useSIMD;
#endif

	for( ; i < numVerts; i++ )
	{
		const idVec3& v = positions[i];
		const float d0 = planes[0].Distance( v );
		const float d1 = planes[1].Distance( v );
		const float d2 = planes[2].Distance( v );
		const float d3 = planes[3].Distance( v );

		byte bits = 0;
		if( d0 + radius > 0.0f ) { bits |= ( 1 << 0 ); }
		if( d1 + radius > 0.0f ) { bits |= ( 1 << 1 ); }
		if( d2 + radius > 0.0f ) { bits |= ( 1 << 2 ); }
		if( d3 + radius > 0.0f ) { bits |= ( 1 << 3 ); }
		if( d0 - radius < 0.0f ) { bits |= ( 1 << 4 ); }
		if( d1 - radius < 0.0f ) { bits |= ( 1 << 5 ); }
		if( d2 - radius < 0.0f ) { bits |= ( 1 << 6 ); }
		if( d3 - radius < 0.0f ) { bits |= ( 1 << 7 ); }

		tOr |= bits;
		cullBits[i] = bits;
	}

	totalOr = tOr;
}

/*
====================
R_LocalTracePositions

WP-CQ3: Single-pass local line trace against pre-skinned idVec3 positions.
====================
*/
localTrace_t R_LocalTracePositions( const idVec3& start, const idVec3& end, const float radius,
									const idVec3* positions, int numVerts,
									const triIndex_t* indexes, int numIndexes )
{
	localTrace_t hit;
	hit.fraction = 1.0f;
	hit.point.Zero();
	hit.normal.Zero();
	hit.indexes[0] = 0;
	hit.indexes[1] = 0;
	hit.indexes[2] = 0;

	if( positions == NULL || numVerts <= 0 || indexes == NULL || numIndexes < 3 )
	{
		return hit;
	}

	const bool count = g_clipProfile.GetInteger() > 0;
	const uint64 startTicks = count ? ( uint64 )Sys_GetClockTicks() : 0;

	ALIGNTYPE16 idPlane planes[4];
	idVec3 startDir = end - start;
	startDir.Normalize();
	startDir.NormalVectors( planes[0].Normal(), planes[1].Normal() );
	planes[0][3] = -start * planes[0].Normal();
	planes[1][3] = -start * planes[1].Normal();
	planes[2] = startDir;
	planes[2][3] = -start * planes[2].Normal();
	planes[3] = -startDir;
	planes[3][3] = -end * planes[3].Normal();

	struct heapCullBitsGuard_t
	{
		byte* ptr;
		heapCullBitsGuard_t() : ptr( NULL ) {}
		~heapCullBitsGuard_t()
		{
			if( ptr != NULL )
			{
				Mem_Free16( ptr );
				ptr = NULL;
			}
		}
	} heapGuard;

	const int alignedVerts = ALIGN( numVerts, 4 );
	static const int STACK_CULL_VERTS = 65536;
	byte* cullBits = NULL;
	if( alignedVerts <= STACK_CULL_VERTS )
	{
		cullBits = ( byte* )_alloca16( alignedVerts );
	}
	else
	{
		heapGuard.ptr = ( byte* )Mem_Alloc16( ( size_t )alignedVerts, TAG_CULLBITS );
		cullBits = heapGuard.ptr;
		if( cullBits == NULL )
		{
			return hit;
		}
	}

	byte totalOr = 0;
	R_TracePointCullPositions( cullBits, totalOr, radius, planes, positions, numVerts, !com_forceGenericSIMD.GetBool() && com_simdMode.GetInteger() > 0 );

	if( ( totalOr ^ ( totalOr >> 4 ) ) & 3 )
	{
		if( count )
		{
			R_CountLocalTraceVerts( startTicks, numVerts, true, false );
		}
		return hit;
	}

	if( ( totalOr ^ ( totalOr >> 1 ) ) & 4 )
	{
		if( count )
		{
			R_CountLocalTraceVerts( startTicks, numVerts, true, false );
		}
		return hit;
	}

	for( int i = 0; i + 2 < numIndexes; i += 3 )
	{
		const int i0 = indexes[i + 0];
		const int i1 = indexes[i + 1];
		const int i2 = indexes[i + 2];

		const byte triOr = cullBits[i0] | cullBits[i1] | cullBits[i2];

		if( likely( ( triOr ^ ( triOr >> 4 ) ) & 3 ) )
		{
			continue;
		}

		if( unlikely( ( triOr ^ ( triOr >> 1 ) ) & 4 ) )
		{
			continue;
		}

		if( R_LineIntersectsTriangleExpandedWithCircle( hit, start, end, radius, positions[i0], positions[i1], positions[i2] ) )
		{
			hit.indexes[0] = i0;
			hit.indexes[1] = i1;
			hit.indexes[2] = i2;
		}
	}

	if( count )
	{
		R_CountLocalTraceVerts( startTicks, numVerts, false, hit.fraction < 1.0f );
	}
	return hit;
}

/*
====================
R_LocalTrace
====================
*/
localTrace_t R_LocalTrace( const idVec3& start, const idVec3& end, const float radius, const srfTriangles_t* tri )
{
	localTrace_t hit;
	hit.fraction = 1.0f;
	hit.point.Zero();
	hit.normal.Zero();
	hit.indexes[0] = 0;
	hit.indexes[1] = 0;
	hit.indexes[2] = 0;

	if( tri == NULL || tri->verts == NULL || tri->numVerts <= 0 || tri->indexes == NULL || tri->numIndexes < 3 )
	{
		return hit;
	}

	const bool count = g_clipProfile.GetInteger() > 0;		//puncho - WP-U0
	const uint64 startTicks = count ? ( uint64 )Sys_GetClockTicks() : 0;

	ALIGNTYPE16 idPlane planes[4];
	// create two planes orthogonal to each other that intersect along the trace
	idVec3 startDir = end - start;
	startDir.Normalize();
	startDir.NormalVectors( planes[0].Normal(), planes[1].Normal() );
	planes[0][3] = - start * planes[0].Normal();
	planes[1][3] = - start * planes[1].Normal();
	// create front and end planes so the trace is on the positive sides of both
	planes[2] = startDir;
	planes[2][3] = - start * planes[2].Normal();
	planes[3] = -startDir;
	planes[3][3] = - end * planes[3].Normal();

	// categorize each point against the four planes (stack-safe fallback for large meshes on worker threads)
	struct heapCullBitsGuard_t
	{
		byte* ptr;
		heapCullBitsGuard_t() : ptr( NULL ) {}
		~heapCullBitsGuard_t()
		{
			if( ptr != NULL )
			{
				Mem_Free16( ptr );
				ptr = NULL;
			}
		}
	} heapGuard;

	const int alignedVerts = ALIGN( tri->numVerts, 4 );
	static const int STACK_CULL_VERTS = 65536;
	byte* cullBits = NULL;
	if( alignedVerts <= STACK_CULL_VERTS )
	{
		cullBits = ( byte* ) _alloca16( alignedVerts );	// round up to a multiple of 4 for SIMD
	}
	else
	{
		heapGuard.ptr = ( byte* )Mem_Alloc16( ( size_t )alignedVerts, TAG_CULLBITS );
		cullBits = heapGuard.ptr;
		if( cullBits == NULL )
		{
			return hit;
		}
	}
	byte totalOr = 0;

	// RB: added check wether GPU skinning is available at all
	const idJointMat* joints = ( tri->staticModelWithJoints != NULL && r_useGPUSkinning.GetBool() ) ? tri->staticModelWithJoints->jointsInverted : NULL;
	// RB end

	if( joints != NULL )
	{
		R_TracePointCullSkinned( cullBits, totalOr, radius, planes, tri->verts, tri->numVerts, joints );
	}
	else
	{
		R_TracePointCullStatic( cullBits, totalOr, radius, planes, tri->verts, tri->numVerts );
	}

	// if we don't have points on both sides of both the ray planes, no intersection
	if( ( totalOr ^ ( totalOr >> 4 ) ) & 3 )
	{
		if( count )
		{
			R_CountLocalTrace( startTicks, tri, true, false );	//puncho - WP-U0
		}
		return hit;
	}

	// if we don't have any points between front and end, no intersection
	if( ( totalOr ^ ( totalOr >> 1 ) ) & 4 )
	{
		if( count )
		{
			R_CountLocalTrace( startTicks, tri, true, false );	//puncho - WP-U0
		}
		return hit;
	}

	// start streaming the indexes
	idODSStreamedArray< triIndex_t, 256, SBT_QUAD, 3 > indexesODS( tri->indexes, tri->numIndexes );

	for( int i = 0; i < tri->numIndexes; )
	{

		const int nextNumIndexes = indexesODS.FetchNextBatch() - 3;

		for( ; i <= nextNumIndexes; i += 3 )
		{
			const int i0 = indexesODS[i + 0];
			const int i1 = indexesODS[i + 1];
			const int i2 = indexesODS[i + 2];

			// get sidedness info for the triangle
			const byte triOr = cullBits[i0] | cullBits[i1] | cullBits[i2];

			// if we don't have points on both sides of both the ray planes, no intersection
			if( likely( ( triOr ^ ( triOr >> 4 ) ) & 3 ) )
			{
				continue;
			}

			// if we don't have any points between front and end, no intersection
			if( unlikely( ( triOr ^ ( triOr >> 1 ) ) & 4 ) )
			{
				continue;
			}

			const idVec3 triVert0 = idDrawVert::GetSkinnedDrawVertPosition( idODSObject< idDrawVert > ( & tri->verts[i0] ), joints );
			const idVec3 triVert1 = idDrawVert::GetSkinnedDrawVertPosition( idODSObject< idDrawVert > ( & tri->verts[i1] ), joints );
			const idVec3 triVert2 = idDrawVert::GetSkinnedDrawVertPosition( idODSObject< idDrawVert > ( & tri->verts[i2] ), joints );

			if( R_LineIntersectsTriangleExpandedWithCircle( hit, start, end, radius, triVert0, triVert1, triVert2 ) )
			{
				hit.indexes[0] = i0;
				hit.indexes[1] = i1;
				hit.indexes[2] = i2;
			}
		}
	}

	if( count )
	{
		R_CountLocalTrace( startTicks, tri, false, hit.fraction < 1.0f );	//puncho - WP-U0
	}
	return hit;
}
