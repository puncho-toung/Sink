/*
===========================================================================

SinkX Deterministic Physics Engine
Islands, contiguous power-of-two membership pools, sleep-handle pool,
long-lived work sets, eager fuse, lazy split, and dispatch hysteresis (M1-C).

===========================================================================
*/

#ifndef __SINKX_ISLAND_H__
#define __SINKX_ISLAND_H__

#include "SinkX_det.h"
#include "SinkX_broad.h"

// ============================================================================
// Private Layout Records & ABI Guarantees (M1-C §2, §4)
// ============================================================================

struct sxIslandHeader_t
{
	uint32	sleepHead;
	uint32	reserved;
};

struct sxPoolClass_t
{
	uint32	first;
	uint32	freeHead;
};

static_assert( sizeof( sxIslandHeader_t ) == 8, "sxIslandHeader_t ABI size" );
static_assert( sizeof( sxPoolClass_t ) == 8, "sxPoolClass_t ABI size" );
static_assert( std::is_standard_layout<sxIslandHeader_t>::value, "sxIslandHeader_t standard layout" );
static_assert( std::is_standard_layout<sxPoolClass_t>::value, "sxPoolClass_t standard layout" );

// Exact M1-C §4/§5 power-of-two pool sizing formula:
// sum_{k=0..ceil(log2(T))} 2^k * min(bodyCap, floor(T / lo_k)), lo_0 = 1, lo_k = 2^(k-1) + 1.
uint32		SX_SpanPoolClassCount( uint32 maxElements );
uint64		SX_SpanPoolSlotCount( uint32 bodyCap, uint32 maxElements );

// ============================================================================
// Decoupled Body & Pair Access Views (No dependency on SinkX_body.h / SinkX_pairs.h)
// ============================================================================

typedef void ( *sxZeroVelocityFn_t )( void* ctx, sxBodyHandle_t body );
typedef void ( *sxResetDwellFn_t )( void* ctx, sxBodyHandle_t islandMin );

struct sxIslandBodyAccess_t
{
	const sxSlotMeta_t*	slotMeta;		// Optional; if non-NULL validates LIVE state and exact generation.
	uint32*				flags;			// Hot SoA body flags (motion, asleep, dirty bits).
	sxBodyHandle_t*		island;			// Hot SoA current minimum body handle (0 for prescribed).
	uint32				capacity;
	uint32				reserved;
	sxZeroVelocityFn_t	zeroVelocityFn;	// Optional A velocity-zero callback invoked in member order on sleep.
	sxResetDwellFn_t	resetDwellFn;	// Optional I dwell-reset notification callback.
	void*				callbackCtx;
};

struct sxIslandPairKey_t
{
	sxBodyHandle_t	bodyA;
	sxBodyHandle_t	bodyB;
	uint16			pieceA;
	uint16			pieceB;
};

struct sxIslandPairLookup_t
{
	const sxPair_t*				pairs;	// Optional M1-E pair pool (used if keys == NULL).
	const sxIslandPairKey_t*	keys;	// Optional lightweight logical-key array (takes precedence if non-NULL).
	uint32						pairCap;
	uint32						reserved;
};

typedef bool ( *sxIslandPairResolveFn_t )( void* ctx, const sxIslandPairKey_t& key, uint32& outPairIndex );

enum sxIslandBuildMode_t : uint32
{
	SX_ISLAND_BUILD_FUSE = 0U,			// Pre-solve fuse: pre-seed old groups, large=OR, splitPending=OR.
	SX_ISLAND_BUILD_EXACT = 1U			// End-of-step split / fresh rebuild: singleton parents, clears splitPending.
};

struct sxIslandCounters_t
{
	uint64	bodiesVisited;
	uint64	pairsVisited;
	uint64	islandMembersVisited;
	uint64	unionFinds;
	uint64	buildsExecuted;
	uint64	splitsExecuted;
	uint64	wakesExecuted;
	uint64	sleepsExecuted;
	uint64	sleepFreeListSteps;
};

// ============================================================================
// Contiguous Power-of-Two Membership Span Pool
// ============================================================================

struct sxSpanPool_t
{
	sxPoolClass_t*	classes = NULL;
	uint32*			data = NULL;
	uint32			numClasses = 0U;
	uint32			bodyCap = 0U;
	uint32			maxElements = 0U;
	uint32			totalSlots = 0U;

