/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

#include "Game_local.h"
#include "../idlib/hashing/CRC32.h"
#include "../framework/AtomicFileStage.h"
#include <atomic>	//puncho - Phase 2C 2C-7 K3: pvsBuild_t::stopPassages

extern idCVar dmap_phaseTimes; //puncho - TC0

static idCVar g_pvsCache( "g_pvsCache", "1", CVAR_GAME | CVAR_BOOL, "cache static map PVS by ordered portal geometry" );
static idCVar g_pvsCacheVerify( "g_pvsCacheVerify", "0", CVAR_GAME | CVAR_BOOL, "recompute and compare a cached map PVS" );

//puncho start - Phase 2C 2C-7 K3: the PVS build's limits. Each is a count, the same on every run and for every number of
// workers, and each gives a coarser PVS that is a bitwise superset of the exact one (areas see more, never less); no .bpvs
// is written after a limit. They are a guard against a build that would hang a load, not a tuning knob: every map that
// built before and a 20,400-portal-pair grid stay exact at the defaults.
static idCVar g_pvsMaxPortals( "g_pvsMaxPortals", "40960", CVAR_GAME | CVAR_INTEGER, "a map with more PVS portals than this builds no PVS: every area sees every area (the build keeps one bit a portal pair, P x P / 8 bytes: 210 MB at 40960, 8.6 GB at 262144); 0 = 262144; dmap's 'portal summary' warns past 40960", 0, 262144 );
static idCVar g_pvsMaxPassageMB( "g_pvsMaxPassageMB", "512", CVAR_GAME | CVAR_INTEGER, "when the PVS build's packed passages pass this many MB, none is used and every portal keeps its front PVS; 0 = no limit", 0, 1 << 20 );
static idCVar g_pvsMaxWorkM( "g_pvsMaxWorkM", "2500", CVAR_GAME | CVAR_INTEGER, "the PVS build stops after this many million work units (passage box and plane tests, live words of the flood): a portal not done keeps its front PVS, and so does a portal that alone takes more than 1/256 of it; 0 = no limit", 0, 1 << 30 );
static idCVar g_pvsWorkers( "g_pvsWorkers", "-1", CVAR_GAME | CVAR_INTEGER, "jobs of the PVS build: -1 = as many as the job system has workers (one of them runs on the calling thread), 0 or 1 = build on the calling thread; the PVS and the work counted are the same for every value", -1, 32 );

enum pvsLimit_t
{
	PVS_LIMIT_NONE,
	PVS_LIMIT_PORTALS,		// g_pvsMaxPortals: no build
	PVS_LIMIT_PASSAGES,		// g_pvsMaxPassageMB: no passage used
	PVS_LIMIT_WORK			// g_pvsMaxWorkM: the build stopped part way, or a root passed its share
};

// one PVS build at a time (idPVS::Init on the game's thread); Init resets them
static pvsLimit_t	pvsLimitHit = PVS_LIMIT_NONE;
static int64		pvsWork = 0;			// work units of the passages and the flood
static int64		pvsPassageBytes = 0;	// bytes of the packed passages made
static int			pvsJobs = 0;			// jobs of the last build, 0 = none ran

static ID_INLINE int PvsBitsInByte( int b )
{
	b = b - ( ( b >> 1 ) & 0x55 );
	b = ( b & 0x33 ) + ( ( b >> 2 ) & 0x33 );
	return ( b + ( b >> 4 ) ) & 0x0F;
}
//puncho end

// Bump when FrontPortalPVS, PassagePVS or AreaPVSFromPortalPVS changes.
static const int PVS_CACHE_VERSION = 1;
static const unsigned int PVS_CACHE_MAGIC = ( 'B' << 24 ) | ( 'P' << 16 ) | ( 'V' << 8 ) | 'S';

#define MAX_BOUNDS_AREAS	16


/*
================
idPVS::idPVS
================
*/
idPVS::idPVS()
{
	initMilliseconds = 0;
	int i;

	numAreas = 0;
	numPortals = 0;

	connectedAreas = NULL;
	areaQueue = NULL;
	areaPVS = NULL;

	for( i = 0; i < MAX_CURRENT_PVS; i++ )
	{
		currentPVS[i].handle.i = -1;
		currentPVS[i].handle.h = 0;
		currentPVS[i].pvs = NULL;
	}

}

/*
================
idPVS::~idPVS
================
*/
idPVS::~idPVS()
{
	Shutdown();
}

/*
================
idPVS::GetPortalCount
================
*/
int idPVS::GetPortalCount() const
{
	int i, na, np;

	na = gameRenderWorld->NumAreas();
	np = 0;
	for( i = 0; i < na; i++ )
	{
		np += gameRenderWorld->NumPortalsInArea( i );
	}
	return np;
}

//puncho start - Phase 2C 2C-7 K3: the exact PVS build, made fast (plans/single-map/2C/K7/pvsdesign: SYNTHESIS.md, A/).
// The area PVS is bit for bit what the stock build gave. What differs:
//  - Roots are flooded in ascending order of their mightSee count (ties by index), in waves of 1, 1, 2, 4 ... up to
//    PVS_WAVE roots. A root uses as its filter only roots of earlier waves, so the work counted does not depend on the
//    number of workers. The result does not depend on the order: any superset of a portal's exact vis is a valid filter,
//    because every portal of a chain that continues past a portal lies in that portal's own exact vis.
//  - Bit sets are 64-bit words. A packed set keeps a summary (one bit a word) and only the nonzero words; passages and
//    finished vis rows are packed sets. The flood visits only the words live in all of its operands.
//  - The passage candidates come from a tree of area boxes: a subtree behind one passage plane by a margin is skipped, a
//    subtree in front of all planes by a margin is taken whole, a portal of any other area gets stock's test and clip.
//  - The front pass, the passages, the roots of a wave and the area rows run as jobs, one job a worker, each taking
//    indices from a shared counter. Every job writes only its own portal's or area's data.
// Work units: one a box classed and one a portal box tested against a plane (passages); one a live summary word and one a
// live word of an AND (flood).

#define PVS_WAVE				256		// most roots a wave
#define PVS_INLINE_PORTALS		512		// fewer portals than this: one job, on the calling thread
#define PVS_MAX_JOBS			32
#define PVS_ARENA_WORDS			( 1 << 17 )
#define MAX_PASSAGE_BOUNDS		128

static ID_INLINE int PvsCountBitsSoft( uint64 v )
{
	v = v - ( ( v >> 1 ) & 0x5555555555555555ULL );
	v = ( v & 0x3333333333333333ULL ) + ( ( v >> 2 ) & 0x3333333333333333ULL );
	return ( int )( ( ( ( v + ( v >> 4 ) ) & 0x0F0F0F0F0F0F0F0FULL ) * 0x0101010101010101ULL ) >> 56 );
}

#if defined( _MSC_VER ) && defined( _M_X64 )
#include <intrin.h>
// __popcnt64 is the POPCNT instruction, which some x64 CPUs lack: PVS_Build asks the CPU (cpuid leaf 1, ECX bit 23)
// before any job runs
static bool pvsPopcnt = false;
static ID_INLINE int PvsCountBits( uint64 v )
{
	return pvsPopcnt ? ( int )__popcnt64( v ) : PvsCountBitsSoft( v );
}
static ID_INLINE int PvsLowBit( uint64 v )
{
	unsigned long i;
	_BitScanForward64( &i, v );
	return ( int )i;
}
#elif defined( __GNUC__ ) || defined( __clang__ )
static ID_INLINE int PvsCountBits( uint64 v )
{
	return __builtin_popcountll( v );
}
static ID_INLINE int PvsLowBit( uint64 v )
{
	return __builtin_ctzll( v );
}
#else
static ID_INLINE int PvsCountBits( uint64 v )
{
	return PvsCountBitsSoft( v );
}
static ID_INLINE int PvsLowBit( uint64 v )
{
	return PvsCountBits( ( v & ( 0 - v ) ) - 1 );
}
#endif

typedef struct pvsPortal_s
{
	int					areaNum;		// area this portal leads to
	int					mightSeeCount;	// bits of mightSee: the root order
	idWinding* 			w;				// winding goes counter clockwise seen from the area this portal is part of
	idBounds			bounds;			// winding bounds
	idPlane				plane;			// winding plane, normal points towards the area this portal leads to
	uint64* 			mightSee;		// front PVS, a row of pvsBuild_t::rows
	const uint64** 		passages;		// a packed set a portal of the area this portal leads to, or NULL
	const uint64* 		vis;			// packed set; set after the wave of this root (or the front PVS after a limit)
	const uint64* 		visPending;		// the root's result until its wave is over
} pvsPortal_t;

typedef struct pvsArea_s
{
	int					numPortals;		// number of portals in this area
	int					firstPortal;	// the portals of an area are firstPortal .. firstPortal + numPortals - 1
	idBounds			bounds;			// bounds of all portals of the area
	int					visibleAreas;	// bits of the area's PVS row
} pvsArea_t;

// a node of the area tree; a leaf (left < 0) is the one area leafOrder[lo]
typedef struct pvsTreeNode_s
{
	idVec3				center, extents;
	float				size;			// sum of the box corners' absolute coordinates, for the margin
	int					lo, hi;			// its areas: leafOrder[lo .. hi-1]
	int					left, right;
} pvsTreeNode_t;

typedef struct pvsFrame_s
{
	const pvsPortal_t* 	portal;
	int					next;			// next passage of the portal to look at
} pvsFrame_t;

enum pvsPhase_t
{
	PVS_PHASE_FRONT,
	PVS_PHASE_PASSAGES,
	PVS_PHASE_FLOOD,
	PVS_PHASE_AREAS
};

