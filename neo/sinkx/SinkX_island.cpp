/*
===========================================================================

SinkX Deterministic Physics Engine
Islands, contiguous power-of-two membership pools, sleep-handle pool,
long-lived work sets, eager fuse, lazy split, and dispatch hysteresis (M1-C).

Copy provenance (M1-C §6):
- Pool init, Union-Find path halving, min-root numbering, histogram,
  prefix sum, and forward scatter adapted from
  plans/source-map/examples/03-rigidbody-core/rigidbody_core.cpp:812-825,
  1147-1201, 1471-1528 with AX1-13/R1 substitutions:
  (1) borrowed sxIslandInput_t views and explicit motion classes (prescribed
      bodies never union rigids),
  (2) generation 1..4095 sleep handles with sorted free insertion and
      gen-4095 permanent retirement,
  (3) velocity zeroing routed through A callback rather than direct mutation,
  (4) wake outputs sorted unique handles for E bounds refresh instead of
      calling UpdateBounds directly,
  (5) O(1) zero-visit idle path via five long-lived hierarchical work sets.

===========================================================================
*/

#include "SinkX_island_local.h"

#include <string.h>

#ifdef _MSC_VER
#include <intrin.h>
#endif

using namespace sxIslandInternal;

namespace
{
inline uint32 Clz32( const uint32 x )
{
#ifdef _MSC_VER
	unsigned long idx = 0UL;
	_BitScanReverse( &idx, x );
	return 31U - (uint32)idx;
#else
	return (uint32)__builtin_clz( x );
#endif
}

template< typename T >
inline void SwapVal( T& a, T& b )
{
	T t = a;
	a = b;
	b = t;
}

inline void SatAdd( uint64& dst, const uint64 delta )
{
	if( delta >= ( UINT64_MAX - dst ) )
	{
		dst = UINT64_MAX;
	}
	else
	{
		dst += delta;
	}
}
} // namespace

// ============================================================================
// Power-of-Two Contiguous Membership Pool (sxSpanPool_t)
// ============================================================================

uint32 SX_SpanPoolClassCount( const uint32 maxElements )
{
	if( maxElements == 0U )
	{
		return 0U;
	}
	if( maxElements == 1U )
	{
		return 1U;
	}
	return 1U + ( 32U - Clz32( maxElements - 1U ) );
}

uint64 SX_SpanPoolSlotCount( const uint32 bodyCap, const uint32 maxElements )
{
	if( ( bodyCap == 0U ) || ( maxElements == 0U ) )
	{
		return 0ULL;
	}
	const uint32 numClasses = SX_SpanPoolClassCount( maxElements );
	uint64 total = 0ULL;
	for( uint32 k = 0U; k < numClasses; ++k )
	{
		const uint64 blockSize = 1ULL << k;
		const uint64 lo = ( k == 0U ) ? 1ULL : ( ( 1ULL << ( k - 1U ) ) + 1ULL );
		const uint64 fit = (uint64)maxElements / lo;
		const uint64 numBlocks = ( fit < (uint64)bodyCap ) ? fit : (uint64)bodyCap;
		total += blockSize * numBlocks;
	}
	return total;
}

