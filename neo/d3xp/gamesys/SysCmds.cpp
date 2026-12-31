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
#include "../physics/Physics_SJWorld.h"
#include "../ai/AAS_local.h"
#include "../ai/AAS_router.h"
#include "../../aas/AASFile_local.h"
#include "../../idlib/hashing/FNV64.h"
#include "../../framework/Prefetch.h"
#include <vector>

extern idCVar aas_runtimeFixes;

/*
==================
Cmd_GetFloatArg
==================
*/
float Cmd_GetFloatArg( const idCmdArgs& args, int& argNum )
{
	const char* value;

	value = args.Argv( argNum++ );
	return atof( value );
}

/*
===================
Cmd_EntityList_f
===================
*/
void Cmd_EntityList_f( const idCmdArgs& args )
{
	int			e;
	idEntity*	check;
	int			count;
	size_t		size;
	idStr		match;

	if( args.Argc() > 1 )
	{
		match = args.Args();
		match.Replace( " ", "" );
	}
	else
	{
		match = "";
	}

	count = 0;
	size = 0;

	gameLocal.Printf( "%-4s  %-20s %-20s %s\n", " Num", "EntityDef", "Class", "Name" );
	gameLocal.Printf( "--------------------------------------------------------------------\n" );
	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		check = gameLocal.entities[ e ];

		if( !check )
		{
			continue;
		}

		if( !check->name.Filter( match, true ) )
		{
			continue;
		}

		gameLocal.Printf( "%4i: %-20s %-20s %s\n", e,
						  check->GetEntityDefName(), check->GetClassname(), check->name.c_str() );

		count++;
		size += check->spawnArgs.Allocated();
	}

	gameLocal.Printf( "...%d entities\n...%d bytes of spawnargs\n", count, size );
}

//puncho start - identity (P1-A2)
/*
===================
Cmd_ListSpawnIds_f

listSpawnIds [first] [last]: the spawn-id generation of every live entity in [first, last), by default
the map's range [MAX_CLIENTS, mapSpawnCount), then a digest of the (index, generation) pairs, so two
peers compare in one line (P1-A2's loopback gate).
===================
*/
static void Cmd_ListSpawnIds_f( const idCmdArgs& args )
{
	const int mapSpawnCount = gameLocal.GetMapSpawnCount();
	const int first = ( args.Argc() > 1 ) ? idMath::ClampInt( 0, MAX_GENTITIES, atoi( args.Argv( 1 ) ) ) : MAX_CLIENTS;
	const int last = ( args.Argc() > 2 ) ? idMath::ClampInt( first, MAX_GENTITIES, atoi( args.Argv( 2 ) ) ) : Max( first, mapSpawnCount );

	unsigned int digest;
	CRC32_InitChecksum( digest );
	int count = 0;
	for( int i = first; i < last; i++ )
	{
		const idEntity* ent = gameLocal.entities[ i ];
		if( ent == NULL )
		{
			continue;
		}
		const int gen = gameLocal.spawnIds[ i ];
		gameLocal.Printf( "%5d %6d %-24s %s\n", i, gen, ent->GetClassname(), ent->name.c_str() );
		CRC32_UpdateChecksum( digest, &i, sizeof( i ) );
		CRC32_UpdateChecksum( digest, &gen, sizeof( gen ) );
		count++;
	}
	CRC32_FinishChecksum( digest );
	gameLocal.Printf( "listSpawnIds [%d, %d): %d entities, mapSpawnCount %d, digest %08x\n", first, last, count, mapSpawnCount, digest );
}
//puncho end

/*
===================
Cmd_ActiveEntityList_f
===================
*/
void Cmd_ActiveEntityList_f( const idCmdArgs& args )
{
	idEntity*	check;
	int			count;

	count = 0;

	gameLocal.Printf( "%-4s  %-20s %-20s %s\n", " Num", "EntityDef", "Class", "Name" );
	gameLocal.Printf( "--------------------------------------------------------------------\n" );
	for( check = gameLocal.activeEntities.Next(); check != NULL; check = check->activeNode.Next() )
	{
		char	dormant = check->fl.isDormant ? '-' : ' ';
		gameLocal.Printf( "%4i:%c%-20s %-20s %s\n", check->entityNumber, dormant, check->GetEntityDefName(), check->GetClassname(), check->name.c_str() );
		count++;
	}

	gameLocal.Printf( "...%d active entities\n", count );
}

//puncho start - P2b.2.1a
/*
===================
Cmd_ListEntityTable_f

listEntityTable [n | cell]: the hot table (d3xp/EntityHot.h): the latched switches, the live rows and their bits, the
active mirror, the spatial passes, the counters, the BSS bytes and sizeof( idEntity ); with n, that entity number's row;
with cell, every live row's cell group.
===================
*/
static void Cmd_ListEntityTable_f( const idCmdArgs& args )
{
	const idEntityHot& hot = gameLocal.entityHot;
	//puncho - P2b.2.1b: the cell group, a line per live row, then how many rows still hold the registration values
	if( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "cell" ) == 0 )
	{
		int live = 0;
		int unplaced = 0;
		for( int n = 0; n < MAX_GENTITIES; n++ )
		{
			const idEntity* ent = gameLocal.entities[ n ];
			if( ent == NULL )
			{
				continue;
			}
			const hotCell_t& row = hot.cell[ n ];
			gameLocal.Printf( "%5d %-24s cell %u home %u ord %d flags %d\n", n, ent->GetName(), row.cellId, row.homeCellId, row.cellOrdinal,
							  row.cellFlags );
			live++;
			if( row.cellId == CELL_ID_NONE && row.homeCellId == CELL_ID_NONE && row.cellOrdinal == CELL_ORDINAL_NONE && row.cellFlags == 0 )
			{
				unplaced++;
			}
		}
		gameLocal.Printf( "cell: %d live rows, %d unplaced (cell %u home %u ord %d flags 0)\n", live, unplaced, CELL_ID_NONE, CELL_ID_NONE,
						  CELL_ORDINAL_NONE );
		return;
	}
	if( args.Argc() > 1 )
	{
		const int n = atoi( args.Argv( 1 ) );
		if( n < 0 || n >= MAX_GENTITIES )
		{
			gameLocal.Printf( "listEntityTable: no entity number %s\n", args.Argv( 1 ) );
			return;
		}
		const idEntity* ent = gameLocal.entities[ n ];
		const hotThink_t& row = hot.think[ n ];
		const hotSpatial_t& spatial = hot.spatial[ n ];
		const hotCell_t& cellRow = hot.cell[ n ];	//puncho - P2b.2.1b
		gameLocal.Printf( "%5d %-24s thinkFlags %02x bits %02x tier %d moved %d active slot %d\n", n, ent != NULL ? ent->GetName() : "(empty)",
						  row.thinkFlags, row.bits, row.tier, hot.moved[ n ], hot.activeIndex[ n ] );
		gameLocal.Printf( "      spatial origin ( %s ) bounds ( %s ) ( %s ) tic %d\n", spatial.origin.ToString(), spatial.absBounds[0].ToString(),
						  spatial.absBounds[1].ToString(), spatial.tic );
		gameLocal.Printf( "      cell %u home %u ord %d flags %d\n", cellRow.cellId, cellRow.homeCellId, cellRow.cellOrdinal, cellRow.cellFlags );	//puncho - P2b.2.1b
		return;
	}

	int live = 0;
	int thinking = 0;
	int bits[HOT_BIT_COUNT] = { 0 };
	for( int n = 0; n < MAX_GENTITIES; n++ )
	{
		if( gameLocal.entities[ n ] == NULL )
		{
			continue;
		}
		live++;
		thinking += hot.think[ n ].thinkFlags != 0 ? 1 : 0;
		for( int b = 0; b < HOT_BIT_COUNT; b++ )
		{
			bits[b] += ( hot.think[ n ].bits >> b ) & 1;
		}
	}
	int tombstones = 0;
	for( int i = 0; i < hot.activeNum; i++ )
	{
		tombstones += hot.activeOrder[ i ] < 0 ? 1 : 0;
	}
	const double ticksPerUs = Sys_ClockTicksPerSecond() * 1e-6;
	const int bssBytes = sizeof( hot.think ) + sizeof( hot.spatial ) + sizeof( hot.moved ) + sizeof( hot.activeOrder ) + sizeof( hot.activeIndex )
						 + sizeof( hot.cell );	//puncho - P2b.2.1b

	gameLocal.Printf( "entityTable: g_entityTable %d walks %d dormancy %d phases %d verify %d (latched), mirror %s, %d spatial consumers\n", hot.tableOn, hot.walksOn, hot.dormancyOn, hot.phasesOn, hot.verifyOn,	//puncho - P2b.2.2a, P2b.2.2b-i, P2b.2.6
					  hot.activeMaintained ? "maintained" : "off", hot.spatialConsumers );
	gameLocal.Printf( "rows: %d live, %d thinking; dormancy %d shared %d phased %d skip %d cinematic %d timeGroup2 %d\n", live, thinking,
					  bits[0], bits[1], bits[2], bits[3], bits[4], bits[5] );
	gameLocal.Printf( "mirror: %d slots, %d live, %d tombstones, cursor %d; activeRebuilds %d, tombstoned %d, compactions %d\n", hot.activeNum,
					  hot.activeNum - tombstones, tombstones, hot.activeCursor, hot.activeRebuilds, hot.activeTombstones, hot.activeCompactions );
	gameLocal.Printf( "spatial: %d passes, %d rows, %.2f us a pass, %.1f ns a row; full refresh %d rows, %.1f ns a row\n", hot.spatialPasses,
					  hot.spatialRows, hot.spatialPasses > 0 ? hot.spatialTicks / ticksPerUs / hot.spatialPasses : 0.0,
					  hot.spatialRows > 0 ? hot.spatialTicks / ticksPerUs * 1000.0 / hot.spatialRows : 0.0, hot.spatialFullRows,
					  hot.spatialFullRows > 0 ? hot.spatialFullTicks / ticksPerUs * 1000.0 / hot.spatialFullRows : 0.0 );
	gameLocal.Printf( "counters: hotMismatch %d droppedWrites %d; walks: %d TG2 thinks, %d SharedThink calls; dormancy: %d sleepers skipped, %d unlifted\n", hot.hotMismatch, hot.droppedWrites,
					  hot.walkTG2Thinks, hot.walkSharedCalls, hot.sleepersSkipped, hot.dormancyUnlifted );	//puncho - P2b.2.2a, P2b.2.2b-i
	gameLocal.Printf( "memory: BSS %d bytes (%d a row of %d), entityHot %d bytes, sizeof( idEntity ) %d\n", bssBytes, bssBytes / MAX_GENTITIES,
					  MAX_GENTITIES, ( int )sizeof( idEntityHot ), ( int )sizeof( idEntity ) );
}
//puncho end

/*
===================
Cmd_ListSpawnArgs_f
===================
*/
void Cmd_ListSpawnArgs_f( const idCmdArgs& args )
{
	int i;
	idEntity* ent;

	ent = gameLocal.FindEntity( args.Argv( 1 ) );
	if( !ent )
	{
		gameLocal.Printf( "entity not found\n" );
		return;
	}

	for( i = 0; i < ent->spawnArgs.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = ent->spawnArgs.GetKeyVal( i );
		gameLocal.Printf( "\"%s\"  " S_COLOR_WHITE "\"%s\"\n", kv->GetKey().c_str(), kv->GetValue().c_str() );
	}
}

//puncho start - P2b.2.3b
/*
===================
Cmd_ListSchemaKeys_f

listSchemaKeys <class>: the rows of the class's chain that read a spawnArg (idGame::GetSchemaKeys: the root class
first, each class's in list order), with the key's FGD type, default and editor text.
===================
*/
static void Cmd_ListSchemaKeys_f( const idCmdArgs& args )
{
	static const char* const typeNames[] = { "none", "integer", "float", "bool", "string" };
	verify_array_size( typeNames, SCHEMA_KEY_STRING + 1 );

	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: listSchemaKeys <class>\n" );
		return;
	}
	idList<const schemaKey_t*> keys;
	if( !gameLocal.GetSchemaKeys( args.Argv( 1 ), keys ) )
	{
		gameLocal.Printf( "listSchemaKeys: no class %s\n", args.Argv( 1 ) );
		return;
	}
	int keyed = 0;
	for( int i = 0; i < keys.Num(); i++ )
	{
		const schemaKey_t& row = *keys[i];
		if( row.key == NULL )
		{
			continue;
		}
		gameLocal.Printf( "%-22s %-22s %-8s %-8s %s\n", row.field, row.key, typeNames[row.type], row.defaultValue != NULL ? va( "\"%s\"", row.defaultValue ) : "NODEF",
						  row.editor != NULL ? row.editor : "" );
		keyed++;
	}
	gameLocal.Printf( "listSchemaKeys: %s: %d keyed rows of %d\n", args.Argv( 1 ), keyed, keys.Num() );
}
//puncho end

/*
===================
Cmd_ReloadScript_f
===================
*/
void Cmd_ReloadScript_f( const idCmdArgs& args )
{
	// shutdown the map because entities may point to script objects
	gameLocal.MapShutdown();

	// recompile the scripts
	gameLocal.program.Startup( SCRIPT_DEFAULT );

	if( fileSystem->ReadFile( "doom_main.script", NULL ) > 0 )
	{
		gameLocal.program.CompileFile( "doom_main.script" );
		gameLocal.program.FinishCompilation();
	}

	// error out so that the user can rerun the scripts
	gameLocal.Error( "Exiting map to reload scripts" );
}

CONSOLE_COMMAND( reloadScript2, "Doesn't thow an error...  Use this when switching game modes", 0 )
{
	// shutdown the map because entities may point to script objects
	gameLocal.MapShutdown();

	// recompile the scripts
	gameLocal.program.Startup( SCRIPT_DEFAULT );

	if( fileSystem->ReadFile( "doom_main.script", NULL ) > 0 )
	{
		gameLocal.program.CompileFile( "doom_main.script" );
		gameLocal.program.FinishCompilation();
	}
}

// ---- TRACK J ( WP-J22 ): the census of WP-J22's gate 1, independent of the converter: what spawned, by the render light ----
/*
===================
relightCensus

Every spawned light by its render light: an emitter by emit_texture ( 0, 1, 2 ), and among 0 and 1 the spots, those whose texture
key names a blend ( glare ) or ambient material or a colour-only copy ( relight/ ); a fog light; else a texture light left. With
"list" each texture light left is named. Only the map's own lights are counted ( an entity of the map file by its name ); a light
another entity spawns ( a lantern's glow ) is counted apart, as "spawned". The last line is the map's relight merge and the merged
entities' CRC
===================
*/
CONSOLE_COMMAND( relightCensus, "relightCensus [list]: the spawned lights by emitter flag, emit_texture and kind, and the texture lights left ( WP-J22 )", 0 )
{
	const bool list = ( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "list" ) == 0 );
	int lights = 0, fog = 0, texture = 0, spot = 0, glare = 0, ambient = 0, copy = 0, spawned = 0, refused = 0, fogEmitter = 0, badTarget = 0;
	int emit[ EMT_COUNT ] = { 0 };
	// the map as it was loaded ( GetLevelMap would parse it again under today's g_relight: Neon's design read B3 )
	const idMapFile* levelMap = gameLocal.GetLoadedMap();
	for( int i = 0; i < MAX_GENTITIES; i++ )
	{
		const idEntity* ent = gameLocal.entities[ i ];
		if( ent == NULL || !ent->IsType( idLight::Type ) )
		{
			continue;
		}
		const renderLight_t& rl = static_cast<const idLight*>( ent )->GetRenderLight();
		if( levelMap == NULL || levelMap->FindEntity( ent->GetName() ) == NULL )
		{
			spawned++;
			if( list )
			{
				gameLocal.Printf( "relight census: spawned light '%s' %s, not the map's\n", ent->GetName(), ( rl.shader != NULL ) ? rl.shader->GetName() : "( no material )" );
			}
			continue;
		}
		lights++;
		const char* textureName = ent->spawnArgs.GetString( "texture", "lights/squarelight1" );
		const idMaterial* textureMaterial = declManager->FindMaterial( textureName, false );
		if( rl.shader == NULL )
		{
			// a light whose frustum keys are incomplete returns from the parse before its material ( "bad target info" )
			badTarget++;
			gameLocal.Printf( "relight census: light '%s' has no material ( bad target info )\n", ent->GetName() );
		}
		if( rl.emitter.enabled )
		{
			const int mode = idMath::ClampInt( 0, EMT_COUNT - 1, rl.emitter.textureMode );
			emit[ mode ]++;
			if( mode != ent->spawnArgs.GetInt( "emit_texture", "0" ) )
			{
				// EM_ResolveTextureMaterial took a fog, blend or ambient material back to 0
				refused++;
				gameLocal.Printf( "relight census: light '%s' asks emit_texture %d and draws at %d ( %s refused )\n", ent->GetName(), ent->spawnArgs.GetInt( "emit_texture", "0" ), mode, textureName );
			}
			if( textureMaterial != NULL && textureMaterial->IsFogLight() )
			{
				fogEmitter++;
				gameLocal.Printf( "relight census: light '%s' is an emitter with the fog material %s\n", ent->GetName(), textureName );
			}
			if( mode != EMT_PICTURE )
			{
				spot += ( rl.emitter.shape == EM_SPOT ) ? 1 : 0;
				if( textureMaterial != NULL && textureMaterial->IsBlendLight() )
				{
					glare++;
				}
				else if( textureMaterial != NULL && textureMaterial->IsAmbientLight() )
				{
					ambient++;
				}
				else if( mode == EMT_COLOR && rl.shader != NULL && idStr::Icmpn( rl.shader->GetName(), "relight/", 8 ) == 0 )
				{
					copy++;
				}
			}
		}
		else if( rl.shader != NULL && rl.shader->IsFogLight() )
		{
			fog++;
		}
		else
		{
			texture++;
			if( list )
			{
				gameLocal.Printf( "relight census: texture light '%s' %s\n", ent->GetName(), ( rl.shader != NULL ) ? rl.shader->GetName() : "( no material )" );
			}
		}
	}
	// the map's own lights that did not spawn ( a skill or variant inhibit, removed at the start )
	int inhibited = 0;
	if( levelMap != NULL )
	{
		for( int e = 1; e < levelMap->GetNumEntities(); e++ )
		{
			const idDict& epairs = levelMap->GetEntity( e )->epairs;
			const idDict* def = gameLocal.FindEntityDefDict( epairs.GetString( "classname" ), false );
			if( def == NULL || idStr::Icmp( def->GetString( "spawnclass" ), "idLight" ) != 0 )
			{
				continue;
			}
			if( gameLocal.FindEntity( epairs.GetString( "name" ) ) == NULL )
			{
				inhibited++;
				if( list )
				{
					gameLocal.Printf( "relight census: map light '%s' did not spawn\n", epairs.GetString( "name" ) );
				}
			}
		}
	}
	gameLocal.Printf( "relight census: map %s g_relight %d lights %d emit0 %d emit1 %d emit2 %d fog %d texture %d spot %d glare %d ambient %d copy %d spawned %d inhibited %d refused %d fogEmitter %d badTarget %d\n",
					  ( levelMap != NULL ) ? levelMap->GetName() : "none", cvarSystem->GetCVarBool( "g_relight" ) ? 1 : 0, lights, emit[ EMT_OWN ], emit[ EMT_COLOR ],
					  emit[ EMT_PICTURE ], fog, texture, spot, glare, ambient, copy, spawned, inhibited, refused, fogEmitter, badTarget );
	if( levelMap != NULL )
	{
		gameLocal.Printf( "relight census: merge relight merged %d skipped %d; entities %d crc %08x\n", levelMap->GetRelightMerged(), levelMap->GetRelightSkipped(),
						  levelMap->GetNumEntities(), levelMap->GetEntitiesCRC() );
	}
}
// ---- END TRACK J ----

/*
===================
Cmd_Script_f
===================
*/
void Cmd_Script_f( const idCmdArgs& args )
{
	const char* 	script;
	idStr			text;
	idStr			funcname;
	static int		funccount = 0;
	idThread* 		thread;
	const function_t* func;
	idEntity*		ent;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	sprintf( funcname, "ConsoleFunction_%d", funccount++ );

	script = args.Args();
	sprintf( text, "void %s() {%s;}\n", funcname.c_str(), script );
	if( gameLocal.program.CompileText( "console", text, true ) )
	{
		func = gameLocal.program.FindFunction( funcname );
		if( func )
		{
			// set all the entity names in case the user named one in the script that wasn't referenced in the default script
			for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
			{
				gameLocal.program.SetEntity( ent->name, ent );
			}

			thread = new idThread( func );
			thread->Start();
		}
	}
}

