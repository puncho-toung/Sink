/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012-2024 Robert Beckebans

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

#ifndef __FILESYSTEM_LOCAL_H__
#define __FILESYSTEM_LOCAL_H__

#include <atomic>

#include "Prefetch.h"
#include "File_Smf.h"

#define FILE_HASH_SIZE			1024

struct searchpath_t
{
	idStr	path;		// c:\doom
	idStr	gamedir;	// base
	int		layer;		//puncho - MP-A5 (K40): rank in the layer order; a game dir's basepath and savepath share it

#if ENABLE_LEGACY_RESOURCES
	// RB: moved global resourcesFiles here
	idList< idResourceContainer* > resourceFiles;
	idList< uint32 > resourcePackIds;
#endif
	idList< idSmfContainer* > smfFiles;
};

class idFileSystemLocal : public idFileSystem
{
public:
	idFileSystemLocal();
	virtual ~idFileSystemLocal();

	virtual void			Init();
	virtual void			Restart();
	virtual void			Shutdown( bool reloading );
	virtual bool			IsInitialized() const;
	virtual idFileList* 	ListFiles( const char* relativePath, const char* extension, bool sort = false, bool fullRelativePath = false, const char* gamedir = NULL );
	virtual idFileList* 	ListFilesTree( const char* relativePath, const char* extension, bool sort = false,  bool allowSubdirsForResourcePaks = false, const char* gamedir = NULL );
	virtual void			FreeFileList( idFileList* fileList );
	virtual const char* 	OSPathToRelativePath( const char* OSPath );
	virtual const char* 	RelativePathToOSPath( const char* relativePath, const char* basePath );
	virtual const char* 	BuildOSPath( const char* base, const char* game, const char* relativePath );
	virtual const char* 	BuildOSPath( const char* base, const char* relativePath );
	virtual void			CreateOSPath( const char* OSPath );
	virtual int				ReadFile( const char* relativePath, void** buffer, ID_TIME_T* timestamp );
	virtual void			FreeFile( void* buffer );
	virtual int				WriteFile( const char* relativePath, const void* buffer, int size, const char* basePath = "fs_savepath" );
	virtual void			RemoveFile( const char* relativePath );
	virtual	bool			RemoveDir( const char* relativePath );
	virtual bool			RenameFile( const char* relativePath, const char* newName, const char* basePath = "fs_savepath" );
#if ENABLE_LEGACY_RESOURCES
	virtual void			MountPrefetchResource( const char* name );
	virtual void			ReleasePrefetchResource();
#endif
	virtual bool			LocateFile( const char* path, resolvedFile_t& out, int searchFlags, const char* gamedir = NULL );
	virtual idFile* 		OpenFileReadFlags( const char* relativePath, int searchFlags, bool allowCopyFiles = true, const char* gamedir = NULL );
	virtual idFile* 		OpenFileRead( const char* relativePath, bool allowCopyFiles = true, const char* gamedir = NULL );
	virtual idFile* 		OpenFileReadMemory( const char* relativePath, bool allowCopyFiles = true, const char* gamedir = NULL );
	virtual idFile* 		OpenFileWrite( const char* relativePath, const char* basePath = "fs_savepath" );
	virtual idFile* 		OpenFileAppend( const char* relativePath, bool sync = false, const char* basePath = "fs_basepath" );
	virtual idFile* 		OpenFileByMode( const char* relativePath, fsMode_t mode );
	virtual idFile* 		OpenExplicitFileRead( const char* OSPath );
	virtual idFile* 		OpenExplicitFileWrite( const char* OSPath );
#if defined( USE_SOUND_MIXER )
	//puncho - DLE5 (R-DLE-7, AXDLEB-3): the exact-path calls, the last virtuals of idFileSystem
	virtual idFile*			OpenExplicitFileReadStatus( const char* OSPath, bool& absent, int& osError );
	virtual idFile*			OpenExplicitFileWriteNew( const char* OSPath, int& osError );
	virtual bool			RemoveExplicitFile( const char* OSPath, int& osError );
	//puncho - DLE r4 (AXDLE5-1, -2): the exact wide rename, the last virtual of idFileSystem
	virtual bool			RenameExplicitFile( const char* fromOSPath, const char* toOSPath, bool replace, int& osError );
#endif
	virtual void			CloseFile( idFile* f );
	virtual void			FindDLL( const char* basename, char dllPath[ MAX_OSPATH ] );
	virtual void			CopyFile( const char* fromOSPath, const char* toOSPath );
	virtual findFile_t		FindFile( const char* path );
	virtual bool			FilenameCompare( const char* s1, const char* s2 ) const;
	virtual int				GetFileLength( const char* relativePath );
	virtual sysFolder_t		IsFolder( const char* relativePath, const char* basePath = "fs_basepath" );
	//puncho start - MP-A5 (K21)
	virtual int				GetNumLayers() const
	{
		return layerNames.Num();
	}
	virtual const char*		GetLayerName( int layer ) const
	{
		return layerNames[ layer ];
	}
	virtual int				GetWriteLayer() const
	{
		return writeLayer;
	}
	virtual int				GetFileLayer( const char* relativePath );
	virtual void			GetFileLayers( const char* relativePath, idList<int>& layers );
	virtual idFile*			OpenFileReadFromLayer( const char* relativePath, int layer );
	virtual void			ClearLayerSets();	//puncho - P1-M2
	virtual void			GetModList( idStrList& mods ) const;
	//puncho end
	// resource tracking
	virtual void			EnableBackgroundCache( bool enable );
	virtual void			BeginLevelLoad( const char* name, char* _blockBuffer, int _blockBufferSize );
	virtual void			EndLevelLoad();

