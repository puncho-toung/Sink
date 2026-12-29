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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop
#include "Simd_Generic.h"
#include "Simd_SSE.h"

//===============================================================
//                                                        M
//  SSE implementation of idSIMDProcessor                MrE
//                                                        E
//===============================================================

#if defined(USE_INTRINSICS_SSE)

/*
	Every kernel gives the bits idSIMD_Generic gives, so a saved game, a server and its clients agree on a joint
	whichever one each of them runs: the same operations, in the same order, on four joints at a time.
	_mm_sqrt_ps and _mm_div_ps round as sqrtf and / do. Do not use _mm_rsqrt_ps or _mm_rcp_ps here: they are
	estimates, and Intel's and AMD's differ. The joints left over after the last four go to the Generic kernel.
	"simdTest" checks all of this.
*/

// lanes of b where the mask is set, lanes of a where it is not
static ID_FORCE_INLINE __m128 SelectPS( const __m128 a, const __m128 b, const __m128 mask )
{
	return _mm_or_ps( _mm_andnot_ps( mask, a ), _mm_and_ps( mask, b ) );
}

/*
============
idSIMD_SSE::GetName
============
*/
const char* idSIMD_SSE::GetName() const
{
	return "SSE2";
}

/*
============
idSIMD_SSE::BlendJoints

idQuat::Slerp and idVec3::Lerp on four joints. The joints of one call have to be different ones.
============
*/
void VPCALL idSIMD_SSE::BlendJoints( idJointQuat* joints, const idJointQuat* blendJoints, const float lerp, const int* index, const int numJoints )
{
	int i = 0;

	// at the ends of the range the Generic kernel only copies
	if( lerp > 0.0f && lerp < 1.0f )
	{
		const __m128 vector_float_one		= _mm_set1_ps( 1.0f );
		const __m128 vector_float_zero		= _mm_setzero_ps();
		const __m128 vector_float_sign_bit	= _mm_set1_ps( -0.0f );
		const __m128 vector_float_tiny		= _mm_set1_ps( 1e-10f );
		const __m128 vector_float_near		= _mm_set1_ps( 1e-6f );
		const __m128 vector_float_half_pi	= _mm_set1_ps( idMath::HALF_PI );
		const __m128 vector_float_keep_xyz	= _mm_castsi128_ps( _mm_set_epi32( 0, -1, -1, -1 ) );

		// idMath::Sin16
		const __m128 vector_float_sin_c0	= _mm_set1_ps( -2.39e-08f );
		const __m128 vector_float_sin_c1	= _mm_set1_ps( 2.7526e-06f );
		const __m128 vector_float_sin_c2	= _mm_set1_ps( -1.98409e-04f );
		const __m128 vector_float_sin_c3	= _mm_set1_ps( 8.3333315e-03f );
		const __m128 vector_float_sin_c4	= _mm_set1_ps( -1.666666664e-01f );

		// idMath::ATan16
		const __m128 vector_float_atan_c0	= _mm_set1_ps( 0.0028662257f );
		const __m128 vector_float_atan_c1	= _mm_set1_ps( -0.0161657367f );
		const __m128 vector_float_atan_c2	= _mm_set1_ps( 0.0429096138f );
		const __m128 vector_float_atan_c3	= _mm_set1_ps( -0.0752896400f );
		const __m128 vector_float_atan_c4	= _mm_set1_ps( 0.1065626393f );
		const __m128 vector_float_atan_c5	= _mm_set1_ps( -0.1420889944f );
		const __m128 vector_float_atan_c6	= _mm_set1_ps( 0.1999355085f );
		const __m128 vector_float_atan_c7	= _mm_set1_ps( -0.3333314528f );

		const __m128 vlerp = _mm_set1_ps( lerp );
		const __m128 vfrontlerp = _mm_set1_ps( 1.0f - lerp );

		for( ; i < numJoints - 3; i += 4 )
		{
			float* joint0 = joints[index[i + 0]].ToFloatPtr();
			float* joint1 = joints[index[i + 1]].ToFloatPtr();
			float* joint2 = joints[index[i + 2]].ToFloatPtr();
			float* joint3 = joints[index[i + 3]].ToFloatPtr();

			const float* blend0 = blendJoints[index[i + 0]].ToFloatPtr();
			const float* blend1 = blendJoints[index[i + 1]].ToFloatPtr();
			const float* blend2 = blendJoints[index[i + 2]].ToFloatPtr();
			const float* blend3 = blendJoints[index[i + 3]].ToFloatPtr();

			// translations, and w = 0
			__m128 jt0 = _mm_loadu_ps( joint0 + 4 );
			__m128 jt1 = _mm_loadu_ps( joint1 + 4 );
			__m128 jt2 = _mm_loadu_ps( joint2 + 4 );
			__m128 jt3 = _mm_loadu_ps( joint3 + 4 );

			jt0 = _mm_madd_ps( vlerp, _mm_sub_ps( _mm_loadu_ps( blend0 + 4 ), jt0 ), jt0 );
			jt1 = _mm_madd_ps( vlerp, _mm_sub_ps( _mm_loadu_ps( blend1 + 4 ), jt1 ), jt1 );
			jt2 = _mm_madd_ps( vlerp, _mm_sub_ps( _mm_loadu_ps( blend2 + 4 ), jt2 ), jt2 );
			jt3 = _mm_madd_ps( vlerp, _mm_sub_ps( _mm_loadu_ps( blend3 + 4 ), jt3 ), jt3 );

			_mm_storeu_ps( joint0 + 4, _mm_and_ps( jt0, vector_float_keep_xyz ) );
			_mm_storeu_ps( joint1 + 4, _mm_and_ps( jt1, vector_float_keep_xyz ) );
			_mm_storeu_ps( joint2 + 4, _mm_and_ps( jt2, vector_float_keep_xyz ) );
			_mm_storeu_ps( joint3 + 4, _mm_and_ps( jt3, vector_float_keep_xyz ) );

			// quaternions
			__m128 jqx = _mm_loadu_ps( joint0 );
			__m128 jqy = _mm_loadu_ps( joint1 );
			__m128 jqz = _mm_loadu_ps( joint2 );
			__m128 jqw = _mm_loadu_ps( joint3 );
			_MM_TRANSPOSE4_PS( jqx, jqy, jqz, jqw );

			__m128 bqx = _mm_loadu_ps( blend0 );
			__m128 bqy = _mm_loadu_ps( blend1 );
			__m128 bqz = _mm_loadu_ps( blend2 );
			__m128 bqw = _mm_loadu_ps( blend3 );
			_MM_TRANSPOSE4_PS( bqx, bqy, bqz, bqw );

			// equal quaternions are copied
			const __m128 equal = _mm_and_ps( _mm_and_ps( _mm_cmpeq_ps( jqx, bqx ), _mm_cmpeq_ps( jqy, bqy ) ),
											 _mm_and_ps( _mm_cmpeq_ps( jqz, bqz ), _mm_cmpeq_ps( jqw, bqw ) ) );

			__m128 cosom = _mm_mul_ps( jqx, bqx );
			cosom = _mm_madd_ps( jqy, bqy, cosom );
			cosom = _mm_madd_ps( jqz, bqz, cosom );
			cosom = _mm_madd_ps( jqw, bqw, cosom );

			const __m128 sign = _mm_and_ps( _mm_cmplt_ps( cosom, vector_float_zero ), vector_float_sign_bit );
			cosom = _mm_xor_ps( cosom, sign );

			// lanes far enough apart for an arc; the others take the straight line. The bound on ss only touches
			// lanes that are not far, and keeps the arc they do not use free of NaNs.
			const __m128 far4 = _mm_cmpgt_ps( _mm_sub_ps( vector_float_one, cosom ), vector_float_near );
			const __m128 ss = _mm_max_ps( _mm_nmsub_ps( cosom, cosom, vector_float_one ), vector_float_tiny );
			const __m128 sinom = _mm_sqrt_ps( _mm_div_ps( vector_float_one, ss ) );

			// omega = ATan16( y, cosom ), neither negative: the smaller over the larger, taken from half pi if y is larger
			const __m128 y = _mm_mul_ps( ss, sinom );
			const __m128 steep = _mm_cmpgt_ps( y, cosom );
			const __m128 a = _mm_div_ps( _mm_min_ps( y, cosom ), _mm_max_ps( y, cosom ) );
			const __m128 as = _mm_mul_ps( a, a );
			__m128 omega = _mm_madd_ps( vector_float_atan_c0, as, vector_float_atan_c1 );
			omega = _mm_madd_ps( omega, as, vector_float_atan_c2 );
			omega = _mm_madd_ps( omega, as, vector_float_atan_c3 );
			omega = _mm_madd_ps( omega, as, vector_float_atan_c4 );
			omega = _mm_madd_ps( omega, as, vector_float_atan_c5 );
			omega = _mm_madd_ps( omega, as, vector_float_atan_c6 );
			omega = _mm_madd_ps( omega, as, vector_float_atan_c7 );
			omega = _mm_madd_ps( omega, as, vector_float_one );
			omega = _mm_mul_ps( omega, a );
			omega = SelectPS( omega, _mm_sub_ps( vector_float_half_pi, omega ), steep );

			// Sin16 of both parts of omega; omega is at most half pi, so the angles need no wrapping
			const __m128 angle0 = _mm_mul_ps( vfrontlerp, omega );
			const __m128 angle1 = _mm_mul_ps( vlerp, omega );
			const __m128 s0 = _mm_mul_ps( angle0, angle0 );
			const __m128 s1 = _mm_mul_ps( angle1, angle1 );
			__m128 sin0 = _mm_madd_ps( vector_float_sin_c0, s0, vector_float_sin_c1 );
			__m128 sin1 = _mm_madd_ps( vector_float_sin_c0, s1, vector_float_sin_c1 );
			sin0 = _mm_madd_ps( sin0, s0, vector_float_sin_c2 );
			sin1 = _mm_madd_ps( sin1, s1, vector_float_sin_c2 );
			sin0 = _mm_madd_ps( sin0, s0, vector_float_sin_c3 );
			sin1 = _mm_madd_ps( sin1, s1, vector_float_sin_c3 );
			sin0 = _mm_madd_ps( sin0, s0, vector_float_sin_c4 );
			sin1 = _mm_madd_ps( sin1, s1, vector_float_sin_c4 );
			sin0 = _mm_madd_ps( sin0, s0, vector_float_one );
			sin1 = _mm_madd_ps( sin1, s1, vector_float_one );
			sin0 = _mm_mul_ps( angle0, sin0 );
			sin1 = _mm_mul_ps( angle1, sin1 );

			const __m128 scale0 = SelectPS( vfrontlerp, _mm_mul_ps( sin0, sinom ), far4 );
			const __m128 scale1 = _mm_xor_ps( SelectPS( vlerp, _mm_mul_ps( sin1, sinom ), far4 ), sign );

			jqx = SelectPS( _mm_add_ps( _mm_mul_ps( scale0, jqx ), _mm_mul_ps( scale1, bqx ) ), bqx, equal );
			jqy = SelectPS( _mm_add_ps( _mm_mul_ps( scale0, jqy ), _mm_mul_ps( scale1, bqy ) ), bqy, equal );
			jqz = SelectPS( _mm_add_ps( _mm_mul_ps( scale0, jqz ), _mm_mul_ps( scale1, bqz ) ), bqz, equal );
			jqw = SelectPS( _mm_add_ps( _mm_mul_ps( scale0, jqw ), _mm_mul_ps( scale1, bqw ) ), bqw, equal );

			_MM_TRANSPOSE4_PS( jqx, jqy, jqz, jqw );
			_mm_storeu_ps( joint0, jqx );
			_mm_storeu_ps( joint1, jqy );
			_mm_storeu_ps( joint2, jqz );
			_mm_storeu_ps( joint3, jqw );
		}
	}

	if( i < numJoints )
	{
		idSIMD_Generic::BlendJoints( joints, blendJoints, lerp, index + i, numJoints - i );
	}
}

