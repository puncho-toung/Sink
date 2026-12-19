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
//puncho - PB1 (lane PB; PB-DESIGN D2, D3, D4, traps 1, 2, 6): rooms cut by the bake from its own rays. (1) A uniform
// grid over the acoustic mesh's triangles and a segment-triangle test in doubles (Steam Audio's scene has no ray query,
// phonon.h:974-1042). (2) Links from each probe to every probe of its own and the 26 neighbouring lattice cells, any
// area, each a bundle of five segments. (3) Each probe's smoothed record: the estimate of the mean of its histogram and
// its clear-linked neighbours' in its zone. (4) Rooms by union-find over the clear links inside a zone, on mid decay,
// late level and room size, the union's spread tested as AcousticBuildZones tests it. (5) Rooms under four probes
// folded into their most alike linked neighbour. (6) The cap: 8 rooms a zone, 256 a map. (7) Ids by D4. Single
// threaded, loops in ascending index, every sort fully tie-broken, every likeness on integer quantisation steps: the
// same input gives the same bytes on every run.
//puncho - PB1r1 (DR-695): the pairs come before the grid, which spans only them (AXPB1P-1); a slit is no opening
// (AXPB1C-1); a small room with no link folds into its zone's most alike (AXPB1C-2); (5b) the rooms merge again on their
// mean raw records (AXPB1C-3); counts past INT_MAX / 2 refuse the bake (AXPB1M-1)
//puncho - PB1r2 (AXPB1C-R1-1): step 5b runs before step 5 as well (order 4, 5b, 5, 5b), so a 1-3 probe doorway strip
// joins its own side before the small-room fold can give it to the far one
//puncho - PB3 (D7): (8) the doorways between rooms of one zone, measured once per cluster of their clear links by a fan of
// 16 rays in the plane across the most open link (BAK_ROOM_OPENINGS)
//puncho - PB3r1 (the PB3 reviews): the fans at 7.5-degree horizontal normals too (AXPB3C-1), on a clear segment (AXPB3C-3),
// stopped once wider than the best (AXPB3P-1); the nearest-hit search kept to the part before its hit (AXPB3P-1)
//puncho - PB4 (D9): the limits are the map's keys (in.limits); step 5 may fold by the rooms' mean raw records (the doorway
// strip); the cap's folds from a list sorted once a pass (AXPB1P-5); openings also between probes two cells apart
// (acoustic_openingReach), the rooms unchanged
//puncho - CR1 (DR-768, CR-DESIGN 3): (4a) the neck test of every clear link inside one zone, while the grid lives (a window of
// 9 x 9 offsets, one probe spacing either way, each side and straight through traced); (4b) each room step 4 made cut along
// its necks when every part keeps limits.minProbes (acoustic_roomMinProbes); step 5b never joins a pair across a neck the cut
// parted. acoustic_roomNeck 0: no test, no cut, the grid's box as before: build 178's rooms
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

/*
===============================================================================

	Limits. The likeness limits are the zone builder's (acoustic_estimate.cpp:609-616), compared the same way: each
	field as an integer count of the estimator's quantisation step (R-SB2-18), the ratios by cross-multiplying, so
	the stored values decide exactly. PB4 makes them and the room counts worldspawn keys.
	//puncho - PB4 (D9): they are in.limits (sndRoomLimits_t, SndResolveRoomLimits), the ratios in hundredths and the late
	spread in 0.01 dB; the defaults are build 149's constants (12 / 10 = 120 / 100, 300 steps, 5 / 4 = 125 / 100, 4
	probes, 8 rooms a zone, 256 a map), the same tests on the same integers

===============================================================================
*/

static const double	ROOM_STEP_SECONDS		= 0.0001;
static const double	ROOM_STEP_DB			= 0.01;
static const double	ROOM_STEP_METRES		= 0.001;
static const double	ROOM_SAMPLE_MIN			= 1e-30;	// Estimate_Sample's range: outside it a value reads 0
static const double	ROOM_SAMPLE_MAX			= ( double )FLT_MAX;
static const int	ROOM_LINK_CLEAR_MIN		= 3;
static const int64	ROOM_GRID_MAX_CELLS		= 1 << 21;	// past it the cell doubles
static const int64	ROOM_GRID_MAX_ENTRIES	= 1 << 24;	// triangle references over all cells, likewise
//puncho start - CR1 (DR-768, CR-DESIGN 3): the neck test's window, i and j in -ROOM_NECK_HALF..ROOM_NECK_HALF at a step of a
// quarter of the probe spacing: one spacing either way, 81 samples; a link's mark in Room_ByRays' neck array
static const int	ROOM_NECK_HALF			= 4;
static const int	ROOM_NECK_SAMPLES		= ( 2 * ROOM_NECK_HALF + 1 ) * ( 2 * ROOM_NECK_HALF + 1 );
static const byte	ROOM_NECK				= 1;		// a neck
static const byte	ROOM_NECK_CUT			= 2;		// a neck between two parts the cut made rooms of
//puncho end

/*
===============================================================================

	The tracer: a uniform grid of the triangles' bounds, every triangle in every cell its box touches, each cell's
	list ascending. A segment tests the triangles of the cells its box touches, each once (a stamp per triangle).
	//puncho - PB1r1 (AXPB1P-1): the grid's box is the linked probes' bounds widened by the clearance and a margin, so
	every segment end lies inside it; a triangle whose box misses it can cross no segment and is left out. A far sky
	box no longer coarsens the cell.

===============================================================================
*/

//puncho - TE1: roomGrid_t moved unchanged to acoustic_rooms.h, and RoomGrid_Cell, RoomGrid_Plan, RoomGrid_Fill,
// Room_SegmentHitsTri and RoomGrid_Segment no longer static, so the echo finder (acoustic_echoes.cpp) traces with the
// same test on a grid of its own; the bodies are unchanged

int RoomGrid_Cell( const roomGrid_t& grid, int axis, double x )
{
	const double f = floor( ( x - grid.mins[axis] ) / grid.cellSize );
	if( !( f > 0.0 ) )
	{
		return 0;		// a NaN too
	}
	if( f >= ( double )( grid.dims[axis] - 1 ) )
	{
		return grid.dims[axis] - 1;
	}
	return ( int )f;
}

static void RoomGrid_TriBox( const roomGrid_t& grid, int t, int lo[3], int hi[3] )
{
	const sndMeshTri_t& tri = grid.tris[t];
	for( int k = 0; k < 3; k++ )
	{
		double low = grid.verts[tri.v[0]].xyz[k];
		double high = low;
		for( int c = 1; c < 3; c++ )
		{
			const double x = grid.verts[tri.v[c]].xyz[k];
			low = Min( low, x );
			high = Max( high, x );
		}
		lo[k] = RoomGrid_Cell( grid, k, low );
		hi[k] = RoomGrid_Cell( grid, k, high );
	}
}

//puncho - PB1r1 (AXPB1P-1): true when triangle t's box meets the grid's box (touching counts)
static bool RoomGrid_TriInside( const roomGrid_t& grid, int t )
{
	const sndMeshTri_t& tri = grid.tris[t];
	for( int k = 0; k < 3; k++ )
	{
		const double x0 = grid.verts[tri.v[0]].xyz[k];
		const double x1 = grid.verts[tri.v[1]].xyz[k];
		const double x2 = grid.verts[tri.v[2]].xyz[k];
		if( Max( x0, Max( x1, x2 ) ) < grid.mins[k] || Min( x0, Min( x1, x2 ) ) > grid.maxs[k] )
		{
			return false;
		}
	}
	return true;
}

/*
==================
RoomGrid_Plan

//puncho - PB1r1 (AXPB1P-1): the box the caller gives (the linked probes, widened), then the cell: the probe spacing,
doubled until the cell count and the entry count of the triangles inside the box are under their limits. Sets every
field but the three arrays.
==================
*/
//puncho - TE1: exported through acoustic_rooms.h for the echo finder; the body is unchanged
void RoomGrid_Plan( const acousticRoomsInput_t& in, const double boxMins[3], const double boxMaxs[3], roomGrid_t& grid )
{
	memset( &grid, 0, sizeof( grid ) );
	grid.verts = in.verts;
	grid.tris = in.tris;
	grid.triMats = in.triMats;
	grid.numTris = Max( in.numTris, 0 );
	for( int k = 0; k < 3; k++ )
	{
		grid.mins[k] = boxMins[k];
		grid.maxs[k] = boxMaxs[k];
	}

	grid.cellSize = Max( ( double )in.spacing[0], 1.0 );
	for( ;; )
	{
		int64 cells = 1;
		for( int k = 0; k < 3; k++ )
		{
			// a span past the cell limit already fails it; the cast below is then never reached
			const double span = floor( ( grid.maxs[k] - grid.mins[k] ) / grid.cellSize ) + 1.0;
			cells = ( span > ( double )ROOM_GRID_MAX_CELLS ) ? ROOM_GRID_MAX_CELLS + 1 : cells * ( int64 )span;
			cells = Min( cells, ROOM_GRID_MAX_CELLS + 1 );
			grid.dims[k] = ( span > ( double )ROOM_GRID_MAX_CELLS ) ? 1 : ( int )span;
		}
		int64 entries = 0;
		if( cells <= ROOM_GRID_MAX_CELLS )
		{
			for( int t = 0; t < grid.numTris && ( entries <= ROOM_GRID_MAX_ENTRIES || cells == 1 ); t++ )
			{
				if( !RoomGrid_TriInside( grid, t ) )	//puncho - PB1r1 (AXPB1P-1)
				{
					continue;
				}
				int lo[3], hi[3];
				RoomGrid_TriBox( grid, t, lo, hi );
				entries += ( int64 )( hi[0] - lo[0] + 1 ) * ( hi[1] - lo[1] + 1 ) * ( hi[2] - lo[2] + 1 );
			}
		}
		// one cell holds every triangle once: the doubling ends there whatever the count
		if( cells <= ROOM_GRID_MAX_CELLS && ( entries <= ROOM_GRID_MAX_ENTRIES || cells == 1 ) )
		{
			grid.numCells = ( int )cells;
			grid.numEntries = ( int )entries;
			return;
		}
		grid.cellSize *= 2.0;
	}
}

/*
==================
RoomGrid_Fill

The lists, into the arrays the caller sized from the plan: cellFirst numCells + 1, cellTris numEntries, stamp numTris.
Triangles go in ascending order, so each cell's list is ascending. //puncho - PB1r1 (AXPB1P-3): the fill cursor is this
function's own scratch; a triangle outside the box is left out (AXPB1P-1), as the plan counted
==================
*/
//puncho - TE1: exported through acoustic_rooms.h for the echo finder; the body is unchanged
void RoomGrid_Fill( roomGrid_t& grid, int* cellFirst, int* cellTris, int* stamp )
{
	grid.cellFirst = cellFirst;
	grid.cellTris = cellTris;
	grid.stamp = stamp;
	grid.query = 0;
	for( int t = 0; t < grid.numTris; t++ )
	{
		stamp[t] = 0;
	}
	for( int c = 0; c <= grid.numCells; c++ )
	{
		cellFirst[c] = 0;
	}
	idTempArray<int> fill( ( unsigned int )Max( grid.numCells, 1 ) );
	for( int pass = 0; pass < 2; pass++ )
	{
		for( int t = 0; t < grid.numTris; t++ )
		{
			if( !RoomGrid_TriInside( grid, t ) )
			{
				continue;
			}
			int lo[3], hi[3];
			RoomGrid_TriBox( grid, t, lo, hi );
			for( int z = lo[2]; z <= hi[2]; z++ )
			{
				for( int y = lo[1]; y <= hi[1]; y++ )
				{
					for( int x = lo[0]; x <= hi[0]; x++ )
					{
						const int cell = x + grid.dims[0] * ( y + grid.dims[1] * z );
						if( pass == 0 )
						{
							cellFirst[cell + 1]++;
						}
						else
						{
							cellTris[fill[cell]++] = t;
						}
					}
				}
			}
		}
		if( pass == 0 )
		{
			for( int c = 0; c < grid.numCells; c++ )
			{
				cellFirst[c + 1] += cellFirst[c];
				fill[c] = cellFirst[c];
			}
		}
	}
}

