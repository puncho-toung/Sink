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
#include "../Corpse.h"

#include "../tools/imgui/afeditor/AfEditor.h"
#if defined( USE_SOUND_MIXER )
#include "../tools/imgui/soundeditor/SoundEditor.h"	// puncho - DLE2b (R-DLE-2): the in-game sound editor session
#endif
#include "StreamTrace.h"	//puncho - stream-trace (P1-A1c)
#include "WorldStoreLocal.h"	//puncho - P2b.1.2: recordTest fuzz reads records as the store does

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

/*
==================
Cmd_ListCollisionModels_f
==================
*/
static void Cmd_ListCollisionModels_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	collisionModelManager->ListModels();
}

/*
==================
Cmd_CollisionModelInfo_f
==================
*/
static void Cmd_CollisionModelInfo_f( const idCmdArgs& args )
{
	const char* value;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: collisionModelInfo <modelNum>\n"
						  "use 'all' instead of the model number for accumulated info\n" );
		return;
	}

	value = args.Argv( 1 );
	if( !idStr::Icmp( value, "all" ) )
	{
		collisionModelManager->ModelInfo( -1 );
	}
	else
	{
		collisionModelManager->ModelInfo( atoi( value ) );
	}
}

/*
==================
Cmd_ReloadAnims_f
==================
*/
static void Cmd_ReloadAnims_f( const idCmdArgs& args )
{
	// don't allow reloading anims when cheats are disabled,
	// but if we're not in the game, it's ok
	if( gameLocal.GetLocalPlayer() && !gameLocal.CheatsOk( false ) )
	{
		return;
	}

	animationLib.ReloadAnims();
}

/*
==================
Cmd_ListAnims_f
==================
*/
static void Cmd_ListAnims_f( const idCmdArgs& args )
{
	idEntity* 		ent;
	int				num;
	size_t			size;
	size_t			alloced;
	idAnimator* 	animator;
	const char* 	classname;
	const idDict* 	dict;
	int				i;

	if( args.Argc() > 1 )
	{
		idAnimator animator;

		classname = args.Argv( 1 );

		dict = gameLocal.FindEntityDefDict( classname, false );
		if( !dict )
		{
			gameLocal.Printf( "Entitydef '%s' not found\n", classname );
			return;
		}
		animator.SetModel( dict->GetString( "model" ) );

		gameLocal.Printf( "----------------\n" );
		num = animator.NumAnims();
		for( i = 0; i < num; i++ )
		{
			gameLocal.Printf( "%s\n", animator.AnimFullName( i ) );
		}
		gameLocal.Printf( "%d anims\n", num );
	}
	else
	{
		animationLib.ListAnims();

		size = 0;
		num = 0;
		for( ent = gameLocal.spawnedEntities.Next(); ent != NULL; ent = ent->spawnNode.Next() )
		{
			animator = ent->GetAnimator();
			if( animator )
			{
				alloced = animator->Allocated();
				size += alloced;
				num++;
			}
		}

		gameLocal.Printf( "%d memory used in %d entity animators\n", size, num );
	}
}

/*
==================
Cmd_AASStats_f
==================
*/
static void Cmd_AASStats_f( const idCmdArgs& args )
{
	int aasNum;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	aasNum = aas_test.GetInteger();
	idAAS* aas = gameLocal.GetAAS( aasNum );
	if( !aas )
	{
		gameLocal.Printf( "No aas #%d loaded\n", aasNum );
	}
	else
	{
		aas->Stats();
	}
}

//puncho start - R2 widening: a route written out hop by hop (plans/single-map/R2-aas-widening.md, package R2.1)
/*
==================
Cmd_AASRoute_f

  aasRoute <from area> <to area> [travel flags]

  Asks the AAS file that aas_test selects for a route one area at a time, as a monster does: the first ask
  from the area's centre, every later one from the point where the route entered the area. Prints every hop:
  the area left, the position of the reachability taken among those leaving that area
  (idReachability::number, the routing cache's selector), the area entered and the travel time the ask gave.
  The travel flags are a number; the default is walking, TFL_WALK | TFL_AIR. An area without floor faces,
  open air for one, has its "centre" near the world origin (AreaReachableGoal); asked from there at every
  hop the stock routing can send the route round two areas for ever.
==================
*/
static void Cmd_AASRoute_f( const idCmdArgs& args )
{
	const int maxHops = 4096;
	const int numRecent = 32;
	int aasNum, areaNum, goalAreaNum, travelFlags, travelTime, firstTime, hops, maxNumber, i;
	const idReachability* recent[numRecent];	// the reachabilities taken last: taking one of them again is a loop
	idReachability* reach;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 3 )
	{
		gameLocal.Printf( "usage: aasRoute <from area> <to area> [travel flags]\n" );
		return;
	}

	aasNum = aas_test.GetInteger();
	idAAS* aas = gameLocal.GetAAS( aasNum );
	if( !aas )
	{
		gameLocal.Printf( "No aas #%d loaded\n", aasNum );
		return;
	}

	areaNum = atoi( args.Argv( 1 ) );
	goalAreaNum = atoi( args.Argv( 2 ) );
	travelFlags = ( args.Argc() > 3 ) ? atoi( args.Argv( 3 ) ) : ( TFL_WALK | TFL_AIR );

	// the first ask is from no point at all: RouteToGoalArea checks both numbers against the file, and only
	// after it has answered is an area's centre read
	travelTime = 0;
	reach = NULL;
	if( areaNum == goalAreaNum || !aas->RouteToGoalArea( areaNum, vec3_origin, goalAreaNum, travelFlags, travelTime, &reach ) || reach == NULL )
	{
		gameLocal.Printf( "aasRoute: no route from area %d to area %d with travel flags %d\n", areaNum, goalAreaNum, travelFlags );
		return;
	}

	firstTime = 0;
	maxNumber = 0;
	for( i = 0; i < numRecent; i++ )
	{
		recent[i] = NULL;
	}
	for( hops = 0; hops < maxHops && areaNum != goalAreaNum; hops++ )
	{
		// hop 0 from the area's centre; every later hop from where the route entered the area (reach is still the
		// reachability of the hop before)
		const idVec3 askFrom = ( hops == 0 ) ? aas->AreaCenter( areaNum ) : reach->end;
		if( !aas->RouteToGoalArea( areaNum, askFrom, goalAreaNum, travelFlags, travelTime, &reach ) || reach == NULL )
		{
			gameLocal.Printf( "aasRoute: no route from area %d after %d hops\n", areaNum, hops );
			return;
		}
		if( hops == 0 )
		{
			firstTime = travelTime;
		}
		if( reach->number > maxNumber )
		{
			maxNumber = reach->number;
		}
		gameLocal.Printf( "aasRoute: hop %d: area %d, reachability %d of the area, travel type %d, to area %d, time %d\n", hops, areaNum, reach->number, reach->travelType, reach->toAreaNum, travelTime );

		// every ask after the first is made from the end of the reachability taken before it, so what follows a
		// reachability is always the same: a route that takes one a second time goes round for ever (seen with the
		// stock routing on a 40,316-area map) and is not followed to maxHops. Coming back into an area by another
		// reachability is no loop
		for( i = 0; i < numRecent; i++ )
		{
			if( recent[i] == reach )
			{
				break;
			}
		}
		if( i < numRecent )
		{
			gameLocal.Printf( "aasRoute: a loop: the reachability from area %d to area %d is taken a second time, stopped after %d hops\n", areaNum, reach->toAreaNum, hops + 1 );
			return;
		}
		recent[hops % numRecent] = reach;
		areaNum = reach->toAreaNum;
	}

	if( areaNum == goalAreaNum )
	{
		gameLocal.Printf( "aasRoute: arrived at area %d after %d hops, time %d at the first ask, highest reachability position %d\n", goalAreaNum, hops, firstTime, maxNumber );
	}
	else
	{
		gameLocal.Printf( "aasRoute: not arrived after %d hops, at area %d\n", hops, areaNum );
	}
}
//puncho end - R2 widening