sxStatus_t sxSpanPool_t::Init( const uint32 inBodyCap, const uint32 inMaxElements )
{
	if( ( classes != NULL ) || ( data != NULL ) )
	{
		Shutdown();
	}

	classes = NULL;
	data = NULL;
	numClasses = 0U;
	bodyCap = 0U;
	maxElements = 0U;
	totalSlots = 0U;

	if( ( inBodyCap == 0U ) || ( inMaxElements == 0U ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const uint32 clsCount = SX_SpanPoolClassCount( inMaxElements );
	const uint64 slotCount64 = SX_SpanPoolSlotCount( inBodyCap, inMaxElements );
	if( ( clsCount == 0U ) || ( slotCount64 == 0ULL ) ||
		( slotCount64 > 0x7FFFFFFFULL ) ||
		( slotCount64 > ( (uint64)SIZE_MAX / sizeof( uint32 ) ) ) )
	{
		return SX_CAPACITY;
	}

	classes = static_cast<sxPoolClass_t*>( Mem_ClearedAlloc( (size_t)clsCount * sizeof( sxPoolClass_t ), TAG_PHYSICS ) );
	data = static_cast<uint32*>( Mem_ClearedAlloc( (size_t)slotCount64 * sizeof( uint32 ), TAG_PHYSICS ) );
	if( ( classes == NULL ) || ( data == NULL ) )
	{
		Shutdown();
		return SX_CAPACITY;
	}

	numClasses = clsCount;
	bodyCap = inBodyCap;
	maxElements = inMaxElements;
	totalSlots = (uint32)slotCount64;

	ResetAllFree();
	return SX_OK;
}

void sxSpanPool_t::Shutdown()
{
	if( data != NULL )
	{
		Mem_Free16( data );
		data = NULL;
	}
	if( classes != NULL )
	{
		Mem_Free16( classes );
		classes = NULL;
	}
	numClasses = 0U;
	bodyCap = 0U;
	maxElements = 0U;
	totalSlots = 0U;
}

uint32 sxSpanPool_t::ClassForCount( const uint32 count ) const
{
	if( count <= 1U )
	{
		return 0U;
	}
	return 32U - Clz32( count - 1U );
}

uint32 sxSpanPool_t::BlockCountForClass( const uint32 cls ) const
{
	if( cls >= numClasses )
	{
		return 0U;
	}
	const uint32 lo = ( cls == 0U ) ? 1U : ( ( 1U << ( cls - 1U ) ) + 1U );
	const uint32 fit = maxElements / lo;
	return ( fit < bodyCap ) ? fit : bodyCap;
}

void sxSpanPool_t::ResetAllFree()
{
	uint32 offset = 0U;
	for( uint32 k = 0U; k < numClasses; ++k )
	{
		const uint32 blockSize = 1U << k;
		const uint32 numBlocks = BlockCountForClass( k );
		classes[k].first = offset;
		classes[k].freeHead = ( numBlocks > 0U ) ? offset : SX_ABSENT_INDEX;
		for( uint32 j = 0U; j < numBlocks; ++j )
		{
			const uint32 blkOff = offset + j * blockSize;
			data[blkOff] = ( j + 1U < numBlocks ) ? ( blkOff + blockSize ) : SX_ABSENT_INDEX;
		}
		offset += numBlocks * blockSize;
	}
}

sxStatus_t sxSpanPool_t::Alloc( const uint32 count, sxSpan_t& outSpan )
{
	if( count == 0U )
	{
		outSpan.first = 0U;
		outSpan.count = 0U;
		return SX_OK;
	}
	if( count > maxElements )
	{
		return SX_CAPACITY;
	}
	const uint32 cls = ClassForCount( count );
	if( ( cls >= numClasses ) || ( classes[cls].freeHead == SX_ABSENT_INDEX ) )
	{
		return SX_CAPACITY;
	}
	const uint32 off = classes[cls].freeHead;
	classes[cls].freeHead = data[off];
	outSpan.first = off;
	outSpan.count = count;
	return SX_OK;
}

void sxSpanPool_t::Free( const sxSpan_t& span )
{
	if( span.count == 0U )
	{
		return;
	}
	const uint32 cls = ClassForCount( span.count );
	data[span.first] = classes[cls].freeHead;
	classes[cls].freeHead = span.first;
}

bool sxSpanPool_t::ValidateSpan( const sxSpan_t& span ) const
{
	if( span.count == 0U )
	{
		return span.first == 0U;
	}
	if( span.count > maxElements )
	{
		return false;
	}
	const uint32 cls = ClassForCount( span.count );
	if( cls >= numClasses )
	{
		return false;
	}
	const uint32 blockSize = BlockSizeForClass( cls );
	const uint32 numBlocks = BlockCountForClass( cls );
	const uint32 classStart = classes[cls].first;
	const uint32 classEnd = classStart + numBlocks * blockSize;
	if( ( span.first < classStart ) || ( span.first >= classEnd ) )
	{
		return false;
	}
	if( ( ( span.first - classStart ) % blockSize ) != 0U )
	{
		return false;
	}
	return true;
}

// ============================================================================
// Island System (sxIslandSystem_t)
// ============================================================================

sxIslandSystem_t::sxIslandSystem_t()
	: header{ SX_ABSENT_INDEX, 0U }
	, islands( NULL )
	, sleepSlots( NULL )
	, bodyPool{}
	, pairPool{}
	, bitmapBacking( NULL )
	, awakeBodies{}
	, awakeIslands{}
	, velocityDirty{}
	, boundsDirty{}
	, splitPending{}
	, affectedOldRoots{}
	, cohortBodies{}
	, pendingWakes{}
	, reportedWakes{}
	, keepOldSleepSlots{}
	, movingWakeRoots{}
	, ufParent( NULL )
	, bodyOrdinal( NULL )
	, bodyStart( NULL )
	, pairStart( NULL )
	, scatterCursor( NULL )
	, outRootSlot( NULL )
	, outRootHandle( NULL )
	, stageBodies( NULL )
	, stagePairs( NULL )
	, stagedIslands( NULL )
	, wakeSlotHandle( NULL )
	, wakeOutBuf( NULL )
	, capacity( 0U )
	, pairCap( 0U )
	, wordsPerSet( 0U )
	, sleepTail( SX_ABSENT_INDEX )
	, initialized( false )
	, counters{}
{
}

sxIslandSystem_t::~sxIslandSystem_t()
{
	Shutdown();
}

sxStatus_t sxIslandSystem_t::Init( const uint32 inBodyCap, const uint32 inPairCap )
{
	if( initialized )
	{
		Shutdown();
	}

	// Zero all fields cleanly even if caller poisoned raw memory prior to Init.
	header.sleepHead = SX_ABSENT_INDEX;
	header.reserved = 0U;
	sleepTail = SX_ABSENT_INDEX;
	islands = NULL;
	sleepSlots = NULL;
	memset( &bodyPool, 0, sizeof( bodyPool ) );
	memset( &pairPool, 0, sizeof( pairPool ) );
	bitmapBacking = NULL;
	memset( &awakeBodies, 0, sizeof( awakeBodies ) );
	memset( &awakeIslands, 0, sizeof( awakeIslands ) );
	memset( &velocityDirty, 0, sizeof( velocityDirty ) );
	memset( &boundsDirty, 0, sizeof( boundsDirty ) );
	memset( &splitPending, 0, sizeof( splitPending ) );
	memset( &affectedOldRoots, 0, sizeof( affectedOldRoots ) );
	memset( &cohortBodies, 0, sizeof( cohortBodies ) );
	memset( &pendingWakes, 0, sizeof( pendingWakes ) );
	memset( &reportedWakes, 0, sizeof( reportedWakes ) );
	memset( &keepOldSleepSlots, 0, sizeof( keepOldSleepSlots ) );
	memset( &movingWakeRoots, 0, sizeof( movingWakeRoots ) );
	ufParent = NULL;
	bodyOrdinal = NULL;
	bodyStart = NULL;
	pairStart = NULL;
	scatterCursor = NULL;
	outRootSlot = NULL;
	outRootHandle = NULL;
	stageBodies = NULL;
	stagePairs = NULL;
	stagedIslands = NULL;
	wakeSlotHandle = NULL;
	wakeOutBuf = NULL;
	capacity = 0U;
	pairCap = 0U;
	wordsPerSet = 0U;
	sleepTail = SX_ABSENT_INDEX;
	initialized = false;
	memset( &counters, 0, sizeof( counters ) );

	if( ( inBodyCap == 0U ) || ( inBodyCap > ( 1U << SX_HANDLE_INDEX_BITS ) ) || ( inPairCap == 0U ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const sxStatus_t bpSt = bodyPool.Init( inBodyCap, inBodyCap );
	if( bpSt != SX_OK )
	{
		Shutdown();
		return bpSt;
	}
	const sxStatus_t ppSt = pairPool.Init( inBodyCap, inPairCap );
	if( ppSt != SX_OK )
	{
		Shutdown();
		return ppSt;
	}

	const uint32 wps = SX_OrderedSetWordCount( inBodyCap );
	static constexpr uint32 NUM_SETS = 11U;
	const uint64 totalWords = (uint64)NUM_SETS * (uint64)wps;

	islands = static_cast<sxIsland_t*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( sxIsland_t ), TAG_PHYSICS ) );
	sleepSlots = static_cast<sxSleepSlot_t*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( sxSleepSlot_t ), TAG_PHYSICS ) );
	bitmapBacking = static_cast<uint64*>( Mem_ClearedAlloc( (size_t)totalWords * sizeof( uint64 ), TAG_PHYSICS ) );

	ufParent = static_cast<uint32*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( uint32 ), TAG_PHYSICS ) );
	bodyOrdinal = static_cast<uint32*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( uint32 ), TAG_PHYSICS ) );
	bodyStart = static_cast<uint32*>( Mem_ClearedAlloc( (size_t)( inBodyCap + 1U ) * sizeof( uint32 ), TAG_PHYSICS ) );
	pairStart = static_cast<uint32*>( Mem_ClearedAlloc( (size_t)( inBodyCap + 1U ) * sizeof( uint32 ), TAG_PHYSICS ) );
	scatterCursor = static_cast<uint32*>( Mem_ClearedAlloc( (size_t)( inBodyCap + 1U ) * sizeof( uint32 ), TAG_PHYSICS ) );
	outRootSlot = static_cast<uint32*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( uint32 ), TAG_PHYSICS ) );
	outRootHandle = static_cast<sxBodyHandle_t*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( sxBodyHandle_t ), TAG_PHYSICS ) );
	stageBodies = static_cast<sxBodyHandle_t*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( sxBodyHandle_t ), TAG_PHYSICS ) );
	stagePairs = static_cast<uint32*>( Mem_ClearedAlloc( (size_t)inPairCap * sizeof( uint32 ), TAG_PHYSICS ) );
	stagedIslands = static_cast<sxIsland_t*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( sxIsland_t ), TAG_PHYSICS ) );
	wakeSlotHandle = static_cast<sxBodyHandle_t*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( sxBodyHandle_t ), TAG_PHYSICS ) );
	wakeOutBuf = static_cast<sxBodyHandle_t*>( Mem_ClearedAlloc( (size_t)inBodyCap * sizeof( sxBodyHandle_t ), TAG_PHYSICS ) );

	if( ( islands == NULL ) || ( sleepSlots == NULL ) || ( bitmapBacking == NULL ) ||
		( ufParent == NULL ) || ( bodyOrdinal == NULL ) || ( bodyStart == NULL ) ||
		( pairStart == NULL ) || ( scatterCursor == NULL ) || ( outRootSlot == NULL ) ||
		( outRootHandle == NULL ) || ( stageBodies == NULL ) || ( stagePairs == NULL ) ||
		( stagedIslands == NULL ) || ( wakeSlotHandle == NULL ) || ( wakeOutBuf == NULL ) )
	{
		Shutdown();
		return SX_CAPACITY;
	}

	capacity = inBodyCap;
	pairCap = inPairCap;
	wordsPerSet = wps;

	uint64* cur = bitmapBacking;
	SX_OrderedSetBind( awakeBodies, inBodyCap, cur ); cur += wps;
	SX_OrderedSetBind( awakeIslands, inBodyCap, cur ); cur += wps;
	SX_OrderedSetBind( velocityDirty, inBodyCap, cur ); cur += wps;
	SX_OrderedSetBind( boundsDirty, inBodyCap, cur ); cur += wps;
	SX_OrderedSetBind( splitPending, inBodyCap, cur ); cur += wps;

	SX_OrderedSetBind( affectedOldRoots, inBodyCap, cur ); cur += wps;
	SX_OrderedSetBind( cohortBodies, inBodyCap, cur ); cur += wps;
	SX_OrderedSetBind( pendingWakes, inBodyCap, cur ); cur += wps;
	SX_OrderedSetBind( reportedWakes, inBodyCap, cur ); cur += wps;
	SX_OrderedSetBind( keepOldSleepSlots, inBodyCap, cur ); cur += wps;
	SX_OrderedSetBind( movingWakeRoots, inBodyCap, cur );

	// Initialize sleep pool: increasing index order, generation 1, state FREE (M1-C §4).
	header.sleepHead = 0U;
	header.reserved = 0U;
	sleepTail = inBodyCap - 1U;
	for( uint32 i = 0U; i < inBodyCap; ++i )
	{
		sleepSlots[i].meta.nextFree = ( i + 1U < inBodyCap ) ? ( i + 1U ) : SX_ABSENT_INDEX;
		sleepSlots[i].meta.generation = 1U;
		sleepSlots[i].meta.state = SX_SLOT_FREE;
		sleepSlots[i].meta.reserved = 0U;
		sleepSlots[i].minBody = SX_BodyHandleInvalid();
	}

	initialized = true;
	return SX_OK;
}

