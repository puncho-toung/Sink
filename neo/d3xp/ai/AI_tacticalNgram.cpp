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

#include <algorithm>
#include <limits.h>

static ID_INLINE uint32 ClampRegionId( uint32 r )
{
	return ( r > idAITacticalNgram::REGION_MASK ) ? idAITacticalNgram::REGION_MASK : r;
}

// Q16.16 lookup table for 2^(-i/64), i in [0..63] — zero powf/expf in deterministic gameplay code.
static const uint32 kHalfLifeFracQ16[64] =
{
	65536u, 64830u, 64132u, 63441u, 62757u, 62081u, 61413u, 60751u,
	60097u, 59449u, 58809u, 58176u, 57549u, 56929u, 56316u, 55709u,
	55109u, 54515u, 53928u, 53347u, 52773u, 52204u, 51642u, 51085u,
	50535u, 49991u, 49452u, 48920u, 48393u, 47871u, 47356u, 46846u,
	46341u, 45842u, 45348u, 44859u, 44376u, 43898u, 43425u, 42958u,
	42495u, 42037u, 41584u, 41136u, 40693u, 40255u, 39821u, 39392u,
	38968u, 38548u, 38133u, 37722u, 37316u, 36914u, 36516u, 36123u,
	35734u, 35349u, 34968u, 34591u, 34219u, 33850u, 33486u, 33125u
};

/*
================
idAITacticalNgram::idAITacticalNgram
================
*/
idAITacticalNgram::idAITacticalNgram()
{
	Clear();
}

/*
================
idAITacticalNgram::Clear
================
*/
void idAITacticalNgram::Clear()
{
	memset( entries, 0, sizeof( entries ) );
	memset( targets, 0, sizeof( targets ) );
	for( int i = 0; i < MAX_TARGETS; i++ )
	{
		targets[i].entityNumber = -1;
	}
	updateRev = 0;
	trackedAas = NULL;
	memset( &ctxCache, 0, sizeof( ctxCache ) );
}

/*
================
idAITacticalNgram::VirtualCellId
================
*/
uint32 idAITacticalNgram::VirtualCellId( const idVec3& pos )
{
	const float scaledX = pos.x * ( 1.0f / 2048.0f );
	const float scaledY = pos.y * ( 1.0f / 2048.0f );

	float fx;
	if( !( scaledX >= -511.0f ) )
	{
		fx = -511.0f;
	}
	else if( scaledX > 511.0f )
	{
		fx = 511.0f;
	}
	else
	{
		fx = idMath::Floor( scaledX );
	}

	float fy;
	if( !( scaledY >= -512.0f ) )
	{
		fy = -512.0f;
	}
	else if( scaledY > 511.0f )
	{
		fy = 511.0f;
	}
	else
	{
		fy = idMath::Floor( scaledY );
	}

	const int ix = idMath::ClampInt( 1, 1023, idMath::Ftoi( fx ) + 512 );
	const int iy = idMath::ClampInt( 0, 1023, idMath::Ftoi( fy ) + 512 );
	return ( ( uint32 )iy << 10 ) | ( uint32 )ix;
}

/*
================
idAITacticalNgram::VirtualCellCenter
================
*/
idVec3 idAITacticalNgram::VirtualCellCenter( uint32 cellId, float z )
{
	const int ix = ( int )( cellId & 1023u );
	const int iy = ( int )( ( cellId >> 10 ) & 1023u );
	const float cx = ( ( float )( ix - 512 ) + 0.5f ) * 2048.0f;
	const float cy = ( ( float )( iy - 512 ) + 0.5f ) * 2048.0f;
	return idVec3( cx, cy, z );
}

/*
================
idAITacticalNgram::ResolveRegionId
================
*/
uint32 idAITacticalNgram::ResolveRegionId( const idAAS* aas, const idVec3& pos, int& outPortal )
{
	outPortal = 0;

	if( aas != NULL && aas->GetNumClusters() > 2 )
	{
		const int areaNum = aas->PointAreaNum( pos );
		if( areaNum <= 0 )
		{
			return 0u;
		}
		const int c = aas->GetAreaCluster( areaNum );
		if( c < 0 )
		{
			outPortal = -c;
			return 0u;
		}
		if( c > 0 )
		{
			return ( ( uint32 )c > REGION_MASK ) ? REGION_MASK : ( uint32 )c;
		}
		return 0u;
	}

	return VirtualCellId( pos );
}

/*
================
idAITacticalNgram::MakeKey
================
*/
uint64 idAITacticalNgram::MakeKey( uint32 order, uint32 r2, uint32 r1, uint32 rNext )
{
	return ( ( uint64 )( order & 0xFu ) << 60 ) |
		   ( ( uint64 )( r2 & REGION_MASK ) << 40 ) |
		   ( ( uint64 )( r1 & REGION_MASK ) << 20 ) |
		   ( ( uint64 )( rNext & REGION_MASK ) );
}

/*
================
idAITacticalNgram::HalfLifeTics
================
*/
uint32 idAITacticalNgram::HalfLifeTics()
{
	const int sec = idMath::ClampInt( 1, 3600, ai_tacticalNgramHalfLifeSec.GetInteger() );
	const int tics = MSEC_TO_FRAME_FLOOR( sec * 1000 );
	return ( uint32 )Max( 1, tics );
}

/*
================
idAITacticalNgram::DecayWeightQ16
================
*/
uint32 idAITacticalNgram::DecayWeightStepQ16( uint32 wQ16, uint32 dt, uint32 halfLifeTics, uint32& outConsumedTics )
{
	if( wQ16 == 0u || dt == 0u )
	{
		outConsumedTics = 0u;
		return wQ16;
	}
	const uint32 hl = Max( 1u, halfLifeTics );
	const uint32 shifts = dt / hl;
	if( shifts >= 32u )
	{
		outConsumedTics = dt;
		return 0u;
	}
	uint32 decayed = wQ16 >> shifts;
	if( decayed == 0u )
	{
		outConsumedTics = dt;
		return 0u;
	}
	const uint32 rem = dt % hl;
	const uint32 fracIdx = ( uint32 )( ( ( uint64 )rem * 64u ) / ( uint64 )hl );
	outConsumedTics = shifts * hl + ( uint32 )( ( ( uint64 )fracIdx * ( uint64 )hl ) / 64u );
	decayed = ( uint32 )( ( ( uint64 )decayed * ( uint64 )kHalfLifeFracQ16[fracIdx & 63u] ) >> 16 );
	if( decayed == 0u )
	{
		outConsumedTics = dt;
	}
	return decayed;
}

