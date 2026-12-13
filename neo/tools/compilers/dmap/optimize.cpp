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

//#pragma optimize( "", off )

#include "dmap.h"
#ifdef WIN32
	#include <windows.h>
	#include <GL/gl.h>
#endif

/*

  New vertexes will be created where edges cross.

  optimization requires an accurate t junction fixer.



*/

idBounds	optBounds;

//puncho - R1.4: MAX_OPT_VERTEXES / MAX_OPT_EDGES live in dmap.h; the counts are per-group cursors, reset by AddOriginalEdges
int			numOptVerts;
optVertex_t optVerts[MAX_OPT_VERTEXES];

static	int		numOptEdges;
static	optEdge_t	optEdges[MAX_OPT_EDGES];

//puncho start - R1.4: one optimizer group's working set; outside a group the hooks count nothing
static const uint64	optWorkingSetBase = sizeof( optVerts ) + sizeof( optEdges ) + tjunctionHashHeadBytes;
static const optimizeGroup_t*	optActiveGroup;
uint64				optWorkingSetLive;
uint64				optWorkingSetPeak;
compile_time_assert( MAX_OPT_WORKING_SET <= SIZE_MAX );	// an admitted request always fits size_t

static const char* OptGroupMaterialName( const optimizeGroup_t* opt )
{
	return opt != NULL && opt->material != NULL ? opt->material->GetName() : "<unknown>";
}

static int OptGroupArea( const optimizeGroup_t* opt )
{
	return opt != NULL ? opt->areaNum : -1;
}

/*
====================
ResetOptWorkingSet
====================
*/
void ResetOptWorkingSet()
{
	optWorkingSetLive = optWorkingSetBase;
	optWorkingSetPeak = 0;
	optActiveGroup = NULL;
}

/*
====================
ReserveOptWorkingSet
====================
*/
void ReserveOptWorkingSet( uint64 bytes )
{
	if( optActiveGroup == NULL )
	{
		return;
	}
	// a fixed base past the cap refuses every request instead of wrapping the subtraction
	if( optWorkingSetLive > MAX_OPT_WORKING_SET || bytes > MAX_OPT_WORKING_SET - optWorkingSetLive )
	{
		common->Error( "OPT_WORKING_SET: %llu live, %llu requested, cap %llu bytes; material '%s', area %d; high-water %llu",
					   ( unsigned long long )optWorkingSetLive, ( unsigned long long )bytes, ( unsigned long long )MAX_OPT_WORKING_SET,
					   OptGroupMaterialName( optActiveGroup ), OptGroupArea( optActiveGroup ), ( unsigned long long )Max( optWorkingSetPeak, optWorkingSetLive ) );
		return;
	}
	optWorkingSetLive += bytes;
	optWorkingSetPeak = Max( optWorkingSetPeak, optWorkingSetLive );
}

/*
====================
ReleaseOptWorkingSet
====================
*/
void ReleaseOptWorkingSet( uint64 bytes )
{
	if( optActiveGroup == NULL )
	{
		return;
	}
	if( bytes > optWorkingSetLive - optWorkingSetBase )
	{
		common->Error( "OPT_WORKING_SET accounting: %llu live, %llu released, fixed %llu bytes; material '%s', area %d",
					   ( unsigned long long )optWorkingSetLive, ( unsigned long long )bytes, ( unsigned long long )optWorkingSetBase,
					   OptGroupMaterialName( optActiveGroup ), OptGroupArea( optActiveGroup ) );
		return;
	}
	optWorkingSetLive -= bytes;
}

/*
====================
OptCountBytes
====================
*/
static uint64 OptCountBytes( uint64 count, uint64 width )
{
	if( width != 0 && count > UINT64_MAX / width )
	{
		common->Error( "OPT_WORKING_SET: %llu x %llu bytes overflows 64 bits; material '%s', area %d", ( unsigned long long )count, ( unsigned long long )width, OptGroupMaterialName( optActiveGroup ), OptGroupArea( optActiveGroup ) );
		return 0;
	}
	return count * width;
}
//puncho end

//puncho start - P5 F1: a coplanar group too large for one working set is optimized in pieces ( OptimizeOptList )
/*
====================
OptWorkingSetFits

ReserveOptWorkingSet's own test, for the place that may refuse a piece instead of stopping the compile
====================
*/
static bool OptWorkingSetFits( uint64 bytes )
{
	return !( optWorkingSetLive > MAX_OPT_WORKING_SET || bytes > MAX_OPT_WORKING_SET - optWorkingSetLive );
}

// a piece whose input triangles alone take more than this is cut before it is opened: a quarter of what the cap
// leaves above the fixed arrays, since the T-junction pass holds the old and the new list at once
static const uint64	optSplitInputBytes = ( optWorkingSetBase < MAX_OPT_WORKING_SET ) ? ( MAX_OPT_WORKING_SET - optWorkingSetBase ) / 4 : 0;
static int			c_optSplitGroups;	// groups optimized in pieces, per entity
static int			c_optSplitPieces;	// the pieces they were optimized in, per entity
//puncho end

static bool IsTriangleValid( const optVertex_t* v1, const optVertex_t* v2, const optVertex_t* v3 );
static bool IsTriangleDegenerate( const optVertex_t* v1, const optVertex_t* v2, const optVertex_t* v3 );

//puncho start - F6: two optimizer faults that drop whole coplanar groups ( SplitOriginalEdgesAtCrossings, OptimizeIsland )
idCVar dmap_optFix( "dmap_optFix", "1", CVAR_TOOL | CVAR_BOOL, "dmap optimizer fixes F6: an edge endpoint splits another edge only from inside it, and the final fill test also asks the outline's even-odd rule; 0 = stock" );
static const optEdge_t*	optFillOutline;		// set around the final BuildOptTriangles; NULL = stock fill test only
static int				c_optFixCrossings;	// endpoint crossings refused, per entity
static int				c_optFixFills;		// triangles filled by the outline alone, per entity
//puncho end
//puncho start - Phase 2C P5 F3: a "crossing" of two disjoint colinear edges at a NEW point ( F6 covers an endpoint only )
idCVar dmap_optFarFix( "dmap_optFarFix", "1", CVAR_TOOL | CVAR_BOOL, "dmap optimizer: a new crossing point that lies outside one of its two edges by more than dmap_optFarEps is no crossing and splits neither ( needs dmap_optFix 1 ); 0 = as before" );
idCVar dmap_optFarEps( "dmap_optFarEps", "0.1", CVAR_TOOL | CVAR_FLOAT, "how far past an edge's end a crossing point may fall and still split the edges ( float noise of a real crossing at an end )" );
idCVar dmap_optFarTrace( "dmap_optFarTrace", "0", CVAR_TOOL | CVAR_BOOL, "print every crossing dmap_optFarFix refuses" );
static int				c_optFixFar;		// far crossings refused, per entity
//puncho end

static idRandom orandom;

/*
==============
ValidateEdgeCounts
==============
*/
static void ValidateEdgeCounts( optIsland_t* island )
{
	optVertex_t*	vert;
	optEdge_t*	e;
	int			c;

	for( vert = island->verts ; vert ; vert = vert->islandLink )
	{
		c = 0;
		for( e = vert->edges ; e ; )
		{
			c++;
			if( e->v1 == vert )
			{
				e = e->v1link;
			}
			else if( e->v2 == vert )
			{
				e = e->v2link;
			}
			else
			{
				common->Error( "ValidateEdgeCounts: mislinked" );
			}
		}
		if( c != 2 && c != 0 )
		{
			// this can still happen at diamond intersections
//			common->Printf( "ValidateEdgeCounts: %i edges\n", c );
		}
	}
}


/*
====================
AllocEdge
====================
*/
static optEdge_t*	AllocEdge()
{
	optEdge_t*	e;

	if( numOptEdges == MAX_OPT_EDGES )
	{
		common->Error( "MAX_OPT_EDGES: %d allocated, attempted %d (cap %d), material '%s', area %d; high-water %d verts %d edges",
					   numOptEdges, numOptEdges + 1, MAX_OPT_EDGES, OptGroupMaterialName( optActiveGroup ), OptGroupArea( optActiveGroup ),
					   Max( dmapMaxGroupVerts, numOptVerts ), Max( dmapMaxGroupEdges, numOptEdges ) );	//puncho - R1.4
	}
	e = &optEdges[ numOptEdges ];
	numOptEdges++;
	memset( e, 0, sizeof( *e ) );

	return e;
}

/*
====================
RemoveEdgeFromVert
====================
*/
static	void RemoveEdgeFromVert( optEdge_t* e1, optVertex_t* vert )
{
	optEdge_t**	prev;
	optEdge_t*	e;

	if( !vert )
	{
		return;
	}
	prev = &vert->edges;
	while( *prev )
	{
		e = *prev;
		if( e == e1 )
		{
			if( e1->v1 == vert )
			{
				*prev = e1->v1link;
			}
			else if( e1->v2 == vert )
			{
				*prev = e1->v2link;
			}
			else
			{
				common->Error( "RemoveEdgeFromVert: vert not found" );
			}
			return;
		}

		if( e->v1 == vert )
		{
			prev = &e->v1link;
		}
		else if( e->v2 == vert )
		{
			prev = &e->v2link;
		}
		else
		{
			common->Error( "RemoveEdgeFromVert: vert not found" );
		}
	}
}

/*
====================
UnlinkEdge
====================
*/
static	void UnlinkEdge( optEdge_t* e, optIsland_t* island )
{
	optEdge_t**	prev;

	RemoveEdgeFromVert( e, e->v1 );
	RemoveEdgeFromVert( e, e->v2 );

	for( prev = &island->edges ; *prev ; prev = &( *prev )->islandLink )
	{
		if( *prev == e )
		{
			*prev = e->islandLink;
			return;
		}
	}

	common->Error( "RemoveEdgeFromIsland: couldn't free edge" );
}


/*
====================
LinkEdge
====================
*/
static	void LinkEdge( optEdge_t* e )
{
	e->v1link = e->v1->edges;
	e->v1->edges = e;

	e->v2link = e->v2->edges;
	e->v2->edges = e;
}

