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
#if !defined( DMAP )
	#include "../d3xp/anim/Anim.h"
	extern idAnimManager animationLib;
#endif

#include "cgltf.h"

#include <cmath>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

idCVar r_useCachedDynamicModels( "r_useCachedDynamicModels", "1", CVAR_RENDERER | CVAR_BOOL, "cache snapshots of dynamic models" );
idCVar gltf_animSampleRate( "gltf_animSampleRate", "24", CVAR_SYSTEM | CVAR_INTEGER | CVAR_NEW, "Default sample rate when converting glTF animations without clip fps metadata" );
idCVar gltf_forceBspMeshTexture( "gltf_forceBspMeshTexture", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_NEW, "Replace glTF material names with test wall texture" );

static const byte GLMB_VERSION = 109;	// 109: skinned vertices and the inverted default pose from the inverse bind matrices
static const unsigned int GLMB_MAGIC = ( 'M' << 24 ) | ( 'L' << 16 ) | ( 'G' << 8 ) | GLMB_VERSION;
static const char* GLTF_SnapshotName = "_GLTF_Snapshot_";

static void StripGltfOptionsSuffix( idStr& path )
{
	int atPos = path.Find( '@' );
	if( atPos > 0 )
	{
		int slashPos = path.Last( '/' );
		int hashPos = path.Find( '#' );
		if( atPos > slashPos && ( hashPos < 0 || atPos > hashPos ) )
		{
			path = path.Left( atPos );
		}
	}
}

#if !defined( DMAP )
extern idCVar r_useGPUSkinning;
#endif

// ============================================================================
// Virtual Filesystem Bridge for cgltf
// ============================================================================

static cgltf_result VfsCgltfRead( const cgltf_memory_options* memOpts, const cgltf_file_options* /*fileOpts*/,
								  const char* path, cgltf_size* size, void** data )
{
	if( !path || !path[0] || !data )
	{
		return cgltf_result_file_not_found;
	}

	idFileLocal file( fileSystem->OpenFileRead( path ) );
	if( file == NULL )
	{
		return cgltf_result_file_not_found;
	}

	const int fileLen = file->Length();
	if( fileLen <= 0 )
	{
		return cgltf_result_file_not_found;
	}

	if( size && *size != 0 && ( cgltf_size )fileLen < *size )
	{
		return cgltf_result_data_too_short;
	}

	const cgltf_size readLen = ( size && *size != 0 ) ? *size : ( cgltf_size )fileLen;
	void* ( *allocFn )( void*, cgltf_size ) = ( memOpts && memOpts->alloc ) ? memOpts->alloc : NULL;
	void ( *freeFn )( void*, void* ) = ( memOpts && memOpts->free ) ? memOpts->free : NULL;
	void* buf = allocFn ? allocFn( memOpts->user_data, readLen ) : malloc( ( size_t )readLen );
	if( !buf )
	{
		return cgltf_result_out_of_memory;
	}

	if( file->Read( buf, ( int )readLen ) != ( int )readLen )
	{
		if( freeFn )
		{
			freeFn( memOpts->user_data, buf );
		}
		else
		{
			free( buf );
		}
		return cgltf_result_io_error;
	}

	if( size )
	{
		*size = readLen;
	}
	*data = buf;
	return cgltf_result_success;
}

static bool LoadCgltfFromVfs( const char* gltfPath, cgltf_data** outData )
{
	*outData = NULL;
	if( !gltfPath || !gltfPath[0] )
	{
		return false;
	}

	cgltf_options opts;
	memset( &opts, 0, sizeof( opts ) );
	opts.file.read = VfsCgltfRead;

	cgltf_result res = cgltf_parse_file( &opts, gltfPath, outData );
	if( res != cgltf_result_success || *outData == NULL )
	{
		common->Warning( "cgltf_parse_file failed for '%s' (err %d)", gltfPath, ( int )res );
		if( *outData != NULL )
		{
			cgltf_free( *outData );
			*outData = NULL;
		}
		return false;
	}

	if( ( *outData )->extensions_required_count > 0 )
	{
		for( cgltf_size e = 0; e < ( *outData )->extensions_required_count; e++ )
		{
			const char* extName = ( *outData )->extensions_required[e];
			if( extName != NULL )
			{
				common->Warning( "idRenderModelGLTF: '%s' requires unsupported glTF extension '%s'", gltfPath, extName );
			}
		}
		cgltf_free( *outData );
		*outData = NULL;
		return false;
	}

	res = cgltf_load_buffers( &opts, *outData, gltfPath );
	if( res != cgltf_result_success )
	{
		common->Warning( "cgltf_load_buffers failed for '%s' (err %d)", gltfPath, ( int )res );
		cgltf_free( *outData );
		*outData = NULL;
		return false;
	}

	res = cgltf_validate( *outData );
	if( res != cgltf_result_success )
	{
		common->Warning( "cgltf_validate failed for '%s' (err %d)", gltfPath, ( int )res );
		cgltf_free( *outData );
		*outData = NULL;
		return false;
	}

	return true;
}

static ID_TIME_T ComputeSourceTimestampFromCgltf( const char* gltfPath, const cgltf_data* data )
{
	if( !gltfPath || !gltfPath[0] )
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	ID_TIME_T maxTs = fileSystem->GetTimestamp( gltfPath );
	if( maxTs == FILE_NOT_FOUND_TIMESTAMP || data == NULL )
	{
		return maxTs;
	}
	idStrStatic< MAX_OSPATH > baseDir = gltfPath;
	baseDir.StripFilename();
	for( cgltf_size b = 0; b < data->buffers_count; b++ )
	{
		const char* uri = data->buffers[b].uri;
		if( uri != NULL && uri[0] != '\0' && idStr::Icmpn( uri, "data:", 5 ) != 0 )
		{
			idStrStatic< MAX_OSPATH > bufPath = baseDir;
			bufPath.AppendPath( uri );
			ID_TIME_T bTs = fileSystem->GetTimestamp( bufPath.c_str() );
			if( bTs != FILE_NOT_FOUND_TIMESTAMP && bTs > maxTs )
			{
				maxTs = bTs;
			}
		}
	}
	return maxTs;
}

ID_TIME_T idRenderModelGLTF::GetSourceTimestamp( const char* gltfPath )
{
	if( !gltfPath || !gltfPath[0] )
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	ID_TIME_T maxTs = fileSystem->GetTimestamp( gltfPath );
	if( maxTs == FILE_NOT_FOUND_TIMESTAMP )
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	idStrStatic< 16 > ext;
	idStrStatic< MAX_OSPATH >( gltfPath ).ExtractFileExtension( ext );
	if( ext.Icmp( "gltf" ) == 0 )
	{
		cgltf_options opts;
		memset( &opts, 0, sizeof( opts ) );
		opts.file.read = VfsCgltfRead;
		cgltf_data* data = NULL;
		if( cgltf_parse_file( &opts, gltfPath, &data ) == cgltf_result_success && data != NULL )
		{
			maxTs = ComputeSourceTimestampFromCgltf( gltfPath, data );
			cgltf_free( data );
		}
	}
	return maxTs;
}

// ============================================================================
// Coordinate Space, Matrix & Quaternion Helpers
// ============================================================================

static idMat4 ColumnMajorToIdMat4( const cgltf_float m[16] )
{
	return idMat4(
		m[0], m[4], m[8],  m[12],
		m[1], m[5], m[9],  m[13],
		m[2], m[6], m[10], m[14],
		m[3], m[7], m[11], m[15] );
}

static idQuat GltfQuatToDoom( const float qx, const float qy, const float qz, const float qw )
{
	// Doom idQuat(dx, dy, dz, dw).ToMat3() equals glTF quaternion (-dx, -dy, -dz, dw)
	idQuat q( -qx, -qy, -qz, qw );
	float len = q.Length();
	if( len > 1e-8f )
	{
		q *= ( 1.0f / len );
	}
	else
	{
		q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
	}
	return q;
}

static idQuat CanonicalizePositiveW( const idQuat& inQ )
{
	idQuat q = inQ;
	float len = q.Length();
	if( len > 1e-8f )
	{
		q *= ( 1.0f / len );
	}
	else
	{
		q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
	}
	if( q.w < 0.0f )
	{
		q.x = -q.x;
		q.y = -q.y;
		q.z = -q.z;
		q.w = -q.w;
	}
	return q;
}

static void ComputeGlobalTransform( const idImportOptions* opts, idMat4& outFullTransform, idMat3& outRotMat, float& outScale )
{
	outRotMat = idAngles( 0.0f, 0.0f, 90.0f ).ToMat3();
	outScale = 1.0f;

	if( opts != NULL )
	{
		if( opts->reOrient != ang_zero )
		{
			outRotMat = opts->reOrient.ToMat3();
		}
		else if( opts->rotate != 0.0f )
		{
			outRotMat = idAngles( 0.0f, opts->rotate, 90.0f ).ToMat3();
		}

		if( opts->scale != 0.0f )
		{
			outScale = opts->scale;
		}
	}

	idMat3 scaleMat( outScale, 0.0f, 0.0f,
					 0.0f, outScale, 0.0f,
					 0.0f, 0.0f, outScale );
	outFullTransform = idMat4( outRotMat * scaleMat, vec3_origin );
}

// M4: how far a glTF node's world transform is from rigid: the largest | column length - 1 |. md5 joints are rigid
// ( idJointQuat ), so OrthonormalizeToRigidJointMat drops any scale; the loader warns once per model and once per anim
static float GltfScaleDeviation( const idMat4& m, float& outScale )
{
	float worst = 0.0f;
	outScale = 1.0f;
	for( int c = 0; c < 3; c++ )
	{
		const float len = idVec3( m[0][c], m[1][c], m[2][c] ).Length();
		if( idMath::Fabs( len - 1.0f ) > worst )
		{
			worst = idMath::Fabs( len - 1.0f );
			outScale = len;
		}
	}
	return worst;
}

static const float GLTF_SCALE_WARN_EPSILON = 1e-3f;

static idJointMat OrthonormalizeToRigidJointMat( const idMat4& m, float* outAvgScale = NULL )
{
	idVec3 c0( m[0][0], m[1][0], m[2][0] );
	idVec3 c1( m[0][1], m[1][1], m[2][1] );
	idVec3 c2( m[0][2], m[1][2], m[2][2] );

	float l0 = c0.Length();
	float l1 = c1.Length();
	float l2 = c2.Length();
	if( outAvgScale != NULL )
	{
		*outAvgScale = ( l0 + l1 + l2 ) / 3.0f;
	}

	idVec3 e0 = ( l0 > 1e-8f ) ? ( c0 / l0 ) : idVec3( 1.0f, 0.0f, 0.0f );
	idVec3 ortho1 = c1 - e0 * ( e0 * c1 );
	float lo1 = ortho1.Length();
	idVec3 e1;
	if( lo1 > 1e-6f )
	{
		e1 = ortho1 / lo1;
	}
	else
	{
		idVec3 axis = ( idMath::Fabs( e0.x ) < 0.9f ) ? idVec3( 1.0f, 0.0f, 0.0f ) : idVec3( 0.0f, 1.0f, 0.0f );
		e1 = axis - e0 * ( e0 * axis );
		e1.Normalize();
	}
	idVec3 e2 = e0.Cross( e1 );
	e2.Normalize();

	idJointMat jm;
	float* dst = jm.ToFloatPtr();
	dst[0 * 4 + 0] = e0.x; dst[0 * 4 + 1] = e1.x; dst[0 * 4 + 2] = e2.x; dst[0 * 4 + 3] = m[0][3];
	dst[1 * 4 + 0] = e0.y; dst[1 * 4 + 1] = e1.y; dst[1 * 4 + 2] = e2.y; dst[1 * 4 + 3] = m[1][3];
	dst[2 * 4 + 0] = e0.z; dst[2 * 4 + 1] = e1.z; dst[2 * 4 + 2] = e2.z; dst[2 * 4 + 3] = m[2][3];
	return jm;
}

