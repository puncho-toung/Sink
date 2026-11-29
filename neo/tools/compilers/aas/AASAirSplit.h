// AASAirSplit.h -- M6.5: pure, deterministic bounds-based air split chooser.
#ifndef AAS_AIR_SPLIT_H
#define AAS_AIR_SPLIT_H

#include <cstdint>
#include <cstddef>
#include <cmath>
#include "AASMirror.h"

namespace aasc {

// Source references below are relative to rbdoom-p2b-s1/neo/; re-opened for M6.5.
// M6.5 copy retargeted for the R2 empirical admission limit. The root caller uses
// LeafDegree( leaf ) > AAS_AIR_SPLIT_TRIGGER, then recurse while degree > target.
// These requested immutable constants are the exception to SC6.1's "no globals".
inline constexpr uint32_t AAS_AIR_SPLIT_TRIGGER = 1024;
inline constexpr uint32_t AAS_AIR_SPLIT_TARGET = 512;
inline constexpr float AAS_AIR_SPLIT_GRIDS[4] = { 512.0f, 256.0f, 128.0f, 64.0f };

/*
Derivation and assumptions (map units, compiler float arithmetic):

1. Degree is the cardinality of nonzero neighbour IDs, not portal count:
   tools/compilers/aas/AASReach.cpp:124-158 traverses faces, skips area 0 at
   :131-134, and suppresses an existing reach to the same area at :136-139.
   IDs name other leaves, and multiple portals may name the same neighbour.

2. For each listed grid G, axis a and integer k, consider c = k*G iff
   mins[a]+1 < c < maxs[a]-1 and each child is at least 64 units wide on a.
   The strict margin is tools/compilers/aas/BrushBSP.cpp:1055 (within :1043-1056).
   The original grid is 512 at BrushBSP.cpp:36; finer grids and the 64-unit
   child minimum are M6.5 policy. BrushBSP.cpp:1035-1041 returns before grid
   splitting brush-empty nodes; AirLeaf has no brush-list field, so it cannot
   reproduce that test. This chooser is the later open-air refinement step.

3. Let L = { id != 0 : ANY portal for id has mins[a] < c-0.1f } and
   R = { id != 0 : ANY portal for id has maxs[a] > c+0.1f }.
   d0 = |L|+1 is the lower-coordinate child's degree; d1 = |R|+1 is the upper's.
   Each +1 is exactly one NEW sibling leaf, distinct from every input ID.
   A straddling neighbour counts once in EACH child, even if different portals
   establish its two memberships. For a convex winding, extrema on both sides
   imply crossing. The epsilon comes from BrushBSP.cpp:195, winding->Split.
   These are the specified bounds predictions, not an implementation of winding
   clipping/coplanar ownership. Equality at either threshold is excluded; a
   portal confined to the epsilon band, including one at c, counts in neither.

4. Minimize (max(d0,d1), -G, abs(c-mid), a, c), with
   mid = (mins[a]+maxs[a])*0.5f. Use exact float comparisons, no fuzzy tie test.
   Scan ALL grids: a finer grid can improve the primary score. A plane appearing
   in several grids receives its coarsest grid's priority (including c == 0).
   An accepted score must be strictly below the original degree. Each side
   counts only its first qualifying occurrence of an ID; order changes that
   occurrence but never the sets, counts or selected tuple.

5. LeafDegree costs O(P^2); ChooseAirSplit costs O((C+1)*P^2), for P portals and
   C enumerated planes. Both use O(1) auxiliary space, no scratch or mutation.
   uint64_t holds a candidate count including its sibling; only accepted counts
   below the uint32_t parent degree are written. Coordinate validation bounds
   k to [-4096,4096], so integer enumeration and exact power-of-two planes are safe.

6. All bounds (including solid portals) must be finite, ordered and |x| < 2^18;
   equal bounds are valid. A nonempty portal array must be readable/non-null.
   Intended portals are winding bounds already clipped to the leaf. Bounds
   containment is a caller premise; convexity cannot be established from this mirror.
   Outputs must point to distinct writable objects, not alias input storage.
   Invalid input/null output means false with outputs untouched; LeafDegree uses
   0 for invalid input, indistinguishable from empty. No exception or Status is
   available: SC6.6's frozen uint32_t/bool signatures override TC8's generic
   Status/buffer rule. AASMirror.h is the required local dependency; the only
   standard headers used are the three allowed by TC8.

7. target is deliberately caller policy, not a filter: degree <= target can still
   return a useful split. False means invalid input or no strictly improving
   candidate. The root >1024 gate is external, preserving TC11; this function
   itself does not change any leaf. The caller must stop on false.

8. Strict integer degree descent proves termination when child degrees match
   these predictions, but does NOT guarantee reaching target. Nor does balancing
   degree bisect geometric extent. 3*log2(16384/64) = 24 is a caller depth budget,
   not a theorem of this chooser. With initial extents <=16384, the 64-unit child
   rule alone gives the weaker path bound 3*(16384/64-1) = 765. A caller requiring
   24 must enforce it and handle unresolved leaves. Splitting neighbours later
   may change degrees; this isolated-leaf prediction does not update a BSP graph.
*/

inline uint32_t LeafDegree( const AirLeaf& leaf )
{
	if( leaf.numPortals != 0 && leaf.portals == NULL )
	{
		return 0;
	}
	for( int axis = 0; axis < 3; ++axis )
	{
		if( !std::isfinite( leaf.mins[axis] ) || !std::isfinite( leaf.maxs[axis] ) ||
			std::fabs( leaf.mins[axis] ) >= 262144.0f || std::fabs( leaf.maxs[axis] ) >= 262144.0f ||
			leaf.mins[axis] > leaf.maxs[axis] )
		{
			return 0;
		}
	}
	for( uint32_t i = 0; i < leaf.numPortals; ++i )
	{
		const AirPortal& portal = leaf.portals[i];
		for( int axis = 0; axis < 3; ++axis )
		{
			if( !std::isfinite( portal.mins[axis] ) || !std::isfinite( portal.maxs[axis] ) ||
				std::fabs( portal.mins[axis] ) >= 262144.0f || std::fabs( portal.maxs[axis] ) >= 262144.0f ||
				portal.mins[axis] > portal.maxs[axis] )
			{
				return 0;
			}
		}
	}

	uint32_t degree = 0;
	for( uint32_t i = 0; i < leaf.numPortals; ++i )
	{
		const uint32_t neighbour = leaf.portals[i].neighbour;
		if( neighbour == 0 )
		{
			continue;
		}
		uint32_t j = 0;
		for( ; j < i; ++j )
		{
			if( leaf.portals[j].neighbour == neighbour )
			{
				break;
			}
		}
		if( j == i )
		{
			++degree;
		}
	}
	return degree;
}

inline bool ChooseAirSplit( const AirLeaf& leaf, uint32_t target, int* axis,
						   float* dist, uint32_t* d0, uint32_t* d1 )
{
	( void )target;
	if( axis == NULL || dist == NULL || d0 == NULL || d1 == NULL )
	{
		return false;
	}
	const uint32_t degree = LeafDegree( leaf );
	if( degree == 0 )
	{
		return false;
	}

	uint32_t bestScore = degree;
	uint32_t bestD0 = 0, bestD1 = 0;
	int bestAxis = -1;
	float bestDist = 0.0f, bestGrid = 0.0f, bestOffset = 0.0f;
	for( std::size_t gridIndex = 0; gridIndex < 4; ++gridIndex )
	{
		const float grid = AAS_AIR_SPLIT_GRIDS[gridIndex];
		for( int candidateAxis = 0; candidateAxis < 3; ++candidateAxis )
		{
			const float lo = leaf.mins[candidateAxis];
			const float hi = leaf.maxs[candidateAxis];
			const float mid = ( lo + hi ) * 0.5f;
			const int32_t first = static_cast<int32_t>( std::floor( lo / grid ) ) + 1;
			const int32_t last = static_cast<int32_t>( std::floor( hi / grid ) );
			for( int32_t k = first; k <= last; ++k )
			{
				const float c = static_cast<float>( k ) * grid;
				if( !( lo + 1.0f < c && c < hi - 1.0f ) || c - lo < 64.0f || hi - c < 64.0f )
				{
					continue;
				}

				uint64_t count0 = 1, count1 = 1;
				const float lowThreshold = c - 0.1f;
				const float highThreshold = c + 0.1f;
				for( uint32_t i = 0; i < leaf.numPortals; ++i )
				{
					const AirPortal& portal = leaf.portals[i];
					if( portal.neighbour == 0 )
					{
						continue;
					}
					bool add0 = portal.mins[candidateAxis] < lowThreshold;
					bool add1 = portal.maxs[candidateAxis] > highThreshold;
					for( uint32_t j = 0; j < i && ( add0 || add1 ); ++j )
					{
						const AirPortal& previous = leaf.portals[j];
						if( previous.neighbour == portal.neighbour )
						{
							if( previous.mins[candidateAxis] < lowThreshold )
							{
								add0 = false;
							}
							if( previous.maxs[candidateAxis] > highThreshold )
							{
								add1 = false;
							}
						}
					}
					count0 += add0 ? 1u : 0u;
					count1 += add1 ? 1u : 0u;
				}
				const uint64_t score = count0 > count1 ? count0 : count1;
				if( score >= degree )
				{
					continue;
				}
				const float offset = std::fabs( c - mid );
				if( score < bestScore ||
					( score == bestScore && ( grid > bestGrid ||
					( grid == bestGrid && ( offset < bestOffset ||
					( offset == bestOffset && ( candidateAxis < bestAxis ||
					( candidateAxis == bestAxis && c < bestDist ) ) ) ) ) ) ) )
				{
					bestScore = static_cast<uint32_t>( score );
					bestD0 = static_cast<uint32_t>( count0 );
					bestD1 = static_cast<uint32_t>( count1 );
					bestAxis = candidateAxis;
					bestDist = c;
					bestGrid = grid;
					bestOffset = offset;
				}
			}
		}
	}
	if( bestAxis < 0 )
	{
		return false;
	}
	*axis = bestAxis;
	*dist = bestDist;
	*d0 = bestD0;
	*d1 = bestD1;
	return true;
}

// Optional linear-per-plane implementation for the large standalone model.
// The caller owns two disjoint, zero-initialized arrays indexed by neighbour ID.
// capacity must exceed every nonzero ID. epoch starts at zero; reuse is allowed.
// Scratch mutation is permitted even on false; all four outputs remain untouched.
// A wrapped epoch clears both arrays before reuse. No allocation is performed.
struct AirSplitScratch {
	uint32_t* seen0;
	uint32_t* seen1;
	std::size_t capacity;
	uint32_t epoch;
};

inline uint32_t NextAirSplitEpoch( AirSplitScratch& scratch )
{
	++scratch.epoch;
	if( scratch.epoch == 0 )
	{
		for( std::size_t i = 0; i < scratch.capacity; ++i )
		{
			scratch.seen0[i] = scratch.seen1[i] = 0;
		}
		scratch.epoch = 1;
	}
	return scratch.epoch;
}

inline bool ValidAirSplitStamped( const AirLeaf& leaf, const AirSplitScratch& scratch )
{
	if( scratch.seen0 == NULL || scratch.seen1 == NULL || scratch.seen0 == scratch.seen1 ||
		scratch.capacity == 0 || ( leaf.numPortals != 0 && leaf.portals == NULL ) )
	{
		return false;
	}
	for( int axis = 0; axis < 3; ++axis )
	{
		if( !std::isfinite( leaf.mins[axis] ) || !std::isfinite( leaf.maxs[axis] ) ||
			std::fabs( leaf.mins[axis] ) >= 262144.0f || std::fabs( leaf.maxs[axis] ) >= 262144.0f ||
			leaf.mins[axis] > leaf.maxs[axis] )
		{
			return false;
		}
	}
	for( uint32_t i = 0; i < leaf.numPortals; ++i )
	{
		const AirPortal& portal = leaf.portals[i];
		if( portal.neighbour >= scratch.capacity )
		{
			return false;
		}
		for( int axis = 0; axis < 3; ++axis )
		{
			if( !std::isfinite( portal.mins[axis] ) || !std::isfinite( portal.maxs[axis] ) ||
				std::fabs( portal.mins[axis] ) >= 262144.0f || std::fabs( portal.maxs[axis] ) >= 262144.0f ||
				portal.mins[axis] > portal.maxs[axis] )
			{
				return false;
			}
		}
	}
	return true;
}

inline uint32_t LeafDegreeStamped( const AirLeaf& leaf, AirSplitScratch& scratch )
{
	if( !ValidAirSplitStamped( leaf, scratch ) )
	{
		return 0;
	}
	const uint32_t stamp = NextAirSplitEpoch( scratch );
	uint32_t degree = 0;
	for( uint32_t i = 0; i < leaf.numPortals; ++i )
	{
		const uint32_t id = leaf.portals[i].neighbour;
		if( id != 0 && scratch.seen0[id] != stamp )
		{
			scratch.seen0[id] = stamp;
			++degree;
		}
	}
	return degree;
}

inline bool ChooseAirSplitStamped( const AirLeaf& leaf, uint32_t target,
	AirSplitScratch& scratch, int* axis, float* dist, uint32_t* d0, uint32_t* d1 )
{
	( void )target;
	if( axis == NULL || dist == NULL || d0 == NULL || d1 == NULL )
	{
		return false;
	}
	const uint32_t degree = LeafDegreeStamped( leaf, scratch );
	if( degree == 0 )
	{
		return false;
	}
	uint32_t bestScore = degree, bestD0 = 0, bestD1 = 0;
	int bestAxis = -1;
	float bestDist = 0.0f, bestGrid = 0.0f, bestOffset = 0.0f;
	for( const float grid : AAS_AIR_SPLIT_GRIDS )
	{
		for( int candidateAxis = 0; candidateAxis < 3; ++candidateAxis )
		{
			const float lo = leaf.mins[candidateAxis], hi = leaf.maxs[candidateAxis];
			const float mid = ( lo + hi ) * 0.5f;
			const int32_t first = static_cast<int32_t>( std::floor( lo / grid ) ) + 1;
			const int32_t last = static_cast<int32_t>( std::floor( hi / grid ) );
			for( int32_t k = first; k <= last; ++k )
			{
				const float c = static_cast<float>( k ) * grid;
				if( !( lo + 1.0f < c && c < hi - 1.0f ) || c - lo < 64.0f || hi - c < 64.0f )
				{
					continue;
				}
				const uint32_t stamp = NextAirSplitEpoch( scratch );
				uint64_t count0 = 1, count1 = 1;
				for( uint32_t i = 0; i < leaf.numPortals; ++i )
				{
					const AirPortal& portal = leaf.portals[i];
					const uint32_t id = portal.neighbour;
					if( id == 0 )
					{
						continue;
					}
					if( portal.mins[candidateAxis] < c - 0.1f && scratch.seen0[id] != stamp )
					{
						scratch.seen0[id] = stamp;
						++count0;
					}
					if( portal.maxs[candidateAxis] > c + 0.1f && scratch.seen1[id] != stamp )
					{
						scratch.seen1[id] = stamp;
						++count1;
					}
				}
				const uint64_t score = count0 > count1 ? count0 : count1;
				if( score >= degree )
				{
					continue;
				}
				const float offset = std::fabs( c - mid );
				if( score < bestScore ||
					( score == bestScore && ( grid > bestGrid ||
					( grid == bestGrid && ( offset < bestOffset ||
					( offset == bestOffset && ( candidateAxis < bestAxis ||
					( candidateAxis == bestAxis && c < bestDist ) ) ) ) ) ) ) )
				{
					bestScore = static_cast<uint32_t>( score );
					bestD0 = static_cast<uint32_t>( count0 );
					bestD1 = static_cast<uint32_t>( count1 );
					bestAxis = candidateAxis;
					bestDist = c;
					bestGrid = grid;
					bestOffset = offset;
				}
			}
		}
	}
	if( bestAxis < 0 )
	{
		return false;
	}
	*axis = bestAxis;
	*dist = bestDist;
	*d0 = bestD0;
	*d1 = bestD1;
	return true;
}

} // namespace aasc

#endif
