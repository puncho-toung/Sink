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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __DRAWVERT_INTRINSICS_H__
#define __DRAWVERT_INTRINSICS_H__

#include <cfloat>
#include <cmath>
#include "../bv/Bounds.h"


#if defined(USE_INTRINSICS_SSE)
static const __m128i vector_int_f32_sign_mask					= _mm_set1_epi32( 1U << IEEE_FLT_SIGN_BIT );
static const __m128i vector_int_f32_exponent_mask				= _mm_set1_epi32( ( ( 1U << IEEE_FLT_EXPONENT_BITS ) - 1 ) << IEEE_FLT_MANTISSA_BITS );
static const __m128i vector_int_f32_mantissa_mask				= _mm_set1_epi32( ( 1U << IEEE_FLT_MANTISSA_BITS ) - 1 );
static const __m128i vector_int_f16_min_exponent				= _mm_set1_epi32( 0 );
static const __m128i vector_int_f16_max_exponent				= _mm_set1_epi32( ( 30 << IEEE_FLT16_MANTISSA_BITS ) );
static const __m128i vector_int_f16_min_mantissa				= _mm_set1_epi32( 0 );
static const __m128i vector_int_f16_max_mantissa				= _mm_set1_epi32( ( ( 1 << IEEE_FLT16_MANTISSA_BITS ) - 1 ) );
static const __m128i vector_int_f32_to_f16_exponent_bias		= _mm_set1_epi32( ( IEEE_FLT_EXPONENT_BIAS - IEEE_FLT16_EXPONENT_BIAS ) << IEEE_FLT16_MANTISSA_BITS );
static const int f32_to_f16_sign_shift							= IEEE_FLT_SIGN_BIT - IEEE_FLT16_SIGN_BIT;
static const int f32_to_f16_exponent_shift						= IEEE_FLT_MANTISSA_BITS - IEEE_FLT16_MANTISSA_BITS;
static const int f32_to_f16_mantissa_shift						= IEEE_FLT_MANTISSA_BITS - IEEE_FLT16_MANTISSA_BITS;

static const __m128i vector_int_zero							= _mm_setzero_si128();
static const __m128i vector_int_one								= _mm_set_epi32( 1, 1, 1, 1 );

static const __m128 vector_float_mask_clear_last				= __m128c( _mm_set_epi32( 0x00000000, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF ) );
static const __m128 vector_float_last_one						= {   0.0f,	  0.0f,   0.0f,   1.0f };
static const __m128 vector_float_1_over_255						= { 1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f };
static const __m128 vector_float_1_over_4						= { 1.0f / 4.0f, 1.0f / 4.0f, 1.0f / 4.0f, 1.0f / 4.0f };

#endif

/*
====================
FastF32toF16
====================
*/
#if defined(USE_INTRINSICS_SSE)
ID_INLINE_EXTERN __m128i FastF32toF16( __m128i f32_bits )
{
	__m128i f16_sign     = _mm_srli_epi32( _mm_and_si128( f32_bits, vector_int_f32_sign_mask ), f32_to_f16_sign_shift );
	__m128i f16_exponent = _mm_srli_epi32( _mm_and_si128( f32_bits, vector_int_f32_exponent_mask ), f32_to_f16_exponent_shift );
	__m128i f16_mantissa = _mm_srli_epi32( _mm_and_si128( f32_bits, vector_int_f32_mantissa_mask ), f32_to_f16_mantissa_shift );

	f16_exponent = _mm_sub_epi32( f16_exponent, vector_int_f32_to_f16_exponent_bias );

	const __m128i underflow = _mm_cmplt_epi32( f16_exponent, vector_int_f16_min_exponent );
	const __m128i overflow  = _mm_cmpgt_epi32( f16_exponent, vector_int_f16_max_exponent );

	f16_exponent = _mm_sel_si128( f16_exponent, vector_int_f16_min_exponent, underflow );
	f16_exponent = _mm_sel_si128( f16_exponent, vector_int_f16_max_exponent, overflow );
	f16_mantissa = _mm_sel_si128( f16_mantissa, vector_int_f16_min_mantissa, underflow );
	f16_mantissa = _mm_sel_si128( f16_mantissa, vector_int_f16_max_mantissa, overflow );

	__m128i flt16 = _mm_or_si128( _mm_or_si128( f16_sign, f16_exponent ), f16_mantissa );

	return _mm_packs_epi32( flt16, flt16 );
}
#endif


ID_INLINE_EXTERN halfFloat_t Scalar_FastF32toF16( float f32 )
{
	const int f32_sign_mask				= 1U << IEEE_FLT_SIGN_BIT;
	const int f32_exponent_mask			= ( ( 1U << IEEE_FLT_EXPONENT_BITS ) - 1 ) << IEEE_FLT_MANTISSA_BITS;
	const int f32_mantissa_mask			= ( 1U << IEEE_FLT_MANTISSA_BITS ) - 1;
	const int f16_min_exponent			= 0;
	const int f16_max_exponent			= ( 30 << IEEE_FLT16_MANTISSA_BITS );
	const int f16_min_mantissa			= 0;
	const int f16_max_mantissa			= ( ( 1 << IEEE_FLT16_MANTISSA_BITS ) - 1 );
	const int f32_to_f16_sign_shift		= IEEE_FLT_SIGN_BIT - IEEE_FLT16_SIGN_BIT;
	const int f32_to_f16_exponent_shift	= IEEE_FLT_MANTISSA_BITS - IEEE_FLT16_MANTISSA_BITS;
	const int f32_to_f16_mantissa_shift	= IEEE_FLT_MANTISSA_BITS - IEEE_FLT16_MANTISSA_BITS;
	const int f32_to_f16_exponent_bias	= ( IEEE_FLT_EXPONENT_BIAS - IEEE_FLT16_EXPONENT_BIAS ) << IEEE_FLT16_MANTISSA_BITS;

	int f32_bits = *( unsigned int* )&f32;

	int f16_sign     = ( ( unsigned int )( f32_bits & f32_sign_mask ) >> f32_to_f16_sign_shift );
	int f16_exponent = ( ( unsigned int )( f32_bits & f32_exponent_mask ) >> f32_to_f16_exponent_shift );
	int f16_mantissa = ( ( unsigned int )( f32_bits & f32_mantissa_mask ) >> f32_to_f16_mantissa_shift );

	f16_exponent -= f32_to_f16_exponent_bias;

	const bool underflow = ( f16_exponent < f16_min_exponent );
	const bool overflow  = ( f16_exponent > f16_max_exponent );

	f16_exponent = underflow ? f16_min_exponent : f16_exponent;
	f16_exponent = overflow  ? f16_max_exponent : f16_exponent;
	f16_mantissa = underflow ? f16_min_mantissa : f16_mantissa;
	f16_mantissa = overflow  ? f16_max_mantissa : f16_mantissa;

	return ( halfFloat_t )( f16_sign | f16_exponent | f16_mantissa );
}

