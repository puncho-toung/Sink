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

#include "precompiled.h"
#pragma hdrstop

#include "Unzip.h"
#include "Prefetch.h"
#include <time.h>

#if !defined( TYPEINFOPROJECT ) && !defined( DMAP  )
	#include "Zip.h"
#endif

#ifdef WIN32
	#include <io.h>	// for _read

	// RB: to allow path names longer than 260 chars
	wchar_t* MakeWindowsLongPathW( const char* utf8Path );
#else
	#if !__MACH__ && __MWERKS__
		#include <types.h>
		#include <stat.h>
	#else
		#include <sys/types.h>
		#include <sys/stat.h>
	#endif
	#include <unistd.h>
#endif


/*
=============================================================================

DOOM FILESYSTEM

All of Doom's data access is through a hierarchical file system, but the contents of
the file system can be transparently merged from several sources.

A "relativePath" is a reference to game file data, which must include a terminating zero.
"..", "\\", and ":" are explicitly illegal in qpaths to prevent any references
outside the Doom directory system.

The "base path" is the path to the directory holding all the game directories and
usually the executable. It defaults to the current directory, but can be overridden
with "+set fs_basepath c:\doom" on the command line. The base path cannot be modified
at all after startup.

The "save path" is the path to the directory where game files will be saved. It defaults
to the base path, but can be overridden with a "+set fs_savepath c:\doom" on the
command line. Any files that are created during the game (demos, screenshots, etc.) will
be created reletive to the save path.

If a user runs the game directly from a CD, the base path would be on the CD. This
should still function correctly, but all file writes will fail (harmlessly).

The "base game" is the directory under the paths where data comes from by default, and
can be either "base" or "demo".

The "current game" may be the same as the base game, or it may be the name of another
directory under the paths that should be searched for files before looking in the base
game. The game directory is set with "+set fs_game myaddon" on the command line. This is
the basis for addons.

No other directories outside of the base game and current game will ever be referenced by
filesystem functions.

Because we will have updated executables freely available online, there is no point to
trying to restrict demo / oem versions of the game with code changes. Demo / oem versions
should be exactly the same executables as release versions, but with different data that
automatically restricts where game media can come from to prevent add-ons from working.

If the "fs_copyfiles" cvar is set to 1, then every time a file is sourced from the base
path, it will be copied over to the save path. This is a development aid to help build
test releases and to copy working sets of files.

The relative path "sound/newstuff/test.wav" would be searched for in the following places:

for save path, base path:
	for current game, base game:
		search directory
		search zip files

downloaded files, to be written to save path + current game's directory

The filesystem can be safely shutdown and reinitialized with different
basedir / cddir / game combinations, but all other subsystems that rely on it
(sound, video) must also be forced to restart.

"additional mod path search":
fs_game_base can be used to set an additional search path
in search order, fs_game, fs_game_base, BASEGAME
for instance to base a mod of D3 + D3XP assets, fs_game mymod, fs_game_base d3xp

//puncho start - MP-A5 content layers (K40, K21a)
fs_mods lists further game dirs, comma-separated, in load order.
The layers rank base 0, fs_game_base, each fs_mods entry, then fs_game, which stays the top layer and
the write target (gameFolder is never a mod). A file is served by the highest layer that holds it;
inside one layer, loose files, .pk4 and .resources keep the order fs_resourceLoadPriority gives them.
With fs_mods, fs_game_base and fs_game empty there is one layer and the search is the old one.
//puncho end

=============================================================================
*/

#define MAX_ZIPPED_FILE_NAME	2048
#define FILE_HASH_SIZE			1024

#define	DOOM3_PAK0_CHECKSUM		0x28d208f1

struct searchpath_t
{
	idStr	path;		// c:\doom
	idStr	gamedir;	// base
	int		layer;		//puncho - MP-A5 (K40): rank in the layer order; a game dir's basepath and savepath share it

	// RB: moved global resourcesFiles here
	idList< idResourceContainer* > resourceFiles;
	idList< idZipContainer* > zipFiles;
};

class idFileSystemLocal : public idFileSystem
{
public:
	idFileSystemLocal();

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
	virtual void			MountPrefetchResource( const char* name );
	virtual void			ReleasePrefetchResource();
	virtual bool			LocateFile( const char* path, resolvedFile_t& out, int searchFlags, const char* gamedir = NULL );
	virtual idFile* 		OpenFileReadFlags( const char* relativePath, int searchFlags, bool allowCopyFiles = true, const char* gamedir = NULL );
	virtual idFile* 		OpenFileRead( const char* relativePath, bool allowCopyFiles = true, const char* gamedir = NULL );
	virtual idFile* 		OpenFileReadMemory( const char* relativePath, bool allowCopyFiles = true, const char* gamedir = NULL );
	virtual idFile* 		OpenFileWrite( const char* relativePath, const char* basePath = "fs_savepath" );
	virtual idFile* 		OpenFileAppend( const char* relativePath, bool sync = false, const char* basePath = "fs_basepath" );
	virtual idFile* 		OpenFileByMode( const char* relativePath, fsMode_t mode );
	virtual idFile* 		OpenExplicitFileRead( const char* OSPath );
	virtual idFile* 		OpenExplicitFileWrite( const char* OSPath );
	virtual idFile_Cached* 		OpenExplicitPakFile( const char* OSPath );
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
	virtual void			AbortLevelLoad();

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

	virtual bool			UsingZipFiles()
	{
		return zipFilesFound;
	}
	// RB end
	virtual bool			UsingResourceFiles()
	{
		// was return resourceFiles.Num() > 0;
		return resourceFilesFound;
	}
	virtual void			UnloadMapResources( const char* name );
	virtual void			UnloadResourceContainer( const char* name );

	virtual void			StartPreload( const idStrList& _preload );
	virtual void			StopPreload();
	//puncho - P2b.1.5: rc is FindInLayer's entry in its container's table; the lookup and its static copy are gone
	idFile* 				GetResourceFile( const idResourceCacheEntry& rc, bool memFile );
	bool					GetResourceCacheEntry( const char* fileName, idResourceCacheEntry& rc, int layer = -1 );
	virtual int				ReadFromBGL( idFile* _resourceFile, void* _buffer, int _offset, int _len );
	virtual unsigned int	GetReadBytes() const;
	virtual bool			IsBinaryModel( const idStr& resName ) const;
	virtual bool			IsSoundSample( const idStr& resName ) const;
	virtual void			FreeResourceBuffer()
	{
		resourceBufferAvailable = resourceBufferSize;
	}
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
	static void				BuildGame_f( const idCmdArgs& args );
	//static void				FileStats_f( const idCmdArgs &args );
	static void				WriteResourceFile_f( const idCmdArgs& args );
	static void				ExtractResourceFile_f( const idCmdArgs& args );
	static void				UpdateResourceFile_f( const idCmdArgs& args );
	static void				GenerateResourceCRCs_f( const idCmdArgs& args );
	static void				CreateCRCsForResourceFileList( const idFileList& list );
	static void				ListModConflicts_f( const idCmdArgs& args );	//puncho - MP-A5 (K43)

	void					BuildOrderedStartupContainer();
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

	byte* 	resourceBufferPtr;
	int		resourceBufferSize;
	int		resourceBufferAvailable;
	int		numFilesOpenedAsCached;

	//puncho - transitions (stage 3 review): the predicted map's container, opened for LocateFile only, outside the
	// search order, so it neither stays mounted nor shadows the current map's container for on-demand loads
	idResourceContainer*	prefetchResource = NULL;
	int						prefetchResourceLayer = -1;

	// RB: shortcut
	bool	resourceFilesFound = false;
	bool	zipFilesFound = false;
	bool	doom2004Found = false;
	bool	doom2019Found = false;

private:

	// .resource file creation
	void					ClearResourcePacks();
	void					WriteResourcePacks();
	void					AddRenderProgs( idStrList& files );
	void					AddFonts( idStrList& files );

	void					ReplaceSeparators( idStr& path, char sep = PATHSEPARATOR_CHAR );
	int						ListOSFiles( const char* directory, const char* extension, idStrList& list );
	idFileHandle			OpenOSFile( const char* name, fsMode_t mode );
	void					CloseOSFile( idFileHandle o );
	int						DirectFileLength( idFileHandle o );
	void					CopyFile( idFile* src, const char* toOSPath );
	int						AddUnique( const char* name, idStrList& list, idHashIndex& hashIndex ) const;
	void					GetExtensionList( const char* extension, idStrList& extensionList ) const;

	// RB: added bool allowSubdirsForResourcePaks
	int						GetFileList( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks = false, const char* gamedir = NULL );
	int						GetFileListTree( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool allowSubdirsForResourcePaks = false, const char* gamedir = NULL );
	void					AddGameDirectory( const char* path, const char* dir, int layer );
	//puncho start - MP-A5 (K21, K21a, K43)
	void					GetLayerFileList( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir, int layer );
	idFile*					OpenLayerFile( const char* relativePath, int searchFlags, bool allowCopyFiles, const char* gamedir, int layer );
	// P2b.1.5: the one search of a read, the identity of what it found, and the open half
	bool					FindInLayer( const char* relativePath, int searchFlags, const char* gamedir, int layer, int resolveFlags, resolvedFile_t& out );
	bool					FillIdentity( const char* relativePath, const resolvedFile_t& found, resolvedFile_t& out );
	idFile*					OpenResolvedFile( const char* relativePath, int searchFlags, bool allowCopyFiles, const resolvedFile_t& found );
	idFile*					ServePrefetched( const char* relativePath, int layer, const resolvedFile_t& found );
	bool					LayerHoldsFile( const char* relativePath, int layer );
	void					AddLayerPath( int layer, const char* relativePath );
	void					ListLayerDir( int layer, const char* relativeDir );
	void					ListLayerFiles_r( const char* osPath, const char* relativePath, idStrList& list, idHashIndex& hashIndex );
	int						FindLayerShadows( idStrList& paths, idList<int>& pathLayers );
	//puncho end

	idVec2i					AddResourceFile( const char* resourceFileName );
	void					RemoveMapResourceFile( const char* resourceFileName );
	void					RemoveResourceFileByIndex( const idVec2i& idx );
	void					RemoveResourceFile( const char* resourceFileName );
	idVec2i					FindResourceFile( const char* resourceFileName );

	void					SetupGameDirectories( const char* gameName, int layer );
	void					Startup();
	void					InitPrecache();
	void					ReOpenCacheFiles();

	// RB: PK4 support
	//puncho - P2b.1.5: rc is FindInLayer's entry in its container's table; the lookup and its static copy are gone
	idFile* 				GetZipFile( const idZipCacheEntry& rc, const char* fileName, bool memFile );
	bool					GetZipCacheEntry( const char* fileName, idZipCacheEntry& rc, int layer = -1 );
};

