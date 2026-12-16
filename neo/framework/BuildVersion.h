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

const int BUILD_NUMBER_SAVE_VERSION_BEFORE_SKIP_CINEMATIC       = 1400;
const int BUILD_NUMBER_SAVE_VERSION_CHANGE                      = 1401;
const int BUILD_NUMBER_SAVE_VERSION_SCRIPT_CHANGES1             = 1402;
const int BUILD_NUMBER_SAVE_VERSION_LIGHT_MODELTARGET_CHANGE    = 1403;
const int BUILD_NUMBER_SAVE_VERSION_MATH_LIGHTS                 = 1404;
const int BUILD_NUMBER_SAVE_VERSION_FUNC_DECAL                  = 1405;
const int BUILD_NUMBER_SAVE_VERSION_AI_SQUAD_PINS               = 1406;	// ai-avoidance (WP-A7, audit M2): the squad pins of sys.aiSetAvoid
const int BUILD_NUMBER_SAVE_VERSION_ENTITY_BITS_14              = 1407;		// 14-bit entity index: spawn ids in saves pack 18 + 14 bits (d3xp/Game_local.h)
const int BUILD_NUMBER_SAVE_VERSION_NET_CONTENT_CHECKSUM        = 1408;	// version rule (MP-A0, MD13): RELIABLE_LOADING_DONE carries idGame::GetContentDigests
const int BUILD_NUMBER_SAVE_VERSION_NET_REFUSAL_REASON          = 1409;	// version rule (MP-A0): OOB_GOODBYE_REFUSED tells a refused peer why (idLobby::RefusePeer)
const int BUILD_NUMBER_SAVE_VERSION_SLOT_GENERATION             = 1410;	// identity (P1-A2, K13): the save holds slotGen, the per-slot spawn-id generation, where spawnCount was; older saves are refused
const int BUILD_NUMBER_SAVE_VERSION_MOD_LAYERS                  = 1411;	// MP-A5 (K44): the save details hold the mod list and per-layer decl name counts and digests; older saves are refused
const int BUILD_NUMBER_SAVE_VERSION_NET_CONTENT_GLOBAL          = 1412;	// content check, global half (P1-A3a): RELIABLE_LOADING_DONE leads with the load id and adds MAP_ENTITIES, the decl digests hash decl text, implicit decls cross through GAME_RELIABLE_MESSAGE_DECL_REMAP
const int BUILD_NUMBER_SAVE_VERSION_NET_CONTENT_LAYERS          = 1413;	// content check, per-mod half (P1-A3b): the connect message carries the mod list; RELIABLE_LOADING_DONE carries four global digests and seven per content layer
const int BUILD_NUMBER_SAVE_VERSION_DAMAGABLE_SNAPSHOT          = 1414;	// P0-m10: idDamagable (func_damagable) is networkSync and writes its break to snapshots
const int BUILD_NUMBER_SAVE_VERSION_SNAPSHOT_CLASS_DATA_BIT     = 1415;	// F4-m1: a snapshot entity's header ends with a bit saying whether its class data follows

const int BUILD_NUMBER_SAVE_VERSION_PORTAL_SNAPSHOT_OBJECTS = 1416; // P2.0.7: portal state chunk objects
const int BUILD_NUMBER_SAVE_VERSION_WORLD_CLOCK = 1417; // P2.0.8: saved unscaled world-time base

const int BUILD_NUMBER_SAVE_VERSION_COOP_TRANSITION = 1418; // ordered transition intent and held game reliables
const int BUILD_NUMBER_SAVE_VERSION_WORLD_STORE = 1419; // P2.4: counted decls and WSTO
const int BUILD_NUMBER_SAVE_VERSION_SNAP_MAP_REMOVED = 1421; // P2.4: absolute removed map-ordinal objects
const int BUILD_NUMBER_SAVE_VERSION_CORPSE = 1422; // P2.4: static corpse class, save and pose snapshot
const int BUILD_NUMBER_SAVE_VERSION_DIRECTOR = 1420; // P2.4: script director events
const int BUILD_NUMBER_SAVE_VERSION_DUNGEON_RECORD = 1423; // DREC v2 and multiple records
const int BUILD_NUMBER_SAVE_VERSION_DUNGEON_PENDING = 1423; // bounded pending effects
const int BUILD_NUMBER_SAVE_VERSION_DUNGEON_RECIPE = 1423; // load recipe, world digests, prefetch reliable
const int BUILD_NUMBER_SAVE_VERSION_MAP_RECORD_NODE = 1424; // MREC v2 separates repeated map-template nodes
const int BUILD_NUMBER_SAVE_VERSION_RECORD_BIND = 1425; // carried-created binding identity aspect
const int BUILD_NUMBER_SAVE_VERSION_CORPSE_POLICY = 1426; // corpse per-entity protected/reset flags
const int BUILD_NUMBER_SAVE_VERSION_DORMANT_WAKE = 1427; // P2 review stage 2: idEntity saves dormantWakeRequested and dormantWakeDeferredAt
const int BUILD_NUMBER_SAVE_VERSION_MAP_REMOVED_ORDINAL = 1428; // P2 review stage 4a: SNAP_MAP_REMOVED bits by map ordinal (17 chunks); MREC rows are deltas with a SHOWN aspect; AI saves may hold a <settleCorpse> event
const int BUILD_NUMBER_SAVE_VERSION_RECORD_SCHEMA = 1429; // P2b.1.2: MREC v3 on the schema R channel (RF_ masks, sections, cellId frames), WSTO v4
const int BUILD_NUMBER_SAVE_VERSION_RECORD_IDENTITY = 1430; // P2b.1.3: WorldIdentity entry (world flags, budget class and join seq, created id and time) replaces the _world*/_budgetClass spawnArgs
const int BUILD_NUMBER_SAVE_VERSION_EMITTERS = 1431; // light emitters (plans/light-emitters, G1): WriteRenderLight writes the emitter flag after the math block and the rest of the block when it is set; idLight writes emitterBroken last
const int BUILD_NUMBER_SAVE_VERSION_NO_MATH_LIGHTS = 1432; // light emitters, batch G: WriteRenderLight no longer writes the math light block; saves from 1404 to 1431 hold it, and ReadRenderLight reads and drops it
const int BUILD_NUMBER_SAVE_VERSION_ENTITY_BITS_15 = 1433; // R4.2: 15-bit entity index: spawn ids in saves pack 16 + 15 bits and the per-slot arrays hold 32768 rows (d3xp/Game_local.h); older saves are refused
const int BUILD_NUMBER_SAVE_VERSION_NET_INTEREST = 1434; // R6.4 step A: no save field changes; the multiplayer wire does (a restart serial ahead of the snapshot's game state and in the restart message) and net_mapOrdinals and net_interestStatics default to 1 (d3xp/Game_interest.h)
const int BUILD_NUMBER_SAVE_VERSION_EMIT_TEXTURE = 1435; // TRACK J ( WP-J26 ): WriteRenderLight writes the emitter block's textureMode ( emit_texture ) last in the block, as one byte; older saves read 0
const int BUILD_NUMBER_SAVE_VERSION_MEDIA_FX_VOLUMES = 1436; // MD13: idMediaVolume snapshot keys widened (shape 2b, edgeType 3b, +3 bools) and idFxVolume class added (snapshot + save); saves from 1433..1435 still load
const int BUILD_NUMBER = BUILD_NUMBER_SAVE_VERSION_MEDIA_FX_VOLUMES;
const int BUILD_NUMBER_MINOR = 0;
