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

#ifndef __GAME_H__
#define __GAME_H__

/*
===============================================================================

	Public game interface with methods to run the game.

===============================================================================
*/

// default scripts
#define SCRIPT_DEFAULTDEFS			"script/doom_defs.script"
#define SCRIPT_DEFAULT				"script/doom_main.script"
#define SCRIPT_DEFAULTFUNC			"doom_main"

struct gameReturn_t
{

	gameReturn_t() :
		sessionCommand( "" ),       // SRS - Explicitly init sessionCommand otherwise can be optimized out and skipped with gcc or Apple clang
		syncNextGameFrame( false ),
		vibrationLow( 0 ),
		vibrationHigh( 0 )
	{

	}

	char		sessionCommand[MAX_STRING_CHARS];	// "map", "disconnect", "victory", etc
	bool		syncNextGameFrame;					// used when cinematics are skipped to prevent session from simulating several game frames to
	// keep the game time in sync with real time
	int			vibrationLow;
	int			vibrationHigh;
};

#define TIME_GROUP1		0
#define TIME_GROUP2		1

//puncho start - ai-harness (plans/ai-harness/00-PLAN.md §2.2, §2.5, §2.6). The three blocks live in the
// game interface, not Game_local.h, so framework/Console.cpp can draw them without naming a d3xp type.