idCVar	idFileSystemLocal::fs_debug( "fs_debug", "0", CVAR_SYSTEM | CVAR_INTEGER, "", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
idCVar	idFileSystemLocal::fs_debugResources( "fs_debugResources", "0", CVAR_SYSTEM | CVAR_BOOL, "" );
idCVar	idFileSystemLocal::fs_enableBGL( "fs_enableBGL", "0", CVAR_SYSTEM | CVAR_BOOL, "" );
idCVar	idFileSystemLocal::fs_debugBGL( "fs_debugBGL", "0", CVAR_SYSTEM | CVAR_BOOL, "" );
idCVar	idFileSystemLocal::fs_copyfiles( "fs_copyfiles", "0", CVAR_SYSTEM | CVAR_INIT | CVAR_BOOL, "Copy every file touched to fs_savepath" );
idCVar	idFileSystemLocal::fs_buildResources( "fs_buildresources", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_INIT, "Copy every file touched to a resource file" );
idCVar	idFileSystemLocal::fs_game( "fs_game", "", CVAR_SYSTEM | CVAR_INIT | CVAR_SERVERINFO, "mod path" );
idCVar  idFileSystemLocal::fs_game_base( "fs_game_base", "", CVAR_SYSTEM | CVAR_INIT | CVAR_SERVERINFO, "alternate mod path, searched after the main fs_game path, before the basedir" );
idCVar	idFileSystemLocal::fs_mods( "fs_mods", "", CVAR_SYSTEM | CVAR_INIT | CVAR_SERVERINFO, "mod game dirs, comma-separated in load order; each is a content layer above fs_game_base and below fs_game" );	//puncho - MP-A5 (K40)

idCVar	fs_basepath( "fs_basepath", "", CVAR_SYSTEM | CVAR_INIT, "" );
idCVar	fs_savepath( "fs_savepath", "", CVAR_SYSTEM | CVAR_INIT, "" );
idCVar	fs_resourceLoadPriority( "fs_resourceLoadPriority", "0", CVAR_SYSTEM , "if 1, open requests will be honored from resource files first; if 0, the resource files are checked after normal search paths" );
idCVar	fs_enableBackgroundCaching( "fs_enableBackgroundCaching", "1", CVAR_SYSTEM , "if 1 allow the 360 to precache game files in the background" );

idFileSystemLocal	fileSystemLocal;
idFileSystem* 		fileSystem = &fileSystemLocal;

extern thread_local bool fileReadContainer;	// File.cpp; ReadFromBGL sets it, and FileReadBytes leaves those reads out
unsigned int FileReadBytes();	// File.cpp; bytes read from disk, container reads (fileReadContainer) left out

//puncho start - P2b.1.0: fs_traceOpens <file> writes a line for each read open OpenFileReadFlags or
// OpenFileReadFromLayer serves, "<source> <path> <length>" with the source loose, zip, resource or prefetch, and a line
// for each LocateFile or served open that reads a file's identity, "resolve <kind> <path> <length>" ("resolve miss" for a
// LocateFile that misses every layer), so a load's opens, their sources and the resolves per open can be counted and
// compared. Opens come from several threads; the lock orders the lines, and a comparison reads them as a sorted set as
// well as in order
#if !defined( ID_RETAIL )
static idSysMutex	traceOpensLock;
static idFile*		traceOpensFile;	// NULL while not tracing; swapped only under traceOpensLock
static int			traceOpensLines;
#endif

/*
================
TraceOpensLine
================
*/
static void TraceOpensLine( const char* source, const char* path, int64 length )
{
#if !defined( ID_RETAIL )
	if( traceOpensFile == NULL )
	{
		return;	// unlocked hint; re-checked under the lock
	}
	idScopedCriticalSection lock( traceOpensLock );
	if( traceOpensFile != NULL )
	{
		traceOpensFile->Printf( "%s %s %lld\n", source, path, ( long long )length );
		traceOpensLines++;
	}
#endif
}

/*
================
TraceOpen

file is the open OpenResolvedFile or the prefetcher returns, never NULL
================
*/
static idFile* TraceOpen( const char* source, const char* path, idFile* file )
{
#if !defined( ID_RETAIL )
	if( traceOpensFile != NULL )	// unlocked hint; re-checked under the lock
	{
		TraceOpensLine( source, path, file->Length() );
	}
#endif
	return file;
}

#if !defined( ID_RETAIL )
/*
================
TraceOpens_f

fs_traceOpens <file under fs_savepath> starts a trace, closing the one before; no argument ends it. The running trace
is closed before the next file opens, so a trace restarted under the same name never shares the file with the old
handle; a name that cannot be opened leaves tracing off
================
*/
static void TraceOpens_f( const idCmdArgs& args )
{
	idFile* previous;
	int lines;
	{
		idScopedCriticalSection lock( traceOpensLock );
		previous = traceOpensFile;
		lines = traceOpensLines;
		traceOpensFile = NULL;
		traceOpensLines = 0;
	}
	if( previous != NULL )
	{
		common->Printf( "fs_traceOpens: %d lines in %s\n", lines, previous->GetName() );
		fileSystem->CloseFile( previous );
	}
	if( args.Argc() > 1 )
	{
		const char* raw = args.Argv( 1 );
		idStr outPath;
		if( strchr( raw, '/' ) != NULL || strchr( raw, '\\' ) != NULL )
		{
			outPath = raw;
		}
		else
		{
			idStr stem = raw;
			stem.StripFileExtension();
			outPath = FS_BuildDebugFilePath( "fs", stem.c_str(), "txt", true, "fs_savepath" );
		}
		idFile* next = fileSystem->OpenFileWrite( outPath.c_str(), "fs_savepath" );
		if( next == NULL )
		{
			common->Printf( "fs_traceOpens: can't write %s; tracing is off\n", outPath.c_str() );
			return;
		}
		FS_WriteDebugFileHeader( next, "// " );
		idScopedCriticalSection lock( traceOpensLock );
		traceOpensFile = next;
		common->Printf( "fs_traceOpens: tracing to %s\n", outPath.c_str() );
	}
}
#endif
//puncho end

/*
================
idFileSystemLocal::ReadFromBGL
================
*/
int idFileSystemLocal::ReadFromBGL( idFile* _resourceFile, void* _buffer, int _offset, int _len )
{
	if( _resourceFile->Tell() != _offset )
	{
		_resourceFile->Seek( _offset, FS_SEEK_SET );
	}
	const bool previous = fileReadContainer;
	fileReadContainer = true;
	const int result = _resourceFile->Read( _buffer, _len );
	fileReadContainer = previous;
	return result;
}

/*
================
idFileSystemLocal::GetReadBytes
================
*/
unsigned int idFileSystemLocal::GetReadBytes() const
{
	return FileReadBytes();
}

/*
================
idFileSystemLocal::StartPreload
================
*/
void idFileSystemLocal::StartPreload( const idStrList& _preload )
{
}

/*
================
idFileSystemLocal::StopPreload
================
*/
void idFileSystemLocal::StopPreload()
{
}

/*
================
idFileSystemLocal::idFileSystemLocal
================
*/
idFileSystemLocal::idFileSystemLocal()
{
	loadCount = 0;
	loadStack = 0;
	writeLayer = 0;
	resourceBufferPtr = NULL;
	resourceBufferSize = 0;
	resourceBufferAvailable = 0;
	numFilesOpenedAsCached = 0;
}

/*
===========
idFileSystemLocal::FilenameCompare

Ignore case and separator char distinctions
===========
*/
bool idFileSystemLocal::FilenameCompare( const char* s1, const char* s2 ) const
{
	int		c1, c2;

	do
	{
		c1 = *s1++;
		c2 = *s2++;

		if( c1 >= 'a' && c1 <= 'z' )
		{
			c1 -= ( 'a' - 'A' );
		}
		if( c2 >= 'a' && c2 <= 'z' )
		{
			c2 -= ( 'a' - 'A' );
		}

		if( c1 == '\\' || c1 == ':' )
		{
			c1 = '/';
		}
		if( c2 == '\\' || c2 == ':' )
		{
			c2 = '/';
		}

		if( c1 != c2 )
		{
			return true;		// strings not equal
		}
	}
	while( c1 );

	return false;		// strings are equal
}

/*
========================
idFileSystemLocal::GetFileLength
========================
*/
int idFileSystemLocal::GetFileLength( const char* relativePath )
{
	idFile* 	f;
	int			len;

	if( !IsInitialized() )
	{
		idLib::FatalError( "Filesystem call made without initialization" );
	}

	if( !relativePath || !relativePath[0] )
	{
		idLib::Warning( "idFileSystemLocal::GetFileLength with empty name" );
		return -1;
	}

	// RB: TODO this should probably be guarded by fs_resourceLoadPriority

	//puncho - MP-A5 (K21a): only the serving layer's containers answer, so a loose mod file is not measured by a packed
	// base copy; with one layer the lookup is skipped and every container answers
	const int layer = ( layerNames.Num() > 1 ) ? GetFileLayer( relativePath ) : -1;

	// RB: .pk4 files have a higher priority than .resources because they are aimed for modding
	if( UsingZipFiles() )
	{
		idZipCacheEntry rc;
		if( GetZipCacheEntry( relativePath, rc, layer ) )
		{
			return rc.length;
		}
	}
	// RB end

	if( UsingResourceFiles() )
	{
		idResourceCacheEntry rc;
		if( GetResourceCacheEntry( relativePath, rc, layer ) )
		{
			return rc.length;
		}
	}

	// look for it in the filesystem or pack files
	f = OpenFileRead( relativePath, false );
	if( f == NULL )
	{
		return -1;
	}

	len = ( int )f->Length();

	delete f;
	return len;
}

/*
=============================================================================

LEVEL LOAD DIRECTORY LISTS

A level load asks for thousands of files that do not exist: an image's source in each format it could have, in every search
path. Each is a failed open. Between BeginLevelLoad and EndLevelLoad the first probe in an OS directory lists it once, and a
name the list does not hold is not opened. What the engine writes or renames in the meantime is added to the lists, so its own
caches are found as before; a file another program adds during the load may be missed until the load ends. Whatever the
lists cannot answer exactly is opened as before: a name that is not plain ASCII or that Windows would rewrite, and a
directory that holds a non-ASCII name ( the file system's case folding maps some of those to ASCII letters ) or that could
not be listed. A directory that does not exist is an empty list. fs_loadDirLists 2 opens anyway and prints a difference

=============================================================================
*/
idCVar fs_loadDirLists( "fs_loadDirLists", "1", CVAR_SYSTEM | CVAR_INTEGER, "during a level load list each directory once and do not open a file its list does not hold: 0 off (every probe is an open), 1 on, 2 on, and every skipped open is made anyway and a file it finds is printed and used", 0, 2 );

#if defined( _WIN32 )
static bool FS_IsWindowsReservedName( const char* stem );

struct fsDirList_t
{
	idStr			dir;		// as the probes spell it, separators as backslashes
	bool			exact;		// false: the list cannot answer, every probe opens
	idStrList		names;		// long and short names
	idHashIndex		hash;
};

static idSysMutex				fsDirListsLock;
static volatile bool			fsDirListsOn;		// between BeginLevelLoad and EndLevelLoad
static idList<fsDirList_t*>		fsDirLists;
static idHashIndex				fsDirListsHash;
static int						fsDirListsSkipped;	// opens not made in this load

// the directory part of an OS path, separators as backslashes, and its leaf. False: no directory part
static bool FS_DirListSplit( const char* osPath, idStr& dir, const char*& leaf )
{
	const char* cut = NULL;
	for( const char* c = osPath; *c != '\0'; c++ )
	{
		if( *c == '\\' || *c == '/' )
		{
			cut = c;
		}
	}
	if( cut == NULL || cut == osPath )
	{
		return false;
	}
	dir.Clear();
	dir.Append( osPath, ( int )( cut - osPath ) );
	dir.SlashesToBackSlashes();
	leaf = cut + 1;
	return true;
}

// a name the lists can answer for: plain ASCII, and nothing Windows rewrites or reads as something else than a file's name
static bool FS_DirListPlainName( const char* leaf )
{
	int length = 0;
	for( const unsigned char* c = ( const unsigned char* )leaf; *c != '\0'; c++, length++ )
	{
		if( *c < 32 || *c > 126 || *c == '*' || *c == '?' || *c == ':' || *c == '<' || *c == '>' || *c == '"' || *c == '|' )
		{
			return false;
		}
	}
	if( length == 0 || leaf[length - 1] == '.' || leaf[length - 1] == ' ' )
	{
		return false;
	}
	idStr stem = leaf;
	const int dot = stem.Find( '.' );
	if( dot >= 0 )
	{
		stem.CapLength( dot );
	}
	stem.StripTrailing( ' ' );
	return !FS_IsWindowsReservedName( stem );
}

static void FS_DirListAddName( fsDirList_t* list, const char* name )
{
	const int key = list->hash.GenerateKey( name, false );
	for( int i = list->hash.First( key ); i >= 0; i = list->hash.Next( i ) )
	{
		if( list->names[i].Icmp( name ) == 0 )
		{
			return;
		}
	}
	list->hash.Add( key, list->names.Append( name ) );
}

// a wide name as ASCII; false when it holds anything else
static bool FS_DirListNarrow( const wchar_t* wide, char* narrow, int size )
{
	int i = 0;
	for( ; wide[i] != 0; i++ )
	{
		if( wide[i] < 32 || wide[i] > 126 || i >= size - 1 )
		{
			return false;
		}
		narrow[i] = ( char )wide[i];
	}
	narrow[i] = '\0';
	return true;
}

// fsDirListsLock is held
static fsDirList_t* FS_DirListFind( const idStr& dir )
{
	const int key = fsDirListsHash.GenerateKey( dir.c_str(), false );
	for( int i = fsDirListsHash.First( key ); i >= 0; i = fsDirListsHash.Next( i ) )
	{
		if( fsDirLists[i]->dir.Cmp( dir ) == 0 )
		{
			return fsDirLists[i];
		}
	}

	fsDirList_t* list = new( TAG_IDFILE ) fsDirList_t;
	list->dir = dir;
	list->exact = false;
	list->names.SetGranularity( 256 );
	fsDirListsHash.Add( key, fsDirLists.Append( list ) );

	// through the conversion OpenOSFile uses, so that this is the directory an open of dir\name would look in
	wchar_t* pattern = MakeWindowsLongPathW( dir + "\\*" );
	if( pattern == NULL )
	{
		return list;
	}
	WIN32_FIND_DATAW data;
	HANDLE find = FindFirstFileExW( pattern, FindExInfoStandard, &data, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH );
	free( pattern );
	if( find == INVALID_HANDLE_VALUE )
	{
		const DWORD error = GetLastError();
		// no such directory: no file in it can be opened either
		list->exact = ( error == ERROR_PATH_NOT_FOUND || error == ERROR_FILE_NOT_FOUND || error == ERROR_NO_MORE_FILES );
		return list;
	}
	list->exact = true;
	for( ;; )
	{
		char name[MAX_OSPATH];
		char shortName[16];
		if( !FS_DirListNarrow( data.cFileName, name, sizeof( name ) ) || !FS_DirListNarrow( data.cAlternateFileName, shortName, sizeof( shortName ) ) )
		{
			list->exact = false;
			break;
		}
		FS_DirListAddName( list, name );
		if( shortName[0] != '\0' )
		{
			FS_DirListAddName( list, shortName );
		}
		if( FindNextFileW( find, &data ) == 0 )
		{
			list->exact = ( GetLastError() == ERROR_NO_MORE_FILES );
			break;
		}
	}
	FindClose( find );
	return list;
}

// false: the list of osPath's directory says that no such file is there
static bool FS_DirListMayHold( const char* osPath )
{
	if( !fsDirListsOn || fs_loadDirLists.GetInteger() == 0 )
	{
		return true;
	}
	idStr dir;
	const char* leaf;
	if( !FS_DirListSplit( osPath, dir, leaf ) || !FS_DirListPlainName( leaf ) )
	{
		return true;
	}
	idScopedCriticalSection lock( fsDirListsLock );
	if( !fsDirListsOn )
	{
		return true;
	}
	const fsDirList_t* list = FS_DirListFind( dir );
	if( !list->exact )
	{
		return true;
	}
	const int key = list->hash.GenerateKey( leaf, false );
	for( int i = list->hash.First( key ); i >= 0; i = list->hash.Next( i ) )
	{
		if( list->names[i].Icmp( leaf ) == 0 )
		{
			return true;
		}
	}
	fsDirListsSkipped++;
	return false;
}

// the engine has made or renamed a file: every list of its directory, however spelled, holds its name from now on
static void FS_DirListWritten( const char* osPath )
{
	if( !fsDirListsOn )
	{
		return;
	}
	idStr dir;
	const char* leaf;
	if( !FS_DirListSplit( osPath, dir, leaf ) )
	{
		return;
	}
	const bool plain = FS_DirListPlainName( leaf );
	idScopedCriticalSection lock( fsDirListsLock );
	// the key ignores case, FS_DirListFind's compare does not
	for( int i = fsDirListsHash.First( fsDirListsHash.GenerateKey( dir.c_str(), false ) ); i >= 0; i = fsDirListsHash.Next( i ) )
	{
		fsDirList_t* list = fsDirLists[i];
		if( list->exact && list->dir.Icmp( dir ) == 0 )
		{
			if( plain )
			{
				FS_DirListAddName( list, leaf );
			}
			else
			{
				list->exact = false;
			}
		}
	}
}

static void FS_DirListsEnd( bool print )
{
	idScopedCriticalSection lock( fsDirListsLock );
	if( print && fsDirListsOn && fsDirLists.Num() > 0 )
	{
		int names = 0;
		int inexact = 0;
		for( int i = 0; i < fsDirLists.Num(); i++ )
		{
			names += fsDirLists[i]->names.Num();
			inexact += fsDirLists[i]->exact ? 0 : 1;
		}
		common->Printf( "level load: %d directories listed (%d names, %d not usable), %d opens of missing files saved\n", fsDirLists.Num(), names, inexact, fsDirListsSkipped );
	}
	fsDirListsOn = false;
	fsDirLists.DeleteContents( true );
	fsDirListsHash.Free();
	fsDirListsSkipped = 0;
}

static void FS_DirListsBegin()
{
	FS_DirListsEnd( false );
	idScopedCriticalSection lock( fsDirListsLock );
	fsDirListsOn = true;
}
#else
static bool FS_DirListMayHold( const char* osPath )
{
	return true;
}
static void FS_DirListWritten( const char* osPath ) {}
static void FS_DirListsEnd( bool print ) {}
static void FS_DirListsBegin() {}
#endif

/*
================
idFileSystemLocal::OpenOSFile
================
*/
idFileHandle idFileSystemLocal::OpenOSFile( const char* fileName, fsMode_t mode )
{
	idFileHandle fp;

	// RB begin
#if defined(_WIN32)
	DWORD dwAccess = 0;
	DWORD dwShare = 0;
	DWORD dwCreate = 0;
	DWORD dwFlags = 0;

	if( mode == FS_WRITE )
	{
		dwAccess = GENERIC_READ | GENERIC_WRITE;
		dwShare = FILE_SHARE_READ;
		dwCreate = CREATE_ALWAYS;
		dwFlags = FILE_ATTRIBUTE_NORMAL;
	}
	else if( mode == FS_READ )
	{
		dwAccess = GENERIC_READ;
		dwShare = FILE_SHARE_READ;
		dwCreate = OPEN_EXISTING;
		dwFlags = FILE_ATTRIBUTE_NORMAL;
	}
	else if( mode == FS_APPEND )
	{
		dwAccess = GENERIC_READ | GENERIC_WRITE;
		dwShare = FILE_SHARE_READ;
		dwCreate = OPEN_ALWAYS;
		dwFlags = FILE_ATTRIBUTE_NORMAL;
	}

	// RB: support paths longer than 260 characters
	wchar_t* wPath = MakeWindowsLongPathW( fileName );
	if( !wPath )
	{
		common->FatalError( "Failed to convert path to wide string: '%s'", fileName );
		return NULL;
	}

	fp = CreateFileW( wPath, dwAccess, dwShare, NULL, dwCreate, dwFlags, NULL );
	free( wPath );
	if( fp == INVALID_HANDLE_VALUE )
	{
		return NULL;
	}
	if( mode != FS_READ )
	{
		FS_DirListWritten( fileName );
	}
#else

#ifndef __MWERKS__
#ifndef WIN32
	// some systems will let you fopen a directory
	struct stat buf;
	if( stat( fileName, &buf ) != -1 && !S_ISREG( buf.st_mode ) )
	{
		return NULL;
	}
#endif
#endif

	if( mode == FS_WRITE )
	{
		fp = fopen( fileName, "wb" );
	}
	else if( mode == FS_READ )
	{
		fp = fopen( fileName, "rb" );
	}
	else if( mode == FS_APPEND )
	{
		fp = fopen( fileName, "ab" );
	}

	if( !fp )//&& fs_caseSensitiveOS.GetBool() )
	{
		// RB: really any proper OS other than Windows should have a case sensitive filesystem
		idStr fpath, entry;
		idStrList list;

		fpath = fileName;
		fpath.StripFilename();
		fpath.StripTrailing( PATHSEPARATOR_CHAR );
		if( ListOSFiles( fpath, NULL, list ) == -1 )
		{
			return NULL;
		}

		for( int i = 0; i < list.Num(); i++ )
		{
			entry = fpath + PATHSEPARATOR_CHAR + list[i];
			if( !entry.Icmp( fileName ) )
			{
				if( mode == FS_WRITE )
				{
					fp = fopen( entry, "wb" );
				}
				else if( mode == FS_READ )
				{
					fp = fopen( entry, "rb" );
				}
				else if( mode == FS_APPEND )
				{
					fp = fopen( entry, "ab" );
				}

				if( fp )
				{
					if( fs_debug.GetInteger() )
					{
						common->Printf( "idFileSystemLocal::OpenFileRead: changed %s to %s\n", fileName, entry.c_str() );
					}
					break;
				}
				else
				{
					// not supposed to happen if ListOSFiles is doing it's job correctly
					common->Warning( "idFileSystemLocal::OpenFileRead: fs_caseSensitiveOS 1 could not open %s", entry.c_str() );
				}
			}
		}
	}

#endif
	// RB end

	return fp;
}

/*
================
idFileSystemLocal::CloseOSFile
================
*/
void idFileSystemLocal::CloseOSFile( idFileHandle o )
{
	// RB begin
#if defined(_WIN32)
	::CloseHandle( o );
#else
	fclose( o );
#endif
	// RB end
}

/*
================
idFileSystemLocal::DirectFileLength
================
*/
int idFileSystemLocal::DirectFileLength( idFileHandle o )
{
	// RB begin
#if defined(_WIN32)
	return GetFileSize( o, NULL );
#else
	int		pos;
	int		end;

	pos = ftell( o );
	fseek( o, 0, SEEK_END );
	end = ftell( o );
	fseek( o, pos, SEEK_SET );

	return end;
#endif
	// RB end
}

/*
============
idFileSystemLocal::CreateOSPath

Creates any directories needed to store the given filename
============
*/
void idFileSystemLocal::CreateOSPath( const char* OSPath )
{
	char*	ofs;

	// make absolutely sure that it can't back up the path
	// FIXME: what about c: ?
	if( strstr( OSPath, ".." ) || strstr( OSPath, "::" ) )
	{
#ifdef _DEBUG
		common->DPrintf( "refusing to create relative path \"%s\"\n", OSPath );
#endif
		return;
	}

	idStrStatic< MAX_OSPATH > path( OSPath );

	// RB begin
#if defined(_WIN32)
	path.SlashesToBackSlashes();
#endif
	// RB end

	for( ofs = &path[ 1 ]; *ofs ; ofs++ )
	{
		if( *ofs == PATHSEPARATOR_CHAR )
		{
			// create the directory
			*ofs = 0;
			Sys_Mkdir( path );
			*ofs = PATHSEPARATOR_CHAR;
		}
	}
}

/*
=================
idFileSystemLocal::EnableBackgroundCache
=================
*/
void idFileSystemLocal::EnableBackgroundCache( bool enable )
{
	if( !fs_enableBackgroundCaching.GetBool() )
	{
		return;
	}
}

/*
=================
idFileSystemLocal::BeginLevelLoad
=================
*/
void idFileSystemLocal::BeginLevelLoad( const char* name, char* _blockBuffer, int _blockBufferSize )
{
	if( name == NULL || *name == '\0' )
	{
		return;
	}

	resourceBufferPtr = ( byte* )_blockBuffer;
	resourceBufferAvailable = _blockBufferSize;
	resourceBufferSize = _blockBufferSize;

	manifestName = name;
	FS_DirListsBegin();

	fileManifest.Clear();
	preloadList.Clear();

	EnableBackgroundCache( false );

	ReOpenCacheFiles();
	manifestName.StripPath();

	if( UsingResourceFiles() )
	{
		AddResourceFile( va( "%s.resources", manifestName.c_str() ) );
	}

}

/*
=================
idFileSystemLocal::UnloadResourceContainer

=================
*/
void idFileSystemLocal::UnloadResourceContainer( const char* name )
{
	if( name == NULL || *name == '\0' )
	{
		return;
	}
	RemoveResourceFile( va( "%s.resources", name ) );
}

/*
=================
idFileSystemLocal::UnloadMapResources
=================
*/
void idFileSystemLocal::UnloadMapResources( const char* name )
{
	if( name == NULL || *name == '\0' || idStr::Icmp( "_startup", name ) == 0 )
	{
		return;
	}

	// RB: don't
	/*
	if( resourceFiles.Num() > 0 )
	{
		RemoveMapResourceFile( va( "%s.resources", name ) );
	}
	*/
	// RB end
}

/*
=================
idFileSystemLocal::AbortLevelLoad
=================
*/
void idFileSystemLocal::AbortLevelLoad()
{
	FS_DirListsEnd( false );
}

/*
=================
idFileSystemLocal::EndLevelLoad

=================
*/
void idFileSystemLocal::EndLevelLoad()
{
	FS_DirListsEnd( true );
	Prefetch_EndLoad();
	if( fs_buildResources.GetBool() )
	{
		int saveCopyFiles = fs_copyfiles.GetInteger();
		fs_copyfiles.SetInteger( 0 );

		idStr manifestFileName = manifestName;
		manifestFileName.StripPath();
		manifestFileName.SetFileExtension( "manifest" );
		manifestFileName.Insert( "maps/", 0 );
		idFile* outFile = fileSystem->OpenFileWrite( manifestFileName );
		if( outFile != NULL )
		{
			int num = fileManifest.Num();
			outFile->WriteBig( num );
			for( int i = 0; i < num; i++ )
			{
				outFile->WriteString( fileManifest[ i ] );
			}
			delete outFile;
		}

		idStrStatic< MAX_OSPATH > preloadName = manifestName;
		preloadName.Insert( "maps/", 0 );
		preloadName += ".preload";
		idFile* fileOut = fileSystem->OpenFileWrite( preloadName, "fs_savepath" );
		preloadList.WriteManifestToFile( fileOut );
		delete fileOut;

		fs_copyfiles.SetInteger( saveCopyFiles );
	}

	EnableBackgroundCache( true );

	resourceBufferPtr = NULL;
	resourceBufferAvailable = 0;
	resourceBufferSize = 0;

}

// RB begin
bool idFileSystemLocal::InProductionMode()
{
	//return fs_resourceLoadPriority.GetBool() && ( resourceFiles.Num() > 0 ) || ( com_productionMode.GetInteger() != 0 );

	return ( com_productionMode.GetInteger() != 0 );
}
// RB end

bool FileExistsInAllManifests( const char* filename, idList< idFileManifest >& manifests )
{
	for( int i = 0; i < manifests.Num(); i++ )
	{
		if( strstr( manifests[ i ].GetManifestName(), "_startup" ) != NULL )
		{
			continue;
		}
		if( strstr( manifests[ i ].GetManifestName(), "_pc" ) != NULL )
		{
			continue;
		}
		if( manifests[ i ].FindFile( filename ) == -1 )
		{
			return false;
		}
	}
	return true;
}

bool FileExistsInAllPreloadManifests( const char* filename, idList< idPreloadManifest >& manifests )
{
	for( int i = 0; i < manifests.Num(); i++ )
	{
		if( strstr( manifests[ i ].GetManifestName(), "_startup" ) != NULL )
		{
			continue;
		}
		if( manifests[ i ].FindResource( filename ) == -1 )
		{
			return false;
		}
	}
	return true;
}

void RemoveFileFromAllManifests( const char* filename, idList< idFileManifest >& manifests )
{
	for( int i = 0; i < manifests.Num(); i++ )
	{
		if( strstr( manifests[ i ].GetManifestName(), "_startup" ) != NULL )
		{
			continue;
		}
		if( strstr( manifests[ i ].GetManifestName(), "_pc" ) != NULL )
		{
			continue;
		}
		manifests[ i ].RemoveAll( filename );
	}
}


/*
================
idFileSystemLocal::AddPerPlatformResources
================
*/
void idFileSystemLocal::AddRenderProgs( idStrList& files )
{
	idStrList work;

	// grab all the renderprogs
	idStr path = RelativePathToOSPath( "renderprogs/cgb", "fs_savepath" );
	ListOSFiles( path, "*.cgb", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		files.Append( idStr( "renderprogs/cgb/" ) + work[i] );
	}

	path = RelativePathToOSPath( "renderprogs/hlsl", "fs_savepath" );
	ListOSFiles( path, "*.v360", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		files.Append( idStr( "renderprogs/hlsl/" ) + work[i] );
	}
	ListOSFiles( path, "*.p360", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		files.Append( idStr( "renderprogs/hlsl/" ) + work[i] );
	}

	path = RelativePathToOSPath( "renderprogs/gl", "fs_savepath" );
	ListOSFiles( path, "*.*", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		files.Append( idStr( "renderprogs/gl/" ) + work[i] );
	}

}

/*
================
idFileSystemLocal::AddSoundResources
================
*/
void idFileSystemLocal::AddFonts( idStrList& files )
{
	// temp fix for getting idaudio files in
	idFileList* fl = ListFilesTree( "generated/images/newfonts", "*.bimage", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		files.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "newfonts", "*.dat", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		files.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );
}


const char* excludeExtensions[] =
{
	".idxma", ".idmsf", ".idwav", ".xma", ".msf", ".wav", ".resource"
};
const int numExcludeExtensions = sizeof( excludeExtensions ) / sizeof( excludeExtensions[ 0 ] );

bool IsExcludedFile( const idStr& resName )
{
	for( int k = 0; k < numExcludeExtensions; k++ )
	{
		if( resName.Find( excludeExtensions[ k ], false ) >= 0 )
		{
			return true;
		}
	}
	return false;
}

/*
================
idFileSystemLocal::IsBinaryModel
================
*/
bool idFileSystemLocal::IsBinaryModel( const idStr& resName ) const
{
	idStrStatic< 32 > ext;
	resName.ExtractFileExtension( ext );
	if( ( ext.Icmp( "base" ) == 0 ) || ( ext.Icmp( "blwo" ) == 0 ) || ( ext.Icmp( "bflt" ) == 0 ) || ( ext.Icmp( "bma" ) == 0 ) )
	{
		return true;
	}
	return false;
}

/*
================
idFileSystemLocal::IsSoundSample
================
*/
bool idFileSystemLocal::IsSoundSample( const idStr& resName ) const
{
	idStrStatic< 32 > ext;
	resName.ExtractFileExtension( ext );
	if( ( ext.Icmp( "idxma" ) == 0 ) || ( ext.Icmp( "idwav" ) == 0 ) || ( ext.Icmp( "idmsf" ) == 0 ) || ( ext.Icmp( "xma" ) == 0 ) || ( ext.Icmp( "wav" ) == 0 ) || ( ext.Icmp( "msf" ) == 0 ) || ( ext.Icmp( "msadpcm" ) == 0 ) )
	{
		return true;
	}
	return false;
}


void idFileSystemLocal::BuildOrderedStartupContainer()
{
	idStrList orderedFiles( 1024 );

	idFileList* fl = ListFilesTree( "materials", "*.mtr", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "renderprogs", "*.v360", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "renderprogs", "*.p360", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "renderprogs", "*.cgb", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "renderprogs/gl", "*.*", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "skins", "*.skin", true );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "sound", "*.sndshd", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "def", "*.def", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "fx", "*.fx", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "particles", "*.prt", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	fl = ListFilesTree( "af", "*.af", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );
	fl = ListFilesTree( "newpdas", "*.pda", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	orderedFiles.Append( "script/doom_main.script" );
	orderedFiles.Append( "script/doom_defs.script" );
	orderedFiles.Append( "script/doom_defs.script" );
	orderedFiles.Append( "script/doom_events.script" );
	orderedFiles.Append( "script/doom_util.script" );
	orderedFiles.Append( "script/weapon_base.script" );
	orderedFiles.Append( "script/ai_base.script" );
	orderedFiles.Append( "script/weapon_fists.script" );
	orderedFiles.Append( "script/weapon_pistol.script" );
	orderedFiles.Append( "script/weapon_shotgun.script" );
	orderedFiles.Append( "script/weapon_machinegun.script" );
	orderedFiles.Append( "script/weapon_chaingun.script" );
	orderedFiles.Append( "script/weapon_handgrenade.script" );
	orderedFiles.Append( "script/weapon_plasmagun.script" );
	orderedFiles.Append( "script/weapon_rocketlauncher.script" );
	orderedFiles.Append( "script/weapon_bfg.script" );
	orderedFiles.Append( "script/weapon_soulcube.script" );
	orderedFiles.Append( "script/weapon_chainsaw.script" );
	orderedFiles.Append( "script/weapon_flashlight.script" );
	orderedFiles.Append( "script/weapon_pda.script" );
	orderedFiles.Append( "script/ai_monster_base.script" );
	orderedFiles.Append( "script/ai_monster_zombie_base.script" );
	orderedFiles.Append( "script/ai_monster_demon_archvile.script" );
	orderedFiles.Append( "script/ai_monster_demon_cherub.script" );
	orderedFiles.Append( "script/ai_monster_demon_hellknight.script" );
	orderedFiles.Append( "script/ai_monster_demon_imp.script" );
	orderedFiles.Append( "script/ai_monster_demon_maggot.script" );
	orderedFiles.Append( "script/ai_monster_demon_mancubus.script" );
	orderedFiles.Append( "script/ai_monster_demon_pinky.script" );
	orderedFiles.Append( "script/ai_monster_demon_revenant.script" );
	orderedFiles.Append( "script/ai_monster_demon_trite.script" );
	orderedFiles.Append( "script/ai_monster_demon_wraith.script" );
	orderedFiles.Append( "script/ai_monster_flying_lostsoul.script" );
	orderedFiles.Append( "script/ai_monster_flying_cacodemon.script" );
	orderedFiles.Append( "script/ai_monster_zombie.script" );
	orderedFiles.Append( "script/ai_monster_zombie_morgue.script" );
	orderedFiles.Append( "script/ai_monster_zombie_sawyer.script" );
	orderedFiles.Append( "script/ai_monster_zombie_bernie.script" );
	orderedFiles.Append( "script/ai_monster_zombie_commando_cgun.script" );
	orderedFiles.Append( "script/ai_monster_zombie_commando_tentacle.script" );
	orderedFiles.Append( "script/ai_monster_zombie_security_pistol.script" );
	orderedFiles.Append( "script/ai_monster_turret.script" );
	orderedFiles.Append( "script/ai_monster_boss_vagary.script" );
	orderedFiles.Append( "script/ai_monster_boss_cyberdemon.script" );
	orderedFiles.Append( "script/ai_monster_boss_guardian.script" );
	orderedFiles.Append( "script/ai_monster_boss_guardian_seeker.script" );
	orderedFiles.Append( "script/ai_monster_boss_sabaoth.script" );
	orderedFiles.Append( "script/ai_character.script" );
	orderedFiles.Append( "script/ai_character_prone.script" );
	orderedFiles.Append( "script/ai_character_sentry.script" );
	orderedFiles.Append( "script/ai_player.script" );
	orderedFiles.Append( "script/ai_alphalabs2_scientist1.script" );
	orderedFiles.Append( "script/ai_cinematic_le.script" );
	orderedFiles.Append( "script/map_admin1.script" );
	orderedFiles.Append( "script/map_alphalabs1.script" );
	orderedFiles.Append( "script/map_alphalabs2.script" );
	orderedFiles.Append( "script/map_alphalabs3.script" );
	orderedFiles.Append( "script/map_alphalabs3_crane.script" );
	orderedFiles.Append( "script/map_alphalabs4.script" );
	orderedFiles.Append( "script/map_caves.script" );
	orderedFiles.Append( "script/map_caves2.script" );
	orderedFiles.Append( "script/map_comm1.script" );
	orderedFiles.Append( "script/map_commoutside_lift.script" );
	orderedFiles.Append( "script/map_commoutside.script" );
	orderedFiles.Append( "script/map_cpu.script" );
	orderedFiles.Append( "script/map_cpuboss.script" );
	orderedFiles.Append( "script/map_delta1.script" );
	orderedFiles.Append( "script/map_delta2a.script" );
	orderedFiles.Append( "script/map_delta2b.script" );
	orderedFiles.Append( "script/map_delta3.script" );
	orderedFiles.Append( "script/map_delta5.script" );
	orderedFiles.Append( "script/map_enpro.script" );
	orderedFiles.Append( "script/map_hell1.script" );
	orderedFiles.Append( "script/map_hellhole.script" );
	orderedFiles.Append( "script/map_recycling1.script" );
	orderedFiles.Append( "script/map_recycling2.script" );
	orderedFiles.Append( "script/map_site3.script" );
	orderedFiles.Append( "script/map_marscity1.script" );
	orderedFiles.Append( "script/map_marscity2.script" );
	orderedFiles.Append( "script/map_mc_underground.script" );
	orderedFiles.Append( "script/map_monorail.script" );
	orderedFiles.Append( "script/d3xp_events.script" );
	orderedFiles.Append( "script/weapon_bloodstone_passive.script" );
	orderedFiles.Append( "script/weapon_bloodstone_active1.script" );
	orderedFiles.Append( "script/weapon_bloodstone_active2.script" );
	orderedFiles.Append( "script/weapon_bloodstone_active3.script" );
	orderedFiles.Append( "script/weapon_shotgun_double.script" );
	orderedFiles.Append( "script/weapon_grabber.script" );
	orderedFiles.Append( "script/ai_monster_hunter_helltime.script" );
	orderedFiles.Append( "script/ai_monster_hunter_berserk.script" );
	orderedFiles.Append( "script/ai_monster_hunter_invul.script" );
	orderedFiles.Append( "script/ai_monster_boss_maledict.script" );
	orderedFiles.Append( "script/ai_monster_demon_vulgar.script" );
	orderedFiles.Append( "script/ai_monster_demon_d3xp_bruiser.script" );
	orderedFiles.Append( "script/ai_monster_dummy_target.script" );
	orderedFiles.Append( "script/ai_monster_dummy.script" );
	orderedFiles.Append( "script/ai_monster_demon_sentry.script" );
	orderedFiles.Append( "script/ai_monster_demon_trite_jump.script" );
	orderedFiles.Append( "script/ai_monster_turret_ancient.script" );
	orderedFiles.Append( "script/ai_monster_flying_forgotten.script" );
	orderedFiles.Append( "script/ai_character_erebus3.script" );
	orderedFiles.Append( "script/d3xp_airlock.script" );
	orderedFiles.Append( "script/d3xp_bloodstone.script" );
	orderedFiles.Append( "script/map_erebus1.script" );
	orderedFiles.Append( "script/map_erebus2_helltime.script" );
	orderedFiles.Append( "script/map_erebus2.script" );
	orderedFiles.Append( "script/map_erebus3.script" );
	orderedFiles.Append( "script/map_erebus4.script" );
	orderedFiles.Append( "script/map_erebus5.script" );
	orderedFiles.Append( "script/map_erebus5_cloud.script" );
	orderedFiles.Append( "script/map_erebus6.script" );
	orderedFiles.Append( "script/map_erebus6_berzerk.script" );
	orderedFiles.Append( "script/map_phobos1.script" );
	orderedFiles.Append( "script/map_phobos2.script" );
	orderedFiles.Append( "script/map_phobos2_invul.script" );
	orderedFiles.Append( "script/map_phobos3.script" );
	orderedFiles.Append( "script/map_phobos4.script" );
	orderedFiles.Append( "script/map_deltax.script" );
	orderedFiles.Append( "script/map_hell.script" );
	orderedFiles.Append( "script/map_maledict.script" );
	orderedFiles.Append( "script/d3le-ai_monster_boss_guardian2.script" );
	orderedFiles.Append( "script/ai_follower.script" );
	orderedFiles.Append( "generated/swf/shell.bswf" );
	fl = ListFilesTree( "newfonts", "*.dat", false );
	for( int i = 0; i < fl->GetList().Num(); i++ )
	{
		orderedFiles.AddUnique( fl->GetList()[i] );
	}
	FreeFileList( fl );

	idResourceContainer::WriteResourceFile( "_ordered.resources", orderedFiles, false );
}

/*
================
idFileSystemLocal::WriteResourcePacks
================
*/
void idFileSystemLocal::WriteResourcePacks()
{
	idStrList filesNotCommonToAllMaps( 16384 );		// files that are not shared by all maps, used to trim the common list
	idStrList filesCommonToAllMaps( 16384 );		// files that are shared by all maps, will include startup files, renderprogs etc..
	idPreloadManifest commonPreloads;				// preload entries that exist in all map preload files

	idStr path = RelativePathToOSPath( "maps/", "fs_savepath" );

	idStrList manifestFiles;
	ListOSFiles( path, ".manifest", manifestFiles );
	idStrList preloadFiles;
	ListOSFiles( path, ".preload", preloadFiles );

	idList< idFileManifest > manifests;				// list of all manifest files
	// load all file manifests
	for( int i = 0; i < manifestFiles.Num(); i++ )
	{
		idStr path = "maps/";
		path += manifestFiles[ i ];
		idFileManifest manifest;
		if( manifest.LoadManifest( path ) )
		{
			//manifest.Print();
			manifest.RemoveAll( va( "strings/%s", ID_LANG_ENGLISH ) );	// remove all .lang files
			manifest.RemoveAll( va( "strings/%s", ID_LANG_FRENCH ) );
			manifest.RemoveAll( va( "strings/%s", ID_LANG_ITALIAN ) );
			manifest.RemoveAll( va( "strings/%s", ID_LANG_GERMAN ) );
			manifest.RemoveAll( va( "strings/%s", ID_LANG_SPANISH ) );
			manifest.RemoveAll( va( "strings/%s", ID_LANG_JAPANESE ) );
			manifests.Append( manifest );
		}
	}

	idList< idPreloadManifest > preloadManifests;	// list of all preload manifest files
	// load all preload manifests
	for( int i = 0; i < preloadFiles.Num(); i++ )
	{
		idStr path = "maps/";
		path += preloadFiles[ i ];
		if( path.Find( "_startup", false ) >= 0 )
		{
			continue;
		}
		idPreloadManifest preload;
		if( preload.LoadManifest( path ) )
		{
			preloadManifests.Append( preload );
			//preload.Print();
		}
	}

	// build common list of files
	for( int i = 0; i < manifests.Num(); i++ )
	{
		idFileManifest& manifest = manifests[ i ];
		for( int j = 0; j < manifest.NumFiles(); j++ )
		{
			idStr name = manifest.GetFileNameByIndex( j );
			if( name.CheckExtension( ".cfg" ) || ( name.Find( ".lang", false ) >= 0 ) )
			{
				continue;
			}
			if( FileExistsInAllManifests( name, manifests ) )
			{
				filesCommonToAllMaps.AddUnique( name );
			}
			else
			{
				filesNotCommonToAllMaps.AddUnique( name );
			}
		}
	}
	// common list of preload reosurces, image, sample or models
	for( int i = 0; i < preloadManifests.Num(); i++ )
	{
		idPreloadManifest& preload = preloadManifests[ i ];
		for( int j = 0; j < preload.NumResources(); j++ )
		{
			idStr name = preload.GetResourceNameByIndex( j );
			if( FileExistsInAllPreloadManifests( name, preloadManifests ) )
			{
				commonPreloads.Add( preload.GetPreloadByIndex( j ) );
				idLib::Printf( "Common preload added %s\n", name.c_str() );
			}
			else
			{
				idLib::Printf( "preload missed %s\n", name.c_str() );
			}
		}
	}

	AddRenderProgs( filesCommonToAllMaps );
	AddFonts( filesCommonToAllMaps );

	idStrList work;

	// remove all common files from each map manifest
	for( int i = 0; i < manifests.Num(); i++ )
	{
		if( ( strstr( manifests[ i ].GetManifestName(), "_startup" ) != NULL ) || ( strstr( manifests[ i ].GetManifestName(), "_pc" ) != NULL ) )
		{
			continue;
		}
		//idLib::Printf( "%04d referenced files for %s\n", manifests[ i ].GetReferencedFileCount(), manifests[ i ].GetManifestName() );

		for( int j = 0; j < filesCommonToAllMaps.Num(); j++ )
		{
			manifests[ i ].RemoveAll( filesCommonToAllMaps[ j ] );
		}
		//idLib::Printf( "%04d referenced files for %s\n", manifests[ i ].GetReferencedFileCount(), manifests[ i ].GetManifestName() );
	}

	idStrList commonImages( 2048 );
	idStrList commonModels( 2048 );
	idStrList commonAnims( 2048 );
	idStrList commonCollision( 2048 );
	idStrList soundFiles( 2048 );		// don't write these per map so we fit on disc

	for( int i = 0; i < manifests.Num(); i++ )
	{
		idStr resourceFileName = manifests[ i ].GetManifestName();
		if( resourceFileName.Find( "_startup.manifest", false ) >= 0 )
		{
			// add all the startup manifest files to the common list
			for( int j = 0; j < manifests[ i ].NumFiles(); j++ )
			{
				idStr check = manifests[i].GetFileNameByIndex( j );
				if( check.CheckExtension( ".cfg" ) == false )
				{
					filesCommonToAllMaps.AddUnique( check.c_str() );
				}
			}
			continue;
		}

		idStaticList< idStr, 16384 > mapFiles;		// map files from the manifest, these are static for easy debugging
		idStaticList< idStr, 16384 > mapFilesTwo;	// accumulates non bimage, bmodel and sample files
		commonImages.Clear();	// collect images and models separately so they can be added in linear preload order
		commonModels.Clear();
		commonAnims.Clear();
		commonCollision.Clear();

		manifests[ i ].PopulateList( mapFiles );

		for( int j = 0; j < mapFiles.Num(); j++ )
		{
			idStr& resName = mapFiles[ j ];
			if( resName.Find( ".bimage", false ) >= 0 )
			{
				commonImages.AddUnique( resName );
				continue;
			}
			if( IsBinaryModel( resName ) )
			{
				commonModels.AddUnique( resName );
				continue;
			}
			if( IsSoundSample( resName ) )
			{
				soundFiles.AddUnique( resName );
				continue;
			}
			if( resName.Find( ".bik", false ) >= 0 )
			{
				// don't add bik files
				continue;
			}
			if( resName.Find( ".bmd5anim", false ) >= 0 )
			{
				commonAnims.AddUnique( resName );
				continue;
			}
			if( resName.Find( ".bcmodel", false ) >= 0 )
			{
				commonCollision.AddUnique( resName );
				continue;
			}
			if( resName.Find( ".lang", false ) >= 0 )
			{
				continue;
			}
			mapFilesTwo.AddUnique( resName );
		}

		for( int j = 0; j < commonImages.Num(); j++ )
		{
			mapFilesTwo.AddUnique( commonImages[ j ] );
		}
		for( int j = 0; j < commonModels.Num(); j++ )
		{
			mapFilesTwo.AddUnique( commonModels[ j ] );
		}
		for( int j = 0; j < commonAnims.Num(); j++ )
		{
			mapFilesTwo.AddUnique( commonAnims[ j ] );
		}
		for( int j = 0; j < commonCollision.Num(); j++ )
		{
			mapFilesTwo.AddUnique( commonCollision[ j ] );
		}
		// write map resources
		idStrList mapFilesToWrite;
		for( int j = 0; j < mapFilesTwo.Num(); j++ )
		{
			mapFilesToWrite.Append( mapFilesTwo[ j ] );
		}
		idResourceContainer::WriteResourceFile( resourceFileName, mapFilesToWrite, false );
	}

	// add  the new manifests just written
	path = RelativePathToOSPath( "maps", "fs_savepath" );
	ListOSFiles( path, "*.preload", work );
	for( int i = 0; i < work.Num(); i++ )
	{
		filesCommonToAllMaps.Append( idStr( "maps/" ) + work[ i ] );
	}

	filesCommonToAllMaps.Append( "_common.preload" );

	// write out common models, images and sounds to separate containers
	//idStrList commonSounds( 2048 );
	commonImages.Clear();
	commonModels.Clear();

	idStrList commonFiles;
	for( int i = 0; i < filesCommonToAllMaps.Num(); i++ )
	{
		idStr& resName = filesCommonToAllMaps[ i ];
		if( resName.Find( ".bimage", false ) >= 0 )
		{
			commonImages.AddUnique( resName );
			continue;
		}
		if( IsBinaryModel( resName ) )
		{
			commonModels.AddUnique( resName );
			continue;
		}
		if( IsSoundSample( resName ) )
		{
			soundFiles.AddUnique( resName );
			continue;
		}
		if( resName.Find( ".bik", false ) >= 0 )
		{
			// no bik files in the .resource
			continue;
		}
		if( resName.Find( ".lang", false ) >= 0 )
		{
			// no bik files in the .resource
			continue;
		}
		commonFiles.AddUnique( resName );
	}

	for( int j = 0; j < commonImages.Num(); j++ )
	{
		commonFiles.AddUnique( commonImages[ j ] );
	}
	for( int j = 0; j < commonModels.Num(); j++ )
	{
		commonFiles.AddUnique( commonModels[ j ] );
	}

	//idResourceContainer::WriteResourceFile( "_common_images", commonImages );
	//idResourceContainer::WriteResourceFile( "_common_models", commonModels );

	commonPreloads.WriteManifest( "_common.preload" );
	idResourceContainer::WriteResourceFile( "_common", commonFiles, false );


	idList< idStrList > soundOutputFiles;
	soundOutputFiles.SetNum( 16 );

	struct soundVOInfo_t
	{
		const char* filename;
		const char* voqualifier;
		idStrList* samples;
	};
	const soundVOInfo_t soundFileInfo[] =
	{
		{ "fr", "sound/vo/french/", &soundOutputFiles[ 0 ] },
		{ "it", "sound/vo/italian/", &soundOutputFiles[ 1 ] },
		{ "gr", "sound/vo/german/", &soundOutputFiles[ 2 ] },
		{ "sp", "sound/vo/spanish/", &soundOutputFiles[ 3 ] },
		{ "jp", "sound/vo/japanese/", &soundOutputFiles[ 4 ] },
		{ "en", "sound/vo/", &soundOutputFiles[ 5 ] }	// english last so the other langs are culled first
	};
	const int numSoundFiles = sizeof( soundFileInfo ) / sizeof( soundVOInfo_t );

	for( int k = soundFiles.Num() - 1; k > 0; k-- )
	{
		for( int l = 0; l < numSoundFiles; l++ )
		{
			if( soundFiles[ k ].Find( soundFileInfo[ l ].voqualifier, false ) >= 0 )
			{
				soundFileInfo[ l ].samples->AddUnique( soundFiles[ k ] );
				soundFiles.RemoveIndex( k );
			}
		}
	}

	for( int k = 0; k < numSoundFiles; k++ )
	{
		idStrList& sampleList = *soundFileInfo[ k ].samples;

		// write pc
		idResourceContainer::WriteResourceFile( va( "_sound_pc_%s", soundFileInfo[ k ].filename ), sampleList, false );
		for( int l = 0; l < sampleList.Num(); l++ )
		{
			sampleList[ l ].Replace( ".idwav", ".idxma" );
		}
	}

	idResourceContainer::WriteResourceFile( "_sound_pc", soundFiles, false );
	for( int k = 0; k < soundFiles.Num(); k++ )
	{
		soundFiles[ k ].Replace( ".idwav", ".idxma" );
	}

	for( int k = 0; k < soundFiles.Num(); k++ )
	{
		soundFiles[ k ].Replace( ".idxma", ".idmsf" );
	}

	BuildOrderedStartupContainer();

	ClearResourcePacks();
}


/*
=================
idFileSystemLocal::CopyFile

Copy a fully specified file from one place to another`
=================
*/
void idFileSystemLocal::CopyFile( const char* fromOSPath, const char* toOSPath )
{
	if( idStr::Icmp( fromOSPath, toOSPath ) == 0 )
	{
		// same file can happen during build games
		return;
	}

	idFile* src = OpenExplicitFileRead( fromOSPath );
	if( src == NULL )
	{
		idLib::Warning( "Could not open %s for read", fromOSPath );
		return;
	}

	CopyFile( src, toOSPath );
	delete src;

	if( strstr( fromOSPath, ".wav" ) != NULL )
	{
		idStrStatic< MAX_OSPATH > newFromPath = fromOSPath;
		idStrStatic< MAX_OSPATH > newToPath = toOSPath;

		idLib::Printf( "Copying console samples for %s\n", newFromPath.c_str() );
		newFromPath.SetFileExtension( "xma" );
		newToPath.SetFileExtension( "xma" );
		src = OpenExplicitFileRead( newFromPath );
		if( src == NULL )
		{
			idLib::Warning( "Could not open %s for read", newFromPath.c_str() );
		}
		else
		{
			CopyFile( src, newToPath );
			delete src;
			src = NULL;
		}

		newFromPath.SetFileExtension( "msf" );
		newToPath.SetFileExtension( "msf" );
		src = OpenExplicitFileRead( newFromPath );
		if( src == NULL )
		{
			idLib::Warning( "Could not open %s for read", newFromPath.c_str() );
		}
		else
		{
			CopyFile( src, newToPath );
			delete src;
		}

		newFromPath.BackSlashesToSlashes();
		newFromPath.ToLower();
		if( newFromPath.Find( "/vo/", false ) >= 0 )
		{
			for( int i = 0; i < Sys_NumLangs(); i++ )
			{
				const char* lang = Sys_Lang( i );
				if( idStr::Icmp( lang, ID_LANG_ENGLISH ) == 0 )
				{
					continue;
				}
				newFromPath = fromOSPath;
				newToPath = toOSPath;
				newFromPath.BackSlashesToSlashes();
				newFromPath.ToLower();
				newToPath.BackSlashesToSlashes();
				newToPath.ToLower();
				newFromPath.Replace( "/vo/", va( "/vo/%s/", lang ) );
				newToPath.Replace( "/vo/", va( "/vo/%s/", lang ) );

				src = OpenExplicitFileRead( newFromPath );
				if( src == NULL )
				{
					idLib::Warning( "LOCALIZATION PROBLEM: Could not open %s for read", newFromPath.c_str() );
				}
				else
				{
					CopyFile( src, newToPath );
					delete src;
					src = NULL;
				}

				newFromPath.SetFileExtension( "xma" );
				newToPath.SetFileExtension( "xma" );
				src = OpenExplicitFileRead( newFromPath );
				if( src == NULL )
				{
					idLib::Warning( "LOCALIZATION PROBLEM: Could not open %s for read", newFromPath.c_str() );
				}
				else
				{
					CopyFile( src, newToPath );
					delete src;
					src = NULL;
				}

				newFromPath.SetFileExtension( "msf" );
				newToPath.SetFileExtension( "msf" );
				src = OpenExplicitFileRead( newFromPath );
				if( src == NULL )
				{
					idLib::Warning( "LOCALIZATION PROBLEM: Could not open %s for read", newFromPath.c_str() );
				}
				else
				{
					CopyFile( src, newToPath );
					delete src;
				}

			}
		}
	}
}

/*
=================
idFileSystemLocal::CopyFile
=================
*/
void idFileSystemLocal::CopyFile( idFile* src, const char* toOSPath )
{
	idFile* dst = OpenExplicitFileWrite( toOSPath );
	if( dst == NULL )
	{
		idLib::Warning( "Could not open %s for write", toOSPath );
		return;
	}

	common->Printf( "copy %s to %s\n", src->GetName(), toOSPath );

	int len = src->Length();
	int copied = 0;
	while( copied < len )
	{
		byte buffer[4096];
		int read = src->Read( buffer, Min( 4096, len - copied ) );
		if( read <= 0 )
		{
			idLib::Warning( "Copy failed during read" );
			break;
		}
		int written = dst->Write( buffer, read );
		if( written < read )
		{
			idLib::Warning( "Copy failed during write" );
			break;
		}
		copied += written;
	}

	delete dst;
}

/*
====================
idFileSystemLocal::ReplaceSeparators

Fix things up differently for win/unix/mac
====================
*/
void idFileSystemLocal::ReplaceSeparators( idStr& path, char sep )
{
	char* s;

	for( s = &path[ 0 ]; *s ; s++ )
	{
		if( *s == '/' || *s == '\\' )
		{
			*s = sep;
		}
	}
}

/*
========================
IsOSPath
========================
*/
static bool IsOSPath( const char* path )
{
	assert( path );

	if( idStr::Icmpn( path, "mtp:", 4 ) == 0 )
	{
		return true;
	}


	if( idStr::Length( path ) >= 2 )
	{
		if( path[ 1 ] == ':' )
		{
			if( ( path[ 0 ] > 64 && path[ 0 ] < 91 ) || ( path[ 0 ] > 96 && path[ 0 ] < 123 ) )
			{
				// already an OS path starting with a drive.
				return true;
			}
		}
		if( path[ 0 ] == '\\' || path[ 0 ] == '/' )
		{
			// a root path
			return true;
		}
	}
	return false;
}

/*
========================
idFileSystemLocal::BuildOSPath
========================
*/
const char* idFileSystemLocal::BuildOSPath( const char* base, const char* relativePath )
{
	// handle case of this already being an OS path
	if( IsOSPath( relativePath ) )
	{
		return relativePath;
	}

	return BuildOSPath( base, gameFolder, relativePath );
}

/*
===================
idFileSystemLocal::BuildOSPath
===================
*/
const char* idFileSystemLocal::BuildOSPath( const char* base, const char* game, const char* relativePath )
{
	// One buffer per thread. The save-game thread builds paths ( idSaveGameThread::Enumerate and the rest ) while the
	// main and game threads open files, and a caller's idStr( const char* ) measures the string and then copies it:
	// with one buffer for all threads another thread rewrote it in between, and the longer path overran the copy's
	// allocation. The pointer still lasts only until the calling thread's next call, as it always did
	static thread_local char OSPath[MAX_STRING_CHARS];
	idStr newPath;

	// handle case of this already being an OS path
	if( IsOSPath( relativePath ) )
	{
		return relativePath;
	}

	idStr strBase = base;
	strBase.StripTrailing( '/' );
	strBase.StripTrailing( '\\' );
	sprintf( newPath, "%s/%s/%s", strBase.c_str(), game, relativePath );
	ReplaceSeparators( newPath );
	idStr::Copynz( OSPath, newPath, sizeof( OSPath ) );
	return OSPath;
}

/*
================
idFileSystemLocal::OSPathToRelativePath

takes a full OS path, as might be found in data from a media creation
program, and converts it to a relativePath by stripping off directories

Returns false if the osPath tree doesn't match any of the existing
search paths.

================
*/
const char* idFileSystemLocal::OSPathToRelativePath( const char* OSPath )
{
	if( ( OSPath[0] != '/' ) && ( OSPath[0] != '\\' ) && ( idStr::FindChar( OSPath, ':' ) < 0 ) )
	{
		// No colon and it doesn't start with a slash... it must already be a relative path
		return OSPath;
	}
	// RB: bumped from 32 to 128
	idStaticList< idStrStatic< 128 >, 5 > basePaths;
	basePaths.Append( "base" );
	basePaths.Append( "d3xp" );
	basePaths.Append( "d3le" );
	if( fs_game.GetString()[0] != 0 )
	{
		basePaths.Append( fs_game.GetString() );
	}
	if( fs_game_base.GetString()[0] != 0 )
	{
		basePaths.Append( fs_game_base.GetString() );
	}
	//puncho start - MP-A5 (K40): a mod's game dir maps back only as the component right after fs_basepath or
	// fs_savepath, since a mod may be named like any folder further down a path
	for( int i = 0; i < 2 && layerNames.Num() > 1; i++ )
	{
		idStr root = ( i == 0 ) ? fs_basepath.GetString() : fs_savepath.GetString();
		root.BackSlashesToSlashes();
		root.StripTrailing( '/' );
		idStr osPath = OSPath;
		osPath.BackSlashesToSlashes();
		if( root.IsEmpty() || osPath.Length() <= root.Length() || osPath.Icmpn( root, root.Length() ) != 0 || osPath[ root.Length() ] != '/' )
		{
			continue;
		}
		const char* component = OSPath + root.Length() + 1;
		for( int layer = 1; layer < layerNames.Num(); layer++ )
		{
			const int length = layerNames[layer].Length();
			if( basePaths.FindIndex( layerNames[layer].c_str() ) < 0 && layerNames[layer].Icmpn( component, length ) == 0 && ( component[length] == '/' || component[length] == '\\' ) )
			{
				return component + length + 1;
			}
		}
	}
	//puncho end
	idStaticList<int, MAX_OSPATH> slashes;
	for( const char* s = OSPath; *s != 0; s++ )
	{
		if( *s == '/' || *s == '\\' )
		{
			slashes.Append( s - OSPath );
		}
	}
	for( int n = 0; n < slashes.Num() - 1; n++ )
	{
		const char* start = OSPath + slashes[n] + 1;
		const char* end = OSPath + slashes[n + 1];
		int componentLength = end - start;
		if( componentLength == 0 )
		{
			continue;
		}
		for( int i = 0; i < basePaths.Num(); i++ )
		{
			if( componentLength != basePaths[i].Length() )
			{
				continue;
			}
			if( basePaths[i].Icmpn( start, componentLength ) == 0 )
			{
				// There are some files like:
				// W:\d3xp\base\...
				// But we can't search backwards because there are others like:
				// W:\doom3\base\models\mapobjects\base\...
				// So instead we check for 2 base paths next to each other and take the 2nd in that case
				if( n < slashes.Num() - 2 )
				{
					const char* start2 = OSPath + slashes[n + 1] + 1;
					const char* end2 = OSPath + slashes[n + 2];
					int componentLength2 = end2 - start2;
					if( componentLength2 > 0 )
					{
						for( int j = 0; j < basePaths.Num(); j++ )
						{
							if( componentLength2 != basePaths[j].Length() )
							{
								continue;
							}
							if( basePaths[j].Icmpn( start2, basePaths[j].Length() ) == 0 )
							{
								return end2 + 1;
							}
						}
					}
				}
				return end + 1;
			}
		}
	}
	idLib::Warning( "OSPathToRelativePath failed on %s", OSPath );
	return OSPath;
}

/*
=====================
idFileSystemLocal::RelativePathToOSPath

Returns a fully qualified path that can be used with stdio libraries
=====================
*/
const char* idFileSystemLocal::RelativePathToOSPath( const char* relativePath, const char* basePath )
{
	const char* path = cvarSystem->GetCVarString( basePath );
	if( !path[0] )
	{
		path = fs_savepath.GetString();
	}
	return BuildOSPath( path, gameFolder, relativePath );
}

/*
=================
idFileSystemLocal::RemoveFile
=================
*/
void idFileSystemLocal::RemoveFile( const char* relativePath )
{
	idStr OSPath;
	bool removed = false;		// TRACK J ( WP-J12c ), review fix F2

	if( fs_basepath.GetString()[0] )
	{
		OSPath = BuildOSPath( fs_basepath.GetString(), gameFolder, relativePath );

		// RB begin
#if defined(_WIN32)
		wchar_t* wPath = MakeWindowsLongPathW( OSPath );
		if( wPath )
		{
			removed |= ( DeleteFileW( wPath ) != 0 );
			free( wPath );
		}
#else
		removed |= ( remove( OSPath ) == 0 );
#endif
		// RB end
	}

	OSPath = BuildOSPath( fs_savepath.GetString(), gameFolder, relativePath );

	// RB begin
#if defined(_WIN32)
	wchar_t* wPath = MakeWindowsLongPathW( OSPath );
	if( wPath )
	{
		removed |= ( DeleteFileW( wPath ) != 0 );
		free( wPath );
	}
#else
	removed |= ( remove( OSPath ) == 0 );
#endif
	// RB end

	//puncho start - P1-M2: the write layer's loose set still holds the removed path
	// TRACK J ( WP-J12c ), review fix F2: only when a file was removed ( a normal map's pack removes its side file, which
	// mostly does not exist )
	if( removed && layerNames.Num() > 1 )
	{
		ClearLayerSets();
	}
	//puncho end
}

/*
========================
idFileSystemLocal::RemoveDir
========================
*/
bool idFileSystemLocal::RemoveDir( const char* relativePath )
{
	bool success = true;
	if( fs_savepath.GetString()[0] )
	{
		success &= Sys_Rmdir( BuildOSPath( fs_savepath.GetString(), relativePath ) );
	}
	success &= Sys_Rmdir( BuildOSPath( fs_basepath.GetString(), relativePath ) );
	return success;
}

/*
============
idFileSystemLocal::ReadFile

Filename are relative to the search path
a null buffer will just return the file length and time without loading
timestamp can be NULL if not required
============
*/
int idFileSystemLocal::ReadFile( const char* relativePath, void** buffer, ID_TIME_T* timestamp )
{
	idFile* 	f;
	byte* 		buf;
	int			len;
	bool		isConfig;

	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
		return 0;
	}

	if( relativePath == NULL || !relativePath[0] )
	{
		common->FatalError( "idFileSystemLocal::ReadFile with empty name\n" );
		return 0;
	}

	if( timestamp )
	{
		*timestamp = FILE_NOT_FOUND_TIMESTAMP;
	}

	if( buffer )
	{
		*buffer = NULL;
	}

	buf = NULL;	// quiet compiler warning

	// if this is a .cfg file and we are playing back a journal, read
	// it from the journal file
	if( strstr( relativePath, ".cfg" ) == relativePath + strlen( relativePath ) - 4 )
	{
		isConfig = true;
		if( eventLoop && eventLoop->JournalLevel() == 2 )
		{
			int		r;

			loadCount++;
			loadStack++;

			common->DPrintf( "Loading %s from journal file.\n", relativePath );
			len = 0;
			r = eventLoop->com_journalDataFile->Read( &len, sizeof( len ) );
			if( r != sizeof( len ) )
			{
				*buffer = NULL;
				return -1;
			}
			buf = ( byte* )Mem_ClearedAlloc( len + 1, TAG_IDFILE );
			*buffer = buf;
			r = eventLoop->com_journalDataFile->Read( buf, len );
			if( r != len )
			{
				common->FatalError( "Read from journalDataFile failed" );
			}

			// guarantee that it will have a trailing 0 for string operations
			buf[len] = 0;

			return len;
		}
	}
	else
	{
		isConfig = false;
	}

	// look for it in the filesystem or pack files
	f = OpenFileRead( relativePath, ( buffer != NULL ) );
	if( f == NULL )
	{
		// RB: moved here
		if( buffer == NULL && timestamp != NULL && UsingResourceFiles() )
		{
			idResourceCacheEntry rc;	// was static: ReadFile runs on several threads, and a hit writes rc
			int size = 0;
			if( GetResourceCacheEntry( relativePath, rc ) )
			{
				*timestamp = 0;
				size = rc.length;
			}
			return size;
		}
		// RB end

		if( buffer )
		{
			*buffer = NULL;
		}

		return -1;
	}
	len = f->Length();

	if( timestamp )
	{
		*timestamp = f->Timestamp();
	}

	if( !buffer )
	{
		CloseFile( f );
		return len;
	}

	loadCount++;
	loadStack++;

	buf = ( byte* )Mem_ClearedAlloc( len + 1, TAG_IDFILE );
	*buffer = buf;

	f->Read( buf, len );

	// guarantee that it will have a trailing 0 for string operations
	buf[len] = 0;
	CloseFile( f );

	// if we are journalling and it is a config file, write it to the journal file
	if( isConfig && eventLoop && eventLoop->JournalLevel() == 1 )
	{
		common->DPrintf( "Writing %s to journal file.\n", relativePath );
		eventLoop->com_journalDataFile->Write( &len, sizeof( len ) );
		eventLoop->com_journalDataFile->Write( buf, len );
		eventLoop->com_journalDataFile->Flush();
	}

	return len;
}

/*
=============
idFileSystemLocal::FreeFile
=============
*/
void idFileSystemLocal::FreeFile( void* buffer )
{
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}
	if( !buffer )
	{
		common->FatalError( "idFileSystemLocal::FreeFile( NULL )" );
	}
	loadStack--;

	Mem_Free( buffer );
}