// the state of one worker job; nothing in it is shared
struct pvsJob_t
{
	struct pvsBuild_t* 	build;
	idList<uint64*>		chunks;			// the arena: packed sets are freed all at once
	int					chunkUsed;
	uint64* 			rowA;			// W words: the front pass's raw row, a passage's canSee, a root's vis
	idList<uint64*>		levels;			// the flood stack: a level is top, sum[S], words[W]
	idList<pvsFrame_t>	frames;
	idList<int>			areaStack;
	int* 				areaSeen;
	idPlane				bounds[MAX_PASSAGE_BOUNDS];
	int					sides[MAX_PASSAGE_BOUNDS];
	int64				passageBytes;
	int64				passageWork;
	int64				floodWork;
	int					rootsCapped;
	bool				maxBounds;
};

struct pvsBuild_t
{
	int					numAreas, numPortals;
	int					areaVisBytes;
	byte* 				areaPVS;
	int					W, S, head;		// words a row, summary words, words of a packed set before its nonzero words
	pvsPortal_t* 		portals;
	pvsArea_t* 			areas;
	uint64* 			rows;			// numPortals x W: every portal's mightSee
	pvsTreeNode_t* 		tree;
	int					numTreeNodes;
	int* 				leafOrder;
	int					numLeaves;
	int* 				order;			// the roots, fewest mightSee first
	pvsJob_t* 			jobs;
	int					numJobs;
	idParallelJobList* 	jobList;
	// the phase the jobs are running
	pvsPhase_t			phase;
	int					rangeStart, rangeNum, chunk;
	idSysInterlockedInteger nextIndex;
	// limits, in the jobs' own counts
	int64				workLimit;		// 0 = none
	int64				rootWorkLimit;
	int64				passageByteLimit;	// 0 = none
	idSysInterlockedInteger passageKB;	// whole KB of the portals finished so far: past the limit the total is too
	idSysInterlockedInteger passageWorkK;	// whole 1024 units of the portals finished so far
	std::atomic<bool>	stopPassages;	// a hint between the passage jobs (relaxed): the limit itself is decided from the totals after the phase
};

static ID_INLINE bool PvsTestBit( const uint64* bits, int i )
{
	return ( ( bits[ i >> 6 ] >> ( i & 63 ) ) & 1 ) != 0;
}

static ID_INLINE void PvsSetBit( uint64* bits, int i )
{
	bits[ i >> 6 ] |= ( uint64 )1 << ( i & 63 );
}

// the bits first .. end-1 of word w of a row
static ID_INLINE uint64 PvsRangeMask( int w, int first, int end )
{
	uint64 m = ~( uint64 )0;
	if( w == ( first >> 6 ) )
	{
		m &= ~( uint64 )0 << ( first & 63 );
	}
	if( w == ( ( end - 1 ) >> 6 ) && ( end & 63 ) )
	{
		m &= ~( uint64 )0 >> ( 64 - ( end & 63 ) );
	}
	return m;
}

static uint64* PVS_ArenaAlloc( pvsJob_t* job, int words )
{
	if( job->chunks.Num() == 0 || job->chunkUsed + words > PVS_ARENA_WORDS )
	{
		// a set larger than a chunk gets a chunk of its own; the next set starts a new one
		const int size = Max( words, PVS_ARENA_WORDS );
		job->chunks.Append( ( uint64* )Mem_Alloc( ( size_t )size * sizeof( uint64 ), TAG_PVS ) );
		job->chunkUsed = ( size > PVS_ARENA_WORDS ) ? PVS_ARENA_WORDS : 0;
		if( size > PVS_ARENA_WORDS )
		{
			return job->chunks[ job->chunks.Num() - 1 ];
		}
	}
	uint64* p = job->chunks[ job->chunks.Num() - 1 ] + job->chunkUsed;
	job->chunkUsed += words;
	return p;
}

/*
================
PVS_Pack

A packed set: sum[S] (bit w set: word w of the row is nonzero), rank[S] (32 bits each, in ( S + 1 ) / 2 words: the nonzero
words before summary word k), then the nonzero words in order. Word w is words[ rank[w >> 6] + bits of sum[w >> 6] below w ].
================
*/
static const uint64* PVS_Pack( pvsJob_t* job, const uint64* row, int64& bytes )
{
	const pvsBuild_t* b = job->build;
	int n = 0;
	for( int w = 0; w < b->W; w++ )
	{
		n += ( row[w] != 0 );
	}
	uint64* set = PVS_ArenaAlloc( job, b->head + n );
	unsigned int* rank = ( unsigned int* )( set + b->S );
	uint64* out = set + b->head;
	int r = 0;
	for( int k = 0; k < b->S; k++ )
	{
		uint64 sum = 0;
		rank[k] = r;
		const int end = Min( b->W, ( k + 1 ) * 64 );
		for( int w = k * 64; w < end; w++ )
		{
			if( row[w] )
			{
				sum |= ( uint64 )1 << ( w & 63 );
				out[r++] = row[w];
			}
		}
		set[k] = sum;
	}
	bytes += ( int64 )( b->head + n ) * sizeof( uint64 );
	return set;
}

/*
================
PVS_FrontPortal

Stock's pair tests of one portal into the job's row, then the front flood into the portal's mightSee. One scan of an area
takes all its portals of the row, so an area is scanned once; the set reached does not depend on the order of the scans.
================
*/
static void PVS_FrontPortal( pvsJob_t* job, int portalNum )
{
	const pvsBuild_t* b = job->build;
	pvsPortal_t* p1 = &b->portals[portalNum];
	uint64* raw = job->rowA;
	int j, k, p, side1, side2, areaSide;

	memset( raw, 0, b->W * sizeof( uint64 ) );

	for( j = 0; j < b->numAreas; j++ )
	{
		const pvsArea_t* area = &b->areas[j];

		areaSide = side1 = area->bounds.PlaneSide( p1->plane );

		// if the whole area is at the back side of the portal
		if( areaSide == PLANESIDE_BACK )
		{
			continue;
		}

		for( p = 0; p < area->numPortals; p++ )
		{
			const pvsPortal_t* p2 = &b->portals[ area->firstPortal + p ];

			// if we the whole area is not at the front we need to check
			if( areaSide != PLANESIDE_FRONT )
			{
				// if the second portal is completely at the back side of the first portal
				side1 = p2->bounds.PlaneSide( p1->plane );
				if( side1 == PLANESIDE_BACK )
				{
					continue;
				}
			}

			// if the first portal is completely at the front of the second portal
			side2 = p1->bounds.PlaneSide( p2->plane );
			if( side2 == PLANESIDE_FRONT )
			{
				continue;
			}

			// if the second portal is not completely at the front of the first portal
			if( side1 != PLANESIDE_FRONT )
			{
				// more accurate check
				for( k = 0; k < p2->w->GetNumPoints(); k++ )
				{
					// if more than an epsilon at the front side
					if( p1->plane.Side( ( *p2->w )[k].ToVec3(), ON_EPSILON ) == PLANESIDE_FRONT )
					{
						break;
					}
				}
				if( k >= p2->w->GetNumPoints() )
				{
					continue;	// second portal is at the back of the first portal
				}
			}

			// if the first portal is not completely at the back side of the second portal
			if( side2 != PLANESIDE_BACK )
			{
				// more accurate check
				for( k = 0; k < p1->w->GetNumPoints(); k++ )
				{
					// if more than an epsilon at the back side
					if( p2->plane.Side( ( *p1->w )[k].ToVec3(), ON_EPSILON ) == PLANESIDE_BACK )
					{
						break;
					}
				}
				if( k >= p1->w->GetNumPoints() )
				{
					continue;	// first portal is at the front of the second portal
				}
			}

			// the portal might be visible at the front
			PvsSetBit( raw, area->firstPortal + p );
		}
	}

	// flood the front portal pvs
	uint64* out = p1->mightSee;
	int count = 0;
	job->areaStack.SetNum( 0 );
	job->areaStack.Append( p1->areaNum );
	job->areaSeen[ p1->areaNum ] = portalNum;
	while( job->areaStack.Num() > 0 )
	{
		const pvsArea_t* area = &b->areas[ job->areaStack[ job->areaStack.Num() - 1 ] ];
		job->areaStack.SetNum( job->areaStack.Num() - 1 );
		const int first = area->firstPortal, end = first + area->numPortals;
		if( first >= end )
		{
			continue;
		}
		for( int w = first >> 6; w <= ( ( end - 1 ) >> 6 ); w++ )
		{
			uint64 m = raw[w] & PvsRangeMask( w, first, end );
			out[w] |= m;
			count += PvsCountBits( m );
			while( m )
			{
				const int n = b->portals[ w * 64 + PvsLowBit( m ) ].areaNum;
				m &= m - 1;
				if( job->areaSeen[n] != portalNum )
				{
					job->areaSeen[n] = portalNum;
					job->areaStack.Append( n );
				}
			}
		}
	}
	p1->mightSeeCount = count;
}

