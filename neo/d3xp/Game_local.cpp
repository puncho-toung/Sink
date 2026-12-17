/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2021 Robert Beckebans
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

#include "Game_local.h"

extern idCVar com_concurrencyStats; //puncho - P0
#include "../idlib/MapInline.h"	//puncho - P2b.1.10b: dmap's inline rule, shared

namespace ImGuiTools
{
void AfEditorClose();
bool LevelChangedOnDisk( idStr& file );
}

#if defined( USE_SOUND_MIXER )
#include "../tools/imgui/soundeditor/SoundEditor.h"	// puncho - DLE2e (R-DLE-4): the map teardown's forced close
//puncho - DLE r5 (AXDLEB-4): idlib's record of the file one parse read (Lexer.cpp), declared where it is used: idlib is
// built without USE_SOUND_MIXER and exports it with no header change
void	Lexer_ArmSourceRecord();
bool	Lexer_TakeSourceRecord( idStr& path, int& length, unsigned int& crc );
#endif

#ifdef GAME_DLL

	idSys* 						sys = NULL;
	idCommon* 					common = NULL;
	idCmdSystem* 				cmdSystem = NULL;
	idCVarSystem* 				cvarSystem = NULL;
	idFileSystem* 				fileSystem = NULL;
	idRenderSystem* 			renderSystem = NULL;
	idSoundSystem* 				soundSystem = NULL;
	idRenderModelManager* 		renderModelManager = NULL;
	idUserInterfaceManager* 	uiManager = NULL;
	idDeclManager* 				declManager = NULL;
	idAASFileManager* 			AASFileManager = NULL;
	idCollisionModelManager* 	collisionModelManager = NULL;
	idCVar* 					idCVar::staticVars = NULL;

	idCVar com_forceGenericSIMD( "com_forceGenericSIMD", "0", CVAR_BOOL | CVAR_SYSTEM, "force generic platform independent SIMD" );

#endif

idRenderWorld* 				gameRenderWorld = NULL;		// all drawing is done to this world
idSoundWorld* 				gameSoundWorld = NULL;		// all audio goes to this world

static gameExport_t			gameExport;

// global animation lib
idAnimManager				animationLib;

// the rest of the engine will only reference the "game" variable, while all local aspects stay hidden
idGameLocal					gameLocal;
idGame* 					game = &gameLocal;	// statically pointed at an idGameLocal

/*
===================
idGameLocal::GetSurfaceTypeString
===================
*/
const char* idGameLocal::GetSurfaceTypeString( const idDict& dict, const char* prefix, surfTypes_t type, bool useFootstepSuffix ) const
{
	const surfTypeInfo_t& info = idMaterial::GetSurfaceTypeInfo( type );
	const char* primaryName = useFootstepSuffix ? info.footstepSuffix : info.name;
	const char* val = "";
	if( primaryName != NULL && primaryName[0] != '\0' )
	{
		const idStr key = va_str( "%s%s", prefix, primaryName );
		val = dict.GetString( key.c_str() );
	}
	if( val[0] == '\0' && info.legacySurfType != info.type )
	{
		const surfTypeInfo_t& legacy = idMaterial::GetSurfaceTypeInfo( info.legacySurfType );
		const char* legacyName = useFootstepSuffix ? legacy.footstepSuffix : legacy.name;
		if( legacyName != NULL && legacyName[0] != '\0' )
		{
			const idStr legacyKey = va_str( "%s%s", prefix, legacyName );
			val = dict.GetString( legacyKey.c_str() );
		}
	}
	return val;
}

/*
===================
idGameLocal::GetSurfaceTypeString
===================
*/
const char* idGameLocal::GetSurfaceTypeString( const idDict& primary, const idDict& secondary, const char* prefix, surfTypes_t type ) const
{
	const surfTypeInfo_t& info = idMaterial::GetSurfaceTypeInfo( type );
	const idStr key = va_str( "%s%s", prefix, info.name );
	const char* val = primary.GetString( key.c_str() );
	if( val[0] == '\0' )
	{
		val = secondary.GetString( key.c_str() );
	}
	if( val[0] == '\0' && info.legacySurfType != info.type )
	{
		const surfTypeInfo_t& legacy = idMaterial::GetSurfaceTypeInfo( info.legacySurfType );
		const idStr legacyKey = va_str( "%s%s", prefix, legacy.name );
		val = primary.GetString( legacyKey.c_str() );
		if( val[0] == '\0' )
		{
			val = secondary.GetString( legacyKey.c_str() );
		}
	}
	return val;
}

/*
===================
idGameLocal::RandomSurfaceTypePrefix
===================
*/
const char* idGameLocal::RandomSurfaceTypePrefix( const idDict& primary, const idDict& secondary, const char* prefix, surfTypes_t type )
{
	const surfTypeInfo_t& info = idMaterial::GetSurfaceTypeInfo( type );
	const idStr key = va_str( "%s%s", prefix, info.name );
	const char* val = primary.RandomPrefix( key.c_str(), random );
	if( val[0] == '\0' )
	{
		val = secondary.RandomPrefix( key.c_str(), random );
	}
	if( val[0] == '\0' && info.legacySurfType != info.type )
	{
		const surfTypeInfo_t& legacy = idMaterial::GetSurfaceTypeInfo( info.legacySurfType );
		const idStr legacyKey = va_str( "%s%s", prefix, legacy.name );
		val = primary.RandomPrefix( legacyKey.c_str(), random );
		if( val[0] == '\0' )
		{
			val = secondary.RandomPrefix( legacyKey.c_str(), random );
		}
	}
	return val;
}

idCVar net_usercmd_timing_debug( "net_usercmd_timing_debug", "0", CVAR_BOOL, "Print messages about usercmd timing." );


idCVar net_refuseMapWithPeers( "net_refuseMapWithPeers", "1", CVAR_GAME | CVAR_BOOL, "refuse legacy game-driven map changes while session peers are connected" );
idCVar net_maxSkipReplicatedStatics( "net_maxSkipReplicatedStatics", "128", CVAR_NOCHEAT | CVAR_GAME | CVAR_INTEGER, "map-spawn nonreplicated entity budget; 0 disables", 0, 256 );
extern idCVar g_projectileCatchUp;

// List of all defs used by the player that will stay on the fast timeline
static const char* fastEntityList[] =
{
	"player_doommarine",
	"weapon_chainsaw",
	"weapon_fists",
	"weapon_flashlight",
	"weapon_rocketlauncher",
	"projectile_rocket",
	"weapon_machinegun",
	"projectile_bullet_machinegun",
	"weapon_pistol",
	"projectile_bullet_pistol",
	"weapon_handgrenade",
	"projectile_grenade",
	"weapon_bfg",
	"projectile_bfg",
	"weapon_chaingun",
	"projectile_chaingunbullet",
	"weapon_pda",
	"weapon_plasmagun",
	"projectile_plasmablast",
	"weapon_shotgun",
	"projectile_bullet_shotgun",
	"weapon_soulcube",
	"projectile_soulblast",
	"weapon_shotgun_double",
	"projectile_shotgunbullet_double",
	"weapon_grabber",
	"weapon_bloodstone_active1",
	"weapon_bloodstone_active2",
	"weapon_bloodstone_active3",
	"weapon_bloodstone_passive",
	NULL
};
/*
===========
GetGameAPI
============
*/
#if __MWERKS__
	#pragma export on
#endif
#if __GNUC__ >= 4
	#pragma GCC visibility push(default)
#endif
extern "C" gameExport_t* GetGameAPI( gameImport_t* import )
{
#if __MWERKS__
#pragma export off
#endif

	if( import->version == GAME_API_VERSION )
	{

		// set interface pointers used by the game
		sys							= import->sys;
		common						= import->common;
		cmdSystem					= import->cmdSystem;
		cvarSystem					= import->cvarSystem;
		fileSystem					= import->fileSystem;
		renderSystem				= import->renderSystem;
		soundSystem					= import->soundSystem;
		renderModelManager			= import->renderModelManager;
		uiManager					= import->uiManager;
		declManager					= import->declManager;
		AASFileManager				= import->AASFileManager;
		collisionModelManager		= import->collisionModelManager;
	}

	// set interface pointers used by idLib
	idLib::sys					= sys;
	idLib::common				= common;
	idLib::cvarSystem			= cvarSystem;
	idLib::fileSystem			= fileSystem;

	// setup export interface
	gameExport.version = GAME_API_VERSION;
	gameExport.game = game;
	gameExport.gameEdit = gameEdit;

	return &gameExport;
}
#if __GNUC__ >= 4
	#pragma GCC visibility pop
#endif

/*
===========
TestGameAPI
============
*/
void TestGameAPI()
{
	gameImport_t testImport = {};
	gameExport_t testExport;

	testImport.sys						= ::sys;
	testImport.common					= ::common;
	testImport.cmdSystem				= ::cmdSystem;
	testImport.cvarSystem				= ::cvarSystem;
	testImport.fileSystem				= ::fileSystem;
	testImport.renderSystem				= ::renderSystem;
	testImport.soundSystem				= ::soundSystem;
	testImport.renderModelManager		= ::renderModelManager;
	testImport.uiManager				= ::uiManager;
	testImport.declManager				= ::declManager;
	testImport.AASFileManager			= ::AASFileManager;
	testImport.collisionModelManager	= ::collisionModelManager;

	testExport = *GetGameAPI( &testImport );
}

/*
===========
idGameLocal::idGameLocal
============
*/
idGameLocal::idGameLocal()
{
	Clear();
}

/*
===========
idGameLocal::Clear
============
*/
void idGameLocal::Clear()
{
	numDormantSources = 0;
	dormantWakesRemaining = 0;
	dormantWorldRadius = 0.0f;	//puncho - P2b.2.2b-ii: LoadMap reads it
	memset( &mapClipStart, 0, sizeof( mapClipStart ) );
	mapAllocStart = 0;
	mapAllocTic = 0;
	worldTimeBase = 0;
	skipReplicatedStatics = 0;
	int i;

	serverInfo.Clear();
	numClients = 0;
	for( i = 0; i < MAX_CLIENTS; i++ )
	{
		persistentPlayerInfo[i].Clear();
	}
	memset( entities, 0, sizeof( entities ) );
	ResetEntityBudgets( false );
	memset( spawnIds, -1, sizeof( spawnIds ) );
	firstFreeEntityIndex[0] = 0;
	firstFreeEntityIndex[1] = ENTITYNUM_FIRST_NON_REPLICATED;
	num_entities = 0;
	spawnedEntities.Clear();
	numSpawnedEntities = 0;	//puncho - P2b.0.3
	activeEntities.Clear();
	entityHot.Clear();	//puncho - P2b.2.1a
	numEntitiesToDeactivate = 0;
	sortPushers = false;
	sortTeamMasters = false;
	persistentLevelInfo.Clear();
	memset( globalShaderParms, 0, sizeof( globalShaderParms ) );
	random.SetSeed( 0 );
	world = NULL;
	frameCommandThread = NULL;
	testmodel = NULL;
	testFx = NULL;
	clip.Shutdown();
	pvs.Shutdown();
	sessionCommand.Clear();
	locationEntities = NULL;
	smokeParticles = NULL;
	editEntities = NULL;
	dynamicBounce.Clear();
	entityHash.Clear( 1024, MAX_GENTITIES );
	cinematicSkipTime = 0;
	cinematicStopTime = 0;
	cinematicMaxSkipTime = 0;
	listenerCutPending = 0;		//puncho - R-E6-7
	inCinematic = false;
	framenum = 0;
	previousTime = 0;
	time = 0;
	vacuumAreaNum = 0;
	mapFileName.Clear();
	mapFile = NULL;
	//puncho start - identity (P1-A2)
	memset( slotGen, 0, sizeof( slotGen ) );
	forcedGenEntityNum = -1;
	forcedGen = 0;
	mapSpawnCount = 0;
	clientSpawnCensus.Clear();
	//puncho end
	//puncho start - R6
	memset( &netInterest, 0, sizeof( netInterest ) );
	netInterest.mapOrdinalEnd = MAX_CLIENTS;
	netInterest.authoredSlot = -1;
	//puncho end
	memset( hitClaimRefusals, 0, sizeof( hitClaimRefusals ) );	//puncho - P0-m8
	camera = NULL;
	aasList.Clear();
	aasNames.Clear();
	lastAIAlertEntity = NULL;
	lastAIAlertTime = 0;
	spawnArgs.Clear();
	gravity.Set( 0, 0, -1 );
	playerPVS.h = ( unsigned int ) - 1;
	playerConnectedAreas.h = ( unsigned int ) - 1;
	gamestate = GAMESTATE_UNINITIALIZED;
	skipCinematic = false;
	influenceActive = false;

	realClientTime = 0;
	isNewFrame = true;
	clientSmoothing = 0.1f;
	entityDefBits = 0;

	nextGibTime = 0;
	globalMaterial = NULL;
	newInfo.Clear();
	lastGUIEnt = NULL;
	lastGUI = 0;

	eventQueue.Init();
	savedEventQueue.Init();

	shellHandler = NULL;
	selectedGroup = 0;
	portalSkyEnt			= NULL;
	portalSkyActive			= false;

	ResetSlowTimeVars();

	lastCmdRunTimeOnClient.Zero();
	lastCmdRunTimeOnServer.Zero();

	//puncho start - ai-harness
	ClearAIStats();
	aiProfileFile = NULL;
	aiProfileLen = 0;
	//puncho end
}

/*
===========
idGameLocal::Init

  initialize the game object, only happens once at startup, not each level load
============
*/
void idGameLocal::Init()
{
	worldStore.Clear();
	const idDict* dict;
	idAAS* aas;

#ifndef GAME_DLL

	TestGameAPI();

#else

	// initialize idLib
	idLib::Init();

	// register static cvars declared in the game
	idCVar::RegisterStaticVars();

	// initialize processor specific SIMD
	idSIMD::InitProcessor( "game", com_forceGenericSIMD.GetBool() );

#endif

	Printf( "--------- Initializing Game ----------\n" );
	Printf( "gamename: %s\n", GAME_VERSION );
	Printf( "gamedate: %s\n", ID__DATE__ );

	// register game specific decl types
	declManager->RegisterDeclType( "mapGraph", DECL_MAPGRAPH, idDeclAllocator<idDeclMapGraph> );
	declManager->RegisterDeclFolder( "mapgraphs", ".mapgraph", DECL_MAPGRAPH );
	mapGraphDirector.Init();
	declManager->RegisterDeclType( "model",				DECL_MODELDEF,		idDeclAllocator<idDeclModelDef> );
	declManager->RegisterDeclType( "export",			DECL_MODELEXPORT,	idDeclAllocator<idDecl> );

	// register game specific decl folders
	declManager->RegisterDeclFolder( "def",				".def",				DECL_ENTITYDEF );
	declManager->RegisterDeclFolder( "fx",				".fx",				DECL_FX );
	declManager->RegisterDeclFolder( "particles",		".prt",				DECL_PARTICLE );
	declManager->RegisterDeclFolder( "af",				".af",				DECL_AF );
	declManager->RegisterDeclFolder( "newpdas",			".pda",				DECL_PDA );
	declManager->FinishDeclRegistration();	//puncho - MP-A5 (K23, K44): the save header, then the decl conflict report

	cmdSystem->AddCommand( "listModelDefs", idListDecls_f<DECL_MODELDEF>, CMD_FL_SYSTEM | CMD_FL_GAME, "lists model defs" );
	cmdSystem->AddCommand( "printModelDefs", idPrintDecls_f<DECL_MODELDEF>, CMD_FL_SYSTEM | CMD_FL_GAME, "prints a model def", idCmdSystem::ArgCompletion_Decl<DECL_MODELDEF> );

	Clear();

	idEvent::Init();
	idClass::Init();

	InitConsoleCommands();

	shellHandler = new( TAG_SWF ) idMenuHandler_Shell();

	if( !g_xp_bind_run_once.GetBool() )
	{
		//The default config file contains remapped controls that support the XP weapons
		//We want to run this once after the base doom config file has run so we can
		//have the correct xp binds
		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "exec default.cfg\n" );
		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "seta g_xp_bind_run_once 1\n" );
		cmdSystem->ExecuteCommandBuffer();
	}

	// load default scripts
	program.Startup( SCRIPT_DEFAULT );

	smokeParticles = new( TAG_PARTICLE ) idSmokeParticles;

	// set up the aas
	dict = FindEntityDefDict( "aas_types" );
	if( dict == NULL )
	{
		Error( "Unable to find entityDef for 'aas_types'" );
		return;
	}

	// allocate space for the aas
	const idKeyValue* kv = dict->MatchPrefix( "type" );
	while( kv != NULL )
	{
		aas = idAAS::Alloc();
		aasList.Append( aas );
		aasNames.Append( kv->GetValue() );
		kv = dict->MatchPrefix( "type", kv );
	}

	gamestate = GAMESTATE_NOMAP;

	Printf( "...%d aas types\n", aasList.Num() );
	Printf( "game initialized.\n" );
	Printf( "--------------------------------------\n" );

}

/*
===========
idGameLocal::Shutdown

  shut down the entire game
============
*/
void idGameLocal::Shutdown()
{

	if( !common )
	{
		return;
	}

	Printf( "------------ Game Shutdown -----------\n" );

	Shell_Cleanup();

	mpGame.Shutdown();

	MapShutdown();
	mapGraphDirector.Shutdown();
	worldStore.Shutdown();
	mapLandmarks.Clear();	//puncho - P2.4 (bug review 2026-10-28), P2b.1.1b: the landmark and volume tables a map load leaves

	//puncho start - ai-harness: MapShutdown flushed the rows; the file itself lives until the game shuts down
	if( aiProfileFile != NULL )
	{
		fileSystem->CloseFile( aiProfileFile );
		aiProfileFile = NULL;
	}
	//puncho end
	PassProfileShutdown();	//puncho - P2b.0.3: g_passProfile 2's counter group

	aasList.DeleteContents( true );
	aasNames.Clear();

	idAI::FreeObstacleAvoidanceNodes();
	idAI::FreeAvoidanceStats(); //puncho - P0
	GameVerify_Shutdown(); //puncho - P0

	idEvent::Shutdown();

	delete[] locationEntities;
	locationEntities = NULL;

	delete smokeParticles;
	smokeParticles = NULL;

	idClass::Shutdown();

	// clear list with forces
	idForce::ClearForceList();

	// free the program data
	program.FreeData();

	// delete the .map file
	delete mapFile;
	mapFile = NULL;

	// free the collision map
	collisionModelManager->FreeMap();

	ShutdownConsoleCommands();

	// free memory allocated by class objects
	Clear();

	// shut down the animation manager
	animationLib.Shutdown();

	Printf( "--------------------------------------\n" );

#ifdef GAME_DLL

	// remove auto-completion function pointers pointing into this DLL
	cvarSystem->RemoveFlaggedAutoCompletion( CVAR_GAME );

	// enable leak test
	Mem_EnableLeakTest( "game" );

	// shutdown idLib
	idLib::ShutDown();

#endif
}

idCVar g_recordSaveGameTrace( "g_recordSaveGameTrace", "0", CVAR_BOOL, "" );

/*
===========
idGameLocal::SaveGame

save the current player state, level name, and level state
the session may have written some data to the file already
============
*/
bool idGameLocal::SaveGame( idFile* f, idFile* strings, int& storeBytes, int& objectBytes )
{
#if defined( USE_SOUND_MIXER )
	//puncho - DLE r5 (AXDLEBR3-3): the shared serializer's own edited-world guard (DR-611), before the world store commits
	// or a byte is written: once Save Map published a speaker in this map load, no entry serializes this world (the save,
	// testSave, testSaveRoundTrip and the trace commands alike); the caller sees the refusal and loads nothing
	if( ImGuiTools::SoundEditor::Instance().MapEdited() )
	{
		storeBytes = 0;
		objectBytes = 0;
		Warning( "the save was refused: the map was edited: reload it before saving the game" );
		return false;
	}
	//puncho - DLE r6 (AXDLEBR4-8): the same refusal for an unsaved draft, before the world store commits or a byte is
	// written: a diagnostic save would snapshot the draft and a round trip's load would make the placed speaker
	// persistent; a held gameplay save reaches this entry only at its replay, when the draft is already resolved
	if( ImGuiTools::SoundEditor::Instance().IsDirty() )
	{
		storeBytes = 0;
		objectBytes = 0;
		Warning( "the save was refused: the sound editor has unsaved edits" );
		return false;
	}
#endif
	//puncho start - R7.7 (E-HALO-21): a save would list the console's pseudo-file "console", which no load can read
	// (idProgram::Restore compiles every listed file); refused here, the caller keeps the slot's old save
	if( program.ConsoleCompiled() )
	{
		storeBytes = 0;
		objectBytes = 0;
		Warning( "save refused: the console's script command compiled code into this map, which a save cannot restore; saves work again after the next map load or save load" );
		return false;
	}
	//puncho end
	// The save commits the current map's record first; that commit leaves corpses over the cap out of the record and
	// never deletes them from the game being saved.
	worldStore.PrepareSave();
	int i;
	idEntity* ent;
	idEntity* link;

	const uint64 startTimeUs = Sys_Microseconds();	//puncho - P2b.2.1a: microseconds, the line keeps its ms
	if( g_recordSaveGameTrace.GetBool() )
	{
		bool result = BeginTraceRecording( "e:\\savegame_trace.pix2" );
		if( !result )
		{
			//idLib::Printf( "BeginTraceRecording: error %d\n", GetLastError() );
		}
	}

#if defined( USE_SOUND_MIXER )
	//puncho - DL3g (R-DL-5): the stream's version is the wire the details carry (BuildVersion.h's one switch): untagged
	// BUILD_NUMBER until DL3r's codecs, then tagged, writes and reads together
	idSaveGame savegame( f, strings, CurrentSaveWire() );
#else
	idSaveGame savegame( f, strings, BUILD_NUMBER );
#endif

	if( g_flushSave.GetBool() == true )
	{
		// force flushing with each write... for tracking down
		// save game bugs.
		f->ForceFlush();
	}

	// go through all entities and threads and add them to the object list
	for( i = 0; i < MAX_GENTITIES; i++ )
	{
		ent = entities[i];

		if( ent )
		{
			if( ent->GetTeamMaster() && ent->GetTeamMaster() != ent )
			{
				continue;
			}
			for( link = ent; link != NULL; link = link->GetNextTeamEntity() )
			{
				savegame.AddObject( link );
			}
		}
	}

	idList<idThread*> threads;
	threads = idThread::GetThreads();

	for( i = 0; i < threads.Num(); i++ )
	{
		savegame.AddObject( threads[i] );
	}

	// write out complete object list
	savegame.WriteObjectList();

	savegame.BeginTraceScope( "<program>" );	//puncho - stream-trace (P1-A1c, K1): nothing unless the checker armed the save
	program.Save( &savegame );
	savegame.EndTraceScope();	//puncho - stream-trace

	savegame.WriteInt( g_skill.GetInteger() );

	savegame.WriteDecls();

	savegame.WriteDict( &serverInfo );

	savegame.WriteInt( numClients );
	for( i = 0; i < numClients; i++ )
	{
		//savegame.WriteUsercmd( usercmds[ i ] );
		// Now that usercmds are handled by the idUserCmdMgr,
		// do we need another solution here?
		usercmd_t dummy;
		savegame.WriteUsercmd( dummy );

		savegame.WriteDict( &persistentPlayerInfo[ i ] );
	}

	for( i = 0; i < MAX_GENTITIES; i++ )
	{
		savegame.WriteObject( entities[ i ] );
		savegame.WriteInt( spawnIds[ i ] );
	}

	// There shouldn't be any non-replicated entities in SP,
	// so we shouldn't have to save the first free replicated entity index.
	savegame.WriteInt( firstFreeEntityIndex[0] );
	savegame.WriteInt( num_entities );

	// enityHash is restored by idEntity::Restore setting the entity name.

	savegame.WriteObject( world );

	savegame.WriteInt( spawnedEntities.Num() );
	for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		savegame.WriteObject( ent );
	}

	savegame.WriteInt( activeEntities.Num() );
	for( ent = activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
	{
		savegame.WriteObject( ent );
	}

	savegame.WriteInt( numEntitiesToDeactivate );
	savegame.WriteBool( sortPushers );
	savegame.WriteBool( sortTeamMasters );
	savegame.WriteDict( &persistentLevelInfo );

	for( i = 0; i < MAX_GLOBAL_SHADER_PARMS; i++ )
	{
		savegame.WriteFloat( globalShaderParms[ i ] );
	}

	savegame.WriteInt( random.GetSeed() );
	savegame.WriteObject( frameCommandThread );

	// clip
	// push
	// pvs

	testmodel = NULL;
	testFx = NULL;

	savegame.WriteString( sessionCommand );

	// FIXME: save smoke particles

	savegame.WriteInt( cinematicSkipTime );
	savegame.WriteInt( cinematicStopTime );
	savegame.WriteInt( cinematicMaxSkipTime );
	savegame.WriteBool( inCinematic );
	savegame.WriteBool( skipCinematic );

	savegame.WriteInt( gameType );

	savegame.WriteInt( framenum );
	savegame.WriteInt( previousTime );
	savegame.WriteInt( time );
	savegame.WriteInt( ( int )( ( uint64 )worldTimeBase >> 32 ) );
	savegame.WriteInt( ( int )( ( uint64 )worldTimeBase & 0xFFFFFFFFu ) );

	savegame.WriteInt( vacuumAreaNum );

	savegame.WriteInt( entityDefBits );

	savegame.WriteRenderHandle( GetLocalClientNum(), "idGameLocal::GetLocalClientNum" );	//puncho - saves (P1-m10b)

	// snapshotEntities is used for multiplayer only

	savegame.WriteRenderHandle( realClientTime, "idGameLocal::realClientTime" );	//puncho - saves (P1-m10b)
	savegame.WriteBool( isNewFrame );
	savegame.WriteFloat( clientSmoothing );

	portalSkyEnt.Save( &savegame );
	savegame.WriteBool( portalSkyActive );

	fast.Save( &savegame );
	slow.Save( &savegame );

	savegame.WriteInt( slowmoState );
	savegame.WriteFloat( slowmoScale );
	savegame.WriteBool( quickSlowmoReset );

	savegame.WriteBool( mapCycleLoaded );
	//puncho start - identity (P1-A2, K13): the per-slot generations where the global spawnCount was
	// (BUILD_NUMBER_SAVE_VERSION_SLOT_GENERATION)
	for( i = 0; i < MAX_GENTITIES; i++ )
	{
		savegame.WriteInt( slotGen[ i ] );
	}
	//puncho end

	if( !locationEntities )
	{
		savegame.WriteInt( 0 );
	}
	else
	{
		savegame.WriteInt( gameRenderWorld->NumAreas() );
		for( i = 0; i < gameRenderWorld->NumAreas(); i++ )
		{
			savegame.WriteObject( locationEntities[ i ] );
		}
	}

	savegame.WriteObject( camera );

	savegame.WriteMaterial( globalMaterial );

	lastAIAlertEntity.Save( &savegame );
	savegame.WriteInt( lastAIAlertTime );

	savegame.WriteDict( &spawnArgs );

	//puncho start - saves (P1-m10b)
	savegame.WriteRenderHandle( playerPVS.i, "idGameLocal::playerPVS.i" );
	savegame.WriteRenderHandle( playerPVS.h, "idGameLocal::playerPVS.h" );
	savegame.WriteRenderHandle( playerConnectedAreas.i, "idGameLocal::playerConnectedAreas.i" );
	savegame.WriteRenderHandle( playerConnectedAreas.h, "idGameLocal::playerConnectedAreas.h" );
	//puncho end

	savegame.WriteVec3( gravity );

	// gamestate

	savegame.WriteBool( influenceActive );
	savegame.WriteInt( nextGibTime );

	//puncho start - ai-avoidance (WP-A7, audit M2): the squad table is map data re-read on restore, but a pin set by
	// sys.aiSetAvoid is game state a script set once (map scripts have no load hook): saved by name, since the table's
	// order is the map file's
	savegame.WriteInt( numAISquads );
	for( i = 0; i < numAISquads; i++ )
	{
		savegame.WriteString( aiSquads[i].name );
		savegame.WriteByte( aiSquads[i].avoid );
		savegame.WriteByte( aiSquads[i].pinned );
	}
	//puncho end

	// spawnSpots
	// initialSpots
	// currentInitialSpot
	// newInfo
	// makingBuild
	// shakeSounds

	// write out pending events
	savegame.BeginTraceScope( "<events>" );	//puncho - stream-trace (P1-A1c, K1)
	const int storeStart = savegame.GetUncompressedSize();	//puncho - P2b.1.10k
	worldStore.Save( &savegame );
	storeBytes = savegame.GetUncompressedSize() - storeStart;	//puncho - P2b.1.10k
	idEvent::Save( &savegame );
	savegame.EndTraceScope();	//puncho - stream-trace

	//puncho start - P2b.1.10k: past a limit the save is refused, not fatal; common tests the stream again once flushed
	const bool fits = savegame.Close();
	objectBytes = savegame.GetObjectBytes();
	//puncho end

	const uint64 saveUs = Sys_Microseconds() - startTimeUs;	//puncho - P2b.2.1a
	idLib::Printf( "Save time: %dms (%llu us)\n", ( int )( saveUs / 1000 ), ( unsigned long long )saveUs );

	if( g_recordSaveGameTrace.GetBool() )
	{
		EndTraceRecording();
		g_recordSaveGameTrace.SetBool( false );
	}

	return fits;	//puncho - P2b.1.10k
}

/*
===========
idGameLocal::GetSaveGameDetails
============
*/
void idGameLocal::GetSaveGameDetails( idSaveGameDetails& gameDetails )
{
	idLocationEntity* locationEnt = LocationForPoint( gameLocal.GetLocalPlayer()->GetEyePosition() );
	const char* locationStr = locationEnt ? locationEnt->GetLocation() : idLocalization::GetString( "#str_02911" );

	idStrStatic< MAX_OSPATH > shortMapName = mapFileName;
	shortMapName.StripFileExtension();
	shortMapName.StripLeading( "maps/" );

	const idDeclEntityDef* mapDef = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_MAPDEF, shortMapName, false ) );
	const char* mapPrettyName = mapDef ? idLocalization::GetString( mapDef->dict.GetString( "name", shortMapName ) ) : shortMapName.c_str();
	idPlayer* player = GetClientByNum( 0 );
	int playTime = player ? player->GetPlayedTime() : 0;
	gameExpansionType_t expansionType = player ? player->GetExpansionType() : GAME_BASE;

	gameDetails.descriptors.Clear();
	gameDetails.descriptors.SetInt( SAVEGAME_DETAIL_FIELD_EXPANSION, expansionType );
	gameDetails.descriptors.Set( SAVEGAME_DETAIL_FIELD_MAP, mapPrettyName );
	gameDetails.descriptors.Set( SAVEGAME_DETAIL_FIELD_MAP_LOCATE, locationStr );
#if defined( USE_SOUND_MIXER )
	//puncho - DL3g (R-DL-5): the stream's own wire, which every gate decodes and Common hands to the restore
	gameDetails.descriptors.SetInt( SAVEGAME_DETAIL_FIELD_SAVE_VERSION, CurrentSaveWire() );
#else
	gameDetails.descriptors.SetInt( SAVEGAME_DETAIL_FIELD_SAVE_VERSION, BUILD_NUMBER );
#endif
	gameDetails.descriptors.SetInt( SAVEGAME_DETAIL_FIELD_DIFFICULTY, g_skill.GetInteger() );
	gameDetails.descriptors.SetInt( SAVEGAME_DETAIL_FIELD_PLAYTIME, playTime );
	//puncho - MP-A5 (K44): the mod list in order and, per layer, the decl name counts and digests; the load check refuses a
	// save whose mods or first-defined names differ, before any map loads
	declManager->GetLayerSaveHeader( gameDetails.descriptors );

	// PS3 only strings that use the dict just set

	// even though we don't use this when we enumerate, when we save, we use this descriptors file later so we need the date populated now
	gameDetails.date = ::time( NULL );
}

/*
===========
idGameLocal::GetPersistentPlayerInfo
============
*/
const idDict& idGameLocal::GetPersistentPlayerInfo( int clientNum )
{
	idEntity*	ent;

	persistentPlayerInfo[ clientNum ].Clear();
	ent = entities[ clientNum ];
	if( ent && ent->IsType( idPlayer::Type ) )
	{
		static_cast<idPlayer*>( ent )->SavePersistantInfo();
	}

	return persistentPlayerInfo[ clientNum ];
}

/*
===========
idGameLocal::SetPersistentPlayerInfo
============
*/
void idGameLocal::SetPersistentPlayerInfo( int clientNum, const idDict& playerInfo )
{
	persistentPlayerInfo[ clientNum ] = playerInfo;
}

/*
============
idGameLocal::Printf
============
*/
void idGameLocal::Printf( const char* fmt, ... ) const // DG: FIXME: printf-annotation
{
	va_list		argptr;
	char		text[MAX_STRING_CHARS];

	va_start( argptr, fmt );
	idStr::vsnPrintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	common->Printf( "%s", text );
}

/*
============
idGameLocal::DPrintf
============
*/
void idGameLocal::DPrintf( const char* fmt, ... ) const
{
	va_list		argptr;
	char		text[MAX_STRING_CHARS];

	if( !developer.GetBool() )
	{
		return;
	}

	va_start( argptr, fmt );
	idStr::vsnPrintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	common->Printf( "%s", text );
}

/*
============
idGameLocal::Warning
============
*/
void idGameLocal::Warning( const char* fmt, ... ) const
{
	va_list		argptr;
	char		text[MAX_STRING_CHARS];
	idThread* 	thread;

	va_start( argptr, fmt );
	idStr::vsnPrintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	thread = idThread::CurrentThread();
	if( thread )
	{
		thread->Warning( "%s", text );
	}
	else
	{
		common->Warning( "%s", text );
	}
}

/*
============
idGameLocal::DWarning
============
*/
void idGameLocal::DWarning( const char* fmt, ... ) const
{
	va_list		argptr;
	char		text[MAX_STRING_CHARS];
	idThread* 	thread;

	if( !developer.GetBool() )
	{
		return;
	}

	va_start( argptr, fmt );
	idStr::vsnPrintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	thread = idThread::CurrentThread();
	if( thread )
	{
		thread->Warning( "%s", text );
	}
	else
	{
		common->DWarning( "%s", text );
	}
}

/*
============
idGameLocal::Error
============
*/
void idGameLocal::Error( const char* fmt, ... ) const
{
	va_list		argptr;
	char		text[MAX_STRING_CHARS];
	idThread* 	thread;

	va_start( argptr, fmt );
	idStr::vsnPrintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	thread = idThread::CurrentThread();
	if( thread )
	{
		thread->Error( "%s", text );
	}
	else
	{
		common->Error( "%s", text );
	}
}

/*
===============
gameError
===============
*/
void gameError( const char* fmt, ... )
{
	va_list		argptr;
	char		text[MAX_STRING_CHARS];

	va_start( argptr, fmt );
	idStr::vsnPrintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );

	gameLocal.Error( "%s", text );
}

/*
========================
idGameLocal::SetServerGameTimeMs
========================
*/
void idGameLocal::SetServerGameTimeMs( const int time )
{
	previousServerTime = this->serverTime;
	this->serverTime = time;
}

/*
========================
idGameLocal::GetServerGameTimeMs
========================
*/
int idGameLocal::GetServerGameTimeMs() const
{
	return serverTime;
}

/*
===========
idGameLocal::SetServerInfo
============
*/
void idGameLocal::SetServerInfo( const idDict& _serverInfo )
{
	serverInfo = _serverInfo;

	if( gameType == GAME_LASTMAN )
	{
		if( serverInfo.GetInt( "si_fraglimit" ) <= 0 )
		{
			common->Warning( "Last Man Standing - setting fraglimit 1" );
			serverInfo.SetInt( "si_fraglimit", 1 );
		}
	}
}

/*
===========
idGameLocal::GetServerInfo
============
*/
const idDict& idGameLocal::GetServerInfo()
{
	return serverInfo;
}

