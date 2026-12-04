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

#include "Brush.h"
#include "BrushBSP.h"


#define BSP_GRID_SIZE					512.0f
#define SPLITTER_EPSILON				0.1f
#define VERTEX_MELT_EPSILON				0.1f
#define VERTEX_MELT_HASH_SIZE			32

#define PORTAL_PLANE_NORMAL_EPSILON		0.00001f
#define PORTAL_PLANE_DIST_EPSILON		0.01f

//#define OUPUT_BSP_STATS_PER_GRID_CELL

//puncho start - Phase 2C P2.2: leaf nodes merged away are freed after the merging (TryMergeLeafNodes)
idCVar aas_mergeLeafFix( "aas_mergeLeafFix", "1", CVAR_TOOL | CVAR_BOOL, "1 = a leaf node merged away is kept, empty, until the merging ends, and every reference the tree still has to it is then replaced by the leaf node it was merged into; 0 = v0001.7k's merging, which can leave references to merged leaf nodes, deleted ones among them" );
//puncho end

//puncho start - Phase 2C P2.3: brush fragments in a sliver of their leaf
idCVar aas_leafSliverFix( "aas_leafSliverFix", "1", CVAR_TOOL | CVAR_BOOL, "1 = a solid brush fragment gives its BSP leaf no contents when the leaf reaches less than a unit behind one of the fragment's sides and more than a unit in front of it and the fragment fills less than half the leaf: a sliver the BSP's split epsilon left in the leaf; water, cluster portal and obstacle fragments always give theirs; 0 = every fragment gives its contents, as in v0001.7l" );

#define LEAF_SLIVER_DEPTH				1.0f
//puncho end

//puncho start - Phase 2C melt index (P5 fix/README.md B M2: MeltFlood was 67.7 % of an AAS create at four cell-eq)
idCVar aas_meltIndex( "aas_meltIndex", "1", CVAR_TOOL | CVAR_BOOL, "MeltPortals' flood runs over a record of each leaf node's portals (in the order of its list, with the winding bounds kept) and looks at the portals of a node with many through a grid of their bounds: the same windings, byte for byte; 0 = the flood over the linked portal lists, as before" );

#define MELT_GRID_MIN_PORTALS			64		// a record with fewer portals has no grid
#define MELT_GRID_MARGIN				1.0f	// a portal's bounds in the grid: its winding's, grown by this
#define MELT_GRID_MAX_CELLS				128		// grid cells a side
//puncho end

//puncho start - Phase 2C wave 2 (aas_mergeIndex). After MergeLeafNodes several branches of the tree share one leaf node (the
// air leaf of a terrain map: hundreds), and MergePortals_r ran MergeLeafNodePortals on it once a branch; every run after the
// first finds nothing to merge (its three passes leave no pair to merge, and a neighbour's run changes only the neighbour's
// own portals to solid leaf nodes and merges no portal of this node), but costs the passes' pairs again. The first run on
// a node with thousands of portals is quadratic as well: each merge starts its pass over from the head of the list.
// MergeLeafNodePortalsIndexed makes the same merges in the same order through groups of the list (see there).
idCVar aas_mergeIndex( "aas_mergeIndex", "1", CVAR_TOOL | CVAR_BOOL, "MergePortals merges the portals of a leaf node once, also when several branches of the tree share it, and those of a node with many portals through groups by neighbour and by plane: the same portals, byte for byte; 0 = once a branch, over the linked list, as before" );

#define MERGE_INDEX_MIN_PORTALS			32		// a leaf node with fewer portals goes through MergeLeafNodePortals
//puncho end

//puncho start - Phase 2C AAS-merge A (plans/single-map/2C/AAS-merge/README.md). The 512-unit world grid cut a terrain face
// differently in each cell it crossed, and the expanded brushes' axial bevel sides (a pyramid's apex cap) were taken early
// as splitters, so identical shapes, moved or turned, got different areas that the merge could not join again.
idCVar aas_bspMidSplit( "aas_bspMidSplit", "1024", CVAR_TOOL | CVAR_INTEGER, "the AAS BSP cuts a node larger than this many units on an axis (at least 256) on the largest such axis that has an axial side of one of the node's brushes more than a unit inside it, at the brush bound on such a side nearest the node's middle (ericw-tools' midsplit); a node with no such axis, or no larger, is a cell, its BSP built from its brushes; 0 = the 512-unit world grid, as before" );
idCVar aas_bspBevelLast( "aas_bspBevelLast", "1", CVAR_TOOL | CVAR_BOOL, "the AAS BSP takes a bevel side of an expanded brush as a splitter only where no other brush side can split the node; 0 = every side alike, as before" );

#define MIDSPLIT_MIN_SIZE				256		// aas_bspMidSplit below this counts as this
#define MIDSPLIT_SIDE_EPSILON			0.25f	// a brush bound this close to an axial side plane of the brush lies on it

// the distance along axis of the brush's axial side plane nearest d (1e30 when it has none)
static float MidSplitAxialSideDist( const idBrush* b, int axis, float d, const idBrushSide** bestSide = NULL )	//puncho - Phase 2C H3: bestSide
{
	float best = 1e30f;
	for( int i = 0; i < b->GetNumSides(); i++ )
	{
		const idPlane& plane = b->GetSide( i )->GetPlane();
		if( idMath::Fabs( plane.Normal()[axis] ) < 0.99999f )
		{
			continue;
		}
		const float sideDist = plane.Normal()[axis] > 0.0f ? plane.Dist() : -plane.Dist();
		if( idMath::Fabs( sideDist - d ) < idMath::Fabs( best - d ) )
		{
			best = sideDist;
			if( bestSide )
			{
				*bestSide = b->GetSide( i );	//puncho - Phase 2C H3
			}
		}
	}
	return best;
}
//puncho end

//puncho start - Phase 2C P2.2
/*
============
SplitWindingDouble

idWinding::Split of a float winding with the new points made in double (idDWinding::Split) and rounded once per
coordinate: in float the crossing of a portal edge with a plane far from the origin is off by about the rounding of the
point distances over their difference. With the portal splits in float as well, the aas48 area spread over copies of a
map at 0, 28k and 30k was 0.8 points higher for integer content and 0.6 for rotated (P2.2 plan D, 66 maps). Takes the
float split when a piece overflows idDWinding.
============
*/
static int SplitWindingDouble( const idWinding& w, const idPlane& plane, const float epsilon, idWinding** front, idWinding** back )
{
	idDWinding dw, dfront, dback;
	idDPlane dplane;

	dplane.FromPlane( plane );
	dw.FromWinding( w, vec3_origin );
	const int side = dw.Split( dplane, epsilon, dfront, dback );
	if( dw.Overflowed() || dfront.Overflowed() )
	{
		return w.Split( plane, epsilon, front, back );
	}
	*front = ( side != SIDE_BACK ) ? dfront.ToWinding( vec3_origin ) : NULL;
	*back = ( side != SIDE_FRONT ) ? dback.ToWinding( vec3_origin ) : NULL;
	return side;
}
//puncho end


//===============================================================
//
//	idBrushBSPPortal
//
//===============================================================

/*
============
idBrushBSPPortal::idBrushBSPPortal
============
*/
idBrushBSPPortal::idBrushBSPPortal()
{
	planeNum = -1;
	winding = NULL;
	nodes[0] = nodes[1] = NULL;
	next[0] = next[1] = NULL;
	faceNum = 0;
	meltSlot[0] = meltSlot[1] = -1;	//puncho - Phase 2C melt index
	flags = 0;
	cutSource = -1;	//puncho - Phase 2C H3
}

/*
============
idBrushBSPPortal::~idBrushBSPPortal
============
*/
idBrushBSPPortal::~idBrushBSPPortal()
{
	if( winding )
	{
		delete winding;
	}
}

/*
============
idBrushBSPPortal::AddToNodes
============
*/
void idBrushBSPPortal::AddToNodes( idBrushBSPNode* front, idBrushBSPNode* back )
{
	if( nodes[0] || nodes[1] )
	{
		common->Error( "AddToNode: allready included" );
	}

	assert( front && back );

	nodes[0] = front;
	next[0] = front->portals;
	front->portals = this;

	nodes[1] = back;
	next[1] = back->portals;
	back->portals = this;
}

/*
============
idBrushBSPPortal::RemoveFromNode
============
*/
void idBrushBSPPortal::RemoveFromNode( idBrushBSPNode* l )
{
	idBrushBSPPortal** pp, *t;

	// remove reference to the current portal
	pp = &l->portals;
	while( 1 )
	{
		t = *pp;
		if( !t )
		{
			common->Error( "idBrushBSPPortal::RemoveFromNode: portal not in node" );
		}

		if( t == this )
		{
			break;
		}

		if( t->nodes[0] == l )
		{
			pp = &t->next[0];
		}
		else if( t->nodes[1] == l )
		{
			pp = &t->next[1];
		}
		else
		{
			common->Error( "idBrushBSPPortal::RemoveFromNode: portal not bounding node" );
		}
	}

	if( nodes[0] == l )
	{
		*pp = next[0];
		nodes[0] = NULL;
	}
	else if( nodes[1] == l )
	{
		*pp = next[1];
		nodes[1] = NULL;
	}
	else
	{
		common->Error( "idBrushBSPPortal::RemoveFromNode: mislinked portal" );
	}
}

/*
============
idBrushBSPPortal::Flip
============
*/
void idBrushBSPPortal::Flip()
{
	idBrushBSPNode* frontNode, *backNode;

	frontNode = nodes[0];
	backNode = nodes[1];

	if( frontNode )
	{
		RemoveFromNode( frontNode );
	}
	if( backNode )
	{
		RemoveFromNode( backNode );
	}
	AddToNodes( frontNode, backNode );

	plane = -plane;
	planeNum ^= 1;
	winding->ReverseSelf();
}

/*
============
idBrushBSPPortal::Split
============
*/
int idBrushBSPPortal::Split( const idPlane& splitPlane, idBrushBSPPortal** front, idBrushBSPPortal** back )
{
	idWinding* frontWinding, *backWinding;

	( *front ) = ( *back ) = NULL;
	//puncho start - Phase 2C P2.2: in double
	if( aas_brushWindingsDouble.GetBool() )
	{
		SplitWindingDouble( *winding, splitPlane, 0.1f, &frontWinding, &backWinding );
	}
	else
	{
		winding->Split( splitPlane, 0.1f, &frontWinding, &backWinding );
	}
	//puncho end
	if( frontWinding )
	{
		( *front ) = new idBrushBSPPortal();
		( *front )->plane = plane;
		( *front )->planeNum = planeNum;
		( *front )->flags = flags;
		( *front )->winding = frontWinding;
		( *front )->cutSource = cutSource;	//puncho - Phase 2C H3
	}
	if( backWinding )
	{
		( *back ) = new idBrushBSPPortal();
		( *back )->plane = plane;
		( *back )->planeNum = planeNum;
		( *back )->flags = flags;
		( *back )->winding = backWinding;
		( *back )->cutSource = cutSource;	//puncho - Phase 2C H3
	}

	if( frontWinding && backWinding )
	{
		return PLANESIDE_CROSS;
	}
	else if( frontWinding )
	{
		return PLANESIDE_FRONT;
	}
	else
	{
		return PLANESIDE_BACK;
	}
}


//===============================================================
//
//	idBrushBSPNode
//
//===============================================================

/*
============
idBrushBSPNode::idBrushBSPNode
============
*/
idBrushBSPNode::idBrushBSPNode()
{
	brushList.Clear();
	contents = 0;
	flags = 0;
	volume = NULL;
	portals = NULL;
	children[0] = children[1] = NULL;
	areaNum = 0;
	occupied = 0;
	mergedInto = NULL;	//puncho - Phase 2C P2.2
	meltNode = NULL;	//puncho - Phase 2C melt index
	cutSource = -1;	//puncho - Phase 2C H3
}

/*
============
idBrushBSPNode::~idBrushBSPNode
============
*/
idBrushBSPNode::~idBrushBSPNode()
{
	idBrushBSPPortal* p;

	// delete brushes
	brushList.Free();

	// delete volume brush
	if( volume )
	{
		delete volume;
	}

	// delete portals
	for( p = portals; p; p = portals )
	{
		p->RemoveFromNode( this );
		if( !p->nodes[0] && !p->nodes[1] )
		{
			delete p;
		}
	}
}

/*
============
idBrushBSPNode::SetContentsFromBrushes
============
*/
void idBrushBSPNode::SetContentsFromBrushes()
{
	idBrush* brush;

	contents = 0;
	for( brush = brushList.Head(); brush; brush = brush->Next() )
	{
		contents |= brush->GetContents();
	}
}

/*
============
idBrushBSPNode::GetPortalBounds
============
*/
idBounds idBrushBSPNode::GetPortalBounds()
{
	int s, i;
	idBrushBSPPortal* p;
	idBounds bounds;

	bounds.Clear();
	for( p = portals; p; p = p->next[s] )
	{
		s = ( p->nodes[1] == this );

		for( i = 0; i < p->winding->GetNumPoints(); i++ )
		{
			bounds.AddPoint( ( *p->winding )[i].ToVec3() );
		}
	}
	return bounds;
}

/*
============
idBrushBSPNode::TestLeafNode
============
*/
bool idBrushBSPNode::TestLeafNode()
{
	int s, n;
	float d;
	idBrushBSPPortal* p;
	idVec3 center;
	idPlane plane;

	n = 0;
	center = vec3_origin;
	for( p = portals; p; p = p->next[s] )
	{
		s = ( p->nodes[1] == this );
		center += p->winding->GetCenter();
		n++;
	}

	center /= n;

	for( p = portals; p; p = p->next[s] )
	{
		s = ( p->nodes[1] == this );
		if( s )
		{
			plane = -p->GetPlane();
		}
		else
		{
			plane = p->GetPlane();
		}
		d = plane.Distance( center );
		if( d < 0.0f )
		{
			return false;
		}
	}
	return true;
}

