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
#include "../framework/AtomicFileStage.h"
#include "../framework/BinaryContainer.h"
#include "../framework/PositionedIO.h"
#include "../framework/Prefetch.h"
#include "cgltf.h"

#include <cmath>
#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

extern idCVar r_preferGltf;
extern idCVar binaryLoadAnim;
extern idCVar binaryLoadRenderModels;

static const byte BCANIM_VERSION_V100 = 100;
static const uint32 BCANIM_MAGIC_V100 = ( 'A' << 24 ) | ( 'C' << 16 ) | ( 'B' << 8 ) | BCANIM_VERSION_V100; // 0x41434264 BE
static const byte BCANIM_VERSION = 101;
static const uint32 BCANIM_MAGIC = ( 'A' << 24 ) | ( 'C' << 16 ) | ( 'B' << 8 ) | BCANIM_VERSION; // 0x41434265 BE
#define CAMERA_ANIM_BINARYFILE_EXT	"bcanim"
static constexpr int BCANIM_MAX_FRAMERATE = 1000;
static constexpr int BCANIM_MAX_FRAMES = 1000000;
static constexpr int64 BCANIM_FRAME_DISK_BYTES = ( int64 )( sizeof( float ) + 3 * sizeof( float ) + sizeof( idVec3 ) );
static constexpr int64 GLTF_CAMERA_MAX_DECODED_FLOATS = 16LL * 1024LL * 1024LL;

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

struct FileListGuard
{
	idFileList* list;

	explicit FileListGuard( idFileList* inList ) : list( inList ) {}
	~FileListGuard()
	{
		if( list != NULL && fileSystem != NULL )
		{
			fileSystem->FreeFileList( list );
			list = NULL;
		}
	}