uint32 idAITacticalNgram::DecayWeightQ16( uint32 wQ16, uint32 dt, uint32 halfLifeTics )
{
	uint32 unusedConsumed = 0u;
	return DecayWeightStepQ16( wQ16, dt, halfLifeTics, unusedConsumed );
}

/*
================
idAITacticalNgram::HashKey
================
*/
uint32 idAITacticalNgram::HashKey( uint64 key )
{
	key ^= key >> 30;
	key *= 0xbf58476d1ce4e5b9ULL;
	key ^= key >> 27;
	key *= 0x94d049bb133111ebULL;
	key ^= key >> 31;
	return ( uint32 )( key & ( uint64 )( MAX_ENTRIES - 1 ) );
}

/*
================
idAITacticalNgram::FindEntry
================
*/
const aiNgramEntry_t* idAITacticalNgram::FindEntry( uint64 key ) const
{
	const uint32 base = HashKey( key );
	for( int p = 0; p < MAX_PROBE; p++ )
	{
		const uint32 idx = ( base + ( uint32 )p ) & ( uint32 )( MAX_ENTRIES - 1 );
		const aiNgramEntry_t& e = entries[idx];
		if( e.key == key )
		{
			return &e;
		}
		if( e.key == 0u )
		{
			return NULL;
		}
	}
	return NULL;
}

/*
================
idAITacticalNgram::FindOrAllocEntry
================
*/
aiNgramEntry_t* idAITacticalNgram::FindOrAllocEntry( uint64 key, uint32 evalTic, uint32 hlTics )
{
	const uint32 base = HashKey( key );
	int victimIdx = -1;
	uint32 victimOrderRank = 2u;
	uint32 victimWeight = 0xFFFFFFFFu;
	uint32 victimTic = 0xFFFFFFFFu;

	for( int p = 0; p < MAX_PROBE; p++ )
	{
		const uint32 idx = ( base + ( uint32 )p ) & ( uint32 )( MAX_ENTRIES - 1 );
		aiNgramEntry_t& e = entries[idx];
		if( e.key == key )
		{
			return &e;
		}
		if( e.key == 0u )
		{
			return &e;
		}

		// Prefer preserving unigram entries (rank 1) over higher-order entries (rank 0) when evicting
		const uint32 order = ( uint32 )( e.key >> 60 );
		const uint32 orderRank = ( order == 1u ) ? 1u : 0u;
		const uint32 dt = ( evalTic >= e.lastUpdateTic ) ? ( evalTic - e.lastUpdateTic ) : 0u;
		const uint32 decayed = DecayWeightQ16( e.weightQ16, dt, hlTics );
		if( victimIdx < 0 ||
			orderRank < victimOrderRank ||
			( orderRank == victimOrderRank && ( decayed < victimWeight || ( decayed == victimWeight && e.lastUpdateTic < victimTic ) ) ) )
		{
			victimIdx = ( int )idx;
			victimOrderRank = orderRank;
			victimWeight = decayed;
			victimTic = e.lastUpdateTic;
		}
	}

	aiNgramEntry_t& victim = entries[victimIdx];
	memset( &victim, 0, sizeof( victim ) );
	return &victim;
}

/*
================
idAITacticalNgram::UpsertEntry
================
*/
void idAITacticalNgram::UpsertEntry( uint64 key, int32 exitPortal, uint32 dwellTics, uint32 evalTic, uint32 hlTics )
{
	aiNgramEntry_t* e = FindOrAllocEntry( key, evalTic, hlTics );
	const uint32 clampedDwell = Min( dwellTics, 65535u );

	if( e->key == 0u )
	{
		e->key = key;
		e->weightQ16 = ONE_Q16;
		e->lastUpdateTic = evalTic;
		e->exitPortal = exitPortal;
		e->avgDwellTics = ( uint16 )clampedDwell;
		e->obsCount = 1u;
		return;
	}

	const uint32 dt = ( evalTic >= e->lastUpdateTic ) ? ( evalTic - e->lastUpdateTic ) : 0u;
	uint32 consumed = 0u;
	uint32 w = DecayWeightStepQ16( e->weightQ16, dt, hlTics, consumed );
	const uint32 newLastUpdateTic = ( dt > 0u ) ? ( ( w == 0u ) ? evalTic : ( e->lastUpdateTic + consumed ) ) : e->lastUpdateTic;
	if( w > 0xFFFFFFFFu - ONE_Q16 )
	{
		w = 0xFFFFFFFFu;
	}
	else
	{
		w += ONE_Q16;
	}
	e->weightQ16 = w;
	e->lastUpdateTic = newLastUpdateTic;
	if( exitPortal > 0 )
	{
		e->exitPortal = exitPortal;
	}

	const uint32 prevObs = ( uint32 )e->obsCount;
	const uint32 n = Min( prevObs, 63u );
	e->avgDwellTics = ( uint16 )( ( ( uint32 )e->avgDwellTics * n + clampedDwell ) / ( n + 1u ) );
	if( e->obsCount < 65535u )
	{
		e->obsCount++;
	}
}

/*
================
idAITacticalNgram::FindTarget
================
*/
const aiNgramTarget_t* idAITacticalNgram::FindTarget( int targetEntNum ) const
{
	if( targetEntNum >= 0 )
	{
		for( int i = 0; i < MAX_TARGETS; i++ )
		{
			if( targets[i].entityNumber == targetEntNum )
			{
				return &targets[i];
			}
		}
		return NULL;
	}

	const aiNgramTarget_t* best = NULL;
	for( int i = 0; i < MAX_TARGETS; i++ )
	{
		if( targets[i].entityNumber >= 0 && targets[i].currentRegion != 0u )
		{
			if( best == NULL || targets[i].lastSeenTic > best->lastSeenTic ||
				( targets[i].lastSeenTic == best->lastSeenTic && targets[i].entityNumber < best->entityNumber ) )
			{
				best = &targets[i];
			}
		}
	}
	return best;
}

