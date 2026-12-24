/*
===========================================================================

Optick capture commands

Start, stop and save an Optick capture from the console, a config or the command line, so a capture needs no
Optick viewer ( the viewer is a Windows program ). The engine must be built with -DOPTICK=ON.

	optickStart [name]							capture until optickStop ( it stops by itself after 300 seconds )
	optickStop									stop and save
	optickCapture <seconds> [name] [delay]		capture for <seconds>, starting [delay] seconds from now
												( a name takes letters, digits, _ and -; with a - in it, it goes in quotes )
	com_optickCaptureOnMap <seconds>			launch setting: capture this long by itself after each map load

A capture is written to <fs_savepath>/<game>/optick/<name>.opt; without a name it is <map>-<date>-<time>. It holds
the engine's own events on every thread, their tags and the GPU events. It holds no context switches, system calls
or sampled call stacks: Optick's Linux tracer runs sudo, which a console command must not do.

Optick has one pending state and changes it at the main loop's OPTICK_FRAME. A start or a stop asked for here is
therefore asked unforced and takes effect at the top of the next frame, with no event open; a capture's length counts
from the frame it is seen running. The file is written at the first hook after the stop took effect, on the main thread.
OptickCapture_Frame runs at the top of idCommonLocal::Frame, where the game thread and the job threads are idle. The
save has to stay there: Optick frees a finished worker thread's event buffers in the save, and a worker that runs
between the stop and the save still writes to them.

A viewer connected at the same time drives the same pending state. A capture the viewer ends, takes or holds is given
up here with a line in the console; nothing of it is saved.

===========================================================================
*/
#include "precompiled.h"
#pragma hdrstop

#include "Common_local.h"

idCVar com_optickCaptureOnMap( "com_optickCaptureOnMap", "0", CVAR_SYSTEM | CVAR_FLOAT | CVAR_NOCHEAT, "launch setting: seconds of Optick capture taken by itself after each map load, saved as optick/<map>-<date>-<time>.opt ( 0 = off )" );
idCVar com_optickCaptureOnMapDelay( "com_optickCaptureOnMapDelay", "3", CVAR_SYSTEM | CVAR_FLOAT | CVAR_NOCHEAT, "seconds of play after a map load before com_optickCaptureOnMap's capture starts" );

#if USE_OPTICK

// the longest capture: Optick keeps every event in memory until the save ( measured on game/mc_underground: 1,100 events
// and 27 KB a frame, so 300 seconds are 0.5 GB at 60 frames a second and 4 GB at 500 ); a capture left open ends here too
static const double OPTICK_CAPTURE_MAX_SECONDS = 300.0;
// the longest delay a command takes
static const double OPTICK_CAPTURE_MAX_DELAY = 3600.0;
// hooks a start or a stop may take to show in Optick before the capture is given up ( it shows at the next one unless a
// viewer's message replaced it, or the frames come from a window's timer and not from the main loop )
static const int OPTICK_CAPTURE_WAIT_FRAMES = 120;

enum optickCaptureState_t
{
	OCS_IDLE,
	OCS_WAITING,		// a start is due at optickStartTime
	OCS_STARTING,		// the start is asked of Optick; the capture runs from the next OPTICK_FRAME
	OCS_RUNNING,		// capturing; stops by itself at optickStopTime
	OCS_STOPPING		// the stop is asked of Optick; once the capture is off the file is written
};

static optickCaptureState_t	optickState = OCS_IDLE;
static idStr				optickName;
static idStr				optickRelPath;			// optick/<name>.opt, under fs_savepath
static idFile* 				optickFile;				// open from the capture's start to the end of its save
static uint64				optickBytes;			// written by the save
static bool					optickSaveDone;			// Optick handed over the save's last chunk
static bool					optickStopAsked;		// optickStop came before the capture was seen running
static int					optickWaitFrames;		// hooks spent in OCS_STARTING or OCS_STOPPING
static double				optickSeconds;			// the asked length; 0 = until optickStop
static uint64				optickStartTime;		// Sys_Microseconds
static uint64				optickStopTime;			// Sys_Microseconds; the asked length's end, or the longest capture's
static uint64				optickBeganTime;
static uint64				optickEndedTime;
static int					optickFirstFrame;
static int					optickLastFrame;