//puncho start - Phase 2C P2.2
/*
============
idBrushBSPNode::MidWindingDouble

Split's mid winding in double: the 2^18 square on the split plane clipped by the node's portal planes, rounded once
per coordinate; NULL when nothing is left. Returns false, setting nothing, when a clip overflows idDWinding.
============
*/
bool idBrushBSPNode::MidWindingDouble( const idPlane& splitPlane, idWinding** mid ) const
{
	idDWinding w;
	idDPlane plane;
	int s;

	plane.FromPlane( splitPlane );
	w.BaseForPlane( plane, MAX_WORLD_SIZE );
	bool left = true;
	for( const idBrushBSPPortal* p = portals; p && left; p = p->next[s] )
	{
		s = ( p->nodes[1] == this );
		idDPlane portalPlane;
		portalPlane.FromPlane( p->plane );
		left = w.Clip( s ? -portalPlane : portalPlane, 0.1f, false );
	}
	if( w.Overflowed() )
	{
		return false;
	}
	*mid = left ? w.ToWinding( vec3_origin ) : NULL;
	return true;
}
//puncho end

/*
============
idBrushBSPNode::Split
============
*/
bool idBrushBSPNode::Split( const idPlane& splitPlane, int splitPlaneNum, int splitCutSource )	//puncho - Phase 2C H3: splitCutSource
{
	int s, i;
	idWinding* mid;
	idBrushBSPPortal* p, *midPortal, *newPortals[2];
	idBrushBSPNode* newNodes[2];

	//puncho start - Phase 2C P2.2: the mid winding in double; in float as before if a clip overflows
	if( !aas_brushWindingsDouble.GetBool() || !MidWindingDouble( splitPlane, &mid ) )
	{
		mid = new idWinding( splitPlane.Normal(), splitPlane.Dist() );

		for( p = portals; p && mid; p = p->next[s] )
		{
			s = ( p->nodes[1] == this );
			if( s )
			{
				mid = mid->Clip( -p->plane, 0.1f, false );
			}
			else
			{
				mid = mid->Clip( p->plane, 0.1f, false );
			}
		}
	}
	//puncho end

	if( !mid )
	{
		return false;
	}

	// allocate two new nodes
	for( i = 0; i < 2; i++ )
	{
		newNodes[i] = new idBrushBSPNode();
		newNodes[i]->flags = flags;
		newNodes[i]->contents = contents;
		newNodes[i]->parent = this;
	}

	// split all portals of the node
	for( p = portals; p; p = portals )
	{
		s = ( p->nodes[1] == this );
		p->Split( splitPlane, &newPortals[0], &newPortals[1] );
		for( i = 0; i < 2; i++ )
		{
			if( newPortals[i] )
			{
				if( s )
				{
					newPortals[i]->AddToNodes( p->nodes[0], newNodes[i] );
				}
				else
				{
					newPortals[i]->AddToNodes( newNodes[i], p->nodes[1] );
				}
			}
		}
		p->RemoveFromNode( p->nodes[0] );
		p->RemoveFromNode( p->nodes[1] );
		delete p;
	}

	// add seperating portal
	midPortal = new idBrushBSPPortal();
	midPortal->plane = splitPlane;
	midPortal->planeNum = splitPlaneNum;
	midPortal->winding = mid;
	midPortal->cutSource = splitCutSource;	//puncho - Phase 2C H3
	midPortal->AddToNodes( newNodes[0], newNodes[1] );

	// set new child nodes
	children[0] = newNodes[0];
	children[1] = newNodes[1];
	plane = splitPlane;
	cutSource = splitCutSource;	//puncho - Phase 2C H3

	return true;
}

/*
============
idBrushBSPNode::PlaneSide
============
*/
int idBrushBSPNode::PlaneSide( const idPlane& plane, float epsilon ) const
{
	int s, side;
	idBrushBSPPortal* p;
	bool front, back;

	front = back = false;
	for( p = portals; p; p = p->next[s] )
	{
		s = ( p->nodes[1] == this );

		side = p->winding->PlaneSide( plane, epsilon );
		if( side == SIDE_CROSS || side == SIDE_ON )
		{
			return side;
		}
		if( side == SIDE_FRONT )
		{
			if( back )
			{
				return SIDE_CROSS;
			}
			front = true;
		}
		if( side == SIDE_BACK )
		{
			if( front )
			{
				return SIDE_CROSS;
			}
			back = true;
		}
	}

	if( front )
	{
		return SIDE_FRONT;
	}
	return SIDE_BACK;
}

//puncho start - R2 widening: the floods of this file through the portals of leaf nodes (RemoveFlagFlood,
// FloodThroughPortals, MeltFlood) called themselves once per leaf node. On open ground one flood passes through
// nearly every leaf node, and the calls did not fit the 1 MB stack of a Windows build (measured: "[Melt Portals]"
// was the last line of the AAS compile of a 10,159-area tile). They are loops now; the node each call was working
// on and the next of its portals are kept here. The nodes are visited in the order the calls visited them.
typedef struct brushBSPFloodFrame_s
{
	idBrushBSPNode* 		node;			// the node a call was working on
	idBrushBSPPortal* 		portal;			// the next of its portals to look at
	int						depth;			// FloodThroughPortals: the depth the node was given
} brushBSPFloodFrame_t;

class idBrushBSPFloodStack
{
public:
	idBrushBSPFloodStack()
	{
		frames = localFrames;
		numFrames = 0;
		maxFrames = NUM_LOCAL_FRAMES;
	}
	~idBrushBSPFloodStack()
	{
		if( frames != localFrames )
		{
			Mem_Free( frames );
		}
	}
	void					Push( idBrushBSPNode* node, idBrushBSPPortal* portal, int depth )
	{
		if( numFrames == maxFrames )
		{
			// most floods stay inside the local frames; a deep one doubles its memory each time it runs out
			brushBSPFloodFrame_t* grown = ( brushBSPFloodFrame_t* ) Mem_Alloc( ( size_t )maxFrames * 2 * sizeof( brushBSPFloodFrame_t ), TAG_AAS );
			memcpy( grown, frames, numFrames * sizeof( brushBSPFloodFrame_t ) );
			if( frames != localFrames )
			{
				Mem_Free( frames );
			}
			frames = grown;
			maxFrames *= 2;
		}
		frames[numFrames].node = node;
		frames[numFrames].portal = portal;
		frames[numFrames].depth = depth;
		numFrames++;
	}
	bool					Pop( idBrushBSPNode*& node, idBrushBSPPortal*& portal, int& depth )
	{
		if( numFrames == 0 )
		{
			return false;
		}
		numFrames--;
		node = frames[numFrames].node;
		portal = frames[numFrames].portal;
		depth = frames[numFrames].depth;
		return true;
	}

private:
	idBrushBSPFloodStack( const idBrushBSPFloodStack& );		// not copyable: two copies would free one block
	void					operator=( const idBrushBSPFloodStack& );
	enum { NUM_LOCAL_FRAMES = 64 };
	brushBSPFloodFrame_t	localFrames[NUM_LOCAL_FRAMES];
	brushBSPFloodFrame_t* 	frames;
	int						numFrames;
	int						maxFrames;
};
//puncho end - R2 widening

/*
============
idBrushBSPNode::RemoveFlagFlood

//puncho - R2 widening: a loop (idBrushBSPFloodStack above); it called itself once per node with the flag
============
*/
void idBrushBSPNode::RemoveFlagFlood( int flag )
{
	int s, depth;
	idBrushBSPPortal* p, *next;
	idBrushBSPNode* node, *other;
	idBrushBSPFloodStack stack;

	node = this;
	node->RemoveFlag( flag );
	p = node->GetPortals();
	depth = 0;

	while( true )
	{
		// go on with the portals of the node
		while( p )
		{
			s = ( p->GetNode( 1 ) == node );
			next = p->Next( s );
			other = p->GetNode( !s );

			if( other->GetFlags() & flag )
			{
				// what the call for the node at the other side did first; this node goes on with its next portal afterwards
				stack.Push( node, next, depth );
				node = other;
				node->RemoveFlag( flag );
				p = node->GetPortals();
			}
			else
			{
				p = next;
			}
		}

		if( !stack.Pop( node, p, depth ) )
		{
			break;
		}
	}
}

/*
============
idBrushBSPNode::RemoveFlagRecurse
============
*/
void idBrushBSPNode::RemoveFlagRecurse( int flag )
{
	RemoveFlag( flag );
	if( children[0] )
	{
		children[0]->RemoveFlagRecurse( flag );
	}
	if( children[1] )
	{
		children[1]->RemoveFlagRecurse( flag );
	}
}

/*
============
idBrushBSPNode::RemoveFlagRecurseFlood
============
*/
void idBrushBSPNode::RemoveFlagRecurseFlood( int flag )
{
	RemoveFlag( flag );
	if( !children[0] && !children[1] )
	{
		RemoveFlagFlood( flag );
	}
	else
	{
		if( children[0] )
		{
			children[0]->RemoveFlagRecurseFlood( flag );
		}
		if( children[1] )
		{
			children[1]->RemoveFlagRecurseFlood( flag );
		}
	}
}


//===============================================================
//
//	idBrushBSP
//
//===============================================================

/*
============
idBrushBSP::idBrushBSP
============
*/
idBrushBSP::idBrushBSP()
{
	root = outside = NULL;
	numSplits = numPrunedSplits = 0;
	numSliverFragments = 0;	//puncho - Phase 2C P2.3
	brushMapContents = 0;
	brushMap = NULL;
	meltIndexed = false;	//puncho - Phase 2C melt index
	meltFlood = 0;	//puncho - Phase 2C melt index
	meltVertices = NULL;	//puncho - Phase 2C melt index
	mergeIndexed = false;	//puncho - Phase 2C wave 2
	splitterSide = NULL;	//puncho - Phase 2C H3
}

/*
============
idBrushBSP::~idBrushBSP
============
*/
idBrushBSP::~idBrushBSP()
{

	RemoveMergedLeafNodes();	//puncho - Phase 2C P2.2: merged leaf nodes not removed yet
	RemoveMultipleLeafNodeReferences_r( root );
	Free_r( root );

	if( outside )
	{
		delete outside;
	}
}

/*
============
idBrushBSP::RemoveMultipleLeafNodeReferences_r
============
*/
void idBrushBSP::RemoveMultipleLeafNodeReferences_r( idBrushBSPNode* node )
{
	if( !node )
	{
		return;
	}

	if( node->children[0] )
	{
		if( node->children[0]->parent != node )
		{
			node->children[0] = NULL;
		}
		else
		{
			RemoveMultipleLeafNodeReferences_r( node->children[0] );
		}
	}
	if( node->children[1] )
	{
		if( node->children[1]->parent != node )
		{
			node->children[1] = NULL;
		}
		else
		{
			RemoveMultipleLeafNodeReferences_r( node->children[1] );
		}
	}
}

/*
============
idBrushBSP::Free_r
============
*/
void idBrushBSP::Free_r( idBrushBSPNode* node )
{
	if( !node )
	{
		return;
	}

	Free_r( node->children[0] );
	Free_r( node->children[1] );

	delete node;
}

/*
============
idBrushBSP::IsValidSplitter
============
*/
ID_INLINE bool idBrushBSP::IsValidSplitter( const idBrushSide* side )
{
	return !( side->GetFlags() & ( SFL_SPLIT | SFL_USED_SPLITTER ) );
}

/*
============
idBrushBSP::BrushSplitterStats
============
*/
typedef struct splitterStats_s
{
	int numFront;			// number of brushes at the front of the splitter
	int numBack;			// number of brushes at the back of the splitter
	int numSplits;			// number of brush sides split by the splitter
	int numFacing;			// number of brushes facing this splitter
	int epsilonBrushes;		// number of tiny brushes this splitter would create
} splitterStats_t;

int idBrushBSP::BrushSplitterStats( const idBrush* brush, int planeNum, const idPlaneSet& planeList, bool* testedPlanes, struct splitterStats_s& stats )
{
	int i, j, num, s, lastNumSplits;
	const idPlane* plane;
	const idWinding* w;
	float d, d_front, d_back, brush_front, brush_back;

	plane = &planeList[planeNum];

	// get the plane side for the brush bounds
	s = brush->GetBounds().PlaneSide( *plane, SPLITTER_EPSILON );
	if( s == PLANESIDE_FRONT )
	{
		stats.numFront++;
		return BRUSH_PLANESIDE_FRONT;
	}
	if( s == PLANESIDE_BACK )
	{
		stats.numBack++;
		return BRUSH_PLANESIDE_BACK;
	}

	// if the brush actually uses the planenum, we can tell the side for sure
	for( i = 0; i < brush->GetNumSides(); i++ )
	{
		num = brush->GetSide( i )->GetPlaneNum();

		if( !( ( num ^ planeNum ) >> 1 ) )
		{
			if( num == planeNum )
			{
				stats.numBack++;
				stats.numFacing++;
				return ( BRUSH_PLANESIDE_BACK | BRUSH_PLANESIDE_FACING );
			}
			if( num == ( planeNum ^ 1 ) )
			{
				stats.numFront++;
				stats.numFacing++;
				return ( BRUSH_PLANESIDE_FRONT | BRUSH_PLANESIDE_FACING );
			}
		}
	}

	lastNumSplits = stats.numSplits;
	brush_front = brush_back = 0.0f;
	for( i = 0; i < brush->GetNumSides(); i++ )
	{

		if( !IsValidSplitter( brush->GetSide( i ) ) )
		{
			continue;
		}

		j = brush->GetSide( i )->GetPlaneNum();
		if( testedPlanes[j] || testedPlanes[j ^ 1] )
		{
			continue;
		}

		w = brush->GetSide( i )->GetWinding();
		if( !w )
		{
			continue;
		}
		d_front = d_back = 0.0f;
		for( j = 0; j < w->GetNumPoints(); j++ )
		{
			d = plane->Distance( ( *w )[j].ToVec3() );
			if( d > d_front )
			{
				d_front = d;
			}
			else if( d < d_back )
			{
				d_back = d;
			}
		}
		if( d_front > SPLITTER_EPSILON && d_back < -SPLITTER_EPSILON )
		{
			stats.numSplits++;
		}
		if( d_front > brush_front )
		{
			brush_front = d_front;
		}
		else if( d_back < brush_back )
		{
			brush_back = d_back;
		}
	}

	// if brush sides are split and the brush only pokes one unit through the plane
	if( stats.numSplits > lastNumSplits && ( brush_front < 1.0f || brush_back > -1.0f ) )
	{
		stats.epsilonBrushes++;
	}

	return BRUSH_PLANESIDE_BOTH;
}