static void ComputeNormalMatrixInverseTranspose( const idMat4& m, idMat4& outNormalMat4, float& outDet )
{
	const float a00 = m[0][0], a01 = m[0][1], a02 = m[0][2];
	const float a10 = m[1][0], a11 = m[1][1], a12 = m[1][2];
	const float a20 = m[2][0], a21 = m[2][1], a22 = m[2][2];

	const float c00 =  ( a11 * a22 - a12 * a21 );
	const float c01 = -( a10 * a22 - a12 * a20 );
	const float c02 =  ( a10 * a21 - a11 * a20 );
	const float c10 = -( a01 * a22 - a02 * a21 );
	const float c11 =  ( a00 * a22 - a02 * a20 );
	const float c12 = -( a00 * a21 - a01 * a20 );
	const float c20 =  ( a01 * a12 - a02 * a11 );
	const float c21 = -( a00 * a12 - a02 * a10 );
	const float c22 =  ( a00 * a11 - a01 * a10 );

	outDet = a00 * c00 + a01 * c01 + a02 * c02;
	float invDet = ( idMath::Fabs( outDet ) > 1e-12f ) ? ( 1.0f / outDet ) : 1.0f;

	outNormalMat4 = idMat4(
		c00 * invDet, c01 * invDet, c02 * invDet, 0.0f,
		c10 * invDet, c11 * invDet, c12 * invDet, 0.0f,
		c20 * invDet, c21 * invDet, c22 * invDet, 0.0f,
		0.0f,         0.0f,         0.0f,         1.0f );
}

// ============================================================================
// Node Lookup, Extras JSON & Skeleton Helpers
// ============================================================================

static int FindNodeIndex( const cgltf_data* data, const cgltf_node* node )
{
	if( !data || !node || !data->nodes )
	{
		return -1;
	}
	ptrdiff_t idx = node - data->nodes;
	if( idx < 0 || ( cgltf_size )idx >= data->nodes_count )
	{
		return -1;
	}
	return ( int )idx;
}

static const cgltf_node* FindNodeByName( const cgltf_data* data, const char* name )
{
	if( !data || !name || !name[0] )
	{
		return NULL;
	}
	for( cgltf_size i = 0; i < data->nodes_count; i++ )
	{
		if( data->nodes[i].name && idStr::Icmp( data->nodes[i].name, name ) == 0 )
		{
			return &data->nodes[i];
		}
	}
	return NULL;
}

static void CollectSubtreeMeshes_r( const cgltf_node* node, idList<const cgltf_node*>& outNodes )
{
	if( !node )
	{
		return;
	}
	if( node->mesh != NULL )
	{
		outNodes.AddUnique( node );
	}
	for( cgltf_size i = 0; i < node->children_count; i++ )
	{
		CollectSubtreeMeshes_r( node->children[i], outNodes );
	}
}

static bool SubtreeContainsNode( const cgltf_node* root, const cgltf_node* target )
{
	if( root == target )
	{
		return true;
	}
	for( cgltf_size i = 0; i < root->children_count; i++ )
	{
		if( SubtreeContainsNode( root->children[i], target ) )
		{
			return true;
		}
	}
	return false;
}

static const cgltf_skin* FindSkinByArmatureName( const cgltf_data* data, const char* armatureName )
{
	if( !data || !armatureName || !armatureName[0] )
	{
		return NULL;
	}
	for( cgltf_size s = 0; s < data->skins_count; s++ )
	{
		const cgltf_skin* sk = &data->skins[s];
		if( ( sk->name && idStr::Icmp( sk->name, armatureName ) == 0 ) ||
			( sk->skeleton && sk->skeleton->name && idStr::Icmp( sk->skeleton->name, armatureName ) == 0 ) )
		{
			return sk;
		}
	}
	return NULL;
}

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

static const cgltf_skin* FindSkinForSubtree( const cgltf_data* data, const cgltf_node* root )
{
	for( cgltf_size i = 0; i < data->nodes_count; i++ )
	{
		const cgltf_node* n = &data->nodes[i];
		if( n->skin != NULL && ( root == NULL || SubtreeContainsNode( root, n ) ) )
		{
			return n->skin;
		}
	}
	return NULL;
}

struct gltfJointEntry_t
{
	idStr				name;
	idStr				sourceNodeName;
	const cgltf_node*	node;
	int					parentIdx;
	int					skinJointIdx;
};

static bool MatchesKeepList( const cgltf_data* data, const idStrList& keepList, idList<gltfJointEntry_t>& joints )
{
	if( keepList.Num() == 0 )
	{
		return true;
	}

	idList<bool> keepMask;
	keepMask.SetNum( joints.Num() );
	for( int i = 0; i < joints.Num(); i++ )
	{
		keepMask[i] = false;
	}

	for( int i = 0; i < keepList.Num(); i++ )
	{
		bool parentWildcard = false;
		bool childWildcard = false;
		if( keepList[i] == "*" )
		{
			parentWildcard = true;
			i++;
			if( i >= keepList.Num() )
			{
				break;
			}
		}
		const idStr& targetName = keepList[i];
		if( i + 1 < keepList.Num() && keepList[i + 1] == "*" )
		{
			childWildcard = true;
			i++;
		}

		for( int j = 0; j < joints.Num(); j++ )
		{
			if( idStr::Icmp( joints[j].name.c_str(), targetName.c_str() ) != 0 )
			{
				continue;
			}
			keepMask[j] = true;
			if( parentWildcard )
			{
				int p = joints[j].parentIdx;
				while( p >= 0 )
				{
					keepMask[p] = true;
					p = joints[p].parentIdx;
				}
			}
			if( childWildcard )
			{
				idList<bool> descMask;
				descMask.SetNum( joints.Num() );
				for( int k = 0; k < joints.Num(); k++ )
				{
					descMask[k] = ( k == j );
				}
				bool changed = true;
				while( changed )
				{
					changed = false;
					for( int k = 0; k < joints.Num(); k++ )
					{
						if( !descMask[k] && joints[k].parentIdx >= 0 && descMask[joints[k].parentIdx] )
						{
							descMask[k] = true;
							keepMask[k] = true;
							changed = true;
						}
					}
				}
			}
		}
	}

	idList<int> oldToNew;
	oldToNew.SetNum( joints.Num() );
	idList<gltfJointEntry_t> filtered;
	for( int i = 0; i < joints.Num(); i++ )
	{
		if( keepMask[i] )
		{
			oldToNew[i] = filtered.Num();
			filtered.Append( joints[i] );
		}
		else
		{
			oldToNew[i] = -1;
		}
	}
	for( int i = 0; i < filtered.Num(); i++ )
	{
		int p = filtered[i].parentIdx;
		while( p >= 0 && oldToNew[p] < 0 )
		{
			p = joints[p].parentIdx;
		}
		filtered[i].parentIdx = ( p >= 0 ) ? oldToNew[p] : -1;
	}
	joints = filtered;
	return joints.Num() > 0;
}

static void TopologicalSortJoints( idList<gltfJointEntry_t>& joints, int* oldToNewOut = NULL )
{
	const int n = joints.Num();
	if( n <= 1 )
	{
		if( oldToNewOut )
		{
			for( int i = 0; i < n; i++ )
			{
				oldToNewOut[i] = i;
			}
		}
		return;
	}

	idList<int> oldToNew;
	oldToNew.SetNum( n );
	for( int i = 0; i < n; i++ )
	{
		oldToNew[i] = -1;
	}

	idList<gltfJointEntry_t> sorted;
	sorted.SetGranularity( 1 );

	while( sorted.Num() < n )
	{
		bool progressed = false;
		for( int i = 0; i < n; i++ )
		{
			if( oldToNew[i] != -1 )
			{
				continue;
			}
			int p = joints[i].parentIdx;
			if( p < 0 || p >= n || oldToNew[p] != -1 )
			{
				oldToNew[i] = sorted.Num();
				sorted.Append( joints[i] );
				progressed = true;
			}
		}
		if( !progressed )
		{
			// Break any malformed cycle safely
			for( int i = 0; i < n; i++ )
			{
				if( oldToNew[i] == -1 )
				{
					oldToNew[i] = sorted.Num();
					gltfJointEntry_t e = joints[i];
					e.parentIdx = -1;
					sorted.Append( e );
					break;
				}
			}
		}
	}

	for( int i = 0; i < n; i++ )
	{
		int oldP = sorted[i].parentIdx;
		sorted[i].parentIdx = ( oldP >= 0 && oldP < n ) ? oldToNew[oldP] : -1;
		if( sorted[i].parentIdx == i )
		{
			sorted[i].parentIdx = -1;
		}
	}

	joints = sorted;
	if( oldToNewOut )
	{
		for( int i = 0; i < n; i++ )
		{
			oldToNewOut[i] = oldToNew[i];
		}
	}
}

static bool ParseClipExtrasFromJson( const cgltf_data* data, const char* clipName, float& outFps, int& outFrames, bool* outLegacyDoomTangents = NULL )
{
	outFps = 0.0f;
	outFrames = 0;
	if( outLegacyDoomTangents != NULL )
	{
		*outLegacyDoomTangents = false;
	}
	if( !data || data->asset.extras.end_offset <= data->asset.extras.start_offset )
	{
		return false;
	}

	cgltf_size jsonSize = 0;
	if( cgltf_copy_extras_json( data, &data->asset.extras, NULL, &jsonSize ) != cgltf_result_success || jsonSize <= 1 )
	{
		return false;
	}

	idTempArray<char> jsonBuf( ( int )jsonSize + 1 );
	if( cgltf_copy_extras_json( data, &data->asset.extras, jsonBuf.Ptr(), &jsonSize ) != cgltf_result_success )
	{
		return false;
	}
	jsonBuf[( int )jsonSize] = '\0';
	const char* p = jsonBuf.Ptr();

	auto skipWs = [&]( const char*& c )
	{
		while( *c == ' ' || *c == '\t' || *c == '\r' || *c == '\n' )
		{
			c++;
		}
	};

	auto readJsonStr = [&]( const char*& c, idStr& outStr ) -> bool
	{
		skipWs( c );
		if( *c != '"' )
		{
			return false;
		}
		c++;
		outStr.Clear();
		while( *c != '\0' && *c != '"' )
		{
			if( *c == '\\' && c[1] != '\0' )
			{
				c++;
			}
			outStr.Append( *c++ );
		}
		if( *c == '"' )
		{
			c++;
			return true;
		}
		return false;
	};

	auto skipJsonVal = [&]( const char*& c )
	{
		skipWs( c );
		if( *c == '"' )
		{
			idStr tmp;
			readJsonStr( c, tmp );
			return;
		}
		if( *c == '{' || *c == '[' )
		{
			int depth = 0;
			bool inStr = false;
			while( *c != '\0' )
			{
				if( *c == '\\' && inStr && c[1] != '\0' )
				{
					c += 2;
					continue;
				}
				if( *c == '"' )
				{
					inStr = !inStr;
				}
				else if( !inStr )
				{
					if( *c == '{' || *c == '[' ) depth++;
					else if( *c == '}' || *c == ']' )
					{
						depth--;
						if( depth <= 0 )
						{
							c++;
							return;
						}
					}
				}
				c++;
			}
			return;
		}
		while( *c != '\0' && *c != ',' && *c != '}' && *c != ']' && *c != ' ' && *c != '\t' && *c != '\r' && *c != '\n' )
		{
			c++;
		}
	};

	auto parseNumber = [&]( const char*& c ) -> float
	{
		skipWs( c );
		char* endp = NULL;
		float v = ( float )strtod( c, &endp );
		if( endp != c )
		{
			c = endp;
		}
		else
		{
			skipJsonVal( c );
		}
		return v;
	};

	skipWs( p );
	if( *p != '{' )
	{
		return false;
	}
	p++;
	bool foundClip = false;
	while( *p != '\0' )
	{
		skipWs( p );
		if( *p == '}' )
		{
			break;
		}
		idStr key;
		if( !readJsonStr( p, key ) )
		{
			break;
		}
		skipWs( p );
		if( *p != ':' )
		{
			break;
		}
		p++;
		skipWs( p );

		if( key == "rbdoom_legacy_tangents" )
		{
			skipWs( p );
			if( idStr::Cmpn( p, "true", 4 ) == 0 )
			{
				if( outLegacyDoomTangents != NULL ) *outLegacyDoomTangents = true;
				p += 4;
			}
			else
			{
				skipJsonVal( p );
			}
		}
		else if( key == "rbdoom_fps" )
		{
			float v = parseNumber( p );
			if( std::isfinite( v ) && v > 0.0f && outFps <= 0.0f )
			{
				outFps = idMath::ClampFloat( 1.0f, 1000.0f, v );
			}
		}
		else if( key == "rbdoom_clips" && *p == '{' && clipName && clipName[0] )
		{
			p++;
			while( *p != '\0' )
			{
				skipWs( p );
				if( *p == '}' )
				{
					p++;
					break;
				}
				idStr cname;
				if( !readJsonStr( p, cname ) )
				{
					break;
				}
				skipWs( p );
				if( *p != ':' )
				{
					break;
				}
				p++;
				skipWs( p );
				if( cname == clipName && *p == '{' )
				{
					p++;
					while( *p != '\0' )
					{
						skipWs( p );
						if( *p == '}' )
						{
							p++;
							break;
						}
						idStr ck;
						if( !readJsonStr( p, ck ) )
						{
							break;
						}
						skipWs( p );
						if( *p != ':' )
						{
							break;
						}
						p++;
						if( ck == "fps" )
						{
							float v = parseNumber( p );
							if( std::isfinite( v ) && v > 0.0f )
							{
								outFps = idMath::ClampFloat( 1.0f, 1000.0f, v );
							}
						}
						else if( ck == "frames" )
						{
							float v = parseNumber( p );
							if( std::isfinite( v ) && v >= 1.0f )
							{
								outFrames = ( int )Min( v, 1000000.0f );
							}
						}
						else
						{
							skipJsonVal( p );
						}
						skipWs( p );
						if( *p == ',' ) p++;
					}
					foundClip = ( outFps > 0.0f || outFrames > 0 );
					if( foundClip ) return true;
				}
				else
				{
					skipJsonVal( p );
				}
				skipWs( p );
				if( *p == ',' ) p++;
			}
		}
		else
		{
			skipJsonVal( p );
		}
		skipWs( p );
		if( *p == ',' ) p++;
	}

	return outFps > 0.0f;
}