/*
================
FindOptVertex
================
*/
static optVertex_t* FindOptVertex( idDrawVert* v, optimizeGroup_t* opt )
{
	int		i;
	float	x, y;
	optVertex_t*	vert;

	// deal with everything strictly as 2D
	x = v->xyz * opt->axis[0];
	y = v->xyz * opt->axis[1];

	// should we match based on the t-junction fixing hash verts?
	for( i = 0 ; i < numOptVerts ; i++ )
	{
		if( optVerts[i].pv[0] == x && optVerts[i].pv[1] == y )
		{
			return &optVerts[i];
		}
	}

	if( numOptVerts >= MAX_OPT_VERTEXES )
	{
		common->Error( "MAX_OPT_VERTEXES: %d allocated, attempted %d (cap %d), material '%s', area %d; high-water %d verts %d edges",
					   numOptVerts, numOptVerts + 1, MAX_OPT_VERTEXES, OptGroupMaterialName( opt ), OptGroupArea( opt ),
					   Max( dmapMaxGroupVerts, numOptVerts ), Max( dmapMaxGroupEdges, numOptEdges ) );	//puncho - R1.4: a duplicate at capacity returned from the lookup above
		return NULL;
	}

	numOptVerts++;

	vert = &optVerts[i];
	memset( vert, 0, sizeof( *vert ) );
	vert->v = *v;
	vert->pv[0] = x;
	vert->pv[1] = y;
	vert->pv[2] = 0;

	optBounds.AddPoint( vert->pv );

	return vert;
}

/*
================
DrawAllEdges
================
*/
static	void DrawAllEdges()
{
//	int		i;

	if( !dmapGlobals.drawflag )
	{
		return;
	}

#if 0
	Draw_ClearWindow();

	qglBegin( GL_LINES );
	for( i = 0 ; i < numOptEdges ; i++ )
	{
		if( optEdges[i].v1 == NULL )
		{
			continue;
		}
		qglColor3f( 1, 0, 0 );
		qglVertex3fv( optEdges[i].v1->pv.ToFloatPtr() );
		qglColor3f( 0, 0, 0 );
		qglVertex3fv( optEdges[i].v2->pv.ToFloatPtr() );
	}
	qglEnd();
	qglFlush();
#endif
}

/*
================
DrawVerts
================
*/
static void DrawVerts( optIsland_t* island )
{
//	optVertex_t	*vert;

	if( !dmapGlobals.drawflag )
	{
		return;
	}

#if 0
	qglEnable( GL_BLEND );
	qglBlendFunc( GL_ONE, GL_ONE );
	qglColor3f( 0.3f, 0.3f, 0.3f );
	qglPointSize( 3 );
	qglBegin( GL_POINTS );
	for( vert = island->verts ; vert ; vert = vert->islandLink )
	{
		qglVertex3fv( vert->pv.ToFloatPtr() );
	}
	qglEnd();
	qglDisable( GL_BLEND );
	qglFlush();
#endif
}

/*
================
DrawEdges
================
*/
static	void DrawEdges( optIsland_t* island )
{
//	optEdge_t	*edge;

	if( !dmapGlobals.drawflag )
	{
		return;
	}

#if 0
	Draw_ClearWindow();

	qglBegin( GL_LINES );
	for( edge = island->edges ; edge ; edge = edge->islandLink )
	{
		if( edge->v1 == NULL )
		{
			continue;
		}
		qglColor3f( 1, 0, 0 );
		qglVertex3fv( edge->v1->pv.ToFloatPtr() );
		qglColor3f( 0, 0, 0 );
		qglVertex3fv( edge->v2->pv.ToFloatPtr() );
	}
	qglEnd();
	qglFlush();
#endif
}

//=================================================================

/*
=================
VertexBetween
=================
*/
static bool VertexBetween( const optVertex_t* p1, const optVertex_t* v1, const optVertex_t* v2 )
{
	idVec3	d1, d2;
	float	d;

	d1 = p1->pv - v1->pv;
	d2 = p1->pv - v2->pv;
	d = d1 * d2;
	if( d < 0 )
	{
		return true;
	}
	return false;
}


/*
====================
EdgeIntersection

Creates a new optVertex_t where the line segments cross.
This should only be called if PointsStraddleLine returned true

Will return NULL if the lines are colinear
====================
*/
static	optVertex_t* EdgeIntersection( const optVertex_t* p1, const optVertex_t* p2,
									   const optVertex_t* l1, const optVertex_t* l2, optimizeGroup_t* opt )
{
	float	f;
	idDrawVert	v;	//puncho - R1.4
	idVec3	dir1, dir2, cross1, cross2;

	dir1 = p1->pv - l1->pv;
	dir2 = p1->pv - l2->pv;
	cross1 = dir1.Cross( dir2 );

	dir1 = p2->pv - l1->pv;
	dir2 = p2->pv - l2->pv;
	cross2 = dir1.Cross( dir2 );

	if( cross1[2] - cross2[2] == 0 )
	{
		return NULL;
	}

	f = cross1[2] / ( cross1[2] - cross2[2] );

	//puncho start - R1.4: FindOptVertex copies the temporary or returns an existing vertex
	ReserveOptWorkingSet( sizeof( v ) );
	memset( &v, 0, sizeof( v ) );

	v.xyz = p1->v.xyz * ( 1.0 - f ) + p2->v.xyz * f;
	idVec3 normal = p1->v.GetNormal() * ( 1.0 - f ) + p2->v.GetNormal() * f;
	normal.Normalize();
	v.SetNormal( normal );

	idVec2 st;
	st.x = p1->v.GetTexCoordS() * ( 1.0 - f ) + p2->v.GetTexCoordS() * f;
	st.y = p1->v.GetTexCoordT() * ( 1.0 - f ) + p2->v.GetTexCoordT() * f;
	v.SetTexCoord( st );

	optVertex_t* vert = FindOptVertex( &v, opt );
	ReleaseOptWorkingSet( sizeof( v ) );
	return vert;
	//puncho end
}


/*
====================
PointsStraddleLine

Colinear is considdered crossing.
====================
*/
static	bool PointsStraddleLine( optVertex_t* p1, optVertex_t* p2, optVertex_t* l1, optVertex_t* l2 )
{
	bool	t1, t2;

	t1 = IsTriangleDegenerate( l1, l2, p1 );
	t2 = IsTriangleDegenerate( l1, l2, p2 );
	if( t1 && t2 )
	{
		// colinear case
		float	s1, s2, s3, s4;
		bool	positive, negative;

		s1 = ( p1->pv - l1->pv ) * ( l2->pv - l1->pv );
		s2 = ( p2->pv - l1->pv ) * ( l2->pv - l1->pv );
		s3 = ( p1->pv - l2->pv ) * ( l2->pv - l1->pv );
		s4 = ( p2->pv - l2->pv ) * ( l2->pv - l1->pv );

		if( s1 > 0 || s2 > 0 || s3 > 0 || s4 > 0 )
		{
			positive = true;
		}
		else
		{
			positive = false;
		}
		if( s1 < 0 || s2 < 0 || s3 < 0 || s4 < 0 )
		{
			negative = true;
		}
		else
		{
			negative = false;
		}

		if( positive && negative )
		{
			return true;
		}
		return false;
	}
	else if( p1 != l1 && p1 != l2 && p2 != l1 && p2 != l2 )
	{
		// no shared verts
		t1 = IsTriangleValid( l1, l2, p1 );
		t2 = IsTriangleValid( l1, l2, p2 );
		if( t1 && t2 )
		{
			return false;
		}

		t1 = IsTriangleValid( l1, p1, l2 );
		t2 = IsTriangleValid( l1, p2, l2 );
		if( t1 && t2 )
		{
			return false;
		}

		return true;
	}
	else
	{
		// a shared vert, not colinear, so not crossing
		return false;
	}
}


/*
====================
EdgesCross
====================
*/
static	bool EdgesCross( optVertex_t* a1, optVertex_t* a2, optVertex_t* b1, optVertex_t* b2 )
{
	// if both verts match, consider it to be crossed
	if( a1 == b1 && a2 == b2 )
	{
		return true;
	}
	if( a1 == b2 && a2 == b1 )
	{
		return true;
	}
	// if only one vert matches, it might still be colinear, which
	// would be considered crossing

	// if both lines' verts are on opposite sides of the other
	// line, it is crossed
	if( !PointsStraddleLine( a1, a2, b1, b2 ) )
	{
		return false;
	}
	if( !PointsStraddleLine( b1, b2, a1, a2 ) )
	{
		return false;
	}

	return true;
}

/*
====================
TryAddNewEdge

====================
*/
static	bool TryAddNewEdge( optVertex_t* v1, optVertex_t* v2, optIsland_t* island )
{
	optEdge_t*	e;

	// if the new edge crosses any other edges, don't add it
	for( e = island->edges ; e ; e = e->islandLink )
	{
		if( EdgesCross( e->v1, e->v2, v1, v2 ) )
		{
			return false;
		}
	}

	if( dmapGlobals.drawflag )
	{
#if 0
		qglBegin( GL_LINES );
		qglColor3f( 0, ( 128 + orandom.RandomInt( 127 ) ) / 255.0, 0 );
		qglVertex3fv( v1->pv.ToFloatPtr() );
		qglVertex3fv( v2->pv.ToFloatPtr() );
		qglEnd();
		qglFlush();
#endif
	}
	// add it
	e = AllocEdge();

	e->islandLink = island->edges;
	island->edges = e;
	e->v1 = v1;
	e->v2 = v2;

	e->created = true;

	// link the edge to its verts
	LinkEdge( e );

	return true;
}

typedef struct
{
	optVertex_t*	v1, *v2;
	float		length;
} edgeLength_t;


static	int LengthSort( const void* a, const void* b )
{
	const edgeLength_t*	ea, *eb;

	ea = ( const edgeLength_t* )a;
	eb = ( const edgeLength_t* )b;
	if( ea->length < eb->length )
	{
		return -1;
	}
	if( ea->length > eb->length )
	{
		return 1;
	}
	return 0;
}

