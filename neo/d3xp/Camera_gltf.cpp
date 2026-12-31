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

#include "precompiled.h"
#pragma hdrstop

#include "Game_local.h"
#include "Camera_local.h"
#include "../framework/PositionedIO.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

namespace
{

struct CgltfDataGuard
{
	cgltf_data* data;

	CgltfDataGuard() : data( NULL ) {}
	~CgltfDataGuard()
	{
		if( data != NULL )
		{
			cgltf_free( data );
			data = NULL;
		}
	}

	CgltfDataGuard( const CgltfDataGuard& ) = delete;
	CgltfDataGuard& operator=( const CgltfDataGuard& ) = delete;
};

static cgltf_result CameraVfsCgltfRead( const cgltf_memory_options* memOpts, const cgltf_file_options* /*fileOpts*/,
										const char* path, cgltf_size* size, void** data )
{
	if( fileSystem == NULL || path == NULL || path[ 0 ] == '\0' || data == NULL )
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

	if( size != NULL && *size != 0 && ( cgltf_size )fileLen < *size )
	{
		return cgltf_result_data_too_short;
	}

	const cgltf_size readLen = ( size != NULL && *size != 0 ) ? *size : ( cgltf_size )fileLen;
	void* ( *allocFn )( void*, cgltf_size ) = ( memOpts != NULL && memOpts->alloc != NULL ) ? memOpts->alloc : NULL;
	void ( *freeFn )( void*, void* ) = ( memOpts != NULL && memOpts->free != NULL ) ? memOpts->free : NULL;
	void* buf = ( allocFn != NULL ) ? allocFn( memOpts->user_data, readLen ) : malloc( ( size_t )readLen );
	if( buf == NULL )
	{
		return cgltf_result_out_of_memory;
	}

	if( file->Read( buf, ( int )readLen ) != ( int )readLen )
	{
		if( freeFn != NULL )
		{
			freeFn( memOpts->user_data, buf );
		}
		else
		{
			free( buf );
		}
		return cgltf_result_io_error;
	}

	if( size != NULL )
	{
		*size = readLen;
	}
	*data = buf;
	return cgltf_result_success;
}

static void CameraVfsCgltfRelease( const cgltf_memory_options* memOpts, const cgltf_file_options* /*fileOpts*/, void* data )
{
	if( data == NULL )
	{
		return;
	}
	if( memOpts != NULL && memOpts->free != NULL )
	{
		memOpts->free( memOpts->user_data, data );
	}
	else
	{
		free( data );
	}
}

static bool TryParseNonNegInt( const char* str, int& outVal )
{
	outVal = -1;
	if( str == NULL || str[ 0 ] == '\0' )
	{
		return false;
	}
	int64 accum = 0;
	for( const unsigned char* p = ( const unsigned char* )str; *p != '\0'; ++p )
	{
		if( *p < '0' || *p > '9' )
		{
			return false;
		}
		accum = accum * 10 + ( *p - '0' );
		if( accum > 0x7FFFFFFFLL )
		{
			return false;
		}
	}
	outVal = ( int )accum;
	return true;
}

static uint32 HashCameraTag32( const char* s )
{
	uint32 h = 2166136261u;
	for( const unsigned char* p = ( const unsigned char* )s; *p != '\0'; ++p )
	{
		h ^= ( uint32 )( *p );
		h *= 16777619u;
	}
	return h;
}

static void AppendSanitizedCacheComponent( const char* prefix, const char* raw, idStr& ioPath )
{
	idStr safe( raw );
	bool modified = false;
	for( int c = 0; c < safe.Length(); c++ )
	{
		const unsigned char ch = ( unsigned char )safe[ c ];
		const bool ok = ( ch >= 'A' && ch <= 'Z' ) ||
						( ch >= 'a' && ch <= 'z' ) ||
						( ch >= '0' && ch <= '9' ) ||
						ch == '_' || ch == '-';
		if( !ok )
		{
			safe[ c ] = '_';
			modified = true;
		}
	}
	ioPath += prefix;
	ioPath += safe;
	if( modified )
	{
		ioPath += va( "_%08x", ( unsigned int )HashCameraTag32( raw ) );
	}
}

static const cgltf_node* FindCameraInSubtree( const cgltf_node* node, const char* nameFilter, int depth );

// ============================================================================
// Exact Doom <-> glTF 2.0 Camera Basis & Matrix Math
// ============================================================================

static void NormalizeQuat4( float q[ 4 ] )
{
	if( !std::isfinite( q[ 0 ] ) || !std::isfinite( q[ 1 ] ) || !std::isfinite( q[ 2 ] ) || !std::isfinite( q[ 3 ] ) )
	{
		q[ 0 ] = 0.0f; q[ 1 ] = 0.0f; q[ 2 ] = 0.0f; q[ 3 ] = 1.0f;
		return;
	}
	const float lenSq = q[ 0 ] * q[ 0 ] + q[ 1 ] * q[ 1 ] + q[ 2 ] * q[ 2 ] + q[ 3 ] * q[ 3 ];
	if( lenSq > 1e-16f )
	{
		const float invLen = 1.0f / sqrtf( lenSq );
		q[ 0 ] *= invLen;
		q[ 1 ] *= invLen;
		q[ 2 ] *= invLen;
		q[ 3 ] *= invLen;
	}
	else
	{
		q[ 0 ] = 0.0f; q[ 1 ] = 0.0f; q[ 2 ] = 0.0f; q[ 3 ] = 1.0f;
	}
}

static void MulMat4ColMajor( const float a[ 16 ], const float b[ 16 ], float out[ 16 ] )
{
	float res[ 16 ];
	for( int col = 0; col < 4; col++ )
	{
		for( int row = 0; row < 4; row++ )
		{
			res[ col * 4 + row ] =
				a[ 0 * 4 + row ] * b[ col * 4 + 0 ] +
				a[ 1 * 4 + row ] * b[ col * 4 + 1 ] +
				a[ 2 * 4 + row ] * b[ col * 4 + 2 ] +
				a[ 3 * 4 + row ] * b[ col * 4 + 3 ];
		}
	}
	memcpy( out, res, sizeof( res ) );
}

} // anonymous namespace

void Camera_CanonicalizeVfsRelPath( idStr& path )
{
	int start = 0;
	int end = path.Length();
	while( start < end && ( path[ start ] == ' ' || path[ start ] == '\t' || path[ start ] == '\r' || path[ start ] == '\n' ) )
	{
		start++;
	}
	while( end > start && ( path[ end - 1 ] == ' ' || path[ end - 1 ] == '\t' || path[ end - 1 ] == '\r' || path[ end - 1 ] == '\n' ) )
	{
		end--;
	}
	if( start > 0 || end < path.Length() )
	{
		path = path.Mid( start, end - start );
	}
	path.BackSlashesToSlashes();
	while( path.Length() >= 2 && path[ 0 ] == '.' && path[ 1 ] == '/' )
	{
		path = path.Right( path.Length() - 2 );
	}
	while( path.Length() > 0 && path[ 0 ] == '/' )
	{
		path = path.Right( path.Length() - 1 );
	}
}

bool Camera_SplitGltfCameraSpec( const char* spec, idStr& outPath, idStr& outClip, idStr& outNode )
{
	outPath.Clear();
	outClip.Clear();
	outNode.Clear();
	if( spec == NULL || spec[ 0 ] == '\0' )
	{
		return false;
	}

	idStr clean( spec );
	Camera_CanonicalizeVfsRelPath( clean );
	if( clean.IsEmpty() )
	{
		return false;
	}

	const int hashPos = clean.Find( '#' );
	if( hashPos >= 0 )
	{
		outPath = clean.Left( hashPos );
		const int lastAt = clean.Last( '@' );
		if( lastAt > hashPos )
		{
			outClip = clean.Mid( hashPos + 1, lastAt - hashPos - 1 );
			outNode = clean.Right( clean.Length() - lastAt - 1 );
		}
		else
		{
			outClip = clean.Right( clean.Length() - hashPos - 1 );
		}
		Camera_CanonicalizeVfsRelPath( outPath );
		outClip.StripLeading( ' ' );
		outClip.StripTrailing( ' ' );
		outNode.StripLeading( ' ' );
		outNode.StripTrailing( ' ' );
	}
	else
	{
		outPath = clean;
		const int lastSlash = clean.Last( '/' );
		const int lastAt = clean.Last( '@' );
		if( lastAt > lastSlash && lastAt > 0 )
		{
			idStr candidatePath = clean.Left( lastAt );
			Camera_CanonicalizeVfsRelPath( candidatePath );
			idStr candExt;
			candidatePath.ExtractFileExtension( candExt );
			if( candExt.Icmp( "glb" ) == 0 || candExt.Icmp( "gltf" ) == 0 )
			{
				outPath = candidatePath;
				outNode = clean.Right( clean.Length() - lastAt - 1 );
				outNode.StripLeading( ' ' );
				outNode.StripTrailing( ' ' );
			}
		}

		idStr ext;
		outPath.ExtractFileExtension( ext );
		if( ( ext.Icmp( "glb" ) == 0 || ext.Icmp( "gltf" ) == 0 ) &&
			fileSystem != NULL && fileSystem->ReadFile( outPath.c_str(), NULL ) < 0 )
		{
			idStr legacyPath = outPath;
			int legacyId = -1;
			idStr legacyName;
			if( gltfManager::ExtractIdentifier( legacyPath, legacyId, legacyName ) )
			{
				Camera_CanonicalizeVfsRelPath( legacyPath );
				outPath = legacyPath;
				if( !legacyName.IsEmpty() )
				{
					outClip = legacyName;
				}
				else if( legacyId >= 0 )
				{
					outClip.Format( "%d", legacyId );
				}
			}
		}
	}

	idStr ext;
	outPath.ExtractFileExtension( ext );
	if( ext.Icmp( "glb" ) != 0 && ext.Icmp( "gltf" ) != 0 )
	{
		outPath.Clear();
		outClip.Clear();
		outNode.Clear();
		return false;
	}

	return true;
}

