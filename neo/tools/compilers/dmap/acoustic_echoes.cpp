//puncho - TE1 (lane TE; TE-DESIGN D2 to D5, traps 1, 2, 5, 6, 7): the echo finder (acoustic_echoes.h). (1) The plane
// table: coplanar triangles share one id, in the order of their first triangle; door plugs are never mirrors. (2) A grid
// of its own over the probes widened by the reach (trap 7), lane PB's tracer and segment test unchanged. (3) Per probe,
// source and listener both at it: order 1 by the image test with trap 1's nine-point mirror test, the series between
// facing parallel mirrors, the edge and corner returns of perpendicular planes, other order-2 pairs by the image test,
// all to 70 ms, every leg traced clear. (4) Each path's energy by D3, then D4's match against the probe's histogram read
// through the estimator's own conversion: the clamp per bin and band, the merge, the 32 strongest, the rest and the
// share. Single threaded, loops ascending, in doubles, every sort fully tie-broken: the same input gives the same bytes.
// Trap 2's 50 to 70 ms fade and 2 ms floor are TE5's: every path to 70 ms is kept with its exact length, so they apply.
//puncho - TE7a1 (TE7-DESIGN D2, D3, D4, traps 7, 9, 10): the search reaches 150 ms and finds two windows. Window A is build
// 160's result unchanged: its paths are those build 160 finds (to 70 ms, every plane of the chain one of its 70 ms
// candidates), clamped against T's bins 0..7, merged, the 32 strongest, in the same found order and arithmetic. Window B:
// mirrors, series, edges and corners of 70 to 150 ms (pairs stay at 70 ms), clamped by the same rule over bins 0..15
// against what window A left of T, merged among themselves, at most 16, at most 4 a bin, each at least 1/16 of its bins'
// traced energy. The grid is planned by the 150 ms reach (trap 7). Written as BAK_PROBE_ECHOES version 2 with T
#include "precompiled.h"
#pragma hdrstop

#include <float.h>

#include "acoustic_echoes.h"

// the engine with the acoustic bake, guarded as acoustic_bake.cpp and acoustic_rooms.cpp: rbdmap (DMAP) compiles this
// file and gets nothing
#if !defined( DMAP )
#if defined( USE_STEAMAUDIO_BAKE )

// trap 5: no fused multiply-add in the finder's doubles, on any MSVC target, as acoustic_rooms.cpp:33-37
#if defined( _MSC_VER )
	#pragma fp_contract( off )
#endif

/*
===============================================================================

	Constants. The estimator's are copied with their lines (acoustic_estimate.cpp keeps them static): a change there
	is a change here.

===============================================================================
*/

static const double	ECHO_FOUR_PI		= 4.0 * 3.14159265358979323846;		// acoustic_estimate.cpp:29 EST_FOUR_PI
static const double	ECHO_BIN_SECONDS	= 0.01;			// acoustic_estimate.cpp:30 EST_BIN_SECONDS
static const double	ECHO_SPEED			= 340.0;		// acoustic_estimate.cpp:31 EST_SPEED_OF_SOUND, m/s
static const double	ECHO_AIR[SND_NUM_BANDS]	= { 0.0002, 0.0017, 0.0182 };	// acoustic_estimate.cpp:32 EST_AIR, per metre
static const double	ECHO_SAMPLE_MIN		= 1e-30;		// acoustic_estimate.cpp:34 EST_SAMPLE_MIN
static const double	ECHO_SAMPLE_MAX		= ( double )FLT_MAX;	// acoustic_estimate.cpp:35 EST_SAMPLE_MAX
static const double	ECHO_EMPTY_ENERGY	= 1e-10 / ECHO_FOUR_PI;	// acoustic_estimate.cpp:36 EST_EMPTY_ENERGY: -100 dB
static const double	ECHO_METRES			= 0.0254;		// a unit: sound/sound.h:42 DOOM_TO_METERS, as a double
static const double	ECHO_RATE			= 44100.0;		// sound/snd_irbuilder.h:20 SND_IR_RATE
static const double	ECHO_MAX_SECONDS	= 0.070;		// D2: every path to 70 ms; TE7a1: window A's, and every pair's
static const double	ECHO_LATE_SECONDS	= 0.150;		//puncho - TE7a1 (TE7-DESIGN D1, D2): window B's, to 150 ms
static const double	ECHO_LATE_FLOOR		= 1.0 / 16.0;	//puncho - TE7a1 (D3): a window B tap's least share of its bins' T
//puncho - TE1r1: AXTE1C-1 (DR-706): was 1 ms either side of an edge. Steam Audio bins a path by floor( t / 10 ms ) at
// 340 m/s, as the finder does, and its lobe spills only later, by 0.1 to 0.35 ms: a path counts wholly in its own bin,
// and half in the next bin too only within this much before that bin's start
static const double	ECHO_SPILL_SECONDS	= 0.00035;
static const int	ECHO_MERGE_SAMPLES	= 4;			// D4: merged within 4 samples ...
static const double	ECHO_MERGE_COS		= 0.96592582628906829;	// ... and 15 degrees (its cosine)
static const double	ECHO_PLANE_NORMAL	= 1e-4;			// trap 1: coplanar, each normal component within this ...
static const double	ECHO_PLANE_DIST		= 1.0 / 64.0;	// ... and the distance within this, units
static const double	ECHO_PERPENDICULAR	= 1e-4;			// | nA . nB | at most: an edge (Opus's bake step 3c)
static const double	ECHO_PARALLEL		= 1.0 - 1e-8;	// | nA . nB | at least: parallel (under 1.5e-4 rad apart)
static const int	ECHO_RING_MIN		= 5;			// trap 1: fewer of the points on the mirror: none
														//puncho - TE1r1: AXTE1C-2: the centre counts as any other
static const double	ECHO_ON_TOLERANCE	= 1.0 / 64.0;	// a point this close outside a triangle's edge lies on it
static const double	ECHO_NUDGE			= 1.0 / 8.0;	// an edge or corner point is sought this far inside each face
static const double	ECHO_PULL			= 1.0 / 16.0;	// a leg stops this far short of the planes it ends on
static const double	ECHO_MIN_HEIGHT		= 1.0 / 16.0;	// a probe nearer a plane than this mirrors nothing in it
static const double	ECHO_GRID_MARGIN	= 64.0;			// the grid's box past the reach: the rings and the nudges
static const int	ECHO_SERIES_MAX		= SND_ECHO_MAX_ORDER;	// the longest series chain (70 ms ends it first unless the
														// two planes are under 7.4 units apart); //puncho - TE2: the
														// section's limit, 64 as TE1 had it
static const int	ECHO_QUERY_MAX		= 0x7fffffff;
//puncho - TE1r1: AXTE1M-1: the taps and found paths kept over all probes, counted in int64 and refused past this, as lane
// PB's ROOM_MAX_COUNT (acoustic_rooms.cpp)
static const int64	ECHO_MAX_COUNT		= 0x7fffffff / 2;
//puncho - TE1r1: AXTE1P-1: a plane narrower than this along u, v or a diagonal (its triangles' extent) holds no test's
// points: trap 1's ring needs 5 of 9 points, which span at least 8 sqrt 2 = 11.31 units in every direction; an edge's
// face needs 3 points spanning 7.11 (the across point at 16 and two along, nudged), a corner's face 7.16; each less the
// tolerance on both sides (te1-r1: widths.py). Such a plane is never a candidate: the output is the same without it
static const double	ECHO_NARROW			= 7.0;
//puncho - TE1r2: AXTE1C-R1-1 (amends DR-706's order-first clamp, TE1r1's AXTE1C-3): the clamp's ranks by kind, not order.
// Steam Audio carries a mirror and the parallel series (normal incidence, every order) at about 0.99 of D3, an edge at
// 0.65 and a corner at 0.59: a bin's excess comes off rank 2 first, then rank 1, rank 0 last
static const int	ECHO_RANKS			= 3;
static const int	echoClampRank[ACOUSTIC_ECHO_KINDS] =
{
	0,		// mirror
	1,		// edge
	2,		// corner: cut first
	1,		// pair (the image test's), as an edge
	0		// series, every order, as a mirror
};

// trap 1's nine points in the plane's ( u, v ), units: the centre, four at 16 on the axes, four at 32 on the diagonals.
//puncho - TE1r1: AXTE1C-5: the far four are turned 45 degrees from the near four, so a strip narrower than 11.28 units
// (8 sqrt 2 less the tolerance on each side) holds at most three of the nine whichever way it runs; one 11.28 wide
// turned 45 degrees holds five (the centre, ( 16, 0 ), ( 0, 16 ) and the two far anti-diagonal points). 4 and 8-unit
// strips (te_box's, a trim) hold at most three. (TE1 said "under 16 units", which was wrong)
static const double	echoRing[9][2] =
{
	{ 0.0, 0.0 },
	{ 16.0, 0.0 }, { -16.0, 0.0 }, { 0.0, 16.0 }, { 0.0, -16.0 },
	{ 22.627416997969522, 22.627416997969522 }, { -22.627416997969522, 22.627416997969522 },
	{ 22.627416997969522, -22.627416997969522 }, { -22.627416997969522, -22.627416997969522 }
};

static const char* const echoKindNames[ACOUSTIC_ECHO_KINDS] = { "mirror", "edge", "corner", "pair", "series" };

/*
===============================================================================

	Vectors in double

===============================================================================
*/

static double Echo_Dot( const double a[3], const double b[3] )
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void Echo_Cross( const double a[3], const double b[3], double out[3] )
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static double Echo_Length( const double a[3] )
{
	return sqrt( Echo_Dot( a, a ) );
}

// false for a zero vector, left as it was
static bool Echo_Normalise( double a[3] )
{
	const double length = Echo_Length( a );
	if( !( length > 0.0 ) )
	{
		return false;
	}
	for( int k = 0; k < 3; k++ )
	{
		a[k] /= length;
	}
	return true;
}

// out = x + scale u
static void Echo_Add( const double x[3], double scale, const double u[3], double out[3] )
{
	for( int k = 0; k < 3; k++ )
	{
		out[k] = x[k] + scale * u[k];
	}
}

// out = x + ( toward - x ) fraction
static void Echo_Toward( const double x[3], const double toward[3], double fraction, double out[3] )
{
	for( int k = 0; k < 3; k++ )
	{
		out[k] = x[k] + ( toward[k] - x[k] ) * fraction;
	}
}

// the image of x in the plane; out may be x
static void Echo_Mirror( const acousticEchoPlane_t& plane, const double x[3], double out[3] )
{
	const double h = Echo_Dot( plane.normal, x ) - plane.dist;
	for( int k = 0; k < 3; k++ )
	{
		out[k] = x[k] - 2.0 * h * plane.normal[k];
	}
}

// two unit vectors in the plane: u = n x the axis n leans on least (the lowest on a tie), v = n x u, as
// acoustic_rooms.cpp's Room_LinkBundle picks its offsets
static void Echo_PlaneBasis( const double n[3], double u[3], double v[3] )
{
	int axis = 0;
	for( int k = 1; k < 3; k++ )
	{
		if( fabs( n[k] ) < fabs( n[axis] ) )
		{
			axis = k;
		}
	}
	double e[3] = { 0.0, 0.0, 0.0 };
	e[axis] = 1.0;
	Echo_Cross( n, e, u );
	Echo_Normalise( u );
	Echo_Cross( n, u, v );
	Echo_Normalise( v );
}

// 0 dB is 4 pi E = 1, the direct sound at 1 m (acoustic_estimate.cpp:110-117); -100 dB at and under the empty energy
static double Echo_Db( double energy )
{
	if( !( energy > ECHO_EMPTY_ENERGY ) )
	{
		return -100.0;
	}
	return 10.0 * log10( ECHO_FOUR_PI * energy );
}

/*
===============================================================================

	(1) The plane table. A triangle's front is ( v2 - v0 ) x ( v1 - v0 ), the air side (acoustic_mesh.cpp's
	AcousticMesh_Emit). Its plane is the lowest plane whose first triangle has the same normal to ECHO_PLANE_NORMAL a
	component, either sign, and the same distance to ECHO_PLANE_DIST; else a new one. Planes are found through a hash
	of their quantised normal and distance (sign made positive on the largest component), both signs and the
	neighbouring steps sought, so the answer is the lowest match whatever the hash.

===============================================================================
*/

// its unit front normal and distance; false for a degenerate triangle
static bool Echo_TriPlane( const acousticEchoInput_t& in, int t, double n[3], double& d )
{
	const sndMeshTri_t& tri = in.tris[t];
	double v0[3], e1[3], e2[3];
	for( int k = 0; k < 3; k++ )
	{
		v0[k] = in.verts[tri.v[0]].xyz[k];
		e1[k] = ( double )in.verts[tri.v[2]].xyz[k] - v0[k];
		e2[k] = ( double )in.verts[tri.v[1]].xyz[k] - v0[k];
	}
	Echo_Cross( e1, e2, n );
	if( !Echo_Normalise( n ) )
	{
		return false;
	}
	d = Echo_Dot( n, v0 );
	return true;
}

static bool Echo_SamePlane( const double n[3], double d, const acousticEchoPlane_t& plane )
{
	for( int s = 0; s < 2; s++ )
	{
		const double sign = ( s == 0 ) ? 1.0 : -1.0;
		if( fabs( sign * n[0] - plane.normal[0] ) <= ECHO_PLANE_NORMAL && fabs( sign * n[1] - plane.normal[1] ) <= ECHO_PLANE_NORMAL &&
				fabs( sign * n[2] - plane.normal[2] ) <= ECHO_PLANE_NORMAL && fabs( sign * d - plane.dist ) <= ECHO_PLANE_DIST )
		{
			return true;
		}
	}
	return false;
}

// +1 or -1: the sign that makes n's largest component positive (the lowest axis on a tie)
static double Echo_KeySign( const double n[3] )
{
	int axis = 0;
	for( int k = 1; k < 3; k++ )
	{
		if( fabs( n[k] ) > fabs( n[axis] ) )
		{
			axis = k;
		}
	}
	return ( n[axis] < 0.0 ) ? -1.0 : 1.0;
}

static void Echo_Key( const double n[3], double d, double sign, int64 key[4] )
{
	for( int k = 0; k < 3; k++ )
	{
		key[k] = ( int64 )floor( sign * n[k] / ECHO_PLANE_NORMAL );
	}
	key[3] = ( int64 )floor( sign * d / ECHO_PLANE_DIST );
}

static uint32 Echo_KeyHash( const int64 key[4] )
{
	uint64 h = 14695981039346656037ULL;
	for( int k = 0; k < 4; k++ )
	{
		h ^= ( uint64 )key[k];
		h *= 1099511628211ULL;
	}
	return ( uint32 )( h ^ ( h >> 32 ) );
}