/*
==================
AddInteriorEdges

Add all possible edges between the verts

//puncho - P5 F1: with refusable, returns false and changes nothing where the pair table does not fit the working set
==================
*/
static	bool AddInteriorEdges( optIsland_t* island, bool refusable = false )
{
	int		c_addedEdges;
	optVertex_t*	vert, *vert2;
	int		c_verts;
	edgeLength_t*	lengths;
	//puncho start - R1.4: pair counts can exceed signed int
	uint64			numLengths;
	uint64			i;
	//puncho end

	DrawVerts( island );

	// count the verts
	c_verts = 0;
	for( vert = island->verts ; vert ; vert = vert->islandLink )
	{
		if( !vert->edges )
		{
			continue;
		}
		c_verts++;
	}

	// allocate space for all the lengths
	//puncho start - R1.4: halve the even factor before multiplying
	uint64 n = c_verts;
	uint64 numPairs = ( n & 1 ) ? n * ( ( n - 1 ) / 2 ) : ( n / 2 ) * ( n - 1 );
	uint64 pairBytes = OptCountBytes( numPairs, sizeof( *lengths ) );
	//puncho start - P5 F1
	if( refusable && !OptWorkingSetFits( pairBytes ) )
	{
		return false;
	}
	//puncho end
	ReserveOptWorkingSet( pairBytes );
	lengths = ( edgeLength_t* )Mem_Alloc( ( size_t )pairBytes, TAG_TOOLS );
	//puncho end
	numLengths = 0;
	for( vert = island->verts ; vert ; vert = vert->islandLink )
	{
		if( !vert->edges )
		{
			continue;
		}
		for( vert2 = vert->islandLink ; vert2 ; vert2 = vert2->islandLink )
		{
			idVec3		dir;

			if( !vert2->edges )
			{
				continue;
			}
			lengths[numLengths].v1 = vert;
			lengths[numLengths].v2 = vert2;
			dir = ( vert->pv - vert2->pv ) ;
			lengths[numLengths].length = dir.Length();
			numLengths++;
		}
	}


	// sort by length, shortest first
	//puncho start - R1.4: a zero-sized allocation may be NULL
	if( numLengths != 0 )
	{
		qsort( lengths, ( size_t )numLengths, sizeof( lengths[0] ), LengthSort );
	}
	//puncho end

	// try to create them in that order
	c_addedEdges = 0;
	for( i = 0 ; i < numLengths ; i++ )
	{
		if( TryAddNewEdge( lengths[i].v1, lengths[i].v2, island ) )
		{
			c_addedEdges++;
		}
	}

	common->VerbosePrintf( "%6llu tested segments\n", ( unsigned long long )numLengths );	//puncho - R1.4
	common->VerbosePrintf( "%6i added interior edges\n", c_addedEdges );

	Mem_Free( lengths );
	ReleaseOptWorkingSet( pairBytes );	//puncho - R1.4
	return true;	//puncho - P5 F1
}



//==================================================================

/*
====================
RemoveIfColinear

====================
*/
#define	COLINEAR_EPSILON	0.1
//puncho start - Phase 2C P2.2 (inv B): the outline vertex the optimizer drops as colinear must lie closer to the
// new edge than the T-junction pass's colinear test ( 1.8 / 32, tritjunction.cpp ), or the neighbouring surface keeps
// the vertex, the T-junction pass cannot put it back into this edge, and the sliver between becomes a crack (cl_vi_0
// prism 104: an apex 0.093 off a 130-unit edge, a 6 units^2 sliver, 9 see-through rays). 0.05 is just below the
// T-junction pass's 0.05625: on vertex-edited organic maps it keeps 3.5-4 % more triangles than stock, 1/32 kept 8.5-10 %
idCVar dmap_optColinearFix( "dmap_optColinearFix", "1", CVAR_TOOL | CVAR_BOOL, "1 = the optimizer removes an outline vertex as colinear only within dmap_optColinearEps of the new edge, which the T-junction pass can split back; 0 = stock 0.1" );
idCVar dmap_optColinearEps( "dmap_optColinearEps", "0.05", CVAR_TOOL | CVAR_FLOAT, "the optimizer's colinear tolerance with dmap_optColinearFix 1 (keep it below the T-junction pass's 1.8 / 32 = 0.05625)" );
//puncho end
static	void RemoveIfColinear( optVertex_t* ov, optIsland_t* island )
{
	optEdge_t*	e, *e1, *e2;
	optVertex_t* v1 = NULL, *v2 = NULL, *v3 = NULL;
	idVec3		dir1, dir2;
	float		len, dist;
	idVec3		point;
	idVec3		offset;
	float		off;

	v2 = ov;

	// we must find exactly two edges before testing for colinear
	e1 = NULL;
	e2 = NULL;
	for( e = ov->edges ; e ; )
	{
		if( !e1 )
		{
			e1 = e;
		}
		else if( !e2 )
		{
			e2 = e;
		}
		else
		{
			return;		// can't remove a vertex with three edges
		}
		if( e->v1 == v2 )
		{
			e = e->v1link;
		}
		else if( e->v2 == v2 )
		{
			e = e->v2link;
		}
		else
		{
			common->Error( "RemoveIfColinear: mislinked edge" );
		}
	}

	// can't remove if no edges
	if( !e1 )
	{
		return;
	}

	if( !e2 )
	{
		// this may still happen legally when a tiny triangle is
		// the only thing in a group
		common->VerbosePrintf( "WARNING: vertex with only one edge\n" );
		return;
	}

	if( e1->v1 == v2 )
	{
		v1 = e1->v2;
	}
	else if( e1->v2 == v2 )
	{
		v1 = e1->v1;
	}
	else
	{
		common->Error( "RemoveIfColinear: mislinked edge" );
	}
	if( e2->v1 == v2 )
	{
		v3 = e2->v2;
	}
	else if( e2->v2 == v2 )
	{
		v3 = e2->v1;
	}
	else
	{
		common->Error( "RemoveIfColinear: mislinked edge" );
	}

	if( v1 == v3 )
	{
		common->Error( "RemoveIfColinear: mislinked edge" );
	}

	// they must point in opposite directions
	dist = ( v3->pv - v2->pv ) * ( v1->pv - v2->pv );
	if( dist >= 0 )
	{
		return;
	}

	// see if they are colinear
	dir1 = v3->v.xyz - v1->v.xyz;
	len = dir1.Normalize();
	dir2 = v2->v.xyz - v1->v.xyz;
	dist = dir2 * dir1;
	VectorMA( v1->v.xyz, dist, dir1, point );
	offset = point - v2->v.xyz;
	off = offset.Length();

	if( off > ( dmap_optColinearFix.GetBool() ? dmap_optColinearEps.GetFloat() : COLINEAR_EPSILON ) )	//puncho - Phase 2C P2.2 (inv B)
	{
		return;
	}

	if( dmapGlobals.drawflag )
	{
#if 0
		qglBegin( GL_LINES );
		qglColor3f( 1, 1, 0 );
		qglVertex3fv( v1->pv.ToFloatPtr() );
		qglVertex3fv( v2->pv.ToFloatPtr() );
		qglEnd();
		qglFlush();
		qglBegin( GL_LINES );
		qglColor3f( 0, 1, 1 );
		qglVertex3fv( v2->pv.ToFloatPtr() );
		qglVertex3fv( v3->pv.ToFloatPtr() );
		qglEnd();
		qglFlush();
#endif
	}

	// replace the two edges with a single edge
	UnlinkEdge( e1, island );
	UnlinkEdge( e2, island );

	// v2 should have no edges now
	if( v2->edges )
	{
		common->Error( "RemoveIfColinear: didn't remove properly" );
	}


	// if there is an existing edge that already
	// has these exact verts, we have just collapsed a
	// sliver triangle out of existance, and all the edges
	// can be removed
	for( e = island->edges ; e ; e = e->islandLink )
	{
		if( ( e->v1 == v1 && e->v2 == v3 )
				|| ( e->v1 == v3 && e->v2 == v1 ) )
		{
			UnlinkEdge( e, island );
			RemoveIfColinear( v1, island );
			RemoveIfColinear( v3, island );
			return;
		}
	}

	// if we can't add the combined edge, link
	// the originals back in
	if( !TryAddNewEdge( v1, v3, island ) )
	{
		e1->islandLink = island->edges;
		island->edges = e1;
		LinkEdge( e1 );

		e2->islandLink = island->edges;
		island->edges = e2;
		LinkEdge( e2 );
		return;
	}

	// recursively try to combine both verts now,
	// because things may have changed since the last combine test
	RemoveIfColinear( v1, island );
	RemoveIfColinear( v3, island );
}

/*
====================
CombineColinearEdges
====================
*/
static	void CombineColinearEdges( optIsland_t* island )
{
	int			c_edges;
	optVertex_t*	ov;
	optEdge_t*	e;

	c_edges = 0;
	for( e = island->edges ; e ; e = e->islandLink )
	{
		c_edges++;
	}
	common->VerbosePrintf( "%6i original exterior edges\n", c_edges );

	for( ov = island->verts ; ov ; ov = ov->islandLink )
	{
		RemoveIfColinear( ov, island );
	}

	c_edges = 0;
	for( e = island->edges ; e ; e = e->islandLink )
	{
		c_edges++;
	}
	common->VerbosePrintf( "%6i optimized exterior edges\n", c_edges );
}


//==================================================================

/*
===================
FreeOptTriangles

===================
*/
static void FreeOptTriangles( optIsland_t* island )
{
	optTri_t*	opt, *next;

	for( opt = island->tris ; opt ; opt = next )
	{
		next = opt->next;
		Mem_Free( opt );
		ReleaseOptWorkingSet( sizeof( *opt ) );	//puncho - R1.4
	}

	island->tris = NULL;
}


/*
=================
IsTriangleValid

empty area will be considered invalid.
Due to some truly aweful epsilon issues, a triangle can switch between
valid and invalid depending on which order you look at the verts, so
consider it invalid if any one of the possibilities is invalid.
=================
*/
static bool IsTriangleValid( const optVertex_t* v1, const optVertex_t* v2, const optVertex_t* v3 )
{
	idVec3	d1, d2, normal;

	d1 = v2->pv - v1->pv;
	d2 = v3->pv - v1->pv;
	normal = d1.Cross( d2 );
	if( normal[2] <= 0 )
	{
		return false;
	}

	d1 = v3->pv - v2->pv;
	d2 = v1->pv - v2->pv;
	normal = d1.Cross( d2 );
	if( normal[2] <= 0 )
	{
		return false;
	}

	d1 = v1->pv - v3->pv;
	d2 = v2->pv - v3->pv;
	normal = d1.Cross( d2 );
	if( normal[2] <= 0 )
	{
		return false;
	}

	return true;
}


