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
const int BUILD_NUMBER_SAVE_VERSION_SUNKJOLT = 1437; // SJ2: sunkJolt rigid-body save state (saves from 1433..1436 still load)
const int BUILD_NUMBER_SAVE_VERSION_RAGDOLL = 1438; // R0/R1: idPhysics_AF calmTime + Jolt MotionProperties mSleepProfile/mActiveTime (saves from 1433..1437 still load)
const int BUILD_NUMBER_SAVE_VERSION_DESTRUCT = 1439; // SJ4-A: func_destruct, idDestructPiece, fluid apertures & compound masks (saves from 1433..1438 still load)
const int BUILD_NUMBER_SAVE_VERSION_FLUID = 1440; // SJ4-B: 16u layered fluids, connected water bodies, reactions, fuel fire & ceiling gas (saves from 1433..1439 still load)
const int BUILD_NUMBER_SAVE_VERSION_CONTAINER = 1441; // SJ4-C: idFluidContainer slosh/spill/fill, puzzle triggers & spill parcels (saves from 1433..1440 still load)
const int BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 = 1442; // SJ4-R: Jolt v5 buoyancy sleep state, adapter fluid wake state & surface-fuel persistence (saves from 1433..1441 still load)
const int BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V6 = 1443; // SJ4-R2: compact <=512B AF MP snapshots, idAF savedSJBackend & func_destruct sourceHash64 save parity (saves from 1433..1442 still load)
const int BUILD_NUMBER = BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V6;
const int BUILD_NUMBER_MINOR = 0;

//puncho start - DL3g (R-DL-5): the mixer build's save wire, MD13 as WP-DL applies it. The distance law's tagged sound
// records (DL3r) are marked by BUILD_NUMBER_SAVE_VERSION_MIXER_TAG over an unchanged BUILD_NUMBER, so the off build keeps
// its number and its bytes, and its "> BUILD_NUMBER" gates refuse a tagged save before the first record. A wire is the
// details' saveVersion and the stream's version: bits 0 to 15 its base build, bit 30 the tag, bits 16 to 29 no tag this
// build knows, bit 31 never set
#if defined( USE_SOUND_MIXER )
const int BUILD_NUMBER_SAVE_VERSION_MIXER_TAG = 1 << 30;
//puncho - DL8b1 (AXDL5BR-1, DR-621): the tagged records' second revision, only with the tag: each sound world emitter
// record carries its emitter's creation, relative to the oldest saved (snd_world.cpp), so a load keeps the law's order
// of equal voices. A tag alone is the first revision, read in slot order; a mixer build before this one refuses bit 29
const int BUILD_NUMBER_SAVE_VERSION_MIXER_BIRTHS = 1 << 29;
//puncho - DL8b2 r2 (AXDL8B2-1): the tagged records' third revision, only over the second (the tag and bit 29): each sound
// world channel record ends with its playback phase at the saved sound time and the pitch in force there (snd_world.cpp,
// snd_distance.h's SndDistancePhase_Saved), so a load keeps every pitch change before the save. A mixer build before
// this one refuses bit 28 as unknown, as one before DL8b1 refuses bit 29
const int BUILD_NUMBER_SAVE_VERSION_MIXER_PHASES = 1 << 28;
const int SAVE_WIRE_BASE_MASK = 0xffff;
static_assert( BUILD_NUMBER <= SAVE_WIRE_BASE_MASK, "a base build must fit below the wire's tag bits" );
// the one switch: false until DL3r lands both codecs (refSound's and the sound world's); then every production gate
// accepts the tag and CurrentSaveWire writes it, in the same build
//puncho - DL3r (R-DL-5): both codecs are in (idSaveGame::WriteRefSound, idSoundWorldLocal::WriteToSaveGame, their readers)
const bool SAVE_WIRE_TAGGED_CODECS_READY = true;
// a tagged record's soundShaderFlags carry these over SSF_* (bits 0 to 11; snd_world.cpp checks): bit 30 says a raw
// energy float follows soundClass (refSound, a world emitter, a channel); a channel's bits 27 to 29 are its explicit
// volume, near and max (SND_DISTANCE_FIELD_* << 27), set for equal values too. A reader strips them all
const int SAVE_WIRE_FLAG_ENERGY = 1 << 30;
const int SAVE_WIRE_EXPLICIT_SHIFT = 27;
const int SAVE_WIRE_FLAGS = SAVE_WIRE_FLAG_ENERGY | ( 7 << SAVE_WIRE_EXPLICIT_SHIFT );
// what GetSaveVersion gives for a refused wire: above every base, so each existing "> BUILD_NUMBER" gate refuses it
const int SAVE_WIRE_REFUSED = 0x7fffffff;

