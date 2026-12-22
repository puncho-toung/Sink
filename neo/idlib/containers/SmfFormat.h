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

#ifndef __SMF_FORMAT_H__
#define __SMF_FORMAT_H__

/*
===============================================================================

	SMF1 (Smug Monkey Format) Outer Pack Pure C++17 Wire Format Header
	Zero idlib types or linkage; safe to include from RBDoom3BFG, rbdmap,
	rbgltfconv, and standalone smfpack. NOT included in precompiled.h.

===============================================================================
*/

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include "BinaryContainerFormat.h"
#include "../hashing/FNV64.h"

#if defined( __BYTE_ORDER__ )
	static_assert( __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "SMF1 requires little-endian host" );
#elif !( defined( _MSC_VER ) && ( defined( _M_X64 ) || defined( _M_IX86 ) || defined( _M_ARM64 ) ) )
	#error "SMF1 requires little-endian host"
#endif

inline constexpr char     SMF_MAGIC[4]                   = { 'S', 'M', 'F', '1' };
inline constexpr uint16_t SMF_FORMAT_VERSION             = 1u;
inline constexpr uint32_t SMF_MAX_ENTRIES                = ( 1u << 20 );               // 1,048,576
inline constexpr uint32_t SMF_MAX_HASH_SLOTS             = ( 1u << 21 );               // 2,097,152 (power of 2)
inline constexpr uint64_t SMF_MAX_INDEX_BYTES            = 256ULL * 1024ULL * 1024ULL; // 256 MiB cap
inline constexpr uint32_t SMF_MAX_PATH_LEN               = 1023u;                      // matches MAX_OSPATH - 1
inline constexpr uint64_t SMF_MAX_COMPRESSED_ENTRY_BYTES = 0x7E000000ULL;              // LZ4_MAX_INPUT_SIZE (32,256 * 64 KiB)
inline constexpr uint64_t SMF_MAX_MEMORY_ENTRY_BYTES     = 0x7FFFFFFFULL;              // OpenFileReadMemory / ReadFile / Prefetch cap
inline constexpr uint64_t SMF_MAX_STORE_ENTRY_BYTES      = ( 16ULL << 30 );            // 16 GiB STORE streaming cap (OD-8 .baas v2 / .bik)
inline constexpr uint32_t SMF_LZ4_CHUNK_BYTES            = 65536u;                     // 64 KiB == LZ4 window
inline constexpr uint32_t SMF_EMPTY_SLOT                 = 0xFFFFFFFFu;
inline constexpr uint64_t SMF_DEFAULT_ALIGN              = 64u;
inline constexpr uint64_t SMF_PAGE_ALIGN                 = 4096u;

// packFlags: low byte = container layout/metadata; high byte = edition hints (honored from layer-0 packs ONLY)
inline constexpr uint16_t SMF_FLAG_INDEX_FRONT           = ( 1u << 0 ); // canonical v1: indexOffset == 64
inline constexpr uint16_t SMF_FLAG_ORDERED_LAYOUT        = ( 1u << 1 ); // payloads in manifest order (e.g. 00_boot.smf); entries[] STILL sorted!
inline constexpr uint16_t SMF_FLAG_HAS_TIMESTAMPS        = ( 1u << 2 ); // >= 1 entry carries non-zero UTC timestamp
inline constexpr uint16_t SMF_FLAG_EDITION_D3_2004       = ( 1u << 8 ); // layer-0 only: preserves IsDoom2004() after pak000.pk4 retires
inline constexpr uint16_t SMF_FLAG_RESOURCE_BUILD        = ( 1u << 9 ); // layer-0 only: stamped ONLY when repacking retail .resources
inline constexpr uint16_t SMF_FLAG_EDITION_D3_2019       = ( 1u << 10 ); // layer-0 only: O(1) IsDoom2019() hint
inline constexpr uint16_t SMF_KNOWN_PACK_FLAGS           = 0x0707u;     // unknown bits MUST reject mount

enum smfCompression_t : uint8_t
{
	SMF_COMP_NONE        = 0, // raw uncompressed (64-B or 4096-B aligned; streaming & zero-copy slab)
	SMF_COMP_LZ4_CHUNKED = 1, // 64 KiB independent LZ4 blocks (ONLY compressed codec in v1)
	SMF_COMP_ZSTD        = 2, // reserved wire ID (rejected cleanly if unsupported in v1)
};

// Per-entry flags (unknown bits MUST reject mount; entry CRCs are MANDATORY in v1)
inline constexpr uint8_t  SMF_ENTRY_ALIGN_4K             = ( 1u << 0 ); // 4096-B dataOffset alignment (else 64 B)
inline constexpr uint8_t  SMF_ENTRY_UBC1                 = ( 1u << 1 ); // payload starts with "UBC1"
inline constexpr uint8_t  SMF_KNOWN_ENTRY_FLAGS          = 0x03u;

