/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2016 Robert Beckebans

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

#include "CollisionModel_local.h"
#include "CollisionModel_load_local.h"

/*
===============================================================================

Optimisation, removal of polygons contained within brushes or solid

===============================================================================
*/

/*
============
idCollisionModelManagerLocal::R_ChoppedAwayByProcBSP
============
*/
int idCollisionModelManagerLocal::R_ChoppedAwayByProcBSP( int nodeNum, idFixedWinding* w, const idVec3& normal, const idVec3& origin, const float radius )
{
	int res;
	idFixedWinding back;
	cm_procNode_t* node;
	float dist;

	do
	{
		node = procNodes + nodeNum;
		dist = node->plane.Normal() * origin + node->plane[3];
		if( dist > radius )
		{
			res = SIDE_FRONT;
		}
		else if( dist < -radius )
		{
			res = SIDE_BACK;
		}
		else
		{
			res = w->Split( &back, node->plane, CHOP_EPSILON );
		}
		if( res == SIDE_FRONT )
		{
			nodeNum = node->children[0];
		}
		else if( res == SIDE_BACK )
		{
			nodeNum = node->children[1];
		}
		else if( res == SIDE_ON )
		{
			// continue with the side the winding faces
			if( node->plane.Normal() * normal > 0.0f )
			{
				nodeNum = node->children[0];
			}
			else
			{
				nodeNum = node->children[1];
			}
		}
		else
		{
			// if either node is not solid
			if( node->children[0] < 0 || node->children[1] < 0 )
			{
				return false;
			}
			// only recurse if the node is not solid
			if( node->children[1] > 0 )
			{
				if( !R_ChoppedAwayByProcBSP( node->children[1], &back, normal, origin, radius ) )
				{
					return false;
				}
			}
			nodeNum = node->children[0];
		}
	}
	while( nodeNum > 0 );
	if( nodeNum < 0 )
	{
		return false;
	}
	return true;
}

/*
============
idCollisionModelManagerLocal::ChoppedAwayByProcBSP
============
*/
int idCollisionModelManagerLocal::ChoppedAwayByProcBSP( const idFixedWinding& w, const idPlane& plane, int contents )
{
	idFixedWinding neww;
	idBounds bounds;
	float radius;
	idVec3 origin;

	// if the .proc file has no BSP tree
	if( procNodes == NULL )
	{
		return false;
	}
	// don't chop if the polygon is not solid
	if( !( contents & CONTENTS_SOLID ) )
	{
		return false;
	}
	// make a local copy of the winding
	neww = w;
	neww.GetBounds( bounds );
	origin = ( bounds[1] - bounds[0] ) * 0.5f;
	radius = origin.Length() + CHOP_EPSILON;
	origin = bounds[0] + origin;
	//
	return R_ChoppedAwayByProcBSP( 0, &neww, plane.Normal(), origin, radius );
}

/*
=============
idCollisionModelManagerLocal::ChopWindingWithBrush

  returns the least number of winding fragments outside the brush
=============
*/
void idCollisionModelManagerLocal::ChopWindingListWithBrush( cm_windingList_t* list, cm_brush_t* b )
{
	int i, k, res, startPlane, planeNum, bestNumWindings;
	idFixedWinding back, front;
	idPlane plane;
	bool chopped;
	int sidedness[MAX_POINTS_ON_WINDING];
	float dist;

	if( b->numPlanes > MAX_POINTS_ON_WINDING )
	{
		return;
	}

	// get sidedness for the list of windings
	for( i = 0; i < b->numPlanes; i++ )
	{
		plane = -b->planes[i];

		dist = plane.Distance( list->origin );
		if( dist > list->radius )
		{
			sidedness[i] = SIDE_FRONT;
		}
		else if( dist < -list->radius )
		{
			sidedness[i] = SIDE_BACK;
		}
		else
		{
			sidedness[i] = list->bounds.PlaneSide( plane );
			if( sidedness[i] == PLANESIDE_FRONT )
			{
				sidedness[i] = SIDE_FRONT;
			}
			else if( sidedness[i] == PLANESIDE_BACK )
			{
				sidedness[i] = SIDE_BACK;
			}
			else
			{
				sidedness[i] = SIDE_CROSS;
			}
		}
	}

	cm_outList->numWindings = 0;
	for( k = 0; k < list->numWindings; k++ )
	{
		//
		startPlane = 0;
		bestNumWindings = 1 + b->numPlanes;
		chopped = false;
		do
		{
			front = list->w[k];
			cm_tmpList->numWindings = 0;
			for( planeNum = startPlane, i = 0; i < b->numPlanes; i++, planeNum++ )
			{

				if( planeNum >= b->numPlanes )
				{
					planeNum = 0;
				}

				res = sidedness[planeNum];

				if( res == SIDE_CROSS )
				{
					plane = -b->planes[planeNum];
					res = front.Split( &back, plane, CHOP_EPSILON );
				}

				// NOTE:	disabling this can create gaps at places where Z-fighting occurs
				//			Z-fighting should not occur but what if there is a decal brush side
				//			with exactly the same size as another brush side ?
				// only leave windings on a brush if the winding plane and brush side plane face the same direction
				if( res == SIDE_ON && list->primitiveNum >= 0 && ( list->normal * b->planes[planeNum].Normal() ) > 0 )
				{
					// return because all windings in the list will be on this brush side plane
					return;
				}

				if( res == SIDE_BACK )
				{
					if( cm_outList->numWindings >= MAX_WINDING_LIST )
					{
						common->Warning( "idCollisionModelManagerLocal::ChopWindingWithBrush: primitive %d more than %d windings", list->primitiveNum, MAX_WINDING_LIST );
						return;
					}
					// winding and brush didn't intersect, store the original winding
					cm_outList->w[cm_outList->numWindings] = list->w[k];
					cm_outList->numWindings++;
					chopped = false;
					break;
				}

				if( res == SIDE_CROSS )
				{
					if( cm_tmpList->numWindings >= MAX_WINDING_LIST )
					{
						common->Warning( "idCollisionModelManagerLocal::ChopWindingWithBrush: primitive %d more than %d windings", list->primitiveNum, MAX_WINDING_LIST );
						return;
					}
					// store the front winding in the temporary list
					cm_tmpList->w[cm_tmpList->numWindings] = back;
					cm_tmpList->numWindings++;
					chopped = true;
				}

				// if already found a start plane which generates less fragments
				if( cm_tmpList->numWindings >= bestNumWindings )
				{
					break;
				}
			}

			// find the best start plane to get the least number of fragments outside the brush
			if( cm_tmpList->numWindings < bestNumWindings )
			{
				bestNumWindings = cm_tmpList->numWindings;
				// store windings from temporary list in the out list
				for( i = 0; i < cm_tmpList->numWindings; i++ )
				{
					if( cm_outList->numWindings + i >= MAX_WINDING_LIST )
					{
						common->Warning( "idCollisionModelManagerLocal::ChopWindingWithBrush: primitive %d more than %d windings", list->primitiveNum, MAX_WINDING_LIST );
						return;
					}
					cm_outList->w[cm_outList->numWindings + i] = cm_tmpList->w[i];
				}
				// if only one winding left then we can't do any better
				if( bestNumWindings == 1 )
				{
					break;
				}
			}

			// try the next start plane
			startPlane++;

		}
		while( chopped && startPlane < b->numPlanes );
		//
		if( chopped )
		{
			cm_outList->numWindings += bestNumWindings;
		}
	}
	for( k = 0; k < cm_outList->numWindings; k++ )
	{
		list->w[k] = cm_outList->w[k];
	}
	list->numWindings = cm_outList->numWindings;
}

