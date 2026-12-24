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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "Common_local.h"
#include "../sys/sys_savegame.h"

#include <algorithm>
#include <cmath>
#include <ctime>

// ---------------------------------------------------------------------------
// CVars
// ---------------------------------------------------------------------------
idCVar inputReplay_anchorInterval( "inputReplay_anchorInterval", "60", CVAR_SYSTEM | CVAR_INTEGER | CVAR_NOCHEAT,
								   "tics between pose checkpoints (P) and Optick TICK_ANCHOR log lines", 1.0f, 36000.0f );
idCVar inputReplay_autoOptick( "inputReplay_autoOptick", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_NOCHEAT,
							   "automatically start/stop an Optick capture with inputRecord/inputPlay" );
idCVar inputReplay_benchDisableVsync( "inputReplay_benchDisableVsync", "1", CVAR_SYSTEM | CVAR_BOOL | CVAR_NOCHEAT,
									  "temporarily set r_swapInterval 0 during 'inputPlay ... bench' and restore on finish" );
idCVar inputReplay_verifyDrift( "inputReplay_verifyDrift", "1", CVAR_SYSTEM | CVAR_BOOL | CVAR_NOCHEAT,
								"check player origin/angle drift against recorded P checkpoints and E trailer during replay" );
idCVar inputReplay_quitOnDone( "inputReplay_quitOnDone", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_NOCHEAT,
							   "append 'quit' when an inputPlay replay completes" );

namespace
{

enum inputReplayState_t
{
	IRS_IDLE,
	IRS_ARMED_RECORD_WAIT,	// waiting for the user/game to load any map (start_mode map)
	IRS_ARMED_RECORD_LOAD,	// waiting for our own StartNewGame load to complete (start_mode map)
	IRS_RECORDING,
	IRS_LOADING_REPLAY,		// waiting for our own StartNewGame or LoadGame load to complete
	IRS_REPLAYING
};

struct inputTicRecord_t
{
	int			relTic;
	int			renderFrame;
	short		angles[3];
	signed char	forwardmove;
	signed char	rightmove;
	byte		buttons;
	byte		impulse;
	byte		impulseSequence;
	short		mx;
	short		my;
	uint16		fireCount;
	int			clientMs;
};

struct inputPoseCheckpoint_t
{
	int			relTic;
	idVec3		origin;
	idAngles	angles;
	int			gameMs;
};

struct inputBookmark_t
{
	int			relTic;
	idStr		label;
};

struct inputRecordData_t
{
	int								version;
	idStr							name;
	idStr							mapName;
	bool							devmap;
	idStr							startMode;		// "map" or "save"
	idStr							saveSlot;		// slot name or "none"
	idStr							engineVersion;
	float							comEngineHz;
	int								aiBenchSeed;
	int								sjRigidBodies;
	int								rSkinCompute;
	float							timescale;
	int								startGameMs;
	idVec3							startOrigin;
	idAngles						startAngles;
	idStr							wallUtc;

	idList<inputTicRecord_t>		tics;
	idList<inputPoseCheckpoint_t>	checkpoints;
	idList<inputBookmark_t>			marks;

	bool							hasEndTrailer;
	int								endTics;
	int								endGameMs;
	idVec3							endOrigin;
	idAngles						endAngles;
	idStr							endReason;

	inputRecordData_t()
	{
		Clear();
	}

	void Clear()
	{
		version = 0;
		name.Clear();
		mapName.Clear();
		devmap = false;
		startMode.Clear();
		saveSlot = "none";
		engineVersion.Clear();
		comEngineHz = 60.0f;
		aiBenchSeed = 0;
		sjRigidBodies = 0;
		rSkinCompute = 0;
		timescale = 1.0f;
		startGameMs = 0;
		startOrigin.Zero();
		startAngles.Zero();
		wallUtc.Clear();
		tics.Clear();
		checkpoints.Clear();
		marks.Clear();
		hasEndTrailer = false;
		endTics = 0;
		endGameMs = 0;
		endOrigin.Zero();
		endAngles.Zero();
		endReason.Clear();
	}
};

struct timingStats_t
{
	double	minVal;
	double	avgVal;
	double	p50Val;
	double	p95Val;
	double	p99Val;
	double	maxVal;

