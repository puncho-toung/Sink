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

#include "BinaryContainer.h"
#include "FileSystem_local.h"

#include <atomic>
#include <thread>
#include <vector>

#if !defined( _WIN32 )
	#include <dirent.h>
	#include <errno.h>
	#include <stdlib.h>
	#include <sys/stat.h>
	#include <unistd.h>
#endif

idCVar bc_verifyCRC( "bc_verifyCRC", "1", CVAR_SYSTEM | CVAR_INTEGER,
					 "UBC1 verification level: 0=header+dir, 1=header+dir+meta (default), 2=all sections + 0x00 pad", 0, 2 );
idCVar bc_atomicSync( "bc_atomicSync", "1", CVAR_SYSTEM | CVAR_BOOL,
					  "Sync durable primary compiler outputs via fsync/FlushFileBuffers before atomic rename" );
idCVar bc_upgradeCaches( "bc_upgradeCaches", "0", CVAR_SYSTEM | CVAR_BOOL,
						 "Opt-in eager upgrade of valid legacy dev caches to UBC1" );

namespace
{

uint64_t UbcRequiredSectionAlign( uint16_t containerFlags, uint16_t sectionFlags ) noexcept
{
	if( ( sectionFlags & UBC_SEC_FLAG_ALIGN_4K ) != 0 )
	{
		return 4096ULL;
	}
	if( ( sectionFlags & UBC_SEC_FLAG_ALIGN_64 ) != 0 || ( containerFlags & UBC_FLAG_ALIGN_64 ) != 0 )
	{
		return 64ULL;
	}
	return 16ULL;
}

bool VerifyAllZeroBytes( const byte* ptr, size_t len ) noexcept
{
	for( size_t i = 0; i < len; ++i )
	{
		if( ptr[ i ] != 0 )
		{
			return false;
		}
	}
	return true;
}

bool VerifyPositionedZeroRange( const idPositionedFile& pf, uint64_t startOffset, uint64_t endOffset, byte* ioBuf, size_t ioBufSize, idStr* outError )
{
	if( endOffset <= startOffset )
	{
		return true;
	}
	uint64_t pos = startOffset;
	while( pos < endOffset )
	{
		const size_t chunk = ( size_t )Min<uint64_t>( endOffset - pos, ( uint64_t )ioBufSize );
		const int64 got = pf.ReadAt( pos, ioBuf, chunk, false );
		if( got != ( int64 )chunk )
		{
			if( outError != NULL )
			{
				outError->Format( "I/O read error while checking zero padding at offset %llu", ( unsigned long long )pos );
			}
			return false;
		}
		if( !VerifyAllZeroBytes( ioBuf, chunk ) )
		{
			if( outError != NULL )
			{
				outError->Format( "Non-zero alignment/gap padding byte in [%llu..%llu)",
								  ( unsigned long long )pos, ( unsigned long long )( pos + chunk ) );
			}
			return false;
		}
		pos += chunk;
	}
	return true;
}

} // namespace

/*
===============================================================================
	idBinSpanReader
===============================================================================
*/

bool idBinSpanReader::ReadIdStr( idStr& out, uint32_t maxLen )
{
	out.Clear();
	uint32_t len = 0;
	if( !reader.ReadU32( len ) )
	{
		return false;
	}
	if( len > maxLen || ( size_t )len > reader.Remaining() )
	{
		reader.ok = false;
		return false;
	}
	if( len == 0 )
	{
		return true;
	}
	const uint8_t* ptr = reader.View( ( size_t )len );
	if( ptr == nullptr )
	{
		return false;
	}
	if( memchr( ptr, '\0', ( size_t )len ) != NULL )
	{
		reader.ok = false;
		return false;
	}
	out.Append( ( const char* )ptr, ( int )len );
	return true;
}

bool idBinSpanReader::ReadVec2( idVec2& out ) noexcept
{
	float f[ 2 ];
	if( !reader.Bytes( f, sizeof( f ) ) )
	{
		out.Zero();
		return false;
	}
	out.Set( f[ 0 ], f[ 1 ] );
	return true;
}

bool idBinSpanReader::ReadVec3( idVec3& out ) noexcept
{
	float f[ 3 ];
	if( !reader.Bytes( f, sizeof( f ) ) )
	{
		out.Zero();
		return false;
	}
	out.Set( f[ 0 ], f[ 1 ], f[ 2 ] );
	return true;
}

bool idBinSpanReader::ReadVec4( idVec4& out ) noexcept
{
	float f[ 4 ];
	if( !reader.Bytes( f, sizeof( f ) ) )
	{
		out.Zero();
		return false;
	}
	out.Set( f[ 0 ], f[ 1 ], f[ 2 ], f[ 3 ] );
	return true;
}

bool idBinSpanReader::ReadBounds( idBounds& out ) noexcept
{
	float f[ 6 ];
	if( !reader.Bytes( f, sizeof( f ) ) )
	{
		out.Clear();
		return false;
	}
	out[ 0 ].Set( f[ 0 ], f[ 1 ], f[ 2 ] );
	out[ 1 ].Set( f[ 3 ], f[ 4 ], f[ 5 ] );
	return true;
}

bool idBinSpanReader::ReadMat3( idMat3& out ) noexcept
{
	float f[ 9 ];
	if( !reader.Bytes( f, sizeof( f ) ) )
	{
		out.Identity();
		return false;
	}
	out[ 0 ].Set( f[ 0 ], f[ 1 ], f[ 2 ] );
	out[ 1 ].Set( f[ 3 ], f[ 4 ], f[ 5 ] );
	out[ 2 ].Set( f[ 6 ], f[ 7 ], f[ 8 ] );
	return true;
}

/*
===============================================================================
	idBinOwnedSlab
===============================================================================
*/

idBinOwnedSlab::idBinOwnedSlab() noexcept
	: data( NULL )
	, size( 0 )
	, adoptedZeroCopy( false )
{
}

idBinOwnedSlab::~idBinOwnedSlab()
{
	Reset();
}

idBinOwnedSlab::idBinOwnedSlab( idBinOwnedSlab&& other ) noexcept
	: data( other.data )
	, size( other.size )
	, adoptedZeroCopy( other.adoptedZeroCopy )
{
	other.data = NULL;
	other.size = 0;
	other.adoptedZeroCopy = false;
}

idBinOwnedSlab& idBinOwnedSlab::operator=( idBinOwnedSlab&& other ) noexcept
{
	if( this != &other )
	{
		Reset();
		data = other.data;
		size = other.size;
		adoptedZeroCopy = other.adoptedZeroCopy;
		other.data = NULL;
		other.size = 0;
		other.adoptedZeroCopy = false;
	}
	return *this;
}

void idBinOwnedSlab::Reset() noexcept
{
	if( data != NULL )
	{
		Mem_FreeAligned( data );
		data = NULL;
	}
	size = 0;
	adoptedZeroCopy = false;
}

bool idBinOwnedSlab::Allocate( size_t bytes, memTag_t tag )
{
	Reset();
	if( bytes == 0 )
	{
		return true;
	}
	byte* p = ( byte* )Mem_AllocAligned( bytes, 64, tag );
	if( p == NULL )
	{
		return false;
	}
	data = p;
	size = bytes;
	adoptedZeroCopy = false;
	return true;
}

bool idBinOwnedSlab::AdoptRaw( byte* alignedPtr, size_t bytes, bool wasZeroCopy )
{
	Reset();
	if( bytes > 0 && alignedPtr == NULL )
	{
		return false;
	}
	if( alignedPtr != NULL && ( ( reinterpret_cast<uintptr_t>( alignedPtr ) & 63u ) != 0 ) )
	{
		return false;
	}
	data = alignedPtr;
	size = bytes;
	adoptedZeroCopy = wasZeroCopy;
	return true;
}

bool idBinOwnedSlab::AdoptOrRead( idFile* file, size_t maxBytes )
{
	Reset();
	if( file == NULL )
	{
		return false;
	}

	// 1. Try zero-copy 64-B-aligned buffer adoption first.
	int64 len64 = 0;
	byte* detached = file->DetachBuffer( &len64, 64 );
	if( detached != NULL )
	{
		if( len64 < 0 || ( uint64_t )len64 > ( uint64_t )maxBytes )
		{
			Mem_FreeAligned( detached );
			return false;
		}
		data = detached;
		size = ( size_t )len64;
		adoptedZeroCopy = true;
		return true;
	}

	// 2. Fallback: single 64-B-aligned slab read in 1 sequential pass.
	len64 = file->Length64();
	if( len64 < 0 || ( uint64_t )len64 > ( uint64_t )maxBytes )
	{
		return false;
	}

	// Rewind to byte 0 whenever not already at offset 0 (mandatory for dual-magic
	// loaders that sniffed 4 bytes, while avoiding redundant seeks on fresh 0-offset streams).
	if( file->Tell64() != 0 )
	{
		if( file->Seek64( 0, FS_SEEK_SET ) != 0 )
		{
			return false;
		}
	}

	if( len64 == 0 )
	{
		return true;
	}

	const size_t totalBytes = ( size_t )len64;
	byte* buf = ( byte* )Mem_AllocAligned( totalBytes, 64, TAG_IDFILE );
	if( buf == NULL )
	{
		return false;
	}

	size_t offset = 0;
	while( offset < totalBytes )
	{
		const size_t rem = totalBytes - offset;
		const int chunk = ( rem > ( size_t )0x40000000u ) ? ( int )0x40000000u : ( int )rem;
		const int got = file->Read( buf + offset, chunk );
		if( got <= 0 )
		{
			Mem_FreeAligned( buf );
			return false;
		}
		offset += ( size_t )got;
	}

	data = buf;
	size = totalBytes;
	adoptedZeroCopy = false;
	return true;
}

/*
===============================================================================
	idBinContainerReader
===============================================================================
*/

idBinContainerReader::idBinContainerReader()
	: valid( false )
{
	memset( &header, 0, sizeof( header ) );
	memset( sections, 0, sizeof( sections ) );
}

void idBinContainerReader::Reset()
{
	slab.Reset();
	memset( &header, 0, sizeof( header ) );
	memset( sections, 0, sizeof( sections ) );
	valid = false;
	lastError.Clear();
}

bool idBinContainerReader::ValidateHeaderAndDirectory( const ubcHeader_t& hdr,
													   const ubcSectionEntry_t* dir,
													   uint64_t actualFileBytes,
													   const char* expectedAssetType,
													   uint16_t minVer,
													   uint16_t maxVer,
													   idStr* outError )
{
	auto fail = [&]( const char* fmt, ... ) -> bool
	{
		if( outError != NULL )
		{
			char buf[ 512 ];
			va_list args;
			va_start( args, fmt );
			idStr::vsnPrintf( buf, sizeof( buf ), fmt, args );
			va_end( args );
			buf[ sizeof( buf ) - 1 ] = '\0';
			*outError = buf;
		}
		return false;
	};

	if( actualFileBytes < sizeof( ubcHeader_t ) )
	{
		return fail( "truncated UBC1 header (%llu < 64 bytes)", ( unsigned long long )actualFileBytes );
	}

	if( memcmp( hdr.magic, UBC_MAGIC, sizeof( UBC_MAGIC ) ) != 0 )
	{
		return fail( "invalid UBC1 magic" );
	}

	if( !UbcIsPrintableFourCC( hdr.assetType ) )
	{
		return fail( "non-printable UBC1 assetType" );
	}

	if( expectedAssetType != NULL && expectedAssetType[ 0 ] != '\0' )
	{
		const bool hasFourBytes = ( expectedAssetType[ 0 ] != '\0' &&
									expectedAssetType[ 1 ] != '\0' &&
									expectedAssetType[ 2 ] != '\0' &&
									expectedAssetType[ 3 ] != '\0' );
		if( !hasFourBytes || memcmp( hdr.assetType, expectedAssetType, 4 ) != 0 )
		{
			return fail( "unexpected assetType '%.4s' (expected '%.4s')", hdr.assetType, expectedAssetType );
		}
	}

	if( hdr.formatVersion < 1 || hdr.formatVersion < minVer || hdr.formatVersion > maxVer )
	{
		return fail( "unsupported formatVersion %u (allowed %u..%u)",
					 ( unsigned int )hdr.formatVersion, ( unsigned int )minVer, ( unsigned int )maxVer );
	}

	if( ( hdr.containerFlags & ~UBC_KNOWN_CONTAINER_FLAGS ) != 0 )
	{
		return fail( "unknown containerFlags 0x%04x", ( unsigned int )hdr.containerFlags );
	}

	if( hdr.reserved != 0 )
	{
		return fail( "non-zero header.reserved (%u)", ( unsigned int )hdr.reserved );
	}

	if( hdr.numSections > UBC_MAX_SECTIONS )
	{
		return fail( "numSections %u exceeds UBC_MAX_SECTIONS (%u)",
					 ( unsigned int )hdr.numSections, ( unsigned int )UBC_MAX_SECTIONS );
	}

	if( hdr.totalFileBytes != actualFileBytes )
	{
		return fail( "totalFileBytes mismatch (header=%llu actual=%llu)",
					 ( unsigned long long )hdr.totalFileBytes, ( unsigned long long )actualFileBytes );
	}

	const uint32_t expectedHdrCRC = UbcCRC32( &hdr, offsetof( ubcHeader_t, headerCRC32 ) );
	if( hdr.headerCRC32 != expectedHdrCRC )
	{
		return fail( "headerCRC32 mismatch (stored=0x%08x computed=0x%08x)",
					 ( unsigned int )hdr.headerCRC32, ( unsigned int )expectedHdrCRC );
	}

	const uint64_t dirBytes = ( uint64_t )hdr.numSections * ( uint64_t )sizeof( ubcSectionEntry_t );
	const uint64_t dirEnd = ( uint64_t )sizeof( ubcHeader_t ) + dirBytes;
	if( dirEnd > hdr.totalFileBytes )
	{
		return fail( "section directory end %llu exceeds totalFileBytes %llu",
					 ( unsigned long long )dirEnd, ( unsigned long long )hdr.totalFileBytes );
	}

	if( hdr.numSections > 0 && dir == NULL )
	{
		return fail( "missing section directory pointer" );
	}

	const uint32_t expectedDirCRC = ( hdr.numSections > 0 ) ? UbcCRC32( dir, ( size_t )dirBytes ) : UbcCRC32( NULL, 0 );
	if( hdr.sectionsCRC32 != expectedDirCRC )
	{
		return fail( "sectionsCRC32 mismatch (stored=0x%08x computed=0x%08x)",
					 ( unsigned int )hdr.sectionsCRC32, ( unsigned int )expectedDirCRC );
	}

	for( uint16_t i = 0; i < hdr.numSections; ++i )
	{
		const ubcSectionEntry_t& sec = dir[ i ];
		if( !UbcIsPrintableFourCC( sec.fourCC ) )
		{
			return fail( "section[%u] has non-printable fourCC", ( unsigned int )i );
		}

		for( uint16_t j = 0; j < i; ++j )
		{
			if( memcmp( dir[ j ].fourCC, sec.fourCC, 4 ) == 0 )
			{
				return fail( "duplicate section fourCC '%.4s' at indices %u and %u",
							 sec.fourCC, ( unsigned int )j, ( unsigned int )i );
			}
		}

		if( ( sec.flags & ~UBC_SEC_KNOWN_FLAGS ) != 0 )
		{
			return fail( "section[%u] '%.4s' has unknown flags 0x%04x",
						 ( unsigned int )i, sec.fourCC, ( unsigned int )sec.flags );
		}

		const uint64_t reqAlign = UbcRequiredSectionAlign( hdr.containerFlags, sec.flags );
		if( ( sec.offset % reqAlign ) != 0 )
		{
			return fail( "section[%u] '%.4s' offset %llu not aligned to %llu bytes",
						 ( unsigned int )i, sec.fourCC,
						 ( unsigned long long )sec.offset, ( unsigned long long )reqAlign );
		}

		if( sec.offset < dirEnd )
		{
			return fail( "section[%u] '%.4s' offset %llu overlaps front directory (dirEnd=%llu)",
						 ( unsigned int )i, sec.fourCC,
						 ( unsigned long long )sec.offset, ( unsigned long long )dirEnd );
		}

		if( sec.size > hdr.totalFileBytes || sec.offset > hdr.totalFileBytes - sec.size )
		{
			return fail( "section[%u] '%.4s' [%llu..+%llu) exceeds totalFileBytes %llu",
						 ( unsigned int )i, sec.fourCC,
						 ( unsigned long long )sec.offset, ( unsigned long long )sec.size,
						 ( unsigned long long )hdr.totalFileBytes );
		}

		if( i > 0 )
		{
			const uint64_t prevEnd = dir[ i - 1 ].offset + dir[ i - 1 ].size;
			if( prevEnd > sec.offset )
			{
				return fail( "section[%u] '%.4s' offset %llu overlaps or precedes previous section end %llu",
							 ( unsigned int )i, sec.fourCC,
							 ( unsigned long long )sec.offset, ( unsigned long long )prevEnd );
			}
		}
	}

	return true;
}

