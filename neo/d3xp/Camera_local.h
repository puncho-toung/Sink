/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2022 Harrie van Ginneken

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

#ifndef __CAMERA_LOCAL_H__
#define __CAMERA_LOCAL_H__

#include "Game_local.h"
#include "Camera.h"
#include "../framework/BinaryContainer.h"
#include "cgltf.h"
#include <cmath>

inline constexpr byte BCANIM_VERSION_V100 = 100;
inline constexpr uint32 BCANIM_MAGIC_V100 = ( 'A' << 24 ) | ( 'C' << 16 ) | ( 'B' << 8 ) | BCANIM_VERSION_V100; // 0x41434264 BE
inline constexpr byte BCANIM_VERSION = 101;
inline constexpr uint32 BCANIM_MAGIC = ( 'A' << 24 ) | ( 'C' << 16 ) | ( 'B' << 8 ) | BCANIM_VERSION; // 0x41434265 BE
#define CAMERA_ANIM_BINARYFILE_EXT	"bcanim"
inline constexpr int BCANIM_MAX_FRAMERATE = 1000;
inline constexpr int BCANIM_MAX_FRAMES = 1000000;
inline constexpr int64 BCANIM_FRAME_DISK_BYTES = ( int64 )( sizeof( float ) + 3 * sizeof( float ) + sizeof( idVec3 ) );
inline constexpr int64 GLTF_CAMERA_MAX_DECODED_FLOATS = 16LL * 1024LL * 1024LL;

static ID_INLINE bool Camera_IsFiniteVec3( const idVec3& v )
{
	return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
}

static ID_INLINE bool Camera_IsLegacyCameraExtension( const idStr& ext )
{
	return ext.Icmp( "md5camera" ) == 0 || ext.Icmp( "camera" ) == 0 || ext.Icmp( "md5cameras" ) == 0;
}

// Inverse transform for self-tests: Doom camera viewAxis + origin -> glTF column-major 4x4 matrix M.
// G^-1 * v_doom = (x_d, z_d, -y_d).
static ID_INLINE void Camera_DoomCameraFrameToGltfMatrix( const idMat3& viewAxis, const idVec3& t_d, float outM[ 16 ] )
{
	const idVec3& f_d = viewAxis[ 0 ];
	const idVec3& l_d = viewAxis[ 1 ];
	const idVec3& u_d = viewAxis[ 2 ];

	// col0 = G^-1 * (-l_d), col1 = G^-1 * (+u_d), col2 = G^-1 * (-f_d), col3 = G^-1 * (t_d)
	outM[ 0 ]  = -l_d.x; outM[ 1 ]  = -l_d.z; outM[ 2 ]  =  l_d.y; outM[ 3 ]  = 0.0f;
	outM[ 4 ]  =  u_d.x; outM[ 5 ]  =  u_d.z; outM[ 6 ]  = -u_d.y; outM[ 7 ]  = 0.0f;
	outM[ 8 ]  = -f_d.x; outM[ 9 ]  = -f_d.z; outM[ 10 ] =  f_d.y; outM[ 11 ] = 0.0f;
	outM[ 12 ] =  t_d.x; outM[ 13 ] =  t_d.z; outM[ 14 ] = -t_d.y; outM[ 15 ] = 1.0f;
}

// Camera_gltf.cpp (default arguments live ONLY on these declarations per FP1-7)
void Camera_CanonicalizeVfsRelPath( idStr& path );
bool Camera_SplitGltfCameraSpec( const char* spec, idStr& outPath, idStr& outClip, idStr& outNode );
void Camera_BuildGltfCameraCachePath( const char* gltfPath, const char* clipName, const char* nodeName, idStr& outGeneratedPath );
ID_TIME_T Camera_ComputeGltfExternalBinMaxTimestamp( const char* gltfPath );
bool Camera_QuickInspectGltfHeader( const char* vfsPath, cgltf_size& outMeshes, cgltf_size& outCameras, idStrList* outCameraClips = NULL, idStrList* outCameraNodes = NULL );
void Camera_ComposeColumnMajorTRS( const float t[ 3 ], const float rIn[ 4 ], const float s[ 3 ], float out[ 16 ] );
void Camera_DecomposeColumnMajorTRS( const float m[ 16 ], float outT[ 3 ], float outR[ 4 ], float outS[ 3 ] );
void Camera_GltfMatrixToDoomCameraFrame( const float m[ 16 ], idCQuat& outQ, idVec3& outT );
bool Camera_LoadCameraAnimFromGltfData( const char* gltfFileName, const char* animName, int& outFrameRate, idList<int>& outCuts, idList<cameraFrame_t>& outFrames, idStr* outErr = NULL, const char* cameraNodeSelector = NULL );
bool Camera_WriteBinaryCamAnimData( idFile* file, int inFrameRate, const idList<int>& inCuts, const idList<cameraFrame_t>& inFrames, ID_TIME_T sourceTimeStamp, uint64 sourceLength );
bool Camera_LoadBinaryCamAnimData( idFile* file, const char* generatedRelPath, const char* sourceRelPath, bool cachedFromPack, int cacheLayer, const char* cachedLooseOSPath, bcCacheFreshness_t& outFresh, int& outFrameRate, idList<int>& outCuts, idList<cameraFrame_t>& outFrames );

#endif /* !__CAMERA_LOCAL_H__ */
