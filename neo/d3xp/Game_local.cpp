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
#include "Game_local_priv.h"
#include "FluidContainer.h"
#include "physics/Physics_SJWorld.h"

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

idCVar net_refuseMapWithPeers( "net_refuseMapWithPeers", "1", CVAR_GAME | CVAR_BOOL, "refuse legacy game-driven map changes while session peers are connected" );
idCVar net_maxSkipReplicatedStatics( "net_maxSkipReplicatedStatics", "128", CVAR_NOCHEAT | CVAR_GAME | CVAR_INTEGER, "map-spawn nonreplicated entity budget; 0 disables", 0, 256 );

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
	staticPropRowsActive = false;
	staticPropRowsMapKey = false;
	mapStaticPropRowCount = 0;
	prevSJSleepEventsDropped = 0;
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
	if( staticProps.Num() > 0 )
	{
		staticProps.Shutdown();
	}
	clip.Shutdown();
	pvs.Shutdown();
	sessionCommand.Clear();
	locationEntities = NULL;
	smokeParticles = NULL;
	editEntities = NULL;
	dynamicBounce.Clear();
	clothBrushes.Clear();
	SJ_ClearCapturedDestructBrushes();
	SJ_FluidAperturesClear();
	SJ_FluidClearVisuals();
	SJ_FluidShutdownMap();
	SJ_FluidClearCapturedBrushes();
	SJ_ContainerClearMap();
	SJ_ResetPlayerFluidDamageTimestamps();
	SJ_ResetAIFluidDamageTimestamps();
	SJ_ResetProjectileFluidCache();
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
	aasObstacleSlots.Clear();
	aasObstacleFreeSlots.Clear();
	aasObstacleCapWarned = false;
	ClearObstacleOverlay();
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

	// WP-AD6: Clear C3 area memo & C1 tactical n-gram tables
	ClearActorAreaMemo();
	tacticalNgram.Clear();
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
	SJ_RegisterDestructEntityDefs();
	SJ_FluidRegisterImplicitEntityDefs();
	SJ_ContainerRegisterImplicitEntityDefs();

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
	aasObstacleSlots.Clear();
	aasObstacleFreeSlots.Clear();
	aasObstacleCapWarned = false;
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
	//puncho start - R7.7 (E-HALO-21): a save would list the console's pseudo-file "console", which no load can read
	// (idProgram::Restore compiles every listed file); refused here, the caller keeps the slot's old save
	if( program.ConsoleCompiled() )
	{
		Warning( "save refused: the console's script command compiled code into this map, which a save cannot restore; saves work again after the next map load or save load" );
		return false;
	}
	//puncho end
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
	// WP-AD8: refuse saves when g_staticPropRows override diverges from map's staticPropRows key
	if( staticPropRowsActive != staticPropRowsMapKey )
	{
		storeBytes = 0;
		objectBytes = 0;
		Warning( "the save was refused: g_staticPropRows override (%d) differs from map staticPropRows (%d); reload without override",
				 staticPropRowsActive ? 1 : 0, staticPropRowsMapKey ? 1 : 0 );
		return false;
	}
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
	idSaveGame savegame( f, strings, CurrentSaveWire(), true );
