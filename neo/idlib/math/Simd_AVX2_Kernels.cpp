/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012 Robert Beckebans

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

/*
	Contract 9.3: Isolated header-free non-FMA AVX2 joint math kernels.
	NEVER include precompiled.h or any engine/idlib header here.
	Every kernel matches idSIMD_Generic and idSIMD_SSE bit-for-bit (0 other bits in simdTest):
	  - exact same operation order, rounding, sign/hemisphere/NaN handling
	  - pure non-FMA mul + add (NEVER _mm256_fmadd_ps, never rsqrt/rcp estimates)
	  - unaligned loads/stores (_mm256_loadu_ps / _mm256_storeu_ps)
	  - _mm256_zeroupper() before returning to baseline-ISA code
	  - tail joints are handled via idSIMD_SSE in Simd_AVX2.cpp (or in-kernel 128-bit VEX tail for MultiplyJoints)
*/

#if defined( _MSC_VER )
	#pragma float_control( precise, on )
	#pragma fp_contract( off )
#endif

#include <stdint.h>
#include <stddef.h>

#include "Simd_AVX2_Kernels.h"

#if defined( USE_INTRINSICS_SSE ) && ( defined( __x86_64__ ) || defined( _M_X64 ) || defined( __i386__ ) || defined( _M_IX86 ) )

#if !defined( __AVX2__ )
#error "Simd_AVX2_Kernels.cpp must be compiled with -mavx2 (GCC/Clang) or /arch:AVX2 (MSVC)"
#endif

#include <immintrin.h>

static const float kPi       = 3.14159265358979323846f;
static const float kHalfPi   = 0.5f * kPi;
static const float kInfinitum = 1e30f;

// Pure non-FMA multiply-add helpers (separate mul + add, bit-exact with Generic and SSE2)
static inline __m128 Madd128( const __m128 a, const __m128 b, const __m128 c )
{
	return _mm_add_ps( _mm_mul_ps( a, b ), c );
}

static inline __m256 Madd256( const __m256 a, const __m256 b, const __m256 c )
{
	return _mm256_add_ps( _mm256_mul_ps( a, b ), c );
}

static inline __m256 Nmsub256( const __m256 a, const __m256 b, const __m256 c )
{
	return _mm256_sub_ps( c, _mm256_mul_ps( a, b ) );
}

static inline __m256 SelectPS256( const __m256 a, const __m256 b, const __m256 mask )
{
	return _mm256_blendv_ps( a, b, mask );
}

// In-lane 4x4 transpose across both 128-bit lanes simultaneously (zero cross-lane shuffles)
static inline void Transpose4x8( __m256& r0, __m256& r1, __m256& r2, __m256& r3 )
{
	const __m256 t0 = _mm256_unpacklo_ps( r0, r1 );
	const __m256 t1 = _mm256_unpackhi_ps( r0, r1 );
	const __m256 t2 = _mm256_unpacklo_ps( r2, r3 );
	const __m256 t3 = _mm256_unpackhi_ps( r2, r3 );
	r0 = _mm256_shuffle_ps( t0, t2, _MM_SHUFFLE( 1, 0, 1, 0 ) );
	r1 = _mm256_shuffle_ps( t0, t2, _MM_SHUFFLE( 3, 2, 3, 2 ) );
	r2 = _mm256_shuffle_ps( t1, t3, _MM_SHUFFLE( 1, 0, 1, 0 ) );
	r3 = _mm256_shuffle_ps( t1, t3, _MM_SHUFFLE( 3, 2, 3, 2 ) );
}

