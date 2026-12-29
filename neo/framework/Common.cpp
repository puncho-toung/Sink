/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012-2025 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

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

#include "Common_local.h"
#include "../sunkjolt/SJ_Probe.h"
#include "../idlib/ParallelJobList.h" //puncho - C1a: main-thread FP capture

#include "ConsoleHistory.h"

#include "../sound/sound.h"

#include "../imgui/SystemOptionsPanel.h"

#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;

// RB begin
#if defined(USE_DOOMCLASSIC)
	#include "../../doomclassic/doom/doomlib.h"
	#include "../../doomclassic/doom/d_event.h"
	#include "../../doomclassic/doom/d_main.h"
#endif
// RB end


#include "../sys/sys_savegame.h"
#if !defined( DMAP )
	#include "../d3xp/anim/Anim.h"
#endif



#if defined( _DEBUG )
	#define BUILD_DEBUG "-debug"
#else
	#define BUILD_DEBUG ""
#endif

struct version_s
{
	version_s()
	{
		idStr::snPrintf( string, sizeof( string ), "%s.%d%s %s %s %s", ENGINE_VERSION, BUILD_NUMBER, BUILD_DEBUG, BUILD_STRING, ID__DATE__, ID__TIME__ );
	}
	char	string[256];
} version;

idCVar com_version( "si_version", version.string, CVAR_SYSTEM | CVAR_ROM | CVAR_SERVERINFO, "engine version" );
idCVar com_forceGenericSIMD( "com_forceGenericSIMD", "0", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "force generic platform independent SIMD" );

// RB: not allowing the console is a bit harsh for shipping builds
#if 0 //def ID_RETAIL
	idCVar com_allowConsole( "com_allowConsole", "0", CVAR_BOOL | CVAR_SYSTEM | CVAR_INIT, "allow toggling console with the tilde key" );
#else
	idCVar com_allowConsole( "com_allowConsole", "1", CVAR_BOOL | CVAR_SYSTEM | CVAR_INIT, "allow toggling console with the tilde key" );
#endif

idCVar com_developer( "developer", "0", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "developer mode" );
idCVar com_speeds( "com_speeds", "0", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "show engine timings" );
// DG: support "com_showFPS 1" for fps-only view like in classic doom3 => make it CVAR_INTEGER
idCVar com_showFPS( "com_showFPS", "0", CVAR_INTEGER | CVAR_SYSTEM | CVAR_ARCHIVE | CVAR_NOCHEAT, "show frames rendered per second. 0: off, 1: only show FPS (classic view), 2: default bfg values, 3: the frame, light and memory timings, 4: 3 plus the AI measurement rows (ai-harness, g_aiStats), 5: 4 plus MAP resource rows" );	//puncho - ai-combat: the AI rows moved from 3 to 4
// DG end
idCVar com_showMemoryUsage( "com_showMemoryUsage", "0", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "show total and per frame memory usage" );
idCVar com_updateLoadSize( "com_updateLoadSize", "0", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "update the load size after loading a map" );

idCVar com_productionMode( "com_productionMode", "0", CVAR_SYSTEM | CVAR_BOOL, "0 - no special behavior, 1 - building a production build, 2 - running a production build" );

idCVar com_japaneseCensorship( "com_japaneseCensorship", "0", CVAR_NOCHEAT, "Enable Japanese censorship" );

idCVar preload_CommonAssets( "preload_CommonAssets", "1", CVAR_SYSTEM | CVAR_BOOL, "preload common assets" );

idCVar net_inviteOnly( "net_inviteOnly", "1", CVAR_BOOL | CVAR_ARCHIVE, "whether or not the private server you create allows friends to join or invite only" );

// DG: add cvar for pause
idCVar com_pause( "com_pause", "0", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "set to 1 to pause game, to 0 to unpause again" );
// DG end
idCVar com_activeApp( "com_activeApp", "1", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "this is set to 0 if running in background" );
//puncho - MP-A4 (plans/phase1/00-PLAN.md K26): fixed at startup, an overflow names it; the map-end line shows the peaks
idCVar com_gameScratchKB( "com_gameScratchKB", "4096", CVAR_INTEGER | CVAR_SYSTEM | CVAR_INIT, "size in KB of the game's scratch arena for query lists, set at startup", 256, 262144 );

extern idCVar g_demoMode;

idCVar com_engineHz( "com_engineHz", "60", CVAR_FLOAT | CVAR_ARCHIVE, "Frames per second the engine runs at", 10.0f, 1024.0f );
float com_engineHz_latched = 60.0f; // Latched version of cvar, updated between map loads
const int64 com_engineHz_numerator = 100LL * 1000LL;
int64 com_engineHz_denominator = 100LL * 60LL;

// RB begin
int com_editors = 0;

#if defined(_WIN32)
	HWND com_hwndMsg = NULL;
#endif
// RB end

#ifdef __DOOM_DLL__
	idGame* 		game = NULL;
	idGameEdit* 	gameEdit = NULL;
#endif

idCommonLocal	commonLocal;
idCommon* 		common = &commonLocal;

#if defined( ID_RETAIL )
	idCVar com_skipIntroVideos( "com_skipIntroVideos", "0", CVAR_BOOL , "skips intro videos" );
#else
	idCVar com_skipIntroVideos( "com_skipIntroVideos", "1", CVAR_BOOL , "skips intro videos" );
#endif

// For doom classic
struct Globals;

/*
==================
idCommonLocal::idCommonLocal
==================
*/
idCommonLocal::idCommonLocal() :
	readSnapshotIndex( 0 ),
	writeSnapshotIndex( 0 ),
	optimalPCTBuffer( 0.5f ),
	optimalTimeBuffered( 0.0f ),
	optimalTimeBufferedWindow( 0.0f ),
	lastPacifierSessionTime( 0 ),
	lastPacifierGuiTime( 0 ),
	lastPacifierDialogState( false ),
	showShellRequested( false )
	// RB begin
#if defined(USE_DOOMCLASSIC)
	,
	currentGame( DOOM3_BFG ),
	idealCurrentGame( DOOM3_BFG ),
	doomClassicMaterial( NULL )
#endif
	// RB end
{

	snapCurrent.localTime = -1;
	snapPrevious.localTime = -1;
	snapCurrent.serverTime = -1;
	snapPrevious.serverTime = -1;
	snapTimeBuffered	= 0.0f;
	effectiveSnapRate	= 0.0f;
	totalBufferedTime	= 0;
	totalRecvTime		= 0;

	com_fullyInitialized = false;
	com_refreshOnPrint = false;
	com_errorEntered = ERP_NONE;
	com_shuttingDown = false;
	com_isJapaneseSKU = false;

	logFile = NULL;

	strcpy( errorMessage, "" );

	rd_buffer = NULL;
	rd_buffersize = 0;
	rd_flush = NULL;

	gameDLL = 0;

	loadGUI = NULL;
	nextLoadTip = 0;
	isHellMap = false;
	wipeForced = false;
	defaultLoadscreen = false;

	menuSoundWorld = NULL;

	insideUpdateScreen = false;
	insideExecuteMapChange = false;

	mapSpawnData.gameDriven = false;
	transitionLoadStartTime = 0;
	loadTransition = loadTransitionTime = 0;
	transitionArrivalSnapshotTime = -1;
	transitionSequence = transitionLastAccepted = 0;
	transitionLoaded = false;
	transitionMap[0] = 0;
	transitionGuiDraws = 0;
	mapSpawnData.worldTimeBase = 0;
	mapSpawnData.savegameFile = NULL;

	currentMapName.Clear();

	renderWorld = NULL;
	soundWorld = NULL;
	menuSoundWorld = NULL;

	gameFrame = 0;
	gameTimeResidual = 0;
	syncNextGameFrame = true;
	mapSpawned = false;
	timeDemo = TD_NO;

	nextSnapshotSendTime = 0;
	nextUsercmdSendTime = 0;

	clientPrediction = 0;

	saveFile = NULL;
	stringsFile = NULL;
	pipelineFile = NULL;
	asyncSaveInFlight = false;

	ClearWipe();
}

/*
==================
idCommonLocal::Quit
==================
*/
void idCommonLocal::Quit()
{
	if( idLib::IsMainThread() )
	{
		gameThread.WaitForThread();
	}
	// don't try to shutdown if we are in a recursive error
	if( !com_errorEntered )
	{
		if( session != NULL )
		{
			DrainPendingSave();
		}
		InputReplay_Shutdown();
		//puncho - Optick capture commands: a capture still open is saved before the systems go
		OptickCapture_Shutdown();
		Shutdown();
	}
	else if( session != NULL && idLib::IsMainThread() )
	{
		session->GetSaveGameManager().CancelToTerminate();
	}
	Sys_Quit();
}


/*
============================================================================

COMMAND LINE FUNCTIONS

+ characters separate the commandLine string into multiple console
command lines.

All of these are valid:

doom +set test blah +map test
doom set test blah+map test
doom set test blah + map test

============================================================================
*/

#define		MAX_CONSOLE_LINES	64
int			com_numConsoleLines;
idCmdArgs	com_consoleLines[MAX_CONSOLE_LINES];

/*
==================
idCommonLocal::ParseCommandLine
==================
*/
void idCommonLocal::ParseCommandLine( int argc, const char* const* argv )
{
	int i, current_count;

	com_numConsoleLines = 0;
	current_count = 0;
	// API says no program path
	for( i = 0; i < argc; i++ )
	{
		if( idStr::Icmp( argv[ i ], "--render-bridge" ) == 0 )
		{
			isRenderBridge = true;
			if( i + 1 < argc )
			{
				renderBridgePipe = argv[ ++i ];
			}
			continue;
		}
		if( idStr::Icmp( argv[ i ], "+connect_lobby" ) == 0 )
		{
			if( i + 1 >= argc )
			{
				Sys_Error( "+connect_lobby requires an identifier" );
				return;
			}
			// Handle Steam bootable invites.

			// RB begin
#if defined(_WIN32)
			session->HandleBootableInvite( _atoi64( argv[ i + 1 ] ) );
#else
			session->HandleBootableInvite( atol( argv[ i + 1 ] ) );
#endif
			// RB end
			//puncho - startup (stage 0 review): the lobby id is consumed, not appended to the previous command
			i++;
		}
		else if( argv[ i ][ 0 ] == '+' )
		{
			if( com_numConsoleLines == MAX_CONSOLE_LINES )
			{
				Sys_Error( "Too many startup commands (maximum %d)", MAX_CONSOLE_LINES );
				return;
			}
			com_numConsoleLines++;
			com_consoleLines[ com_numConsoleLines - 1 ].AppendArg( argv[ i ] + 1 );
		}
		else
		{
			if( !com_numConsoleLines )
			{
				com_numConsoleLines++;
			}
			com_consoleLines[ com_numConsoleLines - 1 ].AppendArg( argv[ i ] );
		}
	}
}

