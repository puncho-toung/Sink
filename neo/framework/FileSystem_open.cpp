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

#include <time.h>

#if !defined( _WIN32 )
	#if !__MACH__ && __MWERKS__
		#include <types.h>
		#include <stat.h>
	#else
		#include <sys/types.h>
		#include <sys/stat.h>
	#endif
	#include <unistd.h>
#endif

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

struct traceOpensCleanup_t
{
	traceOpensCleanup_t() {}
	~traceOpensCleanup_t()
	{
		idFile* previous = NULL;
		{
			idScopedCriticalSection lock( traceOpensLock );
			previous = traceOpensFile;
			traceOpensFile = NULL;
			traceOpensLines = 0;
		}
		delete previous;
	}
};
static traceOpensCleanup_t	traceOpensCleanup;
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
	if( file != NULL && traceOpensFile != NULL )	// unlocked hint; re-checked under the lock
	{
		TraceOpensLine( source, path, file->Length64() );
	}
#endif
	return file;
}

#if !defined( ID_RETAIL )
/*
================
FS_TraceOpens_f

fs_traceOpens <file under fs_savepath> starts a trace, closing the one before; no argument ends it. The running trace
is closed before the next file opens, so a trace restarted under the same name never shares the file with the old
handle; a name that cannot be opened leaves tracing off
================
*/
void FS_TraceOpens_f( const idCmdArgs& args )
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
=================================================================================

Opening files

=================================================================================
*/

#if ENABLE_LEGACY_RESOURCES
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
#endif

/*
========================
FS_NormalizeVfsPath

Strips all leading '/' and '\\', rejects NULL, empty, "..", "::", and overlong paths.
========================
*/
bool FS_NormalizeVfsPath( const char* in, idStrStatic< MAX_OSPATH >& out )
{
	out.Empty();
	if( in == NULL )
	{
		return false;
	}
	while( *in == '/' || *in == '\\' )
	{
		++in;
	}
	if( in[ 0 ] == '\0' )
	{
		return false;
	}
	if( strstr( in, ".." ) != NULL || strstr( in, "::" ) != NULL )
	{
		return false;
	}
	const size_t len = strlen( in );
	if( len >= ( size_t )MAX_OSPATH )
	{
		return false;
	}
	out = in;
	return true;
}

/*
========================
idFileSystemLocal::FindSmfEntry
========================
*/
bool idFileSystemLocal::FindSmfEntry( const char* fileName, const idSmfContainer*& outContainer, int& outEntryIdx, int layer ) const
{
	outContainer = NULL;
	outEntryIdx  = -1;
	if( !UsingSmfFiles() || fileName == NULL || strchr( fileName, ':' ) != NULL )
	{
		return false;
	}

	idStrStatic< MAX_OSPATH > normPath;
	if( !FS_NormalizeVfsPath( fileName, normPath ) )
	{
		return false;
	}

	char canon[ SMF_MAX_PATH_LEN + 1u ];
	uint16_t canonLen = 0u;
	if( !SmfNormalizePath( normPath.c_str(), ( size_t )normPath.Length(), canon, sizeof( canon ), &canonLen ) )
	{
		return false;
	}

	for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
	{
		const searchpath_t& search = searchPaths[ sp ];
		if( layer >= 0 && search.layer != layer )
		{
			continue;
		}
		for( int idx = search.smfFiles.Num() - 1; idx >= 0; idx-- )
		{
			const idSmfContainer* smf = search.smfFiles[ idx ];
			const int entryIdx = smf->FindEntryCanonical( canon, canonLen );
			if( entryIdx >= 0 )
			{
				outContainer = smf;
				outEntryIdx  = entryIdx;
				return true;
			}
		}
	}
	return false;
}

