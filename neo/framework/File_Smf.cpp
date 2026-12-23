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

#include "precompiled.h"
#pragma hdrstop

#include "File_Smf.h"
#include "BinaryContainer.h"
#include "FileSystem_local.h"

#include "lz4.h"

#include <cstring>
#include <vector>

namespace
{

static constexpr uint64_t SMF_STREAM_THRESHOLD_BYTES = 8ULL * 1024ULL * 1024ULL;
static constexpr uint32_t SMF_STACK_OFFSETS_CAP      = 512u; // Covers compressed files up to 32 MiB with zero heap alloc

// Normalizes a ListFiles / ListFilesTree directory prefix.
// Strips leading & trailing '/' / '\\', folds '\\' -> '/' and ASCII A-Z -> a-z,
// maps "" and "." to empty root (outPrefixLen = 0), rejects "..", ":", control chars.
// For non-empty directory, writes "<canonDir>/" into outPrefix and sets outPrefixLen = len + 1.
bool SmfNormalizeListPrefix( const char* relativePath, char* outPrefix, size_t outCap, uint16_t& outPrefixLen ) noexcept
{
	outPrefixLen = 0u;
	if( outCap == 0u )
	{
		return false;
	}
	outPrefix[ 0 ] = '\0';

	if( relativePath == NULL )
	{
		return true;
	}

	const char* start = relativePath;
	while( *start == '/' || *start == '\\' )
	{
		++start;
	}

	size_t len = strlen( start );
	while( len > 0u && ( start[ len - 1u ] == '/' || start[ len - 1u ] == '\\' ) )
	{
		--len;
	}

	if( len == 0u || ( len == 1u && start[ 0 ] == '.' ) )
	{
		return true; // Root directory
	}

	// An entry inside this directory needs at least "<dir>/<c>" (len + 2 <= SMF_MAX_PATH_LEN).
	if( len + 2u > SMF_MAX_PATH_LEN || len + 2u > outCap )
	{
		return false;
	}

	for( size_t i = 0u; i < len; ++i )
	{
		const uint8_t raw = static_cast<uint8_t>( start[ i ] );
		if( raw < 0x20u || raw == 0x7Fu || raw == ':' )
		{
			return false;
		}
		outPrefix[ i ] = static_cast<char>( SmfCanonChar( raw ) );
	}

	// Reject "." and ".." path segments at '/' boundaries while preserving retail "//".
	size_t segStart = 0u;
	for( size_t i = 0u; i <= len; ++i )
	{
		if( i == len || outPrefix[ i ] == '/' )
		{
			const size_t segLen = i - segStart;
			if( ( segLen == 1u && outPrefix[ segStart ] == '.' ) ||
				( segLen == 2u && outPrefix[ segStart ] == '.' && outPrefix[ segStart + 1u ] == '.' ) )
			{
				return false;
			}
			segStart = i + 1u;
		}
	}

	outPrefix[ len ]      = '/';
	outPrefix[ len + 1u ] = '\0';
	outPrefixLen          = static_cast<uint16_t>( len + 1u );
	return true;
}

bool SmfMatchSuffixCI( const char* basename, int basenameLen, const char* suffix, int suffixLen ) noexcept
{
	if( suffixLen < 0 || basenameLen < suffixLen )
	{
		return false;
	}
	const char* tail = basename + ( basenameLen - suffixLen );
	for( int i = 0; i < suffixLen; ++i )
	{
		if( SmfCanonChar( static_cast<uint8_t>( tail[ i ] ) ) != SmfCanonChar( static_cast<uint8_t>( suffix[ i ] ) ) )
		{
			return false;
		}
	}
	return true;
}

bool SmfMatchAnyExtension( const char* basename, int basenameLen, const idStrList& extensions ) noexcept
{
	for( int i = 0; i < extensions.Num(); ++i )
	{
		const idStr& ext = extensions[ i ];
		if( ext[ 0 ] == '/' && ext[ 1 ] == '\0' )
		{
			continue;
		}
		if( SmfMatchBasenameCI( basename, basenameLen, ext.c_str() ) )
		{
			return true;
		}
	}
	return false;
}

} // anonymous namespace

/*
========================
SmfMatchBasenameCI
========================
*/
bool SmfMatchBasenameCI( const char* basename, int basenameLen, const char* pattern ) noexcept
{
	if( basename == NULL || basenameLen < 0 || pattern == NULL )
	{
		return false;
	}
	if( pattern[ 0 ] == '\0' )
	{
		return true;
	}
	if( pattern[ 0 ] == '/' && pattern[ 1 ] == '\0' )
	{
		return false;
	}

	bool hasWild = false;
	int patLen = 0;
	for( const char* p = pattern; *p != '\0'; ++p )
	{
		if( *p == '*' || *p == '?' )
		{
			hasWild = true;
		}
		++patLen;
	}

	if( !hasWild )
	{
		// Exact end-anchored suffix check (e.g. ".mtr", ".png", "game.details").
		return SmfMatchSuffixCI( basename, basenameLen, pattern, patLen );
	}

	// Fast-path "*" (match all) or "*.ext" (single leading '*' with no remaining wildcards).
	if( pattern[ 0 ] == '*' )
	{
		if( patLen == 1 )
		{
			return true;
		}
		bool restHasWild = false;
		for( int i = 1; i < patLen; ++i )
		{
			if( pattern[ i ] == '*' || pattern[ i ] == '?' )
			{
				restHasWild = true;
				break;
			}
		}
		if( !restHasWild )
		{
			return SmfMatchSuffixCI( basename, basenameLen, pattern + 1, patLen - 1 );
		}
	}

	// General end-anchored case-insensitive glob (basename is NUL-terminated inside stringPool).
	if( basename[ basenameLen ] == '\0' )
	{
		return SmfMatchPatternCI( pattern, basename );
	}

	// Non-NUL-terminated slice fallback (allocation-free stack copy).
	if( basenameLen > ( int )SMF_MAX_PATH_LEN )
	{
		return false;
	}
	char tmp[ SMF_MAX_PATH_LEN + 1u ];
	memcpy( tmp, basename, ( size_t )basenameLen );
	tmp[ basenameLen ] = '\0';
	return SmfMatchPatternCI( pattern, tmp );
}

/*
===============================================================================
	idSmfContainer
===============================================================================
*/

idSmfContainer::idSmfContainer()
	: refCount( 1u )
	, packId( 0u )
	, fileSize( 0ULL )
	, fileTimestamp( 0 )
	, indexSlab( NULL )
	, entries( NULL )
	, hashSlots( NULL )
	, stringPool( NULL )
{
	memset( &header, 0, sizeof( header ) );
}

idSmfContainer::~idSmfContainer()
{
	io.Close();
	if( indexSlab != NULL )
	{
		Mem_FreeAligned( indexSlab );
		indexSlab = NULL;
	}
	entries    = NULL;
	hashSlots  = NULL;
	stringPool = NULL;
}

void idSmfContainer::AddRef() const
{
	refCount.fetch_add( 1u, std::memory_order_relaxed );
}

void idSmfContainer::Release() const
{
	if( refCount.fetch_sub( 1u, std::memory_order_acq_rel ) == 1u )
	{
		delete this;
	}
}

uint32_t idSmfContainer::GetRefCount() const
{
	return refCount.load( std::memory_order_acquire );
}

bool idSmfContainer::GetFileSizeAndTime( uint64& outSize, ID_TIME_T& outMtime ) const
{
	if( !io.IsOpen() )
	{
		outSize  = 0;
		outMtime = 0;
		return false;
	}
	outSize  = fileSize;
	outMtime = fileTimestamp;
	return true;
}