void Camera_BuildGltfCameraCachePath( const char* gltfPath, const char* clipName, const char* nodeName, idStr& outGeneratedPath )
{
	idStr stem( gltfPath != NULL ? gltfPath : "" );
	Camera_CanonicalizeVfsRelPath( stem );
	stem.StripFileExtension();

	outGeneratedPath = "generated/cameraanim/";
	outGeneratedPath.AppendPath( stem.c_str() );

	if( clipName != NULL && clipName[ 0 ] != '\0' )
	{
		int clipIdx = -1;
		if( TryParseNonNegInt( clipName, clipIdx ) )
		{
			outGeneratedPath += va( ".id_%d", clipIdx );
		}
		else
		{
			AppendSanitizedCacheComponent( ".nm_", clipName, outGeneratedPath );
		}
	}

	if( nodeName != NULL && nodeName[ 0 ] != '\0' )
	{
		AppendSanitizedCacheComponent( ".cn_", nodeName, outGeneratedPath );
	}

	outGeneratedPath += ".";
	outGeneratedPath += CAMERA_ANIM_BINARYFILE_EXT;
}

ID_TIME_T Camera_ComputeGltfExternalBinMaxTimestamp( const char* gltfPath )
{
	if( fileSystem == NULL || gltfPath == NULL || gltfPath[ 0 ] == '\0' )
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}

	ID_TIME_T maxTs = fileSystem->GetTimestamp( gltfPath );
	if( maxTs == FILE_NOT_FOUND_TIMESTAMP )
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}

	idStr ext;
	idStr( gltfPath ).ExtractFileExtension( ext );
	if( ext.Icmp( "gltf" ) != 0 )
	{
		return maxTs;
	}

	idFileLocal file( fileSystem->OpenFileRead( gltfPath ) );
	if( file == NULL )
	{
		return maxTs;
	}
	const int fileLen = file->Length();
	if( fileLen < 12 || fileLen > 64 * 1024 * 1024 )
	{
		return maxTs;
	}

	idTempArray<byte> jsonBuf( ( unsigned int )fileLen );
	if( file->Read( jsonBuf.Ptr(), fileLen ) != fileLen )
	{
		return maxTs;
	}

	cgltf_options opts;
	memset( &opts, 0, sizeof( opts ) );
	opts.type = cgltf_file_type_gltf;

	CgltfDataGuard guard;
	if( cgltf_parse( &opts, jsonBuf.Ptr(), ( cgltf_size )fileLen, &guard.data ) != cgltf_result_success || guard.data == NULL )
	{
		return maxTs;
	}

	idStr baseDir( gltfPath );
	Camera_CanonicalizeVfsRelPath( baseDir );
	baseDir.StripFilename();

	for( cgltf_size b = 0; b < guard.data->buffers_count; b++ )
	{
		const char* uri = guard.data->buffers[ b ].uri;
		if( uri != NULL && uri[ 0 ] != '\0' && idStr::Icmpn( uri, "data:", 5 ) != 0 && strstr( uri, "://" ) == NULL )
		{
			const size_t uriLen = strlen( uri );
			idTempArray<char> decodedUri( ( unsigned int )uriLen + 1 );
			memcpy( decodedUri.Ptr(), uri, uriLen + 1 );
			cgltf_decode_uri( decodedUri.Ptr() );
			idStr bufPath = baseDir;
			bufPath.AppendPath( decodedUri.Ptr() );
			Camera_CanonicalizeVfsRelPath( bufPath );
			const ID_TIME_T bTs = fileSystem->GetTimestamp( bufPath.c_str() );
			if( bTs != FILE_NOT_FOUND_TIMESTAMP && bTs > maxTs )
			{
				maxTs = bTs;
			}
		}
	}

	return maxTs;
}

bool Camera_QuickInspectGltfHeader( const char* vfsPath, cgltf_size& outMeshes, cgltf_size& outCameras,
									idStrList* outCameraClips, idStrList* outCameraNodes )
{
	outMeshes = 0;
	outCameras = 0;
	if( outCameraClips != NULL )
	{
		outCameraClips->Clear();
	}
	if( outCameraNodes != NULL )
	{
		outCameraNodes->Clear();
	}
	if( fileSystem == NULL || vfsPath == NULL || vfsPath[ 0 ] == '\0' )
	{
		return false;
	}

	auto extractMeta = [&]( const cgltf_data* data )
	{
		outMeshes = data->meshes_count;
		outCameras = data->cameras_count;
		if( outCameraNodes != NULL && data->cameras_count > 0 )
		{
			for( cgltf_size n = 0; n < data->nodes_count; n++ )
			{
				if( data->nodes[ n ].camera != NULL &&
					data->nodes[ n ].name != NULL &&
					data->nodes[ n ].name[ 0 ] != '\0' )
				{
					idStr nodeName( data->nodes[ n ].name );
					nodeName.StripLeading( ' ' );
					nodeName.StripTrailing( ' ' );
					if( !nodeName.IsEmpty() )
					{
						bool dup = false;
						for( int k = 0; k < outCameraNodes->Num(); k++ )
						{
							if( ( *outCameraNodes )[ k ].Icmp( nodeName ) == 0 )
							{
								dup = true;
								break;
							}
						}
						if( !dup )
						{
							outCameraNodes->Append( nodeName );
						}
					}
				}
			}
		}
		if( outCameraClips != NULL && data->cameras_count > 0 )
		{
			for( cgltf_size a = 0; a < data->animations_count; a++ )
			{
				const cgltf_animation* anim = &data->animations[ a ];
				if( anim->name == NULL || anim->name[ 0 ] == '\0' )
				{
					continue;
				}
				bool targetsCamera = false;
				for( cgltf_size c = 0; c < anim->channels_count; c++ )
				{
					const cgltf_node* target = anim->channels[ c ].target_node;
					if( target != NULL && FindCameraInSubtree( target, NULL, 0 ) != NULL )
					{
						targetsCamera = true;
						break;
					}
				}
				if( !targetsCamera )
				{
					continue;
				}
				idStr clipName( anim->name );
				clipName.StripLeading( ' ' );
				clipName.StripTrailing( ' ' );
				if( !clipName.IsEmpty() )
				{
					bool dup = false;
					for( int k = 0; k < outCameraClips->Num(); k++ )
					{
						if( ( *outCameraClips )[ k ].Icmp( clipName ) == 0 )
						{
							dup = true;
							break;
						}
					}
					if( !dup )
					{
						outCameraClips->Append( clipName );
					}
				}
			}
		}
	};

	idFileLocal file( fileSystem->OpenFileRead( vfsPath ) );
	if( file == NULL )
	{
		return false;
	}

	const int fileLen = file->Length();
	if( fileLen < 12 || fileLen > 256 * 1024 * 1024 )
	{
		return false;
	}

	byte hdr[ 20 ];
	memset( hdr, 0, sizeof( hdr ) );
	const int hdrRead = ( fileLen >= 20 ) ? 20 : 12;
	if( file->Read( hdr, hdrRead ) != hdrRead )
	{
		return false;
	}

	const bool isGlbMagic = ( hdr[ 0 ] == 'g' && hdr[ 1 ] == 'l' && hdr[ 2 ] == 'T' && hdr[ 3 ] == 'F' );
	if( isGlbMagic && hdrRead == 20 )
	{
		uint32 version = 0;
		uint32 chunkLen = 0;
		uint32 chunkType = 0;
		memcpy( &version, hdr + 4, 4 );
		memcpy( &chunkLen, hdr + 12, 4 );
		memcpy( &chunkType, hdr + 16, 4 );
		// GLB is little-endian (version == 2, chunk 0 type == 0x4E4F534A "JSON")
		if( version != 2u || chunkType != 0x4E4F534Au || chunkLen < 12u ||
			( int64 )20 + ( int64 )chunkLen > ( int64 )fileLen || chunkLen > 64u * 1024u * 1024u )
		{
			return false;
		}

		idTempArray<byte> jsonChunk( ( unsigned int )chunkLen );
		if( file->Read( jsonChunk.Ptr(), ( int )chunkLen ) != ( int )chunkLen )
		{
			return false;
		}

		cgltf_options opts;
		memset( &opts, 0, sizeof( opts ) );
		opts.type = cgltf_file_type_gltf;

		CgltfDataGuard guard;
		if( cgltf_parse( &opts, jsonChunk.Ptr(), ( cgltf_size )chunkLen, &guard.data ) != cgltf_result_success || guard.data == NULL )
		{
			return false;
		}

		extractMeta( guard.data );
		return true;
	}

	if( fileLen > 64 * 1024 * 1024 )
	{
		return false;
	}

	idTempArray<byte> buf( ( unsigned int )fileLen );
	memcpy( buf.Ptr(), hdr, ( size_t )hdrRead );
	const int remaining = fileLen - hdrRead;
	if( remaining > 0 && file->Read( buf.Ptr() + hdrRead, remaining ) != remaining )
	{
		return false;
	}

	cgltf_options opts;
	memset( &opts, 0, sizeof( opts ) );
	opts.type = cgltf_file_type_gltf;

	CgltfDataGuard guard;
	if( cgltf_parse( &opts, buf.Ptr(), ( cgltf_size )fileLen, &guard.data ) != cgltf_result_success || guard.data == NULL )
	{
		return false;
	}

	extractMeta( guard.data );
	return true;
}

void Camera_ComposeColumnMajorTRS( const float t[ 3 ], const float rIn[ 4 ], const float s[ 3 ], float out[ 16 ] )
{
	float r[ 4 ] = { rIn[ 0 ], rIn[ 1 ], rIn[ 2 ], rIn[ 3 ] };
	NormalizeQuat4( r );

	const float qx = r[ 0 ];
	const float qy = r[ 1 ];
	const float qz = r[ 2 ];
	const float qw = r[ 3 ];

	const float sx = std::isfinite( s[ 0 ] ) ? s[ 0 ] : 1.0f;
	const float sy = std::isfinite( s[ 1 ] ) ? s[ 1 ] : 1.0f;
	const float sz = std::isfinite( s[ 2 ] ) ? s[ 2 ] : 1.0f;

	const float tx = std::isfinite( t[ 0 ] ) ? t[ 0 ] : 0.0f;
	const float ty = std::isfinite( t[ 1 ] ) ? t[ 1 ] : 0.0f;
	const float tz = std::isfinite( t[ 2 ] ) ? t[ 2 ] : 0.0f;

	out[ 0 ]  = ( 1.0f - 2.0f * qy * qy - 2.0f * qz * qz ) * sx;
	out[ 1 ]  = ( 2.0f * qx * qy + 2.0f * qz * qw ) * sx;
	out[ 2 ]  = ( 2.0f * qx * qz - 2.0f * qy * qw ) * sx;
	out[ 3 ]  = 0.0f;

	out[ 4 ]  = ( 2.0f * qx * qy - 2.0f * qz * qw ) * sy;
	out[ 5 ]  = ( 1.0f - 2.0f * qx * qx - 2.0f * qz * qz ) * sy;
	out[ 6 ]  = ( 2.0f * qy * qz + 2.0f * qx * qw ) * sy;
	out[ 7 ]  = 0.0f;

	out[ 8 ]  = ( 2.0f * qx * qz + 2.0f * qy * qw ) * sz;
	out[ 9 ]  = ( 2.0f * qy * qz - 2.0f * qx * qw ) * sz;
	out[ 10 ] = ( 1.0f - 2.0f * qx * qx - 2.0f * qy * qy ) * sz;
	out[ 11 ] = 0.0f;

	out[ 12 ] = tx;
	out[ 13 ] = ty;
	out[ 14 ] = tz;
	out[ 15 ] = 1.0f;
}

