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

#ifndef __BINARY_CONTAINER_FORMAT_H__
#define __BINARY_CONTAINER_FORMAT_H__

/*
===============================================================================

	Unified Binary Container (UBC1) Pure C++17 Wire Format Header
	Zero idlib types or linkage; safe to include from RBDoom3BFG, rbdmap,
	rbgltfconv, aasrouterbake, and smfpack. NOT included in precompiled.h.

===============================================================================
*/

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#if defined( __BYTE_ORDER__ )
	static_assert( __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "UBC1 requires little-endian host" );
#elif !( defined( _MSC_VER ) && ( defined( _M_X64 ) || defined( _M_IX86 ) || defined( _M_ARM64 ) ) )
	#error "UBC1 requires little-endian host"
#endif

inline constexpr char     UBC_MAGIC[4]               = { 'U', 'B', 'C', '1' };
inline constexpr uint16_t UBC_MAX_SECTIONS           = 128u;
inline constexpr uint32_t UBC_IO_CHUNK_BYTES         = 65536u;

inline constexpr uint16_t UBC_FLAG_SECTION_CRCS      = ( 1u << 0 );
inline constexpr uint16_t UBC_FLAG_ALIGN_64          = ( 1u << 1 ); // default section align = 64 B (else 16 B)
inline constexpr uint16_t UBC_FLAG_FROM_SOURCE_CACHE = ( 1u << 2 ); // derived generated/* cache -> Cache_IsFresh()
inline constexpr uint16_t UBC_FLAG_HAS_CONTENT_HASH  = ( 1u << 3 ); // contentHash64 populated
inline constexpr uint16_t UBC_FLAG_PAGED_SECTIONS    = ( 1u << 4 ); // reserved for OD-8 .baas v2
inline constexpr uint16_t UBC_KNOWN_CONTAINER_FLAGS  = 0x001Fu;

inline constexpr uint16_t UBC_SEC_FLAG_HAS_CRC32     = ( 1u << 0 );
inline constexpr uint16_t UBC_SEC_FLAG_REQUIRED      = ( 1u << 1 ); // unknown REQUIRED section MUST reject file
inline constexpr uint16_t UBC_SEC_FLAG_BULK_MEDIA    = ( 1u << 2 ); // skip eager sync CRC at bc_verifyCRC 1
inline constexpr uint16_t UBC_SEC_FLAG_ALIGN_64      = ( 1u << 3 ); // 64-B file + slab offset alignment (default 16 B)
inline constexpr uint16_t UBC_SEC_FLAG_ALIGN_4K      = ( 1u << 4 ); // reserved for OD-8 paged streaming
inline constexpr uint16_t UBC_SEC_KNOWN_FLAGS        = 0x001Fu;

struct ubcHeader_t
{
	char     magic[4];         //  0..3   'U','B','C','1'
	char     assetType[4];     //  4..7   Printable ASCII FourCC
	uint16_t formatVersion;    //  8..9   Asset schema version (>= 1)
	uint16_t containerFlags;   // 10..11  UBC_FLAG_* (unknown bits rejected)
	uint32_t sourceCRC;        // 12..15  FIXED OFFSET 12 (mapFileCRC / geometryCRC / optionsCRC)
	uint64_t contentHash64;    // 16..23  FIXED OFFSET 16 (compileId / aasContentHash64 / cook recipe hash)
	int64_t  sourceTimestamp;  // 24..31  Primary source ID_TIME_T (0 for direct compiles / stripped prod)
	uint64_t totalFileBytes;   // 32..39  Exact file size in bytes (O(1) truncation/append check)
	uint64_t sourceLength;     // 40..47  Primary source byte length for Cache_IsFresh() (0 for direct compiles)
	uint32_t assetFlags;       // 48..51  Asset-specific opaque flags
	uint16_t numSections;      // 52..53  0..128; directory always occupies [64 .. 64 + numSections * 32)
	uint16_t reserved;         // 54..55  Must be 0 in UBC1 (rejected if non-zero)
	uint32_t sectionsCRC32;    // 56..59  CRC32 of ubcSectionEntry_t[numSections] at offset 64
	uint32_t headerCRC32;      // 60..63  CRC32 of header bytes [0..59] (protects ALL fields incl. sectionsCRC32)
};
static_assert( sizeof( ubcHeader_t ) == 64 );
static_assert( std::is_trivially_copyable_v< ubcHeader_t > );
static_assert( offsetof( ubcHeader_t, sourceCRC ) == 12 );
static_assert( offsetof( ubcHeader_t, contentHash64 ) == 16 );
static_assert( offsetof( ubcHeader_t, headerCRC32 ) == 60 );

