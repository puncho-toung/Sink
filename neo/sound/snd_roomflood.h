//puncho - PB3 (lane PB; PB-DESIGN D8, traps 3, 5): the room flood over the bake's doorways (BAK_ROOM_OPENINGS); no engine state
#ifndef __SND_ROOMFLOOD_H__
#define __SND_ROOMFLOOD_H__

/*
===============================================================================

	Rooms of the listener's group reach his room P through the doorways the bake measured, with no portal between
	them. This is snd_occlusion.cpp's area flood (BeginFrame's roots, ExtendTo's children, PushLabel), its arithmetic
	idVec3's in the same order, over a graph whose areas are the rooms and whose portals are the openings. It writes
	labels and edges of the route core's own shapes (snd_roomroute.h), so SndRoute_Resolve takes them unchanged: a
	room's candidates are its settled labels, and the zone table names each room its own zone.

	The graph: two directed edges an opening, one in roomA's list (the opening's normal and winding as stored, the
	normal into roomA) and one in roomB's (both reversed); a room's edges are one run, the rooms ascending, each room's
	edges in opening order. An opening is open, or takes its door's loss while the door's portal is shut (the caller's
	edgeLoss); no doorway scale (a door's loss never has one).

	Where it starts (trap 5): the listener in P (hops 0: BeginFrame's roots), or an area label of the area flood, which
	it carries on from as ExtendTo would (its dist, loss, lastPoint and hops, one more a room): a chain of more than
	SND_ROUTE_MAX_HOPS labels in all is never made, as today.

	Plain code: standard C++ and <math.h>, included after snd_acousticfile.h (sndBakeOpening_t) and snd_roomroute.h.
	The engine (idSoundOcclusion) and the offline test PB/pb3/test compile it. Nothing allocates.

===============================================================================
*/

#include <math.h>
#include <string.h>

//puncho - PB3r1 (AXPB3P-2): 1,024, the area flood's own pool and the route core's label limit (SND_ROUTE_MAX_LABELS); at
// 256 a split zone of many rooms filled it with labels still queued and left rooms unreached
//puncho - NPB: (NP-DESIGN r2 B3) the pool 2,048 (+64 KB), the cap a flood's own (sndRoomFloodState_t.maxLabels): 1,024 with
// s_acousticPlace 0, so play off is 187's, 2,048 with it on, when the graph holds the cross-zone openings too; the route core
// takes up to SND_ROUTE_CORE_MAX_LABELS (2,048) labels
#define SND_ROOMFLOOD_MAX_LABELS	2048	// the room flood's pool; full, the flood stops (as the area flood's 1,024)
#define SND_ROOMFLOOD_LABELS_OFF	1024	//puncho - NPB: the cap with the place switch off (and with maxLabels 0)
#define SND_ROOMFLOOD_SETTLED		3		// settled labels a room, as an area's

// what the flood reads beside the core's edges; every array is the caller's
struct sndRoomFloodGraph_t
{
	sndRouteEdge_t*			edges;			// 2 x the openings: otherArea the room it leads to, the normal into the room that lists it
	float*					planeDist;		// an edge: idPlane's d, normal . p + d is 0 on its plane (idWinding::GetPlane's)
	int*					reverse;		// an edge: the other direction's edge
	int*					door;			// an edge: the opening's BAK_DOORS record, -1 none
	int*					roomEdges;		// 2 a room: its first edge and its count (sndPortalArea_t's shape)
	int						numEdges;
	int						numRooms;
};

// where the flood starts
struct sndRoomFloodSeed_t
{
	float					point[3];		// the listener, or the area label's point
	float					dirOut[3];		// the area label's; unused for the listener
	float					lastPoint[3];	// the area label's
	float					dist;			// the area label's; 0 for the listener
	float					loss[3];		// the area label's; 0 for the listener
	int						hops;			// the area label's; 0 for the listener
	int						fromLabel;		// 0 the listener, 1 an area label
};

// the cvars as the area flood reads them, its bend table, and each edge's loss this flood (3 an edge, NULL all open)
struct sndRoomFloodParms_t
{
	float					bendScale;
	float					maxLossDb;
	const float*			bendDeg;		// bendRows angles
	const float*			bendDb;			// bendRows x 3
	int						bendRows;
	const float*			edgeLoss;
};

