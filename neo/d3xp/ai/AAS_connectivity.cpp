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

#include "AAS_local.h"
#include "../Game_local.h"

#include <algorithm>
#include <vector>

static ID_INLINE int GetConnProfileIndex( int travelFlags )
{
	if( ( travelFlags & ~( TFL_WALK | TFL_AIR ) ) == 0 )
	{
		return 0;
	}
	if( ( travelFlags & ~( TFL_WALK | TFL_AIR | TFL_FLY ) ) == 0 )
	{
		return 1;
	}
	return -1;
}


struct c2TarjanFrame_t
{
	int						node;
	uint32					nextEdgeIdx;
	uint32					reachEnd;
	const idReachability*	nextLegacy;
};

struct c2AltHeapNode_t
{
	uint32	dist;
	int		cluster;
};

/*
============
idAASLocal::ShutdownConnectivity

WP-AD6 Module C2: Free 32-bit static + dynamic connectivity buffers.
============
*/
void idAASLocal::ShutdownConnectivity()
{
	connBuilt = false;
	for( int p = 0; p < AAS_CONN_NUM_PROFILES; p++ )
	{
		connDynamicValid[p] = false;
		connNodes[p].Clear();
		connDirectOff[p].Clear();
		connDirectAdj[p].Clear();
		dynClusterComp[p].Clear();
		dynClusterCompRev[p] = 0u;
		connAltDist[p].Clear();
		connAltNumLandmarks[p] = 0;
	}
	connBfsQueue.Clear();
	connClusterPortalOff.Clear();
	connClusterPortalIds.Clear();
	c2Queries = 0;
	c2Rejected = 0;
	c2VerifyConfirmed = 0;
	c2VerifyFalseNegatives = 0;
	c2Verifying = false;
}

