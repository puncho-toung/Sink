/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

Deterministic SMF1 archive writer with load-time-only 64 KiB chunked LZ4-HC
compression, multi-threaded batch encoding, --release cache timestamp validation,
and 10-pack repack topology classification.

===========================================================================
*/

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../../idlib/containers/SmfFormat.h"
#include "SmfIngest.h"

namespace smfpack
{

enum class TimestampMode : uint8_t
{
	Preserve = 0,
	FixedEpoch,
	Zero
};

struct PackOptions
{
	TimestampMode timestampMode              = TimestampMode::Preserve;
	int64_t       fixedEpoch                 = 0;
	bool          allowZeroSourceTimestamp   = false;
	bool          orderedLayout              = false;
	bool          releaseMode                = false; // validate co-packed cache sourceTimestamps when FixedEpoch
	bool          includeVideo               = false;
	uint16_t      extraPackFlags             = 0;     // edition hints (SMF_FLAG_RESOURCE_BUILD, EDITION_D3_2004/2019)
	unsigned      threads                    = 1;
	bool          forceNoCompression         = false; // optional diagnostic/test override
};

struct PackStats
{
	uint32_t entryCount         = 0;
	uint32_t storeEntries       = 0;
	uint32_t lz4Entries         = 0;
	uint32_t align4kEntries     = 0;
	uint32_t ubc1Entries        = 0;
	uint64_t totalUncompressed  = 0;
	uint64_t totalStoredPayload = 0;
	uint64_t indexBytes         = 0;
	uint64_t totalFileBytes     = 0;
};

// Classification helpers exposed for unit/self testing
bool IsVideoExtension( const std::string& canonPath );
bool IsForcedStoreExtension( const std::string& canonPath );
bool IsLoadTimeCompressiblePath( const std::string& canonPath );
bool IsCacheableRawSourcePath( const std::string& canonPath );
bool IsModelSourcePath( const std::string& canonPath );
bool IsPagedUbc1Payload( const uint8_t* data, size_t len ) noexcept;

// Maps a generated/* cache path to candidate raw source paths for --release validation.
std::vector<std::string> CandidateRawSourcesForCache( const std::string& canonCachePath );

// Classifies a canonical path into the 10-pack base topology filename
// (e.g. "00_boot.smf", "20_textures.smf", ..., "70_classic.smf").
std::string ClassifyBasePackName( const std::string& canonPath );

// Encode a single entry payload into chunked LZ4-HC (level 9) obeying strict '<' per chunk
// and the 85% / >= 64 B savings threshold. Returns true if compressed output was chosen.
bool EncodeLz4ChunkedPayload(
	const uint8_t* rawData,
	size_t rawLen,
	std::vector<uint8_t>& outEncoded );

// Write a deterministic SMF1 pack file atomically.
// Returns exit code semantics: 0 on success, 2 on policy/CLI/I/O error (with err populated).
int WriteSmfPack(
	const std::string& outPath,
	const IngestResult& input,
	const PackOptions& opts,
	PackStats* outStats,
	std::string& err );

} // namespace smfpack