/*
================
idAITacticalNgram::FindOrAllocTarget
================
*/
aiNgramTarget_t* idAITacticalNgram::FindOrAllocTarget( int entityNumber, int spawnId, int framenum )
{
	int freeIdx = -1;
	int oldestIdx = 0;

	for( int i = 0; i < MAX_TARGETS; i++ )
	{
		if( targets[i].entityNumber == entityNumber )
		{
			if( targets[i].spawnId != spawnId )
			{
				memset( &targets[i], 0, sizeof( targets[i] ) );
				targets[i].entityNumber = entityNumber;
				targets[i].spawnId = spawnId;
				targets[i].enterTic = framenum;
			}
			return &targets[i];
		}
		if( targets[i].entityNumber < 0 && freeIdx < 0 )
		{
			freeIdx = i;
		}
		if( targets[i].lastSeenTic < targets[oldestIdx].lastSeenTic )
		{
			oldestIdx = i;
		}
	}

	const int idx = ( freeIdx >= 0 ) ? freeIdx : oldestIdx;
	memset( &targets[idx], 0, sizeof( targets[idx] ) );
	targets[idx].entityNumber = entityNumber;
	targets[idx].spawnId = spawnId;
	targets[idx].enterTic = framenum;
	return &targets[idx];
}

/*
================
idAITacticalNgram::GetTargetContext
================
*/
void idAITacticalNgram::GetTargetContext( const aiNgramTarget_t* target, uint32& outPrev2, uint32& outPrev1 ) const
{
	outPrev2 = 0u;
	outPrev1 = 0u;
	if( target == NULL || target->currentRegion == 0u )
	{
		return;
	}
	outPrev1 = target->currentRegion & REGION_MASK;
	if( target->ringCount >= 2 )
	{
		const int prevIdx = ( target->ringHead - 2 + RING_SIZE ) & ( RING_SIZE - 1 );
		outPrev2 = target->ringRegion[prevIdx] & REGION_MASK;
	}
}

/*
================
idAITacticalNgram::RecordObservation
================
*/
void idAITacticalNgram::RecordObservation( int entityNumber, int spawnId, const idAAS* aas, const idVec3& pos, int framenum )
{
	if( entityNumber < 0 )
	{
		return;
	}
	if( aas != NULL && trackedAas == NULL )
	{
		trackedAas = aas;
	}
	else if( trackedAas != NULL && aas != NULL && aas != trackedAas )
	{
		return;
	}
	int portal = 0;
	uint32 regionId = ResolveRegionId( aas, pos, portal );

	// Fable M2: 64u hysteresis band around 2048u open-terrain cell boundaries to prevent ABAB edge chatter.
	const bool virtualMode = ( aas == NULL || aas->GetNumClusters() <= 2 );
	if( virtualMode && regionId != 0u )
	{
		const aiNgramTarget_t* existing = FindTarget( entityNumber );
		if( existing != NULL && existing->spawnId == spawnId && existing->currentRegion != 0u && regionId != existing->currentRegion )
		{
			const uint32 curCell = existing->currentRegion;
			const float curMinX = ( float )( ( int )( curCell & 1023u ) - 512 ) * 2048.0f;
			const float curMaxX = curMinX + 2048.0f;
			const float curMinY = ( float )( ( int )( ( curCell >> 10 ) & 1023u ) - 512 ) * 2048.0f;
			const float curMaxY = curMinY + 2048.0f;
			const float margin = 64.0f;
			if( pos.x >= curMinX - margin && pos.x <= curMaxX + margin &&
				pos.y >= curMinY - margin && pos.y <= curMaxY + margin )
			{
				regionId = curCell;
			}
		}
	}

	RecordRegionObservation( entityNumber, spawnId, regionId, portal, framenum );
}

/*
================
idAITacticalNgram::RecordRegionObservation
================
*/
void idAITacticalNgram::RecordRegionObservation( int entityNumber, int spawnId, uint32 regionId, int exitPortal, int framenum )
{
	if( entityNumber < 0 )
	{
		return;
	}

	aiNgramTarget_t* target = FindOrAllocTarget( entityNumber, spawnId, framenum );
	target->lastSeenTic = framenum;

	const uint32 cleanRegion = ClampRegionId( regionId );
	if( cleanRegion == 0u )
	{
		if( exitPortal > 0 )
		{
			target->pendingPortal = exitPortal;
		}
		return;
	}

	if( target->currentRegion == 0u )
	{
		target->currentRegion = cleanRegion;
		target->enterTic = framenum;
		target->pendingPortal = 0;
		target->ringRegion[target->ringHead] = cleanRegion;
		target->ringEnterTic[target->ringHead] = framenum;
		target->ringExitPortal[target->ringHead] = 0;
		target->ringHead = ( target->ringHead + 1 ) & ( RING_SIZE - 1 );
		if( target->ringCount < RING_SIZE )
		{
			target->ringCount++;
		}
		return;
	}

	if( target->currentRegion == cleanRegion )
	{
		target->pendingPortal = 0;
		return;
	}

	const uint32 r_prev1 = target->currentRegion & REGION_MASK;
	uint32 r_prev2 = 0u;
	if( target->ringCount >= 2 )
	{
		const int prev2Idx = ( target->ringHead - 2 + RING_SIZE ) & ( RING_SIZE - 1 );
		r_prev2 = target->ringRegion[prev2Idx] & REGION_MASK;
	}

	const int32 usedPortal = ( exitPortal > 0 ) ? exitPortal : target->pendingPortal;
	const uint32 dwellTics = ( framenum >= target->enterTic ) ? ( uint32 )Min( framenum - target->enterTic, 65535 ) : 0u;
	const uint32 evalTic = ( framenum >= 0 ) ? ( uint32 )framenum : 0u;
	const uint32 hlTics = HalfLifeTics();

	UpsertEntry( MakeKey( 1u, 0u, 0u, cleanRegion ), usedPortal, dwellTics, evalTic, hlTics );
	UpsertEntry( MakeKey( 2u, 0u, r_prev1, cleanRegion ), usedPortal, dwellTics, evalTic, hlTics );
	if( r_prev2 != 0u )
	{
		UpsertEntry( MakeKey( 3u, r_prev2, r_prev1, cleanRegion ), usedPortal, dwellTics, evalTic, hlTics );
	}

	const int lastSlot = ( target->ringHead - 1 + RING_SIZE ) & ( RING_SIZE - 1 );
	target->ringExitPortal[lastSlot] = usedPortal;

	target->ringRegion[target->ringHead] = cleanRegion;
	target->ringEnterTic[target->ringHead] = framenum;
	target->ringExitPortal[target->ringHead] = 0;
	target->ringHead = ( target->ringHead + 1 ) & ( RING_SIZE - 1 );
	if( target->ringCount < RING_SIZE )
	{
		target->ringCount++;
	}

	target->currentRegion = cleanRegion;
	target->enterTic = framenum;
	target->pendingPortal = 0;
	updateRev++;
	ctxCache.valid = false;

#if !defined( ID_RETAIL )
	if( ai_tacticalNgramVerify.GetBool() )
	{
		VerifyIntegrity();
	}
#endif
}