	timingStats_t() : minVal( 0.0 ), avgVal( 0.0 ), p50Val( 0.0 ), p95Val( 0.0 ), p99Val( 0.0 ), maxVal( 0.0 ) {}
};

// ---------------------------------------------------------------------------
// Module state (main-thread only)
// ---------------------------------------------------------------------------
static inputReplayState_t	irState = IRS_IDLE;

// Active session identity & files
static idStr				activeName;
static idStr				activeMap;
static idStr				activeStartMode;
static idStr				activeSaveSlot;
static idStr				activeRecRelPath;
static idStr				activeLogRelPath;
static idFile*				recFile = NULL;
static idFile*				consoleLogFile = NULL;

// Pending armed/loading configuration
static idStr				pendingName;
static bool					pendingDevmap = false;
static bool					pendingOptick = false;
static bool					replayBenchMode = false;
static idStr				replayTag;
static int					loadArmFrame = 0;

// Optick integration state
static bool					optickStartedByReplay = false;
static bool					loggedOptickEndForSession = false;
static idStr				optickRequestedName;
static idStr				optickActiveRelPath;
static bool					hasPendingOptickMark = false;
static char					pendingOptickMark[128];

// Baseline usercmd state (tracks last submitted usercmd so mid-map save recordings normalize
// angles and impulseSequence to match idPlayer::Restore() zeroing them on LoadGame)
static short				lastSubmittedAngles[3] = { 0, 0, 0 };
static byte					lastSubmittedImpulseSeq = 0;
static short				baselineAngles[3] = { 0, 0, 0 };
static byte					baselineImpulseSeq = 0;

// Session counters & timing
static uint64				sessionStartUs = 0;
static uint64				benchWallStartUs = 0;
static uint64				lastFlushUs = 0;
static int					recordedTics = 0;
static int					replayedTics = 0;
static int					sessionFrames = 0;
static int					nextAnchorTic = 0;
static int					ticsThisFrame = 0;
static bool					frameMapSpawned = false;
static bool					framePaused = true;

// Console print hook buffering & re-entrancy guard
static bool					inConsolePrintHook = false;
static char					consoleLineBuf[4096];
static int					consoleLineLen = 0;
static int					warningCount = 0;
static int					pipelineWaitCount = 0;
static double				pipelineWaitTotalMs = 0.0;

// Loaded replay data & verification cursors
static inputRecordData_t	replayData;
static int					nextCheckpointIdx = 0;
static int					nextMarkIdx = 0;
static float				maxPosDrift = 0.0f;
static float				maxAngDrift = 0.0f;
static float				endPosDrift = 0.0f;
static float				endAngDrift = 0.0f;

// Per-frame benchmark timing samples (microseconds)
static idList<uint64>		samplesFrameWallUs;
static idList<uint64>		samplesGameUs;
static idList<uint64>		samplesFrontendUs;
static idList<uint64>		samplesBackendUs;
static idList<uint64>		samplesGpuUs;
static idList<uint64>		samplesSyncUs;
static idList<uint64>		samplesSoundUs;

// Temporary cvar overrides restored on replay completion/abort/shutdown
static bool					savedAiBenchSeed = false;
static int					origAiBenchSeed = 0;
static bool					savedSwapInterval = false;
static int					origSwapInterval = 0;

// ---------------------------------------------------------------------------
// Utility helpers
// ---------------------------------------------------------------------------
static const char* StateName( inputReplayState_t s )
{
	switch( s )
	{
		case IRS_IDLE:				return "IDLE";
		case IRS_ARMED_RECORD_WAIT:	return "ARMED_RECORD_WAIT";
		case IRS_ARMED_RECORD_LOAD:	return "ARMED_RECORD_LOAD";
		case IRS_RECORDING:			return "RECORDING";
		case IRS_LOADING_REPLAY:	return "LOADING_REPLAY";
		case IRS_REPLAYING:			return "REPLAYING";
		default:					return "UNKNOWN";
	}
}

static int GetCVarIntSafe( const char* cvarName, int fallback )
{
	const idCVar* cv = cvarSystem->Find( cvarName );
	return ( cv != NULL ) ? cv->GetInteger() : fallback;
}

static float GetCVarFloatSafe( const char* cvarName, float fallback )
{
	const idCVar* cv = cvarSystem->Find( cvarName );
	return ( cv != NULL ) ? cv->GetFloat() : fallback;
}

static int GetCurrentGameMs()
{
	if( commonLocal.IsMapSpawned() && commonLocal.Game() != NULL )
	{
		return commonLocal.Game()->GetServerGameTimeMs();
	}
	return 0;
}

static bool GetCurrentPlayerPose( idVec3& origin, idAngles& angles )
{
	origin.Zero();
	angles.Zero();
	if( !commonLocal.IsMapSpawned() || gameEdit == NULL || !gameEdit->PlayerIsValid() )
	{
		return false;
	}
	gameEdit->PlayerGetOrigin( origin );
	gameEdit->PlayerGetViewAngles( angles );
	return true;
}

static float MaxAngleDriftDeg( const idAngles& a, const idAngles& b )
{
	const float dp = idMath::Fabs( idMath::AngleDelta( a.pitch, b.pitch ) );
	const float dy = idMath::Fabs( idMath::AngleDelta( a.yaw, b.yaw ) );
	const float dr = idMath::Fabs( idMath::AngleDelta( a.roll, b.roll ) );
	return Max( dp, Max( dy, dr ) );
}

static void FormatTimestampLocal( char* outBuf, int outSize )
{
	const time_t now = time( NULL );
	const struct tm* t = localtime( &now );
	if( t != NULL )
	{
		strftime( outBuf, outSize, "%Y%m%d-%H%M%S", t );
	}
	else
	{
		idStr::Copynz( outBuf, "19700101-000000", outSize );
	}
}

static void FormatTimestampUtc( char* outBuf, int outSize )
{
	const time_t now = time( NULL );
	const struct tm* t = gmtime( &now );
	if( t == NULL )
	{
		t = localtime( &now );
	}
	if( t != NULL )
	{
		strftime( outBuf, outSize, "%Y%m%d-%H%M%S", t );
	}
	else
	{
		idStr::Copynz( outBuf, "19700101-000000", outSize );
	}
}

static void MakeDefaultRecordName( const char* mapSource, idStr& outName )
{
	idStr map = ( mapSource != NULL && mapSource[0] != '\0' ) ? mapSource : commonLocal.GetCurrentMapName();
	map.StripFileExtension();
	if( map.IsEmpty() )
	{
		map = "nomap";
	}
	for( int i = 0; i < map.Length(); i++ )
	{
		const char c = map[i];
		if( !( ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '_' || c == '-' ) )
		{
			map[i] = '_';
		}
	}
	if( map.Length() > 96 )
	{
		map.CapLength( 96 );
	}

	char stamp[32];
	FormatTimestampLocal( stamp, sizeof( stamp ) );

	outName = map;
	outName += "-";
	outName += stamp;
}

static uint32 HashStringFNV1a( const char* s )
{
	uint32 h = 2166136261u;
	if( s != NULL )
	{
		for( const unsigned char* p = ( const unsigned char* )s; *p != '\0'; ++p )
		{
			h ^= ( uint32 )( *p );
			h *= 16777619u;
		}
	}
	return h;
}

// Companion save slot: guaranteed [a-zA-Z0-9_] only (never altered by ScrubSaveGameFileName,
// which turns '-' into '_'), <= 35 chars so "GAME-" + slot is well under MAX_FOLDER_NAME_LENGTH (64),
// and includes an 8-hex hash so distinct record names like "a-b" and "a_b" never collide.
static idStr MakeCompanionSaveSlot( const char* recordName )
{
	idStr sanitized;
	if( recordName != NULL )
	{
		for( const char* p = recordName; *p != '\0' && sanitized.Length() < 23; ++p )
		{
			const char c = *p;
			if( ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '_' )
			{
				sanitized.Append( c );
			}
			else
			{
				sanitized.Append( '_' );
			}
		}
	}
	if( sanitized.IsEmpty() )
	{
		sanitized = "rec";
	}

	const uint32 h = HashStringFNV1a( recordName != NULL ? recordName : "" );
	char slotBuf[64];
	idStr::snPrintf( slotBuf, sizeof( slotBuf ), "ir_%s_%08x", sanitized.c_str(), ( unsigned int )h );
	return idStr( slotBuf );
}

static idStr MakeOptickCaptureName( const char* prefix, const char* baseName, const char* suffix )
{
	idStr out = ( prefix != NULL ) ? prefix : "ir";
	if( baseName != NULL && baseName[0] != '\0' )
	{
		out += "_";
		out += baseName;
	}
	if( suffix != NULL && suffix[0] != '\0' )
	{
		out += "_";
		out += suffix;
	}
	for( int i = 0; i < out.Length(); i++ )
	{
		const char c = out[i];
		if( !( ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '_' || c == '-' ) )
		{
			out[i] = '_';
		}
	}
	if( out.Length() > 118 )
	{
		const uint32 h = HashStringFNV1a( out.c_str() );
		out.CapLength( 109 );
		char tail[16];
		idStr::snPrintf( tail, sizeof( tail ), "_%08x", ( unsigned int )h );
		out += tail;
	}
	return out;
}

static void WriteRawToFile( idFile* file, const char* text, int len )
{
	if( file == NULL || text == NULL || len <= 0 )
	{
		return;
	}
	const bool prevGuard = inConsolePrintHook;
	inConsolePrintHook = true;
	file->Write( text, len );
	inConsolePrintHook = prevGuard;
}

static void FlushFileSafe( idFile* file )
{
	if( file == NULL )
	{
		return;
	}
	const bool prevGuard = inConsolePrintHook;
	inConsolePrintHook = true;
	file->Flush();
	inConsolePrintHook = prevGuard;
}

// ---------------------------------------------------------------------------
// Percentile & statistics helpers (tested by inputSelfTest)
// ---------------------------------------------------------------------------
static double ComputePercentileSorted( const uint64* sorted, int count, double p )
{
	if( count <= 0 || sorted == NULL )
	{
		return 0.0;
	}
	if( count == 1 )
	{
		return ( double )sorted[0];
	}
	const double clampedP = ( p < 0.0 ) ? 0.0 : ( ( p > 1.0 ) ? 1.0 : p );
	const double pos = clampedP * ( double )( count - 1 );
	const int lo = ( int )pos;
	const int hi = ( lo + 1 < count ) ? ( lo + 1 ) : lo;
	const double frac = pos - ( double )lo;
	return ( double )sorted[lo] * ( 1.0 - frac ) + ( double )sorted[hi] * frac;
}

static timingStats_t ComputeTimingStats( const idList<uint64>& samples, double scale )
{
	timingStats_t stats;
	const int n = samples.Num();
	if( n <= 0 )
	{
		return stats;
	}

	idList<uint64> sorted;
	sorted.SetNum( n );
	double sum = 0.0;
	for( int i = 0; i < n; i++ )
	{
		sorted[i] = samples[i];
		sum += ( double )samples[i];
	}
	std::sort( sorted.Ptr(), sorted.Ptr() + n );

	stats.minVal = ( double )sorted[0] * scale;
	stats.avgVal = ( sum / ( double )n ) * scale;
	stats.p50Val = ComputePercentileSorted( sorted.Ptr(), n, 0.50 ) * scale;
	stats.p95Val = ComputePercentileSorted( sorted.Ptr(), n, 0.95 ) * scale;
	stats.p99Val = ComputePercentileSorted( sorted.Ptr(), n, 0.99 ) * scale;
	stats.maxVal = ( double )sorted[n - 1] * scale;
	return stats;
}

static void ClearBenchmarkSamples()
{
	samplesFrameWallUs.Clear();
	samplesGameUs.Clear();
	samplesFrontendUs.Clear();
	samplesBackendUs.Clear();
	samplesGpuUs.Clear();
	samplesSyncUs.Clear();
	samplesSoundUs.Clear();
}

// ---------------------------------------------------------------------------
// Console metric inspection & Optick sync / record formatting helpers
// ---------------------------------------------------------------------------
static void InspectConsoleLineForMetrics( const char* line, int& outWarnings, int& outPipelineWaits, double& outPipelineWaitMs )
{
	if( line == NULL || line[0] == '\0' )
	{
		return;
	}
	if( strstr( line, "WARNING:" ) != NULL )
	{
		outWarnings++;
	}
	const char* pw = strstr( line, "a draw waited " );
	if( pw != NULL )
	{
		const char* msEnd = strstr( pw + 14, " ms for a pipeline:" );
		if( msEnd != NULL )
		{
			const double waitMs = atof( pw + 14 );
			outPipelineWaits++;
			if( waitMs > 0.0 )
			{
				outPipelineWaitMs += waitMs;
			}
		}
	}
}

static int FormatConsoleLinePrefix( char* outBuf, int outSize, int relTic, int gameMs, int engineFrame, uint64 nowUs, double relMs, bool optickActive, int optickRelFrame )
{
	return idStr::snPrintf( outBuf, outSize,
							"[tic=%d gtime=%d frame=%d us=%llu relMs=%.3f optick=%d optFrame=%d] ",
							relTic, gameMs, engineFrame, ( unsigned long long )nowUs, relMs,
							optickActive ? 1 : 0, optickRelFrame );
}

static int FormatRecordHeader( char* outBuf, int outSize, const inputRecordData_t& rec )
{
	return idStr::snPrintf( outBuf, outSize,
							"V 1\n"
							"H name %s\n"
							"H map %s\n"
							"H devmap %d\n"
							"H start_mode %s\n"
							"H save_slot %s\n"
							"H engine_version %s\n"
							"H com_engineHz %.6f\n"
							"H ai_benchSeed %d\n"
							"H sj_rigidBodies %d\n"
							"H r_skinCompute %d\n"
							"H timescale %.6f\n"
							"H start_game_ms %d\n"
							"H start_origin %.6f %.6f %.6f\n"
							"H start_angles %.6f %.6f %.6f\n"
							"H wall_utc %s\n",
							rec.name.c_str(),
							rec.mapName.c_str(),
							rec.devmap ? 1 : 0,
							rec.startMode.c_str(),
							rec.saveSlot.IsEmpty() ? "none" : rec.saveSlot.c_str(),
							rec.engineVersion.c_str(),
							rec.comEngineHz,
							rec.aiBenchSeed,
							rec.sjRigidBodies,
							rec.rSkinCompute,
							rec.timescale,
							rec.startGameMs,
							rec.startOrigin.x, rec.startOrigin.y, rec.startOrigin.z,
							rec.startAngles.pitch, rec.startAngles.yaw, rec.startAngles.roll,
							rec.wallUtc.c_str() );
}

static int FormatTicLine( char* outBuf, int outSize, const inputTicRecord_t& tic )
{
	return idStr::snPrintf( outBuf, outSize,
							"T %d %d %d %d %d %d %d %02x %u %u %d %d %u %d\n",
							tic.relTic,
							tic.renderFrame,
							( int )tic.angles[0],
							( int )tic.angles[1],
							( int )tic.angles[2],
							( int )tic.forwardmove,
							( int )tic.rightmove,
							( unsigned int )tic.buttons,
							( unsigned int )tic.impulse,
							( unsigned int )tic.impulseSequence,
							( int )tic.mx,
							( int )tic.my,
							( unsigned int )tic.fireCount,
							tic.clientMs );
}

static int FormatPoseCheckpointLine( char* outBuf, int outSize, const inputPoseCheckpoint_t& cp )
{
	return idStr::snPrintf( outBuf, outSize,
							"P %d %.6f %.6f %.6f %.6f %.6f %.6f %d\n",
							cp.relTic,
							cp.origin.x, cp.origin.y, cp.origin.z,
							cp.angles.pitch, cp.angles.yaw, cp.angles.roll,
							cp.gameMs );
}

static int FormatMarkLine( char* outBuf, int outSize, int relTic, const char* label )
{
	return idStr::snPrintf( outBuf, outSize, "M %d %s\n", relTic, label );
}

static int FormatEndTrailerLine( char* outBuf, int outSize, int tics, int endGameMs, const idVec3& endOrigin, const idAngles& endAngles, const char* reason )
{
	return idStr::snPrintf( outBuf, outSize,
							"E tics %d end_game_ms %d end_origin %.6f %.6f %.6f end_angles %.6f %.6f %.6f reason %s\n",
							tics,
							endGameMs,
							endOrigin.x, endOrigin.y, endOrigin.z,
							endAngles.pitch, endAngles.yaw, endAngles.roll,
							reason );
}

static int FormatOptickSyncSessionStart( char* outBuf, int outSize, const char* mode, const char* name, const char* map, const char* startMode,
										 int engineFrame, uint64 nowUs, int optickBuilt, bool optickActive, const char* capName )
{
	return idStr::snPrintf( outBuf, outSize,
							"# OPTICK_SYNC event=SESSION_START mode=%s name=%s map=%s startMode=%s engineFrame=%d us=%llu optickBuilt=%d optickActive=%d optickCapture=%s\n",
							mode, name, map, startMode, engineFrame, ( unsigned long long )nowUs,
							optickBuilt, optickActive ? 1 : 0, ( capName != NULL && capName[0] != '\0' ) ? capName : "none" );
}

static int FormatOptickSyncCaptureBegin( char* outBuf, int outSize, const char* capName, const char* relPath, int engineFrame, int firstOptickFrame, int tic, uint64 nowUs )
{
	return idStr::snPrintf( outBuf, outSize,
							"# OPTICK_SYNC event=OPTICK_CAPTURE_BEGIN optickName=%s optickPath=%s engineFrame=%d firstOptickFrame=%d tic=%d us=%llu\n",
							( capName != NULL && capName[0] != '\0' ) ? capName : "none",
							( relPath != NULL && relPath[0] != '\0' ) ? relPath : "none",
							engineFrame, firstOptickFrame, tic, ( unsigned long long )nowUs );
}

static int FormatOptickSyncCaptureEnd( char* outBuf, int outSize, const char* capName, const char* relPath, int engineFrame, int lastOptickFrame, int tic, uint64 nowUs )
{
	return idStr::snPrintf( outBuf, outSize,
							"# OPTICK_SYNC event=OPTICK_CAPTURE_END optickName=%s optickPath=%s engineFrame=%d lastOptickFrame=%d tic=%d us=%llu\n",
							( capName != NULL && capName[0] != '\0' ) ? capName : "none",
							( relPath != NULL && relPath[0] != '\0' ) ? relPath : "none",
							engineFrame, lastOptickFrame, tic, ( unsigned long long )nowUs );
}

static int FormatOptickSyncTickAnchor( char* outBuf, int outSize, int tic, int gameMs, int engineFrame, uint64 nowUs, double relMs,
									   const idVec3& pos, const idAngles& ang, double frameMs,
									   uint64 gameUs, uint64 rfUs, uint64 rbUs, uint64 gpuUs, uint64 syncUs, uint64 soundUs )
{
	return idStr::snPrintf( outBuf, outSize,
							"# OPTICK_SYNC event=TICK_ANCHOR tic=%d gtime=%d engineFrame=%d us=%llu relMs=%.3f pos=(%.6f %.6f %.6f) ang=(%.6f %.6f %.6f) frameMs=%.3f gameUs=%llu rfUs=%llu rbUs=%llu gpuUs=%llu syncUs=%llu soundUs=%llu\n",
							tic, gameMs, engineFrame, ( unsigned long long )nowUs, relMs,
							pos.x, pos.y, pos.z, ang.pitch, ang.yaw, ang.roll, frameMs,
							( unsigned long long )gameUs, ( unsigned long long )rfUs, ( unsigned long long )rbUs,
							( unsigned long long )gpuUs, ( unsigned long long )syncUs, ( unsigned long long )soundUs );
}

static int FormatOptickSyncUserMark( char* outBuf, int outSize, int tic, int engineFrame, uint64 nowUs, const char* label )
{
	return idStr::snPrintf( outBuf, outSize,
							"# OPTICK_SYNC event=USER_MARK tic=%d engineFrame=%d us=%llu label=%s\n",
							tic, engineFrame, ( unsigned long long )nowUs, label );
}

static int FormatOptickSyncSessionEnd( char* outBuf, int outSize, const char* mode, const char* name, int tics, int frames,
									   int engineFrame, uint64 nowUs, double relMs, const char* reason )
{
	return idStr::snPrintf( outBuf, outSize,
							"# OPTICK_SYNC event=SESSION_END mode=%s name=%s tics=%d frames=%d engineFrame=%d us=%llu relMs=%.3f reason=%s\n",
							mode, name, tics, frames, engineFrame, ( unsigned long long )nowUs, relMs, reason );
}

static int FormatBenchSummaryLine( char* outBuf, int outSize, const char* name, const char* mode, int tics, int frames,
								   double wallMs, double avgFps,
								   const timingStats_t& frameMs,
								   const timingStats_t& gameUs,
								   const timingStats_t& rfUs,
								   const timingStats_t& rbUs,
								   const timingStats_t& gpuUs,
								   const timingStats_t& syncUs,
								   const timingStats_t& soundUs,
								   float maxPosDriftVal, float maxAngDriftVal,
								   float endPosDriftVal, float endAngDriftVal,
								   int warnings, int pipeWaits, double pipeWaitMs )
{
	return idStr::snPrintf( outBuf, outSize,
							"# BENCH_SUMMARY name=%s mode=%s tics=%d frames=%d wallMs=%.3f avgFps=%.2f "
							"frameMs(min/avg/p50/p95/p99/max)=%.3f/%.3f/%.3f/%.3f/%.3f/%.3f "
							"gameUs(avg/p95)=%.1f/%.1f rfUs(avg/p95)=%.1f/%.1f rbUs(avg/p95)=%.1f/%.1f "
							"gpuUs(avg/p95)=%.1f/%.1f syncUs(avg/p95)=%.1f/%.1f soundUs(avg/p95)=%.1f/%.1f "
							"maxPosDrift=%.6f maxAngDrift=%.6f endPosDrift=%.6f endAngDrift=%.6f "
							"warnings=%d pipelineWaits=%d pipelineWaitMs=%.3f\n",
							name, mode, tics, frames, wallMs, avgFps,
							frameMs.minVal, frameMs.avgVal, frameMs.p50Val, frameMs.p95Val, frameMs.p99Val, frameMs.maxVal,
							gameUs.avgVal, gameUs.p95Val,
							rfUs.avgVal, rfUs.p95Val,
							rbUs.avgVal, rbUs.p95Val,
							gpuUs.avgVal, gpuUs.p95Val,
							syncUs.avgVal, syncUs.p95Val,
							soundUs.avgVal, soundUs.p95Val,
							maxPosDriftVal, maxAngDriftVal, endPosDriftVal, endAngDriftVal,
							warnings, pipeWaits, pipeWaitMs );
}

// ---------------------------------------------------------------------------
// Parser for V 1 .rec.txt format (used by inputPlay and inputSelfTest)
// ---------------------------------------------------------------------------
static bool OnlyTrailingWhitespace( const char* s )
{
	if( s == NULL )
	{
		return true;
	}
	while( *s != '\0' )
	{
		if( *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n' )
		{
			return false;
		}
		++s;
	}
	return true;
}

static bool ParseRecordText( const char* text, int textLen, inputRecordData_t& out, idStr& outErr )
{
	out.Clear();
	outErr.Clear();

	if( text == NULL || textLen <= 0 )
	{
		outErr = "empty recording file";
		return false;
	}

	bool sawVersion = false;
	bool sawMap = false;
	bool sawStartMode = false;
	int lineNum = 0;

	const char* cursor = text;
	const char* const end = text + textLen;

	while( cursor < end )
	{
		const char* lineStart = cursor;
		while( cursor < end && *cursor != '\n' )
		{
			++cursor;
		}
		const char* lineEnd = cursor;
		if( cursor < end && *cursor == '\n' )
		{
			++cursor;
		}
		while( lineEnd > lineStart && ( *( lineEnd - 1 ) == '\r' || *( lineEnd - 1 ) == ' ' || *( lineEnd - 1 ) == '\t' ) )
		{
			--lineEnd;
		}
		while( lineStart < lineEnd && ( *lineStart == ' ' || *lineStart == '\t' ) )
		{
			++lineStart;
		}
		lineNum++;

		const int len = ( int )( lineEnd - lineStart );
		if( len <= 0 || lineStart[0] == '#' )
		{
			continue;
		}

		idStr line;
		line.Append( lineStart, len );
		const char* s = line.c_str();

		if( !sawVersion )
		{
			int ver = 0;
			int consumed = 0;
			if( sscanf( s, "V %d%n", &ver, &consumed ) != 1 || !OnlyTrailingWhitespace( s + consumed ) )
			{
				outErr.Format( "line %d: expected 'V 1' header", lineNum );
				return false;
			}
			if( ver != 1 )
			{
				outErr.Format( "line %d: unsupported record version %d (expected 1)", lineNum, ver );
				return false;
			}
			out.version = ver;
			sawVersion = true;
			continue;
		}

		if( s[0] == 'H' && ( s[1] == ' ' || s[1] == '\t' ) )
		{
			const char* p = s + 2;
			while( *p == ' ' || *p == '\t' )
			{
				++p;
			}
			const char* keyStart = p;
			while( *p != '\0' && *p != ' ' && *p != '\t' )
			{
				++p;
			}
			if( p == keyStart )
			{
				outErr.Format( "line %d: empty H key", lineNum );
				return false;
			}
			idStr key;
			key.Append( keyStart, ( int )( p - keyStart ) );

			while( *p == ' ' || *p == '\t' )
			{
				++p;
			}
			const char* val = p;

			if( key == "name" )
			{
				out.name = val;
			}
			else if( key == "map" )
			{
				if( val[0] == '\0' )
				{
					outErr.Format( "line %d: empty H map value", lineNum );
					return false;
				}
				out.mapName = val;
				sawMap = true;
			}
			else if( key == "devmap" )
			{
				int v = 0, consumed = 0;
				if( sscanf( val, "%d%n", &v, &consumed ) != 1 || !OnlyTrailingWhitespace( val + consumed ) || ( v != 0 && v != 1 ) )
				{
					outErr.Format( "line %d: invalid H devmap value '%s'", lineNum, val );
					return false;
				}
				out.devmap = ( v != 0 );
			}
			else if( key == "start_mode" )
			{
				if( idStr::Cmp( val, "map" ) != 0 && idStr::Cmp( val, "save" ) != 0 )
				{
					outErr.Format( "line %d: invalid H start_mode '%s' (expected map or save)", lineNum, val );
					return false;
				}
				out.startMode = val;
				sawStartMode = true;
			}
			else if( key == "save_slot" )
			{
				out.saveSlot = val;
			}
			else if( key == "engine_version" )
			{
				out.engineVersion = val;
			}
			else if( key == "com_engineHz" )
			{
				float v = 0.0f;
				int consumed = 0;
				if( sscanf( val, "%f%n", &v, &consumed ) != 1 || !OnlyTrailingWhitespace( val + consumed ) || !( v > 0.0f ) )
				{
					outErr.Format( "line %d: invalid H com_engineHz '%s'", lineNum, val );
					return false;
				}
				out.comEngineHz = v;
			}
			else if( key == "ai_benchSeed" )
			{
				int v = 0, consumed = 0;
				if( sscanf( val, "%d%n", &v, &consumed ) != 1 || !OnlyTrailingWhitespace( val + consumed ) )
				{
					outErr.Format( "line %d: invalid H ai_benchSeed '%s'", lineNum, val );
					return false;
				}
				out.aiBenchSeed = v;
			}
			else if( key == "sj_rigidBodies" )
			{
				int v = 0, consumed = 0;
				if( sscanf( val, "%d%n", &v, &consumed ) != 1 || !OnlyTrailingWhitespace( val + consumed ) )
				{
					outErr.Format( "line %d: invalid H sj_rigidBodies '%s'", lineNum, val );
					return false;
				}
				out.sjRigidBodies = v;
			}
			else if( key == "r_skinCompute" )
			{
				int v = 0, consumed = 0;
				if( sscanf( val, "%d%n", &v, &consumed ) != 1 || !OnlyTrailingWhitespace( val + consumed ) )
				{
					outErr.Format( "line %d: invalid H r_skinCompute '%s'", lineNum, val );
					return false;
				}
				out.rSkinCompute = v;
			}
			else if( key == "timescale" )
			{
				float v = 0.0f;
				int consumed = 0;
				if( sscanf( val, "%f%n", &v, &consumed ) != 1 || !OnlyTrailingWhitespace( val + consumed ) || !( v > 0.0f ) )
				{
					outErr.Format( "line %d: invalid H timescale '%s'", lineNum, val );
					return false;
				}
				out.timescale = v;
			}
			else if( key == "start_game_ms" )
			{
				int v = 0, consumed = 0;
				if( sscanf( val, "%d%n", &v, &consumed ) != 1 || !OnlyTrailingWhitespace( val + consumed ) )
				{
					outErr.Format( "line %d: invalid H start_game_ms '%s'", lineNum, val );
					return false;
				}
				out.startGameMs = v;
			}
			else if( key == "start_origin" )
			{
				float x = 0.0f, y = 0.0f, z = 0.0f;
				int consumed = 0;
				if( sscanf( val, "%f %f %f%n", &x, &y, &z, &consumed ) != 3 || !OnlyTrailingWhitespace( val + consumed ) )
				{
					outErr.Format( "line %d: invalid H start_origin '%s'", lineNum, val );
					return false;
				}
				out.startOrigin.Set( x, y, z );
			}
			else if( key == "start_angles" )
			{
				float pitch = 0.0f, yaw = 0.0f, roll = 0.0f;
				int consumed = 0;
				if( sscanf( val, "%f %f %f%n", &pitch, &yaw, &roll, &consumed ) != 3 || !OnlyTrailingWhitespace( val + consumed ) )
				{
					outErr.Format( "line %d: invalid H start_angles '%s'", lineNum, val );
					return false;
				}
				out.startAngles.Set( pitch, yaw, roll );
			}
			else if( key == "wall_utc" )
			{
				out.wallUtc = val;
			}
			// Forward-compatible: unknown H keys are ignored cleanly.
		}
		else if( s[0] == 'T' && ( s[1] == ' ' || s[1] == '\t' ) )
		{
			int relTic = 0, renderFrame = 0;
			int ang0 = 0, ang1 = 0, ang2 = 0;
			int fwd = 0, right = 0;
			unsigned int buttons = 0, impulse = 0, impulseSeq = 0, fireCount = 0;
			int mx = 0, my = 0, clientMs = 0;
			int consumed = 0;

			const int fields = sscanf( s, "T %d %d %d %d %d %d %d %x %u %u %d %d %u %d%n",
									   &relTic, &renderFrame,
									   &ang0, &ang1, &ang2,
									   &fwd, &right,
									   &buttons, &impulse, &impulseSeq,
									   &mx, &my, &fireCount, &clientMs,
									   &consumed );
			if( fields != 14 || !OnlyTrailingWhitespace( s + consumed ) )
			{
				outErr.Format( "line %d: malformed T record", lineNum );
				return false;
			}
			if( relTic != out.tics.Num() )
			{
				outErr.Format( "line %d: non-contiguous T relTic %d (expected %d)", lineNum, relTic, out.tics.Num() );
				return false;
			}
			if( ang0 < -32768 || ang0 > 32767 || ang1 < -32768 || ang1 > 32767 || ang2 < -32768 || ang2 > 32767 ||
				fwd < -128 || fwd > 127 || right < -128 || right > 127 ||
				buttons > 255u || impulse > 255u || impulseSeq > 255u ||
				mx < -32768 || mx > 32767 || my < -32768 || my > 32767 || fireCount > 65535u )
			{
				outErr.Format( "line %d: T record field out of range", lineNum );
				return false;
			}

			inputTicRecord_t tic;
			tic.relTic = relTic;
			tic.renderFrame = renderFrame;
			tic.angles[0] = ( short )ang0;
			tic.angles[1] = ( short )ang1;
			tic.angles[2] = ( short )ang2;
			tic.forwardmove = ( signed char )fwd;
			tic.rightmove = ( signed char )right;
			tic.buttons = ( byte )buttons;
			tic.impulse = ( byte )impulse;
			tic.impulseSequence = ( byte )impulseSeq;
			tic.mx = ( short )mx;
			tic.my = ( short )my;
			tic.fireCount = ( uint16 )fireCount;
			tic.clientMs = clientMs;
			out.tics.Append( tic );
		}
		else if( s[0] == 'P' && ( s[1] == ' ' || s[1] == '\t' ) )
		{
			int relTic = 0, gameMs = 0, consumed = 0;
			float ox = 0.0f, oy = 0.0f, oz = 0.0f;
			float pitch = 0.0f, yaw = 0.0f, roll = 0.0f;
			const int fields = sscanf( s, "P %d %f %f %f %f %f %f %d%n",
									   &relTic, &ox, &oy, &oz, &pitch, &yaw, &roll, &gameMs, &consumed );
			if( fields != 8 || !OnlyTrailingWhitespace( s + consumed ) || relTic < 0 )
			{
				outErr.Format( "line %d: malformed P checkpoint", lineNum );
				return false;
			}
			inputPoseCheckpoint_t cp;
			cp.relTic = relTic;
			cp.origin.Set( ox, oy, oz );
			cp.angles.Set( pitch, yaw, roll );
			cp.gameMs = gameMs;
			out.checkpoints.Append( cp );
		}
		else if( s[0] == 'M' && ( s[1] == ' ' || s[1] == '\t' ) )
		{
			int relTic = 0, consumed = 0;
			char labelBuf[128];
			labelBuf[0] = '\0';
			const int fields = sscanf( s, "M %d %127s%n", &relTic, labelBuf, &consumed );
			if( fields != 2 || !OnlyTrailingWhitespace( s + consumed ) || relTic < 0 || !ValidDiagnosticName( labelBuf ) )
			{
				outErr.Format( "line %d: malformed M bookmark", lineNum );
				return false;
			}
			inputBookmark_t mark;
			mark.relTic = relTic;
			mark.label = labelBuf;
			out.marks.Append( mark );
		}
		else if( s[0] == 'E' && ( s[1] == ' ' || s[1] == '\t' ) )
		{
			int endTics = 0, endGameMs = 0, consumed = 0;
			float ox = 0.0f, oy = 0.0f, oz = 0.0f;
			float pitch = 0.0f, yaw = 0.0f, roll = 0.0f;
			char reasonBuf[64];
			reasonBuf[0] = '\0';
			const int fields = sscanf( s, "E tics %d end_game_ms %d end_origin %f %f %f end_angles %f %f %f reason %63s%n",
									   &endTics, &endGameMs, &ox, &oy, &oz, &pitch, &yaw, &roll, reasonBuf, &consumed );
			if( fields != 9 || !OnlyTrailingWhitespace( s + consumed ) || endTics < 0 || reasonBuf[0] == '\0' )
			{
				outErr.Format( "line %d: malformed E trailer", lineNum );
				return false;
			}
			out.hasEndTrailer = true;
			out.endTics = endTics;
			out.endGameMs = endGameMs;
			out.endOrigin.Set( ox, oy, oz );
			out.endAngles.Set( pitch, yaw, roll );
			out.endReason = reasonBuf;
		}
		else
		{
			outErr.Format( "line %d: unknown record type", lineNum );
			return false;
		}
	}

	if( !sawVersion )
	{
		outErr = "missing V 1 header";
		return false;
	}
	if( !sawMap || out.mapName.IsEmpty() )
	{
		outErr = "missing required header: map";
		return false;
	}
	if( !sawStartMode )
	{
		outErr = "missing required header: start_mode";
		return false;
	}
	if( out.startMode == "save" && ( out.saveSlot.IsEmpty() || out.saveSlot == "none" ) )
	{
		outErr = "start_mode save requires a valid save_slot";
		return false;
	}
	if( out.tics.Num() <= 0 )
	{
		outErr = "recording contains 0 tics";
		return false;
	}

	return true;
}

// ---------------------------------------------------------------------------
// Sister console log lifecycle & structured line emission
// ---------------------------------------------------------------------------
static int CurrentSessionTic()
{
	if( irState == IRS_RECORDING )
	{
		return recordedTics;
	}
	if( irState == IRS_REPLAYING )
	{
		return replayedTics;
	}
	return 0;
}

static void FlushConsoleLineBuffer()
{
	if( consoleLineLen <= 0 )
	{
		return;
	}
	consoleLineBuf[consoleLineLen] = '\0';

	if( consoleLogFile != NULL )
	{
		const uint64 nowUs = Sys_Microseconds();
		const double relMs = ( nowUs >= sessionStartUs ) ? ( ( double )( nowUs - sessionStartUs ) * 0.001 ) : 0.0;
		const bool optActive = OptickCapture_IsActive();
		const int optFrame = optActive ? ( idLib::frameNumber - OptickCapture_GetFirstFrame() ) : -1;

		char prefix[192];
		const int prefixLen = FormatConsoleLinePrefix( prefix, sizeof( prefix ),
													   CurrentSessionTic(), GetCurrentGameMs(),
													   idLib::frameNumber, nowUs, relMs,
													   optActive, optFrame );
		WriteRawToFile( consoleLogFile, prefix, prefixLen );
		WriteRawToFile( consoleLogFile, consoleLineBuf, consoleLineLen );
		WriteRawToFile( consoleLogFile, "\n", 1 );
	}

	InspectConsoleLineForMetrics( consoleLineBuf, warningCount, pipelineWaitCount, pipelineWaitTotalMs );
	consoleLineLen = 0;
	consoleLineBuf[0] = '\0';
}

static void WriteSyncLineToConsoleLog( const char* line, bool flushNow )
{
	if( consoleLogFile == NULL || line == NULL || line[0] == '\0' )
	{
		return;
	}
	const bool prevGuard = inConsolePrintHook;
	inConsolePrintHook = true;
	FlushConsoleLineBuffer();
	WriteRawToFile( consoleLogFile, line, ( int )strlen( line ) );
	if( flushNow )
	{
		FlushFileSafe( consoleLogFile );
		lastFlushUs = Sys_Microseconds();
	}
	inConsolePrintHook = prevGuard;
}

static void OpenSisterConsoleLog( const char* relPath, const char* modeTag )
{
	if( consoleLogFile != NULL )
	{
		const bool prevGuard = inConsolePrintHook;
		inConsolePrintHook = true;
		FlushConsoleLineBuffer();
		FlushFileSafe( consoleLogFile );
		fileSystem->CloseFile( consoleLogFile );
		consoleLogFile = NULL;
		inConsolePrintHook = prevGuard;
	}

	consoleLineLen = 0;
	consoleLineBuf[0] = '\0';
	warningCount = 0;
	pipelineWaitCount = 0;
	pipelineWaitTotalMs = 0.0;

	const bool prevGuard = inConsolePrintHook;
	inConsolePrintHook = true;
	consoleLogFile = fileSystem->OpenFileWrite( relPath, "fs_savepath" );
	inConsolePrintHook = prevGuard;

	if( consoleLogFile == NULL )
	{
		common->Warning( "inputReplay: failed to open sister console log '%s'", relPath );
		return;
	}

	activeLogRelPath = relPath;

#if USE_OPTICK
	const int optickBuilt = 1;
#else
	const int optickBuilt = 0;
#endif
	char line[512];
	FormatOptickSyncSessionStart( line, sizeof( line ), modeTag, activeName.c_str(), activeMap.c_str(),
								  activeStartMode.c_str(), idLib::frameNumber, sessionStartUs,
								  optickBuilt, OptickCapture_IsActive(), OptickCapture_GetActiveName() );
	WriteSyncLineToConsoleLog( line, true );
}

static void CloseSisterConsoleLog()
{
	if( consoleLogFile == NULL )
	{
		return;
	}
	const bool prevGuard = inConsolePrintHook;
	inConsolePrintHook = true;
	FlushConsoleLineBuffer();
	FlushFileSafe( consoleLogFile );
	fileSystem->CloseFile( consoleLogFile );
	consoleLogFile = NULL;
	inConsolePrintHook = prevGuard;
}

// ---------------------------------------------------------------------------
// Temporary CVar save / restore for replay
// ---------------------------------------------------------------------------
static void RestoreReplayTempCVars()
{
	if( savedAiBenchSeed )
	{
		cvarSystem->SetCVarInteger( "ai_benchSeed", origAiBenchSeed );
		savedAiBenchSeed = false;
	}
	if( savedSwapInterval )
	{
		cvarSystem->SetCVarInteger( "r_swapInterval", origSwapInterval );
		savedSwapInterval = false;
	}
}

static void StopReplayOwnedOptickIfNeeded( int tic )
{
	if( !optickStartedByReplay )
	{
		return;
	}
	if( !loggedOptickEndForSession && OptickCapture_IsActive() && consoleLogFile != NULL )
	{
		const char* capName = OptickCapture_GetActiveName();
		const char* relPath = !optickActiveRelPath.IsEmpty() ? optickActiveRelPath.c_str() : va( "optick/%s.opt", ( capName && capName[0] ) ? capName : optickRequestedName.c_str() );
		char line[512];
		FormatOptickSyncCaptureEnd( line, sizeof( line ),
									( capName && capName[0] ) ? capName : optickRequestedName.c_str(),
									relPath, idLib::frameNumber, idLib::frameNumber, tic, Sys_Microseconds() );
		WriteSyncLineToConsoleLog( line, true );
		loggedOptickEndForSession = true;
	}
	OptickCapture_StopForReplay();
	optickStartedByReplay = false;
}

static void MaybeStartOptickForSession( const char* prefix, const char* suffix )
{
	optickStartedByReplay = false;
	loggedOptickEndForSession = false;
	optickRequestedName.Clear();
	optickActiveRelPath.Clear();

	if( !pendingOptick )
	{
		return;
	}
	if( OptickCapture_IsActive() )
	{
		common->Printf( "inputReplay: Optick capture '%s' is already active; leaving it untouched\n", OptickCapture_GetActiveName() );
		return;
	}
	const idStr capName = MakeOptickCaptureName( prefix, activeName.c_str(), suffix );
	if( OptickCapture_StartForReplay( capName.c_str() ) )
	{
		optickStartedByReplay = true;
		optickRequestedName = capName;
		optickActiveRelPath = va( "optick/%s.opt", capName.c_str() );
	}
}

// ---------------------------------------------------------------------------
// Recording & replay start / finalize helpers
// ---------------------------------------------------------------------------
static bool StartRecordingNow( const char* recName, const char* mapName, bool devmap, const char* startMode, const char* saveSlot, bool normalizeBaseline )
{
	activeName = recName;
	activeMap = mapName;
	activeStartMode = startMode;
	activeSaveSlot = ( saveSlot != NULL && saveSlot[0] != '\0' ) ? saveSlot : "none";
	activeRecRelPath.Format( "inputrecords/%s.rec.txt", activeName.c_str() );
	activeLogRelPath.Format( "inputrecords/%s.console.log", activeName.c_str() );

	recFile = fileSystem->OpenFileWrite( activeRecRelPath.c_str(), "fs_savepath" );
	if( recFile == NULL )
	{
		common->Warning( "inputRecord: failed to open '%s' for writing", activeRecRelPath.c_str() );
		irState = IRS_IDLE;
		return false;
	}

	if( normalizeBaseline )
	{
		baselineAngles[0] = lastSubmittedAngles[0];
		baselineAngles[1] = lastSubmittedAngles[1];
		baselineAngles[2] = lastSubmittedAngles[2];
		baselineImpulseSeq = lastSubmittedImpulseSeq;
	}
	else
	{
		baselineAngles[0] = 0;
		baselineAngles[1] = 0;
		baselineAngles[2] = 0;
		baselineImpulseSeq = 0;
	}

	idVec3 startOrigin;
	idAngles startAngles;
	GetCurrentPlayerPose( startOrigin, startAngles );

	char wallUtc[32];
	FormatTimestampUtc( wallUtc, sizeof( wallUtc ) );

	inputRecordData_t hdr;
	hdr.version = 1;
	hdr.name = activeName;
	hdr.mapName = activeMap;
	hdr.devmap = devmap;
	hdr.startMode = activeStartMode;
	hdr.saveSlot = activeSaveSlot;
	hdr.engineVersion = cvarSystem->GetCVarString( "si_version" );
	hdr.comEngineHz = com_engineHz.GetFloat();
	hdr.aiBenchSeed = GetCVarIntSafe( "ai_benchSeed", 0 );
	hdr.sjRigidBodies = GetCVarIntSafe( "sj_rigidBodies", 0 );
	hdr.rSkinCompute = GetCVarIntSafe( "r_skinCompute", 0 );
	hdr.timescale = GetCVarFloatSafe( "timescale", 1.0f );
	hdr.startGameMs = GetCurrentGameMs();
	hdr.startOrigin = startOrigin;
	hdr.startAngles = startAngles;
	hdr.wallUtc = wallUtc;

	char headerBuf[2048];
	const int headerLen = FormatRecordHeader( headerBuf, sizeof( headerBuf ), hdr );
	WriteRawToFile( recFile, headerBuf, headerLen );
	FlushFileSafe( recFile );

	sessionStartUs = Sys_Microseconds();
	benchWallStartUs = 0;
	lastFlushUs = sessionStartUs;
	recordedTics = 0;
	sessionFrames = 0;
	nextAnchorTic = 0;
	ticsThisFrame = 0;
	hasPendingOptickMark = false;
	pendingOptickMark[0] = '\0';
	ClearBenchmarkSamples();

	irState = IRS_RECORDING;
	OpenSisterConsoleLog( activeLogRelPath.c_str(), "RECORD" );
	MaybeStartOptickForSession( "rec", NULL );

	common->Printf( "inputRecord: recording '%s' (map=%s, devmap=%d, start_mode=%s, save_slot=%s) -> %s\n",
					activeName.c_str(), activeMap.c_str(), devmap ? 1 : 0, activeStartMode.c_str(),
					activeSaveSlot.c_str(), activeRecRelPath.c_str() );
	return true;
}

static void FinalizeRecording( const char* reason )
{
	if( irState != IRS_RECORDING )
	{
		return;
	}

	const uint64 endUs = Sys_Microseconds();
	const double relMs = ( endUs >= sessionStartUs ) ? ( ( double )( endUs - sessionStartUs ) * 0.001 ) : 0.0;

	idVec3 endOrigin;
	idAngles endAngles;
	GetCurrentPlayerPose( endOrigin, endAngles );
	const int endGameMs = GetCurrentGameMs();

	if( recFile != NULL )
	{
		char endLine[512];
		const int len = FormatEndTrailerLine( endLine, sizeof( endLine ), recordedTics, endGameMs, endOrigin, endAngles, reason );
		WriteRawToFile( recFile, endLine, len );
		FlushFileSafe( recFile );
		fileSystem->CloseFile( recFile );
		recFile = NULL;
	}

	StopReplayOwnedOptickIfNeeded( recordedTics );

	if( consoleLogFile != NULL )
	{
		char syncEnd[512];
		FormatOptickSyncSessionEnd( syncEnd, sizeof( syncEnd ), "RECORD", activeName.c_str(),
									recordedTics, sessionFrames, idLib::frameNumber, endUs, relMs, reason );
		WriteSyncLineToConsoleLog( syncEnd, true );
		CloseSisterConsoleLog();
	}

	const idStr savedName = activeName;
	const idStr savedPath = activeRecRelPath;
	const int totalTics = recordedTics;
	const int totalFrames = sessionFrames;

	irState = IRS_IDLE;
	hasPendingOptickMark = false;
	pendingOptickMark[0] = '\0';
	ClearBenchmarkSamples();

	common->Printf( "inputRecord: finished '%s' (%d tics, %d frames, %.1f ms, reason=%s) -> %s\n",
					savedName.c_str(), totalTics, totalFrames, relMs, reason, savedPath.c_str() );
}

static void StartReplayNow()
{
	activeName = replayData.name.IsEmpty() ? pendingName : replayData.name;
	activeMap = commonLocal.GetCurrentMapName();
	activeStartMode = replayData.startMode;
	activeSaveSlot = replayData.saveSlot;

	idStr effectiveTag = replayTag;
	if( effectiveTag.IsEmpty() )
	{
		char stamp[32];
		FormatTimestampLocal( stamp, sizeof( stamp ) );
		effectiveTag = stamp;
	}
	activeLogRelPath.Format( "inputrecords/%s.replay-%s.console.log", activeName.c_str(), effectiveTag.c_str() );

	sessionStartUs = Sys_Microseconds();
	benchWallStartUs = 0;
	lastFlushUs = sessionStartUs;
	replayedTics = 0;
	sessionFrames = 0;
	nextAnchorTic = 0;
	nextCheckpointIdx = 0;
	nextMarkIdx = 0;
	ticsThisFrame = 0;
	maxPosDrift = 0.0f;
	maxAngDrift = 0.0f;
	endPosDrift = 0.0f;
	endAngDrift = 0.0f;
	hasPendingOptickMark = false;
	pendingOptickMark[0] = '\0';
	ClearBenchmarkSamples();

	if( usercmdGen != NULL )
	{
		usercmdGen->Clear();
	}

	irState = IRS_REPLAYING;
	OpenSisterConsoleLog( activeLogRelPath.c_str(), "REPLAY" );
	MaybeStartOptickForSession( "rep", effectiveTag.c_str() );

	common->Printf( "inputPlay: replaying '%s' (%d tics, mode=%s, map=%s, start_mode=%s) -> %s\n",
					activeName.c_str(), replayData.tics.Num(), replayBenchMode ? "bench" : "realtime",
					activeMap.c_str(), activeStartMode.c_str(), activeLogRelPath.c_str() );
}

static void FinishReplay( const char* reason )
{
	if( irState != IRS_REPLAYING && irState != IRS_LOADING_REPLAY )
	{
		return;
	}

	const bool wasReplaying = ( irState == IRS_REPLAYING );
	const uint64 endUs = Sys_Microseconds();
	const double relMs = ( endUs >= sessionStartUs ) ? ( ( double )( endUs - sessionStartUs ) * 0.001 ) : 0.0;
	const uint64 wallBaseUs = ( benchWallStartUs != 0 ) ? benchWallStartUs : sessionStartUs;
	const double wallMs = ( endUs >= wallBaseUs ) ? ( ( double )( endUs - wallBaseUs ) * 0.001 ) : 0.0;
	const double avgFps = ( wallMs > 0.0 && sessionFrames > 0 ) ? ( ( double )sessionFrames * 1000.0 / wallMs ) : 0.0;

	char sessionEndBuf[512];
	sessionEndBuf[0] = '\0';
	char benchSummaryBuf[1024];
	benchSummaryBuf[0] = '\0';

	if( wasReplaying )
	{
		StopReplayOwnedOptickIfNeeded( replayedTics );

		// Flush any partial line BEFORE reading final warning/pipeline wait counters
		if( consoleLogFile != NULL )
		{
			const bool prevGuard = inConsolePrintHook;
			inConsolePrintHook = true;
			FlushConsoleLineBuffer();
			inConsolePrintHook = prevGuard;
		}

		FormatOptickSyncSessionEnd( sessionEndBuf, sizeof( sessionEndBuf ), "REPLAY", activeName.c_str(),
									replayedTics, sessionFrames, idLib::frameNumber, endUs, relMs, reason );

		const timingStats_t frameMsStats = ComputeTimingStats( samplesFrameWallUs, 0.001 );
		const timingStats_t gameUsStats = ComputeTimingStats( samplesGameUs, 1.0 );
		const timingStats_t rfUsStats = ComputeTimingStats( samplesFrontendUs, 1.0 );
		const timingStats_t rbUsStats = ComputeTimingStats( samplesBackendUs, 1.0 );
		const timingStats_t gpuUsStats = ComputeTimingStats( samplesGpuUs, 1.0 );
		const timingStats_t syncUsStats = ComputeTimingStats( samplesSyncUs, 1.0 );
		const timingStats_t soundUsStats = ComputeTimingStats( samplesSoundUs, 1.0 );

		FormatBenchSummaryLine( benchSummaryBuf, sizeof( benchSummaryBuf ),
								activeName.c_str(), replayBenchMode ? "bench" : "realtime",
								replayedTics, sessionFrames, wallMs, avgFps,
								frameMsStats, gameUsStats, rfUsStats, rbUsStats, gpuUsStats, syncUsStats, soundUsStats,
								maxPosDrift, maxAngDrift, endPosDrift, endAngDrift,
								warningCount, pipelineWaitCount, pipelineWaitTotalMs );

		if( consoleLogFile != NULL )
		{
			WriteSyncLineToConsoleLog( sessionEndBuf, false );
			WriteSyncLineToConsoleLog( benchSummaryBuf, true );
			CloseSisterConsoleLog();
		}

		if( usercmdGen != NULL )
		{
			usercmdGen->Clear();
		}
	}
	else
	{
		StopReplayOwnedOptickIfNeeded( 0 );
		CloseSisterConsoleLog();
	}

	RestoreReplayTempCVars();

	const idStr finishedName = activeName;
	const idStr finishedLog = activeLogRelPath;
	irState = IRS_IDLE;
	replayData.Clear();
	ClearBenchmarkSamples();
	hasPendingOptickMark = false;
	pendingOptickMark[0] = '\0';

	if( wasReplaying )
	{
		common->Printf( "%s", sessionEndBuf );
		common->Printf( "%s", benchSummaryBuf );
		common->Printf( "inputPlay: finished '%s' (reason=%s, log=%s)\n", finishedName.c_str(), reason, finishedLog.c_str() );
	}
	else
	{
		common->Printf( "inputPlay: aborted load for '%s' (reason=%s)\n", finishedName.c_str(), reason );
	}
}

// ---------------------------------------------------------------------------
// File reading helper for inputPlay (checks normal FS, then explicit fs_savepath)
// ---------------------------------------------------------------------------
static bool ReadRecordFile( const char* relPath, idStr& outText )
{
	outText.Clear();

	idFile* f = fileSystem->OpenFileRead( relPath );
	if( f == NULL )
	{
		const char* osPath = fileSystem->RelativePathToOSPath( relPath, "fs_savepath" );
		if( osPath != NULL && osPath[0] != '\0' )
		{
			f = fileSystem->OpenExplicitFileRead( osPath );
		}
	}
	if( f == NULL )
	{
		return false;
	}

	const int len = f->Length();
	if( len > 0 )
	{
		idTempArray<char> buf( len + 1 );
		const int readBytes = f->Read( buf.Ptr(), len );
		buf[Max( 0, readBytes )] = '\0';
		outText.Append( buf.Ptr(), Max( 0, readBytes ) );
	}
	fileSystem->CloseFile( f );
	return true;
}

static bool IsSlotEnumerated( const char* saveSlot )
{
	if( session == NULL || saveSlot == NULL || saveSlot[0] == '\0' )
	{
		return false;
	}
	const saveGameDetailsList_t& sgdl = session->GetSaveGameManager().GetEnumeratedSavegames();
	for( int i = 0; i < sgdl.Num(); i++ )
	{
		if( sgdl[i].slotName == saveSlot )
		{
			return true;
		}
	}
	return false;
}

} // anonymous namespace

// ===========================================================================
// Public Framework Hooks (declared in InputReplay.h)
// ===========================================================================

void InputReplay_BeginFrame( bool mapSpawned, bool pauseGame )
{
	frameMapSpawned = mapSpawned;
	framePaused = pauseGame;
	ticsThisFrame = 0;

	if( irState == IRS_ARMED_RECORD_LOAD || irState == IRS_LOADING_REPLAY )
	{
		if( !mapSpawned && idLib::frameNumber > loadArmFrame + 1 && session != NULL )
		{
			const idSession::sessionState_t ss = session->GetState();
			if( ss == idSession::IDLE )
			{
				if( irState == IRS_LOADING_REPLAY )
				{
					FinishReplay( "load_failed" );
				}
				else
				{
					common->Printf( "inputRecord: map load failed or was cancelled; returning to IDLE\n" );
					irState = IRS_IDLE;
				}
			}
		}
		return;
	}

	if( irState == IRS_RECORDING && mapSpawned && !pauseGame )
	{
		if( benchWallStartUs == 0 )
		{
			benchWallStartUs = Sys_Microseconds();
		}
	}
	else if( irState == IRS_REPLAYING && mapSpawned && !pauseGame )
	{
		if( benchWallStartUs == 0 )
		{
			benchWallStartUs = Sys_Microseconds();
		}
		// Fire any recorded bookmarks whose tic is about to run this frame
		while( nextMarkIdx < replayData.marks.Num() && replayData.marks[nextMarkIdx].relTic <= replayedTics )
		{
			const inputBookmark_t& mark = replayData.marks[nextMarkIdx];
			char line[384];
			FormatOptickSyncUserMark( line, sizeof( line ), mark.relTic, idLib::frameNumber, Sys_Microseconds(), mark.label.c_str() );
			WriteSyncLineToConsoleLog( line, true );
			idStr::Copynz( pendingOptickMark, mark.label.c_str(), sizeof( pendingOptickMark ) );
			hasPendingOptickMark = true;
			nextMarkIdx++;
		}
	}
}

void InputReplay_EndFrame( uint64 frameWallUs, uint64 gameUs, uint64 frontendUs, uint64 backendUs, uint64 gpuUs, uint64 syncUs, uint64 soundUs )
{
	if( ( irState != IRS_RECORDING && irState != IRS_REPLAYING ) || !frameMapSpawned || framePaused || ticsThisFrame <= 0 )
	{
		return;
	}

	sessionFrames++;
	samplesFrameWallUs.Append( frameWallUs );
	samplesGameUs.Append( gameUs );
	samplesFrontendUs.Append( frontendUs );
	samplesBackendUs.Append( backendUs );
	samplesGpuUs.Append( gpuUs );
	samplesSyncUs.Append( syncUs );
	samplesSoundUs.Append( soundUs );

	const uint64 nowUs = Sys_Microseconds();
	const double relMs = ( nowUs >= sessionStartUs ) ? ( ( double )( nowUs - sessionStartUs ) * 0.001 ) : 0.0;
	const double frameMs = ( double )frameWallUs * 0.001;
	const int interval = Max( 1, inputReplay_anchorInterval.GetInteger() );
	const int gameMs = GetCurrentGameMs();

	if( irState == IRS_RECORDING )
	{
		const int completedTic = recordedTics - 1;
		if( completedTic == 0 || completedTic >= nextAnchorTic )
		{
			idVec3 pos;
			idAngles ang;
			GetCurrentPlayerPose( pos, ang );

			inputPoseCheckpoint_t cp;
			cp.relTic = completedTic;
			cp.origin = pos;
			cp.angles = ang;
			cp.gameMs = gameMs;

			char poseLine[256];
			const int poseLen = FormatPoseCheckpointLine( poseLine, sizeof( poseLine ), cp );
			WriteRawToFile( recFile, poseLine, poseLen );

			char anchorLine[512];
			FormatOptickSyncTickAnchor( anchorLine, sizeof( anchorLine ), completedTic, gameMs,
										idLib::frameNumber, nowUs, relMs, pos, ang, frameMs,
										gameUs, frontendUs, backendUs, gpuUs, syncUs, soundUs );
			const bool doFlush = ( nowUs >= lastFlushUs + 1000000ULL );
			WriteSyncLineToConsoleLog( anchorLine, doFlush );
			if( doFlush )
			{
				FlushFileSafe( recFile );
				lastFlushUs = nowUs;
			}
			nextAnchorTic = completedTic + interval;
		}
	}
	else if( irState == IRS_REPLAYING )
	{
		const int completedTic = replayedTics - 1;
		const bool anchorDue = ( completedTic == 0 || completedTic >= nextAnchorTic );
		const bool cpDue = ( nextCheckpointIdx < replayData.checkpoints.Num() && replayData.checkpoints[nextCheckpointIdx].relTic <= completedTic );
		const bool replayDone = ( replayedTics >= replayData.tics.Num() );

		idVec3 pos;
		idAngles ang;
		bool havePose = false;
		if( anchorDue || cpDue || replayDone )
		{
			havePose = GetCurrentPlayerPose( pos, ang );
		}

		while( nextCheckpointIdx < replayData.checkpoints.Num() && replayData.checkpoints[nextCheckpointIdx].relTic <= completedTic )
		{
			const inputPoseCheckpoint_t& cp = replayData.checkpoints[nextCheckpointIdx];
			if( cp.relTic == completedTic && havePose && inputReplay_verifyDrift.GetBool() )
			{
				const float posD = ( pos - cp.origin ).Length();
				const float angD = MaxAngleDriftDeg( ang, cp.angles );
				if( posD > maxPosDrift )
				{
					maxPosDrift = posD;
				}
				if( angD > maxAngDrift )
				{
					maxAngDrift = angD;
				}
			}
			nextCheckpointIdx++;
		}

		if( anchorDue )
		{
			char anchorLine[512];
			FormatOptickSyncTickAnchor( anchorLine, sizeof( anchorLine ), completedTic, gameMs,
										idLib::frameNumber, nowUs, relMs, pos, ang, frameMs,
										gameUs, frontendUs, backendUs, gpuUs, syncUs, soundUs );
			const bool doFlush = ( nowUs >= lastFlushUs + 1000000ULL );
			WriteSyncLineToConsoleLog( anchorLine, doFlush );
			nextAnchorTic = completedTic + interval;
		}

		if( replayDone )
		{
			if( replayData.hasEndTrailer && havePose && inputReplay_verifyDrift.GetBool() )
			{
				endPosDrift = ( pos - replayData.endOrigin ).Length();
				endAngDrift = MaxAngleDriftDeg( ang, replayData.endAngles );
				if( endPosDrift > maxPosDrift )
				{
					maxPosDrift = endPosDrift;
				}
				if( endAngDrift > maxAngDrift )
				{
					maxAngDrift = endAngDrift;
				}
			}
			FinishReplay( "completed" );
			if( inputReplay_quitOnDone.GetBool() )
			{
				cmdSystem->AppendCommandText( "quit\n" );
			}
		}
	}
}

void InputReplay_OnMapUnload()
{
	// Expected map unloads while waiting for our own load or armed at menu must NOT abort!
	if( irState == IRS_ARMED_RECORD_WAIT || irState == IRS_ARMED_RECORD_LOAD || irState == IRS_LOADING_REPLAY )
	{
		return;
	}
	if( irState == IRS_RECORDING )
	{
		FinalizeRecording( "map_exit" );
	}
	else if( irState == IRS_REPLAYING )
	{
		FinishReplay( "map_exit" );
	}
}

void InputReplay_OnMapLoaded()
{
	// Both InitFromNewMap (with settle empty usercmds) and InitFromSaveGame (idPlayer::Restore)
	// leave player usercmd.angles == {0,0,0} and oldImpulseSequence == 0.
	lastSubmittedAngles[0] = 0;
	lastSubmittedAngles[1] = 0;
	lastSubmittedAngles[2] = 0;
	lastSubmittedImpulseSeq = 0;

	if( irState == IRS_ARMED_RECORD_WAIT || irState == IRS_ARMED_RECORD_LOAD )
	{
		if( session != NULL && session->GetState() != idSession::INGAME )
		{
			common->Warning( "inputRecord: map load did not enter INGAME; cancelling armed recording" );
			irState = IRS_IDLE;
			return;
		}
		if( commonLocal.IsMultiplayer() )
		{
			common->Warning( "inputRecord: multiplayer map loaded; cancelling armed single-player recording" );
			irState = IRS_IDLE;
			return;
		}
		if( irState == IRS_ARMED_RECORD_WAIT && commonLocal.IsSaveGameLoad() )
		{
			common->Warning( "inputRecord: armed recording triggered on a savegame load (recorded as start_mode map)" );
		}

		idStr recName = pendingName;
		if( recName.IsEmpty() )
		{
			MakeDefaultRecordName( commonLocal.GetCurrentMapName(), recName );
		}
		const bool devmap = ( irState == IRS_ARMED_RECORD_LOAD )
							? pendingDevmap
							: ( ( commonLocal.Game() != NULL && commonLocal.Game()->GetServerInfo().GetBool( "devmap" ) ) || com_developer.GetBool() );
		StartRecordingNow( recName.c_str(), commonLocal.GetCurrentMapName(), devmap, "map", "none", false );
	}
	else if( irState == IRS_LOADING_REPLAY )
	{
		if( session != NULL && session->GetState() != idSession::INGAME )
		{
			common->Warning( "inputPlay: map load did not enter INGAME; aborting replay" );
			FinishReplay( "load_failed" );
			return;
		}
		StartReplayNow();
	}
}

void InputReplay_Shutdown()
{
	if( !idLib::IsMainThread() )
	{
		return;
	}
	if( irState == IRS_RECORDING )
	{
		FinalizeRecording( "shutdown" );
	}
	else if( irState == IRS_REPLAYING || irState == IRS_LOADING_REPLAY )
	{
		FinishReplay( "shutdown" );
	}
	else
	{
		irState = IRS_IDLE;
		RestoreReplayTempCVars();
		CloseSisterConsoleLog();
		if( recFile != NULL )
		{
			FlushFileSafe( recFile );
			fileSystem->CloseFile( recFile );
			recFile = NULL;
		}
	}
}

void InputReplay_OnConsolePrint( const char* cleanMsg )
{
	if( !idLib::IsMainThread() || inConsolePrintHook || consoleLogFile == NULL || cleanMsg == NULL || cleanMsg[0] == '\0' )
	{
		return;
	}

	inConsolePrintHook = true;
	for( const char* p = cleanMsg; *p != '\0'; ++p )
	{
		const char c = *p;
		if( c == '\r' )
		{
			continue;
		}
		if( c == '\n' )
		{
			FlushConsoleLineBuffer();
			continue;
		}
		if( consoleLineLen >= ( int )sizeof( consoleLineBuf ) - 1 )
		{
			FlushConsoleLineBuffer();
		}
		consoleLineBuf[consoleLineLen++] = c;
	}
	inConsolePrintHook = false;
}

void InputReplay_OnOptickStateChange( bool began, const char* capName, const char* relPath, int firstOrLastFrame )
{
	if( !idLib::IsMainThread() || consoleLogFile == NULL )
	{
		return;
	}

	const uint64 nowUs = Sys_Microseconds();
	char line[512];
	if( began )
	{
		optickActiveRelPath = ( relPath != NULL ) ? relPath : "";
		loggedOptickEndForSession = false;
		FormatOptickSyncCaptureBegin( line, sizeof( line ), capName, relPath,
									  idLib::frameNumber, firstOrLastFrame, CurrentSessionTic(), nowUs );
	}
	else
	{
		if( loggedOptickEndForSession )
		{
			return;
		}
		loggedOptickEndForSession = true;
		FormatOptickSyncCaptureEnd( line, sizeof( line ), capName, relPath,
									idLib::frameNumber, firstOrLastFrame, CurrentSessionTic(), nowUs );
	}
	WriteSyncLineToConsoleLog( line, true );
}

bool InputReplay_IsRecording()
{
	return irState == IRS_RECORDING;
}

bool InputReplay_IsPlaying()
{
	return irState == IRS_REPLAYING;
}

bool InputReplay_IsBenchUncapped()
{
	return irState == IRS_REPLAYING && replayBenchMode;
}

void InputReplay_ObserveSubmittedCmd( const usercmd_t& cmd )
{
	lastSubmittedAngles[0] = cmd.angles[0];
	lastSubmittedAngles[1] = cmd.angles[1];
	lastSubmittedAngles[2] = cmd.angles[2];
	lastSubmittedImpulseSeq = cmd.impulseSequence;
}

void InputReplay_RecordTic( const usercmd_t& cmd, int ticGameFrame )
{
	if( irState != IRS_RECORDING || recFile == NULL )
	{
		return;
	}

	inputTicRecord_t tic;
	tic.relTic = recordedTics;
	tic.renderFrame = idLib::frameNumber;
	tic.angles[0] = ( short )( ( uint16 )cmd.angles[0] - ( uint16 )baselineAngles[0] );
	tic.angles[1] = ( short )( ( uint16 )cmd.angles[1] - ( uint16 )baselineAngles[1] );
	tic.angles[2] = ( short )( ( uint16 )cmd.angles[2] - ( uint16 )baselineAngles[2] );
	tic.forwardmove = cmd.forwardmove;
	tic.rightmove = cmd.rightmove;
	tic.buttons = cmd.buttons;
	tic.impulse = cmd.impulse;
	tic.impulseSequence = ( byte )( cmd.impulseSequence - baselineImpulseSeq );
	tic.mx = cmd.mx;
	tic.my = cmd.my;
	tic.fireCount = cmd.fireCount;
	tic.clientMs = cmd.clientGameMilliseconds;
	( void )ticGameFrame;

	char line[256];
	const int len = FormatTicLine( line, sizeof( line ), tic );
	WriteRawToFile( recFile, line, len );

	recordedTics++;
	ticsThisFrame++;
}

bool InputReplay_NextReplayTic( usercmd_t& outCmd, int ticGameFrame )
{
	if( irState != IRS_REPLAYING || replayedTics >= replayData.tics.Num() )
	{
		return false;
	}

	const inputTicRecord_t& tic = replayData.tics[replayedTics];
	outCmd = usercmd_t();
	outCmd.angles[0] = tic.angles[0];
	outCmd.angles[1] = tic.angles[1];
	outCmd.angles[2] = tic.angles[2];
	outCmd.forwardmove = tic.forwardmove;
	outCmd.rightmove = tic.rightmove;
	outCmd.buttons = tic.buttons;
	outCmd.impulse = tic.impulse;
	outCmd.impulseSequence = tic.impulseSequence;
	outCmd.mx = tic.mx;
	outCmd.my = tic.my;
	outCmd.fireCount = tic.fireCount;
	outCmd.clientGameMilliseconds = FRAME_TO_MSEC( ticGameFrame );
	outCmd.serverGameMilliseconds = ( commonLocal.Game() != NULL ) ? commonLocal.Game()->GetServerGameTimeMs() : 0;

	replayedTics++;
	ticsThisFrame++;
	return true;
}

const char* InputReplay_GetOptickMode()
{
	if( irState == IRS_RECORDING )
	{
		return "RECORD";
	}
	if( irState == IRS_REPLAYING )
	{
		return "REPLAY";
	}
	return "IDLE";
}

int InputReplay_GetOptickTic()
{
	if( irState == IRS_RECORDING )
	{
		return recordedTics;
	}
	if( irState == IRS_REPLAYING )
	{
		return replayedTics;
	}
	return -1;
}

int InputReplay_GetOptickGameMs()
{
	return GetCurrentGameMs();
}

bool InputReplay_ConsumeOptickMark( char* outBuf, int outBufSize )
{
	if( !hasPendingOptickMark || outBuf == NULL || outBufSize <= 0 )
	{
		return false;
	}
	idStr::Copynz( outBuf, pendingOptickMark, outBufSize );
	hasPendingOptickMark = false;
	pendingOptickMark[0] = '\0';
	return true;
}

// ===========================================================================
// Console Commands
// ===========================================================================

CONSOLE_COMMAND( inputRecord, "record deterministic player inputs: inputRecord [name] [fresh | map <mapname> | devmap <mapname>] [optick]", NULL )
{
	if( irState != IRS_IDLE )
	{
		common->Printf( "inputRecord: busy (state=%s, name=%s); run inputStop first\n", StateName( irState ), activeName.c_str() );
		return;
	}
	if( commonLocal.IsMultiplayer() )
	{
		common->Printf( "inputRecord: single-player only\n" );
		return;
	}

	idStr explicitName;
	idStr targetMap;
	bool wantFresh = false;
	bool wantDevmap = false;
	bool wantOptick = false;

	for( int i = 1; i < args.Argc(); i++ )
	{
		const char* tok = args.Argv( i );
		if( idStr::Icmp( tok, "fresh" ) == 0 )
		{
			wantFresh = true;
		}
		else if( idStr::Icmp( tok, "map" ) == 0 )
		{
			if( i + 1 >= args.Argc() )
			{
				common->Printf( "usage: inputRecord [name] [fresh | map <mapname> | devmap <mapname>] [optick]\n" );
				return;
			}
			targetMap = args.Argv( ++i );
			wantDevmap = false;
		}
		else if( idStr::Icmp( tok, "devmap" ) == 0 )
		{
			if( i + 1 >= args.Argc() )
			{
				common->Printf( "usage: inputRecord [name] [fresh | map <mapname> | devmap <mapname>] [optick]\n" );
				return;
			}
			targetMap = args.Argv( ++i );
			wantDevmap = true;
		}
		else if( idStr::Icmp( tok, "optick" ) == 0 )
		{
			wantOptick = true;
		}
		else if( explicitName.IsEmpty() )
		{
			explicitName = tok;
		}
		else
		{
			common->Printf( "usage: inputRecord [name] [fresh | map <mapname> | devmap <mapname>] [optick]\n" );
			return;
		}
	}

	if( wantFresh && !targetMap.IsEmpty() )
	{
		common->Printf( "inputRecord: cannot combine 'fresh' with 'map'/'devmap'\n" );
		return;
	}
	if( !explicitName.IsEmpty() && !ValidDiagnosticName( explicitName.c_str() ) )
	{
		common->Printf( "inputRecord: name '%s' takes letters, digits, _ and - only (max 127 chars)\n", explicitName.c_str() );
		return;
	}

	pendingOptick = wantOptick || inputReplay_autoOptick.GetBool();

	// Mode 1: explicit map / devmap launch
	if( !targetMap.IsEmpty() )
	{
		idStr recName = explicitName;
		if( recName.IsEmpty() )
		{
			MakeDefaultRecordName( targetMap.c_str(), recName );
		}
		pendingName = recName;
		activeName = recName;
		pendingDevmap = wantDevmap;
		loadArmFrame = idLib::frameNumber;
		irState = IRS_ARMED_RECORD_LOAD;

		commonLocal.StartNewGame( targetMap.c_str(), wantDevmap, GAME_MODE_SINGLEPLAYER );
		if( session == NULL || session->GetState() != idSession::LOADING )
		{
			common->Warning( "inputRecord: failed to start map '%s'", targetMap.c_str() );
			irState = IRS_IDLE;
		}
		return;
	}

	// Mode 2: fresh reload of current map
	if( wantFresh )
	{
		if( !commonLocal.IsMapSpawned() )
		{
			common->Printf( "inputRecord fresh: no map is currently loaded\n" );
			return;
		}
		const idStr curMap = commonLocal.GetCurrentMapName();
		const bool curDevmap = ( commonLocal.Game() != NULL && commonLocal.Game()->GetServerInfo().GetBool( "devmap" ) ) || com_developer.GetBool();
		idStr recName = explicitName;
		if( recName.IsEmpty() )
		{
			MakeDefaultRecordName( curMap.c_str(), recName );
		}
		pendingName = recName;
		activeName = recName;
		pendingDevmap = curDevmap;
		loadArmFrame = idLib::frameNumber;
		irState = IRS_ARMED_RECORD_LOAD;

		commonLocal.StartNewGame( curMap.c_str(), curDevmap, GAME_MODE_SINGLEPLAYER );
		if( session == NULL || session->GetState() != idSession::LOADING )
		{
			common->Warning( "inputRecord: failed to reload map '%s'", curMap.c_str() );
			irState = IRS_IDLE;
		}
		return;
	}

	// Mode 3: main menu (no map spawned) -> arm for next map load
	if( !commonLocal.IsMapSpawned() )
	{
		pendingName = explicitName;
		activeName = explicitName.IsEmpty() ? "<auto>" : explicitName;
		pendingDevmap = com_developer.GetBool();
		irState = IRS_ARMED_RECORD_WAIT;
		common->Printf( "inputRecord: armed for next map load (name=%s, start_mode=map, optick=%d)\n",
						activeName.c_str(), pendingOptick ? 1 : 0 );
		return;
	}

	// Mode 4: mid-map recording via companion savegame
	idStr recName = explicitName;
	if( recName.IsEmpty() )
	{
		MakeDefaultRecordName( commonLocal.GetCurrentMapName(), recName );
	}
	const idStr saveSlot = MakeCompanionSaveSlot( recName.c_str() );
	if( session != NULL )
	{
		session->GetSaveGameManager().WaitForAllProcessors();
	}
	if( !commonLocal.SaveGame( saveSlot.c_str() ) )
	{
		common->Warning( "inputRecord: companion save '%s' failed; mid-map recording not started (ensure player is alive, saves are enabled, and no save/transition is active; or use 'inputRecord %s fresh')",
						 saveSlot.c_str(), recName.c_str() );
		return;
	}

	const bool curDevmap = ( commonLocal.Game() != NULL && commonLocal.Game()->GetServerInfo().GetBool( "devmap" ) ) || com_developer.GetBool();
	console->Close();
	StartRecordingNow( recName.c_str(), commonLocal.GetCurrentMapName(), curDevmap, "save", saveSlot.c_str(), true );
}

CONSOLE_COMMAND( inputPlay, "deterministically replay a recorded input stream: inputPlay <name> [bench] [optick] [tag <label>]", NULL )
{
	if( irState != IRS_IDLE )
	{
		common->Printf( "inputPlay: busy (state=%s, name=%s); run inputStop first\n", StateName( irState ), activeName.c_str() );
		return;
	}
	if( commonLocal.IsMultiplayer() )
	{
		common->Printf( "inputPlay: single-player only\n" );
		return;
	}
	if( args.Argc() < 2 )
	{
		common->Printf( "usage: inputPlay <name> [bench] [optick] [tag <label>]\n" );
		return;
	}

	const char* recName = args.Argv( 1 );
	if( !ValidDiagnosticName( recName ) )
	{
		common->Printf( "inputPlay: name '%s' takes letters, digits, _ and - only\n", recName );
		return;
	}

	bool wantBench = false;
	bool wantOptick = false;
	idStr tag;

	for( int i = 2; i < args.Argc(); i++ )
	{
		const char* tok = args.Argv( i );
		if( idStr::Icmp( tok, "bench" ) == 0 )
		{
			wantBench = true;
		}
		else if( idStr::Icmp( tok, "optick" ) == 0 )
		{
			wantOptick = true;
		}
		else if( idStr::Icmp( tok, "tag" ) == 0 )
		{
			if( i + 1 >= args.Argc() )
			{
				common->Printf( "usage: inputPlay <name> [bench] [optick] [tag <label>]\n" );
				return;
			}
			tag = args.Argv( ++i );
			if( !ValidDiagnosticName( tag.c_str() ) )
			{
				common->Printf( "inputPlay: tag '%s' takes letters, digits, _ and - only\n", tag.c_str() );
				return;
			}
		}
		else
		{
			common->Printf( "usage: inputPlay <name> [bench] [optick] [tag <label>]\n" );
			return;
		}
	}

	idStr relPath;
	relPath.Format( "inputrecords/%s.rec.txt", recName );

	idStr text;
	if( !ReadRecordFile( relPath.c_str(), text ) )
	{
		common->Warning( "inputPlay: could not open '%s'", relPath.c_str() );
		return;
	}

	inputRecordData_t parsed;
	idStr parseErr;
	if( !ParseRecordText( text.c_str(), text.Length(), parsed, parseErr ) )
	{
		common->Warning( "inputPlay: failed to parse '%s': %s", relPath.c_str(), parseErr.c_str() );
		return;
	}

	if( !parsed.hasEndTrailer )
	{
		common->Warning( "inputPlay: '%s' has no E trailer (interrupted recording); replaying %d recorded tics", relPath.c_str(), parsed.tics.Num() );
	}

	// Compatibility diagnostics (never force sj_rigidBodies / r_skinCompute so before/after benchmarks work)
	if( idMath::Fabs( parsed.comEngineHz - com_engineHz.GetFloat() ) > 0.01f )
	{
		common->Warning( "inputPlay: com_engineHz differs (recorded %.2f, current %.2f)", parsed.comEngineHz, com_engineHz.GetFloat() );
	}
	if( cvarSystem->Find( "sj_rigidBodies" ) != NULL && cvarSystem->GetCVarInteger( "sj_rigidBodies" ) != parsed.sjRigidBodies )
	{
		common->Printf( "inputPlay: note: sj_rigidBodies differs (recorded %d, current %d)\n",
						parsed.sjRigidBodies, cvarSystem->GetCVarInteger( "sj_rigidBodies" ) );
	}
	if( cvarSystem->Find( "r_skinCompute" ) != NULL && cvarSystem->GetCVarInteger( "r_skinCompute" ) != parsed.rSkinCompute )
	{
		common->Printf( "inputPlay: note: r_skinCompute differs (recorded %d, current %d)\n",
						parsed.rSkinCompute, cvarSystem->GetCVarInteger( "r_skinCompute" ) );
	}
	const float curTimescale = GetCVarFloatSafe( "timescale", 1.0f );
	if( idMath::Fabs( parsed.timescale - curTimescale ) > 0.001f )
	{
		common->Warning( "inputPlay: timescale differs (recorded %.3f, current %.3f)", parsed.timescale, curTimescale );
	}

	// Save & set temporary CVars
	savedAiBenchSeed = false;
	savedSwapInterval = false;
	if( parsed.startMode == "map" && cvarSystem->Find( "ai_benchSeed" ) != NULL )
	{
		origAiBenchSeed = cvarSystem->GetCVarInteger( "ai_benchSeed" );
		savedAiBenchSeed = true;
		cvarSystem->SetCVarInteger( "ai_benchSeed", parsed.aiBenchSeed );
	}
	if( wantBench && inputReplay_benchDisableVsync.GetBool() && cvarSystem->Find( "r_swapInterval" ) != NULL )
	{
		origSwapInterval = cvarSystem->GetCVarInteger( "r_swapInterval" );
		savedSwapInterval = true;
		cvarSystem->SetCVarInteger( "r_swapInterval", 0 );
	}

	replayData = std::move( parsed );
	pendingName = recName;
	activeName = replayData.name.IsEmpty() ? recName : replayData.name.c_str();
	replayBenchMode = wantBench;
	pendingOptick = wantOptick || inputReplay_autoOptick.GetBool();
	replayTag = tag;
	loadArmFrame = idLib::frameNumber;
	irState = IRS_LOADING_REPLAY;

	console->Close();

	if( replayData.startMode == "save" )
	{
		if( session != NULL )
		{
			if( session->GetSignInManager().GetMasterLocalUser() == NULL )
			{
				session->GetSignInManager().SetDesiredLocalUsers( 1, 1 );
				session->GetSignInManager().Pump();
			}
			session->GetSaveGameManager().WaitForAllProcessors();
			if( !IsSlotEnumerated( replayData.saveSlot.c_str() ) )
			{
				session->EnumerateSaveGamesSync();
			}
			if( !IsSlotEnumerated( replayData.saveSlot.c_str() ) )
			{
				const saveGameDetailsList_t& sgdl = session->GetSaveGameManager().GetEnumeratedSavegames();
				idStr detailsPath;
				detailsPath.Format( "savegame/%s%s/%s",
									GetSaveFolder( idSaveGameManager::PACKAGE_GAME ).c_str(),
									replayData.saveSlot.c_str(), SAVEGAME_DETAILS_FILENAME );
				idFile* checkFile = fileSystem->OpenFileRead( detailsPath.c_str() );
				if( checkFile != NULL )
				{
					fileSystem->CloseFile( checkFile );
					if( sgdl.Num() >= MAX_SAVEGAMES )
					{
						common->Warning( "inputPlay: savegame enumeration reached MAX_SAVEGAMES (%d); slot '%s' exists on disk but was not enumerated",
										 MAX_SAVEGAMES, replayData.saveSlot.c_str() );
					}
				}
			}
		}

		const bool loadOk = commonLocal.LoadGame( replayData.saveSlot.c_str() );
		if( !loadOk || session == NULL || session->GetState() != idSession::LOADING )
		{
			common->Warning( "inputPlay: failed to load companion save '%s' for '%s'", replayData.saveSlot.c_str(), activeName.c_str() );
			FinishReplay( "load_failed" );
		}
	}
	else
	{
		commonLocal.StartNewGame( replayData.mapName.c_str(), replayData.devmap, GAME_MODE_SINGLEPLAYER );
		if( session == NULL || session->GetState() != idSession::LOADING )
		{
			common->Warning( "inputPlay: failed to load map '%s' for '%s'", replayData.mapName.c_str(), activeName.c_str() );
			FinishReplay( "load_failed" );
		}
	}
}

CONSOLE_COMMAND( inputStop, "stop active input recording or abort active input replay", NULL )
{
	switch( irState )
	{
		case IRS_IDLE:
			common->Printf( "inputStop: nothing is active\n" );
			break;

		case IRS_ARMED_RECORD_WAIT:
		case IRS_ARMED_RECORD_LOAD:
			common->Printf( "inputStop: cancelled armed recording '%s'\n", activeName.c_str() );
			irState = IRS_IDLE;
			break;

		case IRS_RECORDING:
			FinalizeRecording( "stop" );
			break;

		case IRS_LOADING_REPLAY:
		case IRS_REPLAYING:
			FinishReplay( "stop" );
			break;
	}
}

CONSOLE_COMMAND( inputMark, "drop a synchronized bookmark into recording, sister console log, and Optick tags: inputMark <label>", NULL )
{
	if( args.Argc() != 2 || !ValidDiagnosticName( args.Argv( 1 ) ) )
	{
		common->Printf( "usage: inputMark <label> (letters, digits, _ and - only)\n" );
		return;
	}
	if( irState != IRS_RECORDING && irState != IRS_REPLAYING )
	{
		common->Printf( "inputMark: no recording or replay is active\n" );
		return;
	}

	const char* label = args.Argv( 1 );
	const int curTic = CurrentSessionTic();
	const uint64 nowUs = Sys_Microseconds();

	if( irState == IRS_RECORDING && recFile != NULL )
	{
		char recLine[256];
		const int recLen = FormatMarkLine( recLine, sizeof( recLine ), curTic, label );
		WriteRawToFile( recFile, recLine, recLen );
		FlushFileSafe( recFile );
	}

	char syncLine[384];
	FormatOptickSyncUserMark( syncLine, sizeof( syncLine ), curTic, idLib::frameNumber, nowUs, label );
	WriteSyncLineToConsoleLog( syncLine, true );

	idStr::Copynz( pendingOptickMark, label, sizeof( pendingOptickMark ) );
	hasPendingOptickMark = true;

	common->Printf( "inputMark: %s mark '%s' at tic %d\n", ( irState == IRS_RECORDING ) ? "recorded" : "logged", label, curTic );
}

CONSOLE_COMMAND( inputStatus, "print current InputReplay state and Optick status", NULL )
{
	const uint64 nowUs = Sys_Microseconds();
	const double elapsedMs = ( ( irState == IRS_RECORDING || irState == IRS_REPLAYING ) && nowUs >= sessionStartUs )
							 ? ( ( double )( nowUs - sessionStartUs ) * 0.001 ) : 0.0;
#if USE_OPTICK
	const int optickBuilt = 1;
#else
	const int optickBuilt = 0;
#endif
	const bool optActive = OptickCapture_IsActive();
	const char* optName = OptickCapture_GetActiveName();

	if( irState == IRS_REPLAYING )
	{
		common->Printf( "inputStatus: state=%s name=%s mode=%s map=%s tic=%d/%d frames=%d elapsedMs=%.1f optick(built=%d active=%d name=%s firstFrame=%d)\n",
						StateName( irState ), activeName.c_str(), replayBenchMode ? "bench" : "realtime",
						activeMap.c_str(), replayedTics, replayData.tics.Num(), sessionFrames, elapsedMs,
						optickBuilt, optActive ? 1 : 0, ( optName && optName[0] ) ? optName : "none", OptickCapture_GetFirstFrame() );
	}
	else if( irState == IRS_RECORDING )
	{
		common->Printf( "inputStatus: state=%s name=%s start_mode=%s map=%s tics=%d frames=%d elapsedMs=%.1f optick(built=%d active=%d name=%s firstFrame=%d)\n",
						StateName( irState ), activeName.c_str(), activeStartMode.c_str(),
						activeMap.c_str(), recordedTics, sessionFrames, elapsedMs,
						optickBuilt, optActive ? 1 : 0, ( optName && optName[0] ) ? optName : "none", OptickCapture_GetFirstFrame() );
	}
	else
	{
		common->Printf( "inputStatus: state=%s name=%s optick(built=%d active=%d name=%s firstFrame=%d)\n",
						StateName( irState ), ( irState == IRS_IDLE ) ? "none" : activeName.c_str(),
						optickBuilt, optActive ? 1 : 0, ( optName && optName[0] ) ? optName : "none", OptickCapture_GetFirstFrame() );
	}
}

CONSOLE_COMMAND( inputList, "list recorded .rec.txt files in inputrecords/", NULL )
{
	idFileList* files = fileSystem->ListFiles( "inputrecords", ".txt", true, false );
	if( files == NULL )
	{
		common->Printf( "inputList: no recordings found in inputrecords/\n" );
		return;
	}

	int count = 0;
	for( int i = 0; i < files->GetNumFiles(); i++ )
	{
		const char* fname = files->GetFile( i );
		const int len = idStr::Length( fname );
		if( len > 8 && idStr::Icmp( fname + len - 8, ".rec.txt" ) == 0 )
		{
			idStr stem( fname, 0, len - 8 );
			common->Printf( "  %s\n", stem.c_str() );
			count++;
		}
	}
	fileSystem->FreeFileList( files );

	if( count == 0 )
	{
		common->Printf( "inputList: no recordings found in inputrecords/\n" );
	}
	else
	{
		common->Printf( "inputList: %d recording(s) in inputrecords/\n", count );
	}
}

CONSOLE_COMMAND( inputSelfTest, "run in-process unit tests for InputReplay formatting, parsing, Optick sync lines, and percentiles", NULL )
{
	int passed = 0;
	int failed = 0;

	auto Check = [&]( bool cond, const char* desc )
	{
		if( cond )
		{
			passed++;
		}
		else
		{
			failed++;
			common->Printf( "inputSelfTest: FAIL: %s\n", desc );
		}
	};

	// 1. Format & parser round-trip (LF and CRLF)
	{
		inputRecordData_t src;
		src.version = 1;
		src.name = "unit_test-01";
		src.mapName = "game/mars_city1";
		src.devmap = true;
		src.startMode = "save";
		src.saveSlot = MakeCompanionSaveSlot( src.name.c_str() );
		src.engineVersion = "DOOM 3 BFG 1.4.0.1415 linux-x86_64 test build";
		src.comEngineHz = 60.0f;
		src.aiBenchSeed = 1337;
		src.sjRigidBodies = 1;
		src.rSkinCompute = 1;
		src.timescale = 1.0f;
		src.startGameMs = 4200;
		src.startOrigin.Set( -123.456789f, 0.25f, 987.654321f );
		src.startAngles.Set( -12.3456f, 179.999f, -0.5f );
		src.wallUtc = "20261223-214800";

		inputTicRecord_t t0 = {};
		t0.relTic = 0; t0.renderFrame = 100;
		t0.angles[0] = -32768; t0.angles[1] = 32767; t0.angles[2] = 0;
		t0.forwardmove = 127; t0.rightmove = -128;
		t0.buttons = 0x25; t0.impulse = 3; t0.impulseSequence = 1;
		t0.mx = -42; t0.my = 77; t0.fireCount = 65535; t0.clientMs = 1600;

		inputTicRecord_t t1 = {};
		t1.relTic = 1; t1.renderFrame = 101;
		t1.angles[0] = 123; t1.angles[1] = -456; t1.angles[2] = 7;
		t1.forwardmove = 0; t1.rightmove = 64;
		t1.buttons = 0xff; t1.impulse = 0; t1.impulseSequence = 1;
		t1.mx = 0; t1.my = 0; t1.fireCount = 0; t1.clientMs = 1616;

		inputPoseCheckpoint_t cp0 = {};
		cp0.relTic = 0;
		cp0.origin.Set( 1.234567f, -2.345678f, 3.456789f );
		cp0.angles.Set( 10.5f, -90.25f, 0.0f );
		cp0.gameMs = 4216;

		inputBookmark_t m0;
		m0.relTic = 1;
		m0.label = "hallway-enter_1";

		idStr doc;
		char buf[2048];
		FormatRecordHeader( buf, sizeof( buf ), src );
		doc += buf;
		FormatTicLine( buf, sizeof( buf ), t0 );
		doc += buf;
		FormatPoseCheckpointLine( buf, sizeof( buf ), cp0 );
		doc += buf;
		FormatMarkLine( buf, sizeof( buf ), m0.relTic, m0.label.c_str() );
		doc += buf;
		FormatTicLine( buf, sizeof( buf ), t1 );
		doc += buf;
		FormatEndTrailerLine( buf, sizeof( buf ), 2, 4232, idVec3( 10.0f, 20.0f, 30.0f ), idAngles( 1.0f, -2.0f, 3.0f ), "stop" );
		doc += buf;

		inputRecordData_t dst;
		idStr err;
		Check( ParseRecordText( doc.c_str(), doc.Length(), dst, err ), "round-trip LF parse succeeds" );
		Check( dst.version == 1 && dst.name == src.name && dst.mapName == src.mapName && dst.devmap == src.devmap, "round-trip identity headers" );
		Check( dst.startMode == "save" && dst.saveSlot == src.saveSlot, "round-trip start_mode and save_slot" );
		Check( dst.engineVersion == src.engineVersion, "round-trip engine_version with spaces" );
		Check( dst.aiBenchSeed == 1337 && dst.sjRigidBodies == 1 && dst.rSkinCompute == 1 && dst.startGameMs == 4200, "round-trip int headers" );
		Check( idMath::Fabs( dst.comEngineHz - 60.0f ) < 1e-4f && idMath::Fabs( dst.timescale - 1.0f ) < 1e-4f, "round-trip float headers" );
		Check( ( dst.startOrigin - src.startOrigin ).Length() < 1e-4f && MaxAngleDriftDeg( dst.startAngles, src.startAngles ) < 1e-4f, "round-trip start pose" );
		Check( dst.tics.Num() == 2, "round-trip tic count" );
		if( dst.tics.Num() == 2 )
		{
			const inputTicRecord_t& r0 = dst.tics[0];
			const inputTicRecord_t& r1 = dst.tics[1];
			Check( r0.angles[0] == -32768 && r0.angles[1] == 32767 && r0.angles[2] == 0 &&
				   r0.forwardmove == 127 && r0.rightmove == -128 && r0.buttons == 0x25 &&
				   r0.impulse == 3 && r0.impulseSequence == 1 && r0.mx == -42 && r0.my == 77 &&
				   r0.fireCount == 65535 && r0.clientMs == 1600, "round-trip tic 0 fields" );
			Check( r1.angles[0] == 123 && r1.angles[1] == -456 && r1.angles[2] == 7 &&
				   r1.buttons == 0xff && r1.rightmove == 64 && r1.clientMs == 1616, "round-trip tic 1 fields" );
		}
		Check( dst.checkpoints.Num() == 1 && dst.checkpoints[0].relTic == 0 &&
			   ( dst.checkpoints[0].origin - cp0.origin ).Length() < 1e-4f &&
			   MaxAngleDriftDeg( dst.checkpoints[0].angles, cp0.angles ) < 1e-4f &&
			   dst.checkpoints[0].gameMs == 4216, "round-trip P checkpoint" );
		Check( dst.marks.Num() == 1 && dst.marks[0].relTic == 1 && dst.marks[0].label == "hallway-enter_1", "round-trip M bookmark" );
		Check( dst.hasEndTrailer && dst.endTics == 2 && dst.endGameMs == 4232 &&
			   ( dst.endOrigin - idVec3( 10.0f, 20.0f, 30.0f ) ).Length() < 1e-4f &&
			   MaxAngleDriftDeg( dst.endAngles, idAngles( 1.0f, -2.0f, 3.0f ) ) < 1e-4f &&
			   dst.endReason == "stop", "round-trip E trailer" );

		// CRLF variant
		idStr crlfDoc = doc;
		crlfDoc.Replace( "\n", "\r\n" );
		inputRecordData_t dstCrlf;
		Check( ParseRecordText( crlfDoc.c_str(), crlfDoc.Length(), dstCrlf, err ) && dstCrlf.tics.Num() == 2, "round-trip CRLF parse succeeds" );
	}

	// 2. Companion save slot constraints & collision avoidance
	{
		const idStr slotHyphen = MakeCompanionSaveSlot( "bench-run" );
		const idStr slotUnder = MakeCompanionSaveSlot( "bench_run" );
		const idStr slotLong = MakeCompanionSaveSlot( "very_long_recording_name_exceeding_sixty_four_characters_abcdefghijklmnopqrstuvwxyz_0123456789" );
		Check( slotHyphen != slotUnder, "companion save slots distinguish hyphen vs underscore" );
		Check( slotLong.Length() <= 36 && ( GetSaveFolder( idSaveGameManager::PACKAGE_GAME ).Length() + slotLong.Length() < MAX_FOLDER_NAME_LENGTH ),
			   "companion save slot fits under MAX_FOLDER_NAME_LENGTH" );
		bool onlySafeChars = true;
		for( int i = 0; i < slotLong.Length(); i++ )
		{
			const char c = slotLong[i];
			if( !( ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '_' ) )
			{
				onlySafeChars = false;
			}
		}
		Check( onlySafeChars, "companion save slot contains only scrub-safe characters" );
	}

	// 3. Optick sync & console log prefix formatting + metric extraction
	{
		char buf[1024];
		FormatConsoleLinePrefix( buf, sizeof( buf ), 12, 200, 45, 987654ULL, 12.345, false, -1 );
		Check( idStr::Cmp( buf, "[tic=12 gtime=200 frame=45 us=987654 relMs=12.345 optick=0 optFrame=-1] " ) == 0, "console prefix optick=0" );
		FormatConsoleLinePrefix( buf, sizeof( buf ), 12, 200, 45, 987654ULL, 12.345, true, 5 );
		Check( idStr::Cmp( buf, "[tic=12 gtime=200 frame=45 us=987654 relMs=12.345 optick=1 optFrame=5] " ) == 0, "console prefix optick=1" );

		FormatOptickSyncSessionStart( buf, sizeof( buf ), "REPLAY", "demo1", "game/mars_city1", "map", 10, 5000ULL, 1, false, "" );
		Check( strstr( buf, "# OPTICK_SYNC event=SESSION_START mode=REPLAY name=demo1 map=game/mars_city1 startMode=map" ) != NULL, "SESSION_START format" );

		FormatOptickSyncCaptureBegin( buf, sizeof( buf ), "cap1", "optick/cap1.opt", 11, 11, 1, 6000ULL );
		Check( strstr( buf, "# OPTICK_SYNC event=OPTICK_CAPTURE_BEGIN optickName=cap1 optickPath=optick/cap1.opt engineFrame=11 firstOptickFrame=11 tic=1 us=6000" ) != NULL, "OPTICK_CAPTURE_BEGIN format" );

		FormatOptickSyncCaptureEnd( buf, sizeof( buf ), "cap1", "optick/cap1.opt", 71, 71, 61, 1006000ULL );
		Check( strstr( buf, "# OPTICK_SYNC event=OPTICK_CAPTURE_END optickName=cap1 optickPath=optick/cap1.opt engineFrame=71 lastOptickFrame=71 tic=61 us=1006000" ) != NULL, "OPTICK_CAPTURE_END format" );

		FormatOptickSyncTickAnchor( buf, sizeof( buf ), 60, 1000, 70, 999999ULL, 1000.0, idVec3( 1, 2, 3 ), idAngles( 4, 5, 6 ), 16.667, 1000, 2000, 3000, 4000, 500, 250 );
		Check( strstr( buf, "# OPTICK_SYNC event=TICK_ANCHOR tic=60 gtime=1000 engineFrame=70" ) != NULL &&
			   strstr( buf, "gameUs=1000 rfUs=2000 rbUs=3000 gpuUs=4000 syncUs=500 soundUs=250" ) != NULL, "TICK_ANCHOR format" );

		FormatOptickSyncUserMark( buf, sizeof( buf ), 30, 40, 555555ULL, "combat_start" );
		Check( strstr( buf, "# OPTICK_SYNC event=USER_MARK tic=30 engineFrame=40 us=555555 label=combat_start" ) != NULL, "USER_MARK format" );

		FormatOptickSyncSessionEnd( buf, sizeof( buf ), "REPLAY", "demo1", 60, 60, 70, 999999ULL, 1000.0, "completed" );
		Check( strstr( buf, "# OPTICK_SYNC event=SESSION_END mode=REPLAY name=demo1 tics=60 frames=60" ) != NULL, "SESSION_END format" );

		timingStats_t fakeSt;
		fakeSt.minVal = 1.0; fakeSt.avgVal = 2.0; fakeSt.p50Val = 2.0; fakeSt.p95Val = 3.0; fakeSt.p99Val = 4.0; fakeSt.maxVal = 5.0;
		FormatBenchSummaryLine( buf, sizeof( buf ), "demo1", "bench", 60, 60, 120.0, 500.0,
								fakeSt, fakeSt, fakeSt, fakeSt, fakeSt, fakeSt, fakeSt,
								0.0f, 0.0f, 0.0f, 0.0f, 1, 2, 20.0 );
		Check( strstr( buf, "# BENCH_SUMMARY name=demo1 mode=bench tics=60 frames=60" ) != NULL &&
			   strstr( buf, "frameMs(min/avg/p50/p95/p99/max)=1.000/2.000/2.000/3.000/4.000/5.000" ) != NULL &&
			   strstr( buf, "warnings=1 pipelineWaits=2 pipelineWaitMs=20.000" ) != NULL, "BENCH_SUMMARY format" );

		int w = 0, pw = 0;
		double pwMs = 0.0;
		InspectConsoleLineForMetrics( "WARNING: something happened", w, pw, pwMs );
		InspectConsoleLineForMetrics( "frame 42: a draw waited 14.5 ms for a pipeline: foo into bar, state 0, preSkinned=0", w, pw, pwMs );
		InspectConsoleLineForMetrics( "frame 43: a draw waited 5.5 ms for a pipeline: baz into qux, state 0, preSkinned=1", w, pw, pwMs );
		Check( w == 1 && pw == 2 && idMath::Fabs( pwMs - 20.0 ) < 1e-6, "console warning and pipeline wait metric parsing" );
	}

	// 4. Percentile & angle wraparound calculations
	{
		idList<uint64> samples;
		for( int i = 100; i >= 0; i-- )
		{
			samples.Append( ( uint64 )i );
		}
		const timingStats_t st = ComputeTimingStats( samples, 1.0 );
		Check( idMath::Fabs( st.minVal - 0.0 ) < 1e-6 &&
			   idMath::Fabs( st.avgVal - 50.0 ) < 1e-6 &&
			   idMath::Fabs( st.p50Val - 50.0 ) < 1e-6 &&
			   idMath::Fabs( st.p95Val - 95.0 ) < 1e-6 &&
			   idMath::Fabs( st.p99Val - 99.0 ) < 1e-6 &&
			   idMath::Fabs( st.maxVal - 100.0 ) < 1e-6, "percentiles on 0..100 reversed" );

		idList<uint64> single;
		single.Append( 42 );
		const timingStats_t st1 = ComputeTimingStats( single, 0.001 );
		Check( idMath::Fabs( st1.minVal - 0.042 ) < 1e-6 && idMath::Fabs( st1.p99Val - 0.042 ) < 1e-6, "percentiles on single sample" );

		const float wrapDrift = MaxAngleDriftDeg( idAngles( 0.0f, 179.9f, 0.0f ), idAngles( 0.0f, -179.9f, 0.0f ) );
		Check( idMath::Fabs( wrapDrift - 0.2f ) < 1e-3f, "angle drift handles -180/+180 wraparound" );
	}

	// 5. Invalid-file rejection
	{
		inputRecordData_t bad;
		idStr err;
		Check( !ParseRecordText( "", 0, bad, err ), "reject empty file" );
		const char* badVer = "V 2\nH map game/mars_city1\nH start_mode map\nT 0 1 0 0 0 0 0 00 0 0 0 0 0 16\n";
		Check( !ParseRecordText( badVer, idStr::Length( badVer ), bad, err ), "reject unsupported version V 2" );
		const char* noVer = "H map game/mars_city1\nH start_mode map\nT 0 1 0 0 0 0 0 00 0 0 0 0 0 16\n";
		Check( !ParseRecordText( noVer, idStr::Length( noVer ), bad, err ), "reject missing V 1" );
		const char* noMap = "V 1\nH start_mode map\nT 0 1 0 0 0 0 0 00 0 0 0 0 0 16\n";
		Check( !ParseRecordText( noMap, idStr::Length( noMap ), bad, err ), "reject missing map header" );
		const char* badMode = "V 1\nH map game/mars_city1\nH start_mode bogus\nT 0 1 0 0 0 0 0 00 0 0 0 0 0 16\n";
		Check( !ParseRecordText( badMode, idStr::Length( badMode ), bad, err ), "reject invalid start_mode" );
		const char* noSlot = "V 1\nH map game/mars_city1\nH start_mode save\nH save_slot none\nT 0 1 0 0 0 0 0 00 0 0 0 0 0 16\n";
		Check( !ParseRecordText( noSlot, idStr::Length( noSlot ), bad, err ), "reject start_mode save with save_slot none" );
		const char* noTics = "V 1\nH map game/mars_city1\nH start_mode map\n";
		Check( !ParseRecordText( noTics, idStr::Length( noTics ), bad, err ), "reject empty tic stream" );
		const char* badTic = "V 1\nH map game/mars_city1\nH start_mode map\nT 0 1 0 0 0\n";
		Check( !ParseRecordText( badTic, idStr::Length( badTic ), bad, err ), "reject malformed T line" );
		const char* gapTic = "V 1\nH map game/mars_city1\nH start_mode map\nT 1 1 0 0 0 0 0 00 0 0 0 0 0 16\n";
		Check( !ParseRecordText( gapTic, idStr::Length( gapTic ), bad, err ), "reject non-contiguous T relTic" );
		const char* badEnd = "V 1\nH map game/mars_city1\nH start_mode map\nT 0 1 0 0 0 0 0 00 0 0 0 0 0 16\nE broken\n";
		Check( !ParseRecordText( badEnd, idStr::Length( badEnd ), bad, err ), "reject malformed E trailer" );
		const char* unknownTag = "V 1\nH map game/mars_city1\nH start_mode map\nX 1 2 3\nT 0 1 0 0 0 0 0 00 0 0 0 0 0 16\n";
		Check( !ParseRecordText( unknownTag, idStr::Length( unknownTag ), bad, err ), "reject unknown tag" );
	}

	if( failed == 0 )
	{
		common->Printf( "inputSelfTest: PASS (%d/%d checks)\n", passed, passed + failed );
	}
	else
	{
		common->Printf( "inputSelfTest: FAIL (%d passed, %d failed)\n", passed, failed );
	}
}
