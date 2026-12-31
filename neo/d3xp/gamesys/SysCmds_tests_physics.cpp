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