void Camera_DecomposeColumnMajorTRS( const float m[ 16 ], float outT[ 3 ], float outR[ 4 ], float outS[ 3 ] )
{
	outT[ 0 ] = std::isfinite( m[ 12 ] ) ? m[ 12 ] : 0.0f;
	outT[ 1 ] = std::isfinite( m[ 13 ] ) ? m[ 13 ] : 0.0f;
	outT[ 2 ] = std::isfinite( m[ 14 ] ) ? m[ 14 ] : 0.0f;

	idVec3 c0( m[ 0 ], m[ 1 ], m[ 2 ] );
	idVec3 c1( m[ 4 ], m[ 5 ], m[ 6 ] );
	idVec3 c2( m[ 8 ], m[ 9 ], m[ 10 ] );
	if( !Camera_IsFiniteVec3( c0 ) ) c0.Set( 1.0f, 0.0f, 0.0f );
	if( !Camera_IsFiniteVec3( c1 ) ) c1.Set( 0.0f, 1.0f, 0.0f );
	if( !Camera_IsFiniteVec3( c2 ) ) c2.Set( 0.0f, 0.0f, 1.0f );

	float sx = c0.Length();
	float sy = c1.Length();
	float sz = c2.Length();

	const float det = c0 * ( c1.Cross( c2 ) );
	if( det < 0.0f )
	{
		sx = -sx;
	}

	outS[ 0 ] = ( idMath::Fabs( sx ) > 1e-8f ) ? sx : 1.0f;
	outS[ 1 ] = ( sy > 1e-8f ) ? sy : 1.0f;
	outS[ 2 ] = ( sz > 1e-8f ) ? sz : 1.0f;

	idVec3 e0 = ( idMath::Fabs( sx ) > 1e-8f ) ? ( c0 / sx ) : idVec3( 1.0f, 0.0f, 0.0f );
	idVec3 e1 = ( sy > 1e-8f ) ? ( c1 / sy ) : idVec3( 0.0f, 1.0f, 0.0f );
	e1 = e1 - e0 * ( e0 * e1 );
	if( e1.LengthSqr() > 1e-12f )
	{
		e1.Normalize();
	}
	else
	{
		const idVec3 ref = ( idMath::Fabs( e0.z ) < 0.9f ) ? idVec3( 0.0f, 0.0f, 1.0f ) : idVec3( 1.0f, 0.0f, 0.0f );
		e1 = ref - e0 * ( e0 * ref );
		e1.Normalize();
	}
	idVec3 e2 = e0.Cross( e1 );
	e2.Normalize();

	// Column-vector rotation matrix R = [ e0 | e1 | e2 ] -> Hamilton quaternion (x, y, z, w)
	const float r00 = e0.x, r01 = e1.x, r02 = e2.x;
	const float r10 = e0.y, r11 = e1.y, r12 = e2.y;
	const float r20 = e0.z, r21 = e1.z, r22 = e2.z;

	const float trace = r00 + r11 + r22;
	if( trace > 0.0f )
	{
		const float s = sqrtf( trace + 1.0f ) * 2.0f;
		outR[ 3 ] = 0.25f * s;
		outR[ 0 ] = ( r21 - r12 ) / s;
		outR[ 1 ] = ( r02 - r20 ) / s;
		outR[ 2 ] = ( r10 - r01 ) / s;
	}
	else if( r00 > r11 && r00 > r22 )
	{
		const float s = sqrtf( Max( 1e-12f, 1.0f + r00 - r11 - r22 ) ) * 2.0f;
		outR[ 3 ] = ( r21 - r12 ) / s;
		outR[ 0 ] = 0.25f * s;
		outR[ 1 ] = ( r01 + r10 ) / s;
		outR[ 2 ] = ( r02 + r20 ) / s;
	}
	else if( r11 > r22 )
	{
		const float s = sqrtf( Max( 1e-12f, 1.0f + r11 - r00 - r22 ) ) * 2.0f;
		outR[ 3 ] = ( r02 - r20 ) / s;
		outR[ 0 ] = ( r01 + r10 ) / s;
		outR[ 1 ] = 0.25f * s;
		outR[ 2 ] = ( r12 + r21 ) / s;
	}
	else
	{
		const float s = sqrtf( Max( 1e-12f, 1.0f + r22 - r00 - r11 ) ) * 2.0f;
		outR[ 3 ] = ( r10 - r01 ) / s;
		outR[ 0 ] = ( r02 + r20 ) / s;
		outR[ 1 ] = ( r12 + r21 ) / s;
		outR[ 2 ] = 0.25f * s;
	}

	NormalizeQuat4( outR );
}

// Convert glTF 2.0 column-major 4x4 camera world matrix M to Doom cameraFrame_t (q, t).
// World transform G: v_doom = (x_g, -z_g, y_g), det(G) = +1.
// glTF camera looks down -Z_local (col2 = back), +Y_local (col1 = up), +X_local (col0 = right).
// Doom viewaxis rows: row 0 = forward (+X), row 1 = left (+Y), row 2 = up (+Z).
void Camera_GltfMatrixToDoomCameraFrame( const float m[ 16 ], idCQuat& outQ, idVec3& outT )
{
	idVec3 col0( m[ 0 ], m[ 1 ], m[ 2 ] );
	idVec3 col1( m[ 4 ], m[ 5 ], m[ 6 ] );
	idVec3 col2( m[ 8 ], m[ 9 ], m[ 10 ] );
	idVec3 t_g( m[ 12 ], m[ 13 ], m[ 14 ] );

	if( !Camera_IsFiniteVec3( col0 ) ) col0.Set( 1.0f, 0.0f, 0.0f );
	if( !Camera_IsFiniteVec3( col1 ) ) col1.Set( 0.0f, 1.0f, 0.0f );
	if( !Camera_IsFiniteVec3( col2 ) ) col2.Set( 0.0f, 0.0f, 1.0f );
	if( !Camera_IsFiniteVec3( t_g ) )  t_g.Zero();

	// f_d = G * (-col2), l_d = G * (-col0), u_d = G * (+col1)
	idVec3 f_d( -col2.x,  col2.z, -col2.y );
	idVec3 l_d( -col0.x,  col0.z, -col0.y );
	idVec3 u_d(  col1.x, -col1.z,  col1.y );

	if( f_d.LengthSqr() > 1e-12f )
	{
		f_d.Normalize();
	}
	else
	{
		f_d.Set( 1.0f, 0.0f, 0.0f );
	}

	u_d = u_d - f_d * ( u_d * f_d );
	if( u_d.LengthSqr() > 1e-12f )
	{
		u_d.Normalize();
	}
	else
	{
		l_d = l_d - f_d * ( l_d * f_d );
		if( l_d.LengthSqr() > 1e-12f )
		{
			l_d.Normalize();
			u_d = f_d.Cross( l_d );
			u_d.Normalize();
		}
		else
		{
			const idVec3 ref = ( idMath::Fabs( f_d.z ) < 0.9f ) ? idVec3( 0.0f, 0.0f, 1.0f ) : idVec3( 1.0f, 0.0f, 0.0f );
			u_d = ref - f_d * ( ref * f_d );
			u_d.Normalize();
		}
	}

	// Right-handed Doom basis: u_d x f_d = +Y = l_d; re-orthogonalize u_d = f_d x l_d.
	l_d = u_d.Cross( f_d );
	if( l_d.LengthSqr() > 1e-12f )
	{
		l_d.Normalize();
	}
	else
	{
		l_d.Set( 0.0f, 1.0f, 0.0f );
	}
	u_d = f_d.Cross( l_d );
	u_d.Normalize();

	const idMat3 viewAxis( f_d, l_d, u_d );
	idQuat q = viewAxis.ToQuat();
	q.Normalize();
	outQ = q.ToCQuat();
	if( !std::isfinite( outQ.x ) || !std::isfinite( outQ.y ) || !std::isfinite( outQ.z ) )
	{
		outQ.Set( 0.0f, 0.0f, 0.0f );
	}

	outT.Set( t_g.x, -t_g.z, t_g.y );
	if( !Camera_IsFiniteVec3( outT ) )
	{
		outT.Zero();
	}
}