/*
==================
KillEntities

Kills all the entities of the given class in a level.
==================
*/
void KillEntities( const idCmdArgs& args, const idTypeInfo& superClass )
{
	idEntity*	ent;
	idStrList	ignore;
	const char* name;
	int			i;

	if( !gameLocal.GetLocalPlayer() || !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	for( i = 1; i < args.Argc(); i++ )
	{
		name = args.Argv( i );
		ignore.Append( name );
	}

	for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( ent->IsType( superClass ) )
		{
			for( i = 0; i < ignore.Num(); i++ )
			{
				if( ignore[ i ] == ent->name )
				{
					break;
				}
			}

			if( i >= ignore.Num() )
			{
				ent->PostEventMS( &EV_Remove, 0 );
			}
		}
	}
}

/*
==================
Cmd_KillMonsters_f

Kills all the monsters in a level.
==================
*/
void Cmd_KillMonsters_f( const idCmdArgs& args )
{
	KillEntities( args, idAI::Type );

	// kill any projectiles as well since they have pointers to the monster that created them
	KillEntities( args, idProjectile::Type );
}

/*
==================
Cmd_KillMovables_f

Kills all the moveables in a level.
==================
*/
void Cmd_KillMovables_f( const idCmdArgs& args )
{
	if( !gameLocal.GetLocalPlayer() || !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	KillEntities( args, idMoveable::Type );
}

/*
==================
Cmd_KillRagdolls_f

Kills all the ragdolls in a level.
==================
*/
void Cmd_KillRagdolls_f( const idCmdArgs& args )
{
	if( !gameLocal.GetLocalPlayer() || !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	KillEntities( args, idAFEntity_Generic::Type );
	KillEntities( args, idAFEntity_WithAttachedHead::Type );
}

/*
==================
GiveToPlayer

Give items to a player: give's body over its player, so giveClient shares it (P2b.0.1e); args as give's, the item in argv 1
==================
*/
static void GiveToPlayer( idPlayer* player, const idCmdArgs& args )	//puncho - P2b.0.1e
{
	const char* name;
	int			i;
	bool		give_all;

	name = args.Argv( 1 );

	if( idStr::Icmp( name, "all" ) == 0 )
	{
		give_all = true;
	}
	else
	{
		give_all = false;
	}

	if( give_all || ( idStr::Cmpn( name, "weapon", 6 ) == 0 ) )
	{
		if( gameLocal.world->spawnArgs.GetBool( "no_Weapons" ) )
		{
			gameLocal.world->spawnArgs.SetBool( "no_Weapons", false );
			for( i = 0; i < gameLocal.numClients; i++ )
			{
				if( gameLocal.entities[ i ] )
				{
					gameLocal.entities[ i ]->PostEventSec( &EV_Player_SelectWeapon, 0.5f, gameLocal.entities[ i ]->spawnArgs.GetString( "def_weapon1" ) );
				}
			}
		}
	}

	if( ( idStr::Cmpn( name, "weapon_", 7 ) == 0 ) || ( idStr::Cmpn( name, "item_", 5 ) == 0 ) || ( idStr::Cmpn( name, "ammo_", 5 ) == 0 ) )
	{
		player->GiveItem( name );
		return;
	}

	if( give_all || idStr::Icmp( name, "health" ) == 0 )
	{
		player->health = player->inventory.maxHealth;
		if( !give_all )
		{
			return;
		}
	}

	if( give_all || idStr::Icmp( name, "weapons" ) == 0 )
	{
		player->inventory.weapons = ( int )( BIT( MAX_WEAPONS ) - 1 );
		player->CacheWeapons();

		if( !give_all )
		{
			return;
		}
	}

	if( give_all || idStr::Icmp( name, "ammo" ) == 0 )
	{
		for( i = 0 ; i < AMMO_NUMTYPES; i++ )
		{
			player->inventory.SetInventoryAmmoForType( i, player->inventory.MaxAmmoForAmmoClass( player, idWeapon::GetAmmoNameForNum( ( ammo_t )i ) ) );
		}
		if( !give_all )
		{
			return;
		}
	}

	if( give_all || idStr::Icmp( name, "armor" ) == 0 )
	{
		player->inventory.armor = player->inventory.maxarmor;
		if( !give_all )
		{
			return;
		}
	}

	if( idStr::Icmp( name, "berserk" ) == 0 )
	{
		player->GivePowerUp( BERSERK, SEC2MS( 30.0f ), ITEM_GIVE_FEEDBACK | ITEM_GIVE_UPDATE_STATE );
		return;
	}

	if( idStr::Icmp( name, "invis" ) == 0 )
	{
		player->GivePowerUp( INVISIBILITY, SEC2MS( 30.0f ), ITEM_GIVE_FEEDBACK | ITEM_GIVE_UPDATE_STATE );
		return;
	}

	if( idStr::Icmp( name, "invulnerability" ) == 0 )
	{
		if( args.Argc() > 2 )
		{
			player->GivePowerUp( INVULNERABILITY, atoi( args.Argv( 2 ) ), ITEM_GIVE_FEEDBACK | ITEM_GIVE_UPDATE_STATE );
		}
		else
		{
			player->GivePowerUp( INVULNERABILITY, 30000, ITEM_GIVE_FEEDBACK | ITEM_GIVE_UPDATE_STATE );
		}
		return;
	}

	if( idStr::Icmp( name, "helltime" ) == 0 )
	{
		if( args.Argc() > 2 )
		{
			player->GivePowerUp( HELLTIME, atoi( args.Argv( 2 ) ), ITEM_GIVE_FEEDBACK | ITEM_GIVE_UPDATE_STATE );
		}
		else
		{
			player->GivePowerUp( HELLTIME, 30000, ITEM_GIVE_FEEDBACK | ITEM_GIVE_UPDATE_STATE );
		}
		return;
	}

	if( idStr::Icmp( name, "envirosuit" ) == 0 )
	{
		if( args.Argc() > 2 )
		{
			player->GivePowerUp( ENVIROSUIT, atoi( args.Argv( 2 ) ), ITEM_GIVE_FEEDBACK | ITEM_GIVE_UPDATE_STATE );
		}
		else
		{
			player->GivePowerUp( ENVIROSUIT, 30000, ITEM_GIVE_FEEDBACK | ITEM_GIVE_UPDATE_STATE );
		}
		return;
	}
	if( idStr::Icmp( name, "pda" ) == 0 )
	{
		if( args.Argc() == 2 )
		{
			player->GivePDA( NULL, NULL );
		}
		else if( idStr::Icmp( args.Argv( 2 ), "all" ) == 0 )
		{
			// Give the personal PDA first
			player->GivePDA( NULL, NULL );
			for( int i = 0; i < declManager->GetNumDecls( DECL_PDA ); i++ )
			{
				player->GivePDA( static_cast<const idDeclPDA*>( declManager->DeclByIndex( DECL_PDA, i ) ), NULL );
			}
		}
		else
		{
			const idDeclPDA* pda = static_cast<const idDeclPDA*>( declManager->FindType( DECL_PDA, args.Argv( 2 ), false ) );
			if( pda == NULL )
			{
				gameLocal.Printf( "Unknown PDA %s\n", args.Argv( 2 ) );
			}
			else
			{
				player->GivePDA( pda, NULL );
			}
		}
		return;
	}

	if( idStr::Icmp( name, "video" ) == 0 )
	{
		const idDeclVideo* video = static_cast<const idDeclVideo*>( declManager->FindType( DECL_VIDEO, args.Argv( 2 ), false ) );
		if( video == NULL )
		{
			gameLocal.Printf( "Unknown video %s\n", args.Argv( 2 ) );
		}
		else
		{
			player->GiveVideo( video, NULL );
		}
		return;
	}

	if( !give_all && !player->Give( args.Argv( 1 ), args.Argv( 2 ), ITEM_GIVE_FEEDBACK | ITEM_GIVE_UPDATE_STATE ) )
	{
		gameLocal.Printf( "unknown item\n" );
	}
}

//puncho start - P2b.0.1e: give on the local player and giveClient on any, one body
/*
==================
Cmd_Give_f

Give items to the local player
==================
*/
void Cmd_Give_f( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}
	GiveToPlayer( player, args );
}

/*
==================
Cmd_Give_Complete_f
==================
*/
static void Cmd_Give_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex == 1 )
	{
		struct giveKeyword_t
		{
			const char*	name;
			const char*	badge;
			const char*	description;
		};
		static const giveKeyword_t giveKeywords[] =
		{
			{ "all",				"[ALL]",		"full health, armor, all weapons and ammo" },
			{ "health",				"[ITEM]",		"restore health to maximum" },
			{ "weapons",			"[ITEM]",		"give all weapons" },
			{ "ammo",				"[ITEM]",		"fill all ammo types to maximum" },
			{ "armor",				"[ITEM]",		"restore armor to maximum" },
			{ "berserk",			"[POWERUP]",	"berserk powerup (30s)" },
			{ "invis",				"[POWERUP]",	"invisibility powerup (30s)" },
			{ "invulnerability",	"[POWERUP]",	"invulnerability powerup [ms]" },
			{ "helltime",			"[POWERUP]",	"helltime powerup [ms]" },
			{ "envirosuit",			"[POWERUP]",	"envirosuit powerup [ms]" },
			{ "pda",				"[ITEM]",		"give personal PDA, all, or <pda>" },
			{ "video",				"[ITEM]",		"give video disc <video>" }
		};
		const int numKeywords = static_cast<int>( sizeof( giveKeywords ) / sizeof( giveKeywords[0] ) );
		for( int i = 0; i < numKeywords; i++ )
		{
			out.AddCandidate( giveKeywords[i].name, giveKeywords[i].badge, giveKeywords[i].description );
		}

		if( declManager != NULL )
		{
			const int numDefs = declManager->GetNumDecls( DECL_ENTITYDEF );
			for( int i = 0; i < numDefs; i++ )
			{
				const char* name = declManager->GetDeclNameByIndex( DECL_ENTITYDEF, i );
				if( name == NULL || name[0] == '\0' )
				{
					continue;
				}
				if( idStr::Icmpn( name, "weapon_", 7 ) == 0 || idStr::Icmpn( name, "ammo_", 5 ) == 0 || idStr::Icmpn( name, "item_", 5 ) == 0 )
				{
					out.AddCandidate( name, "[DEF]" );
				}
			}
		}
	}
	else if( ctx.argIndex == 2 )
	{
		const char* arg1 = ctx.args.Argv( 1 );
		if( idStr::Icmp( arg1, "pda" ) == 0 )
		{
			out.AddCandidate( "all", "[ALL]", "give all PDAs" );
			if( declManager != NULL )
			{
				const int numPDAs = declManager->GetNumDecls( DECL_PDA );
				for( int i = 0; i < numPDAs; i++ )
				{
					const char* name = declManager->GetDeclNameByIndex( DECL_PDA, i );
					if( name != NULL && name[0] != '\0' )
					{
						out.AddCandidate( name, "[PDA]" );
					}
				}
			}
		}
		else if( idStr::Icmp( arg1, "video" ) == 0 )
		{
			if( declManager != NULL )
			{
				const int numVideos = declManager->GetNumDecls( DECL_VIDEO );
				for( int i = 0; i < numVideos; i++ )
				{
					const char* name = declManager->GetDeclNameByIndex( DECL_VIDEO, i );
					if( name != NULL && name[0] != '\0' )
					{
						out.AddCandidate( name, "[VIDEO]" );
					}
				}
			}
		}
	}
}

#if !defined( ID_RETAIL )
/*
==================
Cmd_GiveClient_f

giveClient <clientNum> <item> ...: give for any player, run on the host (P2b.0.1e, G-STORM). give acts on the local
player of the process that runs it, and a client's inventory is overwritten by the host's snapshot, so a host arms a
joiner with this; the weapons line is the host-side read of what it now holds
==================
*/
static void Cmd_GiveClient_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 )
	{
		gameLocal.Printf( "usage: giveClient <clientNum> <item> ...\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	const int clientNum = idStr::IsNumeric( args.Argv( 1 ) ) ? atoi( args.Argv( 1 ) ) : -1;
	idEntity* ent = ( clientNum >= 0 && clientNum < MAX_CLIENTS ) ? gameLocal.entities[ clientNum ] : NULL;
	if( ent == NULL || !ent->IsType( idPlayer::Type ) || static_cast< idPlayer* >( ent )->health <= 0 )
	{
		gameLocal.Printf( "giveClient: no player %s\n", args.Argv( 1 ) );
		return;
	}
	idPlayer* player = static_cast< idPlayer* >( ent );

	// shift by one: the client number lands in argv 0, which the body ignores, and the item in argv 1 as give's does
	idCmdArgs giveArgs;
	for( int i = 1; i < args.Argc(); i++ )
	{
		giveArgs.AppendArg( args.Argv( i ) );
	}
	GiveToPlayer( player, giveArgs );
	gameLocal.Printf( "giveClient %d %s: weapons 0x%08x health %d\n", clientNum, args.Argv( 2 ), player->inventory.weapons, player->health );
}

/*
==================
Cmd_GiveClient_Complete_f
==================
*/
static void Cmd_GiveClient_Complete_f( const cmdCompletionContext_t& ctx, idCmdCompletionList& out )
{
	if( ctx.argIndex < 2 )
	{
		return;
	}

	const char* argvPtrs[64];
	int count = 0;
	argvPtrs[count++] = "give";
	const int srcArgc = ctx.args.Argc();
	for( int i = 2; i < srcArgc && count < 64; i++ )
	{
		argvPtrs[count++] = ctx.args.Argv( i );
	}

	idCmdArgs shiftedArgs;
	shiftedArgs.SetArgs( count, argvPtrs );
	const cmdCompletionContext_t shiftedCtx = { shiftedArgs, ctx.argIndex - 1, ctx.prefix };
	Cmd_Give_Complete_f( shiftedCtx, out );
}
#endif
//puncho end

/*
==================
Cmd_CenterView_f

Centers the players pitch
==================
*/
void Cmd_CenterView_f( const idCmdArgs& args )
{
	idPlayer*	player;
	idAngles	ang;

	player = gameLocal.GetLocalPlayer();
	if( !player )
	{
		return;
	}

	ang = player->viewAngles;
	ang.pitch = 0.0f;
	player->SetViewAngles( ang );
}

/*
==================
Cmd_God_f

Sets client to godmode

argv(0) god
==================
*/
void Cmd_God_f( const idCmdArgs& args )
{
	const char*		msg;
	idPlayer*	player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( player->godmode )
	{
		player->godmode = false;
		msg = "godmode OFF\n";
	}
	else
	{
		player->godmode = true;
		msg = "godmode ON\n";
	}

	gameLocal.Printf( "%s", msg );
}

/*
==================
Cmd_Notarget_f

Sets client to notarget

argv(0) notarget
==================
*/
void Cmd_Notarget_f( const idCmdArgs& args )
{
	const char*		msg;
	idPlayer*	player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( player->fl.notarget )
	{
		player->fl.notarget = false;
		msg = "notarget OFF\n";
	}
	else
	{
		player->fl.notarget = true;
		msg = "notarget ON\n";
	}

	gameLocal.Printf( "%s", msg );
}

/*
==================
Cmd_Noclip_f

argv(0) noclip
==================
*/
void Cmd_Noclip_f( const idCmdArgs& args )
{
	const char*		msg;
	idPlayer*	player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( player->noclip )
	{
		msg = "noclip OFF\n";
	}
	else
	{
		msg = "noclip ON\n";
	}
	player->noclip = !player->noclip;

	gameLocal.Printf( "%s", msg );
}

/*
=================
Cmd_PlayerModel_f
=================
*/
void Cmd_PlayerModel_f( const idCmdArgs& args )
{
	idPlayer*	player;
	const char* name;
	idVec3		pos;
	idAngles	ang;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: playerModel <modelname>\n" );
		return;
	}

	name = args.Argv( 1 );
	player->spawnArgs.Set( "model", name );

	pos = player->GetPhysics()->GetOrigin();
	ang = player->viewAngles;
	player->SpawnToPoint( pos, ang );
}

/*
==================
Cmd_Say
==================
*/
static void Cmd_Say( bool team, const idCmdArgs& args )
{
	const char* cmd = team ? "sayTeam" : "say" ;

	if( !common->IsMultiplayer() )
	{
		gameLocal.Printf( "%s can only be used in a multiplayer game\n", cmd );
		return;
	}

	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: %s <text>\n", cmd );
		return;
	}

	idStr text = args.Args();
	if( text.Length() == 0 )
	{
		return;
	}

	if( text[ text.Length() - 1 ] == '\n' )
	{
		text[ text.Length() - 1 ] = '\0';
	}
	const char* name = "player";

	// "server" will only appear on a dedicated server
	if( common->IsServer() && gameLocal.GetLocalClientNum() == -1 )
	{
		name = "server";
	}
	else
	{
		name = session->GetActingGameStateLobbyBase().GetLobbyUserName( gameLocal.lobbyUserIDs[ gameLocal.GetLocalClientNum() ] );

		// Append the player's location to team chat messages in CTF
		idPlayer* player = static_cast<idPlayer*>( gameLocal.entities[ gameLocal.GetLocalClientNum() ] );
		if( gameLocal.mpGame.IsGametypeFlagBased() && team && player )
		{
			idLocationEntity* locationEntity = gameLocal.LocationForPoint( player->GetEyePosition() );

			if( locationEntity )
			{
				idStr temp = "[";
				temp += locationEntity->GetLocation();
				temp += "] ";
				temp += text;
				text = temp;
			}

		}
	}

	if( common->IsClient() )
	{
		idBitMsg	outMsg;
		byte		msgBuf[ 256 ];
		outMsg.InitWrite( msgBuf, sizeof( msgBuf ) );
		outMsg.WriteString( name );
		outMsg.WriteString( text, -1, false );
		session->GetActingGameStateLobbyBase().SendReliableToHost( team ? GAME_RELIABLE_MESSAGE_TCHAT : GAME_RELIABLE_MESSAGE_CHAT, outMsg );
	}
	else
	{
		gameLocal.mpGame.ProcessChatMessage( gameLocal.GetLocalClientNum(), team, name, text, NULL );
	}
}

/*
==================
Cmd_Say_f
==================
*/
static void Cmd_Say_f( const idCmdArgs& args )
{
	Cmd_Say( false, args );
}

/*
==================
Cmd_SayTeam_f
==================
*/
static void Cmd_SayTeam_f( const idCmdArgs& args )
{
	Cmd_Say( true, args );
}

/*
==================
Cmd_AddChatLine_f
==================
*/
static void Cmd_AddChatLine_f( const idCmdArgs& args )
{
	gameLocal.mpGame.AddChatLine( args.Argv( 1 ) );
}

/*
==================
Cmd_GetViewpos_f
==================
*/
void Cmd_GetViewpos_f( const idCmdArgs& args )
{
	idPlayer*	player;
	idVec3		origin;
	idMat3		axis;

	player = gameLocal.GetLocalPlayer();
	if( !player )
	{
		return;
	}

	const renderView_t* view = player->GetRenderView();
	if( view )
	{
		gameLocal.Printf( "(%s) %.1f\n", view->vieworg.ToString(), view->viewaxis[0].ToYaw() );
	}
	else
	{
		player->GetViewPos( origin, axis );
		gameLocal.Printf( "(%s) %.1f\n", origin.ToString(), axis[0].ToYaw() );
	}
}

/*
=================
Cmd_SetViewpos_f
=================
*/
static void Cmd_ListBudgets_f( const idCmdArgs& args )
{
	gameLocal.ListBudgets( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "order" ) == 0 );	//puncho - P2b.1.3
}

static void Cmd_ListMapStatics_f( const idCmdArgs& args )
{
	gameLocal.ListMapStatics();
}

static void Cmd_SaveTestView_f( const idCmdArgs& args )
{
	cvarSystem->SetCVarString( "g_testSpawnView", "" );
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( common->IsMultiplayer() || player == NULL )
	{
		gameLocal.Printf( "saveTestView: no single-player view; testmap uses its start\n" );
		return;
	}
	if( !cvarSystem->GetCVarBool( "developer" ) && !gameLocal.CheatsOk() )
	{
		return;
	}
	const idVec3& origin = player->GetPhysics()->GetOrigin();
	idStr view;
	view.Format( "%.9g %.9g %.9g %.9g %.9g", origin.x, origin.y, origin.z, player->viewAngles.yaw, player->viewAngles.pitch );
	cvarSystem->SetCVarString( "g_testSpawnView", view );
	gameLocal.Printf( "testmap saved view %s\n", view.c_str() );
}

