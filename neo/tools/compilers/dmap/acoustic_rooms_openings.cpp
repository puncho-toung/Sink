/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013 Robert Beckebans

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

#include <float.h>

#include "acoustic_rooms.h"

// the engine with the acoustic bake, guarded as acoustic_bake.cpp: rbdmap (DMAP) compiles this file and gets nothing
#if !defined( DMAP )
#if defined( USE_STEAMAUDIO_BAKE )

//puncho - PB1r1 (AXPB1P-6): no fused multiply-add in the tracer's or the merges' doubles, on any MSVC target (ARM64,
// /arch:AVX2), so a contraction never moves a hit or a step; GCC and Clang get -ffp-contract=off from CMakeLists.txt
#if defined( _MSC_VER )
	#pragma fp_contract( off )
#endif

#include "acoustic_rooms_local.h"

//puncho - PB3 (D7): the nearest place on segment [a, b] where it meets a triangle, a wall or a door plug alike (either
// bounds an opening), 0 at a and 1 at b; 2 when it meets none. Each triangle once (the stamps), as RoomGrid_Segment
static double RoomGrid_Nearest( roomGrid_t& grid, const double a[3], const double b[3] )
{
	double nearest = 2.0;
	if( grid.numCells <= 0 )
	{
		return nearest;
	}
	if( grid.query == ROOM_QUERY_MAX )
	{
		for( int t = 0; t < grid.numTris; t++ )
		{
			grid.stamp[t] = 0;
		}
		grid.query = 0;
	}
	grid.query++;
	int lo[3], hi[3];
	for( int k = 0; k < 3; k++ )
	{
		lo[k] = RoomGrid_Cell( grid, k, Min( a[k], b[k] ) );
		hi[k] = RoomGrid_Cell( grid, k, Max( a[k], b[k] ) );
	}
	//puncho - PB3r1 (AXPB3P-1): once a hit is found, only the cells of the part [a, the hit] (widened by ROOM_GRID_MARGIN
	// units, far above the doubles' rounding) can hold a nearer one: a nearer hit's point lies on that part and in its
	// triangle's box, so the triangle is listed in a cell of both. The cells past it are skipped; the answer is the same
	int reach[2][3];
	for( int k = 0; k < 3; k++ )
	{
		reach[0][k] = lo[k];
		reach[1][k] = hi[k];
	}
	for( int z = lo[2]; z <= hi[2]; z++ )
	{
		for( int y = lo[1]; y <= hi[1]; y++ )
		{
			for( int x = lo[0]; x <= hi[0]; x++ )
			{
				if( x < reach[0][0] || x > reach[1][0] || y < reach[0][1] || y > reach[1][1] || z < reach[0][2] || z > reach[1][2] )
				{
					continue;
				}
				const int cell = x + grid.dims[0] * ( y + grid.dims[1] * z );
				for( int i = grid.cellFirst[cell]; i < grid.cellFirst[cell + 1]; i++ )
				{
					const int t = grid.cellTris[i];
					if( grid.stamp[t] == grid.query )
					{
						continue;
					}
					grid.stamp[t] = grid.query;
					double along;
					//puncho - NPA: (A1) with skipPlugs a plug bounds nothing
					if( grid.skipPlugs && ( grid.triMats[t].flags & SND_TRI_PLUG ) != 0 )
					{
						continue;
					}
					if( Room_SegmentHitsTri( grid, t, a, b, &along ) && along < nearest )
					{
						nearest = along;
						for( int k = 0; k < 3; k++ )
						{
							const double end = a[k] + nearest * ( b[k] - a[k] );
							reach[0][k] = Max( lo[k], RoomGrid_Cell( grid, k, Min( a[k], end ) - ROOM_GRID_MARGIN ) );
							reach[1][k] = Min( hi[k], RoomGrid_Cell( grid, k, Max( a[k], end ) + ROOM_GRID_MARGIN ) );
						}
					}
				}
			}
		}
	}
	return nearest;
}

//puncho - PB3 (D7): how open a clear link is: its clear segments of the five, every one traced (Room_TraceLink stops
// early); 5 for two probes at one point
//puncho - PB3r1 (AXPB3C-3): clearMask, when given, receives bit s for each clear segment s (0 the centre, then +u, -u,
// +v, -v as Room_TraceLink); all five for two probes at one point
static int Room_ClearSegments( roomGrid_t& grid, const sndMeshProbe_t& from, const sndMeshProbe_t& to, double clearance, int* clearMask = NULL )
{
	double a[3], b[3];
	for( int k = 0; k < 3; k++ )
	{
		a[k] = from.position[k];
		b[k] = to.position[k];
	}
	double u[3], v[3];
	if( clearMask != NULL )
	{
		*clearMask = ( 1 << ROOM_LINK_SEGMENTS ) - 1;
	}
	if( !Room_LinkBundle( a, b, clearance, u, v ) )
	{
		return ROOM_LINK_SEGMENTS;
	}
	if( clearMask != NULL )
	{
		*clearMask = 0;
	}
	int clear = 0;
	for( int s = 0; s < ROOM_LINK_SEGMENTS; s++ )
	{
		const double* offset = ( s == 1 || s == 2 ) ? u : v;
		const double sign = ( s == 0 ) ? 0.0 : ( ( s == 1 || s == 3 ) ? 1.0 : -1.0 );
		double sa[3], sb[3];
		for( int k = 0; k < 3; k++ )
		{
			sa[k] = a[k] + sign * offset[k];
			sb[k] = b[k] + sign * offset[k];
		}
		const bool segmentClear = ( RoomGrid_Segment( grid, sa, sb ) == 0 );
		clear += segmentClear ? 1 : 0;
		if( segmentClear && clearMask != NULL )
		{
			*clearMask |= 1 << s;		//puncho - PB3r1 (AXPB3C-3)
		}
	}
	return clear;
}

/*
===============================================================================

	//puncho start - PB3 (PB-DESIGN D7): the doorways. The clear links between two rooms of one zone (the cross links),
	each pair of rooms' clustered by their midpoints' lattice cells (touching on every axis joins two); per cluster the
	most open link (most clear segments of its five, then nearest the cluster's centroid, then the lowest link) gives
	the plane: its direction as the normal, into the lower room. 16 rays in that plane to the mesh, each stopped at 2 S,
	give the opening; their hits' convex hull, cut to 8 points by dropping the corner that loses least, its winding.
	One record a cluster. A fan at the link's midpoint sees the doorway only when the midpoint lies inside the wall (the
	probes are not placed about walls), so the fan is cast at 63 places along the link, from the midpoint outward, and
	the narrowest is kept: the doorway, where a wall is crossed. A fan square to an oblique link runs out of the doorway
	into both rooms, so each axis within 60 degrees of the link is a plane's normal too. Single threaded, doubles, every
	tie broken by index

===============================================================================
*/

static const int	ROOM_OPENING_PLACES		= 31;		// places each side of the midpoint, 1/64 of the link apart
static const double	ROOM_UNITS_TO_M			= 0.0254;
// the 16 rays' directions in the plane, every 22.5 degrees from u toward v, as literals so every machine has the same bits
static const double	roomFanCos[ROOM_OPENING_RAYS] =
{
	1.0, 0.92387953251128674, 0.70710678118654757, 0.38268343236508984, 0.0, -0.38268343236508984, -0.70710678118654757, -0.92387953251128674,
	-1.0, -0.92387953251128674, -0.70710678118654757, -0.38268343236508984, 0.0, 0.38268343236508984, 0.70710678118654757, 0.92387953251128674
};
static const double	roomFanSin[ROOM_OPENING_RAYS] =
{
	0.0, 0.38268343236508984, 0.70710678118654757, 0.92387953251128674, 1.0, 0.92387953251128674, 0.70710678118654757, 0.38268343236508984,
	0.0, -0.38268343236508984, -0.70710678118654757, -0.92387953251128674, -1.0, -0.92387953251128674, -0.70710678118654757, -0.38268343236508984
};

// a cross link: its two rooms ( roomA < roomB ), its index and its midpoint's lattice cell
//puncho - PB4 (acoustic_openingReach): its two probes ( a < b ) in place of the link's index (a pair two cells apart has
// no link), and reach 1 for a link of the 26 cells, 2 for a pair of the 124 only. By ( roomA, roomB, reach, a, b ): the
// 26-cell links of a pair first, in their links' order as before ( a, b ascending is the links' order)
struct roomCross_t
{
	int32		roomA;
	int32		roomB;
	int32		reach;
	int32		a;
	int32		b;
	int32		cell[3];
	int32		door;		//puncho - NPA r1: Room_OpeningsAll's alone: the door crossing's own door, -1 a clear one (unread elsewhere)
};

class idSortRoomCross : public idSort_Quick< roomCross_t, idSortRoomCross >
{
public:
	int Compare( const roomCross_t& x, const roomCross_t& y ) const
	{
		if( x.roomA != y.roomA )
		{
			return ( x.roomA < y.roomA ) ? -1 : 1;
		}
		if( x.roomB != y.roomB )
		{
			return ( x.roomB < y.roomB ) ? -1 : 1;
		}
		if( x.reach != y.reach )
		{
			return ( x.reach < y.reach ) ? -1 : 1;
		}
		if( x.a != y.a )
		{
			return ( x.a < y.a ) ? -1 : 1;
		}
		if( x.b != y.b )
		{
			return ( x.b < y.b ) ? -1 : 1;
		}
		return 0;
	}
};

