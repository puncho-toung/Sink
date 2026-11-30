/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Phillip Melnichenko

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "dmap.h"
#include <algorithm>	// std::sort, std::push_heap, std::pop_heap
#include <cstdint>
#include <functional>	// std::greater
#include <unordered_map>
#include <utility>
#include <vector>

/*
  Phase 2C 2C-7 K1 and K2, the mapper kit's two dmap checks (plans/map-graph/phase2c/stages/2C-7/00-PLAN.md, WP7.1, WP7.2).

  K1, the unsealed visportal. The area flood (FloodAreaLeafs) does not cross a portal that lies on a visportal brush side
  or a visportal triangle. When the flood reaches the leaf behind such a portal by another way, through a gap beside,
  under or over the visportal, both sides end in one area and the visportal separates nothing there; dmap said nothing.
  The world's flood records every refusal once (PortalCheckRecord, from the portal's front leaf); PortalCheck groups the
  refusals by visportal (its brush side, or its triangles' polygon), and a group with a fragment whose two leafs share an
  area is a finding: "seals nothing" when every fragment is bypassed, else "bypassed at m of n". For the first
  PORTALCHECK_MAX_FILES findings it finds the shortest way around (A* over the centres of the area's unrefused portals,
  from the fragment's front leaf to its back leaf, at most PORTALCHECK_MAX_SEARCH portals a way and
  PORTALCHECK_MAX_SEARCHES a compile), the gap (the first point of that way on the visportal's plane outside every
  fragment of the visportal) and writes the way as maps/<map>_visportal<k>.pts, a point file TrenchBroom loads. The
  refusals are recorded, not asked again here, because FindSideForPortal removes the hulls of a brush's other portal sides
  when it answers (not a pure question).
  The second kind, the opening: only a visportal brush's visportal faces split the tree, and FindSideForPortal matches a
  portal by its plane, not its extent. With the visportal material on one face, a refused fragment can reach past the
  brush into the open; its two sides stay two areas, but the .proc portal is the brush face (or the triangles' hull), so
  the part outside it is a hole between two areas that no portal covers. A visportal with such a fragment (and none
  bypassed) is a finding too: "leaves an opening", the gap = the centre of the largest part outside every inter-area
  portal of the two areas and every touching coplanar visportal face, the point file a line from the fragment to the
  gap. When all of it lies on a touching coplanar visportal brush, dmap made one portal for the two areas and that brush
  got none: the finding names it, "gets no portal" (fix round 2, Fable review). A bypassed visportal whose gap is a
  portal on its own face is a BSP sliver (another brush's plane within a unit of the face): the line says so. A world
  visportal brush that no refused portal names "makes no portal" (in solid, outside the map, or beside a touching
  coplanar visportal that took its portal).

  K2, the portal summary: one line over the inter-area portals the .proc gets: areas, iaps, the game's PVS portals
  P = 2 x iaps, the largest area degree, the most iaps on one area pair, the sum of the squared area degrees and stock's
  dense passage bound, B = portalVisBytes x sum d(a)^2 (each PVS portal into area a makes at most d(a) passages of
  portalVisBytes; the game's build packs them, n33: B 531 MB, packed 49 MB), and a warning when P is over the game's
  g_pvsMaxPortals default (the game then builds no PVS).

  Neither changes the tree, the areas, the inter-area portals or any output of the compile but the point files.
*/

idCVar dmap_portalCheck( "dmap_portalCheck", "1", CVAR_TOOL | CVAR_BOOL, "after the area flood, warn about every visportal the flood went around (both sides in one area), with the gap and the way around as a point file maps/<map>_visportal<k>.pts, and print the 'portal summary' line; 0 = neither (the outputs are the same either way)" );

static const int PORTALCHECK_MAX_FILES = 16;	// point files, maps/<map>_visportal0.pts to _visportal15.pts
static const int PORTALCHECK_MAX_LINES = 32;	// detailed warnings; the rest are counted
static const int PORTALCHECK_MAX_SEARCH = 1 << 16;		// portals one way around may settle
static const int PORTALCHECK_MAX_SEARCHES = 1 << 17;	// portals the ways around of one compile may settle (about 0.1 s)
static const int PORTALCHECK_PVS_MAX_PORTALS = 40960;	// the game's g_pvsMaxPortals default (d3xp/Pvs.cpp)
static const float PORTALCHECK_PLANE_EPSILON = 0.1f;
static const float PORTALCHECK_OPENING_EPSILON = 1.0f;	// a fragment's part outside its .proc portal by less is not an opening

bool dmapPortalRecording = false;

struct portalRefusal_t
{
	uPortal_t*			p;
	const side_t*		side;		// the visportal brush side, NULL for a visportal triangle
	const uBrush_t*		brush;		// the side's brush (editor numbering), NULL for a triangle
	int					polygonId;	// the triangle's polygon, when side is NULL
};

