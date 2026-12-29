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

#include "FileSystem_local.h"
#include "PositionedIO.h"

#ifdef WIN32
	#include <io.h>	// for _read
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

unsigned int FileReadBytes();	// File.cpp; bytes read from disk (excluding legacy container reads when ENABLE_LEGACY_RESOURCES is enabled)

#if ENABLE_LEGACY_RESOURCES
extern thread_local bool fileReadContainer;	// File.cpp; ReadFromBGL sets it, and FileReadBytes leaves those reads out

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
#endif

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
}

/*
================
idFileSystemLocal::~idFileSystemLocal
================
*/
idFileSystemLocal::~idFileSystemLocal()
{
#if ENABLE_LEGACY_RESOURCES
	delete prefetchResource;
	prefetchResource = NULL;
	prefetchResourceLayer = -1;
#endif
	for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		searchpath_t& search = searchPaths[sp];
#if ENABLE_LEGACY_RESOURCES
		search.resourceFiles.DeleteContents();
		search.resourcePackIds.Clear();
#endif
		for( int i = 0; i < search.smfFiles.Num(); i++ )
		{
			idSmfContainer* smf = search.smfFiles[i];
			if( smf != NULL )
			{
				smf->Release();
			}
		}
		search.smfFiles.Clear();
	}
	searchPaths.Clear();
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
	if( !IsInitialized() )
	{
		idLib::FatalError( "Filesystem call made without initialization" );
	}

	if( !relativePath || !relativePath[0] )
	{
		idLib::Warning( "idFileSystemLocal::GetFileLength with empty name" );
		return -1;
	}

	idStrStatic< MAX_OSPATH > normPath;
	if( !FS_NormalizeVfsPath( relativePath, normPath ) )
	{
		return -1;
	}

	resolvedFile_t found = {};
	if( !FindAcrossLayers( normPath.c_str(), FSFLAG_SEARCH_DIRS, NULL, -1, found ) )
	{
		return -1;
	}

	int64 len64 = -1;
	if( found.kind == 0 )
	{
		len64 = DirectFileLength( found.handle );
		CloseOSFile( found.handle );
	}
#if ENABLE_LEGACY_RESOURCES
	else if( found.kind == 1 )
	{
		len64 = ( found.resourceEntry != NULL ) ? ( int64 )found.resourceEntry->length : -1;
	}