// ============================================================================
// Mesh & Primitive Ingestion
// ============================================================================

struct gltfStagingGroup_t
{
	idList<idDrawVert, TAG_MODEL>	verts;
	idList<int, TAG_MODEL>			indexes;
	const idMaterial*				shader;
	bool							generateNormals;
	bool							hasTangents;
};

static int GetGltfStagingGroup( idList<gltfStagingGroup_t, TAG_MODEL>& groups, idHashIndex& shaderHash,
								 const idMaterial* shader, bool generateNormals, bool mergeGroups )
{
	if( mergeGroups && !shader->IsDiscrete() )
	{
		const int key = ( int )( ( uintptr_t )shader ^ ( ( uintptr_t )shader >> 16 ) );
		for( int i = shaderHash.First( key ); i != -1; i = shaderHash.Next( i ) )
		{
			if( groups[i].shader == shader && groups[i].generateNormals == generateNormals )
			{
				return i;
			}
		}
		const int index = groups.Num();
		gltfStagingGroup_t& group = groups.Alloc();
		group.shader = shader;
		group.generateNormals = generateNormals;
		group.hasTangents = true;
		shaderHash.Add( key, index );
		return index;
	}

	const int index = groups.Num();
	gltfStagingGroup_t& group = groups.Alloc();
	group.shader = shader;
	group.generateNormals = generateNormals;
	group.hasTangents = true;
	return index;
}

static const cgltf_accessor* FindPrimAttribute( const cgltf_primitive* prim, cgltf_attribute_type type, cgltf_int index = 0 )
{
	for( cgltf_size i = 0; i < prim->attributes_count; i++ )
	{
		if( prim->attributes[i].type == type && prim->attributes[i].index == index )
		{
			return prim->attributes[i].data;
		}
	}
	return NULL;
}

static byte Float01ToByte( float v )
{
	if( v <= 0.0f )
	{
		return 0;
	}
	if( v >= 1.0f )
	{
		return 255;
	}
	return ( byte )idMath::Ftoi( v * 255.0f + 0.5f );
}