struct portalGroup_t
{
	int					first;			// its first refusal (record order)
	int					fragments;		// refused fragments of this visportal
	int					bypassed;		// fragments whose two leafs are in one area
	int					representative;	// the first bypassed fragment's refusal, -1 = none
	int					opening;		// with none bypassed: the first fragment that leaves an opening, -1 = none
	int					openingKind;	// PortalCheckOpening's answer for it: 1 an opening, 2 a neighbour without a portal
	idVec3				gap;			// the opening's gap, or the neighbour's face centre
	const uBrush_t*		neighbour;		// kind 2: the touching coplanar visportal brush that got no portal
};

static idList<portalRefusal_t> portalRefusals;

static bool SameVisportal( const portalRefusal_t& a, const portalRefusal_t& b )
{
	return a.side == b.side && ( a.side != NULL || a.polygonId == b.polygonId );
}

// a hash key for lookups only: every result is ordered by the record order, never by this key
static int VisportalKey( const portalRefusal_t& r )
{
	if( r.side )
	{
		const uint64 v = ( uint64 )( uintptr_t )r.side;
		return ( int )( ( v >> 4 ) ^ ( v >> 24 ) );
	}
	return r.polygonId;
}

static int PortalKey( const uPortal_t* p )
{
	const uint64 v = ( uint64 )( uintptr_t )p;
	return ( int )( ( v >> 4 ) ^ ( v >> 24 ) );
}

static int PortalCheckPointerKey( const void* q )
{
	const uint64 v = ( uint64 )( uintptr_t )q;
	return ( int )( ( v >> 4 ) ^ ( v >> 24 ) );
}

/*
================
PortalCheckBegin

FloodAreas, for the world entity, before the flood
================
*/
void PortalCheckBegin()
{
	portalRefusals.Clear();
	dmapPortalRecording = dmap_portalCheck.GetBool();
}

/*
================
PortalCheckRecord

FloodAreaLeafs, once a refused portal (from its front leaf)
================
*/
void PortalCheckRecord( uPortal_t* p, const side_t* side, const uBrush_t* brush, const mapTri_t* tri )
{
	// grow by doubling: the list's own step of 16 would copy it once every 16 records
	if( portalRefusals.Num() == portalRefusals.NumAllocated() )
	{
		portalRefusals.Resize( Max( 1024, portalRefusals.NumAllocated() * 2 ) );
	}
	portalRefusal_t& r = portalRefusals.Alloc();
	r.p = p;
	r.side = side;
	r.brush = brush;
	r.polygonId = tri ? tri->polygonId : 0;
}

/*
================
PortalCheckStaleFiles

dmap's start, beside the .lin: the point files a former compile of the map wrote
================
*/
void PortalCheckStaleFiles()
{
	for( int k = 0; k < PORTALCHECK_MAX_FILES; k++ )
	{
		fileSystem->RemoveFile( va( "%s_visportal%i.pts", dmapGlobals.mapFileBase, k ) );
	}
}

/*
================
PortalCheckSummary

K2: one line over the inter-area portals, and the warning past the game's portal limit
================
*/
static void PortalCheckSummary( const uEntity_t* e, int unsealed )
{
	const int numAreas = e->numAreas;
	const int numIaps = interAreaPortals.Num();

	std::vector<int64> degree( Max( numAreas, 0 ), 0 );
	std::vector<int64> pairs;
	pairs.reserve( numIaps );
	int badIaps = 0;
	for( int i = 0; i < numIaps; i++ )
	{
		int a = interAreaPortals[i].area0;
		int b = interAreaPortals[i].area1;
		if( a < 0 || b < 0 || a >= numAreas || b >= numAreas || a == b )
		{
			badIaps++;
			continue;
		}
		degree[a]++;
		degree[b]++;
		if( a > b )
		{
			std::swap( a, b );
		}
		pairs.push_back( ( ( int64 )a << 32 ) | ( int64 )b );
	}

	int64 sumDeg2 = 0;
	int64 maxDeg = 0;
	int maxDegArea = -1;
	for( int i = 0; i < numAreas; i++ )
	{
		sumDeg2 += degree[i] * degree[i];	// an iap joins two different areas, so degree <= numIaps < 2^31 and the sum <= 2 x numIaps^2 < 2^63
		if( maxDegArea < 0 || degree[i] > maxDeg )
		{
			maxDeg = degree[i];
			maxDegArea = i;
		}
	}

	std::sort( pairs.begin(), pairs.end() );
	int64 maxPair = 0;
	int pair0 = -1, pair1 = -1;
	for( size_t begin = 0; begin < pairs.size(); )
	{
		size_t end = begin + 1;
		while( end < pairs.size() && pairs[end] == pairs[begin] )
		{
			end++;
		}
		if( ( int64 )( end - begin ) > maxPair )
		{
			maxPair = ( int64 )( end - begin );
			pair0 = ( int )( pairs[begin] >> 32 );
			pair1 = ( int )( pairs[begin] & 0xFFFFFFFF );
		}
		begin = end;
	}

	// the game's PVS: two portals an iap, portalVisBytes as idPVS::Init has it; passageBound is stock's dense bound
	const int64 pvsPortals = 2 * ( int64 )numIaps;
	const int64 portalVisBytes = ( ( pvsPortals + 31 ) & ~( int64 )31 ) >> 3;
	int64 passageBound = INT64_MAX;
	if( portalVisBytes == 0 || sumDeg2 <= INT64_MAX / portalVisBytes )
	{
		passageBound = portalVisBytes * sumDeg2;
	}

	common->Printf( "portal summary areas %i iaps %i pvsPortals %lld maxDeg %lld (area %i) maxPair %lld (areas %i %i) sumDeg2 %lld passageBoundKB %lld unsealed %i\n",
					numAreas, numIaps, pvsPortals, maxDeg, maxDegArea, maxPair, pair0, pair1, sumDeg2, passageBound >> 10, unsealed );
	if( badIaps > 0 )
	{
		common->Warning( "portal summary: %i inter-area portals with an area out of range or the same area on both sides were left out", badIaps );
	}
	if( pvsPortals > PORTALCHECK_PVS_MAX_PORTALS )
	{
		common->Warning( "portal summary: %lld PVS portals (2 x iaps) is over the game's g_pvsMaxPortals default, %i: the game builds no PVS for this map (every area sees every area); area %i has the most inter-area portals, %lld",
						 pvsPortals, PORTALCHECK_PVS_MAX_PORTALS, maxDegArea, maxDeg );
	}
}