/*
========================
idSmfContainer::Init
========================
*/
bool idSmfContainer::Init( const char* fullOSPath, const char* relativeFileName, uint32 inPackId )
{
	io.Close();
	if( indexSlab != NULL )
	{
		Mem_FreeAligned( indexSlab );
		indexSlab = NULL;
	}
	entries       = NULL;
	hashSlots     = NULL;
	stringPool    = NULL;
	osPath.Clear();
	fileName.Clear();
	packId        = 0u;
	fileSize      = 0ULL;
	fileTimestamp = 0;
	memset( &header, 0, sizeof( header ) );

	if( fullOSPath == NULL || fullOSPath[ 0 ] == '\0' )
	{
		idLib::Warning( "idSmfContainer::Init: empty OS path" );
		return false;
	}

	if( !io.Open( fullOSPath ) )
	{
		idLib::Warning( "Unable to open SMF file %s", fullOSPath );
		return false;
	}

	if( !io.GetFileSizeAndTime( fileSize, fileTimestamp ) )
	{
		idLib::Warning( "Unable to stat SMF file %s", fullOSPath );
		io.Close();
		return false;
	}

	// Sequential read #1: 64-byte SMF1 header
	if( io.ReadAt( 0ULL, &header, sizeof( header ), false ) != ( int64 )sizeof( header ) )
	{
		idLib::Warning( "SMF file %s is truncated (< 64 bytes)", fullOSPath );
		io.Close();
		return false;
	}

	const char* err = NULL;
	if( !SmfValidateHeader( header, fileSize, &err ) )
	{
		idLib::Warning( "Invalid SMF header in %s: %s", fullOSPath, err ? err : "unknown error" );
		io.Close();
		return false;
	}

	if( header.entryCount == 0u )
	{
		if( !SmfValidateIndex( header, NULL, 0u, &err, false ) )
		{
			idLib::Warning( "Invalid empty SMF index in %s: %s", fullOSPath, err ? err : "unknown error" );
			io.Close();
			return false;
		}
		osPath   = fullOSPath;
		fileName = ( relativeFileName != NULL && relativeFileName[ 0 ] != '\0' ) ? relativeFileName : fullOSPath;
		packId   = inPackId;
		return true;
	}

	smfIndexLayout_t layout{};
	if( !SmfComputeIndexLayout( header.entryCount, header.stringPoolBytes, layout ) || layout.indexBytes == 0ULL )
	{
		idLib::Warning( "Invalid SMF index layout in %s", fullOSPath );
		io.Close();
		return false;
	}

	// Sequential read #2: single 64-byte-aligned contiguous index slab
	indexSlab = ( byte* )Mem_AllocAligned( ( size_t )layout.indexBytes, 64, TAG_RESOURCE );
	if( indexSlab == NULL )
	{
		idLib::Warning( "Out of memory allocating %llu-byte SMF index slab for %s",
						( unsigned long long )layout.indexBytes, fullOSPath );
		io.Close();
		return false;
	}

	if( io.ReadAt( header.indexOffset, indexSlab, ( size_t )layout.indexBytes, false ) != ( int64 )layout.indexBytes )
	{
		idLib::Warning( "Failed to read SMF index slab from %s", fullOSPath );
		Mem_FreeAligned( indexSlab );
		indexSlab = NULL;
		io.Close();
		return false;
	}

	if( !SmfValidateIndex( header, indexSlab, ( size_t )layout.indexBytes, &err, false ) )
	{
		idLib::Warning( "Invalid SMF index in %s: %s", fullOSPath, err ? err : "unknown error" );
		Mem_FreeAligned( indexSlab );
		indexSlab = NULL;
		io.Close();
		return false;
	}

	entries    = reinterpret_cast<const smfEntry_t*>( indexSlab );
	hashSlots  = reinterpret_cast<const smfHashSlot_t*>( indexSlab + layout.hashRelOffset );
	stringPool = reinterpret_cast<const char*>( indexSlab + layout.stringPoolRelOffset );
	osPath     = fullOSPath;
	fileName   = ( relativeFileName != NULL && relativeFileName[ 0 ] != '\0' ) ? relativeFileName : fullOSPath;
	packId     = inPackId;
	return true;
}

/*
========================
idSmfContainer::FindEntry
========================
*/
int idSmfContainer::FindEntry( const char* relativePath ) const
{
	if( header.entryCount == 0u || relativePath == NULL || relativePath[ 0 ] == '\0' )
	{
		return -1;
	}

	while( *relativePath == '/' || *relativePath == '\\' )
	{
		++relativePath;
	}

	char canon[ SMF_MAX_PATH_LEN + 1u ];
	uint16_t canonLen = 0u;
	if( !SmfNormalizePath( relativePath, strlen( relativePath ), canon, sizeof( canon ), &canonLen ) )
	{
		return -1;
	}
	return FindEntryCanonical( canon, canonLen );
}

/*
========================
idSmfContainer::FindEntryCanonical
========================
*/
int idSmfContainer::FindEntryCanonical( const char* canonPath, uint16_t canonLen ) const
{
	if( header.entryCount == 0u || header.hashSlotCount == 0u ||
		entries == NULL || hashSlots == NULL || stringPool == NULL ||
		canonPath == NULL || canonLen == 0u )
	{
		return -1;
	}
	return ( int )SmfFindEntry( header, entries, hashSlots, stringPool, canonPath, canonLen );
}

/*
========================
idSmfContainer::LowerBound
========================
*/
uint32_t idSmfContainer::LowerBound( const char* canonKey, uint16_t keyLen ) const
{
	if( header.entryCount == 0u || entries == NULL || stringPool == NULL )
	{
		return 0u;
	}
	return SmfLowerBound( entries, header.entryCount, stringPool, canonKey, keyLen );
}

