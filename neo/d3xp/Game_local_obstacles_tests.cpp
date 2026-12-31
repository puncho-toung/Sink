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
#include <cmath>

// ============================================================================
// WP-AD5 Automated Gate Test Harness (Gate B1 / B2-stress / B3 dump_hash)
// ============================================================================

#if defined( ID_RETAIL )

void idGameLocal::TickAIDynObsTest()
{
}

#else

enum obsTestPhase_t
{
	OBSTEST_IDLE = 0,
	OBSTEST_B1_PREDWELL = 1,
	OBSTEST_B1_POSTDWELL = 2,
	OBSTEST_B1_MUTATIONS = 3
};

struct obsTestState_t
{
	obsTestPhase_t				phase;
	int							spawnTime;
	int							mutateTime;
	bool						checkedImmediateMutate;
	bool						barrelKickedUnreg;
	bool						hasFracture;
	bool						savedDynObsCvar;
	bool						hasSavedDynObsCvar;
	int							savedBrokenGridSlot;
	idBounds					savedBrokenBounds;
	idVec3						teleportP0;
	idVec3						teleportP1;
	idVec3						kickStartOrigin;
	idVec3						kickDir;
	idList<idEntityPtr<idEntity> >	crates;
	idList<idEntityPtr<idEntity> >	barrels;
	idList<idEntityPtr<idEntity> >	cans;
	idEntityPtr<idEntity>		heavyBarricade;
	idEntityPtr<idEntity>		bindMaster;
	idEntityPtr<idEntity>		boundCrate;
	idEntityPtr<idEntity>		brokenCrate;
	idEntityPtr<idEntity>		teleportCrate;
	idEntityPtr<idEntity>		fractureEnt;

	obsTestState_t() :
		phase( OBSTEST_IDLE ),
		spawnTime( 0 ),
		mutateTime( 0 ),
		checkedImmediateMutate( false ),
		barrelKickedUnreg( false ),
		hasFracture( false ),
		savedDynObsCvar( false ),
		hasSavedDynObsCvar( false ),
		savedBrokenGridSlot( -1 ),
		teleportP0( vec3_zero ),
		teleportP1( vec3_zero ),
		kickStartOrigin( vec3_zero ),
		kickDir( 1.0f, 0.0f, 0.0f )
	{
		savedBrokenBounds.Clear();
	}
};

static obsTestState_t& ObsTest_State()
{
	static obsTestState_t state;
	return state;
}

void Game_ObsTest_Reset()
{
	obsTestState_t& st = ObsTest_State();
	st.phase = OBSTEST_IDLE;
	st.spawnTime = 0;
	st.mutateTime = 0;
	st.checkedImmediateMutate = false;
	st.barrelKickedUnreg = false;
	st.hasFracture = false;
	st.savedDynObsCvar = false;
	st.hasSavedDynObsCvar = false;
	st.savedBrokenGridSlot = -1;
	st.savedBrokenBounds.Clear();
	st.teleportP0.Zero();
	st.teleportP1.Zero();
	st.kickStartOrigin.Zero();
	st.kickDir.Set( 1.0f, 0.0f, 0.0f );
	st.crates.Clear();
	st.barrels.Clear();
	st.cans.Clear();
	st.heavyBarricade = NULL;
	st.bindMaster = NULL;
	st.boundCrate = NULL;
	st.brokenCrate = NULL;
	st.teleportCrate = NULL;
	st.fractureEnt = NULL;
}

static void ObsTest_DeleteEnt( idEntityPtr<idEntity>& ptr )
{
	idEntity* ent = ptr.GetEntity();
	if( ent != NULL )
	{
		delete ent;
	}
	ptr = NULL;
}

static void ObsTest_Cleanup()
{
	obsTestState_t& st = ObsTest_State();
	ObsTest_DeleteEnt( st.boundCrate );
	ObsTest_DeleteEnt( st.bindMaster );
	ObsTest_DeleteEnt( st.heavyBarricade );
	ObsTest_DeleteEnt( st.brokenCrate );
	ObsTest_DeleteEnt( st.teleportCrate );
	ObsTest_DeleteEnt( st.fractureEnt );
	for( int i = 0; i < st.crates.Num(); i++ )
	{
		ObsTest_DeleteEnt( st.crates[i] );
	}
	for( int i = 0; i < st.barrels.Num(); i++ )
	{
		ObsTest_DeleteEnt( st.barrels[i] );
	}
	for( int i = 0; i < st.cans.Num(); i++ )
	{
		ObsTest_DeleteEnt( st.cans[i] );
	}
	if( st.hasSavedDynObsCvar )
	{
		ai_dynObstacles.SetBool( st.savedDynObsCvar );
	}
	Game_ObsTest_Reset();
}

static void ObsTest_FailB1( const char* reason )
{
	gameLocal.Printf( "GATE_B1: FAIL (%s)\n", reason );
	ObsTest_Cleanup();
}

static bool ObsTest_PropGridContainsEntity( const idVec3& pos, const float halfRange, const int targetEntNum )
{
	int indices[128];
	const idVec2 c( pos.x, pos.y );
	const int n = gameLocal.GatherPropObstacles( c - idVec2( halfRange, halfRange ), c + idVec2( halfRange, halfRange ), indices, 128 );
	for( int i = 0; i < n; i++ )
	{
		const int slot = indices[i];
		if( slot >= 0 && slot < gameLocal.aiPropObstacles.Num()
			&& gameLocal.aiPropObstacles[slot].active
			&& gameLocal.aiPropObstacles[slot].entityNumber == targetEntNum )
		{
			return true;
		}
	}
	return false;
}

static void ObsTest_SetMoveableBoxHull( idEntity* ent, const idBounds& boxBounds, float mass )
{
	if( ent == NULL || ent->GetPhysics() == NULL )
	{
		return;
	}
	idPhysics* phys = ent->GetPhysics();
	idClipModel* cm = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( idTraceModel( boxBounds ) );
	phys->SetClipModel( cm, 0.5f );
	phys->SetMass( mass );
	phys->SetContents( CONTENTS_SOLID );
	phys->PutToRest();
}