struct ubcSectionEntry_t
{
	char     fourCC[4];        //  0..3   Printable ASCII FourCC, unique within container
	uint16_t sectionVersion;   //  4..5   Per-section schema version
	uint16_t flags;            //  6..7   UBC_SEC_FLAG_*
	uint64_t offset;           //  8..15  >= 64 + numSections*32, aligned to 16/64/4096 B
	uint64_t size;             // 16..23  Exact unpadded payload byte count
	uint32_t crc32;            // 24..27  Slicing-by-8 IEEE 802.3 CRC32 of [offset .. offset + size)
	uint32_t elemCount;        // 28..31  Optional element count for fixed-stride arrays (0 = blob)
};
static_assert( sizeof( ubcSectionEntry_t ) == 32 );
static_assert( std::is_trivially_copyable_v< ubcSectionEntry_t > );

/*
===============================================================================
	Alignment & FourCC Helpers
===============================================================================
*/

inline uint64_t UbcAlignUp( uint64_t value, uint64_t align ) noexcept
{
	if( align <= 1ULL )
	{
		return value;
	}
	const uint64_t mask = align - 1ULL;
	if( value > UINT64_MAX - mask )
	{
		return UINT64_MAX;
	}
	return ( value + mask ) & ~mask;
}

inline bool UbcIsPrintableFourCC( const char fourCC[4] ) noexcept
{
	if( fourCC == nullptr )
	{
		return false;
	}
	for( int i = 0; i < 4; ++i )
	{
		const uint8_t c = static_cast<uint8_t>( fourCC[i] );
		if( c < 0x20u || c > 0x7Eu )
		{
			return false;
		}
	}
	return true;
}

/*
===============================================================================
	Inline Slicing-by-8 IEEE 802.3 CRC32 (Polynomial 0xEDB88320)
	Standard test vector: UbcCRC32("123456789", 9) == 0xCBF43926u
===============================================================================
*/

struct ubcCrc32Tables_t
{
	uint32_t t[8][256];

	constexpr ubcCrc32Tables_t() noexcept : t{}
	{
		for( uint32_t i = 0; i < 256u; ++i )
		{
			uint32_t c = i;
			for( int b = 0; b < 8; ++b )
			{
				c = ( ( c & 1u ) != 0u ) ? ( 0xEDB88320u ^ ( c >> 1 ) ) : ( c >> 1 );
			}
			t[0][i] = c;
		}
		for( uint32_t s = 1u; s < 8u; ++s )
		{
			for( uint32_t i = 0; i < 256u; ++i )
			{
				const uint32_t prev = t[s - 1u][i];
				t[s][i] = t[0][prev & 0xFFu] ^ ( prev >> 8 );
			}
		}
	}
};

inline const ubcCrc32Tables_t& UbcCRC32_Tables() noexcept
{
	static const ubcCrc32Tables_t tables{};
	return tables;
}

inline uint32_t UbcCRC32_Init() noexcept
{
	return 0xFFFFFFFFu;
}

inline uint32_t UbcCRC32_Update( uint32_t crc, const void* data, size_t len ) noexcept
{
	if( data == nullptr || len == 0 )
	{
		return crc;
	}

	const auto& T = UbcCRC32_Tables().t;
	const uint8_t* p = static_cast<const uint8_t*>( data );

	// Process unaligned head bytes safely up to an 8-byte boundary
	while( len > 0 && ( reinterpret_cast<uintptr_t>( p ) & 7u ) != 0u )
	{
		crc = T[0][( crc ^ static_cast<uint32_t>( *p++ ) ) & 0xFFu] ^ ( crc >> 8 );
		--len;
	}

	// Slicing-by-8 main loop (zero strict-aliasing UB via std::memcpy)
	while( len >= 8 )
	{
		uint32_t lo = 0;
		uint32_t hi = 0;
		std::memcpy( &lo, p, sizeof( lo ) );
		std::memcpy( &hi, p + 4, sizeof( hi ) );
		lo ^= crc;
		crc = T[7][lo & 0xFFu]
			^ T[6][( lo >> 8 ) & 0xFFu]
			^ T[5][( lo >> 16 ) & 0xFFu]
			^ T[4][( lo >> 24 ) & 0xFFu]
			^ T[3][hi & 0xFFu]
			^ T[2][( hi >> 8 ) & 0xFFu]
			^ T[1][( hi >> 16 ) & 0xFFu]
			^ T[0][( hi >> 24 ) & 0xFFu];
		p += 8;
		len -= 8;
	}

	// Process trailing 0..7 bytes
	while( len > 0 )
	{
		crc = T[0][( crc ^ static_cast<uint32_t>( *p++ ) ) & 0xFFu] ^ ( crc >> 8 );
		--len;
	}

	return crc;
}