/*
============
idCollisionModelManagerLocal::R_ChopWindingListWithTreeBrushes
============
*/
void idCollisionModelManagerLocal::R_ChopWindingListWithTreeBrushes( cm_windingList_t* list, cm_node_t* node, cmVisitedSet_t& visited )
{
	int i;
	cm_brushRef_t* bref;
	cm_brush_t* b;

	while( 1 )
	{
		for( bref = node->brushes; bref; bref = bref->next )
		{
			b = bref->b;
			// if we checked this brush already
			if( !visited.Visit( b ) )
			{
				continue;
			}
			// if the windings in the list originate from this brush
			if( b->primitiveNum == list->primitiveNum )
			{
				continue;
			}
			// if brush has a different contents
			if( b->contents != list->contents )
			{
				continue;
			}
			// brush bounds and winding list bounds should overlap
			for( i = 0; i < 3; i++ )
			{
				if( list->bounds[0][i] > b->bounds[1][i] )
				{
					break;
				}
				if( list->bounds[1][i] < b->bounds[0][i] )
				{
					break;
				}
			}
			if( i < 3 )
			{
				continue;
			}
			// chop windings in the list with brush
			ChopWindingListWithBrush( list, b );
			// if all windings are chopped away we're done
			if( !list->numWindings )
			{
				return;
			}
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( list->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( list->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			R_ChopWindingListWithTreeBrushes( list, node->children[1], visited );
			if( !list->numWindings )
			{
				return;
			}
			node = node->children[0];
		}
	}
}

/*
============
idCollisionModelManagerLocal::WindingOutsideBrushes

  Returns one winding which is not fully contained in brushes.
  We always favor less polygons over a stitched world.
  If the winding is partly contained and the contained pieces can be chopped off
  without creating multiple winding fragments then the chopped winding is returned.
============
*/
idFixedWinding* idCollisionModelManagerLocal::WindingOutsideBrushes( idFixedWinding* w, const idPlane& plane, int contents, int primitiveNum, cm_node_t* headNode )
{
	int i, windingLeft;

	cm_windingList->bounds.Clear();
	for( i = 0; i < w->GetNumPoints(); i++ )
	{
		cm_windingList->bounds.AddPoint( ( *w )[i].ToVec3() );
	}

	cm_windingList->origin = ( cm_windingList->bounds[1] - cm_windingList->bounds[0] ) * 0.5;
	cm_windingList->radius = cm_windingList->origin.Length() + CHOP_EPSILON;
	cm_windingList->origin = cm_windingList->bounds[0] + cm_windingList->origin;
	cm_windingList->bounds[0] -= idVec3( CHOP_EPSILON, CHOP_EPSILON, CHOP_EPSILON );
	cm_windingList->bounds[1] += idVec3( CHOP_EPSILON, CHOP_EPSILON, CHOP_EPSILON );

	cm_windingList->w[0] = *w;
	cm_windingList->numWindings = 1;
	cm_windingList->normal = plane.Normal();
	cm_windingList->contents = contents;
	cm_windingList->primitiveNum = primitiveNum;
	//
	cmVisitedSet_t visited;
	R_ChopWindingListWithTreeBrushes( cm_windingList, headNode, visited );
	//
	if( !cm_windingList->numWindings )
	{
		return NULL;
	}
	if( cm_windingList->numWindings == 1 )
	{
		return &cm_windingList->w[0];
	}
	// if not the world model
	if( numModels != 0 )
	{
		return w;
	}
	// check if winding fragments would be chopped away by the proc BSP tree
	windingLeft = -1;
	for( i = 0; i < cm_windingList->numWindings; i++ )
	{
		if( !ChoppedAwayByProcBSP( cm_windingList->w[i], plane, contents ) )
		{
			if( windingLeft >= 0 )
			{
				return w;
			}
			windingLeft = i;
		}
	}
	if( windingLeft >= 0 )
	{
		return &cm_windingList->w[windingLeft];
	}
	return NULL;
}

/*
===============================================================================

Merging polygons

===============================================================================
*/

/*
=============
idCollisionModelManagerLocal::ReplacePolygons

  does not allow for a node to have multiple references to the same polygon
=============
*/
void idCollisionModelManagerLocal::ReplacePolygons( cm_model_t* model, cm_node_t* node, cm_polygon_t* p1, cm_polygon_t* p2, cm_polygon_t* newp )
{
	cm_polygonRef_t* pref, *lastpref, *nextpref;
	cm_polygon_t* p;
	bool linked;

	while( 1 )
	{
		linked = false;
		lastpref = NULL;
		for( pref = node->polygons; pref; pref = nextpref )
		{
			nextpref = pref->next;
			//
			p = pref->p;
			// if this polygon reference should change
			if( p == p1 || p == p2 )
			{
				// if the new polygon is already linked at this node
				if( linked )
				{
					if( lastpref )
					{
						lastpref->next = nextpref;
					}
					else
					{
						node->polygons = nextpref;
					}
					FreePolygonReference( pref );
					model->numPolygonRefs--;
				}
				else
				{
					pref->p = newp;
					linked = true;
					lastpref = pref;
				}
			}
			else
			{
				lastpref = pref;
			}
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( p1->bounds[0][node->planeType] > node->planeDist && p2->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( p1->bounds[1][node->planeType] < node->planeDist && p2->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			ReplacePolygons( model, node->children[1], p1, p2, newp );
			node = node->children[0];
		}
	}
}

/*
=============
idCollisionModelManagerLocal::TryMergePolygons
=============
*/
#define	CONTINUOUS_EPSILON	0.005f

cm_polygon_t* idCollisionModelManagerLocal::TryMergePolygons( cm_model_t* model, cm_polygon_t* p1, cm_polygon_t* p2 )
{
	int i, j, nexti, prevj;
	int p1BeforeShare, p1AfterShare, p2BeforeShare, p2AfterShare;
	int newEdges[2 * CM_MAX_POLYGON_EDGES + 2], newNumEdges;
	int edgeNum, edgeNum1, edgeNum2, newEdgeNum1, newEdgeNum2;
	cm_edge_t* edge;
	cm_polygon_t* newp;
	idVec3 delta, normal;
	float dot;
	bool keep1, keep2;

	if( p1->material != p2->material )
	{
		return NULL;
	}
	if( idMath::Fabs( p1->plane.Dist() - p2->plane.Dist() ) > NORMAL_EPSILON )
	{
		return NULL;
	}
	for( i = 0; i < 3; i++ )
	{
		if( idMath::Fabs( p1->plane.Normal()[i] - p2->plane.Normal()[i] ) > NORMAL_EPSILON )
		{
			return NULL;
		}
		if( p1->bounds[0][i] > p2->bounds[1][i] )
		{
			return NULL;
		}
		if( p1->bounds[1][i] < p2->bounds[0][i] )
		{
			return NULL;
		}
	}
	//puncho start - Phase 2C P2 (F1d), Opus A review: the plane test above compares components to 0.01, which far from the origin passes planes that are
	// units apart at the polygons; with F1b's welded corners such neighbours share an edge and merge, and the merged
	// polygon (p1's plane) leaves the other face's area up to a unit off the drawn surface. Every vertex of each
	// polygon must also lie on the other's plane.
	if( cm_brushLocalWindings.GetBool() )
	{
		for( int k = 0; k < 2; k++ )
		{
			const cm_polygon_t* a = k ? p2 : p1;
			const cm_polygon_t* b = k ? p1 : p2;
			for( i = 0; i < a->numEdges; i++ )
			{
				const cm_edge_t* e = model->edges + abs( a->edges[i] );
				if( idMath::Fabs( b->plane.Distance( model->vertices[e->vertexNum[0]].p ) ) > CM_MERGE_PLANE_EPSILON
						|| idMath::Fabs( b->plane.Distance( model->vertices[e->vertexNum[1]].p ) ) > CM_MERGE_PLANE_EPSILON )
				{
					return NULL;
				}
			}
		}
	}
	//puncho end
	// this allows for merging polygons with multiple shared edges
	// polygons with multiple shared edges probably never occur tho ;)
	p1BeforeShare = p1AfterShare = p2BeforeShare = p2AfterShare = -1;
	for( i = 0; i < p1->numEdges; i++ )
	{
		nexti = ( i + 1 ) % p1->numEdges;
		for( j = 0; j < p2->numEdges; j++ )
		{
			prevj = ( j + p2->numEdges - 1 ) % p2->numEdges;
			//
			if( abs( p1->edges[i] ) != abs( p2->edges[j] ) )
			{
				// if the next edge of p1 and the previous edge of p2 are the same
				if( abs( p1->edges[nexti] ) == abs( p2->edges[prevj] ) )
				{
					// if both polygons don't use the edge in the same direction
					if( p1->edges[nexti] != p2->edges[prevj] )
					{
						p1BeforeShare = i;
						p2AfterShare = j;
					}
					break;
				}
			}
			// if both polygons don't use the edge in the same direction
			else if( p1->edges[i] != p2->edges[j] )
			{
				// if the next edge of p1 and the previous edge of p2 are not the same
				if( abs( p1->edges[nexti] ) != abs( p2->edges[prevj] ) )
				{
					p1AfterShare = nexti;
					p2BeforeShare = prevj;
					break;
				}
			}
		}
	}
	if( p1BeforeShare < 0 || p1AfterShare < 0 || p2BeforeShare < 0 || p2AfterShare < 0 )
	{
		return NULL;
	}

	// check if the new polygon would still be convex
	edgeNum = p1->edges[p1BeforeShare];
	edge = model->edges + abs( edgeNum );
	delta = model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p -
			model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
	normal = p1->plane.Normal().Cross( delta );
	normal.Normalize();

	edgeNum = p2->edges[p2AfterShare];
	edge = model->edges + abs( edgeNum );
	delta = model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p -
			model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;

	dot = delta * normal;
	if( dot < -CONTINUOUS_EPSILON )
	{
		return NULL;    // not a convex polygon
	}
	keep1 = ( bool )( dot > CONTINUOUS_EPSILON );

	edgeNum = p2->edges[p2BeforeShare];
	edge = model->edges + abs( edgeNum );
	delta = model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p -
			model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
	normal = p1->plane.Normal().Cross( delta );
	normal.Normalize();

	edgeNum = p1->edges[p1AfterShare];
	edge = model->edges + abs( edgeNum );
	delta = model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p -
			model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;

	dot = delta * normal;
	if( dot < -CONTINUOUS_EPSILON )
	{
		return NULL;    // not a convex polygon
	}
	keep2 = ( bool )( dot > CONTINUOUS_EPSILON );

	newEdgeNum1 = newEdgeNum2 = 0;
	// get new edges if we need to replace colinear ones
	if( !keep1 )
	{
		edgeNum1 = p1->edges[p1BeforeShare];
		edgeNum2 = p2->edges[p2AfterShare];
		GetEdge( model, model->vertices[model->edges[abs( edgeNum1 )].vertexNum[INT32_SIGNBITSET( edgeNum1 )]].p,
				 model->vertices[model->edges[abs( edgeNum2 )].vertexNum[INT32_SIGNBITNOTSET( edgeNum2 )]].p,
				 &newEdgeNum1, -1 );
		if( newEdgeNum1 == 0 )
		{
			keep1 = true;
		}
	}
	if( !keep2 )
	{
		edgeNum1 = p2->edges[p2BeforeShare];
		edgeNum2 = p1->edges[p1AfterShare];
		GetEdge( model, model->vertices[model->edges[abs( edgeNum1 )].vertexNum[INT32_SIGNBITSET( edgeNum1 )]].p,
				 model->vertices[model->edges[abs( edgeNum2 )].vertexNum[INT32_SIGNBITNOTSET( edgeNum2 )]].p,
				 &newEdgeNum2, -1 );
		if( newEdgeNum2 == 0 )
		{
			keep2 = true;
		}
	}
	// set edges for new polygon
	newNumEdges = 0;
	if( !keep2 )
	{
		newEdges[newNumEdges++] = newEdgeNum2;
	}
	if( p1AfterShare < p1BeforeShare )
	{
		for( i = p1AfterShare + ( !keep2 ); i <= p1BeforeShare - ( !keep1 ); i++ )
		{
			newEdges[newNumEdges++] = p1->edges[i];
		}
	}
	else
	{
		for( i = p1AfterShare + ( !keep2 ); i < p1->numEdges; i++ )
		{
			newEdges[newNumEdges++] = p1->edges[i];
		}
		for( i = 0; i <= p1BeforeShare - ( !keep1 ); i++ )
		{
			newEdges[newNumEdges++] = p1->edges[i];
		}
	}
	if( !keep1 )
	{
		newEdges[newNumEdges++] = newEdgeNum1;
	}
	if( p2AfterShare < p2BeforeShare )
	{
		for( i = p2AfterShare + ( !keep1 ); i <= p2BeforeShare - ( !keep2 ); i++ )
		{
			newEdges[newNumEdges++] = p2->edges[i];
		}
	}
	else
	{
		for( i = p2AfterShare + ( !keep1 ); i < p2->numEdges; i++ )
		{
			newEdges[newNumEdges++] = p2->edges[i];
		}
		for( i = 0; i <= p2BeforeShare - ( !keep2 ); i++ )
		{
			newEdges[newNumEdges++] = p2->edges[i];
		}
	}

	if( newNumEdges > CM_MAX_POLYGON_EDGES )
	{
		// GetEdge already counted the proposed collinear replacements as users.
		if( !keep1 )
		{
			model->edges[abs( newEdgeNum1 )].numUsers--;
		}
		if( !keep2 )
		{
			model->edges[abs( newEdgeNum2 )].numUsers--;
		}
		numMergesRefused++;
		return NULL;
	}

	newp = AllocPolygon( model, newNumEdges );
	memcpy( newp, p1, sizeof( cm_polygon_t ) );
	memcpy( newp->edges, newEdges, newNumEdges * sizeof( int ) );
	newp->numEdges = newNumEdges;
	newp->checkIndex = -1;
	// increase usage count for the edges of this polygon
	for( i = 0; i < newp->numEdges; i++ )
	{
		if( !keep1 && newp->edges[i] == newEdgeNum1 )
		{
			continue;
		}
		if( !keep2 && newp->edges[i] == newEdgeNum2 )
		{
			continue;
		}
		model->edges[abs( newp->edges[i] )].numUsers++;
	}
	// create new bounds from the merged polygons
	newp->bounds = p1->bounds + p2->bounds;

	return newp;
}

/*
=============
idCollisionModelManagerLocal::MergePolygonWithTreePolygons
=============
*/
bool idCollisionModelManagerLocal::MergePolygonWithTreePolygons( cm_model_t* model, cm_node_t* node, cm_polygon_t* polygon, cmVisitedSet_t& visited )
{
	int i;
	cm_polygonRef_t* pref;
	cm_polygon_t* p, *newp;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			//
			if( p == polygon )
			{
				continue;
			}
			//
			newp = TryMergePolygons( model, polygon, p );
			// if polygons were merged
			if( newp )
			{
				model->numMergedPolys++;
				// replace links to the merged polygons with links to the new polygon
				ReplacePolygons( model, model->node, polygon, p, newp );
				// decrease usage count for edges of both merged polygons
				for( i = 0; i < polygon->numEdges; i++ )
				{
					model->edges[abs( polygon->edges[i] )].numUsers--;
				}
				for( i = 0; i < p->numEdges; i++ )
				{
					model->edges[abs( p->edges[i] )].numUsers--;
				}
				// erase freed addresses so allocator reuse of a freed polygon slot is treated as unvisited
				visited.Erase( polygon );
				visited.Erase( p );
				// free merged polygons
				FreePolygon( model, polygon );
				FreePolygon( model, p );

				return true;
			}
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( polygon->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( polygon->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			if( MergePolygonWithTreePolygons( model, node->children[1], polygon, visited ) )
			{
				return true;
			}
			node = node->children[0];
		}
	}
	return false;
}

/*
=============
idCollisionModelManagerLocal::MergeTreePolygons_r

  try to merge any two polygons with the same surface flags and the same contents
=============
*/
void idCollisionModelManagerLocal::MergeTreePolygons_r( cm_model_t* model, cm_node_t* node, cmVisitedSet_t& visited )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	bool merge;

	while( 1 )
	{
		do
		{
			merge = false;
			for( pref = node->polygons; pref; pref = pref->next )
			{
				p = pref->p;
				// if we checked this polygon already
				if( !visited.Visit( p ) )
				{
					continue;
				}
				// try to merge this polygon with other polygons in the tree
				if( MergePolygonWithTreePolygons( model, model->node, p, visited ) )
				{
					merge = true;
					break;
				}
			}
		}
		while( merge );
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		MergeTreePolygons_r( model, node->children[1], visited );
		node = node->children[0];
	}
}

/*
=============
idCollisionModelManagerLocal::MergeTreePolygons
=============
*/
void idCollisionModelManagerLocal::MergeTreePolygons( cm_model_t* model, cm_node_t* node )
{
	if( model == NULL || node == NULL )
	{
		return;
	}
	cmVisitedSet_t visited;
	visited.Reserve( model->numPolygons );
	MergeTreePolygons_r( model, node, visited );
}

/*
===============================================================================

Find internal edges

===============================================================================
*/

/*

	if (two polygons have the same contents)
		if (the normals of the two polygon planes face towards each other)
			if (an edge is shared between the polygons)
				if (the edge is not shared in the same direction)
					then this is an internal edge
			else
				if (this edge is on the plane of the other polygon)
					if (this edge if fully inside the winding of the other polygon)
						then this edge is an internal edge

*/

/*
=============
idCollisionModelManagerLocal::PointInsidePolygon
=============
*/
bool idCollisionModelManagerLocal::PointInsidePolygon( cm_model_t* model, cm_polygon_t* p, idVec3& v )
{
	int i, edgeNum;
	idVec3* v1, *v2, dir1, dir2, vec;
	cm_edge_t* edge;

	for( i = 0; i < p->numEdges; i++ )
	{
		edgeNum = p->edges[i];
		edge = model->edges + abs( edgeNum );
		//
		v1 = &model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
		v2 = &model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p;
		dir1 = ( *v2 ) - ( *v1 );
		vec = v - ( *v1 );
		dir2 = dir1.Cross( p->plane.Normal() );
		if( vec * dir2 > VERTEX_EPSILON )
		{
			return false;
		}
	}
	return true;
}

/*
=============
idCollisionModelManagerLocal::FindInternalEdgesOnPolygon
=============
*/
void idCollisionModelManagerLocal::FindInternalEdgesOnPolygon( cm_model_t* model, cm_polygon_t* p1, cm_polygon_t* p2 )
{
	int i, j, k, edgeNum;
	cm_edge_t* edge;
	idVec3* v1, *v2, dir1, dir2;
	float d;

	// bounds of polygons should overlap or touch
	for( i = 0; i < 3; i++ )
	{
		if( p1->bounds[0][i] > p2->bounds[1][i] )
		{
			return;
		}
		if( p1->bounds[1][i] < p2->bounds[0][i] )
		{
			return;
		}
	}
	//
	// FIXME: doubled geometry causes problems
	//
	for( i = 0; i < p1->numEdges; i++ )
	{
		edgeNum = p1->edges[i];
		edge = model->edges + abs( edgeNum );
		// if already an internal edge
		if( edge->internal )
		{
			continue;
		}
		//
		v1 = &model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
		v2 = &model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p;
		// if either of the two vertices is outside the bounds of the other polygon
		for( k = 0; k < 3; k++ )
		{
			d = p2->bounds[1][k] + VERTEX_EPSILON;
			if( ( *v1 )[k] > d || ( *v2 )[k] > d )
			{
				break;
			}
			d = p2->bounds[0][k] - VERTEX_EPSILON;
			if( ( *v1 )[k] < d || ( *v2 )[k] < d )
			{
				break;
			}
		}
		if( k < 3 )
		{
			continue;
		}
		//
		k = abs( edgeNum );
		for( j = 0; j < p2->numEdges; j++ )
		{
			if( k == abs( p2->edges[j] ) )
			{
				break;
			}
		}
		// if the edge is shared between the two polygons
		if( j < p2->numEdges )
		{
			// if the edge is used by more than 2 polygons
			if( edge->numUsers > 2 )
			{
				// could still be internal but we'd have to test all polygons using the edge
				continue;
			}
			// if the edge goes in the same direction for both polygons
			if( edgeNum == p2->edges[j] )
			{
				// the polygons can lay ontop of each other or one can obscure the other
				continue;
			}
		}
		// the edge was not shared
		else
		{
			// both vertices should be on the plane of the other polygon
			d = p2->plane.Distance( *v1 );
			if( idMath::Fabs( d ) > VERTEX_EPSILON )
			{
				continue;
			}
			d = p2->plane.Distance( *v2 );
			if( idMath::Fabs( d ) > VERTEX_EPSILON )
			{
				continue;
			}
		}
		// the two polygon plane normals should face towards each other
		dir1 = ( *v2 ) - ( *v1 );
		dir2 = p1->plane.Normal().Cross( dir1 );
		if( p2->plane.Normal() * dir2 < 0 )
		{
			//continue;
			break;
		}
		// if the edge was not shared
		if( j >= p2->numEdges )
		{
			// both vertices of the edge should be inside the winding of the other polygon
			if( !PointInsidePolygon( model, p2, *v1 ) )
			{
				continue;
			}
			if( !PointInsidePolygon( model, p2, *v2 ) )
			{
				continue;
			}
		}
		// we got another internal edge
		edge->internal = true;
		model->numInternalEdges++;
	}
}

/*
=============
idCollisionModelManagerLocal::FindInternalPolygonEdges
=============
*/
void idCollisionModelManagerLocal::FindInternalPolygonEdges( cm_model_t* model, cm_node_t* node, cm_polygon_t* polygon )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;

	if( CM_HasBackSide( polygon->material ) )
	{
		return;
	}

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			//
			// FIXME: use some sort of additional checkcount because currently
			//			polygons can be checked multiple times
			//
			// if the polygons don't have the same contents
			if( p->contents != polygon->contents )
			{
				continue;
			}
			if( p == polygon )
			{
				continue;
			}
			FindInternalEdgesOnPolygon( model, polygon, p );
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		if( polygon->bounds[0][node->planeType] > node->planeDist )
		{
			node = node->children[0];
		}
		else if( polygon->bounds[1][node->planeType] < node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			FindInternalPolygonEdges( model, node->children[1], polygon );
			node = node->children[0];
		}
	}
}

/*
=============
idCollisionModelManagerLocal::FindContainedEdges
=============
*/
void idCollisionModelManagerLocal::FindContainedEdges( cm_model_t* model, cm_polygon_t* p )
{
	int i, edgeNum;
	cm_edge_t* edge;
	idFixedWinding w;

	for( i = 0; i < p->numEdges; i++ )
	{
		edgeNum = p->edges[i];
		edge = model->edges + abs( edgeNum );
		if( edge->internal )
		{
			continue;
		}
		w.Clear();
		w += model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p;
		w += model->vertices[edge->vertexNum[INT32_SIGNBITNOTSET( edgeNum )]].p;
		if( ChoppedAwayByProcBSP( w, p->plane, p->contents ) )
		{
			edge->internal = true;
		}
	}
}

/*
=============
idCollisionModelManagerLocal::FindInternalEdges_r
=============
*/
void idCollisionModelManagerLocal::FindInternalEdges_r( cm_model_t* model, cm_node_t* node, cmVisitedSet_t& visited )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			// if we checked this polygon already
			if( !visited.Visit( p ) )
			{
				continue;
			}

			FindInternalPolygonEdges( model, model->node, p );

			//FindContainedEdges( model, p );
		}
		// if leaf node
		if( node->planeType == -1 )
		{
			break;
		}
		FindInternalEdges_r( model, node->children[1], visited );
		node = node->children[0];
	}
}