#endif
	else if( found.kind == 3 )
	{
		len64 = ( found.smfEntry != NULL ) ? ( int64 )found.smfEntry->uncompressedSize : -1;
	}

	if( len64 < 0 )
	{
		return -1;
	}
	return ( len64 > ( int64 )INT_MAX ) ? INT_MAX : ( int )len64;
}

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
		dwShare = FILE_SHARE_READ | FILE_SHARE_DELETE;
		dwCreate = CREATE_ALWAYS;
		dwFlags = FILE_ATTRIBUTE_NORMAL;
	}
	else if( mode == FS_READ )
	{
		dwAccess = GENERIC_READ;
		dwShare = FILE_SHARE_READ | FILE_SHARE_DELETE;
		dwCreate = OPEN_EXISTING;
		dwFlags = FILE_ATTRIBUTE_NORMAL;
	}
	else if( mode == FS_APPEND )
	{
		dwAccess = GENERIC_READ | GENERIC_WRITE;
		dwShare = FILE_SHARE_READ | FILE_SHARE_DELETE;
		dwCreate = OPEN_ALWAYS;
		dwFlags = FILE_ATTRIBUTE_NORMAL;
	}

	// RB: support paths longer than 260 characters (non-fatal on invalid UTF-8 / empty path)
	int wideErr = 0;
	wchar_t* wPath = FS_ExplicitWidePath( fileName, wideErr );
	if( !wPath )
	{
		return NULL;
	}

	fp = CreateFileW( wPath, dwAccess, dwShare, NULL, dwCreate, dwFlags, NULL );
	free( wPath );
	if( fp == INVALID_HANDLE_VALUE )
	{
		return NULL;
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
int64 idFileSystemLocal::DirectFileLength( idFileHandle o )
{
	// RB begin
#if defined(_WIN32)
	if( o == NULL )
	{
		return -1;
	}
	LARGE_INTEGER size = {};
	return GetFileSizeEx( o, &size ) ? ( int64 )size.QuadPart : -1;
#else
	if( o == NULL )
	{
		return -1;
	}
	struct stat st;
	static_assert( sizeof( st.st_size ) == 8, "64-bit off_t required" );
	if( fstat( fileno( o ), &st ) != 0 )
	{
		return -1;
	}
	return ( int64 )st.st_size;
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
	( void )_blockBuffer;
	( void )_blockBufferSize;
	if( name == NULL || *name == '\0' )
	{
		return;
	}

	manifestName = name;

	fileManifest.Clear();
	preloadList.Clear();

	EnableBackgroundCache( false );

	ReOpenCacheFiles();
	manifestName.StripPath();

#if ENABLE_LEGACY_RESOURCES
	if( UsingResourceFiles() )
	{
		AddResourceFile( va( "%s.resources", manifestName.c_str() ) );
	}
#endif

}

#if ENABLE_LEGACY_RESOURCES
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
#endif

/*
=================
idFileSystemLocal::EndLevelLoad

=================
*/
void idFileSystemLocal::EndLevelLoad()
{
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
}

// RB begin
bool idFileSystemLocal::InProductionMode()
{
	//return fs_resourceLoadPriority.GetBool() && ( resourceFiles.Num() > 0 ) || ( com_productionMode.GetInteger() != 0 );

	return ( com_productionMode.GetInteger() != 0 );
}
// RB end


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
FS_IsOSPath
========================
*/
bool FS_IsOSPath( const char* path )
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
	if( FS_IsOSPath( relativePath ) )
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
	if( FS_IsOSPath( relativePath ) )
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
		int wideErr = 0;
		wchar_t* wPath = FS_ExplicitWidePath( OSPath.c_str(), wideErr );
		if( wPath != NULL )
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
	int wideErr = 0;
	wchar_t* wPath = FS_ExplicitWidePath( OSPath.c_str(), wideErr );
	if( wPath != NULL )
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
	if( removed )
	{
		if( layerNames.Num() > 1 )
		{
			ClearLayerSets();
		}
		BumpSearchPathGeneration();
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
	bool removed = false;
	if( fs_savepath.GetString()[0] )
	{
		const bool saveRemoved = Sys_Rmdir( BuildOSPath( fs_savepath.GetString(), relativePath ) );
		success &= saveRemoved;
		removed = removed || saveRemoved;
	}
	const bool baseRemoved = Sys_Rmdir( BuildOSPath( fs_basepath.GetString(), relativePath ) );
	success &= baseRemoved;
	removed = removed || baseRemoved;
	if( removed )
	{
		BumpSearchPathGeneration();
	}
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
	// it from the journal file (skip journal playback when buffer == NULL stat query!)
	const size_t relPathLen = strlen( relativePath );
	isConfig = ( relPathLen >= 4u && idStr::Icmp( relativePath + relPathLen - 4u, ".cfg" ) == 0 );
	if( isConfig && buffer != NULL && eventLoop && eventLoop->JournalLevel() == 2 )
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
		buf = ( byte* )Mem_ClearedAlloc( ( size_t )len + 1u, TAG_IDFILE );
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

	// Fast zero-allocation stat path when buffer == NULL (honors fs_resourceLoadPriority, does not consume Prefetch)
	if( buffer == NULL )
	{
		idStrStatic< MAX_OSPATH > normPath;
		if( !FS_NormalizeVfsPath( relativePath, normPath ) )
		{
			return -1;
		}
		resolvedFile_t found = {};
		if( !FindAcrossLayers( normPath.c_str(), FSFLAG_SEARCH_DIRS, NULL, -1, found ) )
		{
			return -1;
		}
		int64 len64 = -1;
		ID_TIME_T ts = FILE_NOT_FOUND_TIMESTAMP;
		if( found.kind == 0 )
		{
			len64 = DirectFileLength( found.handle );
			if( timestamp != NULL )
			{
				ts = Sys_FileTimeStamp( found.handle );
			}
			CloseOSFile( found.handle );
		}
#if ENABLE_LEGACY_RESOURCES
		else if( found.kind == 1 )
		{
			len64 = ( found.resourceEntry != NULL ) ? ( int64 )found.resourceEntry->length : -1;
			ts = 0;
		}
#endif
		else if( found.kind == 3 )
		{
			len64 = ( found.smfEntry != NULL ) ? ( int64 )found.smfEntry->uncompressedSize : -1;
			ts = ( found.smfEntry != NULL ) ? ( ID_TIME_T )found.smfEntry->timestamp : FILE_NOT_FOUND_TIMESTAMP;
		}

		if( len64 < 0 )
		{
			return -1;
		}
		if( timestamp != NULL )
		{
			*timestamp = ts;
		}
		return ( len64 > ( int64 )INT_MAX ) ? INT_MAX : ( int )len64;
	}

	// look for it in the filesystem or pack files
	f = OpenFileRead( relativePath, true );
	if( f == NULL )
	{
		*buffer = NULL;
		return -1;
	}
	const int64 len64 = f->Length64();
	if( len64 < 0 || ( uint64 )len64 > SMF_MAX_MEMORY_ENTRY_BYTES )
	{
		CloseFile( f );
		*buffer = NULL;
		return -1;
	}
	len = ( int )len64;

	if( timestamp )
	{
		*timestamp = f->Timestamp();
	}

	loadCount++;
	loadStack++;

	buf = ( byte* )Mem_ClearedAlloc( ( size_t )len + 1u, TAG_IDFILE );
	*buffer = buf;

	if( len > 0 )
	{
		f->Read( buf, len );
	}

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
	int oldErr = 0;
	int newErr = 0;
	wchar_t* wOldPath = FS_ExplicitWidePath( oldOSPath.c_str(), oldErr );
	wchar_t* wNewPath = ( wOldPath != NULL ) ? FS_ExplicitWidePath( newOSPath.c_str(), newErr ) : NULL;
	const bool success = ( wOldPath != NULL ) && ( wNewPath != NULL ) && ( MoveFileExW( wOldPath, wNewPath, MOVEFILE_REPLACE_EXISTING ) != 0 );
	const int err = success ? 0 : ( ( wOldPath == NULL ) ? oldErr : ( ( wNewPath == NULL ) ? newErr : ( int )GetLastError() ) );
	free( wOldPath );
	free( wNewPath );

	if( !success )
	{
		idLib::Warning( "RenameFile( %s, %s ) error %i", oldOSPath.c_str(), newOSPath.c_str(), err );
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

	if( success )
	{
		if( layerNames.Num() > 1 )	//puncho - MP-A5 (K21): the write target now holds the new name
		{
			AddLayerPath( writeLayer, newName );
		}
		BumpSearchPathGeneration();
	}

	return success;
}

#if ENABLE_LEGACY_RESOURCES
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
		idStr fullOSPath = BuildOSPath( search.path, search.gamedir, resourceFile );
#if !defined( _WIN32 )
		fsStat64_t exactSt;
		if( !FS_Stat64( fullOSPath.c_str(), exactSt ) )
		{
			const idStr mapsDir = BuildOSPath( search.path, search.gamedir, "maps" );
			idStrList resNames;
			FS_ListPackFiles( mapsDir.c_str(), ".resources", resNames );
			for( int ri = 0; ri < resNames.Num(); ++ri )
			{
				if( resNames[ ri ].Icmp( resourceFileName ) == 0 )
				{
					fullOSPath = BuildOSPath( search.path, search.gamedir, va( "maps/%s", resNames[ ri ].c_str() ) );
					break;
				}
			}
		}
#endif

		idResourceContainer* rc = new idResourceContainer();
		if( rc->Init( fullOSPath.c_str(), resourceFile.c_str(), true ) )
		{
			search.resourceFiles.Append( rc );
			search.resourcePackIds.Append( nextPackId++ );
			BumpSearchPathGeneration();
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

The container AddResourceFile would mount in the highest-precedence search path at the map's load, opened privately so
LocateFile(RESOLVE_PREDICTED) yields the descriptors that load will see. A container already in the search order (a map
loaded before) needs nothing: the load adds no container, so the current resolution is the load's.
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
	for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		const searchpath_t& search = searchPaths[sp];
		idStr fullOSPath = BuildOSPath( search.path, search.gamedir, resourceFile );
#if !defined( _WIN32 )
		fsStat64_t exactSt;
		if( !FS_Stat64( fullOSPath.c_str(), exactSt ) )
		{
			const idStr mapsDir = BuildOSPath( search.path, search.gamedir, "maps" );
			idStrList resNames;
			FS_ListPackFiles( mapsDir.c_str(), ".resources", resNames );
			for( int ri = 0; ri < resNames.Num(); ++ri )
			{
				if( resNames[ ri ].Icmp( name ) == 0 )
				{
					fullOSPath = BuildOSPath( search.path, search.gamedir, va( "maps/%s", resNames[ ri ].c_str() ) );
					break;
				}
			}
		}
#endif
		idResourceContainer* rc = new idResourceContainer();
		if( rc->Init( fullOSPath.c_str(), resourceFile.c_str(), true ) )
		{
			prefetchResource = rc;
			prefetchResourceLayer = search.layer;
			return;
		}
		delete rc;
	}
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
			if( idx.y < search.resourcePackIds.Num() )
			{
				search.resourcePackIds.RemoveIndex( idx.y );
			}
			BumpSearchPathGeneration();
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
#endif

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

	// RB: add all *.resources and *.smf in <dir> and <dir>/maps; warn on retired *.pk4 in <dir>
	for( int i = 0; i < 2; i++ )
	{
		idStr dirPath;
		if( i == 1 )
		{
			dirPath = BuildOSPath( path, dir, "maps" );
		}
		else
		{
			dirPath = BuildOSPath( path, dir, "" );
			if( dirPath.Length() > 0 )
			{
				dirPath.StripTrailing( PATHSEPARATOR_CHAR );
			}
		}
#ifndef TYPEINFOPROJECT
#if ENABLE_LEGACY_RESOURCES
		idStrList pakfiles;
		FS_ListPackFiles( dirPath.c_str(), ".resources", pakfiles );
		if( pakfiles.Num() > 0 )
		{
			for( int j = 0; j < pakfiles.Num(); j++ )
			{
				idStr relName = pakfiles[j];
				if( i == 1 )
				{
					relName.Insert( "maps/", 0 );
				}
				idStr fullOSPath = BuildOSPath( path, dir, relName.c_str() );

				idResourceContainer* rc = new idResourceContainer();
				if( rc->Init( fullOSPath.c_str(), relName.c_str() ) )
				{
					search.resourceFiles.Append( rc );
					search.resourcePackIds.Append( nextPackId++ );
					common->Printf( "Loaded resource file %s\n", relName.c_str() );
					//com_productionMode.SetInteger( 2 );

					resourceFilesFound = true;
				}
				else
				{
					delete rc;
				}
			}
		}
#else
		idStrList legacyRes;
		FS_ListPackFiles( dirPath.c_str(), ".resources", legacyRes );
		if( legacyRes.Num() > 0 )
		{
			if( legacyResourcesFirstDir.IsEmpty() )
			{
				legacyResourcesFirstDir = dirPath;
			}
			legacyResourcesIgnoredCount += legacyRes.Num();
		}
#endif

		// WP-SMF1: mount *.smf in <dir> and <dir>/maps
		{
			idStrList smffiles;
			FS_ListPackFiles( dirPath.c_str(), ".smf", smffiles );
			for( int j = 0; j < smffiles.Num(); j++ )
			{
				idStr relName = smffiles[j];
				if( i == 1 )
				{
					relName.Insert( "maps/", 0 );
				}
				idStr fullOSPath = BuildOSPath( path, dir, relName.c_str() );
				idSmfContainer* smf = new idSmfContainer();
				const uint32 assignedPackId = nextPackId++;
				if( smf->Init( fullOSPath.c_str(), relName.c_str(), assignedPackId ) )
				{
					search.smfFiles.Append( smf );
					common->Printf( "Loaded SMF file %s (%u files)\n", relName.c_str(), smf->GetNumEntries() );
					smfFilesFound = true;

					// Edition hints honored from layer-0 packs ONLY
					if( layer == 0 )
					{
						const uint16_t packFlags = smf->GetPackFlags();
						if( ( packFlags & SMF_FLAG_EDITION_D3_2004 ) != 0u )
						{
							doom2004Found = true;
							common->Warning( "Doom 3 2004 Edition detected (SMF layer-0 flag)\n" );
						}
						if( ( packFlags & SMF_FLAG_EDITION_D3_2019 ) != 0u )
						{
							doom2019Found = true;
						}
						if( ( packFlags & SMF_FLAG_RESOURCE_BUILD ) != 0u )
						{
							resourceBuildSmfFound = true;
						}
					}
				}
				else
				{
					smf->Release();
				}
			}
		}

		// WP-SMF2: .pk4 support retired; track legacy .pk4 files in <dir> for a single summary warning in Startup()
		if( i == 0 )
		{
			idStrList legacyPk4s;
			FS_ListPackFiles( dirPath.c_str(), ".pk4", legacyPk4s );
			if( legacyPk4s.Num() > 0 )
			{
				if( legacyPk4FirstDir.IsEmpty() )
				{
					legacyPk4FirstDir = dirPath;
				}
				legacyPk4IgnoredCount += legacyPk4s.Num();
			}
		}
#endif
	}
	// RB end

	BumpSearchPathGeneration();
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
#if !ENABLE_LEGACY_RESOURCES
	legacyResourcesIgnoredCount = 0;
	legacyResourcesFirstDir.Clear();
#endif
	legacyPk4IgnoredCount = 0;
	legacyPk4FirstDir.Clear();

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

#if !ENABLE_LEGACY_RESOURCES
	if( legacyResourcesIgnoredCount > 0 )
	{
		common->Warning( "Ignoring %d legacy .resources archive(s) (e.g. in '%s'): legacy .resources support is disabled in this build. Migrate with: smfpack repack <src_dir> <dst_dir> --include-video",
						 legacyResourcesIgnoredCount, legacyResourcesFirstDir.c_str() );
	}
#endif
	if( legacyPk4IgnoredCount > 0 )
	{
		common->Warning( "Ignoring %d legacy .pk4 archive(s) (e.g. in '%s'): .pk4 support has been retired. Migrate with: smfpack repack <src_dir> <dst_dir> --include-video",
						 legacyPk4IgnoredCount, legacyPk4FirstDir.c_str() );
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

#if ENABLE_LEGACY_RESOURCES
	cmdSystem->AddCommand( "buildGame", BuildGame_f, CMD_FL_SYSTEM, "builds game pak files" );
	cmdSystem->AddCommand( "writeResourceFile", WriteResourceFile_f, CMD_FL_SYSTEM, "writes a .resources file from a supplied manifest" );
	cmdSystem->AddCommand( "extractResourceFile", ExtractResourceFile_f, CMD_FL_SYSTEM, "extracts to the supplied resource file to the supplied path" );
	cmdSystem->AddCommand( "updateResourceFile", UpdateResourceFile_f, CMD_FL_SYSTEM, "updates or appends the supplied files in the supplied resource file" );

	cmdSystem->AddCommand( "generateResourceCRCs", GenerateResourceCRCs_f, CMD_FL_SYSTEM, "Generates CRC checksums for all the resource files." );
#endif
	cmdSystem->AddCommand( "listModConflicts", ListModConflicts_f, CMD_FL_SYSTEM, "lists every file that more than one content layer holds" );	//puncho - MP-A5 (K43)
	cmdSystem->AddCommand( "smfSelfTest", SmfSelfTest_f, CMD_FL_SYSTEM, "runs SMF1 runtime VFS, LZ4, listing, and Restart self-tests" );
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "fs_traceOpens", FS_TraceOpens_f, CMD_FL_SYSTEM, "trace every read open and resolve to a file under fs_savepath; no argument ends the trace" );	//puncho - P2b.1.0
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

	// RB: check for Doom 3 2019 Edition (evaluated at end of Startup() so Restart() re-evaluates cleanly)
	if( !doom2019Found && ReadFile( "generated/images/ui/assets/guicursor_hand_xbone_a#__0200.bimage", NULL, NULL ) > 0 )
	{
		doom2019Found = true;
	}

	BumpSearchPathGeneration();

	common->Printf( "file system initialized.\n" );
	common->Printf( "--------------------------------------\n" );
}

static void FS_FatalMissingDefaultCfg( bool legacyPk4sIgnored )
{
#if !ENABLE_LEGACY_RESOURCES
	( void )legacyPk4sIgnored;
	common->FatalError( "Couldn't load default.cfg\n"
		"This build uses .smf outer packs (legacy .resources/.pk4 support is disabled).\n"
		"Migrate retail/legacy assets with:\n"
		"  smfpack repack <src_dir> <dst_dir> --include-video" );
#else
	if( legacyPk4sIgnored )
	{
		common->FatalError( "Couldn't load default.cfg\n"
			"Legacy .pk4 archives were ignored (.pk4 support has been retired).\n"
			"Migrate retail/legacy assets with:\n"
			"  smfpack repack <src_dir> <dst_dir> --include-video" );
	}
	else
	{
		common->FatalError( "Couldn't load default.cfg" );
	}
#endif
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

	// if we can't find default.cfg, assume that the paths are
	// busted and error out now, rather than getting an unreadable
	// graphics screen when the font fails to load
	// Dedicated servers can run with no outside files at all
	if( ReadFile( "default.cfg", NULL, NULL ) <= 0 )
	{
		FS_FatalMissingDefaultCfg( legacyPk4IgnoredCount > 0 );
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
		FS_FatalMissingDefaultCfg( legacyPk4IgnoredCount > 0 );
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
	if( reloading )
	{
		Prefetch_Clear();
	}
	else
	{
		Prefetch_Shutdown();
	}
#if ENABLE_LEGACY_RESOURCES
	ReleasePrefetchResource();
#endif

#if !defined( ID_RETAIL )
	//puncho - P2b.1.0 / WP-SMF1 (P3-B4): execute FS_TraceOpens_f strictly BEFORE clearing searchPaths
	cmdSystem->RemoveCommand( "fs_traceOpens" );
	FS_TraceOpens_f( idCmdArgs() );
#endif

	gameFolder.Clear();

	for( int sp = fileSystemLocal.searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		searchpath_t& search = fileSystemLocal.searchPaths[sp];
#if ENABLE_LEGACY_RESOURCES
		search.resourceFiles.DeleteContents();
		search.resourcePackIds.Clear();
#endif
		for( int i = 0; i < search.smfFiles.Num(); i++ )
		{
			idSmfContainer* smf = search.smfFiles[i];
			if( smf != NULL )
			{
				if( smf->GetRefCount() > 1u )
				{
					idLib::Warning( "idFileSystemLocal::Shutdown: SMF pack '%s' still has %u active streaming handle(s)",
									smf->GetFileName(), smf->GetRefCount() - 1u );
				}
				smf->Release();
			}
		}
		search.smfFiles.Clear();
	}

	searchPaths.Clear();
	layerNames.Clear();
	manifestName.Clear();
	fileManifest.Clear();
	preloadList.Clear();
	if( reloading )
	{
		ClearLayerSets();
	}
	else
	{
		FreeLayerSets();
	}
	BumpSearchPathGeneration();

	smfFilesFound = false;
#if ENABLE_LEGACY_RESOURCES
	resourceFilesFound = false;
#else
	legacyResourcesIgnoredCount = 0;
	legacyResourcesFirstDir.Clear();
#endif
	legacyPk4IgnoredCount = 0;
	legacyPk4FirstDir.Clear();
	resourceBuildSmfFound = false;
	doom2004Found = false;
	doom2019Found = false;
	nextPackId = 1;

	cmdSystem->RemoveCommand( "path" );
	cmdSystem->RemoveCommand( "dir" );
	cmdSystem->RemoveCommand( "dirtree" );
	cmdSystem->RemoveCommand( "touchFile" );
	cmdSystem->RemoveCommand( "touchFileList" );
#if ENABLE_LEGACY_RESOURCES
	cmdSystem->RemoveCommand( "buildGame" );
	cmdSystem->RemoveCommand( "writeResourceFile" );
	cmdSystem->RemoveCommand( "extractResourceFile" );
	cmdSystem->RemoveCommand( "updateResourceFile" );
	cmdSystem->RemoveCommand( "generateResourceCRCs" );
#endif
	cmdSystem->RemoveCommand( "listModConflicts" );
	cmdSystem->RemoveCommand( "smfSelfTest" );
}

/*
================
idFileSystemLocal::ReloadSmfPack

Hot-reloads (or mounts) a single .smf pack file in place under fs_basepath/<gameDir>.
Existing open idFile_InSmf streaming handles keep the old container alive via intrusive
reference counting until closed.
================
*/
bool idFileSystemLocal::ReloadSmfPack( const char* packFileName, const char* gameDir )
{
	if( !IsInitialized() )
	{
		common->Warning( "idFileSystemLocal::ReloadSmfPack: filesystem not initialized" );
		return false;
	}
	if( packFileName == NULL || packFileName[ 0 ] == '\0' )
	{
		common->Warning( "idFileSystemLocal::ReloadSmfPack: empty packFileName" );
		return false;
	}

	// Drain any background prefetch work before swapping mounted SMF containers.
	Prefetch_Clear();

	const char* targetGameDir = NULL;
	if( gameDir != NULL && gameDir[ 0 ] != '\0' )
	{
		targetGameDir = gameDir;
	}
	else if( fs_game.GetString()[ 0 ] != '\0' )
	{
		targetGameDir = fs_game.GetString();
	}
	else
	{
		targetGameDir = BASE_GAMEDIR;
	}

	const char* basePath = fs_basepath.GetString();
	int matchSp = -1;
	for( int sp = 0; sp < searchPaths.Num(); sp++ )
	{
		const bool pathMatch = ( searchPaths[ sp ].path.Cmp( basePath ) == 0 ||
								 idStr::IcmpPath( searchPaths[ sp ].path.c_str(), basePath ) == 0 );
		if( pathMatch && searchPaths[ sp ].gamedir.Icmp( targetGameDir ) == 0 )
		{
			matchSp = sp;
			break;
		}
	}
	if( matchSp < 0 )
	{
		common->Warning( "idFileSystemLocal::ReloadSmfPack: search path not found for '%s' / '%s'",
						 basePath, targetGameDir );
		return false;
	}

	searchpath_t& search = searchPaths[ matchSp ];
	const idStr fullOSPath = BuildOSPath( search.path, search.gamedir, packFileName );

	idSmfContainer* newSmf = new idSmfContainer();
	const uint32 assignedPackId = nextPackId++;
	if( !newSmf->Init( fullOSPath.c_str(), packFileName, assignedPackId ) )
	{
		newSmf->Release();
		common->Warning( "idFileSystemLocal::ReloadSmfPack: failed to load '%s'", fullOSPath.c_str() );
		return false;
	}

	bool replaced = false;
	for( int i = 0; i < search.smfFiles.Num(); i++ )
	{
		if( idStr::Icmp( search.smfFiles[ i ]->GetFileName(), packFileName ) == 0 )
		{
			idSmfContainer* oldSmf = search.smfFiles[ i ];
			search.smfFiles[ i ] = newSmf;
			oldSmf->Release();
			replaced = true;
			break;
		}
	}

	if( !replaced )
	{
		// Insert in sorted lexicographical filename order matching AddGameDirectory (root *.smf before maps/*.smf)
		const bool newIsMapPack = ( idStr::FindChar( packFileName, '/' ) >= 0 || idStr::FindChar( packFileName, '\\' ) >= 0 );
		int insertIdx = search.smfFiles.Num();
		for( int i = 0; i < search.smfFiles.Num(); i++ )
		{
			const char* curName = search.smfFiles[ i ]->GetFileName();
			const bool curIsMapPack = ( idStr::FindChar( curName, '/' ) >= 0 || idStr::FindChar( curName, '\\' ) >= 0 );
			if( newIsMapPack != curIsMapPack )
			{
				if( !newIsMapPack && curIsMapPack )
				{
					insertIdx = i;
					break;
				}
				continue;
			}
			if( idStr::IcmpPath( packFileName, curName ) < 0 )
			{
				insertIdx = i;
				break;
			}
		}
		search.smfFiles.Insert( newSmf, insertIdx );
	}

	if( search.layer == 0 )
	{
		const uint16_t packFlags = newSmf->GetPackFlags();
		if( ( packFlags & SMF_FLAG_EDITION_D3_2004 ) != 0u )
		{
			doom2004Found = true;
		}
		if( ( packFlags & SMF_FLAG_EDITION_D3_2019 ) != 0u )
		{
			doom2019Found = true;
		}
		if( ( packFlags & SMF_FLAG_RESOURCE_BUILD ) != 0u )
		{
			resourceBuildSmfFound = true;
		}
	}

	smfFilesFound = true;
	ClearLayerSets();
	BumpSearchPathGeneration();

	common->Printf( "Reloaded SMF file %s (%u files)\n", packFileName, newSmf->GetNumEntries() );
	return true;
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