/*
====================
LoadSkinnedDrawVertPosition
====================
*/
#if defined(USE_INTRINSICS_SSE)
ID_INLINE_EXTERN __m128 LoadSkinnedDrawVertPosition( const idDrawVert& base, const idJointMat* joints )
{
	const idJointMat& j0 = joints[base.color[0]];
	const idJointMat& j1 = joints[base.color[1]];
	const idJointMat& j2 = joints[base.color[2]];
	const idJointMat& j3 = joints[base.color[3]];

	__m128i weights_b = _mm_cvtsi32_si128( *( const unsigned int* )base.color2 );
	__m128i weights_s = _mm_unpacklo_epi8( weights_b, vector_int_zero );
	__m128i weights_i = _mm_unpacklo_epi16( weights_s, vector_int_zero );

	__m128 weights = _mm_cvtepi32_ps( weights_i );
	weights = _mm_mul_ps( weights, vector_float_1_over_255 );

	__m128 w0 = _mm_splat_ps( weights, 0 );
	__m128 w1 = _mm_splat_ps( weights, 1 );
	__m128 w2 = _mm_splat_ps( weights, 2 );
	__m128 w3 = _mm_splat_ps( weights, 3 );

	__m128 matX = _mm_mul_ps( _mm_load_ps( j0.ToFloatPtr() + 0 * 4 ), w0 );
	__m128 matY = _mm_mul_ps( _mm_load_ps( j0.ToFloatPtr() + 1 * 4 ), w0 );
	__m128 matZ = _mm_mul_ps( _mm_load_ps( j0.ToFloatPtr() + 2 * 4 ), w0 );

	matX = _mm_madd_ps( _mm_load_ps( j1.ToFloatPtr() + 0 * 4 ), w1, matX );
	matY = _mm_madd_ps( _mm_load_ps( j1.ToFloatPtr() + 1 * 4 ), w1, matY );
	matZ = _mm_madd_ps( _mm_load_ps( j1.ToFloatPtr() + 2 * 4 ), w1, matZ );

	matX = _mm_madd_ps( _mm_load_ps( j2.ToFloatPtr() + 0 * 4 ), w2, matX );
	matY = _mm_madd_ps( _mm_load_ps( j2.ToFloatPtr() + 1 * 4 ), w2, matY );
	matZ = _mm_madd_ps( _mm_load_ps( j2.ToFloatPtr() + 2 * 4 ), w2, matZ );

	matX = _mm_madd_ps( _mm_load_ps( j3.ToFloatPtr() + 0 * 4 ), w3, matX );
	matY = _mm_madd_ps( _mm_load_ps( j3.ToFloatPtr() + 1 * 4 ), w3, matY );
	matZ = _mm_madd_ps( _mm_load_ps( j3.ToFloatPtr() + 2 * 4 ), w3, matZ );

	__m128 v = _mm_load_ps( base.xyz.ToFloatPtr() );
	v = _mm_and_ps( v, vector_float_mask_clear_last );
	v = _mm_or_ps( v, vector_float_last_one );

	__m128 t0 = _mm_mul_ps( matX, v );
	__m128 t1 = _mm_mul_ps( matY, v );
	__m128 t2 = _mm_mul_ps( matZ, v );
	__m128 t3 = vector_float_1_over_4;

	__m128 s0 = _mm_unpacklo_ps( t0, t2 );	// x0, z0, x1, z1
	__m128 s1 = _mm_unpackhi_ps( t0, t2 );	// x2, z2, x3, z3
	__m128 s2 = _mm_unpacklo_ps( t1, t3 );	// y0, w0, y1, w1
	__m128 s3 = _mm_unpackhi_ps( t1, t3 );	// y2, w2, y3, w3

	__m128 r0 = _mm_unpacklo_ps( s0, s2 );	// x0, y0, z0, w0
	__m128 r1 = _mm_unpackhi_ps( s0, s2 );	// x1, y1, z1, w1
	__m128 r2 = _mm_unpacklo_ps( s1, s3 );	// x2, y2, z2, w2
	__m128 r3 = _mm_unpackhi_ps( s1, s3 );	// x3, y3, z3, w3

	r0 = _mm_add_ps( r0, r1 );
	r2 = _mm_add_ps( r2, r3 );
	r0 = _mm_add_ps( r0, r2 );

	return r0;
}
#endif

ID_INLINE_EXTERN idVec3 Scalar_LoadSkinnedDrawVertPosition( const idDrawVert& vert, const idJointMat* joints )
{
	const idJointMat& j0 = joints[vert.color[0]];
	const idJointMat& j1 = joints[vert.color[1]];
	const idJointMat& j2 = joints[vert.color[2]];
	const idJointMat& j3 = joints[vert.color[3]];

	const float w0 = vert.color2[0] * ( 1.0f / 255.0f );
	const float w1 = vert.color2[1] * ( 1.0f / 255.0f );
	const float w2 = vert.color2[2] * ( 1.0f / 255.0f );
	const float w3 = vert.color2[3] * ( 1.0f / 255.0f );

	idJointMat accum;
	idJointMat::Mul( accum, j0, w0 );
	idJointMat::Mad( accum, j1, w1 );
	idJointMat::Mad( accum, j2, w2 );
	idJointMat::Mad( accum, j3, w3 );

	return accum * idVec4( vert.xyz.x, vert.xyz.y, vert.xyz.z, 1.0f );
}