	sxStatus_t		Init( uint32 inBodyCap, uint32 inMaxElements );
	void			Shutdown();
	void			ResetAllFree();

	uint32			ClassForCount( uint32 count ) const;
	uint32			BlockSizeForClass( uint32 cls ) const { return 1U << cls; }
	uint32			BlockCountForClass( uint32 cls ) const;

	sxStatus_t		Alloc( uint32 count, sxSpan_t& outSpan );
	void			Free( const sxSpan_t& span );
	bool			ValidateSpan( const sxSpan_t& span ) const;
};

// ============================================================================
// Island System, Sleep Pool, Work Sets & Hysteresis (sxIslandSystem_t)
// ============================================================================

class sxIslandSystem_t
{
public:
						sxIslandSystem_t();
						~sxIslandSystem_t();

						sxIslandSystem_t( const sxIslandSystem_t& ) = delete;
	sxIslandSystem_t&	operator=( const sxIslandSystem_t& ) = delete;

	sxStatus_t			Init( uint32 bodyCap, uint32 pairCap );
	void				Shutdown();
	bool				IsInitialized() const { return initialized; }

	uint32				BodyCap() const { return capacity; }
	uint32				PairCap() const { return pairCap; }

	// O(1) idle check: inspects ONLY the 5 work-set headers (zero visits on undisturbed sleep ticks).
	bool				IsIdle() const;

	void				ResetStepCounters();
	const sxIslandCounters_t& Counters() const { return counters; }
	void				FoldCountersIntoStats( sxStats_t& stats ) const;

	// Long-lived work sets (M1-C §2).
	const sxOrderedSet_t& AwakeBodies() const { return awakeBodies; }
	const sxOrderedSet_t& AwakeIslands() const { return awakeIslands; }
	const sxOrderedSet_t& VelocityDirty() const { return velocityDirty; }
	const sxOrderedSet_t& BoundsDirty() const { return boundsDirty; }
	const sxOrderedSet_t& SplitPending() const { return splitPending; }

	void				MarkVelocityDirty( uint32 slot, uint32* bodyFlags );
	void				AckVelocityDirty( uint32 slot, uint32* bodyFlags );
	void				MarkBoundsDirty( uint32 slot, uint32* bodyFlags );
	void				AckBoundsDirty( uint32 slot, uint32* bodyFlags );

	// Directory, membership spans, and sleep slot read-only accessors.
	const sxIslandHeader_t& Header() const { return header; }
	const sxIsland_t*	Islands() const { return islands; }
	const sxSleepSlot_t* SleepSlots() const { return sleepSlots; }
	const sxIsland_t*	FindIsland( sxBodyHandle_t minBody ) const;
	sxView_t<const sxBodyHandle_t> GetIslandBodies( const sxIsland_t& island ) const;
	sxView_t<const uint32> GetIslandPairs( const sxIsland_t& island ) const;
	uint32				LiveIslandCount() const;

	// Body lifecycle transitions.
	sxStatus_t			ActivateBody(
							sxBodyHandle_t body,
							sxIslandBodyAccess_t& bodies,
							bool startAsleep,
							sxSleepHandle_t* outSleepHandle = NULL );

	sxStatus_t			RemoveBody(
							sxBodyHandle_t body,
							sxIslandBodyAccess_t& bodies,
							const sxIslandPairLookup_t* pairLookup = NULL,
							bool wakeBeforeRemove = true );

	// Eager fuse / exact rebuild / end-of-step split over an affected cohort (M1-C §4).
	// Pass optional scratchArena to stage through a bounded arena (failures leave state untouched).
	sxStatus_t			BuildCohort(
							const sxIslandInput_t& input,
							sxIslandBodyAccess_t& bodies,
							const sxIslandPairLookup_t* pairLookup,
							sxIslandBuildMode_t mode,
							const sxOrderedSet_t* movingPrescribed = NULL,
							bool passiveSleepFuse = false,
							bool preserveUnchangedDwell = true,
							sxArena_t* scratchArena = NULL );

	// Lazy contact loss: removes pair immediately from solve range, flags rigid-rigid loss split-pending.
	sxStatus_t			NotifyPairLost(
							sxBodyHandle_t oldIslandMin,
							uint32 pairIndex,
							bool isRigidRigidLoss );