// one fan from o in the plane of the unit vectors u, v: each ray's hit as 2D plane coordinates (a ray that meets nothing
// stops at length); returns the star polygon's area, units^2
//puncho - PB3r1 (AXPB3P-1): with stop (an earlier fan's area to beat), the rays stop once the area so far reaches it and
// that partial area is returned: every turn of the star is >= 0 (each hit on its own ray, 22.5 degrees on), and a sum of
// terms >= 0 taken in the same order never falls, so the whole fan could not have been narrower; a fan that is not
// stopped sums the same terms in the same order as before. openRays (AXPB3C-1's log): the rays that met nothing
static double Room_Fan( roomGrid_t& grid, const double o[3], const double u[3], const double v[3], double length, const double* stop,
						double xy[ROOM_OPENING_RAYS][2], int& openRays )
{
	openRays = 0;
	double twice = 0.0;
	for( int r = 0; r < ROOM_OPENING_RAYS; r++ )
	{
		double end[3];
		for( int k = 0; k < 3; k++ )
		{
			end[k] = o[k] + length * ( roomFanCos[r] * u[k] + roomFanSin[r] * v[k] );
		}
		const double nearest = RoomGrid_Nearest( grid, o, end );
		openRays += ( nearest >= 1.0 ) ? 1 : 0;
		const double reach = length * Min( nearest, 1.0 );
		xy[r][0] = reach * roomFanCos[r];
		xy[r][1] = reach * roomFanSin[r];
		if( r > 0 )
		{
			twice += xy[r - 1][0] * xy[r][1] - xy[r][0] * xy[r - 1][1];
			if( stop != NULL && 0.5 * twice >= *stop )
			{
				return 0.5 * twice;
			}
		}
	}
	const int last = ROOM_OPENING_RAYS - 1;
	twice += xy[last][0] * xy[0][1] - xy[0][0] * xy[last][1];
	return 0.5 * twice;
}

// twice the signed area of the turn o, a, b: positive counter-clockwise
static double Room_Turn( const double o[2], const double a[2], const double b[2] )
{
	return ( a[0] - o[0] ) * ( b[1] - o[1] ) - ( a[1] - o[1] ) * ( b[0] - o[0] );
}

/*
==================
Room_Winding

The convex hull of a fan's 16 hits, counter-clockwise from u toward v as the rays go. The hits, in ray order, are a
polygon star-shaped about the fan's origin (each on its own ray), so dropping a reflex corner while one remains leaves
its hull (Graham's scan); points on a side are kept, a repeated point is not. Then cut to SND_OPENING_MAX_POINTS by
dropping, while more remain, the corner whose triangle with its two neighbours is smallest (a point on a side first;
the lowest place on a tie). Its count
==================
*/
static int Room_Winding( const double xy[ROOM_OPENING_RAYS][2], double hull[ROOM_OPENING_RAYS][2] )
{
	int n = 0;
	for( int r = 0; r < ROOM_OPENING_RAYS; r++ )
	{
		if( n == 0 || xy[r][0] != hull[n - 1][0] || xy[r][1] != hull[n - 1][1] )
		{
			hull[n][0] = xy[r][0];
			hull[n][1] = xy[r][1];
			n++;
		}
	}
	if( n > 1 && hull[n - 1][0] == hull[0][0] && hull[n - 1][1] == hull[0][1] )
	{
		n--;
	}
	for( bool dropped = true; dropped && n > 3; )
	{
		dropped = false;
		for( int i = 0; i < n && n > 3; )
		{
			if( Room_Turn( hull[( i + n - 1 ) % n], hull[i], hull[( i + 1 ) % n] ) < 0.0 )
			{
				for( int j = i; j < n - 1; j++ )
				{
					hull[j][0] = hull[j + 1][0];
					hull[j][1] = hull[j + 1][1];
				}
				n--;
				dropped = true;
			}
			else
			{
				i++;
			}
		}
	}
	while( n > SND_OPENING_MAX_POINTS )
	{
		int drop = 0;
		double least = 0.0;
		for( int i = 0; i < n; i++ )
		{
			const double area = Room_Turn( hull[( i + n - 1 ) % n], hull[i], hull[( i + 1 ) % n] );
			if( i == 0 || area < least )
			{
				drop = i;
				least = area;
			}
		}
		for( int i = drop; i < n - 1; i++ )
		{
			hull[i][0] = hull[i + 1][0];
			hull[i][1] = hull[i + 1][1];
		}
		n--;
	}
	return n;		// the caller has proved the fan encloses an area, so its hull has three points not on one line
}

//puncho start - PB3r1 (AXPB3C-1): horizontal normals every 7.5 degrees from +x toward +y, as literals (each quadrant the
// first one's values, cos 30 and sin 60 exactly 0.5) so every machine has the same bits. 7.5 degrees holds the angles a
// mapper turns a wall by (15, 22.5, 30, 45 and their sums) exactly
static const int	ROOM_OPENING_HEADINGS	= 48;
static const double	roomHeadingCos[ROOM_OPENING_HEADINGS] =
{
	1.0, 0.99144486137381038, 0.96592582628906831, 0.92387953251128674, 0.86602540378443871, 0.79335334029123517, 0.70710678118654757, 0.60876142900872066,
	0.5, 0.38268343236508978, 0.25881904510252074, 0.13052619222005157, 0.0, -0.13052619222005157, -0.25881904510252074, -0.38268343236508978,
	-0.5, -0.60876142900872066, -0.70710678118654757, -0.79335334029123517, -0.86602540378443871, -0.92387953251128674, -0.96592582628906831, -0.99144486137381038,
	-1.0, -0.99144486137381038, -0.96592582628906831, -0.92387953251128674, -0.86602540378443871, -0.79335334029123517, -0.70710678118654757, -0.60876142900872066,
	-0.5, -0.38268343236508978, -0.25881904510252074, -0.13052619222005157, 0.0, 0.13052619222005157, 0.25881904510252074, 0.38268343236508978,
	0.5, 0.60876142900872066, 0.70710678118654757, 0.79335334029123517, 0.86602540378443871, 0.92387953251128674, 0.96592582628906831, 0.99144486137381038
};
static const double	roomHeadingSin[ROOM_OPENING_HEADINGS] =
{
	0.0, 0.13052619222005157, 0.25881904510252074, 0.38268343236508978, 0.5, 0.60876142900872066, 0.70710678118654757, 0.79335334029123517,
	0.86602540378443871, 0.92387953251128674, 0.96592582628906831, 0.99144486137381038, 1.0, 0.99144486137381038, 0.96592582628906831, 0.92387953251128674,
	0.86602540378443871, 0.79335334029123517, 0.70710678118654757, 0.60876142900872066, 0.5, 0.38268343236508978, 0.25881904510252074, 0.13052619222005157,
	0.0, -0.13052619222005157, -0.25881904510252074, -0.38268343236508978, -0.5, -0.60876142900872066, -0.70710678118654757, -0.79335334029123517,
	-0.86602540378443871, -0.92387953251128674, -0.96592582628906831, -0.99144486137381038, -1.0, -0.99144486137381038, -0.96592582628906831, -0.92387953251128674,
	-0.86602540378443871, -0.79335334029123517, -0.70710678118654757, -0.60876142900872066, -0.5, -0.38268343236508978, -0.25881904510252074, -0.13052619222005157
};
static const int	ROOM_OPENING_NORMALS	= 4 + ROOM_OPENING_HEADINGS;
//puncho end