/*
============
idBrushBSP::FindSplitter
============
*/
int idBrushBSP::FindSplitter( idBrushBSPNode* node, const idPlaneSet& planeList, bool* testedPlanes, struct splitterStats_s& bestStats )
{
	int i, planeNum, bestSplitter, value, bestValue, f, numBrushSides;
	idBrush* brush, *b;
	splitterStats_t stats;

	memset( testedPlanes, 0, planeList.Num() * sizeof( bool ) );

	bestSplitter = -1;
	bestValue = -99999999;
	//puncho start - Phase 2C AAS-merge A: with aas_bspBevelLast a first pass leaves out the bevel sides of the expanded
	// brushes; the second, over every side as before, runs only when the first found no splitter
	const bool bevelLast = aas_bspBevelLast.GetBool();
	for( int pass = bevelLast ? 0 : 1; pass < 2 && bestSplitter == -1; pass++ )
	{
		if( pass == 1 && bevelLast )
		{
			memset( testedPlanes, 0, planeList.Num() * sizeof( bool ) );
		}
		//puncho end
		for( brush = node->brushList.Head(); brush; brush = brush->Next() )
		{

			if( brush->GetFlags() & BFL_NO_VALID_SPLITTERS )
			{
				continue;
			}

			for( i = 0; i < brush->GetNumSides(); i++ )
			{

				if( !IsValidSplitter( brush->GetSide( i ) ) )
				{
					continue;
				}
				//puncho start - Phase 2C AAS-merge A
				if( pass == 0 && ( brush->GetSide( i )->GetFlags() & SFL_BEVEL ) )
				{
					continue;
				}
				//puncho end

				planeNum = brush->GetSide( i )->GetPlaneNum();

				if( testedPlanes[planeNum] || testedPlanes[planeNum ^ 1] )
				{
					continue;
				}

				testedPlanes[planeNum] = testedPlanes[planeNum ^ 1] = true;

				if( node->volume->Split( planeList[planeNum], planeNum, NULL, NULL ) != PLANESIDE_CROSS )
				{
					continue;
				}

				memset( &stats, 0, sizeof( stats ) );

				f = 15 + 5 * ( brush->GetSide( i )->GetPlane().Type() < PLANETYPE_TRUEAXIAL );
				numBrushSides = node->brushList.NumSides();

				for( b = node->brushList.Head(); b; b = b->Next() )
				{

					// if the brush has no valid splitters left
					if( b->GetFlags() & BFL_NO_VALID_SPLITTERS )
					{
						b->SetPlaneSide( BRUSH_PLANESIDE_BOTH );
					}
					else
					{
						b->SetPlaneSide( BrushSplitterStats( b, planeNum, planeList, testedPlanes, stats ) );
					}

					numBrushSides -= b->GetNumSides();
					// best value we can get using this plane as a splitter
					value = f * ( stats.numFacing + numBrushSides ) - 10 * stats.numSplits - stats.epsilonBrushes * 1000;
					// if the best value for this plane can't get any better than the best value we have
					if( value < bestValue )
					{
						break;
					}
				}

				if( b )
				{
					continue;
				}

				value = f * stats.numFacing - 10 * stats.numSplits - abs( stats.numFront - stats.numBack ) - stats.epsilonBrushes * 1000;

				if( value > bestValue )
				{
					bestValue = value;
					bestSplitter = planeNum;
					bestStats = stats;
					splitterSide = brush->GetSide( i );	//puncho - Phase 2C H3: the side the plane came from

					for( b = node->brushList.Head(); b; b = b->Next() )
					{
						b->SavePlaneSide();
					}
				}
			}
		}
	}	//puncho - Phase 2C AAS-merge A: the passes

	return bestSplitter;
}

/*
============
idBrushBSP::SetSplitterUsed
============
*/
void idBrushBSP::SetSplitterUsed( idBrushBSPNode* node, int planeNum )
{
	int i, numValidBrushSplitters;
	idBrush* brush;

	for( brush = node->brushList.Head(); brush; brush = brush->Next() )
	{
		if( !( brush->GetSavedPlaneSide() & BRUSH_PLANESIDE_FACING ) )
		{
			continue;
		}
		numValidBrushSplitters = 0;
		for( i = 0; i < brush->GetNumSides(); i++ )
		{

			if( !( ( brush->GetSide( i )->GetPlaneNum() ^ planeNum ) >> 1 ) )
			{
				brush->GetSide( i )->SetFlag( SFL_USED_SPLITTER );
			}
			else if( IsValidSplitter( brush->GetSide( i ) ) )
			{
				numValidBrushSplitters++;
			}
		}
		if( numValidBrushSplitters == 0 )
		{
			brush->SetFlag( BFL_NO_VALID_SPLITTERS );
		}
	}
}

//puncho start - Phase 2C P2.3
/*
============
idBrushBSP::IsSliverFragment

True when the leaf volume reaches less than LEAF_SLIVER_DEPTH behind the plane of one of the brush fragment's sides and
more than that in front of it, and the fragment fills less than half the leaf. The fragment lies behind each of its
sides, so it is then a sliver thinner than LEAF_SLIVER_DEPTH that the BSP left in the leaf: behind a side whose plane
FindSplitter skipped because the part of the volume behind it vanishes under BRUSH_EPSILON, or behind a side a split
used already, the fragment kept on the wrong side of the split plane within BRUSH_EPSILON. Its contents would make the
whole leaf solid (P2.2 Opus MAX review, MAJOR 1: on vertex-edited terrain a 24 x 4 x 0.26 fragment made a leaf of 2.3
million cubic units solid, a slab ~460 x 460 units whose top became floor 10-80 units above the ground; routes across
it took a median 1.73 times as long). Dropped, the fragment opens nothing thicker than itself. A leaf the fragment fills
half of, or that reaches no more than LEAF_SLIVER_DEPTH in front, keeps the contents: opened, such a thin leaf becomes
an area with floor where the box has no room.
============
*/
bool idBrushBSP::IsSliverFragment( const idBrush* volume, const idBrush* brush ) const
{
	int i, j, k;
	const idWinding* w;
	float d, maxFront, maxBack;

	for( i = 0; i < brush->GetNumSides(); i++ )
	{
		const idPlane& plane = brush->GetSide( i )->GetPlane();

		// how far the volume reaches in front of the plane and behind it, until it reaches too far behind
		maxFront = maxBack = 0.0f;
		for( j = 0; j < volume->GetNumSides() && maxBack > -LEAF_SLIVER_DEPTH; j++ )
		{
			w = volume->GetSide( j )->GetWinding();
			if( !w )
			{
				continue;
			}
			for( k = 0; k < w->GetNumPoints() && maxBack > -LEAF_SLIVER_DEPTH; k++ )
			{
				d = plane.Distance( ( *w )[k].ToVec3() );
				if( d > maxFront )
				{
					maxFront = d;
				}
				else if( d < maxBack )
				{
					maxBack = d;
				}
			}
		}

		if( maxBack > -LEAF_SLIVER_DEPTH && maxFront > LEAF_SLIVER_DEPTH )
		{
			return ( brush->GetVolume() < 0.5f * volume->GetVolume() );
		}
	}
	return false;
}

/*
============
idBrushBSP::SetLeafContents

idBrushBSPNode::SetContentsFromBrushes without the solid fragments IsSliverFragment finds. Only a fragment whose
contents are AREACONTENTS_SOLID alone, apart from the bounding box bits from AREACONTENTS_BBOX_BIT up (AASBuild.cpp,
idAASBuild::Build), can be a sliver: a thin water, cluster portal or obstacle fragment keeps its contents, so a cluster
portal still separates its clusters.
============
*/
void idBrushBSP::SetLeafContents( idBrushBSPNode* node )
{
	idBrush* brush;

	node->contents = 0;
	for( brush = node->brushList.Head(); brush; brush = brush->Next() )
	{
		if( ( brush->GetContents() & ( BIT( AREACONTENTS_BBOX_BIT ) - 1 ) ) == AREACONTENTS_SOLID && IsSliverFragment( node->volume, brush ) )
		{
			numSliverFragments++;
			continue;
		}
		node->contents |= brush->GetContents();
	}
}
//puncho end

/*
============
idBrushBSP::BuildBrushBSP_r
============
*/
idBrushBSPNode* idBrushBSP::BuildBrushBSP_r( idBrushBSPNode* node, const idPlaneSet& planeList, bool* testedPlanes, int skipContents )
{
	int planeNum;
	splitterStats_t bestStats;

	planeNum = FindSplitter( node, planeList, testedPlanes, bestStats );

	// if no split plane found this is a leaf node
	if( planeNum == -1 )
	{

		//puncho start - Phase 2C P2.3: fragments in a sliver of the leaf give it no contents
		if( aas_leafSliverFix.GetBool() )
		{
			SetLeafContents( node );
		}
		else
		{
			node->SetContentsFromBrushes();
		}
		//puncho end

		if( brushMap && ( node->contents & brushMapContents ) )
		{
			brushMap->WriteBrush( node->volume );
		}

		// free node memory
		node->brushList.Free();
		delete node->volume;
		node->volume = NULL;

		node->children[0] = node->children[1] = NULL;
		return node;
	}

	numSplits++;
	numGridCellSplits++;

	//puncho - Phase 2C H3: the split's cut source, from the sides on its plane before they are marked and split
	if( aasCutSources )
	{
		node->cutSource = aasCutSources->BrushSplit( node->brushList, planeNum, splitterSide );
	}

	// mark all brush sides on the split plane as used
	SetSplitterUsed( node, planeNum );

	// set node split plane
	node->plane = planeList[planeNum];

	// allocate children
	node->children[0] = new idBrushBSPNode();
	node->children[1] = new idBrushBSPNode();

	// split node volume and brush list for children
	node->volume->Split( node->plane, -1, &node->children[0]->volume, &node->children[1]->volume );
	node->brushList.Split( node->plane, -1, node->children[0]->brushList, node->children[1]->brushList, true );
	node->children[0]->parent = node->children[1]->parent = node;

	// free node memory
	node->brushList.Free();
	delete node->volume;
	node->volume = NULL;

	// process children
	node->children[0] = BuildBrushBSP_r( node->children[0], planeList, testedPlanes, skipContents );
	node->children[1] = BuildBrushBSP_r( node->children[1], planeList, testedPlanes, skipContents );

	// if both children contain the skip contents
	if( node->children[0]->contents & node->children[1]->contents & skipContents )
	{
		node->contents = node->children[0]->contents | node->children[1]->contents;
		delete node->children[0];
		delete node->children[1];
		node->children[0] = node->children[1] = NULL;
		numSplits--;
		numGridCellSplits--;
	}

	return node;
}

/*
============
idBrushBSP::ProcessGridCell
============
*/
idBrushBSPNode* idBrushBSP::ProcessGridCell( idBrushBSPNode* node, int skipContents )
{
	idPlaneSet planeList;
	bool* testedPlanes;

#ifdef OUPUT_BSP_STATS_PER_GRID_CELL
	common->Printf( "[Grid Cell %d]\n", ++numGridCells );
	common->Printf( "%6d brushes\n", node->brushList.Num() );
#endif

	numGridCellSplits = 0;

	// chop away all brush overlap
	node->brushList.Chop( BrushChopAllowed );

	// merge brushes if possible
	//node->brushList.Merge( BrushMergeAllowed );

	// create a list with planes for this grid cell
	node->brushList.CreatePlaneList( planeList );

#ifdef OUPUT_BSP_STATS_PER_GRID_CELL
	common->Printf( "[Grid Cell BSP]\n" );
#endif

	testedPlanes = new bool[planeList.Num()];

	BuildBrushBSP_r( node, planeList, testedPlanes, skipContents );

	delete[] testedPlanes;	//puncho - Phase 2C AAS-merge A: an array (Opus B), was delete

#ifdef OUPUT_BSP_STATS_PER_GRID_CELL
	common->Printf( "\r%6d splits\n", numGridCellSplits );
#endif

	return node;
}