/*
====================
Scalar_SkinDrawVertPositions

WP-CQ3: Portable scalar position-only skinning with empty-count guard,
optional active-joint clamping & zero-weight lane skip, single-bone fast path,
and optional exact AABB accumulation.
====================
*/
template<bool ComputeBounds>
ID_INLINE void Scalar_SkinDrawVertPositions_Impl( idVec3* outPositions, const idDrawVert* baseVerts, int numVerts,
												  const idJointMat* joints, int numJoints, bool validateZeroWeight,
												  idBounds* outBounds )
{
	const int maxJoint = numJoints - 1;
	float minX = FLT_MAX, minY = FLT_MAX, minZ = FLT_MAX;
	float maxX = -FLT_MAX, maxY = -FLT_MAX, maxZ = -FLT_MAX;
	bool allFinite = true;
	if constexpr( !ComputeBounds )
	{
		( void )minX; ( void )minY; ( void )minZ;
		( void )maxX; ( void )maxY; ( void )maxZ;
		( void )allFinite;
		( void )outBounds;
	}

	for( int i = 0; i < numVerts; i++ )
	{
		const idDrawVert& base = baseVerts[i];
		idVec3 pos;

		// Single-bone rigid fast path (exact: 255.0f * (1.0f / 255.0f) == 1.0f in IEEE-754 float32)
		if( base.color2[0] == 255 && base.color2[1] == 0 && base.color2[2] == 0 && base.color2[3] == 0 )
		{
			const int idx0 = ( validateZeroWeight && ( int )base.color[0] > maxJoint ) ? maxJoint : ( int )base.color[0];
			joints[idx0].Transform( pos, base.xyz );
		}
		else
		{
			idJointMat accum;
			if( base.color2[0] != 0 )
			{
				const int idx0 = ( validateZeroWeight && ( int )base.color[0] > maxJoint ) ? maxJoint : ( int )base.color[0];
				idJointMat::Mul( accum, joints[idx0], ( float )base.color2[0] * ( 1.0f / 255.0f ) );
			}
			else
			{
				memset( &accum, 0, sizeof( accum ) );
			}

			if( base.color2[1] != 0 )
			{
				const int idx1 = ( validateZeroWeight && ( int )base.color[1] > maxJoint ) ? maxJoint : ( int )base.color[1];
				idJointMat::Mad( accum, joints[idx1], ( float )base.color2[1] * ( 1.0f / 255.0f ) );
			}
			if( base.color2[2] != 0 )
			{
				const int idx2 = ( validateZeroWeight && ( int )base.color[2] > maxJoint ) ? maxJoint : ( int )base.color[2];
				idJointMat::Mad( accum, joints[idx2], ( float )base.color2[2] * ( 1.0f / 255.0f ) );
			}
			if( base.color2[3] != 0 )
			{
				const int idx3 = ( validateZeroWeight && ( int )base.color[3] > maxJoint ) ? maxJoint : ( int )base.color[3];
				idJointMat::Mad( accum, joints[idx3], ( float )base.color2[3] * ( 1.0f / 255.0f ) );
			}

			accum.Transform( pos, base.xyz );
		}

		outPositions[i] = pos;

		if constexpr( ComputeBounds )
		{
			if( !std::isfinite( pos.x ) || !std::isfinite( pos.y ) || !std::isfinite( pos.z ) )
			{
				allFinite = false;
			}
			if( pos.x < minX ) { minX = pos.x; }
			if( pos.x > maxX ) { maxX = pos.x; }
			if( pos.y < minY ) { minY = pos.y; }
			if( pos.y > maxY ) { maxY = pos.y; }
			if( pos.z < minZ ) { minZ = pos.z; }
			if( pos.z > maxZ ) { maxZ = pos.z; }
		}
	}

	if constexpr( ComputeBounds )
	{
		if( allFinite && minX <= maxX && minY <= maxY && minZ <= maxZ )
		{
			( *outBounds )[0].Set( minX, minY, minZ );
			( *outBounds )[1].Set( maxX, maxY, maxZ );
		}
		else
		{
			outBounds->Clear();
		}
	}
}

ID_INLINE_EXTERN void Scalar_SkinDrawVertPositions( idVec3* outPositions, const idDrawVert* baseVerts, int numVerts,
													const idJointMat* joints, int numJoints, bool validateZeroWeight,
													idBounds* outBounds = NULL )
{
	if( outPositions == NULL || baseVerts == NULL || joints == NULL || numVerts <= 0 || numJoints <= 0 )
	{
		if( outBounds != NULL )
		{
			outBounds->Clear();
		}
		return;
	}

	if( outBounds != NULL )
	{
		Scalar_SkinDrawVertPositions_Impl<true>( outPositions, baseVerts, numVerts, joints, numJoints, validateZeroWeight, outBounds );
	}
	else
	{
		Scalar_SkinDrawVertPositions_Impl<false>( outPositions, baseVerts, numVerts, joints, numJoints, validateZeroWeight, NULL );
	}
}

