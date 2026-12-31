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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include <cmath>
#include <cfloat>
#include <algorithm>
#include <vector>
#include "Game_local.h"
#include "FluidGrid_local.h"
#include "FluidContainer.h"
#include "Destructible.h"
#include "physics/Physics_SJRagdoll.h"

// ---------------------------------------------------------------------------
// Connected Water Body Reconciliation (FS13-FS14)
// ---------------------------------------------------------------------------
namespace
{
struct sjPrevBodyMeta_t
{
	uint32_t	bodyId;
	uint32_t	generation;
	int64_t		cellVolumeQ;
};

uint64_t SJ_MakeCanonicalSpanKey( int tx, int ty, int colIdx, int spanIdx )
{
	const uint64_t ux = uint64_t( uint32_t( tx + 0x80000 ) ) & 0xFFFFFull;
	const uint64_t uy = uint64_t( uint32_t( ty + 0x80000 ) ) & 0xFFFFFull;
	const uint64_t uc = uint64_t( colIdx & 0xFF );
	const uint64_t us = uint64_t( spanIdx & 0xF );
	return ( uy << 32 ) | ( ux << 12 ) | ( uc << 4 ) | us;
}
} // namespace

void SJ_ReconcileConnectedBodies( sjFluidSimState_t* sim )
{
	sim->bodiesDirty = false;
	sim->bodyVolumesDirty = false;
	SJ_EnsureTileDamSlices( sim );

	// Save previous body metadata per element
	idList<sjPrevBodyMeta_t> prevMeta[SJ_NUM_LIQUID_ELEMS];
	for( int i = 0; i < sim->bodies.Num(); ++i )
	{
		const sjFluidBodyInfo_t& b = sim->bodies[i];
		if( b.element >= 0 && b.element < SJ_NUM_LIQUID_ELEMS )
		{
			sjPrevBodyMeta_t m;
			m.bodyId = b.bodyId;
			m.generation = b.generation;
			m.cellVolumeQ = b.cellVolumeQ;
			prevMeta[b.element].Append( m );
		}
	}

	auto findPrevMeta = [&]( sjFluidElement_t e, uint32_t bid, uint32_t fallbackGen, uint32_t& outGen, int64_t& outPrevVol )
	{
		const idList<sjPrevBodyMeta_t>& list = prevMeta[e];
		int lo = 0;
		int hi = list.Num();
		while( lo < hi )
		{
			const int mid = lo + ( ( hi - lo ) >> 1 );
			if( list[mid].bodyId < bid )
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid;
			}
		}
		if( lo < list.Num() && list[lo].bodyId == bid )
		{
			outGen = list[lo].generation;
			outPrevVol = list[lo].cellVolumeQ;
			return;
		}
		outGen = ( fallbackGen > 0u ) ? fallbackGen : 1u;
		outPrevVol = 0;
	};

	struct mergedRedirect_t
	{
		sjFluidElement_t	elem;
		uint32_t			fromId;
		uint32_t			toId;
		uint32_t			toGen;
	};
	std::vector<mergedRedirect_t> mergedRedirects;

	idList<sjFluidBodyInfo_t> nextBodies;

	// NP-2: Collect all 5 elements' wet nodes in a single pass over sim->tiles into persistent scratch buffers.
	for( int eInt = 0; eInt < SJ_NUM_LIQUID_ELEMS; ++eInt )
	{
		sim->scratchElemNodes[eInt].clear();
	}
	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		sjFluidTile_t* t = sim->tiles[ti];
		uint8_t elemMask = 0u;
		t->cachedTileBodyVolValid = false;
		for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
		{
			sjFluidColumn_t& col = t->cols[colIdx];
			if( col.numSpans == 0 )
			{
				continue;
			}
			const int lx = colIdx & 15;
			const int ly = colIdx >> 4;
			const int cx = t->tileX * SJ_FLUID_TILE_DIM + lx;
			const int cy = t->tileY * SJ_FLUID_TILE_DIM + ly;
			for( int si = 0; si < col.numSpans; ++si )
			{
				sjFluidSpan_t& sp = col.spans[si];
				if( sp.liquidQ[SJ_ELEM_BLOOD] <= 0 )
				{
					sp.bloodSourceDist = 255;
				}
				const uint64_t canonKey = SJ_MakeCanonicalSpanKey( t->tileX, t->tileY, colIdx, si );
				for( int eInt = 0; eInt < SJ_NUM_LIQUID_ELEMS; ++eInt )
				{
					if( sp.liquidQ[eInt] <= 0 )
					{
						sp.bodyId[eInt] = 0u;
						sp.bodyGen[eInt] = 0u;
						continue;
					}
					elemMask |= static_cast<uint8_t>( 1u << eInt );
					sjBodyNode_t nd;
					nd.canonKey = canonKey;
					nd.tile = t;
					nd.cx = cx;
					nd.cy = cy;
					nd.colIdx = colIdx;
					nd.spanIdx = si;
					nd.span = &sp;
					nd.volQ = sp.liquidQ[eInt];
					nd.oldBodyId = sp.bodyId[eInt];
					nd.oldBodyGen = sp.bodyGen[eInt];
					nd.compIdx = -1;
					sim->scratchElemNodes[eInt].push_back( nd );
				}
			}
		}
		t->presentElemMask = elemMask;
	}

	for( int eInt = 0; eInt < SJ_NUM_LIQUID_ELEMS; ++eInt )
	{
		const sjFluidElement_t elem = static_cast<sjFluidElement_t>( eInt );
		std::vector<sjBodyNode_t>& nodes = sim->scratchElemNodes[eInt];
		const int numNodes = int( nodes.size() );
		if( numNodes == 0 )
		{
			continue;
		}

		// Sort nodes deterministically by canonical key
		std::sort( nodes.begin(), nodes.end(), []( const sjBodyNode_t& a, const sjBodyNode_t& b )
		{
			return a.canonKey < b.canonKey;
		} );

		// Build spatial hash for O(1) neighbor lookup among wet nodes of this element (persistent scratch)
		int hCap = 64;
		while( hCap < numNodes * 2 )
		{
			hCap <<= 1;
		}
		const uint32_t hMask = uint32_t( hCap - 1 );
		std::vector<int>& hSlots = sim->scratchBodyHashSlots;
		hSlots.assign( size_t( hCap ), -1 );
		for( int i = 0; i < numNodes; ++i )
		{
			uint32_t h = ( SJ_HashTileCoords( nodes[i].cx, nodes[i].cy ) ^ uint32_t( nodes[i].spanIdx * 2654435761u ) ) & hMask;
			while( hSlots[h] >= 0 )
			{
				h = ( h + 1u ) & hMask;
			}
			hSlots[h] = i;
		}

		auto findNodeIdx = [&]( int cx, int cy, int spanIdx ) -> int
		{
			uint32_t h = ( SJ_HashTileCoords( cx, cy ) ^ uint32_t( spanIdx * 2654435761u ) ) & hMask;
			while( hSlots[h] >= 0 )
			{
				const int ni = hSlots[h];
				if( nodes[ni].cx == cx && nodes[ni].cy == cy && nodes[ni].spanIdx == spanIdx )
				{
					return ni;
				}
				h = ( h + 1u ) & hMask;
			}
			return -1;
		};

		// BFS connected components
		struct compData_t
		{
			int64_t				totalVolQ		= 0;
			uint64_t			minCanonKey		= UINT64_MAX;
			int					firstNode		= 0;
			int					nodeCount		= 0;
			int					activeNodes		= 0;
			double				sumSurfaceZ		= 0.0;
			idBounds			bounds;
			uint32_t			assignedId		= 0u;
			uint32_t			assignedGen		= 0u;
			bool				hasMultipleOld	= false;
		};
		std::vector<compData_t> comps;
		std::vector<int>& bfsQueue = sim->scratchBfsQueue;
		if( bfsQueue.capacity() < 256 )
		{
			bfsQueue.reserve( 256 );
		}

		static const int kDx[4] = { 1, -1, 0, 0 };
		static const int kDy[4] = { 0, 0, 1, -1 };

		for( int i = 0; i < numNodes; ++i )
		{
			if( nodes[i].compIdx >= 0 )
			{
				continue;
			}
			const int cIdx = int( comps.size() );
			compData_t comp;
			comp.bounds.Clear();
			comp.firstNode = i;
			comp.minCanonKey = nodes[i].canonKey;

			nodes[i].compIdx = cIdx;
			bfsQueue.clear();
			bfsQueue.push_back( i );
			size_t qHead = 0;

			uint32_t firstOldId = 0u;
			while( qHead < bfsQueue.size() )
			{
				const int uIdx = bfsQueue[qHead++];
				const sjBodyNode_t& u = nodes[uIdx];
				comp.totalVolQ += u.volQ;
				comp.nodeCount++;
				if( !u.tile->sleeping )
				{
					comp.activeNodes++;
				}
				const float surfZ = u.span->SurfaceZ();
				comp.sumSurfaceZ += double( surfZ );
				const float wx0 = float( u.cx ) * SJ_FLUID_CELL_SIZE;
				const float wy0 = float( u.cy ) * SJ_FLUID_CELL_SIZE;
				comp.bounds.AddBounds( idBounds( idVec3( wx0, wy0, u.span->CrustTopZ() ), idVec3( wx0 + SJ_FLUID_CELL_SIZE, wy0 + SJ_FLUID_CELL_SIZE, surfZ ) ) );
				if( u.canonKey < comp.minCanonKey )
				{
					comp.minCanonKey = u.canonKey;
				}
				if( u.oldBodyId != 0u )
				{
					if( firstOldId == 0u )
					{
						firstOldId = u.oldBodyId;
					}
					else if( firstOldId != u.oldBodyId )
					{
						comp.hasMultipleOld = true;
					}
				}

				for( int d = 0; d < 4; ++d )
				{
					const int nx = u.cx + kDx[d];
					const int ny = u.cy + kDy[d];
					sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, nx, ny );
					if( ncol == NULL )
					{
						continue;
					}
					for( int nsi = 0; nsi < ncol->numSpans; ++nsi )
					{
						sjFluidSpan_t& nsp = ncol->spans[nsi];
						if( nsp.liquidQ[eInt] <= 0 )
						{
							continue;
						}
						const float ovBot = Max( u.span->CrustTopZ(), nsp.CrustTopZ() );
						const float ovCeil = Min( u.span->ceilingZ, nsp.ceilingZ );
						if( ovCeil <= ovBot + 0.5f )
						{
							continue;
						}
						const float wettedTop = Min( Max( u.span->SurfaceZ(), nsp.SurfaceZ() ), ovCeil );
						float dummySill = ovBot;
						if( SJ_EvaluateFaceObstruction( sim, u.cx, u.cy, nx, ny, ovBot, wettedTop, dummySill, u.span, &nsp, d, u.tile, true ) )
						{
							continue;
						}
						const int vIdx = findNodeIdx( nx, ny, nsi );
						if( vIdx >= 0 && nodes[vIdx].compIdx < 0 )
						{
							nodes[vIdx].compIdx = cIdx;
							bfsQueue.push_back( vIdx );
						}
					}
				}
			}
			comps.push_back( comp );
		}

		// NP-2: O(1) hashed (oldId, compIdx) accumulation & O(1) distinctOldIds + per-oldId contrib linked list
		struct oldBodyContrib_t
		{
			uint32_t	oldId;
			int			compIdx;
			int64_t		volQ;
			uint32_t	oldGen;
			int			nextForOld;
		};
		std::vector<oldBodyContrib_t> contribs;
		std::vector<uint32_t> distinctOldIds;
		std::vector<int> oldFirstContrib;

		int contribHashCap = 64;
		uint32_t contribHashMask = uint32_t( contribHashCap - 1 );
		std::vector<int> contribHashSlots( size_t( contribHashCap ), -1 );

		auto hashContribKey = []( uint32_t oid, int cIdx ) -> uint32_t
		{
			uint64_t k = ( uint64_t( oid ) << 32 ) ^ uint64_t( uint32_t( cIdx ) );
			k ^= k >> 33;
			k *= 0xff51afd7ed558ccdull;
			k ^= k >> 33;
			return uint32_t( k );
		};

		int oldHashCap = 64;
		uint32_t oldHashMask = uint32_t( oldHashCap - 1 );
		std::vector<int> oldHashSlots( size_t( oldHashCap ), -1 );

		auto hashOldId = []( uint32_t oid ) -> uint32_t
		{
			uint32_t h = oid * 2654435761u;
			h ^= h >> 16;
			return h;
		};

		auto findOrInsertOldIdx = [&]( uint32_t oid ) -> int
		{
			if( int( distinctOldIds.size() + 1 ) * 2 > oldHashCap )
			{
				oldHashCap <<= 1;
				oldHashMask = uint32_t( oldHashCap - 1 );
				oldHashSlots.assign( size_t( oldHashCap ), -1 );
				for( int oi = 0; oi < int( distinctOldIds.size() ); ++oi )
				{
					uint32_t slot = hashOldId( distinctOldIds[oi] ) & oldHashMask;
					while( oldHashSlots[slot] >= 0 )
					{
						slot = ( slot + 1u ) & oldHashMask;
					}
					oldHashSlots[slot] = oi;
				}
			}
			uint32_t slot = hashOldId( oid ) & oldHashMask;
			while( oldHashSlots[slot] >= 0 )
			{
				const int oi = oldHashSlots[slot];
				if( distinctOldIds[oi] == oid )
				{
					return oi;
				}
				slot = ( slot + 1u ) & oldHashMask;
			}
			const int newOi = int( distinctOldIds.size() );
			distinctOldIds.push_back( oid );
			oldFirstContrib.push_back( -1 );
			oldHashSlots[slot] = newOi;
			return newOi;
		};

		for( int i = 0; i < numNodes; ++i )
		{
			const uint32_t oid = nodes[i].oldBodyId;
			if( oid == 0u )
			{
				continue;
			}
			const int cIdx = nodes[i].compIdx;
			if( int( contribs.size() + 1 ) * 2 > contribHashCap )
			{
				contribHashCap <<= 1;
				contribHashMask = uint32_t( contribHashCap - 1 );
				contribHashSlots.assign( size_t( contribHashCap ), -1 );
				for( int ci = 0; ci < int( contribs.size() ); ++ci )
				{
					uint32_t slot = hashContribKey( contribs[ci].oldId, contribs[ci].compIdx ) & contribHashMask;
					while( contribHashSlots[slot] >= 0 )
					{
						slot = ( slot + 1u ) & contribHashMask;
					}
					contribHashSlots[slot] = ci;
				}
			}
			uint32_t slot = hashContribKey( oid, cIdx ) & contribHashMask;
			int foundK = -1;
			while( contribHashSlots[slot] >= 0 )
			{
				const int k = contribHashSlots[slot];
				if( contribs[k].oldId == oid && contribs[k].compIdx == cIdx )
				{
					foundK = k;
					break;
				}
				slot = ( slot + 1u ) & contribHashMask;
			}
			if( foundK >= 0 )
			{
				contribs[foundK].volQ += nodes[i].volQ;
			}
			else
			{
				const int oi = findOrInsertOldIdx( oid );
				const int newK = int( contribs.size() );
				oldBodyContrib_t c;
				c.oldId = oid;
				c.compIdx = cIdx;
				c.volQ = nodes[i].volQ;
				c.oldGen = nodes[i].oldBodyGen;
				c.nextForOld = oldFirstContrib[oi];
				oldFirstContrib[oi] = newK;
				contribs.push_back( c );
				contribHashSlots[slot] = newK;
			}
		}

		struct eligibleInherit_t
		{
			size_t		oldIdx;
			uint32_t	oldId;
			uint32_t	oldGen;
			int64_t		prevTotalVolQ;
			int64_t		contribVolQ;
			bool		wasSplit;
		};
		std::vector<std::vector<eligibleInherit_t>> compEligible( comps.size() );
		std::vector<bool> oldClaimed( distinctOldIds.size(), false );
		std::vector<bool> compDone( comps.size(), false );
		struct tentativeMerge_t
		{
			size_t		fromOldIdx;
			uint32_t	fromId;
			uint32_t	toId;
			uint32_t	toGen;
		};
		std::vector<tentativeMerge_t> elemMerges;

		// R2-m2: Iterate so if a parent bodyId loses a multi-parent merge tie-break,
		// its remaining pure split child component(s) can still inherit that parent bodyId.
		for( ;; )
		{
			for( size_t ci = 0; ci < comps.size(); ++ci )
			{
				if( !compDone[ci] )
				{
					compEligible[ci].clear();
				}
			}

			for( size_t oi = 0; oi < distinctOldIds.size(); ++oi )
			{
				if( oldClaimed[oi] )
				{
					continue;
				}
				const uint32_t oid = distinctOldIds[oi];
				int bestComp = -1;
				int64_t bestContrib = -1;
				uint32_t bestOldGen = 1u;
				int appearCount = 0;

				for( int k = oldFirstContrib[oi]; k >= 0; k = contribs[k].nextForOld )
				{
					appearCount++;
					const int ci = contribs[k].compIdx;
					if( compDone[ci] )
					{
						continue;
					}
					const int64_t cv = contribs[k].volQ;
					const int64_t compVol = comps[ci].totalVolQ;
					const int64_t bestCompVol = ( bestComp >= 0 ) ? comps[bestComp].totalVolQ : -1;
					if( bestComp < 0 || compVol > bestCompVol ||
						( compVol == bestCompVol && ( cv > bestContrib || ( cv == bestContrib && comps[ci].minCanonKey < comps[bestComp].minCanonKey ) ) ) )
					{
						bestComp = ci;
						bestContrib = cv;
						bestOldGen = contribs[k].oldGen;
					}
				}

				if( bestComp >= 0 )
				{
					uint32_t prevGen = 1u;
					int64_t prevVol = 0;
					findPrevMeta( elem, oid, bestOldGen, prevGen, prevVol );

					eligibleInherit_t inh;
					inh.oldIdx = oi;
					inh.oldId = oid;
					inh.oldGen = prevGen;
					inh.prevTotalVolQ = ( prevVol > 0 ) ? prevVol : bestContrib;
					inh.contribVolQ = bestContrib;
					inh.wasSplit = ( appearCount > 1 );
					compEligible[bestComp].push_back( inh );
				}
			}

			bool progress = false;
			for( size_t ci = 0; ci < comps.size(); ++ci )
			{
				if( compDone[ci] || compEligible[ci].empty() )
				{
					continue;
				}
				compData_t& c = comps[ci];
				const std::vector<eligibleInherit_t>& elig = compEligible[ci];
				size_t win = 0;
				if( elig.size() > 1 )
				{
					for( size_t j = 1; j < elig.size(); ++j )
					{
						if( elig[j].prevTotalVolQ > elig[win].prevTotalVolQ ||
							( elig[j].prevTotalVolQ == elig[win].prevTotalVolQ && elig[j].oldId < elig[win].oldId ) )
						{
							win = j;
						}
					}
					c.assignedGen = elig[win].oldGen + 1u;
				}
				else
				{
					const bool changedTopology = elig[0].wasSplit || c.hasMultipleOld;
					c.assignedGen = changedTopology ? ( elig[0].oldGen + 1u ) : elig[0].oldGen;
				}
				c.assignedId = elig[win].oldId;
				compDone[ci] = true;
				oldClaimed[elig[win].oldIdx] = true;
				progress = true;

				for( size_t j = 0; j < elig.size(); ++j )
				{
					if( j != win )
					{
						elemMerges.push_back( { elig[j].oldIdx, elig[j].oldId, c.assignedId, c.assignedGen } );
					}
				}
			}
			if( !progress )
			{
				break;
			}
		}

		// Record true merges (lost merge tie-break and NOT claimed by a split child) for stream remapping
		for( size_t mi = 0; mi < elemMerges.size(); ++mi )
		{
			if( !oldClaimed[elemMerges[mi].fromOldIdx] )
			{
				mergedRedirects.push_back( { elem, elemMerges[mi].fromId, elemMerges[mi].toId, elemMerges[mi].toGen } );
			}
		}

		// Assign final (bodyId, bodyGen) to any remaining newly formed components and emit nextBodies
		for( size_t ci = 0; ci < comps.size(); ++ci )
		{
			compData_t& c = comps[ci];
			if( !compDone[ci] )
			{
				c.assignedId = sim->nextBodyId++;
				c.assignedGen = 1u;
			}

			if( c.assignedId >= sim->nextBodyId )
			{
				sim->nextBodyId = c.assignedId + 1u;
			}

			sjFluidBodyInfo_t info;
			info.bodyId = c.assignedId;
			info.generation = c.assignedGen;
			info.element = elem;
			info.cellVolumeQ = c.totalVolQ;
			info.streamInFlightQ = 0;
			info.totalVolumeQ = c.totalVolQ;
			info.cellCount = c.nodeCount;
			info.activeCellCount = c.activeNodes;
			info.meanSurfaceZ = ( c.nodeCount > 0 ) ? float( c.sumSurfaceZ / double( c.nodeCount ) ) : 0.0f;
			info.worldBounds = c.bounds;
			nextBodies.Append( info );
		}

		// Write assigned (bodyId, bodyGen) back onto spans
		for( int i = 0; i < numNodes; ++i )
		{
			const compData_t& c = comps[nodes[i].compIdx];
			nodes[i].span->bodyId[eInt] = c.assignedId;
			nodes[i].span->bodyGen[eInt] = c.assignedGen;
		}
	}

	// R2-m3: Remap in-flight streams whose bodyId merged into a winning bodyId
	if( !mergedRedirects.empty() )
	{
		for( int si = 0; si < sim->streams.Num(); ++si )
		{
			sjFluidStream_t& st = sim->streams[si];
			if( st.volumeQ <= 0 || st.bodyId == 0u )
			{
				continue;
			}
			for( int hop = 0; hop < 8; ++hop )
			{
				bool remapped = false;
				for( size_t mi = 0; mi < mergedRedirects.size(); ++mi )
				{
					if( mergedRedirects[mi].elem == st.element && mergedRedirects[mi].fromId == st.bodyId )
					{
						st.bodyId = mergedRedirects[mi].toId;
						st.bodyGen = mergedRedirects[mi].toGen;
						remapped = true;
						break;
					}
				}
				if( !remapped )
				{
					break;
				}
			}
		}
	}

	// Accumulate in-flight stream volumes into body totals
	for( int si = 0; si < sim->streams.Num(); ++si )
	{
		const sjFluidStream_t& st = sim->streams[si];
		if( st.volumeQ <= 0 || st.bodyId == 0u )
		{
			continue;
		}
		int foundIdx = -1;
		for( int bi = 0; bi < nextBodies.Num(); ++bi )
		{
			if( nextBodies[bi].bodyId == st.bodyId && nextBodies[bi].element == st.element )
			{
				foundIdx = bi;
				break;
			}
		}
		if( foundIdx >= 0 )
		{
			nextBodies[foundIdx].streamInFlightQ += st.volumeQ;
			nextBodies[foundIdx].totalVolumeQ += st.volumeQ;
		}
		else
		{
			sjFluidBodyInfo_t info;
			info.bodyId = st.bodyId;
			info.generation = ( st.bodyGen > 0u ) ? st.bodyGen : 1u;
			info.element = st.element;
			info.cellVolumeQ = 0;
			info.streamInFlightQ = st.volumeQ;
			info.totalVolumeQ = st.volumeQ;
			info.cellCount = 0;
			info.activeCellCount = 0;
			info.meanSurfaceZ = st.currentPos.z;
			info.worldBounds = idBounds( st.currentPos, st.currentPos );
			nextBodies.Append( info );
		}
	}

	// Sort nextBodies by ascending bodyId (and element) for deterministic queries
	std::sort( nextBodies.Ptr(), nextBodies.Ptr() + nextBodies.Num(), []( const sjFluidBodyInfo_t& a, const sjFluidBodyInfo_t& b )
	{
		if( a.bodyId != b.bodyId )
		{
			return a.bodyId < b.bodyId;
		}
		return a.element < b.element;
	} );

	sim->bodies = nextBodies;
}