// com_optickCaptureOnMap
static int					optickMapLoads;			// counted by OptickCapture_MapLoaded
static int					optickMapLoadSeen;		// the load whose play time is being counted
static uint64				optickMapPlayTime;		// microseconds of play since that load
static bool					optickMapDone;			// that load's capture was started
static uint64				optickLastFrameTime;

/*
========================
OptickCapture_DefaultName

<map>-<date>-<time>, the map's path separators as underscores
========================
*/
static void OptickCapture_DefaultName( idStr& name )
{
	idStr map = commonLocal.GetCurrentMapName();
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

	char stamp[32];
	const time_t now = time( NULL );
	strftime( stamp, sizeof( stamp ), "%Y%m%d-%H%M%S", localtime( &now ) );

	name = map;
	name += "-";
	name += stamp;
}

/*
========================
OptickCapture_Settle

Puts Optick's pending state back to its idle one and clears its save callback. With Optick idle this changes nothing
else; it takes back a start that Optick has not acted on.
========================
*/
static void OptickCapture_Settle()
{
	Optick::SaveCapture( ( Optick::CaptureSaveChunkCb )NULL, false );
}

/*
========================
OptickCapture_Abandon

The capture is given up: its file, still empty, is removed.
========================
*/
static void OptickCapture_Abandon( const char* why )
{
	if( optickFile != NULL )
	{
		const idStr path = optickFile->GetFullPath();
		fileSystem->CloseFile( optickFile );
		optickFile = NULL;
		remove( path.c_str() );
	}
	common->Printf( "optick: %s %s\n", optickName.c_str(), why );
	optickState = OCS_IDLE;
}

/*
========================
OptickCapture_Schedule

seconds 0 = until optickStop
========================
*/
static bool OptickCapture_Schedule( const char* name, const double seconds, const double delay )
{
	if( optickState != OCS_IDLE )
	{
		common->Printf( "optick: the capture %s is still open\n", optickName.c_str() );
		return false;
	}

	idStr plain;
	if( name != NULL && name[0] != '\0' )
	{
		if( !ValidDiagnosticName( name ) )
		{
			common->Printf( "optick: a name takes letters, digits, _ and - only\n" );
			return false;
		}
		plain = name;
	}
	else
	{
		OptickCapture_DefaultName( plain );
	}

	optickName = plain;
	optickRelPath = va( "optick/%s.opt", plain.c_str() );
	optickSeconds = seconds;
	optickStopAsked = false;
	optickStartTime = Sys_Microseconds() + ( uint64 )( delay * 1000000.0 );
	optickState = OCS_WAITING;
	return true;
}

/*
========================
OptickCapture_Begin

Opens the file first: a capture that cannot be saved does not start.
========================
*/
static void OptickCapture_Begin()
{
	optickFile = fileSystem->OpenFileWrite( optickRelPath.c_str(), "fs_savepath" );
	if( optickFile == NULL )
	{
		common->Printf( "optick: cannot write %s; %s is not started\n", optickRelPath.c_str(), optickName.c_str() );
		optickState = OCS_IDLE;
		return;
	}

	// the engine's events, their tags and the GPU events; none of the tracer's bits ( see the file's head )
	const Optick::Mode::Type mode = ( Optick::Mode::Type )( Optick::Mode::INSTRUMENTATION | Optick::Mode::TAGS | Optick::Mode::GPU );

	// not forced: Optick switches the threads on at the next OPTICK_FRAME
	if( !Optick::StartCapture( mode, 1000, false ) )
	{
		OptickCapture_Abandon( "is not started: another capture is running ( the viewer's )" );
		return;
	}

	optickState = OCS_STARTING;
	optickWaitFrames = 0;
}

/*
========================
OptickCapture_RequestStop
========================
*/
static void OptickCapture_RequestStop( const uint64 now )
{
	// not forced: Optick switches the threads off at the next OPTICK_FRAME, with no event open
	if( !Optick::StopCapture( false ) )
	{
		OptickCapture_Abandon( "was ended from outside ( the viewer ); nothing is saved" );
		return;
	}
	optickState = OCS_STOPPING;
	optickWaitFrames = 0;
	optickEndedTime = now;
	optickLastFrame = idLib::frameNumber;
}

/*
========================
OptickCapture_WriteChunk

Optick's save callback: the file's header, the compressed chunks, then a NULL chunk that ends the save.
========================
*/
static void OptickCapture_WriteChunk( const char* data, size_t size )
{
	if( data == NULL )
	{
		optickSaveDone = true;
	}
	else if( optickFile != NULL && size > 0 )
	{
		optickFile->Write( data, ( int )size );
		optickBytes += size;
	}
}