void sxIslandSystem_t::Shutdown()
{
	if( wakeOutBuf != NULL ) { Mem_Free16( wakeOutBuf ); wakeOutBuf = NULL; }
	if( wakeSlotHandle != NULL ) { Mem_Free16( wakeSlotHandle ); wakeSlotHandle = NULL; }
	if( stagedIslands != NULL ) { Mem_Free16( stagedIslands ); stagedIslands = NULL; }
	if( stagePairs != NULL ) { Mem_Free16( stagePairs ); stagePairs = NULL; }
	if( stageBodies != NULL ) { Mem_Free16( stageBodies ); stageBodies = NULL; }
	if( outRootHandle != NULL ) { Mem_Free16( outRootHandle ); outRootHandle = NULL; }
	if( outRootSlot != NULL ) { Mem_Free16( outRootSlot ); outRootSlot = NULL; }
	if( scatterCursor != NULL ) { Mem_Free16( scatterCursor ); scatterCursor = NULL; }
	if( pairStart != NULL ) { Mem_Free16( pairStart ); pairStart = NULL; }
	if( bodyStart != NULL ) { Mem_Free16( bodyStart ); bodyStart = NULL; }
	if( bodyOrdinal != NULL ) { Mem_Free16( bodyOrdinal ); bodyOrdinal = NULL; }
	if( ufParent != NULL ) { Mem_Free16( ufParent ); ufParent = NULL; }
	if( bitmapBacking != NULL ) { Mem_Free16( bitmapBacking ); bitmapBacking = NULL; }
	if( sleepSlots != NULL ) { Mem_Free16( sleepSlots ); sleepSlots = NULL; }
	if( islands != NULL ) { Mem_Free16( islands ); islands = NULL; }

	bodyPool.Shutdown();
	pairPool.Shutdown();

	header.sleepHead = SX_ABSENT_INDEX;
	header.reserved = 0U;
	sleepTail = SX_ABSENT_INDEX;
	memset( &awakeBodies, 0, sizeof( awakeBodies ) );
	memset( &awakeIslands, 0, sizeof( awakeIslands ) );
	memset( &velocityDirty, 0, sizeof( velocityDirty ) );
	memset( &boundsDirty, 0, sizeof( boundsDirty ) );
	memset( &splitPending, 0, sizeof( splitPending ) );
	memset( &affectedOldRoots, 0, sizeof( affectedOldRoots ) );
	memset( &cohortBodies, 0, sizeof( cohortBodies ) );
	memset( &pendingWakes, 0, sizeof( pendingWakes ) );
	memset( &reportedWakes, 0, sizeof( reportedWakes ) );
	memset( &keepOldSleepSlots, 0, sizeof( keepOldSleepSlots ) );
	memset( &movingWakeRoots, 0, sizeof( movingWakeRoots ) );
	capacity = 0U;
	pairCap = 0U;
	wordsPerSet = 0U;
	sleepTail = SX_ABSENT_INDEX;
	initialized = false;
	memset( &counters, 0, sizeof( counters ) );
}

