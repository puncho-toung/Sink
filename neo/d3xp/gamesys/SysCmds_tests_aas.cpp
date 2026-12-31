/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "SysCmds_local.h"
#include "../physics/Physics_SJWorld.h"
#include "../ai/AAS_local.h"
#include "../ai/AAS_router.h"
#include "../../aas/AASFile_local.h"
#include "../../idlib/hashing/FNV64.h"
#include "../../framework/Prefetch.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

extern idCVar aas_runtimeFixes;

/*
==================
Cmd_AASDumpText_f

WP-AD7: Always-available (including retail) text dumper for binary/loaded AAS files.
==================
*/
void Cmd_AASDumpText_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: aasDumpText <aasPath> [outPath]\n" );
		return;
	}
	const idStr aasPath = args.Argv( 1 );
	const idStr outPath = ( args.Argc() >= 3 ) ? idStr( args.Argv( 2 ) ) : ( aasPath + ".dump.aas" );
	if( outPath.Length() == 0 || outPath[0] == '/' || outPath[0] == '\\' ||
			outPath.Find( ".." ) >= 0 || outPath.Find( "::" ) >= 0 || outPath.Find( ':' ) >= 0 )
	{
		gameLocal.Warning( "aasDumpText: invalid output path '%s'", outPath.c_str() );
		return;
	}

	for( int i = 0; i < gameLocal.NumAAS(); i++ )
	{
		idAASLocal* local = static_cast<idAASLocal*>( gameLocal.GetAAS( i ) );
		if( local != NULL && local->GetFile() != NULL &&
				( idStr::Icmp( local->GetFile()->GetName(), aasPath.c_str() ) == 0 ||
				  idStr::Icmp( local->GetFile()->GetLoadedPath(), aasPath.c_str() ) == 0 ) )
		{
			if( local->GetFile()->DumpText( outPath.c_str() ) )
			{
				gameLocal.Printf( "aasDumpText: dumped loaded '%s' -> '%s'\n", aasPath.c_str(), outPath.c_str() );
			}
			else
			{
				gameLocal.Warning( "aasDumpText: failed to dump '%s' -> '%s'", aasPath.c_str(), outPath.c_str() );
			}
			return;
		}
	}

	idAASFileLocal file;
	const bool isBaas = ( aasPath.Length() > 5 && idStr::Icmp( aasPath.c_str() + aasPath.Length() - 5, ".baas" ) == 0 );
	const bool loaded = isBaas ? file.LoadBinary( aasPath, 0 ) : file.Load( aasPath, 0 );
	if( !loaded )
	{
		gameLocal.Warning( "aasDumpText: failed to load '%s'", aasPath.c_str() );
		return;
	}
	if( file.DumpText( outPath.c_str() ) )
	{
		gameLocal.Printf( "aasDumpText: dumped '%s' -> '%s'\n", aasPath.c_str(), outPath.c_str() );
	}
	else
	{
		gameLocal.Warning( "aasDumpText: failed to dump '%s' -> '%s'", aasPath.c_str(), outPath.c_str() );
	}
}

/*
==================
Cmd_AASVerifyBinary_f

WP-AD7: Always-available (including retail) .baas binary verifier.
==================
*/
void Cmd_AASVerifyBinary_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: aasVerifyBinary <aasPath>\n" );
		return;
	}
	idStr report;
	const bool ok = idAASFile::VerifyBinaryFile( args.Argv( 1 ), report );
	gameLocal.Printf( "aasVerifyBinary (%s): %s%s%s\n",
					  args.Argv( 1 ),
					  ok ? "PASS" : "FAIL",
					  report.IsEmpty() ? "" : " - ",
					  report.c_str() );
}

#if !defined( ID_RETAIL )
/*
==================
AASBinaryTest_CompareFilesStream
==================
*/
static bool AASBinaryTest_CompareFilesStream( const char* pathA, const char* pathB )
{
	idFile* fa = fileSystem->OpenFileRead( pathA );
	idFile* fb = fileSystem->OpenFileRead( pathB );
	if( fa == NULL || fb == NULL )
	{
		if( fa != NULL )
		{
			fileSystem->CloseFile( fa );
		}
		if( fb != NULL )
		{
			fileSystem->CloseFile( fb );
		}
		return false;
	}
	const int lenA = fa->Length();
	const int lenB = fb->Length();
	bool equal = ( lenA >= 0 && lenA == lenB );
	if( equal )
	{
		byte bufA[65536];
		byte bufB[65536];
		int remaining = lenA;
		while( remaining > 0 )
		{
			const int chunk = Min( remaining, ( int )sizeof( bufA ) );
			if( fa->Read( bufA, chunk ) != chunk || fb->Read( bufB, chunk ) != chunk )
			{
				equal = false;
				break;
			}
			if( memcmp( bufA, bufB, ( size_t )chunk ) != 0 )
			{
				equal = false;
				break;
			}
			remaining -= chunk;
		}
	}
	fileSystem->CloseFile( fa );
	fileSystem->CloseFile( fb );
	return equal;
}

/*
==================
AASBinaryTest_ParseAsciiHeaderCRC
==================
*/
static bool AASBinaryTest_ParseAsciiHeaderCRC( const char* aasPath, uint32& outCRC )
{
	idFile* f = fileSystem->OpenFileRead( aasPath );
	if( f == NULL )
	{
		return false;
	}
	char header[512];
	const int len = f->Read( header, sizeof( header ) - 1 );
	fileSystem->CloseFile( f );
	if( len <= 0 )
	{
		return false;
	}
	header[len] = '\0';
	idLexer lexer( header, len, aasPath, LEXFL_NOERRORS | LEXFL_NOWARNINGS | LEXFL_NOFATALERRORS );
	idToken token;
	if( lexer.ReadToken( &token ) && token == AAS_FILEID &&
			lexer.ReadToken( &token ) && token == AAS_FILEVERSION &&
			lexer.ReadToken( &token ) && token.type == TT_NUMBER )
	{
		outCRC = token.GetUnsignedLongValue();
		return true;
	}
	return false;
}

