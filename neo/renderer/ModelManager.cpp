/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2022 Stephen Pridham
Copyright (C) 2022-2023 Harrie van Ginneken
Copyright (C) 2022-2025 Robert Beckebans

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

#include "Model_gltf.h"
#include "Model_local.h"
#include "RenderCommon.h"	// just for R_FreeWorldInteractions and R_CreateWorldInteractions
#include "../framework/AtomicFileStage.h"
#include "../framework/BinaryContainer.h"
#include "../framework/Prefetch.h"

#if !defined( DMAP )
	#include <sys/DeviceManager.h>
	extern DeviceManager* deviceManager;
#endif

extern idCVar r_vkUploadBufferSizeMB;

idCVar binaryLoadRenderModels( "binaryLoadRenderModels", "1", CVAR_NEW, "enable binary load/write of render models" );
idCVar preload_MapModels( "preload_MapModels", "1", CVAR_SYSTEM | CVAR_BOOL, "preload models during begin or end levelload" );
idCVar r_preferGltf( "r_preferGltf", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE, "prefer .glb/.gltf replacement models over legacy model files when present" );

// RB begin
idCVar postLoadExportModels( "postLoadExportModels", "0", CVAR_BOOL | CVAR_RENDERER | CVAR_NEW, "export models after loading to OBJ model format" );
// RB end

static bool R_IsGltfPath( const char* path )
{
	if( path == NULL || path[0] == '\0' )
	{
		return false;
	}
	const char* hashPos = strchr( path, '#' );
	const size_t len = ( hashPos != NULL ) ? ( size_t )( hashPos - path ) : strlen( path );
	if( len >= 4 && idStr::Icmpn( path + len - 4, ".glb", 4 ) == 0 )
	{
		return true;
	}
	if( len >= 5 && idStr::Icmpn( path + len - 5, ".gltf", 5 ) == 0 )
	{
		return true;
	}
	return false;
}

static bool R_IsGltfReplaceableExtension( const idStr& ext )
{
	return ext.Icmp( "lwo" ) == 0 || ext.Icmp( "ase" ) == 0 || ext.Icmp( "ma" ) == 0
		|| ext.Icmp( "obj" ) == 0 || ext.Icmp( MD5_MESH_EXT ) == 0;
}

static uint64 R_ComputeGltfOptionsHash( const char* commandLine )
{
	if( commandLine == NULL || commandLine[0] == '\0' )
	{
		return 0;
	}
	uint64 h = 14695981039346656037ULL;
	for( const unsigned char* p = ( const unsigned char* )commandLine; *p != '\0'; p++ )
	{
		h ^= ( uint64 )( *p );
		h *= 1099511628211ULL;
	}
	return ( h == 0 ) ? 1 : h;
}

static idStr R_SanitizeCacheToken( const idStr& in )
{
	idStr out = in;
	for( int i = 0; i < out.Length(); i++ )
	{
		const char c = out[i];
		if( c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '\"' || c == '<' || c == '>' || c == '|' || c == '#' || c == ' ' )
		{
			out[i] = '_';
		}
	}
	return out;
}

static idStr R_BuildGeneratedModelFileName( const idStr& canonical, const idStr& extension, bool isGLTF, uint64 optHash = 0, const char* resolvedSourcePath = NULL )
{
	idStr generatedFileName = "generated/rendermodels/";
	if( isGLTF )
	{
		idStr baseFile = ( resolvedSourcePath != NULL && resolvedSourcePath[0] != '\0' ) ? resolvedSourcePath : canonical.c_str();
		const bool hadHashIdent = ( baseFile.Find( '#' ) >= 0 );
		int meshId = -1;
		idStr meshName;
		const bool hasIdent = gltfManager::ExtractIdentifier( baseFile, meshId, meshName );
		idStr baseExt;
		baseFile.ExtractFileExtension( baseExt );
		baseFile.StripFileExtension();
		generatedFileName.AppendPath( baseFile );
		if( hasIdent )
		{
			if( !meshName.IsEmpty() )
			{
				generatedFileName += hadHashIdent ? ".nm_" : ".leg_";
				generatedFileName += R_SanitizeCacheToken( meshName );
			}
			else if( meshId >= 0 )
			{
				generatedFileName += va( ".id_%d", meshId );
			}
		}
		if( optHash != 0 )
		{
			generatedFileName += va( ".%016llx", ( unsigned long long )optHash );
		}
		if( baseExt.IsEmpty() )
		{
			baseExt = extension.IsEmpty() ? "glb" : extension.c_str();
		}
		generatedFileName += va( ".b%s", baseExt.c_str() );
		return generatedFileName;
	}

	generatedFileName.AppendPath( canonical );
	generatedFileName.SetFileExtension( va( "b%s", extension.c_str() ) );
	return generatedFileName;
}

static void R_LoadOrRebuildBinaryModel( idRenderModel* model,
										idRenderModelGLTF* gltfModel,
										const char* canonicalName,
										const char* sourceRelPath,
										const char* generatedFileName,
										const idImportOptions* options,
										bool isPurgedReload )
{
	const ID_TIME_T declSourceTimeStamp = ( options != NULL ) ? options->declSourceTimeStamp : 0;
	const bool isGltfJson = ( gltfModel != NULL && sourceRelPath != NULL &&
							  idStr::Length( sourceRelPath ) >= 5 &&
							  idStr::Icmp( sourceRelPath + idStr::Length( sourceRelPath ) - 5, ".gltf" ) == 0 );

	bool loadedBin = false;
	bcCacheFreshness_t fresh;
	bool canUnlinkWriteLayerLoose = false;
	idStr cachedLooseOSPathStr;

	{
		idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName ) );
		if( isPurgedReload )
		{
			model->PurgeModel();
		}

		if( file != NULL )
		{
			if( !isPurgedReload && options != NULL )
			{
				idLib::Printf( "Trying to load with options %s\n", generatedFileName );
			}

			resolvedFile_t cacheLoc;
			memset( &cacheLoc, 0, sizeof( cacheLoc ) );
			const bool located = fileSystem->LocateFile( generatedFileName, cacheLoc, FSFLAG_SEARCH_DIRS );
			const bool cachedFromPack = located && ( cacheLoc.kind != 0 );
			const int cacheLayer = located ? cacheLoc.layer : -1;
			const char* cachedLooseOSPath = ( located && cacheLoc.kind == 0 && cacheLoc.osPath[0] != '\0' ) ? cacheLoc.osPath : NULL;
			canUnlinkWriteLayerLoose = !cachedFromPack && cachedLooseOSPath != NULL && cacheLayer == fileSystem->GetWriteLayer();
			if( canUnlinkWriteLayerLoose )
			{
				cachedLooseOSPathStr = cachedLooseOSPath;
			}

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

			BC_EvaluateCacheFreshness( generatedFileName, sourceRelPath,
									   ( startsWithUbc && hasUbcHdr ) ? &hdr : NULL,
									   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );

			ID_TIME_T effectiveSourceTimeStamp = fresh.hasSource ? fresh.sourceTimestamp : FILE_NOT_FOUND_TIMESTAMP;
			if( fresh.useLegacyOrPackedFallback )
			{
				effectiveSourceTimeStamp = FILE_NOT_FOUND_TIMESTAMP;
			}
			else if( fresh.hasSource && isGltfJson && !fileSystem->InProductionMode() )
			{
				effectiveSourceTimeStamp = idRenderModelGLTF::GetSourceTimestamp( sourceRelPath );
			}

			if( startsWithUbc )
			{
				if( hasUbcHdr && ( fresh.useCached || fresh.useLegacyOrPackedFallback ) )
				{
					loadedBin = model->LoadBinaryModel( file, effectiveSourceTimeStamp, declSourceTimeStamp );
					if( loadedBin && gltfModel != NULL && options != NULL && !options->commandLine.IsEmpty() &&
						gltfModel->GetCommandLine().Icmp( options->commandLine ) != 0 )
					{
						model->PurgeModel();
						loadedBin = false;
					}
				}
			}
			else if( fresh.useLegacyOrPackedFallback )
			{
				// Read-only legacy fallback (retail BRM v108 / MD5B v106 / packed v110..v112, v107, GLMB v110)
				// served ONLY when sourceless, in production mode, or packed under fs_resourceLoadPriority 1.
				loadedBin = model->LoadBinaryModel( file, effectiveSourceTimeStamp, declSourceTimeStamp );
				if( loadedBin && gltfModel != NULL && options != NULL && !options->commandLine.IsEmpty() &&
					gltfModel->GetCommandLine().Icmp( options->commandLine ) != 0 )
				{
					model->PurgeModel();
					loadedBin = false;
				}
			}
		}
		else
		{
			BC_EvaluateCacheFreshness( generatedFileName, sourceRelPath, NULL, false, -1, NULL, fresh );
		}
	}

	if( !loadedBin && !fresh.deletedStaleLoose && canUnlinkWriteLayerLoose &&
		fresh.hasSource && !fresh.useLegacyOrPackedFallback )
	{
		FS_RemoveExplicitOSFile( cachedLooseOSPathStr.c_str() );
	}

	if( !loadedBin )
	{
		if( isPurgedReload && gltfModel == NULL )
		{
			model->LoadModel();
		}
		else
		{
			model->InitFromFile( canonicalName, options );
		}

		const bool suppressWrite = fileSystem->InProductionMode() || fresh.suppressLooseWrite;

		// RB: default models shouldn't be cached as binary models
		if( !model->IsDefaultModel() && !suppressWrite )
		{
			const ID_TIME_T hdrTs = fresh.hasSource ? fresh.sourceTimestamp : model->Timestamp();
			const uint64 hdrLen = fresh.hasSource ? ( uint64 )fresh.sourceLength : 0ULL;

			idAtomicFileStage stage;
			if( stage.BeginRelative( generatedFileName, "fs_basepath", false ) )
			{
				idLib::Printf( "Writing %s\n", generatedFileName );
				idRenderModelStatic* staticModel = static_cast<idRenderModelStatic*>( model );
				const bool writeOk = staticModel->WriteBinaryModelWithLength( stage.GetFile(), hdrTs, hdrLen );
				if( writeOk )
				{
					if( !stage.Commit() )
					{
						common->Warning( "Failed to commit binary model %s", generatedFileName );
					}
				}
				else
				{
					stage.Abort();
					common->Warning( "Failed to write binary model %s", generatedFileName );
				}
			}
			else
			{
				common->Warning( "Failed to stage binary model %s", generatedFileName );
			}
		}
	}
}

class idRenderModelManagerLocal : public idRenderModelManager
{
public:
	idRenderModelManagerLocal();
	virtual					~idRenderModelManagerLocal() {}

	virtual void			Init();
	virtual void			Shutdown();
	virtual idRenderModel* 	AllocModel();
	virtual void			FreeModel( idRenderModel* model );
	virtual idRenderModel* 	FindModel( const char* modelName, const idImportOptions* options = NULL );
	virtual idRenderModel* 	CheckModel( const char* modelName );
	virtual idRenderModel* 	FindModelLegacy( const char* modelName ) override;
	virtual idRenderModel* 	CheckModelLegacy( const char* modelName ) override;
	virtual bool			IsResident( const char* modelName ) const;
	virtual void			GetPreloadCacheFileName( const char* modelName, idStr& outFileName ) const;
	virtual idRenderModel* 	DefaultModel();
	virtual void			AddModel( idRenderModel* model );
	virtual void			RemoveModel( idRenderModel* model );
	virtual void			ReloadModels( bool forceAll = false );
	virtual void			CreateMeshBuffers( nvrhi::ICommandList* commandList );
	virtual void			FreeModelVertexCaches();
	virtual void			WritePrecacheCommands( idFile* file );
	virtual void			BeginLevelLoad();
	virtual void			EndLevelLoad();
	virtual void PurgeUnusedLevelCache();
	virtual void			Preload( const idPreloadManifest& manifest );

	virtual	void			PrintMemInfo( MemInfo_t* mi );
	virtual int64			GetResidentBytes( int& count ) const;

private:
	struct gltfRedirectEntry_t
	{
		idStr	requestedName;
		idStr	resolvedSource;
		idStr	resolvedExt;
	};

	idList<idRenderModel*, TAG_MODEL>		models;
	idList<idRenderModelGLTF*, TAG_MODEL>	gltfPtrs;
	idList<idStr, TAG_MODEL>				modelLookupKeys;
	idHashIndex								hash;
	idHashIndex								nameHash;				// parallel to hash, keyed on model->Name() for IsResident()
	idRenderModel* 							defaultModel;
	idRenderModel* 							beamModel;
	idRenderModel* 							spriteModel;
	bool									modelLodEnabled;
	bool									loadingLods;
	idList<int, TAG_MODEL>					lodResolvedLoad;		// parallel to models: modelLevelLoadCount of its last LoadModelLods
	idList<gltfRedirectEntry_t, TAG_MODEL>	gltfRedirectCache;
	idHashIndex								gltfRedirectHash;
	void									LoadModelLods( int modelIndex );
	bool									insideLevelLoad;		// don't actually load now
	nvrhi::CommandListHandle				commandList;

	void					AddModelInternal( idRenderModel* model, idRenderModelGLTF* gltfModel, const char* lookupKey );
	idRenderModel* 			GetModel( const char* modelName, bool createIfNotFound, const idImportOptions* options, bool allowGltfRedirect = true );

	static void				PrintModel_f( const idCmdArgs& args );
	static void				ListModels_f( const idCmdArgs& args );
	static void				ReloadModels_f( const idCmdArgs& args );
	static void				TouchModel_f( const idCmdArgs& args );
#if !defined( DMAP ) && !defined( ID_RETAIL )
	static void				AuditSkinnedModels_f( const idCmdArgs& args );
#endif
};


idRenderModelManagerLocal	localModelManager;
idRenderModelManager* 		renderModelManager = &localModelManager;

static int modelLevelLoadCount;

/*
==============
idRenderModelManagerLocal::IsResident

Resident-only lookup: no reload or reference side effects.
==============
*/
bool idRenderModelManagerLocal::IsResident( const char* modelName ) const
{
	if( modelName == NULL || modelName[0] == '\0' )
	{
		return false;
	}

	auto isResidentByName = [&]( const char* candidate ) -> bool
	{
		const int key = nameHash.GenerateKey( candidate, false );
		for( int i = nameHash.First( key ); i != -1; i = nameHash.Next( i ) )
		{
			idRenderModel* model = models[i];
			if( !idStr::Icmp( candidate, model->Name() ) && model->IsLoaded() )
			{
				return true;
			}
		}
		return false;
	};

	if( isResidentByName( modelName ) )
	{
		return true;
	}

	if( r_preferGltf.GetBool() )
	{
		idStrStatic< MAX_OSPATH > stem = modelName;
		idStrStatic< 16 > ext;
		stem.ExtractFileExtension( ext );
		if( R_IsGltfReplaceableExtension( ext ) )
		{
			stem.StripFileExtension();
			idStrStatic< MAX_OSPATH > cand;
			for( int c = 0; c < 4; c++ )
			{
				switch( c )
				{
					case 0: cand.Format( "%s.%s.%s", stem.c_str(), ext.c_str(), GLTF_GLB_EXT ); break;
					case 1: cand.Format( "%s.%s.%s", stem.c_str(), ext.c_str(), GLTF_EXT ); break;
					case 2: cand.Format( "%s.%s", stem.c_str(), GLTF_GLB_EXT ); break;
					default: cand.Format( "%s.%s", stem.c_str(), GLTF_EXT ); break;
				}
				if( isResidentByName( cand.c_str() ) )
				{
					return true;
				}
			}
		}
	}

	return false;
}

/*
==============
idRenderModelManagerLocal::GetPreloadCacheFileName

Builds the generated binary model cache path for prefetch/preload using the same
glTF identifier and cached r_preferGltf redirect rules as GetModel (in-memory only;
no filesystem probes so it stays within Prefetch_Pump's per-frame microsecond budget).
==============
*/
void idRenderModelManagerLocal::GetPreloadCacheFileName( const char* modelName, idStr& outFileName ) const
{
	if( modelName == NULL || modelName[0] == '\0' )
	{
		outFileName.Clear();
		return;
	}

	idStrStatic< MAX_OSPATH > canonical = modelName;
	canonical.ToLower();

	bool isGLTF = R_IsGltfPath( canonical.c_str() );
	idStrStatic< MAX_OSPATH > extPath = canonical;
	if( isGLTF )
	{
		gltfManager::StripIdentifier( extPath );
	}
	idStrStatic< 16 > ext;
	extPath.ExtractFileExtension( ext );

	const char* resolvedSource = NULL;
	if( !isGLTF && r_preferGltf.GetBool() && R_IsGltfReplaceableExtension( ext ) )
	{
		const int rKey = gltfRedirectHash.GenerateKey( canonical, false );
		for( int i = gltfRedirectHash.First( rKey ); i != -1; i = gltfRedirectHash.Next( i ) )
		{
			if( gltfRedirectCache[i].requestedName.Icmp( canonical ) == 0 )
			{
				if( !gltfRedirectCache[i].resolvedSource.IsEmpty() )
				{
					resolvedSource = gltfRedirectCache[i].resolvedSource.c_str();
					ext = gltfRedirectCache[i].resolvedExt.c_str();
					isGLTF = true;
				}
				break;
			}
		}
	}

	outFileName = R_BuildGeneratedModelFileName( canonical, ext, isGLTF, 0, resolvedSource );
}