// Recompute just streamInFlightQ and cellVolumeQ without full BFS when topology didn't change
void SJ_RefreshBodyVolumesOnly( sjFluidSimState_t* sim )
{
	if( sim->bodiesDirty )
	{
		SJ_ReconcileConnectedBodies( sim );
		return;
	}
	sim->bodyVolumesDirty = false;
	for( int bi = 0; bi < sim->bodies.Num(); ++bi )
	{
		sim->bodies[bi].cellVolumeQ = 0;
		sim->bodies[bi].streamInFlightQ = 0;
		sim->bodies[bi].totalVolumeQ = 0;
		sim->bodies[bi].cellCount = 0;
		sim->bodies[bi].activeCellCount = 0;
		sim->bodies[bi].meanSurfaceZ = 0.0f;
		sim->bodies[bi].worldBounds.Clear();
	}

	auto findBodyIdx = [&]( uint32_t bid, sjFluidElement_t elem ) -> int
	{
		const int n = sim->bodies.Num();
		if( n <= 0 )
		{
			return -1;
		}
		int lo = 0;
		int hi = n;
		while( lo < hi )
		{
			const int mid = lo + ( ( hi - lo ) >> 1 );
			if( sim->bodies[mid].bodyId < bid )
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid;
			}
		}
		while( lo < n && sim->bodies[lo].bodyId == bid )
		{
			if( sim->bodies[lo].element == elem )
			{
				return lo;
			}
			++lo;
		}
		return -1;
	};

	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		sjFluidTile_t* t = sim->tiles[ti];
		if( t->sleeping && t->cachedTileBodyVolValid && t->cachedTileBodyVolStamp == t->visualStamp )
		{
			for( size_t k = 0; k < t->cachedTileBodyVols.size(); ++k )
			{
				const sjTileBodyVolEntry_t& te = t->cachedTileBodyVols[k];
				const int bi = findBodyIdx( te.bodyId, static_cast<sjFluidElement_t>( te.elem ) );
				if( bi >= 0 )
				{
					sjFluidBodyInfo_t& b = sim->bodies[bi];
					b.cellVolumeQ += te.volQ;
					b.totalVolumeQ += te.volQ;
					b.cellCount += te.cellCount;
					b.meanSurfaceZ += float( te.sumSurfZ );
					if( !te.bounds.IsCleared() )
					{
						b.worldBounds.AddBounds( te.bounds );
					}
				}
			}
			continue;
		}

		const bool buildSleepCache = t->sleeping;
		if( buildSleepCache )
		{
			t->cachedTileBodyVols.clear();
		}
		uint8_t tileElemMask = 0u;

		for( int colIdx = 0; colIdx < SJ_FLUID_TILE_COLS; ++colIdx )
		{
			const sjFluidColumn_t& col = t->cols[colIdx];
			if( col.numSpans == 0 )
			{
				continue;
			}
			const int cx = t->tileX * SJ_FLUID_TILE_DIM + ( colIdx & 15 );
			const int cy = t->tileY * SJ_FLUID_TILE_DIM + ( colIdx >> 4 );
			const float wx0 = float( cx ) * SJ_FLUID_CELL_SIZE;
			const float wy0 = float( cy ) * SJ_FLUID_CELL_SIZE;
			for( int si = 0; si < col.numSpans; ++si )
			{
				const sjFluidSpan_t& sp = col.spans[si];
				const float surfZ = sp.SurfaceZ();
				const float crustZ = sp.CrustTopZ();
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					if( sp.liquidQ[e] > 0 && sp.bodyId[e] > 0u )
					{
						tileElemMask |= static_cast<uint8_t>( 1u << e );
						const idBounds cellB( idVec3( wx0, wy0, crustZ ), idVec3( wx0 + SJ_FLUID_CELL_SIZE, wy0 + SJ_FLUID_CELL_SIZE, surfZ ) );
						const int bi = findBodyIdx( sp.bodyId[e], static_cast<sjFluidElement_t>( e ) );
						if( bi >= 0 )
						{
							sjFluidBodyInfo_t& b = sim->bodies[bi];
							b.cellVolumeQ += sp.liquidQ[e];
							b.totalVolumeQ += sp.liquidQ[e];
							b.cellCount++;
							if( !t->sleeping )
							{
								b.activeCellCount++;
							}
							b.meanSurfaceZ += surfZ;
							b.worldBounds.AddBounds( cellB );
						}
						if( buildSleepCache )
						{
							bool foundCache = false;
							for( size_t k = 0; k < t->cachedTileBodyVols.size(); ++k )
							{
								sjTileBodyVolEntry_t& te = t->cachedTileBodyVols[k];
								if( te.bodyId == sp.bodyId[e] && te.elem == uint8_t( e ) )
								{
									te.volQ += sp.liquidQ[e];
									te.cellCount++;
									te.sumSurfZ += double( surfZ );
									te.bounds.AddBounds( cellB );
									foundCache = true;
									break;
								}
							}
							if( !foundCache )
							{
								sjTileBodyVolEntry_t te;
								te.bodyId = sp.bodyId[e];
								te.elem = uint8_t( e );
								te.volQ = sp.liquidQ[e];
								te.cellCount = 1;
								te.sumSurfZ = double( surfZ );
								te.bounds = cellB;
								t->cachedTileBodyVols.push_back( te );
							}
						}
					}
				}
			}
		}
		t->presentElemMask = tileElemMask;
		if( buildSleepCache )
		{
			t->cachedTileBodyVolStamp = t->visualStamp;
			t->cachedTileBodyVolValid = true;
		}
		else
		{
			t->cachedTileBodyVolValid = false;
		}
	}

	for( int bi = 0; bi < sim->bodies.Num(); ++bi )
	{
		if( sim->bodies[bi].cellCount > 0 )
		{
			sim->bodies[bi].meanSurfaceZ /= float( sim->bodies[bi].cellCount );
		}
	}

	for( int si = 0; si < sim->streams.Num(); ++si )
	{
		const sjFluidStream_t& st = sim->streams[si];
		if( st.volumeQ <= 0 || st.bodyId == 0u )
		{
			continue;
		}
		const int bi = findBodyIdx( st.bodyId, st.element );
		if( bi >= 0 )
		{
			sim->bodies[bi].streamInFlightQ += st.volumeQ;
			sim->bodies[bi].totalVolumeQ += st.volumeQ;
		}
	}
}