/*
==================
AASBinaryTest_RunB

Gate AAS-B: .baas verification, offset-12 CRC parity, DumpText byte parity, WorldDigest check,
10-case corrupt/truncated/OOB/cyclic .baas fuzz harness, and ASCII fallback.
==================
*/
static bool AASBinaryTest_RunB()
{
	int passed = 0;
	int failed = 0;
	auto Check = [&]( bool cond, const char* msg )
	{
		if( cond )
		{
			passed++;
		}
		else
		{
			failed++;
			gameLocal.Printf( "  [FAIL] Gate AAS-B: %s\n", msg );
		}
	};

	Check( sizeof( baasHeader_t ) == 128, "sizeof(baasHeader_t) == 128" );

	// 1. Live map loaded AAS verification (when .baas exists on disk)
	int liveBaasChecked = 0;
	for( int i = 0; i < gameLocal.NumAAS(); i++ )
	{
		const idAASLocal* local = static_cast<const idAASLocal*>( gameLocal.GetAAS( i ) );
		if( local == NULL || local->GetFile() == NULL )
		{
			continue;
		}
		const idStr aasName = local->GetFile()->GetName();
		const idStr baasName = aasName + ".baas";
		resolvedFile_t locBaas;
		if( !fileSystem->LocateFile( baasName.c_str(), locBaas, FSFLAG_SEARCH_DIRS ) )
		{
			continue;
		}
		liveBaasChecked++;

		idStr verifyReport;
		const bool verifyOk = idAASFile::VerifyBinaryFile( aasName.c_str(), verifyReport );
		Check( verifyOk, verifyOk ? "" : va( "VerifyBinaryFile(%s) failed: %s", aasName.c_str(), verifyReport.c_str() ) );

		baasHeader_t hdr = {};
		const bool hdrOk = idAASFile::ReadBinaryHeader( baasName.c_str(), hdr );
		Check( hdrOk, hdrOk ? "" : va( "ReadBinaryHeader(%s) failed", baasName.c_str() ) );

		byte rawHdr[128] = {};
		idFile* bf = fileSystem->OpenFileRead( baasName.c_str() );
		const bool readRaw = ( bf != NULL && bf->Read( rawHdr, 128 ) == 128 );
		if( bf != NULL )
		{
			fileSystem->CloseFile( bf );
		}
		uint32 rawCrc12 = 0;
		memcpy( &rawCrc12, rawHdr + 12, sizeof( rawCrc12 ) );
		rawCrc12 = LittleLong( rawCrc12 );
		const bool rawMatch = ( readRaw && hdrOk && rawCrc12 == hdr.geometryCRC );
		Check( rawMatch, rawMatch ? "" : va( "raw offset-12 geometryCRC mismatch (%s)", baasName.c_str() ) );

		resolvedFile_t locAas;
		if( fileSystem->LocateFile( aasName.c_str(), locAas, FSFLAG_SEARCH_DIRS ) )
		{
			uint32 asciiCRC = 0;
			const bool crcMatch = ( hdrOk && AASBinaryTest_ParseAsciiHeaderCRC( aasName.c_str(), asciiCRC ) && asciiCRC == hdr.geometryCRC );
			Check( crcMatch, crcMatch ? "" : va( ".baas offset-12 CRC != ASCII 3rd token (%s)", aasName.c_str() ) );

			idAASFileLocal binFile;
			const idStr dumpTmp = "tests/ad7_b_live_dump.aas";
			fileSystem->RemoveFile( dumpTmp.c_str() );
			const bool loadedBin = binFile.LoadBinary( baasName, 0 );
			const bool dumped = loadedBin && binFile.DumpText( dumpTmp.c_str() );
			const bool byteIdentical = dumped && AASBinaryTest_CompareFilesStream( dumpTmp.c_str(), aasName.c_str() );
			fileSystem->RemoveFile( dumpTmp.c_str() );
			Check( byteIdentical, byteIdentical ? "" : va( "DumpText not byte-identical to on-disk ASCII (%s)", aasName.c_str() ) );
		}
	}
	if( liveBaasChecked == 0 )
	{
		gameLocal.Printf( "  [INFO] Gate AAS-B: no live map .baas found on disk; running synthetic parity + fuzz suite\n" );
	}

	// 2. WorldDigest determinism & ReadBinaryHeader negative path
	const uint32 wd1 = mapGraphDirector.WorldDigest();
	const uint32 wd2 = mapGraphDirector.WorldDigest();
	Check( wd1 == wd2, "MapGraphDirector::WorldDigest deterministic across calls" );

	baasHeader_t missingHdr = {};
	Check( !idAASFile::ReadBinaryHeader( "tests/nonexistent_ad7.aas48.baas", missingHdr ),
		   "ReadBinaryHeader returns false on missing file" );

	// 3. Synthetic .baas parity, 10-case fuzz harness, and ASCII fallback
	const char* tinyAasPath = "tests/ad7_fuzz.aas_ad7test";
	const char* tinyBaasPath = "tests/ad7_fuzz.aas_ad7test.baas";
	const char* tinyDumpA = "tests/ad7_fuzz_dump_a.aas";
	const char* tinyDumpB = "tests/ad7_fuzz_dump_b.aas";

	struct fuzzCleanup_t
	{
		const char* p1;
		const char* p2;
		const char* p3;
		const char* p4;
		fuzzCleanup_t( const char* a, const char* b, const char* c, const char* d ) : p1( a ), p2( b ), p3( c ), p4( d ) {}
		~fuzzCleanup_t()
		{
			fileSystem->RemoveFile( p1 );
			fileSystem->RemoveFile( p2 );
			fileSystem->RemoveFile( p3 );
			fileSystem->RemoveFile( p4 );
		}
	} cleanup( tinyAasPath, tinyBaasPath, tinyDumpA, tinyDumpB );

	const char* tinyText =
		"DewmAAS \"1.07\"\n"
		"12345\n"
		"settings\n"
		"{\n"
		"\tbboxes { (-16 -16 0)-(16 16 72) }\n"
		"\tusePatches = 0\n"
		"\twriteBrushMap = 0\n"
		"\tplayerFlood = 0\n"
		"\tallowSwimReachabilities = 0\n"
		"\tallowFlyReachabilities = 0\n"
		"\tfileExtension = \"aas_ad7test\"\n"
		"\tgravity = (0 0 -1066)\n"
		"\tmaxStepHeight = 14\n"
		"\tmaxBarrierHeight = 32\n"
		"\tmaxWaterJumpHeight = 20\n"
		"\tmaxFallHeight = 64\n"
		"\tminFloorCos = 0.7\n"
		"\ttt_barrierJump = 100\n"
		"\ttt_startCrouching = 100\n"
		"\ttt_waterJump = 100\n"
		"\ttt_startWalkOffLedge = 100\n"
		"}\n"
		"planes 2 {\n"
		"\t0 ( 0 0 1 0 )\n"
		"\t1 ( 1 0 0 0 )\n"
		"}\n"
		"vertices 1 {\n"
		"\t0 ( 0 0 0 )\n"
		"}\n"
		"edges 1 {\n"
		"\t0 ( 0 0 )\n"
		"}\n"
		"edgeIndex 0 {\n"
		"}\n"
		"faces 1 {\n"
		"\t0 ( 0 0 0 0 0 0 )\n"
		"}\n"
		"faceIndex 0 {\n"
		"}\n"
		"areas 3 {\n"
		"\t0 ( 0 0 0 0 0 0 ) 0 {\n"
		"\t}\n"
		"\t1 ( 64 0 0 0 1 0 ) 1 {\n"
		"\t\t2 2 (-16 0 0) (16 0 0) 0 10\n"
		"\t}\n"
		"\t2 ( 64 0 0 0 1 1 ) 0 {\n"
		"\t}\n"
		"}\n"
		"nodes 2 {\n"
		"\t0 ( 0 0 0 )\n"
		"\t1 ( 1 -2 -1 )\n"
		"}\n"
		"portals 1 {\n"
		"\t0 ( 0 0 0 0 0 )\n"
		"}\n"
		"portalIndex 0 {\n"
		"}\n"
		"clusters 2 {\n"
		"\t0 ( 0 0 0 0 )\n"
		"\t1 ( 2 2 0 0 )\n"
		"}\n";

	fileSystem->RemoveFile( tinyAasPath );
	fileSystem->RemoveFile( tinyBaasPath );
	Check( fileSystem->WriteFile( tinyAasPath, tinyText, ( int )strlen( tinyText ), "fs_savepath" ) == ( int )strlen( tinyText ),
		   "wrote synthetic ASCII test AAS" );

	idAASFileLocal tinyFile;
	const bool loadedTinyText = tinyFile.LoadText( tinyAasPath, 12345u );
	Check( loadedTinyText, "LoadText succeeded on synthetic AAS" );
	if( loadedTinyText )
	{
		tinyFile.NormalizeToReloadedState( tinyAasPath, 12345u );
		Check( tinyFile.WriteBinary( tinyBaasPath, 12345u ), "WriteBinary succeeded on synthetic AAS" );

		baasHeader_t tinyHdr;
		Check( idAASFile::ReadBinaryHeader( tinyBaasPath, tinyHdr ) && tinyHdr.geometryCRC == 12345u,
			   "synthetic .baas ReadBinaryHeader geometryCRC == 12345" );

		idAASFileLocal tinyReload;
		const bool reloadedTinyBin = tinyReload.LoadBinary( tinyBaasPath, 12345u );
		const bool dumpedA = tinyFile.DumpText( tinyDumpA );
		const bool dumpedB = reloadedTinyBin && tinyReload.DumpText( tinyDumpB );
		Check( dumpedA && dumpedB && AASBinaryTest_CompareFilesStream( tinyDumpA, tinyDumpB ),
			   "synthetic normalized vs reloaded .baas DumpText byte-identical" );
	}

	byte* rawData = NULL;
	const int rawLen = fileSystem->ReadFile( tinyBaasPath, ( void** )&rawData );
	std::vector<byte> validBaas;
	if( rawLen > 0 && rawData != NULL )
	{
		validBaas.assign( rawData, rawData + rawLen );
		fileSystem->FreeFile( rawData );
	}
	else if( rawData != NULL )
	{
		fileSystem->FreeFile( rawData );
	}

	Check( validBaas.size() >= sizeof( baasHeader_t ), "read synthetic .baas bytes for fuzz harness" );
	if( validBaas.size() >= sizeof( baasHeader_t ) )
	{
		auto rdU32 = []( const byte* p ) -> uint32
		{
			uint32 v = 0;
			memcpy( &v, p, sizeof( v ) );
			return LittleLong( v );
		};
		auto wrU32 = []( byte* p, uint32 v )
		{
			v = LittleLong( v );
			memcpy( p, &v, sizeof( v ) );
		};
		auto rdU64 = []( const byte* p ) -> uint64
		{
			uint64 lo = 0, hi = 0;
			uint32 v0 = 0, v1 = 0;
			memcpy( &v0, p, 4 );
			memcpy( &v1, p + 4, 4 );
			lo = LittleLong( v0 );
			hi = LittleLong( v1 );
			return lo | ( hi << 32 );
		};
		auto wrU64 = []( byte* p, uint64 v )
		{
			uint32 v0 = LittleLong( ( uint32 )( v & 0xFFFFFFFFull ) );
			uint32 v1 = LittleLong( ( uint32 )( v >> 32 ) );
			memcpy( p, &v0, 4 );
			memcpy( p + 4, &v1, 4 );
		};

		const uint32 origHdrCrc = rdU32( validBaas.data() + 100 );
		bool hdrCrcCovers100 = ( CRC32_BlockChecksum( validBaas.data(), 100 ) == origHdrCrc );
		if( !hdrCrcCovers100 )
		{
			std::vector<byte> tmp( validBaas.begin(), validBaas.begin() + 128 );
			memset( tmp.data() + 100, 0, 4 );
			Check( CRC32_BlockChecksum( tmp.data(), 128 ) == origHdrCrc, "identified headerCRC32 range" );
		}

		auto recomputeHeaderCRC = [&]( std::vector<byte>& buf )
		{
			if( hdrCrcCovers100 )
			{
				wrU32( buf.data() + 100, CRC32_BlockChecksum( buf.data(), 100 ) );
			}
			else
			{
				memset( buf.data() + 100, 0, 4 );
				wrU32( buf.data() + 100, CRC32_BlockChecksum( buf.data(), 128 ) );
			}
		};

		const uint32 numSec = rdU32( validBaas.data() + 84 );
		const uint64 dirOff = rdU64( validBaas.data() + 88 );
		const uint64 dirBytes = ( dirOff < validBaas.size() ) ? ( validBaas.size() - dirOff ) : 0;
		const size_t entrySize = ( numSec > 0 && dirBytes % numSec == 0 ) ? ( size_t )( dirBytes / numSec ) : 0;
		Check( numSec > 0 && entrySize >= 20, "located trailing section directory" );

		// Discover sectionDir entry field offsets dynamically from valid sections
		size_t fOff = 0, fSz = 0, fCrc = 0;
		bool fSz64 = true;
		bool foundLayout = false;
		if( entrySize >= 20 )
		{
			struct candLayout_t { size_t offPos; size_t szPos; bool sz64; size_t crcPos; };
			const candLayout_t cands[] =
			{
				{ 4, 12, true, 24 },
				{ 4, 12, true, 20 },
				{ 8, 16, true, 24 },
				{ 8, 16, true, 28 },
				{ 8, 16, false, 20 },
				{ 4, 8, false, 16 }
			};
			for( size_t ci = 0; ci < sizeof( cands ) / sizeof( cands[0] ) && !foundLayout; ci++ )
			{
				const candLayout_t& c = cands[ci];
				if( c.crcPos + 4 > entrySize || c.offPos + 8 > entrySize || c.szPos + ( c.sz64 ? 8 : 4 ) > entrySize )
				{
					continue;
				}
				const byte* e0 = validBaas.data() + dirOff;
				const uint64 o0 = rdU64( e0 + c.offPos );
				const uint64 s0 = c.sz64 ? rdU64( e0 + c.szPos ) : ( uint64 )rdU32( e0 + c.szPos );
				const uint32 c0 = rdU32( e0 + c.crcPos );
				if( o0 < dirOff && s0 <= dirOff - o0 &&
						CRC32_BlockChecksum( validBaas.data() + o0, ( int )s0 ) == c0 )
				{
					fOff = c.offPos;
					fSz = c.szPos;
					fSz64 = c.sz64;
					fCrc = c.crcPos;
					foundLayout = true;
				}
			}
		}
		Check( foundLayout, "resolved section directory entry layout via CRC32 match" );

		auto findSection = [&]( const char* fourCC, size_t& outEntryOff, uint64& outOff, uint64& outSz ) -> bool
		{
			if( !foundLayout )
			{
				return false;
			}
			for( uint32 s = 0; s < numSec; s++ )
			{
				const size_t eOff = ( size_t )dirOff + size_t( s ) * entrySize;
				if( memcmp( validBaas.data() + eOff, fourCC, 4 ) == 0 )
				{
					outEntryOff = eOff;
					outOff = rdU64( validBaas.data() + eOff + fOff );
					outSz = fSz64 ? rdU64( validBaas.data() + eOff + fSz ) : ( uint64 )rdU32( validBaas.data() + eOff + fSz );
					return true;
				}
			}
			return false;
		};

		auto testFuzzCase = [&]( const char* label, const std::vector<byte>& buf )
		{
			fileSystem->WriteFile( tinyBaasPath, buf.data(), ( int )buf.size(), "fs_savepath" );
			idAASFileLocal fuzzLoad;
			const bool ok = fuzzLoad.LoadBinary( tinyBaasPath, 0 );
			Check( !ok, !ok ? "" : va( "fuzz case accepted when expected reject: %s", label ) );
		};

		// Case 1: Truncated header (< 128 B)
		{
			std::vector<byte> b( validBaas.begin(), validBaas.begin() + 64 );
			testFuzzCase( "truncated header (64 B)", b );
		}
		// Case 2: Bad magic
		{
			std::vector<byte> b = validBaas;
			b[2] = 'X';
			b[3] = 'X';
			testFuzzCase( "bad magic", b );
		}
		// Case 3: Version 99 (with recomputed headerCRC32)
		{
			std::vector<byte> b = validBaas;
			wrU32( b.data() + 4, 99u );
			recomputeHeaderCRC( b );
			testFuzzCase( "formatVersion == 99", b );
		}
		// Case 4: Corrupted headerCRC32
		{
			std::vector<byte> b = validBaas;
			b[100] ^= 0x01;
			testFuzzCase( "corrupted headerCRC32", b );
		}
		// Case 5: Nonzero reserved field (with recomputed headerCRC32)
		{
			std::vector<byte> b = validBaas;
			b[112] = 1;
			recomputeHeaderCRC( b );
			testFuzzCase( "nonzero reserved[0]", b );
		}
		// Case 6: Bogus sectionDirOffset (with recomputed headerCRC32)
		{
			std::vector<byte> b = validBaas;
			wrU64( b.data() + 88, ( uint64 )b.size() + 1024ull );
			recomputeHeaderCRC( b );
			testFuzzCase( "bogus sectionDirOffset", b );
		}
		// Case 7: Corrupted sectionsCRC32 (with recomputed headerCRC32)
		{
			std::vector<byte> b = validBaas;
			b[104] ^= 0x01;
			recomputeHeaderCRC( b );
			testFuzzCase( "corrupted sectionsCRC32", b );
		}

		size_t rhotEntry = 0, nodeEntry = 0;
		uint64 rhotOff = 0, rhotSz = 0, nodeOff = 0, nodeSz = 0;
		const bool hasRhot = findSection( "RHOT", rhotEntry, rhotOff, rhotSz );
		const bool hasNode = findSection( "NODE", nodeEntry, nodeOff, nodeSz );
		Check( hasRhot && rhotSz >= sizeof( aasReachHot_t ), "located RHOT section with >= 1 reach" );
		Check( hasNode && nodeSz >= 2 * sizeof( aasNode_t ), "located NODE section with >= 2 nodes" );

		// Case 8: Corrupted RHOT payload (stale section crc32)
		if( hasRhot && rhotSz > 0 )
		{
			std::vector<byte> b = validBaas;
			b[( size_t )rhotOff] ^= 0x01;
			testFuzzCase( "corrupted RHOT payload (section crc32 mismatch)", b );
		}

		// Case 9: OOB toAreaNum in RHOT with recomputed valid section/dir/header CRCs
		if( hasRhot && rhotSz >= sizeof( aasReachHot_t ) )
		{
			std::vector<byte> b = validBaas;
			wrU32( b.data() + rhotOff + 4, 999999u );	// aasReachHot_t::toAreaNum at offset 4
			wrU32( b.data() + rhotEntry + fCrc, CRC32_BlockChecksum( b.data() + rhotOff, ( int )rhotSz ) );
			wrU32( b.data() + 104, CRC32_BlockChecksum( b.data() + dirOff, ( int )dirBytes ) );
			recomputeHeaderCRC( b );
			testFuzzCase( "OOB toAreaNum in RHOT with valid CRCs", b );
		}

		// Case 10: Cyclic nodes[] tree with recomputed valid CRCs (caught without stack overflow)
		if( hasNode && nodeSz >= 2 * sizeof( aasNode_t ) )
		{
			std::vector<byte> b = validBaas;
			wrU32( b.data() + nodeOff + sizeof( aasNode_t ) + 4, 1u );	// nodes[1].children[0] = 1 (self-cycle)
			wrU32( b.data() + nodeEntry + fCrc, CRC32_BlockChecksum( b.data() + nodeOff, ( int )nodeSz ) );
			wrU32( b.data() + 104, CRC32_BlockChecksum( b.data() + dirOff, ( int )dirBytes ) );
			recomputeHeaderCRC( b );
			testFuzzCase( "cyclic nodes[] tree with valid CRCs", b );
		}

		// Case 11: Load() falls back cleanly to ASCII when .baas is corrupt
		{
			const bool savedLoadBin = aas_loadBinary.GetBool();
			aas_loadBinary.SetBool( true );
			idAASFileLocal fbLoad;
			const bool okFb = fbLoad.Load( tinyAasPath, 12345u );
			aas_loadBinary.SetBool( savedLoadBin );
			Check( okFb && !fbLoad.LoadedFromBinary(), "Load() falls back cleanly to ASCII on corrupt .baas" );
		}
	}

	gameLocal.Printf( "aasBinaryTest [b]: %d passed, %d failed\n", passed, failed );
	return ( failed == 0 );
}