// triSide[t]: +1 its front along its plane's normal, -1 against it, 0 two-sided (mirrors both ways)
static void Echo_BuildPlanes( const acousticEchoInput_t& in, acousticEchoes_t& out, int* triSide )
{
	const int numTris = Max( in.numTris, 0 );
	out.planes = ( acousticEchoPlane_t* )Mem_ClearedAlloc( ( size_t )Max( numTris, 1 ) * sizeof( acousticEchoPlane_t ), TAG_TOOLS );
	out.triPlane = ( int* )Mem_Alloc( ( size_t )Max( numTris, 1 ) * sizeof( int ), TAG_TOOLS );
	int numBuckets = 1;
	while( numBuckets < 2 * numTris && numBuckets < ( 1 << 30 ) )
	{
		numBuckets *= 2;
	}
	idTempArray<int> head( ( unsigned int )numBuckets );
	idTempArray<int> next( ( unsigned int )Max( numTris, 1 ) );
	for( int b = 0; b < numBuckets; b++ )
	{
		head[b] = -1;
	}

	int numPlanes = 0;
	for( int t = 0; t < numTris; t++ )
	{
		out.triPlane[t] = -1;
		triSide[t] = 0;
		double n[3], d;
		if( ( in.triMats[t].flags & SND_TRI_PLUG ) != 0 || !Echo_TriPlane( in, t, n, d ) )
		{
			continue;	// a door plug is never a mirror; a degenerate triangle has no plane
		}
		const double keySign = Echo_KeySign( n );
		int plane = -1;
		for( int s = 0; s < 2; s++ )
		{
			int64 key[4];
			Echo_Key( n, d, ( s == 0 ) ? keySign : -keySign, key );
			for( int step = 0; step < 81; step++ )
			{
				int64 around[4];
				int code = step;
				for( int k = 0; k < 4; k++ )
				{
					around[k] = key[k] + ( code % 3 ) - 1;
					code /= 3;
				}
				for( int p = head[Echo_KeyHash( around ) & ( numBuckets - 1 )]; p >= 0; p = next[p] )
				{
					if( ( plane < 0 || p < plane ) && Echo_SamePlane( n, d, out.planes[p] ) )
					{
						plane = p;
					}
				}
			}
		}
		const sndMeshTri_t& tri = in.tris[t];
		if( plane < 0 )
		{
			plane = numPlanes++;
			acousticEchoPlane_t& created = out.planes[plane];
			for( int k = 0; k < 3; k++ )
			{
				created.normal[k] = n[k];
				created.mins[k] = in.verts[tri.v[0]].xyz[k];
				created.maxs[k] = created.mins[k];
			}
			created.dist = d;
			int64 key[4];
			Echo_Key( n, d, keySign, key );
			const int bucket = ( int )( Echo_KeyHash( key ) & ( numBuckets - 1 ) );
			next[plane] = head[bucket];
			head[bucket] = plane;
		}
		acousticEchoPlane_t& owner = out.planes[plane];
		out.triPlane[t] = plane;
		if( ( in.triMats[t].flags & SND_TRI_TWO_SIDED ) == 0 )
		{
			triSide[t] = ( Echo_Dot( n, owner.normal ) > 0.0 ) ? 1 : -1;
		}
		for( int c = 0; c < 3; c++ )
		{
			for( int k = 0; k < 3; k++ )
			{
				owner.mins[k] = Min( owner.mins[k], ( double )in.verts[tri.v[c]].xyz[k] );
				owner.maxs[k] = Max( owner.maxs[k], ( double )in.verts[tri.v[c]].xyz[k] );
			}
		}
		owner.numTris++;
	}
	out.numPlanes = numPlanes;

	// each plane's triangles, ascending
	int total = 0;
	for( int p = 0; p < numPlanes; p++ )
	{
		out.planes[p].firstTri = total;
		total += out.planes[p].numTris;
	}
	out.planeTris = ( int* )Mem_Alloc( ( size_t )Max( total, 1 ) * sizeof( int ), TAG_TOOLS );
	idTempArray<int> fill( ( unsigned int )Max( numPlanes, 1 ) );
	for( int p = 0; p < numPlanes; p++ )
	{
		fill[p] = out.planes[p].firstTri;
	}
	for( int t = 0; t < numTris; t++ )
	{
		if( out.triPlane[t] >= 0 )
		{
			out.planeTris[fill[out.triPlane[t]]++] = t;
		}
	}
}

/*
===============================================================================

	(2) The probe's work: its candidate planes, the point test on a plane and the leg test

===============================================================================
*/

// an order-1 mirror found at the probe: the series' input
struct echoMirror_t
{
	int					plane;
	int					side;		// +1: the probe on the plane's normal side
	int					tri;		// the triangle at the foot (material)
	double				height;		// the probe's distance from the plane
	double				fraction;	// trap 1's share of points
};

// a found path and its match
struct echoPath_t
{
	acousticEchoTap_t	tap;
	double				weight[ACOUSTIC_ECHO_BINS];		// its share of each bin: 1, or 0.5 and 0.5 near an edge
	double				part[SND_NUM_BANDS][ACOUSTIC_ECHO_BINS];	// its energy in each bin after the clamp (and merges)
	int					index;		// the order found, the last tie-break; TE7a1: in its window's list
	int					bin;		//puncho - TE7a1: the bin of its delay, floor( t / 10 ms ) (window B's 4 a bin)
};

//puncho start - TE7a1r1: AXTE7A1-P-1 (Carbon): one of the map's edges (Echo_MapEdges): planes a < b, in a's list
struct echoEdge_t
{
	int					b;
	int					firstCorner;		// into the corner lists (echoWork_t::cornerPlanes, cornerSides)
	int					numCorners;
	double				along[3];			// unit, nA x nB
	double				lo;					// the foot's place along it ( along . P ) where both faces can hold the required
	double				hi;					// points, widened by 16.5 units
};
//puncho end

struct echoWork_t
{
	const acousticEchoInput_t*	in;
	acousticEchoes_t*			out;
	roomGrid_t					grid;
	const int*					triSide;
	int*						triStamp;		// the point queries', apart from the grid's own segment stamps
	int							triQuery;
	int*						planeStamp;		// the candidate search's: probe + 1
	double*						height;			// numPlanes: n . P - d, valid for the candidates
	//puncho - TE1r1: AXTE1P-1: per plane, bit 0 a triangle mirrors toward its normal's side, bit 1 toward the other; bit 2
	// narrower than ECHO_NARROW (no test can pass on it). A plane no candidate can use is never one
	const byte*					planeCull;
	//puncho start - TE7a1r1: AXTE7A1-P-1 (Carbon): the map's edges and corners (Echo_MapEdges), and this probe's candidates
	const echoEdge_t*			edges;
	const int*					edgeFirst;		// numPlanes + 1: plane a's edges, b above a, are [ edgeFirst[a], edgeFirst[a + 1] )
	const int*					cornerPlanes;	// each edge's corners' third planes c, above b, ascending
	const byte*					cornerSides;	// and their octants whose required points lie on the planes: bit 1 a's height
												// above 0, 2 b's, 4 c's
	int*						candidateStamp;	// numPlanes: probe + 1 for this probe's candidates
	//puncho end
	double						probe[3];
	double						reach;			// units: half the longest path; TE7a1: window B's (150 ms), the search's
	double						maxLength;		// units: 70 ms; TE7a1: 150 ms
	//puncho start - TE7a1: window A's limits (build 160's reach and longest path, every pair's), and which candidates
	// build 160 had: nearPlane[plane] 1 when it passes its tests at that reach (valid for the candidates, as height)
	double						reachEarly;
	double						maxLengthEarly;
	byte*						nearPlane;
	idList<echoPath_t>			latePaths;		// window B's, in the order found (paths below: window A's)
	double						earlyParts[SND_NUM_BANDS][ACOUSTIC_ECHO_EARLY_BINS];	// window A's paths after the clamp
	//puncho end
	idList<int>					candidates;		// ascending plane ids
	idList<echoMirror_t>		mirrors;
	idList<echoPath_t>			paths;
	idList<int>					order;			// the match's scratch
	idList<int>					kept;
	idList<int>					sorted;
	idList<int>					scratch;
	idList<int>					position;
};

// the planes with a triangle in a cell of the reach box, the probe more than ECHO_MIN_HEIGHT and at most the reach off
// them and their triangles' bounds within the reach; ascending
static void Echo_Candidates( echoWork_t& work, int probe )
{
	const acousticEchoes_t& out = *work.out;
	const roomGrid_t& grid = work.grid;
	work.candidates.SetNum( 0 );
	int lo[3], hi[3];
	for( int k = 0; k < 3; k++ )
	{
		lo[k] = RoomGrid_Cell( grid, k, work.probe[k] - work.reach );
		hi[k] = RoomGrid_Cell( grid, k, work.probe[k] + work.reach );
	}
	for( int z = lo[2]; z <= hi[2]; z++ )
	{
		for( int y = lo[1]; y <= hi[1]; y++ )
		{
			for( int x = lo[0]; x <= hi[0]; x++ )
			{
				const int cell = x + grid.dims[0] * ( y + grid.dims[1] * z );
				for( int i = grid.cellFirst[cell]; i < grid.cellFirst[cell + 1]; i++ )
				{
					const int plane = out.triPlane[grid.cellTris[i]];
					if( plane < 0 || work.planeStamp[plane] == probe + 1 )
					{
						continue;
					}
					work.planeStamp[plane] = probe + 1;
					const acousticEchoPlane_t& p = out.planes[plane];
					const double h = Echo_Dot( p.normal, work.probe ) - p.dist;
					if( !( fabs( h ) > ECHO_MIN_HEIGHT ) || fabs( h ) > work.reach )
					{
						continue;
					}
#if !defined( ACOUSTIC_ECHOES_NO_CULL )
					//puncho - TE1r1: AXTE1P-1: no triangle of it faces the probe (every test seeks the probe's side only), or it
					// is too narrow for any test: no path can name it, so it is no candidate (te1's test compiles this out to
					// prove the output the same)
					if( ( work.planeCull[plane] & ( ( h > 0.0 ) ? 1 : 2 ) ) == 0 || ( work.planeCull[plane] & 4 ) != 0 )
					{
						continue;
					}
#endif
					double gap = 0.0;
					for( int k = 0; k < 3; k++ )
					{
						const double outside = Max( 0.0, Max( p.mins[k] - work.probe[k], work.probe[k] - p.maxs[k] ) );
						gap += outside * outside;
					}
					if( gap > work.reach * work.reach )
					{
						continue;
					}
					work.height[plane] = h;
					work.candidates.Append( plane );
					//puncho - TE7a1: build 160's candidate too (its reach in the same two tests): only its planes make window A
					// paths
					//puncho - TE7a1r1: AXTE7A1-O-2 (Opus): TE7a1 said the cells walked differ only past build 160's reach box. Not
					// exactly: a plane id spans the map, so a plane can pass these tests with none of its triangles in the cells
					// build 160 walked (marked near here, never its candidate), and with cells of 536 units or more the reverse.
					// The path set is still build 160's: the near set can differ only by planes that make no path to 70 ms (every
					// bounce of such a path lies within 468.5 units of the probe, and at least one required point of each test on
					// that plane's triangles inside build 160's box)
					work.nearPlane[plane] = ( !( fabs( h ) > work.reachEarly ) && !( gap > work.reachEarly * work.reachEarly ) ) ? 1 : 0;
					work.candidateStamp[plane] = probe + 1;		//puncho - TE7a1r1: AXTE7A1-P-1: a candidate for this probe
				}
			}
		}
	}
	// ascending, so nothing below depends on the grid's layout
	for( int i = 1; i < work.candidates.Num(); i++ )
	{
		const int plane = work.candidates[i];
		int j = i - 1;
		for( ; j >= 0 && work.candidates[j] > plane; j-- )
		{
			work.candidates[j + 1] = work.candidates[j];
		}
		work.candidates[j + 1] = plane;
	}
}

// x lies on triangle t: within ECHO_ON_TOLERANCE of each edge's inner side, measured in the triangle's plane
static bool Echo_InTriangle( const acousticEchoInput_t& in, int t, const double x[3] )
{
	const sndMeshTri_t& tri = in.tris[t];
	double v[3][3];
	for( int c = 0; c < 3; c++ )
	{
		for( int k = 0; k < 3; k++ )
		{
			v[c][k] = in.verts[tri.v[c]].xyz[k];
		}
	}
	double e1[3], e2[3], n[3];
	for( int k = 0; k < 3; k++ )
	{
		e1[k] = v[1][k] - v[0][k];
		e2[k] = v[2][k] - v[0][k];
	}
	Echo_Cross( e1, e2, n );
	const double nLength = Echo_Length( n );
	if( !( nLength > 0.0 ) )
	{
		return false;
	}
	for( int c = 0; c < 3; c++ )
	{
		const double* p = v[c];
		const double* q = v[( c + 1 ) % 3];
		double e[3], w[3], s[3];
		for( int k = 0; k < 3; k++ )
		{
			e[k] = q[k] - p[k];
			w[k] = x[k] - p[k];
		}
		Echo_Cross( e, w, s );
		// ( e x w ) . n / ( |e| |n| ): x's distance inside the edge's line, in the plane
		if( Echo_Dot( s, n ) < -ECHO_ON_TOLERANCE * Echo_Length( e ) * nLength )
		{
			return false;
		}
	}
	return true;
}

// the lowest triangle of plane facing side (+1 the plane's normal side, -1 the other) that holds x; -1 none
static int Echo_OnPlane( echoWork_t& work, int plane, int side, const double x[3] )
{
	const roomGrid_t& grid = work.grid;
	const acousticEchoes_t& out = *work.out;
	if( grid.numCells <= 0 )
	{
		return -1;
	}
	//puncho start - TE7a1r1: AXTE7A1-P-1 (Carbon): x and its tolerance in one cell (nearly every query): a cell lists its
	// triangles ascending (RoomGrid_Fill), each once, so the first that holds x is the lowest, the answer of the walk below
	int lo[3], hi[3];
	for( int k = 0; k < 3; k++ )
	{
		lo[k] = RoomGrid_Cell( grid, k, x[k] - ECHO_ON_TOLERANCE );
		hi[k] = RoomGrid_Cell( grid, k, x[k] + ECHO_ON_TOLERANCE );
	}
	if( lo[0] == hi[0] && lo[1] == hi[1] && lo[2] == hi[2] )
	{
		const int cell = lo[0] + grid.dims[0] * ( lo[1] + grid.dims[1] * lo[2] );
		for( int i = grid.cellFirst[cell]; i < grid.cellFirst[cell + 1]; i++ )
		{
			const int t = grid.cellTris[i];
			if( out.triPlane[t] == plane && ( work.triSide[t] == 0 || work.triSide[t] == side ) && Echo_InTriangle( *work.in, t, x ) )
			{
				return t;
			}
		}
		return -1;
	}
	//puncho end
	if( work.triQuery == ECHO_QUERY_MAX )
	{
		for( int t = 0; t < grid.numTris; t++ )
		{
			work.triStamp[t] = 0;
		}
		work.triQuery = 0;
	}
	work.triQuery++;
	// a triangle holding x to the tolerance has a point of its box within the tolerance of x, so it is listed in a cell
	// of this box (TE7a1r1: lo and hi, above)
	int best = -1;
	for( int z = lo[2]; z <= hi[2]; z++ )
	{
		for( int y = lo[1]; y <= hi[1]; y++ )
		{
			for( int c = lo[0]; c <= hi[0]; c++ )
			{
				const int cell = c + grid.dims[0] * ( y + grid.dims[1] * z );
				for( int i = grid.cellFirst[cell]; i < grid.cellFirst[cell + 1]; i++ )
				{
					const int t = grid.cellTris[i];
					if( work.triStamp[t] == work.triQuery )
					{
						continue;
					}
					work.triStamp[t] = work.triQuery;
					if( out.triPlane[t] != plane || ( best >= 0 && t > best ) || ( work.triSide[t] != 0 && work.triSide[t] != side ) )
					{
						continue;
					}
					if( Echo_InTriangle( *work.in, t, x ) )
					{
						best = t;
					}
				}
			}
		}
	}
	return best;
}

// the leg [a, b] crosses no triangle, wall or door plug
static bool Echo_Clear( echoWork_t& work, const double a[3], const double b[3] )
{
	return RoomGrid_Segment( work.grid, a, b ) == 0;
}

// the leg from the probe to x, stopped short of x's planes: fraction is ECHO_PULL over the probe's least height above them
static bool Echo_LegClear( echoWork_t& work, const double x[3], double fraction )
{
	double end[3];
	Echo_Toward( x, work.probe, fraction, end );
	return Echo_Clear( work, work.probe, end );
}

// a point within reach units of x can lie on plane: x inside its triangles' bounds widened by reach, a nudge and the
// tolerance. Only a shortcut: a point outside them is on no triangle of the plane, nudged or not, so every answer is as
// without it
//puncho - TE1r1: AXTE1C-2: was Echo_NearPlane, x itself (reach 0); the tests no longer require their centre point
static bool Echo_NearPlaneWithin( const acousticEchoPlane_t& plane, const double x[3], const double reach )
{
	const double margin = ECHO_NUDGE + 2.0 * ECHO_ON_TOLERANCE + reach;
	for( int k = 0; k < 3; k++ )
	{
		if( x[k] < plane.mins[k] - margin || x[k] > plane.maxs[k] + margin )
		{
			return false;
		}
	}
	return true;
}

// trap 1 on plane at centre c (on it), the probe on side: the count of the nine points on the plane's triangles facing
// the probe and, with legHeight > 0, seen from the probe through a clear leg (legHeight is the probe's height over the
// plane). centreTri gets the first point's triangle found, in ring order (the path's material), -1 with none
//puncho - TE1r1: AXTE1C-2 (DR-706): the centre counts as any of the nine; it was required, which dropped a whole wall's
// echo behind a thin object at the foot (te_box's north wall behind the strip, 6 of 9 around it)
static int Echo_Ring( echoWork_t& work, int plane, int side, const double c[3], double legHeight, int& centreTri )
{
	double u[3], v[3];
	Echo_PlaneBasis( work.out->planes[plane].normal, u, v );
	centreTri = -1;
	int count = 0;
	for( int i = 0; i < 9; i++ )
	{
		double x[3];
		for( int k = 0; k < 3; k++ )
		{
			x[k] = c[k] + echoRing[i][0] * u[k] + echoRing[i][1] * v[k];
		}
		const int tri = Echo_OnPlane( work, plane, side, x );
		bool on = ( tri >= 0 );
		if( on && legHeight > 0.0 )
		{
			on = Echo_LegClear( work, x, ECHO_PULL / legHeight );
		}
		if( on && centreTri < 0 )
		{
			centreTri = tri;
		}
		count += on ? 1 : 0;
	}
	return count;
}

