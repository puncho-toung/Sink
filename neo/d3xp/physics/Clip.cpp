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


#include "../Game_local.h"
#include "../FluidSystem.h"
#include "Clip_local.h"
#include <cmath>

constexpr int SJ_FLUID_CLIP_MASK = CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA | CONTENTS_BLOOD;

//puncho start - WP-U0
/*
===============================================================

	clipCensus

	What the queries of idClip cost and where they end, counted while g_clipProfile is above 0.

	One thread at a time writes it, the one inside idClip: the game thread in a tic, the main thread between tics
	(console commands, map loads). idGameThread's SignalWork and WaitForThread hand the memory from one to the other, and
	no job calls idClip. The clipCensus command reads it on the main thread between tics. So the counters are plain;
	touchCount and the collision manager's static trace work could not take a second thread either.

===============================================================
*/

// renderer/tr_trace.cpp: what R_LocalTrace did on this thread since the clear, with g_clipProfile on
extern void R_ClearLocalTraceCounts();
extern void R_GetLocalTraceCounts( int& surfaces, int& surfacesCulled, int& surfacesHit, uint64& verts, uint64& ticks );

typedef struct
{
	uint64					queries;
	uint64					nested;				// of these, made by another query
	uint64					ticks;				// the whole query, with the queries and model traces inside it
	uint64					ticksSelf;			// without them
	// the gathers made for this type
	uint64					gathers;
	uint64					nodes;				// tree nodes passed on the way down
	uint64					sectors;			// leaves reached
	uint64					links;				// clip models met in them
	uint64					repeats;			// of these, already in the list
	uint64					candidates;			// clip models handed back
	// where those went. The rest were filtered (pass entity, owner, group, contents) or came after a stop at fraction 0
	uint64					modelCalls;			// to the collision manager
	uint64					modelMisses;
	uint64					renderModels;		// to TraceRenderModel
	// the collision manager against the world, which no gather hands back
	uint64					worldCalls;
	uint64					worldMisses;
} clipCensusQuery_t;

typedef struct
{
	uint64					calls;
	uint64					misses;
	uint64					ticks;				// of ModelTrace, or of the collision manager at g_clipProfile 2
} clipCensusTarget_t;

static const int CLIP_CENSUS_BUCKETS	= 17;	// the deepest tree has 2^16 sectors
static const int CLIP_CENSUS_TICS		= 256;	// how far back clipCensus <tics> can look
static const int CLIP_CENSUS_DEPTH		= 8;	// Motion, Translation and a gather are three

// only uint64 members: PrintCensus subtracts an older copy as one array
typedef struct
{
	uint64					tics;				// that made a query
	uint64					queries;			// outermost
	uint64					ticks;				// of those: every ticksSelf and modelTraceTicks together
	clipCensusQuery_t		types[CLIPQ_NUM];
	clipCensusTarget_t		targets[2][CLIPT_NUM];	// a point's, a trace model's
	uint64					sectorBuckets[CLIP_CENSUS_BUCKETS];	// gathers that reached up to 2^n sectors

	uint64					renderOutside;		// render models whose bounds the trace missed, so no ModelTrace
	uint64					modelTraces;
	uint64					modelTraceHits;
	uint64					modelTraceTicks;
	uint64					surfaces;			// R_LocalTrace calls of those
	uint64					surfacesCulled;		// all points on one side, no triangle looked at
	uint64					surfacesHit;
	uint64					surfaceVerts;
	uint64					surfaceTicks;

	// WP-CQ1: one of four disjoint buckets for every candidate the swept bounds cull evaluates
	uint64					cullPassed;			// the bounds meet, narrowphase is asked
	uint64					cullActiveCulled;	// skipped by active cull (g_clipCull 1)
	uint64					cullDryCulled;		// would have been skipped, with the cull off (g_clipCull 0, g_clipCullVerify 1)
	uint64					cullViolation;		// would have been skipped, and was hit: has to stay 0

#if !defined( ID_RETAIL )
	// CQ2: g_clipSectorVerify counters; same ownership as clipCensus above (written by whichever thread runs idClip
	// during a tic or console command, read by clipCensus on the main thread between tics; uint64 for window subtraction)
	uint64					sectorVerifyChecks;
	uint64					sectorVerifyDiffs;
#endif
} clipCensus_t;

compile_time_assert( sizeof( clipCensus_t ) % sizeof( uint64 ) == 0 );

// an open query
typedef struct
{
	clipQuery_t				type;
	uint64					start;
	uint64					inside;				// ticks of the queries and model traces it made
	uint64					lap;				// end of the last thing timed in it
} clipCensusFrame_t;

static clipCensus_t			clipCensus;
static clipCensus_t			clipCensusTics[CLIP_CENSUS_TICS];	// clipCensus as each of the last tics found it
static int					clipCensusFrameNum = -1;			// gameLocal.framenum of the tic being counted
static clipCensusFrame_t	clipCensusFrames[CLIP_CENSUS_DEPTH];

static ID_INLINE uint64 ClipCensus_Ticks()
{
	return ( uint64 )Sys_GetClockTicks();
}

static void ClipCensus_Begin( const clipQuery_t type, const int depth )
{
	if( depth == 0 && gameLocal.framenum != clipCensusFrameNum )
	{
		clipCensusTics[clipCensus.tics % CLIP_CENSUS_TICS] = clipCensus;
		clipCensus.tics++;
		clipCensusFrameNum = gameLocal.framenum;
	}
	if( depth >= CLIP_CENSUS_DEPTH )
	{
		return;
	}
	clipCensusFrame_t& frame = clipCensusFrames[depth];
	frame.type = type;
	frame.inside = 0;
	frame.start = ClipCensus_Ticks();
	frame.lap = frame.start;
}

static void ClipCensus_End( const int depth )
{
	if( depth >= CLIP_CENSUS_DEPTH )
	{
		return;
	}
	const clipCensusFrame_t& frame = clipCensusFrames[depth];
	const uint64 now = ClipCensus_Ticks();
	const uint64 ticks = now - frame.start;

	clipCensusQuery_t& query = clipCensus.types[frame.type];
	query.queries++;
	query.ticks += ticks;
	query.ticksSelf += ticks - frame.inside;
	if( depth == 0 )
	{
		clipCensus.queries++;
		clipCensus.ticks += ticks;
	}
	else
	{
		query.nested++;
		clipCensusFrames[depth - 1].inside += ticks;
		clipCensusFrames[depth - 1].lap = now;
	}
}

#if !defined( ID_RETAIL )
void Clip_GetSectorVerifyCounts( uint64& checks, uint64& diffs )
{
	checks = clipCensus.sectorVerifyChecks;
	diffs = clipCensus.sectorVerifyDiffs;
}

void Clip_SetSectorVerifyCounts( uint64 checks, uint64 diffs )
{
	clipCensus.sectorVerifyChecks = checks;
	clipCensus.sectorVerifyDiffs = diffs;
}

void Clip_GetCullCounts( uint64& passed, uint64& activeCulled, uint64& dryCulled, uint64& violation )
{
	passed = clipCensus.cullPassed;
	activeCulled = clipCensus.cullActiveCulled;
	dryCulled = clipCensus.cullDryCulled;
	violation = clipCensus.cullViolation;
}

void Clip_SetCullCounts( uint64 passed, uint64 activeCulled, uint64 dryCulled, uint64 violation )
{
	clipCensus.cullPassed = passed;
	clipCensus.cullActiveCulled = activeCulled;
	clipCensus.cullDryCulled = dryCulled;
	clipCensus.cullViolation = violation;
}
#endif

/*
============
idClip::CensusModel

  One collision manager call the open query just made. At g_clipProfile 2 its time is the lap since the last thing timed
  in the query, so the few lines between two calls are in it.
============
*/
void idClip::CensusModel( clipTarget_t target, bool hasTrm, bool hit ) const
{
	if( queryDepth > CLIP_CENSUS_DEPTH )
	{
		return;
	}
	clipCensusFrame_t& frame = clipCensusFrames[queryDepth - 1];
	clipCensusQuery_t& query = clipCensus.types[frame.type];
	if( target == CLIPT_WORLD )
	{
		query.worldCalls++;
		query.worldMisses += hit ? 0 : 1;
	}
	else
	{
		query.modelCalls++;
		query.modelMisses += hit ? 0 : 1;
	}

	clipCensusTarget_t& count = clipCensus.targets[hasTrm ? 1 : 0][target];
	count.calls++;
	count.misses += hit ? 0 : 1;
	if( profileLevel > 1 )
	{
		const uint64 now = ClipCensus_Ticks();
		count.ticks += now - frame.lap;
		frame.lap = now;
	}
}

/*
============
idClip::CensusRenderModel

  One TraceRenderModel call of the open query; traceStart is 0 when the trace missed the bounds and ModelTrace was not
  called. ModelTrace is timed like a nested query: its ticks are its own, not the query's.
============
*/
void idClip::CensusRenderModel( uint64 traceStart, bool hasTrm, bool hit ) const
{
	if( queryDepth > CLIP_CENSUS_DEPTH )
	{
		return;
	}
	clipCensusFrame_t& frame = clipCensusFrames[queryDepth - 1];
	clipCensusTarget_t& count = clipCensus.targets[hasTrm ? 1 : 0][CLIPT_RENDER];
	clipCensus.types[frame.type].renderModels++;
	count.calls++;
	count.misses += hit ? 0 : 1;
	if( traceStart == 0 )
	{
		clipCensus.renderOutside++;
		if( profileLevel > 1 )
		{
			frame.lap = ClipCensus_Ticks();		// the bounds test is not the next model's time
		}
		return;
	}

	const uint64 now = ClipCensus_Ticks();
	const uint64 ticks = now - traceStart;
	int surfaces, surfacesCulled, surfacesHit;
	uint64 surfaceVerts, surfaceTicks;
	R_GetLocalTraceCounts( surfaces, surfacesCulled, surfacesHit, surfaceVerts, surfaceTicks );

	count.ticks += ticks;
	clipCensus.modelTraces++;
	clipCensus.modelTraceHits += hit ? 1 : 0;
	clipCensus.modelTraceTicks += ticks;
	clipCensus.surfaces += surfaces;
	clipCensus.surfacesCulled += surfacesCulled;
	clipCensus.surfacesHit += surfacesHit;
	clipCensus.surfaceVerts += surfaceVerts;
	clipCensus.surfaceTicks += surfaceTicks;
	frame.inside += ticks;
	frame.lap = now;
}

ID_INLINE void idClip::CountModel( const idClipModel* touch, const idTraceModel* trm, bool hit ) const
{
	if( profileLevel > 0 )
	{
		CensusModel( touch == NULL ? CLIPT_WORLD : ( touch->IsTraceModel() ? CLIPT_TRM : CLIPT_INLINE ), trm != NULL, hit );
	}
}

// the same for the queries against a given handle: 0 is the world, and the collision manager hands a trace model the slot
// after the last one a loaded model can have
ID_INLINE void idClip::CountHandle( cmHandle_t model, const idTraceModel* trm, bool hit ) const
{
	if( profileLevel > 0 )
	{
		CensusModel( model == 0 ? CLIPT_WORLD : ( model >= collisionModelManager->GetMaxModels() ? CLIPT_TRM : CLIPT_INLINE ), trm != NULL, hit );
	}
}
//puncho end

// not static: R_LocalTrace reads it too (renderer/tr_trace.cpp)
idCVar g_clipProfile( "g_clipProfile", "0", CVAR_GAME | CVAR_INTEGER, "1 = time the outermost clip queries for MAP statistics and count and time every query for clipCensus, 2 = also time each collision model call", 0, 2 );
idCVar g_clipCull( "g_clipCull", "1", CVAR_GAME | CVAR_INTEGER, "WP-CQ1: swept world/local OBB slab culling before narrowphase (0 = off, 1 = on)", 0, 1 );
idCVar g_clipCullVerify( "g_clipCullVerify", "0", CVAR_GAME | CVAR_BOOL, "WP-CQ1: verify culled candidates against narrowphase and count/log any missed hit (cullViolation)" );
idCVar g_clipParallel( "g_clipParallel", "0", CVAR_GAME | CVAR_BOOL, "WP-CQ4: enable parallel idClip worker queries (0 = serial fallback, 1 = parallel)" );

static void Clip_EnsureContextTouchStamps( clipQueryContext_t& ctx, int requiredCap )
{
	if( requiredCap <= ctx.touchStampsCap )
	{
		return;
	}
	int newCap = ( ctx.touchStampsCap > 0 ) ? ctx.touchStampsCap : 1024;
	while( newCap < requiredCap )
	{
		newCap *= 2;
	}
	uint32* newBuf = ( uint32* )Mem_AllocAligned( ( size_t )newCap * sizeof( uint32 ), 64, TAG_PHYSICS );
	if( newBuf == NULL )
	{
		return;
	}
	memset( newBuf, 0, ( size_t )newCap * sizeof( uint32 ) );
	if( ctx.touchStamps != NULL )
	{
		Mem_FreeAligned( ctx.touchStamps );
	}
	ctx.touchStamps = newBuf;
	ctx.touchStampsCap = newCap;
}

static void Clip_EnsureContextGatherBuf( clipQueryContext_t& ctx, int requiredCap )
{
	if( requiredCap <= ctx.gatherBufCap )
	{
		return;
	}
	int newCap = ( ctx.gatherBufCap > 0 ) ? ctx.gatherBufCap : 1024;
	while( newCap < requiredCap )
	{
		newCap *= 2;
	}
	idClipModel** newBuf = ( idClipModel** )Mem_AllocAligned( ( size_t )newCap * sizeof( idClipModel* ), 64, TAG_PHYSICS );
	if( newBuf == NULL )
	{
		return;
	}
	if( ctx.gatherBuf != NULL )
	{
		Mem_FreeAligned( ctx.gatherBuf );
	}
	ctx.gatherBuf = newBuf;
	ctx.gatherBufCap = newCap;
}

static ID_INLINE void Clip_AdvanceContextTouchCount( clipQueryContext_t& ctx )
{
	if( ++ctx.touchCount == 0 )
	{
		if( ctx.touchStamps != NULL && ctx.touchStampsCap > 0 )
		{
			memset( ctx.touchStamps, 0, ( size_t )ctx.touchStampsCap * sizeof( uint32 ) );
		}
		ctx.touchCount = 1;
	}
}

/*
================
idClip::AllocQueryContext
================
*/
clipQueryContext_t* idClip::AllocQueryContext() const
{
	void* mem = Mem_AllocAligned( sizeof( clipQueryContext_t ), 128, TAG_PHYSICS );
	if( mem == NULL )
	{
		return NULL;
	}
	memset( mem, 0, sizeof( clipQueryContext_t ) );
	clipQueryContext_t* ctx = static_cast<clipQueryContext_t*>( mem );
	ctx->cmCtx = ( collisionModelManager != NULL ) ? collisionModelManager->AllocQueryContext() : NULL;
	ctx->deferredRenderTraces = 0;
	ctx->invalidMoverErrors = 0;
	ctx->parallelWorker = true;
	ctx->deferredRenderTrace = false;

	const int initialCap = Max( GetMaxGatherClipModels(), ( int )GetMaxTouchSlot() + 1 );
	if( initialCap > 0 )
	{
		Clip_EnsureContextTouchStamps( *ctx, initialCap );
		Clip_EnsureContextGatherBuf( *ctx, initialCap );
	}
	return ctx;
}

/*
================
idClip::FreeQueryContext
================
*/
void idClip::FreeQueryContext( clipQueryContext_t* ctx ) const
{
	if( ctx == NULL )
	{
		return;
	}
	if( ctx->cmCtx != NULL && collisionModelManager != NULL )
	{
		collisionModelManager->FreeQueryContext( ctx->cmCtx );
		ctx->cmCtx = NULL;
	}
	if( ctx->touchStamps != NULL )
	{
		Mem_FreeAligned( ctx->touchStamps );
		ctx->touchStamps = NULL;
		ctx->touchStampsCap = 0;
	}
	if( ctx->gatherBuf != NULL )
	{
		Mem_FreeAligned( ctx->gatherBuf );
		ctx->gatherBuf = NULL;
		ctx->gatherBufCap = 0;
	}
	Mem_FreeAligned( ctx );
}