static idVec3 ObsTest_FindClearOrigin( bool requireArchClear )
{
	idList<idVec3> candidates;
	idPlayer* player = gameLocal.GetLocalPlayer();
	if( player != NULL )
	{
		const idVec3 p = player->GetPhysics()->GetOrigin();
		// Prefer spots well clear of the player's body; include elevated flat air candidates for arch probe on sloped maps
		if( requireArchClear )
		{
			candidates.Append( p + idVec3( 0.0f, 0.0f, 64.0f ) );
			candidates.Append( p + idVec3( 160.0f, 0.0f, 64.0f ) );
			candidates.Append( p + idVec3( -160.0f, 0.0f, 64.0f ) );
			candidates.Append( p + idVec3( 0.0f, 160.0f, 64.0f ) );
			candidates.Append( p + idVec3( 0.0f, -160.0f, 64.0f ) );
			candidates.Append( p + idVec3( 0.0f, 0.0f, 128.0f ) );
		}
		candidates.Append( p + idVec3( 160.0f, 0.0f, 0.0f ) );
		candidates.Append( p + idVec3( -160.0f, 0.0f, 0.0f ) );
		candidates.Append( p + idVec3( 0.0f, 160.0f, 0.0f ) );
		candidates.Append( p + idVec3( 0.0f, -160.0f, 0.0f ) );
		candidates.Append( p + idVec3( 160.0f, 160.0f, 0.0f ) );
		candidates.Append( p + idVec3( -160.0f, 160.0f, 0.0f ) );
		candidates.Append( p + idVec3( 160.0f, -160.0f, 0.0f ) );
		candidates.Append( p + idVec3( -160.0f, -160.0f, 0.0f ) );
		candidates.Append( p + idVec3( 96.0f, 0.0f, 0.0f ) );
		candidates.Append( p + idVec3( -96.0f, 0.0f, 0.0f ) );
		candidates.Append( p + idVec3( 0.0f, 96.0f, 0.0f ) );
		candidates.Append( p + idVec3( 0.0f, -96.0f, 0.0f ) );
		if( requireArchClear )
		{
			candidates.Append( p );
		}
		else
		{
			candidates.Append( p + idVec3( 0.0f, 0.0f, 96.0f ) );
		}
	}
	else
	{
		candidates.Append( idVec3( 0.0f, 0.0f, 64.0f ) );
	}

	const idBounds testBox = requireArchClear
		? idBounds( idVec3( -24.0f, -24.0f, 0.0f ), idVec3( 24.0f, 24.0f, 64.0f ) )
		: idBounds( idVec3( -24.0f, -24.0f, 0.0f ), idVec3( 24.0f, 24.0f, 56.0f ) );
	const int mask = requireArchClear ? CONTENTS_SOLID : ( CONTENTS_SOLID | CONTENTS_BODY );

	for( int i = 0; i < candidates.Num(); i++ )
	{
		const idVec3& c = candidates[i];
		if( !gameLocal.clip.GetWorldBounds().ContainsPoint( c ) )
		{
			continue;
		}
		if( requireArchClear )
		{
			// Check the exact floor-adjusted corridor Z that IsArchPassThrough will sweep
			float floorZ = c.z;
			trace_t floorTr;
			collisionModelManager->Translation( &floorTr, idVec3( c.x, c.y, c.z + 22.0f ), idVec3( c.x, c.y, c.z - 32.0f ), NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
			if( floorTr.fraction < 1.0f && floorTr.fraction > 0.0f )
			{
				floorZ = idMath::ClampFloat( c.z - 4.0f, c.z + 24.0f, floorTr.endpos.z );
			}
			const idVec3 mid( c.x, c.y, floorZ + 18.0f );
			trace_t trY;
			gameLocal.clip.TraceBounds( trY, mid - idVec3( 0.0f, 44.0f, 0.0f ), mid + idVec3( 0.0f, 44.0f, 0.0f ), testBox, mask, NULL );
			if( trY.fraction >= 1.0f )
			{
				return c;
			}
		}
		else
		{
			trace_t tr;
			gameLocal.clip.TraceBounds( tr, c + idVec3( 0.0f, 0.0f, 8.0f ), c + idVec3( 0.0f, 0.0f, 12.0f ), testBox, mask, NULL );
			if( tr.fraction >= 1.0f )
			{
				return c;
			}
		}
	}
	return ( candidates.Num() > 0 ) ? candidates[0] : vec3_zero;
}

static idVec3 ObsTest_FindClearKickDir( const idVec3& origin )
{
	static const idVec3 dirs[4] =
	{
		idVec3( 1.0f, 0.0f, 0.0f ),
		idVec3( -1.0f, 0.0f, 0.0f ),
		idVec3( 0.0f, 1.0f, 0.0f ),
		idVec3( 0.0f, -1.0f, 0.0f )
	};
	const idBounds box( idVec3( -16.0f, -16.0f, 2.0f ), idVec3( 16.0f, 16.0f, 44.0f ) );
	float bestFrac = -1.0f;
	idVec3 bestDir = dirs[0];
	for( int i = 0; i < 4; i++ )
	{
		trace_t tr;
		gameLocal.clip.TraceBounds( tr, origin, origin + dirs[i] * 128.0f, box, CONTENTS_SOLID | CONTENTS_BODY, NULL );
		if( tr.fraction > bestFrac )
		{
			bestFrac = tr.fraction;
			bestDir = dirs[i];
		}
	}
	return bestDir;
}

static idVec3 ObsTest_FindTeleportTarget( const idVec3& p0 )
{
	static const idVec3 offsets[12] =
	{
		idVec3( 256.0f, 0.0f, 0.0f ),
		idVec3( -256.0f, 0.0f, 0.0f ),
		idVec3( 0.0f, 256.0f, 0.0f ),
		idVec3( 0.0f, -256.0f, 0.0f ),
		idVec3( 181.0f, 181.0f, 0.0f ),
		idVec3( -181.0f, 181.0f, 0.0f ),
		idVec3( 181.0f, -181.0f, 0.0f ),
		idVec3( -181.0f, -181.0f, 0.0f ),
		idVec3( 128.0f, 0.0f, 0.0f ),
		idVec3( -128.0f, 0.0f, 0.0f ),
		idVec3( 0.0f, 128.0f, 0.0f ),
		idVec3( 0.0f, -128.0f, 0.0f )
	};
	const idBounds& wb = gameLocal.clip.GetWorldBounds();
	for( int i = 0; i < 12; i++ )
	{
		const idVec3 cand = p0 + offsets[i];
		if( wb.ContainsPoint( cand ) )
		{
			return cand;
		}
	}
	return p0 + idVec3( 256.0f, 0.0f, 0.0f );
}

static void ObsHashMixInt( uint64& h, int32 v )
{
	const uint32 u = ( uint32 )v;
	for( int b = 0; b < 4; b++ )
	{
		h ^= ( ( u >> ( b * 8 ) ) & 0xFFu );
		h *= 1099511628211ULL;
	}
}

static void ObsHashMixByte( uint64& h, uint8 v )
{
	h ^= ( uint64 )v;
	h *= 1099511628211ULL;
}

static void ObsTest_DumpHash()
{
	uint64 hash = 14695981039346656037ULL;
	ObsHashMixInt( hash, BUILD_NUMBER );

	int static2A = 0;
	int static2B = 0;
	int dyn2A = 0;
	int dyn2B = 0;
	int frac2B = 0;

	for( int entNum = 0; entNum < MAX_GENTITIES; entNum++ )
	{
		const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[entNum];
		if( tr.state != OBS_STATE_REGISTERED_2A && tr.state != OBS_STATE_REGISTERED_2B )
		{
			continue;
		}

		const idEntity* ent = gameLocal.entities[entNum];
		if( ent != NULL && ent->IsType( idBrittleFracture::Type ) )
		{
			if( tr.state == OBS_STATE_REGISTERED_2B )
			{
				frac2B++;
			}
			else
			{
				dyn2A++;
			}
		}
		else if( ent != NULL && ent->IsType( idStaticEntity::Type ) )
		{
			if( tr.state == OBS_STATE_REGISTERED_2A )
			{
				static2A++;
			}
			else
			{
				static2B++;
			}
		}
		else if( tr.state == OBS_STATE_REGISTERED_2A )
		{
			dyn2A++;
		}
		else
		{
			dyn2B++;
		}

		ObsHashMixInt( hash, entNum );
		ObsHashMixByte( hash, tr.state );
		ObsHashMixByte( hash, ( tr.aasHandle >= 0 ) ? 1 : 0 );
		ObsHashMixByte( hash, ( tr.gridSlot >= 0 ) ? 1 : 0 );

		for( int k = 0; k < 2; k++ )
		{
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( tr.registeredBounds[k].x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( tr.registeredBounds[k].y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( tr.registeredBounds[k].z * 16.0f + 0.5f ) ) );
		}

		// Fable M7: also hash the committed prop-grid OBB row so grid corruption or OBB drift is detected
		if( tr.gridSlot >= 0 && tr.gridSlot < gameLocal.aiPropObstacles.Num() && gameLocal.aiPropObstacles[tr.gridSlot].active )
		{
			const aiPropObstacle_t& pr = gameLocal.aiPropObstacles[tr.gridSlot];
			ObsHashMixByte( hash, pr.flags );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.center.x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.center.y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.halfExtents.x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.halfExtents.y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.zMin * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.zMax * 16.0f + 0.5f ) ) );
		}
	}

	// WP-AD8: also hash committed compact static-prop rows in deterministic row order
	const int numStaticRows = gameLocal.staticProps.Num();
	for( int r = 0; r < numStaticRows; r++ )
	{
		const staticPropMeta_t& meta = gameLocal.staticProps.GetMeta( r );
		if( meta.propGridSlot >= 0 && meta.propGridSlot < gameLocal.aiPropObstacles.Num() && gameLocal.aiPropObstacles[meta.propGridSlot].active )
		{
			const aiPropObstacle_t& pr = gameLocal.aiPropObstacles[meta.propGridSlot];
			static2A++;
			ObsHashMixInt( hash, pr.entityNumber );
			ObsHashMixByte( hash, pr.flags );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.center.x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.center.y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.halfExtents.x * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.halfExtents.y * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.zMin * 16.0f + 0.5f ) ) );
			ObsHashMixInt( hash, idMath::Ftoi( idMath::Floor( pr.zMax * 16.0f + 0.5f ) ) );
		}
	}

	const int backlog = gameLocal.obsDirtyQueues[gameLocal.obsDirtyActive].Num();
	gameLocal.Printf( "OBS_HASH: static2A=%d static2B=%d dyn2A=%d dyn2B=%d frac2B=%d activeProps=%d backlog=%d build=%d hash=0x%016llx\n",
		static2A, static2B, dyn2A, dyn2B, frac2B, gameLocal.NumActivePropObstacles(), backlog, BUILD_NUMBER, ( unsigned long long )hash );
}