/*
===============
PVS_AddPassageBoundaries

Stock's idPVS::AddPassageBoundaries. A job cannot print: past maxBounds the caller's flag is set.
===============
*/
static void PVS_AddPassageBoundaries( const idWinding& source, const idWinding& pass, bool flipClip, idPlane* bounds, int& numBounds, int maxBounds, bool& maxBoundsHit )
{
	int			i, j, k, l;
	idVec3		v1, v2, normal;
	float		d, dist;
	bool		flipTest, front;
	idPlane		plane;


	// check all combinations
	for( i = 0; i < source.GetNumPoints(); i++ )
	{

		l = ( i + 1 ) % source.GetNumPoints();
		v1 = source[l].ToVec3() - source[i].ToVec3();

		// find a vertex of pass that makes a plane that puts all of the
		// vertices of pass on the front side and all of the vertices of
		// source on the back side
		for( j = 0; j < pass.GetNumPoints(); j++ )
		{

			v2 = pass[j].ToVec3() - source[i].ToVec3();

			normal = v1.Cross( v2 );
			if( normal.Normalize() < 0.01f )
			{
				continue;
			}
			dist = normal * pass[j].ToVec3();

			//
			// find out which side of the generated seperating plane has the
			// source portal
			//
			flipTest = false;
			for( k = 0; k < source.GetNumPoints(); k++ )
			{
				if( k == i || k == l )
				{
					continue;
				}
				d = source[k].ToVec3() * normal - dist;
				if( d < -ON_EPSILON )
				{
					// source is on the negative side, so we want all
					// pass and target on the positive side
					flipTest = false;
					break;
				}
				else if( d > ON_EPSILON )
				{
					// source is on the positive side, so we want all
					// pass and target on the negative side
					flipTest = true;
					break;
				}
			}
			if( k == source.GetNumPoints() )
			{
				continue;		// planar with source portal
			}

			// flip the normal if the source portal is backwards
			if( flipTest )
			{
				normal = -normal;
				dist = -dist;
			}

			// if all of the pass portal points are now on the positive side,
			// this is the seperating plane
			front = false;
			for( k = 0; k < pass.GetNumPoints(); k++ )
			{
				if( k == j )
				{
					continue;
				}
				d = pass[k].ToVec3() * normal - dist;
				if( d < -ON_EPSILON )
				{
					break;
				}
				else if( d > ON_EPSILON )
				{
					front = true;
				}
			}
			if( k < pass.GetNumPoints() )
			{
				continue;	// points on negative side, not a seperating plane
			}
			if( !front )
			{
				continue;	// planar with seperating plane
			}

			// flip the normal if we want the back side
			if( flipClip )
			{
				plane.SetNormal( -normal );
				plane.SetDist( -dist );
			}
			else
			{
				plane.SetNormal( normal );
				plane.SetDist( dist );
			}

			// check if the plane is already a passage boundary
			for( k = 0; k < numBounds; k++ )
			{
				if( plane.Compare( bounds[k], 0.001f, 0.01f ) )
				{
					break;
				}
			}
			if( k < numBounds )
			{
				break;
			}

			if( numBounds >= maxBounds )
			{
				maxBoundsHit = true;
				break;
			}
			bounds[numBounds] = plane;
			numBounds++;
			break;
		}
	}
}

/*
================
PVS_ClassBox

A box that holds the boxes of a set of portals, against the passage planes, with a margin of 1 unit + 1e-4 of the sizes
(far above the float rounding of the box tests). -1: behind one plane by the margin, so every portal's own test gives
PLANESIDE_BACK and none is a candidate. 1: in front of all planes by the margin, so every portal's own tests give
PLANESIDE_FRONT and all pass unclipped. 0: the portals are tested one by one.
================
*/
static int PVS_ClassBox( const pvsTreeNode_t& node, const idPlane* bounds, int numBounds, int& lastBack )
{
	bool allFront = true;
	// the plane that put the last box behind is tried first: neighbours mostly fail the same one
	for( int n = 0; n < numBounds; n++ )
	{
		const int l = ( n == 0 ) ? lastBack : ( ( n <= lastBack ) ? n - 1 : n );
		const idPlane& plane = bounds[l];
		const float d1 = plane.Distance( node.center );
		const float d2 = idMath::Fabs( node.extents[0] * plane[0] ) + idMath::Fabs( node.extents[1] * plane[1] ) + idMath::Fabs( node.extents[2] * plane[2] );
		const float margin = 1.0f + 1e-4f * ( node.size + idMath::Fabs( plane[3] ) );
		if( d1 + d2 < -ON_EPSILON - margin )
		{
			lastBack = l;
			return -1;
		}
		if( !( d1 - d2 > ON_EPSILON + margin ) )
		{
			allFront = false;
		}
	}
	return allFront ? 1 : 0;
}

/*
================
PVS_PassageArea

The candidates of one area for a passage. allPass: every portal passes the planes; else stock's test and clip a portal.
================
*/
static void PVS_PassageArea( pvsJob_t* job, const pvsPortal_t* source, const pvsPortal_t* target, int numBounds, const pvsArea_t* area, bool allPass )
{
	const pvsBuild_t* b = job->build;
	uint64* canSee = job->rowA;
	const idPlane* passageBounds = job->bounds;
	int* sides = job->sides;
	const int first = area->firstPortal, end = first + area->numPortals;
	int front, l;
	idFixedWinding winding;

	if( first >= end )
	{
		return;
	}
	for( int w = first >> 6; w <= ( ( end - 1 ) >> 6 ); w++ )
	{
		uint64 mightSee = source->mightSee[w] & target->mightSee[w] & PvsRangeMask( w, first, end );
		uint64 bits = 0;
		while( mightSee )
		{
			const uint64 bit = mightSee & ( 0 - mightSee );
			mightSee ^= bit;
			const pvsPortal_t* p = &b->portals[ w * 64 + PvsLowBit( bit ) ];
			if( p->areaNum == source->areaNum )
			{
				continue;
			}
			if( allPass )
			{
				bits |= bit;
				continue;
			}
			for( front = 0, l = 0; l < numBounds; l++ )
			{
				job->passageWork++;
				sides[l] = p->bounds.PlaneSide( passageBounds[l] );
				// if completely at the back of the passage bounding plane
				if( sides[l] == PLANESIDE_BACK )
				{
					break;
				}
				// if completely at the front
				if( sides[l] == PLANESIDE_FRONT )
				{
					front++;
				}
			}
			// if completely outside the passage
			if( l < numBounds )
			{
				continue;
			}

			// if not at the front of all bounding planes and thus not completely inside the passage
			if( front != numBounds )
			{
				winding = *p->w;
				for( l = 0; l < numBounds; l++ )
				{
					// only clip if the winding possibly crosses this plane
					if( sides[l] != PLANESIDE_CROSS )
					{
						continue;
					}
					// clip away the part at the back of the bounding plane
					winding.ClipInPlace( passageBounds[l] );
					// if completely clipped away
					if( !winding.GetNumPoints() )
					{
						break;
					}
				}
				// if completely outside the passage
				if( l < numBounds )
				{
					continue;
				}
			}
			bits |= bit;
		}
		canSee[w] |= bits;
	}
}

/*
================
PVS_PortalPassages

The passages of one source portal: for every portal of the area it leads to that it might see, the portals visible
through both.
================
*/
static void PVS_PortalPassages( pvsJob_t* job, int portalNum )
{
	pvsBuild_t* b = job->build;
	pvsPortal_t* source = &b->portals[portalNum];
	const pvsArea_t* area = &b->areas[ source->areaNum ];
	const int64 bytesBefore = job->passageBytes, workBefore = job->passageWork;
	int stack[128];

	if( b->stopPassages.load( std::memory_order_relaxed ) )
	{
		return;		// a limit is passed for certain: no passage of this build is used
	}

	source->passages = ( const uint64** )PVS_ArenaAlloc( job, area->numPortals );
	job->passageBytes += ( int64 )area->numPortals * sizeof( uint64 );

	for( int j = 0; j < area->numPortals; j++ )
	{
		const int n = area->firstPortal + j;
		const pvsPortal_t* target = &b->portals[n];

		// if the source portal cannot see this portal
		if( !PvsTestBit( source->mightSee, n ) )
		{
			// not all portals in the area have to be visible because areas are not necesarily convex
			// also no passage has to be created for the portal which is the opposite of the source
			source->passages[j] = NULL;
			continue;
		}

		memset( job->rowA, 0, b->W * sizeof( uint64 ) );

		// boundary plane normals point inwards
		int numBounds = 0;
		PVS_AddPassageBoundaries( *( source->w ), *( target->w ), false, job->bounds, numBounds, MAX_PASSAGE_BOUNDS, job->maxBounds );
		PVS_AddPassageBoundaries( *( target->w ), *( source->w ), true, job->bounds, numBounds, MAX_PASSAGE_BOUNDS, job->maxBounds );

		// get all portals visible through this passage
		if( numBounds == 0 || b->numTreeNodes == 0 )
		{
			for( int a = 0; a < b->numAreas; a++ )
			{
				PVS_PassageArea( job, source, target, numBounds, &b->areas[a], false );
			}
		}
		else
		{
			int sp = 0, lastBack = 0;
			stack[sp++] = 0;
			while( sp )
			{
				const pvsTreeNode_t& node = b->tree[ stack[--sp] ];
				job->passageWork++;
				const int cls = PVS_ClassBox( node, job->bounds, numBounds, lastBack );
				if( cls < 0 )
				{
					continue;
				}
				if( cls == 1 )
				{
					for( int l = node.lo; l < node.hi; l++ )
					{
						PVS_PassageArea( job, source, target, numBounds, &b->areas[ b->leafOrder[l] ], true );
					}
					continue;
				}
				if( node.left < 0 )
				{
					PVS_PassageArea( job, source, target, numBounds, &b->areas[ b->leafOrder[node.lo] ], false );
					continue;
				}
				stack[sp++] = node.right;
				stack[sp++] = node.left;
			}
		}

		// can always see the target portal
		PvsSetBit( job->rowA, n );

		source->passages[j] = PVS_Pack( job, job->rowA, job->passageBytes );
	}

	// Whole KB and whole 1024 units of the portals finished so far never exceed the build's totals, so once they pass a
	// limit the totals do too, whatever the order of the jobs: the other jobs may stop early.
	if( b->passageByteLimit > 0 && ( int64 )b->passageKB.Add( ( int )( ( job->passageBytes - bytesBefore ) >> 10 ) ) > ( b->passageByteLimit >> 10 ) )
	{
		b->stopPassages.store( true, std::memory_order_relaxed );
	}
	if( b->workLimit > 0 && ( int64 )b->passageWorkK.Add( ( int )( ( job->passageWork - workBefore ) >> 10 ) ) > ( b->workLimit >> 10 ) )
	{
		b->stopPassages.store( true, std::memory_order_relaxed );
	}
}

static uint64* PVS_FloodLevel( pvsJob_t* job, int depth )
{
	while( job->levels.Num() <= depth )
	{
		job->levels.Append( ( uint64* )Mem_Alloc( ( size_t )( 1 + job->build->S + job->build->W ) * sizeof( uint64 ), TAG_PVS ) );
	}
	return job->levels[depth];
}

