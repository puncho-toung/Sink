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

#ifndef __BRUSHBSP_H__
#define __BRUSHBSP_H__

/*
===============================================================================

	BrushBSP

===============================================================================
*/

class idBrushBSP;
class idBrushBSPNode;
class idBrushBSPPortal;
class idBrushBSPMeltNode;	//puncho - Phase 2C melt index
class idBrushBSPMeltVertices;	//puncho - Phase 2C melt index


//===============================================================
//
//	idBrushBSPPortal
//
//===============================================================

class idBrushBSPPortal
{

	friend class idBrushBSP;
	friend class idBrushBSPNode;

public:
	idBrushBSPPortal();
	~idBrushBSPPortal();
	void					AddToNodes( idBrushBSPNode* front, idBrushBSPNode* back );
	void					RemoveFromNode( idBrushBSPNode* l );
	void					Flip();
	int						Split( const idPlane& splitPlane, idBrushBSPPortal** front, idBrushBSPPortal** back );
	idWinding* 				GetWinding() const
	{
		return winding;
	}
	const idPlane& 			GetPlane() const
	{
		return plane;
	}
	void					SetFaceNum( int num )
	{
		faceNum = num;
	}
	int						GetFaceNum() const
	{
		return faceNum;
	}
	int						GetFlags() const
	{
		return flags;
	}
	void					SetFlag( int flag )
	{
		flags |= flag;
	}
	void					RemoveFlag( int flag )
	{
		flags &= ~flag;
	}
	idBrushBSPPortal* 		Next( int side ) const
	{
		return next[side];
	}
	idBrushBSPNode* 		GetNode( int side ) const
	{
		return nodes[side];
	}
	//puncho - Phase 2C H3: the cut source of the plane the portal lies on (idAASCutSources: a source, -1, or a group)
	int						GetCutSource() const
	{
		return cutSource;
	}

private:
	idPlane					plane;			// portal plane
	int						planeNum;		// number of plane this portal is on
	idWinding* 				winding;		// portal winding
	idBrushBSPNode* 		nodes[2];		// nodes this portal seperates
	idBrushBSPPortal* 		next[2];		// next portal in list for both nodes
	int						flags;			// portal flags
	int						faceNum;		// number of the face created for this portal
	int						meltSlot[2];	//puncho - Phase 2C melt index: its place in the melt record of either node
	int						cutSource;		//puncho - Phase 2C H3: its node's, kept through splits and merges
};


//===============================================================
//
//	idBrushBSPNode
//
//===============================================================

#define NODE_VISITED		BIT(30)
#define NODE_DONE			BIT(31)

class idBrushBSPNode
{

	friend class idBrushBSP;
	friend class idBrushBSPPortal;

public:
	idBrushBSPNode();
	~idBrushBSPNode();
	void					SetContentsFromBrushes();
	idBounds				GetPortalBounds();
	idBrushBSPNode* 		GetChild( int index ) const
	{
		return children[index];
	}
	idBrushBSPNode* 		GetParent() const
	{
		return parent;
	}
	void					SetContents( int contents )
	{
		this->contents = contents;
	}
	int						GetContents() const
	{
		return contents;
	}
	const idPlane& 			GetPlane() const
	{
		return plane;
	}
	idBrushBSPPortal* 		GetPortals() const
	{
		return portals;
	}
	void					SetAreaNum( int num )
	{
		areaNum = num;
	}
	int						GetAreaNum() const
	{
		return areaNum;
	}
	int						GetFlags() const
	{
		return flags;
	}
	void					SetFlag( int flag )
	{
		flags |= flag;
	}
	void					RemoveFlag( int flag )
	{
		flags &= ~flag;
	}
	bool					TestLeafNode();
	// remove the flag from nodes found by flooding through portals to nodes with the flag set
	void					RemoveFlagFlood( int flag );
	// recurse down the tree and remove the flag from all visited nodes
	void					RemoveFlagRecurse( int flag );
	// first recurse down the tree and flood from there
	void					RemoveFlagRecurseFlood( int flag );
	// returns side of the plane the node is on
	int						PlaneSide( const idPlane& plane, float epsilon = ON_EPSILON ) const;
	// split the leaf node with a plane
	bool					Split( const idPlane& splitPlane, int splitPlaneNum, int splitCutSource = -1 );	//puncho - Phase 2C H3: the cut's source


private:
	bool					MidWindingDouble( const idPlane& splitPlane, idWinding** mid ) const;	//puncho - Phase 2C P2.2

private:
	idPlane					plane;			// split plane if this is not a leaf node
	idBrush* 				volume;			// node volume
	int						contents;		// node contents
	idBrushList				brushList;		// list with brushes for this node
	idBrushBSPNode* 		parent;			// parent of this node
	idBrushBSPNode* 		children[2];	// both are NULL if this is a leaf node
	idBrushBSPPortal* 		portals;		// portals of this node
	int						flags;			// node flags
	int						areaNum;		// number of the area created for this node
	int						occupied;		// true when portal is occupied
	idBrushBSPNode* 		mergedInto;		//puncho - Phase 2C P2.2: the leaf node this leaf node was merged into
	idBrushBSPMeltNode*		meltNode;		//puncho - Phase 2C melt index: the node's record while MeltPortals runs
	int						cutSource;		//puncho - Phase 2C H3: the cut source of the split plane (idAASCutSources)
};