// Host-side minion tic census (plans/ai-harness/00-PLAN.md §2.2). Zeroed at the top of the think
// loop in idGameLocal::RunFrame; idAI::Think keeps its own difference in lastThinkStats. Timers are
// microseconds and run only while ai_profile is set; counts always run. Never replicated or saved.
// Every field is an int: Think and RunAIStats subtract and sum the block as an int array.
struct aiTicStats_t
{
	// timers (ai_profile)
	int		usThink;				// Minions::Think, the envelope
	int		usPerceive;				// Minions::Decide::Perceive
	int		usScript;				// Minions::Decide::Script
	int		usMove;					// Minions::Move
	int		usMovePath;				// Minions::Move::Path (GetMovePos, contains Path::Requests)
	int		usMoveAvoid;			// Minions::Move::Avoid
	int		usMovePhysics;			// Minions::Move::Physics (contains Anim::Controllers)
	int		usPath;					// Path::Requests (PathToGoal, wherever it is called from)
	int		usAnimUpdate;			// Anim::Update
	int		usAnimCtl;				// Anim::Controllers
	// counts (always on)
	int		thinks;					// Think bodies that ran (past CheckDormant and ai_think), the TH_PHYSICS-only branch included
	int		moveTics;				// *Move calls with a moving command
	int		pathRequests;			// PathToGoal calls
	int		pathFailed;				// PathToGoal calls that returned false
	int		nearestGoal;			// idAASLocal::FindNearestGoal calls (combat only)
	int		routeQueries;			// idAASLocal::RouteToGoalArea calls, the nested ones inside WalkPathToGoal included
	int		pathQueued;				// 0 until a path queue exists: every request is served inside the caller's think; WP-R3 owns it (D3)
	int		pathAgeMaxMs;			// 0 until then; WP-R3: the oldest request served this tic. A maximum, not additive: once filled,
									// the per-AI delta and the per-second sum of it are meaningless
	int		areaLookups;			// idAASLocal::PointReachableAreaNum (idAI's wrapper and AI_pathing's direct call)
	int		walkPathValid;			// idAASLocal::WalkPathValid, the ones inside WalkPathToGoal included
	int		losTraces;				// idActor::CanSee
	int		scriptInstr;			// statements executed by idInterpreter::Execute (all threads)
	int		enemyWalks;				// entities visited by Event_FindEnemyAI
	int		obstacleQueries;		// FindPathAroundObstacles calls
	int		clipTranslations;		// idClip statistics, by difference over the think loop
	int		clipContents;
	int		clipContacts;
	int		clipGathers;			// new idClip counters (measure-plan §2.1)
	int		clipGatherCandidates;
	int		clipTrmQueries;
	//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md): the obstacle-avoidance split and its counts; appended
	// after the WP-R0 block so the CSV and the summarizer keep their column order
	int		usAvoidGather;			// Minions::Move::Avoid::Gather: GetObstacles, the AAS wall edges included
	int		usAvoidTree;			// Minions::Move::Avoid::Tree: BuildPathTree and PrunePathTree
	int		usAvoidOptimal;			// Minions::Move::Avoid::Optimal: FindOptimalPath
	int		avoidCandidates;		// clip models ClipModelsTouchingBounds listed for GetObstacles
	int		avoidObstacles;			// actor and moveable outlines built, the ai_avoidMaxActors cut applied
	int		avoidWallEdges;			// AAS wall-edge obstacles added
	int		avoidTrees;				// FindPathAroundObstacles calls that built a tree over obstacles (GetObstacles > 0)
	int		avoidSkipped;			// CheckObstacleAvoidance calls answered from the cached plan (ai_avoidPeriod, ai_avoidTiers)
	int		avoidBlocked;			// full plans that ended in a MOVE_STATUS_BLOCKED_BY_* status
	int		avoidActorsDropped;		// actor obstacles dropped by the ai_avoidMaxActors cap
	int		usAvoidWalls;			// Minions::Move::Avoid::Walls: the AAS wall-edge quads, inside usAvoidGather (WP-A2)
	int		avoidTruncated;			// plans where the obstacle array cut actors or walls (WP-A4: 64 slots are the walls')
	int		avoidHeld;				// skipped tics whose held plan status was not MOVING (WP-A1: the status is held with the plan)
	int		clipGroupSkipped;		// clip candidates dropped by the collision group in the think loop (WP-A3)
	int		usGrid;					// Minions::Crowd::Grid: BuildNeighborGrid after the think loop, outside usThink (WP-A5)
	int		sepPairs;				// neighbour pairs inside the separation ring (WP-A5)
	int		sepSteered;				// monsters whose heading the separation bent this tic (WP-A5)
	int		sepCorrections;			// overlap corrections applied this tic, ai_sepBudget at most (WP-A5)
	int		flowSteps;				// monsters steered by a flow field this tic, no string-pulling and no plan (WP-A6)
	int		flowCellsBuilt;			// flow field cells filled this tic, one RouteToGoalArea each (WP-A6)
	int		flowFieldsOpened;		// flow field slots taken for a new goal area this tic (WP-A6)
	int		flowPromoted;			// stuck followers promoted to one stock plan this tic (WP-A6)
	int		roleFollowers;			// thinking monsters whose role is follower (WP-A7)
	//puncho end
	//puncho start - ai-combat (plans/ai-combat/00-PLAN.md §2.4): the combat loop's events, appended after WP-A7 so the CSV
	// keeps its column order. Every one is a ++ at the event; the only per-think test is noEnemy's else branch in idAI::Think
	int		attacksMelee;			// idAI::AttackMelee calls: melee swings (the melee frame command), hit or miss
	int		attacksMissile;			// idAI::LaunchProjectile calls: one per launch whatever num_projectiles says
	int		attacksCharge;			// idAI::BeginAttack calls: the leap's attackBegin (frame command or event) and Event_ChargeAttack
	int		projectilesAlive;		// idProjectile::Think calls: live projectiles this tic, the players' included
	int		damageEvents;			// idActor::Damage with an idAI victim and damage > 0: hits landed on monsters
	int		friendlyDamage;			// of those, from an idActor of the victim's team other than itself; must be 0
	int		painEvents;				// idAI::Pain that set AI_PAIN: an interrupted attack
	int		deaths;					// idAI::Killed, once per death (past the AI_DEAD test); a gib is that death
	int		ragdollsActive;			// idPhysics_AF::Evaluate past the at-rest test: articulated figures simulated this tic
	int		enemyChanges;			// idAI::SetEnemy with a different, non-NULL enemy; the first acquisition (from none) included
	int		enemyLost;				// idAI::ClearEnemy with an enemy set: EnemyDead, the script's clearEnemy, the monster's own death
	int		noEnemy;				// thinking monsters, not dead, without an enemy
	int		canHitTraces;			// Event_CanHitEnemy / CanHitEnemyFromAnim / CanHitEnemyFromJoint calls that reached their traces
	int		attackPosSearches;		// idAI::MoveToAttackPosition searches (FindNearestGoal)
	int		coverSearches;			// idAI::MoveToCover searches (FindNearestGoal)
	int		usCombatTraces;			// Minions::Decide::CombatTraces: idActor::CanSee's trace and the canHit* traces (ai_profile)
	//puncho end
	//puncho start - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md §3.10): the shooter tokens, appended after
	// usCombatTraces so the CSV keeps its column order
	int		usShooterTokens;		// Minions::Combat::Tokens: idAI::AssignShooterTokens after the think loop, outside usThink like usGrid (ai_profile)
	int		shooterCandidates;		// monsters the pass ranked this tic
	int		shooterHolders;			// tokens held after the pass, every pool (read by the next tic)
	int		shooterGrants;			// tokens the pass handed to a monster that did not hold one: the churn
	int		shooterYields;			// holders the pass let go because a failed test put them on the decision clock
	int		shooterExpired;			// holders the pass let go because they stopped asking
	int		shooterDenied;			// canHitEnemyFromAnim calls ShooterMayTest refused for want of a token (no trace, no GetAnim)
	int		shooterTests;			// Event_CanHitEnemyFromAnim tests that reached their traces, always counted; part of canHitTraces
	int		shooterSniperAsks;		// sniper calls ShooterMayTest saw past the touching test, with the tokens on
	int		dormTests;
	int		dormAsleep;
	int		dormClosedOff;
	int		dormFar;
	int		dormUnseen;
	int		dormWakes;
	int		dormSleeps;
	int		dormDeferred;
	int		dormForced;
	int		dormViolations;
	int		awakeNear2k;
	int		awakeNear4k;
	int		awakeNear8k;
	int		awakeFar;
	int		dormCatchUps;
	//puncho end
	//puncho - P0: appended diagnostics; the five extra aggregate ints are director-approved
	int		avoidDue, avoidEnrolled, avoidHits, avoidMisses, avoidUnenrolled;
	//puncho start - P2b.2.6 (plans/map-graph/stages/S2b-2-entity-tables.md §8): the phase block, appended after the
	// dormancy counts so the CSV keeps its column order
	int		usPhaseSense;			// the phase block's ThinkSense calls (ai_profile); under ai_thinkPhases usThink is the four phases' sum
	int		usPhaseDecide;			// its ThinkDecide calls, each member's pain clear included (ai_profile)
	int		usPhaseMove;			// its ThinkMove calls (ai_profile)
	int		usPhasePresent;			// its ThinkPresent calls (ai_profile)
	int		phasedMonsters;			// members phase 0 found awake: the monsters that ran the four phases this tic
	int		phaseLateJoins;			// phased rows the walk thought whole after the block: joined during it, or a member's slot reused
	//puncho end
	// MP-E1: AI LOD tiers, per-tic budget cap, urgent overrides, and mandatory force-run
	int		lodTier0;				// MP-E1: awake AI assigned Tier 0 (full rate)
	int		lodTier1;				// MP-E1: awake AI assigned Tier 1 (mid rate)
	int		lodTier2;				// MP-E1: awake AI assigned Tier 2 (far/unseen rate)
	int		lodSkipped;				// MP-E1: awake AI skipped this tic (HOT_SKIP)
	int		lodForced;				// MP-E1: awake AI force-run by ai_lodForceRunMs deadline
	int		lodUrgent;				// MP-E1: awake AI promoted by urgent override
	int		lodBudgetDeferred;		// MP-E1: due non-urgent AI deferred by per-tic budget cap
};
//puncho start - ai-combat: the block is summed and differenced as an int array (idAI::Think, RunAIStats); the count keeps a
// member of another size out, a float of the same size still needs the reader's eye (an X-macro list would close that)
#define AI_TIC_STAT_INTS	111	//puncho - 93, P0: the avoidance counts' 5, P2b.2.6: the phase block's 6, MP-E1: the LOD counts' 7
compile_time_assert( sizeof( aiTicStats_t ) == AI_TIC_STAT_INTS * sizeof( int ) );
//puncho end