/*
==================
Room_SegmentHitsTri

Moller-Trumbore in double on segment [a, b] against triangle t, every bound inclusive. A segment parallel to the plane
never hits.
//puncho - PB1r1 (AXPB1C-4): inclusive bounds narrow the crack between two triangles to rounding width, they do not
close it: a segment exactly on a shared edge tests u in one triangle and v in the other and can miss both (about 2 % of
segments placed on a float quad's diagonal, in a band near 1e-12 units). A link is clear only with three clear
segments, so it needs three such misses.
//puncho - PB3: hitAlong, when given, receives a hit's place on the segment, 0 at a and 1 at b (the opening's fan)
==================
*/
//puncho - TE1: exported through acoustic_rooms.h for the echo finder; the body is unchanged (hitAlong's default NULL
// is now the header's)
bool Room_SegmentHitsTri( const roomGrid_t& grid, int t, const double a[3], const double b[3], double* hitAlong )
{
	const sndMeshTri_t& tri = grid.tris[t];
	double v0[3], e1[3], e2[3], d[3];
	for( int k = 0; k < 3; k++ )
	{
		v0[k] = grid.verts[tri.v[0]].xyz[k];
		e1[k] = ( double )grid.verts[tri.v[1]].xyz[k] - v0[k];
		e2[k] = ( double )grid.verts[tri.v[2]].xyz[k] - v0[k];
		d[k] = b[k] - a[k];
	}
	const double p[3] = { d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0] };
	const double det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
	if( det == 0.0 )
	{
		return false;
	}
	const double inv = 1.0 / det;
	const double s[3] = { a[0] - v0[0], a[1] - v0[1], a[2] - v0[2] };
	const double u = ( s[0] * p[0] + s[1] * p[1] + s[2] * p[2] ) * inv;
	if( u < 0.0 || u > 1.0 )
	{
		return false;
	}
	const double q[3] = { s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0] };
	const double v = ( d[0] * q[0] + d[1] * q[1] + d[2] * q[2] ) * inv;
	if( v < 0.0 || u + v > 1.0 )
	{
		return false;
	}
	const double along = ( e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2] ) * inv;
	//puncho - PB3: the same test, its place kept when asked
	const bool hit = along >= 0.0 && along <= 1.0;
	if( hit && hitAlong != NULL )
	{
		*hitAlong = along;
	}
	return hit;
}

// what crosses segment [a, b]: bit 0 a world triangle, bit 1 a door plug's. A world hit ends the search
//puncho - TE1: exported through acoustic_rooms.h for the echo finder; the body is unchanged
int RoomGrid_Segment( roomGrid_t& grid, const double a[3], const double b[3] )
{
	if( grid.numCells <= 0 )
	{
		return 0;
	}
	//puncho - PB1r1 (AXPB1M-1): at the top the stamps restart, so an old stamp never equals a new query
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
	int hit = 0;
	for( int z = lo[2]; z <= hi[2]; z++ )
	{
		for( int y = lo[1]; y <= hi[1]; y++ )
		{
			for( int x = lo[0]; x <= hi[0]; x++ )
			{
				const int cell = x + grid.dims[0] * ( y + grid.dims[1] * z );
				for( int i = grid.cellFirst[cell]; i < grid.cellFirst[cell + 1]; i++ )
				{
					const int t = grid.cellTris[i];
					if( grid.stamp[t] == grid.query )
					{
						continue;
					}
					grid.stamp[t] = grid.query;
					const bool plug = ( grid.triMats[t].flags & SND_TRI_PLUG ) != 0;
					// once a plug is known, only a wall can change the answer
					//puncho - NPA: (A1) with skipPlugs a plug is air
					if( ( plug && ( ( hit & 2 ) != 0 || grid.skipPlugs ) ) || !Room_SegmentHitsTri( grid, t, a, b ) )
					{
						continue;
					}
					if( !plug )
					{
						return hit | 1;
					}
					hit |= 2;
				}
			}
		}
	}
	return hit;
}

//puncho - PB3: the bundle's two offsets, moved out of Room_TraceLink unchanged so that an opening counts the same five
// segments: u = d x the axis d leans on least (the lowest such axis on a tie), v = d x u, each scaled to clearance, d the
// segment b - a. False for two probes at one point
bool Room_LinkBundle( const double a[3], const double b[3], double clearance, double u[3], double v[3] )
{
	double d[3];
	for( int k = 0; k < 3; k++ )
	{
		d[k] = b[k] - a[k];
	}
	int axis = 0;
	for( int k = 1; k < 3; k++ )
	{
		if( fabs( d[k] ) < fabs( d[axis] ) )
		{
			axis = k;
		}
	}
	double e[3] = { 0.0, 0.0, 0.0 };
	e[axis] = 1.0;
	u[0] = d[1] * e[2] - d[2] * e[1];
	u[1] = d[2] * e[0] - d[0] * e[2];
	u[2] = d[0] * e[1] - d[1] * e[0];
	v[0] = d[1] * u[2] - d[2] * u[1];
	v[1] = d[2] * u[0] - d[0] * u[2];
	v[2] = d[0] * u[1] - d[1] * u[0];
	const double uLength = sqrt( u[0] * u[0] + u[1] * u[1] + u[2] * u[2] );
	const double vLength = sqrt( v[0] * v[0] + v[1] * v[1] + v[2] * v[2] );
	if( !( uLength > 0.0 ) || !( vLength > 0.0 ) )
	{
		return false;
	}
	for( int k = 0; k < 3; k++ )
	{
		u[k] *= clearance / uLength;
		v[k] *= clearance / vLength;
	}
	return true;
}

/*
==================
Room_TraceLink

D2: the centre segment from probe a to probe b and four parallel to it, offset by the clearance along two unit vectors
perpendicular to it: u = d x the axis d leans on least (the lowest such axis on a tie), v = d x u. Clear on three at
least (PB1r1: and no offset pair both blocked): a link; else, with no wall on any: a door link; else blocked.
==================
*/
int Room_TraceLink( roomGrid_t& grid, const sndMeshProbe_t& from, const sndMeshProbe_t& to, double clearance )
{
	double a[3], b[3];
	for( int k = 0; k < 3; k++ )
	{
		a[k] = from.position[k];
		b[k] = to.position[k];
	}
	//puncho - PB3: the offsets from Room_LinkBundle, the same arithmetic as before
	double u[3], v[3];
	if( !Room_LinkBundle( a, b, clearance, u, v ) )
	{
		// two probes at one point: nothing lies between them
		return ACOUSTIC_LINK_CLEAR;
	}

	//puncho - PB1r1 (AXPB1C-1): a pair both blocked is a slit narrower than 2C across that axis (a vent band, a window
	// slit, the gap over a partition): three of five pass it, so clear needs neither pair both blocked.
	//puncho - PB1r1 (AXPB1P-2): the trace stops once no segment left can change the class, so the class is the one all
	// five give: clear when three are clear and each pair holds a clear one; blocked when a wall is seen and clear can no
	// longer be had (too few left, or a pair both blocked). A door needs all five (a later one may hit a wall)
	int clear = 0;
	int walls = 0;
	int state[ROOM_LINK_SEGMENTS] = { -1, -1, -1, -1, -1 };	// -1 not traced, 0 clear, 1 blocked
	for( int s = 0; s < ROOM_LINK_SEGMENTS; s++ )
	{
		// 0 the centre, then +u, -u, +v, -v
		const double* offset = ( s == 1 || s == 2 ) ? u : v;
		const double sign = ( s == 0 ) ? 0.0 : ( ( s == 1 || s == 3 ) ? 1.0 : -1.0 );
		double sa[3], sb[3];
		for( int k = 0; k < 3; k++ )
		{
			sa[k] = a[k] + sign * offset[k];
			sb[k] = b[k] + sign * offset[k];
		}
		const int hit = RoomGrid_Segment( grid, sa, sb );
		state[s] = ( hit != 0 ) ? 1 : 0;
		clear += ( hit == 0 ) ? 1 : 0;
		walls += ( ( hit & 1 ) != 0 ) ? 1 : 0;

		const bool pairUClear = state[1] == 0 || state[2] == 0;
		const bool pairVClear = state[3] == 0 || state[4] == 0;
		const bool slit = ( state[1] == 1 && state[2] == 1 ) || ( state[3] == 1 && state[4] == 1 );
		if( clear >= ROOM_LINK_CLEAR_MIN && pairUClear && pairVClear )
		{
			return ACOUSTIC_LINK_CLEAR;
		}
		if( walls > 0 && ( clear + ( ROOM_LINK_SEGMENTS - 1 - s ) < ROOM_LINK_CLEAR_MIN || slit ) )
		{
			return ACOUSTIC_LINK_BLOCKED;
		}
	}
	// all five traced and not clear, with no wall: a door's plugs only
	return ( walls == 0 ) ? ACOUSTIC_LINK_DOOR : ACOUSTIC_LINK_BLOCKED;
}

//puncho start - CR1 (DR-768, CR-DESIGN 3)
/*
==================
Room_NeckTest

(4a) one clear link from probe a to probe b. u and v are the bundle's two directions (Room_LinkBundle's, unit), h a
quarter of the probe spacing; over the window's offsets o = i h u + j h v, i and j in -ROOM_NECK_HALF..ROOM_NECK_HALF:
sideA when a to a + o is clear (RoomGrid_Segment 0: a door plug blocks as a wall does), sideB likewise from b, through
when both are and a + o to b + o is clear. through h^2 is the free area straight through the link, sideA h^2 and sideB
h^2 the free sections its two ends see in the same window. A neck when 100 through <= neck * sideA and 100 through <=
neck * sideB (neck in hundredths, integers). counts gets through, sideA and sideB. Two probes at one point: no neck
==================
*/
static bool Room_NeckTest( roomGrid_t& grid, const sndMeshProbe_t& from, const sndMeshProbe_t& to, double h, int neck, int counts[3] )
{
	double a[3], b[3];
	for( int k = 0; k < 3; k++ )
	{
		a[k] = from.position[k];
		b[k] = to.position[k];
	}
	counts[0] = counts[1] = counts[2] = 0;
	double u[3], v[3];
	if( !Room_LinkBundle( a, b, 1.0, u, v ) )
	{
		return false;
	}
	for( int i = -ROOM_NECK_HALF; i <= ROOM_NECK_HALF; i++ )
	{
		for( int j = -ROOM_NECK_HALF; j <= ROOM_NECK_HALF; j++ )
		{
			const double stepU = ( double )i * h;
			const double stepV = ( double )j * h;
			double atA[3], atB[3];
			for( int k = 0; k < 3; k++ )
			{
				const double o = stepU * u[k] + stepV * v[k];
				atA[k] = a[k] + o;
				atB[k] = b[k] + o;
			}
			const bool sideA = ( RoomGrid_Segment( grid, a, atA ) == 0 );
			const bool sideB = ( RoomGrid_Segment( grid, b, atB ) == 0 );
			counts[1] += sideA ? 1 : 0;
			counts[2] += sideB ? 1 : 0;
			if( sideA && sideB && RoomGrid_Segment( grid, atA, atB ) == 0 )
			{
				counts[0]++;
				//puncho - CR3 r5 (AXG-N-6, DR-786): past neck * ROOM_NECK_SAMPLES / 100 through, no side count (at most
				// ROOM_NECK_SAMPLES) can make it a neck: the answer is false, and only a cut link's counts are read (for the log)
				if( 100 * counts[0] > neck * ROOM_NECK_SAMPLES )
				{
					return false;
				}
			}
		}
	}
	return 100 * counts[0] <= neck * counts[1] && 100 * counts[0] <= neck * counts[2];
}
//puncho end

/*
===============================================================================

	Links: every probe's lattice cell, as Stage A computes it (acoustic_probes.cpp AcousticProbes_Cell, float), the
	probes sorted by cell, and each pair of probes whose cells touch, once, from the lower index.

===============================================================================
*/