static void AppendCgltfPrimitiveToStaging( const char* debugModelName, const cgltf_primitive* prim, const idMat4& transform, bool isSkinned,
										   const idList<int>* skinToDoomJoint, const idList<idMat4>* skinBindDoom,
										   int fallbackJoint, int numTargetJoints,
										   idList<gltfStagingGroup_t, TAG_MODEL>& groups, idHashIndex& shaderHash,
										   bool mergeGroups,
										   int* outClampedJointRefs = NULL, int* outMaxClampedJoint = NULL )
{
	if( prim->type != cgltf_primitive_type_triangles )
	{
		common->Warning( "idRenderModelGLTF: skipping non-triangle primitive (mode %d) in '%s'", ( int )prim->type, debugModelName ? debugModelName : "" );
		return;
	}

	const cgltf_accessor* posAcc = FindPrimAttribute( prim, cgltf_attribute_type_position, 0 );
	if( posAcc == NULL || posAcc->count == 0 )
	{
		return;
	}
	if( posAcc->count > ( cgltf_size )10000000 )
	{
		common->Warning( "idRenderModelGLTF: primitive vertex count %llu exceeds limit in '%s'", ( unsigned long long )posAcc->count, debugModelName ? debugModelName : "" );
		return;
	}
	const cgltf_size rawIdxCount = ( prim->indices != NULL ) ? prim->indices->count : posAcc->count;
	if( rawIdxCount > ( cgltf_size )30000000 )
	{
		common->Warning( "idRenderModelGLTF: primitive index count %llu exceeds limit in '%s'", ( unsigned long long )rawIdxCount, debugModelName ? debugModelName : "" );
		return;
	}

	auto validAttr = [&]( const cgltf_accessor* acc ) -> const cgltf_accessor*
	{
		return ( acc != NULL && acc->count >= posAcc->count ) ? acc : NULL;
	};

	const cgltf_accessor* nrmAcc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_normal, 0 ) );
	const cgltf_accessor* uv0Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_texcoord, 0 ) );
	const cgltf_accessor* tanAcc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_tangent, 0 ) );
	const cgltf_accessor* colAcc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_color, 0 ) );
	const cgltf_accessor* jnt0Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_joints, 0 ) );
	const cgltf_accessor* wgt0Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_weights, 0 ) );
	const cgltf_accessor* jnt1Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_joints, 1 ) );
	const cgltf_accessor* wgt1Acc = validAttr( FindPrimAttribute( prim, cgltf_attribute_type_weights, 1 ) );

	const idMaterial* shader = NULL;
	if( !gltf_forceBspMeshTexture.GetBool() && prim->material != NULL && prim->material->name != NULL && prim->material->name[0] != '\0' )
	{
		shader = declManager->FindMaterial( prim->material->name );
	}
	else if( gltf_forceBspMeshTexture.GetBool() )
	{
		shader = declManager->FindMaterial( "textures/base_wall/snpanel2rust" );
	}
	else
	{
		shader = declManager->FindMaterial( "_default" );
	}

	const int groupNum = GetGltfStagingGroup( groups, shaderHash, shader, ( nrmAcc == NULL ), mergeGroups );
	gltfStagingGroup_t& group = groups[groupNum];

	idList<float> sparsePos, sparseNrm, sparseUv0, sparseTan, sparseCol, sparseWgt0, sparseWgt1, sparseJnt0, sparseJnt1;
	auto unpackSparse = [&]( const cgltf_accessor* acc, idList<float>& buf )
	{
		if( acc != NULL && acc->is_sparse && acc->count > 0 )
		{
			const cgltf_size comps = cgltf_num_components( acc->type );
			buf.SetNum( ( int )( acc->count * comps ) );
			if( cgltf_accessor_unpack_floats( acc, buf.Ptr(), ( cgltf_size )buf.Num() ) == 0 )
			{
				buf.Clear();
			}
		}
	};
	unpackSparse( posAcc, sparsePos );
	unpackSparse( nrmAcc, sparseNrm );
	unpackSparse( uv0Acc, sparseUv0 );
	unpackSparse( tanAcc, sparseTan );
	unpackSparse( colAcc, sparseCol );
	unpackSparse( wgt0Acc, sparseWgt0 );
	unpackSparse( wgt1Acc, sparseWgt1 );
	unpackSparse( jnt0Acc, sparseJnt0 );
	unpackSparse( jnt1Acc, sparseJnt1 );

	auto readFloatAttr = []( const cgltf_accessor* acc, const idList<float>& sparseBuf, int idx, float* out, int reqComps ) -> bool
	{
		if( acc == NULL || idx < 0 || ( cgltf_size )idx >= acc->count )
		{
			return false;
		}
		if( acc->is_sparse )
		{
			const int nc = ( int )cgltf_num_components( acc->type );
			if( sparseBuf.Num() < ( idx + 1 ) * nc )
			{
				return false;
			}
			const int copyCount = Min( reqComps, nc );
			for( int k = 0; k < copyCount; k++ )
			{
				out[k] = sparseBuf[idx * nc + k];
			}
			return true;
		}
		return cgltf_accessor_read_float( acc, ( cgltf_size )idx, out, ( cgltf_size )reqComps ) != 0;
	};

	const idMat4& primRefMat = ( skinBindDoom != NULL && skinBindDoom->Num() > 0 ) ? ( *skinBindDoom )[0] : transform;
	idMat4 primNormalMat4;
	float primDet = 1.0f;
	ComputeNormalMatrixInverseTranspose( primRefMat, primNormalMat4, primDet );
	const bool flipWinding = ( primDet >= 0.0f );

	const int numVerts = ( int )posAcc->count;
	const int vertBase = group.verts.Num();
	const int needVerts = vertBase + numVerts;
	const int capVerts = group.verts.NumAllocated();
	if( needVerts > capVerts )
	{
		const int growVerts = ( capVerts > 0 && capVerts <= INT_MAX / 2 ) ? Max( needVerts, capVerts * 2 ) : needVerts;
		group.verts.Resize( growVerts );
	}
	group.verts.SetNum( needVerts );
	bool primAllTangents = ( tanAcc != NULL );
	const int maxJointIdxLimit = ( numTargetJoints > 0 ) ? Min( 255, numTargetJoints - 1 ) : 255;
	const int safeFallbackJoint = ( numTargetJoints > 0 ) ? idMath::ClampInt( 0, maxJointIdxLimit, fallbackJoint ) : 0;

	for( int i = 0; i < numVerts; i++ )
	{
		idDrawVert& dv = group.verts[vertBase + i];
		dv.Clear();

		idMat4 vMat = transform;
		idMat4 vNormalMat4 = primNormalMat4;
		float vDet = primDet;

		if( isSkinned )
		{
			int rawSkinJoint[8] = { 0 };
			int rawDoomJoint[8] = { 0 };
			float rawWeight[8] = { 0.0f };
			int count = 0;

			auto readFour = [&]( const cgltf_accessor* jAcc, const idList<float>& sparseJ,
								 const cgltf_accessor* wAcc, const idList<float>& sparseW )
			{
				if( !jAcc || !wAcc )
				{
					return;
				}
				cgltf_uint jv[4] = { 0, 0, 0, 0 };
				float wv[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				if( !jAcc->is_sparse )
				{
					if( !cgltf_accessor_read_uint( jAcc, ( cgltf_size )i, jv, 4 ) )
					{
						return;
					}
				}
				else
				{
					float jf[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
					if( !readFloatAttr( jAcc, sparseJ, i, jf, 4 ) )
					{
						return;
					}
					for( int k = 0; k < 4; k++ )
					{
						const float jval = ( std::isfinite( jf[k] ) && jf[k] > 0.0f ) ? Min( jf[k] + 0.5f, 65535.0f ) : 0.0f;
						jv[k] = ( cgltf_uint )jval;
					}
				}
				if( !readFloatAttr( wAcc, sparseW, i, wv, 4 ) )
				{
					return;
				}
				for( int k = 0; k < 4; k++ )
				{
					if( std::isfinite( wv[k] ) && wv[k] > 0.0f && count < 8 )
					{
						int rawS = ( int )jv[k];
						int mapped = safeFallbackJoint;
						if( skinToDoomJoint != NULL )
						{
							if( rawS >= 0 && rawS < skinToDoomJoint->Num() )
							{
								mapped = ( *skinToDoomJoint )[rawS];
							}
						}
						else
						{
							mapped = rawS;
						}
						if( mapped > 255 )
						{
							if( outClampedJointRefs != NULL )
							{
								( *outClampedJointRefs )++;
							}
							if( outMaxClampedJoint != NULL && mapped > *outMaxClampedJoint )
							{
								*outMaxClampedJoint = mapped;
							}
							mapped = maxJointIdxLimit;
						}
						if( mapped < 0 || ( numTargetJoints > 0 && mapped >= numTargetJoints ) )
						{
							mapped = safeFallbackJoint;
						}
						if( skinBindDoom != NULL && ( rawS < 0 || rawS >= skinBindDoom->Num() ) )
						{
							rawS = 0;
						}
						rawSkinJoint[count] = rawS;
						rawDoomJoint[count] = mapped;
						rawWeight[count] = wv[k];
						count++;
					}
				}
			};

			readFour( jnt0Acc, sparseJnt0, wgt0Acc, sparseWgt0 );
			readFour( jnt1Acc, sparseJnt1, wgt1Acc, sparseWgt1 );

			if( count == 0 )
			{
				dv.color[0] = ( byte )idMath::ClampInt( 0, 255, safeFallbackJoint );
				dv.color2[0] = 255;
			}
			else
			{
				// Sort descending by weight before truncating to top 4
				for( int a = 0; a < count - 1; a++ )
				{
					for( int b = a + 1; b < count; b++ )
					{
						if( rawWeight[b] > rawWeight[a] )
						{
							SwapValues( rawWeight[a], rawWeight[b] );
							SwapValues( rawDoomJoint[a], rawDoomJoint[b] );
							SwapValues( rawSkinJoint[a], rawSkinJoint[b] );
						}
					}
				}
				const int usedRaw = Min( count, 4 );
				float rawWeightSum = 0.0f;
				for( int k = 0; k < usedRaw; k++ )
				{
					rawWeightSum += rawWeight[k];
				}
				if( rawWeightSum <= 0.0f )
				{
					dv.color[0] = ( byte )idMath::ClampInt( 0, 255, safeFallbackJoint );
					dv.color2[0] = 255;
				}
				else
				{
					// Bake exact glTF bind pose matrix B_v = sum_k w_k * (globalTransform * W_joint_k * IBM_k)
					if( skinBindDoom != NULL && skinBindDoom->Num() > 0 )
					{
						const idMat4& m0 = ( *skinBindDoom )[rawSkinJoint[0]];
						const float w0 = rawWeight[0] / rawWeightSum;
						vMat = m0 * w0;
						for( int k = 1; k < usedRaw; k++ )
						{
							const float wk = rawWeight[k] / rawWeightSum;
							vMat += ( *skinBindDoom )[rawSkinJoint[k]] * wk;
						}
						vMat[3][0] = 0.0f; vMat[3][1] = 0.0f; vMat[3][2] = 0.0f; vMat[3][3] = 1.0f;
						ComputeNormalMatrixInverseTranspose( vMat, vNormalMat4, vDet );
					}

					// Merge duplicate Doom joint references for runtime skinning
					int mergedJoint[4] = { 0 };
					float mergedWeight[4] = { 0.0f };
					int mergedCount = 0;
					for( int k = 0; k < usedRaw; k++ )
					{
						bool found = false;
						for( int m = 0; m < mergedCount; m++ )
						{
							if( mergedJoint[m] == rawDoomJoint[k] )
							{
								mergedWeight[m] += rawWeight[k];
								found = true;
								break;
							}
						}
						if( !found )
						{
							mergedJoint[mergedCount] = rawDoomJoint[k];
							mergedWeight[mergedCount] = rawWeight[k];
							mergedCount++;
						}
					}

					byte finalW[4] = { 0, 0, 0, 0 };
					byte finalJ[4] = { 0, 0, 0, 0 };
					int intSum = 0;
					const int maxJointIdx = maxJointIdxLimit;
					for( int k = 0; k < mergedCount; k++ )
					{
						if( mergedJoint[k] > 255 )
						{
							if( outClampedJointRefs != NULL )
							{
								( *outClampedJointRefs )++;
							}
							if( outMaxClampedJoint != NULL && mergedJoint[k] > *outMaxClampedJoint )
							{
								*outMaxClampedJoint = mergedJoint[k];
							}
						}
						finalJ[k] = ( byte )idMath::ClampInt( 0, maxJointIdx, mergedJoint[k] );
						finalW[k] = idMath::Ftob( ( mergedWeight[k] / rawWeightSum ) * 255.0f );
						intSum += finalW[k];
					}
					finalW[0] += Max( 255 - intSum, 0 );
					for( int k = 0; k < 4; k++ )
					{
						dv.color[k] = finalJ[k];
						dv.color2[k] = finalW[k];
					}
				}
			}
		}
		else
		{
			if( colAcc != NULL )
			{
				float c[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
				readFloatAttr( colAcc, sparseCol, i, c, colAcc->type == cgltf_type_vec3 ? 3 : 4 );
				dv.color[0] = Float01ToByte( c[0] );
				dv.color[1] = Float01ToByte( c[1] );
				dv.color[2] = Float01ToByte( c[2] );
				dv.color[3] = Float01ToByte( c[3] );
			}
			else
			{
				dv.SetColor( 0xFFFFFFFF );
			}
		}

		float p[3] = { 0.0f, 0.0f, 0.0f };
		readFloatAttr( posAcc, sparsePos, i, p, 3 );
		dv.xyz = vMat * idVec3( p[0], p[1], p[2] );

		if( nrmAcc != NULL )
		{
			float n[3] = { 0.0f, 0.0f, 1.0f };
			readFloatAttr( nrmAcc, sparseNrm, i, n, 3 );
			idVec3 tn = ( vNormalMat4 * idVec4( n[0], n[1], n[2], 0.0f ) ).ToVec3();
			if( tn.Normalize() == 0.0f )
			{
				tn.Set( 0.0f, 0.0f, 1.0f );
			}
			dv.SetNormal( tn );
		}

		if( uv0Acc != NULL )
		{
			float uv[2] = { 0.0f, 0.0f };
			readFloatAttr( uv0Acc, sparseUv0, i, uv, 2 );
			dv.SetTexCoord( uv[0], uv[1] );
		}

		if( tanAcc != NULL )
		{
			float t[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
			if( readFloatAttr( tanAcc, sparseTan, i, t, 4 ) )
			{
				idVec3 tt = ( vMat * idVec4( t[0], t[1], t[2], 0.0f ) ).ToVec3();
				if( tt.Normalize() > 0.0f )
				{
					dv.SetTangent( tt );
					const bool vFlipWinding = ( vDet >= 0.0f );
					dv.SetBiTangentSign( vFlipWinding ? t[3] : -t[3] );
				}
				else
				{
					primAllTangents = false;
				}
			}
			else
			{
				primAllTangents = false;
			}
		}
	}

	if( !primAllTangents )
	{
		group.hasTangents = false;
	}

	const int numIndices = ( prim->indices != NULL ) ? ( int )prim->indices->count : numVerts;
	const int triCount = numIndices / 3;
	const int idxBase = group.indexes.Num();
	const int needIndexes = idxBase + triCount * 3;
	const int capIndexes = group.indexes.NumAllocated();
	if( needIndexes > capIndexes )
	{
		const int growIndexes = ( capIndexes > 0 && capIndexes <= INT_MAX / 2 ) ? Max( needIndexes, capIndexes * 2 ) : needIndexes;
		group.indexes.Resize( growIndexes );
	}
	group.indexes.SetNum( needIndexes );

	bool warnedBadIndex = false;
	for( int t = 0; t < triCount; t++ )
	{
		int i0 = ( prim->indices != NULL ) ? ( int )cgltf_accessor_read_index( prim->indices, ( cgltf_size )( t * 3 + 0 ) ) : ( t * 3 + 0 );
		int i1 = ( prim->indices != NULL ) ? ( int )cgltf_accessor_read_index( prim->indices, ( cgltf_size )( t * 3 + 1 ) ) : ( t * 3 + 1 );
		int i2 = ( prim->indices != NULL ) ? ( int )cgltf_accessor_read_index( prim->indices, ( cgltf_size )( t * 3 + 2 ) ) : ( t * 3 + 2 );

		if( ( i0 < 0 || i0 >= numVerts || i1 < 0 || i1 >= numVerts || i2 < 0 || i2 >= numVerts ) && !warnedBadIndex )
		{
			common->Warning( "idRenderModelGLTF: out-of-range triangle index in '%s' (numVerts %d)", debugModelName ? debugModelName : "", numVerts );
			warnedBadIndex = true;
		}
		if( i0 < 0 || i0 >= numVerts ) i0 = 0;
		if( i1 < 0 || i1 >= numVerts ) i1 = 0;
		if( i2 < 0 || i2 >= numVerts ) i2 = 0;

		if( flipWinding )
		{
			group.indexes[idxBase + t * 3 + 0] = vertBase + i2;
			group.indexes[idxBase + t * 3 + 1] = vertBase + i1;
			group.indexes[idxBase + t * 3 + 2] = vertBase + i0;
		}
		else
		{
			group.indexes[idxBase + t * 3 + 0] = vertBase + i0;
			group.indexes[idxBase + t * 3 + 1] = vertBase + i1;
			group.indexes[idxBase + t * 3 + 2] = vertBase + i2;
		}
	}
}

// ============================================================================
// idRenderModelGLTF Methods
// ============================================================================

idRenderModelGLTF::idRenderModelGLTF()
	: rootID( -1 )
	, hasAnimations( false )
	, maxJointVertDist( 1.0f )
	, model_state( DM_STATIC )
{
}

void idRenderModelGLTF::InitFromFile( const char* fileName, const idImportOptions* options )
{
	idStr savedName = name;
	if( savedName.IsEmpty() )
	{
		savedName = fileName;
	}
	const idStr savedResolvedSource = resolvedGltfSource;

	hasAnimations = false;
	rootID = -1;
	maxJointVertDist = 1.0f;
	name = savedName;
	gltfFileName = !savedResolvedSource.IsEmpty() ? savedResolvedSource : idStr( fileName );
	model_state = DM_STATIC;

	int meshID = -1;
	gltfManager::ExtractIdentifier( gltfFileName, meshID, rootName );
	StripGltfOptionsSuffix( gltfFileName );

	idImportOptions localOpts;
	const idImportOptions* useOptions = options;
	if( options != NULL )
	{
		commandLine = options->commandLine;
		declModelDefName = options->modelDefName;
		declTimeStamp = options->declSourceTimeStamp;
	}
	else if( !commandLine.IsEmpty() )
	{
		localOpts.Init( commandLine.c_str(), fileName );
		useOptions = &localOpts;
	}

	// Preserve non-asset state across PurgeModel
	idStr savedCmdLine = commandLine;
	idStr savedDeclName = declModelDefName;
	ID_TIME_T savedDeclTime = declTimeStamp;
	idStr savedGltfFileName = gltfFileName;
	idStr savedRootName = rootName;

	PurgeModel();

	name = savedName;
	resolvedGltfSource = savedResolvedSource;
	gltfFileName = savedGltfFileName;
	rootName = savedRootName;
	commandLine = savedCmdLine;
	declModelDefName = savedDeclName;
	declTimeStamp = savedDeclTime;

	cgltf_data* cdata = NULL;
	if( !LoadCgltfFromVfs( gltfFileName.c_str(), &cdata ) )
	{
		MakeDefaultModel();
		return;
	}

	timeStamp = ComputeSourceTimestampFromCgltf( gltfFileName.c_str(), cdata );

	// Locate target skin and/or root node
	const cgltf_skin* targetSkin = NULL;
	const cgltf_node* targetRootNode = NULL;
	bool explicitSubtreeFilter = false;

	if( useOptions != NULL && !useOptions->armature.IsEmpty() )
	{
		targetSkin = FindSkinByArmatureName( cdata, useOptions->armature.c_str() );
		if( targetSkin == NULL )
		{
			common->Warning( "idRenderModelGLTF::InitFromFile: armature '%s' not found in '%s'", useOptions->armature.c_str(), fileName );
		}
		else if( targetSkin->skeleton != NULL )
		{
			targetRootNode = targetSkin->skeleton;
		}
		else if( targetSkin->joints_count > 0 && targetSkin->joints[0] != NULL )
		{
			const cgltf_node* p = targetSkin->joints[0]->parent;
			if( p != NULL && p->name && idStr::Icmp( p->name, useOptions->armature.c_str() ) == 0 )
			{
				targetRootNode = p;
			}
		}
	}

	if( meshID >= 0 && ( cgltf_size )meshID < cdata->nodes_count )
	{
		targetRootNode = &cdata->nodes[meshID];
		explicitSubtreeFilter = true;
	}
	else if( !rootName.IsEmpty() )
	{
		const cgltf_node* namedRoot = FindNodeByName( cdata, rootName.c_str() );
		if( namedRoot != NULL )
		{
			targetRootNode = namedRoot;
		}
		explicitSubtreeFilter = true;
	}

	if( targetSkin == NULL )
	{
		targetSkin = FindSkinForSubtree( cdata, targetRootNode );
		if( targetSkin == NULL && targetRootNode == NULL && cdata->skins_count > 0 )
		{
			targetSkin = &cdata->skins[0];
		}
	}

	rootID = FindNodeIndex( cdata, targetRootNode );

	idList<const cgltf_node*> meshNodes;
	if( explicitSubtreeFilter )
	{
		if( targetRootNode != NULL )
		{
			CollectSubtreeMeshes_r( targetRootNode, meshNodes );
		}
	}
	else if( useOptions != NULL && !useOptions->armature.IsEmpty() && targetSkin != NULL )
	{
		if( targetRootNode != NULL )
		{
			CollectSubtreeMeshes_r( targetRootNode, meshNodes );
		}
		for( cgltf_size i = 0; i < cdata->nodes_count; i++ )
		{
			const cgltf_node* n = &cdata->nodes[i];
			if( n->mesh == NULL )
			{
				continue;
			}
			if( n->skin == targetSkin )
			{
				meshNodes.AddUnique( n );
			}
			else if( n->skin == NULL )
			{
				// Include unskinned meshes attached under any joint of targetSkin
				const cgltf_node* anc = n->parent;
				while( anc != NULL )
				{
					bool onSkin = false;
					for( cgltf_size j = 0; j < targetSkin->joints_count; j++ )
					{
						if( targetSkin->joints[j] == anc )
						{
							onSkin = true;
							break;
						}
					}
					if( onSkin )
					{
						meshNodes.AddUnique( n );
						break;
					}
					anc = anc->parent;
				}
			}
		}
	}
	else
	{
		// Unfiltered load: include all scene meshes (multi-skin + bone-parented unskinned attachments)
		const cgltf_scene* scene = cdata->scene ? cdata->scene : ( cdata->scenes_count > 0 ? &cdata->scenes[0] : NULL );
		if( scene != NULL )
		{
			for( cgltf_size i = 0; i < scene->nodes_count; i++ )
			{
				CollectSubtreeMeshes_r( scene->nodes[i], meshNodes );
			}
		}
		else
		{
			for( cgltf_size i = 0; i < cdata->nodes_count; i++ )
			{
				if( cdata->nodes[i].mesh != NULL )
				{
					meshNodes.AddUnique( &cdata->nodes[i] );
				}
			}
		}
	}

	if( meshNodes.Num() == 0 )
	{
		common->Warning( "idRenderModelGLTF::InitFromFile: no mesh nodes found in '%s'", fileName );
		cgltf_free( cdata );
		MakeDefaultModel();
		return;
	}

	idMat4 globalTransform;
	idMat3 globalRotMat;
	float globalScale = 1.0f;
	ComputeGlobalTransform( useOptions, globalTransform, globalRotMat, globalScale );
	( void )globalRotMat;
	( void )globalScale;

	idList<const cgltf_skin*> usedSkins;
	if( targetSkin != NULL )
	{
		for( int m = 0; m < meshNodes.Num(); m++ )
		{
			if( meshNodes[m]->skin == targetSkin )
			{
				usedSkins.AddUnique( targetSkin );
				break;
			}
		}
	}
	for( int m = 0; m < meshNodes.Num(); m++ )
	{
		if( meshNodes[m]->skin != NULL )
		{
			usedSkins.AddUnique( meshNodes[m]->skin );
		}
	}

	// Determine whether model is skinned / animated (only classify unskinned scenes rigid-animated if an animation targets meshNodes or their ancestors)
	bool animTargetsMeshNodes = false;
	if( usedSkins.Num() == 0 && cdata->animations_count > 0 )
	{
		auto isMeshOrAncestor = [&]( const cgltf_node* tgt ) -> bool
		{
			for( int m = 0; m < meshNodes.Num(); m++ )
			{
				const cgltf_node* cur = meshNodes[m];
				while( cur != NULL )
				{
					if( cur == tgt ) return true;
					cur = cur->parent;
				}
			}
			return false;
		};
		for( cgltf_size a = 0; a < cdata->animations_count && !animTargetsMeshNodes; a++ )
		{
			const cgltf_animation& anim = cdata->animations[a];
			for( cgltf_size c = 0; c < anim.channels_count; c++ )
			{
				if( anim.channels[c].target_node != NULL && isMeshOrAncestor( anim.channels[c].target_node ) )
				{
					animTargetsMeshNodes = true;
					break;
				}
			}
		}
	}
	hasAnimations = ( usedSkins.Num() > 0 && cdata->animations_count > 0 ) || animTargetsMeshNodes;
	const bool isRigidAnimated = ( usedSkins.Num() == 0 && animTargetsMeshNodes );
	const bool isSkinned = ( usedSkins.Num() > 0 ) || isRigidAnimated;

	// Build unified skeleton joint table across all used skins
	idList<gltfJointEntry_t> jointEntries;

	if( usedSkins.Num() > 0 )
	{
		for( int u = 0; u < usedSkins.Num(); u++ )
		{
			const cgltf_skin* sk = usedSkins[u];
			for( cgltf_size s = 0; s < sk->joints_count; s++ )
			{
				const cgltf_node* jn = sk->joints[s];
				bool exists = false;
				for( int e = 0; e < jointEntries.Num(); e++ )
				{
					if( jointEntries[e].node == jn )
					{
						exists = true;
						break;
					}
				}
				if( !exists )
				{
					gltfJointEntry_t je;
					je.node = jn;
					je.skinJointIdx = jointEntries.Num();
					je.name = ( jn && jn->name && jn->name[0] ) ? jn->name : va( "joint_%d", jointEntries.Num() );
					je.sourceNodeName = je.name;
					je.parentIdx = -1;
					jointEntries.Append( je );
				}
			}
		}

		const int mergedJointCount = jointEntries.Num();
		for( int s = 0; s < mergedJointCount; s++ )
		{
			const cgltf_node* pNode = jointEntries[s].node ? jointEntries[s].node->parent : NULL;
			while( pNode != NULL )
			{
				int pIdx = -1;
				for( int k = 0; k < mergedJointCount; k++ )
				{
					if( jointEntries[k].node == pNode )
					{
						pIdx = k;
						break;
					}
				}
				if( pIdx >= 0 )
				{
					jointEntries[s].parentIdx = pIdx;
					break;
				}
				pNode = pNode->parent;
			}
		}

		// Ensure parent-before-child ordering
		TopologicalSortJoints( jointEntries );

		if( useOptions != NULL )
		{
			if( useOptions->keepjoints.Num() > 0 && !MatchesKeepList( cdata, useOptions->keepjoints, jointEntries ) )
			{
				common->Warning( "idRenderModelGLTF::InitFromFile: keepjoints matched no joints in '%s'", fileName );
				cgltf_free( cdata );
				MakeDefaultModel();
				return;
			}
			if( useOptions->addOrigin && jointEntries.Num() > 0 && idStr::Icmp( jointEntries[0].name.c_str(), "origin" ) != 0 )
			{
				gltfJointEntry_t orig;
				orig.name = "origin";
				orig.sourceNodeName = "origin";
				// Parent of root joint (usually Blender Armature node) represents the armature origin
				const cgltf_node* armParent = jointEntries[0].node ? jointEntries[0].node->parent : NULL;
				orig.node = armParent;
				orig.parentIdx = -1;
				orig.skinJointIdx = -1;

				for( int j = 0; j < jointEntries.Num(); j++ )
				{
					jointEntries[j].parentIdx = ( jointEntries[j].parentIdx < 0 ) ? 0 : ( jointEntries[j].parentIdx + 1 );
				}
				jointEntries.Insert( orig, 0 );
			}
			if( useOptions->remapjoints.Num() > 0 )
			{
				for( int r = 0; r < useOptions->remapjoints.Num(); r++ )
				{
					int childIdx = -1, parIdx = -1;
					for( int j = 0; j < jointEntries.Num(); j++ )
					{
						if( idStr::Icmp( jointEntries[j].name.c_str(), useOptions->remapjoints[r].from.c_str() ) == 0 )
						{
							childIdx = j;
						}
						if( idStr::Icmp( jointEntries[j].name.c_str(), useOptions->remapjoints[r].to.c_str() ) == 0 )
						{
							parIdx = j;
						}
					}
					if( childIdx >= 0 && parIdx >= 0 && childIdx != parIdx )
					{
						jointEntries[childIdx].parentIdx = parIdx;
					}
				}
				TopologicalSortJoints( jointEntries );
			}
			if( useOptions->renamejoints.Num() > 0 )
			{
				for( int r = 0; r < useOptions->renamejoints.Num(); r++ )
				{
					for( int j = 0; j < jointEntries.Num(); j++ )
					{
						if( idStr::Icmp( jointEntries[j].name.c_str(), useOptions->renamejoints[r].from.c_str() ) == 0 )
						{
							jointEntries[j].name = useOptions->renamejoints[r].to;
						}
					}
				}
			}
		}

		// Ensure single root (join extra roots under joint 0)
		for( int j = 1; j < jointEntries.Num(); j++ )
		{
			if( jointEntries[j].parentIdx < 0 )
			{
				jointEntries[j].parentIdx = 0;
			}
		}
	}
	else if( isRigidAnimated )
	{
		// Assign one joint per animated mesh node
		for( int m = 0; m < meshNodes.Num(); m++ )
		{
			const cgltf_node* mn = meshNodes[m];
			gltfJointEntry_t entry;
			entry.node = mn;
			entry.name = ( mn->name && mn->name[0] ) ? mn->name : va( "mesh_%d", m );
			entry.sourceNodeName = entry.name;
			entry.parentIdx = ( m == 0 ) ? -1 : 0;
			entry.skinJointIdx = -1;
			jointEntries.Append( entry );
		}
	}

	const int numJoints = jointEntries.Num();
	if( numJoints > 256 )
	{
		cgltf_free( cdata );
		common->Warning( "idRenderModelGLTF::InitFromFile: '%s' has %d joints (max 256)", fileName, numJoints );
		MakeDefaultModel();
		return;
	}

	// Build md5joints, defaultPose, invertedDefaultPose
	if( numJoints > 0 )
	{
		md5joints.SetGranularity( 1 );
		md5joints.SetNum( numJoints );
		defaultPose.SetGranularity( 1 );
		defaultPose.SetNum( numJoints );

		for( int j = 0; j < numJoints; j++ )
		{
			md5joints[j].name = jointEntries[j].name;
			md5joints[j].parent = ( jointEntries[j].parentIdx >= 0 ) ? &md5joints[jointEntries[j].parentIdx] : NULL;
		}

		idTempArray<idJointMat> poseMat( numJoints );
		invertedDefaultPose.SetNum( SIMD_ROUND_JOINTS( numJoints ) );

		int scaledJoint = -1;
		float scaledBy = 1.0f, scaledWorst = 0.0f;
		for( int j = 0; j < numJoints; j++ )
		{
			idMat4 nodeWorld = mat4_identity;
			if( jointEntries[j].node != NULL )
			{
				cgltf_float wm[16];
				cgltf_node_transform_world( jointEntries[j].node, wm );
				nodeWorld = ColumnMajorToIdMat4( wm );
			}
			float jointScale;
			const float deviation = GltfScaleDeviation( nodeWorld, jointScale );
			if( deviation > GLTF_SCALE_WARN_EPSILON && deviation > scaledWorst )
			{
				scaledWorst = deviation;
				scaledBy = jointScale;
				scaledJoint = j;
			}
			const idMat4 doomWorld = globalTransform * nodeWorld;
			poseMat[j] = OrthonormalizeToRigidJointMat( doomWorld );

			if( jointEntries[j].parentIdx < 0 )
			{
				defaultPose[j] = poseMat[j].ToJointQuat();
			}
			else
			{
				idJointMat localMat = poseMat[j];
				localMat /= poseMat[jointEntries[j].parentIdx];
				defaultPose[j] = localMat.ToJointQuat();
			}
			defaultPose[j].q = CanonicalizePositiveW( defaultPose[j].q );
			defaultPose[j].w = 0.0f;

			// Exact rigid inverse of poseMat[j]; vertex positions already bake globalTransform * W_joint * IBM
			invertedDefaultPose[j] = poseMat[j];
			invertedDefaultPose[j].Invert();
		}
		SIMD_INIT_LAST_JOINT( invertedDefaultPose.Ptr(), numJoints );
		if( scaledJoint >= 0 )
		{
			common->Warning( "idRenderModelGLTF: '%s': joint '%s' is scaled by %.3f in the rest pose; md5 joints are rigid, so the scale is dropped",
							 fileName, jointEntries[scaledJoint].name.c_str(), scaledBy );
		}
	}

	// Build per-skin joint remap and exact Doom bind-pose skinning matrices
	idList< idList<int> > skinToDoomJoints;
	idList< idList<idMat4> > skinBindDooms;
	idList< idList<idMat4> > skinIbms;
	if( usedSkins.Num() > 0 && numJoints > 0 )
	{
		skinToDoomJoints.SetNum( usedSkins.Num() );
		skinBindDooms.SetNum( usedSkins.Num() );
		skinIbms.SetNum( usedSkins.Num() );
		for( int u = 0; u < usedSkins.Num(); u++ )
		{
			const cgltf_skin* sk = usedSkins[u];
			const int skJoints = ( int )sk->joints_count;
			skinToDoomJoints[u].SetNum( skJoints );
			skinBindDooms[u].SetNum( skJoints );
			skinIbms[u].SetNum( skJoints );

			idList<float> sparseIbm;
			if( sk->inverse_bind_matrices != NULL && sk->inverse_bind_matrices->is_sparse && sk->inverse_bind_matrices->count > 0 )
			{
				sparseIbm.SetNum( ( int )( sk->inverse_bind_matrices->count * 16 ) );
				if( cgltf_accessor_unpack_floats( sk->inverse_bind_matrices, sparseIbm.Ptr(), ( cgltf_size )sparseIbm.Num() ) == 0 )
				{
					sparseIbm.Clear();
				}
			}

			for( int s = 0; s < skJoints; s++ )
			{
				int doomIdx = -1;
				for( int j = 0; j < numJoints; j++ )
				{
					if( jointEntries[j].node == sk->joints[s] )
					{
						doomIdx = j;
						break;
					}
				}
				if( doomIdx < 0 )
				{
					const cgltf_node* anc = sk->joints[s] ? sk->joints[s]->parent : NULL;
					while( anc != NULL && doomIdx < 0 )
					{
						for( int j = 0; j < numJoints; j++ )
						{
							if( jointEntries[j].node == anc )
							{
								doomIdx = j;
								break;
							}
						}
						anc = anc->parent;
					}
				}
				skinToDoomJoints[u][s] = ( doomIdx >= 0 ) ? doomIdx : 0;

				idMat4 jWorld = mat4_identity;
				if( sk->joints[s] != NULL )
				{
					cgltf_float wm[16];
					cgltf_node_transform_world( sk->joints[s], wm );
					jWorld = ColumnMajorToIdMat4( wm );
				}
				idMat4 ibm = mat4_identity;
				if( sk->inverse_bind_matrices != NULL && ( cgltf_size )s < sk->inverse_bind_matrices->count )
				{
					if( sk->inverse_bind_matrices->is_sparse )
					{
						if( sparseIbm.Num() >= ( s + 1 ) * 16 )
						{
							ibm = ColumnMajorToIdMat4( &sparseIbm[s * 16] );
						}
					}
					else
					{
						cgltf_float ibm16[16];
						if( cgltf_accessor_read_float( sk->inverse_bind_matrices, ( cgltf_size )s, ibm16, 16 ) )
						{
							ibm = ColumnMajorToIdMat4( ibm16 );
						}
					}
				}
				skinBindDooms[u][s] = globalTransform * jWorld * ibm;
				skinIbms[u][s] = ibm;
			}
		}

		// A joint a skin names is bound by that skin's inverse bind matrix, not by its rest pose: the rest pose ( the
		// default pose above ) need not be the bind pose. Its inverted default pose becomes the first such skin's IBM in the
		// engine's space, S * IBM * G^-1 ( S the uniform import scale, which the rigid joint transforms leave out ), and
		// that skin's vertices are taken as stored, G * v; a later skin naming the joint with another IBM is baked against
		// the first, G * IBM_first^-1 * IBM. Skinning is then G * sum_j w_j * anim_j * IBM_j * v for every pose, as glTF
		// defines it; with the rest pose as the bind pose this is what the rest-pose baking gave. Joints no skin names
		// directly ( the origin, ancestors ) keep the rest-pose binding
		idList<int> refSkin;
		idList<int> refSkinJoint;
		refSkin.SetNum( numJoints );
		refSkinJoint.SetNum( numJoints );
		for( int j = 0; j < numJoints; j++ )
		{
			refSkin[j] = -1;
			refSkinJoint[j] = -1;
		}
		idMat4 importScale( mat4_identity );
		importScale[0][0] = globalScale;
		importScale[1][1] = globalScale;
		importScale[2][2] = globalScale;
		const idMat4 globalInverse = globalTransform.Inverse();
		for( int u = 0; u < usedSkins.Num(); u++ )
		{
			const cgltf_skin* sk = usedSkins[u];
			for( int s = 0; s < ( int )sk->joints_count; s++ )
			{
				const int j = skinToDoomJoints[u][s];
				if( j < 0 || j >= numJoints || jointEntries[j].node != sk->joints[s] )
				{
					continue;
				}
				if( refSkin[j] < 0 )
				{
					refSkin[j] = u;
					refSkinJoint[j] = s;
					const idMat4 inverted = importScale * skinIbms[u][s] * globalInverse;
					float* d = invertedDefaultPose[j].ToFloatPtr();
					for( int r = 0; r < 3; r++ )
					{
						for( int c = 0; c < 4; c++ )
						{
							d[r * 4 + c] = inverted[r][c];
						}
					}
					skinBindDooms[u][s] = globalTransform;
				}
				else
				{
					skinBindDooms[u][s] = globalTransform * skinIbms[refSkin[j]][refSkinJoint[j]].Inverse() * skinIbms[u][s];
				}
			}
		}
		SIMD_INIT_LAST_JOINT( invertedDefaultPose.Ptr(), numJoints );
	}

	model_state = ( numJoints > 0 ) ? DM_CACHED : DM_STATIC;

	// Extract geometry primitives into staging groups
	idList<gltfStagingGroup_t, TAG_MODEL> groups;
	idHashIndex shaderHash( 1024, Max( 1, meshNodes.Num() ) );
	const bool mergeGroups = ( model_state == DM_STATIC && r_mergeModelSurfaces.GetBool() );

	float unusedExtraFps = 0.0f;
	int unusedExtraFrames = 0;
	bool legacyDoomTangents = false;
	ParseClipExtrasFromJson( cdata, NULL, unusedExtraFps, unusedExtraFrames, &legacyDoomTangents );
	const bool useMikktspace = ( useOptions != NULL && useOptions->noMikktspace ) ? false : !legacyDoomTangents;

	const bool effectiveSkinned = isSkinned && ( numJoints > 0 );
	int maxSkinJointCount = 0;
	for( int u = 0; u < usedSkins.Num(); u++ )
	{
		if( usedSkins[u] != NULL && ( int )usedSkins[u]->joints_count > maxSkinJointCount )
		{
			maxSkinJointCount = ( int )usedSkins[u]->joints_count;
		}
	}
	if( maxSkinJointCount > 256 )
	{
		common->Warning( "idRenderModelGLTF: '%s': skin has %d joints (>256 uint8 joint-index limit); vertex joint indices are remapped/clamped to [0..%d]",
						 fileName, maxSkinJointCount, Max( 0, Min( 255, numJoints - 1 ) ) );
	}
	int clampedJointRefs = 0;
	int maxClampedJoint = 0;
	for( int m = 0; m < meshNodes.Num(); m++ )
	{
		const cgltf_node* mn = meshNodes[m];
		if( mn->mesh == NULL )
		{
			continue;
		}

		idMat4 primTransform = globalTransform;
		if( mn->skin == NULL || !effectiveSkinned )
		{
			cgltf_float wm[16];
			cgltf_node_transform_world( mn, wm );
			primTransform = globalTransform * ColumnMajorToIdMat4( wm );
		}

		int fallbackJoint = 0;
		if( effectiveSkinned )
		{
			const cgltf_node* anc = mn;
			while( anc != NULL )
			{
				bool found = false;
				for( int j = 0; j < numJoints; j++ )
				{
					if( jointEntries[j].node == anc )
					{
						fallbackJoint = j;
						found = true;
						break;
					}
				}
				if( found )
				{
					break;
				}
				anc = anc->parent;
			}
		}

		const idList<int>* useSkinRemap = NULL;
		const idList<idMat4>* useSkinBind = NULL;
		if( mn->skin != NULL && effectiveSkinned )
		{
			for( int u = 0; u < usedSkins.Num(); u++ )
			{
				if( usedSkins[u] == mn->skin )
				{
					useSkinRemap = &skinToDoomJoints[u];
					useSkinBind = &skinBindDooms[u];
					break;
				}
			}
		}

		for( cgltf_size p = 0; p < mn->mesh->primitives_count; p++ )
		{
			AppendCgltfPrimitiveToStaging(
				fileName,
				&mn->mesh->primitives[p],
				primTransform,
				effectiveSkinned,
				useSkinRemap,
				useSkinBind,
				fallbackJoint,
				numJoints,
				groups,
				shaderHash,
				mergeGroups,
				&clampedJointRefs,
				&maxClampedJoint );
		}
	}
	if( clampedJointRefs > 0 )
	{
		common->Warning( "idRenderModelGLTF: '%s': %d vertex joint indices exceeded 255 (max %d) and were clamped to avoid uint8 wraparound",
						 fileName, clampedJointRefs, maxClampedJoint );
	}

	int nextSurfId = this->NumSurfaces();
	for( int i = 0; i < groups.Num(); i++ )
	{
		gltfStagingGroup_t& g = groups[i];
		const int prevSurfCount = surfaces.Num();
		R_FinalizeStagingTrianglesToChunks( g.verts, g.indexes, g.generateNormals, g.shader->UseUnsmoothedTangents(),
											useMikktspace || g.shader->UseMikkTSpace(), fastLoad, g.shader, this, nextSurfId );
		if( g.hasTangents && !g.generateNormals && !g.shader->UseUnsmoothedTangents() )
		{
			const int preBackSurfCount = surfaces.Num();
			for( int sIdx = prevSurfCount; sIdx < preBackSurfCount; sIdx++ )
			{
				srfTriangles_t* tri = surfaces[sIdx].geometry;
				if( tri != NULL && !tri->tangentsCalculated )
				{
					if( !fastLoad && g.shader != NULL && g.shader->ShouldCreateBackSides() )
					{
						srfTriangles_t* backTri = R_CopyStaticTriSurf( tri );
						R_ReverseTriangles( backTri );
						R_CleanupTriangles( backTri, backTri->generateNormals, true, g.shader->UseUnsmoothedTangents(), useMikktspace || g.shader->UseMikkTSpace() );
						modelSurface_t backSurf;
						backSurf.id = nextSurfId++;
						backSurf.shader = g.shader;
						backSurf.geometry = backTri;
						AddSurface( backSurf );
					}
					R_RangeCheckIndexes( tri );
					R_CreateSilIndexes( tri );
					R_RemoveDegenerateTriangles( tri );
					R_CreateDupVerts( tri );
					R_BoundTriSurf( tri );
					tri->tangentsCalculated = true;
				}
			}
		}
	}

	if( surfaces.Num() <= 0 )
	{
		common->Warning( "idRenderModelGLTF::InitFromFile: failed to build surfaces for '%s'", name.c_str() );
		cgltf_free( cdata );
		MakeDefaultModel();
		return;
	}

	FinishSurfaces( useMikktspace );

	// Compute accurate maxJointVertDist for skinned/rigged culling & SSR bounds
	if( numJoints > 0 )
	{
		float computedMaxDist = 0.0f;
		for( int s = 0; s < surfaces.Num(); s++ )
		{
			const srfTriangles_t* tri = surfaces[s].geometry;
			if( !tri || !tri->verts )
			{
				continue;
			}
			for( int v = 0; v < tri->numVerts; v++ )
			{
				const idDrawVert& dv = tri->verts[v];
				for( int k = 0; k < 4; k++ )
				{
					if( dv.color2[k] > 0 && dv.color[k] < numJoints )
					{
						// the vertex in its joint's space, which the joint's motion keeps ( the bind pose: where it is not the rest
						// pose, the distance to the rest-pose joint would be another one )
						float d = ( invertedDefaultPose[dv.color[k]] * idVec4( dv.xyz.x, dv.xyz.y, dv.xyz.z, 1.0f ) ).Length();
						if( d > computedMaxDist )
						{
							computedMaxDist = d;
						}
					}
				}
			}
		}
		maxJointVertDist = Max( 1.0f, computedMaxDist + 0.5f );
	}

	cgltf_free( cdata );
	purged = false;
	common->UpdateLevelLoadPacifier();
}

void idRenderModelGLTF::LoadModel()
{
	if( name.IsEmpty() )
	{
		return;
	}
	idImportOptions localOpts;
	const idImportOptions* optsPtr = NULL;
	if( !commandLine.IsEmpty() )
	{
		localOpts.Init( commandLine.c_str(), name.c_str() );
		localOpts.modelDefName = declModelDefName;
		localOpts.declSourceTimeStamp = declTimeStamp;
		optsPtr = &localOpts;
	}
	InitFromFile( name.c_str(), optsPtr );
}

void idRenderModelGLTF::PurgeModel()
{
	idRenderModelStatic::PurgeModel();

	purged = true;
	hasAnimations = false;
	maxJointVertDist = 1.0f;
	model_state = DM_STATIC;
	md5joints.Clear();
	defaultPose.Clear();
	invertedDefaultPose.Clear();
}

bool idRenderModelGLTF::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp )
{
	struct gltfBinaryFields_t
	{
		idStr		name;
		idStr		declModelDefName;
		idBounds	bounds;
		ID_TIME_T	timeStamp;
		ID_TIME_T	declTimeStamp;
		int			overlaysAdded;
		int			lastModifiedFrame;
		int			lastArchivedFrame;
		bool		isStaticWorldModel;
		bool		defaulted;
		bool		purged;
		bool		fastLoad;
		bool		reloadable;
		bool		levelLoadReferenced;
		bool		hasDrawingSurfaces;
		bool		hasInteractingSurfaces;
		bool		hasShadowCastingSurfaces;
		bool		hasOccluderSurfaces;
		bool		hasShadowProxySurfaces;
	};
	const gltfBinaryFields_t before =
	{
		name, declModelDefName, bounds, timeStamp, declTimeStamp,
		overlaysAdded, lastModifiedFrame, lastArchivedFrame,
		isStaticWorldModel, defaulted, purged, fastLoad, reloadable,
		levelLoadReferenced, hasDrawingSurfaces, hasInteractingSurfaces,
		hasShadowCastingSurfaces, hasOccluderSurfaces, hasShadowProxySurfaces
	};
	const idStr savedResolvedSource = resolvedGltfSource;
	const idStr savedGltfFileName = gltfFileName;
	const idStr savedRootName = rootName;
	const idStr savedCommandLine = commandLine;
	const int savedRootID = rootID;
	auto refuse = [&]()
	{
		name = before.name;
		declModelDefName = before.declModelDefName;
		bounds = before.bounds;
		timeStamp = before.timeStamp;
		declTimeStamp = before.declTimeStamp;
		overlaysAdded = before.overlaysAdded;
		lastModifiedFrame = before.lastModifiedFrame;
		lastArchivedFrame = before.lastArchivedFrame;
		isStaticWorldModel = before.isStaticWorldModel;
		defaulted = before.defaulted;
		purged = before.purged;
		fastLoad = before.fastLoad;
		reloadable = before.reloadable;
		levelLoadReferenced = before.levelLoadReferenced;
		hasDrawingSurfaces = before.hasDrawingSurfaces;
		hasInteractingSurfaces = before.hasInteractingSurfaces;
		hasShadowCastingSurfaces = before.hasShadowCastingSurfaces;
		hasOccluderSurfaces = before.hasOccluderSurfaces;
		hasShadowProxySurfaces = before.hasShadowProxySurfaces;
		resolvedGltfSource = savedResolvedSource;
		gltfFileName = savedGltfFileName;
		rootName = savedRootName;
		commandLine = savedCommandLine;
		rootID = savedRootID;
		PurgeModel();
	};

	hasAnimations = false;
	maxJointVertDist = 1.0f;

	if( !idRenderModelStatic::LoadBinaryModel( file, sourceTimeStamp, declSourceTimeStamp ) )
	{
		return false;
	}

	if( !before.name.IsEmpty() )
	{
		name = before.name;
	}

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) || magic != GLMB_MAGIC )
	{
		refuse();
		return false;
	}

	if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( declTimeStamp ) )
	{
		refuse();
		return false;
	}
	file->ReadBig( declTimeStamp );
	if( !fileSystem->InProductionMode() && ( declSourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( declSourceTimeStamp != 0 ) && ( declSourceTimeStamp != declTimeStamp ) )
	{
		refuse();
		return false;
	}

	// P2-1: validate every count and index against remaining bytes and hard limits before allocating or reading
	const int MAX_NAME = 4096;
	auto readGLTF = [&]() -> const char*
	{
		if( !CacheFile_ReadString( file, declModelDefName, MAX_NAME ) || !CacheFile_ReadString( file, commandLine, MAX_NAME ) )
		{
			return "a name out of range";
		}
		if( CacheFile_BytesLeft( file ) < 4 + 4 + 1 + 4 )
		{
			return "cut short in its header";
		}
		int state = 0;
		file->ReadBig( state );
		if( state != DM_STATIC && state != DM_CACHED && state != DM_CONTINUOUS )
		{
			return "a model state out of range";
		}
		model_state = ( dynamicModel_t )state;
		file->ReadBig( rootID );
		byte animated = 0;
		file->Read( &animated, 1 );
		if( animated > 1 )
		{
			return "a flag is not 0 or 1";
		}
		hasAnimations = ( animated != 0 );
		file->ReadFloat( maxJointVertDist );
		if( !CacheFile_ReadString( file, gltfFileName, MAX_NAME ) || !CacheFile_ReadString( file, rootName, MAX_NAME )
				|| !CacheFile_ReadString( file, resolvedGltfSource, MAX_NAME ) )
		{
			return "a name out of range";
		}
		if( !savedResolvedSource.IsEmpty() )
		{
			resolvedGltfSource = savedResolvedSource;
		}

		int num = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its joints";
		}
		file->ReadBig( num );
		if( !CacheFile_Fits( file, num, 8, 256 ) )
		{
			return "a joint count out of range";
		}
		md5joints.SetNum( num );
		for( int i = 0; i < md5joints.Num(); i++ )
		{
			if( !CacheFile_ReadString( file, md5joints[i].name, MAX_NAME ) || CacheFile_BytesLeft( file ) < 4 )
			{
				return "a joint name out of range";
			}
			int offset = -1;
			file->ReadBig( offset );
			if( ( i == 0 ) ? ( offset != -1 ) : ( offset < 0 || offset >= i ) )
			{
				return "a joint parent out of order";
			}
			md5joints[i].parent = ( offset >= 0 ) ? ( md5joints.Ptr() + offset ) : NULL;
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its default pose";
		}
		file->ReadBig( num );
		if( num != md5joints.Num() || !CacheFile_Fits( file, num, 7 * sizeof( float ), 256 ) )
		{
			return "a default pose of another joint count";
		}
		defaultPose.SetNum( num );
		for( int i = 0; i < defaultPose.Num(); i++ )
		{
			file->ReadBig( defaultPose[i].q.x );
			file->ReadBig( defaultPose[i].q.y );
			file->ReadBig( defaultPose[i].q.z );
			file->ReadBig( defaultPose[i].q.w );
			file->ReadVec3( defaultPose[i].t );
			defaultPose[i].w = 0.0f;
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its inverted pose";
		}
		file->ReadBig( num );
		if( num != SIMD_ROUND_JOINTS( md5joints.Num() ) || !CacheFile_Fits( file, num, JOINTMAT_TYPESIZE * sizeof( float ), SIMD_ROUND_JOINTS( 256 ) ) )
		{
			return "an inverted pose of another joint count";
		}
		invertedDefaultPose.SetNum( num );
		for( int i = 0; i < invertedDefaultPose.Num(); i++ )
		{
			file->ReadBigArray( invertedDefaultPose[i].ToFloatPtr(), JOINTMAT_TYPESIZE );
		}
		if( CacheFile_BytesLeft( file ) != 0 )
		{
			return "bytes after the model";
		}

		if( md5joints.Num() > 0 )
		{
			SIMD_INIT_LAST_JOINT( invertedDefaultPose.Ptr(), md5joints.Num() );
			for( int s = 0; s < surfaces.Num(); s++ )
			{
				const srfTriangles_t* tri = surfaces[s].geometry;
				if( tri == NULL || tri->verts == NULL )
				{
					continue;
				}
				for( int v = 0; v < tri->numVerts; v++ )
				{
					const idDrawVert& dv = tri->verts[v];
					if( dv.color[0] >= md5joints.Num() || dv.color[1] >= md5joints.Num() || dv.color[2] >= md5joints.Num() || dv.color[3] >= md5joints.Num()
							|| dv.color2[0] + dv.color2[1] + dv.color2[2] + dv.color2[3] != 255 )
					{
						return "a vertex weight past the joints";
					}
				}
			}
		}
		return NULL;
	};

	const char* refusal = readGLTF();
	if( refusal != NULL )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), refusal );
		refuse();
		return false;
	}

	model_state = ( md5joints.Num() > 0 ) ? DM_CACHED : DM_STATIC;
	purged = false;
	return true;
}