inline uint32_t UbcCRC32_Finish( uint32_t crc ) noexcept
{
	return crc ^ 0xFFFFFFFFu;
}

inline uint32_t UbcCRC32( const void* data, size_t len ) noexcept
{
	return UbcCRC32_Finish( UbcCRC32_Update( UbcCRC32_Init(), data, len ) );
}

/*
===============================================================================
	Pure-POD Bounds-Checked Little-Endian Span Reader (Sticky ok Flag)
===============================================================================
*/

struct ubcSpanReader_t
{
	const uint8_t* data = nullptr;
	size_t         size = 0;
	size_t         pos  = 0;
	bool           ok   = true;

	ubcSpanReader_t() noexcept = default;

	ubcSpanReader_t( const void* ptr, size_t len ) noexcept
		: data( static_cast<const uint8_t*>( ptr ) )
		, size( len )
		, pos( 0 )
		, ok( ( ptr != nullptr ) || ( len == 0 ) )
	{
	}

	bool Ok() const noexcept
	{
		return ok;
	}

	size_t Pos() const noexcept
	{
		return pos;
	}

	size_t Size() const noexcept
	{
		return size;
	}

	size_t Remaining() const noexcept
	{
		return ( ok && pos <= size ) ? ( size - pos ) : 0;
	}

	bool Seek( size_t offset ) noexcept
	{
		if( !ok || offset > size )
		{
			ok = false;
			return false;
		}
		pos = offset;
		return true;
	}

	bool Skip( size_t count ) noexcept
	{
		if( !ok || count > size - pos )
		{
			ok = false;
			return false;
		}
		pos += count;
		return true;
	}

	bool Bytes( void* dst, size_t count ) noexcept
	{
		if( !ok || count > size - pos )
		{
			ok = false;
			return false;
		}
		if( count > 0 )
		{
			if( dst == nullptr )
			{
				ok = false;
				return false;
			}
			std::memcpy( dst, data + pos, count );
			pos += count;
		}
		return true;
	}

	const uint8_t* View( size_t count ) noexcept
	{
		if( !ok || count > size - pos )
		{
			ok = false;
			return nullptr;
		}
		if( count == 0 )
		{
			static const uint8_t kEmpty = 0u;
			return ( data != nullptr ) ? ( data + pos ) : &kEmpty;
		}
		const uint8_t* ptr = data + pos;
		pos += count;
		return ptr;
	}

	template< typename T >
	bool ReadPOD( T& out ) noexcept
	{
		static_assert( std::is_trivially_copyable_v< T > );
		if( !Bytes( &out, sizeof( T ) ) )
		{
			out = T{};
			return false;
		}
		return true;
	}

	bool ReadU8( uint8_t& out ) noexcept   { return ReadPOD( out ); }
	bool ReadU16( uint16_t& out ) noexcept { return ReadPOD( out ); }
	bool ReadU32( uint32_t& out ) noexcept { return ReadPOD( out ); }
	bool ReadU64( uint64_t& out ) noexcept { return ReadPOD( out ); }
	bool ReadI32( int32_t& out ) noexcept  { return ReadPOD( out ); }
	bool ReadI64( int64_t& out ) noexcept  { return ReadPOD( out ); }
	bool ReadF32( float& out ) noexcept    { return ReadPOD( out ); }

	uint8_t  ReadU8() noexcept  { uint8_t v = 0;  ReadPOD( v ); return v; }
	uint16_t ReadU16() noexcept { uint16_t v = 0; ReadPOD( v ); return v; }
	uint32_t ReadU32() noexcept { uint32_t v = 0; ReadPOD( v ); return v; }
	uint64_t ReadU64() noexcept { uint64_t v = 0; ReadPOD( v ); return v; }
	int32_t  ReadI32() noexcept { int32_t v = 0;  ReadPOD( v ); return v; }
	int64_t  ReadI64() noexcept { int64_t v = 0;  ReadPOD( v ); return v; }
	float    ReadF32() noexcept { float v = 0.0f; ReadPOD( v ); return v; }
};

#endif /* !__BINARY_CONTAINER_FORMAT_H__ */