/*
============
idFileSystemLocal::WriteFile

Filenames are relative to the search path
============
*/
int idFileSystemLocal::WriteFile( const char* relativePath, const void* buffer, int size, const char* basePath )
{
	idFile* f;

	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	if( !relativePath || !buffer )
	{
		common->FatalError( "idFileSystemLocal::WriteFile: NULL parameter" );
	}

	f = idFileSystemLocal::OpenFileWrite( relativePath, basePath );
	if( !f )
	{
		common->Printf( "Failed to open %s\n", relativePath );
		return -1;
	}

	size = f->Write( buffer, size );

	CloseFile( f );

	return size;
}

/*
========================
idFileSystemLocal::RenameFile
========================
*/
bool idFileSystemLocal::RenameFile( const char* relativePath, const char* newName, const char* basePath )
{
	const char* path = cvarSystem->GetCVarString( basePath );
	if( !path[0] )
	{
		path = fs_savepath.GetString();
	}

	idStr oldOSPath = BuildOSPath( path, gameFolder, relativePath );
	idStr newOSPath = BuildOSPath( path, gameFolder, newName );

	// RB begin
#if defined(_WIN32)
	// this gives atomic-delete-on-rename, like POSIX rename()
	// There is a MoveFileTransacted() on vista and above, not sure if that means there
	// is a race condition inside MoveFileEx...
	// TRACK J ( WP-J12c ), review fix F4: the wide call on the long-path forms, as OpenOSFile and RemoveFile use, so a UTF-8
	// or longer than MAX_PATH path renames too. Untested: owed to the Windows computer. This legacy rename fails while any
	// process holds the target open ( on NTFS whatever that handle shares, fix check 1 ), so on Windows a normal map's
	// pack in place degrades to its side file for the session while another process reads its base
	wchar_t* wOldPath = MakeWindowsLongPathW( oldOSPath );
	wchar_t* wNewPath = MakeWindowsLongPathW( newOSPath );
	const bool success = ( wOldPath != NULL ) && ( wNewPath != NULL ) && ( MoveFileExW( wOldPath, wNewPath, MOVEFILE_REPLACE_EXISTING ) != 0 );
	const int err = success ? 0 : ( int )GetLastError();
	free( wOldPath );
	free( wNewPath );

	if( !success )
	{
		idLib::Warning( "RenameFile( %s, %s ) error %i", oldOSPath.c_str(), newOSPath.c_str(), err );
	}
	else
	{
		FS_DirListWritten( newOSPath );
	}
#else
	const bool success = ( rename( oldOSPath.c_str(), newOSPath.c_str() ) == 0 );

	if( !success )
	{
		const int err = errno;
		idLib::Warning( "rename( %s, %s ) error %s", oldOSPath.c_str(), newOSPath.c_str(), strerror( err ) );
	}
#endif
	// RB end

	if( success && layerNames.Num() > 1 )	//puncho - MP-A5 (K21): the write target now holds the new name
	{
		AddLayerPath( writeLayer, newName );
	}

	return success;
}

