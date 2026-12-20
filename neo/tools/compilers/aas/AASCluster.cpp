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

#include "../../../aas/AASFile.h"
#include "../../../aas/AASFile_local.h"
#include "AASCluster.h"

//puncho start - P2b.3.8
idCVar aas_fixInvalidPortals( "aas_fixInvalidPortals", "0", CVAR_TOOL | CVAR_BOOL, "remove one-sided cluster portals using the opposite face area" );
//puncho end - P2b.3.8
//puncho start - Phase 2C AAS clusters
idCVar aas_keepPortalContents( "aas_keepPortalContents", "1", CVAR_TOOL | CVAR_BOOL, "with aas_fixInvalidPortals 0: 1 = a cluster portal area keeps its other contents bits ( water, obstacle, the bounding boxes ); 0 = only its portal bit, as stock" );
idCVar aas_clusterGroups( "aas_clusterGroups", "1", CVAR_TOOL | CVAR_BOOL, "clustering: 1 = portal areas joined by reachabilities act as one portal ( a visportal over uneven ground is many areas ), each such group keeps only a cut between its two clusters, and a pocket only that group encloses joins it; 0 = every portal area alone, as stock" );
//puncho end - Phase 2C AAS clusters
//puncho start - R5 speed
idCVar aas_clusterFast( "aas_clusterFast", "1", CVAR_TOOL | CVAR_BOOL, "clustering: 1 = a portal area's portal comes from a table, and a cluster's areas are numbered from the flood's own list; 0 = the searches over all portals and all areas as they were; changes no output" );
idCVar aas_clusterCheck( "aas_clusterCheck", "0", CVAR_TOOL | CVAR_BOOL, "clustering with aas_clusterFast 1: also runs the old searches and stops when they give something else" );
// tests only: aas_fault ( AASReach.cpp ) 2 and 3 plant a fault here. A retail build has no such cvar and plants nothing
#ifndef ID_RETAIL
extern idCVar aas_fault;
#endif
static int AAS_ClusterFault()
{
#ifndef ID_RETAIL
	return aas_fault.GetInteger();
#else
	return 0;
#endif
}
//puncho end - R5 speed

//puncho start - Phase 2C AAS clusters
/*
================
idAASCluster::UpdatePortal

A flood of clusterNum has met the portal area areaNum. Alone ( aas_clusterGroups 0, or an area in no group ) it is the
stock step, UpdatePortalArea. In a group every member takes the cluster at once, during this cluster's flood, so the
cluster's block of portalIndex stays in one piece and every member always holds the same clusters in the same slots:
the first member speaks for the group. If it has two other clusters already, the group meets a third: nothing
changes, the group is dissolved ( its members act alone from the next pass on, with a warning that says where ) and the
flood goes on, so that one flood finds every such group; Build then floods again ( dissolvedInFlood ).
================
*/
bool idAASCluster::UpdatePortal( int areaNum, int clusterNum )
{
	if( !groups || groupOf[areaNum] < 0 )
	{
		return UpdatePortalArea( areaNum, clusterNum );
	}
	const int g = groupOf[areaNum];
	const int first = groupList[groupFirst[g]];
	if( alone[first] )
	{
		return true;	// dissolved earlier in this flood: a barrier until the next pass
	}
	const int portalNum = areaPortal[first];
	if( portalNum <= 0 || portalNum >= file->portals.Num() || file->portals[portalNum].areaNum != first )
	{
		return UpdatePortalArea( first, clusterNum );	// a bad table entry: the stock step names it and stops
	}
	const aasPortal_t& portal = file->portals[portalNum];
	if( portal.clusters[0] == clusterNum || portal.clusters[1] == clusterNum )
	{
		return true;
	}
	if( portal.clusters[0] && portal.clusters[1] )
	{
		DissolveGroup( g, areaNum, "meet a third cluster" );
		dissolvedInFlood = true;
		return true;
	}
	for( int k = groupFirst[g]; k < groupFirst[g + 1]; k++ )
	{
		UpdatePortalArea( groupList[k], clusterNum );
	}
	return true;
}

/*
================
idAASCluster::DissolveGroup

The members of group g act alone from the next pass on ( stock's rules, TestPortals ). The warning names the place: the
member a third cluster's flood met, or the area no flood reached. Curtains that meet without a post between them make one
group that meets three or more clusters.
================
*/
void idAASCluster::DissolveGroup( int g, int areaNum, const char* why )
{
	for( int k = groupFirst[g]; k < groupFirst[g + 1]; k++ )
	{
		alone[groupList[k]] = 1;
	}
	numDissolved++;
	const idVec3 at = file->areas[areaNum].bounds.GetCenter();
	common->Warning( "aas cluster groups: %d portal areas joined by reachabilities %s near ( %.0f %.0f %.0f ); they act alone, as stock clustering treats them ( visportals that meet without a post between them? )",
					 groupFirst[g + 1] - groupFirst[g], why, at.x, at.y, at.z );
}
//puncho end - Phase 2C AAS clusters

