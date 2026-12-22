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

#include <cmath>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

idCVar r_useCachedDynamicModels( "r_useCachedDynamicModels", "1", CVAR_RENDERER | CVAR_BOOL, "cache snapshots of dynamic models" );
idCVar r_gltfMergeSkinnedSurfaces( "r_gltfMergeSkinnedSurfaces", "0", CVAR_RENDERER | CVAR_BOOL, "WP-F2: merge compatible rigged glTF primitives sharing (shader, generateNormals, hasTangents)" );
idCVar gltf_animSampleRate( "gltf_animSampleRate", "24", CVAR_SYSTEM | CVAR_INTEGER | CVAR_NEW, "Default sample rate when converting glTF animations without clip fps metadata" );
idCVar gltf_forceBspMeshTexture( "gltf_forceBspMeshTexture", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_NEW, "Replace glTF material names with test wall texture" );

static const byte GLMB_VERSION = 110;	// 110: WP-F2 canonical descending skin weights, mergeSkinnedSurfaces flag, surfaceSkinBounds
static const unsigned int GLMB_MAGIC = ( 'M' << 24 ) | ( 'L' << 16 ) | ( 'G' << 8 ) | GLMB_VERSION;

void StripGltfOptionsSuffix( idStr& path )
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

bool LoadCgltfFromVfs( const char* gltfPath, cgltf_data** outData )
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

ID_TIME_T ComputeSourceTimestampFromCgltf( const char* gltfPath, const cgltf_data* data )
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

idMat4 ColumnMajorToIdMat4( const cgltf_float m[16] )
{
	return idMat4(
		m[0], m[4], m[8],  m[12],
		m[1], m[5], m[9],  m[13],
		m[2], m[6], m[10], m[14],
		m[3], m[7], m[11], m[15] );
}

idQuat GltfQuatToDoom( const float qx, const float qy, const float qz, const float qw )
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

idQuat CanonicalizePositiveW( const idQuat& inQ )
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

void ComputeGlobalTransform( const idImportOptions* opts, idMat4& outFullTransform, idMat3& outRotMat, float& outScale )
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
float GltfScaleDeviation( const idMat4& m, float& outScale )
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

idJointMat OrthonormalizeToRigidJointMat( const idMat4& m, float* outAvgScale )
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

// ============================================================================
// Node Lookup, Extras JSON & Skeleton Helpers
// ============================================================================

int FindNodeIndex( const cgltf_data* data, const cgltf_node* node )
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

const cgltf_node* FindNodeByName( const cgltf_data* data, const char* name )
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

const cgltf_skin* FindSkinByArmatureName( const cgltf_data* data, const char* armatureName )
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

bool MatchesKeepList( const cgltf_data* data, const idStrList& keepList, idList<gltfJointEntry_t>& joints )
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

void TopologicalSortJoints( idList<gltfJointEntry_t>& joints, int* oldToNewOut )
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

bool ParseClipExtrasFromJson( const cgltf_data* data, const char* clipName, float& outFps, int& outFrames, bool* outLegacyDoomTangents )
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
// idRenderModelGLTF Methods
// ============================================================================

idRenderModelGLTF::idRenderModelGLTF()
	: rootID( -1 )
	, hasAnimations( false )
	, maxJointVertDist( 1.0f )
	, model_state( DM_STATIC )
{
}

idRenderModelGLTF::~idRenderModelGLTF()
{
	// Clear glTF-specific allocations only; ~idRenderModelStatic() calls idRenderModelStatic::PurgeModel() once.
	ClearGLTFData();
}

void idRenderModelGLTF::ClearGLTFData()
{
	sharesRigWithBase = false;
	hasAnimations = false;
	maxJointVertDist = 1.0f;
	model_state = DM_STATIC;
	md5joints.Clear();
	defaultPose.Clear();
	invertedDefaultPose.Clear();
	surfaceSkinBounds.Clear();
}

