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

#ifndef __MATH_SIMD_AVX2_KERNELS_H__
#define __MATH_SIMD_AVX2_KERNELS_H__

#include <stdint.h>

/*
	Contract 9.3: Pure C-linkage header with ZERO engine/idlib headers.
	Implemented in Simd_AVX2_Kernels.cpp (compiled with -mavx2 -mno-fma -ffp-contract=off
	or MSVC /arch:AVX2 + #pragma fp_contract(off), excluded from PCH) so VEX instructions
	never leak into shared inline functions across baseline-ISA translation units.
*/

#ifdef __cplusplus
extern "C" {
#endif

void SimdAVX2_BlendJoints( float* joints, const float* blendJoints, float lerp, const int* index, int numJoints );
void SimdAVX2_ConvertJointQuatsToJointMats( float* jointMats, const float* jointQuats, int numJoints );
void SimdAVX2_ConvertJointMatsToJointQuats( float* jointQuats, const float* jointMats, int numJoints );
void SimdAVX2_TransformJoints( float* jointMats, const int* parents, int firstJoint, int lastJoint );
void SimdAVX2_UntransformJoints( float* jointMats, const int* parents, int firstJoint, int lastJoint );
void SimdAVX2_MultiplyJoints( float* outJoints, const float* inJoints1, const float* inJoints2, int numJoints );

#ifdef __cplusplus
}
#endif

#endif /* !__MATH_SIMD_AVX2_KERNELS_H__ */