namespace
{
ID_INLINE bool SJ_IsFiniteVec3( const idVec3& v )
{
	return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
}

ID_INLINE bool SJ_IsFiniteMat3( const idMat3& m )
{
	return SJ_IsFiniteVec3( m[0] ) && SJ_IsFiniteVec3( m[1] ) && SJ_IsFiniteVec3( m[2] );
}

ID_INLINE bool SJ_BoundsOverlapAnyFluidTile( sjFluidSimState_t* sim, const idBounds& b, float haloU )
{
	if( sim == NULL || b.IsCleared() || sim->tiles.Num() == 0 )
	{
		return false;
	}
	const int minTx = SJ_FloorDiv16( SJ_FloorCell( b[0].x - haloU ) );
	const int maxTx = SJ_FloorDiv16( SJ_FloorCell( b[1].x + haloU ) );
	const int minTy = SJ_FloorDiv16( SJ_FloorCell( b[0].y - haloU ) );
	const int maxTy = SJ_FloorDiv16( SJ_FloorCell( b[1].y + haloU ) );
	if( ( maxTx - minTx ) > 32 || ( maxTy - minTy ) > 32 )
	{
		return true;
	}
	for( int ty = minTy; ty <= maxTy; ++ty )
	{
		for( int tx = minTx; tx <= maxTx; ++tx )
		{
			if( SJ_FindTile( sim, tx, ty ) != NULL )
			{
				return true;
			}
		}
	}
	return false;
}

void SJ_EvalDisplacerCellFootprint(
	const sjFluidDisplacer_t& disp,
	int cx,
	int cy,
	float& outAreaU2,
	float& outZBot,
	float& outZTop )
{
	outAreaU2 = 0.0f;
	outZBot = 0.0f;
	outZTop = 0.0f;

	const float x0 = float( cx ) * SJ_FLUID_CELL_SIZE;
	const float x1 = x0 + SJ_FLUID_CELL_SIZE;
	const float y0 = float( cy ) * SJ_FLUID_CELL_SIZE;
	const float y1 = y0 + SJ_FLUID_CELL_SIZE;

	if( disp.worldBounds[1].x <= x0 + 0.05f || disp.worldBounds[0].x >= x1 - 0.05f ||
		disp.worldBounds[1].y <= y0 + 0.05f || disp.worldBounds[0].y >= y1 - 0.05f )
	{
		return;
	}

	constexpr float kMaxCellBlockedArea = 0.82f * ( SJ_FLUID_CELL_SIZE * SJ_FLUID_CELL_SIZE );
	if( disp.isActor ||
		disp.halfExtents.x <= 0.0f || disp.halfExtents.y <= 0.0f || disp.halfExtents.z <= 0.0f ||
		disp.axis.IsIdentity( 1.0e-3f ) )
	{
		const float ovX = Min( disp.worldBounds[1].x, x1 ) - Max( disp.worldBounds[0].x, x0 );
		const float ovY = Min( disp.worldBounds[1].y, y1 ) - Max( disp.worldBounds[0].y, y0 );
		if( ovX <= 0.05f || ovY <= 0.05f )
		{
			return;
		}
		outAreaU2 = idMath::ClampFloat( 0.0f, kMaxCellBlockedArea, ovX * ovY * disp.volumeScale );
		outZBot = disp.worldBounds[0].z;
		outZTop = disp.worldBounds[1].z;
		return;
	}

	// 4x4 sub-column (4u pitch) exact 3D OBB vertical line intersection for arbitrary 3D orientations.
	// Averaging zLo/zHi across hit sub-columns preserves the exact 3D volume integral sum(16 * (zHi - zLo))
	// on pitched/rolled OBBs without inflating tilted slabs to their full vertical AABB envelope.
	int hitCount = 0;
	float sumZBot = 0.0f;
	float sumZTop = 0.0f;
	for( int sy = 0; sy < 4; ++sy )
	{
		const float py = y0 + ( float( sy ) + 0.5f ) * 4.0f;
		const float dy = py - disp.origin.y;
		for( int sx = 0; sx < 4; ++sx )
		{
			const float px = x0 + ( float( sx ) + 0.5f ) * 4.0f;
			const float dx = px - disp.origin.x;

			float zLo = -1.0e30f;
			float zHi = 1.0e30f;
			bool hit = true;
			for( int k = 0; k < 3; ++k )
			{
				const idVec3& ax = disp.axis[k];
				const float xyProj = dx * ax.x + dy * ax.y;
				const float hExt = disp.halfExtents[k];
				if( idMath::Fabs( ax.z ) <= 1.0e-5f )
				{
					if( idMath::Fabs( xyProj ) > hExt )
					{
						hit = false;
						break;
					}
				}
				else
				{
					float t0 = ( -hExt - xyProj ) / ax.z;
					float t1 = (  hExt - xyProj ) / ax.z;
					if( t0 > t1 )
					{
						const float tmp = t0;
						t0 = t1;
						t1 = tmp;
					}
					zLo = Max( zLo, t0 );
					zHi = Min( zHi, t1 );
					if( zLo >= zHi )
					{
						hit = false;
						break;
					}
				}
			}
			if( hit && zHi > zLo + 0.05f )
			{
				++hitCount;
				sumZBot += ( disp.origin.z + zLo );
				sumZTop += ( disp.origin.z + zHi );
			}
		}
	}

	if( hitCount > 0 )
	{
		const float invHits = 1.0f / float( hitCount );
		const float meanZBot = sumZBot * invHits;
		const float meanZTop = sumZTop * invHits;
		if( meanZTop > meanZBot + 0.05f )
		{
			outAreaU2 = idMath::ClampFloat( 0.0f, kMaxCellBlockedArea, float( hitCount ) * 16.0f * disp.volumeScale );
			outZBot = meanZBot;
			outZTop = meanZTop;
		}
	}
}

void SJ_GatherLiveWorldDisplacers( sjFluidSimState_t* sim, idList<sjFluidDisplacer_t>& outList )
{
	static_assert( MAX_GENTITIES <= 65536, "sjFluidDisplacer_t id packs entityNumber in low 16 bits and AF part index in bits 16..31" );
	outList.SetNum( 0 );
	if( sim == NULL || sim->useSyntheticGeom || sim->tiles.Num() == 0 ||
		gameLocal.world == NULL || gameLocal.GameState() != GAMESTATE_ACTIVE )
	{
		return;
	}

	const float tileDimU = float( SJ_FLUID_TILE_DIM ) * SJ_FLUID_CELL_SIZE;
	float minX = 1.0e30f, minY = 1.0e30f;
	float maxX = -1.0e30f, maxY = -1.0e30f;
	for( int ti = 0; ti < sim->tiles.Num(); ++ti )
	{
		const sjFluidTile_t* t = sim->tiles[ti];
		const float tx0 = float( t->tileX ) * tileDimU;
		const float ty0 = float( t->tileY ) * tileDimU;
		minX = Min( minX, tx0 );
		minY = Min( minY, ty0 );
		maxX = Max( maxX, tx0 + tileDimU );
		maxY = Max( maxY, ty0 + tileDimU );
	}
	if( minX >= maxX || minY >= maxY )
	{
		return;
	}

	const idBounds queryBounds(
		idVec3( minX - 48.0f, minY - 48.0f, -16384.0f ),
		idVec3( maxX + 48.0f, maxY + 48.0f,  16384.0f ) );

	idEntity* entList[512];
	const int numEnts = gameLocal.clip.EntitiesTouchingBounds(
		queryBounds,
		CONTENTS_SOLID | CONTENTS_BODY | CONTENTS_CORPSE,
		entList,
		512 );

	for( int i = 0; i < numEnts; ++i )
	{
		idEntity* ent = entList[i];
		if( ent == NULL || ent == gameLocal.world || ent->IsHidden() )
		{
			continue;
		}
		if( ent->IsType( idPlayer::Type ) )
		{
			const idPlayer* pl = static_cast<const idPlayer*>( ent );
			if( pl->noclip || pl->spectating )
			{
				continue;
			}
		}
		if( ent->IsType( idStaticEntity::Type ) ||
			ent->IsType( idMover_Binary::Type ) ||
			ent->IsType( idMover::Type ) ||
			ent->IsType( idTrigger::Type ) ||
			ent->IsType( idProjectile::Type ) )
		{
			continue;
		}
		if( ent->IsType( idFuncDestruct::Type ) && !ent->spawnArgs.GetBool( "dynamic_vessel", "0" ) )
		{
			continue;
		}

		idPhysics* phys = ent->GetPhysics();
		if( phys == NULL )
		{
			continue;
		}

		const bool isAFPhys = phys->IsType( idPhysics_AF::Type ) || phys->IsType( idPhysics_SJRagdoll::Type );
		float volScale = 0.0f;
		bool isActor = false;
		if( ent->IsType( idActor::Type ) )
		{
			if( isAFPhys )
			{
				volScale = 0.65f;
				isActor = false;
			}
			else
			{
				volScale = 0.68f;
				isActor = true;
			}
		}
		else if( ent->IsType( idAFEntity_Base::Type ) )
		{
			volScale = 0.65f;
			isActor = false;
		}
		else if( phys->IsType( idPhysics_RigidBody::Type ) )
		{
			volScale = ent->IsType( idFluidContainer::Type ) ? 0.78f : 0.82f;
			isActor = false;
		}
		else
		{
			continue;
		}

		const uint64_t baseEntId =
			( uint64_t( uint32_t( gameLocal.spawnIds[ent->entityNumber] ) ) << 32 ) |
			uint64_t( uint32_t( ent->entityNumber ) & 0xFFFFu );

		// Multi-body ragdolls & articulated figures (idPhysics_AF / idPhysics_SJRagdoll):
		// Gather tight per-body limb/torso OBBs rather than a single giant sprawled AABB so
		// corpses displace realistic body volume and drive accurate 3D hull menisci in FluidVisuals.
		if( isAFPhys )
		{
			const int numParts = phys->GetNumClipModels();
			if( numParts > 1 )
			{
				const idBounds& wholeAbsB = phys->GetAbsBounds( -1 );
				if( wholeAbsB.IsCleared() || !SJ_BoundsOverlapAnyFluidTile( sim, wholeAbsB, 16.0f ) )
				{
					continue;
				}
				const bool afAtRest = phys->IsAtRest();
				const int cappedParts = Min( numParts, 32 );
				int emittedParts = 0;
				for( int bIdx = 0; bIdx < cappedParts; ++bIdx )
				{
					const idClipModel* cm = phys->GetClipModel( bIdx );
					if( cm == NULL || !cm->IsEnabled() ||
						( cm->GetContents() & ( CONTENTS_SOLID | CONTENTS_BODY | CONTENTS_CORPSE ) ) == 0 )
					{
						continue;
					}
					const idBounds& partLocalB = phys->GetBounds( bIdx );
					const idBounds& partAbsB = phys->GetAbsBounds( bIdx );
					if( partLocalB.IsCleared() || partAbsB.IsCleared() ||
						!SJ_BoundsOverlapAnyFluidTile( sim, partAbsB, 16.0f ) )
					{
						continue;
					}
					const idVec3 partHalfExt = ( partLocalB[1] - partLocalB[0] ) * 0.5f;
					if( !SJ_IsFiniteVec3( partHalfExt ) ||
						partHalfExt.x <= 0.25f || partHalfExt.y <= 0.25f || partHalfExt.z <= 0.25f ||
						( partHalfExt.x * partHalfExt.y * partHalfExt.z ) < 6.0f )
					{
						continue;
					}
					const idMat3& partAx = phys->GetAxis( bIdx );
					const idVec3 partOrg = phys->GetOrigin( bIdx ) + partLocalB.GetCenter() * partAx;
					const idVec3 partVel = phys->GetLinearVelocity( bIdx );
					if( !SJ_IsFiniteVec3( partOrg ) || !SJ_IsFiniteMat3( partAx ) || !SJ_IsFiniteVec3( partVel ) )
					{
						continue;
					}
					sjFluidDisplacer_t disp;
					disp.id = baseEntId | ( uint64_t( uint32_t( bIdx ) & 0xFFFFu ) << 16 );
					disp.worldBounds = partAbsB;
					disp.origin = partOrg;
					disp.axis = partAx;
					disp.halfExtents = partHalfExt;
					disp.linearVelocity = partVel;
					disp.volumeScale = 0.65f;
					disp.isActor = false;
					disp.atRest = afAtRest && ( partVel.LengthSqr() < 4.0f );
					outList.Append( disp );
					++emittedParts;
				}
				if( emittedParts > 0 )
				{
					continue;
				}
				// Fallback if all individual AF clipModels were disabled: use sprawled absB with low fill factor.
				const idVec3 absHalfExt = ( wholeAbsB[1] - wholeAbsB[0] ) * 0.5f;
				const idVec3 absCenter = wholeAbsB.GetCenter();
				const idVec3 rootVel = phys->GetLinearVelocity( 0 );
				if( SJ_IsFiniteVec3( absHalfExt ) && SJ_IsFiniteVec3( absCenter ) && SJ_IsFiniteVec3( rootVel ) &&
					absHalfExt.x > 0.25f && absHalfExt.y > 0.25f && absHalfExt.z > 0.25f &&
					( absHalfExt.x * absHalfExt.y * absHalfExt.z ) >= 12.0f )
				{
					sjFluidDisplacer_t disp;
					disp.id = baseEntId;
					disp.worldBounds = wholeAbsB;
					disp.origin = absCenter;
					disp.axis = mat3_identity;
					disp.halfExtents = absHalfExt;
					disp.linearVelocity = rootVel;
					disp.volumeScale = 0.28f;
					disp.isActor = false;
					disp.atRest = afAtRest && ( rootVel.LengthSqr() < 4.0f );
					outList.Append( disp );
				}
				continue;
			}
		}

		const idBounds& localB = phys->GetBounds();
		const idBounds& absB = phys->GetAbsBounds();
		if( localB.IsCleared() || absB.IsCleared() || !SJ_BoundsOverlapAnyFluidTile( sim, absB, 16.0f ) )
		{
			continue;
		}
		const idVec3 halfExt = ( localB[1] - localB[0] ) * 0.5f;
		if( !SJ_IsFiniteVec3( halfExt ) ||
			halfExt.x <= 0.25f || halfExt.y <= 0.25f || halfExt.z <= 0.25f ||
			( halfExt.x * halfExt.y * halfExt.z ) < 12.0f )
		{
			continue;
		}

		const idVec3 localCenter = localB.GetCenter();
		const idMat3& ax = phys->GetAxis();
		const idVec3 worldOrg = phys->GetOrigin() + localCenter * ax;
		const idVec3 linVel = phys->GetLinearVelocity();
		if( !SJ_IsFiniteVec3( worldOrg ) || !SJ_IsFiniteMat3( ax ) || !SJ_IsFiniteVec3( linVel ) )
		{
			continue;
		}

		sjFluidDisplacer_t disp;
		disp.id = baseEntId;
		disp.worldBounds = absB;
		disp.origin = worldOrg;
		disp.axis = ax;
		disp.halfExtents = halfExt;
		disp.linearVelocity = linVel;
		disp.volumeScale = volScale;
		disp.isActor = isActor;
		disp.atRest = phys->IsAtRest() && ( linVel.LengthSqr() < 4.0f );
		outList.Append( disp );
	}

	if( outList.Num() > 1 )
	{
		std::sort( outList.Ptr(), outList.Ptr() + outList.Num(),
			[]( const sjFluidDisplacer_t& a, const sjFluidDisplacer_t& b ) { return a.id < b.id; } );
	}
}
} // namespace