/*
===================
idGameLocal::LoadMap

Initializes all map variables common to both save games and spawned games.
===================
*/
void idGameLocal::LoadMap( const char* mapName, int randseed )
{
	common->LoadPhase( LOAD_MAP_PARSE );
	bool sameMap = ( mapFile && idStr::Icmp( mapFileName, mapName ) == 0 );
#if defined( USE_SOUND_MIXER )
	bool parsedMap = false;	//puncho - DLE r4 (AXDLEB-4): the sound editor's identity is taken from a parse
	ImGuiTools::dleParsedSource_t parsedSource;	//puncho - DLE r5 (AXDLEB-4): what that parse read, from its lexer
#endif

	// clear the sound system
	gameSoundWorld->ClearAllSoundEmitters();
	listenerCutPending = 0;		//puncho - R-E6-7: no latched cut of the old map crosses a load or a restore

	// clear envirosuit sound fx
	gameSoundWorld->SetEnviroSuit( false );
	gameSoundWorld->SetSlowmoSpeed( 1.0f );

	InitAsyncNetwork();

	if( !sameMap || ( mapFile && mapFile->NeedsReload() ) )
	{
		// load the .map file
		if( mapFile )
		{
			delete mapFile;
		}
		mapFile = new( TAG_GAME ) idMapFile;
#if defined( USE_SOUND_MIXER )
		Lexer_ArmSourceRecord();	//puncho - DLE r5 (AXDLEB-4): the parse's lexer records the file it reads
#endif
		//puncho - MP-A5 (K41): only multiplayer's content check reads the per-layer entity CRCs
		if( !mapFile->Parse( idStr( mapName ) + ".map", false, false, false, -1, common->IsMultiplayer() ) )
		{
#if defined( USE_SOUND_MIXER )
			Lexer_TakeSourceRecord( parsedSource.path, parsedSource.length, parsedSource.crc );	//puncho - DLE r5: disarmed
#endif
			delete mapFile;
			mapFile = NULL;
			Error( "Couldn't load %s", mapName );
		}
#if defined( USE_SOUND_MIXER )
		//puncho - DLE r5 (AXDLEB-4): the handle path, length and buffer CRC32 of exactly the bytes this parse read
		parsedSource.valid = Lexer_TakeSourceRecord( parsedSource.path, parsedSource.length, parsedSource.crc );
#endif
		mapLandmarks.ReadMapData( mapFile );	//puncho - P2b.1.1b: the tables come with each parse of the map
#if defined( USE_SOUND_MIXER )
		parsedMap = true;
#endif
	}
	mapFileName = mapFile->GetName();
#if defined( USE_SOUND_MIXER )
	//puncho - DLE r4 (AXDLEB-4): the sound editor keeps the physical file and the content this parse read (an editor's
	// reparse through GetLevelMap never replaces them), so Save Map writes only into the file the world was built from
	ImGuiTools::SoundEditor::Instance().RecordLevelSource( parsedMap, parsedSource );	//puncho - DLE r5: the parse's record
#endif
	ReadAISquads();	//puncho - ai-avoidance (WP-A7): before the monsters spawn and look their squad up
	//puncho start - P2b.2.2b-ii: the world dormancy radius, read before any dormancy test, once per map and again by a load
	// (InitFromSaveGame runs LoadMap; the radius is never saved): the worldspawn's dormant_radius when the key is set, else
	// g_dormantWorldRadius; a worldspawn dormant_radius 0 turns the world radius off. A plain map and a worldspace take the
	// same rule (phase plan C11)
	const bool hasWorldspawnRadius = mapFile->GetEntity( 0 )->epairs.GetFloat( "dormant_radius", "0", dormantWorldRadius );
	if( !hasWorldspawnRadius )
	{
		dormantWorldRadius = g_dormantWorldRadius.GetFloat();
	}
	dormantWorldRadius = Max( 0.0f, dormantWorldRadius );
	if( g_dormantDistanceFirst.GetBool() )
	{
		Printf( "dormancy: distance first, world radius %.0f (%s)\n", dormantWorldRadius, hasWorldspawnRadius ? "worldspawn dormant_radius" : "g_dormantWorldRadius" );
	}
	//puncho end

	// map-only helpers (idDeclEntityDef::IsMapOnlyClass) lose their primitives; func_emissive folds into
	// worldspawn so .cm matches dmap, and passes its per-panel dials (stored CRC handles retained mapFile restarts)
	if( gameRenderWorld != NULL )
	{
		gameRenderWorld->ResetEmissivePanelDials();
	}
	for( int i = 1; i < mapFile->GetNumEntities(); i++ )
	{
		idMapEntity* mapEnt = mapFile->GetEntity( i );
		const char* classname = mapEnt->epairs.GetString( "classname" );
		if( idStr::Icmp( classname, "func_emissive" ) == 0 )
		{
			const bool hadPrimitives = ( mapEnt->GetNumPrimitives() > 0 );
			const char* savedCRC = mapEnt->epairs.GetString( "_emissivePanelCRC", "" );
			if( hadPrimitives || savedCRC[0] != '\0' )
			{
				unsigned int panelCRC = 0;
				if( hadPrimitives )
				{
					panelCRC = mapEnt->GetEmissivePanelCRC();
					mapEnt->epairs.Set( "_emissivePanelCRC", va( "%u", panelCRC ) );
					mapEnt->MovePrimitivesTo( mapFile->GetEntity( 0 ) );
				}
				else
				{
					panelCRC = ( unsigned int )strtoul( savedCRC, NULL, 10 );
				}
				if( gameRenderWorld != NULL )
				{
					const char* panelName = mapEnt->epairs.GetString( "name", "" );
					const idVec3 panelColor = mapEnt->epairs.GetVector( "_color", "1 1 1" );
					const float panelScale = Max( 0.0f, mapEnt->epairs.GetFloat( "emissive_scale", "1" ) );
					const float panelBake = Max( 0.0f, mapEnt->epairs.GetFloat( "emissive_bake", "1" ) );
					gameRenderWorld->SetEmissivePanelDials( panelName, panelCRC, panelColor, panelScale, panelBake );
				}
			}
		}
		else if( mapEnt->GetNumPrimitives() > 0 && idDeclEntityDef::IsMapOnlyClass( classname ) )
		{
			mapEnt->RemovePrimitiveData();
		}
	}
	if( gameRenderWorld != NULL )
	{
		gameRenderWorld->FinishEmissivePanelDials();
	}

	//puncho - SB3 (R-SB3-2): the map's baked acoustics; the render world is loaded, the sound world cleared, nothing
	// of collision, AAS, entities or the listener exists yet. On a map with no bake: one missed open and one line
	common->LoadPhase( LOAD_ACOUSTICS );
	gameSoundWorld->LoadMapAcoustics( mapFileName, mapFile->GetGeometryCRC(), mapFile );

	// load the collision map
	common->LoadPhase( LOAD_CM );
	collisionModelManager->LoadMap( mapFile, false );
	collisionModelManager->Preload( mapName );
	common->LoadPhase( LOAD_GAME_INIT );

	numClients = 0;

	// initialize all entities for this game
	memset( entities, 0, sizeof( entities ) );
	ResetEntityBudgets( false );
	idEvent::ResetMapStats();	//puncho - R1.1: before spawning, reclaim detached slots and set H = A, P = 0
	memset( spawnIds, -1, sizeof( spawnIds ) );
	//puncho start - identity (P1-A2)
	memset( slotGen, 0, sizeof( slotGen ) );
	forcedGenEntityNum = -1;
	clientSpawnCensus.Clear();
	//puncho end
	memset( hitClaimRefusals, 0, sizeof( hitClaimRefusals ) );	//puncho - P0-m8: counted per map

	spawnedEntities.Clear();
	numSpawnedEntities = 0;	//puncho - P2b.0.3
	activeEntities.Clear();
	//puncho start - P2b.2.1a: the hot table's rows, mirror and switches go with the list (the ENTITY_TABLE span)
	{
		idScopedLoadSpan tableSpan( SPAN_ENTITY_TABLE );
		entityHot.Clear();
	}
	//puncho end
	aimAssistEntities.Clear();
	numEntitiesToDeactivate = 0;
	sortTeamMasters = false;
	sortPushers = false;
	lastGUIEnt = NULL;
	lastGUI = 0;

	globalMaterial = NULL;

	memset( globalShaderParms, 0, sizeof( globalShaderParms ) );

	// These used to be a non-pot adjustment for portal skies
	// they're no longer needed, but we can't update the materials
	globalShaderParms[4] = 1.0f;
	globalShaderParms[5] = 1.0f;

	// always leave room for the max number of clients,
	// even if they aren't all used, so numbers inside that
	// range are NEVER anything but clients
	num_entities			= MAX_CLIENTS;
	firstFreeEntityIndex[0]	= MAX_CLIENTS;
	firstFreeEntityIndex[1]	= ENTITYNUM_FIRST_NON_REPLICATED;	//puncho - identity (P1-A2)

	// reset the random number generator.
	random.SetSeed( common->IsMultiplayer() ? randseed : ai_benchSeed.GetInteger() );	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.7, WP-C3): 0 is the stock seed; multiplayer keeps the server's

	camera			= NULL;
	world			= NULL;
	testmodel		= NULL;
	testFx			= NULL;

	lastAIAlertEntity = NULL;
	lastAIAlertTime = 0;

	previousTime	= 0;
	time			= 0;
	framenum		= 0;
	sessionCommand = "";
	nextGibTime		= 0;

	portalSkyEnt			= NULL;
	portalSkyActive			= false;

	ResetSlowTimeVars();

	vacuumAreaNum = -1;		// if an info_vacuum is spawned, it will set this

	if( !editEntities )
	{
		editEntities = new( TAG_GAME ) idEditEntities;
	}

	gravity.Set( 0, 0, -g_gravity.GetFloat() );

	spawnArgs.Clear();

	inCinematic = false;
	skipCinematic = false;
	cinematicSkipTime = 0;
	cinematicStopTime = 0;
	cinematicMaxSkipTime = 0;

	clip.Init();
	memset( &mapClipStart, 0, sizeof( mapClipStart ) );
	maxObstacleRadius = 0.0f;	//puncho - ai-avoidance (WP-A4): grown by every actor and moveable the map spawns or restores
	//puncho start - ai-avoidance (WP-A5): no grid until the first tic builds one
	aiNeighborTic = -1;
	numAINeighbors = 0;
	aiNeighborMaxRadius = 0.0f;
	sepCorrectionsLeft = 0;
	//puncho end
	//puncho start - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md, WP-T3): no token pass yet; the generation restarts with the map
	shooterTokenGen = 0;
	shooterTokenTic = -1;
	//puncho end

	common->UpdateLevelLoadPacifier();

	common->LoadPhase( LOAD_PVS );
	pvs.Init();

	common->UpdateLevelLoadPacifier();

	playerPVS.i = -1;
	playerConnectedAreas.i = -1;

	common->LoadPhase( LOAD_AAS );
	// load navigation system for all the different monster sizes
	for( int i = 0; i < aasNames.Num(); i++ )
	{
		//puncho - P2b.0.4b: a span per type; a ninth type gets LOAD_SPAN_COUNT, which LoadSpanAdd and LoadSpanName drop
		const loadSpan_t aasSpan = i <= SPAN_AAS_7 - SPAN_AAS_0 ? ( loadSpan_t )( SPAN_AAS_0 + i ) : LOAD_SPAN_COUNT;
		if( loadSpanTiming.load( std::memory_order_relaxed ) )
		{
			common->LoadSpanName( aasSpan, va( "AAS_%s", aasNames[ i ].c_str() ) );
		}
		idScopedLoadSpan aasScope( aasSpan );
		aasList[ i ]->Init( idStr( mapFileName ).SetFileExtension( aasNames[ i ] ).c_str(), mapFile->GetGeometryCRC(), mapFile->GetIdentity().brushes );
	}

	common->LoadPhase( LOAD_MEDIA );
	// clear the smoke particle free list
	smokeParticles->Init();

	common->UpdateLevelLoadPacifier();

	// cache miscellaneous media references
	FindEntityDef( "preCacheExtras", false );
	FindEntityDef( "ammo_types", false );
	FindEntityDef( "ammo_names", false );
	FindEntityDef( "ammo_types_d3xp", false );

	FindEntityDef( "damage_noair", false );
	FindEntityDef( "damage_moverCrush", false );
	FindEntityDef( "damage_crush", false );
	FindEntityDef( "damage_triggerhurt_1000", false );
	FindEntityDef( "damage_telefrag", false );
	FindEntityDef( "damage_suicide", false );
	FindEntityDef( "damage_explosion", false );
	FindEntityDef( "damage_generic", false );
	FindEntityDef( "damage_painTrigger", false );
	FindEntityDef( "damage_thrown_ragdoll", false );
	FindEntityDef( "damage_gib", false );
	FindEntityDef( "damage_softfall", false );
	FindEntityDef( "damage_hardfall", false );
	FindEntityDef( "damage_fatalfall", false );

	FindEntityDef( "envirosuit_light", false );

	declManager->FindType( DECL_EMAIL, "highScore", false );
	declManager->FindType( DECL_EMAIL, "MartianBuddyGameComplete", false );

	declManager->FindMaterial( "itemHighlightShell" );

	common->UpdateLevelLoadPacifier();

	// also after a load of the same map: that one parses the map again ( NeedsReload ), and its brushes stayed in memory
	// until another map was loaded
	if( mapFile->HasPrimitiveData() )
	{
		mapFile->RemovePrimitiveData();
	}
}

/*
===================
idGameLocal::LocalMapRestart
===================
*/
void idGameLocal::LocalMapRestart()
{
	GameVerify_MapShutdown(); //puncho - P0: a restart also discards the scenario's bound map
#if defined( USE_SOUND_MIXER )
	//puncho - DLE2g (R-DLE-4): a local restart retires the old world exactly like a map teardown: the
	// generation advances whether or not a session is open, and a live one is force-closed (draft discarded,
	// mode 2 and the sound bit cleared, noclip restored) before the world store commits the current map
	//puncho - DLE r2 (AXDLEB-6): the forced close first, while the outgoing epoch still resolves the speaker it rolls
	// back; then the world retires (its held saves and queued command go) before anything can reuse it
	if( ImGuiTools::SoundEditor::Instance().IsSessionOpen() )
	{
		SoundEditorCloseSession( true );
	}
	//puncho - DLE r3 (AXDLEB-9): a restart keeps the in-memory map, so a saved speaker's pending record stays (false)
	ImGuiTools::SoundEditor::Instance().AdvanceWorldGeneration( false );
#endif
	ImGuiTools::LightEditorClose();
	ImGuiTools::AfEditorClose();
	if( com_editors != 0 || g_editEntityMode.GetInteger() != 0 )
	{
		com_editors = 0;
		g_editEntityMode.SetInteger( 0 );
		r_singleLight.SetInteger( -1 );
		r_showLights.SetInteger( 0 );
	}
	worldStore.CommitCurrentMap();
	int i;	//puncho - identity (P1-A2)

	Printf( "----------- Game Map Restart ------------\n" );

	gamestate = GAMESTATE_SHUTDOWN;

	for( i = 0; i < MAX_CLIENTS; i++ )
	{
		if( entities[ i ] && entities[ i ]->IsType( idPlayer::Type ) )
		{
			static_cast< idPlayer* >( entities[ i ] )->PrepareForRestart();
		}
	}

	eventQueue.Shutdown();
	savedEventQueue.Shutdown();

	MapClear( false );



	// clear the smoke particle free list
	smokeParticles->Init();

	// clear the sound system
	if( gameSoundWorld )
	{
		gameSoundWorld->ClearAllSoundEmitters();
		// clear envirosuit sound fx
		gameSoundWorld->SetEnviroSuit( false );
		gameSoundWorld->SetSlowmoSpeed( 1.0f );
	}

	//puncho start - identity (P1-A2, K11): the map entities and their spawn-time children take generation 1 again, so a
	// client's map entities keep the host's spawn ids; the surviving players' idEntityPtrs must not resolve to the new
	// occupants of their old targets' slots, so MapPopulate raises each slot back to its old generation before any
	// later spawn
	idScratchScope scratch( "idGameLocal::LocalMapRestart" );
	int* slotGenBeforeRestart = scratch.Alloc< int >( MAX_GENTITIES );
	memcpy( slotGenBeforeRestart, slotGen, sizeof( slotGen ) );
	memset( slotGen + MAX_CLIENTS, 0, ( MAX_GENTITIES - MAX_CLIENTS ) * sizeof( slotGen[0] ) );
	//puncho end

	gamestate = GAMESTATE_STARTUP;

	program.Restart();

	InitScriptForMap();

	//puncho start - ai-avoidance (WP-A5, WP-A7; audit M2, m10): the squad table and its pins go back to the map file's, and
	// the grid of the old incarnations is never read by the new ones (LoadMap does both; a restart never gets there)
	ReadAISquads();
	aiNeighborTic = -1;
	shooterTokenTic = -1;	//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md, WP-T3): nor are the tokens of the old incarnations
	//puncho end

	MapPopulate( slotGenBeforeRestart );	//puncho - identity (P1-A2)

	// setup the client entities again
	for( i = 0; i < MAX_CLIENTS; i++ )
	{
		if( entities[ i ] && entities[ i ]->IsType( idPlayer::Type ) )
		{
			static_cast< idPlayer* >( entities[ i ] )->Restart();
		}
	}

	gamestate = GAMESTATE_ACTIVE;

	Printf( "--------------------------------------\n" );
}

/*
===================
idGameLocal::MapRestart
===================
*/
void idGameLocal::MapRestart()
{
	if( common->IsClient() )
	{
		LocalMapRestart();
	}
	else
	{
		//puncho start - R6.4: the message carries the number of the instance of the map the host restarts into
		byte msgBuf[ 8 ];
		idBitMsg msg;
		msg.InitWrite( msgBuf, sizeof( msgBuf ) );
		msg.BeginWriting();
		msg.WriteLong( ( int )NetRestartBegin() );
		//puncho end
		session->GetActingGameStateLobbyBase().SendReliable( GAME_RELIABLE_MESSAGE_RESTART, msg, false );

		LocalMapRestart();
		mpGame.MapRestart();
	}

	if( common->IsMultiplayer() )
	{
		gameLocal.mpGame.ReloadScoreboard();
	}
}

/*
===================
idGameLocal::MapRestart_f
===================
*/
void idGameLocal::MapRestart_f( const idCmdArgs& args )
{
	if( !common->IsMultiplayer() || common->IsClient() )
	{
		common->Printf( "server is not running - use spawnServer\n" );
		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "spawnServer\n" );
		return;
	}

	gameLocal.MapRestart();
}

/*
===================
idGameLocal::MapPopulate
===================
*/
void idGameLocal::MapPopulate( const int* slotGenBeforeRestart )	//puncho - identity (P1-A2)
{
	//puncho - P2.0.10 (bug review 2026-10-28): the count is per population. LocalMapRestart repopulates under
	// GAMESTATE_STARTUP, so a count carried over from the first population doubled on the GAMEON restart and tripped
	// the cap on the game thread, where Error() has no catch and the host exited
	skipReplicatedStatics = 0;

	if( common->IsMultiplayer() )
	{
		cvarSystem->SetCVarBool( "r_skipSpecular", false );
	}
	// parse the key/value pairs and spawn entities
	SpawnMapEntities();
	for( idEntity* ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( ent->IsType( idFuncEmitter::Type ) )
		{
			static_cast<idFuncEmitter*>( ent )->InitSparkLight();
		}
	}
	program.PrintCapacity();	//puncho - MP-A5 (K42): the script image against its caps at every load, map script included

	// mark location entities in all connected areas
	SpreadLocations();

	// prepare the list of randomized initial spawn spots
	RandomizeInitialSpawns();

	//puncho start - identity (P1-A2, K11): mapSpawnCount bounds the indices of map entities (ClientReadSnapshot's stale
	// rule): one past the highest slot that SpawnMapEntities filled below the non-replicated range, so the world never
	// counts
	mapSpawnCount = MAX_CLIENTS;
	for( int i = ENTITYNUM_FIRST_NON_REPLICATED - 1; i >= MAX_CLIENTS; i-- )
	{
		if( entities[ i ] != NULL )
		{
			mapSpawnCount = i + 1;
			break;
		}
	}

	// K11: after a restart every later occupant of a slot gets a generation above any the slot had before
	if( slotGenBeforeRestart != NULL )
	{
		for( int i = MAX_CLIENTS; i < MAX_GENTITIES; i++ )
		{
			slotGen[ i ] = Max( slotGen[ i ], slotGenBeforeRestart[ i ] );
		}
	}
	//puncho end

	worldStore.ApplyCurrentMap();
	ApplyTransitionCarry();
	mapGraphDirector.ApplyPending();
	mapGraphDirector.MapLoaded();

	// execute pending events before the very first game frame
	// this makes sure the map script main() function is called
	// before the physics are run so entities can bind correctly
	Printf( "==== Processing events ====\n" );
	idEvent::ServiceEvents();

	// Must set GAME_FPS for script after populating, because some maps run their own scripts
	// when spawning the world, and GAME_FPS will not be found before then.
	SetScriptFPS( com_engineHz_latched );
}

/*
===================
RB idGameLocal::PopulateEnvironmentProbes
===================
*/
void idGameLocal::PopulateEnvironmentProbes()
{
	idEntity* ent;

	// check if there are already environment probes defined by the artist
	int numEnvprobes = 0;

	for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( ent->IsType( EnvironmentProbe::Type ) )
		{
			numEnvprobes++;
		}
	}

	if( numEnvprobes > 0 )
	{
		return;
	}

	const idDict* envProbeDef = gameLocal.FindEntityDefDict( "env_probe", false );
	if( !envProbeDef )
	{
		Printf( "entityDef env_probe missing in base/def/" );
		return;
	}

	// naive approach: place an env probe into the center of each BSP area

	int	numAreas = gameRenderWorld->NumAreas();

	for( int i = 0; i < numAreas; i++ )
	{
		idBounds areaBounds = gameRenderWorld->AreaBounds( i );

		idVec3 point = areaBounds.GetCenter();
		point.SnapInt();

		int areaNum = gameRenderWorld->PointInArea( point );
		if( areaNum < 0 )
		{
			Warning( "PopulateEnvironmentProbes: location '%i' is not in a valid area\n", i );
			continue;
		}

		idDict args;
		args.Set( "classname", "env_probe" );
		args.Set( "origin", point.ToString() );

		idStr name;
		name.Format( "env_probe_area_%i", i );
		name = gameEdit->GetUniqueEntityName( name );

		args.Set( "name", name );

		gameLocal.SpawnEntityDef( args, &ent );
		if( !ent )
		{
			gameLocal.Error( "Couldn't spawn 'env_probe'" );
		}
	}
}
// RB end

/*
===================
idGameLocal::InitFromNewMap
===================
*/
void idGameLocal::InitFromNewMap( const char* mapName, idRenderWorld* renderWorld, idSoundWorld* soundWorld, int gameMode, int randseed )
{

	this->gameType = ( gameType_t )idMath::ClampInt( GAME_SP, GAME_COUNT - 1, gameMode );

	if( mapFileName.Length() )
	{
		MapShutdown();
	}
	dynamicBounce.Shutdown();

	if( !common->IsGameDrivenLoad() )
	{
		ClearMapTransition();
	}
	mapGraphDirector.RecipeForLoad( mapName );
	worldStore.BeginMap( mapName );
	mapGraphDirector.BeginMap( mapName );
	worldStore.SetCurrentNode( worldStore.GetInstanceId() != 0 ? mapGraphDirector.RecipeForLoad( mapName ).currentNode : 0 );
	Printf( "----------- Game Map Init ------------\n" );

	gamestate = GAMESTATE_STARTUP;

	gameRenderWorld = renderWorld;
	gameSoundWorld = soundWorld;

	if( common->IsMultiplayer() )
	{
		g_skill.SetInteger( 1 );
	}
	else
	{
		g_skill.SetInteger( idMath::ClampInt( 0, 3, g_skill.GetInteger() ) );
	}

	if( common->IsMultiplayer() && renderWorld->NumPortals() > 20800 )
	{
		Error( "map %s has %d portals; multiplayer supports at most 20800", mapName, renderWorld->NumPortals() );
	}
	NetInterestLatch();	//puncho - R6.1: the net switches this map is loaded under
	LoadMap( mapName, randseed );

	common->LoadPhase( LOAD_SCRIPT );
	InitScriptForMap();

	common->LoadPhase( LOAD_SPAWN );
	MapPopulate( NULL );	//puncho - identity (P1-A2)
	common->LoadPhase( LOAD_POST_SPAWN );

	// RB
	PopulateEnvironmentProbes();

	mpGame.Reset();
	mpGame.Precache();

	SyncPlayersWithLobbyUsers( true );

	// free up any unused animations
	animationLib.FlushUnusedAnims();

	gamestate = GAMESTATE_ACTIVE;
	worldStore.FinishMapActivation();

	Printf( "--------------------------------------\n" );
}

//puncho start - saves (P0-m5)
/*
=================
idSaveGamePipelineOwner

Deletes InitFromSaveGame's pipelined file however the load ends. A savegame.Error or gameLocal.Error throws an
idException past the function, and the file each one left behind held 768 KB of block buffers, the inflate state and
two live worker threads.
=================
*/
class idSaveGamePipelineOwner
{
public:
	idSaveGamePipelineOwner( idFile_SaveGamePipelined* pipelineFile ) : file( pipelineFile ) {}
	~idSaveGamePipelineOwner()
	{
		delete file;
	}

	idFile_SaveGamePipelined* 	file;
};
//puncho end

/*
=================
idGameLocal::InitFromSaveGame
=================
*/
bool idGameLocal::InitFromSaveGame( const char* mapName, idRenderWorld* renderWorld, idSoundWorld* soundWorld, idFile* saveGameFile, idFile* stringTableFile, int saveGameVersion )
{
	int i;
	int num;
	idEntity* ent;
	idDict si;

#if defined( USE_SOUND_MIXER )
	//puncho start - DL3g (R-DL-5): the direct loader's gate, before anything is torn down or read: the raw wire must
	// decode to a base this build accepts (BuildVersion.h; no mixer tag until DL3r's codecs). The restore reads the
	// records by the raw wire; gameplay compares the decoded base
	int saveBase;
	const saveWireClass_t wireClass = SaveWire_Classify( saveGameVersion, saveBase );
	if( !SaveWire_Accepted( wireClass ) )
	{
		Warning( "InitFromSaveGame: save version %d (0x%08x) is %s and is refused", saveGameVersion,
				 ( unsigned int )saveGameVersion, SaveWire_ClassName( wireClass ) );
		return false;
	}
	const int saveWire = saveGameVersion;
	saveGameVersion = saveBase;
	//puncho end
#endif

	if( mapFileName.Length() )
	{
		MapShutdown();
	}
	dynamicBounce.Shutdown();

	Printf( "------- Game Map Init SaveGame -------\n" );

	gamestate = GAMESTATE_STARTUP;

	gameRenderWorld = renderWorld;
	gameSoundWorld = soundWorld;

	SetScriptFPS( com_engineHz_latched );

	// load the map needed for this savegame
	LoadMap( mapName, 0 );
	common->LoadPhase( LOAD_RESTORE );

	//puncho start - saves (P0-m5): the owner frees the pipelined file on every way out, the refused-script return and
	// every Error's unwind included; declared before the idRestoreGame that reads through it, so it outlives the reader.
	// No version test is needed here: CheckSaveLayers and OnLoadFilesCompleted (Common_load.cpp) refuse every save older
	// than BUILD_NUMBER_SAVE_VERSION_ENTITY_BITS_15 before any map loads. The per-slot loops below carry no count, so
	// that refusal is what keeps a save of 16,384 slots away from them
	idSaveGamePipelineOwner pipeline( new( TAG_SAVEGAMES ) idFile_SaveGamePipelined() );
	idFile_SaveGamePipelined* pipelineFile = pipeline.file;
	//puncho end
	pipelineFile->OpenForReading( saveGameFile );
#if defined( USE_SOUND_MIXER )
	idRestoreGame savegame( pipelineFile, stringTableFile, saveWire );	//puncho - DL3g (R-DL-5): the raw wire
#else
	idRestoreGame savegame( pipelineFile, stringTableFile, saveGameVersion );
#endif

	// Create the list of all objects in the game
	savegame.CreateObjects();

	// Load the idProgram, also checking to make sure scripting hasn't changed since the savegame
	savegame.BeginTraceScope( "<program>" );	//puncho - stream-trace (P1-A1c, K1): nothing unless the checker armed the load
	if( program.Restore( &savegame ) == false )
	{

		// Abort the load process, and let the session know so that it can restart the level
		// with the player persistent data.
		savegame.DeleteObjects();
		program.Restart();
		return false;
	}
	savegame.EndTraceScope();	//puncho - stream-trace

	savegame.ReadInt( i );
	g_skill.SetInteger( i );

	// precache any media specified in the map
	savegame.ReadDecls();

	savegame.ReadDict( &si );
	SetServerInfo( si );

	savegame.ReadInt( numClients );
	for( i = 0; i < numClients; i++ )
	{
		//savegame.ReadUsercmd( usercmds[ i ] );
		// Now that usercmds are handled by the idUserCmdMgr,
		// do we need another solution here?
		usercmd_t dummy;
		savegame.ReadUsercmd( dummy );
		savegame.ReadDict( &persistentPlayerInfo[ i ] );
	}

	for( i = 0; i < MAX_GENTITIES; i++ )
	{
		savegame.ReadObject( reinterpret_cast<idClass*&>( entities[ i ] ) );
		savegame.ReadInt( spawnIds[ i ] );

		// restore the entityNumber
		if( entities[ i ] != NULL )
		{
			entities[ i ]->entityNumber = i;
		}
	}

	// Connect players with lobby users
	// There should only be 1 player and 1 lobby user, but I'm using a loop just to be safe
	idLobbyBase& lobby = session->GetActingGameStateLobbyBase();
	int numLobbyUsers = lobby.GetNumLobbyUsers();
	int lobbyUserNum = 0;
	assert( numLobbyUsers == 1 );
	for( int i = 0; i < MAX_PLAYERS && lobbyUserNum < numLobbyUsers; i++ )
	{
		if( entities[i] == NULL )
		{
			continue;
		}
		lobbyUserIDs[i] = lobby.GetLobbyUserIdByOrdinal( lobbyUserNum++ );
	}

	savegame.ReadInt( firstFreeEntityIndex[0] );
	savegame.ReadInt( num_entities );

	// enityHash is restored by idEntity::Restore setting the entity name.

	savegame.ReadObject( reinterpret_cast<idClass*&>( world ) );

	savegame.ReadInt( num );
	for( i = 0; i < num; i++ )
	{
		savegame.ReadObject( reinterpret_cast<idClass*&>( ent ) );
		assert( ent );
		if( ent )
		{
			ent->spawnNode.AddToEnd( spawnedEntities );
			numSpawnedEntities++;	//puncho - P2b.0.3
		}
	}

	savegame.ReadInt( num );
	for( i = 0; i < num; i++ )
	{
		savegame.ReadObject( reinterpret_cast<idClass*&>( ent ) );
		assert( ent );
		if( ent )
		{
			ent->activeNode.AddToEnd( activeEntities );
		}
	}

	savegame.ReadInt( numEntitiesToDeactivate );
	savegame.ReadBool( sortPushers );
	savegame.ReadBool( sortTeamMasters );
	savegame.ReadDict( &persistentLevelInfo );

	for( i = 0; i < MAX_GLOBAL_SHADER_PARMS; i++ )
	{
		savegame.ReadFloat( globalShaderParms[ i ] );
	}

	savegame.ReadInt( i );
	random.SetSeed( i );
	const int savedRandomSeed = i;	//puncho - stream-trace (P1-A1c): set again once every restore below has run

	savegame.ReadObject( reinterpret_cast<idClass*&>( frameCommandThread ) );

	// clip
	// push
	// pvs

	// testmodel = "<NULL>"
	// testFx = "<NULL>"

	savegame.ReadString( sessionCommand );

	// FIXME: save smoke particles

	if( saveGameVersion > BUILD_NUMBER_SAVE_VERSION_BEFORE_SKIP_CINEMATIC )
	{
		savegame.ReadInt( cinematicSkipTime );
		savegame.ReadInt( cinematicStopTime );
		savegame.ReadInt( cinematicMaxSkipTime );
	}

	savegame.ReadBool( inCinematic );

	if( saveGameVersion > BUILD_NUMBER_SAVE_VERSION_BEFORE_SKIP_CINEMATIC )
	{
		savegame.ReadBool( skipCinematic );
	}

	savegame.ReadInt( ( int& )gameType );

	savegame.ReadInt( framenum );
	savegame.ReadInt( previousTime );
	savegame.ReadInt( time );
	worldTimeBase = 0;
	if( savegame.GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_WORLD_CLOCK )
	{
		int high, low;
		savegame.ReadInt( high );
		savegame.ReadInt( low );
		worldTimeBase = ( int64 )( ( ( uint64 )( unsigned int )high << 32 ) | ( unsigned int )low );
	}


	savegame.ReadInt( vacuumAreaNum );

	savegame.ReadInt( entityDefBits );

	// the localClientNum member of idGameLocal was removed,
	// but to preserve savegame compatibility, we still need
	// to read an int here even though it's not used.
	int dummyLocalClientNum = 0;
	savegame.ReadRenderHandle( dummyLocalClientNum, "idGameLocal::GetLocalClientNum" );	//puncho - saves (P1-m10b)

	// snapshotEntities is used for multiplayer only

	savegame.ReadRenderHandle( realClientTime, "idGameLocal::realClientTime" );	//puncho - saves (P1-m10b)
	savegame.ReadBool( isNewFrame );
	savegame.ReadFloat( clientSmoothing );

	portalSkyEnt.Restore( &savegame );
	savegame.ReadBool( portalSkyActive );

	fast.Restore( &savegame );
	slow.Restore( &savegame );

	framenum = MSEC_TO_FRAME_FLOOR( fast.time );

	int blah;
	savegame.ReadInt( blah );
	slowmoState = ( slowmoState_t )blah;

	savegame.ReadFloat( slowmoScale );
	savegame.ReadBool( quickSlowmoReset );

	if( gameSoundWorld )
	{
		gameSoundWorld->SetSlowmoSpeed( slowmoScale );
	}

	savegame.ReadBool( mapCycleLoaded );
	//puncho start - identity (P1-A2, K13)
	for( i = 0; i < MAX_GENTITIES; i++ )
	{
		savegame.ReadInt( slotGen[ i ] );
	}
	//puncho end

	savegame.ReadInt( num );
	if( num )
	{
		if( num != gameRenderWorld->NumAreas() )
		{
			savegame.Error( "idGameLocal::InitFromSaveGame: number of areas in map differs from save game." );
		}

		locationEntities = new( TAG_GAME ) idLocationEntity *[ num ];
		for( i = 0; i < num; i++ )
		{
			savegame.ReadObject( reinterpret_cast<idClass*&>( locationEntities[ i ] ) );
		}
	}

	savegame.ReadObject( reinterpret_cast<idClass*&>( camera ) );

	savegame.ReadMaterial( globalMaterial );

	lastAIAlertEntity.Restore( &savegame );
	savegame.ReadInt( lastAIAlertTime );

	savegame.ReadDict( &spawnArgs );

	//puncho start - saves (P1-m10b)
	savegame.ReadRenderHandle( playerPVS.i, "idGameLocal::playerPVS.i" );
	savegame.ReadRenderHandle( ( int& )playerPVS.h, "idGameLocal::playerPVS.h" );
	savegame.ReadRenderHandle( playerConnectedAreas.i, "idGameLocal::playerConnectedAreas.i" );
	savegame.ReadRenderHandle( ( int& )playerConnectedAreas.h, "idGameLocal::playerConnectedAreas.h" );
	//puncho end

	savegame.ReadVec3( gravity );

	// gamestate is restored after restoring everything else

	savegame.ReadBool( influenceActive );
	savegame.ReadInt( nextGibTime );

	//puncho start - ai-avoidance (WP-A7, audit M2): the pins of sys.aiSetAvoid, re-applied by name to the table LoadMap
	// re-read from the map file above, before the monsters restore and look their squad up
	if( saveGameVersion >= BUILD_NUMBER_SAVE_VERSION_AI_SQUAD_PINS )
	{
		idStr squadName;
		byte avoid, pinned;

		savegame.ReadInt( num );
		for( i = 0; i < num; i++ )
		{
			savegame.ReadString( squadName );
			savegame.ReadByte( avoid );
			savegame.ReadByte( pinned );
			if( !pinned )
			{
				continue;
			}
			const int squad = FindAISquad( squadName );
			if( squad < 0 )
			{
				Warning( "restore: the pinned ai_squad '%s' is not on this map any more", squadName.c_str() );
				continue;
			}
			aiSquads[squad].avoid = avoid;
			aiSquads[squad].pinned = 1;
		}
	}
	//puncho end

	// spawnSpots
	// initialSpots
	// currentInitialSpot
	// newInfo
	// makingBuild
	// shakeSounds

	// Read out pending events
	savegame.BeginTraceScope( "<events>" );	//puncho - stream-trace (P1-A1c, K1)
	if( savegame.GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_WORLD_STORE )
	{
		worldStore.Restore( &savegame );
	}
	else
	{
		worldStore.Clear();
	}
	idEvent::Restore( &savegame );
	savegame.EndTraceScope();	//puncho - stream-trace

	savegame.RestoreObjects();
	// MapPopulate's count is not saved and a load never ran it: it stood at 0 or at the map before's. The highest slot in use
	// is at or above what the spawn counted ( an entity spawned in play may hold a higher one ), which keeps the floor it gives
	// the world store's free list above every map entity
	mapSpawnCount = MAX_CLIENTS;
	for( int i = ENTITYNUM_FIRST_NON_REPLICATED - 1; i >= MAX_CLIENTS; i-- )
	{
		if( entities[ i ] != NULL )
		{
			mapSpawnCount = i + 1;
			break;
		}
	}
	//puncho start - P2b.2.1a: Restore read the think members directly, past the setters: the rows again from the restored
	// entities (the ENTITY_TABLE span). The list was relinked past the mirror too, which LoadMap's clear switched off;
	// the first RunFrame's latch rebuilds it
	{
		idScopedLoadSpan tableSpan( SPAN_ENTITY_TABLE );
		entityHot.SyncAll();
	}
	//puncho end
	worldStore.RestoreOrdinals();
	mapGraphDirector.MapLoaded();

	//puncho start - ai-avoidance (WP-A4): the restored actors and moveables, as SpawnEntityDef does for spawned ones
	for( idEntity* ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		GrowMaxObstacleRadius( ent );
		if( ent->IsType( idFuncEmitter::Type ) )
		{
			static_cast<idFuncEmitter*>( ent )->InitSparkLight();
		}
	}
	//puncho end

	mpGame.Reset();
	mpGame.Precache();

	// free up any unused animations
	animationLib.FlushUnusedAnims();

	//puncho start - stream-trace (P1-A1c): a load leaves the game RNG where the save had it. The restores above draw from
	// it: idAF::Restore re-runs idAF::Load, whose animator->GetAnim picks a random variant (idDeclModelDef::GetAnim),
	// and so does the walk IK's restore; without this, every load moved the seed and a loaded game drew differently
	random.SetSeed( savedRandomSeed );
	//puncho end

	gamestate = GAMESTATE_ACTIVE;
	ResetEntityBudgets( true );
	idEvent::ResetMapStats();	//puncho - R1.1: the restored baseline excludes the load's transient H and P peaks

	Printf( "--------------------------------------\n" );

	return true;	//puncho - saves (P0-m5): the owner deletes the pipelined file
}

/*
===========
idGameLocal::MapClear
===========
*/
void idGameLocal::MapClear( bool clearClients )
{
	idScopedLoadSpan freeSpan( SPAN_FREE_ENTS );
	int i;

	for( i = ( clearClients ? 0 : MAX_CLIENTS ); i < MAX_GENTITIES; i++ )
	{
		delete entities[ i ];
		// ~idEntity is in charge of setting the pointer to NULL
		// it will also clear pending events for this entity
		assert( !entities[ i ] );
		spawnIds[ i ] = -1;
	}

	entityHash.Clear( 1024, MAX_GENTITIES );

	if( !clearClients )
	{
		// add back the hashes of the clients
		for( i = 0; i < MAX_CLIENTS; i++ )
		{
			if( !entities[ i ] )
			{
				continue;
			}
			entityHash.Add( entityHash.GenerateKey( entities[ i ]->name.c_str(), true ), i );
		}
	}

	delete frameCommandThread;
	frameCommandThread = NULL;

	if( editEntities )
	{
		delete editEntities;
		editEntities = NULL;
	}

	delete[] locationEntities;
	locationEntities = NULL;
}