/*
============
SimdAVX2_BlendJoints

Processes multiples of 8 joints (numJoints & ~7). Caller delegates tail to idSIMD_SSE::BlendJoints.
============
*/
void SimdAVX2_BlendJoints( float* joints, const float* blendJoints, float lerp, const int* index, int numJoints )
{
	if( numJoints <= 0 )
	{
		return;
	}

	if( lerp <= 0.0f )
	{
		for( int i = 0; i < numJoints; i++ )
		{
			joints[( ptrdiff_t )index[i] * 8 + 7] = 0.0f;
		}
		return;
	}

	if( lerp >= 1.0f )
	{
		const __m256 keep7 = _mm256_castsi256_ps( _mm256_set_epi32( 0, -1, -1, -1, -1, -1, -1, -1 ) );
		for( int i = 0; i < numJoints; i++ )
		{
			const ptrdiff_t off = ( ptrdiff_t )index[i] * 8;
			const __m256 b = _mm256_loadu_ps( blendJoints + off );
			_mm256_storeu_ps( joints + off, _mm256_and_ps( b, keep7 ) );
		}
		_mm256_zeroupper();
		return;
	}

	if( numJoints < 8 )
	{
		return;
	}

	const __m256 vone      = _mm256_set1_ps( 1.0f );
	const __m256 vzero     = _mm256_setzero_ps();
	const __m256 vsign_bit = _mm256_set1_ps( -0.0f );
	const __m256 vtiny     = _mm256_set1_ps( 1e-10f );
	const __m256 vnear     = _mm256_set1_ps( 1e-6f );
	const __m256 vhalf_pi  = _mm256_set1_ps( kHalfPi );
	const __m256 vkeep_xyz = _mm256_castsi256_ps( _mm256_set_epi32( 0, -1, -1, -1, 0, -1, -1, -1 ) );

	const __m256 vsin_c0   = _mm256_set1_ps( -2.39e-08f );
	const __m256 vsin_c1   = _mm256_set1_ps( 2.7526e-06f );
	const __m256 vsin_c2   = _mm256_set1_ps( -1.98409e-04f );
	const __m256 vsin_c3   = _mm256_set1_ps( 8.3333315e-03f );
	const __m256 vsin_c4   = _mm256_set1_ps( -1.666666664e-01f );

	const __m256 vatan_c0  = _mm256_set1_ps( 0.0028662257f );
	const __m256 vatan_c1  = _mm256_set1_ps( -0.0161657367f );
	const __m256 vatan_c2  = _mm256_set1_ps( 0.0429096138f );
	const __m256 vatan_c3  = _mm256_set1_ps( -0.0752896400f );
	const __m256 vatan_c4  = _mm256_set1_ps( 0.1065626393f );
	const __m256 vatan_c5  = _mm256_set1_ps( -0.1420889944f );
	const __m256 vatan_c6  = _mm256_set1_ps( 0.1999355085f );
	const __m256 vatan_c7  = _mm256_set1_ps( -0.3333314528f );

	const __m256 vlerp      = _mm256_set1_ps( lerp );
	const __m256 vfrontlerp = _mm256_set1_ps( 1.0f - lerp );

	for( int i = 0; i <= numJoints - 8; i += 8 )
	{
		const ptrdiff_t o0 = ( ptrdiff_t )index[i + 0] * 8;
		const ptrdiff_t o1 = ( ptrdiff_t )index[i + 1] * 8;
		const ptrdiff_t o2 = ( ptrdiff_t )index[i + 2] * 8;
		const ptrdiff_t o3 = ( ptrdiff_t )index[i + 3] * 8;
		const ptrdiff_t o4 = ( ptrdiff_t )index[i + 4] * 8;
		const ptrdiff_t o5 = ( ptrdiff_t )index[i + 5] * 8;
		const ptrdiff_t o6 = ( ptrdiff_t )index[i + 6] * 8;
		const ptrdiff_t o7 = ( ptrdiff_t )index[i + 7] * 8;

		// Load 8 full 32-byte joint records [q | t] each
		const __m256 jv0 = _mm256_loadu_ps( joints + o0 );
		const __m256 jv1 = _mm256_loadu_ps( joints + o1 );
		const __m256 jv2 = _mm256_loadu_ps( joints + o2 );
		const __m256 jv3 = _mm256_loadu_ps( joints + o3 );
		const __m256 jv4 = _mm256_loadu_ps( joints + o4 );
		const __m256 jv5 = _mm256_loadu_ps( joints + o5 );
		const __m256 jv6 = _mm256_loadu_ps( joints + o6 );
		const __m256 jv7 = _mm256_loadu_ps( joints + o7 );

		const __m256 bv0 = _mm256_loadu_ps( blendJoints + o0 );
		const __m256 bv1 = _mm256_loadu_ps( blendJoints + o1 );
		const __m256 bv2 = _mm256_loadu_ps( blendJoints + o2 );
		const __m256 bv3 = _mm256_loadu_ps( blendJoints + o3 );
		const __m256 bv4 = _mm256_loadu_ps( blendJoints + o4 );
		const __m256 bv5 = _mm256_loadu_ps( blendJoints + o5 );
		const __m256 bv6 = _mm256_loadu_ps( blendJoints + o6 );
		const __m256 bv7 = _mm256_loadu_ps( blendJoints + o7 );

		// Translations: 4 paired [t_k | t_{k+4}] vectors, clearing w to +0.0f
		__m256 jt0 = _mm256_permute2f128_ps( jv0, jv4, 0x31 );
		__m256 jt1 = _mm256_permute2f128_ps( jv1, jv5, 0x31 );
		__m256 jt2 = _mm256_permute2f128_ps( jv2, jv6, 0x31 );
		__m256 jt3 = _mm256_permute2f128_ps( jv3, jv7, 0x31 );

		const __m256 bt0 = _mm256_permute2f128_ps( bv0, bv4, 0x31 );
		const __m256 bt1 = _mm256_permute2f128_ps( bv1, bv5, 0x31 );
		const __m256 bt2 = _mm256_permute2f128_ps( bv2, bv6, 0x31 );
		const __m256 bt3 = _mm256_permute2f128_ps( bv3, bv7, 0x31 );

		jt0 = _mm256_and_ps( Madd256( vlerp, _mm256_sub_ps( bt0, jt0 ), jt0 ), vkeep_xyz );
		jt1 = _mm256_and_ps( Madd256( vlerp, _mm256_sub_ps( bt1, jt1 ), jt1 ), vkeep_xyz );
		jt2 = _mm256_and_ps( Madd256( vlerp, _mm256_sub_ps( bt2, jt2 ), jt2 ), vkeep_xyz );
		jt3 = _mm256_and_ps( Madd256( vlerp, _mm256_sub_ps( bt3, jt3 ), jt3 ), vkeep_xyz );

		// Quaternions: pack [q_k | q_{k+4}] and transpose into 8-wide vertical SoA
		__m256 jqx = _mm256_permute2f128_ps( jv0, jv4, 0x20 );
		__m256 jqy = _mm256_permute2f128_ps( jv1, jv5, 0x20 );
		__m256 jqz = _mm256_permute2f128_ps( jv2, jv6, 0x20 );
		__m256 jqw = _mm256_permute2f128_ps( jv3, jv7, 0x20 );
		Transpose4x8( jqx, jqy, jqz, jqw );

		__m256 bqx = _mm256_permute2f128_ps( bv0, bv4, 0x20 );
		__m256 bqy = _mm256_permute2f128_ps( bv1, bv5, 0x20 );
		__m256 bqz = _mm256_permute2f128_ps( bv2, bv6, 0x20 );
		__m256 bqw = _mm256_permute2f128_ps( bv3, bv7, 0x20 );
		Transpose4x8( bqx, bqy, bqz, bqw );

		// Equal quaternions are copied directly
		const __m256 equal = _mm256_and_ps(
			_mm256_and_ps( _mm256_cmp_ps( jqx, bqx, _CMP_EQ_OQ ), _mm256_cmp_ps( jqy, bqy, _CMP_EQ_OQ ) ),
			_mm256_and_ps( _mm256_cmp_ps( jqz, bqz, _CMP_EQ_OQ ), _mm256_cmp_ps( jqw, bqw, _CMP_EQ_OQ ) ) );

		__m256 cosom = _mm256_mul_ps( jqx, bqx );
		cosom = Madd256( jqy, bqy, cosom );
		cosom = Madd256( jqz, bqz, cosom );
		cosom = Madd256( jqw, bqw, cosom );

		const __m256 sign = _mm256_and_ps( _mm256_cmp_ps( cosom, vzero, _CMP_LT_OQ ), vsign_bit );
		cosom = _mm256_xor_ps( cosom, sign );

		const __m256 far8 = _mm256_cmp_ps( _mm256_sub_ps( vone, cosom ), vnear, _CMP_GT_OQ );
		const __m256 ss = _mm256_max_ps( Nmsub256( cosom, cosom, vone ), vtiny );
		const __m256 sinom = _mm256_sqrt_ps( _mm256_div_ps( vone, ss ) );

		// omega = ATan16( y, cosom ), both non-negative
		const __m256 y = _mm256_mul_ps( ss, sinom );
		const __m256 steep = _mm256_cmp_ps( y, cosom, _CMP_GT_OQ );
		const __m256 a = _mm256_div_ps( _mm256_min_ps( y, cosom ), _mm256_max_ps( y, cosom ) );
		const __m256 as = _mm256_mul_ps( a, a );
		__m256 omega = Madd256( vatan_c0, as, vatan_c1 );
		omega = Madd256( omega, as, vatan_c2 );
		omega = Madd256( omega, as, vatan_c3 );
		omega = Madd256( omega, as, vatan_c4 );
		omega = Madd256( omega, as, vatan_c5 );
		omega = Madd256( omega, as, vatan_c6 );
		omega = Madd256( omega, as, vatan_c7 );
		omega = Madd256( omega, as, vone );
		omega = _mm256_mul_ps( omega, a );
		omega = SelectPS256( omega, _mm256_sub_ps( vhalf_pi, omega ), steep );

		// Sin16 of both parts of omega (omega <= HALF_PI, so no wrapping needed)
		const __m256 angle0 = _mm256_mul_ps( vfrontlerp, omega );
		const __m256 angle1 = _mm256_mul_ps( vlerp, omega );
		const __m256 s0 = _mm256_mul_ps( angle0, angle0 );
		const __m256 s1 = _mm256_mul_ps( angle1, angle1 );
		__m256 sin0 = Madd256( vsin_c0, s0, vsin_c1 );
		__m256 sin1 = Madd256( vsin_c0, s1, vsin_c1 );
		sin0 = Madd256( sin0, s0, vsin_c2 );
		sin1 = Madd256( sin1, s1, vsin_c2 );
		sin0 = Madd256( sin0, s0, vsin_c3 );
		sin1 = Madd256( sin1, s1, vsin_c3 );
		sin0 = Madd256( sin0, s0, vsin_c4 );
		sin1 = Madd256( sin1, s1, vsin_c4 );
		sin0 = Madd256( sin0, s0, vone );
		sin1 = Madd256( sin1, s1, vone );
		sin0 = _mm256_mul_ps( angle0, sin0 );
		sin1 = _mm256_mul_ps( angle1, sin1 );

		const __m256 scale0 = SelectPS256( vfrontlerp, _mm256_mul_ps( sin0, sinom ), far8 );
		const __m256 scale1 = _mm256_xor_ps( SelectPS256( vlerp, _mm256_mul_ps( sin1, sinom ), far8 ), sign );

		jqx = SelectPS256( _mm256_add_ps( _mm256_mul_ps( scale0, jqx ), _mm256_mul_ps( scale1, bqx ) ), bqx, equal );
		jqy = SelectPS256( _mm256_add_ps( _mm256_mul_ps( scale0, jqy ), _mm256_mul_ps( scale1, bqy ) ), bqy, equal );
		jqz = SelectPS256( _mm256_add_ps( _mm256_mul_ps( scale0, jqz ), _mm256_mul_ps( scale1, bqz ) ), bqz, equal );
		jqw = SelectPS256( _mm256_add_ps( _mm256_mul_ps( scale0, jqw ), _mm256_mul_ps( scale1, bqw ) ), bqw, equal );

		// Transpose back to [q_k | q_{k+4}] and re-combine with [t_k | t_{k+4}] for 8 32-byte stores
		Transpose4x8( jqx, jqy, jqz, jqw );

		_mm256_storeu_ps( joints + o0, _mm256_permute2f128_ps( jqx, jt0, 0x20 ) );
		_mm256_storeu_ps( joints + o1, _mm256_permute2f128_ps( jqy, jt1, 0x20 ) );
		_mm256_storeu_ps( joints + o2, _mm256_permute2f128_ps( jqz, jt2, 0x20 ) );
		_mm256_storeu_ps( joints + o3, _mm256_permute2f128_ps( jqw, jt3, 0x20 ) );
		_mm256_storeu_ps( joints + o4, _mm256_permute2f128_ps( jqx, jt0, 0x31 ) );
		_mm256_storeu_ps( joints + o5, _mm256_permute2f128_ps( jqy, jt1, 0x31 ) );
		_mm256_storeu_ps( joints + o6, _mm256_permute2f128_ps( jqz, jt2, 0x31 ) );
		_mm256_storeu_ps( joints + o7, _mm256_permute2f128_ps( jqw, jt3, 0x31 ) );
	}

	_mm256_zeroupper();
}

