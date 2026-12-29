/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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
#if defined( __linux__ )
#include <unistd.h>
#endif

#include "Common_local.h"
#include "../sys/sys_lobby_backend.h"
#include "Prefetch.h"
#include "../renderer/Image.h"
#include <atomic>
#include <time.h>
#if defined( USE_SOUND_MIXER )
#include "../tools/imgui/soundeditor/SoundEditor.h"	//puncho - DLE2g (R-DLE-4): the held save and its replay
#endif


#define LAUNCH_TITLE_DOOM_EXECUTABLE		"doom1.exe"
#define LAUNCH_TITLE_DOOM2_EXECUTABLE		"doom2.exe"


idCVar com_loadTimeline( "com_loadTimeline", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_NOCHEAT, "print the 29 map transition phases" );	//puncho - SB3: ACOUSTICS is the 29th
idCVar com_loadTimelineLog( "com_loadTimelineLog", "", CVAR_SYSTEM | CVAR_NOCHEAT, "append load phases to loadtimeline/<plain name>.csv" );
struct loadTimelineRow_t
{
	uint64 us;
	uint64 readBytes;
	int64 imageBytes, vertexBytes, indexBytes;
};
static loadTimelineRow_t loadRows[LOAD_PHASE_COUNT];
static int loadCurrentPhase = -1;
static int loadIndex;
idCVar com_transitionTimelineLog( "com_transitionTimelineLog", "", CVAR_SYSTEM | CVAR_NOCHEAT, "write transition ready rows to loadtimeline/<plain name>.csv" );
static uint64 transitionMetrics[TRANSITION_METRIC_COUNT];
static uint64 transitionTimelineStart, transitionTimelineDraw;
static bool transitionTimelineArmed;
static char transitionTimelineKind[16];
static char transitionTimelineFrom[MAX_OSPATH];
static int transitionTimelineWipeMs;
static uint64 transitionTimelineNetUs;

static uint64 loadPhaseStart;
static unsigned int loadReadStart;
static renderMapStats_t loadResourceStart;
static char loadPreviousMap[MAX_OSPATH];
static bool loadWasSavegame;
static const char* loadPhaseNames[LOAD_PHASE_COUNT] = {
	"MOVE", "BEGIN", "UNLOAD", "PURGE", "LOADGUI", "PRELOAD", "RENDER_WORLD", "MAP_PARSE", "CM", "GAME_INIT", "PVS", "AAS", "MEDIA", "SCRIPT", "SPAWN", "POST_SPAWN", "RESTORE", "SESSION", "FIRST_FRAME", "END_RENDER", "END_SOUND", "END_DECL", "END_UI", "END_FS", "SETTLE", "AUTOSAVE", "INTERACTIONS", "FINISH", "ACOUSTICS"	//puncho - SB3 (R-SB3-20)
};
//puncho - P2b.0.4b: images load on the main and on the game thread, so a span adds atomically, 64 bits as
// Image_load.cpp's imageLoadBytes does; one row per cache line, so two threads adding to two spans share none
struct alignas( 64 ) loadSpanRow_t
{
	std::atomic<uint64> us, calls, maxStepUs, readBytes, readUs, imageBytes, pacifierUs;
};
static loadSpanRow_t loadSpanRows[LOAD_SPAN_COUNT];
static char loadSpanNames[LOAD_SPAN_COUNT][32];
extern thread_local uint64 loadPacifierUs;	// framework/File.cpp, beside the read twins the spans snapshot with it
static const char* loadSpanDefaultNames[LOAD_SPAN_COUNT] =
{
	"RW_PROC", "LIGHTGRID_FILE", "LIGHTGRID_IMAGES", "PROBE_DEFS", "IMG_GRID", "IMG_PROBE", "IMG_GEN", "IMG_MAT", "MDL_LOAD", "AAS_0", "AAS_1", "AAS_2", "AAS_3", "AAS_4", "AAS_5", "AAS_6", "AAS_7", "REC_MAPCRC", "REC_ENTCRC", "FREE_RW", "FREE_IMG", "FREE_STATIC", "FREE_CM", "FREE_AAS", "FREE_ENTS", "ENTITY_TABLE"
};

void idCommonLocal::LoadSpanAdd( loadSpan_t span, uint64 us, int64 readBytes, int64 readUs, int64 imageBytes, int64 pacifierUs )
{
	if( span < 0 || span >= LOAD_SPAN_COUNT )
	{
		return;
	}
	loadSpanRow_t& row = loadSpanRows[span];
	row.us.fetch_add( us, std::memory_order_relaxed );
	row.calls.fetch_add( 1, std::memory_order_relaxed );
	// the hitch a call would be at runtime, without the loading screen's frames
	const uint64 stepUs = us - ( uint64 )pacifierUs;
	uint64 maxStepUs = row.maxStepUs.load( std::memory_order_relaxed );
	// reloads maxStepUs on failure; ends once the row holds a value >= stepUs
	while( stepUs > maxStepUs && !row.maxStepUs.compare_exchange_weak( maxStepUs, stepUs, std::memory_order_relaxed ) )
	{
	}
	row.readBytes.fetch_add( ( uint64 )readBytes, std::memory_order_relaxed );
	row.readUs.fetch_add( ( uint64 )readUs, std::memory_order_relaxed );
	row.imageBytes.fetch_add( ( uint64 )imageBytes, std::memory_order_relaxed );
	row.pacifierUs.fetch_add( ( uint64 )pacifierUs, std::memory_order_relaxed );
}

void idCommonLocal::LoadSpanName( loadSpan_t span, const char* name )
{
	if( span < 0 || span >= LOAD_SPAN_COUNT )
	{
		return;
	}
	idStr::Copynz( loadSpanNames[span], name, sizeof( loadSpanNames[span] ) );
}

void idCommonLocal::LoadPhase( loadPhase_t phase )
{
	if( !com_loadTimeline.GetBool() && !com_loadTimelineLog.GetString()[0] && !com_transitionTimelineLog.GetString()[0] )
	{
		loadCurrentPhase = -1;
		if( loadSpanTiming.load( std::memory_order_relaxed ) )
		{
			loadSpanTiming.store( false, std::memory_order_relaxed );
		}
		return;
	}
	if( phase == LOAD_MOVE || ( phase == LOAD_BEGIN && loadCurrentPhase != LOAD_MOVE ) )
	{
		memset( loadRows, 0, sizeof( loadRows ) );
		loadCurrentPhase = -1;
		for( int i = 0; i < LOAD_SPAN_COUNT; i++ )
		{
			loadSpanRow_t& row = loadSpanRows[i];
			row.us.store( 0, std::memory_order_relaxed );
			row.calls.store( 0, std::memory_order_relaxed );
			row.maxStepUs.store( 0, std::memory_order_relaxed );
			row.readBytes.store( 0, std::memory_order_relaxed );
			row.readUs.store( 0, std::memory_order_relaxed );
			row.imageBytes.store( 0, std::memory_order_relaxed );
			row.pacifierUs.store( 0, std::memory_order_relaxed );
		}
		memset( loadSpanNames, 0, sizeof( loadSpanNames ) );
	}
	const uint64 now = Sys_Microseconds();
	const unsigned int reads = fileSystem->GetReadBytes();
	renderMapStats_t resources = {};
	renderSystem->GetMapStats( resources );
	if( loadCurrentPhase >= 0 )
	{
		loadTimelineRow_t& row = loadRows[loadCurrentPhase];
		row.us += now - loadPhaseStart;
		row.readBytes += ( unsigned int )( reads - loadReadStart );
		row.imageBytes += ( int64 )resources.imageBytes - ( int64 )loadResourceStart.imageBytes;
		row.vertexBytes += ( int64 )resources.staticVertexBytes - ( int64 )loadResourceStart.staticVertexBytes;
		row.indexBytes += ( int64 )resources.staticIndexBytes - ( int64 )loadResourceStart.staticIndexBytes;
	}
	if( phase == LOAD_BEGIN )
	{
		loadIndex++;
		idStr::Copynz( loadPreviousMap, currentMapName.c_str(), sizeof( loadPreviousMap ) );
		loadWasSavegame = mapSpawnData.savegameFile != NULL;
	}
	loadCurrentPhase = phase == LOAD_PHASE_COUNT ? -1 : phase;
	loadSpanTiming.store( loadCurrentPhase >= 0, std::memory_order_relaxed );	// spans and their clocks run from the first phase to FINISH's end
	loadPhaseStart = now;
	loadReadStart = reads;
	loadResourceStart = resources;
}

void idCommonLocal::FinishLoadTimeline()
{
	if( loadCurrentPhase < 0 )
	{
		return;
	}
	LoadPhase( LOAD_PHASE_COUNT );
	idFile* csv = NULL;
	const char* name = com_loadTimelineLog.GetString();
	if( name[0] )
	{
		if( !ValidDiagnosticName( name ) )
		{
			Warning( "com_loadTimelineLog requires a plain name" );
			com_loadTimelineLog.SetString( "" );
		}
		else
		{
			char path[160];
			idStr::snPrintf( path, sizeof( path ), "loadtimeline/%s.csv", name );
			csv = fileSystem->OpenFileAppend( path, true, "fs_savepath" );
			if( csv != NULL && csv->Length() == 0 )
			{
				csv->Printf( "loadIndex,map,previousMap,savegame,phase,name,us,readBytes,imageBytes,vertexBytes,indexBytes\n" );
			}
		}
	}
	uint64 total = 0;
	for( int i = 0; i < LOAD_PHASE_COUNT; i++ )
	{
		const loadTimelineRow_t& row = loadRows[i];
		if( i != LOAD_MOVE )
		{
			total += row.us;
		}
		if( com_loadTimeline.GetBool() )
		{
			Printf( "LOAD %02d %-14s %llu us read %llu image %lld vertex %lld index %lld\n", i, loadPhaseNames[i], ( unsigned long long )row.us, ( unsigned long long )row.readBytes, ( long long )row.imageBytes, ( long long )row.vertexBytes, ( long long )row.indexBytes );
		}
		if( csv != NULL )
		{
			csv->Printf( "%d,%s,%s,%d,%d,%s,%llu,%llu,%lld,%lld,%lld\n", loadIndex, currentMapName.c_str(), loadPreviousMap, loadWasSavegame ? 1 : 0, i, loadPhaseNames[i], ( unsigned long long )row.us, ( unsigned long long )row.readBytes, ( long long )row.imageBytes, ( long long )row.vertexBytes, ( long long )row.indexBytes );
		}
	}
	// the spans go to their own file after the phase rows, so P2.0.6's file keeps its layout. REC_MAPCRC and REC_ENTCRC
	// hold the console path only (P2b.0.1g): a game-driven transition commits in the leaving tic, before LOAD_MOVE, with
	// the switch off, and a console load's rows hold the leaving map's commit under the arriving map's name; the record
	// commit line carries both paths' CRC costs under com_gateLines
	idFile* spans = NULL;
	if( csv != NULL )
	{
		fileSystem->CloseFile( csv );
		char spansPath[160];
		idStr::snPrintf( spansPath, sizeof( spansPath ), "loadtimeline/%s_spans.csv", name );
		spans = fileSystem->OpenFileAppend( spansPath, true, "fs_savepath" );
		if( spans != NULL && spans->Length() == 0 )
		{
			spans->Printf( "loadIndex,map,span,name,us,calls,maxStepUs,readBytes,readUs,imageBytes,cpuUs,pacifierUs\n" );
		}
	}
	if( com_loadTimeline.GetBool() )
	{
		Printf( "LOAD total %llu us (BEGIN..FINISH)\n", ( unsigned long long )total );
	}
	for( int i = 0; i < LOAD_SPAN_COUNT; i++ )
	{
		const loadSpanRow_t& row = loadSpanRows[i];
		const unsigned long long us = row.us.load( std::memory_order_relaxed );
		const unsigned long long calls = row.calls.load( std::memory_order_relaxed );
		const unsigned long long maxStepUs = row.maxStepUs.load( std::memory_order_relaxed );
		const unsigned long long readBytes = row.readBytes.load( std::memory_order_relaxed );
		const unsigned long long readUs = row.readUs.load( std::memory_order_relaxed );
		const unsigned long long imageBytes = row.imageBytes.load( std::memory_order_relaxed );
		const unsigned long long pacifierUs = row.pacifierUs.load( std::memory_order_relaxed );
		const long long cpuUs = ( long long )us - ( long long )readUs - ( long long )pacifierUs;
		const char* spanName = loadSpanNames[i][0] ? loadSpanNames[i] : loadSpanDefaultNames[i];
		if( com_loadTimeline.GetBool() && calls > 0 )
		{
			Printf( "SPAN %02d %-18s %llu us calls %llu maxStep %llu read %llu readUs %llu image %llu cpu %lld pacifier %llu\n", i, spanName, us, calls, maxStepUs, readBytes, readUs, imageBytes, cpuUs, pacifierUs );
		}
		if( spans != NULL )
		{
			spans->Printf( "%d,%s,%d,%s,%llu,%llu,%llu,%llu,%llu,%llu,%lld,%llu\n", loadIndex, currentMapName.c_str(), i, spanName, us, calls, maxStepUs, readBytes, readUs, imageBytes, cpuUs, pacifierUs );
		}
	}
	if( spans != NULL )
	{
		fileSystem->CloseFile( spans );
	}
}

idCVar com_levelKeep( "com_levelKeep", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "game-driven asset grace in map loads (0 = legacy purge)", 0, 1000 );
idCVar com_levelKeepMB( "com_levelKeepMB", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "retained asset cap; over budget sweeps unreferenced assets once with one-load grace", 0, 16384 );
idCVar com_levelKeepAll( "com_levelKeepAll", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_BOOL, "test asset grace on console loads too" );
idCVar com_levelKeepReload( "com_levelKeepReload", "1", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_BOOL, "a save of the map that is loaded now ( a death, a quickload ) keeps the map's images, models and sounds in memory and loads only what is missing; 0 frees and reads them all again, as the console's map command always does" );
struct levelCacheStats_t
{
	int loaded, kept, purged, pinned;
	int64 bytes;
};
static levelCacheStats_t levelCacheStats[4];
static const char* levelCacheNames[4] = { "images", "models", "sounds", "guis" };

void idCommonLocal::ReportLevelCache( int manager, int loaded, int kept, int purged, int pinned, int64 bytes )
{
	assert( manager >= 0 && manager < 4 );
	levelCacheStats_t& s = levelCacheStats[manager];
	if( loaded >= 0 )
	{
		s.loaded = loaded;
	}
	s.kept = kept;
	s.purged = loaded < 0 ? s.purged + purged : purged;
	s.pinned = pinned;
	s.bytes = bytes;
	Printf( "LEVELCACHE %s loaded=%d resident=%d purged=%d pinned=%d bytes=%lld\n", levelCacheNames[manager], s.loaded, kept, s.purged, pinned, ( long long )bytes );
}

CONSOLE_COMMAND( listLevelCache, "show the last completed load's asset inventory", NULL )
{
	for( int i = 0; i < 4; i++ )
	{
		const levelCacheStats_t& s = levelCacheStats[i];
		common->Printf( "LEVELCACHE %s loaded=%d resident=%d purged=%d pinned=%d bytes=%lld\n", levelCacheNames[i], s.loaded, s.kept, s.purged, s.pinned, ( long long )s.bytes );
	}
}

static const int MAX_LEVEL_PINS = 4;
static idPreloadManifest levelPins[MAX_LEVEL_PINS];
static bool levelPinActive[MAX_LEVEL_PINS];
//puncho - transitions (stage 3 review): each pin's entries hashed by name (case-insensitive), built when the pin is set;
// IsLevelAssetPinned runs for every loaded image, model and sample at every load and scanned every entry with Icmp
static idHashIndex levelPinHash[MAX_LEVEL_PINS];

void idCommon::PreloadManifestName( const char* map, idStr& result )
{
	idStr base;
	idStr( map ).ExtractFileBase( base );
	result = "maps/";
	result += base;
	result += ".preload";
}

void idCommonLocal::PrefetchMap( const char* name )
{
	Prefetch_Queue( name );
}

int idCommonLocal::LevelKeepGrace() const
{
	if( reloadKeepsMedia )
	{
		// one load's grace: what this load does not reference is freed at its end, as a legacy load frees it at its start
		return Max( 1, com_levelKeep.GetInteger() );
	}
	return ( IsGameDrivenLoad() || com_levelKeepAll.GetBool() ) ? com_levelKeep.GetInteger() : 0;
}