/*
=================
IsTriangleDegenerate

Returns false if it is either front or back facing
=================
*/
static bool IsTriangleDegenerate( const optVertex_t* v1, const optVertex_t* v2, const optVertex_t* v3 )
{
#if 1
	idVec3	d1, d2, normal;

	d1 = v2->pv - v1->pv;
	d2 = v3->pv - v1->pv;
	normal = d1.Cross( d2 );
	if( normal[2] == 0 )
	{
		return true;
	}
	return false;
#else
	return ( bool )!IsTriangleValid( v1, v2, v3 );
#endif
}


/*
==================
PointInTri

Tests if a 2D point is inside an original triangle
==================
*/
static bool PointInTri( const idVec3& p, const mapTri_t* tri, optIsland_t* island )
{
	idVec3	d1, d2, normal;

	// the normal[2] == 0 case is not uncommon when a square is triangulated in
	// the opposite manner to the original

	d1 = tri->optVert[0]->pv - p;
	d2 = tri->optVert[1]->pv - p;
	normal = d1.Cross( d2 );
	if( normal[2] < 0 )
	{
		return false;
	}

	d1 = tri->optVert[1]->pv - p;
	d2 = tri->optVert[2]->pv - p;
	normal = d1.Cross( d2 );
	if( normal[2] < 0 )
	{
		return false;
	}

	d1 = tri->optVert[2]->pv - p;
	d2 = tri->optVert[0]->pv - p;
	normal = d1.Cross( d2 );
	if( normal[2] < 0 )
	{
		return false;
	}

	return true;
}


/*
====================
LinkTriToEdge

====================
*/
static void LinkTriToEdge( optTri_t* optTri, optEdge_t* edge )
{
	if( ( edge->v1 == optTri->v[0] && edge->v2 == optTri->v[1] )
			|| ( edge->v1 == optTri->v[1] && edge->v2 == optTri->v[2] )
			|| ( edge->v1 == optTri->v[2] && edge->v2 == optTri->v[0] ) )
	{
		if( edge->backTri )
		{
			common->VerbosePrintf( "Warning: LinkTriToEdge: already in use\n" );
			return;
		}
		edge->backTri = optTri;
		return;
	}
	if( ( edge->v1 == optTri->v[1] && edge->v2 == optTri->v[0] )
			|| ( edge->v1 == optTri->v[2] && edge->v2 == optTri->v[1] )
			|| ( edge->v1 == optTri->v[0] && edge->v2 == optTri->v[2] ) )
	{
		if( edge->frontTri )
		{
			common->VerbosePrintf( "Warning: LinkTriToEdge: already in use\n" );
			return;
		}
		edge->frontTri = optTri;
		return;
	}
	common->Error( "LinkTriToEdge: edge not found on tri" );
}

//puncho start - F6
/*
==================
PointInsideOutline

Even-odd rule against the outline edges ( a half-open crossing count along +x )
==================
*/
static bool PointInsideOutline( const idVec3& p, const optEdge_t* outline )
{
	bool inside = false;
	for( const optEdge_t* e = outline ; e ; e = e->islandLink )
	{
		const idVec3& a = e->v1->pv;
		const idVec3& b = e->v2->pv;
		if( ( a[1] > p[1] ) != ( b[1] > p[1] ) )
		{
			float x = a[0] + ( p[1] - a[1] ) * ( b[0] - a[0] ) / ( b[1] - a[1] );
			if( x > p[0] )
			{
				inside = !inside;
			}
		}
	}
	return inside;
}

/*
==================
ClosedOutline

The island's edges after CullUnusedVerts, if every vertex has an even number of them ( closed loops ), else NULL
==================
*/
static const optEdge_t* ClosedOutline( optIsland_t* island )
{
	for( optVertex_t* ov = island->verts ; ov ; ov = ov->islandLink )
	{
		int degree = 0;
		for( optEdge_t* e = ov->edges ; e ; e = ( e->v1 == ov ) ? e->v1link : e->v2link )
		{
			degree++;
		}
		if( degree & 1 )
		{
			return NULL;
		}
	}
	return island->edges;
}
//puncho end

/*
===============
CreateOptTri
===============
*/
static void CreateOptTri( optVertex_t* first, optEdge_t* e1, optEdge_t* e2, optIsland_t* island )
{
	optEdge_t*		opposite = NULL;
	optVertex_t*		second = NULL, *third = NULL;
	optTri_t*		optTri = NULL;
	mapTri_t*		tri = NULL;

	if( e1->v1 == first )
	{
		second = e1->v2;
	}
	else if( e1->v2 == first )
	{
		second = e1->v1;
	}
	else
	{
		common->Error( "CreateOptTri: mislinked edge" );
	}

	if( e2->v1 == first )
	{
		third = e2->v2;
	}
	else if( e2->v2 == first )
	{
		third = e2->v1;
	}
	else
	{
		common->Error( "CreateOptTri: mislinked edge" );
	}

	if( !IsTriangleValid( first, second, third ) )
	{
		common->Error( "CreateOptTri: invalid" );
	}

//DrawEdges( island );

	// identify the third edge
	if( dmapGlobals.drawflag )
	{
#if 0
		qglColor3f( 1, 1, 0 );
		qglBegin( GL_LINES );
		qglVertex3fv( e1->v1->pv.ToFloatPtr() );
		qglVertex3fv( e1->v2->pv.ToFloatPtr() );
		qglEnd();
		qglFlush();
		qglColor3f( 0, 1, 1 );
		qglBegin( GL_LINES );
		qglVertex3fv( e2->v1->pv.ToFloatPtr() );
		qglVertex3fv( e2->v2->pv.ToFloatPtr() );
		qglEnd();
		qglFlush();
#endif
	}

	for( opposite = second->edges ; opposite ; )
	{
		if( opposite != e1 && ( opposite->v1 == third || opposite->v2 == third ) )
		{
			break;
		}
		if( opposite->v1 == second )
		{
			opposite = opposite->v1link;
		}
		else if( opposite->v2 == second )
		{
			opposite = opposite->v2link;
		}
		else
		{
			common->Error( "BuildOptTriangles: mislinked edge" );
		}
	}

	if( !opposite )
	{
		common->VerbosePrintf( "Warning: BuildOptTriangles: couldn't locate opposite\n" );
		return;
	}

	if( dmapGlobals.drawflag )
	{
#if 0
		qglColor3f( 1, 0, 1 );
		qglBegin( GL_LINES );
		qglVertex3fv( opposite->v1->pv.ToFloatPtr() );
		qglVertex3fv( opposite->v2->pv.ToFloatPtr() );
		qglEnd();
		qglFlush();
#endif
	}

	// create new triangle
	ReserveOptWorkingSet( sizeof( *optTri ) );	//puncho - R1.4
	optTri = ( optTri_t* )Mem_Alloc( sizeof( *optTri ), TAG_TOOLS );
	optTri->v[0] = first;
	optTri->v[1] = second;
	optTri->v[2] = third;
	optTri->midpoint = ( optTri->v[0]->pv + optTri->v[1]->pv + optTri->v[2]->pv ) * ( 1.0f / 3.0f );
	optTri->next = island->tris;
	island->tris = optTri;

	if( dmapGlobals.drawflag )
	{
#if 0
		qglColor3f( 1, 1, 1 );
		qglPointSize( 4 );
		qglBegin( GL_POINTS );
		qglVertex3fv( optTri->midpoint.ToFloatPtr() );
		qglEnd();
		qglFlush();
#endif
	}

	// find the midpoint, and scan through all the original triangles to
	// see if it is inside any of them
	for( tri = island->group->triList ; tri ; tri = tri->next )
	{
		if( PointInTri( optTri->midpoint, tri, island ) )
		{
			break;
		}
	}
	if( tri )
	{
		optTri->filled = true;
	}
	//puncho start - F6: see OptimizeIsland
	else if( optFillOutline != NULL && PointInsideOutline( optTri->midpoint, optFillOutline ) )
	{
		optTri->filled = true;
		c_optFixFills++;
	}
	//puncho end
	else
	{
		optTri->filled = false;
	}
	if( dmapGlobals.drawflag )
	{
#if 0
		if( optTri->filled )
		{
			qglColor3f( ( 128 + orandom.RandomInt( 127 ) ) / 255.0, 0, 0 );
		}
		else
		{
			qglColor3f( 0, ( 128 + orandom.RandomInt( 127 ) ) / 255.0, 0 );
		}
		qglBegin( GL_TRIANGLES );
		qglVertex3fv( optTri->v[0]->pv.ToFloatPtr() );
		qglVertex3fv( optTri->v[1]->pv.ToFloatPtr() );
		qglVertex3fv( optTri->v[2]->pv.ToFloatPtr() );
		qglEnd();
		qglColor3f( 1, 1, 1 );
		qglBegin( GL_LINE_LOOP );
		qglVertex3fv( optTri->v[0]->pv.ToFloatPtr() );
		qglVertex3fv( optTri->v[1]->pv.ToFloatPtr() );
		qglVertex3fv( optTri->v[2]->pv.ToFloatPtr() );
		qglEnd();
		qglFlush();
#endif
	}

	// link the triangle to it's edges
	LinkTriToEdge( optTri, e1 );
	LinkTriToEdge( optTri, e2 );
	LinkTriToEdge( optTri, opposite );
}