/*
==================
Room_MeasureOpening

D7 for one cluster: members its cross entries, ascending. False when the fan gives no winding of 3 points enclosing an
area (nothing written)
//puncho - PB3r1 (AXPB3C-1): a wall turned off the axes is crossed square by none of the link's and the axes' planes, so
the horizontal normals every 7.5 degrees within 60 degrees of the link are tried too, after those (a tie keeps the
earlier); the narrowest fan wins as before. (AXPB3C-3): the fans start on a clear segment of the chosen link, the centre
when it is clear (as before), else the first clear one of +u, -u, +v, -v: a fan inside a post measured the post.
openRays: the winning fan's rays that met nothing within 2 S
==================
*/
static bool Room_MeasureOpening( const acousticRoomsInput_t& in, const acousticRooms_t& out, roomGrid_t& grid, const roomCross_t* cross,
								 const int* members, int count, sndBakeOpening_t& opening, int& openRays )
{
	openRays = 0;
	// the centroid of the links' midpoints, then the most open link nearest it
	double centroid[3] = { 0.0, 0.0, 0.0 };
	for( int m = 0; m < count; m++ )
	{
		const roomCross_t& c = cross[members[m]];
		for( int k = 0; k < 3; k++ )
		{
			centroid[k] += 0.5 * ( ( double )in.probes[c.a].position[k] + ( double )in.probes[c.b].position[k] );
		}
	}
	for( int k = 0; k < 3; k++ )
	{
		centroid[k] /= ( double )count;
	}
	int best = -1;
	int bestClear = -1;
	int bestMask = 0;
	double bestDistSqr = 0.0;
	for( int m = 0; m < count; m++ )
	{
		const roomCross_t& c = cross[members[m]];
		int mask = 0;
		const int clear = Room_ClearSegments( grid, in.probes[c.a], in.probes[c.b], ( double )in.clearance, &mask );
		double distSqr = 0.0;
		for( int k = 0; k < 3; k++ )
		{
			const double d = 0.5 * ( ( double )in.probes[c.a].position[k] + ( double )in.probes[c.b].position[k] ) - centroid[k];
			distSqr += d * d;
		}
		if( best == -1 || clear > bestClear || ( clear == bestClear && distSqr < bestDistSqr ) )
		{
			best = members[m];
			bestClear = clear;
			bestMask = mask;
			bestDistSqr = distSqr;
		}
	}

	// the plane's normal: the link from its roomB probe to its roomA probe (into roomA), as D7 says; and each axis within
	// 60 degrees of it, signed into roomA. A link across a doorway is often oblique (the probes sit on a lattice, the
	// doorway anywhere), and a fan square to it runs out of the doorway into both rooms; a wall square to an axis is cut
	// square by that axis's plane. The narrowest fan of them all is the doorway
	const roomCross_t& chosen = cross[best];
	const int probeA = ( out.probeRoom[chosen.a] == chosen.roomA ) ? chosen.a : chosen.b;
	const int probeB = ( probeA == chosen.a ) ? chosen.b : chosen.a;
	double pa[3], pb[3];
	for( int k = 0; k < 3; k++ )
	{
		pa[k] = in.probes[probeA].position[k];
		pb[k] = in.probes[probeB].position[k];
	}
	double normals[ROOM_OPENING_NORMALS][3];
	double along[3] = { pa[0] - pb[0], pa[1] - pb[1], pa[2] - pb[2] };
	const double alongLength = sqrt( along[0] * along[0] + along[1] * along[1] + along[2] * along[2] );
	if( !( alongLength > 0.0 ) )
	{
		return false;		// two probes at one point: no plane
	}
	for( int k = 0; k < 3; k++ )
	{
		normals[0][k] = along[k] / alongLength;
	}
	int numNormals = 1;
	for( int axis = 0; axis < 3; axis++ )
	{
		if( fabs( normals[0][axis] ) >= 0.5 && fabs( normals[0][axis] ) < 1.0 )
		{
			normals[numNormals][0] = normals[numNormals][1] = normals[numNormals][2] = 0.0;
			normals[numNormals][axis] = ( normals[0][axis] > 0.0 ) ? 1.0 : -1.0;
			numNormals++;
		}
	}
	//puncho - PB3r1 (AXPB3C-1): the horizontal headings within 60 degrees of the link (into roomA), the axes left out
	// (they are the rule above's)
	for( int h = 0; h < ROOM_OPENING_HEADINGS; h++ )
	{
		if( ( h % 12 ) != 0 && normals[0][0] * roomHeadingCos[h] + normals[0][1] * roomHeadingSin[h] >= 0.5 )
		{
			normals[numNormals][0] = roomHeadingCos[h];
			normals[numNormals][1] = roomHeadingSin[h];
			normals[numNormals][2] = 0.0;
			numNormals++;
		}
	}

	//puncho - PB3r1 (AXPB3C-3): the line the fans start on, the chosen link's first clear segment (a clear link has three)
	double shift[3] = { 0.0, 0.0, 0.0 };
	if( ( bestMask & 1 ) == 0 )
	{
		double bu[3], bv[3];
		double la[3], lb[3];
		for( int k = 0; k < 3; k++ )
		{
			la[k] = in.probes[chosen.a].position[k];
			lb[k] = in.probes[chosen.b].position[k];
		}
		if( Room_LinkBundle( la, lb, ( double )in.clearance, bu, bv ) )
		{
			for( int s = 1; s < ROOM_LINK_SEGMENTS; s++ )
			{
				if( ( bestMask & ( 1 << s ) ) != 0 )
				{
					const double* offset = ( s == 1 || s == 2 ) ? bu : bv;
					const double sign = ( s == 1 || s == 3 ) ? 1.0 : -1.0;
					for( int k = 0; k < 3; k++ )
					{
						shift[k] = sign * offset[k];
					}
					break;
				}
			}
		}
	}
	const bool shifted = ( bestMask & 1 ) == 0;

	// the narrowest fan: each normal in turn, each at 63 places along the link, the midpoint first, then 1/64 of the link
	// further each side, + first; a tie keeps the earlier
	const double origin[3] = { 0.0, 0.0, 0.0 };
	const double length = 2.0 * ( double )in.spacing[0];
	double bestXY[ROOM_OPENING_RAYS][2] = {};
	double bestOrigin[3] = { 0.0, 0.0, 0.0 };
	double bestArea = 0.0;
	double u[3] = { 0.0, 0.0, 0.0 };
	double v[3] = { 0.0, 0.0, 0.0 };
	double normal[3] = { 0.0, 0.0, 0.0 };
	bool found = false;
	//puncho start - PB4r1 (AXPB4P-2): the same fans in two passes, every 8th place (the midpoint, 8, 16 and 24 steps each side)
	// under every normal first, then the rest, so a narrow fan near the wall's own heading bounds the early stop (AXPB3P-1)
	// from the start. The winner is the one the single pass took, bit for bit: the least area, and of equal areas the first
	// in the single pass's order (key: normal, then place). A fan that beats the best is never stopped (its partial areas
	// stay under its whole one); one stopped at an area equal to the best and earlier by key is cast again whole, and taken
	// if its whole area is still that best
	int bestKey = 0;
	for( int pass = 0; pass < 2; pass++ )
	{
		for( int n = 0; n < numNormals; n++ )
		{
			double fanU[3], fanV[3];
			if( !Room_LinkBundle( origin, normals[n], 1.0, fanU, fanV ) )
			{
				continue;
			}
			for( int place = 0; place <= 2 * ROOM_OPENING_PLACES; place++ )
			{
				const int step = ( place + 1 ) / 2;
				if( ( ( step % 8 ) == 0 ) != ( pass == 0 ) )
				{
					continue;
				}
				const int key = n * ( 2 * ROOM_OPENING_PLACES + 1 ) + place;
				const double t = 0.5 + ( ( place % 2 == 1 ) ? 1.0 : -1.0 ) * ( double )step / 64.0;
				double o[3];
				for( int k = 0; k < 3; k++ )
				{
					o[k] = pb[k] + t * ( pa[k] - pb[k] );
					if( shifted )
					{
						o[k] += shift[k];
					}
				}
				double xy[ROOM_OPENING_RAYS][2];
				int fanOpen = 0;
				double area = Room_Fan( grid, o, fanU, fanV, length, found ? &bestArea : NULL, xy, fanOpen );	//puncho - PB3r1 (AXPB3P-1)
				if( found && area == bestArea && key < bestKey )
				{
					area = Room_Fan( grid, o, fanU, fanV, length, NULL, xy, fanOpen );	// perhaps stopped: the whole fan
				}
				if( !found || area < bestArea || ( area == bestArea && key < bestKey ) )
				{
					found = true;
					bestArea = area;
					bestKey = key;
					openRays = fanOpen;
					memcpy( bestXY, xy, sizeof( bestXY ) );
					memcpy( bestOrigin, o, sizeof( bestOrigin ) );
					memcpy( u, fanU, sizeof( u ) );
					memcpy( v, fanV, sizeof( v ) );
					memcpy( normal, normals[n], sizeof( normal ) );
				}
			}
		}
	}
	//puncho end
	if( !found || !( bestArea > 0.0 ) )
	{
		return false;
	}

	// the measured area's centroid, then the winding, stored clockwise seen from the normal's side (idWinding's order)
	double cx = 0.0;
	double cy = 0.0;
	for( int r = 0; r < ROOM_OPENING_RAYS; r++ )
	{
		const int s = ( r + 1 ) % ROOM_OPENING_RAYS;
		const double turn = bestXY[r][0] * bestXY[s][1] - bestXY[s][0] * bestXY[r][1];
		cx += ( bestXY[r][0] + bestXY[s][0] ) * turn;
		cy += ( bestXY[r][1] + bestXY[s][1] ) * turn;
	}
	cx /= 6.0 * bestArea;
	cy /= 6.0 * bestArea;
	double hull[ROOM_OPENING_RAYS][2];
	const int numPoints = Room_Winding( bestXY, hull );
	if( numPoints < 3 )
	{
		return false;
	}
	memset( &opening, 0, sizeof( opening ) );
	opening.roomA = chosen.roomA;
	opening.roomB = chosen.roomB;
	opening.numPoints = numPoints;
	opening.areaM2 = ( float )( bestArea * ROOM_UNITS_TO_M * ROOM_UNITS_TO_M );
	for( int k = 0; k < 3; k++ )
	{
		opening.centre[k] = ( float )( bestOrigin[k] + cx * u[k] + cy * v[k] );
		opening.normal[k] = ( float )normal[k];
	}
	for( int i = 0; i < numPoints; i++ )
	{
		const double* p = hull[numPoints - 1 - i];
		for( int k = 0; k < 3; k++ )
		{
			opening.points[i][k] = ( float )( bestOrigin[k] + p[0] * u[k] + p[1] * v[k] );
		}
	}
	// the door whose portal joins the two probes' areas, the lowest; -1 inside one area or with none
	opening.door = -1;
	const int areaA = in.probes[probeA].area;
	const int areaB = in.probes[probeB].area;
	for( int d = 0; d < in.numDoors && in.doors != NULL && areaA != areaB && opening.door == -1; d++ )
	{
		const sndMeshDoor_t& door = in.doors[d];
		if( ( door.area0 == areaA && door.area1 == areaB ) || ( door.area0 == areaB && door.area1 == areaA ) )
		{
			opening.door = d;
		}
	}
	return opening.areaM2 > 0.0f;
}

//puncho start - PB4r1 (AXPB4C-1): true when a cell the centre segment from probe p to probe q passes through, other than
// their own two, holds a probe of a third room (any area, any zone). The pair then spans a room between its two, a
// corridor or a vestibule one cell wide, and the segment through that room's air would make a phantom opening past it
// (the room flood would route the far room straight from the near one). A wall a cell thick holds no probe, so the
// doorway reach 2 is for is kept. The cells by a walk along the segment (Amanatides and Woo) in doubles from p's cell,
// at most as many steps as the two cells lie apart (6 for reach 2); a tie steps the lowest axis first
static bool Room_ReachSpansRoom( const acousticRoomsInput_t& in, const roomCell_t* sorted, const roomCell_t* byProbe, int numProbes,
								 const int32* probeRoom, int p, int q )
{
	int32 cell[3];
	int step[3];
	double tMax[3], tDelta[3];
	int steps = 0;
	for( int k = 0; k < 3; k++ )
	{
		const double a = in.probes[p].position[k];
		const double d = ( double )in.probes[q].position[k] - a;
		const double size = in.spacing[k];
		cell[k] = byProbe[p].cell[k];
		step[k] = ( d > 0.0 ) ? 1 : ( ( d < 0.0 ) ? -1 : 0 );
		tMax[k] = ( step[k] == 0 ) ? DBL_MAX : ( ( ( double )cell[k] + ( ( step[k] > 0 ) ? 1.0 : 0.0 ) ) * size - a ) / d;
		tDelta[k] = ( step[k] == 0 ) ? DBL_MAX : size / fabs( d );
		const int64 apart = ( int64 )byProbe[q].cell[k] - byProbe[p].cell[k];
		steps += ( int )( ( apart < 0 ) ? -apart : apart );
	}
	for( int s = 0; s < steps; s++ )
	{
		const int axis = ( tMax[0] <= tMax[1] && tMax[0] <= tMax[2] ) ? 0 : ( ( tMax[1] <= tMax[2] ) ? 1 : 2 );
		if( step[axis] == 0 )
		{
			break;		// every axis left is level: the walk has met the segment's end
		}
		cell[axis] += step[axis];
		tMax[axis] += tDelta[axis];
		if( Room_CompareCell( cell, byProbe[q].cell ) == 0 )
		{
			break;
		}
		for( int i = Room_LowerBound( sorted, numProbes, cell ); i < numProbes && Room_CompareCell( sorted[i].cell, cell ) == 0; i++ )
		{
			const int32 room = probeRoom[sorted[i].probe];
			if( room != probeRoom[p] && room != probeRoom[q] )
			{
				return true;
			}
		}
	}
	return false;
}
//puncho end