/*
===============================================================================

	(3) The paths. Each is a chain of planes in bounce order (a series alternates its two); its image is the chain
	applied to the probe, its length the image's distance, its direction the probe toward the image, so a game that
	mirrors its listener through the same chain (D5) gets the same numbers at the probe.

===============================================================================
*/

/*
==================
Echo_AddPath

D3: E_b = prod over the bounces of ( 1 - absorption_b )( 1 - scattering ) of the triangle each reflects at, times
exp( -EST_AIR_b D ) / ( 4 pi max( D, dMin )^2 ), D the path in metres, times the mirror tests' fraction. False, and no
path, past 70 ms.
TE7a1: false past 150 ms. To 70 ms the path is window A's (work.paths) when every plane of its chain is one of build 160's
candidates (nearPlane), else no path but true (within reach: a series goes on past it); past 70 ms window B's
(work.latePaths). Each list's index is its own order found
==================
*/
static bool Echo_AddPath( echoWork_t& work, int kind, int order, const int planes[3], const int tris[3], double fraction )
{
	const acousticEchoInput_t& in = *work.in;
	double image[3] = { work.probe[0], work.probe[1], work.probe[2] };
	for( int b = 0; b < order; b++ )
	{
		Echo_Mirror( work.out->planes[planes[( kind == ACOUSTIC_ECHO_SERIES ) ? ( b & 1 ) : b]], image, image );
	}
	double toward[3];
	for( int k = 0; k < 3; k++ )
	{
		toward[k] = image[k] - work.probe[k];
	}
	const double length = Echo_Length( toward );
	if( !( length > 0.0 ) || length > work.maxLength )
	{
		return false;
	}
	//puncho start - TE7a1 (TE7-DESIGN D3): window A is build 160's paths only
	const bool early = !( length > work.maxLengthEarly );
	for( int i = 0; i < 3 && early; i++ )
	{
		if( planes[i] >= 0 && work.nearPlane[planes[i]] == 0 )
		{
			return true;
		}
	}
	//puncho end

	echoPath_t path;
	memset( &path, 0, sizeof( path ) );
	acousticEchoTap_t& tap = path.tap;
	tap.kind = kind;
	tap.order = order;
	for( int i = 0; i < 3; i++ )
	{
		tap.planes[i] = planes[i];
		tap.tris[i] = tris[i];
	}
	tap.host = -1;
	tap.length = length;
	for( int k = 0; k < 3; k++ )
	{
		tap.direction[k] = toward[k] / length;
	}
	tap.fraction = fraction;
	const double metres = length * ECHO_METRES;
	const double seconds = metres / ECHO_SPEED;
	tap.delay = ( int32 )floor( seconds * ECHO_RATE + 0.5 );

	const double closest = Max( metres, work.in->minDistance );
	const double spread = ECHO_FOUR_PI * closest * closest;
	for( int band = 0; band < SND_NUM_BANDS; band++ )
	{
		double reflected = 1.0;
		for( int b = 0; b < order; b++ )
		{
			const int tri = tris[( kind == ACOUSTIC_ECHO_SERIES ) ? ( b & 1 ) : b];
			const int material = in.triMats[tri].material;
			if( material >= in.numMaterials )
			{
				reflected = 0.0;
				break;
			}
			const sndMaterial_t& m = in.materials[material];
			reflected *= ( 1.0 - ( double )m.absorption[band] ) * ( 1.0 - ( double )m.scattering );
		}
		tap.analytic[band] = reflected * exp( -ECHO_AIR[band] * metres ) / spread * fraction;
	}

	// D4: its bin
	//puncho - TE1r1: AXTE1C-1: wholly Steam Audio's floor( t / 10 ms ), and half in the next bin too only within
	// ECHO_SPILL_SECONDS before that bin starts (its lobe spills later, never earlier); 80 ms has no next early bin
	//puncho - TE7a1: 16 bins now (160 ms has no next bin): a window A path, to 70 ms, lands as it did in 8 (its bin is at
	// most 7 and spills into 8 only past 79.65 ms)
	const int bin = Min( Max( ( int )floor( seconds / ECHO_BIN_SECONDS ), 0 ), ACOUSTIC_ECHO_BINS - 1 );
	if( bin + 1 < ACOUSTIC_ECHO_BINS && ( bin + 1 ) * ECHO_BIN_SECONDS - seconds <= ECHO_SPILL_SECONDS )
	{
		path.weight[bin] = 0.5;
		path.weight[bin + 1] = 0.5;
	}
	else
	{
		path.weight[bin] = 1.0;
	}
	path.bin = bin;		//puncho - TE7a1
	idList<echoPath_t>& list = early ? work.paths : work.latePaths;		//puncho - TE7a1: its window's list
	path.index = list.Num();
	list.Append( path );
	return true;
}

/*
==================
Echo_Mirrors

Order 1: the foot of the probe on each candidate, trap 1's nine points with their legs; five at least and the centre.
==================
*/
static void Echo_Mirrors( echoWork_t& work )
{
	for( int i = 0; i < work.candidates.Num(); i++ )
	{
		const int plane = work.candidates[i];
		const acousticEchoPlane_t& p = work.out->planes[plane];
		const double h = work.height[plane];
		const int side = ( h > 0.0 ) ? 1 : -1;
		double foot[3];
		Echo_Add( work.probe, -h, p.normal, foot );
		//puncho - TE1r1: AXTE1C-2: the foot need not lie on it now; five of the ring's points, at most 32 units from it, must
		if( !Echo_NearPlaneWithin( p, foot, 32.0 ) )
		{
			continue;
		}
		int tri;
		const int count = Echo_Ring( work, plane, side, foot, fabs( h ), tri );
		if( count < ECHO_RING_MIN )
		{
			continue;
		}
		const int planes[3] = { plane, -1, -1 };
		const int tris[3] = { tri, -1, -1 };
		const double fraction = count / 9.0;
		if( Echo_AddPath( work, ACOUSTIC_ECHO_MIRROR, 1, planes, tris, fraction ) )
		{
			echoMirror_t mirror;
			mirror.plane = plane;
			mirror.side = side;
			mirror.tri = tri;
			mirror.height = fabs( h );
			mirror.fraction = fraction;
			work.mirrors.Append( mirror );
		}
	}
}

/*
==================
Echo_Series

Two order-1 mirrors facing each other across the probe (antiparallel on its side): their repeats from order 2, both
ways, to 70 ms. Every bounce lies on the normal line through the probe, at the mirrors' feet; nothing new is traced.
Each bounce takes its mirror's fraction.
==================
*/
//puncho - TE1r2: AXTE1C-R1-2: TE1 said the mirrors' centre legs proved that line clear; since TE1r1 (AXTE1C-2) a mirror's
// centre may be hidden (te_box's S<>N series at x 240, 6 of 9, run through the strip's footprint). The series relies on
// each mirror's ring test as order 1 does: five of its nine points seen, legs clear, and the energy times the share seen,
// so a hidden centre lowers each bounce's energy by its mirror's fraction and never adds a path order 1 would refuse
static void Echo_Series( echoWork_t& work )
{
	const acousticEchoes_t& out = *work.out;
	for( int i = 0; i < work.mirrors.Num(); i++ )
	{
		for( int j = i + 1; j < work.mirrors.Num(); j++ )
		{
			const echoMirror_t& a = work.mirrors[i];
			const echoMirror_t& b = work.mirrors[j];
			if( a.side * b.side * Echo_Dot( out.planes[a.plane].normal, out.planes[b.plane].normal ) > -ECHO_PARALLEL )
			{
				continue;
			}
			for( int s = 0; s < 2; s++ )
			{
				const echoMirror_t& first = ( s == 0 ) ? a : b;
				const echoMirror_t& second = ( s == 0 ) ? b : a;
				const int planes[3] = { first.plane, second.plane, -1 };
				const int tris[3] = { first.tri, second.tri, -1 };
				double fraction = first.fraction;
				for( int order = 2; order <= ECHO_SERIES_MAX; order++ )
				{
					fraction *= ( ( order & 1 ) != 0 ) ? first.fraction : second.fraction;
					// each repeat is longer than the last: past 70 ms, so is every later one
					if( !Echo_AddPath( work, ACOUSTIC_ECHO_SERIES, order, planes, tris, fraction ) )
					{
						break;
					}
				}
			}
		}
	}
}

/*
==================
Echo_Edge

Two perpendicular planes: with source and listener at the probe, the order-2 path runs to the foot of the probe on
their edge line and back. Nine points: the foot and four along the edge at 16 and 32 units (each on both planes,
sought ECHO_NUDGE inside each face), two across each face at 16 and 32 (each on its plane), every one seen from the
probe. A reflector as small as trap 1's strip is none: 16 units across each face, 16 along the edge one way at least,
and five of the nine.
//puncho - TE1r1: AXTE1C-2: the foot counts as any of the nine (it was required); the material is each plane's first
point found, in this order. The across points stay required: without them a strip's side and the wall behind it
(an edge 8 units deep) reach 7 of 9
==================
*/
static void Echo_Edge( echoWork_t& work, int a, int b )
{
	const acousticEchoPlane_t& A = work.out->planes[a];
	const acousticEchoPlane_t& B = work.out->planes[b];
	const double ha = work.height[a];
	const double hb = work.height[b];
	const int sideA = ( ha > 0.0 ) ? 1 : -1;
	const int sideB = ( hb > 0.0 ) ? 1 : -1;
	// the foot on the edge line: P - alpha nA - beta nB on both planes
	const double c = Echo_Dot( A.normal, B.normal );
	const double det = 1.0 - c * c;
	const double alpha = ( ha - c * hb ) / det;
	const double beta = ( hb - c * ha ) / det;
	double foot[3];
	for( int k = 0; k < 3; k++ )
	{
		foot[k] = work.probe[k] - alpha * A.normal[k] - beta * B.normal[k];
	}
	//puncho - TE1r1: AXTE1C-2: the foot need not lie on them now, but a required point 16 along the edge from it must
	if( !Echo_NearPlaneWithin( A, foot, 16.0 ) || !Echo_NearPlaneWithin( B, foot, 16.0 ) )
	{
		return;
	}
	// along the edge; across each face, away from the edge toward the probe's side of the other plane
	double along[3], acrossA[3], acrossB[3];
	Echo_Cross( A.normal, B.normal, along );
	for( int k = 0; k < 3; k++ )
	{
		acrossA[k] = sideB * ( B.normal[k] - c * A.normal[k] );
		acrossB[k] = sideA * ( A.normal[k] - c * B.normal[k] );
	}
	if( !Echo_Normalise( along ) || !Echo_Normalise( acrossA ) || !Echo_Normalise( acrossB ) )
	{
		return;
	}
	const double heightA = fabs( ha );
	const double heightB = fabs( hb );
	static const double alongAt[5] = { 0.0, 16.0, -16.0, 32.0, -32.0 };
	static const double acrossAt[2] = { 16.0, 32.0 };
	//puncho start - TE7a1r1: AXTE7A1-P-1 (Carbon): every point's place on its planes first (a grid lookup), the legs (a trace
	// each) after, the required points' (5 and 7 across, 1 or 2 along) first: a point counts when on its planes and seen,
	// as before, so the same points count and the same triangles are each plane's first found, with far fewer traces
	double x[9][3];
	int ta[9], tb[9];
	bool on[9];
	int onCount = 0;
	for( int i = 0; i < 9; i++ )
	{
		ta[i] = -1;
		tb[i] = -1;
		if( i < 5 )
		{
			Echo_Add( foot, alongAt[i], along, x[i] );
			double onA[3], onB[3];
			Echo_Add( x[i], ECHO_NUDGE, acrossA, onA );
			Echo_Add( x[i], ECHO_NUDGE, acrossB, onB );
			ta[i] = Echo_OnPlane( work, a, sideA, onA );
			tb[i] = ( ta[i] >= 0 ) ? Echo_OnPlane( work, b, sideB, onB ) : -1;
			on[i] = ( ta[i] >= 0 && tb[i] >= 0 );
		}
		else if( i < 7 )
		{
			Echo_Add( foot, acrossAt[i - 5], acrossA, x[i] );
			ta[i] = Echo_OnPlane( work, a, sideA, x[i] );
			on[i] = ( ta[i] >= 0 );
		}
		else
		{
			Echo_Add( foot, acrossAt[i - 7], acrossB, x[i] );
			tb[i] = Echo_OnPlane( work, b, sideB, x[i] );
			on[i] = ( tb[i] >= 0 );
		}
		onCount += on[i] ? 1 : 0;
	}
	if( !on[5] || !on[7] || ( !on[1] && !on[2] ) || onCount < ECHO_RING_MIN )
	{
		return;
	}
	static const int legOrder[9] = { 5, 7, 1, 2, 0, 3, 4, 6, 8 };
	bool hit[9];
	for( int n = 0; n < 9; n++ )
	{
		const int i = legOrder[n];
		const double pull = ( i < 5 ) ? ECHO_PULL / Min( heightA, heightB ) : ( ( i < 7 ) ? ECHO_PULL / heightA : ECHO_PULL / heightB );
		hit[i] = on[i] && Echo_LegClear( work, x[i], pull );
		if( ( n < 2 && !hit[i] ) || ( n == 3 && !hit[1] && !hit[2] ) )
		{
			return;
		}
	}
	//puncho - TE1r1: AXTE1C-2: each plane's first point found (was the foot's)
	int count = 0;
	int triA = -1;
	int triB = -1;
	for( int i = 0; i < 9; i++ )
	{
		if( !hit[i] )
		{
			continue;
		}
		count++;
		triA = ( i < 7 && triA < 0 ) ? ta[i] : triA;
		triB = ( ( i < 5 || i >= 7 ) && triB < 0 ) ? tb[i] : triB;
	}
	if( count < ECHO_RING_MIN )
	{
		return;
	}
	//puncho end
	const int planes[3] = { a, b, -1 };
	const int tris[3] = { triA, triB, -1 };
	Echo_AddPath( work, ACOUSTIC_ECHO_EDGE, 2, planes, tris, count / 9.0 );
}

/*
==================
Echo_Corner

Three mutually perpendicular planes: the order-3 path runs to their corner and back. Seven points: the corner (on all
three) and, along each of its three edges into the probe's side, 16 and 32 units (each on the edge's two planes),
every one seen from the probe; each plane's point sought ECHO_NUDGE inside its face. The three at 16 and five of the
seven.
//puncho - TE1r1: AXTE1C-2: the corner counts as any of the seven (it was required); each plane's material is its first
point found: the corner, then the edges in order
==================
*/
//puncho start - TE7a1r1: AXTE7A1-P-1 (Carbon): Echo_Corner's frame and its required points, moved out unchanged so that the
// map's corner list (Echo_MapEdges) asks them too. The frame for sides side[i] (+1 the plane's normal side) of the three
// planes: their corner (which must lie near each plane's triangles), into each face, and along each edge toward those
// sides; false where there is none
static bool Echo_CornerFrame( const acousticEchoes_t& out, const int ids[3], const int side[3], double corner[3], double inside[3][3], double edge[3][3] )
{
	const acousticEchoPlane_t* plane[3];
	double toward[3][3];		// each plane's normal toward the probe
	for( int i = 0; i < 3; i++ )
	{
		plane[i] = &out.planes[ids[i]];
		for( int k = 0; k < 3; k++ )
		{
			toward[i][k] = side[i] * plane[i]->normal[k];
		}
	}
	// the corner: n_i . V = d_i for the three (Cramer)
	double bc[3], ca[3], ab[3];
	Echo_Cross( plane[1]->normal, plane[2]->normal, bc );
	Echo_Cross( plane[2]->normal, plane[0]->normal, ca );
	Echo_Cross( plane[0]->normal, plane[1]->normal, ab );
	const double det = Echo_Dot( plane[0]->normal, bc );
	if( det == 0.0 )
	{
		return false;
	}
	for( int k = 0; k < 3; k++ )
	{
		corner[k] = ( plane[0]->dist * bc[k] + plane[1]->dist * ca[k] + plane[2]->dist * ab[k] ) / det;
	}
	//puncho - TE1r1: AXTE1C-2: the corner need not lie on them now, but the required points 16 along its edges must
	if( !Echo_NearPlaneWithin( *plane[0], corner, 16.0 ) || !Echo_NearPlaneWithin( *plane[1], corner, 16.0 ) || !Echo_NearPlaneWithin( *plane[2], corner, 16.0 ) )
	{
		return false;
	}
	// into each face: the other two normals toward the probe, made to lie in it; edge i (on the two planes other than
	// i) runs along their cross product, turned toward the probe's side of plane i
	for( int j = 0; j < 3; j++ )
	{
		for( int k = 0; k < 3; k++ )
		{
			inside[j][k] = 0.0;
		}
		for( int i = 0; i < 3; i++ )
		{
			if( i != j )
			{
				const double lean = Echo_Dot( toward[i], plane[j]->normal );
				for( int k = 0; k < 3; k++ )
				{
					inside[j][k] += toward[i][k] - lean * plane[j]->normal[k];
				}
			}
		}
		const int p = ( j + 1 ) % 3;
		const int q = ( j + 2 ) % 3;
		Echo_Cross( plane[p]->normal, plane[q]->normal, edge[j] );
		if( Echo_Dot( edge[j], toward[j] ) < 0.0 )
		{
			for( int k = 0; k < 3; k++ )
			{
				edge[j][k] = -edge[j][k];
			}
		}
		if( !Echo_Normalise( inside[j] ) || !Echo_Normalise( edge[j] ) )
		{
			return false;
		}
	}
	return true;
}