/*
==================
idCommonLocal::SafeMode

Check for "safe" on the command line, which will
skip loading of config file (DoomConfig.cfg)
==================
*/
bool idCommonLocal::SafeMode()
{
	int			i;

	for( i = 0 ; i < com_numConsoleLines ; i++ )
	{
		if( !idStr::Icmp( com_consoleLines[ i ].Argv( 0 ), "safe" )
				|| !idStr::Icmp( com_consoleLines[ i ].Argv( 0 ), "cvar_restart" ) )
		{
			com_consoleLines[ i ].Clear();
			return true;
		}
	}
	return false;
}

/*
==================
idCommonLocal::StartupVariable

Searches for command line parameters that are set commands.
If match is not NULL, only that cvar will be looked for.
That is necessary because cddir and basedir need to be set
before the filesystem is started, but all other sets should
be after execing the config and default.
==================
*/
void idCommonLocal::StartupVariable( const char* match )
{
	int i = 0;
	while(	i < com_numConsoleLines )
	{
		if( strcmp( com_consoleLines[ i ].Argv( 0 ), "set" ) != 0 )
		{
			i++;
			continue;
		}
		const char* s = com_consoleLines[ i ].Argv( 1 );

		if( !match || !idStr::Icmp( s, match ) )
		{
			cvarSystem->SetCVarString( s, com_consoleLines[ i ].Argv( 2 ) );
		}
		i++;
	}
}

// DG: add doom3 tools
/*
=================
idCommonLocal::InitTool
=================
*/
void idCommonLocal::InitTool( const toolFlag_t tool, const idDict* dict, idEntity* entity )
{
	if( tool & EDITOR_LIGHT )
	{
		ImGuiTools::LightEditorInit( dict, entity );
	}

	if( tool & EDITOR_AF )
	{
		ImGuiTools::AfEditorInit();
	}
}
// DG end

/*
==================
idCommonLocal::AddStartupCommands

Adds command line parameters as script statements
Commands are separated by + signs

Returns true if any late commands were added, which
will keep the demoloop from immediately starting
==================
*/
void idCommonLocal::AddStartupCommands()
{
	// quote every token, so args with semicolons can work
	for( int i = 0; i < com_numConsoleLines; i++ )
	{
		if( !com_consoleLines[i].Argc() )
		{
			continue;
		}
		// directly as tokenized so nothing gets screwed
		cmdSystem->BufferCommandArgs( CMD_EXEC_APPEND, com_consoleLines[i] );
	}
}

/*
==================
idCommonLocal::WriteConfigToFile
==================
*/
void idCommonLocal::WriteConfigToFile( const char* filename )
{
	idFile* f = fileSystem->OpenFileWrite( filename );
	if( !f )
	{
		Printf( "Couldn't write %s.\n", filename );
		return;
	}

	idKeyInput::WriteBindings( f );
	cvarSystem->WriteFlaggedVariables( CVAR_ARCHIVE, "set", f );
	SystemOptions::WriteConfig( f );	// the panel's settings that are not archived, as setSystemOption lines
	fileSystem->CloseFile( f );
}

/*
===============
idCommonLocal::WriteConfiguration

Writes key bindings and archived cvars to config file if modified
===============
*/
void idCommonLocal::WriteConfiguration()
{
	if( isRenderBridge )
	{
		return;
	}
	// if we are quiting without fully initializing, make sure
	// we don't write out anything
	if( !com_fullyInitialized )
	{
		return;
	}

	if( !( cvarSystem->GetModifiedFlags() & CVAR_ARCHIVE ) )
	{
		return;
	}
	cvarSystem->ClearModifiedFlags( CVAR_ARCHIVE );

	// save to the profile
	idLocalUser* user = session->GetSignInManager().GetMasterLocalUser();
	if( user != NULL )
	{
		user->SaveProfileSettings();
	}

#ifdef CONFIG_FILE
	// disable printing out the "Writing to:" message
	bool developer = com_developer.GetBool();
	com_developer.SetBool( false );

	WriteConfigToFile( CONFIG_FILE );

	// restore the developer cvar
	com_developer.SetBool( developer );
#endif
}

/*
===============
KeysFromBinding()
Returns the key bound to the command
===============
*/
const char* idCommonLocal::KeysFromBinding( const char* bind )
{
	return idKeyInput::KeysFromBinding( bind );
}

/*
===============
BindingFromKey()
Returns the binding bound to key
===============
*/
const char* idCommonLocal::BindingFromKey( const char* key )
{
	return idKeyInput::BindingFromKey( key );
}

/*
===============
ButtonState()
Returns the state of the button
===============
*/
int	idCommonLocal::ButtonState( int key )
{
	return usercmdGen->ButtonState( key );
}

/*
===============
ButtonState()
Returns the state of the key
===============
*/
int	idCommonLocal::KeyState( int key )
{
	return usercmdGen->KeyState( key );
}

/*
============
idCmdSystemLocal::PrintMemInfo_f

This prints out memory debugging data
============
*/
CONSOLE_COMMAND( printMemInfo, "prints memory debugging data", NULL )
{
	MemInfo_t mi;
	memset( &mi, 0, sizeof( mi ) );
	mi.filebase = commonLocal.GetCurrentMapName();

	renderSystem->PrintMemInfo( &mi );			// textures and models
	soundSystem->PrintMemInfo( &mi );			// sounds

	common->Printf( " Used image memory: %s bytes\n", idStr::FormatNumber( mi.imageAssetsTotal ).c_str() );
	mi.assetTotals += mi.imageAssetsTotal;

	common->Printf( " Used model memory: %s bytes\n", idStr::FormatNumber( mi.modelAssetsTotal ).c_str() );
	mi.assetTotals += mi.modelAssetsTotal;

	common->Printf( " Used sound memory: %s bytes\n", idStr::FormatNumber( mi.soundAssetsTotal ).c_str() );
	mi.assetTotals += mi.soundAssetsTotal;

	common->Printf( " Used asset memory: %s bytes\n", idStr::FormatNumber( mi.assetTotals ).c_str() );

	// write overview file into debug/memory/ on fs_savepath
	idStr mapStem = mi.filebase;
	mapStem.StripPath();
	mapStem.StripFileExtension();
	const idStr overviewPrefix = mapStem.IsEmpty() ? idStr( "printmeminfo" ) : va_str( "printmeminfo_%s", mapStem.c_str() );
	const idStr overviewPath = FS_BuildDebugFilePath( "memory", overviewPrefix.c_str(), "txt", true, "fs_savepath" );
	idFile* f = fileSystem->OpenFileWrite( overviewPath.c_str(), "fs_savepath" );
	if( !f )
	{
		return;
	}

	FS_WriteDebugFileHeader( f, "// " );
	f->Printf( "total(%s ) image(%s ) model(%s ) sound(%s ): %s\n", idStr::FormatNumber( mi.assetTotals ).c_str(), idStr::FormatNumber( mi.imageAssetsTotal ).c_str(),
			   idStr::FormatNumber( mi.modelAssetsTotal ).c_str(), idStr::FormatNumber( mi.soundAssetsTotal ).c_str(), mi.filebase.c_str() );

	fileSystem->CloseFile( f );
	common->Printf( "Wrote memory overview to %s\n", overviewPath.c_str() );
}


/*
==================
Com_Error_f

Just throw a fatal error to test error shutdown procedures.
==================
*/
CONSOLE_COMMAND( error, "causes an error", NULL )
{
	if( !com_developer.GetBool() )
	{
		commonLocal.Printf( "error may only be used in developer mode\n" );
		return;
	}

	if( args.Argc() > 1 )
	{
		commonLocal.FatalError( "Testing fatal error" );
	}
	else
	{
		commonLocal.Error( "Testing drop error" );
	}
}

/*
==================
Com_Freeze_f

Just freeze in place for a given number of seconds to test error recovery.
==================
*/
CONSOLE_COMMAND( freeze, "freezes the game for a number of seconds", NULL )
{
	float	s;
	int		start, now;

	if( args.Argc() != 2 )
	{
		commonLocal.Printf( "freeze <seconds>\n" );
		return;
	}

	if( !com_developer.GetBool() )
	{
		commonLocal.Printf( "freeze may only be used in developer mode\n" );
		return;
	}

	s = atof( args.Argv( 1 ) );

	start = eventLoop->Milliseconds();

	while( 1 )
	{
		now = eventLoop->Milliseconds();
		if( ( now - start ) * 0.001f > s )
		{
			break;
		}
	}
}

/*
=================
Com_Crash_f

A way to force a bus error for development reasons
=================
*/
CONSOLE_COMMAND( crash, "causes a crash", NULL )
{
	if( !com_developer.GetBool() )
	{
		commonLocal.Printf( "crash may only be used in developer mode\n" );
		return;
	}
#ifdef __GNUC__
	__builtin_trap();
#else
	* ( int* ) 0 = 0x12345678;
#endif
}

/*
=================
Com_Quit_f
=================
*/
CONSOLE_COMMAND_SHIP( quit, "quits the game", NULL )
{
	commonLocal.Quit();
}
CONSOLE_COMMAND_SHIP( exit, "exits the game", NULL )
{
	commonLocal.Quit();
}

/*
===============
Com_WriteConfig_f

Write the config file to a specific name
===============
*/
CONSOLE_COMMAND_SHIP( writeConfig, "writes a config file", NULL )
{
	idStr	filename;

	if( args.Argc() != 2 )
	{
		commonLocal.Printf( "Usage: writeconfig <filename>\n" );
		return;
	}

	filename = args.Argv( 1 );
	filename.DefaultFileExtension( ".cfg" );
	commonLocal.Printf( "Writing %s.\n", filename.c_str() );
	commonLocal.WriteConfigToFile( filename );
}