void idRenderModelGLTF::WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp ) const
{
	idRenderModelStatic::WriteBinaryModel( file, _timeStamp );
	if( file == NULL )
	{
		return;
	}

	file->WriteBig( GLMB_MAGIC );
	file->WriteBig( declTimeStamp );
	file->WriteString( declModelDefName );
	file->WriteString( commandLine );
	file->WriteBig( model_state );
	file->WriteBig( rootID );
	file->WriteBig( hasAnimations );
	file->WriteFloat( maxJointVertDist );
	file->WriteString( gltfFileName );
	file->WriteString( rootName );
	file->WriteString( resolvedGltfSource );

	file->WriteBig( md5joints.Num() );
	for( int i = 0; i < md5joints.Num(); i++ )
	{
		file->WriteString( md5joints[i].name );
		int offset = ( md5joints[i].parent != NULL ) ? ( int )( md5joints[i].parent - md5joints.Ptr() ) : -1;
		file->WriteBig( offset );
	}

	file->WriteBig( defaultPose.Num() );
	for( int i = 0; i < defaultPose.Num(); i++ )
	{
		file->WriteBig( defaultPose[i].q.x );
		file->WriteBig( defaultPose[i].q.y );
		file->WriteBig( defaultPose[i].q.z );
		file->WriteBig( defaultPose[i].q.w );
		file->WriteVec3( defaultPose[i].t );
	}

	file->WriteBig( invertedDefaultPose.Num() );
	for( int i = 0; i < invertedDefaultPose.Num(); i++ )
	{
		file->WriteBigArray( invertedDefaultPose[i].ToFloatPtr(), JOINTMAT_TYPESIZE );
	}

	common->UpdateLevelLoadPacifier();
}

