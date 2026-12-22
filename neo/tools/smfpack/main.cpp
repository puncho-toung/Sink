/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

Standalone Pure C++17 SMF1 Outer Pack Archive Tool (smfpack).
Zero idlib / ImTui / GPU dependencies.

===========================================================================
*/

#include "SmfFormat.h"
#include "SmfIngest.h"
#include "SmfPackIO.h"
#include "SmfSelfTest.h"
#include "SmfVerify.h"
#include "SmfWriter.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <map>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace
{

using namespace smfpack;

void PrintUsage()
{
	std::printf(
		"smfpack - Standalone SMF1 (Smug Monkey Format) outer pack tool\n"
		"\n"
		"Usage:\n"
		"  smfpack pack <out.smf> <dir|@manifest>... [options]\n"
		"      --ordered                      Lay out payloads in input/manifest order\n"
		"      --release                      Include generated/* caches and verify co-packed timestamps\n"
		"      --include-video                Allow packing .bik/.roq/.mp4/.webm files\n"
		"      --timestamp preserve|<epoch>|0 Set entry timestamp policy (default: preserve)\n"
		"      --allow-zero-source-timestamp  Override --timestamp 0 rejection on raw sources\n"
		"      --threads N                    Worker thread count for parallel LZ4-HC compression\n"
		"\n"
		"  smfpack repack <src_dir> <dst_dir> [options]\n"
		"      --profile retail|rbdoom|mod    Output topology: retail=packs-only, rbdoom=loose+packs, mod=single pack (default: rbdoom)\n"
		"      --priority 0|1                 VFS precedence: 0=loose>packs, 1=packs>loose (default: 0)\n"
		"      --timestamp preserve|<epoch>|0 Timestamp policy (default: preserve)\n"
		"      --allow-zero-source-timestamp  Override --timestamp 0 rejection on raw sources\n"
		"      --include-video                Include 60_video.smf (.bik/.roq/.mp4/.webm)\n"
		"      --threads N                    Worker thread count\n"
		"      --verify                       Strictly verify output packs + SHA-256 parity\n"
		"\n"
		"  smfpack unpack <in.smf> <dst_dir> [--filter <glob>]\n"
		"  smfpack ls <in.smf> [-l|--long] [--filter <glob>]\n"
		"  smfpack inspect <in.smf> [--json] [--by-size]\n"
		"  smfpack verify <in.smf> [--strict]\n"
		"  smfpack diff <lhs> <rhs> [--ignore-time] [--ignore-encoding] [--priority 0|1] [--all-loose]\n"
		"      <lhs>/<rhs> may be <file.smf>, vfs:<dir>, or smf:<dir>\n"
		"  smfpack selftest\n"
		"\n"
		"Exit codes: 0 = OK, 1 = verify/diff/selftest failure, 2 = I/O, CLI, or policy error.\n" );
}

bool ParseInt64Strict( const char* s, int64_t& out )
{
	if( s == nullptr || s[0] == '\0' )
	{
		return false;
	}
	char* end = nullptr;
	errno = 0;
	const long long v = std::strtoll( s, &end, 10 );
	if( errno != 0 || end == s || *end != '\0' )
	{
		return false;
	}
	out = static_cast<int64_t>( v );
	return true;
}

bool ParseTimestampArg( const char* val, TimestampMode& mode, int64_t& epoch, std::string& err )
{
	if( val == nullptr || val[0] == '\0' )
	{
		err = "missing value for --timestamp";
		return false;
	}
	if( std::strcmp( val, "preserve" ) == 0 )
	{
		mode  = TimestampMode::Preserve;
		epoch = 0;
		return true;
	}
	int64_t parsed = 0;
	if( !ParseInt64Strict( val, parsed ) )
	{
		err = std::string( "invalid --timestamp value: '" ) + val + "'";
		return false;
	}
	if( parsed < 0 )
	{
		err = "--timestamp cannot be negative";
		return false;
	}
	if( parsed == 0 )
	{
		mode  = TimestampMode::Zero;
		epoch = 0;
		return true;
	}
	mode  = TimestampMode::FixedEpoch;
	epoch = parsed;
	return true;
}

unsigned DefaultThreadCount()
{
	const unsigned hw = std::thread::hardware_concurrency();
	return ( hw > 0u ) ? hw : 1u;
}

int CmdPack( int argc, char** argv )
{
	if( argc < 2 )
	{
		std::fprintf( stderr, "smfpack pack: expected <out.smf> <dir|@manifest>...\n" );
		return 2;
	}

	const std::string outPath = argv[0];
	std::vector<std::string> dirInputs;
	std::vector<std::string> manifestInputs;

	PackOptions opts{};
	opts.timestampMode = TimestampMode::Preserve;
	opts.threads       = DefaultThreadCount();

	std::string err;
	for( int i = 1; i < argc; ++i )
	{
		const std::string arg = argv[i];
		if( arg == "--ordered" )
		{
			opts.orderedLayout = true;
		}
		else if( arg == "--release" )
		{
			opts.releaseMode = true;
		}
		else if( arg == "--include-video" )
		{
			opts.includeVideo = true;
		}
		else if( arg == "--allow-zero-source-timestamp" )
		{
			opts.allowZeroSourceTimestamp = true;
		}
		else if( arg == "--timestamp" )
		{
			if( i + 1 >= argc )
			{
				std::fprintf( stderr, "smfpack pack: --timestamp requires a value\n" );
				return 2;
			}
			if( !ParseTimestampArg( argv[++i], opts.timestampMode, opts.fixedEpoch, err ) )
			{
				std::fprintf( stderr, "smfpack pack: %s\n", err.c_str() );
				return 2;
			}
		}
		else if( arg == "--threads" )
		{
			if( i + 1 >= argc )
			{
				std::fprintf( stderr, "smfpack pack: --threads requires a value\n" );
				return 2;
			}
			int64_t nt = 0;
			if( !ParseInt64Strict( argv[++i], nt ) || nt <= 0 || nt > 256 )
			{
				std::fprintf( stderr, "smfpack pack: invalid --threads value\n" );
				return 2;
			}
			opts.threads = static_cast<unsigned>( nt );
		}
		else if( !arg.empty() && arg[0] == '-' )
		{
			std::fprintf( stderr, "smfpack pack: unknown option '%s'\n", arg.c_str() );
			return 2;
		}
		else if( !arg.empty() && arg[0] == '@' )
		{
			manifestInputs.push_back( arg.substr( 1 ) );
		}
		else
		{
			dirInputs.push_back( arg );
		}
	}

	if( dirInputs.empty() && manifestInputs.empty() )
	{
		std::fprintf( stderr, "smfpack pack: at least one <dir> or @manifest input is required\n" );
		return 2;
	}

	IngestResult acc;
	if( manifestInputs.empty() )
	{
		LooseFilterOptions lf{};
		lf.excludeContainers     = true;
		lf.excludeGenerated      = !opts.releaseMode; // skip generated/* by default unless --release!
		lf.excludeRuntimeMutable = false;

		for( const std::string& dir : dirInputs )
		{
			if( !IngestLooseDirectory( dir, lf, acc, err ) )
			{
				std::fprintf( stderr, "smfpack pack: %s\n", err.c_str() );
				return 2;
			}
		}
	}
	else
	{
		std::vector<std::string> roots = dirInputs;
		if( roots.empty() )
		{
			roots.push_back( "." );
		}

		char normBuf[SMF_MAX_PATH_LEN + 1u];
		for( const std::string& mfPath : manifestInputs )
		{
			std::vector<uint8_t> mfBytes;
			if( !ReadWholeFile( mfPath, mfBytes, err ) )
			{
				std::fprintf( stderr, "smfpack pack: cannot open manifest '%s': %s\n", mfPath.c_str(), err.c_str() );
				return 2;
			}
			size_t lineStart = 0;
			while( lineStart <= mfBytes.size() )
			{
				size_t lineEnd = lineStart;
				while( lineEnd < mfBytes.size() && mfBytes[lineEnd] != '\n' )
				{
					++lineEnd;
				}
				std::string line( reinterpret_cast<const char*>( mfBytes.data() + lineStart ), lineEnd - lineStart );
				lineStart = ( lineEnd < mfBytes.size() ) ? ( lineEnd + 1 ) : ( mfBytes.size() + 1 );
				while( !line.empty() && ( line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '\t' ) )
				{
					line.pop_back();
				}
				size_t start = 0;
				while( start < line.size() && ( line[start] == ' ' || line[start] == '\t' ) )
				{
					++start;
				}
				if( start >= line.size() || line[start] == '#' )
				{
					continue;
				}
				const std::string rel = line.substr( start );
				uint16_t normLen = 0;
				if( !SmfNormalizePath( rel.data(), rel.size(), normBuf, sizeof( normBuf ), &normLen ) )
				{
					std::fprintf( stderr, "smfpack pack: invalid path '%s' in manifest '%s'\n", rel.c_str(), mfPath.c_str() );
					return 2;
				}
				const std::string canonPath( normBuf, normLen );
				if( !opts.releaseMode && StartsWithCI( canonPath, "generated/" ) )
				{
					continue;
				}

				bool found = false;
				for( const std::string& root : roots )
				{
					const std::string candidateOS = JoinPath( root, rel );
					FileStat st{};
					if( StatPath( candidateOS, st ) && st.isRegular )
					{
						SourceEntry entry;
						entry.canonPath        = canonPath;
						entry.kind             = SourceKind::LooseFile;
						entry.containerOSPath  = candidateOS;
						entry.uncompressedSize = st.size;
						entry.compressedSize   = st.size;
						entry.timestamp        = st.mtimeUtc;
						if( acc.entries.find( canonPath ) == acc.entries.end() )
						{
							acc.inputOrder.push_back( canonPath );
						}
						acc.entries[canonPath] = std::move( entry );
						found = true;
						break;
					}
				}
				if( !found )
				{
					std::fprintf( stderr, "smfpack pack: manifest entry '%s' not found\n", rel.c_str() );
					return 2;
				}
			}
		}
	}

	DetectEditionHints( acc );
	opts.extraPackFlags = acc.editionFlags;

	PackStats stats{};
	const int rc = WriteSmfPack( outPath, acc, opts, &stats, err );
	if( rc != 0 )
	{
		std::fprintf( stderr, "smfpack pack: %s\n", err.c_str() );
		return rc;
	}

	const double ratio = ( stats.totalUncompressed > 0ULL )
		? ( 100.0 * static_cast<double>( stats.totalStoredPayload ) / static_cast<double>( stats.totalUncompressed ) )
		: 100.0;
	std::printf( "Packed %u entries -> %s (%llu B raw -> %llu B stored, %.2f%%, total %llu B)\n",
		stats.entryCount,
		outPath.c_str(),
		static_cast<unsigned long long>( stats.totalUncompressed ),
		static_cast<unsigned long long>( stats.totalStoredPayload ),
		ratio,
		static_cast<unsigned long long>( stats.totalFileBytes ) );
	return 0;
}

int CmdRepack( int argc, char** argv )
{
	if( argc < 2 )
	{
		std::fprintf( stderr, "smfpack repack: expected <src_dir> <dst_dir> [options]\n" );
		return 2;
	}

	const std::string srcDir = argv[0];
	const std::string dstDir = argv[1];

	if( AreSameDirectory( srcDir, dstDir ) )
	{
		std::fprintf( stderr, "smfpack repack: <dst_dir> cannot be the same directory as <src_dir> ('%s')\n", srcDir.c_str() );
		return 2;
	}

	std::string profile = "rbdoom";
	int priority        = 0; // Matches engine default fs_resourceLoadPriority 0 (loose > packs)
	bool doVerify       = false;

	PackOptions opts{};
	opts.timestampMode = TimestampMode::Preserve;
	opts.threads       = DefaultThreadCount();

	std::string err;
	for( int i = 2; i < argc; ++i )
	{
		const std::string arg = argv[i];
		if( arg == "--profile" )
		{
			if( i + 1 >= argc )
			{
				std::fprintf( stderr, "smfpack repack: --profile requires a value\n" );
				return 2;
			}
			profile = LowerAscii( argv[++i] );
			if( profile != "retail" && profile != "rbdoom" && profile != "mod" )
			{
				std::fprintf( stderr, "smfpack repack: --profile must be retail, rbdoom, or mod\n" );
				return 2;
			}
		}
		else if( arg == "--priority" )
		{
			if( i + 1 >= argc )
			{
				std::fprintf( stderr, "smfpack repack: --priority requires 0 or 1\n" );
				return 2;
			}
			int64_t p = -1;
			if( !ParseInt64Strict( argv[++i], p ) || ( p != 0 && p != 1 ) )
			{
				std::fprintf( stderr, "smfpack repack: --priority must be 0 or 1\n" );
				return 2;
			}
			priority = static_cast<int>( p );
		}
		else if( arg == "--timestamp" )
		{
			if( i + 1 >= argc )
			{
				std::fprintf( stderr, "smfpack repack: --timestamp requires a value\n" );
				return 2;
			}
			if( !ParseTimestampArg( argv[++i], opts.timestampMode, opts.fixedEpoch, err ) )
			{
				std::fprintf( stderr, "smfpack repack: %s\n", err.c_str() );
				return 2;
			}
		}
		else if( arg == "--allow-zero-source-timestamp" )
		{
			opts.allowZeroSourceTimestamp = true;
		}
		else if( arg == "--include-video" )
		{
			opts.includeVideo = true;
		}
		else if( arg == "--verify" )
		{
			doVerify = true;
		}
		else if( arg == "--threads" )
		{
			if( i + 1 >= argc )
			{
				std::fprintf( stderr, "smfpack repack: --threads requires a value\n" );
				return 2;
			}
			int64_t nt = 0;
			if( !ParseInt64Strict( argv[++i], nt ) || nt <= 0 || nt > 256 )
			{
				std::fprintf( stderr, "smfpack repack: invalid --threads value\n" );
				return 2;
			}
			opts.threads = static_cast<unsigned>( nt );
		}
		else
		{
			std::fprintf( stderr, "smfpack repack: unknown option '%s'\n", arg.c_str() );
			return 2;
		}
	}

	LooseFilterOptions lf{};
	lf.excludeContainers     = true;
	lf.excludeGenerated      = false;
	lf.excludeRuntimeMutable = true;

	const bool packsOnly = ( profile == "retail" );
	IngestResult corpus;
	if( !IngestVfsDirectory( srcDir, priority, lf, corpus, err, packsOnly ) )
	{
		std::fprintf( stderr, "smfpack repack: %s\n", err.c_str() );
		return 2;
	}
	std::printf( "Precedence: profile=%s, --priority %d (%s); shadowed %u lower-precedence path(s)\n",
		profile.c_str(),
		priority,
		packsOnly ? "packs only" : ( priority == 1 ? "packs > loose" : "loose > packs" ),
		corpus.shadowedEntries );

	// Filter out video entries cleanly when --include-video is not set
	uint32_t skippedVideos = 0;
	if( !opts.includeVideo )
	{
		for( auto it = corpus.entries.begin(); it != corpus.entries.end(); )
		{
			if( IsVideoExtension( it->first ) )
			{
				skippedVideos++;
				it = corpus.entries.erase( it );
			}
			else
			{
				++it;
			}
		}
		if( skippedVideos > 0u )
		{
			std::printf( "Skipped %u video files (pass --include-video to pack 60_video.smf)\n", skippedVideos );
		}
	}

	// Partition entries into output packs according to profile
	std::map<std::string, IngestResult> buckets;
	if( profile == "mod" )
	{
		std::string outFile;
		if( EndsWithCI( dstDir, ".smf" ) )
		{
			outFile = dstDir;
		}
		else
		{
			if( !CreateDirsRecursive( dstDir, err ) )
			{
				std::fprintf( stderr, "smfpack repack: %s\n", err.c_str() );
				return 2;
			}
			std::string modBase = LowerAscii( BaseName( srcDir ) );
			if( modBase.empty() || modBase == "." || modBase == ".." )
			{
				modBase = "mod";
			}
			outFile = JoinPath( dstDir, "00_" + modBase + ".smf" );
		}
		buckets[outFile] = corpus;
	}
	else
	{
		if( !CreateDirsRecursive( dstDir, err ) )
		{
			std::fprintf( stderr, "smfpack repack: %s\n", err.c_str() );
			return 2;
		}
		for( const auto& kv : corpus.entries )
		{
			const std::string packName = ClassifyBasePackName( kv.first );
			const std::string fullOut  = JoinPath( dstDir, packName );
			IngestResult& b = buckets[fullOut];
			b.entries.emplace( kv.first, kv.second );
		}

		// Populate 00_boot.smf payload order from _ordered.resources (if present) + corpus.inputOrder
		const std::string bootPath = JoinPath( dstDir, "00_boot.smf" );
		auto bootIt = buckets.find( bootPath );
		if( bootIt != buckets.end() )
		{
			IngestResult& bootBucket = bootIt->second;
			std::set<std::string> seen;
			const std::string orderedResPath = JoinPath( srcDir, "_ordered.resources" );
			FileStat ordSt{};
			if( StatPath( orderedResPath, ordSt ) && ordSt.isRegular )
			{
				std::vector<std::string> ordNames;
				std::string ordErr;
				if( ReadResourceEntryOrder( orderedResPath, ordNames, ordErr ) )
				{
					for( const std::string& p : ordNames )
					{
						if( bootBucket.entries.find( p ) != bootBucket.entries.end() && seen.insert( p ).second )
						{
							bootBucket.inputOrder.push_back( p );
						}
					}
				}
			}
			for( const std::string& p : corpus.inputOrder )
			{
				if( bootBucket.entries.find( p ) != bootBucket.entries.end() && seen.insert( p ).second )
				{
					bootBucket.inputOrder.push_back( p );
				}
			}
		}
	}

	// Emit each bucket; stamp corpus editionFlags onto 00_boot.smf (or first pack if 00_boot.smf absent)
	const std::string bootPath = JoinPath( dstDir, "00_boot.smf" );
	bool stampedEdition = false;
	const bool hasBoot  = ( buckets.find( bootPath ) != buckets.end() );

	std::vector<std::string> existingDstSmfs;
	if( !( profile == "mod" && EndsWithCI( dstDir, ".smf" ) ) )
	{
		ListDirShallowBySuffix( dstDir, ".smf", existingDstSmfs );
	}

	std::vector<std::string> emittedPacks;
	uint64_t grandRaw    = 0;
	uint64_t grandStored = 0;
	uint64_t grandFile   = 0;
	uint32_t grandCount  = 0;

	for( const auto& bkv : buckets )
	{
		const std::string& packOut = bkv.first;
		const IngestResult& bData  = bkv.second;
		PackOptions bOpts          = opts;
		bool useOrdered = false;
		if( profile != "mod" && packOut == bootPath && bData.inputOrder.size() > 1 )
		{
			// Only set SMF_FLAG_ORDERED_LAYOUT when boot payload order actually differs from sorted path order!
			for( size_t k = 1; k < bData.inputOrder.size(); ++k )
			{
				const std::string& prev = bData.inputOrder[k - 1];
				const std::string& cur  = bData.inputOrder[k];
				if( SmfComparePath( prev.data(), static_cast<uint16_t>( prev.size() ), cur.data(), static_cast<uint16_t>( cur.size() ) ) > 0 )
				{
					useOrdered = true;
					break;
				}
			}
		}
		bOpts.orderedLayout        = useOrdered;
		bOpts.extraPackFlags       = 0u;
		if( !stampedEdition && ( !hasBoot || packOut == bootPath ) )
		{
			bOpts.extraPackFlags = corpus.editionFlags;
			stampedEdition       = true;
		}

		PackStats st{};
		const int rc = WriteSmfPack( packOut, bData, bOpts, &st, err );
		if( rc != 0 )
		{
			std::fprintf( stderr, "smfpack repack: failed writing '%s': %s\n", packOut.c_str(), err.c_str() );
			return rc;
		}

		emittedPacks.push_back( packOut );
		grandCount  += st.entryCount;
		grandRaw    += st.totalUncompressed;
		grandStored += st.totalStoredPayload;
		grandFile   += st.totalFileBytes;

		const double pct = ( st.totalUncompressed > 0ULL )
			? ( 100.0 * static_cast<double>( st.totalStoredPayload ) / static_cast<double>( st.totalUncompressed ) )
			: 100.0;
		std::printf( "  %-28s %6u entries  %12llu -> %12llu B (%5.1f%%)\n",
			BaseName( packOut ).c_str(),
			st.entryCount,
			static_cast<unsigned long long>( st.totalUncompressed ),
			static_cast<unsigned long long>( st.totalStoredPayload ),
			pct );
	}

	std::printf( "Repacked %u entries across %zu pack(s): %llu -> %llu B (file total %llu B)\n",
		grandCount,
		emittedPacks.size(),
		static_cast<unsigned long long>( grandRaw ),
		static_cast<unsigned long long>( grandStored ),
		static_cast<unsigned long long>( grandFile ) );

	if( !existingDstSmfs.empty() )
	{
		std::set<std::string> emittedNames;
		for( const std::string& p : emittedPacks )
		{
			emittedNames.insert( LowerAscii( BaseName( p ) ) );
		}
		for( const std::string& existing : existingDstSmfs )
		{
			if( emittedNames.find( LowerAscii( existing ) ) == emittedNames.end() )
			{
				std::fprintf( stderr, "smfpack repack warning: pre-existing stale pack '%s' in '%s' was not overwritten\n",
					existing.c_str(), dstDir.c_str() );
			}
		}
	}

	if( doVerify )
	{
		IngestResult verifySmf;
		for( const std::string& packOut : emittedPacks )
		{
			if( !VerifySmfArchive( packOut, true, nullptr, err ) )
			{
				std::fprintf( stderr, "smfpack repack --verify FAILED on '%s': %s\n", packOut.c_str(), err.c_str() );
				return 1;
			}
			if( !IngestSmfFile( packOut, verifySmf, err ) )
			{
				std::fprintf( stderr, "smfpack repack --verify reload FAILED on '%s': %s\n", packOut.c_str(), err.c_str() );
				return 1;
			}
		}

		if( verifySmf.entries.size() != corpus.entries.size() )
		{
			std::fprintf( stderr, "smfpack repack --verify FAILED: entry count mismatch (expected %zu, got %zu)\n",
				corpus.entries.size(), verifySmf.entries.size() );
			return 1;
		}

		for( const auto& kv : corpus.entries )
		{
			auto it = verifySmf.entries.find( kv.first );
			if( it == verifySmf.entries.end() )
			{
				std::fprintf( stderr, "smfpack repack --verify FAILED: missing entry '%s'\n", kv.first.c_str() );
				return 1;
			}
			Sha256 srcH, dstH;
			if( !StreamSourceEntry( kv.second, [&]( const uint8_t* p, size_t n, std::string& ) -> bool { srcH.Update( p, n ); return true; }, err ) ||
				!StreamSourceEntry( it->second, [&]( const uint8_t* p, size_t n, std::string& ) -> bool { dstH.Update( p, n ); return true; }, err ) )
			{
				std::fprintf( stderr, "smfpack repack --verify read error on '%s': %s\n", kv.first.c_str(), err.c_str() );
				return 1;
			}
			if( srcH.Finish() != dstH.Finish() )
			{
				std::fprintf( stderr, "smfpack repack --verify FAILED: SHA-256 mismatch on '%s'\n", kv.first.c_str() );
				return 1;
			}
		}
		std::printf( "Verified 100%% SHA-256 byte identity across %zu entries.\n", corpus.entries.size() );
	}

	return 0;
}

int CmdUnpack( int argc, char** argv )
{
	if( argc < 2 )
	{
		std::fprintf( stderr, "smfpack unpack: expected <in.smf> <dst_dir> [--filter <glob>]\n" );
		return 2;
	}
	const std::string smfPath = argv[0];
	const std::string dstDir  = argv[1];
	std::string pattern;

	for( int i = 2; i < argc; ++i )
	{
		const std::string arg = argv[i];
		if( arg == "--filter" && i + 1 < argc )
		{
			pattern = argv[++i];
		}
		else if( !arg.empty() && arg[0] != '-' && pattern.empty() )
		{
			pattern = arg;
		}
		else
		{
			std::fprintf( stderr, "smfpack unpack: unknown option '%s'\n", arg.c_str() );
			return 2;
		}
	}

	uint32_t count = 0;
	std::string err;
	if( !UnpackSmfArchive( smfPath, dstDir, pattern, &count, err ) )
	{
		std::fprintf( stderr, "smfpack unpack: %s\n", err.c_str() );
		return 2;
	}
	std::printf( "Unpacked %u entries -> %s\n", count, dstDir.c_str() );
	return 0;
}

int CmdLs( int argc, char** argv )
{
	if( argc < 1 )
	{
		std::fprintf( stderr, "smfpack ls: expected <in.smf> [-l|--long] [--filter <glob>]\n" );
		return 2;
	}
	const std::string smfPath = argv[0];
	bool longFmt = false;
	std::string pattern;

	for( int i = 1; i < argc; ++i )
	{
		const std::string arg = argv[i];
		if( arg == "-l" || arg == "--long" )
		{
			longFmt = true;
		}
		else if( arg == "--filter" && i + 1 < argc )
		{
			pattern = argv[++i];
		}
		else if( !arg.empty() && arg[0] != '-' && pattern.empty() )
		{
			pattern = arg;
		}
		else
		{
			std::fprintf( stderr, "smfpack ls: unknown option '%s'\n", arg.c_str() );
			return 2;
		}
	}

	std::string err;
	if( !ListSmfArchive( smfPath, pattern, longFmt, err ) )
	{
		std::fprintf( stderr, "smfpack ls: %s\n", err.c_str() );
		return 2;
	}
	return 0;
}

int CmdInspect( int argc, char** argv )
{
	if( argc < 1 )
	{
		std::fprintf( stderr, "smfpack inspect: expected <in.smf> [--json] [--by-size]\n" );
		return 2;
	}
	const std::string smfPath = argv[0];
	bool jsonOut = false;
	bool bySize  = false;

	for( int i = 1; i < argc; ++i )
	{
		const std::string arg = argv[i];
		if( arg == "--json" )
		{
			jsonOut = true;
		}
		else if( arg == "--by-size" )
		{
			bySize = true;
		}
		else
		{
			std::fprintf( stderr, "smfpack inspect: unknown option '%s'\n", arg.c_str() );
			return 2;
		}
	}

	std::string err;
	if( !InspectSmfArchive( smfPath, jsonOut, bySize, err ) )
	{
		std::fprintf( stderr, "smfpack inspect: %s\n", err.c_str() );
		return 2;
	}
	return 0;
}

int CmdVerify( int argc, char** argv )
{
	if( argc < 1 )
	{
		std::fprintf( stderr, "smfpack verify: expected <in.smf> [--strict]\n" );
		return 2;
	}
	const std::string smfPath = argv[0];
	bool strict = false;
	for( int i = 1; i < argc; ++i )
	{
		if( std::strcmp( argv[i], "--strict" ) == 0 )
		{
			strict = true;
		}
		else
		{
			std::fprintf( stderr, "smfpack verify: unknown option '%s'\n", argv[i] );
			return 2;
		}
	}

	VerifyReport rep{};
	std::string err;
	bool ioErr = false;
	if( !VerifySmfArchive( smfPath, strict, &rep, err, &ioErr ) )
	{
		std::fprintf( stderr, "VERIFY FAIL (%s): %s\n", smfPath.c_str(), err.c_str() );
		return ioErr ? 2 : 1;
	}
	std::printf( "VERIFY OK (%s%s): %u entries, %llu B raw -> %llu B stored, %llu B file\n",
		smfPath.c_str(),
		strict ? ", strict" : "",
		rep.entryCount,
		static_cast<unsigned long long>( rep.totalUncompressed ),
		static_cast<unsigned long long>( rep.totalStored ),
		static_cast<unsigned long long>( rep.totalFileBytes ) );
	return 0;
}

int CmdDiff( int argc, char** argv )
{
	if( argc < 2 )
	{
		std::fprintf( stderr, "smfpack diff: expected <lhs> <rhs> [--ignore-time] [--ignore-encoding] [--priority 0|1]\n" );
		return 2;
	}
	const std::string lhs = argv[0];
	const std::string rhs = argv[1];
	DiffOptions opts{};

	for( int i = 2; i < argc; ++i )
	{
		const std::string arg = argv[i];
		if( arg == "--ignore-time" )
		{
			opts.ignoreTime = true;
		}
		else if( arg == "--ignore-encoding" )
		{
			opts.ignoreEncoding = true;
		}
		else if( arg == "--all-loose" )
		{
			opts.includeRuntimeMutable = true;
		}
		else if( arg == "--priority" && i + 1 < argc )
		{
			int64_t p = -1;
			if( !ParseInt64Strict( argv[++i], p ) || ( p != 0 && p != 1 ) )
			{
				std::fprintf( stderr, "smfpack diff: --priority must be 0 or 1\n" );
				return 2;
			}
			opts.vfsPriority = static_cast<int>( p );
		}
		else
		{
			std::fprintf( stderr, "smfpack diff: unknown option '%s'\n", arg.c_str() );
			return 2;
		}
	}

	DiffStats stats{};
	std::string err;
	const int rc = DiffTargets( lhs, rhs, opts, &stats, err );
	if( rc == 2 )
	{
		std::fprintf( stderr, "smfpack diff: %s\n", err.c_str() );
		return 2;
	}
	if( rc == 0 )
	{
		std::printf( "DIFF OK: %u entries identical\n", stats.comparedCount );
	}
	else
	{
		std::printf( "DIFF FOUND: compared=%u missing=%u extra=%u content=%u time=%u encoding=%u\n",
			stats.comparedCount, stats.missingInRhs, stats.extraInRhs,
			stats.contentDiffs, stats.timestampDiffs, stats.encodingDiffs );
	}
	return rc;
}

int RunMain( int argc, char** argv )
{
	if( argc < 2 )
	{
		PrintUsage();
		return 2;
	}

	const std::string cmd = argv[1];
	if( cmd == "-h" || cmd == "--help" || cmd == "help" )
	{
		PrintUsage();
		return 0;
	}
	if( cmd == "pack" )     return CmdPack( argc - 2, argv + 2 );
	if( cmd == "repack" )   return CmdRepack( argc - 2, argv + 2 );
	if( cmd == "unpack" )   return CmdUnpack( argc - 2, argv + 2 );
	if( cmd == "ls" )       return CmdLs( argc - 2, argv + 2 );
	if( cmd == "inspect" )  return CmdInspect( argc - 2, argv + 2 );
	if( cmd == "verify" )   return CmdVerify( argc - 2, argv + 2 );
	if( cmd == "diff" )     return CmdDiff( argc - 2, argv + 2 );
	if( cmd == "selftest" ) return smfpack::RunSelfTest();

	std::fprintf( stderr, "smfpack: unknown subcommand '%s'\n", cmd.c_str() );
	PrintUsage();
	return 2;
}

} // namespace

