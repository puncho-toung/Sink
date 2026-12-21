#ifndef __FNV64_H__
#define __FNV64_H__

/*
===============================================================================

	64-bit FNV-1a Hashing (header-only, engine + standalone tools)

===============================================================================
*/

#include <cstddef>
#include <cstdint>
#include <cstring>

static constexpr uint64_t FNV64_OFFSET_BASIS = 14695981039346656037ULL;
static constexpr uint64_t FNV64_PRIME = 1099511628211ULL;

inline uint64_t FNV64_Init()
{
	return FNV64_OFFSET_BASIS;
}

inline uint64_t FNV64_Update( uint64_t h, const void* data, size_t len )
{
	if( data == nullptr || len == 0 )
	{
		return h;
	}
	const uint8_t* p = static_cast<const uint8_t*>( data );
	for( size_t i = 0; i < len; ++i )
	{
		h ^= static_cast<uint64_t>( p[i] );
		h *= FNV64_PRIME;
	}
	return h;
}

inline uint64_t FNV64_UpdateU8( uint64_t h, uint8_t v )
{
	h ^= static_cast<uint64_t>( v );
	h *= FNV64_PRIME;
	return h;
}

inline uint64_t FNV64_UpdateU16( uint64_t h, uint16_t v )
{
	const uint8_t b[2] =
	{
		static_cast<uint8_t>( v & 0xFFu ),
		static_cast<uint8_t>( ( v >> 8 ) & 0xFFu )
	};
	return FNV64_Update( h, b, sizeof( b ) );
}

inline uint64_t FNV64_UpdateU32( uint64_t h, uint32_t v )
{
	const uint8_t b[4] =
	{
		static_cast<uint8_t>( v & 0xFFu ),
		static_cast<uint8_t>( ( v >> 8 ) & 0xFFu ),
		static_cast<uint8_t>( ( v >> 16 ) & 0xFFu ),
		static_cast<uint8_t>( ( v >> 24 ) & 0xFFu )
	};
	return FNV64_Update( h, b, sizeof( b ) );
}

inline uint64_t FNV64_UpdateI32( uint64_t h, int32_t v )
{
	return FNV64_UpdateU32( h, static_cast<uint32_t>( v ) );
}

inline uint64_t FNV64_UpdateU64( uint64_t h, uint64_t v )
{
	const uint8_t b[8] =
	{
		static_cast<uint8_t>( v & 0xFFu ),
		static_cast<uint8_t>( ( v >> 8 ) & 0xFFu ),
		static_cast<uint8_t>( ( v >> 16 ) & 0xFFu ),
		static_cast<uint8_t>( ( v >> 24 ) & 0xFFu ),
		static_cast<uint8_t>( ( v >> 32 ) & 0xFFu ),
		static_cast<uint8_t>( ( v >> 40 ) & 0xFFu ),
		static_cast<uint8_t>( ( v >> 48 ) & 0xFFu ),
		static_cast<uint8_t>( ( v >> 56 ) & 0xFFu )
	};
	return FNV64_Update( h, b, sizeof( b ) );
}

inline uint64_t FNV64_UpdateFloat( uint64_t h, float v )
{
	if( v == 0.0f )
	{
		v = 0.0f;
	}
	uint32_t bits = 0;
	std::memcpy( &bits, &v, sizeof( bits ) );
	return FNV64_UpdateU32( h, bits );
}

inline uint64_t FNV64_HashMutableAreas( const uint8_t* mutableArea, uint32_t numAreas )
{
	uint64_t h = FNV64_Init();
	uint32_t count = 0;
	if( mutableArea != nullptr )
	{
		for( uint32_t a = 0; a < numAreas; ++a )
		{
			if( mutableArea[a] != 0 )
			{
				h = FNV64_UpdateU32( h, a );
				count++;
			}
		}
	}
	h = FNV64_UpdateU32( h, count );
	return h;
}

#endif /* !__FNV64_H__ */