/*
=============
idCollisionModelManagerLocal::FindInternalEdges
=============
*/
void idCollisionModelManagerLocal::FindInternalEdges( cm_model_t* model, cm_node_t* node )
{
	if( model == NULL || node == NULL )
	{
		return;
	}
	cmVisitedSet_t visited;
	visited.Reserve( model->numPolygons );
	FindInternalEdges_r( model, node, visited );
}

/*
===============================================================================

Spatial subdivision

===============================================================================
*/

/*
================
CM_FindSplitter
================
*/
static int CM_FindSplitter( const cm_node_t* node, const idBounds& bounds, int* planeType, float* planeDist )
{
	int i, j, type, axis[3], polyCount;
	float dist, t, bestt, size[3];
	cm_brushRef_t* bref;
	cm_polygonRef_t* pref;
	const cm_node_t* n;
	bool forceSplit = false;

	for( i = 0; i < 3; i++ )
	{
		size[i] = bounds[1][i] - bounds[0][i];
		axis[i] = i;
	}
	// sort on largest axis
	for( i = 0; i < 2; i++ )
	{
		if( size[i] < size[i + 1] )
		{
			t = size[i];
			size[i] = size[i + 1];
			size[i + 1] = t;
			j = axis[i];
			axis[i] = axis[i + 1];
			axis[i + 1] = j;
			i = -1;
		}
	}
	// if the node is too small for further splits
	if( size[0] < MIN_NODE_SIZE )
	{
		polyCount = 0;
		for( pref = node->polygons; pref; pref = pref->next )
		{
			polyCount++;
		}
		if( polyCount > MAX_NODE_POLYGONS )
		{
			forceSplit = true;
		}
	}
	// find an axial aligned splitter
	for( i = 0; i < 3; i++ )
	{
		// start with the largest axis first
		type = axis[i];
		bestt = size[i];
		// if the node is small anough in this axis direction
		if( !forceSplit && bestt < MIN_NODE_SIZE )
		{
			break;
		}
		// find an axial splitter from the brush bounding boxes
		// also try brushes from parent nodes
		for( n = node; n; n = n->parent )
		{
			for( bref = n->brushes; bref; bref = bref->next )
			{
				for( j = 0; j < 2; j++ )
				{
					dist = bref->b->bounds[j][type];
					// if the splitter is already used or outside node bounds
					if( dist >= bounds[1][type] || dist <= bounds[0][type] )
					{
						continue;
					}
					// find the most centered splitter
					t = abs( ( bounds[1][type] - dist ) - ( dist - bounds[0][type] ) );
					if( t < bestt )
					{
						bestt = t;
						*planeType = type;
						*planeDist = dist;
					}
				}
			}
		}
		// find an axial splitter from the polygon bounding boxes
		// also try brushes from parent nodes
		for( n = node; n; n = n->parent )
		{
			for( pref = n->polygons; pref; pref = pref->next )
			{
				for( j = 0; j < 2; j++ )
				{
					dist = pref->p->bounds[j][type];
					// if the splitter is already used or outside node bounds
					if( dist >= bounds[1][type] || dist <= bounds[0][type] )
					{
						continue;
					}
					// find the most centered splitter
					t = abs( ( bounds[1][type] - dist ) - ( dist - bounds[0][type] ) );
					if( t < bestt )
					{
						bestt = t;
						*planeType = type;
						*planeDist = dist;
					}
				}
			}
		}
		// if we found a splitter on the largest axis
		if( bestt < size[i] )
		{
			// if forced split due to lots of polygons
			if( forceSplit )
			{
				return true;
			}
			// don't create splitters real close to the bounds
			if( bounds[1][type] - *planeDist > ( MIN_NODE_SIZE * 0.5f ) &&
					*planeDist - bounds[0][type] > ( MIN_NODE_SIZE * 0.5f ) )
			{
				return true;
			}
		}
	}
	return false;
}