/*
========================
idFileSystemLocal::GetSmfFile
========================
*/
idFile* idFileSystemLocal::GetSmfFile( const idSmfContainer* smf, int entryIdx, bool memFile, bool preferStream )
{
	if( smf == NULL || entryIdx < 0 )
	{
		return NULL;
	}
	if( fs_debugResources.GetBool() )
	{
		idLib::Printf( "SMF: loading file %s from %s\n", smf->GetEntryName( entryIdx ), smf->GetFileName() );
	}
	return smf->OpenEntry( entryIdx, memFile, preferStream );
}

#if ENABLE_LEGACY_RESOURCES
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

	if( rc.owner == NULL || rc.offset < 0 || rc.length < 0 )
	{
		return NULL;
	}

	if( memFile || rc.length < 8 * 1024 * 1024 )
	{
		if( rc.length == 0 )
		{
			idFile_Memory* mfile = new( TAG_IDFILE ) idFile_Memory( rc.filename, ( const char* )NULL, 0 );
			mfile->TakeDataOwnership( 64 );
			return mfile;
		}

		if( fs_debugResources.GetBool() )
		{
			idLib::Printf( "MEM: Allocating %05d bytes for a resource load\n", rc.length );
		}
		byte* buf = ( byte* )Mem_AllocAligned( ( size_t )rc.length, 64, TAG_IDFILE );
		if( buf == NULL )
		{
			return NULL;
		}
		const int64 got = rc.owner->ReadAt( ( uint64 )rc.offset, buf, ( size_t )rc.length, true );
		if( got != ( int64 )rc.length )
		{
			Mem_FreeAligned( buf );
			return NULL;
		}

		idFile_Memory* mfile = new( TAG_IDFILE ) idFile_Memory( rc.filename, ( const char* )buf, rc.length );
		mfile->TakeDataOwnership( 64 );
		return mfile;
	}

	return new( TAG_IDFILE ) idFile_InnerResource( rc.filename, &rc.owner->GetPositionedFile(), rc.offset, rc.length );
}
#endif


