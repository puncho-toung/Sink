/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

Read-only legacy .resources, .pk4 (ZIP via zlib), .smf, and loose directory
ingestors for standalone smfpack.

===========================================================================
*/

#include "SmfIngest.h"
#include "SmfPackIO.h"

#include "lz4.h"
#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace smfpack
{

namespace
{

void RecordEntry( IngestResult& acc, SourceEntry&& entry )
{
	auto it = acc.entries.find( entry.canonPath );
	if( it == acc.entries.end() )
	{
		acc.inputOrder.push_back( entry.canonPath );
		acc.entries.emplace( entry.canonPath, std::move( entry ) );
	}
	else
	{
		if( it->second.kind != entry.kind || it->second.containerOSPath != entry.containerOSPath )
		{
			acc.shadowedEntries++;
		}
		it->second = std::move( entry );
	}
}

bool IsContainerExtension( const std::string& ext )
{
	return ext == ".smf" || ext == ".pk4" || ext == ".resources";
}

// Parse ZIP extra fields for timestamp in exact File_Zip.cpp:196-251 priority:
//   1. NTFS extra field 0x000a (tag 1: FILETIME 100ns since 1601-01-01)
//   2. Extended timestamp 0x5455 (flags bit 0 -> LE Unix seconds)
//   3. Deterministic arithmetic UTC from DOS date/time (NEVER mktime!)
int64_t ParseZipTimestamp( const uint8_t* extra, size_t extraLen, uint16_t dosDate, uint16_t dosTime ) noexcept
{
	// Pass 1: NTFS extra field 0x000a
	size_t pos = 0;
	while( pos + 4 <= extraLen )
	{
		const uint16_t headerId = ReadLE16( extra + pos );
		const uint16_t dataSize = ReadLE16( extra + pos + 2 );
		if( pos + 4 + dataSize > extraLen )
		{
			break;
		}
		if( headerId == 0x000Au && dataSize >= 4 + 4 + 8 )
		{
			const uint8_t* data = extra + pos + 4;
			size_t attr = 4; // skip 4 reserved bytes
			while( attr + 4 <= dataSize )
			{
				const uint16_t tag  = ReadLE16( data + attr );
				const uint16_t size = ReadLE16( data + attr + 2 );
				if( attr + 4 + size > dataSize )
				{
					break;
				}
				if( tag == 0x0001u && size >= 8u )
				{
					const uint64_t fileTime = ReadLE64( data + attr + 4 );
					constexpr uint64_t kUnixEpoch = 116444736000000000ULL;
					if( fileTime > kUnixEpoch )
					{
						return static_cast<int64_t>( ( fileTime - kUnixEpoch ) / 10000000ULL );
					}
					break;
				}
				attr += 4 + size;
			}
		}
		pos += 4 + dataSize;
	}

	// Pass 2: Extended timestamp 0x5455
	pos = 0;
	while( pos + 4 <= extraLen )
	{
		const uint16_t headerId = ReadLE16( extra + pos );
		const uint16_t dataSize = ReadLE16( extra + pos + 2 );
		if( pos + 4 + dataSize > extraLen )
		{
			break;
		}
		if( headerId == 0x5455u && dataSize >= 5u && ( extra[pos + 4] & 1u ) != 0u )
		{
			const int32_t seconds = static_cast<int32_t>( ReadLE32( extra + pos + 5 ) );
			return ( seconds > 0 ) ? static_cast<int64_t>( seconds ) : 0;
		}
		pos += 4 + dataSize;
	}

	// Pass 3: Deterministic arithmetic UTC from DOS date/time
	return DosDateTimeToUtc( dosDate, dosTime );
}

void ParseZip64Extra(
	const uint8_t* extra,
	size_t extraLen,
	bool needUncomp,
	bool needComp,
	bool needLocalOff,
	uint64_t& uncompSize,
	uint64_t& compSize,
	uint64_t& localOff ) noexcept
{
	size_t pos = 0;
	while( pos + 4 <= extraLen )
	{
		const uint16_t headerId = ReadLE16( extra + pos );
		const uint16_t dataSize = ReadLE16( extra + pos + 2 );
		if( pos + 4 + dataSize > extraLen )
		{
			break;
		}
		if( headerId == 0x0001u )
		{
			const uint8_t* d = extra + pos + 4;
			size_t cur = 0;
			if( needUncomp && cur + 8 <= dataSize )
			{
				uncompSize = ReadLE64( d + cur );
				cur += 8;
			}
			if( needComp && cur + 8 <= dataSize )
			{
				compSize = ReadLE64( d + cur );
				cur += 8;
			}
			if( needLocalOff && cur + 8 <= dataSize )
			{
				localOff = ReadLE64( d + cur );
				cur += 8;
			}
			return;
		}
		pos += 4 + dataSize;
	}
}

} // namespace

bool IsExcludedRuntimeOrAuthoringPath( const std::string& canonPath )
{
	if( StartsWithCI( canonPath, "savegames/" ) ||
		StartsWithCI( canonPath, "screenshots/" ) ||
		StartsWithCI( canonPath, "_tb/" ) ||
		StartsWithCI( canonPath, "_bl/" ) )
	{
		return true;
	}
	if( canonPath == "qconsole.log" ||
		canonPath == "d3bfgconfig.cfg" ||
		canonPath == "autoexec.cfg" )
	{
		return true;
	}
	if( StartsWithCI( canonPath, "pipelines_" ) && EndsWithCI( canonPath, ".txt" ) )
	{
		return true;
	}
	if( StartsWithCI( canonPath, "env/maps/" ) && EndsWithCI( canonPath, ".exr" ) )
	{
		return true;
	}
	const std::string ext = FileExtensionLower( canonPath );
	if( ext == ".dll" || ext == ".so" || ext == ".dylib" || ext == ".blend" )
	{
		return true;
	}
	return false;
}

bool ReadSourceEntryBytes( const SourceEntry& entry, std::vector<uint8_t>& out, std::string& err )
{
	if( entry.uncompressedSize > SMF_MAX_STORE_ENTRY_BYTES )
	{
		err = "entry '" + entry.canonPath + "' exceeds SMF_MAX_STORE_ENTRY_BYTES";
		return false;
	}
	if( entry.kind == SourceKind::MemoryBuffer )
	{
		out = entry.memData;
		return true;
	}
	if( entry.uncompressedSize == 0ULL )
	{
		out.clear();
		return true;
	}
	if( entry.uncompressedSize > static_cast<uint64_t>( SIZE_MAX ) )
	{
		err = "entry '" + entry.canonPath + "' exceeds addressable RAM";
		return false;
	}

	OSFileReader reader;
	if( !reader.Open( entry.containerOSPath, err ) )
	{
		return false;
	}

	if( entry.kind == SourceKind::LooseFile )
	{
		out.resize( static_cast<size_t>( entry.uncompressedSize ) );
		return reader.ReadAt( 0, out.data(), out.size(), err );
	}

	if( entry.kind == SourceKind::ResourceEntry )
	{
		out.resize( static_cast<size_t>( entry.uncompressedSize ) );
		return reader.ReadAt( entry.rawOffset, out.data(), out.size(), err );
	}

	if( entry.kind == SourceKind::ZipEntry )
	{
		uint8_t lfh[30];
		if( !reader.ReadAt( entry.rawOffset, lfh, sizeof( lfh ), err ) )
		{
			return false;
		}
		if( ReadLE32( lfh ) != 0x04034B50u )
		{
			err = "corrupt ZIP local file header for '" + entry.canonPath + "'";
			return false;
		}
		const uint16_t nameLen  = ReadLE16( lfh + 26 );
		const uint16_t extraLen = ReadLE16( lfh + 28 );
		const uint64_t dataOff  = entry.rawOffset + 30ULL + static_cast<uint64_t>( nameLen ) + static_cast<uint64_t>( extraLen );
		if( dataOff > reader.Length() || entry.compressedSize > reader.Length() - dataOff )
		{
			err = "ZIP payload out of bounds for '" + entry.canonPath + "'";
			return false;
		}

		if( entry.zipMethod == 0u )
		{
			if( entry.compressedSize != entry.uncompressedSize )
			{
				err = "ZIP STORE size mismatch for '" + entry.canonPath + "'";
				return false;
			}
			out.resize( static_cast<size_t>( entry.uncompressedSize ) );
			if( !reader.ReadAt( dataOff, out.data(), out.size(), err ) )
			{
				return false;
			}
		}
		else if( entry.zipMethod == 8u )
		{
			std::vector<uint8_t> comp( static_cast<size_t>( entry.compressedSize ) );
			if( !comp.empty() && !reader.ReadAt( dataOff, comp.data(), comp.size(), err ) )
			{
				return false;
			}
			out.resize( static_cast<size_t>( entry.uncompressedSize ) );

			z_stream zs{};
			if( inflateInit2( &zs, -MAX_WBITS ) != Z_OK )
			{
				err = "zlib inflateInit2 failed for '" + entry.canonPath + "'";
				return false;
			}

			size_t inPos  = 0;
			size_t outPos = 0;
			int zret = Z_OK;
			while( zret == Z_OK )
			{
				if( zs.avail_in == 0 && inPos < comp.size() )
				{
					const size_t chunk = std::min<size_t>( comp.size() - inPos, 0x40000000u );
					zs.next_in  = comp.data() + inPos;
					zs.avail_in = static_cast<uInt>( chunk );
					inPos += chunk;
				}
				if( zs.avail_out == 0 && outPos < out.size() )
				{
					const size_t chunk = std::min<size_t>( out.size() - outPos, 0x40000000u );
					zs.next_out  = out.data() + outPos;
					zs.avail_out = static_cast<uInt>( chunk );
					outPos += chunk;
				}
				zret = inflate( &zs, Z_NO_FLUSH );
				if( zret == Z_BUF_ERROR && inPos == comp.size() && outPos == out.size() )
				{
					break;
				}
			}
			const uint64_t totalOut = static_cast<uint64_t>( zs.total_out );
			inflateEnd( &zs );

			if( zret != Z_STREAM_END || totalOut != entry.uncompressedSize )
			{
				err = "zlib inflate failed for '" + entry.canonPath + "'";
				return false;
			}
		}
		else
		{
			err = "unsupported ZIP compression method for '" + entry.canonPath + "'";
			return false;
		}

		if( entry.hasExpectedCrc32 )
		{
			const uint32_t actualCrc = UbcCRC32( out.data(), out.size() );
			if( actualCrc != entry.expectedCrc32 )
			{
				err = "ZIP CRC32 mismatch for '" + entry.canonPath + "'";
				return false;
			}
		}
		return true;
	}

	if( entry.kind == SourceKind::SmfEntry )
	{
		if( entry.smfCompression == SMF_COMP_NONE )
		{
			out.resize( static_cast<size_t>( entry.uncompressedSize ) );
			if( !reader.ReadAt( entry.rawOffset, out.data(), out.size(), err ) )
			{
				return false;
			}
		}
		else if( entry.smfCompression == SMF_COMP_LZ4_CHUNKED )
		{
			if( entry.compressedSize < 17ULL || entry.uncompressedSize > SMF_MAX_COMPRESSED_ENTRY_BYTES )
			{
				err = "invalid SMF LZ4_CHUNKED sizes for '" + entry.canonPath + "'";
				return false;
			}
			uint8_t chHdr[8];
			if( !reader.ReadAt( entry.rawOffset, chHdr, sizeof( chHdr ), err ) )
			{
				return false;
			}
			const uint32_t chunkSize = ReadLE32( chHdr );
			const uint32_t numChunks = ReadLE32( chHdr + 4 );
			const uint32_t expectedChunks = static_cast<uint32_t>( ( entry.uncompressedSize + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES );
			if( chunkSize != SMF_LZ4_CHUNK_BYTES || numChunks != expectedChunks )
			{
				err = "invalid SMF LZ4 chunk header for '" + entry.canonPath + "'";
				return false;
			}
			std::vector<uint32_t> offsets( static_cast<size_t>( numChunks ) + 1u );
			if( !reader.ReadAt( entry.rawOffset + 8ULL, offsets.data(), offsets.size() * sizeof( uint32_t ), err ) )
			{
				return false;
			}
			const char* verr = nullptr;
			if( !SmfValidateLz4ChunkTable( entry.uncompressedSize, entry.compressedSize, chunkSize, numChunks, offsets.data(), &verr ) )
			{
				err = std::string( "invalid SMF LZ4 chunk table for '" ) + entry.canonPath + "': " + ( verr ? verr : "unknown" );
				return false;
			}
			out.resize( static_cast<size_t>( entry.uncompressedSize ) );
			alignas( 64 ) uint8_t compBuf[SMF_LZ4_CHUNK_BYTES];
			for( uint32_t k = 0; k < numChunks; ++k )
			{
				const uint32_t rawLen = ( k + 1u < numChunks )
					? SMF_LZ4_CHUNK_BYTES
					: static_cast<uint32_t>( entry.uncompressedSize - static_cast<uint64_t>( k ) * SMF_LZ4_CHUNK_BYTES );
				const uint32_t cLen = offsets[k + 1u] - offsets[k];
				uint8_t* dst = out.data() + static_cast<size_t>( k ) * SMF_LZ4_CHUNK_BYTES;
				if( cLen == rawLen )
				{
					if( !reader.ReadAt( entry.rawOffset + offsets[k], dst, rawLen, err ) )
					{
						return false;
					}
				}
				else
				{
					if( !reader.ReadAt( entry.rawOffset + offsets[k], compBuf, cLen, err ) )
					{
						return false;
					}
					const int dec = LZ4_decompress_safe(
						reinterpret_cast<const char*>( compBuf ),
						reinterpret_cast<char*>( dst ),
						static_cast<int>( cLen ),
						static_cast<int>( rawLen ) );
					if( dec != static_cast<int>( rawLen ) )
					{
						err = "LZ4_decompress_safe failed for '" + entry.canonPath + "'";
						return false;
					}
				}
			}
		}
		else
		{
			err = "unsupported SMF compression codec for '" + entry.canonPath + "'";
			return false;
		}
		if( entry.hasExpectedCrc32 )
		{
			const uint32_t actualCrc = UbcCRC32( out.data(), out.size() );
			if( actualCrc != entry.expectedCrc32 )
			{
				err = "SMF uncompressed CRC32 mismatch for '" + entry.canonPath + "'";
				return false;
			}
		}
		return true;
	}

	err = "unknown SourceKind";
	return false;
}

bool StreamSourceEntry(
	const SourceEntry& entry,
	const std::function<bool( const uint8_t*, size_t, std::string& )>& sink,
	std::string& err )
{
	if( entry.uncompressedSize > SMF_MAX_STORE_ENTRY_BYTES )
	{
		err = "entry '" + entry.canonPath + "' exceeds SMF_MAX_STORE_ENTRY_BYTES";
		return false;
	}
	if( entry.uncompressedSize == 0ULL )
	{
		return true;
	}
	if( entry.kind == SourceKind::MemoryBuffer )
	{
		return sink( entry.memData.data(), entry.memData.size(), err );
	}

	OSFileReader reader;
	if( !reader.Open( entry.containerOSPath, err ) )
	{
		return false;
	}

	alignas( 64 ) uint8_t buf[SMF_LZ4_CHUNK_BYTES];

	if( entry.kind == SourceKind::LooseFile || entry.kind == SourceKind::ResourceEntry ||
		( entry.kind == SourceKind::SmfEntry && entry.smfCompression == SMF_COMP_NONE ) )
	{
		const uint64_t baseOff = ( entry.kind == SourceKind::LooseFile ) ? 0ULL : entry.rawOffset;
		uint64_t pos = baseOff;
		uint64_t rem = entry.uncompressedSize;
		uint32_t crc = UbcCRC32_Init();
		while( rem > 0ULL )
		{
			const size_t chunk = static_cast<size_t>( std::min<uint64_t>( rem, sizeof( buf ) ) );
			if( !reader.ReadAt( pos, buf, chunk, err ) )
			{
				return false;
			}
			if( entry.hasExpectedCrc32 )
			{
				crc = UbcCRC32_Update( crc, buf, chunk );
			}
			if( !sink( buf, chunk, err ) )
			{
				return false;
			}
			pos += static_cast<uint64_t>( chunk );
			rem -= static_cast<uint64_t>( chunk );
		}
		if( entry.hasExpectedCrc32 && UbcCRC32_Finish( crc ) != entry.expectedCrc32 )
		{
			err = "CRC32 mismatch streaming '" + entry.canonPath + "'";
			return false;
		}
		return true;
	}

	if( entry.kind == SourceKind::SmfEntry && entry.smfCompression == SMF_COMP_LZ4_CHUNKED )
	{
		if( entry.compressedSize < 17ULL || entry.uncompressedSize > SMF_MAX_COMPRESSED_ENTRY_BYTES )
		{
			err = "invalid SMF LZ4_CHUNKED sizes for '" + entry.canonPath + "'";
			return false;
		}
		uint8_t chHdr[8];
		if( !reader.ReadAt( entry.rawOffset, chHdr, sizeof( chHdr ), err ) )
		{
			return false;
		}
		const uint32_t chunkSize      = ReadLE32( chHdr );
		const uint32_t numChunks      = ReadLE32( chHdr + 4 );
		const uint32_t expectedChunks = static_cast<uint32_t>( ( entry.uncompressedSize + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES );
		if( chunkSize != SMF_LZ4_CHUNK_BYTES || numChunks != expectedChunks )
		{
			err = "invalid SMF LZ4 chunk header for '" + entry.canonPath + "'";
			return false;
		}
		std::vector<uint32_t> offsets( static_cast<size_t>( numChunks ) + 1u );
		if( !reader.ReadAt( entry.rawOffset + 8ULL, offsets.data(), offsets.size() * sizeof( uint32_t ), err ) )
		{
			return false;
		}
		const char* verr = nullptr;
		if( !SmfValidateLz4ChunkTable( entry.uncompressedSize, entry.compressedSize, chunkSize, numChunks, offsets.data(), &verr ) )
		{
			err = std::string( "invalid SMF LZ4 chunk table for '" ) + entry.canonPath + "': " + ( verr ? verr : "unknown" );
			return false;
		}
		alignas( 64 ) uint8_t decBuf[SMF_LZ4_CHUNK_BYTES];
		uint32_t crc = UbcCRC32_Init();
		for( uint32_t k = 0; k < numChunks; ++k )
		{
			const uint32_t rawLen = ( k + 1u < numChunks )
				? SMF_LZ4_CHUNK_BYTES
				: static_cast<uint32_t>( entry.uncompressedSize - static_cast<uint64_t>( k ) * SMF_LZ4_CHUNK_BYTES );
			const uint32_t cLen = offsets[k + 1u] - offsets[k];
			if( !reader.ReadAt( entry.rawOffset + static_cast<uint64_t>( offsets[k] ), buf, cLen, err ) )
			{
				return false;
			}
			const uint8_t* outPtr = buf;
			if( cLen < rawLen )
			{
				const int dec = LZ4_decompress_safe(
					reinterpret_cast<const char*>( buf ),
					reinterpret_cast<char*>( decBuf ),
					static_cast<int>( cLen ),
					static_cast<int>( rawLen ) );
				if( dec != static_cast<int>( rawLen ) )
				{
					err = "LZ4_decompress_safe failed for '" + entry.canonPath + "'";
					return false;
				}
				outPtr = decBuf;
			}
			if( entry.hasExpectedCrc32 )
			{
				crc = UbcCRC32_Update( crc, outPtr, rawLen );
			}
			if( !sink( outPtr, rawLen, err ) )
			{
				return false;
			}
		}
		if( entry.hasExpectedCrc32 && UbcCRC32_Finish( crc ) != entry.expectedCrc32 )
		{
			err = "SMF uncompressed CRC32 mismatch for '" + entry.canonPath + "'";
			return false;
		}
		return true;
	}

	if( entry.kind == SourceKind::ZipEntry )
	{
		uint8_t lfh[30];
		if( !reader.ReadAt( entry.rawOffset, lfh, sizeof( lfh ), err ) )
		{
			return false;
		}
		if( ReadLE32( lfh ) != 0x04034B50u )
		{
			err = "corrupt ZIP local file header for '" + entry.canonPath + "'";
			return false;
		}
		const uint16_t nameLen  = ReadLE16( lfh + 26 );
		const uint16_t extraLen = ReadLE16( lfh + 28 );
		const uint64_t dataOff  = entry.rawOffset + 30ULL + static_cast<uint64_t>( nameLen ) + static_cast<uint64_t>( extraLen );
		if( dataOff > reader.Length() || entry.compressedSize > reader.Length() - dataOff )
		{
			err = "ZIP payload out of bounds for '" + entry.canonPath + "'";
			return false;
		}

		uint32_t crc = UbcCRC32_Init();
		if( entry.zipMethod == 0u )
		{
			if( entry.compressedSize != entry.uncompressedSize )
			{
				err = "ZIP STORE size mismatch for '" + entry.canonPath + "'";
				return false;
			}
			uint64_t pos = dataOff;
			uint64_t rem = entry.uncompressedSize;
			while( rem > 0ULL )
			{
				const size_t chunk = static_cast<size_t>( std::min<uint64_t>( rem, sizeof( buf ) ) );
				if( !reader.ReadAt( pos, buf, chunk, err ) )
				{
					return false;
				}
				if( entry.hasExpectedCrc32 )
				{
					crc = UbcCRC32_Update( crc, buf, chunk );
				}
				if( !sink( buf, chunk, err ) )
				{
					return false;
				}
				pos += static_cast<uint64_t>( chunk );
				rem -= static_cast<uint64_t>( chunk );
			}
		}
		else if( entry.zipMethod == 8u )
		{
			z_stream zs{};
			if( inflateInit2( &zs, -MAX_WBITS ) != Z_OK )
			{
				err = "zlib inflateInit2 failed for '" + entry.canonPath + "'";
				return false;
			}
			alignas( 64 ) uint8_t outBuf[SMF_LZ4_CHUNK_BYTES];
			uint64_t inRem = entry.compressedSize;
			uint64_t inPos = dataOff;
			uint64_t totalOut = 0;
			int zret = Z_OK;
			bool sinkOk = true;

			while( zret == Z_OK )
			{
				if( zs.avail_in == 0 && inRem > 0ULL )
				{
					const size_t want = static_cast<size_t>( std::min<uint64_t>( inRem, sizeof( buf ) ) );
					if( !reader.ReadAt( inPos, buf, want, err ) )
					{
						inflateEnd( &zs );
						return false;
					}
					zs.next_in  = buf;
					zs.avail_in = static_cast<uInt>( want );
					inPos += static_cast<uint64_t>( want );
					inRem -= static_cast<uint64_t>( want );
				}
				zs.next_out  = outBuf;
				zs.avail_out = static_cast<uInt>( sizeof( outBuf ) );
				zret = inflate( &zs, Z_NO_FLUSH );
				const size_t produced = sizeof( outBuf ) - static_cast<size_t>( zs.avail_out );
				if( produced > 0 )
				{
					totalOut += static_cast<uint64_t>( produced );
					if( totalOut > entry.uncompressedSize )
					{
						inflateEnd( &zs );
						err = "zlib inflate exceeded declared uncompressedSize for '" + entry.canonPath + "'";
						return false;
					}
					if( entry.hasExpectedCrc32 )
					{
						crc = UbcCRC32_Update( crc, outBuf, produced );
					}
					if( !sink( outBuf, produced, err ) )
					{
						sinkOk = false;
						break;
					}
				}
				if( zret == Z_BUF_ERROR && inRem == 0ULL && produced == 0 )
				{
					break;
				}
			}
			inflateEnd( &zs );
			if( !sinkOk )
			{
				return false;
			}
			if( zret != Z_STREAM_END || totalOut != entry.uncompressedSize )
			{
				err = "zlib inflate failed for '" + entry.canonPath + "'";
				return false;
			}
		}
		else
		{
			err = "unsupported ZIP compression method for '" + entry.canonPath + "'";
			return false;
		}
		if( entry.hasExpectedCrc32 && UbcCRC32_Finish( crc ) != entry.expectedCrc32 )
		{
			err = "ZIP CRC32 mismatch for '" + entry.canonPath + "'";
			return false;
		}
		return true;
	}

	err = "unsupported SourceKind";
	return false;
}

bool ReadResourceEntryOrder( const std::string& osPath, std::vector<std::string>& outOrder, std::string& err )
{
	outOrder.clear();
	IngestResult tmp;
	if( !IngestResourceFile( osPath, tmp, err ) )
	{
		return false;
	}
	outOrder = std::move( tmp.inputOrder );
	return true;
}

/*
===============================================================================
	Legacy .resources (0xD000000D BE) Ingestor
===============================================================================
*/

bool IngestResourceFile( const std::string& osPath, IngestResult& acc, std::string& err )
{
	OSFileReader reader;
	if( !reader.Open( osPath, err ) )
	{
		return false;
	}
	const uint64_t fileLen = reader.Length();
	if( fileLen < 12ULL )
	{
		err = "truncated .resources header: " + osPath;
		return false;
	}

	uint8_t hdr[12];
	if( !reader.ReadAt( 0, hdr, sizeof( hdr ), err ) )
	{
		return false;
	}

	const uint32_t magic       = ReadBE32( hdr );
	const int32_t  tableOffset = static_cast<int32_t>( ReadBE32( hdr + 4 ) );
	const int32_t  tableLength = static_cast<int32_t>( ReadBE32( hdr + 8 ) );

	if( magic != kResourceFileMagic )
	{
		err = "invalid .resources magic in '" + osPath + "'";
		return false;
	}
	constexpr int32_t kMaxTableLen = 128 * 1024 * 1024;
	if( tableOffset < 12 || tableLength < 4 || tableLength > kMaxTableLen )
	{
		err = "invalid .resources table bounds in '" + osPath + "'";
		return false;
	}
	if( static_cast<uint64_t>( tableOffset ) + static_cast<uint64_t>( tableLength ) > fileLen )
	{
		err = ".resources table extends past EOF in '" + osPath + "'";
		return false;
	}

	std::vector<uint8_t> table( static_cast<size_t>( tableLength ) );
	if( !reader.ReadAt( static_cast<uint64_t>( tableOffset ), table.data(), table.size(), err ) )
	{
		return false;
	}

	const int32_t numEntries = static_cast<int32_t>( ReadBE32( table.data() ) );
	if( numEntries < 0 || numEntries > static_cast<int32_t>( SMF_MAX_ENTRIES ) )
	{
		err = "invalid .resources numEntries in '" + osPath + "'";
		return false;
	}
	if( static_cast<uint64_t>( numEntries ) * 12ULL > static_cast<uint64_t>( tableLength ) - 4ULL )
	{
		err = ".resources numEntries exceeds table size in '" + osPath + "'";
		return false;
	}

	size_t pos = 4;
	char normBuf[SMF_MAX_PATH_LEN + 1u];

	for( int32_t i = 0; i < numEntries; ++i )
	{
		if( pos + 4 > table.size() )
		{
			err = "truncated .resources entry name length in '" + osPath + "'";
			return false;
		}
		// idFile::ReadString uses Little-Endian int32 length prefix (File.cpp:711)!
		const int32_t nameLen = static_cast<int32_t>( ReadLE32( table.data() + pos ) );
		pos += 4;
		if( nameLen <= 0 || nameLen > static_cast<int32_t>( SMF_MAX_PATH_LEN ) )
		{
			err = "invalid .resources entry nameLen in '" + osPath + "'";
			return false;
		}
		if( pos + static_cast<size_t>( nameLen ) + 8 > table.size() )
		{
			err = "truncated .resources entry in '" + osPath + "'";
			return false;
		}

		const char* rawName = reinterpret_cast<const char*>( table.data() + pos );
		pos += static_cast<size_t>( nameLen );

		const int32_t entryOffset = static_cast<int32_t>( ReadBE32( table.data() + pos ) );
		const int32_t entryLength = static_cast<int32_t>( ReadBE32( table.data() + pos + 4 ) );
		pos += 8;

		if( entryOffset < 0 || entryLength < 0 ||
			static_cast<uint64_t>( entryOffset ) > fileLen ||
			static_cast<uint64_t>( entryLength ) > fileLen - static_cast<uint64_t>( entryOffset ) )
		{
			err = ".resources entry extent out of bounds in '" + osPath + "'";
			return false;
		}

		uint16_t normLen = 0;
		if( !SmfNormalizePath( rawName, static_cast<size_t>( nameLen ), normBuf, sizeof( normBuf ), &normLen ) )
		{
			err = "invalid path in .resources '" + osPath + "'";
			return false;
		}

		SourceEntry entry;
		entry.canonPath        = std::string( normBuf, normLen );
		entry.kind             = SourceKind::ResourceEntry;
		entry.containerOSPath  = osPath;
		entry.rawOffset        = static_cast<uint64_t>( entryOffset );
		entry.compressedSize   = static_cast<uint64_t>( entryLength );
		entry.uncompressedSize = static_cast<uint64_t>( entryLength );
		entry.timestamp        = 0;

		// Retail quirk: duplicate entries within a .resources pack resolve last-wins.
		RecordEntry( acc, std::move( entry ) );
	}

	acc.editionFlags |= SMF_FLAG_RESOURCE_BUILD;
	return true;
}

/*
===============================================================================
	Legacy .pk4 (ZIP) Ingestor
===============================================================================
*/

bool IngestZipFile( const std::string& osPath, IngestResult& acc, std::string& err, bool* outSkippedBinaryConf )
{
	if( outSkippedBinaryConf != nullptr )
	{
		*outSkippedBinaryConf = false;
	}

	OSFileReader reader;
	if( !reader.Open( osPath, err ) )
	{
		return false;
	}
	const uint64_t fileLen = reader.Length();
	if( fileLen < 22ULL )
	{
		err = "file too small to be a ZIP/.pk4 archive: " + osPath;
		return false;
	}

	// Locate End-of-Central-Directory (0x06054b50) within last 65557 bytes
	const size_t tailSize = static_cast<size_t>( std::min<uint64_t>( fileLen, 65557ULL ) );
	const uint64_t tailStart = fileLen - static_cast<uint64_t>( tailSize );
	std::vector<uint8_t> tail( tailSize );
	if( !reader.ReadAt( tailStart, tail.data(), tail.size(), err ) )
	{
		return false;
	}

	size_t eocdRel = std::string::npos;
	for( size_t i = tailSize - 22; ; --i )
	{
		if( ReadLE32( tail.data() + i ) == 0x06054B50u )
		{
			const uint16_t commentLen = ReadLE16( tail.data() + i + 20 );
			if( i + 22 + commentLen == tailSize )
			{
				eocdRel = i;
				break;
			}
		}
		if( i == 0 )
		{
			break;
		}
	}
	if( eocdRel == std::string::npos )
	{
		err = "cannot find ZIP End-of-Central-Directory in '" + osPath + "'";
		return false;
	}

	const uint64_t eocdAbs = tailStart + static_cast<uint64_t>( eocdRel );
	uint64_t totalEntries  = ReadLE16( tail.data() + eocdRel + 10 );
	uint64_t cdSize        = ReadLE32( tail.data() + eocdRel + 12 );
	uint64_t cdOffset      = ReadLE32( tail.data() + eocdRel + 16 );

	// Support ZIP64 EOCD Locator (0x07064b50) & ZIP64 EOCD (0x06064b50)
	if( totalEntries == 0xFFFFu || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu )
	{
		if( eocdAbs < 20ULL )
		{
			err = "corrupt ZIP64 locator offset in '" + osPath + "'";
			return false;
		}
		uint8_t loc[20];
		if( !reader.ReadAt( eocdAbs - 20ULL, loc, sizeof( loc ), err ) )
		{
			return false;
		}
		if( ReadLE32( loc ) != 0x07064B50u )
		{
			err = "missing ZIP64 EOCD locator in '" + osPath + "'";
			return false;
		}
		const uint64_t z64Off = ReadLE64( loc + 8 );
		if( z64Off > fileLen || 56ULL > fileLen - z64Off )
		{
			err = "ZIP64 EOCD out of bounds in '" + osPath + "'";
			return false;
		}
		uint8_t z64[56];
		if( !reader.ReadAt( z64Off, z64, sizeof( z64 ), err ) )
		{
			return false;
		}
		if( ReadLE32( z64 ) != 0x06064B50u )
		{
			err = "corrupt ZIP64 EOCD signature in '" + osPath + "'";
			return false;
		}
		totalEntries = ReadLE64( z64 + 32 );
		cdSize       = ReadLE64( z64 + 40 );
		cdOffset     = ReadLE64( z64 + 48 );
	}

	if( totalEntries > SMF_MAX_ENTRIES || cdSize > SMF_MAX_INDEX_BYTES ||
		cdOffset > fileLen || cdSize > fileLen - cdOffset )
	{
		err = "ZIP Central Directory bounds invalid in '" + osPath + "'";
		return false;
	}

	std::vector<uint8_t> cd( static_cast<size_t>( cdSize ) );
	if( cdSize > 0 && !reader.ReadAt( cdOffset, cd.data(), cd.size(), err ) )
	{
		return false;
	}

	// Pre-scan Central Directory for binary.conf (File_Zip.cpp:131-145) before rejecting
	// unsupported methods or invalid entry paths inside skipped binary-mod .pk4 archives.
	{
		size_t scanPos = 0;
		for( uint64_t i = 0; i < totalEntries; ++i )
		{
			if( scanPos + 46 > cd.size() )
			{
				err = "truncated ZIP Central Directory header in '" + osPath + "'";
				return false;
			}
			const uint8_t* rec = cd.data() + scanPos;
			if( ReadLE32( rec ) != 0x02014B50u )
			{
				err = "corrupt ZIP Central Directory signature in '" + osPath + "'";
				return false;
			}
			const uint16_t nameLen    = ReadLE16( rec + 28 );
			const uint16_t extraLen   = ReadLE16( rec + 30 );
			const uint16_t commentLen = ReadLE16( rec + 32 );
			const size_t recTotal = 46u + static_cast<size_t>( nameLen ) + static_cast<size_t>( extraLen ) + static_cast<size_t>( commentLen );
			if( scanPos + recTotal > cd.size() )
			{
				err = "truncated ZIP Central Directory variable fields in '" + osPath + "'";
				return false;
			}
			const char* rawName = reinterpret_cast<const char*>( rec + 46 );
			scanPos += recTotal;
			if( nameLen == 11u )
			{
				char tmpName[12];
				for( size_t c = 0; c < 11u; ++c )
				{
					tmpName[c] = static_cast<char>( SmfCanonChar( static_cast<uint8_t>( rawName[c] ) ) );
				}
				tmpName[11] = '\0';
				if( std::memcmp( tmpName, "binary.conf", 11 ) == 0 )
				{
					acc.skippedBinaryPaks++;
					if( outSkippedBinaryConf != nullptr )
					{
						*outSkippedBinaryConf = true;
					}
					return true;
				}
			}
		}
	}

	std::vector<SourceEntry> pending;
	pending.reserve( static_cast<size_t>( totalEntries ) );
	std::vector<uint32_t> headerLongs;
	headerLongs.reserve( static_cast<size_t>( totalEntries ) );

	size_t pos = 0;
	char normBuf[SMF_MAX_PATH_LEN + 1u];

	for( uint64_t i = 0; i < totalEntries; ++i )
	{
		const uint8_t* rec = cd.data() + pos;
		const uint16_t method       = ReadLE16( rec + 10 );
		const uint16_t dosTime      = ReadLE16( rec + 12 );
		const uint16_t dosDate      = ReadLE16( rec + 14 );
		const uint32_t crc32        = ReadLE32( rec + 16 );
		uint64_t       compSize     = ReadLE32( rec + 20 );
		uint64_t       uncompSize   = ReadLE32( rec + 24 );
		const uint16_t nameLen      = ReadLE16( rec + 28 );
		const uint16_t extraLen     = ReadLE16( rec + 30 );
		const uint16_t commentLen   = ReadLE16( rec + 32 );
		uint64_t       localHdrOff  = ReadLE32( rec + 42 );

		const size_t recTotal = 46u + static_cast<size_t>( nameLen ) + static_cast<size_t>( extraLen ) + static_cast<size_t>( commentLen );
		const char*    rawName = reinterpret_cast<const char*>( rec + 46 );
		const uint8_t* extra   = rec + 46 + nameLen;
		pos += recTotal;

		const bool needZ64Uncomp = ( uncompSize == 0xFFFFFFFFULL );
		const bool needZ64Comp   = ( compSize == 0xFFFFFFFFULL );
		const bool needZ64Off    = ( localHdrOff == 0xFFFFFFFFULL );
		if( needZ64Uncomp || needZ64Comp || needZ64Off )
		{
			ParseZip64Extra( extra, extraLen, needZ64Uncomp, needZ64Comp, needZ64Off, uncompSize, compSize, localHdrOff );
		}

		// File_Zip.cpp:97-100: record CRC32 of every non-empty entry in Central Directory order for MD4
		if( uncompSize > 0ULL )
		{
			headerLongs.push_back( crc32 );
		}

		// Skip ZIP directory entries (trailing '/' or '\\')
		if( nameLen == 0u || rawName[nameLen - 1u] == '/' || rawName[nameLen - 1u] == '\\' )
		{
			continue;
		}

		uint16_t normLen = 0;
		if( !SmfNormalizePath( rawName, nameLen, normBuf, sizeof( normBuf ), &normLen ) )
		{
			const std::string badName( rawName, std::min<size_t>( nameLen, 128u ) );
			err = "invalid path '" + badName + "' in ZIP/.pk4 '" + osPath + "'";
			return false;
		}
		std::string canonPath( normBuf, normLen );

		if( method != 0u && method != 8u )
		{
			err = "unsupported ZIP compression method " + std::to_string( method ) + " for '" + canonPath + "' in '" + osPath + "'";
			return false;
		}
		if( uncompSize > SMF_MAX_STORE_ENTRY_BYTES || compSize > SMF_MAX_STORE_ENTRY_BYTES )
		{
			err = "ZIP entry size exceeds SMF_MAX_STORE_ENTRY_BYTES for '" + canonPath + "' in '" + osPath + "'";
			return false;
		}
		if( localHdrOff > fileLen || 30ULL > fileLen - localHdrOff )
		{
			err = "ZIP local header offset out of bounds for '" + canonPath + "' in '" + osPath + "'";
			return false;
		}

		SourceEntry entry;
		entry.canonPath        = std::move( canonPath );
		entry.kind             = SourceKind::ZipEntry;
		entry.containerOSPath  = osPath;
		entry.rawOffset        = localHdrOff;
		entry.compressedSize   = compSize;
		entry.uncompressedSize = uncompSize;
		entry.expectedCrc32    = crc32;
		entry.hasExpectedCrc32 = true;
		entry.zipMethod        = method;
		entry.timestamp        = ParseZipTimestamp( extra, extraLen, dosDate, dosTime );

		pending.push_back( std::move( entry ) );
	}

	// File_Zip.cpp:176-177 & FileSystem.cpp:1620: detect Doom 3 2004 pak000.pk4
	if( !headerLongs.empty() )
	{
		const uint32_t checksum = Md4BlockChecksum( headerLongs.data(), headerLongs.size() * sizeof( uint32_t ) );
		if( checksum == kDoom3Pak0Checksum )
		{
			acc.editionFlags |= SMF_FLAG_EDITION_D3_2004;
		}
	}

	for( SourceEntry& e : pending )
	{
		RecordEntry( acc, std::move( e ) );
	}

	return true;
}

/*
===============================================================================
	SMF1 Archive Ingestor
===============================================================================
*/

bool IngestSmfFile( const std::string& osPath, IngestResult& acc, std::string& err )
{
	OSFileReader reader;
	if( !reader.Open( osPath, err ) )
	{
		return false;
	}
	if( reader.Length() < sizeof( smfHeader_t ) )
	{
		err = "truncated SMF header in '" + osPath + "'";
		return false;
	}

	smfHeader_t hdr{};
	if( !reader.ReadAt( 0, &hdr, sizeof( hdr ), err ) )
	{
		return false;
	}

	const char* verr = nullptr;
	if( !SmfValidateHeader( hdr, reader.Length(), &verr ) )
	{
		err = std::string( "invalid SMF header in '" ) + osPath + "': " + ( verr ? verr : "unknown" );
		return false;
	}

	AlignedBuffer slab;
	if( hdr.indexBytes > 0ULL )
	{
		if( !slab.Allocate( static_cast<size_t>( hdr.indexBytes ), 64 ) )
		{
			err = "failed to allocate SMF index slab";
			return false;
		}
		if( !reader.ReadAt( hdr.indexOffset, slab.Data(), slab.Size(), err ) )
		{
			return false;
		}
	}

	if( !SmfValidateIndex( hdr, slab.Data(), slab.Size(), &verr, false ) )
	{
		err = std::string( "invalid SMF index in '" ) + osPath + "': " + ( verr ? verr : "unknown" );
		return false;
	}

	acc.editionFlags |= static_cast<uint16_t>( hdr.packFlags & ( SMF_FLAG_EDITION_D3_2004 | SMF_FLAG_RESOURCE_BUILD | SMF_FLAG_EDITION_D3_2019 ) );

	if( hdr.entryCount > 0u )
	{
		smfIndexLayout_t layout{};
		SmfComputeIndexLayout( hdr.entryCount, hdr.stringPoolBytes, layout );
		const smfEntry_t* entries    = reinterpret_cast<const smfEntry_t*>( slab.Data() );
		const char*       stringPool = reinterpret_cast<const char*>( slab.Data() + layout.stringPoolRelOffset );

		for( uint32_t i = 0; i < hdr.entryCount; ++i )
		{
			const smfEntry_t& se = entries[i];
			SourceEntry entry;
			entry.canonPath        = std::string( stringPool + se.nameOffset, se.nameLen );
			entry.kind             = SourceKind::SmfEntry;
			entry.containerOSPath  = osPath;
			entry.rawOffset        = se.dataOffset;
			entry.compressedSize   = se.storedSize;
			entry.uncompressedSize = se.uncompressedSize;
			entry.expectedCrc32    = se.uncompressedCRC32;
			entry.hasExpectedCrc32 = true;
			entry.smfCompression   = se.compression;
			entry.timestamp        = se.timestamp;

			RecordEntry( acc, std::move( entry ) );
		}
	}

	return true;
}

/*
===============================================================================
	Loose Directory & Full VFS Directory Ingestors
===============================================================================
*/

bool IngestLooseDirectory( const std::string& dirPath, const LooseFilterOptions& filter, IngestResult& acc, std::string& err )
{
	std::vector<DiscoveredFile> files;
	if( !ListDirRecursive( dirPath, files, err ) )
	{
		return false;
	}

	char normBuf[SMF_MAX_PATH_LEN + 1u];
	for( const DiscoveredFile& df : files )
	{
		uint16_t normLen = 0;
		if( !SmfNormalizePath( df.relPath.data(), df.relPath.size(), normBuf, sizeof( normBuf ), &normLen ) )
		{
			std::fprintf( stderr, "smfpack warning: skipping loose file with un-normalizable path '%s'\n", df.relPath.c_str() );
			continue;
		}
		std::string canonPath( normBuf, normLen );
		const std::string ext = FileExtensionLower( canonPath );

		if( filter.excludeContainers && IsContainerExtension( ext ) )
		{
			continue;
		}
		if( filter.excludeGenerated && StartsWithCI( canonPath, "generated/" ) )
		{
			continue;
		}
		if( filter.excludeRuntimeMutable && IsExcludedRuntimeOrAuthoringPath( canonPath ) )
		{
			continue;
		}

		SourceEntry entry;
		entry.canonPath        = std::move( canonPath );
		entry.kind             = SourceKind::LooseFile;
		entry.containerOSPath  = df.osPath;
		entry.uncompressedSize = df.size;
		entry.compressedSize   = df.size;
		entry.timestamp        = ( df.mtimeUtc > 0 ) ? df.mtimeUtc : 0;

		RecordEntry( acc, std::move( entry ) );
	}
	return true;
}

bool IngestSmfDirectory( const std::string& dirPath, IngestResult& acc, std::string& err )
{
	std::vector<std::string> rootSmfs;
	ListDirShallowBySuffix( dirPath, ".smf", rootSmfs );
	for( const std::string& name : rootSmfs )
	{
		if( !IngestSmfFile( JoinPath( dirPath, name ), acc, err ) )
		{
			return false;
		}
	}

	const std::string mapsDir = JoinPath( dirPath, "maps" );
	std::vector<std::string> mapSmfs;
	ListDirShallowBySuffix( mapsDir, ".smf", mapSmfs );
	for( const std::string& name : mapSmfs )
	{
		if( !IngestSmfFile( JoinPath( mapsDir, name ), acc, err ) )
		{
			return false;
		}
	}
	return true;
}

bool IngestVfsDirectory(
	const std::string& dirPath,
	int priority,
	const LooseFilterOptions& looseFilter,
	IngestResult& acc,
	std::string& err,
	bool packsOnly )
{
	auto ingestPacks = [&]() -> bool
	{
		// 1. .resources in <dir> then <dir>/maps (lowest pack tier)
		std::vector<std::string> rootRes;
		ListDirShallowBySuffix( dirPath, ".resources", rootRes );
		for( const std::string& name : rootRes )
		{
			if( !IngestResourceFile( JoinPath( dirPath, name ), acc, err ) )
			{
				return false;
			}
		}
		const std::string mapsDir = JoinPath( dirPath, "maps" );
		std::vector<std::string> mapRes;
		ListDirShallowBySuffix( mapsDir, ".resources", mapRes );
		for( const std::string& name : mapRes )
		{
			if( !IngestResourceFile( JoinPath( mapsDir, name ), acc, err ) )
			{
				return false;
			}
		}

		// 2. .smf in <dir> then <dir>/maps (middle pack tier)
		if( !IngestSmfDirectory( dirPath, acc, err ) )
		{
			return false;
		}

		// 3. .pk4 in <dir> ONLY (highest pack tier; matches FileSystem.cpp:1595)
		std::vector<std::string> rootPk4;
		ListDirShallowBySuffix( dirPath, ".pk4", rootPk4 );
		for( const std::string& name : rootPk4 )
		{
			if( !IngestZipFile( JoinPath( dirPath, name ), acc, err ) )
			{
				return false;
			}
		}
		return true;
	};

	if( packsOnly )
	{
		if( !ingestPacks() )
		{
			return false;
		}
	}
	else if( priority == 1 )
	{
		// Packs override loose (.pk4 > .smf > .resources > loose)
		if( !IngestLooseDirectory( dirPath, looseFilter, acc, err ) )
		{
			return false;
		}
		if( !ingestPacks() )
		{
			return false;
		}
	}
	else
	{
		// Loose overrides packs (loose > .pk4 > .smf > .resources)
		if( !ingestPacks() )
		{
			return false;
		}
		if( !IngestLooseDirectory( dirPath, looseFilter, acc, err ) )
		{
			return false;
		}
	}

	DetectEditionHints( acc );
	return true;
}

void DetectEditionHints( IngestResult& acc )
{
	if( acc.entries.find( "generated/images/ui/assets/guicursor_hand_xbone_a#__0200.bimage" ) != acc.entries.end() )
	{
		acc.editionFlags |= SMF_FLAG_EDITION_D3_2019;
	}
}

} // namespace smfpack