/*
==============
idRenderModelManagerLocal::idRenderModelManagerLocal
==============
*/
idRenderModelManagerLocal::idRenderModelManagerLocal()
{
	defaultModel = NULL;
	beamModel = NULL;
	spriteModel = NULL;
	modelLodEnabled = false;
	loadingLods = false;
	insideLevelLoad = false;
}

/*
==============
idRenderModelManagerLocal::PrintModel_f
==============
*/
void idRenderModelManagerLocal::PrintModel_f( const idCmdArgs& args )
{
	idRenderModel*	model;

	if( args.Argc() != 2 )
	{
		common->Printf( "usage: printModel <modelName>\n" );
		return;
	}

	model = renderModelManager->CheckModel( args.Argv( 1 ) );
	if( !model )
	{
		common->Printf( "model \"%s\" not found\n", args.Argv( 1 ) );
		return;
	}

	model->Print();
}

/*
==============
idRenderModelManagerLocal::ListModels_f
==============
*/
void idRenderModelManagerLocal::ListModels_f( const idCmdArgs& args )
{
	int		totalMem = 0;
	int		inUse = 0;

	common->Printf( " mem   srf verts tris\n" );
	common->Printf( " ---   --- ----- ----\n" );

	for( int i = 0; i < localModelManager.models.Num(); i++ )
	{
		idRenderModel*	model = localModelManager.models[i];

		if( !model->IsLoaded() )
		{
			continue;
		}
		model->List();
		totalMem += model->Memory();
		inUse++;
	}

	common->Printf( " ---   --- ----- ----\n" );
	common->Printf( " mem   srf verts tris\n" );

	common->Printf( "%i loaded models\n", inUse );
	common->Printf( "total memory: %4.1fM\n", ( float )totalMem / ( 1024 * 1024 ) );
}

/*
==============
idRenderModelManagerLocal::ReloadModels_f
==============
*/
void idRenderModelManagerLocal::ReloadModels_f( const idCmdArgs& args )
{
	if( idStr::Icmp( args.Argv( 1 ), "all" ) == 0 )
	{
		localModelManager.ReloadModels( true );
	}
	else
	{
		localModelManager.ReloadModels( false );
	}
}

/*
==============
idRenderModelManagerLocal::TouchModel_f

Precache a specific model
==============
*/
void idRenderModelManagerLocal::TouchModel_f( const idCmdArgs& args )
{
	const char*	model = args.Argv( 1 );

	if( !model[0] )
	{
		common->Printf( "usage: touchModel <modelName>\n" );
		return;
	}

	common->Printf( "touchModel %s\n", model );
	const bool captureToImage = false;
	common->UpdateScreen( captureToImage );
	idRenderModel* m = renderModelManager->CheckModel( model );
	if( !m )
	{
		common->Printf( "...not found\n" );
	}
}

#if !defined( DMAP ) && !defined( ID_RETAIL )
/*
==============
idRenderModelManagerLocal::AuditSkinnedModels_f

WP-F2: dev audit of canonical skinning weight invariants, surfaceSkinBounds,
live posed CPU-skinning AABB enclosure, and R_NormalizeSkinWeights unit checks.
==============
*/
void idRenderModelManagerLocal::AuditSkinnedModels_f( const idCmdArgs& args )
{
	int checkedMd5 = 0;
	int checkedGltf = 0;
	int totalSurfaces = 0;
	int totalVerts = 0;
	int totalViolations = 0;
	int totalUntrusted = 0;
	int maxLogRemaining = 64;
	bool unitChecksOk = true;

	auto failUnit = [&]( const char* desc )
	{
		unitChecksOk = false;
		totalViolations++;
		common->Warning( "auditSkinnedModels: unit check FAILED: %s", desc );
	};

	// Unit 1 (Fable M1): retail v106 pre-remainder + R_NormalizeSkinWeights preserves (7:128, 3:127)
	{
		byte c[4] = { 7, 3, 0, 0 };
		byte w[4] = { 127, 127, 0, 0 };
		const int wSum = w[0] + w[1] + w[2] + w[3];
		if( wSum < 255 )
		{
			w[0] = ( byte )( w[0] + ( 255 - wSum ) );
		}
		R_NormalizeSkinWeights( c, w, 16 );
		if( c[0] != 7 || w[0] != 128 || c[1] != 3 || w[1] != 127 || c[2] != 0 || w[2] != 0 || c[3] != 0 || w[3] != 0 )
		{
			failUnit( "M1 pre-remainder (7:127,3:127) -> (7:128,3:127)" );
		}
	}
	// Unit 2: direct R_NormalizeSkinWeights ascending joint tie-break on equal positive weights
	{
		byte c[4] = { 7, 3, 0, 0 };
		byte w[4] = { 128, 127, 0, 0 };
		byte cTie[4] = { 7, 3, 5, 0 };
		byte wTie[4] = { 85, 85, 85, 0 };
		if( R_NormalizeSkinWeights( c, w, 16 ) )
		{
			failUnit( "idempotent (7:128,3:127)" );
		}
		R_NormalizeSkinWeights( cTie, wTie, 16 );
		if( cTie[0] != 3 || cTie[1] != 5 || cTie[2] != 7 || wTie[0] != 85 || wTie[1] != 85 || wTie[2] != 85 || cTie[3] != 0 || wTie[3] != 0 )
		{
			failUnit( "ascending joint tie-break (7:85,3:85,5:85) -> (3,5,7)" );
		}
	}
	// Unit 3: duplicate joint merge + zero-weight joint clearing + sum > 255 + sum == 0
	{
		byte cDup[4] = { 4, 4, 2, 9 };
		byte wDup[4] = { 100, 50, 105, 0 };
		R_NormalizeSkinWeights( cDup, wDup, 16 );
		if( cDup[0] != 4 || wDup[0] != 150 || cDup[1] != 2 || wDup[1] != 105 || cDup[2] != 0 || wDup[2] != 0 || cDup[3] != 0 || wDup[3] != 0 )
		{
			failUnit( "duplicate joint merge and zero-lane clear" );
		}
		byte cOver[4] = { 1, 2, 3, 4 };
		byte wOver[4] = { 200, 100, 10, 5 };
		R_NormalizeSkinWeights( cOver, wOver, 16 );
		if( wOver[0] + wOver[1] + wOver[2] + wOver[3] != 255 || wOver[0] < wOver[1] || wOver[1] < wOver[2] || wOver[2] < wOver[3] )
		{
			failUnit( "sum > 255 reduction" );
		}
		byte cZero[4] = { 5, 6, 7, 8 };
		byte wZero[4] = { 0, 0, 0, 0 };
		R_NormalizeSkinWeights( cZero, wZero, 16 );
		if( cZero[0] != 0 || wZero[0] != 255 || cZero[1] != 0 || wZero[1] != 0 )
		{
			failUnit( "sum == 0 fallback (0:255)" );
		}
	}

	for( int i = 0; i < localModelManager.models.Num(); i++ )
	{
		const idRenderModel* baseModel = localModelManager.models[i];
		if( baseModel == NULL || baseModel->IsDefaultModel() || baseModel->NumJoints() <= 0 || baseModel->GetInvertedDefaultPose() == NULL )
		{
			continue;
		}

		if( const idRenderModelMD5* md5 = dynamic_cast<const idRenderModelMD5*>( baseModel ) )
		{
			checkedMd5++;
			md5->AuditSkinnedInvariants( totalSurfaces, totalVerts, totalViolations, totalUntrusted, maxLogRemaining );
			continue;
		}

		const idRenderModelGLTF* gltf = ( i < localModelManager.gltfPtrs.Num() ) ? localModelManager.gltfPtrs[i] : NULL;
		if( gltf == NULL )
		{
			continue;
		}
		checkedGltf++;

		const idJointQuat* defPose = gltf->GetDefaultPose();
		const int numJoints = gltf->NumJoints();
		if( defPose != NULL )
		{
			for( int j = 0; j < numJoints; j++ )
			{
				if( defPose[j].w != 0.0f )
				{
					totalViolations++;
					if( maxLogRemaining > 0 )
					{
						maxLogRemaining--;
						common->Warning( "auditSkinnedModels: %s: defaultPose[%d].w != 0.0f", gltf->Name(), j );
					}
				}
			}
		}

		const int numSurfs = gltf->NumSurfaces();
		if( gltf->NumSurfaceSkinBounds() != numSurfs )
		{
			totalViolations++;
			if( maxLogRemaining > 0 )
			{
				maxLogRemaining--;
				common->Warning( "auditSkinnedModels: %s: surfaceSkinBounds.Num() (%d) != surfaces.Num() (%d)", gltf->Name(), gltf->NumSurfaceSkinBounds(), numSurfs );
			}
		}

		const idJointMat* invPose = gltf->GetInvertedDefaultPose();
		idJointMat posedJoints[256];
		idJointMat skinMats[256];
		const bool havePose = ( invPose != NULL && numJoints > 0 && numJoints <= 256 );
		if( havePose )
		{
			for( int j = 0; j < numJoints; j++ )
			{
				const float ang = 15.0f + 7.0f * ( float )j;
				const idAngles ea( ang * 0.5f, ang, ang * 0.25f );
				posedJoints[j].SetRotation( ea.ToMat3() );
				posedJoints[j].SetTranslation( idVec3( 10.0f * idMath::Sin( ( float )j ), 10.0f * idMath::Cos( ( float )j ), 5.0f * idMath::Sin( 2.0f * ( float )j ) ) );
				idJointMat::Multiply( skinMats[j], posedJoints[j], invPose[j] );
			}
		}

		for( int s = 0; s < numSurfs; s++ )
		{
			totalSurfaces++;
			const modelSurface_t* surf = gltf->Surface( s );
			const srfTriangles_t* tri = ( surf != NULL ) ? surf->geometry : NULL;
			const idDrawVert* verts = ( tri != NULL ) ? tri->verts : NULL;
			const int numVerts = ( tri != NULL ) ? tri->numVerts : 0;
			R_AuditSkinnedSurfaceVerts( gltf->Name(), s, verts, numVerts, invPose,
										havePose ? posedJoints : NULL, havePose ? skinMats : NULL,
										numJoints, gltf->GetSurfaceSkinBounds( s ),
										totalVerts, totalViolations, totalUntrusted, maxLogRemaining );
		}
	}

	common->Printf( "auditSkinnedModels: checked %d MD5 + %d rigged glTF models (%d surfaces, %d verts, posed enclosure tested, unit checks %s): %d violations, %d untrusted surfaces\n",
					checkedMd5, checkedGltf, totalSurfaces, totalVerts, unitChecksOk ? "PASS" : "FAIL", totalViolations, totalUntrusted );
}
#endif // !defined( DMAP ) && !defined( ID_RETAIL )

/*
=================
idRenderModelManagerLocal::WritePrecacheCommands
=================
*/
void idRenderModelManagerLocal::WritePrecacheCommands( idFile* f )
{
	for( int i = 0; i < models.Num(); i++ )
	{
		idRenderModel*	model = models[i];

		if( !model )
		{
			continue;
		}
		if( !model->IsReloadable() )
		{
			continue;
		}

		char	str[1024];
		idStr::snPrintf( str, sizeof( str ), "touchModel %s\n", model->Name() );
		common->Printf( "%s", str );
		f->Printf( "%s", str );
	}
}

/*
=================
idRenderModelManagerLocal::Init
=================
*/
void idRenderModelManagerLocal::Init()
{
#if !defined( DMAP )
	if( !commandList )
	{
		nvrhi::CommandListParameters params = {};
		params.enableImmediateExecution = false;
		//puncho - static index (2R R3.3): on D3D12 as on Vulkan. With NVRHI's own chunks of 64 KiB a D3D12 load made one upload chunk
		// for every 64 KiB of static data and walked the growing pool for each one (measured in the R3.2 review: 0.8 s for
		// 256 MiB in one load and 51 s for 4 GiB, against 0.4 s for 4 GiB with chunks of 64 MiB), and a static set may now
		// hold 4 GiB. The product is made in size_t, of a value from 1 to 1024 (the cvar has no range of its own)
		{
			// SRS - set upload buffer size to avoid Vulkan staging buffer fragmentation
			size_t maxBufferSize = ( size_t )idMath::ClampInt( 1, 1024, r_vkUploadBufferSizeMB.GetInteger() ) * 1024 * 1024;
			params.setUploadChunkSize( maxBufferSize );
		}
		commandList = deviceManager->GetDevice()->createCommandList( params );
	}
#endif

	cmdSystem->AddCommand( "listModels", ListModels_f, CMD_FL_RENDERER, "lists all models" );
	cmdSystem->AddCommand( "printModel", PrintModel_f, CMD_FL_RENDERER, "prints model info", idCmdSystem::ArgCompletion_ModelName );
	cmdSystem->AddCommand( "reloadModels", ReloadModels_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "reloads models" );
	cmdSystem->AddCommand( "touchModel", TouchModel_f, CMD_FL_RENDERER, "touches a model", idCmdSystem::ArgCompletion_ModelName );
#if !defined( DMAP ) && !defined( ID_RETAIL )
	cmdSystem->AddCommand( "auditSkinnedModels", AuditSkinnedModels_f, CMD_FL_RENDERER, "WP-F2: audit canonical skinning weight invariants, surfaceSkinBounds, and posed CPU-skinning enclosure" );
#endif

	insideLevelLoad = false;

	// create a default model
	idRenderModelStatic* model = new( TAG_MODEL ) idRenderModelStatic;
	model->InitEmpty( "_DEFAULT" );
	model->MakeDefaultModel();
	model->SetLevelLoadReferenced( true );
	defaultModel = model;
	AddModel( model );

#if !defined( DMAP )
	// create the beam model
	idRenderModelStatic* beam = new( TAG_MODEL ) idRenderModelBeam;
	beam->InitEmpty( "_BEAM" );
	beam->SetLevelLoadReferenced( true );
	beamModel = beam;
	AddModel( beam );

	idRenderModelStatic* sprite = new( TAG_MODEL ) idRenderModelSprite;
	sprite->InitEmpty( "_SPRITE" );
	sprite->SetLevelLoadReferenced( true );
	spriteModel = sprite;
	AddModel( sprite );
#endif
}

/*
=================
idRenderModelManagerLocal::Shutdown
=================
*/
void idRenderModelManagerLocal::Shutdown()
{
	models.DeleteContents( true );
	gltfPtrs.Clear();
	modelLookupKeys.Clear();
	lodResolvedLoad.Clear();
	gltfRedirectCache.Clear();
	gltfRedirectHash.Free();
	hash.Free();
	nameHash.Free();
	commandList.Reset();
}

/*
=================
idRenderModelManagerLocal::GetModel
=================
*/
static const idImportOptions* R_FindModelDefImportOptions( const char* modelDefName );

// WP-F1: validate bitwise equality of invertedDefaultPose between sibling LOD and base model
static void R_UpdateLodSharedRig( const idRenderModel* base, idRenderModel* sibling )
{
	idRenderModelStatic* sibStatic = dynamic_cast<idRenderModelStatic*>( sibling );
	if( sibStatic == NULL )
	{
		return;
	}
	sibStatic->sharesRigWithBase = false;
	if( base == NULL || base == sibling || base->IsDynamicModel() == DM_STATIC || sibling->IsDynamicModel() != base->IsDynamicModel() )
	{
		return;
	}
	const int numJoints = base->NumJoints();
	if( numJoints <= 0 || sibling->NumJoints() != numJoints )
	{
		return;
	}
	const idJointMat* baseInv = base->GetInvertedDefaultPose();
	const idJointMat* sibInv = sibling->GetInvertedDefaultPose();
	if( baseInv != NULL && sibInv != NULL )
	{
		const size_t invBytes = ( size_t )numJoints * sizeof( idJointMat );
		if( memcmp( sibInv, baseInv, invBytes ) == 0 )
		{
			sibStatic->sharesRigWithBase = true;
		}
	}
}

static void R_ClearModelLods( idRenderModel* model )
{
	if( model == NULL )
	{
		return;
	}
	for( int level = 1; level <= 3; level++ )
	{
		if( idRenderModelStatic* oldSib = dynamic_cast<idRenderModelStatic*>( model->Lod( level ) ) )
		{
			oldSib->sharesRigWithBase = false;
		}
		model->SetLod( level, NULL );
	}
}