//puncho - PB3r1 (AXPB3P-2): a label made and not popped, as the area flood's sndOccHeapEntry_t. 8 bytes
struct sndRoomFloodHeapEntry_t
{
	float					dist;
	int						label;
};

// one flood: the labels in the order made, each room's settled labels least dist first
//puncho - PB3r1 (AXPB3P-2): and the labels not popped as a binary min-heap by ( dist, label ), the area flood's order (the
// scan it replaces took the least dist, ties the label made first: the same pops), and the range the flood was extended
// to: it is resumed, never redone, as the area flood's ExtendTo
struct sndRoomFloodState_t
{
	sndRouteLabel_t*		labels;			// SND_ROOMFLOOD_MAX_LABELS
	//puncho - PB4r1 (AXPB4M-2): unused since the heap replaced the scan (written, never read); the engine leaves it NULL
	// and keeps no bytes for it. The member stays so the earlier stages' offline tests, which point it at their own arrays,
	// still build
	unsigned char*			popped;
	short*					settled;		// SND_ROOMFLOOD_SETTLED x numRooms
	unsigned char*			numSettled;		// numRooms
	int						numLabels;
	int						startRoom;		// P; -1 none
	bool					capHit;
	int						numHeap;
	float					extended;		// the largest range popped to; every label below it is popped
	int						maxLabels;		//puncho - NPB: the cap, at most SND_ROOMFLOOD_MAX_LABELS; 0 SND_ROOMFLOOD_LABELS_OFF
	sndRoomFloodHeapEntry_t	heap[SND_ROOMFLOOD_MAX_LABELS];
};

/*
========================
SndRoomFlood_BuildGraph

From BAK_ROOM_OPENINGS (SndBakeOpeningsValid passed: rooms in range, 3 to 8 points, finite). Each plane as
idWinding::GetPlane gives d from its first point: dist = p0 . normal, d = -dist. roomEdges holds 2 x numRooms ints.
========================
*/
//puncho - NPB: (NP-DESIGN r2 B3) and more, numMore after them (BAK_ROOM_OPENINGS_ALL, validated with any zones), in that order
static inline void SndRoomFlood_BuildGraph( const sndBakeOpening_t* openings, const int numOpenings, const int numRooms, sndRoomFloodGraph_t& g,
		const sndBakeOpening_t* more = NULL, const int numMore = 0 )
{
	const int numAll = numOpenings + ( ( more != NULL && numMore > 0 ) ? numMore : 0 );
	g.numEdges = 2 * numAll;
	g.numRooms = numRooms;
	for( int r = 0; r < numRooms; r++ )
	{
		g.roomEdges[2 * r] = 0;
		g.roomEdges[2 * r + 1] = 0;
	}
	for( int i = 0; i < numAll; i++ )
	{
		const sndBakeOpening_t& o = ( i < numOpenings ) ? openings[i] : more[i - numOpenings];
		g.roomEdges[2 * o.roomA + 1]++;
		g.roomEdges[2 * o.roomB + 1]++;
	}
	int first = 0;
	for( int r = 0; r < numRooms; r++ )
	{
		g.roomEdges[2 * r] = first;
		first += g.roomEdges[2 * r + 1];
		g.roomEdges[2 * r + 1] = 0;		// the fill's cursor below; it ends as the count again
	}
	for( int i = 0; i < numAll; i++ )
	{
		const sndBakeOpening_t& o = ( i < numOpenings ) ? openings[i] : more[i - numOpenings];	//puncho - NPB
		const int edgeA = g.roomEdges[2 * o.roomA] + g.roomEdges[2 * o.roomA + 1]++;
		const int edgeB = g.roomEdges[2 * o.roomB] + g.roomEdges[2 * o.roomB + 1]++;
		for( int side = 0; side < 2; side++ )
		{
			const int e = ( side == 0 ) ? edgeA : edgeB;
			sndRouteEdge_t& edge = g.edges[e];
			edge.otherArea = ( side == 0 ) ? o.roomB : o.roomA;
			edge.numPoints = o.numPoints;
			edge.areaM2 = o.areaM2;
			for( int k = 0; k < 3; k++ )
			{
				edge.normal[k] = ( side == 0 ) ? o.normal[k] : -o.normal[k];
			}
			for( int p = 0; p < SND_ROUTE_MAX_POINTS; p++ )
			{
				const int from = ( side == 0 ) ? p : o.numPoints - 1 - p;
				for( int k = 0; k < 3; k++ )
				{
					edge.points[p][k] = ( p < o.numPoints ) ? o.points[from][k] : 0.0f;
				}
			}
			g.planeDist[e] = -( edge.points[0][0] * edge.normal[0] + edge.points[0][1] * edge.normal[1] + edge.points[0][2] * edge.normal[2] );
			g.reverse[e] = ( side == 0 ) ? edgeB : edgeA;
			g.door[e] = o.door;
		}
	}
}