/*
===============
idFileSystemLocal::AddUnique
===============
*/
int idFileSystemLocal::AddUnique( const char* name, idStrList& list, idHashIndex& hashIndex ) const
{
	int i, hashKey;

	hashKey = hashIndex.GenerateKey( name );
	for( i = hashIndex.First( hashKey ); i >= 0; i = hashIndex.Next( i ) )
	{
		if( list[i].Icmp( name ) == 0 )
		{
			return i;
		}
	}
	i = list.Append( name );
	hashIndex.Add( hashKey, i );
	return i;
}

/*
===============
idFileSystemLocal::GetExtensionList
===============
*/
void idFileSystemLocal::GetExtensionList( const char* extension, idStrList& extensionList ) const
{
	int s, e, l;

	l = idStr::Length( extension );
	s = 0;
	while( 1 )
	{
		e = idStr::FindChar( extension, '|', s, l );
		if( e != -1 )
		{
			extensionList.Append( idStr( extension, s, e ) );
			s = e + 1;
		}
		else
		{
			extensionList.Append( idStr( extension, s, l ) );
			break;
		}
	}
}

/*
===============
idFileSystemLocal::GetFileList

Does not clear the list first so this can be used to progressively build a file list.
When 'sort' is true only the new files added to the list are sorted.
===============
*/
int idFileSystemLocal::GetFileList( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir )
{
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	if( !extensions.Num() )
	{
		return 0;
	}

	if( !relativePath )
	{
		return 0;
	}

	//puncho start - MP-A5 (K21a): layer by layer, top down; inside a layer .resources, then .pk4, then loose files
	for( int layer = layerNames.Num() - 1; layer >= 0; layer-- )
	{
		GetLayerFileList( relativePath, extensions, list, hashIndex, fullRelativePath, allowSubdirsForResourcePaks, gamedir, layer );
	}

	return list.Num();
}

/*
===============
idFileSystemLocal::GetLayerFileList

One layer's part of GetFileList
===============
*/
void idFileSystemLocal::GetLayerFileList( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool fullRelativePath, bool allowSubdirsForResourcePaks, const char* gamedir, int layer )
{
	//puncho end
	int pathLength = strlen( relativePath );
	if( pathLength )
	{
		pathLength++;	// for the trailing '/'
	}

	idStrStatic< MAX_OSPATH > strippedName;
	if( UsingResourceFiles() )
	{
		for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
		{
			const searchpath_t& searchpath = fileSystemLocal.searchPaths[sp];
			if( searchpath.layer != layer )	//puncho - MP-A5 (K21a)
			{
				continue;
			}
			int idx = searchpath.resourceFiles.Num() - 1;
			while( idx >= 0 )
			{
				for( int i = 0; i < searchpath.resourceFiles[ idx ]->cacheTable.Num(); i++ )
				{
					idResourceCacheEntry& rt = searchpath.resourceFiles[ idx ]->cacheTable[ i ];
					// if the name is not long anough to at least contain the path

					if( rt.filename.Length() <= pathLength )
					{
						continue;
					}

					// check for a path match without the trailing '/'
					if( pathLength && idStr::Icmpn( rt.filename, relativePath, pathLength - 1 ) != 0 )
					{
						continue;
					}

					// ensure we have a path, and not just a filename containing the path
					if( rt.filename[ pathLength ] == '\0' || ( pathLength && rt.filename[pathLength - 1] != '/' ) )
					{
						continue;
					}

					// make sure the file is not in a subdirectory
					int j = pathLength;

					// RB: expose this to an option for exportModelsToTrenchBroom
					// so it doesn't break loading of sounds
					if( !allowSubdirsForResourcePaks )
					{
						for( ; rt.filename[j + 1] != '\0'; j++ )
						{
							if( rt.filename[ j ] == '/' )
							{
								break;
							}
						}
						if( rt.filename[ j + 1 ] )
						{
							continue;
						}
					}

					// check for extension match
					for( j = 0; j < extensions.Num(); j++ )
					{
						if( rt.filename.Length() >= extensions[j].Length() && extensions[j].Icmp( rt.filename.c_str() +   rt.filename.Length() - extensions[j].Length() ) == 0 )
						{
							break;
						}
					}
					if( j >= extensions.Num() )
					{
						continue;
					}

					// unique the match
					if( fullRelativePath )
					{
						idStr work = relativePath;
						work += "/";
						work += rt.filename.c_str() + pathLength;
						work.StripTrailing( '/' );
						AddUnique( work, list, hashIndex );
					}
					else
					{
						idStr work = rt.filename.c_str() + pathLength;
						work.StripTrailing( '/' );
						AddUnique( work, list, hashIndex );
					}
				}
				idx--;
			}
		}
	}

	// RB: .pk4 file support
	if( UsingZipFiles() )
	{
		for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
		{
			const searchpath_t& searchpath = fileSystemLocal.searchPaths[sp];
			if( searchpath.layer != layer )	//puncho - MP-A5 (K21a)
			{
				continue;
			}
			int idx = searchpath.zipFiles.Num() - 1;
			while( idx >= 0 )
			{
				for( int i = 0; i < searchpath.zipFiles[ idx ]->cacheTable.Num(); i++ )
				{
					idZipCacheEntry& rt = searchpath.zipFiles[ idx ]->cacheTable[ i ];
					// if the name is not long anough to at least contain the path

					if( rt.filename.Length() <= pathLength )
					{
						continue;
					}

					// check for a path match without the trailing '/'
					if( pathLength && idStr::Icmpn( rt.filename, relativePath, pathLength - 1 ) != 0 )
					{
						continue;
					}

					// ensure we have a path, and not just a filename containing the path
					if( rt.filename[ pathLength ] == '\0' || ( pathLength && rt.filename[pathLength - 1] != '/' ) )
					{
						continue;
					}

					// make sure the file is not in a subdirectory
					int j = pathLength;

					// RB: expose this to an option for exportModelsToTrenchBroom
					// so it doesn't break loading of sounds
					if( !allowSubdirsForResourcePaks )
					{
						for( ; rt.filename[j + 1] != '\0'; j++ )
						{
							if( rt.filename[ j ] == '/' )
							{
								break;
							}
						}
						if( rt.filename[ j + 1 ] )
						{
							continue;
						}
					}

					// check for extension match
					for( j = 0; j < extensions.Num(); j++ )
					{
						if( rt.filename.Length() >= extensions[j].Length() && extensions[j].Icmp( rt.filename.c_str() +   rt.filename.Length() - extensions[j].Length() ) == 0 )
						{
							break;
						}
					}
					if( j >= extensions.Num() )
					{
						continue;
					}

					// unique the match
					if( fullRelativePath )
					{
						idStr work = relativePath;
						work += "/";
						work += rt.filename.c_str() + pathLength;
						work.StripTrailing( '/' );
						AddUnique( work, list, hashIndex );
					}
					else
					{
						idStr work = rt.filename.c_str() + pathLength;
						work.StripTrailing( '/' );
						AddUnique( work, list, hashIndex );
					}
				}
				idx--;
			}
		}
	}
	// RB end

	// search through the path, one element at a time, adding to list
	for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		if( searchPaths[sp].layer != layer )	//puncho - MP-A5 (K21a)
		{
			continue;
		}
		if( gamedir != NULL && gamedir[0] != 0 )
		{
			if( searchPaths[sp].gamedir != gamedir )
			{
				continue;
			}
		}

		idStr netpath = BuildOSPath( searchPaths[sp].path, searchPaths[sp].gamedir, relativePath );

		for( int i = 0; i < extensions.Num(); i++ )
		{

			// scan for files in the filesystem
			idStrList sysFiles;
			ListOSFiles( netpath, extensions[i], sysFiles );

			// if we are searching for directories, remove . and ..
			if( extensions[i][0] == '/' && extensions[i][1] == 0 )
			{
				sysFiles.Remove( "." );
				sysFiles.Remove( ".." );
			}

			for( int j = 0; j < sysFiles.Num(); j++ )
			{
				// unique the match
				if( fullRelativePath )
				{
					idStr work = relativePath;
					work += "/";
					work += sysFiles[j];
					AddUnique( work, list, hashIndex );
				}
				else
				{
					AddUnique( sysFiles[j], list, hashIndex );
				}
			}
		}
	}
}

/*
===============
idFileSystemLocal::ListFiles
===============
*/
idFileList* idFileSystemLocal::ListFiles( const char* relativePath, const char* extension, bool sort, bool fullRelativePath, const char* gamedir )
{
	idHashIndex hashIndex( 4096, 4096 );
	idStrList extensionList;

	idFileList* fileList = new( TAG_IDFILE ) idFileList;
	fileList->basePath = relativePath;

	GetExtensionList( extension, extensionList );

	GetFileList( relativePath, extensionList, fileList->list, hashIndex, fullRelativePath, false, gamedir );

	if( sort )
	{
		fileList->list.SortWithTemplate( idSort_PathStr() );
	}

	return fileList;
}

/*
===============
idFileSystemLocal::GetFileListTree
===============
*/
int idFileSystemLocal::GetFileListTree( const char* relativePath, const idStrList& extensions, idStrList& list, idHashIndex& hashIndex, bool allowSubdirsForResourcePaks, const char* gamedir )
{
	int i;
	idStrList slash, folders( 128 );
	idHashIndex folderHashIndex( 1024, 128 );

	// recurse through the subdirectories
	slash.Append( "/" );
	GetFileList( relativePath, slash, folders, folderHashIndex, true, allowSubdirsForResourcePaks, gamedir );
	for( i = 0; i < folders.Num(); i++ )
	{
		if( folders[i][0] == '.' )
		{
			continue;
		}
		if( folders[i].Icmp( relativePath ) == 0 )
		{
			continue;
		}
		GetFileListTree( folders[i], extensions, list, hashIndex, allowSubdirsForResourcePaks, gamedir );
	}

	// list files in the current directory
	GetFileList( relativePath, extensions, list, hashIndex, true, allowSubdirsForResourcePaks, gamedir );

	return list.Num();
}

/*
===============
idFileSystemLocal::ListFilesTree
===============
*/
idFileList* idFileSystemLocal::ListFilesTree( const char* relativePath, const char* extension, bool sort,  bool allowSubdirsForResourcePaks, const char* gamedir )
{
	idHashIndex hashIndex( 4096, 4096 );
	idStrList extensionList;

	idFileList* fileList = new( TAG_IDFILE ) idFileList();
	fileList->basePath = relativePath;
	fileList->list.SetGranularity( 4096 );

	GetExtensionList( extension, extensionList );

	GetFileListTree( relativePath, extensionList, fileList->list, hashIndex, allowSubdirsForResourcePaks, gamedir );

	if( sort )
	{
		fileList->list.SortWithTemplate( idSort_PathStr() );
	}

	return fileList;
}

/*
===============
idFileSystemLocal::FreeFileList
===============
*/
void idFileSystemLocal::FreeFileList( idFileList* fileList )
{
	delete fileList;
}

/*
===============
idFileSystemLocal::ListOSFiles

 call to the OS for a listing of files in an OS directory
===============
*/
int	idFileSystemLocal::ListOSFiles( const char* directory, const char* extension, idStrList& list )
{
	if( !extension )
	{
		extension = "";
	}

	return Sys_ListFiles( directory, extension, list );
}

/*
================
idFileSystemLocal::Dir_f
================
*/
void idFileSystemLocal::Dir_f( const idCmdArgs& args )
{
	idStr		relativePath;
	idStr		extension;
	idFileList* fileList;
	int			i;

	if( args.Argc() < 2 || args.Argc() > 3 )
	{
		common->Printf( "usage: dir <directory> [extension]\n" );
		return;
	}

	if( args.Argc() == 2 )
	{
		relativePath = args.Argv( 1 );
		extension = "";
	}
	else
	{
		relativePath = args.Argv( 1 );
		extension = args.Argv( 2 );
		if( extension[0] != '.' )
		{
			common->Warning( "extension should have a leading dot" );
		}
	}
	relativePath.BackSlashesToSlashes();
	relativePath.StripTrailing( '/' );

	common->Printf( "Listing of %s/*%s\n", relativePath.c_str(), extension.c_str() );
	common->Printf( "---------------\n" );

	fileList = fileSystemLocal.ListFiles( relativePath, extension );

	for( i = 0; i < fileList->GetNumFiles(); i++ )
	{
		common->Printf( "%s\n", fileList->GetFile( i ) );
	}
	common->Printf( "%d files\n", fileList->list.Num() );

	fileSystemLocal.FreeFileList( fileList );
}

/*
================
idFileSystemLocal::DirTree_f
================
*/
void idFileSystemLocal::DirTree_f( const idCmdArgs& args )
{
	idStr		relativePath;
	idStr		extension;
	idFileList* fileList;
	int			i;

	if( args.Argc() < 2 || args.Argc() > 3 )
	{
		common->Printf( "usage: dirtree <directory> [extension]\n" );
		return;
	}

	if( args.Argc() == 2 )
	{
		relativePath = args.Argv( 1 );
		extension = "";
	}
	else
	{
		relativePath = args.Argv( 1 );
		extension = args.Argv( 2 );
		if( extension[0] != '.' )
		{
			common->Warning( "extension should have a leading dot" );
		}
	}
	relativePath.BackSlashesToSlashes();
	relativePath.StripTrailing( '/' );

	common->Printf( "Listing of %s/*%s /s\n", relativePath.c_str(), extension.c_str() );
	common->Printf( "---------------\n" );

	fileList = fileSystemLocal.ListFilesTree( relativePath, extension );

	for( i = 0; i < fileList->GetNumFiles(); i++ )
	{
		common->Printf( "%s\n", fileList->GetFile( i ) );
	}
	common->Printf( "%d files\n", fileList->list.Num() );

	fileSystemLocal.FreeFileList( fileList );
}

/*
================
idFileSystemLocal::ClearResourcePacks
================
*/
void idFileSystemLocal::ClearResourcePacks()
{
}

/*
================
idFileSystemLocal::BuildGame_f
================
*/
void idFileSystemLocal::BuildGame_f( const idCmdArgs& args )
{
	fileSystemLocal.WriteResourcePacks();
}

/*
================
idFileSystemLocal::WriteResourceFile_f
================
*/
void idFileSystemLocal::WriteResourceFile_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: writeResourceFile <manifest file>\n" );
		return;
	}

	idStrList manifest;
	idResourceContainer::ReadManifestFile( args.Argv( 1 ), manifest );
	idResourceContainer::WriteResourceFile( args.Argv( 1 ), manifest, false );
}


