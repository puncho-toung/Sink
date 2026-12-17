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

#include "SinkX_island.h"

#include <string.h>

#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace
{
static constexpr uint32 SX_ISLAND_STREAM_MAGIC = 0x31495853U; // 'SXI1' LE
static constexpr uint32 SX_ISLAND_STREAM_VERSION = 1U;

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

inline void SatInc( uint64& counter )
{
	if( counter < UINT64_MAX )
	{
		++counter;
	}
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

inline bool ValidateLiveBodyHandle( const sxIslandBodyAccess_t& bodies, const sxBodyHandle_t h )
{
	if( !SX_HandleValid( h ) )
	{
		return false;
	}
	const uint32 slot = SX_HandleIndex( h );
	if( slot >= bodies.capacity )
	{
		return false;
	}
	if( bodies.slotMeta != NULL )
	{
		if( ( bodies.slotMeta[slot].state != SX_SLOT_LIVE ) ||
			( bodies.slotMeta[slot].generation != SX_HandleGen( h ) ) )
		{
			return false;
		}
	}
	return true;
}

inline bool LookupPairKey( const sxIslandPairLookup_t* lookup, const uint32 pairIdx, sxIslandPairKey_t& outKey )
{
	if( ( lookup == NULL ) || ( pairIdx >= lookup->pairCap ) )
	{
		return false;
	}
	if( lookup->keys != NULL )
	{
		outKey = lookup->keys[pairIdx];
		return true;
	}
	if( lookup->pairs != NULL )
	{
		const sxPair_t& p = lookup->pairs[pairIdx];
		outKey.bodyA = p.bodyA;
		outKey.bodyB = p.bodyB;
		outKey.pieceA = p.pieceA;
		outKey.pieceB = p.pieceB;
		return true;
	}
	return false;
}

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