void Cmd_SetViewpos_f( const idCmdArgs& args )
{
	idVec3		origin;
	idAngles	angles;
	int			i;
	idPlayer*	player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( ( args.Argc() != 4 ) && ( args.Argc() != 5 ) && ( args.Argc() != 6 ) )		// TRACK M ( WP-B1 ): an optional pitch, for the fog's gates
	{
		gameLocal.Printf( "usage: setviewpos <x> <y> <z> <yaw> [pitch]\n" );
		return;
	}

	angles.Zero();
	if( args.Argc() >= 5 )
	{
		angles.yaw = atof( args.Argv( 4 ) );
	}
	if( args.Argc() == 6 )
	{
		angles.pitch = atof( args.Argv( 5 ) );		// TRACK M ( WP-B1 ): down is positive
	}

	for( i = 0 ; i < 3 ; i++ )
	{
		origin[i] = atof( args.Argv( i + 1 ) );
	}
	origin.z -= pm_normalviewheight.GetFloat() - 0.25f;

	player->Teleport( origin, angles, NULL );
}

/*
=================
Cmd_Teleport_f
=================
*/
void Cmd_Teleport_f( const idCmdArgs& args )
{
	idVec3		origin;
	idAngles	angles;
	idPlayer*	player;
	idEntity*	ent;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() != 2 )
	{
		gameLocal.Printf( "usage: teleport <name of entity to teleport to>\n" );
		return;
	}

	ent = gameLocal.FindEntity( args.Argv( 1 ) );
	if( !ent )
	{
		gameLocal.Printf( "entity not found\n" );
		return;
	}

	angles.Zero();
	angles.yaw = ent->GetPhysics()->GetAxis()[ 0 ].ToYaw();
	origin = ent->GetPhysics()->GetOrigin();

	player->Teleport( origin, angles, ent );
}

/*
=================
Cmd_Trigger_f
=================
*/
void Cmd_Trigger_f( const idCmdArgs& args )
{
	idVec3		origin;
	idAngles	angles;
	idPlayer*	player;
	idEntity*	ent;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() != 2 )
	{
		gameLocal.Printf( "usage: trigger <name of entity to trigger>\n" );
		return;
	}

	ent = gameLocal.FindEntity( args.Argv( 1 ) );
	if( !ent )
	{
		gameLocal.Printf( "entity not found\n" );
		return;
	}

	ent->Signal( SIG_TRIGGER );
	ent->ProcessEvent( &EV_Activate, player );
	ent->TriggerGuis();
}

/*
===================
Cmd_Spawn_f
===================
*/
void Cmd_Spawn_f( const idCmdArgs& args )
{
	const char* key, *value;
	int			i;
	float		yaw;
	idVec3		org;
	idPlayer*	player;
	idDict		dict;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	if( args.Argc() & 1 )  	// must always have an even number of arguments
	{
		gameLocal.Printf( "usage: spawn classname [key/value pairs]\n" );
		return;
	}

	yaw = player->viewAngles.yaw;

	value = args.Argv( 1 );
	dict.Set( "classname", value );
	dict.Set( "angle", va( "%f", yaw + 180 ) );

	org = player->GetPhysics()->GetOrigin() + idAngles( 0, yaw, 0 ).ToForward() * 80 + idVec3( 0, 0, 1 );

	// RB: put env_probes a bit higher
	if( idStr::Icmp( value, "env_probe" ) == 0 )
	{
		//org.z = 64;
		org.SnapInt();

		idStr name = gameEdit->GetUniqueEntityName( "env_probe_ingame_placed" );
		dict.Set( "name", name );
	}

	dict.Set( "origin", org.ToString() );

	if( idStr::Icmp( value, "light" ) == 0 )
	{
		dict.Set( "_color", "6 6 6" );
	}

	for( i = 2; i < args.Argc() - 1; i += 2 )
	{

		key = args.Argv( i );
		value = args.Argv( i + 1 );

		dict.Set( key, value );
	}

	gameLocal.SpawnEntityDef( dict );
}

//puncho start - ai-harness (plans/ai-harness/00-PLAN.md §5 WP-H5, measure-plan §2.7): the scale knob for the
// harness. Host only, cheats required; the entity walk is over gameLocal.entities[0 .. num_entities).

/*
===================
Cmd_AISpawnMinions_f

ai_spawnMinions <count> [classname] [spacing] [team]: a square grid of idAI starting 128 units in front
of the player and centred on the view direction, each dropped onto the floor and facing the player,
named minion_<n> after the highest existing one, neverDormant so they think outside the PVS.
===================
*/
void Cmd_AISpawnMinions_f( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( common->IsClient() )
	{
		gameLocal.Printf( "ai_spawnMinions: host only\n" );
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: ai_spawnMinions <count> [classname] [spacing] [team]\n" );
		return;
	}

	int count = atoi( args.Argv( 1 ) );
	const char* classname = ( args.Argc() > 2 ) ? args.Argv( 2 ) : "monster_zombie_maint";
	const float spacing = ( args.Argc() > 3 ) ? atof( args.Argv( 3 ) ) : 72.0f;
	const int team = ( args.Argc() > 4 ) ? atoi( args.Argv( 4 ) ) : 0;
	const int freeSlots = MAX_GENTITIES - gameLocal.num_entities;
	if( count > freeSlots )
	{
		count = freeSlots;
	}
	if( count < 1 )
	{
		gameLocal.Printf( "ai_spawnMinions: count must be at least 1, or no free entities\n" );
		return;
	}

	// a minion off the AAS fails PathToGoal every tic and wanders, polluting pathFailed: only spawn on a
	// reachable walk area of the def's own AAS
	const idDeclEntityDef* def = gameLocal.FindEntityDef( classname, false );
	if( def == NULL )
	{
		gameLocal.Printf( "ai_spawnMinions: unknown entityDef '%s'\n", classname );
		return;
	}
	const idAAS* aas = gameLocal.GetAAS( def->dict.GetString( "use_aas" ) );
	if( aas == NULL )
	{
		gameLocal.Printf( "ai_spawnMinions: no AAS '%s' for '%s' on this map\n", def->dict.GetString( "use_aas" ), classname );
		return;
	}

	// continue the numbering after the highest existing minion_<n>
	int next = 1;
	for( int i = 0; i < gameLocal.num_entities; i++ )
	{
		const idEntity* ent = gameLocal.entities[i];
		if( ent != NULL && ent->name.Cmpn( "minion_", 7 ) == 0 )
		{
			const int n = atoi( ent->name.c_str() + 7 );
			if( n >= next )
			{
				next = n + 1;
			}
		}
	}

	// ceil( sqrt( count ) ) per row; rows go away from the player
	int perRow = ( int )idMath::Sqrt( ( float )count );
	if( perRow * perRow < count )
	{
		perRow++;
	}
	const float yaw = player->viewAngles.yaw;
	const idVec3 forward = idAngles( 0.0f, yaw, 0.0f ).ToForward();
	const idVec3 right = idAngles( 0.0f, yaw - 90.0f, 0.0f ).ToForward();
	const idVec3 playerOrg = player->GetPhysics()->GetOrigin();
	const float halfWidth = 0.5f * ( perRow - 1 ) * spacing;

	int spawned = 0;
	int unplaced = 0;
	for( int i = 0; i < count; i++ )
	{
		const int row = i / perRow;
		const int col = i % perRow;
		idVec3 org = playerOrg + forward * ( 128.0f + row * spacing ) + right * ( col * spacing - halfWidth );

		// one downward trace from 64 above the player's z puts the minion on the floor; a slot over nothing, one
		// that starts in solid, or one outside the AAS is skipped
		trace_t tr;
		const idVec3 top( org.x, org.y, playerOrg.z + 64.0f );
		const idVec3 bottom( org.x, org.y, playerOrg.z - 1024.0f );
		gameLocal.clip.TracePoint( tr, top, bottom, MASK_MONSTERSOLID, player );
		if( tr.fraction >= 1.0f || tr.fraction <= 0.0f )
		{
			unplaced++;
			continue;
		}
		org = tr.endpos;
		if( aas->PointReachableAreaNum( org, aas->GetSettings()->boundingBoxes[0], AREA_REACHABLE_WALK ) == 0 )
		{
			unplaced++;
			continue;
		}

		idDict dict;
		dict.Set( "classname", classname );
		dict.Set( "origin", org.ToString() );
		dict.Set( "angle", va( "%f", ( playerOrg - org ).ToYaw() ) );
		dict.Set( "name", va( "minion_%d", next ) );
		dict.Set( "team", va( "%d", team ) );
		dict.Set( "neverDormant", "1" );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( dict, &ent ) || ent == NULL )
		{
			unplaced++;
			continue;
		}
		// activate it now, as the trigger command does: monster_base::wake_on_enemy() disallows movement until
		// AI_ACTIVATED, and a flag already set when the script reaches it skips that wait, so a team-0 minion
		// with no enemy takes a later ai_moveMinions order (give it a few seconds: state_Idle stops any move on
		// entry). For a team other than the player's, EV_Activate also sets the player as the enemy at once
		// (ReactionTo returns ATTACK_ON_ACTIVATE), which is what a hostile spawn wants
		ent->ProcessEvent( &EV_Activate, player );
		next++;
		spawned++;
	}
	gameLocal.Printf( "ai_spawnMinions: %d spawned, %d could not be placed\n", spawned, unplaced );
}

/*
===================
Cmd_AIMoveMinions_f

ai_moveMinions [aim | here | x y z]: every minion_* gets the moveToPosition event the scripts use, to the
point the player looks at (default), the player's origin, or the given point.
===================
*/
void Cmd_AIMoveMinions_f( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( common->IsClient() )
	{
		gameLocal.Printf( "ai_moveMinions: host only\n" );
		return;
	}

	idVec3 pos;
	if( args.Argc() >= 4 )
	{
		pos.Set( atof( args.Argv( 1 ) ), atof( args.Argv( 2 ) ), atof( args.Argv( 3 ) ) );
	}
	else if( args.Argc() >= 2 && idStr::Icmp( args.Argv( 1 ), "here" ) == 0 )
	{
		pos = player->GetPhysics()->GetOrigin();
	}
	else
	{
		// the point the player looks at, 8192 units along the view
		trace_t tr;
		const idVec3 start = player->GetEyePosition();
		const idVec3 end = start + player->viewAngles.ToForward() * 8192.0f;
		gameLocal.clip.TracePoint( tr, start, end, MASK_SOLID, player );
		pos = tr.endpos;
	}

	int moved = 0;
	for( int i = 0; i < gameLocal.num_entities; i++ )
	{
		idEntity* ent = gameLocal.entities[i];
		if( ent == NULL || !ent->IsType( idAI::Type ) || ent->name.Cmpn( "minion_", 7 ) != 0 )
		{
			continue;
		}
		// posted, not processed: a console command runs between frames where the census is already closed, so
		// the order is served in the next tic's ServiceEvents and its path calls land in that tic's CSV row
		ent->PostEventMS( &AI_MoveToPosition, 0, pos );
		moved++;
	}
	gameLocal.Printf( "ai_moveMinions: %d ordered to %s\n", moved, pos.ToString() );
}

/*
===================
Cmd_AIKillMinions_f

ai_killMinions: removes every minion_*
===================
*/
void Cmd_AIKillMinions_f( const idCmdArgs& args )
{
	if( !gameLocal.GetLocalPlayer() || !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( common->IsClient() )
	{
		gameLocal.Printf( "ai_killMinions: host only\n" );
		return;
	}

	int removed = 0;
	for( int i = 0; i < gameLocal.num_entities; i++ )
	{
		idEntity* ent = gameLocal.entities[i];
		if( ent == NULL || !ent->IsType( idAI::Type ) || ent->name.Cmpn( "minion_", 7 ) != 0 )
		{
			continue;
		}
		// deleted now, as the remove command does, so "ai_killMinions; ai_spawnMinions N" in one frame numbers
		// from minion_1 again (a posted remove would leave a gap the map script's loops stop at)
		delete ent;
		removed++;
	}
	gameLocal.Printf( "ai_killMinions: %d removed\n", removed );
}
//puncho end

/*
==================
Cmd_Damage_f

Damages the specified entity
==================
*/
void Cmd_Damage_f( const idCmdArgs& args )
{
	if( !gameLocal.GetLocalPlayer() || !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( args.Argc() != 3 )
	{
		gameLocal.Printf( "usage: damage <name of entity to damage> <damage>\n" );
		return;
	}

	idEntity* ent = gameLocal.FindEntity( args.Argv( 1 ) );
	if( !ent )
	{
		gameLocal.Printf( "entity not found\n" );
		return;
	}

	ent->Damage( gameLocal.world, gameLocal.world, idVec3( 0, 0, 1 ), "damage_moverCrush", atoi( args.Argv( 2 ) ), INVALID_JOINT );
}


/*
==================
Cmd_Remove_f

Removes the specified entity
==================
*/
void Cmd_Remove_f( const idCmdArgs& args )
{
	if( !gameLocal.GetLocalPlayer() || !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( args.Argc() != 2 )
	{
		gameLocal.Printf( "usage: remove <name of entity to remove>\n" );
		return;
	}

	idEntity* ent = gameLocal.FindEntity( args.Argv( 1 ) );
	if( !ent )
	{
		gameLocal.Printf( "entity not found\n" );
		return;
	}

	delete ent;
}

/*
===================
Cmd_TestLight_f
===================
*/
void Cmd_TestLight_f( const idCmdArgs& args )
{
	int			i;
	idStr		filename;
	const char* key = NULL, *value = NULL;
	idStr		name;
	idPlayer* 	player = NULL;
	idDict		dict;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	renderView_t*	rv = player->GetRenderView();

	float fov = tan( idMath::M_DEG2RAD * rv->fov_x / 2 );


	dict.SetMatrix( "rotation", mat3_default );
	dict.SetVector( "origin", rv->vieworg );
	dict.SetVector( "light_target", rv->viewaxis[0] );
	dict.SetVector( "light_right", rv->viewaxis[1] * -fov );
	dict.SetVector( "light_up", rv->viewaxis[2] * fov );
	dict.SetVector( "light_start", rv->viewaxis[0] * 16 );
	dict.SetVector( "light_end", rv->viewaxis[0] * 1000 );

	if( args.Argc() >= 2 )
	{
		value = args.Argv( 1 );
		filename = args.Argv( 1 );
		filename.DefaultFileExtension( ".tga" );
		dict.Set( "texture", filename );
	}

	dict.Set( "classname", "light" );
	dict.Set( "_color", "6 6 6" );
	for( i = 2; i < args.Argc() - 1; i += 2 )
	{

		key = args.Argv( i );
		value = args.Argv( i + 1 );

		dict.Set( key, value );
	}

	for( i = 0; i < MAX_GENTITIES; i++ )
	{
		name = va( "spawned_light_%d", i );		// not just light_, or it might pick up a prelight shadow
		if( !gameLocal.FindEntity( name ) )
		{
			break;
		}
	}
	dict.Set( "name", name );

	gameLocal.SpawnEntityDef( dict );

	gameLocal.Printf( "Created new light\n" );
}

/*
===================
Cmd_TestPointLight_f
===================
*/
void Cmd_TestPointLight_f( const idCmdArgs& args )
{
	const char* key = NULL, *value = NULL;
	idStr		name;
	int			i;
	idPlayer*	player = NULL;
	idDict		dict;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	dict.SetVector( "origin", player->GetRenderView()->vieworg );

	if( args.Argc() >= 2 )
	{
		value = args.Argv( 1 );
		dict.Set( "light", value );
	}
	else
	{
		dict.Set( "light", "300" );
	}

	dict.Set( "classname", "light" );
	dict.Set( "_color", "6 6 6" );
	for( i = 2; i < args.Argc() - 1; i += 2 )
	{

		key = args.Argv( i );
		value = args.Argv( i + 1 );

		dict.Set( key, value );
	}

	for( i = 0; i < MAX_GENTITIES; i++ )
	{
		name = va( "light_%d", i );
		if( !gameLocal.FindEntity( name ) )
		{
			break;
		}
	}
	dict.Set( "name", name );

	gameLocal.SpawnEntityDef( dict );

	gameLocal.Printf( "Created new point light\n" );
}

/*
==================
Cmd_PopLight_f
==================
*/
void Cmd_PopLight_f( const idCmdArgs& args )
{
	idEntity*	ent;
	idMapEntity* mapEnt;
	idMapFile*	mapFile = gameLocal.GetLevelMap();
	idLight*		lastLight;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	bool removeFromMap = ( args.Argc() > 1 );

	//puncho start - identity (P1-A2, K12): generations count per slot and say nothing about age; spawnedEntities is in
	// spawn order (RegisterEntity appends, a save keeps the order), so its last light is the newest
	lastLight = NULL;
	for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( ent->IsType( idLight::Type ) )
		{
			lastLight = static_cast<idLight*>( ent );
		}
	}
	//puncho end

	if( lastLight )
	{
		// find map file entity
		mapEnt = mapFile->FindEntity( lastLight->name );

		if( removeFromMap && mapEnt )
		{
			mapFile->RemoveEntity( mapEnt );
		}
		gameLocal.Printf( "Removing light %i\n", lastLight->GetLightDefHandle() );
		delete lastLight;
	}
	else
	{
		gameLocal.Printf( "No lights to clear.\n" );
	}

}

/*
====================
Cmd_ClearLights_f
====================
*/
void Cmd_ClearLights_f( const idCmdArgs& args )
{
	idEntity* ent;
	idEntity* next;
	idLight* light;
	idMapEntity* mapEnt;
	idMapFile* mapFile = gameLocal.GetLevelMap();

	bool removeFromMap = ( args.Argc() > 1 );

	gameLocal.Printf( "Clearing all lights.\n" );
	for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = next )
	{
		next = ent->spawnNode.Next();
		if( !ent->IsType( idLight::Type ) )
		{
			continue;
		}

		light = static_cast<idLight*>( ent );
		mapEnt = mapFile->FindEntity( light->name );

		if( removeFromMap && mapEnt )
		{
			mapFile->RemoveEntity( mapEnt );
		}

		delete light;
	}
}

/*
==================
Cmd_TestFx_f
==================
*/
void Cmd_TestFx_f( const idCmdArgs& args )
{
	idVec3		offset;
	const char* name;
	idPlayer* 	player;
	idDict		dict;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	// delete the testModel if active
	if( gameLocal.testFx )
	{
		delete gameLocal.testFx;
		gameLocal.testFx = NULL;
	}

	if( args.Argc() < 2 )
	{
		return;
	}

	name = args.Argv( 1 );

	offset = player->GetPhysics()->GetOrigin() + player->viewAngles.ToForward() * 100.0f;

	dict.Set( "origin", offset.ToString() );
	dict.Set( "test", "1" );
	dict.Set( "fx", name );
	dict.SetBool( "essential", true );	//puncho - entity budgets (P2 review): testFx is a raw pointer; g_budgetFx must never evict it
	gameLocal.testFx = ( idEntityFx* )gameLocal.SpawnEntityType( idEntityFx::Type, &dict );
}

#define MAX_DEBUGLINES	128

typedef struct
{
	bool used;
	idVec3 start, end;
	int color;
	bool blink;
	bool arrow;
} gameDebugLine_t;

gameDebugLine_t debugLines[MAX_DEBUGLINES];

/*
==================
Cmd_AddDebugLine_f
==================
*/
static void Cmd_AddDebugLine_f( const idCmdArgs& args )
{
	int i, argNum;
	const char* value;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 7 )
	{
		gameLocal.Printf( "usage: addline <x y z> <x y z> <color>\n" );
		return;
	}
	for( i = 0; i < MAX_DEBUGLINES; i++ )
	{
		if( !debugLines[i].used )
		{
			break;
		}
	}
	if( i >= MAX_DEBUGLINES )
	{
		gameLocal.Printf( "no free debug lines\n" );
		return;
	}
	value = args.Argv( 0 );
	if( !idStr::Icmp( value, "addarrow" ) )
	{
		debugLines[i].arrow = true;
	}
	else
	{
		debugLines[i].arrow = false;
	}
	debugLines[i].used = true;
	debugLines[i].blink = false;
	argNum = 1;
	debugLines[i].start.x = Cmd_GetFloatArg( args, argNum );
	debugLines[i].start.y = Cmd_GetFloatArg( args, argNum );
	debugLines[i].start.z = Cmd_GetFloatArg( args, argNum );
	debugLines[i].end.x = Cmd_GetFloatArg( args, argNum );
	debugLines[i].end.y = Cmd_GetFloatArg( args, argNum );
	debugLines[i].end.z = Cmd_GetFloatArg( args, argNum );
	debugLines[i].color = Cmd_GetFloatArg( args, argNum );
}