// The idAI share of the last snapshot idGameLocal::ServerWriteSnapshot wrote (§2.6). Written on the
// main thread between game frames, copied into aiHudStats_t at the top of the next tic.
struct snapStats_t
{
	int		objects;				// entities added to the snapshot
	int		minionObjects;			// of those, idAI
	int		minionBytes;			// their message bytes
	int		usWrite;				// the whole entity loop
	int		usMinion;				// the idAI iterations, accumulated in clock ticks and read once
	int		sequence;				// snapshots written; 0 until the first
};

// MAP sampling never allocates; caller owns this snapshot.
struct mapGameStats_t
{
	int entities, activeEntities, nonReplicated, cmModels, skipStatics;
	int skipStaticsCap;	//puncho - P2b.1.6: net_maxSkipReplicatedStatics (0 = no cap), so the framework reads no game cvar
	uint64 pvsBytes;
	int pvsMilliseconds;
	unsigned int clipTrans, clipRot, clipMotion, clipContents, clipContacts, clipGathers, clipCandidates, clipRmt, clipUs;
	unsigned int allocGameTic;
	int entityHighWater, spawnStaticsSkipped;
	int64 entityRefused, aasCacheBytes, aasCacheEvictions, aasTravelSaturated;
	int budgetLive[4], budgetEvicted[4], budgetRefused[4];
	int recordMaps, recordEntries, recordCreated, recordBytes, recordDropped, corpseLive, corpseEvicted;
	unsigned int recordCommitUs, recordApplyUs;
	unsigned int dungeonTransitions, dungeonRefused, dungeonInhibited, dungeonPrefetches;
	//puncho - P0: appended, never saved or networked
	int avoidDue, avoidEnrolled, avoidHits, avoidMisses, avoidUnenrolled;
	uint32 concurrencyUsTic, concurrencyUsThink, concurrencyUsEvents;
	int cmModelsCap;	//puncho - R1.3: collisionModelManager->GetMaxModels(), the MAP row's cm denominator, 0 when cleared; appended, never saved or sent
	int eventHighWater, eventCapacity, eventPassHighWater;	//puncho - R1.1: idEvent's H, MAX_EVENTS and P for the MAP alloc row; appended, never saved or sent
	int entityCapacity, nonReplicatedCapacity;	//puncho - R4.1: MAX_GENTITIES and the size of the non-replicated range, the MAP game row's denominators; appended, never saved or sent
};

// The last tic's record for the com_showFPS 3 window, the aistats: line and the CSV (§2.5). POD on
// purpose (the worst AI's name is a fixed char array) so the block copies with memcpy.
struct aiHudStats_t
{
	aiTicStats_t	tic;					// the whole tic
	aiTicStats_t	worst;					// the one idAI with the largest usThink this tic
	char			worstName[ 32 ];
	snapStats_t		snap;					// the last snapshot written
	int				usThinkMax128;			// peak tic usThink over the last 128 tics
	int				ents;					// entities in the think loop
	int				usTic;					// timer_think + timer_events, the engine's own whole-tic figure
	int				squads;					// ai-avoidance (WP-A7): ai_squad markers read from the map, and how many a script pinned
	int				squadsPinned;
};
//puncho end

//puncho start - version rule (MP-A0, MD13): what a joiner sends in RELIABLE_LOADING_DONE and the host compares
// (idLobby::VerifyPeerContent). Each category covers a table the network code addresses by number, and is its own
// CRC32 so a refusal names what differs. The message is the load id, the CONTENT_DIGEST_COUNT global longs, the
// layer count as a byte, then LAYER_DIGEST_COUNT longs per content layer, base first: changing either list changes the
// wire format and bumps BUILD_NUMBER.
//puncho start - P0-m9 (plans/phase1/02-FIXES.md): each list is X( row, name ) and makes both its enum and the names a
// refusal prints (idLobby::VerifyPeerContent), so the two cannot drift apart
#define CONTENT_DIGEST_LIST( X ) \
	X( CONTENT_DIGEST_CLASSES,		"classes" )			/* idClass type names in typeNum order: snapshot entities cross as a typeNum */ \
	X( CONTENT_DIGEST_MAP_GEOMETRY,	"mapGeometry" )		/* idMapFile::GetGeometryCRC, the value the .cm and .aas files are validated against */ \
	X( CONTENT_DIGEST_MAP_ENTITIES,	"map entities" )	/* idMapFile::GetEntitiesCRC: every map entity's key/values, _extra_ents.map merged */ \
	X( CONTENT_DIGEST_SCRIPT_IMAGE,	"script image" )	/* idProgram::CalculateChecksum: the compiled program, whatever compiled it (a console script included) */ \
	X( CONTENT_DIGEST_WORLD, "world" ) \
	X( CONTENT_DIGEST_RENDER_WORLD, "render world" )