static void ObsTest_VerifyOverlay()
{
	int errors = 0;
	int activeTracks = 0;
	for( int entNum = 0; entNum < MAX_GENTITIES; entNum++ )
	{
		const aiDynObstacleTrack_t& tr = gameLocal.obsTrack[entNum];
		if( tr.state == OBS_STATE_REGISTERED_2A || tr.state == OBS_STATE_REGISTERED_2B )
		{
			if( tr.gridSlot >= 0 )
			{
				activeTracks++;
				if( tr.gridSlot >= gameLocal.aiPropObstacles.Num()
					|| !gameLocal.aiPropObstacles[tr.gridSlot].active
					|| gameLocal.aiPropObstacles[tr.gridSlot].entityNumber != entNum )
				{
					errors++;
				}
			}
			if( tr.state == OBS_STATE_REGISTERED_2B && gameLocal.NumAAS() > 0 && tr.aasHandle < 0 )
			{
				errors++;
			}
		}
		else if( tr.gridSlot >= 0 || tr.aasHandle >= 0 )
		{
			errors++;
		}
	}
	int trackedStaticRows = 0;
	const int numStaticRows = gameLocal.staticProps.Num();
	for( int r = 0; r < numStaticRows; r++ )
	{
		const staticPropMeta_t& meta = gameLocal.staticProps.GetMeta( r );
		if( meta.propGridSlot >= 0 )
		{
			trackedStaticRows++;
			if( meta.propGridSlot >= gameLocal.aiPropObstacles.Num()
				|| !gameLocal.aiPropObstacles[meta.propGridSlot].active
				|| gameLocal.aiPropObstacles[meta.propGridSlot].entityNumber != -( meta.mapEntityIndex + 1 ) )
			{
				errors++;
			}
		}
	}
	int activeEntitySlots = 0;
	int activeStaticRowSlots = 0;
	for( int i = 0; i < gameLocal.aiPropObstacles.Num(); i++ )
	{
		if( gameLocal.aiPropObstacles[i].active )
		{
			if( gameLocal.aiPropObstacles[i].entityNumber >= 0 )
			{
				activeEntitySlots++;
			}
			else
			{
				activeStaticRowSlots++;
			}
		}
	}
	const int activeSlots = activeEntitySlots + activeStaticRowSlots;
	if( activeSlots != gameLocal.NumActivePropObstacles() || activeEntitySlots != activeTracks || activeStaticRowSlots != trackedStaticRows )
	{
		errors++;
	}
	gameLocal.Printf( "OBS_VERIFY: %s (errors=%d activeTracks=%d staticRows=%d activeSlots=%d reported=%d)\n",
		( errors == 0 ) ? "PASS" : "FAIL", errors, activeTracks, activeStaticRowSlots, activeSlots, gameLocal.NumActivePropObstacles() );
}

static void ObsTest_RunB2Stress()
{
	ObsTest_Cleanup();

	// Part 1: 10,000-prop dynamic rehash, zero drops, multi-cell dedup, full unregister
	gameLocal.ClearObstacleOverlay();

	const int totalProps = 10000;
	idList<int> slots;
	slots.SetGranularity( 1024 );

	const idBounds smallBox( idVec3( -20.0f, -20.0f, 0.0f ), idVec3( 20.0f, 20.0f, 48.0f ) );
	const idBounds multiCellBox( idVec3( -72.0f, -72.0f, 0.0f ), idVec3( 72.0f, 72.0f, 64.0f ) );
	const idMat3 rotAxis = idAngles( 0.0f, 30.0f, 0.0f ).ToMat3();

	// RegisterStaticPropRow auto-initializes to AI_PROP_GRID_MIN_BUCKETS (2048) on first call and rehashes as needed
	for( int i = 0; i < totalProps; i++ )
	{
		const bool isLarge = ( ( i % 5 ) == 0 );
		const idVec3 origin( ( float )( i % 100 ) * 96.0f, ( float )( i / 100 ) * 96.0f, 0.0f );
		const int slot = gameLocal.RegisterStaticPropRow( i, isLarge ? multiCellBox : smallBox, origin, isLarge ? rotAxis : mat3_identity, AI_PROP_FLAG_STATIC );
		if( slot < 0 )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (prop %d dropped)\n", i );
			return;
		}
		if( i == 0 && gameLocal.aiPropGridCells.Num() != AI_PROP_GRID_MIN_BUCKETS )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (initial bucket count %d != %d)\n", gameLocal.aiPropGridCells.Num(), AI_PROP_GRID_MIN_BUCKETS );
			return;
		}
		slots.Append( slot );
	}

	if( gameLocal.aiPropGridCells.Num() < 8192 )
	{
		gameLocal.RebuildObstacleOverlay();
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (bucket count %d < 8192)\n", gameLocal.aiPropGridCells.Num() );
		return;
	}
	if( gameLocal.NumActivePropObstacles() != totalProps )
	{
		gameLocal.RebuildObstacleOverlay();
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (activeProps %d != %d)\n", gameLocal.NumActivePropObstacles(), totalProps );
		return;
	}

	// Verify multi-cell props across origin, middle, and far corner with zero duplicates (Fable M7)
	int gathered[256];
	const int sampleIds[3] = { 0, 5050, 9999 };
	for( int s = 0; s < 3; s++ )
	{
		const int sid = sampleIds[s];
		const idVec2 sc( ( float )( sid % 100 ) * 96.0f, ( float )( sid / 100 ) * 96.0f );
		const int ng = gameLocal.GatherPropObstacles( sc - idVec2( 128.0f, 128.0f ), sc + idVec2( 128.0f, 128.0f ), gathered, 256 );
		if( ng <= 0 )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (GatherPropObstacles returned 0 near prop %d)\n", sid );
			return;
		}
		bool foundSample = false;
		for( int a = 0; a < ng; a++ )
		{
			if( gameLocal.aiPropObstacles[gathered[a]].entityNumber == sid )
			{
				foundSample = true;
			}
			for( int b = a + 1; b < ng; b++ )
			{
				if( gathered[a] == gathered[b] )
				{
					gameLocal.RebuildObstacleOverlay();
					gameLocal.Printf( "GATE_B2_STRESS: FAIL (duplicate prop slot %d in GatherPropObstacles)\n", gathered[a] );
					return;
				}
			}
		}
		if( !foundSample )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (prop %d missing from GatherPropObstacles)\n", sid );
			return;
		}
	}

	for( int i = 0; i < slots.Num(); i++ )
	{
		gameLocal.UnregisterPropObstacle( slots[i] );
	}
	if( gameLocal.NumActivePropObstacles() != 0 )
	{
		gameLocal.RebuildObstacleOverlay();
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (activeProps %d != 0 after full unregister)\n", gameLocal.NumActivePropObstacles() );
		return;
	}
	// Fable M7: inspect every bucket directly (cannot be masked by numActivePropObstacles == 0 early-out)
	for( int bi = 0; bi < gameLocal.aiPropGridCells.Num(); bi++ )
	{
		if( gameLocal.aiPropGridCells[bi] != -1 )
		{
			gameLocal.RebuildObstacleOverlay();
			gameLocal.Printf( "GATE_B2_STRESS: FAIL (stale bucket %d head=%d after full unregister)\n", bi, gameLocal.aiPropGridCells[bi] );
			return;
		}
	}

	gameLocal.RebuildObstacleOverlay();

	// Part 2: TraceBounds arch pass-through guard (solid block vs hollow arch fitting full AAS48 corridor vs aas_obstacle override)
	const idVec3 testOrigin = ObsTest_FindClearOrigin( true );

	// 2a. Solid block: must NOT pass through
	idDict solidArgs;
	solidArgs.Set( "classname", "func_static" );
	solidArgs.Set( "solid", "1" );
	solidArgs.Set( "mins", "-32 -32 0" );
	solidArgs.Set( "maxs", "32 32 112" );
	solidArgs.Set( "aas_obstacle", "0" );
	solidArgs.SetVector( "origin", testOrigin );
	idEntity* solidEnt = NULL;
	if( !gameLocal.SpawnEntityDef( solidArgs, &solidEnt ) || solidEnt == NULL )
	{
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (failed to spawn solid func_static)\n" );
		return;
	}
	const bool solidIsArch = gameLocal.IsArchPassThrough( solidEnt );
	delete solidEnt;
	if( solidIsArch )
	{
		gameLocal.RebuildObstacleOverlay();
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (solid block misclassified as arch pass-through)\n" );
		return;
	}

	// 2b. Hollow arch (2 side pillars + overhead lintel forming a 96u x 104u open corridor along Y for full 48x82 AAS48 body)
	idEntity* pillarL = NULL;
	idEntity* pillarR = NULL;
	idEntity* lintel = NULL;
	idEntity* archEnt = NULL;

	idDict pillarArgs;
	pillarArgs.Set( "classname", "func_static" );
	pillarArgs.Set( "solid", "1" );
	pillarArgs.Set( "mins", "-16 -16 0" );
	pillarArgs.Set( "maxs", "16 16 136" );
	pillarArgs.SetVector( "origin", testOrigin + idVec3( -64.0f, 0.0f, 0.0f ) );
	gameLocal.SpawnEntityDef( pillarArgs, &pillarL );

	pillarArgs.SetVector( "origin", testOrigin + idVec3( 64.0f, 0.0f, 0.0f ) );
	gameLocal.SpawnEntityDef( pillarArgs, &pillarR );

	idDict lintelArgs;
	lintelArgs.Set( "classname", "func_static" );
	lintelArgs.Set( "solid", "1" );
	lintelArgs.Set( "mins", "-80 -16 0" );
	lintelArgs.Set( "maxs", "80 16 24" );
	lintelArgs.SetVector( "origin", testOrigin + idVec3( 0.0f, 0.0f, 112.0f ) );
	gameLocal.SpawnEntityDef( lintelArgs, &lintel );

	idDict archArgs;
	archArgs.Set( "classname", "func_static" );
	archArgs.Set( "solid", "1" );
	archArgs.Set( "mins", "-80 -16 0" );
	archArgs.Set( "maxs", "80 16 136" );
	archArgs.Set( "aas_obstacle", "0" );
	archArgs.SetVector( "origin", testOrigin );
	gameLocal.SpawnEntityDef( archArgs, &archEnt );

	bool archOk = false;
	const char* archFailReason = "failed to spawn hollow arch test entities";
	if( pillarL != NULL && pillarR != NULL && lintel != NULL && archEnt != NULL && archEnt->GetPhysics()->GetClipModel( 0 ) != NULL )
	{
		// Unlink the enclosing box so gameLocal.clip holds the real hollow 3-piece arch geometry
		archEnt->GetPhysics()->GetClipModel( 0 )->Unlink();
		const bool hollowPass = gameLocal.IsArchPassThrough( archEnt );
		archEnt->spawnArgs.SetBool( "aas_obstacle", true );
		const bool overridePass = gameLocal.IsArchPassThrough( archEnt );
		if( !hollowPass )
		{
			archFailReason = "hollow arch corridor was not detected as pass-through";
		}
		else if( overridePass )
		{
			archFailReason = "aas_obstacle 1 did not override arch pass-through";
		}
		else
		{
			archOk = true;
		}
	}

	delete archEnt;
	delete lintel;
	delete pillarR;
	delete pillarL;
	gameLocal.RebuildObstacleOverlay();

	if( !archOk )
	{
		gameLocal.Printf( "GATE_B2_STRESS: FAIL (%s)\n", archFailReason );
		return;
	}

	gameLocal.Printf( "GATE_B2_STRESS: PASS\n" );
}

