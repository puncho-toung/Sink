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

#if defined( _DEBUG )
	#define	BUILD_DEBUG	"-debug"
#else
	#define	BUILD_DEBUG "-release"
#endif

/*
All game cvars should be defined here.
*/

struct gameVersion_s {
	gameVersion_s() { idStr::snPrintf( string, sizeof( string ), "%s.%d%s %s %s %s", ENGINE_VERSION, BUILD_NUMBER, BUILD_DEBUG, BUILD_STRING, ID__DATE__, ID__TIME__ ); }
	char	string[256];
} gameVersion;


// noset vars
idCVar gamename(					"gamename",					GAME_VERSION,	CVAR_GAME | CVAR_ROM, "" );
idCVar gamedate(					"gamedate",					__DATE__,		CVAR_GAME | CVAR_ROM, "" );

idCVar si_map(						"si_map",					"-1",			CVAR_GAME | CVAR_SERVERINFO | CVAR_ARCHIVE | CVAR_INTEGER, "default map choice for profile" );
idCVar si_mode(						"si_mode",					"-1",			CVAR_GAME | CVAR_SERVERINFO | CVAR_ARCHIVE | CVAR_INTEGER, "default mode choice for profile", -1, GAME_COUNT - 1 );
idCVar si_fragLimit(				"si_fragLimit",				"10",			CVAR_GAME | CVAR_SERVERINFO | CVAR_ARCHIVE | CVAR_INTEGER, "frag limit", 1, MP_PLAYER_MAXFRAGS );
idCVar si_timeLimit(				"si_timeLimit",				"10",			CVAR_GAME | CVAR_SERVERINFO | CVAR_ARCHIVE | CVAR_INTEGER, "time limit in minutes", 0, 60 );
idCVar si_teamDamage(				"si_teamDamage",			"0",			CVAR_GAME | CVAR_SERVERINFO | CVAR_ARCHIVE | CVAR_BOOL, "enable team damage" );
idCVar si_spectators(				"si_spectators",			"1",			CVAR_GAME | CVAR_SERVERINFO | CVAR_ARCHIVE | CVAR_BOOL, "allow spectators or require all clients to play" );

//idCVar si_pointLimit(				"si_pointlimit",			"8",			CVAR_GAME | CVAR_SERVERINFO | CVAR_ARCHIVE | CVAR_INTEGER, "team points limit to win in CTF" );
idCVar si_flagDropTimeLimit(		"si_flagDropTimeLimit",		"30",			CVAR_GAME | CVAR_SERVERINFO | CVAR_ARCHIVE | CVAR_INTEGER, "seconds before a dropped CTF flag is returned" );
idCVar si_midnight(                 "si_midnight",              "0",            CVAR_GAME | CVAR_INTEGER | CVAR_SERVERINFO, "Start the game up in midnight CTF (completely dark)" );

// change anytime vars
idCVar developer(					"developer",				"0",			CVAR_GAME | CVAR_BOOL, "" );

idCVar g_cinematic(					"g_cinematic",				"1",			CVAR_GAME | CVAR_BOOL, "skips updating entities that aren't marked 'cinematic' '1' during cinematics" );
idCVar g_cinematicMaxSkipTime(		"g_cinematicMaxSkipTime",	"600",			CVAR_GAME | CVAR_FLOAT, "# of seconds to allow game to run when skipping cinematic.  prevents lock-up when cinematic doesn't end.", 0, 3600 );