/*
============
idSIMD_SSE::ConvertJointQuatsToJointMats

idQuat::ToMat3 on four joints
============
*/
void VPCALL idSIMD_SSE::ConvertJointQuatsToJointMats( idJointMat* jointMats, const idJointQuat* jointQuats, const int numJoints )
{
	const __m128 vector_float_one = _mm_set1_ps( 1.0f );

	int i = 0;
	for( ; i < numJoints - 3; i += 4 )
	{
		const float* q = jointQuats[i].ToFloatPtr();
		float* m = jointMats[i].ToFloatPtr();

		__m128 x = _mm_loadu_ps( q + 0 * 8 );
		__m128 y = _mm_loadu_ps( q + 1 * 8 );
		__m128 z = _mm_loadu_ps( q + 2 * 8 );
		__m128 w = _mm_loadu_ps( q + 3 * 8 );
		_MM_TRANSPOSE4_PS( x, y, z, w );

		__m128 tx = _mm_loadu_ps( q + 0 * 8 + 4 );
		__m128 ty = _mm_loadu_ps( q + 1 * 8 + 4 );
		__m128 tz = _mm_loadu_ps( q + 2 * 8 + 4 );
		__m128 tw = _mm_loadu_ps( q + 3 * 8 + 4 );
		_MM_TRANSPOSE4_PS( tx, ty, tz, tw );

		const __m128 x2 = _mm_add_ps( x, x );
		const __m128 y2 = _mm_add_ps( y, y );
		const __m128 z2 = _mm_add_ps( z, z );

		const __m128 xx = _mm_mul_ps( x, x2 );
		const __m128 xy = _mm_mul_ps( x, y2 );
		const __m128 xz = _mm_mul_ps( x, z2 );

		const __m128 yy = _mm_mul_ps( y, y2 );
		const __m128 yz = _mm_mul_ps( y, z2 );
		const __m128 zz = _mm_mul_ps( z, z2 );

		const __m128 wx = _mm_mul_ps( w, x2 );
		const __m128 wy = _mm_mul_ps( w, y2 );
		const __m128 wz = _mm_mul_ps( w, z2 );

		// the three rows of the four matrices: first a component of each, then a joint in each
		__m128 a0 = _mm_sub_ps( vector_float_one, _mm_add_ps( yy, zz ) );
		__m128 a1 = _mm_add_ps( xy, wz );
		__m128 a2 = _mm_sub_ps( xz, wy );
		__m128 a3 = tx;
		_MM_TRANSPOSE4_PS( a0, a1, a2, a3 );

		__m128 b0 = _mm_sub_ps( xy, wz );
		__m128 b1 = _mm_sub_ps( vector_float_one, _mm_add_ps( xx, zz ) );
		__m128 b2 = _mm_add_ps( yz, wx );
		__m128 b3 = ty;
		_MM_TRANSPOSE4_PS( b0, b1, b2, b3 );

		__m128 c0 = _mm_add_ps( xz, wy );
		__m128 c1 = _mm_sub_ps( yz, wx );
		__m128 c2 = _mm_sub_ps( vector_float_one, _mm_add_ps( xx, yy ) );
		__m128 c3 = tz;
		_MM_TRANSPOSE4_PS( c0, c1, c2, c3 );

		_mm_storeu_ps( m + 0 * 12 + 0, a0 );
		_mm_storeu_ps( m + 0 * 12 + 4, b0 );
		_mm_storeu_ps( m + 0 * 12 + 8, c0 );
		_mm_storeu_ps( m + 1 * 12 + 0, a1 );
		_mm_storeu_ps( m + 1 * 12 + 4, b1 );
		_mm_storeu_ps( m + 1 * 12 + 8, c1 );
		_mm_storeu_ps( m + 2 * 12 + 0, a2 );
		_mm_storeu_ps( m + 2 * 12 + 4, b2 );
		_mm_storeu_ps( m + 2 * 12 + 8, c2 );
		_mm_storeu_ps( m + 3 * 12 + 0, a3 );
		_mm_storeu_ps( m + 3 * 12 + 4, b3 );
		_mm_storeu_ps( m + 3 * 12 + 8, c3 );
	}

	if( i < numJoints )
	{
		idSIMD_Generic::ConvertJointQuatsToJointMats( jointMats + i, jointQuats + i, numJoints - i );
	}
}

