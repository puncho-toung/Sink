/*
===========================================================================

SinkX Deterministic Physics Engine
Islands: cohort build (Union-Find, prefix sum, scatter, fuse/split),
solve-mode hysteresis, sleep/wake closure, persistence, and invariants.

===========================================================================
*/

#include "SinkX_island_local.h"

#include <string.h>

using namespace sxIslandInternal;

namespace
{
static constexpr uint32 SX_ISLAND_STREAM_MAGIC = 0x31495853U; // 'SXI1' LE
static constexpr uint32 SX_ISLAND_STREAM_VERSION = 1U;

inline int ComparePairKeys( const sxIslandPairKey_t& lhs, const sxIslandPairKey_t& rhs )
{
	const int cmpA = SX_CompareHandles( lhs.bodyA, rhs.bodyA );
	if( cmpA != 0 )
	{
		return cmpA;
	}
	const int cmpB = SX_CompareHandles( lhs.bodyB, rhs.bodyB );
	if( cmpB != 0 )
	{
		return cmpB;
	}
	if( lhs.pieceA != rhs.pieceA )
	{
		return ( lhs.pieceA < rhs.pieceA ) ? -1 : 1;
	}
	if( lhs.pieceB != rhs.pieceB )
	{
		return ( lhs.pieceB < rhs.pieceB ) ? -1 : 1;
	}
	return 0;
}

inline bool ReadU8( sxReader_t& r, uint8& out )
{
	return SX_ReadBytes( r, &out, 1ULL ) == SX_OK;
}

inline bool ReadU16( sxReader_t& r, uint16& out )
{
	byte buf[2] = {};
	if( SX_ReadBytes( r, buf, sizeof( buf ) ) != SX_OK )
	{
		return false;
	}
	out = (uint16)( (uint16)buf[0] | ( (uint16)buf[1] << 8 ) );
	return true;
}

inline bool ReadU32( sxReader_t& r, uint32& out )
{
	byte buf[4] = {};
	if( SX_ReadBytes( r, buf, sizeof( buf ) ) != SX_OK )
	{
		return false;
	}
	out = ( (uint32)buf[0] ) |
		  ( (uint32)buf[1] << 8 ) |
		  ( (uint32)buf[2] << 16 ) |
		  ( (uint32)buf[3] << 24 );
	return true;
}
} // namespace

// ============================================================================
// Cohort Build: Union-Find, Prefix Sum, Forward Scatter, Fuse & Split (M1-C §4)
// ============================================================================