	// Convenience helper to split one flagged island at step end using its surviving links.
	sxStatus_t			SplitIsland(
							sxBodyHandle_t islandMin,
							const sxView_t<const sxLink_t>& survivingLinks,
							sxIslandBodyAccess_t& bodies,
							const sxIslandPairLookup_t* pairLookup,
							bool preserveUnchangedDwell = true,
							sxArena_t* scratchArena = NULL );

	// Dispatch hysteresis & solver mode selection (M1-C §4 "Dispatch").
	sxStatus_t			SelectSolveMode(
							sxBodyHandle_t islandMin,
							uint32 rowCount,
							const sxSettings_t& settings,
							sxSolvePath_t& outPath );

	// Sleep-handle validation, sleep transition, and multi-round wake notifications.
	sxStatus_t			ValidateSleepHandle( sxSleepHandle_t handle, sxBodyHandle_t* outMinBody = NULL ) const;
	bool				IsSleepHandleValid( sxSleepHandle_t handle ) const;
	sxStatus_t			GetSleepHandleForBody( sxBodyHandle_t body, const sxIslandBodyAccess_t& bodies, sxSleepHandle_t& outHandle ) const;

	sxStatus_t			PutIslandToSleep(
							sxBodyHandle_t islandMin,
							sxIslandBodyAccess_t& bodies,
							sxSleepHandle_t& outHandle );

	sxStatus_t			WakeIslandBySleepHandle(
							sxSleepHandle_t handle,
							sxIslandBodyAccess_t& bodies );

	sxStatus_t			WakeIslandByBody(
							sxBodyHandle_t body,
							sxIslandBodyAccess_t& bodies );

	void				BeginWakeClosure();
	void				DrainWakeRound( sxView_t<const sxBodyHandle_t>& outHandles );
	void				EndWakeClosure();
	bool				HasPendingWakes() const { return !pendingWakes.IsEmpty(); }

	// Canonical save/hash and transactional load (corrupt stream leaves live state untouched).
	sxStatus_t			Save( sxStreamSink_t& sink, const sxIslandPairLookup_t* pairLookup = NULL ) const;
	sxStatus_t			Load(
							sxReader_t& reader,
							sxIslandBodyAccess_t& bodies,
							sxIslandPairResolveFn_t resolvePairFn = NULL,
							void* resolveCtx = NULL );

	uint64				ComputeStateHash( const sxIslandPairLookup_t* pairLookup = NULL ) const;
	bool				VerifyInvariants( const sxIslandBodyAccess_t& bodies ) const;

private:
	sxStatus_t			AllocSleepSlot( sxBodyHandle_t minBody, sxSleepHandle_t& outHandle );
	void				ReleaseSleepSlot( sxSleepHandle_t handle );
	sxStatus_t			WakeIslandRoot( uint32 rootSlot, sxIslandBodyAccess_t& bodies );
	void				SwapWith( sxIslandSystem_t& other );

	sxIslandHeader_t	header;
	sxIsland_t*			islands;
	sxSleepSlot_t*		sleepSlots;

	sxSpanPool_t		bodyPool;
	sxSpanPool_t		pairPool;

	// Backing word memory for all 5 long-lived work sets + 6 scratch sets.
	uint64*				bitmapBacking;
	sxOrderedSet_t		awakeBodies;
	sxOrderedSet_t		awakeIslands;
	sxOrderedSet_t		velocityDirty;
	sxOrderedSet_t		boundsDirty;
	sxOrderedSet_t		splitPending;

	sxOrderedSet_t		affectedOldRoots;
	sxOrderedSet_t		cohortBodies;
	sxOrderedSet_t		pendingWakes;
	sxOrderedSet_t		reportedWakes;
	sxOrderedSet_t		keepOldSleepSlots;
	sxOrderedSet_t		movingWakeRoots;

	// Build/scatter workspace (M1-C §2).
	uint32*				ufParent;
	uint32*				bodyOrdinal;
	uint32*				bodyStart;
	uint32*				pairStart;
	uint32*				scatterCursor;
	uint32*				outRootSlot;
	sxBodyHandle_t*		outRootHandle;
	sxBodyHandle_t*		stageBodies;
	uint32*				stagePairs;
	sxIsland_t*			stagedIslands;
	sxBodyHandle_t*		wakeSlotHandle;
	sxBodyHandle_t*		wakeOutBuf;

	uint32				capacity;
	uint32				pairCap;
	uint32				wordsPerSet;
	uint32				sleepTail;
	bool				initialized;

	sxIslandCounters_t	counters;
};

#endif /* !__SINKX_ISLAND_H__ */