static void ObsTest_StartB1()
{
	ObsTest_Cleanup();
	obsTestState_t& st = ObsTest_State();

	st.savedDynObsCvar = ai_dynObstacles.GetBool();
	st.hasSavedDynObsCvar = true;
	if( !st.savedDynObsCvar )
	{
		ai_dynObstacles.SetBool( true );
	}
	if( !gameLocal.obsOverlayDynActive )
	{
		gameLocal.RebuildObstacleOverlay();
	}

	const idVec3 base = ObsTest_FindClearOrigin( false );
	const idVec3 kickOrigin = base + idVec3( 0.0f, 0.0f, 8.0f );
	st.kickDir = ObsTest_FindClearKickDir( kickOrigin );

	const idBounds crateBox( idVec3( -20.0f, -20.0f, 0.0f ), idVec3( 20.0f, 20.0f, 40.0f ) );
	const idBounds barrelBox( idVec3( -16.0f, -16.0f, 0.0f ), idVec3( 16.0f, 16.0f, 44.0f ) );
	const idBounds canBox( idVec3( -6.0f, -6.0f, 0.0f ), idVec3( 6.0f, 6.0f, 14.0f ) );
	const idBounds heavyBox( idVec3( -48.0f, -24.0f, 0.0f ), idVec3( 48.0f, 24.0f, 64.0f ) );

	// 20 crates (Tier 2A: 40x40x40u, mass 80)
	for( int i = 0; i < 20; i++ )
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -240.0f + ( float )( i % 5 ) * 48.0f, 128.0f + ( float )( i / 5 ) * 48.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn crate" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, crateBox, 80.0f );
		idEntityPtr<idEntity> ptr;
		ptr = ent;
		st.crates.Append( ptr );
	}

	// 20 barrels (Tier 2A: 32x32x44u, mass 80); barrel[0] placed at kickOrigin with clear runway
	for( int i = 0; i < 20; i++ )
	{
		idDict args;
		args.Set( "classname", "moveable_barrel1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		const idVec3 pos = ( i == 0 )
			? kickOrigin
			: ( base + idVec3( 128.0f + ( float )( i % 5 ) * 48.0f, 128.0f + ( float )( i / 5 ) * 48.0f, 8.0f ) );
		args.SetVector( "origin", pos );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn barrel" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, barrelBox, 80.0f );
		idEntityPtr<idEntity> ptr;
		ptr = ent;
		st.barrels.Append( ptr );
	}

	// 10 light cans (Tier 1 -> NONE: 12x12x14u, mass 10)
	for( int i = 0; i < 10; i++ )
	{
		idDict args;
		args.Set( "classname", "moveable_cannister" );
		args.Set( "mass", "10" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -120.0f + ( float )i * 24.0f, -128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn can" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, canBox, 10.0f );
		idEntityPtr<idEntity> ptr;
		ptr = ent;
		st.cans.Append( ptr );
	}

	// 1 heavy barricade (natural heuristic Tier 2B via 96x48x64u + mass 300 + notPushable 1)
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "300" );
		args.Set( "notPushable", "1" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -240.0f, -128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn heavy barricade" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, heavyBox, 300.0f );
		st.heavyBarricade = ent;
	}

	// 1 mover/static-bound crate (must be excluded -> NONE)
	{
		idDict masterArgs;
		masterArgs.Set( "classname", "func_static" );
		masterArgs.Set( "solid", "0" );
		masterArgs.Set( "mins", "-8 -8 0" );
		masterArgs.Set( "maxs", "8 8 16" );
		masterArgs.SetVector( "origin", base + idVec3( -240.0f, -192.0f, 8.0f ) );
		idEntity* masterEnt = NULL;
		if( !gameLocal.SpawnEntityDef( masterArgs, &masterEnt ) || masterEnt == NULL )
		{
			ObsTest_FailB1( "failed to spawn bind master" );
			return;
		}
		st.bindMaster = masterEnt;

		idDict crateArgs;
		crateArgs.Set( "classname", "moveable_metalbox1" );
		crateArgs.Set( "mass", "80" );
		crateArgs.Set( "nodrop", "1" );
		crateArgs.SetVector( "origin", base + idVec3( -240.0f, -192.0f, 24.0f ) );
		idEntity* boundEnt = NULL;
		if( !gameLocal.SpawnEntityDef( crateArgs, &boundEnt ) || boundEnt == NULL )
		{
			ObsTest_FailB1( "failed to spawn bound crate" );
			return;
		}
		ObsTest_SetMoveableBoxHull( boundEnt, crateBox, 80.0f );
		boundEnt->Bind( masterEnt, true );
		st.boundCrate = boundEnt;
	}

	// 1 brokenModel crate (Killed() swaps visual model but preserves collision -> stays registered with identical bounds & gridSlot)
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		args.Set( "health", "10" );
		args.Set( "broken", "models/mapobjects/lofi/suzanne/suzanne.obj" );
		args.SetVector( "origin", base + idVec3( -160.0f, -192.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn brokenModel crate" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, crateBox, 80.0f );
		st.brokenCrate = ent;
	}

	// 1 SetOrigin-teleported resting crate
	{
		st.teleportP0 = base + idVec3( -80.0f, -192.0f, 8.0f );
		st.teleportP1 = ObsTest_FindTeleportTarget( st.teleportP0 );
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", st.teleportP0 );
		idEntity* ent = NULL;
		if( !gameLocal.SpawnEntityDef( args, &ent ) || ent == NULL )
		{
			ObsTest_FailB1( "failed to spawn teleport crate" );
			return;
		}
		ObsTest_SetMoveableBoxHull( ent, crateBox, 80.0f );
		st.teleportCrate = ent;
	}

	// 1 intact brittle fracture barrier (tagged aas_obstacle 1; use planar ceilingsign.obj present in farm assets)
	{
		idDict args;
		args.Set( "classname", "func_fracture" );
		args.Set( "model", "models/mapobjects/signs/ceilingsign/ceilingsign.obj" );
		args.Set( "aas_obstacle", "1" );
		args.Set( "maxShardArea", "4096" );
		args.Set( "health", "10" );
		args.SetVector( "origin", base + idVec3( 0.0f, -192.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( gameLocal.SpawnEntityDef( args, &ent ) && ent != NULL && ent->IsType( idBrittleFracture::Type ) )
		{
			const idBrittleFracture* frac = static_cast<const idBrittleFracture*>( ent );
			if( !frac->IsBroken() && ( ent->GetPhysics()->GetContents( -1 ) & CONTENTS_SOLID ) != 0 )
			{
				st.fractureEnt = ent;
				st.hasFracture = true;
			}
			else
			{
				delete ent;
			}
		}
		if( !st.hasFracture )
		{
			ObsTest_FailB1( "failed to spawn intact solid func_fracture" );
			return;
		}
	}

	st.spawnTime = gameLocal.time;
	st.phase = OBSTEST_B1_PREDWELL;
	gameLocal.Printf( "aiDynObsTest b1: started at t=%d ms (waiting for pre-dwell, post-dwell, and mutations)\n", gameLocal.time );
}

/*
================
idGameLocal::TickAIDynObsTest
================
*/
void idGameLocal::TickAIDynObsTest()
{
	obsTestState_t& st = ObsTest_State();
	if( st.phase == OBSTEST_IDLE )
	{
		return;
	}

	const int settleMs = Max( 0, ai_dynObsSettleMs.GetInteger() );

	if( st.phase == OBSTEST_B1_PREDWELL )
	{
		// First tic after spawn (DrainDynamicObstacleQueue just ran)
		if( settleMs >= 50 && ( time - st.spawnTime ) < settleMs )
		{
			for( int i = 0; i < st.crates.Num(); i++ )
			{
				idEntity* e = st.crates[i].GetEntity();
				if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_PENDING_SETTLE )
				{
					ObsTest_FailB1( "pre-dwell crate not PENDING_SETTLE" );
					return;
				}
			}
			for( int i = 0; i < st.barrels.Num(); i++ )
			{
				idEntity* e = st.barrels[i].GetEntity();
				if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_PENDING_SETTLE )
				{
					ObsTest_FailB1( "pre-dwell barrel not PENDING_SETTLE" );
					return;
				}
			}
			for( int i = 0; i < st.cans.Num(); i++ )
			{
				idEntity* e = st.cans[i].GetEntity();
				if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_NONE )
				{
					ObsTest_FailB1( "pre-dwell light can not NONE" );
					return;
				}
			}
			idEntity* bound = st.boundCrate.GetEntity();
			if( bound == NULL || obsTrack[bound->entityNumber].state != OBS_STATE_NONE )
			{
				ObsTest_FailB1( "pre-dwell bound crate not NONE" );
				return;
			}
		}
		st.phase = OBSTEST_B1_POSTDWELL;
		return;
	}

	if( st.phase == OBSTEST_B1_POSTDWELL )
	{
		const int elapsed = time - st.spawnTime;
		if( elapsed < settleMs + 80 )
		{
			return;
		}
		if( obsDirtyQueues[obsDirtyActive].Num() > 0 && elapsed < settleMs + 2000 )
		{
			return;
		}

		// Verify post-dwell registrations
		for( int i = 0; i < st.cans.Num(); i++ )
		{
			idEntity* e = st.cans[i].GetEntity();
			if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_NONE )
			{
				ObsTest_FailB1( "post-dwell light can not NONE" );
				return;
			}
		}
		idEntity* bound = st.boundCrate.GetEntity();
		if( bound == NULL || obsTrack[bound->entityNumber].state != OBS_STATE_NONE )
		{
			ObsTest_FailB1( "post-dwell bound crate not NONE" );
			return;
		}
		for( int i = 0; i < st.crates.Num(); i++ )
		{
			idEntity* e = st.crates[i].GetEntity();
			if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_REGISTERED_2A || obsTrack[e->entityNumber].gridSlot < 0 )
			{
				ObsTest_FailB1( "post-dwell crate not REGISTERED_2A" );
				return;
			}
		}
		for( int i = 0; i < st.barrels.Num(); i++ )
		{
			idEntity* e = st.barrels[i].GetEntity();
			if( e == NULL || obsTrack[e->entityNumber].state != OBS_STATE_REGISTERED_2A || obsTrack[e->entityNumber].gridSlot < 0 )
			{
				ObsTest_FailB1( "post-dwell barrel not REGISTERED_2A" );
				return;
			}
		}
		idEntity* heavy = st.heavyBarricade.GetEntity();
		if( heavy == NULL || obsTrack[heavy->entityNumber].state != OBS_STATE_REGISTERED_2B
			|| obsTrack[heavy->entityNumber].gridSlot < 0
			|| ( aasList.Num() > 0 && obsTrack[heavy->entityNumber].aasHandle < 0 ) )
		{
			ObsTest_FailB1( "post-dwell heavy barricade not REGISTERED_2B with valid aasHandle" );
			return;
		}
		idEntity* broken = st.brokenCrate.GetEntity();
		if( broken == NULL || obsTrack[broken->entityNumber].state != OBS_STATE_REGISTERED_2A || obsTrack[broken->entityNumber].gridSlot < 0 )
		{
			ObsTest_FailB1( "post-dwell brokenModel crate not REGISTERED_2A" );
			return;
		}
		st.savedBrokenGridSlot = obsTrack[broken->entityNumber].gridSlot;
		st.savedBrokenBounds = obsTrack[broken->entityNumber].registeredBounds;

		idEntity* tele = st.teleportCrate.GetEntity();
		if( tele == NULL || obsTrack[tele->entityNumber].state != OBS_STATE_REGISTERED_2A
			|| !ObsTest_PropGridContainsEntity( st.teleportP0, 48.0f, tele->entityNumber ) )
		{
			ObsTest_FailB1( "post-dwell teleport crate not registered at P0" );
			return;
		}

		if( st.hasFracture )
		{
			idEntity* frac = st.fractureEnt.GetEntity();
			if( frac == NULL || obsTrack[frac->entityNumber].state != OBS_STATE_REGISTERED_2B
				|| ( aasList.Num() > 0 && obsTrack[frac->entityNumber].aasHandle < 0 ) )
			{
				ObsTest_FailB1( "post-dwell intact brittle fracture not REGISTERED_2B" );
				return;
			}
		}

		// Trigger mutations
		broken->Killed( NULL, NULL, 100, vec3_zero, 0 );

		tele->GetPhysics()->SetOrigin( st.teleportP1 );
		tele->GetPhysics()->PutToRest();

		// Fable M7: move the bind master and verify boundCrate stays excluded with 0 ghost walls
		idEntity* masterEnt = st.bindMaster.GetEntity();
		if( masterEnt != NULL )
		{
			masterEnt->SetOrigin( masterEnt->GetPhysics()->GetOrigin() + idVec3( 64.0f, 0.0f, 0.0f ) );
		}

		// Fable M7: hide crates[1] to verify Hide() removes its prop grid slot cleanly
		if( st.crates.Num() > 1 && st.crates[1].GetEntity() != NULL )
		{
			st.crates[1].GetEntity()->Hide();
		}

		idEntity* barrel0 = st.barrels[0].GetEntity();
		st.kickStartOrigin = barrel0->GetPhysics()->GetOrigin();
		barrel0->GetPhysics()->ApplyImpulse( 0, st.kickStartOrigin, st.kickDir * ( barrel0->GetPhysics()->GetMass() * 450.0f ) );

		if( st.hasFracture )
		{
			idEntity* frac = st.fractureEnt.GetEntity();
			if( frac != NULL )
			{
				frac->Killed( NULL, NULL, 100, vec3_zero, 0 );
			}
		}

		st.mutateTime = time;
		st.checkedImmediateMutate = false;
		st.barrelKickedUnreg = false;
		st.phase = OBSTEST_B1_MUTATIONS;
		return;
	}

	if( st.phase == OBSTEST_B1_MUTATIONS )
	{
		idEntity* broken = st.brokenCrate.GetEntity();
		idEntity* tele = st.teleportCrate.GetEntity();
		idEntity* barrel0 = st.barrels[0].GetEntity();
		if( broken == NULL || tele == NULL || barrel0 == NULL )
		{
			ObsTest_FailB1( "test entity disappeared during mutation phase" );
			return;
		}

		// Immediate post-mutation check (first tic after mutations drained)
		if( !st.checkedImmediateMutate && time > st.mutateTime )
		{
			st.checkedImmediateMutate = true;

			if( ObsTest_PropGridContainsEntity( st.teleportP0, 48.0f, tele->entityNumber ) )
			{
				ObsTest_FailB1( "ghost obstacle left at P0 after SetOrigin+PutToRest" );
				return;
			}
			if( obsTrack[broken->entityNumber].state != OBS_STATE_REGISTERED_2A
				|| obsTrack[broken->entityNumber].gridSlot != st.savedBrokenGridSlot
				|| obsTrack[broken->entityNumber].registeredBounds != st.savedBrokenBounds )
			{
				ObsTest_FailB1( "brokenModel crate changed registration/bounds/slot after Killed()" );
				return;
			}
			if( st.hasFracture )
			{
				idEntity* frac = st.fractureEnt.GetEntity();
				if( frac != NULL && ( obsTrack[frac->entityNumber].state != OBS_STATE_NONE
					|| obsTrack[frac->entityNumber].aasHandle >= 0
					|| obsTrack[frac->entityNumber].gridSlot >= 0 ) )
				{
					ObsTest_FailB1( "broken brittle fracture was not unregistered" );
					return;
				}
			}
			if( st.crates.Num() > 1 && st.crates[1].GetEntity() != NULL )
			{
				const int hidNum = st.crates[1].GetEntity()->entityNumber;
				if( obsTrack[hidNum].state != OBS_STATE_NONE || obsTrack[hidNum].gridSlot >= 0 )
				{
					ObsTest_FailB1( "hidden crate was not unregistered" );
					return;
				}
			}
			idEntity* bound = st.boundCrate.GetEntity();
			if( bound == NULL || obsTrack[bound->entityNumber].state != OBS_STATE_NONE || obsTrack[bound->entityNumber].gridSlot >= 0 )
			{
				ObsTest_FailB1( "moved bound crate did not remain excluded" );
				return;
			}
		}

		// Track kicked barrel moving > 20u and unregistering with zero ghost at kickStartOrigin
		if( !st.barrelKickedUnreg )
		{
			const float movedDist = ( barrel0->GetPhysics()->GetOrigin() - st.kickStartOrigin ).Length();
			if( movedDist > 20.0f
				&& obsTrack[barrel0->entityNumber].state == OBS_STATE_NONE
				&& !ObsTest_PropGridContainsEntity( st.kickStartOrigin, 48.0f, barrel0->entityNumber ) )
			{
				st.barrelKickedUnreg = true;
			}
		}

		const int elapsed = time - st.mutateTime;
		if( elapsed < settleMs + 150 )
		{
			return;
		}
		if( !st.barrelKickedUnreg && elapsed < settleMs + 2000 )
		{
			return;
		}

		if( !st.barrelKickedUnreg )
		{
			ObsTest_FailB1( "kicked barrel did not unregister after moving > 20u" );
			return;
		}
		if( obsTrack[broken->entityNumber].state != OBS_STATE_REGISTERED_2A
			|| obsTrack[broken->entityNumber].gridSlot != st.savedBrokenGridSlot
			|| obsTrack[broken->entityNumber].registeredBounds != st.savedBrokenBounds )
		{
			ObsTest_FailB1( "brokenModel crate registration drifted after dwell" );
			return;
		}
		if( obsTrack[tele->entityNumber].state != OBS_STATE_REGISTERED_2A
			|| obsTrack[tele->entityNumber].gridSlot < 0
			|| !ObsTest_PropGridContainsEntity( st.teleportP1, 48.0f, tele->entityNumber )
			|| ObsTest_PropGridContainsEntity( st.teleportP0, 48.0f, tele->entityNumber ) )
		{
			ObsTest_FailB1( "teleport crate failed to re-register cleanly at P1 with 0 ghost at P0" );
			return;
		}

		Printf( "GATE_B1: PASS\n" );
		ObsTest_Cleanup();
	}
}