/*
================
idFileSystemLocal::UpdateResourceFile_f
================
*/
void idFileSystemLocal::UpdateResourceFile_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 )
	{
		common->Printf( "Usage: updateResourceFile <resource file> <files>\n" );
		return;
	}

	idStr filename =  args.Argv( 1 );
	idStrList filesToAdd;
	for( int i = 2; i < args.Argc(); i++ )
	{
		filesToAdd.Append( args.Argv( i ) );
	}
	idResourceContainer::UpdateResourceFile( filename, filesToAdd );
}

/*
================
idFileSystemLocal::ExtractResourceFile_f
================
*/
void idFileSystemLocal::ExtractResourceFile_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 )
	{
		common->Printf( "Usage: extractResourceFile <resource file> <outpath> <copysound> <all>\n" );
		return;
	}

	idStr filename =  args.Argv( 1 );
	idStr outPath = args.Argv( 2 );
	bool copyWaves = false;
	bool allFileTypes = false;

	for( int i = 1; i < args.Argc(); i++ )
	{
		idStr option = args.Argv( i );
		option.StripLeading( '-' );

		if( option.Icmp( "copysound" ) == 0 )
		{
			copyWaves = true;
		}
		else if( option.Icmp( "all" ) == 0 )
		{
			allFileTypes = true;
		}
	}

	idResourceContainer::ExtractResourceFile( filename, outPath, copyWaves, allFileTypes );
}

/*
============
idFileSystemLocal::Path_f
============
*/
void idFileSystemLocal::Path_f( const idCmdArgs& args )
{
	common->Printf( "Current search path:\n" );
	for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		const searchpath_t& search = fileSystemLocal.searchPaths[sp];

		common->Printf( "%s/%s (layer %d)\n", search.path.c_str(), search.gamedir.c_str(), search.layer );	//puncho - MP-A5 (K40)

		int idx = search.zipFiles.Num() - 1;
		while( idx >= 0 )
		{
			common->Printf( "%s (%i files)\n", search.zipFiles[idx]->GetFileName(), search.zipFiles[idx]->GetNumFileResources() );
			idx--;
		}

		idx = search.resourceFiles.Num() - 1;
		while( idx >= 0 )
		{
			common->Printf( "%s/%s/%s (%i files)\n", search.path.c_str(), search.gamedir.c_str(), search.resourceFiles[idx]->GetFileName(), search.resourceFiles[idx]->GetNumFileResources() );
			idx--;
		}
	}
}

//puncho start - MP-A5 (K21, K43)
/*
============
idFileSystemLocal::AddLayerPath

One loose file of a layer, matched ignoring case as the containers' entries are
============
*/
void idFileSystemLocal::AddLayerPath( int layer, const char* relativePath )
{
	idStrList& paths = layerPaths[layer];
	idHashIndex& hash = layerPathHash[layer];
	const int key = hash.GenerateKey( relativePath, false );
	for( int i = hash.First( key ); i >= 0; i = hash.Next( i ) )
	{
		if( paths[i].Icmp( relativePath ) == 0 )
		{
			return;
		}
	}
	hash.Add( key, paths.Append( relativePath ) );
}

/*
============
idFileSystemLocal::ListLayerDir

Lists one directory of a layer, in each of its search paths, once; later queries into it are hash probes
============
*/
void idFileSystemLocal::ListLayerDir( int layer, const char* relativeDir )
{
	const int key = layerDirHash[layer].GenerateKey( relativeDir, true );
	for( int i = layerDirHash[layer].First( key ); i >= 0; i = layerDirHash[layer].Next( i ) )
	{
		if( layerDirs[layer][i].Cmp( relativeDir ) == 0 )
		{
			return;
		}
	}
	layerDirHash[layer].Add( key, layerDirs[layer].Append( relativeDir ) );

	idStrList files;
	for( int sp = 0; sp < searchPaths.Num(); sp++ )
	{
		if( searchPaths[sp].layer != layer )
		{
			continue;
		}
		idStr osPath = BuildOSPath( searchPaths[sp].path, searchPaths[sp].gamedir, relativeDir );
		osPath.StripTrailing( PATHSEPARATOR_CHAR );
		ListOSFiles( osPath, "", files );
		for( int i = 0; i < files.Num(); i++ )
		{
			AddLayerPath( layer, ( relativeDir[0] != '\0' ) ? va( "%s/%s", relativeDir, files[i].c_str() ) : files[i].c_str() );
		}
	}
}

/*
============
idFileSystemLocal::ListLayerFiles_r

Every loose file under one search path's game dir, as relative paths, for the shadow report
============
*/
void idFileSystemLocal::ListLayerFiles_r( const char* osPath, const char* relativePath, idStrList& list, idHashIndex& hashIndex )
{
	idStrList files;
	ListOSFiles( osPath, "", files );
	for( int i = 0; i < files.Num(); i++ )
	{
		AddUnique( ( relativePath[0] != '\0' ) ? va( "%s/%s", relativePath, files[i].c_str() ) : files[i].c_str(), list, hashIndex );
	}

	idStrList dirs;
	ListOSFiles( osPath, "/", dirs );
	for( int i = 0; i < dirs.Num(); i++ )
	{
		if( dirs[i] == "." || dirs[i] == ".." )
		{
			continue;
		}
		// copies, since va's ring of buffers turns over inside the recursion
		idStr subRelative = ( relativePath[0] != '\0' ) ? va( "%s/%s", relativePath, dirs[i].c_str() ) : dirs[i].c_str();
		idStr subPath = osPath;
		subPath += "/";
		subPath += dirs[i];
		ListLayerFiles_r( subPath, subRelative, list, hashIndex );
	}
}

/*
============
IsMergedLayerPath

Map patches (<map>_extra_ents.map or .json, K41) and script/mod_main.script (K42) apply from every layer
============
*/
static bool IsMergedLayerPath( const char* path )
{
	idStr name = path;
	name.StripFileExtension();
	return ( name.IStripTrailingOnce( "_extra_ents" ) || idStr::Icmp( path, "script/mod_main.script" ) == 0 );
}

/*
============
idFileSystemLocal::FindLayerShadows

Fills paths with every relative path that more than one layer holds, sorted, the shadowed ones first, and returns how
many at the end are merged rather than shadowed (IsMergedLayerPath); a merged path is listed even when one layer holds
it. pathLayers holds a bit per layer that holds each path. Only the layers above base are read, since a path two layers
hold is held by one of them, and the .pk4 and .resources containers, mounted rather than served, are left out.
============
*/
int idFileSystemLocal::FindLayerShadows( idStrList& paths, idList<int>& pathLayers )
{
	idStrList files;
	idHashIndex hashIndex( 4096, 4096 );
	for( int sp = 0; sp < searchPaths.Num(); sp++ )
	{
		const searchpath_t& search = searchPaths[sp];
		if( search.layer < 1 )
		{
			continue;
		}
		idStr osPath = BuildOSPath( search.path, search.gamedir, "" );
		osPath.StripTrailing( PATHSEPARATOR_CHAR );
		ListLayerFiles_r( osPath, "", files, hashIndex );
		for( int i = 0; i < search.zipFiles.Num(); i++ )
		{
			for( int j = 0; j < search.zipFiles[i]->cacheTable.Num(); j++ )
			{
				AddUnique( search.zipFiles[i]->cacheTable[j].filename, files, hashIndex );
			}
		}
		for( int i = 0; i < search.resourceFiles.Num(); i++ )
		{
			for( int j = 0; j < search.resourceFiles[i]->cacheTable.Num(); j++ )
			{
				AddUnique( search.resourceFiles[i]->cacheTable[j].filename, files, hashIndex );
			}
		}
	}
	files.SortWithTemplate( idSort_PathStr() );

	idStrList merged;
	idList<int> mergedLayers;
	idList<int> layers;
	paths.Clear();
	pathLayers.Clear();
	for( int i = 0; i < files.Num(); i++ )
	{
		idStr ext;
		files[i].ExtractFileExtension( ext );
		if( ext.Icmp( "pk4" ) == 0 || ext.Icmp( "resources" ) == 0 )
		{
			continue;
		}
		GetFileLayers( files[i], layers );
		int bits = 0;
		for( int j = 0; j < layers.Num(); j++ )
		{
			bits |= 1 << layers[j];
		}
		if( IsMergedLayerPath( files[i] ) )
		{
			merged.Append( files[i] );
			mergedLayers.Append( bits );
		}
		else if( layers.Num() > 1 )
		{
			paths.Append( files[i] );
			pathLayers.Append( bits );
		}
	}
	paths.Append( merged );
	pathLayers.Append( mergedLayers );
	return merged.Num();
}

/*
============
idFileSystemLocal::ListModConflicts_f

The shadow report: every relative path that more than one content layer holds, with the layer that serves it
first, then the map patches and mod scripts, which merge across the layers instead (K43). listDeclConflicts is the
per-decl view.

Limits of the layers, reported rather than solved (K24):
- a file of the same relative path in two layers shadows whole; this report lists every such shadow;
- an implicit decl created before its folder registers still wins over every layer's definition;
- when a reload of the winning file drops a decl, the decl defaults rather than restoring the loser.
============
*/
void idFileSystemLocal::ListModConflicts_f( const idCmdArgs& args )
{
	fileSystemLocal.ClearLayerSets();	//puncho - P1-M2: the report reads the layers as they are now
	idStrList paths;
	idList<int> pathLayers;
	const int numMerged = fileSystemLocal.FindLayerShadows( paths, pathLayers );
	const int numShadowed = paths.Num() - numMerged;

	common->Printf( "%d content layers:", fileSystemLocal.layerNames.Num() );
	for( int i = 0; i < fileSystemLocal.layerNames.Num(); i++ )
	{
		common->Printf( " %d %s%s", i, fileSystemLocal.layerNames[i].c_str(), ( i == fileSystemLocal.writeLayer ) ? " (write target)" : "" );
	}
	common->Printf( "\n%d paths shadowed whole (served by the first layer named, over the others):\n", numShadowed );
	for( int i = 0; i < paths.Num(); i++ )
	{
		if( i == numShadowed )
		{
			common->Printf( "%d paths merged across the layers (map patches apply from the layer that serves the map up; each mod_main.script compiles):\n", numMerged );
		}
		idStr line;
		for( int layer = fileSystemLocal.layerNames.Num() - 1; layer >= 0; layer-- )
		{
			if( pathLayers[i] & ( 1 << layer ) )
			{
				line += line.IsEmpty() ? "" : ", ";
				line += fileSystemLocal.layerNames[layer];
			}
		}
		common->Printf( "  %s: %s\n", paths[i].c_str(), line.c_str() );
	}
	if( numMerged > 0 )
	{
		common->Printf( "A map patch that changes lights, doors, movers or brush models needs the map recompiled and rebaked; one that\n"
						"changes only spawn keys needs neither, unless it brings in a monster whose use_aas size the map lacks (runAAS).\n" );
	}
	// P1-m3: the merge log is the loaded map's own, read through the game without a parse
#if defined( DMAP )
	const idMapFile* loadedMap = NULL;
#else
	const idMapFile* loadedMap = ( gameEdit != NULL ) ? gameEdit->MapGetLoadedFile() : NULL;
#endif
	if( loadedMap == NULL )
	{
		common->Printf( "No map is loaded, so there is no map merge to list.\n" );
	}
	else if( loadedMap->GetPatchLog().Num() > 0 )
	{
		const idStrList& mergeLog = loadedMap->GetPatchLog();
		common->Printf( "The merge of the loaded map, %s:\n", loadedMap->GetName() );
		for( int i = 0; i < mergeLog.Num(); i++ )
		{
			common->Printf( "  %s\n", mergeLog[i].c_str() );
		}
	}
	common->Printf( "Limits: a same-path file shadows whole; an implicit decl made before its folder registers wins over every layer;\n"
					"a reload that drops a winning decl defaults it rather than restoring the loser.\n" );
}
//puncho end

/*
============
idFileSystemLocal::TouchFile_f

The only purpose of this function is to allow game script files to copy
arbitrary files furing an "fs_copyfiles 1" run.
============
*/
void idFileSystemLocal::TouchFile_f( const idCmdArgs& args )
{
	idFile* f;

	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: touchFile <file>\n" );
		return;
	}

	f = fileSystemLocal.OpenFileRead( args.Argv( 1 ) );
	if( f )
	{
		fileSystemLocal.CloseFile( f );
	}
}

/*
============
idFileSystemLocal::TouchFileList_f

Takes a text file and touches every file in it, use one file per line.
============
*/
void idFileSystemLocal::TouchFileList_f( const idCmdArgs& args )
{

	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: touchFileList <filename>\n" );
		return;
	}

	const char* buffer = NULL;
	idParser src( LEXFL_NOFATALERRORS | LEXFL_NOSTRINGCONCAT | LEXFL_ALLOWMULTICHARLITERALS | LEXFL_ALLOWBACKSLASHSTRINGCONCAT );
	if( fileSystem->ReadFile( args.Argv( 1 ), ( void** )&buffer, NULL ) && buffer )
	{
		src.LoadMemory( buffer, strlen( buffer ), args.Argv( 1 ) );
		if( src.IsLoaded() )
		{
			idToken token;
			while( src.ReadToken( &token ) )
			{
				common->Printf( "%s\n", token.c_str() );
				const bool captureToImage = false;
				common->UpdateScreen( captureToImage );
				idFile* f = fileSystemLocal.OpenFileRead( token );
				if( f )
				{
					fileSystemLocal.CloseFile( f );
				}
			}
		}
	}

}

/*
============
idFileSystemLocal::GenerateResourceCRCs_f

Generates a CRC checksum file for each .resources file.
============
*/
void idFileSystemLocal::GenerateResourceCRCs_f( const idCmdArgs& args )
{
	idLib::Printf( "Generating CRCs for resource files...\n" );

	std::unique_ptr<idFileList> baseResourceFileList( fileSystem->ListFiles( ".", ".resources" ) );
	if( baseResourceFileList.get() != NULL )
	{
		CreateCRCsForResourceFileList( *baseResourceFileList );
	}

	std::unique_ptr<idFileList> mapResourceFileList( fileSystem->ListFilesTree( "maps", ".resources" ) );
	if( mapResourceFileList.get() != NULL )
	{
		CreateCRCsForResourceFileList( *mapResourceFileList );
	}

	idLib::Printf( "Done generating CRCs for resource files.\n" );
}

/*
================
idFileSystemLocal::CreateCRCsForResourceFileList
================
*/
void idFileSystemLocal::CreateCRCsForResourceFileList( const idFileList& list )
{
	for( int fileIndex = 0; fileIndex < list.GetNumFiles(); ++fileIndex )
	{
		idLib::Printf( " Processing %s.\n", list.GetFile( fileIndex ) );

		std::unique_ptr<idFile_Memory> currentFile( static_cast<idFile_Memory*>( fileSystem->OpenFileReadMemory( list.GetFile( fileIndex ) ) ) );

		if( currentFile.get() == NULL )
		{
			idLib::Printf( " Error reading %s.\n", list.GetFile( fileIndex ) );
			continue;
		}

		uint32 resourceMagic;
		currentFile->ReadBig( resourceMagic );

		if( resourceMagic != RESOURCE_FILE_MAGIC )
		{
			idLib::Printf( "Resource file magic number doesn't match, skipping %s.\n", list.GetFile( fileIndex ) );
			continue;
		}

		int tableOffset;
		currentFile->ReadBig( tableOffset );

		int tableLength;
		currentFile->ReadBig( tableLength );

		// Read in the table
		currentFile->Seek( tableOffset, FS_SEEK_SET );

		int numFileResources;
		currentFile->ReadBig( numFileResources );

		idList< idResourceCacheEntry > cacheEntries;
		cacheEntries.SetNum( numFileResources );

		for( int innerFileIndex = 0; innerFileIndex < numFileResources; ++innerFileIndex )
		{
			cacheEntries[innerFileIndex].Read( currentFile.get() );
		}

		// All tables read, now seek to each one and calculate the CRC.
		idTempArray< unsigned int > innerFileCRCs( numFileResources ); // DG: use int instead of long for 64bit compatibility
		for( int innerFileIndex = 0; innerFileIndex < numFileResources; ++innerFileIndex )
		{
			const char* innerFileDataBegin = currentFile->GetDataPtr() + cacheEntries[innerFileIndex].offset;

			innerFileCRCs[innerFileIndex] = CRC32_BlockChecksum( innerFileDataBegin, cacheEntries[innerFileIndex].length );
		}

		// Get the CRC for all the CRCs.
		const unsigned int totalCRC = CRC32_BlockChecksum( innerFileCRCs.Ptr(), innerFileCRCs.Size() ); // DG: use int instead of long for 64bit compatibility

		// Write the .crc file corresponding to the .resources file.
		idStr crcFilename = list.GetFile( fileIndex );
		crcFilename.SetFileExtension( ".crc" );
		std::unique_ptr<idFile> crcOutputFile( fileSystem->OpenFileWrite( crcFilename, "fs_basepath" ) );
		if( crcOutputFile.get() == NULL )
		{
			// RB: fixed potential crash because of "cannot pass objects of non-trivially-copyable type 'class idStr' through '...'"
			idLib::Printf( "Error writing CRC file %s.\n", crcFilename.c_str() );
			// RB end
			continue;
		}

		const uint32 CRC_FILE_MAGIC = 0xCC00CC00; // I just made this up, it has no meaning.
		const uint32 CRC_FILE_VERSION = 1;
		crcOutputFile->WriteBig( CRC_FILE_MAGIC );
		crcOutputFile->WriteBig( CRC_FILE_VERSION );
		crcOutputFile->WriteBig( totalCRC );
		crcOutputFile->WriteBig( numFileResources );
		crcOutputFile->WriteBigArray( innerFileCRCs.Ptr(), numFileResources );
	}
}

/*
================
idFileSystemLocal::AddResourceFile
================
*/
idVec2i idFileSystemLocal::AddResourceFile( const char* resourceFileName )
{
	// RB: check if it was already added
	idStrStatic< MAX_OSPATH > resourceFile = va( "maps/%s", resourceFileName );

	idVec2i idx = FindResourceFile( resourceFile );
	if( idx[0] != -1 && idx[1] != -1 )
	{
		return idx;
	}
	// RB end

	for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		searchpath_t& search = fileSystemLocal.searchPaths[sp];

		idResourceContainer* rc = new idResourceContainer();
		if( rc->Init( resourceFile ) )
		{
			search.resourceFiles.Append( rc );
			common->Printf( "Loaded resource file %s\n", resourceFile.c_str() );
			return idVec2i( sp, search.resourceFiles.Num() - 1 );
		}
		delete rc;
	}

	return idVec2i( -1, -1 );
}

/*
================
idFileSystemLocal::MountPrefetchResource

The container AddResourceFile would append to the last search path at the map's load, opened privately so LocateFile
(RESOLVE_PREDICTED) yields the descriptors that load will see. A container already in the search order (a map loaded
before) needs nothing: the load adds no container, so the current resolution is the load's.
================
*/
void idFileSystemLocal::MountPrefetchResource( const char* name )
{
	ReleasePrefetchResource();
	idStrStatic< MAX_OSPATH > resourceFile = va( "maps/%s", name );
	const idVec2i idx = FindResourceFile( resourceFile );
	if( ( idx[0] != -1 && idx[1] != -1 ) || searchPaths.Num() == 0 )
	{
		return;
	}
	idResourceContainer* rc = new idResourceContainer();
	if( !rc->Init( resourceFile ) )
	{
		delete rc;
		return;
	}
	prefetchResource = rc;
	prefetchResourceLayer = searchPaths[searchPaths.Num() - 1].layer;
}

/*
================
idFileSystemLocal::ReleasePrefetchResource
================
*/
void idFileSystemLocal::ReleasePrefetchResource()
{
	delete prefetchResource;
	prefetchResource = NULL;
	prefetchResourceLayer = -1;
}

/*
================
idFileSystemLocal::FindResourceFile
================
*/
idVec2i idFileSystemLocal::FindResourceFile( const char* resourceFileName )
{
	for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		const searchpath_t& search = searchPaths[sp];

		for( int i = 0; i < search.resourceFiles.Num(); i++ )
		{
			if( idStr::Icmp( resourceFileName, search.resourceFiles[ i ]->GetFileName() ) == 0 )
			{
				return idVec2i( sp, i );
			}
		}
	}

	return idVec2i( -1, -1 );
}
/*
================
idFileSystemLocal::RemoveResourceFileByIndex
================
*/
void idFileSystemLocal::RemoveResourceFileByIndex( const idVec2i& idx )
{
	if( idx.x >= 0 && idx.x < searchPaths.Num() )
	{
		searchpath_t& search = searchPaths[idx.x];

		if( idx.y >= 0 && idx.y < search.resourceFiles.Num() )
		{
			delete search.resourceFiles[ idx.y ];
			search.resourceFiles.RemoveIndex( idx.y );
		}
	}
}

/*
================
idFileSystemLocal::RemoveMapResourceFile
================
*/
void idFileSystemLocal::RemoveMapResourceFile( const char* resourceFileName )
{
#if 0
	int idx = FindResourceFile( va( "maps/%s", resourceFileName ) );
	if( idx >= 0 )
	{
		RemoveResourceFileByIndex( idx );
	}
#endif
}

/*
================
idFileSystemLocal::RemoveResourceFile
================
*/
void idFileSystemLocal::RemoveResourceFile( const char* resourceFileName )
{
#if 0
	int idx = FindResourceFile( resourceFileName );
	if( idx >= 0 )
	{
		RemoveResourceFileByIndex( idx );
	}
#endif
}

/*
================
idFileSystemLocal::AddGameDirectory

Adds the directory to the head of the search paths
MP-A5 (K40): Startup sets gameFolder, since a mod is never the write target
================
*/
void idFileSystemLocal::AddGameDirectory( const char* path, const char* dir, int layer )
{
	// check if the search path already exists
	for( int i = 0; i < searchPaths.Num(); i++ )
	{
		if( searchPaths[i].path.Cmp( path ) == 0 && searchPaths[i].gamedir.Cmp( dir ) == 0 )
		{
			return;
		}
	}

	//
	// add the directory to the search path
	//
	searchpath_t& search = searchPaths.Alloc();
	search.path = path;
	search.gamedir = dir;
	search.layer = layer;

	// RB: add all maps/*.resources
	idStr pakfile;
	for( int i = 0; i < 2; i++ )
	{
		if( i == 1 )
		{
			pakfile = BuildOSPath( path, dir, "maps" );
		}
		else
		{
			pakfile = BuildOSPath( path, dir, "" );
			pakfile[ pakfile.Length() - 1 ] = 0;	// strip the trailing slash
		}
#ifndef TYPEINFOPROJECT
		idStrList pakfiles;
		ListOSFiles( pakfile, ".resources", pakfiles );
		pakfiles.SortWithTemplate( idSort_PathStr() );
		if( pakfiles.Num() > 0 )
		{
			// resource files present, ignore pak files
			for( int j = 0; j < pakfiles.Num(); j++ )
			{
				pakfile = pakfiles[j];

				if( i == 1 )
				{
					pakfile.Insert( "maps/", 0 );
				}

				idResourceContainer* rc = new idResourceContainer();
				if( rc->Init( pakfile ) )
				{
					search.resourceFiles.Append( rc );
					common->Printf( "Loaded resource file %s\n", pakfile.c_str() );
					//com_productionMode.SetInteger( 2 );

					resourceFilesFound = true;
				}
			}
		}

		// RB: Zip support
		if( i == 0 )
		{
			pakfile = BuildOSPath( path, dir, "" );
			pakfile[ pakfile.Length() - 1 ] = 0;	// strip the trailing slash

			idStrList pakfiles;
			ListOSFiles( pakfile, ".pk4", pakfiles );
			pakfiles.SortWithTemplate( idSort_PathStr() );
			if( pakfiles.Num() > 0 )
			{
				for( int j = 0; j < pakfiles.Num(); j++ )
				{
					pakfile = pakfiles[j];

					pakfile = BuildOSPath( path, dir, pakfiles[j] );
					idZipContainer* zip = new idZipContainer();
					if( zip->Init( pakfile ) )
					{
						search.zipFiles.Append( zip );
						common->Printf( "Loaded zip file %s\n", pakfile.c_str() );
						common->Printf( "Loaded pk4 %s with checksum 0x%x\n", pakfile.c_str(), zip->GetChecksum() );
						//com_productionMode.SetInteger( 2 );

						zipFilesFound = true;

						if( zip->GetChecksum() == DOOM3_PAK0_CHECKSUM )
						{
							doom2004Found = true;
							common->Warning( "Doom 3 2004 Edition detected\n" );
						}
					}
				}
			}
		}
		// RB end
#endif
	}
	// RB end
}