/*
================
PortalCheckEligible

a portal the way around may cross: both leafs free, in the area, and no visportal on it
================
*/
static bool PortalCheckEligible( const uPortal_t* q, int area, const idHashIndex& refusedHash )
{
	if( !Portal_Passable( const_cast<uPortal_t*>( q ) ) )
	{
		return false;
	}
	if( q->nodes[0]->area != area || q->nodes[1]->area != area )
	{
		return false;
	}
	for( int i = refusedHash.First( PortalKey( q ) ); i != -1; i = refusedHash.Next( i ) )
	{
		if( portalRefusals[i].p == q )
		{
			return false;
		}
	}
	return true;
}

struct portalPathNode_t
{
	const uPortal_t*	p;
	idVec3				center;
	double				dist;		// the way from the fragment's centre to this centre
	double				rest;		// the straight line from this centre back to the fragment's centre
	int					parent;
	bool				settled;
};

/*
================
PortalCheckWayAround

The shortest way from the front leaf of refusal rep's portal to its back leaf through the area's eligible portals,
weights the distances between portal centres; the first and last point are the fragment's centre. A*: a portal's
estimate is the straight line back to the fragment's centre, which never overestimates the rest of a way and never drops
by more than an edge's length, so the shortest way is found as Dijkstra would find it, after fewer portals. Ties go to
the portal found first (leaf portal lists in their order), so the way is the same on every run. 1 = found, 0 = there is
none, -1 = not found within maxSettled settled portals; settled = the portals settled.
================
*/
static int PortalCheckWayAround( const portalRefusal_t& rep, const idHashIndex& refusedHash, int maxSettled, int& settled, idList<idVec3>& way )
{
	way.Clear();
	settled = 0;
	const uPortal_t* start = rep.p;
	const int area = start->nodes[0]->area;
	const node_t* startLeaf = start->nodes[0];
	const node_t* endLeaf = start->nodes[1];
	const idVec3 c0 = start->winding->GetCenter();

	std::vector<portalPathNode_t> nodes;
	std::unordered_map<const uPortal_t*, int> nodeIndex;	// looked up only, never walked: the order is the nodes'
	typedef std::pair<double, int> heapItem_t;			// ( dist + rest, node )
	std::vector<heapItem_t> heap;
	std::greater<heapItem_t> later;

	auto nodeFor = [&]( const uPortal_t* q ) -> int
	{
		const auto found = nodeIndex.emplace( q, ( int )nodes.size() );
		if( !found.second )
		{
			return found.first->second;
		}
		portalPathNode_t n;
		n.p = q;
		n.center = q->winding->GetCenter();
		n.dist = idMath::INFINITUM;
		n.rest = ( n.center - c0 ).Length();
		n.parent = -1;
		n.settled = false;
		nodes.push_back( n );
		return ( int )nodes.size() - 1;
	};

	int s;
	for( const uPortal_t* q = startLeaf->portals; q; q = q->next[s] )
	{
		s = ( q->nodes[1] == startLeaf );
		if( !PortalCheckEligible( q, area, refusedHash ) )
		{
			continue;
		}
		const int i = nodeFor( q );
		const double d = nodes[i].rest;
		if( d < nodes[i].dist )
		{
			nodes[i].dist = d;
			heap.push_back( heapItem_t( d + nodes[i].rest, i ) );
			std::push_heap( heap.begin(), heap.end(), later );
		}
	}

	double best = idMath::INFINITUM;
	int target = -1;
	while( !heap.empty() )
	{
		std::pop_heap( heap.begin(), heap.end(), later );
		const heapItem_t top = heap.back();
		heap.pop_back();
		const int i = top.second;
		if( nodes[i].settled || top.first > nodes[i].dist + nodes[i].rest )
		{
			continue;	// an older entry of a node since reached by a shorter way
		}
		if( top.first > best )
		{
			break;
		}
		if( settled >= maxSettled )
		{
			return -1;
		}
		nodes[i].settled = true;
		settled++;
		const uPortal_t* cur = nodes[i].p;
		const idVec3 curCenter = nodes[i].center;
		const double curDist = nodes[i].dist;
		if( cur->nodes[0] == endLeaf || cur->nodes[1] == endLeaf )
		{
			const double total = curDist + nodes[i].rest;
			if( total < best )
			{
				best = total;
				target = i;
			}
		}
		for( int side = 0; side < 2; side++ )
		{
			const node_t* leaf = cur->nodes[side];
			for( const uPortal_t* q = leaf->portals; q; q = q->next[s] )
			{
				s = ( q->nodes[1] == leaf );
				if( q == cur || !PortalCheckEligible( q, area, refusedHash ) )
				{
					continue;
				}
				const int j = nodeFor( q );	// may grow nodes: no reference into it is held here
				if( nodes[j].settled )
				{
					continue;
				}
				const double d = curDist + ( nodes[j].center - curCenter ).Length();
				if( d < nodes[j].dist )
				{
					nodes[j].dist = d;
					nodes[j].parent = i;
					heap.push_back( heapItem_t( d + nodes[j].rest, j ) );
					std::push_heap( heap.begin(), heap.end(), later );
				}
			}
		}
	}
	if( target < 0 )
	{
		return 0;
	}

	idList<int> chain;
	for( int i = target; i != -1; i = nodes[i].parent )
	{
		chain.Append( i );
	}
	way.Append( c0 );
	for( int i = chain.Num() - 1; i >= 0; i-- )
	{
		way.Append( nodes[chain[i]].center );
	}
	way.Append( c0 );
	return 1;
}

