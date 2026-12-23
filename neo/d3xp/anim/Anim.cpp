/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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


#include "../Game_local.h"
#include "../../renderer/Model_gltf.h"
#include "../../framework/Prefetch.h"

#include <cmath>
#include <vector>

#if !defined( DMAP )
#include "AnimCensus.h"
extern idCVar g_skinProfile;
#endif

idCVar binaryLoadAnim( "binaryLoadAnim", "1", 0, "enable binary load/write of idMD5Anim" );

static const byte B_ANIM_MD5_VERSION = 101;
static const unsigned int B_ANIM_MD5_MAGIC = ( 'B' << 24 ) | ( 'M' << 16 ) | ( 'D' << 8 ) | B_ANIM_MD5_VERSION;

static const int JOINT_FRAME_PAD	= 1;	// one extra to be able to read one more float than is necessary
static const int BANM_MAX_FRAMES	= 1000000;
static const int BANM_MAX_JOINTS	= 32767;
static const int BANM_MAX_COMPONENTS = 65535;
static const int BANM_MAX_FRAME_PAD	= 64;
static const uint64_t BANM_MAX_COMP_FLOATS = 0x1FFFFFFFULL; // <= ~2 GiB
static const uint64_t BANM_MAX_STRS_BYTES = 16ULL * 1024ULL * 1024ULL;
static const uint16_t BANM_CONTAINER_FLAGS = UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS;

static_assert( sizeof( idBounds ) == 24 );
static_assert( sizeof( idJointQuat ) == 32 );

bool idAnimManager::forceExport = false;

static ID_INLINE bool IsFiniteFloat3( const float v[3] ) noexcept
{
	return std::isfinite( v[0] ) && std::isfinite( v[1] ) && std::isfinite( v[2] );
}

static ID_INLINE int CountAnimBits( uint8_t bits ) noexcept
{
	int c = 0;
	for( int b = 0; b < 6; ++b )
	{
		c += ( ( bits >> b ) & 1 );
	}
	return c;
}

#if !defined( DMAP )
static bool WriteSlabAtomically( const char* generatedRelPath, const char* basePath, const idBinOwnedSlab& slab )
{
	if( generatedRelPath == NULL || generatedRelPath[0] == '\0' || slab.Data() == NULL || slab.Size() == 0 )
	{
		return false;
	}

	idAtomicFileStage stage;
	if( !stage.BeginRelative( generatedRelPath, basePath, false ) )
	{
		return false;
	}

	idFile* f = stage.GetFile();
	if( f == NULL )
	{
		stage.Abort();
		return false;
	}

	const byte* p = slab.Data();
	size_t rem = slab.Size();
	while( rem > 0 )
	{
		const int chunk = ( rem > ( size_t )0x40000000u ) ? ( int )0x40000000u : ( int )rem;
		if( f->Write( p, chunk ) != chunk )
		{
			stage.Abort();
			return false;
		}
		p += chunk;
		rem -= ( size_t )chunk;
	}

	return stage.Commit();
}
#endif

/***********************************************************************

	idMD5Anim

***********************************************************************/

static uint64 R_ComputeGltfAnimVariantHash( const idImportOptions* options, const idRenderModel* skeletonModel )
{
	const bool hasSkel = ( skeletonModel != NULL && skeletonModel->NumJoints() > 0 );
	const bool hasOpts = ( options != NULL && ( !options->commandLine.IsEmpty() || !options->armature.IsEmpty() ) );
	if( !hasSkel && !hasOpts )
	{
		return 0;
	}

	uint64 h = 14695981039346656037ULL;
	auto feedStrNoCase = [&]( const char* s )
	{
		if( s == NULL ) return;
		for( const unsigned char* p = reinterpret_cast<const unsigned char*>( s ); *p != '\0'; ++p )
		{
			unsigned char c = *p;
			if( c >= 'A' && c <= 'Z' ) c = ( unsigned char )( c - 'A' + 'a' );
			h ^= c;
			h *= 1099511628211ULL;
		}
		h ^= 0x1Fu;
		h *= 1099511628211ULL;
	};

	if( hasSkel )
	{
		feedStrNoCase( skeletonModel->Name() );
		const int nj = skeletonModel->NumJoints();
		const idMD5Joint* joints = skeletonModel->GetJoints();
		for( int i = 0; i < nj; i++ )
		{
			feedStrNoCase( joints[i].name.c_str() );
			const int parentIdx = ( joints[i].parent != NULL ) ? ( int )( joints[i].parent - joints ) : -1;
			h ^= ( uint64 )( ( uint32 )parentIdx + 1u );
			h *= 1099511628211ULL;
		}
	}
	if( options != NULL )
	{
		feedStrNoCase( options->commandLine.c_str() );
		feedStrNoCase( options->armature.c_str() );
	}
	return h;
}

/*
====================
idMD5Anim::idMD5Anim
====================
*/
idMD5Anim::idMD5Anim()
{
	ref_count	= 0;
	numFrames	= 0;
	numJoints	= 0;
	frameRate	= 24;
	animLength	= 0;
	numAnimatedComponents = 0;
	ClearSlabPointers();
	totaldelta.Zero();
}

/*
====================
idMD5Anim::~idMD5Anim
====================
*/
idMD5Anim::~idMD5Anim()
{
	Free();
}

/*
====================
idMD5Anim::ClearSlabPointers
====================
*/
void idMD5Anim::ClearSlabPointers() noexcept
{
	slabBounds			= NULL;
	slabJointHot		= NULL;
	slabJointHie		= NULL;
	slabStrs			= NULL;
	slabStrsSize		= 0;
	slabBaseFrame		= NULL;
	slabComponentFrames	= NULL;
}

/*
====================
idMD5Anim::JointName
====================
*/
const char* idMD5Anim::JointName( int i ) const
{
	if( slabJointHie != NULL )
	{
		return slabStrs + slabJointHie[ i ].nameStrOff;
	}
	return animationLib.JointName( jointInfo[ i ].nameIndex );
}

/*
====================
idMD5Anim::JointParent
====================
*/
int idMD5Anim::JointParent( int i ) const
{
	if( slabJointHie != NULL )
	{
		return ( int )slabJointHie[ i ].parentNum;
	}
	return jointInfo[ i ].parentNum;
}

/*
====================
idMD5Anim::RebuildJointHotFromJointInfo
====================
*/
bool idMD5Anim::RebuildJointHotFromJointInfo()
{
	const int n = jointInfo.Num();
	if( n > BANM_MAX_JOINTS || numAnimatedComponents > BANM_MAX_COMPONENTS )
	{
		jointHot.Clear();
		return false;
	}
	jointHot.SetGranularity( 1 );
	jointHot.SetNum( n );
	for( int i = 0; i < n; ++i )
	{
		const jointAnimInfo_t& ji = jointInfo[ i ];
		if( ji.animBits < 0 || ji.animBits > 63 || ji.firstComponent < 0 || ji.firstComponent > BANM_MAX_COMPONENTS )
		{
			jointHot.Clear();
			return false;
		}
		jointHot[ i ].animBits       = ( uint8_t )ji.animBits;
		jointHot[ i ].pad            = 0;
		jointHot[ i ].firstComponent = ( uint16_t )ji.firstComponent;
	}
	return true;
}

/*
====================
idMD5Anim::Free
====================
*/
void idMD5Anim::Free()
{
	numFrames	= 0;
	numJoints	= 0;
	frameRate	= 24;
	animLength	= 0;
	numAnimatedComponents = 0;
	//name		= "";

	totaldelta.Zero();

	ClearSlabPointers();
	binarySlab.Reset();

	jointInfo.Clear();
	jointHot.Clear();
	bounds.Clear();
	baseFrame.Clear();
	componentFrames.Clear();
}

/*
====================
idMD5Anim::NumFrames
====================
*/
int	idMD5Anim::NumFrames() const
{
	return numFrames;
}

/*
====================
idMD5Anim::NumJoints
====================
*/
int	idMD5Anim::NumJoints() const
{
	return numJoints;
}

/*
====================
idMD5Anim::Length
====================
*/
int idMD5Anim::Length() const
{
	return animLength;
}

/*
=====================
idMD5Anim::TotalMovementDelta
=====================
*/
const idVec3& idMD5Anim::TotalMovementDelta() const
{
	return totaldelta;
}

/*
=====================
idMD5Anim::TotalMovementDelta
=====================
*/
const char* idMD5Anim::Name() const
{
	return name;
}

/*
====================
idMD5Anim::Reload
====================
*/
bool idMD5Anim::Reload()
{
	idStr filename;

	filename = name;
	const idStr savedSkelName = skeletonModelName;
	Free();

	const idRenderModel* skel = NULL;
#if !defined( DMAP )
	if( !savedSkelName.IsEmpty() )
	{
		skel = renderModelManager->CheckModel( savedSkelName.c_str() );
	}
#endif
	return LoadAnim( filename, &importOptions, skel );
}

/*
====================
idMD5Anim::Allocated
====================
*/
size_t idMD5Anim::Allocated() const
{
	size_t size = binarySlab.Size()
				+ bounds.Allocated()
				+ jointInfo.Allocated()
				+ jointHot.Allocated()
				+ baseFrame.Allocated()
				+ componentFrames.Allocated()
				+ name.Allocated()
				+ skeletonModelName.Allocated()
				+ cacheKey.Allocated();
	return size;
}