/*
================
idAITacticalNgram::Tick
================
*/
void idAITacticalNgram::Tick( int framenum )
{
	// Fable m8: Evict targets whose entity slot was freed or recycled with a new spawnId.
	for( int i = 0; i < MAX_TARGETS; i++ )
	{
		const int entNum = targets[i].entityNumber;
		if( entNum >= 0 && ( entNum >= MAX_GENTITIES || gameLocal.entities[entNum] == NULL || gameLocal.spawnIds[entNum] != targets[i].spawnId ) )
		{
			memset( &targets[i], 0, sizeof( targets[i] ) );
			targets[i].entityNumber = -1;
		}
	}

	const idAAS* aas = NULL;
	for( int i = 0; i < gameLocal.NumAAS(); i++ )
	{
		aas = gameLocal.GetAAS( i );
		if( aas != NULL )
		{
			break;
		}
	}
	trackedAas = aas;

	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		idEntity* ent = gameLocal.entities[i];
		if( ent != NULL && ent->IsType( idPlayer::Type ) && !ent->fl.hidden )
		{
			RecordObservation( ent->entityNumber, gameLocal.spawnIds[ent->entityNumber], aas, ent->GetPhysics()->GetOrigin(), framenum );
		}
	}

	idActor* alertEnt = gameLocal.GetAlertEntity();
	if( alertEnt != NULL && !alertEnt->fl.hidden && alertEnt->health > 0 && !alertEnt->IsType( idPlayer::Type ) )
	{
		RecordObservation( alertEnt->entityNumber, gameLocal.spawnIds[alertEnt->entityNumber], aas, alertEnt->GetPhysics()->GetOrigin(), framenum );
	}
}

/*
================
idAITacticalNgram::ComputeContextStats
================
*/
void idAITacticalNgram::ComputeContextStats( uint32 prev2, uint32 prev1, int32 evalTic, uint32 hlTics, aiNgramContextCache_t& outStats ) const
{
	outStats.updateRev = updateRev;
	outStats.evalTic = evalTic;
	outStats.halfLifeTics = hlTics;
	outStats.prev2 = prev2;
	outStats.prev1 = prev1;
	outStats.totalW3 = 0u;
	outStats.totalW2 = 0u;
	outStats.totalW1 = 0u;
	outStats.num3 = 0u;
	outStats.num2 = 0u;

	const uint64 prefix3 = MakeKey( 3u, prev2, prev1, 0u );
	const uint64 prefix2 = MakeKey( 2u, 0u, prev1, 0u );
	const uint64 prefix1 = MakeKey( 1u, 0u, 0u, 0u );
	const uint64 contextMask = ~( ( uint64 )REGION_MASK );
	const uint32 uEvalTic = ( evalTic >= 0 ) ? ( uint32 )evalTic : 0u;

	for( int i = 0; i < MAX_ENTRIES; i++ )
	{
		const aiNgramEntry_t& e = entries[i];
		if( e.key == 0u )
		{
			continue;
		}
		const uint64 ctx = e.key & contextMask;
		if( ctx != prefix1 &&
			( prev1 == 0u || ctx != prefix2 ) &&
			( prev2 == 0u || prev1 == 0u || ctx != prefix3 ) )
		{
			continue;
		}
		const uint32 dt = ( uEvalTic >= e.lastUpdateTic ) ? ( uEvalTic - e.lastUpdateTic ) : 0u;
		const uint32 w = DecayWeightQ16( e.weightQ16, dt, hlTics );
		if( w == 0u )
		{
			continue;
		}

		if( ctx == prefix1 )
		{
			outStats.totalW1 += w;
		}
		else if( ctx == prefix2 )
		{
			outStats.totalW2 += w;
			outStats.num2++;
		}
		else
		{
			outStats.totalW3 += w;
			outStats.num3++;
		}
	}

	outStats.lambda2Q16 = ( outStats.totalW2 > 0u )
		? ( ( outStats.totalW1 > 0u ) ? ( uint32 )( ( outStats.totalW2 << 16 ) / ( outStats.totalW2 + ( uint64 )outStats.num2 * ONE_Q16 ) ) : ONE_Q16 )
		: 0u;
	outStats.lambda3Q16 = ( outStats.totalW3 > 0u )
		? ( ( outStats.totalW2 > 0u || outStats.totalW1 > 0u ) ? ( uint32 )( ( outStats.totalW3 << 16 ) / ( outStats.totalW3 + ( uint64 )outStats.num3 * ONE_Q16 ) ) : ONE_Q16 )
		: 0u;
	outStats.valid = true;
}

/*
================
idAITacticalNgram::ComputeBackoffProbQ16
================
*/
uint32 idAITacticalNgram::ComputeBackoffProbQ16( const aiNgramContextCache_t& stats, uint32 w3, uint32 w2, uint32 w1 ) const
{
	const uint32 p1 = ( stats.totalW1 > 0u ) ? ( uint32 )( ( ( uint64 )w1 << 16 ) / stats.totalW1 ) : 0u;
	const uint32 p2Mle = ( stats.totalW2 > 0u ) ? ( uint32 )( ( ( uint64 )w2 << 16 ) / stats.totalW2 ) : 0u;
	const uint32 p2 = ( stats.lambda2Q16 > 0u )
		? ( uint32 )( ( ( uint64 )stats.lambda2Q16 * ( uint64 )p2Mle + ( uint64 )( ONE_Q16 - stats.lambda2Q16 ) * ( uint64 )p1 ) >> 16 )
		: p1;
	const uint32 p3Mle = ( stats.totalW3 > 0u ) ? ( uint32 )( ( ( uint64 )w3 << 16 ) / stats.totalW3 ) : 0u;
	const uint32 p3 = ( stats.lambda3Q16 > 0u )
		? ( uint32 )( ( ( uint64 )stats.lambda3Q16 * ( uint64 )p3Mle + ( uint64 )( ONE_Q16 - stats.lambda3Q16 ) * ( uint64 )p2 ) >> 16 )
		: p2;
	return p3;
}

/*
================
idAITacticalNgram::PredictNextClusters
================
*/
int idAITacticalNgram::PredictNextClusters( int targetEntNum, aiNgramPrediction_t* out, int maxOut, int currentTic ) const
{
	const aiNgramTarget_t* target = FindTarget( targetEntNum );
	if( target == NULL )
	{
		return 0;
	}
	uint32 prev2 = 0u, prev1 = 0u;
	GetTargetContext( target, prev2, prev1 );
	return PredictFromContext( prev2, prev1, out, maxOut, currentTic );
}