/*
============
SimdAVX2_ConvertJointQuatsToJointMats

Processes multiples of 8 joints (numJoints & ~7). Caller delegates tail to idSIMD_SSE::ConvertJointQuatsToJointMats.
============
*/
void SimdAVX2_ConvertJointQuatsToJointMats( float* jointMats, const float* jointQuats, int numJoints )
{
	if( numJoints < 8 )
	{
		return;
	}

	const __m256 vone = _mm256_set1_ps( 1.0f );

	for( int i = 0; i <= numJoints - 8; i += 8 )
	{
		const float* q = jointQuats + ( ptrdiff_t )i * 8;
		float* m = jointMats + ( ptrdiff_t )i * 12;

		const __m256 jq0 = _mm256_loadu_ps( q + 0 * 8 );
		const __m256 jq1 = _mm256_loadu_ps( q + 1 * 8 );
		const __m256 jq2 = _mm256_loadu_ps( q + 2 * 8 );
		const __m256 jq3 = _mm256_loadu_ps( q + 3 * 8 );
		const __m256 jq4 = _mm256_loadu_ps( q + 4 * 8 );
		const __m256 jq5 = _mm256_loadu_ps( q + 5 * 8 );
		const __m256 jq6 = _mm256_loadu_ps( q + 6 * 8 );
		const __m256 jq7 = _mm256_loadu_ps( q + 7 * 8 );

		__m256 x = _mm256_permute2f128_ps( jq0, jq4, 0x20 );
		__m256 y = _mm256_permute2f128_ps( jq1, jq5, 0x20 );
		__m256 z = _mm256_permute2f128_ps( jq2, jq6, 0x20 );
		__m256 w = _mm256_permute2f128_ps( jq3, jq7, 0x20 );
		Transpose4x8( x, y, z, w );

		__m256 tx = _mm256_permute2f128_ps( jq0, jq4, 0x31 );
		__m256 ty = _mm256_permute2f128_ps( jq1, jq5, 0x31 );
		__m256 tz = _mm256_permute2f128_ps( jq2, jq6, 0x31 );
		__m256 tw = _mm256_permute2f128_ps( jq3, jq7, 0x31 );
		Transpose4x8( tx, ty, tz, tw );

		const __m256 x2 = _mm256_add_ps( x, x );
		const __m256 y2 = _mm256_add_ps( y, y );
		const __m256 z2 = _mm256_add_ps( z, z );

		const __m256 xx = _mm256_mul_ps( x, x2 );
		const __m256 xy = _mm256_mul_ps( x, y2 );
		const __m256 xz = _mm256_mul_ps( x, z2 );

		const __m256 yy = _mm256_mul_ps( y, y2 );
		const __m256 yz = _mm256_mul_ps( y, z2 );
		const __m256 zz = _mm256_mul_ps( z, z2 );

		const __m256 wx = _mm256_mul_ps( w, x2 );
		const __m256 wy = _mm256_mul_ps( w, y2 );
		const __m256 wz = _mm256_mul_ps( w, z2 );

		__m256 a0 = _mm256_sub_ps( vone, _mm256_add_ps( yy, zz ) );
		__m256 a1 = _mm256_add_ps( xy, wz );
		__m256 a2 = _mm256_sub_ps( xz, wy );
		__m256 a3 = tx;
		Transpose4x8( a0, a1, a2, a3 );

		__m256 b0 = _mm256_sub_ps( xy, wz );
		__m256 b1 = _mm256_sub_ps( vone, _mm256_add_ps( xx, zz ) );
		__m256 b2 = _mm256_add_ps( yz, wx );
		__m256 b3 = ty;
		Transpose4x8( b0, b1, b2, b3 );

		__m256 c0 = _mm256_add_ps( xz, wy );
		__m256 c1 = _mm256_sub_ps( yz, wx );
		__m256 c2 = _mm256_sub_ps( vone, _mm256_add_ps( xx, yy ) );
		__m256 c3 = tz;
		Transpose4x8( c0, c1, c2, c3 );

		// 12 contiguous 32-byte stores covering all 8 matrices (96 floats = 384 bytes)
		_mm256_storeu_ps( m +  0, _mm256_permute2f128_ps( a0, b0, 0x20 ) );
		_mm256_storeu_ps( m +  8, _mm256_permute2f128_ps( c0, a1, 0x20 ) );
		_mm256_storeu_ps( m + 16, _mm256_permute2f128_ps( b1, c1, 0x20 ) );
		_mm256_storeu_ps( m + 24, _mm256_permute2f128_ps( a2, b2, 0x20 ) );
		_mm256_storeu_ps( m + 32, _mm256_permute2f128_ps( c2, a3, 0x20 ) );
		_mm256_storeu_ps( m + 40, _mm256_permute2f128_ps( b3, c3, 0x20 ) );

		_mm256_storeu_ps( m + 48, _mm256_permute2f128_ps( a0, b0, 0x31 ) );
		_mm256_storeu_ps( m + 56, _mm256_permute2f128_ps( c0, a1, 0x31 ) );
		_mm256_storeu_ps( m + 64, _mm256_permute2f128_ps( b1, c1, 0x31 ) );
		_mm256_storeu_ps( m + 72, _mm256_permute2f128_ps( a2, b2, 0x31 ) );
		_mm256_storeu_ps( m + 80, _mm256_permute2f128_ps( c2, a3, 0x31 ) );
		_mm256_storeu_ps( m + 88, _mm256_permute2f128_ps( b3, c3, 0x31 ) );
	}

	_mm256_zeroupper();
}