/*
================
ObsTest_SeedB3
================
*/
static void ObsTest_SeedB3()
{
	const idVec3 base = ObsTest_FindClearOrigin( false );
	const idBounds crateBox( idVec3( -20.0f, -20.0f, 0.0f ), idVec3( 20.0f, 20.0f, 40.0f ) );
	const idBounds heavyBox( idVec3( -48.0f, -24.0f, 0.0f ), idVec3( 48.0f, 24.0f, 64.0f ) );

	int spawned2A = 0;
	int spawned2B = 0;
	int spawnedFrac = 0;

	// 2 Tier-2A crates (40x40x40, mass 80)
	for( int i = 0; i < 2; i++ )
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "80" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -128.0f + ( float )i * 96.0f, 128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( gameLocal.SpawnEntityDef( args, &ent ) && ent != NULL )
		{
			ObsTest_SetMoveableBoxHull( ent, crateBox, 80.0f );
			spawned2A++;
		}
	}

	// 1 Tier-2B heavy barricade (96x48x64, mass 300, notPushable 1)
	{
		idDict args;
		args.Set( "classname", "moveable_metalbox1" );
		args.Set( "mass", "300" );
		args.Set( "notPushable", "1" );
		args.Set( "nodrop", "1" );
		args.SetVector( "origin", base + idVec3( -128.0f, -128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( gameLocal.SpawnEntityDef( args, &ent ) && ent != NULL )
		{
			ObsTest_SetMoveableBoxHull( ent, heavyBox, 300.0f );
			spawned2B++;
		}
	}

	// 1 intact solid brittle fracture barrier (aas_obstacle 1)
	{
		idDict args;
		args.Set( "classname", "func_fracture" );
		args.Set( "model", "models/mapobjects/signs/ceilingsign/ceilingsign.obj" );
		args.Set( "aas_obstacle", "1" );
		args.Set( "maxShardArea", "4096" );
		args.Set( "health", "10" );
		args.SetVector( "origin", base + idVec3( 64.0f, -128.0f, 8.0f ) );
		idEntity* ent = NULL;
		if( gameLocal.SpawnEntityDef( args, &ent ) && ent != NULL && ent->IsType( idBrittleFracture::Type ) )
		{
			const idBrittleFracture* frac = static_cast<const idBrittleFracture*>( ent );
			if( !frac->IsBroken() && ( ent->GetPhysics()->GetContents( -1 ) & CONTENTS_SOLID ) != 0 )
			{
				spawnedFrac++;
			}
			else
			{
				delete ent;
			}
		}
	}

	gameLocal.Printf( "OBS_B3_SEED: spawned dyn2A=%d dyn2B=%d frac2B=%d\n", spawned2A, spawned2B, spawnedFrac );
}

/*
================
AIDynObsTest_Command_f
================
*/
void AIDynObsTest_Command_f( const idCmdArgs& args )
{
	if( gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.world == NULL )
	{
		gameLocal.Printf( "aiDynObsTest: requires an active loaded map\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( common->IsClient() )
	{
		gameLocal.Printf( "aiDynObsTest: server/host only\n" );
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "Usage: aiDynObsTest <b1 | b2_stress | b3_seed | dump_hash | verify>\n" );
		return;
	}

	const char* mode = args.Argv( 1 );
	if( idStr::Icmp( mode, "dump_hash" ) == 0 )
	{
		ObsTest_DumpHash();
	}
	else if( idStr::Icmp( mode, "verify" ) == 0 )
	{
		ObsTest_VerifyOverlay();
	}
	else if( idStr::Icmp( mode, "b2_stress" ) == 0 )
	{
		ObsTest_RunB2Stress();
	}
	else if( idStr::Icmp( mode, "b1" ) == 0 )
	{
		ObsTest_StartB1();
	}
	else if( idStr::Icmp( mode, "b3_seed" ) == 0 )
	{
		ObsTest_SeedB3();
	}
	else
	{
		gameLocal.Printf( "aiDynObsTest: unknown subcommand '%s' (expected b1, b2_stress, b3_seed, dump_hash, or verify)\n", mode );
	}
}

// ============================================================================
// WP-AD8 Automated Gate Test Harness (aasStaticPropTest d1 | d2 | verify)
// ============================================================================

static void StaticPropTest_RunD1()
{
	const int numRows = gameLocal.staticProps.Num();
	if( numRows <= 0 )
	{
		gameLocal.Printf( "GATE_AD8_D1: FAIL (staticProps.Num() == 0; enable staticPropRows or g_staticPropRows 1)\n" );
		return;
	}
	if( !gameLocal.staticProps.IsLinked() )
	{
		gameLocal.Printf( "GATE_AD8_D1: FAIL (staticProps.IsLinked() == false; rows=%d)\n", numRows );
		return;
	}

	const size_t tableBytes = gameLocal.staticProps.MemoryBytes();
	const double perRowBytes = ( ( double )tableBytes / ( double )numRows ) + 96.0;
	const double staticEntBytes = ( double )sizeof( idStaticEntity );
	const double ratio = ( staticEntBytes > 0.0 ) ? ( perRowBytes / staticEntBytes ) : 1.0;
	if( ratio > 0.60 )
	{
		gameLocal.Printf( "GATE_AD8_D1: FAIL (memory ratio %.3f > 0.60; perRow=%.1fB vs sizeof(idStaticEntity)=%uB)\n",
						  ratio, perRowBytes, ( unsigned int )sizeof( idStaticEntity ) );
		return;
	}

	static const idVec3 probeDirs[14] =
	{
		idVec3(  1.0f,  0.0f,  0.0f ),
		idVec3( -1.0f,  0.0f,  0.0f ),
		idVec3(  0.0f,  1.0f,  0.0f ),
		idVec3(  0.0f, -1.0f,  0.0f ),
		idVec3(  0.0f,  0.0f,  1.0f ),
		idVec3(  0.0f,  0.0f, -1.0f ),
		idVec3(  1.0f,  1.0f,  0.5f ),
		idVec3( -1.0f,  1.0f,  0.5f ),
		idVec3(  1.0f, -1.0f,  0.5f ),
		idVec3( -1.0f, -1.0f,  0.5f ),
		idVec3(  1.0f,  1.0f, -0.5f ),
		idVec3( -1.0f,  1.0f, -0.5f ),
		idVec3(  1.0f, -1.0f, -0.5f ),
		idVec3( -1.0f, -1.0f, -0.5f )
	};

	const idTraceModel boxTrm( idBounds( idVec3( -2.0f, -2.0f, -2.0f ), idVec3( 2.0f, 2.0f, 2.0f ) ) );
	idClipModel probeMdl( boxTrm, false );

	const int targetRows = Min( 8, numRows );
	const int stride = Max( 1, numRows / targetRows );
	int testedRows = 0;

	// Pass 0 samples evenly across the map; pass 1 fills from remaining rows if any sampled prop was fully embedded in world solid
	for( int pass = 0; pass < 2 && testedRows < targetRows; pass++ )
	{
		for( int r = 0; r < numRows && testedRows < targetRows; r++ )
		{
			const bool isStrideSample = ( ( r % stride ) == 0 );
			if( pass == 0 && !isStrideSample )
			{
				continue;
			}
			if( pass == 1 && isStrideSample )
			{
				continue;
			}

			const idClipModel* cm = gameLocal.staticProps.GetClipModel( r );
			if( cm == NULL || !cm->IsEnabled() || ( cm->GetContents() & CONTENTS_SOLID ) == 0 )
			{
				continue;
			}
			const cmHandle_t handle = cm->Handle();
			if( handle <= 0 )
			{
				gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d has invalid cmHandle %d)\n", r, ( int )handle );
				return;
			}

			const idBounds& ab = cm->GetAbsBounds();
			if( ab.IsCleared() )
			{
				gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d has cleared absBounds)\n", r );
				return;
			}

			const idVec3 center = ab.GetCenter();
			const idVec3 half = ( ab[1] - ab[0] ) * 0.5f;
			const float probeDist = half.Length() + 16.0f;

			for( int d = 0; d < 14; d++ )
			{
				idVec3 dir = probeDirs[d];
				dir.Normalize();
				const idVec3 localStart = center + dir * probeDist;

				trace_t localTr;
				collisionModelManager->Translation( &localTr, localStart, center, NULL, mat3_identity, CONTENTS_SOLID, handle, cm->GetOrigin(), cm->GetAxis() );
				if( localTr.fraction <= 0.0f || localTr.fraction >= 1.0f )
				{
					continue;
				}

				const idVec3 hitPt = localTr.endpos;
				const idVec3 ptStart = hitPt + dir * 4.0f;
				const idVec3 ptEnd = hitPt - dir * 2.0f;

				trace_t trPt;
				gameLocal.clip.TracePoint( trPt, ptStart, ptEnd, CONTENTS_SOLID, NULL );
				if( trPt.fraction <= 0.0f || trPt.fraction >= 1.0f || trPt.c.entityNum != ENTITYNUM_WORLD || trPt.c.id != r + 1 )
				{
					continue;
				}

				const idVec3 boxStart = hitPt + dir * 8.0f;
				trace_t trBox;
				gameLocal.clip.Translation( trBox, boxStart, ptEnd, &probeMdl, mat3_identity, CONTENTS_SOLID, NULL );
				if( trBox.fraction <= 0.0f || trBox.fraction >= 1.0f || trBox.c.entityNum != ENTITYNUM_WORLD || trBox.c.id != r + 1 )
				{
					continue;
				}

				if( trPt.c.id < 1 || trBox.c.id < 1
					|| CLIPMODEL_ID_TO_JOINT_HANDLE( trPt.c.id ) != INVALID_JOINT
					|| CLIPMODEL_ID_TO_JOINT_HANDLE( trBox.c.id ) != INVALID_JOINT )
				{
					gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d invalid id/joint: ptId=%d boxId=%d)\n", r, trPt.c.id, trBox.c.id );
					return;
				}

				idFixedWinding ptWinding;
				if( !gameLocal.clip.GetModelContactFeature( trPt.c, NULL, ptWinding ) || ptWinding.GetNumPoints() <= 0 )
				{
					gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d TracePoint GetModelContactFeature failed; pts=%d)\n", r, ptWinding.GetNumPoints() );
					return;
				}

				idFixedWinding boxWinding;
				if( !gameLocal.clip.GetModelContactFeature( trBox.c, NULL, boxWinding ) || boxWinding.GetNumPoints() <= 0 )
				{
					gameLocal.Printf( "GATE_AD8_D1: FAIL (row %d Translation GetModelContactFeature failed; pts=%d)\n", r, boxWinding.GetNumPoints() );
					return;
				}

				testedRows++;
				break;
			}
		}
	}

	if( testedRows <= 0 )
	{
		gameLocal.Printf( "GATE_AD8_D1: FAIL (0 of %d static prop rows hit via TracePoint+Translation)\n", numRows );
		return;
	}

	gameLocal.Printf( "GATE_AD8_D1: PASS (rows=%d tested=%d perRow=%.1fB staticEnt=%uB ratio=%.3f bytes=%" PRIuSIZE ")\n",
					  numRows, testedRows, perRowBytes, ( unsigned int )sizeof( idStaticEntity ), ratio, tableBytes );
}