/*
========================
idSmfContainer::DecodeLz4Chunked
========================
*/
bool idSmfContainer::DecodeLz4Chunked(
	const idPositionedFile& posFile,
	uint64 dataOffset,
	uint64 uncompressedSize,
	uint64 storedSize,
	byte* dst,
	bool countGlobalBytes,
	bool recordTelemetry,
	shouldAbort_t shouldAbort,
	void* abortUser,
	const char** outErr )
{
	auto fail = [&]( const char* msg ) -> bool
	{
		if( outErr != NULL )
		{
			*outErr = msg;
		}
		return false;
	};

	if( dst == NULL || uncompressedSize == 0ULL || uncompressedSize > SMF_MAX_COMPRESSED_ENTRY_BYTES || storedSize < 17ULL )
	{
		return fail( "invalid LZ4_CHUNKED parameters" );
	}

	uint32_t chunkHdr[ 2 ] = { 0u, 0u };
	if( posFile.ReadAt( dataOffset, chunkHdr, sizeof( chunkHdr ), countGlobalBytes ) != ( int64 )sizeof( chunkHdr ) )
	{
		return fail( "failed to read LZ4 chunk header" );
	}

	const uint32_t chunkSize = chunkHdr[ 0 ];
	const uint32_t numChunks = chunkHdr[ 1 ];
	if( chunkSize != SMF_LZ4_CHUNK_BYTES )
	{
		return fail( "LZ4 chunkSize != 65536" );
	}
	const uint32_t expectedChunks = static_cast<uint32_t>( ( uncompressedSize + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES );
	if( numChunks != expectedChunks || numChunks == 0u )
	{
		return fail( "LZ4 numChunks mismatch" );
	}

	const uint64_t offsetsBytes = ( static_cast<uint64_t>( numChunks ) + 1ULL ) * sizeof( uint32_t );
	const uint64_t tableBytes   = 8ULL + offsetsBytes;
	if( tableBytes > storedSize )
	{
		return fail( "LZ4 chunk table exceeds storedSize" );
	}

	uint32_t stackOffsets[ SMF_STACK_OFFSETS_CAP + 1u ];
	uint32_t* heapOffsets = NULL;
	uint32_t* chunkOffsets = stackOffsets;
	if( numChunks > SMF_STACK_OFFSETS_CAP )
	{
		heapOffsets = ( uint32_t* )Mem_Alloc( ( size_t )offsetsBytes, TAG_TEMP );
		if( heapOffsets == NULL )
		{
			return fail( "out of memory allocating LZ4 chunk table" );
		}
		chunkOffsets = heapOffsets;
	}

	bool ok = true;
	if( posFile.ReadAt( dataOffset + 8ULL, chunkOffsets, ( size_t )offsetsBytes, countGlobalBytes ) != ( int64 )offsetsBytes )
	{
		ok = fail( "failed to read LZ4 chunk offset table" );
	}

	if( ok && !SmfValidateLz4ChunkTable( uncompressedSize, storedSize, chunkSize, numChunks, chunkOffsets, outErr ) )
	{
		ok = false;
	}

	if( ok )
	{
		alignas( 64 ) byte compBuf[ SMF_LZ4_CHUNK_BYTES ];
		for( uint32_t k = 0u; k < numChunks; ++k )
		{
			if( shouldAbort != NULL && shouldAbort( abortUser ) )
			{
				ok = fail( "aborted" );
				break;
			}

			const uint32_t rawChunkLen = ( k + 1u < numChunks )
				? SMF_LZ4_CHUNK_BYTES
				: static_cast<uint32_t>( uncompressedSize - static_cast<uint64_t>( k ) * static_cast<uint64_t>( SMF_LZ4_CHUNK_BYTES ) );
			const uint32_t curOff   = chunkOffsets[ k ];
			const uint32_t chunkLen = chunkOffsets[ k + 1u ] - curOff;
			byte* dstChunk          = dst + static_cast<uint64_t>( k ) * static_cast<uint64_t>( SMF_LZ4_CHUNK_BYTES );

			// Strict '<' rule: chunkLen == rawChunkLen is stored raw verbatim (never invoke LZ4).
			if( chunkLen == rawChunkLen )
			{
				if( posFile.ReadAt( dataOffset + static_cast<uint64_t>( curOff ), dstChunk, ( size_t )rawChunkLen, countGlobalBytes ) != ( int64 )rawChunkLen )
				{
					ok = fail( "failed to read raw LZ4 chunk" );
					break;
				}
			}
			else
			{
				if( posFile.ReadAt( dataOffset + static_cast<uint64_t>( curOff ), compBuf, ( size_t )chunkLen, countGlobalBytes ) != ( int64 )chunkLen )
				{
					ok = fail( "failed to read compressed LZ4 chunk" );
					break;
				}
				const bool timed = recordTelemetry && File_IsLoadSpanTiming();
				const uint64 t0 = timed ? Sys_Microseconds() : 0ULL;
				const int dec = LZ4_decompress_safe( ( const char* )compBuf, ( char* )dstChunk, ( int )chunkLen, ( int )rawChunkLen );
				if( timed )
				{
					File_RecordPositionedRead( 0, Sys_Microseconds() - t0, false );
				}
				if( dec != ( int )rawChunkLen )
				{
					ok = fail( "LZ4_decompress_safe failed or returned wrong byte count" );
					break;
				}
			}
		}
	}

	if( heapOffsets != NULL )
	{
		Mem_Free( heapOffsets );
	}
	return ok;
}

/*
========================
SmfIsStreamingMediaExt
========================
*/
static bool SmfIsStreamingMediaExt( const char* name )
{
	if( name == NULL )
	{
		return false;
	}
	const char* dot = strrchr( name, '.' );
	if( dot == NULL )
	{
		return false;
	}
	return ( idStr::Icmp( dot, ".bik" ) == 0 ||
			 idStr::Icmp( dot, ".roq" ) == 0 ||
			 idStr::Icmp( dot, ".mp4" ) == 0 ||
			 idStr::Icmp( dot, ".webm" ) == 0 ||
			 idStr::Icmp( dot, ".ogv" ) == 0 );
}

/*
========================
idSmfContainer::OpenEntry
========================
*/
idFile* idSmfContainer::OpenEntry( int entryIdx, bool forceMemory, bool preferStream ) const
{
	if( entryIdx < 0 || ( uint32_t )entryIdx >= header.entryCount || entries == NULL || stringPool == NULL )
	{
		return NULL;
	}

	const smfEntry_t& e = entries[ entryIdx ];
	const char* canonicalName = stringPool + e.nameOffset;

	const bool wantStream = !forceMemory &&
		( e.compression == SMF_COMP_NONE ) &&
		( e.uncompressedSize > 0ULL ) &&
		( preferStream || SmfIsStreamingMediaExt( canonicalName ) || e.uncompressedSize >= SMF_STREAM_THRESHOLD_BYTES );
	const bool openInMemory = !wantStream;

	if( openInMemory )
	{
		if( e.uncompressedSize > SMF_MAX_MEMORY_ENTRY_BYTES )
		{
			idLib::Warning( "idSmfContainer::OpenEntry: entry '%s' (%llu bytes) exceeds in-memory limit",
							canonicalName, ( unsigned long long )e.uncompressedSize );
			return NULL;
		}

		if( e.uncompressedSize == 0ULL )
		{
			idFile_Memory* mfile = new( TAG_IDFILE ) idFile_Memory( canonicalName, ( const char* )NULL, 0 );
			mfile->TakeDataOwnership( 64 );
			mfile->SetTimestamp( ( ID_TIME_T )e.timestamp );
			return mfile;
		}

		byte* buf = ( byte* )Mem_AllocAligned( ( size_t )e.uncompressedSize, 64, TAG_IDFILE );
		if( buf == NULL )
		{
			return NULL;
		}

		if( e.compression == SMF_COMP_NONE )
		{
			const int64 got = io.ReadAt( e.dataOffset, buf, ( size_t )e.uncompressedSize, true );
			if( got != ( int64 )e.uncompressedSize )
			{
				idLib::Warning( "SMF short STORE read for '%s' in '%s': got %lld expected %llu",
								canonicalName, fileName.c_str(), ( long long )got, ( unsigned long long )e.uncompressedSize );
				Mem_FreeAligned( buf );
				return NULL;
			}
		}
		else if( e.compression == SMF_COMP_LZ4_CHUNKED )
		{
			const char* err = NULL;
			if( !DecodeLz4Chunked( io, e.dataOffset, e.uncompressedSize, e.storedSize, buf, true, true, NULL, NULL, &err ) )
			{
				idLib::Warning( "SMF LZ4 decode failed for '%s' in '%s': %s",
								canonicalName, fileName.c_str(), err ? err : "unknown error" );
				Mem_FreeAligned( buf );
				return NULL;
			}
		}
		else
		{
			Mem_FreeAligned( buf );
			return NULL;
		}

		if( bc_verifyCRC.GetInteger() >= 2 )
		{
			const uint32_t actualCRC = UbcCRC32( buf, ( size_t )e.uncompressedSize );
			if( actualCRC != e.uncompressedCRC32 )
			{
				idLib::Warning( "SMF uncompressedCRC32 mismatch for '%s' in '%s': got 0x%08x expected 0x%08x",
								canonicalName, fileName.c_str(), actualCRC, e.uncompressedCRC32 );
				Mem_FreeAligned( buf );
				return NULL;
			}
		}

		idFile_Memory* mfile = new( TAG_IDFILE ) idFile_Memory( canonicalName, ( const char* )buf, ( int )e.uncompressedSize );
		mfile->TakeDataOwnership( 64 );
		mfile->SetTimestamp( ( ID_TIME_T )e.timestamp );
		return mfile;
	}

	// Streaming path: STORE entries (up to 16 GiB).
	if( e.compression != SMF_COMP_NONE || e.uncompressedSize > SMF_MAX_STORE_ENTRY_BYTES )
	{
		return NULL;
	}

	return new( TAG_IDFILE ) idFile_InSmf( this, entryIdx );
}

/*
========================
idSmfContainer::ReadEntryHeader
========================
*/
int idSmfContainer::ReadEntryHeader( int entryIdx, void* dst, size_t maxBytes ) const
{
	if( entryIdx < 0 || ( uint32_t )entryIdx >= header.entryCount || entries == NULL )
	{
		return -1;
	}

	const smfEntry_t& e = entries[ entryIdx ];
	if( maxBytes == 0u || e.uncompressedSize == 0ULL )
	{
		return 0;
	}
	if( dst == NULL )
	{
		return -1;
	}

	const size_t clampedMax = Min<size_t>( maxBytes, ( size_t )SMF_LZ4_CHUNK_BYTES );

	if( e.compression == SMF_COMP_NONE )
	{
		const size_t want = ( size_t )Min<uint64>( ( uint64 )clampedMax, e.uncompressedSize );
		const int64 got = io.ReadAt( e.dataOffset, dst, want, true );
		return ( got == ( int64 )want ) ? ( int )want : -1;
	}

	if( e.compression == SMF_COMP_LZ4_CHUNKED )
	{
		uint32_t hdr4[ 4 ] = { 0u, 0u, 0u, 0u };
		if( io.ReadAt( e.dataOffset, hdr4, sizeof( hdr4 ), true ) != ( int64 )sizeof( hdr4 ) )
		{
			return -1;
		}

		uint32_t chunk0Len    = 0u;
		uint32_t rawChunk0Len = 0u;
		if( !SmfValidateLz4Chunk0Header( e.uncompressedSize, e.storedSize,
										 hdr4[ 0 ], hdr4[ 1 ], hdr4[ 2 ], hdr4[ 3 ],
										 &chunk0Len, &rawChunk0Len, NULL ) )
		{
			return -1;
		}

		const size_t want0 = Min<size_t>( clampedMax, ( size_t )rawChunk0Len );
		if( chunk0Len == rawChunk0Len )
		{
			// Incompressible raw chunk 0: read directly, NEVER invoke LZ4.
			const int64 got = io.ReadAt( e.dataOffset + ( uint64 )hdr4[ 2 ], dst, want0, true );
			return ( got == ( int64 )want0 ) ? ( int )want0 : -1;
		}

		alignas( 64 ) byte compBuf[ SMF_LZ4_CHUNK_BYTES ];
		if( io.ReadAt( e.dataOffset + ( uint64 )hdr4[ 2 ], compBuf, ( size_t )chunk0Len, true ) != ( int64 )chunk0Len )
		{
			return -1;
		}

		const bool timed = File_IsLoadSpanTiming();
		const uint64 t0 = timed ? Sys_Microseconds() : 0ULL;
		const int dec = LZ4_decompress_safe_partial( ( const char* )compBuf, ( char* )dst, ( int )chunk0Len, ( int )want0, ( int )want0 );
		if( timed )
		{
			File_RecordPositionedRead( 0, Sys_Microseconds() - t0, false );
		}
		if( dec != ( int )want0 )
		{
			return -1;
		}
		return dec;
	}

	return -1;
}

/*
========================
idSmfContainer::ListFiles
========================
*/
void idSmfContainer::ListFiles( const char* relativePath, const idStrList& extensions, bool fullRelativePath, bool allowSubdirs, listEmit_t emitFn, void* emitUser ) const
{
	if( header.entryCount == 0u || entries == NULL || stringPool == NULL || emitFn == NULL || extensions.Num() == 0 )
	{
		return;
	}

	bool wantDirs  = false;
	bool wantFiles = false;
	for( int e = 0; e < extensions.Num(); ++e )
	{
		if( extensions[ e ][ 0 ] == '/' && extensions[ e ][ 1 ] == '\0' )
		{
			wantDirs = true;
		}
		else
		{
			wantFiles = true;
		}
	}
	if( !wantDirs && !wantFiles )
	{
		return;
	}

	char searchPrefix[ SMF_MAX_PATH_LEN + 4u ];
	uint16_t prefixLen = 0u;
	if( !SmfNormalizeListPrefix( relativePath, searchPrefix, sizeof( searchPrefix ), prefixLen ) )
	{
		return;
	}

	uint32_t i = ( prefixLen == 0u ) ? 0u : LowerBound( searchPrefix, prefixLen );
	char skipKey[ SMF_MAX_PATH_LEN + 4u ];
	char emitBuf[ SMF_MAX_PATH_LEN + 4u ];
	char lastSubDir[ SMF_MAX_PATH_LEN + 4u ];
	size_t lastSubDirLen = 0u;

	while( i < header.entryCount )
	{
		const smfEntry_t& entry = entries[ i ];
		const char* name        = stringPool + entry.nameOffset;
		const uint16_t nameLen  = entry.nameLen;

		if( prefixLen > 0u )
		{
			if( nameLen <= prefixLen || memcmp( name, searchPrefix, prefixLen ) != 0 )
			{
				break;
			}
		}

		const char* rem      = name + prefixLen;
		const size_t remLen  = ( size_t )( nameLen - prefixLen );
		const void* slashPtr = memchr( rem, '/', remLen );

		if( slashPtr == NULL )
		{
			if( wantFiles && SmfMatchAnyExtension( rem, ( int )remLen, extensions ) )
			{
				emitFn( fullRelativePath ? name : rem, emitUser );
			}
			++i;
			continue;
		}

		const size_t subLen = ( size_t )( ( const char* )slashPtr - rem );
		if( allowSubdirs )
		{
			if( wantDirs && subLen > 0u )
			{
				if( subLen != lastSubDirLen || memcmp( rem, lastSubDir, subLen ) != 0 )
				{
					memcpy( lastSubDir, rem, subLen );
					lastSubDir[ subLen ] = '\0';
					lastSubDirLen = subLen;
					if( fullRelativePath && prefixLen > 0u )
					{
						memcpy( emitBuf, name, ( size_t )prefixLen + subLen );
						emitBuf[ ( size_t )prefixLen + subLen ] = '\0';
						emitFn( emitBuf, emitUser );
					}
					else
					{
						emitFn( lastSubDir, emitUser );
					}
				}
			}
			if( wantFiles )
			{
				const char* lastSlash = strrchr( name, '/' );
				const char* base      = ( lastSlash != NULL ) ? ( lastSlash + 1 ) : name;
				const int baseLen     = ( int )( nameLen - ( size_t )( base - name ) );
				if( SmfMatchAnyExtension( base, baseLen, extensions ) )
				{
					emitFn( fullRelativePath ? name : rem, emitUser );
				}
			}
			++i;
			continue;
		}

		// Standard O(log N + K) subtree skip using 0x2F ('/') -> 0x30 ('0').
		if( subLen == 0u )
		{
			// Retail '//' path (slashPos == prefixLen): do NOT emit empty subdir "",
			// and advance strictly via LowerBound(prefix + "0") (NEVER prefix + "/0").
			if( prefixLen > 0u )
			{
				memcpy( skipKey, searchPrefix, prefixLen );
			}
			skipKey[ prefixLen ]      = '0';
			skipKey[ prefixLen + 1u ] = '\0';
			const uint32_t nextI = LowerBound( skipKey, static_cast<uint16_t>( prefixLen + 1u ) );
			i = ( nextI > i ) ? nextI : ( i + 1u );
			continue;
		}

		if( wantDirs )
		{
			if( fullRelativePath && prefixLen > 0u )
			{
				memcpy( emitBuf, name, ( size_t )prefixLen + subLen );
				emitBuf[ ( size_t )prefixLen + subLen ] = '\0';
				emitFn( emitBuf, emitUser );
			}
			else
			{
				memcpy( emitBuf, rem, subLen );
				emitBuf[ subLen ] = '\0';
				emitFn( emitBuf, emitUser );
			}
		}

		const size_t skipPrefixLen = ( size_t )prefixLen + subLen;
		memcpy( skipKey, name, skipPrefixLen );
		skipKey[ skipPrefixLen ]      = '0'; // 0x30 == '/' (0x2F) + 1
		skipKey[ skipPrefixLen + 1u ] = '\0';
		const uint32_t nextI = LowerBound( skipKey, static_cast<uint16_t>( skipPrefixLen + 1u ) );
		i = ( nextI > i ) ? nextI : ( i + 1u );
	}
}

/*
========================
idSmfContainer::ListFilesTree
========================
*/
void idSmfContainer::ListFilesTree( const char* relativePath, const idStrList& extensions, listEmit_t emitFn, void* emitUser ) const
{
	if( header.entryCount == 0u || entries == NULL || stringPool == NULL || emitFn == NULL || extensions.Num() == 0 )
	{
		return;
	}

	bool wantDirs  = false;
	bool wantFiles = false;
	for( int e = 0; e < extensions.Num(); ++e )
	{
		if( extensions[ e ][ 0 ] == '/' && extensions[ e ][ 1 ] == '\0' )
		{
			wantDirs = true;
		}
		else
		{
			wantFiles = true;
		}
	}
	if( !wantDirs && !wantFiles )
	{
		return;
	}

	char searchPrefix[ SMF_MAX_PATH_LEN + 4u ];
	uint16_t prefixLen = 0u;
	if( !SmfNormalizeListPrefix( relativePath, searchPrefix, sizeof( searchPrefix ), prefixLen ) )
	{
		return;
	}

	uint32_t i = ( prefixLen == 0u ) ? 0u : LowerBound( searchPrefix, prefixLen );
	char dirBuf[ SMF_MAX_PATH_LEN + 4u ];
	const char* prevDirName = NULL;
	size_t prevDirLen       = 0u;

	for( ; i < header.entryCount; ++i )
	{
		const smfEntry_t& entry = entries[ i ];
		const char* name        = stringPool + entry.nameOffset;
		const uint16_t nameLen  = entry.nameLen;

		if( prefixLen > 0u )
		{
			if( nameLen <= prefixLen || memcmp( name, searchPrefix, prefixLen ) != 0 )
			{
				break;
			}
		}

		// Synthesize unique non-empty intermediate directory paths when "/" is requested (e.g. "/|*").
		if( wantDirs )
		{
			size_t lcp = 0u;
			if( prevDirName != NULL )
			{
				const size_t lim = Min<size_t>( prevDirLen, ( size_t )nameLen );
				while( lcp < lim && prevDirName[ lcp ] == name[ lcp ] )
				{
					++lcp;
				}
			}

			size_t segStart  = ( size_t )prefixLen;
			size_t lastSlash = 0u;
			bool   hasSlash  = false;
			for( size_t p = ( size_t )prefixLen; p < ( size_t )nameLen; ++p )
			{
				if( name[ p ] == '/' )
				{
					lastSlash = p;
					hasSlash  = true;
					if( p > segStart && p >= lcp )
					{
						memcpy( dirBuf, name, p );
						dirBuf[ p ] = '\0';
						emitFn( dirBuf, emitUser );
					}
					segStart = p + 1u;
				}
			}
			prevDirName = name;
			prevDirLen  = hasSlash ? ( lastSlash + 1u ) : 0u;
		}

		if( wantFiles )
		{
			const char* lastSlash = strrchr( name, '/' );
			const char* base      = ( lastSlash != NULL ) ? ( lastSlash + 1 ) : name;
			const int baseLen     = ( int )( nameLen - ( size_t )( base - name ) );
			if( SmfMatchAnyExtension( base, baseLen, extensions ) )
			{
				emitFn( name, emitUser );
			}
		}
	}
}

/*
===============================================================================
	idFile_InSmf
===============================================================================
*/

idFile_InSmf::idFile_InSmf( const idSmfContainer* inOwner, int inEntryIdx )
	: owner( inOwner )
	, entryName( "" )
	, dataOffset( 0ULL )
	, length( 0 )
	, timestamp( 0 )
	, internalFilePos( 0 )
{
	assert( owner != NULL );
	owner->AddRef();
	const smfEntry_t& e = owner->GetEntry( inEntryIdx );
	entryName  = owner->GetEntryName( inEntryIdx );
	dataOffset = e.dataOffset;
	length     = ( int64 )e.uncompressedSize;
	timestamp  = ( ID_TIME_T )e.timestamp;
}

idFile_InSmf::~idFile_InSmf()
{
	if( owner != NULL )
	{
		owner->Release();
		owner = NULL;
	}
}

int idFile_InSmf::Read( void* buffer, int len )
{
	if( owner == NULL || buffer == NULL || len <= 0 || internalFilePos < 0 || internalFilePos >= length )
	{
		return 0;
	}
	const int64 avail = length - internalFilePos;
	const int want = ( int )Min<int64>( ( int64 )len, avail );
	if( want <= 0 )
	{
		return 0;
	}
	const int64 got = owner->ReadAt( dataOffset + ( uint64 )internalFilePos, buffer, ( size_t )want, true );
	if( got <= 0 )
	{
		return 0;
	}
	internalFilePos += got;
	return ( int )got;
}

int idFile_InSmf::Length() const
{
	return ( length < 0 || length > ( int64 )INT_MAX ) ? -1 : ( int )length;
}

int64 idFile_InSmf::Length64() const
{
	return length;
}

int idFile_InSmf::Tell() const
{
	return ( internalFilePos < 0 || internalFilePos > ( int64 )INT_MAX ) ? -1 : ( int )internalFilePos;
}

int64 idFile_InSmf::Tell64() const
{
	return internalFilePos;
}

int idFile_InSmf::Seek( long offset, fsOrigin_t origin )
{
	return Seek64( ( int64 )offset, origin );
}

int idFile_InSmf::Seek64( int64 seekOffset, fsOrigin_t origin )
{
	int64 target = 0;
	switch( origin )
	{
		case FS_SEEK_END:
		{
			if( seekOffset < 0 || seekOffset > length )
			{
				return -1;
			}
			target = length - seekOffset;
			break;
		}
		case FS_SEEK_SET:
		{
			if( seekOffset < 0 || seekOffset > length )
			{
				return -1;
			}
			target = seekOffset;
			break;
		}
		case FS_SEEK_CUR:
		{
			if( seekOffset < -internalFilePos || seekOffset > length - internalFilePos )
			{
				return -1;
			}
			target = internalFilePos + seekOffset;
			break;
		}
		default:
		{
			common->FatalError( "idFile_InSmf::Seek64: bad origin for %s\n", entryName );
			return -1;
		}
	}
	internalFilePos = target;
	return 0;
}

/*
===============================================================================
	smfSelfTest (CMD_FL_SYSTEM)
===============================================================================
*/
namespace
{

struct smfTestEntryInput_t
{
	idStr				path;
	std::vector<byte>	rawBytes;
	std::vector<byte>	storedBytes;
	uint8_t				compression;
	int64_t				timestamp;
	uint8_t				flags;
};

// Encodes rawBytes into SMF_COMP_LZ4_CHUNKED framing (using LZ4_compress_default).
// When forceRawChunk0 is true, chunk 0 is written uncompressed verbatim (testing strict '<' rule).
bool BuildTestLz4Payload( const byte* raw, size_t rawLen, bool forceRawChunk0, std::vector<byte>& outStored )
{
	outStored.clear();
	if( rawLen == 0u || rawLen > SMF_MAX_COMPRESSED_ENTRY_BYTES )
	{
		return false;
	}
	const uint32_t numChunks = static_cast<uint32_t>( ( rawLen + ( SMF_LZ4_CHUNK_BYTES - 1u ) ) / SMF_LZ4_CHUNK_BYTES );
	const uint32_t tableBytes = 8u + ( numChunks + 1u ) * 4u;
	std::vector<uint32_t> offsets( numChunks + 1u, 0u );
	std::vector<byte> body;
	body.reserve( rawLen );

	std::vector<byte> compTmp( ( size_t )LZ4_compressBound( ( int )SMF_LZ4_CHUNK_BYTES ) );
	offsets[ 0 ] = tableBytes;
	for( uint32_t k = 0u; k < numChunks; ++k )
	{
		const size_t chunkOff = ( size_t )k * ( size_t )SMF_LZ4_CHUNK_BYTES;
		const uint32_t rawChunkLen = ( k + 1u < numChunks )
			? SMF_LZ4_CHUNK_BYTES
			: static_cast<uint32_t>( rawLen - chunkOff );

		int cLen = 0;
		if( !( forceRawChunk0 && k == 0u ) )
		{
			cLen = LZ4_compress_default( ( const char* )( raw + chunkOff ), ( char* )compTmp.data(), ( int )rawChunkLen, ( int )compTmp.size() );
		}

		// Strict '<' rule
		if( cLen > 0 && ( uint32_t )cLen < rawChunkLen )
		{
			body.insert( body.end(), compTmp.begin(), compTmp.begin() + cLen );
			offsets[ k + 1u ] = offsets[ k ] + ( uint32_t )cLen;
		}
		else
		{
			body.insert( body.end(), raw + chunkOff, raw + chunkOff + rawChunkLen );
			offsets[ k + 1u ] = offsets[ k ] + rawChunkLen;
		}
	}

	outStored.resize( tableBytes + body.size(), 0u );
	const uint32_t chunkSize = SMF_LZ4_CHUNK_BYTES;
	memcpy( outStored.data() + 0u, &chunkSize, 4u );
	memcpy( outStored.data() + 4u, &numChunks, 4u );
	memcpy( outStored.data() + 8u, offsets.data(), ( numChunks + 1u ) * 4u );
	memcpy( outStored.data() + tableBytes, body.data(), body.size() );
	return true;
}

bool WriteSyntheticSmfPack( const char* osPath, std::vector<smfTestEntryInput_t>& items, uint16_t extraPackFlags )
{
	// Sort ascending by unsigned-byte canonical path
	std::sort( items.begin(), items.end(), []( const smfTestEntryInput_t& a, const smfTestEntryInput_t& b )
	{
		return SmfComparePath( a.path.c_str(), ( uint16_t )a.path.Length(), b.path.c_str(), ( uint16_t )b.path.Length() ) < 0;
	} );

	const uint32_t entryCount = ( uint32_t )items.size();
	uint32_t stringPoolBytes = 0u;
	for( uint32_t i = 0u; i < entryCount; ++i )
	{
		stringPoolBytes += ( uint32_t )items[ i ].path.Length() + 1u;
	}

	smfIndexLayout_t layout{};
	if( !SmfComputeIndexLayout( entryCount, stringPoolBytes, layout ) )
	{
		return false;
	}

	std::vector<byte> indexSlab( ( size_t )layout.indexBytes, 0u );
	smfEntry_t* entries = ( entryCount > 0u ) ? reinterpret_cast<smfEntry_t*>( indexSlab.data() ) : NULL;
	smfHashSlot_t* slots = ( entryCount > 0u ) ? reinterpret_cast<smfHashSlot_t*>( indexSlab.data() + layout.hashRelOffset ) : NULL;
	char* stringPool = ( entryCount > 0u ) ? reinterpret_cast<char*>( indexSlab.data() + layout.stringPoolRelOffset ) : NULL;

	if( slots != NULL )
	{
		for( uint32_t s = 0u; s < layout.hashSlotCount; ++s )
		{
			slots[ s ].hashTag    = 0u;
			slots[ s ].entryIndex = SMF_EMPTY_SLOT;
		}
	}

	const uint64_t dataStartOffset = layout.minDataStartOffset;
	uint64_t cursor = dataStartOffset;
	uint32_t nameOff = 0u;
	uint32_t contentCrc = UbcCRC32_Init();
	bool hasTimestamps = false;

	for( uint32_t i = 0u; i < entryCount; ++i )
	{
		const smfTestEntryInput_t& it = items[ i ];
		smfEntry_t& e = entries[ i ];
		memset( &e, 0, sizeof( e ) );

		const uint16_t nLen = ( uint16_t )it.path.Length();
		memcpy( stringPool + nameOff, it.path.c_str(), nLen );
		stringPool[ nameOff + nLen ] = '\0';

		e.nameOffset        = nameOff;
		e.nameLen           = nLen;
		e.timestamp         = it.timestamp;
		e.compression       = it.compression;
		e.flags             = it.flags;
		e.uncompressedSize  = ( uint64_t )it.rawBytes.size();
		e.uncompressedCRC32 = it.rawBytes.empty() ? 0u : UbcCRC32( it.rawBytes.data(), it.rawBytes.size() );

		if( it.timestamp > 0 )
		{
			hasTimestamps = true;
		}

		const std::vector<byte>& diskBytes = ( it.compression == SMF_COMP_NONE ) ? it.rawBytes : it.storedBytes;
		e.storedSize  = ( uint64_t )diskBytes.size();
		e.storedCRC32 = diskBytes.empty() ? 0u : UbcCRC32( diskBytes.data(), diskBytes.size() );
		if( e.storedSize > 0ULL )
		{
			const uint64_t align = ( ( e.flags & SMF_ENTRY_ALIGN_4K ) != 0u ) ? SMF_PAGE_ALIGN : SMF_DEFAULT_ALIGN;
			cursor       = UbcAlignUp( cursor, align );
			e.dataOffset = cursor;
			cursor      += e.storedSize;
		}
		else
		{
			e.dataOffset = 0ULL;
		}

		// Insert into open-addressed linear-probing hash table
		const uint64_t h    = SmfHashPath64( it.path.c_str(), nLen );
		const uint32_t tag  = static_cast<uint32_t>( h >> 32 );
		const uint32_t mask = layout.hashSlotCount - 1u;
		uint32_t slot       = static_cast<uint32_t>( h ) & mask;
		while( slots[ slot ].entryIndex != SMF_EMPTY_SLOT )
		{
			slot = ( slot + 1u ) & mask;
		}
		slots[ slot ].hashTag    = tag;
		slots[ slot ].entryIndex = i;

		contentCrc = UbcCRC32_Update( contentCrc, &e.nameLen, sizeof( e.nameLen ) );
		contentCrc = UbcCRC32_Update( contentCrc, it.path.c_str(), nLen );
		contentCrc = UbcCRC32_Update( contentCrc, &e.uncompressedSize, sizeof( e.uncompressedSize ) );
		contentCrc = UbcCRC32_Update( contentCrc, &e.uncompressedCRC32, sizeof( e.uncompressedCRC32 ) );

		nameOff += ( uint32_t )nLen + 1u;
	}

	const uint64_t totalFileBytes = UbcAlignUp( Max<uint64_t>( cursor, dataStartOffset ), SMF_DEFAULT_ALIGN );

	smfHeader_t hdr{};
	memcpy( hdr.magic, SMF_MAGIC, sizeof( SMF_MAGIC ) );
	hdr.formatVersion   = SMF_FORMAT_VERSION;
	hdr.packFlags       = static_cast<uint16_t>( SMF_FLAG_INDEX_FRONT | extraPackFlags | ( hasTimestamps ? SMF_FLAG_HAS_TIMESTAMPS : 0u ) );
	hdr.entryCount      = entryCount;
	hdr.hashSlotCount   = layout.hashSlotCount;
	hdr.totalFileBytes  = totalFileBytes;
	hdr.indexOffset     = sizeof( smfHeader_t );
	hdr.indexBytes      = layout.indexBytes;
	hdr.dataStartOffset = dataStartOffset;
	hdr.stringPoolBytes = stringPoolBytes;
	hdr.contentCRC32    = ( entryCount > 0u ) ? UbcCRC32_Finish( contentCrc ) : 0u;
	hdr.indexCRC32      = indexSlab.empty() ? 0u : UbcCRC32( indexSlab.data(), indexSlab.size() );
	hdr.headerCRC32     = UbcCRC32( &hdr, offsetof( smfHeader_t, headerCRC32 ) );

	idFile* out = fileSystem->OpenExplicitFileWrite( osPath );
	if( out == NULL )
	{
		return false;
	}

	auto writeZeros = [&]( uint64_t count ) -> bool
	{
		static const byte zeros[ 4096 ] = {};
		while( count > 0ULL )
		{
			const int chunk = ( int )Min<uint64_t>( count, sizeof( zeros ) );
			if( out->Write( zeros, chunk ) != chunk )
			{
				return false;
			}
			count -= ( uint64_t )chunk;
		}
		return true;
	};

	bool ok = ( out->Write( &hdr, ( int )sizeof( hdr ) ) == ( int )sizeof( hdr ) );
	uint64_t pos = sizeof( hdr );

	if( ok && !indexSlab.empty() )
	{
		ok = ( out->Write( indexSlab.data(), ( int )indexSlab.size() ) == ( int )indexSlab.size() );
		pos += indexSlab.size();
	}

	if( ok && pos < dataStartOffset )
	{
		ok = writeZeros( dataStartOffset - pos );
		pos = dataStartOffset;
	}

	for( uint32_t i = 0u; ok && i < entryCount; ++i )
	{
		const smfEntry_t& e = entries[ i ];
		if( e.storedSize == 0ULL )
		{
			continue;
		}
		if( e.dataOffset > pos )
		{
			ok = writeZeros( e.dataOffset - pos );
			pos = e.dataOffset;
		}
		const std::vector<byte>& diskBytes = ( e.compression == SMF_COMP_NONE ) ? items[ i ].rawBytes : items[ i ].storedBytes;
		size_t written = 0u;
		while( ok && written < diskBytes.size() )
		{
			const int chunk = ( int )Min<size_t>( diskBytes.size() - written, 1024u * 1024u );
			if( out->Write( diskBytes.data() + written, chunk ) != chunk )
			{
				ok = false;
				break;
			}
			written += ( size_t )chunk;
		}
		pos += e.storedSize;
	}

	if( ok && pos < totalFileBytes )
	{
		ok = writeZeros( totalFileBytes - pos );
	}

	ok = ok && out->FlushChecked();
	fileSystem->CloseFile( out );
	return ok;
}

void TestEmitCollector( const char* path, void* user )
{
	idStrList* out = static_cast<idStrList*>( user );
	out->Append( path );
}

} // anonymous namespace

/*
========================
idFileSystemLocal::SmfSelfTest_f
========================
*/
void idFileSystemLocal::SmfSelfTest_f( const idCmdArgs& args )
{
	( void )args;
	common->Printf( "=== smfSelfTest (WP-SMF1) ===\n" );
	int failures = 0;
	auto check = [&]( bool cond, const char* msg )
	{
		if( !cond )
		{
			common->Warning( "smfSelfTest FAIL: %s", msg );
			++failures;
		}
	};

	const idStr emptyPath  = fileSystemLocal.RelativePathToOSPath( "smf_selftest_empty.smf.tmp", "fs_savepath" );
	const idStr mixedPath  = fileSystemLocal.RelativePathToOSPath( "smf_selftest_mixed.smf.tmp", "fs_savepath" );
	const idStr streamPath = fileSystemLocal.RelativePathToOSPath( "zzz_smf_selftest_stream.smf", "fs_savepath" );

	// 1. Empty pack (entryCount == 0): probe, LowerBound, ListFiles, ListFilesTree must not underflow
	{
		std::vector<smfTestEntryInput_t> emptyItems;
		check( WriteSyntheticSmfPack( emptyPath.c_str(), emptyItems, 0u ), "write empty SMF pack" );
		idSmfContainer* emptySmf = new idSmfContainer();
		check( emptySmf->Init( emptyPath.c_str(), "smf_selftest_empty.smf.tmp", 9001u ), "mount empty SMF pack" );
		check( emptySmf->GetNumEntries() == 0u, "empty pack entryCount == 0" );
		check( emptySmf->FindEntry( "default.cfg" ) == -1, "empty pack FindEntry == -1" );
		check( emptySmf->LowerBound( "a", 1u ) == 0u, "empty pack LowerBound == 0" );
		idStrList exts, listed;
		exts.Append( "*" );
		emptySmf->ListFiles( "", exts, true, false, TestEmitCollector, &listed );
		emptySmf->ListFilesTree( "", exts, TestEmitCollector, &listed );
		check( listed.Num() == 0, "empty pack listings emit 0 entries" );
		emptySmf->Release();
		FS_RemoveExplicitOSFile( emptyPath.c_str() );
	}

	// 2. SmfMatchPatternCI & SmfMatchBasenameCI anchoring
	{
		check( SmfMatchPatternCI( "*.mtr", "foo.mtr" ), "SmfMatchPatternCI *.mtr matches foo.mtr" );
		check( !SmfMatchPatternCI( "*.mtr", "foo.mtr.bak" ), "SmfMatchPatternCI *.mtr rejects foo.mtr.bak" );
		check( SmfMatchPatternCI( "*.png", "foo.png" ), "SmfMatchPatternCI *.png matches foo.png" );
		check( !SmfMatchPatternCI( "*.png", "foo.png#__0200.bimage" ), "SmfMatchPatternCI *.png rejects .bimage" );
		check( SmfMatchBasenameCI( "foo.mtr", 7, ".mtr" ), "SmfMatchBasenameCI .mtr matches foo.mtr" );
		check( !SmfMatchBasenameCI( "foo.mtr.bak", 11, ".mtr" ), "SmfMatchBasenameCI .mtr rejects foo.mtr.bak" );
		check( !SmfMatchBasenameCI( "foo.png#__0200.bimage", 21, ".png" ), "SmfMatchBasenameCI .png rejects .bimage" );
		check( SmfMatchBasenameCI( "envprobe_01.exr", 15, "envprobe*.exr" ), "SmfMatchBasenameCI glob matches envprobe_01.exr" );
		check( !SmfMatchBasenameCI( "envprobe_01.exr.bak", 19, "envprobe*.exr" ), "SmfMatchBasenameCI glob rejects .bak" );
	}

	// 3. SmfValidateLz4Chunk0Header wrap & bounds guards
	{
		uint32_t c0 = 0u, r0 = 0u;
		// 32-bit wrap guard: numChunks = 0x3FFFFFFFu => (numChunks + 1u) * 4u wraps to 0u in 32-bit!
		check( !SmfValidateLz4Chunk0Header( 1024ULL, 1040ULL, SMF_LZ4_CHUNK_BYTES, 0x3FFFFFFFu, 8u, 100u, &c0, &r0 ),
			   "SmfValidateLz4Chunk0Header rejects 32-bit numChunks wrap" );
		check( !SmfValidateLz4Chunk0Header( 1024ULL, 1040ULL, 12345u, 1u, 16u, 100u, &c0, &r0 ),
			   "SmfValidateLz4Chunk0Header rejects bad chunkSize" );
		check( !SmfValidateLz4Chunk0Header( 1024ULL, 1040ULL, SMF_LZ4_CHUNK_BYTES, 1u, 20u, 100u, &c0, &r0 ),
			   "SmfValidateLz4Chunk0Header rejects bad off0" );
		check( !SmfValidateLz4Chunk0Header( 1024ULL, 1040ULL, SMF_LZ4_CHUNK_BYTES, 1u, 16u, 1041u, &c0, &r0 ),
			   "SmfValidateLz4Chunk0Header rejects off1 > storedSize" );
		check( !SmfValidateLz4Chunk0Header( 1024ULL, 2000ULL, SMF_LZ4_CHUNK_BYTES, 1u, 16u, 1041u, &c0, &r0 ),
			   "SmfValidateLz4Chunk0Header rejects chunk0Len > rawChunk0Len" );
	}

	// 4. LZ4 chunked (multi-chunk) + raw chunk + 0-byte + ReadEntryHeader + '//' listing
	{
		std::vector<smfTestEntryInput_t> items;

		// Multi-chunk compressible entry (70000 bytes -> 2 chunks)
		smfTestEntryInput_t lz4Item;
		lz4Item.path        = "smf_test_dir/lz4_multi.bin";
		lz4Item.compression = SMF_COMP_LZ4_CHUNKED;
		lz4Item.timestamp   = 1700000100;
		lz4Item.flags       = 0u;
		lz4Item.rawBytes.resize( 70000u );
		for( size_t k = 0u; k < lz4Item.rawBytes.size(); ++k )
		{
			lz4Item.rawBytes[ k ] = static_cast<byte>( ( k / 16u ) & 0xFFu );
		}
		check( BuildTestLz4Payload( lz4Item.rawBytes.data(), lz4Item.rawBytes.size(), false, lz4Item.storedBytes ), "build LZ4 multi-chunk payload" );
		items.push_back( lz4Item );

		// Raw chunk-0 LZ4-framed entry (strict '<' rule: chunk0Len == rawChunk0Len)
		smfTestEntryInput_t rawChunkItem;
		rawChunkItem.path        = "smf_test_dir/lz4_rawchunk.bin";
		rawChunkItem.compression = SMF_COMP_LZ4_CHUNKED;
		rawChunkItem.timestamp   = 1700000200;
		rawChunkItem.flags       = 0u;
		rawChunkItem.rawBytes.resize( 1024u );
		for( size_t k = 0u; k < rawChunkItem.rawBytes.size(); ++k )
		{
			rawChunkItem.rawBytes[ k ] = static_cast<byte>( ( k * 37u + 11u ) & 0xFFu );
		}
		check( BuildTestLz4Payload( rawChunkItem.rawBytes.data(), rawChunkItem.rawBytes.size(), true, rawChunkItem.storedBytes ), "build raw-chunk LZ4 payload" );
		items.push_back( rawChunkItem );

		// 0-byte STORE entry
		smfTestEntryInput_t zeroItem;
		zeroItem.path        = "smf_test_dir/zero.bin";
		zeroItem.compression = SMF_COMP_NONE;
		zeroItem.timestamp   = 1700000300;
		zeroItem.flags       = 0u;
		items.push_back( zeroItem );

		// Retail '//' path + sibling entries + anchoring decoys
		auto addSmallStore = [&]( const char* p, const char* content )
		{
			smfTestEntryInput_t it;
			it.path        = p;
			it.compression = SMF_COMP_NONE;
			it.timestamp   = 1700000400;
			it.flags       = 0u;
			const size_t n = strlen( content );
			it.rawBytes.assign( ( const byte* )content, ( const byte* )content + n );
			items.push_back( it );
		};
		addSmallStore( "smf_test_dir//nested/tongue.bimage", "TONGUE" );
		addSmallStore( "smf_test_dir/0_sibling.txt", "ZERO_SIB" );
		addSmallStore( "smf_test_dir/sub/inner.txt", "INNER" );
		addSmallStore( "smf_test_dir/foo.mtr", "MTR" );
		addSmallStore( "smf_test_dir/foo.mtr.bak", "MTRBAK" );
		addSmallStore( "smf_test_dir/foo.png", "PNG" );
		addSmallStore( "smf_test_dir/foo.png#__0200.bimage", "BIMAGE" );

		check( WriteSyntheticSmfPack( mixedPath.c_str(), items, 0u ), "write mixed SMF pack" );

		idSmfContainer* smf = new idSmfContainer();
		check( smf->Init( mixedPath.c_str(), "smf_selftest_mixed.smf.tmp", 9002u ), "mount mixed SMF pack" );

		// Decode multi-chunk LZ4 & verify zero-copy 64-B DetachBuffer
		const int lz4Idx = smf->FindEntry( "smf_test_dir/lz4_multi.bin" );
		check( lz4Idx >= 0, "find lz4_multi.bin" );
		if( lz4Idx >= 0 )
		{
			idFile* f = smf->OpenEntry( lz4Idx, true );
			check( f != NULL && f->Length64() == 70000 && f->Timestamp() == 1700000100, "open lz4_multi.bin" );
			if( f != NULL )
			{
				int64 detLen = 0;
				byte* detBuf = f->DetachBuffer( &detLen, 64 );
				check( detBuf != NULL && detLen == 70000 && ( ( uintptr_t )detBuf & 63u ) == 0u, "lz4_multi.bin DetachBuffer 64-B aligned" );
				if( detBuf != NULL )
				{
					check( memcmp( detBuf, lz4Item.rawBytes.data(), 70000u ) == 0, "lz4_multi.bin decoded bytes match" );
					Mem_FreeAligned( detBuf );
				}
				delete f;
			}
			byte head[ 128 ];
			const int hGot = smf->ReadEntryHeader( lz4Idx, head, sizeof( head ) );
			check( hGot == 128 && memcmp( head, lz4Item.rawBytes.data(), 128u ) == 0, "ReadEntryHeader compressed chunk 0" );
			check( smf->ReadEntryHeader( lz4Idx, head, 0u ) == 0, "ReadEntryHeader maxBytes==0 returns 0" );
		}

		// Decode raw-chunk LZ4 & ReadEntryHeader direct raw read
		const int rawIdx = smf->FindEntry( "smf_test_dir/lz4_rawchunk.bin" );
		check( rawIdx >= 0, "find lz4_rawchunk.bin" );
		if( rawIdx >= 0 )
		{
			idFile* f = smf->OpenEntry( rawIdx, false );
			check( f != NULL && f->Length() == 1024, "open lz4_rawchunk.bin" );
			if( f != NULL )
			{
				std::vector<byte> got( 1024u );
				check( f->Read( got.data(), 1024 ) == 1024 && memcmp( got.data(), rawChunkItem.rawBytes.data(), 1024u ) == 0,
					   "lz4_rawchunk.bin raw bytes match" );
				delete f;
			}
			byte head[ 64 ];
			check( smf->ReadEntryHeader( rawIdx, head, sizeof( head ) ) == 64 &&
				   memcmp( head, rawChunkItem.rawBytes.data(), 64u ) == 0,
				   "ReadEntryHeader raw chunk 0 direct read" );
		}

		// 0-byte STORE entry
		const int zeroIdx = smf->FindEntry( "smf_test_dir/zero.bin" );
		check( zeroIdx >= 0, "find zero.bin" );
		if( zeroIdx >= 0 )
		{
			byte b = 0;
			check( smf->ReadEntryHeader( zeroIdx, &b, 1u ) == 0, "ReadEntryHeader on 0-byte entry returns 0" );
			idFile* f = smf->OpenEntry( zeroIdx, false );
			check( f != NULL && f->Length() == 0 && f->Read( &b, 1 ) == 0, "open & read 0-byte entry" );
			delete f;
		}

		// '//' subtree skip & anchored listing
		{
			idStrList exts, listed;
			exts.Append( "/" );
			exts.Append( "*" );
			smf->ListFiles( "smf_test_dir", exts, false, false, TestEmitCollector, &listed );
			check( listed.Find( "" ) == NULL, "// listing never emits empty subdir" );
			check( listed.Find( "0_sibling.txt" ) != NULL, "// listing visits 0_sibling.txt via LowerBound(prefix+'0')" );
			check( listed.Find( "sub" ) != NULL, "// listing emits normal subdir 'sub'" );

			idStrList mtrExts, mtrList;
			mtrExts.Append( ".mtr" );
			smf->ListFiles( "smf_test_dir", mtrExts, false, false, TestEmitCollector, &mtrList );
			check( mtrList.Num() == 1 && mtrList[ 0 ].Icmp( "foo.mtr" ) == 0, "ListFiles .mtr anchored excludes foo.mtr.bak" );

			idStrList treeExts, treeList;
			treeExts.Append( "*" );
			smf->ListFilesTree( "smf_test_dir", treeExts, TestEmitCollector, &treeList );
			check( treeList.Find( "smf_test_dir//nested/tongue.bimage" ) != NULL, "ListFilesTree preserves retail '//' entry" );
		}

		smf->Release();
		FS_RemoveExplicitOSFile( mixedPath.c_str() );
	}

	// 5. ReadFilePrefix on live VFS
	{
		byte cfgPrefix[ 32 ] = {};
		const int pLen = fileSystem->ReadFilePrefix( "default.cfg", cfgPrefix, ( int )sizeof( cfgPrefix ) );
		check( pLen > 0, "ReadFilePrefix default.cfg > 0" );
		check( fileSystem->ReadFilePrefix( "smf_selftest_nonexistent_xyz.bin", cfgPrefix, ( int )sizeof( cfgPrefix ) ) == -1,
			   "ReadFilePrefix missing file returns -1" );
	}

	// 6. fileSystem->Restart() with active idFile_InSmf (>= 8 MiB STORE) AND active fs_traceOpens
	{
		std::vector<smfTestEntryInput_t> streamItems( 1u );
		streamItems[ 0 ].path        = "smf_selftest_big.bin";
		streamItems[ 0 ].compression = SMF_COMP_NONE;
		streamItems[ 0 ].timestamp   = 1700000500;
		streamItems[ 0 ].flags       = SMF_ENTRY_ALIGN_4K;
		streamItems[ 0 ].rawBytes.resize( ( size_t )SMF_STREAM_THRESHOLD_BYTES );
		for( size_t k = 0u; k < streamItems[ 0 ].rawBytes.size(); ++k )
		{
			streamItems[ 0 ].rawBytes[ k ] = static_cast<byte>( ( k * 13u + 7u ) & 0xFFu );
		}

		const bool wroteStream = WriteSyntheticSmfPack( streamPath.c_str(), streamItems, 0u );
		check( wroteStream, "write 8 MiB streaming SMF pack" );
		if( wroteStream )
		{
			fileSystemLocal.Restart();

			uint32 pkId = 0;
			uint64 pkOfs = 0;
			check( fileSystem->GetPackSortKey( "smf_selftest_big.bin", pkId, pkOfs ) && pkId >= 1u && pkOfs >= 4096ULL,
				   "GetPackSortKey on mounted streaming SMF entry" );

			byte pref[ 32 ] = {};
			check( fileSystem->ReadFilePrefix( "smf_selftest_big.bin", pref, 32 ) == 32 &&
				   memcmp( pref, streamItems[ 0 ].rawBytes.data(), 32u ) == 0,
				   "ReadFilePrefix on mounted streaming SMF entry" );

			idFile* streamFile = fileSystem->OpenFileRead( "smf_selftest_big.bin" );
			check( streamFile != NULL && streamFile->Length64() == ( int64 )SMF_STREAM_THRESHOLD_BYTES,
				   "OpenFileRead >= 8 MiB STORE returns idFile_InSmf" );
			if( streamFile != NULL )
			{
				check( idStr::Cmp( streamFile->GetName(), "smf_selftest_big.bin" ) == 0 &&
					   idStr::Cmp( streamFile->GetFullPath(), "smf_selftest_big.bin" ) == 0,
					   "idFile_InSmf GetName/GetFullPath canonical relative path (no pack prefix)" );
			}

#if !defined( ID_RETAIL )
			const idStr traceRel = "debug/fs/smf_selftest_trace.tmp.txt";
			const idStr traceOS  = fileSystemLocal.RelativePathToOSPath( traceRel.c_str(), "fs_savepath" );
			idCmdArgs traceArgs;
			traceArgs.AppendArg( "fs_traceOpens" );
			traceArgs.AppendArg( traceRel.c_str() );
			FS_TraceOpens_f( traceArgs );
			check( fileSystem->FindFile( "default.cfg" ) == FIND_YES, "FindFile default.cfg while fs_traceOpens active" );
#endif

			// Restart while idFile_InSmf is STILL open AND fs_traceOpens is STILL active!
			fileSystemLocal.Restart();
			check( fileSystem->IsInitialized(), "FS initialized after Restart with active idFile_InSmf & fs_traceOpens" );

			if( streamFile != NULL )
			{
				byte tail[ 64 ] = {};
				check( streamFile->Seek64( 64, FS_SEEK_END ) == 0 &&
					   streamFile->Tell64() == ( int64 )( SMF_STREAM_THRESHOLD_BYTES - 64ULL ) &&
					   streamFile->Read( tail, 64 ) == 64 &&
					   memcmp( tail, streamItems[ 0 ].rawBytes.data() + ( SMF_STREAM_THRESHOLD_BYTES - 64ULL ), 64u ) == 0,
					   "idFile_InSmf survives Restart() via intrusive refCount" );
			}

			// Verify relaxed CloseFile when !IsInitialized(), then remove temp pack cleanly before Startup()
			fileSystemLocal.Shutdown( true );
			if( streamFile != NULL )
			{
				fileSystem->CloseFile( streamFile );
				streamFile = NULL;
			}
			FS_RemoveExplicitOSFile( streamPath.c_str() );
#if !defined( ID_RETAIL )
			FS_RemoveExplicitOSFile( traceOS.c_str() );
#endif
			fileSystemLocal.Startup();
			check( fileSystem->FindFile( "default.cfg" ) == FIND_YES, "default.cfg accessible after cleanup Startup()" );
		}
		else
		{
			FS_RemoveExplicitOSFile( streamPath.c_str() );
		}
	}

	if( failures == 0 )
	{
		common->Printf( "smfSelfTest: PASS\n" );
	}
	else
	{
		common->Warning( "smfSelfTest: FAIL (%d failures)", failures );
	}
}