struct smfHeader_t
{
	char     magic[4];         //  0..3   'S','M','F','1'
	uint16_t formatVersion;    //  4..5   1
	uint16_t packFlags;        //  6..7   SMF_FLAG_* (unknown bits rejected)
	uint32_t entryCount;       //  8..11  0 .. SMF_MAX_ENTRIES (sorted ascending by unsigned-byte canonical path)
	uint32_t hashSlotCount;    // 12..15  Power-of-2 >= NextPow2(entryCount * 2) (load <= 0.50), or 0 iff entryCount == 0
	uint64_t totalFileBytes;   // 16..23  Exact .smf byte length (64-B aligned)
	uint64_t indexOffset;      // 24..31  64 in canonical v1 (64-B aligned)
	uint64_t indexBytes;       // 32..39  Exact byte size of contiguous index slab
	uint64_t dataStartOffset;  // 40..47  >= AlignUp(indexOffset + indexBytes, 4096)
	uint32_t stringPoolBytes;  // 48..51  Exact byte size of flat NUL-terminated string pool inside index slab
	uint32_t contentCRC32;     // 52..55  Byte-exact UbcCRC32 over sorted LE (uint16 nameLen, char path[], uint64 rawSize, uint32 rawCRC32)
	uint32_t indexCRC32;       // 56..59  UbcCRC32 of [indexOffset .. indexOffset + indexBytes)
	uint32_t headerCRC32;      // 60..63  UbcCRC32 of header bytes [0..59]
};
static_assert( sizeof( smfHeader_t ) == 64 );
static_assert( std::is_trivially_copyable_v< smfHeader_t > );
static_assert( offsetof( smfHeader_t, totalFileBytes ) == 16 );
static_assert( offsetof( smfHeader_t, indexOffset ) == 24 );
static_assert( offsetof( smfHeader_t, indexCRC32 ) == 56 );
static_assert( offsetof( smfHeader_t, headerCRC32 ) == 60 );

struct smfEntry_t
{
	uint64_t dataOffset;        //  0..7   >= dataStartOffset, 64-B/4096-B aligned (0 iff storedSize == 0)
	uint64_t uncompressedSize;  //  8..15  0 .. SMF_MAX_STORE_ENTRY_BYTES (<= SMF_MAX_COMPRESSED_ENTRY_BYTES if LZ4_CHUNKED)
	uint64_t storedSize;        // 16..23  0 .. SMF_MAX_STORE_ENTRY_BYTES (== uncompressedSize iff SMF_COMP_NONE; >= 17 if LZ4_CHUNKED)
	int64_t  timestamp;         // 24..31  >= 0 UTC Unix seconds (negative values rejected at mount!)
	uint32_t nameOffset;        // 32..35  Byte offset into stringPool (NUL-terminated canonical path)
	uint32_t uncompressedCRC32; // 36..39  MANDATORY UbcCRC32 of uncompressed payload (0 for 0-byte files)
	uint32_t storedCRC32;       // 40..43  MANDATORY UbcCRC32 of stored on-disk bytes (== uncompressedCRC32 if NONE)
	uint16_t nameLen;           // 44..45  1..1023 (excluding NUL)
	uint8_t  compression;       // 46      smfCompression_t
	uint8_t  flags;             // 47      SMF_ENTRY_*
};
static_assert( sizeof( smfEntry_t ) == 48 );
static_assert( std::is_trivially_copyable_v< smfEntry_t > );

struct smfHashSlot_t
{
	uint32_t hashTag;           //  0..3   Upper 32 bits of SmfHashPath64(canonicalPath); 0 when empty for 0x00 determinism
	uint32_t entryIndex;        //  4..7   Index into smfEntry_t[0..entryCount), or SMF_EMPTY_SLOT (0xFFFFFFFFu)
};
static_assert( sizeof( smfHashSlot_t ) == 8 );
static_assert( std::is_trivially_copyable_v< smfHashSlot_t > );

struct smfIndexLayout_t
{
	uint32_t hashSlotCount;
	uint64_t entriesBytes;
	uint64_t hashRelOffset;
	uint64_t hashBytes;
	uint64_t stringPoolRelOffset;
	uint64_t indexBytes;
	uint64_t minDataStartOffset;
};

/*
===============================================================================
	Canonicalization, Comparison & Hashing
===============================================================================
*/