/*
================
idAASCluster::UpdatePortalArea

//puncho - Phase 2C AAS clusters: the stock idAASCluster::UpdatePortal, renamed; UpdatePortal above calls it
================
*/
bool idAASCluster::UpdatePortalArea( int areaNum, int clusterNum )
{
	int portalNum;
	aasPortal_t* portal;

	// find the portal for this area
	//puncho start - R5 speed: CreatePortals wrote every portal area's first portal into areaPortal. The search below
	// stays for aas_clusterFast 0, and aas_clusterCheck runs it beside the table
	if( aas_clusterFast.GetBool() )
	{
		portalNum = areaPortal[areaNum];
		if( portalNum == 0 )
		{
			// no portal: where the search ends
			portalNum = file->portals.Num();
		}
		else if( portalNum < 0 || portalNum >= file->portals.Num() || file->portals[portalNum].areaNum != areaNum )
		{
			common->Error( "areaPortal: area %d is given portal %d of %d, which is not the area's", areaNum, portalNum, file->portals.Num() );
			return true;
		}
		if( aas_clusterCheck.GetBool() )
		{
			int searched;
			for( searched = 1; searched < file->portals.Num(); searched++ )
			{
				if( file->portals[searched].areaNum == areaNum )
				{
					break;
				}
			}
			if( searched != portalNum )
			{
				common->Error( "aas_clusterCheck: area %d: the table gives portal %d, the search %d", areaNum, portalNum, searched );
			}
		}
	}
	else
	{
		//puncho end - R5 speed
	for( portalNum = 1; portalNum < file->portals.Num(); portalNum++ )
	{
		if( file->portals[portalNum].areaNum == areaNum )
		{
			break;
		}
	}
	//puncho - R5 speed: the end of the else above; the search's own lines stay where they were
	}

	if( portalNum >= file->portals.Num() )
	{
		common->Error( "no portal for area %d", areaNum );
		return true;
	}

	portal = &file->portals[portalNum];

	// if the portal is already fully updated
	if( portal->clusters[0] == clusterNum )
	{
		return true;
	}
	if( portal->clusters[1] == clusterNum )
	{
		return true;
	}
	// if the portal has no front cluster yet
	if( !portal->clusters[0] )
	{
		portal->clusters[0] = clusterNum;
	}
	// if the portal has no back cluster yet
	else if( !portal->clusters[1] )
	{
		portal->clusters[1] = clusterNum;
	}
	else
	{
		// remove the cluster portal flag contents
		file->areas[areaNum].contents &= ~AREACONTENTS_CLUSTERPORTAL;
		return false;
	}

	// set the area cluster number to the negative portal number
	file->areas[areaNum].cluster = -portalNum;

	// add the portal to the cluster using the portal index
	file->portalIndex.Append( portalNum );
	file->clusters[clusterNum].numPortals++;
	return true;
}

/*
================
idAASCluster::FloodClusterAreas

//puncho - R2 widening: this was FloodClusterAreas_r, which called itself once per area. One cluster of an
outdoor map holds nearly every area, and at 10,102 areas in one cluster the calls did not fit the 1 MB stack
of a Windows build. The same walk with its frames in an array: the areas are entered, and the portals
updated, in the order the calls did it, so the file written is the same. An area gets its cluster number
once, so there are never more frames than areas.
================
*/
bool idAASCluster::FloodClusterAreas( int areaNum, int clusterNum )
{
	aasArea_t* area;
	aasFace_t* face;
	int faceNum, nextAreaNum, numFrames, maxFrames;
	bool enter, result;
	aasFloodFrame_t* frames, *frame;

	//puncho - R5 speed: frameList is a member, sized once in Build ( it was made new for every cluster ); the
	// frames are written before they are read, and the member is freed with this object, also when common->Error throws
	maxFrames = frameList.Num();
	frames = frameList.Ptr();
	numFloodAreas = 0;
	bool faultSkip = ( AAS_ClusterFault() == 2 );	// tests only, see where an area gets its cluster number
	numFrames = 0;
	result = true;
	nextAreaNum = areaNum;
	enter = true;

	while( true )
	{
		if( enter )
		{
			// what one call did before it went on to the neighbours
			enter = false;
			area = &file->areas[nextAreaNum];

			// if the area is already part of a cluster
			if( area->cluster > 0 )
			{
				if( area->cluster != clusterNum )
				{
					// there's a reachability going from one cluster to another only in one direction
					common->Error( "cluster %d touched cluster %d at area %d\r\n", clusterNum, area->cluster, nextAreaNum );
					result = false;
					break;
				}
			}
			// if this area is a cluster portal
			else if( area->contents & AREACONTENTS_CLUSTERPORTAL )
			{
				if( !UpdatePortal( nextAreaNum, clusterNum ) )
				{
					result = false;
					break;
				}
			}
			else
			{
				// set the area cluster number
				area->cluster = clusterNum;
				//puncho - R5 speed: NumberClusterAreas numbers from this list. Area 0 is the dummy: the scans over all areas
				// start at area 1, so it is never listed ( no reachability leads to it either )
				if( faultSkip )
				{
					// aas_fault 2, tests only: the first area of this flood is left out; CheckClusterAreaNumbers must refuse
					faultSkip = false;
					numFaults++;
				}
				else if( nextAreaNum > 0 )
				{
					floodAreas[numFloodAreas++] = nextAreaNum;
				}

				if( numFrames >= maxFrames )
				{
					common->Error( "idAASCluster::FloodClusterAreas: more frames than areas at area %d", nextAreaNum );
					result = false;
					break;
				}
				frame = &frames[numFrames++];
				frame->areaNum = nextAreaNum;
				frame->nextFace = 0;
				frame->reach = area->legacyReach;
				frame->revReach = area->legacyRevReach;
			}
		}

		if( numFrames == 0 )
		{
			break;
		}

		// the next neighbour of the newest frame, in the order of the calls: faces, reachabilities, reversed reachabilities
		frame = &frames[numFrames - 1];
		area = &file->areas[frame->areaNum];

		if( !noFaceFlood && frame->nextFace < area->numFaces )
		{
			// use area faces to flood into adjacent areas
			faceNum = abs( file->faceIndex[area->firstFace + frame->nextFace] );
			frame->nextFace++;
			face = &file->faces[faceNum];
			if( face->areas[0] == frame->areaNum )
			{
				nextAreaNum = face->areas[1];
			}
			else
			{
				nextAreaNum = face->areas[0];
			}
			if( nextAreaNum )
			{
				enter = true;
			}
		}
		else if( frame->reach )
		{
			// use the reachabilities to flood into other areas
			nextAreaNum = frame->reach->toAreaNum;
			frame->reach = frame->reach->next;
			enter = true;
		}
		else if( frame->revReach )
		{
			// use the reversed reachabilities to flood into other areas
			nextAreaNum = frame->revReach->fromAreaNum;
			frame->revReach = frame->revReach->rev_next;
			enter = true;
		}
		else
		{
			// the call for this area would return true here
			numFrames--;
		}
	}

	return result;
}