/*
============
idBrushBSP::BuildGrid_r
============
*/
void idBrushBSP::BuildGrid_r( idList<idBrushBSPNode*>& gridCells, idBrushBSPNode* node )
{
	int axis;
	float dist;
	idBounds bounds;
	idVec3 normal, halfSize;
	const idBrushSide* midSide = NULL;	//puncho - Phase 2C H3: the side whose bound placed a midsplit

	if( !node->brushList.Num() )
	{
		delete node->volume;
		node->volume = NULL;
		node->children[0] = node->children[1] = NULL;
		return;
	}

	bounds = node->volume->GetBounds();
	//puncho start - Phase 2C AAS-merge A: with aas_bspMidSplit a node larger than that on an axis is cut on the largest
	// such axis that has an axial side of one of its brushes inside, at the brush bound on such a side nearest the node's
	// middle, so the coarse cuts follow the brushes and not world grid lines (ericw-tools' midsplit); a side within a unit
	// of the node's sides does not count. A node with no such axis (a cut at its middle would only slice faces where no
	// shape ends), or no larger on any axis, is a cell, its BSP built from its brushes.
	const int midSplitSize = aas_bspMidSplit.GetInteger();
	const bool midSplit = midSplitSize > 0;
	if( midSplit )
	{
		float largest = ( float )Max( midSplitSize, MIDSPLIT_MIN_SIZE );
		axis = 3;
		midSide = NULL;	//puncho - Phase 2C H3
		for( int a = 0; a < 3; a++ )
		{
			const float size = bounds[1][a] - bounds[0][a];
			if( size <= largest )
			{
				continue;
			}
			const float mid = 0.5f * ( bounds[0][a] + bounds[1][a] );
			float best = 1e30f;
			float bestDist = mid;
			const idBrushSide* bestSide = NULL;	//puncho - Phase 2C H3
			for( idBrush* b = node->brushList.Head(); b; b = b->Next() )
			{
				for( int j = 0; j < 2; j++ )
				{
					// a fragment's bound on another axis comes from its windings, which overshoot an earlier cut by about
					// 0.1 (idBrush::Split): only a bound on an axial side of the brush is a candidate, at that side's plane
					float d = b->GetBounds()[j][a];
					const idBrushSide* side = NULL;	//puncho - Phase 2C H3
					const float sideDist = MidSplitAxialSideDist( b, a, d, &side );
					if( idMath::Fabs( sideDist - d ) >= MIDSPLIT_SIDE_EPSILON )
					{
						continue;
					}
					d = sideDist;
					if( d > bounds[0][a] + 1.0f && d < bounds[1][a] - 1.0f && idMath::Fabs( d - mid ) < best )
					{
						best = idMath::Fabs( d - mid );
						bestDist = d;
						bestSide = side;	//puncho - Phase 2C H3
					}
				}
			}
			if( best < 1e30f )
			{
				largest = size;
				axis = a;
				dist = bestDist;
				midSide = bestSide;	//puncho - Phase 2C H3
			}
		}
	}
	else
	{
		//puncho end
		halfSize = ( bounds[1] - bounds[0] ) * 0.5f;
		for( axis = 0; axis < 3; axis++ )
		{
			if( halfSize[axis] > BSP_GRID_SIZE )
			{
				dist = BSP_GRID_SIZE * ( floor( ( bounds[0][axis] + halfSize[axis] ) / BSP_GRID_SIZE ) + 1 );
			}
			else
			{
				dist = BSP_GRID_SIZE * ( floor( bounds[0][axis] / BSP_GRID_SIZE ) + 1 );
			}
			if( dist > bounds[0][axis] + 1.0f && dist < bounds[1][axis] - 1.0f )
			{
				break;
			}
		}
	}	//puncho - Phase 2C AAS-merge A
	if( axis >= 3 )
	{
		gridCells.Append( node );
		return;
	}

	numSplits++;

	normal = vec3_origin;
	normal[axis] = 1.0f;
	node->plane.SetNormal( normal );
	node->plane.SetDist( midSplit ? dist : ( int ) dist );	//puncho - Phase 2C AAS-merge A: a brush bound as it is

	//puncho start - Phase 2C H3: a midsplit names the side whose bound placed it; a wall on the cut's plane its own side
	if( aasCutSources )
	{
		int source;
		const int sideSource = midSide ? midSide->GetCutSource() : -1;
		if( midSplit && sideSource >= 0 )
		{
			const aasCutSource_t s = aasCutSources->sources[sideSource];
			source = aasCutSources->Add( AASCUT_MIDSPLIT, s.prim, s.side, s.plane );
		}
		else
		{
			source = aasCutSources->Add( midSplit ? AASCUT_MIDSPLIT : AASCUT_GRID, -1, -1, node->plane );
		}
		node->cutSource = aasCutSources->GridSplit( node->brushList, node->plane, source );
	}
	//puncho end

	// allocate children
	node->children[0] = new idBrushBSPNode();
	node->children[1] = new idBrushBSPNode();

	// split volume and brush list for children
	node->volume->Split( node->plane, -1, &node->children[0]->volume, &node->children[1]->volume );
	node->brushList.Split( node->plane, -1, node->children[0]->brushList, node->children[1]->brushList );
	node->children[0]->brushList.SetFlagOnFacingBrushSides( node->plane, SFL_USED_SPLITTER );
	node->children[1]->brushList.SetFlagOnFacingBrushSides( node->plane, SFL_USED_SPLITTER );
	node->children[0]->parent = node->children[1]->parent = node;

	// free node memory
	node->brushList.Free();
	delete node->volume;
	node->volume = NULL;

	// process children
	BuildGrid_r( gridCells, node->children[0] );
	BuildGrid_r( gridCells, node->children[1] );
}

/*
============
idBrushBSP::Build
============
*/
void idBrushBSP::Build( idBrushList brushList, int skipContents,
						bool ( *ChopAllowed )( idBrush* b1, idBrush* b2 ),
						bool ( *MergeAllowed )( idBrush* b1, idBrush* b2 ) )
{

	int i;
	idList<idBrushBSPNode*> gridCells;

	common->Printf( "[Brush BSP]\n" );
	common->Printf( "%6d brushes\n", brushList.Num() );

	BrushChopAllowed = ChopAllowed;
	BrushMergeAllowed = MergeAllowed;

	numGridCells = 0;
	treeBounds = brushList.GetBounds();
	root = new idBrushBSPNode();
	root->brushList = brushList;
	root->volume = new idBrush();
	root->volume->FromBounds( treeBounds );
	root->parent = NULL;

	BuildGrid_r( gridCells, root );

	common->Printf( "\r%6d grid cells\n", gridCells.Num() );

#ifdef OUPUT_BSP_STATS_PER_GRID_CELL
	for( i = 0; i < gridCells.Num(); i++ )
	{
		ProcessGridCell( gridCells[i], skipContents );
	}
#else
	common->Printf( "\r%6d %%", 0 );
	for( i = 0; i < gridCells.Num(); i++ )
	{
		DisplayRealTimeString( "\r%6d", i * 100 / gridCells.Num() );
		ProcessGridCell( gridCells[i], skipContents );
	}
	common->Printf( "\r%6d %%\n", 100 );
#endif

	common->Printf( "\r%6d splits\n", numSplits );
	//puncho start - Phase 2C P2.3
	if( aas_leafSliverFix.GetBool() )
	{
		common->Printf( "%6d sliver fragments\n", numSliverFragments );
	}
	//puncho end

	if( brushMap )
	{
		delete brushMap;
	}
}

/*
============
idBrushBSP::WriteBrushMap
============
*/
void idBrushBSP::WriteBrushMap( const idStr& fileName, const idStr& ext, int contents )
{
	brushMap = new idBrushMap( fileName, ext );
	brushMapContents = contents;
}

/*
============
idBrushBSP::PruneTree_r
============
*/
void idBrushBSP::PruneTree_r( idBrushBSPNode* node, int contents )
{
	int i, s;
	idBrushBSPNode* nodes[2];
	idBrushBSPPortal* p, *nextp;

	if( !node->children[0] || !node->children[1] )
	{
		return;
	}

	PruneTree_r( node->children[0], contents );
	PruneTree_r( node->children[1], contents );

	if( ( node->children[0]->contents & node->children[1]->contents & contents ) )
	{

		node->contents = node->children[0]->contents | node->children[1]->contents;
		// move all child portals to parent
		for( i = 0; i < 2; i++ )
		{
			for( p = node->children[i]->portals; p; p = nextp )
			{
				s = ( p->nodes[1] == node->children[i] );
				nextp = p->next[s];
				nodes[s] = node;
				nodes[!s] = p->nodes[!s];
				p->RemoveFromNode( p->nodes[0] );
				p->RemoveFromNode( p->nodes[1] );
				if( nodes[!s] == node->children[!i] )
				{
					delete p;	// portal seperates both children
				}
				else
				{
					p->AddToNodes( nodes[0], nodes[1] );
				}
			}
		}

		delete node->children[0];
		delete node->children[1];
		node->children[0] = NULL;
		node->children[1] = NULL;

		numPrunedSplits++;
	}
}

/*
============
idBrushBSP::PruneTree
============
*/
void idBrushBSP::PruneTree( int contents )
{
	numPrunedSplits = 0;
	common->Printf( "[Prune BSP]\n" );
	PruneTree_r( root, contents );
	common->Printf( "%6d splits pruned\n", numPrunedSplits );
}

/*
============
idBrushBSP::BaseWindingForNode
============
*/
#define	BASE_WINDING_EPSILON		0.001f

idWinding* idBrushBSP::BaseWindingForNode( idBrushBSPNode* node )
{
	idWinding* w;
	idBrushBSPNode* n;

	w = new idWinding( node->plane.Normal(), node->plane.Dist() );

	// clip by all the parents
	for( n = node->parent; n && w; n = n->parent )
	{

		if( n->children[0] == node )
		{
			// take front
			w = w->Clip( n->plane, BASE_WINDING_EPSILON );
		}
		else
		{
			// take back
			w = w->Clip( -n->plane, BASE_WINDING_EPSILON );
		}
		node = n;
	}

	return w;
}

//puncho start - Phase 2C P2.2
/*
============
idBrushBSP::NodePortalWindingDouble

MakeNodePortal's winding in double: BaseWindingForNode's 2^18 square clipped by the parents, then by the node's
portals, rounded once per coordinate; NULL when nothing is left. Returns false, setting nothing, when a clip overflows
idDWinding.
============
*/
bool idBrushBSP::NodePortalWindingDouble( idBrushBSPNode* node, idWinding** w ) const
{
	idDWinding dw;
	idDPlane plane;
	int side = 0;

	plane.FromPlane( node->plane );
	dw.BaseForPlane( plane, MAX_WORLD_SIZE );
	bool left = true;

	// clip by all the parents
	const idBrushBSPNode* child = node;
	for( const idBrushBSPNode* n = node->parent; n && left; n = n->parent )
	{
		plane.FromPlane( n->plane );
		// the front for the front child, else the back
		left = dw.Clip( ( n->children[0] == child ) ? plane : -plane, BASE_WINDING_EPSILON, false );
		child = n;
	}

	// clip by all the other portals in the node
	for( const idBrushBSPPortal* p = node->portals; p && left; p = p->next[side] )
	{
		if( p->nodes[0] == node )
		{
			side = 0;
		}
		else if( p->nodes[1] == node )
		{
			side = 1;
		}
		else
		{
			common->Error( "MakeNodePortal: mislinked portal" );
		}
		plane.FromPlane( p->plane );
		left = dw.Clip( side ? -plane : plane, 0.1f, false );
	}

	if( dw.Overflowed() )
	{
		return false;
	}
	*w = left ? dw.ToWinding( vec3_origin ) : NULL;
	return true;
}
//puncho end

/*
============
idBrushBSP::MakeNodePortal

  create the new portal by taking the full plane winding for the cutting
  plane and clipping it by all of parents of this node
============
*/
void idBrushBSP::MakeNodePortal( idBrushBSPNode* node )
{
	idBrushBSPPortal* newPortal, *p;
	idWinding* w;
	int side = 0;

	//puncho start - Phase 2C P2.2: the portal winding in double; in float as before if a clip overflows
	if( !aas_brushWindingsDouble.GetBool() || !NodePortalWindingDouble( node, &w ) )
	{
		w = BaseWindingForNode( node );

		// clip the portal by all the other portals in the node
		for( p = node->portals; p && w; p = p->next[side] )
		{
			if( p->nodes[0] == node )
			{
				side = 0;
				w = w->Clip( p->plane, 0.1f );
			}
			else if( p->nodes[1] == node )
			{
				side = 1;
				w = w->Clip( -p->plane, 0.1f );
			}
			else
			{
				common->Error( "MakeNodePortal: mislinked portal" );
			}
		}
	}
	//puncho end

	if( !w )
	{
		return;
	}

	if( w->IsTiny() )
	{
		delete w;
		return;
	}

	newPortal = new idBrushBSPPortal();
	newPortal->plane = node->plane;
	newPortal->winding = w;
	newPortal->cutSource = node->cutSource;	//puncho - Phase 2C H3
	newPortal->AddToNodes( node->children[0], node->children[1] );
}

/*
============
idBrushBSP::SplitNodePortals

  Move or split the portals that bound the node so that the node's children have portals instead of node.
============
*/
#define	SPLIT_WINDING_EPSILON		0.001f

void idBrushBSP::SplitNodePortals( idBrushBSPNode* node )
{
	int side = 0;
	idBrushBSPPortal* p, *nextPortal, *newPortal;
	idBrushBSPNode* f, *b, *otherNode;
	idPlane* plane;
	idWinding* frontWinding, *backWinding;

	plane = &node->plane;
	f = node->children[0];
	b = node->children[1];

	for( p = node->portals; p; p = nextPortal )
	{
		if( p->nodes[0] == node )
		{
			side = 0;
		}
		else if( p->nodes[1] == node )
		{
			side = 1;
		}
		else
		{
			common->Error( "idBrushBSP::SplitNodePortals: mislinked portal" );
		}
		nextPortal = p->next[side];

		otherNode = p->nodes[!side];
		p->RemoveFromNode( p->nodes[0] );
		p->RemoveFromNode( p->nodes[1] );

		// cut the portal into two portals, one on each side of the cut plane
		//puncho start - Phase 2C P2.2: in double
		if( aas_brushWindingsDouble.GetBool() )
		{
			SplitWindingDouble( *p->winding, *plane, SPLIT_WINDING_EPSILON, &frontWinding, &backWinding );
		}
		else
		{
			p->winding->Split( *plane, SPLIT_WINDING_EPSILON, &frontWinding, &backWinding );
		}
		//puncho end

		if( frontWinding && frontWinding->IsTiny() )
		{
			delete frontWinding;
			frontWinding = NULL;
			//tinyportals++;
		}

		if( backWinding && backWinding->IsTiny() )
		{
			delete backWinding;
			backWinding = NULL;
			//tinyportals++;
		}

		if( !frontWinding && !backWinding )
		{
			// tiny windings on both sides
			continue;
		}

		if( !frontWinding )
		{
			delete backWinding;
			if( side == 0 )
			{
				p->AddToNodes( b, otherNode );
			}
			else
			{
				p->AddToNodes( otherNode, b );
			}
			continue;
		}
		if( !backWinding )
		{
			delete frontWinding;
			if( side == 0 )
			{
				p->AddToNodes( f, otherNode );
			}
			else
			{
				p->AddToNodes( otherNode, f );
			}
			continue;
		}

		// the winding is split
		newPortal = new idBrushBSPPortal();
		*newPortal = *p;
		newPortal->winding = backWinding;
		delete p->winding;
		p->winding = frontWinding;

		if( side == 0 )
		{
			p->AddToNodes( f, otherNode );
			newPortal->AddToNodes( b, otherNode );
		}
		else
		{
			p->AddToNodes( otherNode, f );
			newPortal->AddToNodes( otherNode, b );
		}
	}

	node->portals = NULL;
}