/*
============
idSIMD_SSE::ConvertJointMatsToJointQuats

idJointMat::ToJointQuat on four joints
============
*/
void VPCALL idSIMD_SSE::ConvertJointMatsToJointQuats( idJointQuat* jointQuats, const idJointMat* jointMats, const int numJoints )
{
	const __m128 vector_float_zero		= _mm_setzero_ps();
	const __m128 vector_float_one		= _mm_set1_ps( 1.0f );
	const __m128 vector_float_half		= _mm_set1_ps( 0.5f );
	const __m128 vector_float_smallest	= _mm_set1_ps( idMath::FLT_SMALLEST_NON_DENORMAL );
	const __m128 vector_float_infinitum	= _mm_set1_ps( idMath::INFINITUM );

	int i = 0;
	for( ; i < numJoints - 3; i += 4 )
	{
		const float* m = jointMats[i].ToFloatPtr();
		float* q = jointQuats[i].ToFloatPtr();

		__m128 m00 = _mm_loadu_ps( m + 0 * 12 + 0 );
		__m128 m01 = _mm_loadu_ps( m + 1 * 12 + 0 );
		__m128 m02 = _mm_loadu_ps( m + 2 * 12 + 0 );
		__m128 m03 = _mm_loadu_ps( m + 3 * 12 + 0 );
		_MM_TRANSPOSE4_PS( m00, m01, m02, m03 );

		__m128 m10 = _mm_loadu_ps( m + 0 * 12 + 4 );
		__m128 m11 = _mm_loadu_ps( m + 1 * 12 + 4 );
		__m128 m12 = _mm_loadu_ps( m + 2 * 12 + 4 );
		__m128 m13 = _mm_loadu_ps( m + 3 * 12 + 4 );
		_MM_TRANSPOSE4_PS( m10, m11, m12, m13 );

		__m128 m20 = _mm_loadu_ps( m + 0 * 12 + 8 );
		__m128 m21 = _mm_loadu_ps( m + 1 * 12 + 8 );
		__m128 m22 = _mm_loadu_ps( m + 2 * 12 + 8 );
		__m128 m23 = _mm_loadu_ps( m + 3 * 12 + 8 );
		_MM_TRANSPOSE4_PS( m20, m21, m22, m23 );

		// which component is worked out from the diagonal: w if the trace is positive, else that of the largest element
		const __m128 trace = _mm_add_ps( _mm_add_ps( m00, m11 ), m22 );
		const __m128 larger1 = _mm_cmpgt_ps( m11, m00 );
		const __m128 larger2 = _mm_cmpgt_ps( m22, SelectPS( m00, m11, larger1 ) );
		const __m128 useW = _mm_cmpgt_ps( trace, vector_float_zero );
		const __m128 useZ = _mm_andnot_ps( useW, larger2 );
		const __m128 useY = _mm_andnot_ps( _mm_or_ps( useW, larger2 ), larger1 );
		const __m128 notX = _mm_or_ps( _mm_or_ps( useW, useZ ), useY );

		__m128 t = _mm_sub_ps( m00, _mm_add_ps( m11, m22 ) );
		t = SelectPS( t, _mm_sub_ps( m11, _mm_add_ps( m22, m00 ) ), useY );
		t = SelectPS( t, _mm_sub_ps( m22, _mm_add_ps( m00, m11 ) ), useZ );
		t = _mm_add_ps( SelectPS( t, trace, useW ), vector_float_one );

		// s = InvSqrt( t ) * 0.5f
		__m128 s = _mm_sqrt_ps( _mm_div_ps( vector_float_one, t ) );
		s = SelectPS( vector_float_infinitum, s, _mm_cmpgt_ps( t, vector_float_smallest ) );
		s = _mm_mul_ps( s, vector_float_half );

		const __m128 dx = _mm_sub_ps( m12, m21 );
		const __m128 dy = _mm_sub_ps( m20, m02 );
		const __m128 dz = _mm_sub_ps( m01, m10 );
		const __m128 sxy = _mm_add_ps( m01, m10 );
		const __m128 sxz = _mm_add_ps( m02, m20 );
		const __m128 syz = _mm_add_ps( m12, m21 );

		__m128 x = SelectPS( t, SelectPS( SelectPS( sxy, sxz, useZ ), dx, useW ), notX );
		__m128 y = SelectPS( SelectPS( SelectPS( sxy, t, useY ), syz, useZ ), dy, useW );
		__m128 z = SelectPS( SelectPS( SelectPS( sxz, syz, useY ), t, useZ ), dz, useW );
		__m128 w = SelectPS( SelectPS( SelectPS( dx, dy, useY ), dz, useZ ), t, useW );

		x = _mm_mul_ps( x, s );
		y = _mm_mul_ps( y, s );
		z = _mm_mul_ps( z, s );
		w = _mm_mul_ps( w, s );
		_MM_TRANSPOSE4_PS( x, y, z, w );

		__m128 tw = vector_float_zero;
		_MM_TRANSPOSE4_PS( m03, m13, m23, tw );

		_mm_storeu_ps( q + 0 * 8 + 0, x );
		_mm_storeu_ps( q + 0 * 8 + 4, m03 );
		_mm_storeu_ps( q + 1 * 8 + 0, y );
		_mm_storeu_ps( q + 1 * 8 + 4, m13 );
		_mm_storeu_ps( q + 2 * 8 + 0, z );
		_mm_storeu_ps( q + 2 * 8 + 4, m23 );
		_mm_storeu_ps( q + 3 * 8 + 0, w );
		_mm_storeu_ps( q + 3 * 8 + 4, tw );
	}

	if( i < numJoints )
	{
		idSIMD_Generic::ConvertJointMatsToJointQuats( jointQuats + i, jointMats + i, numJoints - i );
	}
}