/*
====================
BuildOptTriangles

Generate a new list of triangles from the optEdeges
====================
*/
static void BuildOptTriangles( optIsland_t* island )
{
	optVertex_t*		ov = NULL, *second = NULL, *third = NULL, *middle = NULL;
	optEdge_t*		e1 = NULL, *e1Next = NULL, *e2 = NULL, *e2Next = NULL, *check = NULL, *checkNext = NULL;

	// free them
	FreeOptTriangles( island );

	// clear the vertex emitted flags
	for( ov = island->verts ; ov ; ov = ov->islandLink )
	{
		ov->emited = false;
	}

	// clear the edge triangle links
	for( check = island->edges ; check ; check = check->islandLink )
	{
		check->frontTri = check->backTri = NULL;
	}

	// check all possible triangle made up out of the
	// edges coming off the vertex
	for( ov = island->verts ; ov ; ov = ov->islandLink )
	{
		if( !ov->edges )
		{
			continue;
		}

#if 0
		if( dmapGlobals.drawflag && ov == ( optVertex_t* )0x1845a60 )
		{
			for( e1 = ov->edges ; e1 ; e1 = e1Next )
			{
				qglBegin( GL_LINES );
				qglColor3f( 0, 1, 0 );
				qglVertex3fv( e1->v1->pv.ToFloatPtr() );
				qglVertex3fv( e1->v2->pv.ToFloatPtr() );
				qglEnd();
				qglFlush();
				if( e1->v1 == ov )
				{
					e1Next = e1->v1link;
				}
				else if( e1->v2 == ov )
				{
					e1Next = e1->v2link;
				}
			}
		}
#endif
		for( e1 = ov->edges ; e1 ; e1 = e1Next )
		{
			if( e1->v1 == ov )
			{
				second = e1->v2;
				e1Next = e1->v1link;
			}
			else if( e1->v2 == ov )
			{
				second = e1->v1;
				e1Next = e1->v2link;
			}
			else
			{
				common->Error( "BuildOptTriangles: mislinked edge" );
			}

			// if the vertex has already been used, it can't be used again
			if( second->emited )
			{
				continue;
			}

			for( e2 = ov->edges ; e2 ; e2 = e2Next )
			{
				if( e2->v1 == ov )
				{
					third = e2->v2;
					e2Next = e2->v1link;
				}
				else if( e2->v2 == ov )
				{
					third = e2->v1;
					e2Next = e2->v2link;
				}
				else
				{
					common->Error( "BuildOptTriangles: mislinked edge" );
				}
				if( e2 == e1 )
				{
					continue;
				}

				// if the vertex has already been used, it can't be used again
				if( third->emited )
				{
					continue;
				}

				// if the triangle is backwards or degenerate, don't use it
				if( !IsTriangleValid( ov, second, third ) )
				{
					continue;
				}

				// see if any other edge bisects these two, which means
				// this triangle shouldn't be used
				for( check = ov->edges ; check ; check = checkNext )
				{
					if( check->v1 == ov )
					{
						middle = check->v2;
						checkNext = check->v1link;
					}
					else if( check->v2 == ov )
					{
						middle = check->v1;
						checkNext = check->v2link;
					}
					else
					{
						common->Error( "BuildOptTriangles: mislinked edge" );
					}

					if( check == e1 || check == e2 )
					{
						continue;
					}

					if( IsTriangleValid( ov, second, middle )
							&& IsTriangleValid( ov, middle, third ) )
					{
						break;	// should use the subdivided ones
					}
				}

				if( check )
				{
					continue;	// don't use it
				}

				// the triangle is valid
				CreateOptTri( ov, e1, e2, island );
			}
		}

		// later vertexes will not emit triangles that use an
		// edge that this vert has already used
		ov->emited = true;
	}
}



/*
====================
RegenerateTriangles

Add new triangles to the group's regeneratedTris
====================
*/
static	void	RegenerateTriangles( optIsland_t* island )
{
	optTri_t*		optTri;
	mapTri_t*		tri;
	int				c_out;

	c_out = 0;

	for( optTri = island->tris ; optTri ; optTri = optTri->next )
	{
		if( !optTri->filled )
		{
			continue;
		}

		// create a new mapTri_t
		tri = AllocTri();

		tri->material = island->group->material;
		tri->mergeGroup = island->group->mergeGroup;
		tri->emissivePanel = island->group->emissivePanel;
		tri->decalProj = island->group->decalProj;
		tri->decalFallback = island->group->decalFallback;
		tri->stBase = island->group->stBase;	//puncho - camera-relative dmap st: the optVertex st below are relative to it

		tri->v[0] = optTri->v[0]->v;
		tri->v[1] = optTri->v[1]->v;
		tri->v[2] = optTri->v[2]->v;

		idPlane plane;
		PlaneForTri( tri, plane );
		if( plane.Normal() * dmapGlobals.mapPlanes[ island->group->planeNum ].Normal() <= 0 )
		{
			// this can happen reasonably when a triangle is nearly degenerate in
			// optimization planar space, and winds up being degenerate in 3D space
			common->VerbosePrintf( "WARNING: backwards triangle generated!\n" );
			// discard it
			FreeTri( tri );
			continue;
		}

		c_out++;
		tri->next = island->group->regeneratedTris;
		island->group->regeneratedTris = tri;
	}

	FreeOptTriangles( island );

	common->VerbosePrintf( "%6i tris out\n", c_out );
}

//===========================================================================

/*
====================
RemoveInteriorEdges

Edges that have triangles of the same type (filled / empty)
on both sides will be removed
====================
*/
static	void RemoveInteriorEdges( optIsland_t* island )
{
	int		c_interiorEdges;
	int		c_exteriorEdges;
	optEdge_t*	e, *next;
	bool	front, back;

	c_exteriorEdges = 0;
	c_interiorEdges = 0;
	for( e = island->edges ; e ; e = next )
	{
		// we might remove the edge, so get the next link now
		next = e->islandLink;

		if( !e->frontTri )
		{
			front = false;
		}
		else
		{
			front = e->frontTri->filled;
		}
		if( !e->backTri )
		{
			back = false;
		}
		else
		{
			back = e->backTri->filled;
		}

		if( front == back )
		{
			// free the edge
			UnlinkEdge( e, island );
			c_interiorEdges++;
			continue;
		}

		c_exteriorEdges++;
	}

	common->VerbosePrintf( "%6i original interior edges\n", c_interiorEdges );
	common->VerbosePrintf( "%6i original exterior edges\n", c_exteriorEdges );
}

//==================================================================================

typedef struct
{
	optVertex_t*	v1, *v2;
} originalEdges_t;

/*
=================
AddEdgeIfNotAlready
=================
*/
void AddEdgeIfNotAlready( optVertex_t* v1, optVertex_t* v2 )
{
	optEdge_t*	e;

	// make sure that there isn't an identical edge already added
	for( e = v1->edges ; e ; )
	{
		if( ( e->v1 == v1 && e->v2 == v2 ) || ( e->v1 == v2 && e->v2 == v1 ) )
		{
			return;		// already added
		}
		if( e->v1 == v1 )
		{
			e = e->v1link;
		}
		else if( e->v2 == v1 )
		{
			e = e->v2link;
		}
		else
		{
			common->Error( "SplitEdgeByList: bad edge link" );
		}
	}

	// this edge is a keeper
	e = AllocEdge();
	e->v1 = v1;
	e->v2 = v2;

	e->islandLink = NULL;

	// link the edge to its verts
	LinkEdge( e );
}



/*
=================
DrawOriginalEdges
=================
*/
static void DrawOriginalEdges( int numOriginalEdges, originalEdges_t* originalEdges )
{
//	int		i;

	if( !dmapGlobals.drawflag )
	{
		return;
	}

#if 0
	Draw_ClearWindow();

	qglBegin( GL_LINES );
	for( i = 0 ; i < numOriginalEdges ; i++ )
	{
		qglColor3f( 1, 0, 0 );
		qglVertex3fv( originalEdges[i].v1->pv.ToFloatPtr() );
		qglColor3f( 0, 0, 0 );
		qglVertex3fv( originalEdges[i].v2->pv.ToFloatPtr() );
	}
	qglEnd();
	qglFlush();
#endif
}


typedef struct edgeCrossing_s
{
	struct edgeCrossing_s*	next;
	optVertex_t*		ov;
} edgeCrossing_t;

static	originalEdges_t*	originalEdges;
static	uint64				originalEdgesBytes;	//puncho - R1.4
static	int				numOriginalEdges;

/*
=================
AddOriginalTriangle
=================
*/
static void AddOriginalTriangle( optVertex_t* v[3] )
{
	optVertex_t*		v1, *v2;

	// if this triangle is backwards (possible with epsilon issues)
	// ignore it completely
	if( !IsTriangleValid( v[0], v[1], v[2] ) )
	{
		common->VerbosePrintf( "WARNING: backwards triangle in input!\n" );
		return;
	}

	for( int i = 0 ; i < 3 ; i++ )
	{
		v1 = v[i];
		v2 = v[( i + 1 ) % 3];

		if( v1 == v2 )
		{
			// this probably shouldn't happen, because the
			// tri would be degenerate
			continue;
		}
		int j;
		// see if there is an existing one
		for( j = 0 ; j < numOriginalEdges ; j++ )
		{
			if( originalEdges[j].v1 == v1 && originalEdges[j].v2 == v2 )
			{
				break;
			}
			if( originalEdges[j].v2 == v1 && originalEdges[j].v1 == v2 )
			{
				break;
			}
		}

		if( j == numOriginalEdges )
		{
			// add it
			originalEdges[j].v1 = v1;
			originalEdges[j].v2 = v2;
			numOriginalEdges++;
		}
	}
}

/*
=================
AddOriginalEdges
=================
*/
static	void AddOriginalEdges( optimizeGroup_t* opt )
{
	mapTri_t*		tri;
	optVertex_t*		v[3];
	int				numTris;

	common->VerbosePrintf( "----\n" );
	common->VerbosePrintf( "%6i original tris\n", CountTriList( opt->triList ) );

	optBounds.Clear();

	// allocate space for max possible edges
	numTris = CountTriList( opt->triList );
	//puncho start - R1.4: widen before multiplying the edge count
	originalEdgesBytes = OptCountBytes( ( uint64 )numTris * 3, sizeof( *originalEdges ) );
	ReserveOptWorkingSet( originalEdgesBytes );
	originalEdges = ( originalEdges_t* )Mem_Alloc( ( size_t )originalEdgesBytes, TAG_TOOLS );
	//puncho end
	numOriginalEdges = 0;

	// add all unique triangle edges
	numOptVerts = 0;
	numOptEdges = 0;
	for( tri = opt->triList ; tri ; tri = tri->next )
	{
		v[0] = tri->optVert[0] = FindOptVertex( &tri->v[0], opt );
		v[1] = tri->optVert[1] = FindOptVertex( &tri->v[1], opt );
		v[2] = tri->optVert[2] = FindOptVertex( &tri->v[2], opt );

		AddOriginalTriangle( v );
	}
}

