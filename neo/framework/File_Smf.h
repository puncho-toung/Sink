/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024-2026 Robert Beckebans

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

===========================================================================
*/

#ifndef __FILE_SMF_H__
#define __FILE_SMF_H__

/*
===============================================================================

	SMF1 (Smug Monkey Format) Runtime Pack Container & Streaming File Handle
	NOT included in precompiled.h (keeps SmfFormat.h out of PCH).

===============================================================================
*/

#include "../idlib/containers/SmfFormat.h"
#include "PositionedIO.h"

#include <atomic>

class idSmfContainer;

// Allocation-free end-anchored case-insensitive basename matcher for VFS extensions / globs.
// Handles empty "" (all files), non-wildcard suffixes (".mtr", ".png", "game.details"),
// wildcard suffixes ("*.mtr", "*"), and general globs ("envprobe*.exr", "*.*").
// Returns false for directory selector "/".
bool SmfMatchBasenameCI( const char* basename, int basenameLen, const char* pattern ) noexcept;

/*
===============================================================================
	idSmfContainer
	Intrusively reference-counted runtime SMF1 pack container.
	Single 64-byte-aligned index slab (entries + hashSlots + stringPool).
===============================================================================
*/
class idSmfContainer
{
	friend class idFileSystemLocal;
	friend class idFile_InSmf;

public:
	typedef void ( *listEmit_t )( const char* path, void* user );
	typedef bool ( *shouldAbort_t )( void* user );

	idSmfContainer();

	idSmfContainer( const idSmfContainer& ) = delete;
	idSmfContainer& operator=( const idSmfContainer& ) = delete;

	void					AddRef() const;
	void					Release() const;
	uint32_t				GetRefCount() const;

	bool					Init( const char* fullOSPath, const char* relativeFileName, uint32 inPackId );

	const char*				GetOSPath() const { return osPath.c_str(); }
	const char*				GetFileName() const { return fileName.c_str(); }
	uint32					GetPackId() const { return packId; }
	const smfHeader_t&		GetHeader() const { return header; }
	uint16_t				GetPackFlags() const { return header.packFlags; }
	uint32_t				GetNumEntries() const { return header.entryCount; }
	const idPositionedFile&	GetPositionedFile() const { return io; }
	bool					GetFileSizeAndTime( uint64& outSize, ID_TIME_T& outMtime ) const;

	const smfEntry_t&		GetEntry( int entryIdx ) const { return entries[ entryIdx ]; }
	const char*				GetEntryName( int entryIdx ) const { return stringPool + entries[ entryIdx ].nameOffset; }

	// O(1) lookup by raw or already-canonical path (guards entryCount == 0).
	int						FindEntry( const char* relativePath ) const;
	int						FindEntryCanonical( const char* canonPath, uint16_t canonLen ) const;

	// O(log N) lower bound on already-canonical key (guards entryCount == 0).
	uint32_t				LowerBound( const char* canonKey, uint16_t keyLen ) const;

	// Stage-1/2 open policy:
	// - forceMemory || SMF_COMP_LZ4_CHUNKED => 64-B-aligned idFile_Memory
	// - SMF_COMP_NONE && uncompressedSize > 0 && ( preferStream || streaming video ext || uncompressedSize >= 8 MiB ) => ref-counted idFile_InSmf
	// - Other small (< 8 MiB) SMF_COMP_NONE entries (e.g. UBC1 slabs) => 64-B-aligned idFile_Memory (BC-MEM-1)
	idFile*					OpenEntry( int entryIdx, bool forceMemory, bool preferStream = false ) const;

	// Zero-heap-alloc header probe (clamped <= SMF_LZ4_CHUNK_BYTES = 65536).
	// Returns bytes read (0..clampedMax) or -1 on error / corrupt framing.
	int						ReadEntryHeader( int entryIdx, void* dst, size_t maxBytes ) const;

	// Stateless positioned read directly from the pack file.
	int64					ReadAt( uint64 offset, void* dst, size_t len, bool countGlobalBytes = true ) const
	{
		return io.ReadAt( offset, dst, len, countGlobalBytes );
	}

	// Sorted-TOC O(log N + K) directory & tree listing.
	void					ListFiles( const char* relativePath, const idStrList& extensions, bool fullRelativePath, bool allowSubdirs, listEmit_t emitFn, void* emitUser ) const;
	void					ListFilesTree( const char* relativePath, const idStrList& extensions, listEmit_t emitFn, void* emitUser ) const;

	// Shared 64 KiB chunked LZ4 decoder used by OpenEntry() and Prefetch worker.
	// Uses a fixed 64 KiB stack decode buffer; safe on 256 KiB job stacks.
	static bool				DecodeLz4Chunked(
								const idPositionedFile& posFile,
								uint64 dataOffset,
								uint64 uncompressedSize,
								uint64 storedSize,
								byte* dst,
								bool countGlobalBytes,
								bool recordTelemetry,
								shouldAbort_t shouldAbort = NULL,
								void* abortUser = NULL,
								const char** outErr = NULL );

private:
	~idSmfContainer();

	mutable std::atomic<uint32_t>	refCount;
	idPositionedFile				io;
	idStr							osPath;
	idStr							fileName;
	uint32							packId;
	uint64							fileSize;
	ID_TIME_T						fileTimestamp;
	smfHeader_t						header;
	byte*							indexSlab;
	const smfEntry_t*				entries;
	const smfHashSlot_t*			hashSlots;
	const char*						stringPool;
};

/*
===============================================================================
	idFile_InSmf
	Streaming 64-bit handle for STORE entries >= 8 MiB (up to 16 GiB).
	Holds an intrusive reference on its owning idSmfContainer.
	Both GetName() and GetFullPath() return canonical relative path directly
	from the container's stringPool (zero idStr allocation, no pack prefix).
===============================================================================
*/
class idFile_InSmf : public idFile
{
public:
	idFile_InSmf( const idSmfContainer* inOwner, int inEntryIdx );
	virtual					~idFile_InSmf();

	idFile_InSmf( const idFile_InSmf& ) = delete;
	idFile_InSmf& operator=( const idFile_InSmf& ) = delete;

	virtual const char*		GetName() const { return entryName; }
	virtual const char*		GetFullPath() const { return entryName; }
	virtual int				Read( void* buffer, int len );
	virtual int				Write( const void* buffer, int len )
	{
		( void )buffer;
		( void )len;
		assert( false );
		return 0;
	}
	virtual int				Length() const;
	virtual int64			Length64() const;
	virtual ID_TIME_T		Timestamp() const { return timestamp; }
	virtual int				Tell() const;
	virtual int64			Tell64() const;
	virtual int				Seek( long offset, fsOrigin_t origin );
	virtual int				Seek64( int64 offset, fsOrigin_t origin );

private:
	const idSmfContainer*	owner;
	const char*				entryName;
	uint64					dataOffset;
	int64					length;
	ID_TIME_T				timestamp;
	int64					internalFilePos;
};

#endif /* !__FILE_SMF_H__ */