namespace
{

// ============================================================================
// glTF Camera Extras JSON Parsing (rbdoom_camera + legacy CameraLensFrames)
// ============================================================================

struct GltfCameraExtras_t
{
	int				fps = 0;
	int				frames = 0;
	int				topLevelFps = 0;
	int				topLevelFrames = 0;
	idList<int>		cuts;
	idList<float>	fov;
};

static void ParseGltfCameraExtrasJson( const cgltf_data* data, const cgltf_extras* extras,
									   bool allowTopLevelFallback, GltfCameraExtras_t& ioExtras )
{
	if( data == NULL || extras == NULL || data->json == NULL ||
		extras->end_offset <= extras->start_offset || extras->end_offset > data->json_size )
	{
		return;
	}

	cgltf_size jsonSize = 0;
	if( cgltf_copy_extras_json( data, extras, NULL, &jsonSize ) != cgltf_result_success || jsonSize <= 1 )
	{
		return;
	}

	idTempArray<char> jsonBuf( ( unsigned int )jsonSize + 1 );
	if( cgltf_copy_extras_json( data, extras, jsonBuf.Ptr(), &jsonSize ) != cgltf_result_success )
	{
		return;
	}
	jsonBuf[ ( unsigned int )jsonSize ] = '\0';

	const char* p = jsonBuf.Ptr();

	auto skipWs = []( const char*& c )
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
			if( *c == '\\' && c[ 1 ] != '\0' )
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
				if( *c == '\\' && inStr && c[ 1 ] != '\0' )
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
					if( *c == '{' || *c == '[' )
					{
						depth++;
					}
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

	auto parseNumber = [&]( const char*& c, double& outNum ) -> bool
	{
		skipWs( c );
		char* endp = NULL;
		const double v = strtod( c, &endp );
		if( endp != c )
		{
			c = endp;
			outNum = v;
			return std::isfinite( v );
		}
		const char* before = c;
		skipJsonVal( c );
		if( c == before && *c != '\0' )
		{
			c++;
		}
		return false;
	};

	auto parseIntArray = [&]( const char*& c, idList<int>& outArr )
	{
		skipWs( c );
		if( *c != '[' )
		{
			skipJsonVal( c );
			return;
		}
		c++;
		outArr.Clear();
		outArr.SetGranularity( 64 );
		while( *c != '\0' )
		{
			skipWs( c );
			if( *c == ']' )
			{
				c++;
				break;
			}
			const char* before = c;
			double v = 0.0;
			if( parseNumber( c, v ) && v >= ( double )INT_MIN && v <= ( double )INT_MAX )
			{
				if( outArr.Num() < BCANIM_MAX_FRAMES )
				{
					outArr.Append( ( int )std::llround( v ) );
				}
			}
			skipWs( c );
			if( *c == ',' )
			{
				c++;
			}
			else if( *c == ']' )
			{
				c++;
				break;
			}
			else if( c == before )
			{
				break;
			}
		}
	};

	auto parseFloatArray = [&]( const char*& c, idList<float>& outArr )
	{
		skipWs( c );
		if( *c != '[' )
		{
			skipJsonVal( c );
			return;
		}
		c++;
		outArr.Clear();
		outArr.SetGranularity( 256 );
		if( ioExtras.frames > 0 && ioExtras.frames <= BCANIM_MAX_FRAMES )
		{
			outArr.Resize( ioExtras.frames );
		}
		while( *c != '\0' )
		{
			skipWs( c );
			if( *c == ']' )
			{
				c++;
				break;
			}
			const char* before = c;
			double v = 0.0;
			const float elem = parseNumber( c, v ) ? ( float )v : 0.0f;
			if( outArr.Num() < BCANIM_MAX_FRAMES )
			{
				outArr.Append( elem );
			}
			skipWs( c );
			if( *c == ',' )
			{
				c++;
			}
			else if( *c == ']' )
			{
				c++;
				break;
			}
			else if( c == before )
			{
				break;
			}
		}
	};

	skipWs( p );
	if( *p != '{' )
	{
		return;
	}
	p++;

	while( *p != '\0' )
	{
		skipWs( p );
		if( *p == '}' )
		{
			break;
		}
		const char* entryStart = p;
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

		if( key == "rbdoom_camera" && *p == '{' )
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
				const char* subStart = p;
				idStr subKey;
				if( !readJsonStr( p, subKey ) )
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

				if( subKey == "fps" )
				{
					double v = 0.0;
					if( parseNumber( p, v ) && v >= 1.0 && v <= ( double )BCANIM_MAX_FRAMERATE )
					{
						ioExtras.fps = ( int )std::llround( v );
					}
				}
				else if( subKey == "frames" )
				{
					double v = 0.0;
					if( parseNumber( p, v ) && v >= 1.0 && v <= ( double )BCANIM_MAX_FRAMES )
					{
						ioExtras.frames = ( int )std::llround( v );
					}
				}
				else if( subKey == "cuts" )
				{
					parseIntArray( p, ioExtras.cuts );
				}
				else if( subKey == "fov" )
				{
					parseFloatArray( p, ioExtras.fov );
				}
				else
				{
					skipJsonVal( p );
				}

				skipWs( p );
				if( *p == ',' )
				{
					p++;
				}
				else if( p == subStart )
				{
					break;
				}
			}
		}
		else if( allowTopLevelFallback && key == "rbdoom_fps" )
		{
			double v = 0.0;
			if( parseNumber( p, v ) && v >= 1.0 && v <= ( double )BCANIM_MAX_FRAMERATE )
			{
				ioExtras.topLevelFps = ( int )std::llround( v );
			}
		}
		else if( allowTopLevelFallback && key == "rbdoom_frames" )
		{
			double v = 0.0;
			if( parseNumber( p, v ) && v >= 1.0 && v <= ( double )BCANIM_MAX_FRAMES )
			{
				ioExtras.topLevelFrames = ( int )std::llround( v );
			}
		}
		else if( key == "CameraLensFrames" && ioExtras.fov.Num() == 0 )
		{
			parseFloatArray( p, ioExtras.fov );
		}
		else
		{
			skipJsonVal( p );
		}

		skipWs( p );
		if( *p == ',' )
		{
			p++;
		}
		else if( p == entryStart )
		{
			break;
		}
	}
}

// ============================================================================
// Pre-decoded O(log K) glTF Animation Channel Sampler
// ============================================================================

struct DecodedCameraChannel_t
{
	cgltf_interpolation_type	interpolation = cgltf_interpolation_type_linear;
	int							numComponents = 0;
	idList<float>				times;
	idList<float>				values;
};

static bool ValidateCgltfAccessorBounds( const cgltf_accessor* acc, cgltf_size maxElementsToUnpack = 0 )
{
	if( acc == NULL || acc->count == 0 )
	{
		return false;
	}

	cgltf_size compBytes = 0;
	switch( acc->component_type )
	{
		case cgltf_component_type_r_8:
		case cgltf_component_type_r_8u:
			compBytes = 1;
			break;
		case cgltf_component_type_r_16:
		case cgltf_component_type_r_16u:
			compBytes = 2;
			break;
		case cgltf_component_type_r_32u:
		case cgltf_component_type_r_32f:
			compBytes = 4;
			break;
		default:
			return false;
	}

	const cgltf_size numComp = cgltf_num_components( acc->type );
	if( numComp == 0 || numComp > 16 )
	{
		return false;
	}
	const cgltf_size elemBytes = compBytes * numComp;
	const cgltf_size elemCount = ( maxElementsToUnpack > 0 && maxElementsToUnpack < acc->count ) ? maxElementsToUnpack : acc->count;
	const cgltf_size stride = ( acc->stride != 0 ) ? acc->stride : elemBytes;
	if( stride < elemBytes || stride > ( cgltf_size )( 1u << 20 ) )
	{
		return false;
	}

	auto validateBufferView = []( const cgltf_buffer_view* bv ) -> bool
	{
		if( bv == NULL )
		{
			return false;
		}
		if( bv->data != NULL )
		{
			return bv->size > 0;
		}
		if( bv->buffer == NULL || bv->buffer->data == NULL )
		{
			return false;
		}
		if( bv->offset > bv->buffer->size )
		{
			return false;
		}
		if( bv->size > bv->buffer->size - bv->offset )
		{
			return false;
		}
		return true;
	};

	if( acc->buffer_view != NULL )
	{
		const cgltf_buffer_view* bv = acc->buffer_view;
		if( !validateBufferView( bv ) )
		{
			return false;
		}
		if( acc->offset > bv->size || elemBytes > bv->size - acc->offset )
		{
			return false;
		}
		if( elemCount > 1 && ( elemCount - 1 ) > ( bv->size - acc->offset - elemBytes ) / stride )
		{
			return false;
		}
	}

	if( acc->is_sparse )
	{
		const cgltf_accessor_sparse& sp = acc->sparse;
		if( sp.count > acc->count )
		{
			return false;
		}
		if( sp.count > 0 )
		{
			cgltf_size idxCompBytes = 0;
			switch( sp.indices_component_type )
			{
				case cgltf_component_type_r_8u:
					idxCompBytes = 1;
					break;
				case cgltf_component_type_r_16u:
					idxCompBytes = 2;
					break;
				case cgltf_component_type_r_32u:
					idxCompBytes = 4;
					break;
				default:
					return false;
			}

			const cgltf_buffer_view* idxBv = sp.indices_buffer_view;
			const cgltf_buffer_view* valBv = sp.values_buffer_view;
			if( !validateBufferView( idxBv ) || !validateBufferView( valBv ) )
			{
				return false;
			}

			if( sp.indices_byte_offset > idxBv->size ||
				sp.count > ( idxBv->size - sp.indices_byte_offset ) / idxCompBytes )
			{
				return false;
			}

			// cgltf_accessor_unpack_floats advances the sparse values reader by acc->stride (dense.stride)
			if( sp.values_byte_offset > valBv->size || elemBytes > valBv->size - sp.values_byte_offset )
			{
				return false;
			}
			if( sp.count > 1 && ( sp.count - 1 ) > ( valBv->size - sp.values_byte_offset - elemBytes ) / stride )
			{
				return false;
			}

			// Verify every sparse index falls within the destination buffer element count
			const uint8_t* idxBase = ( idxBv->data != NULL )
				? ( const uint8_t* )idxBv->data
				: ( ( const uint8_t* )idxBv->buffer->data + idxBv->offset );
			if( idxBase == NULL )
			{
				return false;
			}
			const uint8_t* idxPtr = idxBase + sp.indices_byte_offset;
			for( cgltf_size i = 0; i < sp.count; i++, idxPtr += idxCompBytes )
			{
				cgltf_size wIdx = 0;
				if( idxCompBytes == 1 )
				{
					wIdx = idxPtr[ 0 ];
				}
				else if( idxCompBytes == 2 )
				{
					uint16_t u16 = 0;
					memcpy( &u16, idxPtr, sizeof( u16 ) );
					wIdx = u16;
				}
				else
				{
					uint32_t u32 = 0;
					memcpy( &u32, idxPtr, sizeof( u32 ) );
					wIdx = u32;
				}
				if( wIdx >= elemCount )
				{
					return false;
				}
			}
		}
	}

	return true;
}