/*
================
idClip::MergeQueryContextStats
================
*/
void idClip::MergeQueryContextStats( clipQueryContext_t& ctx )
{
	numTranslations += ( int )ctx.translations;
	mapStats.numTranslations += ( unsigned int )ctx.translations;
	numRotations += ( int )ctx.rotations;
	mapStats.numRotations += ( unsigned int )ctx.rotations;
	numMotions += ( int )ctx.motions;
	mapStats.numMotions += ( unsigned int )ctx.motions;
	numRenderModelTraces += ( int )ctx.renderModelTraces;
	mapStats.numRenderModelTraces += ( unsigned int )ctx.renderModelTraces;
	numContents += ( int )ctx.contents;
	mapStats.numContents += ( unsigned int )ctx.contents;
	numContacts += ( int )ctx.contacts;
	mapStats.numContacts += ( unsigned int )ctx.contacts;
	numGathers += ( unsigned int )ctx.gathers;
	mapStats.numGathers += ( unsigned int )ctx.gathers;
	numGatherCandidates += ( unsigned int )ctx.gatherCandidates;
	mapStats.numGatherCandidates += ( unsigned int )ctx.gatherCandidates;
	numTrmQueries += ( unsigned int )ctx.trmQueries;
	mapStats.numTrmQueries += ( unsigned int )ctx.trmQueries;
	numDeferredRenderTraces += ( unsigned int )ctx.deferredRenderTraces;
	mapStats.numCapHits += ( unsigned int )ctx.capHits;
	gameLocal.aiStats.clipGroupSkipped += ( unsigned int )ctx.clipGroupSkipped;

	const uint32 invalidMovers = ctx.invalidMoverErrors;

	ctx.translations = 0;
	ctx.rotations = 0;
	ctx.motions = 0;
	ctx.renderModelTraces = 0;
	ctx.contents = 0;
	ctx.contacts = 0;
	ctx.gathers = 0;
	ctx.gatherCandidates = 0;
	ctx.trmQueries = 0;
	ctx.capHits = 0;
	ctx.clipGroupSkipped = 0;
	ctx.deferredRenderTraces = 0;
	ctx.invalidMoverErrors = 0;
	ctx.deferredRenderTrace = false;

	if( invalidMovers > 0 )
	{
		gameLocal.Error( "idClip::MergeQueryContextStats: %u parallel query call(s) passed a non-trace-model mover clip model\n", invalidMovers );
	}
}

/*
================
idClip::PrepareRenderModelsForParallelQueries

WP-CQ4 (Hazard 7): Main-thread-only pre-pass walking all linked enabled render-model
clip models and invoking idRenderWorld::PrepareModelTrace once per unique touchSlot.
================
*/
void idClip::PrepareRenderModelsForParallelQueries() const
{
	if( clipSectors == NULL || gameRenderWorld == NULL )
	{
		return;
	}

	const uint32 slotCap = GetMaxTouchSlot() + 1;
	idList<byte, TAG_PHYSICS_CLIP> seen;
	seen.SetNum( ( int )slotCap );
	memset( seen.Ptr(), 0, ( size_t )slotCap );

	for( int i = 0; i < numClipSectors; i++ )
	{
		if( clipSectors[i].axis != -1 )
		{
			continue;
		}
		for( clipLink_t* link = clipSectors[i].clipLinks; link != NULL; link = link->nextInSector )
		{
			const idClipModel* cm = link->clipModel;
			if( cm == NULL || !cm->enabled || cm->renderModelHandle == -1 )
			{
				continue;
			}
			const uint32 slot = cm->touchSlot;
			if( slot < slotCap )
			{
				if( seen[slot] != 0 )
				{
					continue;
				}
				seen[slot] = 1;
			}
			gameRenderWorld->PrepareModelTrace( cm->renderModelHandle );
		}
	}
}

/*
====================
idClip::ClipModelsTouchingBounds_r
====================
*/
//puncho - WP-U0: the CENSUS walk also counts what it visits; the other one compiles to the plain walk
template< bool CENSUS >
void idClip::ClipModelsTouchingBounds_r( const struct clipSector_s* node, listParms_t& parms ) const
{

	while( node->axis != -1 )
	{
		if( CENSUS )
		{
			parms.nodes++;
		}
		if( parms.bounds[0][node->axis] > node->dist )
		{
			node = node->children[0];
		}
		else if( parms.bounds[1][node->axis] < node->dist )
		{
			node = node->children[1];
		}
		else
		{
			ClipModelsTouchingBounds_r< CENSUS >( node->children[0], parms );
			node = node->children[1];
		}
	}

	if( CENSUS )
	{
		parms.sectors++;
	}

	for( clipLink_t* link = node->clipLinks; link; link = link->nextInSector )
	{
		idClipModel*	check = link->clipModel;

		if( CENSUS )
		{
			parms.links++;
		}

		// if the clip model is enabled
		if( !check->enabled )
		{
			continue;
		}

		// avoid duplicates in the list
		if( check->touchCount == touchCount )
		{
			if( CENSUS )
			{
				parms.repeats++;
			}
			continue;
		}

		// if the clip model does not have any contents we are looking for
		if( !( check->contents & parms.contentMask ) )
		{
			continue;
		}

		// if the bounds really do overlap
		if(	check->absBounds[0][0] > parms.bounds[1][0] ||
				check->absBounds[1][0] < parms.bounds[0][0] ||
				check->absBounds[0][1] > parms.bounds[1][1] ||
				check->absBounds[1][1] < parms.bounds[0][1] ||
				check->absBounds[0][2] > parms.bounds[1][2] ||
				check->absBounds[1][2] < parms.bounds[0][2] )
		{
			continue;
		}

		if( parms.count >= parms.maxCount )
		{
			mapStats.numCapHits++;
			gameLocal.Warning( "idClip::ClipModelsTouchingBounds_r: max count" );
			return;
		}

		check->touchCount = touchCount;
		parms.list[parms.count] = check;
		parms.count++;
	}
}

#if defined( _DEBUG )
struct clipSectorGatherGuard_t
{
	int& depth;
	explicit clipSectorGatherGuard_t( int& d ) : depth( d )
	{
		depth++;
	}
	~clipSectorGatherGuard_t()
	{
		depth--;
	}
};
#endif

/*
====================
idClip::ClipModelsTouchingBoundsPacked_r

  CQ2: same tree walk and exact leaf order as ClipModelsTouchingBounds_r, scanning contiguous
  32-byte hot entries backwards so misses never touch clipLink_t or idClipModel.
====================
*/
template< bool CENSUS >
void idClip::ClipModelsTouchingBoundsPacked_r( const struct clipSector_s* node, listParms_t& parms ) const
{
	while( node->axis != -1 )
	{
		if( CENSUS )
		{
			parms.nodes++;
		}
		if( parms.bounds[0][node->axis] > node->dist )
		{
			node = node->children[0];
		}
		else if( parms.bounds[1][node->axis] < node->dist )
		{
			node = node->children[1];
		}
		else
		{
			ClipModelsTouchingBoundsPacked_r< CENSUS >( node->children[0], parms );
			node = node->children[1];
		}
	}

	if( CENSUS )
	{
		parms.sectors++;
	}

	const int used = node->packUsed;
	if( used == 0 )
	{
		return;
	}

	const float qMinX = parms.bounds[0][0];
	const float qMinY = parms.bounds[0][1];
	const float qMinZ = parms.bounds[0][2];
	const float qMaxX = parms.bounds[1][0];
	const float qMaxY = parms.bounds[1][1];
	const float qMaxZ = parms.bounds[1][2];
	const int contentMask = parms.contentMask;

	const clipPackHot_t* const hot = node->leaf.packHot;
	const clipPackCold_t* const cold = node->leaf.packCold;

	for( int i = used - 1; i >= 0; i-- )
	{
		const clipPackHot_t& e = hot[i];

		if( CENSUS )
		{
			if( e.live == 0 )
			{
				continue;
			}
			parms.links++;
		}

		// most links in a ragdoll pile are disabled bodies: one load and one well predicted branch
		if( ( e.activeContents & contentMask ) == 0 )
		{
			continue;
		}

		// Branchless bounds test keeps the same IEEE-754 NaN semantics as the legacy || chain.
		const int miss = ( e.minX > qMaxX ) | ( e.maxX < qMinX ) |
						 ( e.minY > qMaxY ) | ( e.maxY < qMinY ) |
						 ( e.minZ > qMaxZ ) | ( e.maxZ < qMinZ );
		if( miss )
		{
			continue;
		}

		idClipModel* const check = cold[i].clipModel;

		// avoid duplicates in the list (touchCount stays on idClipModel; read only after bounds hit)
		if( check->touchCount == touchCount )
		{
			if( CENSUS )
			{
				parms.repeats++;
			}
			continue;
		}

		if( parms.count >= parms.maxCount )
		{
			mapStats.numCapHits++;
			gameLocal.Warning( "idClip::ClipModelsTouchingBounds_r: max count" );
			return;
		}

		check->touchCount = touchCount;
		parms.list[parms.count] = check;
		parms.count++;
	}
}

template void idClip::ClipModelsTouchingBounds_r< false >( const struct clipSector_s* node, listParms_t& parms ) const;
template void idClip::ClipModelsTouchingBounds_r< true >( const struct clipSector_s* node, listParms_t& parms ) const;
template void idClip::ClipModelsTouchingBoundsPacked_r< false >( const struct clipSector_s* node, listParms_t& parms ) const;
template void idClip::ClipModelsTouchingBoundsPacked_r< true >( const struct clipSector_s* node, listParms_t& parms ) const;

/*
====================
idClip::ClipModelsTouchingBoundsCtx_r

WP-CQ4: Thread-safe legacy sector-link walk using per-context touchStamps[touchSlot].
Preserves exact LIFO order of ClipModelsTouchingBounds_r.
====================
*/
void idClip::ClipModelsTouchingBoundsCtx_r( const struct clipSector_s* node, ctxListParms_t& parms ) const
{
	while( node->axis != -1 )
	{
		if( parms.bounds[0][node->axis] > node->dist )
		{
			node = node->children[0];
		}
		else if( parms.bounds[1][node->axis] < node->dist )
		{
			node = node->children[1];
		}
		else
		{
			ClipModelsTouchingBoundsCtx_r( node->children[0], parms );
			node = node->children[1];
		}
	}

	for( clipLink_t* link = node->clipLinks; link; link = link->nextInSector )
	{
		idClipModel* const check = link->clipModel;

		if( !check->enabled )
		{
			continue;
		}

		const uint32 slot = check->touchSlot;
		assert( slot != idClipModel::INVALID_TOUCH_SLOT && ( int )slot < parms.touchStampsCap );
		if( slot < ( uint32 )parms.touchStampsCap && parms.touchStamps[slot] == parms.touchCount )
		{
			continue;
		}

		if( !( check->contents & parms.contentMask ) )
		{
			continue;
		}

		if( check->absBounds[0][0] > parms.bounds[1][0] ||
			check->absBounds[1][0] < parms.bounds[0][0] ||
			check->absBounds[0][1] > parms.bounds[1][1] ||
			check->absBounds[1][1] < parms.bounds[0][1] ||
			check->absBounds[0][2] > parms.bounds[1][2] ||
			check->absBounds[1][2] < parms.bounds[0][2] )
		{
			continue;
		}

		if( parms.count >= parms.maxCount )
		{
			( *parms.capHits )++;
			if( !parms.parallelWorker )
			{
				gameLocal.Warning( "idClip::ClipModelsTouchingBoundsCtx_r: max count" );
			}
			return;
		}

		if( slot < ( uint32 )parms.touchStampsCap )
		{
			parms.touchStamps[slot] = parms.touchCount;
		}
		parms.list[parms.count] = check;
		parms.count++;
	}
}

/*
====================
idClip::ClipModelsTouchingBoundsPackedCtx_r

WP-CQ4: Thread-safe packed-sector walk using per-context touchStamps[touchSlot].
Preserves exact reverse-scan LIFO order of ClipModelsTouchingBoundsPacked_r.
====================
*/
void idClip::ClipModelsTouchingBoundsPackedCtx_r( const struct clipSector_s* node, ctxListParms_t& parms ) const
{
	while( node->axis != -1 )
	{
		if( parms.bounds[0][node->axis] > node->dist )
		{
			node = node->children[0];
		}
		else if( parms.bounds[1][node->axis] < node->dist )
		{
			node = node->children[1];
		}
		else
		{
			ClipModelsTouchingBoundsPackedCtx_r( node->children[0], parms );
			node = node->children[1];
		}
	}

	const int used = node->packUsed;
	if( used == 0 )
	{
		return;
	}

	const float qMinX = parms.bounds[0][0];
	const float qMinY = parms.bounds[0][1];
	const float qMinZ = parms.bounds[0][2];
	const float qMaxX = parms.bounds[1][0];
	const float qMaxY = parms.bounds[1][1];
	const float qMaxZ = parms.bounds[1][2];
	const int contentMask = parms.contentMask;

	const clipPackHot_t* const hot = node->leaf.packHot;
	const clipPackCold_t* const cold = node->leaf.packCold;

	for( int i = used - 1; i >= 0; i-- )
	{
		const clipPackHot_t& e = hot[i];

		if( ( e.activeContents & contentMask ) == 0 )
		{
			continue;
		}

		const int miss = ( e.minX > qMaxX ) | ( e.maxX < qMinX ) |
						 ( e.minY > qMaxY ) | ( e.maxY < qMinY ) |
						 ( e.minZ > qMaxZ ) | ( e.maxZ < qMinZ );
		if( miss )
		{
			continue;
		}

		idClipModel* const check = cold[i].clipModel;
		const uint32 slot = check->touchSlot;
		assert( slot != idClipModel::INVALID_TOUCH_SLOT && ( int )slot < parms.touchStampsCap );
		if( slot < ( uint32 )parms.touchStampsCap && parms.touchStamps[slot] == parms.touchCount )
		{
			continue;
		}

		if( parms.count >= parms.maxCount )
		{
			( *parms.capHits )++;
			if( !parms.parallelWorker )
			{
				gameLocal.Warning( "idClip::ClipModelsTouchingBoundsPackedCtx_r: max count" );
			}
			return;
		}

		if( slot < ( uint32 )parms.touchStampsCap )
		{
			parms.touchStamps[slot] = parms.touchCount;
		}
		parms.list[parms.count] = check;
		parms.count++;
	}
}

/*
================
idClip::ClipModelsTouchingBoundsWithContext
================
*/
int idClip::ClipModelsTouchingBoundsWithContext( clipQueryContext_t& ctx, const idBounds& bounds, int contentMask, idClipModel** clipModelList, int maxCount ) const
{
	if( bounds[0][0] > bounds[1][0] ||
		bounds[0][1] > bounds[1][1] ||
		bounds[0][2] > bounds[1][2] )
	{
		assert( false );
		return 0;
	}
	if( clipSectors == NULL || clipModelList == NULL || maxCount <= 0 )
	{
		return 0;
	}

	const int requiredSlots = Max( GetMaxGatherClipModels(), ( int )GetMaxTouchSlot() + 1 );
	Clip_EnsureContextTouchStamps( ctx, requiredSlots );
	if( ctx.touchStamps == NULL )
	{
		return 0;
	}
	Clip_AdvanceContextTouchCount( ctx );

	ctxListParms_t parms;
	parms.bounds[0] = bounds[0] - vec3_boxEpsilon;
	parms.bounds[1] = bounds[1] + vec3_boxEpsilon;
	parms.contentMask = contentMask;
	parms.list = clipModelList;
	parms.count = 0;
	parms.maxCount = maxCount;
	parms.touchStamps = ctx.touchStamps;
	parms.touchStampsCap = ctx.touchStampsCap;
	parms.touchCount = ctx.touchCount;
	parms.capHits = &ctx.capHits;
	parms.parallelWorker = ctx.parallelWorker;

	if( g_clipSectorPack.GetInteger() != 0 )
	{
		ClipModelsTouchingBoundsPackedCtx_r( clipSectors, parms );
	}
	else
	{
		ClipModelsTouchingBoundsCtx_r( clipSectors, parms );
	}

	ctx.gathers++;
	ctx.gatherCandidates += ( uint64 )parms.count;
	return parms.count;
}

/*
================
idClip::AdvanceTouchCount
================
*/
void idClip::AdvanceTouchCount() const
{
	if( ++touchCount == 0 )
	{
		const uint64 start = Sys_Microseconds();
		int cleared = 0;
		for( int i = 0; i < numClipSectors; i++ )
		{
			for( clipLink_t* link = clipSectors[i].clipLinks; link; link = link->nextInSector )
			{
				if( link->clipModel->touchCount != 0 )
				{
					link->clipModel->touchCount = 0;
					cleared++;
				}
			}
		}
		touchCount = 1;
		gameLocal.Printf( "touchCount wrapped: %d clip models cleared in %d us\n", cleared, ( int )( Sys_Microseconds() - start ) );
	}
}