// the rows of one content layer (idFileSystem::GetNumLayers), so a refusal names the layer too
#define LAYER_DIGEST_LIST( X ) \
	X( LAYER_DIGEST_ENTITYDEFS,		"entityDefs" )		/* the explicit decls whose winning file the layer serves: index, name and text CRC */ \
	X( LAYER_DIGEST_MATERIALS,		"materials" ) \
	X( LAYER_DIGEST_SKINS,			"skins" ) \
	X( LAYER_DIGEST_SOUNDS,			"sounds" ) \
	X( LAYER_DIGEST_FX,				"fx" ) \
	X( LAYER_DIGEST_SCRIPT,			"script" )			/* idProgram::GetLayerChecksums: the source files the compiler read from the layer */ \
	X( LAYER_DIGEST_MAP_ENTITIES,	"map entities" )	/* idMapFile::GetLayerEntitiesCRC: the map file the layer serves and its _extra_ents.map */

#define DIGEST_ROW_ENUM( row, name )	row,
#define DIGEST_ROW_NAME( row, name )	name,

enum contentDigest_t
{
	CONTENT_DIGEST_LIST( DIGEST_ROW_ENUM )
	CONTENT_DIGEST_COUNT
};

enum layerDigest_t
{
	LAYER_DIGEST_LIST( DIGEST_ROW_ENUM )
	LAYER_DIGEST_COUNT
};
//puncho end

struct contentDigests_t
{
	unsigned int	global[ CONTENT_DIGEST_COUNT ];
	int				numLayers;
	unsigned int	layers[ MAX_MOD_LAYERS + 1 ][ LAYER_DIGEST_COUNT ];
};

// the bytes after the load id for numLayers layers (sys_session_local.cpp asserts the largest fits a packet)
#define CONTENT_DIGESTS_WIRE_SIZE( numLayers )	( CONTENT_DIGEST_COUNT * 4 + 1 + ( numLayers ) * LAYER_DIGEST_COUNT * 4 )
//puncho end

//puncho start - P2b.2.3b: one schema row's spawn side (C6, K1), as CLASS_SCHEMA_KEYS (gamesys/Schema.h) builds it for a
// class's list; the FGD exporter reads a class's rows through idGame::GetSchemaKeys
enum schemaKeyType_t
{
	SCHEMA_KEY_NONE		= 0,	// no FGD value: the row's type takes no key
	SCHEMA_KEY_INTEGER	= 1,
	SCHEMA_KEY_FLOAT	= 2,
	SCHEMA_KEY_BOOL		= 3,
	SCHEMA_KEY_STRING	= 4
};

struct schemaKey_t
{
	const char* 	field;			// the row's name
	const char* 	key;			// the spawnArg, NULL for a row without one
	const char* 	defaultValue;	// the spawn value when the key is absent, NULL for the constructor's
	const char* 	editor;			// the FGD text, NULL for none
	int				type;			// schemaKeyType_t
};
//puncho end

class idGame
{
public:
	virtual						~idGame() {}

	// Initialize the game for the first time.
	virtual void				Init() = 0;

	// Shut down the entire game.
	virtual void				Shutdown() = 0;

	// Sets the serverinfo at map loads and when it changes.
	virtual void				SetServerInfo( const idDict& serverInfo ) = 0;

	// Gets the serverinfo, common calls this before saving the game
	virtual const idDict& 		GetServerInfo() = 0;

	// Interpolated server time
	virtual void				SetServerGameTimeMs( const int time ) = 0;

	// Interpolated server time
	virtual int					GetServerGameTimeMs() const = 0;

	virtual int					GetSSEndTime() const  = 0;
	virtual int					GetSSStartTime() const = 0;

	// common calls this before moving the single player game to a new level.
	virtual const idDict& 		GetPersistentPlayerInfo( int clientNum ) = 0;
	virtual int GetPlayerOrigins( idVec3* origins, int maxOrigins ) const
	{
		return 0;
	}

	// common calls this right before a new level is loaded.
	virtual void				SetPersistentPlayerInfo( int clientNum, const idDict& playerInfo ) = 0;

	// Loads a map and spawns all the entities.
	virtual void				InitFromNewMap( const char* mapName, idRenderWorld* renderWorld, idSoundWorld* soundWorld, int gameMode, int randseed ) = 0;

	// Loads a map from a savegame file.
	virtual bool				InitFromSaveGame( const char* mapName, idRenderWorld* renderWorld, idSoundWorld* soundWorld, idFile* saveGameFile, idFile* stringTableFile, int saveGameVersion ) = 0;

	// Saves the current game state, common may have written some data to the file already.
	//puncho - P2b.1.10k: false when the string table, or the stream's blocks flushed so far, are past their limits
	// (idSaveGame::Close), nothing fatal; true is not "fits": common tests the final compressed length after Finish.
	//puncho - R7.7 (E-HALO-21): also false, before anything is written, while the console's script command has compiled code into the map
	// storeBytes and objectBytes are the world store's and the objects' uncompressed bytes, for common's refusal line
	virtual bool				SaveGame( idFile* saveGameFile, idFile* stringTableFile, int& storeBytes, int& objectBytes ) = 0;

	// Pulls the current player location from the game information
	virtual void				GetSaveGameDetails( idSaveGameDetails& gameDetails ) = 0;

	// Shut down the current map.
	virtual void				MapShutdown() = 0;

	// Caches media referenced from in key/value pairs in the given dictionary.
	virtual void				CacheDictionaryMedia( const idDict* dict ) = 0;

	virtual void				Preload( const idPreloadManifest& manifest ) = 0;

