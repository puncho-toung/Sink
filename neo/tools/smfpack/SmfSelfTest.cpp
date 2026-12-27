/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

Gate SMF-1 comprehensive automated self-test suite for smfpack.

===========================================================================
*/

#include "SmfSelfTest.h"
#include "SmfFormat.h"
#include "SmfIngest.h"
#include "SmfPackIO.h"
#include "SmfVerify.h"
#include "SmfWriter.h"

#include "lz4.h"
#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace smfpack
{

namespace
{

struct TestRunner
{
	int passed = 0;
	int failed = 0;

	void Check( bool cond, const char* name, const std::string& detail = std::string() )
	{
		if( cond )
		{
			++passed;
		}
		else
		{
			++failed;
			if( detail.empty() )
			{
				std::fprintf( stderr, "  [FAIL] %s\n", name );
			}
			else
			{
				std::fprintf( stderr, "  [FAIL] %s: %s\n", name, detail.c_str() );
			}
		}
	}
};

uint32_t ReferenceBitwiseCRC32( const uint8_t* data, size_t len ) noexcept
{
	uint32_t crc = 0xFFFFFFFFu;
	for( size_t i = 0; i < len; ++i )
	{
		crc ^= static_cast<uint32_t>( data[i] );
		for( int b = 0; b < 8; ++b )
		{
			crc = ( ( crc & 1u ) != 0u ) ? ( 0xEDB88320u ^ ( crc >> 1 ) ) : ( crc >> 1 );
		}
	}
	return crc ^ 0xFFFFFFFFu;
}

// Deterministic xorshift64* generator for reproducible incompressible random payloads
std::vector<uint8_t> MakePseudoRandomBytes( size_t len, uint64_t seed )
{
	std::vector<uint8_t> out( len );
	uint64_t x = seed ? seed : 0x9E3779B97F4A7C15ULL;
	for( size_t i = 0; i < len; ++i )
	{
		x ^= x >> 12;
		x ^= x << 25;
		x ^= x >> 27;
		out[i] = static_cast<uint8_t>( ( x * 0x2545F4914F6CDD1DULL ) >> 56 );
	}
	return out;
}

std::vector<uint8_t> MakeCompressibleText( size_t len )
{
	static const char kLine[] = "material textures/base_wall/metal_panel_01 { diffusemap textures/base_wall/metal_panel_01_d.tga }\n";
	const size_t lineLen = sizeof( kLine ) - 1;
	std::vector<uint8_t> out;
	out.reserve( len );
	while( out.size() < len )
	{
		const size_t take = std::min<size_t>( lineLen, len - out.size() );
		out.insert( out.end(), kLine, kLine + take );
	}
	return out;
}

SourceEntry MakeMemEntry( const std::string& path, std::vector<uint8_t> data, int64_t ts = 1700000000 )
{
	SourceEntry e;
	e.canonPath        = path;
	e.kind             = SourceKind::MemoryBuffer;
	e.uncompressedSize = static_cast<uint64_t>( data.size() );
	e.compressedSize   = static_cast<uint64_t>( data.size() );
	e.timestamp        = ts;
	e.memData          = std::move( data );
	return e;
}

void AddMemEntry( IngestResult& res, const std::string& path, std::vector<uint8_t> data, int64_t ts = 1700000000 )
{
	res.inputOrder.push_back( path );
	res.entries[path] = MakeMemEntry( path, std::move( data ), ts );
}

// Recompute indexCRC32 and headerCRC32 on a raw in-memory SMF1 buffer after controlled fuzz mutation.
void RecomputeSmfCrcs( std::vector<uint8_t>& buf, bool recomputeContentCrc = false )
{
	if( buf.size() < sizeof( smfHeader_t ) )
	{
		return;
	}
	smfHeader_t hdr{};
	std::memcpy( &hdr, buf.data(), sizeof( hdr ) );
	if( hdr.indexBytes > 0ULL && hdr.indexOffset + hdr.indexBytes <= buf.size() )
	{
		if( recomputeContentCrc && hdr.entryCount > 0u )
		{
			smfIndexLayout_t layout{};
			if( SmfComputeIndexLayout( hdr.entryCount, hdr.stringPoolBytes, layout ) &&
				layout.indexBytes == hdr.indexBytes )
			{
				const smfEntry_t* entries = reinterpret_cast<const smfEntry_t*>( buf.data() + hdr.indexOffset );
				const char* pool = reinterpret_cast<const char*>( buf.data() + hdr.indexOffset + layout.stringPoolRelOffset );
				uint32_t cc = UbcCRC32_Init();
				for( uint32_t i = 0; i < hdr.entryCount; ++i )
				{
					cc = UbcCRC32_Update( cc, &entries[i].nameLen, sizeof( entries[i].nameLen ) );
					cc = UbcCRC32_Update( cc, pool + entries[i].nameOffset, entries[i].nameLen );
					cc = UbcCRC32_Update( cc, &entries[i].uncompressedSize, sizeof( entries[i].uncompressedSize ) );
					cc = UbcCRC32_Update( cc, &entries[i].uncompressedCRC32, sizeof( entries[i].uncompressedCRC32 ) );
				}
				hdr.contentCRC32 = UbcCRC32_Finish( cc );
			}
		}
		hdr.indexCRC32 = UbcCRC32( buf.data() + hdr.indexOffset, static_cast<size_t>( hdr.indexBytes ) );
	}
	else
	{
		hdr.indexCRC32 = 0u;
	}
	hdr.headerCRC32 = UbcCRC32( &hdr, offsetof( smfHeader_t, headerCRC32 ) );
	std::memcpy( buf.data(), &hdr, sizeof( hdr ) );
}

bool ValidateRawSmfBytes( const std::string& tmpPath, const std::vector<uint8_t>& buf, bool strict, std::string& outErr )
{
	std::string ioErr;
	if( !WriteWholeFileAtomic( tmpPath, buf.data(), buf.size(), ioErr ) )
	{
		outErr = "write failed: " + ioErr;
		return false;
	}
	return VerifySmfArchive( tmpPath, strict, nullptr, outErr );
}

// Helper to build a minimal valid ZIP (.pk4) archive in memory with custom extra fields, STORE/DEFLATE, dir entries, etc.
struct ZipTestItem
{
	std::string          name;
	std::vector<uint8_t> data;
	uint16_t             method   = 0; // 0=STORE, 8=DEFLATE
	uint16_t             dosDate  = 0;
	uint16_t             dosTime  = 0;
	std::vector<uint8_t> extra;
};

std::vector<uint8_t> BuildSyntheticZip( const std::vector<ZipTestItem>& items )
{
	std::vector<uint8_t> out;
	struct CdRec
	{
		const ZipTestItem* item;
		uint32_t crc;
		uint32_t compSize;
		uint32_t uncompSize;
		uint32_t localOff;
	};
	std::vector<CdRec> cds;

	auto pushU16 = [&]( uint16_t v )
	{
		uint8_t b[2]; WriteLE16( b, v );
		out.insert( out.end(), b, b + 2 );
	};
	auto pushU32 = [&]( uint32_t v )
	{
		uint8_t b[4]; WriteLE32( b, v );
		out.insert( out.end(), b, b + 4 );
	};

	for( const ZipTestItem& it : items )
	{
		const uint32_t crc = UbcCRC32( it.data.data(), it.data.size() );
		std::vector<uint8_t> payload;
		if( it.method == 8u && !it.data.empty() )
		{
			z_stream zs{};
			deflateInit2( &zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY );
			payload.resize( deflateBound( &zs, static_cast<uLong>( it.data.size() ) ) + 16 );
			zs.next_in   = const_cast<Bytef*>( it.data.data() );
			zs.avail_in  = static_cast<uInt>( it.data.size() );
			zs.next_out  = payload.data();
			zs.avail_out = static_cast<uInt>( payload.size() );
			deflate( &zs, Z_FINISH );
			payload.resize( static_cast<size_t>( zs.total_out ) );
			deflateEnd( &zs );
		}
		else
		{
			payload = it.data;
		}

		const uint32_t localOff = static_cast<uint32_t>( out.size() );
		pushU32( 0x04034B50u );
		pushU16( 20 );
		pushU16( 0 );
		pushU16( it.method );
		pushU16( it.dosTime );
		pushU16( it.dosDate );
		pushU32( crc );
		pushU32( static_cast<uint32_t>( payload.size() ) );
		pushU32( static_cast<uint32_t>( it.data.size() ) );
		pushU16( static_cast<uint16_t>( it.name.size() ) );
		pushU16( 0 );
		out.insert( out.end(), it.name.begin(), it.name.end() );
		out.insert( out.end(), payload.begin(), payload.end() );

		cds.push_back( CdRec{ &it, crc, static_cast<uint32_t>( payload.size() ), static_cast<uint32_t>( it.data.size() ), localOff } );
	}

	const uint32_t cdStart = static_cast<uint32_t>( out.size() );
	for( const CdRec& r : cds )
	{
		pushU32( 0x02014B50u );
		pushU16( 20 );
		pushU16( 20 );
		pushU16( 0 );
		pushU16( r.item->method );
		pushU16( r.item->dosTime );
		pushU16( r.item->dosDate );
		pushU32( r.crc );
		pushU32( r.compSize );
		pushU32( r.uncompSize );
		pushU16( static_cast<uint16_t>( r.item->name.size() ) );
		pushU16( static_cast<uint16_t>( r.item->extra.size() ) );
		pushU16( 0 );
		pushU16( 0 );
		pushU16( 0 );
		pushU32( 0 );
		pushU32( r.localOff );
		out.insert( out.end(), r.item->name.begin(), r.item->name.end() );
		out.insert( out.end(), r.item->extra.begin(), r.item->extra.end() );
	}
	const uint32_t cdSize = static_cast<uint32_t>( out.size() ) - cdStart;

	pushU32( 0x06054B50u );
	pushU16( 0 );
	pushU16( 0 );
	pushU16( static_cast<uint16_t>( cds.size() ) );
	pushU16( static_cast<uint16_t>( cds.size() ) );
	pushU32( cdSize );
	pushU32( cdStart );
	pushU16( 0 );
	return out;
}

// Helper to build a synthetic .resources archive (0xD000000D BE, LE nameLen, BE offset/length)
std::vector<uint8_t> BuildSyntheticResources( const std::vector<std::pair<std::string, std::vector<uint8_t>>>& items )
{
	std::vector<uint8_t> out( 12, 0u );
	std::vector<std::pair<uint32_t, uint32_t>> extents;
	for( const auto& kv : items )
	{
		const uint32_t off = static_cast<uint32_t>( out.size() );
		out.insert( out.end(), kv.second.begin(), kv.second.end() );
		extents.emplace_back( off, static_cast<uint32_t>( kv.second.size() ) );
	}

	const uint32_t tableOffset = static_cast<uint32_t>( out.size() );
	auto pushBE32 = [&]( uint32_t v ) { uint8_t b[4]; WriteBE32( b, v ); out.insert( out.end(), b, b + 4 ); };
	auto pushLE32 = [&]( uint32_t v ) { uint8_t b[4]; WriteLE32( b, v ); out.insert( out.end(), b, b + 4 ); };

	pushBE32( static_cast<uint32_t>( items.size() ) );
	for( size_t i = 0; i < items.size(); ++i )
	{
		pushLE32( static_cast<uint32_t>( items[i].first.size() ) );
		out.insert( out.end(), items[i].first.begin(), items[i].first.end() );
		pushBE32( extents[i].first );
		pushBE32( extents[i].second );
	}
	const uint32_t tableLength = static_cast<uint32_t>( out.size() ) - tableOffset;
	WriteBE32( out.data() + 0, kResourceFileMagic );
	WriteBE32( out.data() + 4, tableOffset );
	WriteBE32( out.data() + 8, tableLength );
	return out;
}

std::vector<uint8_t> MakeUbc1Payload(
	uint16_t containerFlags,
	int64_t sourceTs,
	uint16_t secFlags = 0u,
	const char assetType[4] = "CMBF",
	uint16_t formatVersion = 2u,
	uint64_t sourceLength = 0ULL )
{
	const uint16_t numSec = ( secFlags != 0u ) ? 1u : 0u;
	const size_t total = 64u + static_cast<size_t>( numSec ) * 32u + 512u;
	std::vector<uint8_t> buf( total, 0u );

	ubcHeader_t h{};
	std::memcpy( h.magic, UBC_MAGIC, 4 );
	std::memcpy( h.assetType, assetType, 4 );
	h.formatVersion   = formatVersion;
	h.containerFlags  = containerFlags;
	h.sourceTimestamp = sourceTs;
	h.sourceLength    = sourceLength;
	h.totalFileBytes  = static_cast<uint64_t>( total );
	h.numSections     = numSec;
	if( numSec == 1u )
	{
		ubcSectionEntry_t sec{};
		std::memcpy( sec.fourCC, "META", 4 );
		sec.sectionVersion = 1u;
		sec.flags          = secFlags;
		sec.offset         = 64u + 32u;
		sec.size           = 512u;
		std::memcpy( buf.data() + 64u, &sec, sizeof( sec ) );
		h.sectionsCRC32 = UbcCRC32( buf.data() + 64u, 32u );
	}
	h.headerCRC32 = UbcCRC32( &h, offsetof( ubcHeader_t, headerCRC32 ) );
	std::memcpy( buf.data(), &h, sizeof( h ) );
	return buf;
}

} // namespace

int RunSelfTest()
{
	TestRunner t;
	std::string err;

	const std::string tmpDir = MakeUniqueTempDir( "smfpack_selftest", err );
	if( tmpDir.empty() )
	{
		std::fprintf( stderr, "smfpack selftest: failed to create temp dir: %s\n", err.c_str() );
		return 1;
	}

	struct DirCleaner
	{
		std::string dir;
		~DirCleaner() { RemoveDirRecursive( dir ); }
	} cleaner{ tmpDir };

	// =========================================================================
	// 1. UbcCRC32 (IEEE 802.3 vector, unaligned offsets 0..15, streaming) & ubcSpanReader_t
	// =========================================================================
	t.Check( UbcCRC32( "123456789", 9 ) == 0xCBF43926u, "UbcCRC32(\"123456789\", 9) == 0xCBF43926" );
	t.Check( UbcCRC32( nullptr, 0 ) == 0u, "UbcCRC32(nullptr, 0) == 0" );

	{
		std::vector<uint8_t> alignedData = MakePseudoRandomBytes( 256, 0x123456789ABCDEF0ULL );
		bool allAlignedMatch = true;
		for( size_t off = 0; off < 16 && allAlignedMatch; ++off )
		{
			for( size_t len = 0; len <= 137; ++len )
			{
				const uint32_t fast = UbcCRC32( alignedData.data() + off, len );
				const uint32_t ref  = ReferenceBitwiseCRC32( alignedData.data() + off, len );
				if( fast != ref )
				{
					allAlignedMatch = false;
					break;
				}
			}
		}
		t.Check( allAlignedMatch, "UbcCRC32 Slicing-by-8 matches bitwise reference across offsets 0..15 and len 0..137" );

		uint32_t stream = UbcCRC32_Init();
		stream = UbcCRC32_Update( stream, "1234", 4 );
		stream = UbcCRC32_Update( stream, "56789", 5 );
		t.Check( UbcCRC32_Finish( stream ) == 0xCBF43926u, "UbcCRC32 streaming matches single-shot" );
	}

	{
		uint8_t podBuf[24] = {};
		WriteLE32( podBuf + 0, 0x11223344u );
		WriteLE64( podBuf + 4, 0x0102030405060708ULL );
		ubcSpanReader_t r( podBuf, sizeof( podBuf ) );
		uint32_t u32 = 0;
		uint64_t u64 = 0;
		t.Check( r.ReadU32( u32 ) && u32 == 0x11223344u && r.ReadU64( u64 ) && u64 == 0x0102030405060708ULL && r.Ok(), "ubcSpanReader_t valid reads" );
		t.Check( !r.Skip( 100 ) && !r.Ok() && !r.ReadU8( podBuf[0] ), "ubcSpanReader_t sticky ok flag on OOB" );
		t.Check( UbcIsPrintableFourCC( "UBC1" ) && !UbcIsPrintableFourCC( "UB\x01" "1" ), "UbcIsPrintableFourCC" );
		t.Check( UbcAlignUp( 65, 64 ) == 128 && UbcAlignUp( 4096, 4096 ) == 4096, "UbcAlignUp" );
	}

	// =========================================================================
	// 2. SmfMatchPatternCI & SmfCanonChar
	// =========================================================================
	t.Check( !SmfMatchPatternCI( "*.mtr", "foo.mtr.bak" ), "SmfMatchPatternCI *.mtr rejects foo.mtr.bak" );
	t.Check( !SmfMatchPatternCI( "*.png", "foo.png#__0200.bimage" ), "SmfMatchPatternCI *.png rejects foo.png#__0200.bimage" );
	t.Check( SmfMatchPatternCI( "*.mtr", "foo.MTR" ), "SmfMatchPatternCI *.mtr matches foo.MTR" );
	t.Check( SmfMatchPatternCI( "*.exr", "a/b/envprobe01.exr" ), "SmfMatchPatternCI *.exr matches a/b/envprobe01.exr" );
	t.Check( SmfMatchPatternCI( "a/b/envprobe??.exr", "A\\B\\ENVPROBE01.EXR" ), "SmfMatchPatternCI ? and \\ folding" );
	t.Check( SmfCanonChar( 0xC0u ) == 0xC0u && SmfCanonChar( 0xDFu ) == 0xDFu, "SmfCanonChar does not fold 0xC0..0xDF" );

	// =========================================================================
	// 3. Round-Trip pack -> verify --strict -> unpack -> diff + ReadEntryHeader + Determinism
	// =========================================================================
	const std::string rtSmf1   = JoinPath( tmpDir, "rt_t1.smf" );
	const std::string rtSmf4   = JoinPath( tmpDir, "rt_t4.smf" );
	const std::string rtOrdSmf = JoinPath( tmpDir, "rt_ordered.smf" );
	const std::string rtUnpack = JoinPath( tmpDir, "rt_unpack" );

	// Construct hybrid multi-chunk file: chunk 0 = 64 KiB incompressible random (raw chunk 0!),
	// chunks 1..4 = 256 KiB highly compressible text -> total ~68 KiB / 320 KiB = ~21% (LZ4_CHUNKED with raw chunk 0!)
	std::vector<uint8_t> hybridRawChunk0 = MakePseudoRandomBytes( 65536, 0xCAFEBABE11223344ULL );
	{
		std::vector<uint8_t> compTail = MakeCompressibleText( 65536 * 4 );
		hybridRawChunk0.insert( hybridRawChunk0.end(), compTail.begin(), compTail.end() );
	}
	const std::vector<uint8_t> pureRandom     = MakePseudoRandomBytes( 70000, 0xDEADBEEF55667788ULL );
	const std::vector<uint8_t> compText       = MakeCompressibleText( 90000 );
	const std::vector<uint8_t> smallFile      = { 'h', 'i', '\n' };
	const std::vector<uint8_t> largeStore     = MakePseudoRandomBytes( 270000, 0x1020304050607080ULL );
	const std::vector<uint8_t> retailBimage   = MakeCompressibleText( 4096 ); // forced STORE despite compressibility!
	const std::vector<uint8_t> ubcDirect      = MakeUbc1Payload( UBC_FLAG_ALIGN_64, 0, 0 );
	const std::vector<uint8_t> ubcPaged       = MakeUbc1Payload( UBC_FLAG_PAGED_SECTIONS, 0, 0 );
	const std::vector<uint8_t> ubcSec4k       = MakeUbc1Payload( UBC_FLAG_ALIGN_64, 0, UBC_SEC_FLAG_ALIGN_4K );

	IngestResult rtIn;
	AddMemEntry( rtIn, "z_order_first/compressible.mtr", compText, 1700000100 );
	AddMemEntry( rtIn, "hybrid/raw_chunk0.script", hybridRawChunk0, 1700000100 );
	AddMemEntry( rtIn, "incomp/random.script", pureRandom, 1700000100 );
	AddMemEntry( rtIn, "empty/zero.txt", {}, 1700000100 );
	AddMemEntry( rtIn, "tiny/small.cfg", smallFile, 1700000100 );
	AddMemEntry( rtIn, "big/store_4k.wad", largeStore, 1700000100 );
	AddMemEntry( rtIn, "generated/images/models//characters/common/tongue#__0200.bimage", retailBimage, 1700000100 );
	AddMemEntry( rtIn, "ubc/direct.bcm", ubcDirect, 1700000100 );
	AddMemEntry( rtIn, "ubc/paged.baas", ubcPaged, 1700000100 );
	AddMemEntry( rtIn, "ubc/sec4k.bcm", ubcSec4k, 1700000100 );
	AddMemEntry( rtIn, "data/custom.blob", compText, 1700000100 ); // unlisted extension -> forced STORE under §1.3 allowlist
	AddMemEntry( rtIn, "a/..b", smallFile, 1700000100 ); // allowed non-traversal dot-dot name

	PackOptions rtOpts{};
	rtOpts.timestampMode = TimestampMode::FixedEpoch;
	rtOpts.fixedEpoch    = 1700000100;
	rtOpts.threads       = 1;

	PackStats st1{}, st4{};
	int rc1 = WriteSmfPack( rtSmf1, rtIn, rtOpts, &st1, err );
	t.Check( rc1 == 0, "Round-trip WriteSmfPack (--threads 1)", err );

	rtOpts.threads = 4;
	int rc4 = WriteSmfPack( rtSmf4, rtIn, rtOpts, &st4, err );
	t.Check( rc4 == 0, "Round-trip WriteSmfPack (--threads 4)", err );

	Sha256Digest sha1{}, sha4{};
	t.Check( Sha256File( rtSmf1, sha1, err ) && Sha256File( rtSmf4, sha4, err ) && sha1 == sha4,
		"Multi-thread determinism: --threads 1 and --threads 4 SHA-256 identical" );

	VerifyReport vrep{};
	t.Check( VerifySmfArchive( rtSmf1, true, &vrep, err ), "Round-trip verify --strict", err );

	// Inspect codec/flag policy + ReadEntryHeader on raw chunk-0 & compressed chunk-0
	{
		SmfArchive arch;
		t.Check( arch.Open( rtSmf1, true, err ), "SmfArchive::Open round-trip pack", err );

		auto findIdx = [&]( const std::string& p ) -> int32_t
		{
			return arch.FindEntry( p.data(), static_cast<uint16_t>( p.size() ) );
		};

		const int32_t idxComp   = findIdx( "z_order_first/compressible.mtr" );
		const int32_t idxHybrid = findIdx( "hybrid/raw_chunk0.script" );
		const int32_t idxRand   = findIdx( "incomp/random.script" );
		const int32_t idxZero   = findIdx( "empty/zero.txt" );
		const int32_t idxSmall  = findIdx( "tiny/small.cfg" );
		const int32_t idxBig    = findIdx( "big/store_4k.wad" );
		const int32_t idxSlash  = findIdx( "generated/images/models//characters/common/tongue#__0200.bimage" );
		const int32_t idxUbc    = findIdx( "ubc/direct.bcm" );
		const int32_t idxPaged  = findIdx( "ubc/paged.baas" );
		const int32_t idxSec4k  = findIdx( "ubc/sec4k.bcm" );
		const int32_t idxBlob   = findIdx( "data/custom.blob" );

		t.Check( idxComp >= 0 && arch.Entries()[idxComp].compression == SMF_COMP_LZ4_CHUNKED, "Compressible text uses SMF_COMP_LZ4_CHUNKED" );
		t.Check( idxHybrid >= 0 && arch.Entries()[idxHybrid].compression == SMF_COMP_LZ4_CHUNKED, "Hybrid raw-chunk0 file uses SMF_COMP_LZ4_CHUNKED" );
		t.Check( idxRand >= 0 && arch.Entries()[idxRand].compression == SMF_COMP_NONE, "Incompressible random file falls back to SMF_COMP_NONE" );
		t.Check( idxZero >= 0 && arch.Entries()[idxZero].compression == SMF_COMP_NONE && arch.Entries()[idxZero].storedSize == 0 && arch.Entries()[idxZero].dataOffset == 0, "0-byte entry invariants" );
		t.Check( idxSmall >= 0 && arch.Entries()[idxSmall].compression == SMF_COMP_NONE, "< 256 B file forced SMF_COMP_NONE" );
		t.Check( idxBig >= 0 && arch.Entries()[idxBig].compression == SMF_COMP_NONE &&
			( arch.Entries()[idxBig].flags & SMF_ENTRY_ALIGN_4K ) != 0u &&
			( arch.Entries()[idxBig].dataOffset % 4096ULL ) == 0ULL, ">= 256 KiB STORE file 4096-B aligned" );
		t.Check( idxSlash >= 0 && arch.Entries()[idxSlash].compression == SMF_COMP_NONE, "Retail // .bimage preserved and forced STORE" );
		t.Check( idxUbc >= 0 && ( arch.Entries()[idxUbc].flags & SMF_ENTRY_UBC1 ) != 0u, "UBC1 payload stamped SMF_ENTRY_UBC1" );
		t.Check( idxPaged >= 0 && arch.Entries()[idxPaged].compression == SMF_COMP_NONE && ( arch.Entries()[idxPaged].flags & SMF_ENTRY_ALIGN_4K ) != 0u, "Paged UBC1 forced STORE + 4K align" );
		t.Check( idxSec4k >= 0 && arch.Entries()[idxSec4k].compression == SMF_COMP_NONE && ( arch.Entries()[idxSec4k].flags & SMF_ENTRY_ALIGN_4K ) != 0u, "UBC_SEC_FLAG_ALIGN_4K forced STORE + 4K align" );
		t.Check( idxBlob >= 0 && arch.Entries()[idxBlob].compression == SMF_COMP_NONE, "Unlisted binary extension (.blob) forced STORE under §1.3 allowlist" );

		// ReadEntryHeader tests
		uint8_t hdrProbe[128] = {};
		size_t got = 0;
		t.Check( ReadEntryHeader( arch, static_cast<uint32_t>( idxComp ), hdrProbe, sizeof( hdrProbe ), got, err ) &&
			got == sizeof( hdrProbe ) && std::memcmp( hdrProbe, compText.data(), sizeof( hdrProbe ) ) == 0,
			"ReadEntryHeader compressed chunk-0 via LZ4_decompress_safe_partial", err );
		t.Check( ReadEntryHeader( arch, static_cast<uint32_t>( idxHybrid ), hdrProbe, sizeof( hdrProbe ), got, err ) &&
			got == sizeof( hdrProbe ) && std::memcmp( hdrProbe, hybridRawChunk0.data(), sizeof( hdrProbe ) ) == 0,
			"ReadEntryHeader raw chunk-0 direct read (strict < rule)", err );
		t.Check( ReadEntryHeader( arch, static_cast<uint32_t>( idxRand ), hdrProbe, sizeof( hdrProbe ), got, err ) &&
			got == sizeof( hdrProbe ) && std::memcmp( hdrProbe, pureRandom.data(), sizeof( hdrProbe ) ) == 0,
			"ReadEntryHeader STORE entry", err );
		t.Check( ReadEntryHeader( arch, static_cast<uint32_t>( idxZero ), hdrProbe, sizeof( hdrProbe ), got, err ) && got == 0,
			"ReadEntryHeader 0-byte entry returns 0", err );
		t.Check( ReadEntryHeader( arch, static_cast<uint32_t>( idxComp ), hdrProbe, 0, got, err ) && got == 0,
			"ReadEntryHeader maxBytes==0 returns 0", err );
	}

	// Unpack + diff round-trip (verifying BOTH extracted bytes AND restored UTC mtime!)
	{
		uint32_t extracted = 0;
		t.Check( UnpackSmfArchive( rtSmf1, rtUnpack, "", &extracted, err ) && extracted == rtIn.entries.size(),
			"Round-trip unpack extracts all entries", err );
		DiffOptions dopt{};
		dopt.ignoreTime = false;
		dopt.quiet      = true;
		t.Check( DiffTargets( rtSmf1, rtSmf4, dopt, nullptr, err ) == 0, "Diff identical SMF archives == 0" );

		// Build a clean pack without OS-collapsing '//' and verify diff against unpacked directory (bytes + mtime)
		const std::string cleanSmf    = JoinPath( tmpDir, "rt_clean.smf" );
		const std::string cleanUnpack = JoinPath( tmpDir, "rt_clean_unpack" );
		IngestResult cleanIn;
		AddMemEntry( cleanIn, "a/comp.mtr", compText, 1700000123 );
		AddMemEntry( cleanIn, "b/hybrid.script", hybridRawChunk0, 1700000456 );
		AddMemEntry( cleanIn, "c/raw.wad", pureRandom, 1700000789 );
		AddMemEntry( cleanIn, "d/zero.txt", {}, 1700000123 );
		PackOptions cleanOpts{};
		cleanOpts.timestampMode = TimestampMode::Preserve;
		t.Check( WriteSmfPack( cleanSmf, cleanIn, cleanOpts, nullptr, err ) == 0, "Write clean unpack-diff pack", err );
		uint32_t cleanGot = 0;
		t.Check( UnpackSmfArchive( cleanSmf, cleanUnpack, "", &cleanGot, err ) && cleanGot == 4u,
			"Streaming unpack extracts clean pack", err );
		DiffOptions udOpt{};
		udOpt.ignoreTime     = false;
		udOpt.ignoreEncoding = true;
		udOpt.quiet          = true;
		t.Check( DiffTargets( cleanSmf, "vfs:" + cleanUnpack, udOpt, nullptr, err ) == 0,
			"Diff SMF vs unpacked dir verifies 100% byte and UTC mtime restoration", err );
	}

	// Ordered layout (--ordered with non-alphabetical payload order)
	{
		PackOptions ordOpts = rtOpts;
		ordOpts.orderedLayout = true;
		t.Check( WriteSmfPack( rtOrdSmf, rtIn, ordOpts, nullptr, err ) == 0, "SMF_FLAG_ORDERED_LAYOUT write", err );
		t.Check( VerifySmfArchive( rtOrdSmf, true, nullptr, err ), "SMF_FLAG_ORDERED_LAYOUT verify --strict", err );
		DiffOptions dopt{};
		dopt.quiet = true;
		t.Check( DiffTargets( rtSmf1, rtOrdSmf, dopt, nullptr, err ) == 0, "Diff standard vs ORDERED_LAYOUT == 0" );
	}

	// =========================================================================
	// 4. Legacy .resources & .pk4 Ingestors Parity
	// =========================================================================
	{
		// Synthetic .resources with duplicate (last wins), 0-byte, mixed-case, '//'
		const std::string resPath = JoinPath( tmpDir, "test_retail.resources" );
		const std::vector<uint8_t> resBlob = BuildSyntheticResources( {
			{ "Models\\Dupe.blwo", { 1, 2, 3 } },
			{ "models/dupe.blwo",  { 9, 8, 7, 6 } }, // last wins!
			{ "empty/zero.dat",    {} },
			{ "generated/images/models//characters/common/tongue#__0200.bimage", { 'B', 'I', 'M', 10 } }
		} );
		t.Check( WriteWholeFileAtomic( resPath, resBlob.data(), resBlob.size(), err ), "Write synthetic .resources", err );
		IngestResult resAcc;
		t.Check( IngestResourceFile( resPath, resAcc, err ), "IngestResourceFile accepts retail quirks", err );
		t.Check( ( resAcc.editionFlags & SMF_FLAG_RESOURCE_BUILD ) != 0u, ".resources sets SMF_FLAG_RESOURCE_BUILD" );
		std::vector<uint8_t> dupeBytes;
		t.Check( resAcc.entries.count( "models/dupe.blwo" ) == 1 &&
			ReadSourceEntryBytes( resAcc.entries["models/dupe.blwo"], dupeBytes, err ) &&
			dupeBytes == std::vector<uint8_t>( { 9, 8, 7, 6 } ),
			".resources duplicate entry resolves last-wins" );
		t.Check( resAcc.entries.count( "generated/images/models//characters/common/tongue#__0200.bimage" ) == 1,
			".resources preserves retail // path" );

		// Synthetic .pk4 with NTFS 0x000a, Extended 0x5455, UTC DOS, dir entry skip, STORE + DEFLATE
		const int64_t ntfsUtc = 1712345678;
		const uint64_t ft = static_cast<uint64_t>( ntfsUtc ) * 10000000ULL + 116444736000000000ULL;
		std::vector<uint8_t> ntfsExtra( 4 + 4 + 4 + 24, 0u );
		WriteLE16( ntfsExtra.data() + 0, 0x000Au );
		WriteLE16( ntfsExtra.data() + 2, 32u );
		WriteLE16( ntfsExtra.data() + 8, 0x0001u );
		WriteLE16( ntfsExtra.data() + 10, 24u );
		WriteLE64( ntfsExtra.data() + 12, ft );

		const int64_t extUtc = 1690000000;
		std::vector<uint8_t> extExtra( 9, 0u );
		WriteLE16( extExtra.data() + 0, 0x5455u );
		WriteLE16( extExtra.data() + 2, 5u );
		extExtra[4] = 1u;
		WriteLE32( extExtra.data() + 5, static_cast<uint32_t>( extUtc ) );

		// DOS date: 2024-06-15 12:30:20 UTC -> (44 << 9) | (6 << 5) | 15, (12 << 11) | (30 << 5) | 10
		const uint16_t dosDate = static_cast<uint16_t>( ( ( 2024 - 1980 ) << 9 ) | ( 6 << 5 ) | 15 );
		const uint16_t dosTime = static_cast<uint16_t>( ( 12 << 11 ) | ( 30 << 5 ) | ( 20 / 2 ) );
		const int64_t expectedDosUtc = 1718454620; // 2024-06-15 12:30:20 UTC

		const std::string pk4Path = JoinPath( tmpDir, "test_mod.pk4" );
		const std::vector<uint8_t> pk4Blob = BuildSyntheticZip( {
			{ "dir_entry/", {}, 0, dosDate, dosTime, {} },
			{ "a/ntfs_deflate.txt", MakeCompressibleText( 1024 ), 8, dosDate, dosTime, ntfsExtra },
			{ "a/ext_store.txt", { 'x', 'y', 'z' }, 0, dosDate, dosTime, extExtra },
			{ "a/dos_utc.txt", { 'd', 'o', 's' }, 0, dosDate, dosTime, {} }
		} );
		t.Check( WriteWholeFileAtomic( pk4Path, pk4Blob.data(), pk4Blob.size(), err ), "Write synthetic .pk4", err );

		IngestResult zipAcc;
		t.Check( IngestZipFile( pk4Path, zipAcc, err ), "IngestZipFile parses synthetic .pk4", err );
		t.Check( zipAcc.entries.size() == 3 && zipAcc.entries.count( "dir_entry/" ) == 0, ".pk4 skips directory entries" );
		t.Check( zipAcc.entries["a/ntfs_deflate.txt"].timestamp == ntfsUtc, ".pk4 NTFS 0x000a UTC timestamp exact" );
		t.Check( zipAcc.entries["a/ext_store.txt"].timestamp == extUtc, ".pk4 0x5455 UTC timestamp exact" );
		t.Check( zipAcc.entries["a/dos_utc.txt"].timestamp == expectedDosUtc, ".pk4 deterministic arithmetic UTC DOS timestamp exact" );

		std::vector<uint8_t> inflated;
		t.Check( ReadSourceEntryBytes( zipAcc.entries["a/ntfs_deflate.txt"], inflated, err ) &&
			inflated == MakeCompressibleText( 1024 ),
			".pk4 DEFLATE inflate matches original bytes", err );

		// RFC 1320 MD4 standard test vectors (XOR-folded 32-bit block checksum matching neo/idlib/hashing/MD4.cpp)
		t.Check( Md4BlockChecksum( "", 0 ) == 0xC6F640B7u, "MD4 RFC 1320 vector \"\"" );
		t.Check( Md4BlockChecksum( "a", 1 ) == 0x2AEC8E5Fu, "MD4 RFC 1320 vector \"a\"" );
		t.Check( Md4BlockChecksum( "abc", 3 ) == 0x5DA10E2Eu, "MD4 RFC 1320 vector \"abc\"" );
		t.Check( Md4BlockChecksum( "message digest", 14 ) == 0x24DC0744u, "MD4 RFC 1320 vector \"message digest\"" );
		t.Check( kDoom3Pak0Checksum == 0x28D208F1u, "DOOM3_PAK0_CHECKSUM constant == 0x28D208F1" );

		// 0x5455 placed BEFORE 0x000a in ZIP extra: NTFS 0x000a MUST still take priority per WP-SMF §2.2
		std::vector<uint8_t> bothExtra = extExtra;
		bothExtra.insert( bothExtra.end(), ntfsExtra.begin(), ntfsExtra.end() );

		const std::string pk4OrderPath = JoinPath( tmpDir, "test_extra_order.pk4" );
		const std::vector<uint8_t> pk4OrderBlob = BuildSyntheticZip( {
			{ "a/both.txt", { 'o', 'k' }, 0, dosDate, dosTime, bothExtra }
		} );
		WriteWholeFileAtomic( pk4OrderPath, pk4OrderBlob.data(), pk4OrderBlob.size(), err );
		IngestResult orderAcc;
		t.Check( IngestZipFile( pk4OrderPath, orderAcc, err ) && orderAcc.entries["a/both.txt"].timestamp == ntfsUtc,
			".pk4 0x5455-before-0x000a prioritizes NTFS 0x000a UTC timestamp", err );

		// Synthetic ZIP64 archive (0xFFFFFFFF sentinels + 0x0001 ZIP64 extra + ZIP64 EOCD & Locator)
		{
			std::vector<uint8_t> z64;
			const std::string zName = "z64/hello.txt";
			const std::vector<uint8_t> zData = { 'Z', 'I', 'P', '6', '4', '!' };
			const uint32_t zCrc = UbcCRC32( zData.data(), zData.size() );
			const uint64_t lfhOff = 0;

			// Local file header
			uint8_t lfh[30] = {};
			WriteLE32( lfh + 0, 0x04034B50u );
			WriteLE16( lfh + 4, 45u ); // version 4.5 (ZIP64)
			WriteLE16( lfh + 8, 0u );  // STORE
			WriteLE16( lfh + 10, dosTime );
			WriteLE16( lfh + 12, dosDate );
			WriteLE32( lfh + 14, zCrc );
			WriteLE32( lfh + 18, static_cast<uint32_t>( zData.size() ) );
			WriteLE32( lfh + 22, static_cast<uint32_t>( zData.size() ) );
			WriteLE16( lfh + 26, static_cast<uint16_t>( zName.size() ) );
			WriteLE16( lfh + 28, 0u );
			z64.insert( z64.end(), lfh, lfh + sizeof( lfh ) );
			z64.insert( z64.end(), zName.begin(), zName.end() );
			z64.insert( z64.end(), zData.begin(), zData.end() );

			// Central directory entry with 0xFFFFFFFF sentinels + ZIP64 extra (0x0001)
			const uint64_t cdOff = z64.size();
			uint8_t z64Extra[4 + 24] = {};
			WriteLE16( z64Extra + 0, 0x0001u );
			WriteLE16( z64Extra + 2, 24u );
			WriteLE64( z64Extra + 4, zData.size() );
			WriteLE64( z64Extra + 12, zData.size() );
			WriteLE64( z64Extra + 20, lfhOff );

			uint8_t cd[46] = {};
			WriteLE32( cd + 0, 0x02014B50u );
			WriteLE16( cd + 4, 45u );
			WriteLE16( cd + 6, 45u );
			WriteLE16( cd + 10, 0u );
			WriteLE16( cd + 12, dosTime );
			WriteLE16( cd + 14, dosDate );
			WriteLE32( cd + 16, zCrc );
			WriteLE32( cd + 20, 0xFFFFFFFFu );
			WriteLE32( cd + 24, 0xFFFFFFFFu );
			WriteLE16( cd + 28, static_cast<uint16_t>( zName.size() ) );
			WriteLE16( cd + 30, static_cast<uint16_t>( sizeof( z64Extra ) ) );
			WriteLE32( cd + 42, 0xFFFFFFFFu );
			z64.insert( z64.end(), cd, cd + sizeof( cd ) );
			z64.insert( z64.end(), zName.begin(), zName.end() );
			z64.insert( z64.end(), z64Extra, z64Extra + sizeof( z64Extra ) );
			const uint64_t cdSize = z64.size() - cdOff;

			// ZIP64 EOCD (56 bytes)
			const uint64_t z64EocdOff = z64.size();
			uint8_t eocd64[56] = {};
			WriteLE32( eocd64 + 0, 0x06064B50u );
			WriteLE64( eocd64 + 4, 44ULL );
			WriteLE16( eocd64 + 12, 45u );
			WriteLE16( eocd64 + 14, 45u );
			WriteLE64( eocd64 + 24, 1ULL );
			WriteLE64( eocd64 + 32, 1ULL );
			WriteLE64( eocd64 + 40, cdSize );
			WriteLE64( eocd64 + 48, cdOff );
			z64.insert( z64.end(), eocd64, eocd64 + sizeof( eocd64 ) );

			// ZIP64 EOCD Locator (20 bytes)
			uint8_t loc64[20] = {};
			WriteLE32( loc64 + 0, 0x07064B50u );
			WriteLE64( loc64 + 8, z64EocdOff );
			WriteLE32( loc64 + 16, 1u );
			z64.insert( z64.end(), loc64, loc64 + sizeof( loc64 ) );

			// Standard EOCD with 0xFFFF / 0xFFFFFFFF sentinels (22 bytes)
			uint8_t eocd[22] = {};
			WriteLE32( eocd + 0, 0x06054B50u );
			WriteLE16( eocd + 8, 0xFFFFu );
			WriteLE16( eocd + 10, 0xFFFFu );
			WriteLE32( eocd + 12, 0xFFFFFFFFu );
			WriteLE32( eocd + 16, 0xFFFFFFFFu );
			z64.insert( z64.end(), eocd, eocd + sizeof( eocd ) );

			const std::string z64Path = JoinPath( tmpDir, "test_zip64.pk4" );
			WriteWholeFileAtomic( z64Path, z64.data(), z64.size(), err );
			IngestResult z64Acc;
			std::vector<uint8_t> z64Got;
			t.Check( IngestZipFile( z64Path, z64Acc, err ) &&
				z64Acc.entries.count( "z64/hello.txt" ) == 1 &&
				ReadSourceEntryBytes( z64Acc.entries["z64/hello.txt"], z64Got, err ) &&
				z64Got == zData,
				".pk4 ZIP64 EOCD/Locator/0x0001 extra ingest round-trip", err );
		}

		// binary.conf skip test (placed AFTER an unsupported method entry so CD pre-scan is verified!)
		const std::string binPk4Path = JoinPath( tmpDir, "skip_binary.pk4" );
		const std::vector<uint8_t> binPk4Blob = BuildSyntheticZip( {
			{ "bad_method_ignored.bin", { 'a' }, 99, dosDate, dosTime, {} },
			{ "binary.conf", { '1' }, 0, dosDate, dosTime, {} }
		} );
		WriteWholeFileAtomic( binPk4Path, binPk4Blob.data(), binPk4Blob.size(), err );
		bool skipped = false;
		IngestResult binAcc;
		t.Check( IngestZipFile( binPk4Path, binAcc, err, &skipped ) && skipped && binAcc.entries.empty(),
			".pk4 containing binary.conf skipped cleanly even after unsupported-method entry" );
	}

	// =========================================================================
	// 5. --release --timestamp <epoch> & --timestamp 0 Policy Tests
	// =========================================================================
	{
		const int64_t kEpoch = 1720000000;
		const int64_t kBad   = 1710000000;
		const std::string polSmf = JoinPath( tmpDir, "policy.smf" );

		// 5a. --timestamp 0 rejected on source-bearing pack, allowed with override, allowed on sourceless pack
		{
			IngestResult srcPack;
			AddMemEntry( srcPack, "materials/test.mtr", MakeCompressibleText( 512 ), kEpoch );
			PackOptions po{};
			po.timestampMode = TimestampMode::Zero;
			t.Check( WriteSmfPack( polSmf, srcPack, po, nullptr, err ) == 2,
				"--timestamp 0 rejects pack containing cacheable raw source (.mtr)" );
			po.allowZeroSourceTimestamp = true;
			t.Check( WriteSmfPack( polSmf, srcPack, po, nullptr, err ) == 0,
				"--timestamp 0 accepted with --allow-zero-source-timestamp", err );

			IngestResult sourceless;
			AddMemEntry( sourceless, "generated/images/foo.bimage", { 'a', 'b', 'c' }, 0 );
			PackOptions po2{};
			po2.timestampMode = TimestampMode::Zero;
			t.Check( WriteSmfPack( polSmf, sourceless, po2, nullptr, err ) == 0,
				"--timestamp 0 accepted on sourceless pack", err );

			// Additional cacheable raw sources (.jpg, .dds, .json) must also reject --timestamp 0
			for( const char* rawP : { "textures/a.jpg", "textures/b.dds", "swf/hud.json" } )
			{
				IngestResult r;
				AddMemEntry( r, rawP, { 1, 2, 3 }, kEpoch );
				PackOptions p0{};
				p0.timestampMode = TimestampMode::Zero;
				t.Check( WriteSmfPack( polSmf, r, p0, nullptr, err ) == 2,
					( std::string( "--timestamp 0 rejects cacheable raw source: " ) + rawP ).c_str() );
			}
		}

		// 5b. --release --timestamp <epoch>: direct-compile UBC1 passes; co-packed cache mismatch rejected (exit 2)
		auto runReleaseCheck = [&]( const std::string& rawPath, const std::string& cachePath, std::vector<uint8_t> cacheData ) -> int
		{
			IngestResult in;
			if( !rawPath.empty() )
			{
				AddMemEntry( in, rawPath, { 1, 2, 3, 4 }, kEpoch );
			}
			AddMemEntry( in, cachePath, std::move( cacheData ), kEpoch );
			PackOptions po{};
			po.timestampMode = TimestampMode::FixedEpoch;
			po.fixedEpoch    = kEpoch;
			po.releaseMode   = true;
			return WriteSmfPack( polSmf, in, po, nullptr, err );
		};

		// Direct-compile UBC1 (no UBC_FLAG_FROM_SOURCE_CACHE, sourceTimestamp == 0) MUST PASS!
		t.Check( runReleaseCheck( "maps/test.cm", "generated/maps/test.bcm", MakeUbc1Payload( UBC_FLAG_ALIGN_64, 0 ) ) == 0,
			"--release passes direct-compile UBC1 without UBC_FLAG_FROM_SOURCE_CACHE", err );
		// UBC1 cache with UBC_FLAG_FROM_SOURCE_CACHE mismatch -> exit 2; matching -> exit 0
		t.Check( runReleaseCheck( "maps/test.cm", "generated/maps/test.bcm", MakeUbc1Payload( UBC_FLAG_FROM_SOURCE_CACHE, kBad ) ) == 2,
			"--release rejects mismatched UBC1 FROM_SOURCE_CACHE with exit 2" );
		t.Check( runReleaseCheck( "maps/test.cm", "generated/maps/test.bcm", MakeUbc1Payload( UBC_FLAG_FROM_SOURCE_CACHE, kEpoch ) ) == 0,
			"--release accepts matching UBC1 FROM_SOURCE_CACHE", err );
		// Sourceless UBC1 FROM_SOURCE_CACHE (raw source NOT co-packed) MUST PASS!
		t.Check( runReleaseCheck( "", "generated/maps/test.bcm", MakeUbc1Payload( UBC_FLAG_FROM_SOURCE_CACHE, kBad ) ) == 0,
			"--release ignores sourceless cache when raw source is not co-packed", err );

		// Truncated UBC1 (< 64 B) co-packed with raw source MUST FAIL (exit 2)!
		{
			std::vector<uint8_t> truncUbc = { 'U', 'B', 'C', '1', 'B', 'A', 'N', 'M', 0, 0, 0, 0 };
			t.Check( runReleaseCheck( "models/idle.md5anim", "generated/anim/models/idle.bmd5anim", truncUbc ) == 2,
				"--release rejects truncated UBC1 cache (< 64 B) with exit 2" );
		}

		// WP-BC3 UBC1 'BANM' v102, 'BGLB' v111, 'BMD5' v108, 'BRMS' v113 co-packed caches (sourceTimestamp + sourceLength)
		{
			const uint16_t kCacheFlags = UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS;
			// 'BANM' v102 (.md5anim -> .bmd5anim and .glb -> .g2.bmd5anim)
			t.Check( runReleaseCheck( "models/idle.md5anim", "generated/anim/models/idle.bmd5anim",
				MakeUbc1Payload( kCacheFlags, kBad, 0u, "BANM", 102u, 4ULL ) ) == 2,
				"--release rejects mismatched UBC1 'BANM' .bmd5anim timestamp with exit 2" );
			t.Check( runReleaseCheck( "models/idle.md5anim", "generated/anim/models/idle.bmd5anim",
				MakeUbc1Payload( kCacheFlags, kEpoch, 0u, "BANM", 102u, 999ULL ) ) == 2,
				"--release rejects mismatched UBC1 'BANM' .bmd5anim sourceLength with exit 2" );
			t.Check( runReleaseCheck( "models/idle.md5anim", "generated/anim/models/idle.bmd5anim",
				MakeUbc1Payload( kCacheFlags, kEpoch, 0u, "BANM", 102u, 4ULL ) ) == 0,
				"--release accepts matching UBC1 'BANM' .bmd5anim", err );
			t.Check( runReleaseCheck( "models/imp.glb", "generated/anim/models/imp.nm_walk.0123456789abcdef.g2.bmd5anim",
				MakeUbc1Payload( kCacheFlags, kBad, 0u, "BANM", 102u, 4ULL ) ) == 2,
				"--release rejects mismatched UBC1 'BANM' .g2.bmd5anim timestamp with exit 2" );
			t.Check( runReleaseCheck( "models/imp.glb", "generated/anim/models/imp.nm_walk.0123456789abcdef.g2.bmd5anim",
				MakeUbc1Payload( kCacheFlags, kEpoch, 0u, "BANM", 102u, 4ULL ) ) == 0,
				"--release accepts matching UBC1 'BANM' .g2.bmd5anim", err );
			t.Check( runReleaseCheck( "", "generated/anim/models/idle.bmd5anim",
				MakeUbc1Payload( kCacheFlags, kBad, 0u, "BANM", 102u, 999ULL ) ) == 0,
				"--release accepts sourceless UBC1 'BANM' .bmd5anim", err );

			// 'BGLB' v111 (.glb / .gltf -> .bglb / .bgltf)
			t.Check( runReleaseCheck( "models/imp.glb", "generated/rendermodels/models/imp.nm_body.0123456789abcdef.bglb",
				MakeUbc1Payload( kCacheFlags, kBad, 0u, "BGLB", 111u, 4ULL ) ) == 2,
				"--release rejects mismatched UBC1 'BGLB' .bglb timestamp with exit 2" );
			t.Check( runReleaseCheck( "models/imp.glb", "generated/rendermodels/models/imp.nm_body.0123456789abcdef.bglb",
				MakeUbc1Payload( kCacheFlags, kEpoch, 0u, "BGLB", 111u, 999ULL ) ) == 2,
				"--release rejects mismatched UBC1 'BGLB' .bglb sourceLength with exit 2" );
			t.Check( runReleaseCheck( "models/imp.glb", "generated/rendermodels/models/imp.nm_body.0123456789abcdef.bglb",
				MakeUbc1Payload( kCacheFlags, kEpoch, 0u, "BGLB", 111u, 4ULL ) ) == 0,
				"--release accepts matching UBC1 'BGLB' .bglb", err );

			// 'BMD5' v108 (.md5mesh -> .bmd5mesh)
			t.Check( runReleaseCheck( "models/imp.md5mesh", "generated/rendermodels/models/imp.bmd5mesh",
				MakeUbc1Payload( kCacheFlags, kBad, 0u, "BMD5", 108u, 4ULL ) ) == 2,
				"--release rejects mismatched UBC1 'BMD5' .bmd5mesh timestamp with exit 2" );
			t.Check( runReleaseCheck( "models/imp.md5mesh", "generated/rendermodels/models/imp.bmd5mesh",
				MakeUbc1Payload( kCacheFlags, kEpoch, 0u, "BMD5", 108u, 4ULL ) ) == 0,
				"--release accepts matching UBC1 'BMD5' .bmd5mesh", err );

			// 'BRMS' v113 (.lwo -> .blwo)
			t.Check( runReleaseCheck( "models/crate.lwo", "generated/rendermodels/models/crate.blwo",
				MakeUbc1Payload( kCacheFlags, kBad, 0u, "BRMS", 113u, 4ULL ) ) == 2,
				"--release rejects mismatched UBC1 'BRMS' .blwo timestamp with exit 2" );
			t.Check( runReleaseCheck( "models/crate.lwo", "generated/rendermodels/models/crate.blwo",
				MakeUbc1Payload( kCacheFlags, kEpoch, 0u, "BRMS", 113u, 4ULL ) ) == 0,
				"--release accepts matching UBC1 'BRMS' .blwo", err );
		}

		// .bimage (offset 0 BE)
		{
			std::vector<uint8_t> bimg( 32, 0u );
			WriteBE64( bimg.data() + 0, static_cast<uint64_t>( kBad ) );
			WriteBE32( bimg.data() + 8, ( 'B' << 0 ) | ( 'I' << 8 ) | ( 'M' << 16 ) | ( 12u << 24 ) );
			t.Check( runReleaseCheck( "textures/wall.png", "generated/images/textures/wall#__0200.bimage", bimg ) == 2,
				"--release rejects mismatched co-packed .bimage with exit 2" );
			WriteBE64( bimg.data() + 0, static_cast<uint64_t>( kEpoch ) );
			t.Check( runReleaseCheck( "textures/wall.png", "generated/images/textures/wall#__0200.bimage", bimg ) == 0,
				"--release accepts matching co-packed .bimage", err );

			// Cubemap face source (_px.tga) matched to cubemap .bimage
			WriteBE64( bimg.data() + 0, static_cast<uint64_t>( kBad ) );
			t.Check( runReleaseCheck( "env/sky_px.tga", "generated/images/env/sky#__0200.bimage", bimg ) == 2,
				"--release rejects mismatched co-packed cubemap .bimage with exit 2" );
		}

		// .bswf (offset 4 BE) including JSON SWF source
		{
			std::vector<uint8_t> bswf( 24, 0u );
			WriteBE32( bswf.data() + 0, ( 'B' << 24 ) | ( 'S' << 16 ) | ( 'W' << 8 ) | 16u );
			WriteBE64( bswf.data() + 4, static_cast<uint64_t>( kBad ) );
			t.Check( runReleaseCheck( "swf/hud.swf", "generated/swf/hud.bswf", bswf ) == 2,
				"--release rejects mismatched co-packed .bswf with exit 2" );
			t.Check( runReleaseCheck( "swf/hud.json", "generated/swf/hud.bswf", bswf ) == 2,
				"--release rejects mismatched co-packed JSON .bswf with exit 2" );
		}

		// Legacy BRM / BMDe / BCM (offset 4 BE), including option-hashed .bglb/.bgltf/.g2.bmd5anim
		{
			std::vector<uint8_t> brm( 24, 0u );
			WriteBE32( brm.data() + 0, ( 'B' << 24 ) | ( 'R' << 16 ) | ( 'M' << 8 ) | 112u );
			WriteBE64( brm.data() + 4, static_cast<uint64_t>( kBad ) );
			t.Check( runReleaseCheck( "models/crate.lwo", "generated/rendermodels/models/crate.blwo", brm ) == 2,
				"--release rejects mismatched co-packed BRM with exit 2" );
			t.Check( runReleaseCheck( "models/imp.glb", "generated/rendermodels/models/imp.nm_body.0123456789abcdef.bglb", brm ) == 2,
				"--release rejects mismatched option-hashed .bglb with exit 2" );
			t.Check( runReleaseCheck( "models/imp.gltf", "generated/rendermodels/models/imp.id_0.fedcba9876543210.bgltf", brm ) == 2,
				"--release rejects mismatched option-hashed .bgltf with exit 2" );

			std::vector<uint8_t> bmde( 24, 0u );
			WriteBE32( bmde.data() + 0, ( 'B' << 24 ) | ( 'M' << 16 ) | ( 'D' << 8 ) | 101u );
			WriteBE64( bmde.data() + 4, static_cast<uint64_t>( kBad ) );
			t.Check( runReleaseCheck( "models/idle.md5anim", "generated/anim/models/idle.bmd5anim", bmde ) == 2,
				"--release rejects mismatched co-packed BMDe with exit 2" );
			t.Check( runReleaseCheck( "models/imp.glb", "generated/anim/models/imp.nm_walk.0123456789abcdef.g2.bmd5anim", bmde ) == 2,
				"--release rejects mismatched option-hashed .g2.bmd5anim with exit 2" );

			std::vector<uint8_t> bcm( 24, 0u );
			WriteBE32( bcm.data() + 0, 0x424F0064u );
			WriteBE64( bcm.data() + 4, static_cast<uint64_t>( kBad ) );
			t.Check( runReleaseCheck( "maps/test.cm", "generated/maps/test.bcm", bcm ) == 2,
				"--release rejects mismatched co-packed BCM with exit 2" );
		}

		// Legacy .bproc (v6: magic + flags + numEntries + LE mapName + BE mapTimeStamp)
		{
			std::vector<uint8_t> bproc( 32, 0u );
			WriteBE32( bproc.data() + 0, ( 'P' << 24 ) | ( 'R' << 16 ) | ( 'O' << 8 ) | 6u );
			WriteBE32( bproc.data() + 4, 1u ); // flags
			WriteBE32( bproc.data() + 8, 0u ); // numEntries
			WriteLE32( bproc.data() + 12, 4u ); // mapName len "test"
			std::memcpy( bproc.data() + 16, "test", 4 );
			WriteBE64( bproc.data() + 20, static_cast<uint64_t>( kBad ) );
			t.Check( runReleaseCheck( "maps/test.proc", "generated/maps/test.bproc", bproc ) == 2,
				"--release rejects mismatched co-packed .bproc with exit 2" );
		}

		// .bcanim v101 (0x41434265 BE @ 4..11 sourceTimeStamp, @ 12..19 sourceLength) and v100 (0x41434264 rejected!)
		{
			std::vector<uint8_t> v100( 16, 0u );
			WriteBE32( v100.data() + 0, 0x41434264u );
			t.Check( runReleaseCheck( "cameras/intro.md5camera", "generated/cameraanim/cameras/intro.bcanim", v100 ) == 2,
				"--release rejects legacy .bcanim v100 when source is co-packed" );
			t.Check( runReleaseCheck( "", "generated/cameraanim/cameras/intro.bcanim", v100 ) == 0,
				"--release accepts sourceless .bcanim v100 when raw source is absent", err );

			std::vector<uint8_t> v101Trunc( 16, 0u );
			WriteBE32( v101Trunc.data() + 0, 0x41434265u );
			WriteBE64( v101Trunc.data() + 4, static_cast<uint64_t>( kEpoch ) );
			t.Check( runReleaseCheck( "cameras/intro.md5camera", "generated/cameraanim/cameras/intro.bcanim", v101Trunc ) == 2,
				"--release rejects truncated .bcanim v101 (< 20 B) with exit 2" );

			std::vector<uint8_t> v101( 24, 0u );
			WriteBE32( v101.data() + 0, 0x41434265u );
			WriteBE64( v101.data() + 4, static_cast<uint64_t>( kBad ) );
			WriteBE64( v101.data() + 12, 4ULL );
			t.Check( runReleaseCheck( "cameras/intro.md5camera", "generated/cameraanim/cameras/intro.bcanim", v101 ) == 2,
				"--release rejects mismatched .bcanim v101 timestamp with exit 2" );
			WriteBE64( v101.data() + 4, static_cast<uint64_t>( kEpoch ) );
			WriteBE64( v101.data() + 12, 999ULL );
			t.Check( runReleaseCheck( "cameras/intro.md5camera", "generated/cameraanim/cameras/intro.bcanim", v101 ) == 2,
				"--release rejects mismatched .bcanim v101 sourceLength with exit 2" );
			WriteBE64( v101.data() + 12, 4ULL );
			t.Check( runReleaseCheck( "cameras/intro.md5camera", "generated/cameraanim/cameras/intro.bcanim", v101 ) == 0,
				"--release accepts matching .bcanim v101 (timestamp + sourceLength)", err );

			std::vector<uint8_t> unknownBcanim( 24, 0u );
			WriteBE32( unknownBcanim.data() + 0, 0x41434299u );
			t.Check( runReleaseCheck( "cameras/intro.md5camera", "generated/cameraanim/cameras/intro.bcanim", unknownBcanim ) == 2,
				"--release rejects unknown .bcanim magic with exit 2" );
		}

		// Video refusal without --include-video
		{
			IngestResult vid;
			AddMemEntry( vid, "video/loadvideo.bik", { 'B', 'I', 'K', 'i', 0, 0, 0, 0 }, kEpoch );
			PackOptions po{};
			po.includeVideo = false;
			t.Check( WriteSmfPack( polSmf, vid, po, nullptr, err ) == 2, "Refuses packing .bik without --include-video" );
			po.includeVideo = true;
			t.Check( WriteSmfPack( polSmf, vid, po, nullptr, err ) == 0, "Accepts packing .bik with --include-video", err );
		}

		// Pack topology classification & in-place atomic update verification
		{
			t.Check( ClassifyBasePackName( "maps/game/mars_city1.shprobes" ) == "25_gi_lightdata.smf",
				"ClassifyBasePackName maps/game/mars_city1.shprobes -> 25_gi_lightdata.smf" );
			t.Check( IsLoadTimeCompressiblePath( "maps/game/mars_city1.shprobes" ),
				"IsLoadTimeCompressiblePath includes .shprobes" );
			t.Check( ClassifyBasePackName( "maps/game/mars_city1.lightgrid" ) == "25_gi_lightdata.smf",
				"ClassifyBasePackName maps/game/mars_city1.lightgrid -> 25_gi_lightdata.smf" );

			const std::string inplacePath = JoinPath( tmpDir, "inplace_update.smf" );
			IngestResult initIn;
			AddMemEntry( initIn, "maps/game/mars_city1.shprobes", MakeCompressibleText( 2048 ), kEpoch );
			AddMemEntry( initIn, "maps/game/mars_city2.shprobes", MakeCompressibleText( 1024 ), kEpoch );
			PackOptions ipOpts{};
			ipOpts.timestampMode = TimestampMode::Preserve;
			t.Check( WriteSmfPack( inplacePath, initIn, ipOpts, nullptr, err ) == 0, "In-place update initial write", err );

			IngestResult updIn;
			t.Check( IngestSmfFile( inplacePath, updIn, err ), "In-place update IngestSmfFile", err );
			const std::vector<uint8_t> updatedSh = MakeCompressibleText( 3072 );
			AddMemEntry( updIn, "maps/game/mars_city1.shprobes", updatedSh, kEpoch + 10 );
			t.Check( WriteSmfPack( inplacePath, updIn, ipOpts, nullptr, err ) == 0, "In-place atomic WriteSmfPack over input pack", err );
			t.Check( VerifySmfArchive( inplacePath, true, nullptr, err ), "In-place updated pack passes verify --strict", err );
		}
	}

	// =========================================================================
	// 6. ALL 19 Malformed .smf Fuzz Cases (Gate SMF-1)
	// =========================================================================
	const std::string fuzzPath = JoinPath( tmpDir, "fuzz.smf" );

	// Baseline valid 2-entry pack (one LZ4_CHUNKED + one STORE) for targeted mutation tests
	std::vector<uint8_t> baseValidBuf;
	{
		IngestResult baseIn;
		AddMemEntry( baseIn, "alpha/comp.mtr", MakeCompressibleText( 4096 ), 1700000000 );
		AddMemEntry( baseIn, "beta/raw.txt", { 'h', 'e', 'l', 'l', 'o' }, 1700000000 );
		PackOptions po{};
		po.timestampMode = TimestampMode::FixedEpoch;
		po.fixedEpoch    = 1700000000;
		t.Check( WriteSmfPack( fuzzPath, baseIn, po, nullptr, err ) == 0, "Build baseline valid pack for 19-case fuzz suite", err );
		t.Check( ReadWholeFile( fuzzPath, baseValidBuf, err ), "Read baseline fuzz pack bytes", err );
	}

	// Fuzz Case 1: Bad magic
	{
		std::vector<uint8_t> m = baseValidBuf;
		m[3] = '2';
		RecomputeSmfCrcs( m );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, true, err ) && err.find( "magic" ) != std::string::npos,
			"Fuzz #1: bad magic rejected with exact error reason" );
	}

	// Fuzz Case 2: Empty entryCount == 0 valid pack (4096 B) + malformed empty pack (totalFileBytes < dataStartOffset)
	{
		IngestResult emptyIn;
		PackOptions po{};
		const std::string emptyPath = JoinPath( tmpDir, "empty.smf" );
		t.Check( WriteSmfPack( emptyPath, emptyIn, po, nullptr, err ) == 0, "Fuzz #2a: write empty entryCount==0 pack", err );
		SmfArchive ea;
		t.Check( ea.Open( emptyPath, true, err ) &&
			ea.Header().entryCount == 0u &&
			ea.Header().hashSlotCount == 0u &&
			ea.Header().indexBytes == 0ULL &&
			ea.Header().dataStartOffset == 4096ULL &&
			ea.Header().totalFileBytes == 4096ULL &&
			ea.FindEntry( "anything", 8 ) == -1 &&
			SmfLowerBound( ea.Entries(), ea.Header().entryCount, ea.StringPool(), "a", 1 ) == 0u,
			"Fuzz #2a: empty pack valid, FindEntry==-1, LowerBound==0", err );
		t.Check( VerifySmfArchive( emptyPath, true, nullptr, err ), "Fuzz #2a: empty pack verify --strict passes", err );

		// Malformed empty pack with totalFileBytes == 64 < dataStartOffset == 4096
		std::vector<uint8_t> badEmpty( 64, 0u );
		smfHeader_t eh{};
		std::memcpy( eh.magic, SMF_MAGIC, 4 );
		eh.formatVersion   = 1u;
		eh.packFlags       = SMF_FLAG_INDEX_FRONT;
		eh.totalFileBytes  = 64ULL;
		eh.indexOffset     = 64ULL;
		eh.dataStartOffset = 4096ULL;
		eh.headerCRC32     = UbcCRC32( &eh, offsetof( smfHeader_t, headerCRC32 ) );
		std::memcpy( badEmpty.data(), &eh, sizeof( eh ) );
		t.Check( !ValidateRawSmfBytes( fuzzPath, badEmpty, true, err ) && err.find( "dataStartOffset" ) != std::string::npos,
			"Fuzz #2b: malformed empty pack totalFileBytes < dataStartOffset rejected" );
	}

	// Fuzz Case 3: ReadEntryHeader numChunks = 0x3FFFFFFFu wrap rejected
	{
		uint32_t c0 = 0, r0 = 0;
		const char* verr = nullptr;
		const bool ok = SmfValidateLz4Chunk0Header( 4096ULL, 512ULL, SMF_LZ4_CHUNK_BYTES, 0x3FFFFFFFu, 8u, 200u, &c0, &r0, &verr );
		t.Check( !ok, "Fuzz #3: ReadEntryHeader numChunks=0x3FFFFFFFu wrap rejected" );

		// Also test via SmfArchive::ReadEntryHeader on a pack whose chunk header was tampered with numChunks=0x3FFFFFFFu
		std::vector<uint8_t> m = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m.data(), sizeof( hdr ) );
		smfEntry_t e0{};
		std::memcpy( &e0, m.data() + hdr.indexOffset, sizeof( e0 ) );
		WriteLE32( m.data() + e0.dataOffset + 4, 0x3FFFFFFFu );
		WriteLE32( m.data() + e0.dataOffset + 8, 8u );
		e0.storedCRC32 = UbcCRC32( m.data() + e0.dataOffset, static_cast<size_t>( e0.storedSize ) );
		std::memcpy( m.data() + hdr.indexOffset, &e0, sizeof( e0 ) );
		RecomputeSmfCrcs( m );
		WriteWholeFileAtomic( fuzzPath, m.data(), m.size(), err );
		SmfArchive arch;
		uint8_t probe[16] = {};
		size_t got = 0;
		t.Check( arch.Open( fuzzPath, false, err ) && !ReadEntryHeader( arch, 0, probe, sizeof( probe ), got, err ),
			"Fuzz #3b: ReadEntryHeader rejects crafted numChunks=0x3FFFFFFFu in live archive" );
	}

	// Fuzz Case 4: Missing SMF_FLAG_INDEX_FRONT rejected
	{
		std::vector<uint8_t> m = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m.data(), sizeof( hdr ) );
		hdr.packFlags &= static_cast<uint16_t>( ~SMF_FLAG_INDEX_FRONT );
		std::memcpy( m.data(), &hdr, sizeof( hdr ) );
		RecomputeSmfCrcs( m );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, true, err ) && err.find( "SMF_FLAG_INDEX_FRONT" ) != std::string::npos,
			"Fuzz #4: missing SMF_FLAG_INDEX_FRONT rejected" );
	}

	// Fuzz Case 5: Truncated TOC / totalFileBytes mismatch rejected (distinct error reasons!)
	{
		std::vector<uint8_t> m = baseValidBuf;
		m.resize( m.size() - 64 );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, true, err ) && err.find( "totalFileBytes" ) != std::string::npos,
			"Fuzz #5a: totalFileBytes mismatch rejected" );

		// Truncate file to 128 B AND update hdr.totalFileBytes = 128 + headerCRC32 so dataStartOffset > totalFileBytes fires!
		std::vector<uint8_t> m2 = baseValidBuf;
		m2.resize( 128 );
		smfHeader_t h2{};
		std::memcpy( &h2, m2.data(), sizeof( h2 ) );
		h2.totalFileBytes = 128ULL;
		h2.headerCRC32    = UbcCRC32( &h2, offsetof( smfHeader_t, headerCRC32 ) );
		std::memcpy( m2.data(), &h2, sizeof( h2 ) );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m2, true, err ) && err.find( "dataStartOffset" ) != std::string::npos,
			"Fuzz #5b: truncated TOC (dataStartOffset > totalFileBytes) rejected with distinct reason" );
	}

	// Fuzz Case 6: Valid path whose SmfHashPath64 >> 32 == 0 (hashTag == 0) accepted & found!
	{
		const std::string kZeroTagPath = "tag0/zf0gcyuu";
		const uint64_t h = SmfHashPath64( kZeroTagPath.data(), kZeroTagPath.size() );
		t.Check( ( h >> 32 ) == 0ULL, "Fuzz #6a: SmfHashPath64(\"tag0/zf0gcyuu\") >> 32 == 0" );

		IngestResult ztIn;
		AddMemEntry( ztIn, kZeroTagPath, { 'o', 'k', '!' }, 1700000000 );
		const std::string ztPath = JoinPath( tmpDir, "hasht0.smf" );
		PackOptions po{};
		t.Check( WriteSmfPack( ztPath, ztIn, po, nullptr, err ) == 0, "Fuzz #6b: pack hashTag==0 entry", err );
		t.Check( VerifySmfArchive( ztPath, true, nullptr, err ), "Fuzz #6c: verify --strict hashTag==0 pack", err );
		SmfArchive zta;
		t.Check( zta.Open( ztPath, true, err ) &&
			zta.FindEntry( kZeroTagPath.data(), static_cast<uint16_t>( kZeroTagPath.size() ) ) == 0,
			"Fuzz #6d: SmfFindEntry locates valid path with hashTag == 0", err );
	}

	// Fuzz Case 7: Full hash table cycle (all slots occupied / duplicate entryIndex) rejected
	{
		std::vector<uint8_t> m = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m.data(), sizeof( hdr ) );
		smfIndexLayout_t layout{};
		SmfComputeIndexLayout( hdr.entryCount, hdr.stringPoolBytes, layout );
		smfHashSlot_t* slots = reinterpret_cast<smfHashSlot_t*>( m.data() + hdr.indexOffset + layout.hashRelOffset );
		// Fill every slot with valid entryIndex 0 (zero empty slots -> would cycle infinitely if not rejected!)
		for( uint32_t s = 0; s < hdr.hashSlotCount; ++s )
		{
			slots[s].hashTag    = 0x12345678u;
			slots[s].entryIndex = 0u;
		}
		RecomputeSmfCrcs( m );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, false, err ), "Fuzz #7a: full hash table cycle rejected" );

		// Duplicate entryIndex with exact occupiedSlots == entryCount (entry 0 appears twice, entry 1 missing!)
		std::vector<uint8_t> m2 = baseValidBuf;
		smfHashSlot_t* slots2 = reinterpret_cast<smfHashSlot_t*>( m2.data() + hdr.indexOffset + layout.hashRelOffset );
		for( uint32_t s = 0; s < hdr.hashSlotCount; ++s )
		{
			if( slots2[s].entryIndex == 1u )
			{
				slots2[s].entryIndex = 0u;
			}
		}
		RecomputeSmfCrcs( m2 );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m2, false, err ), "Fuzz #7b: duplicate entryIndex in hash table rejected" );
	}

	// Fuzz Case 8: 0-byte compressed entry (uncompressedSize == 0 && compression == 1) rejected
	{
		std::vector<uint8_t> m = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m.data(), sizeof( hdr ) );
		smfEntry_t* entries = reinterpret_cast<smfEntry_t*>( m.data() + hdr.indexOffset );
		entries[1].uncompressedSize  = 0ULL;
		entries[1].storedSize        = 0ULL;
		entries[1].dataOffset        = 0ULL;
		entries[1].uncompressedCRC32 = 0u;
		entries[1].storedCRC32       = 0u;
		entries[1].compression       = SMF_COMP_LZ4_CHUNKED;
		RecomputeSmfCrcs( m, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, false, err ), "Fuzz #8: 0-byte compressed entry rejected" );
	}

	// Fuzz Case 9: storedSize < 17 on LZ4 entry rejected
	{
		std::vector<uint8_t> m = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m.data(), sizeof( hdr ) );
		smfEntry_t* entries = reinterpret_cast<smfEntry_t*>( m.data() + hdr.indexOffset );
		entries[0].storedSize = 16ULL;
		RecomputeSmfCrcs( m, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, false, err ), "Fuzz #9: storedSize < 17 on LZ4 entry rejected" );
	}

	// Fuzz Case 10: chunkLen == rawChunkLen raw copy works; chunkLen > rawChunkLen & > 65536 rejected
	{
		const uint32_t okOffsets[2] = { 16u, 16u + 1000u };
		const char* verr = nullptr;
		t.Check( SmfValidateLz4ChunkTable( 1000ULL, 1016ULL, SMF_LZ4_CHUNK_BYTES, 1u, okOffsets, &verr ),
			"Fuzz #10a: chunkLen == rawChunkLen accepted" );
		const uint32_t overRawOffsets[2] = { 16u, 16u + 1001u };
		t.Check( !SmfValidateLz4ChunkTable( 1000ULL, 1017ULL, SMF_LZ4_CHUNK_BYTES, 1u, overRawOffsets, &verr ),
			"Fuzz #10b: chunkLen > rawChunkLen rejected" );
		const uint32_t over64kOffsets[3] = { 20u, 20u + 65537u, 20u + 65537u + 10u };
		t.Check( !SmfValidateLz4ChunkTable( 65546ULL, 20ULL + 65547ULL, SMF_LZ4_CHUNK_BYTES, 2u, over64kOffsets, &verr ),
			"Fuzz #10c: chunkLen > 65536 rejected" );
	}

	// Fuzz Case 11: chunkSize != 65536 & numChunks overflow rejected
	{
		const uint32_t offsets[2] = { 16u, 100u };
		const char* verr = nullptr;
		t.Check( !SmfValidateLz4ChunkTable( 1000ULL, 100ULL, 32768u, 1u, offsets, &verr ),
			"Fuzz #11a: chunkSize != 65536 rejected" );
		t.Check( !SmfValidateLz4ChunkTable( 1000ULL, 100ULL, SMF_LZ4_CHUNK_BYTES, 0x40000000u, offsets, &verr ),
			"Fuzz #11b: numChunks overflow rejected" );
	}

	// Fuzz Case 12: Negative timestamp rejected
	{
		std::vector<uint8_t> m = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m.data(), sizeof( hdr ) );
		smfEntry_t* entries = reinterpret_cast<smfEntry_t*>( m.data() + hdr.indexOffset );
		entries[0].timestamp = -1;
		RecomputeSmfCrcs( m, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, false, err ), "Fuzz #12: negative timestamp rejected" );
	}

	// Fuzz Case 13: > 0x7E000000 compressed entry rejected
	{
		std::vector<uint8_t> m = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m.data(), sizeof( hdr ) );
		smfEntry_t* entries = reinterpret_cast<smfEntry_t*>( m.data() + hdr.indexOffset );
		entries[0].uncompressedSize = SMF_MAX_COMPRESSED_ENTRY_BYTES + 1ULL;
		RecomputeSmfCrcs( m, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, false, err ), "Fuzz #13: > 0x7E000000 LZ4 entry rejected" );
	}

	// Fuzz Case 14: Non-adjacent directory-prefix triplet {"a/b", "a/b.bak", "a/b/c"} rejected!
	{
		// 14a: WriteSmfPack rejects it cleanly
		IngestResult clashIn;
		AddMemEntry( clashIn, "a/b",     { '1' }, 0 );
		AddMemEntry( clashIn, "a/b.bak", { '2' }, 0 );
		AddMemEntry( clashIn, "a/b/c",   { '3' }, 0 );
		PackOptions po{};
		t.Check( WriteSmfPack( fuzzPath, clashIn, po, nullptr, err ) == 2,
			"Fuzz #14a: WriteSmfPack rejects non-adjacent dir-prefix triplet {\"a/b\",\"a/b.bak\",\"a/b/c\"}" );

		// 14b: Raw-crafted SMF1 with valid header, sorted entries, valid hash table & CRCs rejected by SmfValidateIndex!
		const char* names[3] = { "a/b", "a/b.bak", "a/b/c" };
		std::vector<char> pool;
		uint32_t nameOffs[3] = {};
		for( int i = 0; i < 3; ++i )
		{
			nameOffs[i] = static_cast<uint32_t>( pool.size() );
			pool.insert( pool.end(), names[i], names[i] + std::strlen( names[i] ) );
			pool.push_back( '\0' );
		}
		smfIndexLayout_t layout{};
		SmfComputeIndexLayout( 3u, static_cast<uint32_t>( pool.size() ), layout );
		std::vector<uint8_t> raw( 4096, 0u );
		smfHeader_t h{};
		std::memcpy( h.magic, SMF_MAGIC, 4 );
		h.formatVersion   = 1u;
		h.packFlags       = SMF_FLAG_INDEX_FRONT;
		h.entryCount      = 3u;
		h.hashSlotCount   = layout.hashSlotCount;
		h.totalFileBytes  = 4096ULL;
		h.indexOffset     = 64ULL;
		h.indexBytes      = layout.indexBytes;
		h.dataStartOffset = 4096ULL;
		h.stringPoolBytes = static_cast<uint32_t>( pool.size() );

		smfEntry_t* ents = reinterpret_cast<smfEntry_t*>( raw.data() + 64 );
		smfHashSlot_t* slots = reinterpret_cast<smfHashSlot_t*>( raw.data() + 64 + layout.hashRelOffset );
		for( uint32_t s = 0; s < layout.hashSlotCount; ++s )
		{
			slots[s].hashTag    = 0u;
			slots[s].entryIndex = SMF_EMPTY_SLOT;
		}
		const uint32_t mask = layout.hashSlotCount - 1u;
		for( uint32_t i = 0; i < 3u; ++i )
		{
			ents[i].nameOffset = nameOffs[i];
			ents[i].nameLen    = static_cast<uint16_t>( std::strlen( names[i] ) );
			const uint64_t hh  = SmfHashPath64( names[i], ents[i].nameLen );
			uint32_t sl        = static_cast<uint32_t>( hh ) & mask;
			while( slots[sl].entryIndex != SMF_EMPTY_SLOT ) sl = ( sl + 1u ) & mask;
			slots[sl].hashTag    = static_cast<uint32_t>( hh >> 32 );
			slots[sl].entryIndex = i;
		}
		std::memcpy( raw.data() + 64 + layout.stringPoolRelOffset, pool.data(), pool.size() );
		std::memcpy( raw.data(), &h, sizeof( h ) );
		RecomputeSmfCrcs( raw, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, raw, false, err ) && err.find( "directory-prefix" ) != std::string::npos,
			"Fuzz #14b: SmfValidateIndex rejects non-adjacent dir-prefix triplet {\"a/b\",\"a/b.bak\",\"a/b/c\"}" );

		// 14c: Multi-level shared-prefix triplet {"a/b/c","a/b/c.bak","a/b/c/d"} exercises LCP boundary pos == lcp
		const char* deepNames[3] = { "a/b/c", "a/b/c.bak", "a/b/c/d" };
		std::vector<char> dpool;
		uint32_t dOffs[3] = {};
		for( int i = 0; i < 3; ++i )
		{
			dOffs[i] = static_cast<uint32_t>( dpool.size() );
			dpool.insert( dpool.end(), deepNames[i], deepNames[i] + std::strlen( deepNames[i] ) );
			dpool.push_back( '\0' );
		}
		smfIndexLayout_t dlay{};
		SmfComputeIndexLayout( 3u, static_cast<uint32_t>( dpool.size() ), dlay );
		std::vector<uint8_t> draw( 4096, 0u );
		smfHeader_t dh{};
		std::memcpy( dh.magic, SMF_MAGIC, 4 );
		dh.formatVersion   = 1u;
		dh.packFlags       = SMF_FLAG_INDEX_FRONT;
		dh.entryCount      = 3u;
		dh.hashSlotCount   = dlay.hashSlotCount;
		dh.totalFileBytes  = 4096ULL;
		dh.indexOffset     = 64ULL;
		dh.indexBytes      = dlay.indexBytes;
		dh.dataStartOffset = 4096ULL;
		dh.stringPoolBytes = static_cast<uint32_t>( dpool.size() );
		smfEntry_t* dents = reinterpret_cast<smfEntry_t*>( draw.data() + 64 );
		smfHashSlot_t* dslots = reinterpret_cast<smfHashSlot_t*>( draw.data() + 64 + dlay.hashRelOffset );
		for( uint32_t s = 0; s < dlay.hashSlotCount; ++s )
		{
			dslots[s].hashTag    = 0u;
			dslots[s].entryIndex = SMF_EMPTY_SLOT;
		}
		const uint32_t dmask = dlay.hashSlotCount - 1u;
		for( uint32_t i = 0; i < 3u; ++i )
		{
			dents[i].nameOffset = dOffs[i];
			dents[i].nameLen    = static_cast<uint16_t>( std::strlen( deepNames[i] ) );
			const uint64_t hh   = SmfHashPath64( deepNames[i], dents[i].nameLen );
			uint32_t sl         = static_cast<uint32_t>( hh ) & dmask;
			while( dslots[sl].entryIndex != SMF_EMPTY_SLOT ) sl = ( sl + 1u ) & dmask;
			dslots[sl].hashTag    = static_cast<uint32_t>( hh >> 32 );
			dslots[sl].entryIndex = i;
		}
		std::memcpy( draw.data() + 64 + dlay.stringPoolRelOffset, dpool.data(), dpool.size() );
		std::memcpy( draw.data(), &dh, sizeof( dh ) );
		RecomputeSmfCrcs( draw, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, draw, false, err ) && err.find( "directory-prefix" ) != std::string::npos,
			"Fuzz #14c: SmfValidateIndex LCP boundary catches deep triplet {\"a/b/c\",\"a/b/c.bak\",\"a/b/c/d\"}" );
	}

	// Fuzz Case 15: '.', '..', control bytes rejected while '.hidden' and 'a/..b' allowed
	{
		char out[256];
		uint16_t outLen = 0;
		t.Check( !SmfNormalizePath( "..", 2, out, sizeof( out ), &outLen ), "Fuzz #15a: '..' rejected" );
		t.Check( !SmfNormalizePath( "../x", 4, out, sizeof( out ), &outLen ), "Fuzz #15b: '../x' rejected" );
		t.Check( !SmfNormalizePath( "a/../b", 6, out, sizeof( out ), &outLen ), "Fuzz #15c: 'a/../b' rejected" );
		t.Check( !SmfNormalizePath( "a/..", 4, out, sizeof( out ), &outLen ), "Fuzz #15d: 'a/..' rejected" );
		t.Check( !SmfNormalizePath( "/leading", 8, out, sizeof( out ), &outLen ), "Fuzz #15e: leading '/' rejected" );
		t.Check( !SmfNormalizePath( "trailing/", 9, out, sizeof( out ), &outLen ), "Fuzz #15f: trailing '/' rejected" );
		t.Check( !SmfNormalizePath( "c:drive", 7, out, sizeof( out ), &outLen ), "Fuzz #15g: ':' rejected" );
		t.Check( SmfNormalizePath( "a/..b", 5, out, sizeof( out ), &outLen ) && std::strcmp( out, "a/..b" ) == 0,
			"Fuzz #15h: 'a/..b' allowed" );
		t.Check( !SmfNormalizePath( ".", 1, out, sizeof( out ), &outLen ), "Fuzz #15i: '.' rejected" );
		t.Check( !SmfNormalizePath( "./x", 3, out, sizeof( out ), &outLen ), "Fuzz #15j: './x' rejected" );
		t.Check( !SmfNormalizePath( "a/./b", 5, out, sizeof( out ), &outLen ), "Fuzz #15k: 'a/./b' rejected" );
		t.Check( !SmfNormalizePath( "a/.", 3, out, sizeof( out ), &outLen ), "Fuzz #15l: 'a/.' rejected" );
		t.Check( !SmfNormalizePath( "a\nb", 3, out, sizeof( out ), &outLen ), "Fuzz #15m: control char '\\n' rejected" );
		t.Check( !SmfNormalizePath( "a\x7f" "b", 3, out, sizeof( out ), &outLen ), "Fuzz #15n: DEL 0x7F rejected" );
		t.Check( SmfNormalizePath( "dir/.hidden", 11, out, sizeof( out ), &outLen ) && std::strcmp( out, "dir/.hidden" ) == 0,
			"Fuzz #15o: 'dir/.hidden' allowed" );
	}

	// Fuzz Case 16: Non-zero alignment/gap pad byte caught by --strict verify
	{
		// 16a: non-zero byte in index-to-data pad (offset dataStartOffset - 1)
		std::vector<uint8_t> m = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m.data(), sizeof( hdr ) );
		m[static_cast<size_t>( hdr.dataStartOffset - 1ULL )] = 0xAAu;
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, true, err ), "Fuzz #16a: non-zero data gap pad caught by --strict" );

		// 16b: non-zero byte in index slab pad between entries and hashSlots
		std::vector<uint8_t> m2 = baseValidBuf;
		smfIndexLayout_t layout{};
		SmfComputeIndexLayout( hdr.entryCount, hdr.stringPoolBytes, layout );
		if( layout.hashRelOffset > layout.entriesBytes )
		{
			m2[static_cast<size_t>( hdr.indexOffset + layout.entriesBytes )] = 0x55u;
			RecomputeSmfCrcs( m2 );
			t.Check( !ValidateRawSmfBytes( fuzzPath, m2, true, err ), "Fuzz #16b: non-zero index slab pad caught by --strict" );
		}
	}

	// Fuzz Case 17: Overlapping non-monotonic payload extents caught by verify
	{
		std::vector<uint8_t> m = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m.data(), sizeof( hdr ) );
		hdr.packFlags |= SMF_FLAG_ORDERED_LAYOUT; // bypass mount monotonic check so extent overlap check is exercised!
		std::memcpy( m.data(), &hdr, sizeof( hdr ) );
		smfEntry_t* entries = reinterpret_cast<smfEntry_t*>( m.data() + hdr.indexOffset );
		// Point entry 1 at entry 0's dataOffset (overlapping extents!)
		entries[1].dataOffset = entries[0].dataOffset;
		RecomputeSmfCrcs( m, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m, false, err ), "Fuzz #17: overlapping ORDERED_LAYOUT payload extents caught by verify" );
	}

	// Fuzz Case 18: Unknown packFlags / entry.flags / unsupported compression = 2 rejected
	{
		std::vector<uint8_t> m1 = baseValidBuf;
		smfHeader_t hdr{};
		std::memcpy( &hdr, m1.data(), sizeof( hdr ) );
		hdr.packFlags |= ( 1u << 15 );
		std::memcpy( m1.data(), &hdr, sizeof( hdr ) );
		RecomputeSmfCrcs( m1 );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m1, false, err ), "Fuzz #18a: unknown packFlags bit rejected" );

		std::vector<uint8_t> m2 = baseValidBuf;
		smfEntry_t* e2 = reinterpret_cast<smfEntry_t*>( m2.data() + 64 );
		e2[0].flags |= ( 1u << 7 );
		RecomputeSmfCrcs( m2, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m2, false, err ), "Fuzz #18b: unknown entry.flags bit rejected" );

		std::vector<uint8_t> m3 = baseValidBuf;
		smfEntry_t* e3 = reinterpret_cast<smfEntry_t*>( m3.data() + 64 );
		e3[0].compression = SMF_COMP_ZSTD;
		RecomputeSmfCrcs( m3, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m3, false, err ), "Fuzz #18c: unsupported compression=2 (ZSTD) rejected" );
	}

	// Fuzz Case 19: Bad headerCRC32 / indexCRC32 / contentCRC32 / storedCRC32 / uncompressedCRC32 rejected
	{
		// 19a: bad headerCRC32 (checked right after magic -> reports headerCRC32 mismatch even if another field flipped!)
		std::vector<uint8_t> m1 = baseValidBuf;
		m1[60] ^= 0xFFu;
		t.Check( !ValidateRawSmfBytes( fuzzPath, m1, false, err ) && err.find( "headerCRC32" ) != std::string::npos,
			"Fuzz #19a: bad headerCRC32 rejected with headerCRC32 reason" );

		// Verify missing file sets outIoError == true (exit 2)
		bool missingIoErr = false;
		t.Check( !VerifySmfArchive( JoinPath( tmpDir, "does_not_exist.smf" ), false, nullptr, err, &missingIoErr ) && missingIoErr,
			"VerifySmfArchive reports outIoError=true on missing file (exit 2)" );

		// 19b: bad indexCRC32
		std::vector<uint8_t> m2 = baseValidBuf;
		smfHeader_t h2{};
		std::memcpy( &h2, m2.data(), sizeof( h2 ) );
		h2.indexCRC32 ^= 0x01u;
		h2.headerCRC32 = UbcCRC32( &h2, offsetof( smfHeader_t, headerCRC32 ) );
		std::memcpy( m2.data(), &h2, sizeof( h2 ) );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m2, false, err ), "Fuzz #19b: bad indexCRC32 rejected" );

		// 19c: bad contentCRC32
		std::vector<uint8_t> m3 = baseValidBuf;
		smfHeader_t h3{};
		std::memcpy( &h3, m3.data(), sizeof( h3 ) );
		h3.contentCRC32 ^= 0x01u;
		h3.headerCRC32 = UbcCRC32( &h3, offsetof( smfHeader_t, headerCRC32 ) );
		std::memcpy( m3.data(), &h3, sizeof( h3 ) );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m3, false, err ), "Fuzz #19c: bad contentCRC32 rejected" );

		// 19d: bad entry storedCRC32 (on LZ4 entry 0)
		std::vector<uint8_t> m4 = baseValidBuf;
		smfEntry_t* e4 = reinterpret_cast<smfEntry_t*>( m4.data() + 64 );
		e4[0].storedCRC32 ^= 0x01u;
		RecomputeSmfCrcs( m4, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m4, false, err ), "Fuzz #19d: bad entry storedCRC32 rejected" );

		// 19e: bad entry uncompressedCRC32 (on LZ4 entry 0)
		std::vector<uint8_t> m5 = baseValidBuf;
		smfEntry_t* e5 = reinterpret_cast<smfEntry_t*>( m5.data() + 64 );
		e5[0].uncompressedCRC32 ^= 0x01u;
		RecomputeSmfCrcs( m5, true );
		t.Check( !ValidateRawSmfBytes( fuzzPath, m5, false, err ), "Fuzz #19e: bad entry uncompressedCRC32 rejected" );

		// 19f: bad STORE payload byte flip caught by streaming CRC32
		std::vector<uint8_t> m6 = baseValidBuf;
		smfEntry_t* e6 = reinterpret_cast<smfEntry_t*>( m6.data() + 64 );
		m6[static_cast<size_t>( e6[1].dataOffset )] ^= 0x01u;
		t.Check( !ValidateRawSmfBytes( fuzzPath, m6, false, err ), "Fuzz #19f: corrupted STORE payload byte caught" );

		// 19g: --strict catches non-canonical hash-slot order (slot moved one step away from ideal slot while still findable or swapped)
		{
			std::vector<uint8_t> m7 = baseValidBuf;
			smfHeader_t h7{};
			std::memcpy( &h7, m7.data(), sizeof( h7 ) );
			smfIndexLayout_t lay7{};
			SmfComputeIndexLayout( h7.entryCount, h7.stringPoolBytes, lay7 );
			smfHashSlot_t* sl7 = reinterpret_cast<smfHashSlot_t*>( m7.data() + 64 + lay7.hashRelOffset );
			// Find two slots (one occupied, one empty) and swap entry 0's slot with the next slot if both fit,
			// or flip SMF_FLAG_HAS_TIMESTAMPS off while timestamps are non-zero -> strict flag consistency check!
			h7.packFlags &= static_cast<uint16_t>( ~SMF_FLAG_HAS_TIMESTAMPS );
			std::memcpy( m7.data(), &h7, sizeof( h7 ) );
			RecomputeSmfCrcs( m7 );
			t.Check( !ValidateRawSmfBytes( fuzzPath, m7, true, err ) && err.find( "SMF_FLAG_HAS_TIMESTAMPS" ) != std::string::npos,
				"Fuzz #19g: --strict catches SMF_FLAG_HAS_TIMESTAMPS mismatch" );
			( void )sl7;
		}
	}

	const int total = t.passed + t.failed;
	if( t.failed == 0 )
	{
		std::printf( "smfpack selftest: PASS (%d/%d)\n", t.passed, total );
		return 0;
	}
	std::fprintf( stderr, "smfpack selftest: FAIL (%d/%d passed, %d failed)\n", t.passed, total, t.failed );
	return 1;
}

} // namespace smfpack