void sxIslandSystem_t::SwapWith( sxIslandSystem_t& other )
{
	SwapVal( header, other.header );
	SwapVal( islands, other.islands );
	SwapVal( sleepSlots, other.sleepSlots );
	SwapVal( bodyPool, other.bodyPool );
	SwapVal( pairPool, other.pairPool );
	SwapVal( bitmapBacking, other.bitmapBacking );
	SwapVal( awakeBodies, other.awakeBodies );
	SwapVal( awakeIslands, other.awakeIslands );
	SwapVal( velocityDirty, other.velocityDirty );
	SwapVal( boundsDirty, other.boundsDirty );
	SwapVal( splitPending, other.splitPending );
	SwapVal( affectedOldRoots, other.affectedOldRoots );
	SwapVal( cohortBodies, other.cohortBodies );
	SwapVal( pendingWakes, other.pendingWakes );
	SwapVal( reportedWakes, other.reportedWakes );
	SwapVal( keepOldSleepSlots, other.keepOldSleepSlots );
	SwapVal( movingWakeRoots, other.movingWakeRoots );
	SwapVal( ufParent, other.ufParent );
	SwapVal( bodyOrdinal, other.bodyOrdinal );
	SwapVal( bodyStart, other.bodyStart );
	SwapVal( pairStart, other.pairStart );
	SwapVal( scatterCursor, other.scatterCursor );
	SwapVal( outRootSlot, other.outRootSlot );
	SwapVal( outRootHandle, other.outRootHandle );
	SwapVal( stageBodies, other.stageBodies );
	SwapVal( stagePairs, other.stagePairs );
	SwapVal( stagedIslands, other.stagedIslands );
	SwapVal( wakeSlotHandle, other.wakeSlotHandle );
	SwapVal( wakeOutBuf, other.wakeOutBuf );
	SwapVal( capacity, other.capacity );
	SwapVal( pairCap, other.pairCap );
	SwapVal( wordsPerSet, other.wordsPerSet );
	SwapVal( sleepTail, other.sleepTail );
	SwapVal( initialized, other.initialized );
	SwapVal( counters, other.counters );
}