	// Runs a game frame, may return a session command for level changing, etc
	virtual void				RunFrame( idUserCmdMgr& cmdMgr, gameReturn_t& gameReturn ) = 0;

	// Makes rendering and sound system calls to display for a given clientNum.
	virtual bool				Draw( int clientNum ) = 0;

	//puncho start - ai-harness: the last tic's AI census for the com_showFPS 3 window; NULL on a client or with g_aiStats 0
	virtual const aiHudStats_t*	GetAIStats() const = 0;
	virtual void GetMapStats( mapGameStats_t& stats ) const = 0;
	virtual void FinishMapTicStats() = 0;
	virtual int64 GetWorldTime() const = 0;
	virtual void SetWorldTimeBase( int64 base ) = 0;
	//puncho end

	virtual bool				HandlePlayerGuiEvent( const sysEvent_t* ev ) = 0;

	// Writes a snapshot of the server game state.
	virtual void				ServerWriteSnapshot( idSnapShot& ss ) = 0;

	//puncho start - R6.2: called right after the session was handed the snapshot ServerWriteSnapshot wrote. Bit p + 1
	// of acceptedMask is set for every peer p whose session took it as its next snapshot to send; a peer still
	// sending an older one has no bit
	virtual void				ServerSnapshotAccepted( uint32 acceptedMask ) = 0;
	//puncho end

	// Processes a reliable message
	virtual void				ProcessReliableMessage( int clientNum, int type, const idBitMsg& msg ) = 0;

	virtual void				SetInterpolation( const float fraction, const int serverGameMS, const int ssStartTime, const int ssEndTime ) = 0;

	// Reads a snapshot and updates the client game state.
	virtual void				ClientReadSnapshot( const idSnapShot& ss ) = 0;

	// Runs prediction on entities at the client.
	virtual void				ClientRunFrame( idUserCmdMgr& cmdMgr, bool lastPredictFrame, gameReturn_t& ret ) = 0;

	//puncho start - version rule (MP-A0): fills every contentDigest_t, and every layerDigest_t of each content layer, for
	// the loaded map. The session calls it once a map load has finished: on a joiner to send them, on the host to compare
	// them
	virtual void				GetContentDigests( contentDigests_t& digests ) const = 0;
	virtual void ClearMapTransition()
	{
	}
	virtual bool IsMapTransitionActive() const
	{
		return false;
	}
	//puncho - P2b.1.6: net_refuseMapWithPeers, read by idCommonLocal::ProcessGameReturn on the main thread
	virtual bool RefusesMapWithPeers() const = 0;
	virtual void BroadcastMapTransition( unsigned short sequence, const char* map )
	{
	}
	virtual bool ReceiveMapTransition( int type, const idBitMsg& msg )
	{
		return false;
	}
	virtual int WriteMatchGameData( const char* mapName, byte* out, int max ) = 0;
	virtual void SetMatchGameData( const byte* data, int size ) = 0;
	//puncho end

	// Used to manage divergent time-lines
	virtual int					GetTimeGroupTime( int timeGroup ) = 0;

	// Returns a list of available multiplayer game modes
	virtual int					GetMPGameModes( const char** * gameModes, const char** * gameModesDisplay ) = 0;

	// Returns a summary of stats for a given client
	virtual void				GetClientStats( int clientNum, char* data, const int len ) = 0;

	virtual bool				IsInGame() const = 0;

	// Get the player entity number for a network peer.
	virtual int					MapPeerToClient( int peer ) const = 0;

	// Get the player entity number of the local player.
	virtual int					GetLocalClientNum() const = 0;

	// compute an angle offset to be applied to the given client's aim
	virtual void				GetAimAssistAngles( idAngles& angles ) = 0;
	virtual float				GetAimAssistSensitivity() = 0;

	// Release the mouse when the PDA is open
	virtual bool				IsPDAOpen() const = 0;
	virtual bool				IsPlayerChatting() const = 0;

	// Creates leaderboards for each map/mode defined.
	virtual void				Leaderboards_Init() = 0;
	virtual void				Leaderboards_Shutdown() = 0;

	// MAIN MENU FUNCTIONS
	virtual bool				InhibitControls() = 0;
	virtual void				Shell_Init( const char* filename, idSoundWorld* sw ) = 0;
	virtual void				Shell_Cleanup() = 0;
	virtual void				Shell_CreateMenu( bool inGame ) = 0;
	virtual void				Shell_ClosePause() = 0;
	virtual void				Shell_Show( bool show ) = 0;
	virtual bool				Shell_IsActive() const = 0;
	virtual bool				Shell_HandleGuiEvent( const sysEvent_t* sev ) = 0;
	virtual void				Shell_Render() = 0;
	virtual void				Shell_ResetMenu() = 0;
	virtual void				Shell_SyncWithSession() = 0;
	virtual void				Shell_UpdateSavedGames() = 0;
	virtual void				Shell_SetCanContinue( bool valid ) = 0;
	virtual void				Shell_UpdateClientCountdown( int countdown ) = 0;
	virtual void				Shell_UpdateLeaderboard( const idLeaderboardCallback* callback ) = 0;
	virtual void				Shell_SetGameComplete() = 0;
	virtual bool				SkipCinematicScene() = 0;
	virtual bool				CheckInCinematic() = 0;

	//puncho - P2b.2.3b: every schema row of spawnclass's chain, the root class's first, each class's in list order;
	// false when no class has that name
	virtual bool				GetSchemaKeys( const char* spawnclass, idList<const schemaKey_t*>& keys ) const = 0;
};

extern idGame* 					game;


/*
===============================================================================

	Public game interface with methods for in-game editing.

===============================================================================
*/

