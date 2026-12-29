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
#include "TraceSkinCache.h"
#endif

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
	, binaryGltfJointsPool( NULL )
	, binaryGltfJointsPoolCount( 0 )
	, binaryGltfSkinBoundsPool( NULL )
	, binaryGltfSkinBoundsPoolCount( 0 )
{
}

idRenderModelGLTF::~idRenderModelGLTF()
{
#if !defined( DMAP )
	R_TraceSkinCache_PurgeModel( this );
#endif
	// Clear glTF-specific allocations (destroying placement-new'd arrays in binaryTriPool's tail)
	// strictly BEFORE ~idRenderModelStatic() runs PurgeModel() to free binaryTriPool and binarySlab.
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

	if( binaryGltfSkinBoundsPool != NULL )
	{
		for( int i = 0; i < binaryGltfSkinBoundsPoolCount; i++ )
		{
			binaryGltfSkinBoundsPool[i].~surfaceSkinBounds_t();
		}
		binaryGltfSkinBoundsPool = NULL;
		binaryGltfSkinBoundsPoolCount = 0;
	}
	if( binaryGltfJointsPool != NULL )
	{
		for( int i = 0; i < binaryGltfJointsPoolCount; i++ )
		{
			binaryGltfJointsPool[i].~idMD5Joint();
		}
		binaryGltfJointsPool = NULL;
		binaryGltfJointsPoolCount = 0;
	}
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
#if !defined( DMAP )
	R_TraceSkinCache_PurgeModel( this );
#endif
	// Destroy placement-new'd glTF metadata in binaryTriPool's tail BEFORE freeing binaryTriPool/binarySlab.
	ClearGLTFData();
	idRenderModelStatic::PurgeModel();
}

static ID_INLINE bool GltfVertWeightsAreCanonical( const idDrawVert& dv, int numJoints ) noexcept
{
	const int wsum = ( int )dv.color2[0] + ( int )dv.color2[1] + ( int )dv.color2[2] + ( int )dv.color2[3];
	if( wsum != 255 )
	{
		return false;
	}
	for( int k = 0; k < 4; ++k )
	{
		if( dv.color2[k] == 0 )
		{
			if( dv.color[k] != 0 )
			{
				return false;
			}
		}
		else if( ( int )dv.color[k] >= numJoints )
		{
			return false;
		}
	}
	for( int k = 0; k < 3; ++k )
	{
		if( dv.color2[k] < dv.color2[k + 1] )
		{
			return false;
		}
		if( dv.color2[k] == dv.color2[k + 1] && dv.color2[k] > 0 && dv.color[k] >= dv.color[k + 1] )
		{
			return false;
		}
	}
	return true;
}

