/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.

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

#include "AASBuild_local.h"
#include "AASAirSplit.h"

//puncho start - Phase 2C 2C-6 WP6.4: the air split (rule (A) of plans/map-graph/phase2c/stages/2C-6/00-PLAN.md section 3,
// at the place the old plan's WP6.4 had it: after MergeLeafNodes, before the last portal merge and melt).
//
// Over open terrain MergeLeafNodes melts the air above the ground into one leaf node whose portals touch every leaf node
// below it: P5 measured 2,571 distinct neighbours on one cell-eq of Voronoi terrain and 10,579 on four (plans/single-map/
// 2C/P5/RESULTS.md section 5). In a fly type every neighbour is one fly reachability out of that area (AASReach.cpp: one
// a face to a distinct area), so the area passes the game's cap (MAX_REACH_PER_AREA) as the map grows; and the portal
// merge and melt that follow are quadratic in one leaf node's portals (MergeLeafNodePortals, MeltFlood: most of the AAS
// create time above one cell-eq). The air split cuts such a leaf node with axial planes on the 512 / 256 / 128 / 64 grid,
// each chosen by the drafted chooser (AASAirSplit.h, M6.5: the plane that leaves the fewest distinct neighbours on its
// worse side), until each piece has at most aas_airSplitTrigger / 2 neighbours. Only pure air is cut: no floor, no liquid,
// no other contents. A leaf node that several branches share after the merge is split in place (idBrushBSPNode::Split
// turns it into an internal node, so every branch that pointed at it reaches the pieces). A cut can add a neighbour to a
// leaf node beside it, so the census runs again over every pure-air leaf node until none is over the trigger, or nothing
// more can be cut.
//
// The census counts a leaf node's distinct neighbours before StoreFile: a pure-air area's reachabilities in a fly type are
// its distinct face neighbours (Astra 2's check on real files, the 2C-6 plan section 10), and a leaf node has at least
// the neighbours its area has (StoreFile only drops degenerate faces). When no pure-air leaf node is over the trigger,
// nothing is touched: the compile is the one without the split, byte for byte.
//
// aas_airSplit 0 is the compile as it was; 1 (default) cuts in the types with fly reachabilities (aas48), where the degree
// is the game's cap; 2 cuts in every type (the walk types' air areas have no reachabilities: there it only shortens the
// compile, the melt of the big air node).
idCVar aas_airSplit( "aas_airSplit", "1", CVAR_TOOL | CVAR_INTEGER, "the AAS compiler cuts a pure-air leaf node with more than aas_airSplitTrigger distinct neighbours into pieces of at most half that (Phase 2C 2C-6): 0 = off (the compile as before), 1 = in types with fly reachabilities, 2 = in every type", 0, 2 );
idCVar aas_airSplitTrigger( "aas_airSplitTrigger", "1024", CVAR_TOOL | CVAR_INTEGER, "aas_airSplit cuts a pure-air leaf node with more distinct neighbours than this; the pieces get at most half of it", 64, MAX_REACH_PER_AREA );

// the depth a leaf node may gain from the split, the tree depth the game loads (MAX_AAS_TREE_DEPTH) less two, the rounds
static const int AIR_SPLIT_MAX_ADDED_DEPTH = 24;
static const int AIR_SPLIT_MAX_DEPTH = MAX_AAS_TREE_DEPTH - 2;
static const int AIR_SPLIT_MAX_ROUNDS = 8;

// the work of one AirSplit: lists reused from one leaf node to the next (no allocation once they have grown)
struct airSplitWork_t
{
	idList<const idBrushBSPNode*>	neighbours;
	idList<aasc::AirPortal>			portals;
	idList<uint32_t>				seen[2];
	uint32_t						epoch;
	int								target;
	int								depthLimit;		// AIR_SPLIT_MAX_ADDED_DEPTH, or less in a deep tree
	int								splits;
	int								maxAddedDepth;
	int								stopsNoPlane;
	int								stopsDepth;
};