bool sxIslandSystem_t::IsIdle() const
{
	return awakeBodies.IsEmpty() &&
		   awakeIslands.IsEmpty() &&
		   velocityDirty.IsEmpty() &&
		   boundsDirty.IsEmpty() &&
		   splitPending.IsEmpty();
}

void sxIslandSystem_t::ResetStepCounters()
{
	memset( &counters, 0, sizeof( counters ) );
}

void sxIslandSystem_t::FoldCountersIntoStats( sxStats_t& stats ) const
{
	stats.awakeBodies = (uint64)awakeBodies.Count();
	SatAdd( stats.bodiesVisited, counters.bodiesVisited );
	SatAdd( stats.wakes, counters.wakesExecuted );
	SatAdd( stats.sleeps, counters.sleepsExecuted );
}

void sxIslandSystem_t::MarkVelocityDirty( const uint32 slot, uint32* const bodyFlags )
{
	if( !initialized || ( slot >= capacity ) )
	{
		return;
	}
	if( bodyFlags != NULL )
	{
		bodyFlags[slot] |= SX_BODY_VELOCITY_DIRTY;
	}
	velocityDirty.Set( slot );
}

void sxIslandSystem_t::AckVelocityDirty( const uint32 slot, uint32* const bodyFlags )
{
	if( !initialized || ( slot >= capacity ) )
	{
		return;
	}
	if( bodyFlags != NULL )
	{
		bodyFlags[slot] &= ~SX_BODY_VELOCITY_DIRTY;
	}
	velocityDirty.Clear( slot );
}

void sxIslandSystem_t::MarkBoundsDirty( const uint32 slot, uint32* const bodyFlags )
{
	if( !initialized || ( slot >= capacity ) )
	{
		return;
	}
	if( bodyFlags != NULL )
	{
		bodyFlags[slot] |= SX_BODY_BOUNDS_DIRTY;
	}
	boundsDirty.Set( slot );
}

void sxIslandSystem_t::AckBoundsDirty( const uint32 slot, uint32* const bodyFlags )
{
	if( !initialized || ( slot >= capacity ) )
	{
		return;
	}
	if( bodyFlags != NULL )
	{
		bodyFlags[slot] &= ~SX_BODY_BOUNDS_DIRTY;
	}
	boundsDirty.Clear( slot );
}

const sxIsland_t* sxIslandSystem_t::FindIsland( const sxBodyHandle_t minBody ) const
{
	if( !initialized || !SX_HandleValid( minBody ) )
	{
		return NULL;
	}
	const uint32 slot = SX_HandleIndex( minBody );
	if( slot >= capacity )
	{
		return NULL;
	}
	if( islands[slot].minBody != minBody )
	{
		return NULL;
	}
	return &islands[slot];
}

sxView_t<const sxBodyHandle_t> sxIslandSystem_t::GetIslandBodies( const sxIsland_t& island ) const
{
	sxView_t<const sxBodyHandle_t> view;
	view.reserved = 0U;
	if( !initialized || ( island.bodies.count == 0U ) )
	{
		view.data = NULL;
		view.count = 0U;
		return view;
	}
	view.data = reinterpret_cast<const sxBodyHandle_t*>( bodyPool.data + island.bodies.first );
	view.count = island.bodies.count;
	return view;
}

sxView_t<const uint32> sxIslandSystem_t::GetIslandPairs( const sxIsland_t& island ) const
{
	sxView_t<const uint32> view;
	view.reserved = 0U;
	if( !initialized || ( island.pairs.count == 0U ) )
	{
		view.data = NULL;
		view.count = 0U;
		return view;
	}
	view.data = pairPool.data + island.pairs.first;
	view.count = island.pairs.count;
	return view;
}

uint32 sxIslandSystem_t::LiveIslandCount() const
{
	if( !initialized )
	{
		return 0U;
	}
	uint32 count = 0U;
	for( uint32 i = 0U; i < capacity; ++i )
	{
		if( SX_HandleValid( islands[i].minBody ) )
		{
			++count;
		}
	}
	return count;
}

// ============================================================================
// Sleep Pool Operations (M1-C §4)
// ============================================================================

sxStatus_t sxIslandSystem_t::AllocSleepSlot( const sxBodyHandle_t minBody, sxSleepHandle_t& outHandle )
{
	outHandle = SX_SleepHandleInvalid();
	if( header.sleepHead == SX_ABSENT_INDEX )
	{
		return SX_CAPACITY;
	}
	const uint32 slot = header.sleepHead;
	sxSleepSlot_t& s = sleepSlots[slot];
	header.sleepHead = s.meta.nextFree;
	if( header.sleepHead == SX_ABSENT_INDEX )
	{
		sleepTail = SX_ABSENT_INDEX;
	}
	s.meta.nextFree = SX_ABSENT_INDEX;
	s.meta.state = SX_SLOT_LIVE;
	s.minBody = minBody;
	outHandle = SX_MakeSleepHandle( slot, (uint32)s.meta.generation );
	return SX_OK;
}