//puncho start - Phase 2C 2C-8 WP8.1: aasPick (plans/map-graph/phase2c/stages/2C-8/00-PLAN.md, SC8.1)
/*
==================
AASPickSteps

  the steps of idAASFileLocal::PointReachableAreaNum (aas/AASFile_sample.cpp) as written there, through idAAS's calls, naming
  the step that answered: DIRECT (the point's own area), UP (the trace up out of solid; it reads area 0's flags, as the stock
  line does, so it never answers on a compiled file), DOWN (the trace down), BOX<i> (the i-th of the twelve growing boxes) or
  NONE. aasPick checks that its answer is the real call's
==================
*/
static int AASPickSteps( const idAAS* aas, const idVec3& origin, const idBounds& searchBounds, const int areaFlags, const char*& branch, int& boxNum )
{
	const int excludeTravelFlags = TFL_INVALID;	// idAASLocal::PointReachableAreaNum's
	int areaList[32], areaNum;
	idVec3 start, end, pointList[32];
	aasTrace_t trace;

	start = origin;
	trace.areas = areaList;
	trace.points = pointList;
	trace.maxAreas = sizeof( areaList ) / sizeof( int );
	trace.getOutOfSolid = true;
	boxNum = 0;

	areaNum = aas->PointAreaNum( start );
	if( areaNum )
	{
		if( ( aas->AreaFlags( areaNum ) & areaFlags ) && ( ( aas->AreaTravelFlags( areaNum ) & excludeTravelFlags ) == 0 ) )
		{
			branch = "DIRECT";
			return areaNum;
		}
	}
	else
	{
		end = start;
		end[2] += 32.0f;
		aas->Trace( trace, start, end );
		if( trace.numAreas >= 1 )
		{
			if( ( aas->AreaFlags( 0 ) & areaFlags ) && ( ( aas->AreaTravelFlags( 0 ) & excludeTravelFlags ) == 0 ) )
			{
				branch = "UP";
				return areaList[0];
			}
			start = pointList[0];
			start[2] += 1.0f;
		}
	}

	end = start;
	end[2] -= 32.0f;
	aas->Trace( trace, start, end );
	if( trace.lastAreaNum )
	{
		if( ( aas->AreaFlags( trace.lastAreaNum ) & areaFlags ) && ( ( aas->AreaTravelFlags( trace.lastAreaNum ) & excludeTravelFlags ) == 0 ) )
		{
			branch = "DOWN";
			return trace.lastAreaNum;
		}
	}

	for( int i = 1; i <= 12; i++ )
	{
		const float frac = i * ( 1.0f / 12.0f );
		idBounds bounds;
		bounds[0] = origin + searchBounds[0] * frac;
		bounds[1] = origin + searchBounds[1] * frac;
		areaNum = aas->BoundsReachableAreaNum( bounds, areaFlags );
		if( areaNum && ( aas->AreaFlags( areaNum ) & areaFlags ) && ( ( aas->AreaTravelFlags( areaNum ) & excludeTravelFlags ) == 0 ) )
		{
			branch = "BOX";
			boxNum = i;
			return areaNum;
		}
	}
	branch = "NONE";
	return 0;
}

/*
==================
Cmd_AASPick_f

  aasPick <AAS name or number> <in.csv> <out.csv>

  For each row id,x,y,z,bminx,bminy,bminz,bmaxx,bmaxy,bmaxz,flags of in.csv (a header line starting with "id" is skipped):
  the AAS's own PointReachableAreaNum( point, bounds, flags ) and PushPointIntoAreaNum of the point into the answer, written
  as id,area,branch,qx,qy,qz (floats %.9g) to out.csv in the save path. The branch comes from AASPickSteps; a row where it
  does not give the real call's area ends the command with that row's id. The offline replica of the 2C-8 kit
  (kit/aasfloors, `aasfloors pick --points`) must give the same rows (gate G8.1). A cheat; nothing runs per tic
==================
*/
static void Cmd_AASPick_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}
	if( args.Argc() != 4 )
	{
		gameLocal.Printf( "usage: aasPick <AAS name or number> <in.csv> <out.csv>\n" );
		return;
	}
	const char* which = args.Argv( 1 );
	idAAS* aas = ( which[0] >= '0' && which[0] <= '9' ) ? gameLocal.GetAAS( atoi( which ) ) : gameLocal.GetAAS( which );
	if( !aas )
	{
		gameLocal.Printf( "aasPick: no AAS %s loaded\n", which );
		return;
	}
	void* buffer = NULL;
	const int length = fileSystem->ReadFile( args.Argv( 2 ), &buffer );
	if( length < 0 || !buffer )
	{
		gameLocal.Printf( "aasPick: cannot read %s\n", args.Argv( 2 ) );
		return;
	}
	idFile* out = fileSystem->OpenFileWrite( args.Argv( 3 ) );
	if( !out )
	{
		fileSystem->FreeFile( buffer );
		gameLocal.Printf( "aasPick: cannot write %s\n", args.Argv( 3 ) );
		return;
	}
	out->Printf( "id,area,branch,qx,qy,qz\n" );
	const char* text = static_cast<const char*>( buffer );
	int rows = 0, mismatch = 0;
	idStr line, mismatchId;
	for( int at = 0; at < length && !mismatch; )
	{
		int end = at;
		while( end < length && text[end] != '\n' )
		{
			end++;
		}
		line.Clear();
		line.Append( text + at, end - at );
		at = end + 1;
		line.StripTrailing( '\r' );
		if( line.IsEmpty() || line.Icmpn( "id", 2 ) == 0 )
		{
			continue;
		}
		// id, then ten numbers: the point, the bounds, the flags
		const int comma = line.Find( ',' );
		if( comma <= 0 )
		{
			continue;
		}
		const idStr id = line.Left( comma );
		float v[9];
		int flags = 0;
		const char* p = line.c_str() + comma + 1;
		char* stop = NULL;
		bool ok = true;
		for( int k = 0; k < 9 && ok; k++ )
		{
			v[k] = strtof( p, &stop );
			ok = ( stop != p && *stop == ',' );
			p = stop + 1;
		}
		if( ok )
		{
			flags = strtol( p, &stop, 10 );
			ok = ( stop != p );
		}
		if( !ok )
		{
			gameLocal.Printf( "aasPick: row %s does not have eleven fields\n", id.c_str() );
			continue;
		}
		const idVec3 origin( v[0], v[1], v[2] );
		const idBounds bounds( idVec3( v[3], v[4], v[5] ), idVec3( v[6], v[7], v[8] ) );
		const char* branch = "NONE";
		int boxNum = 0;
		const int stepsArea = AASPickSteps( aas, origin, bounds, flags, branch, boxNum );
		const int area = aas->PointReachableAreaNum( origin, bounds, flags );
		if( area != stepsArea )
		{
			mismatch = 1;
			mismatchId = id;
			break;
		}
		idVec3 q = origin;
		if( area )
		{
			aas->PushPointIntoAreaNum( area, q );
		}
		if( boxNum )
		{
			out->Printf( "%s,%d,BOX%d,%.9g,%.9g,%.9g\n", id.c_str(), area, boxNum, q.x, q.y, q.z );
		}
		else
		{
			out->Printf( "%s,%d,%s,%.9g,%.9g,%.9g\n", id.c_str(), area, branch, q.x, q.y, q.z );
		}
		rows++;
	}
	fileSystem->CloseFile( out );
	fileSystem->FreeFile( buffer );
	if( mismatch )
	{
		gameLocal.Printf( "aasPick: ERROR the stock steps and PointReachableAreaNum differ at row %s; stopped after %d rows\n", mismatchId.c_str(), rows );
		return;
	}
	gameLocal.Printf( "aasPick: %d rows written to %s\n", rows, args.Argv( 3 ) );
}
//puncho end - Phase 2C 2C-8 WP8.1

/*
==================
Cmd_TestDamage_f
==================
*/
static void Cmd_TestDamage_f( const idCmdArgs& args )
{
	idPlayer* player;
	const char* damageDefName;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 2 || args.Argc() > 3 )
	{
		gameLocal.Printf( "usage: testDamage <damageDefName> [angle]\n" );
		return;
	}

	damageDefName = args.Argv( 1 );

	idVec3	dir;
	if( args.Argc() == 3 )
	{
		float angle = atof( args.Argv( 2 ) );

		idMath::SinCos( DEG2RAD( angle ), dir[1], dir[0] );
		dir[2] = 0;
	}
	else
	{
		dir.Zero();
	}

	// give the player full health before and after
	// running the damage
	player->health = player->inventory.maxHealth;
	player->Damage( NULL, NULL, dir, damageDefName, 1.0f, INVALID_JOINT );
	player->health = player->inventory.maxHealth;
}

/*
==================
Cmd_TestBoneFx_f
==================
*/
static void Cmd_TestBoneFx_f( const idCmdArgs& args )
{
	idPlayer* player;
	const char* bone, *fx;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() < 3 || args.Argc() > 4 )
	{
		gameLocal.Printf( "usage: testBoneFx <fxName> <boneName>\n" );
		return;
	}

	fx = args.Argv( 1 );
	bone = args.Argv( 2 );

	player->StartFxOnBone( fx, bone );
}

/*
==================
Cmd_TestDamage_f
==================
*/
static void Cmd_TestDeath_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	idVec3 dir;
	idMath::SinCos( DEG2RAD( 45.0f ), dir[1], dir[0] );
	dir[2] = 0;

	g_testDeath.SetBool( 1 );
	player->Damage( NULL, NULL, dir, "damage_triggerhurt_1000", 1.0f, INVALID_JOINT );
	if( args.Argc() >= 2 )
	{
		player->SpawnGibs( dir, "damage_triggerhurt_1000" );
	}

}

/*
==================
Cmd_WeaponSplat_f
==================
*/
static void Cmd_WeaponSplat_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	player->weapon.GetEntity()->BloodSplat( 2.0f );
}

