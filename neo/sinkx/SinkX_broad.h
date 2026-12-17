/*
===========================================================================

SinkX Deterministic Physics Engine
Hierarchical ordered index sets, conservative outward fat bounds,
and binary AVL dynamic broad-phase tree (M1-C).

===========================================================================
*/

#ifndef __SINKX_BROAD_H__
#define __SINKX_BROAD_H__

#include "SinkX_det.h"

static constexpr double SX_LOOKAHEAD_SEC = 0.25;
static constexpr double SX_MIN_LOOKAHEAD = 8.0;
static constexpr double SX_MAX_LOOKAHEAD = 256.0;

// ============================================================================
// ABI Records (M1-C §2)
// ============================================================================

struct sxOrderedSetHeader_t
{
	uint32	count;
	uint32	reserved;
};

struct sxTreeNode_t
{
	sxBounds_t		box;
	uint32			parent;
	uint32			left;
	uint32			right;
	uint32			height;
	sxBodyHandle_t	minBody;
};

struct sxTreeHeader_t
{
	uint32	root;
	uint32	freeInternal;
	uint32	leafCount;
	uint32	reserved;
};

struct sxRayHit_t
{
	sxBodyHandle_t	body;
	uint32			reserved;
	double			enter;
};

static_assert( sizeof( sxOrderedSetHeader_t ) == 8, "sxOrderedSetHeader_t ABI size" );
static_assert( sizeof( sxTreeNode_t ) == 44, "sxTreeNode_t ABI size" );
static_assert( sizeof( sxTreeHeader_t ) == 16, "sxTreeHeader_t ABI size" );
static_assert( sizeof( sxRayHit_t ) == 16, "sxRayHit_t ABI size" );
static_assert( std::is_standard_layout<sxTreeNode_t>::value, "sxTreeNode_t standard layout" );
static_assert( std::is_standard_layout<sxTreeHeader_t>::value, "sxTreeHeader_t standard layout" );
static_assert( std::is_standard_layout<sxRayHit_t>::value, "sxRayHit_t standard layout" );

// ============================================================================
// Hierarchical 64-bit Ordered Index Set (272 B payload at N = 2048)
// ============================================================================

struct sxOrderedSet_t
{
	uint32	count;
	uint32	capacity;
	uint32	numLevels;
	uint32	reserved;
	uint32	levelOffset[4];
	uint32	levelWords[4];
	uint64*	words;

	bool	IsEmpty() const { return count == 0U; }
	uint32	Count() const { return count; }
	uint32	Capacity() const { return capacity; }

	bool	Contains( uint32 idx ) const;
	bool	Set( uint32 idx );
	bool	Clear( uint32 idx );
	void	ResetTouchedOnly();

	uint32	FindFirstAtOrAfter( uint32 start ) const;
	uint32	FindFirst() const { return FindFirstAtOrAfter( 0U ); }
	uint32	FindNext( uint32 prev ) const { return ( prev + 1U < capacity ) ? FindFirstAtOrAfter( prev + 1U ) : SX_ABSENT_INDEX; }
};

uint32		SX_OrderedSetWordCount( uint32 capacity );
uint32		SX_OrderedSetStorageBytes( uint32 capacity );
void		SX_OrderedSetBind( sxOrderedSet_t& set, uint32 capacity, uint64* backingWords );

// ============================================================================
// Conservative Outward Bounds & Motion Allowance (M1-C §4)
// ============================================================================

bool		SX_BoundsIsValid( const sxBounds_t& bounds );
bool		SX_BoundsOverlapClosed( const sxBounds_t& a, const sxBounds_t& b );
bool		SX_BoundsContainsClosed( const sxBounds_t& outer, const sxBounds_t& inner );
sxBounds_t	SX_BoundsUnion( const sxBounds_t& a, const sxBounds_t& b );