#if !defined( ID_RETAIL )
/*
================
idClip::VerifyGather

  CQ2: runs the inactive walk into a persistent heap buffer (never on the stack) and verifies
  exact count and element-by-element order against the active walk.
================
*/
void idClip::VerifyGather( const listParms_t& parms, bool usedPack ) const
{
	if( parms.maxCount > verifyBufferCap )
	{
		const int newCap = Max( GetMaxGatherClipModels(), parms.maxCount );
		if( verifyBuffer != NULL )
		{
			Mem_Free( verifyBuffer );
		}
		verifyBuffer = ( idClipModel** )Mem_Alloc( ( size_t )newCap * sizeof( idClipModel* ), TAG_PHYSICS_CLIP );
		verifyBufferCap = newCap;
	}

	listParms_t otherParms;
	otherParms.bounds = parms.bounds;
	otherParms.contentMask = parms.contentMask;
	otherParms.list = verifyBuffer;
	otherParms.count = 0;
	otherParms.maxCount = parms.maxCount;
	otherParms.nodes = 0;
	otherParms.sectors = 0;
	otherParms.links = 0;
	otherParms.repeats = 0;

	AdvanceTouchCount();

	const unsigned int savedCapHits = mapStats.numCapHits;
	if( usedPack )
	{
		ClipModelsTouchingBounds_r< false >( clipSectors, otherParms );
	}
	else
	{
#if defined( _DEBUG )
		clipSectorGatherGuard_t gatherGuard( sectorGatherDepth );
#endif
		ClipModelsTouchingBoundsPacked_r< false >( clipSectors, otherParms );
	}
	mapStats.numCapHits = savedCapHits;

	clipCensus.sectorVerifyChecks++;

	bool match = ( otherParms.count == parms.count );
	if( match )
	{
		for( int i = 0; i < parms.count; i++ )
		{
			if( otherParms.list[i] != parms.list[i] )
			{
				match = false;
				break;
			}
		}
	}

	if( !match )
	{
		clipCensus.sectorVerifyDiffs++;
		if( clipCensus.sectorVerifyDiffs <= 5 )
		{
			gameLocal.Warning( "g_clipSectorVerify: mismatch (usedPack=%d, active=%d, other=%d)", usedPack ? 1 : 0, parms.count, otherParms.count );
		}
	}
}
#endif

/*
================
idClip::GetMaxGatherClipModels
================
*/
int idClip::GetMaxGatherClipModels() const
{
	return MAX_GENTITIES + gameLocal.staticProps.Num();
}

/*
================
idClip::ClipModelsTouchingBounds
================
*/
int idClip::ClipModelsTouchingBounds( const idBounds& bounds, int contentMask, idClipModel** clipModelList, int maxCount ) const
{
	return GatherClipModels( CLIPQ_GATHER, bounds, contentMask, clipModelList, maxCount );
}

/*
================
idClip::GatherClipModels
================
*/
int idClip::GatherClipModels( clipQuery_t type, const idBounds& bounds, int contentMask, idClipModel** clipModelList, int maxCount ) const
{
	const uint64 queryStart = BeginQuery( type );
	listParms_t parms;

	if(	bounds[0][0] > bounds[1][0] ||
			bounds[0][1] > bounds[1][1] ||
			bounds[0][2] > bounds[1][2] )
	{
		// we should not go through the tree for degenerate or backwards bounds
		assert( false );
		EndQuery( queryStart );
		return 0;
	}

	parms.bounds[0] = bounds[0] - vec3_boxEpsilon;
	parms.bounds[1] = bounds[1] + vec3_boxEpsilon;
	parms.contentMask = contentMask;
	parms.list = clipModelList;
	parms.count = 0;
	parms.maxCount = maxCount;

	AdvanceTouchCount();

	const bool usePack = ( g_clipSectorPack.GetInteger() != 0 );
	//puncho start - WP-U0
	if( profileLevel > 0 )
	{
		parms.nodes = parms.sectors = parms.links = parms.repeats = 0;
		if( usePack )
		{
#if defined( _DEBUG )
			clipSectorGatherGuard_t gatherGuard( sectorGatherDepth );
#endif
			ClipModelsTouchingBoundsPacked_r< true >( clipSectors, parms );
		}
		else
		{
			ClipModelsTouchingBounds_r< true >( clipSectors, parms );
		}
		if( queryDepth <= CLIP_CENSUS_DEPTH )
		{
			// under the query that asked, when one is open around this gather
			clipCensusQuery_t& query = clipCensus.types[clipCensusFrames[queryDepth > 1 ? queryDepth - 2 : 0].type];
			query.gathers++;
			query.nodes += parms.nodes;
			query.sectors += parms.sectors;
			query.links += parms.links;
			query.repeats += parms.repeats;
			query.candidates += parms.count;
			int bucket = 0;
			while( ( 1 << bucket ) < parms.sectors && bucket < CLIP_CENSUS_BUCKETS - 1 )
			{
				bucket++;
			}
			clipCensus.sectorBuckets[bucket]++;
		}
	}
	else
	{
		if( usePack )
		{
#if defined( _DEBUG )
			clipSectorGatherGuard_t gatherGuard( sectorGatherDepth );
#endif
			ClipModelsTouchingBoundsPacked_r< false >( clipSectors, parms );
		}
		else
		{
			ClipModelsTouchingBounds_r< false >( clipSectors, parms );
		}
	}
	//puncho end

#if !defined( ID_RETAIL )
	if( g_clipSectorVerify.GetBool() )
	{
		VerifyGather( parms, usePack );
	}
#endif

	//puncho start - ai-harness: one gather per sector walk, its candidates by count
	numGathers++;
	mapStats.numGathers++;
	numGatherCandidates += parms.count;
	mapStats.numGatherCandidates += parms.count;
	//puncho end

	EndQuery( queryStart );
	return parms.count;
}