//puncho start - P2b.1.5
/*
===========
idFileSystemLocal::FindInLayer

The one search of a read: the container or directory of one layer that serves relativePath, in OpenFileReadFlags'
order (.smf, then .resources when ENABLE_LEGACY_RESOURCES is enabled, first under fs_resourceLoadPriority 1; then loose
files under FSFLAG_SEARCH_DIRS; then .smf / .resources under 0; no container under another value). It fills kind and the
container and entry only: a packed file's entry in its container's table, or a loose file opened (handle, the caller's
to open from or close) with its search path and OS path. No stat or readlink, so an open pays what OpenLayerFile always
paid. Under ENABLE_LEGACY_RESOURCES, RESOLVE_PREDICTED (LocateFile for the prefetch walk) also consults the predicted
map's private container, in the layer its load appends it to, after that layer's .smf packs and ahead of its .resources
(the load appends it newest first); the same entry is found once the load mounts it
===========
*/
bool idFileSystemLocal::FindInLayer( const char* relativePath, int searchFlags, const char* gamedir, int layer, int resolveFlags, resolvedFile_t& out, uint32* outPackId )
{
#if !ENABLE_LEGACY_RESOURCES
	( void )resolveFlags;
#endif
	const int priority = fs_resourceLoadPriority.GetInteger();
	for( int pass = 0; pass < 2; pass++ )
	{
		if( priority == ( pass == 0 ? 1 : 0 ) && ( UsingSmfFiles() || UsingResourceFiles() ) && strchr( relativePath, ':' ) == NULL )
		{
			// Precedence inside one layer: .smf > .resources
			if( UsingSmfFiles() )
			{
				char smfCanon[ SMF_MAX_PATH_LEN + 1u ];
				uint16_t smfCanonLen = 0u;
				if( SmfNormalizePath( relativePath, strlen( relativePath ), smfCanon, sizeof( smfCanon ), &smfCanonLen ) )
				{
					for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
					{
						if( searchPaths[sp].layer != layer || ( gamedir != NULL && gamedir[0] != 0 && searchPaths[sp].gamedir.Icmp( gamedir ) != 0 ) )
						{
							continue;
						}
						for( int idx = searchPaths[sp].smfFiles.Num() - 1; idx >= 0; idx-- )
						{
							const idSmfContainer* smf = searchPaths[sp].smfFiles[idx];
							const int entryIdx = smf->FindEntryCanonical( smfCanon, smfCanonLen );
							if( entryIdx >= 0 )
							{
								out.kind = 3;
								out.layer = layer;
								out.smfContainer = smf;
								out.smfEntry = &smf->GetEntry( entryIdx );
								out.smfEntryIndex = entryIdx;
								if( outPackId != NULL )
								{
									*outPackId = smf->GetPackId();
								}
								return true;
							}
						}
					}
				}
			}

#if ENABLE_LEGACY_RESOURCES
			if( UsingResourceFiles() )
			{
				// the name the container tables hash, as GetResourceCacheEntry builds it
				idStrStatic< MAX_OSPATH > canonical = relativePath;
				canonical.BackSlashesToSlashes();
				canonical.ToLower();

				if( ( resolveFlags & RESOLVE_PREDICTED ) != 0 && prefetchResource != NULL && layer == prefetchResourceLayer )
				{
					const int key = prefetchResource->cacheHash.GenerateKey( canonical, false );
					for( int index = prefetchResource->cacheHash.GetFirst( key ); index != idHashIndex::NULL_INDEX; index = prefetchResource->cacheHash.GetNext( index ) )
					{
						if( idStr::Icmp( prefetchResource->cacheTable[index].filename, canonical ) == 0 )
						{
							out.kind = 1;
							out.layer = layer;
							out.resourceEntry = &prefetchResource->cacheTable[index];
							if( outPackId != NULL )
							{
								*outPackId = 0u;
							}
							return true;
						}
					}
				}
				for( int sp = searchPaths.Num() - 1; sp >= 0; sp-- )
				{
					if( searchPaths[sp].layer != layer || ( gamedir != NULL && gamedir[0] != 0 && searchPaths[sp].gamedir.Icmp( gamedir ) != 0 ) )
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
								out.layer = layer;
								out.resourceEntry = &rc->cacheTable[index];
								if( outPackId != NULL )
								{
									*outPackId = ( idx < searchPaths[sp].resourcePackIds.Num() ) ? searchPaths[sp].resourcePackIds[idx] : 0u;
								}
								return true;
							}
						}
					}
				}
			}
#endif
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
				out.handle = OpenOSFile( netpath, FS_READ );
				if( out.handle != NULL )
				{
					const int n = Min( netpath.Length(), ( int )sizeof( out.osPath ) - 1 );
					memcpy( out.osPath, netpath.c_str(), n );
					out.osPath[n] = '\0';
					out.kind = 0;
					out.layer = layer;
					out.searchPath = sp;
					if( outPackId != NULL )
					{
						*outPackId = 0u;
					}
					return true;
				}
			}
		}
	}
	return false;
}