/*
===========
idGameLocal::MapShutdown
============
*/
void idGameLocal::MapShutdown()
{
	GameVerify_MapShutdown(); //puncho - P0: map changes cannot continue a started scenario

#if defined( USE_SOUND_MIXER )
	// puncho - DLE2e (R-DLE-4): every map teardown retires the old world: the generation advances whether or
	// not a session is open, and a live one is force-closed (draft discarded, mode 2 and the sound bit cleared,
	// noclip restored) before the transition carry commits
	//puncho - DLE r2 (AXDLEB-6): the forced close first, while the outgoing epoch still resolves the speaker it rolls
	// back (an accepted load takes this path too); then the world retires before anything can reuse it
	if( ImGuiTools::SoundEditor::Instance().IsSessionOpen() )
	{
		SoundEditorCloseSession( true );
	}
	//puncho - DLE r3 (AXDLEB-9): a teardown: the next load reads the file again, so a pending record is released (true)
	ImGuiTools::SoundEditor::Instance().AdvanceWorldGeneration( true );
#endif
	//puncho - transitions (stage 3 review): host and clients carry their speakers' emitters here, at the pre-delete
	// boundary of an accepted transition load; the host no longer detaches them at commit, where a refused change left
	// them playing ownerless
	if( common->IsGameDrivenLoad() && session->GetState() == idSession::LOADING && gameSoundWorld != NULL )
	{
		CarryTransitionSounds();
	}
	//puncho - SB3 (R-SB3-3): after the carry, inside LOAD_UNLOAD, so the timeline's UNLOAD row holds the end hooks
	if( gameSoundWorld != NULL )
	{
		gameSoundWorld->FreeMapAcoustics();
	}
	worldStore.CommitCurrentMap();
	idProjectile::ClearSimulationQueue();
	Printf( "--------- Game Map Shutdown ----------\n" );

	gamestate = GAMESTATE_SHUTDOWN;
	idEvent::CancelQueuedEvents();	//puncho - R1.1: every queued event's owner dies below; a full pool must not refuse their destructors' posts

	//puncho start - ai-harness: the CSV rows of the last second, then a clean census for the next map (the
	// file stays open: the cvar did not change)
	FlushAIProfileLog();
	ClearAIStats();
	//puncho end

	//puncho start - identity (P1-A2, K14a): the client's own spawns in play (g_clientSpawnCensus), per class and index
	// range; those in the map and replicated ranges hold slots the host's snapshots can name
	if( clientSpawnCensus.Num() > 0 )
	{
		Printf( "client spawn census of %s, class: map slots (below %d), replicated, non-replicated\n", mapFileName.c_str(), mapSpawnCount );
		for( int i = 0; i < clientSpawnCensus.Num(); i += 3 )
		{
			if( clientSpawnCensus[ i ] + clientSpawnCensus[ i + 1 ] + clientSpawnCensus[ i + 2 ] > 0 )
			{
				Printf( "  %-32s %6d %6d %6d\n", idClass::GetType( i / 3 )->classname, clientSpawnCensus[ i ], clientSpawnCensus[ i + 1 ], clientSpawnCensus[ i + 2 ] );
			}
		}
		clientSpawnCensus.Clear();
	}
	//puncho end

	//puncho start - P0-m8: the count behind the one warning, for the clients still here at map end
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		if( hitClaimRefusals[ i ] > 1 )
		{
			Printf( "CLIENT_HITSCAN_HIT: %d claims from client %d refused on this map, the first one printed\n", hitClaimRefusals[ i ], i );
		}
	}
	//puncho end

	if( gameRenderWorld )
	{
		// clear any debug lines, text, and polygons
		gameRenderWorld->DebugClearLines( 0 );
		gameRenderWorld->DebugClearPolygons( 0 );
	}

	// D16: close the light editor whatever com_editors says (a panel driven by g_editEntityMode alone
	// holds commits too); D48: it never writes, it only warns about panel Applies left unsaved, and
	// it is idempotent
	ImGuiTools::LightEditorClose();
	ImGuiTools::AfEditorClose();

	// RB: kill ingame editors to prevent crashes during shutdown
	if( com_editors != 0 )
	{
		com_editors = 0;
		g_editEntityMode.SetInteger( 0 );

		// turn off light debug drawing in the render backend
		r_singleLight.SetInteger( -1 );
		r_showLights.SetInteger( 0 );
	}
	// RB end

	// clear out camera if we're in a cinematic
	if( inCinematic )
	{
		camera = NULL;
		inCinematic = false;
	}

	MapClear( true );
	//puncho start - R6: the switches are a map's. The next map reads its own (NetInterestLatch), and a save that is
	// loaded next, which reads none, must not inherit this map's ordinal slots
	netInterest.ordinals = false;
	netInterest.statics = false;
	netInterest.active = false;
	netInterest.mapOrdinalEnd = MAX_CLIENTS;
	netInterest.authoredSlot = -1;
	//puncho end

	if( common->IsGameDrivenLoad() && session->GetState() == idSession::LOADING && gameSoundWorld != NULL )
	{
		// Clear non-carried old-map emitters before InitFromMap rebuilds renderWorld portal areas
		gameSoundWorld->ClearAllSoundEmitters();
	}

	common->UpdateLevelLoadPacifier();

	// reset the script to the state it was before the map was started
	program.Restart();

	if( smokeParticles )
	{
		smokeParticles->Shutdown();
	}
	dynamicBounce.Shutdown();

	pvs.Shutdown();

	common->UpdateLevelLoadPacifier();

	clip.Shutdown();
	idClipModel::ClearTraceModelCache();

	common->UpdateLevelLoadPacifier();

	collisionModelManager->FreeMap();		// Fixes an issue where when maps were reloaded the materials wouldn't get their surfaceFlags re-set.  Now we free the map collision model forcing materials to be reparsed.

	common->UpdateLevelLoadPacifier();

	ShutdownAsyncNetwork();

	idStrStatic< MAX_OSPATH > mapName = mapFileName;
	mapName.StripPath();
	mapName.StripFileExtension();
	fileSystem->UnloadMapResources( mapName );

	mapFileName.Clear();

	gameRenderWorld = NULL;
	gameSoundWorld = NULL;

	gamestate = GAMESTATE_NOMAP;

	Printf( "--------------------------------------\n" );
}

/*
========================
idGameLocal::GetAimAssistAngles
========================
*/
void idGameLocal::GetAimAssistAngles( idAngles& angles )
{
	angles.Zero();

	// Take a look at serializing this to the clients
	idPlayer* player = GetLocalPlayer();
	if( player == NULL )
	{
		return;
	}

	idAimAssist* aimAssist = player->GetAimAssist();
	if( aimAssist == NULL )
	{
		return;
	}

	aimAssist->GetAngleCorrection( angles );
}

/*
========================
idGameLocal::GetAimAssistSensitivity
========================
*/
float idGameLocal::GetAimAssistSensitivity()
{
	// Take a look at serializing this to the clients
	idPlayer* player = GetLocalPlayer();
	if( player == NULL )
	{
		return 1.0f;
	}

	idAimAssist* aimAssist = player->GetAimAssist();
	if( aimAssist == NULL )
	{
		return 1.0f;
	}

	return aimAssist->GetFrictionScalar();
}

/*
========================
idGameLocal::MapPeerToClient
========================
*/
int idGameLocal::MapPeerToClient( int peer ) const
{
	idLobbyBase& lobby = session->GetActingGameStateLobbyBase();
	for( int userNum = 0; userNum < lobbyUserIDs.Num(); ++userNum )
	{
		const int peerForUser = lobby.PeerIndexFromLobbyUser( lobbyUserIDs[userNum] );
		if( peerForUser == peer )
		{
			return userNum;
		}
	}

	return -1;
}

/*
========================
idGameLocal::GetLocalClientNum
========================
*/
int idGameLocal::GetLocalClientNum() const
{
	localUserHandle_t localUserHandle = session->GetSignInManager().GetMasterLocalUserHandle();
	if( !localUserHandle.IsValid() )
	{
		return 0;
	}

	for( int i = 0; i < lobbyUserIDs.Num(); i++ )
	{
		lobbyUserID_t lobbyUserID = lobbyUserIDs[i];
		if( localUserHandle == lobbyUserID.GetLocalUserHandle() )
		{
			return i;
		}
	}
	return 0;
}

/*
===================
idGameLocal::Preload

===================
*/
void idGameLocal::Preload( const idPreloadManifest& manifest )
{
	animationLib.Preload( manifest );
}

/*
===================
idGameLocal::CacheDictionaryMedia

This is called after parsing an EntityDef and for each entity spawnArgs before
merging the entitydef.  It could be done post-merge, but that would
avoid the fast pre-cache check associated with each entityDef
===================
*/
void idGameLocal::CacheDictionaryMedia( const idDict* dict )
{
	const idKeyValue* kv;

	if( dict == NULL )
	{
		// the finishBuild command passes NULL ( once the signal to write out what a build had gathered ) and stopped here
		return;
	}

	kv = dict->MatchPrefix( "model" );
	while( kv )
	{
		const char* modelKey = kv->GetKey().c_str();

		if( kv->GetValue().Length() && idStr::Icmp( modelKey, "modelTarget" ) != 0 && idStr::Icmpn( modelKey, "modelscale", 10 ) != 0 )
		{
			declManager->MediaPrint( "Precaching model %s\n", kv->GetValue().c_str() );

			// precache model/animations
			if( declManager->FindType( DECL_MODELDEF, kv->GetValue(), false ) == NULL )
			{
				// precache the render model
				renderModelManager->FindModel( kv->GetValue() );

				// precache .cm files only
				//puncho start - R1.3: a precache miss is fine; status is deliberately unused because spawn loads the model again
				cmHandle_t precached;
				collisionModelManager->LoadModel( kv->GetValue(), true, precached );
				//puncho end
			}
		}
		kv = dict->MatchPrefix( "model", kv );
	}

	// A clip model of its own. Every user of the key loads it in full when the entity spawns ( idClipModel, TrmFromModel ),
	// which for a projectile, a dropped item or a piece of debris is in the middle of play. A shipped game has it loaded
	// by now from the map's .preload list; a tree of loose files has no such list.
	kv = dict->FindKey( "clipmodel" );
	if( kv != NULL && kv->GetValue().Length() )
	{
		declManager->MediaPrint( "Precaching clip model %s\n", kv->GetValue().c_str() );
		cmHandle_t precached;
		collisionModelManager->LoadModel( kv->GetValue(), false, precached );
	}

	kv = dict->FindKey( "s_shader" );
	if( kv != NULL && kv->GetValue().Length() )
	{
		declManager->FindType( DECL_SOUND, kv->GetValue() );
	}

	kv = dict->MatchPrefix( "snd", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			declManager->FindType( DECL_SOUND, kv->GetValue() );
		}
		kv = dict->MatchPrefix( "snd", kv );
	}


	kv = dict->MatchPrefix( "gui", NULL );
	while( kv )
	{
		if( kv->GetValue().Length() )
		{
			if( !idStr::Icmp( kv->GetKey(), "gui_noninteractive" )
					|| !idStr::Icmpn( kv->GetKey(), "gui_parm", 8 )
					|| !idStr::Icmp( kv->GetKey(), "gui_inventory" ) )
			{
				// unfortunate flag names, they aren't actually a gui
			}
			else
			{
				declManager->MediaPrint( "Precaching gui %s\n", kv->GetValue().c_str() );
				idUserInterface* gui = uiManager->Alloc();
				if( gui )
				{
					gui->InitFromFile( kv->GetValue() );
					uiManager->DeAlloc( gui );
				}
			}
		}
		kv = dict->MatchPrefix( "gui", kv );
	}

	kv = dict->FindKey( "texture" );
	if( kv != NULL && kv->GetValue().Length() )
	{
		declManager->FindType( DECL_MATERIAL, kv->GetValue() );
	}

	kv = dict->MatchPrefix( "mtr", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			declManager->FindType( DECL_MATERIAL, kv->GetValue() );
		}
		kv = dict->MatchPrefix( "mtr", kv );
	}

	// handles hud icons
	kv = dict->MatchPrefix( "inv_icon", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			declManager->FindType( DECL_MATERIAL, kv->GetValue() );
		}
		kv = dict->MatchPrefix( "inv_icon", kv );
	}

	// handles teleport fx.. this is not ideal but the actual decision on which fx to use
	// is handled by script code based on the teleport number
	kv = dict->MatchPrefix( "teleport", NULL );
	if( kv != NULL && kv->GetValue().Length() )
	{
		int teleportType = atoi( kv->GetValue() );
		idStr p = ( teleportType ) ? va( "fx/teleporter%i.fx", teleportType ) : "fx/teleporter.fx";
		declManager->FindType( DECL_FX, p );
	}

	kv = dict->MatchPrefix( "fx", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			declManager->MediaPrint( "Precaching fx %s\n", kv->GetValue().c_str() );
			declManager->FindType( DECL_FX, kv->GetValue() );
		}
		kv = dict->MatchPrefix( "fx", kv );
	}

	kv = dict->MatchPrefix( "smoke", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			idStr prtName = kv->GetValue();
			int dash = prtName.Find( '-' );
			if( dash > 0 )
			{
				prtName = prtName.Left( dash );
			}
			declManager->FindType( DECL_PARTICLE, prtName );
		}
		kv = dict->MatchPrefix( "smoke", kv );
	}

	kv = dict->MatchPrefix( "skin", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			declManager->MediaPrint( "Precaching skin %s\n", kv->GetValue().c_str() );
			declManager->FindType( DECL_SKIN, kv->GetValue() );
		}
		kv = dict->MatchPrefix( "skin", kv );
	}

	kv = dict->MatchPrefix( "def", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			FindEntityDef( kv->GetValue().c_str(), false );
		}
		kv = dict->MatchPrefix( "def", kv );
	}

	// Precache all available grabber "catch" damage decls
	kv = dict->MatchPrefix( "def_damage", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			FindEntityDef( kv->GetValue() + "_catch", false );
		}
		kv = dict->MatchPrefix( "def_damage", kv );
	}

	// Should have been def_monster_damage!!
	kv = dict->FindKey( "monster_damage" );
	if( kv != NULL && kv->GetValue().Length() )
	{
		FindEntityDef( kv->GetValue(), false );
	}

	kv = dict->MatchPrefix( "item", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			FindEntityDefDict( kv->GetValue().c_str(), false );
		}
		kv = dict->MatchPrefix( "item", kv );
	}

	kv = dict->MatchPrefix( "pda_name", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			declManager->FindType( DECL_PDA, kv->GetValue().c_str(), false );
		}
		kv = dict->MatchPrefix( "pda_name", kv );
	}

	kv = dict->MatchPrefix( "video", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			declManager->FindType( DECL_VIDEO, kv->GetValue().c_str(), false );
		}
		kv = dict->MatchPrefix( "video", kv );
	}

	kv = dict->MatchPrefix( "audio", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			declManager->FindType( DECL_AUDIO, kv->GetValue().c_str(), false );
		}
		kv = dict->MatchPrefix( "audio", kv );
	}

	kv = dict->MatchPrefix( "email", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length() )
		{
			declManager->FindType( DECL_EMAIL, kv->GetValue().c_str(), false );
		}
		kv = dict->MatchPrefix( "email", kv );
	}
}

/*
===========
idGameLocal::InitScriptForMap
============
*/
void idGameLocal::InitScriptForMap()
{
	// create a thread to run frame commands on
	frameCommandThread = new idThread();
	frameCommandThread->ManualDelete();
	frameCommandThread->SetThreadName( "frameCommands" );

	// run the main game script function (not the level specific main)
	const function_t* func = program.FindFunction( SCRIPT_DEFAULTFUNC );
	if( func != NULL )
	{
		idThread* thread = new idThread( func );
		if( thread->Start() )
		{
			// thread has finished executing, so delete it
			delete thread;
		}
	}
}

/*
===================
idGameLocal::SetScriptFPS
===================
*/
void idGameLocal::SetScriptFPS( const float engineHz )
{
	idVarDef* fpsDef = program.GetDef( &type_float, "GAME_FPS", &def_namespace );
	if( fpsDef != NULL )
	{
		eval_t fpsValue;
		fpsValue._float = engineHz;
		fpsDef->SetValue( fpsValue, false );
	}
}

/*
===========
idGameLocal::GetMPPlayerDefName
============
*/
const char* idGameLocal::GetMPPlayerDefName() const
{
	if( gameType == GAME_CTF )
	{
		return "player_doommarine_ctf";
	}

	return "player_doommarine_mp";
}

/*
===========
idGameLocal::SpawnPlayer
============
*/
void idGameLocal::SpawnPlayer( int clientNum )
{
	idEntity*	ent;
	idDict		args;

	// they can connect
	Printf( "SpawnPlayer: %i\n", clientNum );

	args.SetInt( "spawn_entnum", clientNum );
	args.Set( "name", va( "player%d", clientNum + 1 ) );
	if( common->IsMultiplayer() )
	{
		args.Set( "classname", GetMPPlayerDefName() );
	}
	else
	{
		// precache the player
		args.Set( "classname", gameLocal.world->spawnArgs.GetString( "def_player", "player_doommarine" ) );
	}

	// It's important that we increment numClients before calling SpawnEntityDef, because some
	// entities want to check gameLocal.numClients to see who to operate on (such as target_removeweapons)
	if( clientNum >= numClients )
	{
		numClients = clientNum + 1;
	}

	if( !SpawnEntityDef( args, &ent ) || clientNum >= MAX_GENTITIES || entities[ clientNum ] == NULL )
	{
		Error( "Failed to spawn player as '%s'", args.GetString( "classname" ) );
	}

	// make sure it's a compatible class
	if( !ent->IsType( idPlayer::Type ) )
	{
		Error( "'%s' spawned the player as a '%s'.  Player spawnclass must be a subclass of idPlayer.", args.GetString( "classname" ), ent->GetClassname() );
	}
	mpGame.SpawnPlayer( clientNum );
}

/*
================
idGameLocal::GetClientByNum
================
*/
idPlayer* idGameLocal::GetClientByNum( int current ) const
{
	if( current < 0 || current >= numClients )
	{
		current = 0;
	}
	if( entities[current] )
	{
		return static_cast<idPlayer*>( entities[ current ] );
	}
	return NULL;
}

/*
================
idGameLocal::GetNextClientNum
================
*/
int idGameLocal::GetNextClientNum( int _current ) const
{
	int i, current;

	current = 0;
	for( i = 0; i < numClients; i++ )
	{
		current = ( _current + i + 1 ) % numClients;
		if( entities[ current ] && entities[ current ]->IsType( idPlayer::Type ) )
		{
			return current;
		}
	}

	return current;
}

/*
================
idGameLocal::GetLocalPlayer

Nothing in the game tic should EVER make a decision based on what the
local client number is, it shouldn't even be aware that there is a
draw phase even happening.  This just returns client 0, which will
be correct for single player.
================
*/
idPlayer* idGameLocal::GetLocalPlayer() const
{
	if( GetLocalClientNum() < 0 )
	{
		return NULL;
	}

	if( !entities[ GetLocalClientNum() ] || !entities[ GetLocalClientNum() ]->IsType( idPlayer::Type ) )
	{
		// not fully in game yet
		return NULL;
	}
	return static_cast<idPlayer*>( entities[ GetLocalClientNum() ] );
}

/*
================
idGameLocal::SetupClientPVS
================
*/
pvsHandle_t idGameLocal::GetClientPVS( idPlayer* player, pvsType_t type )
{
	if( player->GetPrivateCameraView() )
	{
		return pvs.SetupCurrentPVS( player->GetPrivateCameraView()->GetPVSAreas(), player->GetPrivateCameraView()->GetNumPVSAreas() );
	}
	else if( camera )
	{
		return pvs.SetupCurrentPVS( camera->GetPVSAreas(), camera->GetNumPVSAreas() );
	}
	else
	{
		return pvs.SetupCurrentPVS( player->GetPVSAreas(), player->GetNumPVSAreas() );
	}
}

/*
================
idGameLocal::SetupPlayerPVS
================
*/
void idGameLocal::SetupPlayerPVS()
{
	numDormantSources = 0;
	dormantWakesRemaining = Max( 0, g_dormantWakeBudget.GetInteger() );
	int			i;
	idEntity* 	ent;
	idPlayer* 	player;
	pvsHandle_t	otherPVS, newPVS;

	playerPVS.i = -1;
	for( i = 0; i < numClients; i++ )
	{
		ent = entities[i];
		if( !ent || !ent->IsType( idPlayer::Type ) )
		{
			continue;
		}

		player = static_cast<idPlayer*>( ent );
		idEntity* source = player->GetPrivateCameraView();
		if( source == NULL )
		{
			if( camera != NULL ) { source = camera; }
			else { source = player; }
		}
		//puncho start - P2b.2.2b-ii: distance first measures from the player's body and from its view source, so a remote
		// camera cannot sleep a monster beside its player; two a player, so dormantSources holds MAX_DORMANT_SOURCES
		if( g_dormantDistanceFirst.GetBool() )
		{
			if( numDormantSources < MAX_DORMANT_SOURCES )
			{
				dormantSources[numDormantSources++] = player->GetPhysics()->GetOrigin();
			}
			if( source != player && numDormantSources < MAX_DORMANT_SOURCES )
			{
				dormantSources[numDormantSources++] = source->GetPhysics()->GetOrigin();
			}
		}
		else if( numDormantSources < MAX_CLIENTS )
		{
			dormantSources[numDormantSources++] = source->GetPhysics()->GetOrigin();
		}
		//puncho end


		if( playerPVS.i == -1 )
		{
			playerPVS = GetClientPVS( player, PVS_NORMAL );
		}
		else
		{
			otherPVS = GetClientPVS( player, PVS_NORMAL );
			newPVS = pvs.MergeCurrentPVS( playerPVS, otherPVS );
			pvs.FreeCurrentPVS( playerPVS );
			pvs.FreeCurrentPVS( otherPVS );
			playerPVS = newPVS;
		}

		if( playerConnectedAreas.i == -1 )
		{
			playerConnectedAreas = GetClientPVS( player, PVS_CONNECTED_AREAS );
		}
		else
		{
			otherPVS = GetClientPVS( player, PVS_CONNECTED_AREAS );
			newPVS = pvs.MergeCurrentPVS( playerConnectedAreas, otherPVS );
			pvs.FreeCurrentPVS( playerConnectedAreas );
			pvs.FreeCurrentPVS( otherPVS );
			playerConnectedAreas = newPVS;
		}

		// if portalSky is preset, then merge into pvs so we get rotating brushes, etc
		if( portalSkyEnt.GetEntity() )
		{
			idEntity* skyEnt = portalSkyEnt.GetEntity();

			otherPVS = pvs.SetupCurrentPVS( skyEnt->GetPVSAreas(), skyEnt->GetNumPVSAreas() );
			newPVS = pvs.MergeCurrentPVS( playerPVS, otherPVS );
			pvs.FreeCurrentPVS( playerPVS );
			pvs.FreeCurrentPVS( otherPVS );
			playerPVS = newPVS;

			otherPVS = pvs.SetupCurrentPVS( skyEnt->GetPVSAreas(), skyEnt->GetNumPVSAreas() );
			newPVS = pvs.MergeCurrentPVS( playerConnectedAreas, otherPVS );
			pvs.FreeCurrentPVS( playerConnectedAreas );
			pvs.FreeCurrentPVS( otherPVS );
			playerConnectedAreas = newPVS;
		}
	}
}

/*
================
idGameLocal::FreePlayerPVS
================
*/
void idGameLocal::FreePlayerPVS()
{
	if( playerPVS.i != -1 )
	{
		pvs.FreeCurrentPVS( playerPVS );
		playerPVS.i = -1;
	}
	if( playerConnectedAreas.i != -1 )
	{
		pvs.FreeCurrentPVS( playerConnectedAreas );
		playerConnectedAreas.i = -1;
	}
}

/*
================
idGameLocal::InPlayerPVS

  should only be called during entity thinking and event handling
================
*/
bool idGameLocal::InPlayerPVS( idEntity* ent ) const
{
	if( playerPVS.i == -1 )
	{
		return false;
	}
	return pvs.InCurrentPVS( playerPVS, ent->GetPVSAreas(), ent->GetNumPVSAreas() );
}

/*
================
idGameLocal::InPlayerConnectedArea

  should only be called during entity thinking and event handling
================
*/
bool idGameLocal::InPlayerConnectedArea( idEntity* ent ) const
{
	if( playerConnectedAreas.i == -1 )
	{
		return false;
	}
	return pvs.InCurrentPVS( playerConnectedAreas, ent->GetPVSAreas(), ent->GetNumPVSAreas() );
}

/*
================
idGameLocal::UpdateGravity
================
*/
void idGameLocal::UpdateGravity()
{
	idEntity* ent;

	if( g_gravity.IsModified() )
	{
		if( g_gravity.GetFloat() == 0.0f )
		{
			g_gravity.SetFloat( 1.0f );
		}
		gravity.Set( 0, 0, -g_gravity.GetFloat() );

		// update all physics objects
		for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
		{
			if( ent->IsType( idAFEntity_Generic::Type ) )
			{
				idPhysics* phys = ent->GetPhysics();
				if( phys )
				{
					phys->SetGravity( gravity );
				}
			}
		}
		g_gravity.ClearModified();
	}
}

/*
================
idGameLocal::GetGravity
================
*/
const idVec3& idGameLocal::GetGravity() const
{
	return gravity;
}

/*
================
idGameLocal::SortActiveEntityList

  Sorts the active entity list such that pushing entities come first,
  actors come next and physics team slaves appear after their master.
================
*/
void idGameLocal::SortActiveEntityList()
{
	idEntity* ent, *next_ent, *master, *part;

	// if the active entity list needs to be reordered to place physics team masters at the front
	if( sortTeamMasters )
	{
		for( ent = activeEntities.Next(); ent != NULL; ent = next_ent )
		{
			next_ent = ent->activeNode.Next();
			master = ent->GetTeamMaster();
			if( master && master == ent )
			{
				ent->activeNode.Remove();
				ent->activeNode.AddToFront( activeEntities );
			}
		}
		//puncho - P2b.2.1a: inside the body that reordered, never after the call, which runs every tic
		if( entityHot.activeMaintained )
		{
			entityHot.ActiveRebuild();
		}
	}

	// if the active entity list needs to be reordered to place pushers at the front
	if( sortPushers )
	{

		for( ent = activeEntities.Next(); ent != NULL; ent = next_ent )
		{
			next_ent = ent->activeNode.Next();
			master = ent->GetTeamMaster();
			if( !master || master == ent )
			{
				// check if there is an actor on the team
				for( part = ent; part != NULL; part = part->GetNextTeamEntity() )
				{
					if( part->GetPhysics()->IsType( idPhysics_Actor::Type ) )
					{
						break;
					}
				}
				// if there is an actor on the team
				if( part )
				{
					ent->activeNode.Remove();
					ent->activeNode.AddToFront( activeEntities );
				}
			}
		}

		for( ent = activeEntities.Next(); ent != NULL; ent = next_ent )
		{
			next_ent = ent->activeNode.Next();
			master = ent->GetTeamMaster();
			if( !master || master == ent )
			{
				// check if there is an entity on the team using parametric physics
				for( part = ent; part != NULL; part = part->GetNextTeamEntity() )
				{
					if( part->GetPhysics()->IsType( idPhysics_Parametric::Type ) )
					{
						break;
					}
				}
				// if there is an entity on the team using parametric physics
				if( part )
				{
					ent->activeNode.Remove();
					ent->activeNode.AddToFront( activeEntities );
				}
			}
		}
		//puncho - P2b.2.1a
		if( entityHot.activeMaintained )
		{
			entityHot.ActiveRebuild();
		}
	}

	sortTeamMasters = false;
	sortPushers = false;
}



/*
========================
idGameLocal::SetInterpolation
========================
*/
void idGameLocal::SetInterpolation( const float fraction, const int serverGameMS, const int ssStartTime, const int ssEndTime )
{
	netInterpolationInfo.previousServerGameMs = netInterpolationInfo.serverGameMs;
	netInterpolationInfo.pct = fraction;
	netInterpolationInfo.serverGameMs = serverGameMS;
	netInterpolationInfo.ssStartTime = ssStartTime;
	netInterpolationInfo.ssEndTime = ssEndTime;
}


/*
================
idGameLocal::RunTimeGroup2
================
*/
int idGameLocal::RunTimeGroup2( idUserCmdMgr& userCmdMgr )
{
	idEntity* ent;
	int num = 0;

	SelectTimeGroup( true );

	//puncho start - P2b.2.2a: over the active mirror, as RunFrame's think walk (K6); the row's TIME_GROUP2 bit first
	if( entityHot.walksOn )
	{
		for( entityHot.activeCursor = 0; entityHot.activeCursor < entityHot.activeNum; entityHot.activeCursor++ )
		{
			const int n = entityHot.activeOrder[ entityHot.activeCursor ];
			if( n < 0 || ( entityHot.think[ n ].bits & HOT_TIMEGROUP2 ) == 0 )
			{
				continue;
			}
			RunEntityThink( *entities[ n ], userCmdMgr );
			num++;
		}
		entityHot.activeCursor = -1;
		entityHot.walkTG2Thinks += num;
		SelectTimeGroup( false );
		return num;
	}
	//puncho end

	for( ent = activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
	{
		if( ent->GetTimeGroup() != TIME_GROUP2 )
		{
			continue;
		}
		RunEntityThink( *ent, userCmdMgr );
		num++;
	}

	SelectTimeGroup( false );
	return num;	//puncho - P2b.0.3: g_passProfile's nTG2
}

/*
================
idGameLocal::RunEntityThink
================
*/
void idGameLocal::RunEntityThink( idEntity& ent, idUserCmdMgr& userCmdMgr )
{
	//puncho start - P2b.0.3: a level-1 timed walk takes the out-of-line twin; any other think pays this one test
	if( passTag != PASS_TAG_NONE )
	{
		RunEntityThinkTimed( ent, userCmdMgr );
		return;
	}
	//puncho end

	if( ent.entityNumber < MAX_PLAYERS )
	{
		// Players may run more than one think per frame in MP,
		// if there is a large buffer of usercmds from the network.
		// Players will always run exactly one think in singleplayer.
		RunAllUserCmdsForPlayer( userCmdMgr, ent.entityNumber );
	}
	//puncho start - P2b.2.2b-i (S2b-2 K7): with the lift latched, a dormancy row's CheckDormant runs here, at the moment
	// its Think would run it first: a sleeper's Think is not called, and an awake row's Think skips its own test
	else if( entityHot.dormancyOn && ( entityHot.think[ ent.entityNumber ].bits & HOT_DORMANCY ) != 0 )
	{
		if( ent.CheckDormant() )
		{
			entityHot.sleepersSkipped++;
		}
		else
		{
			entityHot.dormancyCheckedFor = ent.entityNumber;
			ent.Think();
			entityHot.dormancyCheckedFor = -1;
		}
	}
	//puncho end
	else
	{
		// Non-player entities always run one think.
		ent.Think();
	}
}

//puncho start - P2b.0.3
/*
================
idGameLocal::RunEntityThinkTimed

  RunEntityThink's timed twin, out of line so the untimed one stays the parent's size and inlines into the walks. The
  TIME_GROUP1 walks' thinks sum to usThinkSum, a sleeper's (dormant on return) to usSleeperThink too; RunTimeGroup2's
  are taken out of its bracket (usWalkTG2).
================
*/
void idGameLocal::RunEntityThinkTimed( idEntity& ent, idUserCmdMgr& userCmdMgr )
{
	const double start = Sys_GetClockTicks();
	if( ent.entityNumber < MAX_PLAYERS )
	{
		RunAllUserCmdsForPlayer( userCmdMgr, ent.entityNumber );
	}
	//puncho start - P2b.2.2b-i: RunEntityThink's lifted test, inside the clock pair
	else if( entityHot.dormancyOn && ( entityHot.think[ ent.entityNumber ].bits & HOT_DORMANCY ) != 0 )
	{
		if( ent.CheckDormant() )
		{
			entityHot.sleepersSkipped++;
		}
		else
		{
			entityHot.dormancyCheckedFor = ent.entityNumber;
			ent.Think();
			entityHot.dormancyCheckedFor = -1;
		}
	}
	//puncho end
	else
	{
		ent.Think();
	}
	const double ticks = Sys_GetClockTicks() - start;
	if( passTag == PASS_TAG_WALK )
	{
		passStats.tThinkSum += ticks;
		if( ent.fl.isDormant )
		{
			passStats.tSleeperThink += ticks;
			passStats.nSleeperThink++;
		}
	}
	else
	{
		passStats.tTG2Thinks += ticks;
	}
}
//puncho end

//puncho start - P2b.2.6 (plans/map-graph/stages/S2b-2-entity-tables.md §8, K10): the group-1 AI phase block
// the phase order's sort: the low GENTITYNUM_BITS of a packed spawn id are the entity number
class idSortPhaseOrder : public idSort_Quick< int, idSortPhaseOrder >
{
public:
	int Compare( const int& a, const int& b ) const
	{
		return ( a & ( MAX_GENTITIES - 1 ) ) - ( b & ( MAX_GENTITIES - 1 ) );
	}
};

/*
================
idGameLocal::RunPhaseBlock

  ai_thinkPhases (plans/map-graph/stages/S2b-2-entity-tables.md §8 P2b.2.6, K10): the group-1 mirror walk calls this at
  its first HOT_PHASED row, and every phased group-1 row from that slot on (the members) thinks here as one block, in
  entity order: phase 0 the lifted CheckDormant, sampled once (a sleeper stays out for the tic, so a same-tic wake takes
  effect next tic), then ThinkSense, ThinkDecide (a member's pain flags cleared right after its own decide), ThinkMove and
  ThinkPresent, each over every awake member before the next. A member whose slot now holds another spawn id, or none,
  runs no later phase; a replacement thinks whole when the walk meets it. Returns the members, sleepers included.
================
*/
int idGameLocal::RunPhaseBlock()
{
	const bool timed = passTag == PASS_TAG_WALK;
	const double start = timed ? Sys_GetClockTicks() : 0.0;

	// the order. HOT_SKIP rows are MP-E1's and run nothing; no tier is read, since every phase runs every tic here
	aiPhaseCount = 0;
	for( int i = entityHot.activeCursor; i < entityHot.activeNum; i++ )
	{
		const int n = entityHot.activeOrder[ i ];
		if( n >= 0 && ( entityHot.think[ n ].bits & ( HOT_PHASED | HOT_SKIP | HOT_TIMEGROUP2 ) ) == HOT_PHASED )
		{
			aiPhaseOrder[ aiPhaseCount++ ] = ( spawnIds[ n ] << GENTITYNUM_BITS ) | n;
		}
	}
	idSortPhaseOrder().Sort( aiPhaseOrder, aiPhaseCount );

	// phase 0: fl.isDormant, which only CheckDormant writes, is the sample the four phases read
	int awake = 0;
	for( int k = 0; k < aiPhaseCount; k++ )
	{
		const int n = aiPhaseOrder[ k ] & ( MAX_GENTITIES - 1 );
		idEntity* ent = entities[ n ];
		if( ent == NULL || ( ( spawnIds[ n ] << GENTITYNUM_BITS ) | n ) != aiPhaseOrder[ k ] )
		{
			continue;
		}
		if( ent->CheckDormant() )
		{
			entityHot.sleepersSkipped++;
			continue;
		}
		awake++;
	}
	aiStats.phasedMonsters += awake;

	if( ai_think.GetBool() )
	{
		const bool profile = ai_profile.GetInteger() != 0;
		int* const usPhase[ 4 ] = { &aiStats.usPhaseSense, &aiStats.usPhaseDecide, &aiStats.usPhaseMove, &aiStats.usPhasePresent };
		for( int phase = 0; phase < 4; phase++ )
		{
			for( int k = 0; k < aiPhaseCount; k++ )
			{
				const int n = aiPhaseOrder[ k ] & ( MAX_GENTITIES - 1 );
				idEntity* ent = entities[ n ];
				if( ent == NULL || ( ( spawnIds[ n ] << GENTITYNUM_BITS ) | n ) != aiPhaseOrder[ k ] || ent->fl.isDormant )
				{
					continue;
				}
				idAI* ai = static_cast< idAI* >( ent );		// the spawn id is the one the order took from a HOT_PHASED row

				// the profile as Think's envelope: the copy before the clock, this AI's share by difference, summed
				// over its four phases into lastThinkStats
				aiTicStats_t statsBefore;		// written and read only under profile
				uint64 usStart = 0;
				if( profile )
				{
					if( phase == 0 )
					{
						memset( &ai->lastThinkStats, 0, sizeof( ai->lastThinkStats ) );
					}
					statsBefore = aiStats;
					usStart = Sys_Microseconds();
				}
				switch( phase )
				{
					case 0:
						ai->ThinkSense( previousTime, time );
						break;
					case 1:
						ai->ThinkDecide( previousTime, time, true );
						break;
					case 2:
						ai->ThinkMove( previousTime, time, true );
						break;
					default:
						ai->ThinkPresent( previousTime, time );
						break;
				}
				if( profile )
				{
					const int us = ( int )( Sys_Microseconds() - usStart );
					aiStats.usThink += us;
					*usPhase[ phase ] += us;
					const int* after = ( const int* )&aiStats;
					const int* before = ( const int* )&statsBefore;
					int* sum = ( int* )&ai->lastThinkStats;
					for( int i = 0; i < AI_TIC_STAT_INTS; i++ )
					{
						sum[i] += after[i] - before[i];
					}
					if( phase == 3 && ai->lastThinkStats.usThink > aiHudStats.worst.usThink )
					{
						aiHudStats.worst = ai->lastThinkStats;
						idStr::Copynz( aiHudStats.worstName, ai->name.c_str(), sizeof( aiHudStats.worstName ) );
					}
				}
			}
		}
	}

	if( timed )
	{
		passStats.tThinkSum += Sys_GetClockTicks() - start;
	}
	return aiPhaseCount;
}

/*
================
idGameLocal::PhaseMember

  after the block, whether the walk's row took part in it: aiPhaseOrder searched by entity number, then the spawn id, so
  an entity that reused a member's slot during the block is no member
================
*/
bool idGameLocal::PhaseMember( int entityNumber ) const
{
	const int id = ( spawnIds[ entityNumber ] << GENTITYNUM_BITS ) | entityNumber;
	int lo = 0;
	int hi = aiPhaseCount - 1;
	while( lo <= hi )
	{
		const int mid = ( lo + hi ) >> 1;
		const int n = aiPhaseOrder[ mid ] & ( MAX_GENTITIES - 1 );
		if( n == entityNumber )
		{
			return aiPhaseOrder[ mid ] == id;
		}
		if( n < entityNumber )
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid - 1;
		}
	}
	return false;
}
//puncho end

idCVar g_recordTrace( "g_recordTrace", "0", CVAR_BOOL, "" );