/*
==================
AASBinaryTest_WriteMinimalStampedNlw5
==================
*/
static bool AASBinaryTest_WriteMinimalStampedNlw5( const char* path, uint64 aasHash64, uint64 rtdHash64,
		uint32 settingsHash32, uint32 runtimeFixes, uint32 profileMask, uint32 ord2to1, uint32 ord2to3 )
{
	struct bitWriter_t
	{
		std::vector<byte> bytes;
		uint64 bitPos = 0;
		void Put( uint32 val, uint32 width )
		{
			for( uint32 i = 0; i < width; )
			{
				const uint32 off = ( uint32 )( bitPos & 7u );
				const uint32 take = Min( 8u - off, width - i );
				if( off == 0 )
				{
					bytes.push_back( 0 );
				}
				bytes.back() |= ( byte )( ( ( val >> i ) & ( ( 1u << take ) - 1u ) ) << off );
				i += take;
				bitPos += take;
			}
		}
	};

	struct secItem_t
	{
		const char* name;
		std::vector<byte> data;
	};
	std::vector<secItem_t> secs;
	auto addSec = [&]( const char* name ) -> std::vector<byte>&
	{
		secs.push_back( { name, {} } );
		return secs.back().data;
	};
	auto putLE = []( std::vector<byte>& v, uint64 val, uint32 bytes )
	{
		for( uint32 i = 0; i < bytes; i++ )
		{
			v.push_back( ( byte )( ( val >> ( 8u * i ) ) & 0xFFu ) );
		}
	};

	// n = 3 enabled areas (areas 1,2,3); m = 1 waypoint (area 2 -> enabled 1)
	const uint32 n = 3;
	const uint32 K = 1;
	const uint32 wb = 1, tb = 4, oob = 1, iob = 2, farb = 2, hb = 1, hopb = 1, db = 8, lb = 0;

	{
		auto& meta = addSec( "meta" );
		putLE( meta, 5, 4 );	// version 5
		putLE( meta, n, 4 );
		putLE( meta, 1, 4 );	// NL
		putLE( meta, 4, 4 );	// maxPrefix
		putLE( meta, 4, 4 );	// maxBack
		putLE( meta, 1, 4 );	// ordBytes
		const uint32 levVals[13] = { 128, K, 1000, 1, wb, tb, oob, iob, farb, hb, hopb, db, lb };
		for( uint32 v : levVals )
		{
			putLE( meta, v, 4 );
		}
	}
	{
		auto& wa = addSec( "L0.wpArea" );
		putLE( wa, 1, 3 );	// enabled 1 = area 2
	}
	{
		bitWriter_t bw;
		bw.Put( 0, wb ); bw.Put( 11, tb ); bw.Put( 0, oob );	// enabled 0 -> wp 0 (t=11, ord=0)
		bw.Put( 0, wb ); bw.Put( 0, tb ); bw.Put( 1, oob );		// enabled 1 -> self
		bw.Put( 0, wb ); bw.Put( 11, tb ); bw.Put( 0, oob );	// enabled 2 -> wp 0 (t=11, ord=0)
		addSec( "L0.out" ) = std::move( bw.bytes );
	}
	{
		bitWriter_t bw;
		bw.Put( 0, wb ); bw.Put( 11, tb ); bw.Put( 0, iob ); bw.Put( ord2to1, farb );	// enabled 0
		bw.Put( 0, wb ); bw.Put( 0, tb ); bw.Put( 3, iob ); bw.Put( 3, farb );			// enabled 1 (self)
		bw.Put( 0, wb ); bw.Put( 11, tb ); bw.Put( 0, iob ); bw.Put( ord2to3, farb );	// enabled 2
		addSec( "L0.in" ) = std::move( bw.bytes );
	}
	{
		auto& hi = addSec( "L0.hopIndex" );
		putLE( hi, 0, 4 );
		putLE( hi, 0, 4 );
	}
	addSec( "L0.hops" );
	addSec( "L0.long" );
	addSec( "L0.paths" );
	{
		auto& ci = addSec( "L0.colIndex" );
		putLE( ci, 0, 4 );
		putLE( ci, 0, 4 );
	}
	addSec( "L0.table" );
	{
		auto& si = addSec( "startIndex" );
		auto& ci = addSec( "contIndex" );
		for( uint32 g = 0; g <= n; g++ )
		{
			putLE( si, 0, 4 );
			putLE( ci, 0, 4 );
		}
		addSec( "start" );
		addSec( "cont" );
	}
	{
		auto& st = addSec( "stamp" );
		putLE( st, 1, 4 );
		putLE( st, aasHash64, 8 );
		putLE( st, rtdHash64, 8 );
		putLE( st, settingsHash32, 4 );
		putLE( st, runtimeFixes, 4 );
		putLE( st, profileMask, 4 );
		putLE( st, 0, 4 );
	}

	std::vector<byte> blobBytes;
	const char magic[8] = { 'N', 'L', 'W', '2', 'P', 'A', 'C', 'K' };
	blobBytes.insert( blobBytes.end(), magic, magic + 8 );
	putLE( blobBytes, secs.size(), 4 );
	for( const secItem_t& s : secs )
	{
		char name[24] = {};
		const size_t copyLen = Min( ( size_t )23, strlen( s.name ) );
		memcpy( name, s.name, copyLen );
		blobBytes.insert( blobBytes.end(), name, name + 24 );
		putLE( blobBytes, s.data.size(), 8 );
		blobBytes.insert( blobBytes.end(), s.data.begin(), s.data.end() );
	}
	return fileSystem->WriteFile( path, blobBytes.data(), ( int )blobBytes.size(), "fs_savepath" ) == ( int )blobBytes.size();
}