/*
================
idFileSystemLocal::SetupGameDirectories

  Takes care of the correct search order.
================
*/
void idFileSystemLocal::SetupGameDirectories( const char* gameName, int layer )
{
	// setup basepath
	if( fs_basepath.GetString()[0] )
	{
		AddGameDirectory( fs_basepath.GetString(), gameName, layer );
	}
	// setup savepath
	if( fs_savepath.GetString()[0] )
	{
		AddGameDirectory( fs_savepath.GetString(), gameName, layer );
	}
}

/*
================
idFileSystemLocal::InitPrecache
================
*/
void idFileSystemLocal::InitPrecache()
{
	if( !fs_enableBackgroundCaching.GetBool() )
	{
		return;
	}
	numFilesOpenedAsCached = 0;
}

/*
================
idFileSystemLocal::ReOpenCacheFiles
================
*/
void idFileSystemLocal::ReOpenCacheFiles()
{

	if( !fs_enableBackgroundCaching.GetBool() )
	{
		return;
	}
}


/*
================
idFileSystemLocal::Startup
================
*/
void idFileSystemLocal::Startup()
{
	common->Printf( "------ Initializing File System ------\n" );

	InitPrecache();

	//puncho start - MP-A5 (K40): the layers in load order. gameFolder, the write target, is the last of base,
	// fs_game_base and fs_game, never a mod. AddGameDirectory skips a repeated dir silently, which would knock the
	// ranks out of step, so a repeat in fs_mods is refused here instead.
	layerNames.Clear();
	layerNames.Append( BASE_GAMEDIR );
	gameFolder = BASE_GAMEDIR;

	// fs_game_base override
	if( fs_game_base.GetString()[0] &&
			idStr::Icmp( fs_game_base.GetString(), BASE_GAMEDIR ) )
	{
		layerNames.Append( fs_game_base.GetString() );
		gameFolder = fs_game_base.GetString();
	}

	// the mods, in load order
	idStrList mods;
	SplitModList( fs_mods.GetString(), mods );
	for( int m = 0; m < mods.Num(); m++ )
	{
		const idStr& mod = mods[m];
		if( mod.Find( '/' ) >= 0 || mod.Find( '\\' ) >= 0 || mod.Find( ':' ) >= 0 || mod[0] == '.' )
		{
			common->FatalError( "fs_mods: '%s' is not a game dir name: no path separator, no ':', no leading '.'", mod.c_str() );
		}
		if( mod.Icmp( BASE_GAMEDIR ) == 0 || mod.Icmp( fs_game_base.GetString() ) == 0 || mod.Icmp( fs_game.GetString() ) == 0 )
		{
			common->FatalError( "fs_mods: '%s' is already a layer as base, fs_game_base or fs_game", mod.c_str() );
		}
		for( int i = 0; i < layerNames.Num(); i++ )
		{
			if( layerNames[i].Icmp( mod ) == 0 )
			{
				common->FatalError( "fs_mods: '%s' is listed twice", mod.c_str() );
			}
		}
		layerNames.Append( mod );
	}

	// fs_game override
	if( fs_game.GetString()[0] &&
			idStr::Icmp( fs_game.GetString(), BASE_GAMEDIR ) &&
			idStr::Icmp( fs_game.GetString(), fs_game_base.GetString() ) )
	{
		layerNames.Append( fs_game.GetString() );
		gameFolder = fs_game.GetString();
	}

	if( layerNames.Num() - 1 > MAX_MOD_LAYERS )
	{
		common->FatalError( "%d content layers above base; MAX_MOD_LAYERS is %d", layerNames.Num() - 1, MAX_MOD_LAYERS );
	}

	writeLayer = 0;
	for( int i = 0; i < layerNames.Num(); i++ )
	{
		SetupGameDirectories( layerNames[i], i );
		if( layerNames[i].Icmp( gameFolder ) == 0 )
		{
			writeLayer = i;
		}
	}

	// K21: the layers' loose file sets start empty and fill a directory at a time as they are asked
	ClearLayerSets();	//puncho - P1-M2
	//puncho end

	// add our commands
	cmdSystem->AddCommand( "dir", Dir_f, CMD_FL_SYSTEM, "lists a folder", idCmdSystem::ArgCompletion_FileName );
	cmdSystem->AddCommand( "dirtree", DirTree_f, CMD_FL_SYSTEM, "lists a folder with subfolders" );
	cmdSystem->AddCommand( "path", Path_f, CMD_FL_SYSTEM, "lists search paths" );
	cmdSystem->AddCommand( "touchFile", TouchFile_f, CMD_FL_SYSTEM, "touches a file" );
	cmdSystem->AddCommand( "touchFileList", TouchFileList_f, CMD_FL_SYSTEM, "touches a list of files" );

	cmdSystem->AddCommand( "buildGame", BuildGame_f, CMD_FL_SYSTEM, "builds game pak files" );
	cmdSystem->AddCommand( "writeResourceFile", WriteResourceFile_f, CMD_FL_SYSTEM, "writes a .resources file from a supplied manifest" );
	cmdSystem->AddCommand( "extractResourceFile", ExtractResourceFile_f, CMD_FL_SYSTEM, "extracts to the supplied resource file to the supplied path" );
	cmdSystem->AddCommand( "updateResourceFile", UpdateResourceFile_f, CMD_FL_SYSTEM, "updates or appends the supplied files in the supplied resource file" );

	cmdSystem->AddCommand( "generateResourceCRCs", GenerateResourceCRCs_f, CMD_FL_SYSTEM, "Generates CRC checksums for all the resource files." );
	cmdSystem->AddCommand( "listModConflicts", ListModConflicts_f, CMD_FL_SYSTEM, "lists every file that more than one content layer holds" );	//puncho - MP-A5 (K43)
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "fs_traceOpens", TraceOpens_f, CMD_FL_SYSTEM, "trace every read open and resolve to a file under fs_savepath; no argument ends the trace" );	//puncho - P2b.1.0
#endif

	// print the current search paths
	Path_f( idCmdArgs() );

	//puncho start - MP-A5 (K42, K43): the layer list and its count against the cap (a phase 12 row); listModConflicts
	// reports the shadows
	idStr layerList;
	for( int i = 0; i < layerNames.Num(); i++ )
	{
		layerList += ( i > 0 ) ? ", " : "";
		layerList += layerNames[i];
	}
	common->Printf( "content layers: %d above base of MAX_MOD_LAYERS %d (%s), writing to %s\n", layerNames.Num() - 1, MAX_MOD_LAYERS, layerList.c_str(), gameFolder.c_str() );
	//puncho end

	common->Printf( "file system initialized.\n" );
	common->Printf( "--------------------------------------\n" );
}

/*
================
idFileSystemLocal::Init

Called only at inital startup, not when the filesystem
is resetting due to a game change
================
*/
void idFileSystemLocal::Init()
{
	// allow command line parms to override our defaults
	// we have to specially handle this, because normal command
	// line variable sets don't happen until after the filesystem
	// has already been initialized
	common->StartupVariable( "fs_basepath" );
	common->StartupVariable( "fs_savepath" );
	common->StartupVariable( "fs_game" );
	common->StartupVariable( "fs_game_base" );
	common->StartupVariable( "fs_mods" );	//puncho - MP-A5 (K40): or +set fs_mods is ignored when the filesystem starts
	common->StartupVariable( "fs_copyfiles" );

	if( fs_basepath.GetString()[0] == '\0' )
	{
		fs_basepath.SetString( Sys_DefaultBasePath() );
	}
	if( fs_savepath.GetString()[0] == '\0' )
	{
		fs_savepath.SetString( Sys_DefaultSavePath() );
	}

	// try to start up normally
	Startup();

	// RB: check for Doom 3 2019 Edition
	// This edition does not come with .crc files but the game content is almost the same except for some updated magics in the binary file headers.
	// We also don't have the luxury of .pk4 files where we can calculate quickly a checksum from the files inside
	// so we just test for a file that isn't in the BFG edition
	if( ReadFile( "generated/images/ui/assets/guicursor_hand_xbone_a#__0200.bimage", NULL, NULL ) > 0 )
	{
		doom2019Found = true;
	}

	// if we can't find default.cfg, assume that the paths are
	// busted and error out now, rather than getting an unreadable
	// graphics screen when the font fails to load
	// Dedicated servers can run with no outside files at all
	if( ReadFile( "default.cfg", NULL, NULL ) <= 0 )
	{
		common->FatalError( "Couldn't load default.cfg" );
	}
}

/*
================
idFileSystemLocal::Restart
================
*/
void idFileSystemLocal::Restart()
{
	// free anything we currently have loaded
	Shutdown( true );

	Startup();

	// if we can't find default.cfg, assume that the paths are
	// busted and error out now, rather than getting an unreadable
	// graphics screen when the font fails to load
	if( ReadFile( "default.cfg", NULL, NULL ) <= 0 )
	{
		common->FatalError( "Couldn't load default.cfg" );
	}
}

/*
================
idFileSystemLocal::Shutdown

Frees all resources and closes all files
================
*/
void idFileSystemLocal::Shutdown( bool reloading )
{
	FS_DirListsEnd( false );
	Prefetch_Clear();
	gameFolder.Clear();

	for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		searchpath_t& search = fileSystemLocal.searchPaths[sp];
		search.resourceFiles.DeleteContents();
		search.zipFiles.DeleteContents();
	}

	cmdSystem->RemoveCommand( "path" );
	cmdSystem->RemoveCommand( "dir" );
	cmdSystem->RemoveCommand( "dirtree" );
	cmdSystem->RemoveCommand( "touchFile" );
#if !defined( ID_RETAIL )
	//puncho - P2b.1.0: a trace ends with the search paths it traced
	cmdSystem->RemoveCommand( "fs_traceOpens" );
	TraceOpens_f( idCmdArgs() );
#endif
}

/*
================
idFileSystemLocal::IsInitialized
================
*/
bool idFileSystemLocal::IsInitialized() const
{
	return ( searchPaths.Num() != 0 );
}


/*
=================================================================================

Opening files

=================================================================================
*/

/*
========================
idFileSystemLocal::GetResourceCacheEntry

Returns false if the entry isn't found
========================
*/
bool idFileSystemLocal::GetResourceCacheEntry( const char* fileName, idResourceCacheEntry& rc, int layer )
{
	idStrStatic< MAX_OSPATH > canonical;
	if( strstr( fileName, ":" ) != NULL )
	{
		// os path, convert to relative? scripts can pass in an OS path
		//idLib::Printf( "RESOURCE: os path passed %s\n", fileName );
		// DG: this should return a bool, i.e. false, not NULL
		return false;
		// DG end
	}
	else
	{
		canonical = fileName;
	}

	canonical.BackSlashesToSlashes();
	canonical.ToLower();

	for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		const searchpath_t& search = fileSystemLocal.searchPaths[sp];
		if( layer >= 0 && search.layer != layer )	//puncho - MP-A5 (K21a): -1 searches every layer
		{
			continue;
		}

		int idx = search.resourceFiles.Num() - 1;
		while( idx >= 0 )
		{
			const int key = search.resourceFiles[ idx ]->cacheHash.GenerateKey( canonical, false );
			for( int index = search.resourceFiles[ idx ]->cacheHash.GetFirst( key ); index != idHashIndex::NULL_INDEX; index = search.resourceFiles[ idx ]->cacheHash.GetNext( index ) )
			{
				idResourceCacheEntry& rt = search.resourceFiles[ idx ]->cacheTable[ index ];
				if( idStr::Icmp( rt.filename, canonical ) == 0 )
				{
					rc.filename = rt.filename;
					rc.length = rt.length;
					rc.offset = rt.offset;
					rc.owner = search.resourceFiles[idx];

					return true;
				}
			}
			idx--;
		}
	}

	return false;
}


/*
========================
idFileSystemLocal::GetZipCacheEntry

Returns false if the entry isn't found
========================
*/
// RB begin
bool idFileSystemLocal::GetZipCacheEntry( const char* fileName, idZipCacheEntry& rc, int layer )
{
	idStrStatic< MAX_OSPATH > canonical;
	if( strstr( fileName, ":" ) != NULL )
	{
		// os path, convert to relative? scripts can pass in an OS path
		//idLib::Printf( "RESOURCE: os path passed %s\n", fileName );
		return false;
	}
	else
	{
		canonical = fileName;
	}

	canonical.BackSlashesToSlashes();
	canonical.ToLower();

	for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		const searchpath_t& search = fileSystemLocal.searchPaths[sp];
		if( layer >= 0 && search.layer != layer )	//puncho - MP-A5 (K21a): -1 searches every layer
		{
			continue;
		}

		int idx = search.zipFiles.Num() - 1;
		while( idx >= 0 )
		{
			const int key = search.zipFiles[ idx ]->cacheHash.GenerateKey( canonical, false );
			for( int index = search.zipFiles[ idx ]->cacheHash.GetFirst( key ); index != idHashIndex::NULL_INDEX; index = search.zipFiles[ idx ]->cacheHash.GetNext( index ) )
			{
				idZipCacheEntry& rt = search.zipFiles[ idx ]->cacheTable[ index ];
				if( idStr::Icmp( rt.filename, canonical ) == 0 )
				{
					rc.filename = rt.filename;
					rc.length = rt.length;
					rc.offset = rt.offset;
					rc.owner = search.zipFiles[idx];

					return true;
				}
			}
			idx--;
		}
	}

	return false;
}

/*
========================
idFileSystemLocal::GetZipFile

The open of the .pk4 entry FindInLayer found, rc in its container's table
========================
*/
//puncho - P2b.1.5: rc is FindInLayer's entry in its container's table; the lookup and its static copy are gone
idFile* idFileSystemLocal::GetZipFile( const idZipCacheEntry& rc, const char* fileName, bool memFile )
{
	if( fs_debugResources.GetBool() )
	{
		idLib::Printf( "RES: loading file %s\n", rc.filename.c_str() );
	}

	idFile_InZip* file = rc.owner->OpenFile( rc, fileName );

	// RB: TODO I don't like that we always create a new idFile_Memory buffer instead of reusing
	// the temporary resourceBufferPtr. This needs some profiling

	if( file != NULL && ( ( memFile /*|| rc.length <= resourceBufferAvailable*/ ) || rc.length < 8 * 1024 * 1024 ) )
	{
		byte* buf = NULL;
		//if( rc.length < resourceBufferAvailable )
		//{
		//	buf = resourceBufferPtr;
		//	resourceBufferAvailable = 0;
		//}
		//else
		{
			if( fs_debugResources.GetBool() )
			{
				idLib::Printf( "MEM: Allocating %05llu bytes for a resource load\n", rc.length );
			}
			buf = ( byte* )Mem_Alloc( rc.length, TAG_TEMP );
		}
		file->Read( ( void* )buf, rc.length );

		//if( buf == resourceBufferPtr )
		//{
		//	file->SetResourceBuffer( buf );
		//	return file;
		//}
		//else
		{
			idFile_Memory* mfile = new idFile_Memory( rc.filename, ( const char* )buf, rc.length );
			if( mfile != NULL )
			{
				mfile->TakeDataOwnership();
				mfile->SetTimestamp( file->Timestamp() );	//puncho - OQ-B5: the copy keeps the entry's time
				delete file;
				return mfile;
			}
		}
	}
	return file;
}

// RB en

/*
========================
idFileSystemLocal::GetResourceFile

The open of the .resources entry FindInLayer found, rc in its container's table
========================
*/
//puncho - P2b.1.5: rc is FindInLayer's entry in its container's table; the lookup and its static copy are gone
idFile* idFileSystemLocal::GetResourceFile( const idResourceCacheEntry& rc, bool memFile )
{
	if( fs_debugResources.GetBool() )
	{
		idLib::Printf( "RES: loading file %s\n", rc.filename.c_str() );
	}

	idFile_InnerResource* file = new idFile_InnerResource( rc.filename, rc.owner->resourceFile, rc.offset, rc.length );

	// DG: add parenthesis to make sure this block is only entered when file != NULL - bug found by clang.
	if( file != NULL && ( ( memFile || rc.length <= resourceBufferAvailable ) || rc.length < 8 * 1024 * 1024 ) )
	{
		byte* buf = NULL;
		if( rc.length < resourceBufferAvailable )
		{
			buf = resourceBufferPtr;
			resourceBufferAvailable = 0;
		}
		else
		{
			if( fs_debugResources.GetBool() )
			{
				idLib::Printf( "MEM: Allocating %05d bytes for a resource load\n", rc.length );
			}
			buf = ( byte* )Mem_Alloc( rc.length, TAG_TEMP );
		}
		file->Read( ( void* )buf, rc.length );

		if( buf == resourceBufferPtr )
		{
			file->SetResourceBuffer( buf );
			return file;
		}
		else
		{
			idFile_Memory* mfile = new idFile_Memory( rc.filename, ( const char* )buf, rc.length );
			if( mfile != NULL )
			{
				mfile->TakeDataOwnership();
				delete file;
				return mfile;
			}
		}
	}
	return file;
}


//puncho start - P2b.1.5
/*
===========
idFileSystemLocal::FindInLayer

The one search of a read: the container or directory of one layer that serves relativePath, in OpenFileReadFlags'
order (.pk4 then .resources first under fs_resourceLoadPriority 1, then loose files under FSFLAG_SEARCH_DIRS, then
.pk4 then .resources under 0; no container under another value). It fills kind and the container and entry only: a
packed file's entry in its container's table, or a loose file opened (handle, the caller's to open from or close)
with its search path and OS path. No stat, readlink or zip entry open, so an open pays what OpenLayerFile always paid.
RESOLVE_PREDICTED (LocateFile for the prefetch walk) also consults the predicted map's private container, in the layer
its load appends it to, after that layer's .pk4 tables and ahead of its .resources (the load appends it newest first);
GetResourceCacheEntry finds the same entry once the load mounts it
===========
*/
bool idFileSystemLocal::FindInLayer( const char* relativePath, int searchFlags, const char* gamedir, int layer, int resolveFlags, resolvedFile_t& out )
{
	const int priority = fs_resourceLoadPriority.GetInteger();
	for( int pass = 0; pass < 2; pass++ )
	{
		if( priority == ( pass == 0 ? 1 : 0 ) && ( UsingZipFiles() || UsingResourceFiles() ) && strchr( relativePath, ':' ) == NULL )
		{
			// the name the container tables hash, as GetZipCacheEntry and GetResourceCacheEntry build it
			idStrStatic< MAX_OSPATH > canonical = relativePath;
			canonical.BackSlashesToSlashes();
			canonical.ToLower();

			// RB: .pk4 files have a higher priority than .resources because they are aimed for modding
			if( UsingZipFiles() )
			{
				for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
				{
					if( searchPaths[sp].layer != layer )
					{
						continue;
					}
					for( int idx = searchPaths[sp].zipFiles.Num() - 1; idx >= 0; idx-- )
					{
						const idZipContainer* zip = searchPaths[sp].zipFiles[idx];
						const int key = zip->cacheHash.GenerateKey( canonical, false );
						for( int index = zip->cacheHash.GetFirst( key ); index != idHashIndex::NULL_INDEX; index = zip->cacheHash.GetNext( index ) )
						{
							if( idStr::Icmp( zip->cacheTable[index].filename, canonical ) == 0 )
							{
								out.kind = 2;
								out.zipEntry = &zip->cacheTable[index];
								return true;
							}
						}
					}
				}
			}

			if( UsingResourceFiles() )
			{
				if( ( resolveFlags & RESOLVE_PREDICTED ) != 0 && prefetchResource != NULL && layer == prefetchResourceLayer )
				{
					const int key = prefetchResource->cacheHash.GenerateKey( canonical, false );
					for( int index = prefetchResource->cacheHash.GetFirst( key ); index != idHashIndex::NULL_INDEX; index = prefetchResource->cacheHash.GetNext( index ) )
					{
						if( idStr::Icmp( prefetchResource->cacheTable[index].filename, canonical ) == 0 )
						{
							out.kind = 1;
							out.resourceEntry = &prefetchResource->cacheTable[index];
							return true;
						}
					}
				}
				for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
				{
					if( searchPaths[sp].layer != layer )
					{
						continue;
					}
					for( int idx = searchPaths[sp].resourceFiles.Num() - 1; idx >= 0; idx-- )
					{
						const idResourceContainer* rc = searchPaths[sp].resourceFiles[idx];
						const int key = rc->cacheHash.GenerateKey( canonical, false );
						for( int index = rc->cacheHash.GetFirst( key ); index != idHashIndex::NULL_INDEX; index = rc->cacheHash.GetNext( index ) )
						{
							if( idStr::Icmp( rc->cacheTable[index].filename, canonical ) == 0 )
							{
								out.kind = 1;
								out.resourceEntry = &rc->cacheTable[index];
								return true;
							}
						}
					}
				}
			}
		}

		if( pass == 0 && ( searchFlags & FSFLAG_SEARCH_DIRS ) != 0 )
		{
			for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
			{
				if( searchPaths[sp].layer != layer || ( gamedir != NULL && gamedir[0] != 0 && searchPaths[sp].gamedir != gamedir ) )
				{
					continue;
				}
				idStr netpath = BuildOSPath( searchPaths[sp].path, searchPaths[sp].gamedir, relativePath );
				if( !FS_DirListMayHold( netpath ) )
				{
					// a level load's list of this directory does not hold the name
					if( fs_loadDirLists.GetInteger() < 2 )
					{
						continue;
					}
					out.handle = OpenOSFile( netpath, FS_READ );
					if( out.handle == NULL )
					{
						continue;
					}
					common->Warning( "fs_loadDirLists: %s is there, and its directory's list does not hold it", netpath.c_str() );
				}
				else
				{
					out.handle = OpenOSFile( netpath, FS_READ );
				}
				if( out.handle != NULL )
				{
					const int n = Min( netpath.Length(), ( int )sizeof( out.osPath ) - 1 );
					memcpy( out.osPath, netpath.c_str(), n );
					out.osPath[n] = '\0';
					out.kind = 0;
					out.searchPath = sp;
					return true;
				}
			}
		}
	}
	return false;
}

/*
===========
idFileSystemLocal::FillIdentity

The identity of the file FindInLayer found, whole in out (zeroed first, so a descriptor holds no pointer and no stale
byte, and two compare by memcmp): where its bytes are, and the times, sizes and CRC by which the prefetch worker and
Prefetch_Take tell the same bytes. A loose file's handle stays the caller's. False when the identity cannot be read
===========
*/
bool idFileSystemLocal::FillIdentity( const char* relativePath, const resolvedFile_t& found, resolvedFile_t& out )
{
	assert( &found != &out );
	memset( &out, 0, sizeof( out ) );
	struct stat st;
	if( found.kind == 2 )
	{
		const idZipCacheEntry& zip = *found.zipEntry;
		idStr::Copynz( out.osPath, zip.owner->GetFileName(), sizeof( out.osPath ) );
		//puncho - transitions (stage 3 review): one open per resolve. OpenFile, as any VFS open does, positions
		// the container's parsed handle on the entry, which then gives its descriptor; a separate unzOpen
		// re-read the archive's end of central directory for every resolve and every prefetch hit
		idFile* file = zip.owner->OpenFile( zip, relativePath );
		unz_file_info64 info;
		const bool valid = unzGetCurrentFileInfo64( zip.owner->zipFileHandle, &info, out.entryName, sizeof( out.entryName ), NULL, 0, NULL, 0 ) == UNZ_OK;
		out.timestamp = file->Timestamp();
		delete file;
		if( !valid ) { return false; }
		out.kind = 2;
		out.offset = zip.offset;
		out.length = info.uncompressed_size;
		out.compressedSize = info.compressed_size;
		out.crc = info.crc;
		if( stat( out.osPath, &st ) != 0 ) { return false; }
		out.archiveTime = st.st_mtime;
		out.archiveSize = st.st_size;
		TraceOpensLine( "resolve zip", relativePath, out.length );	//puncho - P2b.1.0
		return true;
	}
	if( found.kind == 1 )
	{
		const idResourceCacheEntry& resource = *found.resourceEntry;
		out.kind = 1;
		idStr::Copynz( out.osPath, resource.owner->resourceFile->GetFullPath(), sizeof( out.osPath ) );
		out.offset = resource.offset;
		out.length = resource.length;
		if( stat( out.osPath, &st ) != 0 ) { return false; }
		out.archiveTime = st.st_mtime;
		out.archiveSize = st.st_size;
		TraceOpensLine( "resolve resource", relativePath, out.length );	//puncho - P2b.1.0
		return true;
	}
	out.kind = 0;
	out.length = DirectFileLength( found.handle );
	out.timestamp = Sys_FileTimeStamp( found.handle );	// idFile_Permanent::Timestamp's
	// written by length into the zeroed descriptor, so no byte past the path's end differs between two descriptors
#if defined( __linux__ )
	// OpenOSFile may have found a case-folded basename. Reopen that exact inode's path.
	char descriptor[64];
	idStr::snPrintf( descriptor, sizeof( descriptor ), "/proc/self/fd/%d", fileno( found.handle ) );
	const ssize_t length = readlink( descriptor, out.osPath, sizeof( out.osPath ) - 1 );
	if( length <= 0 )
	{
		memcpy( out.osPath, found.osPath, idStr::Length( found.osPath ) );
	}
#else
	memcpy( out.osPath, found.osPath, idStr::Length( found.osPath ) );
#endif
	out.archiveTime = out.timestamp;
	out.archiveSize = out.length;
	TraceOpensLine( "resolve loose", relativePath, out.length );	//puncho - P2b.1.0
	return true;
}