void SJ_UpdateSolidOccupancy( sjFluidSimState_t* sim, bool allowWakeAndMomentum, float dtSec, bool postFluxRefresh )
{
	if( sim == NULL || !sim->initialized || sim->tiles.Num() == 0 )
	{
		if( sim != NULL )
		{
			sim->scratchOccupiedSpans.clear();
			sim->scratchPrevOccupiedSpans.clear();
			sim->scratchOccupiedPhysDispU.clear();
			sim->scratchDisplacerHits.clear();
		}
		return;
	}
	if( sim->useSyntheticGeom && !sim->hasExplicitDisplacers && sim->scratchOccupiedSpans.empty() )
	{
		return;
	}

	bool initialSyncPass = false;
	if( !postFluxRefresh && !sim->useSyntheticGeom && !sim->hasExplicitDisplacers )
	{
		if( gameLocal.GameState() != GAMESTATE_ACTIVE )
		{
			return;
		}
		initialSyncPass = sim->needsInitialDisplacerSync;
		sim->needsInitialDisplacerSync = false;

		idList<sjFluidDisplacer_t> gathered;
		SJ_GatherLiveWorldDisplacers( sim, gathered );

		bool sameAsLastTick = !initialSyncPass && ( gathered.Num() == sim->displacers.Num() );
		if( sameAsLastTick )
		{
			for( int i = 0; i < gathered.Num(); ++i )
			{
				const sjFluidDisplacer_t& a = gathered[i];
				const sjFluidDisplacer_t& b = sim->displacers[i];
				if( a.id != b.id || !a.atRest || !b.atRest || a.isActor != b.isActor ||
					idMath::Fabs( a.volumeScale - b.volumeScale ) > 1.0e-3f ||
					!a.worldBounds.Compare( b.worldBounds, 0.05f ) ||
					!a.origin.Compare( b.origin, 0.05f ) ||
					!a.halfExtents.Compare( b.halfExtents, 0.05f ) ||
					!a.axis.Compare( b.axis, 1.0e-3f ) )
				{
					sameAsLastTick = false;
					break;
				}
			}
		}

		if( allowWakeAndMomentum && sameAsLastTick )
		{
			bool anyActiveOverlapTile = false;
			for( int i = 0; i < gathered.Num() && !anyActiveOverlapTile; ++i )
			{
				const idBounds& wb = gathered[i].worldBounds;
				const int minTx = SJ_FloorDiv16( SJ_FloorCell( wb[0].x ) );
				const int maxTx = SJ_FloorDiv16( SJ_FloorCell( wb[1].x ) );
				const int minTy = SJ_FloorDiv16( SJ_FloorCell( wb[0].y ) );
				const int maxTy = SJ_FloorDiv16( SJ_FloorCell( wb[1].y ) );
				for( int ty = minTy; ty <= maxTy && !anyActiveOverlapTile; ++ty )
				{
					for( int tx = minTx; tx <= maxTx; ++tx )
					{
						const sjFluidTile_t* t = SJ_FindTile( sim, tx, ty );
						if( t != NULL && !t->sleeping )
						{
							anyActiveOverlapTile = true;
							break;
						}
					}
				}
			}
			if( !anyActiveOverlapTile )
			{
				return;
			}
		}

		sim->displacers = gathered;
	}

	// Snapshot previously-occupied spans via safe coordinate keys (immune to tile reclaim/resampling)
	// and reset their transient solid occupancy fields.
	sim->scratchPrevOccupiedSpans.swap( sim->scratchOccupiedSpans );
	sim->scratchOccupiedSpans.clear();
	sim->scratchOccupiedPhysDispU.clear();
	for( size_t i = 0; i < sim->scratchPrevOccupiedSpans.size(); ++i )
	{
		const sjFluidOccupiedSpanRef_t& ref = sim->scratchPrevOccupiedSpans[i];
		int tx = 0, ty = 0, colIdx = 0;
		SJ_CellToTileLocal( ref.cx, ref.cy, tx, ty, colIdx );
		sjFluidTile_t* tile = SJ_FindTile( sim, tx, ty );
		if( tile == NULL || ref.spanIdx < 0 || ref.spanIdx >= int( tile->cols[colIdx].numSpans ) )
		{
			continue;
		}
		sjFluidSpan_t& sp = tile->cols[colIdx].spans[ref.spanIdx];
		if( !postFluxRefresh )
		{
			sp.prevSolidDisplacedQ = sp.solidDisplacedQ;
		}
		sp.solidDisplacedQ = 0;
		sp.solidSurfaceDisplacedQ = 0;
		sp.surfaceOpenFrac = 1.0f;
		if( postFluxRefresh )
		{
			tile->cachedSnapValid = false;
			tile->cachedTileBodyVolValid = false;
		}
	}

	sim->scratchDisplacerHits.clear();
	for( int di = 0; di < sim->displacers.Num(); ++di )
	{
		const sjFluidDisplacer_t& disp = sim->displacers[di];
		if( disp.worldBounds.IsCleared() )
		{
			continue;
		}
		const int minCx = SJ_FloorCell( disp.worldBounds[0].x );
		const int maxCx = SJ_FloorCell( disp.worldBounds[1].x - 1.0e-3f );
		const int minCy = SJ_FloorCell( disp.worldBounds[0].y );
		const int maxCy = SJ_FloorCell( disp.worldBounds[1].y - 1.0e-3f );
		if( ( maxCx - minCx ) > 64 || ( maxCy - minCy ) > 64 )
		{
			continue;
		}

		for( int cy = minCy; cy <= maxCy; ++cy )
		{
			for( int cx = minCx; cx <= maxCx; ++cx )
			{
				int tx = 0, ty = 0, colIdx = 0;
				SJ_CellToTileLocal( cx, cy, tx, ty, colIdx );
				sjFluidTile_t* tile = SJ_FindTile( sim, tx, ty );
				if( tile == NULL )
				{
					continue;
				}
				sjFluidColumn_t& col = tile->cols[colIdx];
				if( col.numSpans == 0 )
				{
					continue;
				}

				float areaU2 = 0.0f, zBot = 0.0f, zTop = 0.0f;
				SJ_EvalDisplacerCellFootprint( disp, cx, cy, areaU2, zBot, zTop );
				if( areaU2 <= 0.1f || zTop <= zBot + 0.05f )
				{
					continue;
				}

				for( int si = 0; si < col.numSpans; ++si )
				{
					sjFluidSpan_t& sp = col.spans[si];
					if( sp.TotalLiquidQ() <= 0 )
					{
						continue;
					}
					const float crustZ = sp.CrustTopZ();
					if( zTop <= crustZ + 0.05f || zBot >= sp.ceilingZ - 0.05f )
					{
						continue;
					}
					sim->scratchDisplacerHits.push_back( { tile, &sp, cx, cy, si, di, areaU2, zBot, zTop } );
				}
			}
		}
	}

	if( sim->scratchDisplacerHits.size() > 1 )
	{
		std::sort( sim->scratchDisplacerHits.begin(), sim->scratchDisplacerHits.end(),
			[]( const sjFluidDisplacerHit_t& a, const sjFluidDisplacerHit_t& b )
			{
				return ( a.span != b.span ) ? ( a.span < b.span ) : ( a.dispIdx < b.dispIdx );
			} );
	}

	constexpr float kCellAreaU2 = SJ_FLUID_CELL_SIZE * SJ_FLUID_CELL_SIZE; // 256.0f
	constexpr float kMaxBlockedAreaU2 = 0.82f * kCellAreaU2;               // 209.92f
	constexpr float kMinOpenAreaU2 = 0.18f * kCellAreaU2;                  // 46.08f
	bool anySimChanged = false;
	bool anyVisualChanged = false;

	size_t idx = 0;
	while( idx < sim->scratchDisplacerHits.size() )
	{
		size_t endIdx = idx + 1;
		sjFluidSpan_t* sp = sim->scratchDisplacerHits[idx].span;
		sjFluidTile_t* tile = sim->scratchDisplacerHits[idx].tile;
		const int cx = sim->scratchDisplacerHits[idx].cx;
		const int cy = sim->scratchDisplacerHits[idx].cy;
		const int spanIdx = sim->scratchDisplacerHits[idx].spanIdx;
		while( endIdx < sim->scratchDisplacerHits.size() && sim->scratchDisplacerHits[endIdx].span == sp )
		{
			++endIdx;
		}

		const float crustZ = sp->CrustTopZ();
		const float unoccDepthU = sp->TotalDepthU();
		const float unoccSurfZ = crustZ + unoccDepthU;
		float newSurfZ = unoccSurfZ;
		float physDispU = 0.0f;
		float surfOpenFrac = 1.0f;

		if( endIdx - idx == 1 )
		{
			const sjFluidDisplacerHit_t& h = sim->scratchDisplacerHits[idx];
			const float b0 = Max( crustZ, h.zBot );
			const float b1 = Max( b0, h.zTop );
			const float effArea = Min( kMaxBlockedAreaU2, h.areaU2 );
			const float openA = Max( kMinOpenAreaU2, kCellAreaU2 - effArea );
			if( unoccSurfZ > b0 + 1.0e-4f && b1 > b0 + 1.0e-4f )
			{
				const float remVol = ( unoccSurfZ - b0 ) * kCellAreaU2;
				const float bandCap = ( b1 - b0 ) * openA;
				if( remVol <= bandCap )
				{
					newSurfZ = b0 + remVol / openA;
				}
				else
				{
					newSurfZ = b1 + ( remVol - bandCap ) / kCellAreaU2;
				}
				physDispU = ( effArea / kCellAreaU2 ) * ( Min( unoccSurfZ, b1 ) - b0 );
				if( newSurfZ > b0 - 1.0f && newSurfZ <= b1 + 1.0f )
				{
					surfOpenFrac = openA / kCellAreaU2;
				}
			}
			else if( b1 > b0 + 1.0e-4f && unoccSurfZ > b0 - 1.0f && unoccSurfZ <= b1 + 1.0f )
			{
				surfOpenFrac = openA / kCellAreaU2;
			}
		}
		else
		{
			struct zEvent_t { float z; float dArea; };
			zEvent_t evs[32];
			int numEvs = 0;
			for( size_t k = idx; k < endIdx && numEvs + 2 <= 32; ++k )
			{
				const sjFluidDisplacerHit_t& h = sim->scratchDisplacerHits[k];
				const float b0 = Max( crustZ, h.zBot );
				const float b1 = Max( b0, h.zTop );
				if( b1 > b0 + 1.0e-4f )
				{
					evs[numEvs++] = { b0,  h.areaU2 };
					evs[numEvs++] = { b1, -h.areaU2 };
				}
			}
			if( numEvs > 0 )
			{
				std::sort( evs, evs + numEvs, []( const zEvent_t& a, const zEvent_t& b ) { return a.z < b.z; } );
				float remVol = unoccDepthU * kCellAreaU2;
				float curZ = crustZ;
				float blockedA = 0.0f;
				for( int e = 0; e < numEvs && remVol > 1.0e-3f; ++e )
				{
					const float nextZ = evs[e].z;
					if( nextZ > curZ + 1.0e-5f )
					{
						const float openA = Max( kMinOpenAreaU2, kCellAreaU2 - blockedA );
						const float segCap = ( nextZ - curZ ) * openA;
						if( remVol <= segCap )
						{
							curZ += remVol / openA;
							remVol = 0.0f;
							break;
						}
						remVol -= segCap;
						curZ = nextZ;
					}
					blockedA = Max( 0.0f, blockedA + evs[e].dArea );
				}
				if( remVol > 1.0e-3f )
				{
					curZ += remVol / kCellAreaU2;
				}
				newSurfZ = Max( unoccSurfZ, curZ );

				// Second sweep over sorted Z events: non-amplified physical displaced volume & CFL open fraction near newSurfZ.
				float physDispVol = 0.0f;
				float maxBlockedNearSurf = 0.0f;
				float sweepZ = crustZ;
				float sweepBlockedA = 0.0f;
				const float surfBandLo = newSurfZ - 1.0f;
				const float surfBandHi = newSurfZ + 1.0f;
				for( int e = 0; e < numEvs; ++e )
				{
					const float nextZ = evs[e].z;
					if( nextZ > sweepZ + 1.0e-5f && sweepBlockedA > 0.0f )
					{
						const float clampedBlocked = Min( kMaxBlockedAreaU2, sweepBlockedA );
						const float subHi = Min( nextZ, unoccSurfZ );
						if( subHi > sweepZ )
						{
							physDispVol += ( subHi - sweepZ ) * clampedBlocked;
						}
						if( nextZ >= surfBandLo && sweepZ <= surfBandHi )
						{
							maxBlockedNearSurf = Max( maxBlockedNearSurf, clampedBlocked );
						}
					}
					sweepZ = Max( sweepZ, nextZ );
					sweepBlockedA = Max( 0.0f, sweepBlockedA + evs[e].dArea );
				}
				physDispU = physDispVol / kCellAreaU2;
				surfOpenFrac = Max( kMinOpenAreaU2, kCellAreaU2 - maxBlockedNearSurf ) / kCellAreaU2;
			}
		}

		const float deltaU = Max( 0.0f, newSurfZ - unoccSurfZ );
		const int64_t maxDispQ = Max<int64_t>( SJ_FLUID_Q_PER_CELL_UNIT * 64, sp->RawMaxLiquidQ() * 4 );
		sp->solidDisplacedQ = Min<int64_t>( maxDispQ, Max<int64_t>( 0, int64_t( deltaU * float( SJ_FLUID_Q_PER_CELL_UNIT ) + 0.5f ) ) );
		sp->solidSurfaceDisplacedQ = sp->solidDisplacedQ;
		sp->surfaceOpenFrac = idMath::ClampFloat( 0.18f, 1.0f, surfOpenFrac );
		if( initialSyncPass )
		{
			sp->prevSolidDisplacedQ = sp->solidDisplacedQ;
			if( sp->solidDisplacedQ > 0 )
			{
				tile->cachedSnapValid = false;
				tile->cachedTileBodyVolValid = false;
				sim->snapshotDirty = true;
			}
		}
		else if( postFluxRefresh )
		{
			tile->cachedSnapValid = false;
			tile->cachedTileBodyVolValid = false;
		}
		if( sp->solidDisplacedQ > 0 || sp->surfaceOpenFrac < 0.999f )
		{
			sim->scratchOccupiedSpans.push_back( { cx, cy, spanIdx } );
			sim->scratchOccupiedPhysDispU.push_back( physDispU );
		}

		if( allowWakeAndMomentum && !postFluxRefresh )
		{
			bool wokeThisCell = false;
			const float surfNow = sp->SurfaceZ();
			for( size_t k = idx; k < endIdx; ++k )
			{
				const sjFluidDisplacerHit_t& h = sim->scratchDisplacerHits[k];
				const sjFluidDisplacer_t& disp = sim->displacers[h.dispIdx];
				if( disp.atRest || surfNow <= h.zBot + 0.1f )
				{
					continue;
				}
				const idVec2 vXY( disp.linearVelocity.x, disp.linearVelocity.y );
				const float speedSq = vXY.LengthSqr();
				if( speedSq > 64.0f )
				{
					const float subFrac = idMath::ClampFloat( 0.05f, 1.0f, ( h.areaU2 / kCellAreaU2 ) * ( Min( surfNow, h.zTop ) - Max( crustZ, h.zBot ) ) / Max( 4.0f, surfNow - crustZ ) );
					const float blend = idMath::ClampFloat( 0.02f, 0.32f, subFrac * ( ( dtSec > 0.0f ) ? ( dtSec * 14.0f ) : 0.22f ) );
					const float targetVx = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, vXY.x * 0.65f );
					const float targetVy = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, vXY.y * 0.65f );
					sp->velX = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, sp->velX + ( targetVx - sp->velX ) * blend );
					sp->velY = idMath::ClampFloat( -SJ_FLUID_FACE_SPEED_CAP, SJ_FLUID_FACE_SPEED_CAP, sp->velY + ( targetVy - sp->velY ) * blend );
					wokeThisCell = true;
				}
				else if( idMath::Fabs( disp.linearVelocity.z ) > 12.0f )
				{
					wokeThisCell = true;
				}
			}

			const int64_t diffQ = ( sp->solidDisplacedQ >= sp->prevSolidDisplacedQ )
				? ( sp->solidDisplacedQ - sp->prevSolidDisplacedQ )
				: ( sp->prevSolidDisplacedQ - sp->solidDisplacedQ );
			if( diffQ > 32 || wokeThisCell )
			{
				const idBounds cellWakeB(
					idVec3( float( cx ) * SJ_FLUID_CELL_SIZE, float( cy ) * SJ_FLUID_CELL_SIZE, sp->floorZ ),
					idVec3( float( cx + 1 ) * SJ_FLUID_CELL_SIZE, float( cy + 1 ) * SJ_FLUID_CELL_SIZE, sp->ceilingZ ) );
				SJ_WakeBoundsTiles( sim, cellWakeB );
				tile->cachedSnapValid = false;
				tile->cachedTileBodyVolValid = false;
				anySimChanged = true;
				if( diffQ > 32 )
				{
					SJ_BumpCellAndBorderVisualStamps( sim, cx, cy );
					anyVisualChanged = true;
				}
			}
		}

		idx = endIdx;
	}

	// Second pass over occupied spans: cap transient single-cell closed-pipe surface spikes on
	// solidSurfaceDisplacedQ using adjacent wet neighbor surface heights (2 passes so perimeter caps
	// propagate into wide multi-cell rafts), while preserving exact Archimedes EffectiveHeadZ() and
	// exact equilibrium equality (solidSurfaceDisplacedQ == solidDisplacedQ once equalized, or in isolated wells).
	if( !sim->scratchOccupiedSpans.empty() )
	{
		static const int kOccDx[4] = { 1, -1, 0, 0 };
		static const int kOccDy[4] = { 0, 0, 1, -1 };
		const size_t occCount = sim->scratchOccupiedSpans.size();
		for( int pass = 0; pass < 2; ++pass )
		{
			for( size_t oi = 0; oi < occCount; ++oi )
			{
				const sjFluidOccupiedSpanRef_t& ref = sim->scratchOccupiedSpans[oi];
				int tx = 0, ty = 0, colIdx = 0;
				SJ_CellToTileLocal( ref.cx, ref.cy, tx, ty, colIdx );
				sjFluidTile_t* tile = SJ_FindTile( sim, tx, ty );
				if( tile == NULL || ref.spanIdx < 0 || ref.spanIdx >= int( tile->cols[colIdx].numSpans ) )
				{
					continue;
				}
				sjFluidSpan_t& sp = tile->cols[colIdx].spans[ref.spanIdx];
				if( sp.solidDisplacedQ <= 0 || sp.TotalLiquidQ() <= 0 )
				{
					continue;
				}

				bool hasUnoccNbr = false;
				bool hasAnyNbr = false;
				float maxUnoccNbrZ = -1.0e30f;
				float maxAnyNbrZ = -1.0e30f;
				for( int d = 0; d < 4; ++d )
				{
					const sjFluidColumn_t* ncol = SJ_GetExistingPopulatedColumn( sim, ref.cx + kOccDx[d], ref.cy + kOccDy[d] );
					const int nsi = SJ_FindMatchingNeighborSpan( ncol, sp, false );
					if( nsi < 0 )
					{
						continue;
					}
					const sjFluidSpan_t& nsp = ncol->spans[nsi];
					if( nsp.TotalLiquidQ() <= 0 )
					{
						continue;
					}
					const float nSurfZ = nsp.SurfaceZ();
					hasAnyNbr = true;
					maxAnyNbrZ = Max( maxAnyNbrZ, nSurfZ );
					if( nsp.solidDisplacedQ == 0 )
					{
						hasUnoccNbr = true;
						maxUnoccNbrZ = Max( maxUnoccNbrZ, nSurfZ );
					}
				}
				if( !hasAnyNbr )
				{
					continue;
				}
				const float refNbrZ = hasUnoccNbr ? maxUnoccNbrZ : maxAnyNbrZ;
				const float unoccSurfZ = sp.CrustTopZ() + sp.TotalDepthU();
				const float capSurfZ = Max( refNbrZ + 1.5f, unoccSurfZ + sim->scratchOccupiedPhysDispU[oi] );
				const float rawSurfZ = sp.UnclampedSurfaceZ();
				if( rawSurfZ > capSurfZ )
				{
					const float cappedDeltaU = Max( 0.0f, capSurfZ - unoccSurfZ );
					const int64_t cappedQ = Max<int64_t>( 0, int64_t( cappedDeltaU * float( SJ_FLUID_Q_PER_CELL_UNIT ) + 0.5f ) );
					sp.solidSurfaceDisplacedQ = Min( sp.solidDisplacedQ, cappedQ );
				}
			}
		}
	}

	// Check previously-occupied spans that were completely vacated this tick
	for( size_t i = 0; i < sim->scratchPrevOccupiedSpans.size(); ++i )
	{
		const sjFluidOccupiedSpanRef_t& prevRef = sim->scratchPrevOccupiedSpans[i];
		int tx = 0, ty = 0, colIdx = 0;
		SJ_CellToTileLocal( prevRef.cx, prevRef.cy, tx, ty, colIdx );
		sjFluidTile_t* tile = SJ_FindTile( sim, tx, ty );
		if( tile == NULL || prevRef.spanIdx < 0 || prevRef.spanIdx >= int( tile->cols[colIdx].numSpans ) )
		{
			continue;
		}
		sjFluidSpan_t& sp = tile->cols[colIdx].spans[prevRef.spanIdx];
		if( sp.solidDisplacedQ == 0 && sp.prevSolidDisplacedQ > 0 )
		{
			const int64_t vacatedQ = sp.prevSolidDisplacedQ;
			sp.prevSolidDisplacedQ = 0;
			if( !postFluxRefresh && allowWakeAndMomentum && vacatedQ > 32 )
			{
				const idBounds cellWakeB(
					idVec3( float( prevRef.cx ) * SJ_FLUID_CELL_SIZE, float( prevRef.cy ) * SJ_FLUID_CELL_SIZE, sp.floorZ ),
					idVec3( float( prevRef.cx + 1 ) * SJ_FLUID_CELL_SIZE, float( prevRef.cy + 1 ) * SJ_FLUID_CELL_SIZE, sp.ceilingZ ) );
				SJ_WakeBoundsTiles( sim, cellWakeB );
				tile->cachedSnapValid = false;
				tile->cachedTileBodyVolValid = false;
				SJ_BumpCellAndBorderVisualStamps( sim, prevRef.cx, prevRef.cy );
				anySimChanged = true;
				anyVisualChanged = true;
			}
		}
	}

	if( anySimChanged )
	{
		sim->bodyVolumesDirty = true;
		sim->statsDirty = true;
		sim->snapshotDirty = true;
		SJ_BumpSimChangeStamp( sim );
	}
	if( anyVisualChanged )
	{
		SJ_BumpVisualStamp( sim );
	}
}

