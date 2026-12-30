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

extern idCVar com_concurrencyStats; //puncho - P0
extern idCVar g_projectileCatchUp;
idCVar net_usercmd_timing_debug( "net_usercmd_timing_debug", "0", CVAR_BOOL, "Print messages about usercmd timing." );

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

// MP-E1: fixed zero-alloc scratch arrays for RunPhaseBlock() (game thread only)
struct aiLodScratch_t
{
	int		entityNum;
	int		spawnId;
	float	distSqr;
	int		estUnits;
	int		fromTime;
	byte	tier;
	byte	natTier;
	byte	natPeriod;
	bool	inPVS;
	bool	reset;
	bool	forced;
	bool	urgent;
	bool	due;
	bool	mustRun;
	bool	admit;
};

static int				s_lodAwakeIdx[ MAX_GENTITIES ];
static aiLodScratch_t	s_lodEntries[ MAX_GENTITIES ];
static int				s_lodTier0Idx[ MAX_GENTITIES ];
static bool				s_lodWasOn = false;
static int				s_lodLastFramenum = -1;

class idSortLodDist : public idSort_Quick< int, idSortLodDist >
{
public:
	int Compare( const int& a, const int& b ) const
	{
		const float da = s_lodEntries[ a ].distSqr;
		const float db = s_lodEntries[ b ].distSqr;
		if( da < db )
		{
			return -1;
		}
		if( da > db )
		{
			return 1;
		}
		return s_lodEntries[ a ].entityNum - s_lodEntries[ b ].entityNum;
	}
};

static void SyncSkippedAIAttachments( idAI* ai, int time )
{
	if( ai->GetTeamMaster() != ai )
	{
		return;
	}
	for( idEntity* part = ai->GetNextTeamEntity(); part != NULL; part = part->GetNextTeamEntity() )
	{
		if( part->GetBindMaster() == ai && part->GetBindJoint() != INVALID_JOINT )
		{
			idPhysics* phys = part->GetPhysics();
			if( phys == NULL )
			{
				continue;
			}
			const bool isStatic = phys->IsType( idPhysics_Static::Type ) || phys->IsType( idPhysics_StaticMulti::Type );
			const bool isBoundRigid = phys->IsType( idPhysics_RigidBody::Type );
			if( !isStatic && !isBoundRigid )
			{
				continue;
			}
			const int stepMs = gameLocal.time - gameLocal.previousTime;
			if( phys->Evaluate( stepMs, time ) )
			{
				part->UpdateVisuals();
				part->Present();
				if( part->IsType( idAFAttachment::Type ) )
				{
					static_cast< idAFAttachment* >( part )->LinkCombat();
				}
			}
		}
	}
}

