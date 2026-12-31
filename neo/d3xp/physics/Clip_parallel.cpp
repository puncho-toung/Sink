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