	FileListGuard( const FileListGuard& ) = delete;
	FileListGuard& operator=( const FileListGuard& ) = delete;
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

static bool IsFiniteVec3( const idVec3& v )
{
	return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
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

static bool IsLegacyCameraExtension( const idStr& ext )
{
	return ext.Icmp( "md5camera" ) == 0 || ext.Icmp( "camera" ) == 0 || ext.Icmp( "md5cameras" ) == 0;
}

static void CanonicalizeVfsRelPath( idStr& path )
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

static bool SplitGltfCameraSpec( const char* spec, idStr& outPath, idStr& outClip, idStr& outNode )
{
	outPath.Clear();
	outClip.Clear();
	outNode.Clear();
	if( spec == NULL || spec[ 0 ] == '\0' )
	{
		return false;
	}

	idStr clean( spec );
	CanonicalizeVfsRelPath( clean );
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
		CanonicalizeVfsRelPath( outPath );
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
			CanonicalizeVfsRelPath( candidatePath );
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
				CanonicalizeVfsRelPath( legacyPath );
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

static void BuildGltfCameraCachePath( const char* gltfPath, const char* clipName, const char* nodeName, idStr& outGeneratedPath )
{
	idStr stem( gltfPath != NULL ? gltfPath : "" );
	CanonicalizeVfsRelPath( stem );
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

static ID_TIME_T ComputeGltfExternalBinMaxTimestamp( const char* gltfPath )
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
	CanonicalizeVfsRelPath( baseDir );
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
			CanonicalizeVfsRelPath( bufPath );
			const ID_TIME_T bTs = fileSystem->GetTimestamp( bufPath.c_str() );
			if( bTs != FILE_NOT_FOUND_TIMESTAMP && bTs > maxTs )
			{
				maxTs = bTs;
			}
		}
	}

	return maxTs;
}

static const cgltf_node* FindCameraInSubtree( const cgltf_node* node, const char* nameFilter, int depth );

inline bool QuickInspectGltfHeader( const char* vfsPath, cgltf_size& outMeshes, cgltf_size& outCameras,
									idStrList* outCameraClips = NULL, idStrList* outCameraNodes = NULL )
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

static void ComposeColumnMajorTRS( const float t[ 3 ], const float rIn[ 4 ], const float s[ 3 ], float out[ 16 ] )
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

static void DecomposeColumnMajorTRS( const float m[ 16 ], float outT[ 3 ], float outR[ 4 ], float outS[ 3 ] )
{
	outT[ 0 ] = std::isfinite( m[ 12 ] ) ? m[ 12 ] : 0.0f;
	outT[ 1 ] = std::isfinite( m[ 13 ] ) ? m[ 13 ] : 0.0f;
	outT[ 2 ] = std::isfinite( m[ 14 ] ) ? m[ 14 ] : 0.0f;

	idVec3 c0( m[ 0 ], m[ 1 ], m[ 2 ] );
	idVec3 c1( m[ 4 ], m[ 5 ], m[ 6 ] );
	idVec3 c2( m[ 8 ], m[ 9 ], m[ 10 ] );
	if( !IsFiniteVec3( c0 ) ) c0.Set( 1.0f, 0.0f, 0.0f );
	if( !IsFiniteVec3( c1 ) ) c1.Set( 0.0f, 1.0f, 0.0f );
	if( !IsFiniteVec3( c2 ) ) c2.Set( 0.0f, 0.0f, 1.0f );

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

// Convert glTF 2.0 column-major 4x4 camera world matrix M to Doom cameraFrame_t (q, t).
// World transform G: v_doom = (x_g, -z_g, y_g), det(G) = +1.
// glTF camera looks down -Z_local (col2 = back), +Y_local (col1 = up), +X_local (col0 = right).
// Doom viewaxis rows: row 0 = forward (+X), row 1 = left (+Y), row 2 = up (+Z).
static void GltfMatrixToDoomCameraFrame( const float m[ 16 ], idCQuat& outQ, idVec3& outT )
{
	idVec3 col0( m[ 0 ], m[ 1 ], m[ 2 ] );
	idVec3 col1( m[ 4 ], m[ 5 ], m[ 6 ] );
	idVec3 col2( m[ 8 ], m[ 9 ], m[ 10 ] );
	idVec3 t_g( m[ 12 ], m[ 13 ], m[ 14 ] );

	if( !IsFiniteVec3( col0 ) ) col0.Set( 1.0f, 0.0f, 0.0f );
	if( !IsFiniteVec3( col1 ) ) col1.Set( 0.0f, 1.0f, 0.0f );
	if( !IsFiniteVec3( col2 ) ) col2.Set( 0.0f, 0.0f, 1.0f );
	if( !IsFiniteVec3( t_g ) )  t_g.Zero();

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
	if( !IsFiniteVec3( outT ) )
	{
		outT.Zero();
	}
}

// Inverse transform for self-tests: Doom camera viewAxis + origin -> glTF column-major 4x4 matrix M.
// G^-1 * v_doom = (x_d, z_d, -y_d).
inline void DoomCameraFrameToGltfMatrix( const idMat3& viewAxis, const idVec3& t_d, float outM[ 16 ] )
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

static bool LoadCameraAnimFromGltfData( const char* gltfFileName,
										const char* animName,
										int& outFrameRate,
										idList<int>& outCuts,
										idList<cameraFrame_t>& outFrames,
										idStr* outErr = NULL,
										const char* cameraNodeSelector = NULL )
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
	CanonicalizeVfsRelPath( canonPath );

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
			DecomposeColumnMajorTRS( n->matrix, cn.baseT, cn.baseR, cn.baseS );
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
				ComposeColumnMajorTRS( lt, lr, ls, localMat );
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
		GltfMatrixToDoomCameraFrame( worldMat, camFrame.q, camFrame.t );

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

static bool WriteBinaryCamAnimData( idFile* file,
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

static bool LoadBinaryCamAnimData( idFile* file,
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

} // anonymous namespace
/*
===============================================================================

  idCamera

  Base class for cameras

===============================================================================
*/

ABSTRACT_DECLARATION( idEntity, idCamera )
END_CLASS

/*
=====================
idCamera::Spawn
=====================
*/
void idCamera::Spawn()
{
}

/*
=====================
idCamera::GetRenderView
=====================
*/
renderView_t* idCamera::GetRenderView()
{
	renderView_t* rv = idEntity::GetRenderView();
	GetViewParms( rv );
	return rv;
}

/***********************************************************************

  idCameraView

***********************************************************************/
const idEventDef EV_Camera_SetAttachments( "<getattachments>", NULL );

CLASS_DECLARATION( idCamera, idCameraView )
EVENT( EV_Activate,				idCameraView::Event_Activate )
EVENT( EV_Camera_SetAttachments, idCameraView::Event_SetAttachments )
END_CLASS


/*
===============
idCameraView::idCameraView
================
*/
idCameraView::idCameraView()
{
	fov = 90.0f;
	attachedTo = NULL;
	attachedView = NULL;
}

/*
===============
idCameraView::Save
================
*/
void idCameraView::Save( idSaveGame* savefile ) const
{
	savefile->WriteFloat( fov );
	savefile->WriteObject( attachedTo );
	savefile->WriteObject( attachedView );
}

/*
===============
idCameraView::Restore
================
*/
void idCameraView::Restore( idRestoreGame* savefile )
{
	savefile->ReadFloat( fov );
	savefile->ReadObject( reinterpret_cast<idClass*&>( attachedTo ) );
	savefile->ReadObject( reinterpret_cast<idClass*&>( attachedView ) );
}

/*
===============
idCameraView::Event_SetAttachments
================
*/
void idCameraView::Event_SetAttachments()
{
	SetAttachment( &attachedTo, "attachedTo" );
	SetAttachment( &attachedView, "attachedView" );
}

/*
===============
idCameraView::Event_Activate
================
*/
void idCameraView::Event_Activate( idEntity* activator )
{
	if( spawnArgs.GetBool( "trigger" ) )
	{
		if( gameLocal.GetCamera() != this )
		{
			if( g_debugCinematic.GetBool() )
			{
				gameLocal.Printf( "%d: '%s' start\n", gameLocal.framenum, GetName() );
			}

			gameLocal.SetCamera( this );
		}
		else
		{
			if( g_debugCinematic.GetBool() )
			{
				gameLocal.Printf( "%d: '%s' stop\n", gameLocal.framenum, GetName() );
			}
			gameLocal.SetCamera( NULL );
		}
	}
}

/*
=====================
idCameraView::Stop
=====================
*/
void idCameraView::Stop()
{
	if( g_debugCinematic.GetBool() )
	{
		gameLocal.Printf( "%d: '%s' stop\n", gameLocal.framenum, GetName() );
	}
	gameLocal.SetCamera( NULL );
	ActivateTargets( gameLocal.GetLocalPlayer() );
}


/*
=====================
idCameraView::Spawn
=====================
*/
void idCameraView::SetAttachment( idEntity** e, const char* p )
{
	const char* cam = spawnArgs.GetString( p );
	if( strlen( cam ) )
	{
		*e = gameLocal.FindEntity( cam );
	}
}


/*
=====================
idCameraView::Spawn
=====================
*/
void idCameraView::Spawn()
{
	// if no target specified use ourself
	const char* cam = spawnArgs.GetString( "cameraTarget" );
	if( strlen( cam ) == 0 )
	{
		spawnArgs.Set( "cameraTarget", spawnArgs.GetString( "name" ) );
	}
	fov = spawnArgs.GetFloat( "fov", "90" );

	PostEventMS( &EV_Camera_SetAttachments, 0 );

	UpdateChangeableSpawnArgs( NULL );
}

/*
=====================
idCameraView::GetViewParms
=====================
*/
void idCameraView::GetViewParms( renderView_t* view )
{
	assert( view );

	if( view == NULL )
	{
		return;
	}

	idVec3 dir;
	idEntity* ent;

	if( attachedTo )
	{
		ent = attachedTo;
	}
	else
	{
		ent = this;
	}

	view->vieworg = ent->GetPhysics()->GetOrigin();
	if( attachedView )
	{
		dir = attachedView->GetPhysics()->GetOrigin() - view->vieworg;
		dir.Normalize();
		view->viewaxis = dir.ToMat3();
	}
	else
	{
		view->viewaxis = ent->GetPhysics()->GetAxis();
	}

	gameLocal.CalcFov( fov, view->fov_x, view->fov_y );
}

/*
===============================================================================

  idCameraAnim

===============================================================================
*/

const idEventDef EV_Camera_Start( "start", NULL );
const idEventDef EV_Camera_Stop( "stop", NULL );

CLASS_DECLARATION( idCamera, idCameraAnim )
EVENT( EV_Thread_SetCallback,	idCameraAnim::Event_SetCallback )
EVENT( EV_Camera_Stop,			idCameraAnim::Event_Stop )
EVENT( EV_Camera_Start,			idCameraAnim::Event_Start )
EVENT( EV_Activate,				idCameraAnim::Event_Activate )
END_CLASS


/*
=====================
idCameraAnim::idCameraAnim
=====================
*/
idCameraAnim::idCameraAnim()
{
	threadNum = 0;
	offset.Zero();
	frameRate = 0;
	cycle = 1;
	starttime = 0;
	activator = NULL;
	soundCut = -1;		//puncho - R-E6-7

}

/*
=====================
idCameraAnim::~idCameraAnim
=====================
*/
idCameraAnim::~idCameraAnim()
{
	if( gameLocal.GetCamera() == this )
	{
		gameLocal.SetCamera( NULL );
	}
}

/*
===============
idCameraAnim::Save
================
*/
void idCameraAnim::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( threadNum );
	savefile->WriteVec3( offset );
	savefile->WriteInt( frameRate );
	savefile->WriteInt( starttime );
	savefile->WriteInt( cycle );
	activator.Save( savefile );
}

/*
===============
idCameraAnim::Restore
================
*/
void idCameraAnim::Restore( idRestoreGame* savefile )
{
	savefile->ReadInt( threadNum );
	savefile->ReadVec3( offset );
	savefile->ReadInt( frameRate );
	savefile->ReadInt( starttime );
	savefile->ReadInt( cycle );
	activator.Restore( savefile );

	LoadAnim();
}

/*
=====================
idCameraAnim::Spawn
=====================
*/
void idCameraAnim::Spawn()
{
	if( spawnArgs.GetVector( "old_origin", "0 0 0", offset ) )
	{
		offset = GetPhysics()->GetOrigin() - offset;
	}
	else
	{
		offset.Zero();
	}

	// always think during cinematics
	SetCinematic( true );	//puncho - P2b.2.1a

	LoadAnim();
}

/*
================
idCameraAnim::Load
================
*/
void idCameraAnim::LoadAnim()
{
	int			version;
	idLexer		parser( LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOSTRINGCONCAT );
	idToken		token;
	int			numFrames;
	int			numCuts;
	int			i;
	idStr		filename;
	const char*	key;
	idStr		gltfFileName;
	idStr		animName;
	idStr		cameraNodeName;
	bool		isGLTF = false;

	key = spawnArgs.GetString( "anim" );
	if( !key || !key[ 0 ] )
	{
		gameLocal.Error( "Missing 'anim' key on '%s'", name.c_str() );
	}

	filename = spawnArgs.GetString( va( "anim %s", key ) );
	if( !filename.Length() )
	{
		// RB: TrenchBroom interop uses anim.<name> so we can build this up using FGD files
		filename = spawnArgs.GetString( va( "anim.%s", key ) );
	}

	if( filename.Length() )
	{
		if( SplitGltfCameraSpec( filename.c_str(), gltfFileName, animName, cameraNodeName ) )
		{
			isGLTF = true;
		}
	}
	else
	{
		// Bare "anim" key pointing directly to a glTF/GLB (with or without #clip / @node) or legacy camera file
		if( SplitGltfCameraSpec( key, gltfFileName, animName, cameraNodeName ) )
		{
			isGLTF = true;
		}
		else
		{
			idStr keyStr( key );
			CanonicalizeVfsRelPath( keyStr );
			idStr keyExt;
			keyStr.ExtractFileExtension( keyExt );
			if( IsLegacyCameraExtension( keyExt ) )
			{
				filename = keyStr;
			}
			else
			{
				gameLocal.Error( "Missing 'anim.%s' key on '%s'", key, name.c_str() );
			}
		}
	}

	// Legacy-to-glTF redirection when r_preferGltf is enabled
	bool redirectedFromLegacy = false;
	bool sourcelessGltfCacheFallback = false;
	if( !isGLTF )
	{
		CanonicalizeVfsRelPath( filename );
		idStr ext;
		filename.ExtractFileExtension( ext );
		if( r_preferGltf.GetBool() && ( IsLegacyCameraExtension( ext ) || ext.IsEmpty() ) )
		{
			idStr stem = filename;
			if( !ext.IsEmpty() )
			{
				stem.StripFileExtension();
			}
			idStr glbPath = stem + ".glb";
			if( fileSystem->ReadFile( glbPath.c_str(), NULL ) >= 0 )
			{
				gltfFileName = glbPath;
				animName.Clear();
				isGLTF = true;
				redirectedFromLegacy = true;
			}
			else
			{
				idStr gltfPath = stem + ".gltf";
				if( fileSystem->ReadFile( gltfPath.c_str(), NULL ) >= 0 )
				{
					gltfFileName = gltfPath;
					animName.Clear();
					isGLTF = true;
					redirectedFromLegacy = true;
				}
				else
				{
					// Sourceless release pack support: if raw .md5camera is also absent,
					// check if a cooked glTF .bcanim exists at generated/cameraanim/<stem>.bcanim.
					idStr legacyCheck = filename;
					legacyCheck.SetFileExtension( MD5_CAMERA_EXT );
					if( fileSystem->ReadFile( legacyCheck.c_str(), NULL ) < 0 )
					{
						idStr candidateNode( spawnArgs.GetString( "camera_node", "" ) );
						candidateNode.StripLeading( ' ' );
						candidateNode.StripTrailing( ' ' );
						idStr candidateCache;
						BuildGltfCameraCachePath( glbPath.c_str(), "", candidateNode.c_str(), candidateCache );
						resolvedFile_t candLoc;
						memset( &candLoc, 0, sizeof( candLoc ) );
						if( fileSystem->LocateFile( candidateCache.c_str(), candLoc, FSFLAG_SEARCH_DIRS ) && candLoc.layer >= 0 )
						{
							gltfFileName = glbPath;
							animName.Clear();
							cameraNodeName = candidateNode;
							isGLTF = true;
							sourcelessGltfCacheFallback = true;
						}
					}
				}
			}
		}
	}

	if( isGLTF && cameraNodeName.IsEmpty() )
	{
		cameraNodeName = spawnArgs.GetString( "camera_node", "" );
		cameraNodeName.StripLeading( ' ' );
		cameraNodeName.StripTrailing( ' ' );
	}

	// Build generated .bcanim cache path (smfpack --release compatible for glTF!)
	idStr generatedFileName;
	idStr sourceFileName;
	if( isGLTF )
	{
		BuildGltfCameraCachePath( gltfFileName.c_str(), animName.c_str(), cameraNodeName.c_str(), generatedFileName );
		sourceFileName = gltfFileName;
	}
	else
	{
		generatedFileName = "generated/cameraanim/";
		generatedFileName.AppendPath( key );
		generatedFileName.SetFileExtension( CAMERA_ANIM_BINARYFILE_EXT );
		filename.SetFileExtension( MD5_CAMERA_EXT );
		sourceFileName = filename;
	}

	idStr srcExt;
	idStr( sourceFileName.c_str() ).ExtractFileExtension( srcExt );
	const bool isGltfJson = isGLTF && ( srcExt.Icmp( "gltf" ) == 0 );

	bcCacheFreshness_t fresh;
	bool evaluatedFresh = false;
	bool loadedFromCache = false;
	if( binaryLoadAnim.GetBool() || isGLTF || fileSystem->InProductionMode() || sourcelessGltfCacheFallback )
	{
		resolvedFile_t cacheLoc;
		memset( &cacheLoc, 0, sizeof( cacheLoc ) );
		if( fileSystem->LocateFile( generatedFileName.c_str(), cacheLoc, FSFLAG_SEARCH_DIRS ) && cacheLoc.layer >= 0 )
		{
			const bool cachedFromPack = ( cacheLoc.kind != 0 );
			const int cacheLayer = cacheLoc.layer;
			const char* cachedLooseOSPath = ( !cachedFromPack && cacheLoc.osPath[ 0 ] != '\0' ) ? cacheLoc.osPath : NULL;

			idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName.c_str() ) );
			if( file != NULL )
			{
				evaluatedFresh = true;
				if( LoadBinaryCamAnim( file, generatedFileName.c_str(), sourceFileName.c_str(),
									   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh ) )
				{
					loadedFromCache = true;
					// For text .gltf files with external .bin buffers, invalidate cache if any external .bin is newer.
					if( isGltfJson && fresh.hasSource && !fresh.useLegacyOrPackedFallback && !fileSystem->InProductionMode() )
					{
						const ID_TIME_T extMaxTs = ComputeGltfExternalBinMaxTimestamp( sourceFileName.c_str() );
						if( extMaxTs > 0 && extMaxTs != FILE_NOT_FOUND_TIMESTAMP &&
							extMaxTs > fresh.sourceTimestamp && cacheLoc.timestamp > 0 && extMaxTs > cacheLoc.timestamp )
						{
							loadedFromCache = false;
							cameraCuts.Clear();
							camera.Clear();
							frameRate = 0;
						}
					}
				}
			}

			if( !loadedFromCache )
			{
				if( !evaluatedFresh )
				{
					BC_EvaluateCacheFreshness( generatedFileName.c_str(), sourceFileName.c_str(),
											   NULL, cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
					evaluatedFresh = true;
				}
				// Delete stale/corrupt write-layer loose .bcanim by exact OS path ONLY when hasSource is true and not already deleted.
				if( !fresh.deletedStaleLoose && fresh.hasSource && !fresh.useLegacyOrPackedFallback &&
					!cachedFromPack && cacheLayer == fileSystem->GetWriteLayer() && cachedLooseOSPath != NULL )
				{
					FS_RemoveExplicitOSFile( cachedLooseOSPath );
				}
			}
		}
	}

	if( !loadedFromCache )
	{
		if( isGLTF )
		{
			if( redirectedFromLegacy && !sourcelessGltfCacheFallback )
			{
				idStr err;
				if( !LoadCameraAnimFromGltfData( gltfFileName.c_str(), animName.c_str(), frameRate, cameraCuts, camera, &err, cameraNodeName.c_str() ) )
				{
					idStr legacyFallback = filename;
					legacyFallback.SetFileExtension( MD5_CAMERA_EXT );
					if( fileSystem->ReadFile( legacyFallback.c_str(), NULL ) >= 0 )
					{
						gameLocal.Warning( "idCameraAnim '%s': r_preferGltf candidate '%s' failed (%s); falling back to '%s'",
										   name.c_str(), gltfFileName.c_str(), err.c_str(), legacyFallback.c_str() );
						isGLTF = false;
						generatedFileName = "generated/cameraanim/";
						generatedFileName.AppendPath( key );
						generatedFileName.SetFileExtension( CAMERA_ANIM_BINARYFILE_EXT );
						filename = legacyFallback;
						sourceFileName = filename;
						evaluatedFresh = false;
					}
					else
					{
						gameLocal.Error( "idCameraAnim '%s': %s", name.c_str(), err.IsEmpty() ? "failed loading glTF camera" : err.c_str() );
					}
				}
			}
			else
			{
				gltfLoadAnim( gltfFileName, animName, cameraNodeName );
			}
		}
		if( !isGLTF )
		{
			if( !parser.LoadFile( filename ) )
			{
				gameLocal.Error( "Unable to load '%s' on '%s'", filename.c_str(), name.c_str() );
			}

			cameraCuts.Clear();
			cameraCuts.SetGranularity( 1 );
			camera.Clear();
			camera.SetGranularity( 1 );

			parser.ExpectTokenString( MD5_VERSION_STRING );
			version = parser.ParseInt();
			if( version != MD5_VERSION )
			{
				parser.Error( "Invalid version %d.  Should be version %d\n", version, MD5_VERSION );
			}

			// skip the commandline
			parser.ExpectTokenString( "commandline" );
			parser.ReadToken( &token );

			// parse num frames
			parser.ExpectTokenString( "numFrames" );
			numFrames = parser.ParseInt();
			if( numFrames <= 0 )
			{
				parser.Error( "Invalid number of frames: %d", numFrames );
			}

			// parse framerate
			parser.ExpectTokenString( "frameRate" );
			frameRate = parser.ParseInt();
			if( frameRate <= 0 )
			{
				parser.Error( "Invalid framerate: %d", frameRate );
			}

			// parse num cuts
			parser.ExpectTokenString( "numCuts" );
			numCuts = parser.ParseInt();
			if( ( numCuts < 0 ) || ( numCuts > numFrames ) )
			{
				parser.Error( "Invalid number of camera cuts: %d", numCuts );
			}

			// parse the camera cuts
			parser.ExpectTokenString( "cuts" );
			parser.ExpectTokenString( "{" );
			cameraCuts.SetNum( numCuts );
			for( i = 0; i < numCuts; i++ )
			{
				cameraCuts[ i ] = parser.ParseInt();
				if( ( cameraCuts[ i ] < 1 ) || ( cameraCuts[ i ] >= numFrames ) )
				{
					parser.Error( "Invalid camera cut" );
				}
			}
			parser.ExpectTokenString( "}" );

			// parse the camera frames
			parser.ExpectTokenString( "camera" );
			parser.ExpectTokenString( "{" );
			camera.SetNum( numFrames );
			for( i = 0; i < numFrames; i++ )
			{
				parser.Parse1DMatrix( 3, camera[ i ].t.ToFloatPtr() );
				parser.Parse1DMatrix( 3, camera[ i ].q.ToFloatPtr() );
				camera[ i ].fov = parser.ParseFloat();
			}
			parser.ExpectTokenString( "}" );
		}

		if( !evaluatedFresh )
		{
			BC_EvaluateCacheFreshness( generatedFileName.c_str(), sourceFileName.c_str(), NULL, false, -1, NULL, fresh );
			evaluatedFresh = true;
		}

		const bool suppressWrite = !binaryLoadAnim.GetBool() || fileSystem->InProductionMode() || fresh.suppressLooseWrite;
		if( !suppressWrite )
		{
			idAtomicFileStage stage;
			if( stage.BeginRelative( generatedFileName.c_str(), "fs_basepath", false ) )
			{
				const bool writeOk = WriteBinaryCamAnim( stage.GetFile(), fresh.sourceTimestamp, ( uint64 )fresh.sourceLength );
				if( !writeOk || !stage.Commit() )
				{
					stage.Abort();
					common->Warning( "idCameraAnim::LoadAnim: failed writing binary camera anim %s", generatedFileName.c_str() );
				}
			}
			else
			{
				common->Warning( "idCameraAnim::LoadAnim: failed staging binary camera anim %s", generatedFileName.c_str() );
			}
		}
	}
}

/*
===============
idCameraAnim::Start
================
*/
void idCameraAnim::Start()
{
	cycle = spawnArgs.GetInt( "cycle" );
	if( !cycle )
	{
		cycle = 1;
	}

	if( g_debugCinematic.GetBool() )
	{
		gameLocal.Printf( "%d: '%s' start\n", gameLocal.framenum, GetName() );
	}

	starttime = gameLocal.time;
	soundCut = -1;		//puncho - R-E6-7
	gameLocal.SetCamera( this );
	BecomeActive( TH_THINK );

	// if the player has already created the renderview for this frame, have him update it again so that the camera starts this frame
	if( gameLocal.GetLocalPlayer()->GetRenderView()->time[TIME_GROUP2] == gameLocal.fast.time )
	{
		gameLocal.GetLocalPlayer()->CalculateRenderView();
	}
}

/*
=====================
idCameraAnim::Stop
=====================
*/
void idCameraAnim::Stop()
{
	if( gameLocal.GetCamera() == this )
	{
		if( g_debugCinematic.GetBool() )
		{
			gameLocal.Printf( "%d: '%s' stop\n", gameLocal.framenum, GetName() );
		}

		BecomeInactive( TH_THINK );
		gameLocal.SetCamera( NULL );
		if( threadNum )
		{
			idThread::ObjectMoveDone( threadNum, this );
			threadNum = 0;
		}
		ActivateTargets( activator.GetEntity() );
	}
}

/*
=====================
idCameraAnim::Think
=====================
*/
void idCameraAnim::Think()
{
}

/*
=====================
idCameraAnim::GetViewParms
=====================
*/
void idCameraAnim::GetViewParms( renderView_t* view )
{
	int64			realFrame64;
	int64			frame64;
	int64			frameTime64;
	float			lerp;
	float			invlerp;
	cameraFrame_t*	camFrame;
	int				i;
	int				cut;
	idQuat			q1, q2, q3;

	assert( view );
	if( !view )
	{
		return;
	}

	if( camera.Num() == 0 || frameRate <= 0 )
	{
		// we most likely are in the middle of a restore
		// FIXME: it would be better to fix it so this doesn't get called during a restore
		return;
	}

	SetTimeState ts( GetTimeGroup() );

	frameTime64	= ( int64 )( gameLocal.time - starttime ) * ( int64 )frameRate;
	frame64		= frameTime64 / 1000LL;
	lerp		= ( float )( frameTime64 % 1000LL ) * 0.001f;

	// skip any frames where camera cuts occur
	realFrame64 = frame64;
	cut = 0;
	for( i = 0; i < cameraCuts.Num(); i++ )
	{
		if( frame64 < ( int64 )cameraCuts[ i ] )
		{
			break;
		}
		frame64++;
		cut++;
	}

	//puncho - R-E6-7: a camera cut (or the anim's first frame, or its wrap) jumps the listener; this runs inside the
	// view build, so it calls the sound world directly. Only as the active camera or the local player's private camera
	// view; not as a monitor's camera target (idCamera::GetRenderView).
	if( cut != soundCut )
	{
		const idPlayer* local = gameLocal.GetLocalPlayer();
		if( gameLocal.GetCamera() == this || ( local != NULL && local->GetPrivateCameraView() == this ) )
		{
			soundCut = cut;
			gameSoundWorld->ListenerCut( LCUT_CAMERA );
		}
	}

	if( g_debugCinematic.GetBool() )
	{
		const int64 prevFrameTime64 = ( int64 )( gameLocal.previousTime - starttime ) * ( int64 )frameRate;
		int64 prevFrame64 = prevFrameTime64 / 1000LL;
		int prevCut = 0;

		for( i = 0; i < cameraCuts.Num(); i++ )
		{
			if( prevFrame64 < ( int64 )cameraCuts[ i ] )
			{
				break;
			}
			prevFrame64++;
			prevCut++;
		}

		if( prevCut != cut )
		{
			gameLocal.Printf( "%d: '%s' cut %d\n", gameLocal.framenum, GetName(), cut );
		}
	}

	// clamp to the first frame.  also check if this is a one frame anim.  one frame anims would end immediately,
	// but since they're mainly used for static cams anyway, just stay on it infinitely.
	if( ( frame64 < 0 ) || ( camera.Num() < 2 ) )
	{
		view->viewaxis = camera[ 0 ].q.ToQuat().ToMat3();
		view->vieworg = camera[ 0 ].t + offset;
		view->fov_x = camera[ 0 ].fov;
	}
	else if( frame64 > ( int64 )( camera.Num() - 2 ) )
	{
		if( cycle > 0 )
		{
			cycle--;
		}

		if( cycle != 0 )
		{
			// advance start time so that we loop
			const int64 cycleDurationMs = ( ( int64 )( camera.Num() - cameraCuts.Num() ) * 1000LL ) / ( int64 )frameRate;
			if( cycleDurationMs <= 0 )
			{
				starttime = gameLocal.time;
			}
			else
			{
				starttime += ( int )Min( cycleDurationMs, ( int64 )INT_MAX );
			}
			soundCut = -1;		//puncho - R-E6-7: the wrap is a cut even when the anim has none
			GetViewParms( view );
			return;
		}

		Stop();
		if( gameLocal.GetCamera() != NULL )
		{
			// we activated another camera when we stopped, so get it's viewparms instead
			gameLocal.GetCamera()->GetViewParms( view );
			return;
		}
		else
		{
			// just use our last frame
			camFrame = &camera[ camera.Num() - 1 ];
			view->viewaxis = camFrame->q.ToQuat().ToMat3();
			view->vieworg = camFrame->t + offset;
			view->fov_x = camFrame->fov;
		}
	}
	else if( lerp == 0.0f )
	{
		camFrame = &camera[ ( int )frame64 ];
		view->viewaxis = camFrame[ 0 ].q.ToMat3();
		view->vieworg = camFrame[ 0 ].t + offset;
		view->fov_x = camFrame[ 0 ].fov;
	}
	else
	{
		camFrame = &camera[ ( int )frame64 ];
		invlerp = 1.0f - lerp;
		q1 = camFrame[ 0 ].q.ToQuat();
		q2 = camFrame[ 1 ].q.ToQuat();
		q3.Slerp( q1, q2, lerp );
		view->viewaxis = q3.ToMat3();
		view->vieworg = camFrame[ 0 ].t * invlerp + camFrame[ 1 ].t * lerp + offset;
		view->fov_x = camFrame[ 0 ].fov * invlerp + camFrame[ 1 ].fov * lerp;
	}

	gameLocal.CalcFov( view->fov_x, view->fov_x, view->fov_y );

	// setup the pvs for this frame
	UpdatePVSAreas( view->vieworg );

#if 0
	static int lastFrame = 0;
	static idVec3 lastFrameVec( 0.0f, 0.0f, 0.0f );
	if( gameLocal.time != lastFrame )
	{
		gameRenderWorld->DebugBounds( colorCyan, idBounds( view->vieworg ).Expand( 16.0f ), vec3_origin, 1 );
		gameRenderWorld->DebugLine( colorRed, view->vieworg, view->vieworg + idVec3( 0.0f, 0.0f, 2.0f ), 10000, false );
		gameRenderWorld->DebugLine( colorCyan, lastFrameVec, view->vieworg, 10000, false );
		gameRenderWorld->DebugLine( colorYellow, view->vieworg + view->viewaxis[ 0 ] * 64.0f, view->vieworg + view->viewaxis[ 0 ] * 66.0f, 10000, false );
		gameRenderWorld->DebugLine( colorOrange, view->vieworg + view->viewaxis[ 0 ] * 64.0f, view->vieworg + view->viewaxis[ 0 ] * 64.0f + idVec3( 0.0f, 0.0f, 2.0f ), 10000, false );
		lastFrameVec = view->vieworg;
		lastFrame = gameLocal.time;
	}
#endif

	if( g_showcamerainfo.GetBool() )
	{
		gameLocal.Printf( "^5Frame: ^7%lld/%d\n\n\n", ( long long )( realFrame64 + 1 ), camera.Num() - cameraCuts.Num() );
	}
}

/*
===============
idCameraAnim::Event_Activate
================
*/
void idCameraAnim::Event_Activate( idEntity* _activator )
{
	activator = _activator;
	if( GetThinkFlags() & TH_THINK )
	{
		Stop();
	}
	else
	{
		Start();
	}
}

void idCameraAnim::gltfLoadAnim( const idStr& gltfFileName, const idStr& animName, const idStr& cameraNodeName )
{
	idStr err;
	if( !LoadCameraAnimFromGltfData( gltfFileName.c_str(), animName.c_str(), frameRate, cameraCuts, camera, &err, cameraNodeName.c_str() ) )
	{
		gameLocal.Error( "idCameraAnim '%s': %s", name.c_str(), err.IsEmpty() ? "failed loading glTF camera" : err.c_str() );
	}
}

bool idCameraAnim::CookBinaryFromGltf( const char* gltfSpec, bool force, idStr* outErr )
{
	auto setErr = [&]( const char* msg ) -> bool
	{
		if( outErr != NULL )
		{
			*outErr = msg;
		}
		return false;
	};

	if( fileSystem == NULL )
	{
		return setErr( "fileSystem is not initialized" );
	}

	idStr gltfPath;
	idStr clipName;
	idStr nodeName;
	if( !SplitGltfCameraSpec( gltfSpec, gltfPath, clipName, nodeName ) )
	{
		return setErr( va( "Invalid glTF camera spec '%s'", gltfSpec != NULL ? gltfSpec : "" ) );
	}

	idStr generatedFileName;
	BuildGltfCameraCachePath( gltfPath.c_str(), clipName.c_str(), nodeName.c_str(), generatedFileName );

	idStr srcExt;
	gltfPath.ExtractFileExtension( srcExt );
	const bool isGltfJson = ( srcExt.Icmp( "gltf" ) == 0 );

	bcCacheFreshness_t fresh;
	bool evaluatedFresh = false;

	if( !force )
	{
		resolvedFile_t cacheLoc;
		memset( &cacheLoc, 0, sizeof( cacheLoc ) );
		if( fileSystem->LocateFile( generatedFileName.c_str(), cacheLoc, FSFLAG_SEARCH_DIRS ) && cacheLoc.layer >= 0 )
		{
			const bool cachedFromPack = ( cacheLoc.kind != 0 );
			const int cacheLayer = cacheLoc.layer;
			const char* cachedLooseOSPath = ( !cachedFromPack && cacheLoc.osPath[ 0 ] != '\0' ) ? cacheLoc.osPath : NULL;

			idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName.c_str() ) );
			if( file != NULL )
			{
				int tmpFrameRate = 0;
				idList<int> tmpCuts;
				idList<cameraFrame_t> tmpFrames;
				evaluatedFresh = true;
				if( LoadBinaryCamAnimData( file, generatedFileName.c_str(), gltfPath.c_str(),
										   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh,
										   tmpFrameRate, tmpCuts, tmpFrames ) )
				{
					bool externalBinNewer = false;
					if( isGltfJson && fresh.hasSource && !fresh.useLegacyOrPackedFallback && !fileSystem->InProductionMode() )
					{
						const ID_TIME_T extMaxTs = ComputeGltfExternalBinMaxTimestamp( gltfPath.c_str() );
						if( extMaxTs > 0 && extMaxTs != FILE_NOT_FOUND_TIMESTAMP &&
							extMaxTs > fresh.sourceTimestamp && cacheLoc.timestamp > 0 && extMaxTs > cacheLoc.timestamp )
						{
							externalBinNewer = true;
						}
					}
					if( !externalBinNewer )
					{
						return true;
					}
				}
			}
		}
	}

	if( !evaluatedFresh )
	{
		BC_EvaluateCacheFreshness( generatedFileName.c_str(), gltfPath.c_str(), NULL, false, -1, NULL, fresh );
		evaluatedFresh = true;
	}

	if( !fresh.hasSource )
	{
		return setErr( va( "glTF camera source not found in VFS: '%s'", gltfPath.c_str() ) );
	}

	if( fileSystem->InProductionMode() )
	{
		return setErr( va( "Cannot write binary camera anim '%s' in production mode", generatedFileName.c_str() ) );
	}
	if( !force && fresh.suppressLooseWrite )
	{
		return true;
	}

	int cookedFrameRate = 0;
	idList<int> cookedCuts;
	idList<cameraFrame_t> cookedFrames;
	if( !LoadCameraAnimFromGltfData( gltfPath.c_str(), clipName.c_str(), cookedFrameRate, cookedCuts, cookedFrames, outErr, nodeName.c_str() ) )
	{
		return false;
	}

	idAtomicFileStage stage;
	if( !stage.BeginRelative( generatedFileName.c_str(), "fs_basepath", false ) )
	{
		return setErr( va( "Failed staging binary camera anim '%s'", generatedFileName.c_str() ) );
	}

	const bool writeOk = WriteBinaryCamAnimData( stage.GetFile(), cookedFrameRate, cookedCuts, cookedFrames,
												 fresh.sourceTimestamp, ( uint64 )fresh.sourceLength );
	if( !writeOk || !stage.Commit() )
	{
		stage.Abort();
		return setErr( va( "Failed writing binary camera anim '%s'", generatedFileName.c_str() ) );
	}

	common->Printf( "Writing %s\n", generatedFileName.c_str() );
	return true;
}