/*
================
idClip::EntitiesTouchingBounds
================
*/
int idClip::EntitiesTouchingBounds( const idBounds& bounds, int contentMask, idEntity** entityList, int maxCount ) const
{
	int i, j, count, entCount;

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	const int maxGather = GetMaxGatherClipModels();
	idScratchScope scratch( "idClip::EntitiesTouchingBounds" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	count = GatherClipModels( CLIPQ_GATHER_ENTITIES, bounds, contentMask, clipModelList, maxGather );
	scratch.Trim( clipModelList, count );
	//puncho end
	entCount = 0;
	for( i = 0; i < count; i++ )
	{
		idEntity* ent = clipModelList[i]->entity;
		if( ent == NULL || ( ent == gameLocal.world && clipModelList[i]->id > 0 ) )
		{
			continue;
		}
		// entity could already be in the list because an entity can use multiple clip models
		for( j = 0; j < entCount; j++ )
		{
			if( entityList[j] == ent )
			{
				break;
			}
		}
		if( j >= entCount )
		{
			if( entCount >= maxCount )
			{
				gameLocal.Warning( "idClip::EntitiesTouchingBounds: max count" );
				return entCount;
			}
			entityList[entCount] = ent;
			entCount++;
		}
	}

	return entCount;
}

/*
====================
idClip::GetTraceClipModels

  an ent will be excluded from testing if:
  cm->entity == passEntity ( don't clip against the pass entity )
  cm->entity == passOwner ( missiles don't clip with owner )
  cm->owner == passEntity ( don't interact with your own missiles )
  cm->owner == passOwner ( don't interact with other missiles from same owner )
  cm->group == mdl->group ( ai-avoidance WP-A3: a moving model with a collision group passes through its group;
                            friendly minions out of each other's sweeps, plans/ai-avoidance/00-PLAN.md §3.2 )
====================
*/
int idClip::GetTraceClipModels( const idBounds& bounds, int contentMask, const idEntity* passEntity, const idClipModel* mdl, idClipModel** clipModelList, int maxCount ) const
{
	int i, num;
	idClipModel*	cm;
	idEntity* passOwner;

	num = ClipModelsTouchingBounds( bounds, contentMask, clipModelList, maxCount );

	//puncho start - ai-avoidance (WP-A3): one compare per candidate, before the pass entity tests; point traces pass
	// mdl NULL and are not touched. Counted for the think-loop census
	if( mdl != NULL && mdl->group != 0 )
	{
		const short group = mdl->group;
		for( i = 0; i < num; i++ )
		{
			if( clipModelList[i]->group == group )
			{
				clipModelList[i] = NULL;
				gameLocal.aiStats.clipGroupSkipped++;
			}
		}
	}
	//puncho end

	if( !passEntity )
	{
		return num;
	}

	if( passEntity->GetPhysics()->GetNumClipModels() > 0 )
	{
		passOwner = passEntity->GetPhysics()->GetClipModel()->GetOwner();
	}
	else
	{
		passOwner = NULL;
	}

	for( i = 0; i < num; i++ )
	{

		cm = clipModelList[i];

		if( cm == NULL )
		{
			continue;	//puncho - ai-avoidance (WP-A3): skipped by the group above
		}

		// check if we should ignore this entity
		if( cm->entity == passEntity )
		{
			clipModelList[i] = NULL;			// don't clip against the pass entity
		}
		else if( cm->entity == passOwner )
		{
			clipModelList[i] = NULL;			// missiles don't clip with their owner
		}
		else if( cm->owner )
		{
			if( cm->owner == passEntity )
			{
				clipModelList[i] = NULL;		// don't clip against own missiles
			}
			else if( cm->owner == passOwner )
			{
				clipModelList[i] = NULL;		// don't clip against other missiles from same owner
			}
		}
	}

	return num;
}

/*
====================
idClip::GetTraceClipModelsWithContext
====================
*/
int idClip::GetTraceClipModelsWithContext( clipQueryContext_t& ctx, const idBounds& bounds, int contentMask,
										   const idEntity* passEntity, const idClipModel* mdl,
										   idClipModel** clipModelList, int maxCount ) const
{
	int num = ClipModelsTouchingBoundsWithContext( ctx, bounds, contentMask, clipModelList, maxCount );

	if( mdl != NULL && mdl->group != 0 )
	{
		const short group = mdl->group;
		for( int i = 0; i < num; i++ )
		{
			if( clipModelList[i]->group == group )
			{
				clipModelList[i] = NULL;
				ctx.clipGroupSkipped++;
			}
		}
	}

	if( !passEntity )
	{
		return num;
	}

	idEntity* passOwner = NULL;
	if( passEntity->GetPhysics()->GetNumClipModels() > 0 )
	{
		passOwner = passEntity->GetPhysics()->GetClipModel()->GetOwner();
	}

	for( int i = 0; i < num; i++ )
	{
		idClipModel* const cm = clipModelList[i];
		if( cm == NULL )
		{
			continue;
		}

		if( cm->entity == passEntity )
		{
			clipModelList[i] = NULL;
		}
		else if( cm->entity == passOwner )
		{
			clipModelList[i] = NULL;
		}
		else if( cm->owner )
		{
			if( cm->owner == passEntity )
			{
				clipModelList[i] = NULL;
			}
			else if( cm->owner == passOwner )
			{
				clipModelList[i] = NULL;
			}
		}
	}

	return num;
}

/*
============
idClip::TraceRenderModel
============
*/
void idClip::TraceRenderModel( trace_t& trace, const idVec3& start, const idVec3& end, const float radius, const idMat3& axis, const idClipModel* touch, int& outHitId ) const
{
	memset( &trace, 0, sizeof( trace ) );
	trace.fraction = 1.0f;
	outHitId = touch->id;
	uint64 censusStart = 0;		//puncho - WP-U0

	// if the trace is passing through the bounds
	if( touch->absBounds.Expand( radius ).LineIntersection( start, end ) )
	{
		modelTrace_t modelTrace;

		//puncho start - WP-U0
		if( profileLevel > 0 )
		{
			R_ClearLocalTraceCounts();
			censusStart = ClipCensus_Ticks();
		}
		//puncho end

		// test with exact render model and modify trace_t structure accordingly
		if( gameRenderWorld->ModelTrace( modelTrace, touch->renderModelHandle, start, end, radius ) )
		{
			trace.fraction = modelTrace.fraction;
			trace.endAxis = axis;
			trace.endpos = modelTrace.point;
			trace.c.normal = modelTrace.normal;
			trace.c.dist = modelTrace.point * modelTrace.normal;
			trace.c.point = modelTrace.point;
			trace.c.type = CONTACT_TRMVERTEX;
			trace.c.modelFeature = 0;
			trace.c.trmFeature = 0;
			trace.c.contents = modelTrace.material->GetContentFlags();
			trace.c.material = modelTrace.material;
			// WP-CQ4 (Hazard 3): return joint clipmodel ID via outHitId without mutating touch->id
			outHitId = JOINT_HANDLE_TO_CLIPMODEL_ID( modelTrace.jointNumber );
		}
	}

	//puncho start - WP-U0
	if( profileLevel > 0 )
	{
		CensusRenderModel( censusStart, radius > 0.0f, trace.fraction < 1.0f );
	}
	//puncho end
}

/*
============
idClip::TraceRenderModelWithContext
============
*/
bool idClip::TraceRenderModelWithContext( clipQueryContext_t& ctx, trace_t& trace, const idVec3& start, const idVec3& end, const float radius, const idMat3& axis, const idClipModel* touch, int& outHitId ) const
{
	memset( &trace, 0, sizeof( trace ) );
	trace.fraction = 1.0f;
	outHitId = touch->id;

	if( touch->absBounds.Expand( radius ).LineIntersection( start, end ) )
	{
		modelTrace_t modelTrace;
		bool needsSerialPrepare = false;
		if( gameRenderWorld->ModelTraceReadOnly( modelTrace, touch->renderModelHandle, start, end, radius, needsSerialPrepare ) )
		{
			trace.fraction = modelTrace.fraction;
			trace.endAxis = axis;
			trace.endpos = modelTrace.point;
			trace.c.normal = modelTrace.normal;
			trace.c.dist = modelTrace.point * modelTrace.normal;
			trace.c.point = modelTrace.point;
			trace.c.type = CONTACT_TRMVERTEX;
			trace.c.modelFeature = 0;
			trace.c.trmFeature = 0;
			trace.c.contents = modelTrace.material->GetContentFlags();
			trace.c.material = modelTrace.material;
			outHitId = JOINT_HANDLE_TO_CLIPMODEL_ID( modelTrace.jointNumber );
			return true;
		}
		else if( needsSerialPrepare )
		{
			ctx.deferredRenderTrace = true;
			ctx.deferredRenderTraces++;
			return false;
		}
	}
	return false;
}

/*
============
idClip::TraceModelForClipModel
============
*/
const idTraceModel* idClip::TraceModelForClipModel( const idClipModel* mdl ) const
{
	if( !mdl )
	{
		return NULL;
	}
	else
	{
		if( !mdl->IsTraceModel() )
		{
			if( mdl->GetEntity() )
			{
				gameLocal.Error( "TraceModelForClipModel: clip model %d on '%s' is not a trace model\n", mdl->GetId(), mdl->GetEntity()->name.c_str() );
			}
			else
			{
				gameLocal.Error( "TraceModelForClipModel: clip model %d is not a trace model\n", mdl->GetId() );
			}
		}
		return idClipModel::GetCachedTraceModel( mdl->traceModelIndex );
	}
}

// WP-CQ1: swept world/local OBB slab culling helpers.
// Matrix convention verified against neo/idlib/math/Matrix.h:547-660, Bounds.cpp:271-287,
// and neo/cm/CollisionModel_translate.cpp:896,907,997-1035:
//   - idMat3 stores basis vectors in mat[0..2]; v * M == M * v == v.x*M[0] + v.y*M[1] + v.z*M[2].
//   - (A * B)[i] = A[i] * B, so (v * A) * B == v * (A * B).
//   - CM inverse transform for orthonormal modelAxis: invModelAxis = modelAxis.Transpose(),
//     v_local = (v_world - modelOrigin) * invModelAxis, R_local = trmAxis * invModelAxis.
//   - Projected half-extent along target axis j: sum_k |R[k][j]| * e[k].
static const float CLIP_CULL_MAX_COORD = 131072.0f;

enum clipCullStage_t
{
	CLIP_CULL_NONE = 0,
	CLIP_CULL_WORLD_RENDER = 1,
	CLIP_CULL_WORLD_AABB = 2,
	CLIP_CULL_LOCAL_OBB = 3
};

static const char* Clip_CullStageName( const clipCullStage_t stage )
{
	switch( stage )
	{
		case CLIP_CULL_WORLD_RENDER:
			return "world_render_aabb";
		case CLIP_CULL_WORLD_AABB:
			return "world_aabb";
		case CLIP_CULL_LOCAL_OBB:
			return "local_obb";
		default:
			return "none";
	}
}

typedef struct clipCullQuery_s
{
	bool		valid;				// false -> bypass all fast culls
	bool		isPoint;			// true for point trace or degenerate zero-size trm
	bool		trmRotated;			// true if !isPoint && trmAxis.IsRotated()
	idVec3		start;				// raw query start (used by render-model Stage 1)
	idVec3		dir;				// end - start
	float		radius;				// render-model trace sphere radius
	idVec3		p0;					// world center of trm at t=0 (= start + c * trmAxis)
	idVec3		e;					// local half-extents of 1e-3f-expanded trmBounds
	idVec3		wExt;				// world half-extents of (trmAxis, e) + 1e-3f
	idMat3		trmAxis;			// query trmAxis
} clipCullQuery_t;

static ID_INLINE bool Clip_IsFiniteCoord( const float v )
{
	return std::isfinite( v ) && idMath::Fabs( v ) < CLIP_CULL_MAX_COORD;
}

static ID_INLINE bool Clip_IsFiniteVec3( const idVec3& v )
{
	return Clip_IsFiniteCoord( v.x ) && Clip_IsFiniteCoord( v.y ) && Clip_IsFiniteCoord( v.z );
}

static ID_INLINE bool Clip_IsFiniteBounds( const idBounds& b )
{
	return Clip_IsFiniteVec3( b[0] ) && Clip_IsFiniteVec3( b[1] ) &&
		   b[0][0] <= b[1][0] && b[0][1] <= b[1][1] && b[0][2] <= b[1][2];
}

static const float CLIP_AXIS_ORTHO_EPS = 1e-4f;

static ID_INLINE bool Clip_IsAxisOrthonormal( const idMat3& axis )
{
	for( int k = 0; k < 3; k++ )
	{
		if( !std::isfinite( axis[k].x ) || !std::isfinite( axis[k].y ) || !std::isfinite( axis[k].z ) )
		{
			return false;
		}
		if( idMath::Fabs( axis[k].LengthSqr() - 1.0f ) > CLIP_AXIS_ORTHO_EPS )
		{
			return false;
		}
	}
	if( idMath::Fabs( axis[0] * axis[1] ) > CLIP_AXIS_ORTHO_EPS ||
		idMath::Fabs( axis[0] * axis[2] ) > CLIP_AXIS_ORTHO_EPS ||
		idMath::Fabs( axis[1] * axis[2] ) > CLIP_AXIS_ORTHO_EPS )
	{
		return false;
	}
	return true;
}

// IEEE-754 NaN-safe swept slab test on t in [0, tLimit] against [boxMin, boxMax].
// Any NaN or grazing intersection within SLAB_EPS conservatively returns true (never false-culls).
static ID_INLINE bool Clip_SweptSlabIntersectsAABB(
	const idVec3& p0,
	const idVec3& dir,
	const idVec3& boxMin,
	const idVec3& boxMax,
	const float tLimit )
{
	static const float SLAB_EPS = 1e-5f;
	float tMin = -SLAB_EPS;
	float tMax = tLimit + SLAB_EPS;

	for( int i = 0; i < 3; i++ )
	{
		const float d = dir[i];
		const float o = p0[i];
		const float bMin = boxMin[i];
		const float bMax = boxMax[i];

		if( idMath::Fabs( d ) <= 1e-20f )
		{
			const float o1 = o + d * tLimit;
			const float segMin = ( o < o1 ) ? o : o1;
			const float segMax = ( o > o1 ) ? o : o1;
			if( segMax < bMin || segMin > bMax )
			{
				return false;
			}
			continue;
		}

		const float invD = 1.0f / d;
		float t0 = ( bMin - o ) * invD;
		float t1 = ( bMax - o ) * invD;
		if( t0 > t1 )
		{
			const float tmp = t0;
			t0 = t1;
			t1 = tmp;
		}

		if( t0 > tMin )
		{
			tMin = t0;
		}
		if( t1 < tMax )
		{
			tMax = t1;
		}

		if( tMin > tMax + SLAB_EPS )
		{
			return false;
		}
	}

	return true;
}

static void Clip_InitCullQuery(
	clipCullQuery_t& q,
	const idVec3& start,
	const idVec3& end,
	const idTraceModel* trm,
	const idBounds* cachedExpandedBounds,
	const idMat3& trmAxis,
	const float radius )
{
	q.valid = false;
	q.isPoint = true;
	q.trmRotated = false;
	q.start = start;
	q.dir = end - start;
	q.radius = radius;
	q.p0 = start;
	q.e.Set( CLIP_TRM_BOUNDS_EXPAND, CLIP_TRM_BOUNDS_EXPAND, CLIP_TRM_BOUNDS_EXPAND );
	q.wExt.Set( CLIP_TRM_BOUNDS_EXPAND + 1e-3f, CLIP_TRM_BOUNDS_EXPAND + 1e-3f, CLIP_TRM_BOUNDS_EXPAND + 1e-3f );
	q.trmAxis = mat3_identity;

	// Guard 1: finite world coordinate guard (< 131072.0f) on start, end, dir, radius
	if( !Clip_IsFiniteVec3( start ) || !Clip_IsFiniteVec3( end ) ||
		!std::isfinite( q.dir.x ) || !std::isfinite( q.dir.y ) || !std::isfinite( q.dir.z ) ||
		!std::isfinite( radius ) || radius < 0.0f || radius >= CLIP_CULL_MAX_COORD )
	{
		return;
	}

	if( trm != NULL )
	{
		// Match CollisionModel_translate.cpp:902 degenerate zero-size point-trace branch
		const bool degenerateZero = ( trm->bounds[1][0] - trm->bounds[0][0] <= 0.0f &&
									  trm->bounds[1][1] - trm->bounds[0][1] <= 0.0f &&
									  trm->bounds[1][2] - trm->bounds[0][2] <= 0.0f );
		if( !degenerateZero )
		{
			if( trm->numVerts <= 0 || !Clip_IsFiniteBounds( trm->bounds ) )
			{
				return;
			}
			const bool trmRotated = trmAxis.IsRotated();
			if( trmRotated && !Clip_IsAxisOrthonormal( trmAxis ) )
			{
				return;
			}

			const idBounds trmBounds = ( cachedExpandedBounds != NULL )
				? *cachedExpandedBounds
				: Clip_ExpandTraceModelBounds( *trm );
			if( !Clip_IsFiniteBounds( trmBounds ) )
			{
				return;
			}

			const idVec3 c = ( trmBounds[0] + trmBounds[1] ) * 0.5f;
			const idVec3 e = ( trmBounds[1] - trmBounds[0] ) * 0.5f;
			const idVec3 cWorld = trmRotated ? ( c * trmAxis ) : c;
			const idVec3 p0 = start + cWorld;
			const idVec3 p1 = end + cWorld;
			if( !Clip_IsFiniteVec3( p0 ) || !Clip_IsFiniteVec3( p1 ) )
			{
				return;
			}

			idVec3 wExt;
			if( trmRotated )
			{
				for( int j = 0; j < 3; j++ )
				{
					wExt[j] = idMath::Fabs( trmAxis[0][j] ) * e[0] +
							  idMath::Fabs( trmAxis[1][j] ) * e[1] +
							  idMath::Fabs( trmAxis[2][j] ) * e[2] + 1e-3f;
				}
			}
			else
			{
				wExt[0] = e[0] + 1e-3f;
				wExt[1] = e[1] + 1e-3f;
				wExt[2] = e[2] + 1e-3f;
			}

			q.isPoint = false;
			q.trmRotated = trmRotated;
			q.p0 = p0;
			q.e = e;
			q.wExt = wExt;
			q.trmAxis = trmAxis;
		}
		else if( trm->bounds[0][0] > trm->bounds[1][0] ||
				 trm->bounds[0][1] > trm->bounds[1][1] ||
				 trm->bounds[0][2] > trm->bounds[1][2] )
		{
			return;
		}
	}

	q.valid = true;
}

static clipCullStage_t Clip_ShouldCullCandidate(
	const clipCullQuery_t& q,
	const idClipModel* touch,
	const bool touchHasCollisionModel )
{
	if( !q.valid )
	{
		return CLIP_CULL_NONE;
	}

	const idBounds& absBounds = touch->GetAbsBounds();
	if( !Clip_IsFiniteBounds( absBounds ) )
	{
		return CLIP_CULL_NONE;
	}

	// Render-model candidate: run ONLY Stage 1 world-space slab test against touch->absBounds
	// matching TraceRenderModel's touch->absBounds.Expand( radius ).LineIntersection( start, end ).
	// 0.125f safety slack covers > 8 float32 ULPs even near the 131072 world coordinate boundary.
	if( touch->IsRenderModel() )
	{
		const float rMargin = q.radius + 0.125f;
		const idVec3 bMin( absBounds[0].x - rMargin, absBounds[0].y - rMargin, absBounds[0].z - rMargin );
		const idVec3 bMax( absBounds[1].x + rMargin, absBounds[1].y + rMargin, absBounds[1].z + rMargin );
		if( !Clip_SweptSlabIntersectsAABB( q.start, q.dir, bMin, bMax, 1.0f ) )
		{
			return CLIP_CULL_WORLD_RENDER;
		}
		return CLIP_CULL_NONE;
	}

	// Guard: a clip model with neither a loaded CM nor a trace model falls back to world handle 0 in Handle().
	if( !touchHasCollisionModel )
	{
		return CLIP_CULL_NONE;
	}

	const idVec3& touchOrigin = touch->GetOrigin();
	const idBounds& touchBounds = touch->GetBounds();
	if( !Clip_IsFiniteVec3( touchOrigin ) || !Clip_IsFiniteBounds( touchBounds ) )
	{
		return CLIP_CULL_NONE;
	}

	const idMat3& touchAxis = touch->GetAxis();
	const bool touchRotated = touchAxis.IsRotated();

	// Contract 5.1 non-orthonormal touch->axis guard:
	// Scaled idStaticEntity packs scale into touch->axis while CollisionModel_translate.cpp:896 uses Transpose(),
	// inverting scale (e.g. a 0.5x entity collides at 2.0x in CM, larger than absBounds).
	// Bypass BOTH Stage 1 and Stage 2 whenever touch->axis is non-orthonormal.
	if( touchRotated && !Clip_IsAxisOrthonormal( touchAxis ) )
	{
		return CLIP_CULL_NONE;
	}

	// Stage 1: World-space swept AABB slab test on [0, 1.0f] for UNROTATED candidates only.
	// Full [0, 1.0f] range is required because Clip passes full (start, end) to CM::Translation and shallow-angle
	// CM_CLIP_EPSILON backup can yield trace.fraction < results.fraction from a polygon entered at t > results.fraction.
	// Rotated candidates skip Stage 1 and go straight to Stage 2 (candidate local-space OBB), avoiding both
	// forward-vs-Transpose divergence on offset near-unit axes and world-AABB non-conservatism on Motion's
	// rotation-inflated gathers (where CM prefilters in candidate local axes).
	if( !touchRotated )
	{
		const idVec3 p1 = q.p0 + q.dir;
		const float maxWorldCoord = Max(
			Max( Max( idMath::Fabs( q.p0.x ), idMath::Fabs( q.p0.y ) ), Max( idMath::Fabs( q.p0.z ), idMath::Fabs( p1.x ) ) ),
			Max( Max( idMath::Fabs( p1.y ), idMath::Fabs( p1.z ) ),
				 Max( Max( idMath::Fabs( absBounds[0].x ), idMath::Fabs( absBounds[1].x ) ),
					  Max( Max( idMath::Fabs( absBounds[0].y ), idMath::Fabs( absBounds[1].y ) ),
						   Max( idMath::Fabs( absBounds[0].z ), idMath::Fabs( absBounds[1].z ) ) ) ) ) );
		const float worldSlack = Max( 2e-3f, 2e-6f * maxWorldCoord );
		const idVec3 wPad( q.wExt.x + worldSlack, q.wExt.y + worldSlack, q.wExt.z + worldSlack );
		const idVec3 wMin = absBounds[0] - wPad;
		const idVec3 wMax = absBounds[1] + wPad;
		if( !Clip_SweptSlabIntersectsAABB( q.p0, q.dir, wMin, wMax, 1.0f ) )
		{
			return CLIP_CULL_WORLD_AABB;
		}
		return CLIP_CULL_NONE;
	}

	// Stage 2: Candidate local-space OBB slab test (touch->axis is rotated & orthonormal).
	const idMat3 invModelAxis = touchAxis.Transpose();
	const idVec3 lp0 = ( q.p0 - touchOrigin ) * invModelAxis;
	const idVec3 ldir = q.dir * invModelAxis;
	if( !std::isfinite( lp0.x ) || !std::isfinite( lp0.y ) || !std::isfinite( lp0.z ) ||
		!std::isfinite( ldir.x ) || !std::isfinite( ldir.y ) || !std::isfinite( ldir.z ) )
	{
		return CLIP_CULL_NONE;
	}

	const idVec3 lp1 = lp0 + ldir;
	const float maxLocalCoord = Max(
		Max( Max( idMath::Fabs( lp0.x ), idMath::Fabs( lp0.y ) ), Max( idMath::Fabs( lp0.z ), idMath::Fabs( lp1.x ) ) ),
		Max( Max( idMath::Fabs( lp1.y ), idMath::Fabs( lp1.z ) ),
			 Max( Max( idMath::Fabs( touchBounds[0].x ), idMath::Fabs( touchBounds[1].x ) ),
				  Max( Max( idMath::Fabs( touchBounds[0].y ), idMath::Fabs( touchBounds[1].y ) ),
					   Max( idMath::Fabs( touchBounds[0].z ), idMath::Fabs( touchBounds[1].z ) ) ) ) ) );
	const float floatSlack = Max( 2e-3f, 2e-6f * maxLocalCoord );

	idVec3 lExt;
	if( q.isPoint )
	{
		const float pointPad = CM_BOX_EPSILON + floatSlack;
		lExt.Set( pointPad, pointPad, pointPad );
	}
	else
	{
		const idMat3 rLocal = q.trmRotated ? ( q.trmAxis * invModelAxis ) : invModelAxis;
		for( int j = 0; j < 3; j++ )
		{
			lExt[j] = idMath::Fabs( rLocal[0][j] ) * q.e[0] +
					  idMath::Fabs( rLocal[1][j] ) * q.e[1] +
					  idMath::Fabs( rLocal[2][j] ) * q.e[2] + CM_BOX_EPSILON + floatSlack;
		}
	}

	const idVec3 lMin = touchBounds[0] - lExt;
	const idVec3 lMax = touchBounds[1] + lExt;
	if( !Clip_SweptSlabIntersectsAABB( lp0, ldir, lMin, lMax, 1.0f ) )
	{
		return CLIP_CULL_LOCAL_OBB;
	}

	return CLIP_CULL_NONE;
}

static void Clip_LogCullViolation(
	const clipCullStage_t cullStage,
	const idClipModel* touch,
	const float verifyFraction,
	const float bestFraction,
	const idVec3& start,
	const idVec3& end )
{
	clipCensus.cullViolation++;
	if( clipCensus.cullViolation <= 16 )
	{
		const char* entName = ( touch->GetEntity() != NULL ) ? touch->GetEntity()->GetName() : "<null>";
		gameLocal.Warning(
			"g_clipCullVerify: violation #%llu stage=%s entity='%s' id=%d render=%d frac=%.6f best=%.6f start=(%.2f %.2f %.2f) end=(%.2f %.2f %.2f)",
			( unsigned long long )clipCensus.cullViolation,
			Clip_CullStageName( cullStage ),
			entName,
			touch->GetId(),
			touch->IsRenderModel() ? 1 : 0,
			verifyFraction,
			bestFraction,
			start.x, start.y, start.z,
			end.x, end.y, end.z );
	}
}

/*
============
idClip::TestCandidateTranslation

  WP-CQ1: single-evaluation candidate cull + narrowphase + verify helper shared by
  TranslationWithTrm, TranslationEntities, and Motion. Returns true if results.fraction == 0.0f.
============
*/
bool idClip::TestCandidateTranslation(
	trace_t& results,
	const idVec3& start,
	const idVec3& end,
	const idTraceModel* trm,
	const idMat3& trmAxis,
	const float radius,
	int contentMask,
	idClipModel* touch,
	const struct clipCullQuery_s* cullQuery,
	bool cullEnabled,
	bool verifyEnabled,
	unsigned int* trmQueries )
{
	if( cullQuery != NULL && ( cullEnabled || verifyEnabled ) )
	{
		const bool touchHasCM = touch->collisionModelLoaded || ( touch->traceModelIndex != -1 );
		const clipCullStage_t cullStage = Clip_ShouldCullCandidate( *cullQuery, touch, touchHasCM );

		if( cullStage != CLIP_CULL_NONE )
		{
			if( !verifyEnabled )
			{
				if( profileLevel > 0 )
				{
					clipCensus.cullActiveCulled++;
				}
				return false;
			}

			if( cullEnabled )
			{
				trace_t verifyTrace;
				if( touch->renderModelHandle != -1 )
				{
					verifyTrace.fraction = 1.0f;
					if( touch->absBounds.Expand( radius ).LineIntersection( start, end ) )
					{
						modelTrace_t modelTrace;
						if( gameRenderWorld->ModelTrace( modelTrace, touch->renderModelHandle, start, end, radius ) )
						{
							verifyTrace.fraction = modelTrace.fraction;
						}
					}
				}
				else
				{
					collisionModelManager->Translation( &verifyTrace, start, end, trm, trmAxis, contentMask,
														touch->Handle(), touch->origin, touch->axis );
				}

				if( profileLevel > 1 && queryDepth <= CLIP_CENSUS_DEPTH )
				{
					clipCensusFrames[queryDepth - 1].lap = ClipCensus_Ticks();
				}

				if( verifyTrace.fraction < 1.0f )
				{
					Clip_LogCullViolation( cullStage, touch, verifyTrace.fraction, results.fraction, start, end );
				}
				else
				{
					clipCensus.cullActiveCulled++;
				}
				return false;
			}

			// Dry-run verify (!cullEnabled && verifyEnabled): run narrowphase normally and preserve gameplay.
			if( trmQueries != NULL && touch->traceModelIndex != -1 )
			{
				( *trmQueries )++;
			}

			trace_t trace;
			int hitId = touch->id;
			if( touch->renderModelHandle != -1 )
			{
				idClip::numRenderModelTraces++;
				mapStats.numRenderModelTraces++;
				TraceRenderModel( trace, start, end, radius, trmAxis, touch, hitId );
			}
			else
			{
				idClip::numTranslations++;
				mapStats.numTranslations++;
				collisionModelManager->Translation( &trace, start, end, trm, trmAxis, contentMask,
													touch->Handle(), touch->origin, touch->axis );
				CountModel( touch, trm, trace.fraction < 1.0f );	//puncho - WP-U0
			}

			if( trace.fraction < 1.0f )
			{
				Clip_LogCullViolation( cullStage, touch, trace.fraction, results.fraction, start, end );
			}
			else
			{
				clipCensus.cullDryCulled++;
			}

			if( trace.fraction < results.fraction )
			{
				results = trace;
				results.c.entityNum = touch->entity->entityNumber;
				results.c.id = hitId;
				if( results.fraction == 0.0f )
				{
					return true;
				}
			}
			return false;
		}

		if( profileLevel > 0 || verifyEnabled )
		{
			clipCensus.cullPassed++;
		}
	}

	if( trmQueries != NULL && touch->traceModelIndex != -1 )
	{
		( *trmQueries )++;
	}

	trace_t trace;
	int hitId = touch->id;
	if( touch->renderModelHandle != -1 )
	{
		idClip::numRenderModelTraces++;
		mapStats.numRenderModelTraces++;
		TraceRenderModel( trace, start, end, radius, trmAxis, touch, hitId );
	}
	else
	{
		idClip::numTranslations++;
		mapStats.numTranslations++;
		collisionModelManager->Translation( &trace, start, end, trm, trmAxis, contentMask,
											touch->Handle(), touch->origin, touch->axis );
		CountModel( touch, trm, trace.fraction < 1.0f );	//puncho - WP-U0
	}

	if( trace.fraction < results.fraction )
	{
		results = trace;
		results.c.entityNum = touch->entity->entityNumber;
		results.c.id = hitId;
		if( results.fraction == 0.0f )
		{
			return true;
		}
	}
	return false;
}

/*
============
idClip::TestCandidateTranslationWithContext
============
*/
bool idClip::TestCandidateTranslationWithContext(
	clipQueryContext_t& ctx,
	trace_t& results,
	const idVec3& start,
	const idVec3& end,
	const idTraceModel* trm,
	const idMat3& trmAxis,
	const float radius,
	int contentMask,
	const idClipModel* touch,
	const struct clipCullQuery_s* cullQuery,
	bool cullEnabled,
	uint64* trmQueries ) const
{
	if( cullQuery != NULL && cullEnabled )
	{
		const bool touchHasCM = touch->collisionModelLoaded || ( touch->traceModelIndex != -1 );
		if( Clip_ShouldCullCandidate( *cullQuery, touch, touchHasCM ) != CLIP_CULL_NONE )
		{
			return false;
		}
	}

	if( trmQueries != NULL && touch->traceModelIndex != -1 )
	{
		( *trmQueries )++;
	}

	trace_t trace;
	int hitId = touch->id;
	if( touch->renderModelHandle != -1 )
	{
		ctx.renderModelTraces++;
		TraceRenderModelWithContext( ctx, trace, start, end, radius, trmAxis, touch, hitId );
		if( ctx.deferredRenderTrace )
		{
			return true;
		}
	}
	else
	{
		ctx.translations++;
		collisionModelManager->TranslationWithContext( ctx.cmCtx, &trace, start, end, trm, trmAxis, contentMask,
													   touch->Handle( ctx.cmCtx ), touch->origin, touch->axis );
	}

	if( trace.fraction < results.fraction )
	{
		results = trace;
		results.c.entityNum = touch->entity->entityNumber;
		results.c.id = hitId;
		if( results.fraction == 0.0f )
		{
			return true;
		}
	}
	return false;
}

/*
============
idClip::TestHugeTranslation
============
*/
ID_INLINE bool TestHugeTranslation( trace_t& results, const idClipModel* mdl, const idTraceModel* trm, const idVec3& start, const idVec3& end, const idMat3& trmAxis )
{
	if( ( mdl != NULL || trm != NULL ) && ( end - start ).LengthSqr() > Square( CM_MAX_TRACE_DIST ) )
	{
#ifndef CTF
		// May be important: This occurs in CTF when a player connects and spawns
		// in the PVS of a player that has a flag that is spawning the idMoveableItem
		// "nuggets".  The error seems benign and the assert was getting in the way
		// of testing.
		assert( 0 );
#endif

		results.fraction = 0.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		memset( &results.c, 0, sizeof( results.c ) );
		results.c.point = start;

		if( mdl != NULL )
		{
			if( mdl->GetEntity() )
			{
				gameLocal.Printf( "huge translation for clip model %d on entity %d '%s'\n", mdl->GetId(), mdl->GetEntity()->entityNumber, mdl->GetEntity()->GetName() );
			}
			else
			{
				gameLocal.Printf( "huge translation for clip model %d\n", mdl->GetId() );
			}
		}
		else
		{
			gameLocal.Printf( "huge translation for stack trace model\n" );
		}
		return true;
	}
	return false;
}

/*
============
idClip::TranslationEntities
============
*/
void idClip::TranslationEntities( trace_t& results, const idVec3& start, const idVec3& end,
								  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_TRANSLATION_ENTITIES );
	int i, num;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	float radius;
	const idTraceModel* trm;

	if( TestHugeTranslation( results, mdl, NULL, start, end, trmAxis ) )
	{
		EndQuery( queryStart );
		return;
	}

	trm = TraceModelForClipModel( mdl );

	results.fraction = 1.0f;
	results.endpos = end;
	results.endAxis = trmAxis;

	if( !trm )
	{
		traceBounds.FromPointTranslation( start, end - start );
		radius = 0.0f;
	}
	else
	{
		traceBounds.FromBoundsTranslation( trm->bounds, start, trmAxis, end - start );
		radius = trm->bounds.GetRadius();
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	const int maxGather = GetMaxGatherClipModels();
	idScratchScope scratch( "idClip::TranslationEntities" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );
	scratch.Trim( clipModelList, num );
	//puncho end

	const bool cullEnabled = ( g_clipCull.GetInteger() != 0 );
	const bool verifyEnabled = g_clipCullVerify.GetBool();
	clipCullQuery_t cullQuery;
	const clipCullQuery_t* cullQueryPtr = NULL;
	if( ( cullEnabled || verifyEnabled ) && num > 0 )
	{
		const idBounds* cachedExpandedBounds = ( mdl != NULL && mdl->IsTraceModel() )
			? &idClipModel::GetTraceModelEntry( mdl->traceModelIndex )->expandedBounds
			: NULL;
		Clip_InitCullQuery( cullQuery, start, end, trm, cachedExpandedBounds, trmAxis, radius );
		cullQueryPtr = &cullQuery;
	}

	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		if( TestCandidateTranslation( results, start, end, trm, trmAxis, radius, contentMask, touch, cullQueryPtr, cullEnabled, verifyEnabled, NULL ) )
		{
			break;
		}
	}
	EndQuery( queryStart );
}

