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
#include "SysCmds_local.h"
#include "../Corpse.h"
#include "../FluidSystem.h"
#include "../FluidContainer.h"
#include "WorldStoreLocal.h"	//puncho - P2b.1.2: recordTest fuzz reads records as the store does
#include "../physics/Physics_SJWorld.h"
#include "../physics/Physics_SJPlayer.h"
#include "../physics/Physics_WeaponImpulse.h"
#include "../../sunkjolt/SJ_Collider.h"
#include "../ai/AAS_local.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#if defined(_WIN32)
#include <psapi.h>
#if defined(_MSC_VER)
#pragma comment( lib, "psapi.lib" )
#endif
#endif

//puncho start - P2b.2.7: the spawn probe (K12), test scaffolding
#if !defined( ID_RETAIL )
// nine significant digits tell any two floats apart, so two builds' files compare with cmp
static void SpawnRead_MoveableMinDamageVelocity( const idEntity* ent, idStr& value )
{
	value = va( "%.9g", static_cast<const idMoveable*>( ent )->MinDamageVelocity() );
}

// P2b.2.3b: the members the idMoveable pilot moves
static void SpawnRead_MoveableBrokenModel( const idEntity* ent, idStr& value )
{
	value = static_cast<const idMoveable*>( ent )->BrokenModel();
}

static void SpawnRead_MoveableDamage( const idEntity* ent, idStr& value )
{
	value = static_cast<const idMoveable*>( ent )->DamageDef();
}

static void SpawnRead_MoveableMonsterDamage( const idEntity* ent, idStr& value )
{
	value = static_cast<const idMoveable*>( ent )->MonsterDamageDef();
}

static void SpawnRead_MoveableFxCollide( const idEntity* ent, idStr& value )
{
	value = static_cast<const idMoveable*>( ent )->FxCollide();
}

static void SpawnRead_MoveableMaxDamageVelocity( const idEntity* ent, idStr& value )
{
	value = va( "%.9g", static_cast<const idMoveable*>( ent )->MaxDamageVelocity() );
}

static void SpawnRead_MoveableExplode( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idMoveable*>( ent )->Explodes() ? 1 : 0 );
}

static void SpawnRead_MoveableUnbindOnDeath( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idMoveable*>( ent )->UnbindOnDeath() ? 1 : 0 );
}

static void SpawnRead_MoveableAllowStep( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idMoveable*>( ent )->AllowStep() ? 1 : 0 );
}

static void SpawnRead_MoveableHealth( const idEntity* ent, idStr& value )
{
	value = va( "%d", ent->health );
}

// P2b.2.5a: the unsaved members batch a moves, and idItemTeam's nuggetName, an unsaved member its Spawn writes by hand
// (a pointer into spawnArgs, NULL when the key is empty)
static void SpawnRead_ItemTeamTeam( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idItemTeam*>( ent )->team );
}

static void SpawnRead_ItemTeamNuggetName( const idEntity* ent, idStr& value )
{
	const char* nuggetName = static_cast<const idItemTeam*>( ent )->NuggetName();
	value = ( nuggetName != NULL ) ? nuggetName : "";
}

static void SpawnRead_MoveableItemRepeatSmoke( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idMoveableItem*>( ent )->RepeatSmoke() ? 1 : 0 );
}

// P2b.2.5b: the unsaved members batch b moves: idEntity's dormancy trio (Restore reads it again from spawnArgs), the
// light styles (not saved) and the CTF flag trigger's team and player (the class has no Save)
static void SpawnRead_EntityDormantRadius( const idEntity* ent, idStr& value )
{
	value = va( "%.9g", ent->dormantRadius );
}

static void SpawnRead_EntityDormantHysteresis( const idEntity* ent, idStr& value )
{
	value = va( "%.9g", ent->dormantHysteresis );
}

static void SpawnRead_EntityDormantEngagedScale( const idEntity* ent, idStr& value )
{
	value = va( "%.9g", ent->dormantEngagedScale );
}

static void SpawnRead_LightLightStyle( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idLight*>( ent )->LightStyle() );
}

static void SpawnRead_LightLightStyleFrameTime( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idLight*>( ent )->LightStyleFrameTime() );
}

static void SpawnRead_TriggerFlagTeam( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idTrigger_Flag*>( ent )->Team() );
}

static void SpawnRead_TriggerFlagPlayer( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idTrigger_Flag*>( ent )->Player() ? 1 : 0 );
}

// P2b.2.5c: the unsaved member batch c moves: idAI's spawnClearMoveables (Spawn's last read)
static void SpawnRead_AISpawnClearMoveables( const idEntity* ent, idStr& value )
{
	value = va( "%d", static_cast<const idAI*>( ent )->SpawnClearMoveables() ? 1 : 0 );
}

typedef struct spawnReadProbe_s
{
	const idTypeInfo* 		type;		// the class whose Spawn writes the member; its subclasses are probed too
	const char* 			member;
	void	( *read )( const idEntity* ent, idStr& value );	// called only on an entity of type or a subclass, so it casts unchecked
} spawnReadProbe_t;

// one row per member a Spawn conversion moves, appended by each batch in a commit before its conversion, so the
// build the conversion is compared against prints the same rows; a protected member gets a const accessor in its
// class, as dumpMapState's columns do (Mover.h RecordFloor)
static const spawnReadProbe_t spawnReadProbe[] =
{
	{ &idMoveable::Type,	"minDamageVelocity",	SpawnRead_MoveableMinDamageVelocity },
	{ &idMoveable::Type,	"brokenModel",			SpawnRead_MoveableBrokenModel },
	{ &idMoveable::Type,	"damage",				SpawnRead_MoveableDamage },
	{ &idMoveable::Type,	"monsterDamage",		SpawnRead_MoveableMonsterDamage },
	{ &idMoveable::Type,	"fxCollide",			SpawnRead_MoveableFxCollide },
	{ &idMoveable::Type,	"maxDamageVelocity",	SpawnRead_MoveableMaxDamageVelocity },
	{ &idMoveable::Type,	"explode",				SpawnRead_MoveableExplode },
	{ &idMoveable::Type,	"unbindOnDeath",		SpawnRead_MoveableUnbindOnDeath },
	{ &idMoveable::Type,	"allowStep",			SpawnRead_MoveableAllowStep },
	{ &idMoveable::Type,	"health",				SpawnRead_MoveableHealth },
	{ &idItemTeam::Type,	"team",					SpawnRead_ItemTeamTeam },
	{ &idItemTeam::Type,	"nuggetName",			SpawnRead_ItemTeamNuggetName },
	{ &idMoveableItem::Type,	"repeatSmoke",		SpawnRead_MoveableItemRepeatSmoke },
	{ &idEntity::Type,		"dormantRadius",		SpawnRead_EntityDormantRadius },
	{ &idEntity::Type,		"dormantHysteresis",	SpawnRead_EntityDormantHysteresis },
	{ &idEntity::Type,		"dormantEngagedScale",	SpawnRead_EntityDormantEngagedScale },
	{ &idLight::Type,		"lightStyle",			SpawnRead_LightLightStyle },
	{ &idLight::Type,		"lightStyleFrameTime",	SpawnRead_LightLightStyleFrameTime },
	{ &idTrigger_Flag::Type,	"team",				SpawnRead_TriggerFlagTeam },
	{ &idTrigger_Flag::Type,	"player",			SpawnRead_TriggerFlagPlayer },
	{ &idAI::Type,			"spawnClearMoveables",	SpawnRead_AISpawnClearMoveables },
};
static const int NUM_SPAWN_READ_PROBES = ARRAY_COUNT( spawnReadProbe );

/*
==================
Cmd_TestSpawnRead_f

testSpawnRead <file>: in entity number order, a line "entnum class member value" for every probe row the entity's
class has. Run by two builds on one map at the same tic (gates-2b/streamtrace/run.sh --fresh), the files are equal
unless a conversion changed a spawn value.
==================
*/
void Cmd_TestSpawnRead_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: testSpawnRead <file under fs_savepath>\n" );
		return;
	}
	if( gameLocal.GameState() != GAMESTATE_ACTIVE )
	{
		gameLocal.Printf( "testSpawnRead: needs a map running\n" );
		return;
	}

	idFile* out = fileSystem->OpenFileWrite( args.Argv( 1 ) );
	if( out == NULL )
	{
		gameLocal.Printf( "testSpawnRead: FAIL: can't write %s\n", args.Argv( 1 ) );
		return;
	}

	int lines = 0;
	idStr value;
	for( int e = 0; e < gameLocal.num_entities; e++ )
	{
		const idEntity* ent = gameLocal.entities[ e ];
		if( ent == NULL )
		{
			continue;
		}
		for( int r = 0; r < NUM_SPAWN_READ_PROBES; r++ )
		{
			const spawnReadProbe_t& row = spawnReadProbe[ r ];
			if( !ent->IsType( *row.type ) )
			{
				continue;
			}
			row.read( ent, value );
			out->Printf( "%d %s %s %s\n", e, row.type->classname, row.member, value.c_str() );
			lines++;
		}
	}

	gameLocal.Printf( "testSpawnRead: %d lines from %d probe rows to %s\n", lines, NUM_SPAWN_READ_PROBES, out->GetFullPath() );
	fileSystem->CloseFile( out );
}
#endif
//puncho end

//puncho start - identity (P1-A2)
/*
==================
Cmd_TestSpawnChurn_f

testSpawnChurn [spawns] [alive]: P1-A2's churn gate. Spawns and deletes idTarget, `alive` of them
live at once, so the freed slots go round instead of one slot coming straight back. After every spawn
each live idEntityPtr must resolve to its entity, and the pointer to the entity just deleted must
resolve to nothing, the new occupant of its slot included. With g_slotGenFastForward on one of the
slots it uses, the same checks cover generation MAX_SPAWN_GENERATION and the wrap.
With a third argument `retain` (R4.1; alive must be 1) the pointer to the first entity spawned is kept for the whole
run, and the command says after how many reuses of that entity's slot the kept pointer resolved again: the alias a
wrapped generation allows, MAX_SPAWN_GENERATION reuses later. A run too short to reach it says so and is no result.
==================
*/
void Cmd_TestSpawnChurn_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( common->IsMultiplayer() )
	{
		gameLocal.Printf( "testSpawnChurn: single player only\n" );
		return;
	}

	const int spawns = ( args.Argc() > 1 ) ? atoi( args.Argv( 1 ) ) : 300000;
	const int alive = idMath::ClampInt( 1, 4096, ( args.Argc() > 2 ) ? atoi( args.Argv( 2 ) ) : 256 );
	//puncho start - R4.1: the retain mode needs one slot going round, so that every spawn after the first reuses it
	const bool retain = ( args.Argc() > 3 ) && idStr::Icmp( args.Argv( 3 ), "retain" ) == 0;
	if( ( args.Argc() > 3 && !retain ) || ( retain && alive != 1 ) )
	{
		gameLocal.Printf( "usage: testSpawnChurn [spawns] [alive] [retain]; retain needs alive 1\n" );
		return;
	}
	//puncho end

	idList< idEntity* > live;
	idList< idEntityPtr< idEntity > > livePtrs;
	live.AssureSize( alive, NULL );
	livePtrs.SetNum( alive );

	idDict dict;
	dict.Set( "classname", "testSpawnChurn" );	// no such entityDef: an idTarget is an idEntity with nothing added

	int liveMisses = 0;
	int staleHits = 0;
	int wraps = 0;
	int maxGen = 0;
	int lowSlot = MAX_GENTITIES;
	int highSlot = -1;
	//puncho start - R4.1: the retain mode's state
	idEntityPtr< idEntity > retained;
	int retainedSlot = -1;
	int retainedGen = 0;
	int retainedReuses = 0;		// spawns after the first that took the retained entity's slot
	int aliasReuses = -1;		// retainedReuses when the kept pointer first resolved again, -1 not yet
	int aliasSpawn = -1;		// that spawn's number in the run, counted from 1
	int offSlot = 0;			// spawns after the first that took another slot
	//puncho end
	const int startMs = Sys_Milliseconds();
	for( int i = 0; i < spawns; i++ )
	{
		const int k = i % alive;
		idEntityPtr< idEntity > stale;
		int staleSlot = -1;
		int staleGen = 0;
		if( live[ k ] != NULL )
		{
			stale = livePtrs[ k ];
			staleSlot = live[ k ]->entityNumber;
			staleGen = gameLocal.spawnIds[ staleSlot ];
			delete live[ k ];
		}

		idEntity* ent = gameLocal.SpawnEntityType( idTarget::Type, &dict );
		live[ k ] = ent;
		livePtrs[ k ] = ent;

		const int slot = ent->entityNumber;
		const int gen = gameLocal.spawnIds[ slot ];
		if( slot == staleSlot && gen <= staleGen )
		{
			wraps++;
		}
		maxGen = Max( maxGen, gen );
		lowSlot = Min( lowSlot, slot );
		highSlot = Max( highSlot, slot );
		//puncho start - R4.1: the pointer to the first spawn is kept; it resolves again when the slot's generation comes
		// back to that entity's, MAX_SPAWN_GENERATION reuses of the slot later
		if( retain )
		{
			if( i == 0 )
			{
				retained = ent;
				retainedSlot = slot;
				retainedGen = gen;
			}
			else if( slot != retainedSlot )
			{
				offSlot++;
			}
			else
			{
				retainedReuses++;
				if( aliasReuses < 0 && retained.GetEntity() != NULL )
				{
					aliasReuses = retainedReuses;
					aliasSpawn = i + 1;
				}
			}
		}
		//puncho end

		if( stale.GetEntity() != NULL )
		{
			staleHits++;
		}
		for( int j = 0; j < alive; j++ )
		{
			if( live[ j ] != NULL && livePtrs[ j ].GetEntity() != live[ j ] )
			{
				liveMisses++;
			}
		}
	}

	for( int j = 0; j < alive; j++ )
	{
		delete live[ j ];
	}

	gameLocal.Printf( "testSpawnChurn: %d spawns, %d alive, slots %d-%d, highest generation %d, %d wraps seen, %d live pointers missed, %d stale pointers resolved, %d ms\n",
					  spawns, alive, lowSlot, highSlot, maxGen, wraps, liveMisses, staleHits, Sys_Milliseconds() - startMs );
	//puncho start - R4.1: the retained pointer's result; a run that did not reach the alias is no result
	if( retain )
	{
		if( aliasReuses >= 0 )
		{
			gameLocal.Printf( "testSpawnChurn retain: slot %d, first generation %d, the kept pointer resolved again after %d reuses of the slot (spawn %d), %d spawns on other slots\n",
							  retainedSlot, retainedGen, aliasReuses, aliasSpawn, offSlot );
		}
		else
		{
			gameLocal.Printf( "testSpawnChurn retain: slot %d, first generation %d, alias not reached in %d reuses of the slot (MAX_SPAWN_GENERATION %d), %d spawns on other slots\n",
							  retainedSlot, retainedGen, retainedReuses, MAX_SPAWN_GENERATION, offSlot );
		}
	}
	//puncho end
}
//puncho end

//puncho start - R4.1: fill the entity table to a live total
#if !defined( ID_RETAIL )
/*
==================
Cmd_TestSpawnFill_f

testSpawnFill <total> [prefix] [entityDef] [key value ...]: spawns entities until <total> entity slots are live. The
count is of occupied slots, the world and the players included (ENTITYNUM_NONE never is one), not num_entities and
not the map file's count. Each entity is named <prefix><n> (prefix "f" by default) from a counter that lasts for the
process and skips a name already taken, so a fill after a load goes on past the loaded names. Without an entityDef
the entity is an idTarget, which draws nothing, never thinks and binds to nothing; with one, the keys that follow go
into its spawn args (name, classname and spawn_entnum are refused). A total at or below the live count spawns
nothing and deletes nothing. When every ordinary slot is taken and the total asks for more, the census is printed
with "full" and the spawn is attempted all the same: the error that follows is RegisterEntity's own refusal.
An entityDef that spawns further entities takes more than one slot a pass: the fill then overshoots the total and its
closing line says so. Where a freed slot below the map's spawn count is not given out again (the world store active),
the allocator's refusal can come before the "full" line.
==================
*/
struct spawnFillCensus_t
{
	int		live;			// occupied slots, the world and the players included
	int		highest;		// the highest occupied slot, -1 for none
	int		lastOrdinary;	// the highest occupied slot in [MAX_CLIENTS, ENTITYNUM_MAX_NORMAL), -1 for none
	int		freeSlots[2];	// free ordinary slots below, and from, ENTITYNUM_FIRST_NON_REPLICATED
};

static uint64 testSpawnFillNextName = 0;	// never reset, never reused: a name's number is spent even when its spawn fails

static void TestSpawnFillCensus( spawnFillCensus_t& census )
{
	census.live = 0;
	census.highest = -1;
	census.lastOrdinary = -1;
	census.freeSlots[0] = 0;
	census.freeSlots[1] = 0;
	for( int n = 0; n < MAX_GENTITIES; n++ )
	{
		const bool ordinary = ( n >= MAX_CLIENTS && n < ENTITYNUM_MAX_NORMAL );
		if( gameLocal.entities[ n ] == NULL )
		{
			if( ordinary )
			{
				census.freeSlots[ ( n >= ENTITYNUM_FIRST_NON_REPLICATED ) ? 1 : 0 ]++;
			}
			continue;
		}
		census.live++;
		census.highest = n;
		if( ordinary )
		{
			census.lastOrdinary = n;
		}
	}
}

static void TestSpawnFillPrint( const char* what, int64 total, int created, const spawnFillCensus_t& census )
{
	gameLocal.Printf( "testSpawnFill: %s: requested %lld, created %d, live %d, highest %d, last ordinary %d, free %d + %d, next name %llu\n",
					  what, ( long long )total, created, census.live, census.highest, census.lastOrdinary,
					  census.freeSlots[0], census.freeSlots[1], ( unsigned long long )testSpawnFillNextName );
}

void Cmd_TestSpawnFill_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( common->IsMultiplayer() )
	{
		gameLocal.Printf( "testSpawnFill: single player only\n" );
		return;
	}
	if( gameLocal.GameState() != GAMESTATE_ACTIVE )
	{
		gameLocal.Printf( "testSpawnFill: needs a map running\n" );
		return;
	}

	// the total: decimal digits only, at most ten of them, and no more than INT_MAX
	int64 total = 0;
	int digits = 0;
	const char* totalText = ( args.Argc() > 1 ) ? args.Argv( 1 ) : "";
	for( const char* p = totalText; *p != '\0'; p++ )
	{
		if( *p < '0' || *p > '9' || digits == 10 )
		{
			digits = -1;
			break;
		}
		total = total * 10 + ( *p - '0' );
		digits++;
	}
	const char* prefix = ( args.Argc() > 2 ) ? args.Argv( 2 ) : "f";
	bool prefixOk = ( prefix[0] != '\0' && idStr::Length( prefix ) <= 16 );
	for( const char* p = prefix; *p != '\0'; p++ )
	{
		prefixOk &= ( ( *p >= 'a' && *p <= 'z' ) || ( *p >= 'A' && *p <= 'Z' ) || ( *p >= '0' && *p <= '9' ) || *p == '_' );
	}
	const char* defName = ( args.Argc() > 3 ) ? args.Argv( 3 ) : NULL;
	bool keysOk = ( args.Argc() <= 4 ) || ( ( args.Argc() - 4 ) % 2 == 0 );
	idDict dict;
	for( int i = 4; i + 1 < args.Argc(); i += 2 )
	{
		const char* key = args.Argv( i );
		keysOk &= ( idStr::Icmp( key, "name" ) != 0 && idStr::Icmp( key, "classname" ) != 0 && idStr::Icmp( key, "spawn_entnum" ) != 0 );
		dict.Set( key, args.Argv( i + 1 ) );
	}
	if( digits <= 0 || total > 0x7fffffff || !prefixOk || !keysOk )
	{
		gameLocal.Printf( "usage: testSpawnFill <total> [prefix] [entityDef] [key value ...]\n" );
		gameLocal.Printf( "  total: 0 to 2147483647 in digits; prefix: 1 to 16 of A-Z a-z 0-9 _ (default f); the keys name, classname and spawn_entnum are refused\n" );
		return;
	}
	if( defName != NULL && gameLocal.FindEntityDefDict( defName, false ) == NULL )
	{
		gameLocal.Printf( "testSpawnFill: no entityDef '%s'\n", defName );
		return;
	}
	// without an entityDef the classname names none: an idTarget is spawned by type, as testSpawnChurn does
	dict.Set( "classname", ( defName != NULL ) ? defName : "testSpawnFill" );

	spawnFillCensus_t census;
	TestSpawnFillCensus( census );
	const int freeAtStart = census.freeSlots[0] + census.freeSlots[1];
	int live = census.live;
	int created = 0;
	bool saidFull = false;
	const int startMs = Sys_Milliseconds();
	while( live < total )
	{
		if( !saidFull && created >= freeAtStart )
		{
			// every ordinary slot that was free is taken (single player fills both ranges): say so with a census, then
			// let the allocator refuse. An entityDef that spawns further entities fills the table sooner and the
			// allocator's error comes without this line; the map's own census is then the one before the command
			saidFull = true;
			TestSpawnFillCensus( census );
			TestSpawnFillPrint( "full", total, created, census );
		}
		idStr name;
		do
		{
			if( testSpawnFillNextName == ~( uint64 )0 )
			{
				TestSpawnFillCensus( census );
				TestSpawnFillPrint( "the name counter is exhausted", total, created, census );
				return;
			}
			name.Format( "%s%llu", prefix, ( unsigned long long )testSpawnFillNextName++ );
		}
		while( gameLocal.FindEntity( name.c_str() ) != NULL );
		dict.Set( "name", name.c_str() );

		idEntity* ent = NULL;
		if( defName != NULL )
		{
			gameLocal.SpawnEntityDef( dict, &ent, true );
		}
		else
		{
			ent = gameLocal.SpawnEntityType( idTarget::Type, &dict );
		}
		if( ent == NULL )
		{
			TestSpawnFillCensus( census );
			TestSpawnFillPrint( "spawn failed", total, created, census );
			return;
		}
		created++;
		live++;
	}

	TestSpawnFillCensus( census );
	if( census.live != live )
	{
		gameLocal.Printf( "testSpawnFill: %d slots are live, %d expected: the entityDef spawned further entities, or something else spawned or removed one during the fill\n", census.live, live );
	}
	TestSpawnFillPrint( "done", total, created, census );
	gameLocal.Printf( "testSpawnFill: %d ms\n", Sys_Milliseconds() - startMs );
}
#endif
//puncho end

//puncho start - content check (P1-A3a): a test tool for the implicit decl announce table
static idEntityPtr<idProjectile> testDeclRemapRocket;

/*
==================
Cmd_TestDeclRemap_f

Each use drives a real path of the implicit decl announce table:
  make <prefix> <count> [reverse]	makes <count> implicit materials <prefix>/mtr_<i> and sounds <prefix>/snd_<i>, first
									to last or last to first, so two peers number them differently
  decode <type> <index>				a client decodes an index as a snapshot would (ClientRemapDecl), so an unannounced
									slot shows its one warning; type is a decl type name
  sound <name>						the host plays a sound to everyone by name: GAME_RELIABLE_MESSAGE_SOUND_INDEX
									(idMultiplayerGame::PlayGlobalSound) and EVENT_STARTSOUNDSHADER from its player
  rocket							the host spawns a still rocket over its player, launched so it detonates on impact
  impact <material>					the host's rocket hits the world on a surface of that material: EVENT_DAMAGE_EFFECT
									(idProjectile::AddDefaultDamageEffect)
  fx <prefix> <count>				the host spawns <count> func_fx whose effect <prefix>/fx_<i> is an implicit decl, so
									every snapshot carries them (idEntityFx::WriteToSnapshot), and announces each effect at
									once, as an event would: a host with no peers writes no snapshots, and a joiner must find
									the slots already taken
  speakers <prefix> <count>			the host spawns <count> speakers whose timers all fire in one later game frame, each
									playing its implicit sound <prefix>/snd_<i> as an entity event, so that frame's first
									uses of the table are announced together
net_debugDeclRemap prints the slots as the host announces them and as a client resolves them.
==================
*/
void Cmd_TestDeclRemap_f( const idCmdArgs& args )
{
	const char* what = args.Argv( 1 );
	if( idStr::Icmp( what, "make" ) == 0 && args.Argc() >= 4 )
	{
		const int count = atoi( args.Argv( 3 ) );
		const bool reverse = ( idStr::Icmp( args.Argv( 4 ), "reverse" ) == 0 );
		for( int n = 0; n < count; n++ )
		{
			const int i = reverse ? count - 1 - n : n;
			const idMaterial* material = declManager->FindMaterial( va( "%s/mtr_%03d", args.Argv( 2 ), i ) );
			const idSoundShader* sound = declManager->FindSound( va( "%s/snd_%03d", args.Argv( 2 ), i ) );
			gameLocal.Printf( "testDeclRemap: material '%s' index %d%s, sound '%s' index %d%s\n", material->GetName(), material->Index(), material->IsImplicit() ? " implicit" : "", sound->GetName(), sound->Index(), sound->IsImplicit() ? " implicit" : "" );
		}
		return;
	}
	if( idStr::Icmp( what, "decode" ) == 0 && args.Argc() >= 4 && common->IsClient() )
	{
		const declType_t type = declManager->GetDeclTypeFromName( args.Argv( 2 ) );
		if( type == DECL_MAX_TYPES )
		{
			gameLocal.Printf( "testDeclRemap: no decl type '%s'\n", args.Argv( 2 ) );
			return;
		}
		const int index = atoi( args.Argv( 3 ) );
		gameLocal.Printf( "testDeclRemap: %s %d decodes to %d\n", args.Argv( 2 ), index, gameLocal.ClientRemapDecl( type, index ) );
		return;
	}

	if( !common->IsServer() )
	{
		gameLocal.Printf( "testDeclRemap: %s runs on a multiplayer host\n", what );
		return;
	}
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player == NULL )
	{
		gameLocal.Printf( "testDeclRemap: no local player\n" );
		return;
	}

	if( idStr::Icmp( what, "sound" ) == 0 && args.Argc() >= 3 )
	{
		const idSoundShader* sound = declManager->FindSound( args.Argv( 2 ) );
		gameLocal.Printf( "testDeclRemap: sound '%s' index %d%s\n", sound->GetName(), sound->Index(), sound->IsImplicit() ? " implicit" : "" );
		gameLocal.mpGame.PlayGlobalSound( -1, SND_COUNT, sound->GetName() );
		player->StartSoundShader( sound, SND_CHANNEL_ANY, 0, true, NULL );
	}
	else if( idStr::Icmp( what, "rocket" ) == 0 )
	{
		// no speed and no gravity: it hangs where it is, replicated, until impact or its fuse removes it
		const idVec3 origin = player->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 120.0f );
		idDict spawnArgs;
		spawnArgs.Set( "classname", "projectile_rocket" );
		spawnArgs.SetVector( "origin", origin );
		spawnArgs.Set( "velocity", "0 0 0" );
		spawnArgs.Set( "angular_velocity", "0 0 0" );
		spawnArgs.Set( "gravity", "0" );
		spawnArgs.Set( "thrust", "0" );
		spawnArgs.Set( "fuse", "60" );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( spawnArgs, &ent ) || ent == NULL || !ent->IsType( idProjectile::Type ) )
		{
			gameLocal.Printf( "testDeclRemap: no rocket\n" );
			return;
		}
		idProjectile* rocket = static_cast<idProjectile*>( ent );
		rocket->Launch( origin, idVec3( 0.0f, 0.0f, -1.0f ), vec3_origin );
		testDeclRemapRocket = rocket;
		gameLocal.Printf( "testDeclRemap: rocket %d at %s\n", rocket->entityNumber, origin.ToString() );
	}
	else if( idStr::Icmp( what, "impact" ) == 0 && args.Argc() >= 3 )
	{
		idProjectile* rocket = testDeclRemapRocket.GetEntity();
		if( rocket == NULL )
		{
			gameLocal.Printf( "testDeclRemap: no rocket, run testDeclRemap rocket first\n" );
			return;
		}
		trace_t collision;
		memset( &collision, 0, sizeof( collision ) );
		collision.endpos = rocket->GetPhysics()->GetOrigin();
		collision.endAxis = rocket->GetPhysics()->GetAxis();
		collision.c.point = collision.endpos;
		collision.c.normal.Set( 0.0f, 0.0f, 1.0f );
		collision.c.material = declManager->FindMaterial( args.Argv( 2 ) );
		collision.c.entityNum = ENTITYNUM_WORLD;
		gameLocal.Printf( "testDeclRemap: rocket %d hits '%s' index %d%s\n", rocket->entityNumber, collision.c.material->GetName(), collision.c.material->Index(), collision.c.material->IsImplicit() ? " implicit" : "" );
		rocket->Collide( collision, idVec3( 0.0f, 0.0f, -300.0f ) );
		testDeclRemapRocket = ( idProjectile* )NULL;
	}
	else if( idStr::Icmp( what, "fx" ) == 0 && args.Argc() >= 4 )
	{
		const int count = atoi( args.Argv( 3 ) );
		const idVec3 origin = player->GetPhysics()->GetOrigin();
		for( int i = 0; i < count; i++ )
		{
			idDict spawnArgs;
			spawnArgs.Set( "classname", "func_fx" );
			spawnArgs.Set( "fx", va( "%s/fx_%03d", args.Argv( 2 ), i ) );
			spawnArgs.SetVector( "origin", origin + idVec3( 0.0f, 0.0f, 8.0f + i ) );
			gameLocal.SpawnEntityDef( spawnArgs );
			const idDecl* fx = declManager->FindType( DECL_FX, spawnArgs.GetString( "fx" ) );
			gameLocal.ServerRemapDecl( -1, DECL_FX, fx->Index() );
		}
		gameLocal.Printf( "testDeclRemap: %d func_fx spawned\n", count );
	}
	else if( idStr::Icmp( what, "speakers" ) == 0 && args.Argc() >= 4 )
	{
		// networkSync, so each speaker exists on the clients too and they decode its sound event
		const int count = atoi( args.Argv( 3 ) );
		const idVec3 origin = player->GetPhysics()->GetOrigin();
		for( int i = 0; i < count; i++ )
		{
			idDict spawnArgs;
			spawnArgs.Set( "classname", "speaker" );
			spawnArgs.Set( "s_shader", va( "%s/snd_%03d", args.Argv( 2 ), i ) );
			spawnArgs.Set( "wait", "1" );
			spawnArgs.Set( "networkSync", "1" );
			spawnArgs.SetVector( "origin", origin + idVec3( 0.0f, 0.0f, 8.0f + i ) );
			gameLocal.SpawnEntityDef( spawnArgs );
		}
		gameLocal.Printf( "testDeclRemap: %d speakers spawned\n", count );
	}
	else
	{
		gameLocal.Printf( "usage: testDeclRemap make <prefix> <count> [reverse] | decode <type> <index> | sound <name> | rocket | impact <material> | fx <prefix> <count> | speakers <prefix> <count>\n" );
	}
}
//puncho end

//puncho start - gate tools for plans/phase1/02-FIXES.md track F3
/*
==================
Cmd_TestLaunch_f

testLaunch <projectileDef> <target> [dmgPower]: launches a projectile from the local player's eye at the target's centre,
spawned as idWeapon::Event_LaunchProjectiles spawns it on this peer: replicated on the host, net_skip_replication on a
client. So a client's BFG, rocket or soul cube runs its Launch, Think, Collide and Explode on the client, with no attack
button and no aim.
==================
*/
void Cmd_TestLaunch_f( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player == NULL || args.Argc() < 3 )
	{
		gameLocal.Printf( "usage: testLaunch <projectileDef> <target> [dmgPower]\n" );
		return;
	}
	const idDict* def = gameLocal.FindEntityDefDict( args.Argv( 1 ), false );
	idEntity* target = gameLocal.FindEntity( args.Argv( 2 ) );
	if( def == NULL || target == NULL )
	{
		gameLocal.Printf( "testLaunch: no entityDef '%s' or no entity '%s'\n", args.Argv( 1 ), args.Argv( 2 ) );
		return;
	}
	const float dmgPower = ( args.Argc() > 3 ) ? atof( args.Argv( 3 ) ) : 1.0f;

	idDict projectileDict = *def;
	projectileDict.SetBool( "net_skip_replication", common->IsClient() );	// before the spawn: it picks the slot range
	idEntity* ent = NULL;
	gameLocal.SpawnEntityDef( projectileDict, &ent, false );
	if( ent == NULL || !ent->IsType( idProjectile::Type ) )
	{
		gameLocal.Printf( "testLaunch: '%s' is not an idProjectile\n", args.Argv( 1 ) );
		delete ent;
		return;
	}

	idProjectile* proj = static_cast< idProjectile* >( ent );
	const idVec3 eye = player->GetEyePosition();
	idVec3 dir = target->GetPhysics()->GetAbsBounds().GetCenter() - eye;
	dir.Normalize();
	const idVec3 start = eye + dir * 40.0f;	// outside the owner's bounds
	proj->Create( player, start, dir );
	proj->Launch( start, dir, vec3_origin, 0.0f, 1.0f, dmgPower );
	gameLocal.Printf( "testLaunch: %s launched %s, entity %d, skipReplication %d, at '%s' (entity %d)\n", common->IsClient() ? "client" : "host",
					  args.Argv( 1 ), ent->entityNumber, ent->fl.skipReplication ? 1 : 0, target->name.c_str(), target->entityNumber );
}

/*
==================
Cmd_TestUnspectate_f

testUnspectate: on the host, every player wants to play, as pressing attack while spectating asks, so warmup can end
==================
*/
void Cmd_TestUnspectate_f( const idCmdArgs& args )
{
	if( !common->IsServer() )
	{
		gameLocal.Printf( "testUnspectate: runs on a multiplayer host\n" );
		return;
	}
	int players = 0;
	for( int i = 0; i < gameLocal.numClients; i++ )
	{
		idEntity* ent = gameLocal.entities[ i ];
		if( ent == NULL || !ent->IsType( idPlayer::Type ) )
		{
			continue;
		}
		idPlayer* player = static_cast< idPlayer* >( ent );
		if( player->wantSpectate )
		{
			player->forceRespawn = true;
		}
		player->wantSpectate = false;
		players++;
	}
	gameLocal.Printf( "testUnspectate: %d players want to play\n", players );
}

/*
==================
Cmd_TestEntState_f

testEntState <entity>...: this peer's view of each entity, so a host's and a client's lines can be compared
==================
*/
void Cmd_TestEntState_f( const idCmdArgs& args )
{
	const char* peer = common->IsClient() ? "client" : "host";
	for( int i = 1; i < args.Argc(); i++ )
	{
		idEntity* ent = gameLocal.FindEntity( args.Argv( i ) );
		if( ent == NULL )
		{
			gameLocal.Printf( "testEntState %s %s: gone\n", peer, args.Argv( i ) );
			continue;
		}
		const renderEntity_t* re = ent->GetRenderEntity();
		gameLocal.Printf( "testEntState %s %s: entity %d %s, health %d, takedamage %d, hidden %d, contents %d, networkSync %d, model %s, mode %g, timeOffset %g\n",
						  peer, ent->name.c_str(), ent->entityNumber, ent->GetClassname(), ent->health, ent->fl.takedamage ? 1 : 0, ent->IsHidden() ? 1 : 0,
						  ent->GetPhysics()->GetContents(), ent->fl.networkSync ? 1 : 0, ( re->hModel != NULL ) ? re->hModel->Name() : "none",
						  re->shaderParms[ SHADERPARM_MODE ], re->shaderParms[ SHADERPARM_TIMEOFFSET ] );
	}
}

/*
==================
Cmd_TestHitClaim_f

testHitClaim <count> <victim> <joint> [damageDef]: a client sends <count> hit claims (32 at most, inside the reliable
queue) against <victim> at <joint>, a joint name or number, with the local player as the attacker, in the layout
idPlayer::Damage sends. A joint out of range is a bad claim; a real joint in the attacker's view is a legitimate one.
==================
*/
void Cmd_TestHitClaim_f( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( !common->IsClient() || player == NULL || args.Argc() < 4 )
	{
		gameLocal.Printf( "usage: testHitClaim <count> <victim> <joint> [damageDef], on a client\n" );
		return;
	}
	const int count = idMath::ClampInt( 1, 32, atoi( args.Argv( 1 ) ) );
	idEntity* victim = gameLocal.FindEntity( args.Argv( 2 ) );
	const idDeclEntityDef* damageDef = gameLocal.FindEntityDef( ( args.Argc() > 4 ) ? args.Argv( 4 ) : "damage_bullet_machinegun_mp", false );
	if( victim == NULL || damageDef == NULL )
	{
		gameLocal.Printf( "testHitClaim: no entity '%s' or no damage def\n", args.Argv( 2 ) );
		return;
	}
	const jointHandle_t joint = ( victim->GetAnimator() != NULL ) ? victim->GetAnimator()->GetJointHandle( args.Argv( 3 ) ) : INVALID_JOINT;
	const int location = ( joint != INVALID_JOINT ) ? joint : atoi( args.Argv( 3 ) );
	idVec3 dir = victim->GetPhysics()->GetAbsBounds().GetCenter() - player->GetEyePosition();
	dir.Normalize();

	idLobbyBase& lobby = session->GetActingGameStateLobbyBase();
	for( int i = 0; i < count; i++ )
	{
		byte		msgBuffer[ MAX_GAME_MESSAGE_SIZE ];
		idBitMsg	msg;
		msg.InitWrite( msgBuffer, sizeof( msgBuffer ) );
		msg.BeginWriting();
		msg.WriteShort( player->entityNumber );
		msg.WriteShort( victim->entityNumber );
		msg.WriteVectorFloat( dir );
		msg.WriteLong( damageDef->Index() );
		msg.WriteFloat( 1.0f );
		msg.WriteLong( location );
		lobby.SendReliableToHost( GAME_RELIABLE_MESSAGE_CLIENT_HITSCAN_HIT, msg );
	}
	gameLocal.Printf( "testHitClaim: %d claims sent against '%s' (entity %d), joint %d, damage def %s\n", count, victim->name.c_str(), victim->entityNumber, location, damageDef->GetName() );
}

/*
==================
Cmd_TestSnapSubmit_f

testSnapSubmit <objects> <bytes>: one synthetic snapshot of <objects> objects of <bytes> random bytes each, through the
host's submit path (idSnapshotProcessor::SubmitPendingSnap with idLobby's 128 KB of object job memory) against an empty
base, so every object is new. A full table is MAX_GENTITIES entity objects and the game's fixed ones; the layer's
object numbers allow SNAPSHOT_OBJECT_END objects (sys/Snapshot_Jobs.h), and a count outside 1 to that is refused.
A cap reached ends in idLib::Error; reaching the PASS line means the jobs took it.
==================
*/
void Cmd_TestSnapSubmit_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 )
	{
		gameLocal.Printf( "usage: testSnapSubmit <objects> <bytes>\n" );
		return;
	}
	//puncho start - R4.2: the count in digits, 1 to SNAPSHOT_OBJECT_END; a count outside is refused, not clamped
	int numObjects = 0;
	for( const char* p = args.Argv( 1 ); *p != '\0' && numObjects >= 0; p++ )
	{
		numObjects = ( *p >= '0' && *p <= '9' && numObjects <= SNAPSHOT_OBJECT_END ) ? numObjects * 10 + ( *p - '0' ) : -1;
	}
	if( numObjects < 1 || numObjects > SNAPSHOT_OBJECT_END )
	{
		gameLocal.Printf( "testSnapSubmit: <objects> is 1 to %d, the object numbers of the snapshot layer\n", SNAPSHOT_OBJECT_END );
		return;
	}
	//puncho end
	const int objectBytes = idMath::ClampInt( 1, 4096, atoi( args.Argv( 2 ) ) );
	const int objMemorySize = 128 * 1024;	// idLobby::SNAP_OBJ_JOB_MEMORY

	idSnapShot ss;
	idTempArray< byte > data( objectBytes );
	idRandom random( 1 );
	for( int i = 0; i < numObjects; i++ )
	{
		for( int b = 0; b < objectBytes; b++ )
		{
			data[ b ] = ( byte )( 1 + random.RandomInt( 254 ) );
		}
		ss.S_AddObject( i, ~0U, data.Ptr(), objectBytes );
	}

	idSnapshotProcessor* proc = new( TAG_NETWORKING ) idSnapshotProcessor();
	uint8* objMemory = ( uint8* )Mem_Alloc16( objMemorySize, TAG_NETWORKING );
	lzwCompressionData_t* lzwData = ( lzwCompressionData_t* )Mem_Alloc( sizeof( lzwCompressionData_t ), TAG_NETWORKING );
	gameLocal.Printf( "testSnapSubmit: submitting %d objects of %d bytes\n", numObjects, objectBytes );
	proc->TrySetPendingSnapshot( ss );
	proc->SubmitPendingSnap( 1, objMemory, objMemorySize, lzwData );
	gameLocal.Printf( "testSnapSubmit: PASS: %d objects of %d bytes submitted, delta ready %d\n", numObjects, objectBytes, proc->PendingSnapReadyToSend() ? 1 : 0 );
	Mem_Free( lzwData );
	Mem_Free16( objMemory );
	delete proc;
}
//puncho end

void Cmd_ListMap_f( const idCmdArgs& args )
{
	if( gameRenderWorld == NULL )
	{
		gameLocal.Printf( "listMap: no map loaded\n" );
		return;
	}
	char rows[MAP_STAT_ROWS][MAP_STAT_ROW_CHARS];
	bool high[MAP_STAT_ROWS];
	common->FormatMapRows( rows, high );
	for( int i = 0; i < MAP_STAT_ROWS; i++ )
	{
		gameLocal.Printf( "%s\n", rows[i] );
	}
	//puncho start - P2b.0.2: resident bytes by kind, summed here and never per frame; KB as the rows above
	{
		renderMapStats_t r = {};
		renderMapBytes_t b = {};
		renderSystem->GetMapStats( r );
		renderSystem->GetMapBytes( b );
		int models, samples;
		const int64 modelBytes = renderModelManager->GetResidentBytes( models );
		const int64 sampleBytes = soundSystem->GetSampleBytes( samples );
		char row[1024];
		int used = idStr::snPrintf( row, sizeof( row ), "MAP bytes gridImg %llu/%d probeImg %llu/%d genImg %llu/%d matImg %llu/%d models %lld/%d samples %lld/%d cm %lld+%lld aas",
									( unsigned long long )( b.gridImageBytes / 1024 ), b.gridImages, ( unsigned long long )( b.probeImageBytes / 1024 ), b.probeImages,
									( unsigned long long )( b.generatedImageBytes / 1024 ), b.generatedImages, ( unsigned long long )( b.materialImageBytes / 1024 ), b.materialImages,
									( long long )( modelBytes / 1024 ), models, ( long long )( sampleBytes < 0 ? -1 : sampleBytes / 1024 ), samples,
									( long long )( collisionModelManager->GetModelMemory() / 1024 ), ( long long )( collisionModelManager->GetPolygonIdMemory() / 1024 ) );
		for( int i = 0; i < gameLocal.NumAAS(); i++ )
		{
			const idAAS* aas = gameLocal.GetAAS( i );	// NULL when the type's file did not load
			int cacheBytes = 0, evictions, saturated;
			if( aas != NULL )
			{
				aas->GetRoutingStats( cacheBytes, evictions, saturated );
			}
			used += idStr::snPrintf( row + used, sizeof( row ) - used, " %s:%d+%d+%lld", gameLocal.GetAASName( i ), ( aas != NULL ) ? aas->FileBytes() / 1024 : 0,
									 cacheBytes / 1024, ( long long )( ( aas != NULL ) ? aas->RoutingBytes() / 1024 : 0 ) );
		}
		idStr::snPrintf( row + used, sizeof( row ) - used, " pvs %llu itab %llu static %llu+%llu keep %d", ( unsigned long long )( gameLocal.pvs.GetMapBytes() / 1024 ),
						 ( unsigned long long )( r.interactionBytes / 1024 ), ( unsigned long long )( r.staticVertexBytes / 1024 ), ( unsigned long long )( r.staticIndexBytes / 1024 ), common->LevelKeepGrace() );
		gameLocal.Printf( "%s\n", row );
	}
	//puncho end
	unsigned int digest;
	CRC32_InitChecksum( digest );
	int open = 0;
	for( int i = 1; i <= gameRenderWorld->NumPortals(); i++ )
	{
		const int state = gameRenderWorld->GetPortalState( i );
		CRC32_UpdateChecksum( digest, &state, sizeof( state ) );
		if( state == 0 )
		{
			open++;
		}
	}
	CRC32_FinishChecksum( digest );
	gameLocal.Printf( "portals %d open %d digest 0x%08x\n", gameRenderWorld->NumPortals(), open, digest );
	int slots = 0;
	for( int i = 0; i < idProjectile::MAX_SIMULATED_PROJECTILES; i++ )
	{
		if( idProjectile::projectilesToSimulate[i].projectile != NULL )
		{
			slots++;
		}
	}
	gameLocal.Printf( "catchUp slots %d/64 dropped %d\n", slots, idProjectile::simulationDropped );
	// The command may allocate; the per-tic and per-frame samplers never do.
	struct classCount_t
	{
		const char* name;
		int count;
	};
	classCount_t* classes = ( classCount_t* )Mem_ClearedAlloc( MAX_GENTITIES * sizeof( classCount_t ), TAG_GAME );
	int count = 0;
	for( int i = 0; i < MAX_GENTITIES; i++ )
	{
		idEntity* ent = gameLocal.entities[i];
		if( ent == NULL )
		{
			continue;
		}
		const char* name = ent->GetType()->classname;
		int j;
		for( j = 0; j < count && idStr::Cmp( classes[j].name, name ); j++ )
		{
		}
		if( j == count )
		{
			classes[count++].name = name;
		}
		classes[j].count++;
	}
	for( int i = 0; i < Min( 40, count ); i++ )
	{
		int best = i;
		for( int j = i + 1; j < count; j++ )
		{
			if( classes[j].count > classes[best].count || ( classes[j].count == classes[best].count && idStr::Cmp( classes[j].name, classes[best].name ) < 0 ) )
			{
				best = j;
			}
		}
		const classCount_t temp = classes[i];
		classes[i] = classes[best];
		classes[best] = temp;
		gameLocal.Printf( "MAP class %d %s\n", classes[i].count, classes[i].name );
	}
	Mem_Free( classes );
	renderSystem->ListMapLightGrids();
}

void Cmd_WorldTime_f( const idCmdArgs& args )
{
	gameLocal.Printf( "worldTime %lld base %lld map %s time %d\n", ( long long )gameLocal.GetWorldTime(), ( long long )gameLocal.worldTimeBase, gameLocal.GetMapName(), gameLocal.time );
}

#if !defined( ID_RETAIL )	//puncho - dev guard (P2 review): the collision and clip self-tests are test scaffolding
void Cmd_CMSelfTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}
	collisionModelManager->SelfTest( args.Argc() > 1 ? atoi( args.Argv( 1 ) ) : 10000, args.Argc() > 2 ? atoi( args.Argv( 2 ) ) : 1 );
}

void Cmd_ClipSelfTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}
	gameLocal.clip.SelfTest( args.Argc() > 1 ? atoi( args.Argv( 1 ) ) : 10000, args.Argc() > 2 ? atoi( args.Argv( 2 ) ) : 1 );
}

void Cmd_ClipTraceTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}
	gameLocal.clip.TraceTest( args.Argc() > 1 ? atoi( args.Argv( 1 ) ) : 10000, args.Argc() > 2 ? atoi( args.Argv( 2 ) ) : 1 );
}

void Cmd_ClipSectorTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}
	gameLocal.clip.SectorTest( args.Argc() > 1 ? atoi( args.Argv( 1 ) ) : 10000, args.Argc() > 2 ? atoi( args.Argv( 2 ) ) : 1 );
}
#endif

void Cmd_ClipCensus_f( const idCmdArgs& args )
{
	if( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "reset" ) == 0 )
	{
		gameLocal.clip.ResetCensus();
		return;
	}
	gameLocal.clip.PrintCensus( args.Argc() > 1 ? atoi( args.Argv( 1 ) ) : 0 );
}

void Cmd_CheckPVSAreas_f( const idCmdArgs& args )
{
	int count = 0;
	for( int i = 0; i < MAX_GENTITIES; i++ )
	{
		const idEntity* entity = gameLocal.entities[i];
		if( entity == NULL || entity->GetPhysics() == NULL )
		{
			continue;
		}
		int areas[5];
		const int touched = gameRenderWorld->BoundsInAreas( entity->GetPhysics()->GetAbsBounds(), areas, 5 );
		if( touched > 4 )
		{
			gameLocal.Printf( "PVS entity %d %s touches more than four areas\n", i, entity->name.c_str() );
			count++;
		}
	}
	gameLocal.Printf( "checkPVSAreas: %d entities\n", count );
}

void Cmd_ListDormancy_f( const idCmdArgs& args )
{
	//puncho start - P2b.2.2b-ii: a header at either value. Under distance first every dormancy row (HOT_DORMANCY), each with
	// its route (tier, or area under g_dormantDistance 0 or a radius of 0, where the radius columns mean nothing), its scaled
	// radius and outer radius and its distance to the nearest source of the last SetupPlayerPVS; at 0, after the header, the
	// authored rows as before. The radius rule is DoDormantTests' and the scale DormantDistanceTier's, copied: they change
	// together. SetupPlayerPVS runs only on the host, so a client has no sources to measure from
	if( common->IsClient() )
	{
		gameLocal.Printf( "dormancy: the sources are the host's (SetupPlayerPVS runs only there)\n" );
		return;
	}
	const bool distanceFirst = g_dormantDistanceFirst.GetBool();
	gameLocal.Printf( "dormancy: distance first %d, world radius %.0f, %d sources\n", distanceFirst ? 1 : 0, gameLocal.dormantWorldRadius,
					  gameLocal.numDormantSources );
	if( distanceFirst )
	{
		for( int i = 0; i < MAX_GENTITIES; i++ )
		{
			const idEntity* entity = gameLocal.entities[i];
			if( entity == NULL || ( gameLocal.entityHot.think[ i ].bits & HOT_DORMANCY ) == 0 )
			{
				continue;
			}
			const float effectiveRadius = ( entity->dormantRadius > 0.0f ) ? entity->dormantRadius : gameLocal.dormantWorldRadius;
			const bool tier = g_dormantDistance.GetBool() && effectiveRadius > 0.0f;
			const float scale = Max( 0.0f, g_dormantRadiusScale.GetFloat() ) * entity->DormantRadiusScale();
			const float radius = effectiveRadius * scale;
			float distanceSqr = idMath::INFINITUM;
			for( int s = 0; s < gameLocal.numDormantSources; s++ )
			{
				distanceSqr = Min( distanceSqr, ( entity->GetPhysics()->GetOrigin() - gameLocal.dormantSources[ s ] ).LengthSqr() );
			}
			gameLocal.Printf( "dormant entity %d %s %s radius %.0f outer %.0f distance %.0f asleep %d awakened %d neverDormant %d requested %d deferred %d\n",
							  i, entity->name.c_str(), tier ? "tier" : "area", radius, radius + entity->dormantHysteresis * scale, idMath::Sqrt( distanceSqr ),
							  entity->fl.isDormant, entity->fl.hasAwakened, entity->fl.neverDormant, entity->dormantWakeRequested, entity->dormantWakeDeferredAt );
		}
		return;
	}
	//puncho end
	for( int i = 0; i < MAX_GENTITIES; i++ )
	{
		const idEntity* entity = gameLocal.entities[i];
		if( entity != NULL && entity->dormantRadius > 0.0f )
		{
			gameLocal.Printf( "dormant entity %d %s radius %.0f band %.0f asleep %d requested %d deferred %d\n", i, entity->name.c_str(),
				entity->dormantRadius, entity->dormantHysteresis, entity->fl.isDormant, entity->dormantWakeRequested, entity->dormantWakeDeferredAt );
		}
	}
}

void Cmd_RunScriptFunction_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 || !gameLocal.CheatsOk() || common->IsClient() || gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.IsMapTransitionActive() )
	{
		gameLocal.Printf( "runScriptFunction requires an idle server map and one function name\n" );
		return;
	}
	const function_t* function = gameLocal.program.FindFunction( args.Argv( 1 ) );
	if( function == NULL || function->eventdef != NULL || function->type == NULL || function->type->Type() != ev_function || function->type->ReturnType() == NULL || function->type->NumParameters() != 0 || function->type->ReturnType()->Type() != ev_void || function->def == NULL || function->def->scope == NULL || function->def->scope->Type() != ev_namespace )
	{
		gameLocal.Printf( "Unknown function or unsupported signature: %s (requires global void function with no arguments)\n", args.Argv( 1 ) );
		return;
	}
	// Invoke precompiled diagnostics without modifying the program image or
	// adding the synthetic console filename that cannot be reopened on restore.
	idThread* thread = new idThread( function );
	thread->Start(); // Ordinary script-thread ownership, including waits and completion.
}

#if !defined( ID_RETAIL )	//puncho - dev guard (P2b.1.1a): the record fixture is test scaffolding
struct recordTestRow_t
{
	int ordinal, health;
	unsigned int poseCRC;
	bool present, hidden;
	idVec3 origin;
};
static idList<recordTestRow_t, TAG_GAME> recordTestBaseline;
static idStr recordTestMap;
static int recordTestFailures;

//puncho - P2b.1.2: recordTest fuzz's draws from idRandom( seed ). Its RandomInt is the low bits of a power-of-two LCG,
// whose lowest bits alternate, which would correlate the record, the kind and the offset of a mutant: the state steps
// as idRandom's, in unsigned arithmetic, and is mixed before it is reduced to the range
static int RecordFuzzRandom( idRandom& rng, int limit )
{
	uint32 value = ( uint32 )rng.GetSeed() * 69069U + 1U;
	rng.SetSeed( ( int )value );
	value ^= value >> 16;
	value *= 0x7feb352dU;
	value ^= value >> 15;
	value *= 0x846ca68bU;
	value ^= value >> 16;
	return limit > 0 ? ( int )( value % ( uint32 )limit ) : 0;
}

//puncho start - P2b.2.3a: recordTest mixedlist (K1). One list holding every kind of row a class's list holds once its
// record rows merge in: an S row and a NOCH row, which the record expanders drop, an R row and an SR row. The test
// records, saves and sends it as a class does: the record through idRecordOut and idRecordIn (DIFF, WRITE, framing,
// CHECK, READ) with both R fields changed and then with Value unchanged, the save through idSaveGame and idRestoreGame
// on memory files, the wire through an idBitMsg, where no row writes a bit
#define RECORD_TEST_MIXED_SCHEMA( X, s ) \
	X( s, saved,	INT,	S,		RAW,	0,	SCHEMA_STOCK,	NOKEY,	NODEF,	NOEDIT,	OBJ ) \
	X( s, unsent,	INT,	NOCH,	RAW,	0,	SCHEMA_STOCK,	NOKEY,	NODEF,	NOEDIT,	OBJ ) \
	X( s, Value,	HAND,	R,		RAW,	4,	SCHEMA_STOCK,	NOKEY,	NODEF,	NOEDIT,	OBJ ) \
	X( s, Both,		HAND,	SR,		RAW,	0,	SCHEMA_STOCK,	NOKEY,	NODEF,	NOEDIT,	OBJ )

static const int RECORD_TEST_MIXED_SECTION = RECORD_SECTION_IDS - 1;	// never stored, so no entry check sees the id

struct recordTestMixed_t
{
	enum
	{
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_INDEX, _ )
		MIXED_FIELDS
	};
	enum
	{
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_RECORD_INDEX, _ )
		MIXED_RECORD_FIELDS
	};
	// SF_ numbers every row, RF_ only the rows with R
	compile_time_assert( MIXED_FIELDS == 4 && SF_unsent == 1 && SF_Both == 3 );
	compile_time_assert( MIXED_RECORD_FIELDS == 2 && RF_Value == 0 && RF_Both == 1 );

	int			saved;
	int			unsent;
	int			value;
	int			both;

	void WriteRecord( idRecordOut& rec ) const
	{
		rec.BeginSection( RECORD_TEST_MIXED_SECTION, 1 );
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
		rec.EndSection();
	}
	bool ApplyRecord( idRecordIn& rec )
	{
		if( !rec.BeginSection( RECORD_TEST_MIXED_SECTION ) )
		{
			return false;
		}
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_RECORD_READ, ( *this ) )
		rec.EndSection();
		return rec.good;
	}
	static bool CheckRecordSection( idRecordIn& rec )
	{
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_RECORD_CHECK, recordTestMixed_t )
		return rec.good;
	}
	void Save( idSaveGame* savefile ) const
	{
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_SAVE, ( *this ) )
	}
	void Restore( idRestoreGame* savefile )
	{
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_RESTORE, ( *this ) )
	}
	void WriteToSnapshot( idBitMsg& msg ) const
	{
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_WRITE, ( *this ) )
	}
	void ReadFromSnapshot( const idBitMsg& msg )
	{
		RECORD_TEST_MIXED_SCHEMA( SCHEMA_READ, ( *this ) )
	}

	// Value: four bytes, written when it is not 0, so a recorded 0 fails the check
	bool RecordValueChanged( const idRecordOut& rec ) const
	{
		return value != 0;
	}
	void WriteRecordValue( idRecordOut& rec ) const
	{
		rec.WriteInt( value );
	}
	bool ApplyRecordValue( idRecordIn& rec )
	{
		return rec.ReadInt( value );
	}
	static bool CheckRecordValue( idRecordIn& rec )
	{
		int read;
		return rec.ReadInt( read ) && read != 0;
	}
	// Both: a variable field holding one int, always written; saved as an int
	bool RecordBothChanged( const idRecordOut& rec ) const
	{
		return true;
	}
	void WriteRecordBoth( idRecordOut& rec ) const
	{
		rec.WriteInt( both );
	}
	bool ApplyRecordBoth( idRecordIn& rec )
	{
		return rec.ReadInt( both );
	}
	static bool CheckRecordBoth( idRecordIn& rec )
	{
		int read;
		return rec.ReadInt( read );
	}
	void SaveBoth( idSaveGame* savefile ) const
	{
		savefile->WriteInt( both );
	}
	void RestoreBoth( idRestoreGame* savefile )
	{
		savefile->ReadInt( both );
	}
};

static void RecordTestMixedList()
{
	static const recordFrame_t frame = { CELL_ID_NONE, vec3_origin, mat3_identity, RECORD_FRAME_MAP };
	static const idRecordMapArgs noBaseline = { NULL, NULL };
	static const char* const names[] = { RECORD_TEST_MIXED_SCHEMA( SCHEMA_RECORD_NAME, _ ) };
	verify_array_size( names, recordTestMixed_t::MIXED_RECORD_FIELDS );
	int failures = ( idStr::Cmp( names[recordTestMixed_t::RF_Value], "Value" ) != 0 || idStr::Cmp( names[recordTestMixed_t::RF_Both], "Both" ) != 0 ) ? 1 : 0;

	// the record: the section header, Value's four bytes when it changed, Both's length and four bytes
	const recordTestMixed_t source[2] = { { 11, 22, 33, 44 }, { 11, 22, 0, 44 } };
	const uint64 masks[2] = { BIT( recordTestMixed_t::RF_Value ) | BIT( recordTestMixed_t::RF_Both ), BIT( recordTestMixed_t::RF_Both ) };
	const int lengths[2] = { RECORD_SECTION_HEADER_BYTES + 4 + 2 + 4, RECORD_SECTION_HEADER_BYTES + 2 + 4 };
	int recordBytes[2] = { 0, 0 };
	for( int i = 0; i < 2; i++ )
	{
		idRecordOut out;
		out.Begin( frame, true, noBaseline, 0, "" );
		source[i].WriteRecord( out );
		recordBytes[i] = out.Length();
		idRecordIn in;
		int consumed;
		in.Begin( frame, CELL_ID_NONE, true, "" );
		bool good = !out.Overflowed() && out.NumSections() == 1 && out.Length() == lengths[i];
		good = good && in.ReadSections( out.Data(), out.Length(), 1, consumed ) && consumed == lengths[i] && in.SectionMask( 0 ) == masks[i];
		if( good )
		{
			in.BeginSectionAt( 0 );
			good = recordTestMixed_t::CheckRecordSection( in );
			in.EndSection();
			good = good && in.good;
			in.Rewind();
			recordTestMixed_t applied = { -1, -1, -1, -1 };
			good = good && applied.ApplyRecord( in ) && in.Done();
			good = good && applied.saved == -1 && applied.unsent == -1 && applied.value == ( i == 0 ? 33 : -1 ) && applied.both == 44;
		}
		failures += good ? 0 : 1;
	}

	// the save: saved and Both, eight bytes
	idFile_Memory saveFile( "recordTestMixed" );
	idFile_Memory stringFile( "recordTestMixedStrings" );
	idSaveGame save( &saveFile, &stringFile, BUILD_NUMBER );
	source[0].Save( &save );
	const int saveBytes = saveFile.Length();
	save.Close();	// appends the sound commands and trace models, which this test does not read
	idFile_Memory readFile( "recordTestMixed", ( const char* )saveFile.GetDataPtr(), saveBytes );	// the const data opens it for reading
	idRestoreGame restore( &readFile, &stringFile, BUILD_NUMBER );
	recordTestMixed_t restored = { -1, -1, -1, -1 };
	restored.Restore( &restore );
	failures += ( saveBytes != 8 || readFile.Tell() != saveBytes || restored.saved != 11 || restored.unsent != -1 || restored.value != -1 || restored.both != 44 ) ? 1 : 0;

	// the wire: no W row
	byte buffer[16];
	idBitMsg msg;
	msg.InitWrite( buffer, sizeof( buffer ) );
	source[0].WriteToSnapshot( msg );
	const int wireBytes = msg.GetSize();
	msg.BeginReading();
	restored.ReadFromSnapshot( msg );
	failures += ( wireBytes != 0 || msg.GetReadCount() != 0 ) ? 1 : 0;

	gameLocal.Printf( "RECORD_TEST %s mixedlist rows=%d recordRows=%d recordBytes=%d,%d saveBytes=%d wireBytes=%d failures=%d\n", failures == 0 ? "PASS" : "FAIL",
					  recordTestMixed_t::MIXED_FIELDS, recordTestMixed_t::MIXED_RECORD_FIELDS, recordBytes[0], recordBytes[1], saveBytes, wireBytes, failures );
}
//puncho end

//puncho start - P2b.2.3b: recordTest valuerows (K1; rev 4, goals-r1 F3). One value R row of each keyable type, with a
// KEY and a DEFAULT, spawned through SCHEMA_SPAWN and recorded as a class records. A created entry has no baseline and
// writes every row. An authored entry's def holds a value other than the schema DEFAULT for every key, and its map
// entity two more: it writes nothing while the values are the spawn's, all six rows once play has changed each (three
// of them back to their schema DEFAULT), and only FLOAT and STRING when play changed only those. Each leaves (DIFF,
// WRITE, framing, CHECK) and returns (READ onto a fresh spawn of its baseline, or onto poisoned values for the created
// entry); last, the check refuses a non-finite float and a bool byte past 1.
enum recordTestValueEnum_t
{
	RECORD_TEST_VALUE_A,
	RECORD_TEST_VALUE_B,
	RECORD_TEST_VALUE_C
};

#define RECORD_TEST_VALUE_SCHEMA( X, s ) \
	X( s, intValue,		INT,	R,	RAW,	0,	SCHEMA_STOCK,	"test_int",		"5",		NOEDIT,	OBJ ) \
	X( s, floatValue,	FLOAT,	R,	RAW,	0,	SCHEMA_STOCK,	"test_float",	"0.25",		NOEDIT,	OBJ ) \
	X( s, boolValue,	BOOL,	R,	RAW,	0,	SCHEMA_STOCK,	"test_bool",	"1",		NOEDIT,	OBJ ) \
	X( s, vecValue,		VEC3,	R,	RAW,	0,	SCHEMA_STOCK,	"test_vec",		"1 2 3",	NOEDIT,	OBJ ) \
	X( s, stringValue,	STRING,	R,	RAW,	0,	SCHEMA_STOCK,	"test_string",	"stone",	NOEDIT,	OBJ ) \
	X( s, enumValue,	ENUM,	R,	RAW,	0,	SCHEMA_STOCK,	"test_enum",	"2",		NOEDIT,	OBJ )

RECORD_TEST_VALUE_SCHEMA( SCHEMA_KEYCHECK, 0 )

struct recordTestValues_t
{
	enum
	{
		RECORD_TEST_VALUE_SCHEMA( SCHEMA_RECORD_INDEX, _ )
		VALUE_RECORD_FIELDS
	};

	int						intValue;
	float					floatValue;
	bool					boolValue;
	idVec3					vecValue;
	idStr					stringValue;
	recordTestValueEnum_t	enumValue;

	void Spawn( const idDict& spawnArgs )
	{
		RECORD_TEST_VALUE_SCHEMA( SCHEMA_SPAWN, ( *this ) )
	}
	void WriteRecord( idRecordOut& rec ) const
	{
		rec.BeginSection( RECORD_TEST_MIXED_SECTION, 1 );
		RECORD_TEST_VALUE_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
		RECORD_TEST_VALUE_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
		rec.EndSection();
	}
	bool ApplyRecord( idRecordIn& rec )
	{
		if( !rec.BeginSection( RECORD_TEST_MIXED_SECTION ) )
		{
			return false;
		}
		RECORD_TEST_VALUE_SCHEMA( SCHEMA_RECORD_READ, ( *this ) )
		rec.EndSection();
		return rec.good;
	}
	static bool CheckRecordSection( idRecordIn& rec )
	{
		RECORD_TEST_VALUE_SCHEMA( SCHEMA_RECORD_CHECK, recordTestValues_t )
		return rec.good;
	}
	bool Equals( const recordTestValues_t& other ) const
	{
		return intValue == other.intValue && floatValue == other.floatValue && boolValue == other.boolValue && vecValue == other.vecValue &&
			   stringValue == other.stringValue && enumValue == other.enumValue;
	}
};

// frames the entry's bytes into in and runs the section's check, as the store does before any apply
static bool RecordTestValueCheck( const recordFrame_t& frame, const byte* data, int length, bool created, uint64 mask, idRecordIn& in )
{
	int consumed;
	in.Begin( frame, CELL_ID_NONE, created, "" );
	if( !in.ReadSections( data, length, 1, consumed ) || consumed != length || in.SectionMask( 0 ) != mask )
	{
		return false;
	}
	in.BeginSectionAt( 0 );
	const bool good = recordTestValues_t::CheckRecordSection( in );
	in.EndSection();
	return good && in.good;
}

// one leave and return: the entry's bytes are length long with mask set (no section when mask is 0), pass the check,
// and read onto returned
static bool RecordTestValueTrip( const recordFrame_t& frame, const recordTestValues_t& left, bool created, const idRecordMapArgs& baseline, uint64 mask, int length,
								 recordTestValues_t& returned, int& bytes )
{
	idRecordOut out;
	out.Begin( frame, created, baseline, 0, "" );
	left.WriteRecord( out );
	bytes = out.Length();
	if( out.Overflowed() || out.Length() != length || out.NumSections() != ( mask != 0 ? 1 : 0 ) )
	{
		return false;
	}
	if( mask == 0 )
	{
		return true;
	}
	idRecordIn in;
	if( !RecordTestValueCheck( frame, out.Data(), out.Length(), created, mask, in ) )
	{
		return false;
	}
	in.Rewind();
	return returned.ApplyRecord( in ) && in.Done();
}

static void RecordTestValueRows()
{
	static const recordFrame_t frame = { CELL_ID_NONE, vec3_origin, mat3_identity, RECORD_FRAME_MAP };
	static const idRecordMapArgs noBaseline = { NULL, NULL };
	const uint64 allRows = BIT( recordTestValues_t::VALUE_RECORD_FIELDS ) - 1;
	int failures = 0;

	// the created entry, spawned from no keys: the schema DEFAULTs, every row written (STRING: a length, then a str)
	const idDict noArgs;
	recordTestValues_t created;
	created.Spawn( noArgs );
	failures += ( created.intValue == 5 && created.floatValue == 0.25f && created.boolValue && created.vecValue == idVec3( 1.0f, 2.0f, 3.0f ) &&
				  created.stringValue == "stone" && created.enumValue == RECORD_TEST_VALUE_C ) ? 0 : 1;
	const int createdLength = RECORD_SECTION_HEADER_BYTES + 4 + 4 + 1 + 12 + ( 2 + 1 + 5 ) + 4;
	recordTestValues_t returned = { -1, -1.0f, false, idVec3( -1.0f, -1.0f, -1.0f ), "", RECORD_TEST_VALUE_A };
	int createdBytes = 0;
	failures += ( RecordTestValueTrip( frame, created, true, noBaseline, allRows, createdLength, returned, createdBytes ) && returned.Equals( created ) ) ? 0 : 1;

	// the authored entry: its spawnArgs are the map entity's epairs over the def's keys, as an entity spawns
	idDict mapArgs, defArgs;
	mapArgs.Set( "test_float", "0.5" );
	mapArgs.Set( "test_string", "granite" );
	defArgs.Set( "test_int", "8" );
	defArgs.Set( "test_float", "0.75" );
	defArgs.Set( "test_bool", "0" );
	defArgs.Set( "test_vec", "7 8 9" );
	defArgs.Set( "test_string", "marble" );
	defArgs.Set( "test_enum", "1" );
	idDict spawnArgs = mapArgs;
	spawnArgs.SetDefaults( &defArgs );
	const idRecordMapArgs baseline = { &mapArgs, &defArgs };
	recordTestValues_t authored;
	authored.Spawn( spawnArgs );
	failures += ( authored.intValue == 8 && authored.floatValue == 0.5f && !authored.boolValue && authored.vecValue == idVec3( 7.0f, 8.0f, 9.0f ) &&
				  authored.stringValue == "granite" && authored.enumValue == RECORD_TEST_VALUE_B ) ? 0 : 1;
	int authoredBytes[3] = { -1, -1, -1 };
	returned.Spawn( spawnArgs );
	failures += ( RecordTestValueTrip( frame, authored, false, baseline, 0, 0, returned, authoredBytes[0] ) && returned.Equals( authored ) ) ? 0 : 1;
	authored.intValue = 5;
	authored.floatValue = 1.5f;
	authored.boolValue = true;
	authored.vecValue.z = 10.0f;
	authored.stringValue = "basalt";
	authored.enumValue = RECORD_TEST_VALUE_C;
	returned.Spawn( spawnArgs );
	failures += ( RecordTestValueTrip( frame, authored, false, baseline, allRows, RECORD_SECTION_HEADER_BYTES + 4 + 4 + 1 + 12 + ( 2 + 1 + 6 ) + 4, returned, authoredBytes[1] ) &&
				  returned.Equals( authored ) ) ? 0 : 1;
	// only FLOAT and STRING changed since the spawn: only their two bits
	authored.Spawn( spawnArgs );
	authored.floatValue = 1.5f;
	authored.stringValue = "basalt";
	const uint64 floatAndString = BIT( recordTestValues_t::RF_floatValue ) | BIT( recordTestValues_t::RF_stringValue );
	returned.Spawn( spawnArgs );
	failures += ( RecordTestValueTrip( frame, authored, false, baseline, floatAndString, RECORD_SECTION_HEADER_BYTES + 4 + ( 2 + 1 + 6 ), returned, authoredBytes[2] ) &&
				  returned.Equals( authored ) ) ? 0 : 1;

	// the check: the created entry with its float made infinite, then with its bool byte 2 (after the section header,
	// the int's four bytes, the float's four, the bool's one)
	idRecordOut out;
	out.Begin( frame, true, noBaseline, 0, "" );
	created.WriteRecord( out );
	int refused = 0;
	if( !out.Overflowed() && out.Length() == createdLength )
	{
		static const byte infinity[4] = { 0x00, 0x00, 0x80, 0x7f };
		const int floatAt = RECORD_SECTION_HEADER_BYTES + 4;
		byte bytes[createdLength];
		idRecordIn in;
		memcpy( bytes, out.Data(), createdLength );
		memcpy( bytes + floatAt, infinity, sizeof( infinity ) );
		refused += RecordTestValueCheck( frame, bytes, createdLength, true, allRows, in ) ? 0 : 1;
		memcpy( bytes, out.Data(), createdLength );
		bytes[floatAt + 4] = 2;
		refused += RecordTestValueCheck( frame, bytes, createdLength, true, allRows, in ) ? 0 : 1;
	}
	failures += refused == 2 ? 0 : 1;

	gameLocal.Printf( "RECORD_TEST %s valuerows recordRows=%d created=%d authored=%d,%d,%d refused=%d failures=%d\n", failures == 0 ? "PASS" : "FAIL",
					  recordTestValues_t::VALUE_RECORD_FIELDS, createdBytes, authoredBytes[0], authoredBytes[1], authoredBytes[2], refused, failures );
}
//puncho end

void Cmd_RecordTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() || args.Argc() < 2 )
	{
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "lifetime" ) == 0 && args.Argc() == 4 && idStr::Icmpn( gameLocal.GetMapName(), "maps/_test/mg/", 14 ) == 0 )
	{
		int changed = 0;
		const bool corpses = idStr::Icmp( args.Argv( 2 ), "corpses" ) == 0;
		for( int i = MAX_CLIENTS; i < MAX_GENTITIES; i++ )
		{
			idEntity* ent = gameLocal.entities[i];
			if( ent != NULL && ( corpses ? ent->IsType( idCorpse::Type ) : ent->name == args.Argv( 2 ) ) && !ent->spawnArgs.GetBool( "persist_nocap" ) )
			{
				ent->spawnArgs.SetInt( "persist_lifetime", atoi( args.Argv( 3 ) ) );
				changed++;
			}
		}
		gameLocal.Printf( "RECORD_TEST %s lifetime targets=%d\n", changed > 0 ? "PASS" : "FAIL", changed );
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "codec" ) == 0 )
	{
		worldStore.TestCodec();
		return;
	}
	//puncho - P2b.1.4: recordTest recipe, the recipe codec against SetMatchGameData (idMapGraphDirector::TestRecipe)
	if( idStr::Icmp( args.Argv( 1 ), "recipe" ) == 0 )
	{
		mapGraphDirector.TestRecipe( gameLocal.GetMapName() );
		return;
	}
	//puncho start - P2b.2.3a: recordTest mixedlist; its save closes the way a save does, with the map's sound world
	if( idStr::Icmp( args.Argv( 1 ), "mixedlist" ) == 0 )
	{
		if( gameLocal.GameState() != GAMESTATE_ACTIVE )
		{
			gameLocal.Printf( "RECORD_TEST FAIL mixedlist needs a map\n" );
			return;
		}
		RecordTestMixedList();
		return;
	}
	//puncho end
	//puncho start - P2b.2.3b: recordTest valuerows, records and dicts only
	if( idStr::Icmp( args.Argv( 1 ), "valuerows" ) == 0 )
	{
		RecordTestValueRows();
		return;
	}
	//puncho end
	//puncho start - P2b.1.2: recordTest fuzz <n> <seed>. The current map committed (PrepareSave), then n mutants of the
	// store's records from idRandom( seed ), each through the reader and the check ApplyCurrentMap runs before any apply
	// (RecordScanChunk, the record's identity, each entry's check, an authored entry's sections against its entity).
	// Kinds: a bit flipped, a byte overwritten, a truncation, the version, numEntries, a mask bit past the list, a
	// reserved flag bit, a header cellId on the reserved layer that is neither 0 nor 1, a section byte count past the
	// chunk, a MIGRATED flag that disagrees with Pose.cellId, a section id twice in an entry. VERSION/CELL/BYTES must
	// fail scanning; MASK/FLAGS/MIGRATED/SECTION_ID must fail scanning or their targeted entry's check.
	// ENTRIES and the untargeted kinds may survive as long as nothing crashes. Each unmutated record must
	// round-trip byte for byte (read, then written again).
	if( idStr::Icmp( args.Argv( 1 ), "fuzz" ) == 0 && args.Argc() == 4 )
	{
		const int count = Max( 0, atoi( args.Argv( 2 ) ) );
		const int seed = atoi( args.Argv( 3 ) );
		worldStore.PrepareSave();
		const uint64 nextIdentity = worldStore.GetNextCreatedId();
		bool corpusValid = true;
		bool roundtrip = worldStore.NumMapRecords() > 0;
		for( int i = 0; i < worldStore.NumMapRecords(); i++ )
		{
			const idList<byte, TAG_GAME>& bytes = worldStore.MapRecordBytes( i );
			mrecHeader_t original;
			idList<mrecEntry_t, TAG_GAME> originalEntries;
			idStr originalReason;
			if( !RecordScanChunk( bytes.Ptr(), bytes.Num(), nextIdentity, original, originalEntries, originalReason ) )
			{
				corpusValid = false;
				gameLocal.Warning( "recordTest fuzz: source %d: %s", i, originalReason.c_str() );
			}
			for( int e = 0; e < originalEntries.Num(); e++ )
			{
				if( !originalEntries[e].valid )
				{
					corpusValid = false;
					gameLocal.Warning( "recordTest fuzz: source %d entry %d: %s", i, e, originalEntries[e].reason.c_str() );
				}
			}
			idFile_Memory rewritten;
			roundtrip &= RecordRewriteChunk( bytes.Ptr(), bytes.Num(), nextIdentity, rewritten ) && rewritten.Length() == bytes.Num() && memcmp( rewritten.GetDataPtr(), bytes.Ptr(), bytes.Num() ) == 0;
		}
		enum { FUZZ_FLIP, FUZZ_BYTE, FUZZ_TRUNCATE, FUZZ_VERSION, FUZZ_ENTRIES, FUZZ_MASK, FUZZ_FLAGS, FUZZ_CELL, FUZZ_BYTES, FUZZ_MIGRATED, FUZZ_SECTION_ID, FUZZ_KINDS };
		idRandom rng( seed );
		int dropped = 0, accepted = 0, missed = 0, skipped = 0;
		int kinds[FUZZ_KINDS], changed[FUZZ_KINDS];
		memset( changed, 0, sizeof( changed ) );
		memset( kinds, 0, sizeof( kinds ) );
		mrecHeader_t header;
		idList<mrecEntry_t, TAG_GAME> entries;
		idStr reason;
		idRecordIn rec;
		for( int m = 0; m < count && corpusValid && worldStore.NumMapRecords() > 0; m++ )
		{
			const idList<byte, TAG_GAME>& source = worldStore.MapRecordBytes( RecordFuzzRandom( rng, worldStore.NumMapRecords() ) );
			idList<byte, TAG_GAME> bytes = source;
			const int length = bytes.Num();
			const int kind = RecordFuzzRandom( rng, FUZZ_KINDS );
			int offset = RecordFuzzRandom( rng, length );
			// Locate targets only in a successfully scanned source; a malformed corpus must not become test UB.
			if( !RecordScanChunk( source.Ptr(), length, nextIdentity, header, entries, reason ) )
			{
				corpusValid = false;
				break;
			}
			const int worldBytes = header.world.Length(), unitBytes = header.unit.Length();
			int target = entries.Num() > 0 ? RecordFuzzRandom( rng, entries.Num() ) : -1;
			int newLength = length;
			bool mustDrop = kind > FUZZ_TRUNCATE;
			switch( kind )
			{
				case FUZZ_FLIP:
					bytes[offset] ^= ( byte )( 1 << RecordFuzzRandom( rng, 8 ) );
					break;
				case FUZZ_BYTE:
					bytes[offset] ^= ( byte )( 1 + RecordFuzzRandom( rng, 255 ) );
					break;
				case FUZZ_TRUNCATE:
					newLength = offset;
					break;
				case FUZZ_VERSION:
					offset = 0;
					bytes[0] = ( byte )( RecordFuzzRandom( rng, 2 ) ? 2 : 4 + RecordFuzzRandom( rng, 200 ) );
					bytes[1] = 0;
					break;
				case FUZZ_ENTRIES:
				{
					// numEntries, the header's last field: one more or one fewer may still frame; the count is not a check
					const int at = MREC_HEADER_NUMENTRIES_OFFSET + worldBytes + unitBytes;
					offset = at;
					const uint32 value = ( uint32 )( header.numEntries + ( RecordFuzzRandom( rng, 2 ) ? 1 : 0xffffffffu ) );
					for( int b = 0; b < 4; b++ )
					{
						bytes[at + b] = ( byte )( value >> ( b * 8 ) );
					}
					mustDrop = false;
					break;
				}
				case FUZZ_MASK:
				case FUZZ_BYTES:
				{
					// Choose among actual sections, including later class levels and created entries; REMOVED has none.
					idList<int, TAG_GAME> sectionEntries, sectionOffsets;
					for( int e = 0; e < entries.Num(); e++ )
					{
						int at = entries[e].sectionsOffset;
						for( int s = 0; s < entries[e].numSections; s++ )
						{
							const int fields = RecordSectionFields( bytes[at] );
							if( kind == FUZZ_MASK ? ( fields > 0 && fields < 64 ) : length - at - RECORD_SECTION_HEADER_BYTES < 65535 )
							{
								sectionEntries.Append( e );
								sectionOffsets.Append( at );
							}
							at += RECORD_SECTION_HEADER_BYTES + bytes[at + 10] + ( bytes[at + 11] << 8 );
						}
					}
					if( sectionOffsets.Num() == 0 )
					{
						mustDrop = false;
						skipped++;
						break;
					}
					const int section = RecordFuzzRandom( rng, sectionOffsets.Num() );
					target = sectionEntries[section];
					const int at = sectionOffsets[section];
					if( kind == FUZZ_MASK )
					{
						const int fields = RecordSectionFields( bytes[at] );
						const int bit = fields + RecordFuzzRandom( rng, 64 - fields );
						offset = at + 2 + bit / 8;
						bytes[offset] |= ( byte )( 1 << ( bit & 7 ) );
					}
					else
					{
						// Smallest representable size that certainly exceeds the remaining chunk, without clamping.
						const int value = length - at - RECORD_SECTION_HEADER_BYTES + 1;
						offset = at + 10;
						bytes[at + 10] = ( byte )value;
						bytes[at + 11] = ( byte )( value >> 8 );
					}
					break;
				}
				case FUZZ_FLAGS:
				{
					if( target < 0 )
					{
						mustDrop = false;
						skipped++;
						break;
					}
					offset = entries[target].sectionsOffset - 2;
					bytes[offset] |= ( byte )( 1 << ( 2 + RecordFuzzRandom( rng, 6 ) ) );
					break;
				}
				case FUZZ_MIGRATED:
				{
					// MIGRATED on an entry whose Pose.cellId is the record's (or that has no Pose, or is created)
					if( target < 0 )
					{
						mustDrop = false;
						skipped++;
						break;
					}
					offset = entries[target].sectionsOffset - 2;
					bytes[offset] ^= ( byte )RECORD_ENTRY_MIGRATED;
					break;
				}
				case FUZZ_SECTION_ID:
				{
					// an earlier section's id copied into a later one of the same entry: the "section twice" rule
					idList<int, TAG_GAME> multi;
					for( int e = 0; e < entries.Num(); e++ )
					{
						if( entries[e].numSections >= 2 )
						{
							multi.Append( e );
						}
					}
					if( multi.Num() == 0 )
					{
						mustDrop = false;
						skipped++;
						break;
					}
					target = multi[RecordFuzzRandom( rng, multi.Num() )];
					idList<int, TAG_GAME> headers;
					int at = entries[target].sectionsOffset;
					for( int s = 0; s < entries[target].numSections; s++ )
					{
						headers.Append( at );
						at += RECORD_SECTION_HEADER_BYTES + bytes[at + 10] + ( bytes[at + 11] << 8 );
					}
					const int later = 1 + RecordFuzzRandom( rng, headers.Num() - 1 );
					offset = headers[later];
					bytes[offset] = bytes[headers[RecordFuzzRandom( rng, later )]];
					break;
				}
				case FUZZ_CELL:
				{
					const int at = MREC_HEADER_CELLID_OFFSET + worldBytes;
					offset = at;
					const uint32 value = 2 + ( uint32 )RecordFuzzRandom( rng, 0xfffffe );
					for( int b = 0; b < 4; b++ )
					{
						bytes[at + b] = ( byte )( value >> ( b * 8 ) );
					}
					break;
				}
			}
			kinds[kind]++;
			changed[kind] += newLength != length || memcmp( bytes.Ptr(), source.Ptr(), length ) != 0 ? 1 : 0;
			// The codec oracle is separate: a foreign node must not hide a missed validator in the hub record.
			reason.Clear();
			const bool scanned = RecordScanChunk( bytes.Ptr(), newLength, nextIdentity, header, entries, reason );
			const bool framed = scanned && header.node == worldStore.GetCurrentNode() && header.cellId == CELL_ID_NONE;
			int bad = framed ? 0 : 1;
			const int targetValid = scanned && target >= 0 && target < entries.Num() ? entries[target].valid : -1;
			for( int e = 0; framed && e < entries.Num(); e++ )
			{
				bool valid = entries[e].valid;
				if( valid && !entries[e].created && !( entries[e].flags & RECORD_ENTRY_REMOVED ) )
				{
					const int row = worldStore.FindSpawnRow( entries[e].ordinalHint );
					const mapSpawnRow_t* spawn = row >= 0 ? &worldStore.SpawnRow( row ) : NULL;
					idEntity* ent = spawn != NULL ? gameLocal.entities[spawn->entityNumber] : NULL;
					if( ent != NULL && gameLocal.GetSpawnId( ent ) == spawn->spawnId )
					{
						const recordFrame_t frame = RecordChunkFrame( header.cellId );
						RecordFrameEntry( bytes.Ptr(), header.cellId, frame, entries[e], ent->GetEntityDefName(), rec );
						valid = RecordSectionsFit( ent, rec );
					}
				}
				bad += valid ? 0 : 1;
				accepted += valid ? 1 : 0;
			}
			dropped += bad;
			// VERSION/CELL/BYTES must fail scanning; unrelated invalid entries or node mismatch never satisfy them.
			const bool hit = !scanned || ( ( kind == FUZZ_MASK || kind == FUZZ_FLAGS || kind == FUZZ_MIGRATED || kind == FUZZ_SECTION_ID ) && targetValid == 0 );
			if( mustDrop && !hit )
			{
				missed++;
				gameLocal.Printf( "RECORD_FUZZ missed mutant %d kind %d offset %d\n", m, kind, offset );
			}
		}
		bool covered = true;
		for( int k = 0; k < FUZZ_KINDS; k++ )
		{
			if( kinds[k] > 0 && changed[k] == 0 )
			{
				covered = false;
				gameLocal.Warning( "recordTest fuzz: kind %d attempted %d times without changing bytes", k, kinds[k] );
			}
		}
		const bool pass = corpusValid && covered && roundtrip && missed == 0 && count > 0;
		gameLocal.Printf( "RECORD_FUZZ kinds flip=%d byte=%d truncate=%d version=%d entries=%d mask=%d flags=%d cell=%d bytes=%d migrated=%d section=%d skipped=%d missed=%d\n", kinds[FUZZ_FLIP], kinds[FUZZ_BYTE], kinds[FUZZ_TRUNCATE], kinds[FUZZ_VERSION], kinds[FUZZ_ENTRIES], kinds[FUZZ_MASK], kinds[FUZZ_FLAGS], kinds[FUZZ_CELL], kinds[FUZZ_BYTES], kinds[FUZZ_MIGRATED], kinds[FUZZ_SECTION_ID], skipped, missed );
		gameLocal.Printf( "RECORD_FUZZ %s n=%d seed=%d dropped=%d accepted=%d roundtrip=%s\n", pass ? "PASS" : "FAIL", count, seed, dropped, accepted, roundtrip ? "equal" : "DIFF" );
		return;
	}
	//puncho end
	if( idStr::Icmp( args.Argv( 1 ), "pose" ) == 0 && args.Argc() == 6 )
	{
		idEntity* ent = gameLocal.FindEntity( args.Argv( 2 ) );
		if( ent == NULL )
		{
			recordTestFailures++;
			gameLocal.Printf( "RECORD_TEST FAIL missing pose target\n" );
			return;
		}
		ent->SetOrigin( idVec3( atof( args.Argv( 3 ) ), atof( args.Argv( 4 ) ), atof( args.Argv( 5 ) ) ) );
		ent->GetPhysics()->PutToRest();
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "exit" ) == 0 && args.Argc() == 3 )
	{
		if( !mapGraphDirector.RequestTransition( args.Argv( 2 ) ) )
		{
			recordTestFailures++;
			gameLocal.Printf( "RECORD_TEST FAIL refused graph exit\n" );
		}
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "corpses" ) == 0 && args.Argc() == 3 )
	{
		int count = 0;
		for( idEntity* ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
		{
			count += ent->IsType( idCorpse::Type ) ? 1 : 0;
		}
		gameLocal.Printf( "RECORD_TEST %s corpses=%d expected=%s\n", count == atoi( args.Argv( 2 ) ) ? "PASS" : "WAIT", count, args.Argv( 2 ) );
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "flag" ) == 0 && args.Argc() == 4 )
	{
		const int value = mapGraphDirector.GetFlag( args.Argv( 2 ) );
		const bool equal = value == atoi( args.Argv( 3 ) );
		if( !equal )
		{
			recordTestFailures++;
		}
		gameLocal.Printf( "RECORD_TEST %s flag=%s value=%d expected=%s\n", equal ? "PASS" : "FAIL", args.Argv( 2 ), value, args.Argv( 3 ) );
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "node" ) == 0 && args.Argc() == 3 )
	{
		const bool equal = worldStore.GetCurrentNode() == atoi( args.Argv( 2 ) );
		if( !equal )
		{
			recordTestFailures++;
		}
		gameLocal.Printf( "RECORD_TEST %s node=%d expected=%s\n", equal ? "PASS" : "FAIL", worldStore.GetCurrentNode(), args.Argv( 2 ) );
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "exists" ) == 0 && args.Argc() == 4 )
	{
		const bool exists = gameLocal.FindEntity( args.Argv( 2 ) ) != NULL;
		const bool equal = exists == ( atoi( args.Argv( 3 ) ) != 0 );
		if( !equal )
		{
			recordTestFailures++;
		}
		gameLocal.Printf( "RECORD_TEST %s entity=%s exists=%d\n", equal ? "PASS" : "FAIL", args.Argv( 2 ), exists );
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "kill" ) == 0 && args.Argc() == 3 )
	{
		idEntity* ent = gameLocal.FindEntity( args.Argv( 2 ) );
		if( ent != NULL && ent->IsType( idAI::Type ) )
		{
			ent->Show();
			ent->health = 1;
			ent->Damage( gameLocal.GetLocalPlayer(), gameLocal.GetLocalPlayer(), vec3_origin, "damage_bullet_pistol", 1.0f, INVALID_JOINT );
		}
		else
		{
			recordTestFailures++;
			gameLocal.Printf( "RECORD_TEST FAIL missing kill target\n" );
		}
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "bind_count" ) == 0 && args.Argc() == 3 )
	{
		int count = 0;
		for( idEntity* ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
		{
			if( ent->mapSpawnIndex < 0 && ent->GetBindMaster() != NULL && ent->worldCreatedId != 0 )
			{
				count++;
			}
		}
		const bool equal = count == atoi( args.Argv( 2 ) );
		if( !equal )
		{
			recordTestFailures++;
		}
		gameLocal.Printf( "RECORD_TEST %s created_binds=%d expected=%s\n", equal ? "PASS" : "FAIL", count, args.Argv( 2 ) );
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "capture" ) == 0 )
	{
		recordTestBaseline.Clear();
		recordTestMap = gameLocal.GetMapName();
		recordTestFailures = 0;
		for( int i = 0; i < worldStore.NumSpawnRows(); i++ )
		{
			const mapSpawnRow_t& row = worldStore.SpawnRow( i );
			idEntity* ent = gameLocal.entities[row.entityNumber];
			recordTestRow_t expected;
			expected.ordinal = row.ordinal;
			expected.present = ent != NULL && gameLocal.GetSpawnId( ent ) == row.spawnId;
			expected.health = expected.present ? ent->health : 0;
			expected.hidden = expected.present && ent->IsHidden();
			expected.origin = expected.present ? ent->GetPhysics()->GetOrigin() : vec3_origin;
			expected.poseCRC = 0;
			if( expected.present && ent->IsType( idCorpse::Type ) )
			{
				idFile_Memory pose;
				static_cast<idCorpse*>( ent )->WritePose( &pose );
				expected.poseCRC = CRC32_BlockChecksum( pose.GetDataPtr(), pose.Length() );
			}
			recordTestBaseline.Append( expected );
		}
		gameLocal.Printf( "RECORD_TEST CAPTURE %s %d rows\n", recordTestMap.c_str(), recordTestBaseline.Num() );
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "compare" ) == 0 )
	{
		int failures = 0;
		if( recordTestBaseline.Num() == 0 || recordTestMap != gameLocal.GetMapName() || recordTestBaseline.Num() != worldStore.NumSpawnRows() || gameLocal.IsMapTransitionActive() )
		{
			failures++;
			gameLocal.Printf( "RECORD_TEST identity mismatch expected=%s actual=%s rows=%d/%d pending=%d\n", recordTestMap.c_str(), gameLocal.GetMapName(), recordTestBaseline.Num(), worldStore.NumSpawnRows(), gameLocal.IsMapTransitionActive() );
		}
		for( int i = 0; i < recordTestBaseline.Num() && i < worldStore.NumSpawnRows(); i++ )
		{
			const recordTestRow_t& expected = recordTestBaseline[i];
			const mapSpawnRow_t& row = worldStore.SpawnRow( i );
			idEntity* ent = gameLocal.entities[row.entityNumber];
			const bool present = ent != NULL && gameLocal.GetSpawnId( ent ) == row.spawnId;
			unsigned int poseCRC = 0;
			if( present && ent->IsType( idCorpse::Type ) )
			{
				idFile_Memory pose;
				static_cast<idCorpse*>( ent )->WritePose( &pose );
				poseCRC = CRC32_BlockChecksum( pose.GetDataPtr(), pose.Length() );
			}
			if( poseCRC != expected.poseCRC || row.ordinal != expected.ordinal || present != expected.present || ( present && ( ent->health != expected.health || ent->IsHidden() != expected.hidden || !ent->GetPhysics()->GetOrigin().Compare( expected.origin, 0.0001f ) ) ) )
			{
				failures++;
				gameLocal.Printf( "RECORD_TEST mismatch ordinal %d present=%d/%d health=%d/%d hidden=%d/%d origin=%s/%s\n", expected.ordinal, present, expected.present, present ? ent->health : 0, expected.health, present && ent->IsHidden(), expected.hidden, present ? ent->GetPhysics()->GetOrigin().ToString() : "absent", expected.origin.ToString() );
			}
		}
		recordTestFailures += failures;
		gameLocal.Printf( "RECORD_TEST %s %s changed_rows=%d total_failures=%d\n", failures == 0 ? "PASS" : "FAIL", args.Argc() > 2 ? args.Argv( 2 ) : "compare", failures, recordTestFailures );
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "finish" ) == 0 )
	{
		gameLocal.Printf( "RECORD_TEST COMPLETE %s total_failures=%d\n", recordTestFailures == 0 && recordTestBaseline.Num() > 0 ? "PASS" : "FAIL", recordTestFailures );
	}
}
#endif

void Cmd_ListMapRecords_f( const idCmdArgs& args )
{
	worldStore.ListRecords();
	//puncho start - P2b.1.3: the spawnArgs keys builds before RECORD_IDENTITY kept the world identity in
	// (idEntity::NumLegacyWorldKeys); a load deletes them and nothing writes them, so 0
	int legacyKeys = 0;
	for( idEntity* ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		legacyKeys += ent->NumLegacyWorldKeys();
	}
	gameLocal.Printf( "record legacy keys=%d\n", legacyKeys );
	//puncho end
}

void Cmd_SetWorldTime_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 || !gameLocal.CheatsOk() )
	{
		return;
	}
	const int64 value = strtoll( args.Argv( 1 ), NULL, 10 );
	if( value < 0 )
	{
		return;
	}
	gameLocal.SetWorldTimeBase( value - gameLocal.fast.time );
}

//puncho start - P2b.1.0: the reference instruments. A row after its ordinal: Phase 2's columns with their text kept, then
// the physics axis as a compressed quaternion and the record states, each empty where the entity's class has none
static void DumpMapStateRow( idFile* out, idEntity* ent )
{
	const idVec3& origin = ent->GetPhysics()->GetOrigin();
	const idCQuat axis = ent->GetPhysics()->GetAxis().ToCQuat();
	out->Printf( "%s,%s,%d,%d,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,", ent->name.c_str(), ent->GetEntityDefName(), ent->health, ent->IsHidden(), origin.x, origin.y, origin.z, axis.x, axis.y, axis.z );
	if( ent->IsType( idMover_Binary::Type ) )
	{
		out->Printf( "%d,%d,", static_cast<idMover_Binary*>( ent )->RecordMoverState(), ent->spawnArgs.GetInt( "locked" ) );
	}
	else
	{
		out->Printf( ",," );
	}
	if( ent->IsType( idDamagable::Type ) )
	{
		out->Printf( "%d,", static_cast<idDamagable*>( ent )->RecordBroken() );
	}
	else
	{
		out->Printf( "," );
	}
	if( ent->IsType( idElevator::Type ) )
	{
		out->Printf( "%d", static_cast<idElevator*>( ent )->RecordFloor() );
	}
	out->Printf( "\n" );
}

struct dumpCreatedRow_t
{
	uint64		id;
	idEntity*	ent;
};

class idSortDumpCreated : public idSort_Quick<dumpCreatedRow_t, idSortDumpCreated>
{
public:
	int Compare( const dumpCreatedRow_t& a, const dumpCreatedRow_t& b ) const
	{
		if( a.id != b.id )
		{
			return a.id < b.id ? -1 : 1;
		}
		return a.ent->entityNumber - b.ent->entityNumber;
	}
};
//puncho end

void Cmd_DumpMapState_f( const idCmdArgs& args )
{
	if( args.Argc() > 2 )
	{
		gameLocal.Printf( "usage: dumpMapState [tag|path]\n" );
		return;
	}
	idStr outPath;
	if( args.Argc() == 2 && ( strchr( args.Argv( 1 ), '/' ) != NULL || strchr( args.Argv( 1 ), '\\' ) != NULL ) )
	{
		outPath = args.Argv( 1 );
	}
	else
	{
		idStr stem = ( args.Argc() == 2 && args.Argv( 1 )[ 0 ] != '\0' ) ? idStr( args.Argv( 1 ) ) : idStr( "mapstate" );
		stem.StripFileExtension();
		outPath = FS_BuildDebugFilePath( "game", stem.c_str(), "csv", true, "fs_savepath" );
	}
	idFile* out = fileSystem->OpenFileWrite( outPath.c_str(), "fs_savepath" );
	if( out == NULL )
	{
		gameLocal.Printf( "dumpMapState: can't write %s\n", outPath.c_str() );
		return;
	}
	out->Printf( "ordinal,name,def,health,hidden,x,y,z,qx,qy,qz,moverPos,locked,broken,floor\n" );	//puncho - P2b.1.0: seven state columns
	for( int i = 0; i < worldStore.NumSpawnRows(); i++ )
	{
		const mapSpawnRow_t& row = worldStore.SpawnRow( i );
		idEntity* ent = gameLocal.entities[row.entityNumber];
		if( ent == NULL || gameLocal.GetSpawnId( ent ) != row.spawnId )
		{
			out->Printf( "%d,REMOVED,,,,,,,,,,,,,\n", row.ordinal );
			continue;
		}
		out->Printf( "%d,", row.ordinal );
		DumpMapStateRow( out, ent );
	}
	//puncho start - P2b.1.0: a row per created entity, by created id, after the map rows; stamped with a created id by a
	// carry, an authored entity keeps only its map row
	idList<dumpCreatedRow_t, TAG_GAME> created;
	for( idEntity* ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		const uint64 id = ent->worldCreatedId;
		if( ent->mapSpawnIndex < 0 && id != 0 )
		{
			dumpCreatedRow_t& row = created.Alloc();
			row.id = id;
			row.ent = ent;
		}
	}
	created.SortWithTemplate( idSortDumpCreated() );
	for( int i = 0; i < created.Num(); i++ )
	{
		out->Printf( "C%llu,", ( unsigned long long )created[i].id );
		DumpMapStateRow( out, created[i].ent );
	}
	//puncho end
	fileSystem->CloseFile( out );
	gameLocal.Printf( "dumpMapState: wrote %s\n", outPath.c_str() );
}

#if !defined( ID_RETAIL )
//puncho - P2b.1.0: the world store's chunks raw and decoded, with the recipe bytes; idWorldStore::DumpRecords has the format
void Cmd_RecordDump_f( const idCmdArgs& args )
{
	if( args.Argc() > 2 )
	{
		gameLocal.Printf( "usage: recordDump [tag|path]\n" );
		return;
	}
	idStr outPath;
	if( args.Argc() == 2 && ( strchr( args.Argv( 1 ), '/' ) != NULL || strchr( args.Argv( 1 ), '\\' ) != NULL ) )
	{
		outPath = args.Argv( 1 );
	}
	else
	{
		idStr stem = ( args.Argc() == 2 && args.Argv( 1 )[ 0 ] != '\0' ) ? idStr( args.Argv( 1 ) ) : idStr( "record" );
		stem.StripFileExtension();
		outPath = FS_BuildDebugFilePath( "game", stem.c_str(), "txt", true, "fs_savepath" );
	}
	idFile* out = fileSystem->OpenFileWrite( outPath.c_str(), "fs_savepath" );
	if( out == NULL )
	{
		gameLocal.Printf( "recordDump: can't write %s\n", outPath.c_str() );
		return;
	}
	FS_WriteDebugFileHeader( out, "// " );
	worldStore.DumpRecords( out );
	fileSystem->CloseFile( out );
	gameLocal.Printf( "recordDump: wrote %s\n", outPath.c_str() );
}
#endif

void Cmd_ListTransition_f( const idCmdArgs& args )
{
	gameLocal.ListTransition();
}

#if !defined( ID_RETAIL )	//puncho - dev guard (P2b.1.1a): the transition fixtures are test scaffolding
bool QueueTransitionTestParty( const mapTransition_t& request, bool farPeer );

void Cmd_TestPartyPlacement_f( const idCmdArgs& args )
{
	if( common->IsClient() || !gameLocal.CheatsOk() || args.Argc() != 5 )
	{
		gameLocal.Printf( "usage: testPartyPlacement <map> <departure> <arrival> <farPeer 0/1> (server only)\n" );
		return;
	}
	if( gameLocal.mapLandmarks.FindLandmark( args.Argv( 2 ) ) == NULL )
	{
		gameLocal.Printf( "testPartyPlacement: missing landmark\n" );
		return;
	}
	int count = 0;
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		count += gameLocal.entities[i] != NULL && gameLocal.entities[i]->IsType( idPlayer::Type );
	}
	if( count < 1 || count > 2 )
	{
		gameLocal.Printf( "testPartyPlacement: fixture requires one or two players\n" );
		return;
	}
	mapTransition_t request;
	request.nextMap = args.Argv( 1 );
	request.departLandmark = args.Argv( 2 );
	request.arrivalLandmark = args.Argv( 3 );
	QueueTransitionTestParty( request, atoi( args.Argv( 4 ) ) != 0 );
}

void Cmd_TransitionTest_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 || common->IsClient() )
	{
		gameLocal.Printf( "usage: transitionTest <map> <departure> [arrival] (server only)\n" );
		return;
	}
	mapTransition_t request;
	request.nextMap = args.Argv( 1 );
	request.departLandmark = args.Argv( 2 );
	request.arrivalLandmark = args.Argc() > 3 ? args.Argv( 3 ) : args.Argv( 2 );
	gameLocal.BeginMapTransition( request );
}
#endif

//puncho start - R1.1: non-retail event census and incremental pool/pass refusal fixtures
#if !defined( ID_RETAIL )
void Cmd_ListEvents_f( const idCmdArgs& args )
{
	idEvent::ListEvents();
}

static bool ParseEventDecimal( const char* s, int limit, int& out )
{
	if( *s == '\0' )
	{
		return false;
	}
	int n = 0;
	for( ; *s != '\0'; s++ )
	{
		if( *s < '0' || *s > '9' )
		{
			return false;
		}
		const int d = *s - '0';
		if( n > limit / 10 || ( n == limit / 10 && d > limit % 10 ) )
		{
			return false;
		}
		n = n * 10 + d;
	}
	out = n;
	return true;
}

static bool EventCommandReady( const char* cmd )
{
	if( common->IsMultiplayer() || common->IsClient() )
	{
		gameLocal.Printf( "%s: authoritative single player only\n", cmd );
		return false;
	}
	if( gameLocal.GameState() != GAMESTATE_ACTIVE || !idEvent::initialized )
	{
		gameLocal.Printf( "%s: no active map\n", cmd );
		return false;
	}
	if( !idEvent::Quiescent() )
	{
		gameLocal.Printf( "%s: refused while an event frame is open\n", cmd );
		return false;
	}
	return true;
}

static idEntity* SpawnEventTarget( const char* cmd, bool fast, const idEventDef* ev )
{
	idDict args;
	args.Set( "classname", "eventTarget" );	// no such entityDef: spawn idTarget by type, as testSpawnChurn does
	idEntity* ent = gameLocal.SpawnEntityType( idTarget::Type, &args );
	if( ent == NULL )
	{
		gameLocal.Printf( "%s: target spawn failed\n", cmd );
		return NULL;
	}
	if( fast )
	{
		ent->SetTimeGroup( TIME_GROUP2 );
	}
	if( !ent->RespondsTo( *ev ) )
	{
		gameLocal.Printf( "%s: target does not respond to '%s'\n", cmd, ev->GetName() );
		delete ent;
		return NULL;
	}
	// Retain the target for map teardown and save/load; a remove post would change admission.
	return ent;
}

void Cmd_EventStorm_f( const idCmdArgs& args )
{
	if( !EventCommandReady( "eventStorm" ) )
	{
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: eventStorm <count 0..65536> [delay ms] [fast]\n" );
		return;
	}
	int n;
	if( !ParseEventDecimal( args.Argv( 1 ), 65536, n ) )
	{
		gameLocal.Printf( "eventStorm: count '%s' is not a decimal from 0 to 65536\n", args.Argv( 1 ) );
		return;
	}
	int arg = 2;
	int ms = 0;
	bool fast = false;
	if( arg < args.Argc() && idStr::Icmp( args.Argv( arg ), "fast" ) != 0 )
	{
		if( !ParseEventDecimal( args.Argv( arg ), INT_MAX, ms ) )
		{
			gameLocal.Printf( "eventStorm: delay '%s' is not a decimal from 0 to 2147483647 ms\n", args.Argv( arg ) );
			return;
		}
		arg++;
	}
	if( arg < args.Argc() && idStr::Icmp( args.Argv( arg ), "fast" ) == 0 )
	{
		fast = true;
		arg++;
	}
	if( arg != args.Argc() )
	{
		gameLocal.Printf( "usage: eventStorm <count 0..65536> [delay ms] [fast]\n" );
		return;
	}
	const int now = gameLocal.GetTimeGroupTime( fast ? TIME_GROUP2 : TIME_GROUP1 );
	if( ( int64 )now + ms > INT_MAX )
	{
		gameLocal.Printf( "eventStorm: %s time %d + delay %d ms passes 2147483647\n", fast ? "fast" : "slow", now, ms );
		return;
	}
	if( n == 0 )
	{
		gameLocal.Printf( "eventStorm: posted 0 of 0 to the %s queue, no target (allocated %d)\n", fast ? "fast" : "slow", idEvent::NumAllocated() );
		return;
	}
	idEntity* target = SpawnEventTarget( "eventStorm", fast, &EV_Hide );
	if( target == NULL )
	{
		return;
	}
	if( !target->RespondsTo( EV_Show ) )
	{
		gameLocal.Printf( "%s: target does not respond to '%s'\n", "eventStorm", EV_Show.GetName() );
		delete target;
		return;
	}
	const int before = idEvent::NumAllocated();
	SetTimeState ts( target->GetTimeGroup() );
	const uint64 start = Sys_Microseconds();
	uint64 postedAt = start;	// the last admitted post: the refusal's error has unloaded the map before the catch runs
	int posted = 0;
	try
	{
		for( ; posted < n; posted++ )
		{
			target->PostEventMS( ( posted & 1 ) ? &EV_Show : &EV_Hide, ms );
			postedAt = Sys_Microseconds();
		}
	}
	catch( idException& )
	{
		// The partial count is the E - Q oracle; preserve the allocator's refusal and unwind.
		gameLocal.Printf( "eventStorm: posted %d of %d to the %s queue at +%d ms in %llu us before the refusal (allocated %d before)\n", posted, n, fast ? "fast" : "slow", ms, ( unsigned long long )( postedAt - start ), before );
		throw;
	}
	gameLocal.Printf( "eventStorm: posted %d of %d to the %s queue at +%d ms in %llu us (allocated %d before, %d after)\n", posted, n, fast ? "fast" : "slow", ms, ( unsigned long long )( postedAt - start ), before, idEvent::NumAllocated() );
}

void Cmd_EventChain_f( const idCmdArgs& args )
{
	if( !EventCommandReady( "eventChain" ) )
	{
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: eventChain <count 0..65536> [fast]\n" );
		return;
	}
	int n;
	if( !ParseEventDecimal( args.Argv( 1 ), 65536, n ) )
	{
		gameLocal.Printf( "eventChain: count '%s' is not a decimal from 0 to 65536\n", args.Argv( 1 ) );
		return;
	}
	int arg = 2;
	bool fast = false;
	if( arg < args.Argc() && idStr::Icmp( args.Argv( arg ), "fast" ) == 0 )
	{
		fast = true;
		arg++;
	}
	if( arg != args.Argc() )
	{
		gameLocal.Printf( "usage: eventChain <count 0..65536> [fast]\n" );
		return;
	}
	if( n == 0 )
	{
		gameLocal.Printf( "eventChain: posted no chain to the %s queue, no target (allocated %d)\n", fast ? "fast" : "slow", idEvent::NumAllocated() );
		return;
	}
	idEntity* target = SpawnEventTarget( "eventChain", fast, &EV_StormChain );
	if( target == NULL )
	{
		return;
	}
	const int before = idEvent::NumAllocated();
	SetTimeState ts( target->GetTimeGroup() );
	target->PostEventMS( &EV_StormChain, 0, n );
	gameLocal.Printf( "eventChain: posted a chain of %d links to the %s queue (allocated %d before, %d after)\n", n, fast ? "fast" : "slow", before, idEvent::NumAllocated() );
}

/*
==================
Cmd_PoseCacheTest_f

WP-F1 Gate F1-A same-tic ModelTrace freshness test + Gate AD2-3 animated joints CRC dump.
1) Computes a deterministic CRC32 over every active idAnimatedEntity's renderEntity.joints[] (before mutating
   anything, so running at identical fixed tics with r_poseBatchSort 0 vs 1 compares bit-exact joints).
2) Picks an active animated entity with >= 2 anims, runs ModelTrace #1 (stamping lastBuiltPoseVersion = V1),
   mutates animation via SetFrame/PlayAnim + Present() in the SAME frame, runs ModelTrace #2, and verifies
   V2 != V1 && V2 != 0 && crc2 != crc1.
==================
*/
void Cmd_PoseCacheTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( gameRenderWorld == NULL )
	{
		gameLocal.Printf( "poseCacheTest: no renderWorld loaded\n" );
		return;
	}

	// Sub-test 2 (captured FIRST before any mutation): Gate AD2-3 joint CRC across all animated entities
	unsigned int jointsCRC = 0;
	CRC32_InitChecksum( jointsCRC );
	int animEntCount = 0;
	idAnimatedEntity* probeEnt = NULL;

	for( int i = 0; i < MAX_GENTITIES; i++ )
	{
		idEntity* ent = gameLocal.entities[i];
		if( ent == NULL || !ent->IsType( idAnimatedEntity::Type ) )
		{
			continue;
		}
		idAnimatedEntity* animEnt = static_cast<idAnimatedEntity*>( ent );
		const renderEntity_t* re = animEnt->GetRenderEntity();
		if( re == NULL || re->joints == NULL || re->numJoints <= 0 || animEnt->GetModelDefHandle() == -1 )
		{
			continue;
		}
		animEntCount++;
		const int entNum = animEnt->entityNumber;
		const int numJoints = re->numJoints;
		CRC32_UpdateChecksum( jointsCRC, &entNum, sizeof( entNum ) );
		CRC32_UpdateChecksum( jointsCRC, &numJoints, sizeof( numJoints ) );
		CRC32_UpdateChecksum( jointsCRC, re->joints, numJoints * ( int )sizeof( idJointMat ) );

		if( probeEnt == NULL && ent->IsType( idActor::Type ) && re->callback != NULL && re->poseVersionPtr != NULL &&
			animEnt->GetAnimator() != NULL && animEnt->GetAnimator()->NumAnims() > 1 && animEnt->entityNumber > 0 )
		{
			probeEnt = animEnt;
		}
	}
	CRC32_FinishChecksum( jointsCRC );

	if( probeEnt == NULL )
	{
		gameLocal.Printf( "poseCacheTest: no animated entity with >1 anim found (animEnts=%d jointsCRC=0x%08x)\n", animEntCount, jointsCRC );
		return;
	}

	// Sub-test 1: Gate F1-A same-tic ModelTrace -> SetFrame/PlayAnim + Present -> ModelTrace freshness
	idAnimator* anim = probeEnt->GetAnimator();
	const renderEntity_t* re = probeEnt->GetRenderEntity();
	const qhandle_t defHandle = probeEnt->GetModelDefHandle();
	const idVec3 center = re->origin + re->bounds.GetCenter() * re->axis;
	const idVec3 traceStart = center + idVec3( 64.0f, 0.0f, 0.0f );
	const idVec3 traceEnd = center - idVec3( 64.0f, 0.0f, 0.0f );

	modelTrace_t mt1;
	memset( &mt1, 0, sizeof( mt1 ) );
	gameRenderWorld->ModelTrace( mt1, defHandle, traceStart, traceEnd, 0.0f );
	const uint64 v1 = R_ReadEntityPoseVersion( re );
	const unsigned int crc1 = CRC32_BlockChecksum( re->joints, re->numJoints * ( int )sizeof( idJointMat ) );

	// Pick an alternate anim whose joints differ from the current pose
	const int numAnims = anim->NumAnims();
	int chosenAnim = -1;
	uint64 v2 = v1;
	unsigned int crc2 = crc1;
	auto presentInFrame = []( idAnimatedEntity* ent )
	{
		const bool savedNewFrame = gameLocal.isNewFrame;
		gameLocal.isNewFrame = true;
		ent->BecomeActive( TH_UPDATEVISUALS );
		ent->Present();
		gameLocal.isNewFrame = savedNewFrame;
	};
	for( int cand = 1; cand < numAnims && cand <= 24; cand++ )
	{
		anim->SetFrame( ANIMCHANNEL_ALL, cand, 1, gameLocal.time, 0 );
		presentInFrame( probeEnt );

		modelTrace_t mt2;
		memset( &mt2, 0, sizeof( mt2 ) );
		gameRenderWorld->ModelTrace( mt2, defHandle, traceStart, traceEnd, 0.0f );
		v2 = R_ReadEntityPoseVersion( re );
		crc2 = CRC32_BlockChecksum( re->joints, re->numJoints * ( int )sizeof( idJointMat ) );
		if( v2 != v1 && v2 != 0 && crc2 != crc1 )
		{
			chosenAnim = cand;
			break;
		}
	}

	// Also verify PlayAnim on a zero-weight / same-tic channel refreshes poseVersion (Carbon MAJOR-1)
	bool playAnimRefreshed = false;
	uint64 v3 = v2;
	if( chosenAnim > 0 )
	{
		const int nextAnim = ( chosenAnim + 1 < numAnims ) ? ( chosenAnim + 1 ) : 1;
		anim->PlayAnim( ANIMCHANNEL_TORSO, nextAnim, gameLocal.time, 0 );
		presentInFrame( probeEnt );
		modelTrace_t mt3;
		memset( &mt3, 0, sizeof( mt3 ) );
		gameRenderWorld->ModelTrace( mt3, defHandle, traceStart, traceEnd, 0.0f );
		v3 = R_ReadEntityPoseVersion( re );
		playAnimRefreshed = ( v3 != v2 && v3 != 0 );
	}

	const bool f1aPassed = ( chosenAnim > 0 ) && ( v2 != v1 ) && ( v2 != 0 ) && ( crc2 != crc1 ) && playAnimRefreshed;
	gameLocal.Printf( "poseCacheTest: time=%d poseCache=%d batchSort=%d ent='%s' (#%d, anims=%d) animEnts=%d jointsCRC=0x%08x F1A(v1=%llu v2=%llu v3=%llu crc1=0x%08x crc2=0x%08x chosenAnim=%d playAnim=%d): %s\n",
					  gameLocal.time,
					  cvarSystem->GetCVarInteger( "r_frontendPoseCache" ),
					  cvarSystem->GetCVarInteger( "r_poseBatchSort" ),
					  probeEnt->GetName(), probeEnt->entityNumber, numAnims, animEntCount, jointsCRC,
					  ( unsigned long long )v1, ( unsigned long long )v2, ( unsigned long long )v3,
					  crc1, crc2, chosenAnim, playAnimRefreshed ? 1 : 0,
					  f1aPassed ? "PASS" : "FAIL" );
}

/*
==================
Cmd_AASSunkJoltObsTest_f

WP-AD9 Gate AD9-1 self-test:
1) Spawns 84 sunkJolt idMoveable boxes (64 Tier-2A + 20 Tier-2B) on a clear floor area.
2) Detonates a deterministic radial blast scattering all 84 moveables and steps simulation.
3) Verifies 0 obstacle-driven idEvents, per-tic clusterRev/batch delta <= 1, average
   DrainDynamicObstacleQueue() < 150 us/tic, and all resting eligible moveables registered.
4) Triggers SJ_TestAdvanceGameSleepEventsDropped(1) after desyncing one tracked moveable and
   verifies delta-checked overflow reconciliation restores exact consistency.
5) Removes all 84 test moveables cleanly and verifies 0 ghost obstacles remain.
==================
*/
void Cmd_AASSunkJoltObsTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( !SJ_RigidBackendActive() )
	{
		gameLocal.Printf( "aasSunkJoltObsTest: FAIL (requires sj_rigidBodies 1 on an active single-player map)\n" );
		return;
	}

	const bool savedDynObs = ai_dynObstacles.GetBool();
	if( !savedDynObs )
	{
		ai_dynObstacles.SetBool( true );
	}
	if( !gameLocal.obsOverlayDynActive )
	{
		gameLocal.RebuildObstacleOverlay();
	}

	const char* moveableClass = "moveable_metalbox1";
	if( gameLocal.FindEntityDefDict( moveableClass, false ) == NULL )
	{
		if( gameLocal.FindEntityDefDict( "moveable_box_large", false ) != NULL )
		{
			moveableClass = "moveable_box_large";
		}
		else if( gameLocal.FindEntityDefDict( "moveable_barrel1", false ) != NULL )
		{
			moveableClass = "moveable_barrel1";
		}
		else
		{
			moveableClass = "moveable_base";
		}
	}

	const int kTestCount = 84;
	const int kHeavyCount = 20;
	const idBounds medBox( idVec3( -18.0f, -18.0f, 0.0f ), idVec3( 18.0f, 18.0f, 36.0f ) );
	const idBounds heavyBox( idVec3( -30.0f, -22.0f, 0.0f ), idVec3( 30.0f, 22.0f, 48.0f ) );

	idVec3 anchor = vec3_zero;
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player != NULL )
	{
		anchor = player->GetPhysics()->GetOrigin();
	}

	// Gather open floor-backed spawn spots on a >= 64u grid with heavyBox clearance.
	const int spawnClearMask = MASK_SOLID | CONTENTS_BODY | CONTENTS_MOVEABLECLIP;
	const idTraceModel heavyTrm( heavyBox );
	idClipModel heavyClip( heavyTrm );
	idList<idVec3> floorSpots;
	const idBounds& wb = gameLocal.clip.GetWorldBounds();

	auto tryAddSpot = [&]( const idVec3& probeOrigin ) -> bool
	{
		const idVec3 probe( probeOrigin.x, probeOrigin.y, probeOrigin.z + 32.0f );
		if( !wb.ContainsPoint( probe ) )
		{
			return false;
		}
		trace_t tr;
		gameLocal.clip.TracePoint( tr, probe, probe - idVec3( 0.0f, 0.0f, 160.0f ), MASK_SOLID, player );
		if( tr.fraction >= 1.0f || tr.fraction <= 0.0f || tr.c.normal.z < 0.7f )
		{
			return false;
		}
		const idVec3 spot = tr.endpos + idVec3( 0.0f, 0.0f, 2.0f );
		if( !wb.ContainsPoint( spot + heavyBox[0] ) || !wb.ContainsPoint( spot + heavyBox[1] ) )
		{
			return false;
		}
		if( player != NULL && player->GetPhysics() != NULL )
		{
			idBounds spotBounds = heavyBox;
			spotBounds.TranslateSelf( spot );
			if( spotBounds.IntersectsBounds( player->GetPhysics()->GetAbsBounds().Expand( 8.0f ) ) )
			{
				return false;
			}
		}
		for( int j = 0; j < floorSpots.Num(); ++j )
		{
			const idVec3 d = spot - floorSpots[j];
			if( idMath::Fabs( d.z ) < 56.0f && ( d.x * d.x + d.y * d.y ) < 64.0f * 64.0f )
			{
				return false;
			}
		}
		trace_t boxTr;
		gameLocal.clip.TraceBounds( boxTr, spot, spot + idVec3( 0.0f, 0.0f, 2.0f ), heavyBox, spawnClearMask, player );
		if( boxTr.fraction < 1.0f )
		{
			return false;
		}
		if( gameLocal.clip.Contents( spot, &heavyClip, mat3_identity, spawnClearMask, player ) != 0 )
		{
			return false;
		}
		floorSpots.Append( spot );
		return true;
	};

	for( int ring = 1; ring <= 12 && floorSpots.Num() < kTestCount; ++ring )
	{
		for( int gx = -ring; gx <= ring && floorSpots.Num() < kTestCount; ++gx )
		{
			for( int gy = -ring; gy <= ring && floorSpots.Num() < kTestCount; ++gy )
			{
				if( abs( gx ) != ring && abs( gy ) != ring )
				{
					continue;
				}
				tryAddSpot( idVec3( anchor.x + float( gx ) * 68.0f, anchor.y + float( gy ) * 68.0f, anchor.z ) );
			}
		}
	}

	// Walk outward across rooms/corridors using AAS area centers when the local room has < 84 spots.
	if( floorSpots.Num() < kTestCount && gameLocal.NumAAS() > 0 && gameLocal.GetAAS( 0 ) != NULL )
	{
		const idAASLocal* aas0 = static_cast<const idAASLocal*>( gameLocal.GetAAS( 0 ) );
		const idAASFile* aasFile = ( aas0 != NULL ) ? aas0->GetFile() : NULL;
		if( aasFile != NULL )
		{
			struct areaCand_t
			{
				int areaNum;
				float distSqr;
			};
			idList<areaCand_t> areaCands;
			const int numAreas = aasFile->GetNumAreas();
			for( int a = 1; a < numAreas; ++a )
			{
				const aasArea_t& area = aasFile->GetArea( a );
				if( !( area.flags & AREA_FLOOR ) )
				{
					continue;
				}
				areaCand_t c;
				c.areaNum = a;
				c.distSqr = ( area.center - anchor ).LengthSqr();
				areaCands.Append( c );
			}
			if( areaCands.Num() > 1 )
			{
				std::sort( areaCands.Ptr(), areaCands.Ptr() + areaCands.Num(),
					[]( const areaCand_t& lhs, const areaCand_t& rhs )
					{
						if( lhs.distSqr != rhs.distSqr ) return lhs.distSqr < rhs.distSqr;
						return lhs.areaNum < rhs.areaNum;
					} );
			}
			for( int c = 0; c < areaCands.Num() && floorSpots.Num() < kTestCount; ++c )
			{
				const aasArea_t& area = aasFile->GetArea( areaCands[c].areaNum );
				tryAddSpot( area.center );
				if( floorSpots.Num() < kTestCount )
				{
					const float minX = area.bounds[0].x + 34.0f;
					const float maxX = area.bounds[1].x - 34.0f;
					const float minY = area.bounds[0].y + 34.0f;
					const float maxY = area.bounds[1].y - 34.0f;
					for( float sx = minX; sx <= maxX && floorSpots.Num() < kTestCount; sx += 68.0f )
					{
						for( float sy = minY; sy <= maxY && floorSpots.Num() < kTestCount; sy += 68.0f )
						{
							tryAddSpot( idVec3( sx, sy, area.center.z ) );
						}
					}
				}
			}
		}
	}

	// Build final spawn positions, verifying upward ceiling sweep & Contents == 0 on any stacked layers.
	idList<idVec3> spawnPositions;
	for( int i = 0; i < floorSpots.Num() && spawnPositions.Num() < kTestCount; ++i )
	{
		spawnPositions.Append( floorSpots[i] );
	}
	for( int layer = 1; layer <= 8 && spawnPositions.Num() < kTestCount && floorSpots.Num() > 0; ++layer )
	{
		bool addedAnyOnLayer = false;
		for( int baseIdx = 0; baseIdx < floorSpots.Num() && spawnPositions.Num() < kTestCount; ++baseIdx )
		{
			const idVec3 pos = floorSpots[baseIdx] + idVec3( 0.0f, 0.0f, float( layer ) * 52.0f );
			if( !wb.ContainsPoint( pos + heavyBox[0] ) || !wb.ContainsPoint( pos + heavyBox[1] ) )
			{
				continue;
			}
			trace_t upTr;
			gameLocal.clip.TraceBounds( upTr, floorSpots[baseIdx], pos, heavyBox, spawnClearMask, player );
			if( upTr.fraction < 1.0f )
			{
				continue;
			}
			if( gameLocal.clip.Contents( pos, &heavyClip, mat3_identity, spawnClearMask, player ) != 0 )
			{
				continue;
			}
			spawnPositions.Append( pos );
			addedAnyOnLayer = true;
		}
		if( !addedAnyOnLayer )
		{
			break;
		}
	}
	if( spawnPositions.Num() < kTestCount )
	{
		if( !savedDynObs )
		{
			ai_dynObstacles.SetBool( false );
			gameLocal.RebuildObstacleOverlay();
		}
		gameLocal.Printf( "aasSunkJoltObsTest: FAIL (only found %d/%d clear heavyBox spawn positions, %d floor spots)\n",
			spawnPositions.Num(), kTestCount, floorSpots.Num() );
		return;
	}

	idList<idEntityPtr<idEntity> > spawned;
	idList<int> spawnedEntNums;
	spawned.SetGranularity( kTestCount );
	spawnedEntNums.SetGranularity( kTestCount );

	auto cleanupAll = [&]()
	{
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		SJ_FlushClips();
		for( int k = 0; k < 64 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() > 0; ++k )
		{
			gameLocal.DrainDynamicObstacleQueue();
		}
		gameLocal.DrainDynamicObstacleQueue();
		if( !savedDynObs )
		{
			ai_dynObstacles.SetBool( false );
			gameLocal.RebuildObstacleOverlay();
		}
	};

	idVec3 centroid = vec3_zero;
	int sjActiveCount = 0;
	for( int i = 0; i < kTestCount; ++i )
	{
		const bool isHeavy = ( i < kHeavyCount );
		const idBounds& box = isHeavy ? heavyBox : medBox;
		const float mass = isHeavy ? 300.0f : 80.0f;
		const idVec3 pos = spawnPositions[i];

		idDict spawnArgs;
		spawnArgs.Set( "classname", moveableClass );
		if( idStr::Icmp( moveableClass, "moveable_base" ) == 0 )
		{
			spawnArgs.Set( "model", "models/mapobjects/crates/crate01.lwo" );
		}
		spawnArgs.Set( "mass", isHeavy ? "300" : "80" );
		spawnArgs.Set( "nodrop", "1" );
		spawnArgs.Set( "health", "0" );
		spawnArgs.Set( "explode", "0" );
		spawnArgs.Set( "def_damage", "" );
		spawnArgs.Set( "monster_damage", "" );
		spawnArgs.Set( "fx_collide", "" );
		if( isHeavy )
		{
			spawnArgs.Set( "aas_obstacle", "1" );
		}
		spawnArgs.SetVector( "origin", pos );

		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( spawnArgs, &ent ) || ent == NULL )
		{
			cleanupAll();
			gameLocal.Printf( "aasSunkJoltObsTest: FAIL (failed to spawn moveable %d/%d via '%s')\n", i, kTestCount, moveableClass );
			return;
		}
		idPhysics* phys = ent->GetPhysics();
		if( phys != NULL )
		{
			idClipModel* cm = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( box ) );
			phys->SetClipModel( cm, 0.5f );
			phys->SetMass( mass );
			phys->SetContents( CONTENTS_SOLID );
			phys->PutToRest();
			if( phys->IsType( idPhysics_RigidBody::Type ) &&
				static_cast<idPhysics_RigidBody*>( phys )->UsesSunkJolt() )
			{
				++sjActiveCount;
			}
		}

		idEntityPtr<idEntity> ptr;
		ptr = ent;
		spawned.Append( ptr );
		spawnedEntNums.Append( ent->entityNumber );
		centroid += pos;
	}
	centroid /= float( kTestCount );

	// Flush spawn-time EV_SetOwnerFromSpawnArgs events, then run a real gameplay
	// rigid tick (not a lifecycle SJ_FlushClips) so runtime-spawned PutToRest()
	// bodies emit initial WP-AD9 sleep events and register before the blast.
	idEvent::ServiceEvents();
	SJ_BeginRigidTick( 1.0f );
	SJ_RunRigidTick();
	gameLocal.DrainDynamicObstacleQueue();
	for( int k = 0; k < 64 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() > 0; ++k )
	{
		gameLocal.DrainDynamicObstacleQueue();
	}

	if( sjActiveCount < kTestCount )
	{
		cleanupAll();
		gameLocal.Printf( "aasSunkJoltObsTest: FAIL (only %d/%d test moveables active on sunkJolt)\n", sjActiveCount, kTestCount );
		return;
	}

	int initialAsleep = 0;
	int initialRegistered = 0;
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* ent = spawned[i].GetEntity();
		if( ent == NULL || ent->IsHidden() || ent->GetPhysics() == NULL )
		{
			continue;
		}
		bool asleep = false;
		if( SJ_QueryEntityAsleep( ent, asleep ) && asleep )
		{
			++initialAsleep;
			const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[ent->entityNumber];
			if( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B )
			{
				++initialRegistered;
			}
		}
	}

	const int eventsBefore = idEvent::NumAllocated();

	// Deterministic radial scatter blast on all 84 moveables.
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* ent = spawned[i].GetEntity();
		if( ent == NULL || ent->GetPhysics() == NULL )
		{
			continue;
		}
		const idVec3 org = ent->GetPhysics()->GetOrigin();
		idVec3 dir = org - centroid;
		dir.z = 0.0f;
		if( dir.Normalize() <= 1.0e-4f )
		{
			const float ang = float( i ) * ( idMath::TWO_PI / float( kTestCount ) );
			dir.Set( idMath::Cos( ang ), idMath::Sin( ang ), 0.0f );
		}
		dir.z = 0.55f;
		dir.Normalize();
		const float speed = 90.0f + float( i % 7 ) * 12.0f;
		ent->GetPhysics()->ApplyImpulse( 0, org, dir * ( ent->GetPhysics()->GetMass() * speed ) );
	}

	const int numAAS = gameLocal.NumAAS();
	idList<int> prevBatchCommits;
	idList<uint32> prevGlobalEpochs;
	prevBatchCommits.SetNum( numAAS );
	prevGlobalEpochs.SetNum( numAAS );

	uint64 totalDrainUs = 0;
	uint64 maxDrainUs = 0;
	int drainTicks = 0;
	int maxEventDelta = 0;
	int clusterRevViolations = 0;
	int quietStreak = 0;
	int settledTick = -1;

	const int kMaxTicks = 240;
	for( int tick = 0; tick < kMaxTicks; ++tick )
	{
		for( int a = 0; a < numAAS; ++a )
		{
			const idAASLocal* aas = static_cast<const idAASLocal*>( gameLocal.GetAAS( a ) );
			prevBatchCommits[a] = ( aas != NULL ) ? aas->GetBatchCommitCount() : 0;
			prevGlobalEpochs[a] = ( aas != NULL ) ? aas->GetGlobalEpoch() : 0u;
		}

		SJ_BeginRigidTick( 1.0f );
		SJ_RunRigidTick();

		const uint64 t0 = Sys_Microseconds();
		gameLocal.DrainDynamicObstacleQueue();
		const uint64 dtUs = Sys_Microseconds() - t0;

		totalDrainUs += dtUs;
		if( dtUs > maxDrainUs )
		{
			maxDrainUs = dtUs;
		}
		++drainTicks;

		const int evDelta = idEvent::NumAllocated() - eventsBefore;
		if( evDelta > maxEventDelta )
		{
			maxEventDelta = evDelta;
		}

		for( int a = 0; a < numAAS; ++a )
		{
			const idAASLocal* aas = static_cast<const idAASLocal*>( gameLocal.GetAAS( a ) );
			if( aas == NULL )
			{
				continue;
			}
			const int batchDelta = aas->GetBatchCommitCount() - prevBatchCommits[a];
			const uint32 epochDelta = aas->GetGlobalEpoch() - prevGlobalEpochs[a];
			if( batchDelta > 1 || epochDelta > 1u )
			{
				++clusterRevViolations;
			}
		}

		int awakeRemaining = 0;
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* ent = spawned[i].GetEntity();
			if( ent == NULL )
			{
				continue;
			}
			bool asleep = false;
			if( SJ_QueryEntityAsleep( ent, asleep ) && !asleep )
			{
				++awakeRemaining;
			}
		}

		if( awakeRemaining == 0 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() == 0 )
		{
			if( ++quietStreak >= 2 )
			{
				settledTick = tick + 1;
				break;
			}
		}
		else
		{
			quietStreak = 0;
		}
	}

	const double avgDrainUs = ( drainTicks > 0 ) ? ( double( totalDrainUs ) / double( drainTicks ) ) : 0.0;
	const int eventsAfter = idEvent::NumAllocated();

	int sleepingEligible = 0;
	int registeredSleeping = 0;
	idEntity* probeEnt = NULL;
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* ent = spawned[i].GetEntity();
		if( ent == NULL || ent->IsHidden() || ent->GetPhysics() == NULL )
		{
			continue;
		}
		if( !gameLocal.clip.GetWorldBounds().IntersectsBounds( ent->GetPhysics()->GetAbsBounds() ) )
		{
			continue;
		}
		bool asleep = false;
		if( !SJ_QueryEntityAsleep( ent, asleep ) || !asleep )
		{
			continue;
		}
		++sleepingEligible;
		const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[ent->entityNumber];
		if( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B )
		{
			++registeredSleeping;
			if( probeEnt == NULL )
			{
				probeEnt = ent;
			}
		}
	}

	// Forced overflow delta-reconciliation check.
	bool overflowReconciled = false;
	uint64 droppedBefore = gameLocal.prevSJSleepEventsDropped;
	uint64 droppedAfter = droppedBefore;
	if( probeEnt != NULL )
	{
		const int probeNum = probeEnt->entityNumber;
		gameLocal.NotifyObstacleRemove( probeEnt );
		gameLocal.DrainDynamicObstacleQueue();
		const bool desynced = ( gameLocal.obsTrack[probeNum].state == OBS_STATE_NONE );
		bool probeAsleep = false;
		const bool stillAsleep = SJ_QueryEntityAsleep( probeEnt, probeAsleep ) && probeAsleep;

		droppedBefore = gameLocal.prevSJSleepEventsDropped;
		SJ_TestAdvanceGameSleepEventsDropped( 1 );
		for( int k = 0; k < 4; ++k )
		{
			gameLocal.DrainDynamicObstacleQueue();
			if( gameLocal.obsTrack[probeNum].state == OBS_STATE_REGISTERED_2A ||
				gameLocal.obsTrack[probeNum].state == OBS_STATE_REGISTERED_2B )
			{
				break;
			}
		}
		droppedAfter = gameLocal.prevSJSleepEventsDropped;
		const bool restored = ( gameLocal.obsTrack[probeNum].state == OBS_STATE_REGISTERED_2A ||
			gameLocal.obsTrack[probeNum].state == OBS_STATE_REGISTERED_2B );
		overflowReconciled = desynced && stillAsleep && ( droppedAfter == droppedBefore + 1 ) && restored;
	}

	// Cleanly remove all 84 test moveables and verify 0 ghost obstacles remain.
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* e = spawned[i].GetEntity();
		if( e != NULL )
		{
			e->PostEventMS( &EV_Remove, 0 );
		}
	}
	idEvent::ServiceEvents();
	SJ_FlushClips();
	for( int k = 0; k < 64 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() > 0; ++k )
	{
		gameLocal.DrainDynamicObstacleQueue();
	}
	gameLocal.DrainDynamicObstacleQueue();

	int ghostObstacles = 0;
	for( int i = 0; i < spawnedEntNums.Num(); ++i )
	{
		const int entNum = spawnedEntNums[i];
		if( entNum < 0 || entNum >= MAX_GENTITIES )
		{
			continue;
		}
		const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[entNum];
		if( tr.state != OBS_STATE_NONE || tr.gridSlot >= 0 || tr.aasHandle >= 0 )
		{
			++ghostObstacles;
		}
	}
	for( int s = 0; s < gameLocal.aiPropObstacles.Num(); ++s )
	{
		if( !gameLocal.aiPropObstacles[s].active )
		{
			continue;
		}
		if( spawnedEntNums.Find( gameLocal.aiPropObstacles[s].entityNumber ) != NULL )
		{
			++ghostObstacles;
		}
	}

	if( !savedDynObs )
	{
		ai_dynObstacles.SetBool( false );
		gameLocal.RebuildObstacleOverlay();
	}

	const bool initialRegOk = ( initialAsleep == kTestCount ) && ( initialRegistered == initialAsleep );
	const bool settleQuotaOk = ( settledTick != -1 ) || ( sleepingEligible >= ( kTestCount * 3 ) / 4 );
	const bool ok = initialRegOk &&
		( maxEventDelta == 0 ) &&
		( eventsAfter == eventsBefore ) &&
		( clusterRevViolations == 0 ) &&
		settleQuotaOk &&
		( sleepingEligible > 0 ) &&
		( registeredSleeping == sleepingEligible ) &&
		( avgDrainUs < 150.0 ) &&
		overflowReconciled &&
		( ghostObstacles == 0 );

	gameLocal.Printf( "aasSunkJoltObsTest: %s (spawned=%d sj=%d initReg=%d/%d ticks=%d settled=%d sleeping=%d registered=%d avgDrain=%.2f us maxDrain=%llu us evDelta=%d clusterViol=%d overflow=%d[%llu->%llu] ghosts=%d)\n",
					  ok ? "PASS" : "FAIL",
					  kTestCount, sjActiveCount, initialRegistered, initialAsleep, drainTicks, settledTick,
					  sleepingEligible, registeredSleeping, avgDrainUs, ( unsigned long long )maxDrainUs,
					  maxEventDelta, clusterRevViolations, overflowReconciled ? 1 : 0,
					  ( unsigned long long )droppedBefore, ( unsigned long long )droppedAfter,
					  ghostObstacles );
}
#endif
//puncho end

/*
==================
Cmd_SJScaleTest_f

SinkX M5 scale/settle/blast/idle/cleanup benchmark for 16..500 sunkJolt moveables.
==================
*/
void Cmd_SJScaleTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( !SJ_RigidBackendActive() )
	{
		gameLocal.Printf( "sj_scaleTest: FAIL (requires sj_rigidBodies 1 on an active single-player map)\n" );
		return;
	}

	int count = ( args.Argc() >= 2 ) ? atoi( args.Argv( 1 ) ) : 256;
	count = idMath::ClampInt( 16, 500, count );
	const int maxFree = MAX_GENTITIES - gameLocal.num_entities - 64;
	if( maxFree < count )
	{
		gameLocal.Printf( "sj_scaleTest: FAIL (need %d entity slots, only %d free with 64 headroom)\n", count, Max( 0, maxFree ) );
		return;
	}

	sjStepTiming_t preTiming = {};
	SJ_GetLastStepTiming( preTiming );
	const unsigned preRigids = preTiming.rigids;
	if( preTiming.maxBodies > 0 && preTiming.totalBodies + unsigned( count ) + 16U > preTiming.maxBodies )
	{
		gameLocal.Printf( "sj_scaleTest: FAIL (insufficient sunkJolt body capacity: need %u + %d + 16 <= %u)\n",
			preTiming.totalBodies, count, preTiming.maxBodies );
		return;
	}

	const bool savedDynObs = ai_dynObstacles.GetBool();
	if( !savedDynObs )
	{
		ai_dynObstacles.SetBool( true );
	}
	if( !gameLocal.obsOverlayDynActive )
	{
		gameLocal.RebuildObstacleOverlay();
	}

	const char* moveableClass = "moveable_metalbox1";
	if( gameLocal.FindEntityDefDict( moveableClass, false ) == NULL )
	{
		if( gameLocal.FindEntityDefDict( "moveable_box_large", false ) != NULL )
		{
			moveableClass = "moveable_box_large";
		}
		else if( gameLocal.FindEntityDefDict( "moveable_barrel1", false ) != NULL )
		{
			moveableClass = "moveable_barrel1";
		}
		else
		{
			moveableClass = "moveable_base";
		}
	}

	const idBounds crateBox( idVec3( -16.0f, -16.0f, 0.0f ), idVec3( 16.0f, 16.0f, 32.0f ) );
	const int spawnClearMask = MASK_SOLID | CONTENTS_BODY | CONTENTS_MOVEABLECLIP;
	const idTraceModel crateTrm( crateBox );
	idClipModel crateClip( crateTrm );
	const idBounds& wb = gameLocal.clip.GetWorldBounds();

	idVec3 anchor = vec3_zero;
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player != NULL && player->GetPhysics() != NULL )
	{
		anchor = player->GetPhysics()->GetOrigin();
	}

	idList<idVec3> floorSpots;
	auto tryAddFloorSpot = [&]( const idVec3& probeOrigin ) -> bool
	{
		const idVec3 probe( probeOrigin.x, probeOrigin.y, probeOrigin.z + 32.0f );
		if( !wb.ContainsPoint( probe ) )
		{
			return false;
		}
		trace_t tr;
		gameLocal.clip.TracePoint( tr, probe, probe - idVec3( 0.0f, 0.0f, 160.0f ), MASK_SOLID, player );
		if( tr.fraction >= 1.0f || tr.fraction <= 0.0f || tr.c.normal.z < 0.7f || tr.c.entityNum != ENTITYNUM_WORLD )
		{
			return false;
		}
		const idVec3 spot = tr.endpos + idVec3( 0.0f, 0.0f, 1.0f );
		if( !wb.ContainsPoint( spot + crateBox[0] ) || !wb.ContainsPoint( spot + crateBox[1] ) )
		{
			return false;
		}
		if( player != NULL && player->GetPhysics() != NULL )
		{
			idBounds spotBounds = crateBox;
			spotBounds.TranslateSelf( spot );
			if( spotBounds.IntersectsBounds( player->GetPhysics()->GetAbsBounds().Expand( 16.0f ) ) )
			{
				return false;
			}
		}
		for( int j = 0; j < floorSpots.Num(); ++j )
		{
			const idVec3 d = spot - floorSpots[j];
			if( idMath::Fabs( d.z ) < 36.0f && ( d.x * d.x + d.y * d.y ) < 38.0f * 38.0f )
			{
				return false;
			}
		}
		trace_t boxTr;
		gameLocal.clip.TraceBounds( boxTr, spot, spot + idVec3( 0.0f, 0.0f, 2.0f ), crateBox, spawnClearMask, player );
		if( boxTr.fraction < 1.0f )
		{
			return false;
		}
		if( gameLocal.clip.Contents( spot, &crateClip, mat3_identity, spawnClearMask, player ) != 0 )
		{
			return false;
		}
		floorSpots.Append( spot );
		return true;
	};

	// First gather clear floor spots in rings around the player.
	for( int ring = 1; ring <= 14 && floorSpots.Num() < count; ++ring )
	{
		for( int gx = -ring; gx <= ring && floorSpots.Num() < count; ++gx )
		{
			for( int gy = -ring; gy <= ring && floorSpots.Num() < count; ++gy )
			{
				if( abs( gx ) != ring && abs( gy ) != ring )
				{
					continue;
				}
				tryAddFloorSpot( idVec3( anchor.x + float( gx ) * 40.0f, anchor.y + float( gy ) * 40.0f, anchor.z ) );
			}
		}
	}

	auto buildStackedPositions = [&]( int maxLayers, idList<idVec3>& outPositions )
	{
		outPositions.SetNum( 0 );
		for( int i = 0; i < floorSpots.Num() && outPositions.Num() < count; ++i )
		{
			outPositions.Append( floorSpots[i] );
		}
		for( int layer = 1; layer < maxLayers && outPositions.Num() < count && floorSpots.Num() > 0; ++layer )
		{
			bool addedAnyOnLayer = false;
			for( int baseIdx = 0; baseIdx < floorSpots.Num() && outPositions.Num() < count; ++baseIdx )
			{
				const idVec3 pos = floorSpots[baseIdx] + idVec3( 0.0f, 0.0f, float( layer ) * 38.0f );
				if( !wb.ContainsPoint( pos + crateBox[0] ) || !wb.ContainsPoint( pos + crateBox[1] ) )
				{
					continue;
				}
				trace_t upTr;
				gameLocal.clip.TraceBounds( upTr, floorSpots[baseIdx], pos, crateBox, spawnClearMask, player );
				if( upTr.fraction < 1.0f )
				{
					continue;
				}
				if( gameLocal.clip.Contents( pos, &crateClip, mat3_identity, spawnClearMask, player ) != 0 )
				{
					continue;
				}
				outPositions.Append( pos );
				addedAnyOnLayer = true;
			}
			if( !addedAnyOnLayer )
			{
				break;
			}
		}
	};

	idList<idVec3> spawnPositions;
	buildStackedPositions( 4, spawnPositions );

	// Spill into nearby AAS floor areas if local room + 4-high stacks are not enough.
	if( spawnPositions.Num() < count && gameLocal.NumAAS() > 0 && gameLocal.GetAAS( 0 ) != NULL )
	{
		const idAASLocal* aas0 = static_cast<const idAASLocal*>( gameLocal.GetAAS( 0 ) );
		const idAASFile* aasFile = ( aas0 != NULL ) ? aas0->GetFile() : NULL;
		if( aasFile != NULL )
		{
			struct areaCand_t
			{
				int areaNum;
				float distSqr;
			};
			idList<areaCand_t> areaCands;
			const int numAreas = aasFile->GetNumAreas();
			for( int a = 1; a < numAreas; ++a )
			{
				const aasArea_t& area = aasFile->GetArea( a );
				if( !( area.flags & AREA_FLOOR ) )
				{
					continue;
				}
				areaCand_t c;
				c.areaNum = a;
				c.distSqr = ( area.center - anchor ).LengthSqr();
				areaCands.Append( c );
			}
			if( areaCands.Num() > 1 )
			{
				std::sort( areaCands.Ptr(), areaCands.Ptr() + areaCands.Num(),
					[]( const areaCand_t& lhs, const areaCand_t& rhs )
					{
						if( lhs.distSqr != rhs.distSqr ) return lhs.distSqr < rhs.distSqr;
						return lhs.areaNum < rhs.areaNum;
					} );
			}
			for( int c = 0; c < areaCands.Num() && floorSpots.Num() < count; ++c )
			{
				const aasArea_t& area = aasFile->GetArea( areaCands[c].areaNum );
				tryAddFloorSpot( area.center );
				if( floorSpots.Num() < count )
				{
					const float minX = area.bounds[0].x + 20.0f;
					const float maxX = area.bounds[1].x - 20.0f;
					const float minY = area.bounds[0].y + 20.0f;
					const float maxY = area.bounds[1].y - 20.0f;
					for( float sx = minX; sx <= maxX && floorSpots.Num() < count; sx += 40.0f )
					{
						for( float sy = minY; sy <= maxY && floorSpots.Num() < count; sy += 40.0f )
						{
							tryAddFloorSpot( idVec3( sx, sy, area.center.z ) );
						}
					}
				}
			}
			buildStackedPositions( 4, spawnPositions );
		}
	}

	if( spawnPositions.Num() < count )
	{
		buildStackedPositions( 8, spawnPositions );
	}

	if( spawnPositions.Num() < count )
	{
		if( !savedDynObs )
		{
			ai_dynObstacles.SetBool( false );
			gameLocal.RebuildObstacleOverlay();
		}
		gameLocal.Printf( "sj_scaleTest: FAIL count=%d spawned=%d settle_p50=0.0 us settle_p99=0.0 us relink_p50=0.0 us idle=0.0 us awake_end=0 drain_avg=0.0 us ghost=0\n",
			count, spawnPositions.Num() );
		return;
	}

	idList<idEntityPtr<idEntity> > spawned;
	idList<int> spawnedEntNums;
	spawned.SetGranularity( count );
	spawnedEntNums.SetGranularity( count );

	auto cleanupAll = [&]()
	{
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		SJ_FlushClips();
		for( int k = 0; k < 64 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() > 0; ++k )
		{
			gameLocal.DrainDynamicObstacleQueue();
		}
		gameLocal.DrainDynamicObstacleQueue();
		if( !savedDynObs )
		{
			ai_dynObstacles.SetBool( false );
			gameLocal.RebuildObstacleOverlay();
		}
	};

	idVec3 centroid = vec3_zero;
	int sjActiveCount = 0;
	for( int i = 0; i < count; ++i )
	{
		const idVec3 pos = spawnPositions[i];
		idDict spawnArgs;
		spawnArgs.Set( "classname", moveableClass );
		if( idStr::Icmp( moveableClass, "moveable_base" ) == 0 )
		{
			spawnArgs.Set( "model", "models/mapobjects/crates/crate01.lwo" );
		}
		spawnArgs.Set( "mass", "60" );
		spawnArgs.Set( "nodrop", "1" );
		spawnArgs.Set( "health", "0" );
		spawnArgs.Set( "explode", "0" );
		spawnArgs.Set( "def_damage", "" );
		spawnArgs.Set( "monster_damage", "" );
		spawnArgs.Set( "fx_collide", "" );
		spawnArgs.SetVector( "origin", pos );

		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( spawnArgs, &ent ) || ent == NULL )
		{
			cleanupAll();
			gameLocal.Printf( "sj_scaleTest: FAIL count=%d spawned=%d settle_p50=0.0 us settle_p99=0.0 us relink_p50=0.0 us idle=0.0 us awake_end=0 drain_avg=0.0 us ghost=0\n",
				count, sjActiveCount );
			return;
		}
		idPhysics* phys = ent->GetPhysics();
		if( phys != NULL )
		{
			idClipModel* cm = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( crateBox ) );
			phys->SetClipModel( cm, 0.5f );
			phys->SetMass( 60.0f );
			phys->SetContents( CONTENTS_SOLID );
			phys->SetClipMask( MASK_SOLID | CONTENTS_MOVEABLECLIP );
			phys->Activate();
			if( phys->IsType( idPhysics_RigidBody::Type ) &&
				static_cast<idPhysics_RigidBody*>( phys )->UsesSunkJolt() )
			{
				++sjActiveCount;
			}
		}

		idEntityPtr<idEntity> ptr;
		ptr = ent;
		spawned.Append( ptr );
		spawnedEntNums.Append( ent->entityNumber );
		centroid += pos;
	}
	centroid /= float( count );

	// Flush spawn-time events before sampling event count delta.
	idEvent::ServiceEvents();
	const int eventsBefore = idEvent::NumAllocated();

	uint64 totalDrainUs = 0;
	int drainTicks = 0;
	int maxEventDelta = 0;
	idList<double> phaseAStepSamples;
	idList<double> phaseARelinkSamples;
	idList<double> settleStepSamples;
	idList<double> settleRelinkSamples;
	idList<double> idleStepSamples;

	auto measureDrain = [&]()
	{
		const uint64 t0 = Sys_Microseconds();
		gameLocal.DrainDynamicObstacleQueue();
		const uint64 t1 = Sys_Microseconds();
		if( t1 >= t0 )
		{
			totalDrainUs += ( t1 - t0 );
		}
		++drainTicks;
	};

	const int hzScale = Max( 1, idMath::Ftoi( ( com_engineHz_latched + 30.0f ) / 60.0f ) );
	const int phaseATicks = 180 * hzScale;
	const int phaseBTicks = 480 * hzScale;

	// Phase A: initial settling (up to 3.0 s simulated time).
	int quietStreak = 0;
	for( int tick = 0; tick < phaseATicks; ++tick )
	{
		SJ_BeginRigidTick( 1.0f );
		SJ_RunRigidTick();

		sjStepTiming_t timing = {};
		SJ_GetLastStepTiming( timing );
		if( quietStreak == 0 )
		{
			phaseAStepSamples.Append( timing.stepUs );
			phaseARelinkSamples.Append( timing.relinkUs );
		}

		measureDrain();

		const int evDelta = idEvent::NumAllocated() - eventsBefore;
		if( evDelta > maxEventDelta )
		{
			maxEventDelta = evDelta;
		}

		if( timing.awake == 0 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() == 0 )
		{
			if( ++quietStreak >= 2 )
			{
				break;
			}
		}
		else
		{
			quietStreak = 0;
		}
	}

	// Phase B: deterministic radial blast kick + re-settle (up to 300 tics until awake == 0).
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* ent = spawned[i].GetEntity();
		if( ent == NULL || ent->GetPhysics() == NULL )
		{
			continue;
		}
		const idVec3 org = ent->GetPhysics()->GetOrigin();
		idVec3 dir = org - centroid;
		dir.z = 0.0f;
		if( dir.Normalize() <= 1.0e-4f )
		{
			const float ang = float( i ) * ( idMath::TWO_PI / float( count ) );
			dir.Set( idMath::Cos( ang ), idMath::Sin( ang ), 0.0f );
		}
		dir.z = 0.45f;
		dir.Normalize();
		const float speed = 70.0f + float( i % 7 ) * 10.0f;
		ent->GetPhysics()->ApplyImpulse( 0, org, dir * ( ent->GetPhysics()->GetMass() * speed ) );
	}

	quietStreak = 0;
	for( int tick = 0; tick < phaseBTicks; ++tick )
	{
		SJ_BeginRigidTick( 1.0f );
		SJ_RunRigidTick();

		sjStepTiming_t timing = {};
		SJ_GetLastStepTiming( timing );
		if( quietStreak == 0 )
		{
			settleStepSamples.Append( timing.stepUs );
			settleRelinkSamples.Append( timing.relinkUs );
		}

		measureDrain();

		const int evDelta = idEvent::NumAllocated() - eventsBefore;
		if( evDelta > maxEventDelta )
		{
			maxEventDelta = evDelta;
		}

		if( timing.awake == 0 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() == 0 )
		{
			if( ++quietStreak >= 2 )
			{
				break;
			}
		}
		else
		{
			quietStreak = 0;
		}
	}

	// Drain any remaining dirty obstacles before measuring steady-state idle ticks.
	for( int k = 0; k < 64 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() > 0; ++k )
	{
		measureDrain();
	}

	// Phase C: idle check (30 tics after sleep).
	unsigned awakeEnd = 0;
	unsigned maxIdleAwake = 0;
	for( int tick = 0; tick < 30; ++tick )
	{
		SJ_BeginRigidTick( 1.0f );
		SJ_RunRigidTick();

		sjStepTiming_t timing = {};
		SJ_GetLastStepTiming( timing );
		idleStepSamples.Append( timing.stepUs );
		awakeEnd = timing.awake;
		if( timing.awake > maxIdleAwake )
		{
			maxIdleAwake = timing.awake;
		}

		measureDrain();

		const int evDelta = idEvent::NumAllocated() - eventsBefore;
		if( evDelta > maxEventDelta )
		{
			maxEventDelta = evDelta;
		}
	}

	const int eventsAfter = idEvent::NumAllocated();

	// Phase D: cleanup & ghost obstacle / rigid count verification.
	for( int i = 0; i < spawned.Num(); ++i )
	{
		idEntity* e = spawned[i].GetEntity();
		if( e != NULL )
		{
			e->PostEventMS( &EV_Remove, 0 );
		}
	}
	idEvent::ServiceEvents();
	SJ_FlushClips();
	for( int k = 0; k < 64 && gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num() > 0; ++k )
	{
		gameLocal.DrainDynamicObstacleQueue();
	}
	gameLocal.DrainDynamicObstacleQueue();

	int ghostObstacles = 0;
	for( int i = 0; i < spawnedEntNums.Num(); ++i )
	{
		const int entNum = spawnedEntNums[i];
		if( entNum < 0 || entNum >= MAX_GENTITIES )
		{
			continue;
		}
		const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[entNum];
		if( tr.state != OBS_STATE_NONE || tr.gridSlot >= 0 || tr.aasHandle >= 0 )
		{
			++ghostObstacles;
		}
	}
	for( int s = 0; s < gameLocal.aiPropObstacles.Num(); ++s )
	{
		if( !gameLocal.aiPropObstacles[s].active )
		{
			continue;
		}
		if( spawnedEntNums.Find( gameLocal.aiPropObstacles[s].entityNumber ) != NULL )
		{
			++ghostObstacles;
		}
	}

	sjStepTiming_t postTiming = {};
	SJ_GetLastStepTiming( postTiming );

	if( !savedDynObs )
	{
		ai_dynObstacles.SetBool( false );
		gameLocal.RebuildObstacleOverlay();
	}

	auto percentile = []( idList<double>& vals, double q ) -> double
	{
		if( vals.Num() == 0 )
		{
			return 0.0;
		}
		std::sort( vals.Ptr(), vals.Ptr() + vals.Num() );
		const int idx = idMath::ClampInt( 0, vals.Num() - 1, int( q * double( vals.Num() - 1 ) + 0.5 ) );
		return vals[idx];
	};

	idList<double>& stepMetrics = ( settleStepSamples.Num() > 0 ) ? settleStepSamples : phaseAStepSamples;
	idList<double>& relinkMetrics = ( settleRelinkSamples.Num() > 0 ) ? settleRelinkSamples : phaseARelinkSamples;
	const double settleP50 = percentile( stepMetrics, 0.50 );
	const double settleP99 = percentile( stepMetrics, 0.99 );
	const double relinkP50 = percentile( relinkMetrics, 0.50 );
	const double idleP50 = percentile( idleStepSamples, 0.50 );
	const double avgDrainUs = ( drainTicks > 0 ) ? ( double( totalDrainUs ) / double( drainTicks ) ) : 0.0;

	const bool ok = ( sjActiveCount == count ) &&
		( maxEventDelta == 0 ) &&
		( eventsAfter == eventsBefore ) &&
		( maxIdleAwake == 0 ) &&
		( awakeEnd == 0 ) &&
		( ghostObstacles == 0 ) &&
		( postTiming.rigids == preRigids );

	gameLocal.Printf( "sj_scaleTest: %s count=%d spawned=%d settle_p50=%.1f us settle_p99=%.1f us relink_p50=%.1f us idle=%.1f us awake_end=%u drain_avg=%.1f us ghost=%d\n",
		ok ? "PASS" : "FAIL",
		count, sjActiveCount, settleP50, settleP99, relinkP50, idleP50, awakeEnd, avgDrainUs, ghostObstacles );
}

/*
==================
Cmd_AISpawnHorde_f

ai_spawnHorde <count> [spacing] [classname] [team] [allowDormant]
Spawns up to 512 idAI across clear floor-backed reachable spots around the player,
activates each AI cleanly, and issues deterministic spread MoveToPosition orders.
==================
*/
void Cmd_AISpawnHorde_f( const idCmdArgs& args )
{
	idPlayer* localPlayer = gameLocal.GetLocalPlayer();
	if( !gameLocal.CheatsOk( false ) || common->IsClient() || localPlayer == NULL )
	{
		if( common->IsClient() )
		{
			gameLocal.Printf( "ai_spawnHorde: host only\n" );
		}
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: ai_spawnHorde <count> [spacing] [classname] [team] [allowDormant]\n" );
		return;
	}

	const int maxFree = MAX_GENTITIES - gameLocal.num_entities - 64;
	if( maxFree < 1 )
	{
		gameLocal.Printf( "ai_spawnHorde: no free entity slots (%d/%d used)\n", gameLocal.num_entities, MAX_GENTITIES );
		return;
	}

	const int maxCount = Min( 512, maxFree );
	const int count = idMath::ClampInt( 1, maxCount, atoi( args.Argv( 1 ) ) );
	float spacing = ( args.Argc() > 2 ) ? float( atof( args.Argv( 2 ) ) ) : 96.0f;
	if( spacing < 32.0f )
	{
		spacing = 32.0f;
	}
	const char* classname = ( args.Argc() > 3 && args.Argv( 3 )[0] != '\0' ) ? args.Argv( 3 ) : "monster_zombie_maint";
	const int team = ( args.Argc() > 4 ) ? atoi( args.Argv( 4 ) ) : 0;
	const int allowDormant = ( args.Argc() > 5 ) ? atoi( args.Argv( 5 ) ) : 0;
	const int neverDormant = ( allowDormant == 0 ) ? 1 : 0;

	const idDeclEntityDef* def = gameLocal.FindEntityDef( classname, false );
	if( def == NULL )
	{
		gameLocal.Printf( "ai_spawnHorde: unknown entityDef '%s'\n", classname );
		return;
	}

	const idAAS* aas = gameLocal.GetAAS( def->dict.GetString( "use_aas" ) );
	if( aas == NULL && gameLocal.NumAAS() > 0 )
	{
		aas = gameLocal.GetAAS( 0 );
	}

	const idBounds monsterBounds = ( aas != NULL && aas->GetSettings() != NULL )
		? aas->GetSettings()->boundingBoxes[0]
		: idBounds( idVec3( -24.0f, -24.0f, 0.0f ), idVec3( 24.0f, 24.0f, 72.0f ) );

	const idVec3 playerOrg = localPlayer->GetPhysics()->GetOrigin();
	const idBounds playerBounds = localPlayer->GetPhysics()->GetAbsBounds().Expand( 16.0f );
	const idBounds& wb = gameLocal.clip.GetWorldBounds();

	idList<idVec3> floorSpots;
	floorSpots.SetGranularity( count );

	auto tryAddSpot = [&]( const idVec3& probeOrg, float minSep ) -> bool
	{
		const idVec3 top( probeOrg.x, probeOrg.y, probeOrg.z + 64.0f );
		if( !wb.ContainsPoint( top ) )
		{
			return false;
		}
		trace_t tr;
		gameLocal.clip.TracePoint( tr, top, idVec3( probeOrg.x, probeOrg.y, probeOrg.z - 1024.0f ), MASK_MONSTERSOLID, localPlayer );
		if( tr.fraction <= 0.0f || tr.fraction >= 1.0f || tr.c.normal.z < 0.7f )
		{
			return false;
		}
		const idVec3 spot = tr.endpos;
		if( aas != NULL && aas->PointReachableAreaNum( spot, monsterBounds, AREA_REACHABLE_WALK ) == 0 )
		{
			return false;
		}
		idBounds spotBounds = monsterBounds;
		spotBounds.TranslateSelf( spot );
		if( spotBounds.IntersectsBounds( playerBounds ) || ( spot - playerOrg ).LengthSqr() < 64.0f * 64.0f )
		{
			return false;
		}
		const float minSepSqr = minSep * minSep;
		for( int j = 0; j < floorSpots.Num(); ++j )
		{
			const idVec3 d = spot - floorSpots[j];
			if( idMath::Fabs( d.z ) < 80.0f && ( d.x * d.x + d.y * d.y ) < minSepSqr )
			{
				return false;
			}
		}
		trace_t boxTr;
		gameLocal.clip.TraceBounds( boxTr, spot + idVec3( 0.0f, 0.0f, 2.0f ), spot + idVec3( 0.0f, 0.0f, 4.0f ),
			monsterBounds, MASK_MONSTERSOLID, localPlayer );
		if( boxTr.fraction < 1.0f )
		{
			return false;
		}
		floorSpots.Append( spot );
		return true;
	};

	auto searchGridAndAAS = [&]( float step, float minSep, float maxRadius )
	{
		const int maxRing = idMath::ClampInt( 1, 24, int( maxRadius / step ) );
		for( int ring = 1; ring <= maxRing && floorSpots.Num() < count; ++ring )
		{
			for( int gx = -ring; gx <= ring && floorSpots.Num() < count; ++gx )
			{
				for( int gy = -ring; gy <= ring && floorSpots.Num() < count; ++gy )
				{
					if( abs( gx ) != ring && abs( gy ) != ring )
					{
						continue;
					}
					const idVec3 probe( playerOrg.x + float( gx ) * step, playerOrg.y + float( gy ) * step, playerOrg.z );
					if( ( probe - playerOrg ).LengthSqr() > maxRadius * maxRadius )
					{
						continue;
					}
					tryAddSpot( probe, minSep );
				}
			}
		}

		if( floorSpots.Num() < count && aas != NULL )
		{
			const idAASLocal* aasLocal = static_cast<const idAASLocal*>( aas );
			const idAASFile* aasFile = ( aasLocal != NULL ) ? aasLocal->GetFile() : NULL;
			if( aasFile != NULL )
			{
				struct areaCand_t
				{
					int areaNum;
					float distSqr;
				};
				idList<areaCand_t> areaCands;
				const int numAreas = aasFile->GetNumAreas();
				const float maxRadSqr = maxRadius * maxRadius;
				for( int a = 1; a < numAreas; ++a )
				{
					const aasArea_t& area = aasFile->GetArea( a );
					if( !( area.flags & AREA_FLOOR ) )
					{
						continue;
					}
					const float distSqr = ( area.center - playerOrg ).LengthSqr();
					if( distSqr > maxRadSqr )
					{
						continue;
					}
					areaCand_t c;
					c.areaNum = a;
					c.distSqr = distSqr;
					areaCands.Append( c );
				}
				if( areaCands.Num() > 1 )
				{
					std::sort( areaCands.Ptr(), areaCands.Ptr() + areaCands.Num(),
						[]( const areaCand_t& lhs, const areaCand_t& rhs )
						{
							if( lhs.distSqr != rhs.distSqr ) return lhs.distSqr < rhs.distSqr;
							return lhs.areaNum < rhs.areaNum;
						} );
				}
				for( int c = 0; c < areaCands.Num() && floorSpots.Num() < count; ++c )
				{
					const aasArea_t& area = aasFile->GetArea( areaCands[c].areaNum );
					tryAddSpot( area.center, minSep );
					if( floorSpots.Num() < count )
					{
						const float minX = area.bounds[0].x + 24.0f;
						const float maxX = area.bounds[1].x - 24.0f;
						const float minY = area.bounds[0].y + 24.0f;
						const float maxY = area.bounds[1].y - 24.0f;
						for( float sx = minX; sx <= maxX && floorSpots.Num() < count; sx += step )
						{
							for( float sy = minY; sy <= maxY && floorSpots.Num() < count; sy += step )
							{
								tryAddSpot( idVec3( sx, sy, area.center.z ), minSep );
							}
						}
					}
				}
			}
		}
	};

	// First pass at requested spacing up to 8192 u radius.
	searchGridAndAAS( spacing, spacing * 0.85f, 8192.0f );

	// Tighter fallback pass if room/map footprint couldn't fit count at full spacing.
	if( floorSpots.Num() < count && spacing > 52.0f )
	{
		searchGridAndAAS( 52.0f, 48.0f, 8192.0f );
	}

	// Continue numbering after highest existing horde_<n>.
	int nextId = 1;
	for( int i = 0; i < gameLocal.num_entities; ++i )
	{
		const idEntity* ent = gameLocal.entities[i];
		if( ent != NULL && ent->name.Cmpn( "horde_", 6 ) == 0 )
		{
			const int n = atoi( ent->name.c_str() + 6 );
			if( n >= nextId )
			{
				nextId = n + 1;
			}
		}
	}

	idList<idAI*> spawnedAI;
	idList<int> spawnedSpotIdx;
	spawnedAI.SetGranularity( Max( 1, floorSpots.Num() ) );
	spawnedSpotIdx.SetGranularity( Max( 1, floorSpots.Num() ) );

	const int numSpots = floorSpots.Num();
	for( int i = 0; i < numSpots && spawnedAI.Num() < count; ++i )
	{
		const idVec3& org = floorSpots[i];
		idDict dict;
		dict.Set( "classname", classname );
		dict.Set( "origin", org.ToString() );
		dict.Set( "angle", va( "%f", ( playerOrg - org ).ToYaw() ) );
		dict.Set( "name", va( "horde_%d", nextId ) );
		dict.Set( "team", va( "%d", team ) );
		dict.Set( "neverDormant", neverDormant ? "1" : "0" );

		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( dict, &ent ) || ent == NULL )
		{
			continue;
		}
		if( !ent->IsType( idAI::Type ) )
		{
			delete ent;
			continue;
		}
		idAI* ai = static_cast<idAI*>( ent );
		ai->ProcessEvent( &EV_Activate, ai );
		spawnedAI.Append( ai );
		spawnedSpotIdx.Append( i );
		++nextId;
	}

	// Issue deterministic spread MoveToPosition orders across collected floor spots.
	if( numSpots > 0 )
	{
		const int halfOffset = Max( 1, numSpots / 2 );
		for( int i = 0; i < spawnedAI.Num(); ++i )
		{
			const int goalIdx = ( spawnedSpotIdx[i] + halfOffset ) % numSpots;
			idVec3 goalPos = floorSpots[goalIdx];
			spawnedAI[i]->ProcessEvent( &AI_MoveToPosition, goalPos );
			spawnedAI[i]->PostEventMS( &AI_MoveToPosition, 250, goalPos );
		}
	}

	gameLocal.Printf( "ai_spawnHorde: spawned %d/%d %s (team=%d, neverDormant=%d, aas=%d)\n",
		spawnedAI.Num(), count, classname, team, neverDormant, ( aas != NULL ) ? 1 : 0 );
}

/*
==================
AD9_ReadProcessMemoryMiB
==================
*/
static void AD9_ReadProcessMemoryMiB( double& outRssMiB, double& outHwmMiB )
{
	outRssMiB = 0.0;
	outHwmMiB = 0.0;
#if defined(__linux__)
	if( FILE* f = fopen( "/proc/self/status", "r" ) )
	{
		char line[256];
		unsigned long long rssKiB = 0;
		unsigned long long hwmKiB = 0;
		while( fgets( line, sizeof( line ), f ) != NULL )
		{
			unsigned long long val = 0;
			if( idStr::Cmpn( line, "VmRSS:", 6 ) == 0 && sscanf( line + 6, "%llu", &val ) == 1 )
			{
				rssKiB = val;
			}
			else if( idStr::Cmpn( line, "VmHWM:", 6 ) == 0 && sscanf( line + 6, "%llu", &val ) == 1 )
			{
				hwmKiB = val;
			}
		}
		fclose( f );
		outRssMiB = double( rssKiB ) / 1024.0;
		outHwmMiB = double( hwmKiB ) / 1024.0;
	}
#elif defined(_WIN32)
	PROCESS_MEMORY_COUNTERS pmc;
	memset( &pmc, 0, sizeof( pmc ) );
	pmc.cb = sizeof( pmc );
	if( GetProcessMemoryInfo( GetCurrentProcess(), &pmc, sizeof( pmc ) ) )
	{
		outRssMiB = double( pmc.WorkingSetSize ) / ( 1024.0 * 1024.0 );
		outHwmMiB = double( pmc.PeakWorkingSetSize ) / ( 1024.0 * 1024.0 );
	}
#endif
}

/*
==================
Cmd_AD9MemReport_f

Gate AD9-3 / OD-8 process memory, AAS footprint, entity/AI census, and sunkJolt timing report.
==================
*/
void Cmd_AD9MemReport_f( const idCmdArgs& args )
{
	double rssMiB = 0.0;
	double hwmMiB = 0.0;
	AD9_ReadProcessMemoryMiB( rssMiB, hwmMiB );

	int aasHulls = 0;
	uint64 totalAasBytes = 0;
	for( int i = 0; i < gameLocal.NumAAS(); ++i )
	{
		const idAAS* aas = gameLocal.GetAAS( i );
		if( aas == NULL )
		{
			continue;
		}
		const idAASLocal* aasLocal = static_cast<const idAASLocal*>( aas );
		const idAASFile* file = aasLocal->GetFile();
		if( file != NULL )
		{
			++aasHulls;
			const int memSize = file->MemorySize();
			if( memSize > 0 )
			{
				totalAasBytes += uint64( memSize );
			}
		}
	}
	const double aasMiB = double( totalAasBytes ) / ( 1024.0 * 1024.0 );

	int totalEntities = 0;
	int aiTotal = 0;
	int aiAwake = 0;
	int aiDormant = 0;
	for( int i = 0; i < gameLocal.num_entities; ++i )
	{
		const idEntity* ent = gameLocal.entities[i];
		if( ent == NULL )
		{
			continue;
		}
		++totalEntities;
		if( ent->IsType( idAI::Type ) )
		{
			++aiTotal;
			if( ent->fl.isDormant )
			{
				++aiDormant;
			}
			else
			{
				++aiAwake;
			}
		}
	}

	int activeEntities = 0;
	for( const idEntity* check = gameLocal.activeEntities.Next(); check != NULL; check = check->activeNode.Next() )
	{
		++activeEntities;
	}

	sjStepTiming_t sj = {};
	SJ_GetLastStepTiming( sj );

	const bool od8Triggered = ( aasMiB > 1536.0 ) || ( rssMiB > 12288.0 );

	gameLocal.Printf( "ad9MemReport: VmRSS=%.2f MiB VmHWM=%.2f MiB (limit 16384 MiB, OD-8 RSS trigger 12288 MiB)\n",
		rssMiB, hwmMiB );
	gameLocal.Printf( "ad9MemReport: AAS hulls=%d totalFileBytes=%.2f MiB (OD-8 AAS trigger 1536 MiB)\n",
		aasHulls, aasMiB );
	gameLocal.Printf( "ad9MemReport: entities=%d active=%d ai_total=%d ai_awake=%d ai_dormant=%d\n",
		totalEntities, activeEntities, aiTotal, aiAwake, aiDormant );
	gameLocal.Printf( "ad9MemReport: sunkJolt rigids=%u awake=%u lastStep=%.1f us lastRelink=%.1f us (%u)\n",
		sj.rigids, sj.awake, sj.stepUs, sj.relinkUs, sj.relinked );
	gameLocal.Printf( "ad9MemReport: OD-8 VERDICT: %s\n",
		od8Triggered ? "TRIGGERED" : "NO-GO (keep .baas v1)" );
}

/*
==================
Cmd_SJWeaponImpulseTest_f
==================
*/
void Cmd_SJWeaponImpulseTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) || common->IsClient() )
	{
		return;
	}
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player == NULL )
	{
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (no local player)\n" );
		return;
	}

	extern idCVar sj_weaponPushScale;
	const float P = Max( 0.0f, sj_weaponPushScale.GetFloat() );
	if( P <= 0.0f )
	{
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (sj_weaponPushScale <= 0)\n" );
		return;
	}

	// 1. Def resolution checks (precedence, explicit push=0 vs push_scale=0, non-zero NaN fallback, clamps)
	{
		idDict primary, secondary;
		primary.Set( "push", "0" );
		secondary.Set( "push", "5000" );
		weaponImpulseParams_t params = {};
		SJ_ResolveDirectWeaponImpulse( &primary, &secondary, 1.0f, params );
		if( !params.hasAuthoredPush || params.push != 0.0f || params.sourceScale <= 0.0f )
		{
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (explicit push=0 override failed: authored=%d push=%.2f scale=%.2f)\n", params.hasAuthoredPush ? 1 : 0, params.push, params.sourceScale );
			return;
		}
	}
	{
		idDict primary;
		primary.Set( "push", "5000" );
		primary.Set( "push_scale", "0" );
		weaponImpulseParams_t params = {};
		SJ_ResolveDirectWeaponImpulse( &primary, NULL, 1.0f, params );
		if( params.sourceScale != 0.0f )
		{
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (push_scale=0 did not zero sourceScale: %.2f)\n", params.sourceScale );
			return;
		}
	}
	{
		idDict primary, secondary;
		secondary.Set( "push", "1000" );
		secondary.Set( "push_up_bias", "2.5" );
		secondary.Set( "push_spread", "nan" );
		secondary.Set( "push_ragdoll_scale", "-5.0" );
		secondary.Set( "push_live_scale", "-1.0" );
		weaponImpulseParams_t params = {};
		SJ_ResolveDirectWeaponImpulse( &primary, &secondary, 1.0f, params );
		if( !params.hasAuthoredPush || idMath::Fabs( params.push - 1000.0f ) > 0.01f ||
			idMath::Fabs( params.upBias - 0.95f ) > 0.001f ||
			idMath::Fabs( params.spread - 0.5f ) > 0.001f || params.ragdollScale != 0.0f || params.liveActorScale != 0.0f )
		{
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (secondary fallback/NaN/clamp mismatch)\n" );
			return;
		}
	}
	{
		idDict primary, secondary;
		primary.Set( "push", "1000" );
		primary.Set( "push_scale", "2.0" );
		secondary.Set( "push_scale", "0.25" );
		weaponImpulseParams_t params = {};
		SJ_ResolveDirectWeaponImpulse( &primary, &secondary, 1.0f, params );
		if( idMath::Fabs( params.sourceScale - 0.5f * P ) > 0.001f )
		{
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (multiplicative push_scale mismatch: %.3f vs %.3f)\n", params.sourceScale, 0.5f * P );
			return;
		}
	}

	// Pick a clear floor spot near the player using traced line-of-sight first.
	const idVec3 eyePos = player->GetEyePosition();
	const idVec3 fwd = player->viewAngles.ToForward();
	idVec3 spotOrigin = eyePos + fwd * 128.0f;
	{
		trace_t fwdTr;
		gameLocal.clip.TracePoint( fwdTr, eyePos, spotOrigin, MASK_SOLID, player );
		if( fwdTr.fraction < 1.0f )
		{
			spotOrigin = fwdTr.endpos - fwd * 24.0f;
		}
		trace_t downTr;
		gameLocal.clip.TracePoint( downTr, spotOrigin, spotOrigin + idVec3( 0.0f, 0.0f, -256.0f ), MASK_SOLID, player );
		if( downTr.fraction < 1.0f )
		{
			spotOrigin = downTr.endpos + idVec3( 0.0f, 0.0f, 24.0f );
		}
	}

	idList<idEntityPtr<idEntity>> spawned;
	auto cleanupAll = [&]()
	{
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		gameLocal.DrainDynamicObstacleQueue();
		if( SJ_RigidBackendActive() )
		{
			SJ_FlushClips();
		}
	};

	// 2. Live idMoveable rigid prop linear & angular cap test
	const char* boxDefs[] = { "moveable_metalbox1", "moveable_box_large", "moveable_barrel1", "moveable_base" };
	const char* boxDef = NULL;
	for( int i = 0; i < 4; ++i )
	{
		if( gameLocal.FindEntityDefDict( boxDefs[i], false ) != NULL )
		{
			boxDef = boxDefs[i];
			break;
		}
	}
	if( boxDef == NULL )
	{
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (no moveable def found)\n" );
		return;
	}
	idDict boxArgs;
	boxArgs.Set( "classname", boxDef );
	boxArgs.SetVector( "origin", spotOrigin );
	boxArgs.Set( "nodrop", "1" );
	idEntity* boxEnt = NULL;
	if( !gameLocal.SpawnEntityDef( boxArgs, &boxEnt ) || boxEnt == NULL || boxEnt->GetPhysics() == NULL )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (failed to spawn moveable '%s')\n", boxDef );
		return;
	}
	idEntityPtr<idEntity> boxPtr;
	boxPtr = boxEnt;
	spawned.Append( boxPtr );
	boxEnt->GetPhysics()->SetLinearVelocity( vec3_zero );
	boxEnt->GetPhysics()->SetAngularVelocity( vec3_zero );

	idDict extremeDict;
	extremeDict.Set( "push", "10000000" );
	extremeDict.Set( "push_max_vel", "600" );
	extremeDict.Set( "push_max_ang_vel", "20" );
	weaponImpulseParams_t extremeParams = {};
	SJ_ResolveDirectWeaponImpulse( &extremeDict, NULL, 1.0f, extremeParams );
	const idVec3 offCenterPt = boxEnt->GetPhysics()->GetOrigin() + idVec3( 0.0f, 16.0f, 12.0f );
	SJ_ApplyWeaponImpulse( boxEnt, player, 0, offCenterPt, idVec3( 1.0f, 0.0f, 0.0f ), extremeParams );
	const float boxLinSpeed = boxEnt->GetPhysics()->GetLinearVelocity().Length();
	const float boxAngSpeed = boxEnt->GetPhysics()->GetAngularVelocity().Length();
	if( !std::isfinite( boxLinSpeed ) || !std::isfinite( boxAngSpeed ) ||
		boxLinSpeed < 10.0f || boxLinSpeed > 600.5f * P || boxAngSpeed > 20.5f * P )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (rigid cap violated: lin=%.2f ang=%.2f P=%.2f)\n", boxLinSpeed, boxAngSpeed, P );
		return;
	}

	// 2b. Multi-pellet shotgun cap test: 13 consecutive corner hits must stay within directional velocity/spin caps.
	boxEnt->GetPhysics()->SetLinearVelocity( vec3_zero );
	boxEnt->GetPhysics()->SetAngularVelocity( vec3_zero );
	idDict pelletDict;
	pelletDict.Set( "push", "10000" );
	pelletDict.Set( "push_max_vel", "600" );
	pelletDict.Set( "push_max_ang_vel", "20" );
	weaponImpulseParams_t pelletParams = {};
	SJ_ResolveDirectWeaponImpulse( &pelletDict, NULL, 1.0f, pelletParams );
	for( int p = 0; p < 13; ++p )
	{
		SJ_ApplyWeaponImpulse( boxEnt, player, 0, offCenterPt, idVec3( 1.0f, 0.0f, 0.0f ), pelletParams );
	}
	const float pelletLinSpeed = boxEnt->GetPhysics()->GetLinearVelocity().Length();
	const float pelletAngSpeed = boxEnt->GetPhysics()->GetAngularVelocity().Length();
	if( !std::isfinite( pelletLinSpeed ) || !std::isfinite( pelletAngSpeed ) ||
		pelletLinSpeed < 10.0f || pelletLinSpeed > 600.5f * P || pelletAngSpeed > 20.5f * P )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (multi-pellet rigid cap violated: lin=%.2f ang=%.2f P=%.2f)\n", pelletLinSpeed, pelletAngSpeed, P );
		return;
	}

	// 2c. Kinetic fallback test: mp.def "push" "0" still pushes via unified kinetic fallback; "push_scale" "0" disables all impulse.
	if( gameLocal.FindEntityDefDict( "projectile_bullet_pistol", false ) != NULL )
	{
		idDict projArgs;
		projArgs.Set( "classname", "projectile_bullet_pistol" );
		projArgs.SetVector( "origin", spotOrigin + idVec3( 0.0f, 0.0f, 48.0f ) );
		idEntity* projEnt = NULL;
		if( gameLocal.SpawnEntityDef( projArgs, &projEnt ) && projEnt != NULL && projEnt->IsType( idProjectile::Type ) )
		{
			idEntityPtr<idEntity> projPtr;
			projPtr = projEnt;
			spawned.Append( projPtr );
			idProjectile* proj = static_cast<idProjectile*>( projEnt );
			proj->spawnArgs.Set( "push", "0" );
			boxEnt->GetPhysics()->SetLinearVelocity( vec3_zero );
			boxEnt->GetPhysics()->SetAngularVelocity( vec3_zero );
			SJ_ApplyKineticProjectileImpulse( boxEnt, proj, 0, offCenterPt, idVec3( 20000.0f, 0.0f, 0.0f ) );
			const float kinSpeed = boxEnt->GetPhysics()->GetLinearVelocity().Length();
			if( !std::isfinite( kinSpeed ) || kinSpeed < 1.0f || kinSpeed > 600.5f * P )
			{
				cleanupAll();
				gameLocal.Printf( "sj_weaponImpulseTest: FAIL (kinetic fallback push=0 failed: speed=%.2f)\n", kinSpeed );
				return;
			}
			proj->spawnArgs.Set( "push_scale", "0" );
			boxEnt->GetPhysics()->SetLinearVelocity( vec3_zero );
			boxEnt->GetPhysics()->SetAngularVelocity( vec3_zero );
			SJ_ApplyKineticProjectileImpulse( boxEnt, proj, 0, offCenterPt, idVec3( 20000.0f, 0.0f, 0.0f ) );
			const float zeroScaleSpeed = boxEnt->GetPhysics()->GetLinearVelocity().Length();
			if( zeroScaleSpeed > 0.01f )
			{
				cleanupAll();
				gameLocal.Printf( "sj_weaponImpulseTest: FAIL (kinetic fallback push_scale=0 moved box: speed=%.2f)\n", zeroScaleSpeed );
				return;
			}
		}
		else if( projEnt != NULL )
		{
			idEntityPtr<idEntity> tmpProjPtr;
			tmpProjPtr = projEnt;
			spawned.Append( tmpProjPtr );
		}
	}

	// Remove box before spawning AI at the same spot.
	cleanupAll();
	spawned.Clear();

	// 2d. Non-explosion weapon impulse applies bounded velocity to player (CORR-22); explosions still skip player.
	if( player->GetPhysics() != NULL && !player->noclip && !player->spectating )
	{
		const idVec3 savedPlayerVel = player->GetPhysics()->GetLinearVelocity();
		player->GetPhysics()->SetLinearVelocity( vec3_zero );

		idDict playerDirectDict;
		playerDirectDict.Set( "push", "1000000" );
		playerDirectDict.Set( "push_max_vel", "250" );
		weaponImpulseParams_t playerDirectParams = {};
		SJ_ResolveDirectWeaponImpulse( &playerDirectDict, NULL, 1.0f, playerDirectParams );
		SJ_ApplyWeaponImpulse( player, NULL, 0, player->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 36.0f ), idVec3( 1.0f, 0.0f, 0.0f ), playerDirectParams );
		const float playerDirectSpeed = player->GetPhysics()->GetLinearVelocity().Length();

		player->GetPhysics()->SetLinearVelocity( vec3_zero );
		idDict playerBlastDict;
		playerBlastDict.Set( "push", "1000000" );
		playerBlastDict.Set( "push_max_vel", "250" );
		weaponImpulseParams_t playerBlastParams = {};
		SJ_ResolveSplashWeaponImpulse( &playerBlastDict, 1000000.0f, 1.0f, playerBlastParams );
		SJ_ApplyWeaponImpulse( player, NULL, 0, player->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 36.0f ), idVec3( 1.0f, 0.0f, 0.0f ), playerBlastParams );
		const float playerBlastSpeed = player->GetPhysics()->GetLinearVelocity().Length();

		player->GetPhysics()->SetLinearVelocity( savedPlayerVel );

		const float minPlayerSpeed = Min( 5.0f, 100.0f * P );
		if( !std::isfinite( playerDirectSpeed ) || playerDirectSpeed < minPlayerSpeed || playerDirectSpeed > 250.5f * P )
		{
			cleanupAll();
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (player non-explosion impulse speed=%.2f out of bounds [%.1f, %.1f])\n", playerDirectSpeed, minPlayerSpeed, 250.5f * P );
			return;
		}
		if( !std::isfinite( playerBlastSpeed ) || playerBlastSpeed > 0.01f )
		{
			cleanupAll();
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (player explosion impulse moved player: speed=%.2f)\n", playerBlastSpeed );
			return;
		}
	}

	// 3. Live idAI grounded guard + killed ragdoll wake/distribution + RadiusPush dedup test
	const char* aiDef = "monster_zombie_maint";
	if( gameLocal.FindEntityDefDict( aiDef, false ) == NULL )
	{
		gameLocal.Printf( "sj_weaponImpulseTest: PASS (def+rigid checks ok; no '%s' def for AF test)\n", aiDef );
		return;
	}
	idDict aiArgs;
	aiArgs.Set( "classname", aiDef );
	aiArgs.SetVector( "origin", spotOrigin );
	aiArgs.Set( "team", "0" );
	aiArgs.Set( "neverDormant", "1" );
	aiArgs.Set( "def_dropDeathItem", "" );
	idEntity* aiEnt = NULL;
	if( !gameLocal.SpawnEntityDef( aiArgs, &aiEnt ) || aiEnt == NULL || !aiEnt->IsType( idAI::Type ) )
	{
		if( aiEnt != NULL )
		{
			idEntityPtr<idEntity> tmpPtr;
			tmpPtr = aiEnt;
			spawned.Append( tmpPtr );
		}
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (failed to spawn '%s')\n", aiDef );
		return;
	}
	idEntityPtr<idEntity> aiPtr;
	aiPtr = aiEnt;
	spawned.Append( aiPtr );
	idAI* ai = static_cast<idAI*>( aiEnt );
	ai->GetPhysics()->SetLinearVelocity( vec3_zero );

	// 3a. Alive monster must get 0 velocity from direct shot with default push_live_scale=0.
	idDict liveDict;
	liveDict.Set( "push", "50000" );
	weaponImpulseParams_t liveParams = {};
	SJ_ResolveDirectWeaponImpulse( &liveDict, NULL, 1.0f, liveParams );
	SJ_ApplyWeaponImpulse( ai, player, 0, ai->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 36.0f ), idVec3( 1.0f, 0.0f, 0.0f ), liveParams );
	const float liveSpeed = ai->GetPhysics()->GetLinearVelocity().Length();
	if( liveSpeed > 0.01f )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (live AI moved by direct push: speed=%.2f)\n", liveSpeed );
		return;
	}

	// 3a2. Live AI melee impulse moves monster physics without banking velocity into dormant AF.
	{
		idDict meleeDict;
		meleeDict.Set( "push", "12000" );
		weaponImpulseParams_t meleeParams = {};
		SJ_ResolveMeleeWeaponImpulse( &meleeDict, NULL, 1.0f, meleeParams );
		SJ_ApplyWeaponImpulse( ai, player, 0, ai->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 36.0f ), idVec3( 1.0f, 0.0f, 0.0f ), meleeParams );
		const float liveMeleeSpeed = ai->GetPhysics()->GetLinearVelocity().Length();
		if( !std::isfinite( liveMeleeSpeed ) || liveMeleeSpeed < 5.0f )
		{
			cleanupAll();
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (live AI melee push did not move monster: speed=%.2f)\n", liveMeleeSpeed );
			return;
		}
		if( ai->GetAFPhysics() != NULL )
		{
			for( int b = 0; b < ai->GetAFPhysics()->GetNumBodies(); ++b )
			{
				const float dormantSpeed = ai->GetAFPhysics()->GetLinearVelocity( b ).Length();
				if( dormantSpeed > 0.01f )
				{
					cleanupAll();
					gameLocal.Printf( "sj_weaponImpulseTest: FAIL (live AI melee banked velocity %.2f into dormant AF body %d)\n", dormantSpeed, b );
					return;
				}
			}
		}
		ai->GetPhysics()->SetLinearVelocity( vec3_zero );
	}

	// 3b. Activate ragdoll and put it to rest.
	if( !ai->StartRagdoll() || !ai->IsActiveAF() || ai->GetPhysics() == NULL )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (StartRagdoll failed)\n" );
		return;
	}
	idPhysics* ragPhys = ai->GetPhysics();
	auto setRagdollImpact = [&]( bool enable )
	{
		if( ragPhys->IsType( idPhysics_SJRagdoll::Type ) )
		{
			idPhysics_SJRagdoll* sjRag = static_cast<idPhysics_SJRagdoll*>( ragPhys );
			if( enable )
			{
				sjRag->EnableImpact();
			}
			else
			{
				sjRag->DisableImpact();
			}
		}
		else if( ragPhys->IsType( idPhysics_AF::Type ) )
		{
			idPhysics_AF* afP = static_cast<idPhysics_AF*>( ragPhys );
			if( enable )
			{
				afP->EnableImpact();
			}
			else
			{
				afP->DisableImpact();
			}
		}
	};
	ragPhys->PutToRest();
	if( !ragPhys->IsAtRest() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (AF did not enter rest)\n" );
		return;
	}

	// 3c. push_ragdoll_scale=0 must leave resting ragdoll asleep.
	idDict noRagDict;
	noRagDict.Set( "push", "50000" );
	noRagDict.Set( "push_ragdoll_scale", "0" );
	weaponImpulseParams_t noRagParams = {};
	SJ_ResolveDirectWeaponImpulse( &noRagDict, NULL, 1.0f, noRagParams );
	SJ_ApplyWeaponImpulse( ai, player, 0, ai->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 36.0f ), idVec3( 1.0f, 0.0f, 0.0f ), noRagParams );
	if( !ragPhys->IsAtRest() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (push_ragdoll_scale=0 woke resting ragdoll)\n" );
		return;
	}

	// 3c2. DisableImpact() (idCorpse invariance) must keep resting ragdoll asleep.
	setRagdollImpact( false );
	{
		idDict corpseTestDict;
		corpseTestDict.Set( "push", "50000" );
		weaponImpulseParams_t corpseTestParams = {};
		SJ_ResolveDirectWeaponImpulse( &corpseTestDict, NULL, 1.0f, corpseTestParams );
		SJ_ApplyWeaponImpulse( ai, player, 0, ai->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 36.0f ), idVec3( 1.0f, 0.0f, 0.0f ), corpseTestParams );
		if( !ragPhys->IsAtRest() )
		{
			setRagdollImpact( true );
			cleanupAll();
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (DisableImpact AF woke on weapon impulse)\n" );
			return;
		}
	}
	setRagdollImpact( true );

	// 3d. Direct unified push wakes resting ragdoll and distributes velocity cleanly.
	idDict ragDict;
	ragDict.Set( "push", "12000" );
	ragDict.Set( "push_ragdoll_scale", "1.0" );
	ragDict.Set( "push_spread", "0.5" );
	ragDict.Set( "push_up_bias", "0.25" );
	weaponImpulseParams_t ragParams = {};
	SJ_ResolveDirectWeaponImpulse( &ragDict, NULL, 1.0f, ragParams );
	SJ_ApplyWeaponImpulse( ai, player, 0, ai->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 36.0f ), idVec3( 1.0f, 0.0f, 0.0f ), ragParams );
	if( ragPhys->IsAtRest() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (direct push failed to wake resting ragdoll)\n" );
		return;
	}
	const float ragMass = ragPhys->GetMass( -1 );
	if( !std::isfinite( ragMass ) || ragMass <= 1.0f )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (fresh ragdoll totalMass not initialized: %.2f)\n", ragMass );
		return;
	}
	const int numBodies = ai->GetAFNumBodies();
	float maxBodySpeed = 0.0f;
	for( int b = 0; b < numBodies; ++b )
	{
		const idVec3 v = ragPhys->GetLinearVelocity( b );
		if( !std::isfinite( v.x ) || !std::isfinite( v.y ) || !std::isfinite( v.z ) )
		{
			cleanupAll();
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (NaN velocity on AF body %d)\n", b );
			return;
		}
		maxBodySpeed = Max( maxBodySpeed, v.Length() );
	}
	if( maxBodySpeed < 5.0f || maxBodySpeed > 600.5f * P )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (direct ragdoll maxBodySpeed=%.2f out of bounds)\n", maxBodySpeed );
		return;
	}

	// 3e. RadiusPush dedup test: put ragdoll to rest and blast nearby; must wake and stay bounded (not 12x blown out).
	ragPhys->PutToRest();
	idDict splashDict;
	splashDict.Set( "push", "10000" );
	splashDict.Set( "push_spread", "0.85" );
	splashDict.Set( "push_up_bias", "0.45" );
	splashDict.Set( "push_max_vel", "600" );
	const idVec3 afCenter = ragPhys->GetAbsBounds().GetCenter();
	idVec3 blastOrigin = afCenter + idVec3( 0.0f, 0.0f, 12.0f );
	{
		trace_t blastTr;
		gameLocal.clip.TracePoint( blastTr, afCenter, afCenter + idVec3( 0.0f, 0.0f, 16.0f ), MASK_SOLID, ai );
		if( blastTr.fraction < 1.0f )
		{
			blastOrigin = blastTr.endpos - idVec3( 0.0f, 0.0f, 2.0f );
		}
	}
	gameLocal.RadiusPush( blastOrigin, 64.0f, 10000.0f, NULL, NULL, 1.0f, false, &splashDict );
	if( ragPhys->IsAtRest() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (RadiusPush failed to wake ragdoll)\n" );
		return;
	}
	float avgBlastSpeed = 0.0f;
	for( int b = 0; b < numBodies; ++b )
	{
		const idVec3 v = ragPhys->GetLinearVelocity( b );
		if( !std::isfinite( v.x ) || !std::isfinite( v.y ) || !std::isfinite( v.z ) )
		{
			cleanupAll();
			gameLocal.Printf( "sj_weaponImpulseTest: FAIL (NaN velocity after RadiusPush on body %d)\n", b );
			return;
		}
		avgBlastSpeed += v.Length();
	}
	avgBlastSpeed /= Max( 1, numBodies );
	if( avgBlastSpeed < 5.0f || avgBlastSpeed > 600.5f * P )
	{
		cleanupAll();
		gameLocal.Printf( "sj_weaponImpulseTest: FAIL (RadiusPush ragdoll avgSpeed=%.2f out of bounds)\n", avgBlastSpeed );
		return;
	}

	cleanupAll();
	gameLocal.Printf( "sj_weaponImpulseTest: PASS (sj=%d rigid_lin=%.1f rigid_ang=%.1f pellet_lin=%.1f live=%.1f rag_mass=%.1f rag_direct=%.1f rag_blast=%.1f)\n",
		SJ_RigidBackendActive() ? 1 : 0, boxLinSpeed, boxAngSpeed, pelletLinSpeed, liveSpeed, ragMass, maxBodySpeed, avgBlastSpeed );
}

/*
==================
Cmd_SJRagdollTest_f
==================
*/
void Cmd_SJRagdollTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) || common->IsClient() )
	{
		return;
	}
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player == NULL )
	{
		gameLocal.Printf( "sj_ragdollTest: FAIL (no local player)\n" );
		return;
	}

	const char* aiDef = "monster_zombie_maint";
	if( gameLocal.FindEntityDefDict( aiDef, false ) == NULL )
	{
		gameLocal.Printf( "sj_ragdollTest: FAIL (entityDef '%s' not found)\n", aiDef );
		return;
	}

	// Pick a traced clear floor spot near the player.
	const idVec3 eyePos = player->GetEyePosition();
	const idVec3 fwd = player->viewAngles.ToForward();
	idVec3 spotOrigin = eyePos + fwd * 128.0f;
	{
		trace_t fwdTr;
		gameLocal.clip.TracePoint( fwdTr, eyePos, spotOrigin, MASK_SOLID, player );
		if( fwdTr.fraction < 1.0f )
		{
			spotOrigin = fwdTr.endpos - fwd * 24.0f;
		}
		trace_t downTr;
		gameLocal.clip.TracePoint( downTr, spotOrigin, spotOrigin + idVec3( 0.0f, 0.0f, -256.0f ), MASK_SOLID, player );
		if( downTr.fraction < 1.0f )
		{
			spotOrigin = downTr.endpos + idVec3( 0.0f, 0.0f, 4.0f );
		}
	}

	idList<idEntityPtr<idEntity>> spawned;
	auto cleanupAll = [&]()
	{
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		gameLocal.DrainDynamicObstacleQueue();
		if( SJ_RigidBackendActive() )
		{
			SJ_FlushClips();
		}
	};

	const int maxActiveCap = sj_maxActiveRagdolls.GetInteger();
	const bool expectSJ = SJ_RigidBackendActive() && sj_ragdolls.GetBool() &&
						  maxActiveCap > 0 && idPhysics_SJRagdoll::GetActiveCount() < unsigned( maxActiveCap );

	idDict aiArgs;
	aiArgs.Set( "classname", aiDef );
	aiArgs.SetVector( "origin", spotOrigin );
	aiArgs.Set( "team", "0" );
	aiArgs.Set( "neverDormant", "1" );
	aiArgs.Set( "def_dropDeathItem", "" );

	idEntity* aiEnt = NULL;
	if( !gameLocal.SpawnEntityDef( aiArgs, &aiEnt ) || aiEnt == NULL || !aiEnt->IsType( idAI::Type ) )
	{
		if( aiEnt != NULL )
		{
			idEntityPtr<idEntity> tmpPtr;
			tmpPtr = aiEnt;
			spawned.Append( tmpPtr );
		}
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (failed to spawn '%s')\n", aiDef );
		return;
	}
	idEntityPtr<idEntity> aiPtr;
	aiPtr = aiEnt;
	spawned.Append( aiPtr );
	idAI* ai = static_cast<idAI*>( aiEnt );

	// Set actor linear velocity BEFORE StartRagdoll() to verify velocity handoff.
	ai->GetPhysics()->SetLinearVelocity( idVec3( 180.0f, 0.0f, 0.0f ) );

	if( !ai->StartRagdoll() || !ai->IsActiveAF() || ai->GetPhysics() == NULL )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (StartRagdoll failed)\n" );
		return;
	}

	idPhysics* ragPhys = ai->GetPhysics();
	const bool isSJ = ragPhys->IsType( idPhysics_SJRagdoll::Type );
	const bool isAF = ragPhys->IsType( idPhysics_AF::Type );
	if( expectSJ && !isSJ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (expected Jolt ragdoll backend, got %s)\n", ragPhys->GetClassname() );
		return;
	}
	if( !expectSJ && !isAF )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (expected idPhysics_AF backend, got %s)\n", ragPhys->GetClassname() );
		return;
	}
	const char* backendName = isSJ ? "jolt" : "af";

	if( ragPhys->IsAtRest() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (ragdoll started at rest on frame 0)\n" );
		return;
	}

	const int numBodies = ai->GetAFNumBodies();
	if( numBodies <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (invalid body count %d)\n", numBodies );
		return;
	}

	float sumHandoffSpeed = 0.0f;
	for( int b = 0; b < numBodies; ++b )
	{
		const idVec3 v = ragPhys->GetLinearVelocity( b );
		if( !std::isfinite( v.x ) || !std::isfinite( v.y ) || !std::isfinite( v.z ) )
		{
			cleanupAll();
			gameLocal.Printf( "sj_ragdollTest: FAIL (non-finite handoff velocity on body %d)\n", b );
			return;
		}
		sumHandoffSpeed += v.Length();
	}
	const float avgHandoffSpeed = sumHandoffSpeed / float( numBodies );
	if( !std::isfinite( avgHandoffSpeed ) || avgHandoffSpeed <= 40.0f )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (velocity handoff avg=%.1f <= 40.0 u/s)\n", avgHandoffSpeed );
		return;
	}

	// Verify backend-agnostic idCorpse::WriteActorPose succeeds on the active ragdoll.
	idFile_Memory corpsePose;
	if( !idCorpse::WriteActorPose( ai, corpsePose ) || corpsePose.Length() < 29 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (idCorpse::WriteActorPose failed, bytes=%d)\n", corpsePose.Length() );
		return;
	}

	// Put ragdoll to rest, verify IsAtRest(), then wake with SJ_ApplyWeaponImpulse(push=12000).
	ragPhys->PutToRest();
	if( !ragPhys->IsAtRest() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (ragdoll did not enter rest)\n" );
		return;
	}

	extern idCVar sj_weaponPushScale;
	const float P = Max( 0.0f, sj_weaponPushScale.GetFloat() );
	idDict pushDict;
	pushDict.Set( "push", "12000" );
	pushDict.Set( "push_ragdoll_scale", "1.0" );
	pushDict.Set( "push_spread", "0.5" );
	pushDict.Set( "push_up_bias", "0.25" );
	pushDict.Set( "push_max_vel", "600" );
	pushDict.Set( "push_max_ang_vel", "20" );
	weaponImpulseParams_t pushParams = {};
	SJ_ResolveDirectWeaponImpulse( &pushDict, NULL, 1.0f, pushParams );
	SJ_ApplyWeaponImpulse( ai, player, 0, ragPhys->GetOrigin( 0 ), idVec3( 1.0f, 0.0f, 0.0f ), pushParams );

	if( isSJ )
	{
		SJ_BeginRigidTick( 1.0f );
		SJ_RunRigidTick();
	}

	if( ragPhys->IsAtRest() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (weapon impulse failed to wake resting ragdoll)\n" );
		return;
	}

	float maxWakeVel = 0.0f;
	for( int b = 0; b < numBodies; ++b )
	{
		const idVec3 v = ragPhys->GetLinearVelocity( b );
		if( !std::isfinite( v.x ) || !std::isfinite( v.y ) || !std::isfinite( v.z ) )
		{
			cleanupAll();
			gameLocal.Printf( "sj_ragdollTest: FAIL (non-finite wake velocity on body %d)\n", b );
			return;
		}
		maxWakeVel = Max( maxWakeVel, v.Length() );
	}
	const float wakeUpperBound = Max( 700.0f, 600.5f * P + 100.0f );
	if( !std::isfinite( maxWakeVel ) || maxWakeVel < 5.0f || maxWakeVel > wakeUpperBound )
	{
		cleanupAll();
		gameLocal.Printf( "sj_ragdollTest: FAIL (wake_vel=%.1f out of bounds [5.0, %.1f])\n", maxWakeVel, wakeUpperBound );
		return;
	}

	// Verify SetContents(0) / SetClipMask(0) propagation (CORR-7) and restore masks cleanly.
	{
		const int savedContents = ragPhys->GetContents( -1 );
		const int savedClipMask = ragPhys->GetClipMask( -1 );
		ragPhys->SetContents( 0 );
		ragPhys->SetClipMask( 0 );
		if( ragPhys->GetContents( -1 ) != 0 || ragPhys->GetClipMask( -1 ) != 0 )
		{
			ragPhys->SetContents( savedContents );
			ragPhys->SetClipMask( savedClipMask );
			cleanupAll();
			gameLocal.Printf( "sj_ragdollTest: FAIL (SetContents(0)/SetClipMask(0) did not clear masks: c=%d m=%d)\n",
				ragPhys->GetContents( -1 ), ragPhys->GetClipMask( -1 ) );
			return;
		}
		if( isSJ && static_cast<idPhysics_SJRagdoll*>( ragPhys )->IsImpactEnabled() )
		{
			ragPhys->SetContents( savedContents );
			ragPhys->SetClipMask( savedClipMask );
			cleanupAll();
			gameLocal.Printf( "sj_ragdollTest: FAIL (zero contents/clipMask left Jolt ragdoll impact-enabled)\n" );
			return;
		}
		if( isSJ )
		{
			ragPhys->SetClipMask( MASK_MONSTERSOLID, 0 );
			if( ( ragPhys->GetClipMask( -1 ) & MASK_MONSTERSOLID ) != MASK_MONSTERSOLID )
			{
				ragPhys->SetContents( savedContents );
				ragPhys->SetClipMask( savedClipMask );
				cleanupAll();
				gameLocal.Printf( "sj_ragdollTest: FAIL (per-part SetClipMask did not update combined GetClipMask(-1))\n" );
				return;
			}
		}
		ragPhys->SetContents( savedContents );
		ragPhys->SetClipMask( savedClipMask );
	}

	// Verify SetGravity(vec3_origin) + SetLinearVelocity propagation (NEW-2) and restore gravity cleanly.
	{
		const idVec3 savedGravity = ragPhys->GetGravity();
		ragPhys->SetGravity( vec3_origin );
		if( ragPhys->GetGravity().LengthSqr() > 1.0e-6f )
		{
			ragPhys->SetGravity( savedGravity );
			cleanupAll();
			gameLocal.Printf( "sj_ragdollTest: FAIL (SetGravity(vec3_origin) did not zero gravity)\n" );
			return;
		}
		const idVec3 testVel( 0.0f, 0.0f, 40.0f );
		const int velPartId = isSJ ? -1 : 0;
		ragPhys->SetLinearVelocity( testVel, velPartId );
		ragPhys->SetAngularVelocity( vec3_zero, velPartId );
		if( isSJ )
		{
			SJ_BeginRigidTick( 1.0f );
			SJ_RunRigidTick();
			const float expectedDrop = 1066.0f / Max( 30.0f, float( com_engineHz_latched ) );
			float totalMass = 0.0f;
			float weightedVz = 0.0f;
			for( int b = 0; b < numBodies; ++b )
			{
				const idVec3 bv = ragPhys->GetLinearVelocity( b );
				const float bm = Max( 0.5f, ragPhys->GetMass( b ) );
				if( !std::isfinite( bv.z ) )
				{
					ragPhys->SetGravity( savedGravity );
					cleanupAll();
					gameLocal.Printf( "sj_ragdollTest: FAIL (SetGravity(vec3_origin) + SetLinearVelocity produced non-finite vz on body %d)\n", b );
					return;
				}
				weightedVz += bm * bv.z;
				totalMass += bm;
			}
			const float comVz = ( totalMass > 0.0f ) ? ( weightedVz / totalMass ) : 0.0f;
			if( !std::isfinite( comVz ) || comVz < testVel.z - expectedDrop * 0.4f )
			{
				ragPhys->SetGravity( savedGravity );
				cleanupAll();
				gameLocal.Printf( "sj_ragdollTest: FAIL (SetGravity(vec3_origin) + SetLinearVelocity dropped comVz=%.2f)\n", comVz );
				return;
			}
		}
		else
		{
			const idVec3 curVel = ragPhys->GetLinearVelocity( 0 );
			if( !std::isfinite( curVel.z ) || idMath::Fabs( curVel.z - testVel.z ) > 1.0f )
			{
				ragPhys->SetGravity( savedGravity );
				cleanupAll();
				gameLocal.Printf( "sj_ragdollTest: FAIL (SetLinearVelocity failed on AF: vz=%.2f)\n", curVel.z );
				return;
			}
		}
		ragPhys->SetGravity( savedGravity );
	}

	cleanupAll();
	gameLocal.Printf( "sj_ragdollTest: PASS (backend=%s bodies=%d handoff=%.1f wake_vel=%.1f)\n",
		backendName, numBodies, avgHandoffSpeed, maxWakeVel );
}

/*
==================
Cmd_SJDestructTest_f
==================
*/
void Cmd_SJDestructTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) || common->IsClient() )
	{
		return;
	}
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player == NULL )
	{
		gameLocal.Printf( "sj_destructTest: FAIL (no local player)\n" );
		return;
	}

	SJ_RegisterDestructEntityDefs();

	const char* dmgDefName = "damage_generic";
	const idDict* dmgDict = gameLocal.FindEntityDefDict( dmgDefName, false );
	if( dmgDict == NULL )
	{
		gameLocal.Printf( "sj_destructTest: FAIL (damageDef '%s' not found)\n", dmgDefName );
		return;
	}
	const float baseDamage = Max( 1.0f, dmgDict->GetFloat( "damage", "20" ) );
	const float scaleFor5Dmg = 5.0f / baseDamage;
	const float scaleFor80Dmg = 80.0f / baseDamage;

	// Pick a clear floor location near the player.
	const idVec3 eyePos = player->GetEyePosition();
	idVec3 fwd, right, upVec;
	player->viewAngles.ToVectors( &fwd, &right, &upVec );
	idVec3 fwd2D( fwd.x, fwd.y, 0.0f );
	if( fwd2D.Normalize() < 1.0e-4f )
	{
		fwd2D.Set( 1.0f, 0.0f, 0.0f );
	}
	idVec3 floorOrigin = player->GetPhysics()->GetOrigin() + fwd2D * 160.0f;
	const idVec3 offsets[] =
	{
		idVec3( 0.0f, 0.0f, 0.0f ),
		right * 128.0f,
		-right * 128.0f,
		-fwd * 128.0f
	};
	for( int o = 0; o < 4; ++o )
	{
		const idVec3 probe = player->GetPhysics()->GetOrigin() + fwd2D * 160.0f + offsets[o] + idVec3( 0.0f, 0.0f, 32.0f );
		trace_t tr;
		gameLocal.clip.TracePoint( tr, eyePos, probe, MASK_SOLID, player );
		if( tr.fraction >= 0.99f )
		{
			trace_t downTr;
			gameLocal.clip.TracePoint( downTr, probe, probe + idVec3( 0.0f, 0.0f, -256.0f ), MASK_SOLID, player );
			if( downTr.fraction < 1.0f )
			{
				floorOrigin = downTr.endpos;
				break;
			}
		}
	}

	idList<idEntityPtr<idEntity>> spawned;
	auto trackEntity = [&]( idEntity* e )
	{
		if( e != NULL )
		{
			idEntityPtr<idEntity> ptr;
			ptr = e;
			spawned.Append( ptr );
		}
	};

	// Drain any stale pending fluid aperture events before starting.
	idList<sjFluidApertureEvent_t> drained;
	SJ_ConsumeFluidApertureEvents( drained );

	const timeState_t savedFast = gameLocal.fast;
	const timeState_t savedSlow = gameLocal.slow;
	const int savedGroup = gameLocal.selectedGroup;
	const int savedFrameNum = gameLocal.framenum;

	auto cleanupAll = [&]()
	{
		for( int e = 0; e < MAX_GENTITIES; ++e )
		{
			idEntity* ent = gameLocal.entities[e];
			if( ent != NULL && ent->IsType( idDestructPiece::Type ) )
			{
				ent->PostEventMS( &EV_Remove, 0 );
			}
		}
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		SJ_ConsumeFluidApertureEvents( drained );
		gameLocal.DrainDynamicObstacleQueue();
		if( SJ_RigidBackendActive() )
		{
			SJ_FlushClips();
		}
		gameLocal.fast = savedFast;
		gameLocal.slow = savedSlow;
		gameLocal.SelectTimeGroup( savedGroup );
		gameLocal.framenum = savedFrameNum;
	};

	auto stepTicks = [&]( int numTicks, int dtMs )
	{
		for( int t = 0; t < numTicks; ++t )
		{
			gameLocal.fast.previousTime = gameLocal.fast.time;
			gameLocal.fast.time += dtMs;
			gameLocal.slow.previousTime = gameLocal.slow.time;
			gameLocal.slow.time += dtMs;
			gameLocal.SelectTimeGroup( 0 );
			gameLocal.framenum++;
			if( SJ_RigidBackendActive() )
			{
				SJ_BeginRigidTick( 1.0f );
				SJ_RunRigidTick();
			}
			for( int i = 0; i < spawned.Num(); ++i )
			{
				idEntity* ent = spawned[i].GetEntity();
				if( ent != NULL && ( ent->GetThinkFlags() & TH_THINK ) != 0 )
				{
					ent->Think();
				}
			}
			for( int e = 0; e < MAX_GENTITIES; ++e )
			{
				idEntity* ent = gameLocal.entities[e];
				if( ent != NULL && ent->IsType( idDestructPiece::Type ) && ( ent->GetThinkFlags() & TH_THINK ) != 0 )
				{
					ent->Think();
				}
			}
			idEvent::ServiceEvents();
		}
	};

	// 1. Spawn supported breakable wall & sealed fluid barrier (pieces >= 512 u^3)
	const idVec3 wallOrigin = floorOrigin + idVec3( 0.0f, 0.0f, 64.0f );
	idDict wallArgs;
	wallArgs.Set( "classname", "func_destruct" );
	wallArgs.Set( "name", "sj_destructTest_wall" );
	wallArgs.SetVector( "origin", wallOrigin );
	wallArgs.Set( "size", "128 16 128" );
	wallArgs.Set( "break_mode", "supported" );
	wallArgs.Set( "anchor_sides", "bottom" );
	wallArgs.Set( "require_support", "1" );
	wallArgs.Set( "piece_count", "16" );
	wallArgs.Set( "voronoi", "1" );
	wallArgs.Set( "fracture_seed", "7" );
	wallArgs.Set( "health", "40" );
	wallArgs.Set( "min_damage", "10" );
	wallArgs.Set( "chunk_health", "40" );
	wallArgs.Set( "light_volume_u3", "512" );
	wallArgs.Set( "fluid_element", "1" );
	wallArgs.Set( "sealed_volume_q", "160" );
	wallArgs.Set( "fluid_seal", "1" );

	idEntity* wallEnt = NULL;
	if( !gameLocal.SpawnEntityDef( wallArgs, &wallEnt ) || wallEnt == NULL || !wallEnt->IsType( idFuncDestruct::Type ) )
	{
		trackEntity( wallEnt );
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (failed to spawn supported wall)\n" );
		return;
	}
	trackEntity( wallEnt );
	idFuncDestruct* wall = static_cast<idFuncDestruct*>( wallEnt );

	const destructObject_t* wallObj = wall->GetDestructObject();
	if( wallObj == NULL || wall->GetPieceCount() < 4 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (wall pieceCount=%d invalid)\n", wall->GetPieceCount() );
		return;
	}

	// Verify intact wall clears TH_UPDATEVISUALS & TH_THINK after Present(), and Hide()/Show() frees/restores modelDefHandle
	wall->Present();
	if( ( wall->GetThinkFlags() & ( TH_THINK | TH_UPDATEVISUALS ) ) != 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (intact wall kept thinkFlags=0x%x after Present)\n", wall->GetThinkFlags() );
		return;
	}
	if( wall->GetModelDefHandle() == -1 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (intact wall missing modelDefHandle)\n" );
		return;
	}
	wall->Hide();
	if( wall->GetModelDefHandle() != -1 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (Hide() did not free wall modelDefHandle=%d)\n", wall->GetModelDefHandle() );
		return;
	}
	wall->Show();
	wall->Present();
	if( wall->GetModelDefHandle() == -1 || ( wall->GetThinkFlags() & ( TH_THINK | TH_UPDATEVISUALS ) ) != 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (Show() failed to restore modelDefHandle=%d or clear thinkFlags=0x%x)\n",
			wall->GetModelDefHandle(), wall->GetThinkFlags() );
		return;
	}

	uint64_t maskLo0 = 0ull, maskHi0 = 0ull;
	wall->GetAttachedMask( maskLo0, maskHi0 );
	const uint32_t ap0 = wall->GetPieceAperture( 0 );
	if( ap0 == 0u || SJ_IsFluidApertureOpen( ap0 ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (initial aperture missing or already open)\n" );
		return;
	}

	// Verify closed aperture blocks fluid grid face check before fracture
	const idBounds centerFace( wallOrigin + idVec3( -8.0f, -8.0f, -8.0f ), wallOrigin + idVec3( 8.0f, 8.0f, 8.0f ) );
	if( !SJ_FluidFaceBlockedByClosedAperture( centerFace ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (SJ_FluidFaceBlockedByClosedAperture returned false for intact barrier)\n" );
		return;
	}

	// Spawn a resting rigid crate atop the upper section of the wall
	const char* crateClass = "moveable_metalbox1";
	if( gameLocal.FindEntityDefDict( crateClass, false ) == NULL )
	{
		if( gameLocal.FindEntityDefDict( "moveable_box_large", false ) != NULL ) crateClass = "moveable_box_large";
		else if( gameLocal.FindEntityDefDict( "moveable_barrel1", false ) != NULL ) crateClass = "moveable_barrel1";
		else crateClass = "moveable_base";
	}
	idDict crateArgs;
	crateArgs.Set( "classname", crateClass );
	if( idStr::Icmp( crateClass, "moveable_base" ) == 0 )
	{
		crateArgs.Set( "model", "models/mapobjects/crates/crate01.lwo" );
	}
	crateArgs.Set( "mass", "40" );
	crateArgs.Set( "nodrop", "1" );
	crateArgs.SetVector( "origin", wallOrigin + idVec3( 0.0f, 0.0f, 76.0f ) );

	idEntity* crateEnt = NULL;
	if( gameLocal.SpawnEntityDef( crateArgs, &crateEnt ) && crateEnt != NULL )
	{
		trackEntity( crateEnt );
		idBounds crateBox( idVec3( -12.0f, -12.0f, -12.0f ), idVec3( 12.0f, 12.0f, 12.0f ) );
		idPhysics* cp = crateEnt->GetPhysics();
		if( cp != NULL )
		{
			cp->SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( crateBox ) ), 0.5f );
			cp->SetMass( 40.0f );
			cp->SetContents( CONTENTS_SOLID );
			cp->PutToRest();
		}
	}
	if( crateEnt != NULL && crateEnt->GetPhysics() != NULL )
	{
		crateEnt->GetPhysics()->PutToRest();
	}
	stepTicks( 3, 16 );

	// Test 1: DQ5 min_damage = 10 gate (5 dmg must NOT break anything)
	wall->Damage( player, player, idVec3( 0.0f, 1.0f, 0.0f ), dmgDefName, scaleFor5Dmg, 0 );
	uint64_t maskLo1 = 0ull, maskHi1 = 0ull;
	wall->GetAttachedMask( maskLo1, maskHi1 );
	if( maskLo1 != maskLo0 || maskHi1 != maskHi0 || SJ_GetPendingFluidApertureEventCount() != 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (DQ5 min_damage=10 gate failed: 5 dmg modified wall or opened aperture)\n" );
		return;
	}

	// Test 2: Partial "supported" fracture + cantilever collapse + TracePoint pass-through + waking resting crate
	// Break a lower-support anchor / lower-band piece to trigger BFS cantilever drop on upper pieces
	int targetPiece = 0;
	for( int p = 0; p < wall->GetPieceCount(); ++p )
	{
		if( ( wallObj->fixedMask[p >> 6] & ( 1ull << ( p & 63 ) ) ) != 0ull )
		{
			targetPiece = p;
			break;
		}
	}
	const idVec3 breakComWorld = wallOrigin + wallObj->pieces[targetPiece].comLocal;
	wall->Damage( player, player, idVec3( 0.0f, 1.0f, 0.0f ), dmgDefName, scaleFor80Dmg, targetPiece );

	// Break top pieces directly beneath the crate's 24x24 footprint (local X in [-14, 14], top Z >= 56)
	const idBounds crateSupportBox( idVec3( -14.0f, -14.0f, 48.0f ), idVec3( 14.0f, 14.0f, 68.0f ) );
	uint64_t curLo = 0ull, curHi = 0ull;
	wall->GetAttachedMask( curLo, curHi );
	for( int p = 0; p < wall->GetPieceCount(); ++p )
	{
		const uint64_t w = ( p < 64 ) ? curLo : curHi;
		if( ( w & ( 1ull << ( p & 63 ) ) ) == 0ull )
		{
			continue;
		}
		if( wallObj->pieces[p].boundsLocal.IntersectsBounds( crateSupportBox ) )
		{
			wall->Damage( player, player, idVec3( 0.0f, 1.0f, 0.0f ), dmgDefName, scaleFor80Dmg, p );
			wall->GetAttachedMask( curLo, curHi );
		}
	}

	uint64_t maskLo2 = 0ull, maskHi2 = 0ull;
	wall->GetAttachedMask( maskLo2, maskHi2 );
	if( ( maskLo2 == maskLo0 && maskHi2 == maskHi0 ) || ( ( maskLo2 | maskHi2 ) == 0ull ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (expected partial fracture, lo=0x%llx hi=0x%llx)\n",
			static_cast<unsigned long long>( maskLo2 ), static_cast<unsigned long long>( maskHi2 ) );
		return;
	}

	// Verify native TracePoint passes straight through the broken hole
	trace_t holeTr;
	gameLocal.clip.TracePoint( holeTr, breakComWorld + idVec3( 0.0f, -14.0f, 0.0f ), breakComWorld + idVec3( 0.0f, 14.0f, 0.0f ), MASK_SOLID, NULL );
	if( holeTr.fraction < 1.0f && holeTr.c.entityNum == wall->entityNumber )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (TracePoint did not pass through broken piece %d)\n", targetPiece );
		return;
	}

	// Verify same-tick fluid aperture events fired
	idList<sjFluidApertureEvent_t> wallEvents;
	SJ_ConsumeFluidApertureEvents( wallEvents );
	if( wallEvents.Num() <= 0 || wallEvents[0].releasedVolumeQ <= 0.0f )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (fluid aperture events=%d invalid)\n", wallEvents.Num() );
		return;
	}

	// Check crate wake + spawned >= 512 u^3 idDestructPiece chunks settle cleanly
	int heavyChunkCount = 0;
	for( int e = 0; e < MAX_GENTITIES; ++e )
	{
		if( gameLocal.entities[e] != NULL && gameLocal.entities[e]->IsType( idDestructPiece::Type ) )
		{
			++heavyChunkCount;
		}
	}
	if( heavyChunkCount <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (expected >= 512 u^3 idDestructPiece entities, got %d)\n", heavyChunkCount );
		return;
	}

	stepTicks( 3, 16 );
	if( crateEnt != NULL && crateEnt->GetPhysics() != NULL && crateEnt->GetPhysics()->IsAtRest() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (sleeping crate atop broken wall failed to wake)\n" );
		return;
	}
	stepTicks( 90, 16 );

	// Test 3: Two-tier DQ6 < 512 u^3 M4-B light shards (0 entity slots, 2s -> 5s lifecycle)
	int piecesBeforeLight = 0;
	for( int e = 0; e < MAX_GENTITIES; ++e )
	{
		if( gameLocal.entities[e] != NULL && gameLocal.entities[e]->IsType( idDestructPiece::Type ) )
		{
			++piecesBeforeLight;
		}
	}

	// Probe a verified interior room position clear of walls and the supported test wall, then blast inward.
	const idVec3 lightProbeBase = floorOrigin + idVec3( 0.0f, 0.0f, 24.0f );
	struct lightProbeCand_t
	{
		idVec3 dir;
		float startOffset;
	};
	const lightProbeCand_t lightCands[] =
	{
		{ idVec3( 0.0f, -1.0f, 0.0f ), 24.0f },
		{ idVec3( 0.0f, 1.0f, 0.0f ), 24.0f },
		{ idVec3( 1.0f, 0.0f, 0.0f ), 80.0f },
		{ idVec3( -1.0f, 0.0f, 0.0f ), 80.0f }
	};
	idVec3 lightOrigin = floorOrigin + idVec3( 0.0f, -40.0f, 24.0f );
	idVec3 lightBlastDir( 0.0f, 1.0f, 0.0f );
	const idBounds lightBox( idVec3( -10.0f, -10.0f, -18.0f ), idVec3( 10.0f, 10.0f, 18.0f ) );
	for( int d = 0; d < 4; ++d )
	{
		const idVec3 startPt = lightProbeBase + lightCands[d].dir * lightCands[d].startOffset;
		const idVec3 endPt = lightProbeBase + lightCands[d].dir * 160.0f;
		trace_t roomTr;
		gameLocal.clip.TraceBounds( roomTr, startPt, endPt, lightBox, MASK_SOLID, player );
		if( roomTr.fraction > 0.0f )
		{
			const float travel = ( endPt - startPt ).Length() * roomTr.fraction;
			const float clampedDist = Min( 128.0f, lightCands[d].startOffset + Max( 0.0f, travel - 24.0f ) );
			const idVec3 candPos = lightProbeBase + lightCands[d].dir * clampedDist;
			if( clampedDist >= lightCands[d].startOffset + 16.0f &&
				( gameRenderWorld == NULL || gameRenderWorld->NumAreas() == 0 || gameRenderWorld->PointInArea( candPos ) >= 0 ) )
			{
				lightOrigin = candPos;
				lightBlastDir = -lightCands[d].dir;
				break;
			}
		}
	}

	idDict lightWallArgs;
	lightWallArgs.Set( "classname", "func_destruct" );
	lightWallArgs.Set( "name", "sj_destructTest_light" );
	lightWallArgs.SetVector( "origin", lightOrigin );
	lightWallArgs.Set( "size", "16 16 32" );
	lightWallArgs.Set( "piece_count", "24" );
	lightWallArgs.Set( "break_mode", "all" );
	lightWallArgs.Set( "health", "20" );
	lightWallArgs.Set( "min_damage", "10" );
	lightWallArgs.Set( "light_volume_u3", "512" );

	idEntity* lightEnt = NULL;
	if( !gameLocal.SpawnEntityDef( lightWallArgs, &lightEnt ) || lightEnt == NULL || !lightEnt->IsType( idFuncDestruct::Type ) )
	{
		trackEntity( lightEnt );
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (failed to spawn light-shard test wall)\n" );
		return;
	}
	trackEntity( lightEnt );
	idFuncDestruct* lightWall = static_cast<idFuncDestruct*>( lightEnt );
	lightWall->Damage( player, player, lightBlastDir, dmgDefName, scaleFor80Dmg, 0 );

	int piecesAfterLight = 0;
	for( int e = 0; e < MAX_GENTITIES; ++e )
	{
		if( gameLocal.entities[e] != NULL && gameLocal.entities[e]->IsType( idDestructPiece::Type ) )
		{
			++piecesAfterLight;
		}
	}
	if( piecesAfterLight > piecesBeforeLight )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (light-shard pieces consumed entity slots: %d -> %d)\n", piecesBeforeLight, piecesAfterLight );
		return;
	}
	idPhysics_RigidBody* firstShardPhys = lightWall->GetDroppedShardPhysics( 0 );
	if( firstShardPhys == NULL || lightWall->FindShardIndex( firstShardPhys ) != 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (expected M4-B light shard 0 on lightWall)\n" );
		return;
	}

	// Verify static wall ApplyImpulse(player, 0, ...) does NOT alter lightShards[0] velocity
	const idVec3 shardVelBefore = firstShardPhys->GetLinearVelocity();
	lightWall->ApplyImpulse( player, 0, firstShardPhys->GetOrigin(), idVec3( 0.0f, 0.0f, 50000.0f ) );
	if( ( firstShardPhys->GetLinearVelocity() - shardVelBefore ).LengthSqr() > 1.0e-5f )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (ApplyImpulse id=0 collided with lightShards[0])\n" );
		return;
	}

	// Step past 2000ms (non-solid fade at ~2.4s) and past 5000ms (removed at ~5.44s) at realistic 16ms frame cadence
	stepTicks( 150, 16 );
	if( lightWall->GetDroppedShardPhysics( 0 ) == NULL || lightWall->GetDroppedShardPhysics( 0 )->GetContents() != 0 )
	{
		const idPhysics_RigidBody* sp = lightWall->GetDroppedShardPhysics( 0 );
		const int sc = sp ? sp->GetContents() : -999;
		const int tf = lightWall->GetThinkFlags();
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (light shard should be non-solid at 2.4s: shard=%p contents=%d thinkFlags=0x%x time=%d)\n",
			(const void*)sp, sc, tf, gameLocal.time );
		return;
	}
	stepTicks( 190, 16 );
	if( lightWall->GetDroppedShardPhysics( 0 ) != NULL )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (light shard should expire at 5s)\n" );
		return;
	}

	// Test 4: Dynamic breakable vessel (dynamic_vessel "1")
	SJ_ConsumeFluidApertureEvents( drained );
	idDict vesselArgs;
	vesselArgs.Set( "classname", "func_destruct" );
	vesselArgs.Set( "name", "sj_destructTest_vessel" );
	vesselArgs.SetVector( "origin", floorOrigin + idVec3( -140.0f, 0.0f, 48.0f ) );
	vesselArgs.Set( "dynamic_vessel", "1" );
	vesselArgs.Set( "size", "48 48 48" );
	vesselArgs.Set( "wall_thickness", "6" );
	vesselArgs.Set( "open_top", "0" );
	vesselArgs.Set( "piece_count", "12" );
	vesselArgs.Set( "break_mode", "all" );
	vesselArgs.Set( "health", "30" );
	vesselArgs.Set( "min_damage", "10" );
	vesselArgs.Set( "fluid_element", "2" );
	vesselArgs.Set( "sealed_volume_q", "120" );
	vesselArgs.Set( "nodrop", "1" );

	idEntity* vesselEnt = NULL;
	if( !gameLocal.SpawnEntityDef( vesselArgs, &vesselEnt ) || vesselEnt == NULL || !vesselEnt->IsType( idFuncDestruct::Type ) )
	{
		trackEntity( vesselEnt );
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (failed to spawn dynamic vessel)\n" );
		return;
	}
	trackEntity( vesselEnt );
	idFuncDestruct* vessel = static_cast<idFuncDestruct*>( vesselEnt );
	if( !vessel->IsDynamicVessel() || !vessel->GetPhysics()->IsType( idPhysics_RigidBody::Type ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (dynamic vessel missing rigid physics)\n" );
		return;
	}
	vessel->GetPhysics()->Activate();
	stepTicks( 2, 16 );

	vessel->Damage( player, player, idVec3( 0.0f, 0.0f, 1.0f ), dmgDefName, scaleFor80Dmg, 0 );
	uint64_t vLo = 0ull, vHi = 0ull;
	vessel->GetAttachedMask( vLo, vHi );
	if( ( vLo | vHi ) != 0ull )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (dynamic vessel did not fully shatter)\n" );
		return;
	}
	idList<sjFluidApertureEvent_t> vesselEvents;
	SJ_ConsumeFluidApertureEvents( vesselEvents );
	if( vesselEvents.Num() <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_destructTest: FAIL (dynamic vessel emitted 0 aperture unseal events)\n" );
		return;
	}

	// Test 4b: RadiusDamage-style unnormalized dir with distant inflictor=player hits piece near explosion, not near player
	{
		const idVec3 radOrigin = player->GetPhysics()->GetAbsBounds().GetCenter() + idVec3( 200.0f, 0.0f, 32.0f );
		idDict radArgs;
		radArgs.Set( "classname", "func_destruct" );
		radArgs.Set( "name", "sj_destructTest_radius" );
		radArgs.SetVector( "origin", radOrigin );
		radArgs.Set( "size", "128 16 64" );
		radArgs.Set( "break_mode", "supported" );
		radArgs.Set( "anchor_sides", "bottom" );
		radArgs.Set( "piece_count", "8" );
		radArgs.Set( "health", "20" );
		radArgs.Set( "min_damage", "10" );
		radArgs.Set( "light_volume_u3", "512" );

		idEntity* radEnt = NULL;
		if( !gameLocal.SpawnEntityDef( radArgs, &radEnt ) || radEnt == NULL || !radEnt->IsType( idFuncDestruct::Type ) )
		{
			trackEntity( radEnt );
			cleanupAll();
			gameLocal.Printf( "sj_destructTest: FAIL (failed to spawn radius damage wall)\n" );
			return;
		}
		trackEntity( radEnt );
		idFuncDestruct* radWall = static_cast<idFuncDestruct*>( radEnt );
		const destructObject_t* radObj = radWall->GetDestructObject();
		const idVec3 playerCenter = player->GetPhysics()->GetAbsBounds().GetCenter();
		int nearPiece = -1;
		int farPiece = -1;
		float nearDistSq = FLT_MAX;
		float farDistSq = -1.0f;
		for( int p = 0; p < radWall->GetPieceCount(); ++p )
		{
			const idVec3 pCom = radOrigin + radObj->pieces[p].comLocal;
			const float dSq = ( pCom - playerCenter ).LengthSqr();
			if( dSq < nearDistSq ) { nearDistSq = dSq; nearPiece = p; }
			if( dSq > farDistSq ) { farDistSq = dSq; farPiece = p; }
		}
		const idVec3 explosionOrigin = radOrigin + radObj->pieces[farPiece].comLocal + idVec3( 0.0f, 12.0f, 0.0f );
		const idVec3 unnormDir = radWall->GetPhysics()->GetAbsBounds().GetCenter() - explosionOrigin;
		radWall->Damage( player, player, unnormDir, dmgDefName, scaleFor80Dmg, INVALID_JOINT );

		uint64_t rLo = 0ull, rHi = 0ull;
		radWall->GetAttachedMask( rLo, rHi );
		const bool farAttached = ( ( farPiece < 64 ? rLo : rHi ) & ( 1ull << ( farPiece & 63 ) ) ) != 0ull;
		const bool nearAttached = ( ( nearPiece < 64 ? rLo : rHi ) & ( 1ull << ( nearPiece & 63 ) ) ) != 0ull;
		if( nearPiece == farPiece || farAttached || !nearAttached )
		{
			cleanupAll();
			gameLocal.Printf( "sj_destructTest: FAIL (RadiusDamage unnormalized dir hit wrong piece: near=%d(%d) far=%d(%d))\n",
				nearPiece, nearAttached ? 1 : 0, farPiece, farAttached ? 1 : 0 );
			return;
		}
	}

	// Test 4c: sj_colliderTest-style ray parity on an open_top hollow dynamic_vessel
	{
		const idVec3 openOrigin = floorOrigin + idVec3( -220.0f, 0.0f, 48.0f );
		idDict openArgs;
		openArgs.Set( "classname", "func_destruct" );
		openArgs.Set( "name", "sj_destructTest_openVessel" );
		openArgs.SetVector( "origin", openOrigin );
		openArgs.Set( "dynamic_vessel", "1" );
		openArgs.Set( "size", "48 48 48" );
		openArgs.Set( "wall_thickness", "6" );
		openArgs.Set( "open_top", "1" );
		openArgs.Set( "piece_count", "12" );
		openArgs.Set( "break_mode", "all" );
		openArgs.Set( "health", "40" );
		openArgs.Set( "min_damage", "10" );
		openArgs.Set( "nodrop", "1" );

		idEntity* openEnt = NULL;
		if( !gameLocal.SpawnEntityDef( openArgs, &openEnt ) || openEnt == NULL || !openEnt->IsType( idFuncDestruct::Type ) )
		{
			trackEntity( openEnt );
			cleanupAll();
			gameLocal.Printf( "sj_destructTest: FAIL (failed to spawn open_top dynamic vessel)\n" );
			return;
		}
		trackEntity( openEnt );
		idFuncDestruct* openVessel = static_cast<idFuncDestruct*>( openEnt );
		stepTicks( 2, 16 );
		if( SJ_RigidBackendActive() )
		{
			SJ_FlushClips();
		}

		trace_t downTr = {};
		const idVec3 downStart = openOrigin + idVec3( 0.0f, 0.0f, 40.0f );
		const idVec3 downEnd = openOrigin + idVec3( 0.0f, 0.0f, -40.0f );
		if( !openVessel->TraceAttachedPieces( downTr, downStart, downEnd, CONTENTS_SOLID ) || downTr.c.point.z > openOrigin.z - 12.0f )
		{
			cleanupAll();
			gameLocal.Printf( "sj_destructTest: FAIL (open_top downward trace did not pass into hollow interior: frac=%.3f z=%.2f)\n",
				downTr.fraction, downTr.c.point.z );
			return;
		}

		uint64 vesselSerial = 0;
		if( SJ_RigidBackendActive() && SJ_LookupEntitySerial( openVessel, vesselSerial ) )
		{
			const idPhysics* vPhys = openVessel->GetPhysics();
			const idBounds& vb = vPhys->GetBounds();
			const idVec3 orig = vPhys->GetOrigin();
			const idMat3 ax = vPhys->GetAxis();
			const idVec3 center = vb.GetCenter();
			const idVec3 extent = vb[1] - center;
			const sjColliderQuery_t query = { unsigned( CONTENTS_SOLID ), 0, 0, 0, vesselSerial };

			for( int k = 0; k < 6; ++k )
			{
				const int axis = k % 3;
				idVec3 pt = center;
				pt[( axis + 1 ) % 3] += 0.03125f * extent[( axis + 1 ) % 3];
				pt[( axis + 2 ) % 3] += 0.046875f * extent[( axis + 2 ) % 3];
				pt = orig + pt * ax;
				const idVec3 delta = ax[axis] * ( extent[axis] + 8.0f ) * ( k < 3 ? 1.0f : -1.0f );
				const idVec3 rStart = pt + delta;
				const idVec3 rEnd = pt - delta;

				trace_t nativeTr = {};
				const bool nativeHit = openVessel->TraceAttachedPieces( nativeTr, rStart, rEnd, CONTENTS_SOLID );
				sjColliderHit_t sjHit = {};
				const bool sjFound = SJ_ColliderRay( rStart.ToFloatPtr(), rEnd.ToFloatPtr(), query, sjHit );
				const idVec3 sjNorm( sjHit.hit.normal[0], sjHit.hit.normal[1], sjHit.hit.normal[2] );
				const idVec3 sjPt( sjHit.hit.point[0], sjHit.hit.point[1], sjHit.hit.point[2] );

				if( nativeHit != sjFound ||
					( nativeHit && ( sjNorm * nativeTr.c.normal < 0.999f || idMath::Fabs( sjPt * nativeTr.c.normal - nativeTr.c.dist ) > 0.125f ) ) )
				{
					cleanupAll();
					gameLocal.Printf( "sj_destructTest: FAIL (open_top ray %d parity mismatch: native=%d sj=%d)\n", k, nativeHit ? 1 : 0, sjFound ? 1 : 0 );
					return;
				}
			}
		}
	}

	// 5. Clean teardown with 0 leaks
	const int wallPieceCount = wall->GetPieceCount();
	cleanupAll();
	if( SJ_GetPendingFluidApertureEventCount() != 0 )
	{
		gameLocal.Printf( "sj_destructTest: FAIL (aperture event queue not empty after cleanup)\n" );
		return;
	}

	gameLocal.Printf( "sj_destructTest: PASS (sj=%d wall_pieces=%d wall_events=%d heavy_chunks=%d vessel_events=%d)\n",
		SJ_RigidBackendActive() ? 1 : 0, wallPieceCount, wallEvents.Num(), heavyChunkCount, vesselEvents.Num() );
}

/*
==================
ArgCompletion_SJFluidSpawn
==================
*/
void ArgCompletion_SJFluidSpawn( const idCmdArgs& args, void( *callback )( const char* s ) )
{
	if( callback == NULL )
	{
		return;
	}
	const char* cmd = ( args.Argc() > 0 && args.Argv( 0 )[0] != '\0' ) ? args.Argv( 0 ) : "spawnFluid";
	static const char* kElems[SJ_NUM_LIQUID_ELEMS] = { "water", "slime", "blood", "oil", "lava" };
	for( int i = 0; i < SJ_NUM_LIQUID_ELEMS; ++i )
	{
		callback( va( "%s %s", cmd, kElems[i] ) );
	}
}

/*
==================
Cmd_SJFluidSpawn_f
==================
*/
void Cmd_SJFluidSpawn_f( const idCmdArgs& args )
{
	auto printUsage = []()
	{
		gameLocal.Printf( "Usage: spawnFluid [water|slime|blood|oil|lava] [gallons=25] [aim|here|stream|<x y z>] [speed=340]\n" );
		gameLocal.Printf( "  Aliases : fluid_spawn, sj_fluidSpawn (slime also accepts 'acid')\n" );
		gameLocal.Printf( "  Volume  : US gallons (default 25, clamped 0.1..5000), or suffix 'q'/'Q' (exact Q) or 'u3' (cubic Doom units)\n" );
		gameLocal.Printf( "  Modes   : aim (default), here/feet/self, stream/pour/hose [speed=340], or explicit <x> <y> <z>\n" );
		gameLocal.Printf( "  Examples:\n" );
		gameLocal.Printf( "    spawnFluid lava 30\n" );
		gameLocal.Printf( "    spawnFluid water 40 stream\n" );
		gameLocal.Printf( "    spawnFluid slime 20 here\n" );
		gameLocal.Printf( "    spawnFluid oil 25 -256 128 48\n" );
	};

	if( args.Argc() >= 2 )
	{
		const char* a1 = args.Argv( 1 );
		if( idStr::Icmp( a1, "help" ) == 0 || idStr::Icmp( a1, "-h" ) == 0 || idStr::Icmp( a1, "--help" ) == 0 || idStr::Icmp( a1, "?" ) == 0 )
		{
			printUsage();
			return;
		}
	}

	if( gameLocal.GameState() != GAMESTATE_ACTIVE )
	{
		gameLocal.Printf( "spawnFluid: no active map loaded.\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	auto isModeKeyword = []( const char* s ) -> bool
	{
		if( s == NULL || s[0] == '\0' )
		{
			return false;
		}
		return idStr::Icmp( s, "aim" ) == 0 ||
			   idStr::Icmp( s, "here" ) == 0 ||
			   idStr::Icmp( s, "feet" ) == 0 ||
			   idStr::Icmp( s, "self" ) == 0 ||
			   idStr::Icmp( s, "stream" ) == 0 ||
			   idStr::Icmp( s, "pour" ) == 0 ||
			   idStr::Icmp( s, "hose" ) == 0;
	};

	auto parsePlainFloat = []( const char* s, float& outVal ) -> bool
	{
		if( s == NULL || s[0] == '\0' )
		{
			return false;
		}
		char* end = NULL;
		const double v = std::strtod( s, &end );
		if( end == s || end == NULL || *end != '\0' || !std::isfinite( v ) )
		{
			return false;
		}
		outVal = static_cast<float>( v );
		return true;
	};

	constexpr double kMinGallons = 0.1;
	constexpr double kMaxGallons = 5000.0;
	constexpr int64_t kMaxQ = int64_t( kMaxGallons * double( SJ_FLUID_Q_PER_GALLON ) + 0.5 );

	auto parseVolumeToken = [&]( const char* s, int64_t& outQ ) -> bool
	{
		if( s == NULL || s[0] == '\0' )
		{
			return false;
		}
		char* end = NULL;
		const double v = std::strtod( s, &end );
		if( end == s || end == NULL || !std::isfinite( v ) || v <= 0.0 )
		{
			return false;
		}
		if( *end == '\0' || idStr::Icmp( end, "gal" ) == 0 || idStr::Icmp( end, "g" ) == 0 )
		{
			const double clampedGal = Max( kMinGallons, Min( kMaxGallons, v ) );
			outQ = Max<int64_t>( 1, int64_t( clampedGal * double( SJ_FLUID_Q_PER_GALLON ) + 0.5 ) );
			return true;
		}
		if( idStr::Icmp( end, "q" ) == 0 )
		{
			char* intEnd = NULL;
			const long long iv = std::strtoll( s, &intEnd, 10 );
			if( intEnd == end && iv > 0 )
			{
				outQ = Min<int64_t>( kMaxQ, int64_t( iv ) );
			}
			else
			{
				const double clampedQ = Max( 1.0, Min( double( kMaxQ ), v ) );
				outQ = Max<int64_t>( 1, int64_t( clampedQ + 0.5 ) );
			}
			return true;
		}
		if( idStr::Icmp( end, "u3" ) == 0 )
		{
			const double qVal = Max( 1.0, Min( double( kMaxQ ), v * double( SJ_FLUID_Q_PER_U3 ) ) );
			outQ = Max<int64_t>( 1, int64_t( qVal + 0.5 ) );
			return true;
		}
		return false;
	};

	sjFluidElement_t elem = SJ_ELEM_WATER;
	int64_t totalQ = int64_t( 25.0 * double( SJ_FLUID_Q_PER_GALLON ) + 0.5 );
	enum spawnMode_t
	{
		SPAWN_MODE_AIM = 0,
		SPAWN_MODE_HERE,
		SPAWN_MODE_STREAM,
		SPAWN_MODE_COORDS
	};
	spawnMode_t mode = SPAWN_MODE_AIM;
	float streamSpeed = 340.0f;
	idVec3 explicitPos = vec3_origin;

	const int argc = args.Argc();
	int argIdx = 1;

	// Optional element name (case-insensitive: water, slime/acid, blood, oil, lava)
	if( argIdx < argc )
	{
		const char* tok = args.Argv( argIdx );
		const sjFluidElement_t parsedElem = SJ_FluidFindElementByName( tok );
		if( parsedElem != SJ_ELEM_NONE )
		{
			elem = parsedElem;
			++argIdx;
		}
		else
		{
			int64_t dummyQ = 0;
			float dummyF = 0.0f;
			if( !isModeKeyword( tok ) && !parseVolumeToken( tok, dummyQ ) && !parsePlainFloat( tok, dummyF ) )
			{
				gameLocal.Printf( "spawnFluid: unknown element '%s'. Valid: water, slime (acid), blood, oil, lava.\n", tok );
				return;
			}
		}
	}

	// Optional volume token (skipped if next token is a mode keyword, or if exactly 3 plain floats remain as <x y z>)
	if( argIdx < argc && !isModeKeyword( args.Argv( argIdx ) ) )
	{
		bool isBareCoords = false;
		if( argc - argIdx == 3 )
		{
			float cx = 0.0f, cy = 0.0f, cz = 0.0f;
			if( parsePlainFloat( args.Argv( argIdx ), cx ) &&
				parsePlainFloat( args.Argv( argIdx + 1 ), cy ) &&
				parsePlainFloat( args.Argv( argIdx + 2 ), cz ) )
			{
				isBareCoords = true;
			}
		}
		if( !isBareCoords )
		{
			int64_t parsedQ = 0;
			if( parseVolumeToken( args.Argv( argIdx ), parsedQ ) )
			{
				totalQ = parsedQ;
				++argIdx;
			}
		}
	}

	// Optional placement mode
	if( argIdx < argc )
	{
		const char* tok = args.Argv( argIdx );
		if( idStr::Icmp( tok, "aim" ) == 0 )
		{
			mode = SPAWN_MODE_AIM;
			++argIdx;
		}
		else if( idStr::Icmp( tok, "here" ) == 0 || idStr::Icmp( tok, "feet" ) == 0 || idStr::Icmp( tok, "self" ) == 0 )
		{
			mode = SPAWN_MODE_HERE;
			++argIdx;
		}
		else if( idStr::Icmp( tok, "stream" ) == 0 || idStr::Icmp( tok, "pour" ) == 0 || idStr::Icmp( tok, "hose" ) == 0 )
		{
			mode = SPAWN_MODE_STREAM;
			++argIdx;
			if( argIdx < argc )
			{
				float parsedSpeed = 0.0f;
				if( !parsePlainFloat( args.Argv( argIdx ), parsedSpeed ) || parsedSpeed <= 0.0f )
				{
					gameLocal.Printf( "spawnFluid: invalid stream speed '%s'.\n", args.Argv( argIdx ) );
					return;
				}
				streamSpeed = idMath::ClampFloat( 32.0f, 2000.0f, parsedSpeed );
				++argIdx;
			}
		}
		else if( argc - argIdx >= 3 )
		{
			float x = 0.0f, y = 0.0f, z = 0.0f;
			if( parsePlainFloat( args.Argv( argIdx ), x ) &&
				parsePlainFloat( args.Argv( argIdx + 1 ), y ) &&
				parsePlainFloat( args.Argv( argIdx + 2 ), z ) )
			{
				mode = SPAWN_MODE_COORDS;
				explicitPos.Set( x, y, z );
				argIdx += 3;
			}
			else
			{
				gameLocal.Printf( "spawnFluid: unrecognized argument '%s'. Run 'spawnFluid help' for usage.\n", tok );
				return;
			}
		}
		else
		{
			gameLocal.Printf( "spawnFluid: unrecognized argument '%s'. Run 'spawnFluid help' for usage.\n", tok );
			return;
		}
	}

	idPlayer* player = gameLocal.GetLocalPlayer();
	idVec3 pos = explicitPos;
	const char* modeStr = "aim";
	int64_t injectedQ = 0;

	if( mode == SPAWN_MODE_STREAM )
	{
		if( player == NULL )
		{
			gameLocal.Printf( "spawnFluid: stream mode requires a local player (use explicit '<x> <y> <z>' without a player).\n" );
			return;
		}
		const idVec3 eyePos = player->GetEyePosition();
		idVec3 forward, right, up;
		player->viewAngles.ToVectors( &forward, &right, &up );
		pos = eyePos + forward * 20.0f - up * 6.0f;
		trace_t muzzleTr;
		gameLocal.clip.TracePoint( muzzleTr, eyePos, pos, MASK_SOLID, player );
		if( muzzleTr.fraction < 1.0f )
		{
			pos = muzzleTr.endpos + muzzleTr.c.normal * 4.0f;
		}
		const idVec3 streamVel = forward * streamSpeed + up * ( streamSpeed * 0.10f );
		injectedQ = SJ_FluidSpawnStream( pos, streamVel, elem, totalQ );
		modeStr = "stream";
	}
	else
	{
		if( mode == SPAWN_MODE_AIM )
		{
			if( player == NULL )
			{
				gameLocal.Printf( "spawnFluid: aim mode requires a local player (use explicit '<x> <y> <z>' without a player).\n" );
				return;
			}
			const idVec3 eyePos = player->GetEyePosition();
			const idVec3 forward = player->viewAngles.ToForward();
			const idVec3 endPos = eyePos + forward * 2048.0f;
			trace_t tr;
			gameLocal.clip.TracePoint( tr, eyePos, endPos, MASK_SOLID, player );
			if( tr.fraction >= 1.0f )
			{
				pos = eyePos + forward * 256.0f;
			}
			else
			{
				pos = tr.endpos + tr.c.normal * 10.0f;
				if( tr.c.normal.z > 0.5f )
				{
					pos.z += 6.0f;
				}
			}
			modeStr = "aim";
		}
		else if( mode == SPAWN_MODE_HERE )
		{
			if( player == NULL || player->GetPhysics() == NULL )
			{
				gameLocal.Printf( "spawnFluid: here mode requires a local player (use explicit '<x> <y> <z>' without a player).\n" );
				return;
			}
			pos = player->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, 18.0f );
			modeStr = "here";
		}
		else
		{
			modeStr = "coords";
		}

		// Smart multi-cell distribution so large spawns form a compact local pool without leaking through solid walls/doors
		const double requestedGal = double( totalQ ) / double( SJ_FLUID_Q_PER_GALLON );
		const int64_t perCellCapQ = ( requestedGal > 35.0 )
			? Max( int64_t( 24 ) * SJ_FLUID_Q_PER_CELL_UNIT, ( totalQ + 8 ) / 9 )
			: totalQ;

		int64_t remainingQ = totalQ;
		const int64_t firstWantQ = Min( remainingQ, perCellCapQ );
		const int64_t firstGotQ = SJ_FluidInjectVolume( pos, elem, firstWantQ );
		injectedQ += firstGotQ;
		remainingQ -= firstGotQ;

		if( remainingQ > 0 )
		{
			struct spiralCell_t
			{
				int dx;
				int dy;
				int distSq;
			};
			idList<spiralCell_t> spiral;
			spiral.SetGranularity( 128 );
			for( int dy = -5; dy <= 5; ++dy )
			{
				for( int dx = -5; dx <= 5; ++dx )
				{
					if( dx == 0 && dy == 0 )
					{
						continue;
					}
					const int d2 = dx * dx + dy * dy;
					if( d2 <= 25 )
					{
						spiral.Append( { dx, dy, d2 } );
					}
				}
			}
			std::sort( spiral.Ptr(), spiral.Ptr() + spiral.Num(), []( const spiralCell_t& a, const spiralCell_t& b )
			{
				if( a.distSq != b.distSq )
				{
					return a.distSq < b.distSq;
				}
				const int manA = idMath::Abs( a.dx ) + idMath::Abs( a.dy );
				const int manB = idMath::Abs( b.dx ) + idMath::Abs( b.dy );
				if( manA != manB )
				{
					return manA < manB;
				}
				if( a.dy != b.dy )
				{
					return a.dy < b.dy;
				}
				return a.dx < b.dx;
			} );

			idList<idVec3> openCandidates;
			openCandidates.SetGranularity( 128 );
			for( int i = 0; i < spiral.Num() && remainingQ > 0; ++i )
			{
				const idVec3 candPos(
					pos.x + float( spiral[i].dx ) * SJ_FLUID_CELL_SIZE,
					pos.y + float( spiral[i].dy ) * SJ_FLUID_CELL_SIZE,
					pos.z );
				trace_t losTr;
				gameLocal.clip.TracePoint( losTr, pos, candPos, MASK_SOLID, player );
				if( losTr.fraction < 1.0f )
				{
					continue;
				}
				openCandidates.Append( candPos );
				const int64_t wantQ = Min( remainingQ, perCellCapQ );
				const int64_t gotQ = SJ_FluidInjectVolume( candPos, elem, wantQ );
				injectedQ += gotQ;
				remainingQ -= gotQ;
			}

			// Second uncapped pass over verified unobstructed cells if compact headroom remains
			if( remainingQ > 0 && perCellCapQ < totalQ )
			{
				const int64_t extraCenter = SJ_FluidInjectVolume( pos, elem, remainingQ );
				injectedQ += extraCenter;
				remainingQ -= extraCenter;
				for( int i = 0; i < openCandidates.Num() && remainingQ > 0; ++i )
				{
					const int64_t extraGot = SJ_FluidInjectVolume( openCandidates[i], elem, remainingQ );
					injectedQ += extraGot;
					remainingQ -= extraGot;
				}
			}
		}
	}

	const double actualGal = double( injectedQ ) / double( SJ_FLUID_Q_PER_GALLON );
	const char* elemName = SJ_FluidGetElementSpec( elem ).name;
	gameLocal.Printf( "spawnFluid: spawned %.2f gal (%lld Q) of %s at (%.1f, %.1f, %.1f) [%s]\n",
		actualGal, ( long long )injectedQ, elemName, pos.x, pos.y, pos.z, modeStr );
}

/*
==================
Cmd_SJFluidTest_f
==================
*/
void Cmd_SJFluidTest_f( const idCmdArgs& args )
{
	(void)args;
	idStr gateReport;
	const bool gatesOk = SJ_FluidRunGateTests( gateReport );
	if( gateReport.Length() > 0 )
	{
		int lineStart = 0;
		while( lineStart < gateReport.Length() )
		{
			int nl = gateReport.Find( '\n', lineStart );
			if( nl < 0 )
			{
				nl = gateReport.Length();
			}
			idStr line = gateReport.Mid( lineStart, nl - lineStart );
			gameLocal.Printf( "%s\n", line.c_str() );
			lineStart = nl + 1;
		}
	}
	if( !gatesOk )
	{
		gameLocal.Printf( "sj_fluidTest: FAIL (FS1-FS15 gate tests failed)\n" );
		return;
	}

	if( gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.GetLocalPlayer() == NULL )
	{
		gameLocal.Printf( "sj_fluidTest: PASS (FS1-FS15 gates passed; load a map for live integration test)\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) || common->IsClient() )
	{
		return;
	}

	idPlayer* player = gameLocal.GetLocalPlayer();
	SJ_RegisterDestructEntityDefs();
	SJ_FluidRegisterImplicitEntityDefs();

	const char* dmgDefName = "damage_generic";
	const idDict* dmgDict = gameLocal.FindEntityDefDict( dmgDefName, false );
	if( dmgDict == NULL )
	{
		gameLocal.Printf( "sj_fluidTest: FAIL (damageDef '%s' not found)\n", dmgDefName );
		return;
	}
	const float baseDamage = Max( 1.0f, dmgDict->GetFloat( "damage", "20" ) );
	const float scaleFor80Dmg = 80.0f / baseDamage;

	// Pick a clear floor location near the player.
	const idVec3 eyePos = player->GetEyePosition();
	idVec3 fwd, right, upVec;
	player->viewAngles.ToVectors( &fwd, &right, &upVec );
	idVec3 fwd2D( fwd.x, fwd.y, 0.0f );
	if( fwd2D.Normalize() < 1.0e-4f )
	{
		fwd2D.Set( 1.0f, 0.0f, 0.0f );
	}
	idVec3 floorOrigin = player->GetPhysics()->GetOrigin();
	const idVec3 offsets[] =
	{
		fwd2D * 140.0f,
		fwd2D * 96.0f,
		right * 96.0f,
		-right * 96.0f,
		-fwd2D * 96.0f
	};
	for( int o = 0; o < 5; ++o )
	{
		const idVec3 probe = player->GetPhysics()->GetOrigin() + offsets[o] + idVec3( 0.0f, 0.0f, 32.0f );
		trace_t tr;
		gameLocal.clip.TracePoint( tr, eyePos, probe, MASK_SOLID, player );
		if( tr.fraction >= 0.99f && ( gameRenderWorld == NULL || gameRenderWorld->PointInArea( probe ) >= 0 ) )
		{
			trace_t downTr;
			gameLocal.clip.TracePoint( downTr, probe, probe + idVec3( 0.0f, 0.0f, -256.0f ), MASK_SOLID, player );
			if( downTr.fraction < 1.0f )
			{
				floorOrigin = downTr.endpos;
				break;
			}
		}
	}

	idList<idEntityPtr<idEntity>> spawned;
	auto trackEntity = [&]( idEntity* e )
	{
		if( e != NULL )
		{
			idEntityPtr<idEntity> ptr;
			ptr = e;
			spawned.Append( ptr );
		}
	};

	idList<sjFluidApertureEvent_t> drained;
	SJ_ConsumeFluidApertureEvents( drained );

	const timeState_t savedFast = gameLocal.fast;
	const timeState_t savedSlow = gameLocal.slow;
	const int savedGroup = gameLocal.selectedGroup;
	const int savedFrameNum = gameLocal.framenum;

	// Surround floorOrigin with 4 closed FluidAperture basin walls (96x96u) so shattered slime pools >= 24u deep around the crate.
	uint32_t basinWalls[4] = { 0u, 0u, 0u, 0u };
	basinWalls[0] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 100, floorOrigin + idVec3( 48.0f, 0.0f, 48.0f ), mat3_identity, idBounds( idVec3( -2.0f, -50.0f, -56.0f ), idVec3( 2.0f, 50.0f, 56.0f ) ) );
	basinWalls[1] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 101, floorOrigin + idVec3( -48.0f, 0.0f, 48.0f ), mat3_identity, idBounds( idVec3( -2.0f, -50.0f, -56.0f ), idVec3( 2.0f, 50.0f, 56.0f ) ) );
	basinWalls[2] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 102, floorOrigin + idVec3( 0.0f, 48.0f, 48.0f ), mat3_identity, idBounds( idVec3( -50.0f, -2.0f, -56.0f ), idVec3( 50.0f, 2.0f, 56.0f ) ) );
	basinWalls[3] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 103, floorOrigin + idVec3( 0.0f, -48.0f, 48.0f ), mat3_identity, idBounds( idVec3( -50.0f, -2.0f, -56.0f ), idVec3( 50.0f, 2.0f, 56.0f ) ) );

	auto cleanupAll = [&]()
	{
		for( int w = 0; w < 4; ++w )
		{
			if( basinWalls[w] != 0u )
			{
				SJ_UnregisterFluidAperture( basinWalls[w] );
				basinWalls[w] = 0u;
			}
		}
		for( int e = 0; e < MAX_GENTITIES; ++e )
		{
			idEntity* ent = gameLocal.entities[e];
			if( ent != NULL && ent->IsType( idDestructPiece::Type ) )
			{
				ent->PostEventMS( &EV_Remove, 0 );
			}
		}
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		SJ_ConsumeFluidApertureEvents( drained );
		SJ_FluidClearVisuals();
		SJ_FluidShutdownMap();
		SJ_FluidInitMap( player->GetPhysics()->GetOrigin() );
		gameLocal.fast = savedFast;
		gameLocal.slow = savedSlow;
		gameLocal.SelectTimeGroup( savedGroup );
		gameLocal.framenum = savedFrameNum;
		for( int i = 0; i < gameLocal.NumAAS(); ++i )
		{
			idAAS* a = gameLocal.GetAAS( i );
			if( a != NULL )
			{
				a->ServiceFluidAreaVetoes( gameLocal.time, true );
			}
		}
		gameLocal.DrainDynamicObstacleQueue();
		if( SJ_RigidBackendActive() )
		{
			SJ_FlushClips();
		}
	};

	auto stepTicks = [&]( int numTicks, int dtMs )
	{
		for( int t = 0; t < numTicks; ++t )
		{
			gameLocal.fast.previousTime = gameLocal.fast.time;
			gameLocal.fast.time += dtMs;
			gameLocal.slow.previousTime = gameLocal.slow.time;
			gameLocal.slow.time += dtMs;
			gameLocal.SelectTimeGroup( 0 );
			gameLocal.framenum++;
			if( SJ_RigidBackendActive() )
			{
				SJ_BeginRigidTick( 1.0f );
				SJ_RunRigidTick();
			}
			SJ_FluidStepTick( dtMs, floorOrigin );
			for( int i = 0; i < gameLocal.NumAAS(); ++i )
			{
				idAAS* a = gameLocal.GetAAS( i );
				if( a != NULL )
				{
					a->ServiceFluidAreaVetoes( gameLocal.time );
				}
			}
			for( int i = 0; i < spawned.Num(); ++i )
			{
				idEntity* ent = spawned[i].GetEntity();
				if( ent != NULL && ( ent->GetThinkFlags() & TH_THINK ) != 0 )
				{
					ent->Think();
				}
			}
			for( int e = 0; e < MAX_GENTITIES; ++e )
			{
				idEntity* ent = gameLocal.entities[e];
				if( ent != NULL && ent->IsType( idDestructPiece::Type ) && ( ent->GetThinkFlags() & TH_THINK ) != 0 )
				{
					ent->Think();
				}
			}
			idEvent::ServiceEvents();
		}
	};

	// Spawn a breakable containment tank holding sealed slime.
	const idVec3 tankOrigin = floorOrigin + idVec3( 0.0f, 0.0f, 24.0f );
	idDict tankArgs;
	tankArgs.Set( "classname", "func_destruct" );
	tankArgs.Set( "name", "sj_fluidTest_tank" );
	tankArgs.SetVector( "origin", tankOrigin );
	tankArgs.Set( "size", "48 48 48" );
	tankArgs.Set( "break_mode", "all" );
	tankArgs.Set( "piece_count", "8" );
	tankArgs.Set( "health", "30" );
	tankArgs.Set( "min_damage", "10" );
	tankArgs.Set( "mass_kg", "15" );
	tankArgs.Set( "fluid_element", va( "%d", ( int )SJ_ELEM_SLIME ) );
	tankArgs.Set( "sealed_volume_q", "33554432" );
	tankArgs.Set( "fluid_seal", "1" );
	tankArgs.Set( "nodrop", "1" );

	idEntity* tankEnt = NULL;
	if( !gameLocal.SpawnEntityDef( tankArgs, &tankEnt ) || tankEnt == NULL || !tankEnt->IsType( idFuncDestruct::Type ) )
	{
		trackEntity( tankEnt );
		cleanupAll();
		gameLocal.Printf( "sj_fluidTest: FAIL (failed to spawn slime containment tank)\n" );
		return;
	}
	trackEntity( tankEnt );
	idFuncDestruct* tank = static_cast<idFuncDestruct*>( tankEnt );

	// Spawn a Jolt rigid crate adjacent to the tank.
	const char* crateClass = "moveable_base";
	if( gameLocal.FindEntityDefDict( "moveable_box_large", false ) != NULL ) crateClass = "moveable_box_large";
	else if( gameLocal.FindEntityDefDict( "moveable_barrel1", false ) != NULL ) crateClass = "moveable_barrel1";

	idDict crateArgs;
	crateArgs.Set( "classname", crateClass );
	if( idStr::Icmp( crateClass, "moveable_base" ) == 0 )
	{
		crateArgs.Set( "model", "models/mapobjects/crates/crate01.lwo" );
	}
	crateArgs.Set( "mass", "20" );
	crateArgs.Set( "nodrop", "1" );
	crateArgs.SetVector( "origin", floorOrigin + idVec3( 28.0f, 0.0f, 14.0f ) );

	idEntity* crateEnt = NULL;
	if( gameLocal.SpawnEntityDef( crateArgs, &crateEnt ) && crateEnt != NULL )
	{
		trackEntity( crateEnt );
		idBounds crateBox( idVec3( -12.0f, -12.0f, -12.0f ), idVec3( 12.0f, 12.0f, 12.0f ) );
		idPhysics* cp = crateEnt->GetPhysics();
		if( cp != NULL )
		{
			cp->SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( crateBox ) ), 0.5f );
			cp->SetMass( 20.0f );
			cp->SetContents( CONTENTS_SOLID );
			cp->PutToRest();
		}
	}

	stepTicks( 3, 16 );
	const float crateStartZ = ( crateEnt != NULL && crateEnt->GetPhysics() != NULL ) ? crateEnt->GetPhysics()->GetOrigin().z : 0.0f;

	// Shatter the tank and verify same-tick aperture -> 16u slime volume, Contents(), buoyancy & AAS veto.
	tank->Damage( player, player, idVec3( 0.0f, 0.0f, 1.0f ), dmgDefName, scaleFor80Dmg, 0 );

	bool sawContents = false;
	float maxCrateZ = crateStartZ;
	float maxCrateVelZ = 0.0f;
	for( int t = 0; t < 24; ++t )
	{
		stepTicks( 1, 16 );
		const int c = gameLocal.clip.Contents( floorOrigin + idVec3( 0.0f, 0.0f, 4.0f ), NULL, mat3_identity, CONTENTS_WATER | CONTENTS_SLIME, NULL );
		if( ( c & ( CONTENTS_WATER | CONTENTS_SLIME ) ) == ( CONTENTS_WATER | CONTENTS_SLIME ) )
		{
			sawContents = true;
		}
		if( crateEnt != NULL && crateEnt->GetPhysics() != NULL )
		{
			maxCrateZ = Max( maxCrateZ, crateEnt->GetPhysics()->GetOrigin().z );
			maxCrateVelZ = Max( maxCrateVelZ, crateEnt->GetPhysics()->GetLinearVelocity().z );
		}
	}

	const idBounds testBounds = idBounds( floorOrigin ).Expand( 128.0f );
	const int64_t slimeVol = SJ_FluidGetVolumeInBounds( testBounds, SJ_ELEM_SLIME );
	if( slimeVol <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_fluidTest: FAIL (slime volume in bounds was 0 after shattering tank)\n" );
		return;
	}
	if( !sawContents )
	{
		cleanupAll();
		gameLocal.Printf( "sj_fluidTest: FAIL (clip.Contents did not return CONTENTS_WATER|CONTENTS_SLIME)\n" );
		return;
	}
	const float crateLift = maxCrateZ - crateStartZ;
	if( SJ_RigidBackendActive() && crateEnt != NULL && ( crateLift <= 2.0f || crateLift >= 68.0f ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_fluidTest: FAIL (Jolt crate buoyant lift out of range: startZ=%.2f maxZ=%.2f lift=%.2f maxVz=%.2f)\n",
			crateStartZ, maxCrateZ, crateLift, maxCrateVelZ );
		return;
	}

	int vetoedAreas = 0;
	idAAS* aas0 = ( gameLocal.NumAAS() > 0 ) ? gameLocal.GetAAS( 0 ) : NULL;
	if( aas0 != NULL && aas0->GetSettings() != NULL )
	{
		aas0->ServiceFluidAreaVetoes( gameLocal.time, true );
		vetoedAreas = aas0->GetNumFluidVetoedAreas();
		const int areaNum = aas0->PointAreaNum( floorOrigin );
		if( areaNum > 0 )
		{
			aasPath_t testPath;
			aas0->WalkPathToGoal( testPath, areaNum, floorOrigin, areaNum, floorOrigin, TFL_WALK );
		}
	}

	cleanupAll();
	gameLocal.Printf( "sj_fluidTest: PASS (gates=OK slimeQ=%lld contents=OK crateLift=%.2f aasVetoed=%d)\n",
		static_cast<long long>( slimeVol ), crateLift, vetoedAreas );
}

/*
==================
Cmd_SJContainerTest_f
==================
*/
void Cmd_SJContainerTest_f( const idCmdArgs& args )
{
	(void)args;
	idStr gateReport;
	const bool gatesOk = SJ_ContainerRunGateTests( gateReport );
	if( gateReport.Length() > 0 )
	{
		gameLocal.Printf( "%s\n", gateReport.c_str() );
	}
	if( !gatesOk )
	{
		gameLocal.Printf( "sj_containerTest: FAIL (CG1-CG4 gate tests failed)\n" );
		return;
	}

	if( gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.GetLocalPlayer() == NULL )
	{
		gameLocal.Printf( "sj_containerTest: PASS (CG1-CG4 gates passed; load a map for live integration test)\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) || common->IsClient() )
	{
		return;
	}

	idPlayer* player = gameLocal.GetLocalPlayer();
	SJ_RegisterDestructEntityDefs();
	SJ_FluidRegisterImplicitEntityDefs();
	SJ_ContainerRegisterImplicitEntityDefs();

	const char* dmgDefName = "damage_generic";
	const idDict* dmgDict = gameLocal.FindEntityDefDict( dmgDefName, false );
	if( dmgDict == NULL )
	{
		gameLocal.Printf( "sj_containerTest: FAIL (damageDef '%s' not found)\n", dmgDefName );
		return;
	}
	const float baseDamage = Max( 1.0f, dmgDict->GetFloat( "damage", "20" ) );
	const float scaleFor200Dmg = 200.0f / baseDamage;

	// Pick a clear floor location near the player.
	const idVec3 eyePos = player->GetEyePosition();
	idVec3 fwd, right, upVec;
	player->viewAngles.ToVectors( &fwd, &right, &upVec );
	idVec3 fwd2D( fwd.x, fwd.y, 0.0f );
	if( fwd2D.Normalize() < 1.0e-4f )
	{
		fwd2D.Set( 1.0f, 0.0f, 0.0f );
	}
	idVec3 floorOrigin = player->GetPhysics()->GetOrigin();
	const idVec3 offsets[] =
	{
		fwd2D * 140.0f,
		fwd2D * 96.0f,
		right * 96.0f,
		-right * 96.0f,
		-fwd2D * 96.0f
	};
	for( int o = 0; o < 5; ++o )
	{
		const idVec3 probe = player->GetPhysics()->GetOrigin() + offsets[o] + idVec3( 0.0f, 0.0f, 32.0f );
		trace_t tr;
		gameLocal.clip.TracePoint( tr, eyePos, probe, MASK_SOLID, player );
		if( tr.fraction >= 0.99f && ( gameRenderWorld == NULL || gameRenderWorld->PointInArea( probe ) >= 0 ) )
		{
			trace_t downTr;
			gameLocal.clip.TracePoint( downTr, probe, probe + idVec3( 0.0f, 0.0f, -256.0f ), MASK_SOLID, player );
			if( downTr.fraction < 1.0f )
			{
				floorOrigin = downTr.endpos;
				break;
			}
		}
	}

	// Track pre-existing entities so transient shards/debris spawned during tests are cleanly removed too.
	bool preExisting[MAX_GENTITIES];
	idList<idEntityPtr<idFluidContainer>> preExistingContainers;
	for( int e = 0; e < MAX_GENTITIES; ++e )
	{
		preExisting[e] = ( gameLocal.entities[e] != NULL );
		if( gameLocal.entities[e] != NULL && gameLocal.entities[e]->IsType( idFluidContainer::Type ) )
		{
			idFluidContainer* existingCont = static_cast<idFluidContainer*>( gameLocal.entities[e] );
			if( !existingCont->IsShattered() )
			{
				idEntityPtr<idFluidContainer> cPtr;
				cPtr = existingCont;
				preExistingContainers.Append( cPtr );
			}
		}
	}

	idList<idEntityPtr<idEntity>> spawned;
	auto trackEntity = [&]( idEntity* e )
	{
		if( e != NULL )
		{
			idEntityPtr<idEntity> ptr;
			ptr = e;
			spawned.Append( ptr );
		}
	};

	const timeState_t savedFast = gameLocal.fast;
	const timeState_t savedSlow = gameLocal.slow;
	const int savedGroup = gameLocal.selectedGroup;
	const int savedFrameNum = gameLocal.framenum;

	// Start with a clean fluid grid & 4 closed FluidAperture basin walls (128x128u around floorOrigin).
	SJ_ContainerClearMap();
	SJ_FluidClearVisuals();
	SJ_FluidShutdownMap();
	SJ_FluidInitMap( floorOrigin );

	uint32_t basinWalls[4] = { 0u, 0u, 0u, 0u };
	basinWalls[0] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 200, floorOrigin + idVec3( 64.0f, 0.0f, 48.0f ), mat3_identity, idBounds( idVec3( -2.0f, -66.0f, -56.0f ), idVec3( 2.0f, 66.0f, 56.0f ) ) );
	basinWalls[1] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 201, floorOrigin + idVec3( -64.0f, 0.0f, 48.0f ), mat3_identity, idBounds( idVec3( -2.0f, -66.0f, -56.0f ), idVec3( 2.0f, 66.0f, 56.0f ) ) );
	basinWalls[2] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 202, floorOrigin + idVec3( 0.0f, 64.0f, 48.0f ), mat3_identity, idBounds( idVec3( -66.0f, -2.0f, -56.0f ), idVec3( 66.0f, 2.0f, 56.0f ) ) );
	basinWalls[3] = SJ_RegisterFluidAperture( ENTITYNUM_NONE, 0u, 203, floorOrigin + idVec3( 0.0f, -64.0f, 48.0f ), mat3_identity, idBounds( idVec3( -66.0f, -2.0f, -56.0f ), idVec3( 66.0f, 2.0f, 56.0f ) ) );

	auto cleanupAll = [&]()
	{
		for( int w = 0; w < 4; ++w )
		{
			if( basinWalls[w] != 0u )
			{
				SJ_UnregisterFluidAperture( basinWalls[w] );
				basinWalls[w] = 0u;
			}
		}
		for( int i = 0; i < spawned.Num(); ++i )
		{
			idEntity* e = spawned[i].GetEntity();
			if( e != NULL )
			{
				e->PostEventMS( &EV_Remove, 0 );
			}
		}
		for( int e = MAX_CLIENTS; e < ENTITYNUM_WORLD; ++e )
		{
			idEntity* ent = gameLocal.entities[e];
			if( ent != NULL && !preExisting[e] )
			{
				ent->PostEventMS( &EV_Remove, 0 );
			}
		}
		idEvent::ServiceEvents();
		SJ_ContainerClearMap();
		for( int i = 0; i < preExistingContainers.Num(); ++i )
		{
			idFluidContainer* existingCont = preExistingContainers[i].GetEntity();
			if( existingCont != NULL && !existingCont->IsShattered() )
			{
				SJ_ContainerRegisterLive( existingCont );
			}
		}
		SJ_FluidClearVisuals();
		SJ_FluidShutdownMap();
		SJ_FluidInitMap( player->GetPhysics()->GetOrigin() );
		gameLocal.fast = savedFast;
		gameLocal.slow = savedSlow;
		gameLocal.SelectTimeGroup( savedGroup );
		gameLocal.framenum = savedFrameNum;
		for( int i = 0; i < gameLocal.NumAAS(); ++i )
		{
			idAAS* a = gameLocal.GetAAS( i );
			if( a != NULL )
			{
				a->ServiceFluidAreaVetoes( gameLocal.time, true );
			}
		}
		gameLocal.DrainDynamicObstacleQueue();
		if( SJ_RigidBackendActive() )
		{
			SJ_FlushClips();
		}
	};

	auto stepTicks = [&]( int numTicks, int dtMs )
	{
		for( int t = 0; t < numTicks; ++t )
		{
			gameLocal.fast.previousTime = gameLocal.fast.time;
			gameLocal.fast.time += dtMs;
			gameLocal.slow.previousTime = gameLocal.slow.time;
			gameLocal.slow.time += dtMs;
			gameLocal.SelectTimeGroup( 0 );
			gameLocal.framenum++;
			if( SJ_RigidBackendActive() )
			{
				SJ_BeginRigidTick( 1.0f );
			}
			for( int i = 0; i < spawned.Num(); ++i )
			{
				idEntity* ent = spawned[i].GetEntity();
				if( ent != NULL && ( ent->GetThinkFlags() & TH_THINK ) != 0 )
				{
					ent->Think();
				}
			}
			if( SJ_RigidBackendActive() )
			{
				SJ_RunRigidTick();
			}
			SJ_ContainerStepSpillParcels( dtMs );
			SJ_FluidStepTick( dtMs, floorOrigin );
			idEvent::ServiceEvents();
		}
	};

	// 1. Live Jolt Hollow Container + Carry Weight + Tilt Spill -> World Grid Conservation
	idDict contArgs;
	contArgs.Set( "classname", "func_fluid_container" );
	contArgs.Set( "element", "water" );
	contArgs.Set( "capacity_gal", "4.0" );
	contArgs.Set( "initial_fill_pct", "0.75" );
	contArgs.Set( "empty_mass", "5.0" );
	contArgs.Set( "open_top", "1" );
	contArgs.Set( "hollow_compound", "1" );
	contArgs.Set( "nodrop", "1" );
	contArgs.SetVector( "origin", floorOrigin + idVec3( 0.0f, 0.0f, 24.0f ) );

	idEntity* contEnt = NULL;
	if( !gameLocal.SpawnEntityDef( contArgs, &contEnt ) || contEnt == NULL || !contEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( contEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn func_fluid_container)\n" );
		return;
	}
	trackEntity( contEnt );
	idFluidContainer* container = static_cast<idFluidContainer*>( contEnt );

	stepTicks( 1, 16 );
	if( !container->UsesHollowCompound() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (container UsesHollowCompound() == false)\n" );
		return;
	}
	idPhysics* contPhys = container->GetPhysics();
	if( SJ_RigidBackendActive() )
	{
		if( contPhys == NULL || !contPhys->IsType( idPhysics_RigidBody::Type ) ||
			!static_cast<idPhysics_RigidBody*>( contPhys )->UsesSunkJolt() )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (container not simulated in sunkJolt)\n" );
			return;
		}
		if( !SJ_CanLiftEntity( container, 100.0f, 1.0f ) )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (SJ_CanLiftEntity failed for 100lb carrier)\n" );
			return;
		}
	}
	const float dynMass = ( contPhys != NULL ) ? contPhys->GetMass() : 0.0f;
	if( dynMass <= 29.5f )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (dynamic mass %.2f <= 29.5 lb at 75%% fill)\n", dynMass );
		return;
	}

	// 1b. Ground Settling / Jolt Sleep Parity (passive slosh torque must not block sleep)
	container->SetOrigin( floorOrigin + idVec3( 0.0f, 0.0f, 1.0f ) );
	container->SetAxis( mat3_identity );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( vec3_zero );
		contPhys->SetAngularVelocity( vec3_zero );
		contPhys->Activate();
	}
	bool reachedSleep = false;
	for( int t = 0; t < 90; ++t )
	{
		stepTicks( 1, 16 );
		if( contPhys == NULL || contPhys->IsAtRest() )
		{
			reachedSleep = true;
			break;
		}
	}
	if( !reachedSleep )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (filled container did not reach IsAtRest() within 90 ticks)\n" );
		return;
	}

	// 1b-2. WorldStore ApplyRecordPose -> PutToRest() on nodrop=0 container before first Think() must clear dropToFloor (NB-4)
	{
		idDict nodrop0Args = contArgs;
		nodrop0Args.Set( "nodrop", "0" );
		nodrop0Args.SetVector( "origin", floorOrigin + idVec3( -36.0f, 36.0f, 18.0f ) );
		idEntity* wsEnt = NULL;
		if( !gameLocal.SpawnEntityDef( nodrop0Args, &wsEnt ) || wsEnt == NULL || !wsEnt->IsType( idFluidContainer::Type ) )
		{
			trackEntity( wsEnt );
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn nodrop=0 PutToRest container)\n" );
			return;
		}
		trackEntity( wsEnt );
		if( wsEnt->GetPhysics() != NULL )
		{
			wsEnt->GetPhysics()->PutToRest();
		}
		stepTicks( 2, 16 );
		idPhysics* wsPhys = wsEnt->GetPhysics();
		if( SJ_RigidBackendActive() && ( wsPhys == NULL || !wsPhys->IsType( idPhysics_RigidBody::Type ) ||
			!static_cast<idPhysics_RigidBody*>( wsPhys )->UsesSunkJolt() || !SJ_CanLiftEntity( wsEnt, 100.0f, 1.0f ) ) )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (nodrop=0 PutToRest container froze out of sunkJolt rigid simulation)\n" );
			return;
		}
		wsEnt->PostEventMS( &EV_Remove, 0 );
		idEvent::ServiceEvents();
	}

	const int64_t initialQ = container->GetVolumeQ();
	const idMat3 tilt75Axis = idAngles( 75.0f, 0.0f, 0.0f ).ToMat3();
	container->SetOrigin( floorOrigin + idVec3( 0.0f, 0.0f, 40.0f ) );
	container->SetAxis( tilt75Axis );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( vec3_zero );
		contPhys->SetAngularVelocity( vec3_zero );
		contPhys->Activate();
	}
	stepTicks( 45, 16 );
	SJ_ContainerFlushAllSpillParcelsToGrid();
	SJ_FluidStepTick( 16, floorOrigin );

	const int64_t remainAfterSpillQ = container->GetVolumeQ();
	const int64_t spilledQ = initialQ - remainAfterSpillQ;
	sjFluidStats_t stAfterSpill;
	SJ_FluidGetStats( stAfterSpill );
	const int64_t worldWaterQ = stAfterSpill.totalLiquidQ[SJ_ELEM_WATER] + stAfterSpill.totalInFlightQ + stAfterSpill.totalDriedQ;
	if( spilledQ <= 0 || ( worldWaterQ + remainAfterSpillQ ) != initialQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (tilt spill conservation mismatch: init=%lld spilled=%lld remain=%lld gridWater=%lld)\n",
			static_cast<long long>( initialQ ), static_cast<long long>( spilledQ ),
			static_cast<long long>( remainAfterSpillQ ), static_cast<long long>( worldWaterQ ) );
		return;
	}

	// 1c. Container-to-Container Pouring & func_fluid_source Overhead Refill
	SJ_ContainerClearMap();
	SJ_FluidShutdownMap();
	SJ_FluidInitMap( floorOrigin );

	idDict recvArgs;
	recvArgs.Set( "classname", "func_fluid_container" );
	recvArgs.Set( "element", "water" );
	recvArgs.Set( "capacity_gal", "4.0" );
	recvArgs.Set( "initial_fill_pct", "0.0" );
	recvArgs.Set( "empty_mass", "5.0" );
	recvArgs.Set( "open_top", "1" );
	recvArgs.Set( "hollow_compound", "1" );
	recvArgs.Set( "rim_radius", "16" );
	recvArgs.Set( "rim_height", "14" );
	recvArgs.Set( "nodrop", "1" );
	recvArgs.SetVector( "origin", floorOrigin + idVec3( 20.0f, 0.0f, 0.0f ) );
	idEntity* recvEnt = NULL;
	if( !gameLocal.SpawnEntityDef( recvArgs, &recvEnt ) || recvEnt == NULL || !recvEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( recvEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn pour receiver container)\n" );
		return;
	}
	trackEntity( recvEnt );
	idFluidContainer* receiver = static_cast<idFluidContainer*>( recvEnt );
	idPhysics* recvPhys = receiver->GetPhysics();

	container->SetFluidContents( SJ_ELEM_WATER, ( container->GetCapacityQ() * 3 ) / 4, false );
	const int64_t pourStartQ = container->GetVolumeQ();
	for( int t = 0; t < 30; ++t )
	{
		container->SetOrigin( floorOrigin + idVec3( 0.0f, 0.0f, 52.0f ) );
		container->SetAxis( tilt75Axis );
		if( contPhys != NULL )
		{
			contPhys->SetLinearVelocity( vec3_zero );
			contPhys->SetAngularVelocity( vec3_zero );
			contPhys->PutToRest();
		}
		receiver->SetOrigin( floorOrigin + idVec3( 20.0f, 0.0f, 0.0f ) );
		receiver->SetAxis( mat3_identity );
		if( recvPhys != NULL )
		{
			recvPhys->SetLinearVelocity( vec3_zero );
			recvPhys->SetAngularVelocity( vec3_zero );
			recvPhys->PutToRest();
		}
		stepTicks( 1, 16 );
	}
	container->SetAxis( mat3_identity );
	if( contPhys != NULL )
	{
		contPhys->PutToRest();
	}
	stepTicks( 20, 16 );
	SJ_ContainerFlushAllSpillParcelsToGrid();
	SJ_FluidStepTick( 16, floorOrigin );

	const int64_t pourRecvQ = receiver->GetVolumeQ();
	const int64_t pourRemainQ = container->GetVolumeQ();
	sjFluidStats_t stAfterPour;
	SJ_FluidGetStats( stAfterPour );
	const int64_t pourGridWaterQ = stAfterPour.totalLiquidQ[SJ_ELEM_WATER] + stAfterPour.totalInFlightQ + stAfterPour.totalDriedQ;
	if( pourRecvQ <= 0 || ( pourRemainQ + pourRecvQ + pourGridWaterQ ) != pourStartQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (container-to-container pour mismatch: start=%lld remain=%lld recv=%lld grid=%lld)\n",
			static_cast<long long>( pourStartQ ), static_cast<long long>( pourRemainQ ),
			static_cast<long long>( pourRecvQ ), static_cast<long long>( pourGridWaterQ ) );
		return;
	}

	receiver->SetFluidContents( SJ_ELEM_WATER, 1000, false );
	receiver->SetOrigin( floorOrigin + idVec3( 20.0f, 0.0f, 0.0f ) );
	receiver->SetAxis( mat3_identity );
	if( recvPhys != NULL )
	{
		recvPhys->SetLinearVelocity( vec3_zero );
		recvPhys->SetAngularVelocity( vec3_zero );
		recvPhys->PutToRest();
	}
	idDict sourceArgs;
	sourceArgs.Set( "classname", "func_fluid_source" );
	sourceArgs.Set( "element", "water" );
	sourceArgs.Set( "start_on", "1" );
	sourceArgs.Set( "rate", "4096" );
	sourceArgs.SetVector( "origin", receiver->GetPhysics()->GetOrigin() + idVec3( 0.0f, 0.0f, receiver->GetRimHeightU() + 24.0f ) );
	idEntity* sourceEnt = NULL;
	if( !gameLocal.SpawnEntityDef( sourceArgs, &sourceEnt ) || sourceEnt == NULL )
	{
		trackEntity( sourceEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn func_fluid_source above receiver)\n" );
		return;
	}
	trackEntity( sourceEnt );
	const int64_t volBeforeSource = receiver->GetVolumeQ();
	stepTicks( 5, 16 );
	const int64_t sourceGainQ = receiver->GetVolumeQ() - volBeforeSource;
	if( sourceGainQ <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (func_fluid_source overhead refill gained %lld Q)\n",
			static_cast<long long>( sourceGainQ ) );
		return;
	}
	sourceEnt->PostEventMS( &EV_Remove, 0 );
	recvEnt->PostEventMS( &EV_Remove, 0 );
	idEvent::ServiceEvents();

	// 2. Dipping Refill
	SJ_ContainerClearMap();
	SJ_FluidShutdownMap();
	SJ_FluidInitMap( floorOrigin );
	for( int dx = -2; dx <= 3; ++dx )
	{
		for( int dy = -2; dy <= 3; ++dy )
		{
			const idVec3 cellPos = floorOrigin + idVec3( float( dx ) * 16.0f - 8.0f, float( dy ) * 16.0f - 8.0f, 4.0f );
			SJ_FluidInjectVolume( cellPos, SJ_ELEM_WATER, 32 * SJ_FLUID_Q_PER_CELL_UNIT );
		}
	}
	SJ_FluidStepTick( 16, floorOrigin );
	SJ_FluidStepTick( 16, floorOrigin );

	sjFluidSample_t poolSample;
	float poolSurfaceZ = floorOrigin.z + 32.0f;
	if( SJ_FluidSamplePoint( floorOrigin + idVec3( 0.0f, 0.0f, 4.0f ), poolSample ) && poolSample.hasSpan )
	{
		poolSurfaceZ = poolSample.surfaceZ;
	}
	sjFluidStats_t stBeforeDip;
	SJ_FluidGetStats( stBeforeDip );
	const int64_t poolWaterBeforeQ = stBeforeDip.totalLiquidQ[SJ_ELEM_WATER] + stBeforeDip.totalInFlightQ + stBeforeDip.totalDriedQ;

	container->SetFluidContents( SJ_ELEM_WATER, 2000, false );
	const int64_t volBeforeDip = container->GetVolumeQ();
	const idVec3 dipOrigin( floorOrigin.x, floorOrigin.y, poolSurfaceZ - container->GetRimHeightU() - 6.0f );
	for( int t = 0; t < 20; ++t )
	{
		container->SetOrigin( dipOrigin );
		container->SetAxis( mat3_identity );
		if( contPhys != NULL )
		{
			contPhys->SetLinearVelocity( vec3_zero );
			contPhys->SetAngularVelocity( vec3_zero );
			contPhys->PutToRest();
		}
		stepTicks( 1, 16 );
	}
	const int64_t volAfterDip = container->GetVolumeQ();
	const int64_t dipGainQ = volAfterDip - volBeforeDip;
	sjFluidStats_t stAfterDip;
	SJ_FluidGetStats( stAfterDip );
	const int64_t poolWaterAfterQ = stAfterDip.totalLiquidQ[SJ_ELEM_WATER] + stAfterDip.totalInFlightQ + stAfterDip.totalDriedQ;
	const int64_t poolLossQ = poolWaterBeforeQ - poolWaterAfterQ;
	if( dipGainQ <= 0 || dipGainQ != poolLossQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (dip refill mismatch: containerGain=%lld poolLoss=%lld)\n",
			static_cast<long long>( dipGainQ ), static_cast<long long>( poolLossQ ) );
		return;
	}

	// 3. Fragile Acid Flask Shatter + Puzzle Triggers (idFuncFluidScale & idInfoFluidGoal)
	const idVec3 scaleOrigin = floorOrigin + idVec3( 192.0f, 0.0f, 16.0f );
	idDict scaleArgs;
	scaleArgs.Set( "classname", "func_fluid_scale" );
	scaleArgs.Set( "min_fill_pct", "0.5" );
	scaleArgs.Set( "mins", "-32 -32 -16" );
	scaleArgs.Set( "maxs", "32 32 32" );
	scaleArgs.Set( "nodrop", "1" );
	scaleArgs.SetVector( "origin", scaleOrigin );
	idEntity* scaleEnt = NULL;
	if( !gameLocal.SpawnEntityDef( scaleArgs, &scaleEnt ) || scaleEnt == NULL || !scaleEnt->IsType( idFuncFluidScale::Type ) )
	{
		trackEntity( scaleEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn func_fluid_scale)\n" );
		return;
	}
	trackEntity( scaleEnt );
	idFuncFluidScale* scale = static_cast<idFuncFluidScale*>( scaleEnt );

	container->SetFluidContents( SJ_ELEM_WATER, ( container->GetCapacityQ() * 3 ) / 4, false );
	container->SetOrigin( scaleOrigin );
	container->SetAxis( mat3_identity );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( vec3_zero );
		contPhys->SetAngularVelocity( vec3_zero );
		contPhys->PutToRest();
	}
	if( !scale->EvaluateNow() || !scale->IsSatisfied() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (func_fluid_scale did not trigger for 75%% container)\n" );
		return;
	}

	// Reset world fluid grid for slime shatter + goal test.
	SJ_ContainerClearMap();
	SJ_FluidShutdownMap();
	SJ_FluidInitMap( floorOrigin );

	idDict goalArgs;
	goalArgs.Set( "classname", "info_fluid_goal" );
	goalArgs.Set( "element", "slime" );
	goalArgs.Set( "target_gal", "0.5" );
	goalArgs.Set( "goal_radius", "96" );
	goalArgs.Set( "accept_world_grid", "1" );
	goalArgs.Set( "accept_containers", "0" );
	goalArgs.SetVector( "origin", floorOrigin + idVec3( 0.0f, 0.0f, 16.0f ) );
	idEntity* goalEnt = NULL;
	if( !gameLocal.SpawnEntityDef( goalArgs, &goalEnt ) || goalEnt == NULL || !goalEnt->IsType( idInfoFluidGoal::Type ) )
	{
		trackEntity( goalEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn info_fluid_goal)\n" );
		return;
	}
	trackEntity( goalEnt );
	idInfoFluidGoal* goal = static_cast<idInfoFluidGoal*>( goalEnt );

	idDict flaskArgs;
	flaskArgs.Set( "classname", "moveable_acid_flask" );
	flaskArgs.Set( "breakable", "1" );
	flaskArgs.Set( "keep_shattered_entity", "1" );
	flaskArgs.Set( "element", "slime" );
	flaskArgs.Set( "capacity_gal", "1.0" );
	flaskArgs.Set( "initial_fill_pct", "0.9" );
	flaskArgs.Set( "nodrop", "1" );
	flaskArgs.SetVector( "origin", floorOrigin + idVec3( 0.0f, 0.0f, 20.0f ) );
	idEntity* flaskEnt = NULL;
	if( !gameLocal.SpawnEntityDef( flaskArgs, &flaskEnt ) || flaskEnt == NULL || !flaskEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( flaskEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn moveable_acid_flask)\n" );
		return;
	}
	trackEntity( flaskEnt );
	idFluidContainer* flask = static_cast<idFluidContainer*>( flaskEnt );
	const int64_t flaskPreQ = flask->GetVolumeQ();
	flask->Damage( player, player, idVec3( 0.0f, 0.0f, -1.0f ), dmgDefName, scaleFor200Dmg, 0 );
	const int shardCountAfterShatter = SJ_ContainerGetActiveGlassShardCount();
	stepTicks( 40, 16 );
	SJ_ContainerFlushAllSpillParcelsToGrid();
	SJ_FluidStepTick( 16, floorOrigin );

	if( !flask->IsShattered() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (moveable_acid_flask did not shatter on Damage)\n" );
		return;
	}
	if( shardCountAfterShatter <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (no M4-B glass shards spawned on flask shatter: count=%d)\n", shardCountAfterShatter );
		return;
	}
	float shardMinZ = 0.0f;
	float shardMaxZ = 0.0f;
	trace_t flaskFloorTr;
	const idVec3 flaskProbeTop = floorOrigin + idVec3( 28.0f, 0.0f, 32.0f );
	collisionModelManager->Translation( &flaskFloorTr, flaskProbeTop, flaskProbeTop - idVec3( 0.0f, 0.0f, 256.0f ), NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
	const float expectedShardFloorZ = ( flaskFloorTr.fraction < 1.0f ) ? Min( floorOrigin.z, flaskFloorTr.endpos.z ) : ( floorOrigin.z - 32.0f );
	if( !SJ_ContainerGetGlassShardZRange( shardMinZ, shardMaxZ ) || shardMinZ < ( expectedShardFloorZ - 4.0f ) || shardMaxZ > ( floorOrigin.z + 32.0f ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (M4-B glass shards fell through or failed floor landing: minZ=%.2f maxZ=%.2f floorZ=%.2f)\n",
			shardMinZ, shardMaxZ, expectedShardFloorZ );
		return;
	}
	sjFluidStats_t stAfterFlask;
	SJ_FluidGetStats( stAfterFlask );
	const int64_t shatterSlimeQ = stAfterFlask.totalLiquidQ[SJ_ELEM_SLIME] + stAfterFlask.totalInFlightQ + stAfterFlask.totalDriedQ;
	if( shatterSlimeQ != flaskPreQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (flask shatter slime mismatch: expected=%lld got=%lld)\n",
			static_cast<long long>( flaskPreQ ), static_cast<long long>( shatterSlimeQ ) );
		return;
	}
	if( !goal->EvaluateNow() || !goal->IsSatisfied() )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (info_fluid_goal not satisfied after flask shatter)\n" );
		return;
	}

	// 4. M2-D Host-Authoritative Snapshot Round-Trip Sub-Test
	idDict snapDstArgs;
	snapDstArgs.Set( "classname", "func_fluid_container" );
	snapDstArgs.Set( "element", "water" );
	snapDstArgs.Set( "capacity_gal", "4.0" );
	snapDstArgs.Set( "initial_fill_pct", "0.0" );
	snapDstArgs.Set( "empty_mass", "5.0" );
	snapDstArgs.Set( "open_top", "1" );
	snapDstArgs.Set( "hollow_compound", "1" );
	snapDstArgs.Set( "nodrop", "1" );
	snapDstArgs.SetVector( "origin", floorOrigin + idVec3( -32.0f, -32.0f, 24.0f ) );
	idEntity* snapDstEnt = NULL;
	if( !gameLocal.SpawnEntityDef( snapDstArgs, &snapDstEnt ) || snapDstEnt == NULL || !snapDstEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( snapDstEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn snapshot dst container)\n" );
		return;
	}
	trackEntity( snapDstEnt );
	idFluidContainer* snapDst = static_cast<idFluidContainer*>( snapDstEnt );

	container->SetFluidContents( SJ_ELEM_OIL, 5555, true );
	container->SetOrigin( floorOrigin + idVec3( 12.0f, -16.0f, 28.0f ) );
	container->SetAxis( idAngles( 15.0f, 40.0f, -10.0f ).ToMat3() );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( idVec3( 45.0f, -20.0f, 10.0f ) );
		contPhys->Activate();
	}
	stepTicks( 2, 16 );

	byte snapBuf[MAX_ENTITY_STATE_SIZE];
	idBitMsg snapMsg;
	snapMsg.InitWrite( snapBuf, sizeof( snapBuf ) );
	container->WriteToSnapshot( snapMsg );
	const int contWrittenBits = snapMsg.GetNumBitsWritten();
	idBitMsg contReadMsg( snapMsg.GetReadData(), snapMsg.GetSize() );
	contReadMsg.BeginReading();
	snapDst->ReadFromSnapshot( contReadMsg );
	const int contReadBits = contReadMsg.GetNumBitsRead();
	if( contWrittenBits <= 0 || contReadBits != contWrittenBits ||
		snapDst->GetElement() != container->GetElement() ||
		snapDst->GetVolumeQ() != container->GetVolumeQ() ||
		snapDst->IsBurning() != container->IsBurning() ||
		!snapDst->GetSloshAnglesRad().Compare( container->GetSloshAnglesRad(), 0.02f ) ||
		!snapDst->GetPhysics()->GetOrigin().Compare( container->GetPhysics()->GetOrigin(), 0.1f ) ||
		!snapDst->GetPhysics()->GetLinearVelocity().Compare( container->GetPhysics()->GetLinearVelocity(), 0.5f ) )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (container snapshot round-trip mismatch: bits=%d/%d elem=%d/%d vol=%lld/%lld)\n",
			contReadBits, contWrittenBits, int( snapDst->GetElement() ), int( container->GetElement() ),
			static_cast<long long>( snapDst->GetVolumeQ() ), static_cast<long long>( container->GetVolumeQ() ) );
		return;
	}

	// 4b. Shattered Container Snapshot Round-Trip
	snapMsg.InitWrite( snapBuf, sizeof( snapBuf ) );
	flask->WriteToSnapshot( snapMsg );
	const int shatteredWrittenBits = snapMsg.GetNumBitsWritten();
	idBitMsg shatteredReadMsg( snapMsg.GetReadData(), snapMsg.GetSize() );
	shatteredReadMsg.BeginReading();
	snapDst->ReadFromSnapshot( shatteredReadMsg );
	const int shatteredReadBits = shatteredReadMsg.GetNumBitsRead();
	if( shatteredWrittenBits <= 0 || shatteredReadBits != shatteredWrittenBits ||
		!snapDst->IsShattered() || !snapDst->IsHidden() || snapDst->GetPhysics()->GetContents() != 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (shattered snapshot mismatch: bits=%d/%d shattered=%d hidden=%d contents=%d)\n",
			shatteredReadBits, shatteredWrittenBits, snapDst->IsShattered() ? 1 : 0, snapDst->IsHidden() ? 1 : 0,
			snapDst->GetPhysics()->GetContents() );
		return;
	}

	const char* ragdollSnapStatus = "skipped_no_af_def";
	const char* afEntityDef = NULL;
	if( gameLocal.FindEntityDefDict( "monster_zombie_maint", false ) != NULL )
	{
		afEntityDef = "monster_zombie_maint";
	}
	if( afEntityDef != NULL )
	{
		idDict afArgs;
		afArgs.Set( "classname", afEntityDef );
		afArgs.Set( "team", "0" );
		afArgs.Set( "neverDormant", "1" );
		afArgs.Set( "def_dropDeathItem", "" );
		afArgs.SetVector( "origin", floorOrigin + idVec3( 0.0f, 32.0f, 8.0f ) );
		idEntity* afSrcEnt = NULL;
		idEntity* afDstEnt = NULL;
		idEntity* afSjDstEnt = NULL;
		if( !gameLocal.SpawnEntityDef( afArgs, &afSrcEnt ) || afSrcEnt == NULL || !afSrcEnt->IsType( idAI::Type ) ||
			!gameLocal.SpawnEntityDef( afArgs, &afDstEnt ) || afDstEnt == NULL || !afDstEnt->IsType( idAI::Type ) ||
			!gameLocal.SpawnEntityDef( afArgs, &afSjDstEnt ) || afSjDstEnt == NULL || !afSjDstEnt->IsType( idAI::Type ) )
		{
			trackEntity( afSrcEnt );
			trackEntity( afDstEnt );
			trackEntity( afSjDstEnt );
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn AF test entities '%s')\n", afEntityDef );
			return;
		}
		trackEntity( afSrcEnt );
		trackEntity( afDstEnt );
		trackEntity( afSjDstEnt );
		idAI* afSrc = static_cast<idAI*>( afSrcEnt );
		idAI* afDst = static_cast<idAI*>( afDstEnt );
		idAI* afSjDst = static_cast<idAI*>( afSjDstEnt );
		afSrc->GetPhysics()->SetLinearVelocity( idVec3( 120.0f, 0.0f, 20.0f ) );
		if( !afSrc->StartRagdoll() || !afSrc->IsActiveAF() || afSrc->GetPhysics() == NULL || afDst->GetAFPhysics() == NULL ||
			!afSjDst->StartRagdoll() || !afSjDst->IsActiveAF() || afSjDst->GetPhysics() == NULL || afSjDst->GetAFPhysics() == NULL )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (StartRagdoll failed for snapshot parity test)\n" );
			return;
		}
		stepTicks( 2, 16 );
		idPhysics* srcRagPhys = afSrc->GetPhysics();
		idPhysics_AF* dstAFPhys = afDst->GetAFPhysics();
		idPhysics* sjDstPhys = afSjDst->GetPhysics();

		idBitMsg afMsg;
		afMsg.InitWrite( snapBuf, sizeof( snapBuf ) );
		srcRagPhys->WriteToSnapshot( afMsg );
		const int afWrittenBits = afMsg.GetNumBitsWritten();
		idBitMsg afReadMsg( afMsg.GetReadData(), afMsg.GetSize() );
		afReadMsg.BeginReading();
		dstAFPhys->ReadFromSnapshot( afReadMsg );
		const int afReadBits = afReadMsg.GetNumBitsRead();
		const int numBodies = dstAFPhys->GetNumBodies();
		if( afWrittenBits <= 0 || afReadBits != afWrittenBits || numBodies <= 0 ||
			numBodies != srcRagPhys->GetNumClipModels() )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (ragdoll snapshot bit/body mismatch: bits=%d/%d bodies=%d/%d)\n",
				afReadBits, afWrittenBits, numBodies, srcRagPhys->GetNumClipModels() );
			return;
		}
		for( int b = 0; b < numBodies; ++b )
		{
			if( !dstAFPhys->GetOrigin( b ).Compare( srcRagPhys->GetOrigin( b ), 0.05f ) ||
				!dstAFPhys->GetAxis( b ).Compare( srcRagPhys->GetAxis( b ), 0.02f ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (ragdoll snapshot body %d pose mismatch)\n", b );
				return;
			}
		}

		// SJRagdoll -> SJRagdoll snapshot round-trip + zero leaked backingAFPhysics clip links
		idBitMsg afSjReadMsg( afMsg.GetReadData(), afMsg.GetSize() );
		afSjReadMsg.BeginReading();
		sjDstPhys->ReadFromSnapshot( afSjReadMsg );
		const int sjReadBits = afSjReadMsg.GetNumBitsRead();
		if( sjReadBits != afWrittenBits || sjDstPhys->GetNumClipModels() != numBodies )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (SJRagdoll snapshot bit/body mismatch: bits=%d/%d bodies=%d/%d)\n",
				sjReadBits, afWrittenBits, sjDstPhys->GetNumClipModels(), numBodies );
			return;
		}
		for( int b = 0; b < numBodies; ++b )
		{
			if( !sjDstPhys->GetOrigin( b ).Compare( srcRagPhys->GetOrigin( b ), 0.05f ) ||
				!sjDstPhys->GetAxis( b ).Compare( srcRagPhys->GetAxis( b ), 0.02f ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (SJRagdoll snapshot body %d pose mismatch)\n", b );
				return;
			}
		}
		if( sjDstPhys->IsType( idPhysics_SJRagdoll::Type ) &&
			afSjDst->GetAFPhysics()->GetClipModel( 0 ) != NULL &&
			afSjDst->GetAFPhysics()->GetClipModel( 0 )->IsLinked() )
		{
			cleanupAll();
			gameLocal.Printf( "sj_containerTest: FAIL (afSjDst backingAFPhysics clipModel[0] leaked into gameLocal.clip)\n" );
			return;
		}

		const bool srcIsSJ = srcRagPhys->IsType( idPhysics_SJRagdoll::Type );
		const bool dstIsSJ = sjDstPhys->IsType( idPhysics_SJRagdoll::Type );

		// End-to-end idAFEntity_Base (idAFEntity_Generic) entity-level snapshot replication + ClientThink
		const idDeclEntityDef* afSrcDef = gameLocal.FindEntityDef( afEntityDef, false );
		const char* afModelName = ( afSrcDef != NULL ) ? afSrcDef->dict.GetString( "model", "" ) : "";
		const char* afFileName = ( afSrcDef != NULL ) ? afSrcDef->dict.GetString( "ragdoll", afSrcDef->dict.GetString( "articulatedFigure", "" ) ) : "";
		if( afModelName[0] != '\0' && afFileName[0] != '\0' )
		{
			if( afSrc->fl.networkSync )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (idAI default fl.networkSync should remain false)\n" );
				return;
			}

			idDict srcGenArgs;
			srcGenArgs.Set( "model", afModelName );
			srcGenArgs.Set( "articulatedFigure", afFileName );
			srcGenArgs.SetBool( "nodrop", false );
			srcGenArgs.SetVector( "origin", floorOrigin + idVec3( -32.0f, 48.0f, 32.0f ) );

			idDict dstGenArgs;
			dstGenArgs.Set( "model", afModelName );
			dstGenArgs.Set( "articulatedFigure", afFileName );
			dstGenArgs.SetBool( "nodrop", true );
			dstGenArgs.SetVector( "origin", floorOrigin + idVec3( 96.0f, 96.0f, 64.0f ) );

			idEntity* genSrcEnt = gameLocal.SpawnEntityType( idAFEntity_Generic::Type, &srcGenArgs );
			idEntity* genDstEnt = gameLocal.SpawnEntityType( idAFEntity_Generic::Type, &dstGenArgs );
			trackEntity( genSrcEnt );
			trackEntity( genDstEnt );
			if( genSrcEnt == NULL || !genSrcEnt->IsType( idAFEntity_Generic::Type ) ||
				genDstEnt == NULL || !genDstEnt->IsType( idAFEntity_Generic::Type ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn idAFEntity_Generic snapshot pair)\n" );
				return;
			}

			idAFEntity_Generic* genSrc = static_cast<idAFEntity_Generic*>( genSrcEnt );
			idAFEntity_Generic* genDst = static_cast<idAFEntity_Generic*>( genDstEnt );
			if( !genSrc->fl.networkSync || !genDst->fl.networkSync )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Generic fl.networkSync not defaulted true)\n" );
				return;
			}

			// Step source AF so its bodies & joints diverge from dst's initial pose.
			if( genSrc->GetPhysics() != NULL )
			{
				genSrc->GetPhysics()->SetLinearVelocity( idVec3( 60.0f, -20.0f, 15.0f ) );
				genSrc->GetPhysics()->Activate();
			}
			stepTicks( 6, 16 );

			// Sample a non-root skeletal joint on dst before snapshot to confirm joint update.
			idVec3 preDstJointWorld = vec3_zero;
			jointHandle_t testJoint = INVALID_JOINT;
			const int numJoints = genDst->GetAnimator()->NumJoints();
			for( int j = 1; j < numJoints; ++j )
			{
				idVec3 jOff;
				idMat3 jAx;
				if( genDst->GetAnimator()->GetJointTransform( static_cast<jointHandle_t>( j ), gameLocal.time, jOff, jAx ) )
				{
					testJoint = static_cast<jointHandle_t>( j );
					preDstJointWorld = genDst->GetRenderEntity()->origin + jOff * genDst->GetRenderEntity()->axis;
					break;
				}
			}

			idBitMsg entAfMsg;
			entAfMsg.InitWrite( snapBuf, sizeof( snapBuf ) );
			// Prepend 80-bit (10-byte) simulated entity snapshot header to verify active AF + header fits <= MAX_ENTITY_STATE_SIZE (512 B).
			entAfMsg.WriteBits( 0, 32 );
			entAfMsg.WriteBits( 0, 32 );
			entAfMsg.WriteBits( 0, 16 );
			genSrc->WriteToSnapshot( entAfMsg );
			const int entAfWrittenBits = entAfMsg.GetNumBitsWritten();
			if( entAfMsg.IsOverflowed() || entAfMsg.GetSize() > MAX_ENTITY_STATE_SIZE )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Base snapshot exceeded MAX_ENTITY_STATE_SIZE: bytes=%d/%d)\n",
					entAfMsg.GetSize(), MAX_ENTITY_STATE_SIZE );
				return;
			}

			idBitMsg entAfReadMsg( entAfMsg.GetReadData(), entAfMsg.GetSize() );
			entAfReadMsg.BeginReading();
			(void)entAfReadMsg.ReadBits( 32 );
			(void)entAfReadMsg.ReadBits( 32 );
			(void)entAfReadMsg.ReadBits( 16 );
			genDst->ReadFromSnapshot( entAfReadMsg );
			const int entAfReadBits = entAfReadMsg.GetNumBitsRead();
			genDst->ClientThink( gameLocal.time, 1.0f, false );

			const int genBodies = genSrc->GetAFNumBodies();
			if( entAfWrittenBits <= 0 || entAfReadBits != entAfWrittenBits || genBodies <= 0 || genDst->GetAFNumBodies() != genBodies )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Base snapshot bit/body mismatch: bits=%d/%d bodies=%d/%d)\n",
					entAfReadBits, entAfWrittenBits, genDst->GetAFNumBodies(), genBodies );
				return;
			}
			for( int b = 0; b < genBodies; ++b )
			{
				if( !genDst->GetAFBodyOrigin( b ).Compare( genSrc->GetAFBodyOrigin( b ), 0.05f ) ||
					!genDst->GetAFBodyAxis( b ).Compare( genSrc->GetAFBodyAxis( b ), 0.02f ) )
				{
					cleanupAll();
					gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Base body %d pose mismatch)\n", b );
					return;
				}
			}
			if( testJoint != INVALID_JOINT )
			{
				idVec3 srcJOff, dstJOff;
				idMat3 srcJAx, dstJAx;
				genSrc->GetAnimator()->GetJointTransform( testJoint, gameLocal.time, srcJOff, srcJAx );
				genDst->GetAnimator()->GetJointTransform( testJoint, gameLocal.time, dstJOff, dstJAx );
				const idVec3 srcJWorld = genSrc->GetRenderEntity()->origin + srcJOff * genSrc->GetRenderEntity()->axis;
				const idVec3 dstJWorld = genDst->GetRenderEntity()->origin + dstJOff * genDst->GetRenderEntity()->axis;
				if( !dstJWorld.Compare( srcJWorld, 0.25f ) || dstJWorld.Compare( preDstJointWorld, 0.5f ) )
				{
					cleanupAll();
					gameLocal.Printf( "sj_containerTest: FAIL (idAFEntity_Base skeletal joint mismatch after ClientThink: src=%s dst=%s pre=%s)\n",
						srcJWorld.ToString( 1 ), dstJWorld.ToString( 1 ), preDstJointWorld.ToString( 1 ) );
					return;
				}
			}
		}

		ragdollSnapStatus = ( srcIsSJ && dstIsSJ ) ? "sj_to_af_and_sj_OK" : ( srcIsSJ ? "sj_to_af_OK" : "af_to_af_OK" );
	}

	// 4c. Authored-Model Closed Container Spawn, Collision & Save/Restore Shape Parity (R3-C1)
	const char* authoredClosedStatus = "skipped_no_model";
	{
		idStr authoredModel;
		idStr authoredClipModel;
		const char* candidateDefs[] = { "moveable_metalbox1", "moveable_box_large", "moveable_barrel1", "moveable_base" };
		for( int d = 0; d < 4; ++d )
		{
			const idDict* candDict = gameLocal.FindEntityDefDict( candidateDefs[d], false );
			if( candDict == NULL )
			{
				continue;
			}
			const char* m = candDict->GetString( "model", "" );
			const char* cm = candDict->GetString( "clipmodel", "" );
			const char* trmCheck = ( cm[0] != '\0' ) ? cm : m;
			idTraceModel trmTest;
			if( m[0] != '\0' && renderModelManager != NULL && renderModelManager->CheckModel( m ) &&
				collisionModelManager != NULL && collisionModelManager->TrmFromModel( trmCheck, trmTest ) )
			{
				authoredModel = m;
				authoredClipModel = cm;
				break;
			}
		}
		if( authoredModel.IsEmpty() && renderModelManager != NULL && renderModelManager->CheckModel( "models/mapobjects/crates/crate01.lwo" ) &&
			collisionModelManager != NULL )
		{
			idTraceModel trmTest;
			if( collisionModelManager->TrmFromModel( "models/mapobjects/crates/crate01.lwo", trmTest ) )
			{
				authoredModel = "models/mapobjects/crates/crate01.lwo";
			}
		}
		if( authoredModel.IsEmpty() )
		{
			for( idEntity* mapEnt = gameLocal.spawnedEntities.Next(); mapEnt != NULL; mapEnt = mapEnt->spawnNode.Next() )
			{
				if( !mapEnt->IsType( idMoveable::Type ) )
				{
					continue;
				}
				const char* m = mapEnt->spawnArgs.GetString( "model", "" );
				const char* cm = mapEnt->spawnArgs.GetString( "clipmodel", "" );
				const char* trmCheck = ( cm[0] != '\0' ) ? cm : m;
				idTraceModel trmTest;
				if( m[0] != '\0' && renderModelManager != NULL && renderModelManager->CheckModel( m ) &&
					collisionModelManager != NULL && collisionModelManager->TrmFromModel( trmCheck, trmTest ) )
				{
					authoredModel = m;
					authoredClipModel = cm;
					break;
				}
			}
		}

		if( !authoredModel.IsEmpty() )
		{
			idDict closedArgs;
			closedArgs.Set( "classname", "moveable_acid_flask" );
			closedArgs.Set( "model", authoredModel.c_str() );
			if( !authoredClipModel.IsEmpty() )
			{
				closedArgs.Set( "clipmodel", authoredClipModel.c_str() );
			}
			closedArgs.Set( "open_top", "0" );
			closedArgs.Set( "hollow_compound", "0" );
			closedArgs.Set( "breakable", "0" );
			closedArgs.Set( "nodrop", "1" );
			const idVec3 closedStartPos = floorOrigin + idVec3( 0.0f, 0.0f, 48.0f );
			closedArgs.SetVector( "origin", closedStartPos );

			idEntity* closedEnt = NULL;
			if( !gameLocal.SpawnEntityDef( closedArgs, &closedEnt ) || closedEnt == NULL || !closedEnt->IsType( idFluidContainer::Type ) )
			{
				trackEntity( closedEnt );
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn authored closed container)\n" );
				return;
			}
			trackEntity( closedEnt );
			idFluidContainer* closedCont = static_cast<idFluidContainer*>( closedEnt );
			idPhysics* closedPhys = closedCont->GetPhysics();
			if( closedCont->UsesHollowCompound() || closedCont->GetCompoundPartMaskLo() != 0ull )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container stayed hollow compound: uses=%d mask=%llu)\n",
					closedCont->UsesHollowCompound() ? 1 : 0,
					static_cast<unsigned long long>( closedCont->GetCompoundPartMaskLo() ) );
				return;
			}
			if( SJ_RigidBackendActive() && ( closedPhys == NULL || !closedPhys->IsType( idPhysics_RigidBody::Type ) ||
				!static_cast<idPhysics_RigidBody*>( closedPhys )->UsesSunkJolt() ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container missing live Jolt body)\n" );
				return;
			}

			if( closedPhys != NULL )
			{
				closedPhys->Activate();
			}
			closedCont->BecomeActive( TH_PHYSICS | TH_THINK );
			trace_t closedFloorTr;
			collisionModelManager->Translation( &closedFloorTr, closedStartPos, closedStartPos - idVec3( 0.0f, 0.0f, 256.0f ), NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
			const float closedFloorZ = ( closedFloorTr.fraction < 1.0f ) ? Min( floorOrigin.z, closedFloorTr.endpos.z ) : ( floorOrigin.z - 32.0f );
			idEntityPtr<idFluidContainer> closedPtr;
			closedPtr = closedCont;
			stepTicks( 45, 16 );
			if( closedPtr.GetEntity() == NULL )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container removed during drop)\n" );
				return;
			}
			closedPhys = closedCont->GetPhysics();
			const idVec3 landedPos = ( closedPhys != NULL ) ? closedPhys->GetOrigin() : vec3_zero;
			if( landedPos.z >= ( closedStartPos.z - 8.0f ) || landedPos.z < ( closedFloorZ - 16.0f ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container fall/floor collision failed: startZ=%.2f endZ=%.2f floorZ=%.2f)\n",
					closedStartPos.z, landedPos.z, closedFloorZ );
				return;
			}

			const idBounds preBounds = ( closedPhys != NULL ) ? closedPhys->GetBounds() : idBounds();
			const int64_t preClosedVol = closedCont->GetVolumeQ();
			idFile_Memory closedSaveFile( "sjClosedContSave" );
			idFile_Memory closedStrFile( "sjClosedContStrings" );
			idSaveGame closedSave( &closedSaveFile, &closedStrFile, BUILD_NUMBER );
			closedCont->Save( &closedSave );
			const int closedSaveLen = closedSaveFile.Length();
			closedSave.Close();

			idFile_Memory closedReadFile( "sjClosedContSave", ( const char* )closedSaveFile.GetDataPtr(), closedSaveLen );
			idRestoreGame closedRestore( &closedReadFile, &closedStrFile, BUILD_NUMBER );
			closedCont->Restore( &closedRestore );
			const idBounds postBounds = ( closedPhys != NULL ) ? closedPhys->GetBounds() : idBounds();
			if( closedReadFile.Tell() != closedSaveLen ||
				closedCont->UsesHollowCompound() ||
				closedCont->GetCompoundPartMaskLo() != 0ull ||
				closedCont->GetVolumeQ() != preClosedVol ||
				!postBounds.Compare( preBounds, 1.0e-3f ) )
			{
				cleanupAll();
				gameLocal.Printf( "sj_containerTest: FAIL (authored closed container save/restore shape mismatch)\n" );
				return;
			}
			authoredClosedStatus = "OK";
		}
	}

	// 5. In-Memory Save/Restore Round-Trip (Mid-Hysteresis + Shattered Container + Active Spill Parcels)
	SJ_ContainerClearMap();
	container->SetOrigin( floorOrigin + idVec3( 0.0f, 0.0f, 24.0f ) );
	container->SetAxis( mat3_identity );
	if( contPhys != NULL )
	{
		contPhys->SetLinearVelocity( vec3_zero );
		contPhys->SetAngularVelocity( vec3_zero );
		contPhys->PutToRest();
	}
	container->SetFluidContents( SJ_ELEM_WATER, 7392, false );
	container->AddFluidVolume( SJ_ELEM_WATER, 32, false ); // +0.072 lb < 0.25 lb hysteresis threshold
	const int64_t preSaveVolQ = container->GetVolumeQ();
	const float preSaveMass = ( contPhys != NULL ) ? contPhys->GetMass() : 0.0f;

	idDict spillSrcArgs;
	spillSrcArgs.Set( "classname", "func_fluid_container" );
	spillSrcArgs.Set( "element", "water" );
	spillSrcArgs.Set( "capacity_gal", "4.0" );
	spillSrcArgs.Set( "initial_fill_pct", "0.85" );
	spillSrcArgs.Set( "empty_mass", "5.0" );
	spillSrcArgs.Set( "open_top", "1" );
	spillSrcArgs.Set( "hollow_compound", "1" );
	spillSrcArgs.Set( "nodrop", "1" );
	spillSrcArgs.SetVector( "origin", floorOrigin + idVec3( 28.0f, 28.0f, 48.0f ) );
	idEntity* spillSrcEnt = NULL;
	if( !gameLocal.SpawnEntityDef( spillSrcArgs, &spillSrcEnt ) || spillSrcEnt == NULL || !spillSrcEnt->IsType( idFluidContainer::Type ) )
	{
		trackEntity( spillSrcEnt );
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to spawn save/restore spill source container)\n" );
		return;
	}
	trackEntity( spillSrcEnt );
	idFluidContainer* spillSrc = static_cast<idFluidContainer*>( spillSrcEnt );
	const idVec3 spillHoldPos = floorOrigin + idVec3( 28.0f, 28.0f, 44.0f );
	const idMat3 pour135Axis = idAngles( 135.0f, 0.0f, 0.0f ).ToMat3();
	spillSrc->SetOrigin( spillHoldPos );
	spillSrc->SetAxis( pour135Axis );
	if( spillSrc->GetPhysics() != NULL )
	{
		spillSrc->GetPhysics()->Activate();
	}
	if( SJ_RigidBackendActive() )
	{
		SJ_SetEntityCarryDrive( spillSrc, spillHoldPos, pour135Axis, 100.0f, 1.0f );
	}
	stepTicks( 2, 16 );
	gameLocal.fast.previousTime = gameLocal.fast.time;
	gameLocal.fast.time += 16;
	gameLocal.framenum++;
	if( SJ_RigidBackendActive() )
	{
		SJ_BeginRigidTick( 1.0f );
	}
	spillSrc->Think();
	if( SJ_RigidBackendActive() )
	{
		SJ_RunRigidTick();
		SJ_ClearEntityCarryDrive( spillSrc );
	}
	const int preSaveParcelCount = SJ_ContainerGetActiveSpillParcelCount();
	const int64_t preSaveParcelQ = SJ_ContainerGetInFlightSpillQ( -1 );
	if( preSaveParcelCount < 1 || preSaveParcelQ <= 0 )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (failed to generate active spill parcel for save test: count=%d q=%lld)\n",
			preSaveParcelCount, static_cast<long long>( preSaveParcelQ ) );
		return;
	}

	idFile_Memory saveFile( "sjContainerSaveTest" );
	idFile_Memory stringFile( "sjContainerSaveTestStrings" );
	idSaveGame save( &saveFile, &stringFile, BUILD_NUMBER );
	container->Save( &save );
	flask->Save( &save );
	SJ_ContainerSave( &save );
	const int saveBytes = saveFile.Length();
	save.Close();

	SJ_ContainerClearMap();
	idFile_Memory readFile( "sjContainerSaveTest", ( const char* )saveFile.GetDataPtr(), saveBytes );
	idRestoreGame restore( &readFile, &stringFile, BUILD_NUMBER );
	container->Restore( &restore );
	flask->Restore( &restore );
	SJ_ContainerRestore( &restore );

	const float postRestoreMass = ( contPhys != NULL ) ? contPhys->GetMass() : 0.0f;
	const int postRestoreParcelCount = SJ_ContainerGetActiveSpillParcelCount();
	const int64_t postRestoreParcelQ = SJ_ContainerGetInFlightSpillQ( -1 );
	if( saveBytes <= 0 || readFile.Tell() != saveBytes ||
		container->GetVolumeQ() != preSaveVolQ ||
		idMath::Fabs( postRestoreMass - preSaveMass ) > 1.0e-3f ||
		!flask->IsShattered() || flask->GetPhysics()->IsPushable() || flask->GetPhysics()->GetContents() != 0 ||
		postRestoreParcelCount != preSaveParcelCount || postRestoreParcelQ != preSaveParcelQ )
	{
		cleanupAll();
		gameLocal.Printf( "sj_containerTest: FAIL (save/restore mismatch: tell=%d/%d vol=%lld/%lld mass=%.3f/%.3f flaskShat=%d push=%d cont=%d parcels=%d/%d q=%lld/%lld)\n",
			readFile.Tell(), saveBytes,
			static_cast<long long>( container->GetVolumeQ() ), static_cast<long long>( preSaveVolQ ),
			postRestoreMass, preSaveMass,
			flask->IsShattered() ? 1 : 0, flask->GetPhysics()->IsPushable() ? 1 : 0, flask->GetPhysics()->GetContents(),
			postRestoreParcelCount, preSaveParcelCount,
			static_cast<long long>( postRestoreParcelQ ), static_cast<long long>( preSaveParcelQ ) );
		return;
	}

	cleanupAll();
	gameLocal.Printf( "sj_containerTest: PASS (gates=OK spillQ=%lld pourQ=%lld srcQ=%lld dipQ=%lld shatterSlimeQ=%lld shards=%d snap=OK ragdollSnap=%s closedAuthored=%s save=OK)\n",
		static_cast<long long>( spilledQ ), static_cast<long long>( pourRecvQ ), static_cast<long long>( sourceGainQ ),
		static_cast<long long>( dipGainQ ), static_cast<long long>( shatterSlimeQ ), shardCountAfterShatter, ragdollSnapStatus, authoredClosedStatus );
}