/*
========================
idCommonLocal::CheckStartupStorageRequirements
========================
*/
void idCommonLocal::CheckStartupStorageRequirements()
{
	// RB: disabled savegame and profile storage checks, because it fails sometimes without any clear reason
#if 0
	int64 availableSpace = 0;

	// ------------------------------------------------------------------------
	// Savegame and Profile required storage
	// ------------------------------------------------------------------------
	{
		// Make sure the save path exists in case it was deleted.
		// If the path cannot be created we can safely assume there is no
		// free space because in that case nothing can be saved anyway.
		const char* savepath = cvarSystem->GetCVarString( "fs_savepath" );
		idStr directory = savepath;
		//idStr directory = fs_savepath.GetString();
		directory += "\\";	// so it doesn't think the last part is a file and ignores in the directory creation
		fileSystem->CreateOSPath( directory );

		// Get the free space on the save path.
		availableSpace = Sys_GetDriveFreeSpaceInBytes( savepath );

		// If free space fails then get space on drive as a fall back
		// (the directory will be created later anyway)
		if( availableSpace <= 1 )
		{
			idStr savePath( savepath );
			if( savePath.Length() >= 3 )
			{
				if( savePath[ 1 ] == ':' && savePath[ 2 ] == '\\' &&
						( ( savePath[ 0 ] >= 'A' && savePath[ 0 ] <= 'Z' ) ||
						  ( savePath[ 0 ] >= 'a' && savePath[ 0 ] <= 'z' ) ) )
				{
					savePath = savePath.Left( 3 );
					availableSpace = Sys_GetDriveFreeSpaceInBytes( savePath );
				}
			}
		}
	}

	const int MIN_SAVE_STORAGE_PROFILE		= 1024 * 1024;
	const int MIN_SAVE_STORAGE_SAVEGAME		= MIN_SAVEGAME_SIZE_BYTES;

	uint64 requiredSizeBytes = MIN_SAVE_STORAGE_SAVEGAME + MIN_SAVE_STORAGE_PROFILE;

	idLib::Printf( "requiredSizeBytes: %lld\n", requiredSizeBytes );

	if( ( int64 )( requiredSizeBytes - availableSpace ) > 0 )
	{
		class idSWFScriptFunction_Continue : public idSWFScriptFunction_RefCounted
		{
		public:
			virtual ~idSWFScriptFunction_Continue() {}
			idSWFScriptVar Call( idSWFScriptObject* thisObject, const idSWFParmList& parms )
			{
				common->Dialog().ClearDialog( GDM_INSUFFICENT_STORAGE_SPACE );
				common->Quit();
				return idSWFScriptVar();
			}
		};

		idStaticList< idSWFScriptFunction*, 4 > callbacks;
		idStaticList< idStrId, 4 > optionText;
		callbacks.Append( new( TAG_SWF ) idSWFScriptFunction_Continue() );
		optionText.Append( idStrId( "#STR_SWF_ACCEPT" ) );

		// build custom space required string
		// #str_dlg_space_required ~= "There is insufficient storage available.  Please free %s and try again."
		idStr format = idStrId( "#str_dlg_startup_insufficient_storage" ).GetLocalizedString();
		idStr size;
		if( requiredSizeBytes > ( 1024 * 1024 ) )
		{
			size = va( "%.1f MB", ( float )requiredSizeBytes / ( 1024.0f * 1024.0f ) + 0.1f );	// +0.1 to avoid truncation
		}
		else
		{
			size = va( "%.1f KB", ( float )requiredSizeBytes / 1024.0f + 0.1f );
		}
		idStr msg = va( format.c_str(), size.c_str() );

		common->Dialog().AddDynamicDialog( GDM_INSUFFICENT_STORAGE_SPACE, callbacks, optionText, true, msg );
	}
#endif
	// RB end

	session->GetAchievementSystem().Start();
}

/*
===============
idCommonLocal::JapaneseCensorship
===============
*/
bool idCommonLocal::JapaneseCensorship() const
{
	return com_japaneseCensorship.GetBool() || com_isJapaneseSKU;
}

/*
===============
idCommonLocal::FilterLangList
===============
*/
void idCommonLocal::FilterLangList( idStrList* list, idStr lang )
{

	idStr temp;
	for( int i = 0; i < list->Num(); i++ )
	{
		temp = ( *list )[i];
		temp = temp.Right( temp.Length() - strlen( "strings/" ) );
		temp = temp.Left( lang.Length() );
		if( idStr::Icmp( temp, lang ) != 0 )
		{
			list->RemoveIndex( i );
			i--;
		}
	}
}

/*
===============
idCommonLocal::InitLanguageDict
===============
*/
extern idCVar sys_lang;
void idCommonLocal::InitLanguageDict()
{
	idStr fileName;

	//D3XP: Instead of just loading a single lang file for each language
	//we are going to load all files that begin with the language name
	//similar to the way pak files work. So you can place english001.lang
	//to add new strings to the english language dictionary
	idFileList*	langFiles;
	langFiles =  fileSystem->ListFilesTree( "strings", ".lang", true );

	idStrList langList = langFiles->GetList();

	// Loop through the list and filter
	idStrList currentLangList = langList;
	FilterLangList( &currentLangList, sys_lang.GetString() );

	if( currentLangList.Num() == 0 )
	{
		// reset to english and try to load again
		sys_lang.SetString( ID_LANG_ENGLISH );
		currentLangList = langList;
		FilterLangList( &currentLangList, sys_lang.GetString() );
	}

	idLocalization::ClearDictionary();
	for( int i = 0; i < currentLangList.Num(); i++ )
	{
		//common->Printf("%s\n", currentLangList[i].c_str());
		const byte* buffer = NULL;
		int len = fileSystem->ReadFile( currentLangList[i], ( void** )&buffer );
		if( len <= 0 )
		{
			assert( false && "couldn't read the language dict file" );
			break;
		}
		idLocalization::LoadDictionary( buffer, len, currentLangList[i] );
		fileSystem->FreeFile( ( void* )buffer );
	}

	fileSystem->FreeFileList( langFiles );
}

/*
=================
ReloadLanguage_f
=================
*/
CONSOLE_COMMAND( reloadLanguage, "reload language dict", NULL )
{
	commonLocal.InitLanguageDict();
}

#include "../renderer/Image.h"

/*
=================
Com_FinishBuild_f
=================
*/
CONSOLE_COMMAND( finishBuild, "finishes the build process", NULL )
{
	if( game )
	{
		game->CacheDictionaryMedia( NULL );
	}
}

/*
=================
idCommonLocal::RenderSplash
=================
*/
void idCommonLocal::RenderSplash()
{
	//const emptyCommand_t* renderCommands = NULL;

	// RB: this is the same as Doom 3 renderSystem->BeginFrame()
	//renderCommands = renderSystem->SwapCommandBuffers_FinishCommandBuffers();

	const float sysWidth = renderSystem->GetWidth() * renderSystem->GetPixelAspect();
	const float sysHeight = renderSystem->GetHeight();
	const float sysAspect = sysWidth / sysHeight;
	const float splashAspect = 16.0f / 9.0f;
	const float adjustment = sysAspect / splashAspect;
	const float barHeight = ( adjustment >= 1.0f ) ? 0.0f : ( 1.0f - adjustment ) * ( float )renderSystem->GetVirtualHeight() * 0.25f;
	const float barWidth = ( adjustment <= 1.0f ) ? 0.0f : ( adjustment - 1.0f ) * ( float )renderSystem->GetVirtualWidth() * 0.25f;
	if( barHeight > 0.0f )
	{
		renderSystem->SetColor( colorBlack );
		renderSystem->DrawStretchPic( 0, 0, renderSystem->GetVirtualWidth(), barHeight, 0, 0, 1, 1, whiteMaterial );
		renderSystem->DrawStretchPic( 0, renderSystem->GetVirtualHeight() - barHeight, renderSystem->GetVirtualWidth(), barHeight, 0, 0, 1, 1, whiteMaterial );
	}
	if( barWidth > 0.0f )
	{
		renderSystem->SetColor( colorBlack );
		renderSystem->DrawStretchPic( 0, 0, barWidth, renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );
		renderSystem->DrawStretchPic( renderSystem->GetVirtualWidth() - barWidth, 0, barWidth, renderSystem->GetVirtualHeight(), 0, 0, 1, 1, whiteMaterial );
	}
	renderSystem->SetColor4( 1, 1, 1, 1 );
	renderSystem->DrawStretchPic( barWidth, barHeight, renderSystem->GetVirtualWidth() - barWidth * 2.0f, renderSystem->GetVirtualHeight() - barHeight * 2.0f, 0, 0, 1, 1, splashScreen );

	const emptyCommand_t* cmd = renderSystem->SwapCommandBuffers( &time_frontend, &time_backend, &time_moc, &time_gpu, &stats_backend, &stats_frontend );
	renderSystem->RenderCommandBuffers( cmd );

	// RB: this is the same as Doom 3 renderSystem->EndFrame()
	//renderSystem->SwapCommandBuffers_FinishRendering( &time_frontend, &time_backend, &time_moc, &time_gpu );
}