enum saveWireClass_t
{
	SAVE_WIRE_UNTAGGED = 0,	// a base from BUILD_NUMBER_SAVE_VERSION_ENTITY_BITS_15 to BUILD_NUMBER: the legacy records
	SAVE_WIRE_TAGGED,		// the mixer tag over such a base: the tagged records
	SAVE_WIRE_OLD,			// a base below BUILD_NUMBER_SAVE_VERSION_ENTITY_BITS_15, none (0) included
	SAVE_WIRE_FUTURE,		// a base above BUILD_NUMBER
	SAVE_WIRE_UNKNOWN,		// any bit from 16 to 29 (DL8b1: but 29 over the tag; DL8b2 r2: and 28 over both)
	SAVE_WIRE_NEGATIVE		// bit 31
};

// pure and blind to the switch, so a tag decodes in isolation: the wire's class, its base when untagged or tagged, else 0
inline saveWireClass_t SaveWire_Classify( const int wire, int& base )
{
	base = 0;
	if( wire < 0 )
	{
		return SAVE_WIRE_NEGATIVE;
	}
	//puncho - DL8b1 (AXDL5BR-1): bit 29 is known over the tag only
	const int known = ( ( wire & BUILD_NUMBER_SAVE_VERSION_MIXER_TAG ) != 0 ) ? BUILD_NUMBER_SAVE_VERSION_MIXER_BIRTHS : 0;
	//puncho - DL8b2 r2 (AXDL8B2-1): and bit 28 over the tag and bit 29 only (the tag and bit 28 alone: unknown)
	const int knownPhases = ( ( wire & known ) != 0 ) ? BUILD_NUMBER_SAVE_VERSION_MIXER_PHASES : 0;
	if( ( wire & ~( BUILD_NUMBER_SAVE_VERSION_MIXER_TAG | known | knownPhases | SAVE_WIRE_BASE_MASK ) ) != 0 )
	{
		return SAVE_WIRE_UNKNOWN;
	}
	const int wireBase = wire & SAVE_WIRE_BASE_MASK;
	if( wireBase < BUILD_NUMBER_SAVE_VERSION_ENTITY_BITS_15 )
	{
		return SAVE_WIRE_OLD;
	}
	if( wireBase > BUILD_NUMBER )
	{
		return SAVE_WIRE_FUTURE;
	}
	base = wireBase;
	return ( ( wire & BUILD_NUMBER_SAVE_VERSION_MIXER_TAG ) != 0 ) ? SAVE_WIRE_TAGGED : SAVE_WIRE_UNTAGGED;
}

// the refusals' words (Common's CheckSaveLayers and the game's direct loader)
inline const char* SaveWire_ClassName( const saveWireClass_t wireClass )
{
	static const char* const names[] = { "untagged", "tagged", "old", "future", "unknown", "negative" };
	return ( wireClass >= SAVE_WIRE_UNTAGGED && wireClass <= SAVE_WIRE_NEGATIVE ) ? names[wireClass] : "?";
}

// every production gate's test: an untagged wire, or a tagged one once the codecs are ready
inline bool SaveWire_Accepted( const saveWireClass_t wireClass )
{
	return ( wireClass == SAVE_WIRE_UNTAGGED ) || ( wireClass == SAVE_WIRE_TAGGED && SAVE_WIRE_TAGGED_CODECS_READY );
}

// idSaveGameDetails::GetSaveVersion's value: an accepted wire's base, else SAVE_WIRE_REFUSED
inline int SaveWire_Base( const int wire )
{
	int base;
	return SaveWire_Accepted( SaveWire_Classify( wire, base ) ) ? base : SAVE_WIRE_REFUSED;
}

//puncho - DL3r (R-DL-5): the records' layout a wire reads and writes; the tagged one only for an accepted tag
inline bool SaveWire_TaggedRecords( const int wire )
{
	int base;
	const saveWireClass_t wireClass = SaveWire_Classify( wire, base );
	return wireClass == SAVE_WIRE_TAGGED && SaveWire_Accepted( wireClass );
}

//puncho - DL8b1 (AXDL5BR-1): the tagged records of the second revision: each emitter record's relative creation
inline bool SaveWire_Births( const int wire )
{
	return SaveWire_TaggedRecords( wire ) && ( wire & BUILD_NUMBER_SAVE_VERSION_MIXER_BIRTHS ) != 0;
}

//puncho - DL8b2 r2 (AXDL8B2-1): the tagged records of the third revision (the births too): each channel record's phase
inline bool SaveWire_Phases( const int wire )
{
	return SaveWire_Births( wire ) && ( wire & BUILD_NUMBER_SAVE_VERSION_MIXER_PHASES ) != 0;
}

// the wire this build writes, as the details' saveVersion and as the stream's version
//puncho - DL8b1 (AXDL5BR-1): the tag's second revision (bit 29) with it
//puncho - DL8b2 r2 (AXDL8B2-1): and its third (bit 28)
inline int CurrentSaveWire()
{
	return SAVE_WIRE_TAGGED_CODECS_READY ? ( BUILD_NUMBER_SAVE_VERSION_MIXER_TAG | BUILD_NUMBER_SAVE_VERSION_MIXER_BIRTHS |
			BUILD_NUMBER_SAVE_VERSION_MIXER_PHASES | BUILD_NUMBER ) : BUILD_NUMBER;
}
#endif
//puncho end