#if defined(USE_INTRINSICS_SSE)
/*
====================
SSE_SkinDrawVertPositions

WP-CQ3: SSE2 position-only skinning with empty-count guard, safe 12-byte stores,
single-bone fast path, safe zero-weight / active-joint bounds validation, and
optional in-register exact AABB accumulation.
====================
*/
template<bool ComputeBounds>
ID_INLINE void SSE_SkinDrawVertPositions_Impl( idVec3* outPositions, const idDrawVert* baseVerts, int numVerts,
											   const idJointMat* joints, int numJoints, bool validateZeroWeight,
											   idBounds* outBounds )
{
	const int maxJoint = numJoints - 1;
	const __m128 zeroF = _mm_setzero_ps();
	__m128 minVec = zeroF;
	__m128 maxVec = zeroF;
	__m128 badBits = zeroF;
	if constexpr( ComputeBounds )
	{
		minVec = _mm_set1_ps( FLT_MAX );
		maxVec = _mm_set1_ps( -FLT_MAX );
	}
	else
	{
		( void )minVec;
		( void )maxVec;
		( void )badBits;
		( void )outBounds;
	}

	for( int i = 0; i < numVerts; i++ )
	{
		const idDrawVert& base = baseVerts[i];

		__m128 matX;
		__m128 matY;
		__m128 matZ;

		if( base.color2[0] == 255 && base.color2[1] == 0 && base.color2[2] == 0 && base.color2[3] == 0 )
		{
			const int idx0 = ( validateZeroWeight && ( int )base.color[0] > maxJoint ) ? maxJoint : ( int )base.color[0];
			const float* m0 = joints[idx0].ToFloatPtr();
			matX = _mm_loadu_ps( m0 + 0 * 4 );
			matY = _mm_loadu_ps( m0 + 1 * 4 );
			matZ = _mm_loadu_ps( m0 + 2 * 4 );
		}
		else
		{
			unsigned int packedWeights = 0;
			memcpy( &packedWeights, base.color2, sizeof( packedWeights ) );
			__m128i weights_b = _mm_cvtsi32_si128( ( int )packedWeights );
			__m128i weights_s = _mm_unpacklo_epi8( weights_b, vector_int_zero );
			__m128i weights_i = _mm_unpacklo_epi16( weights_s, vector_int_zero );
			__m128 weights = _mm_mul_ps( _mm_cvtepi32_ps( weights_i ), vector_float_1_over_255 );

			if( base.color2[0] != 0 )
			{
				const int idx0 = ( validateZeroWeight && ( int )base.color[0] > maxJoint ) ? maxJoint : ( int )base.color[0];
				const float* m0 = joints[idx0].ToFloatPtr();
				__m128 w0 = _mm_splat_ps( weights, 0 );
				matX = _mm_mul_ps( _mm_loadu_ps( m0 + 0 * 4 ), w0 );
				matY = _mm_mul_ps( _mm_loadu_ps( m0 + 1 * 4 ), w0 );
				matZ = _mm_mul_ps( _mm_loadu_ps( m0 + 2 * 4 ), w0 );
			}
			else
			{
				matX = zeroF;
				matY = zeroF;
				matZ = zeroF;
			}

			if( base.color2[1] != 0 )
			{
				const int idx1 = ( validateZeroWeight && ( int )base.color[1] > maxJoint ) ? maxJoint : ( int )base.color[1];
				const float* m1 = joints[idx1].ToFloatPtr();
				__m128 w1 = _mm_splat_ps( weights, 1 );
				matX = _mm_madd_ps( _mm_loadu_ps( m1 + 0 * 4 ), w1, matX );
				matY = _mm_madd_ps( _mm_loadu_ps( m1 + 1 * 4 ), w1, matY );
				matZ = _mm_madd_ps( _mm_loadu_ps( m1 + 2 * 4 ), w1, matZ );
			}
			if( base.color2[2] != 0 )
			{
				const int idx2 = ( validateZeroWeight && ( int )base.color[2] > maxJoint ) ? maxJoint : ( int )base.color[2];
				const float* m2 = joints[idx2].ToFloatPtr();
				__m128 w2 = _mm_splat_ps( weights, 2 );
				matX = _mm_madd_ps( _mm_loadu_ps( m2 + 0 * 4 ), w2, matX );
				matY = _mm_madd_ps( _mm_loadu_ps( m2 + 1 * 4 ), w2, matY );
				matZ = _mm_madd_ps( _mm_loadu_ps( m2 + 2 * 4 ), w2, matZ );
			}
			if( base.color2[3] != 0 )
			{
				const int idx3 = ( validateZeroWeight && ( int )base.color[3] > maxJoint ) ? maxJoint : ( int )base.color[3];
				const float* m3 = joints[idx3].ToFloatPtr();
				__m128 w3 = _mm_splat_ps( weights, 3 );
				matX = _mm_madd_ps( _mm_loadu_ps( m3 + 0 * 4 ), w3, matX );
				matY = _mm_madd_ps( _mm_loadu_ps( m3 + 1 * 4 ), w3, matY );
				matZ = _mm_madd_ps( _mm_loadu_ps( m3 + 2 * 4 ), w3, matZ );
			}
		}

		// sizeof(idDrawVert) == 32 and xyz is at offset 0, so loading 16 bytes stays strictly inside base.
		__m128 v = _mm_loadu_ps( base.xyz.ToFloatPtr() );
		v = _mm_and_ps( v, vector_float_mask_clear_last );
		v = _mm_or_ps( v, vector_float_last_one );

		__m128 t0 = _mm_mul_ps( matX, v );
		__m128 t1 = _mm_mul_ps( matY, v );
		__m128 t2 = _mm_mul_ps( matZ, v );
		__m128 t3 = zeroF;

		__m128 s0 = _mm_unpacklo_ps( t0, t2 );	// x0, z0, x1, z1
		__m128 s1 = _mm_unpackhi_ps( t0, t2 );	// x2, z2, x3, z3
		__m128 s2 = _mm_unpacklo_ps( t1, t3 );	// y0,  0, y1,  0
		__m128 s3 = _mm_unpackhi_ps( t1, t3 );	// y2,  0, y3,  0

		__m128 r0 = _mm_unpacklo_ps( s0, s2 );	// x0, y0, z0,  0
		__m128 r1 = _mm_unpackhi_ps( s0, s2 );	// x1, y1, z1,  0
		__m128 r2 = _mm_unpacklo_ps( s1, s3 );	// x2, y2, z2,  0
		__m128 r3 = _mm_unpackhi_ps( s1, s3 );	// x3, y3, z3,  0

		r0 = _mm_add_ps( _mm_add_ps( _mm_add_ps( r0, r1 ), r2 ), r3 );

		if constexpr( ComputeBounds )
		{
			minVec = _mm_min_ps( minVec, r0 );
			maxVec = _mm_max_ps( maxVec, r0 );
			badBits = _mm_or_ps( badBits, _mm_sub_ps( r0, r0 ) );
		}

		// Exact 12-byte store (never writes past outPositions[i].z)
		outPositions[i].x = _mm_cvtss_f32( r0 );
		outPositions[i].y = _mm_cvtss_f32( _mm_shuffle_ps( r0, r0, _MM_SHUFFLE( 1, 1, 1, 1 ) ) );
		outPositions[i].z = _mm_cvtss_f32( _mm_movehl_ps( r0, r0 ) );
	}

	if constexpr( ComputeBounds )
	{
		const __m128 badXyz = _mm_and_ps( badBits, vector_float_mask_clear_last );
		const bool allFinite = ( _mm_movemask_ps( _mm_cmpord_ps( badXyz, badXyz ) ) == 0xF );
		const float minX = _mm_cvtss_f32( minVec );
		const float minY = _mm_cvtss_f32( _mm_shuffle_ps( minVec, minVec, _MM_SHUFFLE( 1, 1, 1, 1 ) ) );
		const float minZ = _mm_cvtss_f32( _mm_movehl_ps( minVec, minVec ) );
		const float maxX = _mm_cvtss_f32( maxVec );
		const float maxY = _mm_cvtss_f32( _mm_shuffle_ps( maxVec, maxVec, _MM_SHUFFLE( 1, 1, 1, 1 ) ) );
		const float maxZ = _mm_cvtss_f32( _mm_movehl_ps( maxVec, maxVec ) );
		if( allFinite && std::isfinite( minX ) && std::isfinite( minY ) && std::isfinite( minZ ) &&
			std::isfinite( maxX ) && std::isfinite( maxY ) && std::isfinite( maxZ ) &&
			minX <= maxX && minY <= maxY && minZ <= maxZ )
		{
			( *outBounds )[0].Set( minX, minY, minZ );
			( *outBounds )[1].Set( maxX, maxY, maxZ );
		}
		else
		{
			outBounds->Clear();
		}
	}
}