/*
================
PortalCheckInsideVisportal

true when the point, on the plane, lies on one of the visportal's refused fragments
================
*/
static bool PortalCheckInsideVisportal( const idList<int>& fragments, const idPlane& plane, const idVec3& point )
{
	for( int f = 0; f < fragments.Num(); f++ )
	{
		const uPortal_t* q = portalRefusals[fragments[f]].p;
		if( q->winding && q->winding->PointInside( plane.Normal(), point, PORTALCHECK_PLANE_EPSILON ) )
		{
			return true;
		}
	}
	return false;
}

/*
================
PortalCheckGap

the first point of the way on the visportal's plane outside every fragment of the visportal (wayPoint true: a portal
of the way lies on the plane there); else the first crossing of the plane outside them; else the first crossing at all
================
*/
static bool PortalCheckGap( const idList<idVec3>& way, const idList<int>& fragments, const idPlane& plane, idVec3& gap, bool& wayPoint )
{
	wayPoint = false;
	for( int i = 1; i + 1 < way.Num(); i++ )
	{
		if( idMath::Fabs( plane.Distance( way[i] ) ) <= PORTALCHECK_PLANE_EPSILON && !PortalCheckInsideVisportal( fragments, plane, way[i] ) )
		{
			gap = way[i];
			wayPoint = true;
			return true;
		}
	}
	bool found = false;
	for( int i = 0; i + 1 < way.Num(); i++ )
	{
		const float a = plane.Distance( way[i] );
		const float b = plane.Distance( way[i + 1] );
		if( ( a > PORTALCHECK_PLANE_EPSILON && b < -PORTALCHECK_PLANE_EPSILON ) || ( a < -PORTALCHECK_PLANE_EPSILON && b > PORTALCHECK_PLANE_EPSILON ) )
		{
			const idVec3 crossing = way[i] + ( way[i + 1] - way[i] ) * ( a / ( a - b ) );
			if( !PortalCheckInsideVisportal( fragments, plane, crossing ) )
			{
				gap = crossing;
				return true;
			}
			if( !found )
			{
				gap = crossing;
				found = true;
			}
		}
	}
	return found;
}

// a hash key for an unordered area pair, lookups only
static int PortalCheckPairKey( int a, int b )
{
	if( a > b )
	{
		std::swap( a, b );
	}
	return ( int )( ( ( unsigned int )a * 65599u ) ^ ( unsigned int )b );
}

static bool PortalCheckSamePair( const interAreaPortal_t& iap, int a, int b )
{
	return ( iap.area0 == a && iap.area1 == b ) || ( iap.area0 == b && iap.area1 == a );
}