void idRenderModelManagerLocal::LoadModelLods( int modelIndex )
{
	if( loadingLods || !insideLevelLoad || !modelLodEnabled || lodResolvedLoad[modelIndex] == modelLevelLoadCount )
	{
		return;
	}
	//puncho - model LOD (P2 review): resolve each model once per level load; every GetModel hit used to reset the
	// chain and probe the filesystem for a missing _lod1 again. The sibling loads below may grow both lists
	lodResolvedLoad[modelIndex] = modelLevelLoadCount;
	idRenderModel* model = models[modelIndex];
	if( model->IsDefaultModel() || model->IsStaticWorldModel() || !model->IsReloadable() )
	{
		return;
	}
	idStr base = model->Name();
	if( base.Find( '#' ) >= 0 )
	{
		return;
	}
	idStr extension;
	base.ExtractFileExtension( extension );
	base.StripFileExtension();
	if( extension.IsEmpty() || base.Find( "_lod" ) >= 0 || ( model->IsDynamicModel() != DM_STATIC && extension.Icmp( "md5mesh" ) != 0 && extension.Icmp( "gltf" ) != 0 && extension.Icmp( "glb" ) != 0 ) )
	{
		return;
	}
	const idImportOptions* lodOptions = R_FindModelDefImportOptions( model->GetModelDefName() );
	loadingLods = true;
	R_ClearModelLods( model );
	for( int level = 1; level <= 3; level++ )
	{
		const idStr name = base + va( "_lod%d.", level ) + extension;
		if( fileSystem->ReadFile( name, NULL ) < 0 ) { break; }
		idRenderModel* sibling = GetModel( name, false, lodOptions );
		if( sibling == NULL || sibling->IsDefaultModel() ) { break; }
		bool matches = ( sibling->IsDynamicModel() == model->IsDynamicModel() ) && ( sibling->NumJoints() == model->NumJoints() );
		if( model->IsDynamicModel() == DM_STATIC )
		{
			const idBounds baseBounds = model->Bounds().Expand( Max( 2.0f, 0.05f * model->Bounds().GetRadius() ) );
			const idBounds siblingBounds = sibling->Bounds();
			matches = matches && baseBounds.ContainsPoint( siblingBounds[0] ) && baseBounds.ContainsPoint( siblingBounds[1] );
		}

		for( int joint = 0; matches && joint < model->NumJoints(); joint++ )
		{
			matches = idStr::Cmp( model->GetJointName( ( jointHandle_t )joint ), sibling->GetJointName( ( jointHandle_t )joint ) ) == 0;
		}
		if( !matches )
		{
			common->Warning( "LOD %s has incompatible joints or exceeds base bounds; dropping %s chain", name.c_str(), model->Name() );
			R_ClearModelLods( model );
			break;
		}
		model->SetLod( level, sibling );
		R_UpdateLodSharedRig( model, sibling );
		sibling->SetLevelLoadReferenced( true );
	}
	loadingLods = false;
}

idRenderModel* idRenderModelManagerLocal::GetModel( const char* _modelName, bool createIfNotFound, const idImportOptions* options, bool allowGltfRedirect )
{
	DeclMediaLookup();
	if( !_modelName || !_modelName[0] )
	{
		return NULL;
	}

	idStrStatic< MAX_OSPATH > canonical = _modelName;
	canonical.ToLower();

	bool isGLTF = R_IsGltfPath( canonical.c_str() );
	const uint64 optHash = ( options != NULL && !options->commandLine.IsEmpty() ) ? R_ComputeGltfOptionsHash( options->commandLine.c_str() ) : 0;

	idStrStatic< MAX_OSPATH > extension;
	bool extensionExtracted = false;
	auto ensureExtension = [&]()
	{
		if( !extensionExtracted )
		{
			idStrStatic< MAX_OSPATH > extPath = canonical;
			if( isGLTF )
			{
				gltfManager::StripIdentifier( extPath );
			}
			extPath.ExtractFileExtension( extension );
			extensionExtracted = true;
		}
	};

	idStrStatic< MAX_OSPATH + 24 > lookupKey;
	if( !allowGltfRedirect && !isGLTF )
	{
		lookupKey = canonical;
		lookupKey += "?legacy";
	}
	else if( optHash != 0 )
	{
		bool useOptKey = isGLTF;
		if( !useOptKey && allowGltfRedirect && r_preferGltf.GetBool() )
		{
			ensureExtension();
			useOptKey = R_IsGltfReplaceableExtension( extension );
		}
		if( useOptKey )
		{
			lookupKey.Format( "%s@%016llx", canonical.c_str(), ( unsigned long long )optHash );
		}
		else
		{
			lookupKey = canonical;
		}
	}
	else
	{
		lookupKey = canonical;
	}

	// Check resident cache BEFORE touching VFS redirects
	auto findCachedIndex = [&]() -> int
	{
		const int key = hash.GenerateKey( lookupKey, false );
		for( int i = hash.First( key ); i != -1; i = hash.Next( i ) )
		{
			if( modelLookupKeys[i].Icmp( lookupKey ) == 0 )
			{
				return i;
			}
		}
		if( !allowGltfRedirect && !isGLTF )
		{
			const int canonKey = hash.GenerateKey( canonical, false );
			for( int i = hash.First( canonKey ); i != -1; i = hash.Next( i ) )
			{
				if( gltfPtrs[i] == NULL && modelLookupKeys[i].Icmp( canonical ) == 0 )
				{
					return i;
				}
			}
		}
		return -1;
	};

	// the per-level entry that says which glTF file, if any, is drawn in place of a model of a replaceable format
	auto redirectIndex = [&]() -> int
	{
		ensureExtension();
		if( r_preferGltf.IsModified() )
		{
			gltfRedirectCache.Clear();
			gltfRedirectHash.Free();
			r_preferGltf.ClearModified();
		}

		const int rKey = gltfRedirectHash.GenerateKey( canonical, false );
		int rIdx = -1;
		for( int i = gltfRedirectHash.First( rKey ); i != -1; i = gltfRedirectHash.Next( i ) )
		{
			if( gltfRedirectCache[i].requestedName.Icmp( canonical ) == 0 )
			{
				rIdx = i;
				break;
			}
		}

		if( rIdx == -1 )
		{
			gltfRedirectEntry_t entry;
			entry.requestedName = canonical;

			idStrStatic< MAX_OSPATH > stem = canonical;
			stem.StripFileExtension();

			const char* candExts[4] = { GLTF_GLB_EXT, GLTF_EXT, GLTF_GLB_EXT, GLTF_EXT };
			idStrStatic< MAX_OSPATH > cand;
			resolvedFile_t resolved;
			for( int c = 0; c < 4; c++ )
			{
				switch( c )
				{
					case 0: cand.Format( "%s.%s.%s", stem.c_str(), extension.c_str(), GLTF_GLB_EXT ); break;
					case 1: cand.Format( "%s.%s.%s", stem.c_str(), extension.c_str(), GLTF_EXT ); break;
					case 2: cand.Format( "%s.%s", stem.c_str(), GLTF_GLB_EXT ); break;
					default: cand.Format( "%s.%s", stem.c_str(), GLTF_EXT ); break;
				}
				if( fileSystem->LocateFile( cand.c_str(), resolved, FSFLAG_SEARCH_DIRS ) )
				{
					entry.resolvedSource = cand.c_str();
					entry.resolvedExt = candExts[c];
					break;
				}
			}

			rIdx = gltfRedirectCache.Append( entry );
			gltfRedirectHash.Add( rKey, rIdx );
		}
		return rIdx;
	};

	int cachedIdx = findCachedIndex();
	if( cachedIdx != -1 && allowGltfRedirect && !isGLTF && !models[cachedIdx]->IsLoaded() )
	{
		ensureExtension();
		if( R_IsGltfReplaceableExtension( extension ) && extension.Icmp( MD5_MESH_EXT ) != 0 )
		{
			// purged for this level: the glTF file may have come or gone since the last one. The old model is retired, not deleted, and
			// its name goes to a new one. An .md5mesh keeps its model, which the modelDefs hold by pointer
			const idStr replacement = r_preferGltf.GetBool() ? gltfRedirectCache[ redirectIndex() ].resolvedSource : idStr();
			const idStr used = ( gltfPtrs[cachedIdx] != NULL ) ? gltfPtrs[cachedIdx]->GetResolvedGltfSource() : idStr();
			if( replacement.Icmp( used ) != 0 )
			{
				hash.Remove( hash.GenerateKey( modelLookupKeys[cachedIdx], false ), cachedIdx );
				modelLookupKeys[cachedIdx] += "?replaced";
				hash.Add( hash.GenerateKey( modelLookupKeys[cachedIdx], false ), cachedIdx );
				cachedIdx = -1;
			}
		}
	}
	if( cachedIdx != -1 )
	{
		idRenderModel* model = models[cachedIdx];
		if( !model->IsLoaded() )
		{
			// a purged model's first reference this load: binary load, else parse
			idScopedLoadSpan modelSpan( SPAN_MDL_LOAD );

			idRenderModelGLTF* cachedGltf = gltfPtrs[cachedIdx];
			const bool entryIsGLTF = ( cachedGltf != NULL );
			const char* resolvedSrcPtr = entryIsGLTF ? cachedGltf->GetResolvedGltfSource().c_str() : "";
			idStrStatic< MAX_OSPATH > entryExt;
			if( entryIsGLTF && resolvedSrcPtr[0] != '\0' )
			{
				idStrStatic< MAX_OSPATH > extSrc = resolvedSrcPtr;
				gltfManager::StripIdentifier( extSrc );
				extSrc.ExtractFileExtension( entryExt );
			}
			else
			{
				ensureExtension();
				entryExt = extension;
			}

			idStr generatedFileName = R_BuildGeneratedModelFileName( canonical, entryExt, entryIsGLTF,
				entryIsGLTF ? optHash : 0, resolvedSrcPtr );

			idStrStatic< MAX_OSPATH > sourceRelPath;
			if( entryIsGLTF )
			{
				sourceRelPath = ( resolvedSrcPtr[0] != '\0' ) ? resolvedSrcPtr : canonical.c_str();
				int gltfMeshId = -1;
				idStr gltfMeshName;
				gltfManager::ExtractIdentifier( sourceRelPath, gltfMeshId, gltfMeshName );
			}
			else
			{
				sourceRelPath = canonical.c_str();
			}

			if( model->SupportsBinaryModel() && binaryLoadRenderModels.GetBool() )
			{
				R_LoadOrRebuildBinaryModel( model, cachedGltf, canonical.c_str(), sourceRelPath.c_str(),
											generatedFileName.c_str(), options, true );
			}
			else
			{
				if( entryIsGLTF )
				{
					model->InitFromFile( canonical, options );
				}
				else
				{
					model->LoadModel();
				}
			}
		}
		else
		{
			if( insideLevelLoad && !model->IsLevelLoadReferenced() )
			{
				// we are reusing a model already in memory, but
				// touch all the materials to make sure they stay
				// in memory as well
				model->TouchData();
			}
		}

		model->SetLevelLoadReferenced( true );
		LoadModelLods( cachedIdx );
		return model;
	}

	ensureExtension();

	// On cache miss, consult per-level redirect cache when r_preferGltf is active
	idStrStatic< MAX_OSPATH > resolvedGltfSource;
	if( !isGLTF && allowGltfRedirect && r_preferGltf.GetBool() && R_IsGltfReplaceableExtension( extension ) )
	{
		const int rIdx = redirectIndex();
		if( !gltfRedirectCache[rIdx].resolvedSource.IsEmpty() )
		{
			resolvedGltfSource = gltfRedirectCache[rIdx].resolvedSource;
			extension = gltfRedirectCache[rIdx].resolvedExt;
			isGLTF = true;
		}
	}

	// see if we can load it

	// determine which subclass of idRenderModel to initialize

	idRenderModel* model = NULL;
	idRenderModelGLTF* gltfModel = NULL;

	// HvG: GLTF 2 support
	if( isGLTF )
	{
		gltfModel = new( TAG_MODEL ) idRenderModelGLTF;
		const char* gltfSource = !resolvedGltfSource.IsEmpty() ? resolvedGltfSource.c_str() : canonical.c_str();
		gltfModel->SetRequestedNameAndSource( canonical.c_str(), gltfSource );
		model = gltfModel;
	}
	// RB: Wavefront OBJ
	else if( ( extension.Icmp( "obj" ) == 0 )
			 || ( extension.Icmp( "ase" ) == 0 ) || ( extension.Icmp( "lwo" ) == 0 )
			 || ( extension.Icmp( "flt" ) == 0 ) || ( extension.Icmp( "ma" ) == 0 ) )
	{
		model = new( TAG_MODEL ) idRenderModelStatic;
	}
#if !defined( DMAP )
	else if( extension.Icmp( MD5_MESH_EXT ) == 0 )
	{
		model = new( TAG_MODEL ) idRenderModelMD5;
	}
	else if( extension.Icmp( "md3" ) == 0 )
	{
		model = new( TAG_MODEL ) idRenderModelMD3;
	}
	else if( extension.Icmp( "prt" ) == 0 )
	{
		model = new( TAG_MODEL ) idRenderModelPrt;
	}
	else if( extension.Icmp( "liquid" ) == 0 )
	{
		model = new( TAG_MODEL ) idRenderModelLiquid;
	}
#endif

	idStrStatic< MAX_OSPATH > generatedFileName;

	if( model != NULL )
	{
		// a model's first reference: binary load, else parse and write the binary (binaryLoadRenderModels is on by default)
		idScopedLoadSpan modelSpan( SPAN_MDL_LOAD );

		generatedFileName = R_BuildGeneratedModelFileName( canonical.c_str(), extension.c_str(), isGLTF,
			isGLTF ? optHash : 0, resolvedGltfSource.c_str() );

		if( !model->SupportsBinaryModel() || !binaryLoadRenderModels.GetBool() )
		{
			model->InitFromFile( canonical, options );
		}
		else
		{
			idStrStatic< MAX_OSPATH > sourceRelPath;
			if( isGLTF )
			{
				sourceRelPath = !resolvedGltfSource.IsEmpty() ? resolvedGltfSource.c_str() : canonical.c_str();
				int gltfMeshId = -1;
				idStr gltfMeshName;
				gltfManager::ExtractIdentifier( sourceRelPath, gltfMeshId, gltfMeshName );
			}
			else
			{
				sourceRelPath = canonical.c_str();
			}

			R_LoadOrRebuildBinaryModel( model, gltfModel, canonical.c_str(), sourceRelPath.c_str(),
										generatedFileName.c_str(), options, false );
		}
	}

	// Not one of the known formats
	if( model == NULL )
	{
		if( extension.Length() )
		{
			common->Warning( "unknown model type '%s'", canonical.c_str() );
		}

		if( !createIfNotFound )
		{
			return NULL;
		}

		idRenderModelStatic*	smodel = new( TAG_MODEL ) idRenderModelStatic;
		smodel->InitEmpty( canonical );
		smodel->MakeDefaultModel();

		model = smodel;
	}

	if( cvarSystem->GetCVarBool( "fs_buildresources" ) )
	{
		fileSystem->AddModelPreload( canonical );
	}
	model->SetLevelLoadReferenced( true );

	if( !createIfNotFound && model->IsDefaultModel() )
	{
		delete model;
		model = NULL;

		return NULL;
	}

	if( cvarSystem->GetCVarBool( "fs_buildgame" ) )
	{
		fileSystem->AddModelPreload( model->Name() );
	}

	// RB begin
#if !defined( DMAP )
	if( postLoadExportModels.GetBool() && ( model != defaultModel && model != beamModel && model != spriteModel ) )
	{
		idStrStatic< MAX_OSPATH > exportedFileName;

		exportedFileName = "exported/rendermodels/";

		if( com_editors & EDITOR_EXPORTDEFS )
		{
			exportedFileName = "_tb/";
		}

		exportedFileName.AppendPath( canonical );
		exportedFileName.SetFileExtension( ".obj" );

		ID_TIME_T sourceTimeStamp = fileSystem->GetTimestamp( canonical );
		ID_TIME_T timeStamp = fileSystem->GetTimestamp( exportedFileName );

		// TODO only update if generated has changed

		//if( timeStamp == FILE_NOT_FOUND_TIMESTAMP )
		{
			idFileLocal objFile( fileSystem->OpenFileWrite( exportedFileName, "fs_basepath" ) );
			idLib::Printf( "Writing %s\n", exportedFileName.c_str() );

			exportedFileName.SetFileExtension( ".mtl" );
			idFileLocal mtlFile( fileSystem->OpenFileWrite( exportedFileName, "fs_basepath" ) );

			model->ExportOBJ( objFile, mtlFile );
		}
	}
#endif
	// RB end

	AddModelInternal( model, gltfModel, lookupKey.c_str() );
	LoadModelLods( models.Num() - 1 );

	return model;
}

/*
=================
idRenderModelManagerLocal::AllocModel
=================
*/
idRenderModel* idRenderModelManagerLocal::AllocModel()
{
	return new( TAG_MODEL ) idRenderModelStatic();
}

/*
=================
idRenderModelManagerLocal::FreeModel
=================
*/
void idRenderModelManagerLocal::FreeModel( idRenderModel* model )
{
	if( !model )
	{
		return;
	}
	if( !dynamic_cast<idRenderModelStatic*>( model ) )
	{
		common->Error( "idRenderModelManager::FreeModel: model '%s' is not a static model", model->Name() );
		return;
	}
	if( model == defaultModel )
	{
		common->Error( "idRenderModelManager::FreeModel: can't free the default model" );
		return;
	}
	if( model == beamModel )
	{
		common->Error( "idRenderModelManager::FreeModel: can't free the beam model" );
		return;
	}
	if( model == spriteModel )
	{
		common->Error( "idRenderModelManager::FreeModel: can't free the sprite model" );
		return;
	}

	R_CheckForEntityDefsUsingModel( model );

	delete model;
}

/*
=================
idRenderModelManagerLocal::FindModel
=================
*/
idRenderModel* idRenderModelManagerLocal::FindModel( const char* modelName, const idImportOptions* options )
{
	return GetModel( modelName, true, options, true );
}