void SJ_FluidSetDisplacers( const sjFluidDisplacer_t* displacers, int count )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL )
	{
		return;
	}
	if( displacers != NULL && count > 0 )
	{
		sim->displacers.SetNum( count );
		for( int i = 0; i < count; ++i )
		{
			sim->displacers[i] = displacers[i];
		}
		sim->hasExplicitDisplacers = true;
		sim->needsInitialDisplacerSync = false;
	}
	else
	{
		sim->displacers.Clear();
		sim->hasExplicitDisplacers = false;
	}
	if( sim->initialized && sim->tiles.Num() > 0 )
	{
		SJ_UpdateSolidOccupancy( sim, true, 0.016f );
	}
}

void SJ_FluidExportDisplacers( idList<sjFluidDisplacer_t>& outDisplacers )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || !sim->initialized )
	{
		outDisplacers.SetNum( 0 );
		return;
	}
	if( sim->needsInitialDisplacerSync && !sim->useSyntheticGeom && !sim->hasExplicitDisplacers &&
		gameLocal.GameState() == GAMESTATE_ACTIVE )
	{
		SJ_UpdateSolidOccupancy( sim, false, 0.0f );
	}
	outDisplacers = sim->displacers;
}

// ---------------------------------------------------------------------------
// 3. Connected Water Body Queries
// ---------------------------------------------------------------------------
int64_t SJ_FluidGetVolumeInBounds( const idBounds& worldBounds, int elemFilter, uint32_t* outDominantBodyId )
{
	if( outDominantBodyId != NULL )
	{
		*outDominantBodyId = 0u;
	}
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || !sim->initialized || worldBounds.IsCleared() )
	{
		return 0;
	}
	// FS2-23: Only force body reconciliation when caller actually requests outDominantBodyId.
	if( outDominantBodyId != NULL )
	{
		SJ_EnsureBodiesAndStatsCurrent( sim );
	}

	const int minCx = SJ_FloorCell( worldBounds[0].x );
	const int maxCx = SJ_FloorCell( worldBounds[1].x );
	const int minCy = SJ_FloorCell( worldBounds[0].y );
	const int maxCy = SJ_FloorCell( worldBounds[1].y );

	int64_t totalQ = 0;
	struct bodyAcc_t { uint32_t id; int64_t q; };
	idList<bodyAcc_t> bodyAccs;

	auto addBodyQ = [&]( uint32_t bid, int64_t q )
	{
		if( outDominantBodyId == NULL || bid == 0u || q <= 0 )
		{
			return;
		}
		for( int i = 0; i < bodyAccs.Num(); ++i )
		{
			if( bodyAccs[i].id == bid )
			{
				bodyAccs[i].q += q;
				return;
			}
		}
		bodyAcc_t a = { bid, q };
		bodyAccs.Append( a );
	};

	for( int cy = minCy; cy <= maxCy; ++cy )
	{
		for( int cx = minCx; cx <= maxCx; ++cx )
		{
			const sjFluidColumn_t* col = SJ_GetExistingPopulatedColumn( sim, cx, cy );
			if( col == NULL )
			{
				continue;
			}
			for( int si = 0; si < col->numSpans; ++si )
			{
				const sjFluidSpan_t& sp = col->spans[si];
				const float surfZ = sp.SurfaceZ();
				if( surfZ < worldBounds[0].z || sp.CrustTopZ() > worldBounds[1].z )
				{
					continue;
				}
				for( int e = 0; e < SJ_NUM_LIQUID_ELEMS; ++e )
				{
					if( elemFilter >= 0 && elemFilter < SJ_NUM_LIQUID_ELEMS && elemFilter != e )
					{
						continue;
					}
					if( sp.liquidQ[e] > 0 )
					{
						totalQ += sp.liquidQ[e];
						addBodyQ( sp.bodyId[e], sp.liquidQ[e] );
					}
				}
			}
		}
	}

	for( int si = 0; si < sim->streams.Num(); ++si )
	{
		const sjFluidStream_t& st = sim->streams[si];
		if( elemFilter >= 0 && elemFilter < SJ_NUM_LIQUID_ELEMS && elemFilter != int( st.element ) )
		{
			continue;
		}
		if( st.volumeQ > 0 && worldBounds.ContainsPoint( st.currentPos ) )
		{
			totalQ += st.volumeQ;
			addBodyQ( st.bodyId, st.volumeQ );
		}
	}

	if( outDominantBodyId != NULL && bodyAccs.Num() > 0 )
	{
		int best = 0;
		for( int i = 1; i < bodyAccs.Num(); ++i )
		{
			if( bodyAccs[i].q > bodyAccs[best].q || ( bodyAccs[i].q == bodyAccs[best].q && bodyAccs[i].id < bodyAccs[best].id ) )
			{
				best = i;
			}
		}
		*outDominantBodyId = bodyAccs[best].id;
	}
	return totalQ;
}