static bool UnpackCameraChannel( const cgltf_animation_sampler* sampler, int expectedComponents,
								 int64& ioTotalDecodedFloats,
								 DecodedCameraChannel_t& outChan, idStr* outErr )
{
	if( sampler == NULL || sampler->input == NULL || sampler->output == NULL )
	{
		if( outErr != NULL ) *outErr = "Animation sampler missing input or output accessor";
		return false;
	}

	const cgltf_accessor* inAcc = sampler->input;
	const cgltf_accessor* outAcc = sampler->output;
	const cgltf_size kCount = inAcc->count;

	if( inAcc->type != cgltf_type_scalar || kCount == 0 || kCount > ( cgltf_size )BCANIM_MAX_FRAMES * 10u )
	{
		if( outErr != NULL ) *outErr = "Invalid animation input accessor";
		return false;
	}

	if( cgltf_num_components( outAcc->type ) != ( cgltf_size )expectedComponents )
	{
		if( outErr != NULL ) *outErr = "Animation output accessor component count mismatch";
		return false;
	}

	const bool isCubic = ( sampler->interpolation == cgltf_interpolation_type_cubic_spline );
	const cgltf_size reqOutElements = isCubic ? ( kCount * 3u ) : kCount;
	if( outAcc->count < reqOutElements )
	{
		if( outErr != NULL ) *outErr = "Animation output accessor shorter than input keyframes";
		return false;
	}

	const cgltf_size reqOutFloats = reqOutElements * ( cgltf_size )expectedComponents;
	const int64 chanFloats = ( int64 )kCount + ( int64 )reqOutFloats;
	if( chanFloats <= 0 || chanFloats > GLTF_CAMERA_MAX_DECODED_FLOATS - ioTotalDecodedFloats )
	{
		if( outErr != NULL ) *outErr = "Animation channel exceeds maximum decoded float budget";
		return false;
	}

	if( !ValidateCgltfAccessorBounds( inAcc, kCount ) )
	{
		if( outErr != NULL ) *outErr = "Animation input accessor bounds validation failed";
		return false;
	}
	if( !ValidateCgltfAccessorBounds( outAcc, reqOutElements ) )
	{
		if( outErr != NULL ) *outErr = "Animation output accessor bounds validation failed";
		return false;
	}

	ioTotalDecodedFloats += chanFloats;

	outChan.interpolation = sampler->interpolation;
	outChan.numComponents = expectedComponents;
	outChan.times.SetNum( ( int )kCount );
	outChan.values.SetNum( ( int )reqOutFloats );

	if( cgltf_accessor_unpack_floats( inAcc, outChan.times.Ptr(), kCount ) != kCount )
	{
		if( outErr != NULL ) *outErr = "Failed unpacking animation input timestamps";
		return false;
	}
	if( cgltf_accessor_unpack_floats( outAcc, outChan.values.Ptr(), reqOutFloats ) != reqOutFloats )
	{
		if( outErr != NULL ) *outErr = "Failed unpacking animation output values";
		return false;
	}

	for( int i = 0; i < outChan.times.Num(); i++ )
	{
		if( !std::isfinite( outChan.times[ i ] ) )
		{
			if( outErr != NULL ) *outErr = "Non-finite timestamp in animation channel";
			return false;
		}
		if( i > 0 && outChan.times[ i ] < outChan.times[ i - 1 ] )
		{
			if( outErr != NULL ) *outErr = "Unsorted timestamps in animation channel";
			return false;
		}
	}

	return true;
}

static void SampleVec3Channel( const DecodedCameraChannel_t& ch, float t, float out[ 3 ] )
{
	const int kCount = ch.times.Num();
	if( kCount <= 0 || ch.numComponents != 3 )
	{
		return;
	}

	const float* ts = ch.times.Ptr();
	const float* vals = ch.values.Ptr();
	const bool isCubic = ( ch.interpolation == cgltf_interpolation_type_cubic_spline );

	auto getValPtr = [&]( int keyIdx, int subOffset ) -> const float*
	{
		const int elem = isCubic ? ( keyIdx * 3 + subOffset ) : keyIdx;
		return vals + elem * 3;
	};

	auto assignFinite = []( float dst[ 3 ], const float src[ 3 ] )
	{
		if( std::isfinite( src[ 0 ] ) && std::isfinite( src[ 1 ] ) && std::isfinite( src[ 2 ] ) )
		{
			dst[ 0 ] = src[ 0 ];
			dst[ 1 ] = src[ 1 ];
			dst[ 2 ] = src[ 2 ];
		}
	};

	if( kCount == 1 || t <= ts[ 0 ] )
	{
		assignFinite( out, getValPtr( 0, 1 ) );
		return;
	}
	if( t >= ts[ kCount - 1 ] )
	{
		assignFinite( out, getValPtr( kCount - 1, 1 ) );
		return;
	}

	const float* it = std::upper_bound( ts, ts + kCount, t );
	int k1 = ( int )( it - ts );
	if( k1 <= 0 ) k1 = 1;
	if( k1 >= kCount ) k1 = kCount - 1;
	const int k0 = k1 - 1;

	if( ch.interpolation == cgltf_interpolation_type_step )
	{
		assignFinite( out, getValPtr( k0, 1 ) );
		return;
	}

	const float dt = ts[ k1 ] - ts[ k0 ];
	const float s = ( dt > 1e-8f ) ? idMath::ClampFloat( 0.0f, 1.0f, ( t - ts[ k0 ] ) / dt ) : 0.0f;

	const float* v0 = getValPtr( k0, 1 );
	const float* v1 = getValPtr( k1, 1 );
	float res[ 3 ];
	if( !isCubic )
	{
		res[ 0 ] = v0[ 0 ] + ( v1[ 0 ] - v0[ 0 ] ) * s;
		res[ 1 ] = v0[ 1 ] + ( v1[ 1 ] - v0[ 1 ] ) * s;
		res[ 2 ] = v0[ 2 ] + ( v1[ 2 ] - v0[ 2 ] ) * s;
	}
	else
	{
		const float* b0 = getValPtr( k0, 2 );
		const float* a1 = getValPtr( k1, 0 );
		const float s2 = s * s;
		const float s3 = s2 * s;
		const float h00 = 2.0f * s3 - 3.0f * s2 + 1.0f;
		const float h10 = ( s3 - 2.0f * s2 + s ) * dt;
		const float h01 = -2.0f * s3 + 3.0f * s2;
		const float h11 = ( s3 - s2 ) * dt;
		res[ 0 ] = h00 * v0[ 0 ] + h10 * b0[ 0 ] + h01 * v1[ 0 ] + h11 * a1[ 0 ];
		res[ 1 ] = h00 * v0[ 1 ] + h10 * b0[ 1 ] + h01 * v1[ 1 ] + h11 * a1[ 1 ];
		res[ 2 ] = h00 * v0[ 2 ] + h10 * b0[ 2 ] + h01 * v1[ 2 ] + h11 * a1[ 2 ];
	}
	assignFinite( out, res );
}

static void SampleQuatChannel( const DecodedCameraChannel_t& ch, float t, float out[ 4 ] )
{
	const int kCount = ch.times.Num();
	if( kCount <= 0 || ch.numComponents != 4 )
	{
		return;
	}

	const float* ts = ch.times.Ptr();
	const float* vals = ch.values.Ptr();
	const bool isCubic = ( ch.interpolation == cgltf_interpolation_type_cubic_spline );

	auto getValPtr = [&]( int keyIdx, int subOffset ) -> const float*
	{
		const int elem = isCubic ? ( keyIdx * 3 + subOffset ) : keyIdx;
		return vals + elem * 4;
	};

	if( kCount == 1 || t <= ts[ 0 ] )
	{
		const float* v = getValPtr( 0, 1 );
		memcpy( out, v, 4 * sizeof( float ) );
		NormalizeQuat4( out );
		return;
	}
	if( t >= ts[ kCount - 1 ] )
	{
		const float* v = getValPtr( kCount - 1, 1 );
		memcpy( out, v, 4 * sizeof( float ) );
		NormalizeQuat4( out );
		return;
	}

	const float* it = std::upper_bound( ts, ts + kCount, t );
	int k1 = ( int )( it - ts );
	if( k1 <= 0 ) k1 = 1;
	if( k1 >= kCount ) k1 = kCount - 1;
	const int k0 = k1 - 1;

	if( ch.interpolation == cgltf_interpolation_type_step )
	{
		const float* v = getValPtr( k0, 1 );
		memcpy( out, v, 4 * sizeof( float ) );
		NormalizeQuat4( out );
		return;
	}

	const float dt = ts[ k1 ] - ts[ k0 ];
	const float s = ( dt > 1e-8f ) ? idMath::ClampFloat( 0.0f, 1.0f, ( t - ts[ k0 ] ) / dt ) : 0.0f;

	if( !isCubic )
	{
		float q0[ 4 ], q1[ 4 ];
		memcpy( q0, getValPtr( k0, 1 ), 4 * sizeof( float ) );
		memcpy( q1, getValPtr( k1, 1 ), 4 * sizeof( float ) );
		NormalizeQuat4( q0 );
		NormalizeQuat4( q1 );

		float dot = q0[ 0 ] * q1[ 0 ] + q0[ 1 ] * q1[ 1 ] + q0[ 2 ] * q1[ 2 ] + q0[ 3 ] * q1[ 3 ];
		if( dot < 0.0f )
		{
			q1[ 0 ] = -q1[ 0 ];
			q1[ 1 ] = -q1[ 1 ];
			q1[ 2 ] = -q1[ 2 ];
			q1[ 3 ] = -q1[ 3 ];
			dot = -dot;
		}
		dot = idMath::ClampFloat( -1.0f, 1.0f, dot );

		if( dot > 0.9995f )
		{
			out[ 0 ] = q0[ 0 ] + ( q1[ 0 ] - q0[ 0 ] ) * s;
			out[ 1 ] = q0[ 1 ] + ( q1[ 1 ] - q0[ 1 ] ) * s;
			out[ 2 ] = q0[ 2 ] + ( q1[ 2 ] - q0[ 2 ] ) * s;
			out[ 3 ] = q0[ 3 ] + ( q1[ 3 ] - q0[ 3 ] ) * s;
		}
		else
		{
			const float theta = acosf( dot );
			const float sinTheta = sinf( theta );
			const float w0 = sinf( ( 1.0f - s ) * theta ) / sinTheta;
			const float w1 = sinf( s * theta ) / sinTheta;
			out[ 0 ] = w0 * q0[ 0 ] + w1 * q1[ 0 ];
			out[ 1 ] = w0 * q0[ 1 ] + w1 * q1[ 1 ];
			out[ 2 ] = w0 * q0[ 2 ] + w1 * q1[ 2 ];
			out[ 3 ] = w0 * q0[ 3 ] + w1 * q1[ 3 ];
		}
		NormalizeQuat4( out );
	}
	else
	{
		const float* v0 = getValPtr( k0, 1 );
		const float* b0 = getValPtr( k0, 2 );
		const float* v1 = getValPtr( k1, 1 );
		const float* a1 = getValPtr( k1, 0 );
		const float s2 = s * s;
		const float s3 = s2 * s;
		const float h00 = 2.0f * s3 - 3.0f * s2 + 1.0f;
		const float h10 = ( s3 - 2.0f * s2 + s ) * dt;
		const float h01 = -2.0f * s3 + 3.0f * s2;
		const float h11 = ( s3 - s2 ) * dt;
		out[ 0 ] = h00 * v0[ 0 ] + h10 * b0[ 0 ] + h01 * v1[ 0 ] + h11 * a1[ 0 ];
		out[ 1 ] = h00 * v0[ 1 ] + h10 * b0[ 1 ] + h01 * v1[ 1 ] + h11 * a1[ 1 ];
		out[ 2 ] = h00 * v0[ 2 ] + h10 * b0[ 2 ] + h01 * v1[ 2 ] + h11 * a1[ 2 ];
		out[ 3 ] = h00 * v0[ 3 ] + h10 * b0[ 3 ] + h01 * v1[ 3 ] + h11 * a1[ 3 ];
		NormalizeQuat4( out );
	}
}