//puncho start - PB4 (acoustic_openingReach 2): the pairs of probes two cells apart (their cells within 2 on every axis,
// not within 1 on all: the 124 cells but the 26), one zone, two rooms, any area, p < q, ascending p then cell (z, y, x)
// then the cell's probes; cross NULL counts them only. A wall a cell or more thick between two rooms leaves no probe
// within a cell of the other side, so its doorway had no link to be measured from
//puncho - PB4r1 (AXPB4C-1): a pair spanning a third room's probe (Room_ReachSpansRoom) is left out; spans, when not NULL,
// counts those
//puncho - NPA: (A1, AXNPR-C-2) anyZone true: the two probes may lie in any zones (A1's pairs across zones and through doors,
// which the caller keeps by their trace); false is the in-zone rule above
static int64 Room_ReachPairs( const acousticRoomsInput_t& in, const roomCell_t* sorted, const roomCell_t* byProbe, int numProbes, const int* zone,
							  const int32* probeRoom, roomCross_t* cross, int64* spans, bool anyZone = false )
{
	int64 num = 0;
	for( int p = 0; p < numProbes; p++ )
	{
		for( int dz = -2; dz <= 2; dz++ )
		{
			for( int dy = -2; dy <= 2; dy++ )
			{
				for( int dx = -2; dx <= 2; dx++ )
				{
					if( dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1 && dz >= -1 && dz <= 1 )
					{
						continue;		// the 26 cells and its own: the links'
					}
					const int32 cell[3] = { byProbe[p].cell[0] + dx, byProbe[p].cell[1] + dy, byProbe[p].cell[2] + dz };
					for( int i = Room_LowerBound( sorted, numProbes, cell ); i < numProbes && Room_CompareCell( sorted[i].cell, cell ) == 0; i++ )
					{
						const int q = sorted[i].probe;
						if( q <= p || ( !anyZone && zone[q] != zone[p] ) || probeRoom[q] == probeRoom[p] )	//puncho - NPA: anyZone
						{
							continue;
						}
						if( Room_ReachSpansRoom( in, sorted, byProbe, numProbes, probeRoom, p, q ) )	//puncho - PB4r1 (AXPB4C-1)
						{
							if( spans != NULL )
							{
								( *spans )++;
							}
							continue;
						}
						if( cross != NULL )
						{
							cross[num].roomA = Min( probeRoom[p], probeRoom[q] );
							cross[num].roomB = Max( probeRoom[p], probeRoom[q] );
							cross[num].reach = 2;
							cross[num].a = p;
							cross[num].b = q;
						}
						num++;
					}
				}
			}
		}
	}
	return num;
}
//puncho end

/*
==================
Room_Openings

Step (8), after the ids: the cross links, sorted by ( roomA, roomB, link ); a grid over them that holds every fan; per
pair of rooms its clusters, each in the order of its lowest link, measured. Fills out.openings and its counts
//puncho - PB4 (acoustic_openingReach 2): and the pairs two cells apart (Room_ReachPairs), traced as links are (the five
segments, the slit rule) on the same grid, the clear ones kept. They cluster among themselves, after the pair's link
clusters; a cluster of them that touches a link of the pair (the doorway is measured already) is dropped, so every
opening of reach 1 is the one it was and only a doorway no link crossed is added. The rooms are never touched
==================
*/
void Room_Openings( const acousticRoomsInput_t& in, const sndRoomLimits_t& limits, const int* zone, acousticRooms_t& out )
{
	int numLinkCross = 0;
	for( int i = 0; i < out.numLinks; i++ )
	{
		const acousticLink_t& link = out.links[i];
		numLinkCross += ( link.type == ACOUSTIC_LINK_CLEAR && zone[link.a] == zone[link.b] && out.probeRoom[link.a] != out.probeRoom[link.b] ) ? 1 : 0;
	}
	out.numCrossLinks = numLinkCross;

	//puncho start - PB4: the pairs two cells apart, counted (int64; none past ROOM_MAX_COUNT, as the links refuse) then made
	const int cellProbes = ( limits.openingReach >= 2 && out.numRooms > 1 ) ? Max( in.numProbes, 0 ) : 0;
	idTempArray<roomCell_t> byProbe( ( unsigned int )Max( cellProbes, 1 ) );
	idTempArray<roomCell_t> sorted( ( unsigned int )Max( cellProbes, 1 ) );
	for( int p = 0; p < cellProbes; p++ )
	{
		for( int k = 0; k < 3; k++ )
		{
			byProbe[p].cell[k] = ( int32 )floorf( in.probes[p].position[k] / in.spacing[k] );
		}
		byProbe[p].probe = p;
		sorted[p] = byProbe[p];
	}
	idSortRoomCell().Sort( sorted.Ptr(), ( unsigned int )cellProbes );
	int64 reachSpans = 0;	//puncho - PB4r1 (AXPB4C-1): the pairs left out across a third room, counted on this pass only
	const int64 reachCount = ( cellProbes > 0 ) ? Room_ReachPairs( in, sorted.Ptr(), byProbe.Ptr(), cellProbes, zone, out.probeRoom, NULL, &reachSpans ) : 0;
	const int numReach = ( reachCount <= ROOM_MAX_COUNT ) ? ( int )reachCount : 0;
	out.numReachPairs = numReach;
	out.numReachSpans = ( int )( ( reachSpans <= ROOM_MAX_COUNT ) ? reachSpans : ROOM_MAX_COUNT );
	if( numLinkCross + numReach == 0 )
	{
		return;
	}
	//puncho end
	idTempArray<roomCross_t> cross( ( unsigned int )( numLinkCross + numReach ) );
	double boxMins[3], boxMaxs[3];
	int n = 0;
	for( int i = 0; i < out.numLinks; i++ )
	{
		const acousticLink_t& link = out.links[i];
		if( link.type != ACOUSTIC_LINK_CLEAR || zone[link.a] != zone[link.b] || out.probeRoom[link.a] == out.probeRoom[link.b] )
		{
			continue;
		}
		roomCross_t& c = cross[n];
		c.roomA = Min( out.probeRoom[link.a], out.probeRoom[link.b] );
		c.roomB = Max( out.probeRoom[link.a], out.probeRoom[link.b] );
		c.reach = 1;
		c.a = link.a;
		c.b = link.b;
		n++;
	}
	if( numReach > 0 )
	{
		Room_ReachPairs( in, sorted.Ptr(), byProbe.Ptr(), cellProbes, zone, out.probeRoom, cross.Ptr() + n, NULL );	//puncho - PB4
		n += numReach;
	}
	// the box of every candidate's probes; the midpoints' cells
	for( int i = 0; i < n; i++ )
	{
		roomCross_t& c = cross[i];
		for( int k = 0; k < 3; k++ )
		{
			const double a = in.probes[c.a].position[k];
			const double b = in.probes[c.b].position[k];
			c.cell[k] = ( int32 )floor( 0.5 * ( a + b ) / ( double )in.spacing[k] );
			boxMins[k] = ( i == 0 ) ? Min( a, b ) : Min( boxMins[k], Min( a, b ) );
			boxMaxs[k] = ( i == 0 ) ? Max( a, b ) : Max( boxMaxs[k], Max( a, b ) );
		}
	}

	// every fan's origin lies on a cross link and its rays reach 2 S; the five segments reach C round the probes
	//puncho - PB3r1 (AXPB3C-3): a fan's origin may lie C off the link (a clear offset segment): 2 S and C both
	const double widen = 2.0 * ( double )in.spacing[0] + ( double )in.clearance + ROOM_GRID_MARGIN;
	for( int k = 0; k < 3; k++ )
	{
		boxMins[k] -= widen;
		boxMaxs[k] += widen;
	}
	roomGrid_t grid;
	RoomGrid_Plan( in, boxMins, boxMaxs, grid );
	idTempArray<int> cellFirst( ( unsigned int )grid.numCells + 1 );
	idTempArray<int> cellTris( ( unsigned int )Max( grid.numEntries, 1 ) );
	idTempArray<int> stamp( ( unsigned int )Max( grid.numTris, 1 ) );
	RoomGrid_Fill( grid, cellFirst.Ptr(), cellTris.Ptr(), stamp.Ptr() );

	//puncho - PB4: the pairs two cells apart traced as links (Room_TraceLink: the bundle, the slit rule), the clear kept
	int numCross = numLinkCross;
	for( int i = numLinkCross; i < n; i++ )
	{
		if( Room_TraceLink( grid, in.probes[cross[i].a], in.probes[cross[i].b], ( double )in.clearance ) == ACOUSTIC_LINK_CLEAR )
		{
			cross[numCross++] = cross[i];
		}
	}
	out.numReachClear = numCross - numLinkCross;
	if( numCross == 0 )
	{
		return;
	}
	idSortRoomCross().Sort( cross.Ptr(), ( unsigned int )numCross );

	const int capacity = Min( numCross, ( int )SND_OPENINGS_MAX_MAP );
	out.openings = ( sndBakeOpening_t* )Mem_ClearedAlloc( ( size_t )capacity * sizeof( sndBakeOpening_t ), TAG_TOOLS );
	out.openingOpenRays = ( int* )Mem_ClearedAlloc( ( size_t )capacity * sizeof( int ), TAG_TOOLS );	//puncho - PB3r1 (AXPB3C-1)
	idTempArray<int> parent( ( unsigned int )numCross );
	idTempArray<int> members( ( unsigned int )numCross );
	for( int first = 0; first < numCross; )
	{
		int end = first;
		while( end < numCross && cross[end].roomA == cross[first].roomA && cross[end].roomB == cross[first].roomB )
		{
			end++;
		}
		// the pair's clusters: links whose midpoints' cells touch on every axis join, the lower index the root
		//puncho - PB4: within one reach: the links' clusters are build 149's, the pairs two cells apart cluster apart
		for( int i = first; i < end; i++ )
		{
			parent[i] = i;
		}
		for( int i = first; i < end; i++ )
		{
			for( int j = i + 1; j < end; j++ )
			{
				bool touch = cross[i].reach == cross[j].reach;
				for( int k = 0; k < 3; k++ )
				{
					const int64 apart = ( int64 )cross[i].cell[k] - cross[j].cell[k];
					touch = touch && apart >= -1 && apart <= 1;
				}
				if( !touch )
				{
					continue;
				}
				const int rootI = Room_Find( parent.Ptr(), i );
				const int rootJ = Room_Find( parent.Ptr(), j );
				parent[Max( rootI, rootJ )] = Min( rootI, rootJ );
			}
		}
		for( int root = first; root < end; root++ )
		{
			if( Room_Find( parent.Ptr(), root ) != root )
			{
				continue;
			}
			int count = 0;
			bool measured = false;		//puncho - PB4: a cluster two cells apart touching a link of the pair
			for( int j = root; j < end; j++ )
			{
				if( Room_Find( parent.Ptr(), j ) == root )
				{
					members[count++] = j;
					for( int i = first; i < end && cross[j].reach == 2 && !measured; i++ )
					{
						bool touch = cross[i].reach == 1;
						for( int k = 0; k < 3; k++ )
						{
							const int64 apart = ( int64 )cross[i].cell[k] - cross[j].cell[k];
							touch = touch && apart >= -1 && apart <= 1;
						}
						measured = touch;
					}
				}
			}
			if( measured )
			{
				out.numReachDropped++;
				continue;
			}
			out.numClusters++;
			if( out.numOpenings >= capacity )
			{
				out.numCutOpenings++;
				continue;
			}
			if( Room_MeasureOpening( in, out, grid, cross.Ptr(), members.Ptr(), count, out.openings[out.numOpenings], out.openingOpenRays[out.numOpenings] ) )
			{
				out.numReachOpenings += ( cross[root].reach == 2 ) ? 1 : 0;
				out.numOpenings++;
			}
			else
			{
				out.numFlatOpenings++;
			}
		}
		first = end;
	}
}
//puncho end