int idCommonLocal::GetLevelKeep() const
{
	return com_levelKeep.GetInteger();
}

bool idCommonLocal::IsLevelAssetPinned( int type, const char* name, int filter, int repeat, int usage, int cubeMap ) const
{
	if( LevelKeepGrace() == 0 )
	{
		return false;
	}
	const int key = idStr::IHash( name );
	for( int i = 0; i < MAX_LEVEL_PINS; i++ )
	{
		if( !levelPinActive[i] )
		{
			continue;
		}
		for( int j = levelPinHash[i].First( key ); j != -1; j = levelPinHash[i].Next( j ) )
		{
			const preloadEntry_s& p = levelPins[i].GetPreloadByIndex( j );
			if( p.resType == type && p.resourceName.Icmp( name ) == 0 &&
				( type != PRELOAD_IMAGE || ( p.imgData.filter == filter && p.imgData.repeat == repeat && p.imgData.usage == usage && p.imgData.cubeMap == cubeMap ) ) )
			{
				return true;
			}
		}
	}
	return false;
}

CONSOLE_COMMAND( pinMap, "pin resident assets in a map preload manifest (four slots)", idCmdSystem::ArgCompletion_MapName )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "usage: pinMap <map>\n" );
		return;
	}
	idStr name;
	idCommon::PreloadManifestName( args.Argv( 1 ), name );
	int slot = -1;
	for( int i = 0; i < MAX_LEVEL_PINS; i++ )
	{
		if( levelPinActive[i] && name.Icmp( levelPins[i].GetManifestName() ) == 0 )
		{
			return;
		}
		if( !levelPinActive[i] && slot == -1 )
		{
			slot = i;
		}
	}
	if( slot == -1 )
	{
		common->Warning( "pinMap: all %d slots occupied", MAX_LEVEL_PINS );
		return;
	}
	levelPinActive[slot] = levelPins[slot].LoadManifest( name );
	levelPinHash[slot].Clear();
	for( int i = 0; levelPinActive[slot] && i < levelPins[slot].NumResources(); i++ )
	{
		levelPinHash[slot].Add( idStr::IHash( levelPins[slot].GetResourceNameByIndex( i ) ), i );
	}
	common->Printf( "PIN %s %s\n", name.c_str(), levelPinActive[slot] ? "active (resident assets only)" : "missing; nothing pinned" );
}

CONSOLE_COMMAND( unpinMap, "remove a map's asset pin", idCmdSystem::ArgCompletion_MapName )
{
	idStr name;
	idCommon::PreloadManifestName( args.Argv( 1 ), name );
	for( int i = 0; i < MAX_LEVEL_PINS; i++ )
	{
		if( levelPinActive[i] && name.Icmp( levelPins[i].GetManifestName() ) == 0 )
		{
			levelPinActive[i] = false;
			common->Printf( "PIN %s removed\n", name.c_str() );
		}
	}
}

CONSOLE_COMMAND( listPins, "list resident-only map asset pins", NULL )
{
	for( int i = 0; i < MAX_LEVEL_PINS; i++ )
	{
		if( levelPinActive[i] )
		{
			common->Printf( "PIN %d %s %d entries\n", i, levelPins[i].GetManifestName(), levelPins[i].NumResources() );
		}
	}
}

idCVar net_coopTransitions( "net_coopTransitions", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_BOOL, "keep the whole connected party across game-driven transitions" );
idCVar net_transitionAckMs( "net_transitionAckMs", "3000", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "transition reliable drain timeout", 1, 60000 );
idCVar net_transitionWaitMs( "net_transitionWaitMs", "10000", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "client transition session wait timeout", 1, 60000 );
idCVar net_transitionArriveMs( "net_transitionArriveMs", "15000", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "transition first snapshot timeout", 1, 60000 );
//puncho - transitions (stage 3 review): test scaffolding, so not in a retail build
#if !defined( ID_RETAIL )
idCVar com_testLoadDelayMs( "com_testLoadDelayMs", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "test-only client load delay", 0, 60000 );
#endif

static int transitionSoundRenderTime = 0;
static int transitionSoundRenderGap = 0;

//puncho - transitions (stage 3 review): P2.3.6a's acceptance requires today's values (-1, -1, 0), bit-identical, so
// target_endlevel keeps the stock com_wipeSeconds fade and the loading GUI from the start; CD26's 1000/50 are opt-in
idCVar com_transitionWipeMs( "com_transitionWipeMs", "-1", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "game-driven total presentation budget; -1 uses legacy held wipes", -1, 10000 );
idCVar com_transitionOverlayMs( "com_transitionOverlayMs", "-1", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "game-driven loading overlay delay after fade; -1 draws immediately", -1, 10000 );
idCVar com_transitionKeepInput( "com_transitionKeepInput", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_BOOL, "preserve held buttons and toggles across game-driven changes" );
idCVar com_transitionStrip( "com_transitionStrip", "0", CVAR_NOCHEAT | CVAR_SYSTEM | CVAR_INTEGER, "game-driven load bits: 1 skip settle, 2 slice interactions, 4 skip synchronous autosave (checkpoint requires MP-D0)", 0, 7 );

idCVar com_wipeSeconds( "com_wipeSeconds", "1", CVAR_SYSTEM, "" );
idCVar com_disableAutoSaves( "com_disableAutoSaves", "0", CVAR_SYSTEM | CVAR_BOOL, "" );
idCVar com_disableAllSaves( "com_disableAllSaves", "0", CVAR_SYSTEM | CVAR_BOOL, "" );


extern idCVar sys_lang;
extern idCVar com_gateLines;

extern idCVar g_demoMode;

// This is for the dirty hack to get a dialog to show up before we capture the screen for autorender.
const int NumScreenUpdatesToShowDialog = 25;
// a save in play stood still for all 25 ( 0.4 s at 60 Hz ) before it wrote a byte; the background swaps that follow draw the icon
idCVar com_saveScreenUpdates( "com_saveScreenUpdates", "2", CVAR_SYSTEM | CVAR_INTEGER, "frames drawn before a save in play is written, for the saving indicator to come up; 25 is the stock value", 1, 60 );



/*
================
idCommonLocal::StartWipe

Draws and captures the current state, then starts a wipe with that image
================
*/
void idCommonLocal::StartWipe( const char* _wipeMaterial, bool hold )
{
	console->Close();

	//puncho - E-R43-18 (2R R4.3 follow-up): a frame still waiting for the back end is drawn first (BeginCoopTransition calls
	// this before the main loop's swap), so that this view goes into empty frame memory
	DrawPendingFrame();

	Draw();

	renderSystem->CaptureRenderToImage( "_currentRender" );

	//puncho - E-R43-18 (Opus reviewer A of the follow-up): and this view and its capture are drawn at once. The other co-op
	// wipes (NotifyMapTransition, PumpMapTransition) run after the main loop's swap, and the game thread's next view would
	// otherwise go into the same frame memory; the map change's own wipe gains one present of the same picture
	DrawPendingFrame();

	wipeMaterial = declManager->FindMaterial( _wipeMaterial, false );

	wipeStartTime = Sys_Milliseconds();
	int duration = SEC2MS( com_wipeSeconds.GetFloat() );
	if( IsGameDrivenLoad() && com_transitionWipeMs.GetInteger() >= 0 )
	{
		// Reserve one 60 Hz frame for the first visible draw after the fade expires.
		// Loading consumes the same budget; never add a held second before IO.
		duration = hold ? 0 : Max( 0, com_transitionWipeMs.GetInteger() - 17 - ( wipeStartTime - transitionLoadStartTime ) );
	}
	transitionTimelineWipeMs += duration;
	wipeStopTime = wipeStartTime + duration;
	wipeHold = hold;
}

/*
================
idCommonLocal::CompleteWipe
================
*/
void idCommonLocal::CompleteWipe()
{
	while( Sys_Milliseconds() < wipeStopTime )
	{
		BusyWait();
		Sys_Sleep( 10 );
	}

	// ensure it is completely faded out
	wipeStopTime = Sys_Milliseconds();
	BusyWait();
}

/*
================
idCommonLocal::ClearWipe
================
*/
void idCommonLocal::ClearWipe()
{
	wipeHold = false;
	wipeStopTime = 0;
	wipeStartTime = 0;
	wipeForced = false;
}

/*
===============
idCommonLocal::StartNewGame
===============
*/
void idCommonLocal::StartNewGame( const char* mapName, bool devmap, int gameMode )
{
	gameThread.WaitForThread();
	gameThread.ClearSessionCommand();
	game->ClearMapTransition();
	session->GetActingGameStateLobbyBase().CancelTransitionHold();
	BeginTransitionTimeline( "newgame" );
	mapSpawnData.gameDriven = false;
	loadTransition = 0;
	transitionSequence = transitionLastAccepted = 0;
	if( session->GetSignInManager().GetMasterLocalUser() == NULL )
	{
		// For development make sure a controller is registered
		// Can't just register the local user because it will be removed because of it's persistent state
		session->GetSignInManager().SetDesiredLocalUsers( 1, 1 );
		session->GetSignInManager().Pump();
	}

	idStr mapNameClean = mapName;
	mapNameClean.StripFileExtension();
	mapNameClean.BackSlashesToSlashes();

	idMatchParameters matchParameters;
	matchParameters.mapName = mapNameClean;
	if( gameMode == GAME_MODE_SINGLEPLAYER )
	{
		matchParameters.numSlots = 1;
		matchParameters.gameMode = GAME_MODE_SINGLEPLAYER;
		matchParameters.gameMap = GAME_MAP_SINGLEPLAYER;
	}
	else
	{
		matchParameters.gameMap = mpGameMaps.Num();	// If this map isn't found in mpGameMaps, then set it to some undefined value (this happens when, for example, we load a box map with netmap)
		matchParameters.gameMode = gameMode;
		matchParameters.matchFlags = DefaultPartyFlags;
		for( int i = 0; i < mpGameMaps.Num(); i++ )
		{
			if( idStr::Icmp( mpGameMaps[i].mapFile, mapNameClean ) == 0 )
			{
				matchParameters.gameMap = i;
				break;
			}
		}
		matchParameters.numSlots = session->GetTitleStorageInt( "MAX_PLAYERS_ALLOWED", 4 );
	}

	cvarSystem->MoveCVarsToDict( CVAR_SERVERINFO, matchParameters.serverInfo );
	if( devmap )
	{
		matchParameters.serverInfo.Set( "devmap", "1" );
	}
	else
	{
		matchParameters.serverInfo.Delete( "devmap" );
	}

	session->QuitMatchToTitle();
	if( WaitForSessionState( idSession::IDLE ) )
	{
		session->CreatePartyLobby( matchParameters );
		if( WaitForSessionState( idSession::PARTY_LOBBY ) )
		{
			session->CreateMatch( matchParameters );
			if( WaitForSessionState( idSession::GAME_LOBBY ) )
			{
				cvarSystem->SetCVarBool( "developer", devmap );
				if( !PrepareMatchGameData( matchParameters ) )
				{
					return;
				}
				session->UpdateMatchParms( matchParameters );
				session->StartMatch();
			}
		}
	}
}

/*
===============
idCommonLocal::MoveToNewMap
Single player transition from one map to another
===============
*/
void idCommonLocal::MoveToNewMap( const char* mapName, bool devmap )
{
	mapSpawnData.gameDriven = !devmap;
	LoadPhase( LOAD_MOVE );
	mapSpawnData.worldTimeBase = devmap ? 0 : game->GetWorldTime();
	idMatchParameters matchParameters;
	matchParameters.numSlots = 1;
	matchParameters.gameMode = GAME_MODE_SINGLEPLAYER;
	matchParameters.gameMap = GAME_MAP_SINGLEPLAYER;
	matchParameters.mapName = mapName;
	cvarSystem->MoveCVarsToDict( CVAR_SERVERINFO, matchParameters.serverInfo );
	if( devmap )
	{
		matchParameters.serverInfo.Set( "devmap", "1" );
		mapSpawnData.persistentPlayerInfo.Clear();
	}
	else
	{
		matchParameters.serverInfo.Delete( "devmap" );
		mapSpawnData.persistentPlayerInfo = game->GetPersistentPlayerInfo( 0 );
	}
	session->QuitMatchToTitle();
	bool started = false;	// P2b.0.4b: a refused session step ends the timeline LOAD_MOVE opened
	if( WaitForSessionState( idSession::IDLE ) )
	{
		session->CreatePartyLobby( matchParameters );
		if( WaitForSessionState( idSession::PARTY_LOBBY ) )
		{
			session->CreateMatch( matchParameters );
			if( WaitForSessionState( idSession::GAME_LOBBY ) )
			{
				if( !PrepareMatchGameData( matchParameters ) )
				{
					//puncho - transitions (stage 3 review): the committed crossing is refused here too; release it
					game->ClearMapTransition();
					LoadPhase( LOAD_PHASE_COUNT );	// P2b.0.4b: ends the timeline unwritten, the span switch with it
					return;
				}
				session->UpdateMatchParms( matchParameters );
				session->StartMatch();
				started = true;
			}
		}
	}
	if( !started )
	{
		LoadPhase( LOAD_PHASE_COUNT );
	}
}

/*
===============
idCommonLocal::UnloadMap

Performs cleanup that needs to happen between maps, or when a
game is exited.
Exits with mapSpawned = false
===============
*/
void idCommonLocal::UnloadMap()
{
	DrainPendingSave();

	// InputReplay: finalize active recording or abort active replay while player pose is still valid
	InputReplay_OnMapUnload();

	// EA-14: MapShutdown's close makes no ImGui call, so a button held across the unload must not
	// leave ImGui's mouse latches set (returns at once when ImGui is not initialised). D48: an
	// unload never writes the light editor's lights
	ImGuiHook::ResetInputLatches();

	// end the current map in the game
	if( game )
	{
		game->MapShutdown();
	}

	//puncho start - MP-A4 (plans/phase1/00-PLAN.md K26, K28): an error calls Stop, and so this, before its
	// exception unwinds the open scratch scopes, so the arena is only checked when no error is in progress
	if( mapSpawned )
	{
		if( com_errorEntered == ERP_NONE )
		{
			gameScratchStack.CheckClosed( "map unload" );
		}
		gameScratchStack.EndMap();
	}
	//puncho end

	mapSpawned = false;
}