void idRenderModelGLTF::BuildSurfaceSkinBounds()
{
	surfaceSkinBounds.Clear();
	if( md5joints.Num() <= 0 || surfaces.Num() <= 0 )
	{
		return;
	}
	surfaceSkinBounds.SetGranularity( 1 );
	surfaceSkinBounds.SetNum( surfaces.Num() );
	for( int s = 0; s < surfaces.Num(); s++ )
	{
		const srfTriangles_t* tri = surfaces[s].geometry;
		if( tri != NULL && tri->verts != NULL && tri->numVerts > 0 && invertedDefaultPose.Num() >= md5joints.Num() )
		{
			R_BuildSurfaceSkinBounds( tri->verts, tri->numVerts, invertedDefaultPose.Ptr(), md5joints.Num(), surfaceSkinBounds[s] );
		}
		else
		{
			surfaceSkinBounds[s].Clear();
		}
	}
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
	ClearGLTFData();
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

	if( !before.name.IsEmpty() && before.name.Icmp( "<undefined>" ) != 0 )
	{
		name = before.name;
	}

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) || magic != GLMB_MAGIC )
	{
		refuse();
		return false;
	}

	byte mergeSkinnedFlag = 0;
	if( CacheFile_BytesLeft( file ) < 1 || file->ReadBig( mergeSkinnedFlag ) != sizeof( mergeSkinnedFlag ) || mergeSkinnedFlag > 1 )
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
	idList<bool> surfRepaired;
	bool anyRepaired = false;
	bool mergeFlagMismatch = false;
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
		// Only skinned/rigged glTF caches depend on r_gltfMergeSkinnedSurfaces; static glTF models hit cache regardless.
		if( num > 0 && mergeSkinnedFlag != ( r_gltfMergeSkinnedSurfaces.GetBool() ? 1 : 0 ) )
		{
			mergeFlagMismatch = true;
			return "mergeSkinnedFlag mismatch";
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
			// Defensive reader tolerance for multi-root skeletons (offset == -1 for i > 0)
			// even though the engine importer currently parents extra roots under joint 0.
			if( ( i == 0 ) ? ( offset != -1 ) : ( offset < -1 || offset >= i ) )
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
			surfRepaired.SetNum( surfaces.Num() );
			for( int s = 0; s < surfaces.Num(); s++ )
			{
				surfRepaired[s] = false;
				srfTriangles_t* tri = surfaces[s].geometry;
				if( tri == NULL || tri->verts == NULL )
				{
					continue;
				}
				for( int v = 0; v < tri->numVerts; v++ )
				{
					idDrawVert& dv = tri->verts[v];
					int wsum = 0;
					for( int k = 0; k < 4; k++ )
					{
						wsum += dv.color2[k];
						if( dv.color2[k] > 0 && dv.color[k] >= md5joints.Num() )
						{
							return "a vertex weight past the joints";
						}
					}
					if( wsum == 0 )
					{
						return "a vertex weight past the joints";
					}
					if( R_NormalizeSkinWeights( dv.color, dv.color2, md5joints.Num() ) )
					{
						surfRepaired[s] = true;
						anyRepaired = true;
					}
				}
			}
		}
		return NULL;
	};

	const char* refusal = readGLTF();
	if( refusal != NULL )
	{
		if( !mergeFlagMismatch )
		{
			common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), refusal );
		}
		refuse();
		return false;
	}

	if( md5joints.Num() > 0 && anyRepaired )
	{
		idStr cleanSrc = !resolvedGltfSource.IsEmpty() ? resolvedGltfSource : ( !gltfFileName.IsEmpty() ? gltfFileName : name );
		gltfManager::StripIdentifier( cleanSrc );
		const int sourceLayer = ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && !cleanSrc.IsEmpty() ) ? fileSystem->GetFileLayer( cleanSrc.c_str() ) : -1;
		const char* cacheName = file->GetName();
		const int cacheLayer = ( cacheName != NULL && cacheName[0] != '\0' ) ? fileSystem->GetFileLayer( cacheName ) : -1;
		idResourceCacheEntry rc;
		const bool inResource = ( cacheLayer >= 0 ) && fileSystem->UsingResourceFiles()
			&& fileSystem->GetResourceCacheEntry( cacheName, rc, cacheLayer );
		const bool preferPacked = fileSystem->InProductionMode()
			|| ( inResource && cvarSystem->GetCVarInteger( "fs_resourceLoadPriority" ) == 1 && sourceLayer <= cacheLayer );
		if( sourceLayer >= 0 && !preferPacked )
		{
			common->Warning( "binary model %s: v110 vertex weights violated canonical invariants: the cache is not used", file->GetName() );
			refuse();
			return false;
		}
	}

	model_state = ( md5joints.Num() > 0 ) ? DM_CACHED : DM_STATIC;
	purged = false;
	if( md5joints.Num() > 0 )
	{
		BuildSurfaceSkinBounds();
		if( anyRepaired )
		{
			common->Warning( "binary model %s: sourceless v110 vertex weights violated canonical invariants and were repaired in-place", file->GetName() );
			for( int s = 0; s < surfaceSkinBounds.Num() && s < surfRepaired.Num(); s++ )
			{
				if( surfRepaired[s] )
				{
					surfaceSkinBounds[s].untrusted = true;
				}
			}
		}
	}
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
	const byte mergeSkinnedFlag = ( md5joints.Num() > 0 && r_gltfMergeSkinnedSurfaces.GetBool() ) ? 1 : 0;
	file->WriteBig( mergeSkinnedFlag );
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
	total += ( int )( md5joints.MemoryUsed() + defaultPose.MemoryUsed() + invertedDefaultPose.MemoryUsed() + surfaceSkinBounds.MemoryUsed() );
	for( int i = 0; i < surfaceSkinBounds.Num(); i++ )
	{
		total += ( int )surfaceSkinBounds[i].joints.MemoryUsed();
	}
	for( int i = 0; i < md5joints.Num(); i++ )
	{
		total += ( int )md5joints[i].name.DynamicMemoryUsed();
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