bool idCameraAnim::WriteBinaryCamAnim( idFile* file, ID_TIME_T sourceTimeStamp, uint64 sourceLength ) const
{
	return WriteBinaryCamAnimData( file, frameRate, cameraCuts, camera, sourceTimeStamp, sourceLength );
}

bool idCameraAnim::LoadBinaryCamAnim( idFile* file,
									  const char* generatedRelPath,
									  const char* sourceRelPath,
									  bool cachedFromPack,
									  int cacheLayer,
									  const char* cachedLooseOSPath,
									  bcCacheFreshness_t& outFresh )
{
	return LoadBinaryCamAnimData( file, generatedRelPath, sourceRelPath, cachedFromPack, cacheLayer, cachedLooseOSPath,
								  outFresh, frameRate, cameraCuts, camera );
}

/*
===============================================================================

  Batch glTF Asset Cooking & Camera Self-Test Console Commands

===============================================================================
*/

namespace
{

static bool ExtractModelDefMeshName( const char* text, int textLen, const char* fileName, int lineNum, idStr& outMeshName )
{
	outMeshName.Clear();
	if( text == NULL || textLen <= 0 )
	{
		return false;
	}

	idLexer src;
	src.LoadMemory( text, textLen, fileName != NULL ? fileName : "", lineNum );
	src.SetFlags( DECL_LEXER_FLAGS | LEXFL_NOERRORS | LEXFL_NOWARNINGS );
	if( !src.SkipUntilString( "{" ) )
	{
		return false;
	}

	idToken token;
	int braceDepth = 0;
	while( src.ReadToken( &token ) )
	{
		if( token == "{" )
		{
			braceDepth++;
			continue;
		}
		if( token == "}" )
		{
			if( braceDepth == 0 )
			{
				break;
			}
			braceDepth--;
			continue;
		}
		if( braceDepth == 0 && token == "mesh" )
		{
			idToken tok2;
			if( src.PeekTokenString( "[" ) )
			{
				while( src.ReadToken( &tok2 ) )
				{
					if( tok2 == "]" )
					{
						break;
					}
				}
			}
			if( src.ReadToken( &tok2 ) )
			{
				outMeshName = tok2;
				return !outMeshName.IsEmpty();
			}
			return false;
		}
	}

	return false;
}

static bool ExtractEntityDefDictNoMedia( const idDecl* rawDecl,
										 const idHashIndex& entityDefHash,
										 const idStrList& entityDefNames,
										 idDict& outDict,
										 int depth = 0 )
{
	outDict.Clear();
	if( rawDecl == NULL || declManager == NULL || depth > 16 )
	{
		return false;
	}

	const int textLen = rawDecl->GetTextLength();
	if( textLen <= 0 )
	{
		return false;
	}

	idTempArray<char> textBuf( ( unsigned int )textLen + 1 );
	rawDecl->GetText( textBuf.Ptr() );
	textBuf[ ( unsigned int )textLen ] = '\0';

	idLexer src;
	src.LoadMemory( textBuf.Ptr(), textLen, rawDecl->GetFileName(), rawDecl->GetLineNum() );
	src.SetFlags( DECL_LEXER_FLAGS | LEXFL_NOERRORS | LEXFL_NOWARNINGS );
	if( !src.SkipUntilString( "{" ) )
	{
		return false;
	}

	idToken token, token2;
	while( src.ReadToken( &token ) )
	{
		if( !token.Icmp( "}" ) )
		{
			break;
		}
		if( token.type != TT_STRING )
		{
			return false;
		}
		if( !src.ReadToken( &token2 ) )
		{
			return false;
		}
		outDict.Set( token, token2 );
	}

	outDict.Set( "classname", rawDecl->GetName() );

	idList<idStr> inheritNames;
	while( 1 )
	{
		const idKeyValue* kv = outDict.MatchPrefix( "inherit", NULL );
		if( kv == NULL )
		{
			break;
		}
		inheritNames.Append( kv->GetValue() );
		outDict.Delete( kv->GetKey() );
	}

	for( int i = 0; i < inheritNames.Num(); i++ )
	{
		idStr parentLower = inheritNames[ i ];
		parentLower.ToLower();
		const int hashKey = entityDefHash.GenerateKey( parentLower.c_str(), false );
		int parentIdx = -1;
		for( int idx = entityDefHash.First( hashKey ); idx != -1; idx = entityDefHash.Next( idx ) )
		{
			if( entityDefNames[ idx ] == parentLower )
			{
				parentIdx = idx;
				break;
			}
		}
		if( parentIdx >= 0 )
		{
			const idDecl* parentDecl = declManager->DeclByIndex( DECL_ENTITYDEF, parentIdx, false );
			if( parentDecl != NULL )
			{
				idDict parentDict;
				if( ExtractEntityDefDictNoMedia( parentDecl, entityDefHash, entityDefNames, parentDict, depth + 1 ) )
				{
					outDict.SetDefaults( &parentDict );
				}
			}
		}
	}

	return true;
}

struct CookSessionCleanupGuard
{
	idList<bool>			modelDefWasUnparsed;
	idList<idRenderModel*>	newlyLoadedModels;