static void StaticPropTest_RunD2()
{
	const idMapFile* mapFile = gameLocal.GetLoadedMap();
	if( mapFile == NULL )
	{
		gameLocal.Printf( "GATE_AD8_D2: FAIL (no loaded mapFile)\n" );
		return;
	}
	const int numAAS = gameLocal.NumAAS();
	if( numAAS <= 0 )
	{
		gameLocal.Printf( "GATE_AD8_D2: FAIL (no AAS loaded)\n" );
		return;
	}

	int numBinaryAAS = 0;
	int crcMatchedAAS = 0;
	int propObstacleAAS = 0;
	int totalPropRecords = 0;
	int verifiedGathers = 0;

	for( int i = 0; i < numAAS; i++ )
	{
		const idAAS* aas = gameLocal.GetAAS( i );
		if( aas == NULL || !aas->LoadedFromBinary() )
		{
			continue;
		}
		numBinaryAAS++;

		const uint32 baasCRC = aas->GetPropBakeCRC();
		if( baasCRC == 0u )
		{
			gameLocal.Printf( "GATE_AD8_D2: FAIL (AAS '%s' has propBakeCRC == 0)\n", gameLocal.GetAASName( i ) );
			return;
		}
		const uint32 expectedCRC = AAS_ComputeStaticPropBakeCRC( mapFile, collisionModelManager, gameLocal.GetAASName( i ), gameLocal.staticPropRowsActive ? 1 : 0 );
		if( baasCRC != expectedCRC )
		{
			gameLocal.Printf( "GATE_AD8_D2: FAIL (AAS '%s' propBakeCRC mismatch: baas=0x%08x vs map=0x%08x)\n",
							  gameLocal.GetAASName( i ), baasCRC, expectedCRC );
			return;
		}
		crcMatchedAAS++;

		if( aas->HasPropObstacles() )
		{
			propObstacleAAS++;
			const int nRecs = aas->GetNumPropRecords();
			totalPropRecords += nRecs;

			const idVec2* hullVerts = aas->GetPropHullVerts();
			if( hullVerts == NULL || aas->GetNumPropHullVerts() <= 0 )
			{
				gameLocal.Printf( "GATE_AD8_D2: FAIL (AAS '%s' has %d PROP records but no hull verts)\n", gameLocal.GetAASName( i ), nRecs );
				return;
			}

			int aasGatheredHits = 0;
			const int sampleCount = Min( 8, nRecs );
			for( int r = 0; r < sampleCount; r++ )
			{
				const baasPropRecord_t& rec = aas->GetPropRecord( r );
				const idBounds qBounds(
					idVec3( rec.boundsMin.x - 4.0f, rec.boundsMin.y - 4.0f, rec.minZ - 4.0f ),
					idVec3( rec.boundsMax.x + 4.0f, rec.boundsMax.y + 4.0f, rec.maxZ + 4.0f ) );
				int gathered[64];
				const int nGathered = aas->GatherPropObstaclesInBounds( qBounds, gathered, 64 );
				if( nGathered > 0 )
				{
					aasGatheredHits++;
					verifiedGathers += nGathered;
				}
			}
			if( nRecs > 0 && aasGatheredHits == 0 )
			{
				gameLocal.Printf( "GATE_AD8_D2: FAIL (AAS '%s' GatherPropObstaclesInBounds returned 0 around %d sampled PROP records)\n",
								  gameLocal.GetAASName( i ), sampleCount );
				return;
			}
		}
	}

	if( numBinaryAAS == 0 || crcMatchedAAS == 0 )
	{
		gameLocal.Printf( "GATE_AD8_D2: FAIL (no binary .baas with valid propBakeCRC loaded; binaryAAS=%d)\n", numBinaryAAS );
		return;
	}

	if( propObstacleAAS == 0 )
	{
		int smallPropRows = 0;
		const float minBakeRadius = aas_propBakeMinRadius.GetFloat();
		const int numRows = gameLocal.staticProps.Num();
		for( int r = 0; r < numRows; r++ )
		{
			if( !gameLocal.IsStaticPropRowAvoidable( r ) )
			{
				continue;
			}
			const idClipModel* cm = gameLocal.staticProps.GetClipModel( r );
			obs2DOBB_t obb;
			if( cm != NULL && Game_ObsExtract2DOBB( cm->GetBounds(), cm->GetOrigin(), cm->GetAxis(), obb ) && obb.radius < minBakeRadius )
			{
				smallPropRows++;
			}
		}
		if( smallPropRows > 0 )
		{
			gameLocal.Printf( "GATE_AD8_D2: FAIL (map has %d <%.1fu static prop rows but no AAS has PROP obstacles)\n", smallPropRows, minBakeRadius );
			return;
		}
	}

	if( gameLocal.NumActivePropObstacles() <= 0 )
	{
		gameLocal.Printf( "GATE_AD8_D2: FAIL (NumActivePropObstacles() == 0)\n" );
		return;
	}

	gameLocal.Printf( "GATE_AD8_D2: PASS (binaryAAS=%d crcMatched=%d propAAS=%d propRecords=%d gathered=%d activeGridProps=%d)\n",
					  numBinaryAAS, crcMatchedAAS, propObstacleAAS, totalPropRecords, verifiedGathers, gameLocal.NumActivePropObstacles() );
}