bool idBinContainerReader::OpenFromSlab( idBinOwnedSlab&& inSlab,
										 const char* expectedAssetType,
										 uint16_t minVer,
										 uint16_t maxVer,
										 int verifyMode )
{
	Reset();

	const uint64_t actualBytes = ( uint64_t )inSlab.Size();
	if( actualBytes < sizeof( ubcHeader_t ) || inSlab.Data() == NULL )
	{
		lastError.Format( "truncated UBC1 slab (%llu bytes)", ( unsigned long long )actualBytes );
		return false;
	}

	ubcHeader_t parsedHdr;
	memcpy( &parsedHdr, inSlab.Data(), sizeof( parsedHdr ) );

	if( parsedHdr.numSections > UBC_MAX_SECTIONS )
	{
		lastError.Format( "numSections %u exceeds UBC_MAX_SECTIONS (%u)",
						  ( unsigned int )parsedHdr.numSections, ( unsigned int )UBC_MAX_SECTIONS );
		return false;
	}

	const uint64_t dirBytes = ( uint64_t )parsedHdr.numSections * ( uint64_t )sizeof( ubcSectionEntry_t );
	const uint64_t dirEnd = ( uint64_t )sizeof( ubcHeader_t ) + dirBytes;
	if( dirEnd > actualBytes )
	{
		lastError.Format( "truncated UBC1 section directory (%llu > %llu bytes)",
						  ( unsigned long long )dirEnd, ( unsigned long long )actualBytes );
		return false;
	}

	ubcSectionEntry_t parsedDir[ UBC_MAX_SECTIONS ];
	if( dirBytes > 0 )
	{
		memcpy( parsedDir, inSlab.Data() + sizeof( ubcHeader_t ), ( size_t )dirBytes );
	}

	if( !ValidateHeaderAndDirectory( parsedHdr,
									 ( parsedHdr.numSections > 0 ) ? parsedDir : NULL,
									 actualBytes,
									 expectedAssetType,
									 minVer,
									 maxVer,
									 &lastError ) )
	{
		return false;
	}

	const int mode = ( verifyMode < 0 ) ? bc_verifyCRC.GetInteger() : verifyMode;
	const byte* base = inSlab.Data();

	if( mode >= 1 )
	{
		for( uint16_t i = 0; i < parsedHdr.numSections; ++i )
		{
			const ubcSectionEntry_t& sec = parsedDir[ i ];
			if( ( sec.flags & UBC_SEC_FLAG_HAS_CRC32 ) == 0 )
			{
				continue;
			}
			if( mode == 1 && ( sec.flags & UBC_SEC_FLAG_BULK_MEDIA ) != 0 )
			{
				continue;
			}
			const uint32_t actualCRC = UbcCRC32( base + sec.offset, ( size_t )sec.size );
			if( actualCRC != sec.crc32 )
			{
				lastError.Format( "section[%u] '%.4s' CRC32 mismatch (stored=0x%08x computed=0x%08x)",
								  ( unsigned int )i, sec.fourCC,
								  ( unsigned int )sec.crc32, ( unsigned int )actualCRC );
				return false;
			}
		}
	}

	if( mode >= 2 )
	{
		uint64_t cursor = dirEnd;
		for( uint16_t i = 0; i < parsedHdr.numSections; ++i )
		{
			const ubcSectionEntry_t& sec = parsedDir[ i ];
			if( sec.offset > cursor )
			{
				if( !VerifyAllZeroBytes( base + cursor, ( size_t )( sec.offset - cursor ) ) )
				{
					lastError.Format( "non-zero alignment padding before section[%u] '%.4s'",
									  ( unsigned int )i, sec.fourCC );
					return false;
				}
			}
			cursor = sec.offset + sec.size;
		}
		if( parsedHdr.totalFileBytes > cursor )
		{
			if( !VerifyAllZeroBytes( base + cursor, ( size_t )( parsedHdr.totalFileBytes - cursor ) ) )
			{
				lastError = "non-zero trailing padding bytes before EOF";
				return false;
			}
		}
	}

	slab = std::move( inSlab );
	header = parsedHdr;
	if( parsedHdr.numSections > 0 )
	{
		memcpy( sections, parsedDir, ( size_t )dirBytes );
	}
	valid = true;
	return true;
}

bool idBinContainerReader::OpenFromFile( idFile* file,
										 const char* expectedAssetType,
										 uint16_t minVer,
										 uint16_t maxVer,
										 int verifyMode )
{
	Reset();
	if( file == NULL )
	{
		lastError = "null idFile pointer";
		return false;
	}

	idBinOwnedSlab loadedSlab;
	if( !loadedSlab.AdoptOrRead( file ) )
	{
		lastError = "failed to adopt or read UBC1 file into 64-B aligned slab";
		return false;
	}

	return OpenFromSlab( std::move( loadedSlab ), expectedAssetType, minVer, maxVer, verifyMode );
}

bool idBinContainerReader::ValidateRequiredSections( const char* const* knownFourCCs, int numKnown ) const
{
	if( !valid )
	{
		lastError = "container not open";
		return false;
	}

	for( uint16_t i = 0; i < header.numSections; ++i )
	{
		const ubcSectionEntry_t& sec = sections[ i ];
		if( ( sec.flags & UBC_SEC_FLAG_REQUIRED ) == 0 )
		{
			continue;
		}
		bool recognized = false;
		for( int k = 0; k < numKnown; ++k )
		{
			if( knownFourCCs != NULL && knownFourCCs[ k ] != NULL &&
				strlen( knownFourCCs[ k ] ) == 4 &&
				memcmp( sec.fourCC, knownFourCCs[ k ], 4 ) == 0 )
			{
				recognized = true;
				break;
			}
		}
		if( !recognized )
		{
			lastError.Format( "unrecognized REQUIRED section '%.4s' (version %u)",
							  sec.fourCC, ( unsigned int )sec.sectionVersion );
			return false;
		}
	}
	return true;
}

int idBinContainerReader::FindSection( const char fourCC[ 4 ] ) const
{
	if( !valid || fourCC == NULL )
	{
		return -1;
	}
	for( uint16_t i = 0; i < header.numSections; ++i )
	{
		if( memcmp( sections[ i ].fourCC, fourCC, 4 ) == 0 )
		{
			return ( int )i;
		}
	}
	return -1;
}

bool idBinContainerReader::GetSectionSpan( const char fourCC[ 4 ], idBinSpanReader& out ) const
{
	const int idx = FindSection( fourCC );
	return GetSectionSpanByIndex( idx, out );
}

bool idBinContainerReader::GetSectionSpanByIndex( int idx, idBinSpanReader& out ) const
{
	if( !valid || idx < 0 || idx >= ( int )header.numSections || slab.Data() == NULL )
	{
		out = idBinSpanReader( nullptr, 0 );
		return false;
	}
	const ubcSectionEntry_t& sec = sections[ idx ];
	out = idBinSpanReader( slab.Data() + sec.offset, ( size_t )sec.size );
	return true;
}

const byte* idBinContainerReader::GetSectionPtr( int idx, uint64_t* outSize ) const
{
	if( outSize != NULL )
	{
		*outSize = 0;
	}
	if( !valid || idx < 0 || idx >= ( int )header.numSections || slab.Data() == NULL )
	{
		return NULL;
	}
	const ubcSectionEntry_t& sec = sections[ idx ];
	if( outSize != NULL )
	{
		*outSize = sec.size;
	}
	return slab.Data() + sec.offset;
}

bool idBinContainerReader::DetachSlab( idBinOwnedSlab& out )
{
	if( !valid )
	{
		out.Reset();
		return false;
	}
	out = std::move( slab );
	valid = false;
	return true;
}