// Folds ONLY '\\' -> '/' and ASCII 'A'..'Z' -> 'a'..'z'.
// NEVER folds 0xC0..0xDF; NEVER collapses '//' (retail .resources contains '//' paths).
inline uint8_t SmfCanonChar( uint8_t c ) noexcept
{
	if( c == '\\' )
	{
		return '/';
	}
	if( c >= 'A' && c <= 'Z' )
	{
		return static_cast<uint8_t>( c + ( 'a' - 'A' ) );
	}
	return c;
}

// Normalizes a VFS relative path into canonical SMF form.
// Rejects empty, > SMF_MAX_PATH_LEN, embedded NUL, ':', leading/trailing '/' or '\\',
// and any ".." path segment while allowing names like "a/..b" and preserving retail "//".
inline bool SmfNormalizePath( const char* in, size_t inLen, char* out, size_t outCap, uint16_t* outLen ) noexcept
{
	if( in == nullptr || out == nullptr || inLen == 0 || inLen > SMF_MAX_PATH_LEN || inLen + 1 > outCap )
	{
		return false;
	}

	for( size_t i = 0; i < inLen; ++i )
	{
		const uint8_t raw = static_cast<uint8_t>( in[i] );
		if( raw < 0x20u || raw == 0x7Fu || raw == ':' )
		{
			return false;
		}
		out[i] = static_cast<char>( SmfCanonChar( raw ) );
	}

	if( out[0] == '/' || out[inLen - 1] == '/' )
	{
		return false;
	}

	// Reject "." and ".." path segments at '/' boundaries while allowing ".hidden", "a/..b", and preserving "//".
	size_t segStart = 0;
	for( size_t i = 0; i <= inLen; ++i )
	{
		if( i == inLen || out[i] == '/' )
		{
			const size_t segLen = i - segStart;
			if( ( segLen == 1 && out[segStart] == '.' ) ||
				( segLen == 2 && out[segStart] == '.' && out[segStart + 1] == '.' ) )
			{
				return false;
			}
			segStart = i + 1;
		}
	}

	out[inLen] = '\0';
	if( outLen != nullptr )
	{
		*outLen = static_cast<uint16_t>( inLen );
	}
	return true;
}

// Unsigned-byte length-bounded comparator (zero OOB reads, shorter length sorts first).
inline int SmfComparePath( const char* a, uint16_t aLen, const char* b, uint16_t bLen ) noexcept
{
	const uint16_t minLen = ( aLen < bLen ) ? aLen : bLen;
	if( minLen > 0 )
	{
		const int cmp = std::memcmp( a, b, minLen );
		if( cmp != 0 )
		{
			return cmp;
		}
	}
	if( aLen < bLen )
	{
		return -1;
	}
	if( aLen > bLen )
	{
		return 1;
	}
	return 0;
}

// FNV-1a 64 over SmfCanonChar bytes + Murmur3 fmix64 finalizer.
inline uint64_t SmfHashPath64( const char* path, size_t len ) noexcept
{
	uint64_t h = FNV64_OFFSET_BASIS;
	if( path != nullptr )
	{
		for( size_t i = 0; i < len; ++i )
		{
			const uint8_t c = SmfCanonChar( static_cast<uint8_t>( path[i] ) );
			h ^= static_cast<uint64_t>( c );
			h *= FNV64_PRIME;
		}
	}
	h ^= h >> 33;
	h *= 0xff51afd7ed558ccdULL;
	h ^= h >> 33;
	h *= 0xc4ceb9fe1a85ec53ULL;
	h ^= h >> 33;
	return h;
}

/*
===============================================================================
	Index Layout, Lookup & Binary Search
===============================================================================
*/