/*
===========
idFileSystemLocal::LocateFile

The file a read open would serve, top layer down through FindInLayer, with its identity (FillIdentity); out is zero
when no layer holds it
===========
*/
bool idFileSystemLocal::LocateFile( const char* path, resolvedFile_t& out, int searchFlags, const char* gamedir )
{
	assert( !Prefetch_IsWorker() );
	if( path == NULL || path[0] == 0 || strstr( path, ".." ) || strstr( path, "::" ) )
	{
		memset( &out, 0, sizeof( out ) );
		return false;
	}
	if( path[0] == '/' || path[0] == '\\' ) { path++; }
	for( int layer = layerNames.Num() - 1; layer >= 0; layer-- )
	{
		resolvedFile_t found;
		if( FindInLayer( path, searchFlags, gamedir, layer, searchFlags & RESOLVE_PREDICTED, found ) )
		{
			const bool identified = FillIdentity( path, found, out );
			if( found.kind == 0 )
			{
				CloseOSFile( found.handle );
			}
			return identified;
		}
	}
	TraceOpensLine( "resolve miss", path, 0 );	//puncho - P2b.1.0
	memset( &out, 0, sizeof( out ) );
	return false;
}
//puncho end

/*
===========
idFileSystemLocal::OpenFileReadFlags

Finds the file in the search path, following search flag recommendations
Returns filesize and an open FILE pointer.
Used for streaming data out of either a
separate file or a ZIP file.
===========
*/
idFile* idFileSystemLocal::OpenFileReadFlags( const char* relativePath, int searchFlags, bool allowCopyFiles, const char* gamedir )
{

	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
		return NULL;
	}

	if( relativePath == NULL )
	{
		common->FatalError( "idFileSystemLocal::OpenFileRead: NULL 'relativePath' parameter passed\n" );
		return NULL;
	}

	// qpaths are not supposed to have a leading slash
	if( relativePath[0] == '/' || relativePath[0] == '\\' )
	{
		relativePath++;
	}

	// make absolutely sure that it can't back up the path.
	// The searchpaths do guarantee that something will always
	// be prepended, so we don't need to worry about "c:" or "//limbo"
	if( strstr( relativePath, ".." ) || strstr( relativePath, "::" ) )
	{
		return NULL;
	}

	// edge case
	if( relativePath[0] == '\0' )
	{
		return NULL;
	}

	if( fs_debug.GetBool() )
	{
		idLib::Printf( "FILE DEBUG: opening %s\n", relativePath );
	}

	assert( !Prefetch_IsWorker() );

	//puncho start - MP-A5 (K21a): files are served layer by layer, top down, so a packed file in a higher layer beats
	// a loose copy in a lower one; with one layer this is the single search of every path
	resolvedFile_t found;
	int layer = layerNames.Num() - 1;
	while( layer >= 0 && !FindInLayer( relativePath, searchFlags, gamedir, layer, 0, found ) )
	{
		layer--;
	}
	//puncho end

	//puncho start - P2b.1.5: while a load is served from the prefetch store, a path it holds ready takes the identity
	// of what this search found, and Prefetch_Take serves its bytes only when they are what the walk read: one search
	// either way, and no identity work for any other open (at com_prefetch 0 an open pays the one branch)
	if( prefetchServing && !fs_buildResources.GetBool() && !fs_copyfiles.GetBool() )
	{
		idFile* prefetched = ServePrefetched( relativePath, layer, found );
		if( prefetched != NULL )
		{
			return TraceOpen( "prefetch", relativePath, prefetched );	//puncho - P2b.1.0
		}
	}
	//puncho end

	if( layer < 0 )
	{
		if( fs_debug.GetInteger() )
		{
			common->Printf( "Can't find %s\n", relativePath );
		}
		return NULL;
	}
	return OpenResolvedFile( relativePath, searchFlags, allowCopyFiles, found );
}

//puncho start - P2b.1.5
/*
===========
idFileSystemLocal::ServePrefetched

The store's bytes for an open while a load is served, when the store holds relativePath ready and what this open's
search found (found, in layer; layer -1 when nothing) has the walk's identity; NULL otherwise. A served loose file's
handle is closed here. Never inlined: its descriptor stays on its own frame, so an open's frame holds one and stays
under a page
===========
*/
#if defined( _MSC_VER )
__declspec( noinline )
#else
__attribute__( ( noinline ) )
#endif
idFile* idFileSystemLocal::ServePrefetched( const char* relativePath, int layer, const resolvedFile_t& found )
{
	const resolvedFile_t* held = Prefetch_Ready( relativePath );
	if( held == NULL )
	{
		return NULL;
	}
	resolvedFile_t source;
	if( layer < 0 || found.kind != held->kind || !FillIdentity( relativePath, found, source ) )
	{
		source.kind = -1;	// nothing this open serves can be the walk's bytes: a miss
	}
	idFile* prefetched = Prefetch_Take( relativePath, source );
	if( prefetched != NULL && found.kind == 0 )
	{
		CloseOSFile( found.handle );
	}
	return prefetched;
}
//puncho end

//puncho start - MP-A5 (K21a), P2b.1.5
/*
===========
idFileSystemLocal::OpenLayerFile

One layer's copy of a file, for OpenFileReadFromLayer: FindInLayer, then its open half
===========
*/
idFile* idFileSystemLocal::OpenLayerFile( const char* relativePath, int searchFlags, bool allowCopyFiles, const char* gamedir, int layer )
{
	resolvedFile_t found;
	if( !FindInLayer( relativePath, searchFlags, gamedir, layer, 0, found ) )
	{
		return NULL;
	}
	return OpenResolvedFile( relativePath, searchFlags, allowCopyFiles, found );
}

/*
===========
idFileSystemLocal::OpenResolvedFile

The open half of a read: the file FindInLayer found, a loose one with fs_copyfiles' copy and fs_buildResources' list
===========
*/
idFile* idFileSystemLocal::OpenResolvedFile( const char* relativePath, int searchFlags, bool allowCopyFiles, const resolvedFile_t& found )
{
	if( found.kind == 2 )
	{
		return TraceOpen( "zip", relativePath, GetZipFile( *found.zipEntry, relativePath, ( searchFlags & FSFLAG_RETURN_FILE_MEM ) != 0 ) );	//puncho - P2b.1.0
	}
	if( found.kind == 1 )
	{
		return TraceOpen( "resource", relativePath, GetResourceFile( *found.resourceEntry, ( searchFlags & FSFLAG_RETURN_FILE_MEM ) != 0 ) );	//puncho - P2b.1.0
	}
	const int sp = found.searchPath;
	//puncho end

	idFile_Permanent* file = new( TAG_IDFILE ) idFile_Permanent();
	file->o = found.handle;
	file->name = relativePath;
	file->fullPath = IsOSPath( relativePath ) ? relativePath : found.osPath;	//puncho - P2b.1.5: the path opened, whole
	file->mode = ( 1 << FS_READ );
	file->fileSize = DirectFileLength( file->o );
	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::OpenFileRead: %s (found in '%s/%s')\n", relativePath, searchPaths[sp].path.c_str(), searchPaths[sp].gamedir.c_str() );
	}

	// if fs_copyfiles is set
	if( allowCopyFiles )
	{

		idStr copypath;
		idStr name;
		copypath = BuildOSPath( fs_savepath.GetString(), searchPaths[sp].gamedir, relativePath );
		file->fullPath.ExtractFileName( name );
		copypath.StripFilename();
		copypath += PATHSEPARATOR_STR;
		copypath += name;

		if( fs_buildResources.GetBool() )
		{
			idStrStatic< MAX_OSPATH > relativePath = OSPathToRelativePath( copypath );
			relativePath.BackSlashesToSlashes();
			relativePath.ToLower();

			if( IsSoundSample( relativePath ) )
			{
				idStrStatic< MAX_OSPATH > samplePath = relativePath;
				samplePath.SetFileExtension( "idwav" );
				if( samplePath.Find( "generated/" ) == -1 )
				{
					samplePath.Insert( "generated/", 0 );
				}
				fileManifest.AddUnique( samplePath );
				if( relativePath.Find( "/vo/", false ) >= 0 )
				{
					// this is vo so add the language variants
					for( int i = 0; i < Sys_NumLangs(); i++ )
					{
						const char* lang = Sys_Lang( i );
						if( idStr::Icmp( lang, ID_LANG_ENGLISH ) == 0 )
						{
							continue;
						}
						samplePath = relativePath;
						samplePath.Replace( "/vo/", va( "/vo/%s/", lang ) );
						samplePath.SetFileExtension( "idwav" );
						if( samplePath.Find( "generated/" ) == -1 )
						{
							samplePath.Insert( "generated/", 0 );
						}
						fileManifest.AddUnique( samplePath );

					}
				}
			}
			else if( relativePath.Icmpn( "guis/", 5 ) == 0 )
			{
				// this is a gui so add the language variants
				for( int i = 0; i < Sys_NumLangs(); i++ )
				{
					const char* lang = Sys_Lang( i );
					if( idStr::Icmp( lang, ID_LANG_ENGLISH ) == 0 )
					{
						fileManifest.Append( relativePath );
						continue;
					}
					idStrStatic< MAX_OSPATH > guiPath = relativePath;
					guiPath.Replace( "guis/", va( "guis/%s/", lang ) );
					fileManifest.Append( guiPath );
				}
			}
			else
			{
				// never add .amp files
				if( strstr( relativePath, ".amp" ) == NULL )
				{
					fileManifest.Append( relativePath );
				}
			}

		}

		if( fs_copyfiles.GetBool() )
		{
			CopyFile( file->fullPath, copypath );
		}
	}

	if( searchFlags & FSFLAG_RETURN_FILE_MEM )
	{
		idFile_Memory* memFile = new( TAG_IDFILE ) idFile_Memory( file->name );
		memFile->SetLength( file->fileSize );
		file->Read( ( void* )memFile->GetDataPtr(), file->fileSize );
		delete file;
		memFile->TakeDataOwnership();
		return TraceOpen( "loose", relativePath, memFile );	//puncho - P2b.1.0
	}

	return TraceOpen( "loose", relativePath, file );	//puncho - P2b.1.0
}

//puncho start - MP-A5 (K21)
/*
===========
idFileSystemLocal::OpenFileReadFromLayer

One layer's copy of a file, whichever layer serves it; the map patches and mod scripts read every layer's own copy.
Copies are allowed as for OpenFileRead, so fs_buildResources still lists a patch it opens.
===========
*/
idFile* idFileSystemLocal::OpenFileReadFromLayer( const char* relativePath, int layer )
{
	if( layer < 0 || layer >= layerNames.Num() || relativePath == NULL || relativePath[0] == '\0' || strstr( relativePath, ".." ) || strstr( relativePath, "::" ) )
	{
		return NULL;
	}
	return OpenLayerFile( relativePath, FSFLAG_SEARCH_DIRS, true, NULL, layer );
}

/*
===========
idFileSystemLocal::LayerHoldsFile

Whether one layer holds a copy of relativePath, loose, in a .pk4 or in a .resources. With more than one layer every
probe is a hash lookup, after one listing of the file's directory per layer; with one, whose few callers predate the
sets, a loose file is opened.
===========
*/
bool idFileSystemLocal::LayerHoldsFile( const char* relativePath, int layer )
{
	if( UsingZipFiles() )
	{
		idZipCacheEntry rc;
		if( GetZipCacheEntry( relativePath, rc, layer ) )
		{
			return true;
		}
	}
	if( UsingResourceFiles() )
	{
		idResourceCacheEntry rc;
		if( GetResourceCacheEntry( relativePath, rc, layer ) )
		{
			return true;
		}
	}
	if( layer < 0 || layer > MAX_MOD_LAYERS )
	{
		return false;
	}
	if( layerNames.Num() == 1 )
	{
		// no loose sets with one layer; the few who ask (the script's per-file layer) open the file
		for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
		{
			idFileHandle fp = OpenOSFile( BuildOSPath( searchPaths[sp].path, searchPaths[sp].gamedir, relativePath ), FS_READ );
			if( fp )
			{
				CloseOSFile( fp );
				return true;
			}
		}
		return false;
	}
	idStrStatic< MAX_OSPATH > path = relativePath;
	path.BackSlashesToSlashes();
	idStrStatic< MAX_OSPATH > dir = path;
	dir.StripFilename();
	ListLayerDir( layer, dir );
	const int key = layerPathHash[layer].GenerateKey( path, false );
	for( int i = layerPathHash[layer].First( key ); i >= 0; i = layerPathHash[layer].Next( i ) )
	{
		if( layerPaths[layer][i].Icmp( path ) == 0 )
		{
			return true;
		}
	}
	return false;
}

/*
===========
idFileSystemLocal::GetFileLayer
===========
*/
int idFileSystemLocal::GetFileLayer( const char* relativePath )
{
	for( int layer = layerNames.Num() - 1; layer >= 0; layer-- )
	{
		if( LayerHoldsFile( relativePath, layer ) )
		{
			return layer;
		}
	}
	return -1;
}

/*
===========
idFileSystemLocal::GetFileLayers
===========
*/
void idFileSystemLocal::GetFileLayers( const char* relativePath, idList<int>& layers )
{
	layers.Clear();
	for( int layer = 0; layer < layerNames.Num(); layer++ )
	{
		if( LayerHoldsFile( relativePath, layer ) )
		{
			layers.Append( layer );
		}
	}
}

/*
===========
idFileSystemLocal::ClearLayerSets

P1-M2: a directory's loose set is listed once and then kept up only by the engine's own writers (WriteFile,
OpenFileWrite, RenameFile), so a file added or removed outside the engine, or by RemoveFile, leaves a layer query
wrong until this runs: a top-level map parse, a decl reload, the in-engine map writers and the shadow report call it
first
===========
*/
void idFileSystemLocal::ClearLayerSets()
{
	for( int i = 0; i <= MAX_MOD_LAYERS; i++ )
	{
		layerPaths[i].Clear();
		layerPathHash[i].Clear();
		layerDirs[i].Clear();
		layerDirHash[i].Clear();
	}
}

/*
===========
idFileSystemLocal::GetModList
===========
*/
void idFileSystemLocal::GetModList( idStrList& mods ) const
{
	mods.Clear();
	for( int layer = 1; layer < layerNames.Num(); layer++ )
	{
		mods.Append( layerNames[layer] );
	}
}

/*
===========
idFileSystem::SplitModList

fs_mods, a save's mod list and a joiner's all split here
===========
*/
void idFileSystem::SplitModList( const char* list, idStrList& mods )
{
	mods.Clear();
	while( list != NULL && *list != '\0' )
	{
		const char* comma = strchr( list, ',' );
		const int length = ( comma != NULL ) ? ( int )( comma - list ) : idStr::Length( list );
		idStr mod( list, 0, length );
		mod.Strip( ' ' );
		if( !mod.IsEmpty() )
		{
			mods.Append( mod );
		}
		list += ( comma != NULL ) ? length + 1 : length;
	}
}

/*
===========
idFileSystem::DiffModLists

The save check and the connect check name a mod list's difference the same way
===========
*/
void idFileSystem::DiffModLists( const idStrList& want, const idStrList& have, idStr& missing, idStr& extra )
{
	missing.Clear();
	extra.Clear();
	for( int pass = 0; pass < 2; pass++ )
	{
		const idStrList& from = ( pass == 0 ) ? want : have;
		const idStrList& other = ( pass == 0 ) ? have : want;
		idStr& out = ( pass == 0 ) ? missing : extra;
		for( int i = 0; i < from.Num(); i++ )
		{
			int j = 0;
			while( j < other.Num() && other[j].Icmp( from[i] ) != 0 )
			{
				j++;
			}
			if( j == other.Num() )
			{
				out += out.IsEmpty() ? "" : ",";
				out += from[i];
			}
		}
	}
}
//puncho end

/*
===========
idFileSystemLocal::OpenFileRead
===========
*/
idFile* idFileSystemLocal::OpenFileRead( const char* relativePath, bool allowCopyFiles, const char* gamedir )
{
	return OpenFileReadFlags( relativePath, FSFLAG_SEARCH_DIRS, allowCopyFiles, gamedir );
}

/*
===========
idFileSystemLocal::OpenFileReadMemory
===========
*/
idFile* idFileSystemLocal::OpenFileReadMemory( const char* relativePath, bool allowCopyFiles, const char* gamedir )
{
	return OpenFileReadFlags( relativePath, FSFLAG_SEARCH_DIRS | FSFLAG_RETURN_FILE_MEM, allowCopyFiles, gamedir );
}

/*
===========
idFileSystemLocal::OpenFileWrite
===========
*/
idFile* idFileSystemLocal::OpenFileWrite( const char* relativePath, const char* basePath )
{

	const char* path;
	idStr OSpath;
	idFile_Permanent* f;

	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	path = cvarSystem->GetCVarString( basePath );
	if( !path[0] )
	{
		path = fs_savepath.GetString();
	}

	OSpath = BuildOSPath( path, gameFolder, relativePath );

	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::OpenFileWrite: %s\n", OSpath.c_str() );
	}

	common->DPrintf( "writing to: %s\n", OSpath.c_str() );
	CreateOSPath( OSpath );

	f = new( TAG_IDFILE ) idFile_Permanent();
	f->o = OpenOSFile( OSpath, FS_WRITE );
	if( !f->o )
	{
		delete f;
		return NULL;
	}
	f->name = relativePath;
	f->fullPath = OSpath;
	f->mode = ( 1 << FS_WRITE );
	f->handleSync = false;
	f->fileSize = 0;

	if( layerNames.Num() > 1 )	//puncho - MP-A5 (K21): the write target now holds the file
	{
		AddLayerPath( writeLayer, relativePath );
	}

	return f;
}

/*
===========
idFileSystemLocal::OpenExplicitFileRead
===========
*/
idFile* idFileSystemLocal::OpenExplicitFileRead( const char* OSPath )
{
	idFile_Permanent* f;

	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::OpenExplicitFileRead: %s\n", OSPath );
	}

	//common->DPrintf( "idFileSystem::OpenExplicitFileRead - reading from: %s\n", OSPath );

	f = new( TAG_IDFILE ) idFile_Permanent();
	f->o = OpenOSFile( OSPath, FS_READ );
	if( !f->o )
	{
		delete f;
		return NULL;
	}
	f->name = OSPath;
	f->fullPath = OSPath;
	f->mode = ( 1 << FS_READ );
	f->handleSync = false;
	f->fileSize = DirectFileLength( f->o );

	return f;
}

/*
===========
idFileSystemLocal::OpenExplicitPakFile
===========
*/
idFile_Cached* idFileSystemLocal::OpenExplicitPakFile( const char* OSPath )
{
	idFile_Cached* f;

	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	//if ( fs_debug.GetInteger() ) {
	//	common->Printf( "idFileSystem::OpenExplicitFileRead: %s\n", OSPath );
	//}

	//common->DPrintf( "idFileSystem::OpenExplicitFileRead - reading from: %s\n", OSPath );

	f = new( TAG_IDFILE ) idFile_Cached();
	f->o = OpenOSFile( OSPath, FS_READ );
	if( !f->o )
	{
		delete f;
		return NULL;
	}
	f->name = OSPath;
	f->fullPath = OSPath;
	f->mode = ( 1 << FS_READ );
	f->handleSync = false;
	f->fileSize = DirectFileLength( f->o );

	return f;
}

/*
===========
idFileSystemLocal::OpenExplicitFileWrite
===========
*/
idFile* idFileSystemLocal::OpenExplicitFileWrite( const char* OSPath )
{
	idFile_Permanent* f;

	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::OpenExplicitFileWrite: %s\n", OSPath );
	}

	common->DPrintf( "writing to: %s\n", OSPath );
	CreateOSPath( OSPath );

	f = new( TAG_IDFILE ) idFile_Permanent();
	f->o = OpenOSFile( OSPath, FS_WRITE );
	if( !f->o )
	{
		delete f;
		return NULL;
	}
	f->name = OSPath;
	f->fullPath = OSPath;
	f->mode = ( 1 << FS_WRITE );
	f->handleSync = false;
	f->fileSize = 0;

	return f;
}

#if defined( USE_SOUND_MIXER )
#if !defined( _WIN32 )
	#include <fcntl.h>
#endif

/*
===========
DLE5 (R-DLE-7, AXDLEB-3): the exact-path primitives

One full OS path each: no search path, no case folding, no second root. Every failure keeps the OS's code
===========
*/
//puncho - DLE5 (R-DLE-7): the OS's code for the failure just seen, never 0
static int FS_ExplicitError()
{
#if defined( _WIN32 )
	const int err = ( int )GetLastError();
#else
	const int err = errno;
#endif
	return ( err != 0 ) ? err : -1;
}

//puncho - DLE5 (R-DLE-7): the only codes that say a path is not there: no such file, or no such directory on its way;
// denied, locked, a directory or a bad name are failures, never absence
static bool FS_ExplicitAbsent( int osError )
{
#if defined( _WIN32 )
	return osError == ERROR_FILE_NOT_FOUND || osError == ERROR_PATH_NOT_FOUND;
#else
	return osError == ENOENT;
#endif
}

#if defined( _WIN32 )
//puncho - DLE r4 (AXDLE5-1, -6): the one conversion of an exact path for the open, the delete, the rename and the folders
// below: UTF-8 to UTF-16 (a byte that is not UTF-8 refuses: U+FFFD in its place would name another file), the full path
// sized from the API's own answer (MakeWindowsLongPathW took a too-small fixed buffer's required size as success), then
// the \\?\ form (\\?\UNC\ for a share). NULL with the OS's code on any failure; the caller frees the result
static wchar_t* FS_ExplicitWidePath( const char* OSPath, int& osError )
{
	osError = 0;
	if( OSPath == NULL || OSPath[ 0 ] == '\0' )
	{
		osError = ERROR_INVALID_NAME;
		return NULL;
	}
	const int units = MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, OSPath, -1, NULL, 0 );
	wchar_t* given = ( units > 0 ) ? ( wchar_t* )malloc( units * sizeof( wchar_t ) ) : NULL;
	if( given == NULL || MultiByteToWideChar( CP_UTF8, MB_ERR_INVALID_CHARS, OSPath, -1, given, units ) != units )
	{
		osError = ( units > 0 && given == NULL ) ? ERROR_NOT_ENOUGH_MEMORY : FS_ExplicitError();
		free( given );
		return NULL;
	}
	for( int i = 0; given[ i ] != 0; i++ )
	{
		given[ i ] = ( given[ i ] == L'/' ) ? L'\\' : given[ i ];
	}
	// the size the full path needs, then the path itself, which must fit it: a second answer at or past the size means
	// the result changed in between (the current directory moved), and is refused rather than read short
	const DWORD need = GetFullPathNameW( given, 0, NULL, NULL );
	wchar_t* full = ( need > 0 ) ? ( wchar_t* )malloc( need * sizeof( wchar_t ) ) : NULL;
	const DWORD got = ( full != NULL ) ? GetFullPathNameW( given, need, full, NULL ) : 0;
	if( got == 0 || got >= need )
	{
		osError = ( need > 0 && full == NULL ) ? ERROR_NOT_ENOUGH_MEMORY : ( ( got == 0 ) ? FS_ExplicitError() : ERROR_INVALID_NAME );
		free( given );
		free( full );
		return NULL;
	}
	free( given );
	const bool extended = ( wcsncmp( full, L"\\\\?\\", 4 ) == 0 || wcsncmp( full, L"\\\\.\\", 4 ) == 0 );
	const bool share = !extended && wcsncmp( full, L"\\\\", 2 ) == 0;
	const wchar_t* prefix = extended ? L"" : ( share ? L"\\\\?\\UNC" : L"\\\\?\\" );
	const wchar_t* rest = share ? full + 1 : full;	// \\server\share becomes \\?\UNC\server\share
	const size_t prefixLength = wcslen( prefix );
	const size_t restLength = wcslen( rest );
	wchar_t* wPath = ( wchar_t* )malloc( ( prefixLength + restLength + 1 ) * sizeof( wchar_t ) );
	if( wPath == NULL )
	{
		osError = ERROR_NOT_ENOUGH_MEMORY;
		free( full );
		return NULL;
	}
	memcpy( wPath, prefix, prefixLength * sizeof( wchar_t ) );
	memcpy( wPath + prefixLength, rest, ( restLength + 1 ) * sizeof( wchar_t ) );
	free( full );
	return wPath;
}
#endif