// jmarshall
/*
================
idGameLocal::RunSharedThink
================
*/
int idGameLocal::RunSharedThink()
{
	idEntity* ent;
	int num = 0;	//puncho - P2b.0.3: g_passProfile's nShared, the calls made (a SharedThink that activates an entity appends it)
	//puncho start - P2b.2.2a: over the active mirror (K6), calling only the rows whose class overrides SharedThink
	// (HOT_SHARED): idClass's is empty, so a row skipped did nothing, and the count is the calls made
	if( entityHot.walksOn )
	{
		for( entityHot.activeCursor = 0; entityHot.activeCursor < entityHot.activeNum; entityHot.activeCursor++ )
		{
			const int n = entityHot.activeOrder[ entityHot.activeCursor ];
			if( n < 0 || ( entityHot.think[ n ].bits & HOT_SHARED ) == 0 )
			{
				continue;
			}
			entities[ n ]->SharedThink();
			num++;
		}
		entityHot.activeCursor = -1;
		entityHot.walkSharedCalls += num;
		return num;
	}
	//puncho end
	for( ent = activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
	{
		ent->SharedThink();
		num++;
	}
	return num;
}
// jmarshall end

//puncho start - camera-relative WP-CRV: the tic hooks of walkTics (GameVerify.cpp); they return at once unless it is armed
void GameVerify_BeginTic();
void GameVerify_EndTic();
//puncho end

//puncho start - P2b.0.3 (plans/map-graph/stages/S2b-0-gates-measurements.md §6): g_passProfile's state outside the
// per-tic record. The level is read once per tic into passLevel; the per-entity sites test passTag alone.
static const int	PASS_CALIBRATION_PAIRS = 100000;	// empty clock pairs timed when the level leaves 0
static const int	PASS_CSV_COLUMNS = 39;				// the appended ai_profileLog columns
static int			passLevel = 0;						// g_passProfile as read at the start of this tic
static float		passOverheadNs = 0.0f;				// mean of one empty Sys_GetClockTicks pair, ns
static bool			passCountersOn = false;				// level 2's counter group is open
static uintptr_t	passCountersThread = 0;				// the thread that opened it, the only one it counts
static uint64		passCounterBase[ SYS_NUM_PERF_COUNTERS ];	// the counters at the last read

/*
================
PassLap

  Adds the clock since mark to accum and moves mark to now, so back-to-back passes share one read.
================
*/
static ID_INLINE void PassLap( double& accum, double& mark )
{
	const double now = Sys_GetClockTicks();
	accum += now - mark;
	mark = now;
}

/*
================
PassCountersLap

  Level 2: reads the counter group, stores its change since the last read as pass's (pass -1 only sets the base),
  then moves mark past the read, so no clock bracket holds the read's system call. A failed read leaves the tic's
  level 2 columns blank.
================
*/
static void PassCountersLap( passTicStats_t& ps, int pass, double& mark )
{
	if( !passCountersOn )
	{
		return;
	}
	uint64 now[ SYS_NUM_PERF_COUNTERS ];
	if( !Sys_PerfCountersRead( now ) )
	{
		ps.counted = false;
		return;
	}
	if( pass >= 0 )
	{
		for( int i = 0; i < SYS_NUM_PERF_COUNTERS; i++ )
		{
			ps.counters[ pass ][ i ] = now[ i ] - passCounterBase[ i ];
		}
	}
	memcpy( passCounterBase, now, sizeof( passCounterBase ) );
	mark = Sys_GetClockTicks();
}

/*
================
idGameLocal::PassProfileBeginTic

  Reads g_passProfile once for the tic and decides whether the tic is timed: one whole tic in g_passProfileEvery, so
  a timed tic's walk, think sum and walk overhead come from the same entities, the players' usercmd thinks included;
  sampled entity by entity, a player's several usercmd thinks against one walk could drive the overhead negative. The
  phase advances one tic per period ( framenum + framenum / every ), so the samples do not lock onto work the engine
  runs every so many tics. Leaving level 0 calibrates the bracket: the mean of PASS_CALIBRATION_PAIRS back-to-back
  clock reads, about 2 ms once, before the tic's first pass. Level 1 times the per-entity sites; level 2 times the whole
  passes only and reads the counter group around them, so its cycles and instructions hold no per-entity bracket. The
  group counts the thread that opened it: when the tics move (com_smp, the editors) it is reopened on the new one with
  one line; when it cannot open, Sys_PerfCountersOpen prints its one line and the level falls back to 1.
================
*/
void idGameLocal::PassProfileBeginTic()
{
	passTag = PASS_TAG_NONE;
	if( passCountersOn && Sys_GetCurrentThreadID() != passCountersThread )
	{
		Sys_PerfCountersClose();
		passCountersOn = Sys_PerfCountersOpen();
		passCountersThread = Sys_GetCurrentThreadID();
		Printf( "g_passProfile: the tics moved to thread %llu; the counter group %s\n", ( unsigned long long )passCountersThread,
				passCountersOn ? "was reopened on it" : "could not reopen, level 1" );
		if( !passCountersOn )
		{
			g_passProfile.SetInteger( 1 );
			passLevel = 1;
		}
	}
	int level = g_passProfile.GetInteger();
	if( level != passLevel )
	{
		if( passLevel == 0 && level > 0 )
		{
			double sum = 0.0;
			for( int i = 0; i < PASS_CALIBRATION_PAIRS; i++ )
			{
				const double start = Sys_GetClockTicks();
				sum += Sys_GetClockTicks() - start;
			}
			passOverheadNs = ( float )( sum / PASS_CALIBRATION_PAIRS * 1.0e9 / Sys_ClockTicksPerSecond() );
		}
		if( level == 2 && !passCountersOn )
		{
			passCountersOn = Sys_PerfCountersOpen();
			passCountersThread = Sys_GetCurrentThreadID();
			if( !passCountersOn )
			{
				level = 1;
				g_passProfile.SetInteger( 1 );
			}
		}
		else if( level < 2 && passCountersOn )
		{
			Sys_PerfCountersClose();
			passCountersOn = false;
		}
		passLevel = level;
	}
	const int every = Max( 1, g_passProfileEvery.GetInteger() );
	passTimed = passLevel > 0 && ( ( framenum + framenum / every ) % every ) == 0;
	if( passTimed )
	{
		memset( &passStats, 0, sizeof( passStats ) );
		passStats.perEntity = ( passLevel == 1 );
		passStats.counted = passCountersOn;
	}
}

/*
================
idGameLocal::PassProfileShutdown

  Closes level 2's counter group; the next level change after a restart calibrates and opens again.
================
*/
void idGameLocal::PassProfileShutdown()
{
	if( passCountersOn )
	{
		Sys_PerfCountersClose();
		passCountersOn = false;
	}
	passLevel = 0;
}
//puncho end

/*
================
idGameLocal::RunFrame
================
*/
void idGameLocal::RunFrame( idUserCmdMgr& cmdMgr, gameReturn_t& ret )
{
	//puncho start - P0: one cvar capture; clocks and diagnostic writes are behind that captured bool
	bool resetAvoidanceStats = !concurrencyStats;
	concurrencyStats = com_concurrencyStats.GetBool();
	uint64 concurrencyStart = 0, concurrencyEnd = 0;
	if( concurrencyStats )
	{
		concurrencyStart = Sys_Microseconds();
		concurrencyUsTic = concurrencyUsThink = concurrencyUsEvents = 0;
	}
	//puncho end
	clip.GetMapStatistics( mapClipStart );
	mapAllocStart = Mem_GetAllocationCount();
	SCOPED_PROFILE_EVENT( "RunFrame" );

	idEntity* 	ent;
	int			num;
	float		ms;
	idTimer		timer_think, timer_events, timer_singlethink;
	clipStats_t	clipBefore, clipAfter;	//puncho - ai-harness
	double		passMark = 0.0;			//puncho - P2b.0.3: the clock at the last pass boundary of a timed tic

	idPlayer*	player;
	const renderView_t* view;

	if( g_recordTrace.GetBool() )
	{
		bool result = BeginTraceRecording( "e:\\gametrace.pix2" );
		if( !result )
		{
			//idLib::Printf( "BeginTraceRecording: error %d\n", GetLastError() );
		}
	}

#ifdef _DEBUG
	if( common->IsMultiplayer() )
	{
		assert( !common->IsClient() );
	}
#endif

	if( gameRenderWorld == NULL )
	{
		return;
	}

	//puncho start - content check: the implicit decls this frame's events use first are announced in one batch at its
	// end, not one reliable each: a frame of first uses would otherwise fill the 64-message reliable queue and drop peers.
	// A client applies the batch before it decodes the queued events; PlayGlobalSound, which decodes on arrival, flushes
	declRemapDeferred = true;
	//puncho end

	SyncPlayersWithLobbyUsers( false );
	ServerSendNetworkSyncCvars();

	player = GetLocalPlayer();

	if( !common->IsMultiplayer() && g_stopTime.GetBool() )
	{
		// clear any debug lines from a previous frame
		gameRenderWorld->DebugClearLines( time + 1 );

		// set the user commands for this frame
		if( player )
		{
			player->HandleUserCmds( cmdMgr.GetUserCmdForPlayer( GetLocalClientNum() ) );
			cmdMgr.MakeReadPtrCurrentForPlayer( GetLocalClientNum() );
			player->Think();
		}
	}
	else
	{
		do
		{
			// update the game time
			framenum++;
			fast.previousTime = FRAME_TO_MSEC( framenum - 1 );
			fast.time = FRAME_TO_MSEC( framenum );
			fast.realClientTime = fast.time;
			SetServerGameTimeMs( fast.time );

			ComputeSlowScale();

			slow.previousTime = slow.time;
			slow.time += idMath::Ftoi( ( fast.time - fast.previousTime ) * slowmoScale );
			slow.realClientTime = slow.time;

			SelectTimeGroup( false );

#ifdef GAME_DLL
			// allow changing SIMD usage on the fly
			if( com_forceGenericSIMD.IsModified() )
			{
				idSIMD::InitProcessor( "game", com_forceGenericSIMD.GetBool() );
			}
#endif

			// make sure the random number counter is used each frame so random events
			// are influenced by the player's actions
			random.RandomInt();

			if( player )
			{
				// update the renderview so that any gui videos play from the right frame
				view = player->GetRenderView();
				if( view )
				{
					gameRenderWorld->SetRenderView( view );
				}
			}

			// clear any debug lines from a previous frame
			gameRenderWorld->DebugClearLines( time );

			// clear any debug polygons from a previous frame
			gameRenderWorld->DebugClearPolygons( time );

			// free old smoke particles
			smokeParticles->FreeSmokes();

			// process events on the server
			ServerProcessEntityNetworkEventQueue();

			// update our gravity vector if needed.
			UpdateGravity();

			//puncho start - camera-relative WP-CRV: walkTics moves the player here, before the PVS and the think loop
			GameVerify_BeginTic();
			//puncho end
#if defined( USE_SOUND_MIXER )
			//puncho - DLE r2 (AXDLEB-1): the sound editor's queued command, on the first tic of each rendered frame: the
			// open session forces this tic onto the main thread before sound Render; CommitMapTransition still checks a
			// departure on every tic, outside this latch
			if( com_editors & EDITOR_SOUND )
			{
				ImGuiTools::SoundEditor::Instance().RunTic();
			}
#endif

			//puncho - P2b.2.1a, P2b.2.2a, P2b.2.2b-i, P2b.2.6: the hot table's switches for this tic, outside the timed passes (EntityPasses.cpp)
			entityHot.LatchTic( g_entityTable.GetBool(), g_entityTableVerify.GetBool(), g_entityPassWalks.GetBool(), g_entityPassDormancy.GetBool(), ai_thinkPhases.GetBool() );

			//puncho start - P2b.0.3: a timed tic brackets the passes from here to the events
			PassProfileBeginTic();
			if( passTimed )
			{
				passMark = Sys_GetClockTicks();
				PassCountersLap( passStats, -1, passMark );
			}
			//puncho end

			// create a merged pvs for all players
			SetupPlayerPVS();
			//puncho start - P2b.0.3
			if( passTimed )
			{
				PassLap( passStats.tPVS, passMark );
				PassCountersLap( passStats, PASS_COUNTED_PVS, passMark );
			}
			//puncho end

			// sort the active entity list
			SortActiveEntityList();
			//puncho start - P2b.0.3
			if( passTimed )
			{
				PassLap( passStats.tSort, passMark );
				PassCountersLap( passStats, PASS_COUNTED_SORT, passMark );
			}
			//puncho end

			//puncho start - ai-harness (00-PLAN.md §2.2, §2.6): the one reset of the live census; snapStats is copied
			// here rather than read later because ServerWriteSnapshot runs on the main thread between game frames.
			// idClip's own counters are read by difference around the think loop so PrintStatistics can keep
			// zeroing them
			memset( &aiStats, 0, sizeof( aiStats ) );
			memset( &aiHudStats.worst, 0, sizeof( aiHudStats.worst ) );
			aiHudStats.worstName[0] = '\0';
			aiHudStats.snap = snapStats;
			clip.GetStatistics( clipBefore );
			//puncho end

			//puncho - P0: census is reset; prediction reads only the state left by previous thinks
			if( concurrencyStats )
			{
				idAI::CaptureAvoidanceStats( resetAvoidanceStats );
				resetAvoidanceStats = false;
			}

			timer_think.Clear();
			timer_think.Start();

			//puncho start - P2b.0.3: the think walks alone; on a level-1 tic their thinks run the timed twins
			if( passTimed )
			{
				passMark = Sys_GetClockTicks();
				PassCountersLap( passStats, -1, passMark );
				passTag = passStats.perEntity ? PASS_TAG_WALK : PASS_TAG_NONE;
			}
			//puncho end

			// let entities think
			//puncho start - P2b.2.2a (plans/map-graph/stages/S2b-2-entity-tables.md K6): with g_entityTable and
			// g_entityPassWalks latched, the three walks below go over the active mirror, in the list's order. The cursor is
			// entityHot's, since an append inside a think can compact the mirror and move it; activeNum is read again every
			// step, so an entity a think activates is visited as the list walk visits it; a tombstone is skipped; a row's
			// bits are read before its entity
			if( entityHot.walksOn )
			{
				num = 0;
				if( g_timeentities.GetFloat() )
				{
					for( entityHot.activeCursor = 0; entityHot.activeCursor < entityHot.activeNum; entityHot.activeCursor++ )
					{
						const int n = entityHot.activeOrder[ entityHot.activeCursor ];
						if( n < 0 )
						{
							continue;
						}
						ent = entities[ n ];
						if( g_cinematic.GetBool() && inCinematic && ( entityHot.think[ n ].bits & HOT_CINEMATIC ) == 0 )
						{
							ent->GetPhysics()->UpdateTime( time );
							continue;
						}
						timer_singlethink.Clear();
						timer_singlethink.Start();
						RunEntityThink( *ent, cmdMgr );
						timer_singlethink.Stop();
						ms = timer_singlethink.Milliseconds();
						if( ms >= g_timeentities.GetFloat() )
						{
							Printf( "%d: entity '%s': %.1f ms\n", time, ent->name.c_str(), ms );
						}
						num++;
					}
				}
				else if( inCinematic )
				{
					for( entityHot.activeCursor = 0; entityHot.activeCursor < entityHot.activeNum; entityHot.activeCursor++ )
					{
						const int n = entityHot.activeOrder[ entityHot.activeCursor ];
						if( n < 0 )
						{
							continue;
						}
						if( g_cinematic.GetBool() && ( entityHot.think[ n ].bits & HOT_CINEMATIC ) == 0 )
						{
							entities[ n ]->GetPhysics()->UpdateTime( time );
							continue;
						}
						RunEntityThink( *entities[ n ], cmdMgr );
						num++;
					}
				}
				else
				{
					bool phaseBlockRan = false;	//puncho - P2b.2.6
					for( entityHot.activeCursor = 0; entityHot.activeCursor < entityHot.activeNum; entityHot.activeCursor++ )
					{
						const int n = entityHot.activeOrder[ entityHot.activeCursor ];
						if( n < 0 || ( entityHot.think[ n ].bits & HOT_TIMEGROUP2 ) != 0 )
						{
							continue;
						}
						//puncho start - P2b.2.6: with ai_thinkPhases latched the first phased row runs the phase block for
						// every phased row and the walk skips them after it; a phased row the block did not take (one that
						// joined during it, or reused a member's slot) thinks whole; a HOT_SKIP row runs nothing (MP-E1's)
						if( entityHot.phasesOn && ( entityHot.think[ n ].bits & ( HOT_PHASED | HOT_SKIP ) ) != 0 )
						{
							if( !phaseBlockRan )
							{
								num += RunPhaseBlock();
								phaseBlockRan = true;
								continue;
							}
							if( ( entityHot.think[ n ].bits & HOT_SKIP ) != 0 || PhaseMember( n ) )
							{
								continue;
							}
							aiStats.phaseLateJoins++;
						}
						//puncho end
						RunEntityThink( *entities[ n ], cmdMgr );
						num++;
					}
				}
				entityHot.activeCursor = -1;
			}
			//puncho end
			else if( g_timeentities.GetFloat() )	//puncho - P2b.2.2a: else the list walks, as stock
			{
				num = 0;
				for( ent = activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
				{
					if( g_cinematic.GetBool() && inCinematic && !ent->IsCinematic() )
					{
						ent->GetPhysics()->UpdateTime( time );
						continue;
					}
					timer_singlethink.Clear();
					timer_singlethink.Start();
					RunEntityThink( *ent, cmdMgr );
					timer_singlethink.Stop();
					ms = timer_singlethink.Milliseconds();
					if( ms >= g_timeentities.GetFloat() )
					{
						Printf( "%d: entity '%s': %.1f ms\n", time, ent->name.c_str(), ms );
					}
					num++;
				}
			}
			else
			{
				if( inCinematic )
				{
					num = 0;
					for( ent = activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
					{
						if( g_cinematic.GetBool() && !ent->IsCinematic() )
						{
							ent->GetPhysics()->UpdateTime( time );
							continue;
						}
						RunEntityThink( *ent, cmdMgr );
						num++;
					}
				}
				else
				{
					num = 0;
					for( ent = activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
					{
						if( ent->GetTimeGroup() != TIME_GROUP1 )
						{
							continue;
						}
						RunEntityThink( *ent, cmdMgr );
						num++;
					}
				}
			}

			//puncho start - P2b.0.3
			if( passTimed )
			{
				PassLap( passStats.tThinkWalk, passMark );
				PassCountersLap( passStats, PASS_COUNTED_WALK, passMark );
				passStats.numWalk = num;
				passTag = passStats.perEntity ? PASS_TAG_TG2 : PASS_TAG_NONE;
			}
			//puncho end
			const int numTG2 = RunTimeGroup2( cmdMgr );	//puncho - P2b.0.3: the counts come from the walks, no list is walked to count
			//puncho start - P2b.0.3
			if( passTimed )
			{
				PassLap( passStats.tTG2, passMark );
				passStats.nTG2 = numTG2;
				passTag = PASS_TAG_NONE;
			}
			//puncho end
// jmarshall
			const int numShared = RunSharedThink();	//puncho - P2b.0.3
// jmarshall end
			//puncho start - P2b.0.3
			if( passTimed )
			{
				PassLap( passStats.tShared, passMark );
				passStats.nShared = numShared;
			}
			//puncho end
			//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md §3.3, WP-A5): the neighbour grid from the positions this
			// tic's physics produced, read by the next tic's thinks; separation needs it, the obstacle gather uses it when there
			if( ai_neighborGrid.GetBool() || ai_separation.GetBool() )
			{
				BuildNeighborGrid();
			}
			//puncho end
			//puncho start - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): the shooter tokens for the next tic's
			// thinks, from this tic's asks, failures and positions; inside the merged player PVS (the clock's tier reads it)
			if( ai_shooterTokens.GetBool() )
			{
				idAI::AssignShooterTokens();
			}
			//puncho end
			// Run catch-up for any client projectiles.
			// This is done after the main think so that all projectiles will be up-to-date
			// when snapshots are created.
			if( common->IsMultiplayer() && common->IsServer() && g_projectileCatchUp.GetBool() )
			{
				while( SimulateProjectiles() )
				{
				}
			}
			//puncho start - P2b.0.3
			if( passTimed )
			{
				PassLap( passStats.tPost, passMark );
			}
			//puncho end



			// remove any entities that have stopped thinking
			if( numEntitiesToDeactivate )
			{
				idEntity* next_ent;
				int c = 0;
				for( ent = activeEntities.Next(); ent != NULL; ent = next_ent )
				{
					next_ent = ent->activeNode.Next();
					if( !ent->GetThinkFlags() )
					{
						ent->activeNode.Remove();
						c++;
					}
				}
				//puncho - P2b.2.1a: inside the prune, which runs only on a tic that deactivated
				if( entityHot.activeMaintained )
				{
					entityHot.ActiveRebuild();
				}
				//assert( numEntitiesToDeactivate == c );
				numEntitiesToDeactivate = 0;
			}
			//puncho start - P2b.0.3
			if( passTimed )
			{
				PassLap( passStats.tPrune, passMark );
			}
			//puncho end

			timer_think.Stop();
			//puncho start - ai-harness: idClip's share of the think loop
			clip.GetStatistics( clipAfter );
			aiStats.clipTranslations = ( int )( clipAfter.numTranslations - clipBefore.numTranslations );
			aiStats.clipContents = ( int )( clipAfter.numContents - clipBefore.numContents );
			aiStats.clipContacts = ( int )( clipAfter.numContacts - clipBefore.numContacts );
			aiStats.clipGathers = ( int )( clipAfter.numGathers - clipBefore.numGathers );
			aiStats.clipGatherCandidates = ( int )( clipAfter.numGatherCandidates - clipBefore.numGatherCandidates );
			aiStats.clipTrmQueries = ( int )( clipAfter.numTrmQueries - clipBefore.numTrmQueries );
			//puncho end
			timer_events.Clear();
			timer_events.Start();
			//puncho start - P2b.0.3
			if( passTimed )
			{
				passMark = Sys_GetClockTicks();
				PassCountersLap( passStats, -1, passMark );
			}
			//puncho end

			// service any pending events
			idEvent::ServiceEvents();

			// service pending fast events
			SelectTimeGroup( true );
			idEvent::ServiceFastEvents();
			SelectTimeGroup( false );

			//puncho - P2.4 (bug review 2026-10-28): announces a prefetch prediction a flag changed after the frame's first
			mapGraphDirector.RunFrame();
			//puncho start - P2b.0.3
			if( passTimed )
			{
				PassLap( passStats.tEvents, passMark );
				PassCountersLap( passStats, PASS_COUNTED_EVENTS, passMark );
			}
			//puncho end

			timer_events.Stop();

			//puncho start - P2b.2.1a: the tic-end spatial rows for their consumers, then g_entityTableVerify's compare of
			// every row and the mirror against the entities and the list (EntityPasses.cpp); outside the timed passes
			entityHot.SpatialPass( num_entities );
			if( entityHot.verifyOn )
			{
				entityHot.Verify();
			}
			//puncho end

			//puncho start - camera-relative WP-CRV: the tic's state is final; walkTics prints its pose and queues its capture
			GameVerify_EndTic();
			//puncho end

			// free the player pvs
			FreePlayerPVS();

			// do multiplayer related stuff
			if( common->IsMultiplayer() )
			{
				mpGame.Run();
			}

			// display how long it took to calculate the current game frame
			if( g_frametime.GetBool() )
			{
				Printf( "game %d: all:%.1f th:%.1f ev:%.1f %d ents \n",
						time, timer_think.Milliseconds() + timer_events.Milliseconds(),
						timer_think.Milliseconds(), timer_events.Milliseconds(), num );
			}

			//puncho start - ai-harness: the tic's record, after ServiceEvents so an order tic's path calls are in (00-PLAN.md §2.5)
			RunAIStats( num, ( int )( ( timer_think.Milliseconds() + timer_events.Milliseconds() ) * 1000.0f ) );
			//puncho end

			CommitMapTransition();
			BuildReturnValue( ret );
			//puncho start - P0: last whole tic, including the pre-think work; keep the existing phase timers
			if( concurrencyStats )
			{
				concurrencyEnd = Sys_Microseconds();
				concurrencyUsTic = ( uint32 )( concurrencyEnd - concurrencyStart );
				concurrencyStart = concurrencyEnd;
				concurrencyUsThink = ( uint32 )( timer_think.Milliseconds() * 1000.0 );
				concurrencyUsEvents = ( uint32 )( timer_events.Milliseconds() * 1000.0 );
			}
			//puncho end

			// see if a target_sessionCommand has forced a changelevel
			if( sessionCommand.Length() )
			{
				strncpy( ret.sessionCommand, sessionCommand, sizeof( ret.sessionCommand ) );
				break;
			}

			// make sure we don't loop forever when skipping a cinematic
			if( skipCinematic && ( time > cinematicMaxSkipTime ) )
			{
				Warning( "Exceeded maximum cinematic skip length.  Cinematic may be looping infinitely." );
				skipCinematic = false;
				break;
			}
		}
		while( ( inCinematic || ( time < cinematicStopTime ) ) && skipCinematic );

		// i think this loop always play all that content until we skip the cinematic,
		// when then we keep until the end of the function
	}

	if( skipCinematic )
	{
		soundSystem->SetMute( false );
		skipCinematic = false;

		// RB: replay music again because it got shut down with all other sounds :(
		gameLocal.world->Event_PlayBackgroundMusic();
	}

	// show any debug info for this frame
	RunDebugInfo();
	D_DrawDebugLines();

	if( g_recordTrace.GetBool() )
	{
		EndTraceRecording();
		g_recordTrace.SetBool( false );
	}

	//puncho start - content check: this frame's new announce slots, in one batch
	declRemapDeferred = false;
	ServerFlushDeclRemap();
	//puncho end
	//puncho - P0: the final tic also owns RunFrame's debug/network epilogue; stopped time has no tic
	if( concurrencyStats && concurrencyEnd != 0 )
	{
		concurrencyUsTic += ( uint32 )( Sys_Microseconds() - concurrencyEnd );
	}
}

//puncho start - ai-harness (plans/ai-harness/00-PLAN.md §2.5)

// the column order is the contract TOOLS/aiharness/summarize.py reads: the §2.5 list plus wallMs, the wall
// clock at the row (time is FRAME_TO_MSEC( framenum ), so it steps one tic whatever the wall clock does; a
// throttled or unfocused run only shows in wallMs)
static const char* const aiProfileCsvHeader =
	"tic,time,usTic,ents,thinks,moving,"
	"usThink,usPerceive,usScript,usMove,usMovePath,usMoveAvoid,usMovePhysics,usPath,usAnimUpdate,usAnimCtl,"
	"maxThinkUs,maxThinkEnt,"
	"pathReq,pathFail,nearestGoal,routeQueries,pathQueued,pathAgeMaxMs,areaLookups,walkPathValid,"
	"los,scriptInstr,enemyWalks,obstQueries,"
	"clipTrans,clipContents,clipContacts,clipGathers,clipCand,clipTrm,"
	"snapSeq,snapObjects,snapMinionObjects,snapMinionBytes,usSnapWrite,usSnapMinion,wallMs,"
	"usAvoidGather,usAvoidTree,usAvoidOptimal,avoidCand,avoidObst,avoidWalls,avoidTrees,avoidSkipped,avoidBlocked,avoidDropped,"
	"usAvoidWalls,avoidTruncated,"
	"avoidHeld,clipGroupSkipped,"
	"usGrid,sepPairs,sepSteered,sepCorrections,"
	"flowSteps,flowCellsBuilt,flowFieldsOpened,flowPromoted,roleFollowers,"	// ai-avoidance: appended after wallMs; WP-A2/A4 after avoidDropped; WP-A1/A3, WP-A5, WP-A6/A7 after those
	"attacksMelee,attacksMissile,attacksCharge,projectilesAlive,damageEvents,friendlyDamage,painEvents,deaths,ragdollsActive,"
	"enemyChanges,enemyLost,noEnemy,canHitTraces,attackPosSearches,coverSearches,usCombatTraces,"	// ai-combat (plans/ai-combat/00-PLAN.md §2.4): appended after roleFollowers
	"usShooterTokens,shooterCandidates,shooterHolders,shooterGrants,shooterYields,shooterExpired,shooterDenied,shooterTests,shooterSniperAsks,dormTests,dormAsleep,dormClosedOff,dormFar,dormUnseen,dormWakes,dormSleeps,dormDeferred,dormForced,dormViolations,awakeNear2k,awakeNear4k,awakeNear8k,awakeFar,dormCatchUps,aasCacheBytes,aasCacheEvictions,aasTravelSaturated,avoidDue,avoidEnrolled,avoidHits,avoidMisses,avoidUnenrolled,"	//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): appended after usCombatTraces
	// P2b.0.3 (plans/map-graph/stages/S2b-0-gates-measurements.md §6, the contract's order; stage 2's names frozen): g_passProfile.
	// The times are gross; gates/p03_summarize.py nets each by k passOverheadNs pairs: usThinkSum and usPassThinkWalk by
	// ents + nestedClockCalls, usSleeperThink and usPassPresent by 2 n, the other per-entity times by n. The per-entity
	// columns come from level-1 tics; level 2 leaves them blank and fills l2m*, cyc*, ins*, which then hold no bracket
	"usPassPVS,usPassSort,usPassThinkWalk,usPassEvents,usPassDormant,nPassDormant,usPassPVSAreas,nPassPVSAreas,usPassPresent,nPassPresent,passOverheadNs,activeEnts,spawnedEnts,"
	"usThinkSum,usWalkTG2,nTG2,usWalkShared,nShared,usSleeperThink,nSleeperThink,usPassDormantAsleep,nPassDormantAsleep,usPassDormantAwake,nPassDormantAwake,usPresentDef,nPresentDef,usPresentFar,nPresentFar,"
	"usPassPost,usPassPrune,"
	"l2mThinkWalk,cycThinkWalk,insThinkWalk,l2mEvents,cycEvents,insEvents,l2mPVS,l2mSort,"
	"nestedClockCalls,"	// the clock pairs inside the walks' thinks that the summarizer nets the gross times by
	"usPhaseSense,usPhaseDecide,usPhaseMove,usPhasePresent,phasedMonsters,phaseLateJoins,lungeTests,lungeSpared\n";	// P2b.2.6: the phase block, after P2b.0.3's columns

/*
================
idGameLocal::ClearAIStats

  The census, the ring and the per-second aggregates; not the CSV file, which outlives a map change.
================
*/
void idGameLocal::ClearAIStats()
{
	memset( &aiStats, 0, sizeof( aiStats ) );
	//puncho start - P2b.0.3: the pass record; passLevel and the calibration outlive a map change like the CSV file
	memset( &passStats, 0, sizeof( passStats ) );
	passTag = PASS_TAG_NONE;
	passTimed = false;
	//puncho end
	memset( &snapStats, 0, sizeof( snapStats ) );
	memset( &aiHudStats, 0, sizeof( aiHudStats ) );
	memset( aiThinkRing, 0, sizeof( aiThinkRing ) );
	memset( &aiSecSum, 0, sizeof( aiSecSum ) );
	aiSecTics = 0;
	aiSecMaxThink = 0;
	aiSecNextTime = 0;
}

//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md §3.4, WP-A4)
/*
================
idGameLocal::GrowMaxObstacleRadius

  An actor or moveable has its clip model: fold its flat corner radius (any yaw covered) into the largest one, the
  figure GetObstacles sizes its gather box with when ai_avoidHorizon is set. Only grows: a body that shrinks later
  (a crouch) is still inside it.
================
*/
void idGameLocal::GrowMaxObstacleRadius( const idEntity* ent )
{
	if( !ent->IsType( idActor::Type ) && !ent->IsType( idMoveable::Type ) )
	{
		return;
	}
	const idBounds& bounds = ent->GetPhysics()->GetBounds();
	const float x = Max( -bounds[0].x, bounds[1].x );
	const float y = Max( -bounds[0].y, bounds[1].y );
	const float radius = idMath::Sqrt( x * x + y * y );
	if( radius > maxObstacleRadius )
	{
		maxObstacleRadius = radius;
	}
}
//puncho end

/*
================
idGameLocal::FlushAIProfileLog

  One Write per flush (one WriteFile on Win32, fwrite elsewhere), so the rows are written once per
  second, when the buffer is full and in MapShutdown, never per tic inside RunFrame.
================
*/
void idGameLocal::FlushAIProfileLog()
{
	if( aiProfileFile != NULL && aiProfileLen > 0 )
	{
		aiProfileFile->Write( aiProfileBuf, aiProfileLen );
	}
	aiProfileLen = 0;
}

/*
================
idGameLocal::RunAIStats

  Fills the per-tic record the com_showFPS 3 window reads through GetAIStats, keeps the per-second
  aggregates, prints the aistats: line and appends the CSV row. Called once per tic from RunFrame after
  ServiceEvents, on the game thread, which also draws the window (00-PLAN.md §1.2): no copy, no lock.
================
*/
void idGameLocal::RunAIStats( int numEnts, int usTic )
{
	int		i;

	// WP-R3 owns these two: there is no path queue today, every request is served inside the caller's
	// think, so the age is 0 by construction (00-PLAN.md §2.7, D3)
	aiStats.pathQueued = 0;
	aiStats.pathAgeMaxMs = 0;

	aiHudStats.tic = aiStats;
	aiHudStats.ents = numEnts;
	aiHudStats.usTic = usTic;
	//puncho start - ai-avoidance (WP-A7): the squad table for the overlay row
	aiHudStats.squads = numAISquads;
	aiHudStats.squadsPinned = 0;
	for( int i = 0; i < numAISquads; i++ )
	{
		aiHudStats.squadsPinned += aiSquads[i].pinned ? 1 : 0;
	}
	//puncho end

	// the 128-tic peak for the HUD
	aiThinkRing[ framenum & 127 ] = aiStats.usThink;
	aiHudStats.usThinkMax128 = 0;
	for( i = 0; i < 128; i++ )
	{
		if( aiThinkRing[i] > aiHudStats.usThinkMax128 )
		{
			aiHudStats.usThinkMax128 = aiThinkRing[i];
		}
	}

	// per-second aggregates, summed as the int array the block is (Game.h)
	const int* tic = ( const int* )&aiStats;
	int* sum = ( int* )&aiSecSum;
	for( i = 0; i < ( int )( sizeof( aiTicStats_t ) / sizeof( int ) ); i++ )
	{
		sum[i] += tic[i];
	}
	aiSecTics++;
	if( aiStats.usThink > aiSecMaxThink )
	{
		aiSecMaxThink = aiStats.usThink;
	}

	// the CSV: a cvar change closes the old file and opens the new one with its header row
	if( ai_profileLog.IsModified() )
	{
		ai_profileLog.ClearModified();
		FlushAIProfileLog();
		if( aiProfileFile != NULL )
		{
			fileSystem->CloseFile( aiProfileFile );
			aiProfileFile = NULL;
		}
		const char* logName = ai_profileLog.GetString();
		if( strchr( logName, '/' ) != NULL || strchr( logName, '\\' ) != NULL || strchr( logName, ':' ) != NULL || strstr( logName, ".." ) != NULL )
		{
			Warning( "ai_profileLog: a plain file name, no path" );
		}
		else if( logName[0] != '\0' )
		{
			aiProfileFile = fileSystem->OpenFileWrite( va( "aiprofile/%s.csv", logName ), "fs_savepath" );
			if( aiProfileFile == NULL )
			{
				Warning( "ai_profileLog: couldn't open aiprofile/%s.csv", ai_profileLog.GetString() );
			}
			else
			{
				aiProfileLen = idStr::snPrintf( aiProfileBuf, sizeof( aiProfileBuf ), "%s", aiProfileCsvHeader );
			}
		}
	}
	if( aiProfileFile != NULL )
	{
		char	snap[ 128 ];
		char	pass[ 768 ];		//puncho - P2b.0.3: the PASS_CSV_COLUMNS appended columns
		char	row[ 2048 + sizeof( pass ) ];	//puncho - P0: 2048 with the appended avoidance counts; ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): 91 columns since 08; 1024 could truncate a row of wide values into a malformed line; P2b.0.3: plus the pass columns
		const aiTicStats_t& t = aiStats;
		const snapStats_t& sn = aiHudStats.snap;

		// the snapshot columns repeat the last snapshot until the next one (10 Hz against 60 Hz, snapSeq
		// tells a repeat) and are blank before the first
		if( sn.sequence > 0 )
		{
			idStr::snPrintf( snap, sizeof( snap ), "%d,%d,%d,%d,%d,%d", sn.sequence, sn.objects, sn.minionObjects, sn.minionBytes, sn.usWrite, sn.usMinion );
		}
		else
		{
			idStr::Copynz( snap, ",,,,,", sizeof( snap ) );
		}
		//puncho start - P2b.0.3: the pass columns are blank unless this tic was timed, at level 0 too: a blank reads as not
		// measured (the AI harness's reader takes it as None) where a 0 would read as a pass that cost nothing. Microseconds
		// with two decimals: a pass of a few hundred ns is common. Times are gross: each holds its own bracket and the
		// nested ones, nestedClockCalls counts the pairs the nested sites made inside the walks' thinks, and
		// gates/p03_summarize.py nets them. Level 1 fills the per-entity columns; level 2 leaves them blank (no per-entity
		// bracket runs, so its cycles and instructions hold none) and fills the counter columns, blank on a failed read
		if( passTimed )
		{
			const double usPerTick = 1000000.0 / Sys_ClockTicksPerSecond();
			const passTicStats_t& ps = passStats;
			char countedCols[ 192 ];
			if( ps.counted )
			{
				idStr::snPrintf( countedCols, sizeof( countedCols ), "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu",
								 ( unsigned long long )ps.counters[ PASS_COUNTED_WALK ][ 0 ], ( unsigned long long )ps.counters[ PASS_COUNTED_WALK ][ 1 ],
								 ( unsigned long long )ps.counters[ PASS_COUNTED_WALK ][ 2 ], ( unsigned long long )ps.counters[ PASS_COUNTED_EVENTS ][ 0 ],
								 ( unsigned long long )ps.counters[ PASS_COUNTED_EVENTS ][ 1 ], ( unsigned long long )ps.counters[ PASS_COUNTED_EVENTS ][ 2 ],
								 ( unsigned long long )ps.counters[ PASS_COUNTED_PVS ][ 0 ], ( unsigned long long )ps.counters[ PASS_COUNTED_SORT ][ 0 ] );
			}
			else
			{
				idStr::Copynz( countedCols, ",,,,,,,", sizeof( countedCols ) );
			}
			if( ps.perEntity )
			{
				idStr::snPrintf( pass, sizeof( pass ),
								 "%.2f,%.2f,%.2f,%.2f,%.2f,%d,%.2f,%d,%.2f,%d,%.1f,%d,%d,"
								 "%.2f,%.2f,%d,%.2f,%d,%.2f,%d,%.2f,%d,%.2f,%d,%.2f,%d,%.2f,%d,"
								 "%.2f,%.2f,"
								 "%s,%d",
								 ps.tPVS * usPerTick, ps.tSort * usPerTick, ps.tThinkWalk * usPerTick, ps.tEvents * usPerTick,
								 ( ps.tDormantAsleep + ps.tDormantAwake ) * usPerTick, ps.nDormantAsleep + ps.nDormantAwake,
								 ps.tPVSAreas * usPerTick, ps.nPVSAreas, ps.tPresent * usPerTick, ps.nPresent,
								 passOverheadNs, ps.numWalk + ps.nTG2, numSpawnedEntities,
								 ps.tThinkSum * usPerTick, ( ps.tTG2 - ps.tTG2Thinks ) * usPerTick, ps.nTG2, ps.tShared * usPerTick, ps.nShared,
								 ps.tSleeperThink * usPerTick, ps.nSleeperThink,
								 ps.tDormantAsleep * usPerTick, ps.nDormantAsleep, ps.tDormantAwake * usPerTick, ps.nDormantAwake,
								 ps.tPresentDef * usPerTick, ps.nPresentDef, ps.tPresentFar * usPerTick, ps.nPresentFar,
								 ps.tPost * usPerTick, ps.tPrune * usPerTick, countedCols, ps.nNestedClock );
			}
			else
			{
				// level 2: the whole passes and the counts the walks return; the per-entity columns blank
				idStr::snPrintf( pass, sizeof( pass ),
								 "%.2f,%.2f,%.2f,%.2f,,,,,,,%.1f,%d,%d,"
								 ",,%d,%.2f,%d,,,,,,,,,,,"
								 "%.2f,%.2f,"
								 "%s,",
								 ps.tPVS * usPerTick, ps.tSort * usPerTick, ps.tThinkWalk * usPerTick, ps.tEvents * usPerTick,
								 passOverheadNs, ps.numWalk + ps.nTG2, numSpawnedEntities,
								 ps.nTG2, ps.tShared * usPerTick, ps.nShared,
								 ps.tPost * usPerTick, ps.tPrune * usPerTick, countedCols );
			}
		}
		else
		{
			memset( pass, ',', PASS_CSV_COLUMNS - 1 );
			pass[ PASS_CSV_COLUMNS - 1 ] = '\0';
		}
		//puncho end
		int64 aasBytes = 0, aasEvictions = 0, aasSaturated = 0;
		for( int i = 0; i < aasList.Num(); i++ )
		{
			int bytes, evictions, saturated;
			aasList[i]->GetRoutingStats( bytes, evictions, saturated );
			aasBytes += bytes;
			aasEvictions += evictions;
			aasSaturated += saturated;
		}
		const int len = idStr::snPrintf( row, sizeof( row ),
										"%d,%d,%d,%d,%d,%d,"
										"%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
										"%d,%s,"
										"%d,%d,%d,%d,%d,%d,%d,%d,"
										"%d,%d,%d,%d,"
										"%d,%d,%d,%d,%d,%d,"
										"%s,%d,"
										"%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
										"%d,%d,"
										"%d,%d,"
										"%d,%d,%d,%d,"
										"%d,%d,%d,%d,%d,"
										"%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
										"%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%lld,%lld,%lld,%d,%d,%d,%d,%d,"	//puncho - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): the shooter tokens
										"%s,%d,%d,%d,%d,%d,%d,%d,%d\n",	//puncho - P2b.0.3: the pass columns; P2b.2.6: the phase block's
										framenum, time, usTic, numEnts, t.thinks, t.moveTics,
										t.usThink, t.usPerceive, t.usScript, t.usMove, t.usMovePath, t.usMoveAvoid, t.usMovePhysics, t.usPath, t.usAnimUpdate, t.usAnimCtl,
										aiHudStats.worst.usThink, aiHudStats.worstName,
										t.pathRequests, t.pathFailed, t.nearestGoal, t.routeQueries, t.pathQueued, t.pathAgeMaxMs, t.areaLookups, t.walkPathValid,
										t.losTraces, t.scriptInstr, t.enemyWalks, t.obstacleQueries,
										t.clipTranslations, t.clipContents, t.clipContacts, t.clipGathers, t.clipGatherCandidates, t.clipTrmQueries,
										snap, Sys_Milliseconds(),
										t.usAvoidGather, t.usAvoidTree, t.usAvoidOptimal, t.avoidCandidates, t.avoidObstacles, t.avoidWallEdges, t.avoidTrees, t.avoidSkipped, t.avoidBlocked, t.avoidActorsDropped,
										t.usAvoidWalls, t.avoidTruncated,
										t.avoidHeld, t.clipGroupSkipped,
										t.usGrid, t.sepPairs, t.sepSteered, t.sepCorrections,
										t.flowSteps, t.flowCellsBuilt, t.flowFieldsOpened, t.flowPromoted, t.roleFollowers,
										t.attacksMelee, t.attacksMissile, t.attacksCharge, t.projectilesAlive, t.damageEvents, t.friendlyDamage, t.painEvents, t.deaths, t.ragdollsActive,
										t.enemyChanges, t.enemyLost, t.noEnemy, t.canHitTraces, t.attackPosSearches, t.coverSearches, t.usCombatTraces,
										t.usShooterTokens, t.shooterCandidates, t.shooterHolders, t.shooterGrants, t.shooterYields, t.shooterExpired, t.shooterDenied, t.shooterTests, t.shooterSniperAsks, t.dormTests, t.dormAsleep, t.dormClosedOff, t.dormFar, t.dormUnseen, t.dormWakes, t.dormSleeps, t.dormDeferred, t.dormForced, t.dormViolations, t.awakeNear2k, t.awakeNear4k, t.awakeNear8k, t.awakeFar, t.dormCatchUps, ( long long )aasBytes, ( long long )aasEvictions, ( long long )aasSaturated, t.avoidDue, t.avoidEnrolled, t.avoidHits, t.avoidMisses, t.avoidUnenrolled,	//puncho - P0: appended avoidance counts; ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md)
										pass, t.usPhaseSense, t.usPhaseDecide, t.usPhaseMove, t.usPhasePresent, t.phasedMonsters, t.phaseLateJoins, t.lungeTests, t.lungeSpared );	//puncho - P2b.0.3, P2b.2.6
		if( aiProfileLen + len >= ( int )sizeof( aiProfileBuf ) )
		{
			FlushAIProfileLog();
		}
		memcpy( aiProfileBuf + aiProfileLen, row, len );
		aiProfileLen += len;
	}

	// once per second of game time, the first one a full second after the map starts: the flush, the
	// console line, the five worst idAI
	if( aiSecNextTime == 0 )
	{
		aiSecNextTime = time + 1000;
	}
	if( time < aiSecNextTime )
	{
		return;
	}
	aiSecNextTime = time + 1000;
	FlushAIProfileLog();

	if( g_aiStats.GetInteger() >= 2 && aiSecTics > 0 )
	{
		// per-tic averages over the second, the timers in ms; max is the largest tic usThink of the second
		const float perTic = 1.0f / aiSecTics;
		const float toMs = 0.001f * perTic;
		const aiTicStats_t& s = aiSecSum;
		Printf( "aistats: t %d tics %d ents %d thinks %.1f moving %.1f think %.3f ms max %.3f "
				"perceive %.3f script %.3f move %.3f (path %.3f avoid %.3f phys %.3f) pathReq %.3f anim %.3f (update %.3f ctl %.3f) "
				"| req %.1f fail %.1f nearest %.1f route %.1f area %.1f wpv %.1f los %.1f instr %.0f enemyWalk %.1f obst %.1f "
				"clip %.1f/%.1f/%.1f gathers %.1f cand %.1f trm %.1f "
				"| snap %d minions of %d, %d B, %.3f ms (minions %.3f)\n",
				time, aiSecTics, numEnts, s.thinks * perTic, s.moveTics * perTic,
				s.usThink * toMs, aiSecMaxThink * 0.001f, s.usPerceive * toMs, s.usScript * toMs,
				s.usMove * toMs, s.usMovePath * toMs, s.usMoveAvoid * toMs, s.usMovePhysics * toMs,
				s.usPath * toMs, ( s.usAnimUpdate + s.usAnimCtl ) * toMs, s.usAnimUpdate * toMs, s.usAnimCtl * toMs,
				s.pathRequests * perTic, s.pathFailed * perTic, s.nearestGoal * perTic, s.routeQueries * perTic, s.areaLookups * perTic, s.walkPathValid * perTic,
				s.losTraces * perTic, s.scriptInstr * perTic, s.enemyWalks * perTic, s.obstacleQueries * perTic,
				s.clipTranslations * perTic, s.clipContents * perTic, s.clipContacts * perTic, s.clipGathers * perTic, s.clipGatherCandidates * perTic, s.clipTrmQueries * perTic,
				aiHudStats.snap.minionObjects, aiHudStats.snap.objects, aiHudStats.snap.minionBytes, aiHudStats.snap.usWrite * 0.001f, aiHudStats.snap.usMinion * 0.001f );
		//puncho start - ai-avoidance: the avoid split, same averages
		Printf( "aistats:   avoid gather %.3f (walls %.3f) tree %.3f optimal %.3f ms | cand %.1f obst %.1f walls %.1f trees %.1f skipped %.1f blocked %.1f dropped %.1f truncated %.1f held %.1f groupSkip %.1f\n",
				s.usAvoidGather * toMs, s.usAvoidWalls * toMs, s.usAvoidTree * toMs, s.usAvoidOptimal * toMs,
				s.avoidCandidates * perTic, s.avoidObstacles * perTic, s.avoidWallEdges * perTic, s.avoidTrees * perTic, s.avoidSkipped * perTic, s.avoidBlocked * perTic, s.avoidActorsDropped * perTic,
				s.avoidTruncated * perTic, s.avoidHeld * perTic, s.clipGroupSkipped * perTic );
		Printf( "aistats:   crowd grid %.3f ms | sep pairs %.1f steered %.1f corrections %.1f | flow steps %.1f cells %.1f fields %.1f promoted %.1f followers %.1f\n",
				s.usGrid * toMs, s.sepPairs * perTic, s.sepSteered * perTic, s.sepCorrections * perTic,
				s.flowSteps * perTic, s.flowCellsBuilt * perTic, s.flowFieldsOpened * perTic, s.flowPromoted * perTic, s.roleFollowers * perTic );
		//puncho end
		//puncho start - ai-combat (plans/ai-combat/00-PLAN.md §2.4): the combat loop's events, the same per-tic averages; traces in ms
		Printf( "aistats:   combat melee %.2f missile %.2f charge %.2f proj %.1f dmg %.2f friendly %.2f pain %.2f deaths %.2f ragdolls %.1f | enemyChg %.2f lost %.2f noEnemy %.1f canHit %.1f atkPos %.2f cover %.2f | traces %.3f ms\n",
				s.attacksMelee * perTic, s.attacksMissile * perTic, s.attacksCharge * perTic, s.projectilesAlive * perTic, s.damageEvents * perTic, s.friendlyDamage * perTic,
				s.painEvents * perTic, s.deaths * perTic, s.ragdollsActive * perTic, s.enemyChanges * perTic, s.enemyLost * perTic, s.noEnemy * perTic,
				s.canHitTraces * perTic, s.attackPosSearches * perTic, s.coverSearches * perTic, s.usCombatTraces * toMs );
		//puncho end
		//puncho start - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md §3.10): the shooter tokens, the same per-tic averages; the pass in ms
		Printf( "aistats:   shooters cand %.1f held %.1f grants %.2f yields %.2f expired %.2f denied %.1f tests %.1f sniper %.1f | tokens %.3f ms\n",
				s.shooterCandidates * perTic, s.shooterHolders * perTic, s.shooterGrants * perTic, s.shooterYields * perTic, s.shooterExpired * perTic,
				s.shooterDenied * perTic, s.shooterTests * perTic, s.shooterSniperAsks * perTic, s.usShooterTokens * toMs );
		//puncho end
		//puncho start - P2b.2.6: the phase block, the same per-tic averages; the phases in ms (0 unless ai_thinkPhases ran it)
		Printf( "aistats:   phases sense %.3f decide %.3f move %.3f present %.3f ms | members %.1f lateJoins %.2f\n",
				s.usPhaseSense * toMs, s.usPhaseDecide * toMs, s.usPhaseMove * toMs, s.usPhasePresent * toMs,
				s.phasedMonsters * perTic, s.phaseLateJoins * perTic );
		//puncho end
	}

	if( g_aiStats.GetInteger() >= 3 )
	{
		// the five idAI with the largest share of their last think, kept sorted in five slots; a dormant AI
		// keeps the figure of the last tic it thought
		const idAI* worst[5] = { NULL, NULL, NULL, NULL, NULL };
		for( i = 0; i < num_entities; i++ )
		{
			if( entities[i] == NULL || !entities[i]->IsType( idAI::Type ) )
			{
				continue;
			}
			const idAI* ai = static_cast<const idAI*>( entities[i] );
			int j;
			for( j = 4; j >= 0 && ( worst[j] == NULL || worst[j]->lastThinkStats.usThink < ai->lastThinkStats.usThink ); j-- )
			{
			}
			if( j < 4 )
			{
				for( int k = 4; k > j + 1; k-- )
				{
					worst[k] = worst[k - 1];
				}
				worst[j + 1] = ai;
			}
		}
		for( i = 0; i < 5 && worst[i] != NULL; i++ )
		{
			const aiTicStats_t& w = worst[i]->lastThinkStats;
			Printf( "aistats:   %-28s %.3f ms  perceive %.3f script %.3f move %.3f (path %.3f avoid %.3f phys %.3f) anim %.3f/%.3f  req %d area %d wpv %d los %d instr %d obst %d\n",
					worst[i]->name.c_str(), w.usThink * 0.001f, w.usPerceive * 0.001f, w.usScript * 0.001f,
					w.usMove * 0.001f, w.usMovePath * 0.001f, w.usMoveAvoid * 0.001f, w.usMovePhysics * 0.001f,
					w.usAnimUpdate * 0.001f, w.usAnimCtl * 0.001f,
					w.pathRequests, w.areaLookups, w.walkPathValid, w.losTraces, w.scriptInstr, w.obstacleQueries );
		}
	}

	memset( &aiSecSum, 0, sizeof( aiSecSum ) );
	aiSecTics = 0;
	aiSecMaxThink = 0;
}

/*
================
idGameLocal::GetAIStats
================
*/
const aiHudStats_t* idGameLocal::GetAIStats() const
{
	// host only: a client runs no think loop
	if( g_aiStats.GetInteger() == 0 || common->IsClient() )
	{
		return NULL;
	}
	return &aiHudStats;
}
//puncho end

/*
====================
idGameLocal::BuildReturnValue

Fills out gameReturn_t, called on server and clients.
====================
*/
void idGameLocal::BuildReturnValue( gameReturn_t& ret )
{
	ret.sessionCommand[0] = 0;

	if( GetLocalPlayer() != NULL )
	{
		GetLocalPlayer()->GetControllerShake( ret.vibrationLow, ret.vibrationHigh );
	}
	else
	{
		// Dedicated server?
		ret.vibrationLow = 0;
		ret.vibrationHigh = 0;
	}

	// see if a target_sessionCommand has forced a changelevel
	if( sessionCommand.Length() )
	{
		//puncho - transitions (P2 review): net_refuseMapWithPeers is decided only on the main thread, in
		// idCommonLocal::ProcessGameReturn after its co-op branch; a copy here refused the plain "map" a co-op exit emits
		// with g_transitionLandmarks 0 before BeginCoopTransition could take it
		strncpy( ret.sessionCommand, sessionCommand, sizeof( ret.sessionCommand ) );
		sessionCommand.Clear();	// Fixes a double loading bug for the e3 demo.  Since we run the game thread in SMP mode, we could run this twice and re-set the ret.sessionCommand to a stale sessionCommand (since that doesn't get cleared until LoadMap is called!)
	}
}

/*
====================
idGameLocal::RunSinglelUserCmd

Runs a Think or a ClientThink for a player. Will write the client's
position and firecount to the usercmd.
====================
*/
void idGameLocal::RunSingleUserCmd( usercmd_t& cmd, idPlayer& player )
{
	player.HandleUserCmds( cmd );

	// To fix the stupid chaingun script that depends on frame counts instead of
	// milliseconds in the case of the server running at 60Hz and the client running
	// at 120Hz, we need to set the script's GAME_FPS value to the client's effective rate.
	// (I'd like to just fix the script to use milliseconds, but we don't want to change assets
	// at this point.)
	if( !player.IsLocallyControlled() )
	{
		const float usercmdMillisecondDelta = player.usercmd.clientGameMilliseconds - player.oldCmd.clientGameMilliseconds;
		const float clientEngineHz = 1000.0f / usercmdMillisecondDelta;

		// Force to 60 or 120, those are the only values allowed in multiplayer.
		const float forcedClientEngineHz = ( clientEngineHz < 90.0f ) ? 60.0f : 120.0f;
		SetScriptFPS( forcedClientEngineHz );
	}

	if( !common->IsMultiplayer() || common->IsServer() )
	{
		player.Think();

		// Keep track of the client time of the usercmd we just ran. We will send this back to clients
		// in a snapshot so they know when they can stop predicting certain things.
		usercmdLastClientMilliseconds[ player.GetEntityNumber() ] = cmd.clientGameMilliseconds;
	}
	else
	{
		player.ClientThink( netInterpolationInfo.serverGameMs, netInterpolationInfo.pct, true );
	}

	// Since the client is authoritative on its position, we have to update the usercmd
	// that will be sent over the network after the player thinks.
	cmd.pos = player.usercmd.pos;
	cmd.fireCount = player.GetClientFireCount();
	if( player.GetPhysics() )
	{
		cmd.speedSquared = player.GetPhysics()->GetLinearVelocity().LengthSqr();
	}
}

/*
====================
idGameLocal::RunAllUserCmdsForPlayer
Runs a Think or ClientThink for each usercmd, but leaves a few cmds in the buffer
so that we have something to process while we wait for more from the network.
====================
*/
void idGameLocal::RunAllUserCmdsForPlayer( idUserCmdMgr& cmdMgr, const int playerNumber )
{
//idLib::Printf( "Frame: %i = [%i-%i] ", gameLocal.framenum,
//cmdMgr.readFrame[0], cmdMgr.writeFrame[0] );	// !@#

	// Run thinks on any players that have queued up usercmds for networking.
	assert( playerNumber < MAX_PLAYERS );

	if( entities[ playerNumber ] == NULL )
	{
		return;
	}

	idPlayer& player = static_cast< idPlayer& >( *entities[ playerNumber ] );

	// Only run a single userCmd each game frame for local players, otherwise when
	// we are running < 60fps things like footstep sounds may get started right on top
	// of each other instead of spread out in time.
	if( player.IsLocallyControlled() )
	{
		if( cmdMgr.HasUserCmdForPlayer( playerNumber ) )
		{
			if( net_usercmd_timing_debug.GetBool() )
			{
				idLib::Printf( "[%d]Running local cmd for player %d, %d buffered.\n",
							   common->GetGameFrame(), playerNumber, cmdMgr.GetNumUnreadFrames( playerNumber ) );
			}
			RunSingleUserCmd( cmdMgr.GetWritableUserCmdForPlayer( playerNumber ), player );
		}
		else
		{
			RunSingleUserCmd( player.usercmd, player );
		}
		return;
	}

	// Only the server runs remote commands.
	if( common->IsClient() )
	{
		return;
	}

	// Make sure to run a command for remote players. May duplicate the previous command
	// if the server is running faster, or run an "empty" command if the buffer
	// underflows.
	if( cmdMgr.HasUserCmdForPlayer( player.GetEntityNumber() ) )
	{
		const int clientTimeOfNextCommand = cmdMgr.GetNextUserCmdClientTime( playerNumber );
		const int timeDeltaBetweenClientCommands = clientTimeOfNextCommand - lastCmdRunTimeOnClient[ playerNumber ];
		const int timeSinceServerRanLastCommand = gameLocal.time - lastCmdRunTimeOnServer[ playerNumber ];
		int clientTimeRunSoFar = 0;

		// Handle clients who may be running faster than the server. Potentiallly runs multiple
		// usercmds so that the server can catch up.
		if( timeDeltaBetweenClientCommands - timeSinceServerRanLastCommand <= 1 )
		{
			while( clientTimeRunSoFar < ( timeSinceServerRanLastCommand - 1 ) && cmdMgr.HasUserCmdForPlayer( player.GetEntityNumber() ) )
			{
				usercmd_t& currentCommand = cmdMgr.GetWritableUserCmdForPlayer( playerNumber );
				RunSingleUserCmd( currentCommand, player );
				lastCmdRunTimeOnClient[ playerNumber ] = currentCommand.clientGameMilliseconds;
				lastCmdRunTimeOnServer[ playerNumber ] = gameLocal.serverTime;
				clientTimeRunSoFar += timeDeltaBetweenClientCommands;
				if( clientTimeRunSoFar == 0 )
				{
					// Hack to avoid infinite loop
					break;
				}
				if( net_usercmd_timing_debug.GetBool() )
				{
					idLib::Printf( "[%d]Running initial cmd for player %d, %d buffered, %d so far, %d serverDelta.\n",
								   common->GetGameFrame(), playerNumber, cmdMgr.GetNumUnreadFrames( playerNumber ),
								   clientTimeRunSoFar, timeSinceServerRanLastCommand );
				}
			}
		}
		else
		{
			// If we get here, it is likely that the client is running at 60Hz but the server
			// is running at 120Hz. Duplicate the previous
			// usercmd and run it so that the server doesn't starve.
			usercmd_t lastPlayerCmd = player.usercmd;
			RunSingleUserCmd( lastPlayerCmd, player );
			if( net_usercmd_timing_debug.GetBool() )
			{
				idLib::Printf( "[%d]Running duplicated command for player %d to prevent server from starving. clientCmdTimeDelta = %d, runCmdTimeDeltaOnServer = %d.\n",
							   common->GetGameFrame(), playerNumber, timeDeltaBetweenClientCommands, timeSinceServerRanLastCommand );
			}
		}
	}
	else
	{
		// Run an "empty" cmd, ran out of buffer.
		usercmd_t emptyCmd = player.usercmd;
		emptyCmd.forwardmove = 0;
		emptyCmd.rightmove = 0;
		RunSingleUserCmd( emptyCmd, player );
		lastCmdRunTimeOnServer[ playerNumber ] = gameLocal.serverTime;
		if( net_usercmd_timing_debug.GetBool() )
		{
			idLib::Printf( "[%d]Ran out of commands for player %d.\n", common->GetGameFrame(), playerNumber );
		}
	}

	// For remote players on the server, run enough commands
	// to leave only a buffer that will hold us over for a
	// number of milliseconds equal to the net_ucmdRate + one frame.
	const int MaxExtraCommandsPerFrame = 15;
	int numPasses = 0;

	for( ; numPasses < MaxExtraCommandsPerFrame; numPasses++ )
	{
		// Run remote player extra commands
		extern idCVar net_ucmdRate;
		// Add some extra time to smooth out network inconsistencies.
		const int extraFrameMilliseconds = FRAME_TO_MSEC( common->GetGameFrame() + 2 ) - FRAME_TO_MSEC( common->GetGameFrame() );
		const int millisecondBuffer = MSEC_ALIGN_TO_FRAME( net_ucmdRate.GetInteger() + extraFrameMilliseconds );

		const bool hasNextCmd = cmdMgr.HasUserCmdForClientTimeBuffer( playerNumber, millisecondBuffer );

		if( hasNextCmd )
		{
			usercmd_t& currentCommand = cmdMgr.GetWritableUserCmdForPlayer( playerNumber );

			if( net_usercmd_timing_debug.GetBool() )
			{
				idLib::Printf( "[%d]Pass %d, running extra cmd for player %d, %d buffered\n", common->GetGameFrame(), numPasses, playerNumber, cmdMgr.GetNumUnreadFrames( playerNumber ) );
			}

			RunSingleUserCmd( currentCommand, player );
			lastCmdRunTimeOnClient[ playerNumber ] = currentCommand.clientGameMilliseconds;
			lastCmdRunTimeOnServer[ playerNumber ] = gameLocal.serverTime;
		}
		else
		{
			break;
		}
	}

	// Reset the script FPS in case it was changed to accomodate an MP client
	// running at a different framerate.
	SetScriptFPS( com_engineHz_latched );

//idLib::Printf( "\n" );//!@#
}


/*
======================================================================

  Game view drawing

======================================================================
*/

/*
====================
idGameLocal::CalcFov

Calculates the horizontal and vertical field of view based on a horizontal field of view and custom aspect ratio
====================
*/
void idGameLocal::CalcFov( float base_fov, float& fov_x, float& fov_y ) const
{
	const int width = renderSystem->GetWidth();
	const int height = renderSystem->GetHeight();
	if( width == height )
	{
		// this is the Rift, so don't mess with our aspect ratio corrections
		fov_x = base_fov;
		fov_y = base_fov;
		return;
	}

	// Calculate the fov_y based on an ideal aspect ratio
	const float ideal_ratio_x = 16.0f;
	const float ideal_ratio_y = 9.0f;
	const float tanHalfX = idMath::Tan( DEG2RAD( base_fov * 0.5f ) );
	fov_y = 2.0f * RAD2DEG( idMath::ATan( ideal_ratio_y * tanHalfX, ideal_ratio_x ) );

	// Then calculate fov_x based on the true aspect ratio
	const float ratio_x = width * renderSystem->GetPixelAspect();
	const float ratio_y = height;
	const float tanHalfY = idMath::Tan( DEG2RAD( fov_y * 0.5f ) );
	fov_x = 2.0f * RAD2DEG( idMath::ATan( ratio_x * tanHalfY, ratio_y ) );
}

/*
================
idGameLocal::Draw

makes rendering and sound system calls
================
*/
bool idGameLocal::Draw( int clientNum )
{

	if( clientNum == -1 )
	{
		return false;
	}

	if( common->IsMultiplayer() && session->GetState() == idSession::INGAME )
	{
		return mpGame.Draw( clientNum );
	}

	// chose the optimized or legacy device context code
	uiManager->SetDrawingDC();

	idPlayer* player = static_cast<idPlayer*>( entities[ clientNum ] );

	if( ( player == NULL ) || ( player->GetRenderView() == NULL ) )
	{
		return false;
	}

	// render the scene
	player->playerView.RenderPlayerView( player->hudManager );

	return true;
}

/*
================
idGameLocal::HandleGuiCommands
================
*/
bool idGameLocal::HandlePlayerGuiEvent( const sysEvent_t* ev )
{

	idPlayer* player = GetLocalPlayer();
	bool handled = false;

	if( player != NULL )
	{
		handled = player->HandleGuiEvents( ev );
	}

	if( common->IsMultiplayer() && !handled )
	{
		handled = mpGame.HandleGuiEvent( ev );
	}

	return handled;
}

/*
================
idGameLocal::GetLevelMap

  should only be used for in-game level editing
================
*/
idMapFile* idGameLocal::GetLevelMap()
{
	if( mapFile && mapFile->HasPrimitiveData() )
	{
		return mapFile;
	}
	if( !mapFileName.Length() )
	{
		return NULL;
	}

	// a map that another program has written since is not what this level runs: an edit goes on from the level as it was loaded,
	// and its save is refused ( Cmd_WriteLevelMap )
	idStr changed;
	if( mapFile != NULL && ImGuiTools::LevelChangedOnDisk( changed ) )
	{
		return mapFile;
	}

	if( mapFile )
	{
		delete mapFile;
	}

	mapFile = new( TAG_GAME ) idMapFile;
#if defined( USE_SOUND_MIXER )
	Lexer_ArmSourceRecord();	//puncho - DLE r5 (AXDLEB-4): this reparse's lexer records the file it reads
#endif
	if( !mapFile->Parse( mapFileName ) )
	{
		delete mapFile;
		mapFile = NULL;
	}
#if defined( USE_SOUND_MIXER )
	//puncho - DLE r4 (AXDLEB-4): an editor's reparse: the running world's source identity stays the gameplay parse's
	//puncho - DLE r5 (AXDLEB-4): its own record is kept for a later load that reuses this object
	ImGuiTools::dleParsedSource_t reparsed;
	reparsed.valid = Lexer_TakeSourceRecord( reparsed.path, reparsed.length, reparsed.crc ) && mapFile != NULL;
	ImGuiTools::SoundEditor::Instance().NoteLevelReparse( reparsed );
#endif

	return mapFile;
}

/*
================
idGameLocal::GetMapName
================
*/
const char* idGameLocal::GetMapName() const
{
	return mapFileName.c_str();
}

/*
================
idGameLocal::CallFrameCommand
================
*/
void idGameLocal::CallFrameCommand( idEntity* ent, const function_t* frameCommand )
{
	frameCommandThread->CallFunction( ent, frameCommand, true );
	frameCommandThread->Execute();
}

/*
================
idGameLocal::CallObjectFrameCommand
================
*/
void idGameLocal::CallObjectFrameCommand( idEntity* ent, const char* frameCommand )
{
	const function_t* func;

	func = ent->scriptObject.GetFunction( frameCommand );
	if( !func )
	{
		if( !ent->IsType( idTestModel::Type ) )
		{
			Error( "Unknown function '%s' called for frame command on entity '%s'", frameCommand, ent->name.c_str() );
		}
	}
	else
	{
		frameCommandThread->CallFunction( ent, func, true );
		frameCommandThread->Execute();
	}
}

/*
================
idGameLocal::ShowTargets
================
*/
void idGameLocal::ShowTargets()
{
	idMat3		axis = GetLocalPlayer()->viewAngles.ToMat3();
	idVec3		up = axis[ 2 ] * 5.0f;
	const idVec3& viewPos = GetLocalPlayer()->GetPhysics()->GetOrigin();
	idBounds	viewTextBounds( viewPos );
	idBounds	viewBounds( viewPos );
	idBounds	box( idVec3( -4.0f, -4.0f, -4.0f ), idVec3( 4.0f, 4.0f, 4.0f ) );
	idEntity*	ent;
	idEntity*	target;
	int			i;
	idBounds	totalBounds;

	viewTextBounds.ExpandSelf( 128.0f );
	viewBounds.ExpandSelf( 512.0f );
	for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		totalBounds = ent->GetPhysics()->GetAbsBounds();
		for( i = 0; i < ent->targets.Num(); i++ )
		{
			target = ent->targets[ i ].GetEntity();
			if( target )
			{
				totalBounds.AddBounds( target->GetPhysics()->GetAbsBounds() );
			}
		}

		if( !viewBounds.IntersectsBounds( totalBounds ) )
		{
			continue;
		}

		float dist;
		idVec3 dir = totalBounds.GetCenter() - viewPos;
		dir.NormalizeFast();
		totalBounds.RayIntersection( viewPos, dir, dist );
		float frac = ( 512.0f - dist ) / 512.0f;
		if( frac < 0.0f )
		{
			continue;
		}

		gameRenderWorld->DebugBounds( ( ent->IsHidden() ? colorLtGrey : colorOrange ) * frac, ent->GetPhysics()->GetAbsBounds() );
		if( viewTextBounds.IntersectsBounds( ent->GetPhysics()->GetAbsBounds() ) )
		{
			idVec3 center = ent->GetPhysics()->GetAbsBounds().GetCenter();
			gameRenderWorld->DrawText( ent->name.c_str(), center - up, 0.1f, colorWhite * frac, axis, 1 );
			gameRenderWorld->DrawText( ent->GetEntityDefName(), center, 0.1f, colorWhite * frac, axis, 1 );
			gameRenderWorld->DrawText( va( "#%d", ent->entityNumber ), center + up, 0.1f, colorWhite * frac, axis, 1 );
		}

		for( i = 0; i < ent->targets.Num(); i++ )
		{
			target = ent->targets[ i ].GetEntity();
			if( target )
			{
				gameRenderWorld->DebugArrow( colorYellow * frac, ent->GetPhysics()->GetAbsBounds().GetCenter(), target->GetPhysics()->GetOrigin(), 10, 0 );
				gameRenderWorld->DebugBounds( colorGreen * frac, box, target->GetPhysics()->GetOrigin() );
			}
		}
	}
}

/*
================
idGameLocal::RunDebugInfo
================
*/
void idGameLocal::RunDebugInfo()
{
	idEntity* ent;
	idPlayer* player;

	player = GetLocalPlayer();
	if( !player )
	{
		return;
	}

	const idVec3& origin = player->GetPhysics()->GetOrigin();

	worldStore.DrawDebug();

	if( g_showEntityInfo.GetBool() )
	{
		idMat3		axis = player->viewAngles.ToMat3();
		idVec3		up = axis[ 2 ] * 5.0f;
		idBounds	viewTextBounds( origin );
		idBounds	viewBounds( origin );

		viewTextBounds.ExpandSelf( 128.0f );
		viewBounds.ExpandSelf( 512.0f );
		for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
		{
			// don't draw the worldspawn
			if( ent == world )
			{
				continue;
			}

			// skip if the entity is very far away
			if( !viewBounds.IntersectsBounds( ent->GetPhysics()->GetAbsBounds() ) )
			{
				continue;
			}

			const idBounds& entBounds = ent->GetPhysics()->GetAbsBounds();
			int contents = ent->GetPhysics()->GetContents();
			if( contents & CONTENTS_BODY )
			{
				gameRenderWorld->DebugBounds( colorCyan, entBounds );
			}
			else if( contents & CONTENTS_TRIGGER )
			{
				gameRenderWorld->DebugBounds( colorOrange, entBounds );
			}
			else if( contents & CONTENTS_SOLID )
			{
				gameRenderWorld->DebugBounds( colorGreen, entBounds );
			}
			else
			{
				if( !entBounds.GetVolume() )
				{
					gameRenderWorld->DebugBounds( colorMdGrey, entBounds.Expand( 8.0f ) );
				}
				else
				{
					gameRenderWorld->DebugBounds( colorMdGrey, entBounds );
				}
			}
			if( viewTextBounds.IntersectsBounds( entBounds ) )
			{
				//if( ent->IsType( EnvironmentProbe::Type ) )
				{
					gameRenderWorld->DrawText( ent->name.c_str(), entBounds.GetCenter(), 0.1f, colorWhite, axis, 1 );
				}
				gameRenderWorld->DrawText( va( "#%d", ent->entityNumber ), entBounds.GetCenter() + up, 0.1f, colorWhite, axis, 1 );
			}
		}
	}

	// debug tool to draw bounding boxes around active entities
	if( g_showActiveEntities.GetBool() )
	{
		for( ent = activeEntities.Next(); ent != NULL; ent = ent->activeNode.Next() )
		{
			idBounds	b = ent->GetPhysics()->GetBounds();
			if( b.GetVolume() <= 0 )
			{
				b[0][0] = b[0][1] = b[0][2] = -8;
				b[1][0] = b[1][1] = b[1][2] = 8;
			}
			if( ent->fl.isDormant )
			{
				gameRenderWorld->DebugBounds( colorYellow, b, ent->GetPhysics()->GetOrigin() );
			}
			else
			{
				gameRenderWorld->DebugBounds( colorGreen, b, ent->GetPhysics()->GetOrigin() );
			}
		}
	}

	if( g_showTargets.GetBool() )
	{
		ShowTargets();
	}

	if( g_showTriggers.GetBool() )
	{
		idTrigger::DrawDebugInfo();
	}

	if( ai_showCombatNodes.GetBool() )
	{
		idCombatNode::DrawDebugInfo();
	}

	if( ai_showPaths.GetBool() )
	{
		idPathCorner::DrawDebugInfo();
	}

	if( g_editEntityMode.GetBool() )
	{
#if defined( USE_SOUND_MIXER )
		//puncho - DLE2h (R-DLE-2): the legacy mode-2 walk resolves every speaker's shader and resets light cvars,
		// so while a sound session is open it is skipped; the panel's own display stands instead
		if( !ImGuiTools::SoundEditor::Instance().IsSessionOpen() )
		{
#endif
			if( editEntities != NULL )
			{
				editEntities->DisplayEntities();
			}
#if defined( USE_SOUND_MIXER )
		}
		else
		{
			ImGuiTools::SoundEditor::Instance().DrawWorldDebug();
		}
#endif
	}

	if( g_showCollisionWorld.GetBool() )
	{
		collisionModelManager->DrawModel( 0, vec3_origin, mat3_identity, origin, 128.0f );
	}

	if( g_showCollisionModels.GetBool() )
	{
		clip.DrawClipModels( player->GetEyePosition(), g_maxShowDistance.GetFloat(), pm_thirdPerson.GetBool() ? NULL : player );
	}

	if( g_showCollisionTraces.GetBool() )
	{
		clip.PrintStatistics();
	}

	if( g_showPVS.GetInteger() )
	{
		pvs.DrawPVS( origin, ( g_showPVS.GetInteger() == 2 ) ? PVS_ALL_PORTALS_OPEN : PVS_NORMAL );
	}

	if( aas_test.GetInteger() >= 0 )
	{
		idAAS* aas = GetAAS( aas_test.GetInteger() );
		if( aas )
		{
			aas->Test( origin );
			if( ai_testPredictPath.GetBool() )
			{
				idVec3 velocity;
				predictedPath_t path;

				velocity.x = cos( DEG2RAD( player->viewAngles.yaw ) ) * 100.0f;
				velocity.y = sin( DEG2RAD( player->viewAngles.yaw ) ) * 100.0f;
				velocity.z = 0.0f;
				idAI::PredictPath( player, aas, origin, velocity, 1000, 100, SE_ENTER_OBSTACLE | SE_BLOCKED | SE_ENTER_LEDGE_AREA, path );
			}
		}
	}

	if( ai_showObstacleAvoidance.GetInteger() == 2 )
	{
		idAAS* aas = GetAAS( 0 );
		if( aas )
		{
			idVec3 seekPos;
			obstaclePath_t path;

			seekPos = player->GetPhysics()->GetOrigin() + player->viewAxis[0] * 200.0f;
			idAI::FindPathAroundObstacles( player->GetPhysics(), aas, NULL, player->GetPhysics()->GetOrigin(), seekPos, path );
		}
	}

	// collision map debug output
	collisionModelManager->DebugOutput( player->GetEyePosition() );
}

/*
==================
idGameLocal::NumAAS
==================
*/
int	idGameLocal::NumAAS() const
{
	return aasList.Num();
}

/*
==================
idGameLocal::GetAASName
==================
*/
const char* idGameLocal::GetAASName( int i ) const
{
	if( i < 0 || i >= aasNames.Num() )
	{
		return "?";
	}
	return aasNames[i].c_str();
}

/*
==================
idGameLocal::GetAAS
==================
*/
idAAS* idGameLocal::GetAAS( int num ) const
{
	if( ( num >= 0 ) && ( num < aasList.Num() ) )
	{
		if( aasList[ num ] && aasList[ num ]->GetSettings() )
		{
			return aasList[ num ];
		}
	}
	return NULL;
}

/*
==================
idGameLocal::GetAAS
==================
*/
idAAS* idGameLocal::GetAAS( const char* name ) const
{
	int i;

	for( i = 0; i < aasNames.Num(); i++ )
	{
		if( aasNames[ i ] == name )
		{
			if( !aasList[ i ]->GetSettings() )
			{
				return NULL;
			}
			else
			{
				return aasList[ i ];
			}
		}
	}
	return NULL;
}

/*
==================
idGameLocal::SetAASAreaState
==================
*/
void idGameLocal::SetAASAreaState( const idBounds& bounds, const int areaContents, bool closed )
{
	int i;

	for( i = 0; i < aasList.Num(); i++ )
	{
		aasList[ i ]->SetAreaState( bounds, areaContents, closed );
	}
}

/*
==================
idGameLocal::AddAASObstacle
==================
*/
aasHandle_t idGameLocal::AddAASObstacle( const idBounds& bounds )
{
	int i;
	aasHandle_t obstacle;
	aasHandle_t check;

	if( !aasList.Num() )
	{
		return -1;
	}

	obstacle = aasList[ 0 ]->AddObstacle( bounds );
	for( i = 1; i < aasList.Num(); i++ )
	{
		check = aasList[ i ]->AddObstacle( bounds );
		assert( check == obstacle );
	}

	return obstacle;
}

/*
==================
idGameLocal::RemoveAASObstacle
==================
*/
void idGameLocal::RemoveAASObstacle( const aasHandle_t handle )
{
	int i;

	for( i = 0; i < aasList.Num(); i++ )
	{
		aasList[ i ]->RemoveObstacle( handle );
	}
}

/*
==================
idGameLocal::RemoveAllAASObstacles
==================
*/
void idGameLocal::RemoveAllAASObstacles()
{
	int i;

	for( i = 0; i < aasList.Num(); i++ )
	{
		aasList[ i ]->RemoveAllObstacles();
	}
}

/*
==================
idGameLocal::CheatsOk
==================
*/
bool idGameLocal::CheatsOk( bool requirePlayer )
{
	extern idCVar net_allowCheats;
	if( common->IsMultiplayer() && !net_allowCheats.GetBool() )
	{
		Printf( "Not allowed in multiplayer.\n" );
		return false;
	}

	if( developer.GetBool() )
	{
		return true;
	}

	idPlayer* player = GetLocalPlayer();
	if( !requirePlayer || ( player != NULL && ( player->health > 0 ) ) )
	{
		return true;
	}

	Printf( "You must be alive to use this command.\n" );

	return false;
}

/*
===================
idGameLocal::RegisterEntity

forceSpawnId >= 0 forces the generation, as does a client's one-shot from a snapshot (K10).
===================
*/
static idCVar g_budgetDebris( "g_budgetDebris", "0", CVAR_GAME | CVAR_INTEGER, "maximum live transient debris; 0 disables" );
static idCVar g_budgetFx( "g_budgetFx", "0", CVAR_GAME | CVAR_INTEGER, "maximum live transient effects; 0 disables" );
static idCVar g_budgetItems( "g_budgetItems", "0", CVAR_GAME | CVAR_INTEGER, "refuse new optional dropped items at this cap; existing items persist" );
static idCVar g_budgetGibs( "g_budgetGibs", "0", CVAR_GAME | CVAR_INTEGER, "maximum live transient gibs; 0 disables" );
static idCVar g_entityReserve( "g_entityReserve", "0", CVAR_GAME | CVAR_INTEGER, "free entity slots reserved for essential spawns; 0 disables" );	//puncho - R0 U5: no reserve by default
static idCVar g_budgetCorpses( "g_budgetCorpses", "0", CVAR_GAME | CVAR_INTEGER, "maximum live corpses, dead monsters and settled corpses, oldest death first, persist_nocap, essential and quest_item kept (in world mode the cap is g_recordCapCorpses); 0 off; a change mid-map leaves the bodies already down as they are: the class fills from new deaths" );	//puncho - P2b.1.10c
//puncho - P2b.1.10a: listBudgets' and spawn_budget's names, indexed by entityBudget_t
static const char* const budgetNames[] = { "debris", "fx", "item", "gib", "corpse" };
compile_time_assert( sizeof( budgetNames ) / sizeof( budgetNames[0] ) == NUM_BUDGETS );

entityBudget_t idGameLocal::GetEntityBudgetClass( const idTypeInfo& type, const idDict& args ) const
{
	if( gamestate != GAMESTATE_ACTIVE )
	{
		return BUDGET_NONE;
	}
	// Actors/corpses and authored essential items cannot be evicted by a transient budget.
	if( type.IsType( idActor::Type ) || type.IsType( idProjectile::Type ) || type.IsType( idWeapon::Type ) || args.GetBool( "essential" ) || args.GetBool( "quest_item" ) )
	{
		return BUDGET_NONE;
	}
	const char* explicitBudget = args.GetString( "spawn_budget" );
	if( explicitBudget[0] != '\0' )
	{
		// the spawn classes only: idAI::Killed and idCorpse::Spawn join the corpse class, never spawn_budget (P2b.1.10c)
		for( int i = BUDGET_DEBRIS; i < BUDGET_CORPSE; i++ )
		{
			if( idStr::Icmp( explicitBudget, budgetNames[i] ) == 0 )
			{
				// Items always retain the non-evicting class, even with an erroneous def key.
				return type.IsType( idItem::Type ) || type.IsType( idMoveableItem::Type ) ? BUDGET_ITEM : ( entityBudget_t )i;
			}
		}
		return BUDGET_NONE;
	}
	if( type.IsType( idDebris::Type ) )
	{
		return BUDGET_DEBRIS;
	}
	if( type.IsType( idEntityFx::Type ) )
	{
		return BUDGET_FX;
	}
	if( ( type.IsType( idItem::Type ) || type.IsType( idMoveableItem::Type ) ) && args.GetBool( "dropped" ) )
	{
		return BUDGET_ITEM;
	}
	if( type.IsType( idAFEntity_Base::Type ) && !type.IsType( idActor::Type ) && args.GetBool( "dropped" ) )
	{
		return BUDGET_GIB;
	}
	return BUDGET_NONE;
}

//puncho - P2b.1.3: a restore's rejoin order, the join seq and then the entity number
class idSortBudgetJoin : public idSort_Quick<idEntity*, idSortBudgetJoin>
{
public:
	int Compare( idEntity* const& a, idEntity* const& b ) const
	{
		if( a->budgetJoinSeq != b->budgetJoinSeq )
		{
			return a->budgetJoinSeq < b->budgetJoinSeq ? -1 : 1;
		}
		return a->entityNumber - b->entityNumber;
	}
};

void idGameLocal::ResetEntityBudgets( bool restore )
{
	for( int i = 0; i < NUM_BUDGETS; i++ )
	{
		entityBudgetState_t& state = entityBudgets[i];
		state.list.Clear();
		state.live = state.evicted = state.refused = 0;
	}
	entityBudgets[BUDGET_DEBRIS].cap = &g_budgetDebris;
	entityBudgets[BUDGET_FX].cap = &g_budgetFx;
	entityBudgets[BUDGET_ITEM].cap = &g_budgetItems;
	entityBudgets[BUDGET_GIB].cap = &g_budgetGibs;
	entityBudgets[BUDGET_CORPSE].cap = &g_budgetCorpses;	// outside world mode (EnforceCorpseBudget)
	budgetFreeSlots[0] = ENTITYNUM_FIRST_NON_REPLICATED - MAX_CLIENTS;
	budgetFreeSlots[1] = ENTITYNUM_MAX_NORMAL - ENTITYNUM_FIRST_NON_REPLICATED;
	budgetHighWater = 0;
	budgetJoinCounter = 0;
	mapStaticSkipCount = 0;
	budgetAlarm[0] = budgetAlarm[1] = 0;
	budgetSpawnRefused = false;
	if( restore )
	{
		for( int i = MAX_CLIENTS; i < ENTITYNUM_MAX_NORMAL; i++ )
		{
			if( entities[i] != NULL )
			{
				budgetFreeSlots[i >= ENTITYNUM_FIRST_NON_REPLICATED]--;
			}
		}
		//puncho start - entity budgets (P2 review, P2b.1.3): only what a spawn classed rejoins, with the class it saved
		// (WorldIdentity), in the order it joined: by budgetJoinSeq, ties by entity number, so an entity that joined
		// after its spawn keeps its age. The type ladder would also class the map's func_fx and debris and the props a
		// load spawned, all unclassed under GAMESTATE_STARTUP, and slot order is not age. A save before RECORD_IDENTITY
		// holds no seq (RestoreLegacyWorldKeys leaves 0, which a join never stamps): its entities take their place in
		// spawnedEntities, which the save keeps in spawn order, the order they rejoined in before.
		// The corpse class (c15b) follows g_budgetCorpses at the load: off, it has no member, so a save written above 0
		// leaves its bodies unclassed; on, a save holding no member of it (written at 0) has its bodies join it, oldest
		// death first, so none escapes the cap. A save holding a member was written with the class on: a body outside
		// it then left it (evicted with its removal pending, gibbed) and stays out
		const bool corpseOn = CorpseBudgetOn();
		bool corpseMembers = false;
		idList<idEntity*, TAG_GAME> joined;
		idList<idEntity*, TAG_GAME> bodies;
		for( idEntity* ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
		{
			if( ent->budgetClass == BUDGET_CORPSE && !corpseOn )
			{
				ent->budgetClass = BUDGET_NONE;
			}
			if( ent->budgetClass != BUDGET_NONE )
			{
				if( ent->budgetJoinSeq == 0 )
				{
					ent->budgetJoinSeq = ( uint32 )joined.Num() + 1;
				}
				joined.Append( ent );
				corpseMembers |= ent->budgetClass == BUDGET_CORPSE;
			}
			else if( corpseOn && ( ent->IsType( idCorpse::Type ) || ( ent->IsType( idAI::Type ) && ent->health <= 0 && !static_cast<idAI*>( ent )->IsGibbed() ) ) )
			{
				// a corpse, or a dead monster idAI::Killed would have joined. A throttled gib (idAFEntity_Gibbable::Gib
				// inside GIB_DELAY) still reads !IsGibbed() for the 4 s until its EV_Gibbed, so a save at 0 made in that
				// window can rejoin it; bounded, not handled
				bodies.Append( ent );
			}
		}
		joined.SortWithTemplate( idSortBudgetJoin() );
		for( int i = 0; i < joined.Num(); i++ )
		{
			idEntity* ent = joined[i];
			ent->budgetNode.AddToEnd( entityBudgets[ent->budgetClass].list );
			entityBudgets[ent->budgetClass].live++;
		}
		// past every restored stamp, so a later join is younger than each of them
		budgetJoinCounter = ( joined.Num() > 0 ? joined[joined.Num() - 1]->budgetJoinSeq : 0 ) + 1;
		if( !corpseMembers )
		{
			JoinCorpseBudgetByDeath( bodies );
		}
		//puncho end
		budgetHighWater = ENTITYNUM_MAX_NORMAL - MAX_CLIENTS - budgetFreeSlots[0] - budgetFreeSlots[1];
	}
}

bool idGameLocal::PrepareBudgetSpawn( entityBudget_t budget, const idDict& args )
{
	if( budget == BUDGET_NONE )
	{
		return true;
	}
	entityBudgetState_t& state = entityBudgets[budget];
	const int cap = state.cap != NULL ? state.cap->GetInteger() : 0;
	const int range = common->IsMultiplayer() && args.GetBool( "net_skip_replication" ) ? 1 : 0;
	const int free = common->IsMultiplayer() ? budgetFreeSlots[range] : budgetFreeSlots[0] + budgetFreeSlots[1];
	const bool reserveFull = g_entityReserve.GetInteger() > 0 && free <= g_entityReserve.GetInteger();
	const bool capFull = cap > 0 && state.live >= cap;
	if( reserveFull || ( budget == BUDGET_ITEM && capFull ) )
	{
		budgetSpawnRefused = true;
		if( state.refused < INT_MAX )
		{
			state.refused++;
		}
		if( state.refused == 1 || state.refused % 1000 == 0 )
		{
			Warning( "refused optional %s spawn: %i free slots, %i live, %i refused", budgetNames[budget], free, state.live, state.refused );
		}
		return false;
	}
	if( capFull )
	{
		idEntity* oldest = state.list.Next();
		if( oldest != NULL )
		{
			oldest->budgetNode.Remove();
			oldest->budgetClass = BUDGET_NONE;	//puncho - entity budgets (P2 review, P2b.1.3): saved, so a save before EV_Remove runs does not rejoin it
			state.live--;
			if( state.evicted < INT_MAX )
			{
				state.evicted++;
			}
			oldest->PostEventMS( &EV_Remove, 0 );
		}
	}
	return true;
}

void idGameLocal::JoinEntityBudget( idEntity* ent, entityBudget_t budget )
{
	if( budget != BUDGET_NONE && ent != NULL )
	{
		ent->budgetClass = budget;
		ent->budgetJoinSeq = ++budgetJoinCounter;	//puncho - P2b.1.3: the class and the seq are saved (WorldIdentity)
		ent->budgetNode.AddToEnd( entityBudgets[budget].list );
		entityBudgets[budget].live++;
	}
}

//puncho start - P2b.1.10c
/*
================
idGameLocal::LeaveEntityBudget

Out of its class, not evicted and not counted: a delete (UnregisterEntity), a revive, a gib, the dead monster a
corpse replaces. The class is saved, so a save after this does not rejoin it.
================
*/
void idGameLocal::LeaveEntityBudget( idEntity* ent )
{
	if( ent->budgetClass != BUDGET_NONE )
	{
		entityBudgets[ent->budgetClass].live--;
		ent->budgetNode.Remove();
		ent->budgetClass = BUDGET_NONE;
	}
}

/*
================
idGameLocal::CorpseBudgetOn

The corpse class runs on the authority while g_budgetCorpses is above 0, read at each join and cap: a change takes the
deaths after it, and a load's bodies (ResetEntityBudgets). Off, nothing joins it, a load leaves it empty and nothing
saves it, and idCorpse::EnforceLiveCap keeps the world-mode live cap it had before the class (its own list, the earliest
death time first): at 0 the game is the build before it.
================
*/
bool idGameLocal::CorpseBudgetOn() const
{
	return g_budgetCorpses.GetInteger() > 0 && !common->IsClient();
}

//puncho start - c15b: a body's place in death order (JoinCorpseBudgetByDeath)
struct corpseDeath_t
{
	idEntity*	ent;
	int64		death;		// idCorpse::DeathTime; 0 for a dead monster
	int			order;		// its index in the caller's list, for ties
	bool		monster;	// a dead monster, which records no death time
};

class idSortCorpseDeath : public idSort_Quick<corpseDeath_t, idSortCorpseDeath>
{
public:
	int Compare( const corpseDeath_t& a, const corpseDeath_t& b ) const
	{
		if( a.monster != b.monster )
		{
			return a.monster ? 1 : -1;
		}
		if( a.death != b.death )
		{
			return a.death < b.death ? -1 : 1;
		}
		return a.order - b.order;
	}
};

/*
================
idGameLocal::JoinCorpseBudgetByDeath

A death joins the corpse class youngest (idAI::Killed) and the cap holds it after Damage's gib test; a gib leaves it
(idActor::Gib), a revive too (idAI::Event_SetHealth), and the corpse a world-mode settle makes takes its place
(idCorpse::Capture), so the class stays in death order through a settle and, by budgetJoinSeq, a save. Bodies that join
it later than their deaths join here, oldest death first: each corpse by its death time, then each dead monster (it
records none, and died after every corpse there is: a corpse is taken at its monster's settle), ties in list order. A
member leaves first, so a call reorders bodies already in the class: a record's corpses, which joined at their spawns in
row order, before Build gave them a death time (idWorldStore). A load of a save the class did not write calls it too
(ResetEntityBudgets). Joining evicts nothing: the cap waits for the next death or settle. Off, nothing joins.
================
*/
void idGameLocal::JoinCorpseBudgetByDeath( idList<idEntity*, TAG_GAME>& bodies )
{
	if( !CorpseBudgetOn() || bodies.Num() == 0 )
	{
		return;
	}
	idList<corpseDeath_t, TAG_GAME> order;
	order.SetNum( bodies.Num() );
	for( int i = 0; i < bodies.Num(); i++ )
	{
		corpseDeath_t& row = order[i];
		row.ent = bodies[i];
		row.monster = !row.ent->IsType( idCorpse::Type );
		row.death = row.monster ? 0 : static_cast<idCorpse*>( row.ent )->DeathTime();
		row.order = i;
		LeaveEntityBudget( row.ent );
	}
	order.SortWithTemplate( idSortCorpseDeath() );
	for( int i = 0; i < order.Num(); i++ )
	{
		JoinEntityBudget( order[i].ent, BUDGET_CORPSE );
	}
}
//puncho end

/*
================
idGameLocal::ReplaceInEntityBudget

to takes from's place and join seq in their class, and from leaves it; from alone leaves when to is not in its class.
================
*/
void idGameLocal::ReplaceInEntityBudget( idEntity* from, idEntity* to )
{
	if( from->budgetClass != BUDGET_NONE && to->budgetClass == from->budgetClass )
	{
		to->budgetNode.InsertBefore( from->budgetNode );
		to->budgetJoinSeq = from->budgetJoinSeq;
	}
	LeaveEntityBudget( from );
}

/*
================
idGameLocal::EnforceCorpseBudget

While the corpse class holds more than its cap (g_recordCapCorpses in world mode, else g_budgetCorpses; 0 none), its
oldest member that is neither keep nor spared goes; none left, the class stays over the cap. Spared are persist_nocap,
and essential and quest_item, which a spawn's class spares too (GetEntityBudgetClass): a script may still name such a
body (a boss's death sequence). Each is unlinked at once (the class is saved, so a save before its removal does not
rejoin it), and each corpse counts in the MAP row's corpse evictions. A settle (idCorpse::EnforceLiveCap, inside its
event) deletes an idCorpse as the live cap before the class did; a death (idActor::Damage after its gib test,
idAI::Event_RealKill) runs inside a call whose caller may hold other entities, so there, and for a dead monster, the
removal is EV_Remove as every budget class posts it.
================
*/
void idGameLocal::EnforceCorpseBudget( const idEntity* keep, bool deleteCorpses )
{
	entityBudgetState_t& state = entityBudgets[BUDGET_CORPSE];
	const int cap = worldStore.IsActive() ? g_recordCapCorpses.GetInteger() : ( state.cap != NULL ? state.cap->GetInteger() : 0 );
	if( cap <= 0 )
	{
		return;
	}
	idEntity* next = state.list.Next();
	while( state.live > cap && next != NULL )
	{
		idEntity* ent = next;
		next = ent->budgetNode.Next();
		// an idCorpse built from such a monster keeps persist_nocap only; Event_PersistCorpse removes the monster at the
		// settle, so a script that names it has already seen it go
		if( ent == keep || ent->spawnArgs.GetBool( "persist_nocap" ) || ent->spawnArgs.GetBool( "essential" ) || ent->spawnArgs.GetBool( "quest_item" ) )
		{
			continue;
		}
		ent->budgetNode.Remove();
		ent->budgetClass = BUDGET_NONE;
		state.live--;
		if( state.evicted < INT_MAX )
		{
			state.evicted++;
		}
		if( ent->IsType( idCorpse::Type ) )
		{
			worldStore.corpseEvicted++;
		}
		if( deleteCorpses && ent->IsType( idCorpse::Type ) )
		{
			delete ent;
		}
		else
		{
			ent->PostEventMS( &EV_Remove, 0 );
		}
	}
}
//puncho end

void idGameLocal::ListBudgets( bool order ) const
{
	Printf( "ent_used %i ent_highWater %i free_normal %i free_nonreplicated %i\n", ENTITYNUM_MAX_NORMAL - MAX_CLIENTS - budgetFreeSlots[0] - budgetFreeSlots[1], budgetHighWater, budgetFreeSlots[0], budgetFreeSlots[1] );
	for( int i = 0; i < NUM_BUDGETS; i++ )
	{
		const entityBudgetState_t& state = entityBudgets[i];
		Printf( "bud_%s_live %i bud_%s_evicted %i bud_%s_refused %i\n", budgetNames[i], state.live, budgetNames[i], state.evicted, budgetNames[i], state.refused );
	}
	//puncho start - P2b.1.3: each class oldest first, the order it evicts in, with the seq a restore rejoins it by
	if( order )
	{
		for( int i = 0; i < NUM_BUDGETS; i++ )
		{
			int position = 0;
			for( idEntity* ent = entityBudgets[i].list.Next(); ent != NULL; ent = ent->budgetNode.Next() )
			{
				Printf( "bud_%s_order %i entity=%i seq=%u name=%s\n", budgetNames[i], position++, ent->entityNumber, ent->budgetJoinSeq, ent->name.c_str() );
			}
		}
	}
	//puncho end
}

void idGameLocal::RegisterEntity( idEntity* ent, int forceSpawnId, const idDict& spawnArgsToCopy )
{
	int spawn_entnum;

	ent->fl.skipReplication = spawnArgsToCopy.GetBool( "net_skip_replication", false );
	//puncho - R6.1: a map entity in its ordinal's slot takes none of the 256 non-replicated slots the cap guards
	if( common->IsMultiplayer() && common->IsServer() && gamestate == GAMESTATE_STARTUP && ent->fl.skipReplication && netInterest.authoredSlot < 0 )
	{
		skipReplicatedStatics++;
		const int cap = net_maxSkipReplicatedStatics.GetInteger();
		if( cap > 0 && skipReplicatedStatics > cap )
		{
			Error( "map %s spawns more than %d net_skip_replication entities; the 256 non-replicated slots also hold client-predicted projectiles", GetMapName(), cap );
		}
	}


	//puncho start - R6.1: the map spawn's one-shot (SpawnMapEntities) names the slot of the entity it spawns
	const int authoredSlot = netInterest.authoredSlot;
	netInterest.authoredSlot = -1;
	if( spawnArgsToCopy.GetInt( "spawn_entnum", "0", spawn_entnum ) )
	{
		if( netInterest.ordinals )
		{
			NetInterestCheckSlot( spawn_entnum, authoredSlot );
		}
	}
	else if( authoredSlot >= 0 )
	{
		spawn_entnum = authoredSlot;
		if( entities[ spawn_entnum ] != NULL )
		{
			Error( "entity slot %d of map ordinal %d is taken by '%s'", spawn_entnum, spawn_entnum - MAX_CLIENTS + 1, entities[ spawn_entnum ]->name.c_str() );
		}
	}
	else
	//puncho end
	{
		const int freeListType = ( common->IsMultiplayer() && ent->GetSkipReplication() ) ? 1 : 0;
		const int maxEntityNum = ( common->IsMultiplayer() && !ent->GetSkipReplication() ) ? ENTITYNUM_FIRST_NON_REPLICATED : ENTITYNUM_MAX_NORMAL;
		int freeIndex = firstFreeEntityIndex[ freeListType ];

		while( entities[ freeIndex ] != NULL && freeIndex < maxEntityNum )
		{
			freeIndex++;
		}
		if( freeIndex >= maxEntityNum )
		{
			Error( "no free entities[%d]", freeListType );
		}
		spawn_entnum = freeIndex++;

		firstFreeEntityIndex[ freeListType ] = freeIndex;
	}

	//puncho start - identity (P1-A2, K9): each slot counts its own generations, so a stale idEntityPtr aliases only
	// after MAX_SPAWN_GENERATION reuses of its one slot. K10: a client takes the host's generation for the slot a
	// snapshot names; the children that entity spawns advance their own slots.
	int gen;
	if( forceSpawnId >= 0 )
	{
		gen = forceSpawnId;
	}
	else if( spawn_entnum == forcedGenEntityNum )
	{
		gen = forcedGen;
		forcedGenEntityNum = -1;
	}
	else
	{
		if( spawn_entnum == g_slotGenFastForward.GetInteger() )
		{
			slotGen[ spawn_entnum ] = MAX_SPAWN_GENERATION - 1;
			g_slotGenFastForward.SetInteger( -1 );
		}
		if( slotGen[ spawn_entnum ] >= MAX_SPAWN_GENERATION )
		{
			// past here a stale idEntityPtr into this slot can alias a new occupant; any of these says the generation
			// needs more bits
			Warning( "idGameLocal::RegisterEntity: the generation of entity slot %d wrapped past %d", spawn_entnum, MAX_SPAWN_GENERATION );
		}
		gen = slotGen[ spawn_entnum ] % MAX_SPAWN_GENERATION + 1;

		// K14a: the client's own spawns in play (fx, debris) take free slots, the replicated range included
		if( g_clientSpawnCensus.GetBool() && common->IsClient() && gamestate == GAMESTATE_ACTIVE )
		{
			const int range = ( spawn_entnum < mapSpawnCount ) ? 0 : ( spawn_entnum < ENTITYNUM_FIRST_NON_REPLICATED ) ? 1 : 2;
			clientSpawnCensus.AssureSize( idClass::GetNumTypes() * 3, 0 );
			clientSpawnCensus[ ent->GetType()->typeNum * 3 + range ]++;
		}
	}
	slotGen[ spawn_entnum ] = gen;

	if( spawn_entnum >= MAX_CLIENTS && spawn_entnum < ENTITYNUM_MAX_NORMAL )
	{
		const int range = spawn_entnum >= ENTITYNUM_FIRST_NON_REPLICATED;
		budgetFreeSlots[range]--;
		budgetHighWater = Max( budgetHighWater, ENTITYNUM_MAX_NORMAL - MAX_CLIENTS - budgetFreeSlots[0] - budgetFreeSlots[1] );
		const int capacity = range ? ENTITYNUM_MAX_NORMAL - ENTITYNUM_FIRST_NON_REPLICATED : ENTITYNUM_FIRST_NON_REPLICATED - MAX_CLIENTS;
		const int used = capacity - budgetFreeSlots[range];
		const int alarm = used * 100 >= capacity * 90 ? 2 : used * 100 >= capacity * 75 ? 1 : 0;
		if( alarm > budgetAlarm[range] )
		{
			budgetAlarm[range] = alarm;
			Warning( "entity range %i crossed %i percent: %i / %i", range, alarm == 2 ? 90 : 75, used, capacity );
		}
	}
	entities[ spawn_entnum ] = ent;
	spawnIds[ spawn_entnum ] = gen;
	//puncho end
	NetInterestSlotReset( spawn_entnum );	//puncho - R6.2: the slot's new occupant has been sent to nobody
	ent->entityNumber = spawn_entnum;
	entityHot.RegisterRow( ent );	//puncho - P2b.2.1a: the row from the constructor's members, now the entity has a number
	ent->spawnNode.AddToEnd( spawnedEntities );
	numSpawnedEntities++;	//puncho - P2b.0.3

	// Make a copy because TransferKeyValues clears the input parameter.
	idDict copiedArgs = spawnArgsToCopy;
	ent->spawnArgs.TransferKeyValues( copiedArgs );

	//puncho start - identity (P1-A2, K14): the world and ENTITYNUM_NONE never raise it, or the world alone would
	// stretch every [0, num_entities) walk to MAX_GENTITIES; nor does multiplayer's non-replicated range. Single player
	// fills list 0 up to ENTITYNUM_MAX_NORMAL, so its slots up there still count.
	if( spawn_entnum < ( common->IsMultiplayer() ? ENTITYNUM_FIRST_NON_REPLICATED : ENTITYNUM_MAX_NORMAL ) )
	{
		num_entities = Max( num_entities, spawn_entnum + 1 );
	}
	//puncho end
}

/*
===================
idGameLocal::UnregisterEntity
===================
*/
void idGameLocal::UnregisterEntity( idEntity* ent )
{
	assert( ent );

	// D32: the light editor holds a raw pointer to the selected light; outside the editEntities
	// test because editEntities can already be gone (MapClear, LocalMapRestart never recreates it)
	ImGuiTools::LightEditorEntityRemoved( ent );
#if defined( USE_SOUND_MIXER )
	//puncho - DLE2h (R-DLE-2): the sound editor's removal hook; a no-op while nothing is selected
	//puncho - DLE r2 (AXDLEB-12, -22): the generation and packed spawn id while the slot still holds this entity (the
	// base destructor no longer knows its type); a closed editor costs one bit test
	if( ( com_editors & EDITOR_SOUND ) && ent->entityNumber >= 0 && ent->entityNumber < MAX_GENTITIES && entities[ ent->entityNumber ] == ent )
	{
		ImGuiTools::SoundEditor::Instance().OnSpeakerRemoved( ImGuiTools::SoundEditor::Instance().WorldGeneration(), GetSpawnId( ent ) );
	}
#endif

	if( editEntities )
	{
		editEntities->RemoveSelectedEntity( ent );
	}

	if( !verify( ent->entityNumber < MAX_GENTITIES ) )
	{
		idLib::Error( "invalid entity number" );
		return;
	}

	if( ( ent->entityNumber != ENTITYNUM_NONE ) && ( entities[ ent->entityNumber ] == ent ) )
	{
		if( ent->entityNumber >= MAX_CLIENTS && ent->entityNumber < ENTITYNUM_MAX_NORMAL )
		{
			budgetFreeSlots[ent->entityNumber >= ENTITYNUM_FIRST_NON_REPLICATED]++;
		}
		LeaveEntityBudget( ent );
		worldStore.EntityRemoved( ent );
		NetInterestEntityRemoved( ent );	//puncho - R6.1: the host's removed bit of an authored entity
		NetInterestSlotReset( ent->entityNumber );	//puncho - R6.2
		ent->spawnNode.Remove();
		numSpawnedEntities--;	//puncho - P2b.0.3
		entities[ ent->entityNumber ] = NULL;
		spawnIds[ ent->entityNumber ] = -1;

		int freeListType = ( common->IsMultiplayer() && ent->entityNumber >= ENTITYNUM_FIRST_NON_REPLICATED ) ? 1 : 0;

		if( ent->entityNumber >= MAX_CLIENTS && ent->entityNumber < firstFreeEntityIndex[ freeListType ] )
		{
			firstFreeEntityIndex[ freeListType ] = worldStore.IsActive() && freeListType == 0 ? Max( mapSpawnCount, ent->entityNumber ) : ent->entityNumber;
			//puncho start - R6.1: a freed authored slot is never handed out again
			if( freeListType == 0 )
			{
				firstFreeEntityIndex[ 0 ] = Max( firstFreeEntityIndex[ 0 ], netInterest.mapOrdinalEnd );
			}
			//puncho end
		}
		entityHot.UnregisterRow( ent->entityNumber );	//puncho - P2b.2.1a
		ent->entityNumber = ENTITYNUM_NONE;
	}
}

/*
================
idGameLocal::SpawnEntityType
================
*/
idEntity* idGameLocal::SpawnEntityType( const idTypeInfo& classdef, const idDict* args, bool bIsClientReadSnapshot )
{
	idClass* obj;
	entityBudget_t budget = BUDGET_NONE;
	budgetSpawnRefused = false;

#if _DEBUG
	if( common->IsClient() )
	{
		assert( bIsClientReadSnapshot );
	}
#endif

	if( !classdef.IsType( idEntity::Type ) )
	{
		Error( "Attempted to spawn non-entity class '%s'", classdef.classname );
	}

	try
	{
		if( args )
		{
			spawnArgs = *args;
		}
		else
		{
			spawnArgs.Clear();
		}
		if( !bIsClientReadSnapshot && !spawnArgs.FindKey( "spawn_entnum" ) )
		{
			budget = GetEntityBudgetClass( classdef, spawnArgs );
			if( !PrepareBudgetSpawn( budget, spawnArgs ) )
			{
				spawnArgs.Clear();
				return NULL;
			}
		}
		obj = classdef.CreateInstance();
		obj->CallSpawn();
		entityHot.SyncRow( static_cast<idEntity*>( obj ) );	//puncho - P2b.2.1a: the row as Spawn left the members
		JoinEntityBudget( static_cast<idEntity*>( obj ), budget );
	}

	catch( idAllocError& )
	{
		obj = NULL;
	}
	spawnArgs.Clear();

	return static_cast<idEntity*>( obj );
}

/*
===================
idGameLocal::SpawnEntityDef

Finds the spawn function for the entity and calls it,
returning false if not found
===================
*/
bool idGameLocal::SpawnEntityDef( const idDict& args, idEntity** ent, bool setDefaults )
{
	budgetSpawnRefused = false;
	const char*	classname;
	const char*	spawn;
	idTypeInfo*	cls;
	idClass*		obj;
	idStr		error;
	const char*  name;

	if( ent )
	{
		*ent = NULL;
	}

	spawnArgs = args;

	if( spawnArgs.GetString( "name", "", &name ) )
	{
		sprintf( error, " on '%s'", name );
	}

	spawnArgs.GetString( "classname", NULL, &classname );

	const idDeclEntityDef* def = FindEntityDef( classname, false );

	if( !def )
	{
		Warning( "Unknown classname '%s'%s.", classname, error.c_str() );
		return false;
	}

	spawnArgs.SetDefaults( &def->dict );

	if( !spawnArgs.FindKey( "slowmo" ) )
	{
		bool slowmo = true;

		for( int i = 0; fastEntityList[i]; i++ )
		{
			if( !idStr::Cmp( classname, fastEntityList[i] ) )
			{
				slowmo = false;
				break;
			}
		}

		if( !slowmo )
		{
			spawnArgs.SetBool( "slowmo", slowmo );
		}
	}

	// check if we should spawn a class object
	spawnArgs.GetString( "spawnclass", NULL, &spawn );
	if( spawn )
	{

		cls = idClass::GetClass( spawn );
		if( !cls )
		{
			Warning( "Could not spawn '%s'.  Class '%s' not found%s.", classname, spawn, error.c_str() );
			return false;
		}

		const entityBudget_t budget = spawnArgs.FindKey( "spawn_entnum" ) ? BUDGET_NONE : GetEntityBudgetClass( *cls, spawnArgs );
		if( !PrepareBudgetSpawn( budget, spawnArgs ) )
		{
			spawnArgs.Clear();
			return false;
		}

		obj = cls->CreateInstance();
		if( !obj )
		{
			Warning( "Could not spawn '%s'. Instance could not be created%s.", classname, error.c_str() );
			return false;
		}

		obj->CallSpawn();

		if( obj->IsType( idEntity::Type ) )
		{
			entityHot.SyncRow( static_cast<idEntity*>( obj ) );	//puncho - P2b.2.1a: the row as Spawn left the members
			JoinEntityBudget( static_cast<idEntity*>( obj ), budget );
			GrowMaxObstacleRadius( static_cast<idEntity*>( obj ) );	//puncho - ai-avoidance (WP-A4)
		}

		if( ent && obj->IsType( idEntity::Type ) )
		{
			*ent = static_cast<idEntity*>( obj );
		}

		return true;
	}

	// check if we should call a script function to spawn
	spawnArgs.GetString( "spawnfunc", NULL, &spawn );
	if( spawn )
	{
		const function_t* func = program.FindFunction( spawn );
		if( !func )
		{
			Warning( "Could not spawn '%s'.  Script function '%s' not found%s.", classname, spawn, error.c_str() );
			return false;
		}
		idThread* thread = new idThread( func );
		thread->DelayedStart( 0 );
		return true;
	}

	Warning( "%s doesn't include a spawnfunc or spawnclass%s.", classname, error.c_str() );
	return false;
}

/*
================
idGameLocal::FindEntityDef
================
*/
const idDeclEntityDef* idGameLocal::FindEntityDef( const char* name, bool makeDefault ) const
{
	const idDecl* decl = NULL;
	if( common->IsMultiplayer() )
	{
		decl = declManager->FindType( DECL_ENTITYDEF, va( "%s_mp", name ), false );
	}
	if( !decl )
	{
		decl = declManager->FindType( DECL_ENTITYDEF, name, makeDefault );
	}
	return static_cast<const idDeclEntityDef*>( decl );
}

/*
================
idGameLocal::FindEntityDefDict
================
*/
const idDict* idGameLocal::FindEntityDefDict( const char* name, bool makeDefault ) const
{
	const idDeclEntityDef* decl = FindEntityDef( name, makeDefault );
	return decl ? &decl->dict : NULL;
}

/*
================
idGameLocal::InhibitEntitySpawn
================
*/
bool idGameLocal::InhibitEntitySpawn( idDict& spawnArgs )
{
	if( mapGraphDirector.InhibitSpawn( spawnArgs, mapFile != NULL ? &mapLandmarks : NULL ) )	//puncho - P2b.1.10f: the map's variant table
	{
		return true;
	}
	bool result = false;

	if( common->IsMultiplayer() )
	{
		spawnArgs.GetBool( "not_multiplayer", "0", result );
	}
	else if( g_skill.GetInteger() == 0 )
	{
		spawnArgs.GetBool( "not_easy", "0", result );
	}
	else if( g_skill.GetInteger() == 1 )
	{
		spawnArgs.GetBool( "not_medium", "0", result );
	}
	else
	{
		spawnArgs.GetBool( "not_hard", "0", result );
		if( !result && g_skill.GetInteger() == 3 )
		{
			spawnArgs.GetBool( "not_nightmare", "0", result );
		}
	}

	//puncho - identity (P1-A2, K15): multiplayer sets g_skill 1 before the map loads, but a console change before a
	// restart would make the peers' map indices differ
	if( !common->IsMultiplayer() && g_skill.GetInteger() == 3 )
	{
		const char* name = spawnArgs.GetString( "classname" );
		// _D3XP :: remove moveable medkit packs also
		if( idStr::Icmp( name, "item_medkit" ) == 0 || idStr::Icmp( name, "item_medkit_small" ) == 0 ||
				idStr::Icmp( name, "moveable_item_medkit" ) == 0 || idStr::Icmp( name, "moveable_item_medkit_small" ) == 0 )
		{

			result = true;
		}
	}

	if( common->IsMultiplayer() )
	{
		const char* name = spawnArgs.GetString( "classname" );
		if( idStr::Icmp( name, "weapon_bfg" ) == 0 || idStr::Icmp( name, "weapon_soulcube" ) == 0 )
		{
			result = true;
		}
	}

	// RB: TrenchBroom interop skip func_group helper entities
	{
		const char* name = spawnArgs.GetString( "classname" );
		const char* groupType = spawnArgs.GetString( "_tb_type" );

		if( idStr::Icmp( name, "func_group" ) == 0 && ( idStr::Icmp( groupType, "_tb_group" ) == 0 || idStr::Icmp( groupType, "_tb_layer" ) == 0 ) )
		{
			result = true;
		}
	}

	// map-only helpers never spawn (idDeclEntityDef::IsMapOnlyClass); last, so an inhibited entity's def is not parsed for nothing
	if( !result && idDeclEntityDef::IsMapOnlyClass( spawnArgs.GetString( "classname" ) ) )
	{
		result = true;
	}

	return result;
}

/*
==============
idGameLocal::GameState

Used to allow entities to know if they're being spawned during the initial spawn.
==============
*/
gameState_t	idGameLocal::GameState() const
{
	return gamestate;
}

/*
==============
idGameLocal::SpawnMapEntities

Parses textual entity definitions out of an entstring and spawns gentities.
==============
*/
static idCVar g_spawnSkipStatics( "g_spawnSkipStatics", "-1", CVAR_GAME | CVAR_INTEGER, "SP static skip override: -1 map key, 0 off, 1 on" );

struct mapStaticReference_t
{
	const idKeyValue* value;
	int entity;
};

static void BuildMapStaticReferences( const idMapFile* map, idHashIndex& hash, idList<mapStaticReference_t, TAG_GAME>& refs )
{
	int count = 0;
	for( int e = 0; e < map->GetNumEntities(); e++ )
	{
		count += map->GetEntity( e )->epairs.GetNumKeyVals();
	}
	refs.SetNum( count );
	hash.Clear( 1024, count );
	int index = 0;
	for( int e = 0; e < map->GetNumEntities(); e++ )
	{
		const idDict& args = map->GetEntity( e )->epairs;
		for( int k = 0; k < args.GetNumKeyVals(); k++ )
		{
			refs[index].value = args.GetKeyVal( k );
			refs[index].entity = e;
			hash.Add( hash.GenerateKey( refs[index].value->GetValue(), false ), index );
			index++;
		}
	}
}

static bool MapStaticCanSkip( const idMapFile* map, int entity, const idHashIndex& hash, const idList<mapStaticReference_t, TAG_GAME>& refs, idStr& reason )
{
	const idDict& args = map->GetEntity( entity )->epairs;
	const char* classname = args.GetString( "classname" );
	if( idStr::Icmp( classname, "func_static" ) != 0 && idStr::Icmp( classname, "misc_model" ) != 0 )
	{
		reason = "not static";
		return false;
	}
	static const char* keys[] = { "classname", "name", "origin", "angle", "angles", "rotation", "model", "inline", "solid", "noclipmodel", "modelscale", "modelscale_vec" };
	for( int k = 0; k < args.GetNumKeyVals(); k++ )
	{
		const idStr& key = args.GetKeyVal( k )->GetKey();
		bool allowed = key.Icmpn( "_tb_", 4 ) == 0;
		for( int i = 0; i < sizeof( keys ) / sizeof( keys[0] ); i++ )
		{
			allowed |= key.Icmp( keys[i] ) == 0;
		}
		if( !allowed )
		{
			reason.Format( "key %s", key.c_str() );
			return false;
		}
	}
	const idStr name = args.GetString( "name" );
	const idStr model = args.GetString( "model" );
	if( model.IsEmpty() || model.Icmp( name ) == 0 )
	{
		reason = "brush static (retained)";
		return false;
	}
	//puncho - P2b.1.10b: only what dmap drew into the world; the rule dmap inlines by
	const char* inlineReason;
	if( !MapInlineEligible( map->GetEntity( 0 )->epairs, args, inlineReason ) )
	{
		reason = inlineReason;
		return false;
	}
	const idDict* def = gameLocal.FindEntityDefDict( classname, false );
	if( args.GetBool( "solid", def ? def->GetString( "solid", "1" ) : "1" ) &&
		!args.GetBool( "noclipmodel", def ? def->GetString( "noclipmodel", "0" ) : "0" ) )
	{
		reason = "solid";
		return false;
	}
	if( !name.IsEmpty() )
	{
		for( int r = hash.First( hash.GenerateKey( name, false ) ); r != -1; r = hash.Next( r ) )
		{
			if( refs[r].entity != entity && refs[r].value->GetValue().Icmp( name ) == 0 )
			{
				reason.Format( "referenced by map entity %i", refs[r].entity );
				return false;
			}
		}
		const int prefix = idStr::Length( classname );
		const char* suffix = name.c_str() + Min( prefix, name.Length() );
		if( *suffix == '_' )
		{
			suffix++;
		}
		bool generated = name.Icmpn( classname, prefix ) == 0 && *suffix != '\0';
		for( ; *suffix != '\0'; suffix++ )
		{
			generated &= *suffix >= '0' && *suffix <= '9';
		}
		if( !generated )
		{
			reason = "named";
			return false;
		}
	}
	reason = "eligible";
	return true;
}

void idGameLocal::ListMapStatics() const
{
	if( mapFile == NULL )
	{
		Printf( "listMapStatics: no map loaded\n" );
		return;
	}
	idHashIndex references;
	idList<mapStaticReference_t, TAG_GAME> refs;
	BuildMapStaticReferences( mapFile, references, refs );
	int eligible = 0;
	int inlined = 0;	//puncho - P2b.1.10b: MapInlineEligible's count, dmap's "static models merged" for the same map
	idStr scriptPath = mapFileName;
	scriptPath.SetFileExtension( "script" );
	void* scriptData = NULL;
	fileSystem->ReadFile( scriptPath, &scriptData );
	const idStr scriptText = scriptData != NULL ? ( const char* )scriptData : "";
	if( scriptData != NULL )
	{
		fileSystem->FreeFile( scriptData );
	}
	for( int e = 1; e < mapFile->GetNumEntities(); e++ )
	{
		const idDict& args = mapFile->GetEntity( e )->epairs;
		const char* classname = args.GetString( "classname" );
		if( idStr::Icmp( classname, "func_static" ) != 0 && idStr::Icmp( classname, "misc_model" ) != 0 )
		{
			continue;
		}
		idStr reason;
		const bool canSkip = MapStaticCanSkip( mapFile, e, references, refs, reason );
		eligible += canSkip;
		const char* inlineReason;
		inlined += MapInlineEligible( mapFile->GetEntity( 0 )->epairs, args, inlineReason );
		idEntity* live = FindEntity( args.GetString( "name" ) );
		Printf( "map static %i %s entity %i: %s\n", e, args.GetString( "name" ), live ? live->entityNumber : -1, reason.c_str() );
		const idStr name = args.GetString( "name" );
		if( !name.IsEmpty() && canSkip )
		{
			idStr quoted = "\"";
			quoted += name;
			quoted += "\"";
			idStr reference = "$";
			reference += name;
			if( scriptText.Find( quoted ) >= 0 || scriptText.Find( reference ) >= 0 )
			{
				Warning( "map static %s referenced by script; this diagnostic does not change the spawn decision", name.c_str() );
			}
		}
		if( reason == "brush static (retained)" )
		{
			bool referenced = false;
			for( int r = references.First( references.GenerateKey( name, false ) ); r != -1; r = references.Next( r ) )
			{
				referenced |= refs[r].entity != e && refs[r].value->GetValue().Icmp( name ) == 0;
			}
			if( !referenced )
			{
				Printf( "map static %i could be func_group (check script references before authoring change)\n", e );
			}
		}
	}
	Printf( "map statics: %i inlined by dmap\n", inlined );
	Printf( "map statics: %i eligible for collision-free inline skip\n", eligible );
}

void idGameLocal::SpawnMapEntities()
{
	worldStore.BeginSpawn();
	int			i;
	int			num;
	int			inhibit;
	idMapEntity*	mapEnt;
	int			numEntities;
	idDict		args;

	Printf( "Spawning entities\n" );

	if( mapFile == NULL )
	{
		Printf( "No mapfile present\n" );
		return;
	}

	numEntities = mapFile->GetNumEntities();
	if( numEntities == 0 )
	{
		Error( "...no entities" );
	}
	NetInterestBeginMapSpawn( numEntities );	//puncho - R6.1: before the world, whose children start above the map's slots

	// the worldspawn is a special that performs any global setup
	// needed by a level
	mapEnt = mapFile->GetEntity( 0 );
	args = mapEnt->epairs;
	args.SetInt( "spawn_entnum", ENTITYNUM_WORLD );
	if( !SpawnEntityDef( args ) || !entities[ ENTITYNUM_WORLD ] || !entities[ ENTITYNUM_WORLD ]->IsType( idWorldspawn::Type ) )
	{
		Error( "Problem spawning world entity" );
	}

	num = 1;
	inhibit = 0;
	const unsigned int graphInhibited = idMapGraphDirector::inhibited;	//puncho - P2b.1.10f: the map graph's share, printed below
	int skippedStatics = 0;
	bool skipStatics = mapFile->GetEntity( 0 )->epairs.GetBool( "spawnSkipStatics" );
	if( !common->IsMultiplayer() && g_spawnSkipStatics.GetInteger() >= 0 )
	{
		skipStatics = g_spawnSkipStatics.GetInteger() != 0;
	}
	idHashIndex references;
	idList<mapStaticReference_t, TAG_GAME> refs;
	if( skipStatics )
	{
		BuildMapStaticReferences( mapFile, references, refs );
		Printf( "map static reference scan %" PRIuSIZE " bytes\n", references.Allocated() + refs.Allocated() );
	}

	for( i = 1 ; i < numEntities ; i++ )
	{
		common->UpdateLevelLoadPacifier();

		mapEnt = mapFile->GetEntity( i );
		args = mapEnt->epairs;

		//puncho start - ai-avoidance (WP-A7): the ai_squad marker is map data ReadAISquads took, not an entity
		if( idStr::Icmp( args.GetString( "classname" ), "ai_squad" ) == 0 )
		{
			inhibit++;
			continue;
		}
		//puncho end

		idStr skipReason;
		if( skipStatics && MapStaticCanSkip( mapFile, i, references, refs, skipReason ) )
		{
			inhibit++;
			skippedStatics++;
			continue;
		}

		if( !InhibitEntitySpawn( args ) )
		{
			// precache any media specified in the map entity
			CacheDictionaryMedia( &args );

			// Admer: brush origin offsets:
			args.SetVector( BRUSH_ORIGIN_KEY, mapEnt->originOffset );

			//puncho start - R6.1: with the ordinal slots on, the map entity takes its ordinal's slot. A one-shot for
			// the entity's own registration, not a spawn_entnum key, which would take it out of the entity budgets;
			// whatever the entity spawns beside itself registers after it and takes a slot above the map's
			const int ordinalSlot = MAX_CLIENTS + i - 1;
			if( netInterest.ordinals )
			{
				netInterest.authoredSlot = ordinalSlot;
			}
			//puncho end
			idEntity* spawned = NULL;
			SpawnEntityDef( args, &spawned );
			//puncho start - R6.1: a refused or failed spawn never registered: the slot stays empty
			netInterest.authoredSlot = -1;
			if( netInterest.ordinals && entities[ ordinalSlot ] != NULL )
			{
				netInterest.authoredGen[ ordinalSlot ] = ( unsigned short )spawnIds[ ordinalSlot ];
			}
			//puncho end
			worldStore.TrackSpawn( i, spawned );
			num++;
		}
		else
		{
			inhibit++;
		}
	}

	mapStaticSkipCount = skippedStatics;
	if( skipStatics )
	{
		Printf( "...%i entities spawned, %i inhibited (%u by the map graph, %i statics skipped)\n\n", num, inhibit, idMapGraphDirector::inhibited - graphInhibited, skippedStatics );
	}
	else
	{
		Printf( "...%i entities spawned, %i inhibited (%u by the map graph)\n\n", num, inhibit, idMapGraphDirector::inhibited - graphInhibited );
	}

	//puncho start - P1-m3: the use_aas advice, game policy over the map merge's records. LoadMap has loaded the AAS
	// files; a monster needs the one of its size, and the AAS compiler builds only the sizes the map uses, so a patch
	// that brings in a monster of another size leaves it standing still until the map gets runAAS. Once per entity
	const idList<mapPatchEntity_t>& patched = mapFile->GetPatchEntities();
	idList<int> advised;
	for( i = 0; i < patched.Num(); i++ )
	{
		const mapPatchEntity_t& record = patched[i];
		if( record.entity < 0 || record.entity >= numEntities || advised.FindIndex( record.entity ) >= 0 )
		{
			continue;
		}
		const idDict& epairs = mapFile->GetEntity( record.entity )->epairs;
		const char* useAAS = epairs.GetString( "use_aas" );
		if( useAAS[0] == '\0' )
		{
			const idDict* def = FindEntityDefDict( epairs.GetString( "classname" ), false );
			useAAS = ( def != NULL ) ? def->GetString( "use_aas" ) : "";
		}
		if( useAAS[0] != '\0' && GetAAS( useAAS ) == NULL )
		{
			advised.Append( record.entity );
			Warning( "%s %s:%d: '%s' (%s) uses %s, which %s has no AAS file for: run runAAS on the map", ( record.layer >= 0 ) ? fileSystem->GetLayerName( record.layer ) : "os path",
					 record.file.c_str(), record.line, epairs.GetString( "name" ), epairs.GetString( "classname" ), useAAS, mapFileName.c_str() );
		}
	}
	//puncho end
}

/*
================
idGameLocal::AddEntityToHash
================
*/
void idGameLocal::AddEntityToHash( const char* name, idEntity* ent )
{
	if( FindEntity( name ) )
	{
		Error( "Multiple entities named '%s'", name );
	}
	entityHash.Add( entityHash.GenerateKey( name, true ), ent->entityNumber );
}

/*
================
idGameLocal::RemoveEntityFromHash
================
*/
bool idGameLocal::RemoveEntityFromHash( const char* name, idEntity* ent )
{
	int hash, i;

	hash = entityHash.GenerateKey( name, true );
	for( i = entityHash.First( hash ); i != -1; i = entityHash.Next( i ) )
	{
		if( entities[i] && entities[i] == ent && entities[i]->name.Icmp( name ) == 0 )
		{
			entityHash.Remove( hash, i );
			return true;
		}
	}
	return false;
}

/*
================
idGameLocal::GetTargets
================
*/
int idGameLocal::GetTargets( const idDict& args, idList< idEntityPtr<idEntity> >& list, const char* ref ) const
{
	int i, num, refLength;
	const idKeyValue* arg;
	idEntity* ent;

	list.Clear();

	refLength = strlen( ref );
	num = args.GetNumKeyVals();
	for( i = 0; i < num; i++ )
	{

		arg = args.GetKeyVal( i );
		if( arg->GetKey().Icmpn( ref, refLength ) == 0 )
		{

			ent = FindEntity( arg->GetValue() );
			if( ent )
			{
				idEntityPtr<idEntity>& entityPtr = list.Alloc();
				entityPtr = ent;
			}
		}
	}

	return list.Num();
}

/*
=============
idGameLocal::GetTraceEntity

returns the master entity of a trace.  for example, if the trace entity is the player's head, it will return the player.
=============
*/
idEntity* idGameLocal::GetTraceEntity( const trace_t& trace ) const
{
	idEntity* master;

	if( !entities[ trace.c.entityNum ] )
	{
		return NULL;
	}
	master = entities[ trace.c.entityNum ]->GetBindMaster();
	if( master )
	{
		return master;
	}
	return entities[ trace.c.entityNum ];
}

/*
=============
idGameLocal::ArgCompletion_EntityName

Argument completion for entity names
=============
*/
void idGameLocal::ArgCompletion_EntityName( const idCmdArgs& args, void( *callback )( const char* s ) )
{
	int i;

	for( i = 0; i < gameLocal.num_entities; i++ )
	{
		if( gameLocal.entities[ i ] )
		{
			callback( va( "%s %s", args.Argv( 0 ), gameLocal.entities[ i ]->name.c_str() ) );
		}
	}
}

/*
=============
idGameLocal::FindEntity

Returns the entity whose name matches the specified string.
=============
*/
idEntity* idGameLocal::FindEntity( const char* name ) const
{
	int hash, i;

	hash = entityHash.GenerateKey( name, true );
	for( i = entityHash.First( hash ); i != -1; i = entityHash.Next( i ) )
	{
		if( entities[i] && entities[i]->name.Icmp( name ) == 0 )
		{
			return entities[i];
		}
	}

	return NULL;
}

/*
=============
idGameLocal::FindEntityUsingDef

Searches all active entities for the next one using the specified entityDef.

Searches beginning at the entity after from, or the beginning if NULL
NULL will be returned if the end of the list is reached.
=============
*/
idEntity* idGameLocal::FindEntityUsingDef( idEntity* from, const char* match ) const
{
	idEntity*	ent;

	if( !from )
	{
		ent = spawnedEntities.Next();
	}
	else
	{
		ent = from->spawnNode.Next();
	}

	for( ; ent != NULL; ent = ent->spawnNode.Next() )
	{
		assert( ent );
		if( idStr::Icmp( ent->GetEntityDefName(), match ) == 0 )
		{
			return ent;
		}
	}

	return NULL;
}

/*
=============
idGameLocal::FindTraceEntity

Searches all active entities for the closest ( to start ) match that intersects
the line start,end
=============
*/
idEntity* idGameLocal::FindTraceEntity( idVec3 start, idVec3 end, const idTypeInfo& c, const idEntity* skip ) const
{
	idEntity* ent;
	idEntity* bestEnt;
	float scale;
	float bestScale;
	idBounds b;

	bestEnt = NULL;
	bestScale = 1.0f;
	for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		// RB: use edit origin for lights
		if( ent->IsType( idLight::Type ) && ent->IsType( c ) && ent != skip )
		{
			b[0] = b[1] = ent->GetEditOrigin();
			b = b.Expand( 16 );
			if( b.RayIntersection( start, end - start, scale ) )
			{
				if( scale >= 0.0f && scale < bestScale )
				{
					bestEnt = ent;
					bestScale = scale;
				}
			}
		}
		else if( ent->IsType( c ) && ent != skip )
		{
			b = ent->GetPhysics()->GetAbsBounds().Expand( 16 );
			if( b.RayIntersection( start, end - start, scale ) )
			{
				if( scale >= 0.0f && scale < bestScale )
				{
					bestEnt = ent;
					bestScale = scale;
				}
			}
		}
	}

	return bestEnt;
}

/*
================
idGameLocal::EntitiesWithinRadius
================
*/
int idGameLocal::EntitiesWithinRadius( const idVec3 org, float radius, idEntity** entityList, int maxCount ) const
{
	idEntity* ent;
	idBounds bo( org );
	int entCount = 0;

	bo.ExpandSelf( radius );
	for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( ent->GetPhysics()->GetAbsBounds().IntersectsBounds( bo ) )
		{
			entityList[entCount++] = ent;
		}
	}

	return entCount;
}

/*
=================
idGameLocal::KillBox

Kills all entities that would touch the proposed new positioning of ent. The ent itself will not being killed.
Checks if player entities are in the teleporter, and marks them to die at teleport exit instead of immediately.
If catch_teleport, this only marks teleport players for death on exit
=================
*/
void idGameLocal::KillBox( idEntity* ent, bool catch_teleport )
{
	int			i;
	int			num;
	idEntity* 	hit;
	idClipModel* cm;
	idPhysics*	phys;

	phys = ent->GetPhysics();
	if( !phys->GetNumClipModels() )
	{
		return;
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idGameLocal::KillBox" );
	idClipModel** clipModels = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	num = clip.ClipModelsTouchingBounds( phys->GetAbsBounds(), phys->GetClipMask(), clipModels, MAX_GENTITIES );
	scratch.Trim( clipModels, num );
	//puncho end
	for( i = 0; i < num; i++ )
	{
		cm = clipModels[ i ];

		// don't check render entities
		if( cm->IsRenderModel() )
		{
			continue;
		}

		hit = cm->GetEntity();
		if( ( hit == ent ) || !hit->fl.takedamage )
		{
			continue;
		}

		if( !phys->ClipContents( cm ) )
		{
			continue;
		}

		// nail it
		idPlayer* otherPlayer = NULL;
		if( hit->IsType( idPlayer::Type ) )
		{
			otherPlayer = static_cast< idPlayer* >( hit );
		}
		if( otherPlayer != NULL )
		{
			if( otherPlayer->IsInTeleport() )
			{
				otherPlayer->TeleportDeath( ent->entityNumber );
			}
			else if( !catch_teleport )
			{
				hit->Damage( ent, ent, vec3_origin, "damage_telefrag", 1.0f, INVALID_JOINT );
			}
		}
		else if( !catch_teleport && idEntity::MayDamageHere( hit ) )	//puncho - MP-C7 (P0-M2): a client's teleport (EVENT_EXIT_TELEPORTER) runs this too
		{
			hit->Damage( ent, ent, vec3_origin, "damage_telefrag", 1.0f, INVALID_JOINT );
		}
	}
}

/*
================
idGameLocal::RequirementMet
================
*/
bool idGameLocal::RequirementMet( idEntity* activator, const idStr& requires, int removeItem )
{
	if( requires.Length() )
	{
		if( activator->IsType( idPlayer::Type ) )
		{
			idPlayer* player = static_cast<idPlayer*>( activator );
			idDict* item = player->FindInventoryItem( requires );
			if( item )
			{
				if( removeItem )
				{
					player->RemoveInventoryItem( item );
				}
				return true;
			}
			else
			{
				return false;
			}
		}
	}

	return true;
}

/*
============
idGameLocal::AlertAI
============
*/
void idGameLocal::AlertAI( idEntity* ent )
{
	if( ent && ent->IsType( idActor::Type ) )
	{
		// alert them for the next frame
		lastAIAlertTime = framenum + 1;
		lastAIAlertEntity = static_cast<idActor*>( ent );
	}
}

/*
============
idGameLocal::GetAlertEntity
============
*/
idActor* idGameLocal::GetAlertEntity()
{
	if( lastAIAlertTime >= framenum )
	{
		return lastAIAlertEntity.GetEntity();
	}

	return NULL;
}

/*
============
idGameLocal::RadiusDamage
============
*/
void idGameLocal::RadiusDamage( const idVec3& origin, idEntity* inflictor, idEntity* attacker, idEntity* ignoreDamage, idEntity* ignorePush, const char* damageDefName, float dmgPower )
{
	float		dist, damageScale, attackerDamageScale, attackerPushScale;
	idEntity* 	ent;
	int			numListedEntities;
	idBounds	bounds;
	idVec3 		v, damagePoint, dir;
	int			i, e, damage, radius, push;

	const idDict* damageDef = FindEntityDefDict( damageDefName, false );
	if( !damageDef )
	{
		Warning( "Unknown damageDef '%s'", damageDefName );
		return;
	}

	damageDef->GetInt( "damage", "20", damage );
	damageDef->GetInt( "radius", "50", radius );
	damageDef->GetInt( "push", va( "%d", damage * 100 ), push );
	damageDef->GetFloat( "attackerDamageScale", "0.5", attackerDamageScale );
	damageDef->GetFloat( "attackerPushScale", "0", attackerPushScale );

	if( radius < 1 )
	{
		radius = 1;
	}
	if( gameRenderWorld != NULL && damage > 0 )
	{
		const float r = ( float )radius;
		gameRenderWorld->AddFieldEvent( FIELD_EVENT_BLAST, origin, Max( r * 0.75f, 32.0f ), idMath::ClampFloat( 2.0f, 32.0f, r * 0.1f ) );
	}

	bounds = idBounds( origin ).Expand( radius );

	// get all entities touching the bounds
	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results; it stays live through Damage,
	// Killed and a chained RadiusDamage, so a chain level costs its results, not MAX_GENTITIES
	idScratchScope scratch( "idGameLocal::RadiusDamage" );
	idEntity** entityList = scratch.Alloc< idEntity* >( MAX_GENTITIES );
	numListedEntities = clip.EntitiesTouchingBounds( bounds, -1, entityList, MAX_GENTITIES );
	scratch.Trim( entityList, numListedEntities );
	//puncho end

	if( inflictor && inflictor->IsType( idAFAttachment::Type ) )
	{
		inflictor = static_cast<idAFAttachment*>( inflictor )->GetBody();
	}
	if( attacker && attacker->IsType( idAFAttachment::Type ) )
	{
		attacker = static_cast<idAFAttachment*>( attacker )->GetBody();
	}
	if( ignoreDamage && ignoreDamage->IsType( idAFAttachment::Type ) )
	{
		ignoreDamage = static_cast<idAFAttachment*>( ignoreDamage )->GetBody();
	}

	// apply damage to the entities
	for( e = 0; e < numListedEntities; e++ )
	{
		ent = entityList[ e ];
		assert( ent );

		if( !ent->fl.takedamage )
		{
			continue;
		}

		//puncho start - MP-C7 (plans/00-MASTER-PLAN.md stream C): a client damages players only, as in
		// idProjectile::Collide. The projectiles a client launches are not replicated (net_skip_replication), so
		// idProjectile::Explode does not return before the splash and it lands here on the client too
		if( !idEntity::MayDamageHere( ent ) )
		{
			continue;
		}
		//puncho end

		if( ent == inflictor || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == inflictor ) )
		{
			continue;
		}

		if( ent == ignoreDamage || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == ignoreDamage ) )
		{
			continue;
		}

		// don't damage a dead player
		if( common->IsMultiplayer() && ent->entityNumber < MAX_CLIENTS && ent->IsType( idPlayer::Type ) && static_cast< idPlayer* >( ent )->health < 0 )
		{
			continue;
		}

		// find the distance from the edge of the bounding box
		for( i = 0; i < 3; i++ )
		{
			if( origin[ i ] < ent->GetPhysics()->GetAbsBounds()[0][ i ] )
			{
				v[ i ] = ent->GetPhysics()->GetAbsBounds()[0][ i ] - origin[ i ];
			}
			else if( origin[ i ] > ent->GetPhysics()->GetAbsBounds()[1][ i ] )
			{
				v[ i ] = origin[ i ] - ent->GetPhysics()->GetAbsBounds()[1][ i ];
			}
			else
			{
				v[ i ] = 0;
			}
		}

		dist = v.Length();
		if( dist >= radius )
		{
			continue;
		}

		if( ent->CanDamage( origin, damagePoint ) )
		{
			// push the center of mass higher than the origin so players
			// get knocked into the air more
			dir = ent->GetPhysics()->GetOrigin() - origin;
			dir[ 2 ] += 24;

			// get the damage scale
			damageScale = dmgPower * ( 1.0f - dist / radius );
			if( ent == attacker || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == attacker ) )
			{
				damageScale *= attackerDamageScale;
			}

			bool killedBySplash = true;

			if( ent->health <= 0 )
			{
				killedBySplash = false;
			}

			ent->Damage( inflictor, attacker, dir, damageDefName, damageScale, INVALID_JOINT );


			// If the player is local. SHAkkkkkkeeee!
			if( !common->IsMultiplayer() &&  ent->entityNumber == GetLocalClientNum() )
			{

				if( ent->IsType( idPlayer::Type ) )
				{
					idPlayer* player = static_cast< idPlayer* >( ent );
					if( player )
					{
						player->ControllerShakeFromDamage( damage );
					}
				}
			}

			// if our inflictor is a projectile, we want to count up how many kills the splash damage has chalked up.
			if( ent->health <= 0 && killedBySplash )
			{
				if( inflictor && inflictor->IsType( idProjectile::Type ) )
				{
					if( attacker && attacker->IsType( idPlayer::Type ) )
					{
						if( ent->IsType( idActor::Type ) && ent != attacker )
						{
							idPlayer* player = static_cast<idPlayer*>( attacker );
							player->AddProjectileKills();
						}
					}
				}
			}

		}
	}

	// push physics objects
	if( push )
	{
		RadiusPush( origin, radius, push * dmgPower, attacker, ignorePush, attackerPushScale, false );
	}
}