/*
==================
Cmd_RemoveDebugLine_f
==================
*/
static void Cmd_RemoveDebugLine_f( const idCmdArgs& args )
{
	int i, num;
	const char* value;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: removeline <num>\n" );
		return;
	}
	value = args.Argv( 1 );
	num = atoi( value );
	for( i = 0; i < MAX_DEBUGLINES; i++ )
	{
		if( debugLines[i].used )
		{
			if( --num < 0 )
			{
				break;
			}
		}
	}
	if( i >= MAX_DEBUGLINES )
	{
		gameLocal.Printf( "line not found\n" );
		return;
	}
	debugLines[i].used = false;
}

/*
==================
Cmd_BlinkDebugLine_f
==================
*/
static void Cmd_BlinkDebugLine_f( const idCmdArgs& args )
{
	int i, num;
	const char* value;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: blinkline <num>\n" );
		return;
	}
	value = args.Argv( 1 );
	num = atoi( value );
	for( i = 0; i < MAX_DEBUGLINES; i++ )
	{
		if( debugLines[i].used )
		{
			if( --num < 0 )
			{
				break;
			}
		}
	}
	if( i >= MAX_DEBUGLINES )
	{
		gameLocal.Printf( "line not found\n" );
		return;
	}
	debugLines[i].blink = !debugLines[i].blink;
}

/*
==================
PrintFloat
==================
*/
static void PrintFloat( float f )
{
	char buf[128];
	int i;

	for( i = idStr::snPrintf( buf, sizeof( buf ), "%3.2f", f ); i < 7; i++ )
	{
		buf[i] = ' ';
	}
	buf[i] = '\0';
	gameLocal.Printf( buf );
}

/*
==================
Cmd_ListDebugLines_f
==================
*/
static void Cmd_ListDebugLines_f( const idCmdArgs& args )
{
	int i, num;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	num = 0;
	gameLocal.Printf( "line num: x1     y1     z1     x2     y2     z2     c  b  a\n" );
	for( i = 0; i < MAX_DEBUGLINES; i++ )
	{
		if( debugLines[i].used )
		{
			gameLocal.Printf( "line %3d: ", num );
			PrintFloat( debugLines[i].start.x );
			PrintFloat( debugLines[i].start.y );
			PrintFloat( debugLines[i].start.z );
			PrintFloat( debugLines[i].end.x );
			PrintFloat( debugLines[i].end.y );
			PrintFloat( debugLines[i].end.z );
			gameLocal.Printf( "%d  %d  %d\n", debugLines[i].color, debugLines[i].blink, debugLines[i].arrow );
			num++;
		}
	}
	if( !num )
	{
		gameLocal.Printf( "no debug lines\n" );
	}
}

/*
==================
D_DrawDebugLines
==================
*/
void D_DrawDebugLines()
{
	int i;
	idVec3 forward, right, up, p1, p2;
	idVec4 color;
	float l;

	for( i = 0; i < MAX_DEBUGLINES; i++ )
	{
		if( debugLines[i].used )
		{
			if( !debugLines[i].blink || ( gameLocal.time & ( 1 << 9 ) ) )
			{
				color = idVec4( debugLines[i].color & 1, ( debugLines[i].color >> 1 ) & 1, ( debugLines[i].color >> 2 ) & 1, 1 );
				gameRenderWorld->DebugLine( color, debugLines[i].start, debugLines[i].end );
				//
				if( debugLines[i].arrow )
				{
					// draw a nice arrow
					forward = debugLines[i].end - debugLines[i].start;
					l = forward.Normalize() * 0.2f;
					forward.NormalVectors( right, up );

					if( l > 3.0f )
					{
						l = 3.0f;
					}
					p1 = debugLines[i].end - l * forward + ( l * 0.4f ) * right;
					p2 = debugLines[i].end - l * forward - ( l * 0.4f ) * right;
					gameRenderWorld->DebugLine( color, debugLines[i].end, p1 );
					gameRenderWorld->DebugLine( color, debugLines[i].end, p2 );
					gameRenderWorld->DebugLine( color, p1, p2 );
				}
			}
		}
	}
}

void MapGraphCheck_f( const idCmdArgs& args );
void CorpseFixture_f( const idCmdArgs& args );
#if !defined( ID_RETAIL )
void AASVis_Command_f( const idCmdArgs& args );	//puncho - Phase 2C K5.3 ( ai/AAS_vis.cpp )
void AASObstacleProbe_Command_f( const idCmdArgs& args );	// WP-AD0 (R2-A12): ai/AAS_routing.cpp
void AASFlatTest_Command_f( const idCmdArgs& args );		// WP-AD3: ai/AAS_routing.cpp
void AASObstacleTest_Command_f( const idCmdArgs& args );	// WP-AD4: ai/AAS_routing.cpp
void AIDynObsTest_Command_f( const idCmdArgs& args );		// WP-AD5: Game_local_world.cpp
void AASToolkitTest_Command_f( const idCmdArgs& args );		// WP-AD6: C1/C2/C3 toolkit gate tests
#endif

/*
==================
Cmd_AASDumpText_f

WP-AD7: Always-available (including retail) text dumper for binary/loaded AAS files.
==================
*/
static void Cmd_AASDumpText_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: aasDumpText <aasPath> [outPath]\n" );
		return;
	}
	const idStr aasPath = args.Argv( 1 );
	const idStr outPath = ( args.Argc() >= 3 ) ? idStr( args.Argv( 2 ) ) : ( aasPath + ".dump.aas" );
	if( outPath.Length() == 0 || outPath[0] == '/' || outPath[0] == '\\' ||
			outPath.Find( ".." ) >= 0 || outPath.Find( "::" ) >= 0 || outPath.Find( ':' ) >= 0 )
	{
		gameLocal.Warning( "aasDumpText: invalid output path '%s'", outPath.c_str() );
		return;
	}

	for( int i = 0; i < gameLocal.NumAAS(); i++ )
	{
		idAASLocal* local = static_cast<idAASLocal*>( gameLocal.GetAAS( i ) );
		if( local != NULL && local->GetFile() != NULL &&
				( idStr::Icmp( local->GetFile()->GetName(), aasPath.c_str() ) == 0 ||
				  idStr::Icmp( local->GetFile()->GetLoadedPath(), aasPath.c_str() ) == 0 ) )
		{
			if( local->GetFile()->DumpText( outPath.c_str() ) )
			{
				gameLocal.Printf( "aasDumpText: dumped loaded '%s' -> '%s'\n", aasPath.c_str(), outPath.c_str() );
			}
			else
			{
				gameLocal.Warning( "aasDumpText: failed to dump '%s' -> '%s'", aasPath.c_str(), outPath.c_str() );
			}
			return;
		}
	}

	idAASFileLocal file;
	const bool isBaas = ( aasPath.Length() > 5 && idStr::Icmp( aasPath.c_str() + aasPath.Length() - 5, ".baas" ) == 0 );
	const bool loaded = isBaas ? file.LoadBinary( aasPath, 0 ) : file.Load( aasPath, 0 );
	if( !loaded )
	{
		gameLocal.Warning( "aasDumpText: failed to load '%s'", aasPath.c_str() );
		return;
	}
	if( file.DumpText( outPath.c_str() ) )
	{
		gameLocal.Printf( "aasDumpText: dumped '%s' -> '%s'\n", aasPath.c_str(), outPath.c_str() );
	}
	else
	{
		gameLocal.Warning( "aasDumpText: failed to dump '%s' -> '%s'", aasPath.c_str(), outPath.c_str() );
	}
}

/*
==================
Cmd_AASVerifyBinary_f

WP-AD7: Always-available (including retail) .baas binary verifier.
==================
*/
static void Cmd_AASVerifyBinary_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: aasVerifyBinary <aasPath>\n" );
		return;
	}
	idStr report;
	const bool ok = idAASFile::VerifyBinaryFile( args.Argv( 1 ), report );
	gameLocal.Printf( "aasVerifyBinary (%s): %s%s%s\n",
					  args.Argv( 1 ),
					  ok ? "PASS" : "FAIL",
					  report.IsEmpty() ? "" : " - ",
					  report.c_str() );
}

#if !defined( ID_RETAIL )
/*
==================
AASBinaryTest_CompareFilesStream
==================
*/
static bool AASBinaryTest_CompareFilesStream( const char* pathA, const char* pathB )
{
	idFile* fa = fileSystem->OpenFileRead( pathA );
	idFile* fb = fileSystem->OpenFileRead( pathB );
	if( fa == NULL || fb == NULL )
	{
		if( fa != NULL )
		{
			fileSystem->CloseFile( fa );
		}
		if( fb != NULL )
		{
			fileSystem->CloseFile( fb );
		}
		return false;
	}
	const int lenA = fa->Length();
	const int lenB = fb->Length();
	bool equal = ( lenA >= 0 && lenA == lenB );
	if( equal )
	{
		byte bufA[65536];
		byte bufB[65536];
		int remaining = lenA;
		while( remaining > 0 )
		{
			const int chunk = Min( remaining, ( int )sizeof( bufA ) );
			if( fa->Read( bufA, chunk ) != chunk || fb->Read( bufB, chunk ) != chunk )
			{
				equal = false;
				break;
			}
			if( memcmp( bufA, bufB, ( size_t )chunk ) != 0 )
			{
				equal = false;
				break;
			}
			remaining -= chunk;
		}
	}
	fileSystem->CloseFile( fa );
	fileSystem->CloseFile( fb );
	return equal;
}

/*
==================
AASBinaryTest_ParseAsciiHeaderCRC
==================
*/
static bool AASBinaryTest_ParseAsciiHeaderCRC( const char* aasPath, uint32& outCRC )
{
	idFile* f = fileSystem->OpenFileRead( aasPath );
	if( f == NULL )
	{
		return false;
	}
	char header[512];
	const int len = f->Read( header, sizeof( header ) - 1 );
	fileSystem->CloseFile( f );
	if( len <= 0 )
	{
		return false;
	}
	header[len] = '\0';
	idLexer lexer( header, len, aasPath, LEXFL_NOERRORS | LEXFL_NOWARNINGS | LEXFL_NOFATALERRORS );
	idToken token;
	if( lexer.ReadToken( &token ) && token == AAS_FILEID &&
			lexer.ReadToken( &token ) && token == AAS_FILEVERSION &&
			lexer.ReadToken( &token ) && token.type == TT_NUMBER )
	{
		outCRC = token.GetUnsignedLongValue();
		return true;
	}
	return false;
}