/*
=====================
SplitOriginalEdgesAtCrossings
=====================
*/
void SplitOriginalEdgesAtCrossings( optimizeGroup_t* opt )
{
	int				i, j, k, l;
	int				numOriginalVerts;
	edgeCrossing_t**	crossings;

	numOriginalVerts = numOptVerts;
	// now split any crossing edges and create optEdges
	// linked to the vertexes

	// debug drawing bounds
	dmapGlobals.drawBounds = optBounds;

	dmapGlobals.drawBounds[0][0] -= 2;
	dmapGlobals.drawBounds[0][1] -= 2;
	dmapGlobals.drawBounds[1][0] += 2;
	dmapGlobals.drawBounds[1][1] += 2;

	// generate crossing points between all the original edges
	//puncho start - R1.4: reject oversized requests before narrowing to size_t
	uint64 crossingBytes = OptCountBytes( numOriginalEdges, sizeof( *crossings ) );
	ReserveOptWorkingSet( crossingBytes );
	crossings = ( edgeCrossing_t** )Mem_ClearedAlloc( ( size_t )crossingBytes, TAG_TOOLS );
	//puncho end

	for( i = 0 ; i < numOriginalEdges ; i++ )
	{
		if( dmapGlobals.drawflag )
		{
#if 0
			DrawOriginalEdges( numOriginalEdges, originalEdges );
			qglBegin( GL_LINES );
			qglColor3f( 0, 1, 0 );
			qglVertex3fv( originalEdges[i].v1->pv.ToFloatPtr() );
			qglColor3f( 0, 0, 1 );
			qglVertex3fv( originalEdges[i].v2->pv.ToFloatPtr() );
			qglEnd();
			qglFlush();
#endif
		}
		for( j = i + 1 ; j < numOriginalEdges ; j++ )
		{
			optVertex_t*	v1, *v2, *v3, *v4;
			optVertex_t*	newVert;
			edgeCrossing_t*	cross;

			v1 = originalEdges[i].v1;
			v2 = originalEdges[i].v2;
			v3 = originalEdges[j].v1;
			v4 = originalEdges[j].v2;

			if( !EdgesCross( v1, v2, v3, v4 ) )
			{
				continue;
			}

			// this is the only point in optimization where
			// completely new points are created, and it only
			// happens if there is overlapping coplanar
			// geometry in the source triangles
			newVert = EdgeIntersection( v1, v2, v3, v4, opt );

			if( !newVert )
			{
//common->Printf( "lines %i (%i to %i) and %i (%i to %i) are colinear\n", i, v1 - optVerts, v2 - optVerts,
//		   j, v3 - optVerts, v4 - optVerts );	// !@#
				// colinear, so add both verts of each edge to opposite
				if( VertexBetween( v3, v1, v2 ) )
				{
					ReserveOptWorkingSet( sizeof( *cross ) );	//puncho - R1.4
					cross = ( edgeCrossing_t* )Mem_ClearedAlloc( sizeof( *cross ), TAG_TOOLS );
					cross->ov = v3;
					cross->next = crossings[i];
					crossings[i] = cross;
				}

				if( VertexBetween( v4, v1, v2 ) )
				{
					ReserveOptWorkingSet( sizeof( *cross ) );	//puncho - R1.4
					cross = ( edgeCrossing_t* )Mem_ClearedAlloc( sizeof( *cross ), TAG_TOOLS );
					cross->ov = v4;
					cross->next = crossings[i];
					crossings[i] = cross;
				}

				if( VertexBetween( v1, v3, v4 ) )
				{
					ReserveOptWorkingSet( sizeof( *cross ) );	//puncho - R1.4
					cross = ( edgeCrossing_t* )Mem_ClearedAlloc( sizeof( *cross ), TAG_TOOLS );
					cross->ov = v1;
					cross->next = crossings[j];
					crossings[j] = cross;
				}

				if( VertexBetween( v2, v3, v4 ) )
				{
					ReserveOptWorkingSet( sizeof( *cross ) );	//puncho - R1.4
					cross = ( edgeCrossing_t* )Mem_ClearedAlloc( sizeof( *cross ), TAG_TOOLS );
					cross->ov = v2;
					cross->next = crossings[j];
					crossings[j] = cross;
				}

				continue;
			}
#if 0
			if( newVert && newVert != v1 && newVert != v2 && newVert != v3 && newVert != v4 )
			{
				common->Printf( "lines %i (%i to %i) and %i (%i to %i) cross at new point %i\n", i, v1 - optVerts, v2 - optVerts,
								j, v3 - optVerts, v4 - optVerts, newVert - optVerts );
			}
			else if( newVert )
			{
				common->Printf( "lines %i (%i to %i) and %i (%i to %i) intersect at old point %i\n", i, v1 - optVerts, v2 - optVerts,
								j, v3 - optVerts, v4 - optVerts, newVert - optVerts );
			}
#endif
			//puncho start - F6: when the crossing is an endpoint of one edge, it splits the other edge only from inside it.
			// EdgesCross reports two disjoint colinear edges as crossing when float noise puts one endpoint exactly on
			// the other's line; EdgeIntersection of the parallel lines then returns an endpoint ( f = 0 or 1 ), and
			// splitting the far edge at it adds a fragment that runs over the edges between them, which
			// RemoveIfColinear later takes for a collapsed sliver and deletes with the outline it overlaps
			bool splitI = newVert != v1 && newVert != v2;
			bool splitJ = newVert != v3 && newVert != v4;
			if( dmap_optFix.GetBool() && splitI != splitJ )
			{
				if( splitI && !VertexBetween( newVert, v1, v2 ) )
				{
					splitI = false;
					c_optFixCrossings++;
				}
				if( splitJ && !VertexBetween( newVert, v3, v4 ) )
				{
					splitJ = false;
					c_optFixCrossings++;
				}
			}
			//puncho end
			//puncho start - Phase 2C P5 F3: the same invention at a new point. Along a staircase of terrain triangles
			// that touch only at their corners, the diagonals are one line in 3D but not exactly one line in the
			// group's float 2D frame, so EdgesCross passes two disjoint diagonals as crossing and EdgeIntersection
			// divides noise by noise: a point anywhere on edge i's line ( f = 1/3 on pm_AR1raw_x8k ). Queued on the
			// other diagonal, far outside it, it made a fragment over the diagonals between, and the triangles
			// beside them were lost. A crossing of two segments lies on both: one that does not is none.
			else if( dmap_optFix.GetBool() && dmap_optFarFix.GetBool() && splitI && splitJ )
			{
				const float farEps = dmap_optFarEps.GetFloat();
				const optVertex_t* ends[2][2] = { { v1, v2 }, { v3, v4 } };
				bool outside = false;
				for( int side = 0 ; side < 2 && !outside ; side++ )
				{
					const optVertex_t* a = ends[side][0];
					const optVertex_t* b = ends[side][1];
					outside = !VertexBetween( newVert, a, b )
						  && ( newVert->pv - a->pv ).Length() > farEps && ( newVert->pv - b->pv ).Length() > farEps;
				}
				if( outside )
				{
					c_optFixFar++;
					if( dmap_optFarTrace.GetBool() )
					{
						common->Printf( "dmap_optFarFix: plane %i: (%s)-(%s) and (%s)-(%s) do not cross at (%s)\n", opt->planeNum,
										v1->v.xyz.ToString( 3 ), v2->v.xyz.ToString( 3 ), v3->v.xyz.ToString( 3 ), v4->v.xyz.ToString( 3 ), newVert->v.xyz.ToString( 3 ) );
					}
					// a point EdgeIntersection has just made stays without edges and is culled with the unused vertexes
					continue;
				}
			}
			//puncho end

			if( splitI )	//puncho - F6
			{
				ReserveOptWorkingSet( sizeof( *cross ) );	//puncho - R1.4
				cross = ( edgeCrossing_t* )Mem_ClearedAlloc( sizeof( *cross ), TAG_TOOLS );
				cross->ov = newVert;
				cross->next = crossings[i];
				crossings[i] = cross;
			}

			if( splitJ )	//puncho - F6
			{
				ReserveOptWorkingSet( sizeof( *cross ) );	//puncho - R1.4
				cross = ( edgeCrossing_t* )Mem_ClearedAlloc( sizeof( *cross ), TAG_TOOLS );
				cross->ov = newVert;
				cross->next = crossings[j];
				crossings[j] = cross;
			}

		}
	}


	// now split each edge by its crossing points
	// colinear edges will have duplicated edges added, but it won't hurt anything
	for( i = 0 ; i < numOriginalEdges ; i++ )
	{
		edgeCrossing_t*	cross, *nextCross;
		int				numCross;
		optVertex_t**		sorted;

		numCross = 0;
		for( cross = crossings[i] ; cross ; cross = cross->next )
		{
			numCross++;
		}
		numCross += 2;	// account for originals
		//puncho start - R1.4: reject oversized requests before narrowing to size_t
		uint64 sortedBytes = OptCountBytes( numCross, sizeof( *sorted ) );
		ReserveOptWorkingSet( sortedBytes );
		sorted = ( optVertex_t** )Mem_Alloc( ( size_t )sortedBytes, TAG_TOOLS );
		//puncho end
		sorted[0] = originalEdges[i].v1;
		sorted[1] = originalEdges[i].v2;
		j = 2;
		for( cross = crossings[i] ; cross ; cross = nextCross )
		{
			nextCross = cross->next;
			sorted[j] = cross->ov;
			Mem_Free( cross );
			ReleaseOptWorkingSet( sizeof( *cross ) );	//puncho - R1.4: its vertex moved to sorted
			j++;
		}

		// add all possible fragment combinations that aren't divided
		// by another point
		for( j = 0 ; j < numCross ; j++ )
		{
			for( k = j + 1 ; k < numCross ; k++ )
			{
				for( l = 0 ; l < numCross ; l++ )
				{
					if( sorted[l] == sorted[j] || sorted[l] == sorted[k] )
					{
						continue;
					}
					if( sorted[j] == sorted[k] )
					{
						continue;
					}
					if( VertexBetween( sorted[l], sorted[j], sorted[k] ) )
					{
						break;
					}
				}
				if( l == numCross )
				{
//common->Printf( "line %i fragment from point %i to %i\n", i, sorted[j] - optVerts, sorted[k] - optVerts );
					AddEdgeIfNotAlready( sorted[j], sorted[k] );
				}
			}
		}

		Mem_Free( sorted );
		ReleaseOptWorkingSet( sortedBytes );	//puncho - R1.4
	}


	Mem_Free( crossings );
	ReleaseOptWorkingSet( crossingBytes );	//puncho - R1.4
	Mem_Free( originalEdges );
	ReleaseOptWorkingSet( originalEdgesBytes );	//puncho - R1.4

	// check for duplicated edges
	for( i = 0 ; i < numOptEdges ; i++ )
	{
		for( j = i + 1 ; j < numOptEdges ; j++ )
		{
			if( ( optEdges[i].v1 == optEdges[j].v1 && optEdges[i].v2 == optEdges[j].v2 )
					|| ( optEdges[i].v1 == optEdges[j].v2 && optEdges[i].v2 == optEdges[j].v1 ) )
			{
				common->Printf( "duplicated optEdge\n" );
			}
		}
	}

	common->VerbosePrintf( "%6i original edges\n", numOriginalEdges );
	common->VerbosePrintf( "%6i edges after splits\n", numOptEdges );
	common->VerbosePrintf( "%6i original vertexes\n", numOriginalVerts );
	common->VerbosePrintf( "%6i vertexes after splits\n", numOptVerts );
}