	void TrackModel( idRenderModel* mdl )
	{
		if( mdl == NULL || mdl->IsDefaultModel() )
		{
			return;
		}
		for( int i = 0; i < newlyLoadedModels.Num(); i++ )
		{
			if( newlyLoadedModels[ i ] == mdl )
			{
				return;
			}
		}
		newlyLoadedModels.Append( mdl );
	}

	~CookSessionCleanupGuard()
	{
		if( declManager != NULL )
		{
			for( int i = modelDefWasUnparsed.Num() - 1; i >= 0; i-- )
			{
				if( !modelDefWasUnparsed[ i ] )
				{
					continue;
				}
				const idDecl* decl = declManager->DeclByIndex( DECL_MODELDEF, i, false );
				if( decl != NULL && decl->GetState() != DS_UNPARSED )
				{
					const_cast<idDecl*>( decl )->MakeDefault();
					const_cast<idDecl*>( decl )->Invalidate();
				}
			}
		}
		animationLib.FlushUnusedAnims();
		for( int k = newlyLoadedModels.Num() - 1; k >= 0; k-- )
		{
			if( newlyLoadedModels[ k ] != NULL && !newlyLoadedModels[ k ]->IsDefaultModel() )
			{
				newlyLoadedModels[ k ]->PurgeModel();
			}
		}
	}
};

} // anonymous namespace