bool idRenderModelGLTF::LoadUbcBglbModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp )
{
	if( file == NULL )
	{
		return false;
	}

	idBinContainerReader reader;
	if( !reader.OpenFromFile( file, UBC_MODEL_ASSET_BGLB, UBC_BGLB_FORMAT_VERSION, UBC_BGLB_FORMAT_VERSION ) )
	{
		common->Warning( "binary model %s: UBC1 BGLB open failed (%s): the cache is not used", file->GetName(), reader.GetLastError() );
		return false;
	}

	static const char* const kKnownSections[] =
	{
		"META", "STRS", "SURF", "VERT", "INDX", "SILX", "MIRV", "DUPV", "DTRI", "MOCV", "MOCI",
		"JNTS", "DPOS", "IPOS", "SBND"
	};
	if( !reader.ValidateRequiredSections( kKnownSections, ( int )( sizeof( kKnownSections ) / sizeof( kKnownSections[0] ) ) ) )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), reader.GetLastError() );
		return false;
	}

	const ubcHeader_t& hdr = reader.GetHeader();
	if( ( hdr.assetFlags & ~UBC_BGLB_KNOWN_AFLAGS ) != 0u )
	{
		common->Warning( "binary model %s: unknown BGLB assetFlags 0x%08x: the cache is not used", file->GetName(), ( unsigned int )hdr.assetFlags );
		return false;
	}

	idBinSpanReader metaSpan;
	ubcBglbMeta_t meta;
	if( !reader.GetSectionSpan( "META", metaSpan ) ||
		metaSpan.Size() != sizeof( meta ) ||
		!metaSpan.ReadPOD( meta ) )
	{
		common->Warning( "binary model %s: missing or invalid BGLB META section: the cache is not used", file->GetName() );
		return false;
	}

	if( meta.reserved != 0u ||
		!R_AllFiniteFloats( meta.bounds, 6 ) ||
		!std::isfinite( meta.maxJointVertDist ) ||
		meta.numJoints > 256u ||
		( meta.modelFlags & ~UBC_MODEL_KNOWN_FLAGS ) != 0u ||
		meta.gltfFlags != hdr.assetFlags ||
		( ( hdr.assetFlags & UBC_BGLB_AFLAG_IS_SKINNED ) != 0u ) != ( meta.numJoints > 0u ) ||
		( meta.modelState != DM_STATIC && meta.modelState != DM_CACHED && meta.modelState != DM_CONTINUOUS ) )
	{
		common->Warning( "binary model %s: invalid BGLB META fields: the cache is not used", file->GetName() );
		return false;
	}

	// Only skinned/rigged glTF caches depend on r_gltfMergeSkinnedSurfaces; static glTF models hit cache regardless.
	if( meta.numJoints > 0u )
	{
		const bool cachedMerged = ( ( hdr.assetFlags & UBC_BGLB_AFLAG_MERGED_SKINNED ) != 0u );
		if( cachedMerged != r_gltfMergeSkinnedSurfaces.GetBool() )
		{
			return false;
		}
	}

	// Equality check on declSourceTimeStamp
	if( !fileSystem->InProductionMode() &&
		declSourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && declSourceTimeStamp != 0 &&
		( int64_t )declSourceTimeStamp != meta.declSourceTimeStamp )
	{
		return false;
	}

	ubcModelSurfacesView_t surfView;
	idStr surfErr;
	if( !R_ValidateModelSurfacesUBC( reader, meta.numSurfaces, surfView, &surfErr ) )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), surfErr.c_str() );
		return false;
	}

	const byte* strsPtr = reader.GetSlab().Data() + surfView.strsOff;
	if( !R_ValidateUbcStringOffset( strsPtr, surfView.strsSize, meta.nameStrOff, 4096u ) ||
		!R_ValidateUbcStringOffset( strsPtr, surfView.strsSize, meta.declModelDefNameStrOff, 4096u ) ||
		!R_ValidateUbcStringOffset( strsPtr, surfView.strsSize, meta.commandLineStrOff, 4096u ) ||
		!R_ValidateUbcStringOffset( strsPtr, surfView.strsSize, meta.gltfFileNameStrOff, 4096u ) ||
		!R_ValidateUbcStringOffset( strsPtr, surfView.strsSize, meta.rootNameStrOff, 4096u ) ||
		!R_ValidateUbcStringOffset( strsPtr, surfView.strsSize, meta.resolvedGltfSourceStrOff, 4096u ) )
	{
		common->Warning( "binary model %s: invalid BGLB META string offset: the cache is not used", file->GetName() );
		return false;
	}

	const char* cmdStr = reinterpret_cast<const char*>( strsPtr + meta.commandLineStrOff );
	const size_t cmdLen = strlen( cmdStr );
	const uint32_t expectedCmdCRC = ( cmdLen > 0u ) ? UbcCRC32( cmdStr, cmdLen ) : 0u;
	if( hdr.sourceCRC != expectedCmdCRC )
	{
		common->Warning( "binary model %s: BGLB commandLine CRC32 mismatch: the cache is not used", file->GetName() );
		return false;
	}

	idStr cleanSrc = !resolvedGltfSource.IsEmpty() ? resolvedGltfSource
		: ( strsPtr[ meta.gltfFileNameStrOff ] != 0u ? idStr( reinterpret_cast<const char*>( strsPtr + meta.gltfFileNameStrOff ) ) : name );
	gltfManager::StripIdentifier( cleanSrc );
	StripGltfOptionsSuffix( cleanSrc );
	const bool preferPacked = R_CheckLegacyModelFallbackAllowed( cleanSrc.c_str(), file->GetName(), sourceTimeStamp );

	// Check effectiveSourceTimeStamp (catches external .bin buffer edits on .gltf files as well as direct caller staleness)
	if( !fileSystem->InProductionMode() && !preferPacked &&
		sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && sourceTimeStamp != 0 )
	{
		const int64_t storedEffTs = ( meta.effectiveSourceTimeStamp != 0 ) ? meta.effectiveSourceTimeStamp : hdr.sourceTimestamp;
		if( storedEffTs != ( int64_t )sourceTimeStamp )
		{
			return false;
		}
	}

	ubcRiggedSkeletonView_t skelView;
	idStr skelErr;
	bool anyWeightViolation = false;
	if( meta.numJoints > 0u )
	{
		if( !R_ValidateRiggedSkeletonUBC( reader, strsPtr, surfView.strsSize, meta.numJoints, meta.numSurfaces, skelView, &skelErr ) )
		{
			common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), skelErr.c_str() );
			return false;
		}

		// Belt-and-suspenders WP-F2 read-only vertex weight audit before adopting slab
		const ubcModelSurfaceDesc_t* diskSurfs = ( surfView.numSurfaces > 0u )
			? reinterpret_cast<const ubcModelSurfaceDesc_t*>( reader.GetSlab().Data() + surfView.surfOff )
			: NULL;
		const idDrawVert* diskVerts = ( surfView.totalVerts > 0u )
			? reinterpret_cast<const idDrawVert*>( reader.GetSlab().Data() + surfView.vertOff )
			: NULL;
		for( uint32_t s = 0u; s < surfView.numSurfaces; ++s )
		{
			const ubcModelSurfaceDesc_t& sd = diskSurfs[s];
			if( ( sd.triFlags & UBC_SURF_FLAG_HAS_GEOMETRY ) == 0u ||
				( sd.triFlags & UBC_SURF_FLAG_HAS_VERTS ) == 0u ||
				sd.numVerts == 0u )
			{
				continue;
			}
			for( uint32_t v = 0u; v < sd.numVerts; ++v )
			{
				const idDrawVert& dv = diskVerts[ sd.firstVert + v ];
				int wsum = 0;
				for( int k = 0; k < 4; ++k )
				{
					wsum += dv.color2[k];
					if( dv.color2[k] > 0 && ( uint32_t )dv.color[k] >= meta.numJoints )
					{
						common->Warning( "binary model %s: BGLB vertex weight joint OOB: the cache is not used", file->GetName() );
						return false;
					}
				}
				if( wsum == 0 )
				{
					common->Warning( "binary model %s: BGLB vertex has zero total weight: the cache is not used", file->GetName() );
					return false;
				}
				if( !GltfVertWeightsAreCanonical( dv, ( int )meta.numJoints ) )
				{
					anyWeightViolation = true;
				}
			}
		}

		if( anyWeightViolation && !preferPacked )
		{
			common->Warning( "binary model %s: BGLB v111 vertex weights violated canonical invariants: the cache is not used", file->GetName() );
			return false;
		}
	}

	// PurgeModel() does not clear name or resolvedGltfSource, so no pre-purge idStr copies are needed.
	common->UpdateLevelLoadPacifier();
	PurgeModel();

	if( !reader.DetachSlab( binarySlab ) )
	{
		return false;
	}

	// Pack binaryTriPool + optional rigged (idMD5Joint[] + surfaceSkinBounds_t[]) into ONE single TAG_MODEL allocation!
	size_t extraBytes = 0u;
	size_t jointsTailOff = 0u;
	size_t sbndTailOff = 0u;
	const size_t extraAlign = ( alignof( idMD5Joint ) > alignof( surfaceSkinBounds_t ) )
		? alignof( idMD5Joint )
		: alignof( surfaceSkinBounds_t );
	if( meta.numJoints > 0u )
	{
		jointsTailOff = 0u;
		const size_t jointsBytes = ( size_t )meta.numJoints * sizeof( idMD5Joint );
		const size_t sbndAlign = alignof( surfaceSkinBounds_t );
		sbndTailOff = ( jointsBytes + sbndAlign - 1u ) & ~( sbndAlign - 1u );
		extraBytes = sbndTailOff + ( size_t )meta.numSurfaces * sizeof( surfaceSkinBounds_t );
	}

	void* extraRaw = NULL;
	srfTriangles_t* triPool = NULL;
	if( surfView.numSurfaces > 0u || extraBytes > 0u )
	{
		triPool = AllocateBinaryTriPool( ( int )surfView.numSurfaces, extraBytes, extraAlign, &extraRaw );
		if( triPool == NULL )
		{
			binarySlab.Reset();
			return false;
		}
	}

	byte* const slabBase = binarySlab.MutableData();
	R_BindModelSurfacesFromSlab( slabBase, surfView, surfaces, triPool );

	if( meta.numJoints > 0u )
	{
		byte* const extraBytesPtr = reinterpret_cast<byte*>( extraRaw );
		binaryGltfJointsPool = reinterpret_cast<idMD5Joint*>( extraBytesPtr + jointsTailOff );
		binaryGltfJointsPoolCount = ( int )meta.numJoints;
		if( meta.numSurfaces > 0u )
		{
			binaryGltfSkinBoundsPool = reinterpret_cast<surfaceSkinBounds_t*>( extraBytesPtr + sbndTailOff );
			binaryGltfSkinBoundsPoolCount = ( int )meta.numSurfaces;
		}

		idJointQuat* dposSlabPtr = NULL;
		idJointMat* iposSlabPtr = NULL;
		R_BindRiggedSkeletonFromSlab( slabBase, surfView.strsOff, skelView,
									  binaryGltfJointsPool, binaryGltfSkinBoundsPool,
									  dposSlabPtr, iposSlabPtr );
		md5joints.SetExternal( binaryGltfJointsPool, ( int )meta.numJoints );
		defaultPose.SetExternal( dposSlabPtr, ( int )meta.numJoints );
		invertedDefaultPose.SetExternal( iposSlabPtr, ( int )skelView.numInvJoints );
		if( meta.numSurfaces > 0u )
		{
			surfaceSkinBounds.SetExternal( binaryGltfSkinBoundsPool, ( int )meta.numSurfaces );
		}
	}

	const char* const strs = reinterpret_cast<const char*>( slabBase + surfView.strsOff );
	bounds[0].Set( meta.bounds[0], meta.bounds[1], meta.bounds[2] );
	bounds[1].Set( meta.bounds[3], meta.bounds[4], meta.bounds[5] );
	timeStamp = ( meta.effectiveSourceTimeStamp != 0 ) ? ( ID_TIME_T )meta.effectiveSourceTimeStamp : ( ID_TIME_T )hdr.sourceTimestamp;
	declTimeStamp = ( ID_TIME_T )meta.declSourceTimeStamp;

	if( name.IsEmpty() || name.Icmp( "<undefined>" ) == 0 )
	{
		name = strs + meta.nameStrOff;
	}
	declModelDefName = strs + meta.declModelDefNameStrOff;
	commandLine = strs + meta.commandLineStrOff;
	gltfFileName = strs + meta.gltfFileNameStrOff;
	rootName = strs + meta.rootNameStrOff;
	if( resolvedGltfSource.IsEmpty() )
	{
		resolvedGltfSource = strs + meta.resolvedGltfSourceStrOff;
	}

	rootID = meta.rootID;
	hasAnimations = ( ( hdr.assetFlags & UBC_BGLB_AFLAG_HAS_ANIMATIONS ) != 0u );
	maxJointVertDist = meta.maxJointVertDist;
	model_state = ( md5joints.Num() > 0 ) ? DM_CACHED : DM_STATIC;

	isStaticWorldModel       = ( meta.modelFlags & UBC_MODEL_FLAG_STATIC_WORLD ) != 0u;
	defaulted                = ( meta.modelFlags & UBC_MODEL_FLAG_DEFAULTED ) != 0u;
	fastLoad                 = ( meta.modelFlags & UBC_MODEL_FLAG_FAST_LOAD ) != 0u;
	reloadable               = ( meta.modelFlags & UBC_MODEL_FLAG_RELOADABLE ) != 0u;
	levelLoadReferenced      = ( meta.modelFlags & UBC_MODEL_FLAG_LEVEL_REFERENCED ) != 0u;
	hasDrawingSurfaces       = ( meta.modelFlags & UBC_MODEL_FLAG_HAS_DRAW ) != 0u;
	hasInteractingSurfaces   = ( meta.modelFlags & UBC_MODEL_FLAG_HAS_INTERACT ) != 0u;
	hasShadowCastingSurfaces = ( meta.modelFlags & UBC_MODEL_FLAG_HAS_SHADOW ) != 0u;
	referencedSurfaces       = false;
	purged                   = false;

	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	for( int s = 0; s < surfaces.Num(); ++s )
	{
		srfTriangles_t* tri = surfaces[s].geometry;
		if( tri == NULL )
		{
			continue;
		}
		const bool isOcc = ( surfaces[s].shader != NULL && surfaces[s].shader->IsOccluder() );
		if( isOcc )
		{
			hasOccluderSurfaces = true;
		}
		if( surfaces[s].shader != NULL && surfaces[s].shader->IsShadowProxy() )
		{
			hasShadowProxySurfaces = true;
		}
		if( isStaticWorldModel || isOcc )
		{
			if( tri->mocVerts == NULL || tri->mocIndexes == NULL )
			{
				R_CreateMaskedOcclusionCullingTris( tri );
			}
		}
		else
		{
			tri->mocVerts = NULL;
			tri->mocIndexes = NULL;
		}
	}

	if( md5joints.Num() > 0 && anyWeightViolation )
	{
		common->Warning( "binary model %s: sourceless BGLB v111 vertex weights violated canonical invariants and were repaired in-place", file->GetName() );
		for( int s = 0; s < surfaces.Num(); ++s )
		{
			srfTriangles_t* tri = surfaces[s].geometry;
			if( tri == NULL || tri->verts == NULL )
			{
				continue;
			}
			bool repaired = false;
			for( int v = 0; v < tri->numVerts; ++v )
			{
				if( R_NormalizeSkinWeights( tri->verts[v].color, tri->verts[v].color2, md5joints.Num() ) )
				{
					repaired = true;
				}
			}
			if( repaired && s < surfaceSkinBounds.Num() )
			{
				R_BuildSurfaceSkinBounds( tri->verts, tri->numVerts, invertedDefaultPose.Ptr(), md5joints.Num(), surfaceSkinBounds[s] );
				surfaceSkinBounds[s].untrusted = true;
			}
		}
	}

	return true;
}