/*
========================
OptickCapture_Save

The capture is off. Writes the file here, on the calling thread.
========================
*/
static void OptickCapture_Save()
{
	// rows the viewer lists with the capture
	static const char* const summaryCvars[] =
	{
		"r_antiAliasing", "r_swapInterval", "com_smp", "com_fixedTic", "com_engineHz", "r_useSSAO", "r_shadowCache", "r_useValidationLayers"
	};

	Optick::AttachSummary( "Capture", optickName.c_str() );
	Optick::AttachSummary( "Map", commonLocal.GetCurrentMapName() );
	Optick::AttachSummary( "Engine", cvarSystem->GetCVarString( "si_version" ) );
	Optick::AttachSummary( "Resolution", va( "%dx%d", renderSystem->GetWidth(), renderSystem->GetHeight() ) );
	for( int i = 0; i < ( int )( sizeof( summaryCvars ) / sizeof( summaryCvars[0] ) ); i++ )
	{
		Optick::AttachSummary( summaryCvars[i], cvarSystem->GetCVarString( summaryCvars[i] ) );
	}

	optickBytes = 0;
	optickSaveDone = false;
	Optick::SaveCapture( OptickCapture_WriteChunk, true );

	if( !optickSaveDone )
	{
		// Optick had nothing of this capture left to write ( a viewer took its data in the same update ). Its save callback
		// must not stay set: whatever Optick sends through it outside a save throws in Optick's compressor. Optick is
		// idle after the forced save above, so this only clears the callback.
		OptickCapture_Settle();
		OptickCapture_Abandon( "was taken by the viewer; nothing is saved" );
		return;
	}

	const idStr path = optickFile->GetFullPath();
	fileSystem->CloseFile( optickFile );
	optickFile = NULL;

	common->Printf( "optick: saved %s ( %d frames, %.2f seconds, %.1f MB )\n", path.c_str(), optickLastFrame - optickFirstFrame,
					( optickEndedTime - optickBeganTime ) * 0.000001, optickBytes / ( 1024.0 * 1024.0 ) );
	optickState = OCS_IDLE;
	InputReplay_OnOptickStateChange( false, optickName.c_str(), optickRelPath.c_str(), optickLastFrame );
}

/*
========================
OptickCapture_MapLoaded

A map has finished loading ( idCommonLocal::ExecuteMapChange ). A load blocks inside one frame, so the frame hook
cannot see it by itself.
========================
*/
void OptickCapture_MapLoaded()
{
	optickMapLoads++;
}

