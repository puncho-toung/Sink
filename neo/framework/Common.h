/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2025 Robert Beckebans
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

#ifndef __COMMON_H__
#define __COMMON_H__

#include <atomic>

/*
==============================================================

  Common

==============================================================
*/

enum loadPhase_t
{
	LOAD_MOVE,
	LOAD_BEGIN,
	LOAD_UNLOAD,
	LOAD_PURGE,
	LOAD_LOADGUI,
	LOAD_PRELOAD,
	LOAD_RENDER_WORLD,
	LOAD_MAP_PARSE,
	LOAD_CM,
	LOAD_GAME_INIT,
	LOAD_PVS,
	LOAD_AAS,
	LOAD_MEDIA,
	LOAD_SCRIPT,
	LOAD_SPAWN,
	LOAD_POST_SPAWN,
	LOAD_RESTORE,
	LOAD_SESSION,
	LOAD_FIRST_FRAME,
	LOAD_END_RENDER,
	LOAD_END_SOUND,
	LOAD_END_DECL,
	LOAD_END_UI,
	LOAD_END_FS,
	LOAD_SETTLE,
	LOAD_AUTOSAVE,
	LOAD_INTERACTIONS,
	LOAD_FINISH,
	LOAD_ACOUSTICS,		//puncho - SB3 (R-SB3-20): last, so no older row index moves
	LOAD_PHASE_COUNT
};

// the MAP rows of com_showFPS 5 and listMap (idCommon::FormatMapRows)
const int MAP_STAT_ROWS			= 6;
const int MAP_STAT_ROW_CHARS	= 256;

//puncho - P2b.0.4b: load and free spans, after the phase rows in loadtimeline/<name>_spans.csv. Inclusive: IMG_* nest in
// RW_PROC, LIGHTGRID_IMAGES, PROBE_DEFS only outside a level load (inside one, images wait for END_RENDER); FREE_RW nests in
// RW_PROC (InitFromMap frees the old world), FREE_AAS in AAS_<type> (Init frees the old file). Sum spans that do not nest
enum loadSpan_t
{
	SPAN_RW_PROC,
	SPAN_LIGHTGRID_FILE,
	SPAN_LIGHTGRID_IMAGES,
	SPAN_PROBE_DEFS,
	SPAN_IMG_GRID,
	SPAN_IMG_PROBE,
	SPAN_IMG_GEN,
	SPAN_IMG_MAT,
	SPAN_MDL_LOAD,
	SPAN_AAS_0,			// one per aas_types entry, named AAS_<type> by LoadSpanName; a ninth type has no span
	SPAN_AAS_1,
	SPAN_AAS_2,
	SPAN_AAS_3,
	SPAN_AAS_4,
	SPAN_AAS_5,
	SPAN_AAS_6,
	SPAN_AAS_7,
	SPAN_REC_MAPCRC,
	SPAN_REC_ENTCRC,
	SPAN_FREE_RW,
	SPAN_FREE_IMG,
	SPAN_FREE_STATIC,
	SPAN_FREE_CM,
	SPAN_FREE_AAS,
	SPAN_FREE_ENTS,
	SPAN_ENTITY_TABLE,	//puncho - P2b.2.1a: the hot table's clears and its restore rebuild (EntityHot.h)
	LOAD_SPAN_COUNT
};

bool ValidDiagnosticName( const char* name );

//puncho - Optick capture commands ( OptickCapture.cpp ): optickStart, optickStop, optickCapture, com_optickCaptureOnMap
void OptickCapture_Frame( const bool mapSpawned, const bool pauseGame );
void OptickCapture_MapLoaded();
void OptickCapture_Shutdown();

extern idCVar com_engineHz;
extern float com_engineHz_latched;
extern const int64 com_engineHz_numerator;
extern int64 com_engineHz_denominator;