/*
===============
idCommonLocal::LoadLoadingGui
===============
*/
void idCommonLocal::LoadLoadingGui( const char* mapName, bool& hellMap )
{
	defaultLoadscreen = false;
	loadGUI = new idSWF( "loading/default", NULL );

	if( g_demoMode.GetBool() )
	{
		hellMap = false;
		if( loadGUI != NULL )
		{
			const idMaterial* defaultMat = declManager->FindMaterial( "guis/assets/loadscreens/default" );
			renderSystem->LoadLevelImages();

			loadGUI->Activate( true );
			idSWFSpriteInstance* bgImg = loadGUI->GetRootObject().GetSprite( "bgImage" );
			if( bgImg != NULL )
			{
				bgImg->SetMaterial( defaultMat );
			}
		}
		defaultLoadscreen = true;
		return;
	}

	// load / program a gui to stay up on the screen while loading
	idStrStatic< MAX_OSPATH > stripped = mapName;
	stripped.StripFileExtension();
	stripped.StripPath();

	// use default load screen for demo
	idStrStatic< MAX_OSPATH > matName = "guis/assets/loadscreens/";
	matName.Append( stripped );
	const idMaterial* mat = declManager->FindMaterial( matName );

	renderSystem->LoadLevelImages();

	if( mat->GetImageWidth() < 32 )
	{
		mat = declManager->FindMaterial( "guis/assets/loadscreens/default" );
		renderSystem->LoadLevelImages();
	}

	loadTipList.SetNum( loadTipList.Max() );
	for( int i = 0; i < loadTipList.Max(); ++i )
	{
		loadTipList[i] = i;
	}

	if( loadGUI != NULL )
	{
		loadGUI->Activate( true );
		nextLoadTip = Sys_Milliseconds() + LOAD_TIP_CHANGE_INTERVAL;

		idSWFSpriteInstance* bgImg = loadGUI->GetRootObject().GetSprite( "bgImage" );
		if( bgImg != NULL )
		{
			bgImg->SetMaterial( mat );
		}

		idSWFSpriteInstance* overlay = loadGUI->GetRootObject().GetSprite( "overlay" );

		const idDeclEntityDef* mapDef = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_MAPDEF, mapName, false ) );
		if( mapDef != NULL )
		{
			isHellMap = mapDef->dict.GetBool( "hellMap", false );

			if( isHellMap && overlay != NULL )
			{
				overlay->SetVisible( false );
			}

			idStr desc;
			idStr subTitle;
			idStr displayName;
			idSWFTextInstance* txtVal = NULL;

			txtVal = loadGUI->GetRootObject().GetNestedText( "txtRegLoad" );
			displayName = idLocalization::GetString( mapDef->dict.GetString( "name", mapName ) );

			if( txtVal != NULL )
			{
				txtVal->SetText( "#str_00408" );
				txtVal->SetStrokeInfo( true, 2.0f, 1.0f );
			}

			const idMatchParameters& matchParameters = session->GetActingGameStateLobbyBase().GetMatchParms();

			if( matchParameters.gameMode == GAME_MODE_SINGLEPLAYER )
			{
				desc = idLocalization::GetString( mapDef->dict.GetString( "desc", "" ) );
				subTitle = idLocalization::GetString( mapDef->dict.GetString( "subTitle", "" ) );
			}
			else
			{
				const idStrList& modes = common->GetModeDisplayList();
				subTitle = modes[ idMath::ClampInt( 0, modes.Num() - 1, matchParameters.gameMode ) ];

				const char* modeDescs[] = { "#str_swf_deathmatch_desc", "#str_swf_tourney_desc", "#str_swf_team_deathmatch_desc", "#str_swf_lastman_desc", "#str_swf_ctf_desc" };
				desc = idLocalization::GetString( modeDescs[matchParameters.gameMode] );
			}

			if( !isHellMap )
			{
				txtVal = loadGUI->GetRootObject().GetNestedText( "txtName" );
			}
			else
			{
				txtVal = loadGUI->GetRootObject().GetNestedText( "txtHellName" );
			}
			if( txtVal != NULL )
			{
				txtVal->SetText( displayName );
				txtVal->SetStrokeInfo( true, 2.0f, 1.0f );
			}

			txtVal = loadGUI->GetRootObject().GetNestedText( "txtSub" );
			if( txtVal != NULL && !isHellMap )
			{
				txtVal->SetText( subTitle );
				txtVal->SetStrokeInfo( true, 1.75f, 0.75f );
			}

			txtVal = loadGUI->GetRootObject().GetNestedText( "txtDesc" );
			if( txtVal != NULL )
			{
				if( isHellMap )
				{
					txtVal->SetText( va( "\n%s", desc.c_str() ) );
				}
				else
				{
					txtVal->SetText( desc );
				}
				txtVal->SetStrokeInfo( true, 1.75f, 0.75f );
			}
		}
	}
}

/*
===============
idCommonLocal::ExecuteMapChange

Performs the initialization of a game based on session match parameters, used for both single
player and multiplayer, but not for renderDemos, which don't create a game at all.
Exits with mapSpawned = true
===============
*/
void idCommonLocal::ExecuteMapChange()
{
	DrainPendingSave();

	if( transitionTimelineStart == 0 )
	{
		BeginTransitionTimeline( "newgame" );
	}
	if( session->GetState() != idSession::LOADING )
	{
		idLib::Warning( "Session state is not LOADING in ExecuteMapChange" );
		LoadPhase( LOAD_PHASE_COUNT );	// P2b.0.4b: ends the timeline unwritten, the span switch with it
		return;
	}

	// Clear all dialogs before beginning the load
	common->Dialog().ClearDialogs( true );

	// Remember the current load ID.
	// This is so we can tell if we had a new loadmap request from within an existing loadmap call
	const int cachedLoadingID = session->GetLoadingID();

	const idMatchParameters& matchParameters = session->GetActingGameStateLobbyBase().GetMatchParms();

	if( !matchParameters.gameDataValid )
	{
		Warning( "map load refused: invalid match game data" );
		LeaveGame();
		LoadPhase( LOAD_PHASE_COUNT );	// P2b.0.4b: ends the timeline unwritten, the span switch with it
		return;
	}

	if( matchParameters.numSlots <= 0 )
	{
		idLib::Warning( "numSlots <= 0 in ExecuteMapChange" );
		LoadPhase( LOAD_PHASE_COUNT );	// P2b.0.4b: ends the timeline unwritten, the span switch with it
		return;
	}

	//puncho - transitions (stage 3 review): after the refusals above, which return without the fileSystem->EndLevelLoad
	// that ends serving, so a refused load cannot leave the store serving and resident
	Prefetch_BeginLoad();

	insideExecuteMapChange = true;

	common->Printf( "--------- Execute Map Change ---------\n" );
	common->Printf( "Map: %s\n", matchParameters.mapName.c_str() );

	// ensure that r_znear is reset to the default value
	// this fixes issues with the projection matrix getting messed up when switching maps or loading a saved game
	// while an in-game cinematic is playing.
	cvarSystem->SetCVarFloat( "r_znear", 3.0f );

	// reset all cheat cvars for a multiplayer game
	if( IsMultiplayer() )
	{
		cvarSystem->ResetFlaggedVariables( CVAR_CHEAT );
	}

	int start = Sys_Milliseconds();
	LoadPhase( LOAD_BEGIN );

	for( int i = 0; i < MAX_INPUT_DEVICES; i++ )
	{
		Sys_SetRumble( i, 0, 0 );
	}

	// close console and remove any prints from the notify lines
	console->Close();

	// clear all menu sounds
	const bool carrySound = IsGameDrivenLoad() && cvarSystem->GetCVarBool( "s_transitionCarry" ) && com_levelKeep.GetInteger() >= 1;
	transitionSoundRenderTime = 0;
	transitionSoundRenderGap = 0;
	if( carrySound )
	{
		soundWorld->UnPause();
		soundSystem->SetPlayingSoundWorld( soundWorld );
		transitionSoundRenderTime = Sys_Milliseconds();
	}
	else
	{
		soundWorld->Pause();
		menuSoundWorld->ClearAllSoundEmitters();
		soundSystem->SetPlayingSoundWorld( menuSoundWorld );
	}
	soundSystem->Render();

	// extract the map name from serverinfo
	idStr nextMapName = matchParameters.mapName;
	nextMapName.StripFileExtension();
	// before the unload below: the media of the map that is loaded now are all in memory only while it is spawned
	reloadKeepsMedia = com_levelKeepReload.GetBool() && mapSpawned && mapSpawnData.savegameFile != NULL && currentMapName.Icmp( nextMapName ) == 0;
	currentMapName = matchParameters.mapName;
	currentMapName.StripFileExtension();

	idStrStatic< MAX_OSPATH > fullMapName = "maps/";
	fullMapName += currentMapName;
	fullMapName.SetFileExtension( "map" );

	if( mapSpawnData.savegameFile )
	{
		fileSystem->BeginLevelLoad( currentMapName, NULL, 0 );
	}
	else
	{
		fileSystem->BeginLevelLoad( currentMapName, saveFile.GetDataPtr(), saveFile.GetAllocated() );
	}

	// capture the current screen and start a wipe
	// immediately complete the wipe to fade out the level transition
	// run the wipe to completion
	StartWipe( "wipeMaterial", true );
	CompleteWipe();
	if( transitionLoadStartTime == 0 )
	{
		transitionLoadStartTime = Sys_Milliseconds();
	}
	transitionGuiDraws = 0;
	if( IsGameDrivenLoad() )
	{
		Printf( "TRANSITION wipe=%d overlay=%d keepInput=%d strip=%d\n", com_transitionWipeMs.GetInteger(), com_transitionOverlayMs.GetInteger(), com_transitionKeepInput.GetBool(), com_transitionStrip.GetInteger() );
	}

	int sm = Sys_Milliseconds();
	// shut down the existing game if it is running
	LoadPhase( LOAD_UNLOAD );
	UnloadMap();
	// Recipe decoding is a load prerequisite, independent of loading-screen metadata.

	if( IsClient() )
	{
		game->SetMatchGameData( matchParameters.gameData, matchParameters.gameDataSize );
#if !defined( ID_RETAIL )
		const int delayUntil = Sys_Milliseconds() + com_testLoadDelayMs.GetInteger();
		while( Sys_Milliseconds() < delayUntil )
		{
			session->Pump();
			Sys_Sleep( 1 );
		}
#endif
	}
	int ms = Sys_Milliseconds() - sm;
	common->Printf( "%6d msec to unload map\n", ms );

	// Free media from previous level and
	// note which media we are going to need to load
	sm = Sys_Milliseconds();
	LoadPhase( LOAD_PURGE );
	renderSystem->BeginLevelLoad();
	//puncho - P5-4 (DR-166): no decl may be parsed between these two calls; ParseShader in sound/snd_shader.cpp pins by the sound system's flag
	soundSystem->BeginLevelLoad();
	declManager->BeginLevelLoad();
	uiManager->BeginLevelLoad();
	//puncho start - transitions (stage 3 review): com_levelKeepMB holds for any grace >= 1, and before this load's assets
	// arrive. Retention purges the old map's unreferenced assets only after the new map's load, so the peak is both
	// maps; when the previous load left more than the cap resident, they go now, as a legacy load purges them
	if( LevelKeepGrace() >= 1 && com_levelKeepMB.GetInteger() > 0 )
	{
		int64 residentBytes = 0;
		for( int i = 0; i < 4; i++ )
		{
			residentBytes += levelCacheStats[i].bytes;
		}
		if( residentBytes > ( int64 )com_levelKeepMB.GetInteger() * 1024 * 1024 )
		{
			Printf( "LEVELCACHE cap=%d MB resident=%lld bytes before load: sweep\n", com_levelKeepMB.GetInteger(), ( long long )residentBytes );
			renderModelManager->PurgeUnusedLevelCache();
			globalImages->PurgeUnusedLevelCache();
			soundSystem->PurgeUnusedLevelCache();
			uiManager->PurgeUnusedLevelCache();
		}
	}
	//puncho end
	ms = Sys_Milliseconds() - sm;
	common->Printf( "%6d msec to free assets\n", ms );

	//Sys_DumpMemory( true );

	// load / program a gui to stay up on the screen while loading
	// set the loading gui that we will wipe to
	LoadPhase( LOAD_LOADGUI );
	bool hellMap = false;
	LoadLoadingGui( currentMapName, hellMap );

	// Stop rendering the wipe
	ClearWipe();


	LoadPhase( LOAD_PRELOAD );
	if( fileSystem->UsingResourceBuild() || ( fileSystem->UsingSmfFiles() && !fileSystem->IsDoom2004() ) )
	{
		idStr manifestName;
		PreloadManifestName( currentMapName, manifestName );
		idPreloadManifest manifest;
		manifest.LoadManifest( manifestName );
		renderSystem->Preload( manifest, currentMapName );
		soundSystem->Preload( manifest );
		game->Preload( manifest );
	}

	if( common->IsMultiplayer() )
	{
		// In multiplayer, make sure the player is either 60Hz or 120Hz
		// to avoid potential issues.
		const float mpEngineHz = ( com_engineHz.GetFloat() < 90.0f ) ? 60.0f : 120.0f;
		com_engineHz_denominator = 100LL * mpEngineHz;
		com_engineHz_latched = mpEngineHz;
	}
	else
	{
		// allow com_engineHz to be changed between map loads
		com_engineHz_denominator = 100LL * com_engineHz.GetFloat();
		com_engineHz_latched = com_engineHz.GetFloat();
	}

	// note any warning prints that happen during the load process
	common->ClearWarnings( currentMapName );

	// release the mouse cursor
	// before we do this potentially long operation
	Sys_GrabMouseCursor( false );

	// let the renderSystem load all the geometry
	LoadPhase( LOAD_RENDER_WORLD );
	if( !renderWorld->InitFromMap( fullMapName ) )
	{
		common->Error( "couldn't load %s", fullMapName.c_str() );
	}

	// for the synchronous networking we needed to roll the angles over from
	// level to level, but now we can just clear everything
	usercmdGen->InitForNewMap( IsGameDrivenLoad() && com_transitionKeepInput.GetBool() );

	// load and spawn all other entities ( from a savegame possibly )
	if( mapSpawnData.savegameFile )
	{
		if( !game->InitFromSaveGame( fullMapName, renderWorld, soundWorld, mapSpawnData.savegameFile, mapSpawnData.stringTableFile, mapSpawnData.savegameVersion ) )
		{
			// If the loadgame failed, end the session, which will force us to go back to the main menu
			session->QuitMatchToTitle();
		}
	}
	else
	{
		if( !IsMultiplayer() )
		{
			assert( game->GetLocalClientNum() == 0 );
			assert( matchParameters.gameMode == GAME_MODE_SINGLEPLAYER );
			assert( matchParameters.gameMap == GAME_MAP_SINGLEPLAYER );
			game->SetPersistentPlayerInfo( 0, mapSpawnData.persistentPlayerInfo );
		}
		game->SetServerInfo( matchParameters.serverInfo );
		game->SetWorldTimeBase( mapSpawnData.worldTimeBase );
		game->InitFromNewMap( fullMapName, renderWorld, soundWorld, matchParameters.gameMode, Sys_Milliseconds() );
	}

	LoadPhase( LOAD_SESSION );
	game->Shell_CreateMenu( true );

	// Reset some values important to multiplayer
	ResetNetworkingState();

	// If the session state is not loading here, something went wrong.
	if( session->GetState() == idSession::LOADING && session->GetLoadingID() == cachedLoadingID )
	{
		// Notify session we are done loading
		session->LoadingFinished();
		//puncho - transitions (stage 3 review): net_transitionArriveMs measures the wait for the party, not this machine's
		// own load; the host's timer started on entering state 2 and the client's on the intent, both before the load
		if( loadTransition != 0 )
		{
			loadTransitionTime = Sys_Milliseconds();
		}

		while( session->GetState() == idSession::LOADING )
		{
			if( loadTransition != 0 && Sys_Milliseconds() - loadTransitionTime >= net_transitionArriveMs.GetInteger() )
			{
				Warning( "transition first snapshot wait timed out during load" );
				//puncho - transitions (stage 3 review): the error path's teardown (Frame's catch) plus the file system's end
				// of load: LeaveGame never deletes loadGUI, which Draw checks before the shell, and EndLevelLoad ends
				// prefetch serving and releases its store and the resource block buffer
				delete loadGUI;
				loadGUI = NULL;
				fileSystem->EndLevelLoad();
				reloadKeepsMedia = false;
				LeaveGame();
				LoadPhase( LOAD_PHASE_COUNT );	// P2b.0.4b: ends the timeline unwritten, the span switch with it
				return;
			}
			UpdateLevelLoadPacifier();
			Sys_GenerateEvents();
			session->UpdateSignInManager();
			session->Pump();
			Sys_Sleep( 10 );
		}
	}

	if( !mapSpawnData.savegameFile && loadTransition == 0 )
	{
		LoadPhase( LOAD_FIRST_FRAME );
		// run a single frame to catch any resources that are referenced by events posted in spawn
		idUserCmdMgr emptyCommandManager;
		gameReturn_t emptyGameReturn;
		for( int playerIndex = 0; playerIndex < MAX_PLAYERS; ++playerIndex )
		{
			emptyCommandManager.PutUserCmdForPlayer( playerIndex, usercmd_t() );
		}
		if( IsClient() )
		{
			game->ClientRunFrame( emptyCommandManager, false, emptyGameReturn );
		}
		else
		{
			game->RunFrame( emptyCommandManager, emptyGameReturn );
		}
	}

	LoadPhase( LOAD_END_RENDER );
	renderSystem->EndLevelLoad();
	LoadPhase( LOAD_END_SOUND );
	if( carrySound )
	{
		soundWorld->TouchTransitionMedia();
	}
	//puncho - P5-4 (DR-166): the sound system's level load must end before the decl manager's; ParseShader in sound/snd_shader.cpp pins by the sound system's flag
	soundSystem->EndLevelLoad();
	LoadPhase( LOAD_END_DECL );
	declManager->EndLevelLoad();
	LoadPhase( LOAD_END_UI );
	uiManager->EndLevelLoad( currentMapName );
	int64 cacheBytes = 0;
	for( int i = 0; i < 4; i++ )
	{
		cacheBytes += levelCacheStats[i].bytes;
	}
	if( LevelKeepGrace() > 1 && com_levelKeepMB.GetInteger() > 0 && cacheBytes > ( int64 )com_levelKeepMB.GetInteger() * 1024 * 1024 )
	{
		Printf( "LEVELCACHE cap=%d MB resident=%lld bytes: rerun sweep grace=1\n", com_levelKeepMB.GetInteger(), ( long long )cacheBytes );
		renderModelManager->PurgeUnusedLevelCache();
		globalImages->PurgeUnusedLevelCache();
		soundSystem->PurgeUnusedLevelCache();
		uiManager->PurgeUnusedLevelCache();
	}
	LoadPhase( LOAD_END_FS );
	fileSystem->EndLevelLoad();
	reloadKeepsMedia = false;		// the load's sweeps are done: the grace is the cvars' again

	if( !mapSpawnData.savegameFile && !IsMultiplayer() )
	{
		LoadPhase( LOAD_SETTLE );
		common->Printf( "----- Running initial game frames -----\n" );

		// In single player, run a bunch of frames to make sure ragdolls are settled
		idUserCmdMgr emptyCommandManager;
		gameReturn_t emptyGameReturn;
		for( int i = 0; i < ( IsGameDrivenLoad() && ( com_transitionStrip.GetInteger() & 1 ) ? 0 : 100 ); i++ )
		{
			for( int playerIndex = 0; playerIndex < MAX_PLAYERS; ++playerIndex )
			{
				emptyCommandManager.PutUserCmdForPlayer( playerIndex, usercmd_t() );
			}
			game->RunFrame( emptyCommandManager, emptyGameReturn );
		}

		// kick off an auto-save of the game (so we can always continue in this map if we die before hitting an autosave)
		LoadPhase( LOAD_AUTOSAVE );
		common->Printf( "----- Saving Game -----\n" );
		if( IsGameDrivenLoad() && ( com_transitionStrip.GetInteger() & 4 ) )
		{
			static bool warnedCheckpoint = false;
			if( !warnedCheckpoint )
			{
				Warning( "transition autosave skipped: MP-D0 RequestCheckpoint is unavailable" );
				warnedCheckpoint = true;
			}
		}
		else
		{
			SaveGame( "autosave" );
		}
	}

	LoadPhase( LOAD_INTERACTIONS );
	common->Printf( "----- Generating Interactions -----\n" );

	// let the renderSystem generate interactions now that everything is spawned
	if( IsGameDrivenLoad() && ( com_transitionStrip.GetInteger() & 2 ) )
	{
		idVec3 origins[MAX_PLAYERS];
		const int count = game->GetPlayerOrigins( origins, MAX_PLAYERS );
		renderWorld->GenerateTransitionInteractions( origins, count );
	}
	else
	{
		renderWorld->GenerateAllInteractions();
	}
	//puncho - static index (2R R3.3): the load's static window ends here, after its last static allocation (the interactions' light
	// tris): the sets are topped up for the runtime use seen so far, and they cannot grow again until the next load or slice
	vertexCache.EndStaticLoad();
	LoadPhase( LOAD_FINISH );

	{
		//puncho - static index (2R R3.1): the static sets are counted in 16-byte units; bytes through the accessors
		const int64 vertexMemUsedKB = vertexCache.StaticUsedBytes( CACHE_VERTEX ) / 1024;
		const int64 indexMemUsedKB = vertexCache.StaticUsedBytes( CACHE_INDEX ) / 1024;
		idLib::Printf( "Used %lldkb of static vertex memory (%lld%%)\n", ( long long )vertexMemUsedKB, ( long long )( vertexMemUsedKB * 100 / ( vertexCache.StaticSizeBytes( CACHE_VERTEX ) / 1024 ) ) );
		idLib::Printf( "Used %lldkb of static index memory (%lld%%)\n", ( long long )indexMemUsedKB, ( long long )( indexMemUsedKB * 100 / ( vertexCache.StaticSizeBytes( CACHE_INDEX ) / 1024 ) ) );
	}

	if( common->JapaneseCensorship() )
	{
		if( currentMapName.Icmp( "game/mp/d3xpdm3" ) == 0 )
		{
			const idMaterial* gizpool2 = declManager->FindMaterial( "textures/hell/gizpool2" );
			idMaterial* chiglass1bluex = const_cast<idMaterial*>( declManager->FindMaterial( "textures/sfx/chiglass1bluex" ) );
			idTempArray<char> text( gizpool2->GetTextLength() );
			gizpool2->GetText( text.Ptr() );
			chiglass1bluex->Parse( text.Ptr(), text.Num(), false );
		}
	}

	common->PrintWarnings();

	session->Pump();

	if( session->GetState() != idSession::INGAME )
	{
		// Something went wrong, don't process stale reliables that have been queued up.
		reliableQueue.Clear();
	}

	if( !IsGameDrivenLoad() || !com_transitionKeepInput.GetBool() )
	{
		usercmdGen->Clear();
	}

	// remove any prints from the notify lines
	console->ClearNotifyLines();

	Sys_SetPhysicalWorkMemory( -1, -1 );

	// at this point we should be done with the loading gui so we kill it
	delete loadGUI;
	loadGUI = NULL;


	// capture the current screen and start a wipe
	if( loadTransition == 0 )
	{
		StartWipe( "wipe2Material" );
	}

	// we are valid for game draws now
	insideExecuteMapChange = false;
	mapSpawned = true;
	OptickCapture_MapLoaded();	//puncho - Optick capture commands: com_optickCaptureOnMap counts the loads ( a load blocks inside one frame )
	transitionTimelineArmed = true;
	if( loadTransition != 0 )
	{
		transitionLoaded = true;
		loadTransitionTime = Sys_Milliseconds();
	}
	if( carrySound )
	{
		soundWorld->TransitionArrival();
		transitionSoundRenderGap = Max( transitionSoundRenderGap, Sys_Milliseconds() - transitionSoundRenderTime );
		Printf( "snd_render_gap_max_ms=%d\n", transitionSoundRenderGap );
	}
	transitionSoundRenderTime = 0;
	if( !IsGameDrivenLoad() || !com_transitionKeepInput.GetBool() )
	{
		Sys_ClearEvents();
	}
	InputReplay_OnMapLoaded();
	if( IsGameDrivenLoad() )
	{
		Printf( "TRANSITION guiDraws=%d\n", transitionGuiDraws );
	}
	if( loadTransition == 0 )
	{
		transitionLoadStartTime = 0;
	}

	int	msec = Sys_Milliseconds() - start;
	FinishLoadTimeline();
	common->Printf( "%6d msec to load %s\n", msec, currentMapName.c_str() );
	//Sys_DumpMemory( false );

	// Issue a render at the very end of the load process to update soundTime before the first frame
	soundSystem->Render();
}