//puncho start - NPA: (NP-DESIGN r1 A1, AXNPR-C-2)
//puncho start - NPA r1: (AXNPA-O-2, -O-3, -C-2, -N-5; stage B's d8) Room_OpeningsAll's doors and places
static const double	ROOM_DOOR_SIDE_CELLS	= 4.0;	// Room_DoorOpening's probes: within 4 S of the plug's points' mean
static const double	ROOM_DUP_DOT			= 0.9;	// Room_SameDoorway: normals within about 25 degrees, either way round,
static const double	ROOM_DUP_PLANE			= 0.5;	// each centre within S / 2 of the other's plane, the centres within S

// true when box (its mins, then its maxs) meets segment [a, b]'s box widened by the clearance and the margin: the five
// segments of its bundle lie inside that
static bool Room_BoxMeetsBundle( const double* box, const double a[3], const double b[3], const double clearance )
{
	for( int k = 0; k < 3; k++ )
	{
		if( Max( a[k], b[k] ) + clearance + ROOM_GRID_MARGIN < box[k] || Min( a[k], b[k] ) - clearance - ROOM_GRID_MARGIN > box[3 + k] )
		{
			return false;
		}
	}
	return true;
}

// the door a door crossing goes through: of the doors whose plug box meets its bundle, the one whose plug triangles the
// most of its five segments hit (Room_TraceLink's bundle), the lowest on a tie; -1 when none is hit
static int Room_CrossDoor( const acousticRoomsInput_t& in, const roomGrid_t& grid, const double* plugBox, const int numDoors, const sndMeshProbe_t& from,
						   const sndMeshProbe_t& to )
{
	double a[3], b[3];
	for( int k = 0; k < 3; k++ )
	{
		a[k] = from.position[k];
		b[k] = to.position[k];
	}
	double u[3], v[3];
	if( !Room_LinkBundle( a, b, ( double )in.clearance, u, v ) )
	{
		return -1;
	}
	int best = -1;
	int bestHits = 0;
	for( int d = 0; d < numDoors; d++ )
	{
		if( !Room_BoxMeetsBundle( plugBox + 6 * d, a, b, ( double )in.clearance ) )
		{
			continue;
		}
		const sndMeshDoor_t& door = in.doors[d];
		int hits = 0;
		for( int s = 0; s < ROOM_LINK_SEGMENTS; s++ )
		{
			const double* offset = ( s == 1 || s == 2 ) ? u : v;
			const double sign = ( s == 0 ) ? 0.0 : ( ( s == 1 || s == 3 ) ? 1.0 : -1.0 );
			double sa[3], sb[3];
			for( int k = 0; k < 3; k++ )
			{
				sa[k] = a[k] + sign * offset[k];
				sb[k] = b[k] + sign * offset[k];
			}
			for( int t = Max( door.firstPlugTri, 0 ); t < door.firstPlugTri + door.plugTriCount && t < in.numTris; t++ )
			{
				if( Room_SegmentHitsTri( grid, t, sa, sb, NULL ) )
				{
					hits++;
					break;
				}
			}
		}
		if( hits > bestHits )
		{
			best = d;
			bestHits = hits;
		}
	}
	return best;
}

static const double	ROOM_DUP_SEEN			= 0.25;	// Room_SameDoorway's two far rooms: the nearer seen probe decides past S / 4

// the distance from q to the nearest probe of room within reach whose segment to q is clear in the grid (the caller's: plugs as
// air, as the game's trace sees no door plug); DBL_MAX with none
static double Room_NearestSeen( const acousticRoomsInput_t& in, const acousticRooms_t& out, roomGrid_t& grid, const double q[3], const int room, const double reach )
{
	double best = DBL_MAX;
	for( int p = 0; p < in.numProbes; p++ )
	{
		if( out.probeRoom[p] != room )
		{
			continue;
		}
		double position[3];
		double distSqr = 0.0;
		for( int k = 0; k < 3; k++ )
		{
			position[k] = in.probes[p].position[k];
			distSqr += ( position[k] - q[k] ) * ( position[k] - q[k] );
		}
		const double dist = sqrt( distSqr );
		if( dist > reach || dist >= best )
		{
			continue;
		}
		if( RoomGrid_Segment( grid, q, position ) == 0 )
		{
			best = dist;
		}
	}
	return best;
}

// of two openings at one place (Room_SameDoorway, or naming one door), whether the first stays. Two rooms past one doorway from
// a room they share (stage B's d8: a listener stepping through is placed in one of them, by the probe he sees nearest): from 32
// units past the doorway, the room whose nearest probe in sight (Room_NearestSeen) is nearer by more than ROOM_DUP_SEEN S keeps
// its opening; within that the mesh cannot tell what the game's collision will show him, and the room of fewer probes keeps it
// (the part of the far side the doorway is cut into; the larger room is reached through its own openings). Else, and of equal
// rooms, the more crossed (weights), then the larger, then the first
static bool Room_KeepFirst( const acousticRoomsInput_t& in, acousticRooms_t& out, roomGrid_t& grid, const sndBakeOpening_t& x, const sndBakeOpening_t& y,
							const int weightX, const int weightY, const double spacing )
{
	bool keepX = weightX > weightY || ( weightX == weightY && x.areaM2 >= y.areaM2 );
	const bool sameRooms = ( x.roomA == y.roomA && x.roomB == y.roomB );
	const int shared = sameRooms ? -1 : ( ( x.roomA == y.roomA || x.roomA == y.roomB ) ? x.roomA : ( ( x.roomB == y.roomA || x.roomB == y.roomB ) ? x.roomB : -1 ) );
	const int otherX = ( shared == -1 ) ? -1 : ( ( x.roomA == shared ) ? x.roomB : x.roomA );
	const int otherY = ( shared == -1 ) ? -1 : ( ( y.roomA == shared ) ? y.roomB : y.roomA );
	if( shared == -1 || otherX == otherY )
	{
		return keepX;
	}
	const double farSide = ( x.roomA == shared ) ? -1.0 : 1.0;		// x's normal points into its roomA
	double q[3];
	for( int k = 0; k < 3; k++ )
	{
		q[k] = 0.5 * ( ( double )x.centre[k] + ( double )y.centre[k] ) + farSide * 32.0 * ( double )x.normal[k];
	}
	const double seenX = Room_NearestSeen( in, out, grid, q, otherX, 2.0 * spacing );
	const double seenY = Room_NearestSeen( in, out, grid, q, otherY, 2.0 * spacing );
	if( ( seenX < DBL_MAX || seenY < DBL_MAX ) && fabs( Min( seenX, 4.0 * spacing ) - Min( seenY, 4.0 * spacing ) ) > ROOM_DUP_SEEN * spacing )
	{
		out.numAllDupBySeen++;
		return seenX < seenY;
	}
	int countX = 0;
	int countY = 0;
	for( int p = 0; p < in.numProbes; p++ )
	{
		countX += ( out.probeRoom[p] == otherX ) ? 1 : 0;
		countY += ( out.probeRoom[p] == otherY ) ? 1 : 0;
	}
	if( countX != countY )
	{
		out.numAllDupBySize++;
		keepX = ( countX < countY );
	}
	return keepX;
}