inline bool SmfComputeIndexLayout( uint32_t entryCount, uint32_t stringPoolBytes, smfIndexLayout_t& out ) noexcept
{
	if( entryCount == 0u )
	{
		if( stringPoolBytes != 0u )
		{
			return false;
		}
		out.hashSlotCount       = 0u;
		out.entriesBytes        = 0ULL;
		out.hashRelOffset       = 0ULL;
		out.hashBytes           = 0ULL;
		out.stringPoolRelOffset = 0ULL;
		out.indexBytes          = 0ULL;
		out.minDataStartOffset  = SMF_PAGE_ALIGN;
		return true;
	}

	if( entryCount > SMF_MAX_ENTRIES || stringPoolBytes == 0u )
	{
		return false;
	}

	const uint64_t minSlots = static_cast<uint64_t>( entryCount ) * 2ULL;
	uint64_t slots = 2ULL;
	while( slots < minSlots && slots < static_cast<uint64_t>( SMF_MAX_HASH_SLOTS ) )
	{
		slots <<= 1;
	}
	if( slots < minSlots || slots > static_cast<uint64_t>( SMF_MAX_HASH_SLOTS ) )
	{
		return false;
	}

	const uint64_t entriesBytes        = static_cast<uint64_t>( entryCount ) * sizeof( smfEntry_t );
	const uint64_t hashRelOffset       = UbcAlignUp( entriesBytes, SMF_DEFAULT_ALIGN );
	const uint64_t hashBytes           = slots * sizeof( smfHashSlot_t );
	const uint64_t stringPoolRelOffset = UbcAlignUp( hashRelOffset + hashBytes, SMF_DEFAULT_ALIGN );

	if( static_cast<uint64_t>( stringPoolBytes ) > SMF_MAX_INDEX_BYTES ||
		stringPoolRelOffset > SMF_MAX_INDEX_BYTES - static_cast<uint64_t>( stringPoolBytes ) )
	{
		return false;
	}

	const uint64_t indexBytes = stringPoolRelOffset + static_cast<uint64_t>( stringPoolBytes );

	out.hashSlotCount       = static_cast<uint32_t>( slots );
	out.entriesBytes        = entriesBytes;
	out.hashRelOffset       = hashRelOffset;
	out.hashBytes           = hashBytes;
	out.stringPoolRelOffset = stringPoolRelOffset;
	out.indexBytes          = indexBytes;
	out.minDataStartOffset  = UbcAlignUp( static_cast<uint64_t>( sizeof( smfHeader_t ) ) + indexBytes, SMF_PAGE_ALIGN );
	return true;
}

// Probes open-addressed hash table for an already-canonical path.
// Empty slots are tested EXCLUSIVELY via entryIndex == SMF_EMPTY_SLOT (never hashTag == 0).
inline int32_t SmfFindEntry(
	const smfHeader_t& hdr,
	const smfEntry_t* entries,
	const smfHashSlot_t* slots,
	const char* stringPool,
	const char* canonPath,
	uint16_t pathLen ) noexcept
{
	if( hdr.entryCount == 0u || hdr.hashSlotCount == 0u ||
		entries == nullptr || slots == nullptr || stringPool == nullptr ||
		canonPath == nullptr || pathLen == 0u )
	{
		return -1;
	}

	const uint64_t h    = SmfHashPath64( canonPath, pathLen );
	const uint32_t tag  = static_cast<uint32_t>( h >> 32 );
	const uint32_t mask = hdr.hashSlotCount - 1u;
	uint32_t slot       = static_cast<uint32_t>( h ) & mask;

	for( uint32_t probe = 0; probe < hdr.hashSlotCount; ++probe )
	{
		const smfHashSlot_t& s = slots[slot];
		if( s.entryIndex == SMF_EMPTY_SLOT )
		{
			return -1;
		}
		if( s.hashTag == tag && s.entryIndex < hdr.entryCount )
		{
			const smfEntry_t& e = entries[s.entryIndex];
			if( e.nameLen == pathLen && std::memcmp( stringPool + e.nameOffset, canonPath, pathLen ) == 0 )
			{
				return static_cast<int32_t>( s.entryIndex );
			}
		}
		slot = ( slot + 1u ) & mask;
	}

	return -1;
}