/*
================
PVS_FloodRoot

The passage flood of one root, on the job's own stack of frames (stock called itself once a portal passed). A level holds
the portals that might still be seen through the chain of passages so far: top (bit k set: sum[k] is nonzero), sum[S]
(valid where top has the bit), words[W] (valid where sum has the bit). The filter of a portal is its exact vis when its
root's wave is over; that gives the same bits as no filter.
================
*/
static void PVS_FloodRoot( pvsJob_t* job, int portalNum )
{
	const pvsBuild_t* b = job->build;
	pvsPortal_t* source = &b->portals[portalNum];
	const int S = b->S, W = b->W, head = b->head;
	uint64* vis = job->rowA;
	int64 work = 0;
	bool capped = false;

	uint64* level = PVS_FloodLevel( job, 0 );
	memset( level, 0, ( 1 + S ) * sizeof( uint64 ) );
	for( int w = 0; w < W; w++ )
	{
		const uint64 v = source->mightSee[w];
		level[ 1 + S + w ] = v;
		if( v )
		{
			level[ 1 + ( w >> 6 ) ] |= ( uint64 )1 << ( w & 63 );
			level[0] |= ( uint64 )1 << ( w >> 6 );
		}
	}
	memset( vis, 0, W * sizeof( uint64 ) );

	pvsFrame_t frame;
	frame.portal = source;
	frame.next = 0;
	job->frames.SetNum( 0 );
	job->frames.Append( frame );

	while( job->frames.Num() > 0 )
	{
		const int depth = job->frames.Num();
		const pvsPortal_t* portal = job->frames[depth - 1].portal;
		const pvsArea_t* area = &b->areas[ portal->areaNum ];
		PVS_FloodLevel( job, depth );
		const uint64 prevTop = job->levels[depth - 1][0];
		const uint64* prevSum = job->levels[depth - 1] + 1;
		const uint64* prev = prevSum + S;
		uint64* nextSum = job->levels[depth] + 1;
		uint64* next = nextSum + S;
		const pvsPortal_t* into = NULL;
		int i = job->frames[depth - 1].next;

		for( ; i < area->numPortals && into == NULL; i++ )
		{
			const uint64* passage = portal->passages[i];
			// if this passage does not exist
			if( passage == NULL )
			{
				continue;
			}
			const int n = area->firstPortal + i;
			const int nw = n >> 6;
			const uint64 nbit = ( uint64 )1 << ( n & 63 );
			// if this portal cannot be visible through our current portal/passage stack
			if( !( ( prevTop >> ( nw >> 6 ) ) & 1 ) || !( ( prevSum[ nw >> 6 ] >> ( nw & 63 ) ) & 1 ) || !( prev[nw] & nbit ) )
			{
				continue;
			}
			// mark the portal as visible
			vis[nw] |= nbit;

			const pvsPortal_t* p = &b->portals[n];
			const uint64* filter = p->vis;
			const unsigned int* rank = ( const unsigned int* )( passage + S );
			const uint64* words = passage + head;
			const unsigned int* filterRank = filter ? ( const unsigned int* )( filter + S ) : NULL;
			const uint64* filterWords = filter ? filter + head : NULL;
			uint64 more = 0, nextTop = 0;

			for( uint64 t = prevTop; t; t &= t - 1 )
			{
				const int k = PvsLowBit( t );
				const uint64 full = passage[k];
				const uint64 filterFull = filter ? filter[k] : ~( uint64 )0;
				uint64 s = prevSum[k] & full & filterFull;
				uint64 sum = 0;
				work++;
				while( s )
				{
					const uint64 bit = s & ( 0 - s );
					s ^= bit;
					const int w = k * 64 + PvsLowBit( bit );
					uint64 m = prev[w] & words[ rank[k] + PvsCountBits( full & ( bit - 1 ) ) ];
					if( filter )
					{
						m &= filterWords[ filterRank[k] + PvsCountBits( filterFull & ( bit - 1 ) ) ];
					}
					work++;
					next[w] = m;
					sum |= bit & ( ( uint64 )0 - ( uint64 )( m != 0 ) );
					// check if anything might be visible through this passage that wasn't yet visible
					more |= m & ~vis[w];
				}
				nextSum[k] = sum;
				nextTop |= ( uint64 )( sum != 0 ) << k;
			}
			nextSum[-1] = nextTop;

			// if nothing more can be seen
			if( more )
			{
				into = p;
			}
		}

		if( b->rootWorkLimit > 0 && work > b->rootWorkLimit )
		{
			capped = true;
			break;
		}
		if( into != NULL )
		{
			job->frames[depth - 1].next = i;
			frame.portal = into;
			frame.next = 0;
			job->frames.Append( frame );
		}
		else
		{
			job->frames.SetNum( depth - 1 );
		}
	}

	job->floodWork += work;
	int64 bytes = 0;
	if( capped )
	{
		// this root alone went past its share of g_pvsMaxWorkM: it keeps its front PVS
		job->rootsCapped++;
		source->visPending = PVS_Pack( job, source->mightSee, bytes );
	}
	else
	{
		source->visPending = PVS_Pack( job, vis, bytes );
	}
}

/*
================
PVS_AreaRow

An area sees itself, the areas its portals lead to and the areas the portals in its portals' vis lead to.
================
*/
static void PVS_AreaRow( pvsJob_t* job, int areaNum )
{
	const pvsBuild_t* b = job->build;
	pvsArea_t* area = &b->areas[areaNum];
	byte* pvs = b->areaPVS + ( size_t )areaNum * b->areaVisBytes;
	int j, k;

	memset( pvs, 0, b->areaVisBytes );
	// the area is visible to itself
	pvs[ areaNum >> 3 ] |= 1 << ( areaNum & 7 );
	for( j = 0; j < area->numPortals; j++ )
	{
		const pvsPortal_t* p = &b->portals[ area->firstPortal + j ];
		// the portals of this area are always visible
		pvs[ p->areaNum >> 3 ] |= 1 << ( p->areaNum & 7 );
		// set all areas to visible that can be seen from the portals of this area
		const uint64* words = p->vis + b->head;
		for( k = 0; k < b->S; k++ )
		{
			for( uint64 s = p->vis[k]; s; s &= s - 1 )
			{
				const int w = k * 64 + PvsLowBit( s );
				for( uint64 bits = *words++; bits; bits &= bits - 1 )
				{
					const int n = b->portals[ w * 64 + PvsLowBit( bits ) ].areaNum;
					pvs[ n >> 3 ] |= 1 << ( n & 7 );
				}
			}
		}
	}
	// count the number of visible areas
	area->visibleAreas = 0;
	for( j = 0; j < b->areaVisBytes; j++ )
	{
		area->visibleAreas += PvsBitsInByte( pvs[j] );
	}
}

/*
================
PVS_BuildJob

One worker of the current phase: takes indices from the shared counter until the phase's range is used up.
================
*/
static void PVS_BuildJob( pvsJob_t* job )
{
	pvsBuild_t* b = job->build;
	for( ;; )
	{
		const int start = b->nextIndex.Add( b->chunk ) - b->chunk;
		if( start >= b->rangeNum )
		{
			break;
		}
		const int end = Min( b->rangeNum, start + b->chunk );
		for( int i = start; i < end; i++ )
		{
			switch( b->phase )
			{
				case PVS_PHASE_FRONT:
					PVS_FrontPortal( job, b->rangeStart + i );
					break;
				case PVS_PHASE_PASSAGES:
					PVS_PortalPassages( job, b->rangeStart + i );
					break;
				case PVS_PHASE_FLOOD:
					PVS_FloodRoot( job, b->order[ b->rangeStart + i ] );
					break;
				case PVS_PHASE_AREAS:
					PVS_AreaRow( job, b->rangeStart + i );
					break;
			}
		}
	}
}
REGISTER_PARALLEL_JOB( PVS_BuildJob, "PVS_BuildJob" );

static void PVS_RunPhase( pvsBuild_t* b, pvsPhase_t phase, int rangeStart, int rangeNum, int chunk )
{
	b->phase = phase;
	b->rangeStart = rangeStart;
	b->rangeNum = rangeNum;
	b->chunk = chunk;
	b->nextIndex.SetValue( 0 );
	if( b->jobList == NULL || rangeNum <= chunk )
	{
		PVS_BuildJob( &b->jobs[0] );
		return;
	}
	for( int i = 1; i < b->numJobs; i++ )
	{
		b->jobList->AddJob( ( jobRun_t )PVS_BuildJob, &b->jobs[i] );
	}
	b->jobList->Submit();
	PVS_BuildJob( &b->jobs[0] );	// the calling thread takes a share while the workers run (Windows throttles a background game's workers)
	b->jobList->Wait();
}

static const pvsBuild_t* pvsSortBuild;
static int pvsSortAxis;

static int PVS_CompareRoots( const void* a, const void* b )
{
	const int i = *( const int* )a, j = *( const int* )b;
	const int ci = pvsSortBuild->portals[i].mightSeeCount, cj = pvsSortBuild->portals[j].mightSeeCount;
	return ( ci != cj ) ? ( ( ci < cj ) ? -1 : 1 ) : ( i - j );
}

static int PVS_CompareAreas( const void* a, const void* b )
{
	const int i = *( const int* )a, j = *( const int* )b;
	const idBounds& bi = pvsSortBuild->areas[i].bounds;
	const idBounds& bj = pvsSortBuild->areas[j].bounds;
	const float ci = bi[0][pvsSortAxis] + bi[1][pvsSortAxis], cj = bj[0][pvsSortAxis] + bj[1][pvsSortAxis];
	return ( ci != cj ) ? ( ( ci < cj ) ? -1 : 1 ) : ( i - j );
}