// the three required points, 16 along each edge from the corner, on both the edge's planes p and q (each sought
// ECHO_NUDGE inside its face): x[i] the point, tris[i] its triangles on p and q; false at the first not on them. Nothing
// here depends on the probe but the sides
static bool Echo_CornerRequired( echoWork_t& work, const int ids[3], const int side[3], const double corner[3], const double inside[3][3],
								 const double edge[3][3], double x[3][3], int tris[3][2] )
{
	for( int i = 0; i < 3; i++ )
	{
		const int p = ( i + 1 ) % 3;
		const int q = ( i + 2 ) % 3;
		double onP[3], onQ[3];
		Echo_Add( corner, 16.0, edge[i], x[i] );
		Echo_Add( x[i], ECHO_NUDGE, inside[p], onP );
		Echo_Add( x[i], ECHO_NUDGE, inside[q], onQ );
		tris[i][0] = Echo_OnPlane( work, ids[p], side[p], onP );
		tris[i][1] = ( tris[i][0] >= 0 ) ? Echo_OnPlane( work, ids[q], side[q], onQ ) : -1;
		if( tris[i][1] < 0 )
		{
			return false;
		}
	}
	return true;
}
//puncho end

static void Echo_Corner( echoWork_t& work, int a, int b, int c )
{
	const int ids[3] = { a, b, c };
	double height[3];
	int side[3];
	for( int i = 0; i < 3; i++ )
	{
		const double h = work.height[ids[i]];
		side[i] = ( h > 0.0 ) ? 1 : -1;
		height[i] = fabs( h );
	}
	//puncho start - TE7a1r1: AXTE7A1-P-1 (Carbon): the frame (Echo_CornerFrame, the code that was here), then the three
	// required points on their planes and their legs before the corner point or any other trace: the corner fails without
	// them, and with them the same points count in the same order
	double corner[3], inside[3][3], edge[3][3];
	double required[3][3];
	int requiredTris[3][2];
	if( !Echo_CornerFrame( *work.out, ids, side, corner, inside, edge ) || !Echo_CornerRequired( work, ids, side, corner, inside, edge, required, requiredTris ) )
	{
		return;
	}
	for( int i = 0; i < 3; i++ )
	{
		if( !Echo_LegClear( work, required[i], ECHO_PULL / Min( height[( i + 1 ) % 3], height[( i + 2 ) % 3] ) ) )
		{
			return;
		}
	}
	//puncho end

	// the corner on all three
	//puncho - TE1r1: AXTE1C-2: counted, no longer required; the materials are each plane's first point found
	int tris[3] = { -1, -1, -1 };
	int count = 0;
	{
		int found[3];
		bool on = true;
		for( int j = 0; j < 3; j++ )
		{
			double x[3];
			Echo_Add( corner, ECHO_NUDGE, inside[j], x );
			found[j] = on ? Echo_OnPlane( work, ids[j], side[j], x ) : -1;
			on = on && found[j] >= 0;
		}
		if( on && Echo_LegClear( work, corner, ECHO_PULL / Min( height[0], Min( height[1], height[2] ) ) ) )
		{
			count = 1;
			for( int j = 0; j < 3; j++ )
			{
				tris[j] = found[j];
			}
		}
	}
	for( int i = 0; i < 3; i++ )
	{
		const int p = ( i + 1 ) % 3;
		const int q = ( i + 2 ) % 3;
		//puncho - TE7a1r1: AXTE7A1-P-1: 16 along: the required point, proved above
		tris[p] = ( tris[p] < 0 ) ? requiredTris[i][0] : tris[p];
		tris[q] = ( tris[q] < 0 ) ? requiredTris[i][1] : tris[q];
		count++;
		// 32 along
		double x[3], onP[3], onQ[3];
		Echo_Add( corner, 32.0, edge[i], x );
		Echo_Add( x, ECHO_NUDGE, inside[p], onP );
		Echo_Add( x, ECHO_NUDGE, inside[q], onQ );
		const int tp = Echo_OnPlane( work, ids[p], side[p], onP );
		const int tq = ( tp >= 0 ) ? Echo_OnPlane( work, ids[q], side[q], onQ ) : -1;
		const bool on = ( tp >= 0 && tq >= 0 && Echo_LegClear( work, x, ECHO_PULL / Min( height[p], height[q] ) ) );
		if( on )
		{
			tris[p] = ( tris[p] < 0 ) ? tp : tris[p];
			tris[q] = ( tris[q] < 0 ) ? tq : tris[q];
		}
		count += on ? 1 : 0;
	}
	if( count < ECHO_RING_MIN )
	{
		return;
	}
	Echo_AddPath( work, ACOUSTIC_ECHO_CORNER, 3, ids, tris, count / 7.0 );
}

/*
==================
Echo_EdgesAndCorners

Every perpendicular pair of candidates (ascending), and every third candidate perpendicular to both.
==================
*/
//puncho start - TE1r1: AXTE1P-1: the distance between two planes' triangle bounds, each widened by widen; 0 when they meet
static double Echo_BoxGap( const acousticEchoPlane_t& a, const acousticEchoPlane_t& b, const double widen )
{
	double gapSqr = 0.0;
	for( int k = 0; k < 3; k++ )
	{
		const double outside = Max( 0.0, Max( a.mins[k] - b.maxs[k], b.mins[k] - a.maxs[k] ) - 2.0 * widen );
		gapSqr += outside * outside;
	}
	return sqrt( gapSqr );
}

// the distance from x to a plane's triangle bounds widened by widen; 0 inside
static double Echo_PointGap( const double x[3], const acousticEchoPlane_t& a, const double widen )
{
	double gapSqr = 0.0;
	for( int k = 0; k < 3; k++ )
	{
		const double outside = Max( 0.0, Max( a.mins[k] - widen - x[k], x[k] - a.maxs[k] - widen ) );
		gapSqr += outside * outside;
	}
	return sqrt( gapSqr );
}
//puncho end

#if !defined( ACOUSTIC_ECHOES_NO_CULL )
/*
==================
Echo_MapEdges

TE7a1r1: AXTE7A1-P-1 (Carbon): the map's real edges and corners, found once before the probes. A plane is coplanar
triangles across the whole map, so the per-probe tests (perpendicular, the bounds meeting) passed te_big's probes 6.8 M
edges and 19.7 M corners at the 150 ms reach, for 5,478 edges and 812 corners its faces really make. An edge: two
perpendicular planes a < b, each facing somewhere and not too narrow (else never a candidate), whose bounds meet (the
per-probe cull, AXTE1P-1), and whose triangles within 32 units and the tolerances of the other plane share a stretch of
the edge line: the edge's required points 16 across each face lie at the foot's place along it on such triangles (each
grown by Echo_InTriangle's tolerance region, which a thin triangle's sharp corner pushes well past the tolerance), so a
foot outside the stretch (widened by 16.5 units) has them on neither face. A corner: a < b < c, each pair an edge (its
required points lie along each of its three edges, so each pair's stretch holds them), kept with the octants (the probe's
sides of the three planes) whose three required points lie on their planes (Echo_CornerRequired, which asks nothing of
the probe but the sides). Every pair and triple left out returns no path from Echo_Edge or Echo_Corner
==================
*/
static void Echo_MapEdges( echoWork_t& work, idList<echoEdge_t>& edges, idList<int>& edgeFirst, idList<int>& cornerPlanes, idList<byte>& cornerSides )
{
	const acousticEchoes_t& out = *work.out;
	const acousticEchoInput_t& in = *work.in;
	const int numPlanes = out.numPlanes;
	const double widen = ECHO_NUDGE + 2.0 * ECHO_ON_TOLERANCE;
	const double reachOff = 32.0 + ECHO_NUDGE + 2.0 * ECHO_ON_TOLERANCE;
	edgeFirst.SetNum( numPlanes + 1 );
	edges.SetNum( 0 );
	cornerPlanes.SetNum( 0 );
	cornerSides.SetNum( 0 );
	for( int a = 0; a < numPlanes; a++ )
	{
		edgeFirst[a] = edges.Num();
		if( ( work.planeCull[a] & 4 ) != 0 || ( work.planeCull[a] & 3 ) == 0 )
		{
			continue;
		}
		const acousticEchoPlane_t& A = out.planes[a];
		for( int b = a + 1; b < numPlanes; b++ )
		{
			const acousticEchoPlane_t& B = out.planes[b];
			if( ( work.planeCull[b] & 4 ) != 0 || ( work.planeCull[b] & 3 ) == 0 || fabs( Echo_Dot( A.normal, B.normal ) ) > ECHO_PERPENDICULAR
					|| Echo_BoxGap( A, B, widen ) > 0.0 )
			{
				continue;
			}
			echoEdge_t edge;
			memset( &edge, 0, sizeof( edge ) );
			Echo_Cross( A.normal, B.normal, edge.along );
			if( !Echo_Normalise( edge.along ) )
			{
				continue;
			}
			// each face's stretch along the line: its triangles within reachOff of the other plane
			double stretch[2][2] = { { DBL_MAX, -DBL_MAX }, { DBL_MAX, -DBL_MAX } };
			for( int s = 0; s < 2; s++ )
			{
				const acousticEchoPlane_t& face = ( s == 0 ) ? A : B;
				const acousticEchoPlane_t& other = ( s == 0 ) ? B : A;
				for( int i = face.firstTri; i < face.firstTri + face.numTris; i++ )
				{
					const sndMeshTri_t& tri = in.tris[out.planeTris[i]];
					double vert[3][3];
					double offLo = DBL_MAX, offHi = -DBL_MAX, tLo = DBL_MAX, tHi = -DBL_MAX;
					for( int v = 0; v < 3; v++ )
					{
						for( int k = 0; k < 3; k++ )
						{
							vert[v][k] = in.verts[tri.v[v]].xyz[k];
						}
						const double off = Echo_Dot( other.normal, vert[v] ) - other.dist;
						const double t = Echo_Dot( edge.along, vert[v] );
						offLo = Min( offLo, off );
						offHi = Max( offHi, off );
						tLo = Min( tLo, t );
						tHi = Max( tHi, t );
					}
					// Echo_InTriangle holds a point up to the tolerance outside each side's line: the triangle grown about its
					// incentre by tolerance / inradius, so every point it holds lies within tolerance x ( longest side ) /
					// inradius of the triangle (the inradius 2 area / perimeter); a triangle with no area holds none
					double sides[3][3], cross[3];
					double perimeter = 0.0, longest = 0.0;
					for( int v = 0; v < 3; v++ )
					{
						for( int k = 0; k < 3; k++ )
						{
							sides[v][k] = vert[( v + 1 ) % 3][k] - vert[v][k];
						}
						const double length = Echo_Length( sides[v] );
						perimeter += length;
						longest = Max( longest, length );
					}
					//puncho - TE7a1r2: AXTE7A1-M-R1-1: (v1 - v0) x (v0 - v2), the negation of Echo_TriPlane's (v1 - v0) x (v2 - v0),
					// so the length and the zero-area skip are bit for bit theirs (sides[1] cancels to 0 on a sliver they keep)
					Echo_Cross( sides[0], sides[2], cross );
					const double twiceArea = Echo_Length( cross );
					if( !( twiceArea > 0.0 ) )
					{
						continue;
					}
					const double grow = ECHO_ON_TOLERANCE * longest * perimeter / twiceArea + 1e-3;
					if( offHi + grow >= -reachOff && offLo - grow <= reachOff )
					{
						stretch[s][0] = Min( stretch[s][0], tLo - grow );
						stretch[s][1] = Max( stretch[s][1], tHi + grow );
					}
				}
			}
			const double lo = Max( stretch[0][0], stretch[1][0] );
			const double hi = Min( stretch[0][1], stretch[1][1] );
			if( !( stretch[0][0] <= stretch[0][1] ) || !( stretch[1][0] <= stretch[1][1] ) || lo > hi + 2.0 * widen )
			{
				continue;
			}
			edge.b = b;
			edge.lo = lo - 16.5;
			edge.hi = hi + 16.5;
			edges.Append( edge );
		}
	}
	edgeFirst[numPlanes] = edges.Num();
	// the corners: c in both a's list (after b) and b's, both ascending
	for( int a = 0; a < numPlanes; a++ )
	{
		for( int e = edgeFirst[a]; e < edgeFirst[a + 1]; e++ )
		{
			const int b = edges[e].b;
			edges[e].firstCorner = cornerPlanes.Num();
			int ia = e + 1;
			int ib = edgeFirst[b];
			while( ia < edgeFirst[a + 1] && ib < edgeFirst[b + 1] )
			{
				const int ca = edges[ia].b;
				const int cb = edges[ib].b;
				if( ca != cb )
				{
					ia += ( ca < cb ) ? 1 : 0;
					ib += ( cb < ca ) ? 1 : 0;
					continue;
				}
				ia++;
				ib++;
				const int ids[3] = { a, b, ca };
				byte sides = 0;
				for( int octant = 0; octant < 8; octant++ )
				{
					const int side[3] = { ( octant & 1 ) ? 1 : -1, ( octant & 2 ) ? 1 : -1, ( octant & 4 ) ? 1 : -1 };
					bool faces = true;
					for( int i = 0; i < 3; i++ )
					{
						faces = faces && ( work.planeCull[ids[i]] & ( ( side[i] > 0 ) ? 1 : 2 ) ) != 0;
					}
					double corner[3], inside[3][3], edgeDir[3][3], required[3][3];
					int requiredTris[3][2];
					if( faces && Echo_CornerFrame( out, ids, side, corner, inside, edgeDir )
							&& Echo_CornerRequired( work, ids, side, corner, inside, edgeDir, required, requiredTris ) )
					{
						sides |= ( byte )( 1 << octant );
					}
				}
				if( sides != 0 )
				{
					cornerPlanes.Append( ca );
					cornerSides.Append( sides );
					edges[e].numCorners++;
				}
			}
		}
	}
}
#endif

//puncho - TE7a1r1: AXTE7A1-P-1 (Carbon): the map's edges and corners (Echo_MapEdges) in place of every candidate pair and
// triple, each still in candidate order (a ascending, then b, then c), with the same per-probe tests (both candidates, the
// reach) and the edge's foot inside its stretch, the corner's octant one of its own: Echo_Edge and Echo_Corner are called
// for every pair and triple that can make a path, in the same order, so the paths are the same. probe: its index. The
// build without the culls (ACOUSTIC_ECHOES_NO_CULL, te1's test) keeps the per-probe walk, as before less the cull
static void Echo_EdgesAndCorners( echoWork_t& work, const int probe )
{
	const int num = work.candidates.Num();
	// the edge's path is 2 sqrt( ha^2 + hb^2 ), the corner's likewise over three; a unit of slack, Echo_AddPath decides
	const double reachSqr = ( work.reach + 1.0 ) * ( work.reach + 1.0 );
#if !defined( ACOUSTIC_ECHOES_NO_CULL )
	for( int i = 0; i < num; i++ )
	{
		const int a = work.candidates[i];
		const double ha = work.height[a];
		for( int e = work.edgeFirst[a]; e < work.edgeFirst[a + 1]; e++ )
		{
			const echoEdge_t& edge = work.edges[e];
			const int b = edge.b;
			if( work.candidateStamp[b] != probe + 1 )
			{
				continue;
			}
			const double hb = work.height[b];
			if( ha * ha + hb * hb > reachSqr )
			{
				continue;
			}
			const double foot = Echo_Dot( edge.along, work.probe );
			if( foot >= edge.lo && foot <= edge.hi )
			{
				Echo_Edge( work, a, b );
			}
			for( int k = edge.firstCorner; k < edge.firstCorner + edge.numCorners; k++ )
			{
				const int c = work.cornerPlanes[k];
				if( work.candidateStamp[c] != probe + 1 )
				{
					continue;
				}
				const double hc = work.height[c];
				if( ha * ha + hb * hb + hc * hc > reachSqr )
				{
					continue;
				}
				const int octant = ( ( ha > 0.0 ) ? 1 : 0 ) | ( ( hb > 0.0 ) ? 2 : 0 ) | ( ( hc > 0.0 ) ? 4 : 0 );
				if( ( work.cornerSides[k] & ( 1 << octant ) ) != 0 )
				{
					Echo_Corner( work, a, b, c );
				}
			}
		}
	}
#else
	( void )probe;
	const acousticEchoes_t& out = *work.out;
	for( int i = 0; i < num; i++ )
	{
		const int a = work.candidates[i];
		const double ha = work.height[a];
		for( int j = i + 1; j < num; j++ )
		{
			const int b = work.candidates[j];
			const double hb = work.height[b];
			if( fabs( Echo_Dot( out.planes[a].normal, out.planes[b].normal ) ) > ECHO_PERPENDICULAR || ha * ha + hb * hb > reachSqr )
			{
				continue;
			}
			Echo_Edge( work, a, b );
			for( int k = j + 1; k < num; k++ )
			{
				const int c = work.candidates[k];
				const double hc = work.height[c];
				if( fabs( Echo_Dot( out.planes[a].normal, out.planes[c].normal ) ) > ECHO_PERPENDICULAR ||
						fabs( Echo_Dot( out.planes[b].normal, out.planes[c].normal ) ) > ECHO_PERPENDICULAR || ha * ha + hb * hb + hc * hc > reachSqr )
				{
					continue;
				}
				Echo_Corner( work, a, b, c );
			}
		}
	}
#endif
}