/*
=================
idRenderModelManagerLocal::CheckModel
=================
*/
idRenderModel* idRenderModelManagerLocal::CheckModel( const char* modelName )
{
	return GetModel( modelName, false, nullptr, true );
}

/*
=================
idRenderModelManagerLocal::FindModelLegacy
=================
*/
idRenderModel* idRenderModelManagerLocal::FindModelLegacy( const char* modelName )
{
	return GetModel( modelName, true, nullptr, false );
}

/*
=================
idRenderModelManagerLocal::CheckModelLegacy
=================
*/
idRenderModel* idRenderModelManagerLocal::CheckModelLegacy( const char* modelName )
{
	return GetModel( modelName, false, nullptr, false );
}

/*
=================
idRenderModelManagerLocal::DefaultModel
=================
*/
idRenderModel* idRenderModelManagerLocal::DefaultModel()
{
	return defaultModel;
}

/*
=================
idRenderModelManagerLocal::AddModelInternal
=================
*/
void idRenderModelManagerLocal::AddModelInternal( idRenderModel* model, idRenderModelGLTF* gltfModel, const char* lookupKey )
{
	const idStr keyStr = ( lookupKey != NULL && lookupKey[0] != '\0' ) ? idStr( lookupKey ) : idStr( model->Name() );
	const int idx = models.Append( model );
	hash.Add( hash.GenerateKey( keyStr, false ), idx );
	nameHash.Add( nameHash.GenerateKey( model->Name(), false ), idx );
	gltfPtrs.Append( gltfModel );
	modelLookupKeys.Append( keyStr );
	lodResolvedLoad.Append( 0 );
}

/*
=================
idRenderModelManagerLocal::AddModel
=================
*/
void idRenderModelManagerLocal::AddModel( idRenderModel* model )
{
	AddModelInternal( model, NULL, model->Name() );
}

/*
=================
idRenderModelManagerLocal::RemoveModel
=================
*/
void idRenderModelManagerLocal::RemoveModel( idRenderModel* model )
{
	int index = models.FindIndex( model );
	if( index != -1 )
	{
		hash.RemoveIndex( hash.GenerateKey( modelLookupKeys[index], false ), index );
		nameHash.RemoveIndex( nameHash.GenerateKey( models[index]->Name(), false ), index );
		models.RemoveIndex( index );
		gltfPtrs.RemoveIndex( index );
		modelLookupKeys.RemoveIndex( index );
		lodResolvedLoad.RemoveIndex( index );
	}
}

/*
=================
idRenderModelManagerLocal::ReloadModels
=================
*/
#include "../d3xp/anim/Anim.h" // RB: required for idDeclModelDef

static const idImportOptions* R_FindModelDefImportOptions( const char* modelDefName )
{
#if !defined( DMAP )
	if( modelDefName != NULL && modelDefName[0] != '\0' )
	{
		const idDeclModelDef* modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, modelDefName, false ) );
		if( modelDef != NULL )
		{
			return modelDef->GetImportOptions();
		}
	}
#endif
	return NULL;
}

#if !defined( DMAP )
// whether a static set ( VertexCache.h ) takes that many bytes more without ending in its fatal error
static bool StaticSetHasRoom( cacheType_t type, int64 bytes )
{
	const int64 limit = vertexCache.staticSplit ? vertexCache.StaticSizeBytes( type ) : vertexCache.StaticCapBytes( type );
	return vertexCache.StaticUsedBytes( type ) + bytes <= limit;
}

// the static buffers of one model: its deform caches and its surfaces
static void CreateStaticBuffersForModel( idRenderModel* model, nvrhi::ICommandList* commandList )
{
	model->CreateBuffers( commandList );
	if( !model->IsLoaded() )
	{
		return;
	}
	if( model->IsStaticWorldModel() )
	{
		R_CreateStaticBuffersForAreaModel( model, commandList );		// track F ( F7k ): shared blocks
	}
	else if( model->IsDynamicModel() == DM_STATIC && model->NumSurfaces() >= 2 )
	{
		R_CreateStaticBuffersForStaticModel( model, commandList, r_staticModelBlocks.GetBool() );
	}
	else
	{
		for( int j = 0; j < model->NumSurfaces(); j++ )
		{
			srfTriangles_t* tri = model->Surface( j )->geometry;
			if( tri != NULL )
			{
				R_CreateStaticBuffersForTri( *tri, commandList );
			}
		}
	}
}
#endif

void idRenderModelManagerLocal::ReloadModels( bool forceAll )
{
#if !defined( DMAP )
	if( forceAll )
	{
		common->Printf( "Reloading all model files...\n" );
	}
	else
	{
		common->Printf( "Checking for changed model files...\n" );
	}

	gltfRedirectCache.Clear();
	gltfRedirectHash.Free();

	// what there is to reload first: when nothing is, the world keeps its interactions
	idList<int, TAG_MODEL> reload;
	idList<const idDeclModelDef*, TAG_MODEL> reloadDefs;
	int numWithoutSource = 0;

	// skip the default model at index 0
	for( int i = 1; i < models.Num(); i++ )
	{
		idRenderModel*	model = models[i];
		idRenderModelGLTF* gltfModel = gltfPtrs[i];

		// we may want to allow world model reloading in the future, but we don't now
		if( !model->IsReloadable() )
		{
			continue;
		}
		// B-MIN-3: skip retired glTF-redirected placeholders
		if( modelLookupKeys[i].Find( "?replaced", false ) != -1 )
		{
			continue;
		}

		bool isGLTF = ( gltfModel != NULL ) || gltfManager::IsGltfFile( model->Name() );
		idStr filename = ( gltfModel != NULL && !gltfModel->GetResolvedGltfSource().IsEmpty() ) ? gltfModel->GetResolvedGltfSource() : idStr( model->Name() );
		const idDeclModelDef* modelDef = NULL;

		// check timestamp
		ID_TIME_T current = FILE_NOT_FOUND_TIMESTAMP;

		if( isGLTF )
		{
			idStr meshName;
			int meshID = -1;
			gltfManager::ExtractIdentifier( filename, meshID, meshName );
			current = idRenderModelGLTF::GetSourceTimestamp( filename );
		}
		else
		{
			fileSystem->ReadFile( filename, NULL, &current );
		}
		if( current == FILE_NOT_FOUND_TIMESTAMP )
		{
			// the stock models come as their caches alone: read from a source that is not there, each would turn into the
			// default model, and a monster without its joints ends the map
			numWithoutSource++;
			continue;
		}

		// B-MAJ-4: always resolve the modelDef so `reloadModels all` keeps .def import options and decl timestamps
		const char* modelDefName = model->GetModelDefName();
		if( idStr::Cmp( modelDefName, "" ) != 0 )
		{
			modelDef = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, modelDefName, false ) );
		}

		if( !forceAll )
		{
			if( modelDef != NULL )
			{
				ID_TIME_T defCurrent = modelDef->GetSourceFileTimestamp();
				if( current <= model->Timestamp() && defCurrent <= model->DeclTimestamp() )
				{
					continue;
				}
			}
			else
			{
				if( current <= model->Timestamp() )
				{
					continue;
				}
			}
		}

		reload.Append( i );
		reloadDefs.Append( modelDef );
	}
	if( reload.Num() == 0 )
	{
		common->Printf( forceAll ? "no model has a source file\n" : "no model file changed\n" );
		return;
	}

	R_FreeDerivedData();

	int64 bytes = 0;
	for( int r = 0; r < reload.Num(); r++ )
	{
		idRenderModel*	model = models[reload[r]];
		idRenderModelGLTF* gltfModel = gltfPtrs[reload[r]];
		const idDeclModelDef* modelDef = reloadDefs[r];
		const bool isGLTF = ( gltfModel != NULL ) || gltfManager::IsGltfFile( model->Name() );

		const idImportOptions* options = NULL;
		idImportOptions localOpts;
		if( modelDef != NULL )
		{
			options = modelDef->GetImportOptions();
		}
		else if( gltfModel != NULL && !gltfModel->GetCommandLine().IsEmpty() )
		{
			localOpts.Init( gltfModel->GetCommandLine().c_str(), model->Name() );
			options = &localOpts;
		}

		common->DPrintf( "^1Reloading %s.\n", model->Name() );

		if( isGLTF )
		{
			model->InitFromFile( model->Name(), options );
		}
		else
		{
			model->LoadModel();
		}
		bytes += model->Memory();
	}

	// WP-F1: re-validate bitwise invertedDefaultPose equality for all LOD chains after hot-reload
	for( int i = 1; i < models.Num(); i++ )
	{
		idRenderModel* baseModel = models[ i ];
		if( baseModel == NULL || baseModel->NumLods() <= 0 )
		{
			continue;
		}
		for( int level = 1; level <= baseModel->NumLods(); level++ )
		{
			R_UpdateLodSharedRig( baseModel, baseModel->Lod( level ) );
		}
	}

	// The new geometry goes into the static buffers, as a level load puts it there: without them each surface is copied into the
	// frame's buffers every frame, by every job that draws it. What the old geometry held there stays until the next level
	// load, so a reload that would fill a set leaves it out. Twice the models' memory is more than either set takes
	const bool modelsFit = StaticSetHasRoom( CACHE_VERTEX, bytes * 2 ) && StaticSetHasRoom( CACHE_INDEX, bytes * 2 );
	if( modelsFit )
	{
		vertexCache.BeginStaticSlice();
		commandList->open();
		for( int r = 0; r < reload.Num(); r++ )
		{
			CreateStaticBuffersForModel( models[reload[r]], commandList );
			vertexCache.FlushStaticUploads( commandList );
		}
		commandList->close();
		deviceManager->GetDevice()->executeCommandList( commandList );
		vertexCache.EndStaticSlice();
	}

	// we must force the world to regenerate, because models may
	// have changed size, making their references invalid
	R_ReCreateWorldReferences();

	// and the level's interactions again, which went with the derived data: an entity with noDynamicInteractions gets no light
	// without them. They take no more of the index set than is in it now
	bool interactionsFit = true;
	for( int i = 0; i < tr.worlds.Num(); i++ )
	{
		if( tr.worlds[i]->interactionTableHeight == 0 )
		{
			continue;	// no level was loaded in it
		}
		if( !StaticSetHasRoom( CACHE_INDEX, vertexCache.StaticUsedBytes( CACHE_INDEX ) ) )
		{
			interactionsFit = false;
			continue;
		}
		vertexCache.BeginStaticSlice();
		tr.worlds[i]->GenerateAllInteractions();
		vertexCache.EndStaticSlice();
	}
	common->Printf( "%d models reloaded, %d have no source file and stay as they are\n", reload.Num(), numWithoutSource );
	if( !modelsFit || !interactionsFit )
	{
		common->Warning( "reloadModels: the static buffers have no room for another copy of %s: drawing is slower until the map is loaded again", modelsFit ? "the level's light triangles" : "the models" );
	}
#endif
}

void idRenderModelManagerLocal::CreateMeshBuffers( nvrhi::ICommandList* commandList )
{
	for( int i = 0; i < models.Num(); i++ )
	{
		idRenderModel* model = models[i];

		// Upload vertices and indices and shadow vertices into the vertex cache.
		assert( false && "Stephen should implement me!" );
	}
}

/*
=================
idRenderModelManagerLocal::FreeModelVertexCaches
=================
*/
void idRenderModelManagerLocal::FreeModelVertexCaches()
{
	for( int i = 0; i < models.Num(); i++ )
	{
		idRenderModel* model = models[i];
		model->FreeVertexCache();
	}
}

/*
=================
idRenderModelManagerLocal::BeginLevelLoad
=================
*/
void idRenderModelManagerLocal::BeginLevelLoad()
{
	modelLevelLoadCount++;
	#if defined( DMAP )
	modelLodEnabled = false;
	#else
	modelLodEnabled = r_modelLod.GetBool();
	#endif
	insideLevelLoad = true;
	gltfRedirectCache.Clear();
	gltfRedirectHash.Free();

	for( int i = 0; i < models.Num(); i++ )
	{
		idRenderModel* model = models[i];

		// always reload all models
		if( common->LevelKeepGrace() == 0 && model->IsReloadable() )
		{
			R_CheckForEntityDefsUsingModel( model );
			model->PurgeModel();
		}

		model->SetLevelLoadReferenced( false );
		R_ClearModelLods( model );
	}

#if !defined( DMAP )
	{
		idScopedLoadSpan freeSpan( SPAN_FREE_STATIC );
		//puncho - static arena (P2b.1.8): latches r_staticArenaSplit; at split 1 a load that keeps the models above
		// (LevelKeepGrace() >= 1) frees only segment 1, so the kept models' static handles stay valid; any other load frees both
		vertexCache.BeginStaticLoad( common->LevelKeepGrace() >= 1 );
	}
#endif
}

/*
=================
idRenderModelManagerLocal::Preload
=================
*/
void idRenderModelManagerLocal::Preload( const idPreloadManifest& manifest )
{
	if( preload_MapModels.GetBool() )
	{
		// preload this levels images
		int	start = Sys_Milliseconds();
		int numLoaded = 0;
		idList< preloadSort_t > preloadSort;
		preloadSort.Resize( manifest.NumResources() );
		for( int i = 0; i < manifest.NumResources(); i++ )
		{
			const preloadEntry_s& p = manifest.GetPreloadByIndex( i );
			idStrStatic< MAX_OSPATH > filename;
			if( p.resType == PRELOAD_MODEL )
			{
				idStrStatic< MAX_OSPATH > canonical = p.resourceName;
				canonical.ToLower();
				const bool isGLTF = R_IsGltfPath( canonical.c_str() );
				idStrStatic< MAX_OSPATH > basePath = canonical;
				if( isGLTF )
				{
					gltfManager::StripIdentifier( basePath );
				}
				idStrStatic< 16 > ext;
				basePath.ExtractFileExtension( ext );

				bool foundRedirectEntry = false;
				if( !isGLTF && r_preferGltf.GetBool() && R_IsGltfReplaceableExtension( ext ) )
				{
					idStrStatic< MAX_OSPATH > stem = canonical;
					stem.StripFileExtension();
					const char* candExts[4] = { GLTF_GLB_EXT, GLTF_EXT, GLTF_GLB_EXT, GLTF_EXT };
					idStrStatic< MAX_OSPATH > cand;
					for( int c = 0; c < 4; c++ )
					{
						switch( c )
						{
							case 0: cand.Format( "%s.%s.%s", stem.c_str(), ext.c_str(), GLTF_GLB_EXT ); break;
							case 1: cand.Format( "%s.%s.%s", stem.c_str(), ext.c_str(), GLTF_EXT ); break;
							case 2: cand.Format( "%s.%s", stem.c_str(), GLTF_GLB_EXT ); break;
							default: cand.Format( "%s.%s", stem.c_str(), GLTF_EXT ); break;
						}
						idStr candCache = R_BuildGeneratedModelFileName( canonical, candExts[c], true, 0, cand.c_str() );
						uint32 sortPackId = 0;
						uint64 sortOfs = 0;
						if( fileSystem->GetPackSortKey( candCache, sortPackId, sortOfs ) )
						{
							preloadSort_t ps = {};
							ps.packId = sortPackId;
							ps.idx = i;
							ps.ofs = sortOfs;
							preloadSort.Append( ps );
							foundRedirectEntry = true;
							break;
						}
					}
				}
				if( !foundRedirectEntry )
				{
					idStr built = R_BuildGeneratedModelFileName( canonical, ext, isGLTF );
					filename = built.c_str();
				}
			}
			if( p.resType == PRELOAD_PARTICLE )
			{
				filename = "generated/particles/";
				filename += p.resourceName;
				filename += ".bprt";
			}
			if( !filename.IsEmpty() )
			{
				uint32 sortPackId = 0;
				uint64 sortOfs = 0;
				if( fileSystem->GetPackSortKey( filename, sortPackId, sortOfs ) )
				{
					preloadSort_t ps = {};
					ps.packId = sortPackId;
					ps.idx = i;
					ps.ofs = sortOfs;
					preloadSort.Append( ps );
				}
			}
		}

		preloadSort.SortWithTemplate( idSort_Preload() );

		for( int i = 0; i < preloadSort.Num(); i++ )
		{
			const preloadSort_t& ps = preloadSort[ i ];
			const preloadEntry_s& p = manifest.GetPreloadByIndex( ps.idx );
			if( p.resType == PRELOAD_MODEL )
			{
				idRenderModel* model = FindModel( p.resourceName );
				if( model != NULL )
				{
					model->SetLevelLoadReferenced( true );
				}
			}
			else if( p.resType == PRELOAD_PARTICLE )
			{
				declManager->FindType( DECL_PARTICLE, p.resourceName );
			}
			numLoaded++;
		}

		int	end = Sys_Milliseconds();
		common->Printf( "%05d models preloaded ( or were already loaded ) in %5.1f seconds\n", numLoaded, ( end - start ) * 0.001 );
		common->Printf( "----------------------------------------\n" );
	}
}