#if defined( _WIN32 )
int wmain( int argc, wchar_t** wargv )
{
	try
	{
		std::vector<std::string> utf8Args;
		utf8Args.reserve( static_cast<size_t>( argc ) );
		for( int i = 0; i < argc; ++i )
		{
			utf8Args.push_back( smfpack::WideToUtf8( wargv[i] ? std::wstring( wargv[i] ) : std::wstring() ) );
		}
		std::vector<char*> argvPtrs;
		argvPtrs.reserve( utf8Args.size() );
		for( std::string& s : utf8Args )
		{
			argvPtrs.push_back( s.empty() ? const_cast<char*>( "" ) : &s[0] );
		}
		return RunMain( argc, argvPtrs.data() );
	}
	catch( const std::bad_alloc& )
	{
		std::fprintf( stderr, "smfpack: fatal out of memory\n" );
		return 2;
	}
	catch( const std::exception& ex )
	{
		std::fprintf( stderr, "smfpack: fatal error: %s\n", ex.what() );
		return 2;
	}
}
#else
int main( int argc, char** argv )
{
	try
	{
		return RunMain( argc, argv );
	}
	catch( const std::bad_alloc& )
	{
		std::fprintf( stderr, "smfpack: fatal out of memory\n" );
		return 2;
	}
	catch( const std::exception& ex )
	{
		std::fprintf( stderr, "smfpack: fatal error: %s\n", ex.what() );
		return 2;
	}
}
#endif