/*
==============
idGameLocal::RadiusPush
==============
*/
void idGameLocal::RadiusPush( const idVec3& origin, const float radius, const float push, const idEntity* inflictor, const idEntity* ignore, float inflictorScale, const bool quake )
{
	int i, numListedClipModels;
	idClipModel* clipModel;
	idVec3 dir;
	idBounds bounds;
	modelTrace_t result;
	idEntity* ent;
	float scale;

	dir.Set( 0.0f, 0.0f, 1.0f );

	bounds = idBounds( origin ).Expand( radius );

	// get all clip models touching the bounds
	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idGameLocal::RadiusPush" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	numListedClipModels = clip.ClipModelsTouchingBounds( bounds, -1, clipModelList, MAX_GENTITIES );
	scratch.Trim( clipModelList, numListedClipModels );
	//puncho end

	if( inflictor && inflictor->IsType( idAFAttachment::Type ) )
	{
		inflictor = static_cast<const idAFAttachment*>( inflictor )->GetBody();
	}
	if( ignore && ignore->IsType( idAFAttachment::Type ) )
	{
		ignore = static_cast<const idAFAttachment*>( ignore )->GetBody();
	}

	// apply impact to all the clip models through their associated physics objects
	for( i = 0; i < numListedClipModels; i++ )
	{

		clipModel = clipModelList[i];

		// never push render models
		if( clipModel->IsRenderModel() )
		{
			continue;
		}

		ent = clipModel->GetEntity();

		// never push projectiles
		if( ent->IsType( idProjectile::Type ) )
		{
			continue;
		}

		// players use "knockback" in idPlayer::Damage
		if( ent->IsType( idPlayer::Type ) && !quake )
		{
			continue;
		}

		// don't push the ignore entity
		if( ent == ignore || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == ignore ) )
		{
			continue;
		}

		if( gameRenderWorld->FastWorldTrace( result, origin, clipModel->GetOrigin() ) )
		{
			continue;
		}

		// scale the push for the inflictor
		if( ent == inflictor || ( ent->IsType( idAFAttachment::Type ) && static_cast<idAFAttachment*>( ent )->GetBody() == inflictor ) )
		{
			scale = inflictorScale;
		}
		else
		{
			scale = 1.0f;
		}

		if( quake )
		{
			clipModel->GetEntity()->ApplyImpulse( world, clipModel->GetId(), clipModel->GetOrigin(), scale * push * dir );
		}
		else
		{
			RadiusPushClipModel( origin, scale * push, clipModel );
		}
	}
}