/*
====================
idMD5Anim::LoadAnim
====================
*/
bool idMD5Anim::LoadAnim( const char* filename, const idImportOptions* options, const idRenderModel* skeletonModel )
{
	idLexer	parser( LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOSTRINGCONCAT );
	idToken	token;
	idStr extension;
	idStr filenameStr = idStr( filename );
	filenameStr.ExtractFileExtension( extension );

	idStr generatedFileName = "generated/anim/";
	idStr sourceRelPath = filenameStr;

	// Get the timestamp on the original file, if it's newer than what is stored in binary model, regenerate it
	ID_TIME_T sourceTimeStamp = FILE_NOT_FOUND_TIMESTAMP;

	bool isGLTF = gltfManager::IsGltfFile( filenameStr.c_str() );
	bool isGltfJson = false;
	if( isGLTF )
	{
		if( skeletonModel != NULL && skeletonModel->Name() != NULL && skeletonModel->Name()[0] != '\0' )
		{
			skeletonModelName = skeletonModel->Name();
		}
		else
		{
			skeletonModelName.Clear();
		}

		idStr gltfFileName = idStr( filename );
		int gltfAnimId = -1;
		idStr gltfAnimName;

		bool hasIdent = gltfManager::ExtractIdentifier( gltfFileName, gltfAnimId, gltfAnimName );
		sourceRelPath = gltfFileName;
		isGltfJson = gltfFileName.CheckExtension( ".gltf" );

		if( options != NULL )
		{
			importOptions = *options;
		}
		else
		{
			importOptions.Reset();
		}

		idStr stem = gltfFileName;
		stem.StripFileExtension();
		generatedFileName.AppendPath( stem );
		if( hasIdent )
		{
			if( !gltfAnimName.IsEmpty() )
			{
				idStr safeClip = gltfAnimName;
				for( int c = 0; c < safeClip.Length(); c++ )
				{
					char ch = safeClip[c];
					if( ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '\"' || ch == '<' || ch == '>' || ch == '|' || ch == '#' || ch == ' ' )
					{
						safeClip[c] = '_';
					}
				}
				generatedFileName += ".nm_";
				generatedFileName += safeClip;
			}
			else if( gltfAnimId >= 0 )
			{
				generatedFileName += va( ".id_%d", gltfAnimId );
			}
		}
		const uint64 variantHash = R_ComputeGltfAnimVariantHash( options, skeletonModel );
		if( variantHash != 0 )
		{
			generatedFileName += va( ".%016llx", ( unsigned long long )variantHash );
		}
		generatedFileName += ".g2.bMD5anim";
	}
	else
	{
		skeletonModelName.Clear();
		generatedFileName.AppendPath( filename );
		generatedFileName.SetFileExtension( ".bMD5anim" );
	}

	const ID_TIME_T rawDeclTs = ( isGLTF && options != NULL ) ? options->declSourceTimeStamp : 0;
	const ID_TIME_T expectedDeclTs = ( rawDeclTs > 0 && rawDeclTs != FILE_NOT_FOUND_TIMESTAMP ) ? rawDeclTs : 0;

	bcCacheFreshness_t fresh;
	bool evaluatedFresh = false;
	bool resolvedGltfJsonTs = false;

	bool loadedBinary = false;
	if( binaryLoadAnim.GetBool() || isGLTF )
	{
		resolvedFile_t cacheLoc;
		memset( &cacheLoc, 0, sizeof( cacheLoc ) );
		const bool hasCacheLoc = fileSystem->LocateFile( generatedFileName.c_str(), cacheLoc, FSFLAG_SEARCH_DIRS );
		if( hasCacheLoc )
		{
			const bool cachedFromPack = ( cacheLoc.kind != 0 );
			const int cacheLayer = cacheLoc.layer;
			const char* cachedLooseOSPath = ( !cachedFromPack && cacheLoc.osPath[0] != '\0' ) ? cacheLoc.osPath : NULL;
			const bool canUnlinkWriteLayerLoose = !cachedFromPack &&
												  cachedLooseOSPath != NULL &&
												  cacheLayer == fileSystem->GetWriteLayer();

			idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName ) );
			if( file != NULL )
			{
				int64 memLen = 0;
				const byte* memPtr = file->GetMemoryBuffer( &memLen );
				bool startsWithUbc = false;
				bool hasUbcHdr = false;
				ubcHeader_t hdr;
				memset( &hdr, 0, sizeof( hdr ) );

				if( memPtr != NULL )
				{
					if( memLen >= 4 && memcmp( memPtr, UBC_MAGIC, 4 ) == 0 )
					{
						startsWithUbc = true;
						if( memLen >= ( int64 )sizeof( ubcHeader_t ) )
						{
							memcpy( &hdr, memPtr, sizeof( hdr ) );
							hasUbcHdr = true;
						}
					}
				}
				else
				{
					byte sniff[4] = {};
					if( file->Read( sniff, 4 ) == 4 && memcmp( sniff, UBC_MAGIC, 4 ) == 0 )
					{
						startsWithUbc = true;
						file->Seek64( 0, FS_SEEK_SET );
						if( file->Read( &hdr, ( int )sizeof( hdr ) ) == ( int )sizeof( hdr ) )
						{
							hasUbcHdr = true;
						}
					}
					file->Seek64( 0, FS_SEEK_SET );
				}

				BC_EvaluateCacheFreshness( generatedFileName.c_str(), sourceRelPath.c_str(),
										   ( startsWithUbc && hasUbcHdr ) ? &hdr : NULL,
										   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
				evaluatedFresh = true;

				if( startsWithUbc )
				{
					if( isGltfJson && fresh.hasSource && !fresh.useLegacyOrPackedFallback && !fileSystem->InProductionMode() )
					{
						sourceTimeStamp = idRenderModelGLTF::GetSourceTimestamp( sourceRelPath.c_str() );
						resolvedGltfJsonTs = true;
					}
					else
					{
						sourceTimeStamp = fresh.hasSource ? fresh.sourceTimestamp : FILE_NOT_FOUND_TIMESTAMP;
					}

					// External .bin buffer paired with a .gltf may have a newer mtime than the primary .gltf JSON
					const bool externalBinNewer = isGltfJson &&
												  fresh.hasSource &&
												  !fresh.useLegacyOrPackedFallback &&
												  sourceTimeStamp > 0 &&
												  sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP &&
												  sourceTimeStamp > fresh.sourceTimestamp &&
												  cacheLoc.timestamp > 0 &&
												  sourceTimeStamp > cacheLoc.timestamp;

					const bool checkDeclTs = isGLTF &&
											 fresh.hasSource &&
											 !fresh.useLegacyOrPackedFallback &&
											 !fileSystem->InProductionMode();

					if( hasUbcHdr && fresh.useCached && !externalBinNewer )
					{
						idStr loadErr;
						if( LoadBinaryUBC( file, expectedDeclTs, checkDeclTs, 0, false, &loadErr ) )
						{
							loadedBinary = true;
						}
						else
						{
							if( !loadErr.IsEmpty() && loadErr.Find( "declSourceTimeStamp" ) < 0 )
							{
								common->Warning( "binary anim %s: %s: the cache is not used", generatedFileName.c_str(), loadErr.c_str() );
							}
							if( canUnlinkWriteLayerLoose && fresh.hasSource && !fresh.useLegacyOrPackedFallback )
							{
								FS_RemoveExplicitOSFile( cachedLooseOSPath );
							}
						}
					}
					else if( !fresh.deletedStaleLoose && canUnlinkWriteLayerLoose && fresh.hasSource && !fresh.useLegacyOrPackedFallback )
					{
						FS_RemoveExplicitOSFile( cachedLooseOSPath );
					}
				}
				else
				{
					// Read-only retail v101 "BMDe" fallback (2,681 retail .resources clips).
					// Reject v101 to regenerate 'BANM' v102 whenever loose source exists and !InProductionMode()
					// (unless served from a pack under fs_resourceLoadPriority == 1 with sourceLayer <= cacheLayer).
					if( fresh.useLegacyOrPackedFallback )
					{
						if( file->Tell64() != 0 )
						{
							file->Seek64( 0, FS_SEEK_SET );
						}
						if( LoadBinaryLegacyV101( file, false, 0 ) )
						{
							loadedBinary = true;
						}
					}
				}
			}
		}
	}

#if !defined( DMAP )
	if( !loadedBinary && isGLTF )
	{
		if( !evaluatedFresh )
		{
			BC_EvaluateCacheFreshness( generatedFileName.c_str(), sourceRelPath.c_str(), NULL, false, -1, NULL, fresh );
			evaluatedFresh = true;
		}
		if( !resolvedGltfJsonTs )
		{
			if( isGltfJson && fresh.hasSource && !fresh.useLegacyOrPackedFallback && !fileSystem->InProductionMode() )
			{
				sourceTimeStamp = idRenderModelGLTF::GetSourceTimestamp( sourceRelPath.c_str() );
				resolvedGltfJsonTs = true;
			}
			else
			{
				sourceTimeStamp = fresh.hasSource ? fresh.sourceTimestamp : FILE_NOT_FOUND_TIMESTAMP;
			}
		}

		idFile* regenPtr = idRenderModelGLTF::GetAnimBin( filenameStr, sourceTimeStamp, options, skeletonModel );
		idFileLocal regenFile( regenPtr );
		if( regenPtr != NULL )
		{
			idStr loadErr;
			if( LoadBinaryUBC( regenFile, expectedDeclTs, false, 0, false, &loadErr ) )
			{
				loadedBinary = true;
				if( binaryLoadAnim.GetBool() && !fileSystem->InProductionMode() )
				{
					if( !fresh.suppressLooseWrite && binarySlab.Data() != NULL && binarySlab.Size() > 0 )
					{
						idLib::Printf( "Writing %s\n", generatedFileName.c_str() );
						if( !WriteSlabAtomically( generatedFileName.c_str(), "fs_basepath", binarySlab ) )
						{
							common->Warning( "idMD5Anim::LoadAnim: failed atomic write of %s", generatedFileName.c_str() );
						}
					}
				}
			}
			else
			{
				common->Warning( "idMD5Anim::LoadAnim(%s): failed loading freshly cooked glTF anim: %s",
								 filename, loadErr.IsEmpty() ? "unknown error" : loadErr.c_str() );
			}
		}
	}