CONSOLE_COMMAND( cacheGltfAssets, "Pre-cook all glTF/GLB render models, animations, and camera animations to binary caches", 0 )
{
	if( declManager == NULL || fileSystem == NULL || renderModelManager == NULL )
	{
		common->Warning( "cacheGltfAssets: engine subsystems not initialized" );
		return;
	}

	if( gameLocal.GameState() != GAMESTATE_NOMAP )
	{
		common->Warning( "cacheGltfAssets: cannot run while a map is loaded; disconnect first or run dedicated (+cacheGltfAssets +quit)" );
		return;
	}

	if( fileSystem->InProductionMode() )
	{
		common->Warning( "cacheGltfAssets: running in production mode; loose cache writes are disabled" );
		return;
	}

	bool force = false;
	for( int a = 1; a < args.Argc(); a++ )
	{
		if( idStr::Icmp( args.Argv( a ), "force" ) == 0 ||
			idStr::Icmp( args.Argv( a ), "-force" ) == 0 ||
			idStr::Icmp( args.Argv( a ), "1" ) == 0 )
		{
			force = true;
		}
	}

	if( force )
	{
		common->Printf( "cacheGltfAssets: force=1 (re-cooking glTF camera .bcanim caches)\n" );
	}
	if( !binaryLoadRenderModels.GetBool() )
	{
		common->Warning( "cacheGltfAssets: binaryLoadRenderModels is 0; .bglb caches will not be written" );
	}
	if( !binaryLoadAnim.GetBool() )
	{
		common->Warning( "cacheGltfAssets: binaryLoadAnim is 0; .bMD5anim/.bcanim caches will not be written" );
	}

	int modelDefsProcessed = 0;
	int modelDefsFailed = 0;
	int standaloneModelsProcessed = 0;
	int camerasCooked = 0;
	int cameraErrors = 0;

	CookSessionCleanupGuard cleanupGuard;

	// Snapshot pre-existing DECL_MODELDEF parse states and pre-resident models so we release all newly-loaded session state on exit
	const int numModelDefs = declManager->GetNumDecls( DECL_MODELDEF );
	cleanupGuard.modelDefWasUnparsed.SetNum( numModelDefs );
	idList<idRenderModel*> preResidentPtrs;
	idStrList preResidentMeshNames;
	idHashIndex preResidentMeshHash;

	auto addPreResidentMeshName = [&]( const char* rawName )
	{
		if( rawName == NULL || rawName[ 0 ] == '\0' )
		{
			return;
		}
		idStr lower( rawName );
		CanonicalizeVfsRelPath( lower );
		lower.ToLower();
		const int hk = preResidentMeshHash.GenerateKey( lower.c_str(), false );
		for( int idx = preResidentMeshHash.First( hk ); idx != -1; idx = preResidentMeshHash.Next( idx ) )
		{
			if( preResidentMeshNames[ idx ] == lower )
			{
				return;
			}
		}
		const int newIdx = preResidentMeshNames.Append( lower );
		preResidentMeshHash.Add( hk, newIdx );
	};

	auto isPreResidentModel = [&]( idRenderModel* mdl ) -> bool
	{
		if( mdl == NULL || mdl->IsDefaultModel() )
		{
			return true;
		}
		for( int i = 0; i < preResidentPtrs.Num(); i++ )
		{
			if( preResidentPtrs[ i ] == mdl )
			{
				return true;
			}
		}
		const char* mdlName = mdl->Name();
		if( mdlName != NULL && mdlName[ 0 ] != '\0' )
		{
			idStr lower( mdlName );
			CanonicalizeVfsRelPath( lower );
			lower.ToLower();
			const int hk = preResidentMeshHash.GenerateKey( lower.c_str(), false );
			for( int idx = preResidentMeshHash.First( hk ); idx != -1; idx = preResidentMeshHash.Next( idx ) )
			{
				if( preResidentMeshNames[ idx ] == lower )
				{
					return true;
				}
			}
			idStr stem = lower;
			stem.StripFileExtension();
			const int stemHk = preResidentMeshHash.GenerateKey( stem.c_str(), false );
			for( int idx = preResidentMeshHash.First( stemHk ); idx != -1; idx = preResidentMeshHash.Next( idx ) )
			{
				if( preResidentMeshNames[ idx ] == stem )
				{
					return true;
				}
			}
		}
		return false;
	};

	for( int i = 0; i < numModelDefs; i++ )
	{
		const idDecl* decl = declManager->DeclByIndex( DECL_MODELDEF, i, false );
		const bool wasUnparsed = ( decl != NULL && decl->GetState() == DS_UNPARSED );
		cleanupGuard.modelDefWasUnparsed[ i ] = wasUnparsed;
		if( decl == NULL )
		{
			continue;
		}
		if( !wasUnparsed && decl->GetState() == DS_PARSED )
		{
			const idDeclModelDef* parsedDef = static_cast<const idDeclModelDef*>( decl );
			if( parsedDef->ModelHandle() != NULL )
			{
				preResidentPtrs.Append( parsedDef->ModelHandle() );
			}
		}
		else if( wasUnparsed )
		{
			const int textLen = decl->GetTextLength();
			if( textLen > 0 )
			{
				idTempArray<char> textBuf( ( unsigned int )textLen + 1 );
				decl->GetText( textBuf.Ptr() );
				textBuf[ ( unsigned int )textLen ] = '\0';
				if( idStr::FindText( textBuf.Ptr(), "mesh", false ) >= 0 )
				{
					idStr meshName;
					if( ExtractModelDefMeshName( textBuf.Ptr(), textLen, decl->GetFileName(), decl->GetLineNum(), meshName ) &&
						renderModelManager->IsResident( meshName.c_str() ) )
					{
						addPreResidentMeshName( meshName.c_str() );
						idStr stem( meshName );
						CanonicalizeVfsRelPath( stem );
						stem.StripFileExtension();
						addPreResidentMeshName( stem.c_str() );
					}
				}
			}
		}
	}

	// Track canonicalized lowercased mesh paths already cooked via DECL_MODELDEF
	idStrList modelDefMeshes;
	idHashIndex modelDefMeshHash;
	auto recordModelDefMeshLower = [&]( const idStr& canonPath )
	{
		idStr lower = canonPath;
		lower.ToLower();
		const int hashKey = modelDefMeshHash.GenerateKey( lower.c_str(), false );
		for( int idx = modelDefMeshHash.First( hashKey ); idx != -1; idx = modelDefMeshHash.Next( idx ) )
		{
			if( modelDefMeshes[ idx ] == lower )
			{
				return;
			}
		}
		const int newIdx = modelDefMeshes.Append( lower );
		modelDefMeshHash.Add( hashKey, newIdx );
	};
	auto addModelDefMesh = [&]( const char* rawMeshName )
	{
		if( rawMeshName == NULL || rawMeshName[ 0 ] == '\0' )
		{
			return;
		}
		idStr path;
		idStr clip;
		idStr node;
		if( SplitGltfCameraSpec( rawMeshName, path, clip, node ) )
		{
			recordModelDefMeshLower( path );
		}
		else if( r_preferGltf.GetBool() )
		{
			idStr legacyPath( rawMeshName );
			CanonicalizeVfsRelPath( legacyPath );
			idStr ext;
			legacyPath.ExtractFileExtension( ext );
			if( ext.Icmp( "md5mesh" ) == 0 )
			{
				idStr stem = legacyPath;
				stem.StripFileExtension();
				recordModelDefMeshLower( stem + ".glb" );
				recordModelDefMeshLower( stem + ".gltf" );
				recordModelDefMeshLower( stem + ".md5mesh.glb" );
				recordModelDefMeshLower( stem + ".md5mesh.gltf" );
			}
		}
	};
	auto hasModelDefMesh = [&]( const char* canonPath ) -> bool
	{
		idStr lower( canonPath );
		lower.ToLower();
		const int hashKey = modelDefMeshHash.GenerateKey( lower.c_str(), false );
		for( int idx = modelDefMeshHash.First( hashKey ); idx != -1; idx = modelDefMeshHash.Next( idx ) )
		{
			if( modelDefMeshes[ idx ] == lower )
			{
				return true;
			}
		}
		return false;
	};

	// Phase 1: Skinned models & anims via DECL_MODELDEF
	const bool preferGltf = r_preferGltf.GetBool();
	for( int i = 0; i < numModelDefs; i++ )
	{
		const idDecl* decl = declManager->DeclByIndex( DECL_MODELDEF, i, false );
		if( decl == NULL )
		{
			continue;
		}

		const int textLen = decl->GetTextLength();
		if( textLen <= 0 )
		{
			continue;
		}

		idTempArray<char> textBuf( ( unsigned int )textLen + 1 );
		decl->GetText( textBuf.Ptr() );
		textBuf[ ( unsigned int )textLen ] = '\0';

		const bool hasGltfText =
			idStr::FindText( textBuf.Ptr(), ".glb", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".gltf", false ) >= 0;
		const bool hasRedirectableMd5 = preferGltf && (
			idStr::FindText( textBuf.Ptr(), ".md5mesh", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".md5anim", false ) >= 0 );

		if( !hasGltfText && !hasRedirectableMd5 )
		{
			continue;
		}

		try
		{
			const idDeclModelDef* modelDef = static_cast<const idDeclModelDef*>(
				declManager->FindType( DECL_MODELDEF, decl->GetName(), false ) );
			if( modelDef != NULL && modelDef->GetState() != DS_DEFAULTED )
			{
				modelDefsProcessed++;
				addModelDefMesh( modelDef->GetModelName() );
				idRenderModel* mdl = modelDef->ModelHandle();
				if( mdl != NULL )
				{
					addModelDefMesh( mdl->Name() );
					if( !isPreResidentModel( mdl ) )
					{
						cleanupGuard.TrackModel( mdl );
					}
				}
			}
			else
			{
				modelDefsFailed++;
			}
		}
		catch( idException& ex )
		{
			modelDefsFailed++;
			const idDeclModelDef* partialModelDef = static_cast<const idDeclModelDef*>( decl );
			if( partialModelDef->ModelHandle() != NULL && !isPreResidentModel( partialModelDef->ModelHandle() ) )
			{
				cleanupGuard.TrackModel( partialModelDef->ModelHandle() );
			}
			const_cast<idDecl*>( decl )->MakeDefault();
			const_cast<idDecl*>( decl )->Invalidate();
			common->Warning( "cacheGltfAssets: modelDef '%s' threw exception (%s); aborting batch", decl->GetName(), ex.GetError() );
			return;
		}
	}

	// Phase 2: Collect deduplicated glTF camera specs from DECL_ENTITYDEF + VFS scan
	idStrList cameraSpecs;
	idHashIndex cameraSpecHash;

	auto addCameraSpec = [&]( const char* canonPath, const char* clipName, const char* nodeName )
	{
		if( canonPath == NULL || canonPath[ 0 ] == '\0' )
		{
			return;
		}
		idStr fullSpec( canonPath );
		const bool hasClip = ( clipName != NULL && clipName[ 0 ] != '\0' );
		const bool hasNode = ( nodeName != NULL && nodeName[ 0 ] != '\0' );
		if( hasClip )
		{
			fullSpec += "#";
			fullSpec += clipName;
		}
		if( hasNode )
		{
			fullSpec += "@";
			fullSpec += nodeName;
		}
		else if( hasClip && strchr( clipName, '@' ) != NULL )
		{
			// Disambiguate a clip name containing '@' when nodeName is empty
			fullSpec += "@";
		}

		idStr lower = fullSpec;
		lower.ToLower();
		const int key = cameraSpecHash.GenerateKey( lower.c_str(), false );
		for( int idx = cameraSpecHash.First( key ); idx != -1; idx = cameraSpecHash.Next( idx ) )
		{
			if( cameraSpecs[ idx ].Icmp( fullSpec ) == 0 )
			{
				return;
			}
		}
		const int newIdx = cameraSpecs.Append( fullSpec );
		cameraSpecHash.Add( key, newIdx );
	};

	// Phase 2a: Non-parsing scan of DECL_ENTITYDEF for idCameraAnim entities (zero CacheDictionaryMedia)
	const int numEntityDefs = declManager->GetNumDecls( DECL_ENTITYDEF );
	idStrList entityDefNames;
	idHashIndex entityDefHash;
	entityDefNames.SetNum( numEntityDefs );
	for( int i = 0; i < numEntityDefs; i++ )
	{
		const idDecl* rawDecl = declManager->DeclByIndex( DECL_ENTITYDEF, i, false );
		if( rawDecl != NULL && rawDecl->GetName() != NULL && rawDecl->GetName()[ 0 ] != '\0' )
		{
			idStr lower( rawDecl->GetName() );
			lower.ToLower();
			entityDefNames[ i ] = lower;
			entityDefHash.Add( entityDefHash.GenerateKey( lower.c_str(), false ), i );
		}
	}

	for( int i = 0; i < numEntityDefs; i++ )
	{
		const idDecl* rawDecl = declManager->DeclByIndex( DECL_ENTITYDEF, i, false );
		if( rawDecl == NULL )
		{
			continue;
		}

		const int textLen = rawDecl->GetTextLength();
		if( textLen <= 0 )
		{
			continue;
		}

		idTempArray<char> textBuf( ( unsigned int )textLen + 1 );
		rawDecl->GetText( textBuf.Ptr() );
		textBuf[ ( unsigned int )textLen ] = '\0';

		const bool hasCameraHint =
			idStr::FindText( textBuf.Ptr(), "idCameraAnim", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), "func_camera_anim", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), "inherit", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".md5camera", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".camera", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".glb", false ) >= 0 ||
			idStr::FindText( textBuf.Ptr(), ".gltf", false ) >= 0;

		if( !hasCameraHint )
		{
			continue;
		}

		idDict entDict;
		if( !ExtractEntityDefDictNoMedia( rawDecl, entityDefHash, entityDefNames, entDict ) )
		{
			continue;
		}

		if( idStr::Icmp( entDict.GetString( "spawnclass" ), "idCameraAnim" ) != 0 )
		{
			continue;
		}

		idStr entCamNode( entDict.GetString( "camera_node", "" ) );
		entCamNode.StripLeading( ' ' );
		entCamNode.StripTrailing( ' ' );

		const int numKV = entDict.GetNumKeyVals();
		for( int kvIdx = 0; kvIdx < numKV; kvIdx++ )
		{
			const idKeyValue* kv = entDict.GetKeyVal( kvIdx );
			if( kv == NULL )
			{
				continue;
			}
			const idStr& k = kv->GetKey();
			const idStr& v = kv->GetValue();
			if( v.IsEmpty() )
			{
				continue;
			}

			const bool isAnimKey = ( k.Icmp( "anim" ) == 0 ) ||
								   ( idStr::Icmpn( k.c_str(), "anim ", 5 ) == 0 ) ||
								   ( idStr::Icmpn( k.c_str(), "anim.", 5 ) == 0 );
			if( !isAnimKey )
			{
				continue;
			}

			idStr gltfPath;
			idStr clipName;
			idStr nodeName;
			if( SplitGltfCameraSpec( v.c_str(), gltfPath, clipName, nodeName ) )
			{
				addCameraSpec( gltfPath.c_str(), clipName.c_str(), nodeName.IsEmpty() ? entCamNode.c_str() : nodeName.c_str() );
			}
			else if( preferGltf )
			{
				idStr valPath( v.c_str() );
				CanonicalizeVfsRelPath( valPath );
				idStr valExt;
				valPath.ExtractFileExtension( valExt );
				if( IsLegacyCameraExtension( valExt ) || ( k.Icmp( "anim" ) != 0 && valExt.IsEmpty() && valPath.Find( '/' ) >= 0 ) )
				{
					idStr stem = valPath;
					if( !valExt.IsEmpty() )
					{
						stem.StripFileExtension();
					}
					idStr glbPath = stem + ".glb";
					if( fileSystem->ReadFile( glbPath.c_str(), NULL ) >= 0 )
					{
						addCameraSpec( glbPath.c_str(), "", entCamNode.c_str() );
					}
					else
					{
						idStr gltfAlt = stem + ".gltf";
						if( fileSystem->ReadFile( gltfAlt.c_str(), NULL ) >= 0 )
						{
							addCameraSpec( gltfAlt.c_str(), "", entCamNode.c_str() );
						}
					}
				}
			}
		}
	}

	// Phase 2b: Single-pass VFS scan of models/**/*.{glb,gltf} (skipping models/animlibs/)
	idStrList visitedVfsPaths;
	idHashIndex visitedVfsHash;
	{
		FileListGuard files( fileSystem->ListFilesTree( "models", ".glb|.gltf", true ) );
		if( files.list != NULL )
		{
			const int numFiles = files.list->GetNumFiles();
			for( int f = 0; f < numFiles; f++ )
			{
				idStr path( files.list->GetFile( f ) );
				CanonicalizeVfsRelPath( path );
				if( path.IsEmpty() )
				{
					continue;
				}
				if( idStr::Icmpn( path.c_str(), "models/animlibs/", 16 ) == 0 )
				{
					continue;
				}

				idStr lowerPath = path;
				lowerPath.ToLower();
				const int visitKey = visitedVfsHash.GenerateKey( lowerPath.c_str(), false );
				bool alreadyVisited = false;
				for( int idx = visitedVfsHash.First( visitKey ); idx != -1; idx = visitedVfsHash.Next( idx ) )
				{
					if( visitedVfsPaths[ idx ] == lowerPath )
					{
						alreadyVisited = true;
						break;
					}
				}
				if( alreadyVisited )
				{
					continue;
				}
				const int visitIdx = visitedVfsPaths.Append( lowerPath );
				visitedVfsHash.Add( visitKey, visitIdx );

				cgltf_size numMeshes = 0;
				cgltf_size numCameras = 0;
				idStrList camClips;
				idStrList camNodes;
				if( !QuickInspectGltfHeader( path.c_str(), numMeshes, numCameras, &camClips, &camNodes ) )
				{
					continue;
				}

				if( numCameras > 0 )
				{
					if( numCameras == 1 || camNodes.Num() == 0 )
					{
						addCameraSpec( path.c_str(), "", "" );
					}
					for( int c = 0; c < camClips.Num(); c++ )
					{
						addCameraSpec( path.c_str(), camClips[ c ].c_str(), "" );
					}
					if( numCameras > 1 )
					{
						for( int n = 0; n < camNodes.Num(); n++ )
						{
							addCameraSpec( path.c_str(), "", camNodes[ n ].c_str() );
							for( int c = 0; c < camClips.Num(); c++ )
							{
								addCameraSpec( path.c_str(), camClips[ c ].c_str(), camNodes[ n ].c_str() );
							}
						}
					}
				}

				if( numMeshes > 0 && !hasModelDefMesh( path.c_str() ) )
				{
					const bool wasResident = renderModelManager->IsResident( path.c_str() );
					try
					{
						idRenderModel* mdl = renderModelManager->FindModel( path.c_str() );
						if( mdl != NULL && !mdl->IsDefaultModel() )
						{
							standaloneModelsProcessed++;
							if( !wasResident )
							{
								cleanupGuard.TrackModel( mdl );
							}
						}
					}
					catch( idException& ex )
					{
						common->Warning( "cacheGltfAssets: standalone model '%s' threw exception (%s); aborting batch", path.c_str(), ex.GetError() );
						return;
					}
				}
			}
		}
	}

	// Phase 2c: Cook all collected camera specs
	for( int i = 0; i < cameraSpecs.Num(); i++ )
	{
		idStr err;
		if( idCameraAnim::CookBinaryFromGltf( cameraSpecs[ i ].c_str(), force, &err ) )
		{
			camerasCooked++;
		}
		else
		{
			cameraErrors++;
			common->Warning( "cacheGltfAssets: camera '%s' failed: %s", cameraSpecs[ i ].c_str(), err.c_str() );
		}
	}

	common->Printf( "cacheGltfAssets: modelDefs=%d standaloneModels=%d cameras=%d cameraErrors=%d\n",
					modelDefsProcessed, standaloneModelsProcessed, camerasCooked, cameraErrors );
	if( modelDefsFailed > 0 )
	{
		common->Warning( "cacheGltfAssets: %d modelDef(s) defaulted or failed to parse", modelDefsFailed );
	}
}