/*
================
idAITacticalNgram::PredictFromContext
================
*/
int idAITacticalNgram::PredictFromContext( uint32 prev2, uint32 prev1, aiNgramPrediction_t* out, int maxOut, int currentTic ) const
{
	if( out == NULL || maxOut <= 0 )
	{
		return 0;
	}

	const uint32 r2 = ClampRegionId( prev2 );
	const uint32 r1 = ClampRegionId( prev1 );
	const int32 evalTic = ( currentTic >= 0 ) ? currentTic : gameLocal.framenum;
	const uint32 uEvalTic = ( evalTic >= 0 ) ? ( uint32 )evalTic : 0u;
	const uint32 hlTics = HalfLifeTics();

	aiNgramContextCache_t stats;
	if( ctxCache.valid &&
		ctxCache.updateRev == updateRev &&
		ctxCache.evalTic == evalTic &&
		ctxCache.halfLifeTics == hlTics &&
		ctxCache.prev2 == r2 &&
		ctxCache.prev1 == r1 )
	{
		stats = ctxCache;
	}
	else
	{
		ComputeContextStats( r2, r1, evalTic, hlTics, stats );
		ctxCache = stats;
	}

	if( stats.totalW1 == 0u && stats.totalW2 == 0u && stats.totalW3 == 0u )
	{
		return 0;
	}

	auto betterThan = []( const aiNgramPrediction_t& a, const aiNgramPrediction_t& b ) -> bool
	{
		if( a.probQ16 != b.probQ16 )
		{
			return a.probQ16 > b.probQ16;
		}
		return a.regionId < b.regionId;
	};

	const uint64 prefix3 = MakeKey( 3u, r2, r1, 0u );
	const uint64 prefix2 = MakeKey( 2u, 0u, r1, 0u );
	const uint64 prefix1 = MakeKey( 1u, 0u, 0u, 0u );
	const uint64 contextMask = ~( ( uint64 )REGION_MASK );
	int count = 0;

	for( int i = 0; i < MAX_ENTRIES; i++ )
	{
		const aiNgramEntry_t& e = entries[i];
		if( e.key == 0u )
		{
			continue;
		}
		const uint64 ctx = e.key & contextMask;
		if( ctx != prefix1 &&
			( r1 == 0u || ctx != prefix2 ) &&
			( r2 == 0u || r1 == 0u || ctx != prefix3 ) )
		{
			continue;
		}

		const uint32 rNext = ( uint32 )( e.key & REGION_MASK );
		if( rNext == 0u || ( r1 != 0u && rNext == r1 ) )
		{
			continue;
		}

		const uint32 order = ( uint32 )( e.key >> 60 );
		const aiNgramEntry_t* e1 = NULL;
		const aiNgramEntry_t* e2 = NULL;
		const aiNgramEntry_t* e3 = NULL;

		// Canonical lowest-existing-order deduplication without stack/heap scratch buffers.
		if( order == 1u )
		{
			e1 = &e;
			e2 = ( r1 != 0u && stats.totalW2 > 0u ) ? FindEntry( MakeKey( 2u, 0u, r1, rNext ) ) : NULL;
			e3 = ( r2 != 0u && r1 != 0u && stats.totalW3 > 0u ) ? FindEntry( MakeKey( 3u, r2, r1, rNext ) ) : NULL;
		}
		else if( order == 2u )
		{
			if( FindEntry( MakeKey( 1u, 0u, 0u, rNext ) ) != NULL )
			{
				continue;
			}
			e2 = &e;
			e3 = ( r2 != 0u && r1 != 0u && stats.totalW3 > 0u ) ? FindEntry( MakeKey( 3u, r2, r1, rNext ) ) : NULL;
		}
		else if( order == 3u )
		{
			if( FindEntry( MakeKey( 1u, 0u, 0u, rNext ) ) != NULL ||
				( r1 != 0u && FindEntry( MakeKey( 2u, 0u, r1, rNext ) ) != NULL ) )
			{
				continue;
			}
			e3 = &e;
		}
		else
		{
			continue;
		}

		const uint32 w3 = ( e3 != NULL ) ? DecayWeightQ16( e3->weightQ16, ( uEvalTic >= e3->lastUpdateTic ) ? ( uEvalTic - e3->lastUpdateTic ) : 0u, hlTics ) : 0u;
		const uint32 w2 = ( e2 != NULL ) ? DecayWeightQ16( e2->weightQ16, ( uEvalTic >= e2->lastUpdateTic ) ? ( uEvalTic - e2->lastUpdateTic ) : 0u, hlTics ) : 0u;
		const uint32 w1 = ( e1 != NULL ) ? DecayWeightQ16( e1->weightQ16, ( uEvalTic >= e1->lastUpdateTic ) ? ( uEvalTic - e1->lastUpdateTic ) : 0u, hlTics ) : 0u;

		const uint32 probQ16 = ComputeBackoffProbQ16( stats, w3, w2, w1 );
		if( probQ16 == 0u )
		{
			continue;
		}

		const aiNgramEntry_t* bestOrder = ( w3 > 0u ) ? e3 : ( ( w2 > 0u ) ? e2 : e1 );
		aiNgramPrediction_t cand;
		cand.regionId = rNext;
		cand.probQ16 = probQ16;
		cand.exitPortal = ( bestOrder != NULL ) ? bestOrder->exitPortal : 0;
		cand.avgDwellTics = ( bestOrder != NULL ) ? bestOrder->avgDwellTics : 0u;
		cand.obsCount = ( bestOrder != NULL ) ? bestOrder->obsCount : 0u;

		if( maxOut == 1 )
		{
			if( count == 0 || betterThan( cand, out[0] ) )
			{
				out[0] = cand;
				count = 1;
			}
		}
		else
		{
			if( count < maxOut )
			{
				out[count++] = cand;
				if( count == maxOut )
				{
					std::make_heap( out, out + maxOut, betterThan );
				}
			}
			else if( betterThan( cand, out[0] ) )
			{
				std::pop_heap( out, out + maxOut, betterThan );
				out[maxOut - 1] = cand;
				std::push_heap( out, out + maxOut, betterThan );
			}
		}
	}

	if( count > 1 )
	{
		std::sort( out, out + count, betterThan );
	}
	return count;
}