typedef struct
{
	idSoundEmitter* 			referenceSound;	// this is the interface to the sound system, created
	// with idSoundWorld::AllocSoundEmitter() when needed
	idVec3						origin;
	int							listenerId;		// SSF_PRIVATE_SOUND only plays if == listenerId from PlaceListener
	// no spatialization will be performed if == listenerID
	const idSoundShader* 		shader;			// this really shouldn't be here, it is a holdover from single channel behavior
	float						diversity;		// 0.0 to 1.0 value used to select which
	// samples in a multi-sample list from the shader are used
	bool						waitfortrigger;	// don't start it at spawn time
	soundShaderParms_t			parms;			// override volume, flags, etc
} refSound_t;

enum
{
	TEST_PARTICLE_MODEL = 0,
	TEST_PARTICLE_IMPACT,
	TEST_PARTICLE_MUZZLE,
	TEST_PARTICLE_FLIGHT,
	TEST_PARTICLE_SELECTED
};

class idEntity;
class idMD5Anim;

#if defined( USE_SOUND_MIXER )
//puncho - DLE3b (R-DLE-3): the sound editor's speaker selection: the world epoch the handle was minted
// in and the spawn id of a live idSound (generation << GENTITYNUM_BITS | slot, as in idEntityPtr); the
// editor never keeps an entity pointer, and 0/0 is no speaker
struct dleSpeakerHandle_t
{
	unsigned int	worldEpoch;
	int				spawnId;
};

//puncho - DLE r2 (AXDLEB-9, -11): one saved speaker as the replaced map file now holds it, frozen at the replace so a
// reconcile or its retry never reads the draft: an append's every pair in file order, or an update's written keys
struct dleMapCommit_t
{
	bool			append;			// the block was appended as the file's last entity
	int				ordinal;		// its entity number in the file, and so in the loaded map
	idStr			classname;
	idStr			name;			// "" for an unnamed block
	idVec3			fromOrigin;		// an update's block origin before the write, its identity in the loaded map
	idDict			keys;			// "" deletes a key (an update only)
};

//puncho - DLE6 (R-DLE-8): a speaker's distance inputs as the game holds them, read in the game tic for the inspector's RAW
// query and its channel acquire; metres and engine dB, 0 absent
struct dleSpeakerDistance_t
{
	idSoundWorld*	world;			// the game's sound world
	idSoundEmitter*	emitter;		// the speaker's emitter, NULL while it has none (then RAW only, and no SPEAKER edit)
	float			legacyMinM;		// the effective stock pair: the speaker's s_mindistance/s_maxdistance, else the shader's
	float			legacyMaxM;
	float			speakerM;		// the installed s_energy
	float			shaderM;		// the shader's energy keyword
	float			volumeDb;		// the installed s_volume, 0 Inherit
	float			shaderDb;		// the shader's own dB
	bool			bypass;			// global: unity at any distance
	idVec3			origin;			// the sound's origin, for the listener's distance
	idStr			definition;		// the shader's canonical name, "" for none
};
#endif

// FIXME: this interface needs to be reworked but it properly separates code for the time being
class idGameEdit
{
public:
	virtual						~idGameEdit() {}

	// These are the canonical idDict to parameter parsing routines used by both the game and tools.
	virtual void				ParseSpawnArgsToRenderLight( const idDict* args, renderLight_t* renderLight );
	virtual void				ParseSpawnArgsToRenderEntity( const idDict* args, renderEntity_t* renderEntity, const idDeclEntityDef* def = NULL );
	virtual void				ParseSpawnArgsToRenderEnvprobe( const idDict* args, renderEnvironmentProbe_t* renderEnvprobe ); // RB
	virtual void				ParseSpawnArgsToRefSound( const idDict* args, refSound_t* refSound );

	// Animation system calls for non-game based skeletal rendering.
	virtual idRenderModel* 		ANIM_GetModelFromEntityDef( const char* classname );
	virtual const idVec3&		ANIM_GetModelOffsetFromEntityDef( const char* classname );
	virtual idRenderModel* 		ANIM_GetModelFromEntityDef( const idDict* args );
	virtual idRenderModel* 		ANIM_GetModelFromName( const char* modelName );
	virtual const idMD5Anim* 	ANIM_GetAnimFromEntityDef( const char* classname, const char* animname );
	virtual int					ANIM_GetNumAnimsFromEntityDef( const idDict* args );
	virtual const char* 		ANIM_GetAnimNameFromEntityDef( const idDict* args, int animNum );
	virtual const idMD5Anim* 	ANIM_GetAnim( const char* fileName );
	virtual int					ANIM_GetLength( const idMD5Anim* anim );
	virtual int					ANIM_GetNumFrames( const idMD5Anim* anim );
	virtual void				ANIM_CreateAnimFrame( const idRenderModel* model, const idMD5Anim* anim, int numJoints, idJointMat* frame, int time, const idVec3& offset, bool remove_origin_offset );
	virtual idRenderModel* 		ANIM_CreateMeshForAnim( idRenderModel* model, const char* classname, const char* animname, int frame, bool remove_origin_offset );

	// Articulated Figure calls for AF editor and Radiant.
	virtual bool				AF_SpawnEntity( const char* fileName );
	virtual void				AF_UpdateEntities( const char* fileName );
	virtual void				AF_UndoChanges();
	virtual idRenderModel* 		AF_CreateMesh( const idDict& args, idVec3& meshOrigin, idMat3& meshAxis, bool& poseIsSet );


	// Entity selection.
	virtual void				ClearEntitySelection();
	virtual int					GetSelectedEntities( idEntity* list[], int max );
	virtual void				AddSelectedEntity( idEntity* ent );