// ============================================================================
// Animation Sampling & Binary Compilation (cgltf, zero global state)
// ============================================================================

#if !defined( DMAP )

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
	static const byte B_ANIM_MD5_VERSION = 101;
	static const unsigned int B_ANIM_MD5_MAGIC = ( 'B' << 24 ) | ( 'M' << 16 ) | ( 'D' << 8 ) | B_ANIM_MD5_VERSION;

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

	idList<jointAnimInfo_t, TAG_MD5_ANIM> jointInfo;
	jointInfo.SetNum( numJoints );
	int numAnimatedComponents = 0;

	for( int j = 0; j < numJoints; j++ )
	{
		jointInfo[j].nameIndex = animationLib.JointIndex( animJoints[j].doomName.c_str() );
		jointInfo[j].parentNum = animJoints[j].parentNum;
		jointInfo[j].animBits = 0;
		jointInfo[j].firstComponent = 0;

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
			jointInfo[j].animBits = bits;
			jointInfo[j].firstComponent = numAnimatedComponents;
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
			const int bits = jointInfo[j].animBits;
			if( bits == 0 )
			{
				continue;
			}
			const idJointQuat& cur = frameJoints[f * numJoints + j];
			float* p = dst + jointInfo[j].firstComponent;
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
		float* rootComp = componentFrames.Ptr() + jointInfo[0].firstComponent;
		if( jointInfo[0].animBits & ANIM_TX )
		{
			for( int f = 0; f < numFrames; f++ )
			{
				rootComp[numAnimatedComponents * f] -= baseFrame[0].t.x;
			}
			totaldelta.x = rootComp[numAnimatedComponents * ( numFrames - 1 )];
			rootComp++;
		}
		if( jointInfo[0].animBits & ANIM_TY )
		{
			for( int f = 0; f < numFrames; f++ )
			{
				rootComp[numAnimatedComponents * f] -= baseFrame[0].t.y;
			}
			totaldelta.y = rootComp[numAnimatedComponents * ( numFrames - 1 )];
			rootComp++;
		}
		if( jointInfo[0].animBits & ANIM_TZ )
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

	// Serialize binary .bMD5anim stream matching idMD5Anim::LoadBinary
	idFile_Memory* file = new idFile_Memory();
	file->WriteBig( B_ANIM_MD5_MAGIC );
	file->WriteBig( sourceTimeStamp );
	file->WriteBig( numFrames );
	file->WriteBig( frameRate );
	file->WriteBig( animLength );
	file->WriteBig( numJoints );
	file->WriteBig( numAnimatedComponents );

	file->WriteBig( frameBounds.Num() );
	for( int i = 0; i < frameBounds.Num(); i++ )
	{
		file->WriteBig( frameBounds[i][0] );
		file->WriteBig( frameBounds[i][1] );
	}

	file->WriteBig( jointInfo.Num() );
	for( int i = 0; i < jointInfo.Num(); i++ )
	{
		idStr jointName = animationLib.JointName( jointInfo[i].nameIndex );
		file->WriteString( jointName );
		file->WriteBig( jointInfo[i].parentNum );
		file->WriteBig( jointInfo[i].animBits );
		file->WriteBig( jointInfo[i].firstComponent );
	}

	file->WriteBig( baseFrame.Num() );
	for( int i = 0; i < baseFrame.Num(); i++ )
	{
		const idJointQuat& j = baseFrame[i];
		file->WriteBig( j.q.x );
		file->WriteBig( j.q.y );
		file->WriteBig( j.q.z );
		file->WriteBig( j.q.w );
		file->WriteVec3( j.t );
	}

	file->WriteBig( componentFrames.Num() - JOINT_FRAME_PAD_LOCAL );
	for( int i = 0; i < componentFrames.Num(); i++ )
	{
		file->WriteFloat( componentFrames[i] );
	}

	file->WriteVec3( totaldelta );
	file->Seek( 0, FS_SEEK_SET );
	file->TakeDataOwnership();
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
		for( int i = 0; i < numSrcSurfs; i++ )
		{
			modelSurface_t* surf = &staticModel->surfaces[i];
			surf->shader = surfaces[i].shader;
			UpdateSurface( ent, jointBounds, staticModel->jointsInverted, surf, surfaces[i] );
			assert( surf->geometry != NULL );
			surf->geometry->staticModelWithJoints = staticModel;
		}
		if( numSrcSurfs > 0 )
		{
			staticModel->bounds = jointBounds;
		}
		staticModel->SetHasShadowProxySurfaces( hasShadowProxySurfaces );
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
		surf->geometry->staticModelWithJoints = staticModel;
		staticModel->bounds.AddBounds( surf->geometry->bounds );
	}

	staticModel->SetHasShadowProxySurfaces( hasShadowProxySurfaces );
	return staticModel;