#endif

	if( loadedBinary )
	{
		name = filename;
		if( cvarSystem->GetCVarBool( "fs_buildresources" ) )
		{
			// for resource gathering write this anim to the preload file for this map
			fileSystem->AddAnimPreload( name );
		}
		return true;
	}

	if( isGLTF )
	{
		return false;
	}

	if( !parser.LoadFile( filename ) )
	{
		return false;
	}

	name = filename;

	Free();

	parser.ExpectTokenString( MD5_VERSION_STRING );
	int version = parser.ParseInt();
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

	// parse num joints
	parser.ExpectTokenString( "numJoints" );
	numJoints = parser.ParseInt();
	if( numJoints <= 0 )
	{
		parser.Error( "Invalid number of joints: %d", numJoints );
	}

	// parse frame rate
	parser.ExpectTokenString( "frameRate" );
	frameRate = parser.ParseInt();
	// the length and every time-to-frame conversion divide by it
	if( frameRate <= 0 )
	{
		parser.Error( "Invalid frame rate: %d", frameRate );
	}

	// parse number of animated components
	parser.ExpectTokenString( "numAnimatedComponents" );
	numAnimatedComponents = parser.ParseInt();
	if( ( numAnimatedComponents < 0 ) || ( numAnimatedComponents > numJoints * 6 ) )
	{
		parser.Error( "Invalid number of animated components: %d", numAnimatedComponents );
	}

	// parse the hierarchy
	jointInfo.SetGranularity( 1 );
	jointInfo.SetNum( numJoints );
	parser.ExpectTokenString( "hierarchy" );
	parser.ExpectTokenString( "{" );
	for( int i = 0; i < numJoints; i++ )
	{
		parser.ReadToken( &token );
		jointInfo[ i ].nameIndex = animationLib.JointIndex( token );

		// parse parent num
		jointInfo[ i ].parentNum = parser.ParseInt();
		if( jointInfo[ i ].parentNum >= i )
		{
			parser.Error( "Invalid parent num: %d", jointInfo[ i ].parentNum );
		}

		if( ( i != 0 ) && ( jointInfo[ i ].parentNum < 0 ) )
		{
			parser.Error( "Animations may have only one root joint" );
		}

		// parse anim bits
		jointInfo[ i ].animBits = parser.ParseInt();
		if( jointInfo[ i ].animBits & ~63 )
		{
			parser.Error( "Invalid anim bits: %d", jointInfo[ i ].animBits );
		}

		// parse first component
		jointInfo[ i ].firstComponent = parser.ParseInt();
		if( ( numAnimatedComponents > 0 ) && ( ( jointInfo[ i ].firstComponent < 0 ) || ( jointInfo[ i ].firstComponent >= numAnimatedComponents ) ) )
		{
			parser.Error( "Invalid first component: %d", jointInfo[ i ].firstComponent );
		}
	}

	parser.ExpectTokenString( "}" );

	// parse bounds
	parser.ExpectTokenString( "bounds" );
	parser.ExpectTokenString( "{" );
	bounds.SetGranularity( 1 );
	bounds.SetNum( numFrames );
	for( int i = 0; i < numFrames; i++ )
	{
		parser.Parse1DMatrix( 3, bounds[ i ][ 0 ].ToFloatPtr() );
		parser.Parse1DMatrix( 3, bounds[ i ][ 1 ].ToFloatPtr() );
	}
	parser.ExpectTokenString( "}" );

	// parse base frame
	baseFrame.SetGranularity( 1 );
	baseFrame.SetNum( numJoints );
	parser.ExpectTokenString( "baseframe" );
	parser.ExpectTokenString( "{" );
	for( int i = 0; i < numJoints; i++ )
	{
		idCQuat q;
		parser.Parse1DMatrix( 3, baseFrame[ i ].t.ToFloatPtr() );
		parser.Parse1DMatrix( 3, q.ToFloatPtr() );//baseFrame[ i ].q.ToFloatPtr() );
		baseFrame[ i ].q = q.ToQuat();//.w = baseFrame[ i ].q.CalcW();
		baseFrame[ i ].w = 0.0f;
	}
	parser.ExpectTokenString( "}" );

	// parse frames
	componentFrames.SetGranularity( 1 );
	componentFrames.SetNum( numAnimatedComponents * numFrames + JOINT_FRAME_PAD );
	componentFrames[numAnimatedComponents * numFrames + JOINT_FRAME_PAD - 1] = 0.0f;

	float* componentPtr = componentFrames.Ptr();
	for( int i = 0; i < numFrames; i++ )
	{
		parser.ExpectTokenString( "frame" );
		int num = parser.ParseInt();
		if( num != i )
		{
			parser.Error( "Expected frame number %d", i );
		}
		parser.ExpectTokenString( "{" );

		for( int j = 0; j < numAnimatedComponents; j++, componentPtr++ )
		{
			*componentPtr = parser.ParseFloat();
		}

		parser.ExpectTokenString( "}" );
	}

	// get total move delta
	if( !numAnimatedComponents )
	{
		totaldelta.Zero();
	}
	else
	{
		componentPtr = &componentFrames[ jointInfo[ 0 ].firstComponent ];
		if( jointInfo[ 0 ].animBits & ANIM_TX )
		{
			for( int i = 0; i < numFrames; i++ )
			{
				componentPtr[ numAnimatedComponents * i ] -= baseFrame[ 0 ].t.x;
			}
			totaldelta.x = componentPtr[ numAnimatedComponents * ( numFrames - 1 ) ];
			componentPtr++;
		}
		else
		{
			totaldelta.x = 0.0f;
		}
		if( jointInfo[ 0 ].animBits & ANIM_TY )
		{
			for( int i = 0; i < numFrames; i++ )
			{
				componentPtr[ numAnimatedComponents * i ] -= baseFrame[ 0 ].t.y;
			}
			totaldelta.y = componentPtr[ numAnimatedComponents * ( numFrames - 1 ) ];
			componentPtr++;
		}
		else
		{
			totaldelta.y = 0.0f;
		}
		if( jointInfo[ 0 ].animBits & ANIM_TZ )
		{
			for( int i = 0; i < numFrames; i++ )
			{
				componentPtr[ numAnimatedComponents * i ] -= baseFrame[ 0 ].t.z;
			}
			totaldelta.z = componentPtr[ numAnimatedComponents * ( numFrames - 1 ) ];
		}
		else
		{
			totaldelta.z = 0.0f;
		}
	}
	baseFrame[ 0 ].t.Zero();

	// we don't count last frame because it would cause a 1 frame pause at the end
	animLength = ( ( numFrames - 1 ) * 1000 + frameRate - 1 ) / frameRate;

	if( !RebuildJointHotFromJointInfo() )
	{
		parser.Error( "Animation '%s' exceeds joint/component limits (%d joints, %d components)", filename, numJoints, numAnimatedComponents );
	}

	if( binaryLoadAnim.GetBool() && !fileSystem->InProductionMode() )
	{
		if( !evaluatedFresh )
		{
			BC_EvaluateCacheFreshness( generatedFileName.c_str(), filename, NULL, false, -1, NULL, fresh );
			evaluatedFresh = true;
		}
		if( !fresh.suppressLooseWrite )
		{
			const ID_TIME_T writeTs = fresh.hasSource ? fresh.sourceTimestamp : ( ( sourceTimeStamp > 0 && sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) ? sourceTimeStamp : 0 );
			const uint64_t writeLen = fresh.hasSource ? fresh.sourceLength : 0ULL;
			idLib::Printf( "Writing %s\n", generatedFileName.c_str() );
			idStr writeErr;
			if( !WriteBinaryUBCToRelative( generatedFileName.c_str(), "fs_basepath", writeTs, writeLen, 0, &writeErr ) )
			{
				common->Warning( "idMD5Anim::LoadAnim: failed writing %s: %s", generatedFileName.c_str(), writeErr.c_str() );
			}
		}
	}

	// done
	return true;
}