/*
================
PVS_BuildTree

Median splits of the areas that have portals, along the longest axis of their box. Any tree gives the same passages.
================
*/
static int PVS_BuildTree( pvsBuild_t* b, int lo, int hi )
{
	const int nodeNum = b->numTreeNodes++;
	idBounds box;
	box.Clear();
	for( int l = lo; l < hi; l++ )
	{
		box += b->areas[ b->leafOrder[l] ].bounds;
	}
	pvsTreeNode_t node;
	node.lo = lo;
	node.hi = hi;
	node.left = node.right = -1;
	node.center = ( box[0] + box[1] ) * 0.5f;
	node.extents = box[1] - node.center;
	node.size = idMath::Fabs( box[0][0] ) + idMath::Fabs( box[0][1] ) + idMath::Fabs( box[0][2] ) + idMath::Fabs( box[1][0] ) + idMath::Fabs( box[1][1] ) + idMath::Fabs( box[1][2] );
	if( hi - lo > 1 )
	{
		pvsSortAxis = ( node.extents[0] >= node.extents[1] ) ? ( ( node.extents[0] >= node.extents[2] ) ? 0 : 2 ) : ( ( node.extents[1] >= node.extents[2] ) ? 1 : 2 );
		qsort( b->leafOrder + lo, hi - lo, sizeof( int ), PVS_CompareAreas );
		const int mid = ( lo + hi ) / 2;
		node.left = PVS_BuildTree( b, lo, mid );
		node.right = PVS_BuildTree( b, mid, hi );
	}
	b->tree[nodeNum] = node;
	return nodeNum;
}

/*
================
PVS_Build

Fills areaPVS (numAreas rows of areaVisBytes). Returns the limit that was passed, PVS_LIMIT_NONE for the exact PVS; sets
pvsWork and pvsPassageBytes.
================
*/
static pvsLimit_t PVS_Build( int numAreas, int numPortals, int areaVisBytes, byte* areaPVS, int64& totalVisibleAreas )
{
	pvsLimit_t limit = PVS_LIMIT_NONE;
	int i, j;

	totalVisibleAreas = 0;
	if( !numPortals )
	{
		return limit;	// stock leaves every area seeing every area
	}

	pvsBuild_t* b = new( TAG_PVS ) pvsBuild_t;
	b->numAreas = numAreas;
	b->numPortals = numPortals;
	b->areaVisBytes = areaVisBytes;
	b->areaPVS = areaPVS;
	b->W = ( numPortals + 63 ) >> 6;
	b->S = ( b->W + 63 ) >> 6;		// at most 64 (one top word a level): g_pvsMaxPortals ends at 262144
	b->head = b->S + ( ( b->S + 1 ) >> 1 );
	b->workLimit = ( int64 )g_pvsMaxWorkM.GetInteger() * 1000000;
	b->rootWorkLimit = ( b->workLimit > 0 ) ? Max( ( int64 )1, b->workLimit / 256 ) : 0;
	b->passageByteLimit = ( int64 )g_pvsMaxPassageMB.GetInteger() << 20;
	b->stopPassages.store( false, std::memory_order_relaxed );
#if defined( _MSC_VER ) && defined( _M_X64 )
	int cpuInfo[4];
	__cpuid( cpuInfo, 1 );
	pvsPopcnt = ( cpuInfo[2] & ( 1 << 23 ) ) != 0;
#endif

	b->portals = ( pvsPortal_t* )Mem_ClearedAlloc( ( size_t )numPortals * sizeof( pvsPortal_t ), TAG_PVS );
	b->areas = ( pvsArea_t* )Mem_ClearedAlloc( ( size_t )numAreas * sizeof( pvsArea_t ), TAG_PVS );
	b->rows = ( uint64* )Mem_ClearedAlloc( ( size_t )numPortals * b->W * sizeof( uint64 ), TAG_PVS );
	b->order = ( int* )Mem_Alloc( ( size_t )numPortals * sizeof( int ), TAG_PVS );
	b->leafOrder = ( int* )Mem_Alloc( ( size_t )numAreas * sizeof( int ), TAG_PVS );
	b->tree = ( pvsTreeNode_t* )Mem_Alloc( ( size_t )numAreas * 2 * sizeof( pvsTreeNode_t ), TAG_PVS );
	b->numTreeNodes = 0;
	b->numLeaves = 0;

	// the portals, area by area in the render world's order (the order the .bpvs key is made in)
	int cp = 0;
	for( i = 0; i < numAreas; i++ )
	{
		pvsArea_t* area = &b->areas[i];
		area->bounds.Clear();
		area->firstPortal = cp;
		area->numPortals = gameRenderWorld->NumPortalsInArea( i );
		for( j = 0; j < area->numPortals; j++ )
		{
			exitPortal_t portal = gameRenderWorld->GetPortal( i, j );
			pvsPortal_t* p = &b->portals[cp];
			// the winding goes counter clockwise seen from this area
			p->w = portal.w->Copy();
			p->areaNum = portal.areas[1];	// area[1] is always the area the portal leads to
			p->mightSee = b->rows + ( size_t )cp * b->W;
			p->w->GetBounds( p->bounds );
			p->w->GetPlane( p->plane );
			// plane normal points to outside the area
			p->plane = -p->plane;
			area->bounds += p->bounds;
			b->order[cp] = cp;
			cp++;
		}
		if( area->numPortals > 0 )
		{
			b->leafOrder[ b->numLeaves++ ] = i;
		}
	}
	pvsSortBuild = b;
	if( b->numLeaves > 0 )
	{
		PVS_BuildTree( b, 0, b->numLeaves );
	}

	// one job a worker of the job system; a small map builds on this thread
	b->numJobs = ( g_pvsWorkers.GetInteger() >= 0 ) ? g_pvsWorkers.GetInteger() : parallelJobManager->GetNumProcessingUnits();
	b->numJobs = idMath::ClampInt( 1, PVS_MAX_JOBS, b->numJobs );
	if( numPortals < PVS_INLINE_PORTALS )
	{
		b->numJobs = 1;
	}
	b->jobList = ( b->numJobs > 1 ) ? parallelJobManager->AllocJobList( JOBLIST_UTILITY, JOBLIST_PRIORITY_MEDIUM, PVS_MAX_JOBS, 0, NULL ) : NULL;
	b->jobs = new( TAG_PVS ) pvsJob_t[ b->numJobs ];
	for( i = 0; i < b->numJobs; i++ )
	{
		pvsJob_t* job = &b->jobs[i];
		job->build = b;
		job->chunkUsed = 0;
		job->rowA = ( uint64* )Mem_Alloc( ( size_t )b->W * sizeof( uint64 ), TAG_PVS );
		job->areaSeen = ( int* )Mem_Alloc( ( size_t )numAreas * sizeof( int ), TAG_PVS );
		memset( job->areaSeen, -1, ( size_t )numAreas * sizeof( int ) );
		job->areaStack.SetGranularity( 1024 );
		job->frames.SetGranularity( 1024 );
		job->passageBytes = job->passageWork = job->floodWork = 0;
		job->rootsCapped = 0;
		job->maxBounds = false;
	}

	PVS_RunPhase( b, PVS_PHASE_FRONT, 0, numPortals, 8 );

	PVS_RunPhase( b, PVS_PHASE_PASSAGES, 0, numPortals, 4 );

	bool maxBounds = false;
	for( i = 0; i < b->numJobs; i++ )
	{
		pvsPassageBytes += b->jobs[i].passageBytes;
		pvsWork += b->jobs[i].passageWork;
		maxBounds |= b->jobs[i].maxBounds;
	}
	if( maxBounds )
	{
		gameLocal.Warning( "max passage boundaries." );
	}
	// An early stop happens only when the counts so far are already past a limit, so these tests give the same answer
	// with and without it. (When both limits are passed the one named can differ from run to run; the PVS does not.)
	if( b->passageByteLimit > 0 && pvsPassageBytes > b->passageByteLimit )
	{
		limit = PVS_LIMIT_PASSAGES;
	}
	else if( b->workLimit > 0 && pvsWork > b->workLimit )
	{
		limit = PVS_LIMIT_WORK;
	}

	int done = 0;
	if( limit == PVS_LIMIT_NONE )
	{
		qsort( b->order, numPortals, sizeof( int ), PVS_CompareRoots );

		// waves of 1, 1, 2, 4 ... roots: the first roots are filters before many roots run without one
		while( done < numPortals )
		{
			if( b->workLimit > 0 && pvsWork > b->workLimit )
			{
				limit = PVS_LIMIT_WORK;
				break;
			}
			const int n = Min( Min( PVS_WAVE, Max( 1, done ) ), numPortals - done );
			PVS_RunPhase( b, PVS_PHASE_FLOOD, done, n, 1 );
			for( i = 0; i < n; i++ )
			{
				pvsPortal_t* p = &b->portals[ b->order[done + i] ];
				p->vis = p->visPending;
			}
			for( i = 0; i < b->numJobs; i++ )
			{
				pvsWork += b->jobs[i].floodWork;
				b->jobs[i].floodWork = 0;
				if( b->jobs[i].rootsCapped )
				{
					limit = PVS_LIMIT_WORK;		// a root kept its front PVS; the roots after it are still exact
					b->jobs[i].rootsCapped = 0;
				}
			}
			done += n;
		}
	}
	// after a limit a root not flooded keeps its front PVS
	int64 bytes = 0;
	for( i = 0; i < numPortals; i++ )
	{
		pvsPortal_t* p = &b->portals[ b->order[i] ];
		if( p->vis == NULL )
		{
			p->vis = PVS_Pack( &b->jobs[0], p->mightSee, bytes );
		}
	}

	PVS_RunPhase( b, PVS_PHASE_AREAS, 0, numAreas, 8 );

	// stock's count leaves out an area without portals
	for( i = 0; i < numAreas; i++ )
	{
		if( b->areas[i].numPortals > 0 )
		{
			totalVisibleAreas += b->areas[i].visibleAreas;
		}
	}

	pvsJobs = b->numJobs;	// idPVS::Init prints the totals after its timer

	if( b->jobList != NULL )
	{
		parallelJobManager->FreeJobList( b->jobList );
	}
	for( i = 0; i < b->numJobs; i++ )
	{
		pvsJob_t* job = &b->jobs[i];
		for( j = 0; j < job->chunks.Num(); j++ )
		{
			Mem_Free( job->chunks[j] );
		}
		for( j = 0; j < job->levels.Num(); j++ )
		{
			Mem_Free( job->levels[j] );
		}
		Mem_Free( job->rowA );
		Mem_Free( job->areaSeen );
	}
	delete[] b->jobs;
	for( i = 0; i < numPortals; i++ )
	{
		delete b->portals[i].w;
	}
	Mem_Free( b->portals );
	Mem_Free( b->areas );
	Mem_Free( b->rows );
	Mem_Free( b->order );
	Mem_Free( b->leafOrder );
	Mem_Free( b->tree );
	delete b;
	pvsSortBuild = NULL;

	return limit;
}
//puncho end