static void StaticPropTest_RunVerify()
{
	const int numRows = gameLocal.staticProps.Num();
	int linkedCount = 0;
	int errors = 0;

	for( int r = 0; r < numRows; r++ )
	{
		const idClipModel* cm = gameLocal.staticProps.GetClipModel( r );
		if( cm == NULL )
		{
			errors++;
			continue;
		}
		if( cm->IsLinked() )
		{
			linkedCount++;
		}
		if( cm->GetEntity() != gameLocal.world || cm->GetId() != r + 1 || !cm->IsLinked() || !cm->IsEnabled() )
		{
			errors++;
		}
	}

	if( numRows > 0 && !gameLocal.staticProps.IsLinked() )
	{
		errors++;
	}

	if( errors == 0 )
	{
		gameLocal.Printf( "GATE_AD8_VERIFY: PASS (rows=%d, linked=%d, bytes=%" PRIuSIZE ")\n",
						  numRows, linkedCount, gameLocal.staticProps.MemoryBytes() );
	}
	else
	{
		gameLocal.Printf( "GATE_AD8_VERIFY: FAIL (errors=%d, rows=%d, linked=%d, isLinked=%d, bytes=%" PRIuSIZE ")\n",
						  errors, numRows, linkedCount, gameLocal.staticProps.IsLinked() ? 1 : 0, gameLocal.staticProps.MemoryBytes() );
	}
}

