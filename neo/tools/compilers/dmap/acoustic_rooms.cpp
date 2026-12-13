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
static const int	ROOM_LINK_SEGMENTS		= 5;
static const int	ROOM_LINK_CLEAR_MIN		= 3;
static const int64	ROOM_GRID_MAX_CELLS		= 1 << 21;	// past it the cell doubles
static const int64	ROOM_GRID_MAX_ENTRIES	= 1 << 24;	// triangle references over all cells, likewise
//puncho - PB1r1 (AXPB1M-1): links and adjacency are counted in int64 and refused past this; the stamps restart at the top
static const int64	ROOM_MAX_COUNT			= 0x7fffffff / 2;
static const int	ROOM_QUERY_MAX			= 0x7fffffff;
static const double	ROOM_GRID_MARGIN		= 1.0;		// units past the clearance round the linked probes (AXPB1P-1)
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

//puncho - PB3: the bundle's two offsets, moved out of Room_TraceLink unchanged so that an opening counts the same five
// segments: u = d x the axis d leans on least (the lowest such axis on a tie), v = d x u, each scaled to clearance, d the
// segment b - a. False for two probes at one point
static bool Room_LinkBundle( const double a[3], const double b[3], double clearance, double u[3], double v[3] )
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
static int Room_TraceLink( roomGrid_t& grid, const sndMeshProbe_t& from, const sndMeshProbe_t& to, double clearance )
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

struct roomCell_t
{
	int32		cell[3];
	int32		probe;
};

static int Room_CompareCell( const int32* x, const int32* y )
{
	for( int k = 2; k >= 0; k-- )
	{
		if( x[k] != y[k] )
		{
			return ( x[k] < y[k] ) ? -1 : 1;
		}
	}
	return 0;
}

class idSortRoomCell : public idSort_Quick< roomCell_t, idSortRoomCell >
{
public:
	int Compare( const roomCell_t& x, const roomCell_t& y ) const
	{
		const int cells = Room_CompareCell( x.cell, y.cell );
		if( cells != 0 )
		{
			return cells;
		}
		return ( x.probe < y.probe ) ? -1 : ( ( x.probe > y.probe ) ? 1 : 0 );
	}
};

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
static int Room_LowerBound( const roomCell_t* sorted, int num, const int32 cell[3] )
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

static int Room_Find( int* parent, int probe )
{
	while( parent[probe] != probe )
	{
		parent[probe] = parent[parent[probe]];
		probe = parent[probe];
	}
	return probe;
}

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

static const int	ROOM_OPENING_RAYS		= 16;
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
static void Room_Openings( const acousticRoomsInput_t& in, const sndRoomLimits_t& limits, const int* zone, acousticRooms_t& out )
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
static void Room_OpeningsAll( const acousticRoomsInput_t& in, const sndRoomLimits_t& limits, const int* zone, acousticRooms_t& out )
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