ID_INLINE_EXTERN void SSE_SkinDrawVertPositions( idVec3* outPositions, const idDrawVert* baseVerts, int numVerts,
												 const idJointMat* joints, int numJoints, bool validateZeroWeight,
												 idBounds* outBounds = NULL )
{
	if( outPositions == NULL || baseVerts == NULL || joints == NULL || numVerts <= 0 || numJoints <= 0 )
	{
		if( outBounds != NULL )
		{
			outBounds->Clear();
		}
		return;
	}

	if( outBounds != NULL )
	{
		SSE_SkinDrawVertPositions_Impl<true>( outPositions, baseVerts, numVerts, joints, numJoints, validateZeroWeight, outBounds );
	}
	else
	{
		SSE_SkinDrawVertPositions_Impl<false>( outPositions, baseVerts, numVerts, joints, numJoints, validateZeroWeight, NULL );
	}
}
#endif

ID_INLINE_EXTERN void SkinDrawVertPositions( idVec3* outPositions, const idDrawVert* baseVerts, int numVerts,
											 const idJointMat* joints, int numJoints, bool useSIMD, bool validateZeroWeight,
											 idBounds* outBounds = NULL )
{
#if defined(USE_INTRINSICS_SSE)
	if( useSIMD )
	{
		SSE_SkinDrawVertPositions( outPositions, baseVerts, numVerts, joints, numJoints, validateZeroWeight, outBounds );
		return;
	}
#else
	( void )useSIMD;
#endif
	Scalar_SkinDrawVertPositions( outPositions, baseVerts, numVerts, joints, numJoints, validateZeroWeight, outBounds );
}