#endif
}

void idRenderModelGLTF::TouchData()
{
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		if( surfaces[i].shader != NULL )
		{
			declManager->FindMaterial( surfaces[i].shader->GetName() );
		}
	}
}

void idRenderModelGLTF::Print() const
{
	idRenderModelStatic::Print();
}

void idRenderModelGLTF::List() const
{
	idRenderModelStatic::List();
}

int idRenderModelGLTF::Memory() const
{
	int total = idRenderModelStatic::Memory();
	total += md5joints.MemoryUsed() + defaultPose.MemoryUsed() + invertedDefaultPose.MemoryUsed();
	for( int i = 0; i < md5joints.Num(); i++ )
	{
		total += md5joints[i].name.DynamicMemoryUsed();
	}
	return total;
}

dynamicModel_t idRenderModelGLTF::IsDynamicModel() const
{
	return model_state;
}

int idRenderModelGLTF::NumJoints() const
{
	return md5joints.Num();
}

const idMD5Joint* idRenderModelGLTF::GetJoints() const
{
	if( md5joints.Num() > 0 )
	{
		return &md5joints[0];
	}
	return NULL;
}

jointHandle_t idRenderModelGLTF::GetJointHandle( const char* name ) const
{
	const idMD5Joint* joint = md5joints.Ptr();
	for( int i = 0; i < md5joints.Num(); i++, joint++ )
	{
		if( idStr::Icmp( joint->name.c_str(), name ) == 0 )
		{
			return ( jointHandle_t )i;
		}
	}
	return INVALID_JOINT;
}