sxStatus_t sxIslandSystem_t::BuildCohort(
	const sxIslandInput_t& input,
	sxIslandBodyAccess_t& bodies,
	const sxIslandPairLookup_t* const pairLookup,
	const sxIslandBuildMode_t mode,
	const sxOrderedSet_t* const movingPrescribed,
	const bool passiveSleepFuse,
	const bool preserveUnchangedDwell,
	sxArena_t* const scratchArena )
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( bodies.flags == NULL ) || ( bodies.island == NULL ) || ( bodies.capacity < capacity ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( input.bodies.count > 0U ) && ( input.bodies.data == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( input.links.count > 0U ) && ( input.links.data == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( input.bodies.count > capacity ) || ( input.links.count > pairCap ) )
	{
		return SX_CAPACITY;
	}

	if( input.bodies.count == 0U )
	{
		if( input.links.count > 0U )
		{
			return SX_INVALID_ARGUMENT;
		}
		return SX_OK;
	}

	auto cleanupBatch = [&]()
	{
		affectedOldRoots.ResetTouchedOnly();
		cohortBodies.ResetTouchedOnly();
		keepOldSleepSlots.ResetTouchedOnly();
		movingWakeRoots.ResetTouchedOnly();
	};
	cleanupBatch();

	// 1. Validate ordered rigid body view and collect affected old roots.
	uint32 prevSlot = 0U;
	for( uint32 i = 0U; i < input.bodies.count; ++i )
	{
		const sxBodyHandle_t h = input.bodies.data[i];
		if( !ValidateLiveBodyHandle( bodies, h ) )
		{
			cleanupBatch();
			return SX_STALE;
		}
		const uint32 slot = SX_HandleIndex( h );
		if( ( slot >= capacity ) || ( ( i > 0U ) && ( slot <= prevSlot ) ) )
		{
			cleanupBatch();
			return SX_INVALID_ARGUMENT;
		}
		prevSlot = slot;

		if( ( bodies.flags[slot] & SX_BODY_MOTION_MASK ) != SX_MOTION_RIGID )
		{
			cleanupBatch();
			return SX_INVALID_ARGUMENT;
		}

		cohortBodies.Set( slot );
		const sxBodyHandle_t oldMin = bodies.island[slot];
		if( SX_HandleValid( oldMin ) )
		{
			const uint32 oldRoot = SX_HandleIndex( oldMin );
			if( ( oldRoot >= capacity ) || ( islands[oldRoot].minBody != oldMin ) )
			{
				cleanupBatch();
				return SX_STALE;
			}
			affectedOldRoots.Set( oldRoot );
		}
	}

	// 2. Validate closure over all affected old islands (every existing member must be present).
	for( uint32 oldRoot = affectedOldRoots.FindFirst(); oldRoot != SX_ABSENT_INDEX; oldRoot = affectedOldRoots.FindNext( oldRoot ) )
	{
		const sxIsland_t& oldIsl = islands[oldRoot];
		for( uint32 j = 0U; j < oldIsl.bodies.count; ++j )
		{
			const sxBodyHandle_t m = { bodyPool.data[oldIsl.bodies.first + j] };
			const uint32 mSlot = SX_HandleIndex( m );
			if( !cohortBodies.Contains( mSlot ) )
			{
				cleanupBatch();
				return SX_INVALID_ARGUMENT;
			}
		}
	}

	// 3. Validate link view: distinct live endpoints in body order, logical key order, closure.
	sxIslandPairKey_t prevKey;
	memset( &prevKey, 0, sizeof( prevKey ) );
	bool hasPrevKey = false;
	uint32 prevLinkSlotA = 0U;
	uint32 prevLinkSlotB = 0U;
	uint32 prevLinkPair = SX_ABSENT_INDEX;

	for( uint32 k = 0U; k < input.links.count; ++k )
	{
		const sxLink_t& lnk = input.links.data[k];
		if( ( lnk.hasContact > 1U ) || ( lnk.pair >= pairCap ) )
		{
			cleanupBatch();
			return SX_INVALID_ARGUMENT;
		}
		if( !ValidateLiveBodyHandle( bodies, lnk.a ) || !ValidateLiveBodyHandle( bodies, lnk.b ) )
		{
			cleanupBatch();
			return SX_STALE;
		}

		const uint32 slotA = SX_HandleIndex( lnk.a );
		const uint32 slotB = SX_HandleIndex( lnk.b );
		if( ( slotA >= capacity ) || ( slotB >= capacity ) || ( slotA >= slotB ) )
		{
			cleanupBatch();
			return SX_INVALID_ARGUMENT;
		}

		const bool rigidA = ( ( bodies.flags[slotA] & SX_BODY_MOTION_MASK ) == SX_MOTION_RIGID );
		const bool rigidB = ( ( bodies.flags[slotB] & SX_BODY_MOTION_MASK ) == SX_MOTION_RIGID );
		if( !rigidA && !rigidB )
		{
			cleanupBatch();
			return SX_INVALID_ARGUMENT;
		}
		if( ( rigidA && !cohortBodies.Contains( slotA ) ) ||
			( rigidB && !cohortBodies.Contains( slotB ) ) )
		{
			cleanupBatch();
			return SX_INVALID_ARGUMENT;
		}

		if( pairLookup != NULL )
		{
			sxIslandPairKey_t key;
			if( !LookupPairKey( pairLookup, lnk.pair, key ) )
			{
				cleanupBatch();
				return SX_INVALID_ARGUMENT;
			}
			if( ( key.bodyA != lnk.a ) || ( key.bodyB != lnk.b ) )
			{
				cleanupBatch();
				return SX_INVALID_ARGUMENT;
			}
			if( hasPrevKey && ( ComparePairKeys( key, prevKey ) <= 0 ) )
			{
				cleanupBatch();
				return SX_INVALID_ARGUMENT;
			}
			prevKey = key;
			hasPrevKey = true;
		}
		else
		{
			if( hasPrevKey )
			{
				if( ( slotA < prevLinkSlotA ) ||
					( ( slotA == prevLinkSlotA ) && ( slotB < prevLinkSlotB ) ) )
				{
					cleanupBatch();
					return SX_INVALID_ARGUMENT;
				}
				if( ( slotA == prevLinkSlotA ) && ( slotB == prevLinkSlotB ) && ( lnk.pair == prevLinkPair ) )
				{
					cleanupBatch();
					return SX_INVALID_ARGUMENT;
				}
			}
			prevLinkSlotA = slotA;
			prevLinkSlotB = slotB;
			prevLinkPair = lnk.pair;
			hasPrevKey = true;
		}

		if( ( lnk.hasContact == 1U ) && ( movingPrescribed != NULL ) )
		{
			if( !rigidA && movingPrescribed->Contains( slotA ) )
			{
				movingWakeRoots.Set( slotB );
			}
			else if( !rigidB && movingPrescribed->Contains( slotB ) )
			{
				movingWakeRoots.Set( slotA );
			}
		}
	}

	// 4. Select staging buffers (either optional bounded scratchArena or persistent workspace).
	sxBodyHandle_t* workStageBodies = stageBodies;
	uint32* workStagePairs = stagePairs;
	sxIsland_t* workStagedIslands = stagedIslands;
	if( scratchArena != NULL )
	{
		const uint32 bBytes = input.bodies.count * (uint32)sizeof( sxBodyHandle_t );
		const uint32 pBytes = ( input.links.count > 0U ) ? ( input.links.count * (uint32)sizeof( uint32 ) ) : (uint32)sizeof( uint32 );
		const uint32 iBytes = input.bodies.count * (uint32)sizeof( sxIsland_t );

		workStageBodies = static_cast<sxBodyHandle_t*>( SX_ArenaAlloc( *scratchArena, bBytes, 8U ) );
		workStagePairs = static_cast<uint32*>( SX_ArenaAlloc( *scratchArena, pBytes, 8U ) );
		workStagedIslands = static_cast<sxIsland_t*>( SX_ArenaAlloc( *scratchArena, iBytes, 8U ) );
		if( ( workStageBodies == NULL ) || ( workStagePairs == NULL ) || ( workStagedIslands == NULL ) )
		{
			cleanupBatch();
			return SX_CAPACITY;
		}
	}

	SatInc( counters.buildsExecuted );
	if( mode == SX_ISLAND_BUILD_EXACT )
	{
		SatInc( counters.splitsExecuted );
	}

	// 5. Initialize union-find parents for cohort rigid bodies only.
	for( uint32 i = 0U; i < input.bodies.count; ++i )
	{
		const uint32 slot = SX_HandleIndex( input.bodies.data[i] );
		ufParent[slot] = slot;
	}

	if( mode == SX_ISLAND_BUILD_FUSE )
	{
		// Pre-seed each surviving old group as a star at its least survivor.
		for( uint32 oldRoot = affectedOldRoots.FindFirst(); oldRoot != SX_ABSENT_INDEX; oldRoot = affectedOldRoots.FindNext( oldRoot ) )
		{
			const sxIsland_t& oldIsl = islands[oldRoot];
			if( oldIsl.bodies.count == 0U )
			{
				continue;
			}
			const uint32 starRoot = SX_HandleIndex( sxBodyHandle_t{ bodyPool.data[oldIsl.bodies.first] } );
			for( uint32 j = 0U; j < oldIsl.bodies.count; ++j )
			{
				const uint32 mSlot = SX_HandleIndex( sxBodyHandle_t{ bodyPool.data[oldIsl.bodies.first + j] } );
				ufParent[mSlot] = starRoot;
			}
		}
	}

	// 6. Union admitted rigid-rigid links with donor path halving; smaller root wins.
	for( uint32 k = 0U; k < input.links.count; ++k )
	{
		SatInc( counters.pairsVisited );
		const sxLink_t& lnk = input.links.data[k];
		if( lnk.hasContact == 0U )
		{
			continue;
		}
		const uint32 slotA = SX_HandleIndex( lnk.a );
		const uint32 slotB = SX_HandleIndex( lnk.b );
		const bool rigidA = ( ( bodies.flags[slotA] & SX_BODY_MOTION_MASK ) == SX_MOTION_RIGID );
		const bool rigidB = ( ( bodies.flags[slotB] & SX_BODY_MOTION_MASK ) == SX_MOTION_RIGID );
		if( !rigidA || !rigidB )
		{
			continue;
		}

		uint32 ra = slotA;
		while( ufParent[ra] != ra )
		{
			ufParent[ra] = ufParent[ufParent[ra]];
			ra = ufParent[ra];
			SatInc( counters.unionFinds );
		}
		uint32 rb = slotB;
		while( ufParent[rb] != rb )
		{
			ufParent[rb] = ufParent[ufParent[rb]];
			rb = ufParent[rb];
			SatInc( counters.unionFinds );
		}
		if( ra < rb )
		{
			ufParent[rb] = ra;
		}
		else if( rb < ra )
		{
			ufParent[ra] = rb;
		}
	}

	// 7. Number roots in ascending encounter order (input.bodies is strictly ascending).
	uint32 numOutIslands = 0U;
	for( uint32 i = 0U; i < input.bodies.count; ++i )
	{
		SatInc( counters.bodiesVisited );
		const sxBodyHandle_t h = input.bodies.data[i];
		const uint32 slot = SX_HandleIndex( h );
		uint32 root = slot;
		while( ufParent[root] != root )
		{
			root = ufParent[root];
			SatInc( counters.unionFinds );
		}
		if( root == slot )
		{
			bodyOrdinal[slot] = numOutIslands;
			outRootSlot[numOutIslands] = slot;
			outRootHandle[numOutIslands] = h;
			++numOutIslands;
		}
		else
		{
			bodyOrdinal[slot] = bodyOrdinal[root];
		}
	}

	// 8. Histogram & exclusive prefix sums for bodies and admitted pairs.
	for( uint32 o = 0U; o <= numOutIslands; ++o )
	{
		bodyStart[o] = 0U;
		pairStart[o] = 0U;
	}
	for( uint32 i = 0U; i < input.bodies.count; ++i )
	{
		const uint32 slot = SX_HandleIndex( input.bodies.data[i] );
		++bodyStart[bodyOrdinal[slot] + 1U];
	}
	for( uint32 k = 0U; k < input.links.count; ++k )
	{
		const sxLink_t& lnk = input.links.data[k];
		if( lnk.hasContact == 0U )
		{
			continue;
		}
		const uint32 slotA = SX_HandleIndex( lnk.a );
		const uint32 slotB = SX_HandleIndex( lnk.b );
		const bool rigidA = ( ( bodies.flags[slotA] & SX_BODY_MOTION_MASK ) == SX_MOTION_RIGID );
		const uint32 rigidSlot = rigidA ? slotA : slotB;
		++pairStart[bodyOrdinal[rigidSlot] + 1U];
	}
	for( uint32 o = 0U; o < numOutIslands; ++o )
	{
		bodyStart[o + 1U] += bodyStart[o];
		pairStart[o + 1U] += pairStart[o];
	}

	// 9. Forward scatter bodies in body order, then admitted pairs in logical pair order.
	for( uint32 o = 0U; o < numOutIslands; ++o )
	{
		scatterCursor[o] = bodyStart[o];
	}
	for( uint32 i = 0U; i < input.bodies.count; ++i )
	{
		const sxBodyHandle_t h = input.bodies.data[i];
		const uint32 slot = SX_HandleIndex( h );
		workStageBodies[scatterCursor[bodyOrdinal[slot]]++] = h;
	}
	for( uint32 o = 0U; o < numOutIslands; ++o )
	{
		scatterCursor[o] = pairStart[o];
	}
	for( uint32 k = 0U; k < input.links.count; ++k )
	{
		const sxLink_t& lnk = input.links.data[k];
		if( lnk.hasContact == 0U )
		{
			continue;
		}
		const uint32 slotA = SX_HandleIndex( lnk.a );
		const uint32 slotB = SX_HandleIndex( lnk.b );
		const bool rigidA = ( ( bodies.flags[slotA] & SX_BODY_MOTION_MASK ) == SX_MOTION_RIGID );
		const uint32 rigidSlot = rigidA ? slotA : slotB;
		workStagePairs[scatterCursor[bodyOrdinal[rigidSlot]]++] = lnk.pair;
	}

	// 10. Stage output island headers (flags, mode, split inheritance, sleep retention, dwell).
	for( uint32 o = 0U; o < numOutIslands; ++o )
	{
		const uint32 bBeg = bodyStart[o];
		const uint32 bEnd = bodyStart[o + 1U];
		const uint32 newBodyCount = bEnd - bBeg;

		uint32 inheritedLarge = 0U;
		uint32 inheritedSplit = 0U;
		bool anyAwake = false;
		bool anyAsleep = false;
		bool multipleOldRoots = false;
		uint32 singleOldRoot = SX_ABSENT_INDEX;
		uint32 lowestSleepOldRoot = SX_ABSENT_INDEX;
		sxSleepHandle_t lowestSleepHandle = SX_SleepHandleInvalid();

		for( uint32 idx = bBeg; idx < bEnd; ++idx )
		{
			const uint32 mSlot = SX_HandleIndex( workStageBodies[idx] );
			if( movingWakeRoots.Contains( mSlot ) )
			{
				anyAwake = true;
			}
			const sxBodyHandle_t oldMin = bodies.island[mSlot];
			if( SX_HandleValid( oldMin ) )
			{
				const uint32 oldRoot = SX_HandleIndex( oldMin );
				const sxIsland_t& oldIsl = islands[oldRoot];
				inheritedLarge |= ( oldIsl.flags & SX_ISLAND_LARGE );
				if( mode == SX_ISLAND_BUILD_FUSE )
				{
					inheritedSplit |= ( oldIsl.flags & SX_ISLAND_SPLIT_PENDING );
				}
				if( ( oldIsl.flags & SX_ISLAND_ASLEEP ) != 0U )
				{
					anyAsleep = true;
					if( ( lowestSleepOldRoot == SX_ABSENT_INDEX ) || ( oldRoot < lowestSleepOldRoot ) )
					{
						lowestSleepOldRoot = oldRoot;
						lowestSleepHandle = oldIsl.sleepHandle;
					}
				}
				else
				{
					anyAwake = true;
				}

				if( singleOldRoot == SX_ABSENT_INDEX )
				{
					singleOldRoot = oldRoot;
				}
				else if( singleOldRoot != oldRoot )
				{
					multipleOldRoots = true;
				}
			}
			else
			{
				if( ( bodies.flags[mSlot] & SX_BODY_ASLEEP ) == 0U )
				{
					anyAwake = true;
				}
				multipleOldRoots = true;
			}
		}

		// Stay asleep only if all contributing groups were asleep and either:
		// - single unchanged sleeping island (same exact membership), OR
		// - passive initialization sleep fuse with no moving wake cause (M1-C §4.4).
		const bool unchangedSingleOld = !multipleOldRoots &&
			( singleOldRoot != SX_ABSENT_INDEX ) &&
			( singleOldRoot == outRootSlot[o] ) &&
			( islands[singleOldRoot].bodies.count == newBodyCount );

		const bool keepAsleep = anyAsleep && !anyAwake &&
			( unchangedSingleOld || passiveSleepFuse ) &&
			SX_HandleValid( lowestSleepHandle ) &&
			( lowestSleepOldRoot != SX_ABSENT_INDEX ) &&
			!keepOldSleepSlots.Contains( lowestSleepOldRoot );

		sxIsland_t& outIsl = workStagedIslands[o];
		memset( &outIsl, 0, sizeof( outIsl ) );
		outIsl.flags = inheritedLarge | inheritedSplit | ( keepAsleep ? SX_ISLAND_ASLEEP : 0U );
		outIsl.minBody = outRootHandle[o];

		if( keepAsleep )
		{
			outIsl.sleepHandle = lowestSleepHandle;
			keepOldSleepSlots.Set( lowestSleepOldRoot );
		}
		else
		{
			outIsl.sleepHandle = SX_SleepHandleInvalid();
		}

		// Preserve dwell only when membership and sleep state are genuinely unchanged.
		bool preserveDwell = false;
		if( unchangedSingleOld )
		{
			const bool wasAsleep = ( islands[singleOldRoot].flags & SX_ISLAND_ASLEEP ) != 0U;
			if( ( wasAsleep == keepAsleep ) &&
				( ( mode == SX_ISLAND_BUILD_FUSE ) || preserveUnchangedDwell ) )
			{
				outIsl.balanceTicks = islands[singleOldRoot].balanceTicks;
				outIsl.brakeTicks = islands[singleOldRoot].brakeTicks;
				outIsl.calmTicks = islands[singleOldRoot].calmTicks;
				preserveDwell = true;
			}
		}
		// Reuse scatterCursor[o] (unused after Step 9) as Step 12 dwell-reset flag.
		scatterCursor[o] = ( !keepAsleep && !preserveDwell ) ? 1U : 0U;
	}

	// 11. COMMIT: release all old affected spans in ascending old-root order (M1-C §4).
	for( uint32 oldRoot = affectedOldRoots.FindFirst(); oldRoot != SX_ABSENT_INDEX; oldRoot = affectedOldRoots.FindNext( oldRoot ) )
	{
		sxIsland_t& oldIsl = islands[oldRoot];
		bodyPool.Free( oldIsl.bodies );
		pairPool.Free( oldIsl.pairs );
		awakeIslands.Clear( oldRoot );
		splitPending.Clear( oldRoot );

		if( SX_HandleValid( oldIsl.sleepHandle ) && !keepOldSleepSlots.Contains( oldRoot ) )
		{
			ReleaseSleepSlot( oldIsl.sleepHandle );
		}
		memset( &oldIsl, 0, sizeof( oldIsl ) );
	}

	// 12. COMMIT: allocate new spans in ascending new-root order and publish memberships.
	for( uint32 o = 0U; o < numOutIslands; ++o )
	{
		const uint32 rootSlot = outRootSlot[o];
		const uint32 bBeg = bodyStart[o];
		const uint32 bCount = bodyStart[o + 1U] - bBeg;
		const uint32 pBeg = pairStart[o];
		const uint32 pCount = pairStart[o + 1U] - pBeg;

		sxSpan_t newBodySpan = { 0U, 0U };
		sxSpan_t newPairSpan = { 0U, 0U };
		const sxStatus_t stB = bodyPool.Alloc( bCount, newBodySpan );
		const sxStatus_t stP = pairPool.Alloc( pCount, newPairSpan );
		if( ( stB != SX_OK ) || ( stP != SX_OK ) )
		{
			bodyPool.Free( newBodySpan );
			pairPool.Free( newPairSpan );
			cleanupBatch();
			return ( stB != SX_OK ) ? stB : stP;
		}

		for( uint32 j = 0U; j < bCount; ++j )
		{
			bodyPool.data[newBodySpan.first + j] = workStageBodies[bBeg + j].bits;
		}
		if( pCount > 0U )
		{
			memcpy( pairPool.data + newPairSpan.first, workStagePairs + pBeg, (size_t)pCount * sizeof( uint32 ) );
		}

		sxIsland_t& dstIsl = islands[rootSlot];
		dstIsl = workStagedIslands[o];
		dstIsl.bodies = newBodySpan;
		dstIsl.pairs = newPairSpan;

		const bool isAsleep = ( dstIsl.flags & SX_ISLAND_ASLEEP ) != 0U;
		if( isAsleep )
		{
			sleepSlots[SX_HandleIndex( dstIsl.sleepHandle )].minBody = dstIsl.minBody;
		}
		else
		{
			awakeIslands.Set( rootSlot );
		}
		if( ( dstIsl.flags & SX_ISLAND_SPLIT_PENDING ) != 0U )
		{
			splitPending.Set( rootSlot );
		}

		bool wokeMember = false;
		for( uint32 j = 0U; j < bCount; ++j )
		{
			SatInc( counters.islandMembersVisited );
			const sxBodyHandle_t mHandle = workStageBodies[bBeg + j];
			const uint32 mSlot = SX_HandleIndex( mHandle );
			bodies.island[mSlot] = dstIsl.minBody;

			if( !isAsleep )
			{
				if( ( bodies.flags[mSlot] & SX_BODY_ASLEEP ) != 0U )
				{
					bodies.flags[mSlot] &= ~SX_BODY_ASLEEP;
					bodies.flags[mSlot] |= SX_BODY_BOUNDS_DIRTY;
					boundsDirty.Set( mSlot );
					wokeMember = true;
					if( !reportedWakes.Contains( mSlot ) )
					{
						wakeSlotHandle[mSlot] = mHandle;
						pendingWakes.Set( mSlot );
					}
				}
				awakeBodies.Set( mSlot );
			}
			else
			{
				bodies.flags[mSlot] |= SX_BODY_ASLEEP;
				awakeBodies.Clear( mSlot );
			}
		}

		const bool resetDwell = ( scatterCursor[o] != 0U );
		if( wokeMember )
		{
			SatInc( counters.wakesExecuted );
		}
		if( ( wokeMember || resetDwell ) && ( bodies.resetDwellFn != NULL ) )
		{
			bodies.resetDwellFn( bodies.callbackCtx, dstIsl.minBody );
		}
	}

	cleanupBatch();
	return SX_OK;
}

sxStatus_t sxIslandSystem_t::NotifyPairLost(
	const sxBodyHandle_t oldIslandMin,
	const uint32 pairIndex,
	const bool isRigidRigidLoss )
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( !SX_HandleValid( oldIslandMin ) || ( pairIndex >= pairCap ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const uint32 rootSlot = SX_HandleIndex( oldIslandMin );
	if( ( rootSlot >= capacity ) || ( islands[rootSlot].minBody != oldIslandMin ) )
	{
		return SX_STALE;
	}

	sxIsland_t& isl = islands[rootSlot];
	const uint32 oldCount = isl.pairs.count;
	uint32 foundPos = SX_ABSENT_INDEX;
	for( uint32 i = 0U; i < oldCount; ++i )
	{
		if( pairPool.data[isl.pairs.first + i] == pairIndex )
		{
			foundPos = i;
			break;
		}
	}

	if( foundPos != SX_ABSENT_INDEX )
	{
		const uint32 newCount = oldCount - 1U;
		if( newCount == 0U )
		{
			pairPool.Free( isl.pairs );
			isl.pairs.first = 0U;
			isl.pairs.count = 0U;
		}
		else if( pairPool.ClassForCount( newCount ) == pairPool.ClassForCount( oldCount ) )
		{
			for( uint32 i = foundPos; i + 1U < oldCount; ++i )
			{
				pairPool.data[isl.pairs.first + i] = pairPool.data[isl.pairs.first + i + 1U];
			}
			isl.pairs.count = newCount;
		}
		else
		{
			uint32 w = 0U;
			for( uint32 i = 0U; i < oldCount; ++i )
			{
				if( i != foundPos )
				{
					stagePairs[w++] = pairPool.data[isl.pairs.first + i];
				}
			}
			sxSpan_t newSpan = { 0U, 0U };
			const sxStatus_t allocSt = pairPool.Alloc( newCount, newSpan );
			if( allocSt != SX_OK )
			{
				return allocSt;
			}
			pairPool.Free( isl.pairs );
			memcpy( pairPool.data + newSpan.first, stagePairs, (size_t)newCount * sizeof( uint32 ) );
			isl.pairs = newSpan;
		}
	}

	if( isRigidRigidLoss )
	{
		isl.flags |= SX_ISLAND_SPLIT_PENDING;
		splitPending.Set( rootSlot );
	}
	return SX_OK;
}

sxStatus_t sxIslandSystem_t::SplitIsland(
	const sxBodyHandle_t islandMin,
	const sxView_t<const sxLink_t>& survivingLinks,
	sxIslandBodyAccess_t& bodies,
	const sxIslandPairLookup_t* const pairLookup,
	const bool preserveUnchangedDwell,
	sxArena_t* const scratchArena )
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	const sxIsland_t* isl = FindIsland( islandMin );
	if( isl == NULL )
	{
		return SX_STALE;
	}

	sxIslandInput_t input;
	input.bodies = GetIslandBodies( *isl );
	input.links = survivingLinks;

	return BuildCohort(
		input,
		bodies,
		pairLookup,
		SX_ISLAND_BUILD_EXACT,
		NULL,
		false,
		preserveUnchangedDwell,
		scratchArena );
}

// ============================================================================
// Dispatch Hysteresis & Solver Mode Selection (M1-C §4, M1-0 §4.7)
// ============================================================================

sxStatus_t sxIslandSystem_t::SelectSolveMode(
	const sxBodyHandle_t islandMin,
	const uint32 rowCount,
	const sxSettings_t& settings,
	sxSolvePath_t& outPath )
{
	outPath = SX_PATH_EMPTY;
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( !SX_HandleValid( islandMin ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const uint32 slot = SX_HandleIndex( islandMin );
	if( ( slot >= capacity ) || ( islands[slot].minBody != islandMin ) )
	{
		return SX_STALE;
	}

	if( rowCount == 0U )
	{
		outPath = SX_PATH_EMPTY;
		return SX_OK;
	}

	sxIsland_t& isl = islands[slot];

	if( settings.solverMode == SX_SOLVER_FORCE_DIRECT )
	{
		if( rowCount > settings.denseDiagnosticCap )
		{
			return SX_CAPACITY;
		}
		isl.flags &= ~SX_ISLAND_LARGE;
		outPath = SX_PATH_FULL;
		return SX_OK;
	}

	if( settings.solverMode == SX_SOLVER_FORCE_LARGE )
	{
		isl.flags |= SX_ISLAND_LARGE;
		outPath = SX_PATH_LARGE;
		return SX_OK;
	}

	if( settings.solverMode != SX_SOLVER_AUTOMATIC )
	{
		return SX_INVALID_ARGUMENT;
	}

	const bool wasLarge = ( isl.flags & SX_ISLAND_LARGE ) != 0U;
	const uint32 hiThresh = settings.directRowLimit + settings.rowLimitMargin;
	const uint32 loThresh = ( settings.directRowLimit > settings.rowLimitMargin )
		? ( settings.directRowLimit - settings.rowLimitMargin )
		: 0U;

	bool isLarge = wasLarge;
	if( !wasLarge && ( rowCount > hiThresh ) )
	{
		isLarge = true;
	}
	else if( wasLarge && ( rowCount < loThresh ) )
	{
		isLarge = false;
	}

	if( isLarge )
	{
		isl.flags |= SX_ISLAND_LARGE;
		outPath = SX_PATH_LARGE;
	}
	else
	{
		isl.flags &= ~SX_ISLAND_LARGE;
		outPath = SX_PATH_FULL;
	}
	return SX_OK;
}

// ============================================================================
// Sleep, Wake & Multi-Round Wake Notifications (M1-C §4)
// ============================================================================

sxStatus_t sxIslandSystem_t::PutIslandToSleep(
	const sxBodyHandle_t islandMin,
	sxIslandBodyAccess_t& bodies,
	sxSleepHandle_t& outHandle )
{
	outHandle = SX_SleepHandleInvalid();
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( bodies.flags == NULL ) || ( bodies.island == NULL ) || ( bodies.capacity < capacity ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !SX_HandleValid( islandMin ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const uint32 rootSlot = SX_HandleIndex( islandMin );
	if( ( rootSlot >= capacity ) || ( islands[rootSlot].minBody != islandMin ) )
	{
		return SX_STALE;
	}

	sxIsland_t& isl = islands[rootSlot];
	if( ( isl.flags & SX_ISLAND_ASLEEP ) != 0U )
	{
		return SX_INVALID_ARGUMENT;
	}
	// M1-C §3.6: defer sleep on a split-pending island until surviving components are rebuilt.
	if( ( isl.flags & SX_ISLAND_SPLIT_PENDING ) != 0U )
	{
		return SX_BUSY;
	}

	// Preflight one free sleep slot before modifying any member (M1-C §4.2).
	const sxStatus_t slSt = AllocSleepSlot( islandMin, outHandle );
	if( slSt != SX_OK )
	{
		return slSt;
	}

	isl.sleepHandle = outHandle;
	isl.flags |= SX_ISLAND_ASLEEP;
	awakeIslands.Clear( rootSlot );

	for( uint32 i = 0U; i < isl.bodies.count; ++i )
	{
		SatInc( counters.islandMembersVisited );
		SatInc( counters.bodiesVisited );
		const sxBodyHandle_t mHandle = { bodyPool.data[isl.bodies.first + i] };
		const uint32 mSlot = SX_HandleIndex( mHandle );
		if( bodies.zeroVelocityFn != NULL )
		{
			bodies.zeroVelocityFn( bodies.callbackCtx, mHandle );
		}
		bodies.flags[mSlot] |= SX_BODY_ASLEEP;
		awakeBodies.Clear( mSlot );
		if( ( bodies.flags[mSlot] & SX_BODY_VELOCITY_DIRTY ) != 0U )
		{
			velocityDirty.Set( mSlot );
		}
		else
		{
			velocityDirty.Clear( mSlot );
		}
		if( ( bodies.flags[mSlot] & SX_BODY_BOUNDS_DIRTY ) != 0U )
		{
			boundsDirty.Set( mSlot );
		}
		else
		{
			boundsDirty.Clear( mSlot );
		}
	}

	SatInc( counters.sleepsExecuted );
	return SX_OK;
}

sxStatus_t sxIslandSystem_t::WakeIslandRoot( const uint32 rootSlot, sxIslandBodyAccess_t& bodies )
{
	sxIsland_t& isl = islands[rootSlot];
	if( ( isl.flags & SX_ISLAND_ASLEEP ) == 0U )
	{
		return SX_OK;
	}

	const sxSleepHandle_t oldSleepHandle = isl.sleepHandle;
	isl.flags &= ~SX_ISLAND_ASLEEP;
	isl.sleepHandle = SX_SleepHandleInvalid();
	isl.balanceTicks = 0U;
	isl.brakeTicks = 0U;
	isl.calmTicks = 0U;
	awakeIslands.Set( rootSlot );

	for( uint32 i = 0U; i < isl.bodies.count; ++i )
	{
		SatInc( counters.islandMembersVisited );
		SatInc( counters.bodiesVisited );
		const sxBodyHandle_t mHandle = { bodyPool.data[isl.bodies.first + i] };
		const uint32 mSlot = SX_HandleIndex( mHandle );

		bodies.flags[mSlot] &= ~SX_BODY_ASLEEP;
		bodies.flags[mSlot] |= SX_BODY_BOUNDS_DIRTY;
		awakeBodies.Set( mSlot );
		boundsDirty.Set( mSlot );

		if( !reportedWakes.Contains( mSlot ) )
		{
			wakeSlotHandle[mSlot] = mHandle;
			pendingWakes.Set( mSlot );
		}
	}

	ReleaseSleepSlot( oldSleepHandle );
	SatInc( counters.wakesExecuted );
	if( bodies.resetDwellFn != NULL )
	{
		bodies.resetDwellFn( bodies.callbackCtx, isl.minBody );
	}
	return SX_OK;
}

sxStatus_t sxIslandSystem_t::WakeIslandBySleepHandle(
	const sxSleepHandle_t handle,
	sxIslandBodyAccess_t& bodies )
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( bodies.flags == NULL ) || ( bodies.island == NULL ) || ( bodies.capacity < capacity ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	sxBodyHandle_t minBody = SX_BodyHandleInvalid();
	const sxStatus_t vSt = ValidateSleepHandle( handle, &minBody );
	if( vSt != SX_OK )
	{
		return vSt;
	}
	return WakeIslandRoot( SX_HandleIndex( minBody ), bodies );
}

sxStatus_t sxIslandSystem_t::WakeIslandByBody(
	const sxBodyHandle_t body,
	sxIslandBodyAccess_t& bodies )
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( bodies.flags == NULL ) || ( bodies.island == NULL ) || ( bodies.capacity < capacity ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !ValidateLiveBodyHandle( bodies, body ) )
	{
		return SX_STALE;
	}
	const uint32 slot = SX_HandleIndex( body );
	const sxBodyHandle_t minBody = bodies.island[slot];
	if( !SX_HandleValid( minBody ) )
	{
		return SX_OK;
	}
	const uint32 rootSlot = SX_HandleIndex( minBody );
	if( ( rootSlot >= capacity ) || ( islands[rootSlot].minBody != minBody ) )
	{
		return SX_STALE;
	}
	if( ( islands[rootSlot].flags & SX_ISLAND_ASLEEP ) == 0U )
	{
		return SX_OK;
	}
	return WakeIslandRoot( rootSlot, bodies );
}

void sxIslandSystem_t::BeginWakeClosure()
{
	if( !initialized )
	{
		return;
	}
	pendingWakes.ResetTouchedOnly();
	reportedWakes.ResetTouchedOnly();
}

void sxIslandSystem_t::DrainWakeRound( sxView_t<const sxBodyHandle_t>& outHandles )
{
	outHandles.data = NULL;
	outHandles.count = 0U;
	outHandles.reserved = 0U;
	if( !initialized || pendingWakes.IsEmpty() )
	{
		return;
	}

	uint32 outCount = 0U;
	for( uint32 s = pendingWakes.FindFirst(); s != SX_ABSENT_INDEX; s = pendingWakes.FindNext( s ) )
	{
		wakeOutBuf[outCount++] = wakeSlotHandle[s];
		reportedWakes.Set( s );
	}
	pendingWakes.ResetTouchedOnly();

	outHandles.data = wakeOutBuf;
	outHandles.count = outCount;
}

void sxIslandSystem_t::EndWakeClosure()
{
	if( !initialized )
	{
		return;
	}
	pendingWakes.ResetTouchedOnly();
	reportedWakes.ResetTouchedOnly();
}

// ============================================================================
// Canonical Save, Hash & Transactional Load (M1-C §3.7, §7 F12)
// ============================================================================

sxStatus_t sxIslandSystem_t::Save( sxStreamSink_t& sink, const sxIslandPairLookup_t* const pairLookup ) const
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}

	SX_SinkU32( sink, SX_ISLAND_STREAM_MAGIC );
	SX_SinkU32( sink, SX_ISLAND_STREAM_VERSION );
	SX_SinkU32( sink, capacity );
	SX_SinkU32( sink, pairCap );
	SX_SinkU32( sink, header.sleepHead );
	SX_SinkU32( sink, header.reserved );

	for( uint32 i = 0U; i < capacity; ++i )
	{
		const sxSleepSlot_t& s = sleepSlots[i];
		SX_SinkU32( sink, s.meta.nextFree );
		SX_SinkU16( sink, s.meta.generation );
		SX_SinkU8( sink, s.meta.state );
		SX_SinkU8( sink, s.meta.reserved );
		SX_SinkU32( sink, s.minBody.bits );
	}

	const uint32 numLiveIslands = LiveIslandCount();
	SX_SinkU32( sink, numLiveIslands );

	const uint8 hasLogicalKeys = ( pairLookup != NULL ) ? 1U : 0U;
	SX_SinkU8( sink, hasLogicalKeys );

	for( uint32 i = 0U; i < capacity; ++i )
	{
		const sxIsland_t& isl = islands[i];
		if( !SX_HandleValid( isl.minBody ) )
		{
			continue;
		}
		SX_SinkU32( sink, isl.minBody.bits );
		SX_SinkU32( sink, isl.sleepHandle.bits );
		SX_SinkU32( sink, isl.flags );
		SX_SinkU32( sink, isl.balanceTicks );
		SX_SinkU32( sink, isl.brakeTicks );
		SX_SinkU32( sink, isl.calmTicks );

		SX_SinkU32( sink, isl.bodies.count );
		for( uint32 j = 0U; j < isl.bodies.count; ++j )
		{
			SX_SinkU32( sink, bodyPool.data[isl.bodies.first + j] );
		}

		SX_SinkU32( sink, isl.pairs.count );
		for( uint32 j = 0U; j < isl.pairs.count; ++j )
		{
			const uint32 pIdx = pairPool.data[isl.pairs.first + j];
			if( hasLogicalKeys != 0U )
			{
				sxIslandPairKey_t key;
				if( !LookupPairKey( pairLookup, pIdx, key ) )
				{
					sink.status = SX_CORRUPT;
					return SX_CORRUPT;
				}
				SX_SinkU32( sink, key.bodyA.bits );
				SX_SinkU32( sink, key.bodyB.bits );
				SX_SinkU16( sink, key.pieceA );
				SX_SinkU16( sink, key.pieceB );
			}
			else
			{
				SX_SinkU32( sink, pIdx );
			}
		}
	}

	// Dirty work sets (prescribed bodies may also be dirty).
	SX_SinkU32( sink, velocityDirty.Count() );
	for( uint32 s = velocityDirty.FindFirst(); s != SX_ABSENT_INDEX; s = velocityDirty.FindNext( s ) )
	{
		SX_SinkU32( sink, s );
	}
	SX_SinkU32( sink, boundsDirty.Count() );
	for( uint32 s = boundsDirty.FindFirst(); s != SX_ABSENT_INDEX; s = boundsDirty.FindNext( s ) )
	{
		SX_SinkU32( sink, s );
	}

	return sink.status;
}

sxStatus_t sxIslandSystem_t::Load(
	sxReader_t& reader,
	sxIslandBodyAccess_t& bodies,
	const sxIslandPairResolveFn_t resolvePairFn,
	void* const resolveCtx )
{
	if( ( bodies.flags == NULL ) || ( bodies.island == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	uint32 magic = 0U;
	uint32 version = 0U;
	uint32 savedCap = 0U;
	uint32 savedPairCap = 0U;
	uint32 savedSleepHead = 0U;
	uint32 savedReserved = 0U;

	if( !ReadU32( reader, magic ) || !ReadU32( reader, version ) ||
		!ReadU32( reader, savedCap ) || !ReadU32( reader, savedPairCap ) ||
		!ReadU32( reader, savedSleepHead ) || !ReadU32( reader, savedReserved ) )
	{
		return SX_CORRUPT;
	}
	if( ( magic != SX_ISLAND_STREAM_MAGIC ) || ( savedReserved != 0U ) )
	{
		return SX_CORRUPT;
	}
	if( version != SX_ISLAND_STREAM_VERSION )
	{
		return SX_UNSUPPORTED;
	}
	if( ( savedCap == 0U ) || ( savedCap > ( 1U << SX_HANDLE_INDEX_BITS ) ) ||
		( savedPairCap == 0U ) || ( bodies.capacity != savedCap ) ||
		( initialized && ( ( savedCap != capacity ) || ( savedPairCap != pairCap ) ) ) )
	{
		return SX_CORRUPT;
	}

	// Stage into an isolated candidate system so any failure leaves *this and bodies untouched.
	sxIslandSystem_t cand;
	const sxStatus_t initSt = cand.Init( savedCap, savedPairCap );
	if( initSt != SX_OK )
	{
		return initSt;
	}

	cand.header.sleepHead = savedSleepHead;
	cand.header.reserved = 0U;

	uint32 freeSlotCount = 0U;
	uint32 liveSleepCount = 0U;
	for( uint32 i = 0U; i < savedCap; ++i )
	{
		sxSleepSlot_t& s = cand.sleepSlots[i];
		if( !ReadU32( reader, s.meta.nextFree ) ||
			!ReadU16( reader, s.meta.generation ) ||
			!ReadU8( reader, s.meta.state ) ||
			!ReadU8( reader, s.meta.reserved ) ||
			!ReadU32( reader, s.minBody.bits ) )
		{
			return SX_CORRUPT;
		}
		if( ( s.meta.reserved != 0U ) ||
			( s.meta.generation == 0U ) ||
			( s.meta.generation > SX_HANDLE_GEN_MAX ) )
		{
			return SX_CORRUPT;
		}
		if( s.meta.state == SX_SLOT_FREE )
		{
			if( SX_HandleValid( s.minBody ) )
			{
				return SX_CORRUPT;
			}
			++freeSlotCount;
		}
		else if( s.meta.state == SX_SLOT_LIVE )
		{
			if( ( s.meta.nextFree != SX_ABSENT_INDEX ) || !SX_HandleValid( s.minBody ) )
			{
				return SX_CORRUPT;
			}
			++liveSleepCount;
		}
		else if( s.meta.state == SX_SLOT_RETIRED )
		{
			if( ( s.meta.generation != SX_HANDLE_GEN_MAX ) ||
				( s.meta.nextFree != SX_ABSENT_INDEX ) ||
				SX_HandleValid( s.minBody ) )
			{
				return SX_CORRUPT;
			}
		}
		else
		{
			return SX_CORRUPT;
		}
	}

	// Verify sleep free list is strictly ascending, acyclic, and covers every FREE slot.
	uint32 freeWalkCount = 0U;
	uint32 prevFree = SX_ABSENT_INDEX;
	uint32 curFree = cand.header.sleepHead;
	while( curFree != SX_ABSENT_INDEX )
	{
		if( curFree >= savedCap )
		{
			return SX_CORRUPT;
		}
		if( ( prevFree != SX_ABSENT_INDEX ) && ( curFree <= prevFree ) )
		{
			return SX_CORRUPT;
		}
		if( cand.sleepSlots[curFree].meta.state != SX_SLOT_FREE )
		{
			return SX_CORRUPT;
		}
		++freeWalkCount;
		if( freeWalkCount > freeSlotCount )
		{
			return SX_CORRUPT;
		}
		prevFree = curFree;
		curFree = cand.sleepSlots[curFree].meta.nextFree;
	}
	if( freeWalkCount != freeSlotCount )
	{
		return SX_CORRUPT;
	}
	cand.sleepTail = prevFree;

	uint32 numLiveIslands = 0U;
	uint8 hasLogicalKeys = 0U;
	if( !ReadU32( reader, numLiveIslands ) || !ReadU8( reader, hasLogicalKeys ) )
	{
		return SX_CORRUPT;
	}
	if( ( numLiveIslands > savedCap ) || ( hasLogicalKeys > 1U ) )
	{
		return SX_CORRUPT;
	}
	if( ( hasLogicalKeys != 0U ) && ( resolvePairFn == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	uint32 totalBodiesLoaded = 0U;
	uint32 totalPairsLoaded = 0U;
	uint32 sleepingIslandsLoaded = 0U;
	uint32 prevMinSlot = 0U;

	for( uint32 i = 0U; i < numLiveIslands; ++i )
	{
		sxBodyHandle_t minBody = SX_BodyHandleInvalid();
		sxSleepHandle_t sleepH = SX_SleepHandleInvalid();
		uint32 flags = 0U;
		uint32 balanceTicks = 0U;
		uint32 brakeTicks = 0U;
		uint32 calmTicks = 0U;
		uint32 bCount = 0U;
		uint32 pCount = 0U;

		if( !ReadU32( reader, minBody.bits ) ||
			!ReadU32( reader, sleepH.bits ) ||
			!ReadU32( reader, flags ) ||
			!ReadU32( reader, balanceTicks ) ||
			!ReadU32( reader, brakeTicks ) ||
			!ReadU32( reader, calmTicks ) ||
			!ReadU32( reader, bCount ) )
		{
			return SX_CORRUPT;
		}
		if( !SX_HandleValid( minBody ) || ( ( flags & ~7U ) != 0U ) || ( bCount == 0U ) || ( bCount > savedCap ) )
		{
			return SX_CORRUPT;
		}
		const uint32 minSlot = SX_HandleIndex( minBody );
		if( ( minSlot >= savedCap ) || ( ( i > 0U ) && ( minSlot <= prevMinSlot ) ) )
		{
			return SX_CORRUPT;
		}
		prevMinSlot = minSlot;

		if( bCount > ( savedCap - totalBodiesLoaded ) )
		{
			return SX_CORRUPT;
		}
		totalBodiesLoaded += bCount;

		for( uint32 j = 0U; j < bCount; ++j )
		{
			sxBodyHandle_t m = SX_BodyHandleInvalid();
			if( !ReadU32( reader, m.bits ) )
			{
				return SX_CORRUPT;
			}
			if( !ValidateLiveBodyHandle( bodies, m ) )
			{
				return SX_CORRUPT;
			}
			const uint32 mSlot = SX_HandleIndex( m );
			if( ( mSlot >= savedCap ) || ( ( bodies.flags[mSlot] & SX_BODY_MOTION_MASK ) != SX_MOTION_RIGID ) )
			{
				return SX_CORRUPT;
			}
			if( ( j == 0U ) && ( m != minBody ) )
			{
				return SX_CORRUPT;
			}
			if( ( j > 0U ) && ( mSlot <= SX_HandleIndex( cand.stageBodies[j - 1U] ) ) )
			{
				return SX_CORRUPT;
			}
			// Reject duplicate body across islands.
			if( !cand.cohortBodies.Set( mSlot ) )
			{
				return SX_CORRUPT;
			}
			cand.stageBodies[j] = m;
		}

		if( !ReadU32( reader, pCount ) )
		{
			return SX_CORRUPT;
		}
		if( pCount > ( savedPairCap - totalPairsLoaded ) )
		{
			return SX_CORRUPT;
		}
		totalPairsLoaded += pCount;

		sxIslandPairKey_t prevKey;
		memset( &prevKey, 0, sizeof( prevKey ) );
		for( uint32 j = 0U; j < pCount; ++j )
		{
			if( hasLogicalKeys != 0U )
			{
				sxIslandPairKey_t key;
				if( !ReadU32( reader, key.bodyA.bits ) ||
					!ReadU32( reader, key.bodyB.bits ) ||
					!ReadU16( reader, key.pieceA ) ||
					!ReadU16( reader, key.pieceB ) )
				{
					return SX_CORRUPT;
				}
				if( ( j > 0U ) && ( ComparePairKeys( key, prevKey ) <= 0 ) )
				{
					return SX_CORRUPT;
				}
				prevKey = key;
				uint32 resolvedIdx = SX_ABSENT_INDEX;
				if( !resolvePairFn( resolveCtx, key, resolvedIdx ) || ( resolvedIdx >= savedPairCap ) )
				{
					return SX_CORRUPT;
				}
				cand.stagePairs[j] = resolvedIdx;
			}
			else
			{
				uint32 pIdx = SX_ABSENT_INDEX;
				if( !ReadU32( reader, pIdx ) || ( pIdx >= savedPairCap ) )
				{
					return SX_CORRUPT;
				}
				cand.stagePairs[j] = pIdx;
			}
		}

		const bool isAsleep = ( flags & SX_ISLAND_ASLEEP ) != 0U;
		if( isAsleep )
		{
			const uint32 sGen = SX_HandleGen( sleepH );
			const uint32 sIdx = SX_HandleIndex( sleepH );
			if( ( sGen == 0U ) || ( sIdx >= savedCap ) )
			{
				return SX_CORRUPT;
			}
			const sxSleepSlot_t& ss = cand.sleepSlots[sIdx];
			if( ( ss.meta.state != SX_SLOT_LIVE ) ||
				( (uint32)ss.meta.generation != sGen ) ||
				( ss.minBody != minBody ) )
			{
				return SX_CORRUPT;
			}
			++sleepingIslandsLoaded;
		}
		else
		{
			if( SX_HandleValid( sleepH ) )
			{
				return SX_CORRUPT;
			}
		}

		sxSpan_t bSpan = { 0U, 0U };
		sxSpan_t pSpan = { 0U, 0U };
		if( ( cand.bodyPool.Alloc( bCount, bSpan ) != SX_OK ) ||
			( cand.pairPool.Alloc( pCount, pSpan ) != SX_OK ) )
		{
			return SX_CORRUPT;
		}
		for( uint32 j = 0U; j < bCount; ++j )
		{
			cand.bodyPool.data[bSpan.first + j] = cand.stageBodies[j].bits;
		}
		if( pCount > 0U )
		{
			memcpy( cand.pairPool.data + pSpan.first, cand.stagePairs, (size_t)pCount * sizeof( uint32 ) );
		}

		sxIsland_t& dst = cand.islands[minSlot];
		dst.bodies = bSpan;
		dst.pairs = pSpan;
		dst.flags = flags;
		dst.balanceTicks = balanceTicks;
		dst.brakeTicks = brakeTicks;
		dst.calmTicks = calmTicks;
		dst.sleepHandle = sleepH;
		dst.minBody = minBody;

		if( !isAsleep )
		{
			cand.awakeIslands.Set( minSlot );
			for( uint32 j = 0U; j < bCount; ++j )
			{
				cand.awakeBodies.Set( SX_HandleIndex( cand.stageBodies[j] ) );
			}
		}
		if( ( flags & SX_ISLAND_SPLIT_PENDING ) != 0U )
		{
			cand.splitPending.Set( minSlot );
		}
	}

	cand.cohortBodies.ResetTouchedOnly();

	// Exact 1-to-1 bijection between sleeping islands and LIVE sleep slots.
	if( sleepingIslandsLoaded != liveSleepCount )
	{
		return SX_CORRUPT;
	}

	// Read dirty work sets.
	uint32 velDirtyCount = 0U;
	if( !ReadU32( reader, velDirtyCount ) || ( velDirtyCount > savedCap ) )
	{
		return SX_CORRUPT;
	}
	uint32 prevDirty = 0U;
	for( uint32 i = 0U; i < velDirtyCount; ++i )
	{
		uint32 s = 0U;
		if( !ReadU32( reader, s ) || ( s >= savedCap ) || ( ( i > 0U ) && ( s <= prevDirty ) ) )
		{
			return SX_CORRUPT;
		}
		prevDirty = s;
		cand.velocityDirty.Set( s );
	}

	uint32 bndDirtyCount = 0U;
	if( !ReadU32( reader, bndDirtyCount ) || ( bndDirtyCount > savedCap ) )
	{
		return SX_CORRUPT;
	}
	prevDirty = 0U;
	for( uint32 i = 0U; i < bndDirtyCount; ++i )
	{
		uint32 s = 0U;
		if( !ReadU32( reader, s ) || ( s >= savedCap ) || ( ( i > 0U ) && ( s <= prevDirty ) ) )
		{
			return SX_CORRUPT;
		}
		prevDirty = s;
		cand.boundsDirty.Set( s );
	}

	// Candidate fully validated! Commit body links/flags and swap into *this.
	for( uint32 s = 0U; s < savedCap; ++s )
	{
		bodies.island[s] = SX_BodyHandleInvalid();
		bodies.flags[s] &= ~( SX_BODY_ASLEEP | SX_BODY_VELOCITY_DIRTY | SX_BODY_BOUNDS_DIRTY );
	}
	for( uint32 i = 0U; i < savedCap; ++i )
	{
		const sxIsland_t& isl = cand.islands[i];
		if( !SX_HandleValid( isl.minBody ) )
		{
			continue;
		}
		const bool isAsleep = ( isl.flags & SX_ISLAND_ASLEEP ) != 0U;
		for( uint32 j = 0U; j < isl.bodies.count; ++j )
		{
			const uint32 mSlot = SX_HandleIndex( sxBodyHandle_t{ cand.bodyPool.data[isl.bodies.first + j] } );
			bodies.island[mSlot] = isl.minBody;
			if( isAsleep )
			{
				bodies.flags[mSlot] |= SX_BODY_ASLEEP;
			}
		}
	}
	for( uint32 s = cand.velocityDirty.FindFirst(); s != SX_ABSENT_INDEX; s = cand.velocityDirty.FindNext( s ) )
	{
		bodies.flags[s] |= SX_BODY_VELOCITY_DIRTY;
	}
	for( uint32 s = cand.boundsDirty.FindFirst(); s != SX_ABSENT_INDEX; s = cand.boundsDirty.FindNext( s ) )
	{
		bodies.flags[s] |= SX_BODY_BOUNDS_DIRTY;
	}

	SwapWith( cand );
	return SX_OK;
}

uint64 sxIslandSystem_t::ComputeStateHash( const sxIslandPairLookup_t* const pairLookup ) const
{
	sxStreamSink_t sink;
	SX_SinkInitHash( sink );
	Save( sink, pairLookup );
	return sink.hash;
}

bool sxIslandSystem_t::VerifyInvariants( const sxIslandBodyAccess_t& bodies ) const
{
	if( !initialized || ( bodies.flags == NULL ) || ( bodies.island == NULL ) || ( bodies.capacity < capacity ) )
	{
		return false;
	}

	// 1. Sleep pool partition & sorted free list.
	uint32 freeCount = 0U;
	uint32 liveSleepCount = 0U;
	for( uint32 i = 0U; i < capacity; ++i )
	{
		const sxSleepSlot_t& s = sleepSlots[i];
		if( ( s.meta.generation == 0U ) || ( s.meta.generation > SX_HANDLE_GEN_MAX ) )
		{
			return false;
		}
		if( s.meta.state == SX_SLOT_FREE )
		{
			if( SX_HandleValid( s.minBody ) )
			{
				return false;
			}
			++freeCount;
		}
		else if( s.meta.state == SX_SLOT_LIVE )
		{
			if( ( s.meta.nextFree != SX_ABSENT_INDEX ) || !SX_HandleValid( s.minBody ) )
			{
				return false;
			}
			const sxSleepHandle_t h = SX_MakeSleepHandle( i, (uint32)s.meta.generation );
			if( ValidateSleepHandle( h, NULL ) != SX_OK )
			{
				return false;
			}
			++liveSleepCount;
		}
		else if( s.meta.state == SX_SLOT_RETIRED )
		{
			if( ( s.meta.generation != SX_HANDLE_GEN_MAX ) || ( s.meta.nextFree != SX_ABSENT_INDEX ) || SX_HandleValid( s.minBody ) )
			{
				return false;
			}
		}
		else
		{
			return false;
		}
	}

	uint32 walkedFree = 0U;
	uint32 prevFree = SX_ABSENT_INDEX;
	uint32 cur = header.sleepHead;
	while( cur != SX_ABSENT_INDEX )
	{
		if( ( cur >= capacity ) || ( ( prevFree != SX_ABSENT_INDEX ) && ( cur <= prevFree ) ) )
		{
			return false;
		}
		if( sleepSlots[cur].meta.state != SX_SLOT_FREE )
		{
			return false;
		}
		++walkedFree;
		prevFree = cur;
		cur = sleepSlots[cur].meta.nextFree;
	}
	if( walkedFree != freeCount )
	{
		return false;
	}

	// 2. Island spans, sorted membership, work sets agreement, sleep bijection.
	uint32 awakeBodyCount = 0U;
	uint32 awakeIslandCount = 0U;
	uint32 splitPendingCount = 0U;
	uint32 asleepIslandCount = 0U;

	for( uint32 i = 0U; i < capacity; ++i )
	{
		const sxIsland_t& isl = islands[i];
		if( !SX_HandleValid( isl.minBody ) )
		{
			if( awakeIslands.Contains( i ) || splitPending.Contains( i ) )
			{
				return false;
			}
			continue;
		}
		if( ( SX_HandleIndex( isl.minBody ) != i ) ||
			( isl.bodies.count == 0U ) ||
			!bodyPool.ValidateSpan( isl.bodies ) ||
			!pairPool.ValidateSpan( isl.pairs ) )
		{
			return false;
		}

		const bool isAsleep = ( isl.flags & SX_ISLAND_ASLEEP ) != 0U;
		const bool isSplit = ( isl.flags & SX_ISLAND_SPLIT_PENDING ) != 0U;
		if( isAsleep )
		{
			++asleepIslandCount;
			if( ( ValidateSleepHandle( isl.sleepHandle, NULL ) != SX_OK ) || awakeIslands.Contains( i ) )
			{
				return false;
			}
		}
		else
		{
			++awakeIslandCount;
			if( SX_HandleValid( isl.sleepHandle ) || !awakeIslands.Contains( i ) )
			{
				return false;
			}
		}
		if( isSplit )
		{
			++splitPendingCount;
			if( !splitPending.Contains( i ) )
			{
				return false;
			}
		}
		else if( splitPending.Contains( i ) )
		{
			return false;
		}

		for( uint32 j = 0U; j < isl.bodies.count; ++j )
		{
			const sxBodyHandle_t m = { bodyPool.data[isl.bodies.first + j] };
			const uint32 mSlot = SX_HandleIndex( m );
			if( ( mSlot >= capacity ) || ( bodies.island[mSlot] != isl.minBody ) )
			{
				return false;
			}
			if( ( j == 0U ) && ( m != isl.minBody ) )
			{
				return false;
			}
			if( ( j > 0U ) && ( mSlot <= SX_HandleIndex( sxBodyHandle_t{ bodyPool.data[isl.bodies.first + j - 1U] } ) ) )
			{
				return false;
			}
			if( isAsleep )
			{
				if( ( ( bodies.flags[mSlot] & SX_BODY_ASLEEP ) == 0U ) || awakeBodies.Contains( mSlot ) )
				{
					return false;
				}
			}
			else
			{
				if( ( ( bodies.flags[mSlot] & SX_BODY_ASLEEP ) != 0U ) || !awakeBodies.Contains( mSlot ) )
				{
					return false;
				}
				++awakeBodyCount;
			}
		}
	}

	if( ( asleepIslandCount != liveSleepCount ) ||
		( awakeIslandCount != awakeIslands.Count() ) ||
		( awakeBodyCount != awakeBodies.Count() ) ||
		( splitPendingCount != splitPending.Count() ) )
	{
		return false;
	}

	// 3. Dirty work sets agree with body flags.
	for( uint32 s = 0U; s < capacity; ++s )
	{
		const bool flagVel = ( bodies.flags[s] & SX_BODY_VELOCITY_DIRTY ) != 0U;
		const bool flagBnd = ( bodies.flags[s] & SX_BODY_BOUNDS_DIRTY ) != 0U;
		if( ( flagVel != velocityDirty.Contains( s ) ) || ( flagBnd != boundsDirty.Contains( s ) ) )
		{
			return false;
		}
	}

	// 4. Power-of-two membership pools have exact free + used block partition per class.
	auto verifyPool = [&]( const sxSpanPool_t& pool, const bool isBodies ) -> bool
	{
		if( pool.numClasses > 32U )
		{
			return false;
		}
		uint32 usedPerClass[32] = {};
		for( uint32 i = 0U; i < capacity; ++i )
		{
			if( !SX_HandleValid( islands[i].minBody ) )
			{
				continue;
			}
			const sxSpan_t& sp = isBodies ? islands[i].bodies : islands[i].pairs;
			if( sp.count > 0U )
			{
				const uint32 cls = pool.ClassForCount( sp.count );
				if( cls >= pool.numClasses )
				{
					return false;
				}
				++usedPerClass[cls];
			}
		}
		for( uint32 cls = 0U; cls < pool.numClasses; ++cls )
		{
			const uint32 blockSize = pool.BlockSizeForClass( cls );
			const uint32 numBlocks = pool.BlockCountForClass( cls );
			const uint32 classStart = pool.classes[cls].first;
			const uint32 classEnd = classStart + numBlocks * blockSize;
			uint32 freeInClass = 0U;
			uint32 blk = pool.classes[cls].freeHead;
			while( blk != SX_ABSENT_INDEX )
			{
				if( ( blk < classStart ) || ( blk >= classEnd ) || ( ( ( blk - classStart ) % blockSize ) != 0U ) )
				{
					return false;
				}
				++freeInClass;
				if( freeInClass > numBlocks )
				{
					return false;
				}
				blk = pool.data[blk];
			}
			if( ( usedPerClass[cls] + freeInClass ) != numBlocks )
			{
				return false;
			}
		}
		return true;
	};

	if( !verifyPool( bodyPool, true ) || !verifyPool( pairPool, false ) )
	{
		return false;
	}

	return true;
}