/*
==================
AASBinaryTest_RunB

Gate AAS-B: .baas verification, offset-12 CRC parity, DumpText byte parity, WorldDigest check,
10-case corrupt/truncated/OOB/cyclic .baas fuzz harness, and ASCII fallback.
==================
*/
static bool AASBinaryTest_RunB()
{
	int passed = 0;
	int failed = 0;
	auto Check = [&]( bool cond, const char* msg )
	{
		if( cond )
		{
			passed++;
		}
		else
		{
			failed++;
			gameLocal.Printf( "  [FAIL] Gate AAS-B: %s\n", msg );
		}
	};

	Check( sizeof( baasHeader_t ) == 128, "sizeof(baasHeader_t) == 128" );

	// 1. Live map loaded AAS verification (when .baas exists on disk)
	int liveBaasChecked = 0;
	for( int i = 0; i < gameLocal.NumAAS(); i++ )
	{
		const idAASLocal* local = static_cast<const idAASLocal*>( gameLocal.GetAAS( i ) );
		if( local == NULL || local->GetFile() == NULL )
		{
			continue;
		}
		const idStr aasName = local->GetFile()->GetName();
		const idStr baasName = aasName + ".baas";
		resolvedFile_t locBaas;
		if( !fileSystem->LocateFile( baasName.c_str(), locBaas, FSFLAG_SEARCH_DIRS ) )
		{
			continue;
		}
		liveBaasChecked++;

		idStr verifyReport;
		const bool verifyOk = idAASFile::VerifyBinaryFile( aasName.c_str(), verifyReport );
		Check( verifyOk, verifyOk ? "" : va( "VerifyBinaryFile(%s) failed: %s", aasName.c_str(), verifyReport.c_str() ) );

		baasHeader_t hdr = {};
		const bool hdrOk = idAASFile::ReadBinaryHeader( baasName.c_str(), hdr );
		Check( hdrOk, hdrOk ? "" : va( "ReadBinaryHeader(%s) failed", baasName.c_str() ) );

		byte rawHdr[128] = {};
		idFile* bf = fileSystem->OpenFileRead( baasName.c_str() );
		const bool readRaw = ( bf != NULL && bf->Read( rawHdr, 128 ) == 128 );
		if( bf != NULL )
		{
			fileSystem->CloseFile( bf );
		}
		uint32 rawCrc12 = 0;
		memcpy( &rawCrc12, rawHdr + 12, sizeof( rawCrc12 ) );
		rawCrc12 = LittleLong( rawCrc12 );
		const bool rawMatch = ( readRaw && hdrOk && rawCrc12 == hdr.geometryCRC );
		Check( rawMatch, rawMatch ? "" : va( "raw offset-12 geometryCRC mismatch (%s)", baasName.c_str() ) );

		resolvedFile_t locAas;
		if( fileSystem->LocateFile( aasName.c_str(), locAas, FSFLAG_SEARCH_DIRS ) )
		{
			uint32 asciiCRC = 0;
			const bool crcMatch = ( hdrOk && AASBinaryTest_ParseAsciiHeaderCRC( aasName.c_str(), asciiCRC ) && asciiCRC == hdr.geometryCRC );
			Check( crcMatch, crcMatch ? "" : va( ".baas offset-12 CRC != ASCII 3rd token (%s)", aasName.c_str() ) );

			idAASFileLocal binFile;
			const idStr dumpTmp = "tests/ad7_b_live_dump.aas";
			fileSystem->RemoveFile( dumpTmp.c_str() );
			const bool loadedBin = binFile.LoadBinary( baasName, 0 );
			const bool dumped = loadedBin && binFile.DumpText( dumpTmp.c_str() );
			const bool byteIdentical = dumped && AASBinaryTest_CompareFilesStream( dumpTmp.c_str(), aasName.c_str() );
			fileSystem->RemoveFile( dumpTmp.c_str() );
			Check( byteIdentical, byteIdentical ? "" : va( "DumpText not byte-identical to on-disk ASCII (%s)", aasName.c_str() ) );
		}
	}
	if( liveBaasChecked == 0 )
	{
		gameLocal.Printf( "  [INFO] Gate AAS-B: no live map .baas found on disk; running synthetic parity + fuzz suite\n" );
	}

	// 2. WorldDigest determinism & ReadBinaryHeader negative path
	const uint32 wd1 = mapGraphDirector.WorldDigest();
	const uint32 wd2 = mapGraphDirector.WorldDigest();
	Check( wd1 == wd2, "MapGraphDirector::WorldDigest deterministic across calls" );

	baasHeader_t missingHdr = {};
	Check( !idAASFile::ReadBinaryHeader( "tests/nonexistent_ad7.aas48.baas", missingHdr ),
		   "ReadBinaryHeader returns false on missing file" );

	// 3. Synthetic .baas parity, 10-case fuzz harness, and ASCII fallback
	const char* tinyAasPath = "tests/ad7_fuzz.aas_ad7test";
	const char* tinyBaasPath = "tests/ad7_fuzz.aas_ad7test.baas";
	const char* tinyDumpA = "tests/ad7_fuzz_dump_a.aas";
	const char* tinyDumpB = "tests/ad7_fuzz_dump_b.aas";

	struct fuzzCleanup_t
	{
		const char* p1;
		const char* p2;
		const char* p3;
		const char* p4;
		fuzzCleanup_t( const char* a, const char* b, const char* c, const char* d ) : p1( a ), p2( b ), p3( c ), p4( d ) {}
		~fuzzCleanup_t()
		{
			fileSystem->RemoveFile( p1 );
			fileSystem->RemoveFile( p2 );
			fileSystem->RemoveFile( p3 );
			fileSystem->RemoveFile( p4 );
		}
	} cleanup( tinyAasPath, tinyBaasPath, tinyDumpA, tinyDumpB );

	const char* tinyText =
		"DewmAAS \"1.07\"\n"
		"12345\n"
		"settings\n"
		"{\n"
		"\tbboxes { (-16 -16 0)-(16 16 72) }\n"
		"\tusePatches = 0\n"
		"\twriteBrushMap = 0\n"
		"\tplayerFlood = 0\n"
		"\tallowSwimReachabilities = 0\n"
		"\tallowFlyReachabilities = 0\n"
		"\tfileExtension = \"aas_ad7test\"\n"
		"\tgravity = (0 0 -1066)\n"
		"\tmaxStepHeight = 14\n"
		"\tmaxBarrierHeight = 32\n"
		"\tmaxWaterJumpHeight = 20\n"
		"\tmaxFallHeight = 64\n"
		"\tminFloorCos = 0.7\n"
		"\ttt_barrierJump = 100\n"
		"\ttt_startCrouching = 100\n"
		"\ttt_waterJump = 100\n"
		"\ttt_startWalkOffLedge = 100\n"
		"}\n"
		"planes 2 {\n"
		"\t0 ( 0 0 1 0 )\n"
		"\t1 ( 1 0 0 0 )\n"
		"}\n"
		"vertices 1 {\n"
		"\t0 ( 0 0 0 )\n"
		"}\n"
		"edges 1 {\n"
		"\t0 ( 0 0 )\n"
		"}\n"
		"edgeIndex 0 {\n"
		"}\n"
		"faces 1 {\n"
		"\t0 ( 0 0 0 0 0 0 )\n"
		"}\n"
		"faceIndex 0 {\n"
		"}\n"
		"areas 3 {\n"
		"\t0 ( 0 0 0 0 0 0 ) 0 {\n"
		"\t}\n"
		"\t1 ( 64 0 0 0 1 0 ) 1 {\n"
		"\t\t2 2 (-16 0 0) (16 0 0) 0 10\n"
		"\t}\n"
		"\t2 ( 64 0 0 0 1 1 ) 0 {\n"
		"\t}\n"
		"}\n"
		"nodes 2 {\n"
		"\t0 ( 0 0 0 )\n"
		"\t1 ( 1 -2 -1 )\n"
		"}\n"
		"portals 1 {\n"
		"\t0 ( 0 0 0 0 0 )\n"
		"}\n"
		"portalIndex 0 {\n"
		"}\n"
		"clusters 2 {\n"
		"\t0 ( 0 0 0 0 )\n"
		"\t1 ( 2 2 0 0 )\n"
		"}\n";

	fileSystem->RemoveFile( tinyAasPath );
	fileSystem->RemoveFile( tinyBaasPath );
	Check( fileSystem->WriteFile( tinyAasPath, tinyText, ( int )strlen( tinyText ), "fs_savepath" ) == ( int )strlen( tinyText ),
		   "wrote synthetic ASCII test AAS" );

	idAASFileLocal tinyFile;
	const bool loadedTinyText = tinyFile.LoadText( tinyAasPath, 12345u );
	Check( loadedTinyText, "LoadText succeeded on synthetic AAS" );
	if( loadedTinyText )
	{
		tinyFile.NormalizeToReloadedState( tinyAasPath, 12345u );
		Check( tinyFile.WriteBinary( tinyBaasPath, 12345u ), "WriteBinary succeeded on synthetic AAS" );

		baasHeader_t tinyHdr;
		Check( idAASFile::ReadBinaryHeader( tinyBaasPath, tinyHdr ) && tinyHdr.geometryCRC == 12345u,
			   "synthetic .baas ReadBinaryHeader geometryCRC == 12345" );

		idAASFileLocal tinyReload;
		const bool reloadedTinyBin = tinyReload.LoadBinary( tinyBaasPath, 12345u );
		const bool dumpedA = tinyFile.DumpText( tinyDumpA );
		const bool dumpedB = reloadedTinyBin && tinyReload.DumpText( tinyDumpB );
		Check( dumpedA && dumpedB && AASBinaryTest_CompareFilesStream( tinyDumpA, tinyDumpB ),
			   "synthetic normalized vs reloaded .baas DumpText byte-identical" );
	}

	byte* rawData = NULL;
	const int rawLen = fileSystem->ReadFile( tinyBaasPath, ( void** )&rawData );
	std::vector<byte> validBaas;
	if( rawLen > 0 && rawData != NULL )
	{
		validBaas.assign( rawData, rawData + rawLen );
		fileSystem->FreeFile( rawData );
	}
	else if( rawData != NULL )
	{
		fileSystem->FreeFile( rawData );
	}

	Check( validBaas.size() >= sizeof( baasHeader_t ), "read synthetic .baas bytes for fuzz harness" );
	if( validBaas.size() >= sizeof( baasHeader_t ) )
	{
		auto rdU32 = []( const byte* p ) -> uint32
		{
			uint32 v = 0;
			memcpy( &v, p, sizeof( v ) );
			return LittleLong( v );
		};
		auto wrU32 = []( byte* p, uint32 v )
		{
			v = LittleLong( v );
			memcpy( p, &v, sizeof( v ) );
		};
		auto rdU64 = []( const byte* p ) -> uint64
		{
			uint64 lo = 0, hi = 0;
			uint32 v0 = 0, v1 = 0;
			memcpy( &v0, p, 4 );
			memcpy( &v1, p + 4, 4 );
			lo = LittleLong( v0 );
			hi = LittleLong( v1 );
			return lo | ( hi << 32 );
		};
		auto wrU64 = []( byte* p, uint64 v )
		{
			uint32 v0 = LittleLong( ( uint32 )( v & 0xFFFFFFFFull ) );
			uint32 v1 = LittleLong( ( uint32 )( v >> 32 ) );
			memcpy( p, &v0, 4 );
			memcpy( p + 4, &v1, 4 );
		};

		const uint32 origHdrCrc = rdU32( validBaas.data() + 100 );
		bool hdrCrcCovers100 = ( CRC32_BlockChecksum( validBaas.data(), 100 ) == origHdrCrc );
		if( !hdrCrcCovers100 )
		{
			std::vector<byte> tmp( validBaas.begin(), validBaas.begin() + 128 );
			memset( tmp.data() + 100, 0, 4 );
			Check( CRC32_BlockChecksum( tmp.data(), 128 ) == origHdrCrc, "identified headerCRC32 range" );
		}

		auto recomputeHeaderCRC = [&]( std::vector<byte>& buf )
		{
			if( hdrCrcCovers100 )
			{
				wrU32( buf.data() + 100, CRC32_BlockChecksum( buf.data(), 100 ) );
			}
			else
			{
				memset( buf.data() + 100, 0, 4 );
				wrU32( buf.data() + 100, CRC32_BlockChecksum( buf.data(), 128 ) );
			}
		};

		const uint32 numSec = rdU32( validBaas.data() + 84 );
		const uint64 dirOff = rdU64( validBaas.data() + 88 );
		const uint64 dirBytes = ( dirOff < validBaas.size() ) ? ( validBaas.size() - dirOff ) : 0;
		const size_t entrySize = ( numSec > 0 && dirBytes % numSec == 0 ) ? ( size_t )( dirBytes / numSec ) : 0;
		Check( numSec > 0 && entrySize >= 20, "located trailing section directory" );

		// Discover sectionDir entry field offsets dynamically from valid sections
		size_t fOff = 0, fSz = 0, fCrc = 0;
		bool fSz64 = true;
		bool foundLayout = false;
		if( entrySize >= 20 )
		{
			struct candLayout_t { size_t offPos; size_t szPos; bool sz64; size_t crcPos; };
			const candLayout_t cands[] =
			{
				{ 4, 12, true, 24 },
				{ 4, 12, true, 20 },
				{ 8, 16, true, 24 },
				{ 8, 16, true, 28 },
				{ 8, 16, false, 20 },
				{ 4, 8, false, 16 }
			};
			for( size_t ci = 0; ci < sizeof( cands ) / sizeof( cands[0] ) && !foundLayout; ci++ )
			{
				const candLayout_t& c = cands[ci];
				if( c.crcPos + 4 > entrySize || c.offPos + 8 > entrySize || c.szPos + ( c.sz64 ? 8 : 4 ) > entrySize )
				{
					continue;
				}
				const byte* e0 = validBaas.data() + dirOff;
				const uint64 o0 = rdU64( e0 + c.offPos );
				const uint64 s0 = c.sz64 ? rdU64( e0 + c.szPos ) : ( uint64 )rdU32( e0 + c.szPos );
				const uint32 c0 = rdU32( e0 + c.crcPos );
				if( o0 < dirOff && s0 <= dirOff - o0 &&
						CRC32_BlockChecksum( validBaas.data() + o0, ( int )s0 ) == c0 )
				{
					fOff = c.offPos;
					fSz = c.szPos;
					fSz64 = c.sz64;
					fCrc = c.crcPos;
					foundLayout = true;
				}
			}
		}
		Check( foundLayout, "resolved section directory entry layout via CRC32 match" );

		auto findSection = [&]( const char* fourCC, size_t& outEntryOff, uint64& outOff, uint64& outSz ) -> bool
		{
			if( !foundLayout )
			{
				return false;
			}
			for( uint32 s = 0; s < numSec; s++ )
			{
				const size_t eOff = ( size_t )dirOff + size_t( s ) * entrySize;
				if( memcmp( validBaas.data() + eOff, fourCC, 4 ) == 0 )
				{
					outEntryOff = eOff;
					outOff = rdU64( validBaas.data() + eOff + fOff );
					outSz = fSz64 ? rdU64( validBaas.data() + eOff + fSz ) : ( uint64 )rdU32( validBaas.data() + eOff + fSz );
					return true;
				}
			}
			return false;
		};

		auto testFuzzCase = [&]( const char* label, const std::vector<byte>& buf )
		{
			fileSystem->WriteFile( tinyBaasPath, buf.data(), ( int )buf.size(), "fs_savepath" );
			idAASFileLocal fuzzLoad;
			const bool ok = fuzzLoad.LoadBinary( tinyBaasPath, 0 );
			Check( !ok, !ok ? "" : va( "fuzz case accepted when expected reject: %s", label ) );
		};

		// Case 1: Truncated header (< 128 B)
		{
			std::vector<byte> b( validBaas.begin(), validBaas.begin() + 64 );
			testFuzzCase( "truncated header (64 B)", b );
		}
		// Case 2: Bad magic
		{
			std::vector<byte> b = validBaas;
			b[2] = 'X';
			b[3] = 'X';
			testFuzzCase( "bad magic", b );
		}
		// Case 3: Version 99 (with recomputed headerCRC32)
		{
			std::vector<byte> b = validBaas;
			wrU32( b.data() + 4, 99u );
			recomputeHeaderCRC( b );
			testFuzzCase( "formatVersion == 99", b );
		}
		// Case 4: Corrupted headerCRC32
		{
			std::vector<byte> b = validBaas;
			b[100] ^= 0x01;
			testFuzzCase( "corrupted headerCRC32", b );
		}
		// Case 5: Nonzero reserved field (with recomputed headerCRC32)
		{
			std::vector<byte> b = validBaas;
			b[112] = 1;
			recomputeHeaderCRC( b );
			testFuzzCase( "nonzero reserved[0]", b );
		}
		// Case 6: Bogus sectionDirOffset (with recomputed headerCRC32)
		{
			std::vector<byte> b = validBaas;
			wrU64( b.data() + 88, ( uint64 )b.size() + 1024ull );
			recomputeHeaderCRC( b );
			testFuzzCase( "bogus sectionDirOffset", b );
		}
		// Case 7: Corrupted sectionsCRC32 (with recomputed headerCRC32)
		{
			std::vector<byte> b = validBaas;
			b[104] ^= 0x01;
			recomputeHeaderCRC( b );
			testFuzzCase( "corrupted sectionsCRC32", b );
		}

		size_t rhotEntry = 0, nodeEntry = 0;
		uint64 rhotOff = 0, rhotSz = 0, nodeOff = 0, nodeSz = 0;
		const bool hasRhot = findSection( "RHOT", rhotEntry, rhotOff, rhotSz );
		const bool hasNode = findSection( "NODE", nodeEntry, nodeOff, nodeSz );
		Check( hasRhot && rhotSz >= sizeof( aasReachHot_t ), "located RHOT section with >= 1 reach" );
		Check( hasNode && nodeSz >= 2 * sizeof( aasNode_t ), "located NODE section with >= 2 nodes" );

		// Case 8: Corrupted RHOT payload (stale section crc32)
		if( hasRhot && rhotSz > 0 )
		{
			std::vector<byte> b = validBaas;
			b[( size_t )rhotOff] ^= 0x01;
			testFuzzCase( "corrupted RHOT payload (section crc32 mismatch)", b );
		}

		// Case 9: OOB toAreaNum in RHOT with recomputed valid section/dir/header CRCs
		if( hasRhot && rhotSz >= sizeof( aasReachHot_t ) )
		{
			std::vector<byte> b = validBaas;
			wrU32( b.data() + rhotOff + 4, 999999u );	// aasReachHot_t::toAreaNum at offset 4
			wrU32( b.data() + rhotEntry + fCrc, CRC32_BlockChecksum( b.data() + rhotOff, ( int )rhotSz ) );
			wrU32( b.data() + 104, CRC32_BlockChecksum( b.data() + dirOff, ( int )dirBytes ) );
			recomputeHeaderCRC( b );
			testFuzzCase( "OOB toAreaNum in RHOT with valid CRCs", b );
		}

		// Case 10: Cyclic nodes[] tree with recomputed valid CRCs (caught without stack overflow)
		if( hasNode && nodeSz >= 2 * sizeof( aasNode_t ) )
		{
			std::vector<byte> b = validBaas;
			wrU32( b.data() + nodeOff + sizeof( aasNode_t ) + 4, 1u );	// nodes[1].children[0] = 1 (self-cycle)
			wrU32( b.data() + nodeEntry + fCrc, CRC32_BlockChecksum( b.data() + nodeOff, ( int )nodeSz ) );
			wrU32( b.data() + 104, CRC32_BlockChecksum( b.data() + dirOff, ( int )dirBytes ) );
			recomputeHeaderCRC( b );
			testFuzzCase( "cyclic nodes[] tree with valid CRCs", b );
		}

		// Case 11: Load() falls back cleanly to ASCII when .baas is corrupt
		{
			const bool savedLoadBin = aas_loadBinary.GetBool();
			aas_loadBinary.SetBool( true );
			idAASFileLocal fbLoad;
			const bool okFb = fbLoad.Load( tinyAasPath, 12345u );
			aas_loadBinary.SetBool( savedLoadBin );
			Check( okFb && !fbLoad.LoadedFromBinary(), "Load() falls back cleanly to ASCII on corrupt .baas" );
		}
	}

	gameLocal.Printf( "aasBinaryTest [b]: %d passed, %d failed\n", passed, failed );
	return ( failed == 0 );
}

/*
==================
AASBinaryTest_WriteMinimalStampedNlw5
==================
*/
static bool AASBinaryTest_WriteMinimalStampedNlw5( const char* path, uint64 aasHash64, uint64 rtdHash64,
		uint32 settingsHash32, uint32 runtimeFixes, uint32 profileMask, uint32 ord2to1, uint32 ord2to3 )
{
	struct bitWriter_t
	{
		std::vector<byte> bytes;
		uint64 bitPos = 0;
		void Put( uint32 val, uint32 width )
		{
			for( uint32 i = 0; i < width; )
			{
				const uint32 off = ( uint32 )( bitPos & 7u );
				const uint32 take = Min( 8u - off, width - i );
				if( off == 0 )
				{
					bytes.push_back( 0 );
				}
				bytes.back() |= ( byte )( ( ( val >> i ) & ( ( 1u << take ) - 1u ) ) << off );
				i += take;
				bitPos += take;
			}
		}
	};

	struct secItem_t
	{
		const char* name;
		std::vector<byte> data;
	};
	std::vector<secItem_t> secs;
	auto addSec = [&]( const char* name ) -> std::vector<byte>&
	{
		secs.push_back( { name, {} } );
		return secs.back().data;
	};
	auto putLE = []( std::vector<byte>& v, uint64 val, uint32 bytes )
	{
		for( uint32 i = 0; i < bytes; i++ )
		{
			v.push_back( ( byte )( ( val >> ( 8u * i ) ) & 0xFFu ) );
		}
	};

	// n = 3 enabled areas (areas 1,2,3); m = 1 waypoint (area 2 -> enabled 1)
	const uint32 n = 3;
	const uint32 K = 1;
	const uint32 wb = 1, tb = 4, oob = 1, iob = 2, farb = 2, hb = 1, hopb = 1, db = 8, lb = 0;

	{
		auto& meta = addSec( "meta" );
		putLE( meta, 5, 4 );	// version 5
		putLE( meta, n, 4 );
		putLE( meta, 1, 4 );	// NL
		putLE( meta, 4, 4 );	// maxPrefix
		putLE( meta, 4, 4 );	// maxBack
		putLE( meta, 1, 4 );	// ordBytes
		const uint32 levVals[13] = { 128, K, 1000, 1, wb, tb, oob, iob, farb, hb, hopb, db, lb };
		for( uint32 v : levVals )
		{
			putLE( meta, v, 4 );
		}
	}
	{
		auto& wa = addSec( "L0.wpArea" );
		putLE( wa, 1, 3 );	// enabled 1 = area 2
	}
	{
		bitWriter_t bw;
		bw.Put( 0, wb ); bw.Put( 11, tb ); bw.Put( 0, oob );	// enabled 0 -> wp 0 (t=11, ord=0)
		bw.Put( 0, wb ); bw.Put( 0, tb ); bw.Put( 1, oob );		// enabled 1 -> self
		bw.Put( 0, wb ); bw.Put( 11, tb ); bw.Put( 0, oob );	// enabled 2 -> wp 0 (t=11, ord=0)
		addSec( "L0.out" ) = std::move( bw.bytes );
	}
	{
		bitWriter_t bw;
		bw.Put( 0, wb ); bw.Put( 11, tb ); bw.Put( 0, iob ); bw.Put( ord2to1, farb );	// enabled 0
		bw.Put( 0, wb ); bw.Put( 0, tb ); bw.Put( 3, iob ); bw.Put( 3, farb );			// enabled 1 (self)
		bw.Put( 0, wb ); bw.Put( 11, tb ); bw.Put( 0, iob ); bw.Put( ord2to3, farb );	// enabled 2
		addSec( "L0.in" ) = std::move( bw.bytes );
	}
	{
		auto& hi = addSec( "L0.hopIndex" );
		putLE( hi, 0, 4 );
		putLE( hi, 0, 4 );
	}
	addSec( "L0.hops" );
	addSec( "L0.long" );
	addSec( "L0.paths" );
	{
		auto& ci = addSec( "L0.colIndex" );
		putLE( ci, 0, 4 );
		putLE( ci, 0, 4 );
	}
	addSec( "L0.table" );
	{
		auto& si = addSec( "startIndex" );
		auto& ci = addSec( "contIndex" );
		for( uint32 g = 0; g <= n; g++ )
		{
			putLE( si, 0, 4 );
			putLE( ci, 0, 4 );
		}
		addSec( "start" );
		addSec( "cont" );
	}
	{
		auto& st = addSec( "stamp" );
		putLE( st, 1, 4 );
		putLE( st, aasHash64, 8 );
		putLE( st, rtdHash64, 8 );
		putLE( st, settingsHash32, 4 );
		putLE( st, runtimeFixes, 4 );
		putLE( st, profileMask, 4 );
		putLE( st, 0, 4 );
	}

	std::vector<byte> blobBytes;
	const char magic[8] = { 'N', 'L', 'W', '2', 'P', 'A', 'C', 'K' };
	blobBytes.insert( blobBytes.end(), magic, magic + 8 );
	putLE( blobBytes, secs.size(), 4 );
	for( const secItem_t& s : secs )
	{
		char name[24] = {};
		const size_t copyLen = Min( ( size_t )23, strlen( s.name ) );
		memcpy( name, s.name, copyLen );
		blobBytes.insert( blobBytes.end(), name, name + 24 );
		putLE( blobBytes, s.data.size(), 8 );
		blobBytes.insert( blobBytes.end(), s.data.begin(), s.data.end() );
	}
	return fileSystem->WriteFile( path, blobBytes.data(), ( int )blobBytes.size(), "fs_savepath" ) == ( int )blobBytes.size();
}