/*
========================
idMD5Anim::LoadBinaryUBC
========================
*/
bool idMD5Anim::LoadBinaryUBC( idFile* file,
							   ID_TIME_T expectedDeclSourceTimeStamp,
							   bool checkDeclTimeStamp,
							   ID_TIME_T expectedSourceTimeStamp,
							   bool checkSourceTimeStamp,
							   idStr* outError )
{
	auto fail = [&]( const char* msg ) -> bool
	{
		if( outError != NULL )
		{
			*outError = msg;
		}
		Free();
		return false;
	};

	if( file == NULL )
	{
		return fail( "null idFile pointer" );
	}

	idBinContainerReader reader;
	if( !reader.OpenFromFile( file, BANM_UBC_ASSET_TYPE, BANM_UBC_FORMAT_VERSION, BANM_UBC_FORMAT_VERSION ) )
	{
		return fail( reader.GetLastError() );
	}

	if( checkSourceTimeStamp &&
		expectedSourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP &&
		expectedSourceTimeStamp != 0 &&
		reader.GetHeader().sourceTimestamp != ( int64_t )expectedSourceTimeStamp )
	{
		return fail( "sourceTimestamp mismatch" );
	}

	static const char* const kKnownSections[] = { "META", "STRS", "JHOT", "JHIE", "BNDS", "BASE", "COMP" };
	if( !reader.ValidateRequiredSections( kKnownSections, 7 ) )
	{
		return fail( reader.GetLastError() );
	}

	const int metaIdx = reader.FindSection( "META" );
	const int strsIdx = reader.FindSection( "STRS" );
	const int jhotIdx = reader.FindSection( "JHOT" );
	const int jhieIdx = reader.FindSection( "JHIE" );
	const int bndsIdx = reader.FindSection( "BNDS" );
	const int baseIdx = reader.FindSection( "BASE" );
	const int compIdx = reader.FindSection( "COMP" );
	if( metaIdx < 0 || strsIdx < 0 || jhotIdx < 0 || jhieIdx < 0 || bndsIdx < 0 || baseIdx < 0 || compIdx < 0 )
	{
		return fail( "missing required BANM section" );
	}

	// 1. Validate 'META' (exact 48 B)
	idBinSpanReader metaSpan;
	if( !reader.GetSectionSpanByIndex( metaIdx, metaSpan ) || metaSpan.Size() != sizeof( ubcAnimMeta_t ) )
	{
		return fail( "invalid META section size" );
	}
	ubcAnimMeta_t meta{};
	if( !metaSpan.ReadPOD( meta ) || metaSpan.Remaining() != 0 )
	{
		return fail( "failed reading META payload" );
	}

	if( checkDeclTimeStamp )
	{
		const int64_t normExpectedDecl = ( expectedDeclSourceTimeStamp > 0 && expectedDeclSourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP )
											 ? ( int64_t )expectedDeclSourceTimeStamp
											 : 0LL;
		if( meta.declSourceTimeStamp != normExpectedDecl )
		{
			return fail( "declSourceTimeStamp mismatch" );
		}
	}

	if( meta.numFrames <= 0 || meta.numFrames > BANM_MAX_FRAMES ||
		meta.frameRate <= 0 ||
		meta.numJoints <= 0 || meta.numJoints > BANM_MAX_JOINTS ||
		meta.numAnimatedComponents < 0 ||
		meta.numAnimatedComponents > BANM_MAX_COMPONENTS ||
		( int64_t )meta.numAnimatedComponents > ( int64_t )meta.numJoints * 6LL ||
		meta.jointFramePad < 1 || meta.jointFramePad > BANM_MAX_FRAME_PAD )
	{
		return fail( "META counts out of range" );
	}

	const int64_t expectedAnimLength = ( ( int64_t )( meta.numFrames - 1 ) * 1000LL + ( int64_t )meta.frameRate - 1LL ) / ( int64_t )meta.frameRate;
	if( ( int64_t )meta.animLength != expectedAnimLength )
	{
		return fail( "META animLength does not match frames and frameRate" );
	}
	if( !IsFiniteFloat3( meta.totaldelta ) )
	{
		return fail( "META totaldelta is non-finite" );
	}

	const uint64_t frameFloats64 = ( uint64_t )meta.numFrames * ( uint64_t )meta.numAnimatedComponents;
	if( frameFloats64 > BANM_MAX_COMP_FLOATS - ( uint64_t )meta.jointFramePad )
	{
		return fail( "COMP float count overflow" );
	}
	const uint64_t totalCompFloats64 = frameFloats64 + ( uint64_t )meta.jointFramePad;

	// 2. Validate 'STRS' (offset 0 == "", NUL-terminated at end)
	idBinSpanReader strsSpan;
	if( !reader.GetSectionSpanByIndex( strsIdx, strsSpan ) || strsSpan.Size() < 1 || strsSpan.Size() > BANM_MAX_STRS_BYTES )
	{
		return fail( "invalid STRS section size" );
	}
	const char* strsPtr = strsSpan.ReadArrayView<char>( ( uint32_t )strsSpan.Size(), 1 );
	if( strsPtr == nullptr || strsPtr[ 0 ] != '\0' || strsPtr[ strsSpan.Size() - 1 ] != '\0' )
	{
		return fail( "STRS pool missing leading or trailing NUL terminator" );
	}
	const uint32_t strsSizeU32 = ( uint32_t )strsSpan.Size();

	// 3. Validate 'JHOT' (4 B x numJoints)
	idBinSpanReader jhotSpan;
	if( !reader.GetSectionSpanByIndex( jhotIdx, jhotSpan ) ||
		jhotSpan.Size() != ( size_t )meta.numJoints * sizeof( ubcAnimJointHot_t ) )
	{
		return fail( "invalid JHOT section size" );
	}
	const ubcAnimJointHot_t* jhotPtr = jhotSpan.ReadArrayView<ubcAnimJointHot_t>( ( uint32_t )meta.numJoints, 4 );
	if( jhotPtr == nullptr )
	{
		return fail( "JHOT alignment/bounds check failed" );
	}
	for( int i = 0; i < meta.numJoints; ++i )
	{
		if( ( jhotPtr[ i ].animBits & ~63u ) != 0u )
		{
			return fail( "JHOT animBits out of range" );
		}
		const uint32_t popcnt = ( uint32_t )CountAnimBits( jhotPtr[ i ].animBits );
		if( ( uint32_t )jhotPtr[ i ].firstComponent + popcnt > ( uint32_t )meta.numAnimatedComponents )
		{
			return fail( "JHOT firstComponent + popcount(animBits) exceeds numAnimatedComponents" );
		}
	}

	// 4. Validate 'JHIE' (8 B x numJoints)
	idBinSpanReader jhieSpan;
	if( !reader.GetSectionSpanByIndex( jhieIdx, jhieSpan ) ||
		jhieSpan.Size() != ( size_t )meta.numJoints * sizeof( ubcAnimJointHie_t ) )
	{
		return fail( "invalid JHIE section size" );
	}
	const ubcAnimJointHie_t* jhiePtr = jhieSpan.ReadArrayView<ubcAnimJointHie_t>( ( uint32_t )meta.numJoints, 4 );
	if( jhiePtr == nullptr )
	{
		return fail( "JHIE alignment/bounds check failed" );
	}
	for( int i = 0; i < meta.numJoints; ++i )
	{
		const int16_t p = jhiePtr[ i ].parentNum;
		if( ( i == 0 ) ? ( p != -1 ) : ( p < -1 || p >= i ) )
		{
			return fail( "JHIE parentNum out of hierarchy order" );
		}
		const uint32_t nameOff = jhiePtr[ i ].nameStrOff;
		if( nameOff >= strsSizeU32 || strsPtr[ nameOff ] == '\0' )
		{
			return fail( "JHIE nameStrOff out of range or empty" );
		}
	}

	// 5. Validate 'BNDS' (24 B x numFrames)
	idBinSpanReader bndsSpan;
	if( !reader.GetSectionSpanByIndex( bndsIdx, bndsSpan ) ||
		bndsSpan.Size() != ( size_t )meta.numFrames * sizeof( idBounds ) )
	{
		return fail( "invalid BNDS section size" );
	}
	const idBounds* bndsPtr = bndsSpan.ReadArrayView<idBounds>( ( uint32_t )meta.numFrames, 4 );
	if( bndsPtr == nullptr )
	{
		return fail( "BNDS alignment/bounds check failed" );
	}
	for( int f = 0; f < meta.numFrames; ++f )
	{
		if( !IsFiniteFloat3( bndsPtr[ f ][ 0 ].ToFloatPtr() ) || !IsFiniteFloat3( bndsPtr[ f ][ 1 ].ToFloatPtr() ) )
		{
			return fail( "BNDS contains non-finite value" );
		}
	}

	// 6. Validate 'BASE' (32 B x numJoints)
	idBinSpanReader baseSpan;
	if( !reader.GetSectionSpanByIndex( baseIdx, baseSpan ) ||
		baseSpan.Size() != ( size_t )meta.numJoints * sizeof( idJointQuat ) )
	{
		return fail( "invalid BASE section size" );
	}
	const idJointQuat* basePtr = baseSpan.ReadArrayView<idJointQuat>( ( uint32_t )meta.numJoints, 16 );
	if( basePtr == nullptr )
	{
		return fail( "BASE alignment/bounds check failed" );
	}
	for( int i = 0; i < meta.numJoints; ++i )
	{
		const idJointQuat& jq = basePtr[ i ];
		if( !std::isfinite( jq.q.x ) || !std::isfinite( jq.q.y ) || !std::isfinite( jq.q.z ) || !std::isfinite( jq.q.w ) ||
			!IsFiniteFloat3( jq.t.ToFloatPtr() ) || !std::isfinite( jq.w ) )
		{
			return fail( "BASE contains non-finite joint quaternion" );
		}
	}

	// 7. Validate 'COMP' (4 B x (numFrames * numAnimatedComponents + jointFramePad), 64-B aligned)
	idBinSpanReader compSpan;
	if( !reader.GetSectionSpanByIndex( compIdx, compSpan ) ||
		compSpan.Size() != ( size_t )( totalCompFloats64 * sizeof( float ) ) )
	{
		return fail( "invalid COMP section size" );
	}
	const float* compPtr = compSpan.ReadArrayView<float>( ( uint32_t )totalCompFloats64, 64 );
	if( compPtr == nullptr )
	{
		return fail( "COMP alignment/bounds check failed" );
	}

	// Capture section offsets before detaching slab (zero heap allocations from here!)
	const uint64_t bndsOff = reader.GetSection( bndsIdx ).offset;
	const uint64_t jhotOff = reader.GetSection( jhotIdx ).offset;
	const uint64_t jhieOff = reader.GetSection( jhieIdx ).offset;
	const uint64_t strsOff = reader.GetSection( strsIdx ).offset;
	const uint64_t baseOff = reader.GetSection( baseIdx ).offset;
	const uint64_t compOff = reader.GetSection( compIdx ).offset;

	Free();

	if( !reader.DetachSlab( binarySlab ) || binarySlab.Data() == NULL )
	{
		return fail( "failed to detach UBC1 slab" );
	}

	const byte* slabBase    = binarySlab.Data();
	numFrames               = meta.numFrames;
	frameRate               = meta.frameRate;
	animLength              = meta.animLength;
	numJoints               = meta.numJoints;
	numAnimatedComponents   = meta.numAnimatedComponents;
	totaldelta.Set( meta.totaldelta[ 0 ], meta.totaldelta[ 1 ], meta.totaldelta[ 2 ] );

	slabBounds              = reinterpret_cast<const idBounds*>( slabBase + bndsOff );
	slabJointHot            = reinterpret_cast<const ubcAnimJointHot_t*>( slabBase + jhotOff );
	slabJointHie            = reinterpret_cast<const ubcAnimJointHie_t*>( slabBase + jhieOff );
	slabStrs                = reinterpret_cast<const char*>( slabBase + strsOff );
	slabStrsSize            = strsSizeU32;
	slabBaseFrame           = reinterpret_cast<const idJointQuat*>( slabBase + baseOff );
	slabComponentFrames     = reinterpret_cast<const float*>( slabBase + compOff );

	return true;
}

/*
========================
idMD5Anim::LoadBinaryLegacyV101
========================
*/
bool idMD5Anim::LoadBinaryLegacyV101( idFile* file, bool checkTimeStamp, ID_TIME_T sourceTimeStamp )
{
	if( file == NULL )
	{
		return false;
	}

	Free();

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) || magic != B_ANIM_MD5_MAGIC )
	{
		return false;
	}

	ID_TIME_T loadedTimeStamp = 0;
	if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( loadedTimeStamp ) )
	{
		common->Warning( "binary anim %s: cut short in its header: the cache is not used", file->GetName() );
		return false;
	}
	file->ReadBig( loadedTimeStamp );

	// RB: source might be from .resources, so we ignore the time stamp and assume a release build
	if( checkTimeStamp && !fileSystem->InProductionMode() && ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 ) && ( sourceTimeStamp != loadedTimeStamp ) )
	{
		return false;
	}
	// RB end

	// P2-1: what the text parser refuses, the binary copy must not bring in, and every count and index is validated
	// against the remaining file bytes before allocating or reading.
	auto readAnim = [&]() -> const char*
	{
		if( CacheFile_BytesLeft( file ) < 5 * 4 )
		{
			return "cut short in its header";
		}
		file->ReadBig( numFrames );
		file->ReadBig( frameRate );
		file->ReadBig( animLength );
		file->ReadBig( numJoints );
		file->ReadBig( numAnimatedComponents );
		if( ( frameRate <= 0 ) || ( numFrames <= 0 ) || ( numFrames > BANM_MAX_FRAMES ) ||
			( numJoints <= 0 ) || ( numJoints > 256 ) ||
			( numAnimatedComponents < 0 ) || ( numAnimatedComponents > numJoints * 6 ) )
		{
			return "a header value out of range";
		}
		if( animLength != ( int )( ( ( int64 )( numFrames - 1 ) * 1000 + frameRate - 1 ) / frameRate ) )
		{
			return "a length that is not its frames'";
		}

		int num = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its bounds";
		}
		file->ReadBig( num );
		if( num != numFrames || !CacheFile_Fits( file, num, sizeof( idBounds ), num ) )
		{
			return "bounds of another frame count";
		}
		bounds.SetNum( num );
		for( int i = 0; i < num; i++ )
		{
			idBounds& b = bounds[i];
			file->ReadBig( b[0] );
			file->ReadBig( b[1] );
			if( !IsFiniteFloat3( b[0].ToFloatPtr() ) || !IsFiniteFloat3( b[1].ToFloatPtr() ) )
			{
				return "non-finite bounds";
			}
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its joints";
		}
		file->ReadBig( num );
		if( num != numJoints || !CacheFile_Fits( file, num, 4 + 3 * 4, num ) )
		{
			return "joints of another count";
		}
		jointInfo.SetNum( num );
		jointHot.SetNum( num );
		for( int i = 0; i < num; i++ )
		{
			jointAnimInfo_t& j = jointInfo[i];

			idStr jointName;
			if( !CacheFile_ReadString( file, jointName, 1024 ) || jointName.IsEmpty() || CacheFile_BytesLeft( file ) < 3 * 4 )
			{
				return "a joint name out of range";
			}
			j.nameIndex = animationLib.JointIndex( jointName.c_str() );

			file->ReadBig( j.parentNum );
			file->ReadBig( j.animBits );
			file->ReadBig( j.firstComponent );

			const int componentsOfJoint = ( j.animBits >= 0 && j.animBits <= 63 ) ? CountAnimBits( ( uint8_t )j.animBits ) : 0;
			if( ( i == 0 ) ? ( j.parentNum != -1 ) : ( j.parentNum < 0 || j.parentNum >= i ) )
			{
				return "a joint parent out of order";
			}
			// (avoid signed overflow in firstComponent + componentsOfJoint)
			if( j.animBits < 0 || j.animBits > ( ANIM_TX | ANIM_TY | ANIM_TZ | ANIM_QX | ANIM_QY | ANIM_QZ ) || j.firstComponent < 0
					|| j.firstComponent > numAnimatedComponents - componentsOfJoint )
			{
				return "a joint's components out of range";
			}
			jointHot[ i ].animBits       = ( uint8_t )j.animBits;
			jointHot[ i ].pad            = 0;
			jointHot[ i ].firstComponent = ( uint16_t )j.firstComponent;
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its base frame";
		}
		file->ReadBig( num );
		if( num != numJoints || !CacheFile_Fits( file, num, 7 * sizeof( float ), num ) )
		{
			return "a base frame of another joint count";
		}
		baseFrame.SetNum( num );
		for( int i = 0; i < num; i++ )
		{
			idJointQuat& j = baseFrame[i];
			file->ReadBig( j.q.x );
			file->ReadBig( j.q.y );
			file->ReadBig( j.q.z );
			file->ReadBig( j.q.w );
			file->ReadVec3( j.t );
			j.w = 0.0f;
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its frames";
		}
		file->ReadBig( num );
		if( ( int64 )num != ( int64 )numFrames * numAnimatedComponents
				|| !CacheFile_Fits( file, ( int64 )num + JOINT_FRAME_PAD, sizeof( float ), ( int64 )num + JOINT_FRAME_PAD ) )
		{
			return "frames of another size";
		}
		componentFrames.SetNum( num + JOINT_FRAME_PAD );
		for( int i = 0; i < componentFrames.Num(); i++ )
		{
			file->ReadFloat( componentFrames[i] );
		}

		//file->ReadString( name );
		if( CacheFile_BytesLeft( file ) < ( int64 )( 3 * sizeof( float ) ) )
		{
			return "cut short at its end";
		}
		file->ReadVec3( totaldelta );
		if( !IsFiniteFloat3( totaldelta.ToFloatPtr() ) )
		{
			return "non-finite totaldelta";
		}
		//file->ReadBig( ref_count );
		return NULL;
	};

	const char* refusal = readAnim();
	if( refusal != NULL )
	{
		common->Warning( "binary anim %s: %s: the cache is not used", file->GetName(), refusal );
		Free();
		return false;
	}

	return true;
}

