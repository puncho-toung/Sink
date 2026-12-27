/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

SMF1 archive reader, ReadEntryHeader probe, --strict verifier, unpacker,
inspector, and diff engine for standalone smfpack.

===========================================================================
*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../../idlib/containers/SmfFormat.h"
#include "SmfIngest.h"
#include "SmfPackIO.h"

namespace smfpack
{

class SmfArchive
{
public:
	bool Open( const std::string& path, bool strictIndexPad, std::string& err );
	void Close() noexcept;

	const smfHeader_t&      Header() const noexcept { return header_; }
	const smfIndexLayout_t& Layout() const noexcept { return layout_; }
	const OSFileReader&     File() const noexcept { return file_; }

	const smfEntry_t*    Entries() const noexcept;
	const smfHashSlot_t* HashSlots() const noexcept;
	const char*          StringPool() const noexcept;

	std::string EntryName( uint32_t idx ) const;
	int32_t     FindEntry( const char* canonPath, uint16_t len ) const noexcept;

private:
	OSFileReader     file_;
	smfHeader_t      header_{};
	smfIndexLayout_t layout_{};
	AlignedBuffer    indexSlab_;
};

// Exact mirror of runtime idSmfContainer::ReadEntryHeader (WP-SMF §2.1):
// Reads up to min(maxBytes, 65536) leading uncompressed bytes with zero heap allocation.
bool ReadEntryHeader(
	const SmfArchive& arch,
	uint32_t entryIdx,
	void* dst,
	size_t maxBytes,
	size_t& outBytesRead,
	std::string& err );

// Reads and decodes a full entry, validating uncompressedCRC32.
bool ReadEntryAll(
	const SmfArchive& arch,
	uint32_t entryIdx,
	std::vector<uint8_t>& out,
	std::string& err );

struct VerifyReport
{
	uint32_t entryCount        = 0;
	uint32_t storeEntries      = 0;
	uint32_t lz4Entries        = 0;
	uint32_t zeroByteEntries   = 0;
	uint32_t align4kEntries    = 0;
	uint32_t ubc1Entries       = 0;
	uint64_t totalUncompressed = 0;
	uint64_t totalStored       = 0;
	uint64_t totalGapBytes     = 0;
	uint64_t totalFileBytes    = 0;
};

// Full streaming verifier: header, index, O(N log N) extent disjointness,
// streaming storedCRC32 + uncompressedCRC32 for every entry, and (--strict)
// every gap/alignment/index pad byte == 0x00, pool tiling, flag consistency,
// and canonical hash-slot order.
// Sets *outIoError = true when the file could not be opened/read (exit 2 vs exit 1).
bool VerifySmfArchive(
	const std::string& path,
	bool strict,
	VerifyReport* outReport,
	std::string& err,
	bool* outIoError = nullptr );

// Unpacks entries (optionally filtered by SmfMatchPatternCI) into dstDir atomically.
bool UnpackSmfArchive(
	const std::string& smfPath,
	const std::string& dstDir,
	const std::string& pattern,
	uint32_t* outExtracted,
	std::string& err );

// Prints human-readable or --json inspection output to stdout.
bool InspectSmfArchive(
	const std::string& smfPath,
	bool jsonOutput,
	bool bySize,
	std::string& err );

// Prints entry listing (optionally filtered by SmfMatchPatternCI) to stdout.
bool ListSmfArchive(
	const std::string& smfPath,
	const std::string& pattern,
	bool longFormat,
	std::string& err );

struct DiffOptions
{
	bool ignoreTime            = false;
	bool ignoreEncoding        = false;
	int  vfsPriority           = 0; // priority for vfs:<dir> specs (matches engine default fs_resourceLoadPriority 0)
	bool includeRuntimeMutable = false;
	bool quiet                 = false;
};

struct DiffStats
{
	uint32_t comparedCount    = 0;
	uint32_t missingInRhs     = 0;
	uint32_t extraInRhs       = 0;
	uint32_t contentDiffs     = 0;
	uint32_t timestampDiffs   = 0;
	uint32_t encodingDiffs    = 0;
};

// Diff two targets: <a.smf> <b.smf>, vfs:<dir>, or smf:<dir>.
// Returns exit code: 0 = identical, 1 = differences found, 2 = I/O or format error.
int DiffTargets(
	const std::string& lhsSpec,
	const std::string& rhsSpec,
	const DiffOptions& opts,
	DiffStats* outStats,
	std::string& err );

} // namespace smfpack