	// RB begin
	virtual bool			InProductionMode();

	// Returns true if Doom 2004 is detected
	virtual bool			IsDoom2004() const
	{
		return doom2004Found;
	}

	// Returns true if Doom 2019 is detected
	// that one is BFG without Doom 1 & 2 and without multiplayer
	virtual bool			IsDoom2019() const
	{
		return doom2019Found;
	}
	// RB end
#if ENABLE_LEGACY_RESOURCES
	virtual bool			UsingResourceFiles()
	{
		// was return resourceFiles.Num() > 0;
		return resourceFilesFound;
	}
	virtual bool			UsingResourceBuild() const
	{
		return resourceFilesFound || resourceBuildSmfFound;
	}
	virtual void			UnloadMapResources( const char* name );
	virtual void			UnloadResourceContainer( const char* name );
#else
	virtual bool			UsingResourceFiles()
	{
		return false;
	}
	virtual bool			UsingResourceBuild() const
	{
		return resourceBuildSmfFound;
	}
	virtual void			UnloadMapResources( const char* ) {}
	virtual void			UnloadResourceContainer( const char* ) {}
#endif
	virtual bool			UsingSmfFiles() const
	{
		return smfFilesFound;
	}
	virtual bool			GetPackSortKey( const char* fileName, uint32& outPackId, uint64& outOffset, int layer = -1 );
	virtual int				ReadFilePrefix( const char* relativePath, void* dst, int maxBytes, int layer = -1 );
	virtual bool			ReloadSmfPack( const char* packFileName, const char* gameDir = NULL );
	virtual uint32			GetSearchPathGeneration() const
	{
		return searchPathGeneration.load( std::memory_order_acquire );
	}

	virtual void			StartPreload( const idStrList& _preload );
	virtual void			StopPreload();
#if ENABLE_LEGACY_RESOURCES
	virtual int				ReadFromBGL( idFile* _resourceFile, void* _buffer, int _offset, int _len );
#else
	virtual int				ReadFromBGL( idFile*, void*, int, int ) { return 0; }
#endif
	virtual unsigned int	GetReadBytes() const;
	virtual bool			IsBinaryModel( const idStr& resName ) const;
	virtual bool			IsSoundSample( const idStr& resName ) const;
	virtual void			FreeResourceBuffer() {}
	bool					LayerPackHoldsFile( const char* relativePath, int layer );
	void					RegisterLayerPath( int layer, const char* relativePath );
	virtual void			AddImagePreload( const char* resName, int _filter, int _repeat, int _usage, int _cube )
	{
		preloadList.AddImage( resName, _filter, _repeat, _usage, _cube );
	}
	virtual void			AddSamplePreload( const char* resName )
	{
		preloadList.AddSample( resName );
	}
	virtual void			AddModelPreload( const char* resName )
	{
		preloadList.AddModel( resName );
	}
	virtual void			AddAnimPreload( const char* resName )
	{
		preloadList.AddAnim( resName );
	}
	virtual void			AddCollisionPreload( const char* resName )
	{
		preloadList.AddCollisionModel( resName );
	}
	virtual void			AddParticlePreload( const char* resName )
	{
		preloadList.AddParticle( resName );
	}