/*
==================
AASBinaryTest_RunC

Gate AAS-C: router unit tests (nlw5 oob=13 / iob=14 / nlw4 / .nld4 refusal),
"stamp" contentHash64 / rtdContentHash64 / aas_runtimeFixes tamper refusal,
and idAASLocal::Init Keep check transitions.
==================
*/
static bool AASBinaryTest_RunC()
{
	int passed = 0;
	int failed = 0;
	auto Check = [&]( bool cond, const char* msg )
	{
		if( cond )
		{
			passed++;
		}
		else
		{
			failed++;
			gameLocal.Printf( "  [FAIL] Gate AAS-C: %s\n", msg );
		}
	};

	idStr unitReport;
	const bool unitOk = AAS_RunRouterBinaryUnitTests( unitReport );
	gameLocal.Printf( "%s", unitReport.c_str() );
	Check( unitOk, "AAS_RunRouterBinaryUnitTests passed" );

	const char* cAasPath = "tests/ad7_gatec.aas_ad7test";
	const char* cBaasPath = "tests/ad7_gatec.aas_ad7test.baas";
	const char* cListsPath = "tests/ad7_gatec.aas_ad7test.walk.nlw5";
	const char* cRtdPath = "tests/ad7_gatec.aas_ad7test.walk.rtd";
	const char* cTamperAasPath = "tests/ad7_gatec_tamper.aas_ad7test";

	const bool savedFixes = aas_runtimeFixes.GetBool();
	const bool savedLoadBin = aas_loadBinary.GetBool();

	struct gateCCleanup_t
	{
		const char* p1;
		const char* p2;
		const char* p3;
		const char* p4;
		const char* p5;
		bool fixes;
		bool loadBin;
		gateCCleanup_t( const char* a, const char* b, const char* c, const char* d, const char* e, bool f, bool l )
			: p1( a ), p2( b ), p3( c ), p4( d ), p5( e ), fixes( f ), loadBin( l ) {}
		~gateCCleanup_t()
		{
			aas_runtimeFixes.SetBool( fixes );
			aas_loadBinary.SetBool( loadBin );
			fileSystem->RemoveFile( p1 );
			fileSystem->RemoveFile( p2 );
			fileSystem->RemoveFile( p3 );
			fileSystem->RemoveFile( p4 );
			fileSystem->RemoveFile( p5 );
		}
	} cleanup( cAasPath, cBaasPath, cListsPath, cRtdPath, cTamperAasPath, savedFixes, savedLoadBin );

	auto makeTestAasText = []( int reachTime ) -> idStr
	{
		return idStr( va(
			"DewmAAS \"1.07\"\n"
			"12345\n"
			"settings\n"
			"{\n"
			"\tbboxes { (-16 -16 0)-(16 16 72) }\n"
			"\tusePatches = 0\n"
			"\twriteBrushMap = 0\n"
			"\tplayerFlood = 0\n"
			"\tallowSwimReachabilities = 0\n"
			"\tallowFlyReachabilities = 0\n"
			"\tfileExtension = \"aas_ad7test\"\n"
			"\tgravity = (0 0 -1066)\n"
			"\tmaxStepHeight = 14\n"
			"\tmaxBarrierHeight = 32\n"
			"\tmaxWaterJumpHeight = 20\n"
			"\tmaxFallHeight = 64\n"
			"\tminFloorCos = 0.7\n"
			"\ttt_barrierJump = 100\n"
			"\ttt_startCrouching = 100\n"
			"\ttt_waterJump = 100\n"
			"\ttt_startWalkOffLedge = 100\n"
			"}\n"
			"planes 2 {\n"
			"\t0 ( 0 0 1 0 )\n"
			"\t1 ( 1 0 0 0 )\n"
			"}\n"
			"vertices 1 {\n"
			"\t0 ( 0 0 0 )\n"
			"}\n"
			"edges 1 {\n"
			"\t0 ( 0 0 )\n"
			"}\n"
			"edgeIndex 0 {\n"
			"}\n"
			"faces 1 {\n"
			"\t0 ( 0 0 0 0 0 0 )\n"
			"}\n"
			"faceIndex 0 {\n"
			"}\n"
			"areas 4 {\n"
			"\t0 ( 0 0 0 0 0 0 ) 0 {\n"
			"\t}\n"
			"\t1 ( 64 0 0 0 1 0 ) 1 {\n"
			"\t\t2 2 (0 0 0) (0 0 0) 0 %d\n"
			"\t}\n"
			"\t2 ( 64 0 0 0 1 1 ) 2 {\n"
			"\t\t2 1 (0 0 0) (0 0 0) 0 %d\n"
			"\t\t2 3 (0 0 0) (0 0 0) 0 %d\n"
			"\t}\n"
			"\t3 ( 64 8 0 0 1 2 ) 1 {\n"
			"\t\t2 2 (0 0 0) (0 0 0) 0 %d\n"
			"\t}\n"
			"}\n"
			"nodes 2 {\n"
			"\t0 ( 0 0 0 )\n"
			"\t1 ( 1 -2 -1 )\n"
			"}\n"
			"portals 1 {\n"
			"\t0 ( 0 0 0 0 0 )\n"
			"}\n"
			"portalIndex 0 {\n"
			"}\n"
			"clusters 2 {\n"
			"\t0 ( 0 0 0 0 )\n"
			"\t1 ( 3 3 0 0 )\n"
			"}\n", reachTime, reachTime, reachTime, reachTime ) );
	};

	const idStr baseText = makeTestAasText( 10 );
	const idStr tamperText = makeTestAasText( 20 );
	fileSystem->RemoveFile( cAasPath );
	fileSystem->RemoveFile( cBaasPath );
	fileSystem->RemoveFile( cListsPath );
	fileSystem->RemoveFile( cRtdPath );
	fileSystem->RemoveFile( cTamperAasPath );

	Check( fileSystem->WriteFile( cAasPath, baseText.c_str(), baseText.Length(), "fs_savepath" ) == baseText.Length(),
		   "wrote Gate AAS-C base ASCII AAS" );
	Check( fileSystem->WriteFile( cTamperAasPath, tamperText.c_str(), tamperText.Length(), "fs_savepath" ) == tamperText.Length(),
		   "wrote Gate AAS-C tampered ASCII AAS" );

	idAASFileLocal baseAas;
	idAASFileLocal tamperAas;
	const bool okBaseLoad = baseAas.LoadText( cAasPath, 12345u );
	const bool okTamperLoad = tamperAas.LoadText( cTamperAasPath, 12345u );
	Check( okBaseLoad && okTamperLoad, "loaded Gate AAS-C base and tampered test files" );
	if( okBaseLoad && okTamperLoad )
	{
		baseAas.NormalizeToReloadedState( cAasPath, 12345u );
		Check( baseAas.WriteBinary( cBaasPath, 12345u ), "wrote Gate AAS-C .baas" );
		tamperAas.NormalizeToReloadedState( cTamperAasPath, 12345u );

		uint32 ord2to1 = 0, ord2to3 = 1;
		if( baseAas.HasFlatReach() )
		{
			const uint32 b2 = baseAas.GetAreaReachBegin( 2 );
			const uint32 e2 = baseAas.GetAreaReachEnd( 2 );
			for( uint32 r = b2; r < e2; r++ )
			{
				if( baseAas.GetReachHot( r ).toAreaNum == 1 )
				{
					ord2to1 = r - b2;
				}
				else if( baseAas.GetReachHot( r ).toAreaNum == 3 )
				{
					ord2to3 = r - b2;
				}
			}
		}

		const uint8_t zeroMut[4] = { 0, 0, 0, 0 };
		const uint64 rtdZeroHash = FNV64_HashMutableAreas( zeroMut, 4 );
		const uint32 settingsHash = baseAas.GetSettings().ComputeHash32();
		const uint32 curFixes = savedFixes ? 1u : 0u;
		Check( AASBinaryTest_WriteMinimalStampedNlw5( cListsPath, baseAas.GetContentHash64(), rtdZeroHash,
				settingsHash, curFixes, ( uint32 )( TFL_WALK | TFL_AIR ), ord2to1, ord2to3 ),
			   "wrote stamped .walk.nlw5" );

		// 1. Valid stamp accepted
		{
			idAASRouter rValid;
			Check( rValid.Init( &baseAas, cAasPath ) == 1 && rValid.IsProfileActive( 0 ),
				   "idAASRouter::Init accepts matching stamped .walk.nlw5" );
		}
		// 2. Stale / mismatched contentHash64 refused
		{
			idAASRouter rStale;
			Check( baseAas.GetContentHash64() != tamperAas.GetContentHash64() &&
				   rStale.Init( &tamperAas, cAasPath ) == 0 && !rStale.IsProfileActive( 0 ),
				   "idAASRouter::Init refuses contentHash64 mismatch" );
		}
		// 3. .rtd 1-area tamper refused
		{
			const char* rtdBody = "3\n";
			fileSystem->WriteFile( cRtdPath, rtdBody, ( int )strlen( rtdBody ), "fs_savepath" );
			idAASRouter rRtd;
			Check( rRtd.Init( &baseAas, cAasPath ) == 0 && !rRtd.IsProfileActive( 0 ),
				   "idAASRouter::Init refuses .rtd 1-area tamper via rtdContentHash64" );
			fileSystem->RemoveFile( cRtdPath );
		}
		// 4. aas_runtimeFixes flip refused
		{
			aas_runtimeFixes.SetBool( !savedFixes );
			idAASRouter rFix;
			Check( rFix.Init( &baseAas, cAasPath ) == 0 && !rFix.IsProfileActive( 0 ),
				   "idAASRouter::Init refuses aas_runtimeFixes mismatch" );
			aas_runtimeFixes.SetBool( savedFixes );
		}
		// 5. idAASLocal::Init Keep check transitions
		{
			idAASLocal keepTest;
			aas_loadBinary.SetBool( true );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL && keepTest.GetFile()->LoadedFromBinary(),
				   "idAASLocal::Init loads .baas when aas_loadBinary 1" );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL && keepTest.GetFile()->LoadedFromBinary(),
				   "idAASLocal::Init keeps .baas on unchanged restart" );
			aas_loadBinary.SetBool( false );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL && !keepTest.GetFile()->LoadedFromBinary(),
				   "idAASLocal::Init reloads ASCII when aas_loadBinary flipped 1->0" );
			aas_loadBinary.SetBool( true );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL && keepTest.GetFile()->LoadedFromBinary(),
				   "idAASLocal::Init reloads .baas when aas_loadBinary flipped 0->1" );
			aas_runtimeFixes.SetBool( !savedFixes );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL,
				   "idAASLocal::Init handles aas_runtimeFixes flip cleanly" );
			keepTest.Shutdown();
			aas_runtimeFixes.SetBool( savedFixes );
			aas_loadBinary.SetBool( savedLoadBin );
		}
	}

	gameLocal.Printf( "aasBinaryTest [c]: %d passed, %d failed\n", passed, failed );
	return ( failed == 0 );
}

/*
==================
Cmd_AASBinaryTest_f

WP-AD7: Automated Gate AAS-B and Gate AAS-C verification harness.
aasBinaryTest [all|b|c]
==================
*/
void Cmd_AASBinaryTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	const char* sub = ( args.Argc() >= 2 ) ? args.Argv( 1 ) : "all";
	const bool runAll = ( idStr::Icmp( sub, "all" ) == 0 );
	const bool runB = runAll || ( idStr::Icmp( sub, "b" ) == 0 );
	const bool runC = runAll || ( idStr::Icmp( sub, "c" ) == 0 );
	if( !runB && !runC )
	{
		gameLocal.Printf( "usage: aasBinaryTest [all|b|c]\n" );
		return;
	}
	bool ok = true;
	if( runB )
	{
		ok &= AASBinaryTest_RunB();
	}
	if( runC )
	{
		ok &= AASBinaryTest_RunC();
	}
	gameLocal.Printf( "aasBinaryTest (%s): %s\n", sub, ok ? "PASS" : "FAIL" );
}
#endif