/*
==============
idGameLocal::RadiusPushClipModel
==============
*/
void idGameLocal::RadiusPushClipModel( const idVec3& origin, const float push, const idClipModel* clipModel )
{
	int i, j;
	float dot, dist, area;
	const idTraceModel* trm;
	const traceModelPoly_t* poly;
	idFixedWinding w;
	idVec3 v, localOrigin, center, impulse;

	trm = clipModel->GetTraceModel();
	if( !trm || 1 )
	{
		impulse = clipModel->GetAbsBounds().GetCenter() - origin;
		impulse.Normalize();
		impulse.z += 1.0f;
		clipModel->GetEntity()->ApplyImpulse( world, clipModel->GetId(), clipModel->GetOrigin(), push * impulse );
		return;
	}

	localOrigin = ( origin - clipModel->GetOrigin() ) * clipModel->GetAxis().Transpose();
	for( i = 0; i < trm->numPolys; i++ )
	{
		poly = &trm->polys[i];

		center.Zero();
		for( j = 0; j < poly->numEdges; j++ )
		{
			v = trm->verts[ trm->edges[ abs( poly->edges[j] ) ].v[ INT32_SIGNBITSET( poly->edges[j] ) ] ];
			center += v;
			v -= localOrigin;
			v.NormalizeFast();	// project point on a unit sphere
			w.AddPoint( v );
		}
		center /= poly->numEdges;
		v = center - localOrigin;
		dist = v.NormalizeFast();
		dot = v * poly->normal;
		if( dot > 0.0f )
		{
			continue;
		}
		area = w.GetArea();
		// impulse in polygon normal direction
		impulse = poly->normal * clipModel->GetAxis();
		// always push up for nicer effect
		impulse.z -= 1.0f;
		// scale impulse based on visible surface area and polygon angle
		impulse *= push * ( dot * area * ( 1.0f / ( 4.0f * idMath::PI ) ) );
		// scale away distance for nicer effect
		impulse *= ( dist * 2.0f );
		// impulse is applied to the center of the polygon
		center = clipModel->GetOrigin() + center * clipModel->GetAxis();

		clipModel->GetEntity()->ApplyImpulse( world, clipModel->GetId(), center, impulse );
	}
}