/*
==================
Echo_Pair

Order 2 off A then B by the image test, A and B neither perpendicular nor parallel: the probe's image in A, then in B;
X_B where the probe-to-image line meets B, X_A where X_B to the image in A meets A; each reflection with both its legs
on the probe's side. Trap 1 at each reflection point (its points on the plane only: the legs are the path's own); the
three legs clear.
==================
*/
static void Echo_Pair( echoWork_t& work, int a, int b )
{
	const acousticEchoPlane_t& A = work.out->planes[a];
	const acousticEchoPlane_t& B = work.out->planes[b];
	const double ha = work.height[a];
	const double hb = work.height[b];
	const int sideA = ( ha > 0.0 ) ? 1 : -1;
	const int sideB = ( hb > 0.0 ) ? 1 : -1;
	double imageA[3], image[3];
	Echo_Mirror( A, work.probe, imageA );
	Echo_Mirror( B, imageA, image );
	double d[3];
	for( int k = 0; k < 3; k++ )
	{
		d[k] = image[k] - work.probe[k];
	}
	const double length = Echo_Length( d );
	if( !( length > 0.0 ) || length > work.maxLengthEarly )	//puncho - TE7a1 (TE7-DESIGN D2): pairs stay at 70 ms
	{
		return;
	}
	const double towardB = Echo_Dot( B.normal, d );
	if( towardB == 0.0 )
	{
		return;
	}
	const double t = ( B.dist - Echo_Dot( B.normal, work.probe ) ) / towardB;
	if( !( t > 0.0 && t < 1.0 ) )
	{
		return;
	}
	double xb[3], e[3];
	Echo_Add( work.probe, t, d, xb );
	for( int k = 0; k < 3; k++ )
	{
		e[k] = imageA[k] - xb[k];
	}
	const double towardA = Echo_Dot( A.normal, e );
	if( towardA == 0.0 )
	{
		return;
	}
	const double s = ( A.dist - Echo_Dot( A.normal, xb ) ) / towardA;
	if( !( s > 0.0 && s < 1.0 ) )
	{
		return;
	}
	double xa[3];
	Echo_Add( xb, s, e, xa );
	// X_B over A and X_A over B on the probe's side
	const double xbOverA = ( Echo_Dot( A.normal, xb ) - A.dist ) * sideA;
	const double xaOverB = ( Echo_Dot( B.normal, xa ) - B.dist ) * sideB;
	//puncho - TE1r1: AXTE1C-2: the rings' points lie within 32 units of X_A and X_B, which need not lie on the planes now
	if( !( xbOverA > ECHO_MIN_HEIGHT ) || !( xaOverB > ECHO_MIN_HEIGHT ) || !Echo_NearPlaneWithin( A, xa, 32.0 ) || !Echo_NearPlaneWithin( B, xb, 32.0 ) )
	{
		return;
	}
	int triA, triB;
	const int countA = Echo_Ring( work, a, sideA, xa, 0.0, triA );
	if( countA < ECHO_RING_MIN )
	{
		return;
	}
	const int countB = Echo_Ring( work, b, sideB, xb, 0.0, triB );
	if( countB < ECHO_RING_MIN )
	{
		return;
	}
	double from[3], to[3];
	if( !Echo_LegClear( work, xa, ECHO_PULL / fabs( ha ) ) )
	{
		return;
	}
	Echo_Toward( xa, xb, ECHO_PULL / xbOverA, from );
	Echo_Toward( xb, xa, ECHO_PULL / xaOverB, to );
	if( !Echo_Clear( work, from, to ) || !Echo_LegClear( work, xb, ECHO_PULL / fabs( hb ) ) )
	{
		return;
	}
	const int planes[3] = { a, b, -1 };
	const int tris[3] = { triA, triB, -1 };
	Echo_AddPath( work, ACOUSTIC_ECHO_PAIR, 2, planes, tris, ( countA / 9.0 ) * ( countB / 9.0 ) );
}

//puncho - TE7a1 (TE7-DESIGN D2): pairs stay at 70 ms, among build 160's candidates only (the others make none to 70 ms):
// build 160's pairs, in its order
static void Echo_Pairs( echoWork_t& work )
{
	const acousticEchoes_t& out = *work.out;
	const int num = work.candidates.Num();
	for( int i = 0; i < num; i++ )
	{
		const int a = work.candidates[i];
		if( work.nearPlane[a] == 0 )
		{
			continue;
		}
		for( int j = 0; j < num; j++ )
		{
			const int b = work.candidates[j];
			if( j == i || work.nearPlane[b] == 0 )
			{
				continue;
			}
			// the path is at least the two heights
			const double c = fabs( Echo_Dot( out.planes[a].normal, out.planes[b].normal ) );
			if( c <= ECHO_PERPENDICULAR || c >= ECHO_PARALLEL || fabs( work.height[a] ) + fabs( work.height[b] ) > work.maxLengthEarly )
			{
				continue;
			}
#if !defined( ACOUSTIC_ECHOES_NO_CULL )
			//puncho - TE1r1: AXTE1P-1: X_A lies within 32 units (the ring) of A's bounds and X_B of B's, so the path,
			// P to X_A to X_B to P, is at least the three gaps between those widened bounds and the probe (the heights'
			// test above never refuses, the candidates being within the reach)
			const double widen = 32.0 + ECHO_NUDGE + 2.0 * ECHO_ON_TOLERANCE;
			if( Echo_PointGap( work.probe, out.planes[a], widen ) + Echo_BoxGap( out.planes[a], out.planes[b], widen )
					+ Echo_PointGap( work.probe, out.planes[b], widen ) > work.maxLengthEarly )
			{
				continue;
			}
#endif
			Echo_Pair( work, a, b );
		}
	}
}

/*
===============================================================================

	(4) D4's match

===============================================================================
*/

typedef int ( *echoCompare_t )( const echoPath_t& a, const echoPath_t& b );

static int Echo_CompareInt( int a, int b )
{
	return ( a < b ) ? -1 : ( ( a > b ) ? 1 : 0 );
}

// delay, then kind, order, the chain and the order found: every tie broken
static int Echo_CompareTime( const echoPath_t& a, const echoPath_t& b )
{
	int c = Echo_CompareInt( a.tap.delay, b.tap.delay );
	c = ( c != 0 ) ? c : Echo_CompareInt( a.tap.kind, b.tap.kind );
	c = ( c != 0 ) ? c : Echo_CompareInt( a.tap.order, b.tap.order );
	for( int i = 0; i < 3 && c == 0; i++ )
	{
		c = Echo_CompareInt( a.tap.planes[i], b.tap.planes[i] );
	}
	return ( c != 0 ) ? c : Echo_CompareInt( a.index, b.index );
}

// the stronger first: mid band, then all three, then by time
static int Echo_CompareStrength( const echoPath_t& a, const echoPath_t& b )
{
	if( a.tap.energy[1] != b.tap.energy[1] )
	{
		return ( a.tap.energy[1] > b.tap.energy[1] ) ? -1 : 1;
	}
	const double sumA = a.tap.energy[0] + a.tap.energy[1] + a.tap.energy[2];
	const double sumB = b.tap.energy[0] + b.tap.energy[1] + b.tap.energy[2];
	if( sumA != sumB )
	{
		return ( sumA > sumB ) ? -1 : 1;
	}
	return Echo_CompareTime( a, b );
}

// index[0, num) by compare, a merge sort (stable; every compare here breaks every tie anyway)
static void Echo_Sort( idList<int>& index, idList<int>& scratch, const echoPath_t* paths, echoCompare_t compare )
{
	const int num = index.Num();
	scratch.SetNum( num );
	for( int width = 1; width < num; width *= 2 )
	{
		for( int lo = 0; lo < num; lo += 2 * width )
		{
			const int mid = Min( lo + width, num );
			const int hi = Min( lo + 2 * width, num );
			int i = lo;
			int j = mid;
			int k = lo;
			while( i < mid && j < hi )
			{
				scratch[k++] = ( compare( paths[index[j]], paths[index[i]] ) < 0 ) ? index[j++] : index[i++];
			}
			while( i < mid )
			{
				scratch[k++] = index[i++];
			}
			while( j < hi )
			{
				scratch[k++] = index[j++];
			}
		}
		for( int i = 0; i < num; i++ )
		{
			index[i] = scratch[i];
		}
	}
}

//puncho - TE1r1: AXTE1M-1: need and the doubling in int64, refused past ECHO_MAX_COUNT (lane PB's ROOM_MAX_COUNT) and when
// Mem_Alloc gives NULL: then the list is left as it was and the reason returned (the bake fails with it); NULL is success
static const char* Echo_Grow( acousticEchoTap_t*& list, const int num, int& capacity, const int64 need )
{
	if( need <= ( int64 )capacity )
	{
		return NULL;
	}
	if( need > ECHO_MAX_COUNT )
	{
		return "more taps or found paths than INT_MAX / 2";
	}
	const int64 grown = Min( Max( need, Max( ( int64 )capacity * 2, ( int64 )256 ) ), ECHO_MAX_COUNT );
	acousticEchoTap_t* larger = ( acousticEchoTap_t* )Mem_Alloc( ( size_t )grown * sizeof( acousticEchoTap_t ), TAG_TOOLS );
	if( larger == NULL )
	{
		return "no memory for the taps or found paths";
	}
	if( num > 0 )
	{
		memcpy( larger, list, ( size_t )num * sizeof( acousticEchoTap_t ) );
	}
	Mem_Free( list );
	list = larger;
	capacity = ( int )grown;
	return NULL;
}

//puncho start - TE7a1 (TE7-DESIGN D3): the clamp, the merge and the found list of build 160's Echo_Match, moved out of it
// unchanged in arithmetic (every sum in the same order) so that both windows run them: window A on its own paths over
// bins 0..7 against T exactly as build 160, window B on its own over bins 0..15 against what window A left

/*
==================
Echo_Clamp

D4's clamp of paths[0, numPaths), over bins [0, numBins): per bin and band the paths' sum is scaled down to budget, never
up, by kind: the corners first, then the edges and pairs, the mirrors and series last. Sets each path's parts, energies
and clamped flag.
==================
*/
//puncho - TE1r1: AXTE1C-3 (DR-706, the director's ruling): Steam Audio carries edge and corner returns at about 0.6 of
// D3's energy, so a bin's excess comes off them first. The bin then holds T exactly; R stays T less the kept parts
//puncho - TE1r2: AXTE1C-R1-1: by kind, not order (which cut the series, carried at 0.99, before the edges): per bin and
// band, when the paths exceed T, the ranks of echoClampRank are scaled down in turn, the corners first (each rank
// uniformly, to 0 if the ranks under it still exceed T), then the edges and pairs, and the mirrors and every series
// order only if the ranks above them gone still leave too much. The sums by rank ascend from rank 0, every path in its
// found order
static void Echo_Clamp( echoPath_t* paths, const int numPaths, const int numBins, const double budget[SND_NUM_BANDS][ACOUSTIC_ECHO_BINS] )
{
	double sum[SND_NUM_BANDS][ACOUSTIC_ECHO_BINS][ECHO_RANKS];
	double scale[SND_NUM_BANDS][ACOUSTIC_ECHO_BINS][ECHO_RANKS];
	memset( sum, 0, sizeof( sum ) );
	for( int p = 0; p < numPaths; p++ )
	{
		const int rank = echoClampRank[paths[p].tap.kind];
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			for( int i = 0; i < numBins; i++ )
			{
				sum[b][i][rank] += paths[p].weight[i] * paths[p].tap.analytic[b];
			}
		}
	}
	for( int b = 0; b < SND_NUM_BANDS; b++ )
	{
		for( int i = 0; i < numBins; i++ )
		{
			// below[r]: the ranks under r, summed from rank 0 up
			double below[ECHO_RANKS + 1];
			below[0] = 0.0;
			for( int r = 0; r < ECHO_RANKS; r++ )
			{
				below[r + 1] = below[r] + sum[b][i][r];
				scale[b][i][r] = 1.0;
			}
			const double traced = budget[b][i];
			for( int r = ECHO_RANKS - 1; r >= 0 && below[r + 1] > traced; r-- )
			{
				// the ranks up to r still exceed T: r goes to 0 if those under it alone do, else to what is left
				if( sum[b][i][r] > 0.0 )
				{
					scale[b][i][r] = ( below[r] >= traced ) ? 0.0 : ( traced - below[r] ) / sum[b][i][r];
				}
			}
		}
	}
	for( int p = 0; p < numPaths; p++ )
	{
		echoPath_t& path = paths[p];
		const int rank = echoClampRank[path.tap.kind];	//puncho - TE1r2: AXTE1C-R1-1
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			path.tap.energy[b] = 0.0;
			for( int i = 0; i < numBins; i++ )
			{
				path.part[b][i] = path.weight[i] * path.tap.analytic[b] * scale[b][i][rank];	//puncho - TE1r2: AXTE1C-R1-1, by kind (TE1r1: by order)
				path.tap.energy[b] += path.part[b][i];
				if( path.weight[i] > 0.0 && path.tap.analytic[b] > 0.0 && scale[b][i][rank] < 1.0 )
				{
					path.tap.clamped = 1;
				}
			}
		}
	}
}

// D4's merge of paths[0, numPaths), strongest first: a path within 4 samples and 15 degrees of a stronger kept one goes into
// it; a path the clamp emptied is no tap. work.kept: the paths kept, in the order taken
static void Echo_Merge( echoWork_t& work, echoPath_t* paths, const int numPaths )
{
	work.order.SetNum( 0 );
	for( int p = 0; p < numPaths; p++ )
	{
		if( paths[p].tap.energy[0] + paths[p].tap.energy[1] + paths[p].tap.energy[2] > 0.0 )
		{
			work.order.Append( p );
		}
		else
		{
			paths[p].tap.fate = ACOUSTIC_ECHO_EMPTY;
		}
	}
	Echo_Sort( work.order, work.scratch, paths, Echo_CompareStrength );
	work.kept.SetNum( 0 );
	for( int n = 0; n < work.order.Num(); n++ )
	{
		echoPath_t& path = paths[work.order[n]];
		int host = -1;
		for( int h = 0; h < work.kept.Num() && host < 0; h++ )
		{
			const echoPath_t& other = paths[work.kept[h]];
			if( abs( path.tap.delay - other.tap.delay ) <= ECHO_MERGE_SAMPLES && Echo_Dot( path.tap.direction, other.tap.direction ) >= ECHO_MERGE_COS )
			{
				host = work.kept[h];
			}
		}
		if( host < 0 )
		{
			path.tap.fate = ACOUSTIC_ECHO_KEPT;
			work.kept.Append( work.order[n] );
			continue;
		}
		echoPath_t& into = paths[host];
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			into.tap.analytic[b] += path.tap.analytic[b];
			into.tap.energy[b] += path.tap.energy[b];
			for( int i = 0; i < ACOUSTIC_ECHO_BINS; i++ )
			{
				into.part[b][i] += path.part[b][i];
			}
		}
		into.tap.clamped |= path.tap.clamped;
		into.tap.merged += 1 + path.tap.merged;
		path.tap.fate = ACOUSTIC_ECHO_MERGED;
		path.tap.host = host;
	}
}

// every found path of paths[0, numPaths) for the dump, by time, a merged one naming its host's place among them, after
// out's found paths; NULL, or Echo_Grow's refusal
static const char* Echo_Found( echoWork_t& work, const echoPath_t* paths, const int numPaths )
{
	acousticEchoes_t& out = *work.out;
	work.sorted.SetNum( numPaths );
	work.position.SetNum( numPaths );
	for( int p = 0; p < numPaths; p++ )
	{
		work.sorted[p] = p;
	}
	Echo_Sort( work.sorted, work.scratch, paths, Echo_CompareTime );
	for( int n = 0; n < numPaths; n++ )
	{
		work.position[work.sorted[n]] = n;
	}
	const char* refused = Echo_Grow( out.found, out.numFound, out.foundCapacity, ( int64 )out.numFound + numPaths );	//puncho - TE1r1: AXTE1M-1
	if( refused != NULL )
	{
		return refused;
	}
	for( int n = 0; n < numPaths; n++ )
	{
		acousticEchoTap_t& tap = out.found[out.numFound++];
		tap = paths[work.sorted[n]].tap;
		tap.host = ( tap.host >= 0 ) ? work.position[tap.host] : -1;
	}
	return NULL;
}
//puncho end