/*
================
CM_R_InsideAllChildren
================
*/
static int CM_R_InsideAllChildren( cm_node_t* node, const idBounds& bounds )
{
	assert( node != NULL );
	if( node->planeType != -1 )
	{
		if( bounds[0][node->planeType] >= node->planeDist )
		{
			return false;
		}
		if( bounds[1][node->planeType] <= node->planeDist )
		{
			return false;
		}
		if( !CM_R_InsideAllChildren( node->children[0], bounds ) )
		{
			return false;
		}
		if( !CM_R_InsideAllChildren( node->children[1], bounds ) )
		{
			return false;
		}
	}
	return true;
}

/*
================
idCollisionModelManagerLocal::R_FilterPolygonIntoTree
================
*/
void idCollisionModelManagerLocal::R_FilterPolygonIntoTree( cm_model_t* model, cm_node_t* node, cm_polygonRef_t* pref, cm_polygon_t* p )
{
	assert( node != NULL );
	while( node->planeType != -1 )
	{
		if( CM_R_InsideAllChildren( node, p->bounds ) )
		{
			break;
		}
		if( p->bounds[0][node->planeType] >= node->planeDist )
		{
			node = node->children[0];
		}
		else if( p->bounds[1][node->planeType] <= node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			R_FilterPolygonIntoTree( model, node->children[1], NULL, p );
			node = node->children[0];
		}
	}
	if( pref )
	{
		pref->next = node->polygons;
		node->polygons = pref;
	}
	else
	{
		AddPolygonToNode( model, node, p );
	}
}