//=================================================================


/*
===================
CullUnusedVerts

Unlink any verts with no edges, so they
won't be used in the retriangulation
===================
*/
static void CullUnusedVerts( optIsland_t* island )
{
	optVertex_t**	prev, *vert;
	int			c_keep, c_free;
	optEdge_t*	edge;

	c_keep = 0;
	c_free = 0;

	for( prev = &island->verts ; *prev ; )
	{
		vert = *prev;

		if( !vert->edges )
		{
			// free it
			*prev = vert->islandLink;
			c_free++;
		}
		else
		{
			edge = vert->edges;
			if( ( edge->v1 == vert && !edge->v1link )
					|| ( edge->v2 == vert && !edge->v2link ) )
			{
				// is is occasionally possible to get a vert
				// with only a single edge when colinear optimizations
				// crunch down a complex sliver
				UnlinkEdge( edge, island );
				// free it
				*prev = vert->islandLink;
				c_free++;
			}
			else
			{
				prev = &vert->islandLink;
				c_keep++;
			}
		}
	}

	common->VerbosePrintf( "%6i verts kept\n", c_keep );
	common->VerbosePrintf( "%6i verts freed\n", c_free );
}



/*
====================
OptimizeIsland

At this point, all needed vertexes are already in the
list, including any that were added at crossing points.

Interior and colinear vertexes will be removed, and
a new triangulation will be created.

//puncho - P5 F1: with refusable, returns false where a pair table does not fit: the first before any work, the
second ( P5 review F-1 ) after freeing the first pass's triangles
====================
*/
static bool OptimizeIsland( optIsland_t* island, bool refusable )
{
	// add space-filling fake edges so we have a complete
	// triangulation of a convex hull before optimization
	//puncho start - P5 F1
	if( !AddInteriorEdges( island, refusable ) )
	{
		return false;
	}
	//puncho end
	DrawEdges( island );

	// determine all the possible triangles, and decide if
	// the are filled or empty
	BuildOptTriangles( island );

	// remove interior vertexes that have filled triangles
	// between all their edges
	RemoveInteriorEdges( island );
	DrawEdges( island );

	ValidateEdgeCounts( island );

	// remove vertexes that only have two colinear edges
	CombineColinearEdges( island );
	CullUnusedVerts( island );
	DrawEdges( island );

	//puncho start - F6: the edges left now are the outline of the filled region, and CombineColinearEdges treats them
	// by the even-odd rule: it deletes coincident edge pairs as a collapsed sliver, which closes a sliver hole.
	// The stock fill test below samples one point of each new triangle against the original triangles, where
	// that hole is still open: a large triangle whose centroid lands in it was dropped whole. Fill also what
	// the outline encloses. AddInteriorEdges only prepends to island->edges, so this list head stays the outline.
	const optEdge_t* outline = dmap_optFix.GetBool() ? ClosedOutline( island ) : NULL;
	//puncho end

	// add new internal edges between the remaining exterior edges
	// to give us a full triangulation again
	//puncho start - P5 review F-1: the second pair table may be refused too. The first pass's triangles are still live
	// here ( the next BuildOptTriangles frees them ), so a piece that fit the first table by less than they hold stopped
	// the compile; opt->triList is untouched and regeneratedTris still NULL
	if( !AddInteriorEdges( island, refusable ) )
	{
		FreeOptTriangles( island );
		return false;
	}
	//puncho end
	DrawEdges( island );

	// determine all the possible triangles, and decide if
	// the are filled or empty
	optFillOutline = outline;	//puncho - F6
	BuildOptTriangles( island );
	optFillOutline = NULL;	//puncho - F6

	// make mapTri_t out of the filled optTri_t
	RegenerateTriangles( island );
	return true;	//puncho - P5 F1
}

/*
================
AddVertexToIsland_r
================
*/
static void AddVertexToIsland_r( optVertex_t* vert, optIsland_t* island )
{
	optEdge_t*	e;

	// we can't just check islandLink, because the
	// last vert will have a NULL
	if( vert->addedToIsland )
	{
		return;
	}
	vert->addedToIsland = true;
	vert->islandLink = island->verts;
	island->verts = vert;

	for( e = vert->edges ; e ; )
	{
		if( !e->addedToIsland )
		{
			e->addedToIsland = true;

			e->islandLink = island->edges;
			island->edges = e;
		}

		if( e->v1 == vert )
		{
			AddVertexToIsland_r( e->v2, island );
			e = e->v1link;
			continue;
		}
		if( e->v2 == vert )
		{
			AddVertexToIsland_r( e->v1, island );
			e = e->v2link;
			continue;
		}
		common->Error( "AddVertexToIsland_r: mislinked vert" );
	}

}


static bool DontSeparateIslands( optimizeGroup_t* opt, bool refusable )	//puncho - P5 F1: passes OptimizeIsland's answer on
{
	int		i;
	optIsland_t	island;

	DrawAllEdges();

	memset( &island, 0, sizeof( island ) );
	island.group = opt;

	// link everything together
	for( i = 0 ; i < numOptVerts ; i++ )
	{
		optVerts[i].islandLink = island.verts;
		island.verts = &optVerts[i];
	}

	for( i = 0 ; i < numOptEdges ; i++ )
	{
		optEdges[i].islandLink = island.edges;
		island.edges = &optEdges[i];
	}

	return OptimizeIsland( &island, refusable );
}

/*
====================
OptimizeOptPiece

Optimizes opt->triList as one working set ( stock OptimizeOptList ).

//puncho - P5 F1: with refusable, returns false where the list is too large for one working set: before it is
opened where its input triangles pass optSplitInputBytes, or at either pair table of AddInteriorEdges ( 24
bytes a vertex pair ) where that would pass the cap. Nothing of the optimizer is live then and opt->triList
holds the same surface ( T-junction fixed in the second case ). A list that fits takes the stock path.
====================
*/
static	bool OptimizeOptPiece( optimizeGroup_t* opt, bool refusable )
{
	optimizeGroup_t*	oldNext;

	//puncho start - R1.4: include input triangles before T-junction allocations
	if( optActiveGroup != NULL )
	{
		common->Error( "OptimizeOptPiece: group already open, material '%s', area %d", OptGroupMaterialName( optActiveGroup ), OptGroupArea( optActiveGroup ) );
	}
	//puncho start - P5 F1
	uint64 inputBytes = OptCountBytes( ( uint64 )CountTriList( opt->triList ) + ( uint64 )CountTriList( opt->regeneratedTris ), sizeof( mapTri_t ) );
	if( refusable && inputBytes > optSplitInputBytes )
	{
		return false;
	}
	//puncho end
	optActiveGroup = opt;
	ReserveOptWorkingSet( inputBytes );
	//puncho end

	// fix the t junctions among this single list
	// so we can match edges
	// can we avoid doing this if colinear vertexes break edges?
	oldNext = opt->nextGroup;
	opt->nextGroup = NULL;
	FixAreaGroupsTjunctions( opt );
	opt->nextGroup = oldNext;

	// create the 2D vectors
	dmapGlobals.mapPlanes[opt->planeNum].Normal().NormalVectors( opt->axis[0], opt->axis[1] );

	AddOriginalEdges( opt );
	SplitOriginalEdgesAtCrossings( opt );

#if 0
	// seperate any discontinuous areas for individual optimization
	// to reduce the scope of the problem
	SeparateIslands( opt );
#else
	//puncho start - P5 F1: refused at either pair table ( the second since P5 review F-1 ): close the working set, the caller cuts the list
	if( !DontSeparateIslands( opt, refusable ) )
	{
		FreeTJunctionHash();
		uint64 refusedBytes = OptCountBytes( CountTriList( opt->triList ), sizeof( mapTri_t ) );
		ReleaseOptWorkingSet( refusedBytes );
		if( optWorkingSetLive != optWorkingSetBase )
		{
			common->Error( "OPT_WORKING_SET accounting: %llu live, %llu released, fixed %llu bytes; material '%s', area %d",
						   ( unsigned long long )optWorkingSetLive, ( unsigned long long )refusedBytes, ( unsigned long long )optWorkingSetBase,
						   OptGroupMaterialName( optActiveGroup ), OptGroupArea( optActiveGroup ) );
		}
		optActiveGroup = NULL;
		return false;
	}
	//puncho end
#endif

	// now free the hash verts
	FreeTJunctionHash();

	// free the original list and use the new one
	FreeTriList( opt->triList );
	opt->triList = opt->regeneratedTris;
	opt->regeneratedTris = NULL;
	//puncho start - R1.4: survivors leave the group without being freed
	uint64 survivorBytes = OptCountBytes( CountTriList( opt->triList ), sizeof( mapTri_t ) );
	ReleaseOptWorkingSet( survivorBytes );
	if( optWorkingSetLive != optWorkingSetBase )
	{
		common->Error( "OPT_WORKING_SET accounting: %llu live, %llu released, fixed %llu bytes; material '%s', area %d",
					   ( unsigned long long )optWorkingSetLive, ( unsigned long long )survivorBytes, ( unsigned long long )optWorkingSetBase,
					   OptGroupMaterialName( optActiveGroup ), OptGroupArea( optActiveGroup ) );
	}
	dmapMaxGroupVerts = Max( dmapMaxGroupVerts, numOptVerts );
	dmapMaxGroupEdges = Max( dmapMaxGroupEdges, numOptEdges );
	optActiveGroup = NULL;
	//puncho end
	return true;	//puncho - P5 F1
}