/*
==================
Echo_Match

D4 for one probe. T: its bins 0..7 through the estimator's own conversion (acoustic_estimate.cpp:258-268), the
sample as Estimate_Sample reads it, in the same order of operations. Per bin and band the paths' sum is scaled down to
T, never up, by kind: the corners first, then the edges and pairs, the mirrors and series last. Then strongest first, a
path within 4 samples and 15 degrees of a stronger kept one is merged into it; the 32 strongest are the taps; R = T minus
the taps per bin and band (the cut and empty paths' energy stays in it); the share is the taps' energy over T, bands
summed.
TE7a1: window A's, build 160's in result: T is read to bin 15 (bins 0..7 as before), but its paths (to 70 ms), its clamp,
merge, cut, R and share are bins 0..7's as before; what its paths hold of each bin after the clamp is kept for window B
(work.earlyParts)
==================
*/
//puncho - TE1r2: AXTE1C-R1-1: the clamp above by kind (was by order); TE1 said half a path in each bin within 1 ms of an
// edge, which TE1r1 (AXTE1C-1) made 0.35 ms before the later bin's start (Echo_AddPath)
//puncho - TE1r1: AXTE1M-1: returns Echo_Grow's refusal, NULL when the probe is done
static const char* Echo_Match( echoWork_t& work, int probe )
{
	const acousticEchoInput_t& in = *work.in;
	acousticEchoes_t& out = *work.out;
	acousticEchoProbe_t& record = out.probes[probe];
	echoPath_t* paths = work.paths.Ptr();
	const int numPaths = work.paths.Num();

	const double rootFourPi = sqrt( ECHO_FOUR_PI );
	double tracedSum = 0.0;
	for( int b = 0; b < SND_NUM_BANDS; b++ )
	{
		for( int i = 0; i < ACOUSTIC_ECHO_BINS; i++ )
		{
			double energy = 0.0;
			if( in.histograms != NULL && i < in.numBins )
			{
				const double sample = in.histograms[( size_t )in.histogramStride * probe + ( size_t )b * in.numBins + i];
				const double air = exp( -ECHO_AIR[b] * ECHO_SPEED * ( i + 0.5 ) * ECHO_BIN_SECONDS );
				energy = rootFourPi * ( ( sample >= ECHO_SAMPLE_MIN && sample <= ECHO_SAMPLE_MAX ) ? sample : 0.0 ) * air;
			}
			record.traced[b][i] = energy;
			//puncho - TE7a1: the share's T is bins 0..7's, summed in build 160's order
			if( i < ACOUSTIC_ECHO_EARLY_BINS )
			{
				tracedSum += energy;
			}
		}
	}

	// the clamp (Echo_Clamp), against T, over bins 0..7
	Echo_Clamp( paths, numPaths, ACOUSTIC_ECHO_EARLY_BINS, record.traced );	//puncho - TE7a1: moved there, unchanged
	bool touched[ACOUSTIC_ECHO_EARLY_BINS];
	memset( touched, 0, sizeof( touched ) );
	for( int p = 0; p < numPaths; p++ )
	{
		const echoPath_t& path = paths[p];
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			out.analyticTotal += path.tap.analytic[b];
			out.clampedTotal += path.tap.energy[b];
		}
		// D3's measurement: the order-1 paths' analytic mid band against the traced mid band of the bins they touch
		if( path.tap.kind == ACOUSTIC_ECHO_MIRROR )
		{
			for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
			{
				if( path.weight[i] > 0.0 )
				{
					out.ratioAnalytic[i] += path.weight[i] * path.tap.analytic[1];
					touched[i] = true;
				}
			}
		}
		out.foundByKind[path.tap.kind]++;
		out.foundTotal++;
	}
	for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
	{
		out.ratioTraced[i] += touched[i] ? record.traced[1][i] : 0.0;
	}
	//puncho - TE7a1: window B's budget is T less what these paths hold after the clamp (before the merge moves parts)
	memset( work.earlyParts, 0, sizeof( work.earlyParts ) );
	for( int p = 0; p < numPaths; p++ )
	{
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
			{
				work.earlyParts[b][i] += paths[p].part[b][i];
			}
		}
	}

	// the merge, strongest first; a path the clamp emptied is no tap (Echo_Merge)
	Echo_Merge( work, paths, numPaths );	//puncho - TE7a1: moved there, unchanged
	// the 32 strongest after their merges, then by time
	Echo_Sort( work.kept, work.scratch, paths, Echo_CompareStrength );
	for( int n = ACOUSTIC_ECHO_MAX_TAPS; n < work.kept.Num(); n++ )
	{
		paths[work.kept[n]].tap.fate = ACOUSTIC_ECHO_CUT;
	}
	work.kept.SetNum( Min( work.kept.Num(), ACOUSTIC_ECHO_MAX_TAPS ) );
	Echo_Sort( work.kept, work.scratch, paths, Echo_CompareTime );

	record.firstTap = out.numTaps;
	record.numTaps = work.kept.Num();
	const char* refused = Echo_Grow( out.taps, out.numTaps, out.tapCapacity, ( int64 )out.numTaps + work.kept.Num() );	//puncho - TE1r1: AXTE1M-1
	if( refused != NULL )
	{
		return refused;
	}
	double tapSum = 0.0;
	for( int n = 0; n < work.kept.Num(); n++ )
	{
		const echoPath_t& path = paths[work.kept[n]];
		out.taps[out.numTaps++] = path.tap;
		tapSum += path.tap.energy[0] + path.tap.energy[1] + path.tap.energy[2];
		out.numClampedTaps += path.tap.clamped;
	}
	for( int b = 0; b < SND_NUM_BANDS; b++ )
	{
		for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
		{
			double taps = 0.0;
			for( int n = 0; n < work.kept.Num(); n++ )
			{
				taps += paths[work.kept[n]].part[b][i];
			}
			record.rest[b][i] = Max( 0.0, record.traced[b][i] - taps );
		}
	}
	record.share = ( tracedSum > 0.0 ) ? tapSum / tracedSum : 0.0;
	out.minTaps = ( probe == 0 ) ? record.numTaps : Min( out.minTaps, ( int )record.numTaps );
	out.maxTaps = Max( out.maxTaps, ( int )record.numTaps );

	// every found path for the dump, by time, a merged one naming its host's place (Echo_Found)
	record.numFound = numPaths;
	record.firstFound = out.numFound;
	if( in.keepFound == 0 )
	{
		return NULL;
	}
	return Echo_Found( work, paths, numPaths );	//puncho - TE7a1: moved there, unchanged
}

//puncho start - TE7a1 (TE7-DESIGN D3)
/*
==================
Echo_MatchLate

Window B for one probe, after Echo_Match: its paths (70 to 150 ms, no pair) clamped by D4's rule (Echo_Clamp) over bins
0..15 against what window A's paths left of T there after their clamp (bin 7 is both windows'; bins 8..15 hold window
B's paths alone, so their budget is T), merged among themselves (Echo_Merge: a merge never crosses 70 ms). Then,
strongest first, a merged path is a tap while fewer than 16 are kept, fewer than 4 in its bin (the bin of its delay) and
its energy, bands summed, is at least 1/16 of T's in the bins it counts in (by its weights, so a path spilling into the
next bin is held to the mean of the two); else it is cut and its energy stays in the noise. The taps by time, after
window A's; per bin, the taps' share of T for the summary.
==================
*/
static const char* Echo_MatchLate( echoWork_t& work, int probe )
{
	const acousticEchoInput_t& in = *work.in;
	acousticEchoes_t& out = *work.out;
	acousticEchoProbe_t& record = out.probes[probe];
	echoPath_t* paths = work.latePaths.Ptr();
	const int numPaths = work.latePaths.Num();

	double budget[SND_NUM_BANDS][ACOUSTIC_ECHO_BINS];
	for( int b = 0; b < SND_NUM_BANDS; b++ )
	{
		for( int i = 0; i < ACOUSTIC_ECHO_BINS; i++ )
		{
			budget[b][i] = Max( 0.0, record.traced[b][i] - ( ( i < ACOUSTIC_ECHO_EARLY_BINS ) ? work.earlyParts[b][i] : 0.0 ) );
		}
	}
	Echo_Clamp( paths, numPaths, ACOUSTIC_ECHO_BINS, budget );
	for( int p = 0; p < numPaths; p++ )
	{
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			out.lateAnalyticTotal += paths[p].tap.analytic[b];
			out.lateClampedTotal += paths[p].tap.energy[b];
		}
		out.lateFoundByKind[paths[p].tap.kind]++;
		out.lateFoundTotal++;
	}

	Echo_Merge( work, paths, numPaths );
	// the caps and the floor, strongest first
	Echo_Sort( work.kept, work.scratch, paths, Echo_CompareStrength );
	int inBin[ACOUSTIC_ECHO_BINS];
	memset( inBin, 0, sizeof( inBin ) );
	int numKept = 0;
	for( int n = 0; n < work.kept.Num(); n++ )
	{
		echoPath_t& path = paths[work.kept[n]];
		double least = 0.0;
		for( int i = 0; i < ACOUSTIC_ECHO_BINS; i++ )
		{
			least += path.weight[i] * ( record.traced[0][i] + record.traced[1][i] + record.traced[2][i] );
		}
		const double energy = path.tap.energy[0] + path.tap.energy[1] + path.tap.energy[2];
		if( numKept < ACOUSTIC_ECHO_LATE_TAPS && inBin[path.bin] < ACOUSTIC_ECHO_LATE_BIN_TAPS && !( energy < ECHO_LATE_FLOOR * least ) )
		{
			inBin[path.bin]++;
			work.kept[numKept++] = work.kept[n];
		}
		else
		{
			path.tap.fate = ACOUSTIC_ECHO_CUT;
			out.numLateCut++;
		}
	}
	work.kept.SetNum( numKept );
	Echo_Sort( work.kept, work.scratch, paths, Echo_CompareTime );

	record.numLate = work.kept.Num();
	const char* refused = Echo_Grow( out.taps, out.numTaps, out.tapCapacity, ( int64 )out.numTaps + work.kept.Num() );
	if( refused != NULL )
	{
		return refused;
	}
	for( int n = 0; n < work.kept.Num(); n++ )
	{
		const echoPath_t& path = paths[work.kept[n]];
		out.taps[out.numTaps++] = path.tap;
		out.lateTapsByKind[path.tap.kind]++;
		out.numLateClampedTaps += path.tap.clamped;
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			for( int i = 0; i < ACOUSTIC_ECHO_BINS; i++ )
			{
				record.late[b][i] += path.part[b][i];
			}
		}
	}
	out.numLateTaps += record.numLate;
	out.minLateTaps = ( probe == 0 ) ? record.numLate : Min( out.minLateTaps, ( int )record.numLate );
	out.maxLateTaps = Max( out.maxLateTaps, ( int )record.numLate );
	for( int i = 0; i < ACOUSTIC_ECHO_BINS; i++ )
	{
		const double traced = record.traced[0][i] + record.traced[1][i] + record.traced[2][i];
		if( traced > 0.0 )
		{
			const double share = ( record.late[0][i] + record.late[1][i] + record.late[2][i] ) / traced;
			out.lateShareSum[i] += share;
			out.lateShareMax[i] = Max( out.lateShareMax[i], share );
			out.lateShareProbes[i]++;
		}
	}

	// every found path for the dump, after window A's
	record.numLateFound = numPaths;
	if( in.keepFound == 0 )
	{
		return NULL;
	}
	return Echo_Found( work, paths, numPaths );
}

// T as version 2 stores it (acousticEchoProbe_t::stored). Each bin is the float nearest its double (Echo_Float). A band's
// bins 0..7 also give the game its early sum (SndBakeEchoEarlySum), which a version 1 bake stored as Echo_Float of the
// doubles' sum, bins ascending (build 160's writer): rounded apart, the two can differ by a float step. Where they would,
// bins are stepped one float each, the largest first, each from its nearest float to the float on its double's other side
// (so each stays one of the two floats either side of its double), until they agree.
//puncho - TE7a1r1: AXTE7A1-O-1 = AXTE7A1-P-2 (Opus, Carbon): TE7a1 said a step, at most the sum's float step, cannot carry
// the sum past its rounding interval from one side. Under round-half-to-even it can: a sum on a tie rounds to the even
// float, and a step as large as the sum's own float step lands on the next tie, which rounds the other way; the greedy
// then turns back with only smaller bins left and gives up while stepping a smaller bin alone would have served. So where
// the greedy fails, every choice of bins to step (each to the float across its double, never to a subnormal) is tried, the
// fewest bins first, then the lowest mask: the first whose sum is the target. The greedy's answer stands wherever it found
// one (a bake it served keeps its bytes). False, the nearest floats kept, only when no choice serves
static float Echo_Float( const double x );	// the writer's rounding, below
static bool Echo_EarlyFloats( const double traced[ACOUSTIC_ECHO_EARLY_BINS], float stored[ACOUSTIC_ECHO_EARLY_BINS] )
{
	double sum = 0.0;
	for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
	{
		stored[i] = Echo_Float( traced[i] );
		sum += traced[i];
	}
	const float target = Echo_Float( sum );
	bool stepped[ACOUSTIC_ECHO_EARLY_BINS];
	memset( stepped, 0, sizeof( stepped ) );
	for( int step = 0; step <= ACOUSTIC_ECHO_EARLY_BINS; step++ )
	{
		const float now = SndBakeEchoEarlySum( stored );
		if( now == target )
		{
			return true;
		}
		const bool up = now < target;
		int best = -1;
		for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
		{
			const bool across = up ? ( ( double )stored[i] < traced[i] ) : ( ( double )stored[i] > traced[i] );
			if( !stepped[i] && stored[i] >= FLT_MIN && across && ( best < 0 || stored[i] > stored[best] ) )
			{
				best = i;
			}
		}
		const float moved = ( best >= 0 ) ? nextafterf( stored[best], up ? FLT_MAX : 0.0f ) : 0.0f;
		if( !( moved >= FLT_MIN ) )
		{
			break;
		}
		stored[best] = moved;
		stepped[best] = true;
	}
	//puncho start - TE7a1r1: AXTE7A1-O-1 = AXTE7A1-P-2: the choices, the greedy having failed
	float nearest[ACOUSTIC_ECHO_EARLY_BINS], across[ACOUSTIC_ECHO_EARLY_BINS];
	int stepable = 0;
	int numStepable = 0;
	for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
	{
		nearest[i] = Echo_Float( traced[i] );
		across[i] = ( ( double )nearest[i] < traced[i] ) ? nextafterf( nearest[i], FLT_MAX ) : ( ( ( double )nearest[i] > traced[i] ) ? nextafterf( nearest[i], 0.0f ) : 0.0f );
		if( across[i] >= FLT_MIN )
		{
			stepable |= 1 << i;
			numStepable++;
		}
	}
	for( int count = 1; count <= numStepable; count++ )
	{
		for( int mask = 1; mask < ( 1 << ACOUSTIC_ECHO_EARLY_BINS ); mask++ )
		{
			int bits = 0;
			for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
			{
				bits += ( mask >> i ) & 1;
			}
			if( ( mask & ~stepable ) != 0 || bits != count )
			{
				continue;
			}
			for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
			{
				stored[i] = ( ( mask >> i ) & 1 ) ? across[i] : nearest[i];
			}
			if( SndBakeEchoEarlySum( stored ) == target )
			{
				return true;
			}
		}
	}
	//puncho end
	for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
	{
		stored[i] = Echo_Float( traced[i] );
	}
	return false;
}

static void Echo_StoreCurve( acousticEchoes_t& out, acousticEchoProbe_t& record )
{
	for( int b = 0; b < SND_NUM_BANDS; b++ )
	{
		if( !Echo_EarlyFloats( record.traced[b], record.stored[b] ) )
		{
			out.earlyRoundFailed++;
		}
		for( int i = ACOUSTIC_ECHO_EARLY_BINS; i < ACOUSTIC_ECHO_BINS; i++ )
		{
			record.stored[b][i] = Echo_Float( record.traced[b][i] );
		}
	}
}
//puncho end

/*
===============================================================================

	The calls

===============================================================================
*/

