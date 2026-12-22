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

#if !defined( DMAP )
#include "AnimCensus.h"
extern idCVar g_skinProfile;
#endif

idCVar binaryLoadAnim( "binaryLoadAnim", "1", 0, "enable binary load/write of idMD5Anim" );

static const byte B_ANIM_MD5_VERSION = 101;
static const unsigned int B_ANIM_MD5_MAGIC = ( 'B' << 24 ) | ( 'M' << 16 ) | ( 'D' << 8 ) | B_ANIM_MD5_VERSION;

static const int JOINT_FRAME_PAD	= 1;	// one extra to be able to read one more float than is necessary

bool idAnimManager::forceExport = false;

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
	totaldelta.Zero();
}

/*
====================
idMD5Anim::idMD5Anim
====================
*/
idMD5Anim::~idMD5Anim()
{
	Free();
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

	jointInfo.Clear();
	bounds.Clear();
	baseFrame.Clear();
	componentFrames.Clear();
	skeletonModelName.Clear();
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
	size_t	size = bounds.Allocated() + jointInfo.Allocated() + baseFrame.Allocated() + componentFrames.Allocated() + name.Allocated() + cacheKey.Allocated();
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

	// Get the timestamp on the original file, if it's newer than what is stored in binary model, regenerate it
	ID_TIME_T sourceTimeStamp;

	bool isGLTF = gltfManager::IsGltfFile( filenameStr.c_str() );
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
		sourceTimeStamp = idRenderModelGLTF::GetSourceTimestamp( gltfFileName.c_str() );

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
		sourceTimeStamp = fileSystem->GetTimestamp( filename );
	}

	idFile* fileptr = nullptr;
	bool openedFromCache = false;
	bool doWrite = false;

	ID_TIME_T binTimeStamp = fileSystem->GetTimestamp( generatedFileName );
	if( isGLTF )
	{
		const ID_TIME_T declTimeStamp = ( options != NULL ) ? options->declSourceTimeStamp : 0;
		const bool sourceOk = ( sourceTimeStamp == FILE_NOT_FOUND_TIMESTAMP || sourceTimeStamp == 0 || sourceTimeStamp <= binTimeStamp );
		const bool declOk = ( declTimeStamp == FILE_NOT_FOUND_TIMESTAMP || declTimeStamp == 0 || declTimeStamp <= binTimeStamp );
		if( binTimeStamp != FILE_NOT_FOUND_TIMESTAMP && sourceOk && declOk )
		{
			fileptr = fileSystem->OpenFileReadMemory( generatedFileName );
			openedFromCache = ( fileptr != nullptr );
		}
		else if( binTimeStamp != FILE_NOT_FOUND_TIMESTAMP )
		{
			idLib::Printf( "Regenerating %s\n", generatedFileName.c_str() );
		}

		if( fileptr == nullptr )
		{
#if !defined( DMAP )
			fileptr = idRenderModelGLTF::GetAnimBin( filenameStr, sourceTimeStamp, options, skeletonModel );
#endif
			doWrite = fileptr != nullptr;
		}
	}
	else
	{
		fileptr = fileSystem->OpenFileReadMemory( generatedFileName );
	}

	bool loadedBinary = false;
	{
		idFileLocal file( fileptr );
		if( ( binaryLoadAnim.GetBool() || isGLTF ) && LoadBinary( file, sourceTimeStamp ) )
		{
			loadedBinary = true;
			if( doWrite && binaryLoadAnim.GetBool() )
			{
				idLib::Printf( "Writing %s\n", generatedFileName.c_str() );
				fileptr->Seek( 0, FS_SEEK_SET );
				idFile_Memory* memFile = static_cast<idFile_Memory*>( fileptr );
				fileSystem->WriteFile( generatedFileName, memFile->GetDataPtr(), memFile->Length(), "fs_basepath" );
			}
		}
	}