/*
=================
idCommonLocal::RenderBink
=================
*/
void idCommonLocal::RenderBink( const char* path )
{
	const float sysWidth = renderSystem->GetWidth() * renderSystem->GetPixelAspect();
	const float sysHeight = renderSystem->GetHeight();
	const float sysAspect = sysWidth / sysHeight;
	const float movieAspect = ( 16.0f / 9.0f );
	const float imageWidth = renderSystem->GetVirtualWidth() * movieAspect / sysAspect;
	const float chop = 0.5f * ( renderSystem->GetVirtualWidth() - imageWidth );

	idStr materialText;
	materialText.Format( "{ translucent { videoMap %s } }", path );

	idMaterial* material = const_cast<idMaterial*>( declManager->FindMaterial( "splashbink" ) );
	material->FreeData();	// SRS - always free data before parsing, otherwise leaks occur
	material->Parse( materialText.c_str(), materialText.Length(), false );
	material->ResetCinematicTime( Sys_Milliseconds() );

	// SRS - Restored original calculation after implementing idCinematicLocal::GetStartTime() and fixing animationLength in idCinematicLocal::InitFromBinkDecFile()
	int cinematicLength = material->CinematicLength();
	int	mouseEvents[MAX_MOUSE_EVENTS][2];

	bool escapeEvent = false;
	while( ( Sys_Milliseconds() <= ( material->GetCinematicStartTime() + cinematicLength ) ) && material->CinematicIsPlaying() )
	{
		renderSystem->DrawStretchPic( chop, 0, imageWidth, renderSystem->GetVirtualHeight(), 0, 0, 1, 1, material );
		const emptyCommand_t* cmd = renderSystem->SwapCommandBuffers( &time_frontend, &time_backend, &time_moc, &time_gpu, &stats_backend, &stats_frontend );
		renderSystem->RenderCommandBuffers( cmd );

		Sys_GenerateEvents();

		// queue system events ready for polling
		Sys_GetEvent();

		// RB: allow to escape video by pressing anything
		int numKeyEvents = Sys_PollKeyboardInputEvents();
		if( numKeyEvents > 0 )
		{
			for( int i = 0; i < numKeyEvents; i++ )
			{
				int key;
				bool state;

				if( Sys_ReturnKeyboardInputEvent( i, key, state ) )
				{
					if( key == K_ESCAPE && state == true )
					{
						escapeEvent = true;
					}
					break;
				}
			}

			Sys_EndKeyboardInputEvents();
		}

		int numMouseEvents = Sys_PollMouseInputEvents( mouseEvents );
		if( numMouseEvents > 0 )
		{
			for( int i = 0; i < numMouseEvents; i++ )
			{
				int action = mouseEvents[i][0];
				switch( action )
				{
					case M_ACTION1:
					case M_ACTION2:
					case M_ACTION3:
					case M_ACTION4:
					case M_ACTION5:
					case M_ACTION6:
					case M_ACTION7:
					case M_ACTION8:
						escapeEvent = true;
						break;

					default:	// some other undefined button
						break;
				}
			}
		}

		int numJoystickEvents = Sys_PollJoystickInputEvents( 0 );
		if( numJoystickEvents > 0 )
		{
			for( int i = 0; i < numJoystickEvents; i++ )
			{
				int action;
				int value;

				if( Sys_ReturnJoystickInputEvent( i, action, value ) )
				{
					if( action >= J_ACTION1 && action <= J_ACTION_MAX )
					{
						if( value != 0 )
						{
							escapeEvent = true;
							break;
						}
					}
				}
			}

			Sys_EndJoystickInputEvents();
		}

		if( escapeEvent )
		{
			break;
		}

		Sys_Sleep( 10 );
	}
	// RB end

	material->MakeDefault();
}

/*
=================
idCommonLocal::InitSIMD
=================
*/
void idCommonLocal::InitSIMD()
{
	idSIMD::InitProcessor( "doom", com_forceGenericSIMD.GetBool() );
	com_forceGenericSIMD.ClearModified();
}


/*
=================
idCommonLocal::LoadGameDLL
=================
*/
void idCommonLocal::LoadGameDLL()
{
#ifdef __DOOM_DLL__
	char			dllPath[ MAX_OSPATH ];

	gameImport_t	gameImport;
	gameExport_t	gameExport;
	GetGameAPI_t	GetGameAPI;

	fileSystem->FindDLL( "game", dllPath, true );

	if( !dllPath[ 0 ] )
	{
		common->FatalError( "couldn't find game dynamic library" );
		return;
	}
	common->DPrintf( "Loading game DLL: '%s'\n", dllPath );
	gameDLL = sys->DLL_Load( dllPath );
	if( !gameDLL )
	{
		common->FatalError( "couldn't load game dynamic library" );
		return;
	}

	const char* functionName = "GetGameAPI";
	GetGameAPI = ( GetGameAPI_t ) Sys_DLL_GetProcAddress( gameDLL, functionName );
	if( !GetGameAPI )
	{
		Sys_DLL_Unload( gameDLL );
		gameDLL = NULL;
		common->FatalError( "couldn't find game DLL API" );
		return;
	}

	gameImport.version					= GAME_API_VERSION;
	gameImport.sys						= ::sys;
	gameImport.common					= ::common;
	gameImport.cmdSystem				= ::cmdSystem;
	gameImport.cvarSystem				= ::cvarSystem;
	gameImport.fileSystem				= ::fileSystem;
	gameImport.renderSystem				= ::renderSystem;
	gameImport.soundSystem				= ::soundSystem;
	gameImport.renderModelManager		= ::renderModelManager;
	gameImport.uiManager				= ::uiManager;
	gameImport.declManager				= ::declManager;
	gameImport.AASFileManager			= ::AASFileManager;
	gameImport.collisionModelManager	= ::collisionModelManager;

	gameExport							= *GetGameAPI( &gameImport );

	if( gameExport.version != GAME_API_VERSION )
	{
		Sys_DLL_Unload( gameDLL );
		gameDLL = NULL;
		common->FatalError( "wrong game DLL API version" );
		return;
	}

	game								= gameExport.game;
	gameEdit							= gameExport.gameEdit;

#endif

	// initialize the game object
	if( game != NULL )
	{
		game->Init();
	}
}

/*
=================
idCommonLocal::UnloadGameDLL
=================
*/
void idCommonLocal::CleanupShell()
{
	if( game != NULL )
	{
		game->Shell_Cleanup();
	}
}

/*
=================
idCommonLocal::UnloadGameDLL
=================
*/
void idCommonLocal::UnloadGameDLL()
{

	// shut down the game object
	if( game != NULL )
	{
		game->Shutdown();
	}

#ifdef __DOOM_DLL__

	if( gameDLL )
	{
		Sys_DLL_Unload( gameDLL );
		gameDLL = NULL;
	}
	game = NULL;
	gameEdit = NULL;

#endif
}

/*
=================
idCommonLocal::IsInitialized
=================
*/
bool idCommonLocal::IsInitialized() const
{
	return com_fullyInitialized;
}


//======================================================================================


/*
=================
idCommonLocal::Init
=================
*/
void idCommonLocal::Init( int argc, const char* const* argv, const char* cmdline )
{
	try
	{
		// set interface pointers used by idLib
		idLib::sys			= sys;
		idLib::common		= common;
		idLib::cvarSystem	= cvarSystem;
		idLib::fileSystem	= fileSystem;

		// initialize idLib
		idLib::Init();

		// clear warning buffer
		ClearWarnings( GAME_NAME " initialization" );

		idLib::Printf( "Command line: %s\n", cmdline );
		//::MessageBox( NULL, cmdline, "blah", MB_OK );
		// parse command line options
		idCmdArgs args;
		if( cmdline )
		{
			// tokenize if the OS doesn't do it for us
			args.TokenizeString( cmdline, true );
			argv = args.GetArgs( &argc );
		}
		ParseCommandLine( argc, argv );

		// init console command system
		cmdSystem->Init();

		// init CVar system
		cvarSystem->Init();

		// register all static CVars
		idCVar::RegisterStaticVars();

		idLib::Printf( "QA Timing INIT: %06dms\n", Sys_Milliseconds() );

		// print engine version
		Printf( "%s\n", version.string );

		// initialize key input/binding, done early so bind command exists
		idKeyInput::Init();

		// init the console so we can take prints
		console->Init();

		// get architecture info
		Sys_Init();

		// initialize networking
		Sys_InitNetworking();

		// override cvars from command line
		StartupVariable( NULL );

		consoleUsed = com_allowConsole.GetBool();

		if( !isRenderBridge && Sys_AlreadyRunning() )
		{
			Sys_Quit();
		}

		// initialize processor specific SIMD implementation
		InitSIMD();

		// initialize the file system
		fileSystem->Init();

		const char* defaultLang = Sys_DefaultLanguage();
		com_isJapaneseSKU = ( idStr::Icmp( defaultLang, ID_LANG_JAPANESE ) == 0 );

		// Allow the system to set a default lanugage
		Sys_SetLanguageFromSystem();

		// Save buffers are allocated on demand when saving/loading and freed immediately after completion.
		saveFile.SetNameAndType( SAVEGAME_CHECKPOINT_FILENAME, SAVEGAMEFILE_BINARY );
		stringsFile.SetNameAndType( SAVEGAME_STRINGS_FILENAME, SAVEGAMEFILE_BINARY );

		fileSystem->BeginLevelLoad( "_startup", NULL, 0 );

		// initialize the declaration manager
		declManager->Init();

		// init journalling, etc
		eventLoop->Init();

		// init the parallel job manager
		parallelJobManager->Init();

		if( isRenderBridge )
		{
#if defined( _WIN32 )
			// Sink Render Bridge: skip D3BFGConfig.cfg / autoexec.cfg / sound / game DLL / session / menus
			cvarSystem->SetCVarString( "r_graphicsAPI", "vulkan" );
			cvarSystem->SetCVarInteger( "r_fullscreen", 0 );
			cvarSystem->SetCVarInteger( "r_screenFraction", 100 );
			cvarSystem->SetCVarFloat( "r_znear", 1.0f );
			cvarSystem->SetCVarInteger( "r_shadowCacheStaticFrames", 3 );
			cvarSystem->SetCVarInteger( "com_productionMode", 0 );
			cvarSystem->SetCVarInteger( "r_useValidationLayers", 0 );
			cvarSystem->SetCVarInteger( "r_antiAliasing", 4 );

			StartupVariable( NULL );
			// Re-enforce headless invariants after StartupVariable so extra_args cannot spawn a window or break 1:1 depth/color sizing
			cvarSystem->SetCVarString( "r_graphicsAPI", "vulkan" );
			cvarSystem->SetCVarInteger( "r_fullscreen", 0 );
			cvarSystem->SetCVarInteger( "r_screenFraction", 100 );
			if( cvarSystem->GetCVarInteger( "r_antiAliasing" ) == 1 )
			{
				cvarSystem->SetCVarInteger( "r_antiAliasing", 4 );
			}
			InitSIMD();
			cvarSystem->ClearModifiedFlags( CVAR_ARCHIVE );

			renderSystem->InitBackend();
			renderSystem->Init();
			CaptureJobFpState();

			whiteMaterial = declManager->FindMaterial( "_white" );
			globalImages->LoadDeferredImages();

			declManager->Init2();
#if !defined( DMAP )
			// Register game-layer decl types and folders needed by the headless bridge to resolve
			// entityDefs, modelDefs, FX, particles, and articulated figures without game->Init().
			declManager->RegisterDeclType( "model",  DECL_MODELDEF,    idDeclAllocator<idDeclModelDef> );
			declManager->RegisterDeclType( "export", DECL_MODELEXPORT, idDeclAllocator<idDecl> );
			declManager->RegisterDeclFolder( "def",       ".def", DECL_ENTITYDEF );
			declManager->RegisterDeclFolder( "fx",        ".fx",  DECL_FX );
			declManager->RegisterDeclFolder( "particles", ".prt", DECL_PARTICLE );
			declManager->RegisterDeclFolder( "af",        ".af",  DECL_AF );
			declManager->FinishDeclRegistration();
#endif
			uiManager->Init();
			InitCommands();

			com_fullyInitialized = true;
#endif

			extern void SRB_RunBridgeServer( const char* pipeName );
			SRB_RunBridgeServer( renderBridgePipe.c_str() );
			return;
		}

		// exec the startup scripts
		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "exec default.cfg\n" );

#ifdef CONFIG_FILE
		// skip the config file if "safe" is on the command line
		if( !SafeMode() && !g_demoMode.GetBool() )
		{
			cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "exec " CONFIG_FILE "\n" );
		}