//===============================================================
//
//	idBrushBSP
//
//===============================================================

class idBrushBSP
{

public:
	idBrushBSP();
	~idBrushBSP();
	// build a bsp tree from a set of brushes
	void					Build( idBrushList brushList, int skipContents,
								   bool ( *ChopAllowed )( idBrush* b1, idBrush* b2 ),
								   bool ( *MergeAllowed )( idBrush* b1, idBrush* b2 ) );
	// remove splits in subspaces with the given contents
	void					PruneTree( int contents );
	// portalize the bsp tree
	void					Portalize();
	// remove subspaces outside the map not reachable by entities
	bool					RemoveOutside( const idMapFile* mapFile, int contents, const idStrList& classNames );
	// write file with a trace going through a leak
	void					LeakFile( const idStr& fileName );
	// try to merge portals
	void					MergePortals( int skipContents );
	// try to merge the two leaf nodes at either side of the portal
	bool					TryMergeLeafNodes( idBrushBSPPortal* portal, int side );
	void					PruneMergedTree_r( idBrushBSPNode* node );
	// put the leaf nodes they were merged into in place of the merged leaf nodes still referenced, and free them
	void					RemoveMergedLeafNodes();	//puncho - Phase 2C P2.2
	// melt portal windings
	void					MeltPortals( int skipContents );
	// write a map file with a brush for every leaf node that has the given contents
	void					WriteBrushMap( const idStr& fileName, const idStr& ext, int contents );
	// bounds for the whole tree
	const idBounds& 		GetTreeBounds() const
	{
		return treeBounds;
	}
	// root node of the tree
	idBrushBSPNode* 		GetRootNode() const
	{
		return root;
	}

private:
	idBrushBSPNode* 		root;
	idBrushBSPNode* 		outside;
	idBounds				treeBounds;
	idPlaneSet				portalPlanes;
	int						numGridCells;
	int						numSplits;
	int						numGridCellSplits;
	int						numPrunedSplits;
	int						numSliverFragments;	//puncho - Phase 2C P2.3: fragments SetLeafContents kept from giving their leaf contents
	int						numPortals;
	int						solidLeafNodes;
	int						outsideLeafNodes;
	int						insideLeafNodes;
	int						numMergedPortals;
	int						numInsertedPoints;
	idVec3					leakOrigin;
	int						brushMapContents;
	idBrushMap* 			brushMap;
	idList<idBrushBSPNode*>	mergedLeafNodes;	//puncho - Phase 2C P2.2: leaf nodes merged away, kept until RemoveMergedLeafNodes
	//puncho start - Phase 2C melt index (aas_meltIndex): kept from flood to flood, so a flood allocates nothing once they grew
	bool					meltIndexed;		// this MeltPortals runs the indexed flood
	int						meltFlood;			// the number of the flood under way (a record it entered holds it)
	idList<idBrushBSPNode*>	meltNodes;			// the leaf nodes that have a record in this MeltPortals
	idList<int>				meltCandidates;		// per gridded record on the flood's way, the entries it looks at
	idList<int>				meltFrames;			// the flood's way, see MeltFloodIndexed
	idList<idBrushBSPMeltNode*> meltFrameNodes;	// the record of each node on the way
	idBrushBSPMeltVertices*	meltVertices;		// the flood's vertex set, its table kept for the whole MeltPortals
	//puncho end
	//puncho start - Phase 2C wave 2 (aas_mergeIndex): kept from node to node, so a merge allocates nothing once they grew
	bool					mergeIndexed;		// this MergePortals merges a shared leaf node once, through MergeLeafNodePortalsIndexed
	idList<idBrushBSPPortal*> mergeList;		// the node's portals in the order of its list; NULL once merged away
	idList<int>				mergeTable;			// open addressing: index in mergeList of a group's first portal, -1 empty
	idList<uintptr_t>		mergeKeys;			// the key of each table slot (the neighbour node, or the plane pair)
	idList<int>				mergeNext;			// per portal, the next portal of its group in list order, -1 last
	idList<int>				mergeLast;			// per group's first portal, the group's last portal
	idList<int>				mergeFlags;			// per group's first portal: the group's size, and bit 30 when a portal has no skip contents behind it
	idList<int>				mergeGroup;			// the mergeList indexes of one group, in list order
	//puncho end
	const idBrushSide*		splitterSide;		//puncho - Phase 2C H3: the side FindSplitter took its plane from