idCVar g_muzzleFlash(				"g_muzzleFlash",			"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "show muzzle flashes" );
idCVar g_projectileLights(			"g_projectileLights",		"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "show dynamic lights on projectiles" );
idCVar g_dynamicEmitterLights(		"g_dynamicEmitterLights",	"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "use dynamic shadow-casting emitter lights for flashlight, muzzle flashes, projectiles, and FX" );
idCVar g_flashlightOpticalPattern(	"g_flashlightOpticalPattern", "1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "enable procedural optical lens rings and reflector pattern on the flashlight emitter" );
idCVar g_projectileMinLightRadius(	"g_projectileMinLightRadius", "128",		CVAR_GAME | CVAR_ARCHIVE | CVAR_FLOAT, "minimum emission radius (world units) for light-emitting projectiles", 0.0f, 512.0f );
idCVar g_projectileLightScale(		"g_projectileLightScale",	"3.0",			CVAR_GAME | CVAR_ARCHIVE | CVAR_FLOAT, "intensity multiplier for dynamic projectile flight and explosion emitter lights", 0.0f, 32.0f );
idCVar g_projectileMaxShadows(		"g_projectileMaxShadows",	"3",			CVAR_GAME | CVAR_ARCHIVE | CVAR_INTEGER, "maximum simultaneous dynamic projectile emitters that cast shadow maps (closest/brightest win; remainder stay unshadowed)", 0, 32 );
idCVar g_dynamicBounceVpls(			"g_dynamicBounceVpls",		"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "enable dynamic bounced-light VPL emitters from flashlight, projectiles, and explosions" );
idCVar g_bounceVplMax(				"g_bounceVplMax",			"6",			CVAR_GAME | CVAR_ARCHIVE | CVAR_INTEGER, "maximum simultaneous dynamic bounce VPL emitters", 0, 16 );
idCVar g_bounceVplMaxShadows(		"g_bounceVplMaxShadows",	"2",			CVAR_GAME | CVAR_ARCHIVE | CVAR_INTEGER, "maximum dynamic bounce VPL emitters that cast shadow maps", 0, 16 );
idCVar g_bounceVplGain(				"g_bounceVplGain",			"2.8",			CVAR_GAME | CVAR_ARCHIVE | CVAR_FLOAT, "intensity multiplier for dynamic bounce VPL emitters", 0.0f, 8.0f );
idCVar g_restoreBfgEffects(		"g_restoreBfgEffects",		"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "restore removed Doom 3: BFG Edition environmental effects such as Delta X phasing" );
idCVar g_bloodEffects(				"g_bloodEffects",			"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "show blood splats, sprays and gibs" );
idCVar g_monsters(					"g_monsters",				"1",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_decals(					"g_decals",					"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "show decals such as bullet holes" );
idCVar g_knockback(					"g_knockback",				"1000",			CVAR_GAME | CVAR_INTEGER, "" );
idCVar g_skill(						"g_skill",					"1",			CVAR_GAME | CVAR_INTEGER, "" );
idCVar g_nightmare(					"g_nightmare",				"0",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "if nightmare mode is allowed" );
idCVar g_roeNightmare(				"g_roeNightmare",			"0",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "if nightmare mode is allowed for roe" );
idCVar g_leNightmare(				"g_leNightmare",			"0",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "if nightmare mode is allowed for le" );
idCVar g_gravity(					"g_gravity",		DEFAULT_GRAVITY_STRING, CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_skipFX(					"g_skipFX",					"0",			CVAR_GAME | CVAR_BOOL, "" );

idCVar g_disasm(					"g_disasm",					"0",			CVAR_GAME | CVAR_BOOL, "disassemble script into base/script/disasm.txt on the local drive when script is compiled" );
idCVar g_debugBounds(				"g_debugBounds",			"0",			CVAR_GAME | CVAR_BOOL, "checks for models with bounds > 2048" );
idCVar g_debugAnim(					"g_debugAnim",				"-1",			CVAR_GAME | CVAR_INTEGER, "displays information on which animations are playing on the specified entity number.  set to -1 to disable." );
idCVar g_debugMove(					"g_debugMove",				"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_debugDamage(				"g_debugDamage",			"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_debugWeapon(				"g_debugWeapon",			"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_debugScript(				"g_debugScript",			"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_scriptCensus(				"g_scriptCensus",			"0",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "prints script thread starts, client refusals, target activations, script triggers, spawns and radius damage, tagged S (server or single player) or C (client)" );	//puncho - map scripts on clients (P1-I2)
//puncho start - identity (P1-A2)
idCVar g_slotGenFastForward(		"g_slotGenFastForward",		"-1",			CVAR_GAME | CVAR_INTEGER | CVAR_CHEAT, "entity slot whose next spawn takes the last spawn-id generation, so the spawn after it wraps; resets to -1 once used, -1 = off" );
idCVar g_clientSpawnCensus(			"g_clientSpawnCensus",		"0",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "on a client, counts its own spawns in play by class and index range (map, replicated, non-replicated) and prints them at map shutdown" );
//puncho end
idCVar g_debugMover(				"g_debugMover",				"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_debugTriggers(				"g_debugTriggers",			"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_debugCinematic(			"g_debugCinematic",			"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_stopTime(					"g_stopTime",				"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_damageScale(				"g_damageScale",			"1",			CVAR_GAME | CVAR_FLOAT | CVAR_ARCHIVE, "scale final damage on player by this factor" );
idCVar g_armorProtection(			"g_armorProtection",		"0.3",			CVAR_GAME | CVAR_FLOAT | CVAR_ARCHIVE, "armor takes this percentage of damage" );
idCVar g_armorProtectionMP(			"g_armorProtectionMP",		"0.6",			CVAR_GAME | CVAR_FLOAT | CVAR_ARCHIVE, "armor takes this percentage of damage in mp" );
idCVar g_useDynamicProtection(		"g_useDynamicProtection",	"1",			CVAR_GAME | CVAR_BOOL | CVAR_ARCHIVE, "scale damage and armor dynamically to keep the player alive more often" );
idCVar g_healthTakeTime(			"g_healthTakeTime",			"5",			CVAR_GAME | CVAR_INTEGER | CVAR_ARCHIVE, "how often to take health in nightmare mode" );
idCVar g_healthTakeAmt(				"g_healthTakeAmt",			"5",			CVAR_GAME | CVAR_INTEGER | CVAR_ARCHIVE, "how much health to take in nightmare mode" );
idCVar g_healthTakeLimit(			"g_healthTakeLimit",		"25",			CVAR_GAME | CVAR_INTEGER | CVAR_ARCHIVE, "how low can health get taken in nightmare mode" );



idCVar g_showPVS(					"g_showPVS",				"0",			CVAR_GAME | CVAR_INTEGER, "", 0, 2 );
idCVar g_showTargets(				"g_showTargets",			"0",			CVAR_GAME | CVAR_BOOL, "draws entities and thier targets.  hidden entities are drawn grey." );
idCVar g_showTriggers(				"g_showTriggers",			"0",			CVAR_GAME | CVAR_BOOL, "draws trigger entities (orange) and thier targets (green).  disabled triggers are drawn grey." );
idCVar g_showCollisionWorld(		"g_showCollisionWorld",		"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_showCollisionModels(		"g_showCollisionModels",	"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_showCollisionTraces(		"g_showCollisionTraces",	"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_maxShowDistance(			"g_maxShowDistance",		"128",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_showEntityInfo(			"g_showEntityInfo",			"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_showviewpos(				"g_showviewpos",			"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_showcamerainfo(			"g_showcamerainfo",			"0",			CVAR_GAME | CVAR_ARCHIVE, "displays the current frame # for the camera when playing cinematics" );
idCVar g_showTestModelFrame(		"g_showTestModelFrame",		"0",			CVAR_GAME | CVAR_BOOL, "displays the current animation and frame # for testmodels" );
idCVar g_showActiveEntities(		"g_showActiveEntities",		"0",			CVAR_GAME | CVAR_BOOL, "draws boxes around thinking entities.  dormant entities (outside of pvs) are drawn yellow.  non-dormant are green." );
idCVar g_showEnemies(				"g_showEnemies",			"0",			CVAR_GAME | CVAR_BOOL, "draws boxes around monsters that have targeted the the player" );

idCVar g_frametime(					"g_frametime",				"0",			CVAR_GAME | CVAR_BOOL, "displays timing information for each game frame" );
idCVar g_timeentities(				"g_timeEntities",			"0",			CVAR_GAME | CVAR_FLOAT, "when non-zero, shows entities whose think functions exceeded the # of milliseconds specified" );

idCVar g_debugShockwave(			"g_debugShockwave",			"0",			CVAR_GAME | CVAR_BOOL, "Debug the shockwave" );

idCVar g_enableSlowmo(				"g_enableSlowmo",			"0",			CVAR_GAME | CVAR_BOOL, "for testing purposes only" );
idCVar g_slowmoStepRate(			"g_slowmoStepRate",			"0.02",			CVAR_GAME | CVAR_FLOAT, "" );

idCVar g_enablePortalSky(			"g_enablePortalSky",		"1",			CVAR_GAME | CVAR_BOOL, "enables the portal sky" );
idCVar g_testFullscreenFX(			"g_testFullscreenFX",		"-1",			CVAR_GAME | CVAR_INTEGER, "index will activate specific fx, -2 is for all on, -1 is off" );
idCVar g_testHelltimeFX(			"g_testHelltimeFX",			"-1",			CVAR_GAME | CVAR_INTEGER, "set to 0, 1, 2 to test helltime, -1 is off" );
idCVar g_testMultiplayerFX(			"g_testMultiplayerFX",		"-1",			CVAR_GAME | CVAR_INTEGER, "set to 0, 1, 2 to test multiplayer, -1 is off" );

idCVar g_moveableDamageScale(		"g_moveableDamageScale",	"0.1",			CVAR_GAME | CVAR_FLOAT, "scales damage wrt mass of object in multiplayer" );

idCVar g_testBloomIntensity(		"g_testBloomIntensity",		"-0.01",		CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_testBloomNumPasses(		"g_testBloomNumPasses",		"30",			CVAR_GAME | CVAR_INTEGER, "" );

idCVar ai_debugScript(				"ai_debugScript",			"-1",			CVAR_GAME | CVAR_INTEGER, "displays script calls for the specified monster entity number" );
idCVar ai_debugMove(				"ai_debugMove",				"0",			CVAR_GAME | CVAR_BOOL, "draws movement information for monsters" );
idCVar ai_debugTrajectory(			"ai_debugTrajectory",		"0",			CVAR_GAME | CVAR_BOOL, "draws trajectory tests for monsters" );
idCVar ai_testPredictPath(			"ai_testPredictPath",		"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar ai_showCombatNodes(			"ai_showCombatNodes",		"0",			CVAR_GAME | CVAR_BOOL, "draws attack cones for monsters" );
idCVar ai_showPaths(				"ai_showPaths",				"0",			CVAR_GAME | CVAR_BOOL, "draws path_* entities" );
idCVar ai_showObstacleAvoidance(	"ai_showObstacleAvoidance",	"0",			CVAR_GAME | CVAR_INTEGER, "draws obstacle avoidance information for monsters.  if 2, draws obstacles for player, as well", 0, 2, idCmdSystem::ArgCompletion_Integer<0,2> );
idCVar ai_blockedFailSafe(			"ai_blockedFailSafe",		"1",			CVAR_GAME | CVAR_BOOL, "enable blocked fail safe handling" );

idCVar ai_showHealth(				"ai_showHealth",			"0",			CVAR_GAME | CVAR_BOOL, "Draws the AI's health above its head" );

//puncho start - ai-harness (plans/ai-harness/00-PLAN.md §2.4): host-side measurement; none archived, synced or cheat-flagged
idCVar ai_profile(					"ai_profile",				"0",			CVAR_GAME | CVAR_INTEGER, "1 = time the idAI think buckets and open their Optick scopes; 0 = counts only" );
idCVar g_aiStats(					"g_aiStats",				"0",			CVAR_GAME | CVAR_INTEGER, "1 = AI rows in the com_showFPS 4 window; 2 = plus one aistats: console line per second and a COMBAT_KILL line per death; 3 = plus the five slowest idAI" );
idCVar ai_profileLog(				"ai_profileLog",			"",				CVAR_GAME, "file name: appends one CSV row per tic to <fs_savepath>/aiprofile/<name>.csv; empty closes the file" );
//puncho end
//puncho start - P2b.0.3 (plans/map-graph/stages/S2b-0-gates-measurements.md §6): the entity pass profile in ai_profileLog's
// appended columns; host-side measurement, not archived, synced or cheat-flagged
idCVar g_passProfile(				"g_passProfile",			"0",			CVAR_GAME | CVAR_INTEGER, "1 = time RunFrame's entity passes into ai_profileLog's pass columns, one whole tic in g_passProfileEvery entity by entity; 2 = plus L2 misses, cycles and instructions around the whole passes (Linux perf counters; falls back to 1 when they cannot open)", 0, 2 );
idCVar g_passProfileEvery(			"g_passProfileEvery",		"8",			CVAR_GAME | CVAR_INTEGER, "g_passProfile times one whole tic in this many, so a timed tic's walk, think sum and walk overhead come from the same entities", 1, 1024 );
//puncho end
//puncho start - P2b.2.1a (plans/map-graph/stages/S2b-2-entity-tables.md K3, K5, K6): the hot table (d3xp/EntityHot.h);
// latched once per tic, host-side, neither synced nor archived
idCVar g_entityTable(				"g_entityTable",			"0",			CVAR_GAME | CVAR_BOOL, "1 = keep the hot table's active mirror in the active list's order; 0 = walk the active list as stock does" );
idCVar g_entityTableVerify(			"g_entityTableVerify",		"0",			CVAR_GAME | CVAR_BOOL | CVAR_CHEAT, "compare every hot table row with its entity, and the active mirror with the list, at the end of each tic; prints the first 8 differences (listEntityTable's hotMismatch counts them all)" );
idCVar g_entityPassWalks(			"g_entityPassWalks",		"1",			CVAR_GAME | CVAR_BOOL, "with g_entityTable 1, RunFrame's think walks, RunTimeGroup2 and RunSharedThink walk the hot table's active mirror, in the active list's order; 0 = they walk the active list (bisection)" );	//puncho - P2b.2.2a
idCVar g_entityPassDormancy(		"g_entityPassDormancy",		"1",			CVAR_GAME | CVAR_BOOL, "with g_entityTable 1, RunEntityThink runs CheckDormant for the dormancy classes (idAI, idFuncSmoke, idPhantomObjects, idMover_Periodic) before their Think and does not call a sleeper's Think; 0 = each Think tests dormancy first, as stock (bisection)" );	//puncho - P2b.2.2b-i
idCVar ai_thinkPhases(				"ai_thinkPhases",			"0",			CVAR_GAME | CVAR_BOOL | CVAR_CHEAT, "with g_entityTable 1 and its mirror walks, the think walk runs every idAI as one block per tic in entity order, each phase over every monster before the next: dormancy, sense, decide (the pain flags cleared after each monster's own decide), move, present; 0 = each idAI thinks whole at its turn in the walk, as stock" );	//puncho - P2b.2.6
//puncho end
// MP-E1: AI LOD tiers, per-tic budget cap, urgent overrides, and mandatory force-run (host-side policy: not archived, not network-synced, not cheat-flagged)
idCVar ai_lod(						"ai_lod",					"1",			CVAR_GAME | CVAR_BOOL, "MP-E1: enable AI LOD tiers, per-tic budget cap, urgent overrides, and 0.25 s force-run; 0 = stock path" );
idCVar ai_lodBudgetMs(				"ai_lodBudgetMs",			"2.5",			CVAR_GAME | CVAR_FLOAT, "MP-E1: AI game-thread budget in ms per 16.67 ms frame (MD10/MQ12: scales per tic by 60/com_engineHz -> 1.25 ms/tic at 120 Hz; 0 = unlimited)", 0.0f, 16.0f );
idCVar ai_lodForceRunMs(			"ai_lodForceRunMs",			"250",			CVAR_GAME | CVAR_INTEGER, "MP-E1: mandatory force-run deadline in ms (MD10: no awake AI skips longer than this)", 16, 2000 );
idCVar ai_lodFullMax(				"ai_lodFullMax",			"60",			CVAR_GAME | CVAR_INTEGER, "MP-E1: maximum non-urgent Tier 0 full-rate (close/in-PVS) AI per tic before excess AI step down to Tier 1/2 by distance (MQ11)", 1, 512 );
idCVar ai_lodTier1Dist(				"ai_lodTier1Dist",			"1024.0",		CVAR_GAME | CVAR_FLOAT, "MP-E1: flat distance threshold for visible Tier 1 AI when ai_lodFullMax is exceeded", 64.0f, 16384.0f );
idCVar ai_lodTier1Period(			"ai_lodTier1Period",		"3",			CVAR_GAME | CVAR_INTEGER, "MP-E1: think period in tics for Tier 1 AI (clamped by ai_lodForceRunMs)", 1, 16 );
idCVar ai_lodTier2Period(			"ai_lodTier2Period",		"6",			CVAR_GAME | CVAR_INTEGER, "MP-E1: think period in tics for Tier 2 far/unseen AI (clamped by ai_lodForceRunMs)", 1, 32 );
idCVar ai_lodDeterministic(			"ai_lodDeterministic",		"1",			CVAR_GAME | CVAR_BOOL, "MP-E1: 1 = deterministic work-unit budget cap (bit-exact replays/saves); 0 = real wall-clock microsecond budget cap" );
// WP-AD1: binary min-heap event queues and intrusive per-object cancel chain (CVAR_NOCHEAT prevents MP map-change reset)
idCVar g_eventHeap(					"g_eventHeap",				"1",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD1: use binary min-heap event queues and intrusive per-object cancel chain (latched when queues are empty)" );
idCVar g_eventHeapVerify(			"g_eventHeapVerify",		"0",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD1: shadow-verify heap event queues against stock linked lists (latched with g_eventHeap; disabled in ID_RETAIL)" );
//puncho start - ai-combat (plans/ai-combat/00-PLAN.md §2.7): host-side measurement; not archived, synced or cheat-flagged
idCVar ai_benchSeed(				"ai_benchSeed",				"0",			CVAR_GAME | CVAR_INTEGER, "seed of the game's random number generator at map load in single player; 0 = stock (0); multiplayer keeps the server's seed" );
//puncho end
//puncho start - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §A, WP-C8): the decision clock; host-side policy, not
// archived, synced or cheat-flagged
idCVar ai_canHitRetryMs(			"ai_canHitRetryMs",			"150",			CVAR_GAME | CVAR_INTEGER, "after canHitEnemyFromAnim says a shot is blocked, a monster does not test again for this many ms, times the tier factor of ai_attackTierScale; a new enemy or an accepted pain ends the wait (plans/ai-combat/07-DESIGN-c8-levers.md); 0 = stock, test every tic", 0, 1000 );
idCVar ai_attackTierScale(			"ai_attackTierScale",		"1",			CVAR_GAME | CVAR_BOOL, "ai_canHitRetryMs: multiply the wait by the monster's tier, 1 when CLOSE (ai_avoidTierClose), 2 when SEEN (ai_avoidTierSeen), 4 when UNSEEN (plans/ai-combat/07-DESIGN-c8-levers.md); 0 = 1 for every tier" );
//puncho end
//puncho start - ai-combat (plans/ai-combat/07-REVIEW-c8.md M1): the box test's off switch, so an A/B has a stock; host-side policy,
// not archived, synced or cheat-flagged
idCVar ai_canHitBoxTest(			"ai_canHitBoxTest",			"1",			CVAR_GAME | CVAR_BOOL, "canHitEnemyFromAnim tests a shot against bounding boxes, so a friend's box in the arc blocks it, except for a monster whose fire_near_friends is set (plans/ai-combat/07-DESIGN-c8-levers.md §B); 0 = every monster tests against meshes, the stock test" );
//puncho end
//puncho start - ai-combat (plans/ai-combat/07-DESIGN-c8-levers.md §C, WP-C8): the accuracy lever; host-side policy, not
// archived, synced or cheat-flagged
idCVar ai_accuracyScale(			"ai_accuracyScale",			"1",			CVAR_GAME | CVAR_FLOAT, "multiplies every monster's attack_accuracy and projectile_spread (spreads in degrees) at launch, on top of the scale its ai_squad marker or def gives with the key accuracy; above 1 is less accurate, 1 = stock (plans/ai-combat/07-DESIGN-c8-levers.md)", 0.1f, 10.0f );
//puncho end
//puncho start - ai-combat (plans/ai-combat/08-PLAN-shooter-tokens.md): the shooter tokens; host-side policy, not archived,
// synced or cheat-flagged
idCVar ai_shooterTokens(			"ai_shooterTokens",			"0",			CVAR_GAME | CVAR_BOOL, "shooter tokens: a monster tests a ranged shot (canHitEnemyFromAnim) only while it holds a token; each player accepts ai_shooterTokensPlayer shooters, the nearest to it, and each team fields ai_shooterTokensTeam shooters against monsters, the nearest to their targets; a failed test passes the token on; sniper 1 (def, entity or ai_squad marker) needs none (plans/ai-combat/08-PLAN-shooter-tokens.md); 0 = off, every monster tests" );
idCVar ai_shooterTokensPlayer(		"ai_shooterTokensPlayer",	"10",			CVAR_GAME | CVAR_INTEGER, "ai_shooterTokens: shooters one player accepts at once, the nearest to it; 0 = no cap", 0, 32 );
idCVar ai_shooterTokensTeam(		"ai_shooterTokensTeam",		"8",			CVAR_GAME | CVAR_INTEGER, "ai_shooterTokens: shooters one team fields at once against monsters, the nearest to their targets; 0 = no cap", 0, 32 );
idCVar ai_shooterTokenHoldMs(		"ai_shooterTokenHoldMs",	"2000",			CVAR_GAME | CVAR_INTEGER, "ai_shooterTokens: no challenger takes a token this long after it was given; after it the nearest win", 0, 10000 );
//puncho end
//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md): the two avoidance cuts behind cvars, both off by default;
// host-side policy, none archived, synced or cheat-flagged
idCVar ai_avoidPeriod(				"ai_avoidPeriod",			"1",			CVAR_GAME | CVAR_INTEGER, "re-plan a walking monster's obstacle avoidance every N tics (phase = entity number), at once on a new order or when blocked; 1 = every tic (stock)", 1, 16 );
idCVar ai_avoidTiers(				"ai_avoidTiers",			"0",			CVAR_GAME | CVAR_BOOL, "pick the avoidance period by tier instead of ai_avoidPeriod: ai_avoidPeriodClose within 256 units of a player, ai_avoidPeriodSeen in a player's PVS within 1024, ai_avoidPeriodUnseen otherwise" );
idCVar ai_avoidPeriodClose(			"ai_avoidPeriodClose",		"2",			CVAR_GAME | CVAR_INTEGER, "ai_avoidTiers: avoidance period within 256 units of a player", 1, 16 );
idCVar ai_avoidPeriodSeen(			"ai_avoidPeriodSeen",		"4",			CVAR_GAME | CVAR_INTEGER, "ai_avoidTiers: avoidance period in a player's PVS within 1024 units", 1, 16 );
idCVar ai_avoidPeriodUnseen(			"ai_avoidPeriodUnseen",		"6",			CVAR_GAME | CVAR_INTEGER, "ai_avoidTiers: avoidance period out of every player's PVS or beyond 1024 units", 1, 16 );
idCVar ai_avoidBlockedReplan(		"ai_avoidBlockedReplan",	"2",			CVAR_GAME | CVAR_INTEGER, "with ai_avoidPeriod or ai_avoidTiers, what a blocked monster does: 0 = plans every tic while it stays blocked; 1 = plans on the tic it becomes blocked, then holds its period; 2 = keeps its period, blocked or not (default, plan D2: measured equal to 1 and the simplest)", 0, 2 );
idCVar ai_avoidTierClose(			"ai_avoidTierClose",		"256",			CVAR_GAME | CVAR_FLOAT, "ai_avoidTiers: a monster within this flat distance of any player is CLOSE", 0.0f, 8192.0f );
idCVar ai_avoidTierSeen(			"ai_avoidTierSeen",			"1024",			CVAR_GAME | CVAR_FLOAT, "ai_avoidTiers: a monster in a player's PVS within this flat distance is SEEN; beyond it or out of every PVS it is UNSEEN", 0.0f, 8192.0f );
idCVar ai_collisionGroup(			"ai_collisionGroup",		"0",			CVAR_GAME | CVAR_BOOL, "monsters of one team pass through each other and leave each other out of their obstacle avoidance (a collision group on the clip model, read at spawn: set it before the map loads); players still collide with them" );
idCVar ai_neighborGrid(				"ai_neighborGrid",			"0",			CVAR_GAME | CVAR_BOOL, "build the per-tic neighbour grid of every actor after the think loop; the obstacle avoidance takes its ai_avoidMaxActors nearest actors from it" );
idCVar ai_separation(				"ai_separation",			"0",			CVAR_GAME | CVAR_BOOL, "separation steering: a walking monster bends its heading away from the actors inside ai_sepRadius x the sum of the two radii and is pushed out of overlaps deeper than 4 units by at most ai_sepCorrect units per tic (builds the neighbour grid)" );
idCVar ai_sepRadius(				"ai_sepRadius",				"1.2",			CVAR_GAME | CVAR_FLOAT, "ai_separation: the ring a monster keeps, as a factor on the sum of its radius and the neighbour's", 1.0f, 4.0f );
idCVar ai_sepCorrect(				"ai_sepCorrect",			"2",			CVAR_GAME | CVAR_FLOAT, "ai_separation: the most units an overlap correction moves a monster per tic (through its move delta, clipped by the world)", 0.0f, 16.0f );
idCVar ai_sepBudget(				"ai_sepBudget",				"64",			CVAR_GAME | CVAR_INTEGER, "ai_separation: overlap corrections allowed per tic over every monster", 0, 1024 );
idCVar ai_flowField(				"ai_flowField",				"0",			CVAR_GAME | CVAR_INTEGER, "followers walk a flow field per goal area over the AAS routing cache instead of string-pulling and planning: 0 = off (stock); 1 = monsters whose role is follower (minion_class trash, or the ai_squad marker); 2 = every walking monster (an A/B on maps without roles)", 0, 2 );
idCVar ai_avoidMaxActors(			"ai_avoidMaxActors",		"0",			CVAR_GAME | CVAR_INTEGER, "keep only the k nearest other actors as avoidance obstacles; walls and moveables always count; 0 = all (stock)", 0, 32 );
idCVar ai_avoidHorizon(				"ai_avoidHorizon",			"0",			CVAR_GAME | CVAR_FLOAT, "a walking monster plans its obstacle avoidance against the point at most this far ahead on its line to the goal, and the search box grows by the largest spawned actor or moveable instead of 256; 0 = the full seek point and 256 (stock)", 0.0f, 4096.0f );
idCVar ai_avoidInflate(				"ai_avoidInflate",			"0",			CVAR_GAME | CVAR_FLOAT, "with ai_avoidHorizon, grow the obstacle search box by this on every side instead of the derived figure; 0 = twice the largest spawned actor or moveable plus the agent (the room to pass one of them), 256 = the stock room", 0.0f, 1024.0f );
idCVar ai_avoidWallCache(			"ai_avoidWallCache",		"1",			CVAR_GAME | CVAR_BOOL, "take the AAS wall-edge obstacles from the per-area cache; 0 = rebuild them from the wall edges on every plan (stock)" );
//puncho end
// WP-AD5: settle-triggered two-tier dynamic obstacle overlay & static prop grid
idCVar ai_dynObstacles(				"ai_dynObstacles",			"1",			CVAR_GAME | CVAR_BOOL, "WP-AD5: enable settle-triggered two-tier dynamic obstacle overlay (moveables & breakable barriers)" );
idCVar ai_dynObsSettleMs(			"ai_dynObsSettleMs",		"250",			CVAR_GAME | CVAR_INTEGER, "WP-AD5: millisecond rest dwell before a settled dynamic prop registers as an obstacle", 0, 5000 );
idCVar ai_dynObsBudgetPerTic(		"ai_dynObsBudgetPerTic",	"8",			CVAR_GAME | CVAR_INTEGER, "WP-AD5: maximum Tier-2B AAS dynamic obstacle updates processed per tic", 1, 64 );
idCVar ai_lightPropMass(			"ai_lightPropMass",			"40.0",			CVAR_GAME | CVAR_FLOAT, "WP-AD5: maximum mass for pushable small moveables classified as Tier 1 light props", 0.0f, 10000.0f );
idCVar ai_heavyPropMass(			"ai_heavyPropMass",			"200.0",		CVAR_GAME | CVAR_FLOAT, "WP-AD5: minimum mass for moveables promoted to Tier 2B AAS obstacles", 0.0f, 100000.0f );
idCVar ai_lightPropWalkthrough(		"ai_lightPropWalkthrough",	"1",			CVAR_GAME | CVAR_BOOL, "WP-AD5: skip Tier 1 light props during local obstacle avoidance so monsters walk through cans/debris" );
idCVar ai_avoidStaticProps(			"ai_avoidStaticProps",		"1",			CVAR_GAME | CVAR_BOOL, "WP-AD5: register solid static mesh props into the 64u OBB prop grid for PropRepulsion and GetObstacles avoidance" );
idCVar ai_blockedFailSafeNoEnemy(	"ai_blockedFailSafeNoEnemy","1",			CVAR_GAME | CVAR_BOOL, "WP-AD5: keep BlockedFailSafe active during non-enemy move orders and escalate stalled flow followers to OBB detour" );
// WP-AD6: General AI Navigation Toolkit (C3 exact-origin area memo & C1 tactical n-grams)
idCVar ai_cacheCurrentArea(			"ai_cacheCurrentArea",			"1",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD6 (C3): exact bitwise-origin memo for AAS PointReachableAreaNum queries" );
idCVar ai_cacheCurrentAreaVerify(	"ai_cacheCurrentAreaVerify",	"0",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD6 (C3): verify cached PointReachableAreaNum hits against live AAS queries (non-retail only)" );
idCVar ai_tacticalNgram(			"ai_tacticalNgram",				"1",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD6 (C1): update and expose player/target cluster-transition history n-grams at tic boundary" );
idCVar ai_tacticalNgramHalfLifeSec(	"ai_tacticalNgramHalfLifeSec",	"60",			CVAR_GAME | CVAR_INTEGER | CVAR_NOCHEAT, "WP-AD6 (C1): exponential half-life in seconds for tactical n-gram weights", 1, 3600 );
idCVar ai_tacticalNgramVerify(		"ai_tacticalNgramVerify",		"0",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD6 (C1): verify tactical n-gram invariants and table bounds (non-retail only)" );
// WP-AD8: SP static-prop row override
idCVar g_staticPropRows(			"g_staticPropRows",				"-1",			CVAR_GAME | CVAR_INTEGER, "WP-AD8 SP static-prop row override: -1 map key (staticPropRows), 0 off, 1 on (SaveGame refused on mismatch)" );

idCVar g_dvTime(					"g_dvTime",					"1",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_dvAmplitude(				"g_dvAmplitude",			"0.001",		CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_dvFrequency(				"g_dvFrequency",			"0.5",			CVAR_GAME | CVAR_FLOAT, "" );

idCVar g_kickTime(					"g_kickTime",				"1",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_kickAmplitude(				"g_kickAmplitude",			"0.0001",		CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_blobTime(					"g_blobTime",				"1",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_blobSize(					"g_blobSize",				"1",			CVAR_GAME | CVAR_FLOAT, "" );

idCVar g_testHealthVision(			"g_testHealthVision",		"0",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_editEntityMode(			"g_editEntityMode",			"0",			CVAR_GAME | CVAR_INTEGER,	"0 = off\n"
																											"1 = lights\n"
																											"2 = sounds\n"
																											"3 = articulated figures\n"
																											"4 = particle systems\n"
																											"5 = monsters\n"
																											"6 = entity names\n"
																											"7 = entity models", 0, 7, idCmdSystem::ArgCompletion_Integer<0,7> );
idCVar g_dragEntity(				"g_dragEntity",				"0",			CVAR_GAME | CVAR_BOOL, "allows dragging physics objects around by placing the crosshair over them and holding the fire button" );
idCVar g_dragDamping(				"g_dragDamping",			"0.5",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_dragShowSelection(			"g_dragShowSelection",		"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_dropItemRotation(			"g_dropItemRotation",		"",				CVAR_GAME, "" );

// Note: These cvars do not necessarily need to be in the shipping game. 
idCVar g_flagAttachJoint( "g_flagAttachJoint", "Chest", CVAR_GAME | CVAR_CHEAT, "player joint to attach CTF flag to" );
idCVar g_flagAttachOffsetX( "g_flagAttachOffsetX", "8", CVAR_GAME | CVAR_CHEAT, "X offset of CTF flag when carried" );
idCVar g_flagAttachOffsetY( "g_flagAttachOffsetY", "4", CVAR_GAME | CVAR_CHEAT, "Y offset of CTF flag when carried" );
idCVar g_flagAttachOffsetZ( "g_flagAttachOffsetZ", "-12", CVAR_GAME | CVAR_CHEAT, "Z offset of CTF flag when carried" );
idCVar g_flagAttachAngleX( "g_flagAttachAngleX", "90", CVAR_GAME | CVAR_CHEAT, "X angle of CTF flag when carried" );
idCVar g_flagAttachAngleY( "g_flagAttachAngleY", "25", CVAR_GAME | CVAR_CHEAT, "Y angle of CTF flag when carried" );
idCVar g_flagAttachAngleZ( "g_flagAttachAngleZ", "-90", CVAR_GAME | CVAR_CHEAT, "Z angle of CTF flag when carried" );


idCVar g_vehicleVelocity(			"g_vehicleVelocity",		"1000",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_vehicleForce(				"g_vehicleForce",			"50000",		CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_vehicleSuspensionUp(		"g_vehicleSuspensionUp",	"32",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_vehicleSuspensionDown(		"g_vehicleSuspensionDown",	"20",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_vehicleSuspensionKCompress("g_vehicleSuspensionKCompress","200",		CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_vehicleSuspensionDamping(	"g_vehicleSuspensionDamping","400",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_vehicleTireFriction(		"g_vehicleTireFriction",	"0.8",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_vehicleDebug(				"g_vehicleDebug",			"0",			CVAR_GAME | CVAR_BOOL, "" );

idCVar ik_enable(					"ik_enable",				"1",			CVAR_GAME | CVAR_BOOL, "enable IK" );
idCVar ik_debug(					"ik_debug",					"0",			CVAR_GAME | CVAR_BOOL, "show IK debug lines" );

idCVar af_useLinearTime(			"af_useLinearTime",			"1",			CVAR_GAME | CVAR_BOOL, "use linear time algorithm for tree-like structures" );
idCVar af_useImpulseFriction(		"af_useImpulseFriction",	"0",			CVAR_GAME | CVAR_BOOL, "use impulse based contact friction" );
idCVar af_useJointImpulseFriction(	"af_useJointImpulseFriction","0",			CVAR_GAME | CVAR_BOOL, "use impulse based joint friction" );
idCVar af_useSymmetry(				"af_useSymmetry",			"1",			CVAR_GAME | CVAR_BOOL, "use constraint matrix symmetry" );
idCVar af_skipSelfCollision(		"af_skipSelfCollision",		"0",			CVAR_GAME | CVAR_BOOL, "skip self collision detection" );
idCVar af_skipLimits(				"af_skipLimits",			"0",			CVAR_GAME | CVAR_BOOL, "skip joint limits" );
idCVar af_skipFriction(				"af_skipFriction",			"0",			CVAR_GAME | CVAR_BOOL, "skip friction" );
idCVar af_forceFriction(			"af_forceFriction",			"-1",			CVAR_GAME | CVAR_FLOAT, "force the given friction value" );
idCVar af_maxLinearVelocity(		"af_maxLinearVelocity",		"128",			CVAR_GAME | CVAR_FLOAT, "maximum linear velocity" );
idCVar af_maxAngularVelocity(		"af_maxAngularVelocity",	"1.57",			CVAR_GAME | CVAR_FLOAT, "maximum angular velocity" );
idCVar af_timeScale(				"af_timeScale",				"1",			CVAR_GAME | CVAR_FLOAT, "scales the time" );
idCVar af_jointFrictionScale(		"af_jointFrictionScale",	"0",			CVAR_GAME | CVAR_FLOAT, "scales the joint friction" );
idCVar af_contactFrictionScale(		"af_contactFrictionScale",	"0",			CVAR_GAME | CVAR_FLOAT, "scales the contact friction" );
idCVar af_highlightBody(			"af_highlightBody",			"",				CVAR_GAME, "name of the body to highlight" );
idCVar af_highlightConstraint(		"af_highlightConstraint",	"",				CVAR_GAME, "name of the constraint to highlight" );
idCVar af_showTimings(				"af_showTimings",			"0",			CVAR_GAME | CVAR_BOOL, "show articulated figure cpu usage" );
idCVar af_showConstraints(			"af_showConstraints",		"0",			CVAR_GAME | CVAR_BOOL, "show constraints" );
idCVar af_showConstraintNames(		"af_showConstraintNames",	"0",			CVAR_GAME | CVAR_BOOL, "show constraint names" );
idCVar af_showConstrainedBodies(	"af_showConstrainedBodies",	"0",			CVAR_GAME | CVAR_BOOL, "show the two bodies contrained by the highlighted constraint" );
idCVar af_showPrimaryOnly(			"af_showPrimaryOnly",		"0",			CVAR_GAME | CVAR_BOOL, "show primary constraints only" );
idCVar af_showTrees(				"af_showTrees",				"0",			CVAR_GAME | CVAR_BOOL, "show tree-like structures" );
idCVar af_showLimits(				"af_showLimits",			"0",			CVAR_GAME | CVAR_BOOL, "show joint limits" );
idCVar af_showBodies(				"af_showBodies",			"0",			CVAR_GAME | CVAR_BOOL, "show bodies" );
idCVar af_showBodyNames(			"af_showBodyNames",			"0",			CVAR_GAME | CVAR_BOOL, "show body names" );
idCVar af_showMass(					"af_showMass",				"0",			CVAR_GAME | CVAR_BOOL, "show the mass of each body" );
idCVar af_showTotalMass(			"af_showTotalMass",			"0",			CVAR_GAME | CVAR_BOOL, "show the total mass of each articulated figure" );
idCVar af_showInertia(				"af_showInertia",			"0",			CVAR_GAME | CVAR_BOOL, "show the inertia tensor of each body" );
idCVar af_showVelocity(				"af_showVelocity",			"0",			CVAR_GAME | CVAR_BOOL, "show the velocity of each body" );
idCVar af_showActive(				"af_showActive",			"0",			CVAR_GAME | CVAR_BOOL, "show tree-like structures of articulated figures not at rest" );
idCVar af_testSolid(				"af_testSolid",				"1",			CVAR_GAME | CVAR_BOOL, "test for bodies initially stuck in solid" );

idCVar rb_showTimings(				"rb_showTimings",			"0",			CVAR_GAME | CVAR_BOOL, "show rigid body cpu usage" );
idCVar rb_showBodies(				"rb_showBodies",			"0",			CVAR_GAME | CVAR_BOOL, "show rigid bodies" );
idCVar rb_showMass(					"rb_showMass",				"0",			CVAR_GAME | CVAR_BOOL, "show the mass of each rigid body" );
idCVar rb_showInertia(				"rb_showInertia",			"0",			CVAR_GAME | CVAR_BOOL, "show the inertia tensor of each rigid body" );
idCVar rb_showVelocity(				"rb_showVelocity",			"0",			CVAR_GAME | CVAR_BOOL, "show the velocity of each rigid body" );
idCVar rb_showActive(				"rb_showActive",			"0",			CVAR_GAME | CVAR_BOOL, "show rigid bodies that are not at rest" );

// The default values for player movement cvars are set in def/player.def
idCVar pm_jumpheight(				"pm_jumpheight",			"48",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "approximate hieght the player can jump" );
idCVar pm_stepsize(					"pm_stepsize",				"16",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "maximum height the player can step up without jumping" );
idCVar pm_crouchspeed(				"pm_crouchspeed",			"80",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "speed the player can move while crouched" );
idCVar pm_walkspeed(				"pm_walkspeed",				"140",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "speed the player can move while walking" );
idCVar pm_runspeed(					"pm_runspeed",				"220",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "speed the player can move while running" );
idCVar pm_noclipspeed(				"pm_noclipspeed",			"200",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "speed the player can move while in noclip" );
idCVar pm_spectatespeed(			"pm_spectatespeed",			"450",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "speed the player can move while spectating" );
idCVar pm_spectatebbox(				"pm_spectatebbox",			"32",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "size of the spectator bounding box" );
idCVar pm_usecylinder(				"pm_usecylinder",			"0",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_BOOL, "use a cylinder approximation instead of a bounding box for player collision detection" );
idCVar pm_minviewpitch(				"pm_minviewpitch",			"-89",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "amount player's view can look up (negative values are up)" );
idCVar pm_maxviewpitch(				"pm_maxviewpitch",			"89",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "amount player's view can look down" );
idCVar pm_stamina(					"pm_stamina",				"24",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "length of time player can run" );
idCVar pm_staminathreshold(			"pm_staminathreshold",		"45",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "when stamina drops below this value, player gradually slows to a walk" );
idCVar pm_staminarate(				"pm_staminarate",			"0.75",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "rate that player regains stamina. divide pm_stamina by this value to determine how long it takes to fully recharge." );
idCVar pm_crouchheight(				"pm_crouchheight",			"38",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "height of player's bounding box while crouched" );
idCVar pm_crouchviewheight(			"pm_crouchviewheight",		"32",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "height of player's view while crouched" );
idCVar pm_normalheight(				"pm_normalheight",			"74",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "height of player's bounding box while standing" );
idCVar pm_normalviewheight(			"pm_normalviewheight",		"68",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "height of player's view while standing" );
idCVar pm_deadheight(				"pm_deadheight",			"20",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "height of player's bounding box while dead" );
idCVar pm_deadviewheight(			"pm_deadviewheight",		"10",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "height of player's view while dead" );
idCVar pm_crouchrate(				"pm_crouchrate",			"0.87",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "time it takes for player's view to change from standing to crouching" );
idCVar pm_bboxwidth(				"pm_bboxwidth",				"32",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "x/y size of player's bounding box" );
idCVar pm_crouchbob(				"pm_crouchbob",				"0.5",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "bob much faster when crouched" );
idCVar pm_walkbob(					"pm_walkbob",				"0.3",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "bob slowly when walking" );
idCVar pm_runbob(					"pm_runbob",				"0.4",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "bob faster when running" );
idCVar pm_runpitch(					"pm_runpitch",				"0.002",		CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "" );
idCVar pm_runroll(					"pm_runroll",				"0.005",		CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "" );
idCVar pm_bobup(					"pm_bobup",					"0.005",		CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "" );
idCVar pm_bobpitch(					"pm_bobpitch",				"0.002",		CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "" );
idCVar pm_bobroll(					"pm_bobroll",				"0.002",		CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "" );
idCVar pm_thirdPersonRange(			"pm_thirdPersonRange",		"80",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "camera distance from player in 3rd person" );
idCVar pm_thirdPersonHeight(		"pm_thirdPersonHeight",		"0",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "height of camera from normal view height in 3rd person" );
idCVar pm_thirdPersonAngle(			"pm_thirdPersonAngle",		"0",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_FLOAT, "direction of camera from player in 3rd person in degrees (0 = behind player, 180 = in front)" );
idCVar pm_thirdPersonClip(			"pm_thirdPersonClip",		"1",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_BOOL, "clip third person view into world space" );
idCVar pm_thirdPerson(				"pm_thirdPerson",			"0",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_BOOL, "enables third person view" );
idCVar pm_thirdPersonDeath(			"pm_thirdPersonDeath",		"0",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_BOOL, "enables third person view when player dies" );
idCVar pm_modelView(				"pm_modelView",				"0",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_INTEGER, "draws camera from POV of player model (1 = always, 2 = when dead)", 0, 2, idCmdSystem::ArgCompletion_Integer<0,2> );
idCVar pm_airMsec(					"pm_air",					"30000",		CVAR_GAME | CVAR_NETWORKSYNC | CVAR_INTEGER, "how long in milliseconds the player can go without air before he starts taking damage" );

idCVar g_showPlayerShadow(			"g_showPlayerShadow",		"0",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "enables shadow of player model" );
idCVar g_showHud(					"g_showHud",				"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "" );
idCVar g_showProjectilePct(			"g_showProjectilePct",		"0",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "enables display of player hit percentage" );
idCVar g_showBrass(					"g_showBrass",				"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_BOOL, "enables ejected shells from weapon" );
idCVar g_gun_x(						"g_gunX",					"3",			CVAR_GAME | CVAR_ARCHIVE | CVAR_FLOAT, "" );
idCVar g_gun_y(						"g_gunY",					"0",			CVAR_GAME | CVAR_ARCHIVE | CVAR_FLOAT, "" );
idCVar g_gun_z(						"g_gunZ",					"0",			CVAR_GAME | CVAR_ARCHIVE | CVAR_FLOAT, "" );
idCVar g_gunScale(					"g_gunScale",				"1",			CVAR_GAME | CVAR_ARCHIVE | CVAR_FLOAT, "" );
idCVar g_viewNodalX(				"g_viewNodalX",				"3",			CVAR_GAME | CVAR_FLOAT, "" );
idCVar g_viewNodalZ(				"g_viewNodalZ",				"6",			CVAR_GAME | CVAR_FLOAT, "" );
// RB: fixed missing CVAR_ARCHIVE
idCVar g_fov(						"g_fov",					"80",			CVAR_GAME | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NOCHEAT, "" );
// RB end
idCVar g_skipViewEffects(			"g_skipViewEffects",		"0",			CVAR_GAME | CVAR_BOOL, "skip damage and other view effects" );
idCVar g_mpWeaponAngleScale(		"g_mpWeaponAngleScale",		"0",			CVAR_GAME | CVAR_FLOAT, "Control the weapon sway in MP" );

idCVar g_testParticle(				"g_testParticle",			"0",			CVAR_GAME | CVAR_INTEGER, "test particle visualation, set by the particle editor" );
idCVar g_testParticleName(			"g_testParticleName",		"",				CVAR_GAME, "name of the particle being tested by the particle editor" );
idCVar g_testModelRotate(			"g_testModelRotate",		"0",			CVAR_GAME, "test model rotation speed" );
idCVar g_testPostProcess(			"g_testPostProcess",		"",				CVAR_GAME, "name of material to draw over screen" );
idCVar g_testViewExposure(			"g_testViewExposure",		"0",			CVAR_GAME | CVAR_FLOAT, "test: an exposure offset in stops for the player view, as an effect of the view would set it", -10.0f, 4.0f );
idCVar g_testModelAnimate(			"g_testModelAnimate",		"0",			CVAR_GAME | CVAR_INTEGER, "test model animation,\n"
																							"0 = cycle anim with origin reset\n"
																							"1 = cycle anim with fixed origin\n"
																							"2 = cycle anim with continuous origin\n"
																							"3 = frame by frame with continuous origin\n"
																							"4 = play anim once", 0, 4, idCmdSystem::ArgCompletion_Integer<0,4> );
idCVar g_testModelBlend(			"g_testModelBlend",			"0",			CVAR_GAME | CVAR_INTEGER, "number of frames to blend" );
idCVar g_testDeath(					"g_testDeath",				"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar g_flushSave(					"g_flushSave",				"0",			CVAR_GAME | CVAR_BOOL, "1 = don't buffer file writing for save games." );

idCVar aas_test(					"aas_test",					"0",			CVAR_GAME | CVAR_INTEGER, "" );
idCVar aas_showAreas(				"aas_showAreas",			"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar aas_showPath(				"aas_showPath",				"0",			CVAR_GAME | CVAR_INTEGER, "" );
idCVar aas_showFlyPath(				"aas_showFlyPath",			"0",			CVAR_GAME | CVAR_INTEGER, "" );
idCVar aas_showWallEdges(			"aas_showWallEdges",		"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar aas_showHideArea(			"aas_showHideArea",			"0",			CVAR_GAME | CVAR_INTEGER, "" );
idCVar aas_pullPlayer(				"aas_pullPlayer",			"0",			CVAR_GAME | CVAR_INTEGER, "" );
idCVar aas_randomPullPlayer(		"aas_randomPullPlayer",		"0",			CVAR_GAME | CVAR_BOOL, "" );
idCVar aas_goalArea(				"aas_goalArea",				"0",			CVAR_GAME | CVAR_INTEGER, "" );
idCVar aas_showPushIntoArea(		"aas_showPushIntoArea",		"0",			CVAR_GAME | CVAR_BOOL, "" );

idCVar g_countDown(					"g_countDown",				"15",			CVAR_GAME | CVAR_INTEGER | CVAR_ARCHIVE, "pregame countdown in seconds", 4, 3600 );
idCVar g_gameReviewPause(			"g_gameReviewPause",		"10",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_INTEGER | CVAR_ARCHIVE, "scores review time in seconds (at end game)", 2, 3600 );
idCVar g_CTFArrows(					"g_CTFArrows",				"1",			CVAR_GAME | CVAR_NETWORKSYNC | CVAR_BOOL, "draw arrows over teammates in CTF" );

idCVar net_clientPredictGUI(		"net_clientPredictGUI",		"1",			CVAR_GAME | CVAR_BOOL, "test guis in networking without prediction" );
//puncho start - R6.1 (Game_interest.h): the host's, read at a map load. Server info cvars: the host's values go to every
// client with the match parameters before its map spawns (idGameLocal::NetInterestLatch reads them from there)
idCVar net_mapOrdinals(				"net_mapOrdinals",			"1",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT | CVAR_SERVERINFO, "the host of a multiplayer game, read at a map load: the map entity of ordinal i takes entity slot 8 + i - 1 on every machine, and run-time entities start above the map's slots" );
idCVar net_mapOrdinalHeadroom(		"net_mapOrdinalHeadroom",	"1024",			CVAR_GAME | CVAR_INTEGER | CVAR_NOCHEAT | CVAR_SERVERINFO, "the host, with net_mapOrdinals, read at a map load: replicated slots a map must leave for run-time entities, or it is refused", 0, 32502 );
//puncho end
//puncho start - R6.2, R6.3 (Game_interest.h)
idCVar net_interest(				"net_interest",				"0",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "the host, with net_mapOrdinals: each peer is sent the entities near its player; a client deletes the rest and builds them again from its map file" );
idCVar net_interestRadius(			"net_interestRadius",		"16384",		CVAR_GAME | CVAR_FLOAT | CVAR_NOCHEAT, "net_interest: a managed entity inside this distance of a peer's player and in its PVS is sent", 0.0f, 131072.0f );
idCVar net_interestHysteresis(		"net_interestHysteresis",	"1024",			CVAR_GAME | CVAR_FLOAT | CVAR_NOCHEAT, "net_interest: an entity a peer holds lingers while inside the radius plus this", 0.0f, 131072.0f );
idCVar net_interestNearRadius(		"net_interestNearRadius",	"2048",			CVAR_GAME | CVAR_FLOAT | CVAR_NOCHEAT, "net_interest: inside this distance an entity is sent whatever the PVS says", 0.0f, 131072.0f );
idCVar net_interestPVS(				"net_interestPVS",			"1",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT, "net_interest: beyond the near radius an entity must be in the player's PVS" );
idCVar net_interestLinger(			"net_interestLinger",		"20",			CVAR_GAME | CVAR_INTEGER | CVAR_NOCHEAT, "net_interest: accepted snapshots an entity a peer holds stays after it left the radius or the PVS", 0, 255 );
idCVar net_interestCreateBudget(	"net_interestCreateBudget",	"64",			CVAR_GAME | CVAR_INTEGER | CVAR_NOCHEAT, "net_interest: entity groups that may enter a peer's snapshot with one accepted snapshot", 1, 32768 );
idCVar net_eventHoldMs(				"net_eventHoldMs",			"0",			CVAR_GAME | CVAR_INTEGER | CVAR_NOCHEAT, "a client with net_mapOrdinals: server milliseconds an entity event waits for an entity that is not there yet", 0, 60000 );
idCVar net_interestStatics(			"net_interestStatics",		"1",			CVAR_GAME | CVAR_BOOL | CVAR_NOCHEAT | CVAR_SERVERINFO, "the host, with net_mapOrdinals, read at a map load (server info, as net_mapOrdinals): a map entity that is not networkSync, not bound and of no managed class is never sent; a removed one is named by the removed bits" );
//puncho end

idCVar g_grabberHoldSeconds(		"g_grabberHoldSeconds",		"3",			CVAR_GAME | CVAR_FLOAT | CVAR_CHEAT, "number of seconds to hold object" );
idCVar g_grabberEnableShake(		"g_grabberEnableShake",		"1",			CVAR_GAME | CVAR_BOOL | CVAR_CHEAT, "enable the grabber shake" );
idCVar g_grabberRandomMotion(		"g_grabberRandomMotion",	"1",			CVAR_GAME | CVAR_BOOL | CVAR_CHEAT, "enable random motion on the grabbed object" );
idCVar g_grabberHardStop(			"g_grabberHardStop",		"1",			CVAR_GAME | CVAR_BOOL | CVAR_CHEAT, "hard stops object if too fast" );
idCVar g_grabberDamping(			"g_grabberDamping",			"0.5",			CVAR_GAME | CVAR_FLOAT | CVAR_CHEAT, "damping of grabber" );

idCVar g_xp_bind_run_once(          "g_xp_bind_run_once",		"0",			CVAR_GAME | CVAR_BOOL | CVAR_ARCHIVE, "Rebind all controls once for D3XP." );

idCVar g_dormantDistance( "g_dormantDistance", "1", CVAR_GAME | CVAR_BOOL, "enable the distance tier: authored radii, or under g_dormantDistanceFirst every dormancy entity" );
idCVar g_dormantRadiusScale( "g_dormantRadiusScale", "1", CVAR_GAME | CVAR_FLOAT, "scale the dormancy radius: authored, or under g_dormantDistanceFirst the world's too" );
idCVar g_dormantWakeBudget( "g_dormantWakeBudget", "4", CVAR_GAME | CVAR_INTEGER, "nonurgent distance wakes per tic; zero unlimited" );
idCVar g_dormantWakeUrgent( "g_dormantWakeUrgent", "1024", CVAR_GAME | CVAR_FLOAT, "distance for urgent wakes" );
idCVar g_dormantWakeMaxDelay( "g_dormantWakeMaxDelay", "250", CVAR_GAME | CVAR_INTEGER, "maximum deferred wake delay in game milliseconds" );
idCVar g_dormantStats( "g_dormantStats", "0", CVAR_GAME | CVAR_BOOL, "collect keyed awake distance census" );
idCVar g_showDormancy( "g_showDormancy", "0", CVAR_GAME | CVAR_INTEGER, "1 colored bounds; 2 distance/radius labels" );
idCVar g_dormantCatchUp( "g_dormantCatchUp", "1", CVAR_GAME | CVAR_BOOL, "run authored catch-up hook after long dormant sleep" );
idCVar g_dormantCatchUpMinMs( "g_dormantCatchUpMinMs", "5000", CVAR_GAME | CVAR_INTEGER, "minimum dormant duration for catch-up" );
//puncho start - P2b.2.2b-ii (plans/map-graph/stages/S2b-2-entity-tables.md K7): distance-first dormancy on every map; host-side,
// neither synced nor archived
idCVar g_dormantDistanceFirst( "g_dormantDistanceFirst", "1", CVAR_GAME | CVAR_BOOL, "1 = sleep by distance alone, connected or not: dormant_radius, else the world radius" );
idCVar g_dormantWorldRadius( "g_dormantWorldRadius", "10240", CVAR_GAME | CVAR_FLOAT, "world dormancy radius when the worldspawn sets none (its dormant_radius 0 turns it off); read at map load" );
//puncho end
// TRACK J ( WP-J22 ): read by idMapFile::Parse by name ( idlib ), so the game, the AAS compiler and the editor's save read it alike;
// rbdmap has no such cvar and never merges a relight patch. Not archived; 0 until the run's end ( ledger ruling 6 )
idCVar g_relight( "g_relight", "1", CVAR_GAME | CVAR_BOOL, "1 = a map loads its lights as emitters from maps/<map>_relight.map ( the converted retail maps ), merged before the _extra_ents patches; read at map load. A save restores its lights as saved, so a game saved at one value and loaded at the other keeps its lights until the map loads again, and a world record drops the state of the lights the switch changed" );
// TRACK J end

// RB: new game mode vars
idCVar ng_classicFlashlight(		"ng_classicFlashlight",		"0",			CVAR_GAME | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "Classic flash light weapon" );
// RB end