#endif

		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "exec autoexec.cfg\n" );

		// run cfg execution
		cmdSystem->ExecuteCommandBuffer();

		// re-override anything from the config files with command line args
		StartupVariable( NULL );

		// again, now that the config files have set com_simdMode and com_forceGenericSIMD
		InitSIMD();

		// if any archived cvars are modified after this, we will trigger a writing of the config file
		cvarSystem->ClearModifiedFlags( CVAR_ARCHIVE );

		// init OpenGL, which will open a window and connect sound and input hardware
		renderSystem->InitBackend();

		// Support up to 2 digits after the decimal point
		com_engineHz_denominator = 100LL * com_engineHz.GetFloat();
		com_engineHz_latched = com_engineHz.GetFloat();

		// start the sound system, but don't do any hardware operations yet
		soundSystem->Init();

		// initialize the renderSystem data structures
		renderSystem->Init();
		CaptureJobFpState(); //puncho - C1a: renderer init has established the main-thread controls

		whiteMaterial = declManager->FindMaterial( "_white" );

		if( idStr::Icmp( sys_lang.GetString(), ID_LANG_FRENCH ) == 0 )
		{
			// If the user specified french, we show french no matter what SKU
			splashScreen = declManager->FindMaterial( "guis/assets/splash/legal_french" );
		}
		else if( idStr::Icmp( defaultLang, ID_LANG_FRENCH ) == 0 )
		{
			// If the lead sku is french (ie: europe), display figs
			splashScreen = declManager->FindMaterial( "guis/assets/splash/legal_figs" );
		}
		else
		{
			// Otherwise show it in english
			splashScreen = declManager->FindMaterial( "guis/assets/splash/legal_english" );
		}

		// SP: Load in the splash screen images.
		globalImages->LoadDeferredImages();

		const int legalMinTime = 4000;
		const char* introVideo = NULL;
		if( !com_skipIntroVideos.GetBool() &&
			( fileSystem->UsingResourceBuild() || ( fileSystem->UsingSmfFiles() && !fileSystem->IsDoom2004() ) ) )
		{
#if defined( USE_FFMPEG )
			if( fileSystem->FindFile( "video/loadvideo.bik" ) == FIND_YES ||
				fileSystem->FindFile( "video/loadvideo.mp4" ) == FIND_YES ||
				fileSystem->FindFile( "video/loadvideo.webm" ) == FIND_YES )
			{
				introVideo = "video\\loadvideo.bik";
			}
			else if( fileSystem->FindFile( "video/idlogo.roq" ) == FIND_YES )
			{
				introVideo = "video/idlogo.roq";
			}
			else if( fileSystem->FindFile( "video/idlogo.RoQ" ) == FIND_YES )
			{
				introVideo = "video/idlogo.RoQ";
			}
#elif defined( USE_BINKDEC )
			if( fileSystem->FindFile( "video/loadvideo.bik" ) == FIND_YES )
			{
				introVideo = "video\\loadvideo.bik";
			}
			else if( fileSystem->FindFile( "video/idlogo.roq" ) == FIND_YES ||
				fileSystem->FindFile( "video/idlogo.RoQ" ) == FIND_YES )
			{
				introVideo = "video/idlogo.roq";
			}
#else
			if( fileSystem->FindFile( "video/idlogo.roq" ) == FIND_YES ||
				fileSystem->FindFile( "video/idlogo.RoQ" ) == FIND_YES )
			{
				introVideo = "video/idlogo.roq";
			}
#endif
		}
		const bool showSplash = true;
		if( introVideo != NULL )
		{
			RenderBink( introVideo );
			RenderSplash();
			RenderSplash();
		}
		else if( showSplash )
		{
			idLib::Printf( "Skipping Intro Videos!\n" );
			// display the legal splash screen
			// No clue why we have to render this twice to show up...
			RenderSplash();
			// SRS - OSX needs this for some OpenGL drivers, otherwise renders leftover image before splash
			RenderSplash();
		}

		int legalStartTime = Sys_Milliseconds();
		declManager->Init2();

		// initialize string database so we can use it for loading messages
		InitLanguageDict();

		//puncho start - MP-A4 (plans/phase1/00-PLAN.md K26, K27): the game's clip and radius queries take their
		// MAX_GENTITIES lists from this arena, not the stack. The main thread runs game code too (com_smp 0, map
		// loads, console commands), never at the same time as the game thread, so both use this one arena
		gameScratchStack.Init( com_gameScratchKB.GetInteger() * 1024, com_gameScratchKB.GetName() );
		threadScratchStack = &gameScratchStack;
		//puncho end

		// spawn the game thread, even if we are going to run without SMP
		// one meg stack, because it can parse decls from gui surfaces (unfortunately)
		// use a lower priority so job threads can run on the same core
		gameThread.StartWorkerThread( "Game/Draw", CORE_1B, THREAD_BELOW_NORMAL, 0x100000 );
		// boost this thread's priority, so it will prevent job threads from running while
		// the render back end still has work to do

		// init the user command input code
		usercmdGen->Init();

		Sys_SetRumble( 0, 0, 0 );

		// initialize the user interfaces
		uiManager->Init();

		// startup the script debugger
		// DebuggerServerInit();

		// Init tool commands
		InitCommands();

		// load the game dll
		LoadGameDLL();

		// On the PC touch them all so they get included in the resource build
		if( !fileSystem->UsingResourceBuild() && !fileSystem->UsingSmfFiles() )
		{
			declManager->FindMaterial( "guis/assets/splash/legal_english" );
			declManager->FindMaterial( "guis/assets/splash/legal_french" );
			declManager->FindMaterial( "guis/assets/splash/legal_figs" );
			// register the japanese font so it gets included
			renderSystem->RegisterFont( "DFPHeiseiGothicW7" );
			// Make sure all videos get touched because you can bring videos from one map to another, they need to be included in all maps
			for( int i = 0; i < declManager->GetNumDecls( DECL_VIDEO ); i++ )
			{
				declManager->DeclByIndex( DECL_VIDEO, i );
			}
		}

#if ENABLE_LEGACY_RESOURCES
		fileSystem->UnloadResourceContainer( "_ordered" );
#endif

		// the same idRenderWorld will be used for all games
		// and demos, insuring that level specific models
		// will be freed
		renderWorld = renderSystem->AllocRenderWorld();
		soundWorld = soundSystem->AllocSoundWorld( renderWorld );

		menuSoundWorld = soundSystem->AllocSoundWorld( NULL );
		menuSoundWorld->PlaceListener( vec3_origin, mat3_identity, 0 );

		// init the session
		session->Initialize();
		session->InitializeSoundRelatedSystems();

		InitializeMPMapsModes();

		// leaderboards need to be initialized after InitializeMPMapsModes, which populates the MP Map list.
		if( game != NULL )
		{
			game->Leaderboards_Init();
		}

		CreateMainMenu();

		commonDialog.Init();

		// load the console history file
		consoleHistory.LoadHistoryFile();

		AddStartupCommands();

		StartMenu( true );
// SRS - changed ifndef to ifdef since legalMinTime should apply to retail builds, not dev builds
#ifdef ID_RETAIL
		while( Sys_Milliseconds() - legalStartTime < legalMinTime )
		{
			RenderSplash();
			Sys_GenerateEvents();
			Sys_Sleep( 10 );
		};
#endif

		// print all warnings queued during initialization
		PrintWarnings();

		// remove any prints from the notify lines
		console->ClearNotifyLines();

		CheckStartupStorageRequirements();


		if( preload_CommonAssets.GetBool() && ( fileSystem->UsingResourceBuild() || ( fileSystem->UsingSmfFiles() && !fileSystem->IsDoom2004() ) ) )
		{
			idPreloadManifest manifest;
			manifest.LoadManifest( "_common.preload" );
			globalImages->Preload( manifest, false );
			soundSystem->Preload( manifest );
		}

		fileSystem->EndLevelLoad();

		// RB begin
#if defined(USE_DOOMCLASSIC)
		// Initialize support for Doom classic.
		// Register procedural image BEFORE FindMaterial("_doomClassic") so the implicit
		// material reuses it without probing disk, and LoadDeferredImages()/reloadImages
		// allocate and regenerate it cleanly via generatorFunction.
		struct DoomClassicImageGenerator
		{
			static void R_DoomClassicImage( idImage* image, nvrhi::ICommandList* commandList )
			{
				// Upload a 1x1 opaque black placeholder (validly initialized/transitioned at negligible VRAM).
				// When Doom Classic runs, UploadScratch(data, DOOMCLASSIC_RENDERWIDTH, DOOMCLASSIC_RENDERHEIGHT)
				// sees 1 != DOOMCLASSIC_RENDERWIDTH, sets opts.isDynamic = true, and reallocates for dynamic ring rotation.
				const byte black[4] = { 0, 0, 0, 255 };
				image->GenerateImage( black, 1, 1, TF_LINEAR, TR_REPEAT, TD_LOOKUP_TABLE_RGBA, commandList );
			}
		};
		globalImages->ImageFromFunction( "_doomClassic", &DoomClassicImageGenerator::R_DoomClassicImage );
		doomClassicMaterial = declManager->FindMaterial( "_doomClassic" );
#endif
		// RB end

		com_fullyInitialized = true;

		globalImages->LoadDeferredImages();

		// No longer need the splash screen
		if( splashScreen != NULL )
		{
			for( int i = 0; i < splashScreen->GetNumStages(); i++ )
			{
				idImage* image = splashScreen->GetStage( i )->texture.image;
				if( image != NULL )
				{
					image->PurgeImage();
				}
			}
		}

		Printf( "--- Common Initialization Complete ---\n" );

		idLib::Printf( "QA Timing IIS: %06dms\n", Sys_Milliseconds() );
	}
	catch( idException& )
	{
		Sys_Error( "Error during initialization" );
	}
}