// the plane through edge e of a convex winding, perpendicular to the winding's plane, its front outside the winding
// (idWinding::PointInside's sense); false for an edge too short to have one
static bool PortalCheckEdgePlane( const idWinding& w, const idPlane& plane, int e, idPlane& edge )
{
	const idVec3 a = w[e].ToVec3();
	const idVec3 b = w[( e + 1 ) % w.GetNumPoints()].ToVec3();
	idVec3 normal = plane.Normal().Cross( b - a );
	if( normal.Normalize() < 0.001f )
	{
		return false;
	}
	edge.SetNormal( normal );
	edge.FitThroughPoint( a );
	return true;
}

// the point lies on the convex winding, within PORTALCHECK_OPENING_EPSILON
static bool PortalCheckCovered( const idWinding& w, const idVec3& point )
{
	idPlane plane;
	w.GetPlane( plane );
	if( idMath::Fabs( plane.Distance( point ) ) > PORTALCHECK_OPENING_EPSILON )
	{
		return false;
	}
	idPlane edge;
	for( int e = 0; e < w.GetNumPoints(); e++ )
	{
		if( PortalCheckEdgePlane( w, plane, e, edge ) && edge.Distance( point ) > PORTALCHECK_OPENING_EPSILON )
		{
			return false;
		}
	}
	return true;
}

/*
================
PortalCheckSubtract

the pieces become their parts outside the convex winding w by more than PORTALCHECK_OPENING_EPSILON; a piece off w's
plane stays as it is; the parts on w are freed
================
*/
static void PortalCheckSubtract( idList<idWinding*>& pieces, const idWinding& w )
{
	if( w.GetNumPoints() < 3 || pieces.Num() == 0 )
	{
		return;
	}
	idPlane plane;
	w.GetPlane( plane );
	idList<idWinding*> out;
	for( int i = 0; i < pieces.Num(); i++ )
	{
		idWinding* rest = pieces[i];
		bool coplanar = true;
		for( int k = 0; k < rest->GetNumPoints() && coplanar; k++ )
		{
			coplanar = idMath::Fabs( plane.Distance( ( *rest )[k].ToVec3() ) ) <= PORTALCHECK_OPENING_EPSILON;
		}
		if( !coplanar )
		{
			out.Append( rest );
			continue;
		}
		idPlane edge;
		for( int e = 0; e < w.GetNumPoints() && rest != NULL; e++ )
		{
			if( !PortalCheckEdgePlane( w, plane, e, edge ) )
			{
				continue;
			}
			idWinding* outside = rest->Copy()->Clip( edge, PORTALCHECK_OPENING_EPSILON );
			if( outside != NULL )
			{
				out.Append( outside );
				rest = rest->Clip( -edge, PORTALCHECK_OPENING_EPSILON );	// NULL when nothing is left inside this edge
			}
		}
		delete rest;
	}
	pieces = out;
}

static float PortalCheckArea( const idList<idWinding*>& pieces )
{
	float area = 0.0f;
	for( int i = 0; i < pieces.Num(); i++ )
	{
		area += pieces[i]->GetArea();
	}
	return area;
}