/*
==================
AcousticEchoes_Find
==================
*/
//puncho - TE1r1: AXTE1M-1: returns NULL, or the reason the echoes cannot be kept (the caller fails the bake with it; out is
// then partly filled and still freed by AcousticEchoes_Free)
const char* AcousticEchoes_Find( const acousticEchoInput_t& in, acousticEchoes_t& out )
{
	memset( &out, 0, sizeof( out ) );
	out.reach = 0.5 * ECHO_MAX_SECONDS * ECHO_SPEED / ECHO_METRES;
	out.lateReach = 0.5 * ECHO_LATE_SECONDS * ECHO_SPEED / ECHO_METRES;	//puncho - TE7a1
	const int numTris = Max( in.numTris, 0 );
	const int numProbes = Max( in.numProbes, 0 );
	idTempArray<int> triSide( ( unsigned int )Max( numTris, 1 ) );
	Echo_BuildPlanes( in, out, triSide.Ptr() );
	out.numProbes = numProbes;
	out.probes = ( acousticEchoProbe_t* )Mem_ClearedAlloc( ( size_t )Max( numProbes, 1 ) * sizeof( acousticEchoProbe_t ), TAG_TOOLS );
	if( numProbes == 0 )
	{
		return NULL;
	}

	echoWork_t work;
	work.in = &in;
	work.out = &out;
	work.triSide = triSide.Ptr();
	//puncho - TE7a1: the search's reach is window B's; window A's (build 160's) is kept for its candidates and every pair
	work.reach = out.lateReach;
	work.maxLength = 2.0 * out.lateReach;
	work.reachEarly = out.reach;
	work.maxLengthEarly = 2.0 * out.reach;

	// trap 7: the grid over the probes' box widened by the reach and the margin, so every leg and point lies in it
	//puncho - TE7a1: by window B's reach
	acousticRoomsInput_t gridIn;
	memset( &gridIn, 0, sizeof( gridIn ) );
	gridIn.verts = in.verts;
	gridIn.numVerts = in.numVerts;
	gridIn.tris = in.tris;
	gridIn.triMats = in.triMats;
	gridIn.numTris = numTris;
	gridIn.spacing[0] = in.spacing;
	gridIn.spacing[1] = in.spacing;
	gridIn.spacing[2] = in.spacing;
	double boxMins[3], boxMaxs[3];
	for( int k = 0; k < 3; k++ )
	{
		boxMins[k] = in.probes[0].position[k];
		boxMaxs[k] = in.probes[0].position[k];
	}
	for( int p = 1; p < numProbes; p++ )
	{
		for( int k = 0; k < 3; k++ )
		{
			boxMins[k] = Min( boxMins[k], ( double )in.probes[p].position[k] );
			boxMaxs[k] = Max( boxMaxs[k], ( double )in.probes[p].position[k] );
		}
	}
	for( int k = 0; k < 3; k++ )
	{
		boxMins[k] -= out.lateReach + ECHO_GRID_MARGIN;
		boxMaxs[k] += out.lateReach + ECHO_GRID_MARGIN;
	}
	RoomGrid_Plan( gridIn, boxMins, boxMaxs, work.grid );
	idTempArray<int> cellFirst( ( unsigned int )work.grid.numCells + 1 );
	idTempArray<int> cellTris( ( unsigned int )Max( work.grid.numEntries, 1 ) );
	idTempArray<int> stamp( ( unsigned int )Max( numTris, 1 ) );
	RoomGrid_Fill( work.grid, cellFirst.Ptr(), cellTris.Ptr(), stamp.Ptr() );
	out.gridCellSize = work.grid.cellSize;

	idTempArray<int> triStamp( ( unsigned int )Max( numTris, 1 ) );
	idTempArray<int> planeStamp( ( unsigned int )Max( out.numPlanes, 1 ) );
	idTempArray<double> height( ( unsigned int )Max( out.numPlanes, 1 ) );
	idTempArray<byte> nearPlane( ( unsigned int )Max( out.numPlanes, 1 ) );		//puncho - TE7a1
	idTempArray<int> candidateStamp( ( unsigned int )Max( out.numPlanes, 1 ) );		//puncho - TE7a1r1: AXTE7A1-P-1
	//puncho start - TE1r1: AXTE1P-1: each plane's sides (its triangles' fronts, both for a two-sided one) and whether it is
	// narrower than ECHO_NARROW along u, v or a diagonal (its triangles' vertices projected), for Echo_Candidates
	idTempArray<byte> planeCull( ( unsigned int )Max( out.numPlanes, 1 ) );
	memset( planeCull.Ptr(), 0, planeCull.Num() );
	for( int t = 0; t < numTris; t++ )
	{
		if( out.triPlane[t] >= 0 )
		{
			planeCull[out.triPlane[t]] |= ( triSide[t] > 0 ) ? 1 : ( ( triSide[t] < 0 ) ? 2 : 3 );
		}
	}
	for( int p = 0; p < out.numPlanes; p++ )
	{
		const acousticEchoPlane_t& plane = out.planes[p];
		double u[3], v[3], dirs[4][3];
		Echo_PlaneBasis( plane.normal, u, v );
		for( int k = 0; k < 3; k++ )
		{
			dirs[0][k] = u[k];
			dirs[1][k] = v[k];
			dirs[2][k] = ( u[k] + v[k] ) * 0.70710678118654752;
			dirs[3][k] = ( u[k] - v[k] ) * 0.70710678118654752;
		}
		double lo[4], hi[4];
		for( int d = 0; d < 4; d++ )
		{
			lo[d] = DBL_MAX;
			hi[d] = -DBL_MAX;
		}
		for( int i = plane.firstTri; i < plane.firstTri + plane.numTris; i++ )
		{
			const sndMeshTri_t& tri = in.tris[out.planeTris[i]];
			for( int c = 0; c < 3; c++ )
			{
				const double x[3] = { in.verts[tri.v[c]].xyz[0], in.verts[tri.v[c]].xyz[1], in.verts[tri.v[c]].xyz[2] };
				for( int d = 0; d < 4; d++ )
				{
					const double along = Echo_Dot( x, dirs[d] );
					lo[d] = Min( lo[d], along );
					hi[d] = Max( hi[d], along );
				}
			}
		}
		for( int d = 0; d < 4; d++ )
		{
			if( hi[d] - lo[d] < ECHO_NARROW )
			{
				planeCull[p] |= 4;
			}
		}
	}
	work.planeCull = planeCull.Ptr();
	//puncho end
	memset( triStamp.Ptr(), 0, triStamp.Num() * sizeof( int ) );
	memset( planeStamp.Ptr(), 0, planeStamp.Num() * sizeof( int ) );
	memset( height.Ptr(), 0, height.Num() * sizeof( double ) );
	memset( nearPlane.Ptr(), 0, nearPlane.Num() );		//puncho - TE7a1
	work.nearPlane = nearPlane.Ptr();
	work.triStamp = triStamp.Ptr();
	work.triQuery = 0;
	//puncho - TE1r1: AXTE1M-3: the work lists grow 256 records at a time, not idList's 16
	work.candidates.SetGranularity( 256 );
	work.mirrors.SetGranularity( 256 );
	work.paths.SetGranularity( 256 );
	work.latePaths.SetGranularity( 256 );	//puncho - TE7a1
	work.order.SetGranularity( 256 );
	work.kept.SetGranularity( 256 );
	work.sorted.SetGranularity( 256 );
	work.scratch.SetGranularity( 256 );
	work.position.SetGranularity( 256 );
	work.planeStamp = planeStamp.Ptr();
	work.height = height.Ptr();
	//puncho start - TE7a1r1: AXTE7A1-P-1 (Carbon): the map's edges and corners, once, on the grid and the culls above
	memset( candidateStamp.Ptr(), 0, candidateStamp.Num() * sizeof( int ) );
	work.candidateStamp = candidateStamp.Ptr();
	idList<echoEdge_t> mapEdges;
	idList<int> mapEdgeFirst;
	idList<int> mapCornerPlanes;
	idList<byte> mapCornerSides;
	mapEdges.SetGranularity( 1024 );
	mapCornerPlanes.SetGranularity( 1024 );
	mapCornerSides.SetGranularity( 1024 );
#if !defined( ACOUSTIC_ECHOES_NO_CULL )
	Echo_MapEdges( work, mapEdges, mapEdgeFirst, mapCornerPlanes, mapCornerSides );
#endif
	work.edges = mapEdges.Ptr();
	work.edgeFirst = mapEdgeFirst.Ptr();
	work.cornerPlanes = mapCornerPlanes.Ptr();
	work.cornerSides = mapCornerSides.Ptr();
	//puncho end

	for( int p = 0; p < numProbes; p++ )
	{
		for( int k = 0; k < 3; k++ )
		{
			work.probe[k] = in.probes[p].position[k];
		}
		Echo_Candidates( work, p );
		work.mirrors.SetNum( 0 );
		work.paths.SetNum( 0 );
		work.latePaths.SetNum( 0 );		//puncho - TE7a1
		Echo_Mirrors( work );
		Echo_Series( work );
		Echo_EdgesAndCorners( work, p );		//puncho - TE7a1r1: AXTE7A1-P-1: its candidates by stamp
		Echo_Pairs( work );
		const char* refused = Echo_Match( work, p );	//puncho - TE1r1: AXTE1M-1
		if( refused != NULL )
		{
			return refused;
		}
		//puncho start - TE7a1: window B after window A (its budget is what A's clamp left), then T as version 2 stores it
		refused = Echo_MatchLate( work, p );
		if( refused != NULL )
		{
			return refused;
		}
		Echo_StoreCurve( out, out.probes[p] );
		//puncho end
	}
	return NULL;
}

/*
==================
AcousticEchoes_Free
==================
*/
void AcousticEchoes_Free( acousticEchoes_t& out )
{
	Mem_Free( out.planes );
	Mem_Free( out.planeTris );
	Mem_Free( out.triPlane );
	Mem_Free( out.probes );
	Mem_Free( out.taps );
	Mem_Free( out.found );
	memset( &out, 0, sizeof( out ) );
}

//puncho start - TE2 (TE-DESIGN D5, trap 5): BAK_PROBE_ECHOES

// the finder's kinds, bins, cap and longest chain are the section's
static_assert( ACOUSTIC_ECHO_MIRROR == SND_ECHO_MIRROR && ACOUSTIC_ECHO_EDGE == SND_ECHO_EDGE && ACOUSTIC_ECHO_CORNER == SND_ECHO_CORNER
			   && ACOUSTIC_ECHO_PAIR == SND_ECHO_PAIR && ACOUSTIC_ECHO_SERIES == SND_ECHO_SERIES && ACOUSTIC_ECHO_KINDS == SND_ECHO_KINDS, "the echo kinds" );
//puncho - TE7a1: version 2's: window A's bins and cap (version 1's), window B's caps, T's bins as written
static_assert( ACOUSTIC_ECHO_EARLY_BINS == SND_ECHO_BINS && ACOUSTIC_ECHO_MAX_TAPS == SND_ECHO_MAX_TAPS, "the echo bins and tap cap" );
static_assert( ACOUSTIC_ECHO_BINS == SND_ECHO_V2_BINS && ACOUSTIC_ECHO_LATE_TAPS == SND_ECHO_LATE_TAPS && ACOUSTIC_ECHO_LATE_BIN_TAPS == SND_ECHO_LATE_BIN_TAPS
			   && sizeof( ( ( acousticEchoProbe_t* )NULL )->stored ) == sizeof( float ) * SND_NUM_BANDS * SND_ECHO_V2_BINS, "version 2's windows and curve" );

// named[p]: the section's id of plane p when a kept tap names it, ascending by p; else -1. Returns their count
//puncho - TE7a1 (TE7-DESIGN D4): the planes window A's taps name first, ascending by p (build 160's ids, so its taps and
// planes are version 1's to the byte), then those only window B's taps name, ascending by p
static int Echo_NamePlanes( const acousticEchoes_t& echoes, int* named )
{
	for( int p = 0; p < echoes.numPlanes; p++ )
	{
		named[p] = -1;
	}
	int count = 0;
	for( int window = 0; window < 2; window++ )
	{
		for( int probe = 0; probe < echoes.numProbes; probe++ )
		{
			const acousticEchoProbe_t& record = echoes.probes[probe];
			const int first = record.firstTap + ( ( window == 0 ) ? 0 : record.numTaps );
			const int num = ( window == 0 ) ? record.numTaps : record.numLate;
			for( int t = first; t < first + num; t++ )
			{
				for( int i = 0; i < 3; i++ )
				{
					const int plane = echoes.taps[t].planes[i];
					if( plane >= 0 && named[plane] == -1 )
					{
						named[plane] = -2;		// this window's, numbered below
					}
				}
			}
		}
		for( int p = 0; p < echoes.numPlanes; p++ )
		{
			named[p] = ( named[p] == -2 ) ? count++ : named[p];
		}
	}
	return count;
}

/*
==================
AcousticEchoes_SectionBytes
==================
*/
uint32 AcousticEchoes_SectionBytes( const acousticEchoes_t& echoes )
{
	idTempArray<int> named( ( unsigned int )Max( echoes.numPlanes, 1 ) );
	const int numNamed = Echo_NamePlanes( echoes, named.Ptr() );
	// at most SND_ECHO_MAX_TAPS taps a probe: past 2^32 bytes only for some 2.6 million probes, which no bake places
	//puncho - TE7a1: version 2: its head and probe records, at most 48 taps a probe: past 2^32 bytes only past some 1.6
	// million probes
	const uint64 bytes = ( uint64 )SND_SIZE_ECHO_HEAD2 + ( uint64 )SND_SIZE_ECHO_PLANE * numNamed
						 + ( uint64 )SND_SIZE_ECHO_PROBE2( ACOUSTIC_ECHO_BINS ) * echoes.numProbes + ( uint64 )SND_SIZE_ECHO_TAP * echoes.numTaps;
	return ( bytes <= 0xffffffffull ) ? ( uint32 )bytes : 0xffffffffu;
}

//puncho - TE2r1: AXTE2P-1: every float of the section, rounded once from its double: under FLT_MIN (a subnormal, either
// zero, a double too small for a float) it is +0.0f. A raw cast wrote -0.0 (tester2's planes held 11) and subnormals the
// game, which runs with flush-to-zero and denormals-are-zero (RBDoom3BFG sets both, rbdmap neither), reads as 0: its
// validator now refuses both, so the section holds neither, whatever the FPU's modes when it is baked
//puncho - TE2r1: AXTE1C-R2-1: the cast float is flushed, not the double, so the rule holds under flush-to-zero too (a
// double just under FLT_MIN that rounds up to FLT_MIN is kept as FLT_MIN, a normal float)
static float Echo_Float( const double x )
{
	const float f = ( float )x;
	return ( fabsf( f ) < FLT_MIN ) ? 0.0f : f;
}