/*
===============
idCommonLocal::UpdateLevelLoadPacifier

Pumps the session and if multiplayer, displays dialogs during the loading process.
===============
*/
void idCommonLocal::UpdateLevelLoadPacifier()
{
	autoRenderIconType_t icon = AUTORENDER_DEFAULTICON;
	bool autoswapsRunning = renderSystem->AreAutomaticBackgroundSwapsRunning( &icon );
	if( !insideExecuteMapChange && !autoswapsRunning )
	{
		return;
	}

	//puncho - P2b.0.4b: the spans leave out the pacifier (loading-screen frames, session pumps), which streaming at runtime
	// never runs, less the reads it makes; the total is assigned, not added, so a nested call counts once
	const bool pacifierTimed = loadSpanTiming.load( std::memory_order_relaxed );
	uint64 pacifierStart = 0, pacifierReadUs = 0, pacifierTotal = 0;
	if( pacifierTimed )
	{
		pacifierStart = Sys_Microseconds();
		pacifierReadUs = FileThreadReadUs();
		pacifierTotal = loadPacifierUs;
	}

	const int sessionUpdateTime = common->IsMultiplayer() ? 16 : 100;

	const int time = Sys_Milliseconds();
	if( transitionSoundRenderTime != 0 && time - transitionSoundRenderTime >= 16 )
	{
		transitionSoundRenderGap = Max( transitionSoundRenderGap, time - transitionSoundRenderTime );
		soundSystem->Render();
		transitionSoundRenderTime = time;
	}

	// Throttle session pumps.
	if( time - lastPacifierSessionTime >= sessionUpdateTime )
	{
		lastPacifierSessionTime = time;

		Sys_GenerateEvents();

		session->UpdateSignInManager();
		session->Pump();
		session->ProcessSnapAckQueue();
	}

	if( autoswapsRunning )
	{
		// If autoswaps are running, only update if a Dialog is shown/dismissed
		bool dialogState = Dialog().HasAnyActiveDialog();
		if( lastPacifierDialogState != dialogState )
		{
			lastPacifierDialogState = dialogState;
			renderSystem->EndAutomaticBackgroundSwaps();
			if( dialogState )
			{
				icon = AUTORENDER_DIALOGICON; // Done this way to handle the rare case of a tip changing at the same time a dialog comes up
				for( int i = 0; i < NumScreenUpdatesToShowDialog; ++i )
				{
					UpdateScreen( false );
				}
			}
			renderSystem->BeginAutomaticBackgroundSwaps( icon );
		}
	}
	else
	{
		// On the PC just update at a constant rate for the Steam overlay
		if( time - lastPacifierGuiTime >= 50 )
		{
			lastPacifierGuiTime = time;
			UpdateScreen( false );
		}
	}

	if( time >= nextLoadTip && loadGUI != NULL && loadTipList.Num() > 0 && !defaultLoadscreen )
	{
		if( autoswapsRunning )
		{
			renderSystem->EndAutomaticBackgroundSwaps();
		}
		nextLoadTip = time + LOAD_TIP_CHANGE_INTERVAL;
		const int rnd = time % loadTipList.Num();
		idStrStatic<20> tipId;
		tipId.Format( "#str_loadtip_%d", loadTipList[ rnd ] );
		loadTipList.RemoveIndex( rnd );

		idSWFTextInstance* txtVal = loadGUI->GetRootObject().GetNestedText( "txtDesc" );
		if( txtVal != NULL )
		{
			if( isHellMap )
			{
				txtVal->SetText( va( "\n%s", idLocalization::GetString( tipId ) ) );
			}
			else
			{
				txtVal->SetText( idLocalization::GetString( tipId ) );
			}
			txtVal->SetStrokeInfo( true, 1.75f, 0.75f );
		}

		UpdateScreen( false );

		if( autoswapsRunning )
		{
			renderSystem->BeginAutomaticBackgroundSwaps( icon );
		}
	}

	if( pacifierTimed )
	{
		loadPacifierUs = pacifierTotal + ( Sys_Microseconds() - pacifierStart ) - ( FileThreadReadUs() - pacifierReadUs );
	}
}

// RB begin
void idCommonLocal::LoadPacifierInfo( VERIFY_FORMAT_STRING const char* fmt, ... )
{
	char msg[256];

	va_list argptr;
	va_start( argptr, fmt );
	idStr::vsnPrintf( msg, 256 - 1, fmt, argptr );
	msg[ sizeof( msg ) - 1 ] = '\0';
	va_end( argptr );

	loadPacifierStatus = msg;

	//if( com_refreshOnPrint )
	//{
	//	UpdateScreen( false );
	//}
}

void idCommonLocal::LoadPacifierProgressTotal( int total )
{
	loadPacifierCount = 0;
	loadPacifierExpectedCount = total;
	loadPacifierTics = 0;
	loadPacifierNextTicCount = 0;
}

void idCommonLocal::LoadPacifierProgressIncrement( int step )
{
	loadPacifierCount += step;

	// don't refresh the UI with every step if there are e.g. 1300 steps
	if( ( ( loadPacifierCount + 1 ) >= loadPacifierNextTicCount ) && loadPacifierExpectedCount > 0 )
	{
		size_t ticsNeeded = ( size_t )( ( ( double )( loadPacifierCount + 1 ) / loadPacifierExpectedCount ) * 50.0 );

		//do
		//{
		//common->Printf( "*" );
		//}
		//while( ++loadPacifierTics < ticsNeeded );
		loadPacifierTics = ticsNeeded;

		loadPacifierNextTicCount = ( size_t )( ( loadPacifierTics / 50.0 ) * loadPacifierExpectedCount );
		if( loadPacifierCount == ( loadPacifierExpectedCount - 1 ) )
		{
			// reset

			//if( tics < 51 )
			//{
			//	common->Printf( "*" );
			//}
			//common->Printf( "\n" );

			//stateUI.progress = 1;

			//loadPacifierCount = 0;
			//loadPacifierExpectedCount = 0;
			//loadPacifierTics = 0;
			//loadPacifierNextTicCount = 0;
		}

		UpdateLevelLoadPacifier();
	}

	if( loadPacifierCount >= loadPacifierExpectedCount )
	{
		loadPacifierExpectedCount = 0;
	}
}

bool idCommonLocal::LoadPacifierRunning()
{
	return loadPacifierExpectedCount > 0;
}
// RB end

// foresthale 2014-05-30: loading progress pacifier for binarize operations only
void idCommonLocal::LoadPacifierBinarizeFilename( const char* filename, const char* reason )
{
	idLib::Printf( "Binarize File: '%s' - reason '%s'\n", filename, reason );

	// we won't actually show updates on very quick files (<16ms), so keep this false until the first progress
	loadPacifierBinarizeActive = false;
	loadPacifierBinarizeFilename = filename;
	loadPacifierBinarizeInfo = "";
	loadPacifierBinarizeProgress = 0.0f;
	loadPacifierBinarizeStartTime = Sys_Milliseconds();
	loadPacifierBinarizeMiplevel = 0;
	loadPacifierBinarizeMiplevelTotal = 0;
}

void idCommonLocal::LoadPacifierBinarizeInfo( const char* info )
{
	loadPacifierBinarizeInfo = info;
}

void idCommonLocal::LoadPacifierBinarizeMiplevel( int level, int maxLevel )
{
	loadPacifierBinarizeMiplevel = level;
	loadPacifierBinarizeMiplevelTotal = maxLevel;
}

// foresthale 2014-05-30: loading progress pacifier for binarize operations only
void idCommonLocal::LoadPacifierBinarizeProgress( float progress )
{
	static int lastUpdateTime = 0;
	int time = Sys_Milliseconds();
	if( progress == 0.0f )
	{
		// restart the progress, so that if multiple images have to be
		// binarized for one filename, we don't give bogus estimates...
		loadPacifierBinarizeStartTime = Sys_Milliseconds();
	}

	loadPacifierBinarizeProgress = progress;

	// RB: update every 2 milliseconds have passed
	if( ( time - lastUpdateTime ) >= 2 )
	{
		lastUpdateTime = time;
		loadPacifierBinarizeActive = true;

		UpdateLevelLoadPacifier();
	}
}

// foresthale 2014-05-30: loading progress pacifier for binarize operations only
void idCommonLocal::LoadPacifierBinarizeEnd()
{
	loadPacifierBinarizeActive = false;
	loadPacifierBinarizeStartTime = 0;
	loadPacifierBinarizeProgress = 0.0f;
	loadPacifierBinarizeTimeLeft = 0.0f;
	loadPacifierBinarizeFilename = "";
	loadPacifierBinarizeProgressTotal = 0;
	loadPacifierBinarizeProgressCurrent = 0;
	loadPacifierBinarizeMiplevel = 0;
	loadPacifierBinarizeMiplevelTotal = 0;
}

// foresthale 2014-05-30: loading progress pacifier for binarize operations only
void idCommonLocal::LoadPacifierBinarizeProgressTotal( int total )
{
	loadPacifierBinarizeProgressTotal = total;
	loadPacifierBinarizeProgressCurrent = 0;
}

// foresthale 2014-05-30: loading progress pacifier for binarize operations only
void idCommonLocal::LoadPacifierBinarizeProgressIncrement( int step )
{
	loadPacifierBinarizeProgressCurrent += step;

	if( loadPacifierBinarizeProgressTotal > 0 )
	{
		LoadPacifierBinarizeProgress( ( float )loadPacifierBinarizeProgressCurrent / loadPacifierBinarizeProgressTotal );
	}
}