/*
================
idAITacticalNgram::PredictTrajectory
================
*/
int idAITacticalNgram::PredictTrajectory( int targetEntNum, int horizonSteps, aiNgramPrediction_t* outPath, int currentTic ) const
{
	if( outPath == NULL || horizonSteps <= 0 )
	{
		return 0;
	}
	const aiNgramTarget_t* target = FindTarget( targetEntNum );
	if( target == NULL )
	{
		return 0;
	}

	uint32 r2 = 0u, r1 = 0u;
	GetTargetContext( target, r2, r1 );
	int32 evalTic = ( currentTic >= 0 ) ? currentTic : gameLocal.framenum;
	uint32 cumulativeProbQ16 = ONE_Q16;
	const int maxSteps = Min( horizonSteps, 16 );
	int steps = 0;

	for( int s = 0; s < maxSteps; s++ )
	{
		aiNgramPrediction_t stepPred;
		if( PredictFromContext( r2, r1, &stepPred, 1, evalTic ) <= 0 )
		{
			break;
		}
		cumulativeProbQ16 = ( uint32 )( ( ( uint64 )cumulativeProbQ16 * ( uint64 )stepPred.probQ16 ) >> 16 );
		stepPred.probQ16 = cumulativeProbQ16;
		outPath[steps++] = stepPred;

		r2 = r1;
		r1 = stepPred.regionId;
		const int64 nextTic = ( int64 )evalTic + ( int64 )stepPred.avgDwellTics;
		evalTic = ( nextTic > INT_MAX ) ? INT_MAX : ( int32 )nextTic;
	}
	return steps;
}

/*
================
idAITacticalNgram::DetectLoop
================
*/
bool idAITacticalNgram::DetectLoop( int targetEntNum, aiNgramLoopInfo_t& outLoop ) const
{
	memset( &outLoop, 0, sizeof( outLoop ) );

	const aiNgramTarget_t* target = FindTarget( targetEntNum );
	if( target == NULL || target->ringCount < 4 )
	{
		return false;
	}

	const int n = target->ringCount;
	uint32 seq[RING_SIZE];
	const int startIdx = ( target->ringHead - n + RING_SIZE ) & ( RING_SIZE - 1 );
	for( int i = 0; i < n; i++ )
	{
		seq[i] = target->ringRegion[( startIdx + i ) & ( RING_SIZE - 1 )];
	}

	for( int L = 2; L <= 6; L++ )
	{
		if( n < 2 * L )
		{
			continue;
		}
		int matchCount = 0;
		for( int idx = n - 1; idx >= L; idx-- )
		{
			if( seq[idx] == seq[idx - L] )
			{
				matchCount++;
			}
			else
			{
				break;
			}
		}
		if( matchCount >= L )
		{
			outLoop.detected = true;
			outLoop.cycleLen = L;
			outLoop.repeats = ( matchCount + L ) / L;
			for( int k = 0; k < L; k++ )
			{
				outLoop.cycleRegions[k] = seq[n - L + k];
			}
			return true;
		}
	}

	return false;
}

/*
================
idAITacticalNgram::ScoreSearchCluster
================
*/
uint32 idAITacticalNgram::ScoreSearchCluster( int targetEntNum, uint32 regionId, int currentTic ) const
{
	const uint32 cleanRegion = ClampRegionId( regionId );
	if( cleanRegion == 0u )
	{
		return 0u;
	}

	const aiNgramTarget_t* target = FindTarget( targetEntNum );
	if( target == NULL )
	{
		return 0u;
	}

	uint32 r2 = 0u, r1 = 0u;
	GetTargetContext( target, r2, r1 );
	if( r1 != 0u && cleanRegion == r1 )
	{
		return 0u;
	}
	const int32 evalTic = ( currentTic >= 0 ) ? currentTic : gameLocal.framenum;
	const uint32 uEvalTic = ( evalTic >= 0 ) ? ( uint32 )evalTic : 0u;
	const uint32 hlTics = HalfLifeTics();

	if( !ctxCache.valid ||
		ctxCache.updateRev != updateRev ||
		ctxCache.evalTic != evalTic ||
		ctxCache.halfLifeTics != hlTics ||
		ctxCache.prev2 != r2 ||
		ctxCache.prev1 != r1 )
	{
		ComputeContextStats( r2, r1, evalTic, hlTics, ctxCache );
	}

	if( ctxCache.totalW1 == 0u && ctxCache.totalW2 == 0u && ctxCache.totalW3 == 0u )
	{
		return 0u;
	}

	const aiNgramEntry_t* e3 = ( r2 != 0u && r1 != 0u ) ? FindEntry( MakeKey( 3u, r2, r1, cleanRegion ) ) : NULL;
	const aiNgramEntry_t* e2 = ( r1 != 0u ) ? FindEntry( MakeKey( 2u, 0u, r1, cleanRegion ) ) : NULL;
	const aiNgramEntry_t* e1 = FindEntry( MakeKey( 1u, 0u, 0u, cleanRegion ) );

	const uint32 w3 = ( e3 != NULL ) ? DecayWeightQ16( e3->weightQ16, ( uEvalTic >= e3->lastUpdateTic ) ? ( uEvalTic - e3->lastUpdateTic ) : 0u, hlTics ) : 0u;
	const uint32 w2 = ( e2 != NULL ) ? DecayWeightQ16( e2->weightQ16, ( uEvalTic >= e2->lastUpdateTic ) ? ( uEvalTic - e2->lastUpdateTic ) : 0u, hlTics ) : 0u;
	const uint32 w1 = ( e1 != NULL ) ? DecayWeightQ16( e1->weightQ16, ( uEvalTic >= e1->lastUpdateTic ) ? ( uEvalTic - e1->lastUpdateTic ) : 0u, hlTics ) : 0u;

	return ComputeBackoffProbQ16( ctxCache, w3, w2, w1 );
}

