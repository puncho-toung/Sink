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

#include "precompiled.h"
#pragma hdrstop
#include "Simd_Generic.h"
#include "Simd_SSE.h"
#include "Simd_AVX2.h"
#include "Simd_AVX2_Kernels.h"

//===============================================================
//
//  AVX2 implementation of idSIMDProcessor (baseline-ISA wrapper)
//
//===============================================================

#if defined( ID_SIMD_HAVE_AVX2 )

static_assert( sizeof( idJointQuat ) == 32, "SimdAVX2 kernels assume 8-float idJointQuat layout" );
static_assert( sizeof( idJointMat ) == 48, "SimdAVX2 kernels assume 12-float idJointMat layout" );
static_assert( offsetof( idJointQuat, q ) == 0 && offsetof( idJointQuat, t ) == 16 && offsetof( idJointQuat, w ) == 28,
			   "SimdAVX2 kernels assume idJointQuat = { q[4], t[3], w }" );

/*
============
idSIMD_AVX2::GetName
============
*/
const char* idSIMD_AVX2::GetName() const
{
	return "AVX2";
}

/*
============
idSIMD_AVX2::BlendJoints
============
*/
void VPCALL idSIMD_AVX2::BlendJoints( idJointQuat* joints, const idJointQuat* blendJoints, const float lerp, const int* index, const int numJoints )
{
	if( numJoints <= 0 )
	{
		return;
	}
	const int aligned8 = numJoints & ~7;
	if( aligned8 > 0 )
	{
		SimdAVX2_BlendJoints( joints->ToFloatPtr(), blendJoints->ToFloatPtr(), lerp, index, aligned8 );
	}
	const int tail = numJoints - aligned8;
	if( tail > 0 )
	{
		// Trap 4: indirect index array advances by aligned8; joints and blendJoints are indexed via index[] and must NOT be offset
		idSIMD_SSE::BlendJoints( joints, blendJoints, lerp, index + aligned8, tail );
	}
}

/*
============
idSIMD_AVX2::ConvertJointQuatsToJointMats
============
*/
void VPCALL idSIMD_AVX2::ConvertJointQuatsToJointMats( idJointMat* jointMats, const idJointQuat* jointQuats, const int numJoints )
{
	if( numJoints <= 0 )
	{
		return;
	}
	const int aligned8 = numJoints & ~7;
	if( aligned8 > 0 )
	{
		SimdAVX2_ConvertJointQuatsToJointMats( jointMats->ToFloatPtr(), jointQuats->ToFloatPtr(), aligned8 );
	}
	const int tail = numJoints - aligned8;
	if( tail > 0 )
	{
		idSIMD_SSE::ConvertJointQuatsToJointMats( jointMats + aligned8, jointQuats + aligned8, tail );
	}
}

/*
============
idSIMD_AVX2::ConvertJointMatsToJointQuats
============
*/
void VPCALL idSIMD_AVX2::ConvertJointMatsToJointQuats( idJointQuat* jointQuats, const idJointMat* jointMats, const int numJoints )
{
	if( numJoints <= 0 )
	{
		return;
	}
	const int aligned8 = numJoints & ~7;
	if( aligned8 > 0 )
	{
		SimdAVX2_ConvertJointMatsToJointQuats( jointQuats->ToFloatPtr(), jointMats->ToFloatPtr(), aligned8 );
	}
	const int tail = numJoints - aligned8;
	if( tail > 0 )
	{
		idSIMD_SSE::ConvertJointMatsToJointQuats( jointQuats + aligned8, jointMats + aligned8, tail );
	}
}

/*
============
idSIMD_AVX2::TransformJoints
============
*/
void VPCALL idSIMD_AVX2::TransformJoints( idJointMat* jointMats, const int* parents, const int firstJoint, const int lastJoint )
{
	if( firstJoint > lastJoint )
	{
		return;
	}
#if defined( _DEBUG )
	for( int joint = firstJoint; joint <= lastJoint; joint++ )
	{
		assert( parents[joint] < joint );
	}
#endif
	SimdAVX2_TransformJoints( jointMats->ToFloatPtr(), parents, firstJoint, lastJoint );
}

/*
============
idSIMD_AVX2::UntransformJoints
============
*/
void VPCALL idSIMD_AVX2::UntransformJoints( idJointMat* jointMats, const int* parents, const int firstJoint, const int lastJoint )
{
	if( firstJoint > lastJoint )
	{
		return;
	}
#if defined( _DEBUG )
	for( int joint = firstJoint; joint <= lastJoint; joint++ )
	{
		assert( parents[joint] < joint );
	}
#endif
	SimdAVX2_UntransformJoints( jointMats->ToFloatPtr(), parents, firstJoint, lastJoint );
}

/*
============
idSIMD_AVX2::MultiplyJoints
============
*/
void VPCALL idSIMD_AVX2::MultiplyJoints( idJointMat* outJoints, const idJointMat* inJoints1, const idJointMat* inJoints2, const int numJoints )
{
	if( numJoints <= 0 || outJoints == NULL || inJoints1 == NULL || inJoints2 == NULL )
	{
		return;
	}
	SimdAVX2_MultiplyJoints( outJoints->ToFloatPtr(), inJoints1->ToFloatPtr(), inJoints2->ToFloatPtr(), numJoints );
}

#endif // #if defined( ID_SIMD_HAVE_AVX2 )