/*
===============
idGameLocal::ProjectDecal
===============
*/
void idGameLocal::ProjectDecal( const idVec3& origin, const idVec3& dir, float depth, bool parallel, float size, const char* material, float angle )
{
	float s, c;
	idMat3 axis, axistemp;
	idFixedWinding winding;
	idVec3 windingOrigin, projectionOrigin;

	static idVec3 decalWinding[4] =
	{
		idVec3( 1.0f,  1.0f, 0.0f ),
		idVec3( -1.0f,  1.0f, 0.0f ),
		idVec3( -1.0f, -1.0f, 0.0f ),
		idVec3( 1.0f, -1.0f, 0.0f )
	};

	if( !g_decals.GetBool() )
	{
		return;
	}

	// randomly rotate the decal winding
	idMath::SinCos16( ( angle ) ? angle : random.RandomFloat() * idMath::TWO_PI, s, c );

	// winding orientation
	axis[2] = dir;
	axis[2].Normalize();
	axis[2].NormalVectors( axistemp[0], axistemp[1] );
	axis[0] = axistemp[ 0 ] * c + axistemp[ 1 ] * -s;
	axis[1] = axistemp[ 0 ] * -s + axistemp[ 1 ] * -c;

	windingOrigin = origin + depth * axis[2];
	if( parallel )
	{
		projectionOrigin = origin - depth * axis[2];
	}
	else
	{
		projectionOrigin = origin;
	}

	size *= 0.5f;

	winding.Clear();
	winding += idVec5( windingOrigin + ( axis * decalWinding[0] ) * size, idVec2( 1, 1 ) );
	winding += idVec5( windingOrigin + ( axis * decalWinding[1] ) * size, idVec2( 0, 1 ) );
	winding += idVec5( windingOrigin + ( axis * decalWinding[2] ) * size, idVec2( 0, 0 ) );
	winding += idVec5( windingOrigin + ( axis * decalWinding[3] ) * size, idVec2( 1, 0 ) );
	gameRenderWorld->ProjectDecalOntoWorld( winding, projectionOrigin, parallel, depth * 0.5f, declManager->FindMaterial( material ), gameLocal.slow.time /* _D3XP */ );
}

/*
==============
idGameLocal::BloodSplat
==============
*/
void idGameLocal::BloodSplat( const idVec3& origin, const idVec3& dir, float size, const char* material )
{
	float halfSize = size * 0.5f;
	idVec3 verts[] = {	idVec3( 0.0f, +halfSize, +halfSize ),
						idVec3( 0.0f, +halfSize, -halfSize ),
						idVec3( 0.0f, -halfSize, -halfSize ),
						idVec3( 0.0f, -halfSize, +halfSize )
					 };
	idTraceModel trm;
	idClipModel mdl;
	trace_t results;

	// FIXME: get from damage def
	if( !g_bloodEffects.GetBool() )
	{
		return;
	}

	size = halfSize + random.RandomFloat() * halfSize;
	trm.SetupPolygon( verts, 4 );
	mdl.LoadModel( trm );
	clip.Translation( results, origin, origin + dir * 64.0f, &mdl, mat3_identity, CONTENTS_SOLID, NULL );
	ProjectDecal( results.endpos, dir, 2.0f * size, true, size, material );
}

/*
=============
idGameLocal::SetCamera
=============
*/
void idGameLocal::SetCamera( idCamera* cam )
{
	int i;
	idEntity* ent;
	idAI* ai;

	// this should fix going into a cinematic when dead.. rare but happens
	idPlayer* client = GetLocalPlayer();
	if( client->health <= 0 || client->AI_DEAD )
	{
		return;
	}

	//puncho - R-E6-7: entry, exit or a change of cinematic camera moves the listener; latched until the view that shows it
	if( cam != camera )
	{
		listenerCutPending |= LCUT_CAMERA;
	}
	camera = cam;
	if( camera )
	{
		inCinematic = true;

		if( skipCinematic && camera->spawnArgs.GetBool( "disconnect" ) )
		{
			camera->spawnArgs.SetBool( "disconnect", false );
			cvarSystem->SetCVarFloat( "r_znear", 3.0f );
			cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "disconnect\n" );
			skipCinematic = false;
			return;
		}

		if( time > cinematicStopTime )
		{
			cinematicSkipTime = time + CINEMATIC_SKIP_DELAY;
		}

		// set r_znear so that transitioning into/out of the player's head doesn't clip through the view
		cvarSystem->SetCVarFloat( "r_znear", 1.0f );

		// hide all the player models
		for( i = 0; i < numClients; i++ )
		{
			if( entities[ i ] )
			{
				client = static_cast< idPlayer* >( entities[ i ] );
				client->EnterCinematic();
			}
		}

		if( !cam->spawnArgs.GetBool( "ignore_enemies" ) )
		{
			// kill any active monsters that are enemies of the player
			for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
			{
				if( ent->IsCinematic() || ent->fl.isDormant )
				{
					// only kill entities that aren't needed for cinematics and aren't dormant
					continue;
				}

				if( ent->IsType( idAI::Type ) )
				{
					ai = static_cast<idAI*>( ent );
					if( !ai->GetEnemy() || !ai->IsActive() )
					{
						// no enemy, or inactive, so probably safe to ignore
						continue;
					}
				}
				else if( ent->IsType( idProjectile::Type ) )
				{
					// remove all projectiles
				}
				else if( ent->spawnArgs.GetBool( "cinematic_remove" ) )
				{
					// remove anything marked to be removed during cinematics
				}
				else
				{
					// ignore everything else
					continue;
				}

				// remove it
				DPrintf( "removing '%s' for cinematic\n", ent->GetName() );
				ent->PostEventMS( &EV_Remove, 0 );
			}
		}

	}
	else
	{
		inCinematic = false;
		cinematicStopTime = time + 1;

		// restore r_znear
		cvarSystem->SetCVarFloat( "r_znear", 3.0f );

		// show all the player models
		for( i = 0; i < numClients; i++ )
		{
			if( entities[ i ] )
			{
				idPlayer* client = static_cast< idPlayer* >( entities[ i ] );
				client->ExitCinematic();
			}
		}
	}
}

/*
=============
idGameLocal::GetCamera
=============
*/
idCamera* idGameLocal::GetCamera() const
{
	return camera;
}

/*
=============
idGameLocal::SkipCinematic
=============
*/
bool idGameLocal::SkipCinematic()
{
	if( camera )
	{
		if( camera->spawnArgs.GetBool( "disconnect" ) )
		{
			camera->spawnArgs.SetBool( "disconnect", false );
			cvarSystem->SetCVarFloat( "r_znear", 3.0f );
			cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "disconnect\n" );
			skipCinematic = false;
			return false;
		}

		if( camera->spawnArgs.GetBool( "instantSkip" ) )
		{
			camera->Stop();
			return false;
		}
	}

	soundSystem->SetMute( true );
	if( !skipCinematic )
	{
		skipCinematic = true;
		cinematicMaxSkipTime = gameLocal.time + SEC2MS( g_cinematicMaxSkipTime.GetFloat() );
		// SRS - Skip the remainder of the currently playing cinematic sound
		soundSystem->GetPlayingSoundWorld()->Skip( cinematicMaxSkipTime );
	}

	return true;
}
/*
=============
idGameLocal::SkipCinematicScene
=============
*/
bool idGameLocal::SkipCinematicScene()
{
	return SkipCinematic();
}
/*
=============
idGameLocal::CheckInCinematic
=============
*/
bool idGameLocal::CheckInCinematic()
{
	return inCinematic;
}

//puncho start - P2b.2.3b
/*
=============
GetSchemaKeys_r

A class's super first, then its own rows, so the chain's root lists first (idClass::CallSpawnFunc's order).
=============
*/
static void GetSchemaKeys_r( const idTypeInfo* c, idList<const schemaKey_t*>& keys )
{
	if( c->super != NULL )
	{
		GetSchemaKeys_r( c->super, keys );
	}
	for( int i = 0; i < c->numSchemaKeys; i++ )
	{
		keys.Append( &c->schemaKeys[i] );
	}
}