/*
==================
Cmd_SaveSelected_f
==================
*/
static void Cmd_SaveSelected_f( const idCmdArgs& args )
{
	int i;
	idPlayer* player = NULL;
	idEntity* s = NULL;
	idMapEntity* mapEnt;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName;
	idStr name;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	s = player->dragEntity.GetSelected();
	if( !s )
	{
		gameLocal.Printf( "no entity selected, set g_dragShowSelection 1 to show the current selection\n" );
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	// find map file entity
	mapEnt = mapFile->FindEntity( s->name );
	// create new map file entity if there isn't one for this articulated figure
	if( !mapEnt )
	{
		mapEnt = new( TAG_SYSTEM ) idMapEntity();
		mapFile->AddEntity( mapEnt );
		for( i = 0; i < 9999; i++ )
		{
			name = va( "%s_%d", s->GetEntityDefName(), i );
			if( !gameLocal.FindEntity( name ) )
			{
				break;
			}
		}
		s->name = name;
		mapEnt->epairs.Set( "classname", s->GetEntityDefName() );
		mapEnt->epairs.Set( "name", s->name );
	}

	if( s->IsType( idMoveable::Type ) )
	{
		// save the moveable state
		mapEnt->epairs.Set( "origin", s->GetPhysics()->GetOrigin().ToString( 8 ) );
		mapEnt->epairs.Set( "rotation", s->GetPhysics()->GetAxis().ToString( 8 ) );
	}
	else if( s->IsType( idAFEntity_Generic::Type ) || s->IsType( idAFEntity_WithAttachedHead::Type ) )
	{
		// save the articulated figure state
		dict.Clear();
		static_cast<idAFEntity_Base*>( s )->SaveState( dict );
		mapEnt->epairs.Copy( dict );
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}

/*
==================
Cmd_DeleteSelected_f
==================
*/
static void Cmd_DeleteSelected_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( player )
	{
		player->dragEntity.DeleteSelected();
	}
}

/*
==================
Cmd_SaveMoveables_f
==================
*/
static void Cmd_SaveMoveables_f( const idCmdArgs& args )
{
	int e, i;
	idMoveable* m = NULL;
	idMapEntity* mapEnt = NULL;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idStr mapName;
	idStr name;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		m = static_cast<idMoveable*>( gameLocal.entities[ e ] );

		if( !m || !m->IsType( idMoveable::Type ) )
		{
			continue;
		}

		if( m->IsBound() )
		{
			continue;
		}

		if( !m->IsAtRest() )
		{
			break;
		}
	}

	if( e < MAX_GENTITIES )
	{
		gameLocal.Warning( "map not saved because the moveable entity %s is not at rest", gameLocal.entities[ e ]->name.c_str() );
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		m = static_cast<idMoveable*>( gameLocal.entities[ e ] );

		if( !m || !m->IsType( idMoveable::Type ) )
		{
			continue;
		}

		if( m->IsBound() )
		{
			continue;
		}

		// find map file entity
		mapEnt = mapFile->FindEntity( m->name );
		// create new map file entity if there isn't one for this articulated figure
		if( !mapEnt )
		{
			mapEnt = new( TAG_SYSTEM ) idMapEntity();
			mapFile->AddEntity( mapEnt );
			for( i = 0; i < 9999; i++ )
			{
				name = va( "%s_%d", m->GetEntityDefName(), i );
				if( !gameLocal.FindEntity( name ) )
				{
					break;
				}
			}
			m->name = name;
			mapEnt->epairs.Set( "classname", m->GetEntityDefName() );
			mapEnt->epairs.Set( "name", m->name );
		}
		// save the moveable state
		mapEnt->epairs.Set( "origin", m->GetPhysics()->GetOrigin().ToString( 8 ) );
		mapEnt->epairs.Set( "rotation", m->GetPhysics()->GetAxis().ToString( 8 ) );
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}

/*
==================
Cmd_SaveRagdolls_f
==================
*/
static void Cmd_SaveRagdolls_f( const idCmdArgs& args )
{
	int e, i;
	idAFEntity_Base* af = NULL;
	idMapEntity* mapEnt = NULL;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName;
	idStr name;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		af = static_cast<idAFEntity_Base*>( gameLocal.entities[ e ] );

		if( !af )
		{
			continue;
		}

		if( !af->IsType( idAFEntity_WithAttachedHead::Type ) && !af->IsType( idAFEntity_Generic::Type ) )
		{
			continue;
		}

		if( af->IsBound() )
		{
			continue;
		}

		if( !af->IsAtRest() )
		{
			gameLocal.Warning( "the articulated figure for entity %s is not at rest", gameLocal.entities[ e ]->name.c_str() );
		}

		dict.Clear();
		af->SaveState( dict );

		// find map file entity
		mapEnt = mapFile->FindEntity( af->name );
		// create new map file entity if there isn't one for this articulated figure
		if( !mapEnt )
		{
			mapEnt = new( TAG_SYSTEM ) idMapEntity();
			mapFile->AddEntity( mapEnt );
			for( i = 0; i < 9999; i++ )
			{
				name = va( "%s_%d", af->GetEntityDefName(), i );
				if( !gameLocal.FindEntity( name ) )
				{
					break;
				}
			}
			af->name = name;
			mapEnt->epairs.Set( "classname", af->GetEntityDefName() );
			mapEnt->epairs.Set( "name", af->name );
		}
		// save the articulated figure state
		mapEnt->epairs.Copy( dict );
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}

/*
==================
Cmd_BindRagdoll_f
==================
*/
static void Cmd_BindRagdoll_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( player )
	{
		player->dragEntity.BindSelected();
	}
}

/*
==================
Cmd_UnbindRagdoll_f
==================
*/
static void Cmd_UnbindRagdoll_f( const idCmdArgs& args )
{
	idPlayer* player;

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( player )
	{
		player->dragEntity.UnbindSelected();
	}
}

/*
==================
Cmd_GameError_f
==================
*/
static void Cmd_GameError_f( const idCmdArgs& args )
{
	gameLocal.Error( "game error" );
}

/*
==================
Cmd_SaveLights_f
==================
*/
static void Cmd_SaveLights_f( const idCmdArgs& args )
{
	int e, i;
	idLight* light = NULL;
	idMapEntity* mapEnt = NULL;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName;
	idStr name;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		light = static_cast<idLight*>( gameLocal.entities[ e ] );

		if( !light || !light->IsType( idLight::Type ) )
		{
			continue;
		}

		dict.Clear();
		light->SaveState( &dict );

		// find map file entity
		mapEnt = mapFile->FindEntity( light->name );
		// create new map file entity if there isn't one for this light
		if( !mapEnt )
		{
			mapEnt = new( TAG_SYSTEM ) idMapEntity();
			mapFile->AddEntity( mapEnt );
			for( i = 0; i < 9999; i++ )
			{
				name = va( "%s_%d", light->GetEntityDefName(), i );
				if( !gameLocal.FindEntity( name ) )
				{
					break;
				}
			}
			light->name = name;
			mapEnt->epairs.Set( "classname", light->GetEntityDefName() );
			mapEnt->epairs.Set( "name", light->name );
		}
		// save the light state
		mapEnt->epairs.Copy( dict );
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}


// RB begin
/*
==================
Cmd_SaveEnvprobes_f
==================
*/
static void Cmd_SaveEnvprobes_f( const idCmdArgs& args )
{
	int e;
	EnvironmentProbe* envProbe = NULL;
	idMapEntity* mapEnt = NULL;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName;
	idMapFile mapExportFile;
	const char* name = NULL;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	//puncho start - MP-A5 (K41a): with layers the probes go into the level map, and WriteLevelEdits writes the edits as
	// the write target's patch, which keeps that patch's other edits and leaves out the probes a lower layer holds. A
	// probe whose name a map entity has updates it; an unnamed map probe at its origin stays as it is, since no patch can
	// address it; any other probe, one the game placed itself, is added. One layer writes every probe into a new patch file.
	if( fileSystem->GetNumLayers() > 1 )
	{
		for( e = 0; e < MAX_GENTITIES; e++ )
		{
			envProbe = static_cast<EnvironmentProbe*>( gameLocal.entities[ e ] );
			if( !envProbe || !envProbe->IsType( EnvironmentProbe::Type ) )
			{
				continue;
			}
			dict.Clear();
			envProbe->SaveState( &dict );

			mapEnt = mapFile->FindEntity( envProbe->name );
			if( mapEnt == NULL )
			{
				const idVec3 origin = dict.GetVector( "origin" );
				int i;
				for( i = 1; i < mapFile->GetNumEntities(); i++ )
				{
					const idDict& epairs = mapFile->GetEntity( i )->epairs;
					if( epairs.GetString( "name" )[0] == '\0' && idStr::Icmp( epairs.GetString( "classname" ), envProbe->GetEntityDefName() ) == 0 && epairs.GetVector( "origin" ).Compare( origin, 0.1f ) )
					{
						break;
					}
				}
				if( i < mapFile->GetNumEntities() )
				{
					continue;
				}
				mapEnt = new( TAG_SYSTEM ) idMapEntity();
				mapFile->AddEntity( mapEnt );
				mapEnt->epairs.Set( "classname", envProbe->GetEntityDefName() );
			}
			mapEnt->epairs.Copy( dict );
		}
		mapFile->WriteLevelEdits( mapName );
		return;
	}
	//puncho end

	mapName += "_extra_ents.map";

	for( e = 0; e < MAX_GENTITIES; e++ )
	{
		envProbe = static_cast<EnvironmentProbe*>( gameLocal.entities[ e ] );

		if( !envProbe || !envProbe->IsType( EnvironmentProbe::Type ) )
		{
			continue;
		}

		dict.Clear();
		envProbe->SaveState( &dict );

		mapEnt = new( TAG_SYSTEM ) idMapEntity();
		mapExportFile.AddEntity( mapEnt );

		envProbe->name = name;
		mapEnt->epairs.Set( "classname", envProbe->GetEntityDefName() );
		mapEnt->epairs.Set( "name", envProbe->name );

		// save the env probes state
		mapEnt->epairs.Copy( dict );
	}

	// write out the map file
	mapExportFile.Write( mapName, ".map" );
}
// RB end