#if !defined( DMAP )
//puncho start - static arena (P2b.1.8): the static segment a model's buffers and deform caches go to. Persistent are
// the reloadable models and the default models (_DEFAULT and a missing file's placeholder: not reloadable, but the
// manager's own and never purged); every other non-reloadable model is a render world's, freed with its map. The latch
// (split 1 and LevelKeepGrace() >= 1, BeginStaticLoad) comes first, so split 0 makes no model call here
static int StaticSegmentForModel( const idRenderModel* model )
{
	return ( vertexCache.staticKeepPersistent && ( model->IsReloadable() || model->IsDefaultModel() ) ) ? 0 : 1;
}
//puncho end
#endif

/*
=================
idRenderModelManagerLocal::EndLevelLoad
=================
*/
void idRenderModelManagerLocal::EndLevelLoad()
{
	const uint64 transitionMetricStart = Sys_Microseconds();
	common->Printf( "----- idRenderModelManagerLocal::EndLevelLoad -----\n" );

	uint64 transitionBufferUs = 0, transitionStaticUs = 0;
	int start = Sys_Milliseconds();

	insideLevelLoad = false;
	int	purgeCount = 0;
	int	keepCount = 0;
	int	loadCount = 0;
	int pinnedCount = 0;

	// purge any models not touched
	for( int i = 0; i < models.Num(); i++ )
	{
		idRenderModel* model = models[i];

		const bool pinned = model->IsLoaded() && common->IsLevelAssetPinned( PRELOAD_MODEL, model->Name() );
		pinnedCount += pinned ? 1 : 0;
		if( model->IsLevelLoadReferenced() || pinned )
		{
			model->lastUseLoad = modelLevelLoadCount;
		}
		if( !model->IsLevelLoadReferenced() && !pinned && model->IsLoaded() && model->IsReloadable() && modelLevelLoadCount - model->lastUseLoad >= common->LevelKeepGrace() )
		{
//			common->Printf( "purging %s\n", model->Name() );

			purgeCount++;

			R_CheckForEntityDefsUsingModel( model );

			model->PurgeModel();

		}
		else
		{

//			common->Printf( "keeping %s\n", model->Name() );

			keepCount++;
		}

		common->UpdateLevelLoadPacifier();
	}

	// load any new ones
	for( int i = 0; i < models.Num(); i++ )
	{
		common->UpdateLevelLoadPacifier();


		idRenderModel* model = models[i];

		if( model->IsLevelLoadReferenced() && !model->IsLoaded() && model->IsReloadable() )
		{
			loadCount++;
			idScopedLoadSpan modelSpan( SPAN_MDL_LOAD );
			model->LoadModel();
		}
	}

#if !defined( DMAP )
	commandList->open();

	//puncho start - static arena (P2b.1.8): at LevelKeepGrace() >= 1 a persistent model (StaticSegmentForModel) and its
	// deform caches go to segment 0, which the next such load keeps; the map's own models (_area, inline) and everything
	// at grace 0 go to segment 1. The preflight runs the two upload loops' calls in measure mode first (the command list
	// is open but unused: each creation function reports the bytes its kept handles hold or the bytes it would ask for,
	// and uploads nothing); then EndStaticPreflight resets segment 0 (a new generation: all of it re-uploads below) when
	// keeping it would not fit or more than a quarter of it is dead. With segment 0 empty there is no walk
	if( vertexCache.BeginStaticPreflight() )
	{
		const uint64 preflightStart = Sys_Microseconds();
		for( int i = 0; i < models.Num(); i++ )
		{
			idRenderModel* model = models[i];
			vertexCache.SetStaticSegment( StaticSegmentForModel( model ) );
			model->CreateBuffers( commandList );
			if( model->IsLoaded() && model->IsStaticWorldModel() )
			{
				R_CreateStaticBuffersForAreaModel( model, commandList );		// track F ( F7k ): shared blocks
			}
			else if( model->IsLoaded() && model->IsDynamicModel() == DM_STATIC && model->NumSurfaces() >= 2 )
			{
				R_CreateStaticBuffersForStaticModel( model, commandList, r_staticModelBlocks.GetBool() );
			}
			else if( model->IsLoaded() )
			{
				for( int j = 0; j < model->NumSurfaces(); j++ )
				{
					srfTriangles_t* tri = model->Surface( j )->geometry;
					if( tri != NULL )
					{
						R_CreateStaticBuffersForTri( *tri, commandList );
					}
				}
			}
		}
		vertexCache.EndStaticPreflight( Sys_Microseconds() - preflightStart );
	}
	//puncho end
	//puncho - static index (2R R3.3): the upload loops begin. A static set that runs full grows from here on, through this list
	vertexCache.BeginStaticUploads( commandList );

	//puncho - static arena (P2b.1.8): a model holding static data after the loops counts in its segment
	// (staticSegmentModels): its deform caches in the first loop or its surfaces in the second (no model class has both:
	// MD5 and liquid surfaces are their instances')
	for( int i = 0; i < models.Num(); i++ )
	{
		idRenderModel* model = models[i];
		//puncho start - static arena (P2b.1.8)
		const int segment = StaticSegmentForModel( model );
		const int reports = vertexCache.staticReports;
		vertexCache.SetStaticSegment( segment );
		//puncho end
		const uint64 bufferStart = Sys_Microseconds();
		model->CreateBuffers( commandList );
		transitionBufferUs += Sys_Microseconds() - bufferStart;
		vertexCache.staticSegmentModels[segment] += ( vertexCache.staticReports != reports ) ? 1 : 0;	//puncho - static arena (P2b.1.8)
		vertexCache.FlushStaticUploads( commandList );	//puncho - static index (2R R3.3): the list is executed whenever 32 MiB of static uploads wait in it
	}

	// create static vertex/index buffers for all models
	for( int i = 0; i < models.Num(); i++ )
	{
		idRenderModel* model = models[i];
		if( model->IsLoaded() )
		{
			//puncho start - static arena (P2b.1.8)
			const int segment = StaticSegmentForModel( model );
			const int reports = vertexCache.staticReports;
			vertexCache.SetStaticSegment( segment );
			//puncho end
			if( model->IsStaticWorldModel() )
			{
				const uint64 uploadStart = Sys_Microseconds();
				R_CreateStaticBuffersForAreaModel( model, commandList );		// track F ( F7k ): shared blocks
				transitionStaticUs += Sys_Microseconds() - uploadStart;
				//puncho - static index (2R R3.3): the list is executed whenever 32 MiB of static uploads wait in it. Behind each
				// surface, and not behind each model: one model (a large area of an outdoor map) can hold far more than that
				// (renderer join v0001.3w: R_CreateStaticBuffersForAreaModel also flushes behind each of its blocks)
				vertexCache.FlushStaticUploads( commandList );
			}
			else if( model->IsDynamicModel() == DM_STATIC && model->NumSurfaces() >= 2 )
			{
				const uint64 uploadStart = Sys_Microseconds();
				R_CreateStaticBuffersForStaticModel( model, commandList, r_staticModelBlocks.GetBool() );
				transitionStaticUs += Sys_Microseconds() - uploadStart;
				vertexCache.FlushStaticUploads( commandList );
			}
			else
			{
				for( int j = 0; j < model->NumSurfaces(); j++ )
				{
					srfTriangles_t* tri = model->Surface( j )->geometry;
					if( tri != NULL )
					{
						const uint64 uploadStart = Sys_Microseconds();
						R_CreateStaticBuffersForTri( *tri, commandList );
						transitionStaticUs += Sys_Microseconds() - uploadStart;
						//puncho - static index (2R R3.3), carried into F7k's loop of the other models: behind each surface
						vertexCache.FlushStaticUploads( commandList );
					}
				}
			}
			vertexCache.staticSegmentModels[segment] += ( vertexCache.staticReports != reports ) ? 1 : 0;	//puncho - static arena (P2b.1.8)
		}
	}
	vertexCache.EndStaticUploads( commandList );	//puncho - static arena (P2b.1.8): light tris from here on are late use, in segment 1; static index (2R R3.3): with the open list

	commandList->close();
	deviceManager->GetDevice()->executeCommandList( commandList );
#endif

	int resident;
	const int64 bytes = GetResidentBytes( resident );
	common->ReportLevelCache( 1, loadCount, resident, purgeCount, pinnedCount, bytes );
	// _D3XP added this
	int	end = Sys_Milliseconds();
	common->Printf( "%5i models purged from previous level, ", purgeCount );
	common->Printf( "%5i models kept.\n", keepCount );
	if( loadCount )
	{
		common->Printf( "%5i new models loaded in %5.1f seconds\n", loadCount, ( end - start ) * 0.001 );
	}
	common->Printf( "---------------------------------------------------\n" );
#if !defined( DMAP )
	//puncho - static arena (P2b.1.8): what the two metrics below timed: uploads of geometry that held a static handle
	// (resident before this load) and of geometry that held none
	common->Printf( "static uploads: staticUploadsRetained %d (%lld KB) staticUploadsNew %d (%lld KB) staticStaleHandles %d\n",
					vertexCache.staticUploadsRetained, ( long long )( vertexCache.staticRetainedBytes / 1024 ), vertexCache.staticUploadsNew,
					( long long )( vertexCache.staticNewBytes / 1024 ), vertexCache.staticStaleHandles.GetValue() );
#endif
	common->ReportTransitionMetric( TRANSITION_MODEL_BUFFER_US, transitionBufferUs );
	common->ReportTransitionMetric( TRANSITION_STATIC_UPLOAD_US, transitionStaticUs );
	common->ReportTransitionMetric( TRANSITION_MODEL_US, Sys_Microseconds() - transitionMetricStart );
}

/*
=================
idRenderModelManagerLocal::GetResidentBytes
=================
*/
int64 idRenderModelManagerLocal::GetResidentBytes( int& count ) const
{
	count = 0;
	int64 bytes = 0;
	for( int i = 0; i < models.Num(); i++ )
	{
		if( models[i]->IsLoaded() )
		{
			count++;
			bytes += models[i]->Memory();
		}
	}
	return bytes;
}

/*
=================
idRenderModelManagerLocal::PrintMemInfo
=================
*/
void idRenderModelManagerLocal::PrintMemInfo( MemInfo_t* mi )
{
	int i, j, totalMem = 0;
	int* sortIndex;
	idFile* f;

	f = fileSystem->OpenFileWrite( mi->filebase + "_models.txt" );
	if( !f )
	{
		return;
	}

	// sort first
	sortIndex = new( TAG_MODEL ) int[ localModelManager.models.Num()];

	for( i = 0; i <  localModelManager.models.Num(); i++ )
	{
		sortIndex[i] = i;
	}

	for( i = 0; i <  localModelManager.models.Num() - 1; i++ )
	{
		for( j = i + 1; j <  localModelManager.models.Num(); j++ )
		{
			if( localModelManager.models[sortIndex[i]]->Memory() <  localModelManager.models[sortIndex[j]]->Memory() )
			{
				int temp = sortIndex[i];
				sortIndex[i] = sortIndex[j];
				sortIndex[j] = temp;
			}
		}
	}

	// print next
	for( int i = 0; i < localModelManager.models.Num(); i++ )
	{
		idRenderModel*	model = localModelManager.models[sortIndex[i]];
		int mem;

		if( !model->IsLoaded() )
		{
			continue;
		}

		mem = model->Memory();
		totalMem += mem;
		f->Printf( "%s %s\n", idStr::FormatNumber( mem ).c_str(), model->Name() );
	}

	delete [] sortIndex;
	mi->modelAssetsTotal = totalMem;

	f->Printf( "\nTotal model bytes allocated: %s\n", idStr::FormatNumber( totalMem ).c_str() );
	fileSystem->CloseFile( f );
}



// RB: added Maya exporter options
/*
==============================================================================================

	idTokenizer

==============================================================================================
*/

/*
=================
MayaError
=================
*/
void MayaError( const char* fmt, ... )
{
	va_list	argptr;
	char	text[ 8192 ];

	va_start( argptr, fmt );
	idStr::vsnPrintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	throw idException( text );
}


class idTokenizer
{
private:
	int					currentToken;
	idStrList			tokens;

public:
	idTokenizer()
	{
		Clear();
	};
	void				Clear()
	{
		currentToken = 0;
		tokens.Clear();
	};

	int					SetTokens( const char* buffer );
	const char*			NextToken( const char* errorstring = NULL );

	bool				TokenAvailable()
	{
		return currentToken < tokens.Num();
	};
	int					Num()
	{
		return tokens.Num();
	};
	void				UnGetToken()
	{
		if( currentToken > 0 )
		{
			currentToken--;
		}
	};
	const char*			GetToken( int index )
	{
		if( ( index >= 0 ) && ( index < tokens.Num() ) )
		{
			return tokens[ index ];
		}
		else
		{
			return NULL;
		}
	};
	const char*			CurrentToken()
	{
		return GetToken( currentToken );
	};
};

/*
====================
idTokenizer::SetTokens
====================
*/
int idTokenizer::SetTokens( const char* buffer )
{
	const char* cmd;

	Clear();

	// tokenize commandline
	cmd = buffer;
	while( *cmd )
	{
		// skip whitespace
		while( *cmd && isspace( *cmd ) )
		{
			cmd++;
		}

		if( !*cmd )
		{
			break;
		}

		idStr& current = tokens.Alloc();
		while( *cmd && !isspace( *cmd ) )
		{
			current += *cmd;
			cmd++;
		}
	}

	return tokens.Num();
}

/*
====================
idTokenizer::NextToken
====================
*/
const char* idTokenizer::NextToken( const char* errorstring )
{
	if( currentToken < tokens.Num() )
	{
		return tokens[ currentToken++ ];
	}

	if( errorstring )
	{
		MayaError( "Error: %s", errorstring );
	}

	return NULL;
}




/*
==============================================================================================

	idImportOptions

==============================================================================================
*/

#define DEFAULT_ANIM_EPSILON	0.125f
#define DEFAULT_QUAT_EPSILON	( 1.0f / 8192.0f )

idImportOptions::idImportOptions()
{
	Reset();
}

void idImportOptions::Reset()
{
	scale				= 1.0f;
	startframe			= -1;
	endframe			= -1;
	ignoreMeshes		= false;
	clearOrigin			= false;
	clearOriginAxis		= false;
	addOrigin			= false;
	transferRootMotion	= "";
	framerate			= 24;
	framerateExplicit	= false;
	align				= "";
	rotate				= 0.0f;
	commandLine			= "";
	prefix				= "";
	jointThreshold		= 0.05f;
	ignoreScale			= false;
	xyzPrecision		= DEFAULT_ANIM_EPSILON;
	quatPrecision		= DEFAULT_QUAT_EPSILON;
	cycleStart			= -1;
	reOrient			= ang_zero;
	armature			= "";
	noMikktspace		= false;
	declSourceTimeStamp	= FILE_NOT_FOUND_TIMESTAMP;

	src.Clear();
	dest.Clear();

	keepjoints.Clear();
	renamejoints.Clear();
	remapjoints.Clear();
	exportgroups.Clear();
	skipmeshes.Clear();
	keepmeshes.Clear();
	groups.Clear();
}