// Returns the msec the frame starts on
ID_INLINE int FRAME_TO_MSEC( int64 frame )
{
	return ( int )( ( frame * com_engineHz_numerator ) / com_engineHz_denominator );
}
// Rounds DOWN to the nearest frame
ID_INLINE int MSEC_TO_FRAME_FLOOR( int msec )
{
	return ( int )( ( ( ( int64 )msec * com_engineHz_denominator ) + ( com_engineHz_denominator - 1 ) ) / com_engineHz_numerator );
}
// Rounds UP to the nearest frame
ID_INLINE int MSEC_TO_FRAME_CEIL( int msec )
{
	return ( int )( ( ( ( int64 )msec * com_engineHz_denominator ) + ( com_engineHz_numerator - 1 ) ) / com_engineHz_numerator );
}
// Aligns msec so it starts on a frame bondary
ID_INLINE int MSEC_ALIGN_TO_FRAME( int msec )
{
	return FRAME_TO_MSEC( MSEC_TO_FRAME_CEIL( msec ) );
}

class idGame;
class idEntity;
class idRenderWorld;
class idSoundWorld;
class idSession;
class idCommonDialog;
class idUserInterface;
class idSaveLoadParms;
class idMatchParameters;

struct lobbyConnectInfo_t;

ID_INLINE void BeginProfileNamedEventColor( uint32 color, VERIFY_FORMAT_STRING const char* szName )
{
}
ID_INLINE void EndProfileNamedEvent()
{
}

ID_INLINE void BeginProfileNamedEvent( VERIFY_FORMAT_STRING const char* szName )
{
	BeginProfileNamedEventColor( ( uint32 ) 0xFF00FF00, szName );
}

class idScopedProfileEvent
{
public:
	idScopedProfileEvent( const char* name )
	{
		BeginProfileNamedEvent( name );
	}
	~idScopedProfileEvent()
	{
		EndProfileNamedEvent();
	}
};

#if USE_OPTICK
	#define SCOPED_PROFILE_EVENT( x ) OPTICK_EVENT( x )
#else
	#define SCOPED_PROFILE_EVENT( x ) idScopedProfileEvent scopedProfileEvent_##__LINE__( x )
#endif

//puncho start
// Per-light profiling helpers (plan: claudespace/plans/optick-*-profiling-plan.md, D8).
// idlib/precompiled.h includes this header before libs/optick/optick.h, so the helper below
// needs the include itself (optick.h has #pragma once).
#include "../libs/optick/optick.h"

#if USE_OPTICK
	typedef ::Optick::EventDescription profileDesc_t;

	// function-local static description (OPTICK_FUNC gives C2457 at namespace scope); C++11 thread-safe init
	#define PROFILE_STATIC_DESC( var, name, category ) \
		static profileDesc_t* const var = ::Optick::CreateDescription( OPTICK_FUNC, __FILE__, __LINE__, name, category )
	#define SCOPED_PROFILE_EVENT_DESC( desc )		::Optick::Event OPTICK_CONCAT( profEvent_, __LINE__ )( *( desc ) )
	// one per source line, always inside braces (expands to a static plus three statements)
	#define PROFILE_EVENT_TAG( name, ... )			OPTICK_TAG( name, __VA_ARGS__ )

	// CPU scope plus GPU scope on the current OPTICK_GPU_CONTEXT; either description may be NULL.
	// Mirrors OPTICK_GPU_EVENT, which also uses separate CPU and GPU descriptions (optick.h:1090-1093).
	// Construct after the pass's OPTICK_GPU_CONTEXT, in the same or an inner scope; do not close or
	// reopen the command list while it lives (without a context the GPU query dereferences a NULL
	// command list during a capture, optick.h:794, optick_gpu.d3d12.cpp:243).
	// Accepted exception to the AGENTS.md "no RAII on the hot path" rule, like idScopedProfileEvent.
	class idOptionalGpuProfileScope
	{
	public:
		idOptionalGpuProfileScope( const profileDesc_t* cpuDesc, const profileDesc_t* gpuDesc ) : cpuData( NULL ), gpuData( NULL )
		{
			// Start returns NULL when no capture is running or the thread is not registered
			if( cpuDesc != NULL )
			{
				cpuData = ::Optick::Event::Start( *cpuDesc );
			}
			if( gpuDesc != NULL )
			{
				gpuData = ::Optick::GPUEvent::Start( *gpuDesc );
			}
		}

		~idOptionalGpuProfileScope()
		{
			if( gpuData != NULL )
			{
				::Optick::GPUEvent::Stop( *gpuData );
			}
			if( cpuData != NULL )
			{
				::Optick::Event::Stop( *cpuData );
			}
		}

		idOptionalGpuProfileScope( const idOptionalGpuProfileScope& ) = delete;
		idOptionalGpuProfileScope& operator=( const idOptionalGpuProfileScope& ) = delete;

	private:
		::Optick::EventData*	cpuData;
		::Optick::EventData*	gpuData;
	};