/*
==================
Cmd_SaveParticles_f
==================
*/
static void Cmd_SaveParticles_f( const idCmdArgs& args )
{
	int e;
	idEntity* ent;
	idMapEntity* mapEnt;
	idMapFile* mapFile = gameLocal.GetLevelMap();
	idDict dict;
	idStr mapName, strModel;

	if( !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() > 1 )
	{
		mapName = args.Argv( 1 );
		mapName = "maps/" + mapName;
	}
	else
	{
		mapName = mapFile->GetName();
	}

	for( e = 0; e < MAX_GENTITIES; e++ )
	{

		ent = static_cast<idStaticEntity*>( gameLocal.entities[ e ] );

		if( !ent )
		{
			continue;
		}

		strModel = ent->spawnArgs.GetString( "model" );
		if( strModel.Length() && strModel.Find( ".prt" ) > 0 )
		{
			dict.Clear();
			dict.Set( "model", ent->spawnArgs.GetString( "model" ) );
			dict.SetVector( "origin", ent->GetPhysics()->GetOrigin() );

			// find map file entity
			mapEnt = mapFile->FindEntity( ent->name );
			// create new map file entity if there isn't one for this entity
			if( !mapEnt )
			{
				continue;
			}
			// save the particle state
			mapEnt->epairs.Copy( dict );
		}
	}

	// write out the map file
	mapFile->WriteLevelEdits( mapName );	//puncho - MP-A5 (K41a): a patch into the write target, or the map whole
}


/*
==================
Cmd_DisasmScript_f
==================
*/
static void Cmd_DisasmScript_f( const idCmdArgs& args )
{
	gameLocal.program.Disassemble();
}

#if defined( USE_SOUND_MIXER )
/*
==================
DleDiagnosticSaveRefused

DLE r5 (AXDLEBR3-3): the edited-world guard of the diagnostic save commands, before a file is opened or truncated, a
save is traced or anything is loaded back: once Save Map published a speaker in this map load the world's state is not
the map's (DR-611), and a round trip's load would also clear that refusal. The shared serializer refuses alike
(idGameLocal::SaveGame); this says so before anything is touched
==================
*/
static bool DleDiagnosticSaveRefused( const char* command )
{
	//puncho - DLE r6 (AXDLEBR4-8): an unsaved draft is not in the map file yet, so a diagnostic save would snapshot it
	// and a round trip's load would make the placed speaker persistent and lose the draft: refuse it alike
	if( ImGuiTools::SoundEditor::Instance().IsDirty() )
	{
		gameLocal.Printf( "%s: refused: the sound editor has unsaved edits: save or discard them first\n", command );
		return true;
	}
	if( !ImGuiTools::SoundEditor::Instance().MapEdited() )
	{
		return false;
	}
	gameLocal.Printf( "%s: refused: the map was edited: reload it before saving the game\n", command );
	return true;
}
#endif

/*
==================
Cmd_TestSave_f
==================
*/
static void Cmd_TestSave_f( const idCmdArgs& args )
{
	idFile* f;

#if defined( USE_SOUND_MIXER )
	if( DleDiagnosticSaveRefused( "testSave" ) )	//puncho - DLE r5 (AXDLEBR3-3): before test.sav is opened and truncated
	{
		return;
	}
#endif
	f = fileSystem->OpenFileWrite( "test.sav" );
	//puncho start - P2b.1.10k: Close writes the string table unconditionally, so it takes a memory file as SaveTraced's
	// do (it is not kept); a refusal is printed, never silent
	if( f == NULL )
	{
		return;
	}
	idFile_Memory strings( "test.sav_strings" );
	int storeBytes, objectBytes;
	if( !gameLocal.SaveGame( f, &strings, storeBytes, objectBytes ) )
	{
		gameLocal.Printf( "testSave: refused\n" );
	}
	//puncho end
	fileSystem->CloseFile( f );
}

//puncho start - stream-trace (P1-A1c, K3-K5): the stream-trace checker's commands (StreamTrace.h)
/*
==================
idStreamTraceArm

Arms the next save or load and disarms it however the call ends: a load that fails calls gameLocal.Error, whose
idException unwinds past the caller, and an armed pointer left behind would trace the next real save into a dead
stack object.
==================
*/
class idStreamTraceArm
{
public:
	idStreamTraceArm( idStreamTrace* trace )
	{
		idStreamTrace::armed = trace;
	}
	~idStreamTraceArm()
	{
		idStreamTrace::armed = NULL;
	}
};

/*
==================
SaveTraced

Saves the game into memory through the compressing pipeline a real save uses (idCommonLocal::SaveGame), traced.
==================
*/
static void SaveTraced( idStreamTrace& trace, idFile_Memory& saveFile, idFile_Memory& stringsFile )
{
	idFile_SaveGamePipelined* pipeline = new( TAG_SAVEGAMES ) idFile_SaveGamePipelined();
	pipeline->OpenForWriting( &saveFile );
	{
		idStreamTraceArm arm( &trace );
		int storeBytes, objectBytes;	//puncho - P2b.1.10k: the checker keeps a size-refused save's stream too: every byte is written (R7.7: a console refusal writes none, so CanTraceSave keeps the test commands from running then)
		gameLocal.SaveGame( pipeline, &stringsFile, storeBytes, objectBytes );
	}
	pipeline->Finish();
	delete pipeline;
	trace.Finish();
}

/*
==================
CanTraceSave
==================
*/
static bool CanTraceSave( const char* command )
{
	if( common->IsMultiplayer() || gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.GetLocalPlayer() == NULL )
	{
		gameLocal.Printf( "%s: needs a single-player map running\n", command );
		return false;
	}
	//puncho start - R7.7 (E-HALO-21): idGameLocal::SaveGame refuses while the console's script command has compiled code
	// into this map, and these commands would go on with an empty stream (testSaveRoundTrip's load of it never ends)
	if( gameLocal.program.ConsoleCompiled() )
	{
		gameLocal.Printf( "%s: refused, the console's script command compiled code into this map (load a map or a save first)\n", command );
		return false;
	}
	//puncho end
	return true;
}

/*
==================
LoadTraced

The load idCommonLocal::ExecuteMapChange makes, on the render and sound worlds already up: a
load through the session would run frames first, and no frame may run before the next save.
==================
*/
static bool LoadTraced( idStreamTrace& trace, idFile_Memory& saveFile, idFile_Memory& stringsFile, const char* mapName, idRenderWorld* renderWorld, idSoundWorld* soundWorld )
{
	saveFile.MakeReadOnly();
	stringsFile.MakeReadOnly();
	bool loaded;
	{
		idStreamTraceArm arm( &trace );
#if defined( USE_SOUND_MIXER )
		//puncho - DL3 r2 (AXDL3-2): the wire idGameLocal::SaveGame wrote
		loaded = gameLocal.InitFromSaveGame( mapName, renderWorld, soundWorld, &saveFile, &stringsFile, CurrentSaveWire() );
#else
		loaded = gameLocal.InitFromSaveGame( mapName, renderWorld, soundWorld, &saveFile, &stringsFile, BUILD_NUMBER );
#endif
	}
	trace.Finish();
	return loaded;
}

