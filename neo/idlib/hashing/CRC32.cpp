#include "precompiled.h"
#pragma hdrstop

/*
   CRC-32 (IEEE 802.3, polynomial 0xEDB88320)
   Slicing-by-8 implementation, bit-identical to UbcCRC32 in BinaryContainerFormat.h.
*/

#if defined( __BYTE_ORDER__ )
	static_assert( __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "Slicing-by-8 CRC32 requires little-endian host" );
#elif !( defined( _MSC_VER ) && ( defined( _M_X64 ) || defined( _M_IX86 ) || defined( _M_ARM64 ) ) )
	#error "Slicing-by-8 CRC32 requires little-endian host"
#endif

#define CRC32_INIT_VALUE	0xffffffffu
#define CRC32_XOR_VALUE		0xffffffffu

struct crc32Slice8Tables_t
{
	uint32 t[8][256];

	constexpr crc32Slice8Tables_t() noexcept : t{}
	{
		for( uint32 i = 0; i < 256u; ++i )
		{
			uint32 c = i;
			for( int b = 0; b < 8; ++b )
			{
				c = ( ( c & 1u ) != 0u ) ? ( 0xEDB88320u ^ ( c >> 1 ) ) : ( c >> 1 );
			}
			t[0][i] = c;
		}
		for( uint32 s = 1u; s < 8u; ++s )
		{
			for( uint32 i = 0; i < 256u; ++i )
			{
				const uint32 prev = t[s - 1u][i];
				t[s][i] = t[0][prev & 0xFFu] ^ ( prev >> 8 );
			}
		}
	}
};

static const crc32Slice8Tables_t crc32Slice8Tables{};

// RB: 64 bit fixes, changed long to int
void CRC32_InitChecksum( unsigned int& crcvalue )
{
	crcvalue = CRC32_INIT_VALUE;
}

void CRC32_Update( unsigned int& crcvalue, const byte data )
{
	crcvalue = crc32Slice8Tables.t[0][( crcvalue ^ ( unsigned int )data ) & 0xFFu] ^ ( crcvalue >> 8 );
}

void CRC32_UpdateChecksum( unsigned int& crcvalue, const void* data, size_t length )
{
	if( data == NULL || length == 0 || length > ( size_t )PTRDIFF_MAX )
	{
		return;
	}

	const uint32( &T )[8][256] = crc32Slice8Tables.t;
	const byte* p = ( const byte* )data;
	uint32 crc = ( uint32 )crcvalue;

	// Process unaligned head bytes up to an 8-byte boundary
	while( length > 0 && ( ( uintptr_t )p & 7u ) != 0u )
	{
		crc = T[0][( crc ^ ( uint32 )( *p++ ) ) & 0xFFu] ^ ( crc >> 8 );
		--length;
	}

	// Slicing-by-8 main loop (memcpy avoids strict-aliasing UB)
	while( length >= 8 )
	{
		uint32 lo = 0;
		uint32 hi = 0;
		memcpy( &lo, p, sizeof( lo ) );
		memcpy( &hi, p + 4, sizeof( hi ) );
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
		length -= 8;
	}

	// Process trailing 0..7 bytes
	while( length > 0 )
	{
		crc = T[0][( crc ^ ( uint32 )( *p++ ) ) & 0xFFu] ^ ( crc >> 8 );
		--length;
	}

	crcvalue = ( unsigned int )crc;
}

void CRC32_FinishChecksum( unsigned int& crcvalue )
{
	crcvalue ^= CRC32_XOR_VALUE;
}

unsigned int CRC32_BlockChecksum( const void* data, size_t length )
{
	unsigned int crc;

	CRC32_InitChecksum( crc );
	CRC32_UpdateChecksum( crc, data, length );
	CRC32_FinishChecksum( crc );
	return crc;
}

// Legacy linker compatibility for neo/sys/Snapshot_Jobs.cpp's local block-scope extern declaration.
unsigned int CRC32_BlockChecksum( const void* data, int length )
{
	if( length <= 0 )
	{
		return CRC32_BlockChecksum( data, ( size_t )0 );
	}
	return CRC32_BlockChecksum( data, ( size_t )length );
}
// RB end

//puncho start - content check (P1-A3a, P1-A3b): the runs between '\r's, found with memchr
void CRC32_UpdateChecksumNoCR( unsigned int& crcvalue, const char* text, int length )
{
	if( text == NULL || length <= 0 )
	{
		return;
	}

	const char* end = text + length;
	while( text < end )
	{
		const size_t remaining = ( size_t )( end - text );
		const char* cr = ( const char* )memchr( text, '\r', remaining );
		if( cr == NULL )
		{
			CRC32_UpdateChecksum( crcvalue, text, remaining );
			break;
		}
		CRC32_UpdateChecksum( crcvalue, text, ( size_t )( cr - text ) );
		text = cr + 1;
	}
}
//puncho end