#else
	struct profileDesc_t
	{
	};

	// still declares the variable so call sites can pass it to idOptionalGpuProfileScope
	#define PROFILE_STATIC_DESC( var, name, category )	static profileDesc_t* const var = NULL
	#define SCOPED_PROFILE_EVENT_DESC( desc )
	#define PROFILE_EVENT_TAG( name, ... )

	class idOptionalGpuProfileScope
	{
	public:
		idOptionalGpuProfileScope( const profileDesc_t*, const profileDesc_t* ) {}
	};
#endif
//puncho end

ID_INLINE bool BeginTraceRecording( const char* szName )
{
	return false;
}

ID_INLINE bool EndTraceRecording()
{
	return false;
}

typedef enum
{
	EDITOR_NONE					= 0,
	EDITOR_GUI					= BIT( 1 ),
	EDITOR_DEBUGGER				= BIT( 2 ),
	EDITOR_SCRIPT				= BIT( 3 ),
	EDITOR_LIGHT				= BIT( 4 ),
	EDITOR_SOUND				= BIT( 5 ),
	EDITOR_DECL					= BIT( 6 ),
	EDITOR_AF					= BIT( 7 ),
	EDITOR_PARTICLE				= BIT( 8 ),
	EDITOR_PDA					= BIT( 9 ),
	EDITOR_AAS					= BIT( 10 ),
	EDITOR_MATERIAL				= BIT( 11 ),
	EDITOR_EXPORTDEFS			= BIT( 12 ), // RB
	EDITOR_DMAP					= BIT( 13 ), // set while the in-engine dmap runs
} toolFlag_t;

#define STRTABLE_ID				"#str_"
#define STRTABLE_ID_LENGTH		5

extern idCVar		com_version;
extern idCVar		com_developer;
extern idCVar		com_allowConsole;
extern idCVar		com_speeds;
extern idCVar		com_showFPS;
extern idCVar		com_showMemoryUsage;
extern idCVar		com_updateLoadSize;
extern idCVar		com_productionMode;

extern int			com_editors;			// currently opened editor(s)
struct MemInfo_t
{
	idStr			filebase;

	int				total;
	int				assetTotals;

	// memory manager totals
	int				memoryManagerTotal;

	// subsystem totals
	int				gameSubsystemTotal;
	int				renderSubsystemTotal;

	// asset totals
	int				imageAssetsTotal;
	int				modelAssetsTotal;
	int				soundAssetsTotal;
};

struct mpMap_t
{
	mpMap_t& operator=( mpMap_t&& src ) = default;

	void operator=( const mpMap_t& src )
	{
		mapFile = src.mapFile;
		mapName = src.mapName;
		supportedModes = src.supportedModes;
	}

	idStr			mapFile;
	idStr			mapName;
	uint32			supportedModes;
};

static const int	MAX_LOGGED_STATS = 60 * 120;		// log every half second

// RB begin
#if defined(USE_DOOMCLASSIC)
enum currentGame_t
{
	DOOM_CLASSIC,
	DOOM2_CLASSIC,
	DOOM3_BFG
};
#endif
// RB end

enum transitionMetric_t
{
	TRANSITION_IMAGE_US, TRANSITION_MODEL_US, TRANSITION_MODEL_BUFFER_US,
	TRANSITION_STATIC_UPLOAD_US, TRANSITION_SOUND_US, TRANSITION_GUI_US,
	TRANSITION_CARRY_US, TRANSITION_INTER_LANDING_US, TRANSITION_INTER_TOTAL_US,
	TRANSITION_DECL_PARSED, TRANSITION_PF_HIT, TRANSITION_PF_MISS, TRANSITION_PF_KB,
	TRANSITION_METRIC_COUNT
};