/*
=================
idCommonLocal::Shutdown
=================
*/
void idCommonLocal::Shutdown()
{

	if( com_shuttingDown )
	{
		return;
	}
	com_shuttingDown = true;

	// WP-RR8 (T1.4 & T1.12): Stop render stall watchdog and release pacer timer before GPU/thread teardown.
	extern void ShutdownRenderWatchdog();
	extern void ShutdownFramePacer();
	ShutdownRenderWatchdog();
	ShutdownFramePacer();
	InputReplay_Shutdown();

	if( isRenderBridge )
	{
#if defined( _WIN32 )
		ImGuiHook::Destroy();
		if( renderWorld != NULL )
		{
			renderSystem->FreeRenderWorld( renderWorld );
			renderWorld = NULL;
		}
		if( uiManager != NULL )
		{
			uiManager->Shutdown();
		}
#endif
		if( eventLoop != NULL )
		{
			eventLoop->Shutdown();
		}
		if( declManager != NULL )
		{
			declManager->Shutdown();
		}
#if defined( _WIN32 )
		if( renderSystem != NULL )
		{
			renderSystem->Shutdown();
		}
#endif
		if( parallelJobManager != NULL )
		{
			parallelJobManager->Shutdown();
		}
		if( session != NULL )
		{
			DrainPendingSave();
		}
		saveFile.Clear( true );
		stringsFile.Clear( true );
		CloseLogFile();
		consoleHistory.Shutdown();
		if( fileSystem != NULL )
		{
			fileSystem->Shutdown( false );
		}
		if( console != NULL )
		{
			console->Shutdown();
		}
		if( cvarSystem != NULL )
		{
			cvarSystem->Shutdown();
		}
		if( cmdSystem != NULL )
		{
			cmdSystem->Shutdown();
		}
		idLib::ShutDown();
		return;
	}

	// Flush open System Options changes, D3BFGConfig.cfg, and any pending profile.bin save before terminating saves
	if( com_fullyInitialized && idLib::IsMainThread() )
	{
		if( SystemOptions::IsOpen() )
		{
			SystemOptions::Close( false );
		}
		WriteConfiguration();
		if( session != NULL && session->HasSignInManager() )
		{
			for( int pass = 0; pass < 2; ++pass )
			{
				idLocalUser* user = session->GetSignInManager().GetMasterLocalUser();
				if( user != NULL && user->GetProfile() != NULL )
				{
					user->GetProfileMgr().Pump();
				}
				session->GetSaveGameManager().WaitForAllProcessors();
			}
		}
	}

	if( session != NULL )
	{
		DrainPendingSave();
	}

	// Kill any pending saves...
	printf( "session->GetSaveGameManager().CancelToTerminate();\n" );
	session->GetSaveGameManager().CancelToTerminate();

	// kill sound first
	printf( "soundSystem->StopAllSounds();\n" );
	soundSystem->StopAllSounds();

	// shutdown the script debugger
	// DebuggerServerShutdown();

	printf( "Stop();\n" );
	Stop();

	printf( "CleanupShell();\n" );
	CleanupShell();

	printf( "delete loadGUI;\n" );
	delete loadGUI;
	loadGUI = NULL;

	printf( "ImGuiHook::Destroy();\n" );
	ImGuiHook::Destroy();

	printf( "delete renderWorld;\n" );
	// SRS - Call FreeRenderWorld() vs. delete, otherwise worlds list not updated on shutdown
	renderSystem->FreeRenderWorld( renderWorld );
	renderWorld = NULL;

	printf( "delete soundWorld;\n" );
	// SRS - Call FreeSoundWorld() vs. delete, otherwise soundWorlds list not updated and can segfault in soundSystem->Shutdown()
	soundSystem->FreeSoundWorld( soundWorld );
	soundWorld = NULL;

	printf( "delete menuSoundWorld;\n" );
	// SRS - Call FreeSoundWorld() vs. delete, otherwise soundWorlds list not updated and can segfault in soundSystem->Shutdown()
	soundSystem->FreeSoundWorld( menuSoundWorld );
	menuSoundWorld = NULL;

	// shut down the session
	printf( "session->ShutdownSoundRelatedSystems();\n" );
	session->ShutdownSoundRelatedSystems();
	printf( "session->Shutdown();\n" );
	session->Shutdown();

	// shutdown, deallocate leaderboard definitions.
	if( game != NULL )
	{
		printf( "game->Leaderboards_Shutdown();\n" );
		game->Leaderboards_Shutdown();
	}

	// shut down the user interfaces
	printf( "uiManager->Shutdown();\n" );
	uiManager->Shutdown();

	// shut down the user command input code
	printf( "usercmdGen->Shutdown();\n" );
	usercmdGen->Shutdown();

	// shut down the event loop
	printf( "eventLoop->Shutdown();\n" );
	eventLoop->Shutdown();

	// shutdown the decl manager
	// SRS - Note this also shuts down all cinematic resources, including cinematic audio voices
	printf( "declManager->Shutdown();\n" );
	declManager->Shutdown();

	// shut down the renderSystem
	// SRS - Note this also shuts down any testVideo resources, including cinematic audio voices
	printf( "renderSystem->Shutdown();\n" );
	renderSystem->Shutdown();

	// shut down the sound system
	// SRS - Shut down sound system after decl manager and render system so cinematic audio voices are destroyed first
	// Important for XAudio2 where the mastering voice cannot be destroyed if any other voices exist
	printf( "soundSystem->Shutdown();\n" );
	soundSystem->Shutdown();

	printf( "commonDialog.Shutdown();\n" );
	commonDialog.Shutdown();

	// unload the game dll
	printf( "UnloadGameDLL();\n" );
	UnloadGameDLL();

	//puncho start - MP-A4
	printf( "gameScratchStack.Shutdown();\n" );
	gameScratchStack.Shutdown();
	//puncho end

	printf( "saveFile.Clear( true );\n" );
	saveFile.Clear( true );
	printf( "stringsFile.Clear( true );\n" );
	stringsFile.Clear( true );

	// only shut down the log file after all output is done
	printf( "CloseLogFile();\n" );
	CloseLogFile();

	// flush and release console history before shutting down the file system
	consoleHistory.Shutdown();

	// shut down the file system
	printf( "fileSystem->Shutdown( false );\n" );
	fileSystem->Shutdown( false );

	// shut down non-portable system services
	printf( "Sys_Shutdown();\n" );
	Sys_Shutdown();

	// shut down the console
	printf( "console->Shutdown();\n" );
	console->Shutdown();

	// shut down the key system
	printf( "idKeyInput::Shutdown();\n" );
	idKeyInput::Shutdown();

	// shut down the cvar system
	printf( "cvarSystem->Shutdown();\n" );
	cvarSystem->Shutdown();

	// shut down the console command system
	printf( "cmdSystem->Shutdown();\n" );
	cmdSystem->Shutdown();

	// free any buffered warning messages
	printf( "ClearWarnings( GAME_NAME \" shutdown\" );\n" );
	ClearWarnings( GAME_NAME " shutdown" );
	printf( "warningCaption.Clear();\n" );
	warningCaption.Clear();
	printf( "errorList.Clear();\n" );
	errorList.Clear();

	// shutdown idLib
	printf( "idLib::ShutDown();\n" );
	idLib::ShutDown();
}

/*
========================
idCommonLocal::CreateMainMenu
========================
*/
void idCommonLocal::CreateMainMenu()
{
	if( game != NULL )
	{
		// note which media we are going to need to load
		declManager->BeginLevelLoad();
		renderSystem->BeginLevelLoad();
		soundSystem->BeginLevelLoad();
		uiManager->BeginLevelLoad();

		// create main inside an "empty" game level load - so assets get
		// purged automagically when we transition to a "real" map
		game->Shell_CreateMenu( false );
		game->Shell_Show( true );
		game->Shell_SyncWithSession();

		// load
		renderSystem->EndLevelLoad();
		vertexCache.EndStaticLoad();	//puncho - static index (2R R3.3): the menu's load has no interactions: its static window ends here
		//puncho - P5-4 (DR-166): the sound system's level load must end before the decl manager's; ParseShader in sound/snd_shader.cpp pins by the sound system's flag
		soundSystem->EndLevelLoad();
		declManager->EndLevelLoad();
		uiManager->EndLevelLoad( "" );
	}
}

/*
===============
idCommonLocal::Stop

called on errors and game exits
===============
*/
void idCommonLocal::Stop( bool resetSession )
{
	if( idLib::IsMainThread() )
	{
		gameThread.WaitForThread();
	}
	ClearWipe();

	// clear mapSpawned and demo playing flags
	UnloadMap();

	//puncho - static index (2R R3.3): a level load or an interaction slice that an error or a timeout ended has its static window
	// closed here; with no window open this does nothing
	vertexCache.CancelStaticLoad();

	soundSystem->StopAllSounds();

	insideUpdateScreen = false;
	insideExecuteMapChange = false;
	//puncho start - R1.3: a save load that errors out of ExecuteMapChange skips the frame's reset of
	// savegameFile, and the next map would restore that save again ("Unknown class ''")
	mapSpawnData.savegameFile = NULL;
	//puncho end

	// drop all guis
	ExitMenu();

	if( resetSession )
	{
		session->QuitMatchToTitle();
	}
}

/*
===============
idCommonLocal::BusyWait
===============
*/
void idCommonLocal::BusyWait()
{
	Sys_GenerateEvents();

	const bool captureToImage = false;
	UpdateScreen( captureToImage );

	session->UpdateSignInManager();
	session->Pump();
}


static void SJ_SelfTest_f( const idCmdArgs& args )
{
	sjProbe_t probe = {};
	const bool passed = SJ_RunProbe( probe );
	common->Printf( "sunkJolt self-test %s, stage %s, update %u, workers %d, height %.6f u, sleeping %d\n",
		passed ? "PASS" : "FAIL", probe.stage, probe.updateError, probe.workers, probe.heightUnits, probe.sleeping ? 1 : 0 );
}