/*
============
IsPureAirLeaf

  a leaf node with no contents but the bounding box bits (no solid, water, cluster portal, obstacle, teleporter), no floor
============
*/
static bool IsPureAirLeaf( const idBrushBSPNode* node )
{
	int s;

	if( node->GetChild( 0 ) || node->GetChild( 1 ) )
	{
		return false;
	}
	if( node->GetContents() & ( ( 1 << AREACONTENTS_BBOX_BIT ) - 1 ) )
	{
		return false;
	}
	if( node->GetFlags() & ( AREA_FLOOR | AREA_LEDGE | AREA_LADDER | AREA_LIQUID ) )
	{
		return false;
	}
	for( const idBrushBSPPortal* p = node->GetPortals(); p; p = p->Next( s ) )
	{
		s = ( p->GetNode( 1 ) == node );
		if( p->GetFlags() & FACE_FLOOR )
		{
			return false;
		}
	}
	return true;
}

/*
============
AirLeafNeighbours

  the distinct leaf nodes that are not solid at the other side of a leaf node's portals, sorted by address; their number
============
*/
static int AirLeafNeighbours( const idBrushBSPNode* node, idList<const idBrushBSPNode*>& neighbours )
{
	int s;

	neighbours.SetNum( 0 );
	for( const idBrushBSPPortal* p = node->GetPortals(); p; p = p->Next( s ) )
	{
		s = ( p->GetNode( 1 ) == node );
		const idBrushBSPNode* other = p->GetNode( !s );
		if( !( other->GetContents() & AREACONTENTS_SOLID ) )
		{
			neighbours.Append( other );
		}
	}
	std::sort( neighbours.Ptr(), neighbours.Ptr() + neighbours.Num() );
	const int num = int( std::unique( neighbours.Ptr(), neighbours.Ptr() + neighbours.Num() ) - neighbours.Ptr() );
	neighbours.SetNum( num );
	return num;
}

/*
============
CollectAirLeaves_r

  every pure-air leaf node once (NODE_VISITED; the caller removes it); returns the tree's depth below node
============
*/
static int CollectAirLeaves_r( idBrushBSPNode* node, idList<idBrushBSPNode*>& leaves )
{
	if( !node || ( node->GetContents() & AREACONTENTS_SOLID ) )
	{
		return 0;
	}
	if( node->GetChild( 0 ) || node->GetChild( 1 ) )
	{
		return 1 + Max( CollectAirLeaves_r( node->GetChild( 0 ), leaves ), CollectAirLeaves_r( node->GetChild( 1 ), leaves ) );
	}
	if( !( node->GetFlags() & NODE_VISITED ) )
	{
		node->SetFlag( NODE_VISITED );
		if( IsPureAirLeaf( node ) )
		{
			leaves.Append( node );
		}
	}
	return 0;
}

/*
============
SplitAirLeaf_r

  cuts a pure-air leaf node until each piece has at most work.target distinct neighbours, the chooser finds no plane that
  lowers the worse side, or the added depth reaches work.depthLimit
============
*/
static void SplitAirLeaf_r( idBrushBSPNode* node, int added, airSplitWork_t& work )
{
	int s;

	const int degree = AirLeafNeighbours( node, work.neighbours );
	if( degree <= work.target )
	{
		return;
	}
	if( added >= work.depthLimit )
	{
		work.stopsDepth++;
		return;
	}

	// the leaf node as the chooser's mirror: one entry a portal, the neighbour's index in the sorted list + 1 (0 = solid)
	work.portals.SetNum( 0 );
	idBounds leafBounds;
	leafBounds.Clear();
	for( const idBrushBSPPortal* p = node->GetPortals(); p; p = p->Next( s ) )
	{
		s = ( p->GetNode( 1 ) == node );
		idBounds b;
		p->GetWinding()->GetBounds( b );
		leafBounds += b;
		aasc::AirPortal ap;
		const idBrushBSPNode* other = p->GetNode( !s );
		ap.neighbour = 0;
		if( !( other->GetContents() & AREACONTENTS_SOLID ) )
		{
			const idBrushBSPNode* const* found = std::lower_bound( work.neighbours.Ptr(), work.neighbours.Ptr() + work.neighbours.Num(), other );
			ap.neighbour = uint32_t( found - work.neighbours.Ptr() ) + 1;
		}
		for( int k = 0; k < 3; k++ )
		{
			ap.mins[k] = b[0][k];
			ap.maxs[k] = b[1][k];
		}
		work.portals.Append( ap );
	}
	aasc::AirLeaf leaf;
	for( int k = 0; k < 3; k++ )
	{
		leaf.mins[k] = leafBounds[0][k];
		leaf.maxs[k] = leafBounds[1][k];
	}
	leaf.portals = work.portals.Ptr();
	leaf.numPortals = uint32_t( work.portals.Num() );

	for( int i = 0; i < 2; i++ )
	{
		work.seen[i].AssureSize( degree + 1, 0u );
	}
	aasc::AirSplitScratch scratch;
	scratch.seen0 = work.seen[0].Ptr();
	scratch.seen1 = work.seen[1].Ptr();
	scratch.capacity = size_t( Min( work.seen[0].Num(), work.seen[1].Num() ) );
	scratch.epoch = work.epoch;

	int axis;
	float dist;
	uint32_t d0, d1;
	const bool chosen = aasc::ChooseAirSplitStamped( leaf, uint32_t( work.target ), scratch, &axis, &dist, &d0, &d1 );
	work.epoch = scratch.epoch;
	if( !chosen )
	{
		work.stopsNoPlane++;
		return;
	}

	idPlane plane;
	plane.Zero();
	plane[axis] = 1.0f;
	plane.SetDist( dist );
	if( !node->Split( plane, -1, aasCutSources ? aasCutSources->Add( AASCUT_AIR, -1, -1, plane ) : -1 ) )	//puncho - Phase 2C H3: an air split's source
	{
		work.stopsNoPlane++;
		return;
	}
	node->SetFlag( NODE_AIRSPLIT );
	work.splits++;
	work.maxAddedDepth = Max( work.maxAddedDepth, added + 1 );
	for( int i = 0; i < 2; i++ )
	{
		SplitAirLeaf_r( node->GetChild( i ), added + 1, work );
	}
}