/*
================
PortalCheckOpening

refusal ref's fragment joins two different areas. What of it lies outside the winding the .proc gets for its visportal
(the brush side's winding, or the triangles' hull) and outside every other inter-area portal of the same two areas on
its plane, by more than PORTALCHECK_OPENING_EPSILON, is a hole no portal covers. 0 = none. 1 = an opening: gap = the
centre of its largest part. 2 = all of it lies on the face of a touching coplanar visportal brush in the fragment's two
leafs, which got no portal of its own (dmap makes one portal per visportal side and area pair): gap = its face's
centre. neighbour = the first such brush that covered a part (with 1 too), else NULL.
================
*/
static int PortalCheckOpening( const portalRefusal_t& ref, const idHashIndex& pairHash, idVec3& gap, const uBrush_t*& neighbour )
{
	neighbour = NULL;
	const uPortal_t* p = ref.p;
	const int a0 = p->nodes[0]->area;
	const int a1 = p->nodes[1]->area;
	const int key = PortalCheckPairKey( a0, a1 );
	const idWinding* own = ref.side ? ref.side->winding : NULL;
	if( !ref.side )
	{
		for( int i = pairHash.First( key ); i != -1; i = pairHash.Next( i ) )
		{
			const interAreaPortal_t& iap = interAreaPortals[i];
			if( iap.side == NULL && iap.polygonId == ref.polygonId && PortalCheckSamePair( iap, a0, a1 ) )
			{
				own = &iap.w;
				break;
			}
		}
	}
	if( own == NULL || own->GetNumPoints() < 3 || p->winding == NULL )
	{
		return 0;
	}

	// most fragments lie on their portal: no winding is cut for them
	idPlane plane;
	own->GetPlane( plane );
	idPlane edge;
	bool inside = true;
	for( int e = 0; e < own->GetNumPoints() && inside; e++ )
	{
		if( !PortalCheckEdgePlane( *own, plane, e, edge ) )
		{
			continue;
		}
		for( int k = 0; k < p->winding->GetNumPoints() && inside; k++ )
		{
			inside = edge.Distance( ( *p->winding )[k].ToVec3() ) <= PORTALCHECK_OPENING_EPSILON;
		}
	}
	if( inside )
	{
		return 0;
	}

	idList<idWinding*> pieces;
	pieces.Append( p->winding->Copy() );
	PortalCheckSubtract( pieces, *own );
	for( int i = pairHash.First( key ); i != -1 && pieces.Num() > 0; i = pairHash.Next( i ) )
	{
		const interAreaPortal_t& iap = interAreaPortals[i];
		const idWinding* w = iap.side ? iap.side->winding : &iap.w;
		if( w != own && w != NULL && PortalCheckSamePair( iap, a0, a1 ) )
		{
			PortalCheckSubtract( pieces, *w );
		}
	}

	// the visportal faces on this plane of the other visportal brushes in the fragment's two leafs
	idVec3 neighbourAt = vec3_origin;
	for( int n = 0; n < 2 && ref.side != NULL && pieces.Num() > 0; n++ )
	{
		for( const uBrush_t* b = p->nodes[n]->brushlist; b != NULL && pieces.Num() > 0; b = b->next )
		{
			const uBrush_t* orig = b->original;
			if( !( b->contents & CONTENTS_AREAPORTAL ) || orig == NULL )
			{
				continue;
			}
			for( int j = 0; j < orig->numsides && pieces.Num() > 0; j++ )
			{
				const side_t* s = &orig->sides[j];
				if( s == ref.side || s->winding == NULL || !( s->material->GetContentFlags() & CONTENTS_AREAPORTAL ) ||
						( s->planenum & ~1 ) != ( ref.side->planenum & ~1 ) )
				{
					continue;
				}
				const float before = PortalCheckArea( pieces );
				PortalCheckSubtract( pieces, *s->winding );
				if( neighbour == NULL && PortalCheckArea( pieces ) < before - PORTALCHECK_OPENING_EPSILON )
				{
					neighbour = orig;
					neighbourAt = s->winding->GetCenter();
				}
			}
		}
	}

	int found = 0;
	if( pieces.Num() > 0 )
	{
		int largest = 0;
		for( int i = 1; i < pieces.Num(); i++ )
		{
			if( pieces[i]->GetArea() > pieces[largest]->GetArea() )
			{
				largest = i;
			}
		}
		gap = pieces[largest]->GetCenter();
		found = 1;
	}
	else if( neighbour != NULL )
	{
		gap = neighbourAt;
		found = 2;
	}
	pieces.DeleteContents( true );
	return found;
}

/*
================
PortalCheckWriteWay

a TrenchBroom point file: one "x y z" line a point, as LeakFile writes the .lin
================
*/
static bool PortalCheckWriteWay( const char* fileName, const idList<idVec3>& way )
{
	const char* ospath = fileSystem->RelativePathToOSPath( fileName );
	FILE* f = fopen( ospath, "w" );
	if( !f )
	{
		return false;
	}
	for( int i = 0; i < way.Num(); i++ )
	{
		fprintf( f, "%f %f %f\n", way[i].x, way[i].y, way[i].z );
	}
	const bool failed = ferror( f ) != 0;
	return fclose( f ) == 0 && !failed;	// a full disk is "not written", not a short file named as written
}