/*
============
idBrushBSP::MakeTreePortals_r
============
*/
void idBrushBSP::MakeTreePortals_r( idBrushBSPNode* node )
{
	int i;
	idBounds bounds;

	numPortals++;
	DisplayRealTimeString( "\r%6d", numPortals );

	bounds = node->GetPortalBounds();

	if( bounds[0][0] >= bounds[1][0] )
	{
		//common->Warning( "node without volume" );
	}

	for( i = 0; i < 3; i++ )
	{
		if( bounds[0][i] < MIN_WORLD_COORD || bounds[1][i] > MAX_WORLD_COORD )
		{
			common->Warning( "node with unbounded volume" );
			break;
		}
	}

	if( !node->children[0] || !node->children[1] )
	{
		return;
	}

	MakeNodePortal( node );
	SplitNodePortals( node );

	MakeTreePortals_r( node->children[0] );
	MakeTreePortals_r( node->children[1] );
}

/*
============
idBrushBSP::MakeOutsidePortals
============
*/
void idBrushBSP::MakeOutsidePortals()
{
	int i, j, n;
	idBounds bounds;
	idBrushBSPPortal* p, *portals[6];
	idVec3 normal;
	idPlane planes[6];

	// pad with some space so there will never be null volume leaves
	bounds = treeBounds.Expand( 32 );

	for( i = 0; i < 3; i++ )
	{
		if( bounds[0][i] > bounds[1][i] )
		{
			common->Error( "empty BSP tree" );
		}
	}

	outside = new idBrushBSPNode();
	outside->parent = NULL;
	outside->children[0] = outside->children[1] = NULL;
	outside->brushList.Clear();
	outside->portals = NULL;
	outside->contents = 0;

	for( i = 0; i < 3; i++ )
	{
		for( j = 0; j < 2; j++ )
		{

			p = new idBrushBSPPortal();
			normal = vec3_origin;
			normal[i] = j ? -1 : 1;
			p->plane.SetNormal( normal );
			p->plane.SetDist( j ? -bounds[j][i] : bounds[j][i] );
			p->winding = new idWinding( p->plane.Normal(), p->plane.Dist() );
			p->cutSource = aasCutSources ? aasCutSources->Add( AASCUT_BOUNDS, -1, -1, p->plane ) : -1;	//puncho - Phase 2C H3
			p->AddToNodes( root, outside );

			n = j * 3 + i;
			portals[n] = p;
		}
	}

	// clip the base windings with all the other planes
	for( i = 0; i < 6; i++ )
	{
		for( j = 0; j < 6; j++ )
		{
			if( j == i )
			{
				continue;
			}
			portals[i]->winding = portals[i]->winding->Clip( portals[j]->plane, ON_EPSILON );
		}
	}
}

/*
============
idBrushBSP::Portalize
============
*/
void idBrushBSP::Portalize()
{
	common->Printf( "[Portalize BSP]\n" );
	common->Printf( "%6d nodes\n", ( numSplits - numPrunedSplits ) * 2 + 1 );
	numPortals = 0;
	MakeOutsidePortals();
	MakeTreePortals_r( root );
	common->Printf( "\r%6d nodes portalized\n", numPortals );
}

/*
=============
LeakFile

Finds the shortest possible chain of portals that
leads from the outside leaf to a specific occupied leaf.
=============
*/
void idBrushBSP::LeakFile( const idStr& fileName )
{
	int count, next, s;
	idVec3 mid;
	idFile* lineFile;
	idBrushBSPNode* node, *nextNode = NULL;
	idBrushBSPPortal* p, *nextPortal = NULL;
	idStr qpath, name;

	if( !outside->occupied )
	{
		return;
	}

	qpath = fileName;
	qpath.SetFileExtension( "lin" );

	common->Printf( "writing %s...\n", qpath.c_str() );

	lineFile = fileSystem->OpenFileWrite( qpath, "fs_devpath" );
	if( !lineFile )
	{
		common->Error( "Couldn't open %s\n", qpath.c_str() );
		return;
	}

	count = 0;
	node = outside;
	while( node->occupied > 1 )
	{

		// find the best portal exit
		next = node->occupied;
		for( p = node->portals; p; p = p->next[!s] )
		{
			s = ( p->nodes[0] == node );
			if( p->nodes[s]->occupied && p->nodes[s]->occupied < next )
			{
				nextPortal = p;
				nextNode = p->nodes[s];
				next = nextNode->occupied;
			}
		}
		node = nextNode;
		mid = nextPortal->winding->GetCenter();
		lineFile->Printf( "%f %f %f\n", mid[0], mid[1], mid[2] );
		count++;
	}

	// add the origin of the entity from which the leak was found
	lineFile->Printf( "%f %f %f\n", leakOrigin[0], leakOrigin[1], leakOrigin[2] );

	fileSystem->CloseFile( lineFile );
}

/*
============
idBrushBSP::FloodThroughPortals

//puncho - R2 widening: this was FloodThroughPortals_r, which called itself once per leaf node; a loop now
(idBrushBSPFloodStack above). Every node gets the depth the calls gave it: one more than the node it was
entered from. The test for a NULL node now comes before the node is read.
============
*/
void idBrushBSP::FloodThroughPortals( idBrushBSPNode* node, int contents, int depth )
{
	idBrushBSPPortal* p, *next;
	idBrushBSPNode* other;
	int s;
	bool enter;
	idBrushBSPFloodStack stack;

	p = NULL;
	enter = true;

	while( true )
	{
		if( enter )
		{
			// what one call did before it went on to the portals
			enter = false;
			if( !node )
			{
				common->Error( "FloodThroughPortals: NULL node\n" );
			}
			if( node->occupied )
			{
				common->Error( "FloodThroughPortals: node already occupied\n" );
			}

			node->occupied = depth;
			p = node->portals;
		}

		// go on with the portals of the node
		while( p )
		{
			s = ( p->nodes[1] == node );
			next = p->next[s];
			other = p->nodes[!s];

			// if the node at the other side of the portal is removed
			if( !other )
			{
				p = next;
				continue;
			}

			// if the node at the other side of the portal is occupied already
			if( other->occupied )
			{
				p = next;
				continue;
			}

			// can't flood through the portal if it has the seperating contents at the other side
			if( other->contents & contents )
			{
				p = next;
				continue;
			}

			// flood through the current portal; this node goes on with its next portal afterwards
			stack.Push( node, next, depth );
			node = other;
			depth = depth + 1;
			enter = true;
			break;
		}

		if( enter )
		{
			continue;
		}

		if( !stack.Pop( node, p, depth ) )
		{
			break;
		}
	}
}

/*
============
idBrushBSP::FloodFromOrigin
============
*/
bool idBrushBSP::FloodFromOrigin( const idVec3& origin, int contents )
{
	idBrushBSPNode* node;

	//find the leaf to start in
	node = root;
	while( node->children[0] && node->children[1] )
	{

		if( node->plane.Side( origin ) == PLANESIDE_BACK )
		{
			node = node->children[1];
		}
		else
		{
			node = node->children[0];
		}
	}

	if( !node )
	{
		return false;
	}

	// if inside the inside/outside seperating contents
	if( node->contents & contents )
	{
		return false;
	}

	// if the node is already occupied
	if( node->occupied )
	{
		return false;
	}

	FloodThroughPortals( node, contents, 1 );	//puncho - R2 widening

	return true;
}

/*
============
idBrushBSP::FloodFromEntities

  Marks all nodes that can be reached by entites.
============
*/
bool idBrushBSP::FloodFromEntities( const idMapFile* mapFile, int contents, const idStrList& classNames )
{
	int i, j;
	bool inside;
	idVec3 origin;
	idMapEntity* mapEnt;
	idStr classname;

	inside = false;
	outside->occupied = 0;

	// skip the first entity which is assumed to be the worldspawn
	for( i = 1; i < mapFile->GetNumEntities(); i++ )
	{

		mapEnt = mapFile->GetEntity( i );

		if( !mapEnt->epairs.GetVector( "origin", "", origin ) )
		{
			continue;
		}

		if( !mapEnt->epairs.GetString( "classname", "", classname ) )
		{
			continue;
		}

		for( j = 0; j < classNames.Num(); j++ )
		{
			if( classname.Icmp( classNames[j] ) == 0 )
			{
				break;
			}
		}

		if( j >= classNames.Num() )
		{
			continue;
		}

		origin[2] += 1;

		// nudge around a little
		if( FloodFromOrigin( origin, contents ) )
		{
			inside = true;
		}

		if( outside->occupied )
		{
			leakOrigin = origin;
			break;
		}
	}

	if( !inside )
	{
		common->Warning( "no entities inside" );
	}
	else if( outside->occupied )
	{
		//puncho - Phase 2C H3 (F4): the entity's place in the map file (sinkbroom's "// entity N") and its name
		const idMapEntity* leaked = mapFile->GetEntity( i );
		common->Warning( "reached outside from entity %d (%s%s%s)", leaked->GetFileNumber(), classname.c_str(), leaked->epairs.FindKey( "name" ) ? " " : "",
						 leaked->epairs.GetString( "name" ) );
	}

	return ( inside && !outside->occupied );
}

/*
============
idBrushBSP::RemoveOutside_r
============
*/
void idBrushBSP::RemoveOutside_r( idBrushBSPNode* node, int contents )
{

	if( !node )
	{
		return;
	}

	if( node->children[0] || node->children[1] )
	{
		RemoveOutside_r( node->children[0], contents );
		RemoveOutside_r( node->children[1], contents );
		return;
	}

	if( !node->occupied )
	{
		if( !( node->contents & contents ) )
		{
			outsideLeafNodes++;
			node->contents |= contents;
		}
		else
		{
			solidLeafNodes++;
		}
	}
	else
	{
		insideLeafNodes++;
	}
}

/*
============
idBrushBSP::RemoveOutside
============
*/
bool idBrushBSP::RemoveOutside( const idMapFile* mapFile, int contents, const idStrList& classNames )
{
	common->Printf( "[Remove Outside]\n" );

	solidLeafNodes = outsideLeafNodes = insideLeafNodes = 0;

	if( !FloodFromEntities( mapFile, contents, classNames ) )
	{
		return false;
	}

	RemoveOutside_r( root, contents );

	common->Printf( "%6d solid leaf nodes\n", solidLeafNodes );
	common->Printf( "%6d outside leaf nodes\n", outsideLeafNodes );
	common->Printf( "%6d inside leaf nodes\n", insideLeafNodes );

	//PruneTree( contents );

	return true;
}

/*
============
idBrushBSP::SetPortalPlanes_r
============
*/
void idBrushBSP::SetPortalPlanes_r( idBrushBSPNode* node, idPlaneSet& planeList )
{
	int s;
	idBrushBSPPortal* p;

	if( !node )
	{
		return;
	}

	for( p = node->portals; p; p = p->next[s] )
	{
		s = ( p->nodes[1] == node );
		if( p->planeNum == -1 )
		{
			p->planeNum = planeList.FindPlane( p->plane, PORTAL_PLANE_NORMAL_EPSILON, PORTAL_PLANE_DIST_EPSILON );
		}
	}
	SetPortalPlanes_r( node->children[0], planeList );
	SetPortalPlanes_r( node->children[1], planeList );
}

/*
============
idBrushBSP::SetPortalPlanes

  give all portals a plane number
============
*/
void idBrushBSP::SetPortalPlanes()
{
	SetPortalPlanes_r( root, portalPlanes );
}

/*
============
idBrushBSP::MergeLeafNodePortals
============
*/
void idBrushBSP::MergeLeafNodePortals( idBrushBSPNode* node, int skipContents )
{
	int s1, s2;
	bool foundPortal;
	idBrushBSPPortal* p1, *p2, *nextp1, *nextp2;
	idWinding* newWinding, *reverse;

	// pass 1: merge all portals that seperate the same leaf nodes
	for( p1 = node->GetPortals(); p1; p1 = nextp1 )
	{
		s1 = ( p1->GetNode( 1 ) == node );
		nextp1 = p1->Next( s1 );

		for( p2 = nextp1; p2; p2 = nextp2 )
		{
			s2 = ( p2->GetNode( 1 ) == node );
			nextp2 = p2->Next( s2 );

			// if both portals seperate the same leaf nodes
			if( p1->nodes[!s1] == p2->nodes[!s2] )
			{

				// add the winding of p2 to the winding of p1
				p1->winding->AddToConvexHull( p2->winding, p1->plane.Normal() );

				// delete p2
				p2->RemoveFromNode( p2->nodes[0] );
				p2->RemoveFromNode( p2->nodes[1] );
				delete p2;

				numMergedPortals++;

				nextp1 = node->GetPortals();
				break;
			}
		}
	}

	// pass 2: merge all portals in the same plane if they all have the skip contents at the other side
	for( p1 = node->GetPortals(); p1; p1 = nextp1 )
	{
		s1 = ( p1->GetNode( 1 ) == node );
		nextp1 = p1->Next( s1 );

		if( !( p1->nodes[!s1]->contents & skipContents ) )
		{
			continue;
		}

		// test if all portals in this plane have the skip contents at the other side
		foundPortal = false;
		for( p2 = node->GetPortals(); p2; p2 = nextp2 )
		{
			s2 = ( p2->GetNode( 1 ) == node );
			nextp2 = p2->Next( s2 );

			if( p2 == p1 || ( p2->planeNum & ~1 ) != ( p1->planeNum & ~1 ) )
			{
				continue;
			}
			foundPortal = true;
			if( !( p2->nodes[!s2]->contents & skipContents ) )
			{
				break;
			}
		}

		// if all portals in this plane have the skip contents at the other side
		if( !p2 && foundPortal )
		{
			for( p2 = node->GetPortals(); p2; p2 = nextp2 )
			{
				s2 = ( p2->GetNode( 1 ) == node );
				nextp2 = p2->Next( s2 );

				if( p2 == p1 || ( p2->planeNum & ~1 ) != ( p1->planeNum & ~1 ) )
				{
					continue;
				}

				// add the winding of p2 to the winding of p1
				p1->winding->AddToConvexHull( p2->winding, p1->plane.Normal() );

				// delete p2
				p2->RemoveFromNode( p2->nodes[0] );
				p2->RemoveFromNode( p2->nodes[1] );
				delete p2;

				numMergedPortals++;
			}
			nextp1 = node->GetPortals();
		}
	}

	// pass 3: try to merge portals in the same plane that have the skip contents at the other side
	for( p1 = node->GetPortals(); p1; p1 = nextp1 )
	{
		s1 = ( p1->GetNode( 1 ) == node );
		nextp1 = p1->Next( s1 );

		if( !( p1->nodes[!s1]->contents & skipContents ) )
		{
			continue;
		}

		for( p2 = nextp1; p2; p2 = nextp2 )
		{
			s2 = ( p2->GetNode( 1 ) == node );
			nextp2 = p2->Next( s2 );

			if( !( p2->nodes[!s2]->contents & skipContents ) )
			{
				continue;
			}

			if( ( p2->planeNum & ~1 ) != ( p1->planeNum & ~1 ) )
			{
				continue;
			}

			// try to merge the two portal windings
			if( p2->planeNum == p1->planeNum )
			{
				newWinding = p1->winding->TryMerge( *p2->winding, p1->plane.Normal() );
			}
			else
			{
				reverse = p2->winding->Reverse();
				newWinding = p1->winding->TryMerge( *reverse, p1->plane.Normal() );
				delete reverse;
			}

			// if successfully merged
			if( newWinding )
			{

				// replace the winding of the first portal
				delete p1->winding;
				p1->winding = newWinding;

				// delete p2
				p2->RemoveFromNode( p2->nodes[0] );
				p2->RemoveFromNode( p2->nodes[1] );
				delete p2;

				numMergedPortals++;

				nextp1 = node->GetPortals();
				break;
			}
		}
	}
}