/*
====================
SkinDrawVertsAndTangents

Full CPU vertex skinning (xyz, normal, tangent) plus full metadata copy (st, normal[3],
tangent[3], color, color2) in a single pass with 1-bone fast path, zero-weight lane skip,
joint-index clamping, and optional exact posed AABB + IEEE finiteness validation.
====================
*/
#if defined(USE_INTRINSICS_SSE)
template<bool ComputeBounds>
ID_INLINE bool SSE_SkinDrawVertsAndTangents_Impl( idDrawVert* targetVerts, int numVerts, const idDrawVert* baseVerts,
												  const idJointMat* joints, int numJoints, idBounds* outExactBounds )
{
	const int maxJoint = numJoints - 1;
	const __m128 zeroF			= _mm_setzero_ps();
	const __m128 vecOne			= _mm_set1_ps( 1.0f );
	const __m128 vecNegOne		= _mm_set1_ps( -1.0f );
	const __m128 vecHalf		= _mm_set1_ps( 0.5f );
	const __m128 vec2Over255	= _mm_set1_ps( 2.0f / 255.0f );
	const __m128 vec255Over2	= _mm_set1_ps( 255.0f / 2.0f );
	const __m128 vecSmallest	= _mm_set1_ps( idMath::FLT_SMALLEST_NON_DENORMAL );
	const __m128 vecInfinitum	= _mm_set1_ps( idMath::INFINITUM );

	__m128 minVec = zeroF;
	__m128 maxVec = zeroF;
	__m128 badBits = zeroF;
	if constexpr( ComputeBounds )
	{
		minVec = _mm_set1_ps( FLT_MAX );
		maxVec = _mm_set1_ps( -FLT_MAX );
	}
	else
	{
		( void )minVec;
		( void )maxVec;
		( void )badBits;
		( void )outExactBounds;
	}

	for( int i = 0; i < numVerts; i++ )
	{
		const idDrawVert& base = baseVerts[i];

		const halfFloat_t st0 = base.st[0];
		const halfFloat_t st1 = base.st[1];
		unsigned int packedNorm = 0;
		unsigned int packedTang = 0;
		unsigned int packedColor = 0;
		unsigned int packedColor2 = 0;
		memcpy( &packedNorm, base.normal, sizeof( packedNorm ) );
		memcpy( &packedTang, base.tangent, sizeof( packedTang ) );
		memcpy( &packedColor, base.color, sizeof( packedColor ) );
		memcpy( &packedColor2, base.color2, sizeof( packedColor2 ) );

		__m128 matX;
		__m128 matY;
		__m128 matZ;

		if( base.color2[0] == 255 && base.color2[1] == 0 && base.color2[2] == 0 && base.color2[3] == 0 )
		{
			const int idx0 = ( ( int )base.color[0] > maxJoint ) ? maxJoint : ( int )base.color[0];
			const float* m0 = joints[idx0].ToFloatPtr();
			matX = _mm_loadu_ps( m0 + 0 * 4 );
			matY = _mm_loadu_ps( m0 + 1 * 4 );
			matZ = _mm_loadu_ps( m0 + 2 * 4 );
		}
		else
		{
			__m128i weights_b = _mm_cvtsi32_si128( ( int )packedColor2 );
			__m128i weights_s = _mm_unpacklo_epi8( weights_b, vector_int_zero );
			__m128i weights_i = _mm_unpacklo_epi16( weights_s, vector_int_zero );
			__m128 weights = _mm_mul_ps( _mm_cvtepi32_ps( weights_i ), vector_float_1_over_255 );

			if( base.color2[0] != 0 )
			{
				const int idx0 = ( ( int )base.color[0] > maxJoint ) ? maxJoint : ( int )base.color[0];
				const float* m0 = joints[idx0].ToFloatPtr();
				__m128 w0 = _mm_splat_ps( weights, 0 );
				matX = _mm_mul_ps( _mm_loadu_ps( m0 + 0 * 4 ), w0 );
				matY = _mm_mul_ps( _mm_loadu_ps( m0 + 1 * 4 ), w0 );
				matZ = _mm_mul_ps( _mm_loadu_ps( m0 + 2 * 4 ), w0 );
			}
			else
			{
				matX = zeroF;
				matY = zeroF;
				matZ = zeroF;
			}

			if( base.color2[1] != 0 )
			{
				const int idx1 = ( ( int )base.color[1] > maxJoint ) ? maxJoint : ( int )base.color[1];
				const float* m1 = joints[idx1].ToFloatPtr();
				__m128 w1 = _mm_splat_ps( weights, 1 );
				matX = _mm_madd_ps( _mm_loadu_ps( m1 + 0 * 4 ), w1, matX );
				matY = _mm_madd_ps( _mm_loadu_ps( m1 + 1 * 4 ), w1, matY );
				matZ = _mm_madd_ps( _mm_loadu_ps( m1 + 2 * 4 ), w1, matZ );
			}
			if( base.color2[2] != 0 )
			{
				const int idx2 = ( ( int )base.color[2] > maxJoint ) ? maxJoint : ( int )base.color[2];
				const float* m2 = joints[idx2].ToFloatPtr();
				__m128 w2 = _mm_splat_ps( weights, 2 );
				matX = _mm_madd_ps( _mm_loadu_ps( m2 + 0 * 4 ), w2, matX );
				matY = _mm_madd_ps( _mm_loadu_ps( m2 + 1 * 4 ), w2, matY );
				matZ = _mm_madd_ps( _mm_loadu_ps( m2 + 2 * 4 ), w2, matZ );
			}
			if( base.color2[3] != 0 )
			{
				const int idx3 = ( ( int )base.color[3] > maxJoint ) ? maxJoint : ( int )base.color[3];
				const float* m3 = joints[idx3].ToFloatPtr();
				__m128 w3 = _mm_splat_ps( weights, 3 );
				matX = _mm_madd_ps( _mm_loadu_ps( m3 + 0 * 4 ), w3, matX );
				matY = _mm_madd_ps( _mm_loadu_ps( m3 + 1 * 4 ), w3, matY );
				matZ = _mm_madd_ps( _mm_loadu_ps( m3 + 2 * 4 ), w3, matZ );
			}
		}

		__m128 col0 = matX;
		__m128 col1 = matY;
		__m128 col2 = matZ;
		__m128 col3 = zeroF;
		_MM_TRANSPOSE4_PS( col0, col1, col2, col3 );

		// sizeof(idDrawVert) == 32 and xyz is at offset 0, so loading 16 bytes stays strictly inside base.
		const __m128 v = _mm_loadu_ps( base.xyz.ToFloatPtr() );
		__m128 r0 = _mm_mul_ps( col0, _mm_splat_ps( v, 0 ) );
		r0 = _mm_add_ps( r0, _mm_mul_ps( col1, _mm_splat_ps( v, 1 ) ) );
		r0 = _mm_add_ps( r0, _mm_mul_ps( col2, _mm_splat_ps( v, 2 ) ) );
		r0 = _mm_add_ps( r0, col3 );

		if constexpr( ComputeBounds )
		{
			minVec = _mm_min_ps( minVec, r0 );
			maxVec = _mm_max_ps( maxVec, r0 );
			badBits = _mm_or_ps( badBits, _mm_sub_ps( r0, r0 ) );
		}

		// Unpack and normalize base normal and tangent (matching idDrawVert::GetNormal / GetTangent)
		const __m128i nb = _mm_cvtsi32_si128( ( int )packedNorm );
		const __m128i tb = _mm_cvtsi32_si128( ( int )packedTang );
		const __m128i ni = _mm_unpacklo_epi16( _mm_unpacklo_epi8( nb, vector_int_zero ), vector_int_zero );
		const __m128i ti = _mm_unpacklo_epi16( _mm_unpacklo_epi8( tb, vector_int_zero ), vector_int_zero );
		__m128 n = _mm_add_ps( _mm_mul_ps( _mm_cvtepi32_ps( ni ), vec2Over255 ), vecNegOne );
		__m128 t = _mm_add_ps( _mm_mul_ps( _mm_cvtepi32_ps( ti ), vec2Over255 ), vecNegOne );

		const __m128 nSq = _mm_mul_ps( n, n );
		const __m128 nLenSq = _mm_add_ss( _mm_add_ss( nSq, _mm_shuffle_ps( nSq, nSq, _MM_SHUFFLE( 1, 1, 1, 1 ) ) ), _mm_movehl_ps( nSq, nSq ) );
		const __m128 tSq = _mm_mul_ps( t, t );
		const __m128 tLenSq = _mm_add_ss( _mm_add_ss( tSq, _mm_shuffle_ps( tSq, tSq, _MM_SHUFFLE( 1, 1, 1, 1 ) ) ), _mm_movehl_ps( tSq, tSq ) );

		const __m128 lenSq2 = _mm_movelh_ps( _mm_unpacklo_ps( nLenSq, tLenSq ), vecOne );
		const __m128 valid2 = _mm_cmpgt_ps( lenSq2, vecSmallest );
		const __m128 safeLenSq2 = _mm_sel_ps( vecOne, lenSq2, valid2 );
		const __m128 invLen2 = _mm_sel_ps( vecInfinitum, _mm_sqrt_ps( _mm_div_ps( vecOne, safeLenSq2 ) ), valid2 );

		n = _mm_mul_ps( n, _mm_splat_ps( invLen2, 0 ) );
		t = _mm_mul_ps( t, _mm_splat_ps( invLen2, 1 ) );

		__m128 nOut = _mm_mul_ps( col0, _mm_splat_ps( n, 0 ) );
		nOut = _mm_add_ps( nOut, _mm_mul_ps( col1, _mm_splat_ps( n, 1 ) ) );
		nOut = _mm_add_ps( nOut, _mm_mul_ps( col2, _mm_splat_ps( n, 2 ) ) );

		__m128 tOut = _mm_mul_ps( col0, _mm_splat_ps( t, 0 ) );
		tOut = _mm_add_ps( tOut, _mm_mul_ps( col1, _mm_splat_ps( t, 1 ) ) );
		tOut = _mm_add_ps( tOut, _mm_mul_ps( col2, _mm_splat_ps( t, 2 ) ) );

		const __m128 nScaled = _mm_madd_ps( _mm_add_ps( nOut, vecOne ), vec255Over2, vecHalf );
		const __m128 tScaled = _mm_madd_ps( _mm_add_ps( tOut, vecOne ), vec255Over2, vecHalf );
		const __m128i ntShort = _mm_packs_epi32( _mm_cvtps_epi32( nScaled ), _mm_cvtps_epi32( tScaled ) );
		const __m128i ntChar = _mm_packus_epi16( ntShort, ntShort );

		const unsigned int outNorm = ( ( unsigned int )_mm_cvtsi128_si32( ntChar ) & 0x00FFFFFFu ) | ( packedNorm & 0xFF000000u );
		const unsigned int outTang = ( ( unsigned int )_mm_cvtsi128_si32( _mm_srli_si128( ntChar, 4 ) ) & 0x00FFFFFFu ) | ( packedTang & 0xFF000000u );

		idDrawVert& dst = targetVerts[i];
		dst.xyz.x = _mm_cvtss_f32( r0 );
		dst.xyz.y = _mm_cvtss_f32( _mm_shuffle_ps( r0, r0, _MM_SHUFFLE( 1, 1, 1, 1 ) ) );
		dst.xyz.z = _mm_cvtss_f32( _mm_movehl_ps( r0, r0 ) );
		dst.st[0] = st0;
		dst.st[1] = st1;
		memcpy( dst.normal, &outNorm, sizeof( dst.normal ) );
		memcpy( dst.tangent, &outTang, sizeof( dst.tangent ) );
		memcpy( dst.color, &packedColor, sizeof( dst.color ) );
		memcpy( dst.color2, &packedColor2, sizeof( dst.color2 ) );
	}

	if constexpr( ComputeBounds )
	{
		const __m128 badXyz = _mm_and_ps( badBits, vector_float_mask_clear_last );
		const bool allFinite = ( _mm_movemask_ps( _mm_cmpord_ps( badXyz, badXyz ) ) == 0xF );
		const float minX = _mm_cvtss_f32( minVec );
		const float minY = _mm_cvtss_f32( _mm_shuffle_ps( minVec, minVec, _MM_SHUFFLE( 1, 1, 1, 1 ) ) );
		const float minZ = _mm_cvtss_f32( _mm_movehl_ps( minVec, minVec ) );
		const float maxX = _mm_cvtss_f32( maxVec );
		const float maxY = _mm_cvtss_f32( _mm_shuffle_ps( maxVec, maxVec, _MM_SHUFFLE( 1, 1, 1, 1 ) ) );
		const float maxZ = _mm_cvtss_f32( _mm_movehl_ps( maxVec, maxVec ) );
		if( allFinite && std::isfinite( minX ) && std::isfinite( minY ) && std::isfinite( minZ ) &&
			std::isfinite( maxX ) && std::isfinite( maxY ) && std::isfinite( maxZ ) &&
			minX <= maxX && minY <= maxY && minZ <= maxZ )
		{
			( *outExactBounds )[0].Set( minX, minY, minZ );
			( *outExactBounds )[1].Set( maxX, maxY, maxZ );
			return true;
		}
		outExactBounds->Clear();
		return false;
	}
	return true;
}
#else
template<bool ComputeBounds>
ID_INLINE bool Scalar_SkinDrawVertsAndTangents_Impl( idDrawVert* targetVerts, int numVerts, const idDrawVert* baseVerts,
													 const idJointMat* joints, int numJoints, idBounds* outExactBounds )
{
	const int maxJoint = numJoints - 1;
	float minX = FLT_MAX, minY = FLT_MAX, minZ = FLT_MAX;
	float maxX = -FLT_MAX, maxY = -FLT_MAX, maxZ = -FLT_MAX;
	bool allFinite = true;
	if constexpr( !ComputeBounds )
	{
		( void )minX; ( void )minY; ( void )minZ;
		( void )maxX; ( void )maxY; ( void )maxZ;
		( void )allFinite;
		( void )outExactBounds;
	}

	for( int i = 0; i < numVerts; i++ )
	{
		const idDrawVert& base = baseVerts[i];
		const idVec3 nIn = base.GetNormal();
		const idVec3 tIn = base.GetTangent();
		const halfFloat_t st0 = base.st[0];
		const halfFloat_t st1 = base.st[1];
		const byte norm3 = base.normal[3];
		const byte tang3 = base.tangent[3];
		byte c0[4];
		byte c2[4];
		memcpy( c0, base.color, sizeof( c0 ) );
		memcpy( c2, base.color2, sizeof( c2 ) );

		idVec3 pos;
		idVec3 nOut;
		idVec3 tOut;

		if( base.color2[0] == 255 && base.color2[1] == 0 && base.color2[2] == 0 && base.color2[3] == 0 )
		{
			const int idx0 = ( ( int )base.color[0] > maxJoint ) ? maxJoint : ( int )base.color[0];
			const idJointMat& jm = joints[idx0];
			jm.Transform( pos, base.xyz );
			jm.Rotate( nOut, nIn );
			jm.Rotate( tOut, tIn );
		}
		else
		{
			idJointMat accum;
			if( base.color2[0] != 0 )
			{
				const int idx0 = ( ( int )base.color[0] > maxJoint ) ? maxJoint : ( int )base.color[0];
				idJointMat::Mul( accum, joints[idx0], ( float )base.color2[0] * ( 1.0f / 255.0f ) );
			}
			else
			{
				memset( &accum, 0, sizeof( accum ) );
			}

			if( base.color2[1] != 0 )
			{
				const int idx1 = ( ( int )base.color[1] > maxJoint ) ? maxJoint : ( int )base.color[1];
				idJointMat::Mad( accum, joints[idx1], ( float )base.color2[1] * ( 1.0f / 255.0f ) );
			}
			if( base.color2[2] != 0 )
			{
				const int idx2 = ( ( int )base.color[2] > maxJoint ) ? maxJoint : ( int )base.color[2];
				idJointMat::Mad( accum, joints[idx2], ( float )base.color2[2] * ( 1.0f / 255.0f ) );
			}
			if( base.color2[3] != 0 )
			{
				const int idx3 = ( ( int )base.color[3] > maxJoint ) ? maxJoint : ( int )base.color[3];
				idJointMat::Mad( accum, joints[idx3], ( float )base.color2[3] * ( 1.0f / 255.0f ) );
			}

			accum.Transform( pos, base.xyz );
			accum.Rotate( nOut, nIn );
			accum.Rotate( tOut, tIn );
		}

		idDrawVert& dst = targetVerts[i];
		dst.xyz = pos;
		dst.st[0] = st0;
		dst.st[1] = st1;
		dst.SetNormal( nOut );
		dst.normal[3] = norm3;
		dst.SetTangent( tOut );
		dst.tangent[3] = tang3;
		memcpy( dst.color, c0, sizeof( dst.color ) );
		memcpy( dst.color2, c2, sizeof( dst.color2 ) );

		if constexpr( ComputeBounds )
		{
			if( !std::isfinite( pos.x ) || !std::isfinite( pos.y ) || !std::isfinite( pos.z ) )
			{
				allFinite = false;
			}
			if( pos.x < minX ) { minX = pos.x; }
			if( pos.x > maxX ) { maxX = pos.x; }
			if( pos.y < minY ) { minY = pos.y; }
			if( pos.y > maxY ) { maxY = pos.y; }
			if( pos.z < minZ ) { minZ = pos.z; }
			if( pos.z > maxZ ) { maxZ = pos.z; }
		}
	}

	if constexpr( ComputeBounds )
	{
		if( allFinite && minX <= maxX && minY <= maxY && minZ <= maxZ )
		{
			( *outExactBounds )[0].Set( minX, minY, minZ );
			( *outExactBounds )[1].Set( maxX, maxY, maxZ );
			return true;
		}
		outExactBounds->Clear();
		return false;
	}
	return true;
}
#endif