	// Selection methods
	virtual void				TriggerSelected();

	// Entity defs and spawning.
	virtual const idDict* 		FindEntityDefDict( const char* name, bool makeDefault = true ) const;
	virtual void				SpawnEntityDef( const idDict& args, idEntity** ent );
	virtual idEntity* 			FindEntity( const char* name ) const;
	virtual const char* 		GetUniqueEntityName( const char* classname ) const;

	// Entity methods.
	virtual void				EntityGetOrigin( idEntity* ent, idVec3& org ) const;
	virtual void				EntityGetAxis( idEntity* ent, idMat3& axis ) const;
	virtual void				EntitySetOrigin( idEntity* ent, const idVec3& org );
	virtual void				EntitySetAxis( idEntity* ent, const idMat3& axis );
	virtual void				EntityTranslate( idEntity* ent, const idVec3& org );
	virtual const idDict* 		EntityGetSpawnArgs( idEntity* ent ) const;
	virtual void				EntityUpdateChangeableSpawnArgs( idEntity* ent, const idDict* dict );
	virtual void				EntityChangeSpawnArgs( idEntity* ent, const idDict* newArgs );
	virtual void				EntityUpdateVisuals( idEntity* ent );
	virtual void				EntitySetModel( idEntity* ent, const char* val );
	virtual void				EntityStopSound( idEntity* ent );
	virtual void				EntityDelete( idEntity* ent );
	virtual void				EntitySetColor( idEntity* ent, const idVec3 color );

	// Player methods.
	virtual bool				PlayerIsValid() const;
	virtual void				PlayerGetOrigin( idVec3& org ) const;
	virtual void				PlayerGetAxis( idMat3& axis ) const;
	virtual void				PlayerGetViewAngles( idAngles& angles ) const;
	virtual void				PlayerGetEyePosition( idVec3& org ) const;
	virtual bool				PlayerGetRenderView( renderView_t& rv ) const;

	// In game map editing support.
	virtual const idDict* 		MapGetEntityDict( const char* name ) const;
	virtual void				MapSave( const char* path = NULL ) const;
	virtual void				MapSetEntityKeyVal( const char* name, const char* key, const char* val ) const ;
	virtual void				MapCopyDictToEntity( const char* name, const idDict* dict ) const;
	virtual void				MapCopyDictToEntityAtOrigin( const idVec3& org, const idDict* dict ) const;
	virtual int					MapGetUniqueMatchingKeyVals( const char* key, const char* list[], const int max ) const;
	virtual void				MapAddEntity( const idDict* dict ) const;
	virtual int					MapGetEntitiesMatchingClassWithString( const char* classname, const char* match, const char* list[], const int max ) const;
	virtual void				MapRemoveEntity( const char* name ) const;
	virtual void				MapEntityTranslate( const char* name, const idVec3& v ) const;

	// light editor easy mode; appended so the existing vtable order is unchanged
	virtual bool				EditEntitySelectFromView();
	virtual bool				PlayerTraceFromEye( float maxDist, idEntity* ignore, idVec3& hitPoint, idVec3& hitNormal ) const;
	virtual int					MapFindEntityAtOrigin( const idVec3& origin, const char* classname ) const;
	virtual void				MapCopyDictToEntityByIndex( int index, const idDict* dict ) const;
	virtual const char* 		MapGetFileName() const;
	virtual bool				MapIsGLTF() const;
	//puncho - P1-m3: the map file as the game loaded it, merged patches and their log included, NULL with no map; never parses
	virtual const idMapFile*	MapGetLoadedFile() const;
	// V7: the render light def of a light entity, -1 for any other entity ( the light editor's Fog tab asks the renderer
	// which fog draws it )
	virtual qhandle_t			EntityGetLightDefHandle( const idEntity* ent ) const;

#if defined( USE_SOUND_MIXER )
	//puncho - DLE3b (R-DLE-3): the sound editor's typed-handle bridge, appended so the existing vtable
	// order is unchanged: mint, resolve and pick a speaker by world epoch and spawn id, never by pointer
	virtual bool				MakeSpeakerHandle( idEntity* candidate, dleSpeakerHandle_t& out ) const;
	virtual idEntity*			ResolveSpeaker( const dleSpeakerHandle_t& h ) const;
	virtual bool				PickSpeakerFromView( dleSpeakerHandle_t& out ) const;
	//puncho - DLE3f (R-DLE-3): apply the caller-owned key diffs to the resolved speaker, then forward
	// the playback action to it
	virtual bool				EditSpeakerPlayback( const dleSpeakerHandle_t& h, const idDict* keyDiffs, int action );
	//puncho - DLE3c (R-DLE-3): the panel's speaker list: every registered live idSound that MakeSpeakerHandle
	// accepts, its handle and runtime name into the caller's arrays of max, and the count written back
	virtual int					ListSpeakers( dleSpeakerHandle_t* handles, idStr* names, int max ) const;
	//puncho - DLE r2 (AXDLEB-13): the speaker's playback now: a voice of its own playing, a repeat posted
	virtual bool				GetSpeakerPlayback( const dleSpeakerHandle_t& h, bool& playing, bool& timerOn ) const;
	//puncho - DLE r2 (AXDLEB-13): a discard's restore: the changed keys (re-read only when given), then the captured
	// voice and repeat; the listener identity is kept
	virtual bool				RestoreSpeakerPlayback( const dleSpeakerHandle_t& h, const idDict* keyDiffs, bool playing, bool timerOn );
	//puncho - DLE r2 (AXDLEB-2, -9, -11): the frozen record reconciled into the loaded map without a parse and the live
	// speaker's spawn origin published
	//puncho - DLE r4 (DR-611): an appended speaker is bound to no world-store row: the file holds it, and gameplay saves
	// are refused until the map loads again
	virtual bool				MapCommitSpeaker( const dleMapCommit_t& commit, const dleSpeakerHandle_t& h, idStr& why );
	//puncho - DLE r3 (AXDLEBR-1): the limits a save checks before its rename; appended last in the guarded block (DR-586)
	//puncho - DLE r4 (DR-611): the file's own only: an append's ordinal within the map's 65535 entities (the world-store
	// row, slot and reservation checks went with the binding)
	virtual bool				MapPreflightSpeaker( const dleSpeakerHandle_t& h, bool append, idStr& why ) const;
	//puncho - DLE6 (R-DLE-8): the resolved speaker's distance inputs; false when the handle does not resolve
	//puncho - DLE6 (R-DLE-9): its reach and dB keys changed live ('keys': s_energy and s_volume, "" removes one): the keys
	// and refSound staged, the SPEAKER edit sent only for a bound emitter, both installed only on true, so the loop keeps
	// its sample and clock; false changes nothing and says why. Appended last in the guarded block (DR-586)
	virtual bool				GetSpeakerDistance( const dleSpeakerHandle_t& h, dleSpeakerDistance_t& out ) const;
	virtual bool				EditSpeakerDistance( const dleSpeakerHandle_t& h, const idDict& keys, idStr& why );
	// Appended last in the mixer-guarded block (DR-586): pick a speaker along an arbitrary mouse-cursor ray (zero FindSound calls)
	virtual bool				PickSpeakerFromRay( const idVec3& origin, const idVec3& dir, dleSpeakerHandle_t& out ) const;
#endif

};