/*
================
idPVS::Init
================
*/
void idPVS::Init()
{
	initMilliseconds = 0;
	int64 totalVisibleAreas;	//puncho - Phase 2C 2C-7 K3: int64

	Shutdown();

	//puncho start - Phase 2C 2C-7 K3: the limits of this build
	pvsLimitHit = PVS_LIMIT_NONE;
	pvsWork = 0;
	pvsPassageBytes = 0;
	pvsJobs = 0;
	//puncho end

	numAreas = gameRenderWorld->NumAreas();
	if( numAreas <= 0 )
	{
		return;
	}

	connectedAreas = new( TAG_PVS ) bool[numAreas];
	areaQueue = new( TAG_PVS ) int[numAreas];

	areaVisBytes = ( ( ( numAreas + 31 ) & ~31 ) >> 3 );
	// RB: 64 bit fixes, changed long to int
	areaVisLongs = areaVisBytes / sizeof( int );
	// RB end

	areaPVS = new( TAG_PVS ) byte[numAreas * areaVisBytes];
	memset( areaPVS, 0xFF, numAreas * areaVisBytes );

	numPortals = GetPortalCount();

	for( int i = 0; i < MAX_CURRENT_PVS; i++ )
	{
		currentPVS[i].handle.i = -1;
		currentPVS[i].handle.h = 0;
		currentPVS[i].pvs = new( TAG_PVS ) byte[areaVisBytes];
		memset( currentPVS[i].pvs, 0, areaVisBytes );
	}

	idTimer timer;
	timer.Start();

	// Only inputs read by CreatePVSData belong in this key. Portal blocking state is dynamic.
	unsigned int cacheKey;
	CRC32_InitChecksum( cacheKey );
	CRC32_UpdateChecksum( cacheKey, &PVS_CACHE_VERSION, sizeof( PVS_CACHE_VERSION ) );
	CRC32_UpdateChecksum( cacheKey, &numAreas, sizeof( numAreas ) );
	CRC32_UpdateChecksum( cacheKey, &numPortals, sizeof( numPortals ) );
	for( int a = 0; a < numAreas; a++ )
	{
		for( int p = 0; p < gameRenderWorld->NumPortalsInArea( a ); p++ )
		{
			const exitPortal_t portal = gameRenderWorld->GetPortal( a, p );
			CRC32_UpdateChecksum( cacheKey, portal.areas, sizeof( portal.areas ) );
			const int points = portal.w->GetNumPoints();
			CRC32_UpdateChecksum( cacheKey, &points, sizeof( points ) );
			for( int i = 0; i < points; i++ )
			{
				for( int axis = 0; axis < 3; axis++ )
				{
					const float coordinate = ( *portal.w )[i][axis];
					CRC32_UpdateChecksum( cacheKey, &coordinate, sizeof( coordinate ) );
				}
			}
		}
	}
	CRC32_FinishChecksum( cacheKey );
	idStr cachePath = "generated/";
	cachePath += gameLocal.GetMapName();
	cachePath.StripFileExtension();
	cachePath += ".bpvs";
	const int cacheBytes = numAreas * areaVisBytes;
	const int64 cacheBytes64 = ( int64 )numAreas * ( int64 )areaVisBytes;
	const char* cacheResult = g_pvsCache.GetBool() ? "miss" : "disabled";
	bool cacheHit = false;
	byte* verifiedPVS = NULL;
	if( g_pvsCache.GetBool() && cacheBytes >= 0 && cacheBytes64 == ( int64 )cacheBytes )
	{
		idFileLocal cache( fileSystem->OpenFileReadMemory( cachePath ) );
		if( cache != NULL )
		{
			unsigned int magic = 0, key = 0, checksum = 0;
			int version = 0, areas = 0, portals = 0, visBytes = 0;
			const bool valid =
				CacheFile_BytesLeft( cache ) >= 24 &&
				cache->ReadUnsignedInt( magic ) == 4 && cache->ReadInt( version ) == 4 &&
				cache->ReadUnsignedInt( key ) == 4 && cache->ReadInt( areas ) == 4 &&
				cache->ReadInt( portals ) == 4 && cache->ReadInt( visBytes ) == 4;
			cacheResult = "corrupt";
			if( valid && magic == PVS_CACHE_MAGIC )
			{
				cacheResult = "stale";
				if( version == PVS_CACHE_VERSION && key == cacheKey && areas == numAreas && portals == numPortals && visBytes == areaVisBytes )
				{
					cacheResult = "corrupt";
					if( cache->Length64() == ( int64 )28 + cacheBytes64 &&
						CacheFile_BytesLeft( cache ) == cacheBytes64 + 4 &&
						( cacheBytes == 0 || cache->Read( areaPVS, cacheBytes ) == cacheBytes ) &&
						cache->ReadUnsignedInt( checksum ) == 4 &&
						checksum == CRC32_BlockChecksum( areaPVS, cacheBytes ) )
					{
						cacheHit = true;
						cacheResult = "hit";
					}
				}
			}
		}
	}
	if( cacheHit && !g_pvsCacheVerify.GetBool() )
	{
		timer.Stop();
		initMilliseconds = ( int )timer.Milliseconds();
		gameLocal.Printf( "PVS cache hit %s: %.0f ms, %i bytes\n", cachePath.c_str(), timer.Milliseconds(), cacheBytes );
		return;
	}
	if( cacheHit )
	{
		verifiedPVS = new( TAG_PVS ) byte[cacheBytes];
		memcpy( verifiedPVS, areaPVS, cacheBytes );
	}
	//puncho - TC0: normal hits returned above; verification of a hit is not a cache-miss build.
	const bool loadPhaseTimes = !cacheHit && dmap_phaseTimes.GetBool();
	const int loadPhaseStart = loadPhaseTimes ? Sys_Milliseconds() : 0;

	// A truncated/corrupt file may have partially overwritten the output buffer.
	memset( areaPVS, 0xFF, cacheBytes );

	//puncho start - Phase 2C 2C-7 K3: past g_pvsMaxPortals no build: every area sees every area (the memset above)
	if( numPortals > ( g_pvsMaxPortals.GetInteger() > 0 ? g_pvsMaxPortals.GetInteger() : 262144 ) )
	{
		pvsLimitHit = PVS_LIMIT_PORTALS;
		totalVisibleAreas = ( int64 )numAreas * numAreas;
	}
	else
	{
		pvsLimitHit = PVS_Build( numAreas, numPortals, areaVisBytes, areaPVS, totalVisibleAreas );
	}
	const bool limited = ( pvsLimitHit != PVS_LIMIT_NONE );
	if( limited )
	{
		static const char* limitNames[] = { "none", "g_pvsMaxPortals", "g_pvsMaxPassageMB", "g_pvsMaxWorkM" };
		gameLocal.Warning( "PVS limit %s: %d portals, packed passages %lld bytes, work %lld units; every area sees at least what it would (a coarser PVS), no .bpvs is written; dmap's 'portal summary' line names the busiest areas",
						   limitNames[pvsLimitHit], numPortals, pvsPassageBytes, pvsWork );
		cacheResult = "limit";
	}
	//puncho end

	if( verifiedPVS != NULL )
	{
		if( limited )
		{
			//puncho start - Phase 2C 2C-7 K3: a limited build cannot verify the cache, but the cache can check the limited build:
			// every bit of the exact PVS has to be in it. Then keep the cached exact PVS.
			int missing = 0;
			for( int i = 0; i < cacheBytes; i++ )
			{
				missing += PvsBitsInByte( verifiedPVS[i] & ~areaPVS[i] );
			}
			gameLocal.Printf( "PVS limited build: checksum %08x, %d bits of the cached exact PVS missing\n", ( unsigned int )CRC32_BlockChecksum( areaPVS, cacheBytes ), missing );
			if( missing )
			{
				gameLocal.Warning( "PVS limited build is not a superset of the cached PVS: %s", cachePath.c_str() );
			}
			memcpy( areaPVS, verifiedPVS, cacheBytes );
			//puncho end
		}
		else if( memcmp( verifiedPVS, areaPVS, cacheBytes ) != 0 )
		{
			gameLocal.Warning( "PVS cache verification mismatch: %s", cachePath.c_str() );
			cacheHit = false;
			cacheResult = "mismatch";
		}
		delete[] verifiedPVS;
	}
	const bool suppressPvsWrite = fileSystem->InProductionMode() ||
		( cvarSystem->GetCVarInteger( "fs_resourceLoadPriority" ) == 1 && FS_LayerPackHoldsFile( cachePath, fileSystem->GetWriteLayer() ) );
	if( g_pvsCache.GetBool() && !cacheHit && !limited && !suppressPvsWrite && cacheBytes >= 0 && cacheBytes64 == ( int64 )cacheBytes )	//puncho - Phase 2C 2C-7 K3: !limited
	{
		idAtomicFileStage stage;
		if( stage.BeginRelative( cachePath, "fs_basepath", false ) )
		{
			idFile* cache = stage.GetFile();
			const unsigned int crc = CRC32_BlockChecksum( areaPVS, cacheBytes );
			const bool writeOk =
				cache->WriteUnsignedInt( PVS_CACHE_MAGIC ) == 4 &&
				cache->WriteInt( PVS_CACHE_VERSION ) == 4 &&
				cache->WriteUnsignedInt( cacheKey ) == 4 &&
				cache->WriteInt( numAreas ) == 4 &&
				cache->WriteInt( numPortals ) == 4 &&
				cache->WriteInt( areaVisBytes ) == 4 &&
				( cacheBytes == 0 || cache->Write( areaPVS, cacheBytes ) == cacheBytes ) &&
				cache->WriteUnsignedInt( crc ) == 4;
			if( writeOk && stage.Commit() )
			{
				gameLocal.Printf( "PVS cache written %s\n", cachePath.c_str() );
			}
			else
			{
				stage.Abort();
			}
		}
	}
	//puncho - TC0: includes PVS construction and the optional cache write/close.
	if( loadPhaseTimes )
	{
		common->Printf( "load phase bpvs %i\n", Sys_Milliseconds() - loadPhaseStart );
	}
	timer.Stop();
	initMilliseconds = ( int )timer.Milliseconds();
	gameLocal.Printf( "PVS cache %s %s: %.0f ms, %i bytes\n", cacheResult, cachePath.c_str(), timer.Milliseconds(), cacheBytes );

	gameLocal.Printf( "%5.0f msec to calculate PVS\n", timer.Milliseconds() );
	gameLocal.Printf( "%5d areas\n", numAreas );
	gameLocal.Printf( "%5d portals\n", numPortals );
	gameLocal.Printf( "%5lld areas visible on average\n", totalVisibleAreas / numAreas );	//puncho - Phase 2C 2C-7 K3: %lld
	if( numAreas * areaVisBytes < 1024 )
	{
		gameLocal.Printf( "%5d bytes PVS data\n", numAreas * areaVisBytes );
	}
	else
	{
		gameLocal.Printf( "%5d KB PVS data\n", ( numAreas * areaVisBytes ) >> 10 );
	}
	//puncho start - Phase 2C 2C-7 K3: the build's totals, printed outside the timer
	if( pvsJobs > 0 )
	{
		if( pvsPassageBytes < 1024 )
		{
			gameLocal.Printf( "%5lld bytes passage memory used to build PVS\n", pvsPassageBytes );
		}
		else
		{
			gameLocal.Printf( "%5lld KB passage memory used to build PVS\n", pvsPassageBytes >> 10 );
		}
		gameLocal.Printf( "%5lld thousand work units, %d jobs\n", pvsWork / 1000, pvsJobs );
	}
	//puncho end
}