/*
===========
idFileSystemLocal::FindAcrossLayers
===========
*/
bool idFileSystemLocal::FindAcrossLayers( const char* relativePath, int searchFlags, const char* gamedir, int layer, resolvedFile_t& out, uint32* outPackId )
{
	if( layer >= 0 )
	{
		if( layer >= layerNames.Num() )
		{
			return false;
		}
		return FindInLayer( relativePath, searchFlags, gamedir, layer, 0, out, outPackId );
	}
	for( int l = layerNames.Num() - 1; l >= 0; --l )
	{
		if( FindInLayer( relativePath, searchFlags, gamedir, l, 0, out, outPackId ) )
		{
			return true;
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
	out.layer = found.layer;
	if( found.kind == 3 )
	{
		const idSmfContainer* smf = found.smfContainer;
		const smfEntry_t* entry = found.smfEntry;
		if( smf == NULL || entry == NULL ) { return false; }
		out.kind = 3;
		out.compression = entry->compression;
		idStr::Copynz( out.osPath, smf->GetOSPath(), sizeof( out.osPath ) );
		out.offset = entry->dataOffset;
		out.length = entry->uncompressedSize;
		out.compressedSize = entry->storedSize;
		out.timestamp = ( ID_TIME_T )entry->timestamp;
		out.crc = entry->uncompressedCRC32;
		if( !smf->GetFileSizeAndTime( out.archiveSize, out.archiveTime ) ) { return false; }
		TraceOpensLine( "resolve smf", relativePath, ( int64 )out.length );
		return true;
	}
#if ENABLE_LEGACY_RESOURCES
	if( found.kind == 1 )
	{
		const idResourceCacheEntry& resource = *found.resourceEntry;
		if( resource.owner == NULL ) { return false; }
		out.kind = 1;
		idStr::Copynz( out.osPath, resource.owner->GetOSPath(), sizeof( out.osPath ) );
		out.offset = ( uint64 )resource.offset;
		out.length = ( uint64 )resource.length;
		if( !resource.owner->GetFileSizeAndTime( out.archiveSize, out.archiveTime ) ) { return false; }
		TraceOpensLine( "resolve resource", relativePath, out.length );	//puncho - P2b.1.0
		return true;
	}
#endif
	out.kind = 0;
	const int64 looseLen = DirectFileLength( found.handle );
	if( looseLen < 0 ) { return false; }
	out.length = ( uint64 )looseLen;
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
	idStrStatic< MAX_OSPATH > normPath;
	if( !FS_NormalizeVfsPath( path, normPath ) )
	{
		memset( &out, 0, sizeof( out ) );
		out.layer = -1;
		return false;
	}
	for( int layer = layerNames.Num() - 1; layer >= 0; layer-- )
	{
		resolvedFile_t found = {};
		if( FindInLayer( normPath.c_str(), searchFlags, gamedir, layer, searchFlags & RESOLVE_PREDICTED, found ) )
		{
			const bool identified = FillIdentity( normPath.c_str(), found, out );
			if( found.kind == 0 )
			{
				CloseOSFile( found.handle );
			}
			return identified;
		}
	}
	TraceOpensLine( "resolve miss", normPath.c_str(), 0 );	//puncho - P2b.1.0
	memset( &out, 0, sizeof( out ) );
	out.layer = -1;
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

	idStrStatic< MAX_OSPATH > normPath;
	if( !FS_NormalizeVfsPath( relativePath, normPath ) )
	{
		return NULL;
	}
	relativePath = normPath.c_str();

	if( fs_debug.GetBool() )
	{
		idLib::Printf( "FILE DEBUG: opening %s\n", relativePath );
	}

	assert( !Prefetch_IsWorker() );

	//puncho start - MP-A5 (K21a): files are served layer by layer, top down, so a packed file in a higher layer beats
	// a loose copy in a lower one; with one layer this is the single search of every path
	resolvedFile_t found = {};
	int layer = layerNames.Num() - 1;
	while( layer >= 0 && !FindInLayer( relativePath, searchFlags, gamedir, layer, 0, found ) )
	{
		layer--;
	}
	//puncho end

	//puncho start - P2b.1.5: while a load is served from the prefetch store, a path it holds ready takes the identity
	// of what this search found, and Prefetch_Take serves its bytes only when they are what the walk read: one search
	// either way, and no identity work for any other open (at com_prefetch 0 an open pays the one branch)
	if( prefetchServing && !fs_buildResources.GetBool() && !fs_copyfiles.GetBool() && ( searchFlags & FSFLAG_STREAM_PACK ) == 0 )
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
	resolvedFile_t found = {};
	if( !FindInLayer( relativePath, searchFlags, gamedir, layer, 0, found ) )
	{
		return NULL;
	}
	return OpenResolvedFile( relativePath, searchFlags, allowCopyFiles, found );
}

/*
===========
idFileSystemLocal::RecordManifestPath

Records an opened relative path into fileManifest when fs_buildResources is active.
Shared across loose and .smf opens (without indexing searchPaths or invoking CopyFile).
===========
*/
void idFileSystemLocal::RecordManifestPath( const char* inPath )
{
	if( inPath == NULL || inPath[ 0 ] == '\0' )
	{
		return;
	}
	idStrStatic< MAX_OSPATH > relPath = FS_IsOSPath( inPath ) ? OSPathToRelativePath( inPath ) : inPath;
	relPath.BackSlashesToSlashes();
	relPath.ToLower();

	if( IsSoundSample( relPath ) )
	{
		idStrStatic< MAX_OSPATH > samplePath = relPath;
		samplePath.SetFileExtension( "idwav" );
		if( samplePath.Find( "generated/" ) == -1 )
		{
			samplePath.Insert( "generated/", 0 );
		}
		fileManifest.AddUnique( samplePath );
		if( relPath.Find( "/vo/", false ) >= 0 )
		{
			// this is vo so add the language variants
			for( int i = 0; i < Sys_NumLangs(); i++ )
			{
				const char* lang = Sys_Lang( i );
				if( idStr::Icmp( lang, ID_LANG_ENGLISH ) == 0 )
				{
					continue;
				}
				samplePath = relPath;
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
	else if( relPath.Icmpn( "guis/", 5 ) == 0 )
	{
		// this is a gui so add the language variants
		for( int i = 0; i < Sys_NumLangs(); i++ )
		{
			const char* lang = Sys_Lang( i );
			if( idStr::Icmp( lang, ID_LANG_ENGLISH ) == 0 )
			{
				fileManifest.Append( relPath );
				continue;
			}
			idStrStatic< MAX_OSPATH > guiPath = relPath;
			guiPath.Replace( "guis/", va( "guis/%s/", lang ) );
			fileManifest.Append( guiPath );
		}
	}
	else
	{
		// never add .amp files
		if( strstr( relPath, ".amp" ) == NULL )
		{
			fileManifest.Append( relPath );
		}
	}
}

/*
===========
idFileSystemLocal::OpenResolvedFile

The open half of a read: the file FindInLayer found, a loose one with fs_copyfiles' copy and fs_buildResources' list
===========
*/
idFile* idFileSystemLocal::OpenResolvedFile( const char* relativePath, int searchFlags, bool allowCopyFiles, const resolvedFile_t& found )
{
	if( found.kind == 3 )
	{
		idFile* f = GetSmfFile( found.smfContainer, found.smfEntryIndex,
								( searchFlags & FSFLAG_RETURN_FILE_MEM ) != 0,
								( searchFlags & FSFLAG_STREAM_PACK ) != 0 );
		if( f != NULL && allowCopyFiles && fs_buildResources.GetBool() )
		{
			RecordManifestPath( relativePath );
		}
		return TraceOpen( "smf", relativePath, f );
	}
#if ENABLE_LEGACY_RESOURCES
	if( found.kind == 1 )
	{
		return TraceOpen( "resource", relativePath, GetResourceFile( *found.resourceEntry, ( searchFlags & FSFLAG_RETURN_FILE_MEM ) != 0 ) );	//puncho - P2b.1.0
	}
#endif
	const int sp = found.searchPath;
	//puncho end

	idFile_Permanent* file = new( TAG_IDFILE ) idFile_Permanent();
	file->o = found.handle;
	file->name = relativePath;
	file->fullPath = FS_IsOSPath( relativePath ) ? relativePath : found.osPath;	//puncho - P2b.1.5: the path opened, whole
	file->mode = ( 1 << FS_READ );
	file->fileSize = DirectFileLength( file->o );
	if( fs_debug.GetInteger() )
	{
		common->Printf( "idFileSystem::OpenFileRead: %s (found in '%s/%s')\n", relativePath, searchPaths[sp].path.c_str(), searchPaths[sp].gamedir.c_str() );
	}

	// if fs_copyfiles or fs_buildResources is set
	if( allowCopyFiles )
	{
		if( fs_buildResources.GetBool() || fs_copyfiles.GetBool() )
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
				RecordManifestPath( copypath.c_str() );
			}

			if( fs_copyfiles.GetBool() )
			{
				CopyFile( file->fullPath, copypath );
			}
		}
	}

	if( searchFlags & FSFLAG_RETURN_FILE_MEM )
	{
		if( file->fileSize < 0 || file->fileSize > ( int64 )INT_MAX )
		{
			delete file;
			return NULL;
		}
		const ID_TIME_T ts = file->Timestamp();
		if( file->fileSize == 0 )
		{
			idFile_Memory* memFile = new( TAG_IDFILE ) idFile_Memory( file->name, ( const char* )NULL, 0 );
			memFile->TakeDataOwnership( 64 );
			memFile->SetTimestamp( ts );
			delete file;
			return TraceOpen( "loose", relativePath, memFile );	//puncho - P2b.1.0
		}
		const int expected = ( int )file->fileSize;
		byte* buf = ( byte* )Mem_AllocAligned( ( size_t )expected, 64, TAG_IDFILE );
		if( buf == NULL )
		{
			delete file;
			return NULL;
		}
		const int got = file->Read( ( void* )buf, expected );
		if( got != expected )
		{
			Mem_FreeAligned( buf );
			delete file;
			return NULL;
		}
		idFile_Memory* memFile = new( TAG_IDFILE ) idFile_Memory( file->name, ( const char* )buf, expected );
		memFile->TakeDataOwnership( 64 );
		memFile->SetTimestamp( ts );
		delete file;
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
	idStrStatic< MAX_OSPATH > normPath;
	if( layer < 0 || layer >= layerNames.Num() || !FS_NormalizeVfsPath( relativePath, normPath ) )
	{
		return NULL;
	}
	return OpenLayerFile( normPath.c_str(), FSFLAG_SEARCH_DIRS, true, NULL, layer );
}

/*
===========
idFileSystemLocal::LayerHoldsFile

Whether one layer holds a copy of relativePath, loose, in a .pk4, in a .smf or in a .resources. With more than one
layer every probe is a hash lookup, after one listing of the file's directory per layer; with one, whose few callers
predate the sets, a loose file is opened.
===========
*/
bool idFileSystemLocal::LayerPackHoldsFile( const char* relativePath, int layer )
{
	idStrStatic< MAX_OSPATH > normPath;
	if( !FS_NormalizeVfsPath( relativePath, normPath ) )
	{
		return false;
	}
	if( UsingSmfFiles() )
	{
		const idSmfContainer* smf = NULL;
		int entryIdx = -1;
		if( FindSmfEntry( normPath.c_str(), smf, entryIdx, layer ) )
		{
			return true;
		}
	}
#if ENABLE_LEGACY_RESOURCES
	if( UsingResourceFiles() )
	{
		idResourceCacheEntry rc;
		if( GetResourceCacheEntry( normPath.c_str(), rc, layer ) )
		{
			return true;
		}
	}
#endif
	return false;
}

void idFileSystemLocal::RegisterLayerPath( int layer, const char* relativePath )
{
	if( layerNames.Num() > 1 && layer >= 0 && layer <= MAX_MOD_LAYERS && relativePath != NULL && relativePath[ 0 ] != '\0' )
	{
		AddLayerPath( layer, relativePath );
	}
}

bool FS_LayerPackHoldsFile( const char* relativePath, int layer )
{
	return fileSystemLocal.LayerPackHoldsFile( relativePath, layer );
}

void FS_RegisterLayerPath( int layer, const char* relativePath )
{
	fileSystemLocal.RegisterLayerPath( layer, relativePath );
}

bool idFileSystemLocal::LayerHoldsFile( const char* relativePath, int layer )
{
	idStrStatic< MAX_OSPATH > normPath;
	if( !FS_NormalizeVfsPath( relativePath, normPath ) )
	{
		return false;
	}
	if( LayerPackHoldsFile( normPath.c_str(), layer ) )
	{
		return true;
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
			idFileHandle fp = OpenOSFile( BuildOSPath( searchPaths[sp].path, searchPaths[sp].gamedir, normPath.c_str() ), FS_READ );
			if( fp )
			{
				CloseOSFile( fp );
				return true;
			}
		}
		return false;
	}
	idStrStatic< MAX_OSPATH > path = normPath;
	idStrStatic< MAX_OSPATH > dir = path;
	dir.StripFilename();
	idScopedCriticalSection lock( layerSetMutex );
	ListLayerDir_Locked( layer, dir );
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
//puncho end

/*
===========
idFileSystemLocal::OpenFileRead
===========
*/
idFile* idFileSystemLocal::OpenFileRead( const char* relativePath, bool allowCopyFiles, const char* gamedir )
{
	int flags = FSFLAG_SEARCH_DIRS;
	if( relativePath != NULL )
	{
		const char* dot = strrchr( relativePath, '.' );
		if( dot != NULL &&
			( idStr::Icmp( dot, ".bik" ) == 0 ||
			  idStr::Icmp( dot, ".roq" ) == 0 ||
			  idStr::Icmp( dot, ".mp4" ) == 0 ||
			  idStr::Icmp( dot, ".webm" ) == 0 ||
			  idStr::Icmp( dot, ".ogv" ) == 0 ) )
		{
			flags |= FSFLAG_STREAM_PACK;
		}
	}
	return OpenFileReadFlags( relativePath, flags, allowCopyFiles, gamedir );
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
	BumpSearchPathGeneration();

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
	#include <errno.h>
	#include <fcntl.h>
	#include <stdlib.h>
#endif

/*
===========
DLE5 (R-DLE-7, AXDLEB-3): the exact-path primitives

One full OS path each: no search path, no case folding, no second root. Every failure keeps the OS's code
===========
*/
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
	if( f->fileSize < 0 )
	{
		f->fileSize = 0;
	}

	//puncho - DR-216: Windows append handles start at byte zero.
	if( f->Seek64( 0, FS_SEEK_END ) != 0 )
	{
		delete f;
		return NULL;
	}
	f->curPos = f->fileSize;

	if( layerNames.Num() > 1 )	//puncho - MP-A5 (K21): the write target now holds the file
	{
		AddLayerPath( writeLayer, relativePath );
	}
	BumpSearchPathGeneration();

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
	// WP-SMF1 (P3-B4): allow ref-counted handles (e.g. idFile_InSmf) that outlive
	// Shutdown(false) to close cleanly without FatalError.
	delete f;
}

/*
=================
idFileSystemLocal::GetPackSortKey
=================
*/
bool idFileSystemLocal::GetPackSortKey( const char* fileName, uint32& outPackId, uint64& outOffset, int layer )
{
	outPackId = 0u;
	outOffset = 0ULL;
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
		return false;
	}

	idStrStatic< MAX_OSPATH > normPath;
	if( !FS_NormalizeVfsPath( fileName, normPath ) )
	{
		return false;
	}

	resolvedFile_t found = {};
#if ENABLE_LEGACY_RESOURCES
	uint32 packId = 0u;
	// Pack-first hash lookup avoids probing loose directories on the main thread for packed preload entries;
	// only fall back to loose dirs on a pack miss so loose overrides / redirects still return (0, 0).
	if( !FindAcrossLayers( normPath.c_str(), 0, NULL, layer, found, &packId ) &&
		!FindAcrossLayers( normPath.c_str(), FSFLAG_SEARCH_DIRS, NULL, layer, found, &packId ) )
	{
		return false;
	}
#else
	// Pack-first hash lookup avoids probing loose directories on the main thread for packed preload entries;
	// only fall back to loose dirs on a pack miss so loose overrides / redirects still return (0, 0).
	if( !FindAcrossLayers( normPath.c_str(), 0, NULL, layer, found, NULL ) &&
		!FindAcrossLayers( normPath.c_str(), FSFLAG_SEARCH_DIRS, NULL, layer, found, NULL ) )
	{
		return false;
	}
#endif

	if( found.kind == 0 )
	{
		CloseOSFile( found.handle );
		outPackId = 0u;
		outOffset = 0ULL;
		return true;
	}
#if ENABLE_LEGACY_RESOURCES
	if( found.kind == 1 && found.resourceEntry != NULL )
	{
		outPackId = packId;
		outOffset = ( uint64 )found.resourceEntry->offset;
		return true;
	}
#endif
	if( found.kind == 3 && found.smfContainer != NULL && found.smfEntry != NULL )
	{
		outPackId = found.smfContainer->GetPackId();
		outOffset = found.smfEntry->dataOffset;
		return true;
	}
	return false;
}

/*
=================
idFileSystemLocal::ReadFilePrefix
=================
*/
int idFileSystemLocal::ReadFilePrefix( const char* relativePath, void* dst, int maxBytes, int layer )
{
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
		return -1;
	}
	if( maxBytes < 0 || ( maxBytes > 0 && dst == NULL ) )
	{
		return -1;
	}

	idStrStatic< MAX_OSPATH > normPath;
	if( !FS_NormalizeVfsPath( relativePath, normPath ) )
	{
		return -1;
	}

	const int clampedMax = Min( maxBytes, ( int )SMF_LZ4_CHUNK_BYTES );
	resolvedFile_t found = {};
	if( !FindAcrossLayers( normPath.c_str(), FSFLAG_SEARCH_DIRS, NULL, layer, found ) )
	{
		return -1;
	}

	if( clampedMax == 0 )
	{
		if( found.kind == 0 )
		{
			CloseOSFile( found.handle );
		}
		return 0;
	}

	if( found.kind == 0 )
	{
		const bool timed = File_IsLoadSpanTiming();
		const uint64 startUs = timed ? Sys_Microseconds() : 0;
		int got = -1;
#if defined( _WIN32 )
		DWORD bytesRead = 0;
		if( ::ReadFile( found.handle, dst, ( DWORD )clampedMax, &bytesRead, NULL ) )
		{
			got = ( int )bytesRead;
		}
#else
		const size_t bytesRead = fread( dst, 1u, ( size_t )clampedMax, found.handle );
		if( ferror( found.handle ) == 0 )
		{
			got = ( int )bytesRead;
		}
#endif
		CloseOSFile( found.handle );
		if( got > 0 )
		{
			const uint64 elapsedUs = timed ? ( Sys_Microseconds() - startUs ) : 0;
			File_RecordPositionedRead( ( size_t )got, elapsedUs, true );
		}
		return got;
	}

#if ENABLE_LEGACY_RESOURCES
	if( found.kind == 1 )
	{
		if( found.resourceEntry == NULL || found.resourceEntry->owner == NULL ||
			found.resourceEntry->offset < 0 || found.resourceEntry->length < 0 )
		{
			return -1;
		}
		const size_t want = ( size_t )Min<int>( clampedMax, found.resourceEntry->length );
		if( want == 0u )
		{
			return 0;
		}
		const int64 got = found.resourceEntry->owner->ReadAt( ( uint64 )found.resourceEntry->offset, dst, want, true );
		return ( got == ( int64 )want ) ? ( int )got : -1;
	}
#endif

	if( found.kind == 3 )
	{
		if( found.smfContainer == NULL || found.smfEntryIndex < 0 )
		{
			return -1;
		}
		return found.smfContainer->ReadEntryHeader( found.smfEntryIndex, dst, ( size_t )clampedMax );
	}

	return -1;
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
	if( !IsInitialized() )
	{
		common->FatalError( "Filesystem call made without initialization\n" );
		return FIND_NO;
	}
	idStrStatic< MAX_OSPATH > normPath;
	if( !FS_NormalizeVfsPath( path, normPath ) )
	{
		return FIND_NO;
	}
	resolvedFile_t found = {};
	if( !FindAcrossLayers( normPath.c_str(), FSFLAG_SEARCH_DIRS, NULL, -1, found ) )
	{
		return FIND_NO;
	}
	if( found.kind == 0 )
	{
		CloseOSFile( found.handle );
	}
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
	int wideErr = 0;
	wchar_t* wpath = FS_ExplicitWidePath( osPath, wideErr );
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