bool idBinContainerReader::VerifyPositionedFile( const idPositionedFile& pf,
												 bool strictZeroPad,
												 ubcHeader_t* outHdr,
												 idList<ubcSectionEntry_t>* outSections,
												 idStr* outError )
{
	if( outError != NULL )
	{
		outError->Clear();
	}
	if( outSections != NULL )
	{
		outSections->Clear();
	}
	if( !pf.IsOpen() )
	{
		if( outError != NULL )
		{
			*outError = "positioned file is not open";
		}
		return false;
	}

	uint64 fileSize = 0;
	ID_TIME_T mtime = 0;
	if( !pf.GetFileSizeAndTime( fileSize, mtime ) )
	{
		if( outError != NULL )
		{
			*outError = "failed to query file size";
		}
		return false;
	}
	if( fileSize < sizeof( ubcHeader_t ) )
	{
		if( outError != NULL )
		{
			outError->Format( "truncated UBC1 header (%llu < 64 bytes)", ( unsigned long long )fileSize );
		}
		return false;
	}

	ubcHeader_t hdr;
	if( pf.ReadAt( 0, &hdr, sizeof( hdr ), false ) != ( int64 )sizeof( hdr ) )
	{
		if( outError != NULL )
		{
			*outError = "failed to read 64-byte UBC1 header";
		}
		return false;
	}

	if( hdr.numSections > UBC_MAX_SECTIONS )
	{
		if( outError != NULL )
		{
			outError->Format( "numSections %u exceeds UBC_MAX_SECTIONS (%u)",
							  ( unsigned int )hdr.numSections, ( unsigned int )UBC_MAX_SECTIONS );
		}
		return false;
	}

	const uint64_t dirBytes = ( uint64_t )hdr.numSections * ( uint64_t )sizeof( ubcSectionEntry_t );
	const uint64_t dirEnd = ( uint64_t )sizeof( ubcHeader_t ) + dirBytes;
	if( dirEnd > ( uint64_t )fileSize )
	{
		if( outError != NULL )
		{
			outError->Format( "truncated UBC1 section directory (%llu > %llu bytes)",
							  ( unsigned long long )dirEnd, ( unsigned long long )fileSize );
		}
		return false;
	}

	ubcSectionEntry_t dir[ UBC_MAX_SECTIONS ];
	if( dirBytes > 0 )
	{
		if( pf.ReadAt( sizeof( ubcHeader_t ), dir, ( size_t )dirBytes, false ) != ( int64 )dirBytes )
		{
			if( outError != NULL )
			{
				*outError = "failed to read UBC1 section directory";
			}
			return false;
		}
	}

	if( !ValidateHeaderAndDirectory( hdr,
									 ( hdr.numSections > 0 ) ? dir : NULL,
									 ( uint64_t )fileSize,
									 NULL,
									 1,
									 0xFFFFu,
									 outError ) )
	{
		return false;
	}

	// O(64 KiB) streaming CRC32 and optional strict 0x00 padding verification
	idTempArray<byte> ioBuf( UBC_IO_CHUNK_BYTES );

	uint64_t cursor = dirEnd;
	for( uint16_t i = 0; i < hdr.numSections; ++i )
	{
		const ubcSectionEntry_t& sec = dir[ i ];
		if( strictZeroPad && sec.offset > cursor )
		{
			if( !VerifyPositionedZeroRange( pf, cursor, sec.offset, ioBuf.Ptr(), ioBuf.Size(), outError ) )
			{
				return false;
			}
		}

		if( ( sec.flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0 )
		{
			uint32_t crc = UbcCRC32_Init();
			uint64_t pos = sec.offset;
			const uint64_t end = sec.offset + sec.size;
			while( pos < end )
			{
				const size_t chunk = ( size_t )Min<uint64_t>( end - pos, ( uint64_t )ioBuf.Size() );
				const int64 got = pf.ReadAt( pos, ioBuf.Ptr(), chunk, false );
				if( got != ( int64 )chunk )
				{
					if( outError != NULL )
					{
						outError->Format( "I/O read error in section[%u] '%.4s' at offset %llu",
										  ( unsigned int )i, sec.fourCC, ( unsigned long long )pos );
					}
					return false;
				}
				crc = UbcCRC32_Update( crc, ioBuf.Ptr(), chunk );
				pos += chunk;
			}
			const uint32_t computed = UbcCRC32_Finish( crc );
			if( computed != sec.crc32 )
			{
				if( outError != NULL )
				{
					outError->Format( "section[%u] '%.4s' CRC32 mismatch (stored=0x%08x computed=0x%08x)",
									  ( unsigned int )i, sec.fourCC,
									  ( unsigned int )sec.crc32, ( unsigned int )computed );
				}
				return false;
			}
		}

		cursor = sec.offset + sec.size;
	}

	if( strictZeroPad && hdr.totalFileBytes > cursor )
	{
		if( !VerifyPositionedZeroRange( pf, cursor, hdr.totalFileBytes, ioBuf.Ptr(), ioBuf.Size(), outError ) )
		{
			return false;
		}
	}

	if( outHdr != NULL )
	{
		*outHdr = hdr;
	}
	if( outSections != NULL )
	{
		outSections->SetNum( ( int )hdr.numSections );
		for( uint16_t i = 0; i < hdr.numSections; ++i )
		{
			( *outSections )[ ( int )i ] = dir[ i ];
		}
	}

	return true;
}

/*
===============================================================================
	idBinContainerWriter
===============================================================================
*/

idBinContainerWriter::idBinContainerWriter()
	: activeFile( NULL )
	, isMemoryTarget( false )
	, writeBufferActive( false )
	, active( false )
	, failed( false )
	, inSection( false )
	, maxSections( 0 )
	, numSections( 0 )
	, currentPos( 0 )
	, curSectionCRC( 0 )
{
	memset( &header, 0, sizeof( header ) );
	memset( sections, 0, sizeof( sections ) );
	memset( &curSection, 0, sizeof( curSection ) );
}

idBinContainerWriter::~idBinContainerWriter()
{
	Abort();
}

bool idBinContainerWriter::WriteAll( const void* data, uint64_t len )
{
	if( len == 0 )
	{
		return true;
	}
	if( activeFile == NULL || data == NULL )
	{
		failed = true;
		return false;
	}
	const byte* p = ( const byte* )data;
	uint64_t rem = len;
	while( rem > 0 )
	{
		const int chunk = ( rem > ( uint64_t )0x40000000u ) ? ( int )0x40000000u : ( int )rem;
		const int wrote = activeFile->Write( p, chunk );
		if( wrote != chunk )
		{
			failed = true;
			lastError = "short write while emitting UBC1 payload";
			return false;
		}
		p += chunk;
		rem -= ( uint64_t )chunk;
	}
	return true;
}

bool idBinContainerWriter::WriteZeroPad( uint64_t count )
{
	if( count == 0 )
	{
		return true;
	}
	static const byte kZeros[ 4096 ] = {};
	uint64_t rem = count;
	while( rem > 0 )
	{
		const uint64_t chunk = Min<uint64_t>( rem, ( uint64_t )sizeof( kZeros ) );
		if( !WriteAll( kZeros, chunk ) )
		{
			return false;
		}
		rem -= chunk;
	}
	return true;
}

bool idBinContainerWriter::InitHeaderAndReserve( const char assetType[ 4 ],
												 uint16_t formatVersion,
												 uint16_t inMaxSections,
												 uint16_t containerFlags )
{
	if( !UbcIsPrintableFourCC( assetType ) )
	{
		lastError = "non-printable assetType";
		return false;
	}
	if( formatVersion < 1 )
	{
		lastError = "formatVersion must be >= 1";
		return false;
	}
	if( inMaxSections > UBC_MAX_SECTIONS )
	{
		lastError.Format( "maxSections %u exceeds UBC_MAX_SECTIONS (%u)",
						  ( unsigned int )inMaxSections, ( unsigned int )UBC_MAX_SECTIONS );
		return false;
	}
	if( ( containerFlags & ~UBC_KNOWN_CONTAINER_FLAGS ) != 0 )
	{
		lastError.Format( "unknown containerFlags 0x%04x", ( unsigned int )containerFlags );
		return false;
	}

	memset( &header, 0, sizeof( header ) );
	memset( sections, 0, sizeof( sections ) );
	memset( &curSection, 0, sizeof( curSection ) );

	memcpy( header.magic, UBC_MAGIC, sizeof( UBC_MAGIC ) );
	memcpy( header.assetType, assetType, 4 );
	header.formatVersion = formatVersion;
	header.containerFlags = containerFlags;
	header.reserved = 0;

	maxSections = inMaxSections;
	numSections = 0;
	inSection = false;
	failed = false;

	const uint64_t reserveHdrDir = ( uint64_t )sizeof( ubcHeader_t ) +
								   ( uint64_t )maxSections * ( uint64_t )sizeof( ubcSectionEntry_t );
	if( !WriteZeroPad( reserveHdrDir ) )
	{
		return false;
	}

	currentPos = reserveHdrDir;
	active = true;
	return true;
}

bool idBinContainerWriter::BeginRelative( const char* relPath,
										  const char* basePath,
										  const char assetType[ 4 ],
										  uint16_t formatVersion,
										  uint16_t inMaxSections,
										  uint16_t containerFlags,
										  bool durableSync )
{
	Abort();

	if( !stage.BeginRelative( relPath, basePath, durableSync ) )
	{
		lastError = "failed to begin atomic file stage";
		return false;
	}

	idFile* stagedFile = stage.DetachFile();
	if( stagedFile == NULL )
	{
		stage.Abort();
		lastError = "failed to detach staged file";
		return false;
	}

	writeBuffer.Init( stagedFile );
	writeBufferActive = true;
	isMemoryTarget = false;
	activeFile = &writeBuffer;

	if( !InitHeaderAndReserve( assetType, formatVersion, inMaxSections, containerFlags ) )
	{
		Abort();
		return false;
	}
	return true;
}

bool idBinContainerWriter::BeginExplicitOS( const char* finalOSPath,
											const char* optionalRelPath,
											const char assetType[ 4 ],
											uint16_t formatVersion,
											uint16_t inMaxSections,
											uint16_t containerFlags,
											bool durableSync )
{
	Abort();

	if( !stage.BeginExplicitOS( finalOSPath, optionalRelPath, durableSync ) )
	{
		lastError = "failed to begin explicit OS atomic file stage";
		return false;
	}

	idFile* stagedFile = stage.DetachFile();
	if( stagedFile == NULL )
	{
		stage.Abort();
		lastError = "failed to detach staged file";
		return false;
	}

	writeBuffer.Init( stagedFile );
	writeBufferActive = true;
	isMemoryTarget = false;
	activeFile = &writeBuffer;

	if( !InitHeaderAndReserve( assetType, formatVersion, inMaxSections, containerFlags ) )
	{
		Abort();
		return false;
	}
	return true;
}

bool idBinContainerWriter::BeginMemory( idFile_Memory* targetMemFile,
										const char assetType[ 4 ],
										uint16_t formatVersion,
										uint16_t inMaxSections,
										uint16_t containerFlags,
										size_t reserveBytes )
{
	Abort();

	if( targetMemFile == NULL )
	{
		lastError = "null targetMemFile";
		return false;
	}

	if( !targetMemFile->OwnsMemory() || targetMemFile->GetMaxLength() != 0 )
	{
		targetMemFile->Clear( true );
	}
	else
	{
		targetMemFile->Clear( false );
	}
	targetMemFile->MakeWritable();
	if( ( containerFlags & UBC_FLAG_ALIGN_64 ) != 0 )
	{
		targetMemFile->SetAllocAlign( 64 );
	}

	const size_t minReserve = sizeof( ubcHeader_t ) + ( size_t )inMaxSections * sizeof( ubcSectionEntry_t );
	const size_t wantReserve = Max<size_t>( reserveBytes, minReserve );
	if( wantReserve < SIZE_MAX )
	{
		targetMemFile->PreAllocate( wantReserve + 1 );
	}

	isMemoryTarget = true;
	writeBufferActive = false;
	activeFile = targetMemFile;

	if( !InitHeaderAndReserve( assetType, formatVersion, inMaxSections, containerFlags ) )
	{
		Abort();
		return false;
	}
	return true;
}

void idBinContainerWriter::SetMetadata( uint32_t sourceCRC,
										uint64_t contentHash64,
										int64_t sourceTimestamp,
										uint64_t sourceLength,
										uint32_t assetFlags )
{
	header.sourceCRC = sourceCRC;
	header.contentHash64 = contentHash64;
	header.sourceTimestamp = sourceTimestamp;
	header.sourceLength = sourceLength;
	header.assetFlags = assetFlags;
}

bool idBinContainerWriter::BeginSection( const char fourCC[ 4 ],
										 uint16_t sectionVersion,
										 uint16_t flags,
										 uint32_t elemCount )
{
	if( !active || failed || inSection )
	{
		lastError = "BeginSection called in invalid writer state";
		failed = true;
		return false;
	}
	if( numSections >= maxSections )
	{
		lastError.Format( "section count exceeds reserved maxSections (%u)", ( unsigned int )maxSections );
		failed = true;
		return false;
	}
	if( !UbcIsPrintableFourCC( fourCC ) )
	{
		lastError = "non-printable section fourCC";
		failed = true;
		return false;
	}
	if( ( flags & ~UBC_SEC_KNOWN_FLAGS ) != 0 )
	{
		lastError.Format( "unknown section flags 0x%04x", ( unsigned int )flags );
		failed = true;
		return false;
	}
	for( uint16_t i = 0; i < numSections; ++i )
	{
		if( memcmp( sections[ i ].fourCC, fourCC, 4 ) == 0 )
		{
			lastError.Format( "duplicate section fourCC '%.4s'", fourCC );
			failed = true;
			return false;
		}
	}

	const uint64_t reqAlign = UbcRequiredSectionAlign( header.containerFlags, flags );
	const uint64_t alignedPos = UbcAlignUp( currentPos, reqAlign );
	if( alignedPos == UINT64_MAX || alignedPos < currentPos )
	{
		lastError = "section offset alignment overflow";
		failed = true;
		return false;
	}
	const uint64_t padBytes = alignedPos - currentPos;
	if( padBytes > 0 )
	{
		if( !WriteZeroPad( padBytes ) )
		{
			return false;
		}
		currentPos = alignedPos;
	}

	memset( &curSection, 0, sizeof( curSection ) );
	memcpy( curSection.fourCC, fourCC, 4 );
	curSection.sectionVersion = sectionVersion;
	curSection.flags = flags;
	curSection.offset = currentPos;
	curSection.size = 0;
	curSection.crc32 = 0;
	curSection.elemCount = elemCount;

	curSectionCRC = UbcCRC32_Init();
	inSection = true;
	return true;
}

bool idBinContainerWriter::WriteSectionBytes( const void* data, uint64_t len )
{
	if( !active || failed || !inSection )
	{
		lastError = "WriteSectionBytes called outside active section";
		failed = true;
		return false;
	}
	if( len == 0 )
	{
		return true;
	}
	if( data == NULL )
	{
		lastError = "null payload pointer with non-zero length";
		failed = true;
		return false;
	}
	if( len > UINT64_MAX - currentPos || len > UINT64_MAX - curSection.size )
	{
		lastError = "section byte length overflow";
		failed = true;
		return false;
	}

	if( !WriteAll( data, len ) )
	{
		return false;
	}

	if( ( curSection.flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0 )
	{
		const byte* p = ( const byte* )data;
		uint64_t rem = len;
		while( rem > 0 )
		{
			const size_t chunk = ( size_t )Min<uint64_t>( rem, ( uint64_t )0x40000000u );
			curSectionCRC = UbcCRC32_Update( curSectionCRC, p, chunk );
			p += chunk;
			rem -= ( uint64_t )chunk;
		}
	}

	curSection.size += len;
	currentPos += len;
	return true;
}

void idBinContainerWriter::SetCurrentSectionElemCount( uint32_t elemCount )
{
	if( inSection )
	{
		curSection.elemCount = elemCount;
	}
}

bool idBinContainerWriter::EndSection()
{
	if( !active || failed || !inSection )
	{
		lastError = "EndSection called without active section";
		failed = true;
		return false;
	}

	if( ( curSection.flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0 )
	{
		curSection.crc32 = UbcCRC32_Finish( curSectionCRC );
		header.containerFlags |= UBC_FLAG_SECTION_CRCS;
	}
	else
	{
		curSection.crc32 = 0u;
	}

	sections[ numSections++ ] = curSection;
	inSection = false;
	return true;
}

bool idBinContainerWriter::WriteSection( const char fourCC[ 4 ],
										 const void* data,
										 uint64_t size,
										 uint16_t sectionVersion,
										 uint16_t flags,
										 uint32_t elemCount )
{
	if( !BeginSection( fourCC, sectionVersion, flags, elemCount ) )
	{
		return false;
	}
	if( size > 0 && !WriteSectionBytes( data, size ) )
	{
		return false;
	}
	return EndSection();
}

bool idBinContainerWriter::Commit()
{
	if( !active || failed || inSection || activeFile == NULL )
	{
		lastError = "Commit called in invalid or failed writer state";
		Abort();
		return false;
	}

	header.numSections = numSections;
	header.totalFileBytes = currentPos;
	header.reserved = 0;

	const size_t dirBytes = ( size_t )numSections * sizeof( ubcSectionEntry_t );
	header.sectionsCRC32 = ( numSections > 0 ) ? UbcCRC32( sections, dirBytes ) : UbcCRC32( NULL, 0 );
	header.headerCRC32 = UbcCRC32( &header, offsetof( ubcHeader_t, headerCRC32 ) );

	// Single seek back to offset 0 to patch header + front section directory.
	if( activeFile->Seek64( 0, FS_SEEK_SET ) != 0 )
	{
		lastError = "failed to seek to offset 0 for UBC1 header patch";
		Abort();
		return false;
	}

	if( !WriteAll( &header, sizeof( header ) ) )
	{
		Abort();
		return false;
	}
	if( dirBytes > 0 && !WriteAll( sections, dirBytes ) )
	{
		Abort();
		return false;
	}

	if( isMemoryTarget )
	{
		activeFile->Seek64( 0, FS_SEEK_SET );
		activeFile = NULL;
		active = false;
		isMemoryTarget = false;
		return true;
	}

	// Disk target: flush or durable sync through idFile_WriteBuffer, close, then atomic rename.
	const bool doSync = stage.IsDurableSync() && AtomicFileStage_IsToolMode() && bc_atomicSync.GetBool();
	const bool flushed = doSync ? writeBuffer.SyncChecked() : writeBuffer.FlushChecked();
	if( !flushed )
	{
		lastError = doSync ? "SyncChecked failed before UBC1 atomic commit" : "FlushChecked failed before UBC1 atomic commit";
		Abort();
		return false;
	}

	if( !writeBuffer.Close() )
	{
		writeBufferActive = false;
		activeFile = NULL;
		stage.Abort();
		active = false;
		lastError = "idFile_WriteBuffer::Close failed before UBC1 atomic commit";
		return false;
	}

	writeBufferActive = false;
	activeFile = NULL;

	if( !stage.CommitClosed() )
	{
		active = false;
		lastError = "atomic replace failed during UBC1 commit";
		return false;
	}

	active = false;
	return true;
}

void idBinContainerWriter::Abort()
{
	if( writeBufferActive )
	{
		writeBuffer.Abort();
		writeBufferActive = false;
	}
	if( !isMemoryTarget )
	{
		stage.Abort();
	}
	activeFile = NULL;
	isMemoryTarget = false;
	active = false;
	failed = false;
	inSection = false;
	maxSections = 0;
	numSections = 0;
	currentPos = 0;
}

/*
===============================================================================
	Unified Cross-Layer Cache Freshness (WP-BC §0.4 & §3)
===============================================================================
*/

bool BC_EvaluateCacheFreshness( const char* generatedRelPath,
								const char* sourceRelPath,
								const ubcHeader_t* cachedHdr,
								bool cachedFromPack,
								int cacheLayer,
								const char* cachedLooseOSPath,
								bcCacheFreshness_t& out )
{
	out = bcCacheFreshness_t{};

	if( fileSystem != NULL && sourceRelPath != NULL && sourceRelPath[ 0 ] != '\0' )
	{
		resolvedFile_t srcLoc;
		memset( &srcLoc, 0, sizeof( srcLoc ) );
		if( fileSystem->LocateFile( sourceRelPath, srcLoc, FSFLAG_SEARCH_DIRS ) && srcLoc.layer >= 0 )
		{
			out.hasSource = true;
			out.sourceLayer = srcLoc.layer;
			out.sourceTimestamp = srcLoc.timestamp;
			out.sourceLength = ( uint64_t )srcLoc.length;
		}
	}

	const bool resourcePriority = ( fs_resourceLoadPriority.GetInteger() == 1 );
	out.suppressLooseWrite = resourcePriority &&
							 fileSystem != NULL &&
							 generatedRelPath != NULL &&
							 generatedRelPath[ 0 ] != '\0' &&
							 FS_LayerPackHoldsFile( generatedRelPath, fileSystem->GetWriteLayer() );

	const bool shadowedByHigherSource = out.hasSource && cacheLayer >= 0 && out.sourceLayer > cacheLayer;
	const bool isWriteLayerLoose = !cachedFromPack &&
								   fileSystem != NULL &&
								   cacheLayer == fileSystem->GetWriteLayer();
	const bool canUnlinkLoose = isWriteLayerLoose &&
								cachedLooseOSPath != NULL &&
								cachedLooseOSPath[ 0 ] != '\0';

	out.useLegacyOrPackedFallback = !shadowedByHigherSource && (
									!out.hasSource ||
									( fileSystem != NULL && fileSystem->InProductionMode() ) ||
									( cachedFromPack && resourcePriority && out.sourceLayer <= cacheLayer ) );

	if( cachedHdr != NULL )
	{
		const bool exactSourceMatch = out.hasSource &&
									  ( cachedHdr->containerFlags & UBC_FLAG_FROM_SOURCE_CACHE ) != 0 &&
									  cachedHdr->sourceTimestamp == ( int64_t )out.sourceTimestamp &&
									  cachedHdr->sourceLength == out.sourceLength;

		if( shadowedByHigherSource )
		{
			// Allow exact (sourceTimestamp, sourceLength) match to bypass shadowedByHigherSource
			// ONLY for a loose cache in the active write layer (e.g. fs_mods overlay when writeLayer == 0 < sourceLayer).
			// NEVER allow a packed lower-layer cache to bypass a higher-layer source!
			if( isWriteLayerLoose && exactSourceMatch )
			{
				out.useCached = true;
			}
			else
			{
				out.useCached = false;
				if( canUnlinkLoose && FS_RemoveExplicitOSFile( cachedLooseOSPath ) )
				{
					out.deletedStaleLoose = true;
				}
			}
		}
		else if( ( cachedHdr->containerFlags & UBC_FLAG_FROM_SOURCE_CACHE ) == 0 )
		{
			out.useCached = true;
		}
		else if( out.useLegacyOrPackedFallback )
		{
			// Sourceless caches, production mode, and fs_resourceLoadPriority 1 packed UBC1
			// caches (sourceLayer <= cacheLayer) are always treated as fresh and never deleted.
			out.useCached = true;
		}
		else if( exactSourceMatch )
		{
			out.useCached = true;
		}
		else
		{
			out.useCached = false;
			if( canUnlinkLoose && FS_RemoveExplicitOSFile( cachedLooseOSPath ) )
			{
				out.deletedStaleLoose = true;
			}
		}
	}

	return out.useCached;
}

/*
===============================================================================

	bcSelfTest Console Command (Gates BC0-A & BC0-RES)

	All temporary files are strictly isolated inside an OS temp directory
	and unconditionally deleted before returning so farm/base and the repo
	remain 100% clean.

===============================================================================
*/

namespace
{

bool BcTest_MakeDir( const char* dirPath )
{
#if defined( _WIN32 )
	int wideErr = 0;
	wchar_t* wPath = FS_ExplicitWidePath( dirPath, wideErr );
	if( wPath == NULL )
	{
		return false;
	}
	const BOOL ok = CreateDirectoryW( wPath, NULL );
	const DWORD err = GetLastError();
	free( wPath );
	return ( ok != 0 ) || ( err == ERROR_ALREADY_EXISTS );
#else
	if( mkdir( dirPath, 0700 ) == 0 )
	{
		return true;
	}
	return ( errno == EEXIST );
#endif
}

void BcTest_RemoveTreeRecursive( const char* dirPath )
{
	if( dirPath == NULL || dirPath[ 0 ] == '\0' )
	{
		return;
	}
#if defined( _WIN32 )
	idStr pattern = dirPath;
	pattern.StripTrailing( '/' );
	pattern.StripTrailing( '\\' );
	pattern += "\\*";
	int wideErr = 0;
	wchar_t* wPattern = FS_ExplicitWidePath( pattern.c_str(), wideErr );
	if( wPattern != NULL )
	{
		WIN32_FIND_DATAW fd;
		HANDLE hFind = FindFirstFileW( wPattern, &fd );
		free( wPattern );
		if( hFind != INVALID_HANDLE_VALUE )
		{
			do
			{
				if( wcscmp( fd.cFileName, L"." ) == 0 || wcscmp( fd.cFileName, L".." ) == 0 )
				{
					continue;
				}
				const int u8Len = WideCharToMultiByte( CP_UTF8, 0, fd.cFileName, -1, NULL, 0, NULL, NULL );
				if( u8Len <= 1 )
				{
					continue;
				}
				std::vector<char> u8( ( size_t )u8Len );
				WideCharToMultiByte( CP_UTF8, 0, fd.cFileName, -1, u8.data(), u8Len, NULL, NULL );
				idStr child;
				child.Format( "%s/%s", dirPath, u8.data() );
				if( ( fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) != 0 &&
					( fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) == 0 )
				{
					BcTest_RemoveTreeRecursive( child.c_str() );
				}
				else
				{
					FS_RemoveExplicitOSFile( child.c_str() );
				}
			}
			while( FindNextFileW( hFind, &fd ) );
			FindClose( hFind );
		}
	}
	wchar_t* wDir = FS_ExplicitWidePath( dirPath, wideErr );
	if( wDir != NULL )
	{
		RemoveDirectoryW( wDir );
		free( wDir );
	}
#else
	DIR* d = opendir( dirPath );
	if( d != NULL )
	{
		struct dirent* ent;
		while( ( ent = readdir( d ) ) != NULL )
		{
			if( strcmp( ent->d_name, "." ) == 0 || strcmp( ent->d_name, ".." ) == 0 )
			{
				continue;
			}
			idStr child;
			child.Format( "%s/%s", dirPath, ent->d_name );
			struct stat lst;
			if( lstat( child.c_str(), &lst ) == 0 )
			{
				if( S_ISDIR( lst.st_mode ) )
				{
					BcTest_RemoveTreeRecursive( child.c_str() );
				}
				else
				{
					unlink( child.c_str() );
				}
			}
		}
		closedir( d );
	}
	rmdir( dirPath );
#endif
}

struct bcScopedTempDir_t
{
	idStr path;

	bool Create()
	{
		static std::atomic<uint64_t> seq( 0 );
		const uint64_t id = seq.fetch_add( 1, std::memory_order_relaxed ) + 1ULL;
#if defined( _WIN32 )
		wchar_t tempRootW[ MAX_PATH + 1 ] = {};
		const DWORD n = GetTempPathW( ( DWORD )MAX_PATH, tempRootW );
		if( n == 0 || n >= MAX_PATH )
		{
			return false;
		}
		const int u8Len = WideCharToMultiByte( CP_UTF8, 0, tempRootW, -1, NULL, 0, NULL, NULL );
		if( u8Len <= 1 )
		{
			return false;
		}
		std::vector<char> u8( ( size_t )u8Len );
		if( WideCharToMultiByte( CP_UTF8, 0, tempRootW, -1, u8.data(), u8Len, NULL, NULL ) <= 0 )
		{
			return false;
		}
		idStr root = u8.data();
		root.BackSlashesToSlashes();
		root.StripTrailing( '/' );
		path.Format( "%s/rbdoom_bc_selftest_%lu_%llu_%llu",
					 root.c_str(),
					 ( unsigned long )GetCurrentProcessId(),
					 ( unsigned long long )GetTickCount64(),
					 ( unsigned long long )id );
		return BcTest_MakeDir( path.c_str() );
#else
		( void )id;
		char tmpl[] = "/tmp/rbdoom_bc_selftest_XXXXXX";
		char* created = mkdtemp( tmpl );
		if( created == NULL )
		{
			return false;
		}
		path = created;
		return true;
#endif
	}

	idStr Join( const char* leaf ) const
	{
		idStr out;
		out.Format( "%s/%s", path.c_str(), leaf );
		return out;
	}

	~bcScopedTempDir_t()
	{
		if( !path.IsEmpty() )
		{
			BcTest_RemoveTreeRecursive( path.c_str() );
		}
	}
};

bool BcTest_WriteRawFile( const char* osPath, const void* data, size_t len )
{
	idFile* f = fileSystem->OpenExplicitFileWrite( osPath );
	if( f == NULL )
	{
		return false;
	}
	const bool ok = ( len == 0 ) || ( f->Write( data, ( int )len ) == ( int )len );
	const bool flushed = ok && f->FlushChecked();
	fileSystem->CloseFile( f );
	return flushed;
}

bool BcTest_ReadRawFile( const char* osPath, std::vector<byte>& out )
{
	out.clear();
	idPositionedFile pf;
	if( !pf.Open( osPath ) )
	{
		return false;
	}
	uint64 sz = 0;
	ID_TIME_T mt = 0;
	if( !pf.GetFileSizeAndTime( sz, mt ) )
	{
		return false;
	}
	out.resize( ( size_t )sz );
	if( sz > 0 && pf.ReadAt( 0, out.data(), ( size_t )sz, false ) != ( int64 )sz )
	{
		return false;
	}
	return true;
}

// Custom counting idFile wrapper that does NOT support DetachBuffer so we can verify:
// (a) 0 seeks on OpenFromFile starting at offset 0
// (b) 1 Seek64(0, FS_SEEK_SET) rewind after a 4-byte magic sniff
class idCountingMemFile : public idFile
{
public:
	idCountingMemFile( const byte* inData, size_t inSize )
		: data( inData ), size( inSize ), pos( 0 ), seekCalls( 0 ), eofSeekCalls( 0 ), readCalls( 0 )
	{
	}

	void ResetPosAndCounters()
	{
		pos = 0;
		seekCalls = 0;
		eofSeekCalls = 0;
		readCalls = 0;
	}

	virtual const char* GetName() const override { return "countingMem"; }
	virtual const char* GetFullPath() const override { return "countingMem"; }

	virtual int Read( void* buffer, int len ) override
	{
		++readCalls;
		if( len <= 0 || pos >= size )
		{
			return 0;
		}
		const size_t avail = size - pos;
		const size_t n = ( ( size_t )len > avail ) ? avail : ( size_t )len;
		memcpy( buffer, data + pos, n );
		pos += n;
		return ( int )n;
	}

	virtual int Length() const override { return ( int )size; }
	virtual int64 Length64() const override { return ( int64 )size; }
	virtual int Tell() const override { return ( int )pos; }
	virtual int64 Tell64() const override { return ( int64 )pos; }

	virtual int Seek( long offset, fsOrigin_t origin ) override
	{
		return Seek64( ( int64 )offset, origin );
	}

	virtual int Seek64( int64 offset, fsOrigin_t origin ) override
	{
		++seekCalls;
		if( origin == FS_SEEK_END )
		{
			++eofSeekCalls;
		}
		int64 target = 0;
		switch( origin )
		{
			case FS_SEEK_SET: target = offset; break;
			case FS_SEEK_CUR: target = ( int64 )pos + offset; break;
			case FS_SEEK_END: target = ( int64 )size - offset; break;
			default: return -1;
		}
		if( target < 0 || target > ( int64 )size )
		{
			return -1;
		}
		pos = ( size_t )target;
		return 0;
	}

	const byte*	data;
	size_t		size;
	size_t		pos;
	int			seekCalls;
	int			eofSeekCalls;
	int			readCalls;
};

void WriteBE32( std::vector<byte>& out, uint32_t v )
{
	out.push_back( ( byte )( ( v >> 24 ) & 0xFFu ) );
	out.push_back( ( byte )( ( v >> 16 ) & 0xFFu ) );
	out.push_back( ( byte )( ( v >> 8 ) & 0xFFu ) );
	out.push_back( ( byte )( v & 0xFFu ) );
}

void WriteLE32( std::vector<byte>& out, uint32_t v )
{
	out.push_back( ( byte )( v & 0xFFu ) );
	out.push_back( ( byte )( ( v >> 8 ) & 0xFFu ) );
	out.push_back( ( byte )( ( v >> 16 ) & 0xFFu ) );
	out.push_back( ( byte )( ( v >> 24 ) & 0xFFu ) );
}

bool BuildValidBaselineUbc( std::vector<byte>& out )
{
	idFile_Memory mem( "bcSelfTest_baseline" );
	idBinContainerWriter w;
	if( !w.BeginMemory( &mem, "TEST", 1, 4, UBC_FLAG_ALIGN_64 | UBC_FLAG_HAS_CONTENT_HASH, 4096 ) )
	{
		return false;
	}
	w.SetMetadata( 0x12345678u, 0x0123456789ABCDEFULL, 1700000000LL, 4096ULL, 0x55u );

	const char metaPayload[] = "META_PAYLOAD_CHECK_12345";
	if( !w.WriteSection( "META", metaPayload, sizeof( metaPayload ), 1,
						 UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED | UBC_SEC_FLAG_ALIGN_64, 1 ) )
	{
		return false;
	}

	std::vector<uint32_t> dataPayload( 256 );
	for( uint32_t i = 0; i < 256; ++i )
	{
		dataPayload[ i ] = i * 2654435761u;
	}
	if( !w.WriteSection( "DATA", dataPayload.data(), dataPayload.size() * sizeof( uint32_t ), 1,
						 UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64, 256 ) )
	{
		return false;
	}

	if( !w.Commit() )
	{
		return false;
	}

	out.assign( ( const byte* )mem.GetDataPtr(), ( const byte* )mem.GetDataPtr() + mem.Length64() );
	return true;
}

void RecomputeUbcHeaderAndDirCRCs( std::vector<byte>& buf, bool recomputeDirCRC )
{
	if( buf.size() < sizeof( ubcHeader_t ) )
	{
		return;
	}
	ubcHeader_t hdr;
	memcpy( &hdr, buf.data(), sizeof( hdr ) );
	if( recomputeDirCRC )
	{
		const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
		if( sizeof( ubcHeader_t ) + dirBytes <= buf.size() )
		{
			hdr.sectionsCRC32 = ( dirBytes > 0 ) ? UbcCRC32( buf.data() + sizeof( ubcHeader_t ), dirBytes ) : UbcCRC32( NULL, 0 );
		}
	}
	hdr.headerCRC32 = UbcCRC32( &hdr, offsetof( ubcHeader_t, headerCRC32 ) );
	memcpy( buf.data(), &hdr, sizeof( hdr ) );
}

bool TryOpenBuffer( const std::vector<byte>& buf, int verifyMode = 2 )
{
	idBinOwnedSlab s;
	if( !s.Allocate( buf.size(), TAG_TEMP ) )
	{
		return false;
	}
	if( !buf.empty() )
	{
		memcpy( s.MutableData(), buf.data(), buf.size() );
	}
	idBinContainerReader r;
	return r.OpenFromSlab( std::move( s ), NULL, 1, 0xFFFFu, verifyMode );
}

bool BcTest_HasAnyTmpFiles( const char* dirPath )
{
#if defined( _WIN32 )
	idStr pattern = dirPath;
	pattern.StripTrailing( '/' );
	pattern.StripTrailing( '\\' );
	pattern += "\\*";
	int wideErr = 0;
	wchar_t* wPattern = FS_ExplicitWidePath( pattern.c_str(), wideErr );
	if( wPattern == NULL )
	{
		return false;
	}
	WIN32_FIND_DATAW fd;
	HANDLE hFind = FindFirstFileW( wPattern, &fd );
	free( wPattern );
	if( hFind == INVALID_HANDLE_VALUE )
	{
		return false;
	}
	bool foundTmp = false;
	do
	{
		if( wcsstr( fd.cFileName, L".tmp." ) != NULL )
		{
			foundTmp = true;
			break;
		}
	}
	while( FindNextFileW( hFind, &fd ) );
	FindClose( hFind );
	return foundTmp;
#else
	DIR* d = opendir( dirPath );
	if( d == NULL )
	{
		return false;
	}
	bool foundTmp = false;
	struct dirent* ent;
	while( ( ent = readdir( d ) ) != NULL )
	{
		if( strstr( ent->d_name, ".tmp." ) != NULL )
		{
			foundTmp = true;
			break;
		}
	}
	closedir( d );
	return foundTmp;
#endif
}

} // namespace

CONSOLE_COMMAND( bcSelfTest, "Run WP-BC0 Unified Binary Container, slab, PositionedIO, and staging self-tests", NULL )
{
	( void )args;

	int failures = 0;
	auto report = [&]( const char* name, bool ok, const char* detail = NULL )
	{
		if( ok )
		{
			common->Printf( "  [PASS] %s\n", name );
		}
		else
		{
			++failures;
			common->Printf( "  [FAIL] %s%s%s\n", name, ( detail != NULL ? ": " : "" ), ( detail != NULL ? detail : "" ) );
		}
	};

	common->Printf( "=== bcSelfTest (WP-BC0 / Gates BC0-A & BC0-RES) ===\n" );

	bcScopedTempDir_t tempDir;
	if( !tempDir.Create() )
	{
		common->Printf( "  [FAIL] create OS temp directory\n" );
		common->Printf( "bcSelfTest: FAIL (1 failures)\n" );
		return;
	}

	// -------------------------------------------------------------------------
	// 1. Slicing-by-8 UbcCRC32 vs CRC32_BlockChecksum bit-identity
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		const char* vec = "123456789";
		const uint32_t ubcVec = UbcCRC32( vec, 9 );
		const uint32_t idVec = CRC32_BlockChecksum( vec, 9 );
		if( ubcVec != 0xCBF43926u || idVec != 0xCBF43926u )
		{
			ok = false;
		}
		if( UbcCRC32( NULL, 0 ) != 0u || CRC32_BlockChecksum( vec, 0 ) != 0u )
		{
			ok = false;
		}
		// Negative int length cast to size_t must safely no-op (Fable Minor 5)
		if( CRC32_BlockChecksum( vec, ( size_t )( int ) - 5 ) != 0u )
		{
			ok = false;
		}

		// Unaligned offsets 0..7 across varied sizes
		std::vector<byte> smallBuf( 2048 );
		for( size_t i = 0; i < smallBuf.size(); ++i )
		{
			smallBuf[ i ] = ( byte )( ( i * 73u + 19u ) & 0xFFu );
		}
		const size_t lens[] = { 1, 2, 3, 7, 8, 9, 15, 16, 17, 63, 64, 65, 511, 1024, 1025 };
		for( size_t off = 0; off < 8 && ok; ++off )
		{
			for( size_t li = 0; li < sizeof( lens ) / sizeof( lens[ 0 ] ) && ok; ++li )
			{
				const uint32_t a = UbcCRC32( smallBuf.data() + off, lens[ li ] );
				const uint32_t b = CRC32_BlockChecksum( smallBuf.data() + off, lens[ li ] );
				if( a != b )
				{
					ok = false;
				}
			}
		}

		// Multi-MB buffer + streaming chunked parity
		const size_t bigSize = 2u * 1024u * 1024u + 37u;
		std::vector<byte> bigBuf( bigSize );
		for( size_t i = 0; i < bigSize; ++i )
		{
			bigBuf[ i ] = ( byte )( ( ( i * 131u ) ^ ( i >> 9 ) ) & 0xFFu );
		}
		const uint32_t bigUbc = UbcCRC32( bigBuf.data(), bigBuf.size() );
		const uint32_t bigId = CRC32_BlockChecksum( bigBuf.data(), bigBuf.size() );
		uint32_t streamCrc = UbcCRC32_Init();
		size_t pos = 0;
		while( pos < bigSize )
		{
			const size_t chunk = Min<size_t>( bigSize - pos, 65531u );
			streamCrc = UbcCRC32_Update( streamCrc, bigBuf.data() + pos, chunk );
			pos += chunk;
		}
		streamCrc = UbcCRC32_Finish( streamCrc );
		if( bigUbc != bigId || bigUbc != streamCrc )
		{
			ok = false;
		}
		report( "1. Slicing-by-8 UbcCRC32 vs CRC32_BlockChecksum parity", ok );
	}

	// -------------------------------------------------------------------------
	// 2. 15-case malformed UBC1 fuzz + required-section enforcement
	// -------------------------------------------------------------------------
	std::vector<byte> baselineUbc;
	{
		bool ok = BuildValidBaselineUbc( baselineUbc ) && TryOpenBuffer( baselineUbc, 2 );
		idStr failDetail;

		auto expectReject = [&]( const char* caseName, const std::vector<byte>& mutated, int mode = 2 )
		{
			if( TryOpenBuffer( mutated, mode ) )
			{
				ok = false;
				if( failDetail.IsEmpty() )
				{
					failDetail = caseName;
				}
			}
		};

		if( ok )
		{
			// Case 1: Truncated < 64 B
			{
				std::vector<byte> m( baselineUbc.begin(), baselineUbc.begin() + 32 );
				expectReject( "case01_truncated_header", m );
			}
			// Case 2: Bad magic
			{
				std::vector<byte> m = baselineUbc;
				m[ 3 ] = '0';
				RecomputeUbcHeaderAndDirCRCs( m, false );
				expectReject( "case02_bad_magic", m );
			}
			// Case 3: Non-printable assetType
			{
				std::vector<byte> m = baselineUbc;
				m[ 4 ] = 0x01;
				RecomputeUbcHeaderAndDirCRCs( m, false );
				expectReject( "case03_nonprintable_assetType", m );
			}
			// Case 4: formatVersion == 0
			{
				std::vector<byte> m = baselineUbc;
				ubcHeader_t h;
				memcpy( &h, m.data(), sizeof( h ) );
				h.formatVersion = 0;
				memcpy( m.data(), &h, sizeof( h ) );
				RecomputeUbcHeaderAndDirCRCs( m, false );
				expectReject( "case04_version_zero", m );
			}
			// Case 5: Unknown containerFlags bit
			{
				std::vector<byte> m = baselineUbc;
				ubcHeader_t h;
				memcpy( &h, m.data(), sizeof( h ) );
				h.containerFlags |= ( 1u << 15 );
				memcpy( m.data(), &h, sizeof( h ) );
				RecomputeUbcHeaderAndDirCRCs( m, false );
				expectReject( "case05_unknown_containerFlags", m );
			}
			// Case 6: Non-zero header.reserved
			{
				std::vector<byte> m = baselineUbc;
				ubcHeader_t h;
				memcpy( &h, m.data(), sizeof( h ) );
				h.reserved = 1;
				memcpy( m.data(), &h, sizeof( h ) );
				RecomputeUbcHeaderAndDirCRCs( m, false );
				expectReject( "case06_nonzero_reserved", m );
			}
			// Case 7: numSections > UBC_MAX_SECTIONS (129)
			{
				std::vector<byte> m = baselineUbc;
				ubcHeader_t h;
				memcpy( &h, m.data(), sizeof( h ) );
				h.numSections = UBC_MAX_SECTIONS + 1;
				memcpy( m.data(), &h, sizeof( h ) );
				RecomputeUbcHeaderAndDirCRCs( m, false );
				expectReject( "case07_too_many_sections", m );
			}
			// Case 8: totalFileBytes != actualFileBytes
			{
				std::vector<byte> m = baselineUbc;
				ubcHeader_t h;
				memcpy( &h, m.data(), sizeof( h ) );
				h.totalFileBytes -= 1;
				memcpy( m.data(), &h, sizeof( h ) );
				RecomputeUbcHeaderAndDirCRCs( m, false );
				expectReject( "case08_totalFileBytes_mismatch", m );
			}
			// Case 9: Corrupted headerCRC32
			{
				std::vector<byte> m = baselineUbc;
				m[ offsetof( ubcHeader_t, headerCRC32 ) ] ^= 0x01;
				expectReject( "case09_bad_headerCRC32", m, 0 );
			}
			// Case 10: Corrupted sectionsCRC32
			{
				std::vector<byte> m = baselineUbc;
				ubcHeader_t h;
				memcpy( &h, m.data(), sizeof( h ) );
				h.sectionsCRC32 ^= 0x80u;
				memcpy( m.data(), &h, sizeof( h ) );
				RecomputeUbcHeaderAndDirCRCs( m, false );
				expectReject( "case10_bad_sectionsCRC32", m, 0 );
			}
			// Case 11: Duplicate section FourCC
			{
				std::vector<byte> m = baselineUbc;
				ubcSectionEntry_t sec1;
				memcpy( &sec1, m.data() + 64 + 32, sizeof( sec1 ) );
				memcpy( sec1.fourCC, "META", 4 );
				memcpy( m.data() + 64 + 32, &sec1, sizeof( sec1 ) );
				RecomputeUbcHeaderAndDirCRCs( m, true );
				expectReject( "case11_duplicate_fourCC", m, 0 );
			}
			// Case 12: Unaligned section offset
			{
				std::vector<byte> m = baselineUbc;
				ubcSectionEntry_t sec0;
				memcpy( &sec0, m.data() + 64, sizeof( sec0 ) );
				sec0.offset += 1;
				memcpy( m.data() + 64, &sec0, sizeof( sec0 ) );
				RecomputeUbcHeaderAndDirCRCs( m, true );
				expectReject( "case12_unaligned_offset", m, 0 );
			}
			// Case 13: Overlapping / non-monotonic sections
			{
				std::vector<byte> m = baselineUbc;
				ubcSectionEntry_t sec0;
				memcpy( &sec0, m.data() + 64, sizeof( sec0 ) );
				ubcSectionEntry_t sec1;
				memcpy( &sec1, m.data() + 64 + 32, sizeof( sec1 ) );
				sec1.offset = sec0.offset;
				memcpy( m.data() + 64 + 32, &sec1, sizeof( sec1 ) );
				RecomputeUbcHeaderAndDirCRCs( m, true );
				expectReject( "case13_overlapping_sections", m, 0 );
			}
			// Case 14: Overflowing section bounds (offset + size wrap)
			{
				std::vector<byte> m = baselineUbc;
				ubcSectionEntry_t sec1;
				memcpy( &sec1, m.data() + 64 + 32, sizeof( sec1 ) );
				sec1.size = UINT64_MAX - 16ULL;
				memcpy( m.data() + 64 + 32, &sec1, sizeof( sec1 ) );
				RecomputeUbcHeaderAndDirCRCs( m, true );
				expectReject( "case14_overflow_section_bounds", m, 0 );
			}
			// Case 15: Corrupted section CRC32 (mode 1 meta & mode 2 bulk) + non-zero pad (mode 2) + unknown REQUIRED
			{
				ubcSectionEntry_t sec0, sec1;
				memcpy( &sec0, baselineUbc.data() + 64, sizeof( sec0 ) );
				memcpy( &sec1, baselineUbc.data() + 64 + 32, sizeof( sec1 ) );

				// 15a: Corrupt META payload -> rejected in mode 1
				std::vector<byte> m1 = baselineUbc;
				m1[ ( size_t )sec0.offset ] ^= 0xFF;
				expectReject( "case15a_meta_crc_mode1", m1, 1 );

				// 15b: Corrupt DATA (BULK_MEDIA) payload -> accepted in mode 1, rejected in mode 2
				std::vector<byte> m2 = baselineUbc;
				m2[ ( size_t )sec1.offset ] ^= 0xFF;
				if( !TryOpenBuffer( m2, 1 ) )
				{
					ok = false;
					failDetail = "case15b_bulk_mode1_should_skip_crc";
				}
				expectReject( "case15b_bulk_crc_mode2", m2, 2 );

				// 15c: Non-zero alignment pad byte between META end and DATA offset -> rejected in mode 2
				const size_t padPos = ( size_t )( sec0.offset + sec0.size );
				if( padPos < ( size_t )sec1.offset )
				{
					std::vector<byte> m3 = baselineUbc;
					m3[ padPos ] = 0xAA;
					expectReject( "case15c_nonzero_pad_mode2", m3, 2 );
				}

				// 15d: Unknown REQUIRED section rejected by ValidateRequiredSections
				idBinOwnedSlab s;
				if( s.Allocate( baselineUbc.size(), TAG_TEMP ) )
				{
					memcpy( s.MutableData(), baselineUbc.data(), baselineUbc.size() );
					idBinContainerReader r;
					const char* onlyData[] = { "DATA" };
					const char* both[] = { "META", "DATA" };
					if( !r.OpenFromSlab( std::move( s ), "TEST", 1, 1, 2 ) ||
						r.ValidateRequiredSections( onlyData, 1 ) ||
						!r.ValidateRequiredSections( both, 2 ) )
					{
						ok = false;
						failDetail = "case15d_required_sections";
					}
				}
			}
		}

		report( "2. 15-case malformed UBC1 fuzz + required-section check", ok, failDetail.IsEmpty() ? NULL : failDetail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 3. 1-pass front-dir sequential read (0 seeks), Seek64(0) after 4-B sniff,
	//    zero-copy DetachBuffer (0 extra TAG_IDFILE allocs), & idBinSpanReader
	// -------------------------------------------------------------------------
	{
		bool ok = !baselineUbc.empty();
		idStr detail;

		if( ok )
		{
			// 3a. 0-offset start -> 0 seeks
			idCountingMemFile cf( baselineUbc.data(), baselineUbc.size() );
			idBinContainerReader r1;
			if( !r1.OpenFromFile( &cf, "TEST", 1, 1, 2 ) || cf.seekCalls != 0 || cf.eofSeekCalls != 0 )
			{
				ok = false;
				detail.Format( "expected 0 seeks on fresh open (got seek=%d eof=%d)", cf.seekCalls, cf.eofSeekCalls );
			}

			// 3b. 4-byte magic sniff -> non-detached fallback rewinds via Seek64(0)
			if( ok )
			{
				cf.ResetPosAndCounters();
				char magic[ 4 ] = {};
				if( cf.Read( magic, 4 ) != 4 || memcmp( magic, UBC_MAGIC, 4 ) != 0 )
				{
					ok = false;
					detail = "4-byte sniff failed";
				}
				else
				{
					idBinContainerReader r2;
					if( !r2.OpenFromFile( &cf, "TEST", 1, 1, 2 ) || cf.eofSeekCalls != 0 || cf.seekCalls != 1 )
					{
						ok = false;
						detail.Format( "sniff rewind failed (seek=%d eof=%d err=%s)", cf.seekCalls, cf.eofSeekCalls, r2.GetLastError() );
					}
				}
			}

			// 3c. Zero-copy 64-B DetachBuffer adoption -> 0 TAG_IDFILE allocs during OpenFromFile
			if( ok )
			{
				byte* alignedCopy = ( byte* )Mem_AllocAligned( baselineUbc.size(), 64, TAG_IDFILE );
				if( alignedCopy == NULL )
				{
					ok = false;
					detail = "Mem_AllocAligned(64) failed";
				}
				else
				{
					memcpy( alignedCopy, baselineUbc.data(), baselineUbc.size() );
					idFile_Memory memFile( "zerocopy", ( const char* )alignedCopy, ( int )baselineUbc.size() );
					memFile.TakeDataOwnership( 64 );

					const unsigned int beforeTagAllocs = Mem_GetTagAllocationCount( TAG_IDFILE );
					idBinContainerReader r3;
					const bool opened = r3.OpenFromFile( &memFile, "TEST", 1, 1, 2 );
					const unsigned int afterTagAllocs = Mem_GetTagAllocationCount( TAG_IDFILE );
					if( !opened ||
						!r3.GetSlab().WasAdoptedZeroCopy() ||
						( afterTagAllocs - beforeTagAllocs ) != 0 ||
						( ( uintptr_t )r3.GetSlab().Data() & 63u ) != 0 )
					{
						ok = false;
						detail.Format( "zero-copy adopt failed (opened=%d zc=%d allocDelta=%u)",
									   opened ? 1 : 0,
									   r3.GetSlab().WasAdoptedZeroCopy() ? 1 : 0,
									   afterTagAllocs - beforeTagAllocs );
					}

					// 3d. SpanReader & ReadArrayView checks
					if( ok )
					{
						idBinSpanReader dataSpan;
						if( !r3.GetSectionSpan( "DATA", dataSpan ) )
						{
							ok = false;
							detail = "GetSectionSpan(DATA) failed";
						}
						else
						{
							const uint32_t* emptySentinel = dataSpan.ReadArrayView<uint32_t>( 0, 64 );
							const uint32_t* arr = dataSpan.ReadArrayView<uint32_t>( 256, 64 );
							if( emptySentinel == nullptr || arr == nullptr || !dataSpan.Ok() || arr[ 7 ] != 7u * 2654435761u )
							{
								ok = false;
								detail = "ReadArrayView aligned check failed";
							}
							// Misaligned ReadArrayView rejection check
							dataSpan.Seek( 1 );
							const uint32_t* badArr = dataSpan.ReadArrayView<uint32_t>( 1, 4 );
							if( badArr != nullptr || dataSpan.Ok() )
							{
								ok = false;
								detail = "ReadArrayView failed to reject misaligned offset";
							}
						}
					}
				}
			}
		}

		report( "3. Front-dir 0-seek read, sniff Seek64(0), zero-copy DetachBuffer", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 4. idFile_Memory 0-byte Read UBSan & borrowed-buffer DetachBuffer/Clear(true)
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		char dst[ 16 ] = {};

		// 0-byte NULL buffer read
		idFile_Memory emptyMem( "empty", ( const char* )NULL, 0 );
		if( emptyMem.Read( dst, 16 ) != 0 || emptyMem.Read( dst, 0 ) != 0 || emptyMem.Length64() != 0 )
		{
			ok = false;
		}

		// Borrowed read buffer on stack
		const char stackRead[ 16 ] = "borrowed_read";
		idFile_Memory borrowedR( "borrowedR", stackRead, 13 );
		int64 detLen = 0;
		if( borrowedR.DetachBuffer( &detLen, 16 ) != NULL )
		{
			ok = false;
		}
		borrowedR.Clear( true );

		// Borrowed write buffer on stack
		char stackWrite[ 32 ] = {};
		idFile_Memory borrowedW( "borrowedW", stackWrite, ( int )sizeof( stackWrite ) );
		if( borrowedW.Write( "abc", 3 ) != 3 || borrowedW.DetachBuffer( &detLen, 16 ) != NULL || borrowedW.OwnsMemory() )
		{
			ok = false;
		}
		borrowedW.Clear( true );

		// Owned buffer with SetMaxLength must retain ownership so Clear(true) frees cleanly (Carbon M2)
		{
			idFile_Memory maxOwned( "maxOwned" );
			maxOwned.SetMaxLength( 64 );
			if( !maxOwned.OwnsMemory() || maxOwned.DetachBuffer( &detLen, 16 ) != NULL )
			{
				ok = false;
			}
			maxOwned.Clear( true );
		}

		// BeginMemory on a borrowed idFile_Memory must cleanly detach borrowed pointer and allocate owned memory
		{
			idFile_Memory borrowedTarget( "borrowedTarget", stackRead, 13 );
			idBinContainerWriter bw;
			if( !bw.BeginMemory( &borrowedTarget, "TEST", 1, 1, UBC_FLAG_ALIGN_64, 256 ) ||
				!bw.WriteSection( "DATA", "OK", 2, 1, UBC_SEC_FLAG_HAS_CRC32, 1 ) ||
				!bw.Commit() ||
				!borrowedTarget.OwnsMemory() )
			{
				ok = false;
			}
		}

		report( "4. idFile_Memory 0-byte Read & borrowed-buffer DetachBuffer/Clear safety", ok );
	}

	// -------------------------------------------------------------------------
	// 5. idFile_Permanent SyncChecked(), ForceFlush(), seek-to-0 header-patch
	//    fileSize preservation, & FS_APPEND length check
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;
		const idStr permPath = tempDir.Join( "perm_patch.bin" );

		idFile* f = fileSystem->OpenExplicitFileWrite( permPath.c_str() );
		if( f == NULL )
		{
			ok = false;
			detail = "OpenExplicitFileWrite failed";
		}
		else
		{
			byte payload[ 256 ];
			for( int i = 0; i < 256; ++i )
			{
				payload[ i ] = ( byte )i;
			}
			if( f->Write( payload, 256 ) != 256 )
			{
				ok = false;
				detail = "initial write failed";
			}
			f->ForceFlush();
			if( ok && f->Length64() != 256 )
			{
				ok = false;
				detail.Format( "Length64 after write=%lld", ( long long )f->Length64() );
			}
			if( ok && f->Seek64( 0, FS_SEEK_SET ) != 0 )
			{
				ok = false;
				detail = "Seek64(0) failed";
			}
			byte patch[ 64 ];
			memset( patch, 0x5A, sizeof( patch ) );
			if( ok && f->Write( patch, 64 ) != 64 )
			{
				ok = false;
				detail = "header patch write failed";
			}
			if( ok && f->Length64() != 256 )
			{
				ok = false;
				detail.Format( "Length64 inflated after seek-to-0 patch (%lld != 256)", ( long long )f->Length64() );
			}
			if( ok && !f->SyncChecked() )
			{
				ok = false;
				detail = "SyncChecked failed";
			}
			fileSystem->CloseFile( f );

			if( ok )
			{
				std::vector<byte> readBack;
				if( !BcTest_ReadRawFile( permPath.c_str(), readBack ) ||
					readBack.size() != 256 ||
					readBack[ 0 ] != 0x5A || readBack[ 63 ] != 0x5A || readBack[ 64 ] != 64 || readBack[ 255 ] != 255 )
				{
					ok = false;
					detail = "patched file contents mismatch";
				}
			}
		}

		// FS_APPEND length test isolated inside OS temp dir via temporary basePath CVar
		if( ok )
		{
			cvarSystem->SetCVarString( "bc_selfTestTempBase", tempDir.path.c_str() );
			const char* relAppend = "bc_selftest_append.bin";
			const idStr appendOS = fileSystem->RelativePathToOSPath( relAppend, "bc_selfTestTempBase" );
			byte init100[ 100 ];
			memset( init100, 0x11, sizeof( init100 ) );
			if( appendOS.IsEmpty() || !BcTest_WriteRawFile( appendOS.c_str(), init100, sizeof( init100 ) ) )
			{
				ok = false;
				detail = "failed to seed append file";
			}
			else
			{
				idFile* af = fileSystem->OpenFileAppend( relAppend, false, "bc_selfTestTempBase" );
				if( af == NULL )
				{
					ok = false;
					detail = "OpenFileAppend failed";
				}
				else
				{
					if( af->Length64() != 100 )
					{
						ok = false;
						detail.Format( "FS_APPEND initial Length64=%lld", ( long long )af->Length64() );
					}
#if !defined( _WIN32 )
					if( ok )
					{
						af->Seek64( 0, FS_SEEK_SET );
					}
#endif
					byte extra20[ 20 ];
					memset( extra20, 0x22, sizeof( extra20 ) );
					if( ok && ( af->Write( extra20, 20 ) != 20 || af->Length64() != 120 || !af->FlushChecked() ) )
					{
						ok = false;
						detail.Format( "FS_APPEND post-write Length64=%lld", ( long long )af->Length64() );
					}
					fileSystem->CloseFile( af );
					fileSystem->ClearLayerSets();
				}
			}
			cvarSystem->SetCVarString( "bc_selfTestTempBase", "" );
		}

		// Disk streaming writer + VerifyPositionedFile(strictZeroPad=true)
		if( ok )
		{
			const idStr diskUbc = tempDir.Join( "writer_disk.ubc" );
			idScopedAtomicToolMode toolScope( true );
			idBinContainerWriter w;
			const char secA[] = "STREAM_TEST_A";
			const char secB[] = "STREAM_TEST_B_0123456789";
			if( !w.BeginExplicitOS( diskUbc.c_str(), NULL, "TEST", 1, 4, UBC_FLAG_ALIGN_64, true ) ||
				!w.BeginSection( "SECA", 1, UBC_SEC_FLAG_HAS_CRC32, 1 ) ||
				!w.WriteSectionBytes( secA, sizeof( secA ) ) ||
				!w.EndSection() ||
				!w.WriteSection( "SECB", secB, sizeof( secB ), 1, UBC_SEC_FLAG_HAS_CRC32, 1 ) ||
				!w.Commit() )
			{
				ok = false;
				detail.Format( "disk writer failed: %s", w.GetLastError() );
			}
			else
			{
				idPositionedFile pf;
				ubcHeader_t vh;
				idList<ubcSectionEntry_t> vsecs;
				idStr verr;
				if( !pf.Open( diskUbc.c_str() ) || !idBinContainerReader::VerifyPositionedFile( pf, true, &vh, &vsecs, &verr ) || vsecs.Num() != 2 )
				{
					ok = false;
					detail.Format( "VerifyPositionedFile failed: %s", verr.c_str() );
				}
			}
		}

		report( "5. idFile_Permanent SyncChecked/ForceFlush/seek-patch/FS_APPEND & disk writer", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 6. Multi-thread layerSetMutex stress (4 threads, PTHREAD_MUTEX_ERRORCHECK)
	// -------------------------------------------------------------------------
	{
		cvarSystem->SetCVarString( "bc_selfTestTempBase", tempDir.path.c_str() );
		std::atomic<bool> stressOk( true );
		std::vector<std::thread> workers;
		for( int t = 0; t < 4; ++t )
		{
			workers.emplace_back( [ t, &stressOk ]()
			{
				idStr probe;
				for( int i = 0; i < 150; ++i )
				{
					probe.Format( "__bc_selftest_dummy_t%d_%d.bin", t, i & 7 );
					( void )fileSystem->GetFileLayer( probe.c_str() );
					( void )FS_LayerPackHoldsFile( probe.c_str(), 0 );
					FS_RegisterLayerPath( 0, probe.c_str() );
					if( ( i & 31 ) == 0 )
					{
						idStr relTmp;
						relTmp.Format( "bc_stress_t%d_%d.bin", t, i );
						idFile* wf = fileSystem->OpenFileWrite( relTmp.c_str(), "bc_selfTestTempBase" );
						if( wf != NULL )
						{
							wf->Write( "W", 1 );
							fileSystem->CloseFile( wf );
						}
						idFile* af = fileSystem->OpenFileAppend( relTmp.c_str(), false, "bc_selfTestTempBase" );
						if( af != NULL )
						{
							af->Write( "A", 1 );
							fileSystem->CloseFile( af );
						}
					}
					if( ( i & 15 ) == 0 )
					{
						fileSystem->ClearLayerSets();
					}
				}
				if( !fileSystem->IsInitialized() )
				{
					stressOk.store( false, std::memory_order_relaxed );
				}
			} );
		}
		for( size_t i = 0; i < workers.size(); ++i )
		{
			workers[ i ].join();
		}
		fileSystem->ClearLayerSets();
		cvarSystem->SetCVarString( "bc_selfTestTempBase", "" );
		report( "6. Multi-thread layerSetMutex stress (4 threads)", stressOk.load() );
	}

	// -------------------------------------------------------------------------
	// 7. Cache_IsFresh() (BC_EvaluateCacheFreshness)
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		// Find any existing read-only VFS source without writing anything to base/
		idStr existingSrc;
		const char* candidates[] = { "default.cfg", "binary.conf", "def/aas.def", "materials/base_light.mtr" };
		for( size_t i = 0; i < sizeof( candidates ) / sizeof( candidates[ 0 ] ); ++i )
		{
			if( fileSystem->GetFileLayer( candidates[ i ] ) >= 0 )
			{
				existingSrc = candidates[ i ];
				break;
			}
		}
		if( existingSrc.IsEmpty() )
		{
			idFileList* fl = fileSystem->ListFiles( "", ".cfg" );
			if( fl != NULL )
			{
				if( fl->GetNumFiles() > 0 )
				{
					existingSrc = fl->GetFile( 0 );
				}
				fileSystem->FreeFileList( fl );
			}
		}

		// 7a. !hasSource -> accepted & NEVER deleted
		const idStr sourcelessPath = tempDir.Join( "sourceless.ubc" );
		if( !BcTest_WriteRawFile( sourcelessPath.c_str(), "KEEP", 4 ) )
		{
			ok = false;
			detail = "failed creating sourceless temp file";
		}
		else
		{
			ubcHeader_t hdr;
			memset( &hdr, 0, sizeof( hdr ) );
			hdr.containerFlags = UBC_FLAG_FROM_SOURCE_CACHE;
			hdr.sourceTimestamp = 12345;
			hdr.sourceLength = 999;
			bcCacheFreshness_t fresh;
			const bool useIt = BC_EvaluateCacheFreshness( "generated/__bc_none__.ubc",
														  "__bc_selftest_missing_src_99999__.map",
														  &hdr, false, 0, sourcelessPath.c_str(), fresh );
			fsStat64_t st;
			if( !useIt || fresh.hasSource || !fresh.useCached || !fresh.useLegacyOrPackedFallback ||
				fresh.deletedStaleLoose || !FS_Stat64( sourcelessPath.c_str(), st ) )
			{
				ok = false;
				detail = "sourceless cache must be accepted and never deleted";
			}
		}

		// 7b. Matching & mismatched source tests when VFS has any source file
		if( ok && !existingSrc.IsEmpty() )
		{
			resolvedFile_t srcLoc;
			memset( &srcLoc, 0, sizeof( srcLoc ) );
			if( fileSystem->LocateFile( existingSrc.c_str(), srcLoc, FSFLAG_SEARCH_DIRS ) )
			{
				// Fresh match -> useCached=true, loose file untouched
				const idStr freshPath = tempDir.Join( "fresh_cache.ubc" );
				BcTest_WriteRawFile( freshPath.c_str(), "FRESH", 5 );
				ubcHeader_t hdr;
				memset( &hdr, 0, sizeof( hdr ) );
				hdr.containerFlags = UBC_FLAG_FROM_SOURCE_CACHE;
				hdr.sourceTimestamp = ( int64_t )srcLoc.timestamp;
				hdr.sourceLength = ( uint64_t )srcLoc.length;
				bcCacheFreshness_t res;
				fsStat64_t st;
				if( !BC_EvaluateCacheFreshness( "generated/bc_fresh.ubc", existingSrc.c_str(), &hdr, false, 0, freshPath.c_str(), res ) ||
					!res.hasSource || !res.useCached || res.deletedStaleLoose || !FS_Stat64( freshPath.c_str(), st ) )
				{
					ok = false;
					detail = "matching source was not treated as fresh";
				}

				// Stale mismatch -> useCached=false, exact OS loose file deleted
				const idStr stalePath = tempDir.Join( "stale_cache.ubc" );
				BcTest_WriteRawFile( stalePath.c_str(), "STALE", 5 );
				hdr.sourceLength = ( uint64_t )srcLoc.length + 17ULL;
				if( ok )
				{
					if( BC_EvaluateCacheFreshness( "generated/bc_stale.ubc", existingSrc.c_str(), &hdr, false, 0, stalePath.c_str(), res ) ||
						res.useCached || !res.deletedStaleLoose || FS_Stat64( stalePath.c_str(), st ) )
					{
						ok = false;
						detail = "stale loose cache was not rejected and deleted";
					}
				}

				// fs_resourceLoadPriority 1 packed fallback check (Carbon M1 / Fable M2)
				if( ok )
				{
					const int prevPrio = fs_resourceLoadPriority.GetInteger();
					fs_resourceLoadPriority.SetInteger( 1 );
					const int srcLayer = fileSystem->GetFileLayer( existingSrc.c_str() );
					bcCacheFreshness_t prioSameLayer;
					const bool sameOk = BC_EvaluateCacheFreshness( "generated/bc_packed.ubc", existingSrc.c_str(), &hdr, true, srcLayer, stalePath.c_str(), prioSameLayer );
					bcCacheFreshness_t prioLowerPack;
					const bool lowerOk = BC_EvaluateCacheFreshness( "generated/bc_packed.ubc", existingSrc.c_str(), &hdr, true, srcLayer - 1, stalePath.c_str(), prioLowerPack );
					fs_resourceLoadPriority.SetInteger( prevPrio );
					if( !sameOk || !prioSameLayer.useCached || !prioSameLayer.useLegacyOrPackedFallback || prioSameLayer.deletedStaleLoose )
					{
						ok = false;
						detail = "fs_resourceLoadPriority 1 packed same-layer cache must be accepted as fresh";
					}
					else if( lowerOk || prioLowerPack.useCached || prioLowerPack.useLegacyOrPackedFallback || prioLowerPack.deletedStaleLoose )
					{
						ok = false;
						detail = "higher-layer source must still override lower-layer packed cache";
					}
				}
			}
		}

		report( "7. Cache_IsFresh() (fresh, stale delete, sourceless keep, prio=1)", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 8. idResourceContainer::Init fuzz + valid synthetic .resources
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

#if ENABLE_LEGACY_RESOURCES
		auto expectResReject = [&]( const char* name, const std::vector<byte>& bytes )
		{
			const idStr p = tempDir.Join( name );
			if( !BcTest_WriteRawFile( p.c_str(), bytes.data(), bytes.size() ) )
			{
				ok = false;
				detail = name;
				return;
			}
			idResourceContainer rc;
			if( rc.Init( p.c_str(), name, true ) )
			{
				ok = false;
				if( detail.IsEmpty() )
				{
					detail.Format( "expected reject for %s", name );
				}
			}
		};

		// Fuzz 1: bad magic
		{
			std::vector<byte> b;
			WriteBE32( b, 0xDEADBEEFu );
			WriteBE32( b, 12u );
			WriteBE32( b, 4u );
			WriteBE32( b, 0u );
			expectResReject( "fuzz_bad_magic.resources", b );
		}
		// Fuzz 2: < 12 B truncation
		{
			std::vector<byte> b( 8, 0 );
			expectResReject( "fuzz_trunc.resources", b );
		}
		// Fuzz 3: tableOffset + tableLength wrap
		{
			std::vector<byte> b;
			WriteBE32( b, RESOURCE_FILE_MAGIC );
			WriteBE32( b, 0x7FFFFFF0u );
			WriteBE32( b, 0x00000100u );
			WriteBE32( b, 0u );
			expectResReject( "fuzz_wrap.resources", b );
		}
		// Fuzz 4: numEntries = 0x7FFFFFFF
		{
			std::vector<byte> b;
			WriteBE32( b, RESOURCE_FILE_MAGIC );
			WriteBE32( b, 12u );
			WriteBE32( b, 4u );
			WriteBE32( b, 0x7FFFFFFFu );
			expectResReject( "fuzz_huge_count.resources", b );
		}
		// Fuzz 5: nameLen = 4096 (> 255)
		{
			std::vector<byte> b;
			WriteBE32( b, RESOURCE_FILE_MAGIC );
			WriteBE32( b, 12u );
			WriteBE32( b, 24u );
			WriteBE32( b, 1u );
			WriteLE32( b, 4096u );
			WriteBE32( b, 12u );
			WriteBE32( b, 0u );
			b.resize( 36, 'a' );
			expectResReject( "fuzz_long_name.resources", b );
		}
		// Fuzz 6: embedded NUL in entry name
		{
			std::vector<byte> b;
			WriteBE32( b, RESOURCE_FILE_MAGIC );
			WriteBE32( b, 12u );
			WriteBE32( b, 4u + 4u + 7u + 8u );
			WriteBE32( b, 1u );
			WriteLE32( b, 7u );
			const char badName[ 7 ] = { 'f', 'o', 'o', '\0', 'b', 'a', 'r' };
			b.insert( b.end(), badName, badName + 7 );
			WriteBE32( b, 12u );
			WriteBE32( b, 0u );
			expectResReject( "fuzz_nul_name.resources", b );
		}
		// Fuzz 7: OOB entry offset/length
		{
			std::vector<byte> b;
			WriteBE32( b, RESOURCE_FILE_MAGIC );
			WriteBE32( b, 12u );
			WriteBE32( b, 4u + 4u + 4u + 8u );
			WriteBE32( b, 1u );
			WriteLE32( b, 4u );
			b.push_back( 'a' ); b.push_back( '.' ); b.push_back( 'b' ); b.push_back( 'c' );
			WriteBE32( b, 100u );
			WriteBE32( b, 999999u );
			expectResReject( "fuzz_oob_entry.resources", b );
		}

		// Valid synthetic .resources: duplicate name (last wins), 0-byte, mixed-case, // path
		if( ok )
		{
			struct synthEntry_t { const char* name; const char* payload; uint32_t off; uint32_t len; };
			synthEntry_t entries[ 5 ] =
			{
				{ "dup/test.txt",     "OLD",    0, 3 },
				{ "dup/test.txt",     "NEW_OK", 0, 6 },
				{ "empty/zero.bin",   "",       0, 0 },
				{ "MixCase/File.DAT", "MIXED",  0, 5 },
				{ "weird//path.txt",  "SLASH",  0, 5 }
			};

			std::vector<byte> fileBytes;
			// Reserve 12-byte header
			fileBytes.resize( 12, 0 );
			for( int i = 0; i < 5; ++i )
			{
				entries[ i ].off = ( uint32_t )fileBytes.size();
				fileBytes.insert( fileBytes.end(),
								  ( const byte* )entries[ i ].payload,
								  ( const byte* )entries[ i ].payload + entries[ i ].len );
			}
			const uint32_t tableOff = ( uint32_t )fileBytes.size();
			WriteBE32( fileBytes, 5u );
			for( int i = 0; i < 5; ++i )
			{
				const uint32_t nameLen = ( uint32_t )strlen( entries[ i ].name );
				WriteLE32( fileBytes, nameLen );
				fileBytes.insert( fileBytes.end(),
								  ( const byte* )entries[ i ].name,
								  ( const byte* )entries[ i ].name + nameLen );
				WriteBE32( fileBytes, entries[ i ].off );
				WriteBE32( fileBytes, entries[ i ].len );
			}
			const uint32_t tableLen = ( uint32_t )fileBytes.size() - tableOff;
			// Patch 12-byte BE header
			std::vector<byte> hdrBE;
			WriteBE32( hdrBE, RESOURCE_FILE_MAGIC );
			WriteBE32( hdrBE, tableOff );
			WriteBE32( hdrBE, tableLen );
			memcpy( fileBytes.data(), hdrBE.data(), 12 );

			const idStr validResPath = tempDir.Join( "valid_synth.resources" );
			if( !BcTest_WriteRawFile( validResPath.c_str(), fileBytes.data(), fileBytes.size() ) )
			{
				ok = false;
				detail = "failed writing valid synthetic .resources";
			}
			else
			{
				idResourceContainer rc;
				if( !rc.Init( validResPath.c_str(), "valid_synth.resources", true ) || rc.GetNumFileResources() != 5 )
				{
					ok = false;
					detail = "valid synthetic .resources failed Init";
				}
				else
				{
					char readBuf[ 16 ] = {};
					if( rc.ReadAt( entries[ 1 ].off, readBuf, entries[ 1 ].len, false ) != ( int64 )entries[ 1 ].len ||
						memcmp( readBuf, "NEW_OK", 6 ) != 0 )
					{
						ok = false;
						detail = "ReadAt mismatch on synthetic .resources";
					}
					if( ok && rc.ReadAt( entries[ 2 ].off, readBuf, 0, false ) != 0 )
					{
						ok = false;
						detail = "0-byte ReadAt failed";
					}
				}
			}
		}
#endif

		// Malformed preloadEntry_s::ReadValidated checks (Carbon M4 / Fable Minor 12)
		if( ok )
		{
			// Out-of-range resType
			std::vector<byte> badType;
			WriteBE32( badType, 99u );
			WriteLE32( badType, 3u );
			badType.push_back( 'a' ); badType.push_back( 'b' ); badType.push_back( 'c' );
			WriteBE32( badType, 0u ); WriteBE32( badType, 0u ); WriteBE32( badType, 0u ); WriteBE32( badType, 0u );
			idFile_Memory mfBadType( "badPreloadType", ( const char* )badType.data(), ( int )badType.size() );
			preloadEntry_s pe;
			if( pe.ReadValidated( &mfBadType ) )
			{
				ok = false;
				detail = "preloadEntry_s::ReadValidated accepted invalid resType";
			}

			// Truncated imgData (< 16 bytes remaining)
			if( ok )
			{
				std::vector<byte> truncImg;
				WriteBE32( truncImg, ( uint32_t )PRELOAD_IMAGE );
				WriteLE32( truncImg, 3u );
				truncImg.push_back( 'a' ); truncImg.push_back( 'b' ); truncImg.push_back( 'c' );
				WriteBE32( truncImg, 0u );
				idFile_Memory mfTrunc( "truncPreload", ( const char* )truncImg.data(), ( int )truncImg.size() );
				if( pe.ReadValidated( &mfTrunc ) )
				{
					ok = false;
					detail = "preloadEntry_s::ReadValidated accepted truncated imgData";
				}
			}
		}

#if ENABLE_LEGACY_RESOURCES
		report( "8. idResourceContainer::Init fuzz (7 cases) + valid synthetic .resources + preload", ok, detail.IsEmpty() ? NULL : detail.c_str() );
#else
		report( "8. preloadEntry_s::ReadValidated fuzz (legacy .resources compiled out)", ok, detail.IsEmpty() ? NULL : detail.c_str() );
#endif
	}

	// -------------------------------------------------------------------------
	// 9. 8-thread idPositionedFile::ReadAt stress, FS_Stat64 symlink,
	//    idFile_InnerResource Seek, & FS_ListPackFiles non-recursive check
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		const size_t patternSize = 256u * 1024u;
		std::vector<byte> pattern( patternSize );
		for( size_t i = 0; i < patternSize; ++i )
		{
			pattern[ i ] = ( byte )( ( i * 131u + ( i >> 8 ) ) & 0xFFu );
		}

		const idStr posPath = tempDir.Join( "pos_stress.bin" );
		idPositionedFile pf;
		if( !BcTest_WriteRawFile( posPath.c_str(), pattern.data(), pattern.size() ) || !pf.Open( posPath.c_str() ) )
		{
			ok = false;
			detail = "failed opening positioned stress file";
		}
		else
		{
			std::atomic<bool> threadOk( true );
			std::vector<std::thread> readers;
			for( int t = 0; t < 8; ++t )
			{
				readers.emplace_back( [ t, &pf, &pattern, patternSize, &threadOk ]()
				{
					uint32_t rng = 0x9E3779B9u ^ ( uint32_t )( t * 2654435761u + 17u );
					std::vector<byte> tmp( 4096 );
					for( int iter = 0; iter < 200 && threadOk.load( std::memory_order_relaxed ); ++iter )
					{
						rng = rng * 1664525u + 1013904223u;
						const size_t len = 1u + ( ( rng >> 16 ) % 4096u );
						rng = rng * 1664525u + 1013904223u;
						const size_t off = ( rng >> 8 ) % ( patternSize - len );
						const int64 got = pf.ReadAt( ( uint64 )off, tmp.data(), len, false );
						if( got != ( int64 )len || memcmp( tmp.data(), pattern.data() + off, len ) != 0 )
						{
							threadOk.store( false, std::memory_order_relaxed );
							return;
						}
					}
				} );
			}
			for( size_t i = 0; i < readers.size(); ++i )
			{
				readers[ i ].join();
			}
			if( !threadOk.load() )
			{
				ok = false;
				detail = "8-thread ReadAt byte mismatch";
			}

#if !defined( _WIN32 )
			if( ok )
			{
				const idStr linkPath = tempDir.Join( "pos_link.bin" );
				fsStat64_t st;
				if( symlink( posPath.c_str(), linkPath.c_str() ) != 0 ||
					!FS_Stat64( linkPath.c_str(), st ) ||
					!st.isRegular || st.size != ( uint64 )patternSize )
				{
					ok = false;
					detail = "FS_Stat64 POSIX symlink target check failed";
				}
			}
#endif

#if ENABLE_LEGACY_RESOURCES
			// idFile_InnerResource FS_SEEK_END(0)==length & non-mutating OOB Seek
			if( ok )
			{
				idFile_InnerResource inner( "inner_slice", &pf, 1024, 4096 );
				if( inner.Seek64( 0, FS_SEEK_END ) != 0 || inner.Tell64() != 4096 ||
					inner.Seek64( 16, FS_SEEK_END ) != 0 || inner.Tell64() != 4080 ||
					inner.Seek64( 5000, FS_SEEK_SET ) != -1 || inner.Tell64() != 4080 ||
					inner.Seek64( -1, FS_SEEK_SET ) != -1 || inner.Tell64() != 4080 )
				{
					ok = false;
					detail = "idFile_InnerResource Seek64 invariants failed";
				}
			}
#endif
			pf.Close();
		}

		// FS_ListPackFiles non-recursive check
		if( ok )
		{
			const idStr packDir = tempDir.Join( "packdir" );
			const idStr subDir = tempDir.Join( "packdir/sub" );
			if( !BcTest_MakeDir( packDir.c_str() ) || !BcTest_MakeDir( subDir.c_str() ) ||
				!BcTest_WriteRawFile( tempDir.Join( "packdir/a.pk4" ).c_str(), "1", 1 ) ||
				!BcTest_WriteRawFile( tempDir.Join( "packdir/B.PK4" ).c_str(), "2", 1 ) ||
				!BcTest_WriteRawFile( tempDir.Join( "packdir/ignore.txt" ).c_str(), "3", 1 ) ||
				!BcTest_WriteRawFile( tempDir.Join( "packdir/sub/nested.pk4" ).c_str(), "4", 1 ) )
			{
				ok = false;
				detail = "failed setting up FS_ListPackFiles test dir";
			}
			else
			{
				idStrList found;
				const int n = FS_ListPackFiles( packDir.c_str(), ".pk4", found );
				if( n != 2 || found.Num() != 2 )
				{
					ok = false;
					detail.Format( "FS_ListPackFiles expected 2, got %d", n );
				}
			}
		}

#if ENABLE_LEGACY_RESOURCES
		report( "9. 8-thread ReadAt, FS_Stat64 symlink, InnerResource Seek, ListPackFiles", ok, detail.IsEmpty() ? NULL : detail.c_str() );
#else
		report( "9. 8-thread ReadAt, FS_Stat64 symlink, ListPackFiles", ok, detail.IsEmpty() ? NULL : detail.c_str() );
#endif
	}

	// -------------------------------------------------------------------------
	// 10. AtomicFileStage commit, abort, durableSync, group, & 0 orphan .tmp.*
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		const idStr stageDir = tempDir.Join( "stagedir" );
		if( !BcTest_MakeDir( stageDir.c_str() ) )
		{
			ok = false;
			detail = "failed creating stagedir";
		}
		else
		{
			const idStr target = tempDir.Join( "stagedir/target.bin" );
			if( !BcTest_WriteRawFile( target.c_str(), "ORIG", 4 ) )
			{
				ok = false;
				detail = "failed seeding target";
			}

			// Abort preserves prior target and deletes staged .tmp.*
			if( ok )
			{
				idAtomicFileStage stg;
				idStr stagedPath;
				if( !stg.BeginExplicitOS( target.c_str(), NULL, false ) )
				{
					ok = false;
					detail = "BeginExplicitOS (abort) failed";
				}
				else
				{
					stagedPath = stg.GetStagedOSPath();
					stg.GetFile()->Write( "PARTIAL", 7 );
					stg.Abort();
					fsStat64_t st;
					std::vector<byte> content;
					if( FS_Stat64( stagedPath.c_str(), st ) ||
						!BcTest_ReadRawFile( target.c_str(), content ) ||
						content.size() != 4 || memcmp( content.data(), "ORIG", 4 ) != 0 )
					{
						ok = false;
						detail = "Abort left tmp file or corrupted prior target";
					}
				}
			}

			// Commit replaces target cleanly
			if( ok )
			{
				idScopedAtomicToolMode toolScope( true );
				idAtomicFileStage stg;
				if( !stg.BeginExplicitOS( target.c_str(), NULL, true ) )
				{
					ok = false;
					detail = "BeginExplicitOS (commit) failed";
				}
				else
				{
					stg.GetFile()->Write( "COMMITTED_V2", 12 );
					if( !stg.Commit() )
					{
						ok = false;
						detail = "Commit failed";
					}
					else
					{
						std::vector<byte> content;
						if( !BcTest_ReadRawFile( target.c_str(), content ) ||
							content.size() != 12 || memcmp( content.data(), "COMMITTED_V2", 12 ) != 0 )
						{
							ok = false;
							detail = "Committed contents mismatch";
						}
					}
				}
			}

			// StageGroup ordered commit
			if( ok )
			{
				idAtomicFileStageGroup grp;
				const idStr g1 = tempDir.Join( "stagedir/grp1.bin" );
				const idStr g2 = tempDir.Join( "stagedir/grp2.bin" );
				idAtomicFileStage* s1 = grp.AddExplicitOS( g1.c_str(), NULL, false );
				idAtomicFileStage* s2 = grp.AddExplicitOS( g2.c_str(), NULL, false );
				if( s1 == NULL || s2 == NULL )
				{
					ok = false;
					detail = "StageGroup AddExplicitOS failed";
				}
				else
				{
					s1->GetFile()->Write( "ONE", 3 );
					s2->GetFile()->Write( "TWO", 3 );
					if( !grp.CommitAll() )
					{
						ok = false;
						detail = "StageGroup CommitAll failed";
					}
				}
			}

			if( ok && BcTest_HasAnyTmpFiles( stageDir.c_str() ) )
			{
				ok = false;
				detail = "orphan .tmp.* left behind in stagedir";
			}
		}

		report( "10. AtomicFileStage commit, abort, group & zero orphan .tmp.*", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	if( failures == 0 )
	{
		common->Printf( "bcSelfTest: PASS\n" );
	}
	else
	{
		common->Printf( "bcSelfTest: FAIL (%d failures)\n", failures );
	}
}