namespace
{
struct commonMapCompletionBridge_t
{
	idCmdCompletionList*	out;
	const char*				cmdName;
	int						cmdNameLen;
};

thread_local commonMapCompletionBridge_t tlsCommonMapBridge = { NULL, NULL, 0 };

class idScopedCommonMapBridge
{
public:
	idScopedCommonMapBridge( idCmdCompletionList* out, const char* cmdName ) :
		previous( tlsCommonMapBridge )
	{
		tlsCommonMapBridge.out = out;
		tlsCommonMapBridge.cmdName = cmdName;
		tlsCommonMapBridge.cmdNameLen = ( cmdName != NULL ) ? idStr::Length( cmdName ) : 0;
	}

	~idScopedCommonMapBridge()
	{
		tlsCommonMapBridge = previous;
	}

private:
	idScopedCommonMapBridge( const idScopedCommonMapBridge& );
	idScopedCommonMapBridge& operator=( const idScopedCommonMapBridge& );

	commonMapCompletionBridge_t previous;
};

void Common_MapBridgeCallback( const char* s )
{
	const commonMapCompletionBridge_t& bridge = tlsCommonMapBridge;
	if( bridge.out == NULL || s == NULL )
	{
		return;
	}

	const char* cand = s;
	if( bridge.cmdName != NULL && bridge.cmdNameLen > 0 )
	{
		if( idStr::Icmpn( cand, bridge.cmdName, bridge.cmdNameLen ) == 0 && cand[bridge.cmdNameLen] == ' ' )
		{
			cand += bridge.cmdNameLen + 1;
		}
	}

	if( cand[0] == '\0' )
	{
		return;
	}

	const int candLen = idStr::Length( cand );
	const bool isDir = ( candLen > 0 && cand[candLen - 1] == '/' );
	const uint8 flags = isDir ? static_cast<uint8>( CMD_CAND_DIRECTORY | CMD_CAND_NO_SPACE ) : static_cast<uint8>( CMD_CAND_NONE );
	bridge.out->AddCandidate( cand, isDir ? "[DIR]" : "[MAP]", NULL, flags );
}

void Common_EmitMapCandidates( const char* cmdName, const char* prefix, idCmdCompletionList& out )
{
	if( cmdSystem == NULL || cmdName == NULL )
	{
		return;
	}

	idCmdArgs mapArgs;
	const char* argv[2] = { cmdName, ( prefix != NULL ) ? prefix : "" };
	mapArgs.SetArgs( 2, argv );

	idScopedCommonMapBridge scope( &out, cmdName );
	idCmdSystem::ArgCompletion_MapName( mapArgs, Common_MapBridgeCallback );
}

struct dmapSwitchDef_t
{
	const char*	name;
	int			paramCount;
	const char*	description;
};

static const dmapSwitchDef_t dmapSwitches[] =
{
	// Parameter-taking switches
	{ "blockSize",			3,	"set BSP block size <x> <y> <z>" },
	{ "chunkGrid",			1,	"cut world surfaces on grid (0, 128..1024)" },
	{ "aasTypes",			1,	"compile only listed AAS types <type+type>" },
	// Zero-parameter switches
	{ "noFlood",			0,	"skip outside flood-fill leak check" },
	{ "noOpt",				0,	"skip triangle mesh optimization" },
	{ "noCM",				0,	"skip collision model (.cm) generation" },
	{ "noAAS",				0,	"skip AAS navigation compilation" },
	{ "glview",				0,	"export debug geometry visuals" },
	{ "debug",				0,	"export debug geometry visuals" },
	{ "v",					0,	"enable verbose dmap logging" },
	{ "verbose",			0,	"enable verbose dmap logging" },
	{ "noClipSides",		0,	"skip clipping brush sides" },
	{ "noLightCarve",		0,	"skip carving surfaces against lights" },
	{ "lightCarve",			0,	"enable carving surfaces against lights" },
	{ "noCarve",			0,	"disable full brush carving" },
	{ "noTjunc",			0,	"skip T-junction fixing (implies noOpt)" },
	{ "noCurves",			0,	"ignore patch curves during compile" },
	{ "noModels",			0,	"ignore model brushes during compile" },
	{ "noMerge",			0,	"skip merging coplanar triangles" },
	{ "noAcoustic",			0,	"skip acoustic mesh export and bake" },
	{ "noAcousticBake",		0,	"export .sndmesh but skip acoustic bake" },
	{ "acousticFast",		0,	"fast lower-ray acoustic bake" },
	{ "obj",				0,	"export compiled map geometry to .obj" },
	{ "asciiTree",			0,	"print ASCII BSP tree dump" },
	{ "draw",				0,	"enable live BSP draw progress" },
	{ "altsplit",			0,	"use alternate BSP split weights" },
	{ "verboseentities",	0,	"enable verbose entity logging" }
};

void Dmap_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex < 1 )
	{
		return;
	}

	const int numSwitches = static_cast<int>( sizeof( dmapSwitches ) / sizeof( dmapSwitches[0] ) );
	uint64 usedMask = 0;
	int skipParams = 0;
	const char* lastParamSwitch = NULL;
	bool hasMap = false;

	const int priorEnd = Min( ctx.argIndex, ctx.args.Argc() );
	for( int i = 1; i < priorEnd; i++ )
	{
		const char* tok = ctx.args.Argv( i );
		if( tok == NULL || tok[0] == '\0' )
		{
			continue;
		}

		if( skipParams > 0 )
		{
			skipParams--;
			continue;
		}

		if( tok[0] == '-' )
		{
			tok++;
			if( tok[0] == '\0' )
			{
				continue;
			}
		}

		int matchedIdx = -1;
		for( int s = 0; s < numSwitches; s++ )
		{
			if( idStr::Icmp( tok, dmapSwitches[s].name ) == 0 )
			{
				matchedIdx = s;
				break;
			}
		}

		if( matchedIdx != -1 )
		{
			usedMask |= ( 1ULL << matchedIdx );
			if( dmapSwitches[matchedIdx].paramCount > 0 )
			{
				skipParams = dmapSwitches[matchedIdx].paramCount;
				lastParamSwitch = dmapSwitches[matchedIdx].name;
			}
		}
		else
		{
			hasMap = true;
		}
	}

	if( skipParams > 0 )
	{
		if( lastParamSwitch != NULL && idStr::Icmp( lastParamSwitch, "chunkGrid" ) == 0 )
		{
			out.AddCandidate( "0", "[GRID]", "no world grid cut" );
			out.AddCandidate( "128", "[GRID]", "128-unit world grid" );
			out.AddCandidate( "256", "[GRID]", "256-unit world grid" );
			out.AddCandidate( "512", "[GRID]", "512-unit world grid" );
			out.AddCandidate( "1024", "[GRID]", "1024-unit world grid" );
		}
		return;
	}

	if( hasMap )
	{
		return;
	}

	const char* prefix = ( ctx.prefix != NULL ) ? ctx.prefix : "";
	if( strchr( prefix, '/' ) == NULL && strchr( prefix, '\\' ) == NULL )
	{
		const bool hyphenPrefixed = ( prefix[0] == '-' );
		idStr optName;
		for( int s = 0; s < numSwitches; s++ )
		{
			if( ( usedMask & ( 1ULL << s ) ) == 0 )
			{
				if( hyphenPrefixed )
				{
					optName = "-";
					optName.Append( dmapSwitches[s].name );
					out.AddCandidate( optName.c_str(), "[OPT]", dmapSwitches[s].description );
				}
				else
				{
					out.AddCandidate( dmapSwitches[s].name, "[OPT]", dmapSwitches[s].description );
				}
			}
		}
	}

	Common_EmitMapCandidates( "dmap", prefix, out );
}

void BakeAcoustics_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex < 1 )
	{
		return;
	}

	bool hasFast = false;
	bool hasMap = false;

	const int priorEnd = Min( ctx.argIndex, ctx.args.Argc() );
	for( int i = 1; i < priorEnd; i++ )
	{
		const char* tok = ctx.args.Argv( i );
		if( tok == NULL || tok[0] == '\0' )
		{
			continue;
		}

		if( !hasFast && idStr::Icmp( tok, "fast" ) == 0 )
		{
			hasFast = true;
		}
		else
		{
			hasMap = true;
		}
	}

	if( hasMap )
	{
		return;
	}

	const char* prefix = ( ctx.prefix != NULL ) ? ctx.prefix : "";
	if( !hasFast && strchr( prefix, '/' ) == NULL && strchr( prefix, '\\' ) == NULL )
	{
		out.AddCandidate( "fast", "[OPT]", "fast lower-ray acoustic bake" );
	}

	Common_EmitMapCandidates( "bakeAcoustics", prefix, out );
}
}

/*
===============
idCommonLocal::InitCommands
===============
*/
void idCommonLocal::InitCommands()
{
	cmdSystem->AddCommand( "sj_selfTest", SJ_SelfTest_f, CMD_FL_TOOL, "runs an isolated Jolt drop test using map workers when available" );
	// compilers
	cmdSystem->AddCommandEx( "dmap", Dmap_f, CMD_FL_TOOL, "compiles a map", Dmap_Complete_f );
	cmdSystem->AddCommandEx( "bakeAcoustics", BakeAcoustics_f, CMD_FL_TOOL, "bakeAcoustics [fast] <map>: bakes the room acoustics of a compiled map from its .sndmesh", BakeAcoustics_Complete_f ); //puncho - SB2-I
	cmdSystem->AddCommand( "phononInfo", PhononInfo_f, CMD_FL_TOOL, "loads phonon.dll beside the executable, creates and releases a context, unloads it, prints the times" ); //puncho - SB0
	cmdSystem->AddCommand( "runAAS", RunAAS_f, CMD_FL_TOOL, "compiles an AAS file for a map", idCmdSystem::ArgCompletion_MapName );
	cmdSystem->AddCommand( "runAASDir", RunAASDir_f, CMD_FL_TOOL, "compiles AAS files for all maps in a folder", idCmdSystem::ArgCompletion_MapName );
	cmdSystem->AddCommand( "runReach", RunReach_f, CMD_FL_TOOL, "calculates reachability for an AAS file", idCmdSystem::ArgCompletion_MapName );
	cmdSystem->AddCommand( "acousticEstimateSelfTest", AcousticEstimateSelfTest_f, CMD_FL_TOOL, "runs the acoustic bake's estimator and zoning on synthetic histograms, prints pass or fail per case" ); //puncho - SB2-E
}