/*
==================
AcousticEchoes_WriteSection

Each record built zeroed, filled, then copied in: the head; the named planes (normal and distance, as float); per probe
its first tap and count, the share, the traced sum of bins 0..7 a band (summed in double, bins ascending) and R; per tap
its chain renumbered, kind, order, delay, length, direction, energy after the match and the fraction. Every float
through Echo_Float (TE2r1: AXTE2P-1).
TE7a1 (TE7-DESIGN D4): version 2: its head (numBins 16, maxDelay 7,055); per probe its first tap, window A's and window
B's counts, the share (window A's, version 1's) and T as acousticEchoProbe_t::stored holds it (Echo_StoreCurve: Echo_Float,
bins 0..7 stepped so the game's early sums are version 1's); R and the early sums are not written
==================
*/
void AcousticEchoes_WriteSection( const acousticEchoes_t& echoes, byte* section )
{
	idTempArray<int> named( ( unsigned int )Max( echoes.numPlanes, 1 ) );
	const int numNamed = Echo_NamePlanes( echoes, named.Ptr() );

	sndBakeEchoHead2_t head;	//puncho - TE7a1: version 2's
	memset( &head, 0, sizeof( head ) );
	head.version = SND_BAKE_ECHO_VERSION;
	head.numProbes = echoes.numProbes;
	head.numPlanes = numNamed;
	head.numTaps = echoes.numTaps;
	head.speedOfSound = Echo_Float( SND_ECHO_SPEED );		//puncho - TE2r1: AXTE2P-1: every float (these two exactly theirs)
	head.metresPerUnit = Echo_Float( SND_ECHO_METRES );
	head.sampleRate = SND_ECHO_RATE;
	head.maxTaps = SND_ECHO_V2_MAX_TAPS;	//puncho - TE7a1: a probe's run, both windows
	head.numBins = ACOUSTIC_ECHO_BINS;		//puncho - TE7a1
	head.maxDelay = SND_ECHO_V2_MAX_DELAY;
	memcpy( section, &head, sizeof( head ) );
	byte* at = section + SND_SIZE_ECHO_HEAD2;

	//puncho - TE7a1: in their ids' order (Echo_NamePlanes: window A's, then window B's own), not p's
	idTempArray<int> byId( ( unsigned int )Max( numNamed, 1 ) );
	for( int p = 0; p < echoes.numPlanes; p++ )
	{
		if( named[p] >= 0 )
		{
			byId[named[p]] = p;
		}
	}
	for( int id = 0; id < numNamed; id++ )
	{
		const int p = byId[id];
		const acousticEchoPlane_t& source = echoes.planes[p];
		sndBakeEchoPlane_t plane;
		memset( &plane, 0, sizeof( plane ) );
		//puncho - TE2r1: AXTE2P-1: through Echo_Float (an axis plane's -0.0 components)
		for( int k = 0; k < 3; k++ )
		{
			plane.normal[k] = Echo_Float( source.normal[k] );
		}
		plane.dist = Echo_Float( source.dist );
		memcpy( at, &plane, sizeof( plane ) );
		at += SND_SIZE_ECHO_PLANE;
	}

	//puncho - TE7a1: version 2's records: the 12 B record, then T (version 1's record with the early sums and R was here)
	for( int p = 0; p < echoes.numProbes; p++ )
	{
		const acousticEchoProbe_t& source = echoes.probes[p];
		sndBakeEchoProbe2_t record;
		memset( &record, 0, sizeof( record ) );
		record.firstTap = source.firstTap;
		record.numTaps = ( uint16 )source.numTaps;
		record.numLate = ( uint16 )source.numLate;
		//puncho - TE2r1: AXTE2P-1: through Echo_Float (a rest or share far under the curve's floor)
		record.share = Echo_Float( source.share );
		memcpy( at, &record, sizeof( record ) );
		memcpy( at + SND_SIZE_ECHO_PROBE2_FIXED, source.stored, sizeof( source.stored ) );
		at += SND_SIZE_ECHO_PROBE2( ACOUSTIC_ECHO_BINS );
	}

	for( int t = 0; t < echoes.numTaps; t++ )
	{
		const acousticEchoTap_t& source = echoes.taps[t];
		sndBakeEchoTap_t tap;
		memset( &tap, 0, sizeof( tap ) );
		for( int i = 0; i < 3; i++ )
		{
			tap.planes[i] = ( source.planes[i] >= 0 ) ? named[source.planes[i]] : -1;
		}
		tap.kind = ( uint8 )source.kind;
		tap.order = ( uint8 )source.order;
		tap.delay = ( uint16 )source.delay;
		//puncho - TE2r1: AXTE2P-1: through Echo_Float (an axis direction's -0.0, an energy the air took to a subnormal)
		tap.length = Echo_Float( source.length );
		for( int k = 0; k < 3; k++ )
		{
			tap.direction[k] = Echo_Float( source.direction[k] );
		}
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			tap.energy[b] = Echo_Float( source.energy[b] );
		}
		tap.fraction = Echo_Float( source.fraction );
		memcpy( at, &tap, sizeof( tap ) );
		at += SND_SIZE_ECHO_TAP;
	}
}
//puncho end

//puncho start - TE1r1: AXTE1C-4, AXTE1P-3: every line built whole, then printed by one common->Printf: with
// com_timestampPrints each call is marked, so a line printed in pieces was cut by markers (oracle.py read none), and
// 55,000 calls added 75 s to a dump of tester2
struct echoLine_t
{
	char			text[2048];			// the longest line, a found path's, is under 300 characters; TE7a1: the summary's under 1,000
	int				length;
};

static void Echo_LineBegin( echoLine_t& line )
{
	line.text[0] = '\0';
	line.length = 0;
}

static void Echo_LineAdd( echoLine_t& line, const char* fmt, ... )
{
	const int room = ( int )sizeof( line.text ) - line.length;
	if( room <= 1 )
	{
		return;
	}
	va_list args;
	va_start( args, fmt );
	const int written = idStr::vsnPrintf( line.text + line.length, room, fmt, args );
	va_end( args );
	// a part that does not fit is cut, and the line ends there
	line.length = ( written < 0 ) ? ( int )sizeof( line.text ) - 1 : line.length + written;
}

static void Echo_LinePrint( const echoLine_t& line )
{
	common->Printf( "%s\n", line.text );
}

// one tap's or found path's fields, after the prefix the caller added
static void Echo_LineTap( echoLine_t& line, const acousticEchoTap_t& tap )
{
	Echo_LineAdd( line, "delay %4i order %2i %-6s planes ", tap.delay, tap.order, echoKindNames[tap.kind] );
	if( tap.kind == ACOUSTIC_ECHO_SERIES )
	{
		Echo_LineAdd( line, "%i<>%i", tap.planes[0], tap.planes[1] );
	}
	else
	{
		Echo_LineAdd( line, "%i", tap.planes[0] );
		for( int i = 1; i < 3 && tap.planes[i] >= 0; i++ )
		{
			Echo_LineAdd( line, ">%i", tap.planes[i] );
		}
	}
	Echo_LineAdd( line, " length %.3f from ( %.3f %.3f %.3f ) fraction %.3f dB %.2f %.2f %.2f", tap.length, tap.direction[0], tap.direction[1],
				  tap.direction[2], tap.fraction, Echo_Db( tap.energy[0] ), Echo_Db( tap.energy[1] ), Echo_Db( tap.energy[2] ) );
}
//puncho end

/*
==================
AcousticEchoes_Print
==================
*/
//puncho - TE1r1: AXTE1C-4: each line through an echoLine_t, one common->Printf a line; the text of every line as before,
// but the summary's ratio label (AXTE1C-6)
//puncho - TE7a1 (the TE7a1 row): window A's lines as build 160 printed them (its taps, paths, T and R of bins 0..7), then
// window B's own lines: "late:" a probe, bins 7..15 a band (T and the late taps), "late tap" and "late path" (a merged
// one "into late path", its place among window B's); the summary line keeps window A's figures and adds window B's (its
// taps by kind, its paths, its clamp, the caps' and floor's cut, and per bin 8..15 the late taps' share of T, the mean over
// the probes with T there and the largest), then the grid cell and the pass's ms as before
void AcousticEchoes_Print( const char* mapName, const acousticEchoInput_t& in, const acousticEchoes_t& echoes, bool dump, int ms )
{
	echoLine_t line;
	if( dump )
	{
		static const char* const fateNames[4] = { "kept", "merged", "cut", "empty" };
		idTempArray<byte> named( ( unsigned int )Max( echoes.numPlanes, 1 ) );
		memset( named.Ptr(), 0, named.Num() );
		for( int p = 0; p < echoes.numProbes; p++ )
		{
			const acousticEchoProbe_t& record = echoes.probes[p];
			double traced = 0.0;
			double tracedLate = 0.0;	//puncho - TE7a1: bins 8..15
			for( int b = 0; b < SND_NUM_BANDS; b++ )
			{
				for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )	//puncho - TE7a1: window A's bins, as before
				{
					traced += record.traced[b][i];
				}
				for( int i = ACOUSTIC_ECHO_EARLY_BINS; i < ACOUSTIC_ECHO_BINS; i++ )
				{
					tracedLate += record.traced[b][i];
				}
			}
			Echo_LineBegin( line );
			Echo_LineAdd( line, "bakeAcoustics: %s echo probe %i at ( %.3f %.3f %.3f ): %i taps of %i paths, share %.4f, traced 0-80 ms %.2f dB", mapName, p,
						  in.probes[p].position[0], in.probes[p].position[1], in.probes[p].position[2], record.numTaps, record.numFound, record.share,
						  Echo_Db( traced ) );
			Echo_LinePrint( line );
			//puncho - TE7a1: window B's
			Echo_LineBegin( line );
			Echo_LineAdd( line, "bakeAcoustics: %s echo probe %i late: %i taps of %i paths, traced 80-160 ms %.2f dB", mapName, p, record.numLate,
						  record.numLateFound, Echo_Db( tracedLate ) );
			Echo_LinePrint( line );
			for( int b = 0; b < SND_NUM_BANDS; b++ )
			{
				Echo_LineBegin( line );
				Echo_LineAdd( line, "bakeAcoustics: %s echo probe %i band %i traced dB", mapName, p, b );
				for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )	//puncho - TE7a1: window A's bins, as before
				{
					Echo_LineAdd( line, " %.2f", Echo_Db( record.traced[b][i] ) );
				}
				Echo_LineAdd( line, ", rest dB" );
				for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
				{
					Echo_LineAdd( line, " %.2f", Echo_Db( record.rest[b][i] ) );
				}
				Echo_LinePrint( line );
			}
			//puncho start - TE7a1: bins 7..15 a band, T and window B's taps
			for( int b = 0; b < SND_NUM_BANDS; b++ )
			{
				Echo_LineBegin( line );
				Echo_LineAdd( line, "bakeAcoustics: %s echo probe %i band %i bins 7-15 traced dB", mapName, p, b );
				for( int i = ACOUSTIC_ECHO_EARLY_BINS - 1; i < ACOUSTIC_ECHO_BINS; i++ )
				{
					Echo_LineAdd( line, " %.2f", Echo_Db( record.traced[b][i] ) );
				}
				Echo_LineAdd( line, ", late taps dB" );
				for( int i = ACOUSTIC_ECHO_EARLY_BINS - 1; i < ACOUSTIC_ECHO_BINS; i++ )
				{
					Echo_LineAdd( line, " %.2f", Echo_Db( record.late[b][i] ) );
				}
				Echo_LinePrint( line );
			}
			//puncho end
			for( int n = 0; n < record.numTaps; n++ )
			{
				const acousticEchoTap_t& tap = echoes.taps[record.firstTap + n];
				Echo_LineBegin( line );
				Echo_LineAdd( line, "bakeAcoustics: %s echo probe %i tap %2i ", mapName, p, n );
				Echo_LineTap( line, tap );
				Echo_LineAdd( line, " %s, %i merged", ( tap.clamped != 0 ) ? "clamped" : "not clamped", tap.merged );
				Echo_LinePrint( line );
			}
			//puncho start - TE7a1: window B's taps, after window A's
			for( int n = 0; n < record.numLate; n++ )
			{
				const acousticEchoTap_t& tap = echoes.taps[record.firstTap + record.numTaps + n];
				Echo_LineBegin( line );
				Echo_LineAdd( line, "bakeAcoustics: %s echo probe %i late tap %2i ", mapName, p, n );
				Echo_LineTap( line, tap );
				Echo_LineAdd( line, " %s, %i merged", ( tap.clamped != 0 ) ? "clamped" : "not clamped", tap.merged );
				Echo_LinePrint( line );
			}
			//puncho end
			//puncho - TE7a1: window A's found paths, then window B's ("late path"), each window's places its own
			for( int n = 0; n < record.numFound + record.numLateFound && echoes.found != NULL; n++ )
			{
				const bool late = ( n >= record.numFound );
				const acousticEchoTap_t& tap = echoes.found[record.firstFound + n];
				Echo_LineBegin( line );
				Echo_LineAdd( line, "bakeAcoustics: %s echo probe %i %spath %3i ", mapName, p, late ? "late " : "", late ? n - record.numFound : n );
				Echo_LineTap( line, tap );
				Echo_LineAdd( line, " analytic dB %.2f %.2f %.2f, %s", Echo_Db( tap.analytic[0] ), Echo_Db( tap.analytic[1] ), Echo_Db( tap.analytic[2] ),
							  fateNames[tap.fate] );
				if( tap.fate == ACOUSTIC_ECHO_MERGED )
				{
					Echo_LineAdd( line, " into %spath %i", late ? "late " : "", tap.host );
				}
				Echo_LinePrint( line );
				for( int i = 0; i < 3; i++ )
				{
					if( tap.planes[i] >= 0 )
					{
						named[tap.planes[i]] = 1;
					}
				}
			}
		}
		for( int p = 0; p < echoes.numPlanes; p++ )
		{
			if( named[p] != 0 )
			{
				const acousticEchoPlane_t& plane = echoes.planes[p];
				common->Printf( "bakeAcoustics: %s echo plane %i normal ( %.6f %.6f %.6f ) dist %.4f, %i tris, bounds ( %.1f %.1f %.1f ) ( %.1f %.1f %.1f )\n",
								mapName, p, plane.normal[0], plane.normal[1], plane.normal[2], plane.dist, plane.numTris, plane.mins[0], plane.mins[1],
								plane.mins[2], plane.maxs[0], plane.maxs[1], plane.maxs[2] );
			}
		}
	}

	// the summary line, always
	//puncho - TE1r1: AXTE1C-6 (carried): the ratio relabelled: a unit check in bin 0 only; past it, order 1's share of T
	//puncho - TE7a1: window A's taps (all less window B's), as build 160 counted them
	const int earlyTaps = echoes.numTaps - echoes.numLateTaps;
	const double meanTaps = ( echoes.numProbes > 0 ) ? ( double )earlyTaps / echoes.numProbes : 0.0;
	const double clampedShare = ( echoes.analyticTotal > 0.0 ) ? 1.0 - echoes.clampedTotal / echoes.analyticTotal : 0.0;
	Echo_LineBegin( line );
	Echo_LineAdd( line, "bakeAcoustics: %s echoes: %i probes, %i planes, %i taps (a probe min %i mean %.2f max %i), %lld paths (%lld mirror, %lld edge, "
				  "%lld corner, %lld pair, %lld series), clamped %.2f %% of the paths' energy and %i of the taps, traced over order-1 analytic by bin "
				  "(a unit check in bin 0 only)", mapName, echoes.numProbes, echoes.numPlanes, earlyTaps, echoes.minTaps, meanTaps, echoes.maxTaps,
				  ( long long )echoes.foundTotal, ( long long )echoes.foundByKind[ACOUSTIC_ECHO_MIRROR], ( long long )echoes.foundByKind[ACOUSTIC_ECHO_EDGE],
				  ( long long )echoes.foundByKind[ACOUSTIC_ECHO_CORNER], ( long long )echoes.foundByKind[ACOUSTIC_ECHO_PAIR],
				  ( long long )echoes.foundByKind[ACOUSTIC_ECHO_SERIES], 100.0 * clampedShare, echoes.numClampedTaps );
	for( int i = 0; i < ACOUSTIC_ECHO_EARLY_BINS; i++ )
	{
		if( echoes.ratioAnalytic[i] > 0.0 )
		{
			Echo_LineAdd( line, " %.3f", echoes.ratioTraced[i] / echoes.ratioAnalytic[i] );
		}
		else
		{
			Echo_LineAdd( line, " -" );
		}
	}
	//puncho start - TE7a1: window B's figures
	const double meanLate = ( echoes.numProbes > 0 ) ? ( double )echoes.numLateTaps / echoes.numProbes : 0.0;
	const double lateClampedShare = ( echoes.lateAnalyticTotal > 0.0 ) ? 1.0 - echoes.lateClampedTotal / echoes.lateAnalyticTotal : 0.0;
	Echo_LineAdd( line, "; late (70 to 150 ms): %i taps (a probe min %i mean %.2f max %i; %i mirror, %i edge, %i corner, %i series), %lld paths (%lld mirror, "
				  "%lld edge, %lld corner, %lld series), clamped %.2f %% of their energy and %i of the taps, %i cut by the caps or the floor, the late "
				  "taps' share of traced by bin 8-15 (mean/max)", echoes.numLateTaps, echoes.minLateTaps, meanLate, echoes.maxLateTaps,
				  echoes.lateTapsByKind[ACOUSTIC_ECHO_MIRROR], echoes.lateTapsByKind[ACOUSTIC_ECHO_EDGE], echoes.lateTapsByKind[ACOUSTIC_ECHO_CORNER],
				  echoes.lateTapsByKind[ACOUSTIC_ECHO_SERIES], ( long long )echoes.lateFoundTotal, ( long long )echoes.lateFoundByKind[ACOUSTIC_ECHO_MIRROR],
				  ( long long )echoes.lateFoundByKind[ACOUSTIC_ECHO_EDGE], ( long long )echoes.lateFoundByKind[ACOUSTIC_ECHO_CORNER],
				  ( long long )echoes.lateFoundByKind[ACOUSTIC_ECHO_SERIES], 100.0 * lateClampedShare, echoes.numLateClampedTaps, echoes.numLateCut );
	for( int i = ACOUSTIC_ECHO_EARLY_BINS; i < ACOUSTIC_ECHO_BINS; i++ )
	{
		if( echoes.lateShareProbes[i] > 0 )
		{
			Echo_LineAdd( line, " %.3f/%.3f", echoes.lateShareSum[i] / echoes.lateShareProbes[i], echoes.lateShareMax[i] );
		}
		else
		{
			Echo_LineAdd( line, " -" );
		}
	}
	if( echoes.earlyRoundFailed > 0 )
	{
		Echo_LineAdd( line, ", %i bands' early sums unlike version 1's", echoes.earlyRoundFailed );
	}
	//puncho end
	Echo_LineAdd( line, ", grid cell %.0f, %i ms", echoes.gridCellSize, ms );
	Echo_LinePrint( line );
}

#endif // USE_STEAMAUDIO_BAKE
#endif // !DMAP