/*
========================
idMD5Anim::LoadBinary
========================
*/
bool idMD5Anim::LoadBinary( idFile* file, ID_TIME_T sourceTimeStamp )
{
	if( file == NULL )
	{
		return false;
	}

	bool startsWithUbc = false;
	int64 memLen = 0;
	const byte* memPtr = file->GetMemoryBuffer( &memLen );
	if( memPtr != NULL )
	{
		startsWithUbc = ( memLen >= 4 && memcmp( memPtr, UBC_MAGIC, 4 ) == 0 );
	}
	else
	{
		byte sniff[4] = {};
		if( file->Read( sniff, 4 ) == 4 && memcmp( sniff, UBC_MAGIC, 4 ) == 0 )
		{
			startsWithUbc = true;
		}
		file->Seek64( 0, FS_SEEK_SET );
	}

	if( startsWithUbc )
	{
		const bool checkSrcTs = ( fileSystem != NULL && !fileSystem->InProductionMode() &&
								  sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP && sourceTimeStamp != 0 );
		idStr err;
		if( !LoadBinaryUBC( file, 0, false, sourceTimeStamp, checkSrcTs, &err ) )
		{
			if( !err.IsEmpty() && err.Find( "sourceTimestamp" ) < 0 )
			{
				common->Warning( "binary anim %s: %s: the cache is not used", file->GetName(), err.c_str() );
			}
			return false;
		}
		return true;
	}

	return LoadBinaryLegacyV101( file, true, sourceTimeStamp );
}

/*
========================
idMD5Anim::WriteBinaryUBCFromRaw
========================
*/
bool idMD5Anim::WriteBinaryUBCFromRaw( idBinContainerWriter& writer, const ubcAnimWriteInput_t& in, idStr* outError )
{
	auto fail = [&]( const char* msg ) -> bool
	{
		if( outError != NULL )
		{
			*outError = msg;
		}
		return false;
	};

	if( !writer.IsOpen() )
	{
		return fail( "idBinContainerWriter is not open" );
	}
	if( in.numFrames <= 0 || in.numFrames > BANM_MAX_FRAMES ||
		in.frameRate <= 0 ||
		in.numJoints <= 0 || in.numJoints > BANM_MAX_JOINTS ||
		in.numAnimatedComponents < 0 || in.numAnimatedComponents > BANM_MAX_COMPONENTS ||
		( int64_t )in.numAnimatedComponents > ( int64_t )in.numJoints * 6LL ||
		in.jointFramePad < 1 || in.jointFramePad > BANM_MAX_FRAME_PAD )
	{
		return fail( "BANM write counts exceed wire limits" );
	}
	if( in.bounds == NULL || in.jointNames == NULL || in.jointParents == NULL ||
		in.jointAnimBits == NULL || in.jointFirstComp == NULL ||
		in.baseFrame == NULL || in.componentFrames == NULL )
	{
		return fail( "BANM write input contains null pointer" );
	}

	const uint64_t frameFloats64 = ( uint64_t )in.numFrames * ( uint64_t )in.numAnimatedComponents;
	if( frameFloats64 > BANM_MAX_COMP_FLOATS - ( uint64_t )in.jointFramePad )
	{
		return fail( "BANM component frame float count overflow" );
	}
	const uint64_t totalCompFloats64 = frameFloats64 + ( uint64_t )in.jointFramePad;

	// Build deterministic 'STRS' (offset 0 = ""), 'JHOT' (4 B/joint), and 'JHIE' (8 B/joint)
	std::vector<char> strs;
	strs.reserve( ( size_t )in.numJoints * 24u + 1u );
	strs.push_back( '\0' );

	std::vector<ubcAnimJointHot_t> jhot( ( size_t )in.numJoints );
	std::vector<ubcAnimJointHie_t> jhie( ( size_t )in.numJoints );

	for( int i = 0; i < in.numJoints; ++i )
	{
		const int p = in.jointParents[ i ];
		if( p < -1 || p > BANM_MAX_JOINTS || ( ( i == 0 ) ? ( p != -1 ) : ( p >= i ) ) )
		{
			return fail( "BANM write joint parent out of range" );
		}
		const int bits = in.jointAnimBits[ i ];
		const int firstComp = in.jointFirstComp[ i ];
		if( bits < 0 || bits > 63 || firstComp < 0 || firstComp > BANM_MAX_COMPONENTS )
		{
			return fail( "BANM write joint animBits/firstComponent out of range" );
		}
		const uint32_t popcnt = ( uint32_t )CountAnimBits( ( uint8_t )bits );
		if( ( uint32_t )firstComp + popcnt > ( uint32_t )in.numAnimatedComponents )
		{
			return fail( "BANM write joint component range exceeds numAnimatedComponents" );
		}

		const char* jname = in.jointNames[ i ];
		if( jname == NULL || jname[ 0 ] == '\0' )
		{
			return fail( "BANM write joint name is empty" );
		}
		const size_t nameLen = strlen( jname );
		if( strs.size() + nameLen + 1u > ( size_t )BANM_MAX_STRS_BYTES )
		{
			return fail( "BANM STRS pool exceeds limit" );
		}
		const uint32_t nameOff = ( uint32_t )strs.size();
		strs.insert( strs.end(), jname, jname + nameLen );
		strs.push_back( '\0' );

		jhot[ ( size_t )i ].animBits       = ( uint8_t )bits;
		jhot[ ( size_t )i ].pad            = 0;
		jhot[ ( size_t )i ].firstComponent = ( uint16_t )firstComp;

		jhie[ ( size_t )i ].nameStrOff     = nameOff;
		jhie[ ( size_t )i ].parentNum      = ( int16_t )p;
		jhie[ ( size_t )i ].pad            = 0;
	}

	const int64_t normSrcTs = ( in.sourceTimeStamp > 0 && in.sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP )
								  ? ( int64_t )in.sourceTimeStamp
								  : 0LL;
	const int64_t normDeclTs = ( in.declSourceTimeStamp > 0 && in.declSourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP )
								   ? ( int64_t )in.declSourceTimeStamp
								   : 0LL;
	writer.SetMetadata( 0u, 0ULL, normSrcTs, in.sourceLength, 0u );

	// 1. 'META' (48 B)
	ubcAnimMeta_t meta{};
	meta.numFrames             = in.numFrames;
	meta.frameRate             = in.frameRate;
	meta.animLength            = in.animLength;
	meta.numJoints             = in.numJoints;
	meta.numAnimatedComponents = in.numAnimatedComponents;
	meta.jointFramePad         = in.jointFramePad;
	meta.totaldelta[ 0 ]       = in.totaldelta.x;
	meta.totaldelta[ 1 ]       = in.totaldelta.y;
	meta.totaldelta[ 2 ]       = in.totaldelta.z;
	meta.animFlags             = in.animFlags;
	meta.declSourceTimeStamp   = normDeclTs;

	const uint16_t secReqFlags = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
	if( !writer.WriteSection( "META", &meta, sizeof( meta ), 1, secReqFlags, 1 ) )
	{
		return fail( writer.GetLastError() );
	}

	// 2. 'STRS'
	if( !writer.WriteSection( "STRS", strs.data(), ( uint64_t )strs.size(), 1, secReqFlags, 0 ) )
	{
		return fail( writer.GetLastError() );
	}

	// 3. 'JHOT'
	if( !writer.WriteSection( "JHOT", jhot.data(), ( uint64_t )jhot.size() * sizeof( ubcAnimJointHot_t ), 1, secReqFlags, ( uint32_t )in.numJoints ) )
	{
		return fail( writer.GetLastError() );
	}

	// 4. 'JHIE'
	if( !writer.WriteSection( "JHIE", jhie.data(), ( uint64_t )jhie.size() * sizeof( ubcAnimJointHie_t ), 1, secReqFlags, ( uint32_t )in.numJoints ) )
	{
		return fail( writer.GetLastError() );
	}

	// 5. 'BNDS'
	if( !writer.WriteSection( "BNDS", in.bounds, ( uint64_t )in.numFrames * sizeof( idBounds ), 1, secReqFlags, ( uint32_t )in.numFrames ) )
	{
		return fail( writer.GetLastError() );
	}

	// 6. 'BASE' (explicitly zero w = 0.0f for every joint so zero undefined bytes hit disk)
	if( !writer.BeginSection( "BASE", 1, secReqFlags, ( uint32_t )in.numJoints ) )
	{
		return fail( writer.GetLastError() );
	}
	for( int i = 0; i < in.numJoints; ++i )
	{
		const idJointQuat& src = in.baseFrame[ i ];
		const float raw[ 8 ] = { src.q.x, src.q.y, src.q.z, src.q.w, src.t.x, src.t.y, src.t.z, 0.0f };
		if( !writer.WriteSectionBytes( raw, sizeof( raw ) ) )
		{
			return fail( writer.GetLastError() );
		}
	}
	if( !writer.EndSection() )
	{
		return fail( writer.GetLastError() );
	}

	// 7. 'COMP' (64-B aligned, UBC_SEC_FLAG_BULK_MEDIA, trailing pad float(s) explicitly 0.0f)
	const uint16_t compFlags = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64;
	if( !writer.BeginSection( "COMP", 1, compFlags, ( uint32_t )totalCompFloats64 ) )
	{
		return fail( writer.GetLastError() );
	}
	if( frameFloats64 > 0 && !writer.WriteSectionBytes( in.componentFrames, frameFloats64 * sizeof( float ) ) )
	{
		return fail( writer.GetLastError() );
	}
	const float zeroPad = 0.0f;
	for( int p = 0; p < in.jointFramePad; ++p )
	{
		if( !writer.WriteSectionBytes( &zeroPad, sizeof( zeroPad ) ) )
		{
			return fail( writer.GetLastError() );
		}
	}
	if( !writer.EndSection() )
	{
		return fail( writer.GetLastError() );
	}

	return true;
}