/*
=============
idGameLocal::GetSchemaKeys

The rows CLASS_SCHEMA_KEYS registered on each class of spawnclass's chain, the root first, each class's in list order.
=============
*/
bool idGameLocal::GetSchemaKeys( const char* spawnclass, idList<const schemaKey_t*>& keys ) const
{
	keys.SetNum( 0 );
	const idTypeInfo* type = idClass::GetClass( spawnclass );
	if( type == NULL )
	{
		return false;
	}
	GetSchemaKeys_r( type, keys );
	return true;
}
//puncho end
/*
======================
idGameLocal::SpreadLocations

Now that everything has been spawned, associate areas with location entities
======================
*/
void idGameLocal::SpreadLocations()
{
	idEntity* ent;

	// allocate the area table
	int	numAreas = gameRenderWorld->NumAreas();
	locationEntities = new( TAG_GAME ) idLocationEntity *[ numAreas ];
	memset( locationEntities, 0, numAreas * sizeof( *locationEntities ) );

	// for each location entity, make pointers from every area it touches
	for( ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( !ent->IsType( idLocationEntity::Type ) )
		{
			continue;
		}
		idVec3	point = ent->spawnArgs.GetVector( "origin" );
		int areaNum = gameRenderWorld->PointInArea( point );
		if( areaNum < 0 )
		{
			Printf( "SpreadLocations: location '%s' is not in a valid area\n", ent->spawnArgs.GetString( "name" ) );
			continue;
		}
		if( areaNum >= numAreas )
		{
			Error( "idGameLocal::SpreadLocations: areaNum >= gameRenderWorld->NumAreas()" );
		}
		if( locationEntities[areaNum] )
		{
			Warning( "location entity '%s' overlaps '%s'", ent->spawnArgs.GetString( "name" ),
					 locationEntities[areaNum]->spawnArgs.GetString( "name" ) );
			continue;
		}
		locationEntities[areaNum] = static_cast<idLocationEntity*>( ent );

		// spread to all other connected areas
		for( int i = 0 ; i < numAreas ; i++ )
		{
			if( i == areaNum )
			{
				continue;
			}
			if( gameRenderWorld->AreasAreConnected( areaNum, i, PS_BLOCK_LOCATION ) )
			{
				locationEntities[i] = static_cast<idLocationEntity*>( ent );
			}
		}
	}
}

/*
===================
idGameLocal::LocationForPoint

The player checks the location each frame to update the HUD text display
May return NULL
===================
*/
idLocationEntity* idGameLocal::LocationForPoint( const idVec3& point )
{
	if( !locationEntities )
	{
		// before SpreadLocations() has been called
		return NULL;
	}

	int areaNum = gameRenderWorld->PointInArea( point );
	if( areaNum < 0 )
	{
		return NULL;
	}
	if( areaNum >= gameRenderWorld->NumAreas() )
	{
		Error( "idGameLocal::LocationForPoint: areaNum >= gameRenderWorld->NumAreas()" );
	}

	return locationEntities[ areaNum ];
}

/*
============
idGameLocal::SetPortalState
============
*/
void idGameLocal::SetPortalState( qhandle_t portal, int blockingBits )
{
	gameRenderWorld->SetPortalState( portal, blockingBits );
}

/*
============
idGameLocal::sortSpawnPoints
============
*/
int idGameLocal::sortSpawnPoints( const void* ptr1, const void* ptr2 )
{
	const spawnSpot_t* spot1 = static_cast<const spawnSpot_t*>( ptr1 );
	const spawnSpot_t* spot2 = static_cast<const spawnSpot_t*>( ptr2 );
	float diff;

	diff = spot1->dist - spot2->dist;
	if( diff < 0.0f )
	{
		return 1;
	}
	else if( diff > 0.0f )
	{
		return -1;
	}
	else
	{
		return 0;
	}
}

/*
===========
idGameLocal::RandomizeInitialSpawns
randomize the order of the initial spawns
prepare for a sequence of initial player spawns
============
*/
void idGameLocal::RandomizeInitialSpawns()
{
	spawnSpot_t	spot;
	int i, j;
	int k;

	idEntity* ent;

	if( !common->IsServer() )
	{
		return;
	}
	spawnSpots.Clear();
	initialSpots.Clear();
	teamSpawnSpots[0].Clear();
	teamSpawnSpots[1].Clear();
	teamInitialSpots[0].Clear();
	teamInitialSpots[1].Clear();

	spot.dist = 0.0f;
	spot.ent = FindEntityUsingDef( NULL, "info_player_deathmatch" );
	while( spot.ent )
	{
		spot.ent->spawnArgs.GetInt( "team", "-1", spot.team );

		if( mpGame.IsGametypeFlagBased() )  /* CTF */
		{
			if( spot.team == 0 || spot.team == 1 )
			{
				teamSpawnSpots[spot.team].Append( spot );
			}
			else
			{
				common->Warning( "info_player_deathmatch : invalid or no team attached to spawn point\n" );
			}
		}
		spawnSpots.Append( spot );
		if( spot.ent->spawnArgs.GetBool( "initial" ) )
		{
			if( mpGame.IsGametypeFlagBased() )  /* CTF */
			{
				assert( spot.team == 0 || spot.team == 1 );
				teamInitialSpots[ spot.team ].Append( spot.ent );
			}

			initialSpots.Append( spot.ent );
		}
		spot.ent = FindEntityUsingDef( spot.ent, "info_player_deathmatch" );
	}

	if( mpGame.IsGametypeFlagBased() )    /* CTF */
	{
		if( !teamSpawnSpots[0].Num() )
		{
			common->Warning( "red team : no info_player_deathmatch in map" );
		}
		if( !teamSpawnSpots[1].Num() )
		{
			common->Warning( "blue team : no info_player_deathmatch in map" );
		}

		if( !teamSpawnSpots[0].Num() || !teamSpawnSpots[1].Num() )
		{
			return;
		}
	}

	if( !spawnSpots.Num() )
	{
		common->Warning( "no info_player_deathmatch in map" );
		return;
	}

	if( mpGame.IsGametypeFlagBased() )    /* CTF */
	{
		common->Printf( "red team : %d spawns (%d initials)\n", teamSpawnSpots[ 0 ].Num(), teamInitialSpots[ 0 ].Num() );
		// if there are no initial spots in the map, consider they can all be used as initial
		if( !teamInitialSpots[ 0 ].Num() )
		{
			common->Warning( "red team : no info_player_deathmatch entities marked initial in map" );
			for( i = 0; i < teamSpawnSpots[ 0 ].Num(); i++ )
			{
				teamInitialSpots[ 0 ].Append( teamSpawnSpots[ 0 ][ i ].ent );
			}
		}

		common->Printf( "blue team : %d spawns (%d initials)\n", teamSpawnSpots[ 1 ].Num(), teamInitialSpots[ 1 ].Num() );
		// if there are no initial spots in the map, consider they can all be used as initial
		if( !teamInitialSpots[ 1 ].Num() )
		{
			common->Warning( "blue team : no info_player_deathmatch entities marked initial in map" );
			for( i = 0; i < teamSpawnSpots[ 1 ].Num(); i++ )
			{
				teamInitialSpots[ 1 ].Append( teamSpawnSpots[ 1 ][ i ].ent );
			}
		}
	}

	common->Printf( "%d spawns (%d initials)\n", spawnSpots.Num(), initialSpots.Num() );
	// if there are no initial spots in the map, consider they can all be used as initial
	if( !initialSpots.Num() )
	{
		common->Warning( "no info_player_deathmatch entities marked initial in map" );
		for( i = 0; i < spawnSpots.Num(); i++ )
		{
			initialSpots.Append( spawnSpots[ i ].ent );
		}
	}

	for( k = 0; k < 2; k++ )
	{
		for( i = 0; i < teamInitialSpots[ k ].Num(); i++ )
		{
			j = random.RandomInt( teamInitialSpots[ k ].Num() );
			ent = teamInitialSpots[ k ][ i ];
			teamInitialSpots[ k ][ i ] = teamInitialSpots[ k ][ j ];
			teamInitialSpots[ k ][ j ] = ent;
		}
	}

	for( i = 0; i < initialSpots.Num(); i++ )
	{
		j = random.RandomInt( initialSpots.Num() );
		ent = initialSpots[ i ];
		initialSpots[ i ] = initialSpots[ j ];
		initialSpots[ j ] = ent;
	}
	// reset the counter
	currentInitialSpot = 0;

	teamCurrentInitialSpot[0] = 0;
	teamCurrentInitialSpot[1] = 0;
}

/*
===========
idGameLocal::SelectInitialSpawnPoint
spectators are spawned randomly anywhere
in-game clients are spawned based on distance to active players (randomized on the first half)
upon map restart, initial spawns are used (randomized ordered list of spawns flagged "initial")
  if there are more players than initial spots, overflow to regular spawning
============
*/
idEntity* idGameLocal::SelectInitialSpawnPoint( idPlayer* player )
{
	int				i, j, which;
	spawnSpot_t		spot;
	idVec3			pos;
	float			dist;
	bool			alone;

	if( !common->IsMultiplayer() || !spawnSpots.Num() || ( mpGame.IsGametypeFlagBased() && ( !teamSpawnSpots[0].Num() || !teamSpawnSpots[1].Num() ) ) )    /* CTF */
	{
		spot.ent = FindEntityUsingDef( NULL, "info_player_start" );
		if( !spot.ent )
		{
			Error( "No info_player_start on map.\n" );
		}
		return spot.ent;
	}

	bool useInitialSpots = false;
	if( mpGame.IsGametypeFlagBased() )    /* CTF */
	{
		assert( player->team == 0 || player->team == 1 );
		useInitialSpots = player->useInitialSpawns && teamCurrentInitialSpot[ player->team ] < teamInitialSpots[ player->team ].Num();
	}
	else
	{
		useInitialSpots = player->useInitialSpawns && currentInitialSpot < initialSpots.Num();
	}

	if( player->spectating )
	{
		// plain random spot, don't bother
		return spawnSpots[ random.RandomInt( spawnSpots.Num() ) ].ent;
	}
	else if( useInitialSpots )
	{
		if( mpGame.IsGametypeFlagBased() )    /* CTF */
		{
			assert( player->team == 0 || player->team == 1 );
			player->useInitialSpawns = false;							// only use the initial spawn once
			return teamInitialSpots[ player->team ][ teamCurrentInitialSpot[ player->team ]++ ];
		}
		return initialSpots[ currentInitialSpot++ ];
	}
	else
	{
		// check if we are alone in map
		alone = true;
		for( j = 0; j < MAX_CLIENTS; j++ )
		{
			if( entities[ j ] && entities[ j ] != player )
			{
				alone = false;
				break;
			}
		}
		if( alone )
		{
			if( mpGame.IsGametypeFlagBased() )    /* CTF */
			{
				assert( player->team == 0 || player->team == 1 );
				return teamSpawnSpots[ player->team ][ random.RandomInt( teamSpawnSpots[ player->team ].Num() ) ].ent;
			}
			// don't do distance-based
			return spawnSpots[ random.RandomInt( spawnSpots.Num() ) ].ent;
		}

		if( mpGame.IsGametypeFlagBased() )    /* CTF */
		{
			// TODO : make as reusable method, same code as below
			int team = player->team;
			assert( team == 0 || team == 1 );

			// find the distance to the closest active player for each spawn spot
			for( i = 0; i < teamSpawnSpots[ team ].Num(); i++ )
			{
				pos = teamSpawnSpots[ team ][ i ].ent->GetPhysics()->GetOrigin();

				// skip initial spawn points for CTF
				if( teamSpawnSpots[ team ][ i ].ent->spawnArgs.GetBool( "initial" ) )
				{
					teamSpawnSpots[ team ][ i ].dist = 0.0f;
					continue;
				}

				teamSpawnSpots[ team ][ i ].dist = idMath::INFINITUM;

				for( j = 0; j < MAX_CLIENTS; j++ )
				{
					if( !entities[ j ] || !entities[ j ]->IsType( idPlayer::Type )
							|| entities[ j ] == player
							|| static_cast< idPlayer* >( entities[ j ] )->spectating )
					{
						continue;
					}

					dist = ( pos - entities[ j ]->GetPhysics()->GetOrigin() ).LengthSqr();
					if( dist < teamSpawnSpots[ team ][ i ].dist )
					{
						teamSpawnSpots[ team ][ i ].dist = dist;
					}
				}
			}

			// sort the list
			qsort( ( void* )teamSpawnSpots[ team ].Ptr(), teamSpawnSpots[ team ].Num(), sizeof( spawnSpot_t ), ( int ( * )( const void*, const void* ) )sortSpawnPoints );

			// choose a random one in the top half
			which = random.RandomInt( teamSpawnSpots[ team ].Num() / 2 );
			spot = teamSpawnSpots[ team ][ which ];
//			assert( teamSpawnSpots[ team ][ which ].dist != 0 );

			return spot.ent;
		}

		// find the distance to the closest active player for each spawn spot
		for( i = 0; i < spawnSpots.Num(); i++ )
		{
			pos = spawnSpots[ i ].ent->GetPhysics()->GetOrigin();
			spawnSpots[ i ].dist = idMath::INFINITUM;
			for( j = 0; j < MAX_CLIENTS; j++ )
			{
				if( !entities[ j ] || !entities[ j ]->IsType( idPlayer::Type )
						|| entities[ j ] == player
						|| static_cast< idPlayer* >( entities[ j ] )->spectating )
				{
					continue;
				}

				dist = ( pos - entities[ j ]->GetPhysics()->GetOrigin() ).LengthSqr();
				if( dist < spawnSpots[ i ].dist )
				{
					spawnSpots[ i ].dist = dist;
				}
			}
		}

		// sort the list
		qsort( ( void* )spawnSpots.Ptr(), spawnSpots.Num(), sizeof( spawnSpot_t ), ( int ( * )( const void*, const void* ) )sortSpawnPoints );

		// choose a random one in the top half
		which = random.RandomInt( spawnSpots.Num() / 2 );
		spot = spawnSpots[ which ];
	}
	return spot.ent;
}

/*
================
idGameLocal::SetGlobalMaterial
================
*/
void idGameLocal::SetGlobalMaterial( const idMaterial* mat )
{
	globalMaterial = mat;
}

/*
================
idGameLocal::GetGlobalMaterial
================
*/
const idMaterial* idGameLocal::GetGlobalMaterial()
{
	return globalMaterial;
}

/*
================
idGameLocal::GetSpawnId
================
*/
int idGameLocal::GetSpawnId( const idEntity* ent ) const
{
	return ( gameLocal.spawnIds[ ent->entityNumber ] << GENTITYNUM_BITS ) | ent->entityNumber;
}


/*
=================
idPlayer::SetPortalSkyEnt
=================
*/
void idGameLocal::SetPortalSkyEnt( idEntity* ent )
{
	portalSkyEnt = ent;
}

/*
=================
idPlayer::IsPortalSkyAcive
=================
*/
bool idGameLocal::IsPortalSkyAcive()
{
	return portalSkyActive;
}

/*
===========
idGameLocal::SelectTimeGroup
============
*/
void idGameLocal::SelectTimeGroup( int timeGroup )
{
	if( timeGroup )
	{
		fast.Get( time, previousTime, realClientTime );
	}
	else
	{
		slow.Get( time, previousTime, realClientTime );
	}

	selectedGroup = timeGroup;
}

/*
===========
idGameLocal::GetTimeGroupTime
============
*/
int idGameLocal::GetTimeGroupTime( int timeGroup )
{
	if( timeGroup )
	{
		return fast.time;
	}
	else
	{
		return slow.time;
	}
}

/*
===========
idGameLocal::ComputeSlowScale
============
*/
void idGameLocal::ComputeSlowScale()
{

	// check if we need to do a quick reset
	if( quickSlowmoReset )
	{
		quickSlowmoReset = false;

		// stop the sounds
		if( gameSoundWorld )
		{
			gameSoundWorld->SetSlowmoSpeed( 1.0f );
		}

		// stop the state
		slowmoState = SLOWMO_STATE_OFF;
		slowmoScale = 1.0f;
	}

	// check the player state
	idPlayer* player = GetLocalPlayer();
	bool powerupOn = false;

	if( player != NULL && player->PowerUpActive( HELLTIME ) )
	{
		powerupOn = true;
	}
	else if( g_enableSlowmo.GetBool() )
	{
		powerupOn = true;
	}

	// determine proper slowmo state
	if( powerupOn && slowmoState == SLOWMO_STATE_OFF )
	{
		slowmoState = SLOWMO_STATE_RAMPUP;

		if( gameSoundWorld )
		{
			gameSoundWorld->SetSlowmoSpeed( slowmoScale );
		}
	}
	else if( !powerupOn && slowmoState == SLOWMO_STATE_ON )
	{
		slowmoState = SLOWMO_STATE_RAMPDOWN;

		// play the stop sound
		if( player != NULL )
		{
			player->PlayHelltimeStopSound();
		}
	}

	// do any necessary ramping
	if( slowmoState == SLOWMO_STATE_RAMPUP )
	{
		float delta = ( 0.25f - slowmoScale );

		if( fabs( delta ) < g_slowmoStepRate.GetFloat() )
		{
			slowmoScale = 0.25f;
			slowmoState = SLOWMO_STATE_ON;
		}
		else
		{
			slowmoScale += delta * g_slowmoStepRate.GetFloat();
		}

		if( gameSoundWorld != NULL )
		{
			gameSoundWorld->SetSlowmoSpeed( slowmoScale );
		}
	}
	else if( slowmoState == SLOWMO_STATE_RAMPDOWN )
	{
		float delta = ( 1.0f - slowmoScale );

		if( fabs( delta ) < g_slowmoStepRate.GetFloat() )
		{
			slowmoScale = 1.0f;
			slowmoState = SLOWMO_STATE_OFF;
		}
		else
		{
			slowmoScale += delta * g_slowmoStepRate.GetFloat();
		}

		if( gameSoundWorld != NULL )
		{
			gameSoundWorld->SetSlowmoSpeed( slowmoScale );
		}
	}
}

/*
===========
idGameLocal::ResetSlowTimeVars
============
*/
void idGameLocal::ResetSlowTimeVars()
{
	slowmoScale			= 1.0f;
	slowmoState			= SLOWMO_STATE_OFF;

	fast.previousTime	= 0;
	fast.time			= 0;

	slow.previousTime	= 0;
	slow.time			= 0;
}

/*
===========
idGameLocal::QuickSlowmoReset
============
*/
void idGameLocal::QuickSlowmoReset()
{
	quickSlowmoReset = true;
}


/*
================
idGameLocal::GetClientStats
================
*/
void idGameLocal::GetClientStats( int clientNum, char* data, const int len )
{
	mpGame.PlayerStats( clientNum, data, len );
}

/*
================
idGameLocal::GetMPGameModes
================
*/
int idGameLocal::GetMPGameModes( const char** * gameModes, const char** * gameModesDisplay )
{
	return mpGame.GetGameModes( gameModes, gameModesDisplay );
}

/*
========================
idGameLocal::IsPDAOpen
========================
*/
bool idGameLocal::IsPDAOpen() const
{
	return GetLocalPlayer() && GetLocalPlayer()->objectiveSystemOpen;
}

/*
========================
idGameLocal::IsPlayerChatting
========================
*/
bool idGameLocal::IsPlayerChatting() const
{
	return GetLocalPlayer() && ( GetLocalPlayer()->isChatting > 0 ) && !GetLocalPlayer()->spectating;
}

/*
========================
idGameLocal::InhibitControls
========================
*/
bool idGameLocal::InhibitControls()
{
	return ( Shell_IsActive() || IsPDAOpen() || IsPlayerChatting() || ( common->IsMultiplayer() && mpGame.IsScoreboardActive() ) );
}

/*
===============================
idGameLocal::Leaderboards_Init
===============================
*/
void idGameLocal::Leaderboards_Init()
{
	LeaderboardLocal_Init();
}

/*
===============================
idGameLocal::Leaderboards_Shutdown
===============================
*/
void idGameLocal::Leaderboards_Shutdown()
{
	LeaderboardLocal_Shutdown();
}

/*
========================
idGameLocal::Shell_ClearRepeater
========================
*/
void idGameLocal::Shell_ClearRepeater()
{
	if( shellHandler != NULL )
	{
		shellHandler->ClearWidgetActionRepeater();
	}
}

/*
========================
idGameLocal::Shell_Init
========================
*/
void idGameLocal::Shell_Init( const char* filename, idSoundWorld* sw )
{
	if( shellHandler != NULL )
	{
		shellHandler->Initialize( filename, sw );
	}
}

/*
========================
idGameLocal::Shell_Init
========================
*/
void idGameLocal::Shell_Cleanup()
{
	if( shellHandler != NULL )
	{
		delete shellHandler;
		shellHandler = NULL;
	}

	mpGame.CleanupScoreboard();
}

/*
========================
idGameLocal::Shell_CreateMenu
========================
*/
void idGameLocal::Shell_CreateMenu( bool inGame )
{
	Shell_ResetMenu();

	if( shellHandler != NULL )
	{
		if( !inGame )
		{
			shellHandler->SetInGame( false );
			Shell_Init( "shell", common->MenuSW() );
		}
		else
		{
			shellHandler->SetInGame( true );
			if( common->IsMultiplayer() )
			{
				Shell_Init( "pause", common->SW() );
			}
			else
			{
				Shell_Init( "pause", common->MenuSW() );
			}
		}
	}
}

/*
========================
idGameLocal::Shell_ClosePause
========================
*/
void idGameLocal::Shell_ClosePause()
{
	if( shellHandler != NULL )
	{

		if( !common->IsMultiplayer() && GetLocalPlayer() && GetLocalPlayer()->health <= 0 )
		{
			return;
		}

		if( shellHandler->GetGameComplete() )
		{
			return;
		}

		shellHandler->SetNextScreen( SHELL_AREA_INVALID, MENU_TRANSITION_SIMPLE );
	}
}

/*
========================
idGameLocal::Shell_Show
========================
*/
void idGameLocal::Shell_Show( bool show )
{
	if( shellHandler != NULL )
	{
		shellHandler->ActivateMenu( show );
	}
}

/*
========================
idGameLocal::Shell_IsActive
========================
*/
bool idGameLocal::Shell_IsActive() const
{
	if( shellHandler != NULL )
	{
		return shellHandler->IsActive();
	}
	return false;
}

/*
========================
idGameLocal::Shell_HandleGuiEvent
========================
*/
bool idGameLocal::Shell_HandleGuiEvent( const sysEvent_t* sev )
{
	if( shellHandler != NULL )
	{
		return shellHandler->HandleGuiEvent( sev );
	}
	return false;
}

/*
========================
idGameLocal::Shell_Render
========================
*/
void idGameLocal::Shell_Render()
{
	if( shellHandler != NULL )
	{
		shellHandler->Update();
	}
}

/*
========================
idGameLocal::Shell_ResetMenu
========================
*/
void idGameLocal::Shell_ResetMenu()
{
	if( shellHandler != NULL )
	{
		delete shellHandler;
		shellHandler = new( TAG_SWF ) idMenuHandler_Shell();
	}
}

/*
=================
idGameLocal::Shell_SyncWithSession
=================
*/
void idGameLocal::Shell_SyncWithSession()
{
	if( shellHandler == NULL )
	{
		return;
	}
	switch( session->GetState() )
	{
#if defined( USE_DOOMCLASSIC)
		case idSession::PRESS_START:
			shellHandler->SetShellState( SHELL_STATE_PRESS_START );
			break;
#endif
		case idSession::INGAME:
			shellHandler->SetShellState( SHELL_STATE_PAUSED );
			break;
		case idSession::IDLE:
			shellHandler->SetShellState( SHELL_STATE_IDLE );
			break;
		case idSession::PARTY_LOBBY:
			shellHandler->SetShellState( SHELL_STATE_PARTY_LOBBY );
			break;
		case idSession::GAME_LOBBY:
			shellHandler->SetShellState( SHELL_STATE_GAME_LOBBY );
			break;
		case idSession::SEARCHING:
			shellHandler->SetShellState( SHELL_STATE_SEARCHING );
			break;
		case idSession::LOADING:
			shellHandler->SetShellState( SHELL_STATE_LOADING );
			break;
		case idSession::CONNECTING:
			shellHandler->SetShellState( SHELL_STATE_CONNECTING );
			break;
		case idSession::BUSY:
			shellHandler->SetShellState( SHELL_STATE_BUSY );
			break;
	}
}

void idGameLocal::Shell_SetGameComplete()
{
	if( shellHandler != NULL )
	{
		shellHandler->SetGameComplete();
		Shell_Show( true );
	}
}

/*
========================
idGameLocal::Shell_SetState_GameLobby
========================
*/
void idGameLocal::Shell_UpdateSavedGames()
{
	if( shellHandler != NULL )
	{
		shellHandler->UpdateSavedGames();
	}
}

/*
========================
idGameLocal::Shell_SetCanContinue
========================
*/
void idGameLocal::Shell_SetCanContinue( bool valid )
{
	if( shellHandler != NULL )
	{
		shellHandler->SetCanContinue( valid );
	}
}

/*
========================
idGameLocal::Shell_SetState_GameLobby
========================
*/
void idGameLocal::Shell_UpdateClientCountdown( int countdown )
{
	if( shellHandler != NULL )
	{
		shellHandler->SetTimeRemaining( countdown );
	}
}

/*
========================
idGameLocal::Shell_SetState_GameLobby
========================
*/
void idGameLocal::Shell_UpdateLeaderboard( const idLeaderboardCallback* callback )
{
	if( shellHandler != NULL )
	{
		shellHandler->UpdateLeaderboard( callback );
	}
}

/*
========================
idGameLocal::SimulateProjectiles
========================
*/
bool idGameLocal::SimulateProjectiles()
{
	bool moreProjectiles = false;
	// Simulate projectiles
	for( int i = 0; i < idProjectile::MAX_SIMULATED_PROJECTILES; i++ )
	{
		if( idProjectile::projectilesToSimulate[i].projectile != NULL )
		{
			const int startTime = idProjectile::projectilesToSimulate[i].startTime;
			const int startFrame = MSEC_TO_FRAME_FLOOR( startTime );
			const int endFrame = startFrame + 1;
			const int endTime = FRAME_TO_MSEC( endFrame );

			idProjectile::projectilesToSimulate[i].projectile->SimulateProjectileFrame( endTime - startTime, endTime );

			if( idProjectile::projectilesToSimulate[i].projectile != NULL )
			{
				if( endTime >= previousServerTime )
				{
					idProjectile::projectilesToSimulate[i].projectile->PostSimulate( endTime );
					idProjectile::projectilesToSimulate[i].startTime = 0;
					idProjectile::projectilesToSimulate[i].projectile = NULL;
				}
				else
				{
					idProjectile::projectilesToSimulate[i].startTime = endTime;
					moreProjectiles = true;
				}
			}
		}
	}

	return moreProjectiles;
}



void idGameLocal::GetMapStats( mapGameStats_t& stats ) const
{
	memset( &stats, 0, sizeof( stats ) );
	//puncho - P0: GetMapStats already snapshots the game after the join; no HUD/profile cvar dependency
	if( concurrencyStats && concurrencyUsTic != 0 && gamestate == GAMESTATE_ACTIVE && !common->IsClient() )
	{
		stats.avoidDue = aiStats.avoidDue;
		stats.avoidEnrolled = aiStats.avoidEnrolled;
		stats.avoidHits = aiStats.avoidHits;
		stats.avoidMisses = aiStats.avoidMisses;
		stats.avoidUnenrolled = aiStats.avoidUnenrolled;
		stats.concurrencyUsTic = concurrencyUsTic;
		stats.concurrencyUsThink = concurrencyUsThink;
		stats.concurrencyUsEvents = concurrencyUsEvents;
	}
	//puncho - instruments (P2 review): the live list, not all MAX_GENTITIES slots; com_showFPS 5 runs this in Draw on the
	// game thread, inside the usGameRF figure it reports
	for( const idEntity* ent = spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		stats.entities++;
		stats.corpseLive += ent->IsType( idCorpse::Type ) ? 1 : 0;
		if( ent->GetThinkFlags() != 0 )
		{
			stats.activeEntities++;
		}
		if( ent->entityNumber >= ENTITYNUM_FIRST_NON_REPLICATED && ent->entityNumber < ENTITYNUM_MAX_NORMAL )
		{
			stats.nonReplicated++;
		}
	}
	stats.dungeonTransitions = idMapGraphDirector::transitions;
	stats.dungeonRefused = idMapGraphDirector::refused;
	stats.dungeonInhibited = idMapGraphDirector::inhibited;
	stats.dungeonPrefetches = idMapGraphDirector::prefetches;
	stats.recordMaps = worldStore.recordMaps;
	stats.recordEntries = worldStore.recordEntries;
	stats.recordCreated = worldStore.recordCreated;
	stats.recordBytes = worldStore.recordBytes;
	stats.recordDropped = worldStore.recordDropped;
	stats.corpseEvicted = worldStore.corpseEvicted;
	stats.recordCommitUs = worldStore.commitUs;
	stats.recordApplyUs = worldStore.applyUs;
	stats.cmModels = collisionModelManager->GetNumModels();
	stats.cmModelsCap = collisionModelManager->GetMaxModels();	//puncho - R1.3: report the live ordinary capacity, including 0 when cleared
	//puncho start - R1.1: event pool and completed-pass peaks for the MAP alloc row
	stats.eventHighWater = idEvent::HighWater();
	stats.eventCapacity = MAX_EVENTS;
	stats.eventPassHighWater = idEvent::PassHighWater();
	//puncho end
	stats.skipStatics = skipReplicatedStatics;
	stats.skipStaticsCap = net_maxSkipReplicatedStatics.GetInteger();
	stats.pvsBytes = pvs.GetMapBytes();
	stats.pvsMilliseconds = pvs.GetInitMilliseconds();
	clipStats_t current;
	clip.GetMapStatistics( current );
	stats.clipTrans = current.numTranslations - mapClipStart.numTranslations;
	stats.clipRot = current.numRotations - mapClipStart.numRotations;
	stats.clipMotion = current.numMotions - mapClipStart.numMotions;
	stats.clipContents = current.numContents - mapClipStart.numContents;
	stats.clipContacts = current.numContacts - mapClipStart.numContacts;
	stats.clipGathers = current.numGathers - mapClipStart.numGathers;
	stats.clipCandidates = current.numGatherCandidates - mapClipStart.numGatherCandidates;
	stats.clipRmt = current.numRenderModelTraces - mapClipStart.numRenderModelTraces;
	stats.clipUs = current.usQueries - mapClipStart.usQueries;
	stats.allocGameTic = mapAllocTic;
	stats.entityHighWater = budgetHighWater;
	//puncho start - R4.1: the MAP game row's denominators, so the framework holds no game constant
	stats.entityCapacity = MAX_GENTITIES;
	stats.nonReplicatedCapacity = ENTITYNUM_MAX_NORMAL - ENTITYNUM_FIRST_NON_REPLICATED;
	//puncho end
	stats.spawnStaticsSkipped = mapStaticSkipCount;
	// the MAP row's columns are the four spawn classes (the corpse class has its own, corpseLive and corpseEvicted);
	// a corpse is never refused
	compile_time_assert( sizeof( stats.budgetLive ) / sizeof( stats.budgetLive[0] ) == BUDGET_CORPSE );
	for( int i = BUDGET_DEBRIS; i < BUDGET_CORPSE; i++ )
	{
		stats.budgetLive[i] = entityBudgets[i].live;
		stats.budgetEvicted[i] = entityBudgets[i].evicted;
		stats.budgetRefused[i] = entityBudgets[i].refused;
		stats.entityRefused += entityBudgets[i].refused;
	}
	for( int i = 0; i < aasList.Num(); i++ )
	{
		int bytes, evictions, saturated;
		aasList[i]->GetRoutingStats( bytes, evictions, saturated );
		stats.aasCacheBytes += bytes;
		stats.aasCacheEvictions += evictions;
		stats.aasTravelSaturated += saturated;
	}
}

bool idGameLocal::RefusesMapWithPeers() const
{
	return net_refuseMapWithPeers.GetBool();
}

/*
================
Game_ClearDynamicEmitterState

Clears stale emitter fields (and forced shadow override) when a previously
upgraded dynamic light falls back to legacy rendering or a refused material.
================
*/
static void Game_ClearDynamicEmitterState( renderLight_t& rl )
{
	if( rl.emitter.enabled )
	{
		memset( &rl.emitter, 0, sizeof( rl.emitter ) );
		rl.forceShadows = false;
	}
	rl.dynamicShadowFlags = RL_DYNSHADOW_NONE;
}

/*
================
Game_ComputeSpotBeamFrame

Computes the local orthonormal frame rotating joint-space projected frustum axes
into emitter +X forward, along with range and clamped horizontal/vertical angles.
================
*/
bool Game_ComputeSpotBeamFrame( const idVec3& target, const idVec3& right, const idVec3& up, idMat3& outBeamFrame, float& outRange, float& outConeH, float& outConeV )
{
	outBeamFrame.Identity();
	outRange = 1280.0f;
	outConeH = 60.0f;
	outConeV = 60.0f;

	const float targetLen = target.Length();
	if( targetLen < 1e-3f )
	{
		return false;
	}

	outRange = Max( targetLen, 16.0f );
	const idVec3 n = target / targetLen;
	const idVec3 rightPerp = right - n * ( right * n );
	const idVec3 upPerp = up - n * ( up * n );

	idVec3 left = -rightPerp;
	if( left.LengthSqr() < 1e-6f )
	{
		if( upPerp.LengthSqr() >= 1e-6f )
		{
			left = upPerp.Cross( n );
		}
		if( left.LengthSqr() < 1e-6f )
		{
			idVec3 unusedUp;
			n.OrthogonalBasis( left, unusedUp );
		}
	}
	left.Normalize();
	outBeamFrame = idMat3( n, left, n.Cross( left ) );
	outConeH = idMath::ClampFloat( 1.0f, 120.0f, RAD2DEG( 2.0f * idMath::ATan( rightPerp.Length() / targetLen ) ) );
	outConeV = idMath::ClampFloat( 1.0f, 120.0f, RAD2DEG( 2.0f * idMath::ATan( upPerp.Length() / targetLen ) ) );
	return true;
}

/*
================
Game_ConfigureDynamicOmniEmitter

Upgrades a dynamic game light to an EM_OMNI emitter when g_dynamicEmitterLights
is enabled and the material is not fog/blend/ambient. Clears any stale emitter
state when disabled, refused, or zero-range, and returns true if active.
================
*/
bool Game_ConfigureDynamicOmniEmitter( renderLight_t& rl, float sizeFraction, bool castShadows )
{
	if( !g_dynamicEmitterLights.GetBool() || EM_TextureMaterialRefused( rl.shader ) )
	{
		Game_ClearDynamicEmitterState( rl );
		return false;
	}
	const float range = EM_Range( rl.lightRadius );
	if( !( range > 0.0f ) )
	{
		Game_ClearDynamicEmitterState( rl );
		return false;
	}
	const bool spectrum = ( rl.shader != NULL && rl.shader->Spectrum() );
	rl.pointLight = true;
	rl.noShadows = !castShadows || spectrum;
	rl.forceShadows = castShadows && !spectrum;
	rl.volumetricMode = 0;

	memset( &rl.emitter, 0, sizeof( rl.emitter ) );
	rl.emitter.enabled = true;
	rl.emitter.shape = EM_OMNI;
	rl.emitter.falloff = EMF_INVSQUARE_CLAMPED;
	rl.emitter.size = Max( range * sizeFraction, 1.0f );
	rl.emitter.start = 0.0f;
	rl.emitter.coneH = 60.0f;
	rl.emitter.coneV = 60.0f;
	rl.emitter.tanHalfH = 0.577350259f;
	rl.emitter.tanHalfV = 0.577350259f;
	rl.emitter.penumbra = 0.2f;
	rl.emitter.squareness = 2.0f;
	rl.emitter.patternScale = 1.0f;
	rl.emitter.effectSpeed = 1.0f;
	rl.emitter.effectAmount = 1.0f;
	rl.emitter.energyClamp = true;
	rl.emitter.textureMode = ( rl.shader != NULL ) ? EMT_COLOR : EMT_OWN;
	return true;
}

/*
================
Game_ConfigureDynamicSpotEmitter

Converts a legacy projected light frustum (target/right/up in joint space) to a
shadow-casting EM_SPOT emitter along +X, returning the local beam rotation frame.
Returns true if configured as an emitter, false if disabled or material refused.
================
*/
bool Game_ConfigureDynamicSpotEmitter( renderLight_t& rl, const idVec3& target, const idVec3& right, const idVec3& up, idMat3& outBeamFrame, float sizeFraction, float penumbra, float opticalStrength )
{
	outBeamFrame.Identity();
	if( !g_dynamicEmitterLights.GetBool() || EM_TextureMaterialRefused( rl.shader ) )
	{
		Game_ClearDynamicEmitterState( rl );
		return false;
	}

	float range = 1280.0f;
	float coneH = 60.0f;
	float coneV = 60.0f;
	Game_ComputeSpotBeamFrame( target, right, up, outBeamFrame, range, coneH, coneV );
	const float tanHalfH = idMath::Tan( DEG2RAD( coneH * 0.5f ) );
	const float tanHalfV = idMath::Tan( DEG2RAD( coneV * 0.5f ) );
	const bool spectrum = ( rl.shader != NULL && rl.shader->Spectrum() );

	rl.pointLight = false;
	rl.noShadows = spectrum;
	rl.forceShadows = !spectrum;
	rl.volumetricMode = 0;
	rl.lightRadius.Set( range, range, range );
	rl.target.Set( range, 0.0f, 0.0f );
	rl.right.Set( 0.0f, -range * tanHalfH, 0.0f );
	rl.up.Set( 0.0f, 0.0f, range * tanHalfV );
	rl.end = rl.target;
	rl.start.Zero();

	memset( &rl.emitter, 0, sizeof( rl.emitter ) );
	rl.emitter.enabled = true;
	rl.emitter.shape = EM_SPOT;
	rl.emitter.falloff = EMF_INVSQUARE_CLAMPED;
	rl.emitter.size = Max( range * sizeFraction, 1.0f );
	rl.emitter.start = 0.0f;
	rl.emitter.coneH = coneH;
	rl.emitter.coneV = coneV;
	rl.emitter.tanHalfH = tanHalfH;
	rl.emitter.tanHalfV = tanHalfV;
	rl.emitter.penumbra = idMath::ClampFloat( 0.0f, 1.0f, penumbra );
	rl.emitter.squareness = 2.0f;
	if( opticalStrength > 0.0f && g_flashlightOpticalPattern.GetBool() )
	{
		rl.emitter.pattern = EMP_OPTICAL;
		rl.emitter.patternStrength = idMath::ClampFloat( 0.0f, 1.0f, opticalStrength );
	}
	rl.emitter.patternScale = 1.0f;
	rl.emitter.effectSpeed = 1.0f;
	rl.emitter.effectAmount = 1.0f;
	rl.emitter.energyClamp = true;
	rl.emitter.textureMode = ( rl.shader != NULL ) ? EMT_COLOR : EMT_OWN;
	return true;
}