	static void				Dir_f( const idCmdArgs& args );
	static void				DirTree_f( const idCmdArgs& args );
	static void				Path_f( const idCmdArgs& args );
	static void				TouchFile_f( const idCmdArgs& args );
	static void				TouchFileList_f( const idCmdArgs& args );
#if ENABLE_LEGACY_RESOURCES
	static void				BuildGame_f( const idCmdArgs& args );
	//static void				FileStats_f( const idCmdArgs &args );
	static void				WriteResourceFile_f( const idCmdArgs& args );
	static void				ExtractResourceFile_f( const idCmdArgs& args );
	static void				UpdateResourceFile_f( const idCmdArgs& args );
	static void				GenerateResourceCRCs_f( const idCmdArgs& args );
	static void				CreateCRCsForResourceFileList( const idFileList& list );
#endif
	static void				ListModConflicts_f( const idCmdArgs& args );	//puncho - MP-A5 (K43)
	static void				SmfSelfTest_f( const idCmdArgs& args );

#if ENABLE_LEGACY_RESOURCES
	void					BuildOrderedStartupContainer();
#endif
private:
	idList<searchpath_t>	searchPaths;
	int						loadCount;			// total files read
	int						loadStack;			// total files in memory
	idStr					gameFolder;			// this will be a single name without separators
	//puncho start - MP-A5 (K40)
	idStrList				layerNames;			// the game dir of each layer, indexed by rank
	int						writeLayer;			// gameFolder's rank
	// MP-A5 (K21): the loose files of each layer, one directory listing at the first query into that directory and
	// kept up by the writers, so a layer query is a hash probe; the containers have their own cacheHash
	idSysMutex				layerSetMutex;
	idStrList				layerPaths[ MAX_MOD_LAYERS + 1 ];
	idHashIndex				layerPathHash[ MAX_MOD_LAYERS + 1 ];
	idStrList				layerDirs[ MAX_MOD_LAYERS + 1 ];		// the directories listed so far
	idHashIndex				layerDirHash[ MAX_MOD_LAYERS + 1 ];
	//puncho end

	static idCVar			fs_debug;
	static idCVar			fs_debugResources;
	static idCVar			fs_copyfiles;
	static idCVar			fs_buildResources;
	static idCVar			fs_game;
	static idCVar			fs_game_base;
	static idCVar			fs_mods;			//puncho - MP-A5 (K40)
	static idCVar			fs_enableBGL;
	static idCVar			fs_debugBGL;

	idStr					manifestName;
	idStrList				fileManifest;
	idPreloadManifest		preloadList;

#if ENABLE_LEGACY_RESOURCES
	//puncho - transitions (stage 3 review): the predicted map's container, opened for LocateFile only, outside the
	// search order, so it neither stays mounted nor shadows the current map's container for on-demand loads
	idResourceContainer*	prefetchResource = NULL;
	int						prefetchResourceLayer = -1;

	// RB: shortcut
	bool	resourceFilesFound = false;
#else
	int		legacyResourcesIgnoredCount = 0;
	idStr	legacyResourcesFirstDir;
#endif
	int		legacyPk4IgnoredCount = 0;
	idStr	legacyPk4FirstDir;
	bool	smfFilesFound = false;
	bool	resourceBuildSmfFound = false;
	bool	doom2004Found = false;
	bool	doom2019Found = false;
	uint32	nextPackId = 1;
	std::atomic<uint32>		searchPathGeneration{ 1u };

private:

	void					BumpSearchPathGeneration()
	{
		searchPathGeneration.fetch_add( 1u, std::memory_order_release );
	}

#if ENABLE_LEGACY_RESOURCES
	// .resource file creation
	void					ClearResourcePacks();
	void					WriteResourcePacks();
	void					AddRenderProgs( idStrList& files );
	void					AddFonts( idStrList& files );
#endif