/*
========================
idMD5Anim::WriteBinaryUBCToMemory
========================
*/
bool idMD5Anim::WriteBinaryUBCToMemory( idFile_Memory* targetMemFile, const ubcAnimWriteInput_t& in, idStr* outError )
{
	if( targetMemFile == NULL )
	{
		if( outError != NULL )
		{
			*outError = "null targetMemFile";
		}
		return false;
	}

	const uint64_t frameFloats = ( in.numFrames > 0 && in.numAnimatedComponents >= 0 )
									 ? ( ( uint64_t )in.numFrames * ( uint64_t )in.numAnimatedComponents )
									 : 0ULL;
	const uint64_t estBytes = 1024ULL
							+ ( uint64_t )Max( in.numFrames, 0 ) * sizeof( idBounds )
							+ ( uint64_t )Max( in.numJoints, 0 ) * 64ULL
							+ ( frameFloats + ( uint64_t )Max( in.jointFramePad, 1 ) ) * sizeof( float );

	idBinContainerWriter writer;
	if( !writer.BeginMemory( targetMemFile, BANM_UBC_ASSET_TYPE, BANM_UBC_FORMAT_VERSION, 7,
							 BANM_CONTAINER_FLAGS, ( size_t )Min<uint64_t>( estBytes, 64ULL * 1024ULL * 1024ULL ) ) )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}

	if( !WriteBinaryUBCFromRaw( writer, in, outError ) )
	{
		writer.Abort();
		return false;
	}

	if( !writer.Commit() )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}

	targetMemFile->MakeReadOnly();
	return true;
}

/*
========================
idMD5Anim::WriteBinaryUBCToRelative (static)
========================
*/
bool idMD5Anim::WriteBinaryUBCToRelative( const char* generatedRelPath, const char* basePath, const ubcAnimWriteInput_t& in, idStr* outError )
{
	idBinContainerWriter writer;
	if( !writer.BeginRelative( generatedRelPath, basePath, BANM_UBC_ASSET_TYPE, BANM_UBC_FORMAT_VERSION, 7,
							   BANM_CONTAINER_FLAGS, false ) )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}

	if( !WriteBinaryUBCFromRaw( writer, in, outError ) )
	{
		writer.Abort();
		return false;
	}

	if( !writer.Commit() )
	{
		if( outError != NULL )
		{
			*outError = writer.GetLastError();
		}
		return false;
	}

	return true;
}

/*
========================
idMD5Anim::WriteBinaryUBCToRelative (member)
========================
*/
bool idMD5Anim::WriteBinaryUBCToRelative( const char* generatedRelPath,
										  const char* basePath,
										  ID_TIME_T sourceTimeStamp,
										  uint64_t sourceLength,
										  ID_TIME_T declSourceTimeStamp,
										  idStr* outError ) const
{
	if( numFrames <= 0 || numJoints <= 0 || BoundsPtr() == NULL || JointHotPtr() == NULL || BaseFramePtr() == NULL || ComponentFramesPtr() == NULL )
	{
		if( outError != NULL )
		{
			*outError = "idMD5Anim has no loaded data to serialize";
		}
		return false;
	}

	std::vector<const char*> jNames( ( size_t )numJoints );
	std::vector<int> jParents( ( size_t )numJoints );
	std::vector<int> jBits( ( size_t )numJoints );
	std::vector<int> jFirst( ( size_t )numJoints );
	const ubcAnimJointHot_t* hot = JointHotPtr();
	for( int i = 0; i < numJoints; ++i )
	{
		jNames[ ( size_t )i ]   = JointName( i );
		jParents[ ( size_t )i ] = JointParent( i );
		jBits[ ( size_t )i ]    = ( int )hot[ i ].animBits;
		jFirst[ ( size_t )i ]   = ( int )hot[ i ].firstComponent;
	}

	ubcAnimWriteInput_t in{};
	in.numFrames             = numFrames;
	in.frameRate             = frameRate;
	in.animLength            = animLength;
	in.numJoints             = numJoints;
	in.numAnimatedComponents = numAnimatedComponents;
	in.jointFramePad         = JOINT_FRAME_PAD;
	in.totaldelta            = totaldelta;
	in.animFlags             = 0;
	in.bounds                = BoundsPtr();
	in.jointNames            = jNames.data();
	in.jointParents          = jParents.data();
	in.jointAnimBits         = jBits.data();
	in.jointFirstComp        = jFirst.data();
	in.baseFrame             = BaseFramePtr();
	in.componentFrames       = ComponentFramesPtr();
	in.sourceTimeStamp       = sourceTimeStamp;
	in.sourceLength          = sourceLength;
	in.declSourceTimeStamp   = declSourceTimeStamp;

	return WriteBinaryUBCToRelative( generatedRelPath, basePath, in, outError );
}

/*
========================
idMD5Anim::WriteBinaryUBC
========================
*/
bool idMD5Anim::WriteBinaryUBC( idFile* file, ID_TIME_T sourceTimeStamp, uint64_t sourceLength, ID_TIME_T declSourceTimeStamp ) const
{
	if( file == NULL || numFrames <= 0 || numJoints <= 0 ||
		BoundsPtr() == NULL || JointHotPtr() == NULL || BaseFramePtr() == NULL || ComponentFramesPtr() == NULL )
	{
		return false;
	}

	std::vector<const char*> jNames( ( size_t )numJoints );
	std::vector<int> jParents( ( size_t )numJoints );
	std::vector<int> jBits( ( size_t )numJoints );
	std::vector<int> jFirst( ( size_t )numJoints );
	const ubcAnimJointHot_t* hot = JointHotPtr();
	for( int i = 0; i < numJoints; ++i )
	{
		jNames[ ( size_t )i ]   = JointName( i );
		jParents[ ( size_t )i ] = JointParent( i );
		jBits[ ( size_t )i ]    = ( int )hot[ i ].animBits;
		jFirst[ ( size_t )i ]   = ( int )hot[ i ].firstComponent;
	}

	ubcAnimWriteInput_t in{};
	in.numFrames             = numFrames;
	in.frameRate             = frameRate;
	in.animLength            = animLength;
	in.numJoints             = numJoints;
	in.numAnimatedComponents = numAnimatedComponents;
	in.jointFramePad         = JOINT_FRAME_PAD;
	in.totaldelta            = totaldelta;
	in.animFlags             = 0;
	in.bounds                = BoundsPtr();
	in.jointNames            = jNames.data();
	in.jointParents          = jParents.data();
	in.jointAnimBits         = jBits.data();
	in.jointFirstComp        = jFirst.data();
	in.baseFrame             = BaseFramePtr();
	in.componentFrames       = ComponentFramesPtr();
	in.sourceTimeStamp       = sourceTimeStamp;
	in.sourceLength          = sourceLength;
	in.declSourceTimeStamp   = declSourceTimeStamp;

	idFile_Memory mem( "banm_write_mem" );
	if( !WriteBinaryUBCToMemory( &mem, in ) )
	{
		return false;
	}

	const byte* p = ( const byte* )mem.GetDataPtr();
	int64 rem = mem.Length64();
	while( rem > 0 )
	{
		const int chunk = ( rem > ( int64 )0x40000000LL ) ? ( int )0x40000000 : ( int )rem;
		if( file->Write( p, chunk ) != chunk )
		{
			return false;
		}
		p += chunk;
		rem -= chunk;
	}
	return true;
}

/*
========================
idMD5Anim::WriteBinary
========================
*/
void idMD5Anim::WriteBinary( idFile* file, ID_TIME_T sourceTimeStamp )
{
	( void )WriteBinaryUBC( file, sourceTimeStamp, 0, 0 );
}

/*
====================
idMD5Anim::IncreaseRefs
====================
*/
void idMD5Anim::IncreaseRefs() const
{
	ref_count++;
}

/*
====================
idMD5Anim::DecreaseRefs
====================
*/
void idMD5Anim::DecreaseRefs() const
{
	ref_count--;
}

/*
====================
idMD5Anim::NumRefs
====================
*/
int idMD5Anim::NumRefs() const
{
	return ref_count;
}

/*
====================
idMD5Anim::GetFrameBlend
====================
*/
void idMD5Anim::GetFrameBlend( int framenum, frameBlend_t& frame ) const
{
	frame.cycleCount	= 0;
	frame.backlerp		= 0.0f;
	frame.frontlerp		= 1.0f;

	// frame 1 is first frame
	framenum--;
	if( framenum < 0 )
	{
		framenum = 0;
	}
	else if( framenum >= numFrames )
	{
		framenum = numFrames - 1;
	}

	frame.frame1 = framenum;
	frame.frame2 = framenum;
}

/*
====================
idMD5Anim::ConvertTimeToFrame
====================
*/
void idMD5Anim::ConvertTimeToFrame( int time, int cyclecount, frameBlend_t& frame ) const
{
	// in 64 bits: a one-shot anim held at its end keeps a growing time ( AnimTime wraps looping blends only ), and
	// time * frameRate passes 2^31 after 24.9 hours at 24 fps, which gave frames before the anim's start
	int64 frameTime;
	int64 frameNum;

	if( numFrames <= 1 )
	{
		frame.frame1		= 0;
		frame.frame2		= 0;
		frame.backlerp		= 0.0f;
		frame.frontlerp		= 1.0f;
		frame.cycleCount	= 0;
		return;
	}

	if( time <= 0 )
	{
		frame.frame1		= 0;
		frame.frame2		= 1;
		frame.backlerp		= 0.0f;
		frame.frontlerp		= 1.0f;
		frame.cycleCount	= 0;
		return;
	}

	frameTime			= ( int64 )time * frameRate;
	frameNum			= frameTime / 1000;
	frame.cycleCount	= ( int )( frameNum / ( numFrames - 1 ) );

	if( ( cyclecount > 0 ) && ( frame.cycleCount >= cyclecount ) )
	{
		frame.cycleCount	= cyclecount - 1;
		frame.frame1		= numFrames - 1;
		frame.frame2		= frame.frame1;
		frame.backlerp		= 0.0f;
		frame.frontlerp		= 1.0f;
		return;
	}

	frame.frame1 = ( int )( frameNum % ( numFrames - 1 ) );
	frame.frame2 = frame.frame1 + 1;
	if( frame.frame2 >= numFrames )
	{
		frame.frame2 = 0;
	}

	frame.backlerp	= ( frameTime % 1000 ) * 0.001f;
	frame.frontlerp	= 1.0f - frame.backlerp;
}

/*
====================
idMD5Anim::GetOrigin
====================
*/
void idMD5Anim::GetOrigin( idVec3& offset, int time, int cyclecount ) const
{
	const idJointQuat* basePtr = BaseFramePtr();
	const ubcAnimJointHot_t* hotPtr = JointHotPtr();
	offset = basePtr[ 0 ].t;
	const int animBits = hotPtr[ 0 ].animBits;
	if( !( animBits & ( ANIM_TX | ANIM_TY | ANIM_TZ ) ) )
	{
		// just use the baseframe
		return;
	}

	frameBlend_t frame;
	ConvertTimeToFrame( time, cyclecount, frame );

	const float* compPtr = ComponentFramesPtr();
	const float* componentPtr1 = compPtr + ( size_t )numAnimatedComponents * ( size_t )frame.frame1 + hotPtr[ 0 ].firstComponent;
	const float* componentPtr2 = compPtr + ( size_t )numAnimatedComponents * ( size_t )frame.frame2 + hotPtr[ 0 ].firstComponent;

	if( animBits & ANIM_TX )
	{
		offset.x = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
		componentPtr1++;
		componentPtr2++;
	}

	if( animBits & ANIM_TY )
	{
		offset.y = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
		componentPtr1++;
		componentPtr2++;
	}

	if( animBits & ANIM_TZ )
	{
		offset.z = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
	}

	if( frame.cycleCount )
	{
		offset += totaldelta * ( float )frame.cycleCount;
	}
}