/*
============
idAASLocal::SetupConnectivity

WP-AD6 Module C2: Zero-copy Union-Find weak components + direct Tarjan SCC over idAASFile,
direct cluster edges, cluster->portal CSR, and optional 8-landmark cluster ALT table.
Uses dedicated scratch buffers only; zero recursion.
============
*/
void idAASLocal::SetupConnectivity()
{
	ShutdownConnectivity();
	if( file == NULL )
	{
		return;
	}

	const bool census = unlikely( aasLoadCensus.GetBool() );
	const uint64 startUs = census ? Sys_Microseconds() : 0;

	const int numAreas = file->GetNumAreas();
	const int numClusters = file->GetNumClusters();
	const int numPortals = file->GetNumPortals();
	if( numAreas <= 1 )
	{
		return;
	}

	if( numClusters > 0 )
	{
		connBfsQueue.SetNum( numClusters );
		memset( connBfsQueue.Ptr(), 0, ( size_t )numClusters * sizeof( int ) );

		// Precompute flat cluster->portal CSR so EnsureDynClusterComp runs in O(V + E).
		connClusterPortalOff.SetNum( numClusters + 1 );
		memset( connClusterPortalOff.Ptr(), 0, ( size_t )( numClusters + 1 ) * sizeof( int ) );
		for( int q = 1; q < numPortals; q++ )
		{
			const aasPortal_t& portal = file->GetPortal( q );
			const int c0 = portal.clusters[0];
			const int c1 = portal.clusters[1];
			if( c0 > 0 && c0 < numClusters && c1 > 0 && c1 < numClusters && c0 != c1 )
			{
				connClusterPortalOff[c0 + 1]++;
				connClusterPortalOff[c1 + 1]++;
			}
		}
		for( int c = 1; c <= numClusters; c++ )
		{
			connClusterPortalOff[c] += connClusterPortalOff[c - 1];
		}
		const int totalClusterPortals = connClusterPortalOff[numClusters];
		connClusterPortalIds.SetNum( totalClusterPortals );
		if( totalClusterPortals > 0 )
		{
			idList<int, TAG_AAS> writePos;
			writePos.SetNum( numClusters );
			for( int c = 0; c < numClusters; c++ )
			{
				writePos[c] = connClusterPortalOff[c];
			}
			for( int q = 1; q < numPortals; q++ )
			{
				const aasPortal_t& portal = file->GetPortal( q );
				const int c0 = portal.clusters[0];
				const int c1 = portal.clusters[1];
				if( c0 > 0 && c0 < numClusters && c1 > 0 && c1 < numClusters && c0 != c1 )
				{
					connClusterPortalIds[writePos[c0]++] = q;
					connClusterPortalIds[writePos[c1]++] = q;
				}
			}
		}
	}

	const bool useFlat = file->HasFlatReach();
	const aasReachHot_t* const reachHot = useFlat ? file->GetReachHotPtr() : NULL;

	// Scratch buffers reused across both profiles (zero fwdTo/revFrom copies).
	idList<uint32, TAG_AAS> ufParent;
	idList<uint32, TAG_AAS> sccId;
	idList<uint32, TAG_AAS> disc;
	idList<uint32, TAG_AAS> low;
	idList<byte, TAG_AAS> onStack;
	idList<int, TAG_AAS> tarjanStack;
	idList<c2TarjanFrame_t, TAG_AAS> callStack;
	idList<uint16, TAG_AAS> portalMinEnter;

	for( int p = 0; p < AAS_CONN_NUM_PROFILES; p++ )
	{
		const int mask = ( p == 0 ) ? ( TFL_WALK | TFL_AIR ) : ( TFL_WALK | TFL_AIR | TFL_FLY );

		connDynamicValid[p] = true;
		connNodes[p].SetNum( numAreas );
		memset( connNodes[p].Ptr(), 0, ( size_t )numAreas * sizeof( aasConnNode_t ) );
		connDirectOff[p].Clear();
		connDirectAdj[p].Clear();
		connAltDist[p].Clear();
		connAltNumLandmarks[p] = 0;

		if( numClusters > 0 )
		{
			dynClusterComp[p].SetNum( numClusters );
			memset( dynClusterComp[p].Ptr(), 0, ( size_t )numClusters * sizeof( uint32 ) );
		}
		dynClusterCompRev[p] = 0u;

		ufParent.SetNum( numAreas );
		for( int a = 0; a < numAreas; a++ )
		{
			ufParent[a] = ( uint32 )a;
		}
		auto ufFind = [&]( int x ) -> int
		{
			uint32 cur = ( uint32 )x;
			while( ufParent[( int )cur] != cur )
			{
				const uint32 p1 = ufParent[( int )cur];
				const uint32 p2 = ufParent[( int )p1];
				ufParent[( int )cur] = p2;
				cur = p2;
			}
			return ( int )cur;
		};
		auto ufUnion = [&]( int a, int b )
		{
			const int ra = ufFind( a );
			const int rb = ufFind( b );
			if( ra != rb )
			{
				if( ra < rb )
				{
					ufParent[rb] = ( uint32 )ra;
				}
				else
				{
					ufParent[ra] = ( uint32 )rb;
				}
			}
		};

		if( numPortals > 0 )
		{
			portalMinEnter.SetNum( numPortals );
			for( int q = 0; q < numPortals; q++ )
			{
				portalMinEnter[q] = 0xFFFFu;
			}
		}

		std::vector<uint64> directClusterEdges;
		directClusterEdges.reserve( 1024 );
		bool hasClusterZeroEdge = false;

		// Pass 1: Union-Find weak components directly over file CSR, out-edge bit,
		// direct cluster edges, portal min enter times, and file-invariant validation.
		// NOTE: Do NOT test area[v].travelFlags (preserves dry->water goals, rejects water->dry).
		for( int u = 1; u < numAreas; u++ )
		{
			const aasArea_t& areaU = file->GetArea( u );
			const int staticAreaFlags = areaU.travelFlags & ~TFL_INVALID;
			if( ( staticAreaFlags & ~mask ) != 0 )
			{
				continue;
			}

			bool hasOut = false;
			const int cu = areaU.cluster;
			auto recordStaticEdge = [&]( int v, int reachTravelType, uint16 reachTime )
			{
				if( v <= 0 || v >= numAreas || v == u )
				{
					return;
				}
				if( ( ( reachTravelType & ~TFL_INVALID ) & ~mask ) != 0 )
				{
					return;
				}
				hasOut = true;
				connNodes[p][u].weakCompId = 1u;
				connNodes[p][v].weakCompId = 1u;
				ufUnion( u, v );

				const int cv = file->GetArea( v ).cluster;
				if( ( cu == 0 && cv != 0 ) || ( cu != 0 && cv == 0 ) )
				{
					hasClusterZeroEdge = true;
					connDynamicValid[p] = false;
				}
				if( cu > 0 && cv > 0 && cu != cv )
				{
					const uint64 minC = ( uint64 )( cu < cv ? cu : cv );
					const uint64 maxC = ( uint64 )( cu < cv ? cv : cu );
					directClusterEdges.push_back( ( minC << 32 ) | maxC );
				}
				else if( cv < 0 )
				{
					const int q = -cv;
					if( q > 0 && q < numPortals )
					{
						const aasPortal_t& qp = file->GetPortal( q );
						if( cu > 0 && cu != qp.clusters[0] && cu != qp.clusters[1] )
						{
							connDynamicValid[p] = false;
						}
						else if( cu < 0 && cu != cv )
						{
							const int q0 = -cu;
							if( q0 <= 0 || q0 >= numPortals )
							{
								connDynamicValid[p] = false;
							}
							else
							{
								const aasPortal_t& qp0 = file->GetPortal( q0 );
								const bool sharedPos =
									( qp.clusters[0] > 0 && ( qp.clusters[0] == qp0.clusters[0] || qp.clusters[0] == qp0.clusters[1] ) ) ||
									( qp.clusters[1] > 0 && ( qp.clusters[1] == qp0.clusters[0] || qp.clusters[1] == qp0.clusters[1] ) );
								if( !sharedPos )
								{
									connDynamicValid[p] = false;
								}
							}
						}
						const uint32 w = ( uint32 )reachTime + 1u;
						const uint16 w16 = ( w > 65534u ) ? 65534u : ( uint16 )w;
						if( w16 < portalMinEnter[q] )
						{
							portalMinEnter[q] = w16;
						}
					}
					else
					{
						connDynamicValid[p] = false;
					}
				}
				else if( cu < 0 && cv > 0 )
				{
					const int q = -cu;
					if( q <= 0 || q >= numPortals )
					{
						connDynamicValid[p] = false;
					}
					else
					{
						const aasPortal_t& qp = file->GetPortal( q );
						if( cv != qp.clusters[0] && cv != qp.clusters[1] )
						{
							connDynamicValid[p] = false;
						}
					}
				}
			};

			if( useFlat )
			{
				const uint32 rBegin = file->GetAreaReachBegin( u );
				const uint32 rEnd = file->GetAreaReachEnd( u );
				for( uint32 rId = rBegin; rId < rEnd; rId++ )
				{
					const aasReachHot_t& rh = reachHot[rId];
					recordStaticEdge( rh.toAreaNum, rh.travelType, rh.travelTime );
				}
			}
			else
			{
				for( const idReachability* r = areaU.legacyReach; r != NULL; r = r->next )
				{
					recordStaticEdge( r->toAreaNum, r->travelType, r->travelTime );
				}
			}

			if( hasOut )
			{
				connNodes[p][u].topoAndOut = AAS_CONN_OUT_EDGE_BIT;
			}
		}

		// Finalize dense weakCompId labels reusing sccId temporarily before Tarjan SCC.
		sccId.SetNum( numAreas );
		memset( sccId.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );
		uint32 nextComp = 0u;
		for( int a = 1; a < numAreas; a++ )
		{
			if( connNodes[p][a].weakCompId != 0u && ufParent[a] == ( uint32 )a )
			{
				sccId[a] = ++nextComp;
			}
		}
		for( int a = 1; a < numAreas; a++ )
		{
			if( connNodes[p][a].weakCompId != 0u )
			{
				connNodes[p][a].weakCompId = sccId[ufFind( a )];
			}
		}
		ufParent.Clear();

		// Deduplicate direct cluster edges and build CSR for O(deg) lookup in EnsureDynClusterComp.
		if( directClusterEdges.size() > 1 )
		{
			std::sort( directClusterEdges.begin(), directClusterEdges.end() );
			directClusterEdges.erase( std::unique( directClusterEdges.begin(), directClusterEdges.end() ), directClusterEdges.end() );
		}
		if( numClusters > 0 && !directClusterEdges.empty() )
		{
			connDirectOff[p].SetNum( numClusters + 1 );
			memset( connDirectOff[p].Ptr(), 0, ( size_t )( numClusters + 1 ) * sizeof( int ) );
			for( size_t i = 0; i < directClusterEdges.size(); i++ )
			{
				const uint64 key = directClusterEdges[i];
				const int c0 = ( int )( key >> 32 );
				const int c1 = ( int )( key & 0xFFFFFFFFull );
				if( c0 > 0 && c0 < numClusters && c1 > 0 && c1 < numClusters && c0 != c1 )
				{
					connDirectOff[p][c0 + 1]++;
					connDirectOff[p][c1 + 1]++;
				}
			}
			for( int c = 1; c <= numClusters; c++ )
			{
				connDirectOff[p][c] += connDirectOff[p][c - 1];
			}
			const int totalDirect = connDirectOff[p][numClusters];
			connDirectAdj[p].SetNum( totalDirect );
			if( totalDirect > 0 )
			{
				idList<int, TAG_AAS> dWritePos;
				dWritePos.SetNum( numClusters );
				for( int c = 0; c < numClusters; c++ )
				{
					dWritePos[c] = connDirectOff[p][c];
				}
				for( size_t i = 0; i < directClusterEdges.size(); i++ )
				{
					const uint64 key = directClusterEdges[i];
					const int c0 = ( int )( key >> 32 );
					const int c1 = ( int )( key & 0xFFFFFFFFull );
					if( c0 > 0 && c0 < numClusters && c1 > 0 && c1 < numClusters && c0 != c1 )
					{
						connDirectAdj[p][dWritePos[c0]++] = c1;
						connDirectAdj[p][dWritePos[c1]++] = c0;
					}
				}
			}
		}
		std::vector<uint64>().swap( directClusterEdges );

		// Pass 2: Iterative Tarjan SCC directly over file CSR / legacyReach -> local sccId -> connNodes[p].topoAndOut.
		disc.SetNum( numAreas );
		low.SetNum( numAreas );
		onStack.SetNum( numAreas );
		tarjanStack.SetNum( numAreas );
		callStack.SetNum( numAreas );
		memset( sccId.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );
		memset( disc.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );
		memset( low.Ptr(), 0, ( size_t )numAreas * sizeof( uint32 ) );
		memset( onStack.Ptr(), 0, ( size_t )numAreas * sizeof( byte ) );
		int* const tStack = tarjanStack.Ptr();
		c2TarjanFrame_t* const cStack = callStack.Ptr();
		int tTop = 0;
		int cTop = 0;

		auto makeTarjanFrame = [&]( int u ) -> c2TarjanFrame_t
		{
			c2TarjanFrame_t fr;
			fr.node = u;
			if( useFlat )
			{
				fr.nextEdgeIdx = file->GetAreaReachBegin( u );
				fr.reachEnd = file->GetAreaReachEnd( u );
				fr.nextLegacy = NULL;
			}
			else
			{
				fr.nextEdgeIdx = 0u;
				fr.reachEnd = 0u;
				fr.nextLegacy = file->GetArea( u ).legacyReach;
			}
			return fr;
		};
		auto nextTarjanEdge = [&]( c2TarjanFrame_t& fr, int& outV ) -> bool
		{
			if( useFlat )
			{
				while( fr.nextEdgeIdx < fr.reachEnd )
				{
					const aasReachHot_t& rh = reachHot[fr.nextEdgeIdx++];
					if( ( ( rh.travelType & ~TFL_INVALID ) & ~mask ) != 0 )
					{
						continue;
					}
					const int v = rh.toAreaNum;
					if( v > 0 && v < numAreas && v != fr.node )
					{
						outV = v;
						return true;
					}
				}
				return false;
			}
			while( fr.nextLegacy != NULL )
			{
				const idReachability* r = fr.nextLegacy;
				fr.nextLegacy = r->next;
				if( ( ( r->travelType & ~TFL_INVALID ) & ~mask ) != 0 )
				{
					continue;
				}
				const int v = r->toAreaNum;
				if( v > 0 && v < numAreas && v != fr.node )
				{
					outV = v;
					return true;
				}
			}
			return false;
		};

		uint32 curTime = 0u;
		uint32 numSccs = 0u;
		for( int start = 1; start < numAreas; start++ )
		{
			if( ( connNodes[p][start].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u || disc[start] != 0u )
			{
				continue;
			}
			disc[start] = low[start] = ++curTime;
			tStack[tTop++] = start;
			onStack[start] = 1;
			cStack[cTop++] = makeTarjanFrame( start );

			while( cTop > 0 )
			{
				const int topIdx = cTop - 1;
				const int u = cStack[topIdx].node;
				int v = 0;
				if( nextTarjanEdge( cStack[topIdx], v ) )
				{
					if( ( connNodes[p][v].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u )
					{
						if( disc[v] == 0u )
						{
							disc[v] = low[v] = ++curTime;
							numSccs++;
							sccId[v] = numSccs;
						}
					}
					else if( disc[v] == 0u )
					{
						disc[v] = low[v] = ++curTime;
						tStack[tTop++] = v;
						onStack[v] = 1;
						cStack[cTop++] = makeTarjanFrame( v );
					}
					else if( onStack[v] != 0 )
					{
						if( disc[v] < low[u] )
						{
							low[u] = disc[v];
						}
					}
				}
				else
				{
					if( low[u] == disc[u] )
					{
						numSccs++;
						while( tTop > 0 )
						{
							const int w = tStack[--tTop];
							onStack[w] = 0;
							sccId[w] = numSccs;
							if( w == u )
							{
								break;
							}
						}
					}
					cTop--;
					if( cTop > 0 )
					{
						const int parent = cStack[cTop - 1].node;
						if( low[u] < low[parent] )
						{
							low[parent] = low[u];
						}
					}
				}
			}
		}

		// Tarjan pops sink SCCs first (sccId == 1) and source SCCs last (sccId == numSccs).
		// Invert so source SCCs get smallest topoRank and every valid edge u->v satisfies topoRank[u] <= topoRank[v].
		for( int a = 1; a < numAreas; a++ )
		{
			if( sccId[a] > 0u )
			{
				const uint32 rank = Min( ( numSccs + 1u ) - sccId[a], AAS_CONN_TOPO_MASK );
				connNodes[p][a].topoAndOut = ( connNodes[p][a].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) | rank;
			}
		}

#if !defined( ID_RETAIL )
		if( numSccs > AAS_CONN_TOPO_MASK )
		{
			common->Error( "SetupConnectivity: numSccs %u exceeds 31-bit rank mask", numSccs );
		}
		for( int u = 1; u < numAreas; u++ )
		{
			if( ( connNodes[p][u].topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u )
			{
				continue;
			}
			const uint32 wU = connNodes[p][u].weakCompId;
			const uint32 rU = connNodes[p][u].topoAndOut & AAS_CONN_TOPO_MASK;
			auto verifyEdge = [&]( int v, int reachTravelType )
			{
				if( v <= 0 || v >= numAreas || v == u || ( ( reachTravelType & ~TFL_INVALID ) & ~mask ) != 0 )
				{
					return;
				}
				const uint32 wV = connNodes[p][v].weakCompId;
				const uint32 rV = connNodes[p][v].topoAndOut & AAS_CONN_TOPO_MASK;
				if( wU == 0u || wU != wV )
				{
					common->Error( "SetupConnectivity: weakComp invariant violated p=%d %d->%d (%u != %u)",
								   p, u, v, wU, wV );
				}
				if( rU == 0u || rU > rV )
				{
					common->Error( "SetupConnectivity: topoRank invariant violated p=%d %d->%d (%u > %u)",
								   p, u, v, rU, rV );
				}
			};
			if( useFlat )
			{
				const uint32 rBegin = file->GetAreaReachBegin( u );
				const uint32 rEnd = file->GetAreaReachEnd( u );
				for( uint32 rId = rBegin; rId < rEnd; rId++ )
				{
					const aasReachHot_t& rh = reachHot[rId];
					verifyEdge( rh.toAreaNum, rh.travelType );
				}
			}
			else
			{
				for( const idReachability* r = file->GetArea( u ).legacyReach; r != NULL; r = r->next )
				{
					verifyEdge( r->toAreaNum, r->travelType );
				}
			}
		}
#endif

		disc.Clear();
		low.Clear();
		onStack.Clear();
		tarjanStack.Clear();
		callStack.Clear();
		sccId.Clear();

		// Pass 3: Optional 8-landmark cluster ALT table (only when 2 < numClusters <= 4096 and no cluster-0 edges).
		if( numClusters > 2 && numClusters <= 4096 && !hasClusterZeroEdge && connDynamicValid[p] )
		{
			const int maxLandmarks = Min( 8, numClusters - 1 );
			idList<uint16, TAG_AAS> minToLandmarks;
			idList<byte, TAG_AAS> isLandmark;
			idList<uint16, TAG_AAS> dist;
			std::vector<c2AltHeapNode_t> heap;
			heap.reserve( ( size_t )Min( numClusters * 2, 8192 ) );
			minToLandmarks.SetNum( numClusters );
			isLandmark.SetNum( numClusters );
			dist.SetNum( numClusters );
			for( int c = 0; c < numClusters; c++ )
			{
				minToLandmarks[c] = 0xFFFFu;
				isLandmark[c] = 0;
			}

			auto clusterHasStaticEdge = [&]( int c ) -> bool
			{
				const int pBegin = connClusterPortalOff[c];
				const int pEnd = connClusterPortalOff[c + 1];
				for( int idx = pBegin; idx < pEnd; idx++ )
				{
					const int q = connClusterPortalIds[idx];
					if( portalMinEnter[q] == 0xFFFFu )
					{
						continue;
					}
					const int pArea = file->GetPortal( q ).areaNum;
					if( pArea > 0 && pArea < numAreas && ( ( file->GetArea( pArea ).travelFlags & ~TFL_INVALID ) & ~mask ) == 0 )
					{
						return true;
					}
				}
				return ( connDirectOff[p].Num() > c + 1 && connDirectOff[p][c + 1] > connDirectOff[p][c] );
			};

			auto heapPush = [&]( uint32 d, int cl )
			{
				size_t idx = heap.size();
				const c2AltHeapNode_t node = { d, cl };
				heap.push_back( node );
				while( idx > 0 )
				{
					const size_t parent = ( idx - 1 ) >> 1;
					if( heap[parent].dist <= heap[idx].dist )
					{
						break;
					}
					const c2AltHeapNode_t tmp = heap[parent];
					heap[parent] = heap[idx];
					heap[idx] = tmp;
					idx = parent;
				}
			};
			auto heapPop = [&]() -> c2AltHeapNode_t
			{
				const c2AltHeapNode_t top = heap[0];
				const size_t lastIdx = heap.size() - 1;
				heap[0] = heap[lastIdx];
				heap.pop_back();
				size_t idx = 0;
				for( ;; )
				{
					const size_t left = ( idx << 1 ) + 1;
					if( left >= lastIdx )
					{
						break;
					}
					size_t smallest = left;
					const size_t right = left + 1;
					if( right < lastIdx && heap[right].dist < heap[left].dist )
					{
						smallest = right;
					}
					if( heap[idx].dist <= heap[smallest].dist )
					{
						break;
					}
					const c2AltHeapNode_t tmp = heap[idx];
					heap[idx] = heap[smallest];
					heap[smallest] = tmp;
					idx = smallest;
				}
				return top;
			};

			int startCluster = -1;
			for( int c = 1; c < numClusters; c++ )
			{
				if( clusterHasStaticEdge( c ) )
				{
					startCluster = c;
					break;
				}
			}

			if( startCluster > 0 )
			{
				connAltDist[p].SetNum( maxLandmarks * numClusters );
				int numPlaced = 0;
				for( int k = 0; k < maxLandmarks && startCluster > 0; k++ )
				{
					isLandmark[startCluster] = 1;
					for( int c = 0; c < numClusters; c++ )
					{
						dist[c] = 0xFFFFu;
					}
					dist[startCluster] = 0u;
					heap.clear();
					heapPush( 0u, startCluster );

					while( !heap.empty() )
					{
						const c2AltHeapNode_t cur = heapPop();
						const int c = cur.cluster;
						if( cur.dist > ( uint32 )dist[c] )
						{
							continue;
						}

						const int pBegin = connClusterPortalOff[c];
						const int pEnd = connClusterPortalOff[c + 1];
						for( int idx = pBegin; idx < pEnd; idx++ )
						{
							const int q = connClusterPortalIds[idx];
							const uint16 edgeW = portalMinEnter[q];
							if( edgeW == 0xFFFFu )
							{
								continue;
							}
							const aasPortal_t& portal = file->GetPortal( q );
							if( portal.areaNum <= 0 || portal.areaNum >= numAreas )
							{
								continue;
							}
							if( ( ( file->GetArea( portal.areaNum ).travelFlags & ~TFL_INVALID ) & ~mask ) != 0 )
							{
								continue;
							}
							const int otherC = ( portal.clusters[0] == c ) ? portal.clusters[1] : portal.clusters[0];
							if( otherC > 0 && otherC < numClusters )
							{
								uint32 nd = cur.dist + ( uint32 )edgeW;
								if( nd > 65534u )
								{
									nd = 65534u;
								}
								if( nd < ( uint32 )dist[otherC] )
								{
									dist[otherC] = ( uint16 )nd;
									heapPush( nd, otherC );
								}
							}
						}

						if( connDirectOff[p].Num() > c + 1 )
						{
							const int dBegin = connDirectOff[p][c];
							const int dEnd = connDirectOff[p][c + 1];
							for( int idx = dBegin; idx < dEnd; idx++ )
							{
								const int otherC = connDirectAdj[p][idx];
								if( otherC > 0 && otherC < numClusters && cur.dist < ( uint32 )dist[otherC] )
								{
									dist[otherC] = ( uint16 )cur.dist;
									heapPush( cur.dist, otherC );
								}
							}
						}
					}

					uint16* const rowDst = connAltDist[p].Ptr() + k * numClusters;
					memcpy( rowDst, dist.Ptr(), ( size_t )numClusters * sizeof( uint16 ) );
					for( int c = 1; c < numClusters; c++ )
					{
						if( dist[c] < minToLandmarks[c] )
						{
							minToLandmarks[c] = dist[c];
						}
					}
					numPlaced = k + 1;

					// Farthest-point selection for next landmark (deterministic smallest-index tie break).
					int nextCluster = -1;
					uint16 bestDist = 0u;
					for( int c = 1; c < numClusters; c++ )
					{
						if( isLandmark[c] == 0 && minToLandmarks[c] != 0xFFFFu && minToLandmarks[c] > bestDist )
						{
							bestDist = minToLandmarks[c];
							nextCluster = c;
						}
					}
					if( nextCluster < 0 )
					{
						for( int c = 1; c < numClusters; c++ )
						{
							if( isLandmark[c] == 0 && minToLandmarks[c] == 0xFFFFu && clusterHasStaticEdge( c ) )
							{
								nextCluster = c;
								break;
							}
						}
					}
					startCluster = nextCluster;
				}
				connAltNumLandmarks[p] = numPlaced;
				connAltDist[p].SetNum( numPlaced * numClusters );
				connAltDist[p].Condense();
			}
		}
	}

	connBuilt = true;

	if( census )
	{
		const uint64 endUs = Sys_Microseconds();
		const uint64 connUs = ( endUs > startUs ) ? ( endUs - startUs ) : 0;
		int64 connBytes = ( int64 )connClusterPortalOff.Allocated() + ( int64 )connClusterPortalIds.Allocated() + ( int64 )connBfsQueue.Allocated();
		for( int p = 0; p < AAS_CONN_NUM_PROFILES; p++ )
		{
			connBytes += ( int64 )connNodes[p].Allocated() + ( int64 )connDirectOff[p].Allocated() +
						 ( int64 )connDirectAdj[p].Allocated() + ( int64 )dynClusterComp[p].Allocated() +
						 ( int64 )connAltDist[p].Allocated();
		}
		common->Printf( "aasLoadCensus [c2]: %s setupConnectivityUs=%llu connBytes=%lld (%.2f MB) numAreas=%d\n",
						file->GetName(),
						( unsigned long long )connUs,
						( long long )connBytes,
						( double )connBytes / ( 1024.0 * 1024.0 ),
						numAreas );
	}
}

/*
============
idAASLocal::EnsureDynClusterComp

WP-AD6 Module C2: Rebuild dynamic cluster components keyed on portalGraphRev in O(V + E).
Uses dedicated connBfsQueue only (never touches areaUpdate[] or portalUpdate[]).
============
*/
void idAASLocal::EnsureDynClusterComp( int p ) const
{
	if( !connBuilt || file == NULL || p < 0 || p >= AAS_CONN_NUM_PROFILES )
	{
		return;
	}
	if( dynClusterCompRev[p] == portalGraphRev )
	{
		return;
	}

	const int numClusters = file->GetNumClusters();
	const int numAreas = file->GetNumAreas();
	if( dynClusterComp[p].Num() != numClusters )
	{
		dynClusterComp[p].SetNum( numClusters );
	}
	if( numClusters <= 1 )
	{
		if( numClusters == 1 )
		{
			dynClusterComp[p][0] = 0u;
		}
		dynClusterCompRev[p] = portalGraphRev;
		return;
	}

	memset( dynClusterComp[p].Ptr(), 0, ( size_t )numClusters * sizeof( uint32 ) );
	if( connClusterPortalOff.Num() < numClusters + 1 )
	{
		return;
	}
	if( connBfsQueue.Num() < numClusters )
	{
		connBfsQueue.SetNum( numClusters );
	}

	const int mask = ( p == 0 ) ? ( TFL_WALK | TFL_AIR ) : ( TFL_WALK | TFL_AIR | TFL_FLY );
	int* const queueBuf = connBfsQueue.Ptr();
	uint32 compId = 0u;

	for( int startC = 1; startC < numClusters; startC++ )
	{
		if( dynClusterComp[p][startC] != 0u )
		{
			continue;
		}
		compId++;
		dynClusterComp[p][startC] = compId;
		int qHead = 0;
		int qTail = 0;
		queueBuf[qTail++] = startC;
		while( qHead < qTail )
		{
			const int c = queueBuf[qHead++];
			const int pBegin = connClusterPortalOff[c];
			const int pEnd = connClusterPortalOff[c + 1];
			for( int idx = pBegin; idx < pEnd; idx++ )
			{
				const int q = connClusterPortalIds[idx];
				const aasPortal_t& portal = file->GetPortal( q );
				if( portal.areaNum <= 0 || portal.areaNum >= numAreas )
				{
					continue;
				}
				if( ( file->GetArea( portal.areaNum ).travelFlags & ~mask ) != 0 )
				{
					continue;
				}
				const int otherC = ( portal.clusters[0] == c ) ? portal.clusters[1] : portal.clusters[0];
				if( otherC > 0 && otherC < numClusters && dynClusterComp[p][otherC] == 0u )
				{
					dynClusterComp[p][otherC] = compId;
					queueBuf[qTail++] = otherC;
				}
			}
			if( connDirectOff[p].Num() > c + 1 )
			{
				const int dBegin = connDirectOff[p][c];
				const int dEnd = connDirectOff[p][c + 1];
				for( int idx = dBegin; idx < dEnd; idx++ )
				{
					const int otherC = connDirectAdj[p][idx];
					if( otherC > 0 && otherC < numClusters && dynClusterComp[p][otherC] == 0u )
					{
						dynClusterComp[p][otherC] = compId;
						queueBuf[qTail++] = otherC;
					}
				}
			}
		}
	}

	dynClusterCompRev[p] = portalGraphRev;
}

/*
============
idAASLocal::IsProvablyUnreachable

WP-AD6 Module C2: O(1) static + portal-epoch connectivity pre-check (zero false negatives).
============
*/
bool idAASLocal::IsProvablyUnreachable( int areaNum, int goalAreaNum, int travelFlags ) const
{
	if( !connBuilt || file == NULL )
	{
		return false;
	}
	const int numAreas = file->GetNumAreas();
	if( areaNum <= 0 || areaNum >= numAreas || goalAreaNum <= 0 || goalAreaNum >= numAreas || areaNum == goalAreaNum )
	{
		return false;
	}

	const int p = GetConnProfileIndex( travelFlags );
	if( p < 0 )
	{
		return false;
	}

	// Stock ignores !portalCache->travelTimes[-clusterNum] on portal starts when aas_runtimeFixes == 0.
	const int startCluster = file->GetArea( areaNum ).cluster;
	if( startCluster < 0 && !aas_runtimeFixes.GetBool() )
	{
		return false;
	}

	// Static checks (valid for ALL areas including cluster <= 0) via single 8-byte record read per endpoint.
	const aasConnNode_t nodeStart = connNodes[p][areaNum];
	if( ( nodeStart.topoAndOut & AAS_CONN_OUT_EDGE_BIT ) == 0u || nodeStart.weakCompId == 0u )
	{
		return true;
	}
	const aasConnNode_t nodeGoal = connNodes[p][goalAreaNum];
	if( nodeGoal.weakCompId == 0u || nodeStart.weakCompId != nodeGoal.weakCompId )
	{
		return true;
	}
	if( ( nodeStart.topoAndOut & AAS_CONN_TOPO_MASK ) > ( nodeGoal.topoAndOut & AAS_CONN_TOPO_MASK ) )
	{
		return true;
	}

	// Dynamic cluster-level check (treating BOTH start and goal endpoints as open).
	if( !connDynamicValid[p] )
	{
		return false;
	}
	const int goalCluster = file->GetArea( goalAreaNum ).cluster;
	if( startCluster == 0 || goalCluster == 0 )
	{
		return false;
	}

	const int numClusters = file->GetNumClusters();
	const int numPortals = file->GetNumPortals();
	if( numClusters <= 1 )
	{
		return false;
	}

	int startClusters[2];
	int numStartClusters = 0;
	if( startCluster > 0 )
	{
		if( startCluster < numClusters )
		{
			startClusters[numStartClusters++] = startCluster;
		}
	}
	else
	{
		const int portalNum = -startCluster;
		if( portalNum <= 0 || portalNum >= numPortals )
		{
			return false;
		}
		const aasPortal_t& pStart = file->GetPortal( portalNum );
		if( pStart.clusters[0] <= 0 || pStart.clusters[0] >= numClusters ||
			pStart.clusters[1] <= 0 || pStart.clusters[1] >= numClusters )
		{
			return false;
		}
		startClusters[numStartClusters++] = pStart.clusters[0];
		if( pStart.clusters[1] != pStart.clusters[0] )
		{
			startClusters[numStartClusters++] = pStart.clusters[1];
		}
	}

	int goalClusters[2];
	int numGoalClusters = 0;
	if( goalCluster > 0 )
	{
		if( goalCluster < numClusters )
		{
			goalClusters[numGoalClusters++] = goalCluster;
		}
	}
	else
	{
		const int portalNum = -goalCluster;
		if( portalNum <= 0 || portalNum >= numPortals )
		{
			return false;
		}
		const aasPortal_t& pGoal = file->GetPortal( portalNum );
		if( pGoal.clusters[0] <= 0 || pGoal.clusters[0] >= numClusters ||
			pGoal.clusters[1] <= 0 || pGoal.clusters[1] >= numClusters )
		{
			return false;
		}
		goalClusters[numGoalClusters++] = pGoal.clusters[0];
		if( pGoal.clusters[1] != pGoal.clusters[0] )
		{
			goalClusters[numGoalClusters++] = pGoal.clusters[1];
		}
	}

	if( numStartClusters == 0 || numGoalClusters == 0 )
	{
		return false;
	}

	for( int i = 0; i < numStartClusters; i++ )
	{
		for( int j = 0; j < numGoalClusters; j++ )
		{
			if( startClusters[i] == goalClusters[j] )
			{
				return false;
			}
		}
	}

	EnsureDynClusterComp( p );
	if( dynClusterCompRev[p] != portalGraphRev || dynClusterComp[p].Num() < numClusters )
	{
		return false;
	}

	for( int i = 0; i < numStartClusters; i++ )
	{
		const uint32 scComp = dynClusterComp[p][startClusters[i]];
		if( scComp == 0u )
		{
			return false;
		}
		for( int j = 0; j < numGoalClusters; j++ )
		{
			const uint32 gcComp = dynClusterComp[p][goalClusters[j]];
			if( gcComp == 0u || scComp == gcComp )
			{
				return false;
			}
		}
	}
	return true;
}

/*
============
idAASLocal::C2DetourHook_s

WP-AD6 Module C2: Pruning + admissible cluster ALT heuristic callback for idAASRouter LocalDetour.
============
*/
bool idAASLocal::C2DetourHook_s( void* ctx, int areaNum, int goalAreaNum, int travelFlags, int& outHeuristic )
{
	outHeuristic = 0;
	const idAASLocal* const self = static_cast<const idAASLocal*>( ctx );
	if( self == NULL || self->file == NULL || !self->connBuilt || !aas_unreachableReject.GetBool() || self->c2Verifying )
	{
		return true;
	}
	const int numAreas = self->file->GetNumAreas();
	if( areaNum <= 0 || areaNum >= numAreas || goalAreaNum <= 0 || goalAreaNum >= numAreas || areaNum == goalAreaNum )
	{
		return true;
	}
	if( self->IsProvablyUnreachable( areaNum, goalAreaNum, travelFlags ) )
	{
		return false;
	}

	const int p = GetConnProfileIndex( travelFlags );
	if( p >= 0 && self->connAltNumLandmarks[p] > 0 )
	{
		const int numClusters = self->file->GetNumClusters();
		const int numPortals = self->file->GetNumPortals();
		const int cA = self->file->GetArea( areaNum ).cluster;
		const int cG = self->file->GetArea( goalAreaNum ).cluster;

		int sC[2], numS = 0;
		if( cA > 0 && cA < numClusters )
		{
			sC[numS++] = cA;
		}
		else if( cA < 0 && -cA < numPortals )
		{
			const aasPortal_t& pA = self->file->GetPortal( -cA );
			if( pA.clusters[0] > 0 && pA.clusters[0] < numClusters ) { sC[numS++] = pA.clusters[0]; }
			if( pA.clusters[1] > 0 && pA.clusters[1] < numClusters && pA.clusters[1] != pA.clusters[0] ) { sC[numS++] = pA.clusters[1]; }
		}

		int gC[2], numG = 0;
		if( cG > 0 && cG < numClusters )
		{
			gC[numG++] = cG;
		}
		else if( cG < 0 && -cG < numPortals )
		{
			const aasPortal_t& pG = self->file->GetPortal( -cG );
			if( pG.clusters[0] > 0 && pG.clusters[0] < numClusters ) { gC[numG++] = pG.clusters[0]; }
			if( pG.clusters[1] > 0 && pG.clusters[1] < numClusters && pG.clusters[1] != pG.clusters[0] ) { gC[numG++] = pG.clusters[1]; }
		}

		if( numS > 0 && numG > 0 )
		{
			const int numL = self->connAltNumLandmarks[p];
			const uint16* const alt = self->connAltDist[p].Ptr();
			int minBound = -1;
			for( int si = 0; si < numS; si++ )
			{
				for( int gi = 0; gi < numG; gi++ )
				{
					int pairBound = 0;
					if( sC[si] != gC[gi] )
					{
						for( int k = 0; k < numL; k++ )
						{
							const uint16 dA = alt[k * numClusters + sC[si]];
							const uint16 dG = alt[k * numClusters + gC[gi]];
							if( dA != 0xFFFFu && dG != 0xFFFFu )
							{
								const int diff = ( dA > dG ) ? ( int )( dA - dG ) : ( int )( dG - dA );
								if( diff > pairBound )
								{
									pairBound = diff;
								}
							}
						}
					}
					if( minBound < 0 || pairBound < minBound )
					{
						minBound = pairBound;
					}
				}
			}
			outHeuristic = ( minBound > 0 ) ? minBound : 0;
		}
	}
	return true;
}