// ============================================================================
// Entity-Independent Camera Node & Animation Loader (cgltf)
// ============================================================================

static const cgltf_node* FindCameraInSubtree( const cgltf_node* node, const char* nameFilter, int depth )
{
	if( node == NULL || depth > 256 )
	{
		return NULL;
	}
	if( node->camera != NULL )
	{
		if( nameFilter == NULL || ( node->name != NULL && idStr::Icmp( node->name, nameFilter ) == 0 ) )
		{
			return node;
		}
	}
	for( cgltf_size i = 0; i < node->children_count; i++ )
	{
		const cgltf_node* found = FindCameraInSubtree( node->children[ i ], nameFilter, depth + 1 );
		if( found != NULL )
		{
			return found;
		}
	}
	return NULL;
}

static const cgltf_node* FindCameraInScene( const cgltf_scene* scene, const char* nameFilter )
{
	if( scene == NULL )
	{
		return NULL;
	}
	for( cgltf_size i = 0; i < scene->nodes_count; i++ )
	{
		const cgltf_node* found = FindCameraInSubtree( scene->nodes[ i ], nameFilter, 0 );
		if( found != NULL )
		{
			return found;
		}
	}
	return NULL;
}

static bool NodeIsAncestorOrSelf( const cgltf_node* candidateAncestor, const cgltf_node* node )
{
	const cgltf_node* cur = node;
	for( int depth = 0; cur != NULL && depth <= 256; depth++ )
	{
		if( cur == candidateAncestor )
		{
			return true;
		}
		cur = cur->parent;
	}
	return false;
}

} // anonymous namespace