/*
================
idPVS::Shutdown
================
*/
void idPVS::Shutdown()
{
	if( connectedAreas )
	{
		delete connectedAreas;
		connectedAreas = NULL;
	}
	if( areaQueue )
	{
		delete areaQueue;
		areaQueue = NULL;
	}
	if( areaPVS )
	{
		delete areaPVS;
		areaPVS = NULL;
	}
	for( int i = 0; i < MAX_CURRENT_PVS; i++ )
	{
		delete currentPVS[i].pvs;
		currentPVS[i].pvs = NULL;
	}
}

/*
================
idPVS::GetConnectedAreas

  assumes the 'areas' array is initialized to false
================
*/
void idPVS::GetConnectedAreas( int srcArea, bool* areas ) const
{
	int curArea, nextArea;
	int queueStart, queueEnd;
	int i, n;
	exitPortal_t portal;

	queueStart = -1;
	queueEnd = 0;
	areas[srcArea] = true;

	for( curArea = srcArea; queueStart < queueEnd; curArea = areaQueue[++queueStart] )
	{

		n = gameRenderWorld->NumPortalsInArea( curArea );

		for( i = 0; i < n; i++ )
		{
			portal = gameRenderWorld->GetPortal( curArea, i );

			if( portal.blockingBits & PS_BLOCK_VIEW )
			{
				continue;
			}

			// area[1] is always the area the portal leads to
			nextArea = portal.areas[1];

			// if already visited this area
			if( areas[nextArea] )
			{
				continue;
			}

			// add area to queue
			areaQueue[queueEnd++] = nextArea;
			areas[nextArea] = true;
		}
	}
}

/*
================
idPVS::GetPVSArea
================
*/
int idPVS::GetPVSArea( const idVec3& point ) const
{
	return gameRenderWorld->PointInArea( point );
}

/*
================
idPVS::GetPVSAreas
================
*/
int idPVS::GetPVSAreas( const idBounds& bounds, int* areas, int maxAreas ) const
{
	return gameRenderWorld->BoundsInAreas( bounds, areas, maxAreas );
}

/*
================
idPVS::SetupCurrentPVS
================
*/
pvsHandle_t idPVS::SetupCurrentPVS( const idVec3& source, const pvsType_t type ) const
{
	int sourceArea;

	sourceArea = gameRenderWorld->PointInArea( source );

	return SetupCurrentPVS( sourceArea, type );
}

/*
================
idPVS::SetupCurrentPVS
================
*/
pvsHandle_t idPVS::SetupCurrentPVS( const idBounds& source, const pvsType_t type ) const
{
	int numSourceAreas, sourceAreas[MAX_BOUNDS_AREAS];

	numSourceAreas = gameRenderWorld->BoundsInAreas( source, sourceAreas, MAX_BOUNDS_AREAS );

	return SetupCurrentPVS( sourceAreas, numSourceAreas, type );
}

/*
================
idPVS::SetupCurrentPVS
================
*/
pvsHandle_t idPVS::SetupCurrentPVS( const int sourceArea, const pvsType_t type ) const
{
	int i;
	pvsHandle_t handle;

	handle = AllocCurrentPVS( *reinterpret_cast<const unsigned int*>( &sourceArea ) );

	if( sourceArea < 0 || sourceArea >= numAreas )
	{
		memset( currentPVS[handle.i].pvs, 0, areaVisBytes );
		return handle;
	}

	if( type != PVS_CONNECTED_AREAS )
	{
		memcpy( currentPVS[handle.i].pvs, areaPVS + sourceArea * areaVisBytes, areaVisBytes );
	}
	else
	{
		memset( currentPVS[handle.i].pvs, -1, areaVisBytes );
	}

	if( type == PVS_ALL_PORTALS_OPEN )
	{
		return handle;
	}

	memset( connectedAreas, 0, numAreas * sizeof( *connectedAreas ) );

	GetConnectedAreas( sourceArea, connectedAreas );

	for( i = 0; i < numAreas; i++ )
	{
		if( !connectedAreas[i] )
		{
			currentPVS[handle.i].pvs[i >> 3] &= ~( 1 << ( i & 7 ) );
		}
	}

	return handle;
}

/*
================
idPVS::SetupCurrentPVS
================
*/
pvsHandle_t idPVS::SetupCurrentPVS( const int* sourceAreas, const int numSourceAreas, const pvsType_t type ) const
{
	int i, j;
	unsigned int h;
	// RB: 64 bit fixes, changed long to int
	int* vis, *pvs;
	// RB end
	pvsHandle_t handle;

	h = 0;
	for( i = 0; i < numSourceAreas; i++ )
	{
		h ^= *reinterpret_cast<const unsigned int*>( &sourceAreas[i] );
	}
	handle = AllocCurrentPVS( h );

	if( !numSourceAreas || sourceAreas[0] < 0 || sourceAreas[0] >= numAreas )
	{
		memset( currentPVS[handle.i].pvs, 0, areaVisBytes );
		return handle;
	}

	if( type != PVS_CONNECTED_AREAS )
	{
		// merge PVS of all areas the source is in
		memcpy( currentPVS[handle.i].pvs, areaPVS + sourceAreas[0] * areaVisBytes, areaVisBytes );
		for( i = 1; i < numSourceAreas; i++ )
		{

			assert( sourceAreas[i] >= 0 && sourceAreas[i] < numAreas );

			// RB: 64 bit fixes, changed long to int
			vis = reinterpret_cast<int*>( areaPVS + sourceAreas[i] * areaVisBytes );
			pvs = reinterpret_cast<int*>( currentPVS[handle.i].pvs );
			// RB end
			for( j = 0; j < areaVisLongs; j++ )
			{
				*pvs++ |= *vis++;
			}
		}
	}
	else
	{
		memset( currentPVS[handle.i].pvs, -1, areaVisBytes );
	}

	if( type == PVS_ALL_PORTALS_OPEN )
	{
		return handle;
	}

	memset( connectedAreas, 0, numAreas * sizeof( *connectedAreas ) );

	// get all areas connected to any of the source areas
	for( i = 0; i < numSourceAreas; i++ )
	{
		if( !connectedAreas[sourceAreas[i]] )
		{
			GetConnectedAreas( sourceAreas[i], connectedAreas );
		}
	}

	// remove unconnected areas from the PVS
	for( i = 0; i < numAreas; i++ )
	{
		if( !connectedAreas[i] )
		{
			currentPVS[handle.i].pvs[i >> 3] &= ~( 1 << ( i & 7 ) );
		}
	}

	return handle;
}

/*
================
idPVS::MergeCurrentPVS
================
*/
pvsHandle_t idPVS::MergeCurrentPVS( pvsHandle_t pvs1, pvsHandle_t pvs2 ) const
{
	int i;
	// RB: 64 bit fixes, changed long to int
	int* pvs1Ptr, *pvs2Ptr, *ptr;
	// RB end
	pvsHandle_t handle = { 0 };

	if( pvs1.i < 0 || pvs1.i >= MAX_CURRENT_PVS || pvs1.h != currentPVS[pvs1.i].handle.h ||
			pvs2.i < 0 || pvs2.i >= MAX_CURRENT_PVS || pvs2.h != currentPVS[pvs2.i].handle.h )
	{
		gameLocal.Error( "idPVS::MergeCurrentPVS: invalid handle" );
		return handle;
	}

	handle = AllocCurrentPVS( pvs1.h ^ pvs2.h );

	// RB: 64 bit fixes, changed long to int
	ptr = reinterpret_cast<int*>( currentPVS[handle.i].pvs );
	pvs1Ptr = reinterpret_cast<int*>( currentPVS[pvs1.i].pvs );
	pvs2Ptr = reinterpret_cast<int*>( currentPVS[pvs2.i].pvs );
	// RB end

	for( i = 0; i < areaVisLongs; i++ )
	{
		*ptr++ = *pvs1Ptr++ | *pvs2Ptr++;
	}

	return handle;
}