/*
================
idCollisionModelManagerLocal::R_FilterBrushIntoTree
================
*/
void idCollisionModelManagerLocal::R_FilterBrushIntoTree( cm_model_t* model, cm_node_t* node, cm_brushRef_t* pref, cm_brush_t* b )
{
	assert( node != NULL );
	while( node->planeType != -1 )
	{
		if( CM_R_InsideAllChildren( node, b->bounds ) )
		{
			break;
		}
		if( b->bounds[0][node->planeType] >= node->planeDist )
		{
			node = node->children[0];
		}
		else if( b->bounds[1][node->planeType] <= node->planeDist )
		{
			node = node->children[1];
		}
		else
		{
			R_FilterBrushIntoTree( model, node->children[1], NULL, b );
			node = node->children[0];
		}
	}
	if( pref )
	{
		pref->next = node->brushes;
		node->brushes = pref;
	}
	else
	{
		AddBrushToNode( model, node, b );
	}
}

/*
================
idCollisionModelManagerLocal::R_CreateAxialBSPTree

  a brush or polygon is linked in the node closest to the root where
  the brush or polygon is inside all children
================
*/
cm_node_t* idCollisionModelManagerLocal::R_CreateAxialBSPTree( cm_model_t* model, cm_node_t* node, const idBounds& bounds )
{
	int planeType;
	float planeDist;
	cm_polygonRef_t* pref, *nextpref, *prevpref;
	cm_brushRef_t* bref, *nextbref, *prevbref;
	cm_node_t* frontNode, *backNode, *n;
	idBounds frontBounds, backBounds;

	if( !CM_FindSplitter( node, bounds, &planeType, &planeDist ) )
	{
		node->planeType = -1;
		return node;
	}
	// create two child nodes
	frontNode = AllocNode( model, NODE_BLOCK_SIZE_LARGE );
	memset( frontNode, 0, sizeof( cm_node_t ) );
	frontNode->parent = node;
	frontNode->planeType = -1;
	//
	backNode = AllocNode( model, NODE_BLOCK_SIZE_LARGE );
	memset( backNode, 0, sizeof( cm_node_t ) );
	backNode->parent = node;
	backNode->planeType = -1;
	//
	model->numNodes += 2;
	// set front node bounds
	frontBounds = bounds;
	frontBounds[0][planeType] = planeDist;
	// set back node bounds
	backBounds = bounds;
	backBounds[1][planeType] = planeDist;
	//
	node->planeType = planeType;
	node->planeDist = planeDist;
	node->children[0] = frontNode;
	node->children[1] = backNode;
	// filter polygons and brushes down the tree if necesary
	for( n = node; n; n = n->parent )
	{
		prevpref = NULL;
		for( pref = n->polygons; pref; pref = nextpref )
		{
			nextpref = pref->next;
			// if polygon is not inside all children
			if( !CM_R_InsideAllChildren( n, pref->p->bounds ) )
			{
				// filter polygon down the tree
				R_FilterPolygonIntoTree( model, n, pref, pref->p );
				if( prevpref )
				{
					prevpref->next = nextpref;
				}
				else
				{
					n->polygons = nextpref;
				}
			}
			else
			{
				prevpref = pref;
			}
		}
		prevbref = NULL;
		for( bref = n->brushes; bref; bref = nextbref )
		{
			nextbref = bref->next;
			// if brush is not inside all children
			if( !CM_R_InsideAllChildren( n, bref->b->bounds ) )
			{
				// filter brush down the tree
				R_FilterBrushIntoTree( model, n, bref, bref->b );
				if( prevbref )
				{
					prevbref->next = nextbref;
				}
				else
				{
					n->brushes = nextbref;
				}
			}
			else
			{
				prevbref = bref;
			}
		}
	}
	R_CreateAxialBSPTree( model, frontNode, frontBounds );
	R_CreateAxialBSPTree( model, backNode, backBounds );
	return node;
}