bool Camera_LoadCameraAnimFromGltfData( const char* gltfFileName,
										const char* animName,
										int& outFrameRate,
										idList<int>& outCuts,
										idList<cameraFrame_t>& outFrames,
										idStr* outErr,
										const char* cameraNodeSelector )
{
	outFrameRate = 0;
	outCuts.Clear();
	outFrames.Clear();

	auto setErr = [&]( const char* msg ) -> bool
	{
		if( outErr != NULL )
		{
			*outErr = msg;
		}
		return false;
	};

	if( fileSystem == NULL || gltfFileName == NULL || gltfFileName[ 0 ] == '\0' )
	{
		return setErr( "Invalid glTF camera filename" );
	}

	idStr canonPath( gltfFileName );
	Camera_CanonicalizeVfsRelPath( canonPath );

	idFileLocal file( fileSystem->OpenFileRead( canonPath.c_str() ) );
	if( file == NULL )
	{
		return setErr( va( "Unable to open glTF camera '%s'", canonPath.c_str() ) );
	}

	const int fileLen = file->Length();
	if( fileLen < 12 || fileLen > 256 * 1024 * 1024 )
	{
		return setErr( va( "Invalid glTF camera file size (%d) for '%s'", fileLen, canonPath.c_str() ) );
	}

	// Declare fileBuf BEFORE CgltfDataGuard so guard frees cgltf_data before fileBuf is released
	// (for GLB files, cgltf's data->bin points directly inside fileBuf).
	idTempArray<byte> fileBuf( ( unsigned int )fileLen );
	if( file->Read( fileBuf.Ptr(), fileLen ) != fileLen )
	{
		return setErr( va( "Failed reading glTF camera '%s'", canonPath.c_str() ) );
	}

	cgltf_options opts;
	memset( &opts, 0, sizeof( opts ) );
	opts.file.read = CameraVfsCgltfRead;
	opts.file.release = CameraVfsCgltfRelease;

	CgltfDataGuard guard;
	cgltf_result res = cgltf_parse( &opts, fileBuf.Ptr(), ( cgltf_size )fileLen, &guard.data );
	if( res != cgltf_result_success || guard.data == NULL )
	{
		return setErr( va( "cgltf_parse failed for '%s' (err %d)", canonPath.c_str(), ( int )res ) );
	}

	res = cgltf_load_buffers( &opts, guard.data, canonPath.c_str() );
	if( res != cgltf_result_success )
	{
		return setErr( va( "cgltf_load_buffers failed for '%s' (err %d)", canonPath.c_str(), ( int )res ) );
	}

	res = cgltf_validate( guard.data );
	if( res != cgltf_result_success )
	{
		return setErr( va( "cgltf_validate failed for '%s' (err %d)", canonPath.c_str(), ( int )res ) );
	}

	const cgltf_data* data = guard.data;

	// 1. Explicit camera node selector (never silently fall back to another camera if requested)
	const cgltf_node* cameraNode = NULL;
	if( cameraNodeSelector != NULL && cameraNodeSelector[ 0 ] != '\0' )
	{
		cameraNode = FindCameraInScene( data->scene, cameraNodeSelector );
		if( cameraNode == NULL )
		{
			for( cgltf_size n = 0; n < data->nodes_count; n++ )
			{
				if( data->nodes[ n ].camera != NULL && data->nodes[ n ].name != NULL &&
					idStr::Icmp( data->nodes[ n ].name, cameraNodeSelector ) == 0 )
				{
					cameraNode = &data->nodes[ n ];
					break;
				}
			}
		}
		if( cameraNode == NULL )
		{
			return setErr( va( "Camera node '%s' not found in '%s'", cameraNodeSelector, canonPath.c_str() ) );
		}
	}

	// Animation selection (explicit clip name / index, or single-anim file)
	const cgltf_animation* selectedAnim = NULL;
	const bool hasExplicitAnim = ( animName != NULL && animName[ 0 ] != '\0' );
	if( hasExplicitAnim )
	{
		const cgltf_animation* firstNameMatch = NULL;
		const cgltf_animation* targetedNameMatch = NULL;
		for( cgltf_size a = 0; a < data->animations_count; a++ )
		{
			if( data->animations[ a ].name != NULL && idStr::Icmp( data->animations[ a ].name, animName ) == 0 )
			{
				const cgltf_animation* anim = &data->animations[ a ];
				if( firstNameMatch == NULL )
				{
					firstNameMatch = anim;
				}
				if( targetedNameMatch == NULL )
				{
					for( cgltf_size c = 0; c < anim->channels_count; c++ )
					{
						const cgltf_node* target = anim->channels[ c ].target_node;
						if( target != NULL )
						{
							if( cameraNode != NULL )
							{
								if( NodeIsAncestorOrSelf( target, cameraNode ) )
								{
									targetedNameMatch = anim;
									break;
								}
							}
							else if( FindCameraInSubtree( target, NULL, 0 ) != NULL )
							{
								targetedNameMatch = anim;
								break;
							}
						}
					}
				}
			}
		}
		selectedAnim = ( targetedNameMatch != NULL ) ? targetedNameMatch : firstNameMatch;
		if( selectedAnim == NULL )
		{
			int animIdx = -1;
			if( TryParseNonNegInt( animName, animIdx ) && ( cgltf_size )animIdx < data->animations_count )
			{
				selectedAnim = &data->animations[ animIdx ];
			}
		}
		if( selectedAnim == NULL )
		{
			return setErr( va( "Camera animation '%s' not found in '%s'", animName, canonPath.c_str() ) );
		}
	}
	else if( data->animations_count == 1 )
	{
		selectedAnim = &data->animations[ 0 ];
	}

	// Implicit camera node resolution when no explicit cameraNodeSelector was provided (never assert!)
	// 2. Selected animation directly targeting a camera node
	if( cameraNode == NULL && selectedAnim != NULL )
	{
		for( cgltf_size c = 0; c < selectedAnim->channels_count; c++ )
		{
			const cgltf_node* target = selectedAnim->channels[ c ].target_node;
			if( target != NULL && target->camera != NULL )
			{
				cameraNode = target;
				break;
			}
		}
	}

	// 3. Selected animation targeting a node whose descendant has a camera
	if( cameraNode == NULL && selectedAnim != NULL )
	{
		for( cgltf_size c = 0; c < selectedAnim->channels_count; c++ )
		{
			const cgltf_node* target = selectedAnim->channels[ c ].target_node;
			if( target != NULL )
			{
				cameraNode = FindCameraInSubtree( target, NULL, 0 );
				if( cameraNode != NULL )
				{
					break;
				}
			}
		}
	}

	// 4. First camera node in active scene, then across all data->nodes
	if( cameraNode == NULL )
	{
		cameraNode = FindCameraInScene( data->scene, NULL );
	}
	if( cameraNode == NULL )
	{
		for( cgltf_size n = 0; n < data->nodes_count; n++ )
		{
			if( data->nodes[ n ].camera != NULL )
			{
				cameraNode = &data->nodes[ n ];
				break;
			}
		}
	}

	if( cameraNode == NULL )
	{
		return setErr( va( "No camera node found in '%s'", canonPath.c_str() ) );
	}

	// If multiple animations exist and none was explicitly requested, pick the first animation
	// targeting cameraNode or one of its ancestors.
	if( selectedAnim == NULL && data->animations_count > 1 )
	{
		for( cgltf_size a = 0; a < data->animations_count && selectedAnim == NULL; a++ )
		{
			const cgltf_animation* anim = &data->animations[ a ];
			for( cgltf_size c = 0; c < anim->channels_count; c++ )
			{
				const cgltf_node* target = anim->channels[ c ].target_node;
				if( target != NULL && NodeIsAncestorOrSelf( target, cameraNode ) )
				{
					selectedAnim = anim;
					break;
				}
			}
		}
	}

	// Parse asset.extras (rbdoom_camera + rbdoom_fps/rbdoom_frames) and optional anim->extras (rbdoom_camera / CameraLensFrames)
	GltfCameraExtras_t extras;
	ParseGltfCameraExtrasJson( data, &data->asset.extras, true, extras );
	if( selectedAnim != NULL )
	{
		ParseGltfCameraExtrasJson( data, &selectedAnim->extras, false, extras );
	}

	// Fallback FOV from perspective camera yfov & aspectRatio (default 90 deg)
	float fallbackFov = 90.0f;
	if( cameraNode->camera != NULL && cameraNode->camera->type == cgltf_camera_type_perspective )
	{
		const float yfov = cameraNode->camera->data.perspective.yfov;
		if( std::isfinite( yfov ) && yfov > 1e-4f && yfov < idMath::PI - 1e-4f )
		{
			const float aspect = ( cameraNode->camera->data.perspective.has_aspect_ratio &&
								   std::isfinite( cameraNode->camera->data.perspective.aspect_ratio ) &&
								   cameraNode->camera->data.perspective.aspect_ratio > 1e-4f )
				? cameraNode->camera->data.perspective.aspect_ratio
				: ( 16.0f / 9.0f );
			const float hfovDeg = 2.0f * atanf( tanf( yfov * 0.5f ) * aspect ) * ( 180.0f / idMath::PI );
			if( std::isfinite( hfovDeg ) )
			{
				fallbackFov = idMath::ClampFloat( 1.0f, 179.0f, hfovDeg );
			}
		}
	}

	// Collect ancestor chain from root down to cameraNode (guard against cycles & depth > 256)
	idList<const cgltf_node*> leafToRoot;
	{
		const cgltf_node* cur = cameraNode;
		while( cur != NULL )
		{
			if( leafToRoot.Num() >= 256 )
			{
				return setErr( va( "Camera node ancestor hierarchy exceeds depth 256 in '%s'", canonPath.c_str() ) );
			}
			for( int k = 0; k < leafToRoot.Num(); k++ )
			{
				if( leafToRoot[ k ] == cur )
				{
					return setErr( va( "Cyclic node hierarchy detected in '%s'", canonPath.c_str() ) );
				}
			}
			leafToRoot.Append( cur );
			cur = cur->parent;
		}
	}

	struct ChainNode_t
	{
		const cgltf_node*	node = NULL;
		bool				hasMatrix = false;
		bool				hasAnimatedTRS = false;
		float				baseMatrix[ 16 ] = {};
		float				baseT[ 3 ] = { 0.0f, 0.0f, 0.0f };
		float				baseR[ 4 ] = { 0.0f, 0.0f, 0.0f, 1.0f };
		float				baseS[ 3 ] = { 1.0f, 1.0f, 1.0f };
		int					tChan = -1;
		int					rChan = -1;
		int					sChan = -1;
	};

	const int chainLen = leafToRoot.Num();
	idList<ChainNode_t> chain;
	chain.SetNum( chainLen );
	for( int i = 0; i < chainLen; i++ )
	{
		const cgltf_node* n = leafToRoot[ chainLen - 1 - i ];
		ChainNode_t& cn = chain[ i ];
		cn.node = n;
		cn.hasMatrix = ( n->has_matrix != 0 );
		if( cn.hasMatrix )
		{
			memcpy( cn.baseMatrix, n->matrix, sizeof( cn.baseMatrix ) );
			Camera_DecomposeColumnMajorTRS( n->matrix, cn.baseT, cn.baseR, cn.baseS );
		}
		else
		{
			if( n->has_translation )
			{
				cn.baseT[ 0 ] = n->translation[ 0 ];
				cn.baseT[ 1 ] = n->translation[ 1 ];
				cn.baseT[ 2 ] = n->translation[ 2 ];
			}
			if( n->has_rotation )
			{
				cn.baseR[ 0 ] = n->rotation[ 0 ];
				cn.baseR[ 1 ] = n->rotation[ 1 ];
				cn.baseR[ 2 ] = n->rotation[ 2 ];
				cn.baseR[ 3 ] = n->rotation[ 3 ];
				NormalizeQuat4( cn.baseR );
			}
			if( n->has_scale )
			{
				cn.baseS[ 0 ] = n->scale[ 0 ];
				cn.baseS[ 1 ] = n->scale[ 1 ];
				cn.baseS[ 2 ] = n->scale[ 2 ];
			}
		}
	}

	// Pre-decode all animation channels affecting any node in the ancestor chain ONCE before the frame loop
	idList<DecodedCameraChannel_t> decodedChannels;
	decodedChannels.SetGranularity( 1 );
	if( selectedAnim != NULL && selectedAnim->channels_count > 0 )
	{
		decodedChannels.Resize( ( int )selectedAnim->channels_count );
	}
	float minAnimTime = 0.0f;
	float maxAnimTime = 0.0f;
	bool hasAnyDecodedChannel = false;
	int64 totalDecodedFloats = 0;

	if( selectedAnim != NULL )
	{
		for( cgltf_size c = 0; c < selectedAnim->channels_count; c++ )
		{
			const cgltf_animation_channel* ch = &selectedAnim->channels[ c ];
			if( ch->target_node == NULL || ch->sampler == NULL )
			{
				continue;
			}

			int ci = -1;
			for( int i = 0; i < chainLen; i++ )
			{
				if( chain[ i ].node == ch->target_node )
				{
					ci = i;
					break;
				}
			}
			if( ci < 0 )
			{
				continue;
			}

			int expectedComponents = 0;
			if( ch->target_path == cgltf_animation_path_type_translation ||
				ch->target_path == cgltf_animation_path_type_scale )
			{
				expectedComponents = 3;
			}
			else if( ch->target_path == cgltf_animation_path_type_rotation )
			{
				expectedComponents = 4;
			}
			else
			{
				continue;
			}

			const int chanIdx = decodedChannels.Num();
			decodedChannels.SetNum( chanIdx + 1 );
			idStr chanErr;
			if( !UnpackCameraChannel( ch->sampler, expectedComponents, totalDecodedFloats, decodedChannels[ chanIdx ], &chanErr ) )
			{
				return setErr( va( "glTF camera '%s': %s", canonPath.c_str(), chanErr.c_str() ) );
			}

			const idList<float>& ts = decodedChannels[ chanIdx ].times;
			if( ts.Num() > 0 )
			{
				if( !hasAnyDecodedChannel )
				{
					minAnimTime = ts[ 0 ];
					maxAnimTime = ts[ ts.Num() - 1 ];
					hasAnyDecodedChannel = true;
				}
				else
				{
					if( ts[ 0 ] < minAnimTime )
					{
						minAnimTime = ts[ 0 ];
					}
					if( ts[ ts.Num() - 1 ] > maxAnimTime )
					{
						maxAnimTime = ts[ ts.Num() - 1 ];
					}
				}
			}
			chain[ ci ].hasAnimatedTRS = true;

			if( ch->target_path == cgltf_animation_path_type_translation )
			{
				chain[ ci ].tChan = chanIdx;
			}
			else if( ch->target_path == cgltf_animation_path_type_rotation )
			{
				chain[ ci ].rChan = chanIdx;
			}
			else if( ch->target_path == cgltf_animation_path_type_scale )
			{
				chain[ ci ].sChan = chanIdx;
			}
		}
	}

	// Determine frameRate & numFrames
	int resolvedFps = 24;
	if( extras.fps > 0 )
	{
		resolvedFps = extras.fps;
	}
	else if( extras.topLevelFps > 0 )
	{
		resolvedFps = extras.topLevelFps;
	}
	if( resolvedFps < 1 || resolvedFps > BCANIM_MAX_FRAMERATE )
	{
		return setErr( va( "Invalid camera frameRate %d in '%s'", resolvedFps, canonPath.c_str() ) );
	}

	int numFrames = 1;
	if( extras.frames > 0 )
	{
		numFrames = extras.frames;
	}
	else if( extras.topLevelFrames > 0 )
	{
		numFrames = extras.topLevelFrames;
	}
	else if( selectedAnim != NULL && hasAnyDecodedChannel && maxAnimTime > minAnimTime )
	{
		const double scaledFrames = ( ( double )maxAnimTime - ( double )minAnimTime ) * ( double )resolvedFps;
		if( !std::isfinite( scaledFrames ) || scaledFrames < 0.0 || scaledFrames > ( double )( BCANIM_MAX_FRAMES - 1 ) )
		{
			return setErr( va( "Camera animation duration exceeds frame limit in '%s'", canonPath.c_str() ) );
		}
		numFrames = Max( 1, ( int )std::llround( scaledFrames ) + 1 );
	}

	if( numFrames < 1 || numFrames > BCANIM_MAX_FRAMES )
	{
		return setErr( va( "Invalid camera frame count %d in '%s'", numFrames, canonPath.c_str() ) );
	}

	// Validate, sort ascending, and deduplicate cuts in [1, numFrames - 1]
	outCuts.Clear();
	outCuts.SetGranularity( 1 );
	if( extras.cuts.Num() > 0 )
	{
		idList<int> validCuts;
		for( int i = 0; i < extras.cuts.Num(); i++ )
		{
			const int cut = extras.cuts[ i ];
			if( cut >= 1 && cut < numFrames )
			{
				validCuts.Append( cut );
			}
		}
		if( validCuts.Num() > 1 )
		{
			std::sort( validCuts.Ptr(), validCuts.Ptr() + validCuts.Num() );
		}
		for( int i = 0; i < validCuts.Num(); i++ )
		{
			if( outCuts.Num() == 0 || validCuts[ i ] != outCuts[ outCuts.Num() - 1 ] )
			{
				outCuts.Append( validCuts[ i ] );
			}
		}
	}

	// Sample frames (zero per-frame heap allocations)
	outFrameRate = resolvedFps;
	outFrames.Clear();
	outFrames.SetGranularity( 1 );
	outFrames.SetNum( numFrames );

	const float baseTime = hasAnyDecodedChannel ? minAnimTime : 0.0f;
	for( int f = 0; f < numFrames; f++ )
	{
		const float t = ( numFrames > 1 ) ? ( baseTime + ( float )f / ( float )resolvedFps ) : baseTime;
		float worldMat[ 16 ];

		for( int ci = 0; ci < chainLen; ci++ )
		{
			const ChainNode_t& cn = chain[ ci ];
			float localMat[ 16 ];
			if( !cn.hasAnimatedTRS && cn.hasMatrix )
			{
				memcpy( localMat, cn.baseMatrix, sizeof( localMat ) );
			}
			else
			{
				float lt[ 3 ] = { cn.baseT[ 0 ], cn.baseT[ 1 ], cn.baseT[ 2 ] };
				float lr[ 4 ] = { cn.baseR[ 0 ], cn.baseR[ 1 ], cn.baseR[ 2 ], cn.baseR[ 3 ] };
				float ls[ 3 ] = { cn.baseS[ 0 ], cn.baseS[ 1 ], cn.baseS[ 2 ] };
				if( cn.tChan >= 0 )
				{
					SampleVec3Channel( decodedChannels[ cn.tChan ], t, lt );
				}
				if( cn.rChan >= 0 )
				{
					SampleQuatChannel( decodedChannels[ cn.rChan ], t, lr );
				}
				if( cn.sChan >= 0 )
				{
					SampleVec3Channel( decodedChannels[ cn.sChan ], t, ls );
				}
				Camera_ComposeColumnMajorTRS( lt, lr, ls, localMat );
			}

			if( ci == 0 )
			{
				memcpy( worldMat, localMat, sizeof( worldMat ) );
			}
			else
			{
				MulMat4ColMajor( worldMat, localMat, worldMat );
			}
		}

		cameraFrame_t& camFrame = outFrames[ f ];
		Camera_GltfMatrixToDoomCameraFrame( worldMat, camFrame.q, camFrame.t );

		if( extras.fov.Num() > 0 )
		{
			const float fv = ( f < extras.fov.Num() ) ? extras.fov[ f ] : extras.fov[ extras.fov.Num() - 1 ];
			camFrame.fov = ( std::isfinite( fv ) && fv > 0.0f ) ? idMath::ClampFloat( 1.0f, 179.0f, fv ) : fallbackFov;
		}
		else
		{
			camFrame.fov = fallbackFov;
		}
	}

	return true;
}

