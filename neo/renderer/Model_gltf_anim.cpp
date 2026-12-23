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

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "Model_local.h"
#include "Model_gltf.h"
#include "Model_gltf_local.h"
#if !defined( DMAP )
	#include "../d3xp/anim/Anim.h"
	#include "../framework/Prefetch.h"
	extern idCVar r_useGPUSkinning;
	static const char* GLTF_SnapshotName = "_GLTF_Snapshot_";
#endif

#include <cmath>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// ============================================================================
// Animation Sampling & Binary Compilation (cgltf, zero global state)
// ============================================================================

#if !defined( DMAP )

static const cgltf_node* FindJointNodeByName( const cgltf_data* data, const char* name, const cgltf_skin* preferredSkin = NULL )
{
	if( !data || !name || !name[0] )
	{
		return NULL;
	}
	if( preferredSkin != NULL )
	{
		for( cgltf_size j = 0; j < preferredSkin->joints_count; j++ )
		{
			const cgltf_node* jn = preferredSkin->joints[j];
			if( jn && jn->name && idStr::Icmp( jn->name, name ) == 0 )
			{
				return jn;
			}
		}
	}
	for( cgltf_size s = 0; s < data->skins_count; s++ )
	{
		const cgltf_skin* sk = &data->skins[s];
		for( cgltf_size j = 0; j < sk->joints_count; j++ )
		{
			const cgltf_node* jn = sk->joints[j];
			if( jn && jn->name && idStr::Icmp( jn->name, name ) == 0 )
			{
				return jn;
			}
		}
	}
	// Prefer non-mesh nodes over mesh nodes if a mesh object shares a bone name (R3-24)
	for( cgltf_size i = 0; i < data->nodes_count; i++ )
	{
		if( data->nodes[i].mesh == NULL && data->nodes[i].name && idStr::Icmp( data->nodes[i].name, name ) == 0 )
		{
			return &data->nodes[i];
		}
	}
	return FindNodeByName( data, name );
}

static void SampleVec3Sampler( const cgltf_animation_sampler* sampler, float time, float out[3] )
{
	if( !sampler || !sampler->input || !sampler->output || sampler->input->count == 0 ||
		sampler->input->is_sparse || sampler->output->is_sparse )
	{
		return;
	}

	const cgltf_size count = sampler->input->count;
	const bool isCubic = ( sampler->interpolation == cgltf_interpolation_type_cubic_spline );
	const cgltf_size reqOut = isCubic ? ( count * 3 ) : count;
	if( sampler->output->count < reqOut )
	{
		return;
	}

	auto readVal = [&]( cgltf_size keyIdx, int subOffset, float v[3] )
	{
		cgltf_size elem = isCubic ? ( keyIdx * 3 + ( cgltf_size )subOffset ) : keyIdx;
		if( elem < sampler->output->count )
		{
			cgltf_accessor_read_float( sampler->output, elem, v, 3 );
		}
	};

	float tFirst = 0.0f;
	cgltf_accessor_read_float( sampler->input, 0, &tFirst, 1 );
	if( count == 1 || time <= tFirst )
	{
		readVal( 0, 1, out );
		return;
	}

	float tLast = 0.0f;
	cgltf_accessor_read_float( sampler->input, count - 1, &tLast, 1 );
	if( time >= tLast )
	{
		readVal( count - 1, 1, out );
		return;
	}

	// Binary search for segment [lo, lo+1]
	cgltf_size lo = 0, hi = count - 1;
	while( lo + 1 < hi )
	{
		cgltf_size mid = ( lo + hi ) >> 1;
		float tm = 0.0f;
		cgltf_accessor_read_float( sampler->input, mid, &tm, 1 );
		if( tm <= time )
		{
			lo = mid;
		}
		else
		{
			hi = mid;
		}
	}

	float t0 = 0.0f, t1 = 0.0f;
	cgltf_accessor_read_float( sampler->input, lo, &t0, 1 );
	cgltf_accessor_read_float( sampler->input, lo + 1, &t1, 1 );
	float dt = t1 - t0;
	float u = ( dt > 1e-8f ) ? idMath::ClampFloat( 0.0f, 1.0f, ( time - t0 ) / dt ) : 0.0f;

	if( sampler->interpolation == cgltf_interpolation_type_step )
	{
		readVal( lo, 1, out );
		return;
	}

	float v0[3] = { out[0], out[1], out[2] };
	float v1[3] = { out[0], out[1], out[2] };
	readVal( lo, 1, v0 );
	readVal( lo + 1, 1, v1 );

	if( !isCubic )
	{
		out[0] = v0[0] + ( v1[0] - v0[0] ) * u;
		out[1] = v0[1] + ( v1[1] - v0[1] ) * u;
		out[2] = v0[2] + ( v1[2] - v0[2] ) * u;
	}
	else
	{
		float b0[3] = { 0.0f, 0.0f, 0.0f };
		float a1[3] = { 0.0f, 0.0f, 0.0f };
		readVal( lo, 2, b0 );
		readVal( lo + 1, 0, a1 );
		const float u2 = u * u;
		const float u3 = u2 * u;
		const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
		const float h10 = ( u3 - 2.0f * u2 + u ) * dt;
		const float h01 = -2.0f * u3 + 3.0f * u2;
		const float h11 = ( u3 - u2 ) * dt;
		out[0] = h00 * v0[0] + h10 * b0[0] + h01 * v1[0] + h11 * a1[0];
		out[1] = h00 * v0[1] + h10 * b0[1] + h01 * v1[1] + h11 * a1[1];
		out[2] = h00 * v0[2] + h10 * b0[2] + h01 * v1[2] + h11 * a1[2];
	}
}