#if !defined( ID_RETAIL )
/*
==================
AASToolkitTest_RunC1
==================
*/
static bool AASToolkitTest_RunC1()
{
	int passed = 0;
	int failed = 0;
	auto Check = [&]( bool cond, const char* msg )
	{
		if( cond )
		{
			passed++;
		}
		else
		{
			failed++;
			gameLocal.Printf( "  [FAIL] C1: %s\n", msg );
		}
	};

	struct scopedNgramAlloc_t
	{
		idAITacticalNgram*	ptr;
		explicit scopedNgramAlloc_t() : ptr( new( TAG_AI ) idAITacticalNgram() ) {}
		explicit scopedNgramAlloc_t( const idAITacticalNgram& src ) : ptr( new( TAG_AI ) idAITacticalNgram( src ) ) {}
		~scopedNgramAlloc_t() { delete ptr; }
	};
	scopedNgramAlloc_t ngramScope;
	scopedNgramAlloc_t savedGlobalScope( gameLocal.tacticalNgram );
	idAITacticalNgram* ngram = ngramScope.ptr;
	idAITacticalNgram* savedGlobal = savedGlobalScope.ptr;

	// 1. C1->C2->C3->C1 (3x) loop detection and prediction confidence P > 0.7
	const int entLoop = 101;
	const int spawnLoop = 1;
	int tic = 100;
	const uint32 seq[10] = { 1u, 2u, 3u, 1u, 2u, 3u, 1u, 2u, 3u, 1u };
	for( int i = 0; i < 10; i++ )
	{
		ngram->RecordRegionObservation( entLoop, spawnLoop, seq[i], 7, tic );
		tic += 60;
	}
	const int lastTic = tic - 60;

	aiNgramLoopInfo_t loopInfo;
	const bool loopOk = ngram->DetectLoop( entLoop, loopInfo );
	Check( loopOk && loopInfo.detected && loopInfo.cycleLen == 3 && loopInfo.repeats >= 3,
		"C1->C2->C3->C1 (3x) DetectLoop cycleLen == 3 & repeats >= 3" );

	aiNgramPrediction_t preds[16];
	const int numPreds = ngram->PredictNextClusters( entLoop, preds, 16, lastTic );
	Check( numPreds > 0 && preds[0].regionId == 2u && preds[0].probQ16 > 45875u,
		"PredictNextClusters after cycle predicts next region with P > 0.7 (probQ16 > 45875)" );

	// 2. Open-terrain virtual 2048u cell clamp & loop fallback
	const uint32 cNeg = idAITacticalNgram::VirtualCellId( idVec3( -1e9f, -1e9f, 0.0f ) );
	const uint32 cPos = idAITacticalNgram::VirtualCellId( idVec3( 1e9f, 1e9f, 0.0f ) );
	const uint32 cMid = idAITacticalNgram::VirtualCellId( idVec3( -5000.0f, 3000.0f, 0.0f ) );
	Check( cNeg >= 1u && cNeg <= idAITacticalNgram::REGION_MASK, "VirtualCellId negative extreme clamped to 20-bit [1..0xFFFFF]" );
	Check( cPos >= 1u && cPos <= idAITacticalNgram::REGION_MASK, "VirtualCellId positive extreme clamped to 20-bit [1..0xFFFFF]" );
	Check( cMid >= 1u && cMid <= idAITacticalNgram::REGION_MASK, "VirtualCellId normal negative coord clamped to 20-bit" );

	const idVec3 cellWaypoints[4] =
	{
		idVec3( 512.0f, 512.0f, 0.0f ),
		idVec3( 4608.0f, 512.0f, 0.0f ),
		idVec3( 4608.0f, 4608.0f, 0.0f ),
		idVec3( 512.0f, 4608.0f, 0.0f )
	};
	const int entOpen = 102;
	int openTic = 100;
	for( int rep = 0; rep < 3; rep++ )
	{
		for( int k = 0; k < 4; k++ )
		{
			ngram->RecordObservation( entOpen, 1, NULL, cellWaypoints[k], openTic );
			openTic += 60;
		}
	}
	ngram->RecordObservation( entOpen, 1, NULL, cellWaypoints[0], openTic );
	aiNgramLoopInfo_t openLoop;
	const bool openLoopOk = ngram->DetectLoop( entOpen, openLoop );
	Check( openLoopOk && openLoop.detected && openLoop.cycleLen == 4 && openLoop.repeats >= 2,
		"Open-terrain 2048u virtual cell loop detects cycleLen == 4" );
	aiNgramPrediction_t openPreds[8];
	const int numOpenPreds = ngram->PredictNextClusters( entOpen, openPreds, 8, openTic );
	Check( numOpenPreds > 0 && openPreds[0].probQ16 > 45875u,
		"Open-terrain virtual cell PredictNextClusters P > 0.7" );

	// 3. Half-life decay (incl. Fable M1 sub-step carry convergence), M2 hysteresis, PredictTrajectory, AssignInterceptPortals, PredictExitFromSound, VerifyIntegrity, Clear()
	const uint32 hl = idAITacticalNgram::HalfLifeTics();
	Check( idAITacticalNgram::DecayWeightQ16( 65536u * 4u, hl, hl ) == 65536u * 2u,
		"DecayWeightQ16 halves cleanly over halfLifeTics" );
	Check( idAITacticalNgram::DecayWeightQ16( 65536u * 4u, hl * 2u, hl ) == 65536u,
		"DecayWeightQ16 quarters cleanly over 2*halfLifeTics" );
	Check( idAITacticalNgram::DecayWeightQ16( 65536u * 4u, hl * 32u, hl ) == 0u,
		"DecayWeightQ16 saturates to 0 at >= 32 half-lives" );

	{
		scopedNgramAlloc_t decayTestScope;
		idAITacticalNgram* dtNgram = decayTestScope.ptr;
		const uint32 dtSub = Max( 1u, hl / 128u );
		uint32 dtTic = 100u;
		dtNgram->RecordRegionObservation( 104, 1, 10u, 0, ( int )dtTic );
		for( int rep = 0; rep < 1000; rep++ )
		{
			dtTic += dtSub;
			dtNgram->RecordRegionObservation( 104, 1, ( ( rep & 1 ) == 0 ) ? 11u : 10u, 0, ( int )dtTic );
		}
		const uint32 convW = dtNgram->DebugGetEntryWeightQ16( idAITacticalNgram::MakeKey( 1u, 0u, 0u, 11u ) );
		// 500 transitions to region 11 spaced 2*dtSub = hl/64 apart -> steady-state sum ~ 93; verify bounded well below saturation.
		const double convUnits = ( double )convW / 65536.0;
		Check( convUnits > 75.0 && convUnits < 115.0,
			"UpsertEntry sub-step carry decay converges near ~93 instead of growing unbound" );

		// Second M1 exact test: visit region 12 at every dt = hl/128 step by stepping through a throwaway region at the same tic.
		scopedNgramAlloc_t dtDirectScope;
		idAITacticalNgram* dtDirect = dtDirectScope.ptr;
		uint32 tDir = 100u;
		dtDirect->RecordRegionObservation( 104, 1, 999u, 0, ( int )tDir );
		for( int rep = 0; rep < 1000; rep++ )
		{
			tDir += dtSub;
			dtDirect->RecordRegionObservation( 104, 1, 1000u + ( uint32 )rep, 0, ( int )tDir );
			dtDirect->RecordRegionObservation( 104, 1, 12u, 0, ( int )tDir );
		}
		const uint32 conv12W = dtDirect->DebugGetEntryWeightQ16( idAITacticalNgram::MakeKey( 1u, 0u, 0u, 12u ) );
		const double conv12Units = ( double )conv12W / 65536.0;
		Check( conv12Units > 170.0 && conv12Units < 200.0,
			"UpsertEntry sub-step carry at dt=hl/128 converges near ~185" );
	}

	{
		scopedNgramAlloc_t hystScope;
		idAITacticalNgram* hNgram = hystScope.ptr;
		const uint32 startCell = idAITacticalNgram::VirtualCellId( idVec3( 2040.0f, 512.0f, 0.0f ) );
		int hTic = 100;
		for( int rep = 0; rep < 12; rep++ )
		{
			hNgram->RecordObservation( 105, 1, NULL, idVec3( ( ( rep & 1 ) == 0 ) ? 2040.0f : 2056.0f, 512.0f, 0.0f ), hTic );
			hTic += 10;
		}
		aiNgramLoopInfo_t hLoop;
		Check( hNgram->GetTargetCurrentRegion( 105 ) == startCell && !hNgram->DetectLoop( 105, hLoop ),
			"Open-terrain 64u hysteresis prevents ABAB cell chatter across 2048u edge" );
	}

	aiNgramPrediction_t traj[3];
	const int trajSteps = ngram->PredictTrajectory( entLoop, 3, traj, lastTic );
	Check( trajSteps == 3 && traj[0].regionId == 2u && traj[1].regionId == 3u && traj[2].regionId == 1u,
		"PredictTrajectory rolls out 2->3->1 cycle" );

	aiNgramIntercept_t intercepts[4];
	const int numIcOpen = ngram->AssignInterceptPortals( entOpen, NULL, vec3_zero, intercepts, 4, openTic );
	Check( numIcOpen > 0 && intercepts[0].clusterId == openPreds[0].regionId,
		"AssignInterceptPortals returns virtual cell intercept when aas == NULL" );

	aiNgramPrediction_t soundPreds[4];
	const int numSound = ngram->PredictExitFromSound( NULL, cellWaypoints[0], entOpen, soundPreds, 4, openTic );
	Check( numSound > 0 && soundPreds[0].regionId == openPreds[0].regionId,
		"PredictExitFromSound matches predicted exit region" );

	ngram->VerifyIntegrity();
	passed++;

	// Quickload Clear() reset test on gameLocal.tacticalNgram
	gameLocal.tacticalNgram.RecordRegionObservation( entLoop, 1, 1u, 0, 10 );
	gameLocal.tacticalNgram.RecordRegionObservation( entLoop, 1, 2u, 0, 70 );
	gameLocal.tacticalNgram.Clear();
	aiNgramLoopInfo_t clearedLoop;
	Check( gameLocal.tacticalNgram.GetUpdateRev() == 0u &&
		   gameLocal.tacticalNgram.GetPrimaryTargetEntityNum() == -1 &&
		   !gameLocal.tacticalNgram.DetectLoop( entLoop, clearedLoop ) &&
		   gameLocal.tacticalNgram.PredictNextClusters( entLoop, preds, 8, 70 ) == 0,
		"Clear() wipes updateRev, targets, and n-gram table" );

	// 4. RouteToGoalAreaId bit-identical parity with ai_tacticalNgram 0 vs 1 on gameLocal.GetAAS(0)
	idAAS* aas0 = gameLocal.GetAAS( 0 );
	if( aas0 != NULL )
	{
		int areas[16];
		int numSampleAreas = 0;
		auto AddSampleArea = [&]( int a )
		{
			if( a <= 0 || numSampleAreas >= 16 )
			{
				return;
			}
			for( int i = 0; i < numSampleAreas; i++ )
			{
				if( areas[i] == a )
				{
					return;
				}
			}
			areas[numSampleAreas++] = a;
		};

		const int numPortals = aas0->GetNumPortals();
		for( int p = 1; p < numPortals && numSampleAreas < 8; p++ )
		{
			AddSampleArea( aas0->GetPortalAreaNum( p ) );
		}
		for( idEntity* ent = gameLocal.spawnedEntities.Next(); ent != NULL && numSampleAreas < 16; ent = ent->spawnNode.Next() )
		{
			AddSampleArea( aas0->PointAreaNum( ent->GetPhysics()->GetOrigin() ) );
		}

		auto ComputeRouteDigest = [&]() -> uint64
		{
			uint64 digest = 14695981039346656037ULL;
			for( int i = 0; i < numSampleAreas; i++ )
			{
				for( int j = 0; j < numSampleAreas; j++ )
				{
					int travelTime = 0;
					uint32 reachId = 0;
					const bool ok = aas0->RouteToGoalAreaId( areas[i], aas0->AreaCenter( areas[i] ), areas[j], TFL_WALK | TFL_AIR, travelTime, reachId );
					digest ^= ( uint64 )( ok ? 1u : 0u );
					digest *= 1099511628211ULL;
					digest ^= ( uint64 )( uint32 )travelTime;
					digest *= 1099511628211ULL;
					digest ^= ( uint64 )reachId;
					digest *= 1099511628211ULL;
				}
			}
			return digest;
		};

		const bool savedFlag = ai_tacticalNgram.GetBool();
		ai_tacticalNgram.SetBool( false );
		const uint64 digestOff = ComputeRouteDigest();

		ai_tacticalNgram.SetBool( true );
		gameLocal.tacticalNgram.Tick( gameLocal.framenum );
		const uint64 digestOn = ComputeRouteDigest();

		ai_tacticalNgram.SetBool( savedFlag );
		Check( digestOff == digestOn, "RouteToGoalAreaId digest bit-identical with ai_tacticalNgram 0 vs 1" );

		if( aas0->GetNumPortals() > 1 && aas0->GetNumClusters() > 2 )
		{
			int c0 = 0, c1 = 0;
			aas0->GetPortalClusters( 1, c0, c1 );
			if( c0 > 0 && c1 > 0 && aas0->GetPortalAreaNum( 1 ) > 0 )
			{
				const int entPortal = 103;
				int ptic = 10;
				for( int rep = 0; rep < 2; rep++ )
				{
					ngram->RecordRegionObservation( entPortal, 1, ( uint32 )c0, 1, ptic );
					ptic += 60;
					ngram->RecordRegionObservation( entPortal, 1, ( uint32 )c1, 1, ptic );
					ptic += 60;
				}
				ngram->RecordRegionObservation( entPortal, 1, ( uint32 )c0, 1, ptic );
				aiNgramIntercept_t portalIc[4];
				const int numPortalIc = ngram->AssignInterceptPortals( entPortal, aas0, vec3_zero, portalIc, 4, ptic );
				Check( numPortalIc > 0 && portalIc[0].portalNum == 1 && portalIc[0].clusterId == ( uint32 )c1,
					"AssignInterceptPortals maps cluster prediction to live AAS portal 1" );
			}
		}
	}

	gameLocal.tacticalNgram = *savedGlobal;

	gameLocal.Printf( "aasToolkitTest [c1]: %d passed, %d failed\n", passed, failed );
	return ( failed == 0 );
}

