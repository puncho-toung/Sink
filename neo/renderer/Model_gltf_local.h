/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2022 Harrie van Ginneken
Copyright (C) 2022-2026 Robert Beckebans & Unified Renderer contributors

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __MODEL_GLTF_LOCAL_H__
#define __MODEL_GLTF_LOCAL_H__

#include "cgltf.h"

struct gltfJointEntry_t
{
	idStr				name;
	idStr				sourceNodeName;
	const cgltf_node*	node;
	int					parentIdx;
	int					skinJointIdx;
};

inline constexpr float GLTF_SCALE_WARN_EPSILON = 1e-3f;

extern idCVar r_useCachedDynamicModels;
extern idCVar r_gltfMergeSkinnedSurfaces;
extern idCVar gltf_animSampleRate;
extern idCVar gltf_forceBspMeshTexture;

void StripGltfOptionsSuffix( idStr& path );
bool LoadCgltfFromVfs( const char* gltfPath, cgltf_data** outData );
ID_TIME_T ComputeSourceTimestampFromCgltf( const char* gltfPath, const cgltf_data* data );
idMat4 ColumnMajorToIdMat4( const cgltf_float m[16] );
idQuat GltfQuatToDoom( const float qx, const float qy, const float qz, const float qw );
idQuat CanonicalizePositiveW( const idQuat& inQ );
void ComputeGlobalTransform( const idImportOptions* opts, idMat4& outFullTransform, idMat3& outRotMat, float& outScale );
float GltfScaleDeviation( const idMat4& m, float& outScale );
idJointMat OrthonormalizeToRigidJointMat( const idMat4& m, float* outAvgScale = NULL );
int FindNodeIndex( const cgltf_data* data, const cgltf_node* node );
const cgltf_node* FindNodeByName( const cgltf_data* data, const char* name );
const cgltf_skin* FindSkinByArmatureName( const cgltf_data* data, const char* armatureName );
bool MatchesKeepList( const cgltf_data* data, const idStrList& keepList, idList<gltfJointEntry_t>& joints );
void TopologicalSortJoints( idList<gltfJointEntry_t>& joints, int* oldToNewOut = NULL );
bool ParseClipExtrasFromJson( const cgltf_data* data, const char* clipName, float& outFps, int& outFrames, bool* outLegacyDoomTangents = NULL );

#endif // !__MODEL_GLTF_LOCAL_H__