/*
============
SimdAVX2_ConvertJointMatsToJointQuats

Processes multiples of 8 joints (numJoints & ~7). Caller delegates tail to idSIMD_SSE::ConvertJointMatsToJointQuats.
============
*/
void SimdAVX2_ConvertJointMatsToJointQuats( float* jointQuats, const float* jointMats, int numJoints )
{
	if( numJoints < 8 )
	{
		return;
	}

	const __m256 vzero      = _mm256_setzero_ps();
	const __m256 vone       = _mm256_set1_ps( 1.0f );
	const __m256 vhalf      = _mm256_set1_ps( 0.5f );
	const __m256 vsmallest  = _mm256_castsi256_ps( _mm256_set1_epi32( 0x00800000 ) );
	const __m256 vinfinitum = _mm256_set1_ps( kInfinitum );

	for( int i = 0; i <= numJoints - 8; i += 8 )
	{
		const float* m = jointMats + ( ptrdiff_t )i * 12;
		float* q = jointQuats + ( ptrdiff_t )i * 8;

		// 12 contiguous 32-byte loads covering 8 matrices (96 floats)
		const __m256 v0 = _mm256_loadu_ps( m +  0 );
		const __m256 v1 = _mm256_loadu_ps( m +  8 );
		const __m256 v2 = _mm256_loadu_ps( m + 16 );
		const __m256 v3 = _mm256_loadu_ps( m + 24 );
		const __m256 v4 = _mm256_loadu_ps( m + 32 );
		const __m256 v5 = _mm256_loadu_ps( m + 40 );

		const __m256 w0 = _mm256_loadu_ps( m + 48 );
		const __m256 w1 = _mm256_loadu_ps( m + 56 );
		const __m256 w2 = _mm256_loadu_ps( m + 64 );
		const __m256 w3 = _mm256_loadu_ps( m + 72 );
		const __m256 w4 = _mm256_loadu_ps( m + 80 );
		const __m256 w5 = _mm256_loadu_ps( m + 88 );

		__m256 m00 = _mm256_permute2f128_ps( v0, w0, 0x20 );
		__m256 m01 = _mm256_permute2f128_ps( v1, w1, 0x31 );
		__m256 m02 = _mm256_permute2f128_ps( v3, w3, 0x20 );
		__m256 m03 = _mm256_permute2f128_ps( v4, w4, 0x31 );
		Transpose4x8( m00, m01, m02, m03 );

		__m256 m10 = _mm256_permute2f128_ps( v0, w0, 0x31 );
		__m256 m11 = _mm256_permute2f128_ps( v2, w2, 0x20 );
		__m256 m12 = _mm256_permute2f128_ps( v3, w3, 0x31 );
		__m256 m13 = _mm256_permute2f128_ps( v5, w5, 0x20 );
		Transpose4x8( m10, m11, m12, m13 );

		__m256 m20 = _mm256_permute2f128_ps( v1, w1, 0x20 );
		__m256 m21 = _mm256_permute2f128_ps( v2, w2, 0x31 );
		__m256 m22 = _mm256_permute2f128_ps( v4, w4, 0x20 );
		__m256 m23 = _mm256_permute2f128_ps( v5, w5, 0x31 );
		Transpose4x8( m20, m21, m22, m23 );

		const __m256 trace = _mm256_add_ps( _mm256_add_ps( m00, m11 ), m22 );
		const __m256 larger1 = _mm256_cmp_ps( m11, m00, _CMP_GT_OQ );
		const __m256 larger2 = _mm256_cmp_ps( m22, SelectPS256( m00, m11, larger1 ), _CMP_GT_OQ );
		const __m256 useW = _mm256_cmp_ps( trace, vzero, _CMP_GT_OQ );
		const __m256 useZ = _mm256_andnot_ps( useW, larger2 );
		const __m256 useY = _mm256_andnot_ps( _mm256_or_ps( useW, larger2 ), larger1 );
		const __m256 notX = _mm256_or_ps( _mm256_or_ps( useW, useZ ), useY );

		__m256 t = _mm256_sub_ps( m00, _mm256_add_ps( m11, m22 ) );
		t = SelectPS256( t, _mm256_sub_ps( m11, _mm256_add_ps( m22, m00 ) ), useY );
		t = SelectPS256( t, _mm256_sub_ps( m22, _mm256_add_ps( m00, m11 ) ), useZ );
		t = _mm256_add_ps( SelectPS256( t, trace, useW ), vone );

		__m256 s = _mm256_sqrt_ps( _mm256_div_ps( vone, t ) );
		s = SelectPS256( vinfinitum, s, _mm256_cmp_ps( t, vsmallest, _CMP_GT_OQ ) );
		s = _mm256_mul_ps( s, vhalf );

		const __m256 dx  = _mm256_sub_ps( m12, m21 );
		const __m256 dy  = _mm256_sub_ps( m20, m02 );
		const __m256 dz  = _mm256_sub_ps( m01, m10 );
		const __m256 sxy = _mm256_add_ps( m01, m10 );
		const __m256 sxz = _mm256_add_ps( m02, m20 );
		const __m256 syz = _mm256_add_ps( m12, m21 );

		__m256 x = SelectPS256( t, SelectPS256( SelectPS256( sxy, sxz, useZ ), dx, useW ), notX );
		__m256 y = SelectPS256( SelectPS256( SelectPS256( sxy, t, useY ), syz, useZ ), dy, useW );
		__m256 z = SelectPS256( SelectPS256( SelectPS256( sxz, syz, useY ), t, useZ ), dz, useW );
		__m256 w = SelectPS256( SelectPS256( SelectPS256( dx, dy, useY ), dz, useZ ), t, useW );

		x = _mm256_mul_ps( x, s );
		y = _mm256_mul_ps( y, s );
		z = _mm256_mul_ps( z, s );
		w = _mm256_mul_ps( w, s );
		Transpose4x8( x, y, z, w );

		__m256 tw = vzero;
		Transpose4x8( m03, m13, m23, tw );

		_mm256_storeu_ps( q + 0 * 8, _mm256_permute2f128_ps( x, m03, 0x20 ) );
		_mm256_storeu_ps( q + 1 * 8, _mm256_permute2f128_ps( y, m13, 0x20 ) );
		_mm256_storeu_ps( q + 2 * 8, _mm256_permute2f128_ps( z, m23, 0x20 ) );
		_mm256_storeu_ps( q + 3 * 8, _mm256_permute2f128_ps( w, tw,  0x20 ) );
		_mm256_storeu_ps( q + 4 * 8, _mm256_permute2f128_ps( x, m03, 0x31 ) );
		_mm256_storeu_ps( q + 5 * 8, _mm256_permute2f128_ps( y, m13, 0x31 ) );
		_mm256_storeu_ps( q + 6 * 8, _mm256_permute2f128_ps( z, m23, 0x31 ) );
		_mm256_storeu_ps( q + 7 * 8, _mm256_permute2f128_ps( w, tw,  0x31 ) );
	}

	_mm256_zeroupper();
}