/*
================
idAITacticalNgram::AssignInterceptPortals
================
*/
int idAITacticalNgram::AssignInterceptPortals( int targetEntNum, const idAAS* aas, const idVec3& seekerPos, aiNgramIntercept_t* out, int maxOut, int currentTic ) const
{
	if( out == NULL || maxOut <= 0 )
	{
		return 0;
	}
	if( trackedAas != NULL && aas != NULL && aas != trackedAas )
	{
		return 0;
	}

	const aiNgramTarget_t* target = FindTarget( targetEntNum );
	if( target == NULL || target->currentRegion == 0u )
	{
		return 0;
	}

	aiNgramPrediction_t preds[16];
	const int numPreds = PredictNextClusters( target->entityNumber, preds, 16, currentTic );
	if( numPreds <= 0 )
	{
		return 0;
	}

	struct aiNgramInterceptCand_t
	{
		aiNgramIntercept_t	ic;
		bool				isDirectExit;
	};
	aiNgramInterceptCand_t candidates[32];
	int numCandidates = 0;

	if( aas != NULL && aas->GetNumClusters() > 2 )
	{
		const int numClusters = aas->GetNumClusters();
		const int numPortals = aas->GetNumPortals();
		const uint32 curCluster = target->currentRegion;

		auto TryAddPortal = [&]( int portalNum, uint32 destCluster, uint32 scoreQ16, bool isDirectExit ) -> bool
		{
			if( numCandidates >= 32 || portalNum <= 0 || portalNum >= numPortals )
			{
				return false;
			}
			const int portalArea = aas->GetPortalAreaNum( portalNum );
			if( portalArea <= 0 )
			{
				return false;
			}
			for( int k = 0; k < numCandidates; k++ )
			{
				if( candidates[k].ic.portalNum == portalNum )
				{
					return false;
				}
			}
			aiNgramInterceptCand_t& cand = candidates[numCandidates++];
			cand.ic.portalNum = portalNum;
			cand.ic.clusterId = destCluster;
			cand.ic.position = aas->AreaCenter( portalArea );
			cand.ic.scoreQ16 = scoreQ16;
			cand.isDirectExit = isDirectExit;
			return true;
		};

		bool matchedPred[16] = {};
		const int cNumPortals = ( curCluster > 0u && ( int )curCluster < numClusters )
			? aas->GetClusterNumPortals( ( int )curCluster ) : 0;

		for( int idx = 0; idx < cNumPortals && numCandidates < 32; idx++ )
		{
			const int p = aas->GetClusterPortalNum( ( int )curCluster, idx );
			int c0 = 0, c1 = 0;
			aas->GetPortalClusters( p, c0, c1 );
			const uint32 otherC = ( ( uint32 )c0 == curCluster ) ? ( uint32 )c1
								: ( ( ( uint32 )c1 == curCluster ) ? ( uint32 )c0 : 0u );
			if( otherC == 0u || otherC == curCluster || ( int )otherC >= numClusters )
			{
				continue;
			}
			for( int j = 0; j < numPreds && numCandidates < 32; j++ )
			{
				if( preds[j].regionId == otherC )
				{
					if( TryAddPortal( p, otherC, preds[j].probQ16, preds[j].exitPortal == p ) )
					{
						matchedPred[j] = true;
					}
					break;
				}
			}
		}

		for( int j = 0; j < numPreds && numCandidates < 32; j++ )
		{
			if( !matchedPred[j] && preds[j].exitPortal > 0 && preds[j].regionId != curCluster )
			{
				TryAddPortal( preds[j].exitPortal, preds[j].regionId, preds[j].probQ16, true );
			}
		}
	}
	else
	{
		// Open-terrain virtual cell fallback (<= 2 clusters or aas == NULL)
		for( int j = 0; j < numPreds && numCandidates < 32; j++ )
		{
			aiNgramInterceptCand_t& cand = candidates[numCandidates++];
			cand.ic.portalNum = 0;
			cand.ic.clusterId = preds[j].regionId;
			cand.ic.position = VirtualCellCenter( preds[j].regionId, seekerPos.z );
			cand.ic.scoreQ16 = preds[j].probQ16;
			cand.isDirectExit = false;
		}
	}

	std::sort( candidates, candidates + numCandidates, []( const aiNgramInterceptCand_t& a, const aiNgramInterceptCand_t& b )
	{
		if( a.ic.scoreQ16 != b.ic.scoreQ16 )
		{
			return a.ic.scoreQ16 > b.ic.scoreQ16;
		}
		if( a.isDirectExit != b.isDirectExit )
		{
			return a.isDirectExit;
		}
		if( a.ic.portalNum != b.ic.portalNum )
		{
			return a.ic.portalNum < b.ic.portalNum;
		}
		return a.ic.clusterId < b.ic.clusterId;
	} );

	const int count = Min( numCandidates, maxOut );
	for( int i = 0; i < count; i++ )
	{
		out[i] = candidates[i].ic;
	}
	return count;
}

/*
================
idAITacticalNgram::PredictExitFromSound
================
*/
int idAITacticalNgram::PredictExitFromSound( const idAAS* aas, const idVec3& soundOrigin, int soundEntNum, aiNgramPrediction_t* out, int maxOut, int currentTic ) const
{
	if( out == NULL || maxOut <= 0 )
	{
		return 0;
	}
	if( trackedAas != NULL && aas != NULL && aas != trackedAas )
	{
		return 0;
	}

	int portal = 0;
	uint32 soundRegion = ResolveRegionId( aas, soundOrigin, portal );
	const aiNgramTarget_t* target = ( soundEntNum >= 0 ) ? FindTarget( soundEntNum ) : NULL;

	if( soundRegion == 0u && portal > 0 && aas != NULL && aas->GetNumPortals() > portal )
	{
		int c0 = 0, c1 = 0;
		aas->GetPortalClusters( portal, c0, c1 );
		if( target != NULL && target->currentRegion != 0u )
		{
			if( ( uint32 )c0 == target->currentRegion && c1 > 0 )
			{
				soundRegion = ( uint32 )c1;
			}
			else if( ( uint32 )c1 == target->currentRegion && c0 > 0 )
			{
				soundRegion = ( uint32 )c0;
			}
		}
		if( soundRegion == 0u )
		{
			soundRegion = ( c0 > 0 ) ? ( uint32 )c0 : ( ( c1 > 0 ) ? ( uint32 )c1 : 0u );
		}
	}

	if( soundRegion == 0u )
	{
		return 0;
	}

	uint32 r2 = 0u;
	uint32 r1 = ClampRegionId( soundRegion );
	if( target != NULL )
	{
		if( target->currentRegion == r1 )
		{
			GetTargetContext( target, r2, r1 );
		}
		else if( target->currentRegion != 0u )
		{
			r2 = ClampRegionId( target->currentRegion );
		}
	}

	return PredictFromContext( r2, r1, out, maxOut, currentTic );
}

/*
================
idAITacticalNgram::GetPrimaryTargetEntityNum
================
*/
int idAITacticalNgram::GetPrimaryTargetEntityNum() const
{
	const aiNgramTarget_t* target = FindTarget( -1 );
	return ( target != NULL ) ? target->entityNumber : -1;
}