/*
===============
idCommonLocal::ScrubSaveGameFileName

Turns a bad file name into a good one or your money back
===============
*/
void idCommonLocal::ScrubSaveGameFileName( idStr& saveFileName ) const
{
	int i;
	idStr inFileName;

	inFileName = saveFileName;
	inFileName.RemoveColors();
	inFileName.StripFileExtension();

	saveFileName.Clear();

	int len = inFileName.Length();
	for( i = 0; i < len; i++ )
	{
		if( strchr( "',.~!@#$%^&*()[]{}<>\\|/=?+;:-\'\"", inFileName[i] ) )
		{
			// random junk
			saveFileName += '_';
		}
		else if( ( const unsigned char )inFileName[i] >= 128 )
		{
			// high ascii chars
			saveFileName += '_';
		}
		else if( inFileName[i] == ' ' )
		{
			saveFileName += '_';
		}
		else
		{
			saveFileName += inFileName[i];
		}
	}
}

#if defined( USE_SOUND_MIXER )
//puncho - DL3 r2 (AXDL3-1): the game name a tagged save's payload carries, its own wire after the map name; the off build
// and DL3g refuse the name before any record. An untagged payload keeps GAME_NAME and no wire, today's bytes
static const char* const TAGGED_SAVE_GAME_NAME = GAME_NAME " (mixer save)";
#endif

#if defined( USE_SOUND_MIXER )
//puncho - DLE r2 (AXDLEB-7): SaveGame refused only because a save is still in the pipeline: the sound editor's replays of
// a named save and an autosave run back to back, and the second must wait for the first instead of being lost
static bool dleSaveRefusedBusy = false;
#endif

/*
===============
idCommonLocal::DrainPendingSave

Wait for any in-flight async save to finish writing saveFile/stringsFile and run OnSaveCompleted.
===============
*/
void idCommonLocal::DrainPendingSave()
{
	if( !asyncSaveInFlight && !saveInProgress && pipelineFile == NULL )
	{
		return;
	}
	if( session == NULL || !idLib::IsMainThread() )
	{
		return;
	}

	idSaveGameManager& saveMgr = session->GetSaveGameManager();
	saveMgr.WaitForAllProcessors( false );
	if( asyncSaveInFlight || saveInProgress || pipelineFile != NULL )
	{
		saveMgr.Pump();
	}
	if( !saveInProgress && pipelineFile == NULL )
	{
		asyncSaveInFlight = false;
	}
}

/*
===============
idCommonLocal::SaveGame
===============
*/
bool idCommonLocal::SaveGame( const char* saveName )
{
	if( loadTransition != 0 || game->IsMapTransitionActive() )
	{
		Warning( "save refused while a map transition is pending" );
		return false;
	}

	if( com_disableAllSaves.GetBool() || ( com_disableAutoSaves.GetBool() && ( idStr::Icmp( saveName, "autosave" ) == 0 ) ) )
	{
		return false;
	}

	if( IsMultiplayer() )
	{
		common->Printf( "Can't save during net play.\n" );
		return false;
	}

	if( mapSpawnData.savegameFile != NULL )
	{
		return false;
	}

	const idDict& persistentPlayerInfo = game->GetPersistentPlayerInfo( 0 );
	if( persistentPlayerInfo.GetInt( "health" ) <= 0 )
	{
		common->Printf( "You must be alive to save the game\n" );
		return false;
	}

#if defined( USE_SOUND_MIXER )
	//puncho - DLE r3 (AXDLEBR-3): the name must fit both 64-byte fixed buffers the save fills: the slot name (the details
	// below take it unscrubbed, the save processor scrubbed) and the slot's prefixed directory; an idStrStatic that
	// overflows release-asserts, so a name that does not fit is refused here, before a hold is taken or either buffer
	// is assigned, and no slot is touched
	{
		idStr slot = saveName;
		ScrubSaveGameFileName( slot );
		if( idStr::Length( saveName ) >= MAX_FOLDER_NAME_LENGTH
				|| GetSaveFolder( idSaveGameManager::PACKAGE_GAME ).Length() + slot.Length() >= MAX_FOLDER_NAME_LENGTH )
		{
			common->Printf( "The save of %s was refused: a save name holds at most %d characters\n", slot.c_str(),
							MAX_FOLDER_NAME_LENGTH - 1 - GetSaveFolder( idSaveGameManager::PACKAGE_GAME ).Length() );
			Dialog().ShowSaveIndicator( false );
			return false;
		}
	}

	//puncho - DLE r4 (DR-611): once the sound editor's Save Map has published a speaker in this map load (reconciled,
	// pending or unverified), the map file holds what the world's gameplay state does not: every gameplay save is
	// refused until the next map load, a held one at its replay too (it was asked before the commit)
	if( ImGuiTools::SoundEditor::Instance().MapEdited() )
	{
		common->Printf( "The save of %s was refused: the map was edited: reload it before saving the game\n", saveName );
		Dialog().ShowSaveIndicator( false );
		return false;
	}

	//puncho - DLE2g (R-DLE-4): a dirty sound-editor draft holds the save: its slot and the current world
	// generation are kept, the refusal returns false so the command never prints "Saved", and the editor's
	// close posts the replay that runs it through this same entry
	//puncho - DLE r2 (AXDLEB-7, -8): one hold per scrubbed slot (the slot SaveGame writes), so a named save and an
	// autosave both wait; the menu's "Saving" indicator is cleared, as a finished save's HandleCommonErrors clears it,
	// so it cannot keep the input the draft needs
	//puncho - DLE r3 (AXDLEB-9): the gate holds with the session closed too
	if( ImGuiTools::SoundEditor::Instance().IsDirty() )
	{
		idStr slot = saveName;
		ScrubSaveGameFileName( slot );
		if( ImGuiTools::SoundEditor::Instance().DeferSave( slot ) )
		{
			common->Printf( "The save of %s waits for %s\n", slot.c_str(), ImGuiTools::SoundEditor::Instance().DirtyReason() );
		}
		else
		{
			common->Printf( "The save of %s was refused: the sound editor already holds %d saves\n", slot.c_str(), ImGuiTools::DLE_MAX_HELD_SAVES );
		}
		Dialog().ShowSaveIndicator( false );
		return false;
	}
#endif

	if( asyncSaveInFlight )
	{
		DrainPendingSave();
	}
	if( saveInProgress || pipelineFile != NULL )
	{
		// We're already in the middle of a save. Leave us alone.
#if defined( USE_SOUND_MIXER )
		dleSaveRefusedBusy = true;
#endif
		return false;
	}

	const bool isAsyncAutosave = ( !insideExecuteMapChange && idStr::Icmp( saveName, "autosave" ) == 0 );

	struct saveGameScopeGuard_t
	{
		idCommonLocal*	self;
		bool			ownSave;
		bool			ownIndicator;
		bool			ownBgSwaps;

		~saveGameScopeGuard_t()
		{
			if( ownSave )
			{
				if( self->pipelineFile != NULL )
				{
					delete self->pipelineFile;
					self->pipelineFile = NULL;
				}
				self->saveFile.type &= ~SAVEGAMEFILE_DEFERRED_COMPRESS;
				self->saveFile.Clear( true );
				self->stringsFile.Clear( true );
				self->saveInProgress = false;
				self->asyncSaveInFlight = false;
				self->pendingSaveGateLine = false;
				self->pendingSavedPrintName.Clear();
			}
			if( ownIndicator )
			{
				self->Dialog().ShowSaveIndicator( false );
			}
			if( ownBgSwaps )
			{
				renderSystem->EndAutomaticBackgroundSwaps();
			}
		}
	};
	saveGameScopeGuard_t saveGuard = { this, false, false, false };

	if( !isAsyncAutosave )
	{
		soundWorld->Pause();
		soundSystem->SetPlayingSoundWorld( menuSoundWorld );
		soundSystem->Render();
	}

	if( !isAsyncAutosave )
	{
		Dialog().ShowSaveIndicator( true );
		saveGuard.ownIndicator = true;
	}
	if( insideExecuteMapChange )
	{
		UpdateLevelLoadPacifier();
	}
	else if( !isAsyncAutosave )
	{
		// Heremake sure we pump the gui enough times to show the 'saving' dialog
		const bool captureToImage = false;
		for( int i = 0; i < com_saveScreenUpdates.GetInteger(); ++i )
		{
			UpdateScreen( captureToImage );
		}
		renderSystem->BeginAutomaticBackgroundSwaps( AUTORENDER_DIALOGICON );
		saveGuard.ownBgSwaps = true;
	}

	//puncho - P2b.0.1g (M3): the SAVE gate line's ms times the save's own work, MakeWritable through pipelineFile->Finish;
	// SaveGameSync's write, its 10 ms polling sleeps and the saved-games refresh are left out; off, no clock is read
	const bool saveGateLine = com_gateLines.GetBool();
	const uint64 saveStartUs = saveGateLine ? Sys_Microseconds() : 0;

	// Defer zlib + 128 KiB block MD5 compression to the existing "Savegame" thread for all saves
	// (including com_gateLines 1 and g_testSaveOverflow stream) so tests measure the shipped path.
	const bool useDeferredCompress = true;

	// Mark save in progress and clear buffers (set to write from the start of file)
	saveInProgress = true;
	saveGuard.ownSave = true;
	saveFile.type &= ~SAVEGAMEFILE_DEFERRED_COMPRESS;
	saveFile.MakeWritable();
	saveFile.Clear( false );
	stringsFile.MakeWritable();
	stringsFile.Clear( false );

	// Pre-allocate once from the previous save's high-water mark to avoid mid-save regrowth copies
	// while still releasing all RAM immediately via Clear(true) on save completion.
	const int preAllocSave = idMath::ClampInt( 4 * 1024 * 1024, 16 * 1024 * 1024,
		( lastSaveRawBytes > 0 ) ? ( lastSaveRawBytes + ( lastSaveRawBytes >> 2 ) ) : ( 8 * 1024 * 1024 ) );
	const int preAllocStrings = idMath::ClampInt( 512 * 1024, MAX_SAVEGAME_STRING_TABLE_SIZE,
		( lastSaveStringsBytes > 0 ) ? ( lastSaveStringsBytes + ( lastSaveStringsBytes >> 2 ) ) : ( 1024 * 1024 ) );
	saveFile.PreAllocate( preAllocSave );
	stringsFile.PreAllocate( preAllocStrings );

	if( !useDeferredCompress )
	{
		// Setup the synchronous save pipeline
		pipelineFile = new( TAG_SAVEGAMES ) idFile_SaveGamePipelined();
		pipelineFile->OpenForWriting( &saveFile );
	}

	// Write SaveGame Header:
	// Game Name / Version / Map Name / Persistant Player Info

	// game
#if defined( USE_SOUND_MIXER )
	//puncho - DL3 r2 (AXDL3-1): the payload names its records' layout itself: the details are a separate rename
	const int saveWire = CurrentSaveWire();
	const bool taggedPayload = SaveWire_TaggedRecords( saveWire );
	const char* gamename = taggedPayload ? TAGGED_SAVE_GAME_NAME : GAME_NAME;
#else
	const char* gamename = GAME_NAME;
#endif
	saveFile.WriteString( gamename );

	// map
	saveFile.WriteString( currentMapName );
#if defined( USE_SOUND_MIXER )
	if( taggedPayload )
	{
		saveFile.WriteInt( saveWire );	//puncho - DL3 r2 (AXDL3-1): the records' wire (idGameLocal::SaveGame's)
	}
#endif

	saveFile.WriteBool( consoleUsed );

	game->GetServerInfo().WriteToFileHandle( &saveFile );

	if( useDeferredCompress )
	{
		saveFile.deferredCompressOffset = saveFile.Length();
		saveFile.type |= SAVEGAMEFILE_DEFERRED_COMPRESS;
	}

	// let the game save its state
	//puncho start - P2b.1.10k: a save past the stream or string table limit is refused, not fatal. Finish joins the
	// compressor whatever the game answered; the stream is tested again on its final compressed length, since Close saw
	// only the blocks flushed before the last. The refusal writes no file (the slot keeps its previous save), frees the
	// pipeline as OnSaveCompleted does for a failed save (else every later save returns above) and clears the indicator
	// as that save's HandleCommonErrors does, then runs the success tail
	int storeBytes = 0;
	int objectBytes = 0;
	idFile* gameSaveStream = useDeferredCompress ? ( idFile* )&saveFile : ( idFile* )pipelineFile;
	const bool fits = game->SaveGame( gameSaveStream, &stringsFile, storeBytes, objectBytes );

	int streamBytes = 0;
	if( useDeferredCompress )
	{
		streamBytes = saveFile.Length() - saveFile.deferredCompressOffset;
	}
	else
	{
		pipelineFile->Finish();
		streamBytes = pipelineFile->Length();
	}
	const uint64 saveUs = saveGateLine ? Sys_Microseconds() - saveStartUs : 0;	//puncho - P2b.0.1g (M3)

	if( !fits || ( !useDeferredCompress && streamBytes > MIN_SAVEGAME_SIZE_BYTES ) )
	{
		if( objectBytes > 0 || ( !useDeferredCompress && streamBytes > MIN_SAVEGAME_SIZE_BYTES ) )	//puncho - R7.7 (E-HALO-21): a refusal before any object was written (the console's) has printed its own reason
		{
			Warning( "save refused: stream %d (%s) strings %d store %d objects %d (limits %d/%d)",
				streamBytes, useDeferredCompress ? "uncompressed" : "compressed",
				stringsFile.Length(), storeBytes, objectBytes, MIN_SAVEGAME_SIZE_BYTES, MAX_SAVEGAME_STRING_TABLE_SIZE );
		}
		if( pipelineFile != NULL )
		{
			delete pipelineFile;
			pipelineFile = NULL;
		}
		saveFile.type &= ~SAVEGAMEFILE_DEFERRED_COMPRESS;
		saveFile.Clear( true );
		stringsFile.Clear( true );
		saveInProgress = false;
		asyncSaveInFlight = false;
		pendingSaveGateLine = false;
		pendingSavedPrintName.Clear();
		saveGuard.ownSave = false;
		if( !isAsyncAutosave )
		{
			Dialog().ShowSaveIndicator( false );
			saveGuard.ownIndicator = false;
		}
		if( !insideExecuteMapChange && !isAsyncAutosave )
		{
			renderSystem->EndAutomaticBackgroundSwaps();
			saveGuard.ownBgSwaps = false;
		}
		if( !isAsyncAutosave )
		{
			syncNextGameFrame = true;
		}
		return false;
	}
	//puncho end

	lastSaveRawBytes = saveFile.Length();
	lastSaveStringsBytes = stringsFile.Length();

	idSaveGameDetails gameDetails;
	game->GetSaveGameDetails( gameDetails );

	gameDetails.descriptors.Set( SAVEGAME_DETAIL_FIELD_LANGUAGE, sys_lang.GetString() );
	gameDetails.descriptors.SetInt( SAVEGAME_DETAIL_FIELD_CHECKSUM, ( int )gameDetails.descriptors.Checksum() );

	gameDetails.slotName = saveName;
	ScrubSaveGameFileName( gameDetails.slotName );

	saveFileEntryList_t files;
	files.Append( &stringsFile );
	files.Append( &saveFile );

	lastSaveError = SAVEGAME_E_NONE;
	pendingSaveStringsBytes = stringsFile.Length();
	pendingSaveStoreBytes = storeBytes;
	pendingSaveObjectBytes = objectBytes;
	pendingSaveGateLine = saveGateLine;
	pendingSaveUs = saveUs;
	pendingSaveWstoBytes = 0;
	if( saveGateLine )
	{
		mapGameStats_t stats = {};
		game->GetMapStats( stats );
		pendingSaveWstoBytes = stats.recordBytes;
	}
	pendingSavedPrintName.Clear();

	// Transfer save ownership & save indicator ownership to SaveGameAsync/SaveGameSync -> OnSaveCompleted.
	saveGuard.ownSave = false;
	saveGuard.ownIndicator = false;

	const saveGameHandle_t saveHandle = isAsyncAutosave
		? session->SaveGameAsync( gameDetails.slotName, files, gameDetails )
		: session->SaveGameSync( gameDetails.slotName, files, gameDetails );

	if( saveHandle == 0 )
	{
		saveGuard.ownSave = true;
		saveGuard.ownIndicator = !isAsyncAutosave;
		pendingSaveGateLine = false;
		pendingSavedPrintName.Clear();
	}
	else if( isAsyncAutosave && saveInProgress )
	{
		asyncSaveInFlight = true;
	}

	if( !insideExecuteMapChange && !isAsyncAutosave )
	{
		renderSystem->EndAutomaticBackgroundSwaps();
		saveGuard.ownBgSwaps = false;
	}

	if( !isAsyncAutosave )
	{
		syncNextGameFrame = true;
	}

	return isAsyncAutosave ? ( saveHandle != 0 ) : ( saveHandle != 0 && lastSaveError == SAVEGAME_E_NONE );
}