bool		SX_BoundsExpandOutward( const sxBounds_t& inBounds, double margin, sxBounds_t& outBounds );
bool		SX_BoundsTransformOutward( const sxBounds_t& localBounds, const idVec3& origin, const idMat3& axis, sxBounds_t& outBounds );
bool		SX_BoundsFromShapeOutward(
				const sxShape_t& shape,
				const sxHull_t* hulls,
				uint32 hullCap,
				const sxPose_t& shapeToBody,
				const sxPose_t& bodyPose,
				sxBounds_t& outTight );

bool		SX_ComputeSurfaceSpeedBound( const sxVelocity_t& velocity, float surfaceRadius, double& outSpeed );
bool		SX_ComputeFatBounds(
				const sxBounds_t& tightBox,
				double surfaceSpeed,
				double forecastTravel,
				float dt,
				float contactDrop,
				float& outLookAhead,
				sxBounds_t& outFatBox );
sxStatus_t	SX_ChargeAcceptedTravel( float& travelSinceInsert, double acceptedTravel );

// Binary64 slab ray test matching M1-C §4.6 (returns true on hit with enter in [0, tauMax]).
bool		SX_RayBoundsIntersectD(
				const sxBounds_t& box,
				const idVec3& origin,
				const idVec3& dir,
				double tauMax,
				double& outEnter );

double		SX_RayUnboundedMax();

// ============================================================================
// Decoupled Broad-Phase Views & Reconciliation Contracts
// ============================================================================

enum sxBroadMoveOutcome_t : uint32
{
	SX_BROAD_MOVE_FREE_SCALAR = 0U,
	SX_BROAD_MOVE_FREE_CONTAINED = 1U,
	SX_BROAD_MOVE_REBASED = 2U,
	SX_BROAD_MOVE_INSERTED = 3U
};

struct sxBroadBodyView_t
{
	const sxSlotMeta_t*	slotMeta;	// Optional; if non-NULL validates LIVE state and exact generation.
	const uint32*		flags;		// Hot SoA body flags (motion bits 0..2, asleep 3, no-contact 4, ...).
	const uint32*		groups;		// Cold SoA collision group masks.
	uint32				capacity;
	uint32				reserved;
};

struct sxBroadPairDelta_t
{
	sxBodyHandle_t	bodyA;
	sxBodyHandle_t	bodyB;
	uint32			slotA;
	uint32			slotB;
	uint32			present;		// 1 if final predicate holds, 0 if absent/retired.
	uint32			reserved;
};

struct sxBroadCounters_t
{
	uint64	bodiesVisited;
	uint64	boundsReinserted;
	uint64	initialInserts;
	uint64	treeNodeTests;
	uint64	freeMoves;
	uint64	containmentChecks;
	uint64	reconcileBatches;
	uint64	pairsEvaluated;
};

typedef void ( *sxBroadPairVisitFn_t )( void* userData, const sxBroadPairDelta_t& delta );

// ============================================================================
// Binary AVL Dynamic Broad Phase (M1-C)
// ============================================================================

class sxBroadPhase_t
{
public:
						sxBroadPhase_t();
						~sxBroadPhase_t();

						sxBroadPhase_t( const sxBroadPhase_t& ) = delete;
	sxBroadPhase_t&		operator=( const sxBroadPhase_t& ) = delete;

	sxStatus_t			Init( uint32 bodyCap );
	void				Shutdown();
	bool				IsInitialized() const { return initialized; }

	uint32				Capacity() const { return capacity; }
	uint32				LeafCount() const { return header.leafCount; }
	const sxTreeHeader_t& Header() const { return header; }
	const sxTreeNode_t*	Nodes() const { return nodes; }
	uint32				NodeCount() const { return nodeCount; }

	void				ResetStepCounters();
	const sxBroadCounters_t& Counters() const { return counters; }
	void				FoldCountersIntoStats( sxStats_t& stats ) const;

	// Direct tree maintenance (canonical AVL).
	sxStatus_t			InsertLeaf( sxBodyHandle_t body, const sxBounds_t& fatBox );
	sxStatus_t			RemoveLeaf( sxBodyHandle_t body );
	bool				HasLeaf( sxBodyHandle_t body ) const;
	sxStatus_t			GetLeafBounds( sxBodyHandle_t body, sxBounds_t& outBox ) const;