// idMath::Sqrt, idMath::InvSqrt and idVec3::Normalize as idLib computes them (x * sqrtf( 1 / x ), not sqrtf( x ))
static inline float SndRoomFlood_InvSqrt( const float x )
{
	return ( x > 1.1754943508e-38f ) ? sqrtf( 1.0f / x ) : 1e30f;
}
static inline float SndRoomFlood_Length( const float v[3] )
{
	const float x = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
	return ( x >= 0.0f ) ? x * SndRoomFlood_InvSqrt( x ) : 0.0f;
}
static inline float SndRoomFlood_Normalize( float v[3] )
{
	const float sqrLength = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
	const float invLength = SndRoomFlood_InvSqrt( sqrLength );
	v[0] *= invLength;
	v[1] *= invLength;
	v[2] *= invLength;
	return invLength * sqrLength;
}
static inline float SndRoomFlood_Dot( const float a[3], const float b[3] )
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
static inline float SndRoomFlood_Clamp( const float lo, const float hi, const float value )
{
	const float below = ( hi < value ) ? hi : value;		// idMath::ClampFloat: Max( min, Min( max, value ) )
	return ( lo > below ) ? lo : below;
}

// SndOcc_SlideIntoWinding on edge e: a point on its plane outside one of its winding's edges is moved onto that edge's
// line, edge by edge in the winding's order
static inline void SndRoomFlood_Slide( const sndRouteEdge_t& q, float point[3] )
{
	for( int i = 0; i < q.numPoints; i++ )
	{
		const int j = ( i + 1 ) % q.numPoints;
		const float edgeDir[3] = { q.points[j][0] - q.points[i][0], q.points[j][1] - q.points[i][1], q.points[j][2] - q.points[i][2] };
		float edgeNormal[3] = { q.normal[1] * edgeDir[2] - q.normal[2] * edgeDir[1], q.normal[2] * edgeDir[0] - q.normal[0] * edgeDir[2],
								q.normal[0] * edgeDir[1] - q.normal[1] * edgeDir[0] };
		const float toPoint[3] = { point[0] - q.points[j][0], point[1] - q.points[j][1], point[2] - q.points[j][2] };
		float d = SndRoomFlood_Dot( edgeNormal, toPoint );
		if( d > 0.0f )
		{
			const float div = SndRoomFlood_Normalize( edgeNormal );
			d /= div;
			for( int k = 0; k < 3; k++ )
			{
				point[k] -= edgeNormal[k] * d;
			}
		}
	}
}