/*
============
idSIMD_SSE::TransformJoints

idJointMat::operator*= with the parent. A joint without a parent stays as it is.
============
*/
void VPCALL idSIMD_SSE::TransformJoints( idJointMat* jointMats, const int* parents, const int firstJoint, const int lastJoint )
{
	const __m128 vector_float_mask_keep_last	= __m128c( _mm_set_epi32( 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000 ) );
	const __m128 vector_float_neg_zero_xyz		= _mm_set_ps( 0.0f, -0.0f, -0.0f, -0.0f );

	// the matrix of joint 'held', often the next joint's parent. Nothing is loaded before the first joint
	// has shown a parent: there is no matrix in front of joint 0.
	__m128 pma = _mm_setzero_ps();
	__m128 pmb = _mm_setzero_ps();
	__m128 pmc = _mm_setzero_ps();
	int held = -1;

	for( int joint = firstJoint; joint <= lastJoint; joint++ )
	{
		assert( parents[joint] < joint );
		const int parent = parents[joint];
		if( parent < 0 )
		{
			continue;
		}

		const float* parentMatrix = jointMats->ToFloatPtr() + ( parent + parent + parent ) * 4;
		float* childMatrix = jointMats->ToFloatPtr() + ( joint + joint + joint ) * 4;

		if( parent != held )
		{
			pma = _mm_loadu_ps( parentMatrix + 0 );
			pmb = _mm_loadu_ps( parentMatrix + 4 );
			pmc = _mm_loadu_ps( parentMatrix + 8 );
		}

		__m128 cma = _mm_loadu_ps( childMatrix + 0 );
		__m128 cmb = _mm_loadu_ps( childMatrix + 4 );
		__m128 cmc = _mm_loadu_ps( childMatrix + 8 );

		__m128 ta = _mm_splat_ps( pma, 0 );
		__m128 tb = _mm_splat_ps( pmb, 0 );
		__m128 tc = _mm_splat_ps( pmc, 0 );

		__m128 td = _mm_splat_ps( pma, 1 );
		__m128 te = _mm_splat_ps( pmb, 1 );
		__m128 tf = _mm_splat_ps( pmc, 1 );

		__m128 tg = _mm_splat_ps( pma, 2 );
		__m128 th = _mm_splat_ps( pmb, 2 );
		__m128 ti = _mm_splat_ps( pmc, 2 );

		// the parent's translation is added last, and -0 to the other three: + 0 would turn a -0 there into 0
		const __m128 ra = _mm_or_ps( _mm_and_ps( pma, vector_float_mask_keep_last ), vector_float_neg_zero_xyz );
		const __m128 rb = _mm_or_ps( _mm_and_ps( pmb, vector_float_mask_keep_last ), vector_float_neg_zero_xyz );
		const __m128 rc = _mm_or_ps( _mm_and_ps( pmc, vector_float_mask_keep_last ), vector_float_neg_zero_xyz );

		pma = _mm_mul_ps( ta, cma );
		pmb = _mm_mul_ps( tb, cma );
		pmc = _mm_mul_ps( tc, cma );

		pma = _mm_madd_ps( td, cmb, pma );
		pmb = _mm_madd_ps( te, cmb, pmb );
		pmc = _mm_madd_ps( tf, cmb, pmc );

		pma = _mm_madd_ps( tg, cmc, pma );
		pmb = _mm_madd_ps( th, cmc, pmb );
		pmc = _mm_madd_ps( ti, cmc, pmc );

		pma = _mm_add_ps( pma, ra );
		pmb = _mm_add_ps( pmb, rb );
		pmc = _mm_add_ps( pmc, rc );

		_mm_storeu_ps( childMatrix + 0, pma );
		_mm_storeu_ps( childMatrix + 4, pmb );
		_mm_storeu_ps( childMatrix + 8, pmc );
		held = joint;
	}
}