/*
==================
Cmd_TestSaveRoundTrip_f

K3: save to memory, load that and save again, each save taken right after InitFromSaveGame returns, then load the
second save and take a third. The first trip holds each scope's read trace against its write trace. The second and
third saves are compared byte for byte apart from the ints written by idSaveGame::WriteRenderHandle (P1-m10b): a
restore's one-time fix-ups (UpdateVisuals and Present on every entity, a GUI's StateChanged, idClipModel's
touchCount) have run before both of them, so they must agree. The game goes on from the reloaded state.
==================
*/
static void Cmd_TestSaveRoundTrip_f( const idCmdArgs& args )
{
	if( !CanTraceSave( "testSaveRoundTrip" ) )
	{
		return;
	}
#if defined( USE_SOUND_MIXER )
	if( DleDiagnosticSaveRefused( "testSaveRoundTrip" ) )	//puncho - DLE r5 (AXDLEBR3-3): nothing saved, nothing loaded
	{
		return;
	}
#endif

	idStreamTrace firstSave, firstLoad, secondSave, secondLoad, thirdSave;
	secondSave.SetCapture( true );
	thirdSave.SetCapture( true );
	idFile_Memory firstFile( "testSaveRoundTrip_1" ), firstStrings( "testSaveRoundTrip_1_strings" );
	idFile_Memory secondFile( "testSaveRoundTrip_2" ), secondStrings( "testSaveRoundTrip_2_strings" );
	idFile_Memory thirdFile( "testSaveRoundTrip_3" ), thirdStrings( "testSaveRoundTrip_3_strings" );

	// the sound world saves its clock and the load shifts every channel by how far it moved, so it holds still
	idRenderWorld* renderWorld = gameRenderWorld;
	idSoundWorld* soundWorld = gameSoundWorld;
	const bool soundWasPaused = soundWorld->IsPaused();
	soundWorld->Pause();

	idStr mapName = gameLocal.GetMapName();
	mapName += ".map";

	// a load that spawns what the save already holds leaves the count higher
	const int entitiesBefore = gameLocal.spawnedEntities.Num();
	int entitiesFirstLoad = -1;
	int entitiesSecondLoad = -1;

	//puncho start - R4: the frame the game thread drew before this command still waits for the back end (idCommonLocal::Frame
	// swaps the command buffers after the console's commands and draws them then), and the loads below free what it
	// points at: with 32,000 entities the back end read freed memory in RenderInteractions in 3 runs of 11. Draw it
	// now, while the world it was made from is whole. UpdateScreen draws, swaps and renders, as the screenshot command
	// does, and leaves an empty list for Frame
	common->UpdateScreen( false, false );
	//puncho end
	SaveTraced( firstSave, firstFile, firstStrings );
#if defined( USE_SOUND_MIXER )
	//puncho - DLE r5 (AXDLEBR3-3): the serializer's refusal of an edited world reaches the round trip before any load:
	// nothing is loaded (a load would replace the world and clear the refusal), the sound world as it was
	if( DleDiagnosticSaveRefused( "testSaveRoundTrip" ) )
	{
		if( !soundWasPaused )
		{
			soundWorld->UnPause();
		}
		return;
	}
#endif
	bool loaded = LoadTraced( firstLoad, firstFile, firstStrings, mapName, renderWorld, soundWorld );
	if( loaded )
	{
		entitiesFirstLoad = gameLocal.spawnedEntities.Num();
		SaveTraced( secondSave, secondFile, secondStrings );
		loaded = LoadTraced( secondLoad, secondFile, secondStrings, mapName, renderWorld, soundWorld );
	}
	if( loaded )
	{
		entitiesSecondLoad = gameLocal.spawnedEntities.Num();
		SaveTraced( thirdSave, thirdFile, thirdStrings );
	}

	if( !soundWasPaused )
	{
		soundWorld->UnPause();
	}
	if( !loaded )
	{
		// P1-m13: a refused load has torn the world down, and the next frame would spawn the player into it.
		// idCommonLocal::ExecuteMapChange quits to the title after a refused load; the drop does the same here
		gameLocal.Error( "testSaveRoundTrip: the load refused the save (the script changed?)" );
		return;
	}

	gameLocal.Printf( "testSaveRoundTrip: %s, %d scopes, %d entries, %d bytes uncompressed (%d, %d and %d compressed)\n",
					  mapName.c_str(), firstSave.NumScopes(), firstSave.NumEntries(), firstSave.NumBytes(), firstFile.Length(), secondFile.Length(), thirdFile.Length() );

	gameLocal.Printf( "testSaveRoundTrip: the first trip, each scope's read trace against its write trace:\n" );
	int traceFailures = firstSave.CheckCoverage() + firstLoad.CheckCoverage() + secondSave.CheckCoverage() + secondLoad.CheckCoverage() + thirdSave.CheckCoverage();
	traceFailures += idStreamTrace::CompareShapes( firstSave, firstLoad );

	gameLocal.Printf( "testSaveRoundTrip: the third save against the second, byte for byte:\n" );
	const int byteFailures = idStreamTrace::CompareBytes( secondSave, thirdSave, secondStrings, thirdStrings );

	gameLocal.Printf( "testSaveRoundTrip: %s: %d trace mismatches, %d byte differences outside the allowlist; entities %d before, %d and %d after the loads\n",
					  ( traceFailures == 0 && byteFailures == 0 ) ? "PASS" : "FAIL", traceFailures, byteFailures, entitiesBefore, entitiesFirstLoad, entitiesSecondLoad );
}

/*
==================
Cmd_TestSaveTraceWrite_f

K5: each class's write trace of the current state, into a file a later build compares against.
==================
*/
static void Cmd_TestSaveTraceWrite_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: testSaveTraceWrite <file under fs_savepath>\n" );
		return;
	}
	if( !CanTraceSave( "testSaveTraceWrite" ) )
	{
		return;
	}
#if defined( USE_SOUND_MIXER )
	if( DleDiagnosticSaveRefused( "testSaveTraceWrite" ) )	//puncho - DLE r5 (AXDLEBR3-3): before its trace file is written
	{
		return;
	}
#endif

	idStreamTrace trace;
	idFile_Memory saveFile( "testSaveTrace" ), stringsFile( "testSaveTrace_strings" );
	SaveTraced( trace, saveFile, stringsFile );
	gameLocal.Printf( "testSaveTraceWrite: %s\n", trace.WriteFile( args.Argv( 1 ) ) ? "done" : "FAIL: can't write the file" );
}

/*
==================
Cmd_TestSaveTraceCompare_f

K5: the current state's write trace against one an earlier build wrote; an order or type change shows per class and
position. Both should come from the same map at the same moment, or state differences show as well.
==================
*/
static void Cmd_TestSaveTraceCompare_f( const idCmdArgs& args )
{
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "usage: testSaveTraceCompare <file written by testSaveTraceWrite> (under fs_savepath, or an absolute path in quotes)\n" );
		return;
	}
	if( !CanTraceSave( "testSaveTraceCompare" ) )
	{
		return;
	}
#if defined( USE_SOUND_MIXER )
	if( DleDiagnosticSaveRefused( "testSaveTraceCompare" ) )	//puncho - DLE r5 (AXDLEBR3-3): no save of it is traced
	{
		return;
	}
#endif

	idStreamTrace before;
	if( !before.ReadFile( args.Argv( 1 ) ) )
	{
		gameLocal.Printf( "testSaveTraceCompare: FAIL: no trace to compare against\n" );
		return;
	}
	idStreamTrace now;
	idFile_Memory saveFile( "testSaveTrace" ), stringsFile( "testSaveTrace_strings" );
	SaveTraced( now, saveFile, stringsFile );
	const int classesDiffer = idStreamTrace::CompareClasses( before, now );
	gameLocal.Printf( "testSaveTraceCompare: %s: %d classes differ\n", ( classesDiffer == 0 ) ? "PASS" : "FAIL", classesDiffer );
}

/*
==================
Cmd_TestSnapTraceCompare_f

K4: a host's net_snapTrace file against a client's. This peer's own trace stops first, since it may be one of them.
==================
*/
static void Cmd_TestSnapTraceCompare_f( const idCmdArgs& args )
{
	if( args.Argc() < 3 )
	{
		gameLocal.Printf( "usage: testSnapTraceCompare <host trace> <client trace> (under fs_savepath, or absolute paths in quotes)\n" );
		return;
	}
	cvarSystem->SetCVarString( "net_snapTrace", "" );
	snapshotTrace.Close();
	const int failures = idSnapshotTrace::Compare( args.Argv( 1 ), args.Argv( 2 ) );
	gameLocal.Printf( "testSnapTraceCompare: %s: %d client reads failed\n", ( failures == 0 ) ? "PASS" : "FAIL", failures );
}
//puncho end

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
static void Cmd_TestSpawnRead_f( const idCmdArgs& args )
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
static void Cmd_TestSpawnChurn_f( const idCmdArgs& args )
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

static void Cmd_TestSpawnFill_f( const idCmdArgs& args )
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
static void Cmd_TestDeclRemap_f( const idCmdArgs& args )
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
static void Cmd_TestLaunch_f( const idCmdArgs& args )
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
static void Cmd_TestUnspectate_f( const idCmdArgs& args )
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
static void Cmd_TestEntState_f( const idCmdArgs& args )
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
static void Cmd_TestHitClaim_f( const idCmdArgs& args )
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
static void Cmd_TestSnapSubmit_f( const idCmdArgs& args )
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