// true when two openings are one doorway's: a room in common, normals within ROOM_DUP_DOT of one line, the centres within S
// and each within ROOM_DUP_PLANE S of the other's plane
static bool Room_SameDoorway( const sndBakeOpening_t& x, const sndBakeOpening_t& y, const double spacing )
{
	if( x.roomA != y.roomA && x.roomA != y.roomB && x.roomB != y.roomA && x.roomB != y.roomB )
	{
		return false;
	}
	double apartSqr = 0.0;
	double dot = 0.0;
	double alongX = 0.0;
	double alongY = 0.0;
	for( int k = 0; k < 3; k++ )
	{
		const double apart = ( double )y.centre[k] - ( double )x.centre[k];
		apartSqr += apart * apart;
		dot += ( double )x.normal[k] * ( double )y.normal[k];
		alongX += apart * ( double )x.normal[k];
		alongY += apart * ( double )y.normal[k];
	}
	return apartSqr <= spacing * spacing && fabs( dot ) >= ROOM_DUP_DOT && fabs( alongX ) <= ROOM_DUP_PLANE * spacing && fabs( alongY ) <= ROOM_DUP_PLANE * spacing;
}

/*
==================
Room_DoorOpening

Door d's opening from its own plug triangles: their plane (the largest triangle's normal; every triangle's, by area, turned
to agree with it and summed), the rooms of the nearest probe on each side within ROOM_DOOR_SIDE_CELLS S of the points' mean
whose segment to that mean is clear (the caller's grid with skipPlugs: a plug is air), the normal into the lower room; the
winding the convex hull of the points in that plane (Andrew's monotone chain, counter-clockwise from u toward v as an
opening's fan takes them from its normal), cut to SND_OPENING_MAX_POINTS as Room_Winding cuts, stored as Room_MeasureOpening
stores; its area and centroid. 0 with opening filled; 1 no plane or no area, 2 no such probe on a side, 3 one room both sides
==================
*/
static int Room_DoorOpening( const acousticRoomsInput_t& in, const acousticRooms_t& out, roomGrid_t& grid, const int d, sndBakeOpening_t& opening )
{
	const sndMeshDoor_t& door = in.doors[d];
	const int firstTri = Max( door.firstPlugTri, 0 );
	const int endTri = Min( door.firstPlugTri + door.plugTriCount, in.numTris );
	if( endTri <= firstTri )
	{
		return 1;
	}
	double ref[3] = { 0.0, 0.0, 0.0 };
	double largest = 0.0;
	double plane[3] = { 0.0, 0.0, 0.0 };
	for( int pass = 0; pass < 2; pass++ )
	{
		for( int t = firstTri; t < endTri; t++ )
		{
			const float* p0 = in.verts[in.tris[t].v[0]].xyz;
			const float* p1 = in.verts[in.tris[t].v[1]].xyz;
			const float* p2 = in.verts[in.tris[t].v[2]].xyz;
			const double e1[3] = { ( double )p1[0] - p0[0], ( double )p1[1] - p0[1], ( double )p1[2] - p0[2] };
			const double e2[3] = { ( double )p2[0] - p0[0], ( double )p2[1] - p0[1], ( double )p2[2] - p0[2] };
			const double c[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
			const double length = sqrt( c[0] * c[0] + c[1] * c[1] + c[2] * c[2] );
			if( pass == 0 && length > largest )
			{
				largest = length;
				for( int k = 0; k < 3; k++ )
				{
					ref[k] = c[k] / length;
				}
			}
			else if( pass == 1 )
			{
				const double sign = ( c[0] * ref[0] + c[1] * ref[1] + c[2] * ref[2] >= 0.0 ) ? 1.0 : -1.0;
				for( int k = 0; k < 3; k++ )
				{
					plane[k] += sign * c[k];
				}
			}
		}
		if( pass == 0 && !( largest > 0.0 ) )
		{
			return 1;
		}
	}
	const double planeLength = sqrt( plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2] );
	if( !( planeLength > 0.0 ) )
	{
		return 1;
	}
	double origin[3] = { 0.0, 0.0, 0.0 };
	const int numPoints = 3 * ( endTri - firstTri );
	for( int k = 0; k < 3; k++ )
	{
		plane[k] /= planeLength;
	}
	for( int t = firstTri; t < endTri; t++ )
	{
		for( int v = 0; v < 3; v++ )
		{
			for( int k = 0; k < 3; k++ )
			{
				origin[k] += in.verts[in.tris[t].v[v]].xyz[k];
			}
		}
	}
	for( int k = 0; k < 3; k++ )
	{
		origin[k] /= ( double )numPoints;
	}

	// each side's nearest probe within reach whose segment to the mean is clear
	const double reach = ROOM_DOOR_SIDE_CELLS * ( double )in.spacing[0];
	int sideProbe[2] = { -1, -1 };
	double sideDistSqr[2] = { 0.0, 0.0 };
	for( int p = 0; p < in.numProbes; p++ )
	{
		double position[3];
		double distSqr = 0.0;
		double side = 0.0;
		for( int k = 0; k < 3; k++ )
		{
			position[k] = in.probes[p].position[k];
			const double off = position[k] - origin[k];
			distSqr += off * off;
			side += off * plane[k];
		}
		if( distSqr > reach * reach || side == 0.0 )
		{
			continue;
		}
		const int s = ( side > 0.0 ) ? 0 : 1;
		if( sideProbe[s] != -1 && distSqr >= sideDistSqr[s] )
		{
			continue;
		}
		if( RoomGrid_Segment( grid, position, origin ) != 0 )
		{
			continue;
		}
		sideProbe[s] = p;
		sideDistSqr[s] = distSqr;
	}
	if( sideProbe[0] == -1 || sideProbe[1] == -1 )
	{
		return 2;
	}
	const int roomPos = out.probeRoom[sideProbe[0]];
	const int roomNeg = out.probeRoom[sideProbe[1]];
	if( roomPos == roomNeg )
	{
		return 3;
	}
	double normal[3];
	const double into = ( roomPos < roomNeg ) ? 1.0 : -1.0;		// into roomA, the lower
	for( int k = 0; k < 3; k++ )
	{
		normal[k] = into * plane[k];
	}

	// the hull in the plane
	const double zero[3] = { 0.0, 0.0, 0.0 };
	double u[3], v[3];
	if( !Room_LinkBundle( zero, normal, 1.0, u, v ) )
	{
		return 1;
	}
	idTempArray<double> xy( ( unsigned int )( 2 * numPoints ) );
	idTempArray<int> order( ( unsigned int )numPoints );
	for( int i = 0; i < numPoints; i++ )
	{
		const float* xyz = in.verts[in.tris[firstTri + i / 3].v[i % 3]].xyz;
		double x = 0.0;
		double y = 0.0;
		for( int k = 0; k < 3; k++ )
		{
			x += ( ( double )xyz[k] - origin[k] ) * u[k];
			y += ( ( double )xyz[k] - origin[k] ) * v[k];
		}
		xy[2 * i] = x;
		xy[2 * i + 1] = y;
		// by x, then y (an insertion sort: a plug has few points)
		int at = i;
		while( at > 0 && ( xy[2 * order[at - 1]] > x || ( xy[2 * order[at - 1]] == x && xy[2 * order[at - 1] + 1] > y ) ) )
		{
			order[at] = order[at - 1];
			at--;
		}
		order[at] = i;
	}
	idTempArray<double> hull( ( unsigned int )( 2 * ( 2 * numPoints + 1 ) ) );
	int h = 0;
	for( int n = 0; n < numPoints; n++ )		// the lower chain, left to right
	{
		const int i = order[n];
		const double point[2] = { xy[2 * i], xy[2 * i + 1] };
		while( h >= 2 && Room_Turn( &hull[2 * ( h - 2 )], &hull[2 * ( h - 1 )], point ) <= 0.0 )
		{
			h--;
		}
		hull[2 * h] = point[0];
		hull[2 * h + 1] = point[1];
		h++;
	}
	const int lowerCount = h + 1;				// the upper chain, right to left, never below the lower's last point
	for( int n = numPoints - 2; n >= 0; n-- )
	{
		const int i = order[n];
		const double point[2] = { xy[2 * i], xy[2 * i + 1] };
		while( h >= lowerCount && Room_Turn( &hull[2 * ( h - 2 )], &hull[2 * ( h - 1 )], point ) <= 0.0 )
		{
			h--;
		}
		hull[2 * h] = point[0];
		hull[2 * h + 1] = point[1];
		h++;
	}
	h = Max( h - 1, 0 );		// the last point is the first
	while( h > SND_OPENING_MAX_POINTS )
	{
		int dropAt = 0;
		double least = 0.0;
		for( int i = 0; i < h; i++ )
		{
			const double turn = fabs( Room_Turn( &hull[2 * ( ( i + h - 1 ) % h )], &hull[2 * i], &hull[2 * ( ( i + 1 ) % h )] ) );
			if( i == 0 || turn < least )
			{
				dropAt = i;
				least = turn;
			}
		}
		for( int i = dropAt; i < h - 1; i++ )
		{
			hull[2 * i] = hull[2 * ( i + 1 )];
			hull[2 * i + 1] = hull[2 * ( i + 1 ) + 1];
		}
		h--;
	}
	if( h < 3 )
	{
		return 1;
	}
	double area = 0.0;
	double cx = 0.0;
	double cy = 0.0;
	for( int i = 0; i < h; i++ )
	{
		const int j = ( i + 1 ) % h;
		const double turn = hull[2 * i] * hull[2 * j + 1] - hull[2 * j] * hull[2 * i + 1];
		area += 0.5 * turn;
		cx += ( hull[2 * i] + hull[2 * j] ) * turn;
		cy += ( hull[2 * i + 1] + hull[2 * j + 1] ) * turn;
	}
	if( !( area > 0.0 ) )
	{
		return 1;
	}
	cx /= 6.0 * area;
	cy /= 6.0 * area;
	memset( &opening, 0, sizeof( opening ) );
	opening.roomA = Min( roomPos, roomNeg );
	opening.roomB = Max( roomPos, roomNeg );
	opening.door = d;
	opening.numPoints = h;
	opening.areaM2 = ( float )( area * ROOM_UNITS_TO_M * ROOM_UNITS_TO_M );
	for( int k = 0; k < 3; k++ )
	{
		opening.centre[k] = ( float )( origin[k] + cx * u[k] + cy * v[k] );
		opening.normal[k] = ( float )normal[k];
	}
	for( int i = 0; i < h; i++ )
	{
		const double* p = &hull[2 * ( h - 1 - i )];
		for( int k = 0; k < 3; k++ )
		{
			opening.points[i][k] = ( float )( origin[k] + p[0] * u[k] + p[1] * v[k] );
		}
	}
	return ( opening.areaM2 > 0.0f ) ? 0 : 1;
}
//puncho end