/*
============
idAASBuild::AirSplit
============
*/
void idAASBuild::AirSplit( idBrushBSP& bsp )
{
	const int mode = aas_airSplit.GetInteger();
	if( mode == 0 || ( mode == 1 && !aasSettings->allowFlyReachabilities ) )
	{
		return;
	}
	const int startTime = Sys_Milliseconds();
	const int trigger = aas_airSplitTrigger.GetInteger();
	airSplitWork_t work;
	work.epoch = 0;
	work.target = trigger / 2;
	work.depthLimit = AIR_SPLIT_MAX_ADDED_DEPTH;
	work.splits = work.maxAddedDepth = work.stopsNoPlane = work.stopsDepth = 0;

	idList<idBrushBSPNode*> leaves;
	int maxDegreeBefore = 0, maxDegreeAfter = 0, overBefore = 0, over = 0, rounds = 0;
	for( int round = 0; ; round++ )
	{
		leaves.SetNum( 0 );
		const int treeDepth = CollectAirLeaves_r( bsp.GetRootNode(), leaves );
		bsp.GetRootNode()->RemoveFlagRecurse( NODE_VISITED );
		work.depthLimit = Min( AIR_SPLIT_MAX_ADDED_DEPTH, AIR_SPLIT_MAX_DEPTH - treeDepth );

		over = 0;
		int maxDegree = 0;
		const int splitsBefore = work.splits;
		for( int i = 0; i < leaves.Num(); i++ )
		{
			const int degree = AirLeafNeighbours( leaves[i], work.neighbours );
			maxDegree = Max( maxDegree, degree );
			if( degree <= trigger )
			{
				continue;
			}
			over++;
			if( round < AIR_SPLIT_MAX_ROUNDS )
			{
				SplitAirLeaf_r( leaves[i], 0, work );
			}
		}
		if( round == 0 )
		{
			maxDegreeBefore = maxDegree;
			overBefore = over;
		}
		maxDegreeAfter = maxDegree;
		if( over == 0 || work.splits == splitsBefore || round >= AIR_SPLIT_MAX_ROUNDS )
		{
			break;
		}
		rounds = round + 1;
	}

	common->Printf( "aas %s airSplit areas %d splits %d depth +%d maxOut %d (before %d) rounds %d stops %d %d left %d ms %d\n",
					aasSettings->fileExtension.c_str(), overBefore, work.splits, work.maxAddedDepth, maxDegreeAfter, maxDegreeBefore,
					rounds, work.stopsNoPlane, work.stopsDepth, over, Sys_Milliseconds() - startTime );
	if( over )
	{
		common->Warning( "aas %s airSplit: %d pure-air leaf node(s) keep more than %d distinct neighbours (no plane lowers them, or the depth limit)",
						 aasSettings->fileExtension.c_str(), over, trigger );
	}
}
//puncho end - Phase 2C 2C-6 WP6.4