	bool	( *BrushChopAllowed )( idBrush* b1, idBrush* b2 );
	bool	( *BrushMergeAllowed )( idBrush* b1, idBrush* b2 );

private:
	void					RemoveMultipleLeafNodeReferences_r( idBrushBSPNode* node );
	void					ResolveMergedLeafNodes_r( idBrushBSPNode* node );	//puncho - Phase 2C P2.2
	void					Free_r( idBrushBSPNode* node );
	void					IncreaseNumSplits();
	bool					IsValidSplitter( const idBrushSide* side );
	int						BrushSplitterStats( const idBrush* brush, int planeNum, const idPlaneSet& planeList, bool* testedPlanes, struct splitterStats_s& stats );
	int						FindSplitter( idBrushBSPNode* node, const idPlaneSet& planeList, bool* testedPlanes, struct splitterStats_s& bestStats );
	void					SetSplitterUsed( idBrushBSPNode* node, int planeNum );
	bool					IsSliverFragment( const idBrush* volume, const idBrush* brush ) const;	//puncho - Phase 2C P2.3
	void					SetLeafContents( idBrushBSPNode* node );	//puncho - Phase 2C P2.3
	idBrushBSPNode* 		BuildBrushBSP_r( idBrushBSPNode* node, const idPlaneSet& planeList, bool* testedPlanes, int skipContents );
	idBrushBSPNode* 		ProcessGridCell( idBrushBSPNode* node, int skipContents );
	void					BuildGrid_r( idList<idBrushBSPNode*>& gridCells, idBrushBSPNode* node );
	void					PruneTree_r( idBrushBSPNode* node, int contents );
	void					MakeOutsidePortals();
	idWinding* 				BaseWindingForNode( idBrushBSPNode* node );
	bool					NodePortalWindingDouble( idBrushBSPNode* node, idWinding** w ) const;	//puncho - Phase 2C P2.2
	void					MakeNodePortal( idBrushBSPNode* node );
	void					SplitNodePortals( idBrushBSPNode* node );
	void					MakeTreePortals_r( idBrushBSPNode* node );
	void					FloodThroughPortals( idBrushBSPNode* node, int contents, int depth );	//puncho - R2 widening: was FloodThroughPortals_r; it no longer calls itself
	bool					FloodFromOrigin( const idVec3& origin, int contents );
	bool					FloodFromEntities( const idMapFile* mapFile, int contents, const idStrList& classNames );
	void					RemoveOutside_r( idBrushBSPNode* node, int contents );
	void					SetPortalPlanes_r( idBrushBSPNode* node, idPlaneSet& planeList );
	void					SetPortalPlanes();
	void					MergePortals_r( idBrushBSPNode* node, int skipContents );
	void					MergeLeafNodePortals( idBrushBSPNode* node, int skipContents );
	void					MergeLeafNodePortalsIndexed( idBrushBSPNode* node, int skipContents );	//puncho - Phase 2C wave 2
	int						MergeGroups( const idBrushBSPNode* node, int count, bool byPlane, bool skipOnly, int skipContents );	//puncho - Phase 2C wave 2
	void					MergeGroupInto( int first );	//puncho - Phase 2C wave 2
	void					UpdateTreeAfterMerge_r( idBrushBSPNode* node, const idBounds& bounds, idBrushBSPNode* oldNode, idBrushBSPNode* newNode );
	void					RemoveLeafNodeColinearPoints( idBrushBSPNode* node );
	void					RemoveColinearPoints_r( idBrushBSPNode* node, int skipContents );
	void					MeltFlood( idBrushBSPNode* node, int skipContents, idBounds& bounds, idVectorSet<idVec3, 3>& vertexList );	//puncho - R2 widening: was MeltFlood_r; it no longer calls itself
	void					MeltLeafNodePortals( idBrushBSPNode* node, int skipContents, idVectorSet<idVec3, 3>& vertexList );
	//puncho start - Phase 2C melt index
	idBrushBSPMeltNode*		MeltRecord( idBrushBSPNode* node );
	void					MeltBuildRecord( idBrushBSPNode* node, idBrushBSPMeltNode* record, int skipContents );
	void					MeltFloodIndexed( idBrushBSPNode* node, int skipContents, const idBounds& bounds, idBrushBSPMeltVertices& vertexList );
	void					MeltPortalChanged( idBrushBSPPortal* portal );
	void					FreeMeltRecords();
	//puncho end
	void					MeltPortals_r( idBrushBSPNode* node, int skipContents, idVectorSet<idVec3, 3>& vertexList );
};

#endif /* !__BRUSHBSP_H__ */