#if !defined( DMAP )
	// Fallback: if cached .g2.bMD5anim failed LoadBinary (version bump / timestamp mismatch), regenerate from glTF (R3-07)
	if( !loadedBinary && isGLTF && openedFromCache )
	{
		idLib::Printf( "Regenerating %s after binary load rejection\n", generatedFileName.c_str() );
		idFile* regenPtr = idRenderModelGLTF::GetAnimBin( filenameStr, sourceTimeStamp, options, skeletonModel );
		idFileLocal regenFile( regenPtr );
		if( regenPtr != nullptr && LoadBinary( regenFile, sourceTimeStamp ) )
		{
			loadedBinary = true;
			if( binaryLoadAnim.GetBool() )
			{
				idLib::Printf( "Writing %s\n", generatedFileName.c_str() );
				regenPtr->Seek( 0, FS_SEEK_SET );
				idFile_Memory* memFile = static_cast<idFile_Memory*>( regenPtr );
				fileSystem->WriteFile( generatedFileName, memFile->GetDataPtr(), memFile->Length(), "fs_basepath" );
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

	if( binaryLoadAnim.GetBool() )
	{
		idLib::Printf( "Writing %s\n", generatedFileName.c_str() );
		idFileLocal outputFile( fileSystem->OpenFileWrite( generatedFileName, "fs_basepath" ) );
		WriteBinary( outputFile, sourceTimeStamp );
	}

	// done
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
	if( !fileSystem->InProductionMode() && ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 ) && ( sourceTimeStamp != loadedTimeStamp ) )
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
		if( ( frameRate <= 0 ) || ( numFrames <= 0 ) || ( numJoints <= 0 ) || ( numJoints > 256 ) || ( numAnimatedComponents < 0 ) || ( numAnimatedComponents > numJoints * 6 ) )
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

			int componentsOfJoint = 0;
			for( int bit = 0; bit < 6; bit++ )
			{
				componentsOfJoint += ( j.animBits >> bit ) & 1;
			}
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
idMD5Anim::WriteBinary
========================
*/
void idMD5Anim::WriteBinary( idFile* file, ID_TIME_T sourceTimeStamp )
{

	if( file == NULL )
	{
		return;
	}

	file->WriteBig( B_ANIM_MD5_MAGIC );
	file->WriteBig( sourceTimeStamp );

	file->WriteBig( numFrames );
	file->WriteBig( frameRate );
	file->WriteBig( animLength );
	file->WriteBig( numJoints );
	file->WriteBig( numAnimatedComponents );

	file->WriteBig( bounds.Num() );
	for( int i = 0; i < bounds.Num(); i++ )
	{
		idBounds& b = bounds[i];
		file->WriteBig( b[0] );
		file->WriteBig( b[1] );
	}

	file->WriteBig( jointInfo.Num() );
	for( int i = 0; i < jointInfo.Num(); i++ )
	{
		jointAnimInfo_t& j = jointInfo[i];
		idStr jointName = animationLib.JointName( j.nameIndex );
		file->WriteString( jointName );
		file->WriteBig( j.parentNum );
		file->WriteBig( j.animBits );
		file->WriteBig( j.firstComponent );
	}

	file->WriteBig( baseFrame.Num() );
	for( int i = 0; i < baseFrame.Num(); i++ )
	{
		idJointQuat& j = baseFrame[i];
		file->WriteBig( j.q.x );
		file->WriteBig( j.q.y );
		file->WriteBig( j.q.z );
		file->WriteBig( j.q.w );
		file->WriteVec3( j.t );
	}

	file->WriteBig( componentFrames.Num() - JOINT_FRAME_PAD );
	for( int i = 0; i < componentFrames.Num(); i++ )
	{
		file->WriteFloat( componentFrames[i] );
	}

	//file->WriteString( name );
	file->WriteVec3( totaldelta );
	//file->WriteBig( ref_count );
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
	offset = baseFrame[ 0 ].t;
	if( !( jointInfo[ 0 ].animBits & ( ANIM_TX | ANIM_TY | ANIM_TZ ) ) )
	{
		// just use the baseframe
		return;
	}

	frameBlend_t frame;
	ConvertTimeToFrame( time, cyclecount, frame );

	const float* componentPtr1 = &componentFrames[ numAnimatedComponents * frame.frame1 + jointInfo[ 0 ].firstComponent ];
	const float* componentPtr2 = &componentFrames[ numAnimatedComponents * frame.frame2 + jointInfo[ 0 ].firstComponent ];

	if( jointInfo[ 0 ].animBits & ANIM_TX )
	{
		offset.x = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
		componentPtr1++;
		componentPtr2++;
	}

	if( jointInfo[ 0 ].animBits & ANIM_TY )
	{
		offset.y = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
		componentPtr1++;
		componentPtr2++;
	}

	if( jointInfo[ 0 ].animBits & ANIM_TZ )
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
	int animBits = jointInfo[ 0 ].animBits;
	if( !( animBits & ( ANIM_QX | ANIM_QY | ANIM_QZ ) ) )
	{
		// just use the baseframe
		rotation = baseFrame[ 0 ].q;
		return;
	}

	frameBlend_t frame;
	ConvertTimeToFrame( time, cyclecount, frame );

	const float*	jointframe1 = &componentFrames[ numAnimatedComponents * frame.frame1 + jointInfo[ 0 ].firstComponent ];
	const float*	jointframe2 = &componentFrames[ numAnimatedComponents * frame.frame2 + jointInfo[ 0 ].firstComponent ];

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
			q1.y = baseFrame[ 0 ].q.y;
			q2.y = q1.y;
			q1.z = baseFrame[ 0 ].q.z;
			q2.z = q1.z;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QY:
			q1.y = jointframe1[0];
			q2.y = jointframe2[0];
			q1.x = baseFrame[ 0 ].q.x;
			q2.x = q1.x;
			q1.z = baseFrame[ 0 ].q.z;
			q2.z = q1.z;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QZ:
			q1.z = jointframe1[0];
			q2.z = jointframe2[0];
			q1.x = baseFrame[ 0 ].q.x;
			q2.x = q1.x;
			q1.y = baseFrame[ 0 ].q.y;
			q2.y = q1.y;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QX|ANIM_QY:
			q1.x = jointframe1[0];
			q1.y = jointframe1[1];
			q2.x = jointframe2[0];
			q2.y = jointframe2[1];
			q1.z = baseFrame[ 0 ].q.z;
			q2.z = q1.z;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QX|ANIM_QZ:
			q1.x = jointframe1[0];
			q1.z = jointframe1[1];
			q2.x = jointframe2[0];
			q2.z = jointframe2[1];
			q1.y = baseFrame[ 0 ].q.y;
			q2.y = q1.y;
			q1.w = q1.CalcW();
			q2.w = q2.CalcW();
			break;
		case ANIM_QY|ANIM_QZ:
			q1.y = jointframe1[0];
			q1.z = jointframe1[1];
			q2.y = jointframe2[0];
			q2.z = jointframe2[1];
			q1.x = baseFrame[ 0 ].q.x;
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

	bnds = bounds[ frame.frame1 ];
	bnds.AddBounds( bounds[ frame.frame2 ] );

	// origin position
	idVec3 offset = baseFrame[ 0 ].t;
	if( jointInfo[ 0 ].animBits & ( ANIM_TX | ANIM_TY | ANIM_TZ ) )
	{
		const float* componentPtr1 = &componentFrames[ numAnimatedComponents * frame.frame1 + jointInfo[ 0 ].firstComponent ];
		const float* componentPtr2 = &componentFrames[ numAnimatedComponents * frame.frame2 + jointInfo[ 0 ].firstComponent ];

		if( jointInfo[ 0 ].animBits & ANIM_TX )
		{
			offset.x = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
			componentPtr1++;
			componentPtr2++;
		}

		if( jointInfo[ 0 ].animBits & ANIM_TY )
		{
			offset.y = *componentPtr1 * frame.frontlerp + *componentPtr2 * frame.backlerp;
			componentPtr1++;
			componentPtr2++;
		}

		if( jointInfo[ 0 ].animBits & ANIM_TZ )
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
							  const jointAnimInfo_t* jointInfo, const int* index, const int numIndexes )
{
	int numLerpJoints = 0;
	for( int i = 0; i < numIndexes; i++ )
	{
		const int j = index[i];
		const jointAnimInfo_t* infoPtr = &jointInfo[j];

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
						const jointAnimInfo_t* jointInfo, const int* index, const int numIndexes );

/*
====================
idMD5Anim::GetInterpolatedFrame
====================
*/
void idMD5Anim::GetInterpolatedFrame( frameBlend_t& frame, idJointQuat* joints, const int* index, int numIndexes ) const
{
	// copy the baseframe
	SIMDProcessor->Memcpy( joints, baseFrame.Ptr(), baseFrame.Num() * sizeof( baseFrame[ 0 ] ) );

	if( numAnimatedComponents == 0 )
	{
		// just use the base frame
		return;
	}

#if !defined( DMAP )
	if( unlikely( g_skinProfile.GetInteger() > 0 ) )
	{
		AnimCensus_RecordInterpBlend( frame.backlerp );
	}
#endif

	if( frame.backlerp <= 0.0f )
	{
		const float* frame1 = &componentFrames[ frame.frame1 * numAnimatedComponents ];
		DecodeSingleFrame( joints, frame1, jointInfo.Ptr(), index, numIndexes );
	}
	else if( frame.backlerp >= 1.0f )
	{
		const float* frame2 = &componentFrames[ frame.frame2 * numAnimatedComponents ];
		DecodeSingleFrame( joints, frame2, jointInfo.Ptr(), index, numIndexes );
	}
	else
	{
		idJointQuat* blendJoints = ( idJointQuat* )_alloca16( baseFrame.Num() * sizeof( blendJoints[ 0 ] ) );
		int* lerpIndex = ( int* )_alloca16( baseFrame.Num() * sizeof( lerpIndex[ 0 ] ) );

		const float* frame1 = &componentFrames[frame.frame1 * numAnimatedComponents];
		const float* frame2 = &componentFrames[frame.frame2 * numAnimatedComponents];

		int numLerpJoints = DecodeInterpolatedFrames( joints, blendJoints, lerpIndex, frame1, frame2, jointInfo.Ptr(), index, numIndexes );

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
						const jointAnimInfo_t* jointInfo, const int* index, const int numIndexes )
{
	for( int i = 0; i < numIndexes; i++ )
	{
		const int j = index[i];
		const jointAnimInfo_t* infoPtr = &jointInfo[j];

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
	// copy the baseframe
	SIMDProcessor->Memcpy( joints, baseFrame.Ptr(), baseFrame.Num() * sizeof( baseFrame[ 0 ] ) );

	// M1: frame 0 is decoded from componentFrames too (glTF & modern exporters may store bind pose in baseFrame)
	if( numAnimatedComponents == 0 || numFrames <= 0 )
	{
		// just use the base frame
		return;
	}

	framenum = idMath::ClampInt( 0, numFrames - 1, framenum );

	const float* frame = &componentFrames[framenum * numAnimatedComponents];

	DecodeSingleFrame( joints, frame, jointInfo.Ptr(), index, numIndexes );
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

	if( jointInfo.Num() != model->NumJoints() )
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
	const int numCommon = Min( jointInfo.Num(), model->NumJoints() );
	for( int i = 0; i < numCommon; i++ )
	{
		int jointNum = jointInfo[ i ].nameIndex;
		if( modelJoints[ i ].name != animationLib.JointName( jointNum ) )
		{
			gameLocal.Error( "Model '%s''s joint names don't match anim '%s''s", model->Name(), name.c_str() );
		}

		int parent = -1;
		if( modelJoints[ i ].parent )
		{
			parent = modelJoints[ i ].parent - modelJoints;
		}

		if( i > 0 && parent != jointInfo[ i ].parentNum )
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