/*
==================
AASToolkitTest_RunC3
==================
*/
bool AASToolkitTest_RunC3()
{
	int passed = 0;
	int failed = 0;
	auto Check = [&]( bool cond, const char* msg )
	{
		if( cond )
		{
			passed++;
		}
		else
		{
			failed++;
			gameLocal.Printf( "  [FAIL] C3: %s\n", msg );
		}
	};

	idAAS* aas = gameLocal.GetAAS( aas_test.GetInteger() );
	if( aas == NULL )
	{
		aas = gameLocal.GetAAS( 0 );
	}
	if( aas == NULL || aas->GetSettings() == NULL )
	{
		gameLocal.Printf( "aasToolkitTest [c3]: skipped (no AAS loaded)\n" );
		return true;
	}

	const bool savedCache = ai_cacheCurrentArea.GetBool();
	const bool savedVerify = ai_cacheCurrentAreaVerify.GetBool();
	const int savedFramenum = gameLocal.framenum;

	ai_cacheCurrentArea.SetBool( true );
	ai_cacheCurrentAreaVerify.SetBool( true );
	gameLocal.ClearActorAreaMemo();
	Check( gameLocal.areaMemoHits == 0 && gameLocal.areaMemoMisses == 0 && gameLocal.areaMemoVerifyMismatches == 0,
		"ClearActorAreaMemo resets hit/miss/mismatch counters" );

	idVec3 origin = vec3_zero;
	int testEntNum = 0;
	const idPlayer* player = gameLocal.GetLocalPlayer();
	if( player != NULL )
	{
		origin = player->GetPhysics()->GetOrigin();
		testEntNum = player->entityNumber;
	}
	else if( aas->GetNumPortals() > 1 && aas->GetPortalAreaNum( 1 ) > 0 )
	{
		origin = aas->AreaCenter( aas->GetPortalAreaNum( 1 ) );
	}

	// 1. boundsScale 1.0f vs 2.0f isolation + hit reuse
	const int a1a = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK, 1.0f );
	const uint64 misses1 = gameLocal.areaMemoMisses;
	const int a1b = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK, 1.0f );
	Check( a1a == a1b && gameLocal.areaMemoHits == 1 && gameLocal.areaMemoMisses == misses1,
		"Shared memo hits on repeat scale 1.0f walk query" );

	const int a2a = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK, 2.0f );
	const int a2b = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK, 2.0f );
	Check( a2a == a2b && gameLocal.areaMemoMisses == misses1 + 1 && gameLocal.areaMemoHits == 2,
		"Shared memo isolates scale 2.0f from scale 1.0f without thrashing" );

	// 2. walk vs walk|fly flags isolation
	const int af1 = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK | AREA_REACHABLE_FLY, 1.0f );
	const int af2 = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK | AREA_REACHABLE_FLY, 1.0f );
	Check( af1 == af2 && gameLocal.areaMemoMisses == misses1 + 2 && gameLocal.areaMemoHits == 3,
		"Shared memo isolates walk vs walk|fly areaFlags" );

	// 3. areaNum == 0 cross-tic reuse
	const idVec3 oobPos( 999999.0f, 999999.0f, 999999.0f );
	const int z1 = gameLocal.LookupActorAreaMemo( testEntNum, aas, oobPos, AREA_REACHABLE_WALK, 1.0f );
	const uint64 missesBeforeTic = gameLocal.areaMemoMisses;
	gameLocal.framenum++;
	const int z2 = gameLocal.LookupActorAreaMemo( testEntNum, aas, oobPos, AREA_REACHABLE_WALK, 1.0f );
	gameLocal.framenum = savedFramenum;
	Check( z1 == 0 && z2 == 0 && gameLocal.areaMemoMisses == missesBeforeTic && gameLocal.areaMemoHits == 4,
		"Shared memo reuses areaNum == 0 across framenum under unchanged aasRev" );

	// 4. Bitwise origin delta detection
	idVec3 perturbed = origin;
	perturbed.x += 0.01f;
	const uint64 missesBeforePerturb = gameLocal.areaMemoMisses;
	gameLocal.LookupActorAreaMemo( testEntNum, aas, perturbed, AREA_REACHABLE_WALK, 1.0f );
	Check( gameLocal.areaMemoMisses == missesBeforePerturb + 1,
		"Bitwise origin delta misses instead of returning stale area" );

	// 5. idAI 2-slot self-protection (slot 0 vs slot 1) & PointReachableAreaNumForEntity if an AI exists
	idAI* testAI = NULL;
	for( idEntity* ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( ent->IsType( idAI::Type ) )
		{
			idAI* cand = static_cast<idAI*>( ent );
			if( cand->aas != NULL )
			{
				testAI = cand;
				break;
			}
		}
	}
	if( testAI != NULL )
	{
		memset( static_cast<void*>( testAI->areaMemo ), 0, sizeof( testAI->areaMemo ) );
		const idVec3 selfOrg = testAI->physicsObj.GetOrigin();
		const int s0a = testAI->PointReachableAreaNum( selfOrg, 2.0f );
		const uint64 hitsAfterSelfMiss = gameLocal.areaMemoHits;
		const idVec3 otherPos = selfOrg + idVec3( 16.0f, 0.0f, 0.0f );
		testAI->PointReachableAreaNum( otherPos, 1.0f );
		const int s0b = testAI->PointReachableAreaNum( selfOrg, 2.0f );
		Check( s0a == s0b && gameLocal.areaMemoHits == hitsAfterSelfMiss + 1,
			"idAI slot 0 self-origin survives arbitrary slot 1 lookup without eviction" );

		const idEntity* targetEnt = ( player != NULL ) ? static_cast<const idEntity*>( player ) : static_cast<const idEntity*>( testAI );
		const idVec3 targetOrg = targetEnt->GetPhysics()->GetOrigin();
		const uint64 hitsBeforeForEnt = gameLocal.areaMemoHits;
		const int fe1 = testAI->PointReachableAreaNumForEntity( targetEnt, targetOrg, 2.0f );
		const int fe2 = testAI->PointReachableAreaNumForEntity( targetEnt, targetOrg, 2.0f );
		Check( fe1 == fe2 && gameLocal.areaMemoHits >= hitsBeforeForEnt + 1,
			"idAI::PointReachableAreaNumForEntity routes cleanly through shared actor memo" );
		memset( static_cast<void*>( testAI->areaMemo ), 0, sizeof( testAI->areaMemo ) );
	}

	Check( gameLocal.areaMemoVerifyMismatches == 0, "Zero ai_cacheCurrentAreaVerify mismatches" );

	gameLocal.ClearActorAreaMemo();
	Check( gameLocal.areaMemoHits == 0 && gameLocal.areaMemoMisses == 0 && gameLocal.areaMemoVerifyMismatches == 0,
		"ClearActorAreaMemo resets all counters at teardown" );

	ai_cacheCurrentArea.SetBool( savedCache );
	ai_cacheCurrentAreaVerify.SetBool( savedVerify );
	gameLocal.framenum = savedFramenum;

	gameLocal.Printf( "aasToolkitTest [c3]: %d passed, %d failed\n", passed, failed );
	return ( failed == 0 );
}

/*
==================
AASToolkitTest_Command_f
==================
*/
void AASToolkitTest_Command_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	const char* sub = ( args.Argc() >= 2 ) ? args.Argv( 1 ) : "all";
	const bool runAll = ( idStr::Icmp( sub, "all" ) == 0 );
	const bool runC1 = runAll || ( idStr::Icmp( sub, "c1" ) == 0 );
	const bool runC2 = runAll || ( idStr::Icmp( sub, "c2" ) == 0 );
	const bool runC3 = runAll || ( idStr::Icmp( sub, "c3" ) == 0 );

	if( !runC1 && !runC2 && !runC3 )
	{
		gameLocal.Printf( "usage: aasToolkitTest [all|c1|c2|c3]\n" );
		return;
	}

	bool ok = true;
	if( runC1 )
	{
		ok &= AASToolkitTest_RunC1();
	}
	if( runC2 )
	{
		int testedAas = 0;
		for( int i = 0; i < gameLocal.NumAAS(); i++ )
		{
			idAAS* aas = gameLocal.GetAAS( i );
			if( aas == NULL )
			{
				continue;
			}
			testedAas++;
			ok &= AAS_RunC2GateTest( aas, args );
		}
		if( testedAas == 0 )
		{
			gameLocal.Printf( "aasToolkitTest [c2]: no AAS loaded\n" );
			ok = false;
		}
	}
	if( runC3 )
	{
		ok &= AASToolkitTest_RunC3();
	}

	gameLocal.Printf( "aasToolkitTest (%s): %s\n", sub, ok ? "PASS" : "FAIL" );
}

/*
==================
Cmd_ClipParallelTest_f
==================
*/
void Cmd_ClipParallelTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	const int count = ( args.Argc() > 1 ) ? atoi( args.Argv( 1 ) ) : 4000;
	const int seed = ( args.Argc() > 2 ) ? atoi( args.Argv( 2 ) ) : 1;
	const int threads = ( args.Argc() > 3 ) ? atoi( args.Argv( 3 ) ) : 8;
	gameLocal.clip.ParallelTest( count, seed, threads );
}
#endif

#if !defined( ID_RETAIL )

/*
==================
Cmd_PoseCacheTest_f

WP-F1 Gate F1-A same-tic ModelTrace freshness test + Gate AD2-3 animated joints CRC dump.
1) Computes a deterministic CRC32 over every active idAnimatedEntity's renderEntity.joints[] (before mutating
   anything, so running at identical fixed tics with r_poseBatchSort 0 vs 1 compares bit-exact joints).
2) Picks an active animated entity with >= 2 anims, runs ModelTrace #1 (stamping lastBuiltPoseVersion = V1),
   mutates animation via SetFrame/PlayAnim + Present() in the SAME frame, runs ModelTrace #2, and verifies
   V2 != V1 && V2 != 0 && crc2 != crc1.
==================
*/
void Cmd_PoseCacheTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( gameRenderWorld == NULL )
	{
		gameLocal.Printf( "poseCacheTest: no renderWorld loaded\n" );
		return;
	}

	// Sub-test 2 (captured FIRST before any mutation): Gate AD2-3 joint CRC across all animated entities
	unsigned int jointsCRC = 0;
	CRC32_InitChecksum( jointsCRC );
	int animEntCount = 0;
	idAnimatedEntity* probeEnt = NULL;

	for( int i = 0; i < MAX_GENTITIES; i++ )
	{
		idEntity* ent = gameLocal.entities[i];
		if( ent == NULL || !ent->IsType( idAnimatedEntity::Type ) )
		{
			continue;
		}
		idAnimatedEntity* animEnt = static_cast<idAnimatedEntity*>( ent );
		const renderEntity_t* re = animEnt->GetRenderEntity();
		if( re == NULL || re->joints == NULL || re->numJoints <= 0 || animEnt->GetModelDefHandle() == -1 )
		{
			continue;
		}
		animEntCount++;
		const int entNum = animEnt->entityNumber;
		const int numJoints = re->numJoints;
		CRC32_UpdateChecksum( jointsCRC, &entNum, sizeof( entNum ) );
		CRC32_UpdateChecksum( jointsCRC, &numJoints, sizeof( numJoints ) );
		CRC32_UpdateChecksum( jointsCRC, re->joints, numJoints * ( int )sizeof( idJointMat ) );

		if( probeEnt == NULL && ent->IsType( idActor::Type ) && re->callback != NULL && re->poseVersionPtr != NULL &&
			animEnt->GetAnimator() != NULL && animEnt->GetAnimator()->NumAnims() > 1 && animEnt->entityNumber > 0 )
		{
			probeEnt = animEnt;
		}
	}
	CRC32_FinishChecksum( jointsCRC );

	if( probeEnt == NULL )
	{
		gameLocal.Printf( "poseCacheTest: no animated entity with >1 anim found (animEnts=%d jointsCRC=0x%08x)\n", animEntCount, jointsCRC );
		return;
	}

	// Sub-test 1: Gate F1-A same-tic ModelTrace -> SetFrame/PlayAnim + Present -> ModelTrace freshness
	idAnimator* anim = probeEnt->GetAnimator();
	const renderEntity_t* re = probeEnt->GetRenderEntity();
	const qhandle_t defHandle = probeEnt->GetModelDefHandle();
	const idVec3 center = re->origin + re->bounds.GetCenter() * re->axis;
	const idVec3 traceStart = center + idVec3( 64.0f, 0.0f, 0.0f );
	const idVec3 traceEnd = center - idVec3( 64.0f, 0.0f, 0.0f );

	modelTrace_t mt1;
	memset( &mt1, 0, sizeof( mt1 ) );
	gameRenderWorld->ModelTrace( mt1, defHandle, traceStart, traceEnd, 0.0f );
	const uint64 v1 = R_ReadEntityPoseVersion( re );
	const unsigned int crc1 = CRC32_BlockChecksum( re->joints, re->numJoints * ( int )sizeof( idJointMat ) );

	// Pick an alternate anim whose joints differ from the current pose
	const int numAnims = anim->NumAnims();
	int chosenAnim = -1;
	uint64 v2 = v1;
	unsigned int crc2 = crc1;
	auto presentInFrame = []( idAnimatedEntity* ent )
	{
		const bool savedNewFrame = gameLocal.isNewFrame;
		gameLocal.isNewFrame = true;
		ent->BecomeActive( TH_UPDATEVISUALS );
		ent->Present();
		gameLocal.isNewFrame = savedNewFrame;
	};
	for( int cand = 1; cand < numAnims && cand <= 24; cand++ )
	{
		anim->SetFrame( ANIMCHANNEL_ALL, cand, 1, gameLocal.time, 0 );
		presentInFrame( probeEnt );

		modelTrace_t mt2;
		memset( &mt2, 0, sizeof( mt2 ) );
		gameRenderWorld->ModelTrace( mt2, defHandle, traceStart, traceEnd, 0.0f );
		v2 = R_ReadEntityPoseVersion( re );
		crc2 = CRC32_BlockChecksum( re->joints, re->numJoints * ( int )sizeof( idJointMat ) );
		if( v2 != v1 && v2 != 0 && crc2 != crc1 )
		{
			chosenAnim = cand;
			break;
		}
	}

	// Also verify PlayAnim on a zero-weight / same-tic channel refreshes poseVersion (Carbon MAJOR-1)
	bool playAnimRefreshed = false;
	uint64 v3 = v2;
	if( chosenAnim > 0 )
	{
		const int nextAnim = ( chosenAnim + 1 < numAnims ) ? ( chosenAnim + 1 ) : 1;
		anim->PlayAnim( ANIMCHANNEL_TORSO, nextAnim, gameLocal.time, 0 );
		presentInFrame( probeEnt );
		modelTrace_t mt3;
		memset( &mt3, 0, sizeof( mt3 ) );
		gameRenderWorld->ModelTrace( mt3, defHandle, traceStart, traceEnd, 0.0f );
		v3 = R_ReadEntityPoseVersion( re );
		playAnimRefreshed = ( v3 != v2 && v3 != 0 );
	}

	const bool f1aPassed = ( chosenAnim > 0 ) && ( v2 != v1 ) && ( v2 != 0 ) && ( crc2 != crc1 ) && playAnimRefreshed;
	gameLocal.Printf( "poseCacheTest: time=%d poseCache=%d batchSort=%d ent='%s' (#%d, anims=%d) animEnts=%d jointsCRC=0x%08x F1A(v1=%llu v2=%llu v3=%llu crc1=0x%08x crc2=0x%08x chosenAnim=%d playAnim=%d): %s\n",
					  gameLocal.time,
					  cvarSystem->GetCVarInteger( "r_frontendPoseCache" ),
					  cvarSystem->GetCVarInteger( "r_poseBatchSort" ),
					  probeEnt->GetName(), probeEnt->entityNumber, numAnims, animEntCount, jointsCRC,
					  ( unsigned long long )v1, ( unsigned long long )v2, ( unsigned long long )v3,
					  crc1, crc2, chosenAnim, playAnimRefreshed ? 1 : 0,
					  f1aPassed ? "PASS" : "FAIL" );
}