//puncho start - MP-A5 (K44)
/*
===============
CheckSaveLayers

The save's mod list and per-layer entityDef names against this session's (idDeclManager::GetLayerSaveHeader). Saves
store entityDef indices raw, so a new or removed entityDef in any layer, base content included, would restore them
wrong: the save is refused, naming the lowest layer that differs. Overrides and text edits define no new name and
pass. A save older than the header is refused by its version.
===============
*/
static bool CheckSaveLayers( const idDict& saved, idStr& refusal )
{
	//puncho - P0-m5, R4.2: the oldest save this build loads. Its details hold the mod list and the layer rows (since
	// BUILD_NUMBER_SAVE_VERSION_MOD_LAYERS) and its entity slots are 15 bits wide: an older save has half as many rows
	// in its per-slot arrays and packs 14 bits of entity number into its spawn ids, and nothing converts them
	const int OLDEST_LOADABLE_SAVE_VERSION = BUILD_NUMBER_SAVE_VERSION_ENTITY_BITS_15;
	const int saveVersion = saved.GetInt( SAVEGAME_DETAIL_FIELD_SAVE_VERSION, 0 );
#if defined( USE_SOUND_MIXER )
	//puncho start - DL3g (R-DL-5): the raw wire, decoded (BuildVersion.h); a refused one is named by its class. A tagged
	// wire is refused until DL3r's codecs: this build would read its records as legacy ones
	int saveBase;
	const saveWireClass_t wireClass = SaveWire_Classify( saveVersion, saveBase );
	if( !SaveWire_Accepted( wireClass ) )
	{
		refusal.Format( "save version %d (0x%08x) is %s; this build loads versions %d to %d, %s", saveVersion,
						( unsigned int )saveVersion, SaveWire_ClassName( wireClass ), OLDEST_LOADABLE_SAVE_VERSION,
						BUILD_NUMBER, SAVE_WIRE_TAGGED_CODECS_READY ? "untagged or mixer-tagged" : "untagged only" );
		return false;
	}
	if( saveBase < OLDEST_LOADABLE_SAVE_VERSION )
	{
		refusal.Format( "save version %d predates the oldest this build loads (%d): entity slots are 15 bits since %d", saveBase, OLDEST_LOADABLE_SAVE_VERSION, BUILD_NUMBER_SAVE_VERSION_ENTITY_BITS_15 );
		return false;
	}
#else
	if( saveVersion < OLDEST_LOADABLE_SAVE_VERSION )
	{
		refusal.Format( "save version %d predates the oldest this build loads (%d): entity slots are 15 bits since %d", saveVersion, OLDEST_LOADABLE_SAVE_VERSION, BUILD_NUMBER_SAVE_VERSION_ENTITY_BITS_15 );
		return false;
	}
#endif

	idDict current;
	declManager->GetLayerSaveHeader( current );
	const char* savedMods = saved.GetString( "modList" );
	const char* currentMods = current.GetString( "modList" );
	if( idStr::Icmp( savedMods, currentMods ) != 0 )
	{
		idStrList savedList;
		idStrList currentList;
		idFileSystem::SplitModList( savedMods, savedList );
		fileSystem->GetModList( currentList );
		idStr missing;
		idStr extra;
		idFileSystem::DiffModLists( savedList, currentList, missing, extra );
		refusal.Format( "the save was made with mods '%s', these are '%s'", savedMods, currentMods );
		if( !missing.IsEmpty() )
		{
			refusal += va( "; missing %s", missing.c_str() );
		}
		if( !extra.IsEmpty() )
		{
			refusal += va( "; extra %s", extra.c_str() );
		}
		if( missing.IsEmpty() && extra.IsEmpty() )
		{
			refusal += "; reordered";
		}
		return false;
	}

	// every key either dict holds; the lowest layer that differs is named. Only the entityDef rows count (P1-M1): the
	// other types' rows that 1411-1413 saves carry are skipped, since no other type's index reaches a save
	const char* prefix = "layerDecls_";
	const char* entityDefName = declManager->GetDeclNameFromType( DECL_ENTITYDEF );
	int worstLayer = MAX_MOD_LAYERS + 1;
	idStr worstKey;
	for( int pass = 0; pass < 2; pass++ )
	{
		const idDict& from = ( pass == 0 ) ? saved : current;
		const idDict& other = ( pass == 0 ) ? current : saved;
		for( const idKeyValue* kv = from.MatchPrefix( prefix ); kv != NULL; kv = from.MatchPrefix( prefix, kv ) )
		{
			const char* row = kv->GetKey().c_str() + idStr::Length( prefix );
			const char* rowType = strchr( row, '_' );
			if( rowType == NULL || idStr::Icmp( rowType + 1, entityDefName ) != 0 )	//puncho - P1-M1
			{
				continue;
			}
			const int layer = atoi( row );
			if( layer < worstLayer && kv->GetValue().Cmp( other.GetString( kv->GetKey(), "0 0" ) ) != 0 )
			{
				worstLayer = layer;
				worstKey = kv->GetKey();
			}
		}
	}
	if( !worstKey.IsEmpty() )
	{
		const char* typeName = strchr( worstKey.c_str() + idStr::Length( prefix ), '_' );
		const char* layerName = ( worstLayer < fileSystem->GetNumLayers() ) ? fileSystem->GetLayerName( worstLayer ) : "?";
		refusal.Format( "layer %s (%s): the %s names it defines differ, save '%s' against now '%s' (count, digest); a new or removed decl shifts the indices saves store",
						layerName, ( worstLayer == 0 ) ? "base" : "mod", ( typeName != NULL ) ? typeName + 1 : worstKey.c_str(),
						saved.GetString( worstKey, "0 0" ), current.GetString( worstKey, "0 0" ) );
		return false;
	}
	return true;
}
//puncho end

/*
===============
idCommonLocal::LoadGame
===============
*/
bool idCommonLocal::LoadGame( const char* saveName )
{
	if( loadTransition != 0 || game->IsMapTransitionActive() )
	{
		Warning( "load refused while a map transition is pending; retry after arrival" );
		return false;
	}
	if( IsMultiplayer() )
	{
		common->Printf( "Can't load during net play.\n" );
		if( wipeForced )
		{
			ClearWipe();
		}
		return false;
	}

	// RB begin
#if defined(USE_DOOMCLASSIC)
	if( GetCurrentGame() != DOOM3_BFG )
	{
		return false;
	}
#endif
	// RB end

	if( session->GetSignInManager().GetMasterLocalUser() == NULL )
	{
		return false;
	}
	if( mapSpawnData.savegameFile != NULL )
	{
		return false;
	}

	DrainPendingSave();

	bool found = false;
	const saveGameDetailsList_t& sgdl = session->GetSaveGameManager().GetEnumeratedSavegames();
	for( int i = 0; i < sgdl.Num(); i++ )
	{
		if( sgdl[i].slotName == saveName )
		{
			if( sgdl[i].GetLanguage() != sys_lang.GetString() )
			{
				idStaticList< idSWFScriptFunction*, 4 > callbacks;
				idStaticList< idStrId, 4 > optionText;
				optionText.Append( idStrId( "#str_swf_continue" ) );
				idStrStatic<256> langName = "#str_lang_" + sgdl[i].GetLanguage();
				idStrStatic<256> msg;
				msg.Format( idLocalization::GetString( "#str_dlg_wrong_language" ), idLocalization::GetString( langName ) );
				Dialog().AddDynamicDialog( GDM_SAVEGAME_WRONG_LANGUAGE, callbacks, optionText, true, msg, false, true );
				if( wipeForced )
				{
					ClearWipe();
				}
				return false;
			}
			//puncho start - MP-A5 (K44): the mods and the names each layer defines, before any map loads
			idStr refusal;
			if( !CheckSaveLayers( sgdl[i].descriptors, refusal ) )
			{
				common->Warning( "Save '%s' is refused: %s", saveName, refusal.c_str() );
				if( wipeForced )
				{
					ClearWipe();
				}
				return false;
			}
			//puncho end
			found = true;
			break;
		}
	}
	if( !found )
	{
		common->Printf( "Could not find save '%s'\n", saveName );
		if( wipeForced )
		{
			ClearWipe();
		}
		return false;
	}

	mapSpawnData.savegameFile = &saveFile;
	mapSpawnData.stringTableFile = &stringsFile;

	saveFileEntryList_t files;
	files.Append( mapSpawnData.stringTableFile );
	files.Append( mapSpawnData.savegameFile );

	idStr slotName = saveName;
	ScrubSaveGameFileName( slotName );
	saveFile.Clear( false );
	stringsFile.Clear( false );

	saveGameHandle_t loadGameHandle = session->LoadGameSync( slotName, files );
	if( loadGameHandle != 0 )
	{
		return true;
	}
	mapSpawnData.savegameFile = NULL;
	mapSpawnData.stringTableFile = NULL;
	if( !saveInProgress )
	{
		saveFile.Clear( true );
		stringsFile.Clear( true );
	}
	if( wipeForced )
	{
		ClearWipe();
	}
	return false;
}

/*
========================
HandleInsufficientStorage
========================
*/
void HandleInsufficientStorage( const idSaveLoadParms& parms )
{
	session->GetSaveGameManager().ShowRetySaveDialog( parms.directory, parms.requiredSpaceInBytes );
}

/*
========================
HandleCommonErrors
========================
*/
bool HandleCommonErrors( const idSaveLoadParms& parms )
{
	common->Dialog().ShowSaveIndicator( false );

	if( parms.GetError() == SAVEGAME_E_NONE )
	{
		return true;
	}

	if( parms.GetError() & SAVEGAME_E_CORRUPTED )
	{
		// This one might need to be handled by the game
		common->Dialog().AddDialog( GDM_CORRUPT_CONTINUE, DIALOG_CONTINUE, NULL, NULL, false );

		// Find the game in the enumerated details, mark as corrupt so the menus can show as corrupt
		saveGameDetailsList_t& list = session->GetSaveGameManager().GetEnumeratedSavegamesNonConst();
		for( int i = 0; i < list.Num(); i++ )
		{
			if( idStr::Icmp( list[i].slotName, parms.description.slotName ) == 0 )
			{
				list[i].damaged = true;
			}
		}
		return true;
	}
	else if( parms.GetError() & SAVEGAME_E_INSUFFICIENT_ROOM )
	{
		HandleInsufficientStorage( parms );
		return true;
	}
	else if( parms.GetError() & SAVEGAME_E_UNABLE_TO_SELECT_STORAGE_DEVICE && saveGame_enable.GetBool() )
	{
		common->Dialog().AddDialog( GDM_UNABLE_TO_USE_SELECTED_STORAGE_DEVICE, DIALOG_CONTINUE, NULL, NULL, false );
		return true;
	}
	else if( parms.GetError() & SAVEGAME_E_INVALID_FILENAME )
	{
		idLib::Warning( "Invalid savegame filename [%s]!", parms.directory.c_str() );
		return true;
	}
	else if( parms.GetError() & SAVEGAME_E_DLC_NOT_FOUND )
	{
		common->Dialog().AddDialog( GDM_DLC_ERROR_MISSING_GENERIC, DIALOG_CONTINUE, NULL, NULL, false );
		return true;
	}
	else if( parms.GetError() & SAVEGAME_E_DISC_SWAP )
	{
		common->Dialog().AddDialog( GDM_DISC_SWAP, DIALOG_CONTINUE, NULL, NULL, false );
		return true;
	}
	else if( parms.GetError() & SAVEGAME_E_INCOMPATIBLE_NEWER_VERSION )
	{
		common->Dialog().AddDialog( GDM_INCOMPATIBLE_NEWER_SAVE, DIALOG_CONTINUE, NULL, NULL, false );
		return true;
	}
	else if( parms.GetError() & SAVEGAME_E_OVERSIZED )
	{
		// Refusal warning is emitted by OnSaveCompleted; do not pop a pausing storage dialog.
		return true;
	}

	return false;
}

/*
========================
idCommonLocal::OnSaveCompleted
========================
*/
void idCommonLocal::OnSaveCompleted( idSaveLoadParms& parms )
{
	assert( saveInProgress || pipelineFile != NULL );
	if( pipelineFile != NULL )
	{
		delete pipelineFile;
		pipelineFile = NULL;
	}
	saveFile.type &= ~SAVEGAMEFILE_DEFERRED_COMPRESS;
	saveFile.Clear( true );
	stringsFile.Clear( true );
	saveInProgress = false;
	asyncSaveInFlight = false;
	lastSaveError = parms.GetError();

	if( ( parms.GetError() & SAVEGAME_E_OVERSIZED ) != 0 )
	{
		Warning( "save refused: stream %d (compressed) strings %d store %d objects %d (limits %d/%d)",
			parms.compressedStreamBytes, pendingSaveStringsBytes, pendingSaveStoreBytes,
			pendingSaveObjectBytes, MIN_SAVEGAME_SIZE_BYTES, MAX_SAVEGAME_STRING_TABLE_SIZE );
	}
	else if( pendingSaveGateLine && parms.GetError() == SAVEGAME_E_NONE )
	{
		Printf( "SAVE %s stream %d strings %d wsto %d ms %.3f\n",
			parms.description.slotName.c_str(), parms.compressedStreamBytes,
			pendingSaveStringsBytes, pendingSaveWstoBytes, pendingSaveUs * 0.001 );
	}

	if( parms.GetError() == SAVEGAME_E_NONE && !pendingSavedPrintName.IsEmpty() )
	{
		common->Printf( "Saved: %s\n", pendingSavedPrintName.c_str() );
	}
	pendingSaveGateLine = false;
	pendingSavedPrintName.Clear();

	if( parms.GetError() == SAVEGAME_E_NONE && game != NULL )
	{
		game->Shell_UpdateSavedGames();
	}

	if( !HandleCommonErrors( parms ) )
	{
		common->Dialog().AddDialog( GDM_ERROR_SAVING_SAVEGAME, DIALOG_CONTINUE, NULL, NULL, false );
	}
}

/*
========================
idCommonLocal::OnLoadCompleted
========================
*/
void idCommonLocal::OnLoadCompleted( idSaveLoadParms& parms )
{
	if( !HandleCommonErrors( parms ) )
	{
		common->Dialog().AddDialog( GDM_ERROR_LOADING_SAVEGAME, DIALOG_CONTINUE, NULL, NULL, false );
	}
}