extern idGameEdit* 				gameEdit;


/*
===============================================================================

	Game API.

===============================================================================
*/

const int GAME_API_VERSION		= 26; // v26: Console Wave 2 (DR-586): idCmdSystem structured completion/metadata virtuals & idCommandLink flags/completer; idCVarSystem structured query/sort/value-completion virtuals; idDeclManager::GetDeclNameByIndex (pre-USE_SOUND_MIXER); idFileSystem::GetSearchPathGeneration (pre-USE_SOUND_MIXER); v25: Render+Containers+DoD: idCommon::IsRenderBridge, idRenderWorld virtuals (PrepareModelTrace, ModelTraceReadOnly, PBR status, wounds, worldSplats, external bridge), idRenderModel::AsStaticModel const/non-const, srfTriangles_t::particleStripFrames, renderEntity_t RE_FLAG_PBR_STATUS/RE_FLAG_PROJECTILE; v24: WP-SMF3: idFileSystem removes GetResourceCacheEntry; WP-SMF2: idFileSystem removes OpenExplicitPakFile & UsingZipFiles; WP-CQ4: idCollisionModelManager / idRenderWorld parallel collision additions; WP-SMF1: idFileSystem::UsingSmfFiles, UsingResourceBuild, GetPackSortKey, ReadFilePrefix; WP-F1: renderEntity_t 360 B (poseSortKey, poseVersionPtr, poseVersion); renderer join v0001.3w: idGameEdit::EntityGetLightDefHandle; renderEntity_t noGlow, bloomStyle; renderLight_t noGlow, fogEmissionBias, fogEdge; R6.2: idGame::ServerSnapshotAccepted; R4.1: mapGameStats_t (idGame::GetMapStats) appends entityCapacity, nonReplicatedCapacity; steam-audio merged: idSoundWorld::LoadMapAcoustics, FreeMapAcoustics, ListenerCut virtual, idRenderWorld::GetMapCompileId virtual, loadPhase_t appends LOAD_ACOUSTICS; the GitHub line merged (v0001.3e, AAS-router): mapGameStats_t appends avoidDue, avoidEnrolled, avoidHits, avoidMisses, avoidUnenrolled, concurrencyUsTic, concurrencyUsThink, concurrencyUsEvents; idFile::FlushChecked virtual; renderLight_t holds emitter in place of mathLight; R1: idCollisionModelManager::LoadModel bool + out handle, GetMaxModels; mapGameStats_t (idGame::GetMapStats) appends cmModelsCap, eventHighWater, eventCapacity, eventPassHighWater; P2b stage 2: GetSchemaKeys; stage 1: GetLevelKeep, RefusesMapWithPeers, FormatMapRows virtual, LoadPhase slot, skipStaticsCap, IsResident, IsSampleResident, bool SaveGame; stage 0: idCommon::LoadSpanAdd/LoadSpanName, idFileSystem::GetReadUs/GetThreadReadBytes

typedef struct
{

	int							version;				// API version
	idSys* 						sys;					// non-portable system services
	idCommon* 					common;					// common
	idCmdSystem* 				cmdSystem;				// console command system
	idCVarSystem* 				cvarSystem;				// console variable system
	idFileSystem* 				fileSystem;				// file system
	idRenderSystem* 			renderSystem;			// render system
	idSoundSystem* 				soundSystem;			// sound system
	idRenderModelManager* 		renderModelManager;		// render model manager
	idUserInterfaceManager* 	uiManager;				// user interface manager
	idDeclManager* 				declManager;			// declaration manager
	idAASFileManager* 			AASFileManager;			// AAS file manager
	idCollisionModelManager* 	collisionModelManager;	// collision model manager

} gameImport_t;

typedef struct
{

	int							version;				// API version
	idGame* 					game;					// interface to run the game
	idGameEdit* 				gameEdit;				// interface for in-game editing

} gameExport_t;

extern "C" {
	typedef gameExport_t* ( *GetGameAPI_t )( gameImport_t* import );
}

#endif /* !__GAME_H__ */
