/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

SMF1 archive reader, ReadEntryHeader probe, --strict verifier, unpacker,
inspector, and diff engine for standalone smfpack.

===========================================================================
*/

#include "SmfVerify.h"

#include "lz4.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <numeric>

namespace smfpack
{

namespace
{

bool CheckZeroRange( const OSFileReader& file, uint64_t start, uint64_t end, const char* label, std::string& err )
{
	if( end <= start )
	{
		return true;
	}
	uint8_t buf[65536];
	uint64_t pos = start;
	while( pos < end )
	{
		const size_t chunk = static_cast<size_t>( std::min<uint64_t>( end - pos, sizeof( buf ) ) );
		if( !file.ReadAt( pos, buf, chunk, err ) )
		{
			return false;
		}
		for( size_t i = 0; i < chunk; ++i )
		{
			if( buf[i] != 0u )
			{
				err = std::string( "non-zero pad byte (0x" ) +
				      std::to_string( static_cast<unsigned>( buf[i] ) ) +
				      ") in " + label + " at file offset " + std::to_string( pos + i );
				return false;
			}
		}
		pos += static_cast<uint64_t>( chunk );
	}
	return true;
}

std::string JsonEscape( const std::string& s )
{
	std::string out;
	out.reserve( s.size() + 8 );
	for( char c : s )
	{
		switch( c )
		{
			case '"':  out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:   out.push_back( c ); break;
		}
	}
	return out;
}

std::string FormatPackFlags( uint16_t flags )
{
	std::string out;
	auto add = [&]( const char* name )
	{
		if( !out.empty() ) out += "|";
		out += name;
	};
	if( ( flags & SMF_FLAG_INDEX_FRONT ) != 0u )     add( "INDEX_FRONT" );
	if( ( flags & SMF_FLAG_ORDERED_LAYOUT ) != 0u )  add( "ORDERED_LAYOUT" );
	if( ( flags & SMF_FLAG_HAS_TIMESTAMPS ) != 0u )  add( "HAS_TIMESTAMPS" );
	if( ( flags & SMF_FLAG_EDITION_D3_2004 ) != 0u ) add( "EDITION_D3_2004" );
	if( ( flags & SMF_FLAG_RESOURCE_BUILD ) != 0u )  add( "RESOURCE_BUILD" );
	if( ( flags & SMF_FLAG_EDITION_D3_2019 ) != 0u ) add( "EDITION_D3_2019" );
	if( out.empty() ) out = "NONE";
	return out;
}

bool LoadDiffSpec( const std::string& spec, const DiffOptions& opts, IngestResult& out, bool& isSingleSmf, std::string& err )
{
	isSingleSmf = false;
	if( StartsWithCI( spec, "vfs:" ) )
	{
		const std::string dir = spec.substr( 4 );
		LooseFilterOptions lf{};
		lf.excludeContainers     = true;
		lf.excludeGenerated      = false;
		lf.excludeRuntimeMutable = !opts.includeRuntimeMutable;
		return IngestVfsDirectory( dir, opts.vfsPriority, lf, out, err );
	}
	if( StartsWithCI( spec, "smf:" ) )
	{
		const std::string dir = spec.substr( 4 );
		return IngestSmfDirectory( dir, out, err );
	}
	isSingleSmf = true;
	return IngestSmfFile( spec, out, err );
}

} // namespace

/*
===============================================================================
	SmfArchive
===============================================================================
*/

bool SmfArchive::Open( const std::string& path, bool strictIndexPad, std::string& err )
{
	Close();
	if( !file_.Open( path, err ) )
	{
		return false;
	}
	if( file_.Length() < sizeof( smfHeader_t ) )
	{
		err = "file smaller than 64-byte SMF1 header";
		Close();
		return false;
	}
	if( !file_.ReadAt( 0, &header_, sizeof( header_ ), err ) )
	{
		Close();
		return false;
	}

	const char* verr = nullptr;
	if( !SmfValidateHeader( header_, file_.Length(), &verr ) )
	{
		err = verr ? verr : "invalid SMF1 header";
		Close();
		return false;
	}

	if( !SmfComputeIndexLayout( header_.entryCount, header_.stringPoolBytes, layout_ ) )
	{
		err = "invalid SMF1 index layout";
		Close();
		return false;
	}

	if( header_.indexBytes > 0ULL )
	{
		if( !indexSlab_.Allocate( static_cast<size_t>( header_.indexBytes ), 64 ) )
		{
			err = "failed to allocate 64-byte aligned SMF index slab";
			Close();
			return false;
		}
		if( !file_.ReadAt( header_.indexOffset, indexSlab_.Data(), indexSlab_.Size(), err ) )
		{
			Close();
			return false;
		}
	}

	if( !SmfValidateIndex( header_, indexSlab_.Data(), indexSlab_.Size(), &verr, strictIndexPad ) )
	{
		err = verr ? verr : "invalid SMF1 index";
		Close();
		return false;
	}

	return true;
}

void SmfArchive::Close() noexcept
{
	file_.Close();
	indexSlab_.Reset();
	header_ = smfHeader_t{};
	layout_ = smfIndexLayout_t{};
}

const smfEntry_t* SmfArchive::Entries() const noexcept
{
	if( header_.entryCount == 0u || indexSlab_.Empty() )
	{
		return nullptr;
	}
	return reinterpret_cast<const smfEntry_t*>( indexSlab_.Data() );
}

const smfHashSlot_t* SmfArchive::HashSlots() const noexcept
{
	if( header_.entryCount == 0u || header_.hashSlotCount == 0u || indexSlab_.Empty() )
	{
		return nullptr;
	}
	return reinterpret_cast<const smfHashSlot_t*>( indexSlab_.Data() + layout_.hashRelOffset );
}

const char* SmfArchive::StringPool() const noexcept
{
	if( header_.entryCount == 0u || indexSlab_.Empty() )
	{
		return nullptr;
	}
	return reinterpret_cast<const char*>( indexSlab_.Data() + layout_.stringPoolRelOffset );
}

std::string SmfArchive::EntryName( uint32_t idx ) const
{
	if( idx >= header_.entryCount )
	{
		return std::string();
	}
	const smfEntry_t& e = Entries()[idx];
	return std::string( StringPool() + e.nameOffset, e.nameLen );
}

int32_t SmfArchive::FindEntry( const char* canonPath, uint16_t len ) const noexcept
{
	return SmfFindEntry( header_, Entries(), HashSlots(), StringPool(), canonPath, len );
}

/*
===============================================================================
	ReadEntryHeader & ReadEntryAll
===============================================================================
*/

bool ReadEntryHeader(
	const SmfArchive& arch,
	uint32_t entryIdx,
	void* dst,
	size_t maxBytes,
	size_t& outBytesRead,
	std::string& err )
{
	outBytesRead = 0;
	if( entryIdx >= arch.Header().entryCount )
	{
		err = "entryIdx out of range";
		return false;
	}

	const smfEntry_t& e = arch.Entries()[entryIdx];
	if( maxBytes == 0 || e.uncompressedSize == 0ULL )
	{
		return true;
	}
	if( dst == nullptr )
	{
		err = "null destination buffer";
		return false;
	}

	const size_t clampedMax = std::min<size_t>( maxBytes, SMF_LZ4_CHUNK_BYTES );

	if( e.compression == SMF_COMP_NONE )
	{
		const size_t want = static_cast<size_t>( std::min<uint64_t>( clampedMax, e.uncompressedSize ) );
		if( !arch.File().ReadAt( e.dataOffset, dst, want, err ) )
		{
			return false;
		}
		outBytesRead = want;
		return true;
	}

	if( e.compression == SMF_COMP_LZ4_CHUNKED )
	{
		uint8_t hdr16[16];
		if( !arch.File().ReadAt( e.dataOffset, hdr16, sizeof( hdr16 ), err ) )
		{
			return false;
		}
		const uint32_t chunkSize = ReadLE32( hdr16 + 0 );
		const uint32_t numChunks = ReadLE32( hdr16 + 4 );
		const uint32_t off0      = ReadLE32( hdr16 + 8 );
		const uint32_t off1      = ReadLE32( hdr16 + 12 );

		uint32_t chunk0Len    = 0;
		uint32_t rawChunk0Len = 0;
		const char* verr      = nullptr;
		if( !SmfValidateLz4Chunk0Header(
				e.uncompressedSize, e.storedSize,
				chunkSize, numChunks, off0, off1,
				&chunk0Len, &rawChunk0Len, &verr ) )
		{
			err = verr ? verr : "invalid LZ4 chunk0 header";
			return false;
		}

		const size_t want0 = std::min<size_t>( clampedMax, rawChunk0Len );
		if( chunk0Len == rawChunk0Len )
		{
			// Incompressible raw chunk 0 under strict '<' rule: read directly, NEVER invoke LZ4!
			if( !arch.File().ReadAt( e.dataOffset + static_cast<uint64_t>( off0 ), dst, want0, err ) )
			{
				return false;
			}
		}
		else
		{
			alignas( 64 ) uint8_t compBuf[SMF_LZ4_CHUNK_BYTES];
			if( !arch.File().ReadAt( e.dataOffset + static_cast<uint64_t>( off0 ), compBuf, chunk0Len, err ) )
			{
				return false;
			}
			const int dec = LZ4_decompress_safe_partial(
				reinterpret_cast<const char*>( compBuf ),
				static_cast<char*>( dst ),
				static_cast<int>( chunk0Len ),
				static_cast<int>( want0 ),
				static_cast<int>( want0 ) );
			if( dec != static_cast<int>( want0 ) )
			{
				err = "LZ4_decompress_safe_partial short or corrupt decode";
				return false;
			}
		}

		outBytesRead = want0;
		return true;
	}

	err = "unsupported SMF compression codec";
	return false;
}

bool ReadEntryAll(
	const SmfArchive& arch,
	uint32_t entryIdx,
	std::vector<uint8_t>& out,
	std::string& err )
{
	if( entryIdx >= arch.Header().entryCount )
	{
		err = "entryIdx out of range";
		return false;
	}

	const smfEntry_t& e = arch.Entries()[entryIdx];
	if( e.uncompressedSize == 0ULL )
	{
		out.clear();
		return true;
	}
	if( e.uncompressedSize > static_cast<uint64_t>( SIZE_MAX ) )
	{
		err = "entry too large for memory";
		return false;
	}

	out.resize( static_cast<size_t>( e.uncompressedSize ) );

	if( e.compression == SMF_COMP_NONE )
	{
		if( !arch.File().ReadAt( e.dataOffset, out.data(), out.size(), err ) )
		{
			return false;
		}
	}
	else if( e.compression == SMF_COMP_LZ4_CHUNKED )
	{
		uint8_t chHdr[8];
		if( !arch.File().ReadAt( e.dataOffset, chHdr, sizeof( chHdr ), err ) )
		{
			return false;
		}
		const uint32_t chunkSize      = ReadLE32( chHdr );
		const uint32_t numChunks      = ReadLE32( chHdr + 4 );
		const uint32_t expectedChunks = static_cast<uint32_t>( ( e.uncompressedSize + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES );
		if( chunkSize != SMF_LZ4_CHUNK_BYTES || numChunks != expectedChunks )
		{
			err = "invalid LZ4 chunk header";
			return false;
		}
		std::vector<uint32_t> offsets( static_cast<size_t>( numChunks ) + 1u );
		if( !arch.File().ReadAt( e.dataOffset + 8ULL, offsets.data(), offsets.size() * sizeof( uint32_t ), err ) )
		{
			return false;
		}
		const char* verr = nullptr;
		if( !SmfValidateLz4ChunkTable( e.uncompressedSize, e.storedSize, chunkSize, numChunks, offsets.data(), &verr ) )
		{
			err = verr ? verr : "invalid LZ4 chunk table";
			return false;
		}

		alignas( 64 ) uint8_t compBuf[SMF_LZ4_CHUNK_BYTES];
		for( uint32_t k = 0; k < numChunks; ++k )
		{
			const uint32_t rawLen = ( k + 1u < numChunks )
				? SMF_LZ4_CHUNK_BYTES
				: static_cast<uint32_t>( e.uncompressedSize - static_cast<uint64_t>( k ) * SMF_LZ4_CHUNK_BYTES );
			const uint32_t cLen = offsets[k + 1u] - offsets[k];
			uint8_t* dst = out.data() + static_cast<size_t>( k ) * SMF_LZ4_CHUNK_BYTES;
			if( cLen == rawLen )
			{
				if( !arch.File().ReadAt( e.dataOffset + offsets[k], dst, rawLen, err ) )
				{
					return false;
				}
			}
			else
			{
				if( !arch.File().ReadAt( e.dataOffset + offsets[k], compBuf, cLen, err ) )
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
					err = "LZ4_decompress_safe failed on chunk " + std::to_string( k );
					return false;
				}
			}
		}
	}
	else
	{
		err = "unsupported SMF compression codec";
		return false;
	}

	const uint32_t actualCrc = UbcCRC32( out.data(), out.size() );
	if( actualCrc != e.uncompressedCRC32 )
	{
		err = "uncompressedCRC32 mismatch for '" + arch.EntryName( entryIdx ) + "'";
		return false;
	}
	return true;
}

/*
===============================================================================
	VerifySmfArchive (--strict checks streaming CRCs, disjointness & 0x00 pads)
===============================================================================
*/

bool VerifySmfArchive(
	const std::string& path,
	bool strict,
	VerifyReport* outReport,
	std::string& err,
	bool* outIoError )
{
	if( outIoError != nullptr )
	{
		*outIoError = false;
	}
	{
		OSFileReader probe;
		if( !probe.Open( path, err ) )
		{
			if( outIoError != nullptr )
			{
				*outIoError = true;
			}
			return false;
		}
	}

	SmfArchive arch;
	if( !arch.Open( path, strict, err ) )
	{
		return false;
	}

	const smfHeader_t& hdr = arch.Header();
	VerifyReport rep{};
	rep.entryCount     = hdr.entryCount;
	rep.totalFileBytes = hdr.totalFileBytes;

	// Build O(N log N) extent list for strict pairwise disjointness check (even under SMF_FLAG_ORDERED_LAYOUT)
	struct Extent
	{
		uint64_t start;
		uint64_t end;
		uint32_t entryIdx;
	};
	std::vector<Extent> extents;
	extents.reserve( hdr.entryCount );

	const smfEntry_t* entries = arch.Entries();
	bool anyNonZeroTimestamp = false;
	uint64_t expectedPoolOff = 0;

	for( uint32_t i = 0; i < hdr.entryCount; ++i )
	{
		const smfEntry_t& e = entries[i];
		if( e.timestamp > 0 )
		{
			anyNonZeroTimestamp = true;
		}
		if( strict )
		{
			if( static_cast<uint64_t>( e.nameOffset ) != expectedPoolOff )
			{
				err = "non-canonical stringPool tiling at entry '" + arch.EntryName( i ) + "'";
				return false;
			}
			expectedPoolOff += static_cast<uint64_t>( e.nameLen ) + 1ULL;
		}
		rep.totalUncompressed += e.uncompressedSize;
		rep.totalStored       += e.storedSize;
		if( e.uncompressedSize == 0ULL )
		{
			rep.zeroByteEntries++;
		}
		if( e.compression == SMF_COMP_LZ4_CHUNKED )
		{
			rep.lz4Entries++;
		}
		else
		{
			rep.storeEntries++;
		}
		if( ( e.flags & SMF_ENTRY_ALIGN_4K ) != 0u )
		{
			rep.align4kEntries++;
		}
		if( ( e.flags & SMF_ENTRY_UBC1 ) != 0u )
		{
			rep.ubc1Entries++;
		}
		if( e.storedSize > 0ULL )
		{
			extents.push_back( Extent{ e.dataOffset, e.dataOffset + e.storedSize, i } );
		}
	}

	if( strict )
	{
		const bool hasTsFlag = ( ( hdr.packFlags & SMF_FLAG_HAS_TIMESTAMPS ) != 0u );
		if( hasTsFlag != anyNonZeroTimestamp )
		{
			err = "SMF_FLAG_HAS_TIMESTAMPS disagrees with entry timestamps";
			return false;
		}
		if( expectedPoolOff != static_cast<uint64_t>( hdr.stringPoolBytes ) )
		{
			err = "stringPool contains unreferenced slack bytes";
			return false;
		}
		if( hdr.entryCount > 0u )
		{
			// Verify canonical linear-probing hash table layout
			std::vector<smfHashSlot_t> canonical( hdr.hashSlotCount );
			for( uint32_t s = 0; s < hdr.hashSlotCount; ++s )
			{
				canonical[s].hashTag    = 0u;
				canonical[s].entryIndex = SMF_EMPTY_SLOT;
			}
			const uint32_t mask = hdr.hashSlotCount - 1u;
			const char* pool = arch.StringPool();
			for( uint32_t i = 0; i < hdr.entryCount; ++i )
			{
				const smfEntry_t& e = entries[i];
				const uint64_t h = SmfHashPath64( pool + e.nameOffset, e.nameLen );
				const uint32_t tag = static_cast<uint32_t>( h >> 32 );
				uint32_t sl = static_cast<uint32_t>( h ) & mask;
				while( canonical[sl].entryIndex != SMF_EMPTY_SLOT )
				{
					sl = ( sl + 1u ) & mask;
				}
				canonical[sl].hashTag    = tag;
				canonical[sl].entryIndex = i;
			}
			if( std::memcmp( canonical.data(), arch.HashSlots(), canonical.size() * sizeof( smfHashSlot_t ) ) != 0 )
			{
				err = "hashSlots table is not in canonical ascending linear-probing order";
				return false;
			}
		}
	}

	std::sort( extents.begin(), extents.end(), []( const Extent& a, const Extent& b )
	{
		if( a.start != b.start ) return a.start < b.start;
		return a.end < b.end;
	} );

	for( size_t k = 1; k < extents.size(); ++k )
	{
		if( extents[k - 1].end > extents[k].start )
		{
			err = "overlapping payload extents between '" + arch.EntryName( extents[k - 1].entryIdx ) +
			      "' and '" + arch.EntryName( extents[k].entryIdx ) + "'";
			return false;
		}
	}

	// Verify gap/pad bytes == 0x00 under --strict
	const uint64_t indexEnd = hdr.indexOffset + hdr.indexBytes;
	rep.totalGapBytes += ( hdr.dataStartOffset - indexEnd );
	if( strict && !CheckZeroRange( arch.File(), indexEnd, hdr.dataStartOffset, "index-to-data pad", err ) )
	{
		return false;
	}

	if( extents.empty() )
	{
		rep.totalGapBytes += ( hdr.totalFileBytes - hdr.dataStartOffset );
		if( strict && !CheckZeroRange( arch.File(), hdr.dataStartOffset, hdr.totalFileBytes, "empty-pack tail pad", err ) )
		{
			return false;
		}
	}
	else
	{
		rep.totalGapBytes += ( extents[0].start - hdr.dataStartOffset );
		if( strict && !CheckZeroRange( arch.File(), hdr.dataStartOffset, extents[0].start, "leading data pad", err ) )
		{
			return false;
		}
		for( size_t k = 1; k < extents.size(); ++k )
		{
			rep.totalGapBytes += ( extents[k].start - extents[k - 1].end );
			if( strict && !CheckZeroRange( arch.File(), extents[k - 1].end, extents[k].start, "inter-entry alignment gap", err ) )
			{
				return false;
			}
		}
		rep.totalGapBytes += ( hdr.totalFileBytes - extents.back().end );
		if( strict && !CheckZeroRange( arch.File(), extents.back().end, hdr.totalFileBytes, "EOF alignment pad", err ) )
		{
			return false;
		}
	}

	// Streaming CRC32 validation of EVERY entry's stored AND uncompressed bytes (O(64 KiB) working buffers!)
	alignas( 64 ) uint8_t ioBuf[SMF_LZ4_CHUNK_BYTES];
	alignas( 64 ) uint8_t decBuf[SMF_LZ4_CHUNK_BYTES];

	for( uint32_t i = 0; i < hdr.entryCount; ++i )
	{
		const smfEntry_t& e = entries[i];
		if( e.storedSize == 0ULL )
		{
			continue;
		}

		if( e.compression == SMF_COMP_NONE )
		{
			uint32_t crc = UbcCRC32_Init();
			uint64_t rem = e.storedSize;
			uint64_t pos = e.dataOffset;
			while( rem > 0ULL )
			{
				const size_t chunk = static_cast<size_t>( std::min<uint64_t>( rem, sizeof( ioBuf ) ) );
				if( !arch.File().ReadAt( pos, ioBuf, chunk, err ) )
				{
					return false;
				}
				crc = UbcCRC32_Update( crc, ioBuf, chunk );
				pos += static_cast<uint64_t>( chunk );
				rem -= static_cast<uint64_t>( chunk );
			}
			const uint32_t finalCrc = UbcCRC32_Finish( crc );
			if( finalCrc != e.storedCRC32 || finalCrc != e.uncompressedCRC32 )
			{
				err = "STORE CRC32 mismatch on entry '" + arch.EntryName( i ) + "'";
				return false;
			}
		}
		else if( e.compression == SMF_COMP_LZ4_CHUNKED )
		{
			uint8_t chHdr[8];
			if( !arch.File().ReadAt( e.dataOffset, chHdr, sizeof( chHdr ), err ) )
			{
				return false;
			}
			const uint32_t chunkSize      = ReadLE32( chHdr );
			const uint32_t numChunks      = ReadLE32( chHdr + 4 );
			const uint32_t expectedChunks = static_cast<uint32_t>( ( e.uncompressedSize + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES );
			if( chunkSize != SMF_LZ4_CHUNK_BYTES || numChunks != expectedChunks )
			{
				err = "invalid LZ4 chunk header on entry '" + arch.EntryName( i ) + "'";
				return false;
			}

			std::vector<uint32_t> offsets( static_cast<size_t>( numChunks ) + 1u );
			const size_t offBytes = offsets.size() * sizeof( uint32_t );
			if( !arch.File().ReadAt( e.dataOffset + 8ULL, offsets.data(), offBytes, err ) )
			{
				return false;
			}
			const char* verr = nullptr;
			if( !SmfValidateLz4ChunkTable( e.uncompressedSize, e.storedSize, chunkSize, numChunks, offsets.data(), &verr ) )
			{
				err = std::string( "invalid LZ4 chunk table on entry '" ) + arch.EntryName( i ) + "': " + ( verr ? verr : "unknown" );
				return false;
			}

			uint32_t storedCrc = UbcCRC32_Init();
			storedCrc = UbcCRC32_Update( storedCrc, chHdr, sizeof( chHdr ) );
			storedCrc = UbcCRC32_Update( storedCrc, offsets.data(), offBytes );

			uint32_t rawCrc = UbcCRC32_Init();

			for( uint32_t k = 0; k < numChunks; ++k )
			{
				const uint32_t rawLen = ( k + 1u < numChunks )
					? SMF_LZ4_CHUNK_BYTES
					: static_cast<uint32_t>( e.uncompressedSize - static_cast<uint64_t>( k ) * SMF_LZ4_CHUNK_BYTES );
				const uint32_t cLen = offsets[k + 1u] - offsets[k];
				if( !arch.File().ReadAt( e.dataOffset + static_cast<uint64_t>( offsets[k] ), ioBuf, cLen, err ) )
				{
					return false;
				}
				storedCrc = UbcCRC32_Update( storedCrc, ioBuf, cLen );

				if( cLen == rawLen )
				{
					rawCrc = UbcCRC32_Update( rawCrc, ioBuf, rawLen );
				}
				else
				{
					const int dec = LZ4_decompress_safe(
						reinterpret_cast<const char*>( ioBuf ),
						reinterpret_cast<char*>( decBuf ),
						static_cast<int>( cLen ),
						static_cast<int>( rawLen ) );
					if( dec != static_cast<int>( rawLen ) )
					{
						err = "LZ4_decompress_safe failed on entry '" + arch.EntryName( i ) + "' chunk " + std::to_string( k );
						return false;
					}
					rawCrc = UbcCRC32_Update( rawCrc, decBuf, rawLen );
				}
			}

			const uint32_t finalStoredCrc = UbcCRC32_Finish( storedCrc );
			if( finalStoredCrc != e.storedCRC32 )
			{
				err = "storedCRC32 mismatch on LZ4 entry '" + arch.EntryName( i ) + "'";
				return false;
			}
			const uint32_t finalRawCrc = UbcCRC32_Finish( rawCrc );
			if( finalRawCrc != e.uncompressedCRC32 )
			{
				err = "uncompressedCRC32 mismatch on LZ4 entry '" + arch.EntryName( i ) + "'";
				return false;
			}
		}
		else
		{
			err = "unsupported compression codec on entry '" + arch.EntryName( i ) + "'";
			return false;
		}
	}

	if( outReport != nullptr )
	{
		*outReport = rep;
	}
	return true;
}

/*
===============================================================================
	Unpack, Inspect, List
===============================================================================
*/

bool UnpackSmfArchive(
	const std::string& smfPath,
	const std::string& dstDir,
	const std::string& pattern,
	uint32_t* outExtracted,
	std::string& err )
{
	SmfArchive arch;
	if( !arch.Open( smfPath, false, err ) )
	{
		return false;
	}
	if( !CreateDirsRecursive( dstDir, err ) )
	{
		return false;
	}

	uint32_t extracted = 0;
	alignas( 64 ) uint8_t ioBuf[SMF_LZ4_CHUNK_BYTES];
	alignas( 64 ) uint8_t decBuf[SMF_LZ4_CHUNK_BYTES];
	const smfEntry_t* entries = arch.Entries();

	for( uint32_t i = 0; i < arch.Header().entryCount; ++i )
	{
		const std::string name = arch.EntryName( i );
		if( !pattern.empty() && !SmfMatchPatternCI( pattern.c_str(), name.c_str() ) )
		{
			continue;
		}
		if( name.find( "//" ) != std::string::npos )
		{
			std::fprintf( stderr, "smfpack unpack warning: entry '%s' contains '//' which collapses on the OS filesystem\n", name.c_str() );
		}

		const smfEntry_t& e = entries[i];
		const std::string outOS = JoinPath( dstDir, name );
		AtomicFileWriter writer;
		if( !writer.Open( outOS, err ) )
		{
			return false;
		}

		uint32_t crc = UbcCRC32_Init();
		if( e.uncompressedSize > 0ULL )
		{
			if( e.compression == SMF_COMP_NONE )
			{
				uint64_t pos = e.dataOffset;
				uint64_t rem = e.uncompressedSize;
				while( rem > 0ULL )
				{
					const size_t chunk = static_cast<size_t>( std::min<uint64_t>( rem, sizeof( ioBuf ) ) );
					if( !arch.File().ReadAt( pos, ioBuf, chunk, err ) ||
						!writer.Write( ioBuf, chunk, err ) )
					{
						writer.Abort();
						return false;
					}
					crc = UbcCRC32_Update( crc, ioBuf, chunk );
					pos += static_cast<uint64_t>( chunk );
					rem -= static_cast<uint64_t>( chunk );
				}
			}
			else if( e.compression == SMF_COMP_LZ4_CHUNKED )
			{
				uint8_t chHdr[8];
				if( !arch.File().ReadAt( e.dataOffset, chHdr, sizeof( chHdr ), err ) )
				{
					writer.Abort();
					return false;
				}
				const uint32_t chunkSize      = ReadLE32( chHdr );
				const uint32_t numChunks      = ReadLE32( chHdr + 4 );
				const uint32_t expectedChunks = static_cast<uint32_t>( ( e.uncompressedSize + ( SMF_LZ4_CHUNK_BYTES - 1ULL ) ) / SMF_LZ4_CHUNK_BYTES );
				if( chunkSize != SMF_LZ4_CHUNK_BYTES || numChunks != expectedChunks )
				{
					err = "invalid LZ4 chunk header for '" + name + "'";
					writer.Abort();
					return false;
				}
				std::vector<uint32_t> offsets( static_cast<size_t>( numChunks ) + 1u );
				if( !arch.File().ReadAt( e.dataOffset + 8ULL, offsets.data(), offsets.size() * sizeof( uint32_t ), err ) )
				{
					writer.Abort();
					return false;
				}
				const char* verr = nullptr;
				if( !SmfValidateLz4ChunkTable( e.uncompressedSize, e.storedSize, chunkSize, numChunks, offsets.data(), &verr ) )
				{
					err = std::string( "invalid LZ4 chunk table for '" ) + name + "': " + ( verr ? verr : "unknown" );
					writer.Abort();
					return false;
				}
				for( uint32_t k = 0; k < numChunks; ++k )
				{
					const uint32_t rawLen = ( k + 1u < numChunks )
						? SMF_LZ4_CHUNK_BYTES
						: static_cast<uint32_t>( e.uncompressedSize - static_cast<uint64_t>( k ) * SMF_LZ4_CHUNK_BYTES );
					const uint32_t cLen = offsets[k + 1u] - offsets[k];
					if( !arch.File().ReadAt( e.dataOffset + static_cast<uint64_t>( offsets[k] ), ioBuf, cLen, err ) )
					{
						writer.Abort();
						return false;
					}
					const uint8_t* writePtr = ioBuf;
					if( cLen < rawLen )
					{
						const int dec = LZ4_decompress_safe(
							reinterpret_cast<const char*>( ioBuf ),
							reinterpret_cast<char*>( decBuf ),
							static_cast<int>( cLen ),
							static_cast<int>( rawLen ) );
						if( dec != static_cast<int>( rawLen ) )
						{
							err = "LZ4_decompress_safe failed for '" + name + "' chunk " + std::to_string( k );
							writer.Abort();
							return false;
						}
						writePtr = decBuf;
					}
					crc = UbcCRC32_Update( crc, writePtr, rawLen );
					if( !writer.Write( writePtr, rawLen, err ) )
					{
						writer.Abort();
						return false;
					}
				}
			}
			else
			{
				err = "unsupported SMF compression codec for '" + name + "'";
				writer.Abort();
				return false;
			}
		}

		const uint32_t finalCrc = ( e.uncompressedSize == 0ULL ) ? 0u : UbcCRC32_Finish( crc );
		if( finalCrc != e.uncompressedCRC32 )
		{
			err = "uncompressedCRC32 mismatch unpacking '" + name + "'";
			writer.Abort();
			return false;
		}
		if( !writer.Commit( err ) )
		{
			return false;
		}
		if( e.timestamp > 0 )
		{
			std::string tsErr;
			if( !SetFileMtimeUtc( outOS, e.timestamp, tsErr ) )
			{
				std::fprintf( stderr, "smfpack unpack warning: %s\n", tsErr.c_str() );
			}
		}
		extracted++;
	}

	if( outExtracted != nullptr )
	{
		*outExtracted = extracted;
	}
	return true;
}

bool InspectSmfArchive(
	const std::string& smfPath,
	bool jsonOutput,
	bool bySize,
	std::string& err )
{
	SmfArchive arch;
	if( !arch.Open( smfPath, false, err ) )
	{
		return false;
	}
	const smfHeader_t& hdr = arch.Header();
	const smfEntry_t* entries = arch.Entries();

	uint32_t storeCount = 0, lz4Count = 0, align4kCount = 0, ubc1Count = 0, zeroCount = 0;
	uint64_t totalRaw = 0, totalStored = 0;
	for( uint32_t i = 0; i < hdr.entryCount; ++i )
	{
		const smfEntry_t& e = entries[i];
		totalRaw    += e.uncompressedSize;
		totalStored += e.storedSize;
		if( e.uncompressedSize == 0ULL ) zeroCount++;
		if( e.compression == SMF_COMP_LZ4_CHUNKED ) lz4Count++; else storeCount++;
		if( ( e.flags & SMF_ENTRY_ALIGN_4K ) != 0u ) align4kCount++;
		if( ( e.flags & SMF_ENTRY_UBC1 ) != 0u ) ubc1Count++;
	}

	const double ratio = ( totalRaw > 0ULL ) ? ( 100.0 * static_cast<double>( totalStored ) / static_cast<double>( totalRaw ) ) : 100.0;

	if( jsonOutput )
	{
		std::printf( "{\n" );
		std::printf( "  \"file\": \"%s\",\n", JsonEscape( smfPath ).c_str() );
		std::printf( "  \"magic\": \"SMF1\",\n" );
		std::printf( "  \"formatVersion\": %u,\n", static_cast<unsigned>( hdr.formatVersion ) );
		std::printf( "  \"packFlags\": %u,\n", static_cast<unsigned>( hdr.packFlags ) );
		std::printf( "  \"packFlagsText\": \"%s\",\n", FormatPackFlags( hdr.packFlags ).c_str() );
		std::printf( "  \"entryCount\": %u,\n", hdr.entryCount );
		std::printf( "  \"hashSlotCount\": %u,\n", hdr.hashSlotCount );
		std::printf( "  \"totalFileBytes\": %llu,\n", static_cast<unsigned long long>( hdr.totalFileBytes ) );
		std::printf( "  \"indexOffset\": %llu,\n", static_cast<unsigned long long>( hdr.indexOffset ) );
		std::printf( "  \"indexBytes\": %llu,\n", static_cast<unsigned long long>( hdr.indexBytes ) );
		std::printf( "  \"dataStartOffset\": %llu,\n", static_cast<unsigned long long>( hdr.dataStartOffset ) );
		std::printf( "  \"stringPoolBytes\": %u,\n", hdr.stringPoolBytes );
		std::printf( "  \"contentCRC32\": \"0x%08x\",\n", hdr.contentCRC32 );
		std::printf( "  \"indexCRC32\": \"0x%08x\",\n", hdr.indexCRC32 );
		std::printf( "  \"headerCRC32\": \"0x%08x\",\n", hdr.headerCRC32 );
		std::printf( "  \"storeEntries\": %u,\n", storeCount );
		std::printf( "  \"lz4Entries\": %u,\n", lz4Count );
		std::printf( "  \"zeroByteEntries\": %u,\n", zeroCount );
		std::printf( "  \"align4kEntries\": %u,\n", align4kCount );
		std::printf( "  \"ubc1Entries\": %u,\n", ubc1Count );
		std::printf( "  \"totalUncompressedBytes\": %llu,\n", static_cast<unsigned long long>( totalRaw ) );
		std::printf( "  \"totalStoredBytes\": %llu,\n", static_cast<unsigned long long>( totalStored ) );
		std::printf( "  \"ratioPercent\": %.2f\n", ratio );
		std::printf( "}\n" );
		return true;
	}

	std::printf( "File:            %s\n", smfPath.c_str() );
	std::printf( "Format:          SMF1 v%u\n", static_cast<unsigned>( hdr.formatVersion ) );
	std::printf( "PackFlags:       0x%04x (%s)\n", static_cast<unsigned>( hdr.packFlags ), FormatPackFlags( hdr.packFlags ).c_str() );
	std::printf( "Entries:         %u (STORE=%u, LZ4_CHUNKED=%u, 0B=%u, ALIGN_4K=%u, UBC1=%u)\n",
		hdr.entryCount, storeCount, lz4Count, zeroCount, align4kCount, ubc1Count );
	std::printf( "HashSlots:       %u\n", hdr.hashSlotCount );
	std::printf( "IndexSlab:       %llu B @ offset %llu (stringPool=%u B)\n",
		static_cast<unsigned long long>( hdr.indexBytes ),
		static_cast<unsigned long long>( hdr.indexOffset ),
		hdr.stringPoolBytes );
	std::printf( "DataStartOffset: %llu\n", static_cast<unsigned long long>( hdr.dataStartOffset ) );
	std::printf( "TotalFileBytes:  %llu\n", static_cast<unsigned long long>( hdr.totalFileBytes ) );
	std::printf( "PayloadBytes:    %llu raw -> %llu stored (%.2f%%)\n",
		static_cast<unsigned long long>( totalRaw ),
		static_cast<unsigned long long>( totalStored ),
		ratio );
	std::printf( "CRCs:            header=0x%08x index=0x%08x content=0x%08x\n",
		hdr.headerCRC32, hdr.indexCRC32, hdr.contentCRC32 );

	if( bySize && hdr.entryCount > 0u )
	{
		std::vector<uint32_t> order( hdr.entryCount );
		std::iota( order.begin(), order.end(), 0u );
		std::sort( order.begin(), order.end(), [&]( uint32_t a, uint32_t b )
		{
			if( entries[a].storedSize != entries[b].storedSize )
			{
				return entries[a].storedSize > entries[b].storedSize;
			}
			return a < b;
		} );
		const uint32_t limit = std::min<uint32_t>( hdr.entryCount, 25u );
		std::printf( "\nTop %u entries by stored size:\n", limit );
		for( uint32_t k = 0; k < limit; ++k )
		{
			const uint32_t idx = order[k];
			const smfEntry_t& e = entries[idx];
			std::printf( "  %12llu -> %12llu  %-4s  %s\n",
				static_cast<unsigned long long>( e.uncompressedSize ),
				static_cast<unsigned long long>( e.storedSize ),
				( e.compression == SMF_COMP_LZ4_CHUNKED ) ? "LZ4" : "RAW",
				arch.EntryName( idx ).c_str() );
		}
	}

	return true;
}

bool ListSmfArchive(
	const std::string& smfPath,
	const std::string& pattern,
	bool longFormat,
	std::string& err )
{
	SmfArchive arch;
	if( !arch.Open( smfPath, false, err ) )
	{
		return false;
	}
	const smfEntry_t* entries = arch.Entries();
	for( uint32_t i = 0; i < arch.Header().entryCount; ++i )
	{
		const std::string name = arch.EntryName( i );
		if( !pattern.empty() && !SmfMatchPatternCI( pattern.c_str(), name.c_str() ) )
		{
			continue;
		}
		if( longFormat )
		{
			const smfEntry_t& e = entries[i];
			std::printf( "%12llu %12llu %-4s %02x %12lld %08x %s\n",
				static_cast<unsigned long long>( e.uncompressedSize ),
				static_cast<unsigned long long>( e.storedSize ),
				( e.compression == SMF_COMP_LZ4_CHUNKED ) ? "LZ4" : "RAW",
				static_cast<unsigned>( e.flags ),
				static_cast<long long>( e.timestamp ),
				e.uncompressedCRC32,
				name.c_str() );
		}
		else
		{
			std::printf( "%s\n", name.c_str() );
		}
	}
	return true;
}

/*
===============================================================================
	DiffTargets (<a.smf> <b.smf>, vfs:<dir>, smf:<dir>)
===============================================================================
*/

int DiffTargets(
	const std::string& lhsSpec,
	const std::string& rhsSpec,
	const DiffOptions& opts,
	DiffStats* outStats,
	std::string& err )
{
	IngestResult lhs, rhs;
	bool lhsSingleSmf = false, rhsSingleSmf = false;
	if( !LoadDiffSpec( lhsSpec, opts, lhs, lhsSingleSmf, err ) )
	{
		return 2;
	}
	if( !LoadDiffSpec( rhsSpec, opts, rhs, rhsSingleSmf, err ) )
	{
		return 2;
	}

	DiffStats stats{};

	for( const auto& kv : lhs.entries )
	{
		const std::string& path = kv.first;
		const SourceEntry& a    = kv.second;
		auto it = rhs.entries.find( path );
		if( it == rhs.entries.end() )
		{
			stats.missingInRhs++;
			if( !opts.quiet )
			{
				std::printf( "- %s (missing in rhs)\n", path.c_str() );
			}
			continue;
		}

		const SourceEntry& b = it->second;
		stats.comparedCount++;

		if( !opts.ignoreTime && a.timestamp != b.timestamp )
		{
			stats.timestampDiffs++;
			if( !opts.quiet )
			{
				std::printf( "T %s (lhs=%lld rhs=%lld)\n",
					path.c_str(),
					static_cast<long long>( a.timestamp ),
					static_cast<long long>( b.timestamp ) );
			}
		}

		if( !opts.ignoreEncoding && a.kind == SourceKind::SmfEntry && b.kind == SourceKind::SmfEntry )
		{
			if( a.smfCompression != b.smfCompression || a.compressedSize != b.compressedSize )
			{
				stats.encodingDiffs++;
				if( !opts.quiet )
				{
					std::printf( "E %s (lhs codec=%u stored=%llu, rhs codec=%u stored=%llu)\n",
						path.c_str(),
						static_cast<unsigned>( a.smfCompression ),
						static_cast<unsigned long long>( a.compressedSize ),
						static_cast<unsigned>( b.smfCompression ),
						static_cast<unsigned long long>( b.compressedSize ) );
				}
			}
		}

		if( a.uncompressedSize != b.uncompressedSize )
		{
			stats.contentDiffs++;
			if( !opts.quiet )
			{
				std::printf( "M %s (size lhs=%llu rhs=%llu)\n",
					path.c_str(),
					static_cast<unsigned long long>( a.uncompressedSize ),
					static_cast<unsigned long long>( b.uncompressedSize ) );
			}
			continue;
		}

		if( a.hasExpectedCrc32 && b.hasExpectedCrc32 && a.expectedCrc32 != b.expectedCrc32 )
		{
			stats.contentDiffs++;
			if( !opts.quiet )
			{
				std::printf( "M %s (crc lhs=0x%08x rhs=0x%08x)\n", path.c_str(), a.expectedCrc32, b.expectedCrc32 );
			}
			continue;
		}

		if( a.uncompressedSize >= ( 16ULL << 20 ) )
		{
			Sha256 ha, hb;
			if( !StreamSourceEntry( a, [&]( const uint8_t* p, size_t n, std::string& ) -> bool { ha.Update( p, n ); return true; }, err ) )
			{
				return 2;
			}
			if( !StreamSourceEntry( b, [&]( const uint8_t* p, size_t n, std::string& ) -> bool { hb.Update( p, n ); return true; }, err ) )
			{
				return 2;
			}
			if( ha.Finish() != hb.Finish() )
			{
				stats.contentDiffs++;
				if( !opts.quiet )
				{
					std::printf( "M %s (content differs)\n", path.c_str() );
				}
			}
		}
		else
		{
			std::vector<uint8_t> bytesA, bytesB;
			if( !ReadSourceEntryBytes( a, bytesA, err ) )
			{
				return 2;
			}
			if( !ReadSourceEntryBytes( b, bytesB, err ) )
			{
				return 2;
			}
			if( bytesA.size() != bytesB.size() ||
				( !bytesA.empty() && std::memcmp( bytesA.data(), bytesB.data(), bytesA.size() ) != 0 ) )
			{
				stats.contentDiffs++;
				if( !opts.quiet )
				{
					std::printf( "M %s (content differs)\n", path.c_str() );
				}
			}
		}
	}

	for( const auto& kv : rhs.entries )
	{
		if( lhs.entries.find( kv.first ) == lhs.entries.end() )
		{
			stats.extraInRhs++;
			if( !opts.quiet )
			{
				std::printf( "+ %s (extra in rhs)\n", kv.first.c_str() );
			}
		}
	}

	if( outStats != nullptr )
	{
		*outStats = stats;
	}

	const bool same =
		stats.missingInRhs == 0u &&
		stats.extraInRhs == 0u &&
		stats.contentDiffs == 0u &&
		stats.timestampDiffs == 0u &&
		stats.encodingDiffs == 0u;
	return same ? 0 : 1;
}

} // namespace smfpack