/*
==================
Cmd_RecordViewNotes_f
==================
*/
static void Cmd_RecordViewNotes_f( const idCmdArgs& args )
{
	idPlayer* player;
	idVec3 origin;
	idMat3 axis;

	if( args.Argc() <= 3 )
	{
		return;
	}

	player = gameLocal.GetLocalPlayer();
	if( !player )
	{
		return;
	}

	player->GetViewPos( origin, axis );

	// Argv(1) = filename for map (viewnotes/mapname/person)
	// Argv(2) = note number (person0001)
	// Argv(3) = comments

	idStr str = args.Argv( 1 );
	str.SetFileExtension( ".txt" );

	idFile* file = fileSystem->OpenFileAppend( str );

	if( file )
	{
		file->WriteFloatString( "\"view\"\t( %s )\t( %s )\r\n", origin.ToString(), axis.ToString() );
		file->WriteFloatString( "\"comments\"\t\"%s: %s\"\r\n\r\n", args.Argv( 2 ), args.Argv( 3 ) );
		fileSystem->CloseFile( file );
	}

	idStr viewComments = args.Argv( 1 );
	viewComments.StripLeading( "viewnotes/" );
	viewComments += " -- Loc: ";
	viewComments += origin.ToString();
	viewComments += "\n";
	viewComments += args.Argv( 3 );

	// TODO_SPARTY: removed old hud need to find a way of doing this with the new hud
	//player->hud->SetStateString( "viewcomments", viewComments );
	//player->hud->HandleNamedEvent( "showViewComments" );
}

/*
==================
Cmd_CloseViewNotes_f
==================
*/
static void Cmd_CloseViewNotes_f( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();

	if( !player )
	{
		return;
	}

	// TODO_SPARTY: removed old hud need to find a way of doing this with the new hud
	//player->hud->SetStateString( "viewcomments", "" );
	//player->hud->HandleNamedEvent( "hideViewComments" );
}

/*
==================
Cmd_ShowViewNotes_f
==================
*/
static void Cmd_ShowViewNotes_f( const idCmdArgs& args )
{
	static idLexer parser( LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOSTRINGCONCAT | LEXFL_NOFATALERRORS );
	idToken	token;
	idPlayer* player;
	idVec3 origin;
	idMat3 axis;

	player = gameLocal.GetLocalPlayer();

	if( !player )
	{
		return;
	}

	if( !parser.IsLoaded() )
	{
		idStr str = "viewnotes/";
		str += gameLocal.GetMapName();
		str.StripFileExtension();
		str += "/";
		if( args.Argc() > 1 )
		{
			str += args.Argv( 1 );
		}
		else
		{
			str += "comments";
		}
		str.SetFileExtension( ".txt" );
		if( !parser.LoadFile( str ) )
		{
			gameLocal.Printf( "No view notes for %s\n", gameLocal.GetMapName() );
			return;
		}
	}

	if( parser.ExpectTokenString( "view" ) && parser.Parse1DMatrix( 3, origin.ToFloatPtr() ) &&
			parser.Parse1DMatrix( 9, axis.ToFloatPtr() ) && parser.ExpectTokenString( "comments" ) && parser.ReadToken( &token ) )
	{

		// TODO_SPARTY: removed old hud need to find a way of doing this with the new hud
		//player->hud->SetStateString( "viewcomments", token );
		//player->hud->HandleNamedEvent( "showViewComments" );
		player->Teleport( origin, axis.ToAngles(), NULL );
	}
	else
	{
		parser.FreeSource();
		// TODO_SPARTY: removed old hud need to find a way of doing this with the new hud
		//player->hud->HandleNamedEvent( "hideViewComments" );
		return;
	}
}

/*
=================
FindEntityGUIs

helper function for Cmd_NextGUI_f.  Checks the passed entity to determine if it
has any valid gui surfaces.
=================
*/
bool FindEntityGUIs( idEntity* ent, const modelSurface_t** surfaces,  int maxSurfs, int& guiSurfaces )
{
	renderEntity_t*			renderEnt;
	idRenderModel*			renderModel;
	const modelSurface_t*	surf;
	const idMaterial*		shader;
	int						i;

	assert( surfaces != NULL );
	assert( ent != NULL );

	if( maxSurfs <= 0 )
	{
		guiSurfaces = 0;
		return false;
	}

	memset( surfaces, 0x00, sizeof( modelSurface_t* ) * maxSurfs );
	guiSurfaces = 0;

	renderEnt  = ent->GetRenderEntity();
	renderModel = renderEnt->hModel;
	if( renderModel == NULL )
	{
		return false;
	}

	for( i = 0; i < renderModel->NumSurfaces(); i++ )
	{
		surf = renderModel->Surface( i );
		if( surf == NULL )
		{
			continue;
		}
		shader = surf->shader;
		if( shader == NULL )
		{
			continue;
		}
		if( shader->GetEntityGui() > 0 )
		{
			if( guiSurfaces < maxSurfs )
			{
				surfaces[ guiSurfaces++ ] = surf;
			}
			else
			{
				break;
			}
		}
	}

	return ( guiSurfaces != 0 );
}

/*
=================
Cmd_NextGUI_f
=================
*/
void Cmd_NextGUI_f( const idCmdArgs& args )
{
	idVec3					origin;
	idAngles				angles;
	idPlayer*				player;
	idEntity*				ent;
	int						guiSurfaces;
	bool					newEnt;
	renderEntity_t*			renderEnt;
	int						surfIndex;
	srfTriangles_t*			geom;
	idVec3					normal;
	idVec3					center;
	const modelSurface_t*	surfaces[ MAX_RENDERENTITY_GUI ];

	player = gameLocal.GetLocalPlayer();
	if( !player || !gameLocal.CheatsOk() )
	{
		return;
	}

	if( args.Argc() != 1 )
	{
		gameLocal.Printf( "usage: nextgui\n" );
		return;
	}

	// start at the last entity
	ent = gameLocal.lastGUIEnt.GetEntity();

	// see if we have any gui surfaces left to go to on the current entity.
	guiSurfaces = 0;
	newEnt = false;
	if( ent == NULL )
	{
		newEnt = true;
	}
	else if( FindEntityGUIs( ent, surfaces, MAX_RENDERENTITY_GUI, guiSurfaces ) == true )
	{
		if( gameLocal.lastGUI >= guiSurfaces )
		{
			newEnt = true;
		}
	}
	else
	{
		// no actual gui surfaces on this ent, so skip it
		newEnt = true;
	}

	if( newEnt == true )
	{
		// go ahead and skip to the next entity with a gui...
		if( ent == NULL )
		{
			ent = gameLocal.spawnedEntities.Next();
		}
		else
		{
			ent = ent->spawnNode.Next();
		}

		for( ; ent != NULL; ent = ent->spawnNode.Next() )
		{
			if( ent->spawnArgs.GetString( "gui", NULL ) != NULL )
			{
				break;
			}

			if( ent->spawnArgs.GetString( "gui2", NULL ) != NULL )
			{
				break;
			}

			if( ent->spawnArgs.GetString( "gui3", NULL ) != NULL )
			{
				break;
			}

			// try the next entity
			gameLocal.lastGUIEnt = ent;
		}

		gameLocal.lastGUIEnt = ent;
		gameLocal.lastGUI = 0;

		if( !ent )
		{
			gameLocal.Printf( "No more gui entities. Starting over...\n" );
			return;
		}
	}

	if( FindEntityGUIs( ent, surfaces, MAX_RENDERENTITY_GUI, guiSurfaces ) == false )
	{
		gameLocal.Printf( "Entity \"%s\" has gui properties but no gui surfaces.\n", ent->name.c_str() );
	}

	if( guiSurfaces == 0 )
	{
		gameLocal.Printf( "Entity \"%s\" has gui properties but no gui surfaces!\n", ent->name.c_str() );
		return;
	}

	gameLocal.Printf( "Teleporting to gui entity \"%s\", gui #%d.\n" , ent->name.c_str(), gameLocal.lastGUI );

	renderEnt = ent->GetRenderEntity();
	surfIndex = gameLocal.lastGUI++;
	geom = surfaces[ surfIndex ]->geometry;
	if( geom == NULL )
	{
		gameLocal.Printf( "Entity \"%s\" has gui surface %d without geometry!\n", ent->name.c_str(), surfIndex );
		return;
	}

	const idVec3& v0 = geom->verts[geom->indexes[0]].xyz;
	const idVec3& v1 = geom->verts[geom->indexes[1]].xyz;
	const idVec3& v2 = geom->verts[geom->indexes[2]].xyz;

	const idPlane plane( v0, v1, v2 );

	normal = plane.Normal() * renderEnt->axis;
	center = geom->bounds.GetCenter() * renderEnt->axis + renderEnt->origin;

	origin = center + ( normal * 32.0f );
	origin.z -= player->EyeHeight();
	normal *= -1.0f;
	angles = normal.ToAngles();

	//	make sure the player is in noclip
	player->noclip = true;
	player->Teleport( origin, angles, NULL );
}