/*
================
idAASCluster::RemoveAreaClusterNumbers
================
*/
void idAASCluster::RemoveAreaClusterNumbers()
{
	int i;

	for( i = 1; i < file->areas.Num(); i++ )
	{
		file->areas[i].cluster = 0;
	}
}

/*
================
idAASCluster::NumberClusterAreas
================
*/
void idAASCluster::NumberClusterAreas( int clusterNum )
{
	int i, k, portalNum;
	aasCluster_t* cluster;
	aasPortal_t* portal;

	cluster = &file->clusters[clusterNum];
	cluster->numAreas = 0;
	cluster->numReachableAreas = 0;

	//puncho start - R5 speed: with aas_clusterFast the two scans over the areas run over floodAreas, the areas the
	// flood gave this cluster's number, sorted ascending here: the same areas in the same order as the scans over
	// every area find, because the flood is the only code that gives an area a cluster number above 0
	const bool fast = aas_clusterFast.GetBool();
	const int numScan = fast ? numFloodAreas : file->areas.Num() - 1;
	if( fast )
	{
		std::sort( floodAreas.Ptr(), floodAreas.Ptr() + numFloodAreas );
		if( aas_clusterCheck.GetBool() )
		{
			// the check: the list against a scan over every area
			for( i = 1, k = 0; i < file->areas.Num(); i++ )
			{
				if( file->areas[i].cluster != clusterNum )
				{
					continue;
				}
				if( k >= numFloodAreas || floodAreas[k] != i )
				{
					common->Error( "aas_clusterCheck: cluster %d: area %d is not in the flood's list", clusterNum, i );
				}
				k++;
			}
			if( k != numFloodAreas )
			{
				common->Error( "aas_clusterCheck: cluster %d: the flood's list holds %d areas, the scan finds %d", clusterNum, numFloodAreas, k );
			}
		}
	}
	//puncho end - R5 speed

	// number all areas in this cluster WITH reachabilities
	for( k = 0; k < numScan; k++ )
	{
		i = fast ? floodAreas[k] : k + 1;

		if( file->areas[i].cluster != clusterNum )
		{
			continue;
		}

		if( !( file->areas[i].flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}

		file->areas[i].clusterAreaNum = cluster->numAreas++;
		cluster->numReachableAreas++;
	}

	// number all portals in this cluster WITH reachabilities
	for( i = 0; i < cluster->numPortals; i++ )
	{
		portalNum = file->portalIndex[cluster->firstPortal + i];
		portal = &file->portals[portalNum];

		if( !( file->areas[portal->areaNum].flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}

		if( portal->clusters[0] == clusterNum )
		{
			portal->clusterAreaNum[0] = cluster->numAreas++;
		}
		else
		{
			portal->clusterAreaNum[1] = cluster->numAreas++;
		}
		cluster->numReachableAreas++;
	}

	// number all areas in this cluster WITHOUT reachabilities
	for( k = 0; k < numScan; k++ )
	{
		i = fast ? floodAreas[k] : k + 1;

		if( file->areas[i].cluster != clusterNum )
		{
			continue;
		}

		if( file->areas[i].flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) )
		{
			continue;
		}

		file->areas[i].clusterAreaNum = cluster->numAreas++;
	}

	// number all portals in this cluster WITHOUT reachabilities
	for( i = 0; i < cluster->numPortals; i++ )
	{
		portalNum = file->portalIndex[cluster->firstPortal + i];
		portal = &file->portals[portalNum];

		if( file->areas[portal->areaNum].flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) )
		{
			continue;
		}

		if( portal->clusters[0] == clusterNum )
		{
			portal->clusterAreaNum[0] = cluster->numAreas++;
		}
		else
		{
			portal->clusterAreaNum[1] = cluster->numAreas++;
		}
	}
}