// ============================================================================
// Binary .bcanim v101/v100 Serialization Helpers (Entity-Independent)
// ============================================================================

bool Camera_WriteBinaryCamAnimData( idFile* file,
									int inFrameRate,
									const idList<int>& inCuts,
									const idList<cameraFrame_t>& inFrames,
									ID_TIME_T sourceTimeStamp,
									uint64 sourceLength )
{
	if( file == NULL )
	{
		return false;
	}

	if( inFrameRate <= 0 || inFrameRate > BCANIM_MAX_FRAMERATE ||
		inFrames.Num() <= 0 || inFrames.Num() > BCANIM_MAX_FRAMES ||
		inCuts.Num() < 0 || inCuts.Num() > inFrames.Num() )
	{
		return false;
	}

	const int64 diskTimeStamp = ( int64 )sourceTimeStamp;
	const uint64 diskSourceLength = sourceLength;

	// .bcanim v101 wire layout (must match neo/tools/smfpack/SmfWriter.cpp):
	//   [0..3]   uint32 magic = 0x41434265 BE
	//   [4..11]  int64  sourceTimeStamp BE
	//   [12..19] uint64 sourceLength BE
	//   then: frameRate, numFrames, numCuts, cameraCuts[], camera[]
	bool ok =
		file->WriteBig( BCANIM_MAGIC ) == sizeof( BCANIM_MAGIC ) &&
		file->WriteBig( diskTimeStamp ) == sizeof( diskTimeStamp ) &&
		file->WriteBig( diskSourceLength ) == sizeof( diskSourceLength ) &&
		file->WriteInt( inFrameRate ) == ( int )sizeof( inFrameRate ) &&
		file->WriteInt( inFrames.Num() ) == ( int )sizeof( int ) &&
		file->WriteInt( inCuts.Num() ) == ( int )sizeof( int );

	for( int i = 0; ok && i < inCuts.Num(); i++ )
	{
		ok = ( file->WriteInt( inCuts[ i ] ) == ( int )sizeof( int ) );
	}

	for( int i = 0; ok && i < inFrames.Num(); i++ )
	{
		const cameraFrame_t& cam = inFrames[ i ];
		ok =
			file->WriteBig( cam.fov ) == sizeof( cam.fov ) &&
			file->WriteBigArray( cam.q.ToFloatPtr(), 3 ) == 3 * sizeof( float ) &&
			file->WriteVec3( cam.t ) == ( int )sizeof( cam.t );
	}

	return ok;
}

bool Camera_LoadBinaryCamAnimData( idFile* file,
								   const char* generatedRelPath,
								   const char* sourceRelPath,
								   bool cachedFromPack,
								   int cacheLayer,
								   const char* cachedLooseOSPath,
								   bcCacheFreshness_t& outFresh,
								   int& outFrameRate,
								   idList<int>& outCuts,
								   idList<cameraFrame_t>& outFrames )
{
	outFresh = bcCacheFreshness_t{};
	if( file == NULL )
	{
		return false;
	}

	auto fail = [&]() -> bool
	{
		outCuts.Clear();
		outFrames.Clear();
		outFrameRate = 0;
		return false;
	};

	uint32 magic = 0;
	if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( magic ) ||
		file->ReadBig( magic ) != sizeof( magic ) )
	{
		BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, NULL, cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
		return false;
	}

	if( magic == BCANIM_MAGIC )
	{
		int64 diskTimeStamp = 0;
		uint64 diskSourceLength = 0;
		if( CacheFile_BytesLeft( file ) < ( int64 )( sizeof( diskTimeStamp ) + sizeof( diskSourceLength ) + 3 * sizeof( int ) ) ||
			file->ReadBig( diskTimeStamp ) != sizeof( diskTimeStamp ) ||
			file->ReadBig( diskSourceLength ) != sizeof( diskSourceLength ) )
		{
			BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, NULL, cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
			return false;
		}

		ubcHeader_t synthHdr;
		memset( &synthHdr, 0, sizeof( synthHdr ) );
		synthHdr.containerFlags = UBC_FLAG_FROM_SOURCE_CACHE;
		synthHdr.sourceTimestamp = ( int64_t )diskTimeStamp;
		synthHdr.sourceLength = ( uint64_t )diskSourceLength;
		BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, &synthHdr,
								   cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
		if( !outFresh.useCached )
		{
			return false;
		}

		int inFrameRate = 0;
		int numFrames = 0;
		int numCuts = 0;
		if( file->ReadInt( inFrameRate ) != ( int )sizeof( inFrameRate ) ||
			file->ReadInt( numFrames ) != ( int )sizeof( numFrames ) ||
			file->ReadInt( numCuts ) != ( int )sizeof( numCuts ) )
		{
			return fail();
		}

		if( inFrameRate <= 0 || inFrameRate > BCANIM_MAX_FRAMERATE ||
			numFrames <= 0 || numFrames > BCANIM_MAX_FRAMES ||
			numCuts < 0 || numCuts > numFrames )
		{
			return fail();
		}

		const int64 neededBytes = ( int64 )numCuts * ( int64 )sizeof( int ) + ( int64 )numFrames * BCANIM_FRAME_DISK_BYTES;
		if( CacheFile_BytesLeft( file ) < neededBytes )
		{
			return fail();
		}

		outCuts.Clear();
		outCuts.SetGranularity( 1 );
		outFrames.Clear();
		outFrames.SetGranularity( 1 );
		outFrameRate = inFrameRate;

		outCuts.SetNum( numCuts );
		for( int i = 0; i < numCuts; i++ )
		{
			int cut = 0;
			if( file->ReadInt( cut ) != ( int )sizeof( cut ) || cut < 1 || cut >= numFrames )
			{
				return fail();
			}
			outCuts[ i ] = cut;
		}

		outFrames.SetNum( numFrames );
		for( int i = 0; i < numFrames; i++ )
		{
			cameraFrame_t& cam = outFrames[ i ];
			if( file->ReadBig( cam.fov ) != sizeof( cam.fov ) ||
				file->ReadBigArray( cam.q.ToFloatPtr(), 3 ) != 3 * sizeof( float ) ||
				file->ReadVec3( cam.t ) != ( int )sizeof( cam.t ) )
			{
				return fail();
			}
		}

		return true;
	}

	if( magic == BCANIM_MAGIC_V100 )
	{
		// Read-only fallback for the 227 legacy v100 (0x41434264) .bcanim caches shipped in _rbdoom_core.pk4.
		// Accepted ONLY when sourceless, InProductionMode(), or packed under fs_resourceLoadPriority 1 (sourceLayer <= cacheLayer).
		BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, NULL,
								   cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
		if( !outFresh.useLegacyOrPackedFallback )
		{
			return false;
		}

		// Legacy v100 wire layout: [frameRate, numCuts, cuts[numCuts], numFrames, camera[numFrames]]
		int inFrameRate = 0;
		int numCuts = 0;
		if( CacheFile_BytesLeft( file ) < ( int64 )( 2 * sizeof( int ) ) ||
			file->ReadInt( inFrameRate ) != ( int )sizeof( inFrameRate ) ||
			file->ReadInt( numCuts ) != ( int )sizeof( numCuts ) )
		{
			return fail();
		}

		if( inFrameRate <= 0 || inFrameRate > BCANIM_MAX_FRAMERATE ||
			numCuts < 0 || numCuts > BCANIM_MAX_FRAMES )
		{
			return fail();
		}

		const int64 cutsAndCountBytes = ( int64 )numCuts * ( int64 )sizeof( int ) + ( int64 )sizeof( int );
		if( CacheFile_BytesLeft( file ) < cutsAndCountBytes )
		{
			return fail();
		}

		outCuts.Clear();
		outCuts.SetGranularity( 1 );
		outFrames.Clear();
		outFrames.SetGranularity( 1 );

		outCuts.SetNum( numCuts );
		for( int i = 0; i < numCuts; i++ )
		{
			int cut = 0;
			if( file->ReadInt( cut ) != ( int )sizeof( cut ) || cut < 1 )
			{
				return fail();
			}
			outCuts[ i ] = cut;
		}

		int numFrames = 0;
		if( file->ReadInt( numFrames ) != ( int )sizeof( numFrames ) ||
			numFrames <= 0 || numFrames > BCANIM_MAX_FRAMES ||
			numCuts > numFrames )
		{
			return fail();
		}

		for( int i = 0; i < numCuts; i++ )
		{
			if( outCuts[ i ] < 1 || outCuts[ i ] >= numFrames )
			{
				return fail();
			}
		}

		const int64 framesBytes = ( int64 )numFrames * BCANIM_FRAME_DISK_BYTES;
		if( CacheFile_BytesLeft( file ) < framesBytes )
		{
			return fail();
		}

		outFrameRate = inFrameRate;
		outFrames.SetNum( numFrames );
		for( int i = 0; i < numFrames; i++ )
		{
			cameraFrame_t& cam = outFrames[ i ];
			if( file->ReadBig( cam.fov ) != sizeof( cam.fov ) ||
				file->ReadBigArray( cam.q.ToFloatPtr(), 3 ) != 3 * sizeof( float ) ||
				file->ReadVec3( cam.t ) != ( int )sizeof( cam.t ) )
			{
				return fail();
			}
		}

		return true;
	}

	BC_EvaluateCacheFreshness( generatedRelPath, sourceRelPath, NULL, cachedFromPack, cacheLayer, cachedLooseOSPath, outFresh );
	return false;
}