//puncho start - Phase 2C wave 2 (aas_mergeIndex)
/*
============
idBrushBSP::MergeGroups

The groups of mergeList[0 .. count) (its NULL entries left out, and with skipOnly also every portal without the skip
contents behind it): by the node on the other side, or by plane pair (planeNum & ~1). A group's portals are linked in list
order through mergeNext from its first portal; mergeFlags of a first portal holds the group's size, with bit 30 when one
of them has no skip contents behind it, and -1 for every other portal. Returns the number of groups.
============
*/
int idBrushBSP::MergeGroups( const idBrushBSPNode* node, int count, bool byPlane, bool skipOnly, int skipContents )
{
	int size = 16;
	while( size < count * 2 )
	{
		size <<= 1;
	}
	mergeTable.AssureSize( size );
	mergeKeys.AssureSize( size );
	for( int i = 0; i < size; i++ )
	{
		mergeTable[i] = -1;
	}
	mergeNext.AssureSize( count );
	mergeLast.AssureSize( count );
	mergeFlags.AssureSize( count );

	int groups = 0;
	for( int i = 0; i < count; i++ )
	{
		mergeFlags[i] = -1;
		const idBrushBSPPortal* p = mergeList[i];
		if( !p )
		{
			continue;
		}
		const int s = ( p->nodes[1] == node );
		const bool skip = ( p->nodes[!s]->contents & skipContents ) != 0;
		if( skipOnly && !skip )
		{
			continue;
		}
		const uintptr_t key = byPlane ? ( uintptr_t )( p->planeNum & ~1 ) : ( uintptr_t )p->nodes[!s];
		const uint64 h = ( uint64 )key * 0x9E3779B97F4A7C15ULL;
		int slot = ( int )( h >> 32 ) & ( size - 1 );
		while( mergeTable[slot] >= 0 && mergeKeys[slot] != key )
		{
			slot = ( slot + 1 ) & ( size - 1 );
		}
		mergeNext[i] = -1;
		const int noSkip = skip ? 0 : ( 1 << 30 );
		if( mergeTable[slot] < 0 )
		{
			mergeTable[slot] = i;
			mergeKeys[slot] = key;
			mergeLast[i] = i;
			mergeFlags[i] = 1 | noSkip;
			groups++;
		}
		else
		{
			const int first = mergeTable[slot];
			mergeNext[mergeLast[first]] = i;
			mergeLast[first] = i;
			mergeFlags[first] = ( mergeFlags[first] + 1 ) | noSkip;
		}
	}
	return groups;
}

/*
============
idBrushBSP::MergeGroupInto

The first portal of a group takes the windings of the others, in list order, as MergeLeafNodePortals' first and second
passes do, and the others are removed.
============
*/
void idBrushBSP::MergeGroupInto( int first )
{
	idBrushBSPPortal* p1 = mergeList[first];
	for( int j = mergeNext[first]; j >= 0; j = mergeNext[j] )
	{
		idBrushBSPPortal* p2 = mergeList[j];

		// add the winding of p2 to the winding of p1
		p1->winding->AddToConvexHull( p2->winding, p1->plane.Normal() );

		// delete p2
		p2->RemoveFromNode( p2->nodes[0] );
		p2->RemoveFromNode( p2->nodes[1] );
		delete p2;
		mergeList[j] = NULL;

		numMergedPortals++;
	}
}

/*
============
idBrushBSP::MergeLeafNodePortalsIndexed

MergeLeafNodePortals' three passes over groups of the node's portals; the same merges in the same order within each group,
so the same windings byte for byte (a merge changes only its own group, and the groups' merges do not depend on each
other's order):
  pass 1: the linked pass starts over from the head of the list after each merge, so it always merges into the first
          portal that has a later one with its neighbour, the first such later one; a merge never gives an earlier portal
          a partner. So each group by neighbour: its first portal takes the others, in list order.
  pass 2: a plane pair (planeNum & ~1) whose portals all have the skip contents behind them, two at least: its first
          portal is the first one the linked pass finds eligible, and it takes every other one, in list order. A plane
          with one portal of other contents never merges.
  pass 3: per plane pair, over its portals with the skip contents behind them: the linked pass tries each portal with the
          later ones of its plane and starts over after a merge; within one group that is the first mergeable pair in
          list order each time, as here (other groups' pairs are not tested together with this one's).
A node with few portals, or with a portal to itself, goes through MergeLeafNodePortals.
============
*/
void idBrushBSP::MergeLeafNodePortalsIndexed( idBrushBSPNode* node, int skipContents )
{
	int s;
	idBrushBSPPortal* p;

	mergeList.SetNum( 0 );
	for( p = node->GetPortals(); p; p = p->Next( s ) )
	{
		s = ( p->GetNode( 1 ) == node );
		if( p->nodes[0] == p->nodes[1] )
		{
			MergeLeafNodePortals( node, skipContents );
			return;
		}
		mergeList.Append( p );
	}
	const int count = mergeList.Num();
	if( count < MERGE_INDEX_MIN_PORTALS )
	{
		MergeLeafNodePortals( node, skipContents );
		return;
	}

	// pass 1: merge all portals that seperate the same leaf nodes
	MergeGroups( node, count, false, false, skipContents );
	for( int i = 0; i < count; i++ )
	{
		if( mergeFlags[i] >= 2 )
		{
			MergeGroupInto( i );
		}
	}

	// pass 2: merge all portals in the same plane if they all have the skip contents at the other side
	MergeGroups( node, count, true, false, skipContents );
	for( int i = 0; i < count; i++ )
	{
		if( mergeFlags[i] >= 2 && !( mergeFlags[i] & ( 1 << 30 ) ) )
		{
			MergeGroupInto( i );
		}
	}

	// pass 3: try to merge portals in the same plane that have the skip contents at the other side
	MergeGroups( node, count, true, true, skipContents );
	for( int i = 0; i < count; i++ )
	{
		if( mergeFlags[i] < 2 )
		{
			continue;
		}
		mergeGroup.SetNum( 0 );
		for( int j = i; j >= 0; j = mergeNext[j] )
		{
			mergeGroup.Append( j );
		}
		bool merged = true;
		while( merged )
		{
			merged = false;
			for( int a = 0; a < mergeGroup.Num() && !merged; a++ )
			{
				idBrushBSPPortal* p1 = mergeList[mergeGroup[a]];
				if( !p1 )
				{
					continue;
				}
				for( int b = a + 1; b < mergeGroup.Num(); b++ )
				{
					idBrushBSPPortal* p2 = mergeList[mergeGroup[b]];
					if( !p2 )
					{
						continue;
					}

					// try to merge the two portal windings
					idWinding* newWinding;
					if( p2->planeNum == p1->planeNum )
					{
						newWinding = p1->winding->TryMerge( *p2->winding, p1->plane.Normal() );
					}
					else
					{
						idWinding* reverse = p2->winding->Reverse();
						newWinding = p1->winding->TryMerge( *reverse, p1->plane.Normal() );
						delete reverse;
					}

					// if successfully merged
					if( newWinding )
					{
						// replace the winding of the first portal
						delete p1->winding;
						p1->winding = newWinding;

						// delete p2
						p2->RemoveFromNode( p2->nodes[0] );
						p2->RemoveFromNode( p2->nodes[1] );
						delete p2;
						mergeList[mergeGroup[b]] = NULL;

						numMergedPortals++;
						merged = true;
						break;
					}
				}
			}
		}
	}
}
//puncho end

/*
============
idBrushBSP::MergePortals_r
============
*/
void idBrushBSP::MergePortals_r( idBrushBSPNode* node, int skipContents )
{

	if( !node )
	{
		return;
	}

	if( node->contents & skipContents )
	{
		return;
	}

	if( !node->children[0] && !node->children[1] )
	{
		//puncho start - Phase 2C wave 2 (aas_mergeIndex): a leaf node shared by several branches is merged on the first
		// visit only, marked as MeltLeafNodePortals marks its nodes; MergePortals clears the mark
		if( mergeIndexed )
		{
			if( node->GetFlags() & NODE_DONE )
			{
				return;
			}
			node->SetFlag( NODE_DONE );
			MergeLeafNodePortalsIndexed( node, skipContents );
			return;
		}
		//puncho end
		MergeLeafNodePortals( node, skipContents );
		return;
	}

	MergePortals_r( node->children[0], skipContents );
	MergePortals_r( node->children[1], skipContents );
}

/*
============
idBrushBSP::MergePortals
============
*/
void idBrushBSP::MergePortals( int skipContents )
{
	numMergedPortals = 0;
	common->Printf( "[Merge Portals]\n" );
	SetPortalPlanes();
	mergeIndexed = aas_mergeIndex.GetBool();	//puncho - Phase 2C wave 2
	MergePortals_r( root, skipContents );
	//puncho start - Phase 2C wave 2 (aas_mergeIndex): no mark is left for the passes after this one
	if( mergeIndexed )
	{
		root->RemoveFlagRecurse( NODE_DONE );
	}
	//puncho end
	common->Printf( "%6d portals merged\n", numMergedPortals );
}

/*
============
idBrushBSP::PruneMergedTree_r
============
*/
void idBrushBSP::PruneMergedTree_r( idBrushBSPNode* node )
{
	int i;
	idBrushBSPNode* leafNode;

	if( !node )
	{
		return;
	}

	PruneMergedTree_r( node->children[0] );
	PruneMergedTree_r( node->children[1] );

	for( i = 0; i < 2; i++ )
	{
		if( node->children[i] )
		{
			leafNode = node->children[i]->children[0];
			if( leafNode && leafNode == node->children[i]->children[1] )
			{
				if( leafNode->parent == node->children[i] )
				{
					leafNode->parent = node;
				}
				delete node->children[i];
				node->children[i] = leafNode;
			}
		}
	}
}

//puncho start - Phase 2C P2.2: merged leaf nodes removed after the merging
/*
============
idBrushBSP::ResolveMergedLeafNodes_r
============
*/
void idBrushBSP::ResolveMergedLeafNodes_r( idBrushBSPNode* node )
{
	for( int i = 0; i < 2; i++ )
	{
		idBrushBSPNode* child = node->children[i];
		if( !child )
		{
			continue;
		}
		if( child->mergedInto )
		{
			// the leaf node that holds the merged space now
			while( child->mergedInto )
			{
				child = child->mergedInto;
			}
			node->children[i] = child;
		}
		else if( child->children[0] || child->children[1] )
		{
			ResolveMergedLeafNodes_r( child );
		}
	}
}

/*
============
idBrushBSP::RemoveMergedLeafNodes

  TryMergeLeafNodes keeps a merged leaf node, empty, while the tree may still reference it (see there)
============
*/
void idBrushBSP::RemoveMergedLeafNodes()
{
	if( !mergedLeafNodes.Num() )
	{
		return;
	}
	if( root )
	{
		ResolveMergedLeafNodes_r( root );
	}
	for( int i = 0; i < mergedLeafNodes.Num(); i++ )
	{
		delete mergedLeafNodes[i];
	}
	mergedLeafNodes.Clear();
}
//puncho end

/*
============
idBrushBSP::UpdateTreeAfterMerge_r
============
*/
void idBrushBSP::UpdateTreeAfterMerge_r( idBrushBSPNode* node, const idBounds& bounds, idBrushBSPNode* oldNode, idBrushBSPNode* newNode )
{

	if( !node )
	{
		return;
	}

	if( !node->children[0] && !node->children[1] )
	{
		return;
	}

	if( node->children[0] == oldNode )
	{
		node->children[0] = newNode;
	}
	if( node->children[1] == oldNode )
	{
		node->children[1] = newNode;
	}

	switch( bounds.PlaneSide( node->plane, 2.0f ) )
	{
		case PLANESIDE_FRONT:
			UpdateTreeAfterMerge_r( node->children[0], bounds, oldNode, newNode );
			break;
		case PLANESIDE_BACK:
			UpdateTreeAfterMerge_r( node->children[1], bounds, oldNode, newNode );
			break;
		default:
			UpdateTreeAfterMerge_r( node->children[0], bounds, oldNode, newNode );
			UpdateTreeAfterMerge_r( node->children[1], bounds, oldNode, newNode );
			break;
	}
}