inline uint32_t SmfLowerBound(
	const smfEntry_t* entries,
	uint32_t entryCount,
	const char* stringPool,
	const char* key,
	uint16_t keyLen ) noexcept
{
	if( entryCount == 0u || entries == nullptr || stringPool == nullptr )
	{
		return 0u;
	}
	uint32_t lo = 0u;
	uint32_t hi = entryCount;
	while( lo < hi )
	{
		const uint32_t mid = lo + ( ( hi - lo ) >> 1 );
		const smfEntry_t& e = entries[mid];
		if( SmfComparePath( stringPool + e.nameOffset, e.nameLen, key, keyLen ) < 0 )
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

/*
===============================================================================
	Header & Index Structural Validation
===============================================================================
*/

inline bool SmfValidateHeader( const smfHeader_t& hdr, uint64_t actualFileBytes, const char** outErr = nullptr ) noexcept
{
	auto fail = [&]( const char* msg ) noexcept -> bool
	{
		if( outErr != nullptr )
		{
			*outErr = msg;
		}
		return false;
	};

	if( actualFileBytes < sizeof( smfHeader_t ) )
	{
		return fail( "file smaller than 64-byte SMF1 header" );
	}
	if( std::memcmp( hdr.magic, SMF_MAGIC, sizeof( SMF_MAGIC ) ) != 0 )
	{
		return fail( "invalid SMF1 magic" );
	}
	const uint32_t expectedHeaderCRC = UbcCRC32( &hdr, offsetof( smfHeader_t, headerCRC32 ) );
	if( hdr.headerCRC32 != expectedHeaderCRC )
	{
		return fail( "headerCRC32 mismatch" );
	}
	if( hdr.formatVersion != SMF_FORMAT_VERSION )
	{
		return fail( "unsupported SMF formatVersion" );
	}
	if( ( hdr.packFlags & ~SMF_KNOWN_PACK_FLAGS ) != 0u )
	{
		return fail( "unknown SMF packFlags bit set" );
	}
	if( ( hdr.packFlags & SMF_FLAG_INDEX_FRONT ) == 0u || hdr.indexOffset != sizeof( smfHeader_t ) )
	{
		return fail( "missing SMF_FLAG_INDEX_FRONT or invalid indexOffset" );
	}
	if( hdr.totalFileBytes != actualFileBytes )
	{
		return fail( "totalFileBytes does not match actual file size" );
	}
	if( ( hdr.totalFileBytes % SMF_DEFAULT_ALIGN ) != 0ULL )
	{
		return fail( "totalFileBytes is not 64-byte aligned" );
	}

	smfIndexLayout_t layout{};
	if( !SmfComputeIndexLayout( hdr.entryCount, hdr.stringPoolBytes, layout ) )
	{
		return fail( "invalid SMF index layout parameters" );
	}
	if( hdr.hashSlotCount != layout.hashSlotCount )
	{
		return fail( "hashSlotCount mismatch" );
	}
	if( hdr.indexBytes != layout.indexBytes )
	{
		return fail( "indexBytes mismatch" );
	}
	if( hdr.dataStartOffset < layout.minDataStartOffset )
	{
		return fail( "dataStartOffset precedes end of aligned index" );
	}
	if( ( hdr.dataStartOffset % SMF_PAGE_ALIGN ) != 0ULL )
	{
		return fail( "dataStartOffset is not 4096-byte aligned" );
	}
	if( hdr.dataStartOffset > hdr.totalFileBytes )
	{
		return fail( "dataStartOffset exceeds totalFileBytes" );
	}

	return true;
}

inline bool SmfValidateIndex(
	const smfHeader_t& hdr,
	const uint8_t* indexSlab,
	size_t indexSlabLen,
	const char** outErr = nullptr,
	bool strictPad = false ) noexcept
{
	auto fail = [&]( const char* msg ) noexcept -> bool
	{
		if( outErr != nullptr )
		{
			*outErr = msg;
		}
		return false;
	};

	smfIndexLayout_t layout{};
	if( !SmfComputeIndexLayout( hdr.entryCount, hdr.stringPoolBytes, layout ) )
	{
		return fail( "invalid SMF index layout" );
	}

	if( hdr.entryCount == 0u )
	{
		if( indexSlabLen != 0 || hdr.indexBytes != 0ULL || hdr.hashSlotCount != 0u || hdr.stringPoolBytes != 0u )
		{
			return fail( "non-empty index metadata on zero-entry pack" );
		}
		if( hdr.indexCRC32 != 0u )
		{
			return fail( "non-zero indexCRC32 on zero-entry pack" );
		}
		if( hdr.contentCRC32 != 0u )
		{
			return fail( "non-zero contentCRC32 on zero-entry pack" );
		}
		return true;
	}

	if( indexSlab == nullptr ||
		static_cast<uint64_t>( indexSlabLen ) != layout.indexBytes ||
		hdr.indexBytes != layout.indexBytes ||
		hdr.hashSlotCount != layout.hashSlotCount )
	{
		return fail( "index slab size mismatch" );
	}

	if( UbcCRC32( indexSlab, indexSlabLen ) != hdr.indexCRC32 )
	{
		return fail( "indexCRC32 mismatch" );
	}

	if( strictPad )
	{
		for( uint64_t p = layout.entriesBytes; p < layout.hashRelOffset; ++p )
		{
			if( indexSlab[p] != 0u )
			{
				return fail( "non-zero padding byte between entries and hash table" );
			}
		}
		for( uint64_t p = layout.hashRelOffset + layout.hashBytes; p < layout.stringPoolRelOffset; ++p )
		{
			if( indexSlab[p] != 0u )
			{
				return fail( "non-zero padding byte between hash table and string pool" );
			}
		}
	}

	if( ( reinterpret_cast<uintptr_t>( indexSlab ) & 7u ) != 0u )
	{
		return fail( "index slab is not 8-byte aligned" );
	}

	const smfEntry_t*    entries    = reinterpret_cast<const smfEntry_t*>( indexSlab );
	const smfHashSlot_t* slots      = reinterpret_cast<const smfHashSlot_t*>( indexSlab + layout.hashRelOffset );
	const char*          stringPool = reinterpret_cast<const char*>( indexSlab + layout.stringPoolRelOffset );

	const bool orderedLayout = ( ( hdr.packFlags & SMF_FLAG_ORDERED_LAYOUT ) != 0u );
	uint64_t prevEnd         = hdr.dataStartOffset;
	const char* prevName     = nullptr;
	uint16_t prevNameLen     = 0u;
	uint32_t contentCrc      = UbcCRC32_Init();
	char normBuf[SMF_MAX_PATH_LEN + 1u];

	for( uint32_t i = 0u; i < hdr.entryCount; ++i )
	{
		const smfEntry_t& e = entries[i];

		if( e.nameLen == 0u || e.nameLen > SMF_MAX_PATH_LEN )
		{
			return fail( "entry nameLen out of range" );
		}
		if( static_cast<uint64_t>( e.nameOffset ) + static_cast<uint64_t>( e.nameLen ) + 1ULL > static_cast<uint64_t>( hdr.stringPoolBytes ) )
		{
			return fail( "entry name extends past stringPool" );
		}

		const char* name = stringPool + e.nameOffset;
		if( name[e.nameLen] != '\0' )
		{
			return fail( "entry name missing NUL terminator" );
		}

		uint16_t normLen = 0u;
		if( !SmfNormalizePath( name, e.nameLen, normBuf, sizeof( normBuf ), &normLen ) ||
			normLen != e.nameLen ||
			std::memcmp( normBuf, name, e.nameLen ) != 0 )
		{
			return fail( "entry path is not canonical" );
		}

		if( i > 0u && SmfComparePath( prevName, prevNameLen, name, e.nameLen ) >= 0 )
		{
			return fail( "entries are not strictly sorted ascending" );
		}
		prevName    = name;
		prevNameLen = e.nameLen;

		if( e.timestamp < 0 )
		{
			return fail( "negative entry timestamp" );
		}
		if( ( e.flags & ~SMF_KNOWN_ENTRY_FLAGS ) != 0u )
		{
			return fail( "unknown entry flag bit set" );
		}

		if( e.uncompressedSize == 0ULL )
		{
			if( e.compression != SMF_COMP_NONE ||
				e.storedSize != 0ULL ||
				e.dataOffset != 0ULL ||
				e.uncompressedCRC32 != 0u ||
				e.storedCRC32 != 0u )
			{
				return fail( "invalid metadata for zero-byte entry" );
			}
		}
		else if( e.compression == SMF_COMP_NONE )
		{
			if( e.uncompressedSize > SMF_MAX_STORE_ENTRY_BYTES ||
				e.storedSize != e.uncompressedSize ||
				e.storedCRC32 != e.uncompressedCRC32 )
			{
				return fail( "invalid STORE entry size or CRC mismatch" );
			}
		}
		else if( e.compression == SMF_COMP_LZ4_CHUNKED )
		{
			if( e.uncompressedSize > SMF_MAX_COMPRESSED_ENTRY_BYTES || e.storedSize < 17ULL )
			{
				return fail( "invalid LZ4_CHUNKED entry size bounds" );
			}
			const uint64_t expectedChunks = ( e.uncompressedSize + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES;
			const uint64_t maxLz4Stored   = 8ULL + ( expectedChunks + 1ULL ) * 4ULL + e.uncompressedSize;
			if( e.storedSize > maxLz4Stored )
			{
				return fail( "LZ4_CHUNKED storedSize exceeds maximum framed size" );
			}
		}
		else
		{
			return fail( "unsupported entry compression codec" );
		}

		if( e.storedSize > 0ULL )
		{
			const uint64_t align = ( ( e.flags & SMF_ENTRY_ALIGN_4K ) != 0u ) ? SMF_PAGE_ALIGN : SMF_DEFAULT_ALIGN;
			if( e.dataOffset < hdr.dataStartOffset )
			{
				return fail( "entry dataOffset precedes dataStartOffset" );
			}
			if( ( e.dataOffset % align ) != 0ULL )
			{
				return fail( "entry dataOffset violates required alignment" );
			}
			if( e.dataOffset > hdr.totalFileBytes || e.storedSize > hdr.totalFileBytes - e.dataOffset )
			{
				return fail( "entry payload exceeds totalFileBytes" );
			}
			if( !orderedLayout )
			{
				if( prevEnd > e.dataOffset )
				{
					return fail( "non-monotonic or overlapping entry payload extent" );
				}
				prevEnd = e.dataOffset + e.storedSize;
			}
		}

		contentCrc = UbcCRC32_Update( contentCrc, &e.nameLen, sizeof( e.nameLen ) );
		contentCrc = UbcCRC32_Update( contentCrc, name, e.nameLen );
		contentCrc = UbcCRC32_Update( contentCrc, &e.uncompressedSize, sizeof( e.uncompressedSize ) );
		contentCrc = UbcCRC32_Update( contentCrc, &e.uncompressedCRC32, sizeof( e.uncompressedCRC32 ) );
	}

	if( UbcCRC32_Finish( contentCrc ) != hdr.contentCRC32 )
	{
		return fail( "contentCRC32 mismatch" );
	}

	// Validate hash table occupancy & range. Together with verifying SmfFindEntry(entry_i) == i
	// for every i in [0, entryCount), the pigeonhole principle guarantees exact 1:1 uniqueness,
	// valid hashTags, and zero infinite probe cycles with zero heap or scratch buffers.
	uint32_t occupiedSlots = 0u;
	for( uint32_t s = 0u; s < hdr.hashSlotCount; ++s )
	{
		if( slots[s].entryIndex == SMF_EMPTY_SLOT )
		{
			if( strictPad && slots[s].hashTag != 0u )
			{
				return fail( "non-zero hashTag in empty hash slot" );
			}
		}
		else
		{
			if( slots[s].entryIndex >= hdr.entryCount )
			{
				return fail( "hash slot entryIndex out of range" );
			}
			++occupiedSlots;
		}
	}
	if( occupiedSlots != hdr.entryCount )
	{
		return fail( "hash table occupied slot count mismatch" );
	}

	// Verify exact lookup round-trip for every entry AND hash-probe every new '/' directory prefix
	// (using sorted-order LCP skip: any '/' at pos < lcp was already probed and proven absent on i-1,
	// while pos == lcp IS probed, catching adjacent and non-adjacent {"a/b","a/b.bak","a/b/c"} clashes identically).
	const char* prevPName = nullptr;
	uint16_t    prevPLen  = 0u;
	for( uint32_t i = 0u; i < hdr.entryCount; ++i )
	{
		const smfEntry_t& e = entries[i];
		const char* name    = stringPool + e.nameOffset;

		if( SmfFindEntry( hdr, entries, slots, stringPool, name, e.nameLen ) != static_cast<int32_t>( i ) )
		{
			return fail( "hash table lookup mismatch or duplicate entryIndex" );
		}

		uint16_t lcp = 0u;
		if( prevPName != nullptr )
		{
			const uint16_t lim = ( prevPLen < e.nameLen ) ? prevPLen : e.nameLen;
			while( lcp < lim && prevPName[lcp] == name[lcp] )
			{
				++lcp;
			}
		}
		const uint16_t startPos = ( lcp > 1u ) ? lcp : 1u;
		for( uint16_t pos = startPos; pos < e.nameLen; ++pos )
		{
			if( name[pos] == '/' && name[pos - 1u] != '/' )
			{
				if( SmfFindEntry( hdr, entries, slots, stringPool, name, pos ) >= 0 )
				{
					return fail( "directory-prefix path clash" );
				}
			}
		}
		prevPName = name;
		prevPLen  = e.nameLen;
	}

	return true;
}

/*
===============================================================================
	End-Anchored Case-Insensitive Glob Matcher (* and ?)
===============================================================================
*/

inline bool SmfMatchPatternCI( const char* pattern, const char* name ) noexcept
{
	if( pattern == nullptr || name == nullptr )
	{
		return false;
	}

	const char* p     = pattern;
	const char* s     = name;
	const char* starP = nullptr;
	const char* starS = nullptr;

	while( *s != '\0' )
	{
		if( *p == '*' )
		{
			starP = p++;
			starS = s;
		}
		else if( *p == '?' ||
			( *p != '\0' && SmfCanonChar( static_cast<uint8_t>( *p ) ) == SmfCanonChar( static_cast<uint8_t>( *s ) ) ) )
		{
			++p;
			++s;
		}
		else if( starP != nullptr )
		{
			p = starP + 1;
			s = ++starS;
		}
		else
		{
			return false;
		}
	}

	while( *p == '*' )
	{
		++p;
	}
	return ( *p == '\0' );
}

/*
===============================================================================
	LZ4 Chunked Framing Validators (64-Bit Bounds-Safe)
===============================================================================
*/

inline bool SmfValidateLz4ChunkTable(
	uint64_t uncompressedSize,
	uint64_t storedSize,
	uint32_t chunkSize,
	uint32_t numChunks,
	const uint32_t* chunkOffsets,
	const char** outErr = nullptr ) noexcept
{
	auto fail = [&]( const char* msg ) noexcept -> bool
	{
		if( outErr != nullptr )
		{
			*outErr = msg;
		}
		return false;
	};

	if( chunkSize != SMF_LZ4_CHUNK_BYTES )
	{
		return fail( "LZ4 chunkSize != 65536" );
	}
	if( uncompressedSize == 0ULL || uncompressedSize > SMF_MAX_COMPRESSED_ENTRY_BYTES )
	{
		return fail( "LZ4 uncompressedSize out of range" );
	}
	const uint32_t expectedChunks = static_cast<uint32_t>( ( uncompressedSize + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES );
	if( numChunks != expectedChunks )
	{
		return fail( "LZ4 numChunks mismatch" );
	}
	if( chunkOffsets == nullptr )
	{
		return fail( "null chunkOffsets" );
	}

	const uint64_t tableBytes = 8ULL + ( static_cast<uint64_t>( numChunks ) + 1ULL ) * 4ULL;
	if( tableBytes > storedSize )
	{
		return fail( "LZ4 chunk table exceeds storedSize" );
	}
	if( static_cast<uint64_t>( chunkOffsets[0] ) != tableBytes )
	{
		return fail( "LZ4 chunkOffsets[0] != tableBytes" );
	}
	if( static_cast<uint64_t>( chunkOffsets[numChunks] ) != storedSize )
	{
		return fail( "LZ4 chunkOffsets[numChunks] != storedSize" );
	}

	for( uint32_t k = 0u; k < numChunks; ++k )
	{
		const uint32_t rawChunkLen = ( k + 1u < numChunks )
			? SMF_LZ4_CHUNK_BYTES
			: static_cast<uint32_t>( uncompressedSize - static_cast<uint64_t>( k ) * static_cast<uint64_t>( SMF_LZ4_CHUNK_BYTES ) );
		const uint32_t curOff  = chunkOffsets[k];
		const uint32_t nextOff = chunkOffsets[k + 1u];
		if( curOff >= nextOff )
		{
			return fail( "non-increasing LZ4 chunk offset" );
		}
		const uint32_t chunkLen = nextOff - curOff;
		if( chunkLen == 0u || chunkLen > rawChunkLen )
		{
			return fail( "LZ4 chunk length exceeds rawChunkLen" );
		}
	}

	return true;
}

// Exact 16-byte ReadEntryHeader chunk-0 probe validator.
// Validates numChunks BEFORE computing off0 == 8 + (numChunks + 1) * 4 to prevent 32-bit wrap!
inline bool SmfValidateLz4Chunk0Header(
	uint64_t uncompressedSize,
	uint64_t storedSize,
	uint32_t chunkSize,
	uint32_t numChunks,
	uint32_t off0,
	uint32_t off1,
	uint32_t* outChunk0Len,
	uint32_t* outRawChunk0Len,
	const char** outErr = nullptr ) noexcept
{
	auto fail = [&]( const char* msg ) noexcept -> bool
	{
		if( outErr != nullptr )
		{
			*outErr = msg;
		}
		return false;
	};

	if( chunkSize != SMF_LZ4_CHUNK_BYTES )
	{
		return fail( "LZ4 chunkSize != 65536" );
	}
	if( uncompressedSize == 0ULL || uncompressedSize > SMF_MAX_COMPRESSED_ENTRY_BYTES )
	{
		return fail( "LZ4 uncompressedSize out of range" );
	}
	const uint32_t expectedChunks = static_cast<uint32_t>( ( uncompressedSize + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES );
	if( numChunks != expectedChunks )
	{
		return fail( "LZ4 numChunks mismatch" );
	}

	const uint64_t expectedOff0 = 8ULL + ( static_cast<uint64_t>( numChunks ) + 1ULL ) * 4ULL;
	if( static_cast<uint64_t>( off0 ) != expectedOff0 )
	{
		return fail( "LZ4 chunk0 off0 mismatch" );
	}
	if( static_cast<uint64_t>( off0 ) >= static_cast<uint64_t>( off1 ) || static_cast<uint64_t>( off1 ) > storedSize )
	{
		return fail( "LZ4 chunk0 off1 out of bounds" );
	}

	const uint32_t rawChunk0Len = ( uncompressedSize < static_cast<uint64_t>( SMF_LZ4_CHUNK_BYTES ) )
		? static_cast<uint32_t>( uncompressedSize )
		: SMF_LZ4_CHUNK_BYTES;
	const uint32_t chunk0Len = off1 - off0;
	if( chunk0Len == 0u || chunk0Len > rawChunk0Len )
	{
		return fail( "LZ4 chunk0 length exceeds rawChunk0Len" );
	}

	if( outChunk0Len != nullptr )
	{
		*outChunk0Len = chunk0Len;
	}
	if( outRawChunk0Len != nullptr )
	{
		*outRawChunk0Len = rawChunk0Len;
	}
	return true;
}

#endif /* !__SMF_FORMAT_H__ */