/*
int cm_numSavedPolygonLinks;
int cm_numSavedBrushLinks;

int CM_R_CountChildren( cm_node_t *node ) {
	if ( node->planeType == -1 ) {
		return 0;
	}
	return 2 + CM_R_CountChildren(node->children[0]) + CM_R_CountChildren(node->children[1]);
}

void CM_R_TestOptimisation( cm_node_t *node ) {
	int polyCount, brushCount, numChildren;
	cm_polygonRef_t *pref;
	cm_brushRef_t *bref;

	if ( node->planeType == -1 ) {
		return;
	}
	polyCount = 0;
	for ( pref = node->polygons; pref; pref = pref->next) {
		polyCount++;
	}
	brushCount = 0;
	for ( bref = node->brushes; bref; bref = bref->next) {
		brushCount++;
	}
	if ( polyCount || brushCount ) {
		numChildren = CM_R_CountChildren( node );
		cm_numSavedPolygonLinks += (numChildren - 1) * polyCount;
		cm_numSavedBrushLinks += (numChildren - 1) * brushCount;
	}
	CM_R_TestOptimisation( node->children[0] );
	CM_R_TestOptimisation( node->children[1] );
}
*/

/*
================
idCollisionModelManagerLocal::CreateAxialBSPTree
================
*/
cm_node_t* idCollisionModelManagerLocal::CreateAxialBSPTree( cm_model_t* model, cm_node_t* node )
{
	cm_polygonRef_t* pref;
	cm_brushRef_t* bref;
	idBounds bounds;

	// get head node bounds
	bounds.Clear();
	for( pref = node->polygons; pref; pref = pref->next )
	{
		bounds += pref->p->bounds;
	}
	for( bref = node->brushes; bref; bref = bref->next )
	{
		bounds += bref->b->bounds;
	}

	// create axial BSP tree from head node
	node = R_CreateAxialBSPTree( model, node, bounds );

	return node;
}