/*
============
SimdAVX2_TransformJoints

O1-2 / Trap 4: single-joint YMM (rows 0..1) + XMM (row 2) kernel with zero cross-lane
shuffles, preserving exact SSE2 -0.0f sign bits on xyz lanes {0,1,2, 4,5,6} and {0,1,2}.
============
*/
void SimdAVX2_TransformJoints( float* jointMats, const int* parents, int firstJoint, int lastJoint )
{
	if( firstJoint > lastJoint )
	{
		return;
	}

	// Trap 4: blend -0.0f into xyz lanes so -0.0f + (-0.0f) stays -0.0f bit-for-bit with SSE2/Generic
	const __m256 nz256 = _mm256_set_ps( 0.0f, -0.0f, -0.0f, -0.0f, 0.0f, -0.0f, -0.0f, -0.0f );
	const __m128 nz128 = _mm_set_ps( 0.0f, -0.0f, -0.0f, -0.0f );

	// Cached matrix of joint 'held'. Nothing is loaded before a valid parent >= 0 is seen
	// (strictly guarding firstJoint == 0 against any read before jointMats).
	__m256 ab = _mm256_setzero_ps();
	__m128 c = _mm_setzero_ps();
	int held = -1;

	for( int joint = firstJoint; joint <= lastJoint; joint++ )
	{
		const int p = parents[joint];
		if( p < 0 )
		{
			continue;
		}

		if( p != held )
		{
			const float* pm = jointMats + ( ptrdiff_t )p * 12;
			ab = _mm256_loadu_ps( pm );
			c = _mm_loadu_ps( pm + 8 );
		}

		float* cm = jointMats + ( ptrdiff_t )joint * 12;
		const __m128 c0_128 = _mm_loadu_ps( cm + 0 );
		const __m128 c1_128 = _mm_loadu_ps( cm + 4 );
		const __m128 c2_128 = _mm_loadu_ps( cm + 8 );
		const __m256 c0 = _mm256_insertf128_ps( _mm256_castps128_ps256( c0_128 ), c0_128, 1 );
		const __m256 c1 = _mm256_insertf128_ps( _mm256_castps128_ps256( c1_128 ), c1_128, 1 );
		const __m256 c2 = _mm256_insertf128_ps( _mm256_castps128_ps256( c2_128 ), c2_128, 1 );

		const __m256 tAB = _mm256_blend_ps( nz256, ab, 0x88 );
		const __m128 tC = _mm_blend_ps( nz128, c, 0x8 );

		__m256 r = _mm256_mul_ps( _mm256_permute_ps( ab, 0x00 ), c0 );
		__m128 s = _mm_mul_ps( _mm_permute_ps( c, 0x00 ), c0_128 );
		r = _mm256_add_ps( _mm256_mul_ps( _mm256_permute_ps( ab, 0x55 ), c1 ), r );
		s = _mm_add_ps( _mm_mul_ps( _mm_permute_ps( c, 0x55 ), c1_128 ), s );
		r = _mm256_add_ps( _mm256_mul_ps( _mm256_permute_ps( ab, 0xAA ), c2 ), r );
		s = _mm_add_ps( _mm_mul_ps( _mm_permute_ps( c, 0xAA ), c2_128 ), s );

		ab = _mm256_add_ps( r, tAB );
		c = _mm_add_ps( s, tC );

		_mm256_storeu_ps( cm, ab );
		_mm_storeu_ps( cm + 8, c );
		held = joint;
	}

	_mm256_zeroupper();
}