/*
==================
AASBinaryTest_RunC

Gate AAS-C: router unit tests (nlw5 oob=13 / iob=14 / nlw4 / .nld4 refusal),
"stamp" contentHash64 / rtdContentHash64 / aas_runtimeFixes tamper refusal,
and idAASLocal::Init Keep check transitions.
==================
*/
static bool AASBinaryTest_RunC()
{
	int passed = 0;
	int failed = 0;
	auto Check = [&]( bool cond, const char* msg )
	{
		if( cond )
		{
			passed++;
		}
		else
		{
			failed++;
			gameLocal.Printf( "  [FAIL] Gate AAS-C: %s\n", msg );
		}
	};

	idStr unitReport;
	const bool unitOk = AAS_RunRouterBinaryUnitTests( unitReport );
	gameLocal.Printf( "%s", unitReport.c_str() );
	Check( unitOk, "AAS_RunRouterBinaryUnitTests passed" );

	const char* cAasPath = "tests/ad7_gatec.aas_ad7test";
	const char* cBaasPath = "tests/ad7_gatec.aas_ad7test.baas";
	const char* cListsPath = "tests/ad7_gatec.aas_ad7test.walk.nlw5";
	const char* cRtdPath = "tests/ad7_gatec.aas_ad7test.walk.rtd";
	const char* cTamperAasPath = "tests/ad7_gatec_tamper.aas_ad7test";

	const bool savedFixes = aas_runtimeFixes.GetBool();
	const bool savedLoadBin = aas_loadBinary.GetBool();

	struct gateCCleanup_t
	{
		const char* p1;
		const char* p2;
		const char* p3;
		const char* p4;
		const char* p5;
		bool fixes;
		bool loadBin;
		gateCCleanup_t( const char* a, const char* b, const char* c, const char* d, const char* e, bool f, bool l )
			: p1( a ), p2( b ), p3( c ), p4( d ), p5( e ), fixes( f ), loadBin( l ) {}
		~gateCCleanup_t()
		{
			aas_runtimeFixes.SetBool( fixes );
			aas_loadBinary.SetBool( loadBin );
			fileSystem->RemoveFile( p1 );
			fileSystem->RemoveFile( p2 );
			fileSystem->RemoveFile( p3 );
			fileSystem->RemoveFile( p4 );
			fileSystem->RemoveFile( p5 );
		}
	} cleanup( cAasPath, cBaasPath, cListsPath, cRtdPath, cTamperAasPath, savedFixes, savedLoadBin );

	auto makeTestAasText = []( int reachTime ) -> idStr
	{
		return idStr( va(
			"DewmAAS \"1.07\"\n"
			"12345\n"
			"settings\n"
			"{\n"
			"\tbboxes { (-16 -16 0)-(16 16 72) }\n"
			"\tusePatches = 0\n"
			"\twriteBrushMap = 0\n"
			"\tplayerFlood = 0\n"
			"\tallowSwimReachabilities = 0\n"
			"\tallowFlyReachabilities = 0\n"
			"\tfileExtension = \"aas_ad7test\"\n"
			"\tgravity = (0 0 -1066)\n"
			"\tmaxStepHeight = 14\n"
			"\tmaxBarrierHeight = 32\n"
			"\tmaxWaterJumpHeight = 20\n"
			"\tmaxFallHeight = 64\n"
			"\tminFloorCos = 0.7\n"
			"\ttt_barrierJump = 100\n"
			"\ttt_startCrouching = 100\n"
			"\ttt_waterJump = 100\n"
			"\ttt_startWalkOffLedge = 100\n"
			"}\n"
			"planes 2 {\n"
			"\t0 ( 0 0 1 0 )\n"
			"\t1 ( 1 0 0 0 )\n"
			"}\n"
			"vertices 1 {\n"
			"\t0 ( 0 0 0 )\n"
			"}\n"
			"edges 1 {\n"
			"\t0 ( 0 0 )\n"
			"}\n"
			"edgeIndex 0 {\n"
			"}\n"
			"faces 1 {\n"
			"\t0 ( 0 0 0 0 0 0 )\n"
			"}\n"
			"faceIndex 0 {\n"
			"}\n"
			"areas 4 {\n"
			"\t0 ( 0 0 0 0 0 0 ) 0 {\n"
			"\t}\n"
			"\t1 ( 64 0 0 0 1 0 ) 1 {\n"
			"\t\t2 2 (0 0 0) (0 0 0) 0 %d\n"
			"\t}\n"
			"\t2 ( 64 0 0 0 1 1 ) 2 {\n"
			"\t\t2 1 (0 0 0) (0 0 0) 0 %d\n"
			"\t\t2 3 (0 0 0) (0 0 0) 0 %d\n"
			"\t}\n"
			"\t3 ( 64 8 0 0 1 2 ) 1 {\n"
			"\t\t2 2 (0 0 0) (0 0 0) 0 %d\n"
			"\t}\n"
			"}\n"
			"nodes 2 {\n"
			"\t0 ( 0 0 0 )\n"
			"\t1 ( 1 -2 -1 )\n"
			"}\n"
			"portals 1 {\n"
			"\t0 ( 0 0 0 0 0 )\n"
			"}\n"
			"portalIndex 0 {\n"
			"}\n"
			"clusters 2 {\n"
			"\t0 ( 0 0 0 0 )\n"
			"\t1 ( 3 3 0 0 )\n"
			"}\n", reachTime, reachTime, reachTime, reachTime ) );
	};

	const idStr baseText = makeTestAasText( 10 );
	const idStr tamperText = makeTestAasText( 20 );
	fileSystem->RemoveFile( cAasPath );
	fileSystem->RemoveFile( cBaasPath );
	fileSystem->RemoveFile( cListsPath );
	fileSystem->RemoveFile( cRtdPath );
	fileSystem->RemoveFile( cTamperAasPath );

	Check( fileSystem->WriteFile( cAasPath, baseText.c_str(), baseText.Length(), "fs_savepath" ) == baseText.Length(),
		   "wrote Gate AAS-C base ASCII AAS" );
	Check( fileSystem->WriteFile( cTamperAasPath, tamperText.c_str(), tamperText.Length(), "fs_savepath" ) == tamperText.Length(),
		   "wrote Gate AAS-C tampered ASCII AAS" );

	idAASFileLocal baseAas;
	idAASFileLocal tamperAas;
	const bool okBaseLoad = baseAas.LoadText( cAasPath, 12345u );
	const bool okTamperLoad = tamperAas.LoadText( cTamperAasPath, 12345u );
	Check( okBaseLoad && okTamperLoad, "loaded Gate AAS-C base and tampered test files" );
	if( okBaseLoad && okTamperLoad )
	{
		baseAas.NormalizeToReloadedState( cAasPath, 12345u );
		Check( baseAas.WriteBinary( cBaasPath, 12345u ), "wrote Gate AAS-C .baas" );
		tamperAas.NormalizeToReloadedState( cTamperAasPath, 12345u );

		uint32 ord2to1 = 0, ord2to3 = 1;
		if( baseAas.HasFlatReach() )
		{
			const uint32 b2 = baseAas.GetAreaReachBegin( 2 );
			const uint32 e2 = baseAas.GetAreaReachEnd( 2 );
			for( uint32 r = b2; r < e2; r++ )
			{
				if( baseAas.GetReachHot( r ).toAreaNum == 1 )
				{
					ord2to1 = r - b2;
				}
				else if( baseAas.GetReachHot( r ).toAreaNum == 3 )
				{
					ord2to3 = r - b2;
				}
			}
		}

		const uint8_t zeroMut[4] = { 0, 0, 0, 0 };
		const uint64 rtdZeroHash = FNV64_HashMutableAreas( zeroMut, 4 );
		const uint32 settingsHash = baseAas.GetSettings().ComputeHash32();
		const uint32 curFixes = savedFixes ? 1u : 0u;
		Check( AASBinaryTest_WriteMinimalStampedNlw5( cListsPath, baseAas.GetContentHash64(), rtdZeroHash,
				settingsHash, curFixes, ( uint32 )( TFL_WALK | TFL_AIR ), ord2to1, ord2to3 ),
			   "wrote stamped .walk.nlw5" );

		// 1. Valid stamp accepted
		{
			idAASRouter rValid;
			Check( rValid.Init( &baseAas, cAasPath ) == 1 && rValid.IsProfileActive( 0 ),
				   "idAASRouter::Init accepts matching stamped .walk.nlw5" );
		}
		// 2. Stale / mismatched contentHash64 refused
		{
			idAASRouter rStale;
			Check( baseAas.GetContentHash64() != tamperAas.GetContentHash64() &&
				   rStale.Init( &tamperAas, cAasPath ) == 0 && !rStale.IsProfileActive( 0 ),
				   "idAASRouter::Init refuses contentHash64 mismatch" );
		}
		// 3. .rtd 1-area tamper refused
		{
			const char* rtdBody = "3\n";
			fileSystem->WriteFile( cRtdPath, rtdBody, ( int )strlen( rtdBody ), "fs_savepath" );
			idAASRouter rRtd;
			Check( rRtd.Init( &baseAas, cAasPath ) == 0 && !rRtd.IsProfileActive( 0 ),
				   "idAASRouter::Init refuses .rtd 1-area tamper via rtdContentHash64" );
			fileSystem->RemoveFile( cRtdPath );
		}
		// 4. aas_runtimeFixes flip refused
		{
			aas_runtimeFixes.SetBool( !savedFixes );
			idAASRouter rFix;
			Check( rFix.Init( &baseAas, cAasPath ) == 0 && !rFix.IsProfileActive( 0 ),
				   "idAASRouter::Init refuses aas_runtimeFixes mismatch" );
			aas_runtimeFixes.SetBool( savedFixes );
		}
		// 5. idAASLocal::Init Keep check transitions
		{
			idAASLocal keepTest;
			aas_loadBinary.SetBool( true );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL && keepTest.GetFile()->LoadedFromBinary(),
				   "idAASLocal::Init loads .baas when aas_loadBinary 1" );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL && keepTest.GetFile()->LoadedFromBinary(),
				   "idAASLocal::Init keeps .baas on unchanged restart" );
			aas_loadBinary.SetBool( false );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL && !keepTest.GetFile()->LoadedFromBinary(),
				   "idAASLocal::Init reloads ASCII when aas_loadBinary flipped 1->0" );
			aas_loadBinary.SetBool( true );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL && keepTest.GetFile()->LoadedFromBinary(),
				   "idAASLocal::Init reloads .baas when aas_loadBinary flipped 0->1" );
			aas_runtimeFixes.SetBool( !savedFixes );
			Check( keepTest.Init( cAasPath, 12345u ) && keepTest.GetFile() != NULL,
				   "idAASLocal::Init handles aas_runtimeFixes flip cleanly" );
			keepTest.Shutdown();
			aas_runtimeFixes.SetBool( savedFixes );
			aas_loadBinary.SetBool( savedLoadBin );
		}
	}

	gameLocal.Printf( "aasBinaryTest [c]: %d passed, %d failed\n", passed, failed );
	return ( failed == 0 );
}

/*
==================
Cmd_AASBinaryTest_f

WP-AD7: Automated Gate AAS-B and Gate AAS-C verification harness.
aasBinaryTest [all|b|c]
==================
*/
static void Cmd_AASBinaryTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	const char* sub = ( args.Argc() >= 2 ) ? args.Argv( 1 ) : "all";
	const bool runAll = ( idStr::Icmp( sub, "all" ) == 0 );
	const bool runB = runAll || ( idStr::Icmp( sub, "b" ) == 0 );
	const bool runC = runAll || ( idStr::Icmp( sub, "c" ) == 0 );
	if( !runB && !runC )
	{
		gameLocal.Printf( "usage: aasBinaryTest [all|b|c]\n" );
		return;
	}
	bool ok = true;
	if( runB )
	{
		ok &= AASBinaryTest_RunB();
	}
	if( runC )
	{
		ok &= AASBinaryTest_RunC();
	}
	gameLocal.Printf( "aasBinaryTest (%s): %s\n", sub, ok ? "PASS" : "FAIL" );
}
#endif

#if !defined( ID_RETAIL )
/*
==================
AASToolkitTest_RunC1
==================
*/
static bool AASToolkitTest_RunC1()
{
	int passed = 0;
	int failed = 0;
	auto Check = [&]( bool cond, const char* msg )
	{
		if( cond )
		{
			passed++;
		}
		else
		{
			failed++;
			gameLocal.Printf( "  [FAIL] C1: %s\n", msg );
		}
	};

	struct scopedNgramAlloc_t
	{
		idAITacticalNgram*	ptr;
		explicit scopedNgramAlloc_t() : ptr( new( TAG_AI ) idAITacticalNgram() ) {}
		explicit scopedNgramAlloc_t( const idAITacticalNgram& src ) : ptr( new( TAG_AI ) idAITacticalNgram( src ) ) {}
		~scopedNgramAlloc_t() { delete ptr; }
	};
	scopedNgramAlloc_t ngramScope;
	scopedNgramAlloc_t savedGlobalScope( gameLocal.tacticalNgram );
	idAITacticalNgram* ngram = ngramScope.ptr;
	idAITacticalNgram* savedGlobal = savedGlobalScope.ptr;

	// 1. C1->C2->C3->C1 (3x) loop detection and prediction confidence P > 0.7
	const int entLoop = 101;
	const int spawnLoop = 1;
	int tic = 100;
	const uint32 seq[10] = { 1u, 2u, 3u, 1u, 2u, 3u, 1u, 2u, 3u, 1u };
	for( int i = 0; i < 10; i++ )
	{
		ngram->RecordRegionObservation( entLoop, spawnLoop, seq[i], 7, tic );
		tic += 60;
	}
	const int lastTic = tic - 60;

	aiNgramLoopInfo_t loopInfo;
	const bool loopOk = ngram->DetectLoop( entLoop, loopInfo );
	Check( loopOk && loopInfo.detected && loopInfo.cycleLen == 3 && loopInfo.repeats >= 3,
		"C1->C2->C3->C1 (3x) DetectLoop cycleLen == 3 & repeats >= 3" );

	aiNgramPrediction_t preds[16];
	const int numPreds = ngram->PredictNextClusters( entLoop, preds, 16, lastTic );
	Check( numPreds > 0 && preds[0].regionId == 2u && preds[0].probQ16 > 45875u,
		"PredictNextClusters after cycle predicts next region with P > 0.7 (probQ16 > 45875)" );

	// 2. Open-terrain virtual 2048u cell clamp & loop fallback
	const uint32 cNeg = idAITacticalNgram::VirtualCellId( idVec3( -1e9f, -1e9f, 0.0f ) );
	const uint32 cPos = idAITacticalNgram::VirtualCellId( idVec3( 1e9f, 1e9f, 0.0f ) );
	const uint32 cMid = idAITacticalNgram::VirtualCellId( idVec3( -5000.0f, 3000.0f, 0.0f ) );
	Check( cNeg >= 1u && cNeg <= idAITacticalNgram::REGION_MASK, "VirtualCellId negative extreme clamped to 20-bit [1..0xFFFFF]" );
	Check( cPos >= 1u && cPos <= idAITacticalNgram::REGION_MASK, "VirtualCellId positive extreme clamped to 20-bit [1..0xFFFFF]" );
	Check( cMid >= 1u && cMid <= idAITacticalNgram::REGION_MASK, "VirtualCellId normal negative coord clamped to 20-bit" );

	const idVec3 cellWaypoints[4] =
	{
		idVec3( 512.0f, 512.0f, 0.0f ),
		idVec3( 4608.0f, 512.0f, 0.0f ),
		idVec3( 4608.0f, 4608.0f, 0.0f ),
		idVec3( 512.0f, 4608.0f, 0.0f )
	};
	const int entOpen = 102;
	int openTic = 100;
	for( int rep = 0; rep < 3; rep++ )
	{
		for( int k = 0; k < 4; k++ )
		{
			ngram->RecordObservation( entOpen, 1, NULL, cellWaypoints[k], openTic );
			openTic += 60;
		}
	}
	ngram->RecordObservation( entOpen, 1, NULL, cellWaypoints[0], openTic );
	aiNgramLoopInfo_t openLoop;
	const bool openLoopOk = ngram->DetectLoop( entOpen, openLoop );
	Check( openLoopOk && openLoop.detected && openLoop.cycleLen == 4 && openLoop.repeats >= 2,
		"Open-terrain 2048u virtual cell loop detects cycleLen == 4" );
	aiNgramPrediction_t openPreds[8];
	const int numOpenPreds = ngram->PredictNextClusters( entOpen, openPreds, 8, openTic );
	Check( numOpenPreds > 0 && openPreds[0].probQ16 > 45875u,
		"Open-terrain virtual cell PredictNextClusters P > 0.7" );

	// 3. Half-life decay (incl. Fable M1 sub-step carry convergence), M2 hysteresis, PredictTrajectory, AssignInterceptPortals, PredictExitFromSound, VerifyIntegrity, Clear()
	const uint32 hl = idAITacticalNgram::HalfLifeTics();
	Check( idAITacticalNgram::DecayWeightQ16( 65536u * 4u, hl, hl ) == 65536u * 2u,
		"DecayWeightQ16 halves cleanly over halfLifeTics" );
	Check( idAITacticalNgram::DecayWeightQ16( 65536u * 4u, hl * 2u, hl ) == 65536u,
		"DecayWeightQ16 quarters cleanly over 2*halfLifeTics" );
	Check( idAITacticalNgram::DecayWeightQ16( 65536u * 4u, hl * 32u, hl ) == 0u,
		"DecayWeightQ16 saturates to 0 at >= 32 half-lives" );

	{
		scopedNgramAlloc_t decayTestScope;
		idAITacticalNgram* dtNgram = decayTestScope.ptr;
		const uint32 dtSub = Max( 1u, hl / 128u );
		uint32 dtTic = 100u;
		dtNgram->RecordRegionObservation( 104, 1, 10u, 0, ( int )dtTic );
		for( int rep = 0; rep < 1000; rep++ )
		{
			dtTic += dtSub;
			dtNgram->RecordRegionObservation( 104, 1, ( ( rep & 1 ) == 0 ) ? 11u : 10u, 0, ( int )dtTic );
		}
		const uint32 convW = dtNgram->DebugGetEntryWeightQ16( idAITacticalNgram::MakeKey( 1u, 0u, 0u, 11u ) );
		// 500 transitions to region 11 spaced 2*dtSub = hl/64 apart -> steady-state sum ~ 93; verify bounded well below saturation.
		const double convUnits = ( double )convW / 65536.0;
		Check( convUnits > 75.0 && convUnits < 115.0,
			"UpsertEntry sub-step carry decay converges near ~93 instead of growing unbound" );

		// Second M1 exact test: visit region 12 at every dt = hl/128 step by stepping through a throwaway region at the same tic.
		scopedNgramAlloc_t dtDirectScope;
		idAITacticalNgram* dtDirect = dtDirectScope.ptr;
		uint32 tDir = 100u;
		dtDirect->RecordRegionObservation( 104, 1, 999u, 0, ( int )tDir );
		for( int rep = 0; rep < 1000; rep++ )
		{
			tDir += dtSub;
			dtDirect->RecordRegionObservation( 104, 1, 1000u + ( uint32 )rep, 0, ( int )tDir );
			dtDirect->RecordRegionObservation( 104, 1, 12u, 0, ( int )tDir );
		}
		const uint32 conv12W = dtDirect->DebugGetEntryWeightQ16( idAITacticalNgram::MakeKey( 1u, 0u, 0u, 12u ) );
		const double conv12Units = ( double )conv12W / 65536.0;
		Check( conv12Units > 170.0 && conv12Units < 200.0,
			"UpsertEntry sub-step carry at dt=hl/128 converges near ~185" );
	}

	{
		scopedNgramAlloc_t hystScope;
		idAITacticalNgram* hNgram = hystScope.ptr;
		const uint32 startCell = idAITacticalNgram::VirtualCellId( idVec3( 2040.0f, 512.0f, 0.0f ) );
		int hTic = 100;
		for( int rep = 0; rep < 12; rep++ )
		{
			hNgram->RecordObservation( 105, 1, NULL, idVec3( ( ( rep & 1 ) == 0 ) ? 2040.0f : 2056.0f, 512.0f, 0.0f ), hTic );
			hTic += 10;
		}
		aiNgramLoopInfo_t hLoop;
		Check( hNgram->GetTargetCurrentRegion( 105 ) == startCell && !hNgram->DetectLoop( 105, hLoop ),
			"Open-terrain 64u hysteresis prevents ABAB cell chatter across 2048u edge" );
	}

	aiNgramPrediction_t traj[3];
	const int trajSteps = ngram->PredictTrajectory( entLoop, 3, traj, lastTic );
	Check( trajSteps == 3 && traj[0].regionId == 2u && traj[1].regionId == 3u && traj[2].regionId == 1u,
		"PredictTrajectory rolls out 2->3->1 cycle" );

	aiNgramIntercept_t intercepts[4];
	const int numIcOpen = ngram->AssignInterceptPortals( entOpen, NULL, vec3_zero, intercepts, 4, openTic );
	Check( numIcOpen > 0 && intercepts[0].clusterId == openPreds[0].regionId,
		"AssignInterceptPortals returns virtual cell intercept when aas == NULL" );

	aiNgramPrediction_t soundPreds[4];
	const int numSound = ngram->PredictExitFromSound( NULL, cellWaypoints[0], entOpen, soundPreds, 4, openTic );
	Check( numSound > 0 && soundPreds[0].regionId == openPreds[0].regionId,
		"PredictExitFromSound matches predicted exit region" );

	ngram->VerifyIntegrity();
	passed++;

	// Quickload Clear() reset test on gameLocal.tacticalNgram
	gameLocal.tacticalNgram.RecordRegionObservation( entLoop, 1, 1u, 0, 10 );
	gameLocal.tacticalNgram.RecordRegionObservation( entLoop, 1, 2u, 0, 70 );
	gameLocal.tacticalNgram.Clear();
	aiNgramLoopInfo_t clearedLoop;
	Check( gameLocal.tacticalNgram.GetUpdateRev() == 0u &&
		   gameLocal.tacticalNgram.GetPrimaryTargetEntityNum() == -1 &&
		   !gameLocal.tacticalNgram.DetectLoop( entLoop, clearedLoop ) &&
		   gameLocal.tacticalNgram.PredictNextClusters( entLoop, preds, 8, 70 ) == 0,
		"Clear() wipes updateRev, targets, and n-gram table" );

	// 4. RouteToGoalAreaId bit-identical parity with ai_tacticalNgram 0 vs 1 on gameLocal.GetAAS(0)
	idAAS* aas0 = gameLocal.GetAAS( 0 );
	if( aas0 != NULL )
	{
		int areas[16];
		int numSampleAreas = 0;
		auto AddSampleArea = [&]( int a )
		{
			if( a <= 0 || numSampleAreas >= 16 )
			{
				return;
			}
			for( int i = 0; i < numSampleAreas; i++ )
			{
				if( areas[i] == a )
				{
					return;
				}
			}
			areas[numSampleAreas++] = a;
		};

		const int numPortals = aas0->GetNumPortals();
		for( int p = 1; p < numPortals && numSampleAreas < 8; p++ )
		{
			AddSampleArea( aas0->GetPortalAreaNum( p ) );
		}
		for( idEntity* ent = gameLocal.spawnedEntities.Next(); ent != NULL && numSampleAreas < 16; ent = ent->spawnNode.Next() )
		{
			AddSampleArea( aas0->PointAreaNum( ent->GetPhysics()->GetOrigin() ) );
		}

		auto ComputeRouteDigest = [&]() -> uint64
		{
			uint64 digest = 14695981039346656037ULL;
			for( int i = 0; i < numSampleAreas; i++ )
			{
				for( int j = 0; j < numSampleAreas; j++ )
				{
					int travelTime = 0;
					uint32 reachId = 0;
					const bool ok = aas0->RouteToGoalAreaId( areas[i], aas0->AreaCenter( areas[i] ), areas[j], TFL_WALK | TFL_AIR, travelTime, reachId );
					digest ^= ( uint64 )( ok ? 1u : 0u );
					digest *= 1099511628211ULL;
					digest ^= ( uint64 )( uint32 )travelTime;
					digest *= 1099511628211ULL;
					digest ^= ( uint64 )reachId;
					digest *= 1099511628211ULL;
				}
			}
			return digest;
		};

		const bool savedFlag = ai_tacticalNgram.GetBool();
		ai_tacticalNgram.SetBool( false );
		const uint64 digestOff = ComputeRouteDigest();

		ai_tacticalNgram.SetBool( true );
		gameLocal.tacticalNgram.Tick( gameLocal.framenum );
		const uint64 digestOn = ComputeRouteDigest();

		ai_tacticalNgram.SetBool( savedFlag );
		Check( digestOff == digestOn, "RouteToGoalAreaId digest bit-identical with ai_tacticalNgram 0 vs 1" );

		if( aas0->GetNumPortals() > 1 && aas0->GetNumClusters() > 2 )
		{
			int c0 = 0, c1 = 0;
			aas0->GetPortalClusters( 1, c0, c1 );
			if( c0 > 0 && c1 > 0 && aas0->GetPortalAreaNum( 1 ) > 0 )
			{
				const int entPortal = 103;
				int ptic = 10;
				for( int rep = 0; rep < 2; rep++ )
				{
					ngram->RecordRegionObservation( entPortal, 1, ( uint32 )c0, 1, ptic );
					ptic += 60;
					ngram->RecordRegionObservation( entPortal, 1, ( uint32 )c1, 1, ptic );
					ptic += 60;
				}
				ngram->RecordRegionObservation( entPortal, 1, ( uint32 )c0, 1, ptic );
				aiNgramIntercept_t portalIc[4];
				const int numPortalIc = ngram->AssignInterceptPortals( entPortal, aas0, vec3_zero, portalIc, 4, ptic );
				Check( numPortalIc > 0 && portalIc[0].portalNum == 1 && portalIc[0].clusterId == ( uint32 )c1,
					"AssignInterceptPortals maps cluster prediction to live AAS portal 1" );
			}
		}
	}

	gameLocal.tacticalNgram = *savedGlobal;

	gameLocal.Printf( "aasToolkitTest [c1]: %d passed, %d failed\n", passed, failed );
	return ( failed == 0 );
}