/*
============
idClip::TranslationWithTrm

  WP-CQ1: shared translation path for both cached idClipModel queries and stack-local idTraceModel
  queries (TraceBounds), avoiding temporaryClipModel mutation and traceModelCache growth.
============
*/
bool idClip::TranslationWithTrm( trace_t& results, const idVec3& start, const idVec3& end,
								 const idClipModel* mdl, const idTraceModel* trm, const idMat3& trmAxis,
								 int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_TRANSLATION );
	int i, num;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	float radius;

	if( TestHugeTranslation( results, mdl, trm, start, end, trmAxis ) )
	{
		EndQuery( queryStart );
		return true;
	}

	if( mdl != NULL && trm == NULL )
	{
		trm = TraceModelForClipModel( mdl );
	}

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// test world
		idClip::numTranslations++;
		mapStats.numTranslations++;
		collisionModelManager->Translation( &results, start, end, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, results.fraction < 1.0f );	//puncho - WP-U0
		results.c.entityNum = results.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
		if( results.fraction == 0.0f )
		{
			EndQuery( queryStart );
			return true;		// blocked immediately by the world
		}
	}
	else
	{
		memset( &results, 0, sizeof( results ) );
		results.fraction = 1.0f;
		results.endpos = end;
		results.endAxis = trmAxis;
	}

	if( !trm )
	{
		traceBounds.FromPointTranslation( start, results.endpos - start );
		radius = 0.0f;
	}
	else
	{
		traceBounds.FromBoundsTranslation( trm->bounds, start, trmAxis, results.endpos - start );
		radius = trm->bounds.GetRadius();
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	const int maxGather = GetMaxGatherClipModels();
	idScratchScope scratch( "idClip::Translation" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );
	scratch.Trim( clipModelList, num );
	//puncho end

	const bool cullEnabled = ( g_clipCull.GetInteger() != 0 );
	const bool verifyEnabled = g_clipCullVerify.GetBool();
	clipCullQuery_t cullQuery;
	const clipCullQuery_t* cullQueryPtr = NULL;
	if( ( cullEnabled || verifyEnabled ) && num > 0 )
	{
		const idBounds* cachedExpandedBounds = ( mdl != NULL && mdl->IsTraceModel() )
			? &idClipModel::GetTraceModelEntry( mdl->traceModelIndex )->expandedBounds
			: NULL;
		Clip_InitCullQuery( cullQuery, start, end, trm, cachedExpandedBounds, trmAxis, radius );
		cullQueryPtr = &cullQuery;
	}

	unsigned int trmQueries = 0;		//puncho - ai-harness: counted in a local, added once after the loop (00-PLAN.md §2.2)
	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		if( TestCandidateTranslation( results, start, end, trm, trmAxis, radius, contentMask, touch, cullQueryPtr, cullEnabled, verifyEnabled, &trmQueries ) )
		{
			break;
		}
	}
	numTrmQueries += trmQueries;
	mapStats.numTrmQueries += trmQueries;	//puncho - ai-harness

	EndQuery( queryStart );
	return ( results.fraction < 1.0f );
}

/*
============
idClip::Translation
============
*/
bool idClip::Translation( trace_t& results, const idVec3& start, const idVec3& end,
						  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	return TranslationWithTrm( results, start, end, mdl, ( mdl != NULL ) ? mdl->GetTraceModel() : NULL, trmAxis, contentMask, passEntity );
}

/*
============
idClip::TraceBounds
============
*/
bool idClip::TraceBounds( trace_t& results, const idVec3& start, const idVec3& end, const idBounds& bounds,
						  int contentMask, const idEntity* passEntity )
{
	const idTraceModel trm( bounds );
	return TranslationWithTrm( results, start, end, NULL, &trm, mat3_identity, contentMask, passEntity );
}

/*
============
idClip::TranslationWithTrmWithContext
============
*/
bool idClip::TranslationWithTrmWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
											const idClipModel* mdl, const idTraceModel* trm, const idMat3& trmAxis,
											int contentMask, const idEntity* passEntity ) const
{
	ctx.deferredRenderTrace = false;

	if( ( mdl != NULL || trm != NULL ) && ( end - start ).LengthSqr() > Square( CM_MAX_TRACE_DIST ) )
	{
		if( !ctx.parallelWorker )
		{
			return TestHugeTranslation( results, mdl, trm, start, end, trmAxis );
		}
		results.fraction = 0.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		memset( &results.c, 0, sizeof( results.c ) );
		results.c.point = start;
		return true;
	}

	if( mdl != NULL && trm == NULL )
	{
		if( mdl->IsTraceModel() )
		{
			trm = idClipModel::GetCachedTraceModel( mdl->traceModelIndex );
		}
		else if( !ctx.parallelWorker )
		{
			trm = TraceModelForClipModel( mdl );
		}
		else
		{
			ctx.invalidMoverErrors++;
			memset( &results, 0, sizeof( results ) );
			results.fraction = 1.0f;
			results.endpos = start;
			results.endAxis = trmAxis;
			return false;
		}
	}

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		ctx.translations++;
		collisionModelManager->TranslationWithContext( ctx.cmCtx, &results, start, end, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		results.c.entityNum = results.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
		if( results.fraction == 0.0f )
		{
			return true;
		}
	}
	else
	{
		memset( &results, 0, sizeof( results ) );
		results.fraction = 1.0f;
		results.endpos = end;
		results.endAxis = trmAxis;
	}

	idBounds traceBounds;
	float radius;
	if( !trm )
	{
		traceBounds.FromPointTranslation( start, results.endpos - start );
		radius = 0.0f;
	}
	else
	{
		traceBounds.FromBoundsTranslation( trm->bounds, start, trmAxis, results.endpos - start );
		radius = trm->bounds.GetRadius();
	}

	const int maxGather = Max( GetMaxGatherClipModels(), ( int )GetMaxTouchSlot() + 1 );
	Clip_EnsureContextGatherBuf( ctx, maxGather );
	idClipModel** clipModelList = ctx.gatherBuf;
	const int num = GetTraceClipModelsWithContext( ctx, traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );

	const bool cullEnabled = ( g_clipCull.GetInteger() != 0 );
	clipCullQuery_t cullQuery;
	const clipCullQuery_t* cullQueryPtr = NULL;
	if( cullEnabled && num > 0 )
	{
		const idBounds* cachedExpandedBounds = ( mdl != NULL && mdl->IsTraceModel() )
			? &idClipModel::GetTraceModelEntry( mdl->traceModelIndex )->expandedBounds
			: NULL;
		Clip_InitCullQuery( cullQuery, start, end, trm, cachedExpandedBounds, trmAxis, radius );
		cullQueryPtr = &cullQuery;
	}

	uint64 trmQueries = 0;
	for( int i = 0; i < num; i++ )
	{
		const idClipModel* const touch = clipModelList[i];
		if( !touch )
		{
			continue;
		}
		if( TestCandidateTranslationWithContext( ctx, results, start, end, trm, trmAxis, radius, contentMask, touch, cullQueryPtr, cullEnabled, &trmQueries ) )
		{
			break;
		}
	}
	ctx.trmQueries += trmQueries;

	if( ctx.deferredRenderTrace )
	{
		memset( &results, 0, sizeof( results ) );
		results.fraction = 1.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		return false;
	}

	return ( results.fraction < 1.0f );
}

/*
============
idClip::TranslationWithContext
============
*/
bool idClip::TranslationWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
									 const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity ) const
{
	return TranslationWithTrmWithContext( ctx, results, start, end, mdl, ( mdl != NULL ) ? mdl->GetTraceModel() : NULL, trmAxis, contentMask, passEntity );
}

/*
============
idClip::TracePointWithContext
============
*/
bool idClip::TracePointWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
									int contentMask, const idEntity* passEntity ) const
{
	return TranslationWithTrmWithContext( ctx, results, start, end, NULL, NULL, mat3_identity, contentMask, passEntity );
}

/*
============
idClip::TraceBoundsWithContext
============
*/
bool idClip::TraceBoundsWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
									 const idBounds& bounds, int contentMask, const idEntity* passEntity ) const
{
	const idTraceModel trm( bounds );
	return TranslationWithTrmWithContext( ctx, results, start, end, NULL, &trm, mat3_identity, contentMask, passEntity );
}