/*
========================
OptickCapture_Frame

Once a frame from idCommonLocal::Frame, after the console commands have run.
========================
*/
void OptickCapture_Frame( const bool mapSpawned, const bool pauseGame )
{
	const uint64 now = Sys_Microseconds();
	const uint64 frameTime = ( optickLastFrameTime != 0 ) ? now - optickLastFrameTime : 0;
	optickLastFrameTime = now;

	// the launch setting: one capture a map load, once the map has been in play for the delay
	if( mapSpawned && com_optickCaptureOnMap.GetFloat() > 0.0f )
	{
		if( optickMapLoadSeen != optickMapLoads )
		{
			// a map has loaded since the last hook; this frame's time holds the load, so the count starts with the next
			optickMapLoadSeen = optickMapLoads;
			optickMapPlayTime = 0;
			optickMapDone = false;
		}
		else if( !optickMapDone && optickState == OCS_IDLE )
		{
			if( !pauseGame && frameTime < 250000 )
			{
				optickMapPlayTime += frameTime;
			}
			if( optickMapPlayTime >= ( uint64 )( Max( 0.0f, com_optickCaptureOnMapDelay.GetFloat() ) * 1000000.0 ) )
			{
				optickMapDone = true;
				OptickCapture_Schedule( NULL, Min( ( double )com_optickCaptureOnMap.GetFloat(), OPTICK_CAPTURE_MAX_SECONDS ), 0.0 );
			}
		}
	}

	switch( optickState )
	{
		case OCS_WAITING:
			if( now >= optickStartTime )
			{
				OptickCapture_Begin();
			}
			break;

		case OCS_STARTING:
			if( Optick::IsActive() )
			{
				// the length counts from here: a map load in the frame of the start has passed
				optickState = OCS_RUNNING;
				optickBeganTime = now;
				optickStopTime = now + ( uint64 )( ( ( optickSeconds > 0.0 ) ? optickSeconds : OPTICK_CAPTURE_MAX_SECONDS ) * 1000000.0 );
				optickFirstFrame = idLib::frameNumber;
				if( optickSeconds > 0.0 )
				{
					common->Printf( "optick: capturing %s for %.2f seconds\n", optickName.c_str(), optickSeconds );
				}
				else
				{
					common->Printf( "optick: capturing %s until optickStop ( %.0f seconds at most )\n", optickName.c_str(), OPTICK_CAPTURE_MAX_SECONDS );
				}
				InputReplay_OnOptickStateChange( true, optickName.c_str(), optickRelPath.c_str(), optickFirstFrame );
				if( optickStopAsked )
				{
					OptickCapture_RequestStop( now );
				}
			}
			else if( ++optickWaitFrames > OPTICK_CAPTURE_WAIT_FRAMES )
			{
				// the start is taken back, so it cannot begin later with nothing here to end it
				OptickCapture_Settle();
				OptickCapture_Abandon( "did not start ( is a viewer driving Optick? )" );
			}
			break;

		case OCS_RUNNING:
			if( !Optick::IsActive() )
			{
				OptickCapture_Abandon( "was ended from outside ( the viewer ); nothing is saved" );
			}
			else if( now >= optickStopTime )
			{
				if( optickSeconds <= 0.0 )
				{
					common->Printf( "optick: %s has run %.0f seconds, the longest capture; it ends here\n", optickName.c_str(), OPTICK_CAPTURE_MAX_SECONDS );
				}
				OptickCapture_RequestStop( now );
			}
			break;

		case OCS_STOPPING:
			if( !Optick::IsActive() )
			{
				OptickCapture_Save();
			}
			else if( ++optickWaitFrames > OPTICK_CAPTURE_WAIT_FRAMES )
			{
				OptickCapture_Abandon( "did not stop: a viewer holds the capture; nothing is saved" );
			}
			else
			{
				// ask again: a viewer's message may have replaced the first request
				Optick::StopCapture( false );
			}
			break;

		default:
			break;
	}
}

/*
========================
OptickCapture_Shutdown

The engine is quitting. A capture still open is stopped here and saved; Optick drops the events left open. Not from
another thread ( a signal's handler quits on the thread that took the signal ): the other threads are still running.
========================
*/
void OptickCapture_Shutdown()
{
	if( optickState == OCS_IDLE || optickState == OCS_WAITING || !idLib::IsMainThread() )
	{
		return;
	}

	if( optickState == OCS_STARTING )
	{
		OptickCapture_Settle();
		OptickCapture_Abandon( "had not started at quit; nothing is saved" );
		return;
	}

	if( Optick::IsActive() )
	{
		if( optickState == OCS_RUNNING )
		{
			optickEndedTime = Sys_Microseconds();
			optickLastFrame = idLib::frameNumber;
		}
		Optick::StopCapture( true );
	}
	else if( optickState == OCS_RUNNING )
	{
		OptickCapture_Abandon( "was ended from outside ( the viewer ); nothing is saved" );
		return;
	}

	// running and stopped just now, or stopping with the stop already in effect
	OptickCapture_Save();
}

bool OptickCapture_IsActive()
{
	return optickState == OCS_RUNNING;
}

int OptickCapture_GetFirstFrame()
{
	return ( optickState == OCS_RUNNING ) ? optickFirstFrame : -1;
}

const char* OptickCapture_GetActiveName()
{
	if( optickState == OCS_RUNNING || optickState == OCS_STARTING || optickState == OCS_STOPPING )
	{
		return optickName.c_str();
	}
	return "";
}

bool OptickCapture_StartForReplay( const char* name )
{
	return OptickCapture_Schedule( name, 0.0, 0.0 );
}

void OptickCapture_StopForReplay()
{
	switch( optickState )
	{
		case OCS_WAITING:
			common->Printf( "optick: %s had not started; dropped\n", optickName.c_str() );
			optickState = OCS_IDLE;
			break;

		case OCS_STARTING:
			optickStopAsked = true;
			break;

		case OCS_RUNNING:
			OptickCapture_RequestStop( Sys_Microseconds() );
			break;

		case OCS_STOPPING:
		default:
			break;
	}
}