/*
==================
AASToolkitTest_RunC3
==================
*/
bool AASToolkitTest_RunC3()
{
	int passed = 0;
	int failed = 0;
	auto Check = [&]( bool cond, const char* msg )
	{
		if( cond )
		{
			passed++;
		}
		else
		{
			failed++;
			gameLocal.Printf( "  [FAIL] C3: %s\n", msg );
		}
	};

	idAAS* aas = gameLocal.GetAAS( aas_test.GetInteger() );
	if( aas == NULL )
	{
		aas = gameLocal.GetAAS( 0 );
	}
	if( aas == NULL || aas->GetSettings() == NULL )
	{
		gameLocal.Printf( "aasToolkitTest [c3]: skipped (no AAS loaded)\n" );
		return true;
	}

	const bool savedCache = ai_cacheCurrentArea.GetBool();
	const bool savedVerify = ai_cacheCurrentAreaVerify.GetBool();
	const int savedFramenum = gameLocal.framenum;

	ai_cacheCurrentArea.SetBool( true );
	ai_cacheCurrentAreaVerify.SetBool( true );
	gameLocal.ClearActorAreaMemo();
	Check( gameLocal.areaMemoHits == 0 && gameLocal.areaMemoMisses == 0 && gameLocal.areaMemoVerifyMismatches == 0,
		"ClearActorAreaMemo resets hit/miss/mismatch counters" );

	idVec3 origin = vec3_zero;
	int testEntNum = 0;
	const idPlayer* player = gameLocal.GetLocalPlayer();
	if( player != NULL )
	{
		origin = player->GetPhysics()->GetOrigin();
		testEntNum = player->entityNumber;
	}
	else if( aas->GetNumPortals() > 1 && aas->GetPortalAreaNum( 1 ) > 0 )
	{
		origin = aas->AreaCenter( aas->GetPortalAreaNum( 1 ) );
	}

	// 1. boundsScale 1.0f vs 2.0f isolation + hit reuse
	const int a1a = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK, 1.0f );
	const uint64 misses1 = gameLocal.areaMemoMisses;
	const int a1b = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK, 1.0f );
	Check( a1a == a1b && gameLocal.areaMemoHits == 1 && gameLocal.areaMemoMisses == misses1,
		"Shared memo hits on repeat scale 1.0f walk query" );

	const int a2a = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK, 2.0f );
	const int a2b = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK, 2.0f );
	Check( a2a == a2b && gameLocal.areaMemoMisses == misses1 + 1 && gameLocal.areaMemoHits == 2,
		"Shared memo isolates scale 2.0f from scale 1.0f without thrashing" );

	// 2. walk vs walk|fly flags isolation
	const int af1 = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK | AREA_REACHABLE_FLY, 1.0f );
	const int af2 = gameLocal.LookupActorAreaMemo( testEntNum, aas, origin, AREA_REACHABLE_WALK | AREA_REACHABLE_FLY, 1.0f );
	Check( af1 == af2 && gameLocal.areaMemoMisses == misses1 + 2 && gameLocal.areaMemoHits == 3,
		"Shared memo isolates walk vs walk|fly areaFlags" );

	// 3. areaNum == 0 cross-tic reuse
	const idVec3 oobPos( 999999.0f, 999999.0f, 999999.0f );
	const int z1 = gameLocal.LookupActorAreaMemo( testEntNum, aas, oobPos, AREA_REACHABLE_WALK, 1.0f );
	const uint64 missesBeforeTic = gameLocal.areaMemoMisses;
	gameLocal.framenum++;
	const int z2 = gameLocal.LookupActorAreaMemo( testEntNum, aas, oobPos, AREA_REACHABLE_WALK, 1.0f );
	gameLocal.framenum = savedFramenum;
	Check( z1 == 0 && z2 == 0 && gameLocal.areaMemoMisses == missesBeforeTic && gameLocal.areaMemoHits == 4,
		"Shared memo reuses areaNum == 0 across framenum under unchanged aasRev" );

	// 4. Bitwise origin delta detection
	idVec3 perturbed = origin;
	perturbed.x += 0.01f;
	const uint64 missesBeforePerturb = gameLocal.areaMemoMisses;
	gameLocal.LookupActorAreaMemo( testEntNum, aas, perturbed, AREA_REACHABLE_WALK, 1.0f );
	Check( gameLocal.areaMemoMisses == missesBeforePerturb + 1,
		"Bitwise origin delta misses instead of returning stale area" );

	// 5. idAI 2-slot self-protection (slot 0 vs slot 1) & PointReachableAreaNumForEntity if an AI exists
	idAI* testAI = NULL;
	for( idEntity* ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
	{
		if( ent->IsType( idAI::Type ) )
		{
			idAI* cand = static_cast<idAI*>( ent );
			if( cand->aas != NULL )
			{
				testAI = cand;
				break;
			}
		}
	}
	if( testAI != NULL )
	{
		memset( static_cast<void*>( testAI->areaMemo ), 0, sizeof( testAI->areaMemo ) );
		const idVec3 selfOrg = testAI->physicsObj.GetOrigin();
		const int s0a = testAI->PointReachableAreaNum( selfOrg, 2.0f );
		const uint64 hitsAfterSelfMiss = gameLocal.areaMemoHits;
		const idVec3 otherPos = selfOrg + idVec3( 16.0f, 0.0f, 0.0f );
		testAI->PointReachableAreaNum( otherPos, 1.0f );
		const int s0b = testAI->PointReachableAreaNum( selfOrg, 2.0f );
		Check( s0a == s0b && gameLocal.areaMemoHits == hitsAfterSelfMiss + 1,
			"idAI slot 0 self-origin survives arbitrary slot 1 lookup without eviction" );

		const idEntity* targetEnt = ( player != NULL ) ? static_cast<const idEntity*>( player ) : static_cast<const idEntity*>( testAI );
		const idVec3 targetOrg = targetEnt->GetPhysics()->GetOrigin();
		const uint64 hitsBeforeForEnt = gameLocal.areaMemoHits;
		const int fe1 = testAI->PointReachableAreaNumForEntity( targetEnt, targetOrg, 2.0f );
		const int fe2 = testAI->PointReachableAreaNumForEntity( targetEnt, targetOrg, 2.0f );
		Check( fe1 == fe2 && gameLocal.areaMemoHits >= hitsBeforeForEnt + 1,
			"idAI::PointReachableAreaNumForEntity routes cleanly through shared actor memo" );
		memset( static_cast<void*>( testAI->areaMemo ), 0, sizeof( testAI->areaMemo ) );
	}

	Check( gameLocal.areaMemoVerifyMismatches == 0, "Zero ai_cacheCurrentAreaVerify mismatches" );

	gameLocal.ClearActorAreaMemo();
	Check( gameLocal.areaMemoHits == 0 && gameLocal.areaMemoMisses == 0 && gameLocal.areaMemoVerifyMismatches == 0,
		"ClearActorAreaMemo resets all counters at teardown" );

	ai_cacheCurrentArea.SetBool( savedCache );
	ai_cacheCurrentAreaVerify.SetBool( savedVerify );
	gameLocal.framenum = savedFramenum;

	gameLocal.Printf( "aasToolkitTest [c3]: %d passed, %d failed\n", passed, failed );
	return ( failed == 0 );
}

/*
==================
AASToolkitTest_Command_f
==================
*/
void AASToolkitTest_Command_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	const char* sub = ( args.Argc() >= 2 ) ? args.Argv( 1 ) : "all";
	const bool runAll = ( idStr::Icmp( sub, "all" ) == 0 );
	const bool runC1 = runAll || ( idStr::Icmp( sub, "c1" ) == 0 );
	const bool runC2 = runAll || ( idStr::Icmp( sub, "c2" ) == 0 );
	const bool runC3 = runAll || ( idStr::Icmp( sub, "c3" ) == 0 );

	if( !runC1 && !runC2 && !runC3 )
	{
		gameLocal.Printf( "usage: aasToolkitTest [all|c1|c2|c3]\n" );
		return;
	}

	bool ok = true;
	if( runC1 )
	{
		ok &= AASToolkitTest_RunC1();
	}
	if( runC2 )
	{
		int testedAas = 0;
		for( int i = 0; i < gameLocal.NumAAS(); i++ )
		{
			idAAS* aas = gameLocal.GetAAS( i );
			if( aas == NULL )
			{
				continue;
			}
			testedAas++;
			ok &= AAS_RunC2GateTest( aas, args );
		}
		if( testedAas == 0 )
		{
			gameLocal.Printf( "aasToolkitTest [c2]: no AAS loaded\n" );
			ok = false;
		}
	}
	if( runC3 )
	{
		ok &= AASToolkitTest_RunC3();
	}

	gameLocal.Printf( "aasToolkitTest (%s): %s\n", sub, ok ? "PASS" : "FAIL" );
}

/*
==================
Cmd_ClipParallelTest_f
==================
*/
static void Cmd_ClipParallelTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	const int count = ( args.Argc() > 1 ) ? atoi( args.Argv( 1 ) ) : 4000;
	const int seed = ( args.Argc() > 2 ) ? atoi( args.Argv( 2 ) ) : 1;
	const int threads = ( args.Argc() > 3 ) ? atoi( args.Argv( 3 ) ) : 8;
	gameLocal.clip.ParallelTest( count, seed, threads );
}
#endif

/*
=================
idGameLocal::InitConsoleCommands

Let the system know about all of our commands
so it can perform tab completion
=================
*/
void idGameLocal::InitConsoleCommands()
{
	SJ_RegisterWorldCommands();
	cmdSystem->AddCommand( "corpseFixture", CorpseFixture_f, CMD_FL_GAME | CMD_FL_CHEAT, "bounded static corpse render fixture (mg test maps only)" );
	cmdSystem->AddCommand( "mapGraphCheck", MapGraphCheck_f, CMD_FL_GAME, "check map graph authoring kit and seeded caps" );
	cmdSystem->AddCommand( "runScriptFunction", Cmd_RunScriptFunction_f, CMD_FL_GAME | CMD_FL_CHEAT, "invoke a precompiled global noarg void function without changing the script image" );
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "recordTest", Cmd_RecordTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "capture/compare record functional fixture; pose moves one test prop" );
#endif
	cmdSystem->AddCommand( "listTransition", Cmd_ListTransition_f, CMD_FL_GAME, "list bounded transition state" );
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "testPartyPlacement", Cmd_TestPartyPlacement_f, CMD_FL_GAME | CMD_FL_CHEAT, "place and capture a one/two-player fixture party at the transition boundary" );
	cmdSystem->AddCommand( "transitionTest", Cmd_TransitionTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "request a landmark transition" );
#endif
	cmdSystem->AddCommand( "listMapRecords", Cmd_ListMapRecords_f, CMD_FL_GAME, "list persistent map records" );
	cmdSystem->AddCommand( "dumpMapState", Cmd_DumpMapState_f, CMD_FL_GAME, "write current authored state CSV" );
	cmdSystem->AddCommand( "setWorldTime", Cmd_SetWorldTime_f, CMD_FL_GAME | CMD_FL_CHEAT, "set unscaled world clock in milliseconds" );
	cmdSystem->AddCommand( "listMap", Cmd_ListMap_f, CMD_FL_GAME, "list MAP resource rows, portal digest and entity classes" );
	cmdSystem->AddCommand( "worldTime", Cmd_WorldTime_f, CMD_FL_GAME, "print the unscaled world clock" );
	cmdSystem->AddCommand( "clipCensus", Cmd_ClipCensus_f, CMD_FL_GAME, "clipCensus [reset | tics]: what the clip queries cost while g_clipProfile was on, since the reset or the map load, or over the last tics" );
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "cm_selfTest", Cmd_CMSelfTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "seeded collision bounds, contents, rotation and wrap tests" );
	cmdSystem->AddCommand( "clipSelfTest", Cmd_ClipSelfTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "seeded clip gather wrap test" );
	cmdSystem->AddCommand( "clipTraceTest", Cmd_ClipTraceTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "clipTraceTest [count] [seed]: digests of seeded clip queries against probes and the map's collision, to compare two builds" );
	cmdSystem->AddCommand( "clipSectorTest", Cmd_ClipSectorTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "clipSectorTest [count] [seed]: digests of seeded clip model gathers over probes, checked against a plain scan" );
	cmdSystem->AddCommand( "clipParallelTest", Cmd_ClipParallelTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "clipParallelTest [count] [seed] [threads]: WP-CQ4 multi-threaded bit-exact parity and Hazard 7 animated-actor TSan stress harness" );
	cmdSystem->AddCommand( "poseCacheTest", Cmd_PoseCacheTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "poseCacheTest: WP-F1 Gate F1-A same-tic ModelTrace freshness check and Gate AD2-3 animated joints CRC" );
	cmdSystem->AddCommand( "recordDump", Cmd_RecordDump_f, CMD_FL_GAME, "write the world store's records, raw and decoded, and the bytes of the recipe this map loaded with" );	//puncho - P2b.1.0
#endif
	cmdSystem->AddCommand( "game_memory",			idClass::DisplayInfo_f,		CMD_FL_GAME,				"displays game class info" );
	cmdSystem->AddCommand( "listClasses",			idClass::ListClasses_f,		CMD_FL_GAME,				"lists game classes" );
	cmdSystem->AddCommand( "listSchemaKeys",		Cmd_ListSchemaKeys_f,		CMD_FL_GAME,				"listSchemaKeys <class>: the schema rows of the class's chain that read a spawnArg, root first" );	//puncho - P2b.2.3b
	cmdSystem->AddCommand( "listThreads",			idThread::ListThreads_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"lists script threads" );
	cmdSystem->AddCommand( "listEntities",			Cmd_EntityList_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"lists game entities" );
	cmdSystem->AddCommand( "listActiveEntities",	Cmd_ActiveEntityList_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"lists active game entities" );
	cmdSystem->AddCommand( "listEntityTable",		Cmd_ListEntityTable_f,		CMD_FL_GAME,				"listEntityTable [n | cell]: the hot table's switches, rows, mirror and counters, entity n's row, or every live row's cell group" );	//puncho - P2b.2.1a, P2b.2.1b
	cmdSystem->AddCommand( "listMonsters",			idAI::List_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"lists monsters" );
	cmdSystem->AddCommand( "listSpawnArgs",			Cmd_ListSpawnArgs_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"list the spawn args of an entity", idGameLocal::ArgCompletion_EntityName );
	cmdSystem->AddCommand( "listSpawnIds",			Cmd_ListSpawnIds_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"lists the spawn-id generations of the map's entities, with a digest" );	//puncho - identity (P1-A2)
	cmdSystem->AddCommand( "netDumpPresent",		Cmd_NetDumpPresent_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"netDumpPresent <file>: every live entity of this machine, one line each, into a file under fs_savepath" );	//puncho - R6.0 (Game_interest.cpp)
	cmdSystem->AddCommand( "listInterest",			Cmd_ListInterest_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"the interest switches of the loaded map and, on the host, what each peer holds" );	//puncho - R6.2 (Game_interest.cpp)
	cmdSystem->AddCommand( "netTestViewer",			Cmd_NetTestViewer_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"netTestViewer <client> [<x> <y> <z>]: on the host, the point a client's peer views the game from (tests of net_interest)" );	//puncho - R6.2
	cmdSystem->AddCommand( "netTestEvent",			Cmd_NetTestEvent_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"netTestEvent <entity>: on the host, sends a harmless entity event for that entity (tests of net_interest)" );	//puncho - R6.3
	cmdSystem->AddCommand( "netTestStale",			Cmd_NetTestStale_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"netTestStale <map ordinal>: on a client, removes a map entity as a snapshot from before a map restart would (tests of net_mapOrdinals)" );	//puncho - R6.1
	cmdSystem->AddCommand( "say",					Cmd_Say_f,					CMD_FL_GAME,				"text chat" );
	cmdSystem->AddCommand( "sayTeam",				Cmd_SayTeam_f,				CMD_FL_GAME,				"team text chat" );
	cmdSystem->AddCommand( "addChatLine",			Cmd_AddChatLine_f,			CMD_FL_GAME,				"internal use - core to game chat lines" );
	cmdSystem->AddCommandEx( "give",				Cmd_Give_f,					CMD_FL_GAME | CMD_FL_CHEAT,	"gives one or more items", Cmd_Give_Complete_f );
#if !defined( ID_RETAIL )
	cmdSystem->AddCommandEx( "giveClient",			Cmd_GiveClient_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"giveClient <clientNum> <item> ...: give for any player (a host arming a joiner)", Cmd_GiveClient_Complete_f );	//puncho - P2b.0.1e
#endif
	cmdSystem->AddCommand( "centerview",			Cmd_CenterView_f,			CMD_FL_GAME,				"centers the view" );
	cmdSystem->AddCommand( "god",					Cmd_God_f,					CMD_FL_GAME | CMD_FL_CHEAT,	"enables god mode" );
	cmdSystem->AddCommand( "notarget",				Cmd_Notarget_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"disables the player as a target" );
	cmdSystem->AddCommand( "noclip",				Cmd_Noclip_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"disables collision detection for the player" );
	cmdSystem->AddCommand( "where",					Cmd_GetViewpos_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"prints the current view position" );
	cmdSystem->AddCommand( "listBudgets", Cmd_ListBudgets_f, CMD_FL_GAME, "list transient budget counters and entity high water; listBudgets order adds each class's join order" );
	//puncho start - R1.1: expose the event census and refusal fixtures only in non-retail builds
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "listEvents", Cmd_ListEvents_f, CMD_FL_GAME, "the event pool census: slow, fast, free, allocated, detached, high water and pass high water" );
	cmdSystem->AddCommand( "eventStorm", Cmd_EventStorm_f, CMD_FL_GAME | CMD_FL_CHEAT, "eventStorm <count> [ms] [fast]: posts count hide/show events to a new target on one queue, a refusal at the pool's end" );
	cmdSystem->AddCommand( "eventChain", Cmd_EventChain_f, CMD_FL_GAME | CMD_FL_CHEAT, "eventChain <count> [fast]: a new target's chain of count events, each posting the next at 0 ms" );