/*
===============
idCommonLocal::WaitForSessionState
===============
*/
bool idCommonLocal::WaitForSessionState( idSession::sessionState_t desiredState )
{
	if( session->GetState() == desiredState )
	{
		return true;
	}

	while( true )
	{
		BusyWait();

		idSession::sessionState_t sessionState = session->GetState();
		if( sessionState == desiredState )
		{
			return true;
		}
		if( sessionState != idSession::LOADING &&
				sessionState != idSession::SEARCHING &&
				sessionState != idSession::CONNECTING &&
				sessionState != idSession::BUSY &&
				sessionState != desiredState )
		{
			return false;
		}

		Sys_Sleep( 10 );
	}
}

/*
========================
idCommonLocal::LeaveGame
========================
*/
void idCommonLocal::LeaveGame()
{
	gameThread.WaitForThread();
	gameThread.ClearSessionCommand();
	DrainPendingSave();
	game->ClearMapTransition();
	loadTransition = 0;
	transitionLoaded = false;
	//puncho - transitions (stage 3 review): the next load (another server, or CreateMainMenu's level load) is not
	// game-driven, and a new host's intents restart at sequence 1, so neither the flag nor the old epoch survives
	mapSpawnData.gameDriven = false;
	transitionSequence = transitionLastAccepted = 0;
	transitionLoadStartTime = 0;
	session->GetActingGameStateLobbyBase().CancelTransitionHold();
	const bool captureToImage = false;

	UpdateScreen( captureToImage );

	ResetNetworkingState();

	Stop( false );

	CreateMainMenu();

	StartMenu();
}

/*
===============
idCommonLocal::ProcessEvent
===============
*/
bool idCommonLocal::ProcessEvent( const sysEvent_t* event )
{
	// the System Options panel is modal over the shell: the console and an open dialog ( a display mode's
	// accept-or-revert timer ) come first, then it takes every event, Esc included, which below would close the
	// pause menu under it
	if( SystemOptions::IsOpen() )
	{
		if( console->Active() && event->evType == SE_KEY && event->evValue == K_ESCAPE && event->evValue2 == 1 )
		{
			if( console->IsModalOpen() )
			{
				console->ProcessEvent( event, false );
				return true;
			}
			console->Close();
			return true;
		}
		if( console->ProcessEvent( event, false ) )
		{
			return true;
		}
		if( Dialog().IsDialogActive() )
		{
			Dialog().HandleDialogEvent( event );
			return true;
		}
	}
	if( SystemOptions::HandleEvent( event ) )
	{
		return true;
	}

	// TRACK J ( J-d editor, V8 ): Escape is the light editor's while its panel has a light and the cursor ( the mouse is
	// released to the tools only then, and not during a right-mouse flight ): it cancels the light, or closes the popup or
	// the text field it is typed in ( LightEditor::KeyEvent decides ), instead of opening the pause menu over the panel.
	// Every other Escape goes on as before
	if( game && game->IsInGame() && !game->Shell_IsActive() && !game->CheckInCinematic()
			&& !console->Active()
			&& event->evType == SE_KEY && event->evValue == K_ESCAPE
			&& ImGuiTools::LightEditorIsOpen() && !ImGuiTools::EasyModeActive() && ImGuiTools::ReleaseMouseForTools() )
	{
		ImGuiHook::InjectSysEvent( event );
		return true;
	}

	// hitting escape anywhere brings up the menu
	if( game && game->IsInGame() )
	{
		if( event->evType == SE_KEY && event->evValue2 == 1 && ( event->evValue == K_ESCAPE || event->evValue == K_JOY9 ) )
		{
			if( event->evValue == K_ESCAPE && console->Active() && console->IsModalOpen() )
			{
				console->ProcessEvent( event, false );
				return true;
			}
			if( game->CheckInCinematic() )
			{
				game->SkipCinematicScene();
			}
			else
			{
				if( !game->Shell_IsActive() )
				{
					// menus / etc
					if( MenuEvent( event ) )
					{
						return true;
					}

					console->Close();

					StartMenu();
					return true;
				}
				else
				{
					console->Close();

					// menus / etc
					if( MenuEvent( event ) )
					{
						return true;
					}

					game->Shell_ClosePause();
				}
			}
		}
	}

	// let the pull-down console take it if desired
	if( console->ProcessEvent( event, false ) )
	{
		return true;
	}
	if( session->ProcessInputEvent( event ) )
	{
		return true;
	}

	if( Dialog().IsDialogActive() )
	{
		Dialog().HandleDialogEvent( event );
		return true;
	}

	// RB begin
#if defined(USE_DOOMCLASSIC)

	// Let Doom classic run events.
	if( IsPlayingDoomClassic() )
	{
		// Translate the event to Doom classic format.
		event_t classicEvent;
		if( event->evType == SE_KEY )
		{

			if( event->evValue2 == 1 )
			{
				classicEvent.type = ev_keydown;
			}
			else if( event->evValue2 == 0 )
			{
				classicEvent.type = ev_keyup;
			}

			DoomLib::SetPlayer( 0 );

			extern Globals* g;
			if( g != NULL )
			{
				classicEvent.data1 =  DoomLib::RemapControl( event->GetKey() );

				D_PostEvent( &classicEvent );
			}
			DoomLib::SetPlayer( -1 );
		}

		// Let the classics eat all events.
		return true;
	}
#endif
	// RB end

	// menus / etc
	if( MenuEvent( event ) )
	{
		return true;
	}

	if( ImGuiHook::InjectSysEvent( event ) )
	{
		return true;
	}

	// if we aren't in a game, force the console to take it
	if( !mapSpawned )
	{
		console->ProcessEvent( event, true );
		return true;
	}

	// in game, exec bindings for all key downs
	if( event->evType == SE_KEY && event->evValue2 == 1 )
	{
		idKeyInput::ExecKeyBinding( event->evValue );
		return true;
	}

	return false;
}

/*
========================
idCommonLocal::ResetPlayerInput
========================
*/
void idCommonLocal::ResetPlayerInput( int playerIndex )
{
	userCmdMgr.ResetPlayer( playerIndex );
}

// RB begin
#if defined(USE_DOOMCLASSIC)

/*
========================
idCommonLocal::SwitchToGame
========================
*/
void idCommonLocal::SwitchToGame( currentGame_t newGame )
{
	idealCurrentGame = newGame;
}

/*
========================
idCommonLocal::PerformGameSwitch
========================
*/
void idCommonLocal::PerformGameSwitch()
{
	// If the session state is past the menu, we should be in Doom 3.
	// This will happen if, for example, we accept an invite while playing
	// Doom or Doom 2.
	if( session->GetState() > idSession::IDLE )
	{
		idealCurrentGame = DOOM3_BFG;
	}

	if( currentGame == idealCurrentGame )
	{
		return;
	}

	if( idealCurrentGame == DOOM_CLASSIC || idealCurrentGame == DOOM2_CLASSIC )
	{
		// Pause Doom 3 sound.
		if( menuSoundWorld != NULL )
		{
			menuSoundWorld->Pause();
		}

		DoomLib::skipToNew = false;
		DoomLib::skipToLoad = false;

		// Reset match parameters for the classics.
		DoomLib::matchParms = idMatchParameters();

		// The classics use the usercmd manager too, clear it.
		userCmdMgr.SetDefaults();

		// Classics need a local user too.
		session->UpdateSignInManager();
		session->GetSignInManager().RegisterLocalUser( 0 );

		com_engineHz_denominator = 100LL * DOOM_CLASSIC_HZ;
		com_engineHz_latched = DOOM_CLASSIC_HZ;

		DoomLib::SetCurrentExpansion( idealCurrentGame );

	}
	else if( idealCurrentGame == DOOM3_BFG )
	{
		DoomLib::Interface.Shutdown();
		com_engineHz_denominator = 100LL * com_engineHz.GetFloat();
		com_engineHz_latched = com_engineHz.GetFloat();

		// Don't MoveToPressStart if we have an invite, we need to go
		// directly to the lobby.
		if( session->GetState() <= idSession::IDLE )
		{
			session->MoveToPressStart();
		}

		// Unpause Doom 3 sound.
		if( menuSoundWorld != NULL )
		{
			menuSoundWorld->UnPause();
		}
	}

	currentGame = idealCurrentGame;
}

#endif // #if defined(USE_DOOMCLASSIC)
// RB end

/*
==================
Common_WritePrecache_f
==================
*/
CONSOLE_COMMAND( writePrecache, "writes precache commands", NULL )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "USAGE: writePrecache <execFile>\n" );
		return;
	}
	idStr	str = args.Argv( 1 );
	str.DefaultFileExtension( ".cfg" );
	idFile* f = fileSystem->OpenFileWrite( str );
	declManager->WritePrecacheCommands( f );
	renderModelManager->WritePrecacheCommands( f );
	uiManager->WritePrecacheCommands( f );

	fileSystem->CloseFile( f );
}

/*
================
Common_Disconnect_f
================
*/
CONSOLE_COMMAND_SHIP( disconnect, "disconnects from a game", NULL )
{
	session->QuitMatch();
}

/*
===============
Common_Hitch_f
===============
*/
CONSOLE_COMMAND( hitch, "hitches the game", NULL )
{
	if( args.Argc() == 2 )
	{
		Sys_Sleep( atoi( args.Argv( 1 ) ) );
	}
	else
	{
		Sys_Sleep( 100 );
	}
}

CONSOLE_COMMAND( showStringMemory, "shows memory used by strings", NULL )
{
	idStr::ShowMemoryUsage_f( args );
}
CONSOLE_COMMAND( showDictMemory, "shows memory used by dictionaries", NULL )
{
	idDict::ShowMemoryUsage_f( args );
}
CONSOLE_COMMAND( listDictKeys, "lists all keys used by dictionaries", NULL )
{
	idDict::ListKeys_f( args );
}
CONSOLE_COMMAND( listDictValues, "lists all values used by dictionaries", NULL )
{
	idDict::ListValues_f( args );
}
CONSOLE_COMMAND( testSIMD, "test SIMD code", NULL )
{
	idSIMD::Test_f( args );
}
#if !defined( ID_RETAIL )
CONSOLE_COMMAND( simdTest, "simdTest [count] [seed]: checks the joint maths of every com_simdMode against the generic code, and times it", NULL )
{
	idSIMD::ParityTest_f( args );
}
#endif

// RB begin
CONSOLE_COMMAND( testFormattingSizes, "test printf format security", 0 )
{
	common->Printf( " sizeof( int32 ): %" PRIuSIZE " bytes\n", sizeof( int32 ) );
	common->Printf( " sizeof( int64 ): %" PRIuSIZE " bytes\n", sizeof( int64 ) );
}
// RB end