/*
===============================================================================

Raw polygon and brush data

===============================================================================
*/

/*
================
idCollisionModelManagerLocal::SetupHash
================
*/
void idCollisionModelManagerLocal::SetupHash()
{
	if( !cm_vertexHash )
	{
		cm_vertexHash = new( TAG_COLLISION ) idHashIndex( VERTEX_HASH_SIZE, 1024 );
	}
	if( !cm_edgeHash )
	{
		cm_edgeHash = new( TAG_COLLISION ) idHashIndex( EDGE_HASH_SIZE, 1024 );
	}
	// init variables used during loading and optimization
	if( !cm_windingList )
	{
		cm_windingList = new( TAG_COLLISION ) cm_windingList_t;
	}
	if( !cm_outList )
	{
		cm_outList = new( TAG_COLLISION ) cm_windingList_t;
	}
	if( !cm_tmpList )
	{
		cm_tmpList = new( TAG_COLLISION ) cm_windingList_t;
	}
}

/*
================
idCollisionModelManagerLocal::ShutdownHash
================
*/
void idCollisionModelManagerLocal::ShutdownHash()
{
	delete cm_vertexHash;
	cm_vertexHash = NULL;
	delete cm_edgeHash;
	cm_edgeHash = NULL;
	delete cm_tmpList;
	cm_tmpList = NULL;
	delete cm_outList;
	cm_outList = NULL;
	delete cm_windingList;
	cm_windingList = NULL;
}

/*
================
idCollisionModelManagerLocal::ClearHash
================
*/
void idCollisionModelManagerLocal::ClearHash( idBounds& bounds )
{
	int i;
	float f, max;

	cm_vertexHash->Clear();
	cm_edgeHash->Clear();

	cm_modelBounds = bounds;
	max = bounds[1].x - bounds[0].x;
	f = bounds[1].y - bounds[0].y;
	if( f > max )
	{
		max = f;
	}
	cm_vertexShift = ( float ) max / VERTEX_HASH_BOXSIZE;
	for( i = 0; ( 1 << i ) < cm_vertexShift; i++ )
	{
	}
	if( i == 0 )
	{
		cm_vertexShift = 1;
	}
	else
	{
		cm_vertexShift = i;
	}
}

/*
================
idCollisionModelManagerLocal::HashVec
================
*/
ID_INLINE int idCollisionModelManagerLocal::HashVec( const idVec3& vec )
{
	/*
	int x, y;

	x = (((int)(vec[0] - cm_modelBounds[0].x + 0.5 )) >> cm_vertexShift) & (VERTEX_HASH_BOXSIZE-1);
	y = (((int)(vec[1] - cm_modelBounds[0].y + 0.5 )) >> cm_vertexShift) & (VERTEX_HASH_BOXSIZE-1);

	assert (x >= 0 && x < VERTEX_HASH_BOXSIZE && y >= 0 && y < VERTEX_HASH_BOXSIZE);

	return y * VERTEX_HASH_BOXSIZE + x;
	*/
	int x, y, z;

	x = ( ( ( int )( vec[0] - cm_modelBounds[0].x + 0.5 ) ) + 2 ) >> 2;
	y = ( ( ( int )( vec[1] - cm_modelBounds[0].y + 0.5 ) ) + 2 ) >> 2;
	z = ( ( ( int )( vec[2] - cm_modelBounds[0].z + 0.5 ) ) + 2 ) >> 2;
	return ( x + y * VERTEX_HASH_BOXSIZE + z ) & ( VERTEX_HASH_SIZE - 1 );
}

/*
================
idCollisionModelManagerLocal::GetVertex
================
*/
int idCollisionModelManagerLocal::GetVertex( cm_model_t* model, const idVec3& v, int* vertexNum )
{
	int i, hashKey, vn;
	idVec3 vert, *p;

	for( i = 0; i < 3; i++ )
	{
		if( idMath::Fabs( v[i] - idMath::Rint( v[i] ) ) < INTEGRAL_EPSILON )
		{
			vert[i] = idMath::Rint( v[i] );
		}
		else
		{
			vert[i] = v[i];
		}
	}

	hashKey = HashVec( vert );

	for( vn = cm_vertexHash->First( hashKey ); vn >= 0; vn = cm_vertexHash->Next( vn ) )
	{
		p = &model->vertices[vn].p;
		// first compare z-axis because hash is based on x-y plane
		if( idMath::Fabs( vert[2] - ( *p )[2] ) < VERTEX_EPSILON &&
				idMath::Fabs( vert[0] - ( *p )[0] ) < VERTEX_EPSILON &&
				idMath::Fabs( vert[1] - ( *p )[1] ) < VERTEX_EPSILON )
		{
			*vertexNum = vn;
			return true;
		}
	}

	if( model->numVertices >= model->maxVertices )
	{
		cm_vertex_t* oldVertices;

		// resize vertex array
		model->maxVertices = ( float ) model->maxVertices * 1.5f + 1;
		oldVertices = model->vertices;
		model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
		memcpy( model->vertices, oldVertices, model->numVertices * sizeof( cm_vertex_t ) );
		Mem_Free( oldVertices );

		cm_vertexHash->ResizeIndex( model->maxVertices );
	}
	model->vertices[model->numVertices].p = vert;
	*vertexNum = model->numVertices;
	// add vertice to hash
	cm_vertexHash->Add( hashKey, model->numVertices );
	//
	model->numVertices++;
	return false;
}