/*
==================
Room_OpeningsAll

acoustic_openingsAll: the openings Room_Openings leaves out, for BAK_ROOM_OPENINGS_ALL, after it (every in-zone opening keeps
its order and bytes): the clear links between rooms of two zones; the door links between two rooms of any zones, that is every
link that is not clear with the door plugs as walls and is clear with them taken out (a door link proper, and one an offset
segment of which also grazes the jamb, which the links' own rule calls blocked); at reach 2 the pairs two cells apart of two
rooms in any zones (the third-room rule kept) of the same two kinds. Clustered as Room_Openings clusters (by room pair and
reach; a reach-2 cluster touching a link of the pair is dropped) and measured by Room_MeasureOpening with the door plugs taken
out of the grid, so a shut door's sheet does not pinch its doorway. A door opening names the door its two probes' areas join;
failing that, the lowest door whose plug box, widened by the clearance, holds the opening's centre. The rooms are never touched
//puncho - NPA r1: (AXNPA-O-2, -O-3, -C-2, -N-5; stage B's d8) now: a crossing not clear with the plugs is traced again without
them only when a door's plug box meets its bundle (none else can be a door's), and a door crossing names the door whose plug
triangles the most of its five segments hit (Room_CrossDoor). Clusters go by room pair, reach and that door (-1 for a clear
crossing), so an opening is a door's or an archway's and each door of a pair keeps its own; a reach-2 cluster is dropped only
at a link of the same pair and door. An opening names its cluster's door (no area or plug-box guess). Then one opening a
place: of the openings naming one door the most crossed is kept (the larger, then the earlier, on a tie); of two archways
sharing a room, lying on one plane at one place (Room_SameDoorway) the same, Room_KeepFirst choosing; the in-zone openings
among themselves by the same rule; an archway on an in-zone opening's place with a room of it is dropped (that one stays). Last, every door named by none gets one of its own from its plug triangles
(Room_DoorOpening), after the rest. The grid's box holds every plug box and the probes Room_DoorOpening looks at
==================
*/
void Room_OpeningsAll( const acousticRoomsInput_t& in, const sndRoomLimits_t& limits, const int* zone, acousticRooms_t& out )
{
	// the candidates: every link between two rooms but the clear ones inside one zone (Room_Openings'), kept or dropped by their
	// traces once the grid is made
	int numLinks = 0;
	for( int i = 0; i < out.numLinks; i++ )
	{
		const acousticLink_t& link = out.links[i];
		if( out.probeRoom[link.a] != out.probeRoom[link.b] && !( link.type == ACOUSTIC_LINK_CLEAR && zone[link.a] == zone[link.b] ) )
		{
			numLinks++;
		}
	}

	// the pairs two cells apart of two rooms in any zones, counted then made (as Room_Openings; none past ROOM_MAX_COUNT)
	const int cellProbes = ( limits.openingReach >= 2 && out.numRooms > 1 ) ? Max( in.numProbes, 0 ) : 0;
	idTempArray<roomCell_t> byProbe( ( unsigned int )Max( cellProbes, 1 ) );
	idTempArray<roomCell_t> sorted( ( unsigned int )Max( cellProbes, 1 ) );
	for( int p = 0; p < cellProbes; p++ )
	{
		for( int k = 0; k < 3; k++ )
		{
			byProbe[p].cell[k] = ( int32 )floorf( in.probes[p].position[k] / in.spacing[k] );
		}
		byProbe[p].probe = p;
		sorted[p] = byProbe[p];
	}
	idSortRoomCell().Sort( sorted.Ptr(), ( unsigned int )cellProbes );
	const int64 reachCount = ( cellProbes > 0 ) ? Room_ReachPairs( in, sorted.Ptr(), byProbe.Ptr(), cellProbes, zone, out.probeRoom, NULL, NULL, true ) : 0;
	const int numReach = ( reachCount + numLinks <= ROOM_MAX_COUNT ) ? ( int )reachCount : 0;
	out.numAllReachPairs = numReach;
	const int numDoors = ( in.doors != NULL ) ? Max( in.numDoors, 0 ) : 0;	//puncho - NPA r1: the doors' openings come below
	if( numLinks + numReach == 0 && numDoors == 0 )
	{
		return;
	}
	idTempArray<roomCross_t> cross( ( unsigned int )Max( numLinks + numReach, 1 ) );
	int n = 0;
	idTempArray<int> linkType( ( unsigned int )Max( numLinks, 1 ) );
	for( int i = 0; i < out.numLinks; i++ )
	{
		const acousticLink_t& link = out.links[i];
		if( out.probeRoom[link.a] == out.probeRoom[link.b] || ( link.type == ACOUSTIC_LINK_CLEAR && zone[link.a] == zone[link.b] ) )
		{
			continue;
		}
		roomCross_t& c = cross[n];
		c.roomA = Min( out.probeRoom[link.a], out.probeRoom[link.b] );
		c.roomB = Max( out.probeRoom[link.a], out.probeRoom[link.b] );
		c.reach = 1;
		c.a = link.a;
		c.b = link.b;
		linkType[n] = link.type;
		n++;
	}
	if( numReach > 0 )
	{
		Room_ReachPairs( in, sorted.Ptr(), byProbe.Ptr(), cellProbes, zone, out.probeRoom, cross.Ptr() + n, NULL, true );
		n += numReach;
	}
	double boxMins[3] = { 0.0, 0.0, 0.0 };
	double boxMaxs[3] = { 0.0, 0.0, 0.0 };
	for( int i = 0; i < n; i++ )
	{
		roomCross_t& c = cross[i];
		c.door = -1;		//puncho - NPA r1: a door crossing's own door, found below
		for( int k = 0; k < 3; k++ )
		{
			const double a = in.probes[c.a].position[k];
			const double b = in.probes[c.b].position[k];
			c.cell[k] = ( int32 )floor( 0.5 * ( a + b ) / ( double )in.spacing[k] );
			boxMins[k] = ( i == 0 ) ? Min( a, b ) : Min( boxMins[k], Min( a, b ) );
			boxMaxs[k] = ( i == 0 ) ? Max( a, b ) : Max( boxMaxs[k], Max( a, b ) );
		}
	}
	const double widen = 2.0 * ( double )in.spacing[0] + ( double )in.clearance + ROOM_GRID_MARGIN;
	for( int k = 0; k < 3 && n > 0; k++ )
	{
		boxMins[k] -= widen;
		boxMaxs[k] += widen;
	}

	//puncho start - NPA r1: each door's plug box widened by the clearance (moved up: the retrace and the doors' openings read it),
	// and the grid's box grown to hold each one widened by the reach of Room_DoorOpening's probes
	idTempArray<double> plugBox( ( unsigned int )Max( 6 * numDoors, 1 ) );
	const double doorReach = ROOM_DOOR_SIDE_CELLS * ( double )in.spacing[0] + ( double )in.clearance + ROOM_GRID_MARGIN;
	bool boxSet = ( n > 0 );
	for( int d = 0; d < numDoors; d++ )
	{
		const sndMeshDoor_t& door = in.doors[d];
		double* box = plugBox.Ptr() + 6 * d;
		box[0] = box[1] = box[2] = DBL_MAX;
		box[3] = box[4] = box[5] = -DBL_MAX;
		for( int t = Max( door.firstPlugTri, 0 ); t < door.firstPlugTri + door.plugTriCount && t < in.numTris; t++ )
		{
			for( int v = 0; v < 3; v++ )
			{
				const float* xyz = in.verts[in.tris[t].v[v]].xyz;
				for( int k = 0; k < 3; k++ )
				{
					box[k] = Min( box[k], ( double )xyz[k] - ( double )in.clearance );
					box[3 + k] = Max( box[3 + k], ( double )xyz[k] + ( double )in.clearance );
				}
			}
		}
		if( box[0] > box[3] )
		{
			continue;		// no plug triangle: no box
		}
		for( int k = 0; k < 3; k++ )
		{
			boxMins[k] = boxSet ? Min( boxMins[k], box[k] - doorReach ) : box[k] - doorReach;
			boxMaxs[k] = boxSet ? Max( boxMaxs[k], box[3 + k] + doorReach ) : box[3 + k] + doorReach;
		}
		boxSet = true;
	}
	if( !boxSet )
	{
		return;
	}
	//puncho end
	roomGrid_t grid;
	RoomGrid_Plan( in, boxMins, boxMaxs, grid );
	idTempArray<int> cellFirst( ( unsigned int )grid.numCells + 1 );
	idTempArray<int> cellTris( ( unsigned int )Max( grid.numEntries, 1 ) );
	idTempArray<int> stamp( ( unsigned int )Max( grid.numTris, 1 ) );
	RoomGrid_Fill( grid, cellFirst.Ptr(), cellTris.Ptr(), stamp.Ptr() );

	// each candidate's class with the plugs as walls (a link's own, a pair's traced): clear across zones kept; any other not clear
	// traced again with the plugs taken out, and kept when clear there (a door crossing)
	int numCross = 0;
	for( int i = 0; i < n; i++ )
	{
		const int type = ( i < numLinks ) ? linkType[i] : Room_TraceLink( grid, in.probes[cross[i].a], in.probes[cross[i].b], ( double )in.clearance );
		bool kept = ( type == ACOUSTIC_LINK_CLEAR );	// clear here is across zones: the rest were never candidates or are dropped below
		if( type == ACOUSTIC_LINK_CLEAR && zone[cross[i].a] == zone[cross[i].b] )
		{
			kept = false;		// a pair two cells apart inside one zone: Room_Openings' own
		}
		else if( type != ACOUSTIC_LINK_CLEAR )
		{
			//puncho start - NPA r1: (AXNPA-N-5) traced again only when a door's plug box meets its bundle; (AXNPA-O-3, -C-2) and
			// a kept one names its own door
			bool nearPlug = false;
			double pa[3], pb[3];
			for( int k = 0; k < 3; k++ )
			{
				pa[k] = in.probes[cross[i].a].position[k];
				pb[k] = in.probes[cross[i].b].position[k];
			}
			for( int d = 0; d < numDoors && !nearPlug; d++ )
			{
				nearPlug = Room_BoxMeetsBundle( plugBox.Ptr() + 6 * d, pa, pb, ( double )in.clearance );
			}
			if( !nearPlug )
			{
				kept = false;
				out.numAllRetraceSkipped++;
			}
			else
			{
				grid.skipPlugs = true;
				kept = Room_TraceLink( grid, in.probes[cross[i].a], in.probes[cross[i].b], ( double )in.clearance ) == ACOUSTIC_LINK_CLEAR;
				grid.skipPlugs = false;
				if( kept )
				{
					cross[i].door = Room_CrossDoor( in, grid, plugBox.Ptr(), numDoors, in.probes[cross[i].a], in.probes[cross[i].b] );
				}
			}
			//puncho end
			out.numAllDoorLinks += ( kept && i < numLinks ) ? 1 : 0;
		}
		else
		{
			out.numAllClearLinks += ( i < numLinks ) ? 1 : 0;
		}
		out.numAllReachKept += ( kept && i >= numLinks ) ? 1 : 0;
		if( kept )
		{
			cross[numCross++] = cross[i];
		}
	}
	//puncho - NPA r1: no crossing kept still leaves the doors' own openings below
	if( numCross + numDoors == 0 )
	{
		return;
	}
	idSortRoomCross().Sort( cross.Ptr(), ( unsigned int )numCross );

	grid.skipPlugs = true;		// from here the fans measure every doorway open
	const int capacity = Min( numCross + numDoors, ( int )SND_OPENINGS_MAX_MAP );	//puncho - NPA r1: and one a door
	out.openingsAll = ( sndBakeOpening_t* )Mem_ClearedAlloc( ( size_t )Max( capacity, 1 ) * sizeof( sndBakeOpening_t ), TAG_TOOLS );
	idTempArray<int> parent( ( unsigned int )Max( numCross, 1 ) );
	idTempArray<int> members( ( unsigned int )Max( numCross, 1 ) );
	idTempArray<int> weight( ( unsigned int )Max( capacity, 1 ) );		//puncho - NPA r1: each opening's crossings
	for( int first = 0; first < numCross; )
	{
		int end = first;
		while( end < numCross && cross[end].roomA == cross[first].roomA && cross[end].roomB == cross[first].roomB )
		{
			end++;
		}
		for( int i = first; i < end; i++ )
		{
			parent[i] = i;
		}
		for( int i = first; i < end; i++ )
		{
			for( int j = i + 1; j < end; j++ )
			{
				bool touch = cross[i].reach == cross[j].reach && cross[i].door == cross[j].door;	//puncho - NPA r1: and one door
				for( int k = 0; k < 3; k++ )
				{
					const int64 apart = ( int64 )cross[i].cell[k] - cross[j].cell[k];
					touch = touch && apart >= -1 && apart <= 1;
				}
				if( touch )
				{
					const int rootI = Room_Find( parent.Ptr(), i );
					const int rootJ = Room_Find( parent.Ptr(), j );
					parent[Max( rootI, rootJ )] = Min( rootI, rootJ );
				}
			}
		}
		for( int root = first; root < end; root++ )
		{
			if( Room_Find( parent.Ptr(), root ) != root )
			{
				continue;
			}
			int count = 0;
			bool measured = false;
			for( int j = root; j < end; j++ )
			{
				if( Room_Find( parent.Ptr(), j ) != root )
				{
					continue;
				}
				members[count++] = j;
				for( int i = first; i < end && cross[j].reach == 2 && !measured; i++ )
				{
					bool touch = cross[i].reach == 1 && cross[i].door == cross[j].door;	//puncho - NPA r1: of the same door
					for( int k = 0; k < 3; k++ )
					{
						const int64 apart = ( int64 )cross[i].cell[k] - cross[j].cell[k];
						touch = touch && apart >= -1 && apart <= 1;
					}
					measured = touch;
				}
			}
			if( measured )
			{
				out.numAllDropped++;
				continue;
			}
			out.numAllClusters++;
			if( out.numOpeningsAll >= capacity )
			{
				out.numAllCut++;
				continue;
			}
			sndBakeOpening_t& opening = out.openingsAll[out.numOpeningsAll];
			int openRays = 0;
			if( !Room_MeasureOpening( in, out, grid, cross.Ptr(), members.Ptr(), count, opening, openRays ) )
			{
				memset( &opening, 0, sizeof( opening ) );
				out.numAllFlat++;
				continue;
			}
			//puncho - NPA r1: (AXNPA-O-3, -C-2) the cluster's own door, -1 for an archway (no area or plug-box guess)
			opening.door = cross[root].door;
			weight[out.numOpeningsAll] = count;
			out.numOpeningsAll++;
		}
		first = end;
	}

	//puncho start - NPA r1: (stage B's d8) one opening a place: of the openings naming one door, and of two archways at one
	// place sharing a room, the most crossed is kept (the larger, then the earlier); an archway at an in-zone opening's place
	// sharing a room with it goes (the in-zone one is revision 6's). The rest keep their order
	const double spacing = ( double )in.spacing[0];
	idTempArray<int> drop( ( unsigned int )Max( capacity, 1 ) );
	for( int i = 0; i < out.numOpeningsAll; i++ )
	{
		drop[i] = 0;
	}
	for( int i = 0; i < out.numOpeningsAll; i++ )
	{
		for( int j = i + 1; j < out.numOpeningsAll && drop[i] == 0; j++ )
		{
			const sndBakeOpening_t& x = out.openingsAll[i];
			const sndBakeOpening_t& y = out.openingsAll[j];
			if( drop[j] != 0 || !( ( x.door != -1 || y.door != -1 ) ? x.door == y.door : Room_SameDoorway( x, y, spacing ) ) )
			{
				continue;
			}
			const bool keepI = Room_KeepFirst( in, out, grid, x, y, weight[i], weight[j], spacing );
			drop[keepI ? j : i] = 1;
			out.numAllDuplicates++;
		}
	}
	// the in-zone openings by the same rule (a keys-1 bake only: Room_Openings goes by room pair, so two pairs sharing a room can
	// meet at one doorway too, as 5-54 and 53-54 on the half-way row); the kept keep their order and their open rays
	{
		idTempArray<int> dropBase( ( unsigned int )Max( out.numOpenings, 1 ) );
		for( int i = 0; i < out.numOpenings; i++ )
		{
			dropBase[i] = 0;
		}
		for( int i = 0; i < out.numOpenings; i++ )
		{
			for( int j = i + 1; j < out.numOpenings && dropBase[i] == 0; j++ )
			{
				if( dropBase[j] != 0 || !Room_SameDoorway( out.openings[i], out.openings[j], spacing ) )
				{
					continue;
				}
				const bool keepI = Room_KeepFirst( in, out, grid, out.openings[i], out.openings[j], 0, 0, spacing );
				dropBase[keepI ? j : i] = 1;
				out.numInZoneDuplicates++;
			}
		}
		int numBase = 0;
		for( int i = 0; i < out.numOpenings; i++ )
		{
			if( dropBase[i] == 0 )
			{
				out.openings[numBase] = out.openings[i];
				if( out.openingOpenRays != NULL )
				{
					out.openingOpenRays[numBase] = out.openingOpenRays[i];
				}
				numBase++;
			}
		}
		for( int i = numBase; i < out.numOpenings; i++ )
		{
			memset( &out.openings[i], 0, sizeof( sndBakeOpening_t ) );
		}
		out.numOpenings = numBase;
	}
	for( int i = 0; i < out.numOpeningsAll; i++ )
	{
		for( int b = 0; b < out.numOpenings && drop[i] == 0 && out.openingsAll[i].door == -1; b++ )
		{
			if( Room_SameDoorway( out.openingsAll[i], out.openings[b], spacing ) )
			{
				drop[i] = 1;
				out.numAllOnInZone++;
			}
		}
	}
	int numKept = 0;
	for( int i = 0; i < out.numOpeningsAll; i++ )
	{
		if( drop[i] == 0 )
		{
			out.openingsAll[numKept] = out.openingsAll[i];
			weight[numKept] = weight[i];
			numKept++;
		}
	}
	for( int i = numKept; i < out.numOpeningsAll; i++ )
	{
		memset( &out.openingsAll[i], 0, sizeof( sndBakeOpening_t ) );
	}
	out.numOpeningsAll = numKept;

	// (AXNPA-O-2) every door no opening names gets one of its own from its plug triangles, after the rest, in door order
	for( int d = 0; d < numDoors; d++ )
	{
		bool named = false;
		for( int i = 0; i < out.numOpeningsAll && !named; i++ )
		{
			named = ( out.openingsAll[i].door == d );
		}
		if( named )
		{
			continue;
		}
		if( out.numOpeningsAll >= capacity )
		{
			out.numAllCut++;
			continue;
		}
		sndBakeOpening_t& opening = out.openingsAll[out.numOpeningsAll];
		const int why = Room_DoorOpening( in, out, grid, d, opening );
		if( why != 0 )
		{
			memset( &opening, 0, sizeof( opening ) );
			out.numAllDoorNone++;
			common->Printf( "bakeAcoustics: door %i (portal %i, areas %i %i) gets no opening: %s\n", d, in.doors[d].portal, in.doors[d].area0, in.doors[d].area1,
							( why == 1 ) ? "its plug triangles span no plane or area" : ( ( why == 2 ) ? "no probe within reach on a side traces clear to it" :
									"one room on both sides" ) );
			continue;
		}
		out.numOpeningsAll++;
		out.numAllDoorBuilt++;
	}
	//puncho end
}
//puncho end

#endif // USE_STEAMAUDIO_BAKE
#endif // !DMAP