#endif
	//puncho end
	cmdSystem->AddCommand( "checkPVSAreas", Cmd_CheckPVSAreas_f, CMD_FL_GAME, "list entities touching more than four PVS areas" );
	cmdSystem->AddCommand( "listDormancy", Cmd_ListDormancy_f, CMD_FL_GAME, "list dormancy entities, their radius and wake state: every dormancy row under g_dormantDistanceFirst, else the authored ones" );
	cmdSystem->AddCommand( "listMapStatics", Cmd_ListMapStatics_f, CMD_FL_GAME, "list static spawn-skip eligibility and retained entity numbers" );
	cmdSystem->AddCommand( "saveTestView", Cmd_SaveTestView_f, CMD_FL_GAME, "save a single-player view for the next testmap" );
	cmdSystem->AddCommand( "getviewpos",			Cmd_GetViewpos_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"prints the current view position" );
	cmdSystem->AddCommand( "setviewpos",			Cmd_SetViewpos_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"sets the current view position" );
	cmdSystem->AddCommand( "teleport",				Cmd_Teleport_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"teleports the player to an entity location", idGameLocal::ArgCompletion_EntityName );
	cmdSystem->AddCommand( "trigger",				Cmd_Trigger_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"triggers an entity", idGameLocal::ArgCompletion_EntityName );
	cmdSystem->AddCommand( "spawn",					Cmd_Spawn_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"spawns a game entity", idCmdSystem::ArgCompletion_Decl<DECL_ENTITYDEF> );
	//puncho start - ai-harness
	cmdSystem->AddCommand( "ai_spawnMinions",		Cmd_AISpawnMinions_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"ai_spawnMinions <count> [classname] [spacing] [team]: spawns idAI on a grid in front of the player, named minion_<n>" );
	cmdSystem->AddCommand( "ai_moveMinions",		Cmd_AIMoveMinions_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"ai_moveMinions [aim | here | x y z]: orders every minion_* to the point" );
	cmdSystem->AddCommand( "ai_killMinions",		Cmd_AIKillMinions_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"removes every minion_*" );
	cmdSystem->AddCommand( "ai_spawnHorde",			Cmd_AISpawnHorde_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"ai_spawnHorde <count> [spacing] [classname] [team] [allowDormant]: spawns up to 512 idAI across reachable floor spots, named horde_<n>" );
	//puncho end
	cmdSystem->AddCommand( "damage",				Cmd_Damage_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"apply damage to an entity", idGameLocal::ArgCompletion_EntityName );
	cmdSystem->AddCommand( "remove",				Cmd_Remove_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"removes an entity", idGameLocal::ArgCompletion_EntityName );
	cmdSystem->AddCommand( "killMonsters",			Cmd_KillMonsters_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"removes all monsters" );
	cmdSystem->AddCommand( "killMoveables",			Cmd_KillMovables_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"removes all moveables" );
	cmdSystem->AddCommand( "killRagdolls",			Cmd_KillRagdolls_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"removes all ragdolls" );
	cmdSystem->AddCommand( "addline",				Cmd_AddDebugLine_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"adds a debug line" );
	cmdSystem->AddCommand( "addarrow",				Cmd_AddDebugLine_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"adds a debug arrow" );
	cmdSystem->AddCommand( "removeline",			Cmd_RemoveDebugLine_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"removes a debug line" );
	cmdSystem->AddCommand( "blinkline",				Cmd_BlinkDebugLine_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"blinks a debug line" );
	cmdSystem->AddCommand( "listLines",				Cmd_ListDebugLines_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"lists all debug lines" );
	cmdSystem->AddCommand( "playerModel",			Cmd_PlayerModel_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"sets the given model on the player", idCmdSystem::ArgCompletion_Decl<DECL_MODELDEF> );
	cmdSystem->AddCommand( "testFx",				Cmd_TestFx_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"tests an FX system", idCmdSystem::ArgCompletion_Decl<DECL_FX> );
	cmdSystem->AddCommand( "testBoneFx",			Cmd_TestBoneFx_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"tests an FX system bound to a joint", idCmdSystem::ArgCompletion_Decl<DECL_FX> );
	cmdSystem->AddCommand( "testLight",				Cmd_TestLight_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"tests a light" );
	cmdSystem->AddCommand( "testPointLight",		Cmd_TestPointLight_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"tests a point light" );
	cmdSystem->AddCommand( "popLight",				Cmd_PopLight_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"removes the last created light" );
	cmdSystem->AddCommand( "testDeath",				Cmd_TestDeath_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"tests death" );
	cmdSystem->AddCommand( "testSave",				Cmd_TestSave_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"writes out a test savegame" );
	//puncho start - stream-trace (P1-A1c)
	cmdSystem->AddCommand( "testSaveRoundTrip",		Cmd_TestSaveRoundTrip_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"saves to memory and reloads twice; checks the first trip by trace and the last two saves byte for byte" );
	cmdSystem->AddCommand( "testSaveTraceWrite",	Cmd_TestSaveTraceWrite_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"testSaveTraceWrite <file>: writes each class's save trace of the current state" );
	cmdSystem->AddCommand( "testSaveTraceCompare",	Cmd_TestSaveTraceCompare_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"testSaveTraceCompare <file>: compares the current save trace with one an earlier build wrote" );
	cmdSystem->AddCommand( "testSnapTraceCompare",	Cmd_TestSnapTraceCompare_f,	CMD_FL_GAME,				"testSnapTraceCompare <host file> <client file>: matches a client's net_snapTrace reads with the host's writes" );
	//puncho end
#if !defined( ID_RETAIL )	//puncho - P2b.2.7: the spawn probe is test scaffolding
	cmdSystem->AddCommand( "testSpawnRead",			Cmd_TestSpawnRead_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"testSpawnRead <file>: writes each probed spawn member of every entity, in entity order, for a compare between builds" );
#endif
	cmdSystem->AddCommand( "testSpawnChurn",		Cmd_TestSpawnChurn_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"spawns and deletes entities to test the per-slot spawn-id generation" );	//puncho - identity (P1-A2)
#if !defined( ID_RETAIL )	//puncho - R4.1: the fill is test scaffolding
	cmdSystem->AddCommand( "testSpawnFill",			Cmd_TestSpawnFill_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"testSpawnFill <total> [prefix] [entityDef] [key value ...]: spawns entities until <total> entity slots are live" );
#endif
	//puncho start - gate tools for plans/phase1/02-FIXES.md track F3
	cmdSystem->AddCommand( "testLaunch",			Cmd_TestLaunch_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"testLaunch <projectileDef> <target> [dmgPower]: launches a projectile at an entity as this peer's weapon would" );
	cmdSystem->AddCommand( "testUnspectate",		Cmd_TestUnspectate_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"on a multiplayer host, makes every player want to play, so warmup can end" );
	cmdSystem->AddCommand( "testEntState",			Cmd_TestEntState_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"testEntState <entity>...: prints this peer's view of each entity" );
	cmdSystem->AddCommand( "testHitClaim",			Cmd_TestHitClaim_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"testHitClaim <count> <victim> <joint> [damageDef]: a client sends hit claims to the host" );
	cmdSystem->AddCommand( "testSnapSubmit",		Cmd_TestSnapSubmit_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"testSnapSubmit <objects> <bytes>: submits one synthetic snapshot through the snapshot jobs" );
	//puncho end
	cmdSystem->AddCommand( "testDeclRemap",			Cmd_TestDeclRemap_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"drives the implicit decl announce table: make, decode, sound, rocket, impact, fx, speakers" );	//puncho - content check (P1-A3a)
	cmdSystem->AddCommand( "testModel",				idTestModel::TestModel_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"tests a model", idTestModel::ArgCompletion_TestModel );
	cmdSystem->AddCommand( "testSkin",				idTestModel::TestSkin_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"tests a skin on an existing testModel", idCmdSystem::ArgCompletion_Decl<DECL_SKIN> );
	cmdSystem->AddCommand( "testShaderParm",		idTestModel::TestShaderParm_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"sets a shaderParm on an existing testModel" );
	cmdSystem->AddCommand( "keepTestModel",			idTestModel::KeepTestModel_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"keeps the last test model in the game" );
	cmdSystem->AddCommand( "testAnim",				idTestModel::TestAnim_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"tests an animation", idTestModel::ArgCompletion_TestAnim );
	cmdSystem->AddCommand( "testParticleStopTime",	idTestModel::TestParticleStopTime_f, CMD_FL_GAME | CMD_FL_CHEAT,	"tests particle stop time on a test model" );
	cmdSystem->AddCommand( "nextAnim",				idTestModel::TestModelNextAnim_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"shows next animation on test model" );
	cmdSystem->AddCommand( "prevAnim",				idTestModel::TestModelPrevAnim_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"shows previous animation on test model" );
	cmdSystem->AddCommand( "nextFrame",				idTestModel::TestModelNextFrame_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"shows next animation frame on test model" );
	cmdSystem->AddCommand( "prevFrame",				idTestModel::TestModelPrevFrame_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"shows previous animation frame on test model" );
	cmdSystem->AddCommand( "testBlend",				idTestModel::TestBlend_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"tests animation blending" );
	cmdSystem->AddCommand( "reloadScript",			Cmd_ReloadScript_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"reloads scripts" );
	cmdSystem->AddCommand( "script",				Cmd_Script_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"executes a line of script" );
	cmdSystem->AddCommand( "listCollisionModels",	Cmd_ListCollisionModels_f,	CMD_FL_GAME,				"lists collision models" );
	cmdSystem->AddCommand( "collisionModelInfo",	Cmd_CollisionModelInfo_f,	CMD_FL_GAME,				"shows collision model info" );
	cmdSystem->AddCommand( "reloadanims",			Cmd_ReloadAnims_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"reloads animations" );
	cmdSystem->AddCommand( "listAnims",				Cmd_ListAnims_f,			CMD_FL_GAME,				"lists all animations" );
	cmdSystem->AddCommand( "aasStats",				Cmd_AASStats_f,				CMD_FL_GAME,				"shows AAS stats" );
	cmdSystem->AddCommand( "aasRoute",				Cmd_AASRoute_f,				CMD_FL_GAME,				"prints the route between two AAS areas hop by hop: aasRoute <from> <to> [travel flags]" );	//puncho - R2 widening
	cmdSystem->AddCommand( "aasPick",				Cmd_AASPick_f,				CMD_FL_GAME,				"the AAS area a point picks and the point pushed into it, for a file of points: aasPick <AAS> <in.csv> <out.csv>" );	//puncho - Phase 2C 2C-8 WP8.1
	cmdSystem->AddCommand( "aasDumpText",			Cmd_AASDumpText_f,			CMD_FL_GAME,				"aasDumpText <aasPath> [outPath]: dumps a binary or loaded AAS file to ASCII .aas" );
	cmdSystem->AddCommand( "aasVerifyBinary",		Cmd_AASVerifyBinary_f,		CMD_FL_GAME,				"aasVerifyBinary <aasPath>: verifies a .baas binary AAS file against ASCII and CRCs" );
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "aasVis",				AASVis_Command_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"the AAS visualizer (aasVis_mode draws; aasVis alone lists the commands): route, area, types, problems, goto, next, prev, dump, pts, monster, anchor, refresh" );	//puncho - Phase 2C K5.3
	cmdSystem->AddCommand( "aasObstacleProbe",		AASObstacleProbe_Command_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"aasObstacleProbe [area] [boxHalf]: read-only R2-A12 probe measuring SetObstacleState line tests and giant-cluster reflood time" );
	cmdSystem->AddCommand( "aasFlatTest",			AASFlatTest_Command_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"WP-AD3: automated Gate AAS-A flat vs legacy parity and immutability verifier for aas_test" );
	cmdSystem->AddCommand( "aasObstacleTest",		AASObstacleTest_Command_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"WP-AD4: run automated Gate A1/A2/A3/A4 dynamic obstacle & router tests" );
	cmdSystem->AddCommand( "aiDynObsTest",			AIDynObsTest_Command_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"WP-AD5: run automated Gate B1/B2-stress/B3 dynamic obstacle & prop grid tests" );
	cmdSystem->AddCommand( "aasToolkitTest",		AASToolkitTest_Command_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"WP-AD6: run automated C1/C2/C3 navigation toolkit gate tests [all|c1|c2|c3]" );
	cmdSystem->AddCommand( "aasBinaryTest",			Cmd_AASBinaryTest_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"WP-AD7: run Gate AAS-B (.baas parity/fuzz/digest) and Gate AAS-C (stamp/nlw5/.nld4) tests [all|b|c]" );
	cmdSystem->AddCommand( "aasStaticPropTest",		AASStaticPropTest_Command_f, CMD_FL_GAME | CMD_FL_CHEAT,	"WP-AD8: run automated static-prop row & .baas PROP gate tests [d1|d2|verify]" );
	cmdSystem->AddCommand( "aasSunkJoltObsTest",	Cmd_AASSunkJoltObsTest_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"WP-AD9 Gate AD9-1: 80+ sunkJolt moveable burst, delta-overflow reconciliation, and cleanup self-test" );
#endif
	cmdSystem->AddCommand( "sj_scaleTest",			Cmd_SJScaleTest_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"sj_scaleTest [count]: SinkX M5 scale/settle/blast/idle/cleanup benchmark for 16..500 sunkJolt moveables" );
	cmdSystem->AddCommand( "sj_weaponImpulseTest",	Cmd_SJWeaponImpulseTest_f,	CMD_FL_GAME | CMD_FL_CHEAT,	"self-test for unified weapon impulse resolution, rigid caps, ragdoll wake/distribution, live-AI guard, and RadiusPush dedup" );
	cmdSystem->AddCommand( "sj_ragdollTest",		Cmd_SJRagdollTest_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"self-test for Phase R1 Jolt/AF ragdoll backend selection, velocity handoff, corpse pose capture, and weapon wake" );
	cmdSystem->AddCommand( "sj_destructTest",		Cmd_SJDestructTest_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"SJ4-A breakable containment self-test (DQ5/DQ6/supported/apertures/dynamic vessel)" );
	cmdSystem->AddCommand( "fluid_stats",			Cmd_SJFluidStats_f,			CMD_FL_GAME,				"SJ4-B live 16u fluid, body, fire, and gas telemetry" );
	cmdSystem->AddCommand( "sj_fluidTest",			Cmd_SJFluidTest_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"SJ4-B fluid FS1-FS14 gate tests and live map breakable-dam + buoyancy + AAS integration test" );
	cmdSystem->AddCommand( "spawnFluid",			Cmd_SJFluidSpawn_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"spawnFluid [water|slime|blood|oil|lava] [gallons=25] [aim|here|stream|<x y z>] [speed=340]: spawn interactive SJ4 liquid", ArgCompletion_SJFluidSpawn );
	cmdSystem->AddCommand( "fluid_spawn",			Cmd_SJFluidSpawn_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"alias for spawnFluid [water|slime|blood|oil|lava] [gallons=25] [aim|here|stream|<x y z>] [speed=340]", ArgCompletion_SJFluidSpawn );
	cmdSystem->AddCommand( "sj_fluidSpawn",			Cmd_SJFluidSpawn_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"alias for spawnFluid [water|slime|blood|oil|lava] [gallons=25] [aim|here|stream|<x y z>] [speed=340]", ArgCompletion_SJFluidSpawn );
	cmdSystem->AddCommand( "sj_containerTest",		Cmd_SJContainerTest_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"SJ4-C container slosh/spill/fill/shatter/puzzle tests + M2-D snapshot parity" );
	cmdSystem->AddCommand( "ad9MemReport",			Cmd_AD9MemReport_f,			CMD_FL_GAME,				"Gate AD9-3 / OD-8 memory, AAS, entity/AI, and sunkJolt step timing report" );
	cmdSystem->AddCommand( "testDamage",			Cmd_TestDamage_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"tests a damage def", idCmdSystem::ArgCompletion_Decl<DECL_ENTITYDEF> );
	cmdSystem->AddCommand( "weaponSplat",			Cmd_WeaponSplat_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"projects a blood splat on the player weapon" );
	cmdSystem->AddCommand( "saveSelected",			Cmd_SaveSelected_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"saves the selected entity to the .map file" );
	cmdSystem->AddCommand( "deleteSelected",		Cmd_DeleteSelected_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"deletes selected entity" );
	cmdSystem->AddCommand( "saveMoveables",			Cmd_SaveMoveables_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"save all moveables to the .map file" );
	cmdSystem->AddCommand( "saveRagdolls",			Cmd_SaveRagdolls_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"save all ragdoll poses to the .map file" );
	cmdSystem->AddCommand( "bindRagdoll",			Cmd_BindRagdoll_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"binds ragdoll at the current drag position" );
	cmdSystem->AddCommand( "unbindRagdoll",			Cmd_UnbindRagdoll_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"unbinds the selected ragdoll" );
	cmdSystem->AddCommand( "saveLights",			Cmd_SaveLights_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"saves all lights to the .map file" );
	cmdSystem->AddCommand( "saveParticles",			Cmd_SaveParticles_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"saves all lights to the .map file" );
	cmdSystem->AddCommand( "clearLights",			Cmd_ClearLights_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"clears all lights" );
	cmdSystem->AddCommand( "gameError",				Cmd_GameError_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"causes a game error" );

	cmdSystem->AddCommand( "disasmScript",			Cmd_DisasmScript_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"disassembles script" );
	cmdSystem->AddCommand( "recordViewNotes",		Cmd_RecordViewNotes_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"record the current view position with notes" );
	cmdSystem->AddCommand( "showViewNotes",			Cmd_ShowViewNotes_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"show any view notes for the current map, successive calls will cycle to the next note" );
	cmdSystem->AddCommand( "closeViewNotes",		Cmd_CloseViewNotes_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"close the view showing any notes for this map" );

	// RB begin
	cmdSystem->AddCommand( "exportScriptEvents",	idClass::ExportScriptEvents_f,	CMD_FL_GAME | CMD_FL_TOOL,	"update script/doom_events.script" );
	cmdSystem->AddCommand( "editLights",			Cmd_EditLights_f,			CMD_FL_GAME | CMD_FL_TOOL,	"launches the in-game Light Editor" );
	cmdSystem->AddCommand( "le_select",			Cmd_LightEditorSelect_f,	CMD_FL_GAME | CMD_FL_TOOL,	"picks a light by name in the open light editor, as aiming and clicking at it does" );	// TRACK J ( J-d editor )
	cmdSystem->AddCommand( "saveEnvprobes",			Cmd_SaveEnvprobes_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"saves all autogenerated env_probes to a .extras_env_probes.map file" );
	// RB end

	// SP Begin
	cmdSystem->AddCommand( "editAFs",				Cmd_ShowAfEditor_f,			CMD_FL_GAME | CMD_FL_TOOL, "launches the in-game Articulated Figure Editor" );
	// puncho - DLE2b (R-DLE-2): the in-game sound editor session, the light and AF editors' hand-over target
#if defined( USE_SOUND_MIXER )
	cmdSystem->AddCommand( "editSounds",			Cmd_EditSounds_f,				CMD_FL_GAME | CMD_FL_TOOL,	"launches the in-game Sound Editor" );
#endif
	// SP end

	// multiplayer client commands ( replaces old impulses stuff )
	//cmdSystem->AddCommand( "clientDropWeapon",		idMultiplayerGame::DropWeapon_f, CMD_FL_GAME,			"drop current weapon" );
	cmdSystem->AddCommand( "clientMessageMode",		idMultiplayerGame::MessageMode_f, CMD_FL_GAME,			"ingame gui message mode" );
	// FIXME: implement
//	cmdSystem->AddCommand( "clientVote",			idMultiplayerGame::Vote_f,	CMD_FL_GAME,				"cast your vote: clientVote yes | no" );
//	cmdSystem->AddCommand( "clientCallVote",		idMultiplayerGame::CallVote_f,	CMD_FL_GAME,			"call a vote: clientCallVote si_.. proposed_value" );
	cmdSystem->AddCommand( "clientVoiceChat",		idMultiplayerGame::VoiceChat_f,	CMD_FL_GAME,			"voice chats: clientVoiceChat <sound shader>" );
	cmdSystem->AddCommand( "clientVoiceChatTeam",	idMultiplayerGame::VoiceChatTeam_f,	CMD_FL_GAME,		"team voice chats: clientVoiceChat <sound shader>" );

	// multiplayer server commands
	cmdSystem->AddCommand( "serverMapRestart",		idGameLocal::MapRestart_f,	CMD_FL_GAME,				"restart the current game" );

	// localization help commands
	cmdSystem->AddCommand( "nextGUI",				Cmd_NextGUI_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"teleport the player to the next func_static with a gui" );
	cmdSystem->AddCommand( "testid",				Cmd_TestId_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"output the string for the specified id." );

	cmdSystem->AddCommand( "setActorState",			Cmd_SetActorState_f,		CMD_FL_GAME | CMD_FL_CHEAT,	"Manually sets an actors script state", idGameLocal::ArgCompletion_EntityName );
}

/*
=================
idGameLocal::ShutdownConsoleCommands
=================
*/
void idGameLocal::ShutdownConsoleCommands()
{
	cmdSystem->RemoveFlaggedCommands( CMD_FL_GAME );
}