ID_INLINE_EXTERN bool SkinDrawVertsAndTangents( idDrawVert* targetVerts, int numVerts, const idDrawVert* baseVerts,
												const idJointMat* joints, int numJoints, idBounds* outExactBounds = NULL )
{
	if( numVerts <= 0 || targetVerts == NULL || baseVerts == NULL || joints == NULL || numJoints <= 0 )
	{
		if( outExactBounds != NULL )
		{
			outExactBounds->Clear();
		}
		return ( outExactBounds == NULL );
	}

#if defined(USE_INTRINSICS_SSE)
	if( outExactBounds != NULL )
	{
		return SSE_SkinDrawVertsAndTangents_Impl<true>( targetVerts, numVerts, baseVerts, joints, numJoints, outExactBounds );
	}
	return SSE_SkinDrawVertsAndTangents_Impl<false>( targetVerts, numVerts, baseVerts, joints, numJoints, NULL );
#else
	if( outExactBounds != NULL )
	{
		return Scalar_SkinDrawVertsAndTangents_Impl<true>( targetVerts, numVerts, baseVerts, joints, numJoints, outExactBounds );
	}
	return Scalar_SkinDrawVertsAndTangents_Impl<false>( targetVerts, numVerts, baseVerts, joints, numJoints, NULL );
#endif
}

#endif /* !__DRAWVERT_INTRINSICS_H__ */