class idSortRoomLink : public idSort_Quick< acousticLink_t, idSortRoomLink >
{
public:
	int Compare( const acousticLink_t& x, const acousticLink_t& y ) const
	{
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

// the first entry of sorted whose cell is not below cell
int Room_LowerBound( const roomCell_t* sorted, int num, const int32 cell[3] )
{
	int lo = 0;
	int hi = num;
	while( lo < hi )
	{
		const int mid = lo + ( hi - lo ) / 2;
		if( Room_CompareCell( sorted[mid].cell, cell ) < 0 )
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

// the pairs ( p, q ), p < q, whose cells touch; links NULL counts them only
//puncho - PB1r1 (AXPB1M-1): counted in int64: many probes in one cell (a crafted .sndmesh) pass int; the caller
// refuses a count past ROOM_MAX_COUNT before it allocates, so the second pass's indices fit
static int64 Room_Pairs( const roomCell_t* sorted, const roomCell_t* byProbe, int numProbes, acousticLink_t* links )
{
	int64 num = 0;
	for( int p = 0; p < numProbes; p++ )
	{
		for( int dz = -1; dz <= 1; dz++ )
		{
			for( int dy = -1; dy <= 1; dy++ )
			{
				for( int dx = -1; dx <= 1; dx++ )
				{
					const int32 cell[3] = { byProbe[p].cell[0] + dx, byProbe[p].cell[1] + dy, byProbe[p].cell[2] + dz };
					for( int i = Room_LowerBound( sorted, numProbes, cell ); i < numProbes && Room_CompareCell( sorted[i].cell, cell ) == 0; i++ )
					{
						if( sorted[i].probe <= p )
						{
							continue;
						}
						if( links != NULL )
						{
							links[num].a = p;
							links[num].b = sorted[i].probe;
							links[num].type = ACOUSTIC_LINK_BLOCKED;
						}
						num++;
					}
				}
			}
		}
	}
	return num;
}

/*
===============================================================================

	Records. A set of probes, ascending, is estimated as an area's mean is (AcousticAreaDefaults): the histograms read
	as AcousticAreaSums_AddProbe reads them, summed in double in that order, divided by the count; the mean goes to
	AcousticEstimateProbe, the estimator of each probe's own record, as floats. The statistics as the same mean:
	segments and segmentMm each summed and divided by the count, the shortest ceiling path. One probe alone gets its
	own record exactly.

===============================================================================
*/

static double Room_Sample( double v )
{
	return ( v >= ROOM_SAMPLE_MIN && v <= ROOM_SAMPLE_MAX ) ? v : 0.0;
}

static void Room_EstimateMean( const acousticRoomsInput_t& in, const int* members, int count, double* sum, float* mean, sndReverb_t& reverb )
{
	const int values = SND_NUM_BANDS * Max( in.numBins, 0 );
	for( int i = 0; i < values; i++ )
	{
		sum[i] = 0.0;
	}
	uint64 segments = 0;
	uint64 segmentMm = 0;
	uint64 ceilingPathMm = ACOUSTIC_CEILING_NONE;
	for( int m = 0; m < count; m++ )
	{
		const int probe = members[m];
		const float* histogram = in.histograms + ( size_t )probe * in.histogramStride;
		for( int i = 0; i < values; i++ )
		{
			sum[i] += Room_Sample( histogram[i] );
		}
		const acousticRoomStats_t& stats = in.stats[probe];
		segments += stats.segments;
		segmentMm += stats.segmentMm;
		ceilingPathMm = Min( ceilingPathMm, stats.ceilingPathMm );
	}
	const uint64 n = ( uint64 )Max( count, 1 );
	for( int i = 0; i < values; i++ )
	{
		mean[i] = ( float )( sum[i] / ( double )n );
	}
	AcousticEstimateProbe( mean, in.numBins, ( uint32 )( segments / n ), segmentMm / n, ceilingPathMm, reverb );
}

static int Room_Steps( float value, double step )
{
	return ( int )floor( value / step + 0.5 );
}

/*
===============================================================================

	Rooms: a union-find over probes whose root is the room's lowest probe; every union keeps the lower root. The
	spread of each union is kept at its root, in quantisation steps, with a member chain.

===============================================================================
*/

struct roomSpread_t
{
	int			decayMin, decayMax;
	int			sizeMin, sizeMax;
	int			lateMin, lateMax;
	int			probes;
	int			lastMember;
};

struct roomPair_t
{
	int32		a;
	int32		b;
	int64		decayHigh;
	int64		decayLow;
};

// by the pair's decay ratio, cross-multiplied, ties to ( a, b ), as the zone builder's idSortZonePairByScore
class idSortRoomPairByScore : public idSort_Quick< roomPair_t, idSortRoomPairByScore >
{
public:
	int Compare( const roomPair_t& x, const roomPair_t& y ) const
	{
		const int64 left = x.decayHigh * y.decayLow;
		const int64 right = y.decayHigh * x.decayLow;
		if( left != right )
		{
			return ( left < right ) ? -1 : 1;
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

//puncho - PB1r1 (AXPB1C-3): by ( a, b ) alone, so step 5b's room pairs are made unique before their scores
class idSortRoomPairByIds : public idSort_Quick< roomPair_t, idSortRoomPairByIds >
{
public:
	int Compare( const roomPair_t& x, const roomPair_t& y ) const
	{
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

// one build's working state; every array is one of AcousticRooms_Build's temporaries
struct roomBuild_t
{
	int					numProbes;
	const int*			zone;			// per probe
	const int*			adjFirst;		// numProbes + 1: clear links inside one zone, each probe's list ascending
	const int*			adj;
	int*				parent;
	int*				nextMember;
	roomSpread_t*		spread;
	int*				mark;			// per root: the last neighbour search that met it
	int					markId;
	int*				zoneRooms;		// per zone: its rooms now
	const sndRoomLimits_t*	limits;		//puncho - PB4 (D9): never NULL here (AcousticRooms_Build gives the defaults)
};

//puncho - PB1r1 (AXPB1C-3): the six spread fields of a union, for the probes' spread (Room_Union) and step 5b's
static void Room_MergeSpread( roomSpread_t& k, const roomSpread_t& g )
{
	k.decayMin = Min( k.decayMin, g.decayMin );
	k.decayMax = Max( k.decayMax, g.decayMax );
	k.sizeMin = Min( k.sizeMin, g.sizeMin );
	k.sizeMax = Max( k.sizeMax, g.sizeMax );
	k.lateMin = Min( k.lateMin, g.lateMin );
	k.lateMax = Max( k.lateMax, g.lateMax );
}

//puncho - PB1r1 (AXPB1C-3): the union of x and y within D3's three limits (acoustic_estimate.cpp:806-831); step 4's
// test, and step 5b's
//puncho - PB4 (D9): the limits the map asked for, the ratios over 100: 100 * max <= 120 * min is 10 * max <= 12 * min on
// the same int64 steps, so the defaults decide every pair as build 149's constants did
static bool Room_WithinLimits( const sndRoomLimits_t& limits, const roomSpread_t& x, const roomSpread_t& y )
{
	const int64 decayMin = Min( x.decayMin, y.decayMin );
	const int64 decayMax = Max( x.decayMax, y.decayMax );
	const int64 sizeMin = Min( x.sizeMin, y.sizeMin );
	const int64 sizeMax = Max( x.sizeMax, y.sizeMax );
	return 100 * decayMax <= ( int64 )limits.decayRatio * decayMin && 100 * sizeMax <= ( int64 )limits.sizeRatio * sizeMin
		   && Max( x.lateMax, y.lateMax ) - Min( x.lateMin, y.lateMin ) <= limits.lateSteps;
}

static void Room_Union( roomBuild_t& build, int rootA, int rootB )
{
	const int keep = Min( rootA, rootB );
	const int gone = Max( rootA, rootB );
	roomSpread_t& k = build.spread[keep];
	const roomSpread_t& g = build.spread[gone];
	Room_MergeSpread( k, g );	//puncho - PB1r1
	k.probes += g.probes;
	build.nextMember[k.lastMember] = gone;
	k.lastMember = g.lastMember;
	build.parent[gone] = keep;
	build.zoneRooms[build.zone[keep]]--;
}

// true when room a's union with x is more alike than room b's: the smaller mid-decay ratio, then the smaller late
// spread, then the smaller room-size ratio, then the lower root
static bool Room_MoreAlike( const roomSpread_t& x, const roomSpread_t& a, int rootA, const roomSpread_t& b, int rootB )
{
	const int64 aHigh = Max( x.decayMax, a.decayMax );
	const int64 aLow = Min( x.decayMin, a.decayMin );
	const int64 bHigh = Max( x.decayMax, b.decayMax );
	const int64 bLow = Min( x.decayMin, b.decayMin );
	if( aHigh * bLow != bHigh * aLow )
	{
		return aHigh * bLow < bHigh * aLow;
	}
	const int aLate = Max( x.lateMax, a.lateMax ) - Min( x.lateMin, a.lateMin );
	const int bLate = Max( x.lateMax, b.lateMax ) - Min( x.lateMin, b.lateMin );
	if( aLate != bLate )
	{
		return aLate < bLate;
	}
	const int64 aSizeHigh = Max( x.sizeMax, a.sizeMax );
	const int64 aSizeLow = Min( x.sizeMin, a.sizeMin );
	const int64 bSizeHigh = Max( x.sizeMax, b.sizeMax );
	const int64 bSizeLow = Min( x.sizeMin, b.sizeMin );
	if( aSizeHigh * bSizeLow != bSizeHigh * aSizeLow )
	{
		return aSizeHigh * bSizeLow < bSizeHigh * aSizeLow;
	}
	return rootA < rootB;
}

// the most alike room joined to room root by a clear link, -1 none (the links are inside one zone)
//puncho - PB4: alike by likeness, a spread a root: build.spread (the smoothed records, build 149's every choice) or the
// rooms' mean raw records (step 5 with acoustic_roomFoldByRecord). Room_MoreAlike is a strict total order, so the choice
// does not depend on the order the rooms are met
static int Room_BestLinked( roomBuild_t& build, const roomSpread_t* likeness, int root )
{
	build.markId++;
	int best = -1;
	for( int member = root; member != -1; member = build.nextMember[member] )
	{
		for( int j = build.adjFirst[member]; j < build.adjFirst[member + 1]; j++ )
		{
			const int other = Room_Find( build.parent, build.adj[j] );
			if( other == root || build.mark[other] == build.markId )
			{
				continue;
			}
			build.mark[other] = build.markId;
			if( best == -1 || Room_MoreAlike( likeness[root], likeness[other], other, likeness[best], best ) )
			{
				best = other;
			}
		}
	}
	return best;
}

// the most alike other room of root's zone, linked or not, -1 none
static int Room_BestInZone( roomBuild_t& build, const roomSpread_t* likeness, int root )
{
	int best = -1;
	for( int other = 0; other < build.numProbes; other++ )
	{
		if( other == root || build.parent[other] != other || build.zone[other] != build.zone[root] )
		{
			continue;
		}
		if( best == -1 || Room_MoreAlike( likeness[root], likeness[other], other, likeness[best], best ) )
		{
			best = other;
		}
	}
	return best;
}

//puncho start - PB4 (AXPB1P-5): the cap's rooms by ( probes, root ), sorted once a fold pass
struct roomSize_t
{
	int32		probes;
	int32		root;
};

class idSortRoomSize : public idSort_Quick< roomSize_t, idSortRoomSize >
{
public:
	int Compare( const roomSize_t& x, const roomSize_t& y ) const
	{
		if( x.probes != y.probes )
		{
			return ( x.probes < y.probes ) ? -1 : 1;
		}
		if( x.root != y.root )
		{
			return ( x.root < y.root ) ? -1 : 1;
		}
		return 0;
	}
};

// the first place in list[0, num) whose ( probes, root ) is not below the key's: the key's own place when it is listed
static int Room_SizePlace( const roomSize_t* list, int num, int probes, int root )
{
	int low = 0;
	int high = num;
	while( low < high )
	{
		const int mid = low + ( high - low ) / 2;
		if( list[mid].probes < probes || ( list[mid].probes == probes && list[mid].root < root ) )
		{
			low = mid + 1;
		}
		else
		{
			high = mid;
		}
	}
	return low;
}

/*
==================
Room_CapFolds

Trap 2: while more than limit rooms remain (rooms, the count now), the smallest room (fewest probes, the lowest root on
a tie) of zone onlyZone, or of any zone with two rooms at least when onlyZone is -1, folds into its most alike linked
neighbour, else into the most alike room of its zone: the cap holds whatever the walls (PB1r1, AXPB1C-2: always the
smallest room). Returns the rooms left.
//puncho - PB4 (AXPB1P-5): Room_FoldSmallest scanned every probe for the smallest room on every fold. The rooms are now
sorted by ( probes, root ) once a pass and kept sorted: a fold takes the list's head (a room whose zone is down to one,
which never grows again, is dropped there), removes the head and its target and puts their union back at its place, so
every fold is the one the scan made, in the same order
==================
*/
static int Room_CapFolds( roomBuild_t& build, int onlyZone, int rooms, int limit, acousticRooms_t& out )
{
	if( rooms <= limit )
	{
		return rooms;
	}
	idTempArray<roomSize_t> list( ( unsigned int )Max( build.numProbes, 1 ) );
	int num = 0;
	for( int r = 0; r < build.numProbes; r++ )
	{
		if( build.parent[r] == r && ( onlyZone < 0 || build.zone[r] == onlyZone ) )
		{
			list[num].probes = build.spread[r].probes;
			list[num].root = r;
			num++;
		}
	}
	idSortRoomSize().Sort( list.Ptr(), ( unsigned int )num );
	while( rooms > limit && num > 0 )
	{
		const int smallest = list[0].root;
		if( build.zoneRooms[build.zone[smallest]] < 2 )
		{
			memmove( list.Ptr(), list.Ptr() + 1, ( size_t )( num - 1 ) * sizeof( roomSize_t ) );
			num--;
			continue;
		}
		int target = Room_BestLinked( build, build.spread, smallest );
		if( target == -1 )
		{
			// a room with no clear link (rare: a sealed one): the scan in ascending root, as before, one pass over parent
			target = Room_BestInZone( build, build.spread, smallest );
			if( target == -1 )
			{
				break;
			}
			out.numUnlinkedFolds++;
		}
		const int at = Room_SizePlace( list.Ptr(), num, build.spread[target].probes, target );
		assert( at > 0 && at < num && list[at].root == target );
		memmove( list.Ptr() + at, list.Ptr() + at + 1, ( size_t )( num - at - 1 ) * sizeof( roomSize_t ) );
		memmove( list.Ptr(), list.Ptr() + 1, ( size_t )( num - 2 ) * sizeof( roomSize_t ) );
		num -= 2;
		Room_Union( build, smallest, target );
		const int keep = Min( smallest, target );
		const int place = Room_SizePlace( list.Ptr(), num, build.spread[keep].probes, keep );
		memmove( list.Ptr() + place + 1, list.Ptr() + place, ( size_t )( num - place ) * sizeof( roomSize_t ) );
		list[place].probes = build.spread[keep].probes;
		list[place].root = keep;
		num++;
		out.numCapFolds++;
		rooms--;
	}
	return rooms;
}
//puncho end

//puncho - PB4 (the doorway strip): the record spreads made a function of their own, for step 5 with acoustic_roomFoldByRecord
// too: each probe's root in rootOf, and at each root its room's mean raw record as one point of a spread
static void Room_RecordSpreads( const acousticRoomsInput_t& in, roomBuild_t& build, double* sum, float* mean, int* rootOf, roomSpread_t* recordSpread )
{
	const int numProbes = build.numProbes;
	// each room's members ascending (a counting sort by root), then its record as one point of a spread
	idTempArray<int> rootFirst( ( unsigned int )numProbes + 1 );
	idTempArray<int> rootProbes( ( unsigned int )Max( numProbes, 1 ) );
	for( int p = 0; p <= numProbes; p++ )
	{
		rootFirst[p] = 0;
	}
	for( int p = 0; p < numProbes; p++ )
	{
		rootOf[p] = Room_Find( build.parent, p );
		rootFirst[rootOf[p] + 1]++;
	}
	for( int p = 0; p < numProbes; p++ )
	{
		rootFirst[p + 1] += rootFirst[p];
	}
	{
		idTempArray<int> fill( ( unsigned int )Max( numProbes, 1 ) );
		for( int p = 0; p < numProbes; p++ )
		{
			fill[p] = rootFirst[p];
		}
		for( int p = 0; p < numProbes; p++ )
		{
			rootProbes[fill[rootOf[p]]++] = p;
		}
	}
	for( int r = 0; r < numProbes; r++ )
	{
		if( build.parent[r] != r )
		{
			continue;
		}
		sndReverb_t record;
		Room_EstimateMean( in, rootProbes.Ptr() + rootFirst[r], rootFirst[r + 1] - rootFirst[r], sum, mean, record );
		roomSpread_t& s = recordSpread[r];
		memset( &s, 0, sizeof( s ) );
		s.decayMin = s.decayMax = Room_Steps( record.decayTime[1], ROOM_STEP_SECONDS );
		s.sizeMin = s.sizeMax = Room_Steps( record.roomSize, ROOM_STEP_METRES );
		s.lateMin = s.lateMax = Room_Steps( record.lateDb, ROOM_STEP_DB );
	}
}

/*
==================
Room_RecordMerge

//puncho - PB1r1 (AXPB1C-3): (5b) the rooms merge again on each room's mean raw record (the record the log prints): the
smoothing reaches through an opening, so the short-tail side's probes beside it can leave step 4 as a strip room whose
own record is its body's. The clear-linked room pairs of one zone, made unique, by ( decay ratio, a, b ); the union's
spread of the rooms' records tested with step 4's limits; the lower root kept.
//puncho - PB1r2 (AXPB1C-R1-1): the block made a function, called before step 5 and after it (order 4, 5b, 5, 5b), so a
strip of 1 to 3 probes meets its own side here before step 5 can fold it into the far one. numAdj bounds the pairs (one a
clear link inside a zone); sum and mean are Room_EstimateMean's scratch
==================
*/
//puncho - CR1 (DR-768, CR-DESIGN 3): neck, Room_ByRays' mark a link: a pair is never collected across a ROOM_NECK_CUT link,
// or the parts the cut made (within every limit on their raw records, as te_stairs' twins) would join again at once
static void Room_RecordMerge( const acousticRoomsInput_t& in, roomBuild_t& build, int numAdj, double* sum, float* mean, acousticRooms_t& out,
							  const byte* neck )
{
	const int numProbes = build.numProbes;
	const int* zone = build.zone;
	idTempArray<int> rootOf( ( unsigned int )Max( numProbes, 1 ) );
	idTempArray<roomSpread_t> recordSpread( ( unsigned int )Max( numProbes, 1 ) );
	Room_RecordSpreads( in, build, sum, mean, rootOf.Ptr(), recordSpread.Ptr() );	//puncho - PB4: the block above, moved

	idTempArray<roomPair_t> roomPairs( ( unsigned int )Max( numAdj / 2, 1 ) );
	int numRoomPairs = 0;
	for( int i = 0; i < out.numLinks; i++ )
	{
		const acousticLink_t& link = out.links[i];
		if( link.type != ACOUSTIC_LINK_CLEAR || zone[link.a] != zone[link.b] || rootOf[link.a] == rootOf[link.b] || neck[i] == ROOM_NECK_CUT )	//puncho - CR1
		{
			continue;
		}
		roomPair_t& pair = roomPairs[numRoomPairs++];
		pair.a = Min( rootOf[link.a], rootOf[link.b] );
		pair.b = Max( rootOf[link.a], rootOf[link.b] );
		pair.decayHigh = 0;		//puncho - PB2b (AXPB2AP-3): set below; no indeterminate bytes through the sort and the copy
		pair.decayLow = 0;
	}
	idSortRoomPairByIds().Sort( roomPairs.Ptr(), ( unsigned int )numRoomPairs );
	int numUnique = 0;
	for( int i = 0; i < numRoomPairs; i++ )
	{
		if( numUnique == 0 || roomPairs[i].a != roomPairs[numUnique - 1].a || roomPairs[i].b != roomPairs[numUnique - 1].b )
		{
			roomPairs[numUnique++] = roomPairs[i];
		}
	}
	for( int i = 0; i < numUnique; i++ )
	{
		roomPair_t& pair = roomPairs[i];
		pair.decayHigh = Max( recordSpread[pair.a].decayMin, recordSpread[pair.b].decayMin );
		pair.decayLow = Min( recordSpread[pair.a].decayMin, recordSpread[pair.b].decayMin );
	}
	idSortRoomPairByScore().Sort( roomPairs.Ptr(), ( unsigned int )numUnique );
	for( int i = 0; i < numUnique; i++ )
	{
		const int rootA = Room_Find( build.parent, roomPairs[i].a );
		const int rootB = Room_Find( build.parent, roomPairs[i].b );
		if( rootA == rootB || !Room_WithinLimits( *build.limits, recordSpread[rootA], recordSpread[rootB] ) )	//puncho - PB4: the map's limits
		{
			continue;
		}
		Room_MergeSpread( recordSpread[Min( rootA, rootB )], recordSpread[Max( rootA, rootB )] );
		Room_Union( build, rootA, rootB );
		out.numRecordMerges++;
	}
}

//puncho start - CR1 (DR-768, CR-DESIGN 3): the cut's parts, a union-find of their own: the lower root kept (a part's root is its
// lowest probe), the probe counts summed; false when a and b lie in one part already
static bool Room_PartJoin( int* part, int* partProbes, int a, int b )
{
	const int rootA = Room_Find( part, a );
	const int rootB = Room_Find( part, b );
	if( rootA == rootB )
	{
		return false;
	}
	part[Max( rootA, rootB )] = Min( rootA, rootB );
	partProbes[Min( rootA, rootB )] += partProbes[Max( rootA, rootB )];
	return true;
}

/*
==================
Room_NeckCut

(4b) each room step 4 made splits into the parts its clear links that are no necks connect (connection only, no likeness).
In a room of two parts or more a part under minProbes joins the part across its lowest-numbered neck link: the links are
walked in ascending ( a, b ), each joining a part still under minProbes to the one across it, until a pass joins none (a
room is connected by its clear links, so a small part always has such a link). A room left with two parts or more becomes
them: each part a room of build's union, its root its lowest probe, its spread its probes' own (step 3's, probeSpread), its
member chain ascending; its zone counts the parts less one more rooms. Each neck link between two parts is marked
ROOM_NECK_CUT. A room with no neck inside it, or whose necks leave one part of minProbes or more, is left as step 4 left it
==================
*/
static void Room_NeckCut( roomBuild_t& build, const acousticLink_t* links, int numLinks, byte* neck, const roomSpread_t* probeSpread, int minProbes,
						  acousticRooms_t& out )
{
	const int numProbes = build.numProbes;
	idTempArray<int> roomOf( ( unsigned int )Max( numProbes, 1 ) );		// each probe's room after step 4
	idTempArray<int> part( ( unsigned int )Max( numProbes, 1 ) );
	idTempArray<int> partProbes( ( unsigned int )Max( numProbes, 1 ) );
	idTempArray<int> roomParts( ( unsigned int )Max( numProbes, 1 ) );		// at each room's root
	for( int p = 0; p < numProbes; p++ )
	{
		roomOf[p] = Room_Find( build.parent, p );
		part[p] = p;
		partProbes[p] = 1;
		roomParts[p] = 0;
	}
	// the parts: the clear links that are no necks, inside one room (so inside one zone)
	for( int i = 0; i < numLinks; i++ )
	{
		const acousticLink_t& link = links[i];
		if( link.type == ACOUSTIC_LINK_CLEAR && neck[i] == 0 && roomOf[link.a] == roomOf[link.b] )
		{
			Room_PartJoin( part.Ptr(), partProbes.Ptr(), link.a, link.b );
		}
	}
	bool anySplit = false;
	for( int p = 0; p < numProbes; p++ )
	{
		if( Room_Find( part.Ptr(), p ) == p )
		{
			roomParts[roomOf[p]]++;
			anySplit = anySplit || roomParts[roomOf[p]] > 1;
		}
	}
	if( !anySplit )
	{
		return;
	}
	// the small parts join across their lowest-numbered neck link
	for( bool joined = true; joined; )
	{
		joined = false;
		for( int i = 0; i < numLinks; i++ )
		{
			const acousticLink_t& link = links[i];
			if( neck[i] == 0 || roomOf[link.a] != roomOf[link.b] )
			{
				continue;
			}
			const int rootA = Room_Find( part.Ptr(), link.a );
			const int rootB = Room_Find( part.Ptr(), link.b );
			if( rootA == rootB || ( partProbes[rootA] >= minProbes && partProbes[rootB] >= minProbes ) )
			{
				continue;
			}
			Room_PartJoin( part.Ptr(), partProbes.Ptr(), link.a, link.b );
			roomParts[roomOf[link.a]]--;
			out.numNeckSmallJoined++;
			joined = true;
		}
	}
	// the rooms left in two parts or more become them, their members walked ascending: a part's root comes first
	for( int r = 0; r < numProbes; r++ )
	{
		if( roomOf[r] == r && roomParts[r] > 1 )
		{
			out.numNeckRoomsCut++;
			out.numNeckParts += roomParts[r];
			build.zoneRooms[build.zone[r]] += roomParts[r] - 1;
		}
	}
	for( int p = 0; p < numProbes; p++ )
	{
		if( roomParts[roomOf[p]] < 2 )
		{
			continue;
		}
		const int root = Room_Find( part.Ptr(), p );
		build.nextMember[p] = -1;
		build.parent[p] = root;
		if( root == p )
		{
			build.spread[p] = probeSpread[p];		// probes 1, lastMember p
			continue;
		}
		roomSpread_t& s = build.spread[root];
		Room_MergeSpread( s, probeSpread[p] );
		s.probes++;
		build.nextMember[s.lastMember] = p;
		s.lastMember = p;
	}
	for( int i = 0; i < numLinks; i++ )
	{
		const acousticLink_t& link = links[i];
		if( neck[i] != 0 && roomOf[link.a] == roomOf[link.b] && roomParts[roomOf[link.a]] > 1 &&
				Room_Find( part.Ptr(), link.a ) != Room_Find( part.Ptr(), link.b ) )
		{
			neck[i] = ROOM_NECK_CUT;
		}
	}
}
//puncho end

// the rooms' order after the zones' own: by zone, then lowest probe
struct roomExtra_t
{
	int32		zone;
	int32		root;
};

class idSortRoomExtra : public idSort_Quick< roomExtra_t, idSortRoomExtra >
{
public:
	int Compare( const roomExtra_t& x, const roomExtra_t& y ) const
	{
		if( x.zone != y.zone )
		{
			return ( x.zone < y.zone ) ? -1 : 1;
		}
		if( x.root != y.root )
		{
			return ( x.root < y.root ) ? -1 : 1;
		}
		return 0;
	}
};

/*
==================
Room_ByRays

Steps (1) to (7) with acoustic_rooms 1: fills out.links and its counts, out.numRooms, and probeRoom with the room ids.
//puncho - PB1r1: NULL, or why the rooms cannot be counted (AXPB1M-1). numProbes and numZones are the caller's clamped
counts, never in's (AXPB1M-2). The pairs come first and the grid spans only them (AXPB1P-1); the cell lists, the sort
and the grid live only through the trace (AXPB1P-3)
//puncho - PB4 (D9): limits, the map's (AcousticRooms_Build gives the defaults for in.limits NULL)
==================
*/
static const char* Room_ByRays( const acousticRoomsInput_t& in, const sndRoomLimits_t& limits, int numProbes, int numZones, const int* zone, acousticRooms_t& out )
{
	// (2a) the pairs, from each probe's lattice cell
	{
		idTempArray<roomCell_t> byProbe( ( unsigned int )Max( numProbes, 1 ) );
		idTempArray<roomCell_t> sorted( ( unsigned int )Max( numProbes, 1 ) );
		for( int p = 0; p < numProbes; p++ )
		{
			for( int k = 0; k < 3; k++ )
			{
				byProbe[p].cell[k] = ( int32 )floorf( in.probes[p].position[k] / in.spacing[k] );
			}
			byProbe[p].probe = p;
			sorted[p] = byProbe[p];
		}
		idSortRoomCell().Sort( sorted.Ptr(), ( unsigned int )numProbes );
		const int64 numPairs = Room_Pairs( sorted.Ptr(), byProbe.Ptr(), numProbes, NULL );
		if( numPairs > ROOM_MAX_COUNT )
		{
			return "more than INT_MAX / 2 probe pairs share a cell or its neighbours";
		}
		out.numLinks = ( int )numPairs;
		out.links = ( acousticLink_t* )Mem_ClearedAlloc( ( size_t )Max( out.numLinks, 1 ) * sizeof( acousticLink_t ), TAG_TOOLS );
		Room_Pairs( sorted.Ptr(), byProbe.Ptr(), numProbes, out.links );
	}
	idSortRoomLink().Sort( out.links, ( unsigned int )out.numLinks );

	//puncho start - CR1 (DR-768, CR-DESIGN 3): each link's mark (0, ROOM_NECK, ROOM_NECK_CUT) and, for each one tested, its three
	// counts packed ( through << 16 ) | ( sideA << 8 ) | sideB (each at most ROOM_NECK_SAMPLES) for the log
	//puncho - CR3 r5 (AXG-N-6): whole for a neck (every cut link is one); a link Room_NeckTest ends early keeps partial counts, never read
	idTempArray<byte> neck( ( unsigned int )Max( out.numLinks, 1 ) );
	idTempArray<int> neckCounts( ( unsigned int )Max( out.numLinks, 1 ) );
	memset( neck.Ptr(), 0, ( size_t )Max( out.numLinks, 1 ) * sizeof( byte ) );
	memset( neckCounts.Ptr(), 0, ( size_t )Max( out.numLinks, 1 ) * sizeof( int ) );
	const double neckStep = 0.25 * ( double )in.spacing[0];		// h = S / 4
	out.neckRatio = limits.neck;
	//puncho end

	// (1) the grid over the linked probes, widened by the clearance and a margin (every segment end inside it), and
	// (2b) the links traced in ascending ( a, b ). No link: no grid
	if( out.numLinks > 0 )
	{
		double boxMins[3], boxMaxs[3];
		for( int k = 0; k < 3; k++ )
		{
			boxMins[k] = in.probes[out.links[0].a].position[k];
			boxMaxs[k] = boxMins[k];
		}
		for( int i = 0; i < out.numLinks; i++ )
		{
			for( int k = 0; k < 3; k++ )
			{
				boxMins[k] = Min( boxMins[k], Min( ( double )in.probes[out.links[i].a].position[k], ( double )in.probes[out.links[i].b].position[k] ) );
				boxMaxs[k] = Max( boxMaxs[k], Max( ( double )in.probes[out.links[i].a].position[k], ( double )in.probes[out.links[i].b].position[k] ) );
			}
		}
		//puncho - CR1 (DR-768): with the neck test on, past the window's reach too (|o| <= ROOM_NECK_HALF h sqrt( 2 )), so every
		// window point lies inside and no triangle a window segment can meet is left out; off, the box of build 178
		const double clearance = ( double )in.clearance;
		const double widen = ( ( limits.neck > 0 ) ? Max( clearance, ( double )ROOM_NECK_HALF * neckStep * sqrt( 2.0 ) ) : clearance ) + ROOM_GRID_MARGIN;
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
		out.gridCellSize = grid.cellSize;
		for( int i = 0; i < out.numLinks; i++ )
		{
			acousticLink_t& link = out.links[i];
			link.type = Room_TraceLink( grid, in.probes[link.a], in.probes[link.b], ( double )in.clearance );
			out.numClear += ( link.type == ACOUSTIC_LINK_CLEAR ) ? 1 : 0;
			out.numDoor += ( link.type == ACOUSTIC_LINK_DOOR ) ? 1 : 0;
			out.numBlocked += ( link.type == ACOUSTIC_LINK_BLOCKED ) ? 1 : 0;
		}
		//puncho start - CR1 (DR-768, CR-DESIGN 3): (4a) every clear link inside one zone, ascending ( a, b ), while the grid lives
		if( limits.neck > 0 )
		{
			for( int i = 0; i < out.numLinks; i++ )
			{
				const acousticLink_t& link = out.links[i];
				if( link.type != ACOUSTIC_LINK_CLEAR || zone[link.a] != zone[link.b] )
				{
					continue;
				}
				int counts[3];
				neck[i] = Room_NeckTest( grid, in.probes[link.a], in.probes[link.b], neckStep, limits.neck, counts ) ? ROOM_NECK : 0;
				neckCounts[i] = ( counts[0] << 16 ) | ( counts[1] << 8 ) | counts[2];
				out.numNeckTested++;
				out.numNecks += ( neck[i] != 0 ) ? 1 : 0;
			}
		}
		//puncho end
	}

	// the clear links inside one zone, both ways. Walking the links in ( a, b ) order puts each probe's lower
	// neighbours first, ascending, then its higher ones, ascending: every list is ascending
	//puncho - PB1r1 (AXPB1M-1): the entries counted in int64 and refused past ROOM_MAX_COUNT before the prefix sums
	idTempArray<int> adjFirst( ( unsigned int )numProbes + 1 );
	for( int p = 0; p <= numProbes; p++ )
	{
		adjFirst[p] = 0;
	}
	int64 numAdj64 = 0;
	for( int i = 0; i < out.numLinks; i++ )
	{
		const acousticLink_t& link = out.links[i];
		if( link.type == ACOUSTIC_LINK_CLEAR && zone[link.a] == zone[link.b] )
		{
			adjFirst[link.a + 1]++;
			adjFirst[link.b + 1]++;
			numAdj64 += 2;
		}
	}
	if( numAdj64 > ROOM_MAX_COUNT )
	{
		return "more than INT_MAX / 2 clear link ends inside the zones";
	}
	const int numAdj = ( int )numAdj64;
	int maxDegree = 0;
	for( int p = 0; p < numProbes; p++ )
	{
		maxDegree = Max( maxDegree, adjFirst[p + 1] );
		adjFirst[p + 1] += adjFirst[p];
	}
	idTempArray<int> adj( ( unsigned int )Max( numAdj, 1 ) );
	{
		idTempArray<int> fill( ( unsigned int )Max( numProbes, 1 ) );
		for( int p = 0; p < numProbes; p++ )
		{
			fill[p] = adjFirst[p];
		}
		for( int i = 0; i < out.numLinks; i++ )
		{
			const acousticLink_t& link = out.links[i];
			if( link.type == ACOUSTIC_LINK_CLEAR && zone[link.a] == zone[link.b] )
			{
				adj[fill[link.a]++] = link.b;
				adj[fill[link.b]++] = link.a;
			}
		}
	}

	// (3) each probe's smoothed record: itself and its clear-linked neighbours of its zone, ascending
	const int values = SND_NUM_BANDS * Max( in.numBins, 0 );
	idTempArray<double> sum( ( unsigned int )Max( values, 1 ) );
	idTempArray<float> mean( ( unsigned int )Max( values, 1 ) );
	idTempArray<int> members( ( unsigned int )maxDegree + 1 );
	idTempArray<roomSpread_t> spread( ( unsigned int )Max( numProbes, 1 ) );
	for( int p = 0; p < numProbes; p++ )
	{
		int count = 0;
		bool self = false;
		for( int j = adjFirst[p]; j < adjFirst[p + 1]; j++ )
		{
			if( !self && adj[j] > p )
			{
				members[count++] = p;
				self = true;
			}
			members[count++] = adj[j];
		}
		if( !self )
		{
			members[count++] = p;
		}
		sndReverb_t smoothed;
		Room_EstimateMean( in, members.Ptr(), count, sum.Ptr(), mean.Ptr(), smoothed );
		roomSpread_t& s = spread[p];
		s.decayMin = s.decayMax = Room_Steps( smoothed.decayTime[1], ROOM_STEP_SECONDS );
		s.sizeMin = s.sizeMax = Room_Steps( smoothed.roomSize, ROOM_STEP_METRES );
		s.lateMin = s.lateMax = Room_Steps( smoothed.lateDb, ROOM_STEP_DB );
		s.probes = 1;
		s.lastMember = p;
	}
	//puncho - CR1 (DR-768): each probe's own spread as step 3 left it, which the cut rebuilds a part's from; kept only with a neck
	idTempArray<roomSpread_t> probeSpread( ( unsigned int )( ( out.numNecks > 0 ) ? Max( numProbes, 1 ) : 1 ) );
	if( out.numNecks > 0 )
	{
		memcpy( probeSpread.Ptr(), spread.Ptr(), ( size_t )numProbes * sizeof( roomSpread_t ) );
	}

	// (4) the similar merge: the clear links inside a zone by ( decay ratio, a, b ), the union's spread tested
	idTempArray<int> parent( ( unsigned int )Max( numProbes, 1 ) );
	idTempArray<int> nextMember( ( unsigned int )Max( numProbes, 1 ) );
	idTempArray<int> mark( ( unsigned int )Max( numProbes, 1 ) );
	idTempArray<int> zoneRooms( ( unsigned int )Max( numZones, 1 ) );
	for( int z = 0; z < numZones; z++ )
	{
		zoneRooms[z] = 0;
	}
	for( int p = 0; p < numProbes; p++ )
	{
		parent[p] = p;
		nextMember[p] = -1;
		mark[p] = 0;
		zoneRooms[zone[p]]++;
	}
	roomBuild_t build;
	build.numProbes = numProbes;
	build.zone = zone;
	build.adjFirst = adjFirst.Ptr();
	build.adj = adj.Ptr();
	build.parent = parent.Ptr();
	build.nextMember = nextMember.Ptr();
	build.spread = spread.Ptr();
	build.mark = mark.Ptr();
	build.markId = 0;
	build.zoneRooms = zoneRooms.Ptr();
	build.limits = &limits;		//puncho - PB4

	{
		idTempArray<roomPair_t> pairs( ( unsigned int )Max( numAdj / 2, 1 ) );
		int numPairs = 0;
		for( int i = 0; i < out.numLinks; i++ )
		{
			const acousticLink_t& link = out.links[i];
			if( link.type != ACOUSTIC_LINK_CLEAR || zone[link.a] != zone[link.b] )
			{
				continue;
			}
			roomPair_t& pair = pairs[numPairs++];
			pair.a = link.a;
			pair.b = link.b;
			pair.decayHigh = Max( spread[link.a].decayMin, spread[link.b].decayMin );
			pair.decayLow = Min( spread[link.a].decayMin, spread[link.b].decayMin );
		}
		idSortRoomPairByScore().Sort( pairs.Ptr(), ( unsigned int )numPairs );
		for( int i = 0; i < numPairs; i++ )
		{
			const int rootA = Room_Find( build.parent, pairs[i].a );
			const int rootB = Room_Find( build.parent, pairs[i].b );
			if( rootA == rootB || !Room_WithinLimits( limits, spread[rootA], spread[rootB] ) )	//puncho - PB1r1: the shared test; PB4: the map's limits
			{
				continue;
			}
			Room_Union( build, rootA, rootB );
		}
	}

	//puncho - CR1 (DR-768, CR-DESIGN 3): (4b) the cut of step 4's rooms along their necks; then 5b, 5, 5b, 6, 7 and the openings
	// as before, 5b never across a link the cut parted
	if( out.numNecks > 0 )
	{
		Room_NeckCut( build, out.links, out.numLinks, neck.Ptr(), probeSpread.Ptr(), limits.minProbes, out );
	}

	//puncho - PB1r2 (AXPB1C-R1-1): step 5b before step 5 as well: a doorway strip of 1 to 3 probes merges with its own
	// side on its raw record first, so step 5's fold by the smoothed spread (which the far tail pulls) never takes it over
	Room_RecordMerge( in, build, numAdj, sum.Ptr(), mean.Ptr(), out, neck.Ptr() );	//puncho - CR1: the marks

	// (5) rooms under ROOM_MIN_PROBES fold into their most alike linked neighbour, passes in ascending root until
	// one folds none
	//puncho - PB1r1 (AXPB1C-2): a small room with no linked neighbour (a sealed closet; a fallback probe 8 units from a
	// wall, whose offset segments start behind it) folds into its zone's most alike room; only a zone's last room stays
	//puncho - PB4: under limits.minProbes (acoustic_roomMinProbes). The doorway strip: a strip of 1 to 3 probes at an
	// opening that step 5b could not join to its own side (its raw records mix both tails) still went to the far room,
	// because the likeness was its smoothed spread, which the far tail pulls. With acoustic_roomFoldByRecord 1 the likeness
	// is the rooms' mean raw records (step 5b's), merged as the rooms fold; by default the smoothed spread, as build 149.
	// Either way a fold whose two choices differ is counted for the log, so a map shows what the other rule would move
	{
		bool anySmall = false;
		for( int r = 0; r < numProbes && !anySmall; r++ )
		{
			anySmall = parent[r] == r && spread[r].probes < limits.minProbes;
		}
		idTempArray<int> rootOf( ( unsigned int )Max( numProbes, 1 ) );
		idTempArray<roomSpread_t> recordSpread( ( unsigned int )Max( numProbes, 1 ) );
		if( anySmall )
		{
			Room_RecordSpreads( in, build, sum.Ptr(), mean.Ptr(), rootOf.Ptr(), recordSpread.Ptr() );
		}
		const roomSpread_t* likeness = ( limits.foldByRecord != 0 ) ? recordSpread.Ptr() : spread.Ptr();
		const roomSpread_t* otherRule = ( limits.foldByRecord != 0 ) ? spread.Ptr() : recordSpread.Ptr();
		for( bool folded = anySmall; folded; )
		{
			folded = false;
			for( int r = 0; r < numProbes; r++ )
			{
				if( parent[r] != r || spread[r].probes >= limits.minProbes )
				{
					continue;
				}
				int best = Room_BestLinked( build, likeness, r );
				bool unlinked = false;
				if( best == -1 )
				{
					best = Room_BestInZone( build, likeness, r );
					unlinked = ( best != -1 );
				}
				// the other rule's choice only counted: the searches change no root (Room_Find's halving keeps every root)
				int otherBest = Room_BestLinked( build, otherRule, r );
				if( otherBest == -1 )
				{
					otherBest = Room_BestInZone( build, otherRule, r );
				}
				out.numFoldsByRecordDiffer += ( best != -1 && otherBest != best ) ? 1 : 0;
				out.numUnlinkedFolds += unlinked ? 1 : 0;
				if( best != -1 )
				{
					Room_MergeSpread( recordSpread[Min( r, best )], recordSpread[Max( r, best )] );
					Room_Union( build, r, best );
					out.numSmallFolds++;
					folded = true;
				}
			}
		}
	}

	//puncho - PB1r2 (AXPB1C-R1-1): step 5b again after step 5, as before; the first call is above, before step 5
	Room_RecordMerge( in, build, numAdj, sum.Ptr(), mean.Ptr(), out, neck.Ptr() );	//puncho - CR1: the marks

	// (6) the cap: each zone to ROOM_MAX_PER_ZONE, then the map to ROOM_MAX_PER_MAP (never under one room a zone). A
	// zone with no probe keeps its own room
	//puncho - PB4: limits.maxPerZone and limits.maxPerMap (acoustic_roomMax, acoustic_roomMapMax); AXPB1P-5: Room_CapFolds,
	// a list sorted once a pass for a scan of every probe a fold, the same folds in the same order
	int numRooms = numZones;
	for( int z = 0; z < numZones; z++ )
	{
		Room_CapFolds( build, z, zoneRooms[z], limits.maxPerZone, out );
		numRooms += Max( zoneRooms[z] - 1, 0 );
	}
	const int mapLimit = Max( limits.maxPerMap, numZones );
	numRooms = Room_CapFolds( build, -1, numRooms, mapLimit, out );

	// (7) ids (D4): room z is zone z's room with the most probes, the lowest root on a tie; the others from
	// numZones up by ( zone, root )
	idTempArray<int> roomId( ( unsigned int )Max( numProbes, 1 ) );
	idTempArray<int> mainRoom( ( unsigned int )Max( numZones, 1 ) );
	for( int z = 0; z < numZones; z++ )
	{
		mainRoom[z] = -1;
	}
	for( int r = 0; r < numProbes; r++ )
	{
		roomId[r] = -1;
		if( parent[r] != r )
		{
			continue;
		}
		const int z = zone[r];
		if( mainRoom[z] == -1 || spread[r].probes > spread[mainRoom[z]].probes )
		{
			mainRoom[z] = r;
		}
	}
	idTempArray<roomExtra_t> extra( ( unsigned int )Max( numProbes, 1 ) );
	int numExtra = 0;
	for( int r = 0; r < numProbes; r++ )
	{
		if( parent[r] != r )
		{
			continue;
		}
		if( mainRoom[zone[r]] == r )
		{
			roomId[r] = zone[r];
			continue;
		}
		extra[numExtra].zone = zone[r];
		extra[numExtra].root = r;
		numExtra++;
	}
	idSortRoomExtra().Sort( extra.Ptr(), ( unsigned int )numExtra );
	for( int i = 0; i < numExtra; i++ )
	{
		roomId[extra[i].root] = numZones + i;
	}
	for( int p = 0; p < numProbes; p++ )
	{
		out.probeRoom[p] = roomId[Room_Find( build.parent, p )];
	}
	assert( numZones + numExtra == numRooms );
	out.numRooms = numZones + numExtra;	//puncho - PB1r1: the count in out, the return is the refusal
	//puncho start - CR1 (DR-768): the neck links the cut parted a room at, with their rooms now and their counts, for the log
	int numCuts = 0;
	for( int i = 0; i < out.numLinks; i++ )
	{
		numCuts += ( neck[i] == ROOM_NECK_CUT ) ? 1 : 0;
	}
	if( numCuts > 0 )
	{
		out.neckCuts = ( acousticNeckCut_t* )Mem_ClearedAlloc( ( size_t )numCuts * sizeof( acousticNeckCut_t ), TAG_TOOLS );
		for( int i = 0; i < out.numLinks; i++ )
		{
			if( neck[i] != ROOM_NECK_CUT )
			{
				continue;
			}
			acousticNeckCut_t& cut = out.neckCuts[out.numNeckCuts++];
			cut.a = out.links[i].a;
			cut.b = out.links[i].b;
			cut.roomA = out.probeRoom[cut.a];
			cut.roomB = out.probeRoom[cut.b];
			cut.through = neckCounts[i] >> 16;
			cut.sideA = ( neckCounts[i] >> 8 ) & 0xff;
			cut.sideB = neckCounts[i] & 0xff;
		}
	}
	//puncho end
	return NULL;
}

/*
==================
AcousticRooms_Build
==================
*/
const char* AcousticRooms_Build( const acousticRoomsInput_t& in, acousticRooms_t& out )
{
	memset( &out, 0, sizeof( out ) );
	//puncho - PB1r1 (AXPB1M-2): the clamped counts are the only ones read below, Room_ByRays included
	const int numProbes = Max( in.numProbes, 0 );
	const int numZones = Max( in.numZones, 0 );

	// each probe's zone; the caller checked every area and zone in range
	idTempArray<int> zone( ( unsigned int )Max( numProbes, 1 ) );
	for( int p = 0; p < numProbes; p++ )
	{
		assert( in.probes[p].area >= 0 && in.probes[p].area < in.numAreas );
		zone[p] = in.areaZone[in.probes[p].area];
		assert( zone[p] >= 0 && zone[p] < numZones );
	}

	out.probeRoom = ( int32* )Mem_ClearedAlloc( ( size_t )Max( numProbes, 1 ) * sizeof( int32 ), TAG_TOOLS );
	if( in.byRays != 0 )
	{
		//puncho - PB4 (D9): the map's limits, or build 149's constants for a caller that gives none
		sndRoomLimits_t limits;
		SndResolveRoomLimits( NULL, limits );
		if( in.limits != NULL )
		{
			limits = *in.limits;
		}
		const char* refused = Room_ByRays( in, limits, numProbes, numZones, zone.Ptr(), out );	//puncho - PB1r1 (AXPB1M-1, AXPB1M-2)
		if( refused != NULL )
		{
			return refused;
		}
		//puncho - PB3 (D7): the doorways, while the links live; the rooms' ids are final
		//puncho - NPA r1: unless the caller defers them (AcousticRooms_Openings)
		if( in.deferOpenings == 0 )
		{
			Room_Openings( in, limits, zone.Ptr(), out );	//puncho - PB4: the opening reach
			//puncho - NPA: (A1) then the openings across zones and through doors, which change no in-zone one
			if( in.openingsAll != 0 )
			{
				Room_OpeningsAll( in, limits, zone.Ptr(), out );
			}
		}
	}
	else
	{
		// acoustic_rooms 0 (trap 1): one room a zone, rooms == zones, no link traced
		for( int p = 0; p < numProbes; p++ )
		{
			out.probeRoom[p] = zone[p];
		}
		out.numRooms = numZones;
	}

	// the records: zone, count, lowest probe, centroid (double, ascending probe); a zone with no probe keeps its room
	const int numRooms = out.numRooms;
	out.rooms = ( sndBakeRoom_t* )Mem_ClearedAlloc( ( size_t )Max( numRooms, 1 ) * sizeof( sndBakeRoom_t ), TAG_TOOLS );
	out.roomReverb = ( sndReverb_t* )Mem_ClearedAlloc( ( size_t )Max( numRooms, 1 ) * sizeof( sndReverb_t ), TAG_TOOLS );
	idTempArray<double> centroid( ( unsigned int )Max( numRooms * 3, 1 ) );
	idTempArray<int> roomFirst( ( unsigned int )numRooms + 1 );
	for( int r = 0; r < numRooms; r++ )
	{
		sndBakeRoom_t& room = out.rooms[r];
		room.zone = ( r < numZones ) ? r : -1;
		room.probeCount = 0;
		room.firstProbe = -1;
		room.flags = ( in.byRays != 0 ) ? SND_ROOM_BY_RAYS : 0;
		centroid[r * 3 + 0] = centroid[r * 3 + 1] = centroid[r * 3 + 2] = 0.0;
		roomFirst[r] = 0;
	}
	roomFirst[numRooms] = 0;
	for( int p = 0; p < numProbes; p++ )
	{
		const int r = out.probeRoom[p];
		sndBakeRoom_t& room = out.rooms[r];
		room.zone = zone[p];
		if( room.probeCount == 0 )
		{
			room.firstProbe = p;
		}
		room.probeCount++;
		for( int k = 0; k < 3; k++ )
		{
			centroid[r * 3 + k] += in.probes[p].position[k];
		}
		roomFirst[r + 1]++;
	}
	for( int r = 0; r < numRooms; r++ )
	{
		sndBakeRoom_t& room = out.rooms[r];
		for( int k = 0; k < 3; k++ )
		{
			room.centroid[k] = ( room.probeCount > 0 ) ? ( float )( centroid[r * 3 + k] / ( double )room.probeCount ) : 0.0f;
		}
		roomFirst[r + 1] += roomFirst[r];
	}

	// each room's record for the log: its members ascending (a counting sort), estimated as a mean
	idTempArray<int> roomProbes( ( unsigned int )Max( numProbes, 1 ) );
	{
		idTempArray<int> fill( ( unsigned int )Max( numRooms, 1 ) );
		for( int r = 0; r < numRooms; r++ )
		{
			fill[r] = roomFirst[r];
		}
		for( int p = 0; p < numProbes; p++ )
		{
			roomProbes[fill[out.probeRoom[p]]++] = p;
		}
	}
	const int values = SND_NUM_BANDS * Max( in.numBins, 0 );
	idTempArray<double> sum( ( unsigned int )Max( values, 1 ) );
	idTempArray<float> mean( ( unsigned int )Max( values, 1 ) );
	for( int r = 0; r < numRooms; r++ )
	{
		Room_EstimateMean( in, roomProbes.Ptr() + roomFirst[r], roomFirst[r + 1] - roomFirst[r], sum.Ptr(), mean.Ptr(), out.roomReverb[r] );
	}
	return NULL;
}

/*
==================
AcousticRooms_Openings

//puncho - NPA r1: (AXNPA-N-3, -N-5) the two opening passes AcousticRooms_Build skips with in.deferOpenings, on the same zones
and limits: they read the links, the probes' rooms and the room count, which it left as they were when it would have run them
==================
*/
void AcousticRooms_Openings( const acousticRoomsInput_t& in, acousticRooms_t& out )
{
	if( in.byRays == 0 || out.probeRoom == NULL )
	{
		return;
	}
	const int numProbes = Max( in.numProbes, 0 );
	idTempArray<int> zone( ( unsigned int )Max( numProbes, 1 ) );
	for( int p = 0; p < numProbes; p++ )
	{
		zone[p] = in.areaZone[in.probes[p].area];
	}
	sndRoomLimits_t limits;
	SndResolveRoomLimits( NULL, limits );
	if( in.limits != NULL )
	{
		limits = *in.limits;
	}
	Room_Openings( in, limits, zone.Ptr(), out );
	if( in.openingsAll != 0 )
	{
		Room_OpeningsAll( in, limits, zone.Ptr(), out );
	}
}

#ifdef USE_SOUND_MIXER
/*
==================
AcousticRooms_Records

//puncho - PB2a: the zone sections' records by room. The probes ordered by ( room, area, probe ) with two stable counting
sorts (by area, then by room, each over ascending probes); each room's histogram is then summed exactly as
AcousticZoneRecords sums a zone's: per area a partial sum from 0 of its probes in probe order (as AcousticAreaSums_AddProbe
built the area's sum), the partial sums added from 0 in ascending area order, an area with none of the room's probes
adding nothing. AcousticEstimateSum divides and estimates. A room that holds all of its zone's probes thus repeats the
zone's additions one for one
==================
*/
void AcousticRooms_Records( const acousticRoomsInput_t& in, const acousticRooms_t& rooms, sndReverb_t* roomReverb, byte* shapes )
{
	const int numProbes = Max( in.numProbes, 0 );
	const int numAreas = Max( in.numAreas, 0 );
	const int numRooms = Max( rooms.numRooms, 0 );
	const int numBins = Max( in.numBins, 0 );
	const int values = SND_NUM_BANDS * numBins;
	const size_t stride = 16 + 12 * ( size_t )numBins;

	// by area, ascending probe within an area; then by room, keeping that order
	idTempArray<int> byArea( ( unsigned int )Max( numProbes, 1 ) );
	idTempArray<int> order( ( unsigned int )Max( numProbes, 1 ) );
	idTempArray<int> roomFirst( ( unsigned int )numRooms + 1 );
	{
		idTempArray<int> areaFirst( ( unsigned int )numAreas + 1 );
		for( int a = 0; a <= numAreas; a++ )
		{
			areaFirst[a] = 0;
		}
		for( int p = 0; p < numProbes; p++ )
		{
			assert( in.probes[p].area >= 0 && in.probes[p].area < numAreas );
			areaFirst[in.probes[p].area + 1]++;
		}
		for( int a = 0; a < numAreas; a++ )
		{
			areaFirst[a + 1] += areaFirst[a];
		}
		for( int p = 0; p < numProbes; p++ )
		{
			byArea[areaFirst[in.probes[p].area]++] = p;
		}
	}
	for( int r = 0; r <= numRooms; r++ )
	{
		roomFirst[r] = 0;
	}
	for( int p = 0; p < numProbes; p++ )
	{
		assert( rooms.probeRoom[p] >= 0 && rooms.probeRoom[p] < numRooms );
		roomFirst[rooms.probeRoom[p] + 1]++;
	}
	for( int r = 0; r < numRooms; r++ )
	{
		roomFirst[r + 1] += roomFirst[r];
	}
	{
		idTempArray<int> fill( ( unsigned int )Max( numRooms, 1 ) );
		for( int r = 0; r < numRooms; r++ )
		{
			fill[r] = roomFirst[r];
		}
		for( int i = 0; i < numProbes; i++ )
		{
			const int p = byArea[i];
			order[fill[rooms.probeRoom[p]]++] = p;
		}
	}

	idTempArray<double> sum( ( unsigned int )Max( values, 1 ) );
	idTempArray<double> partial( ( unsigned int )Max( values, 1 ) );
	for( int r = 0; r < numRooms; r++ )
	{
		for( int i = 0; i < values; i++ )
		{
			sum[i] = 0.0;
		}
		uint64 segments = 0;
		uint64 segmentMm = 0;
		uint64 ceilingPathMm = ACOUSTIC_CEILING_NONE;
		int count = 0;
		for( int j = roomFirst[r]; j < roomFirst[r + 1]; )
		{
			const int area = in.probes[order[j]].area;
			for( int i = 0; i < values; i++ )
			{
				partial[i] = 0.0;
			}
			for( ; j < roomFirst[r + 1] && in.probes[order[j]].area == area; j++ )
			{
				const int p = order[j];
				const float* histogram = in.histograms + ( size_t )p * in.histogramStride;
				for( int i = 0; i < values; i++ )
				{
					partial[i] += Room_Sample( histogram[i] );
				}
				const acousticRoomStats_t& stats = in.stats[p];
				segments += stats.segments;
				segmentMm += stats.segmentMm;
				ceilingPathMm = Min( ceilingPathMm, stats.ceilingPathMm );
				count++;
			}
			for( int i = 0; i < values; i++ )
			{
				sum[i] += partial[i];
			}
		}
		AcousticEstimateSum( sum.Ptr(), count, numBins, segments, segmentMm, ceilingPathMm, roomReverb[r], shapes != NULL ? shapes + stride * r : NULL );
	}
}

/*
==================
AcousticRooms_AreaRecords

//puncho - PB2b (AXPB2AC-2): BAK_AREAS' record of an area with no probe in a zone that split: its zone's main room's
(room z, the room a point in such an area falls back to by D6, and the record its group plays), not the whole zone's that
AcousticZoneRecords gave it. Areas with probes, and every area of a zone that is one room (whose room z record is its
zone's, which the bake checks byte for byte), keep their bytes. Returns the areas changed
==================
*/
int AcousticRooms_AreaRecords( const acousticRooms_t& rooms, const int numZones, const int* areaZone, const int* areaProbes, const int numAreas,
							   const sndReverb_t* records, sndReverb_t* areaReverb )
{
	if( numZones <= 0 || rooms.numRooms <= numZones )
	{
		return 0;
	}
	idTempArray<byte> split( ( unsigned int )numZones );
	memset( split.Ptr(), 0, ( size_t )numZones );
	for( int r = numZones; r < rooms.numRooms; r++ )
	{
		const int z = rooms.rooms[r].zone;
		if( z >= 0 && z < numZones )
		{
			split[z] = 1;
		}
	}
	int changed = 0;
	for( int a = 0; a < numAreas; a++ )
	{
		const int z = areaZone[a];
		if( areaProbes[a] > 0 || z < 0 || z >= numZones || split[z] == 0 )
		{
			continue;
		}
		areaReverb[a] = records[z];
		changed++;
	}
	return changed;
}
#endif

/*
==================
AcousticRooms_Free
==================
*/
void AcousticRooms_Free( acousticRooms_t& out )
{
	Mem_Free( out.probeRoom );
	Mem_Free( out.rooms );
	Mem_Free( out.roomReverb );
	Mem_Free( out.links );
	Mem_Free( out.openings );	//puncho - PB3
	Mem_Free( out.openingOpenRays );	//puncho - PB3r1
	Mem_Free( out.neckCuts );			//puncho - CR1
	Mem_Free( out.openingsAll );		//puncho - NPA: (A1)
	memset( &out, 0, sizeof( out ) );
}

/*
==================
AcousticRooms_Print
==================
*/
void AcousticRooms_Print( const char* mapName, const acousticRooms_t& rooms, int numZones, const sndReverb_t* records )
{
	//puncho - PB1r1: the mode from the rooms' flags (the links may be freed); the record merges and the grid's cell
	if( rooms.numRooms > 0 && ( rooms.rooms[0].flags & SND_ROOM_BY_RAYS ) != 0 )
	{
		common->Printf( "bakeAcoustics: %s rooms by rays: %i links, %i clear, %i door, %i blocked, grid cell %.0f; %i rooms in %i zones; %i small rooms folded, %i merged on their records, %i by the cap; %i folds with no clear link\n",
						mapName, rooms.numLinks, rooms.numClear, rooms.numDoor, rooms.numBlocked, rooms.gridCellSize, rooms.numRooms, numZones,
						rooms.numSmallFolds, rooms.numRecordMerges, rooms.numCapFolds, rooms.numUnlinkedFolds );
	}
	else
	{
		common->Printf( "bakeAcoustics: %s one room a zone (acoustic_rooms 0): %i rooms in %i zones, no link traced\n", mapName, rooms.numRooms, numZones );
	}
	for( int z = 0; z < numZones; z++ )
	{
		int count = 0;
		for( int r = 0; r < rooms.numRooms; r++ )
		{
			count += ( rooms.rooms[r].zone == z ) ? 1 : 0;
		}
		common->Printf( "bakeAcoustics: %s zone %i: %i rooms\n", mapName, z, count );
	}
	for( int r = 0; r < rooms.numRooms; r++ )
	{
		const sndBakeRoom_t& room = rooms.rooms[r];
		const sndReverb_t& reverb = ( records != NULL ) ? records[r] : rooms.roomReverb[r];	//puncho - PB2b (AXPB2AC-3): the written one
		common->Printf( "bakeAcoustics: %s room %i zone %i probes %i lowest %i decay %.4f s late %.2f dB centroid %.1f %.1f %.1f\n", mapName, r, room.zone,
						room.probeCount, room.firstProbe, reverb.decayTime[1], reverb.lateDb, room.centroid[0], room.centroid[1], room.centroid[2] );
	}
	//puncho start - PB3: the doorways, by rays only (a line of its own, so the lines above keep their form)
	if( rooms.numRooms > 0 && ( rooms.rooms[0].flags & SND_ROOM_BY_RAYS ) != 0 )
	{
		common->Printf( "bakeAcoustics: %s openings: %i cross links, %i clusters, %i openings; %i flat, %i past the cap of %i (none written)\n", mapName,
						rooms.numCrossLinks, rooms.numClusters, rooms.numOpenings, rooms.numFlatOpenings, rooms.numCutOpenings, SND_OPENINGS_MAX_MAP );
	}
	for( int i = 0; i < rooms.numOpenings; i++ )
	{
		const sndBakeOpening_t& o = rooms.openings[i];
		//puncho - PB3r1 (AXPB3C-1): and the rays of its fan that met nothing within 2 S (16 of 16: no doorway was met)
		common->Printf( "bakeAcoustics: %s opening %i rooms %i %i door %i area %.3f m^2 centre %.1f %.1f %.1f normal %.3f %.3f %.3f points %i open rays %i of %i\n", mapName, i,
						o.roomA, o.roomB, o.door, o.areaM2, o.centre[0], o.centre[1], o.centre[2], o.normal[0], o.normal[1], o.normal[2], o.numPoints,
						( rooms.openingOpenRays != NULL ) ? rooms.openingOpenRays[i] : 0, ROOM_OPENING_RAYS );
	}
	//puncho end
	//puncho start - NPA: (A1) BAK_ROOM_OPENINGS_ALL, lines of their own after the in-zone ones (none with acoustic_openingsAll 0)
	if( rooms.numAllClearLinks + rooms.numAllDoorLinks + rooms.numAllReachPairs + rooms.numOpeningsAll > 0 )
	{
		//puncho - NPA r1: and the retraces skipped, the places' second openings, the doors' own
		common->Printf( "bakeAcoustics: %s openings all: %i clear links across zones, %i door links, %i pairs two cells apart (%i kept), %i not traced again (no plug near), "
						"%i clusters, %i dropped at a link, %i flat, %i past the cap, %i dropped as a place's second and %i in-zone ones (the room kept: %i by "
						"the probe seen, %i by size), %i archways on an in-zone opening; %i openings, %i of them built from a door's plugs, %i doors with none\n",
						mapName, rooms.numAllClearLinks, rooms.numAllDoorLinks, rooms.numAllReachPairs, rooms.numAllReachKept, rooms.numAllRetraceSkipped,
						rooms.numAllClusters, rooms.numAllDropped, rooms.numAllFlat, rooms.numAllCut, rooms.numAllDuplicates, rooms.numInZoneDuplicates,
						rooms.numAllDupBySeen, rooms.numAllDupBySize, rooms.numAllOnInZone, rooms.numOpeningsAll, rooms.numAllDoorBuilt, rooms.numAllDoorNone );
	}
	for( int i = 0; i < rooms.numOpeningsAll; i++ )
	{
		const sndBakeOpening_t& o = rooms.openingsAll[i];
		common->Printf( "bakeAcoustics: %s opening all %i rooms %i %i zones %i %i door %i area %.3f m^2 centre %.1f %.1f %.1f normal %.3f %.3f %.3f points %i\n", mapName, i,
						o.roomA, o.roomB, rooms.rooms[o.roomA].zone, rooms.rooms[o.roomB].zone, o.door, o.areaM2, o.centre[0], o.centre[1], o.centre[2],
						o.normal[0], o.normal[1], o.normal[2], o.numPoints );
	}
	//puncho end
	//puncho start - PB4: lines of their own. The doorway strip's count; the openings two cells apart (acoustic_openingReach)
	if( rooms.numRooms > 0 && ( rooms.rooms[0].flags & SND_ROOM_BY_RAYS ) != 0 )
	{
		common->Printf( "bakeAcoustics: %s small rooms: %i folded, %i of them where the rooms' mean raw records and their smoothed records name another room\n",
						mapName, rooms.numSmallFolds, rooms.numFoldsByRecordDiffer );
		//puncho - PB4r1 (AXPB4C-1): and the pairs left out across a third room's probe
		common->Printf( "bakeAcoustics: %s openings two cells apart: %i pairs of two rooms' probes (%i more left out across a third room), %i clear, "
						"%i clusters at a doorway measured already, %i openings\n", mapName, rooms.numReachPairs, rooms.numReachSpans, rooms.numReachClear,
						rooms.numReachDropped, rooms.numReachOpenings );
		// PB3r1 (AXPB3C-2): each room of a split zone with no opening; a sound in it folds into the listener's room while he
		// is in its zone, as build 148's every room did
		for( int r = 0; r < rooms.numRooms; r++ )
		{
			const int zone = rooms.rooms[r].zone;
			int zoneRooms = 0;
			for( int s = 0; s < rooms.numRooms && zoneRooms < 2; s++ )
			{
				zoneRooms += ( rooms.rooms[s].zone == zone ) ? 1 : 0;
			}
			bool opened = false;
			for( int i = 0; i < rooms.numOpenings && !opened; i++ )
			{
				opened = rooms.openings[i].roomA == r || rooms.openings[i].roomB == r;
			}
			if( zoneRooms > 1 && !opened )
			{
				common->Printf( "bakeAcoustics: %s room %i (zone %i, %i probes) has no opening: a sound in it folds into the listener's room while he is in its zone\n", mapName, r, zone,
								rooms.rooms[r].probeCount );
			}
		}
		//puncho start - CR1 (DR-768, CR-DESIGN 3): the necks. The counts; each neck link the cut parted a room at; then each pair
		// of rooms a cut parted (once, by its first link; none where a later step joined the parts again) with its openings' area
		// S and the coupling figures, printed and never deciding: A = 0.544 l^3 / T m^2 from its record's room size l (the traced
		// mean free path) and mid decay T (Eyring's exponent 0.0403 l / T over a cube's 13.5 l^2), k = S / ( S + A ) each way,
		// K = sqrt( k1 k2 )
		if( rooms.neckRatio > 0 )
		{
			common->Printf( "bakeAcoustics: %s necks at %.2f: %i clear links inside a zone tested, %i necks; %i rooms cut into %i parts, %i small parts joined back\n",
							mapName, rooms.neckRatio / 100.0, rooms.numNeckTested, rooms.numNecks, rooms.numNeckRoomsCut, rooms.numNeckParts, rooms.numNeckSmallJoined );
		}
		else
		{
			common->Printf( "bakeAcoustics: %s necks: no test (acoustic_roomNeck 0)\n", mapName );
		}
		for( int c = 0; c < rooms.numNeckCuts; c++ )
		{
			const acousticNeckCut_t& cut = rooms.neckCuts[c];
			common->Printf( "bakeAcoustics: %s neck link %i-%i rooms %i %i: through %i, sides %i and %i of %i\n", mapName, cut.a, cut.b, cut.roomA, cut.roomB,
							cut.through, cut.sideA, cut.sideB, ROOM_NECK_SAMPLES );
		}
		for( int c = 0; c < rooms.numNeckCuts; c++ )
		{
			const int roomA = Min( rooms.neckCuts[c].roomA, rooms.neckCuts[c].roomB );
			const int roomB = Max( rooms.neckCuts[c].roomA, rooms.neckCuts[c].roomB );
			bool printed = ( roomA == roomB );
			for( int d = 0; d < c && !printed; d++ )
			{
				printed = Min( rooms.neckCuts[d].roomA, rooms.neckCuts[d].roomB ) == roomA && Max( rooms.neckCuts[d].roomA, rooms.neckCuts[d].roomB ) == roomB;
			}
			if( printed )
			{
				continue;
			}
			double areaM2 = 0.0;
			int numOpenings = 0;
			for( int i = 0; i < rooms.numOpenings; i++ )
			{
				if( rooms.openings[i].roomA == roomA && rooms.openings[i].roomB == roomB )
				{
					areaM2 += rooms.openings[i].areaM2;
					numOpenings++;
				}
			}
			double absorption[2], k[2];
			for( int s = 0; s < 2; s++ )
			{
				const sndReverb_t& reverb = ( records != NULL ) ? records[( s == 0 ) ? roomA : roomB] : rooms.roomReverb[( s == 0 ) ? roomA : roomB];
				const double l = reverb.roomSize;
				const double T = reverb.decayTime[1];
				absorption[s] = ( T > 0.0 ) ? 0.544 * l * l * l / T : 0.0;
				k[s] = ( areaM2 + absorption[s] > 0.0 ) ? areaM2 / ( areaM2 + absorption[s] ) : 0.0;
			}
			const double coupling = sqrt( k[0] * k[1] );
			// "m2", not "m^2": the console reads ^2 as a colour (the PB3 opening line loses it so)
			common->Printf( "bakeAcoustics: %s cut rooms %i and %i (%i and %i probes): %i openings, %.3f m2; A %.2f and %.2f m2, k %.3f and %.3f, K %.3f (%.1f dB)\n",
							mapName, roomA, roomB, rooms.rooms[roomA].probeCount, rooms.rooms[roomB].probeCount, numOpenings, areaM2, absorption[0], absorption[1],
							k[0], k[1], coupling, ( coupling > 0.0 ) ? 10.0 * log10( coupling ) : -999.0 );
		}
		//puncho end
	}
	//puncho end
}

#endif // USE_STEAMAUDIO_BAKE
#endif // !DMAP