//puncho - DLE r4 (AXDLE5-5): the missing folders on OSPath's way made one by one, never fatally: CreateOSPath's Sys_Mkdir
// ends the game on any failure but "already there", so a denied folder closed it before the open could report anything.
// A folder that cannot be made and is not there returns false with the OS's code; the path is copied into a growing
// string, never a fixed buffer (AXDLE5-6)
static bool FS_CreateExplicitParents( const char* OSPath, int& osError )
{
	osError = 0;
	idStr path = OSPath;
	path.BackSlashesToSlashes();
	// a share's server and share names (and the drive of an extended path) are never made: the first folder is the one
	// after them
	int first = 1;
	if( path.Length() > 2 && path[ 0 ] == '/' && path[ 1 ] == '/' )
	{
		first = path.Length();
		for( int i = 2, separators = 0; i < path.Length(); i++ )
		{
			if( path[ i ] == '/' && ++separators == 2 )
			{
				first = i + 1;
				break;
			}
		}
	}
	for( int i = first; i < path.Length(); i++ )
	{
		if( path[ i ] != '/' || ( i == 2 && path[ 1 ] == ':' ) )
		{
			continue;	// not a separator, or the one after a drive letter: "C:" is never made
		}
		const idStr dir( path.c_str(), 0, i );
#if defined( _WIN32 )
		wchar_t* wDir = FS_ExplicitWidePath( dir.c_str(), osError );
		if( wDir == NULL )
		{
			return false;
		}
		const bool made = ( CreateDirectoryW( wDir, NULL ) != 0 );
		const int makeError = made ? 0 : FS_ExplicitError();
		const DWORD attributes = made ? 0 : GetFileAttributesW( wDir );
		free( wDir );
		if( !made && ( attributes == INVALID_FILE_ATTRIBUTES || ( attributes & FILE_ATTRIBUTE_DIRECTORY ) == 0 ) )
		{
			osError = makeError;	// a share or drive root refuses creation but is there: only a folder still missing fails
			return false;
		}
#else
		struct stat buf;
		if( mkdir( dir.c_str(), 0777 ) != 0 )
		{
			const int makeError = FS_ExplicitError();
			if( stat( dir.c_str(), &buf ) != 0 || !S_ISDIR( buf.st_mode ) )
			{
				osError = makeError;
				return false;
			}
		}
#endif
	}
	return true;
}

//puncho - DLE5 (R-DLE-7, AXDLEB-3): one exact path opened for reading, or created for writing only where nothing is
// (CREATE_NEW, O_EXCL: a file already there is never opened or truncated); NULL with the OS's code on any failure
static idFileHandle FS_OpenExplicitExact( const char* OSPath, bool createNew, int& osError )
{
	osError = 0;
#if defined( _WIN32 )
	//puncho - DLE r4 (AXDLE5-1, -6): the exact-path conversion the delete and the rename share
	wchar_t* wPath = FS_ExplicitWidePath( OSPath, osError );
	if( wPath == NULL )
	{
		return NULL;
	}
	HANDLE h = CreateFileW( wPath, createNew ? ( GENERIC_READ | GENERIC_WRITE ) : GENERIC_READ, FILE_SHARE_READ, NULL,
							createNew ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL );
	if( h == INVALID_HANDLE_VALUE )
	{
		osError = FS_ExplicitError();
	}
	else if( createNew )
	{
		FS_DirListWritten( OSPath );
	}
	free( wPath );
	return ( h == INVALID_HANDLE_VALUE ) ? NULL : h;
#else
	if( createNew )
	{
		const int fd = open( OSPath, O_WRONLY | O_CREAT | O_EXCL, 0666 );
		if( fd < 0 )
		{
			osError = FS_ExplicitError();
			return NULL;
		}
		FILE* fp = fdopen( fd, "wb" );
		if( fp == NULL )
		{
			osError = FS_ExplicitError();
			close( fd );
			unlink( OSPath );	// the file this call created, and only it
		}
		return fp;
	}
	struct stat buf;
	if( stat( OSPath, &buf ) == -1 )
	{
		osError = FS_ExplicitError();
		return NULL;
	}
	if( !S_ISREG( buf.st_mode ) )
	{
		osError = EISDIR;
		return NULL;
	}
	FILE* fp = fopen( OSPath, "rb" );
	if( fp == NULL )
	{
		osError = FS_ExplicitError();
	}
	return fp;
#endif
}

//puncho - DLE5 (R-DLE-7, AXDLEB-3): one exact file deleted; a directory is refused by the OS call itself
static bool FS_RemoveExplicitExact( const char* OSPath, int& osError )
{
	osError = 0;
#if defined( _WIN32 )
	wchar_t* wPath = FS_ExplicitWidePath( OSPath, osError );	//puncho - DLE r4 (AXDLE5-1): the open's conversion
	if( wPath == NULL )
	{
		return false;
	}
	const bool removed = ( DeleteFileW( wPath ) != 0 );
	if( !removed )
	{
		osError = FS_ExplicitError();
	}
	free( wPath );
	return removed;
#else
	const bool removed = ( unlink( OSPath ) == 0 );
	if( !removed )
	{
		osError = FS_ExplicitError();
	}
	return removed;
#endif
}

//puncho - DLE r4 (AXDLE5-1, -2): one exact rename through the open's conversion (RenameFile's MoveFileEx is the ANSI
// MoveFileExA: on a non-UTF-8 code page the same bytes name another folder, whose file it replaced). 'replace' false is
// a no-replace rename: MoveFileExW without MOVEFILE_REPLACE_EXISTING, link and unlink on POSIX (rename replaces), so a
// file that appeared at toOSPath since the caller last looked refuses it. A writer that replaces an existing file
// still races an independent writer of that file between its last look and the rename: a documented limit (DLE7)
static bool FS_RenameExplicitExact( const char* fromOSPath, const char* toOSPath, bool replace, int& osError )
{
	osError = 0;
#if defined( _WIN32 )
	wchar_t* wFrom = FS_ExplicitWidePath( fromOSPath, osError );
	if( wFrom == NULL )
	{
		return false;
	}
	wchar_t* wTo = FS_ExplicitWidePath( toOSPath, osError );
	if( wTo == NULL )
	{
		free( wFrom );
		return false;
	}
	const bool renamed = ( MoveFileExW( wFrom, wTo, replace ? MOVEFILE_REPLACE_EXISTING : 0 ) != 0 );
	if( !renamed )
	{
		osError = FS_ExplicitError();
	}
	else
	{
		FS_DirListWritten( toOSPath );
	}
	free( wFrom );
	free( wTo );
	return renamed;
#else
	if( replace )
	{
		const bool renamed = ( rename( fromOSPath, toOSPath ) == 0 );
		if( !renamed )
		{
			osError = FS_ExplicitError();
		}
		return renamed;
	}
	if( link( fromOSPath, toOSPath ) != 0 )
	{
		osError = FS_ExplicitError();
		return false;
	}
	unlink( fromOSPath );	// the destination holds the file now; a temp name left behind is only a second link
	return true;
#endif
}

//puncho - DLE r5 (AXDLEBR3-2): the opened file as the file system names it, so two names are the same file exactly when
// the file system says so (case, short names, links and a case-sensitive folder resolved by it, not by a string compare):
// the handle's final path as UTF-8 (the exact calls' encoding) on Windows, realpath on POSIX; "" when it cannot be had
#if defined( _WIN32 ) && !defined( WC_ERR_INVALID_CHARS )
	#define WC_ERR_INVALID_CHARS	0x00000080	// winnls.h's, declared only from WINVER 0x0600 (every Windows this runs on)
#endif
static void FS_ExplicitFinalPath( idFileHandle o, const char* OSPath, idStr& physical )
{
	physical.Clear();
#if defined( _WIN32 )
	( void )OSPath;
	const DWORD need = GetFinalPathNameByHandleW( o, NULL, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS );
	wchar_t* wide = ( need > 0 ) ? ( wchar_t* )malloc( ( need + 1 ) * sizeof( wchar_t ) ) : NULL;
	const DWORD got = ( wide != NULL ) ? GetFinalPathNameByHandleW( o, wide, need + 1, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS ) : 0;
	if( got > 0 && got <= need )
	{
		const int bytes = WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, NULL, 0, NULL, NULL );
		char* utf8 = ( bytes > 0 ) ? ( char* )malloc( bytes ) : NULL;
		if( utf8 != NULL && WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, utf8, bytes, NULL, NULL ) == bytes )
		{
			physical = utf8;
		}
		free( utf8 );
	}
	free( wide );
#else
	( void )o;
	char* resolved = realpath( OSPath, NULL );
	if( resolved != NULL )
	{
		physical = resolved;
		free( resolved );
	}
#endif
}

/*
===========
idFileSystemLocal::OpenExplicitFileReadStatus
===========
*/
idFile* idFileSystemLocal::OpenExplicitFileReadStatus( const char* OSPath, bool& absent, int& osError )
{
	absent = false;
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::OpenExplicitFileReadStatus: %s\n", OSPath );
	}

	idFileHandle o = FS_OpenExplicitExact( OSPath, false, osError );
	if( o == NULL )
	{
		absent = FS_ExplicitAbsent( osError );
		return NULL;
	}
	idFile_Permanent* f = new( TAG_IDFILE ) idFile_Permanent();
	f->o = o;
	f->name = OSPath;
	FS_ExplicitFinalPath( o, OSPath, f->fullPath );	//puncho - DLE r5 (AXDLEBR3-2): the opened file's own name
	f->mode = ( 1 << FS_READ );
	f->handleSync = false;
	f->fileSize = DirectFileLength( f->o );

	return f;
}

/*
===========
idFileSystemLocal::OpenExplicitFileWriteNew
===========
*/
idFile* idFileSystemLocal::OpenExplicitFileWriteNew( const char* OSPath, int& osError )
{
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::OpenExplicitFileWriteNew: %s\n", OSPath );
	}

	//puncho - DLE r4 (AXDLE5-5, -6): the missing folders made without a fatal error or a fixed-size copy of the path
	if( !FS_CreateExplicitParents( OSPath, osError ) )
	{
		return NULL;
	}
	idFileHandle o = FS_OpenExplicitExact( OSPath, true, osError );
	if( o == NULL )
	{
		return NULL;
	}
	idFile_Permanent* f = new( TAG_IDFILE ) idFile_Permanent();
	f->o = o;
	f->name = OSPath;
	f->fullPath = OSPath;
	f->mode = ( 1 << FS_WRITE );
	f->handleSync = false;
	f->fileSize = 0;

	return f;
}

/*
===========
idFileSystemLocal::RemoveExplicitFile
===========
*/
bool idFileSystemLocal::RemoveExplicitFile( const char* OSPath, int& osError )
{
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::RemoveExplicitFile: %s\n", OSPath );
	}

	return FS_RemoveExplicitExact( OSPath, osError );
}

/*
===========
idFileSystemLocal::RenameExplicitFile
===========
*/
//puncho - DLE r4 (AXDLE5-1, -2): the sound editor's publication, Save Map's and Save Definition's alike
bool idFileSystemLocal::RenameExplicitFile( const char* fromOSPath, const char* toOSPath, bool replace, int& osError )
{
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::RenameExplicitFile: %s -> %s%s\n", fromOSPath, toOSPath, replace ? "" : " (no replace)" );
	}

	const bool renamed = FS_RenameExplicitExact( fromOSPath, toOSPath, replace, osError );
	if( renamed && layerNames.Num() > 1 )
	{
		ClearLayerSets();	// as RemoveFile does: a name may have appeared in a layer, the next query lists them afresh
	}
	return renamed;
}
#endif // USE_SOUND_MIXER

/*
===========
idFileSystemLocal::OpenFileAppend
===========
*/
idFile* idFileSystemLocal::OpenFileAppend( const char* relativePath, bool sync, const char* basePath )
{

	const char* path;
	idStr OSpath;
	idFile_Permanent* f;

	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}

	path = cvarSystem->GetCVarString( basePath );
	if( !path[0] )
	{
		path = fs_savepath.GetString();
	}

	OSpath = BuildOSPath( path, gameFolder, relativePath );
	CreateOSPath( OSpath );

	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::OpenFileAppend: %s\n", OSpath.c_str() );
	}

	f = new( TAG_IDFILE ) idFile_Permanent();
	f->o = OpenOSFile( OSpath, FS_APPEND );
	if( !f->o )
	{
		delete f;
		return NULL;
	}
	f->name = relativePath;
	f->fullPath = OSpath;
	f->mode = ( 1 << FS_WRITE ) + ( 1 << FS_APPEND );
	f->handleSync = sync;
	f->fileSize = DirectFileLength( f->o );

	//puncho - DR-216: Windows append handles start at byte zero.
	if( f->Seek( 0, FS_SEEK_END ) != 0 )
	{
		delete f;
		return NULL;
	}

	if( layerNames.Num() > 1 )	//puncho - MP-A5 (K21): the write target now holds the file
	{
		AddLayerPath( writeLayer, relativePath );
	}

	return f;
}

/*
================
idFileSystemLocal::OpenFileByMode
================
*/
idFile* idFileSystemLocal::OpenFileByMode( const char* relativePath, fsMode_t mode )
{
	if( mode == FS_READ )
	{
		return OpenFileRead( relativePath );
	}
	if( mode == FS_WRITE )
	{
		return OpenFileWrite( relativePath );
	}
	if( mode == FS_APPEND )
	{
		return OpenFileAppend( relativePath, true );
	}
	common->FatalError( "idFileSystemLocal::OpenFileByMode: bad mode" );
	return NULL;
}

/*
==============
idFileSystemLocal::CloseFile
==============
*/
void idFileSystemLocal::CloseFile( idFile* f )
{
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
	}
	delete f;
}

/*
=================
idFileSystemLocal::FindDLL
=================
*/
void idFileSystemLocal::FindDLL( const char* name, char _dllPath[ MAX_OSPATH ] )
{
	char dllName[MAX_OSPATH];
	sys->DLL_GetFileName( name, dllName, MAX_OSPATH );

	// from executable directory first - this is handy for developement
	idStr dllPath = Sys_EXEPath();
	dllPath.StripFilename();
	dllPath.AppendPath( dllName );
	idFile* dllFile = OpenExplicitFileRead( dllPath );

	if( dllFile )
	{
		dllPath = dllFile->GetFullPath();
		CloseFile( dllFile );
		dllFile = NULL;
	}
	else
	{
		dllPath = "";
	}
	idStr::snPrintf( _dllPath, MAX_OSPATH, dllPath.c_str() );
}

/*
===============
idFileSystemLocal::FindFile
===============
*/
findFile_t idFileSystemLocal::FindFile( const char* path )
{
	idFile* f = OpenFileReadFlags( path, FSFLAG_SEARCH_DIRS );
	if( f == NULL )
	{
		return FIND_NO;
	}
	delete f;
	return FIND_YES;
}

/*
===============
idFileSystemLocal::IsFolder
===============
*/
sysFolder_t idFileSystemLocal::IsFolder( const char* relativePath, const char* basePath )
{
	return Sys_IsFolder( RelativePathToOSPath( relativePath, basePath ) );
}

/*
===============
FS_GetLocalTimeSafe
===============
*/
static bool FS_GetLocalTimeSafe( struct tm& out )
{
	time_t now = 0;
	time( &now );
#if defined( _WIN32 )
	return ( localtime_s( &out, &now ) == 0 );
#else
	return ( localtime_r( &now, &out ) != NULL );
#endif
}

/*
===============
FS_IsWindowsReservedName
===============
*/
static bool FS_IsWindowsReservedName( const char* stem )
{
	if( stem == NULL || stem[0] == '\0' )
	{
		return false;
	}
	idStr base = stem;
	const int dot = base.Find( '.' );
	if( dot >= 0 )
	{
		base.CapLength( dot );
	}
	if( base.Icmp( "CON" ) == 0 || base.Icmp( "PRN" ) == 0 || base.Icmp( "AUX" ) == 0 || base.Icmp( "NUL" ) == 0 )
	{
		return true;
	}
	if( base.Length() == 4 && base[3] >= '1' && base[3] <= '9' )
	{
		if( base.Icmpn( "COM", 3 ) == 0 || base.Icmpn( "LPT", 3 ) == 0 )
		{
			return true;
		}
	}
	return false;
}

/*
===============
FS_SanitizeFilenameComponent
===============
*/
idStr FS_SanitizeFilenameComponent( const char* raw, const char* fallback, int maxLen )
{
	const char* def = ( fallback != NULL ) ? fallback : "out";
	if( maxLen < 8 )
	{
		maxLen = 8;
	}
	idStr out;
	if( raw != NULL )
	{
		bool lastUnderscore = false;
		for( const char* p = raw; *p != '\0' && out.Length() < maxLen; p++ )
		{
			const unsigned char c = ( unsigned char ) * p;
			if( ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '-' || c == '.' )
			{
				if( c == '.' && out.Length() > 0 && out[out.Length() - 1] == '.' )
				{
					continue; // never allow ".."
				}
				out.Append( ( char )c );
				lastUnderscore = false;
			}
			else if( c == '_' || c == ' ' || c == '/' || c == '\\' || c == ':' )
			{
				if( !lastUnderscore && out.Length() > 0 )
				{
					out.Append( '_' );
					lastUnderscore = true;
				}
			}
			else
			{
				// Replace any other non-portable character (wildcards, quotes, control chars, etc.)
				if( !lastUnderscore && out.Length() > 0 )
				{
					out.Append( '_' );
					lastUnderscore = true;
				}
			}
		}
	}
	// Strip leading/trailing dots, underscores, or hyphens (leading dot hides on Linux; trailing dot breaks Win32)
	while( out.Length() > 0 && ( out[0] == '.' || out[0] == '_' || out[0] == '-' ) )
	{
		out.StripLeadingOnce( out.Left( 1 ).c_str() );
	}
	while( out.Length() > 0 && ( out[out.Length() - 1] == '.' || out[out.Length() - 1] == '_' || out[out.Length() - 1] == '-' ) )
	{
		out.CapLength( out.Length() - 1 );
	}
	if( out.Length() == 0 )
	{
		out = def;
	}
	if( out.Length() > 0 && FS_IsWindowsReservedName( out.c_str() ) )
	{
		const int dot = out.Find( '.' );
		if( dot >= 0 )
		{
			out = out.Left( dot ) + "_file" + out.Mid( dot, out.Length() - dot );
		}
		else
		{
			out.Append( "_file" );
		}
	}
	return out;
}

/*
===============
FS_SanitizedGameVersion
===============
*/
idStr FS_SanitizedGameVersion()
{
	// Extract the numeric version suffix from ENGINE_VERSION (e.g. "RBDOOM 3 BFG 1.6.0" -> "v1.6.0-b1432")
	const char* ver = ENGINE_VERSION;
	const char* lastSpace = strrchr( ver, ' ' );
	const char* numPart = ( lastSpace != NULL && lastSpace[1] >= '0' && lastSpace[1] <= '9' ) ? ( lastSpace + 1 ) : ver;
	idStr clean = FS_SanitizeFilenameComponent( numPart, "dev", 32 );
	return va_str( "v%s-b%d", clean.c_str(), BUILD_NUMBER );
}

/*
===============
FS_FullGameVersion
===============
*/
idStr FS_FullGameVersion()
{
	return va_str( "%s.%d %s (%s %s)", ENGINE_VERSION, BUILD_NUMBER, BUILD_STRING, ID__DATE__, ID__TIME__ );
}

/*
===============
FS_FormatFilenameTimestamp
===============
*/
idStr FS_FormatFilenameTimestamp()
{
	struct tm t;
	if( !FS_GetLocalTimeSafe( t ) )
	{
		return "0000-00-00_00-00-00";
	}
	return va_str( "%04d-%02d-%02d_%02d-%02d-%02d",
				   t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
				   t.tm_hour, t.tm_min, t.tm_sec );
}

/*
===============
FS_FormatDisplayTimestamp
===============
*/
idStr FS_FormatDisplayTimestamp()
{
	struct tm t;
	if( !FS_GetLocalTimeSafe( t ) )
	{
		return "0000-00-00 00:00:00";
	}
	return va_str( "%04d-%02d-%02d %02d:%02d:%02d",
				   t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
				   t.tm_hour, t.tm_min, t.tm_sec );
}

/*
===============
FS_OSPathExists
===============
*/
static bool FS_OSPathExists( const char* osPath )
{
	if( osPath == NULL || osPath[0] == '\0' )
	{
		return false;
	}
#if defined( _WIN32 )
	wchar_t* wpath = MakeWindowsLongPathW( osPath );
	if( wpath == NULL )
	{
		return false;
	}
	const DWORD attr = GetFileAttributesW( wpath );
	free( wpath );
	return ( attr != INVALID_FILE_ATTRIBUTES );
#else
	return ( access( osPath, F_OK ) == 0 );
#endif
}

/*
===============
FS_BuildDebugFilePath
===============
*/
idStr FS_BuildDebugFilePath( const char* subdir, const char* prefix, const char* ext, bool uniqueSuffix, const char* basePath )
{
	const idStr cleanSubdir = FS_SanitizeFilenameComponent( subdir, "misc", 32 );
	const idStr cleanPrefix = FS_SanitizeFilenameComponent( prefix, "dump", 64 );
	const idStr cleanExt = FS_SanitizeFilenameComponent( ext, "txt", 16 );
	const idStr ts = FS_FormatFilenameTimestamp();
	const idStr ver = FS_SanitizedGameVersion();
	const char* root = ( basePath != NULL && basePath[0] != '\0' ) ? basePath : "fs_savepath";

	const idStr stem = va_str( "debug/%s/%s_%s_%s", cleanSubdir.c_str(), cleanPrefix.c_str(), ts.c_str(), ver.c_str() );
	idStr candidate = va_str( "%s.%s", stem.c_str(), cleanExt.c_str() );
	if( !uniqueSuffix || fileSystem == NULL || !fileSystem->IsInitialized() )
	{
		return candidate;
	}

	const char* osPath = fileSystem->RelativePathToOSPath( candidate.c_str(), root );
	if( !FS_OSPathExists( osPath ) )
	{
		return candidate;
	}
	for( int n = 1; n <= 999; n++ )
	{
		candidate = va_str( "%s-%03d.%s", stem.c_str(), n, cleanExt.c_str() );
		osPath = fileSystem->RelativePathToOSPath( candidate.c_str(), root );
		if( !FS_OSPathExists( osPath ) )
		{
			return candidate;
		}
	}
	return candidate;
}

/*
===============
FS_WriteDebugFileHeader
===============
*/
void FS_WriteDebugFileHeader( idFile* file, const char* commentPrefix )
{
	if( file == NULL )
	{
		return;
	}
	const char* pfx = ( commentPrefix != NULL ) ? commentPrefix : "";
	const idStr ver = FS_FullGameVersion();
	const idStr ts = FS_FormatDisplayTimestamp();
	file->Printf( "%sVersion: %s\n%sTimestamp: %s\n", pfx, ver.c_str(), pfx, ts.c_str() );
}