/*
============
idClip::RotationWithContext
============
*/
bool idClip::RotationWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idRotation& rotation,
								  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity ) const
{
	ctx.deferredRenderTrace = false;

	const idTraceModel* trm = NULL;
	if( mdl != NULL )
	{
		if( mdl->IsTraceModel() )
		{
			trm = idClipModel::GetCachedTraceModel( mdl->traceModelIndex );
		}
		else if( !ctx.parallelWorker )
		{
			trm = TraceModelForClipModel( mdl );
		}
		else
		{
			ctx.invalidMoverErrors++;
			memset( &results, 0, sizeof( results ) );
			results.fraction = 1.0f;
			results.endpos = start;
			results.endAxis = trmAxis * rotation.ToMat3();
			return false;
		}
	}

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		ctx.rotations++;
		collisionModelManager->RotationWithContext( ctx.cmCtx, &results, start, rotation, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		results.c.entityNum = results.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
		if( results.fraction == 0.0f )
		{
			return true;
		}
	}
	else
	{
		memset( &results, 0, sizeof( results ) );
		results.fraction = 1.0f;
		results.endpos = start;
		results.endAxis = trmAxis * rotation.ToMat3();
	}

	idBounds traceBounds;
	if( !trm )
	{
		traceBounds.FromPointRotation( start, rotation );
	}
	else
	{
		traceBounds.FromBoundsRotation( trm->bounds, start, trmAxis, rotation );
	}

	const int maxGather = Max( GetMaxGatherClipModels(), ( int )GetMaxTouchSlot() + 1 );
	Clip_EnsureContextGatherBuf( ctx, maxGather );
	idClipModel** clipModelList = ctx.gatherBuf;
	const int num = GetTraceClipModelsWithContext( ctx, traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );

	trace_t trace;
	uint64 trmQueries = 0;
	for( int i = 0; i < num; i++ )
	{
		const idClipModel* const touch = clipModelList[i];
		if( !touch )
		{
			continue;
		}

		if( touch->traceModelIndex != -1 )
		{
			trmQueries++;
		}

		if( touch->renderModelHandle != -1 )
		{
			continue;
		}

		ctx.rotations++;
		collisionModelManager->RotationWithContext( ctx.cmCtx, &trace, start, rotation, trm, trmAxis, contentMask,
													touch->Handle( ctx.cmCtx ), touch->origin, touch->axis );

		if( trace.fraction < results.fraction )
		{
			results = trace;
			results.c.entityNum = touch->entity->entityNumber;
			results.c.id = touch->id;
			if( results.fraction == 0.0f )
			{
				break;
			}
		}
	}
	ctx.trmQueries += trmQueries;

	return ( results.fraction < 1.0f );
}

/*
============
idClip::MotionWithContext
============
*/
bool idClip::MotionWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
								const idRotation& rotation, const idClipModel* mdl, const idMat3& trmAxis,
								int contentMask, const idEntity* passEntity ) const
{
	ctx.deferredRenderTrace = false;
	ctx.motions++;

	assert( rotation.GetOrigin() == start );

	if( mdl != NULL && ( end - start ).LengthSqr() > Square( CM_MAX_TRACE_DIST ) )
	{
		if( !ctx.parallelWorker )
		{
			return TestHugeTranslation( results, mdl, NULL, start, end, trmAxis );
		}
		results.fraction = 0.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		memset( &results.c, 0, sizeof( results.c ) );
		results.c.point = start;
		return true;
	}

	if( mdl != NULL && rotation.GetAngle() != 0.0f && rotation.GetVec() != vec3_origin )
	{
		if( start == end )
		{
			return RotationWithContext( ctx, results, start, rotation, mdl, trmAxis, contentMask, passEntity );
		}
	}
	else if( start != end )
	{
		return TranslationWithContext( ctx, results, start, end, mdl, trmAxis, contentMask, passEntity );
	}
	else
	{
		results.fraction = 1.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		return false;
	}

	const idTraceModel* trm = NULL;
	if( mdl->IsTraceModel() )
	{
		trm = idClipModel::GetCachedTraceModel( mdl->traceModelIndex );
	}
	else if( !ctx.parallelWorker )
	{
		trm = TraceModelForClipModel( mdl );
	}
	else
	{
		ctx.invalidMoverErrors++;
		memset( &results, 0, sizeof( results ) );
		results.fraction = 1.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		return false;
	}

	const float radius = trm->bounds.GetRadius();
	const int maxGather = Max( GetMaxGatherClipModels(), ( int )GetMaxTouchSlot() + 1 );
	Clip_EnsureContextGatherBuf( ctx, maxGather );
	idClipModel** clipModelList = ctx.gatherBuf;

	trace_t translationalTrace;
	trace_t rotationalTrace;
	trace_t trace;
	memset( &translationalTrace, 0, sizeof( translationalTrace ) );
	memset( &rotationalTrace, 0, sizeof( rotationalTrace ) );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		ctx.translations++;
		collisionModelManager->TranslationWithContext( ctx.cmCtx, &translationalTrace, start, end, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		translationalTrace.c.entityNum = translationalTrace.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
	}
	else
	{
		translationalTrace.fraction = 1.0f;
		translationalTrace.endpos = end;
		translationalTrace.endAxis = trmAxis;
	}

	int num = -1;
	idBounds traceBounds;
	if( translationalTrace.fraction != 0.0f )
	{
		traceBounds.FromBoundsRotation( trm->bounds, start, trmAxis, rotation );
		const idVec3 dir = translationalTrace.endpos - start;
		for( int i = 0; i < 3; i++ )
		{
			if( dir[i] < 0.0f )
			{
				traceBounds[0][i] += dir[i];
			}
			else
			{
				traceBounds[1][i] += dir[i];
			}
		}

		num = GetTraceClipModelsWithContext( ctx, traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );

		const bool cullEnabled = ( g_clipCull.GetInteger() != 0 );
		clipCullQuery_t cullQuery;
		const clipCullQuery_t* cullQueryPtr = NULL;
		if( cullEnabled && num > 0 )
		{
			const idBounds* cachedExpandedBounds = ( mdl != NULL && mdl->IsTraceModel() )
				? &idClipModel::GetTraceModelEntry( mdl->traceModelIndex )->expandedBounds
				: NULL;
			Clip_InitCullQuery( cullQuery, start, end, trm, cachedExpandedBounds, trmAxis, radius );
			cullQueryPtr = &cullQuery;
		}

		for( int i = 0; i < num; i++ )
		{
			const idClipModel* const touch = clipModelList[i];
			if( !touch )
			{
				continue;
			}
			if( TestCandidateTranslationWithContext( ctx, translationalTrace, start, end, trm, trmAxis, radius, contentMask, touch, cullQueryPtr, cullEnabled, NULL ) )
			{
				break;
			}
		}
		if( ctx.deferredRenderTrace )
		{
			memset( &results, 0, sizeof( results ) );
			results.fraction = 1.0f;
			results.endpos = start;
			results.endAxis = trmAxis;
			return false;
		}
	}

	const idVec3 endPosition = translationalTrace.endpos;
	idRotation endRotation = rotation;
	endRotation.SetOrigin( endPosition );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		ctx.rotations++;
		collisionModelManager->RotationWithContext( ctx.cmCtx, &rotationalTrace, endPosition, endRotation, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		rotationalTrace.c.entityNum = rotationalTrace.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
	}
	else
	{
		rotationalTrace.fraction = 1.0f;
		rotationalTrace.endpos = endPosition;
		rotationalTrace.endAxis = trmAxis * rotation.ToMat3();
	}

	if( rotationalTrace.fraction != 0.0f )
	{
		if( num == -1 )
		{
			traceBounds.FromBoundsRotation( trm->bounds, endPosition, trmAxis, endRotation );
			num = GetTraceClipModelsWithContext( ctx, traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );
		}

		for( int i = 0; i < num; i++ )
		{
			const idClipModel* const touch = clipModelList[i];
			if( !touch )
			{
				continue;
			}
			if( touch->renderModelHandle != -1 )
			{
				continue;
			}

			ctx.rotations++;
			collisionModelManager->RotationWithContext( ctx.cmCtx, &trace, endPosition, endRotation, trm, trmAxis, contentMask,
														touch->Handle( ctx.cmCtx ), touch->origin, touch->axis );

			if( trace.fraction < rotationalTrace.fraction )
			{
				rotationalTrace = trace;
				rotationalTrace.c.entityNum = touch->entity->entityNumber;
				rotationalTrace.c.id = touch->id;
				if( rotationalTrace.fraction == 0.0f )
				{
					break;
				}
			}
		}
	}

	if( rotationalTrace.fraction < 1.0f )
	{
		results = rotationalTrace;
	}
	else
	{
		results = translationalTrace;
		results.endAxis = rotationalTrace.endAxis;
	}

	results.fraction = Max( translationalTrace.fraction, rotationalTrace.fraction );
	return ( translationalTrace.fraction < 1.0f || rotationalTrace.fraction < 1.0f );
}

/*
============
idClip::ContactsWithContext
============
*/
int idClip::ContactsWithContext( clipQueryContext_t& ctx, contactInfo_t* contacts, const int maxContacts,
								 const idVec3& start, const idVec6& dir, const float depth,
								 const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity ) const
{
	ctx.deferredRenderTrace = false;

	const idTraceModel* trm = NULL;
	if( mdl != NULL )
	{
		if( mdl->IsTraceModel() )
		{
			trm = idClipModel::GetCachedTraceModel( mdl->traceModelIndex );
		}
		else if( !ctx.parallelWorker )
		{
			trm = TraceModelForClipModel( mdl );
		}
		else
		{
			ctx.invalidMoverErrors++;
			return 0;
		}
	}

	int numContacts = 0;
	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		ctx.contacts++;
		numContacts = collisionModelManager->ContactsWithContext( ctx.cmCtx, contacts, maxContacts, start, dir, depth, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
	}

	for( int i = 0; i < numContacts; i++ )
	{
		contacts[i].entityNum = ENTITYNUM_WORLD;
		contacts[i].id = 0;
	}

	if( numContacts >= maxContacts )
	{
		return numContacts;
	}

	idBounds traceBounds;
	if( !trm )
	{
		traceBounds = idBounds( start ).Expand( depth );
	}
	else
	{
		traceBounds.FromTransformedBounds( trm->bounds, start, trmAxis );
		traceBounds.ExpandSelf( depth );
	}

	const int maxGather = Max( GetMaxGatherClipModels(), ( int )GetMaxTouchSlot() + 1 );
	Clip_EnsureContextGatherBuf( ctx, maxGather );
	idClipModel** clipModelList = ctx.gatherBuf;
	const int num = GetTraceClipModelsWithContext( ctx, traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );

	uint64 trmQueries = 0;
	for( int i = 0; i < num; i++ )
	{
		const idClipModel* const touch = clipModelList[i];
		if( !touch )
		{
			continue;
		}

		if( touch->traceModelIndex != -1 )
		{
			trmQueries++;
		}

		if( touch->renderModelHandle != -1 )
		{
			continue;
		}

		ctx.contacts++;
		const int n = collisionModelManager->ContactsWithContext( ctx.cmCtx, contacts + numContacts, maxContacts - numContacts,
																  start, dir, depth, trm, trmAxis, contentMask,
																  touch->Handle( ctx.cmCtx ), touch->origin, touch->axis );

		for( int j = 0; j < n; j++ )
		{
			contacts[numContacts].entityNum = touch->entity->entityNumber;
			contacts[numContacts].id = touch->id;
			numContacts++;
		}

		if( numContacts >= maxContacts )
		{
			break;
		}
	}
	ctx.trmQueries += trmQueries;

	return numContacts;
}

/*
============
idClip::ContentsWithContext
============
*/
int idClip::ContentsWithContext( clipQueryContext_t& ctx, const idVec3& start,
								 const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity ) const
{
	ctx.deferredRenderTrace = false;

	const idTraceModel* trm = NULL;
	if( mdl != NULL )
	{
		if( mdl->IsTraceModel() )
		{
			trm = idClipModel::GetCachedTraceModel( mdl->traceModelIndex );
		}
		else if( !ctx.parallelWorker )
		{
			trm = TraceModelForClipModel( mdl );
		}
		else
		{
			ctx.invalidMoverErrors++;
			return 0;
		}
	}

	int contents = 0;
	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		ctx.contents++;
		contents = collisionModelManager->ContentsWithContext( ctx.cmCtx, start, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
	}

	idBounds traceBounds;
	if( !trm )
	{
		traceBounds[0] = start;
		traceBounds[1] = start;
	}
	else if( trmAxis.IsRotated() )
	{
		traceBounds.FromTransformedBounds( trm->bounds, start, trmAxis );
	}
	else
	{
		traceBounds[0] = trm->bounds[0] + start;
		traceBounds[1] = trm->bounds[1] + start;
	}

	const int maxGather = Max( GetMaxGatherClipModels(), ( int )GetMaxTouchSlot() + 1 );
	Clip_EnsureContextGatherBuf( ctx, maxGather );
	idClipModel** clipModelList = ctx.gatherBuf;
	const int num = GetTraceClipModelsWithContext( ctx, traceBounds, -1, passEntity, mdl, clipModelList, maxGather );

	for( int i = 0; i < num; i++ )
	{
		const idClipModel* const touch = clipModelList[i];
		if( !touch )
		{
			continue;
		}

		if( touch->renderModelHandle != -1 )
		{
			continue;
		}

		if( ( touch->contents & contentMask ) == 0 )
		{
			continue;
		}

		if( ( touch->contents & contents ) == touch->contents )
		{
			continue;
		}

		ctx.contents++;
		const int touchContents = collisionModelManager->ContentsWithContext( ctx.cmCtx, start, trm, trmAxis, contentMask,
																			  touch->Handle( ctx.cmCtx ), touch->origin, touch->axis );
		if( touchContents )
		{
			contents |= ( touch->contents & contentMask );
		}
	}

	if( ( contentMask & SJ_FLUID_CLIP_MASK ) != 0 && SJ_FluidHasAnyWetState() && ( contents & contentMask & SJ_FLUID_CLIP_MASK ) != ( contentMask & SJ_FLUID_CLIP_MASK ) )
	{
		contents |= SJ_FluidContentsAtBounds( traceBounds, contentMask );
	}

	return contents;
}

/*
============
idClip::Rotation
============
*/
bool idClip::Rotation( trace_t& results, const idVec3& start, const idRotation& rotation,
					   const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_ROTATION );
	int i, num;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	trace_t trace;
	const idTraceModel* trm;

	trm = TraceModelForClipModel( mdl );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// test world
		idClip::numRotations++;
		mapStats.numRotations++;
		collisionModelManager->Rotation( &results, start, rotation, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, results.fraction < 1.0f );	//puncho - WP-U0
		results.c.entityNum = results.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
		if( results.fraction == 0.0f )
		{
			EndQuery( queryStart );
			return true;		// blocked immediately by the world
		}
	}
	else
	{
		memset( &results, 0, sizeof( results ) );
		results.fraction = 1.0f;
		results.endpos = start;
		results.endAxis = trmAxis * rotation.ToMat3();
	}

	if( !trm )
	{
		traceBounds.FromPointRotation( start, rotation );
	}
	else
	{
		traceBounds.FromBoundsRotation( trm->bounds, start, trmAxis, rotation );
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	const int maxGather = GetMaxGatherClipModels();
	idScratchScope scratch( "idClip::Rotation" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );
	scratch.Trim( clipModelList, num );
	//puncho end

	unsigned int trmQueries = 0;		//puncho - ai-harness: counted in a local, added once after the loop (00-PLAN.md §2.2)
	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		//puncho start - ai-harness
		if( touch->traceModelIndex != -1 )
		{
			trmQueries++;
		}
		//puncho end

		// no rotational collision with render models
		if( touch->renderModelHandle != -1 )
		{
			continue;
		}

		idClip::numRotations++;
		mapStats.numRotations++;
		collisionModelManager->Rotation( &trace, start, rotation, trm, trmAxis, contentMask,
										 touch->Handle(), touch->origin, touch->axis );
		CountModel( touch, trm, trace.fraction < 1.0f );	//puncho - WP-U0

		if( trace.fraction < results.fraction )
		{
			results = trace;
			results.c.entityNum = touch->entity->entityNumber;
			results.c.id = touch->id;
			if( results.fraction == 0.0f )
			{
				break;
			}
		}
	}
	numTrmQueries += trmQueries;
	mapStats.numTrmQueries += trmQueries;	//puncho - ai-harness

	EndQuery( queryStart );
	return ( results.fraction < 1.0f );
}