void idImportOptions::Init( const char* commandline, const char* ospath )
{
	idStr		token;
	idNamePair	joints;
	int			i;
	idAnimGroup*	group;
	idStr		sourceDir;
	idStr		destDir;

	Reset();

	idTokenizer tokens;
	tokens.SetTokens( commandline );

	commandLine = commandline;

	/*
	token = tokens.NextToken( "Missing export command" );
	if( token == "mesh" )
	{
		type = WRITE_MESH;
	}
	else if( token == "anim" )
	{
		type = WRITE_ANIM;
	}
	else if( token == "camera" )
	{
		type = WRITE_CAMERA;
	}
	else
	{
		MayaError( "Unknown export command '%s'", token.c_str() );
	}
	*/

	//src = tokens.NextToken( "Missing source filename" );
	//dest = src;

	for( token = tokens.NextToken(); token != ""; token = tokens.NextToken() )
	{
		if( token == "-" )
		{
			token = tokens.NextToken( "Missing import parameter" );

			if( token == "force" )
			{
				// skip
			}
			else if( token == "game" )
			{
				// parse game name
				game = tokens.NextToken( "Expecting game name after -game" );

			}
			else if( token == "rename" )
			{
				// parse joint to rename
				joints.from = tokens.NextToken( "Missing joint name for -rename.  Usage: -rename [joint name] [new name]" );
				joints.to	= tokens.NextToken( "Missing new name for -rename.  Usage: -rename [joint name] [new name]" );
				renamejoints.Append( joints );

			}
			else if( token == "prefix" )
			{
				prefix = tokens.NextToken( "Missing name for -prefix.  Usage: -prefix [joint prefix]" );

			}
			else if( token == "parent" )
			{
				// parse joint to reparent
				joints.from = tokens.NextToken( "Missing joint name for -parent.  Usage: -parent [joint name] [new parent]" );
				joints.to	= tokens.NextToken( "Missing new parent for -parent.  Usage: -parent [joint name] [new parent]" );
				remapjoints.Append( joints );

			}
			else if( !token.Icmp( "sourcedir" ) )
			{
				// parse source directory
				sourceDir = tokens.NextToken( "Missing filename for -sourcedir.  Usage: -sourcedir [directory]" );

			}
			else if( !token.Icmp( "destdir" ) )
			{
				// parse destination directory
				destDir = tokens.NextToken( "Missing filename for -destdir.  Usage: -destdir [directory]" );

			}
			else if( token == "dest" )
			{
				// parse destination filename
				dest = tokens.NextToken( "Missing filename for -dest.  Usage: -dest [filename]" );

			}
			else if( token == "range" )
			{
				// parse frame range to export
				token		= tokens.NextToken( "Missing start frame for -range.  Usage: -range [start frame] [end frame]" );
				startframe	= atoi( token );
				token		= tokens.NextToken( "Missing end frame for -range.  Usage: -range [start frame] [end frame]" );
				endframe	= atoi( token );

				if( startframe > endframe )
				{
					MayaError( "Start frame is greater than end frame." );
				}

			}
			else if( !token.Icmp( "cycleStart" ) )
			{
				// parse start frame of cycle
				token		= tokens.NextToken( "Missing cycle start frame for -cycleStart.  Usage: -cycleStart [first frame of cycle]" );
				cycleStart	= atoi( token );

			}
			else if( token == "scale" )
			{
				// parse scale
				token	= tokens.NextToken( "Missing scale amount for -scale.  Usage: -scale [scale amount]" );
				scale	= atof( token );

			}
			else if( token == "align" )
			{
				// parse align joint
				align = tokens.NextToken( "Missing joint name for -align.  Usage: -align [joint name]" );

			}
			else if( token == "rotate" )
			{
				// parse angle rotation
				token	= tokens.NextToken( "Missing value for -rotate.  Usage: -rotate [yaw]" );
				rotate	= atof( token );

			}
			else if( token == "nomesh" )
			{
				ignoreMeshes = true;

			}
			else if( token == "nomikktspace" )
			{
				noMikktspace = true;

			}
			else if( token == "clearorigin" )
			{
				clearOrigin = true;
				clearOriginAxis = true;

			}
			else if( token == "clearoriginaxis" )
			{
				clearOriginAxis = true;

			}
			else if( token == "addorigin" )
			{
				addOrigin = true;
			}
			else if( token == "transfermotion" )
			{
				token = tokens.NextToken( "Missing value for -transfermotion.  Usage: -transfermotion [bonename]" );
				transferRootMotion = token;
			}
			else if( token == "ignorescale" )
			{
				ignoreScale = true;

			}
			else if( token == "xyzprecision" )
			{
				// parse quaternion precision
				token = tokens.NextToken( "Missing value for -xyzprecision.  Usage: -xyzprecision [precision]" );
				xyzPrecision = atof( token );
				if( xyzPrecision < 0.0f )
				{
					MayaError( "Invalid value for -xyzprecision.  Must be >= 0" );
				}

			}
			else if( token == "quatprecision" )
			{
				// parse quaternion precision
				token = tokens.NextToken( "Missing value for -quatprecision.  Usage: -quatprecision [precision]" );
				quatPrecision = atof( token );
				if( quatPrecision < 0.0f )
				{
					MayaError( "Invalid value for -quatprecision.  Must be >= 0" );
				}

			}
			else if( token == "jointthreshold" )
			{
				// parse joint threshold
				token			= tokens.NextToken( "Missing weight for -jointthreshold.  Usage: -jointthreshold [minimum joint weight]" );
				jointThreshold	= atof( token );

			}
			else if( token == "skipmesh" )
			{
				token = tokens.NextToken( "Missing name for -skipmesh.  Usage: -skipmesh [name of mesh to skip]" );
				skipmeshes.AddUnique( token );

			}
			else if( token == "keepmesh" )
			{
				token = tokens.NextToken( "Missing name for -keepmesh.  Usage: -keepmesh [name of mesh to keep]" );
				keepmeshes.AddUnique( token );

			}
			else if( token == "jointgroup" )
			{
				token	= tokens.NextToken( "Missing name for -jointgroup.  Usage: -jointgroup [group name] [joint1] [joint2]...[joint n]" );
				group = groups.Ptr();
				for( i = 0; i < groups.Num(); i++, group++ )
				{
					if( group->name == token )
					{
						break;
					}
				}

				if( i >= groups.Num() )
				{
					// create a new group
					group = &groups.Alloc();
					group->name = token;
				}

				while( tokens.TokenAvailable() )
				{
					token = tokens.NextToken();
					if( token[ 0 ] == '-' )
					{
						tokens.UnGetToken();
						break;
					}

					group->joints.AddUnique( token );
				}
			}
			else if( token == "group" )
			{
				// add the list of groups to export (these don't affect the hierarchy)
				while( tokens.TokenAvailable() )
				{
					token = tokens.NextToken();
					if( token[ 0 ] == '-' )
					{
						tokens.UnGetToken();
						break;
					}

					group = groups.Ptr();
					for( i = 0; i < groups.Num(); i++, group++ )
					{
						if( group->name == token )
						{
							break;
						}
					}

					if( i >= groups.Num() )
					{
						MayaError( "Unknown group '%s'", token.c_str() );
					}

					exportgroups.AddUnique( group );
				}
			}
			else if( token == "keep" )
			{
				// add joints that are kept whether they're used by a mesh or not
				while( tokens.TokenAvailable() )
				{
					token = tokens.NextToken();
					if( token[ 0 ] == '-' )
					{
						tokens.UnGetToken();
						break;
					}
					keepjoints.AddUnique( token );
				}
			}
			else if( token == "reorient" )
			{
				while( tokens.TokenAvailable() )
				{
					idAngles angle;
					float x = atof( tokens.NextToken() );
					float y = atof( tokens.NextToken() );
					float z = atof( tokens.NextToken() );
					reOrient = idAngles( x, y, z );
					token = tokens.NextToken();
					if( token[0] == '-' )
					{
						tokens.UnGetToken();
						break;
					}
				}
			}
			else if( token == "armature" )
			{
				armature = tokens.NextToken( "Missing skin name for -armature.  Usage: -armature [gltfSkin name]" );
			}
			else if( token == "framerate" )
			{
				token = tokens.NextToken( "Missing value for -framerate.  Usage: -framerate [fps]" );
				framerate = Max( 1, atoi( token ) );
				framerateExplicit = true;
			}
			else
			{
				MayaError( "Unknown option '%s'", token.c_str() );
			}
		}
	}

	token = src;
	src = ospath;
	src.BackSlashesToSlashes();
	src.AppendPath( sourceDir );
	src.AppendPath( token );

	token = dest;
	dest = ospath;
	dest.BackSlashesToSlashes();
	dest.AppendPath( destDir );
	dest.AppendPath( token );

	// Maya only accepts unix style path separators
	src.BackSlashesToSlashes();
	dest.BackSlashesToSlashes();

	if( skipmeshes.Num() && keepmeshes.Num() )
	{
		MayaError( "Can't use -keepmesh and -skipmesh together." );
	}
}

// RB end

void idRenderModelManagerLocal::PurgeUnusedLevelCache()
{
	int purged = 0, resident = 0, pins = 0;
	int64 bytes = 0;
	for( int i = 0; i < models.Num(); i++ )
	{
		idRenderModel* model = models[i];
		const bool pinned = model->IsLoaded() && common->IsLevelAssetPinned( PRELOAD_MODEL, model->Name() );
		if( model->IsLoaded() && model->IsReloadable() && !model->IsLevelLoadReferenced() && !pinned && modelLevelLoadCount - model->lastUseLoad >= 1 )
		{
			R_CheckForEntityDefsUsingModel( model );
			model->PurgeModel();
			purged++;
		}
		pins += pinned ? 1 : 0;
		if( model->IsLoaded() )
		{
			resident++; bytes += model->Memory();
		}
	}
	common->ReportLevelCache( 1, -1, resident, purged, pins, bytes );
}

#if !defined( DMAP )

extern idCVar r_gltfMergeSkinnedSurfaces;