/*
========================
idCommonLocal::OnLoadFilesCompleted
========================
*/
void idCommonLocal::OnLoadFilesCompleted( idSaveLoadParms& parms )
{
	if( ( mapSpawnData.savegameFile != NULL ) && ( parms.GetError() == SAVEGAME_E_NONE ) )
	{
		// just need to make the file readable
		( ( idFile_Memory* )mapSpawnData.savegameFile )->MakeReadOnly();
		( ( idFile_Memory* )mapSpawnData.stringTableFile )->MakeReadOnly();

		idStr gamename;
		idStr mapname;

#if defined( USE_SOUND_MIXER )
		//puncho - DL3g (R-DL-5): the raw wire goes to the restore, which decodes it again; the test below still refuses
		// every wire GetSaveVersion refuses (SAVE_WIRE_REFUSED is above BUILD_NUMBER)
		mapSpawnData.savegameVersion = parms.description.GetSaveWire();
#else
		mapSpawnData.savegameVersion = parms.description.GetSaveVersion();
#endif
		mapSpawnData.savegameFile->ReadString( gamename );
		mapSpawnData.savegameFile->ReadString( mapname );

		//puncho start - R4 (review): the details read with THIS load go through the test the listed ones went through.
		// LoadGame ran CheckSaveLayers on the details cached when the saves were listed; a slot whose files were replaced
		// since then reached this point unchecked: an older build's save holds 16,384 rows a table where InitFromSaveGame
		// reads 32,768 (that load ended in heap corruption), and a save of another mod set stores other entityDef indices
		idStr loadedRefusal;
		const bool loadedRefused = !CheckSaveLayers( parms.description.descriptors, loadedRefusal );
		if( loadedRefused )
		{
			common->Warning( "Save is refused: %s (its files changed since the saves were listed)", loadedRefusal.c_str() );
		}
		//puncho end
#if defined( USE_SOUND_MIXER )
		//puncho start - DL3 r2 (AXDL3-1): a tagged payload's own wire follows its map name (idCommonLocal::SaveGame)
		const bool taggedPayload = ( gamename == TAGGED_SAVE_GAME_NAME );
		int payloadWire = 0;
		if( taggedPayload )
		{
			mapSpawnData.savegameFile->ReadInt( payloadWire );
		}
		//puncho end
		if( ( ( gamename != GAME_NAME ) && !taggedPayload ) || ( mapname.IsEmpty() ) || ( parms.description.GetSaveVersion() > BUILD_NUMBER ) || loadedRefused )	//puncho - R4 (review)
#else
		if( ( gamename != GAME_NAME ) || ( mapname.IsEmpty() ) || ( parms.description.GetSaveVersion() > BUILD_NUMBER ) || loadedRefused )	//puncho - R4 (review)
#endif
		{
			// if this isn't a savegame for the correct game, abort loadgame
			common->Warning( "Attempted to load an invalid savegame" );
		}
#if defined( USE_SOUND_MIXER )
		//puncho start - DL3 r2 (AXDL3-1): the payload's wire against the one the restore is given (the details'), before
		// any record. An overwrite renames the strings, the payload and the details one by one, so a stop between them,
		// or a rename that only warns, leaves one save's records beside another's details. A legacy payload holds no wire
		// and needs untagged details
		//puncho - DL3 r3 (AXDL3R-1): a crafted or damaged save may pair the mixer name with a legacy embedded wire matching the
		// details' wire and decode with the legacy codec
		else if( taggedPayload ? ( payloadWire != mapSpawnData.savegameVersion || !SaveWire_TaggedRecords( payloadWire ) ) : SaveWire_TaggedRecords( mapSpawnData.savegameVersion ) )
		{
			common->Warning( "Save '%s' is refused: its payload holds %s, its details save version %d (0x%08x); the two are from different saves (an overwrite stopped between its renames)%s",	//puncho - DL3 r3 (AXDL3R-1): the added %s appends the note below
							 parms.description.slotName.c_str(), taggedPayload ? va( "save version %d (0x%08x)", payloadWire, ( unsigned int )payloadWire ) :
							 "untagged records with no version", mapSpawnData.savegameVersion, ( unsigned int )mapSpawnData.savegameVersion,	//puncho - DL3 r3 (AXDL3R-1): that note, non-empty only for a mixer name with an untagged wire
							 //puncho - DL3 r3 (AXDL3R-1): the payload's name says a mixer save, its wire does not
							 ( taggedPayload && !SaveWire_TaggedRecords( payloadWire ) ) ? "; the payload's name says a mixer save but its wire is untagged" : "" );
		}
		//puncho end
#endif
		else
		{
			common->DPrintf( "loading savegame\n" );

			mapSpawnData.savegameFile->ReadBool( consoleUsed );
			consoleUsed = consoleUsed || com_allowConsole.GetBool();

			idMatchParameters matchParameters;
			matchParameters.numSlots = 1;
			matchParameters.gameMode = GAME_MODE_SINGLEPLAYER;
			matchParameters.gameMap = GAME_MAP_SINGLEPLAYER;
			matchParameters.mapName = mapname;
			matchParameters.serverInfo.ReadFromFileHandle( mapSpawnData.savegameFile );

			session->QuitMatchToTitle();
			if( WaitForSessionState( idSession::IDLE ) )
			{
				session->CreatePartyLobby( matchParameters );
				if( WaitForSessionState( idSession::PARTY_LOBBY ) )
				{
					session->CreateMatch( matchParameters );
					if( WaitForSessionState( idSession::GAME_LOBBY ) )
					{
						if( !PrepareMatchGameData( matchParameters ) )
						{
							// as below: left set, every later save and load was refused without a word until a restart
							mapSpawnData.savegameFile = NULL;
							mapSpawnData.stringTableFile = NULL;
							if( !saveInProgress )
							{
								saveFile.Clear( true );
								stringsFile.Clear( true );
							}
							return;
						}
						session->UpdateMatchParms( matchParameters );
						session->StartMatch();
						return;
					}
				}
			}
		}
	}
	// If we got here then we didn't actually load the save game for some reason
	mapSpawnData.savegameFile = NULL;
	mapSpawnData.stringTableFile = NULL;
	if( !saveInProgress )
	{
		saveFile.Clear( true );
		stringsFile.Clear( true );
	}
}

/*
========================
idCommonLocal::TriggerScreenWipe
========================
*/
void idCommonLocal::TriggerScreenWipe( const char* _wipeMaterial, bool hold )
{
	StartWipe( _wipeMaterial, hold );
	CompleteWipe();
	wipeForced = true;
	renderSystem->BeginAutomaticBackgroundSwaps( AUTORENDER_DEFAULTICON );
}

/*
========================
idCommonLocal::OnEnumerationCompleted
========================
*/
void idCommonLocal::OnEnumerationCompleted( idSaveLoadParms& parms )
{
	if( parms.GetError() == SAVEGAME_E_NONE )
	{
		game->Shell_UpdateSavedGames();
	}
}

/*
========================
idCommonLocal::OnDeleteCompleted
========================
*/
void idCommonLocal::OnDeleteCompleted( idSaveLoadParms& parms )
{
	if( parms.GetError() == SAVEGAME_E_NONE )
	{
		game->Shell_UpdateSavedGames();
	}
}

/*
===============
SaveGame_Complete_f
===============
*/
static void SaveGame_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex != 1 )
	{
		return;
	}
	if( session == NULL || session->GetSaveGameManager().IsWorking() )
	{
		return;
	}

	const saveGameDetailsList_t& sgdl = session->GetSaveGameManager().GetEnumeratedSavegames();
	idStr badgeStr;
	idStr descStr;
	char timeBuf[32];

	for( int i = 0; i < sgdl.Num(); i++ )
	{
		const idSaveGameDetails& details = sgdl[i];
		if( details.slotName.IsEmpty() )
		{
			continue;
		}

		if( details.damaged )
		{
			badgeStr = "[CORRUPT]";
		}
		else
		{
			badgeStr = details.GetMapName();
			if( badgeStr.IsEmpty() )
			{
				badgeStr = "[SAVE]";
			}
		}

		descStr = details.GetLocation();
		const time_t t = details.date;
		if( t > 0 )
		{
			struct tm tmBuf;
			memset( &tmBuf, 0, sizeof( tmBuf ) );
#if defined( _WIN32 )
			const bool validTime = ( localtime_s( &tmBuf, &t ) == 0 );
#else
			const bool validTime = ( localtime_r( &t, &tmBuf ) != NULL );
#endif
			if( validTime && strftime( timeBuf, sizeof( timeBuf ), "%Y-%m-%d %H:%M", &tmBuf ) > 0 )
			{
				if( !descStr.IsEmpty() )
				{
					descStr.Append( " | " );
				}
				descStr.Append( timeBuf );
			}
		}

		out.AddCandidate( details.slotName.c_str(), badgeStr.c_str(), descStr.IsEmpty() ? NULL : descStr.c_str(), CMD_CAND_NONE );
	}
}

/*
===============
LoadGame_f
===============
*/
CONSOLE_COMMAND_SHIP_EX( loadGame, CMD_FL_SYSTEM, "loads a game", SaveGame_Complete_f )
{
	console->Close();
	commonLocal.LoadGame( ( args.Argc() > 1 ) ? args.Argv( 1 ) : "quick" );
}

/*
===============
SaveGame_f
===============
*/
CONSOLE_COMMAND_SHIP_EX( saveGame, CMD_FL_SYSTEM, "saves a game", SaveGame_Complete_f )
{
	const char* savename = ( args.Argc() > 1 ) ? args.Argv( 1 ) : "quick";
	if( commonLocal.SaveGame( savename ) )
	{
		if( commonLocal.IsAsyncSaveInFlight() )
		{
			commonLocal.SetPendingSavedPrintName( savename );
		}
		else
		{
			common->Printf( "Saved: %s\n", savename );
		}
	}
}

/*
===============
DleReplaySave_f
===============
*/
#if defined( USE_SOUND_MIXER )
//puncho - DLE r3 (AXDLEBR-8): one posted hold run through the normal save entry: dle_replaySave's body, which the frame
// boundary now calls directly. A save still in the pipeline keeps the hold posted for the next frame, with no attempt
// limit and no command buffer, so an accepted save is never lost while the backend stays busy; any other refusal
// printed its reason and leaves the slot untouched
static void DleRunHeldSave( int id )
{
	idStr slot;
	const int consumed = ImGuiTools::SoundEditor::Instance().ConsumeHeldSave( id, slot );
	if( consumed == -1 )
	{
		common->Printf( "dle_replaySave %d: the sound editor posted no such save\n", id );
		return;
	}
	if( consumed == -2 )
	{
		common->Printf( "The held save %d was dropped: the world changed while it waited; its slot is untouched\n", id );
		return;
	}
	if( consumed == 0 )
	{
		common->Printf( "The held save of %d waits again for %s\n", id, ImGuiTools::SoundEditor::Instance().DirtyReason() );
		return;
	}

	//puncho - DLE2g (R-DLE-4): the draft resolved in the same world; the normal save entry revalidates the
	// rest, and on success the command prints the same Saved line as the saveGame command
	dleSaveRefusedBusy = false;
	if( commonLocal.SaveGame( slot ) )
	{
		if( commonLocal.IsAsyncSaveInFlight() )
		{
			commonLocal.SetPendingSavedPrintName( slot.c_str() );
		}
		else
		{
			common->Printf( "Saved: %s\n", slot.c_str() );
		}
		return;
	}

	//puncho - DLE r2 (AXDLEB-7): a save still in the pipeline: held again and replayed a frame later, at most 600 times;
	// any other refusal printed its reason above and leaves the slot untouched
	//puncho - DLE r3 (AXDLEBR-8): posted again for the frame boundary, for as long as the pipeline stays busy
	const int again = dleSaveRefusedBusy ? ImGuiTools::SoundEditor::Instance().RepostHeldSave( slot ) : -1;
	if( again > 0 )
	{
		return;
	}
	common->Printf( "The held save of %s was not written; its slot is untouched\n", slot.c_str() );
}

//puncho - DLE r3 (AXDLEBR-8): the frame boundary's replay (common_frame.cpp, after the frame's events and console
// commands, outside the game tic): the first hold the editor posted, one a frame, so a cfg's waits see it run and a
// second save finds the first one's pipeline instead of racing it
void DleRunPostedSaves()
{
	const int id = ImGuiTools::SoundEditor::Instance().FirstPostedSave();
	if( id > 0 )
	{
		DleRunHeldSave( id );
	}
}

//puncho - DLE2g (R-DLE-4): the editor posts this once both draft scopes resolved; DLE r2 (AXDLEB-7): it carries only a
// hold's bounded id, and runs only a hold the editor posted under it, in the world it was asked in, exactly once
//puncho - DLE r3 (AXDLEBR-8): the editor no longer posts it (the frame boundary runs its holds); a cfg or the console
// can still run a posted hold by id at once, and a made-up id still runs nothing
CONSOLE_COMMAND_SHIP( dle_replaySave, "runs a save the sound editor held while a draft was unsaved (posted by the editor)", NULL )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "usage: dle_replaySave <hold id>\n" );
		return;
	}
	DleRunHeldSave( atoi( args.Argv( 1 ) ) );
}
#endif

/*
==================
Common_Map_f

Restart the server on a different map
==================
*/
CONSOLE_COMMAND_SHIP( map, "loads a map", idCmdSystem::ArgCompletion_MapName )
{
	commonLocal.StartNewGame( args.Argv( 1 ), false, GAME_MODE_SINGLEPLAYER );
}

/*
==================
Common_RestartMap_f
==================
*/
CONSOLE_COMMAND_SHIP( restartMap, "restarts the current map", NULL )
{
	if( g_demoMode.GetBool() )
	{
		cmdSystem->AppendCommandText( va( "devmap %s %d\n", commonLocal.GetCurrentMapName(), 0 ) );
	}
}

/*
==================
Common_DevMap_f

Restart the server on a different map in developer mode
==================
*/
CONSOLE_COMMAND_SHIP( devmap, "loads a map in developer mode", idCmdSystem::ArgCompletion_MapName )
{
	commonLocal.StartNewGame( args.Argv( 1 ), true, GAME_MODE_SINGLEPLAYER );
}

/*
==================
Common_NetMap_f

Restart the server on a different map in multiplayer mode
==================
*/
CONSOLE_COMMAND_SHIP( netmap, "loads a map in multiplayer mode", idCmdSystem::ArgCompletion_MapName )
{
	int gameMode = 0; // Default to deathmatch
	if( args.Argc() > 2 )
	{
		gameMode = atoi( args.Argv( 2 ) );
	}
	commonLocal.StartNewGame( args.Argv( 1 ), true, gameMode );
}

/*
==================
Common_TestMap_f
==================
*/
CONSOLE_COMMAND( testmap, "tests a map", idCmdSystem::ArgCompletion_MapName )
{
	idStr map, string;
	bool noAAS = false;
	bool keepView = false;
	bool bake = false;	//puncho - SB1a (R-SB1a-36)
	for( int i = 2; i < args.Argc(); i++ )
	{
		if( idStr::Icmp( args.Argv( i ), "noAAS" ) == 0 )
		{
			noAAS = true;
		}
		else if( idStr::Icmp( args.Argv( i ), "keepView" ) == 0 )
		{
			keepView = true;
		}
		else if( idStr::Icmp( args.Argv( i ), "bake" ) == 0 ) //puncho - SB1a (R-SB1a-36)
		{
			bake = true;
		}
		else
		{
			common->Printf( "usage: testmap <map> [noAAS] [keepView] [bake]\n" ); //puncho - SB1a (R-SB1a-36)
			return;
		}
	}

	map = args.Argv( 1 );
	if( !map.Length() )
	{
		return;
	}
	map.StripFileExtension();

	if( common->IsMultiplayer() )
	{
		common->Warning( "testmap is single-player only" );
		return;
	}
	cvarSystem->SetCVarString( "g_testSpawnView", "" );
	if( keepView )
	{
		cmdSystem->BufferCommandText( CMD_EXEC_NOW, "saveTestView" );
	}

	cmdSystem->BufferCommandText( CMD_EXEC_NOW, "disconnect" );

	//puncho - SB1a (R-SB1a-36): the edit loop pays Stage A only and the map sounds as today; bake runs the fast bake
	sprintf( string, "dmap %s%s maps/%s.map", noAAS ? "noAAS " : "", bake ? "acousticFast" : "noAcousticBake", map.c_str() );
	cmdSystem->BufferCommandText( CMD_EXEC_NOW, string );

	sprintf( string, "devmap %s", map.c_str() );
	cmdSystem->BufferCommandText( CMD_EXEC_NOW, string );
}


/*
==================
Common_TestMap_f

// TODO finish this
==================
*/
#if 0
CONSOLE_COMMAND( bakemap, "loads a map and bakes environment probes", idCmdSystem::ArgCompletion_MapName )
{
	idStr map, string;

	map = args.Argv( 1 );
	if( !map.Length() )
	{
		return;
	}
	map.StripFileExtension();

	cmdSystem->BufferCommandText( CMD_EXEC_NOW, "disconnect" );

	sprintf( string, "devmap %s.map", map.c_str() );
	cmdSystem->BufferCommandText( CMD_EXEC_NOW, string );

	sprintf( string, "bakeEnvironmentProbes" );
	cmdSystem->BufferCommandText( CMD_EXEC_NOW, string );
}
#endif