const char* idRenderModelGLTF::GetJointName( jointHandle_t handle ) const
{
	if( handle < 0 || handle >= md5joints.Num() )
	{
		return "<invalid joint>";
	}
	return md5joints[handle].name;
}

const idJointQuat* idRenderModelGLTF::GetDefaultPose() const
{
	return defaultPose.Ptr();
}

int idRenderModelGLTF::NearestJoint( int surfaceNum, int a, int b, int c ) const
{
	if( surfaces.Num() == 0 )
	{
		return 0;
	}
	const int clampedSurf = ( surfaceNum >= 0 && surfaceNum < surfaces.Num() ) ? surfaceNum : 0;
	const modelSurface_t& surf = surfaces[clampedSurf];
	if( surf.geometry == NULL || surf.geometry->verts == NULL || surf.geometry->numVerts <= 0 )
	{
		return 0;
	}

	const idDrawVert* verts = surf.geometry->verts;
	const int numVerts = surf.geometry->numVerts;

	int vertNum = 0;
	if( a >= 0 && a < numVerts )
	{
		vertNum = a;
	}
	else if( b >= 0 && b < numVerts )
	{
		vertNum = b;
	}
	else if( c >= 0 && c < numVerts )
	{
		vertNum = c;
	}
	else
	{
		return 0;
	}

	const idDrawVert& vert = verts[vertNum];
	int bestWeight = -1;
	int bestJoint = 0;
	for( int i = 0; i < 4; i++ )
	{
		if( vert.color2[i] > bestWeight )
		{
			bestWeight = vert.color2[i];
			bestJoint = vert.color[i];
		}
	}
	return bestJoint;
}

int idRenderModelGLTF::NumRtSkinSurfaces() const
{
	return ( purged || model_state == DM_STATIC || md5joints.Num() <= 0 ) ? 0 : surfaces.Num();
}

bool idRenderModelGLTF::GetRtSkinSurface( int index, rtSkinSurface_t& out ) const
{
	if( purged || model_state == DM_STATIC || md5joints.Num() <= 0 || index < 0 || index >= surfaces.Num() )
	{
		return false;
	}
	const modelSurface_t& s = surfaces[index];
	if( s.geometry == NULL || s.shader == NULL || s.geometry->verts == NULL || s.geometry->indexes == NULL || s.geometry->numVerts <= 0 || s.geometry->numIndexes < 3 )
	{
		return false;
	}
	out.shader = s.shader;
	out.verts = s.geometry->verts;
	out.indexes = s.geometry->indexes;
	out.numVerts = s.geometry->numVerts;
	out.numIndexes = s.geometry->numIndexes;
	return true;
}

idBounds idRenderModelGLTF::Bounds( const struct renderEntity_s* ent ) const
{
	if( ent == NULL || model_state == DM_STATIC )
	{
		return bounds;
	}
	return ent->bounds;
}