/*
===============================================================================

	bcModelSelfTest Console Command (WP-BC3-Models / Gate BC-MEM-1)

	End-to-end zero-copy round-trip, memory-accounting, trace-surface parity,
	and malformed-payload fuzz verification for all three UBC1 model formats:
	  1. 'BRMS' v113 (idRenderModelStatic)
	  2. 'BMD5' v108 (idRenderModelMD5)
	  3. 'BGLB' v111 (idRenderModelGLTF)

	100% in-memory: never writes to base/ or the repository.

===============================================================================
*/
CONSOLE_COMMAND( bcModelSelfTest, "Run WP-BC3 UBC1 model ('BRMS'/'BMD5'/'BGLB') zero-copy round-trip and fuzz self-tests", NULL )
{
	( void )args;

	common->Printf( "=== bcModelSelfTest (WP-BC3 / UBC1 'BRMS' v113 + 'BMD5' v108 + 'BGLB' v111 / Gate BC-MEM-1) ===\n" );

	int failures = 0;
	auto report = [&]( const char* label, bool ok, const char* detail = NULL )
	{
		if( ok )
		{
			common->Printf( "  [PASS] %s\n", label );
		}
		else
		{
			failures++;
			common->Printf( "  [FAIL] %s%s%s\n", label, ( detail != NULL && detail[0] != '\0' ) ? " — " : "", ( detail != NULL ) ? detail : "" );
		}
	};

	const ID_TIME_T kSrcTs = ( ID_TIME_T )1735000123;
	const uint64    kSrcLen = 4096ULL;

	// Pre-warm materials so material decl lookup does not trigger first-time allocations during BC-MEM-1 measurement
	const idMaterial* matDefault = declManager->FindMaterial( "_default", false );
	const idMaterial* matWhite   = declManager->FindMaterial( "_white", false );
	if( matDefault == NULL || matWhite == NULL )
	{
		report( "0. Pre-warm _default/_white materials", false, "declManager->FindMaterial returned NULL" );
		common->Printf( "bcModelSelfTest: FAIL (%d failures)\n", failures );
		return;
	}

	auto makeAlignedReadFile = []( const byte* data, int len, idFile_Memory& outMem ) -> bool
	{
		outMem.Clear( true );
		outMem.MakeWritable();
		outMem.SetAllocAlign( 64 );
		if( len > 0 )
		{
			outMem.PreAllocate( ( size_t )len + 1u );
			if( outMem.Write( data, len ) != len )
			{
				return false;
			}
		}
		outMem.MakeReadOnly();
		return true;
	};

	auto recomputeUbcCrcs = []( idList<byte, TAG_TEMP>& buf ) -> bool
	{
		if( ( size_t )buf.Num() < sizeof( ubcHeader_t ) )
		{
			return false;
		}
		ubcHeader_t hdr;
		memcpy( &hdr, buf.Ptr(), sizeof( hdr ) );
		const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
		if( hdr.numSections > UBC_MAX_SECTIONS || sizeof( ubcHeader_t ) + dirBytes > ( size_t )buf.Num() )
		{
			return false;
		}
		ubcSectionEntry_t* secs = reinterpret_cast<ubcSectionEntry_t*>( buf.Ptr() + sizeof( ubcHeader_t ) );
		for( uint16_t s = 0; s < hdr.numSections; ++s )
		{
			if( ( secs[s].flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0u )
			{
				if( secs[s].offset > ( uint64_t )buf.Num() || secs[s].size > ( uint64_t )buf.Num() - secs[s].offset )
				{
					return false;
				}
				secs[s].crc32 = ( secs[s].size > 0u )
					? UbcCRC32( buf.Ptr() + ( size_t )secs[s].offset, ( size_t )secs[s].size )
					: UbcCRC32( NULL, 0 );
			}
		}
		hdr.sectionsCRC32 = ( hdr.numSections > 0u ) ? UbcCRC32( secs, dirBytes ) : UbcCRC32( NULL, 0 );
		hdr.headerCRC32   = UbcCRC32( &hdr, offsetof( ubcHeader_t, headerCRC32 ) );
		memcpy( buf.Ptr(), &hdr, sizeof( hdr ) );
		return true;
	};

	auto findSectionInBuf = []( const idList<byte, TAG_TEMP>& buf, const char fourCC[4], ubcSectionEntry_t& outSec ) -> bool
	{
		if( ( size_t )buf.Num() < sizeof( ubcHeader_t ) )
		{
			return false;
		}
		ubcHeader_t hdr;
		memcpy( &hdr, buf.Ptr(), sizeof( hdr ) );
		const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
		if( hdr.numSections > UBC_MAX_SECTIONS || sizeof( ubcHeader_t ) + dirBytes > ( size_t )buf.Num() )
		{
			return false;
		}
		const ubcSectionEntry_t* secs = reinterpret_cast<const ubcSectionEntry_t*>( buf.Ptr() + sizeof( ubcHeader_t ) );
		for( uint16_t s = 0; s < hdr.numSections; ++s )
		{
			if( memcmp( secs[s].fourCC, fourCC, 4 ) == 0 )
			{
				outSec = secs[s];
				return true;
			}
		}
		return false;
	};

	auto weightsAreCanonical = []( const idDrawVert& dv, int numJoints ) -> bool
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
	};

	// Shared synthetic 2-joint skeleton & 1-triangle rigged geometry for BMD5 & BGLB tests
	const int kRigJoints = 2;
	const int kRigRoundJoints = SIMD_ROUND_JOINTS( kRigJoints );
	idJointQuat rigDefaultPose[ kRigJoints ];
	rigDefaultPose[0].q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
	rigDefaultPose[0].t.Set( 0.0f, 0.0f, 0.0f );
	rigDefaultPose[0].w = 0.0f;
	rigDefaultPose[1].q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
	rigDefaultPose[1].t.Set( 0.0f, 0.0f, 16.0f );
	rigDefaultPose[1].w = 0.0f;

	idJointMat rigInvPose[ 8 ];
	for( int j = 0; j < 8; ++j )
	{
		rigInvPose[j].SetRotation( mat3_identity );
		rigInvPose[j].SetTranslation( vec3_origin );
	}
	rigInvPose[0].SetRotation( mat3_identity );
	rigInvPose[0].SetTranslation( vec3_origin );
	rigInvPose[1].SetRotation( mat3_identity );
	rigInvPose[1].SetTranslation( idVec3( 0.0f, 0.0f, -16.0f ) );
	SIMD_INIT_LAST_JOINT( rigInvPose, kRigJoints );

	idJointMat rigPosedJoints[ 8 ];
	for( int j = 0; j < 8; ++j )
	{
		rigPosedJoints[j].SetRotation( mat3_identity );
		rigPosedJoints[j].SetTranslation( vec3_origin );
	}
	rigPosedJoints[0].SetRotation( mat3_identity );
	rigPosedJoints[0].SetTranslation( vec3_origin );
	rigPosedJoints[1].SetRotation( mat3_identity );
	rigPosedJoints[1].SetTranslation( idVec3( 0.0f, 0.0f, 16.0f ) );
	SIMD_INIT_LAST_JOINT( rigPosedJoints, kRigJoints );

	renderEntity_t rigEnt;
	memset( &rigEnt, 0, sizeof( rigEnt ) );
	rigEnt.numJoints = kRigJoints;
	rigEnt.joints = rigPosedJoints;

	idDrawVert rigVerts[ 3 ];
	for( int v = 0; v < 3; ++v )
	{
		rigVerts[v].Clear();
		rigVerts[v].SetNormal( 0.0f, 0.0f, 1.0f );
	}
	rigVerts[0].xyz.Set( 0.0f, 0.0f, 0.0f );
	rigVerts[0].SetTexCoord( 0.0f, 0.0f );
	rigVerts[0].color[0] = 0;  rigVerts[0].color[1] = 0;  rigVerts[0].color[2] = 0;  rigVerts[0].color[3] = 0;
	rigVerts[0].color2[0] = 255; rigVerts[0].color2[1] = 0; rigVerts[0].color2[2] = 0; rigVerts[0].color2[3] = 0;

	rigVerts[1].xyz.Set( 8.0f, 0.0f, 0.0f );
	rigVerts[1].SetTexCoord( 1.0f, 0.0f );
	rigVerts[1].color[0] = 0;  rigVerts[1].color[1] = 1;  rigVerts[1].color[2] = 0;  rigVerts[1].color[3] = 0;
	rigVerts[1].color2[0] = 200; rigVerts[1].color2[1] = 55; rigVerts[1].color2[2] = 0; rigVerts[1].color2[3] = 0;

	rigVerts[2].xyz.Set( 0.0f, 8.0f, 16.0f );
	rigVerts[2].SetTexCoord( 0.0f, 1.0f );
	rigVerts[2].color[0] = 1;  rigVerts[2].color[1] = 0;  rigVerts[2].color[2] = 0;  rigVerts[2].color[3] = 0;
	rigVerts[2].color2[0] = 255; rigVerts[2].color2[1] = 0; rigVerts[2].color2[2] = 0; rigVerts[2].color2[3] = 0;

	const uint32_t kRigPaddedIdx = ( 3u + UBC_MODEL_TRI_IDX_ALIGN_ELEMS - 1u ) & ~( UBC_MODEL_TRI_IDX_ALIGN_ELEMS - 1u );
	triIndex_t rigIndexes[ 16 ];
	memset( rigIndexes, 0, sizeof( rigIndexes ) );
	rigIndexes[0] = 0;
	rigIndexes[1] = 1;
	rigIndexes[2] = 2;

	idBounds rigBounds;
	rigBounds.Clear();
	for( int v = 0; v < 3; ++v )
	{
		rigBounds.AddPoint( rigVerts[v].xyz );
	}

	surfaceSkinBounds_t rigSbnd;
	R_BuildSurfaceSkinBounds( rigVerts, 3, rigInvPose, kRigJoints, rigSbnd );

	idList<byte, TAG_TEMP> validBrmsBytes;
	idList<byte, TAG_TEMP> validBmd5Bytes;
	idList<byte, TAG_TEMP> validBglbBytes;

	// -------------------------------------------------------------------------
	// 1. 'BRMS' v113 (idRenderModelStatic) write -> zero-copy load -> parity -> purge/reload
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		idRenderModelStatic srcBrms;
		srcBrms.InitEmpty( "bc_brms.lwo" );

		// Surface 0: 4-vert quad
		srfTriangles_t* tri0 = srcBrms.AllocSurfaceTriangles( 4, 6 );
		tri0->numVerts = 4;
		tri0->numIndexes = 6;
		const idVec3 quadPos[4] =
		{
			idVec3( 0.0f,  0.0f, 0.0f ),
			idVec3( 16.0f, 0.0f, 0.0f ),
			idVec3( 16.0f, 16.0f, 0.0f ),
			idVec3( 0.0f,  16.0f, 0.0f )
		};
		const float quadU[4] = { 0.0f, 1.0f, 1.0f, 0.0f };
		const float quadV[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
		for( int v = 0; v < 4; ++v )
		{
			tri0->verts[v].Clear();
			tri0->verts[v].xyz = quadPos[v];
			tri0->verts[v].SetTexCoord( quadU[v], quadV[v] );
			tri0->verts[v].SetNormal( 0.0f, 0.0f, 1.0f );
		}
		tri0->indexes[0] = 0; tri0->indexes[1] = 1; tri0->indexes[2] = 2;
		tri0->indexes[3] = 0; tri0->indexes[4] = 2; tri0->indexes[5] = 3;
		modelSurface_t surf0{};
		surf0.id = 0;
		surf0.shader = matDefault;
		surf0.geometry = tri0;
		srcBrms.AddSurface( surf0 );

		// Surface 1: 3-vert triangle
		srfTriangles_t* tri1 = srcBrms.AllocSurfaceTriangles( 3, 3 );
		tri1->numVerts = 3;
		tri1->numIndexes = 3;
		const idVec3 triPos[3] =
		{
			idVec3( 0.0f, 0.0f, 4.0f ),
			idVec3( 8.0f, 0.0f, 4.0f ),
			idVec3( 0.0f, 8.0f, 4.0f )
		};
		for( int v = 0; v < 3; ++v )
		{
			tri1->verts[v].Clear();
			tri1->verts[v].xyz = triPos[v];
			tri1->verts[v].SetTexCoord( ( v == 1 ) ? 1.0f : 0.0f, ( v == 2 ) ? 1.0f : 0.0f );
			tri1->verts[v].SetNormal( 0.0f, 0.0f, 1.0f );
		}
		tri1->indexes[0] = 0; tri1->indexes[1] = 1; tri1->indexes[2] = 2;
		modelSurface_t surf1{};
		surf1.id = 1;
		surf1.shader = matWhite;
		surf1.geometry = tri1;
		srcBrms.AddSurface( surf1 );

		srcBrms.FinishSurfaces( false );

		idFile_Memory brmsMem( "bc_brms_rt" );
		brmsMem.SetAllocAlign( 64 );
		if( !srcBrms.WriteBinaryModelWithLength( &brmsMem, kSrcTs, kSrcLen ) || brmsMem.Length64() <= 0 )
		{
			ok = false;
			detail = "WriteBinaryModelWithLength failed";
		}
		else
		{
			validBrmsBytes.SetNum( ( int )brmsMem.Length64() );
			memcpy( validBrmsBytes.Ptr(), brmsMem.GetDataPtr(), ( size_t )validBrmsBytes.Num() );
			brmsMem.MakeReadOnly();

			idRenderModelStatic dstBrms;
			dstBrms.InitEmpty( "bc_brms.lwo" );

			const unsigned int modelBefore  = Mem_GetTagAllocationCount( TAG_MODEL );
			const unsigned int idfileBefore = Mem_GetTagAllocationCount( TAG_IDFILE );
			const bool loaded = dstBrms.LoadBinaryModel( &brmsMem, kSrcTs, 0 );
			const unsigned int modelDelta  = Mem_GetTagAllocationCount( TAG_MODEL ) - modelBefore;
			const unsigned int idfileDelta = Mem_GetTagAllocationCount( TAG_IDFILE ) - idfileBefore;

			if( !loaded || !dstBrms.HasBinarySlab() || !dstBrms.BinarySlabWasAdoptedZeroCopy() )
			{
				ok = false;
				detail = "BRMS did not adopt single slab zero-copy";
			}
			else if( modelDelta > 2u || idfileDelta != 0u )
			{
				ok = false;
				detail.Format( "Gate BC-MEM-1 alloc delta exceeded (TAG_MODEL=%u limit<=2, TAG_IDFILE=%u limit==0)",
							   modelDelta, idfileDelta );
			}
			else if( dstBrms.Memory() < validBrmsBytes.Num() )
			{
				ok = false;
				detail.Format( "Memory()=%d < slabSize=%d", dstBrms.Memory(), validBrmsBytes.Num() );
			}
			else if( dstBrms.NumSurfaces() != srcBrms.NumSurfaces() ||
					 dstBrms.Bounds( NULL ) != srcBrms.Bounds( NULL ) )
			{
				ok = false;
				detail = "BRMS surface count or bounds mismatch";
			}

			for( int s = 0; ok && s < srcBrms.NumSurfaces(); ++s )
			{
				const modelSurface_t* a = srcBrms.Surface( s );
				const modelSurface_t* b = dstBrms.Surface( s );
				if( a == NULL || b == NULL || a->id != b->id || a->shader != b->shader ||
					a->geometry == NULL || b->geometry == NULL ||
					a->geometry->numVerts != b->geometry->numVerts ||
					a->geometry->numIndexes != b->geometry->numIndexes ||
					a->geometry->bounds != b->geometry->bounds )
				{
					ok = false;
					detail.Format( "BRMS surface[%d] descriptor/material mismatch", s );
					break;
				}
				for( int v = 0; v < a->geometry->numVerts; ++v )
				{
					if( a->geometry->verts[v].xyz != b->geometry->verts[v].xyz )
					{
						ok = false;
						detail.Format( "BRMS surface[%d] vertex[%d] mismatch", s, v );
						break;
					}
				}
				for( int k = 0; ok && k < a->geometry->numIndexes; ++k )
				{
					if( a->geometry->indexes[k] != b->geometry->indexes[k] )
					{
						ok = false;
						detail.Format( "BRMS surface[%d] index[%d] mismatch", s, k );
						break;
					}
				}
			}

			// PurgeModel + clean reload
			if( ok )
			{
				dstBrms.PurgeModel();
				if( dstBrms.HasBinarySlab() || dstBrms.NumSurfaces() != 0 )
				{
					ok = false;
					detail = "BRMS PurgeModel did not release slab/surfaces";
				}
				else
				{
					idFile_Memory reloadMem( "bc_brms_reload" );
					if( !makeAlignedReadFile( validBrmsBytes.Ptr(), validBrmsBytes.Num(), reloadMem ) ||
						!dstBrms.LoadBinaryModel( &reloadMem, kSrcTs, 0 ) ||
						!dstBrms.BinarySlabWasAdoptedZeroCopy() ||
						dstBrms.NumSurfaces() != srcBrms.NumSurfaces() )
					{
						ok = false;
						detail = "BRMS reload after PurgeModel failed";
					}
					dstBrms.PurgeModel();
				}
			}
		}
		report( "1. UBC1 'BRMS' v113 write, zero-copy load, parity & purge/reload", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 2. 'BMD5' v108 (idRenderModelMD5) write -> zero-copy load -> trace/skin parity -> purge
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		// Build synthetic valid 'BMD5' v108 seed container via idBinContainerWriter
		idFile_Memory seedMem( "bc_bmd5_seed" );
		{
			ubcStringPoolBuilder_t strs;
			ubcBmd5Meta_t meta{};
			meta.bounds[0] = rigBounds[0][0]; meta.bounds[1] = rigBounds[0][1]; meta.bounds[2] = rigBounds[0][2];
			meta.bounds[3] = rigBounds[1][0]; meta.bounds[4] = rigBounds[1][1]; meta.bounds[5] = rigBounds[1][2];
			meta.numJoints = ( uint32_t )kRigJoints;
			meta.numMeshes = 1u;
			meta.modelFlags = UBC_MODEL_FLAG_RELOADABLE | UBC_MODEL_FLAG_HAS_DRAW | UBC_MODEL_FLAG_HAS_INTERACT | UBC_MODEL_FLAG_HAS_SHADOW;
			meta.nameStrOff = strs.Add( "bc_bmd5.md5mesh" );

			ubcJointDesc_t jDescs[ kRigJoints ];
			jDescs[0].nameStrOff = strs.Add( "origin" ); jDescs[0].parentIndex = -1;
			jDescs[1].nameStrOff = strs.Add( "bone1" );  jDescs[1].parentIndex = 0;

			ubcMd5MeshDesc_t mDesc{};
			mDesc.shaderStrOff = strs.Add( "_default" );
			mDesc.surfaceNum = 0;
			mDesc.numVerts = 3u;
			mDesc.numTris = 1u;
			mDesc.numMeshJoints = 2u;
			mDesc.firstMeshJoint = 0u;
			mDesc.maxJointVertDist = rigSbnd.maxDist;
			mDesc.numSourceVerts = 3u;
			mDesc.numOutputVerts = 3u;
			mDesc.numIndexes = 3u;
			const byte mjntBytes[ 2 ] = { 0, 1 };

			const uint16_t kMeta   = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
			const uint16_t kBulk64 = kMeta | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64;

			idBinContainerWriter w;
			ok = w.BeginMemory( &seedMem, UBC_MODEL_ASSET_BMD5, UBC_BMD5_FORMAT_VERSION, 10,
								UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS, 4096 );
			if( ok )
			{
				w.SetMetadata( 0u, 0ULL, ( int64_t )kSrcTs, kSrcLen, 0u );
				ok = w.WriteSection( "META", &meta, sizeof( meta ), 1, kMeta, 0 ) &&
					 w.WriteSection( "STRS", strs.Data(), strs.Size(), 1, kMeta, 0 ) &&
					 R_WriteRiggedSkeletonUBC( w, NULL, kRigJoints, rigDefaultPose, kRigJoints,
											   rigInvPose, kRigRoundJoints, &rigSbnd, 1, jDescs ) &&
					 w.WriteSection( "MESH", &mDesc, sizeof( mDesc ), 1, kMeta, 1u ) &&
					 w.WriteSection( "MJNT", mjntBytes, sizeof( mjntBytes ), 1, kMeta, 2u ) &&
					 w.WriteSection( "VERT", rigVerts, sizeof( rigVerts ), 1, kBulk64, 3u ) &&
					 w.WriteSection( "INDX", rigIndexes, ( uint64_t )kRigPaddedIdx * sizeof( triIndex_t ), 1, kBulk64, kRigPaddedIdx ) &&
					 w.Commit();
			}
			if( !ok )
			{
				detail.Format( "BMD5 seed encode failed: %s", w.GetLastError() );
			}
			else
			{
				seedMem.MakeReadOnly();
			}
		}

		// Load seed -> exercise real idRenderModelMD5::WriteBinaryModelWithLength -> measure zero-copy load
		idRenderModelMD5 seedMd5;
		seedMd5.InitEmpty( "bc_bmd5.md5mesh" );
		if( ok && !seedMd5.LoadBinaryModel( &seedMem, kSrcTs, 0 ) )
		{
			ok = false;
			detail = "BMD5 seed LoadBinaryModel failed";
		}

		idFile_Memory bmd5Mem( "bc_bmd5_rt" );
		bmd5Mem.SetAllocAlign( 64 );
		if( ok && ( !seedMd5.WriteBinaryModelWithLength( &bmd5Mem, kSrcTs, kSrcLen ) || bmd5Mem.Length64() <= 0 ) )
		{
			ok = false;
			detail = "idRenderModelMD5::WriteBinaryModelWithLength failed";
		}

		if( ok )
		{
			validBmd5Bytes.SetNum( ( int )bmd5Mem.Length64() );
			memcpy( validBmd5Bytes.Ptr(), bmd5Mem.GetDataPtr(), ( size_t )validBmd5Bytes.Num() );
			bmd5Mem.MakeReadOnly();

			idRenderModelMD5 dstMd5;
			dstMd5.InitEmpty( "bc_bmd5.md5mesh" );

			const unsigned int modelBefore  = Mem_GetTagAllocationCount( TAG_MODEL );
			const unsigned int idfileBefore = Mem_GetTagAllocationCount( TAG_IDFILE );
			const bool loaded = dstMd5.LoadBinaryModel( &bmd5Mem, kSrcTs, 0 );
			const unsigned int modelDelta  = Mem_GetTagAllocationCount( TAG_MODEL ) - modelBefore;
			const unsigned int idfileDelta = Mem_GetTagAllocationCount( TAG_IDFILE ) - idfileBefore;

			if( !loaded || !dstMd5.HasBinarySlab() || !dstMd5.BinarySlabWasAdoptedZeroCopy() )
			{
				ok = false;
				detail = "BMD5 did not adopt single slab zero-copy";
			}
			else if( modelDelta > 1u || idfileDelta != 0u )
			{
				ok = false;
				detail.Format( "Gate BC-MEM-1 alloc delta exceeded (TAG_MODEL=%u limit<=1, TAG_IDFILE=%u limit==0)",
							   modelDelta, idfileDelta );
			}
			else if( dstMd5.Memory() < validBmd5Bytes.Num() )
			{
				ok = false;
				detail.Format( "BMD5 Memory()=%d < slabSize=%d", dstMd5.Memory(), validBmd5Bytes.Num() );
			}
			else if( dstMd5.NumJoints() != kRigJoints ||
					 dstMd5.GetJoints() == NULL ||
					 idStr::Cmp( dstMd5.GetJoints()[0].name.c_str(), "origin" ) != 0 ||
					 dstMd5.GetJoints()[0].parent != NULL ||
					 idStr::Cmp( dstMd5.GetJoints()[1].name.c_str(), "bone1" ) != 0 ||
					 dstMd5.GetJoints()[1].parent != &dstMd5.GetJoints()[0] ||
					 dstMd5.Bounds( NULL ) != rigBounds ||
					 dstMd5.NumTraceSurfaces() != 1 )
			{
				ok = false;
				detail = "BMD5 joints/bounds/NumTraceSurfaces mismatch";
			}

			if( ok )
			{
				traceSurface_t ts{};
				idBounds tracedBnds;
				if( !dstMd5.GetTraceSurface( 0, ts ) ||
					ts.shader != matDefault || ts.numVerts != 3 || ts.numIndexes != 3 ||
					ts.verts == NULL || ts.indexes == NULL ||
					ts.verts[0].xyz != rigVerts[0].xyz || ts.verts[1].xyz != rigVerts[1].xyz || ts.verts[2].xyz != rigVerts[2].xyz ||
					ts.indexes[0] != 0 || ts.indexes[1] != 1 || ts.indexes[2] != 2 )
				{
					ok = false;
					detail = "BMD5 GetTraceSurface parity mismatch";
				}
				else if( !dstMd5.TraceSurfaceBounds( 0, &rigEnt, tracedBnds ) ||
						 !tracedBnds.ContainsPoint( rigVerts[0].xyz ) ||
						 !tracedBnds.ContainsPoint( rigVerts[1].xyz ) ||
						 !tracedBnds.ContainsPoint( rigVerts[2].xyz ) )
				{
					ok = false;
					detail = "BMD5 TraceSurfaceBounds failed or did not enclose bind vertices";
				}
			}

			// Bit-exact re-write parity + PurgeModel
			if( ok )
			{
				idFile_Memory rtMem( "bc_bmd5_rt2" );
				if( !dstMd5.WriteBinaryModelWithLength( &rtMem, kSrcTs, kSrcLen ) ||
					( int )rtMem.Length64() != validBmd5Bytes.Num() ||
					memcmp( rtMem.GetDataPtr(), validBmd5Bytes.Ptr(), ( size_t )validBmd5Bytes.Num() ) != 0 )
				{
					ok = false;
					detail = "BMD5 re-serialized bytes differ from original";
				}
			}

			dstMd5.PurgeModel();
			if( ok && ( dstMd5.HasBinarySlab() || dstMd5.NumTraceSurfaces() != 0 ) )
			{
				ok = false;
				detail = "BMD5 PurgeModel did not release slab/trace surfaces";
			}
		}
		seedMd5.PurgeModel();
		report( "2. UBC1 'BMD5' v108 write, zero-copy load, trace/joint parity & purge", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 3. 'BGLB' v111 (idRenderModelGLTF) write -> zero-copy load -> weight/trace parity -> purge
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		idFile_Memory seedMem( "bc_bglb_seed" );
		{
			srfTriangles_t* tri = R_AllocStaticTriSurf();
			R_AllocStaticTriSurfVerts( tri, 3 );
			R_AllocStaticTriSurfIndexes( tri, 3 );
			tri->numVerts = 3;
			tri->numIndexes = 3;
			memcpy( tri->verts, rigVerts, sizeof( rigVerts ) );
			tri->indexes[0] = 0; tri->indexes[1] = 1; tri->indexes[2] = 2;
			tri->bounds = rigBounds;

			idList<modelSurface_t, TAG_MODEL> gltfSurfs;
			modelSurface_t surf{};
			surf.id = 0;
			surf.shader = matDefault;
			surf.geometry = tri;
			gltfSurfs.Append( surf );

			ubcStringPoolBuilder_t strs;
			idList<ubcModelSurfaceDesc_t, TAG_TEMP> surfDescs;
			ubcModelSurfacesPlan_t surfPlan;
			ok = R_PrepareModelSurfacesUBC( gltfSurfs, strs, surfDescs, surfPlan );

			ubcBglbMeta_t meta{};
			meta.bounds[0] = rigBounds[0][0]; meta.bounds[1] = rigBounds[0][1]; meta.bounds[2] = rigBounds[0][2];
			meta.bounds[3] = rigBounds[1][0]; meta.bounds[4] = rigBounds[1][1]; meta.bounds[5] = rigBounds[1][2];
			meta.numSurfaces = 1u;
			meta.numJoints = ( uint32_t )kRigJoints;
			meta.modelFlags = UBC_MODEL_FLAG_RELOADABLE | UBC_MODEL_FLAG_HAS_DRAW | UBC_MODEL_FLAG_HAS_INTERACT | UBC_MODEL_FLAG_HAS_SHADOW;
			meta.modelState = ( int32_t )DM_CACHED;
			meta.rootID = -1;
			meta.maxJointVertDist = rigSbnd.maxDist;
			meta.declSourceTimeStamp = 0;
			meta.effectiveSourceTimeStamp = 0;
			meta.nameStrOff = strs.Add( "bc_bglb.glb" );
			meta.gltfFileNameStrOff = strs.Add( "bc_bglb.glb" );
			meta.resolvedGltfSourceStrOff = strs.Add( "bc_bglb.glb" );

			const uint32_t aFlags = UBC_BGLB_AFLAG_IS_SKINNED |
									( r_gltfMergeSkinnedSurfaces.GetBool() ? UBC_BGLB_AFLAG_MERGED_SKINNED : 0u );
			meta.gltfFlags = aFlags;

			ubcJointDesc_t jDescs[ kRigJoints ];
			jDescs[0].nameStrOff = strs.Add( "origin" ); jDescs[0].parentIndex = -1;
			jDescs[1].nameStrOff = strs.Add( "bone1" );  jDescs[1].parentIndex = 0;

			const uint16_t kMeta = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
			const uint16_t totalSections = ( uint16_t )( 2u + surfPlan.numSections + 4u );

			idBinContainerWriter w;
			if( ok )
			{
				ok = w.BeginMemory( &seedMem, UBC_MODEL_ASSET_BGLB, UBC_BGLB_FORMAT_VERSION, totalSections,
									UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS, 4096 );
			}
			if( ok )
			{
				w.SetMetadata( 0u, 0ULL, ( int64_t )kSrcTs, kSrcLen, aFlags );
				ok = w.WriteSection( "META", &meta, sizeof( meta ), 1, kMeta, 0 ) &&
					 w.WriteSection( "STRS", strs.Data(), strs.Size(), 1, kMeta, 0 ) &&
					 R_WriteModelSurfacesUBC( w, gltfSurfs, surfDescs, surfPlan ) &&
					 R_WriteRiggedSkeletonUBC( w, NULL, kRigJoints, rigDefaultPose, kRigJoints,
											   rigInvPose, kRigRoundJoints, &rigSbnd, 1, jDescs ) &&
					 w.Commit();
			}
			R_FreeStaticTriSurf( tri );
			if( !ok )
			{
				detail.Format( "BGLB seed encode failed: %s", w.GetLastError() );
			}
			else
			{
				seedMem.MakeReadOnly();
			}
		}

		idRenderModelGLTF seedGltf;
		seedGltf.SetRequestedNameAndSource( "bc_bglb.glb", "bc_bglb.glb" );
		if( ok && !seedGltf.LoadBinaryModel( &seedMem, kSrcTs, 0 ) )
		{
			ok = false;
			detail = "BGLB seed LoadBinaryModel failed";
		}

		idFile_Memory bglbMem( "bc_bglb_rt" );
		bglbMem.SetAllocAlign( 64 );
		if( ok && ( !seedGltf.WriteBinaryModelWithLength( &bglbMem, kSrcTs, kSrcLen ) || bglbMem.Length64() <= 0 ) )
		{
			ok = false;
			detail = "idRenderModelGLTF::WriteBinaryModelWithLength failed";
		}

		if( ok )
		{
			validBglbBytes.SetNum( ( int )bglbMem.Length64() );
			memcpy( validBglbBytes.Ptr(), bglbMem.GetDataPtr(), ( size_t )validBglbBytes.Num() );
			bglbMem.MakeReadOnly();

			idRenderModelGLTF dstGltf;
			dstGltf.SetRequestedNameAndSource( "bc_bglb.glb", "bc_bglb.glb" );

			const unsigned int modelBefore  = Mem_GetTagAllocationCount( TAG_MODEL );
			const unsigned int idfileBefore = Mem_GetTagAllocationCount( TAG_IDFILE );
			const bool loaded = dstGltf.LoadBinaryModel( &bglbMem, kSrcTs, 0 );
			const unsigned int modelDelta  = Mem_GetTagAllocationCount( TAG_MODEL ) - modelBefore;
			const unsigned int idfileDelta = Mem_GetTagAllocationCount( TAG_IDFILE ) - idfileBefore;

			if( !loaded || !dstGltf.HasBinarySlab() || !dstGltf.BinarySlabWasAdoptedZeroCopy() )
			{
				ok = false;
				detail = "BGLB did not adopt single slab zero-copy";
			}
			else if( modelDelta > 2u || idfileDelta != 0u )
			{
				ok = false;
				detail.Format( "Gate BC-MEM-1 alloc delta exceeded (TAG_MODEL=%u limit<=2, TAG_IDFILE=%u limit==0)",
							   modelDelta, idfileDelta );
			}
			else if( dstGltf.Memory() < validBglbBytes.Num() )
			{
				ok = false;
				detail.Format( "BGLB Memory()=%d < slabSize=%d", dstGltf.Memory(), validBglbBytes.Num() );
			}
			else if( dstGltf.NumSurfaces() != 1 || dstGltf.NumJoints() != kRigJoints ||
					 dstGltf.IsDynamicModel() != DM_CACHED ||
					 dstGltf.GetJoints() == NULL ||
					 idStr::Cmp( dstGltf.GetJoints()[0].name.c_str(), "origin" ) != 0 ||
					 dstGltf.GetJoints()[0].parent != NULL ||
					 idStr::Cmp( dstGltf.GetJoints()[1].name.c_str(), "bone1" ) != 0 ||
					 dstGltf.GetJoints()[1].parent != &dstGltf.GetJoints()[0] ||
					 dstGltf.Bounds( NULL ) != rigBounds ||
					 dstGltf.NumTraceSurfaces() != 1 )
			{
				ok = false;
				detail = "BGLB surface/joint/bounds/state mismatch";
			}

			if( ok )
			{
				const modelSurface_t* surf = dstGltf.Surface( 0 );
				if( surf == NULL || surf->shader != matDefault || surf->geometry == NULL ||
					surf->geometry->numVerts != 3 || surf->geometry->numIndexes != 3 )
				{
					ok = false;
					detail = "BGLB surface geometry mismatch";
				}
				else
				{
					for( int v = 0; v < 3; ++v )
					{
						if( surf->geometry->verts[v].xyz != rigVerts[v].xyz ||
							!weightsAreCanonical( surf->geometry->verts[v], kRigJoints ) )
						{
							ok = false;
							detail.Format( "BGLB vertex[%d] position or canonical weight parity failed", v );
							break;
						}
					}
				}
			}

			if( ok )
			{
				traceSurface_t ts{};
				idBounds tracedBnds;
				if( !dstGltf.GetTraceSurface( 0, ts ) || ts.numVerts != 3 || ts.numIndexes != 3 ||
					!dstGltf.TraceSurfaceBounds( 0, &rigEnt, tracedBnds ) ||
					!tracedBnds.ContainsPoint( rigVerts[0].xyz ) ||
					!tracedBnds.ContainsPoint( rigVerts[1].xyz ) ||
					!tracedBnds.ContainsPoint( rigVerts[2].xyz ) )
				{
					ok = false;
					detail = "BGLB trace surface or posed bounds failed";
				}
			}

			if( ok )
			{
				idFile_Memory rtMem( "bc_bglb_rt2" );
				if( !dstGltf.WriteBinaryModelWithLength( &rtMem, kSrcTs, kSrcLen ) ||
					( int )rtMem.Length64() != validBglbBytes.Num() ||
					memcmp( rtMem.GetDataPtr(), validBglbBytes.Ptr(), ( size_t )validBglbBytes.Num() ) != 0 )
				{
					ok = false;
					detail = "BGLB re-serialized bytes differ from original";
				}
			}

			dstGltf.PurgeModel();
			if( ok && ( dstGltf.HasBinarySlab() || dstGltf.NumSurfaces() != 0 ) )
			{
				ok = false;
				detail = "BGLB PurgeModel did not release slab/surfaces";
			}
		}
		seedGltf.PurgeModel();
		report( "3. UBC1 'BGLB' v111 write, zero-copy load, weight/trace parity & purge", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 4. Malformed Payload Fuzz Suite across 'BRMS', 'BMD5', and 'BGLB'
	// -------------------------------------------------------------------------
	{
		bool ok = ( validBrmsBytes.Num() > 0 && validBmd5Bytes.Num() > 0 && validBglbBytes.Num() > 0 );
		idStr detail;

		auto expectRejectBrms = [&]( const char* caseName, const byte* data, int len )
		{
			if( !ok ) { return; }
			idFile_Memory fm( caseName );
			makeAlignedReadFile( data, len, fm );
			idRenderModelStatic m;
			m.InitEmpty( "bc_fuzz.lwo" );
			if( m.LoadBinaryModel( &fm, kSrcTs, 0 ) || m.HasBinarySlab() )
			{
				ok = false;
				detail.Format( "BRMS accepted malformed case '%s'", caseName );
				m.PurgeModel();
			}
		};
		auto expectRejectBmd5 = [&]( const char* caseName, const byte* data, int len )
		{
			if( !ok ) { return; }
			idFile_Memory fm( caseName );
			makeAlignedReadFile( data, len, fm );
			idRenderModelMD5 m;
			m.InitEmpty( "bc_fuzz.md5mesh" );
			if( m.LoadBinaryModel( &fm, kSrcTs, 0 ) || m.HasBinarySlab() )
			{
				ok = false;
				detail.Format( "BMD5 accepted malformed case '%s'", caseName );
				m.PurgeModel();
			}
		};
		auto expectRejectBglb = [&]( const char* caseName, const byte* data, int len )
		{
			if( !ok ) { return; }
			idFile_Memory fm( caseName );
			makeAlignedReadFile( data, len, fm );
			idRenderModelGLTF m;
			m.SetRequestedNameAndSource( "bc_fuzz.glb", "bc_fuzz.glb" );
			if( m.LoadBinaryModel( &fm, kSrcTs, 0 ) || m.HasBinarySlab() )
			{
				ok = false;
				detail.Format( "BGLB accepted malformed case '%s'", caseName );
				m.PurgeModel();
			}
		};

		if( ok )
		{
			// 4a. Truncated payloads
			expectRejectBrms( "brms_trunc_32", validBrmsBytes.Ptr(), 32 );
			expectRejectBrms( "brms_trunc_half", validBrmsBytes.Ptr(), validBrmsBytes.Num() / 2 );
			expectRejectBmd5( "bmd5_trunc_32", validBmd5Bytes.Ptr(), 32 );
			expectRejectBmd5( "bmd5_trunc_half", validBmd5Bytes.Ptr(), validBmd5Bytes.Num() / 2 );
			expectRejectBglb( "bglb_trunc_32", validBglbBytes.Ptr(), 32 );
			expectRejectBglb( "bglb_trunc_half", validBglbBytes.Ptr(), validBglbBytes.Num() / 2 );

			// 4b. Bad magic
			{
				idList<byte, TAG_TEMP> b = validBrmsBytes; memcpy( b.Ptr(), "XXXX", 4 );
				expectRejectBrms( "brms_bad_magic", b.Ptr(), b.Num() );
				b = validBmd5Bytes; memcpy( b.Ptr(), "XXXX", 4 );
				expectRejectBmd5( "bmd5_bad_magic", b.Ptr(), b.Num() );
				b = validBglbBytes; memcpy( b.Ptr(), "XXXX", 4 );
				expectRejectBglb( "bglb_bad_magic", b.Ptr(), b.Num() );
			}

			// 4c. Bad formatVersion (valid header CRC)
			auto testBadVersion = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcHeader_t hdr;
				memcpy( &hdr, b.Ptr(), sizeof( hdr ) );
				hdr.formatVersion = 999u;
				memcpy( b.Ptr(), &hdr, sizeof( hdr ) );
				recomputeUbcCrcs( b );
				rejectFn( tag, b.Ptr(), b.Num() );
			};
			testBadVersion( validBrmsBytes, expectRejectBrms, "brms_bad_ver" );
			testBadVersion( validBmd5Bytes, expectRejectBmd5, "bmd5_bad_ver" );
			testBadVersion( validBglbBytes, expectRejectBglb, "bglb_bad_ver" );

			// 4d. OOB triangle index in INDX (valid CRCs)
			auto testOobIndex = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcSectionEntry_t sec{};
				if( findSectionInBuf( b, "INDX", sec ) && sec.size >= sizeof( triIndex_t ) )
				{
					triIndex_t badIdx = ( triIndex_t )9999;
					memcpy( b.Ptr() + ( size_t )sec.offset, &badIdx, sizeof( badIdx ) );
					recomputeUbcCrcs( b );
					rejectFn( tag, b.Ptr(), b.Num() );
				}
			};
			testOobIndex( validBrmsBytes, expectRejectBrms, "brms_oob_index" );
			testOobIndex( validBmd5Bytes, expectRejectBmd5, "bmd5_oob_index" );
			testOobIndex( validBglbBytes, expectRejectBglb, "bglb_oob_index" );

			// 4e. OOB joint parentIndex in JNTS (valid CRCs)
			auto testOobJointParent = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcSectionEntry_t sec{};
				if( findSectionInBuf( b, "JNTS", sec ) && sec.size >= 2 * sizeof( ubcJointDesc_t ) )
				{
					ubcJointDesc_t jd{};
					memcpy( &jd, b.Ptr() + ( size_t )sec.offset + sizeof( ubcJointDesc_t ), sizeof( jd ) );
					jd.parentIndex = 5;
					memcpy( b.Ptr() + ( size_t )sec.offset + sizeof( ubcJointDesc_t ), &jd, sizeof( jd ) );
					recomputeUbcCrcs( b );
					rejectFn( tag, b.Ptr(), b.Num() );
				}
			};
			testOobJointParent( validBmd5Bytes, expectRejectBmd5, "bmd5_oob_parent" );
			testOobJointParent( validBglbBytes, expectRejectBglb, "bglb_oob_parent" );

			// 4f. Non-NUL-terminated STRS (last byte overwritten with 'X', valid CRCs)
			auto testNonNulStrs = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcSectionEntry_t sec{};
				if( findSectionInBuf( b, "STRS", sec ) && sec.size >= 2 )
				{
					b[ ( int )( sec.offset + sec.size - 1 ) ] = 'X';
					recomputeUbcCrcs( b );
					rejectFn( tag, b.Ptr(), b.Num() );
				}
			};
			testNonNulStrs( validBrmsBytes, expectRejectBrms, "brms_non_nul_strs" );
			testNonNulStrs( validBmd5Bytes, expectRejectBmd5, "bmd5_non_nul_strs" );
			testNonNulStrs( validBglbBytes, expectRejectBglb, "bglb_non_nul_strs" );

			// 4g. Zero total vertex skin weight in VERT (valid CRCs)
			auto testZeroWeight = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcSectionEntry_t sec{};
				if( findSectionInBuf( b, "VERT", sec ) && sec.size >= sizeof( idDrawVert ) )
				{
					idDrawVert dv;
					memcpy( &dv, b.Ptr() + ( size_t )sec.offset, sizeof( dv ) );
					dv.color2[0] = dv.color2[1] = dv.color2[2] = dv.color2[3] = 0;
					memcpy( b.Ptr() + ( size_t )sec.offset, &dv, sizeof( dv ) );
					recomputeUbcCrcs( b );
					rejectFn( tag, b.Ptr(), b.Num() );
				}
			};
			testZeroWeight( validBmd5Bytes, expectRejectBmd5, "bmd5_zero_weight" );
			testZeroWeight( validBglbBytes, expectRejectBglb, "bglb_zero_weight" );
		}
		report( "4. Malformed payload fuzz suite (BRMS/BMD5/BGLB: trunc, magic, ver, OOB idx/parent, non-NUL STRS, zero weight)",
				ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	if( failures == 0 )
	{
		common->Printf( "bcModelSelfTest: PASS\n" );
	}
	else
	{
		common->Printf( "bcModelSelfTest: FAIL (%d failures)\n", failures );
	}
}

#endif // !defined( DMAP )