/*
============
idBrushBSP::TryMergeLeafNodes

  NOTE: multiple brances of the BSP tree might point to the same leaf node after merging
============
*/
bool idBrushBSP::TryMergeLeafNodes( idBrushBSPPortal* portal, int side )
{
	int i, j, k, s1, s2, s;
	idBrushBSPNode* nodes[2], *node1, *node2;
	idBrushBSPPortal* p1, *p2, *p, *nextp;
	idPlane plane;
	idWinding* w;
	idBounds bounds, b;

	nodes[0] = node1 = portal->nodes[side];
	nodes[1] = node2 = portal->nodes[!side];

	// check if the merged node would still be convex
	for( i = 0; i < 2; i++ )
	{

		j = !i;

		for( p1 = nodes[i]->portals; p1; p1 = p1->next[s1] )
		{
			s1 = ( p1->nodes[1] == nodes[i] );

			if( p1->nodes[!s1] == nodes[j] )
			{
				continue;
			}

			if( s1 )
			{
				plane = -p1->plane;
			}
			else
			{
				plane = p1->plane;
			}

			// all the non seperating portals of the other node should be at the front or on the plane
			for( p2 = nodes[j]->portals; p2; p2 = p2->next[s2] )
			{
				s2 = ( p2->nodes[1] == nodes[j] );

				if( p2->nodes[!s2] == nodes[i] )
				{
					continue;
				}

				w = p2->winding;
				for( k = 0; k < w->GetNumPoints(); k++ )
				{
					if( plane.Distance( ( *w )[k].ToVec3() ) < -0.1f )
					{
						return false;
					}
				}
			}
		}
	}

	// remove all portals that seperate the two nodes
	for( p = node1->portals; p; p = nextp )
	{
		s = ( p->nodes[1] == node1 );
		nextp = p->next[s];

		if( p->nodes[!s] == node2 )
		{
			p->RemoveFromNode( p->nodes[0] );
			p->RemoveFromNode( p->nodes[1] );
			delete p;
		}
	}

	// move all portals of node2 to node1
	for( p = node2->portals; p; p = node2->portals )
	{
		s = ( p->nodes[1] == node2 );

		nodes[s] = node1;
		nodes[!s] = p->nodes[!s];
		p->RemoveFromNode( p->nodes[0] );
		p->RemoveFromNode( p->nodes[1] );
		p->AddToNodes( nodes[0], nodes[1] );
	}

	// get bounds for the new node
	bounds.Clear();
	for( p = node1->portals; p; p = p->next[s] )
	{
		s = ( p->nodes[1] == node1 );
		p->GetWinding()->GetBounds( b );
		bounds += b;
	}

	// replace every reference to node2 by a reference to node1
	UpdateTreeAfterMerge_r( root, bounds, node2, node1 );

	//puncho start - Phase 2C P2.2: UpdateTreeAfterMerge_r passes by the branches the merged portals' bounds are 2 units
	// clear of, but a leaf node's space can reach beyond its portals (a split of a leaf node its portals do not close
	// leaves a huge, unclipped winding): v0001.7k left 7 references to merged leaf nodes on 6 of 66 test maps, harmless
	// only because none had been deleted, and with the double windings one had been (heap corruption). node2 is kept,
	// empty, until RemoveMergedLeafNodes puts the leaf node it is merged into in its place
	if( aas_mergeLeafFix.GetBool() )
	{
		node2->mergedInto = node1;
		mergedLeafNodes.Append( node2 );
		return true;
	}
	//puncho end

	// HarrievG: fixed crash with polygon maps
	if( node2->GetFlags() & NODE_DONE )
	{
		delete node2;
	}
	// HarrievG end

	return true;
}

/*
============
idBrushBSP::MeltFlood

  flood through portals touching the bounds to find all vertices that might be inside the bounds

//puncho - R2 widening: this was MeltFlood_r, which called itself once per leaf node; a loop now
(idBrushBSPFloodStack above). The vertices are found in the order the calls found them.
============
*/
void idBrushBSP::MeltFlood( idBrushBSPNode* node, int skipContents, idBounds& bounds, idVectorSet<idVec3, 3>& vertexList )
{
	int s1, i, depth;
	idBrushBSPPortal* p1, *next;
	idBrushBSPNode* other;
	idBounds b;
	const idWinding* w;
	bool enter;
	idBrushBSPFloodStack stack;

	p1 = NULL;
	depth = 0;
	enter = true;

	while( true )
	{
		if( enter )
		{
			// what one call did before it went on to the nodes at the other side of its portals
			enter = false;
			node->SetFlag( NODE_VISITED );

			for( p1 = node->GetPortals(); p1; p1 = p1->Next( s1 ) )
			{
				s1 = ( p1->GetNode( 1 ) == node );

				if( p1->GetNode( !s1 )->GetFlags() & NODE_VISITED )
				{
					continue;
				}

				w = p1->GetWinding();

				for( i = 0; i < w->GetNumPoints(); i++ )
				{
					if( bounds.ContainsPoint( ( *w )[i].ToVec3() ) )
					{
						vertexList.FindVector( ( *w )[i].ToVec3(), VERTEX_MELT_EPSILON );
					}
				}
			}

			p1 = node->GetPortals();
		}

		// go on with the portals of the node
		while( p1 )
		{
			s1 = ( p1->GetNode( 1 ) == node );
			next = p1->Next( s1 );
			other = p1->GetNode( !s1 );

			if( other->GetFlags() & NODE_VISITED )
			{
				p1 = next;
				continue;
			}

			if( other->GetContents() & skipContents )
			{
				p1 = next;
				continue;
			}

			w = p1->GetWinding();
			w->GetBounds( b );

			if( !bounds.IntersectsBounds( b ) )
			{
				p1 = next;
				continue;
			}

			// the call for the node at the other side; this node goes on with its next portal afterwards
			stack.Push( node, next, depth );
			node = other;
			enter = true;
			break;
		}

		if( enter )
		{
			continue;
		}

		if( !stack.Pop( node, p1, depth ) )
		{
			break;
		}
	}
}

//puncho start - Phase 2C melt index
/*
============
idBrushBSPMeltNode

  A leaf node's record for one MeltPortals: its portals in the order of its list, each with the record of the node at the
  other side, whether that node's contents are skipped, and the winding's bounds (exact: MeltPortalChanged puts the new
  bounds in when a winding gets points); the number of the last flood that entered it. A record of MELT_GRID_MIN_PORTALS
  portals or more gets a grid over the node in x and y that lists for each cell the portals whose bounds, grown by
  MELT_GRID_MARGIN, reach it: Query gives, in the list's order, every portal whose grown bounds touch a bounds, a superset of
  those whose winding bounds do. When a winding grows past its grown bounds the grid is dropped and made again when needed.
============
*/
class idBrushBSPMeltNode
{
public:
	struct entry_t
	{
		idBrushBSPPortal* 	portal;
		idBrushBSPMeltNode* other;
		idBrushBSPNode* 	otherNode;
		idBounds			bounds;
		bool				skip;
	};
	idList<entry_t>			entries;
	bool					built;
	int						flood;
	// the grid, when the record has one
	bool					gridded;
	idList<idBounds>		gridBounds;
	idList<int>				cellFirst;
	idList<int>				cellEntries;
	idList<int>				stamp;
	idBounds				area;
	int						cellsX, cellsY, query;
	float					invCellX, invCellY;

	idBrushBSPMeltNode()
	{
		built = false;
		flood = 0;
		gridded = false;
		cellsX = cellsY = query = 0;
		invCellX = invCellY = 0.0f;
	}
	// monotone in each bound, so two bounds that touch in x and in y share a cell
	void					CellRange( const idBounds& b, int& x0, int& x1, int& y0, int& y1 ) const
	{
		x0 = idMath::ClampInt( 0, cellsX - 1, ( int )idMath::Floor( ( b[0][0] - area[0][0] ) * invCellX ) );
		x1 = idMath::ClampInt( 0, cellsX - 1, ( int )idMath::Floor( ( b[1][0] - area[0][0] ) * invCellX ) );
		y0 = idMath::ClampInt( 0, cellsY - 1, ( int )idMath::Floor( ( b[0][1] - area[0][1] ) * invCellY ) );
		y1 = idMath::ClampInt( 0, cellsY - 1, ( int )idMath::Floor( ( b[1][1] - area[0][1] ) * invCellY ) );
	}
	void					BuildGrid()
	{
		int x0, x1, y0, y1;

		const int num = entries.Num();
		gridBounds.SetNum( num );
		area.Clear();
		for( int i = 0; i < num; i++ )
		{
			gridBounds[i] = entries[i].bounds;
			gridBounds[i].ExpandSelf( MELT_GRID_MARGIN );
			area += gridBounds[i];
		}
		const int side = idMath::ClampInt( 1, MELT_GRID_MAX_CELLS, ( int )idMath::Sqrt( num * 0.5f ) );
		cellsX = cellsY = side;
		invCellX = cellsX / Max( area[1][0] - area[0][0], 1.0f );
		invCellY = cellsY / Max( area[1][1] - area[0][1], 1.0f );
		const int numCells = cellsX * cellsY;
		cellFirst.SetNum( numCells + 1 );
		memset( cellFirst.Ptr(), 0, cellFirst.Num() * sizeof( int ) );
		for( int i = 0; i < num; i++ )
		{
			CellRange( gridBounds[i], x0, x1, y0, y1 );
			for( int y = y0; y <= y1; y++ )
			{
				for( int x = x0; x <= x1; x++ )
				{
					cellFirst[y * cellsX + x + 1]++;
				}
			}
		}
		for( int c = 0; c < numCells; c++ )
		{
			cellFirst[c + 1] += cellFirst[c];
		}
		cellEntries.SetNum( cellFirst[numCells] );
		stamp.SetNum( numCells );	// the fill cursors first, the query stamps after
		memcpy( stamp.Ptr(), cellFirst.Ptr(), numCells * sizeof( int ) );
		for( int i = 0; i < num; i++ )
		{
			CellRange( gridBounds[i], x0, x1, y0, y1 );
			for( int y = y0; y <= y1; y++ )
			{
				for( int x = x0; x <= x1; x++ )
				{
					cellEntries[stamp[y * cellsX + x]++] = i;
				}
			}
		}
		stamp.SetNum( num );
		memset( stamp.Ptr(), 0, num * sizeof( int ) );
		query = 0;
		gridded = true;
	}
	// appends to out, ascending, every entry whose grown bounds touch b
	void					Query( const idBounds& b, idList<int>& out )
	{
		int x0, x1, y0, y1;

		if( !area.IntersectsBounds( b ) )
		{
			return;
		}
		if( ++query == 0 )
		{
			memset( stamp.Ptr(), 0, stamp.Num() * sizeof( int ) );
			query = 1;
		}
		const int first = out.Num();
		CellRange( b, x0, x1, y0, y1 );
		for( int y = y0; y <= y1; y++ )
		{
			for( int x = x0; x <= x1; x++ )
			{
				const int c = y * cellsX + x;
				for( int k = cellFirst[c]; k < cellFirst[c + 1]; k++ )
				{
					const int i = cellEntries[k];
					if( stamp[i] != query && gridBounds[i].IntersectsBounds( b ) )
					{
						stamp[i] = query;
						out.Append( i );
					}
				}
			}
		}
		std::sort( out.Ptr() + first, out.Ptr() + out.Num() );
	}
};

/*
============
idBrushBSPMeltVertices

  idVectorSet<idVec3, 3> as MeltLeafNodePortals uses it (Init, FindVector, Num, operator[]): a vertex is added when no vertex
  of the set lies within epsilon of it in every axis among those whose box key, masked as idHashIndex masks it (32^3 boxes
  of the bounds given to Init), is one of the eight keys idVectorSet::FindVector searches; those are exactly the vertices its
  chains reach, so the same vertices are added in the same order (MeltPortals reads nothing else: the index FindVector
  returns is dropped). The candidates come from a hash of whole-unit cells of the vertices, the cells from floor( x - 0.2 )
  to floor( x + 0.2 ) on each axis holding every vertex within 0.1; both tables are allocated once and emptied by a stamp.
============
*/
class idBrushBSPMeltVertices
{
public:
	idList<idVec3>			vertices;
	idList<int>				boxKey;			// per vertex, its key in idVectorSet's hash, masked
	idList<int>				chain;			// per vertex, the next vertex in its unit cell's bucket
	idList<int>				bucket;			// the first vertex of a unit cell bucket, valid where bucketStamp is stamp
	idList<int>				bucketStamp;
	int						boxMask;		// idHashIndex's hashMask for boxHashSize^3
	int						stamp;
	int						boxHashSize;
	idVec3					mins, maxs;
	float					boxInvSize[3];
	float					boxHalfSize[3];

