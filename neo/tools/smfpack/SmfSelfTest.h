/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2024-2026 Robert Beckebans

Gate SMF-1 comprehensive automated self-test suite for smfpack.

===========================================================================
*/

#pragma once

namespace smfpack
{

// Runs the complete Gate SMF-1 automated self-test suite (CRC32, glob,
// round-trip pack/verify/unpack/diff, ReadEntryHeader, --release & --timestamp
// policies, legacy .resources/.pk4 ingestors, and all 19 malformed fuzz cases).
// Returns 0 on PASS, 1 on FAIL.
int RunSelfTest();

} // namespace smfpack