bool idRenderModelGLTF::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp )
{
	if( file == NULL )
	{
		return false;
	}

	// WP-BC3: Sniff "UBC1" BEFORE calling legacy idRenderModelStatic::LoadBinaryModel!
	const int64 startPos = file->Tell64();
	byte sniff[4] = {};
	bool haveSniff = false;
	if( startPos == 0 )
	{
		int64 memLen = 0;
		const byte* memPtr = file->GetMemoryBuffer( &memLen );
		if( memPtr != NULL )
		{
			if( memLen >= 4 && memcmp( memPtr, UBC_MAGIC, 4 ) == 0 )
			{
				return LoadUbcBglbModel( file, sourceTimeStamp, declSourceTimeStamp );
			}
		}
		else
		{
			if( file->Read( sniff, 4 ) != 4 )
			{
				return false;
			}
			haveSniff = true;
			if( memcmp( sniff, UBC_MAGIC, 4 ) == 0 )
			{
				file->Seek64( 0, FS_SEEK_SET );
				return LoadUbcBglbModel( file, sourceTimeStamp, declSourceTimeStamp );
			}
		}
	}

	// Legacy chained BRM + GLMB v110 read-only fallback:
	// Reject when loose .glb/.gltf exists and !preferPacked so it regenerates standalone UBC1 'BGLB' v111.
	idStr cleanSrcCheck = !resolvedGltfSource.IsEmpty() ? resolvedGltfSource : ( !gltfFileName.IsEmpty() ? gltfFileName : name );
	gltfManager::StripIdentifier( cleanSrcCheck );
	StripGltfOptionsSuffix( cleanSrcCheck );
	if( !R_CheckLegacyModelFallbackAllowed( cleanSrcCheck.c_str(), file->GetName(), sourceTimeStamp ) )
	{
		return false;
	}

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

	if( !LoadLegacyBrmModel( file, sourceTimeStamp, true, haveSniff ? sniff : NULL ) )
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

	if( cleanSrcCheck.IsEmpty() || cleanSrcCheck.Icmp( "<undefined>" ) == 0 )
	{
		idStr postSrc = !resolvedGltfSource.IsEmpty() ? resolvedGltfSource : ( !gltfFileName.IsEmpty() ? gltfFileName : name );
		gltfManager::StripIdentifier( postSrc );
		StripGltfOptionsSuffix( postSrc );
		if( !R_CheckLegacyModelFallbackAllowed( postSrc.c_str(), file->GetName(), sourceTimeStamp ) )
		{
			refuse();
			return false;
		}
	}

	if( md5joints.Num() > 0 && anyRepaired )
	{
		idStr cleanSrc = !resolvedGltfSource.IsEmpty() ? resolvedGltfSource : ( !gltfFileName.IsEmpty() ? gltfFileName : name );
		gltfManager::StripIdentifier( cleanSrc );
		const int sourceLayer = ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && !cleanSrc.IsEmpty() ) ? fileSystem->GetFileLayer( cleanSrc.c_str() ) : -1;
		const char* cacheName = file->GetName();
		const int cacheLayer = ( cacheName != NULL && cacheName[0] != '\0' ) ? fileSystem->GetFileLayer( cacheName ) : -1;
		const bool inPack = ( cacheLayer >= 0 ) && FS_LayerPackHoldsFile( cacheName, cacheLayer );
		const bool preferPacked = fileSystem->InProductionMode()
			|| ( inPack && cvarSystem->GetCVarInteger( "fs_resourceLoadPriority" ) == 1 && sourceLayer <= cacheLayer );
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

bool idRenderModelGLTF::WriteBinaryModelWithLength( idFile* file, ID_TIME_T sourceTimeStamp, uint64 sourceLength ) const
{
	if( file == NULL )
	{
		return false;
	}

	const int numJoints = md5joints.Num();
	if( numJoints < 0 || numJoints > 256 )
	{
		return false;
	}

	ubcStringPoolBuilder_t strs;
	idList<ubcModelSurfaceDesc_t, TAG_TEMP> surfDescs;
	ubcModelSurfacesPlan_t surfPlan;
	if( !R_PrepareModelSurfacesUBC( surfaces, strs, surfDescs, surfPlan ) )
	{
		common->Warning( "idRenderModelGLTF::WriteBinaryModelWithLength(%s): invalid surface geometry", name.c_str() );
		return false;
	}

	ubcBglbMeta_t meta;
	memset( &meta, 0, sizeof( meta ) );
	meta.bounds[0] = bounds[0][0];
	meta.bounds[1] = bounds[0][1];
	meta.bounds[2] = bounds[0][2];
	meta.bounds[3] = bounds[1][0];
	meta.bounds[4] = bounds[1][1];
	meta.bounds[5] = bounds[1][2];
	meta.numSurfaces = ( uint32_t )surfaces.Num();
	meta.numJoints = ( uint32_t )numJoints;

	uint32_t mFlags = 0u;
	if( isStaticWorldModel )       { mFlags |= UBC_MODEL_FLAG_STATIC_WORLD; }
	if( defaulted )                { mFlags |= UBC_MODEL_FLAG_DEFAULTED; }
	if( fastLoad )                 { mFlags |= UBC_MODEL_FLAG_FAST_LOAD; }
	if( reloadable )               { mFlags |= UBC_MODEL_FLAG_RELOADABLE; }
	if( levelLoadReferenced )      { mFlags |= UBC_MODEL_FLAG_LEVEL_REFERENCED; }
	if( hasDrawingSurfaces )       { mFlags |= UBC_MODEL_FLAG_HAS_DRAW; }
	if( hasInteractingSurfaces )   { mFlags |= UBC_MODEL_FLAG_HAS_INTERACT; }
	if( hasShadowCastingSurfaces ) { mFlags |= UBC_MODEL_FLAG_HAS_SHADOW; }
	if( hasOccluderSurfaces )      { mFlags |= UBC_MODEL_FLAG_HAS_OCCLUDER; }
	if( hasShadowProxySurfaces )   { mFlags |= UBC_MODEL_FLAG_HAS_SHADOW_PROXY; }
	meta.modelFlags = mFlags;
	meta.modelState = ( int32_t )model_state;
	meta.rootID = rootID;
	meta.maxJointVertDist = maxJointVertDist;
	meta.declSourceTimeStamp = ( int64_t )declTimeStamp;
	const bool isGltfJson = idStr::CheckExtension( gltfFileName.c_str(), ".gltf" ) || idStr::CheckExtension( resolvedGltfSource.c_str(), ".gltf" );
	meta.effectiveSourceTimeStamp = isGltfJson
		? ( ( timeStamp != 0 && timeStamp != FILE_NOT_FOUND_TIMESTAMP ) ? ( int64_t )timeStamp : ( int64_t )sourceTimeStamp )
		: 0LL;

	meta.nameStrOff = strs.Add( name.c_str() );
	meta.declModelDefNameStrOff = strs.Add( declModelDefName.c_str() );
	meta.commandLineStrOff = strs.Add( commandLine.c_str() );
	meta.gltfFileNameStrOff = strs.Add( gltfFileName.c_str() );
	meta.rootNameStrOff = strs.Add( rootName.c_str() );
	meta.resolvedGltfSourceStrOff = strs.Add( resolvedGltfSource.c_str() );

	uint32_t aFlags = 0u;
	if( numJoints > 0 && r_gltfMergeSkinnedSurfaces.GetBool() )
	{
		aFlags |= UBC_BGLB_AFLAG_MERGED_SKINNED;
	}
	if( hasAnimations )
	{
		aFlags |= UBC_BGLB_AFLAG_HAS_ANIMATIONS;
	}
	if( numJoints > 0 )
	{
		aFlags |= UBC_BGLB_AFLAG_IS_SKINNED;
	}
	meta.gltfFlags = aFlags;

	ubcJointDesc_t jointDescs[ 256 ];
	for( int i = 0; i < numJoints; ++i )
	{
		jointDescs[i].nameStrOff = strs.Add( md5joints[i].name.c_str() );
		jointDescs[i].parentIndex = ( md5joints[i].parent != NULL ) ? ( int32_t )( md5joints[i].parent - md5joints.Ptr() ) : -1;
	}

	const uint32_t cmdCRC = ( !commandLine.IsEmpty() )
		? UbcCRC32( commandLine.c_str(), ( size_t )commandLine.Length() )
		: 0u;

	const uint16_t totalSections = ( uint16_t )( 2u + surfPlan.numSections + ( ( numJoints > 0 ) ? 4u : 0u ) );
	const size_t reserveBytes =
		sizeof( ubcHeader_t ) + ( size_t )totalSections * sizeof( ubcSectionEntry_t ) +
		sizeof( meta ) + ( size_t )strs.Size() + surfPlan.estimatedPayloadBytes +
		( ( numJoints > 0 )
			? ( ( size_t )numJoints * ( sizeof( ubcJointDesc_t ) + sizeof( idJointQuat ) ) +
				( size_t )SIMD_ROUND_JOINTS( numJoints ) * sizeof( idJointMat ) +
				( size_t )surfaces.Num() * ( sizeof( ubcSurfaceSkinBoundsDesc_t ) + 16u ) )
			: 0u );

	idFile_Memory mem( "bglb_ubc" );
	idBinContainerWriter writer;
	if( !writer.BeginMemory( &mem, UBC_MODEL_ASSET_BGLB, UBC_BGLB_FORMAT_VERSION, totalSections,
							 UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS,
							 reserveBytes ) )
	{
		return false;
	}
	writer.SetMetadata( cmdCRC, 0ULL, ( int64_t )sourceTimeStamp, ( uint64_t )sourceLength, aFlags );

	const uint16_t kMeta = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	bool ok = writer.WriteSection( "META", &meta, sizeof( meta ), 1, kMeta, 0 ) &&
			  writer.WriteSection( "STRS", strs.Data(), strs.Size(), 1, kMeta, 0 ) &&
			  R_WriteModelSurfacesUBC( writer, surfaces, surfDescs, surfPlan );

	if( ok && numJoints > 0 )
	{
		ok = R_WriteRiggedSkeletonUBC( writer,
									   md5joints.Ptr(), numJoints,
									   defaultPose.Ptr(), defaultPose.Num(),
									   invertedDefaultPose.Ptr(), invertedDefaultPose.Num(),
									   ( surfaceSkinBounds.Num() == surfaces.Num() ) ? surfaceSkinBounds.Ptr() : NULL,
									   surfaces.Num(),
									   jointDescs );
	}

	ok = ok && writer.Commit();
	if( !ok )
	{
		common->Warning( "idRenderModelGLTF::WriteBinaryModelWithLength(%s): %s", name.c_str(), writer.GetLastError() );
		return false;
	}

	common->UpdateLevelLoadPacifier();
	return R_WriteUbcMemoryToFile( mem, file );
}

void idRenderModelGLTF::WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp ) const
{
	const ID_TIME_T ts = ( _timeStamp != NULL ) ? *_timeStamp : timeStamp;
	WriteBinaryModelWithLength( file, ts, 0ULL );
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
	total += ( int )( sizeof( idRenderModelGLTF ) - sizeof( idRenderModelStatic ) );
	total += rootName.DynamicMemoryUsed();
	total += gltfFileName.DynamicMemoryUsed();
	total += resolvedGltfSource.DynamicMemoryUsed();
	total += commandLine.DynamicMemoryUsed();

	if( binarySlab.Data() != NULL )
	{
		// binarySlab.Size() and binaryTriPoolBytes (including aligned joints/skinBounds tail) are already counted in idRenderModelStatic::Memory().
		if( !md5joints.IsExternal() )
		{
			total += ( int )md5joints.MemoryUsed();
		}
		if( !defaultPose.IsExternal() )
		{
			total += ( int )defaultPose.MemoryUsed();
		}
		if( !invertedDefaultPose.IsExternal() )
		{
			total += ( int )invertedDefaultPose.MemoryUsed();
		}
		if( !surfaceSkinBounds.IsExternal() )
		{
			total += ( int )surfaceSkinBounds.MemoryUsed();
		}
		for( int i = 0; i < surfaceSkinBounds.Num(); i++ )
		{
			if( surfaceSkinBounds[i].slabJoints == NULL )
			{
				total += ( int )surfaceSkinBounds[i].joints.MemoryUsed();
			}
		}
		for( int i = 0; i < md5joints.Num(); i++ )
		{
			total += ( int )md5joints[i].name.DynamicMemoryUsed();
		}
		return total;
	}

	total += ( int )( md5joints.MemoryUsed() + defaultPose.MemoryUsed() + invertedDefaultPose.MemoryUsed() + surfaceSkinBounds.MemoryUsed() );
	for( int i = 0; i < surfaceSkinBounds.Num(); i++ )
	{
		total += ( int )surfaceSkinBounds[i].JointsMemoryUsed();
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
	out.ambientCache = s.geometry->ambientCache;
	return true;
}

bool idRenderModelGLTF::TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
{
	if( purged )
	{
		outLocalBounds.Clear();
		return false;
	}
	if( model_state == DM_STATIC )
	{
		return idRenderModelStatic::TraceSurfaceBounds( surfaceNum, ent, outLocalBounds );
	}
	if( ent == NULL )
	{
		outLocalBounds.Clear();
		return false;
	}
	return R_ComputePosedSurfaceSkinBounds( GetSurfaceSkinBounds( surfaceNum ), ent->joints, md5joints.Num(), ent->numJoints, outLocalBounds );
}

int idRenderModelGLTF::NumTraceSurfaces() const
{
	if( purged )
	{
		return 0;
	}
	if( model_state != DM_STATIC && md5joints.Num() > 0 )
	{
		return surfaces.Num();
	}
	return NumBaseSurfaces();
}

bool idRenderModelGLTF::GetTraceSurface( int surfaceNum, traceSurface_t& out ) const
{
	if( purged )
	{
		return false;
	}
	const bool isSkeletal = ( model_state != DM_STATIC && md5joints.Num() > 0 );
	const int numSurfs = isSkeletal ? surfaces.Num() : NumBaseSurfaces();
	if( surfaceNum < 0 || surfaceNum >= numSurfs || surfaceNum >= surfaces.Num() )
	{
		return false;
	}
	const modelSurface_t& s = surfaces[surfaceNum];
	if( s.geometry == NULL || s.geometry->verts == NULL || s.geometry->indexes == NULL ||
		s.geometry->numVerts <= 0 || s.geometry->numIndexes < 3 )
	{
		return false;
	}
	out.shader = s.shader;
	out.verts = s.geometry->verts;
	out.indexes = s.geometry->indexes;
	out.numVerts = s.geometry->numVerts;
	out.numIndexes = s.geometry->numIndexes;
	out.surfaceId = isSkeletal ? surfaceNum : s.id;
	out.geometry = s.geometry;
	return true;
}

idBounds idRenderModelGLTF::Bounds( const struct renderEntity_s* ent ) const
{
	if( ent == NULL || model_state == DM_STATIC )
	{
		return bounds;
	}
	if( ent->callback == NULL && ent->joints == NULL && ent->bounds == bounds_zero )
	{
		return bounds;
	}
	return ent->bounds;
}