class idCommon
{
public:
	virtual bool IsSaveGameLoad() const { return false; }
	virtual bool IsGameDrivenLoad() const { return false; }
	virtual void PrefetchMap( const char* name ) {}
	virtual void ReportTransitionMetric( transitionMetric_t metric, uint64 value ) {}
	virtual void ListTransitionNetwork() const {}
	virtual void NotifyMapTransition( unsigned short sequence, const char* map ) {}
	virtual bool IsTransitionDraining() const { return false; }	//puncho - transitions (stage 3 review): the host still runs the departure map
	virtual int LevelKeepGrace() const { return 0; }
	virtual bool IsLevelAssetPinned( int type, const char* name, int filter = -1, int repeat = -1, int usage = -1, int cubeMap = -1 ) const { return false; }
	virtual void ReportLevelCache( int manager, int loaded, int kept, int purged, int pinned, int64 bytes ) {}
	static void PreloadManifestName( const char* map, idStr& result );

	virtual						~idCommon() {}

	virtual void				LoadPhase( loadPhase_t phase ) {}
	virtual void				LoadSpanAdd( loadSpan_t span, uint64 us, int64 readBytes, int64 readUs, int64 imageBytes, int64 pacifierUs ) {}
	virtual void				LoadSpanName( loadSpan_t span, const char* name ) {}
	//puncho start - P2b.1.6: com_levelKeep as set, for the game and the sound system (LevelKeepGrace is the load-gated grace)
	virtual int					GetLevelKeep() const { return 0; }
	// the MAP rows of com_showFPS 5 and listMap, high[i] true when row i is near a cap; this default writes empty rows,
	// all false
	virtual void				FormatMapRows( char rows[MAP_STAT_ROWS][MAP_STAT_ROW_CHARS], bool high[MAP_STAT_ROWS] ) const
	{
		for( int i = 0; i < MAP_STAT_ROWS; i++ )
		{
			rows[i][0] = '\0';
			high[i] = false;
		}
	}
	//puncho end

	// Initialize everything.
	// if the OS allows, pass argc/argv directly (without executable name)
	// otherwise pass the command line in a single string (without executable name)
	virtual void				Init( int argc, const char* const* argv, const char* cmdline ) = 0;

	// Shuts down everything.
	virtual void				Shutdown() = 0;
	virtual bool				IsShuttingDown() const = 0;

	virtual	void				CreateMainMenu() = 0;

	// Shuts down everything.
	virtual void				Quit() = 0;

	// Returns true if common initialization is complete.
	virtual bool				IsInitialized() const = 0;

	// Called repeatedly as the foreground thread for rendering and game logic.
	virtual void				Frame() = 0;

	// DG: added possibility to *not* release mouse in UpdateScreen(), it fucks up the view angle for screenshots
	// Redraws the screen, handling games, guis, console, etc
	// in a modal manner outside the normal frame loop
	virtual void				UpdateScreen( bool captureToImage, bool releaseMouse = true ) = 0;
	// DG end

	virtual void				UpdateLevelLoadPacifier() = 0;
	// RB begin
	virtual void				LoadPacifierInfo( VERIFY_FORMAT_STRING const char* fmt, ... ) = 0;
	virtual void				LoadPacifierProgressTotal( int total ) = 0;
	virtual void				LoadPacifierProgressIncrement( int step ) = 0;
	virtual bool				LoadPacifierRunning() = 0;
	// RB end

	// Checks for and removes command line "+set var arg" constructs.
	// If match is NULL, all set commands will be executed, otherwise
	// only a set with the exact name.
	virtual void				StartupVariable( const char* match ) = 0;

	// Initializes a tool with the given dictionary.
	virtual void				InitTool( const toolFlag_t tool, const idDict* dict, idEntity* entity ) = 0;

	// Begins redirection of console output to the given buffer.
	virtual void				BeginRedirect( char* buffer, int buffersize, void ( *flush )( const char* ) ) = 0;

	// Stops redirection of console output.
	virtual void				EndRedirect() = 0;

	// Update the screen with every message printed.
	virtual void				SetRefreshOnPrint( bool set ) = 0;

	// Prints message to the console, which may cause a screen update if com_refreshOnPrint is set.
	virtual void				Printf( VERIFY_FORMAT_STRING const char* fmt, ... ) = 0;