#else
	idSaveGame savegame( f, strings, BUILD_NUMBER, true );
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

	if( savegame.IsStreamTraced() )
	{
		for( i = 0; i < MAX_GENTITIES; i++ )
		{
			savegame.WriteObject( entities[ i ] );
			savegame.WriteInt( spawnIds[ i ] );
		}
	}
	else
	{
		int pairBuf[ 512 ]; // 256 (objectIndex, spawnId) pairs = 2 KiB stack buffer
		for( i = 0; i < MAX_GENTITIES; )
		{
			const int batch = Min( 256, MAX_GENTITIES - i );
			for( int k = 0; k < batch; ++k )
			{
				const idEntity* slotEnt = entities[ i + k ];
				pairBuf[ k * 2 + 0 ] = ( slotEnt != NULL ) ? savegame.GetObjectIndex( slotEnt ) : 0;
				pairBuf[ k * 2 + 1 ] = spawnIds[ i + k ];
			}
			savegame.WriteBigIntArray( pairBuf, batch * 2 );
			i += batch;
		}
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
	savegame.WriteBigIntArray( slotGen, MAX_GENTITIES );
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

	savegame.BeginTraceScope( "<sunkjolt>" );
	SJ_SaveGame( &savegame );
	SJ_SaveFluidApertures( &savegame );
	SJ_FluidSave( &savegame );
	SJ_ContainerSave( &savegame );
	savegame.EndTraceScope();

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
void idGameLocal::LoadMap( const char* mapName, int randseed, bool allowStaticPropOverride )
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
	// WP-SL2 (§2.8 b / Fable m3): refuse maps requiring a newer or unsupported share_version
	if( mapFile->GetShareVersion() > MAP_SHARE_VERSION || mapFile->GetShareVersion() < 0 )
	{
		Error( "idGameLocal::LoadMap: map '%s' has unsupported share_version %d (engine supports %d)",
			   mapName, mapFile->GetShareVersion(), MAP_SHARE_VERSION );
	}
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
	if( !sameMap || ( mapFile && mapFile->NeedsReload() ) )
	{
		R_ClothClearAllPanels();
	}
	GX_CaptureClothBrushes( mapFile, clothBrushes );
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
	}
	if( gameRenderWorld != NULL )
	{
		gameRenderWorld->FinishEmissivePanelDials();
	}
	SJ_CaptureDestructBrushes( mapFile );
	SJ_FluidInitDecls();
	SJ_ContainerRegisterImplicitEntityDefs();
	SJ_FluidCaptureMapBrushes( mapFile );
	for( int i = 1; i < mapFile->GetNumEntities(); i++ )
	{
		idMapEntity* mapEnt = mapFile->GetEntity( i );
		const char* classname = mapEnt->epairs.GetString( "classname" );
		if( idStr::Icmp( classname, "func_emissive" ) != 0 && mapEnt->GetNumPrimitives() > 0 )
		{
			if( idDeclEntityDef::IsMapOnlyClass( classname ) )
			{
				mapEnt->RemovePrimitiveData();
			}
			else
			{
				const idDeclEntityDef* edef = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, classname, false ) );
				if( idStr::Icmp( classname, "func_destruct" ) == 0 ||
					( edef != NULL && idStr::Icmp( edef->dict.GetString( "spawnclass" ), "idFuncDestruct" ) == 0 ) )
				{
					mapEnt->RemovePrimitiveData();
				}
			}
		}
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
	// WP-AD8: build compact static-prop rows and shared base propBakeCRC once from mapFile
	staticPropRowsMapKey = ( mapFile != NULL && mapFile->GetNumEntities() > 0 ) ? mapFile->GetEntity( 0 )->epairs.GetBool( "staticPropRows" ) : false;
	staticPropRowsActive = staticPropRowsMapKey;
	if( allowStaticPropOverride && !common->IsMultiplayer() && g_staticPropRows.GetInteger() >= 0 )
	{
		staticPropRowsActive = ( g_staticPropRows.GetInteger() != 0 );
	}
	uint32 basePropCRC = 0u;
	{
		idHashIndex refHash;
		idList<aasMapStaticRef_t> refs;
		if( staticPropRowsActive )
		{
			AAS_BuildMapStaticRefs( mapFile, refHash, refs );
		}
		staticProps.BuildFromMap( mapFile, staticPropRowsActive, staticPropRowsActive ? &refHash : NULL, staticPropRowsActive ? &refs : NULL );
		mapStaticPropRowCount = staticProps.Num();
		basePropCRC = AAS_ComputeStaticPropBaseCRC( mapFile, collisionModelManager, staticPropRowsActive ? 1 : 0,
													staticPropRowsActive ? &refHash : NULL,
													staticPropRowsActive ? &refs : NULL );
	}
	SJ_InitWorld();
	prevSJSleepEventsDropped = 0;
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
	// WP-AD6: Clear C3 area memo & C1 tactical n-grams before initializing AAS instances
	ClearActorAreaMemo();
	tacticalNgram.Clear();
	AAS_LatchObstacleFix();
	AAS_LatchUnreachableReject();
	aasObstacleSlots.Clear();
	aasObstacleFreeSlots.Clear();
	aasObstacleCapWarned = false;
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
		aasList[ i ]->Init( idStr( mapFileName ).SetFileExtension( aasNames[ i ] ).c_str(), mapFile->GetGeometryCRC() );
	}

	// WP-AD8: cache per-row avoidability/force flags and verify every binary .baas propBakeCRC unconditionally
	InitStaticPropRowMetadata( mapFile );

	for( int i = 0; i < aasNames.Num(); i++ )
	{
		if( aasList[ i ] == NULL || !aasList[ i ]->LoadedFromBinary() )
		{
			continue;
		}
		const uint32 baasPropCRC = aasList[ i ]->GetPropBakeCRC();
		const uint32 expectedPropCRC = AAS_FinalizeStaticPropBakeCRC( basePropCRC, aasNames[ i ].c_str() );
		if( baasPropCRC != expectedPropCRC )
		{
			aasList[ i ]->SetPropBakeStale( true );
			Warning( "AAS '%s.%s': static-prop bake CRC mismatch (baas=0x%08x vs map=0x%08x); re-run runAAS",
					 mapFileName.c_str(), aasNames[ i ].c_str(), baasPropCRC, expectedPropCRC );
			if( aas_strictSettings.GetBool() )
			{
				Error( "AAS '%s.%s': static-prop bake CRC mismatch (baas=0x%08x vs map=0x%08x); re-run runAAS",
					   mapFileName.c_str(), aasNames[ i ].c_str(), baasPropCRC, expectedPropCRC );
			}
		}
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

	if( !sameMap )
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
	SJ_ClearSleepEvents();
	SJ_ResetPlayerBridgeState();
	SJ_FluidAperturesClear();
	SJ_ContainerClearMap();
	SJ_FlushClips();	// retire old bodies before repopulating the same map
	prevSJSleepEventsDropped = 0;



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
	// WP-AD6: Reset C3 area memo & C1 tactical n-grams across local restart
	ClearActorAreaMemo();
	tacticalNgram.Clear();

	MapPopulate( slotGenBeforeRestart );	//puncho - identity (P1-A2)
	SJ_FluidInitMap( vec3_origin );
	for( i = 0; i < aasList.Num(); ++i )
	{
		if( aasList[i] != NULL )
		{
			aasList[i]->ServiceFluidAreaVetoes( time, true );
		}
	}

	// setup the client entities again
	for( i = 0; i < MAX_CLIENTS; i++ )
	{
		if( entities[ i ] && entities[ i ]->IsType( idPlayer::Type ) )
		{
			static_cast< idPlayer* >( entities[ i ] )->Restart();
		}
	}

	gamestate = GAMESTATE_ACTIVE;
	SJ_FlushClips();
	RebuildObstacleOverlay( true );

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
	// WP-AD6: Ensure C3 area memo & C1 tactical n-grams are clean after MapRestart
	ClearActorAreaMemo();
	tacticalNgram.Clear();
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
	LoadMap( mapName, randseed, true );
	SJ_SelectRigidBackend();

	common->LoadPhase( LOAD_SCRIPT );
	InitScriptForMap();

	common->LoadPhase( LOAD_SPAWN );
	MapPopulate( NULL );	//puncho - identity (P1-A2)
	SJ_FluidInitMap( vec3_origin );
	for( int i = 0; i < aasList.Num(); ++i )
	{
		if( aasList[i] != NULL )
		{
			aasList[i]->ServiceFluidAreaVetoes( time, true );
		}
	}
	common->LoadPhase( LOAD_POST_SPAWN );

	// RB
	PopulateEnvironmentProbes();

	mpGame.Reset();
	mpGame.Precache();

	SyncPlayersWithLobbyUsers( true );

	// free up any unused animations
	animationLib.FlushUnusedAnims();

	gamestate = GAMESTATE_ACTIVE;
	SJ_FlushClips();
	worldStore.FinishMapActivation();
	RebuildObstacleOverlay( true );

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
	LoadMap( mapName, 0, false );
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
	if( world != NULL )
	{
		BindAndLinkStaticProps( world );
	}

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

	if( savegame.GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT )
	{
		savegame.BeginTraceScope( "<sunkjolt>" );
		SJ_ReadSaveBlob( &savegame );
		if( savegame.GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_DESTRUCT )
		{
			SJ_RestoreFluidApertures( &savegame );
		}
		else
		{
			SJ_FluidAperturesClear();
		}
		if( savegame.GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_FLUID )
		{
			SJ_FluidRestore( &savegame );
			for( int j = 0; j < aasList.Num(); ++j )
			{
				if( aasList[j] != NULL )
				{
					aasList[j]->ServiceFluidAreaVetoes( time, true );
				}
			}
		}
		else
		{
			SJ_FluidShutdownMap();
		}
		if( savegame.GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_CONTAINER )
		{
			SJ_ContainerRestore( &savegame );
		}
		else
		{
			SJ_ContainerClearMap();
		}
		savegame.EndTraceScope();
	}
	else
	{
		SJ_FluidAperturesClear();
		SJ_FluidShutdownMap();
		SJ_ContainerClearMap();
	}

	savegame.RestoreObjects();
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
	// WP-AD6: Clear C3 area memo & C1 tactical n-grams on quickload/save restore (ED4)
	ClearActorAreaMemo();
	tacticalNgram.Clear();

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
	SJ_FinishRestore();
	prevSJSleepEventsDropped = 0;
	ResetEntityBudgets( true );
	RebuildObstacleOverlay();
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
	// WP-AD8: unlink static prop rows before entities[ENTITYNUM_WORLD] is deleted
	staticProps.UnlinkAll();
	SJ_ContainerClearMap();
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

	// WP-AD4 (Fable Minor 3): Remove per-AAS obstacles before clearing allocator so LocalMapRestart leaves no orphaned slots.
	RemoveAllAASObstacles();
	aasObstacleSlots.Clear();
	aasObstacleFreeSlots.Clear();
	aasObstacleCapWarned = false;
	ClearObstacleOverlay();
	SJ_FluidClearVisuals();
	SJ_FluidShutdownMap();
	SJ_ContainerClearMap();
	SJ_ResetPlayerFluidDamageTimestamps();
	SJ_ResetAIFluidDamageTimestamps();
	SJ_ResetProjectileFluidCache();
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
	clothBrushes.Clear();
	SJ_ClearCapturedDestructBrushes();
	SJ_FluidAperturesClear();
	SJ_FluidClearVisuals();
	SJ_FluidShutdownMap();
	SJ_FluidClearCapturedBrushes();
	SJ_ContainerClearMap();
	SJ_ResetPlayerFluidDamageTimestamps();
	SJ_ResetAIFluidDamageTimestamps();
	SJ_ResetProjectileFluidCache();
	R_ClothClearAllPanels();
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

#if !defined( ID_RETAIL )
	AASVis_MapShutdown();	//puncho - Phase 2C K5.6: the AAS visualizer's fill entity goes with this map's render entities
#endif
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
	ImGuiTools::FxVolumeEditorClose();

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
	aasObstacleSlots.Clear();
	aasObstacleFreeSlots.Clear();
	aasObstacleCapWarned = false;
	ClearObstacleOverlay();
	// WP-AD6: Clear C3 area memo & C1 tactical n-grams on map shutdown
	ClearActorAreaMemo();
	tacticalNgram.Clear();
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

	staticProps.Shutdown();
	staticPropRowsActive = false;
	staticPropRowsMapKey = false;
	mapStaticPropRowCount = 0;

	SJ_ShutdownWorld();
	prevSJSleepEventsDropped = 0;
	clip.Shutdown();
	idClipModel::ClearTraceModelCache();

	common->UpdateLevelLoadPacifier();

	collisionModelManager->FreeMap();		// Fixes an issue where when maps were reloaded the materials wouldn't get their surfaceFlags re-set.  Now we free the map collision model forcing materials to be reparsed.

	common->UpdateLevelLoadPacifier();

	ShutdownAsyncNetwork();

#if ENABLE_LEGACY_RESOURCES
	idStrStatic< MAX_OSPATH > mapName = mapFileName;
	mapName.StripPath();
	mapName.StripFileExtension();
	fileSystem->UnloadMapResources( mapName );
#endif

	mapFileName.Clear();

	gameRenderWorld = NULL;
	gameSoundWorld = NULL;

	gamestate = GAMESTATE_NOMAP;

	Printf( "--------------------------------------\n" );
}