/*
================
AASStaticPropTest_Command_f
================
*/
void AASStaticPropTest_Command_f( const idCmdArgs& args )
{
	if( gameLocal.GameState() != GAMESTATE_ACTIVE || gameLocal.world == NULL )
	{
		gameLocal.Printf( "aasStaticPropTest: requires an active loaded map\n" );
		return;
	}
	if( !gameLocal.CheatsOk( false ) )
	{
		return;
	}
	if( common->IsClient() )
	{
		gameLocal.Printf( "aasStaticPropTest: server/host only\n" );
		return;
	}
	if( args.Argc() < 2 )
	{
		gameLocal.Printf( "Usage: aasStaticPropTest <d1 | d2 | verify>\n" );
		return;
	}

	const char* mode = args.Argv( 1 );
	if( idStr::Icmp( mode, "d1" ) == 0 )
	{
		StaticPropTest_RunD1();
	}
	else if( idStr::Icmp( mode, "d2" ) == 0 )
	{
		StaticPropTest_RunD2();
	}
	else if( idStr::Icmp( mode, "verify" ) == 0 )
	{
		StaticPropTest_RunVerify();
	}
	else
	{
		gameLocal.Printf( "aasStaticPropTest: unknown subcommand '%s' (expected d1, d2, or verify)\n", mode );
	}
}

#endif // !defined( ID_RETAIL )