	void					ReplaceSeparators( idStr& path, char sep = PATHSEPARATOR_CHAR );
	int						ListOSFiles( const char* directory, const char* extension, idStrList& list );
	idFileHandle			OpenOSFile( const char* name, fsMode_t mode );
	void					CloseOSFile( idFileHandle o );
	int64					DirectFileLength( idFileHandle o );
	void					CopyFile( idFile* src, const char* toOSPath );
	int						AddUnique( const char* name, idStrList& list, idHashIndex& hashIndex ) const;
	void					GetExtensionList( const char* extension, idStrList& extensionList ) const;

	// RB: added bool allowSubdirsForResourcePaks
	int						GetFileList( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks = false, const char* gamedir = NULL );
	int						GetFileListInternal( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir, bool includeSmf );
	int						GetFileListTree( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool allowSubdirsForResourcePaks = false, const char* gamedir = NULL );
	int						GetFileListTree_r( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool allowSubdirsForResourcePaks, const char* gamedir );
	void					AddGameDirectory( const char* path, const char* dir, int layer );
	//puncho start - MP-A5 (K21, K21a, K43)
	void					GetLayerFileList( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir, int layer );
	void					GetLayerFileListInternal( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir, int layer, bool includeSmf );
	idFile*					OpenLayerFile( const char* relativePath, int searchFlags, bool allowCopyFiles, const char* gamedir, int layer );
	// P2b.1.5: the one search of a read, the identity of what it found, and the open half
	bool					FindInLayer( const char* relativePath, int searchFlags, const char* gamedir, int layer, int resolveFlags, resolvedFile_t& out, uint32* outPackId = NULL );
	bool					FindAcrossLayers( const char* relativePath, int searchFlags, const char* gamedir, int layer, resolvedFile_t& out, uint32* outPackId = NULL );
	bool					FillIdentity( const char* relativePath, const resolvedFile_t& found, resolvedFile_t& out );
	idFile*					OpenResolvedFile( const char* relativePath, int searchFlags, bool allowCopyFiles, const resolvedFile_t& found );
	void					RecordManifestPath( const char* relativePath );
	idFile*					ServePrefetched( const char* relativePath, int layer, const resolvedFile_t& found );
	bool					LayerHoldsFile( const char* relativePath, int layer );
	void					AddLayerPath( int layer, const char* relativePath );
	void					AddLayerPath_Locked( int layer, const char* relativePath );
	void					ListLayerDir_Locked( int layer, const char* relativeDir );
	void					ListLayerFiles_r( const char* osPath, const char* relativePath, idStrList& list, idHashIndex& hashIndex );
	int						FindLayerShadows( idStrList& paths, idList<int>& pathLayers );
	void					FreeLayerSets();
	//puncho end

#if ENABLE_LEGACY_RESOURCES
	//puncho - P2b.1.5: rc is FindInLayer's entry in its container's table; the lookup and its static copy are gone
	idFile* 				GetResourceFile( const idResourceCacheEntry& rc, bool memFile );
	bool					GetResourceCacheEntry( const char* fileName, idResourceCacheEntry& rc, int layer = -1 );
	idVec2i					AddResourceFile( const char* resourceFileName );
	void					RemoveMapResourceFile( const char* resourceFileName );
	void					RemoveResourceFileByIndex( const idVec2i& idx );
	void					RemoveResourceFile( const char* resourceFileName );
	idVec2i					FindResourceFile( const char* resourceFileName );
#endif

	void					SetupGameDirectories( const char* gameName, int layer );
	void					Startup();
	void					InitPrecache();
	void					ReOpenCacheFiles();

	// WP-SMF1: SMF outer pack helpers
	idFile*					GetSmfFile( const idSmfContainer* smf, int entryIdx, bool memFile, bool preferStream = false );
	bool					FindSmfEntry( const char* fileName, const idSmfContainer*& outContainer, int& outEntryIdx, int layer = -1 ) const;
};

extern idFileSystemLocal	fileSystemLocal;

extern idCVar	fs_basepath;
extern idCVar	fs_savepath;
extern idCVar	fs_resourceLoadPriority;
extern idCVar	fs_enableBackgroundCaching;

bool FS_IsOSPath( const char* path );
bool FS_NormalizeVfsPath( const char* in, idStrStatic< MAX_OSPATH >& out );
#if !defined( ID_RETAIL )
void FS_TraceOpens_f( const idCmdArgs& args );
#endif

#endif /* !__FILESYSTEM_LOCAL_H__ */