/*
====================
idMD5Anim::GetOriginRotation
====================
*/
void idMD5Anim::GetOriginRotation( idQuat& rotation, int time, int cyclecount ) const
{
	const idJointQuat* basePtr = BaseFramePtr();
	const ubcAnimJointHot_t* hotPtr = JointHotPtr();
	const int animBits = hotPtr[ 0 ].animBits;
	if( !( animBits & ( ANIM_QX | ANIM_QY | ANIM_QZ ) ) )
	{
		// just use the baseframe
		rotation = basePtr[ 0 ].q;
		return;
	}

	frameBlend_t frame;
	ConvertTimeToFrame( time, cyclecount, frame );

	const float* compPtr = ComponentFramesPtr();
	const float* jointframe1 = compPtr + ( size_t )numAnimatedComponents * ( size_t )frame.frame1 + hotPtr[ 0 ].firstComponent;
	const float* jointframe2 = compPtr + ( size_t )numAnimatedComponents * ( size_t )frame.frame2 + hotPtr[ 0 ].firstComponent;

	if( animBits & ANIM_TX )
	{
		jointframe1++;
		jointframe2++;
	}

	if( animBits & ANIM_TY )
	{
		jointframe1++;
		jointframe2++;
	}

	if( animBits & ANIM_TZ )
	{
		jointframe1++;
		jointframe2++;
	}

	idQuat q1;
	idQuat q2;

	switch( animBits & ( ANIM_QX | ANIM_QY | ANIM_QZ ) )
	{
		case ANIM_QX:
			q1.x = jointframe1[0];
			q2.x = jointframe2[0];
			q1.y = basePtr[ 0 ].q.y;
			q2.y = q1.y;
			q1.z = basePtr[ 0 ].q.z;
			q2.z = q1.z;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QY:
			q1.y = jointframe1[0];
			q2.y = jointframe2[0];
			q1.x = basePtr[ 0 ].q.x;
			q2.x = q1.x;
			q1.z = basePtr[ 0 ].q.z;
			q2.z = q1.z;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QZ:
			q1.z = jointframe1[0];
			q2.z = jointframe2[0];
			q1.x = basePtr[ 0 ].q.x;
			q2.x = q1.x;
			q1.y = basePtr[ 0 ].q.y;
			q2.y = q1.y;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QX|ANIM_QY:
			q1.x = jointframe1[0];
			q1.y = jointframe1[1];
			q2.x = jointframe2[0];
			q2.y = jointframe2[1];
			q1.z = basePtr[ 0 ].q.z;
			q2.z = q1.z;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QX|ANIM_QZ:
			q1.x = jointframe1[0];
			q1.z = jointframe1[1];
			q2.x = jointframe2[0];
			q2.z = jointframe2[1];
			q1.y = basePtr[ 0 ].q.y;
			q2.y = q1.y;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QY|ANIM_QZ:
			q1.y = jointframe1[0];
			q1.z = jointframe1[1];
			q2.y = jointframe2[0];
			q2.z = jointframe2[1];
			q1.x = basePtr[ 0 ].q.x;
			q2.x = q1.x;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QX|ANIM_QY|ANIM_QZ:
			q1.x = jointframe1[0];
			q1.y = jointframe1[1];
			q1.z = jointframe1[2];
			q2.x = jointframe2[0];
			q2.y = jointframe2[1];
			q2.z = jointframe2[2];
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
	}

	rotation.Slerp( q1, q2, frame.backlerp );
}

/*
====================
idMD5Anim::GetBounds
====================
*/
void idMD5Anim::GetBounds( idBounds& bnds, int time, int cyclecount ) const
{
	frameBlend_t frame;
	ConvertTimeToFrame( time, cyclecount, frame );

	const idBounds* boundsPtr = BoundsPtr();
	const idJointQuat* basePtr = BaseFramePtr();
	const ubcAnimJointHot_t* hotPtr = JointHotPtr();

	bnds = boundsPtr[ frame.frame1 ];
	bnds.AddBounds( boundsPtr[ frame.frame2 ] );

	// origin position
	idVec3 offset = basePtr[ 0 ].t;
	const int animBits = hotPtr[ 0 ].animBits;
	if( animBits & ( ANIM_TX | ANIM_TY | ANIM_TZ ) )
	{
		const float* compPtr = ComponentFramesPtr();
		const float* componentPtr1 = compPtr + ( size_t )numAnimatedComponents * ( size_t )frame.frame1 + hotPtr[ 0 ].firstComponent;
		const float* componentPtr2 = compPtr + ( size_t )numAnimatedComponents * ( size_t )frame.frame2 + hotPtr[ 0 ].firstComponent;

		if( animBits & ANIM_TX )
		{
			offset.x = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
			componentPtr1++;
			componentPtr2++;
		}

		if( animBits & ANIM_TY )
		{
			offset.y = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
			componentPtr1++;
			componentPtr2++;
		}

		if( animBits & ANIM_TZ )
		{
			offset.z = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
		}
	}

	bnds[ 0 ] -= offset;
	bnds[ 1 ] -= offset;
}

/*
====================
DecodeInterpolatedFrames

====================
*/
int DecodeInterpolatedFrames( idJointQuat* joints, idJointQuat* blendJoints, int* lerpIndex, const float* frame1, const float* frame2,
							  const ubcAnimJointHot_t* jointHot, const int* index, const int numIndexes )
{
	int numLerpJoints = 0;
	for( int i = 0; i < numIndexes; i++ )
	{
		const int j = index[i];
		const ubcAnimJointHot_t* infoPtr = &jointHot[j];

		const int animBits = infoPtr->animBits;
		if( animBits != 0 )
		{

			lerpIndex[numLerpJoints++] = j;

			idJointQuat* jointPtr = &joints[j];
			idJointQuat* blendPtr = &blendJoints[j];

			*blendPtr = *jointPtr;

			const float* jointframe1 = frame1 + infoPtr->firstComponent;
			const float* jointframe2 = frame2 + infoPtr->firstComponent;

			if( animBits & ( ANIM_TX | ANIM_TY | ANIM_TZ ) )
			{
				if( animBits & ANIM_TX )
				{
					jointPtr->t.x = *jointframe1++;
					blendPtr->t.x = *jointframe2++;
				}
				if( animBits & ANIM_TY )
				{
					jointPtr->t.y = *jointframe1++;
					blendPtr->t.y = *jointframe2++;
				}
				if( animBits & ANIM_TZ )
				{
					jointPtr->t.z = *jointframe1++;
					blendPtr->t.z = *jointframe2++;
				}
			}

			if( animBits & ( ANIM_QX | ANIM_QY | ANIM_QZ ) )
			{
				if( animBits & ANIM_QX )
				{
					jointPtr->q.x = *jointframe1++;
					blendPtr->q.x = *jointframe2++;
				}
				if( animBits & ANIM_QY )
				{
					jointPtr->q.y = *jointframe1++;
					blendPtr->q.y = *jointframe2++;
				}
				if( animBits & ANIM_QZ )
				{
					jointPtr->q.z = *jointframe1++;
					blendPtr->q.z = *jointframe2++;
				}
				jointPtr->q.w = jointPtr->q.CalcW();
				blendPtr->q.w = blendPtr->q.CalcW();
			}
		}
	}
	return numLerpJoints;
}

void DecodeSingleFrame( idJointQuat* joints, const float* frame,
						const ubcAnimJointHot_t* jointHot, const int* index, const int numIndexes );

/*
====================
idMD5Anim::GetInterpolatedFrame
====================
*/
void idMD5Anim::GetInterpolatedFrame( frameBlend_t& frame, idJointQuat* joints, const int* index, int numIndexes ) const
{
#if !defined( DMAP )
	const bool profileAnim = unlikely( g_skinProfile.GetInteger() > 0 );
	uint64 tDecodeStart = 0;
	if( profileAnim )
	{
		tDecodeStart = ( uint64 )Sys_GetClockTicks();
	}
#endif

	const idJointQuat* basePtr = BaseFramePtr();
	// copy the baseframe
	SIMDProcessor->Memcpy( joints, basePtr, numJoints * sizeof( idJointQuat ) );

	if( numAnimatedComponents == 0 )
	{
#if !defined( DMAP )
		if( profileAnim )
		{
			const uint64 tDecodeEnd = ( uint64 )Sys_GetClockTicks();
			if( tDecodeEnd > tDecodeStart )
			{
				AnimCensus_RecordDecodeTicks( tDecodeEnd - tDecodeStart );
			}
		}
#endif
		// just use the base frame
		return;
	}

#if !defined( DMAP )
	if( profileAnim )
	{
		AnimCensus_RecordInterpBlend( frame.backlerp );
	}
#endif

	const float* compPtr = ComponentFramesPtr();
	const ubcAnimJointHot_t* hotPtr = JointHotPtr();

	if( frame.backlerp <= 0.0f )
	{
		const float* frame1 = compPtr + ( size_t )frame.frame1 * ( size_t )numAnimatedComponents;
		DecodeSingleFrame( joints, frame1, hotPtr, index, numIndexes );
#if !defined( DMAP )
		if( profileAnim )
		{
			const uint64 tDecodeEnd = ( uint64 )Sys_GetClockTicks();
			if( tDecodeEnd > tDecodeStart )
			{
				AnimCensus_RecordDecodeTicks( tDecodeEnd - tDecodeStart );
			}
		}
#endif
	}
	else if( frame.backlerp >= 1.0f )
	{
		const float* frame2 = compPtr + ( size_t )frame.frame2 * ( size_t )numAnimatedComponents;
		DecodeSingleFrame( joints, frame2, hotPtr, index, numIndexes );
#if !defined( DMAP )
		if( profileAnim )
		{
			const uint64 tDecodeEnd = ( uint64 )Sys_GetClockTicks();
			if( tDecodeEnd > tDecodeStart )
			{
				AnimCensus_RecordDecodeTicks( tDecodeEnd - tDecodeStart );
			}
		}
#endif
	}
	else
	{
		idJointQuat* blendJoints = ( idJointQuat* )_alloca16( numJoints * sizeof( blendJoints[ 0 ] ) );
		int* lerpIndex = ( int* )_alloca16( numJoints * sizeof( lerpIndex[ 0 ] ) );

		const float* frame1 = compPtr + ( size_t )frame.frame1 * ( size_t )numAnimatedComponents;
		const float* frame2 = compPtr + ( size_t )frame.frame2 * ( size_t )numAnimatedComponents;

		int numLerpJoints = DecodeInterpolatedFrames( joints, blendJoints, lerpIndex, frame1, frame2, hotPtr, index, numIndexes );

#if !defined( DMAP )
		if( profileAnim )
		{
			const uint64 tDecodeEnd = ( uint64 )Sys_GetClockTicks();
			if( tDecodeEnd > tDecodeStart )
			{
				AnimCensus_RecordDecodeTicks( tDecodeEnd - tDecodeStart );
			}
		}
#endif

		SIMDProcessor->BlendJoints( joints, blendJoints, frame.backlerp, lerpIndex, numLerpJoints );
	}

	if( frame.cycleCount )
	{
		joints[ 0 ].t += totaldelta * ( float )frame.cycleCount;
	}
}