	idBrushBSPMeltVertices()
	{
		stamp = 0;
		boxHashSize = 0;
		boxMask = 0;
	}
	int						Num() const
	{
		return vertices.Num();
	}
	const idVec3& 			operator[]( const int index ) const
	{
		return vertices[index];
	}
	void					Init( const idVec3& mins, const idVec3& maxs, const int boxHashSize, const int initialSize )
	{
		vertices.AssureSize( initialSize );
		vertices.SetNum( 0 );
		boxMask = boxHashSize * boxHashSize * boxHashSize - 1;	// idHashIndex: a power of two, the mask is size - 1
		if( bucket.Num() == 0 )
		{
			bucket.SetNum( 1 << 16 );
			bucketStamp.SetNum( 1 << 16 );
			memset( bucketStamp.Ptr(), 0, bucketStamp.Num() * sizeof( int ) );
			stamp = 0;
		}
		if( ++stamp == 0 )
		{
			memset( bucketStamp.Ptr(), 0, bucketStamp.Num() * sizeof( int ) );
			stamp = 1;
		}
		this->mins = mins;
		this->maxs = maxs;
		this->boxHashSize = boxHashSize;
		for( int i = 0; i < 3; i++ )
		{
			const float boxSize = ( maxs[i] - mins[i] ) / ( float ) boxHashSize;
			boxInvSize[i] = 1.0f / boxSize;
			boxHalfSize[i] = boxSize * 0.5f;
		}
	}
	// unsigned: the products wrap by the standard (a signed overflow is undefined for GCC and clang); the low bits the
	// callers mask are those of the two's complement products, as before
	static unsigned int		CellKey( const int x, const int y, const int z )
	{
		return ( ( unsigned int )x * 73856093u ) ^ ( ( unsigned int )y * 19349663u ) ^ ( ( unsigned int )z * 83492791u );
	}
	// a vertex within epsilon of v whose masked box key is one of keys[8], or -1
	int						Near( const idVec3& v, const float epsilon, const int keys[8] ) const
	{
		int lo[3], hi[3];

		for( int k = 0; k < 3; k++ )
		{
			lo[k] = ( int )idMath::Floor( v[k] - 0.2f );
			hi[k] = ( int )idMath::Floor( v[k] + 0.2f );
		}
		const int mask = bucket.Num() - 1;
		for( int x = lo[0]; x <= hi[0]; x++ )
		{
			for( int y = lo[1]; y <= hi[1]; y++ )
			{
				for( int z = lo[2]; z <= hi[2]; z++ )
				{
					const int h = ( int )( CellKey( x, y, z ) & ( unsigned int )mask );
					if( bucketStamp[h] != stamp )
					{
						continue;
					}
					for( int j = bucket[h]; j >= 0; j = chain[j] )
					{
						const idVec3& lv = vertices[j];
						int k;
						for( k = 0; k < 3; k++ )
						{
							if( idMath::Fabs( lv[k] - v[k] ) > epsilon )
							{
								break;
							}
						}
						if( k < 3 )
						{
							continue;
						}
						for( k = 0; k < 8; k++ )
						{
							if( keys[k] == boxKey[j] )
							{
								return j;
							}
						}
					}
				}
			}
		}
		return -1;
	}
	int						FindVector( const idVec3& v, const float epsilon )
	{
		int i, j, hashKey, partialHashKey[3], keys[8];

		assert( epsilon <= 0.1f );	// the unit cells searched by Near hold every vertex within 0.1
		for( i = 0; i < 3; i++ )
		{
			assert( epsilon <= boxHalfSize[i] );
			partialHashKey[i] = ( int )( ( v[i] - mins[i] - boxHalfSize[i] ) * boxInvSize[i] );
		}
		// the eight boxes idVectorSet::FindVector searches, masked as idHashIndex::First masks them
		for( i = 0; i < ( 1 << 3 ); i++ )
		{
			hashKey = 0;
			for( j = 0; j < 3; j++ )
			{
				hashKey *= boxHashSize;
				hashKey += partialHashKey[j] + ( ( i >> j ) & 1 );
			}
			keys[i] = hashKey & boxMask;
		}
		const int found = Near( v, epsilon, keys );
		if( found >= 0 )
		{
			return found;
		}

		// the box key idVectorSet gives the new vertex (idHashIndex::Add masks it)
		hashKey = 0;
		for( i = 0; i < 3; i++ )
		{
			hashKey *= boxHashSize;
			hashKey += ( int )( ( v[i] - mins[i] ) * boxInvSize[i] );
		}
		const int index = vertices.Num();
		const int h = ( int )( CellKey( ( int )idMath::Floor( v[0] ), ( int )idMath::Floor( v[1] ), ( int )idMath::Floor( v[2] ) ) & ( unsigned int )( bucket.Num() - 1 ) );
		if( chain.Num() <= index )
		{
			chain.SetNum( index + 1 );
			boxKey.SetNum( index + 1 );
		}
		chain[index] = ( bucketStamp[h] == stamp ) ? bucket[h] : -1;
		boxKey[index] = hashKey & boxMask;
		bucket[h] = index;
		bucketStamp[h] = stamp;
		vertices.Append( v );
		return index;
	}
};

/*
============
idBrushBSP::MeltRecord

  the node's record for this MeltPortals, made empty when first asked for
============
*/
idBrushBSPMeltNode* idBrushBSP::MeltRecord( idBrushBSPNode* node )
{
	if( !node->meltNode )
	{
		node->meltNode = new idBrushBSPMeltNode;
		meltNodes.Append( node );
	}
	return node->meltNode;
}

/*
============
idBrushBSP::MeltBuildRecord
============
*/
void idBrushBSP::MeltBuildRecord( idBrushBSPNode* node, idBrushBSPMeltNode* record, int skipContents )
{
	int s;

	record->entries.SetNum( 0 );
	for( idBrushBSPPortal* p = node->portals; p; p = p->next[s] )
	{
		s = ( p->nodes[1] == node );
		idBrushBSPMeltNode::entry_t e;
		e.portal = p;
		e.other = MeltRecord( p->nodes[!s] );
		e.otherNode = p->nodes[!s];
		e.skip = ( p->nodes[!s]->contents & skipContents ) != 0;
		p->winding->GetBounds( e.bounds );
		p->meltSlot[s] = record->entries.Num();
		record->entries.Append( e );
	}
	record->built = true;
	if( record->entries.Num() >= MELT_GRID_MIN_PORTALS )
	{
		record->BuildGrid();
	}
}

/*
============
idBrushBSP::MeltPortalChanged

  a portal's winding got points: its bounds in the records of its nodes, and their grids if it grew out of its grown bounds
============
*/
void idBrushBSP::MeltPortalChanged( idBrushBSPPortal* portal )
{
	idBounds b;

	portal->winding->GetBounds( b );
	for( int k = 0; k < 2; k++ )
	{
		idBrushBSPMeltNode* record = portal->nodes[k]->meltNode;
		if( !record || !record->built )
		{
			continue;	// a record built later reads the winding then
		}
		const int slot = portal->meltSlot[k];
		record->entries[slot].bounds = b;
		if( record->gridded )
		{
			const idBounds& g = record->gridBounds[slot];
			if( b[0][0] < g[0][0] || b[0][1] < g[0][1] || b[0][2] < g[0][2] || b[1][0] > g[1][0] || b[1][1] > g[1][1] || b[1][2] > g[1][2] )
			{
				record->BuildGrid();
			}
		}
	}
}

/*
============
idBrushBSP::FreeMeltRecords
============
*/
void idBrushBSP::FreeMeltRecords()
{
	for( int i = 0; i < meltNodes.Num(); i++ )
	{
		delete meltNodes[i]->meltNode;
		meltNodes[i]->meltNode = NULL;
	}
	meltNodes.Clear();
	meltCandidates.Clear();
	meltFrames.Clear();
	meltFrameNodes.Clear();
	delete meltVertices;
	meltVertices = NULL;
}

/*
============
idBrushBSP::MeltFloodIndexed

  MeltFlood's flood over the records: the same nodes in the same order, the same vertices in the same order. On entering a
  node, the points in the bounds of its portals to nodes the flood has not entered; then the way on through the first portal,
  in the list's order, to a node not entered, not skipped, whose winding bounds touch the bounds. A gridded record looks only at
  the entries Query gives (in the list's order; the others' winding bounds miss the bounds, so MeltFlood takes neither a vertex
  nor a way from them). A frame is three ints in meltFrames: the first of its entries in meltCandidates (-1 when the record has
  no grid), the next it looks at (an entry, or a place in meltCandidates), the end; its record is in meltFrameNodes.
============
*/
void idBrushBSP::MeltFloodIndexed( idBrushBSPNode* node, int skipContents, const idBounds& bounds, idBrushBSPMeltVertices& vertexList )
{
	meltFrames.SetNum( 0 );
	meltFrameNodes.SetNum( 0 );
	meltCandidates.SetNum( 0 );
	if( ++meltFlood == 0 )
	{
		for( int i = 0; i < meltNodes.Num(); i++ )
		{
			meltNodes[i]->meltNode->flood = 0;
		}
		meltFlood = 1;
	}
	const int flood = meltFlood;

	idBrushBSPMeltNode* record = MeltRecord( node );
	bool enter = true;
	while( true )
	{
		if( enter )
		{
			enter = false;
			if( !record->built )
			{
				MeltBuildRecord( node, record, skipContents );
			}
			record->flood = flood;
			int first = -1, end = record->entries.Num();
			if( record->gridded )
			{
				first = meltCandidates.Num();
				record->Query( bounds, meltCandidates );
				end = meltCandidates.Num();
			}
			for( int k = ( first < 0 ) ? 0 : first; k < end; k++ )
			{
				const idBrushBSPMeltNode::entry_t& e = record->entries[( first < 0 ) ? k : meltCandidates[k]];
				if( e.other->flood == flood || !bounds.IntersectsBounds( e.bounds ) )
				{
					continue;	// a node entered; or no point of this winding is in the bounds
				}
				const idWinding* w = e.portal->GetWinding();
				for( int i = 0; i < w->GetNumPoints(); i++ )
				{
					if( bounds.ContainsPoint( ( *w )[i].ToVec3() ) )
					{
						vertexList.FindVector( ( *w )[i].ToVec3(), VERTEX_MELT_EPSILON );
					}
				}
			}
			meltFrames.Append( first );
			meltFrames.Append( ( first < 0 ) ? 0 : first );
			meltFrames.Append( end );
			meltFrameNodes.Append( record );
		}

		// the way on from the node on top
		const int f = meltFrames.Num() - 3;
		record = meltFrameNodes[meltFrameNodes.Num() - 1];
		idBrushBSPMeltNode* next = NULL;
		const bool gridded = meltFrames[f] >= 0;
		while( meltFrames[f + 1] < meltFrames[f + 2] )
		{
			const int at = meltFrames[f + 1]++;
			const idBrushBSPMeltNode::entry_t& e = record->entries[gridded ? meltCandidates[at] : at];
			if( e.other->flood == flood || e.skip || !bounds.IntersectsBounds( e.bounds ) )
			{
				continue;
			}
			next = e.other;
			node = e.otherNode;
			break;
		}
		if( next )
		{
			record = next;
			enter = true;
			continue;
		}

		// this node is done: a grid's entries are the last ones in meltCandidates
		if( gridded )
		{
			meltCandidates.SetNum( meltFrames[f] );
		}
		meltFrames.SetNum( f );
		meltFrameNodes.SetNum( meltFrameNodes.Num() - 1 );
		if( meltFrames.Num() == 0 )
		{
			break;
		}
	}
}
//puncho end

/*
============
idBrushBSP::MeltLeafNodePortals
============
*/
void idBrushBSP::MeltLeafNodePortals( idBrushBSPNode* node, int skipContents, idVectorSet<idVec3, 3>& vertexList )
{
	int s1, i;
	idBrushBSPPortal* p1;
	idBounds bounds;

	if( node->GetFlags() & NODE_DONE )
	{
		return;
	}

	node->SetFlag( NODE_DONE );

	// melt things together
	for( p1 = node->GetPortals(); p1; p1 = p1->Next( s1 ) )
	{
		s1 = ( p1->GetNode( 1 ) == node );

		if( p1->GetNode( !s1 )->GetFlags() & NODE_DONE )
		{
			continue;
		}

		p1->winding->GetBounds( bounds );
		bounds.ExpandSelf( 2 * VERTEX_MELT_HASH_SIZE * VERTEX_MELT_EPSILON );
		//puncho start - Phase 2C melt index: the flood over the records marks them with its number, so nothing is cleared,
		// and its vertex set keeps its table
		const int insertedBefore = numInsertedPoints;
		if( meltIndexed )
		{
			if( !meltVertices )
			{
				meltVertices = new idBrushBSPMeltVertices;
			}
			meltVertices->Init( bounds[0], bounds[1], VERTEX_MELT_HASH_SIZE, 128 );
			MeltFloodIndexed( node, skipContents, bounds, *meltVertices );
			for( i = 0; i < meltVertices->Num(); i++ )
			{
				if( p1->winding->InsertPointIfOnEdge( ( *meltVertices )[i], p1->plane, 0.1f ) )
				{
					numInsertedPoints++;
				}
			}
			if( numInsertedPoints != insertedBefore )
			{
				MeltPortalChanged( p1 );
			}
			continue;
		}
		//puncho end
		vertexList.Init( bounds[0], bounds[1], VERTEX_MELT_HASH_SIZE, 128 );

		// get all vertices to be considered
		MeltFlood( node, skipContents, bounds, vertexList );	//puncho - R2 widening
		node->RemoveFlagFlood( NODE_VISITED );

		for( i = 0; i < vertexList.Num(); i++ )
		{
			if( p1->winding->InsertPointIfOnEdge( vertexList[i], p1->plane, 0.1f ) )
			{
				numInsertedPoints++;
			}
		}
	}
	DisplayRealTimeString( "\r%6d", numInsertedPoints );
}

/*
============
idBrushBSP::MeltPortals_r
============
*/
void idBrushBSP::MeltPortals_r( idBrushBSPNode* node, int skipContents, idVectorSet<idVec3, 3>& vertexList )
{
	if( !node )
	{
		return;
	}

	if( node->contents & skipContents )
	{
		return;
	}

	if( !node->children[0] && !node->children[1] )
	{
		MeltLeafNodePortals( node, skipContents, vertexList );
		return;
	}

	MeltPortals_r( node->children[0], skipContents, vertexList );
	MeltPortals_r( node->children[1], skipContents, vertexList );
}

/*
============
idBrushBSP::RemoveLeafNodeColinearPoints
============
*/
void idBrushBSP::RemoveLeafNodeColinearPoints( idBrushBSPNode* node )
{
	int s1;
	idBrushBSPPortal* p1;

	// remove colinear points
	for( p1 = node->GetPortals(); p1; p1 = p1->Next( s1 ) )
	{
		s1 = ( p1->GetNode( 1 ) == node );
		p1->winding->RemoveColinearPoints( p1->plane.Normal(), 0.1f );
	}
}

/*
============
idBrushBSP::RemoveColinearPoints_r
============
*/
void idBrushBSP::RemoveColinearPoints_r( idBrushBSPNode* node, int skipContents )
{
	if( !node )
	{
		return;
	}

	if( node->contents & skipContents )
	{
		return;
	}

	if( !node->children[0] && !node->children[1] )
	{
		RemoveLeafNodeColinearPoints( node );
		return;
	}

	RemoveColinearPoints_r( node->children[0], skipContents );
	RemoveColinearPoints_r( node->children[1], skipContents );
}

/*
============
idBrushBSP::MeltPortals
============
*/
void idBrushBSP::MeltPortals( int skipContents )
{
	idVectorSet<idVec3, 3> vertexList;

	numInsertedPoints = 0;
	common->Printf( "[Melt Portals]\n" );
	RemoveColinearPoints_r( root, skipContents );
	meltIndexed = aas_meltIndex.GetBool();	//puncho - Phase 2C melt index
	MeltPortals_r( root, skipContents, vertexList );
	FreeMeltRecords();	//puncho - Phase 2C melt index
	root->RemoveFlagRecurse( NODE_DONE );
	common->Printf( "\r%6d points inserted\n", numInsertedPoints );
}