	// Same as Printf, with a more usable API - Printf pipes to this.
	virtual void				VPrintf( const char* fmt, va_list arg ) = 0;

	// Prints message that only shows up if the "developer" cvar is set,
	// and NEVER forces a screen update, which could cause reentrancy problems.
	virtual void				DPrintf( VERIFY_FORMAT_STRING const char* fmt, ... ) = 0;

	// Same as Printf but tool specific to discard most of dmap's output
	virtual void				VerbosePrintf( VERIFY_FORMAT_STRING const char* fmt, ... ) = 0;

	// Prints WARNING %s message and adds the warning message to a queue for printing later on.
	virtual void				Warning( VERIFY_FORMAT_STRING const char* fmt, ... ) = 0;

	// Prints WARNING %s message in yellow that only shows up if the "developer" cvar is set.
	virtual void				DWarning( VERIFY_FORMAT_STRING const char* fmt, ... ) = 0;

	// Prints all queued warnings.
	virtual void				PrintWarnings() = 0;

	// Removes all queued warnings.
	virtual void				ClearWarnings( const char* reason ) = 0;

	// Issues a C++ throw. Normal errors just abort to the game loop,
	// which is appropriate for media or dynamic logic errors.
	virtual void				Error( VERIFY_FORMAT_STRING const char* fmt, ... ) ID_INSTANCE_ATTRIBUTE_PRINTF( 1, 2 ) = 0;

	// Fatal errors quit all the way to a system dialog box, which is appropriate for
	// static internal errors or cases where the system may be corrupted.
	virtual void                FatalError( VERIFY_FORMAT_STRING const char* fmt, ... ) ID_INSTANCE_ATTRIBUTE_PRINTF( 1, 2 ) = 0;

	// Returns key bound to the command
	virtual const char* 		KeysFromBinding( const char* bind ) = 0;

	// Returns the binding bound to the key
	virtual const char* 		BindingFromKey( const char* key ) = 0;

	// Directly sample a button.
	virtual int					ButtonState( int key ) = 0;

	// Directly sample a keystate.
	virtual int					KeyState( int key ) = 0;

	// Returns true if a multiplayer game is running.
	// CVars and commands are checked differently in multiplayer mode.
	virtual bool				IsMultiplayer() = 0;
	virtual bool				IsServer() = 0;
	virtual bool				IsClient() = 0;

	// Returns true if the player has ever enabled the console
	virtual bool				GetConsoleUsed() = 0;

	// Returns the rate (in ms between snaps) that we want to generate snapshots
	virtual int					GetSnapRate() = 0;

	virtual void				NetReceiveReliable( int peer, int type, idBitMsg& msg ) = 0;
	virtual void				NetReceiveSnapshot( class idSnapShot& ss ) = 0;
	virtual void				NetReceiveUsercmds( int peer, idBitMsg& msg ) = 0;

	// Processes the given event.
	virtual	bool				ProcessEvent( const sysEvent_t* event ) = 0;

	virtual bool				LoadGame( const char* saveName ) = 0;
	virtual bool				SaveGame( const char* saveName ) = 0;

	virtual idGame* 			Game() = 0;
	virtual idRenderWorld* 		RW() = 0;
	virtual idSoundWorld* 		SW() = 0;
	virtual idSoundWorld* 		MenuSW() = 0;
	virtual idSession* 			Session() = 0;
	virtual idCommonDialog& 	Dialog() = 0;

	virtual void				OnSaveCompleted( idSaveLoadParms& parms ) = 0;
	virtual void				OnLoadCompleted( idSaveLoadParms& parms ) = 0;
	virtual void				OnLoadFilesCompleted( idSaveLoadParms& parms ) = 0;
	virtual void				OnEnumerationCompleted( idSaveLoadParms& parms ) = 0;
	virtual void				OnDeleteCompleted( idSaveLoadParms& parms ) = 0;
	virtual void				TriggerScreenWipe( const char* _wipeMaterial, bool hold ) = 0;

	virtual void				OnStartHosting( idMatchParameters& parms ) = 0;

	virtual int					GetGameFrame() = 0;

	virtual void				InitializeMPMapsModes() = 0;
	virtual const idStrList& 			GetModeList() const = 0;
	virtual const idStrList& 			GetModeDisplayList() const = 0;
	virtual const idList<mpMap_t>& 		GetMapList() const = 0;