/*
================
idAITacticalNgram::GetTargetCurrentRegion
================
*/
uint32 idAITacticalNgram::GetTargetCurrentRegion( int targetEntNum ) const
{
	const aiNgramTarget_t* target = FindTarget( targetEntNum );
	return ( target != NULL ) ? target->currentRegion : 0u;
}

#if !defined( ID_RETAIL )
/*
================
idAITacticalNgram::DebugGetEntryWeightQ16
================
*/
uint32 idAITacticalNgram::DebugGetEntryWeightQ16( uint64 key ) const
{
	const aiNgramEntry_t* e = FindEntry( key );
	return ( e != NULL ) ? e->weightQ16 : 0u;
}

/*
================
idAITacticalNgram::VerifyIntegrity
================
*/
void idAITacticalNgram::VerifyIntegrity() const
{
	int numOrder1 = 0;

	for( int i = 0; i < MAX_ENTRIES; i++ )
	{
		const aiNgramEntry_t& e = entries[i];
		if( e.key == 0u )
		{
			if( e.weightQ16 != 0u || e.obsCount != 0u )
			{
				common->Error( "ai_tacticalNgramVerify: non-zero fields in empty slot %d", i );
			}
			continue;
		}

		const uint32 order = ( uint32 )( e.key >> 60 );
		const uint32 r2 = ( uint32 )( ( e.key >> 40 ) & REGION_MASK );
		const uint32 r1 = ( uint32 )( ( e.key >> 20 ) & REGION_MASK );
		const uint32 rNext = ( uint32 )( e.key & REGION_MASK );

		if( order < 1u || order > 3u || rNext == 0u || e.obsCount == 0u )
		{
			common->Error( "ai_tacticalNgramVerify: invalid entry %d (order=%u, rNext=%u, obs=%u)", i, order, rNext, ( uint32 )e.obsCount );
		}
		if( order == 1u && ( r2 != 0u || r1 != 0u ) )
		{
			common->Error( "ai_tacticalNgramVerify: order-1 entry %d has non-zero context", i );
		}
		if( order == 2u && ( r2 != 0u || r1 == 0u ) )
		{
			common->Error( "ai_tacticalNgramVerify: order-2 entry %d has malformed context", i );
		}
		if( order == 3u && ( r2 == 0u || r1 == 0u ) )
		{
			common->Error( "ai_tacticalNgramVerify: order-3 entry %d has zero context", i );
		}
		if( order == 1u )
		{
			numOrder1++;
		}
	}

	idList<aiNgramPrediction_t, TAG_AI> preds;
	if( numOrder1 > 0 )
	{
		preds.SetNum( MAX_ENTRIES );
	}

	for( int t = 0; t < MAX_TARGETS; t++ )
	{
		const aiNgramTarget_t& tgt = targets[t];
		if( tgt.ringHead < 0 || tgt.ringHead >= RING_SIZE || tgt.ringCount < 0 || tgt.ringCount > RING_SIZE )
		{
			common->Error( "ai_tacticalNgramVerify: target %d ring bounds corrupted (head=%d, count=%d)", t, tgt.ringHead, tgt.ringCount );
		}
		if( tgt.entityNumber < 0 || tgt.currentRegion == 0u || numOrder1 <= 0 )
		{
			continue;
		}

		const int numPreds = PredictNextClusters( tgt.entityNumber, preds.Ptr(), MAX_ENTRIES, tgt.lastSeenTic );
		uint64 sumQ16 = 0u;
		for( int p = 0; p < numPreds; p++ )
		{
			sumQ16 += preds[p].probQ16;
			if( p > 0 )
			{
				const aiNgramPrediction_t& prev = preds[p - 1];
				const aiNgramPrediction_t& cur = preds[p];
				if( prev.probQ16 < cur.probQ16 || ( prev.probQ16 == cur.probQ16 && prev.regionId >= cur.regionId ) )
				{
					common->Error( "ai_tacticalNgramVerify: unsorted predictions for target %d at idx %d", tgt.entityNumber, p );
				}
			}
		}

		uint32 selfProbQ16 = 0u;
		uint32 r2 = 0u, r1 = 0u;
		GetTargetContext( &tgt, r2, r1 );
		if( r1 != 0u )
		{
			const uint32 uEvalTic = ( tgt.lastSeenTic >= 0 ) ? ( uint32 )tgt.lastSeenTic : 0u;
			const uint32 hlTics = HalfLifeTics();
			aiNgramContextCache_t selfStats;
			ComputeContextStats( r2, r1, tgt.lastSeenTic, hlTics, selfStats );
			const aiNgramEntry_t* e3 = ( r2 != 0u ) ? FindEntry( MakeKey( 3u, r2, r1, r1 ) ) : NULL;
			const aiNgramEntry_t* e2 = FindEntry( MakeKey( 2u, 0u, r1, r1 ) );
			const aiNgramEntry_t* e1 = FindEntry( MakeKey( 1u, 0u, 0u, r1 ) );
			const uint32 w3 = ( e3 != NULL ) ? DecayWeightQ16( e3->weightQ16, ( uEvalTic >= e3->lastUpdateTic ) ? ( uEvalTic - e3->lastUpdateTic ) : 0u, hlTics ) : 0u;
			const uint32 w2 = ( e2 != NULL ) ? DecayWeightQ16( e2->weightQ16, ( uEvalTic >= e2->lastUpdateTic ) ? ( uEvalTic - e2->lastUpdateTic ) : 0u, hlTics ) : 0u;
			const uint32 w1 = ( e1 != NULL ) ? DecayWeightQ16( e1->weightQ16, ( uEvalTic >= e1->lastUpdateTic ) ? ( uEvalTic - e1->lastUpdateTic ) : 0u, hlTics ) : 0u;
			selfProbQ16 = ComputeBackoffProbQ16( selfStats, w3, w2, w1 );
		}

		if( numPreds > 0 || selfProbQ16 > 0u )
		{
			const uint64 upperTol = ( uint64 )Max( 64, numPreds * 4 );
			const uint64 lowerTol = ( uint64 )Max( 64, MAX_ENTRIES * 4 );
			if( sumQ16 + ( uint64 )selfProbQ16 + lowerTol < ( uint64 )ONE_Q16 || sumQ16 > ( uint64 )ONE_Q16 + upperTol )
			{
				common->Error( "ai_tacticalNgramVerify: prediction sum %llu (self=%u) outside bounds for target %d",
							   ( unsigned long long )sumQ16, selfProbQ16, tgt.entityNumber );
			}
		}
	}
}
#endif