/*
============
idSIMD_SSE::UntransformJoints

idJointMat::operator/= with the parent. A joint without a parent stays as it is.
============
*/
void VPCALL idSIMD_SSE::UntransformJoints( idJointMat* jointMats, const int* parents, const int firstJoint, const int lastJoint )
{
	const __m128 vector_float_mask_keep_last	= __m128c( _mm_set_epi32( 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000 ) );

	for( int joint = lastJoint; joint >= firstJoint; joint-- )
	{
		assert( parents[joint] < joint );
		const int parent = parents[joint];
		if( parent < 0 )
		{
			continue;
		}

		const float* parentMatrix = jointMats->ToFloatPtr() + ( parent + parent + parent ) * 4;
		float* childMatrix = jointMats->ToFloatPtr() + ( joint + joint + joint ) * 4;

		__m128 pma = _mm_loadu_ps( parentMatrix + 0 );
		__m128 pmb = _mm_loadu_ps( parentMatrix + 4 );
		__m128 pmc = _mm_loadu_ps( parentMatrix + 8 );

		__m128 cma = _mm_loadu_ps( childMatrix + 0 );
		__m128 cmb = _mm_loadu_ps( childMatrix + 4 );
		__m128 cmc = _mm_loadu_ps( childMatrix + 8 );

		__m128 ta = _mm_splat_ps( pma, 0 );
		__m128 tb = _mm_splat_ps( pma, 1 );
		__m128 tc = _mm_splat_ps( pma, 2 );

		__m128 td = _mm_splat_ps( pmb, 0 );
		__m128 te = _mm_splat_ps( pmb, 1 );
		__m128 tf = _mm_splat_ps( pmb, 2 );

		__m128 tg = _mm_splat_ps( pmc, 0 );
		__m128 th = _mm_splat_ps( pmc, 1 );
		__m128 ti = _mm_splat_ps( pmc, 2 );

		cma = _mm_sub_ps( cma, _mm_and_ps( pma, vector_float_mask_keep_last ) );
		cmb = _mm_sub_ps( cmb, _mm_and_ps( pmb, vector_float_mask_keep_last ) );
		cmc = _mm_sub_ps( cmc, _mm_and_ps( pmc, vector_float_mask_keep_last ) );

		pma = _mm_mul_ps( ta, cma );
		pmb = _mm_mul_ps( tb, cma );
		pmc = _mm_mul_ps( tc, cma );

		pma = _mm_madd_ps( td, cmb, pma );
		pmb = _mm_madd_ps( te, cmb, pmb );
		pmc = _mm_madd_ps( tf, cmb, pmc );

		pma = _mm_madd_ps( tg, cmc, pma );
		pmb = _mm_madd_ps( th, cmc, pmb );
		pmc = _mm_madd_ps( ti, cmc, pmc );

		_mm_storeu_ps( childMatrix + 0, pma );
		_mm_storeu_ps( childMatrix + 4, pmb );
		_mm_storeu_ps( childMatrix + 8, pmc );
	}
}