/*
================
idAASCluster::FindClusters
================
*/
bool idAASCluster::FindClusters()
{
	int i, clusterNum;
	aasCluster_t cluster;

	RemoveAreaClusterNumbers();

	for( i = 1; i < file->areas.Num(); i++ )
	{
		// if the area is already part of a cluster
		if( file->areas[i].cluster )
		{
			continue;
		}

		// if not flooding through faces only use areas that have reachabilities
		if( noFaceFlood )
		{
			if( !( file->areas[i].flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
			{
				continue;
			}
		}

		// if the area is a cluster portal
		if( file->areas[i].contents & AREACONTENTS_CLUSTERPORTAL )
		{
			continue;
		}

		cluster.numAreas = 0;
		cluster.numReachableAreas = 0;
		cluster.firstPortal = file->portalIndex.Num();
		cluster.numPortals = 0;
		clusterNum = file->clusters.Num();
		file->clusters.Append( cluster );

		// flood the areas in this cluster
		if( !FloodClusterAreas( i, clusterNum ) )	//puncho - R2 widening
		{
			return false;
		}

		// number the cluster areas
		NumberClusterAreas( clusterNum );
	}
	return true;
}

/*
================
idAASCluster::CreatePortals
================
*/
void idAASCluster::CreatePortals()
{
	int i;
	aasPortal_t portal;

	//puncho start - R5 speed: areaPortal[area] = the area's portal, 0 = none; UpdatePortal reads it
	areaPortal.SetNum( file->areas.Num() );
	memset( areaPortal.Ptr(), 0, areaPortal.Num() * sizeof( int ) );
	//puncho end - R5 speed
	for( i = 1; i < file->areas.Num(); i++ )
	{
		// if the area is a cluster portal
		if( file->areas[i].contents & AREACONTENTS_CLUSTERPORTAL )
		{
			portal.areaNum = i;
			portal.clusters[0] = portal.clusters[1] = 0;
			portal.maxAreaTravelTime = 0;
			//puncho - R5 speed: an area's first portal, the one the search from portal 1 finds
			if( areaPortal[i] == 0 )
			{
				areaPortal[i] = file->portals.Num();
				if( AAS_ClusterFault() == 3 )
				{
					// tests only: one too high; UpdatePortal must refuse the entry
					areaPortal[i]++;
					numFaults++;
				}
			}
			file->portals.Append( portal );
		}
	}
}

/*
================
idAASCluster::TestPortals
================
*/
bool idAASCluster::TestPortals()
{
	int i;
	aasPortal_t* portal, *portal2;
	aasArea_t* area, *area2;
	idReachability* reach;
	bool ok;

	ok = true;
	for( i = 1; i < file->portals.Num(); i++ )
	{
		portal = &file->portals[i];
		area = &file->areas[portal->areaNum];

		// if this portal was already removed
		if( !( area->contents & AREACONTENTS_CLUSTERPORTAL ) )
		{
			continue;
		}

		// may not removed this portal if it has a reachability to a removed portal
		for( reach = area->legacyReach; reach; reach = reach->next )
		{
			area2 = &file->areas[ reach->toAreaNum ];
			if( area2->contents & AREACONTENTS_CLUSTERPORTAL )
			{
				continue;
			}
			if( area2->cluster < 0 )
			{
				break;
			}
		}
		if( reach )
		{
			continue;
		}

		// may not removed this portal if it has a reversed reachability to a removed portal
		for( reach = area->legacyRevReach; reach; reach = reach->rev_next )
		{
			area2 = &file->areas[ reach->toAreaNum ];
			if( area2->contents & AREACONTENTS_CLUSTERPORTAL )
			{
				continue;
			}
			if( area2->cluster < 0 )
			{
				break;
			}
		}
		if( reach )
		{
			continue;
		}

		// portal should have two clusters set
		if( !portal->clusters[0] )
		{
			area->contents &= ~AREACONTENTS_CLUSTERPORTAL;
			ok = false;
			continue;
		}
		if( !portal->clusters[1] )
		{
			area->contents &= ~AREACONTENTS_CLUSTERPORTAL;
			ok = false;
			continue;
		}

		// this portal may not have reachabilities to a portal that doesn't seperate the same clusters
		for( reach = area->legacyReach; reach; reach = reach->next )
		{
			area2 = &file->areas[ reach->toAreaNum ];

			if( !( area2->contents & AREACONTENTS_CLUSTERPORTAL ) )
			{
				continue;
			}

			if( area2->cluster > 0 )
			{
				area2->contents &= ~AREACONTENTS_CLUSTERPORTAL;
				ok = false;
				continue;
			}

			portal2 = &file->portals[ -file->areas[ reach->toAreaNum ].cluster ];

			if( ( portal2->clusters[0] != portal->clusters[0] && portal2->clusters[0] != portal->clusters[1] ) ||
					( portal2->clusters[1] != portal->clusters[0] && portal2->clusters[1] != portal->clusters[1] ) )
			{
				area2->contents &= ~AREACONTENTS_CLUSTERPORTAL;
				ok = false;
				continue;
			}
		}
	}

	return ok;
}

//puncho start - Phase 2C AAS clusters
/*
================
idAASCluster::MakeGroups

The groups of this pass: the portal areas that are not alone, joined by reachabilities either way ( a union-find
over workA ), numbered in area order, their members listed in area order.
================
*/
void idAASCluster::MakeGroups()
{
	const int n = file->areas.Num();
	idList<int>& parent = workA;
	idList<int>& count = workB;
	auto find = [&]( int x )
	{
		while( parent[x] != x )
		{
			parent[x] = parent[parent[x]];
			x = parent[x];
		}
		return x;
	};
	auto member = [&]( int a )
	{
		return ( file->areas[a].contents & AREACONTENTS_CLUSTERPORTAL ) != 0 && !alone[a];
	};

	for( int i = 0; i < n; i++ )
	{
		parent[i] = i;
		groupOf[i] = -1;
	}
	for( int a = 1; a < n; a++ )
	{
		if( !member( a ) )
		{
			continue;
		}
		for( const idReachability* r = file->areas[a].legacyReach; r != NULL; r = r->next )
		{
			if( member( r->toAreaNum ) )
			{
				parent[find( a )] = find( r->toAreaNum );
			}
		}
	}

	// a set's number goes to its root first ( the root is always a member ), then to each member
	numGroups = 0;
	for( int a = 1; a < n; a++ )
	{
		if( !member( a ) )
		{
			continue;
		}
		const int root = find( a );
		if( groupOf[root] < 0 )
		{
			groupOf[root] = numGroups++;
		}
		groupOf[a] = groupOf[root];
	}
	numGroupsMade = Max( numGroupsMade, numGroups );

	// the members, group by group
	groupFirst.SetNum( numGroups + 1 );
	for( int g = 0; g <= numGroups; g++ )
	{
		groupFirst[g] = 0;
	}
	for( int a = 1; a < n; a++ )
	{
		if( groupOf[a] >= 0 )
		{
			groupFirst[groupOf[a] + 1]++;
		}
	}
	for( int g = 0; g < numGroups; g++ )
	{
		groupFirst[g + 1] += groupFirst[g];
		count[g] = 0;
	}
	groupList.SetNum( groupFirst[numGroups] );
	for( int a = 1; a < n; a++ )
	{
		const int g = groupOf[a];
		if( g >= 0 )
		{
			groupList[groupFirst[g] + count[g]++] = a;
		}
	}
}

/*
================
idAASCluster::AbsorbPockets

Before the flood. A region is what a flood would join: non-portal areas linked by reachabilities, from a reachable
one. A region of at most AAS_POCKET_MAX_AREAS areas whose every link to a portal area goes to members of ONE group is
that group's pocket ( a sliver of air inside a curtain, which would meet the group as a third cluster ). A group that
would meet three or more regions, all but two of them its pockets, takes those pockets in: their areas become portal
areas and so members. Any other region stays a region: a larger one ( a room, even a dead end behind the group ), and
any pocket of a group that meets fewer than three regions or more than two that are not its pockets ( that group is
dissolved by the flood, as before ). True when an area became a portal area.
================
*/
static const int AAS_POCKET_MAX_AREAS = 8;	// a sliver, not a place: k4base64's one junction was a single area
static const int AAS_GROUP_MAX_RESTARTS = 1000;	// Build: past this many passes started again by a group step, the stock loop takes over
static const long long AAS_ROUTE_COST_WARN = 2000000;	// Build: a cluster past this many portals x reachable areas gets a warning ( the user's ruling, 2026-12-01 )

bool idAASCluster::AbsorbPockets()
{
	const int n = file->areas.Num();
	if( numGroups <= 0 )
	{
		return false;
	}
	idList<int>& region = workA;			// area -> its region, -1 = none
	idList<int>& regionGroup = workB;		// region -> the one group it meets, -1 none yet, -2 more than one ( or an area alone )
	idList<int>& lastSeen = workC;			// region -> the last group that counted it
	idList<int>& meets = workD;				// group -> the regions it meets
	idList<int>& pockets = workE;			// group -> how many of those are its pockets
	idList<int>& regionSize = workF;		// region -> its areas
	idList<int>& queue = workQueue;
	auto isPortal = [&]( int a )
	{
		return ( file->areas[a].contents & AREACONTENTS_CLUSTERPORTAL ) != 0;
	};

	for( int a = 0; a < n; a++ )
	{
		region[a] = -1;
	}
	int numRegions = 0;
	for( int a = 1; a < n; a++ )
	{
		if( region[a] >= 0 || isPortal( a ) || !( file->areas[a].flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) ) )
		{
			continue;
		}
		const int c = numRegions++;
		regionGroup[c] = -1;
		lastSeen[c] = -1;
		int head = 0, tail = 0;
		region[a] = c;
		queue[tail++] = a;
		while( head < tail )
		{
			const int x = queue[head++];
			auto visit = [&]( int o )
			{
				if( isPortal( o ) )
				{
					const int g = groupOf[o];
					if( g < 0 || ( regionGroup[c] != -1 && regionGroup[c] != g ) )
					{
						regionGroup[c] = -2;
					}
					else if( regionGroup[c] == -1 )
					{
						regionGroup[c] = g;
					}
				}
				else if( region[o] < 0 )
				{
					region[o] = c;
					queue[tail++] = o;
				}
			};
			for( const idReachability* r = file->areas[x].legacyReach; r != NULL; r = r->next )
			{
				visit( r->toAreaNum );
			}
			for( const idReachability* r = file->areas[x].legacyRevReach; r != NULL; r = r->rev_next )
			{
				visit( r->fromAreaNum );
			}
		}
		regionSize[c] = tail;	// the queue held each of the region's areas once
	}

	for( int g = 0; g < numGroups; g++ )
	{
		meets[g] = 0;
		pockets[g] = 0;
		for( int k = groupFirst[g]; k < groupFirst[g + 1]; k++ )
		{
			const int m = groupList[k];
			auto see = [&]( int o )
			{
				const int c = isPortal( o ) ? -1 : region[o];
				if( c >= 0 && lastSeen[c] != g )
				{
					lastSeen[c] = g;
					meets[g]++;
					if( regionGroup[c] == g && regionSize[c] <= AAS_POCKET_MAX_AREAS )
					{
						pockets[g]++;
					}
				}
			};
			for( const idReachability* r = file->areas[m].legacyReach; r != NULL; r = r->next )
			{
				see( r->toAreaNum );
			}
			for( const idReachability* r = file->areas[m].legacyRevReach; r != NULL; r = r->rev_next )
			{
				see( r->fromAreaNum );
			}
		}
	}

	bool changed = false;
	for( int a = 1; a < n; a++ )
	{
		const int c = region[a];
		if( c < 0 || regionGroup[c] < 0 || regionSize[c] > AAS_POCKET_MAX_AREAS )
		{
			continue;
		}
		const int g = regionGroup[c];
		if( meets[g] >= 3 && meets[g] - pockets[g] == 2 )
		{
			file->areas[a].contents |= AREACONTENTS_CLUSTERPORTAL;
			alone[a] = 0;	// a struck member of a dissolved group can lie in a pocket: it joins this group, not alone ( Opus A, MAJOR 1 )
			numPocketAreas++;
			changed = true;
		}
	}
	return changed;
}

/*
================
idAASCluster::ResolveGroups

After a flood in which no group met a third cluster, so every member has its group's clusters A and B. A group that
meets fewer than two loses its portal flags ( it touches one cluster at most: nothing joins ). A group between A and
B keeps only its cut: each member goes to the side it is fewer hops from ( through the group, from the members linked
to an area of A or of B; ties to A ); the A-side members linked to a B area or a B-side member stay portal areas, and
so does any A-side member that cannot reach A without passing one of them; every other member loses the flag and
joins its side in the next flood. No area that joins A is then linked to one that joins B, and every group left meets
both. A group with a member linked to a non-portal area that no flood reached is dissolved ( the flood starts at every
reachable area and no compiled file has shown a link to an unreachable one; were it there, it could join two
clusters ). True when a portal flag or a group changed: the loop floods again.
================
*/
bool idAASCluster::ResolveGroups()
{
	idList<int>& distA = workA;
	idList<int>& distB = workB;
	idList<int>& queue = workQueue;
	bool changed = false;
	auto forLinks = [&]( int a, auto fn )
	{
		for( const idReachability* r = file->areas[a].legacyReach; r != NULL; r = r->next )
		{
			fn( r->toAreaNum );
		}
		for( const idReachability* r = file->areas[a].legacyRevReach; r != NULL; r = r->rev_next )
		{
			fn( r->fromAreaNum );
		}
	};

	for( int g = 0; g < numGroups; g++ )
	{
		const int first = groupFirst[g], last = groupFirst[g + 1];
		if( first == last )
		{
			continue;
		}
		bool unflooded = false;
		int unfloodedArea = 0;
		for( int k = first; k < last && !unflooded; k++ )
		{
			forLinks( groupList[k], [&]( int o )
			{
				if( !( file->areas[o].contents & AREACONTENTS_CLUSTERPORTAL ) && file->areas[o].cluster == 0 )
				{
					unflooded = true;
					unfloodedArea = o;
				}
			} );
		}
		if( unflooded )
		{
			DissolveGroup( g, unfloodedArea, "link an area no flood reached" );
			changed = true;
			continue;
		}
		const aasPortal_t& portal = file->portals[areaPortal[groupList[first]]];
		const int A = portal.clusters[0], B = portal.clusters[1];
		if( !A || !B )
		{
			for( int k = first; k < last; k++ )
			{
				file->areas[groupList[k]].contents &= ~AREACONTENTS_CLUSTERPORTAL;
			}
			numGroupsRemoved++;
			changed = true;
			continue;
		}
		if( last - first == 1 )
		{
			continue;
		}

		// hops from the members linked to an area of A ( then of B ), through the group's own links
		for( int pass = 0; pass < 2; pass++ )
		{
			idList<int>& dist = ( pass == 0 ) ? distA : distB;
			const int c = ( pass == 0 ) ? A : B;
			int head = 0, tail = 0;
			for( int k = first; k < last; k++ )
			{
				const int m = groupList[k];
				bool meets = false;
				forLinks( m, [&]( int o )
				{
					if( file->areas[o].cluster == c )
					{
						meets = true;
					}
				} );
				dist[m] = meets ? 0 : INT_MAX;
				if( meets )
				{
					queue[tail++] = m;
				}
			}
			while( head < tail )
			{
				const int m = queue[head++];
				forLinks( m, [&]( int o )
				{
					if( groupOf[o] == g && dist[o] == INT_MAX )
					{
						dist[o] = dist[m] + 1;
						queue[tail++] = o;
					}
				} );
			}
		}

		// keep: 0 = B side ( joins B ), 1 = A side, 2 = the cut, 3 = A side and reaches A outside the cut ( joins A )
		for( int k = first; k < last; k++ )
		{
			const int m = groupList[k];
			keep[m] = ( distA[m] <= distB[m] ) ? 1 : 0;
		}
		for( int k = first; k < last; k++ )
		{
			const int m = groupList[k];
			if( keep[m] != 1 )
			{
				continue;
			}
			bool cut = false;
			forLinks( m, [&]( int o )
			{
				if( file->areas[o].cluster == B || ( groupOf[o] == g && keep[o] == 0 ) )
				{
					cut = true;
				}
			} );
			if( cut )
			{
				keep[m] = 2;
			}
		}
		{
			int head = 0, tail = 0;
			for( int k = first; k < last; k++ )
			{
				const int m = groupList[k];
				if( keep[m] == 1 && distA[m] == 0 )
				{
					keep[m] = 3;
					queue[tail++] = m;
				}
			}
			while( head < tail )
			{
				const int m = queue[head++];
				forLinks( m, [&]( int o )
				{
					if( groupOf[o] == g && keep[o] == 1 )
					{
						keep[o] = 3;
						queue[tail++] = o;
					}
				} );
			}
		}
		for( int k = first; k < last; k++ )
		{
			const int m = groupList[k];
			if( keep[m] == 1 || keep[m] == 2 )
			{
				continue;	// the cut, or an A-side member walled in by it
			}
			file->areas[m].contents &= ~AREACONTENTS_CLUSTERPORTAL;
			numThinned++;
			changed = true;
		}
	}
	return changed;
}

//puncho end - Phase 2C AAS clusters

/*
================
idAASCluster::RemoveInvalidPortals
================
*/
void idAASCluster::RemoveInvalidPortals()
{
	int i, j, k, face1Num, face2Num, otherAreaNum, numOpenAreas, numInvalidPortals;
	aasFace_t* face1, *face2;

	numInvalidPortals = 0;
	for( i = 0; i < file->areas.Num(); i++ )
	{
		if( !( file->areas[i].contents & AREACONTENTS_CLUSTERPORTAL ) )
		{
			continue;
		}

		numOpenAreas = 0;
		for( j = 0; j < file->areas[i].numFaces; j++ )
		{
			face1Num = file->faceIndex[ file->areas[i].firstFace + j ];
			face1 = &file->faces[ abs( face1Num ) ];
//puncho start - P2b.3.8
			// StoreFile puts this area on side 0 for a positive face index.
			otherAreaNum = face1->areas[ aas_fixInvalidPortals.GetBool() ? face1Num > 0 : face1Num < 0 ];
//puncho end - P2b.3.8

			if( !otherAreaNum )
			{
				continue;
			}

			for( k = 0; k < j; k++ )
			{
				face2Num = file->faceIndex[ file->areas[i].firstFace + k ];
				face2 = &file->faces[ abs( face2Num ) ];
				if( otherAreaNum == face2->areas[ aas_fixInvalidPortals.GetBool() ? face2Num > 0 : face2Num < 0 ] )
				{
					break;
				}
			}
			if( k < j )
			{
				continue;
			}

			if( !( file->areas[otherAreaNum].contents & AREACONTENTS_CLUSTERPORTAL ) )
			{
				numOpenAreas++;
			}
		}

		if( numOpenAreas <= 1 )
		{
//puncho start - P2b.3.8
			//puncho - Phase 2C AAS clusters: at aas_fixInvalidPortals 0 the count above reads the portal area itself, so every
			// portal area comes here; stock then kept only its portal bit ( water, obstacle and the bounding box bits gone, and
			// contents 0 once the clustering strikes it ). aas_keepPortalContents 1 keeps them; no portal is removed either way
			if( aas_fixInvalidPortals.GetBool() )
			{
				file->areas[i].contents &= ~AREACONTENTS_CLUSTERPORTAL;
			}
			else if( !aas_keepPortalContents.GetBool() )
			{
				file->areas[i].contents &= AREACONTENTS_CLUSTERPORTAL;
			}
//puncho end - P2b.3.8
			numInvalidPortals++;
		}
	}

	common->Printf( "\r%6d invalid portals removed\n", numInvalidPortals );
}

/*
================
idAASCluster::CheckClusterAreaNumbers

//puncho - R5 speed: run once, on the clusters that are written. NumberClusterAreas numbers the areas of a
cluster in ascending area number: the areas with reachabilities from 0; then, after the cluster's portals
with reachabilities, the areas without from numReachableAreas. This sweep over all areas gives every area
that number again and compares, and it counts each cluster's areas and portals against numReachableAreas
and numAreas. It does not read the flood's list, so it holds for either way of numbering.
================
*/
bool idAASCluster::CheckClusterAreaNumbers()
{
	int i, c, expect, portalNum;
	const int numClusters = file->clusters.Num();
	const int reachable = AREA_REACHABLE_WALK | AREA_REACHABLE_FLY;
	idList<int> with, without, portalsWith, portalsWithout;

	with.SetNum( numClusters );
	without.SetNum( numClusters );
	portalsWith.SetNum( numClusters );
	portalsWithout.SetNum( numClusters );
	for( c = 0; c < numClusters; c++ )
	{
		with[c] = 0;
		without[c] = file->clusters[c].numReachableAreas;
		portalsWith[c] = 0;
		portalsWithout[c] = 0;
	}

	for( i = 1; i < file->areas.Num(); i++ )
	{
		c = file->areas[i].cluster;
		if( c <= 0 )
		{
			continue;
		}
		if( c >= numClusters )
		{
			return false;
		}
		if( file->areas[i].flags & reachable )
		{
			expect = with[c]++;
		}
		else
		{
			expect = without[c]++;
		}
		if( file->areas[i].clusterAreaNum != expect )
		{
			return false;
		}
	}

	for( c = 1; c < numClusters; c++ )
	{
		const aasCluster_t* cluster = &file->clusters[c];
		for( i = 0; i < cluster->numPortals; i++ )
		{
			portalNum = file->portalIndex[cluster->firstPortal + i];
			if( file->areas[file->portals[portalNum].areaNum].flags & reachable )
			{
				portalsWith[c]++;
			}
			else
			{
				portalsWithout[c]++;
			}
		}
		if( with[c] + portalsWith[c] != cluster->numReachableAreas || without[c] + portalsWithout[c] != cluster->numAreas )
		{
			return false;
		}
	}
	return true;
}

/*
================
idAASCluster::Build
================
*/
bool idAASCluster::Build( idAASFileLocal* file )
{

	common->Printf( "[Clustering]\n" );

	this->file = file;
	this->noFaceFlood = true;
	//puncho start - R5 speed: the flood's frames and its list of numbered areas, sized once
	frameList.SetNum( file->areas.Num() );
	floodAreas.SetNum( file->areas.Num() );
	numFloodAreas = 0;
	numFaults = 0;
	//puncho end - R5 speed
	//puncho start - Phase 2C AAS clusters: the groups' lists, sized once ( a group, a region and a queue entry each are
	// at most one an area )
	groups = aas_clusterGroups.GetBool();
	numGroups = numGroupsMade = numDissolved = numGroupsRemoved = numThinned = numPocketAreas = 0;
	int numPasses = 0, numGroupRestarts = 0;
	// AbsorbPockets runs on the first pass and again only after a pass that took pockets in or removed a group: cutting a
	// group never makes a new pocket ( every member cut away joins A or B ), and a dissolve or a lone piece struck only
	// takes pockets away or, at worst, leaves a group to dissolve as before
	bool pocketsMayChange = true;
	if( groups )
	{
		const int n = file->areas.Num();
		groupOf.SetNum( n );
		alone.SetNum( n );
		workA.SetNum( n );
		workB.SetNum( n );
		workC.SetNum( n );
		workD.SetNum( n );
		workE.SetNum( n );
		workF.SetNum( n );
		workQueue.SetNum( n );
		keep.SetNum( n );
		memset( alone.Ptr(), 0, n );
	}
	//puncho end - Phase 2C AAS clusters

	RemoveInvalidPortals();

	while( 1 )
	{
		//puncho start - Phase 2C AAS clusters: a cap on the passes a group step starts again ( a pocket taken in, a group
		// dissolved in the flood, a group removed or cut ); the maps seen need at most 9. Stock's own passes ( a lone piece
		// struck ) are not counted: they end by themselves, each strikes a flag, and a map whose curtains meet without posts
		// makes hundreds. Past the cap the groups give way to the stock loop, so a cycle that no review found makes a warning
		// and a stock layout, not a hang
		numPasses++;
		if( groups && numGroupRestarts > AAS_GROUP_MAX_RESTARTS )
		{
			common->Warning( "aas cluster groups: no end after %d passes started again by a group step; the rest is stock clustering", AAS_GROUP_MAX_RESTARTS );
			groups = false;
		}
		//puncho end - Phase 2C AAS clusters

		// delete all existing clusters
		file->DeleteClusters();

		// create the portals from the portal areas
		CreatePortals();
		if( AAS_ClusterFault() == 3 )
		{
			//puncho - R5 speed, tests only: said here because the flood ends the compile when it meets the fault
			common->Printf( "\raas fault: 3 planted %d\n", numFaults );
		}

		common->Printf( "\r%6d", file->portals.Num() );

		//puncho start - Phase 2C AAS clusters: the groups of this pass; a pocket taken in makes new portal areas
		if( groups )
		{
			MakeGroups();
			if( pocketsMayChange )
			{
				pocketsMayChange = false;
				if( AbsorbPockets() )
				{
					pocketsMayChange = true;
					numGroupRestarts++;
					continue;
				}
			}
		}
		dissolvedInFlood = false;
		//puncho end - Phase 2C AAS clusters

		// find the clusters
		if( !FindClusters() )
		{
			continue;
		}

		//puncho start - Phase 2C AAS clusters: the groups that met a third cluster in this flood are dissolved, all at once,
		// and the flood runs again; then each group is cut down to what separates its two clusters. The portal areas that
		// are alone ( members of dissolved groups ) take stock's own rules below
		if( groups )
		{
			if( dissolvedInFlood )
			{
				numGroupRestarts++;
				continue;
			}
			const int removedBefore = numGroupsRemoved;
			const bool changed = ResolveGroups();
			if( numGroupsRemoved != removedBefore )
			{
				pocketsMayChange = true;
			}
			if( changed )
			{
				numGroupRestarts++;
				continue;
			}
		}
		//puncho end - Phase 2C AAS clusters

		// test the portals
		if( !TestPortals() )
		{
			continue;
		}

		break;
	}

	common->Printf( "\r%6d portals\n", file->portals.Num() );
	//puncho start - R5 speed: which path ran ( the tests ask for this line; it comes after the portals line, so it starts
	// a line of its own ), then, always, the area numbers as NumberClusterAreas' scans over all areas give them
	common->Printf( "aas cluster: fast %d, check %d, fault %d planted %d\n", aas_clusterFast.GetBool() ? 1 : 0, aas_clusterCheck.GetBool() ? 1 : 0, AAS_ClusterFault(), numFaults );
	if( !CheckClusterAreaNumbers() )
	{
		common->Error( "the cluster area numbers are not the ones the scan over all areas gives" );
	}
	//puncho end - R5 speed
	//puncho start - Phase 2C AAS clusters: one line ( gates read it ). The last figure is what the game's cluster router
	// pays at most for one cluster: its portals times its reachable areas ( an area cache of the cluster per portal )
	long long routeCost = 0;
	int routeCostCluster = 0;
	for( int c = 1; c < file->clusters.Num(); c++ )
	{
		const long long cost = ( long long )file->clusters[c].numPortals * file->clusters[c].numReachableAreas;
		if( cost > routeCost )
		{
			routeCost = cost;
			routeCostCluster = c;
		}
	}
	common->Printf( "aas cluster groups: %d, %d passes, groups at most %d, removed %d, pieces cut away %d, pocket areas %d, dissolved %d, keep contents %d, largest portals x areas %lld\n",
					groups ? 1 : 0, numPasses, numGroupsMade, numGroupsRemoved, numThinned, numPocketAreas, numDissolved, aas_keepPortalContents.GetBool() ? 1 : 0, routeCost );
	// past the figure the mapper is told where: the middle of that cluster's areas ( a hint; a ring's middle is outside it )
	if( routeCost > AAS_ROUTE_COST_WARN )
	{
		idBounds where;
		where.Clear();
		for( int a = 1; a < file->areas.Num(); a++ )
		{
			if( file->areas[a].cluster == routeCostCluster )
			{
				where.AddBounds( file->areas[a].bounds );
			}
		}
		const idVec3 at = where.GetCenter();
		common->Warning( "aas cluster groups: cluster %d has %d portals x %d reachable areas = %lld ( more than %lld ), which the game's router pays for each new goal routed from it; split the region with more curtains, or add posts where curtains meet ( its middle: %.0f %.0f %.0f )",
						 routeCostCluster, file->clusters[routeCostCluster].numPortals, file->clusters[routeCostCluster].numReachableAreas, routeCost, AAS_ROUTE_COST_WARN, at.x, at.y, at.z );
	}
	// the lists go now, not with this object at the end of the AAS build ( Optimize and Write come first )
	groupOf.Clear();
	groupFirst.Clear();
	groupList.Clear();
	alone.Clear();
	workA.Clear();
	workB.Clear();
	workC.Clear();
	workD.Clear();
	workE.Clear();
	workF.Clear();
	workQueue.Clear();
	keep.Clear();
	//puncho end - Phase 2C AAS clusters

	common->Printf( "%6d clusters\n", file->clusters.Num() );

	for( int i = 0; i < file->clusters.Num(); i++ )
	{
		common->Printf( "%6d reachable areas in cluster %d\n", file->clusters[i].numReachableAreas, i );
	}

	file->ReportRoutingEfficiency();

	return true;
}

/*
================
idAASCluster::BuildSingleCluster
================
*/
bool idAASCluster::BuildSingleCluster( idAASFileLocal* file )
{
	int i, numAreas;
	aasCluster_t cluster;

	common->Printf( "[Clustering]\n" );

	this->file = file;

	// delete all existing clusters
	file->DeleteClusters();

	cluster.firstPortal = 0;
	cluster.numPortals = 0;
	cluster.numAreas = file->areas.Num();
	cluster.numReachableAreas = 0;
	// give all reachable areas in the cluster a number
	for( i = 0; i < file->areas.Num(); i++ )
	{
		file->areas[i].cluster = file->clusters.Num();
		if( file->areas[i].flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) )
		{
			file->areas[i].clusterAreaNum = cluster.numReachableAreas++;
		}
	}
	// give the remaining areas a number within the cluster
	numAreas = cluster.numReachableAreas;
	for( i = 0; i < file->areas.Num(); i++ )
	{
		if( file->areas[i].flags & ( AREA_REACHABLE_WALK | AREA_REACHABLE_FLY ) )
		{
			continue;
		}
		file->areas[i].clusterAreaNum = numAreas++;
	}
	file->clusters.Append( cluster );

	common->Printf( "%6d portals\n", file->portals.Num() );
	common->Printf( "%6d clusters\n", file->clusters.Num() );

	for( i = 0; i < file->clusters.Num(); i++ )
	{
		common->Printf( "%6d reachable areas in cluster %d\n", file->clusters[i].numReachableAreas, i );
	}

	file->ReportRoutingEfficiency();

	return true;
}