static void SampleQuatSampler( const cgltf_animation_sampler* sampler, float time, float out[4] )
{
	if( !sampler || !sampler->input || !sampler->output || sampler->input->count == 0 ||
		sampler->input->is_sparse || sampler->output->is_sparse )
	{
		return;
	}

	const cgltf_size count = sampler->input->count;
	const bool isCubic = ( sampler->interpolation == cgltf_interpolation_type_cubic_spline );
	const cgltf_size reqOut = isCubic ? ( count * 3 ) : count;
	if( sampler->output->count < reqOut )
	{
		return;
	}

	auto readVal = [&]( cgltf_size keyIdx, int subOffset, float q[4] )
	{
		cgltf_size elem = isCubic ? ( keyIdx * 3 + ( cgltf_size )subOffset ) : keyIdx;
		if( elem < sampler->output->count )
		{
			cgltf_accessor_read_float( sampler->output, elem, q, 4 );
		}
	};

	auto normalizeQ = []( float q[4] )
	{
		float len = sqrtf( q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] );
		if( len > 1e-8f )
		{
			float inv = 1.0f / len;
			q[0] *= inv; q[1] *= inv; q[2] *= inv; q[3] *= inv;
		}
		else
		{
			q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f;
		}
	};

	float tFirst = 0.0f;
	cgltf_accessor_read_float( sampler->input, 0, &tFirst, 1 );
	if( count == 1 || time <= tFirst )
	{
		readVal( 0, 1, out );
		normalizeQ( out );
		return;
	}

	float tLast = 0.0f;
	cgltf_accessor_read_float( sampler->input, count - 1, &tLast, 1 );
	if( time >= tLast )
	{
		readVal( count - 1, 1, out );
		normalizeQ( out );
		return;
	}

	cgltf_size lo = 0, hi = count - 1;
	while( lo + 1 < hi )
	{
		cgltf_size mid = ( lo + hi ) >> 1;
		float tm = 0.0f;
		cgltf_accessor_read_float( sampler->input, mid, &tm, 1 );
		if( tm <= time )
		{
			lo = mid;
		}
		else
		{
			hi = mid;
		}
	}

	float t0 = 0.0f, t1 = 0.0f;
	cgltf_accessor_read_float( sampler->input, lo, &t0, 1 );
	cgltf_accessor_read_float( sampler->input, lo + 1, &t1, 1 );
	float dt = t1 - t0;
	float u = ( dt > 1e-8f ) ? idMath::ClampFloat( 0.0f, 1.0f, ( time - t0 ) / dt ) : 0.0f;

	if( sampler->interpolation == cgltf_interpolation_type_step )
	{
		readVal( lo, 1, out );
		normalizeQ( out );
		return;
	}

	float q0[4] = { out[0], out[1], out[2], out[3] };
	float q1[4] = { out[0], out[1], out[2], out[3] };
	readVal( lo, 1, q0 );
	readVal( lo + 1, 1, q1 );

	if( !isCubic )
	{
		normalizeQ( q0 );
		normalizeQ( q1 );
		float dot = q0[0] * q1[0] + q0[1] * q1[1] + q0[2] * q1[2] + q0[3] * q1[3];
		if( dot < 0.0f )
		{
			dot = -dot;
			q1[0] = -q1[0]; q1[1] = -q1[1]; q1[2] = -q1[2]; q1[3] = -q1[3];
		}
		if( dot > 0.9995f )
		{
			for( int k = 0; k < 4; k++ )
			{
				out[k] = q0[k] + ( q1[k] - q0[k] ) * u;
			}
		}
		else
		{
			float theta = acosf( idMath::ClampFloat( -1.0f, 1.0f, dot ) );
			float sinT = sinf( theta );
			float s0 = sinf( ( 1.0f - u ) * theta ) / sinT;
			float s1 = sinf( u * theta ) / sinT;
			for( int k = 0; k < 4; k++ )
			{
				out[k] = s0 * q0[k] + s1 * q1[k];
			}
		}
		normalizeQ( out );
	}
	else
	{
		float b0[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		float a1[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		readVal( lo, 2, b0 );
		readVal( lo + 1, 0, a1 );
		const float u2 = u * u;
		const float u3 = u2 * u;
		const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
		const float h10 = ( u3 - 2.0f * u2 + u ) * dt;
		const float h01 = -2.0f * u3 + 3.0f * u2;
		const float h11 = ( u3 - u2 ) * dt;
		for( int k = 0; k < 4; k++ )
		{
			out[k] = h00 * q0[k] + h10 * b0[k] + h01 * q1[k] + h11 * a1[k];
		}
		normalizeQ( out );
	}
}

static idMat4 NodeLocalTRSToIdMat4( const float t[3], const float r[4], const float s[3] )
{
	// Convert glTF unit quaternion r = (x,y,z,w) -> 3x3 column-major rotation, written to row-major idMat4
	const float x = r[0], y = r[1], z = r[2], w = r[3];
	const float xx = x * x, yy = y * y, zz = z * z;
	const float xy = x * y, xz = x * z, yz = y * z;
	const float wx = w * x, wy = w * y, wz = w * z;

	const float m00 = ( 1.0f - 2.0f * ( yy + zz ) ) * s[0];
	const float m10 = ( 2.0f * ( xy + wz ) )        * s[0];
	const float m20 = ( 2.0f * ( xz - wy ) )        * s[0];

	const float m01 = ( 2.0f * ( xy - wz ) )        * s[1];
	const float m11 = ( 1.0f - 2.0f * ( xx + zz ) ) * s[1];
	const float m21 = ( 2.0f * ( yz + wx ) )        * s[1];

	const float m02 = ( 2.0f * ( xz + wy ) )        * s[2];
	const float m12 = ( 2.0f * ( yz - wx ) )        * s[2];
	const float m22 = ( 1.0f - 2.0f * ( xx + yy ) ) * s[2];

	return idMat4(
		m00, m01, m02, t[0],
		m10, m11, m12, t[1],
		m20, m21, m22, t[2],
		0.0f, 0.0f, 0.0f, 1.0f );
}

idFile_Memory* idRenderModelGLTF::GetAnimBin( const idStr& animName, const ID_TIME_T sourceTimeStamp,
											  const idImportOptions* options, const idRenderModel* skeletonModel )
{
	idStr gltfPath = animName;
	int clipId = -1;
	idStr clipName;
	gltfManager::ExtractIdentifier( gltfPath, clipId, clipName );
	StripGltfOptionsSuffix( gltfPath );

	cgltf_data* cdata = NULL;
	if( !LoadCgltfFromVfs( gltfPath.c_str(), &cdata ) )
	{
		return NULL;
	}

	if( cdata->animations_count == 0 )
	{
		common->Warning( "idRenderModelGLTF::GetAnimBin: '%s' contains no animations", gltfPath.c_str() );
		cgltf_free( cdata );
		return NULL;
	}

	const cgltf_skin* preferredSkin = ( options != NULL && !options->armature.IsEmpty() )
		? FindSkinByArmatureName( cdata, options->armature.c_str() )
		: ( cdata->skins_count > 0 ? &cdata->skins[0] : NULL );

	// Select target animation clip, preferring highest overlap with target skeleton nodes
	const cgltf_animation* selectedAnim = NULL;
	auto scoreAnimation = [&]( const cgltf_animation* anim ) -> int
	{
		int score = 0;
		for( cgltf_size c = 0; c < anim->channels_count; c++ )
		{
			const cgltf_node* tgt = anim->channels[c].target_node;
			if( !tgt || !tgt->name )
			{
				continue;
			}
			if( skeletonModel != NULL && skeletonModel->NumJoints() > 0 )
			{
				if( skeletonModel->GetJointHandle( tgt->name ) != INVALID_JOINT )
				{
					score += 2;
				}
			}
			else if( preferredSkin != NULL )
			{
				for( cgltf_size j = 0; j < preferredSkin->joints_count; j++ )
				{
					if( preferredSkin->joints[j] == tgt )
					{
						score += 2;
						break;
					}
				}
			}
			else
			{
				score += 1;
			}
		}
		return score;
	};

	auto findAnimByName = [&]( const char* targetName ) -> const cgltf_animation*
	{
		const cgltf_animation* match = NULL;
		int bestScore = -1;
		for( cgltf_size a = 0; a < cdata->animations_count; a++ )
		{
			const cgltf_animation* cand = &cdata->animations[a];
			if( cand->name && idStr::Icmp( cand->name, targetName ) == 0 )
			{
				int sc = scoreAnimation( cand );
				if( idStr::Cmp( cand->name, targetName ) == 0 )
				{
					sc += 10000;
				}
				if( match == NULL || sc > bestScore )
				{
					match = cand;
					bestScore = sc;
				}
			}
		}
		return match;
	};

	if( !clipName.IsEmpty() )
	{
		selectedAnim = findAnimByName( clipName.c_str() );
	}
	else if( clipId >= 0 )
	{
		selectedAnim = findAnimByName( va( "%d", clipId ) );
		if( selectedAnim == NULL && ( cgltf_size )clipId < cdata->animations_count )
		{
			selectedAnim = &cdata->animations[clipId];
		}
	}
	else
	{
		selectedAnim = &cdata->animations[0];
	}

	if( selectedAnim == NULL )
	{
		common->Warning( "idRenderModelGLTF::GetAnimBin: animation '%s' not found in '%s'",
						 clipName.IsEmpty() ? va( "%d", clipId ) : clipName.c_str(), gltfPath.c_str() );
		cgltf_free( cdata );
		return NULL;
	}

	// Build target Doom skeleton & node mapping
	struct animJointMap_t
	{
		idStr				doomName;
		int					parentNum;
		const cgltf_node*	gltfNode;
	};
	idList<animJointMap_t> animJoints;
	float maxJointVertDistEst = 10.0f;
	const idJointQuat* skelDefaultPose = NULL;

	if( skeletonModel != NULL && skeletonModel->NumJoints() > 0 )
	{
		const int n = skeletonModel->NumJoints();
		const idMD5Joint* md5Joints = skeletonModel->GetJoints();
		skelDefaultPose = skeletonModel->GetDefaultPose();
		animJoints.SetNum( n );
		for( int j = 0; j < n; j++ )
		{
			animJoints[j].doomName = md5Joints[j].name;
			animJoints[j].parentNum = ( md5Joints[j].parent != NULL ) ? ( int )( md5Joints[j].parent - md5Joints ) : -1;

			// Account for optional -rename in options
			idStr lookupName = animJoints[j].doomName;
			if( options != NULL )
			{
				for( int r = 0; r < options->renamejoints.Num(); r++ )
				{
					if( idStr::Icmp( options->renamejoints[r].to.c_str(), animJoints[j].doomName.c_str() ) == 0 )
					{
						lookupName = options->renamejoints[r].from;
					}
				}
			}
			animJoints[j].gltfNode = FindJointNodeByName( cdata, lookupName.c_str(), preferredSkin );
		}

		// Handle synthetic "origin" node added via -addorigin when child joint's gltfNode->parent exists
		if( animJoints.Num() >= 2 && animJoints[0].gltfNode == NULL && animJoints[1].gltfNode != NULL )
		{
			if( options != NULL && options->addOrigin )
			{
				animJoints[0].gltfNode = animJoints[1].gltfNode->parent;
			}
		}

		for( int j = 0; j < n; j++ )
		{
			if( animJoints[j].gltfNode == NULL && !( j == 0 && idStr::Icmp( animJoints[0].doomName.c_str(), "origin" ) == 0 ) )
			{
				common->Warning( "idRenderModelGLTF::GetAnimBin: joint '%s' not found in '%s', using default pose",
								 animJoints[j].doomName.c_str(), gltfPath.c_str() );
			}
		}

		idBounds b = skeletonModel->Bounds();
		maxJointVertDistEst = Max( 10.0f, b.GetRadius() );
	}
	else
	{
		// Standalone reconstruction from glTF skin or animated nodes
		idList<gltfJointEntry_t> entries;
		const cgltf_skin* sk = preferredSkin;

		if( sk != NULL && sk->joints_count > 0 )
		{
			entries.SetNum( ( int )sk->joints_count );
			for( int s = 0; s < ( int )sk->joints_count; s++ )
			{
				const cgltf_node* jn = sk->joints[s];
				entries[s].node = jn;
				entries[s].name = ( jn && jn->name ) ? jn->name : va( "joint_%d", s );
				entries[s].parentIdx = -1;
				entries[s].skinJointIdx = s;
			}
			for( int s = 0; s < ( int )sk->joints_count; s++ )
			{
				const cgltf_node* pn = entries[s].node ? entries[s].node->parent : NULL;
				while( pn != NULL )
				{
					int found = -1;
					for( int k = 0; k < ( int )sk->joints_count; k++ )
					{
						if( entries[k].node == pn )
						{
							found = k;
							break;
						}
					}
					if( found >= 0 )
					{
						entries[s].parentIdx = found;
						break;
					}
					pn = pn->parent;
				}
			}
			TopologicalSortJoints( entries );
		}
		else
		{
			for( cgltf_size c = 0; c < selectedAnim->channels_count; c++ )
			{
				const cgltf_node* tn = selectedAnim->channels[c].target_node;
				if( tn == NULL )
				{
					continue;
				}
				bool dup = false;
				for( int e = 0; e < entries.Num(); e++ )
				{
					if( entries[e].node == tn )
					{
						dup = true;
						break;
					}
				}
				if( !dup )
				{
					gltfJointEntry_t je;
					je.node = tn;
					je.name = ( tn->name && tn->name[0] ) ? tn->name : va( "joint_%d", entries.Num() );
					je.parentIdx = -1;
					je.skinJointIdx = -1;
					entries.Append( je );
				}
			}
			for( int e = 0; e < entries.Num(); e++ )
			{
				const cgltf_node* pn = entries[e].node ? entries[e].node->parent : NULL;
				while( pn != NULL )
				{
					int found = -1;
					for( int k = 0; k < entries.Num(); k++ )
					{
						if( entries[k].node == pn )
						{
							found = k;
							break;
						}
					}
					if( found >= 0 )
					{
						entries[e].parentIdx = found;
						break;
					}
					pn = pn->parent;
				}
			}
			TopologicalSortJoints( entries );
		}

		if( options != NULL )
		{
			if( options->keepjoints.Num() > 0 && entries.Num() > 0 )
			{
				MatchesKeepList( cdata, options->keepjoints, entries );
			}
			if( options->addOrigin && entries.Num() > 0 && idStr::Icmp( entries[0].name.c_str(), "origin" ) != 0 )
			{
				gltfJointEntry_t orig;
				orig.name = "origin";
				orig.node = entries[0].node ? entries[0].node->parent : NULL;
				orig.parentIdx = -1;
				orig.skinJointIdx = -1;
				for( int e = 0; e < entries.Num(); e++ )
				{
					entries[e].parentIdx = ( entries[e].parentIdx < 0 ) ? 0 : ( entries[e].parentIdx + 1 );
				}
				entries.Insert( orig, 0 );
			}
			if( options->remapjoints.Num() > 0 )
			{
				for( int r = 0; r < options->remapjoints.Num(); r++ )
				{
					int childIdx = -1, parIdx = -1;
					for( int e = 0; e < entries.Num(); e++ )
					{
						if( idStr::Icmp( entries[e].name.c_str(), options->remapjoints[r].from.c_str() ) == 0 )
						{
							childIdx = e;
						}
						if( idStr::Icmp( entries[e].name.c_str(), options->remapjoints[r].to.c_str() ) == 0 )
						{
							parIdx = e;
						}
					}
					if( childIdx >= 0 && parIdx >= 0 && childIdx != parIdx )
					{
						entries[childIdx].parentIdx = parIdx;
					}
				}
				TopologicalSortJoints( entries );
			}
			if( options->renamejoints.Num() > 0 )
			{
				for( int r = 0; r < options->renamejoints.Num(); r++ )
				{
					for( int e = 0; e < entries.Num(); e++ )
					{
						if( idStr::Icmp( entries[e].name.c_str(), options->renamejoints[r].from.c_str() ) == 0 )
						{
							entries[e].name = options->renamejoints[r].to;
						}
					}
				}
			}
		}
		for( int e = 1; e < entries.Num(); e++ )
		{
			if( entries[e].parentIdx < 0 )
			{
				entries[e].parentIdx = 0;
			}
		}

		animJoints.SetNum( entries.Num() );
		for( int e = 0; e < entries.Num(); e++ )
		{
			animJoints[e].doomName = entries[e].name;
			animJoints[e].parentNum = entries[e].parentIdx;
			animJoints[e].gltfNode = entries[e].node;
		}
	}

	const int numJoints = animJoints.Num();
	if( numJoints <= 0 )
	{
		common->Warning( "idRenderModelGLTF::GetAnimBin: zero joints resolved for '%s'", animName.c_str() );
		cgltf_free( cdata );
		return NULL;
	}
	if( numJoints > 256 )
	{
		common->Warning( "idRenderModelGLTF::GetAnimBin: '%s' has %d joints (max 256)", animName.c_str(), numJoints );
		cgltf_free( cdata );
		return NULL;
	}

	// Determine frame rate and duration
	float extraFps = 0.0f;
	int extraFrames = 0;
	const char* effectiveClipName = selectedAnim->name ? selectedAnim->name : clipName.c_str();
	ParseClipExtrasFromJson( cdata, effectiveClipName, extraFps, extraFrames );

	int frameRate = gltf_animSampleRate.GetInteger();
	if( options != NULL && options->framerateExplicit )
	{
		frameRate = options->framerate;
	}
	else if( extraFps > 0.0f )
	{
		frameRate = Max( 1, idMath::Ftoi( extraFps + 0.5f ) );
	}
	else if( options != NULL && options->framerate != 24 )
	{
		frameRate = Max( 1, options->framerate );
	}
	frameRate = idMath::ClampInt( 1, 1000, frameRate );

	float minTime = 0.0f;
	float maxTime = 0.0f;
	bool hasTimeRange = false;
	for( cgltf_size c = 0; c < selectedAnim->channels_count; c++ )
	{
		const cgltf_animation_sampler* samp = selectedAnim->channels[c].sampler;
		if( samp && samp->input && samp->input->count > 0 )
		{
			float tFirst = 0.0f, tLast = 0.0f;
			cgltf_accessor_read_float( samp->input, 0, &tFirst, 1 );
			cgltf_accessor_read_float( samp->input, samp->input->count - 1, &tLast, 1 );
			if( !hasTimeRange )
			{
				minTime = tFirst;
				maxTime = tLast;
				hasTimeRange = true;
			}
			else
			{
				if( tFirst < minTime ) minTime = tFirst;
				if( tLast > maxTime ) maxTime = tLast;
			}
		}
	}
	if( maxTime < minTime )
	{
		maxTime = minTime;
	}

	const bool useExtraFrames = ( extraFrames > 0 && extraFps > 0.0f && idMath::Fabs( ( float )frameRate - extraFps ) < 0.01f );
	int numFrames = 1;
	if( useExtraFrames )
	{
		numFrames = extraFrames;
	}
	else
	{
		const double timeSpan = ( double )maxTime - ( double )minTime;
		const double scaledFrames = timeSpan * ( double )frameRate;
		if( !std::isfinite( scaledFrames ) || scaledFrames < 0.0 || scaledFrames > 1000000.0 )
		{
			numFrames = 1000001;
		}
		else
		{
			numFrames = Max( 1, ( int )( scaledFrames + 0.5 ) + 1 );
		}
	}
	int frameStart = 0;
	if( options != NULL && options->startframe >= 0 && options->endframe >= options->startframe )
	{
		frameStart = options->startframe;
		const int64 spanFrames = ( int64 )options->endframe - ( int64 )options->startframe + 1LL;
		numFrames = ( spanFrames > 1000000LL ) ? 1000001 : Max( 1, ( int )spanFrames );
	}

	if( numFrames > 1000000 || ( int64 )numFrames * ( int64 )numJoints > ( int64 )100000000 )
	{
		common->Warning( "idRenderModelGLTF::GetAnimBin: animation '%s' exceeds frame/joint allocation limits (%d x %d)",
						 animName.c_str(), numFrames, numJoints );
		cgltf_free( cdata );
		return NULL;
	}

	const int animLength = ( numFrames > 1 ) ? ( int )( ( ( int64 )( numFrames - 1 ) * 1000LL + ( int64 )frameRate - 1LL ) / ( int64 )frameRate ) : 0;

	idMat4 globalTransform;
	idMat3 globalRotMat;
	float globalScale = 1.0f;
	ComputeGlobalTransform( options, globalTransform, globalRotMat, globalScale );
	( void )globalRotMat;
	( void )globalScale;

	int transferJointIdx = -1;
	if( options != NULL && !options->transferRootMotion.IsEmpty() )
	{
		const cgltf_node* transferNode = FindJointNodeByName( cdata, options->transferRootMotion.c_str(), preferredSkin );
		for( int j = 0; j < numJoints; j++ )
		{
			if( idStr::Icmp( animJoints[j].doomName.c_str(), options->transferRootMotion.c_str() ) == 0 ||
				( transferNode != NULL && animJoints[j].gltfNode == transferNode ) )
			{
				transferJointIdx = j;
				break;
			}
		}
	}

	// Build fast node -> channels lookup for selectedAnim
	struct nodePose_t
	{
		float	t[3];
		float	r[4];
		float	s[3];
	};
	const int totalNodes = ( int )cdata->nodes_count;
	idTempArray<nodePose_t> restPose( totalNodes );
	idTempArray<nodePose_t> curPose( totalNodes );
	idTempArray<idMat4> nodeWorld( totalNodes );
	idTempArray<byte> nodeWorldValid( totalNodes );

	for( int n = 0; n < totalNodes; n++ )
	{
		const cgltf_node& cn = cdata->nodes[n];
		if( cn.has_translation ) { restPose[n].t[0] = cn.translation[0]; restPose[n].t[1] = cn.translation[1]; restPose[n].t[2] = cn.translation[2]; }
		else { restPose[n].t[0] = restPose[n].t[1] = restPose[n].t[2] = 0.0f; }

		if( cn.has_rotation ) { restPose[n].r[0] = cn.rotation[0]; restPose[n].r[1] = cn.rotation[1]; restPose[n].r[2] = cn.rotation[2]; restPose[n].r[3] = cn.rotation[3]; }
		else { restPose[n].r[0] = restPose[n].r[1] = restPose[n].r[2] = 0.0f; restPose[n].r[3] = 1.0f; }

		if( cn.has_scale ) { restPose[n].s[0] = cn.scale[0]; restPose[n].s[1] = cn.scale[1]; restPose[n].s[2] = cn.scale[2]; }
		else { restPose[n].s[0] = restPose[n].s[1] = restPose[n].s[2] = 1.0f; }
	}

	auto computeNodeWorldMat = [&]( int nodeIdx, auto& selfRef ) -> idMat4
	{
		if( nodeWorldValid[nodeIdx] )
		{
			return nodeWorld[nodeIdx];
		}
		const cgltf_node* cn = &cdata->nodes[nodeIdx];
		idMat4 localMat;
		if( cn->has_matrix )
		{
			localMat = ColumnMajorToIdMat4( cn->matrix );
		}
		else
		{
			localMat = NodeLocalTRSToIdMat4( curPose[nodeIdx].t, curPose[nodeIdx].r, curPose[nodeIdx].s );
		}
		int pIdx = FindNodeIndex( cdata, cn->parent );
		if( pIdx >= 0 )
		{
			nodeWorld[nodeIdx] = selfRef( pIdx, selfRef ) * localMat;
		}
		else
		{
			nodeWorld[nodeIdx] = localMat;
		}
		nodeWorldValid[nodeIdx] = 1;
		return nodeWorld[nodeIdx];
	};

	idList<idJointQuat, TAG_MD5_ANIM> frameJoints;
	frameJoints.SetNum( numFrames * numJoints );
	idList<idBounds, TAG_MD5_ANIM> frameBounds;
	frameBounds.SetNum( numFrames );
	idList<idVec3> frameRootRawT;
	frameRootRawT.SetNum( numFrames );
	idTempArray<idJointMat> worldDoom( numJoints );
	int animScaledJoint = -1, animScaledFrame = 0;
	float animScaledBy = 1.0f, animScaledWorst = 0.0f;

	for( int f = 0; f < numFrames; f++ )
	{
		float tSample = ( numFrames > 1 ) ? ( minTime + ( float )( frameStart + f ) / ( float )frameRate ) : minTime;
		tSample = idMath::ClampFloat( minTime, maxTime, tSample );

		memcpy( curPose.Ptr(), restPose.Ptr(), ( size_t )totalNodes * sizeof( nodePose_t ) );
		memset( nodeWorldValid.Ptr(), 0, ( size_t )totalNodes );

		for( cgltf_size c = 0; c < selectedAnim->channels_count; c++ )
		{
			const cgltf_animation_channel& ch = selectedAnim->channels[c];
			int nIdx = FindNodeIndex( cdata, ch.target_node );
			if( nIdx < 0 || ch.sampler == NULL )
			{
				continue;
			}
			switch( ch.target_path )
			{
				case cgltf_animation_path_type_translation:
					SampleVec3Sampler( ch.sampler, tSample, curPose[nIdx].t );
					break;
				case cgltf_animation_path_type_rotation:
					SampleQuatSampler( ch.sampler, tSample, curPose[nIdx].r );
					break;
				case cgltf_animation_path_type_scale:
					SampleVec3Sampler( ch.sampler, tSample, curPose[nIdx].s );
					break;
				default:
					break;
			}
		}

		for( int j = 0; j < numJoints; j++ )
		{
			int nIdx = FindNodeIndex( cdata, animJoints[j].gltfNode );
			if( nIdx >= 0 )
			{
				idMat4 wGltf = computeNodeWorldMat( nIdx, computeNodeWorldMat );
				float jointScale;
				const float deviation = GltfScaleDeviation( wGltf, jointScale );
				if( deviation > GLTF_SCALE_WARN_EPSILON && deviation > animScaledWorst )
				{
					animScaledWorst = deviation;
					animScaledBy = jointScale;
					animScaledJoint = j;
					animScaledFrame = f;
				}
				idMat4 wDoom = globalTransform * wGltf;
				worldDoom[j] = OrthonormalizeToRigidJointMat( wDoom );
			}
			else if( skelDefaultPose != NULL )
			{
				idJointMat localMat;
				localMat.SetRotation( skelDefaultPose[j].q.ToMat3() );
				localMat.SetTranslation( skelDefaultPose[j].t );
				if( animJoints[j].parentNum >= 0 )
				{
					localMat *= worldDoom[animJoints[j].parentNum];
				}
				worldDoom[j] = localMat;
			}
			else
			{
				worldDoom[j] = OrthonormalizeToRigidJointMat( mat4_identity );
			}
		}

		// Apply optional root motion transfer in Doom world space: move X/Y to joint 0, keep Doom Z on source joint
		if( transferJointIdx > 0 )
		{
			idVec3 origT = worldDoom[0].GetTranslation();
			const idVec3 srcT = worldDoom[transferJointIdx].GetTranslation();
			origT.x = srcT.x;
			origT.y = srcT.y;
			worldDoom[0].SetTranslation( origT );
		}

		frameBounds[f].Clear();
		for( int j = 0; j < numJoints; j++ )
		{
			frameBounds[f].AddPoint( worldDoom[j].GetTranslation() );
			if( j == 0 )
			{
				frameRootRawT[f] = worldDoom[0].GetTranslation();
			}

			if( animJoints[j].parentNum < 0 )
			{
				idJointQuat jq = worldDoom[j].ToJointQuat();
				if( options != NULL && options->clearOrigin )
				{
					jq.t.Zero();
				}
				if( options != NULL && options->clearOriginAxis )
				{
					jq.q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
				}
				jq.q = CanonicalizePositiveW( jq.q );
				jq.w = 0.0f;
				frameJoints[f * numJoints + j] = jq;
			}
			else
			{
				idJointMat localMat = worldDoom[j];
				localMat /= worldDoom[animJoints[j].parentNum];
				idJointQuat jq = localMat.ToJointQuat();
				jq.q = CanonicalizePositiveW( jq.q );
				jq.w = 0.0f;
				frameJoints[f * numJoints + j] = jq;
			}
		}
		frameBounds[f].ExpandSelf( maxJointVertDistEst );
	}
	if( animScaledJoint >= 0 )
	{
		common->Warning( "idRenderModelGLTF::GetAnimBin: '%s': joint '%s' is scaled by %.3f in frame %d; md5 joints are rigid, so the scale is dropped",
						 animName.c_str(), animJoints[animScaledJoint].doomName.c_str(), animScaledBy, animScaledFrame );
	}

	cgltf_free( cdata );

	// Build baseFrame, detect animated components, pack componentFrames & totaldelta
	idList<idJointQuat, TAG_MD5_ANIM> baseFrame;
	baseFrame.SetNum( numJoints );
	for( int j = 0; j < numJoints; j++ )
	{
		baseFrame[j] = frameJoints[j];
	}

	const float xyzEps = ( options != NULL && options->xyzPrecision > 0.0f && options->xyzPrecision < 1e-3f ) ? options->xyzPrecision : 1e-4f;
	const float quatEps = ( options != NULL && options->quatPrecision > 0.0f && options->quatPrecision < 1e-3f ) ? options->quatPrecision : 1e-5f;

	idTempArray<const char*> jointNames( numJoints );
	idTempArray<int> jointParents( numJoints );
	idTempArray<int> jointAnimBits( numJoints );
	idTempArray<int> jointFirstComp( numJoints );
	int numAnimatedComponents = 0;

	for( int j = 0; j < numJoints; j++ )
	{
		jointNames[j] = animJoints[j].doomName.c_str();
		jointParents[j] = animJoints[j].parentNum;
		jointAnimBits[j] = 0;
		jointFirstComp[j] = 0;

		int bits = 0;
		for( int f = 1; f < numFrames; f++ )
		{
			const idJointQuat& cur = frameJoints[f * numJoints + j];
			const idJointQuat& b0 = baseFrame[j];
			if( idMath::Fabs( cur.t.x - b0.t.x ) > xyzEps ) bits |= ANIM_TX;
			if( idMath::Fabs( cur.t.y - b0.t.y ) > xyzEps ) bits |= ANIM_TY;
			if( idMath::Fabs( cur.t.z - b0.t.z ) > xyzEps ) bits |= ANIM_TZ;
			if( idMath::Fabs( cur.q.x - b0.q.x ) > quatEps ) bits |= ANIM_QX;
			if( idMath::Fabs( cur.q.y - b0.q.y ) > quatEps ) bits |= ANIM_QY;
			if( idMath::Fabs( cur.q.z - b0.q.z ) > quatEps ) bits |= ANIM_QZ;
		}
		if( bits != 0 )
		{
			jointAnimBits[j] = bits;
			jointFirstComp[j] = numAnimatedComponents;
			if( bits & ANIM_TX ) numAnimatedComponents++;
			if( bits & ANIM_TY ) numAnimatedComponents++;
			if( bits & ANIM_TZ ) numAnimatedComponents++;
			if( bits & ANIM_QX ) numAnimatedComponents++;
			if( bits & ANIM_QY ) numAnimatedComponents++;
			if( bits & ANIM_QZ ) numAnimatedComponents++;
		}
	}

	const int JOINT_FRAME_PAD_LOCAL = 1;
	idList<float, TAG_MD5_ANIM> componentFrames;
	componentFrames.SetNum( numAnimatedComponents * numFrames + JOINT_FRAME_PAD_LOCAL );
	memset( componentFrames.Ptr(), 0, ( size_t )componentFrames.Num() * sizeof( float ) );

	for( int f = 0; f < numFrames; f++ )
	{
		float* dst = componentFrames.Ptr() + f * numAnimatedComponents;
		for( int j = 0; j < numJoints; j++ )
		{
			const int bits = jointAnimBits[j];
			if( bits == 0 )
			{
				continue;
			}
			const idJointQuat& cur = frameJoints[f * numJoints + j];
			float* p = dst + jointFirstComp[j];
			if( bits & ANIM_TX ) *p++ = cur.t.x;
			if( bits & ANIM_TY ) *p++ = cur.t.y;
			if( bits & ANIM_TZ ) *p++ = cur.t.z;
			if( bits & ANIM_QX ) *p++ = cur.q.x;
			if( bits & ANIM_QY ) *p++ = cur.q.y;
			if( bits & ANIM_QZ ) *p++ = cur.q.z;
		}
	}

	// Subtract root translation base offset & compute totaldelta identically to idMD5Anim::LoadAnim
	idVec3 totaldelta = vec3_origin;
	if( numAnimatedComponents > 0 )
	{
		float* rootComp = componentFrames.Ptr() + jointFirstComp[0];
		if( jointAnimBits[0] & ANIM_TX )
		{
			for( int f = 0; f < numFrames; f++ )
			{
				rootComp[numAnimatedComponents * f] -= baseFrame[0].t.x;
			}
			totaldelta.x = rootComp[numAnimatedComponents * ( numFrames - 1 )];
			rootComp++;
		}
		if( jointAnimBits[0] & ANIM_TY )
		{
			for( int f = 0; f < numFrames; f++ )
			{
				rootComp[numAnimatedComponents * f] -= baseFrame[0].t.y;
			}
			totaldelta.y = rootComp[numAnimatedComponents * ( numFrames - 1 )];
			rootComp++;
		}
		if( jointAnimBits[0] & ANIM_TZ )
		{
			for( int f = 0; f < numFrames; f++ )
			{
				rootComp[numAnimatedComponents * f] -= baseFrame[0].t.z;
			}
			totaldelta.z = rootComp[numAnimatedComponents * ( numFrames - 1 )];
		}
	}
	const idVec3 rootBaseT = baseFrame[0].t;
	baseFrame[0].t.Zero();

	// Adjust bounds so idMD5Anim::GetBounds (which subtracts post-origin component delta) aligns cleanly
	for( int f = 0; f < numFrames; f++ )
	{
		const idVec3 removedOffset = ( options != NULL && options->clearOrigin ) ? frameRootRawT[f] : rootBaseT;
		frameBounds[f][0] -= removedOffset;
		frameBounds[f][1] -= removedOffset;
	}

	// Resolve primary source metadata (sourceTimestamp, sourceLength, declSourceTimeStamp)
	resolvedFile_t srcLoc;
	memset( &srcLoc, 0, sizeof( srcLoc ) );
	const bool hasSrcLoc = ( fileSystem != NULL ) && fileSystem->LocateFile( gltfPath.c_str(), srcLoc, FSFLAG_SEARCH_DIRS );
	const ID_TIME_T writeSrcTs = hasSrcLoc
									 ? srcLoc.timestamp
									 : ( ( sourceTimeStamp > 0 && sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) ? sourceTimeStamp : 0 );
	const uint64_t writeSrcLen = hasSrcLoc ? ( uint64_t )srcLoc.length : 0ULL;
	const ID_TIME_T writeDeclTs = ( options != NULL && options->declSourceTimeStamp > 0 && options->declSourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP )
									  ? options->declSourceTimeStamp
									  : 0;

	// Serialize unified UBC1 'BANM' v102 stream via the shared idMD5Anim writer (zero duplicate codec)
	ubcAnimWriteInput_t writeIn{};
	writeIn.numFrames             = numFrames;
	writeIn.frameRate             = frameRate;
	writeIn.animLength            = animLength;
	writeIn.numJoints             = numJoints;
	writeIn.numAnimatedComponents = numAnimatedComponents;
	writeIn.jointFramePad         = JOINT_FRAME_PAD_LOCAL;
	writeIn.totaldelta            = totaldelta;
	writeIn.animFlags             = 0;
	writeIn.bounds                = frameBounds.Ptr();
	writeIn.jointNames            = jointNames.Ptr();
	writeIn.jointParents          = jointParents.Ptr();
	writeIn.jointAnimBits         = jointAnimBits.Ptr();
	writeIn.jointFirstComp        = jointFirstComp.Ptr();
	writeIn.baseFrame             = baseFrame.Ptr();
	writeIn.componentFrames       = componentFrames.Ptr();
	writeIn.sourceTimeStamp       = writeSrcTs;
	writeIn.sourceLength          = writeSrcLen;
	writeIn.declSourceTimeStamp   = writeDeclTs;

	idFile_Memory* file = new idFile_Memory();
	idStr writeErr;
	if( !idMD5Anim::WriteBinaryUBCToMemory( file, writeIn, &writeErr ) )
	{
		common->Warning( "idRenderModelGLTF::GetAnimBin: failed encoding UBC1 BANM v102 for '%s': %s",
						 animName.c_str(), writeErr.c_str() );
		delete file;
		return NULL;
	}
	common->UpdateLevelLoadPacifier();
	return file;
}

#endif // !defined( DMAP )

// ============================================================================
// Runtime Skinning, Instantiation & Inspection
// ============================================================================

void idRenderModelGLTF::DrawJoints( const struct renderEntity_s* ent, const viewDef_t* view )
{
#if !defined( DMAP )
	const int num = ent->numJoints;
	const idJointMat* joint = ent->joints;
	const idMD5Joint* md5Joint = md5joints.Ptr();
	for( int i = 0; i < num; i++, joint++, md5Joint++ )
	{
		idVec3 pos = ent->origin + joint->ToVec3() * ent->axis;
		if( md5Joint->parent != NULL )
		{
			int parentNum = ( int )( md5Joint->parent - md5joints.Ptr() );
			common->RW()->DebugLine( colorWhite, ent->origin + ent->joints[parentNum].ToVec3() * ent->axis, pos );
		}
		common->RW()->DebugLine( colorRed, pos, pos + joint->ToMat3()[0] * 2.0f * ent->axis );
		common->RW()->DebugLine( colorGreen, pos, pos + joint->ToMat3()[1] * 2.0f * ent->axis );
		common->RW()->DebugLine( colorBlue, pos, pos + joint->ToMat3()[2] * 2.0f * ent->axis );
	}

	idBounds bnds;
	bnds.FromTransformedBounds( ent->bounds, vec3_zero, ent->axis );
	common->RW()->DebugBounds( colorMagenta, bnds, ent->origin );

	if( ( r_jointNameScale.GetFloat() != 0.0f ) && ( bnds.Expand( 128.0f ).ContainsPoint( view->renderView.vieworg - ent->origin ) ) )
	{
		idVec3 offset( 0.0f, 0.0f, r_jointNameOffset.GetFloat() );
		float scale = r_jointNameScale.GetFloat();
		joint = ent->joints;
		for( int i = 0; i < num; i++, joint++ )
		{
			idVec3 pos = ent->origin + joint->ToVec3() * ent->axis;
			common->RW()->DrawText( md5joints[i].name, pos + offset, scale, colorWhite, view->renderView.viewaxis, 1 );
		}
	}
#endif
}

#if !defined( DMAP )
static void TransformVertsAndTangents_GLTF( idDrawVert* targetVerts, const int numVerts, const idDrawVert* baseVerts, const idJointMat* joints )
{
	for( int i = 0; i < numVerts; i++ )
	{
		const idDrawVert& base = baseVerts[i];

		const idJointMat& j0 = joints[base.color[0]];
		const idJointMat& j1 = joints[base.color[1]];
		const idJointMat& j2 = joints[base.color[2]];
		const idJointMat& j3 = joints[base.color[3]];

		const float w0 = base.color2[0] * ( 1.0f / 255.0f );
		const float w1 = base.color2[1] * ( 1.0f / 255.0f );
		const float w2 = base.color2[2] * ( 1.0f / 255.0f );
		const float w3 = base.color2[3] * ( 1.0f / 255.0f );

		idJointMat accum;
		idJointMat::Mul( accum, j0, w0 );
		idJointMat::Mad( accum, j1, w1 );
		idJointMat::Mad( accum, j2, w2 );
		idJointMat::Mad( accum, j3, w3 );

		targetVerts[i].xyz = accum * idVec4( base.xyz.x, base.xyz.y, base.xyz.z, 1.0f );
		targetVerts[i].SetNormal( accum * base.GetNormal() );
		targetVerts[i].SetTangent( accum * base.GetTangent() );
		targetVerts[i].tangent[3] = base.tangent[3];
	}
}
#endif

void idRenderModelGLTF::UpdateSurface( const struct renderEntity_s* ent, const idBounds& jointBounds,
									   const idJointMat* entJointsInverted, modelSurface_t* surf, const modelSurface_t& sourceSurf )
{
#if defined( DMAP )
	( void )ent;
	( void )jointBounds;
	( void )entJointsInverted;
	( void )surf;
	( void )sourceSurf;
#else
	( void )ent;

	int numVerts = sourceSurf.geometry->numVerts;
	idDrawVert* verts = sourceSurf.geometry->verts;

	if( surf->geometry != NULL )
	{
		if( surf->geometry->numVerts == numVerts && surf->geometry->numIndexes == sourceSurf.geometry->numIndexes )
		{
			R_FreeStaticTriSurfVertexCaches( surf->geometry );
		}
		else
		{
			R_FreeStaticTriSurf( surf->geometry );
			surf->geometry = R_AllocStaticTriSurf();
		}
	}
	else
	{
		surf->geometry = R_AllocStaticTriSurf();
	}

	srfTriangles_t* tri = surf->geometry;
	tri->referencedIndexes = true;
	tri->numIndexes = sourceSurf.geometry->numIndexes;
	tri->indexes = sourceSurf.geometry->indexes;
	tri->silIndexes = sourceSurf.geometry->silIndexes;
	tri->numMirroredVerts = sourceSurf.geometry->numMirroredVerts;
	tri->mirroredVerts = sourceSurf.geometry->mirroredVerts;
	tri->numDupVerts = sourceSurf.geometry->numDupVerts;
	tri->dupVerts = sourceSurf.geometry->dupVerts;
	tri->indexCache = sourceSurf.geometry->indexCache;
	tri->numVerts = numVerts;

#if !defined( DMAP )
	if( r_useGPUSkinning.GetBool() )
	{
		if( tri->verts != NULL && tri->verts != verts && !tri->referencedVerts )
		{
			R_FreeStaticTriSurfVerts( tri );
		}
		tri->verts = verts;
		tri->ambientCache = sourceSurf.geometry->ambientCache;
		tri->referencedVerts = true;
	}
	else
#endif
	{
		if( tri->verts == NULL || tri->verts == verts )
		{
			tri->verts = NULL;
			R_AllocStaticTriSurfVerts( tri, numVerts );
			assert( tri->verts != NULL );
			memcpy( tri->verts, verts, numVerts * sizeof( verts[0] ) );
			tri->referencedVerts = false;
		}
		TransformVertsAndTangents_GLTF( tri->verts, numVerts, verts, entJointsInverted );
	}
	tri->tangentsCalculated = true;
	tri->isAutoChunked = sourceSurf.geometry->isAutoChunked;
	tri->pprPlanarityCache = 0;
	tri->bounds = jointBounds;
#endif
}

#if !defined( DMAP )
static void CalculateJointBounds_GLTF( const idJointMat* entJoints, int numJoints, float expandDist, idBounds& bounds )
{
#if defined(USE_INTRINSICS_SSE)
	__m128 minX = _mm_set1_ps( idMath::INFINITUM );
	__m128 minY = _mm_set1_ps( idMath::INFINITUM );
	__m128 minZ = _mm_set1_ps( idMath::INFINITUM );
	__m128 maxX = _mm_set1_ps( -idMath::INFINITUM );
	__m128 maxY = _mm_set1_ps( -idMath::INFINITUM );
	__m128 maxZ = _mm_set1_ps( -idMath::INFINITUM );
	for( int i = 0; i < numJoints; i++ )
	{
		const idJointMat& joint = entJoints[i];
		__m128 x = _mm_load_ps( joint.ToFloatPtr() + 0 * 4 );
		__m128 y = _mm_load_ps( joint.ToFloatPtr() + 1 * 4 );
		__m128 z = _mm_load_ps( joint.ToFloatPtr() + 2 * 4 );
		minX = _mm_min_ps( minX, x );
		minY = _mm_min_ps( minY, y );
		minZ = _mm_min_ps( minZ, z );
		maxX = _mm_max_ps( maxX, x );
		maxY = _mm_max_ps( maxY, y );
		maxZ = _mm_max_ps( maxZ, z );
	}
	__m128 expand = _mm_splat_ps( _mm_load_ss( &expandDist ), 0 );
	minX = _mm_sub_ps( minX, expand );
	minY = _mm_sub_ps( minY, expand );
	minZ = _mm_sub_ps( minZ, expand );
	maxX = _mm_add_ps( maxX, expand );
	maxY = _mm_add_ps( maxY, expand );
	maxZ = _mm_add_ps( maxZ, expand );
	_mm_store_ss( bounds.ToFloatPtr() + 0, _mm_splat_ps( minX, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 1, _mm_splat_ps( minY, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 2, _mm_splat_ps( minZ, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 3, _mm_splat_ps( maxX, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 4, _mm_splat_ps( maxY, 3 ) );
	_mm_store_ss( bounds.ToFloatPtr() + 5, _mm_splat_ps( maxZ, 3 ) );
#else
	bounds.Clear();
	for( int i = 0; i < numJoints; i++ )
	{
		bounds.AddPoint( entJoints[i].GetTranslation() );
	}
	bounds.ExpandSelf( expandDist );
#endif
}
static void TransformJointsFast( idJointMat* __restrict outJoints, const int numJoints,
								 const idJointMat* __restrict inJoints1, const idJointMat* __restrict inJoints2 )
{
	float* outFloats = outJoints->ToFloatPtr();
	const float* inFloats1 = inJoints1->ToFloatPtr();
	const float* inFloats2 = inJoints2->ToFloatPtr();

	assert_16_byte_aligned( outFloats );
	assert_16_byte_aligned( inFloats1 );
	assert_16_byte_aligned( inFloats2 );

#if defined(USE_INTRINSICS_SSE)
	const __m128 mask_keep_last = __m128c( _mm_set_epi32( 0xFFFFFFFF, 0x00000000, 0x00000000, 0x00000000 ) );
	for( int i = 0; i < numJoints; i += 2, inFloats1 += 2 * 12, inFloats2 += 2 * 12, outFloats += 2 * 12 )
	{
		__m128 m1a0 = _mm_load_ps( inFloats1 + 0 * 12 + 0 );
		__m128 m1b0 = _mm_load_ps( inFloats1 + 0 * 12 + 4 );
		__m128 m1c0 = _mm_load_ps( inFloats1 + 0 * 12 + 8 );
		__m128 m1a1 = _mm_load_ps( inFloats1 + 1 * 12 + 0 );
		__m128 m1b1 = _mm_load_ps( inFloats1 + 1 * 12 + 4 );
		__m128 m1c1 = _mm_load_ps( inFloats1 + 1 * 12 + 8 );

		__m128 m2a0 = _mm_load_ps( inFloats2 + 0 * 12 + 0 );
		__m128 m2b0 = _mm_load_ps( inFloats2 + 0 * 12 + 4 );
		__m128 m2c0 = _mm_load_ps( inFloats2 + 0 * 12 + 8 );
		__m128 m2a1 = _mm_load_ps( inFloats2 + 1 * 12 + 0 );
		__m128 m2b1 = _mm_load_ps( inFloats2 + 1 * 12 + 4 );
		__m128 m2c1 = _mm_load_ps( inFloats2 + 1 * 12 + 8 );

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

		_mm_store_ps( outFloats + 0 * 12 + 0, rc0 );
		_mm_store_ps( outFloats + 0 * 12 + 4, rf0 );
		_mm_store_ps( outFloats + 0 * 12 + 8, ri0 );
		_mm_store_ps( outFloats + 1 * 12 + 0, rc1 );
		_mm_store_ps( outFloats + 1 * 12 + 4, rf1 );
		_mm_store_ps( outFloats + 1 * 12 + 8, ri1 );
	}
#else
	for( int i = 0; i < numJoints; i++ )
	{
		idJointMat::Multiply( outJoints[i], inJoints1[i], inJoints2[i] );
	}
#endif
}
#endif

idRenderModel* idRenderModelGLTF::InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel )
{
#if defined( DMAP )
	( void )ent;
	( void )view;
	( void )cachedModel;
	return NULL;
#else
	const bool skinProfile = ( R_SkinProfileFrontendMode() > 0 );
	skinInstScope_t skinScope( skinProfile );

	if( cachedModel != NULL && !r_useCachedDynamicModels.GetBool() )
	{
		delete cachedModel;
		cachedModel = NULL;
	}

	if( purged )
	{
		common->DWarning( "model %s instantiated while purged", Name() );
		LoadModel();
	}

	if( md5joints.Num() == 0 )
	{
		delete cachedModel;
		return NULL;
	}

	if( !ent->joints )
	{
		common->Printf( "idRenderModelGLTF::InstantiateDynamicModel: NULL joints on renderEntity for '%s'\n", Name() );
		delete cachedModel;
		return NULL;
	}
	else if( ent->numJoints != md5joints.Num() )
	{
		common->Printf( "idRenderModelGLTF::InstantiateDynamicModel: renderEntity has different number of joints than model for '%s'\n", Name() );
		delete cachedModel;
		return NULL;
	}

	idRenderModelStatic* staticModel;
	if( cachedModel != NULL )
	{
		assert( idStr::Icmp( cachedModel->Name(), GLTF_SnapshotName ) == 0 );
		staticModel = static_cast<idRenderModelStatic*>( cachedModel );
	}
	else
	{
		staticModel = new( TAG_MODEL ) idRenderModelStatic;
		staticModel->InitEmpty( GLTF_SnapshotName );
		staticModel->jointsInverted = NULL;
	}

	staticModel->bounds.Clear();

	if( r_showSkel.GetInteger() )
	{
		if( ( view != NULL ) && ( !r_skipSuppress.GetBool() || !ent->suppressSurfaceInViewID || ( ent->suppressSurfaceInViewID != view->renderView.viewID ) ) )
		{
			DrawJoints( ent, view );
		}

		if( r_showSkel.GetInteger() > 1 )
		{
			staticModel->InitEmpty( GLTF_SnapshotName );
			if( unlikely( skinProfile ) )
			{
				R_SkinProfileRecordInst( SKIN_INST_GLTF, 0, skinScope.Finish() );
			}
			return staticModel;
		}
	}

	const int numInvertedJoints = SIMD_ROUND_JOINTS( md5joints.Num() );
	if( staticModel->jointsInverted == NULL )
	{
		staticModel->numInvertedJoints = numInvertedJoints;
		staticModel->jointsInverted = ( idJointMat* )Mem_ClearedAlloc( numInvertedJoints * sizeof( idJointMat ), TAG_JOINTMAT );
		staticModel->jointsInvertedBuffer = 0;
	}
	else
	{
		assert( staticModel->numInvertedJoints == numInvertedJoints );
	}

	TransformJointsFast( staticModel->jointsInverted, md5joints.Num(), ent->joints, invertedDefaultPose.Ptr() );

	idBounds jointBounds;
	CalculateJointBounds_GLTF( ent->joints, md5joints.Num(), maxJointVertDist, jointBounds );

	const int numSrcSurfs = surfaces.Num();
	const int numStaticSurfs = staticModel->surfaces.Num();

	// Steady-state fast path: zero allocations when every source surface already maps 1:1 and stays active
	bool fastPath = ( numStaticSurfs == numSrcSurfs );
	for( int i = 0; fastPath && i < numSrcSurfs; i++ )
	{
		if( staticModel->surfaces[i].id != i )
		{
			fastPath = false;
			break;
		}
		const idMaterial* shader = R_RemapShaderBySkin( surfaces[i].shader, ent->customSkin, ent->customShader );
		if( !shader || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
		{
			fastPath = false;
			break;
		}
	}

	if( fastPath )
	{
		uint64 instVerts = 0;
		for( int i = 0; i < numSrcSurfs; i++ )
		{
			modelSurface_t* surf = &staticModel->surfaces[i];
			surf->shader = surfaces[i].shader;
			UpdateSurface( ent, jointBounds, staticModel->jointsInverted, surf, surfaces[i] );
			assert( surf->geometry != NULL );
			instVerts += ( uint64 )surf->geometry->numVerts;
			surf->geometry->staticModelWithJoints = staticModel;
		}
		if( numSrcSurfs > 0 )
		{
			staticModel->bounds = jointBounds;
		}
		staticModel->SetHasShadowProxySurfaces( hasShadowProxySurfaces );
		if( unlikely( skinProfile ) )
		{
			R_SkinProfileRecordInst( SKIN_INST_GLTF, instVerts, skinScope.Finish() );
		}
		return staticModel;
	}

	// General path (first instantiation or custom-skin visibility change): stack buffers with thread-safe R_FrameAlloc fallback (zero heap allocs)
	static const int STACK_SURFS = 64;
	int  surfIndexByIdStack[STACK_SURFS];
	byte keepSurfStack[STACK_SURFS];
	byte activeStack[STACK_SURFS];

	int*  surfIndexById = ( numSrcSurfs <= STACK_SURFS ) ? surfIndexByIdStack : ( int* )R_FrameAlloc( numSrcSurfs * ( int )sizeof( int ), FRAME_ALLOC_UNKNOWN );
	byte* keepSurf = ( numStaticSurfs <= STACK_SURFS ) ? keepSurfStack : ( byte* )R_FrameAlloc( numStaticSurfs * ( int )sizeof( byte ), FRAME_ALLOC_UNKNOWN );
	byte* active = ( numSrcSurfs <= STACK_SURFS ) ? activeStack : ( byte* )R_FrameAlloc( numSrcSurfs * ( int )sizeof( byte ), FRAME_ALLOC_UNKNOWN );

	for( int i = 0; i < numSrcSurfs; i++ )
	{
		surfIndexById[i] = -1;
	}
	for( int s = 0; s < numStaticSurfs; s++ )
	{
		keepSurf[s] = 1;
		const int id = staticModel->surfaces[s].id;
		if( id >= 0 && id < numSrcSurfs )
		{
			surfIndexById[id] = s;
		}
	}

	bool anyDeleted = false;
	for( int i = 0; i < numSrcSurfs; i++ )
	{
		const idMaterial* shader = R_RemapShaderBySkin( surfaces[i].shader, ent->customSkin, ent->customShader );
		if( !shader || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
		{
			active[i] = 0;
			const int s = surfIndexById[i];
			if( s >= 0 )
			{
				R_FreeStaticTriSurf( staticModel->surfaces[s].geometry );
				staticModel->surfaces[s].geometry = NULL;
				keepSurf[s] = 0;
				anyDeleted = true;
			}
		}
		else
		{
			active[i] = 1;
		}
	}

	if( anyDeleted )
	{
		int writeIdx = 0;
		for( int s = 0; s < numStaticSurfs; s++ )
		{
			if( !keepSurf[s] )
			{
				continue;
			}
			if( writeIdx != s )
			{
				staticModel->surfaces[writeIdx] = staticModel->surfaces[s];
			}
			writeIdx++;
		}
		staticModel->surfaces.SetNum( writeIdx );

		for( int i = 0; i < numSrcSurfs; i++ )
		{
			surfIndexById[i] = -1;
		}
		for( int s = 0; s < staticModel->surfaces.Num(); s++ )
		{
			const int id = staticModel->surfaces[s].id;
			if( id >= 0 && id < numSrcSurfs )
			{
				surfIndexById[id] = s;
			}
		}
	}

	uint64 instVerts = 0;
	for( int i = 0; i < numSrcSurfs; i++ )
	{
		if( !active[i] )
		{
			continue;
		}

		modelSurface_t* surf;
		const int surfaceNum = surfIndexById[i];
		if( surfaceNum >= 0 )
		{
			surf = &staticModel->surfaces[surfaceNum];
		}
		else
		{
			surf = &staticModel->surfaces.Alloc();
			surf->geometry = NULL;
			surf->id = i;
		}
		surf->shader = surfaces[i].shader;

		UpdateSurface( ent, jointBounds, staticModel->jointsInverted, surf, surfaces[i] );
		assert( surf->geometry != NULL );
		instVerts += ( uint64 )surf->geometry->numVerts;
		surf->geometry->staticModelWithJoints = staticModel;
		staticModel->bounds.AddBounds( surf->geometry->bounds );
	}

	staticModel->SetHasShadowProxySurfaces( hasShadowProxySurfaces );
	if( unlikely( skinProfile ) )
	{
		R_SkinProfileRecordInst( SKIN_INST_GLTF, instVerts, skinScope.Finish() );
	}
	return staticModel;
#endif
}