/*
============
idSIMD_SSE::MultiplyJoints

idJointMat::Multiply on pairs of joints. Loads both pairs before storing for aliasing safety,
adds t1 last with -0.0f in xyz lanes for bit-exact parity with idSIMD_Generic, and delegates
any odd trailing joint to idSIMD_Generic with zero out-of-bounds reads.
============
*/
void VPCALL idSIMD_SSE::MultiplyJoints( idJointMat* outJoints, const idJointMat* inJoints1, const idJointMat* inJoints2, const int numJoints )
{
	if( numJoints <= 0 || outJoints == NULL || inJoints1 == NULL || inJoints2 == NULL )
	{
		return;
	}

	const __m128 vector_float_mask_keep_last	= _mm_castsi128_ps( _mm_set_epi32( -1, 0, 0, 0 ) );
	const __m128 vector_float_neg_zero_xyz		= _mm_set_ps( 0.0f, -0.0f, -0.0f, -0.0f );

	float* outFloats = outJoints->ToFloatPtr();
	const float* inFloats1 = inJoints1->ToFloatPtr();
	const float* inFloats2 = inJoints2->ToFloatPtr();

	int i = 0;
	for( ; i < numJoints - 1; i += 2, inFloats1 += 2 * 12, inFloats2 += 2 * 12, outFloats += 2 * 12 )
	{
		const __m128 m1a0 = _mm_loadu_ps( inFloats1 + 0 * 12 + 0 );
		const __m128 m1b0 = _mm_loadu_ps( inFloats1 + 0 * 12 + 4 );
		const __m128 m1c0 = _mm_loadu_ps( inFloats1 + 0 * 12 + 8 );
		const __m128 m1a1 = _mm_loadu_ps( inFloats1 + 1 * 12 + 0 );
		const __m128 m1b1 = _mm_loadu_ps( inFloats1 + 1 * 12 + 4 );
		const __m128 m1c1 = _mm_loadu_ps( inFloats1 + 1 * 12 + 8 );

		const __m128 m2a0 = _mm_loadu_ps( inFloats2 + 0 * 12 + 0 );
		const __m128 m2b0 = _mm_loadu_ps( inFloats2 + 0 * 12 + 4 );
		const __m128 m2c0 = _mm_loadu_ps( inFloats2 + 0 * 12 + 8 );
		const __m128 m2a1 = _mm_loadu_ps( inFloats2 + 1 * 12 + 0 );
		const __m128 m2b1 = _mm_loadu_ps( inFloats2 + 1 * 12 + 4 );
		const __m128 m2c1 = _mm_loadu_ps( inFloats2 + 1 * 12 + 8 );

		const __m128 tj0 = _mm_or_ps( _mm_and_ps( m1a0, vector_float_mask_keep_last ), vector_float_neg_zero_xyz );
		const __m128 tk0 = _mm_or_ps( _mm_and_ps( m1b0, vector_float_mask_keep_last ), vector_float_neg_zero_xyz );
		const __m128 tl0 = _mm_or_ps( _mm_and_ps( m1c0, vector_float_mask_keep_last ), vector_float_neg_zero_xyz );
		const __m128 tj1 = _mm_or_ps( _mm_and_ps( m1a1, vector_float_mask_keep_last ), vector_float_neg_zero_xyz );
		const __m128 tk1 = _mm_or_ps( _mm_and_ps( m1b1, vector_float_mask_keep_last ), vector_float_neg_zero_xyz );
		const __m128 tl1 = _mm_or_ps( _mm_and_ps( m1c1, vector_float_mask_keep_last ), vector_float_neg_zero_xyz );

		__m128 r0a = _mm_mul_ps( _mm_splat_ps( m1a0, 0 ), m2a0 );
		__m128 r0b = _mm_mul_ps( _mm_splat_ps( m1b0, 0 ), m2a0 );
		__m128 r0c = _mm_mul_ps( _mm_splat_ps( m1c0, 0 ), m2a0 );
		__m128 r1a = _mm_mul_ps( _mm_splat_ps( m1a1, 0 ), m2a1 );
		__m128 r1b = _mm_mul_ps( _mm_splat_ps( m1b1, 0 ), m2a1 );
		__m128 r1c = _mm_mul_ps( _mm_splat_ps( m1c1, 0 ), m2a1 );

		r0a = _mm_madd_ps( _mm_splat_ps( m1a0, 1 ), m2b0, r0a );
		r0b = _mm_madd_ps( _mm_splat_ps( m1b0, 1 ), m2b0, r0b );
		r0c = _mm_madd_ps( _mm_splat_ps( m1c0, 1 ), m2b0, r0c );
		r1a = _mm_madd_ps( _mm_splat_ps( m1a1, 1 ), m2b1, r1a );
		r1b = _mm_madd_ps( _mm_splat_ps( m1b1, 1 ), m2b1, r1b );
		r1c = _mm_madd_ps( _mm_splat_ps( m1c1, 1 ), m2b1, r1c );

		r0a = _mm_madd_ps( _mm_splat_ps( m1a0, 2 ), m2c0, r0a );
		r0b = _mm_madd_ps( _mm_splat_ps( m1b0, 2 ), m2c0, r0b );
		r0c = _mm_madd_ps( _mm_splat_ps( m1c0, 2 ), m2c0, r0c );
		r1a = _mm_madd_ps( _mm_splat_ps( m1a1, 2 ), m2c1, r1a );
		r1b = _mm_madd_ps( _mm_splat_ps( m1b1, 2 ), m2c1, r1b );
		r1c = _mm_madd_ps( _mm_splat_ps( m1c1, 2 ), m2c1, r1c );

		r0a = _mm_add_ps( r0a, tj0 );
		r0b = _mm_add_ps( r0b, tk0 );
		r0c = _mm_add_ps( r0c, tl0 );
		r1a = _mm_add_ps( r1a, tj1 );
		r1b = _mm_add_ps( r1b, tk1 );
		r1c = _mm_add_ps( r1c, tl1 );

		_mm_storeu_ps( outFloats + 0 * 12 + 0, r0a );
		_mm_storeu_ps( outFloats + 0 * 12 + 4, r0b );
		_mm_storeu_ps( outFloats + 0 * 12 + 8, r0c );
		_mm_storeu_ps( outFloats + 1 * 12 + 0, r1a );
		_mm_storeu_ps( outFloats + 1 * 12 + 4, r1b );
		_mm_storeu_ps( outFloats + 1 * 12 + 8, r1c );
	}

	if( i < numJoints )
	{
		idSIMD_Generic::MultiplyJoints( outJoints + i, inJoints1 + i, inJoints2 + i, numJoints - i );
	}
}

#endif // #if defined(USE_INTRINSICS_SSE)