CONSOLE_COMMAND( comparePreload, "compare two maps' shared cooked asset manifests", idCmdSystem::ArgCompletion_MapName )
{
	if( args.Argc() != 3 )
	{
		common->Printf( "usage: comparePreload <map-a> <map-b>\n" );
		return;
	}
	idPreloadManifest a, b;
	idStr nameA, nameB;
	idCommon::PreloadManifestName( args.Argv( 1 ), nameA );
	idCommon::PreloadManifestName( args.Argv( 2 ), nameB );
	if( !a.LoadManifest( nameA ) || !b.LoadManifest( nameB ) )
	{
		common->Warning( "comparePreload: missing manifest" );
		return;
	}
	int shared[3] = {};
	uint64 bytes[3] = {};
	for( int i = 0; i < a.NumResources(); i++ )
	{
		const preloadEntry_s& entry = a.GetPreloadByIndex( i );
		if( entry.resType < PRELOAD_IMAGE || entry.resType > PRELOAD_SAMPLE )
		{
			continue;
		}
		for( int j = 0; j < b.NumResources(); j++ )
		{
			const preloadEntry_s& other = b.GetPreloadByIndex( j );
			if( entry.resType != other.resType || entry.resourceName.Icmp( other.resourceName ) != 0 || ( entry.resType == PRELOAD_IMAGE && !( entry.imgData == other.imgData ) ) )
			{
				continue;
			}
			idStr path;
			if( entry.resType == PRELOAD_IMAGE )
			{
				idStr generated = entry.resourceName;
				idImage::GetGeneratedName( generated, ( textureUsage_t )entry.imgData.usage, ( cubeFiles_t )entry.imgData.cubeMap );
				path = "generated/images/";
				path += generated;
				path += ".bimage";
				path.Replace( "(", "/" );
				path.Replace( ",", "/" );
				path.Replace( ")", "" );
				path.Replace( " ", "" );
			}
			else if( entry.resType == PRELOAD_MODEL )
			{
				path = "generated/rendermodels/";
				path += entry.resourceName;
				idStr extension;
				path.ExtractFileExtension( extension );
				path.SetFileExtension( va( "b%s", extension.c_str() ) );
			}
			else
			{
				path = "generated/";
				path += entry.resourceName;
				path.SetFileExtension( "idwav" );
			}
			resolvedFile_t source;
			const uint64 size = fileSystem->LocateFile( path, source, FSFLAG_SEARCH_DIRS ) ? source.length : 0;
			shared[entry.resType]++;
			bytes[entry.resType] += size;
			common->Printf( "PRELOAD shared type=%d cooked_bytes=%llu %s\n", entry.resType, ( unsigned long long )size, entry.resourceName.c_str() );
			break;
		}
	}
	for( int type = 0; type < 3; type++ )
	{
		common->Printf( "PRELOAD type=%d shared=%d cooked_bytes=%llu\n", type, shared[type], ( unsigned long long )bytes[type] );
	}
}

// These states are engine-owned; the game thread only supplies the committed command.
// 0 idle, 1 host draining, 2 host arrival, 3 client waiting/loading.
bool idCommonLocal::PrepareMatchGameData( idMatchParameters& parms )
{
	const int bytes = game->WriteMatchGameData( parms.mapName, parms.gameData, MAX_MATCH_GAME_DATA );
	if( bytes < 0 || bytes > MAX_MATCH_GAME_DATA )
	{
		Warning( "map load refused: game recipe exceeds %d bytes", MAX_MATCH_GAME_DATA );
		return false;
	}
	parms.gameDataSize = bytes;
	parms.gameDataValid = true;
	if( net_coopTransitions.GetBool() && parms.numSlots > 1 )
	{
		parms.matchFlags |= MATCH_REQUIRE_PARTY_LOBBY;
	}
	return true;
}

bool idCommonLocal::BeginCoopTransition( const char* map )
{
	idLobbyBase& lobby = session->GetActingGameStateLobbyBase();
	if( !net_coopTransitions.GetBool() || !lobby.IsHost() || loadTransition != 0 )
	{
		return false;
	}
	if( !( session->GetGameLobbyBase().GetMatchParms().matchFlags & MATCH_REQUIRE_PARTY_LOBBY ) )
	{
		Warning( "co-op transition requires a match hosted with net_coopTransitions 1" );
		return false;
	}
	if( transitionSequence == 65535 )
	{
		Warning( "transition sequence exhausted; start a new match" );
		return false;
	}
	idStr::Copynz( transitionMap, map, sizeof( transitionMap ) );
	BeginTransitionTimeline( "coop" );
	transitionSequence++;
	game->BroadcastMapTransition( transitionSequence, transitionMap );
	lobby.BeginTransitionHold();
	loadTransition = 1;
	loadTransitionTime = Sys_Milliseconds();
	transitionLoaded = false;
	mapSpawnData.gameDriven = true;
	mapSpawnData.worldTimeBase = game->GetWorldTime();
	transitionLoadStartTime = loadTransitionTime;
	StartWipe( "wipeMaterial", true );
	Printf( "transition_drain seq=%u map=%s\n", transitionSequence, transitionMap );
	return true;
}

void idCommonLocal::NotifyMapTransition( unsigned short sequence, const char* map )
{
	if( !IsClient() )
	{
		return;
	}
	if( sequence <= transitionLastAccepted )
	{
		Printf( "transition_stale_seq=%u last=%u\n", sequence, transitionLastAccepted );
		return;
	}
	if( !map[0] || idStr::Length( map ) > 63 || strstr( map, ".." ) != NULL )
	{
		return;
	}
	BeginTransitionTimeline( "coop" );
	transitionLastAccepted = sequence;
	idStr::Copynz( transitionMap, map, sizeof( transitionMap ) );
	loadTransition = 3;
	loadTransitionTime = Sys_Milliseconds();
	transitionLoaded = false;
	transitionArrivalSnapshotTime = -1;
	mapSpawnData.gameDriven = true;
	transitionLoadStartTime = loadTransitionTime;
	Prefetch_Request( map );
	StartWipe( "wipeMaterial", true );
	Printf( "transition_pending seq=%u map=%s\n", sequence, map );
}

void idCommonLocal::PumpMapTransition()
{
	if( loadTransition == 0 )
	{
		return;
	}
	idLobbyBase& lobby = session->GetActingGameStateLobbyBase();
	const int elapsed = Sys_Milliseconds() - loadTransitionTime;
	if( loadTransition == 1 && lobby.TransitionDrainReady( elapsed >= net_transitionAckMs.GetInteger() ) )
	{
		idMatchParameters parms = session->GetGameLobbyBase().GetMatchParms();
		parms.mapName = transitionMap;
		if( !PrepareMatchGameData( parms ) )
		{
			LeaveGame();
			return;
		}
		transitionTimelineNetUs += ( uint64 )elapsed * 1000;
		session->EndMatch();
		session->UpdateMatchParms( parms );
		loadTransition = 2;
		loadTransitionTime = Sys_Milliseconds();
		session->StartMatch();
		Printf( "transition_loading seq=%u\n", transitionSequence );
	}
	else if( loadTransition == 2 && transitionLoaded && lobby.TransitionArrivalReady( elapsed >= net_transitionArriveMs.GetInteger() ) )
	{
		transitionTimelineNetUs += ( uint64 )elapsed * 1000;
		mapSpawnData.gameDriven = true;
		StartWipe( "wipe2Material" );
		// StartWipe captures a Draw: keep the arrival hold until its new deadline exists.
		loadTransition = 0;
		mapSpawnData.gameDriven = false;
		Printf( "transition_release seq=%u\n", transitionSequence );
	}
	else if( loadTransition == 3 )
	{
		const int hostPeer = lobby.PeerIndexForHost();
		if( transitionLoaded && ( hostPeer < 0 || lobby.IsPeerDisconnected( hostPeer ) ) )
		{
			Warning( "transition host disconnected or refused load seq=%u", transitionLastAccepted );
			LeaveGame();
			return;
		}
		// The game's interpolation endpoints can still belong to the previous map.
		// Common's snapshot state is reset per load; latch only a processed new-map snapshot.
		if( transitionLoaded && session->GetState() == idSession::INGAME && readSnapshotIndex > 0 && transitionArrivalSnapshotTime < 0 )
		{
			transitionArrivalSnapshotTime = snapCurrent.serverTime;
			Printf( "transition_client_baseline seq=%u snapshot_ms=%d\n", transitionLastAccepted, transitionArrivalSnapshotTime );
		}
		if( transitionLoaded && session->GetState() == idSession::INGAME && transitionArrivalSnapshotTime >= 0 && snapCurrent.serverTime > transitionArrivalSnapshotTime )
		{
			mapSpawnData.gameDriven = true;
			StartWipe( "wipe2Material" );
			loadTransition = 0;
			mapSpawnData.gameDriven = false;
			Printf( "transition_client_arrived seq=%u\n", transitionLastAccepted );
		}
		else if( elapsed >= ( transitionLoaded ? net_transitionArriveMs.GetInteger() : net_transitionWaitMs.GetInteger() ) )
		{
			Warning( "transition client wait timeout seq=%u loaded=%d session=%d snapshots=%d/%d snapshot_ms=%d baseline_ms=%d", transitionLastAccepted, transitionLoaded, ( int )session->GetState(), readSnapshotIndex, writeSnapshotIndex, snapCurrent.serverTime, transitionArrivalSnapshotTime );
			LeaveGame();
		}
	}
}

void idCommonLocal::ListTransitionNetwork() const
{
	common->Printf( "transition network state=%d seq=%u accepted=%u loaded=%d map=%s elapsed=%d\n", loadTransition, transitionSequence, transitionLastAccepted, transitionLoaded, transitionMap, loadTransition != 0 ? Sys_Milliseconds() - loadTransitionTime : 0 );
}

void idCommonLocal::ReportTransitionMetric( transitionMetric_t metric, uint64 value )
{
	if( metric >= 0 && metric < TRANSITION_METRIC_COUNT )
	{
		transitionMetrics[metric] = value;
	}
}

void idCommonLocal::BeginTransitionTimeline( const char* kind )
{
	const uint64 carry = transitionMetrics[TRANSITION_CARRY_US];
	memset( transitionMetrics, 0, sizeof( transitionMetrics ) );
	if( idStr::Cmp( kind, "newgame" ) != 0 )
	{
		transitionMetrics[TRANSITION_CARRY_US] = carry;
	}
	transitionTimelineStart = Sys_Microseconds();
	transitionLoadStartTime = Sys_Milliseconds();
	transitionTimelineDraw = 0;
	transitionTimelineArmed = false;
	transitionTimelineWipeMs = 0;
	transitionTimelineNetUs = 0;
	idStr::Copynz( transitionTimelineKind, kind, sizeof( transitionTimelineKind ) );
	idStr::Copynz( transitionTimelineFrom, currentMapName, sizeof( transitionTimelineFrom ) );
}

void idCommonLocal::RecordTransitionDraw()
{
	// Called by Draw; consumed only after the game/draw thread joins.
	if( transitionTimelineArmed && transitionTimelineDraw == 0 && mapSpawned && loadTransition == 0 && !wipeHold && Sys_Milliseconds() >= wipeStopTime )
	{
		transitionTimelineDraw = Sys_Microseconds();
	}
}

void idCommonLocal::FlushTransitionTimeline()
{
	if( transitionTimelineDraw == 0 || transitionTimelineStart == 0 )
	{
		return;
	}
	const double hitch = ( transitionTimelineDraw - transitionTimelineStart ) * 0.001;
	Printf( "TRANSITION_READY kind=%s map=%s hitch_ms=%.3f wipe_ms=%d pf_hit=%llu\n", transitionTimelineKind, currentMapName.c_str(), hitch, transitionTimelineWipeMs, ( unsigned long long )transitionMetrics[TRANSITION_PF_HIT] );
	const char* name = com_transitionTimelineLog.GetString();
	if( name[0] && ValidDiagnosticName( name ) )
	{
		char path[160];
		idStr::snPrintf( path, sizeof( path ), "loadtimeline/%s.csv", name );
		idFile* file = fileSystem->OpenFileAppend( path, true, "fs_savepath" );
		if( file != NULL )
		{
			if( file->Length() == 0 )
			{
				file->Printf( "build,run,from,to,kind,prefetched,levelKeep,strip,hitch_ms,session_ms,wipe_ms,unload_ms,purge_ms,loadgui_ms,preload_ms,proc_ms,mapfile_ms,cm_ms,pvs_ms,aas_ms,script_ms,spawn_ms,carry_ms,netwait_ms,frame1_ms,img_ms,model_ms,model_buf_ms,static_up_ms,snd_ms,gui_ms,settle_ms,save_ms,inter_landing_ms,inter_ms,tail_ms,read_kb,img_up_kb,static_up_kb,img_loaded,img_kept,img_purged,model_loaded,model_kept,snd_loaded,snd_kept,decl_parsed,pf_hit,pf_miss,pf_kb,rss_kb\n" );
			}
			uint64 readBytes = 0;
			int64 imageBytes = 0, staticBytes = 0;
			for( int i = 0; i < LOAD_PHASE_COUNT; i++ )
			{
				readBytes += loadRows[i].readBytes;
				imageBytes += Max( ( int64 )0, loadRows[i].imageBytes );
				staticBytes += Max( ( int64 )0, loadRows[i].vertexBytes + loadRows[i].indexBytes );
			}
			long rssKB = -1;
#if defined( __linux__ )
			FILE* statm = fopen( "/proc/self/statm", "r" );
			if( statm != NULL )
			{
				unsigned long totalPages, residentPages;
				if( fscanf( statm, "%lu %lu", &totalPages, &residentPages ) == 2 )
				{
					rssKB = residentPages * ( sysconf( _SC_PAGESIZE ) / 1024 );
				}
				fclose( statm );
			}
#endif
			file->Printf( "%d,%d,%s,%s,%s,%d,%d,%d", BUILD_NUMBER, loadIndex, transitionTimelineFrom, currentMapName.c_str(), transitionTimelineKind, transitionMetrics[TRANSITION_PF_HIT] != 0, com_levelKeep.GetInteger(), com_transitionStrip.GetInteger() );
			const double values[] = {
				hitch, loadRows[LOAD_SESSION].us * .001, ( double )transitionTimelineWipeMs,
				loadRows[LOAD_UNLOAD].us * .001, loadRows[LOAD_PURGE].us * .001, loadRows[LOAD_LOADGUI].us * .001,
				loadRows[LOAD_PRELOAD].us * .001, loadRows[LOAD_RENDER_WORLD].us * .001, loadRows[LOAD_MAP_PARSE].us * .001,
				loadRows[LOAD_CM].us * .001, loadRows[LOAD_PVS].us * .001, loadRows[LOAD_AAS].us * .001,
				loadRows[LOAD_SCRIPT].us * .001, loadRows[LOAD_SPAWN].us * .001,
				transitionMetrics[TRANSITION_CARRY_US] * .001, transitionTimelineNetUs * .001,
				loadRows[LOAD_FIRST_FRAME].us * .001, transitionMetrics[TRANSITION_IMAGE_US] * .001,
				transitionMetrics[TRANSITION_MODEL_US] * .001, transitionMetrics[TRANSITION_MODEL_BUFFER_US] * .001,
				transitionMetrics[TRANSITION_STATIC_UPLOAD_US] * .001, transitionMetrics[TRANSITION_SOUND_US] * .001,
				transitionMetrics[TRANSITION_GUI_US] * .001, loadRows[LOAD_SETTLE].us * .001,
				loadRows[LOAD_AUTOSAVE].us * .001, transitionMetrics[TRANSITION_INTER_LANDING_US] * .001,
				transitionMetrics[TRANSITION_INTER_TOTAL_US] * .001, loadRows[LOAD_FINISH].us * .001,
				readBytes / 1024.0, imageBytes / 1024.0, staticBytes / 1024.0,
				( double )levelCacheStats[0].loaded, ( double )levelCacheStats[0].kept, ( double )levelCacheStats[0].purged,
				( double )levelCacheStats[1].loaded, ( double )levelCacheStats[1].kept,
				( double )levelCacheStats[2].loaded, ( double )levelCacheStats[2].kept,
				( double )transitionMetrics[TRANSITION_DECL_PARSED], ( double )transitionMetrics[TRANSITION_PF_HIT],
				( double )transitionMetrics[TRANSITION_PF_MISS], ( double )transitionMetrics[TRANSITION_PF_KB], ( double )rssKB
			};
			for( int i = 0; i < ( int )( sizeof( values ) / sizeof( values[0] ) ); i++ )
			{
				file->Printf( ",%.3f", values[i] );
			}
			file->Printf( "\n" );
			fileSystem->CloseFile( file );
		}
	}
	transitionTimelineStart = transitionTimelineDraw = 0;
	transitionTimelineArmed = false;
}
