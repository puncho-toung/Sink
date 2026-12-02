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

#ifndef __AASCLUSTER_H__
#define __AASCLUSTER_H__

/*
===============================================================================

	Area Clustering

===============================================================================
*/

//puncho start - R5 speed: one frame of idAASCluster::FloodClusterAreas ( moved here from AASCluster.cpp: the frames are a member now )
typedef struct aasFloodFrame_s
{
	int						areaNum;		// the area this frame floods from
	int						nextFace;		// the next of its faces to look at
	idReachability* 		reach;			// the next reachability leaving it
	idReachability* 		revReach;		// the next reachability entering it
} aasFloodFrame_t;
//puncho end - R5 speed

class idAASCluster
{

public:
	bool					Build( idAASFileLocal* file );
	bool					BuildSingleCluster( idAASFileLocal* file );

private:
	idAASFileLocal* 		file;
	bool					noFaceFlood;
	//puncho start - R5 speed
	idList<int>				areaPortal;			// area number -> the area's portal in file->portals, 0 = none ( CreatePortals )
	idList<int>				floodAreas;			// the areas the last flood gave its cluster number, numFloodAreas of them
	int						numFloodAreas;
	int						numFaults;			// aas_fault 2 and 3: how many were planted
	idList<aasFloodFrame_t>	frameList;			// the flood's frames, at most one an area
	//puncho end - R5 speed
	//puncho start - Phase 2C AAS clusters: portal groups ( aas_clusterGroups ). Every list is sized once a build to the
	// number of areas and freed with this object
	bool					groups;				// aas_clusterGroups when the build started
	idList<int>				groupOf;			// portal area -> its group, -1 = none ( not a portal area, or alone )
	idList<int>				groupFirst;			// group g's members: groupList[groupFirst[g] .. groupFirst[g + 1])
	idList<int>				groupList;
	idList<byte>			alone;				// 1 = a member of a dissolved group: it acts alone ( stock's rules ) for the rest of the build
	bool					dissolvedInFlood;	// a group met a third cluster in this pass's flood: the pass floods again
	idList<int>				workA;				// MakeGroups: union-find parents; AbsorbPockets: area -> region; ResolveGroups: hops from A
	idList<int>				workB;				// MakeGroups: members counted; AbsorbPockets: region -> its group; ResolveGroups: hops from B
	idList<int>				workC;				// AbsorbPockets: region -> the last group that counted it
	idList<int>				workD;				// AbsorbPockets: group -> regions it meets
	idList<int>				workE;				// AbsorbPockets: group -> its pockets among them
	idList<int>				workF;				// AbsorbPockets: region -> its areas
	idList<int>				workQueue;			// the breadth-first walks' queue
	idList<byte>			keep;				// ResolveGroups: a member's side and whether it stays a portal area
	int						numGroups;			// this pass
	int						numGroupsMade;		// the summary line: the most groups of one pass
	int						numDissolved;		// groups dissolved ( a third cluster, or a link to an area no flood reached )
	int						numGroupsRemoved;	// groups that met fewer than two clusters
	int						numThinned;			// members cut away ( joined a side )
	int						numPocketAreas;		// areas of pockets taken into a group
	//puncho end - Phase 2C AAS clusters

private:
	bool					UpdatePortal( int areaNum, int clusterNum );
	bool					UpdatePortalArea( int areaNum, int clusterNum );	//puncho - Phase 2C AAS clusters: the stock body of UpdatePortal
	void					MakeGroups();										//puncho - Phase 2C AAS clusters
	bool					AbsorbPockets();									//puncho - Phase 2C AAS clusters
	bool					ResolveGroups();									//puncho - Phase 2C AAS clusters
	void					DissolveGroup( int g, int areaNum, const char* why );	//puncho - Phase 2C AAS clusters
	bool					FloodClusterAreas( int areaNum, int clusterNum );	//puncho - R2 widening: was FloodClusterAreas_r; it no longer calls itself
	void					RemoveAreaClusterNumbers();
	void					NumberClusterAreas( int clusterNum );
	bool					FindClusters();
	void					CreatePortals();
	bool					TestPortals();
	void					ReportEfficiency();
	void					RemoveInvalidPortals();
	bool					CheckClusterAreaNumbers();	//puncho - R5 speed
};

#endif /* !__AASCLUSTER_H__ */