/*
================
PortalCheck

ProcessModel, for the world entity, right after FloodAreas (the leaf portals and areas are as the flood left them)
================
*/
void PortalCheck( uEntity_t* e )
{
	dmapPortalRecording = false;
	if( !dmap_portalCheck.GetBool() )
	{
		portalRefusals.Clear();
		return;
	}

	// group the refusals by visportal, in the order the flood met them
	const int numRefusals = portalRefusals.Num();
	idHashIndex groupHash( 1024, Max( 1024, numRefusals ) );
	idHashIndex refusedHash( 4096, Max( 1024, numRefusals ) );
	idList<portalGroup_t> groups;
	idList<int> groupOf;
	groupOf.SetNum( numRefusals );
	for( int r = 0; r < numRefusals; r++ )
	{
		const portalRefusal_t& ref = portalRefusals[r];
		refusedHash.Add( PortalKey( ref.p ), r );
		const int key = VisportalKey( ref );
		int g = -1;
		for( int h = groupHash.First( key ); h != -1; h = groupHash.Next( h ) )
		{
			if( SameVisportal( portalRefusals[groups[h].first], ref ) )
			{
				g = h;
				break;
			}
		}
		if( g < 0 )
		{
			if( groups.Num() == groups.NumAllocated() )
			{
				groups.Resize( Max( 256, groups.NumAllocated() * 2 ) );
			}
			portalGroup_t& n = groups.Alloc();
			n.first = r;
			n.fragments = 0;
			n.bypassed = 0;
			n.representative = -1;
			n.opening = -1;
			n.openingKind = 0;
			n.neighbour = NULL;
			g = groups.Num() - 1;
			groupHash.Add( key, g );
		}
		groupOf[r] = g;
		portalGroup_t& group = groups[g];
		group.fragments++;
		if( ref.p->nodes[0]->area == ref.p->nodes[1]->area )
		{
			group.bypassed++;
			if( group.representative < 0 )
			{
				group.representative = r;
			}
		}
	}

	// the openings: of a visportal with none bypassed, the first fragment between two areas that reaches past its .proc
	// portal into the open; else the first that reaches onto a touching coplanar visportal without a portal
	if( numRefusals > 0 )
	{
		const int numIaps = interAreaPortals.Num();
		int pairHashSize = 1024;
		while( pairHashSize < numIaps )
		{
			pairHashSize <<= 1;
		}
		idHashIndex pairHash( pairHashSize, Max( 1024, numIaps ) );
		for( int i = 0; i < numIaps; i++ )
		{
			pairHash.Add( PortalCheckPairKey( interAreaPortals[i].area0, interAreaPortals[i].area1 ), i );
		}
		for( int r = 0; r < numRefusals; r++ )
		{
			const portalRefusal_t& ref = portalRefusals[r];
			portalGroup_t& group = groups[groupOf[r]];
			if( group.bypassed > 0 || group.openingKind == 1 || ref.p->nodes[0]->area == ref.p->nodes[1]->area )
			{
				continue;
			}
			idVec3 gap;
			const uBrush_t* neighbour = NULL;
			const int kind = PortalCheckOpening( ref, pairHash, gap, neighbour );
			if( kind == 1 || ( kind == 2 && group.openingKind == 0 ) )
			{
				group.opening = r;
				group.openingKind = kind;
				group.gap = gap;
			}
			if( neighbour != NULL && group.neighbour == NULL )
			{
				group.neighbour = neighbour;
			}
		}
	}

	// the findings, in group order
	idList<int> findings;
	for( int g = 0; g < groups.Num(); g++ )
	{
		if( groups[g].bypassed > 0 || groups[g].opening >= 0 )
		{
			findings.Append( g );
		}
	}

	idList<int> fragments;
	idList<idVec3> way;
	int files = 0;
	int searchLeft = PORTALCHECK_MAX_SEARCHES;
	for( int f = 0; f < findings.Num() && f < PORTALCHECK_MAX_LINES; f++ )
	{
		const portalGroup_t& group = groups[findings[f]];
		const bool opening = ( group.bypassed == 0 );
		const portalRefusal_t& rep = portalRefusals[opening ? group.opening : group.representative];
		const bool noPortal = ( opening && group.openingKind == 2 );	// the finding is the neighbour brush
		idStr repName;
		if( rep.side )
		{
			repName = va( "entity %i brush %i", rep.brush ? rep.brush->entitynum : -1, rep.brush ? rep.brush->brushnum : -1 );
		}
		else
		{
			repName = va( "triangle polygon %i", rep.polygonId );
		}
		const idStr name = noPortal ? idStr( va( "entity %i brush %i", group.neighbour->entitynum, group.neighbour->brushnum ) ) : repName;
		idStr kind;
		if( noPortal )
		{
			kind = "gets no portal";
		}
		else if( opening )
		{
			kind = "leaves an opening";
		}
		else if( group.bypassed == group.fragments )
		{
			kind = "seals nothing";
		}
		else
		{
			kind = va( "bypassed at %i of %i", group.bypassed, group.fragments );
		}
		const idVec3 at = noPortal ? group.gap : rep.p->winding->GetCenter();
		const int area = rep.p->nodes[0]->area;
		if( f >= PORTALCHECK_MAX_FILES )
		{
			common->Warning( "visportal %s at ( %s ) %s, area %i", name.c_str(), at.ToString(), kind.c_str(), area );
			continue;
		}

		if( opening )
		{
			// the point file: a line from the refused fragment to the gap (to the neighbour's face for kind 2)
			way.Clear();
			way.Append( rep.p->winding->GetCenter() );
			way.Append( group.gap );
			const idStr fileName = va( "%s_visportal%i.pts", dmapGlobals.mapFileBase, files );
			const bool written = PortalCheckWriteWay( fileName, way );
			files += written ? 1 : 0;
			if( noPortal )
			{
				common->Warning( "visportal %s at ( %s ) %s, area %i: it touches coplanar visportal %s, and dmap made one portal for areas %i and %i, that brush's face; put a post between them or merge them, path %s%s",
								 name.c_str(), at.ToString(), kind.c_str(), area, repName.c_str(), area, rep.p->nodes[1]->area, fileName.c_str(), written ? "" : " (not written)" );
			}
			else
			{
				common->Warning( "visportal %s at ( %s ) %s, area %i: gap at ( %s ), path %s%s (no portal covers the gap between areas %i and %i)%s", name.c_str(), at.ToString(), kind.c_str(), area,
								 group.gap.ToString(), fileName.c_str(), written ? "" : " (not written)", area, rep.p->nodes[1]->area,
								 group.neighbour ? va( "; touching coplanar visportal entity %i brush %i got no portal either: put a post between them or merge them", group.neighbour->entitynum, group.neighbour->brushnum ) : "" );
			}
			continue;
		}

		fragments.Clear();
		for( int r = group.first; r < numRefusals; r++ )
		{
			if( groupOf[r] == findings[f] )
			{
				fragments.Append( r );
			}
		}
		const int budget = Min( PORTALCHECK_MAX_SEARCH, searchLeft );
		int settled = 0;
		const int found = PortalCheckWayAround( rep, refusedHash, budget, settled, way );
		searchLeft -= settled;
		if( found < 0 )
		{
			common->Warning( "visportal %s at ( %s ) %s, area %i: way around not searched past %i portals", name.c_str(), at.ToString(), kind.c_str(), area, budget );
			continue;
		}
		if( found == 0 )
		{
			common->Warning( "visportal %s at ( %s ) %s, area %i: no way around found", name.c_str(), at.ToString(), kind.c_str(), area );
			continue;
		}
		idVec3 gap;
		bool wayPoint = false;
		const bool hasGap = PortalCheckGap( way, fragments, rep.p->plane, gap, wayPoint );
		// a portal of the way lies on the visportal's own face, outside every refused fragment: the flood crossed the face
		// through a sliver of a leaf, where another brush's plane passes within a unit of it (no opening in the map)
		const bool sliver = hasGap && wayPoint && rep.side != NULL && rep.side->winding != NULL && PortalCheckCovered( *rep.side->winding, gap );
		const idStr fileName = va( "%s_visportal%i.pts", dmapGlobals.mapFileBase, files );
		const bool written = PortalCheckWriteWay( fileName, way );
		files += written ? 1 : 0;
		common->Warning( "visportal %s at ( %s ) %s, area %i: %s%s%s, path %s%s%s", name.c_str(), at.ToString(), kind.c_str(), area,
						 hasGap ? "gap at ( " : "gap not found", hasGap ? gap.ToString() : "", hasGap ? " )" : "", fileName.c_str(), written ? "" : " (not written)",
						 sliver ? " (the gap is on the visportal's own face: the flood crossed it through a BSP sliver where another brush's plane passes within a unit of the face, not an opening in the map; moving the visportal or that brush by a unit cures it)" : "" );
	}
	if( findings.Num() > PORTALCHECK_MAX_LINES )
	{
		common->Warning( "visportal check: %i more visportals are bypassed, leave an opening or get no portal (the first %i are named above)", findings.Num() - PORTALCHECK_MAX_LINES, PORTALCHECK_MAX_LINES );
	}

	// the world's visportal brushes that no refused portal names (and no finding names as a neighbour): no part of their
	// visportal faces lies between two open leafs
	idList<const uBrush_t*> named;
	idHashIndex namedHash( 1024, Max( 1024, numRefusals ) );
	for( int r = 0; r < numRefusals; r++ )
	{
		if( portalRefusals[r].brush != NULL )
		{
			namedHash.Add( PortalCheckPointerKey( portalRefusals[r].brush ), named.Append( portalRefusals[r].brush ) );
		}
	}
	for( int g = 0; g < groups.Num(); g++ )
	{
		if( groups[g].neighbour != NULL )
		{
			namedHash.Add( PortalCheckPointerKey( groups[g].neighbour ), named.Append( groups[g].neighbour ) );
		}
	}
	int noPortals = 0;
	for( const primitive_t* prim = e->primitives; prim != NULL; prim = prim->next )
	{
		const uBrush_t* b = prim->brush;
		if( b == NULL || !( b->contents & CONTENTS_AREAPORTAL ) )
		{
			continue;
		}
		bool isNamed = false;
		for( int h = namedHash.First( PortalCheckPointerKey( b ) ); h != -1 && !isNamed; h = namedHash.Next( h ) )
		{
			isNamed = ( named[h] == b );
		}
		if( isNamed )
		{
			continue;
		}
		if( noPortals < PORTALCHECK_MAX_LINES )
		{
			common->Warning( "visportal entity %i brush %i at ( %s ) makes no portal: no refused portal names it (inside solid or outside the map, or it touches a coplanar visportal that took its portal: put a post between them or merge them)",
							 b->entitynum, b->brushnum, b->bounds.GetCenter().ToString() );
		}
		noPortals++;
	}
	if( noPortals > PORTALCHECK_MAX_LINES )
	{
		common->Warning( "visportal check: %i more visportals make no portal", noPortals - PORTALCHECK_MAX_LINES );
	}

	PortalCheckSummary( e, findings.Num() + noPortals );

	portalRefusals.Clear();
}
