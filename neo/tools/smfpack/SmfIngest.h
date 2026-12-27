/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

Read-only legacy .resources, .pk4 (ZIP via zlib), .smf, and loose directory
ingestors for standalone smfpack.

===========================================================================
*/

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../../idlib/containers/SmfFormat.h"

namespace smfpack
{

static constexpr uint32_t kResourceFileMagic  = 0xD000000Du;
static constexpr uint32_t kDoom3Pak0Checksum  = 0x28D208F1u;

enum class SourceKind : uint8_t
{
	LooseFile = 0,
	ResourceEntry,
	ZipEntry,
	SmfEntry,
	MemoryBuffer
};

struct SourceEntry
{
	std::string          canonPath;
	SourceKind           kind             = SourceKind::LooseFile;
	std::string          containerOSPath; // OS file path (loose file or container)
	uint64_t             rawOffset        = 0; // payload offset (.resources/.smf) or local header offset (.pk4)
	uint64_t             compressedSize   = 0; // storedSize (.smf) or compressedSize (.pk4)
	uint64_t             uncompressedSize = 0;
	uint32_t             expectedCrc32    = 0; // ZIP CRC32 or SMF uncompressedCRC32
	bool                 hasExpectedCrc32 = false;
	uint16_t             zipMethod        = 0; // 0=STORE, 8=DEFLATE
	uint8_t              smfCompression   = SMF_COMP_NONE;
	int64_t              timestamp        = 0; // UTC Unix seconds (>= 0)
	std::vector<uint8_t> memData;              // populated only when kind == MemoryBuffer
};

struct IngestResult
{
	std::map<std::string, SourceEntry> entries; // canonPath -> winning SourceEntry
	std::vector<std::string>           inputOrder; // canonical paths in first-seen order (for --ordered)
	uint16_t                           editionFlags = 0; // SMF_FLAG_RESOURCE_BUILD / EDITION_D3_2004 / EDITION_D3_2019
	uint32_t                           skippedBinaryPaks = 0;
	uint32_t                           shadowedEntries = 0; // entries overwritten by a different higher-precedence source
};

struct LooseFilterOptions
{
	bool excludeContainers       = true;  // exclude *.smf, *.pk4, *.resources
	bool excludeGenerated        = false; // exclude generated/* (default true for pack without --release)
	bool excludeRuntimeMutable   = false; // exclude savegames/, screenshots/, *.dll/*.so, logs, configs, authoring _tb/_bl/*.blend
};

bool IsExcludedRuntimeOrAuthoringPath( const std::string& canonPath );

// Read raw uncompressed bytes for any SourceEntry.
bool ReadSourceEntryBytes( const SourceEntry& entry, std::vector<uint8_t>& out, std::string& err );

// Stream raw uncompressed bytes in bounded <= 64 KiB chunks (supports up to 16 GiB STORE entries in O(64 KiB) RAM).
bool StreamSourceEntry(
	const SourceEntry& entry,
	const std::function<bool( const uint8_t*, size_t, std::string& )>& sink,
	std::string& err );

// Read canonical path ordering from a .resources archive (e.g. _ordered.resources) for 00_boot.smf ORDERED_LAYOUT.
bool ReadResourceEntryOrder( const std::string& osPath, std::vector<std::string>& outOrder, std::string& err );

// Individual container ingestors (later calls overwrite earlier entries for same canonPath).
bool IngestResourceFile( const std::string& osPath, IngestResult& acc, std::string& err );
bool IngestZipFile( const std::string& osPath, IngestResult& acc, std::string& err, bool* outSkippedBinaryConf = nullptr );
bool IngestSmfFile( const std::string& osPath, IngestResult& acc, std::string& err );
bool IngestLooseDirectory( const std::string& dirPath, const LooseFilterOptions& filter, IngestResult& acc, std::string& err );

// Full VFS directory ingestors matching engine precedence:
//   priority == 0: loose > .pk4 > .smf > .resources
//   priority == 1: .pk4 > .smf > .resources > loose
//   packsOnly == true: ingest packs only (.pk4 > .smf > .resources, skipping loose files)
bool IngestVfsDirectory(
	const std::string& dirPath,
	int priority,
	const LooseFilterOptions& looseFilter,
	IngestResult& acc,
	std::string& err,
	bool packsOnly = false );

// Mount all *.smf in <dir> and <dir>/maps in VFS precedence order.
bool IngestSmfDirectory( const std::string& dirPath, IngestResult& acc, std::string& err );

// Check for Doom 3 2019 marker entry and set SMF_FLAG_EDITION_D3_2019 if present.
void DetectEditionHints( IngestResult& acc );

} // namespace smfpack