/*
====================
DecodeSingleFrame

====================
*/
void DecodeSingleFrame( idJointQuat* joints, const float* frame,
						const ubcAnimJointHot_t* jointHot, const int* index, const int numIndexes )
{
	for( int i = 0; i < numIndexes; i++ )
	{
		const int j = index[i];
		const ubcAnimJointHot_t* infoPtr = &jointHot[j];

		const int animBits = infoPtr->animBits;
		if( animBits != 0 )
		{

			idJointQuat* jointPtr = &joints[j];

			const float* jointframe = frame + infoPtr->firstComponent;

			if( animBits & ( ANIM_TX | ANIM_TY | ANIM_TZ ) )
			{
				if( animBits & ANIM_TX )
				{
					jointPtr->t.x = *jointframe++;
				}
				if( animBits & ANIM_TY )
				{
					jointPtr->t.y = *jointframe++;
				}
				if( animBits & ANIM_TZ )
				{
					jointPtr->t.z = *jointframe++;
				}
			}

			if( animBits & ( ANIM_QX | ANIM_QY | ANIM_QZ ) )
			{
				if( animBits & ANIM_QX )
				{
					jointPtr->q.x = *jointframe++;
				}
				if( animBits & ANIM_QY )
				{
					jointPtr->q.y = *jointframe++;
				}
				if( animBits & ANIM_QZ )
				{
					jointPtr->q.z = *jointframe++;
				}
				jointPtr->q.w = jointPtr->q.CalcW();
			}
		}
	}
}

/*
====================
idMD5Anim::GetSingleFrame
====================
*/
void idMD5Anim::GetSingleFrame( int framenum, idJointQuat* joints, const int* index, int numIndexes ) const
{
#if !defined( DMAP )
	const bool profileAnim = unlikely( g_skinProfile.GetInteger() > 0 );
	uint64 tDecodeStart = 0;
	if( profileAnim )
	{
		tDecodeStart = ( uint64 )Sys_GetClockTicks();
	}
#endif

	const idJointQuat* basePtr = BaseFramePtr();
	// copy the baseframe
	SIMDProcessor->Memcpy( joints, basePtr, numJoints * sizeof( idJointQuat ) );

	// M1: frame 0 is decoded from componentFrames too (glTF & modern exporters may store bind pose in baseFrame)
	if( numAnimatedComponents == 0 || numFrames <= 0 )
	{
#if !defined( DMAP )
		if( profileAnim )
		{
			const uint64 tDecodeEnd = ( uint64 )Sys_GetClockTicks();
			if( tDecodeEnd > tDecodeStart )
			{
				AnimCensus_RecordDecodeTicks( tDecodeEnd - tDecodeStart );
			}
		}
#endif
		// just use the base frame
		return;
	}

	framenum = idMath::ClampInt( 0, numFrames - 1, framenum );

	const float* frame = ComponentFramesPtr() + ( size_t )framenum * ( size_t )numAnimatedComponents;

	DecodeSingleFrame( joints, frame, JointHotPtr(), index, numIndexes );

#if !defined( DMAP )
	if( profileAnim )
	{
		const uint64 tDecodeEnd = ( uint64 )Sys_GetClockTicks();
		if( tDecodeEnd > tDecodeStart )
		{
			AnimCensus_RecordDecodeTicks( tDecodeEnd - tDecodeStart );
		}
	}
#endif
}

/*
====================
idMD5Anim::CheckModelHierarchy
====================
*/
#if !defined( DMAP )
void idMD5Anim::CheckModelHierarchy( const idRenderModel* model ) const
{
	// RB
	if( com_editors & EDITOR_EXPORTDEFS )
	{
		return;
	}

	if( numJoints != model->NumJoints() )
	{
		if( !fileSystem->InProductionMode() )
		{
			gameLocal.Warning( "Model '%s' has different # of joints than anim '%s'", model->Name(), name.c_str() );
		}
		else
		{
			//gameLocal.Warning( "Model '%s' has different # of joints than anim '%s'", model->Name(), name.c_str() );
			return;
		}
	}

	// the names and parents of the joints both have; past the shorter list there is nothing to compare ( and BlendAnim
	// skips a clip of another joint count )
	const idMD5Joint* modelJoints = model->GetJoints();
	const int numCommon = Min( numJoints, model->NumJoints() );
	for( int i = 0; i < numCommon; i++ )
	{
		if( modelJoints[ i ].name != JointName( i ) )
		{
			gameLocal.Error( "Model '%s''s joint names don't match anim '%s''s", model->Name(), name.c_str() );
		}

		int parent = -1;
		if( modelJoints[ i ].parent )
		{
			parent = ( int )( modelJoints[ i ].parent - modelJoints );
		}

		if( i > 0 && parent != JointParent( i ) )
		{
			gameLocal.Error( "Model '%s' has different joint hierarchy than anim '%s'", model->Name(), name.c_str() );
		}
	}
}
#endif

/***********************************************************************

	idAnimManager

***********************************************************************/

/*
====================
idAnimManager::idAnimManager
====================
*/
idAnimManager::idAnimManager()
{
}

/*
====================
idAnimManager::~idAnimManager
====================
*/
idAnimManager::~idAnimManager()
{
	Shutdown();
}

/*
====================
idAnimManager::Shutdown
====================
*/
void idAnimManager::Shutdown()
{
	animations.DeleteContents();
	jointnames.Clear();
	jointnamesHash.Free();
}

/*
====================
idAnimManager::GetAnim
====================
*/
idMD5Anim* idAnimManager::GetAnim( const char* name, const idImportOptions* options, const idRenderModel* skeletonModel )
{
	idMD5Anim** animptrptr;
	idMD5Anim* anim;

	const bool isGltf = gltfManager::IsGltfFile( name );
	idStr cacheKey = name;
	if( isGltf )
	{
		const uint64 variantHash = R_ComputeGltfAnimVariantHash( options, skeletonModel );
		if( variantHash != 0 )
		{
			cacheKey = va( "%s@%016llx", name, ( unsigned long long )variantHash );
		}
	}

	// see if it has been asked for before
	animptrptr = NULL;
	if( animations.Get( cacheKey.c_str(), &animptrptr ) )
	{
		anim = *animptrptr;
	}
	else
	{
		idStr extension;
		idStr filename = name;

		filename.ExtractFileExtension( extension );
		if( extension != MD5_ANIM_EXT && !isGltf )
		{
			return NULL;
		}

		anim = new( TAG_ANIM ) idMD5Anim();
		if( !anim->LoadAnim( filename, options, skeletonModel ) )
		{
#if defined( DMAP )
			common->Warning( "Couldn't load anim: '%s'", filename.c_str() );
#else
			gameLocal.Warning( "Couldn't load anim: '%s'", filename.c_str() );
#endif
			delete anim;
			anim = NULL;
		}
		else
		{
			anim->SetCacheKey( cacheKey.c_str() );
		}
		animations.Set( cacheKey.c_str(), anim );
	}

	return anim;
}

/*
================
idAnimManager::Preload
================
*/
void idAnimManager::Preload( const idPreloadManifest& manifest )
{
	if( manifest.NumResources() >= 0 )
	{
		common->Printf( "Preloading anims...\n" );
		int	start = Sys_Milliseconds();
		int numLoaded = 0;
		for( int i = 0; i < manifest.NumResources(); i++ )
		{
			const preloadEntry_s& p = manifest.GetPreloadByIndex( i );
			if( p.resType == PRELOAD_ANIM && !gltfManager::IsGltfFile( p.resourceName ) )
			{
				GetAnim( p.resourceName, NULL );
				numLoaded++;
			}
		}
		int	end = Sys_Milliseconds();
		common->Printf( "%05d anims preloaded ( or were already loaded ) in %5.1f seconds\n", numLoaded, ( end - start ) * 0.001 );
		common->Printf( "----------------------------------------\n" );
	}
}

/*
================
idAnimManager::ReloadAnims
================
*/
void idAnimManager::ReloadAnims()
{
	int			i;
	idMD5Anim**	animptr;

	for( i = 0; i < animations.Num(); i++ )
	{
		animptr = animations.GetIndex( i );
		if( animptr != NULL && *animptr != NULL )
		{
			( *animptr )->Reload();
		}
	}
}

/*
================
idAnimManager::JointIndex
================
*/
int	idAnimManager::JointIndex( const char* name )
{
	int i, hash;

	hash = jointnamesHash.GenerateKey( name );
	for( i = jointnamesHash.First( hash ); i != -1; i = jointnamesHash.Next( i ) )
	{
		if( jointnames[i].Cmp( name ) == 0 )
		{
			return i;
		}
	}

	i = jointnames.Append( name );
	jointnamesHash.Add( hash, i );
	return i;
}

/*
================
idAnimManager::JointName
================
*/
const char* idAnimManager::JointName( int index ) const
{
	return jointnames[ index ];
}

#if !defined( DMAP )
/*
================
idAnimManager::ListAnims
================
*/
void idAnimManager::ListAnims() const
{
	int			i;
	idMD5Anim**	animptr;
	idMD5Anim*	anim;
	size_t		size;
	size_t		s;
	size_t		namesize;
	int			num;

	num = 0;
	size = 0;
	for( i = 0; i < animations.Num(); i++ )
	{
		animptr = animations.GetIndex( i );
		if( animptr != NULL && *animptr != NULL )
		{
			anim = *animptr;
			s = anim->Size();
			gameLocal.Printf( "%8d bytes : %2d refs : %s\n", s, anim->NumRefs(), anim->Name() );
			size += s;
			num++;
		}
	}

	namesize = jointnames.Size() + jointnamesHash.Size();
	for( i = 0; i < jointnames.Num(); i++ )
	{
		namesize += jointnames[ i ].Size();
	}

	gameLocal.Printf( "\n%d memory used in %d anims\n", size, num );
	gameLocal.Printf( "%d memory used in %d joint names\n", namesize, jointnames.Num() );
}
#endif

/*
================
idAnimManager::FlushUnusedAnims
================
*/
void idAnimManager::FlushUnusedAnims()
{
	int						i;
	idMD5Anim**				animptr;
	idList<idMD5Anim*>		removeAnims;

	for( i = 0; i < animations.Num(); i++ )
	{
		animptr = animations.GetIndex( i );
		if( animptr != NULL && *animptr != NULL )
		{
			if( ( *animptr )->NumRefs() <= 0 )
			{
				removeAnims.Append( *animptr );
			}
		}
	}

	for( i = 0; i < removeAnims.Num(); i++ )
	{
		animations.Remove( removeAnims[ i ]->CacheKey() );
		delete removeAnims[ i ];
	}
}