void sxIslandSystem_t::ReleaseSleepSlot( const sxSleepHandle_t handle )
{
	if( !SX_HandleValid( handle ) )
	{
		return;
	}
	const uint32 slot = SX_HandleIndex( handle );
	if( slot >= capacity )
	{
		return;
	}
	sxSleepSlot_t& s = sleepSlots[slot];
	if( ( s.meta.state != SX_SLOT_LIVE ) || ( (uint32)s.meta.generation != SX_HandleGen( handle ) ) )
	{
		return;
	}

	s.minBody = SX_BodyHandleInvalid();
	if( (uint32)s.meta.generation >= SX_HANDLE_GEN_MAX )
	{
		// Generation 4095 retires permanently to prevent 12-bit wraparound (M1-C §4).
		s.meta.state = SX_SLOT_RETIRED;
		s.meta.nextFree = SX_ABSENT_INDEX;
		return;
	}

	s.meta.generation = (uint16)( s.meta.generation + 1U );
	s.meta.state = SX_SLOT_FREE;

	// Insert into free chain in strictly ascending slot index order (never LIFO).
	if( header.sleepHead == SX_ABSENT_INDEX )
	{
		s.meta.nextFree = SX_ABSENT_INDEX;
		header.sleepHead = slot;
		sleepTail = slot;
		return;
	}
	if( slot < header.sleepHead )
	{
		s.meta.nextFree = header.sleepHead;
		header.sleepHead = slot;
		return;
	}
	if( ( sleepTail != SX_ABSENT_INDEX ) && ( slot > sleepTail ) )
	{
		sleepSlots[sleepTail].meta.nextFree = slot;
		s.meta.nextFree = SX_ABSENT_INDEX;
		sleepTail = slot;
		return;
	}

	uint32 prev = header.sleepHead;
	while( ( sleepSlots[prev].meta.nextFree != SX_ABSENT_INDEX ) &&
		   ( sleepSlots[prev].meta.nextFree < slot ) )
	{
		prev = sleepSlots[prev].meta.nextFree;
		SatInc( counters.sleepFreeListSteps );
	}
	s.meta.nextFree = sleepSlots[prev].meta.nextFree;
	sleepSlots[prev].meta.nextFree = slot;
	if( s.meta.nextFree == SX_ABSENT_INDEX )
	{
		sleepTail = slot;
	}
}