/*
==================
Cmd_AASSunkJoltObsTest_f

WP-AD9 Gate AD9-1 self-test:
1) Spawns 84 sunkJolt idMoveable boxes (64 Tier-2A + 20 Tier-2B) on a clear floor area.
2) Detonates a deterministic radial blast scattering all 84 moveables and steps simulation.
3) Verifies 0 obstacle-driven idEvents, per-tic clusterRev/batch delta <= 1, average
   DrainDynamicObstacleQueue() < 150 us/tic, and all resting eligible moveables registered.
4) Triggers SJ_TestAdvanceGameSleepEventsDropped(1) after desyncing one tracked moveable and
   verifies delta-checked overflow reconciliation restores exact consistency.
5) Removes all 84 test moveables cleanly and verifies 0 ghost obstacles remain.
==================
*/
void Cmd_AASSunkJoltObsTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( !SJ_RigidBackendActive() )
	{
		gameLocal.Printf( "aasSunkJoltObsTest: FAIL (requires sj_rigidBodies 1 on an active single-player map)\n" );
		return;
	}

	const bool savedDynObs = ai_dynObstacles.GetBool();
	if( !savedDynObs )
	{
		ai_dynObstacles.SetBool( true );
	}
	if( !gameLocal.obsOverlayDynActive )
	{
		gameLocal.RebuildObstacleOverlay();
	}

	const char* moveableClass = "moveable_metalbox1";
	if( gameLocal.FindEntityDefDict( moveableClass, false ) == NULL )
	{
		if( gameLocal.FindEntityDefDict( "moveable_box_large", false ) != NULL )
		{
			moveableClass = "moveable_box_large";
		}
		else if( gameLocal.FindEntityDefDict( "moveable_barrel1", false ) != NULL )
		{
			moveableClass = "moveable_barrel1";
		}
		else
		{
			moveableClass = "moveable_base";
		}
	}

	const int kTestCount = 84;
	const int kHeavyCount = 20;
	const idBounds medBox( idVec3( -18.0f, -18.0f, 0.0f ), idVec3( 18.0f, 18.0f, 36.0f ) );
	const idBounds heavyBox( idVec3( -30.0f, -22.0f, 0.0f ), idVec3( 30.0f, 22.0f, 48.0f ) );

	idVec3 anchor = vec3_zero;
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player != NULL )
	{
		anchor = player->GetPhysics()->GetOrigin();
	}

	// Gather open floor-backed spawn spots on a >= 64u grid with heavyBox clearance.
	const int spawnClearMask = MASK_SOLID | CONTENTS_BODY | CONTENTS_MOVEABLECLIP;
	const idTraceModel heavyTrm( heavyBox );
	idClipModel heavyClip( heavyTrm );
	idList<idVec3> floorSpots;
	const idBounds& wb = gameLocal.clip.GetWorldBounds();

	auto tryAddSpot = [&]( const idVec3& probeOrigin ) -> bool
	{
		const idVec3 probe( probeOrigin.x, probeOrigin.y, probeOrigin.z + 32.0f );
		if( !wb.ContainsPoint( probe ) )
		{
			return false;
		}
		trace_t tr;
		gameLocal.clip.TracePoint( tr, probe, probe - idVec3( 0.0f, 0.0f, 160.0f ), MASK_SOLID, player );
		if( tr.fraction >= 1.0f || tr.fraction <= 0.0f || tr.c.normal.z < 0.7f )
		{
			return false;
		}
		const idVec3 spot = tr.endpos + idVec3( 0.0f, 0.0f, 2.0f );
		if( !wb.ContainsPoint( spot + heavyBox[0] ) || !wb.ContainsPoint( spot + heavyBox[1] ) )
		{
			return false;
		}
		if( player != NULL && player->GetPhysics() != NULL )
		{
			idBounds spotBounds = heavyBox;
			spotBounds.TranslateSelf( spot );
			if( spotBounds.IntersectsBounds( player->GetPhysics()->GetAbsBounds().Expand( 8.0f ) ) )
			{
				return false;
			}
		}
		for( int j = 0; j < floorSpots.Num(); ++j )
		{
			const idVec3 d = spot - floorSpots[j];
			if( idMath::Fabs( d.z ) < 56.0f && ( d.x * d.x + d.y * d.y ) < 64.0f * 64.0f )
			{
				return false;
			}
		}
		trace_t boxTr;
		gameLocal.clip.TraceBounds( boxTr, spot, spot + idVec3( 0.0f, 0.0f, 2.0f ), heavyBox, spawnClearMask, player );
		if( boxTr.fraction < 1.0f )
		{
			return false;
		}
		if( gameLocal.clip.Contents( spot, &heavyClip, mat3_identity, spawnClearMask, player ) != 0 )
		{
			return false;
		}
		floorSpots.Append( spot );
		return true;
	};

	for( int ring = 1; ring <= 12 && floorSpots.Num() < kTestCount; ++ring )
	{
		for( int gx = -ring; gx <= ring && floorSpots.Num() < kTestCount; ++gx )
		{
			for( int gy = -ring; gy <= ring && floorSpots.Num() < kTestCount; ++gy )
			{
				if( abs( gx ) != ring && abs( gy ) != ring )
				{
					continue;
				}
				tryAddSpot( idVec3( anchor.x + float( gx ) * 68.0f, anchor.y + float( gy ) * 68.0f, anchor.z ) );
			}
		}
	}

	// Walk outward across rooms/corridors using AAS area centers when the local room has < 84 spots.
	if( floorSpots.Num() < kTestCount && gameLocal.NumAAS() > 0 && gameLocal.GetAAS( 0 ) != NULL )
	{
		const idAASLocal* aas0 = static_cast<const idAASLocal*>( gameLocal.GetAAS( 0 ) );
		const idAASFile* aasFile = ( aas0 != NULL ) ? aas0->GetFile() : NULL;
		if( aasFile != NULL )
		{
			struct areaCand_t
			{
				int areaNum;
				float distSqr;
			};
			idList<areaCand_t> areaCands;
			const int numAreas = aasFile->GetNumAreas();
			for( int a = 1; a < numAreas; ++a )
			{
				const aasArea_t& area = aasFile->GetArea( a );
				if( !( area.flags & AREA_FLOOR ) )
				{
					continue;
				}
				areaCand_t c;
				c.areaNum = a;
				c.distSqr = ( area.center - anchor ).LengthSqr();
				areaCands.Append( c );
			}
			if( areaCands.Num() > 1 )
			{
				std::sort( areaCands.Ptr(), areaCands.Ptr() + areaCands.Num(),
					[]( const areaCand_t& lhs, const areaCand_t& rhs )
					{
						if( lhs.distSqr != rhs.distSqr ) return lhs.distSqr < rhs.distSqr;
						return lhs.areaNum < rhs.areaNum;
					} );
			}
			for( int c = 0; c < areaCands.Num() && floorSpots.Num() < kTestCount; ++c )
			{
				const aasArea_t& area = aasFile->GetArea( areaCands[c].areaNum );
				tryAddSpot( area.center );
				if( floorSpots.Num() < kTestCount )
				{
					const float minX = area.bounds[0].x + 34.0f;
					const float maxX = area.bounds[1].x - 34.0f;
					const float minY = area.bounds[0].y + 34.0f;
					const float maxY = area.bounds[1].y - 34.0f;
					for( float sx = minX; sx <= maxX && floorSpots.Num() < kTestCount; sx += 68.0f )
					{
						for( float sy = minY; sy <= maxY && floorSpots.Num() < kTestCount; sy += 68.0f )
						{
							tryAddSpot( idVec3( sx, sy, area.center.z ) );
						}
					}
				}
			}
		}
	}

	// Build final spawn positions, verifying upward ceiling sweep & Contents == 0 on any stacked layers.
	idList<idVec3> spawnPositions;
	for( int i = 0; i < floorSpots.Num() && spawnPositions.Num() < kTestCount; ++i )
	{
		spawnPositions.Append( floorSpots[i] );
	}
	for( int layer = 1; layer <= 8 && spawnPositions.Num() < kTestCount && floorSpots.Num() > 0; ++layer )
	{
		bool addedAnyOnLayer = false;
		for( int baseIdx = 0; baseIdx < floorSpots.Num() && spawnPositions.Num() < kTestCount; ++baseIdx )
		{
			const idVec3 pos = floorSpots[baseIdx] + idVec3( 0.0f, 0.0f, float( layer ) * 52.0f );
			if( !wb.ContainsPoint( pos + heavyBox[0] ) || !wb.ContainsPoint( pos + heavyBox[1] ) )
			{
				continue;
			}
			trace_t upTr;
			gameLocal.clip.TraceBounds( upTr, floorSpots[baseIdx], pos, heavyBox, spawnClearMask, player );
			if( upTr.fraction < 1.0f )
			{
				continue;
			}
			if( gameLocal.clip.Contents( pos, &heavyClip, mat3_identity, spawnClearMask, player ) != 0 )
			{
				continue;
			}
			spawnPositions.Append( pos );
			addedAnyOnLayer = true;
		}
		if( !addedAnyOnLayer )
		{
			break;
		}
	}
	if( spawnPositions.Num() < kTestCount )
	{
		if( !savedDynObs )
		{
			ai_dynObstacles.SetBool( false );
			gameLocal.RebuildObstacleOverlay();
		}
		gameLocal.Printf( "aasSunkJoltObsTest: FAIL (only found %d/%d clear heavyBox spawn positions, %d floor spots)\n",
			spawnPositions.Num(), kTestCount, floorSpots.Num() );
		return;
	}

	idList<idEntityPtr<idEntity> > spawned;
	idList<int> spawnedEntNums;
	spawned.SetGranularity( kTestCount );
	spawnedEntNums.SetGranularity( kTestCount );

	auto cleanupAll = [&]()
	{
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		SJ_FlushClips();
		for( int k = 0; k < 64 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() > 0; ++k )
		{
			gameLocal.DrainDynamicObstacleQueue();
		}
		gameLocal.DrainDynamicObstacleQueue();
		if( !savedDynObs )
		{
			ai_dynObstacles.SetBool( false );
			gameLocal.RebuildObstacleOverlay();
		}
	};

	idVec3 centroid = vec3_zero;
	int sjActiveCount = 0;
	for( int i = 0; i < kTestCount; ++i )
	{
		const bool isHeavy = ( i < kHeavyCount );
		const idBounds& box = isHeavy ? heavyBox : medBox;
		const float mass = isHeavy ? 300.0f : 80.0f;
		const idVec3 pos = spawnPositions[i];

		idDict spawnArgs;
		spawnArgs.Set( "classname", moveableClass );
		if( idStr::Icmp( moveableClass, "moveable_base" ) == 0 )
		{
			spawnArgs.Set( "model", "models/mapobjects/crates/crate01.lwo" );
		}
		spawnArgs.Set( "mass", isHeavy ? "300" : "80" );
		spawnArgs.Set( "nodrop", "1" );
		spawnArgs.Set( "health", "0" );
		spawnArgs.Set( "explode", "0" );
		spawnArgs.Set( "def_damage", "" );
		spawnArgs.Set( "monster_damage", "" );
		spawnArgs.Set( "fx_collide", "" );
		if( isHeavy )
		{
			spawnArgs.Set( "aas_obstacle", "1" );
		}
		spawnArgs.SetVector( "origin", pos );

		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( spawnArgs, &ent ) || ent == NULL )
		{
			cleanupAll();
			gameLocal.Printf( "aasSunkJoltObsTest: FAIL (failed to spawn moveable %d/%d via '%s')\n", i, kTestCount, moveableClass );
			return;
		}
		idPhysics* phys = ent->GetPhysics();
		if( phys != NULL )
		{
			idClipModel* cm = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( box ) );
			phys->SetClipModel( cm, 0.5f );
			phys->SetMass( mass );
			phys->SetContents( CONTENTS_SOLID );
			phys->PutToRest();
			if( phys->IsType( idPhysics_RigidBody::Type ) &&
				static_cast<idPhysics_RigidBody*>( phys )->UsesSunkJolt() )
			{
				++sjActiveCount;
			}
		}

		idEntityPtr<idEntity> ptr;
		ptr = ent;
		spawned.Append( ptr );
		spawnedEntNums.Append( ent->entityNumber );
		centroid += pos;
	}
	centroid /= float( kTestCount );

	// Flush spawn-time EV_SetOwnerFromSpawnArgs events, then run a real gameplay
	// rigid tick (not a lifecycle SJ_FlushClips) so runtime-spawned PutToRest()
	// bodies emit initial WP-AD9 sleep events and register before the blast.
	idEvent::ServiceEvents();
	SJ_BeginRigidTick( 1.0f );
	SJ_RunRigidTick();
	gameLocal.DrainDynamicObstacleQueue();
	for( int k = 0; k < 64 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() > 0; ++k )
	{
		gameLocal.DrainDynamicObstacleQueue();
	}

	if( sjActiveCount < kTestCount )
	{
		cleanupAll();
		gameLocal.Printf( "aasSunkJoltObsTest: FAIL (only %d/%d test moveables active on sunkJolt)\n", sjActiveCount, kTestCount );
		return;
	}

	int initialAsleep = 0;
	int initialRegistered = 0;
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* ent = spawned[i].GetEntity();
		if( ent == NULL || ent->IsHidden() || ent->GetPhysics() == NULL )
		{
			continue;
		}
		bool asleep = false;
		if( SJ_QueryEntityAsleep( ent, asleep ) && asleep )
		{
			++initialAsleep;
			const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[ent->entityNumber];
			if( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B )
			{
				++initialRegistered;
			}
		}
	}

	const int eventsBefore = idEvent::NumAllocated();

	// Deterministic radial scatter blast on all 84 moveables.
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* ent = spawned[i].GetEntity();
		if( ent == NULL || ent->GetPhysics() == NULL )
		{
			continue;
		}
		const idVec3 org = ent->GetPhysics()->GetOrigin();
		idVec3 dir = org - centroid;
		dir.z = 0.0f;
		if( dir.Normalize() <= 1.0e-4f )
		{
			const float ang = float( i ) * ( idMath::TWO_PI / float( kTestCount ) );
			dir.Set( idMath::Cos( ang ), idMath::Sin( ang ), 0.0f );
		}
		dir.z = 0.55f;
		dir.Normalize();
		const float speed = 90.0f + float( i % 7 ) * 12.0f;
		ent->GetPhysics()->ApplyImpulse( 0, org, dir * ( ent->GetPhysics()->GetMass() * speed ) );
	}

	const int numAAS = gameLocal.NumAAS();
	idList<int> prevBatchCommits;
	idList<uint32> prevGlobalEpochs;
	prevBatchCommits.SetNum( numAAS );
	prevGlobalEpochs.SetNum( numAAS );

	uint64 totalDrainUs = 0;
	uint64 maxDrainUs = 0;
	int drainTicks = 0;
	int maxEventDelta = 0;
	int clusterRevViolations = 0;
	int quietStreak = 0;
	int settledTick = -1;

	const int kMaxTicks = 240;
	for( int tick = 0; tick < kMaxTicks; ++tick )
	{
		for( int a = 0; a < numAAS; ++a )
		{
			const idAASLocal* aas = static_cast<const idAASLocal*>( gameLocal.GetAAS( a ) );
			prevBatchCommits[a] = ( aas != NULL ) ? aas->GetBatchCommitCount() : 0;
			prevGlobalEpochs[a] = ( aas != NULL ) ? aas->GetGlobalEpoch() : 0u;
		}

		SJ_BeginRigidTick( 1.0f );
		SJ_RunRigidTick();

		const uint64 t0 = Sys_Microseconds();
		gameLocal.DrainDynamicObstacleQueue();
		const uint64 dtUs = Sys_Microseconds() - t0;

		totalDrainUs += dtUs;
		if( dtUs > maxDrainUs )
		{
			maxDrainUs = dtUs;
		}
		++drainTicks;

		const int evDelta = idEvent::NumAllocated() - eventsBefore;
		if( evDelta > maxEventDelta )
		{
			maxEventDelta = evDelta;
		}

		for( int a = 0; a < numAAS; ++a )
		{
			const idAASLocal* aas = static_cast<const idAASLocal*>( gameLocal.GetAAS( a ) );
			if( aas == NULL )
			{
				continue;
			}
			const int batchDelta = aas->GetBatchCommitCount() - prevBatchCommits[a];
			const uint32 epochDelta = aas->GetGlobalEpoch() - prevGlobalEpochs[a];
			if( batchDelta > 1 || epochDelta > 1u )
			{
				++clusterRevViolations;
			}
		}

		int awakeRemaining = 0;
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* ent = spawned[i].GetEntity();
			if( ent == NULL )
			{
				continue;
			}
			bool asleep = false;
			if( SJ_QueryEntityAsleep( ent, asleep ) && !asleep )
			{
				++awakeRemaining;
			}
		}

		if( awakeRemaining == 0 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() == 0 )
		{
			if( ++quietStreak >= 2 )
			{
				settledTick = tick + 1;
				break;
			}
		}
		else
		{
			quietStreak = 0;
		}
	}

	const double avgDrainUs = ( drainTicks > 0 ) ? ( double( totalDrainUs ) / double( drainTicks ) ) : 0.0;
	const int eventsAfter = idEvent::NumAllocated();

	int sleepingEligible = 0;
	int registeredSleeping = 0;
	idEntity* probeEnt = NULL;
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* ent = spawned[i].GetEntity();
		if( ent == NULL || ent->IsHidden() || ent->GetPhysics() == NULL )
		{
			continue;
		}
		if( !gameLocal.clip.GetWorldBounds().IntersectsBounds( ent->GetPhysics()->GetAbsBounds() ) )
		{
			continue;
		}
		bool asleep = false;
		if( !SJ_QueryEntityAsleep( ent, asleep ) || !asleep )
		{
			continue;
		}
		++sleepingEligible;
		const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[ent->entityNumber];
		if( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B )
		{
			++registeredSleeping;
			if( probeEnt == NULL )
			{
				probeEnt = ent;
			}
		}
	}

	// Forced overflow delta-reconciliation check.
	bool overflowReconciled = false;
	uint64 droppedBefore = gameLocal.prevSJSleepEventsDropped;
	uint64 droppedAfter = droppedBefore;
	if( probeEnt != NULL )
	{
		const int probeNum = probeEnt->entityNumber;
		gameLocal.NotifyObstacleRemove( probeEnt );
		gameLocal.DrainDynamicObstacleQueue();
		const bool desynced = ( gameLocal.obsTrack[probeNum].state == OBS_STATE_NONE );
		bool probeAsleep = false;
		const bool stillAsleep = SJ_QueryEntityAsleep( probeEnt, probeAsleep ) && probeAsleep;

		droppedBefore = gameLocal.prevSJSleepEventsDropped;
		SJ_TestAdvanceGameSleepEventsDropped( 1 );
		for( int k = 0; k < 4; ++k )
		{
			gameLocal.DrainDynamicObstacleQueue();
			if( gameLocal.obsTrack[probeNum].state == OBS_STATE_REGISTERED_2A ||
				gameLocal.obsTrack[probeNum].state == OBS_STATE_REGISTERED_2B )
			{
				break;
			}
		}
		droppedAfter = gameLocal.prevSJSleepEventsDropped;
		const bool restored = ( gameLocal.obsTrack[probeNum].state == OBS_STATE_REGISTERED_2A ||
			gameLocal.obsTrack[probeNum].state == OBS_STATE_REGISTERED_2B );
		overflowReconciled = desynced && stillAsleep && ( droppedAfter == droppedBefore + 1 ) && restored;
	}

	// Cleanly remove all 84 test moveables and verify 0 ghost obstacles remain.
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* e = spawned[i].GetEntity();
		if( e != NULL )
		{
			e->PostEventMS( &EV_Remove, 0 );
		}
	}
	idEvent::ServiceEvents();
	SJ_FlushClips();
	for( int k = 0; k < 64 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() > 0; ++k )
	{
		gameLocal.DrainDynamicObstacleQueue();
	}
	gameLocal.DrainDynamicObstacleQueue();

	int ghostObstacles = 0;
	for( int i = 0; i < spawnedEntNums.Num(); ++i )
	{
		const int entNum = spawnedEntNums[i];
		if( entNum < 0 || entNum >= MAX_GENTITIES )
		{
			continue;
		}
		const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[entNum];
		if( tr.state != OBS_STATE_NONE || tr.gridSlot >= 0 || tr.aasHandle >= 0 )
		{
			++ghostObstacles;
		}
	}
	for( int s = 0; s < gameLocal.aiPropObstacles.Num(); ++s )
	{
		if( !gameLocal.aiPropObstacles[s].active )
		{
			continue;
		}
		if( spawnedEntNums.Find( gameLocal.aiPropObstacles[s].entityNumber ) != NULL )
		{
			++ghostObstacles;
		}
	}

	if( !savedDynObs )
	{
		ai_dynObstacles.SetBool( false );
		gameLocal.RebuildObstacleOverlay();
	}

	const bool initialRegOk = ( initialAsleep == kTestCount ) && ( initialRegistered == initialAsleep );
	const bool settleQuotaOk = ( settledTick != -1 ) || ( sleepingEligible >= ( kTestCount * 3 ) / 4 );
	const bool ok = initialRegOk &&
		( maxEventDelta == 0 ) &&
		( eventsAfter == eventsBefore ) &&
		( clusterRevViolations == 0 ) &&
		settleQuotaOk &&
		( sleepingEligible > 0 ) &&
		( registeredSleeping == sleepingEligible ) &&
		( avgDrainUs < 150.0 ) &&
		overflowReconciled &&
		( ghostObstacles == 0 );

	gameLocal.Printf( "aasSunkJoltObsTest: %s (spawned=%d sj=%d initReg=%d/%d ticks=%d settled=%d sleeping=%d registered=%d avgDrain=%.2f us maxDrain=%llu us evDelta=%d clusterViol=%d overflow=%d[%llu->%llu] ghosts=%d)\n",
					  ok ? "PASS" : "FAIL",
					  kTestCount, sjActiveCount, initialRegistered, initialAsleep, drainTicks, settledTick,
					  sleepingEligible, registeredSleeping, avgDrainUs, ( unsigned long long )maxDrainUs,
					  maxEventDelta, clusterRevViolations, overflowReconciled ? 1 : 0,
					  ( unsigned long long )droppedBefore, ( unsigned long long )droppedAfter,
					  ghostObstacles );
}
#endif