/*
============
SimdAVX2_UntransformJoints
============
*/
void SimdAVX2_UntransformJoints( float* jointMats, const int* parents, int firstJoint, int lastJoint )
{
	if( firstJoint > lastJoint )
	{
		return;
	}

	const __m128 mask_keep_last128 = _mm_castsi128_ps( _mm_set_epi32( -1, 0, 0, 0 ) );
	const __m256 mask_keep_last256 = _mm256_castsi256_ps( _mm256_set_epi32( -1, 0, 0, 0, -1, 0, 0, 0 ) );

	for( int joint = lastJoint; joint >= firstJoint; joint-- )
	{
		const int pHi = parents[joint];
		if( pHi < 0 )
		{
			continue;
		}

		// Untransform reads only original model-space parents (parents[j] < j), so loading both
		// parents and both children before storing allows processing two joints in parallel in YMM
		// even when pHi == joint - 1.
		if( joint - 1 >= firstJoint )
		{
			const int pLo = parents[joint - 1];
			if( pLo >= 0 )
			{
				const float* pmLo = jointMats + ( ptrdiff_t )pLo * 12;
				const float* pmHi = jointMats + ( ptrdiff_t )pHi * 12;

				const __m256 pma = _mm256_insertf128_ps( _mm256_castps128_ps256( _mm_loadu_ps( pmLo + 0 ) ), _mm_loadu_ps( pmHi + 0 ), 1 );
				const __m256 pmb = _mm256_insertf128_ps( _mm256_castps128_ps256( _mm_loadu_ps( pmLo + 4 ) ), _mm_loadu_ps( pmHi + 4 ), 1 );
				const __m256 pmc = _mm256_insertf128_ps( _mm256_castps128_ps256( _mm_loadu_ps( pmLo + 8 ) ), _mm_loadu_ps( pmHi + 8 ), 1 );

				float* childLo = jointMats + ( ptrdiff_t )( joint - 1 ) * 12;
				const __m256 cv0 = _mm256_loadu_ps( childLo +  0 );
				const __m256 cv1 = _mm256_loadu_ps( childLo +  8 );
				const __m256 cv2 = _mm256_loadu_ps( childLo + 16 );

				__m256 cma = _mm256_permute2f128_ps( cv0, cv1, 0x30 );
				__m256 cmb = _mm256_permute2f128_ps( cv0, cv2, 0x21 );
				__m256 cmc = _mm256_permute2f128_ps( cv1, cv2, 0x30 );

				const __m256 ta = _mm256_permute_ps( pma, _MM_SHUFFLE( 0, 0, 0, 0 ) );
				const __m256 tb = _mm256_permute_ps( pma, _MM_SHUFFLE( 1, 1, 1, 1 ) );
				const __m256 tc = _mm256_permute_ps( pma, _MM_SHUFFLE( 2, 2, 2, 2 ) );

				const __m256 td = _mm256_permute_ps( pmb, _MM_SHUFFLE( 0, 0, 0, 0 ) );
				const __m256 te = _mm256_permute_ps( pmb, _MM_SHUFFLE( 1, 1, 1, 1 ) );
				const __m256 tf = _mm256_permute_ps( pmb, _MM_SHUFFLE( 2, 2, 2, 2 ) );

				const __m256 tg = _mm256_permute_ps( pmc, _MM_SHUFFLE( 0, 0, 0, 0 ) );
				const __m256 th = _mm256_permute_ps( pmc, _MM_SHUFFLE( 1, 1, 1, 1 ) );
				const __m256 ti = _mm256_permute_ps( pmc, _MM_SHUFFLE( 2, 2, 2, 2 ) );

				cma = _mm256_sub_ps( cma, _mm256_and_ps( pma, mask_keep_last256 ) );
				cmb = _mm256_sub_ps( cmb, _mm256_and_ps( pmb, mask_keep_last256 ) );
				cmc = _mm256_sub_ps( cmc, _mm256_and_ps( pmc, mask_keep_last256 ) );

				__m256 outA = _mm256_mul_ps( ta, cma );
				__m256 outB = _mm256_mul_ps( tb, cma );
				__m256 outC = _mm256_mul_ps( tc, cma );

				outA = Madd256( td, cmb, outA );
				outB = Madd256( te, cmb, outB );
				outC = Madd256( tf, cmb, outC );

				outA = Madd256( tg, cmc, outA );
				outB = Madd256( th, cmc, outB );
				outC = Madd256( ti, cmc, outC );

				_mm256_storeu_ps( childLo +  0, _mm256_permute2f128_ps( outA, outB, 0x20 ) );
				_mm256_storeu_ps( childLo +  8, _mm256_permute2f128_ps( outC, outA, 0x30 ) );
				_mm256_storeu_ps( childLo + 16, _mm256_permute2f128_ps( outB, outC, 0x31 ) );

				joint--;
				continue;
			}
		}

		// Single-joint 128-bit VEX AVX path
		const float* parentMatrix = jointMats + ( ptrdiff_t )pHi * 12;
		float* childMatrix = jointMats + ( ptrdiff_t )joint * 12;

		const __m128 pma = _mm_loadu_ps( parentMatrix + 0 );
		const __m128 pmb = _mm_loadu_ps( parentMatrix + 4 );
		const __m128 pmc = _mm_loadu_ps( parentMatrix + 8 );

		__m128 cma = _mm_loadu_ps( childMatrix + 0 );
		__m128 cmb = _mm_loadu_ps( childMatrix + 4 );
		__m128 cmc = _mm_loadu_ps( childMatrix + 8 );

		const __m128 ta = _mm_permute_ps( pma, _MM_SHUFFLE( 0, 0, 0, 0 ) );
		const __m128 tb = _mm_permute_ps( pma, _MM_SHUFFLE( 1, 1, 1, 1 ) );
		const __m128 tc = _mm_permute_ps( pma, _MM_SHUFFLE( 2, 2, 2, 2 ) );

		const __m128 td = _mm_permute_ps( pmb, _MM_SHUFFLE( 0, 0, 0, 0 ) );
		const __m128 te = _mm_permute_ps( pmb, _MM_SHUFFLE( 1, 1, 1, 1 ) );
		const __m128 tf = _mm_permute_ps( pmb, _MM_SHUFFLE( 2, 2, 2, 2 ) );

		const __m128 tg = _mm_permute_ps( pmc, _MM_SHUFFLE( 0, 0, 0, 0 ) );
		const __m128 th = _mm_permute_ps( pmc, _MM_SHUFFLE( 1, 1, 1, 1 ) );
		const __m128 ti = _mm_permute_ps( pmc, _MM_SHUFFLE( 2, 2, 2, 2 ) );

		cma = _mm_sub_ps( cma, _mm_and_ps( pma, mask_keep_last128 ) );
		cmb = _mm_sub_ps( cmb, _mm_and_ps( pmb, mask_keep_last128 ) );
		cmc = _mm_sub_ps( cmc, _mm_and_ps( pmc, mask_keep_last128 ) );

		__m128 outA = _mm_mul_ps( ta, cma );
		__m128 outB = _mm_mul_ps( tb, cma );
		__m128 outC = _mm_mul_ps( tc, cma );

		outA = Madd128( td, cmb, outA );
		outB = Madd128( te, cmb, outB );
		outC = Madd128( tf, cmb, outC );

		outA = Madd128( tg, cmc, outA );
		outB = Madd128( th, cmc, outB );
		outC = Madd128( ti, cmc, outC );

		_mm_storeu_ps( childMatrix + 0, outA );
		_mm_storeu_ps( childMatrix + 4, outB );
		_mm_storeu_ps( childMatrix + 8, outC );
	}

	_mm256_zeroupper();
}