sxStatus_t sxIslandSystem_t::ValidateSleepHandle( const sxSleepHandle_t handle, sxBodyHandle_t* const outMinBody ) const
{
	if( outMinBody != NULL )
	{
		*outMinBody = SX_BodyHandleInvalid();
	}
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	const uint32 gen = SX_HandleGen( handle );
	const uint32 idx = SX_HandleIndex( handle );
	// Always validate nonzero generation and index < capacity BEFORE indexing.
	if( ( gen == 0U ) || ( idx >= capacity ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const sxSleepSlot_t& s = sleepSlots[idx];
	if( ( s.meta.state != SX_SLOT_LIVE ) || ( (uint32)s.meta.generation != gen ) )
	{
		return SX_STALE;
	}
	const sxBodyHandle_t minBody = s.minBody;
	if( !SX_HandleValid( minBody ) )
	{
		return SX_STALE;
	}
	const uint32 minSlot = SX_HandleIndex( minBody );
	if( minSlot >= capacity )
	{
		return SX_STALE;
	}
	const sxIsland_t& isl = islands[minSlot];
	if( ( isl.minBody != minBody ) ||
		( ( isl.flags & SX_ISLAND_ASLEEP ) == 0U ) ||
		( isl.sleepHandle != handle ) )
	{
		return SX_STALE;
	}
	if( outMinBody != NULL )
	{
		*outMinBody = minBody;
	}
	return SX_OK;
}

bool sxIslandSystem_t::IsSleepHandleValid( const sxSleepHandle_t handle ) const
{
	return ValidateSleepHandle( handle, NULL ) == SX_OK;
}

sxStatus_t sxIslandSystem_t::GetSleepHandleForBody(
	const sxBodyHandle_t body,
	const sxIslandBodyAccess_t& bodies,
	sxSleepHandle_t& outHandle ) const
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
	const sxIsland_t* isl = FindIsland( minBody );
	if( isl == NULL )
	{
		return SX_STALE;
	}
	if( ( isl->flags & SX_ISLAND_ASLEEP ) != 0U )
	{
		outHandle = isl->sleepHandle;
	}
	return SX_OK;
}

// ============================================================================
// Body Lifecycle Transitions
// ============================================================================

sxStatus_t sxIslandSystem_t::ActivateBody(
	const sxBodyHandle_t body,
	sxIslandBodyAccess_t& bodies,
	const bool startAsleep,
	sxSleepHandle_t* const outSleepHandle )
{
	if( outSleepHandle != NULL )
	{
		*outSleepHandle = SX_SleepHandleInvalid();
	}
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
	if( slot >= capacity )
	{
		return SX_INVALID_ARGUMENT;
	}
	const uint32 motion = bodies.flags[slot] & SX_BODY_MOTION_MASK;

	if( motion != SX_MOTION_RIGID )
	{
		// Prescribed bodies never belong to an island (M1-C §2, I4).
		bodies.island[slot] = SX_BodyHandleInvalid();
		awakeBodies.Clear( slot );
		if( ( bodies.flags[slot] & SX_BODY_VELOCITY_DIRTY ) != 0U )
		{
			velocityDirty.Set( slot );
		}
		if( ( bodies.flags[slot] & SX_BODY_BOUNDS_DIRTY ) != 0U )
		{
			boundsDirty.Set( slot );
		}
		return SX_OK;
	}

	if( SX_HandleValid( islands[slot].minBody ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	// Preflight sleep slot and body span BEFORE modifying any persistent state.
	if( startAsleep && ( header.sleepHead == SX_ABSENT_INDEX ) )
	{
		return SX_CAPACITY;
	}
	sxSpan_t bodySpan = { 0U, 0U };
	const sxStatus_t spanSt = bodyPool.Alloc( 1U, bodySpan );
	if( spanSt != SX_OK )
	{
		return spanSt;
	}

	sxSleepHandle_t sleepH = SX_SleepHandleInvalid();
	if( startAsleep )
	{
		const sxStatus_t slSt = AllocSleepSlot( body, sleepH );
		if( slSt != SX_OK )
		{
			bodyPool.Free( bodySpan );
			return slSt;
		}
	}

	bodyPool.data[bodySpan.first] = body.bits;

	sxIsland_t& isl = islands[slot];
	isl.bodies = bodySpan;
	isl.pairs.first = 0U;
	isl.pairs.count = 0U;
	isl.flags = startAsleep ? SX_ISLAND_ASLEEP : 0U;
	isl.balanceTicks = 0U;
	isl.brakeTicks = 0U;
	isl.calmTicks = 0U;
	isl.sleepHandle = sleepH;
	isl.minBody = body;

	bodies.island[slot] = body;
	if( startAsleep )
	{
		if( bodies.zeroVelocityFn != NULL )
		{
			bodies.zeroVelocityFn( bodies.callbackCtx, body );
		}
		bodies.flags[slot] |= SX_BODY_ASLEEP;
		awakeBodies.Clear( slot );
		awakeIslands.Clear( slot );
	}
	else
	{
		bodies.flags[slot] &= ~SX_BODY_ASLEEP;
		awakeBodies.Set( slot );
		awakeIslands.Set( slot );
	}

	if( ( bodies.flags[slot] & SX_BODY_VELOCITY_DIRTY ) != 0U )
	{
		velocityDirty.Set( slot );
	}
	if( ( bodies.flags[slot] & SX_BODY_BOUNDS_DIRTY ) != 0U )
	{
		boundsDirty.Set( slot );
	}
	if( outSleepHandle != NULL )
	{
		*outSleepHandle = sleepH;
	}
	return SX_OK;
}

sxStatus_t sxIslandSystem_t::RemoveBody(
	const sxBodyHandle_t body,
	sxIslandBodyAccess_t& bodies,
	const sxIslandPairLookup_t* const pairLookup,
	const bool wakeBeforeRemove )
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( bodies.flags == NULL ) || ( bodies.island == NULL ) || ( bodies.capacity < capacity ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !SX_HandleValid( body ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const uint32 slot = SX_HandleIndex( body );
	if( slot >= capacity )
	{
		return SX_INVALID_ARGUMENT;
	}

	const sxBodyHandle_t oldMin = bodies.island[slot];
	if( !SX_HandleValid( oldMin ) )
	{
		awakeBodies.Clear( slot );
		velocityDirty.Clear( slot );
		boundsDirty.Clear( slot );
		bodies.flags[slot] &= ~( SX_BODY_VELOCITY_DIRTY | SX_BODY_BOUNDS_DIRTY );
		bodies.island[slot] = SX_BodyHandleInvalid();
		return SX_OK;
	}

	const uint32 oldRoot = SX_HandleIndex( oldMin );
	if( ( oldRoot >= capacity ) || ( islands[oldRoot].minBody != oldMin ) )
	{
		return SX_STALE;
	}

	// Verify body is actually in the sorted island span before mutating any state.
	sxIsland_t& oldIsl = islands[oldRoot];
	const uint32 oldCount = oldIsl.bodies.count;
	uint32 foundPos = SX_ABSENT_INDEX;
	{
		uint32 lo = 0U;
		uint32 hi = oldCount;
		while( lo < hi )
		{
			const uint32 mid = lo + ( ( hi - lo ) >> 1U );
			const sxBodyHandle_t midHandle = { bodyPool.data[oldIsl.bodies.first + mid] };
			const uint32 midSlot = SX_HandleIndex( midHandle );
			if( midSlot < slot )
			{
				lo = mid + 1U;
			}
			else if( midSlot > slot )
			{
				hi = mid;
			}
			else
			{
				if( midHandle == body )
				{
					foundPos = mid;
				}
				break;
			}
		}
	}
	if( foundPos == SX_ABSENT_INDEX )
	{
		return SX_STALE;
	}

	// Preflight all pool allocations before mutating any live sets, links, or spans.
	const uint32 newCount = oldCount - 1U;
	uint32 keptPairs = oldIsl.pairs.count;
	bool pairsChanged = false;
	bool needNewPairSpan = false;
	sxSpan_t newPairSpan = { 0U, 0U };
	if( ( newCount > 0U ) && ( pairLookup != NULL ) && ( oldIsl.pairs.count > 0U ) )
	{
		keptPairs = 0U;
		for( uint32 i = 0U; i < oldIsl.pairs.count; ++i )
		{
			const uint32 pIdx = pairPool.data[oldIsl.pairs.first + i];
			sxIslandPairKey_t key;
			if( LookupPairKey( pairLookup, pIdx, key ) && ( ( key.bodyA == body ) || ( key.bodyB == body ) ) )
			{
				continue;
			}
			stagePairs[keptPairs++] = pIdx;
		}
		if( keptPairs != oldIsl.pairs.count )
		{
			pairsChanged = true;
			if( ( keptPairs > 0U ) && ( pairPool.ClassForCount( keptPairs ) != pairPool.ClassForCount( oldIsl.pairs.count ) ) )
			{
				const sxStatus_t allocSt = pairPool.Alloc( keptPairs, newPairSpan );
				if( allocSt != SX_OK )
				{
					return allocSt;
				}
				needNewPairSpan = true;
			}
		}
	}

	bool needNewBodySpan = false;
	sxSpan_t newBodySpan = { 0U, 0U };
	if( ( newCount > 0U ) && ( bodyPool.ClassForCount( newCount ) != bodyPool.ClassForCount( oldCount ) ) )
	{
		const sxStatus_t allocSt = bodyPool.Alloc( newCount, newBodySpan );
		if( allocSt != SX_OK )
		{
			if( needNewPairSpan )
			{
				pairPool.Free( newPairSpan );
			}
			return allocSt;
		}
		needNewBodySpan = true;
	}

	awakeBodies.Clear( slot );
	velocityDirty.Clear( slot );
	boundsDirty.Clear( slot );
	bodies.flags[slot] &= ~( SX_BODY_VELOCITY_DIRTY | SX_BODY_BOUNDS_DIRTY );
	bodies.island[slot] = SX_BodyHandleInvalid();

	// Wake sleeping survivors before destroying a member for support re-evaluation (M1-C §4).
	if( wakeBeforeRemove && ( ( oldIsl.flags & SX_ISLAND_ASLEEP ) != 0U ) && ( oldCount > 1U ) )
	{
		WakeIslandRoot( oldRoot, bodies );
		// The destroyed body itself must not remain awake or pending wake notification.
		awakeBodies.Clear( slot );
		boundsDirty.Clear( slot );
		pendingWakes.Clear( slot );
		bodies.flags[slot] &= ~SX_BODY_BOUNDS_DIRTY;
	}

	// Commit stripped pairs if modified.
	if( pairsChanged )
	{
		if( keptPairs == 0U )
		{
			pairPool.Free( oldIsl.pairs );
			oldIsl.pairs.first = 0U;
			oldIsl.pairs.count = 0U;
		}
		else if( needNewPairSpan )
		{
			pairPool.Free( oldIsl.pairs );
			memcpy( pairPool.data + newPairSpan.first, stagePairs, (size_t)keptPairs * sizeof( uint32 ) );
			oldIsl.pairs = newPairSpan;
		}
		else
		{
			memcpy( pairPool.data + oldIsl.pairs.first, stagePairs, (size_t)keptPairs * sizeof( uint32 ) );
			oldIsl.pairs.count = keptPairs;
		}
	}

	if( newCount == 0U )
	{
		if( SX_HandleValid( oldIsl.sleepHandle ) )
		{
			ReleaseSleepSlot( oldIsl.sleepHandle );
		}
		bodyPool.Free( oldIsl.bodies );
		pairPool.Free( oldIsl.pairs );
		awakeIslands.Clear( oldRoot );
		splitPending.Clear( oldRoot );
		memset( &oldIsl, 0, sizeof( oldIsl ) );
		return SX_OK;
	}

	// Compact surviving sorted body list directly in place or into pre-allocated shrunk span.
	if( needNewBodySpan )
	{
		if( foundPos > 0U )
		{
			memcpy( bodyPool.data + newBodySpan.first, bodyPool.data + oldIsl.bodies.first, (size_t)foundPos * sizeof( uint32 ) );
		}
		const uint32 tailCount = newCount - foundPos;
		if( tailCount > 0U )
		{
			memcpy( bodyPool.data + newBodySpan.first + foundPos, bodyPool.data + oldIsl.bodies.first + foundPos + 1U, (size_t)tailCount * sizeof( uint32 ) );
		}
		bodyPool.Free( oldIsl.bodies );
		oldIsl.bodies = newBodySpan;
	}
	else
	{
		const uint32 tailCount = newCount - foundPos;
		if( tailCount > 0U )
		{
			memmove( bodyPool.data + oldIsl.bodies.first + foundPos, bodyPool.data + oldIsl.bodies.first + foundPos + 1U, (size_t)tailCount * sizeof( uint32 ) );
		}
		oldIsl.bodies.count = newCount;
	}

	oldIsl.balanceTicks = 0U;
	oldIsl.brakeTicks = 0U;
	oldIsl.calmTicks = 0U;
	if( newCount > 1U )
	{
		oldIsl.flags |= SX_ISLAND_SPLIT_PENDING;
	}

	if( body == oldMin )
	{
		// Deleted minimum is replaced by least surviving body at index 0.
		const sxBodyHandle_t newMin = { bodyPool.data[oldIsl.bodies.first] };
		const uint32 newRoot = SX_HandleIndex( newMin );
		sxIsland_t moved = oldIsl;
		moved.minBody = newMin;

		awakeIslands.Clear( oldRoot );
		splitPending.Clear( oldRoot );
		memset( &oldIsl, 0, sizeof( oldIsl ) );

		islands[newRoot] = moved;
		if( ( moved.flags & SX_ISLAND_ASLEEP ) == 0U )
		{
			awakeIslands.Set( newRoot );
		}
		else if( SX_HandleValid( moved.sleepHandle ) )
		{
			sleepSlots[SX_HandleIndex( moved.sleepHandle )].minBody = newMin;
		}
		if( ( moved.flags & SX_ISLAND_SPLIT_PENDING ) != 0U )
		{
			splitPending.Set( newRoot );
		}
		for( uint32 i = 0U; i < newCount; ++i )
		{
			bodies.island[SX_HandleIndex( sxBodyHandle_t{ bodyPool.data[moved.bodies.first + i] } )] = newMin;
		}
		if( bodies.resetDwellFn != NULL )
		{
			bodies.resetDwellFn( bodies.callbackCtx, newMin );
		}
	}
	else
	{
		if( ( oldIsl.flags & SX_ISLAND_SPLIT_PENDING ) != 0U )
		{
			splitPending.Set( oldRoot );
		}
		if( bodies.resetDwellFn != NULL )
		{
			bodies.resetDwellFn( bodies.callbackCtx, oldMin );
		}
	}

	return SX_OK;
}