CONSOLE_COMMAND( cameraSelfTest, "Run idCameraAnim glTF math, basis, and binary cache self-tests", 0 )
{
	int failures = 0;
	auto check = [&]( bool cond, const char* msg )
	{
		if( !cond )
		{
			failures++;
			common->Warning( "cameraSelfTest: FAIL: %s", msg );
		}
	};

	// Test 1: Synthetic Doom <-> glTF 2.0 Basis & TRS Round-Trip
	{
		struct BasisCase_t
		{
			const char*	label;
			idQuat		q;
			idVec3		t;
		};

		idQuat arb1( 0.37f, -0.52f, 0.61f, 0.46968f );
		arb1.Normalize();
		idQuat arb2( -0.60f, 0.20f, -0.40f, -0.66332f );
		arb2.Normalize();

		const BasisCase_t cases[] =
		{
			{ "identity",        idAngles( 0.0f,    0.0f,   0.0f ).ToQuat(),   idVec3( 0.0f,    0.0f,    0.0f ) },
			{ "+90 yaw",         idAngles( 0.0f,   90.0f,   0.0f ).ToQuat(),   idVec3( 100.0f, -250.0f,  42.5f ) },
			{ "-90 yaw",         idAngles( 0.0f,  -90.0f,   0.0f ).ToQuat(),   idVec3( -12.5f,   33.25f, -80.0f ) },
			{ "+45 pitch",       idAngles( 45.0f,   0.0f,   0.0f ).ToQuat(),   idVec3( 1.0f,     2.0f,    3.0f ) },
			{ "-45 pitch",       idAngles( -45.0f,  0.0f,   0.0f ).ToQuat(),   idVec3( -500.0f, 1234.0f, 67.0f ) },
			{ "yaw+pitch+roll",  idAngles( 23.5f, -137.0f, 31.25f ).ToQuat(),  idVec3( 88.1f,  -99.2f,  110.3f ) },
			{ "roll=180",        idAngles( 0.0f,    0.0f, 180.0f ).ToQuat(),   idVec3( 0.0f,     0.0f,   64.0f ) },
			{ "arbitrary quat1", arb1,                                         idVec3( 7.7f,    -8.8f,    9.9f ) },
			{ "arbitrary quat2", arb2,                                         idVec3( -1.0f,   -2.0f,   -3.0f ) }
		};

		const int numCases = ( int )( sizeof( cases ) / sizeof( cases[ 0 ] ) );
		for( int i = 0; i < numCases; i++ )
		{
			idQuat qIn = cases[ i ].q;
			qIn.Normalize();
			const idMat3 viewAxisIn = qIn.ToMat3();
			const idVec3 tIn = cases[ i ].t;

			float mGltf[ 16 ];
			DoomCameraFrameToGltfMatrix( viewAxisIn, tIn, mGltf );

			// Direct matrix -> Doom round-trip
			idCQuat cqOut;
			idVec3 tOut;
			GltfMatrixToDoomCameraFrame( mGltf, cqOut, tOut );
			const idQuat qOut = cqOut.ToQuat();
			const idMat3 viewAxisOut = qOut.ToMat3();

			const float qDot = idMath::Fabs( qIn.x * qOut.x + qIn.y * qOut.y + qIn.z * qOut.z + qIn.w * qOut.w );
			const float tErr = ( tIn - tOut ).Length();
			const float fErr = ( viewAxisIn[ 0 ] - viewAxisOut[ 0 ] ).Length();
			const float lErr = ( viewAxisIn[ 1 ] - viewAxisOut[ 1 ] ).Length();
			const float uErr = ( viewAxisIn[ 2 ] - viewAxisOut[ 2 ] ).Length();

			check( qDot > 0.99999f, va( "Test1 [%s] |dot(qIn,qOut)|=%.7f", cases[ i ].label, qDot ) );
			check( tErr < 1e-5f,    va( "Test1 [%s] tErr=%.7f", cases[ i ].label, tErr ) );
			check( fErr < 1e-5f,    va( "Test1 [%s] forwardErr=%.7f", cases[ i ].label, fErr ) );
			check( lErr < 1e-5f,    va( "Test1 [%s] leftErr=%.7f", cases[ i ].label, lErr ) );
			check( uErr < 1e-5f,    va( "Test1 [%s] upErr=%.7f", cases[ i ].label, uErr ) );

			// Also verify TRS Decompose -> Compose round-trip on the glTF matrix
			float trsT[ 3 ], trsR[ 4 ], trsS[ 3 ], mRecomposed[ 16 ];
			DecomposeColumnMajorTRS( mGltf, trsT, trsR, trsS );
			ComposeColumnMajorTRS( trsT, trsR, trsS, mRecomposed );
			idCQuat cqTrs;
			idVec3 tTrs;
			GltfMatrixToDoomCameraFrame( mRecomposed, cqTrs, tTrs );
			const idQuat qTrs = cqTrs.ToQuat();
			const float qTrsDot = idMath::Fabs( qIn.x * qTrs.x + qIn.y * qTrs.y + qIn.z * qTrs.z + qIn.w * qTrs.w );
			check( qTrsDot > 0.99999f, va( "Test1 [%s] TRS round-trip |dot|=%.7f", cases[ i ].label, qTrsDot ) );
		}

		// Degenerate zero matrix safety check
		float zeroM[ 16 ];
		memset( zeroM, 0, sizeof( zeroM ) );
		idCQuat cqDeg;
		idVec3 tDeg;
		GltfMatrixToDoomCameraFrame( zeroM, cqDeg, tDeg );
		const idQuat qDeg = cqDeg.ToQuat();
		check( std::isfinite( qDeg.x ) && std::isfinite( qDeg.y ) && std::isfinite( qDeg.z ) && std::isfinite( qDeg.w ) &&
			   IsFiniteVec3( tDeg ), "Test1 degenerate zero matrix produced non-finite output" );
	}

	// Test 2: .bcanim v101 Round-Trip via idFile_Memory
	{
		const int srcFrameRate = 30;
		idList<int> srcCuts;
		srcCuts.Append( 2 );
		srcCuts.Append( 5 );

		idList<cameraFrame_t> srcFrames;
		srcFrames.SetNum( 8 );
		for( int i = 0; i < srcFrames.Num(); i++ )
		{
			idQuat q = idAngles( ( float )i * 7.5f - 20.0f, ( float )i * 42.0f, ( float )i * 11.0f ).ToQuat();
			q.Normalize();
			srcFrames[ i ].q = q.ToCQuat();
			srcFrames[ i ].t.Set( ( float )i * 12.25f, -( float )i * 6.5f, 32.0f + ( float )i );
			srcFrames[ i ].fov = 60.0f + ( float )i * 4.5f;
		}

		const ID_TIME_T srcTs = 1700000123LL;
		const uint64 srcLen = 98765ULL;

		idFile_Memory mem( "cameraSelfTest.bcanim" );
		const bool wrote = WriteBinaryCamAnimData( &mem, srcFrameRate, srcCuts, srcFrames, srcTs, srcLen );
		check( wrote && mem.Length() > 20, "Test2 WriteBinaryCamAnimData failed" );

		if( wrote )
		{
			mem.MakeReadOnly();
			mem.Seek( 0, FS_SEEK_SET );

			// Verify exact v101 big-endian header fields (magic, sourceTimestamp, sourceLength)
			uint32 hdrMagic = 0;
			int64 hdrTs = 0;
			uint64 hdrLen = 0;
			check( mem.ReadBig( hdrMagic ) == sizeof( hdrMagic ) && hdrMagic == BCANIM_MAGIC, "Test2 v101 magic mismatch" );
			check( mem.ReadBig( hdrTs ) == sizeof( hdrTs ) && hdrTs == ( int64 )srcTs, "Test2 v101 timestamp mismatch" );
			check( mem.ReadBig( hdrLen ) == sizeof( hdrLen ) && hdrLen == srcLen, "Test2 v101 sourceLength mismatch" );

			mem.Seek( 0, FS_SEEK_SET );
			bcCacheFreshness_t fresh;
			int dstFrameRate = 0;
			idList<int> dstCuts;
			idList<cameraFrame_t> dstFrames;
			const bool loaded = LoadBinaryCamAnimData( &mem,
													   "generated/cameraanim/__camera_selftest__.bcanim",
													   "__camera_selftest_nonexistent__.glb",
													   false, -1, NULL, fresh,
													   dstFrameRate, dstCuts, dstFrames );
			check( loaded, "Test2 LoadBinaryCamAnimData failed" );
			check( dstFrameRate == srcFrameRate, "Test2 frameRate mismatch" );
			check( dstCuts.Num() == srcCuts.Num(), "Test2 cuts count mismatch" );
			for( int i = 0; i < Min( dstCuts.Num(), srcCuts.Num() ); i++ )
			{
				check( dstCuts[ i ] == srcCuts[ i ], va( "Test2 cut[%d] mismatch", i ) );
			}
			check( dstFrames.Num() == srcFrames.Num(), "Test2 frames count mismatch" );
			for( int i = 0; i < Min( dstFrames.Num(), srcFrames.Num() ); i++ )
			{
				check( dstFrames[ i ].fov == srcFrames[ i ].fov, va( "Test2 frame[%d].fov mismatch", i ) );
				check( dstFrames[ i ].q == srcFrames[ i ].q,     va( "Test2 frame[%d].q mismatch", i ) );
				check( dstFrames[ i ].t == srcFrames[ i ].t,     va( "Test2 frame[%d].t mismatch", i ) );
			}
		}
	}

	// Test 3: Live VFS Camera GLB Test
	int skipped = 0;
	{
		const bool explicitArg = ( args.Argc() > 1 && args.Argv( 1 )[ 0 ] != '\0' );
		const idStr testSpec = explicitArg ? args.Argv( 1 ) : "models/md5/cinematics/marscity/betrugercin1_cam_a.glb";
		idStr testPath;
		idStr testClip;
		idStr testNode;
		if( !SplitGltfCameraSpec( testSpec.c_str(), testPath, testClip, testNode ) )
		{
			check( false, va( "Test3 invalid glTF camera spec '%s'", testSpec.c_str() ) );
		}
		else if( fileSystem != NULL && fileSystem->ReadFile( testPath.c_str(), NULL ) >= 0 )
		{
			int liveFps = 0;
			idList<int> liveCuts;
			idList<cameraFrame_t> liveFrames;
			idStr liveErr;
			const bool ok = LoadCameraAnimFromGltfData( testPath.c_str(), testClip.c_str(),
														liveFps, liveCuts, liveFrames, &liveErr, testNode.c_str() );
			check( ok, va( "Test3 failed loading '%s': %s", testSpec.c_str(), liveErr.c_str() ) );
			if( ok )
			{
				check( liveFps > 0 && liveFps <= BCANIM_MAX_FRAMERATE, va( "Test3 invalid fps %d", liveFps ) );
				check( liveFrames.Num() > 0 && liveFrames.Num() <= BCANIM_MAX_FRAMES, va( "Test3 invalid frames %d", liveFrames.Num() ) );
				bool allFinite = true;
				for( int f = 0; f < liveFrames.Num(); f++ )
				{
					const cameraFrame_t& cf = liveFrames[ f ];
					const float qSq = cf.q.x * cf.q.x + cf.q.y * cf.q.y + cf.q.z * cf.q.z;
					if( !std::isfinite( cf.fov ) || cf.fov < 1.0f || cf.fov > 179.0f ||
						!IsFiniteVec3( cf.t ) ||
						!std::isfinite( cf.q.x ) || !std::isfinite( cf.q.y ) || !std::isfinite( cf.q.z ) ||
						qSq > 1.0001f )
					{
						allFinite = false;
						break;
					}
				}
				check( allFinite, va( "Test3 non-finite or invalid frame data in '%s'", testSpec.c_str() ) );
				for( int c = 0; c < liveCuts.Num(); c++ )
				{
					check( liveCuts[ c ] >= 1 && liveCuts[ c ] < liveFrames.Num() &&
						   ( c == 0 || liveCuts[ c ] > liveCuts[ c - 1 ] ),
						   va( "Test3 invalid cut[%d]=%d", c, liveCuts[ c ] ) );
				}
				common->Printf( "cameraSelfTest: live GLB '%s' ok (fps=%d frames=%d cuts=%d)\n",
								testSpec.c_str(), liveFps, liveFrames.Num(), liveCuts.Num() );
			}
		}
		else if( explicitArg )
		{
			check( false, va( "Test3 requested glTF camera not found in VFS: '%s'", testPath.c_str() ) );
		}
		else
		{
			skipped++;
			common->Printf( "cameraSelfTest: live GLB '%s' not present in VFS (skipped)\n", testPath.c_str() );
		}
	}

	if( failures == 0 )
	{
		if( skipped > 0 )
		{
			common->Printf( "cameraSelfTest: PASS (%d skipped)\n", skipped );
		}
		else
		{
			common->Printf( "cameraSelfTest: PASS\n" );
		}
	}
	else
	{
		common->Warning( "cameraSelfTest: FAIL (%d failure(s))\n", failures );
	}
}

/*
===============
idCameraAnim::Event_Start
================
*/
void idCameraAnim::Event_Start()
{
	Start();
}

/*
===============
idCameraAnim::Event_Stop
================
*/
void idCameraAnim::Event_Stop()
{
	Stop();
}

/*
================
idCameraAnim::Event_SetCallback
================
*/
void idCameraAnim::Event_SetCallback()
{
	if( ( gameLocal.GetCamera() == this ) && !threadNum )
	{
		threadNum = idThread::CurrentThreadNum();
		idThread::ReturnInt( true );
	}
	else
	{
		idThread::ReturnInt( false );
	}
}