CONSOLE_COMMAND( optickStart, "starts an Optick capture that runs until optickStop, 300 seconds at most: optickStart [name]", NULL )
{
	if( args.Argc() > 2 )
	{
		// the console splits an unquoted name at a -
		common->Printf( "usage: optickStart [name]\n  a name with a - in it goes in quotes\n" );
		return;
	}
	if( OptickCapture_Schedule( args.Argv( 1 ), 0.0, 0.0 ) )
	{
		common->Printf( "optick: %s starts with the next frame\n", optickName.c_str() );
	}
}

CONSOLE_COMMAND( optickStop, "stops the Optick capture and saves it to optick/<name>.opt in the save folder", NULL )
{
	switch( optickState )
	{
		case OCS_WAITING:
			common->Printf( "optick: %s had not started; dropped\n", optickName.c_str() );
			optickState = OCS_IDLE;
			break;

		case OCS_STARTING:
			// Optick cannot take a start back: the capture stops in the frame it is seen running
			optickStopAsked = true;
			break;

		case OCS_RUNNING:
			OptickCapture_RequestStop( Sys_Microseconds() );
			break;

		case OCS_STOPPING:
			break;

		default:
			common->Printf( "optick: no capture is open\n" );
			break;
	}
}

CONSOLE_COMMAND( optickCapture, "captures with Optick for a set time: optickCapture <seconds> [name] [delaySeconds]", NULL )
{
	const double seconds = atof( args.Argv( 1 ) );
	const double delay = atof( args.Argv( 3 ) );
	if( args.Argc() < 2 || args.Argc() > 4 || !( seconds > 0.0 ) || !( delay >= 0.0 && delay <= OPTICK_CAPTURE_MAX_DELAY ) )
	{
		common->Printf( "usage: optickCapture <seconds> [name] [delaySeconds]\n" );
		common->Printf( "  saves optick/<name>.opt in the save folder; no name = <map>-<date>-<time>; at most %.0f seconds\n", OPTICK_CAPTURE_MAX_SECONDS );
		common->Printf( "  a name with a - in it goes in quotes; a delay of at most %.0f seconds\n", OPTICK_CAPTURE_MAX_DELAY );
		return;
	}
	if( seconds > OPTICK_CAPTURE_MAX_SECONDS )
	{
		common->Printf( "optick: %.0f seconds is the longest capture; %.0f asked\n", OPTICK_CAPTURE_MAX_SECONDS, seconds );
		return;
	}
	if( OptickCapture_Schedule( args.Argv( 2 ), seconds, delay ) && delay > 0.0 )
	{
		common->Printf( "optick: %s starts in %.2f seconds\n", optickName.c_str(), delay );
	}
}

#else // !USE_OPTICK

static void OptickCapture_NotBuilt( const char* what )
{
	common->Printf( "%s: this build has no Optick; configure the engine with -DOPTICK=ON\n", what );
}

void OptickCapture_MapLoaded()
{
}

void OptickCapture_Frame( const bool, const bool )
{
	if( com_optickCaptureOnMap.GetFloat() > 0.0f )
	{
		OptickCapture_NotBuilt( "com_optickCaptureOnMap" );
		com_optickCaptureOnMap.SetFloat( 0.0f );
	}
}

void OptickCapture_Shutdown()
{
}

bool OptickCapture_IsActive()
{
	return false;
}

int OptickCapture_GetFirstFrame()
{
	return -1;
}

const char* OptickCapture_GetActiveName()
{
	return "";
}

bool OptickCapture_StartForReplay( const char* name )
{
	static bool notedOnce = false;
	if( !notedOnce )
	{
		notedOnce = true;
		common->Printf( "inputReplay: Optick capture '%s' unavailable (engine built without -DOPTICK=ON)\n",
						( name != NULL && name[0] != '\0' ) ? name : "" );
	}
	return false;
}

void OptickCapture_StopForReplay()
{
}

CONSOLE_COMMAND( optickStart, "starts an Optick capture ( needs a build with -DOPTICK=ON )", NULL )
{
	OptickCapture_NotBuilt( "optickStart" );
}

CONSOLE_COMMAND( optickStop, "stops and saves the Optick capture ( needs a build with -DOPTICK=ON )", NULL )
{
	OptickCapture_NotBuilt( "optickStop" );
}

CONSOLE_COMMAND( optickCapture, "captures with Optick for a set time ( needs a build with -DOPTICK=ON )", NULL )
{
	OptickCapture_NotBuilt( "optickCapture" );
}

#endif // USE_OPTICK