/*
============
SimdAVX2_MultiplyJoints

Processes pairs of joints packed into YMM registers (joint i in low 128-bit lane, joint i+1
in high 128-bit lane). Pure non-FMA mul + add matching idJointMat::Multiply association order
((c0 + c1) + c2) + t1 with -0.0f in xyz lanes for 0-differing-bits parity with Generic/SSE2.
Loads all inputs for each pair before storing (aliasing-safe) and handles any odd trailing
joint in 128-bit VEX with zero out-of-bounds reads.
============
*/
void SimdAVX2_MultiplyJoints( float* outJoints, const float* inJoints1, const float* inJoints2, int numJoints )
{
	if( numJoints <= 0 || outJoints == NULL || inJoints1 == NULL || inJoints2 == NULL )
	{
		return;
	}

	const __m256 nz256 = _mm256_set_ps( 0.0f, -0.0f, -0.0f, -0.0f, 0.0f, -0.0f, -0.0f, -0.0f );

	int i = 0;
	for( ; i < numJoints - 1; i += 2 )
	{
		const float* m1 = inJoints1 + ( ptrdiff_t )i * 12;
		const float* m2 = inJoints2 + ( ptrdiff_t )i * 12;
		float* out = outJoints + ( ptrdiff_t )i * 12;

		// Load 24 contiguous floats (2 idJointMat) from each input before any store (aliasing-safe)
		const __m256 u0 = _mm256_loadu_ps( m1 +  0 );
		const __m256 u1 = _mm256_loadu_ps( m1 +  8 );
		const __m256 u2 = _mm256_loadu_ps( m1 + 16 );

		const __m256 v0 = _mm256_loadu_ps( m2 +  0 );
		const __m256 v1 = _mm256_loadu_ps( m2 +  8 );
		const __m256 v2 = _mm256_loadu_ps( m2 + 16 );

		// Pack [ rowR(joint i) | rowR(joint i+1) ]
		const __m256 m1a = _mm256_permute2f128_ps( u0, u1, 0x30 );
		const __m256 m1b = _mm256_permute2f128_ps( u0, u2, 0x21 );
		const __m256 m1c = _mm256_permute2f128_ps( u1, u2, 0x30 );

		const __m256 m2a = _mm256_permute2f128_ps( v0, v1, 0x30 );
		const __m256 m2b = _mm256_permute2f128_ps( v0, v2, 0x21 );
		const __m256 m2c = _mm256_permute2f128_ps( v1, v2, 0x30 );

		__m256 outA = _mm256_mul_ps( _mm256_permute_ps( m1a, 0x00 ), m2a );
		__m256 outB = _mm256_mul_ps( _mm256_permute_ps( m1b, 0x00 ), m2a );
		__m256 outC = _mm256_mul_ps( _mm256_permute_ps( m1c, 0x00 ), m2a );

		outA = Madd256( _mm256_permute_ps( m1a, 0x55 ), m2b, outA );
		outB = Madd256( _mm256_permute_ps( m1b, 0x55 ), m2b, outB );
		outC = Madd256( _mm256_permute_ps( m1c, 0x55 ), m2b, outC );

		outA = Madd256( _mm256_permute_ps( m1a, 0xAA ), m2c, outA );
		outB = Madd256( _mm256_permute_ps( m1b, 0xAA ), m2c, outB );
		outC = Madd256( _mm256_permute_ps( m1c, 0xAA ), m2c, outC );

		const __m256 tA = _mm256_blend_ps( nz256, m1a, 0x88 );
		const __m256 tB = _mm256_blend_ps( nz256, m1b, 0x88 );
		const __m256 tC = _mm256_blend_ps( nz256, m1c, 0x88 );

		outA = _mm256_add_ps( outA, tA );
		outB = _mm256_add_ps( outB, tB );
		outC = _mm256_add_ps( outC, tC );

		_mm256_storeu_ps( out +  0, _mm256_permute2f128_ps( outA, outB, 0x20 ) );
		_mm256_storeu_ps( out +  8, _mm256_permute2f128_ps( outC, outA, 0x30 ) );
		_mm256_storeu_ps( out + 16, _mm256_permute2f128_ps( outB, outC, 0x31 ) );
	}

	if( i < numJoints )
	{
		const __m128 nz128 = _mm_set_ps( 0.0f, -0.0f, -0.0f, -0.0f );
		const float* m1 = inJoints1 + ( ptrdiff_t )i * 12;
		const float* m2 = inJoints2 + ( ptrdiff_t )i * 12;
		float* out = outJoints + ( ptrdiff_t )i * 12;

		const __m128 m1a = _mm_loadu_ps( m1 + 0 );
		const __m128 m1b = _mm_loadu_ps( m1 + 4 );
		const __m128 m1c = _mm_loadu_ps( m1 + 8 );

		const __m128 m2a = _mm_loadu_ps( m2 + 0 );
		const __m128 m2b = _mm_loadu_ps( m2 + 4 );
		const __m128 m2c = _mm_loadu_ps( m2 + 8 );

		__m128 outA = _mm_mul_ps( _mm_permute_ps( m1a, 0x00 ), m2a );
		__m128 outB = _mm_mul_ps( _mm_permute_ps( m1b, 0x00 ), m2a );
		__m128 outC = _mm_mul_ps( _mm_permute_ps( m1c, 0x00 ), m2a );

		outA = Madd128( _mm_permute_ps( m1a, 0x55 ), m2b, outA );
		outB = Madd128( _mm_permute_ps( m1b, 0x55 ), m2b, outB );
		outC = Madd128( _mm_permute_ps( m1c, 0x55 ), m2b, outC );

		outA = Madd128( _mm_permute_ps( m1a, 0xAA ), m2c, outA );
		outB = Madd128( _mm_permute_ps( m1b, 0xAA ), m2c, outB );
		outC = Madd128( _mm_permute_ps( m1c, 0xAA ), m2c, outC );

		outA = _mm_add_ps( outA, _mm_blend_ps( nz128, m1a, 0x8 ) );
		outB = _mm_add_ps( outB, _mm_blend_ps( nz128, m1b, 0x8 ) );
		outC = _mm_add_ps( outC, _mm_blend_ps( nz128, m1c, 0x8 ) );

		_mm_storeu_ps( out + 0, outA );
		_mm_storeu_ps( out + 4, outB );
		_mm_storeu_ps( out + 8, outC );
	}

	_mm256_zeroupper();
}

#endif // USE_INTRINSICS_SSE && x86/x64