/*
============
idClip::Motion
============
*/
bool idClip::Motion( trace_t& results, const idVec3& start, const idVec3& end, const idRotation& rotation,
					 const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MOTION );
	mapStats.numMotions++;
	int i, num;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idVec3 dir, endPosition;
	idBounds traceBounds;
	float radius;
	trace_t translationalTrace, rotationalTrace, trace;
	idRotation endRotation;
	const idTraceModel* trm;

	assert( rotation.GetOrigin() == start );

	if( TestHugeTranslation( results, mdl, NULL, start, end, trmAxis ) )
	{
		EndQuery( queryStart );
		return true;
	}

	if( mdl != NULL && rotation.GetAngle() != 0.0f && rotation.GetVec() != vec3_origin )
	{
		// if no translation
		if( start == end )
		{
			// pure rotation
			const bool queryResult = Rotation( results, start, rotation, mdl, trmAxis, contentMask, passEntity );
			EndQuery( queryStart );
			return queryResult;
		}
	}
	else if( start != end )
	{
		// pure translation
		const bool queryResult = Translation( results, start, end, mdl, trmAxis, contentMask, passEntity );
		EndQuery( queryStart );
		return queryResult;
	}
	else
	{
		// no motion
		results.fraction = 1.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		EndQuery( queryStart );
		return false;
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, after the pure rotation and translation hand-offs,
	// so neither nests under an unfilled list; one of the two fills below runs, and it trims
	const int maxGather = GetMaxGatherClipModels();
	idScratchScope scratch( "idClip::Motion" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	//puncho end

	trm = TraceModelForClipModel( mdl );

	radius = trm->bounds.GetRadius();

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// translational collision with world
		idClip::numTranslations++;
		mapStats.numTranslations++;
		collisionModelManager->Translation( &translationalTrace, start, end, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, translationalTrace.fraction < 1.0f );	//puncho - WP-U0
		translationalTrace.c.entityNum = translationalTrace.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
	}
	else
	{
		memset( &translationalTrace, 0, sizeof( translationalTrace ) );
		translationalTrace.fraction = 1.0f;
		translationalTrace.endpos = end;
		translationalTrace.endAxis = trmAxis;
	}

	if( translationalTrace.fraction != 0.0f )
	{

		traceBounds.FromBoundsRotation( trm->bounds, start, trmAxis, rotation );
		dir = translationalTrace.endpos - start;
		for( i = 0; i < 3; i++ )
		{
			if( dir[i] < 0.0f )
			{
				traceBounds[0][i] += dir[i];
			}
			else
			{
				traceBounds[1][i] += dir[i];
			}
		}

		num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );
		scratch.Trim( clipModelList, num );		//puncho - MP-A4 (K26a)

		const bool cullEnabled = ( g_clipCull.GetInteger() != 0 );
		const bool verifyEnabled = g_clipCullVerify.GetBool();
		clipCullQuery_t cullQuery;
		const clipCullQuery_t* cullQueryPtr = NULL;
		if( ( cullEnabled || verifyEnabled ) && num > 0 )
		{
			const idBounds* cachedExpandedBounds = ( mdl != NULL && mdl->IsTraceModel() )
				? &idClipModel::GetTraceModelEntry( mdl->traceModelIndex )->expandedBounds
				: NULL;
			Clip_InitCullQuery( cullQuery, start, end, trm, cachedExpandedBounds, trmAxis, radius );
			cullQueryPtr = &cullQuery;
		}

		for( i = 0; i < num; i++ )
		{
			touch = clipModelList[i];

			if( !touch )
			{
				continue;
			}

			if( TestCandidateTranslation( translationalTrace, start, end, trm, trmAxis, radius, contentMask, touch, cullQueryPtr, cullEnabled, verifyEnabled, NULL ) )
			{
				break;
			}
		}
	}
	else
	{
		num = -1;
	}

	endPosition = translationalTrace.endpos;
	endRotation = rotation;
	endRotation.SetOrigin( endPosition );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// rotational collision with world
		idClip::numRotations++;
		mapStats.numRotations++;
		//puncho start - WP-U0: the gather's filter and the candidates passed over above are not the world's time
		if( profileLevel > 1 && queryDepth <= CLIP_CENSUS_DEPTH )
		{
			clipCensusFrames[queryDepth - 1].lap = ClipCensus_Ticks();
		}
		//puncho end
		collisionModelManager->Rotation( &rotationalTrace, endPosition, endRotation, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, rotationalTrace.fraction < 1.0f );	//puncho - WP-U0
		rotationalTrace.c.entityNum = rotationalTrace.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
	}
	else
	{
		memset( &rotationalTrace, 0, sizeof( rotationalTrace ) );
		rotationalTrace.fraction = 1.0f;
		rotationalTrace.endpos = endPosition;
		rotationalTrace.endAxis = trmAxis * rotation.ToMat3();
	}

	if( rotationalTrace.fraction != 0.0f )
	{

		if( num == -1 )
		{
			traceBounds.FromBoundsRotation( trm->bounds, endPosition, trmAxis, endRotation );
			num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );
			scratch.Trim( clipModelList, num );		//puncho - MP-A4 (K26a)
		}

		for( i = 0; i < num; i++ )
		{
			touch = clipModelList[i];

			if( !touch )
			{
				continue;
			}

			// no rotational collision detection with render models
			if( touch->renderModelHandle != -1 )
			{
				continue;
			}

			idClip::numRotations++;
			mapStats.numRotations++;
			collisionModelManager->Rotation( &trace, endPosition, endRotation, trm, trmAxis, contentMask,
											 touch->Handle(), touch->origin, touch->axis );
			CountModel( touch, trm, trace.fraction < 1.0f );	//puncho - WP-U0

			if( trace.fraction < rotationalTrace.fraction )
			{
				rotationalTrace = trace;
				rotationalTrace.c.entityNum = touch->entity->entityNumber;
				rotationalTrace.c.id = touch->id;
				if( rotationalTrace.fraction == 0.0f )
				{
					break;
				}
			}
		}
	}

	if( rotationalTrace.fraction < 1.0f )
	{
		results = rotationalTrace;
	}
	else
	{
		results = translationalTrace;
		results.endAxis = rotationalTrace.endAxis;
	}

	results.fraction = Max( translationalTrace.fraction, rotationalTrace.fraction );

	EndQuery( queryStart );
	return ( translationalTrace.fraction < 1.0f || rotationalTrace.fraction < 1.0f );
}

/*
============
idClip::Contacts
============
*/
int idClip::Contacts( contactInfo_t* contacts, const int maxContacts, const idVec3& start, const idVec6& dir, const float depth,
					  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_CONTACTS );
	int i, j, num, n, numContacts;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	const idTraceModel* trm;

	trm = TraceModelForClipModel( mdl );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// test world
		idClip::numContacts++;
		mapStats.numContacts++;
		numContacts = collisionModelManager->Contacts( contacts, maxContacts, start, dir, depth, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, numContacts > 0 );	//puncho - WP-U0
	}
	else
	{
		numContacts = 0;
	}

	for( i = 0; i < numContacts; i++ )
	{
		contacts[i].entityNum = ENTITYNUM_WORLD;
		contacts[i].id = 0;
	}

	if( numContacts >= maxContacts )
	{
		EndQuery( queryStart );
		return numContacts;
	}

	if( !trm )
	{
		traceBounds = idBounds( start ).Expand( depth );
	}
	else
	{
		traceBounds.FromTransformedBounds( trm->bounds, start, trmAxis );
		traceBounds.ExpandSelf( depth );
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	const int maxGather = GetMaxGatherClipModels();
	idScratchScope scratch( "idClip::Contacts" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList, maxGather );
	scratch.Trim( clipModelList, num );
	//puncho end

	unsigned int trmQueries = 0;		//puncho - ai-harness: counted in a local, added once after the loop (00-PLAN.md §2.2)
	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		//puncho start - ai-harness
		if( touch->traceModelIndex != -1 )
		{
			trmQueries++;
		}
		//puncho end

		// no contacts with render models
		if( touch->renderModelHandle != -1 )
		{
			continue;
		}

		idClip::numContacts++;
		mapStats.numContacts++;
		n = collisionModelManager->Contacts( contacts + numContacts, maxContacts - numContacts,
											 start, dir, depth, trm, trmAxis, contentMask,
											 touch->Handle(), touch->origin, touch->axis );
		CountModel( touch, trm, n > 0 );	//puncho - WP-U0

		for( j = 0; j < n; j++ )
		{
			contacts[numContacts].entityNum = touch->entity->entityNumber;
			contacts[numContacts].id = touch->id;
			numContacts++;
		}

		if( numContacts >= maxContacts )
		{
			break;
		}
	}
	numTrmQueries += trmQueries;
	mapStats.numTrmQueries += trmQueries;	//puncho - ai-harness

	EndQuery( queryStart );
	return numContacts;
}

/*
============
idClip::Contents
============
*/
int idClip::Contents( const idVec3& start, const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_CONTENTS );
	int i, num, contents;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	const idTraceModel* trm;

	trm = TraceModelForClipModel( mdl );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// test world
		idClip::numContents++;
		mapStats.numContents++;
		contents = collisionModelManager->Contents( start, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, contents != 0 );	//puncho - WP-U0
	}
	else
	{
		contents = 0;
	}

	if( !trm )
	{
		traceBounds[0] = start;
		traceBounds[1] = start;
	}
	else if( trmAxis.IsRotated() )
	{
		traceBounds.FromTransformedBounds( trm->bounds, start, trmAxis );
	}
	else
	{
		traceBounds[0] = trm->bounds[0] + start;
		traceBounds[1] = trm->bounds[1] + start;
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	const int maxGather = GetMaxGatherClipModels();
	idScratchScope scratch( "idClip::Contents" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	num = GetTraceClipModels( traceBounds, -1, passEntity, mdl, clipModelList, maxGather );
	scratch.Trim( clipModelList, num );
	//puncho end

	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		// no contents test with render models
		if( touch->renderModelHandle != -1 )
		{
			continue;
		}

		// if the entity does not have any contents we are looking for
		if( ( touch->contents & contentMask ) == 0 )
		{
			continue;
		}

		// if the entity has no new contents flags
		if( ( touch->contents & contents ) == touch->contents )
		{
			continue;
		}

		idClip::numContents++;
		mapStats.numContents++;
		//puncho start - WP-U0: the result is kept for the census
		const int touchContents = collisionModelManager->Contents( start, trm, trmAxis, contentMask, touch->Handle(), touch->origin, touch->axis );
		CountModel( touch, trm, touchContents != 0 );
		//puncho end
		if( touchContents )
		{
			contents |= ( touch->contents & contentMask );
		}
	}

	if( ( contentMask & SJ_FLUID_CLIP_MASK ) != 0 && SJ_FluidHasAnyWetState() && ( contents & contentMask & SJ_FLUID_CLIP_MASK ) != ( contentMask & SJ_FLUID_CLIP_MASK ) )
	{
		contents |= SJ_FluidContentsAtBounds( traceBounds, contentMask );
	}

	EndQuery( queryStart );
	return contents;
}

/*
============
idClip::TranslationModel
============
*/
void idClip::TranslationModel( trace_t& results, const idVec3& start, const idVec3& end,
							   const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
							   cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MODEL );
	const idTraceModel* trm = TraceModelForClipModel( mdl );
	idClip::numTranslations++;
	mapStats.numTranslations++;
	collisionModelManager->Translation( &results, start, end, trm, trmAxis, contentMask, model, modelOrigin, modelAxis );
	CountHandle( model, trm, results.fraction < 1.0f );	//puncho - WP-U0
	EndQuery( queryStart );
}

/*
============
idClip::RotationModel
============
*/
void idClip::RotationModel( trace_t& results, const idVec3& start, const idRotation& rotation,
							const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
							cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MODEL );
	const idTraceModel* trm = TraceModelForClipModel( mdl );
	idClip::numRotations++;
	mapStats.numRotations++;
	collisionModelManager->Rotation( &results, start, rotation, trm, trmAxis, contentMask, model, modelOrigin, modelAxis );
	CountHandle( model, trm, results.fraction < 1.0f );	//puncho - WP-U0
	EndQuery( queryStart );
}

/*
============
idClip::ContactsModel
============
*/
int idClip::ContactsModel( contactInfo_t* contacts, const int maxContacts, const idVec3& start, const idVec6& dir, const float depth,
						   const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
						   cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MODEL );
	const idTraceModel* trm = TraceModelForClipModel( mdl );
	idClip::numContacts++;
	mapStats.numContacts++;
	const int queryResult = collisionModelManager->Contacts( contacts, maxContacts, start, dir, depth, trm, trmAxis, contentMask, model, modelOrigin, modelAxis );
	CountHandle( model, trm, queryResult > 0 );	//puncho - WP-U0
	EndQuery( queryStart );
	return queryResult;
}

/*
============
idClip::ContentsModel
============
*/
int idClip::ContentsModel( const idVec3& start,
						   const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
						   cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MODEL );
	const idTraceModel* trm = TraceModelForClipModel( mdl );
	idClip::numContents++;
	mapStats.numContents++;
	const int queryResult = collisionModelManager->Contents( start, trm, trmAxis, contentMask, model, modelOrigin, modelAxis );
	CountHandle( model, trm, queryResult != 0 );	//puncho - WP-U0
	EndQuery( queryStart );
	return queryResult;
}

/*
============
idClip::GetModelContactFeature
============
*/
bool idClip::GetModelContactFeature( const contactInfo_t& contact, const idClipModel* clipModel, idFixedWinding& winding, cmQueryContext_t* ctx ) const
{
	int i;
	cmHandle_t handle;
	idVec3 start, end;

	handle = -1;
	winding.Clear();

	if( ( clipModel == NULL || clipModel == &defaultClipModel ) && contact.entityNum == ENTITYNUM_WORLD && contact.id > 0 )
	{
		const idClipModel* propCM = gameLocal.staticProps.GetClipModel( contact.id - 1 );
		if( propCM != NULL )
		{
			clipModel = propCM;
		}
	}

	if( clipModel == NULL || clipModel == &defaultClipModel )
	{
		handle = 0;
	}
	else
	{
		if( clipModel->renderModelHandle != -1 )
		{
			winding += contact.point;
			return true;
		}
		else if( clipModel->traceModelIndex != -1 )
		{
			if( ctx != NULL )
			{
				handle = collisionModelManager->SetupTrmModelWithContext( ctx, *idClipModel::GetCachedTraceModel( clipModel->traceModelIndex ), clipModel->material );
			}
			else
			{
				handle = collisionModelManager->SetupTrmModel( *idClipModel::GetCachedTraceModel( clipModel->traceModelIndex ), clipModel->material );
			}
		}
		else
		{
			handle = clipModel->collisionModelHandle;
		}
	}

	// if contact with a collision model (CM_HANDLE_CTX_TRM == -2 is valid and != -1)
	if( handle != -1 )
	{
		switch( contact.type )
		{
			case CONTACT_EDGE:
			{
				// the model contact feature is a collision model edge
				if( ctx != NULL )
				{
					collisionModelManager->GetModelEdgeWithContext( ctx, handle, contact.modelFeature, start, end );
				}
				else
				{
					collisionModelManager->GetModelEdge( handle, contact.modelFeature, start, end );
				}
				winding += start;
				winding += end;
				break;
			}
			case CONTACT_MODELVERTEX:
			{
				// the model contact feature is a collision model vertex
				if( ctx != NULL )
				{
					collisionModelManager->GetModelVertexWithContext( ctx, handle, contact.modelFeature, start );
				}
				else
				{
					collisionModelManager->GetModelVertex( handle, contact.modelFeature, start );
				}
				winding += start;
				break;
			}
			case CONTACT_TRMVERTEX:
			case CONTACT_TRMEDGE:	//puncho - OQ-B4
			{
				// the model contact feature is a collision model polygon
				if( ctx != NULL )
				{
					collisionModelManager->GetModelPolygonWithContext( ctx, handle, contact.modelFeature, winding );
				}
				else
				{
					collisionModelManager->GetModelPolygon( handle, contact.modelFeature, winding );
				}
				break;
			}
			default:
				break;
		}
	}

	// transform the winding to world space
	if( clipModel )
	{
		for( i = 0; i < winding.GetNumPoints(); i++ )
		{
			winding[i].ToVec3() *= clipModel->axis;
			winding[i].ToVec3() += clipModel->origin;
		}
	}

	return true;
}