//puncho start - P5 F1
typedef struct
{
	float		key;
	int			index;
} optSplitKey_t;

static int OptSplitKeySort( const void* a, const void* b )
{
	const optSplitKey_t* ka = ( const optSplitKey_t* )a;
	const optSplitKey_t* kb = ( const optSplitKey_t* )b;
	if( ka->key < kb->key )
	{
		return -1;
	}
	if( ka->key > kb->key )
	{
		return 1;
	}
	return ka->index - kb->index;
}

/*
====================
OptSplitTriList

Cuts a list of two or more triangles in two non-empty lists, each in the list's order. No triangle is cut: the
triangles are ordered by the sum of their corners on the map axis the list is longest on, and the list is cut
at the change of that sum nearest its middle, so a lattice is cut along one of its lines. Where every sum is
equal the next axis is tried, and a list equal on all three is cut at its middle.
====================
*/
static void OptSplitTriList( mapTri_t* list, mapTri_t* halves[2] )
{
	idList<mapTri_t*>		tris;
	idList<optSplitKey_t>	keys;
	idList<byte>			side;
	idBounds				bounds;
	int						axes[3] = { 0, 1, 2 };
	int						i, j;

	bounds.Clear();
	for( mapTri_t* tri = list ; tri ; tri = tri->next )
	{
		tris.Append( tri );
		bounds.AddPoint( tri->v[0].xyz + tri->v[1].xyz + tri->v[2].xyz );
	}
	const int n = tris.Num();
	keys.SetNum( n );
	side.SetNum( n );

	// longest axis first, the lower axis first among equals
	const idVec3 size = bounds[1] - bounds[0];
	for( i = 0 ; i < 3 ; i++ )
	{
		for( j = i + 1 ; j < 3 ; j++ )
		{
			if( size[axes[j]] > size[axes[i]] )
			{
				int t = axes[i];
				axes[i] = axes[j];
				axes[j] = t;
			}
		}
	}

	int cut = 0;
	for( int a = 0 ; a < 3 && cut == 0 ; a++ )
	{
		const int axis = axes[a];
		for( i = 0 ; i < n ; i++ )
		{
			keys[i].key = tris[i]->v[0].xyz[axis] + tris[i]->v[1].xyz[axis] + tris[i]->v[2].xyz[axis];
			keys[i].index = i;
		}
		qsort( keys.Ptr(), n, sizeof( optSplitKey_t ), OptSplitKeySort );
		// the change of key nearest the middle, the upper one of two equally near
		for( int d = 0 ; d < n && cut == 0 ; d++ )
		{
			const int up = n / 2 + d;
			const int down = n / 2 - d;
			if( up < n && keys[up - 1].key != keys[up].key )
			{
				cut = up;
			}
			else if( down >= 1 && keys[down - 1].key != keys[down].key )
			{
				cut = down;
			}
		}
	}
	if( cut == 0 )
	{
		for( i = 0 ; i < n ; i++ )
		{
			keys[i].index = i;
		}
		cut = n / 2;
	}
	for( i = 0 ; i < n ; i++ )
	{
		side[keys[i].index] = ( i < cut ) ? 0 : 1;
	}

	mapTri_t** tail[2] = { &halves[0], &halves[1] };
	for( i = 0 ; i < n ; i++ )
	{
		*tail[side[i]] = tris[i];
		tail[side[i]] = &tris[i]->next;
	}
	*tail[0] = NULL;
	*tail[1] = NULL;
}

/*
====================
OptimizeOptList

A group that fits one working set is optimized whole, as in stock. One that does not ( a flat floor of one
material over thousands of units: the pair table of AddInteriorEdges grows with the square of its vertexes )
is cut in two lists of whole triangles, again and again, until every piece fits; each piece is optimized as a
working set of its own, so the cap holds for every piece, and the pieces' triangles are the group's new list.
The T-junctions the pieces leave on each other are fixed by OptimizeGroupList's second pass over the area.
====================
*/
static	void OptimizeOptList( optimizeGroup_t* opt )
{
	// regeneratedTris is NULL here in every caller; a group that has some cannot be cut. Nor can a discrete group:
	// FixAreaGroupsTjunctions skips discrete surfaces, so the seams of its pieces would stay open ( P5 review A, N7 )
	const bool discrete = ( opt->material != NULL && opt->material->IsDiscrete() );
	if( OptimizeOptPiece( opt, opt->regeneratedTris == NULL && !discrete ) )
	{
		return;
	}

	idList<mapTri_t*>	work;
	mapTri_t*			done = NULL;
	mapTri_t**			doneTail = &done;
	int					pieces = 0;
	bool				refusedWhole = true;	// refused whole just above: cut it without a second try ( P5 review B, m2 )

	work.Append( opt->triList );
	while( work.Num() > 0 )
	{
		opt->triList = work[work.Num() - 1];
		work.SetNum( work.Num() - 1 );

		// a single triangle cannot be cut: it stops the compile at the cap, as in stock
		const bool single = ( opt->triList == NULL || opt->triList->next == NULL );
		const bool cutUntried = refusedWhole && !single;
		refusedWhole = false;
		if( !cutUntried && OptimizeOptPiece( opt, !single ) )
		{
			*doneTail = opt->triList;
			while( *doneTail )
			{
				doneTail = &( *doneTail )->next;
			}
			pieces++;
			continue;
		}

		mapTri_t* halves[2];
		OptSplitTriList( opt->triList, halves );
		work.Append( halves[1] );
		work.Append( halves[0] );
	}
	opt->triList = done;

	c_optSplitGroups++;
	c_optSplitPieces += pieces;
}
//puncho end


/*
==================
SetGroupTriPlaneNums

Copies the group planeNum to every triangle in each group
==================
*/
void SetGroupTriPlaneNums( optimizeGroup_t* groups )
{
	mapTri_t*	tri;
	optimizeGroup_t*	group;

	for( group = groups ; group ; group = group->nextGroup )
	{
		for( tri = group->triList ; tri ; tri = tri->next )
		{
			tri->planeNum = group->planeNum;
		}
	}
}


/*
===================
OptimizeGroupList

This will also fix tjunctions

===================
*/
void	OptimizeGroupList( optimizeGroup_t* groupList )
{
	int			c_in, c_edge, c_tjunc2;
	optimizeGroup_t*	group;

	if( !groupList )
	{
		return;
	}

	c_in = CountGroupListTris( groupList );

	// optimize and remove colinear edges, which will
	// re-introduce some t junctions
	for( group = groupList ; group ; group = group->nextGroup )
	{
		if( dmap_phaseTimes.GetBool() )
		{
			dmapOptimizeGroups++;
			dmapMaxGroupTris = Max( dmapMaxGroupTris, CountTriList( group->triList ) );
		}
		// Phase 2C 2C-4b: a terrain group whose blends vary keeps its vertices (the stock noOptimize path, one group)
		if( group->keepVerts )
		{
			continue;
		}
		OptimizeOptList( group );
	}
	c_edge = CountGroupListTris( groupList );

	// fix t junctions again
	FixAreaGroupsTjunctions( groupList );
	FreeTJunctionHash();
	c_tjunc2 = CountGroupListTris( groupList );

	SetGroupTriPlaneNums( groupList );

	common->VerbosePrintf( "----- OptimizeAreaGroups Results -----\n" );
	common->VerbosePrintf( "%6i tris in\n", c_in );
	common->VerbosePrintf( "%6i tris after edge removal optimization\n", c_edge );
	common->VerbosePrintf( "%6i tris after final t junction fixing\n", c_tjunc2 );
}


/*
==================
OptimizeEntity
==================
*/
void	OptimizeEntity( uEntity_t* e )
{
	int		i;

	common->VerbosePrintf( "----- OptimizeEntity -----\n" );
	c_optFixCrossings = 0;	//puncho - F6
	c_optFixFills = 0;	//puncho - F6
	c_optFixFar = 0;	//puncho - Phase 2C P5 F3
	optFillOutline = NULL;	//puncho - F6: an error inside the final BuildOptTriangles leaves it pointing at freed edges, and the engine's dmap command survives the error
	c_optSplitGroups = 0;	//puncho - P5 F1
	c_optSplitPieces = 0;	//puncho - P5 F1
	for( i = 0 ; i < e->numAreas ; i++ )
	{
		OptimizeGroupList( e->areas[i].groups );
	}
	//puncho start - F6
	if( c_optFixCrossings || c_optFixFills )
	{
		common->Printf( "dmap_optFix: %i endpoint crossings refused, %i triangles filled by the outline\n", c_optFixCrossings, c_optFixFills );
	}
	if( c_optFixFar )	//puncho - Phase 2C P5 F3
	{
		common->Printf( "dmap_optFarFix: %i far crossings refused\n", c_optFixFar );
	}
	//puncho end
	//puncho start - P5 F1
	if( c_optSplitGroups )
	{
		common->Printf( "optimize: %i groups too large for one working set optimized in %i pieces\n", c_optSplitGroups, c_optSplitPieces );
	}
	//puncho end
}