bool SJ_FluidGetBodyInfo( uint32_t bodyId, sjFluidBodyInfo_t& outInfo )
{
	outInfo = sjFluidBodyInfo_t{};
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL || bodyId == 0u )
	{
		return false;
	}
	SJ_EnsureBodiesAndStatsCurrent( sim );
	for( int i = 0; i < sim->bodies.Num(); ++i )
	{
		if( sim->bodies[i].bodyId == bodyId )
		{
			outInfo = sim->bodies[i];
			return true;
		}
	}
	return false;
}

uint32_t SJ_FluidGetNextBodyId( uint32_t afterBodyId, int elemFilter )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL )
	{
		return 0u;
	}
	SJ_EnsureBodiesAndStatsCurrent( sim );
	uint32_t best = 0u;
	for( int i = 0; i < sim->bodies.Num(); ++i )
	{
		const sjFluidBodyInfo_t& b = sim->bodies[i];
		if( elemFilter >= 0 && elemFilter < SJ_NUM_LIQUID_ELEMS && int( b.element ) != elemFilter )
		{
			continue;
		}
		if( b.bodyId > afterBodyId && ( best == 0u || b.bodyId < best ) )
		{
			best = b.bodyId;
		}
	}
	return best;
}

int SJ_FluidGetAllBodies( idList<sjFluidBodyInfo_t>& outBodies )
{
	sjFluidSimState_t* sim = g_fgActiveSim;
	if( sim == NULL )
	{
		outBodies.SetNum( 0 );
		return 0;
	}
	SJ_EnsureBodiesAndStatsCurrent( sim );
	outBodies = sim->bodies;
	return outBodies.Num();
}