/*
===========
idGameLocal::BindAndLinkStaticProps
===========
*/
void idGameLocal::BindAndLinkStaticProps( idEntity* worldEnt )
{
	if( worldEnt == NULL || staticProps.Num() == 0 )
	{
		return;
	}
	staticProps.BindAndLinkAll( clip, worldEnt );
}

/*
===========
idGameLocal::ClearActorAreaMemo
===========
*/
void idGameLocal::ClearActorAreaMemo()
{
	memset( static_cast<void*>( actorAreaMemo ), 0, sizeof( actorAreaMemo ) );
	for( int i = 0; i < AI_AREA_MEMO_SLOTS; i++ )
	{
		actorAreaMemo[i].slot.aas = NULL;
		actorAreaMemo[i].entityNumber = -1;
	}
	areaMemoHits = 0;
	areaMemoMisses = 0;
	areaMemoVerifyMismatches = 0;
}

/*
===========
idGameLocal::LookupActorAreaMemo
===========
*/
int idGameLocal::LookupActorAreaMemo( int entityNumber, const idAAS* aas, const idVec3& pos, int areaFlags, float boundsScale )
{
	if( !aas || !aas->GetSettings() )
	{
		return 0;
	}

	auto computeScaledBounds = [&]() -> idBounds
	{
		idVec3 size = aas->GetSettings()->boundingBoxes[0][1] * boundsScale;
		idBounds b;
		b[0] = -size;
		size.z = 32.0f;
		b[1] = size;
		return b;
	};

	if( !ai_cacheCurrentArea.GetBool() )
	{
		const idBounds bounds = computeScaledBounds();
		return aas->PointReachableAreaNum( pos, bounds, areaFlags );
	}

	uint32 aasIdx = 0u;
	for( int i = 0; i < aasList.Num(); i++ )
	{
		if( aasList[i] == aas )
		{
			aasIdx = ( uint32 )( i + 1 );
			break;
		}
	}

	uint32 scaleBits = 0u;
	memcpy( &scaleBits, &boundsScale, sizeof( uint32 ) );

	uint64 h = ( uint64 )( uint32 )entityNumber * 0x9e3779b97f4a7c15ULL;
	h ^= ( uint64 )aasIdx * 0xbf58476d1ce4e5b9ULL;
	h = ( h ^ ( h >> 30 ) ) * 0xbf58476d1ce4e5b9ULL;
	h ^= ( ( uint64 )( uint32 )areaFlags << 32 ) | ( uint64 )scaleBits;
	h = ( h ^ ( h >> 27 ) ) * 0x94d049bb133111ebULL;
	h = h ^ ( h >> 31 );

	const uint32 idx = ( uint32 )( h & ( uint64 )( AI_AREA_MEMO_SLOTS - 1 ) );
	aiSharedAreaMemoSlot_t& entry = actorAreaMemo[idx];
	const uint32 rev = aas->GetAreaStateRev();

	if( entry.entityNumber == entityNumber &&
		entry.slot.aas == aas &&
		entry.slot.areaFlags == areaFlags &&
		entry.slot.aasRev == rev &&
		memcmp( &entry.slot.boundsScale, &boundsScale, sizeof( float ) ) == 0 &&
		memcmp( static_cast<const void*>( &entry.slot.origin ), static_cast<const void*>( &pos ), sizeof( idVec3 ) ) == 0 )
	{
#if !defined( ID_RETAIL )
		if( ai_cacheCurrentAreaVerify.GetBool() )
		{
			const idBounds bounds = computeScaledBounds();
			const int liveArea = aas->PointReachableAreaNum( pos, bounds, areaFlags );
			if( liveArea != entry.slot.areaNum )
			{
				areaMemoVerifyMismatches++;
				common->Error( "ai_cacheCurrentAreaVerify: shared memo mismatch for ent %d (cached=%d, live=%d, rev=%u)",
					entityNumber, entry.slot.areaNum, liveArea, rev );
			}
		}
#endif
		areaMemoHits++;
		return entry.slot.areaNum;
	}

	const idBounds bounds = computeScaledBounds();
	const int areaNum = aas->PointReachableAreaNum( pos, bounds, areaFlags );
	entry.entityNumber = entityNumber;
	entry.pad = 0;
	entry.slot.aas = aas;
	memcpy( static_cast<void*>( &entry.slot.origin ), static_cast<const void*>( &pos ), sizeof( idVec3 ) );
	memcpy( &entry.slot.boundsScale, &boundsScale, sizeof( float ) );
	entry.slot.areaFlags = areaFlags;
	entry.slot.aasRev = rev;
	entry.slot.reserved = 0;
	entry.slot.areaNum = areaNum;
	areaMemoMisses++;
	return areaNum;
}