/*
================
idPVS::AllocCurrentPVS
================
*/
pvsHandle_t idPVS::AllocCurrentPVS( unsigned int h ) const
{
	int i;
	pvsHandle_t handle;

	for( i = 0; i < MAX_CURRENT_PVS; i++ )
	{
		if( currentPVS[i].handle.i == -1 )
		{
			currentPVS[i].handle.i = i;
			currentPVS[i].handle.h = h;
			return currentPVS[i].handle;
		}
	}

	gameLocal.Error( "idPVS::AllocCurrentPVS: no free PVS left" );

	handle.i = -1;
	handle.h = 0;
	return handle;
}

/*
================
idPVS::FreeCurrentPVS
================
*/
void idPVS::FreeCurrentPVS( pvsHandle_t handle ) const
{
	if( handle.i < 0 || handle.i >= MAX_CURRENT_PVS || handle.h != currentPVS[handle.i].handle.h )
	{
		gameLocal.Error( "idPVS::FreeCurrentPVS: invalid handle" );
		return;
	}
	currentPVS[handle.i].handle.i = -1;
}

/*
================
idPVS::InCurrentPVS
================
*/
bool idPVS::InCurrentPVS( const pvsHandle_t handle, const idVec3& target ) const
{
	int targetArea;

	if( handle.i < 0 || handle.i >= MAX_CURRENT_PVS ||
			handle.h != currentPVS[handle.i].handle.h )
	{
		gameLocal.Warning( "idPVS::InCurrentPVS: invalid handle" );
		return false;
	}

	targetArea = gameRenderWorld->PointInArea( target );

	if( targetArea == -1 )
	{
		return false;
	}

	return ( ( currentPVS[handle.i].pvs[targetArea >> 3] & ( 1 << ( targetArea & 7 ) ) ) != 0 );
}

/*
================
idPVS::InCurrentPVS
================
*/
bool idPVS::InCurrentPVS( const pvsHandle_t handle, const idBounds& target ) const
{
	int i, numTargetAreas, targetAreas[MAX_BOUNDS_AREAS];

	if( handle.i < 0 || handle.i >= MAX_CURRENT_PVS ||
			handle.h != currentPVS[handle.i].handle.h )
	{
		gameLocal.Warning( "idPVS::InCurrentPVS: invalid handle" );
		return false;
	}

	numTargetAreas = gameRenderWorld->BoundsInAreas( target, targetAreas, MAX_BOUNDS_AREAS );

	for( i = 0; i < numTargetAreas; i++ )
	{
		if( currentPVS[handle.i].pvs[targetAreas[i] >> 3] & ( 1 << ( targetAreas[i] & 7 ) ) )
		{
			return true;
		}
	}
	return false;
}

/*
================
idPVS::InCurrentPVS
================
*/
bool idPVS::InCurrentPVS( const pvsHandle_t handle, const int targetArea ) const
{

	if( handle.i < 0 || handle.i >= MAX_CURRENT_PVS ||
			handle.h != currentPVS[handle.i].handle.h )
	{
		gameLocal.Warning( "idPVS::InCurrentPVS: invalid handle" );
		return false;
	}

	if( targetArea < 0 || targetArea >= numAreas )
	{
		return false;
	}

	return ( ( currentPVS[handle.i].pvs[targetArea >> 3] & ( 1 << ( targetArea & 7 ) ) ) != 0 );
}

/*
================
idPVS::InCurrentPVS
================
*/
bool idPVS::InCurrentPVS( const pvsHandle_t handle, const int* targetAreas, int numTargetAreas ) const
{
	int i;

	if( handle.i < 0 || handle.i >= MAX_CURRENT_PVS ||
			handle.h != currentPVS[handle.i].handle.h )
	{
		gameLocal.Warning( "idPVS::InCurrentPVS: invalid handle" );
		return false;
	}

	for( i = 0; i < numTargetAreas; i++ )
	{
		if( targetAreas[i] < 0 || targetAreas[i] >= numAreas )
		{
			continue;
		}
		if( currentPVS[handle.i].pvs[targetAreas[i] >> 3] & ( 1 << ( targetAreas[i] & 7 ) ) )
		{
			return true;
		}
	}
	return false;
}

/*
================
idPVS::DrawPVS
================
*/
void idPVS::DrawPVS( const idVec3& source, const pvsType_t type ) const
{
	int i, j, k, numPoints, n, sourceArea;
	exitPortal_t portal;
	idPlane plane;
	idVec3 offset;
	const idVec4* color;
	pvsHandle_t handle;

	sourceArea = gameRenderWorld->PointInArea( source );

	if( sourceArea == -1 )
	{
		return;
	}

	handle = SetupCurrentPVS( source, type );

	for( j = 0; j < numAreas; j++ )
	{

		if( !( currentPVS[handle.i].pvs[j >> 3] & ( 1 << ( j & 7 ) ) ) )
		{
			continue;
		}

		if( j == sourceArea )
		{
			color = &colorRed;
		}
		else
		{
			color = &colorCyan;
		}

		n = gameRenderWorld->NumPortalsInArea( j );

		// draw all the portals of the area
		for( i = 0; i < n; i++ )
		{
			portal = gameRenderWorld->GetPortal( j, i );

			numPoints = portal.w->GetNumPoints();

			portal.w->GetPlane( plane );
			offset = plane.Normal() * 4.0f;
			for( k = 0; k < numPoints; k++ )
			{
				gameRenderWorld->DebugLine( *color, ( *portal.w )[k].ToVec3() + offset, ( *portal.w )[( k + 1 ) % numPoints].ToVec3() + offset );
			}
		}
	}

	FreeCurrentPVS( handle );
}

/*
================
idPVS::DrawPVS
================
*/
void idPVS::DrawPVS( const idBounds& source, const pvsType_t type ) const
{
	int i, j, k, numPoints, n, num, areas[MAX_BOUNDS_AREAS];
	exitPortal_t portal;
	idPlane plane;
	idVec3 offset;
	idVec4 color;
	pvsHandle_t handle;

	num = gameRenderWorld->BoundsInAreas( source, areas, MAX_BOUNDS_AREAS );

	if( !num )
	{
		return;
	}

	handle = SetupCurrentPVS( source, type );

	for( j = 0; j < numAreas; j++ )
	{

		if( !( currentPVS[handle.i].pvs[j >> 3] & ( 1 << ( j & 7 ) ) ) )
		{
			continue;
		}

		for( i = 0; i < num; i++ )
		{
			if( j == areas[i] )
			{
				break;
			}
		}
		if( i < num )
		{
			color = colorRed;
		}
		else
		{
			color = colorCyan;
		}

		n = gameRenderWorld->NumPortalsInArea( j );

		// draw all the portals of the area
		for( i = 0; i < n; i++ )
		{
			portal = gameRenderWorld->GetPortal( j, i );

			numPoints = portal.w->GetNumPoints();

			portal.w->GetPlane( plane );
			offset = plane.Normal() * 4.0f;
			for( k = 0; k < numPoints; k++ )
			{
				gameRenderWorld->DebugLine( color, ( *portal.w )[k].ToVec3() + offset, ( *portal.w )[( k + 1 ) % numPoints].ToVec3() + offset );
			}
		}
	}

	FreeCurrentPVS( handle );
}

/*
================
idPVS::DrawPVS
================
*/
void idPVS::DrawCurrentPVS( const pvsHandle_t handle, const idVec3& source ) const
{
	int i, j, k, numPoints, n, sourceArea;
	exitPortal_t portal;
	idPlane plane;
	idVec3 offset;
	idVec4 color;

	if( handle.i < 0 || handle.i >= MAX_CURRENT_PVS ||
			handle.h != currentPVS[handle.i].handle.h )
	{
		gameLocal.Error( "idPVS::DrawCurrentPVS: invalid handle" );
		return;
	}

	sourceArea = gameRenderWorld->PointInArea( source );

	if( sourceArea == -1 )
	{
		return;
	}

	for( j = 0; j < numAreas; j++ )
	{

		if( !( currentPVS[handle.i].pvs[j >> 3] & ( 1 << ( j & 7 ) ) ) )
		{
			continue;
		}

		if( j == sourceArea )
		{
			color = colorRed;
		}
		else
		{
			color = colorCyan;
		}

		n = gameRenderWorld->NumPortalsInArea( j );

		// draw all the portals of the area
		for( i = 0; i < n; i++ )
		{
			portal = gameRenderWorld->GetPortal( j, i );

			numPoints = portal.w->GetNumPoints();

			portal.w->GetPlane( plane );
			offset = plane.Normal() * 4.0f;
			for( k = 0; k < numPoints; k++ )
			{
				gameRenderWorld->DebugLine( color, ( *portal.w )[k].ToVec3() + offset, ( *portal.w )[( k + 1 ) % numPoints].ToVec3() + offset );
			}
		}
	}
}

/*
================
idPVS::CheckAreasForPortalSky
================
*/
bool idPVS::CheckAreasForPortalSky( const pvsHandle_t handle, const idVec3& origin )
{
	int j, sourceArea;

	if( handle.i < 0 || handle.i >= MAX_CURRENT_PVS || handle.h != currentPVS[handle.i].handle.h )
	{
		return false;
	}

	sourceArea = gameRenderWorld->PointInArea( origin );

	if( sourceArea == -1 )
	{
		return false;
	}

	for( j = 0; j < numAreas; j++ )
	{

		if( !( currentPVS[handle.i].pvs[j >> 3] & ( 1 << ( j & 7 ) ) ) )
		{
			continue;
		}

		if( gameRenderWorld->CheckAreaForPortalSky( j ) )
		{
			return true;
		}
	}

	return false;
}