/*
================
idCollisionModelManagerLocal::GetEdge
================
*/
int idCollisionModelManagerLocal::GetEdge( cm_model_t* model, const idVec3& v1, const idVec3& v2, int* edgeNum, int v1num )
{
	int v2num, hashKey, e;
	int found, *vertexNum;

	// the first edge is a dummy
	if( model->numEdges == 0 )
	{
		model->numEdges = 1;
	}

	if( v1num != -1 )
	{
		found = 1;
	}
	else
	{
		found = GetVertex( model, v1, &v1num );
	}
	found &= GetVertex( model, v2, &v2num );
	// if both vertices are the same or snapped onto each other
	if( v1num == v2num )
	{
		*edgeNum = 0;
		return true;
	}
	hashKey = cm_edgeHash->GenerateKey( v1num, v2num );
	// if both vertices where already stored
	if( found )
	{
		for( e = cm_edgeHash->First( hashKey ); e >= 0; e = cm_edgeHash->Next( e ) )
		{
			// NOTE: only allow at most two users that use the edge in opposite direction
			if( model->edges[e].numUsers != 1 )
			{
				continue;
			}

			vertexNum = model->edges[e].vertexNum;
			if( vertexNum[0] == v2num )
			{
				if( vertexNum[1] == v1num )
				{
					// negative for a reversed edge
					*edgeNum = -e;
					break;
				}
			}
			/*
			else if ( vertexNum[0] == v1num ) {
				if ( vertexNum[1] == v2num ) {
					*edgeNum = e;
					break;
				}
			}
			*/
		}
		// if edge found in hash
		if( e >= 0 )
		{
			model->edges[e].numUsers++;
			return true;
		}
	}
	if( model->numEdges >= model->maxEdges )
	{
		cm_edge_t* oldEdges;

		// resize edge array
		model->maxEdges = ( float ) model->maxEdges * 1.5f + 1;
		oldEdges = model->edges;
		model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );
		memcpy( model->edges, oldEdges, model->numEdges * sizeof( cm_edge_t ) );
		Mem_Free( oldEdges );

		cm_edgeHash->ResizeIndex( model->maxEdges );
	}
	// setup edge
	model->edges[model->numEdges].vertexNum[0] = v1num;
	model->edges[model->numEdges].vertexNum[1] = v2num;
	model->edges[model->numEdges].internal = false;
	model->edges[model->numEdges].numUsers = 1; // used by one polygon atm
	model->edges[model->numEdges].normal.Zero();
	//
	*edgeNum = model->numEdges;
	// add edge to hash
	cm_edgeHash->Add( hashKey, model->numEdges );

	model->numEdges++;

	return false;
}

/*
================
idCollisionModelManagerLocal::CreatePolygon
================
*/
void idCollisionModelManagerLocal::CreatePolygon( cm_model_t* model, idFixedWinding* w, const idPlane& plane, const idMaterial* material, int primitiveNum )
{
	int i, j, edgeNum, v1num;
	int numPolyEdges, polyEdges[MAX_POINTS_ON_WINDING];
	idBounds bounds;
	cm_polygon_t* p;

	// turn the winding into a sequence of edges
	numPolyEdges = 0;
	v1num = -1;		// first vertex unknown
	for( i = 0, j = 1; i < w->GetNumPoints(); i++, j++ )
	{
		if( j >= w->GetNumPoints() )
		{
			j = 0;
		}
		GetEdge( model, ( *w )[i].ToVec3(), ( *w )[j].ToVec3(), &polyEdges[numPolyEdges], v1num );
		if( polyEdges[numPolyEdges] )
		{
			// last vertex of this edge is the first vertex of the next edge
			v1num = model->edges[ abs( polyEdges[numPolyEdges] ) ].vertexNum[ INT32_SIGNBITNOTSET( polyEdges[numPolyEdges] ) ];
			// this edge is valid so keep it
			numPolyEdges++;
		}
	}
	// should have at least 3 edges
	if( numPolyEdges < 3 )
	{
		return;
	}
	// the polygon is invalid if some edge is found twice
	for( i = 0; i < numPolyEdges; i++ )
	{
		for( j = i + 1; j < numPolyEdges; j++ )
		{
			if( abs( polyEdges[i] ) == abs( polyEdges[j] ) )
			{
				return;
			}
		}
	}
	// don't overflow max edges
	if( numPolyEdges > CM_MAX_POLYGON_EDGES )
	{
		common->Warning( "idCollisionModelManagerLocal::CreatePolygon: polygon has more than %d edges", numPolyEdges );
		numPolyEdges = CM_MAX_POLYGON_EDGES;
	}

	w->GetBounds( bounds );

	p = AllocPolygon( model, numPolyEdges );
	p->numEdges = numPolyEdges;
	p->contents = material->GetContentFlags();
	p->material = material;
	p->checkIndex = -1;
	p->plane = plane;
	p->bounds = bounds;
	for( i = 0; i < numPolyEdges; i++ )
	{
		edgeNum = polyEdges[i];
		p->edges[i] = edgeNum;
	}
	R_FilterPolygonIntoTree( model, model->node, NULL, p );
}

/*
================
idCollisionModelManagerLocal::PolygonFromWinding

  NOTE: for patches primitiveNum < 0 and abs(primitiveNum) is the real number
================
*/
void idCollisionModelManagerLocal::PolygonFromWinding( cm_model_t* model, idFixedWinding* w, const idPlane& plane, const idMaterial* material, int primitiveNum, bool allowAcousticThinBackSide )
{
	int contents;

	contents = material->GetContentFlags();

	// if this polygon is part of the world model
	if( numModels == 0 )
	{
		// if the polygon is fully chopped away by the proc bsp tree
		if( ChoppedAwayByProcBSP( *w, plane, contents ) )
		{
			model->numRemovedPolys++;
			return;
		}
	}

	// get one winding that is not or only partly contained in brushes
	w = WindingOutsideBrushes( w, plane, contents, primitiveNum, model->node );

	// if the polygon is fully contained within a brush
	if( !w )
	{
		model->numRemovedPolys++;
		return;
	}

	if( w->IsHuge() )
	{
		common->Warning( "idCollisionModelManagerLocal::PolygonFromWinding: model %s primitive %d is degenerate", model->GetName(), abs( primitiveNum ) );
		return;
	}

	CreatePolygon( model, w, plane, material, primitiveNum );

	if( CM_HasBackSide( material, allowAcousticThinBackSide ) )
	{
		w->ReverseSelf();
		CreatePolygon( model, w, -plane, material, primitiveNum );
	}
}