	virtual void				ResetPlayerInput( int playerIndex ) = 0;

	virtual bool				JapaneseCensorship() const = 0;

	virtual void				QueueShowShell() = 0;		// Will activate the shell on the next frame.

	// RB begin
#if defined(USE_DOOMCLASSIC)
	virtual currentGame_t		GetCurrentGame() const = 0;
	virtual void				SwitchToGame( currentGame_t newGame ) = 0;
#endif
	// RB end

	virtual void				LoadPacifierBinarizeFilename( const char* filename, const char* reason ) = 0;
	virtual void				LoadPacifierBinarizeInfo( const char* info ) = 0;
	virtual void				LoadPacifierBinarizeMiplevel( int level, int maxLevel ) = 0;
	virtual void				LoadPacifierBinarizeProgress( float progress ) = 0;
	virtual void				LoadPacifierBinarizeEnd() = 0;
	virtual void				LoadPacifierBinarizeProgressTotal( int total ) = 0;
	virtual void				LoadPacifierBinarizeProgressIncrement( int step ) = 0;

	virtual void				DmapPacifierFilename( const char* filename, const char* reason ) = 0;
	virtual void				DmapPacifierInfo( VERIFY_FORMAT_STRING const char* fmt, ... ) = 0;
	virtual void				DmapPacifierCompileProgressTotal( int total ) = 0;
	virtual void				DmapPacifierCompileProgressIncrement( int step ) = 0;

	virtual bool				IsRenderBridge() const { return false; }
};

extern idCommon* 		common;

//puncho - P2b.0.4b: a load span's scope guard. Off, it costs a test at each end (of loadSpanTiming, then of its copy):
// no clock, no counter, no call. LoadPhase turns the switch on while a timed load runs (rbdmap never does); then the
// guard reads the clock and this thread's counters at both ends, so a span holds only its own thread's reads, and adds
// through LoadSpanAdd. readUs is the time inside leaf reads and idFile_InZip seeks (an InZip read or seek includes its
// inflate CPU). pacifierUs is the time inside UpdateLevelLoadPacifier less its own reads: the loading screen's frames,
// which streaming at runtime never draws, so maxStepUs and cpuUs leave it out. The switch and the counters live in
// framework/File.cpp, which rbdmap compiles, not Common_load.cpp
extern std::atomic<bool>	loadSpanTiming;
uint64						FileThreadReadBytes();
uint64						FileThreadReadUs();
uint64						LoadThreadPacifierUs();

class idScopedLoadSpan
{
public:
	explicit			idScopedLoadSpan( loadSpan_t span_ ) : span( span_ ), imageBytes( 0 ), on( loadSpanTiming.load( std::memory_order_relaxed ) )
	{
		if( on )
		{
			startUs = Sys_Microseconds();
			startReadBytes = FileThreadReadBytes();
			startReadUs = FileThreadReadUs();
			startPacifierUs = LoadThreadPacifierUs();
		}
	}
	~idScopedLoadSpan()
	{
		End();
	}
	bool				IsOn() const
	{
		return on;
	}
	// adds the span now instead of at scope end (RW_PROC stops before SetupLightGrid); the destructor then adds nothing
	void				End()
	{
		if( on )
		{
			// every read and pacifier call this thread timed since the start lies inside [startUs, now] on one monotonic
			// clock, and the pacifier's excludes its reads, so readUs + pacifierUs <= us
			on = false;
			const uint64 now = Sys_Microseconds();
			common->LoadSpanAdd( span, now - startUs, ( int64 )( FileThreadReadBytes() - startReadBytes ), ( int64 )( FileThreadReadUs() - startReadUs ), imageBytes, ( int64 )( LoadThreadPacifierUs() - startPacifierUs ) );
		}
	}

	loadSpan_t			span;			// a caller may pick the kind once IsOn(), as ActuallyLoadImage does
	int64				imageBytes;		// set by the caller that loads one image: StorageSize, the phase rows' measure

private:
	bool				on;
	uint64				startUs;
	uint64				startReadBytes;
	uint64				startReadUs;
	uint64				startPacifierUs;
};

#endif /* !__COMMON_H__ */