void Cmd_SetActorState_f( const idCmdArgs& args )
{

	if( args.Argc() != 3 )
	{
		common->Printf( "usage: setActorState <entity name> <state>\n" );
		return;
	}

	idEntity* ent;
	ent = gameLocal.FindEntity( args.Argv( 1 ) );
	if( !ent )
	{
		gameLocal.Printf( "entity not found\n" );
		return;
	}


	if( !ent->IsType( idActor::Type ) )
	{
		gameLocal.Printf( "entity not an actor\n" );
		return;
	}

	idActor* actor = ( idActor* )ent;
	actor->PostEventMS( &AI_SetState, 0, args.Argv( 2 ) );
}

#if 0
// not used
static void ArgCompletion_DefFile( const idCmdArgs& args, void( *callback )( const char* s ) )
{
	cmdSystem->ArgCompletion_FolderExtension( args, callback, "def/", true, ".def", NULL );
}
#endif

/*
===============
Cmd_TestId_f
outputs a string from the string table for the specified id
===============
*/
void Cmd_TestId_f( const idCmdArgs& args )
{
	idStr	id;
	int		i;
	if( args.Argc() == 1 )
	{
		common->Printf( "usage: testid <string id>\n" );
		return;
	}

	for( i = 1; i < args.Argc(); i++ )
	{
		id += args.Argv( i );
	}
	if( idStr::Cmpn( id, STRTABLE_ID, STRTABLE_ID_LENGTH ) != 0 )
	{
		id = STRTABLE_ID + id;
	}
	gameLocal.mpGame.AddChatLine( idLocalization::GetString( id ), "<nothing>", "<nothing>", "<nothing>" );
}


#if defined( USE_SOUND_MIXER )
// puncho - DLE2b (R-DLE-2): declared here so the light and AF editors' opening branches can hand over to
// puncho - DLE2b (R-DLE-2): the sound editor (2c); the definition follows Cmd_ShowAfEditor_f
void Cmd_EditSounds_f( const idCmdArgs& args );
#endif

// RB begin
void Cmd_EditLights_f( const idCmdArgs& args )
{
	// TRACK J ( J-d editor, C14 ): the editor flies the player, and on closing puts noclip back as it found it. It used to
	// toggle noclip both ways, which turned it OFF for a designer already flying when the editor opened
	static bool noclipBeforeEditor = false;
	idPlayer* player = gameLocal.GetLocalPlayer();
	const bool opening = !ImGuiTools::LightEditorIsOpen();

	// EA-4: the editor's own state decides the direction, not g_editEntityMode, which editAFs or a
	// hand-set value can change while the light editor is open (the toggle must always close it)
	if( !ImGuiTools::LightEditorIsOpen() )
	{
#if defined( USE_SOUND_MIXER )
		// puncho - DLE2c (R-DLE-2): hand over from the sound editor first; if its close was cancelled the
		// puncho - DLE2c (R-DLE-2): session stays open and the light editor must not take the input
		// puncho - DLE r2 (AXDLEB-16): the close remembers it was for the light editor, and opens it once resolved
		if( ImGuiTools::SoundEditor::Instance().IsSessionOpen()
				&& SoundEditorCloseFor( ImGuiTools::DLE_REQUEST_LIGHT ) == ImGuiTools::SOUND_CANCELLED )
		{
			return;
		}
#endif
		if( player != NULL )
		{
			noclipBeforeEditor = player->noclip;
		}
		g_editEntityMode.SetInteger( 1 );

		// turn off com_smp multithreading so we can load and check light textures on main thread
		com_editors |= EDITOR_LIGHT;

		// no light selected, mouse kept by the game; le_startEasy 1 opens the easy overlay, else a pick opens the panel
		ImGuiTools::LightEditorOpen();
	}
	else
	{
		// S4 / D30 / D48: revert and deselect, then close; leaving never writes the .map. The latch
		// reset must come before Close, which may run when ImGui is already gone
		// TRACK J ( J-d editor, V3 ): EDITOR_LIGHT is cleared BEFORE the Close. LightEditor::Close reads it to tell this
		// close, the mapper's ( the list of what was applied on this map is kept for the next editLights ), from a map
		// shutdown's ( idGameLocal::MapShutdown closes with the flag still set: the list goes with the map )
		ImGuiTools::LightEditorDeselect();
		ImGuiHook::ResetInputLatches();
		com_editors &= ~EDITOR_LIGHT;
		ImGuiTools::LightEditorClose();

		g_editEntityMode.SetInteger( 0 );

		// turn off light debug drawing in the render backend
		r_singleLight.SetInteger( -1 );
		r_showLights.SetInteger( 0 );
	}

	// put player into fly mode; out of it again only if the editor put the player in
	if( player != NULL && player->noclip != ( opening ? true : noclipBeforeEditor ) )
	{
		Cmd_Noclip_f( args );
	}
}

/*
==================
Cmd_LightEditorSelect_f

TRACK J ( J-d editor ): le_select NAME picks the light NAME in the open light editor, as aiming at it and clicking does, so a
script or the capture rig ( which cannot click ) can open the panel on a light
==================
*/
static void Cmd_LightEditorSelect_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "usage: le_select <light name>   ( the light editor must be open: editLights )\n" );
		return;
	}
	if( !ImGuiTools::LightEditorIsOpen() )
	{
		common->Printf( "le_select: the light editor is not open ( editLights )\n" );
		return;
	}
	idEntity* ent = gameLocal.FindEntity( args.Argv( 1 ) );
	if( ent == NULL || !ent->IsType( idLight::Type ) )
	{
		common->Printf( "le_select: no light named '%s'\n", args.Argv( 1 ) );
		return;
	}
	// TRACK J ( J-d editor, V1 ): the panel, whatever mode the editor is in: in easy mode the pick went to AUTO, which at once
	// aimed a spot or a sun where the player looked. And the light editor itself, not ShowEditingDialog, which asks
	// g_editEntityMode and opens the sound editor's dialog when editAFs or a hand-set value changed it
	cmdSystem->BufferCommandText( CMD_EXEC_NOW, "le_panel\n" );
	gameEdit->ClearEntitySelection();
	gameEdit->AddSelectedEntity( ent );
	common->InitTool( EDITOR_LIGHT, &ent->spawnArgs, ent );
}

// RB end

// SP begin
void Cmd_ShowAfEditor_f( const idCmdArgs& args )
{
	if( g_editEntityMode.GetInteger() != 3 )
	{
#if defined( USE_SOUND_MIXER )
		// puncho - DLE2c (R-DLE-2): hand over from the sound editor first; if its close was cancelled the
		// puncho - DLE2c (R-DLE-2): session stays open and the AF editor must not take the input
		// puncho - DLE r2 (AXDLEB-16): the close remembers it was for the AF editor, and opens it once resolved
		if( ImGuiTools::SoundEditor::Instance().IsSessionOpen()
				&& SoundEditorCloseFor( ImGuiTools::DLE_REQUEST_AF ) == ImGuiTools::SOUND_CANCELLED )
		{
			return;
		}
#endif
		g_editEntityMode.SetInteger( 3 );
		com_editors |= EDITOR_AF;
		ImGuiTools::AfEditor::Instance().Init();
		ImGuiTools::AfEditor::Instance().ShowIt( true );
	}
	else
	{
		g_editEntityMode.SetInteger( 0 );
		com_editors &= ~EDITOR_AF;
		ImGuiTools::AfEditor::Instance().ShowIt( false );
		ImGuiTools::SetReleaseToolMouse( false );
	}
}
// SP end

#if defined( USE_SOUND_MIXER )
// puncho - DLE2d (R-DLE-2): the one sound-editor close (AXDLES4-2); the editSounds toggle and the panel's
// window X run it with false, the 2e/2f/2g forced exits from Game_local with true; DLE r2 (AXDLEB-16): 'request'
// is what an ordinary close is for, kept by a dirty session until its prompt resolves
static ImGuiTools::ESoundCloseResult SoundEditorCloseWith( bool forced, int request )
{
	idPlayer*	player;

	// puncho - DLE2e (R-DLE-2): a close with no session open changes nothing; a stray or repeated call must
	// not restore the reset noclip latch or clear mode 2 and the sound bit
	if( !ImGuiTools::SoundEditor::Instance().IsSessionOpen() )
	{
		return ImGuiTools::SOUND_CLOSED;
	}

	// puncho - DLE2d (R-DLE-2): latch the noclip before a clean close resets the latches
	const bool	prevNoclip = ImGuiTools::SoundEditor::Instance().PrevNoclip();

	const ImGuiTools::ESoundCloseResult	result =
		ImGuiTools::SoundEditor::Instance().SetSessionOpen( false, forced, request );
	if( result == ImGuiTools::SOUND_CANCELLED )
	{
		gameLocal.Printf( "sound editor: an unsaved draft keeps the editor open\n" );
		return result;
	}

	// puncho - DLE r2 (AXDLEB-17): release only what the session owns: mode 2 (another tool may have taken the shared
	// mode), the sound bit, and the noclip it found, restored directly (the cheat-gated noclip command refuses a
	// dead player); the session's own close restored the cursor and cleared the held input
	if( g_editEntityMode.GetInteger() == 2 )
	{
		g_editEntityMode.SetInteger( 0 );
	}
	com_editors &= ~EDITOR_SOUND;
	player = gameLocal.GetLocalPlayer();
	if( player )
	{
		player->noclip = prevNoclip;
	}
	return result;
}