	// Motion-envelope proxy update (free move vs containment vs rebase/teleport).
	sxStatus_t			UpdateBodyBounds(
							sxBodyHandle_t body,
							const sxBounds_t& tightBox,
							double surfaceSpeed,
							double forecastTravel,
							float dt,
							float contactDrop,
							bool forceTeleport,
							float& travelSinceInsert,
							float& lookAhead,
							sxBounds_t& fatBounds,
							sxBroadMoveOutcome_t& outOutcome,
							bool& outNotifyPairs );

	// Post-solve path recertification check (M1-C §4.6).
	sxStatus_t			RecertifyAcceptedPath(
							const sxBounds_t& startTightBox,
							const sxBounds_t& installedFatBox,
							double forecastTravel,
							double acceptedTravel,
							float contactDrop,
							bool& outNeedsRevalidate,
							bool& outEscapedFatBox,
							sxBounds_t& outRequiredBox ) const;

	// Raw spatial queries (ascending body-slot order, zero 512-hit cap, zero partial output on SX_CAPACITY).
	sxStatus_t			QueryBox(
							const sxBounds_t& queryBox,
							sxBodyHandle_t* outHits,
							uint32 outCapacity,
							uint32& outRequired );

	sxStatus_t			QueryRay(
							const idVec3& origin,
							const idVec3& dir,
							double tauMax,
							sxRayHit_t* outHits,
							uint32 outCapacity,
							uint32& outRequired );

	// Pair predicate & incremental reconciliation (M1-C §4.7-§4.8).
	bool				EvaluatePairPredicate( const sxBroadBodyView_t& bodies, uint32 slotA, uint32 slotB ) const;

	void				BeginBatch();
	void				MarkProxyChanged( uint32 slot );
	void				MarkCandidatePair( uint32 slotA, uint32 slotB );
	bool				HasPendingBatchWork() const { return !changedProxies.IsEmpty() || !markedRows.IsEmpty(); }

	sxStatus_t			ReconcilePairs(
							const sxBroadBodyView_t& bodies,
							sxBroadPairVisitFn_t visitFn,
							void* userData );

	// Full diagnostic pair enumeration (queries each live leaf, emits only greater eligible neighbors).
	sxStatus_t			EnumerateAllPairs(
							const sxBroadBodyView_t& bodies,
							sxBroadPairVisitFn_t visitFn,
							void* userData,
							uint64* outPairCount = NULL );

	// Reconstruction from saved fat bounds in ascending body-slot order (M1-C §3.1).
	sxStatus_t			RebuildFromSavedFatBounds(
							const sxBodyHandle_t* handles,
							const sxBounds_t* fatBounds,
							uint32 count );

	// Verification and physical tree fingerprint (diagnostics/tests only; never called inside Step).
	bool				VerifyInvariants( uint32* outMaxHeight = NULL ) const;
	uint64				ComputeTreeFingerprint() const;

private:
	sxStatus_t			InsertLeafCore( sxBodyHandle_t body, const sxBounds_t& fatBox );
	sxStatus_t			RemoveLeafCore( sxBodyHandle_t body );
	uint32				AllocInternalNode();
	void				FreeInternalNode( uint32 nodeIdx );
	void				RefitNode( uint32 nodeIdx );
	uint32				RotateLeft( uint32 z );
	uint32				RotateRight( uint32 z );
	void				RebalanceUp( uint32 startIdx );
	void				QueryBoxIntoHits( const sxBounds_t& queryBox );
	void				ResetEmptyTree();

	sxTreeHeader_t		header;
	sxTreeNode_t*		nodes;
	uint32*				dfsStack;
	double*				rayEnters;

	uint64*				bitmapBacking;
	sxOrderedSet_t*		partnerSets;
	sxOrderedSet_t		changedProxies;
	sxOrderedSet_t		queryHits;
	sxOrderedSet_t		markedRows;

	uint32				capacity;
	uint32				nodeCount;
	uint32				wordsPerSet;
	bool				initialized;

	sxBroadCounters_t	counters;
};

#endif /* !__SINKX_BROAD_H__ */