/*
============
idClip::PrintStatistics
============
*/
void idClip::PrintStatistics()
{
	gameLocal.Printf( "t = %-3d, r = %-3d, m = %-3d, render = %-3d, contents = %-3d, contacts = %-3d, gathers = %-3u, cand = %-3u, trm = %-3u\n",	//puncho - ai-harness: the three new counters
					  numTranslations, numRotations, numMotions, numRenderModelTraces, numContents, numContacts,
					  numGathers, numGatherCandidates, numTrmQueries );	//puncho - ai-harness
	numRotations = numTranslations = numMotions = numRenderModelTraces = numContents = numContacts = 0;
	numGathers = numGatherCandidates = numTrmQueries = 0;	//puncho - ai-harness
}

//puncho start - ai-harness
/*
===============
idClip::GetStatistics

  The nine counters as one block, not zeroed: RunFrame reads them by difference around the think
  loop while PrintStatistics (g_showCollisionTraces) keeps its own print-and-zero cadence.
===============
*/
void idClip::GetStatistics( clipStats_t& stats ) const
{
	stats.numTranslations = numTranslations;
	stats.numRotations = numRotations;
	stats.numMotions = numMotions;
	stats.numRenderModelTraces = numRenderModelTraces;
	stats.numContents = numContents;
	stats.numContacts = numContacts;
	stats.numGathers = numGathers;
	stats.numGatherCandidates = numGatherCandidates;
	stats.numTrmQueries = numTrmQueries;
	stats.usQueries = mapStats.usQueries;
	stats.numCapHits = mapStats.numCapHits;
}
//puncho end

//puncho start - WP-U0
static const char* clipQueryNames[] =
{
	"Translation",
	"Rotation",
	"Motion",
	"Contents",
	"Contacts",
	"TranslationEntities",
	"...Model",
	"ClipModelsTouching",
	"EntitiesTouching"
};
compile_time_assert( sizeof( clipQueryNames ) / sizeof( clipQueryNames[0] ) == CLIPQ_NUM );

static const char* clipTargetNames[] =
{
	"world",
	"inline model",
	"trace model",
	"render model"
};
compile_time_assert( sizeof( clipTargetNames ) / sizeof( clipTargetNames[0] ) == CLIPT_NUM );

// a as a share of b: a rate, a mean or, times 100, a percentage
static double ClipCensus_Over( const uint64 a, const uint64 b )
{
	return b > 0 ? ( double )a / ( double )b : 0.0;
}

/*
============
idClip::PrintCensus
============
*/
void idClip::PrintCensus( int numTics ) const
{
	if( clipCensus.queries == 0 )
	{
		gameLocal.Printf( "clipCensus: nothing counted since the reset or the map load; g_clipProfile is %d ( 1 counts and times the queries, 2 also times each collision model call )\n", g_clipProfile.GetInteger() );
		const uint64 cullTotal = clipCensus.cullPassed + clipCensus.cullActiveCulled + clipCensus.cullDryCulled + clipCensus.cullViolation;
		if( cullTotal > 0 || g_clipCullVerify.GetBool() )
		{
			const uint64 cullRejected = clipCensus.cullActiveCulled + clipCensus.cullDryCulled;
			gameLocal.Printf( "cull: %llu passed, %llu culled, %llu dry culled, %llu violations ( %.1f%% culled; g_clipCull %d, g_clipCullVerify %d )\n",
							  ( unsigned long long )clipCensus.cullPassed, ( unsigned long long )clipCensus.cullActiveCulled, ( unsigned long long )clipCensus.cullDryCulled,
							  ( unsigned long long )clipCensus.cullViolation, ClipCensus_Over( cullRejected, cullTotal ) * 100.0,
							  g_clipCull.GetInteger(), g_clipCullVerify.GetBool() ? 1 : 0 );
		}
#if !defined( ID_RETAIL )
		if( clipCensus.sectorVerifyChecks > 0 || g_clipSectorVerify.GetBool() )
		{
			gameLocal.Printf( "sectorPack: %d, sectorVerify: %llu checks, %llu diffs\n",
							  g_clipSectorPack.GetInteger(), ( unsigned long long )clipCensus.sectorVerifyChecks,
							  ( unsigned long long )clipCensus.sectorVerifyDiffs );
		}
#endif
		return;
	}

	// the last numTics tics are the counters now, less the copy the first of those tics started from
	clipCensus_t census = clipCensus;
	if( numTics > 0 )
	{
		const uint64 back = Min( Min( ( uint64 )numTics, ( uint64 )CLIP_CENSUS_TICS ), clipCensus.tics );
		const uint64* then = ( const uint64* )&clipCensusTics[( clipCensus.tics - back ) % CLIP_CENSUS_TICS];
		uint64* now = ( uint64* )&census;
		for( size_t i = 0; i < sizeof( clipCensus_t ) / sizeof( uint64 ); i++ )
		{
			now[i] -= then[i];
		}
	}

	// the slowest tic of those that are still kept
	const uint64 kept = Min( census.tics, ( uint64 )CLIP_CENSUS_TICS );
	uint64 slowest = 0;
	uint64 ticEnd = clipCensus.ticks;
	for( uint64 i = 1; i <= kept; i++ )
	{
		const uint64 ticStart = clipCensusTics[( clipCensus.tics - i ) % CLIP_CENSUS_TICS].ticks;
		slowest = Max( slowest, ticEnd - ticStart );
		ticEnd = ticStart;
	}

	const double msPerTick = 1000.0 / Sys_ClockTicksPerSecond();
	gameLocal.Printf( "clipCensus: %llu tics, g_clipProfile %d now\n", ( unsigned long long )census.tics, g_clipProfile.GetInteger() );
	gameLocal.Printf( "outermost: %llu queries ( %.1f a tic ), %.3f ms ( %.4f a tic, %.4f in the slowest of the last %llu )\n",
					  ( unsigned long long )census.queries, ClipCensus_Over( census.queries, census.tics ), census.ticks * msPerTick,
					  ClipCensus_Over( census.ticks, census.tics ) * msPerTick, slowest * msPerTick, ( unsigned long long )kept );

	gameLocal.Printf( "\n%-20s %9s %9s %10s %10s %8s | %8s %7s | %9s %5s | %9s %5s | %8s\n", "query", "calls", "nested", "ms", "self ms", "us each",
					  "gathered", "each", "to model", "miss%", "to world", "miss%", "render" );
	uint64 selfTicks = census.modelTraceTicks;
	clipCensusQuery_t sum;			// the gathers of every type
	clipCensusQuery_t asked;		// where the candidates went, of the types that ask the collision manager about theirs
	memset( &sum, 0, sizeof( sum ) );
	memset( &asked, 0, sizeof( asked ) );
	for( int i = 0; i < CLIPQ_NUM; i++ )
	{
		const clipCensusQuery_t& q = census.types[i];
		if( q.queries == 0 )
		{
			continue;
		}
		gameLocal.Printf( "%-20s %9llu %9llu %10.3f %10.3f %8.3f | %8llu %7.2f | %9llu %5.1f | %9llu %5.1f | %8llu\n", clipQueryNames[i],
						  ( unsigned long long )q.queries, ( unsigned long long )q.nested, q.ticks * msPerTick, q.ticksSelf * msPerTick,
						  ClipCensus_Over( q.ticks, q.queries ) * msPerTick * 1000.0,
						  ( unsigned long long )q.candidates, ClipCensus_Over( q.candidates, q.gathers ),
						  ( unsigned long long )q.modelCalls, ClipCensus_Over( q.modelMisses, q.modelCalls ) * 100.0,
						  ( unsigned long long )q.worldCalls, ClipCensus_Over( q.worldMisses, q.worldCalls ) * 100.0,
						  ( unsigned long long )q.renderModels );
		selfTicks += q.ticksSelf;
		sum.gathers += q.gathers;
		sum.nodes += q.nodes;
		sum.sectors += q.sectors;
		sum.links += q.links;
		sum.repeats += q.repeats;
		sum.candidates += q.candidates;
		if( i < CLIPQ_MODEL )
		{
			// the rest ask about a model they were given, or only gather
			asked.candidates += q.candidates;
			asked.modelCalls += q.modelCalls;
			asked.renderModels += q.renderModels;
		}
	}
	gameLocal.Printf( "%-20s %9llu %9llu %10.3f %10.3f %8.3f |\n", "ModelTrace", ( unsigned long long )census.modelTraces, ( unsigned long long )census.modelTraces,
					  census.modelTraceTicks * msPerTick, census.modelTraceTicks * msPerTick, ClipCensus_Over( census.modelTraceTicks, census.modelTraces ) * msPerTick * 1000.0 );
	gameLocal.Printf( "ms holds the queries and traces inside a query, self ms does not: self ms adds up to %.3f of the outermost %.3f\n", selfTicks * msPerTick, census.ticks * msPerTick );

	gameLocal.Printf( "\ngathers: %llu; each passes %.1f nodes, reaches %.1f sectors, meets %.1f clip models ( %.1f of them again ), hands back %.2f\n",
					  ( unsigned long long )sum.gathers, ClipCensus_Over( sum.nodes, sum.gathers ), ClipCensus_Over( sum.sectors, sum.gathers ),
					  ClipCensus_Over( sum.links, sum.gathers ), ClipCensus_Over( sum.repeats, sum.gathers ), ClipCensus_Over( sum.candidates, sum.gathers ) );
	gameLocal.Printf( "the %llu handed back to traces, contents and contacts made %llu collision model calls ( Motion makes up to two for each ) and %llu render model tests\n",
					  ( unsigned long long )asked.candidates, ( unsigned long long )asked.modelCalls, ( unsigned long long )asked.renderModels );
	gameLocal.Printf( "gathers by sectors reached:" );
	for( int i = 0; i < CLIP_CENSUS_BUCKETS; i++ )
	{
		if( census.sectorBuckets[i] > 0 )
		{
			gameLocal.Printf( "  to %d: %llu", 1 << i, ( unsigned long long )census.sectorBuckets[i] );
		}
	}
	gameLocal.Printf( "\n" );

	gameLocal.Printf( "\n%-20s %10s %5s %10s | %10s %5s %10s\n", "against", "points", "miss%", "ms", "trace mdls", "miss%", "ms" );
	for( int i = 0; i < CLIPT_NUM; i++ )
	{
		const clipCensusTarget_t& point = census.targets[0][i];
		const clipCensusTarget_t& trm = census.targets[1][i];
		gameLocal.Printf( "%-20s %10llu %5.1f %10.3f | %10llu %5.1f %10.3f\n", clipTargetNames[i],
						  ( unsigned long long )point.calls, ClipCensus_Over( point.misses, point.calls ) * 100.0, point.ticks * msPerTick,
						  ( unsigned long long )trm.calls, ClipCensus_Over( trm.misses, trm.calls ) * 100.0, trm.ticks * msPerTick );
	}
	gameLocal.Printf( "the ms of the first three rows are counted at g_clipProfile 2 only\n" );

	gameLocal.Printf( "\nModelTrace: %llu render models, %llu outside their bounds, %llu traced: %llu hit, %llu miss\n",
					  ( unsigned long long )( census.renderOutside + census.modelTraces ), ( unsigned long long )census.renderOutside, ( unsigned long long )census.modelTraces,
					  ( unsigned long long )census.modelTraceHits, ( unsigned long long )( census.modelTraces - census.modelTraceHits ) );
	gameLocal.Printf( "  %llu surfaces tested ( %.2f a trace ), %llu with no triangle looked at, %llu hit; %.0f vertices a trace; %.3f ms in the surfaces, %.3f ms elsewhere ( mostly the dynamic model )\n",
					  ( unsigned long long )census.surfaces, ClipCensus_Over( census.surfaces, census.modelTraces ), ( unsigned long long )census.surfacesCulled,
					  ( unsigned long long )census.surfacesHit, ClipCensus_Over( census.surfaceVerts, census.modelTraces ), census.surfaceTicks * msPerTick,
					  ( census.modelTraceTicks - census.surfaceTicks ) * msPerTick );

	const uint64 cullTotal = census.cullPassed + census.cullActiveCulled + census.cullDryCulled + census.cullViolation;
	const uint64 cullRejected = census.cullActiveCulled + census.cullDryCulled;
	gameLocal.Printf( "cull: %llu passed, %llu culled, %llu dry culled, %llu violations ( %.1f%% culled; g_clipCull %d, g_clipCullVerify %d )\n",
					  ( unsigned long long )census.cullPassed, ( unsigned long long )census.cullActiveCulled, ( unsigned long long )census.cullDryCulled,
					  ( unsigned long long )census.cullViolation, ClipCensus_Over( cullRejected, cullTotal ) * 100.0,
					  g_clipCull.GetInteger(), g_clipCullVerify.GetBool() ? 1 : 0 );
#if !defined( ID_RETAIL )
	gameLocal.Printf( "sectorPack: %d, sectorVerify: %llu checks, %llu diffs\n",
					  g_clipSectorPack.GetInteger(), ( unsigned long long )census.sectorVerifyChecks,
					  ( unsigned long long )census.sectorVerifyDiffs );
#else
	gameLocal.Printf( "sectorPack: %d\n", g_clipSectorPack.GetInteger() );
#endif
}

/*
============
idClip::ResetCensus
============
*/
void idClip::ResetCensus()
{
	memset( &clipCensus, 0, sizeof( clipCensus ) );
	clipCensusFrameNum = -1;
}
//puncho end

/*
============
idClip::DrawClipModels
============
*/
void idClip::DrawClipModels( const idVec3& eye, const float radius, const idEntity* passEntity )
{
	int				i, num;
	idBounds		bounds;
	idClipModel*		clipModel;

	bounds = idBounds( eye ).Expand( radius );

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	const int maxGather = GetMaxGatherClipModels();
	idScratchScope scratch( "idClip::DrawClipModels" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( maxGather );
	num = idClip::ClipModelsTouchingBounds( bounds, -1, clipModelList, maxGather );
	scratch.Trim( clipModelList, num );
	//puncho end

	for( i = 0; i < num; i++ )
	{
		clipModel = clipModelList[i];
		if( clipModel->GetEntity() == passEntity )
		{
			continue;
		}
		if( clipModel->renderModelHandle != -1 )
		{
			gameRenderWorld->DebugBounds( colorCyan, clipModel->GetAbsBounds() );
		}
		else
		{
			collisionModelManager->DrawModel( clipModel->Handle(), clipModel->GetOrigin(), clipModel->GetAxis(), eye, radius );
		}
	}
}

/*
============
idClip::DrawModelContactFeature
============
*/
bool idClip::DrawModelContactFeature( const contactInfo_t& contact, const idClipModel* clipModel, int lifetime ) const
{
	int i;
	idMat3 axis;
	idFixedWinding winding;

	if( !GetModelContactFeature( contact, clipModel, winding ) )
	{
		return false;
	}

	axis = contact.normal.ToMat3();

	if( winding.GetNumPoints() == 1 )
	{
		gameRenderWorld->DebugLine( colorCyan, winding[0].ToVec3(), winding[0].ToVec3() + 2.0f * axis[0], lifetime );
		gameRenderWorld->DebugLine( colorWhite, winding[0].ToVec3() - 1.0f * axis[1], winding[0].ToVec3() + 1.0f * axis[1], lifetime );
		gameRenderWorld->DebugLine( colorWhite, winding[0].ToVec3() - 1.0f * axis[2], winding[0].ToVec3() + 1.0f * axis[2], lifetime );
	}
	else
	{
		for( i = 0; i < winding.GetNumPoints(); i++ )
		{
			gameRenderWorld->DebugLine( colorCyan, winding[i].ToVec3(), winding[( i + 1 ) % winding.GetNumPoints()].ToVec3(), lifetime );
		}
	}

	axis[0] = -axis[0];
	axis[2] = -axis[2];
	gameRenderWorld->DrawText( contact.material->GetName(), winding.GetCenter() - 4.0f * axis[2], 0.1f, colorWhite, axis, 1, 5000 );

	return true;
}

uint64 idClip::BeginQuery( clipQuery_t type ) const
{
	const bool outermost = queryDepth++ == 0;
	//puncho start - WP-U0: the level is latched for the whole query, so one that is open is counted to its end or not at all
	if( outermost )
	{
		profileLevel = g_clipProfile.GetInteger();
	}
	if( profileLevel <= 0 )
	{
		return 0;
	}
	ClipCensus_Begin( type, queryDepth - 1 );
	return outermost ? Sys_Microseconds() : 0;
	//puncho end
}

void idClip::EndQuery( uint64 start ) const
{
	assert( queryDepth > 0 );
	queryDepth--;
	//puncho start - WP-U0
	if( profileLevel <= 0 )
	{
		return;
	}
	//puncho end
	if( start != 0 )
	{
		mapStats.usQueries += ( unsigned int )( Sys_Microseconds() - start );
	}
	ClipCensus_End( queryDepth );	//puncho - WP-U0
}