ImGuiTools::ESoundCloseResult SoundEditorCloseSession( bool forced )
{
	return SoundEditorCloseWith( forced, ImGuiTools::DLE_REQUEST_CLOSE );
}

// puncho - DLE r2 (AXDLEB-16): the light and AF editors' hand-over close
ImGuiTools::ESoundCloseResult SoundEditorCloseFor( int request )
{
	return SoundEditorCloseWith( false, request );
}

// puncho - DLE r2 (AXDLEB-16): the resolved request, run by the editor's tic once every scope is clean: the session
// closes, then the tool asked for opens through its own command, so nothing posted can open it after a teardown
void SoundEditorCompleteRequest( int request )
{
	if( SoundEditorCloseWith( false, request ) == ImGuiTools::SOUND_CANCELLED )
	{
		return;
	}
	idCmdArgs	args;
	if( request == ImGuiTools::DLE_REQUEST_LIGHT )
	{
		Cmd_EditLights_f( args );
	}
	else if( request == ImGuiTools::DLE_REQUEST_AF )
	{
		Cmd_ShowAfEditor_f( args );
	}
}

// puncho - DLE2b (R-DLE-2): the editSounds command (R-DLE-2); the session's own state decides the
// puncho - DLE2b (R-DLE-2): direction, like the light editor's toggle, and the light and AF editors hand
// puncho - DLE2b (R-DLE-2): over to and from it (2c)
void Cmd_EditSounds_f( const idCmdArgs& args )
{
	idPlayer*		player;

	if( ImGuiTools::SoundEditor::Instance().IsSessionOpen() )
	{
		// puncho - DLE2d (R-DLE-2): the one close path; a cancelled close keeps the session and its input
		SoundEditorCloseSession( false );
		return;
	}

	// puncho - DLE2b (R-DLE-2): opening; it needs the local player of a loaded single-player map
	// puncho - DLE r2 (AXDLEB-17): an active single-player game, never multiplayer (where a local player exists too)
	if( common->IsMultiplayer() || gameLocal.GameState() != GAMESTATE_ACTIVE )
	{
		gameLocal.Printf( "editSounds: needs an active single-player game\n" );
		return;
	}
	player = gameLocal.GetLocalPlayer();
	if( !player || player->health <= 0 )
	{
		gameLocal.Printf( "editSounds: needs a living local player in a loaded single-player map\n" );
		return;
	}

	// puncho - DLE2b (R-DLE-2): recreate the selection helper if a local restart freed it; Game_local.cpp
	// puncho - DLE2b (R-DLE-2): allocates it with the same idiom, before mode 2 or the session take input
	if( !gameLocal.editEntities )
	{
		gameLocal.editEntities = new( TAG_GAME ) idEditEntities;
	}

	// puncho - DLE2b (R-DLE-2): hand over from the other editors; each close leaves mode 0 and its bit clear
	// puncho - DLE r2 (AXDLEB-17): the AF editor by its actual owner state (its panel or its bit), not the shared mode
	// the light editor's close has just reset
	if( ImGuiTools::LightEditorIsOpen() )
	{
		Cmd_EditLights_f( args );
	}
	if( ImGuiTools::AfEditor::Instance().IsShown() || ( com_editors & EDITOR_AF ) )
	{
		if( g_editEntityMode.GetInteger() == 3 )
		{
			g_editEntityMode.SetInteger( 0 );
		}
		com_editors &= ~EDITOR_AF;
		ImGuiTools::AfEditor::Instance().ShowIt( false );
		ImGuiTools::SetReleaseToolMouse( false );
	}

	g_editEntityMode.SetInteger( 2 );
	com_editors |= EDITOR_SOUND;
	ImGuiTools::SoundEditor::Instance().SetSessionOpen( true, false, ImGuiTools::DLE_REQUEST_NONE );

	// puncho - DLE r2 (AXDLEB-17): the noclip found, restored directly on close; the session's fly mode is set
	// directly too (the cursor is latched by the open itself)
	ImGuiTools::SoundEditor::Instance().RecordInputLatches( player->noclip );
	player->noclip = true;
}
#endif

/*
=================
idGameLocal::InitConsoleCommands

Let the system know about all of our commands
so it can perform tab completion
=================
*/
static void Cmd_ListMap_f( const idCmdArgs& args )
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

static void Cmd_WorldTime_f( const idCmdArgs& args )
{
	gameLocal.Printf( "worldTime %lld base %lld map %s time %d\n", ( long long )gameLocal.GetWorldTime(), ( long long )gameLocal.worldTimeBase, gameLocal.GetMapName(), gameLocal.time );
}

#if !defined( ID_RETAIL )	//puncho - dev guard (P2 review): the collision and clip self-tests are test scaffolding
static void Cmd_CMSelfTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}
	collisionModelManager->SelfTest( args.Argc() > 1 ? atoi( args.Argv( 1 ) ) : 10000, args.Argc() > 2 ? atoi( args.Argv( 2 ) ) : 1 );
}

static void Cmd_ClipSelfTest_f( const idCmdArgs& args )
{
	if( !gameLocal.CheatsOk() )
	{
		return;
	}
	gameLocal.clip.SelfTest( args.Argc() > 1 ? atoi( args.Argv( 1 ) ) : 10000, args.Argc() > 2 ? atoi( args.Argv( 2 ) ) : 1 );
}
#endif

static void Cmd_CheckPVSAreas_f( const idCmdArgs& args )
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

static void Cmd_ListDormancy_f( const idCmdArgs& args )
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

static void Cmd_RunScriptFunction_f( const idCmdArgs& args )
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

static void Cmd_RecordTest_f( const idCmdArgs& args )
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

static void Cmd_ListMapRecords_f( const idCmdArgs& args )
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

static void Cmd_SetWorldTime_f( const idCmdArgs& args )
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

static void Cmd_DumpMapState_f( const idCmdArgs& args )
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
static void Cmd_RecordDump_f( const idCmdArgs& args )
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

static void Cmd_ListTransition_f( const idCmdArgs& args )
{
	gameLocal.ListTransition();
}

#if !defined( ID_RETAIL )	//puncho - dev guard (P2b.1.1a): the transition fixtures are test scaffolding
bool QueueTransitionTestParty( const mapTransition_t& request, bool farPeer );

static void Cmd_TestPartyPlacement_f( const idCmdArgs& args )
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

static void Cmd_TransitionTest_f( const idCmdArgs& args )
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

void MapGraphCheck_f( const idCmdArgs& args );
void CorpseFixture_f( const idCmdArgs& args );
#if !defined( ID_RETAIL )
void AASVis_Command_f( const idCmdArgs& args );	//puncho - Phase 2C K5.3 ( ai/AAS_vis.cpp )
#endif

//puncho start - R1.1: non-retail event census and incremental pool/pass refusal fixtures
#if !defined( ID_RETAIL )
static void Cmd_ListEvents_f( const idCmdArgs& args )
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

static void Cmd_EventStorm_f( const idCmdArgs& args )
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

static void Cmd_EventChain_f( const idCmdArgs& args )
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
#endif
//puncho end

void idGameLocal::InitConsoleCommands()
{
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
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "cm_selfTest", Cmd_CMSelfTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "seeded collision bounds, contents, rotation and wrap tests" );
	cmdSystem->AddCommand( "clipSelfTest", Cmd_ClipSelfTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "seeded clip gather wrap test" );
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
	cmdSystem->AddCommand( "give",					Cmd_Give_f,					CMD_FL_GAME | CMD_FL_CHEAT,	"gives one or more items" );
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "giveClient",			Cmd_GiveClient_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"giveClient <clientNum> <item> ...: give for any player (a host arming a joiner)" );	//puncho - P2b.0.1e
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
#if !defined( ID_RETAIL )
	cmdSystem->AddCommand( "aasVis",				AASVis_Command_f,			CMD_FL_GAME | CMD_FL_CHEAT,	"the AAS visualizer (aasVis_mode draws; aasVis alone lists the commands): route, area, types, problems, goto, next, prev, dump, pts, monster, anchor, refresh" );	//puncho - Phase 2C K5.3
#endif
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