static void RunLodAIPhase( idAI* ai, int phase, int fromTime, int time, bool profile, int* const usPhase[ 4 ], aiTicStats_t& aiStats, aiHudStats_t& aiHudStats )
{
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
			ai->ThinkSense( fromTime, time );
			break;
		case 1:
			ai->ThinkDecide( fromTime, time, true );
			break;
		case 2:
			ai->ThinkMove( fromTime, time, true );
			break;
		default:
			ai->ThinkPresent( fromTime, time );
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

/*
================
idGameLocal::RunPhaseBlock

  ai_thinkPhases (plans/map-graph/stages/S2b-2-entity-tables.md §8 P2b.2.6, K10): the group-1 mirror walk calls this at
  its first HOT_PHASED row, and every phased group-1 row from that slot on (the members) thinks here as one block, in
  entity order: phase 0 the lifted CheckDormant, sampled once (a sleeper stays out for the tic, so a same-tic wake takes
  effect next tic), then ThinkSense, ThinkDecide (a member's pain flags cleared right after its own decide), ThinkMove and
  ThinkPresent, each over every awake member before the next. Under MP-E1 (entityHot.lodOn), awake AI are tiered by
  distance/PVS/urgency, capped by ai_lodFullMax and the per-tic budget, and run over exact [fromTime, time] intervals.
  A member whose slot now holds another spawn id, or none, runs no later phase; a replacement thinks whole when the walk
  meets it. Returns the members, sleepers included.
================
*/
int idGameLocal::RunPhaseBlock()
{
	const bool timed = passTag == PASS_TAG_WALK;
	const double start = timed ? Sys_GetClockTicks() : 0.0;

	// Re-evaluate every group-1 HOT_PHASED row regardless of previous tic's HOT_SKIP
	aiPhaseCount = 0;
	for( int i = entityHot.activeCursor; i < entityHot.activeNum; i++ )
	{
		const int n = entityHot.activeOrder[ i ];
		if( n >= 0 && ( entityHot.think[ n ].bits & ( HOT_PHASED | HOT_TIMEGROUP2 ) ) == HOT_PHASED )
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
			if( entityHot.lodOn && entities[ n ] == ent && ( ( spawnIds[ n ] << GENTITYNUM_BITS ) | n ) == aiPhaseOrder[ k ] )
			{
				static_cast< idAI* >( ent )->FlushLodSleepInterval( previousTime );
				entityHot.SetAITierAndSkip( n, 0, false );
			}
			continue;
		}
		if( entities[ n ] != ent || ( ( spawnIds[ n ] << GENTITYNUM_BITS ) | n ) != aiPhaseOrder[ k ] )
		{
			continue;
		}
		s_lodAwakeIdx[ awake++ ] = k;
	}

	if( !entityHot.lodOn )
	{
		s_lodWasOn = false;
		for( int k = 0; k < aiPhaseCount; k++ )
		{
			const int n = aiPhaseOrder[ k ] & ( MAX_GENTITIES - 1 );
			if( ( entityHot.think[ n ].bits & HOT_SKIP ) != 0 || entityHot.think[ n ].tier != 0 )
			{
				entityHot.SetAITierAndSkip( n, 0, false );
			}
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
					RunLodAIPhase( ai, phase, previousTime, time, profile, usPhase, aiStats, aiHudStats );
				}
			}
		}

		if( timed )
		{
			passStats.tThinkSum += Sys_GetClockTicks() - start;
		}
		return aiPhaseCount;
	}

	// MP-E1: deterministic cursor & interval reset on map start, load, time rewind, cinematic/g_timeentities gap, or 0 -> 1 LOD toggle
	const bool phaseGap = ( framenum <= 1 || time <= previousTime || s_lodLastFramenum < 0 || framenum != s_lodLastFramenum + 1 || !s_lodWasOn );
	if( phaseGap )
	{
		aiLodCursor = 0;
	}
	s_lodWasOn = true;
	s_lodLastFramenum = framenum;

	const bool detMode = ai_lodDeterministic.GetBool();
	const uint64 blockStartUs = detMode ? 0 : Sys_Microseconds();

	// Precompute living player origins once
	idVec3 playerOrigins[ MAX_CLIENTS ];
	int numLivingPlayers = 0;
	for( int i = 0; i < numClients && numLivingPlayers < MAX_CLIENTS; i++ )
	{
		const idEntity* p = entities[ i ];
		if( p != NULL && p->IsType( idPlayer::Type ) && p->health > 0 )
		{
			playerOrigins[ numLivingPlayers++ ] = p->GetPhysics()->GetOrigin();
		}
	}

	const int hz = Max( 1, idMath::Ftoi( com_engineHz_latched ) );
	const int forceRunMs = ai_lodForceRunMs.GetInteger();
	const int maxPeriod = Max( 1, ( forceRunMs * hz ) / 1000 );
	const int p1 = idMath::ClampInt( 1, maxPeriod, ai_lodTier1Period.GetInteger() );
	const int p2 = idMath::ClampInt( 1, maxPeriod, ai_lodTier2Period.GetInteger() );
	const float closeDist = ai_avoidTierClose.GetFloat();
	const float closeSq = closeDist * closeDist;
	const float t1Dist = ai_lodTier1Dist.GetFloat();
	const float t1Sq = t1Dist * t1Dist;
	const int fullMax = Max( 1, ai_lodFullMax.GetInteger() );

	// First pass over awake AI: distance, PVS, urgency, raw tier
	int rawT0 = 0;
	for( int a = 0; a < awake; a++ )
	{
		const int k = s_lodAwakeIdx[ a ];
		const int packedId = aiPhaseOrder[ k ];
		const int n = packedId & ( MAX_GENTITIES - 1 );
		idAI* ai = static_cast< idAI* >( entities[ n ] );

		float bestDistSqr = idMath::INFINITUM;
		if( numLivingPlayers > 0 )
		{
			const idVec3& org = ai->GetPhysics()->GetOrigin();
			for( int p = 0; p < numLivingPlayers; p++ )
			{
				const float dx = playerOrigins[ p ].x - org.x;
				const float dy = playerOrigins[ p ].y - org.y;
				const float d2 = dx * dx + dy * dy;
				if( d2 < bestDistSqr )
				{
					bestDistSqr = d2;
				}
			}
		}

		const bool inPVS = InPlayerPVS( ai );
		const bool reactivatedGap = ( ai->lodClock.initialized && ai->lodClock.lastSeenTic != framenum - 1 );
		ai->lodClock.lastSeenTic = framenum;
		const bool reset = phaseGap || !ai->lodClock.initialized || !ai->lodClock.awake || reactivatedGap;
		const bool forced = ( !reset && ( time - ai->lodClock.lastRunTime ) >= forceRunMs );
		const bool urgent = reset || forced || ai->IsLodUrgent( time );

		byte natTier;
		if( bestDistSqr < closeSq || inPVS )
		{
			natTier = 0;
		}
		else
		{
			natTier = 2;
		}
		const byte tier = urgent ? ( byte )0 : natTier;
		const byte natPeriod = ( byte )( ( natTier == 0 ) ? 1 : p2 );

		aiLodScratch_t& e = s_lodEntries[ a ];
		e.entityNum = n;
		e.spawnId = packedId;
		e.distSqr = bestDistSqr;
		e.estUnits = ai->EstimateLodWorkUnits();
		e.fromTime = previousTime;
		e.tier = tier;
		e.natTier = natTier;
		e.natPeriod = natPeriod;
		e.inPVS = inPVS;
		e.reset = reset;
		e.forced = forced;
		e.urgent = urgent;
		e.due = false;
		e.mustRun = false;
		e.admit = false;

		if( natTier == 0 )
		{
			s_lodTier0Idx[ rawT0++ ] = a;
		}
	}

	// Enforce ai_lodFullMax: rank all close/in-PVS Tier 0 candidates by (distSqr, entityNum).
	// Keep up to fullMax non-urgent entries at Tier 0; step excess non-urgent entries down to Tier 1/2
	// and tag excess urgent/reset entries' natTier/natPeriod so they stagger lastRunTic on exit.
	if( rawT0 > fullMax )
	{
		idSortLodDist().Sort( s_lodTier0Idx, rawT0 );
		int keptNonUrgent = 0;
		for( int i = 0; i < rawT0; i++ )
		{
			aiLodScratch_t& e = s_lodEntries[ s_lodTier0Idx[ i ] ];
			const byte steppedTier = ( e.inPVS && e.distSqr < t1Sq ) ? ( byte )1 : ( byte )2;
			const byte steppedPeriod = ( byte )( ( steppedTier == 1 ) ? p1 : p2 );
			if( e.urgent )
			{
				if( i >= fullMax )
				{
					e.natTier = steppedTier;
					e.natPeriod = steppedPeriod;
				}
			}
			else if( keptNonUrgent < fullMax )
			{
				keptNonUrgent++;
			}
			else
			{
				e.tier = steppedTier;
				e.natTier = steppedTier;
				e.natPeriod = steppedPeriod;
			}
		}
	}

	// Determine due / mustRun and tally tier counts
	for( int a = 0; a < awake; a++ )
	{
		aiLodScratch_t& e = s_lodEntries[ a ];
		const idAI* ai = static_cast< const idAI* >( entities[ e.entityNum ] );
		const int period = ( e.tier == 0 ) ? 1 : ( ( e.tier == 1 ) ? p1 : p2 );

		if( e.tier == 0 )
		{
			aiStats.lodTier0++;
		}
		else if( e.tier == 1 )
		{
			aiStats.lodTier1++;
		}
		else
		{
			aiStats.lodTier2++;
		}

		if( e.urgent )
		{
			e.due = true;
			e.mustRun = true;
		}
		else if( period <= 1 )
		{
			e.due = true;
			e.mustRun = false;
		}
		else
		{
			e.due = ( framenum - ai->lodClock.lastRunTic ) >= period;
			e.mustRun = false;
		}
	}

	const float budgetMs = ai_lodBudgetMs.GetFloat();
	const int budgetUnits = ( budgetMs <= 0.0f ) ? INT_MAX : Max( 100, ( int )( budgetMs * 1000.0f * ( 60.0f / ( float )hz ) ) );

	// Pass A (Mandatory): admit all urgent / reset / force-run AI
	int usedUnits = 0;
	for( int a = 0; a < awake; a++ )
	{
		aiLodScratch_t& e = s_lodEntries[ a ];
		if( e.mustRun )
		{
			e.admit = true;
			usedUnits += e.estUnits;
			if( e.forced )
			{
				aiStats.lodForced++;
			}
			else if( e.urgent )
			{
				aiStats.lodUrgent++;
			}
		}
	}

	// Find circular round-robin starting index from aiLodCursor (s_lodEntries is ascending by entityNum)
	int startIdx = 0;
	if( awake > 0 && aiLodCursor > 0 )
	{
		int lo = 0;
		int hi = awake;
		while( lo < hi )
		{
			const int mid = ( lo + hi ) >> 1;
			if( s_lodEntries[ mid ].entityNum < aiLodCursor )
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid;
			}
		}
		startIdx = ( lo < awake ) ? lo : 0;
	}

	const int minFrom = Min( previousTime, time - 250 );
	const bool runThink = ai_think.GetBool();
	const bool profile = ai_profile.GetInteger() != 0;
	int* const usPhase[ 4 ] = { &aiStats.usPhaseSense, &aiStats.usPhaseDecide, &aiStats.usPhaseMove, &aiStats.usPhasePresent };

	if( detMode || budgetUnits == INT_MAX )
	{
		// Pass B (Tier 0 -> Tier 1 -> Tier 2 fair round-robin starting from aiLodCursor)
		int firstDeferredEnt = -1;
		if( awake > 0 )
		{
			for( int t = 0; t <= 2; t++ )
			{
				for( int step = 0; step < awake; step++ )
				{
					const int a = ( startIdx + step ) % awake;
					aiLodScratch_t& e = s_lodEntries[ a ];
					if( e.tier != ( byte )t || !e.due || e.admit )
					{
						continue;
					}
					if( budgetUnits == INT_MAX || usedUnits + e.estUnits <= budgetUnits || usedUnits == 0 )
					{
						e.admit = true;
						usedUnits += e.estUnits;
					}
					else
					{
						if( firstDeferredEnt < 0 )
						{
							firstDeferredEnt = e.entityNum;
						}
						aiStats.lodBudgetDeferred++;
					}
				}
			}
		}
		aiLodCursor = ( firstDeferredEnt >= 0 ) ? firstDeferredEnt : 0;

		// Commit per-member LOD clock, entityHot tier/skip, and exact [fromTime, time] window
		int admittedCount = 0;
		for( int a = 0; a < awake; a++ )
		{
			aiLodScratch_t& e = s_lodEntries[ a ];
			idAI* ai = static_cast< idAI* >( entities[ e.entityNum ] );
			if( !e.admit )
			{
				entityHot.SetAITierAndSkip( e.entityNum, e.tier, true );
				if( e.inPVS )
				{
					SyncSkippedAIAttachments( ai, time );
				}
				aiStats.lodSkipped++;
			}
			else
			{
				entityHot.SetAITierAndSkip( e.entityNum, e.tier, false );
				e.fromTime = e.reset ? previousTime : idMath::ClampInt( minFrom, previousTime, ai->lodClock.lastRunTime );
				if( ( e.reset || e.urgent ) && e.natTier > 0 && e.natPeriod > 1 )
				{
					ai->lodClock.lastRunTic = framenum - ( e.entityNum % e.natPeriod );
				}
				else
				{
					ai->lodClock.lastRunTic = framenum;
				}
				ai->lodClock.lastRunTime = time;
				ai->lodClock.initialized = true;
				ai->lodClock.awake = true;
				ai->lodClock.urgentNextTic = false;
				ai->lodClock.tier = e.tier;
				admittedCount++;
			}
		}
		aiStats.phasedMonsters += admittedCount;

		// Execute Phases 0..3 in strict ascending entity-number order for admitted awake AI
		if( runThink && admittedCount > 0 )
		{
			for( int phase = 0; phase < 4; phase++ )
			{
				for( int a = 0; a < awake; a++ )
				{
					const aiLodScratch_t& e = s_lodEntries[ a ];
					if( !e.admit )
					{
						continue;
					}
					const int n = e.entityNum;
					idEntity* ent = entities[ n ];
					if( ent == NULL || ( ( spawnIds[ n ] << GENTITYNUM_BITS ) | n ) != e.spawnId || ent->fl.isDormant )
					{
						continue;
					}
					RunLodAIPhase( static_cast< idAI* >( ent ), phase, e.fromTime, time, profile, usPhase, aiStats, aiHudStats );
				}
			}
		}
	}
	else
	{
		// Wall-clock mode (ai_lodDeterministic 0): commit and run mandatory AI first, then gate due non-mandatory AI by Sys_Microseconds()
		int admittedCount = 0;
		for( int a = 0; a < awake; a++ )
		{
			aiLodScratch_t& e = s_lodEntries[ a ];
			idAI* ai = static_cast< idAI* >( entities[ e.entityNum ] );
			if( e.admit )
			{
				entityHot.SetAITierAndSkip( e.entityNum, e.tier, false );
				e.fromTime = e.reset ? previousTime : idMath::ClampInt( minFrom, previousTime, ai->lodClock.lastRunTime );
				if( ( e.reset || e.urgent ) && e.natTier > 0 && e.natPeriod > 1 )
				{
					ai->lodClock.lastRunTic = framenum - ( e.entityNum % e.natPeriod );
				}
				else
				{
					ai->lodClock.lastRunTic = framenum;
				}
				ai->lodClock.lastRunTime = time;
				ai->lodClock.initialized = true;
				ai->lodClock.awake = true;
				ai->lodClock.urgentNextTic = false;
				ai->lodClock.tier = e.tier;
				admittedCount++;
			}
			else if( !e.due )
			{
				entityHot.SetAITierAndSkip( e.entityNum, e.tier, true );
				if( e.inPVS )
				{
					SyncSkippedAIAttachments( ai, time );
				}
				aiStats.lodSkipped++;
			}
		}

		if( runThink && admittedCount > 0 )
		{
			for( int phase = 0; phase < 4; phase++ )
			{
				for( int a = 0; a < awake; a++ )
				{
					const aiLodScratch_t& e = s_lodEntries[ a ];
					if( !e.admit )
					{
						continue;
					}
					const int n = e.entityNum;
					idEntity* ent = entities[ n ];
					if( ent == NULL || ( ( spawnIds[ n ] << GENTITYNUM_BITS ) | n ) != e.spawnId || ent->fl.isDormant )
					{
						continue;
					}
					RunLodAIPhase( static_cast< idAI* >( ent ), phase, e.fromTime, time, profile, usPhase, aiStats, aiHudStats );
				}
			}
		}

		int firstDeferredEnt = -1;
		if( awake > 0 )
		{
			for( int t = 0; t <= 2; t++ )
			{
				for( int step = 0; step < awake; step++ )
				{
					const int a = ( startIdx + step ) % awake;
					aiLodScratch_t& e = s_lodEntries[ a ];
					if( e.tier != ( byte )t || !e.due || e.admit )
					{
						continue;
					}
					const int n = e.entityNum;
					idEntity* ent = entities[ n ];
					if( ent == NULL || ( ( spawnIds[ n ] << GENTITYNUM_BITS ) | n ) != e.spawnId )
					{
						continue;
					}
					if( ent->fl.isDormant )
					{
						entityHot.SetAITierAndSkip( n, e.tier, true );
						aiStats.lodSkipped++;
						continue;
					}
					const uint64 elapsedUs = Sys_Microseconds() - blockStartUs;
					if( elapsedUs < ( uint64 )budgetUnits || admittedCount == 0 )
					{
						idAI* ai = static_cast< idAI* >( ent );
						e.admit = true;
						entityHot.SetAITierAndSkip( n, e.tier, false );
						e.fromTime = e.reset ? previousTime : idMath::ClampInt( minFrom, previousTime, ai->lodClock.lastRunTime );
						if( ( e.reset || e.urgent ) && e.natTier > 0 && e.natPeriod > 1 )
						{
							ai->lodClock.lastRunTic = framenum - ( n % e.natPeriod );
						}
						else
						{
							ai->lodClock.lastRunTic = framenum;
						}
						ai->lodClock.lastRunTime = time;
						ai->lodClock.initialized = true;
						ai->lodClock.awake = true;
						ai->lodClock.urgentNextTic = false;
						ai->lodClock.tier = e.tier;
						admittedCount++;

						if( runThink )
						{
							for( int phase = 0; phase < 4; phase++ )
							{
								idEntity* curEnt = entities[ n ];
								if( curEnt == NULL || ( ( spawnIds[ n ] << GENTITYNUM_BITS ) | n ) != e.spawnId || curEnt->fl.isDormant )
								{
									break;
								}
								RunLodAIPhase( static_cast< idAI* >( curEnt ), phase, e.fromTime, time, profile, usPhase, aiStats, aiHudStats );
							}
						}
					}
					else
					{
						if( firstDeferredEnt < 0 )
						{
							firstDeferredEnt = n;
						}
						aiStats.lodBudgetDeferred++;
						entityHot.SetAITierAndSkip( n, e.tier, true );
						if( e.inPVS )
						{
							SyncSkippedAIAttachments( static_cast< idAI* >( ent ), time );
						}
						aiStats.lodSkipped++;
					}
				}
			}
		}
		aiLodCursor = ( firstDeferredEnt >= 0 ) ? firstDeferredEnt : 0;
		aiStats.phasedMonsters += admittedCount;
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
			SJ_BeginRigidTick( slowmoScale );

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

			//puncho - P2b.2.1a, P2b.2.2a, P2b.2.2b-i, P2b.2.6; MP-E1: the hot table's switches for this tic, outside the timed passes (EntityPasses.cpp)
			entityHot.LatchTic( g_entityTable.GetBool(), g_entityTableVerify.GetBool(), g_entityPassWalks.GetBool(), g_entityPassDormancy.GetBool(), ai_thinkPhases.GetBool(), ai_lod.GetBool() );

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
			SJ_RunRigidTick();
			{
				const idPlayer* localPlayer = GetLocalPlayer();
				idVec3 activeCenter = vec3_origin;
				if( localPlayer != NULL )
				{
					activeCenter = localPlayer->GetPhysics()->GetOrigin();
				}
				else
				{
					const int maxClient = Min( numClients, MAX_CLIENTS );
					for( int clientIdx = 0; clientIdx < maxClient; ++clientIdx )
					{
						const idEntity* ent = entities[clientIdx];
						if( ent != NULL && ent->IsType( idPlayer::Type ) && ent->GetPhysics() != NULL )
						{
							activeCenter = static_cast<const idPlayer*>( ent )->GetPhysics()->GetOrigin();
							break;
						}
					}
				}
				const idVec3 viewOrigin = ( localPlayer != NULL ) ? localPlayer->GetEyePosition() : activeCenter;
				SJ_ContainerStepSpillParcels( time - previousTime );
				SJ_FluidStepTick( time - previousTime, activeCenter );
				if( gameRenderWorld != NULL )
				{
					SJ_FluidUpdateVisuals( viewOrigin, time );
				}
				if( !common->IsClient() && aasList.Num() > 0 )
				{
					const int idx = ( framenum >= 0 ) ? ( framenum % aasList.Num() ) : 0;
					if( aasList[idx] != NULL )
					{
						aasList[idx]->ServiceFluidAreaVetoes( time, false );
					}
				}
			}
			// WP-AD5: post-physics tic-boundary dynamic obstacle overlay drain (strictly outside ai_neighborGrid gate)
			if( !common->IsClient() )
			{
				DrainDynamicObstacleQueue();
				TickAIDynObsTest();
			}
			// WP-AD6 (C1): Update tactical n-grams strictly at post-physics tic boundary (outside ai_neighborGrid gate)
			if( ai_tacticalNgram.GetBool() && !common->IsClient() )
			{
				tacticalNgram.Tick( framenum );
			}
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
	"usPhaseSense,usPhaseDecide,usPhaseMove,usPhasePresent,phasedMonsters,phaseLateJoins,"	// P2b.2.6: the phase block, after P2b.0.3's columns
	"lodTier0,lodTier1,lodTier2,lodSkipped,lodForced,lodUrgent,lodBudgetDeferred\n";	// MP-E1: AI LOD tiers, budget cap, and overrides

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
	aiLodCursor = 0;
	s_lodWasOn = false;
	s_lodLastFramenum = -1;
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
										"%s,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",	//puncho - P2b.0.3: the pass columns; P2b.2.6: the phase block's; MP-E1: AI LOD columns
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
										pass, t.usPhaseSense, t.usPhaseDecide, t.usPhaseMove, t.usPhasePresent, t.phasedMonsters, t.phaseLateJoins,
										t.lodTier0, t.lodTier1, t.lodTier2, t.lodSkipped, t.lodForced, t.lodUrgent, t.lodBudgetDeferred );	//puncho - P2b.0.3, P2b.2.6; MP-E1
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
		// MP-E1: AI LOD tiers, budget cap, and overrides
		Printf( "aistats:   lod t0 %.1f t1 %.1f t2 %.1f | skip %.1f force %.1f urgent %.1f defer %.1f\n",
				s.lodTier0 * perTic, s.lodTier1 * perTic, s.lodTier2 * perTic,
				s.lodSkipped * perTic, s.lodForced * perTic, s.lodUrgent * perTic, s.lodBudgetDeferred * perTic );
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
