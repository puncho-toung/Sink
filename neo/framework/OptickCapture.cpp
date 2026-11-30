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

Optick changes state at the main loop's OPTICK_FRAME, so a start or a stop asked for here takes effect at the top of
the next frame; the file is written one frame after the stop, on the main thread, with the capture already off.
OptickCapture_Frame runs at the top of idCommonLocal::Frame, where the game thread and the job threads are idle.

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
// Optick copies the path into 512 characters and may add 26 of its own
static const int OPTICK_CAPTURE_MAX_PATH = 480;

enum optickCaptureState_t
{
	OCS_IDLE,
	OCS_WAITING,		// a start is due at optickStartTime
	OCS_RUNNING,		// capturing; stops by itself at optickStopTime
	OCS_STOPPING		// the stop is asked for; Optick ends the capture at the next OPTICK_FRAME, then the file is written
};

static optickCaptureState_t	optickState = OCS_IDLE;
static idStr				optickName;
static idStr				optickPath;
static double				optickSeconds;			// the asked length; 0 = until optickStop
static uint64				optickStartTime;		// Sys_Microseconds
static uint64				optickStopTime;			// Sys_Microseconds; the asked length's end, or the longest capture's
static uint64				optickBeganTime;
static uint64				optickEndedTime;
static int					optickFirstFrame;
static int					optickLastFrame;

// com_optickCaptureOnMap
static idStr				optickMapSeen;			// the loaded map whose play time is being counted
static uint64				optickMapPlayTime;		// microseconds of play since that map loaded
static bool					optickMapDone;			// that map's capture was started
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

	const idStr path = fileSystem->RelativePathToOSPath( va( "optick/%s.opt", plain.c_str() ), "fs_savepath" );
	if( path.Length() > OPTICK_CAPTURE_MAX_PATH )
	{
		common->Printf( "optick: the path is longer than %d characters: %s\n", OPTICK_CAPTURE_MAX_PATH, path.c_str() );
		return false;
	}

	optickName = plain;
	optickPath = path;
	optickSeconds = seconds;
	optickStartTime = Sys_Microseconds() + ( uint64 )( delay * 1000000.0 );
	optickState = OCS_WAITING;
	return true;
}

/*
========================
OptickCapture_Begin
========================
*/
static void OptickCapture_Begin( const uint64 now )
{
	// the engine's events, their tags and the GPU events; none of the tracer's bits ( see the file's head )
	const Optick::Mode::Type mode = ( Optick::Mode::Type )( Optick::Mode::INSTRUMENTATION | Optick::Mode::TAGS | Optick::Mode::GPU );

	// not forced: Optick switches the threads on at the next OPTICK_FRAME
	if( !Optick::StartCapture( mode, 1000, false ) )
	{
		common->Printf( "optick: another capture is running ( the viewer's ); %s is not started\n", optickName.c_str() );
		optickState = OCS_IDLE;
		return;
	}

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
}

/*
========================
OptickCapture_RequestStop
========================
*/
static void OptickCapture_RequestStop( const uint64 now )
{
	// not forced: Optick switches the threads off at the next OPTICK_FRAME, with no event open
	Optick::StopCapture( false );
	optickState = OCS_STOPPING;
	optickEndedTime = now;
	optickLastFrame = idLib::frameNumber;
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

	fileSystem->CreateOSPath( optickPath.c_str() );
	Optick::SaveCapture( optickPath.c_str(), true );

	long bytes = -1;
	FILE* f = fopen( optickPath.c_str(), "rb" );
	if( f != NULL )
	{
		fseek( f, 0, SEEK_END );
		bytes = ftell( f );
		fclose( f );
	}

	if( bytes > 0 )
	{
		common->Printf( "optick: saved %s ( %d frames, %.2f seconds, %.1f MB )\n", optickPath.c_str(), optickLastFrame - optickFirstFrame,
						( optickEndedTime - optickBeganTime ) * 0.000001, bytes / ( 1024.0 * 1024.0 ) );
	}
	else
	{
		common->Printf( "optick: nothing was written to %s\n", optickPath.c_str() );
	}

	optickState = OCS_IDLE;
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
	if( !mapSpawned )
	{
		optickMapSeen.Clear();
	}
	else if( com_optickCaptureOnMap.GetFloat() > 0.0f )
	{
		const char* map = commonLocal.GetCurrentMapName();
		if( optickMapSeen.Icmp( map ) != 0 )
		{
			// a map has just loaded; this frame's time holds the load, so the count starts with the next
			optickMapSeen = map;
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
				OptickCapture_Begin( now );
			}
			break;

		case OCS_RUNNING:
			if( !Optick::IsActive() )
			{
				// ended from outside ( the viewer took the capture's data ): nothing is left to save, and a save
				// now would leave Optick's file open with its save callback set
				common->Printf( "optick: %s was ended from outside ( the viewer ); nothing is saved\n", optickName.c_str() );
				optickState = OCS_IDLE;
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
			break;

		default:
			break;
	}
}

/*
========================
OptickCapture_Shutdown

The engine is quitting. A capture still open is stopped here and saved; Optick drops the events left open.
========================
*/
void OptickCapture_Shutdown()
{
	if( optickState == OCS_RUNNING || optickState == OCS_STOPPING )
	{
		if( optickState == OCS_RUNNING )
		{
			optickEndedTime = Sys_Microseconds();
			optickLastFrame = idLib::frameNumber;
		}
		Optick::StopCapture( true );
		OptickCapture_Save();
	}
	optickState = OCS_IDLE;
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
	if( args.Argc() < 2 || args.Argc() > 4 || !( seconds > 0.0 ) || !( delay >= 0.0 ) )
	{
		common->Printf( "usage: optickCapture <seconds> [name] [delaySeconds]\n" );
		common->Printf( "  saves optick/<name>.opt in the save folder; no name = <map>-<date>-<time>; at most %.0f seconds\n", OPTICK_CAPTURE_MAX_SECONDS );
		common->Printf( "  a name with a - in it goes in quotes\n" );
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
