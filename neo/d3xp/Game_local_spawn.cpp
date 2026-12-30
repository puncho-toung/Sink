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
#include "../idlib/MapInline.h"	//puncho - P2b.1.10b: dmap's inline rule, shared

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

	// handles weapon / HUD / PDA icons
	static const char* const iconKeys[] = { "icon", "hudIcon", "pdaIcon" };
	for( int i = 0; i < 3; i++ )
	{
		kv = dict->FindKey( iconKeys[i] );
		if( kv != NULL && kv->GetValue().Length() )
		{
			declManager->FindMaterial( kv->GetValue() );
		}
	}

	// handles breakable replacement models (e.g. idDamagable / idMoveable "broken")
	kv = dict->FindKey( "broken" );
	if( kv != NULL && kv->GetValue().Length() && !kv->GetValue().IsNumeric() )
	{
		if( declManager->FindType( DECL_MODELDEF, kv->GetValue(), false ) == NULL )
		{
			renderModelManager->CheckModel( kv->GetValue() );
		}
	}

	// handles decal_* material keys while skipping numeric parameters like decal_size / decal_scale
	kv = dict->MatchPrefix( "decal_", NULL );
	while( kv != NULL )
	{
		if( kv->GetValue().Length()
				&& idStr::Icmp( kv->GetKey(), "decal_size" ) != 0
				&& idStr::Icmp( kv->GetKey(), "decal_scale" ) != 0
				&& !kv->GetValue().IsNumeric() )
		{
			declManager->FindMaterial( kv->GetValue(), false );
		}
		kv = dict->MatchPrefix( "decal_", kv );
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
	if( type.IsType( idDebris::Type ) || type.IsType( idDestructPiece::Type ) )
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
		SJ_EntityClipsChanged( ent, true );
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
		if( classdef.IsType( idDestructPiece::Type ) )
		{
			static_cast<idDestructPiece*>( obj )->SpawnPiece();
		}
		else if( classdef.IsType( idFluidContainer::Type ) )
		{
			static_cast<idFluidContainer*>( obj )->SpawnContainer();
		}
		else
		{
			obj->CallSpawn();
		}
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

		if( obj->IsType( idDestructPiece::Type ) )
		{
			static_cast<idDestructPiece*>( obj )->SpawnPiece();
		}
		else if( obj->IsType( idFluidContainer::Type ) )
		{
			static_cast<idFluidContainer*>( obj )->SpawnContainer();
		}
		else
		{
			obj->CallSpawn();
		}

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
	idHashIndex aasRefsHash;
	idList<aasMapStaticRef_t> aasRefs;
	AAS_BuildMapStaticRefs( mapFile, aasRefsHash, aasRefs );
	int eligible = 0;
	int rowEligible = 0;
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
		idStr rowReason;
		const bool isRowEligible = AAS_MapStaticPropRowEligible( mapFile, e, aasRefsHash, aasRefs, FindEntityDefDict( classname, false ), rowReason );
		rowEligible += isRowEligible ? 1 : 0;
		const int activeRow = staticProps.MapEntityToRow( e );
		const char* inlineReason;
		inlined += MapInlineEligible( mapFile->GetEntity( 0 )->epairs, args, inlineReason );
		idEntity* live = FindEntity( args.GetString( "name" ) );
		Printf( "map static %i %s entity %i: %s [propRow=%s%s]\n", e, args.GetString( "name" ), live ? live->entityNumber : -1, reason.c_str(), rowReason.c_str(), activeRow >= 0 ? va( " row=%i", activeRow ) : "" );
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
	Printf( "map statics: %i eligible for staticPropRows (%i active, %" PRIuSIZE " bytes, active=%i mapKey=%i)\n",
			rowEligible, staticProps.Num(), staticProps.MemoryBytes(), staticPropRowsActive ? 1 : 0, staticPropRowsMapKey ? 1 : 0 );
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
	BindAndLinkStaticProps( world != NULL ? static_cast<idEntity*>( world ) : entities[ ENTITYNUM_WORLD ] );

	num = 1;
	inhibit = 0;
	const unsigned int graphInhibited = idMapGraphDirector::inhibited;	//puncho - P2b.1.10f: the map graph's share, printed below
	int skippedStatics = 0;
	int skippedStaticPropRows = 0;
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

		// WP-AD8: skip-in-place compact static-prop rows without mutating idMapFile::entities
		if( staticProps.IsMapEntityRow( i ) )
		{
			inhibit++;
			skippedStaticPropRows++;
			continue;
		}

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
	if( skipStatics || skippedStaticPropRows > 0 )
	{
		Printf( "...%i entities spawned, %i inhibited (%u by the map graph, %i statics skipped, %i static prop rows)\n\n",
				num, inhibit, idMapGraphDirector::inhibited - graphInhibited, skippedStatics, skippedStaticPropRows );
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
	const int maxGather = clip.GetMaxGatherClipModels();
	idScratchScope scratch( "idGameLocal::KillBox" );
	idClipModel** clipModels = scratch.Alloc< idClipModel* >( maxGather );
	num = clip.ClipModelsTouchingBounds( phys->GetAbsBounds(), phys->GetClipMask(), clipModels, maxGather );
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