// SndOcc_NearestOnWinding on edge e: the projection onto its plane when idWinding::PointInside holds (epsilon 0), else
// the nearest point of the winding's edges, the first edge kept on equal distances
static inline void SndRoomFlood_Nearest( const sndRouteEdge_t& q, const float planeDist, const float p[3], float out[3] )
{
	const float distance = q.normal[0] * p[0] + q.normal[1] * p[1] + q.normal[2] * p[2] + planeDist;
	float projected[3];
	for( int k = 0; k < 3; k++ )
	{
		projected[k] = p[k] - q.normal[k] * distance;
	}
	bool inside = true;
	for( int i = 0; i < q.numPoints && inside; i++ )
	{
		const float* a = q.points[i];
		const float* b = q.points[( i + 1 ) % q.numPoints];
		const float dir[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
		const float pointVec[3] = { projected[0] - a[0], projected[1] - a[1], projected[2] - a[2] };
		const float n[3] = { dir[1] * q.normal[2] - dir[2] * q.normal[1], dir[2] * q.normal[0] - dir[0] * q.normal[2], dir[0] * q.normal[1] - dir[1] * q.normal[0] };
		inside = !( SndRoomFlood_Dot( pointVec, n ) < -0.0f );
	}
	if( inside )
	{
		out[0] = projected[0];
		out[1] = projected[1];
		out[2] = projected[2];
		return;
	}
	float nearest[3] = { q.points[0][0], q.points[0][1], q.points[0][2] };
	const float toFirst[3] = { p[0] - nearest[0], p[1] - nearest[1], p[2] - nearest[2] };
	float nearestSqr = SndRoomFlood_Dot( toFirst, toFirst );
	for( int i = 0; i < q.numPoints; i++ )
	{
		const float* a = q.points[i];
		const float* b = q.points[( i + 1 ) % q.numPoints];
		const float edge[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
		const float edgeSqr = SndRoomFlood_Dot( edge, edge );
		const float toP[3] = { p[0] - a[0], p[1] - a[1], p[2] - a[2] };
		const float t = ( edgeSqr > 0.0f ) ? SndRoomFlood_Clamp( 0.0f, 1.0f, SndRoomFlood_Dot( toP, edge ) / edgeSqr ) : 0.0f;
		const float onEdge[3] = { a[0] + edge[0] * t, a[1] + edge[1] * t, a[2] + edge[2] * t };
		const float d[3] = { p[0] - onEdge[0], p[1] - onEdge[1], p[2] - onEdge[2] };
		const float onEdgeSqr = SndRoomFlood_Dot( d, d );
		if( onEdgeSqr < nearestSqr )
		{
			nearest[0] = onEdge[0];
			nearest[1] = onEdge[1];
			nearest[2] = onEdge[2];
			nearestSqr = onEdgeSqr;
		}
	}
	out[0] = nearest[0];
	out[1] = nearest[1];
	out[2] = nearest[2];
}

// idSoundOcclusion::Bend: the angle between the unit vectors in and out (0 degrees straight) through the bend table
static inline void SndRoomFlood_Bend( const sndRoomFloodParms_t& parms, const float in[3], const float out[3], float loss[3] )
{
	const float cosine = SndRoomFlood_Clamp( -1.0f, 1.0f, SndRoomFlood_Dot( in, out ) );
	const float radians = ( cosine <= -1.0f ) ? 3.14159265358979323846f : ( ( cosine >= 1.0f ) ? 0.0f : acosf( cosine ) );	// idMath::ACos
	const float theta = radians * ( 180.0f / 3.14159265358979323846f );		// RAD2DEG, idMath::M_RAD2DEG
	int row = 0;
	while( row < parms.bendRows - 2 && theta > parms.bendDeg[row + 1] )
	{
		row++;
	}
	const float f = SndRoomFlood_Clamp( 0.0f, 1.0f, ( theta - parms.bendDeg[row] ) / ( parms.bendDeg[row + 1] - parms.bendDeg[row] ) );
	for( int b = 0; b < 3; b++ )
	{
		loss[b] += parms.bendScale * ( parms.bendDb[row * 3 + b] + f * ( parms.bendDb[( row + 1 ) * 3 + b] - parms.bendDb[row * 3 + b] ) );
	}
}

//puncho start - PB3r1 (AXPB3P-2): the area flood's heap (SndOcc_HeapLess, SndOcc_HeapPush, SndOcc_HeapPop), on this
// flood's entries: ties go to the label made first
static inline bool SndRoomFlood_HeapLess( const sndRoomFloodHeapEntry_t& a, const sndRoomFloodHeapEntry_t& b )
{
	return ( a.dist < b.dist ) || ( a.dist == b.dist && a.label < b.label );
}
static inline void SndRoomFlood_HeapPush( sndRoomFloodState_t& st, const float dist, const int label )
{
	sndRoomFloodHeapEntry_t entry;
	entry.dist = dist;
	entry.label = label;
	int i = st.numHeap++;		// at most every label of the pool: never past SND_ROOMFLOOD_MAX_LABELS
	while( i > 0 )
	{
		const int up = ( i - 1 ) >> 1;
		if( !SndRoomFlood_HeapLess( entry, st.heap[up] ) )
		{
			break;
		}
		st.heap[i] = st.heap[up];
		i = up;
	}
	st.heap[i] = entry;
}
static inline int SndRoomFlood_HeapPop( sndRoomFloodState_t& st )
{
	const int top = st.heap[0].label;
	const sndRoomFloodHeapEntry_t last = st.heap[--st.numHeap];
	int i = 0;
	for( ;; )
	{
		int down = 2 * i + 1;
		if( down >= st.numHeap )
		{
			break;
		}
		if( down + 1 < st.numHeap && SndRoomFlood_HeapLess( st.heap[down + 1], st.heap[down] ) )
		{
			down++;
		}
		if( !SndRoomFlood_HeapLess( st.heap[down], last ) )
		{
			break;
		}
		st.heap[i] = st.heap[down];
		i = down;
	}
	st.heap[i] = last;
	return top;
}
//puncho end

// PushLabel: the exit edge is the reverse of the edge crossed, one of made's room's own; the label that fills the pool
// stops the flood
static inline void SndRoomFlood_Push( const sndRoomFloodGraph_t& g, sndRoomFloodState_t& st, sndRouteLabel_t& made, const int crossed )
{
	made.exitEdge = g.reverse[crossed];
	st.labels[st.numLabels] = made;
	SndRoomFlood_HeapPush( st, made.dist, st.numLabels );	//puncho - PB3r1 (AXPB3P-2)
	st.numLabels++;
	//puncho - NPB: the flood's own cap (1,024 at 0, 187's)
	const int cap = ( st.maxLabels > 0 && st.maxLabels <= SND_ROOMFLOOD_MAX_LABELS ) ? st.maxLabels : SND_ROOMFLOOD_LABELS_OFF;
	st.capHit = ( st.numLabels >= cap );
}

// ExtendTo's child of label through edge e (the seed's first labels too: from is then the area label)
static inline void SndRoomFlood_Child( const sndRoomFloodGraph_t& g, const sndRoomFloodParms_t& parms, const int e, const float fromPoint[3],
									   const float fromDirOut[3], const float fromLastPoint[3], const float fromDist, const float fromLoss[3],
									   const int parent, const int hops, sndRoomFloodState_t& st )
{
	const sndRouteEdge_t& q = g.edges[e];
	sndRouteLabel_t made;
	memset( &made, 0, sizeof( made ) );
	SndRoomFlood_Nearest( q, g.planeDist[e], fromPoint, made.point );
	float back[3] = { fromPoint[0] - made.point[0], fromPoint[1] - made.point[1], fromPoint[2] - made.point[2] };
	const float segment = SndRoomFlood_Length( back );
	made.dist = fromDist + segment;
	for( int b = 0; b < 3; b++ )
	{
		made.loss[b] = ( ( parms.edgeLoss != NULL ) ? parms.edgeLoss[e * 3 + b] : 0.0f ) + fromLoss[b];
	}
	if( segment < 1.0f )
	{
		// two touching openings: straight through, no bend at the parent's point
		made.dirOut[0] = fromDirOut[0];
		made.dirOut[1] = fromDirOut[1];
		made.dirOut[2] = fromDirOut[2];
	}
	else
	{
		made.dirOut[0] = back[0];
		made.dirOut[1] = back[1];
		made.dirOut[2] = back[2];
		SndRoomFlood_Normalize( made.dirOut );
		SndRoomFlood_Bend( parms, made.dirOut, fromDirOut, made.loss );
	}
	for( int b = 0; b < 3; b++ )
	{
		made.loss[b] = ( made.loss[b] < parms.maxLossDb ) ? made.loss[b] : parms.maxLossDb;
	}
	made.lastPoint[0] = fromLastPoint[0];
	made.lastPoint[1] = fromLastPoint[1];
	made.lastPoint[2] = fromLastPoint[2];
	made.area = q.otherArea;
	made.parent = ( short )parent;
	made.hops = ( unsigned char )hops;
	made.pad = 0;
	SndRoomFlood_Push( g, st, made, e );
}

/*
========================
SndRoomFlood_Begin

The flood from room P, its roots only: one through each edge of P (SndRoomFlood_Extend pops them). No root from a seed
of SND_ROUTE_MAX_HOPS hops or more, nor for P out of range.
//puncho - PB3r1 (AXPB3P-2): SndRoomFlood_Run made a function of two, so the flood is popped only as far as a resolution
asks (SndRoomFlood_Extend), the area flood's way
========================
*/
static inline void SndRoomFlood_Begin( const sndRoomFloodGraph_t& g, const sndRoomFloodParms_t& parms, const int P, const sndRoomFloodSeed_t& seed,
									   sndRoomFloodState_t& st )
{
	st.numLabels = 0;
	st.capHit = false;
	st.startRoom = P;
	st.numHeap = 0;
	st.extended = 0.0f;
	for( int r = 0; r < g.numRooms; r++ )
	{
		st.numSettled[r] = 0;
	}
	if( P < 0 || P >= g.numRooms || seed.hops >= SND_ROUTE_MAX_HOPS )
	{
		return;
	}
	// the roots, one through each edge of P: BeginFrame's from the listener, or ExtendTo's children of the area label
	for( int e = g.roomEdges[2 * P], end = e + g.roomEdges[2 * P + 1]; e < end && !st.capHit; e++ )
	{
		const sndRouteEdge_t& q = g.edges[e];
		if( q.otherArea < 0 || q.otherArea >= g.numRooms || q.otherArea == P )
		{
			continue;
		}
		if( seed.fromLabel != 0 )
		{
			SndRoomFlood_Child( g, parms, e, seed.point, seed.dirOut, seed.lastPoint, seed.dist, seed.loss, -1, seed.hops + 1, st );
			continue;
		}
		sndRouteLabel_t made;
		memset( &made, 0, sizeof( made ) );
		const float distance = q.normal[0] * seed.point[0] + q.normal[1] * seed.point[1] + q.normal[2] * seed.point[2] + g.planeDist[e];
		for( int k = 0; k < 3; k++ )
		{
			made.point[k] = seed.point[k] - q.normal[k] * distance;
		}
		SndRoomFlood_Slide( q, made.point );
		float toListener[3] = { seed.point[0] - made.point[0], seed.point[1] - made.point[1], seed.point[2] - made.point[2] };
		made.dist = SndRoomFlood_Length( toListener );
		for( int b = 0; b < 3; b++ )
		{
			const float loss = ( parms.edgeLoss != NULL ) ? parms.edgeLoss[e * 3 + b] * 1.0f : 0.0f;
			made.loss[b] = ( loss < parms.maxLossDb ) ? loss : parms.maxLossDb;
		}
		if( made.dist < 1.0f )
		{
			// the listener on the opening's plane: toward him is the normal of P's own edge (into P)
			made.dirOut[0] = q.normal[0];
			made.dirOut[1] = q.normal[1];
			made.dirOut[2] = q.normal[2];
		}
		else
		{
			made.dirOut[0] = toListener[0];
			made.dirOut[1] = toListener[1];
			made.dirOut[2] = toListener[2];
			SndRoomFlood_Normalize( made.dirOut );
		}
		made.lastPoint[0] = made.point[0];
		made.lastPoint[1] = made.point[1];
		made.lastPoint[2] = made.point[2];
		made.area = q.otherArea;
		made.parent = -1;
		made.hops = 1;
		made.pad = 0;
		SndRoomFlood_Push( g, st, made, e );
	}
}

/*
========================
SndRoomFlood_Extend

ExtendTo: every label below range settled in order of dist (ties the label made first), at most three with distinct exit
edges a room, children through each other edge of the room below SND_ROUTE_MAX_HOPS hops, never into P or a room
already on the chain; all: every label, with no range (the old SndRoomFlood_Run's). A chain's dist grows along it, so
what is settled below a range is what one whole flood settles below it, whatever ranges came before: a resolution at a
range at or below the one extended to sees what an unbounded flood would give it, bit for bit, while the pool lasts.
//puncho - PB3r1 (AXPB3P-2): the least label from the heap (it was a scan of every label, O( labels^2 )); a range met
already returns at once, as ExtendTo's requested
========================
*/
static inline void SndRoomFlood_Extend( const sndRoomFloodGraph_t& g, const sndRoomFloodParms_t& parms, sndRoomFloodState_t& st, const float range,
										const bool all )
{
	if( !all )
	{
		if( !( range > st.extended ) )
		{
			return;
		}
		st.extended = range;
	}
	const int P = st.startRoom;
	while( !st.capHit && st.numHeap > 0 && ( all || st.heap[0].dist < range ) )
	{
		const int index = SndRoomFlood_HeapPop( st );
		const sndRouteLabel_t label = st.labels[index];		// a copy: the pushes below write the pool
		const int count = st.numSettled[label.area];
		bool sameExit = ( count >= SND_ROOMFLOOD_SETTLED );
		for( int i = 0; i < count && !sameExit; i++ )
		{
			sameExit = ( st.labels[st.settled[label.area * SND_ROOMFLOOD_SETTLED + i]].exitEdge == label.exitEdge );
		}
		if( sameExit )
		{
			continue;
		}
		st.settled[label.area * SND_ROOMFLOOD_SETTLED + count] = ( short )index;
		st.numSettled[label.area] = ( unsigned char )( count + 1 );
		if( label.hops >= SND_ROUTE_MAX_HOPS )
		{
			continue;
		}
		for( int e = g.roomEdges[2 * label.area], end = e + g.roomEdges[2 * label.area + 1]; e < end && !st.capHit; e++ )
		{
			if( e == label.exitEdge )
			{
				continue;		// the arrival edge
			}
			const int other = g.edges[e].otherArea;
			bool onChain = ( other == P || other < 0 || other >= g.numRooms );
			for( int i = index, steps = 0; i != -1 && steps < SND_ROUTE_MAX_HOPS && !onChain; i = st.labels[i].parent, steps++ )
			{
				onChain = ( st.labels[i].area == other );
			}
			if( onChain )
			{
				continue;
			}
			SndRoomFlood_Child( g, parms, e, label.point, label.dirOut, label.lastPoint, label.dist, label.loss, index, label.hops + 1, st );
		}
	}
}

/*
========================
SndRoomFlood_Run

The whole flood from room P, with no range (SndRoomFlood_Begin, then SndRoomFlood_Extend of every label). Returns the
labels made
========================
*/
static inline int SndRoomFlood_Run( const sndRoomFloodGraph_t& g, const sndRoomFloodParms_t& parms, const int P, const sndRoomFloodSeed_t& seed,
									sndRoomFloodState_t& st )
{
	SndRoomFlood_Begin( g, parms, P, seed, st );
	SndRoomFlood_Extend( g, parms, st, 0.0f, true );
	return st.numLabels;
}

/*
========================
SndRoomFlood_Reach

//puncho - PB3r1 (AXPB3C-2): which rooms a flood from P can reach at all, whatever its range: through the openings, at most
maxHops rooms from P (SND_ROUTE_MAX_HOPS less the seed's hops), each room once. reach[r] = 1 + its rooms from P (P 1),
0 unreached; numRooms bytes. By layers of depth, no queue: at most maxHops passes over the rooms' edges. A room this
leaves at 0 gets no label from the flood; the emitters fold its sources into P, as build 148 did with every room
========================
*/
static inline void SndRoomFlood_Reach( const sndRoomFloodGraph_t& g, const int P, const int maxHops, unsigned char* reach )
{
	for( int r = 0; r < g.numRooms; r++ )
	{
		reach[r] = 0;
	}
	if( P < 0 || P >= g.numRooms )
	{
		return;
	}
	reach[P] = 1;
	for( int depth = 1; depth <= maxHops && depth < 255; depth++ )
	{
		for( int r = 0; r < g.numRooms; r++ )
		{
			if( reach[r] != depth )
			{
				continue;
			}
			for( int e = g.roomEdges[2 * r], end = e + g.roomEdges[2 * r + 1]; e < end; e++ )
			{
				const int other = g.edges[e].otherArea;
				if( other >= 0 && other < g.numRooms && reach[other] == 0 )
				{
					reach[other] = ( unsigned char )( depth + 1 );
				}
			}
		}
	}
}

#endif /* !__SND_ROOMFLOOD_H__ */
