/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2024 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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

#include "RenderCommon.h"
#include "Model_local.h"
#include "VolumetricFog.h"
#include "tr_frontend_addmodels_local.h"

//puncho - finite checks for diagnostic shadow-side bounds.
#include <algorithm>
#include <cfloat>
#include <cmath>
extern idCVar com_concurrencyStats;
extern idCVar r_skinCompute;
extern idCVar r_skinComputeWoundMax;

idCVar r_skipStaticShadows( "r_skipStaticShadows", "0", CVAR_RENDERER | CVAR_BOOL, "skip static shadows" );
idCVar r_skipDynamicShadows( "r_skipDynamicShadows", "0", CVAR_RENDERER | CVAR_BOOL, "skip dynamic shadows" );
idCVar r_useParallelAddModels( "r_useParallelAddModels", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NOCHEAT, "add all models in parallel with jobs" );
idCVar r_useParallelAddShadows( "r_useParallelAddShadows", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NOCHEAT, "0 = off, 1 = threaded", 0, 1 );
idCVar r_forceShadowCaps( "r_forceShadowCaps", "0", CVAR_RENDERER | CVAR_BOOL, "0 = skip rendering shadow caps if view is outside shadow volume, 1 = always render shadow caps" );
// RB begin
idCVar r_forceShadowMapsOnAlphaTestedSurfaces( "r_forceShadowMapsOnAlphaTestedSurfaces", "1", CVAR_RENDERER | CVAR_BOOL, "0 = same shadowing as with stencil shadows, 1 = ignore noshadows for alpha tested materials" );
// RB end
// foresthale 2014-11-24: cvar to control the material lod flags - this is the distance at which a mesh switches from lod1 to lod2, where lod3 will appear at this distance *2, lod4 at *4, and persistentLOD keyword will disable the max distance check (thus extending this LOD to all further distances, rather than disappearing)
idCVar r_lodMaterialDistance( "r_lodMaterialDistance", "500", CVAR_RENDERER | CVAR_FLOAT, "surfaces further than this distance will use lower quality versions (if their material uses the lod1-4 keywords, persistentLOD disables the max distance checks)" );

// renderer upgrade F6: the masked occlusion test of a surface draws its bounds grown by this margin. Every opaque world
// surface is an occluder as well ( tr_frontend_masked_occlusion_culling.cpp ), so the box of a planar one lies on its own
// occluder depth and rounding decided whether it was drawn: a chunked wall lost whole chunks, an unchunked one pixels
idCVar r_mocSurfaceMargin( "r_mocSurfaceMargin", "1", CVAR_RENDERER | CVAR_FLOAT, "units the bounds of a surface are grown by for its masked occlusion test, so a surface is not hidden by its own occluder depth; 0 = the bounds as they are", 0.0f, 64.0f );




/*
==================
R_ClearEntityDefDynamicModel

If we know the reference bounds stays the same, we
only need to do this on entity update, not the full
R_FreeEntityDefDerivedData
==================
*/
void R_ClearEntityDefDynamicModel( idRenderEntityLocal* def )
{
	// free all the interaction surfaces
	for( idInteraction* inter = def->firstInteraction; inter != NULL && !inter->IsEmpty(); inter = inter->entityNext )
	{
		inter->FreeSurfaces();
	}

	// clear the dynamic model if present
	if( def->dynamicModel )
	{
		// this is copied from cachedDynamicModel, so it doesn't need to be freed
		def->dynamicModel = NULL;
	}
	def->dynamicModelFrameCount = 0;
	def->dynamicModelGameTime = -1;
	def->lastBuiltPoseVersion = 0;
	def->sharedJointsValid = false;
	def->sharedJointsPoseVersion = 0;
	// Retain sibling storage through pose updates, exactly like cachedDynamicModel.
	for( int i = 0; i < 3; i++ )
	{
		def->lodDynamicModelFrameCount[i] = 0;
		def->lodDynamicModelPoseVersion[i] = 0;
	}
}

static bool s_inParallelModelLanes = false;

static const int MAX_RENDERENTITY_TIMEGROUPS = 2;

/*
==================
R_GetEntityCurrentGameTime

G-1: Resolves the entity's active timeGroup clock from the view if rendering, or from
game->GetTimeGroupTime(tg) during game-thread ModelTrace / dedicated-server ticks.
==================
*/
int R_GetEntityCurrentGameTime( const idRenderEntityLocal* def, const viewDef_t* view )
{
	if( def == NULL )
	{
		return -1;
	}
	compile_time_assert( MAX_RENDERENTITY_TIMEGROUPS == ( int )( sizeof( ( ( renderView_t* )0 )->time ) / sizeof( ( ( renderView_t* )0 )->time[0] ) ) );
	const int tg = idMath::ClampInt( 0, MAX_RENDERENTITY_TIMEGROUPS - 1, def->parms.timeGroup );
	if( view != NULL )
	{
		return view->renderView.time[tg];
	}
	if( tr.viewDef != NULL )
	{
		return tr.viewDef->renderView.time[tg];
	}
#if !defined( DMAP )
	if( game != NULL )
	{
		return game->GetTimeGroupTime( tg );
	}
#endif
	return -1;
}

/*
==================
R_CallbackAlreadyCurrent

Shared predicate between R_RunViewEntityCallbacks and R_EnsureEntityDefCallback so any def
already ensured for this view (or animator-backed def already current for this frame and
timeGroup game time with matching poseVersion) returns immediately with zero mutation inside
parallel R_AddSingleModel jobs.
==================
*/
static ID_INLINE bool R_CallbackAlreadyCurrent( const idRenderEntityLocal* def, bool hasView )
{
	if( hasView && tr.viewDef != NULL && def->callbackViewCount == tr.viewCount )
	{
		return true;
	}
	if( def->parms.poseSortKey != 0 && def->callbackFrameCount == tr.frameCount )
	{
		const int curGameTime = R_GetEntityCurrentGameTime( def, tr.viewDef );
		if( curGameTime >= 0 && def->callbackGameTime == curGameTime )
		{
			const uint64 curPose = R_ReadEntityPoseVersion( &def->parms );
			const uint64 expectedPose = ( def->dynamicModel != NULL ) ? def->lastBuiltPoseVersion : def->lastCallbackPoseVersion;
			if( curPose != 0 && curPose == expectedPose )
			{
				return true;
			}
		}
	}
	return false;
}

/*
==================
R_FinishEntityDefCallbackPhaseB

Serial post-callback validation, Contract 2.4 portal-sky callbackFrameCount stamp, poseDirty
invalidation, volumetric fog notification, and cullHot sync.
==================
*/
static void R_FinishEntityDefCallbackPhaseB( idRenderEntityLocal* def, const idBounds& oldBounds, bool updated, bool hasView )
{
	tr.pc.c_entityDefCallbacks++;

	if( def->parms.hModel == NULL )
	{
		common->Error( "R_FinishEntityDefCallbackPhaseB: dynamic entity callback didn't set model" );
	}

	if( r_checkBounds.GetBool() )
	{
		if(	oldBounds[0][0] > def->localReferenceBounds[0][0] + CHECK_BOUNDS_EPSILON ||
				oldBounds[0][1] > def->localReferenceBounds[0][1] + CHECK_BOUNDS_EPSILON ||
				oldBounds[0][2] > def->localReferenceBounds[0][2] + CHECK_BOUNDS_EPSILON ||
				oldBounds[1][0] < def->localReferenceBounds[1][0] - CHECK_BOUNDS_EPSILON ||
				oldBounds[1][1] < def->localReferenceBounds[1][1] - CHECK_BOUNDS_EPSILON ||
				oldBounds[1][2] < def->localReferenceBounds[1][2] - CHECK_BOUNDS_EPSILON )
		{
			common->Printf( "entity %i callback extended reference bounds\n", def->index );
		}
	}

	const uint64 curPose = R_ReadEntityPoseVersion( &def->parms );
	const int curGameTime = R_GetEntityCurrentGameTime( def, tr.viewDef );

	// Contract 2.4: stamp callbackFrameCount ONLY for animator-backed defs (poseSortKey != 0)
	// so portal-sky / multi-view SmokeParticles (poseSortKey == 0) still rebuild per view.
	def->callbackGameTime = curGameTime;
	if( def->parms.poseSortKey != 0 )
	{
		def->callbackFrameCount = tr.frameCount;
		def->lastCallbackPoseVersion = curPose;
	}
	if( hasView && tr.viewDef != NULL )
	{
		def->callbackViewCount = tr.viewCount;
	}

	const bool poseDirty = updated || ( curPose != def->lastBuiltPoseVersion ) || ( curPose == 0 && def->dynamicModel != NULL );
	if( poseDirty )
	{
		R_VolumetricFogCasterChanged( def );
		R_ClearEntityDefDynamicModel( def );
	}
	if( def->world != NULL && def->world->cullHot != NULL )
	{
		def->world->SyncEntityCullHotDynamicModel( def );
	}
}

/*
==================
R_EnsureEntityDefCallback

Direct/serial entry point carrying identical poseDirty + Phase B side effects as
R_RunViewEntityCallbacks. Safe to call inside parallel R_AddSingleModel after
R_RunViewEntityCallbacks (hits R_CallbackAlreadyCurrent with zero mutation).
==================
*/
bool R_EnsureEntityDefCallback( idRenderEntityLocal* def, const renderView_t* view )
{
	if( def == NULL || def->parms.callback == NULL )
	{
		return false;
	}
	const bool hasView = ( view != NULL && tr.viewDef != NULL );
	if( R_CallbackAlreadyCurrent( def, hasView ) )
	{
		return false;
	}

	// If this fires, R_ViewEntityNeedsCallback missed a def that R_AddSingleModel_Core reached.
	assert( !s_inParallelModelLanes );

	SCOPED_PROFILE_EVENT( "R_EnsureEntityDefCallback" );
	const idBounds oldBounds = def->localReferenceBounds;
	const bool updated = def->parms.callback( &def->parms, view );
	R_FinishEntityDefCallbackPhaseB( def, oldBounds, updated, hasView );
	return updated;
}

/*
===================
R_EntityDefDynamicModel

This is also called by the game code for idRenderWorldLocal::ModelTrace(), and idRenderWorldLocal::Trace() which is bad for performance...

Issues a deferred entity callback if necessary.
If the model isn't dynamic, it returns the original.
Returns the cached dynamic model if present, otherwise creates it.
===================
*/
idRenderModel* R_EntityDefDynamicModel( idRenderEntityLocal* def )
{
	const uint64 prePose = R_ReadEntityPoseVersion( &def->parms );
	const bool preHasView = ( tr.viewDef != NULL );
	if( def->dynamicModel != NULL &&
		tr.frameCount > 0 &&
		def->dynamicModelFrameCount == tr.frameCount &&
		!r_showSkel.GetInteger() &&
		( prePose == 0 || prePose == def->lastBuiltPoseVersion ) &&
		( def->parms.callback == NULL || R_CallbackAlreadyCurrent( def, preHasView ) ) )
	{
		return def->dynamicModel;
	}

	const bool trackSkinScope = ( def->parms.numJoints > 0 ) && ( R_SkinProfileFrontendMode() > 0 );
	skinInstScope_t skinScope( trackSkinScope );

	// allow deferred entities to construct themselves if not already ensured by R_RunViewEntityCallbacks / caller
	bool callbackUpdate = false;
	if( def->parms.callback != NULL )
	{
		const renderView_t* activeView = ( tr.viewDef != NULL ) ? &tr.viewDef->renderView : NULL;
		callbackUpdate = R_EnsureEntityDefCallback( def, activeView );
	}

	idRenderModel* model = def->parms.hModel;

	if( model == NULL )
	{
		common->Error( "R_EntityDefDynamicModel: NULL model" );
		return NULL;
	}

	if( model->IsDynamicModel() == DM_STATIC )
	{
		def->dynamicModel = NULL;
		def->dynamicModelFrameCount = 0;
		def->dynamicModelGameTime = -1;
		def->lastBuiltPoseVersion = 0;
		def->sharedJointsValid = false;
		def->sharedJointsPoseVersion = 0;
		if( unlikely( trackSkinScope ) )
		{
			R_SkinProfileRecordInst( SKIN_INST_CALLBACK, 0, skinScope.Finish() );
		}
		return model;
	}

	const int curGameTime = R_GetEntityCurrentGameTime( def, tr.viewDef );
	const bool dynTimeCurrent = ( tr.frameCount > 0 ) ? ( def->dynamicModelFrameCount == tr.frameCount ) : ( curGameTime >= 0 && def->dynamicModelGameTime == curGameTime );
	const uint64 postPose = R_ReadEntityPoseVersion( &def->parms );
	const bool hasPoseData = ( def->parms.joints != NULL && def->parms.numJoints > 0 );
	const bool poseMismatch = ( def->dynamicModel != NULL ) &&
		( ( postPose != def->lastBuiltPoseVersion ) || ( postPose == 0 && ( hasPoseData || def->parms.callback != NULL ) ) );

	// continously animating models (particle systems, etc) will have their snapshot updated every single view
	if( ( model->IsDynamicModel() == DM_CONTINUOUS && !dynTimeCurrent ) ||
		( def->dynamicModel != NULL && r_showSkel.GetInteger() != 0 ) ||
		poseMismatch )
	{
		R_ClearEntityDefDynamicModel( def );
	}
	// a kept snapshot of a skinned model built in the other skinning mode would be drawn in its bind pose, or skinned
	// twice: build it again. The cvar changes only between frames ( console commands run before the game thread starts )
	else if( def->dynamicModel != NULL && def->parms.numJoints > 0 && def->dynamicModelGpuSkinned != r_useGPUSkinning.GetBool() )
	{
		R_ClearEntityDefDynamicModel( def );
	}

	// if we don't have a snapshot of the dynamic model, generate it now
	if( def->dynamicModel == NULL )
	{
		SCOPED_PROFILE_EVENT( "InstantiateDynamicModel" );

		// instantiate the snapshot of the dynamic model, possibly reusing memory from the cached snapshot
		def->cachedDynamicModel = model->InstantiateDynamicModel( &def->parms, tr.viewDef, def->cachedDynamicModel );
		def->dynamicModelGpuSkinned = r_useGPUSkinning.GetBool();

		if( def->cachedDynamicModel != NULL && r_checkBounds.GetBool() && !( def->dynamicModelGpuSkinned && def->parms.numJoints > 0 ) )
		{
			idBounds b = def->cachedDynamicModel->Bounds();
			if(	b[0][0] < def->localReferenceBounds[0][0] - CHECK_BOUNDS_EPSILON ||
					b[0][1] < def->localReferenceBounds[0][1] - CHECK_BOUNDS_EPSILON ||
					b[0][2] < def->localReferenceBounds[0][2] - CHECK_BOUNDS_EPSILON ||
					b[1][0] > def->localReferenceBounds[1][0] + CHECK_BOUNDS_EPSILON ||
					b[1][1] > def->localReferenceBounds[1][1] + CHECK_BOUNDS_EPSILON ||
					b[1][2] > def->localReferenceBounds[1][2] + CHECK_BOUNDS_EPSILON )
			{
				common->Printf( "entity %i dynamic model exceeded reference bounds\n", def->index );
			}
		}

		def->dynamicModel = def->cachedDynamicModel;
		def->dynamicModelFrameCount = tr.frameCount;
		def->dynamicModelGameTime = curGameTime;
		def->lastBuiltPoseVersion = postPose;
		const idRenderModelStatic* dynStatic = ( def->dynamicModel != NULL ) ? def->dynamicModel->AsStaticModel() : NULL;
		if( dynStatic != NULL && dynStatic->jointsInverted != NULL && dynStatic->numInvertedJoints > 0 && postPose != 0 )
		{
			def->sharedJointsValid = true;
			def->sharedJointsPoseVersion = postPose;
		}
		else
		{
			def->sharedJointsValid = false;
			def->sharedJointsPoseVersion = 0;
		}
	}
	else
	{
		// Cached dynamic model survived keepCachedPose with matching poseVersion: mark current for this frame.
		def->dynamicModelFrameCount = tr.frameCount;
		def->dynamicModelGameTime = curGameTime;
	}

	// WP-RR6 (R-19): modelDepthHack is computed per-view in R_ComputeViewModelDepthHack instead of mutating def->parms.modelDepthHack.
	if( callbackUpdate && def->world != NULL && def->world->cullHot != NULL )
	{
		def->world->SyncEntityCullHotDynamicModel( def );
	}

	if( unlikely( trackSkinScope ) )
	{
		R_SkinProfileRecordInst( SKIN_INST_CALLBACK, 0, skinScope.Finish() );
	}

	return def->dynamicModel;
}


// =========================================================================
// WP-F1 + WP-AD2 B2.3: Two-Phase Parallel R_RunViewEntityCallbacks & R_RunPoseBatchJob
// =========================================================================

struct alignas( 64 ) poseUpdatedSlot_t
{
	byte	flag;
	byte	pad[63];
};

struct alignas( 64 ) poseBatchJob_t
{
	idRenderEntityLocal**	defs;
	poseUpdatedSlot_t*		updated;
	const renderView_t*		renderView;
	int						count;
};

static void R_RunPoseBatchJob( poseBatchJob_t* job )
{
	const renderView_t* view = job->renderView;
	for( int i = 0; i < job->count; i++ )
	{
		idRenderEntityLocal* def = job->defs[ i ];
		job->updated[ i ].flag = def->parms.callback( &def->parms, view ) ? 1 : 0;
	}
}

REGISTER_PARALLEL_JOB( R_RunPoseBatchJob, "R_RunPoseBatchJob" );

static ID_INLINE bool R_ViewEntityNeedsCallback( const viewDef_t* viewDef, const viewEntity_t* vEntity )
{
	if( vEntity == NULL || vEntity->isGuiSurface || vEntity->entityDef == NULL )
	{
		return false;
	}
	const idRenderEntityLocal* def = vEntity->entityDef;
	if( def->parms.callback == NULL )
	{
		return false;
	}
	// Mirror R_AddSingleModel_Core xrayIndex filter
	if( viewDef->isXraySubview && def->parms.xrayIndex == 1 )
	{
		return false;
	}
	else if( !viewDef->isXraySubview && def->parms.xrayIndex == 2 )
	{
		return false;
	}
	// Mirror R_AddSingleModel_Core shadow-only zero-contact cull
	const bool modelIsVisible = !vEntity->scissorRect.IsEmpty();
	if( !modelIsVisible )
	{
		const renderEntity_t* renderEntity = &def->parms;
		const bool mayInteractOrShadow = ( renderEntity->hModel == NULL ||
				renderEntity->hModel->ModelHasInteractingSurfaces() ||
				renderEntity->hModel->ModelHasShadowCastingSurfaces() );
		if( !mayInteractOrShadow )
		{
			return false;
		}
		if( viewDef->hasPreContactedLights )
		{
			if( vEntity->numPreContactedLights == 0 )
			{
				return false;
			}
		}
		else
		{
			bool anyContact = false;
			const int entityIndex = def->index;
			for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
			{
				if( vLight->scissorRect.IsEmpty() )
				{
					continue;
				}
				if( vLight->entityInteractionState != NULL )
				{
					if( vLight->entityInteractionState[ entityIndex ] == viewLight_t::INTERACTION_YES )
					{
						anyContact = true;
						break;
					}
				}
				else if( vLight->lightDef->globalLightBounds.IntersectsBounds( def->globalReferenceBounds ) )
				{
					anyContact = true;
					break;
				}
			}
			if( !anyContact )
			{
				return false;
			}
		}
	}
	return !R_CallbackAlreadyCurrent( def, true );
}

void R_RunViewEntityCallbacks( viewDef_t* viewDef )
{
	if( viewDef == NULL )
	{
		return;
	}

	SCOPED_PROFILE_EVENT( "R_RunViewEntityCallbacks" );

	int numCands = 0;
	for( viewEntity_t* vEntity = viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
	{
		if( R_ViewEntityNeedsCallback( viewDef, vEntity ) )
		{
			numCands++;
		}
	}
	if( numCands == 0 )
	{
		return;
	}

	struct poseCand_t
	{
		idRenderEntityLocal*	def;
		uintptr_t				cbAddr;
		int						entityNum;
		uint32					poseSortKey;
		int						origIdx;
		bool					isAnim;
	};
	struct poseGroup_t
	{
		int		startCand;
		int		count;
		uint32	sortKey;
		int		minOrigIdx;
		int		orderedStart;
		bool	isAnim;
	};

	poseCand_t* cands = ( poseCand_t* )R_FrameAlloc( numCands * ( int )sizeof( poseCand_t ), FRAME_ALLOC_UNKNOWN );
	idRenderEntityLocal** origDefs = ( idRenderEntityLocal** )R_FrameAlloc( numCands * ( int )sizeof( idRenderEntityLocal* ), FRAME_ALLOC_UNKNOWN );
	idBounds* savedBounds = ( idBounds* )R_FrameAlloc( numCands * ( int )sizeof( idBounds ), FRAME_ALLOC_UNKNOWN );
	int* origToOrdered = ( int* )R_FrameAlloc( numCands * ( int )sizeof( int ), FRAME_ALLOC_UNKNOWN );

	int candIdx = 0;
	for( viewEntity_t* vEntity = viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
	{
		if( !R_ViewEntityNeedsCallback( viewDef, vEntity ) )
		{
			continue;
		}
		idRenderEntityLocal* def = vEntity->entityDef;
		poseCand_t& c = cands[ candIdx ];
		c.def = def;
		c.cbAddr = ( uintptr_t )def->parms.callback;
		c.entityNum = def->parms.entityNum;
		c.poseSortKey = def->parms.poseSortKey;
		c.origIdx = candIdx;
		c.isAnim = ( def->parms.poseSortKey != 0 && def->parms.entityNum >= 0 );
		origDefs[ candIdx ] = def;
		savedBounds[ candIdx ] = def->localReferenceBounds;
		candIdx++;
	}

	// Group animator-backed defs by (callback, entityNum) preserving original viewEntity order within each group.
	// Non-animator callbacks stay isolated as single-def groups so they execute in parallel in Phase A.
	std::sort( cands, cands + numCands, []( const poseCand_t& a, const poseCand_t& b ) -> bool
	{
		if( a.isAnim != b.isAnim )
		{
			return a.isAnim;
		}
		if( a.isAnim )
		{
			if( a.cbAddr != b.cbAddr )
			{
				return a.cbAddr < b.cbAddr;
			}
			if( a.entityNum != b.entityNum )
			{
				return a.entityNum < b.entityNum;
			}
		}
		return a.origIdx < b.origIdx;
	} );

	poseGroup_t* groups = ( poseGroup_t* )R_FrameAlloc( numCands * ( int )sizeof( poseGroup_t ), FRAME_ALLOC_UNKNOWN );
	int numGroups = 0;
	int numAnimGroups = 0;
	for( int i = 0; i < numCands; )
	{
		poseGroup_t& g = groups[ numGroups++ ];
		g.startCand = i;
		g.isAnim = cands[ i ].isAnim;
		g.sortKey = g.isAnim ? cands[ i ].poseSortKey : 0u;
		g.minOrigIdx = cands[ i ].origIdx;
		g.orderedStart = 0;
		int count = 1;
		if( g.isAnim )
		{
			numAnimGroups++;
			while( ( i + count ) < numCands && cands[ i + count ].isAnim &&
				cands[ i + count ].cbAddr == cands[ i ].cbAddr &&
				cands[ i + count ].entityNum == cands[ i ].entityNum )
			{
				count++;
			}
		}
		g.count = count;
		i += count;
	}

	const bool sortGroups = r_poseBatchSort.GetBool();
	if( sortGroups )
	{
		std::sort( groups, groups + numGroups, []( const poseGroup_t& a, const poseGroup_t& b ) -> bool
		{
			if( a.isAnim != b.isAnim )
			{
				return a.isAnim;
			}
			if( a.sortKey != b.sortKey )
			{
				return a.sortKey < b.sortKey;
			}
			return a.minOrigIdx < b.minOrigIdx;
		} );
	}
	else
	{
		std::sort( groups, groups + numGroups, []( const poseGroup_t& a, const poseGroup_t& b ) -> bool
		{
			return a.minOrigIdx < b.minOrigIdx;
		} );
	}

	idRenderEntityLocal** orderedDefs = ( idRenderEntityLocal** )R_FrameAlloc( numCands * ( int )sizeof( idRenderEntityLocal* ), FRAME_ALLOC_UNKNOWN );
	poseUpdatedSlot_t* updatedFlags = ( poseUpdatedSlot_t* )R_ClearedFrameAlloc( numCands * ( int )sizeof( poseUpdatedSlot_t ), FRAME_ALLOC_UNKNOWN );
	int outCursor = 0;
	for( int g = 0; g < numGroups; g++ )
	{
		groups[ g ].orderedStart = outCursor;
		for( int j = 0; j < groups[ g ].count; j++ )
		{
			const poseCand_t& c = cands[ groups[ g ].startCand + j ];
			orderedDefs[ outCursor ] = c.def;
			origToOrdered[ c.origIdx ] = outCursor;
			outCursor++;
		}
	}

	// Phase A: parallel worker jobs execute ONLY def->parms.callback(&def->parms, &viewDef->renderView).
	const renderView_t* activeView = &viewDef->renderView;
	if( r_useParallelAddModels.GetBool() && numGroups > 1 )
	{
		poseBatchJob_t* jobs = ( poseBatchJob_t* )R_FrameAlloc( numGroups * ( int )sizeof( poseBatchJob_t ), FRAME_ALLOC_UNKNOWN );
		int numJobs = 0;
		const int animGroupsPerJob = ( sortGroups && numAnimGroups > 16 ) ? idMath::ClampInt( 1, 8, ( numAnimGroups + 15 ) / 16 ) : 1;

		for( int g = 0; g < numGroups; )
		{
			const int startDef = groups[ g ].orderedStart;
			int defCount = groups[ g ].count;
			if( groups[ g ].isAnim && animGroupsPerJob > 1 )
			{
				int packed = 1;
				while( packed < animGroupsPerJob && ( g + packed ) < numGroups && groups[ g + packed ].isAnim )
				{
					defCount += groups[ g + packed ].count;
					packed++;
				}
				g += packed;
			}
			else
			{
				g++;
			}

			poseBatchJob_t& job = jobs[ numJobs++ ];
			job.defs = orderedDefs + startDef;
			job.updated = updatedFlags + startDef;
			job.renderView = activeView;
			job.count = defCount;
			tr.frontEndJobList->AddJob( ( jobRun_t )R_RunPoseBatchJob, &job );
		}

		tr.frontEndJobList->Submit();
		tr.frontEndJobList->Wait();
	}
	else
	{
		for( int i = 0; i < numCands; i++ )
		{
			idRenderEntityLocal* def = orderedDefs[ i ];
			updatedFlags[ i ].flag = def->parms.callback( &def->parms, activeView ) ? 1 : 0;
		}
	}

	// Phase B: serial post-pass in deterministic viewEntity order (fog, dynamic model invalidation, cullHot, tr.pc).
	for( int k = 0; k < numCands; k++ )
	{
		idRenderEntityLocal* def = origDefs[ k ];
		const bool updated = ( updatedFlags[ origToOrdered[ k ] ].flag != 0 );
		R_FinishEntityDefCallbackPhaseB( def, savedBounds[ k ], updated, true );
	}
}

/*
=================
R_LinkDrawSurfToView

Als called directly by GuiModel
=================
*/
void R_LinkDrawSurfToView( drawSurf_t* drawSurf, viewDef_t* viewDef )
{
	// if it doesn't fit, resize the list
	if( viewDef->numDrawSurfs == viewDef->maxDrawSurfs )
	{
		drawSurf_t** old = viewDef->drawSurfs;
		int count;

		if( viewDef->maxDrawSurfs == 0 )
		{
			viewDef->maxDrawSurfs = INITIAL_DRAWSURFS;
			count = 0;
		}
		else
		{
			count = viewDef->maxDrawSurfs * sizeof( viewDef->drawSurfs[0] );
			viewDef->maxDrawSurfs *= 2;
		}
		viewDef->drawSurfs = ( drawSurf_t** )R_FrameAlloc( viewDef->maxDrawSurfs * sizeof( viewDef->drawSurfs[0] ), FRAME_ALLOC_DRAW_SURFACE_POINTER );
		memcpy( viewDef->drawSurfs, old, count );
	}

	drawSurf->pprPanelId = 0;
	viewDef->drawSurfs[viewDef->numDrawSurfs] = drawSurf;
	viewDef->numDrawSurfs++;

	// ---- TRACK J ( WP-J32 ): whether the view draws a reader of the first copy of the screen; a view above factor 1 makes
	// that copy only then ( RenderBackend.cpp ) ----
	if( drawSurf->material != NULL && drawSurf->material->ReadsSceneCopy() )
	{
		viewDef->readsSceneCopy = true;
	}
	if( drawSurf->material != NULL && drawSurf->material->ReadsCurrentRender() )
	{
		viewDef->readsCurrentRender = true;
	}
	// ---- END TRACK J ----
	// ---- TRACK K ( WP-K4 ): the view holds a surface that opts in to screen-space reflections; without it the back end
	// records none of their passes. A translucent one is not in the G-buffer and does not count ----
	// WP-RR11: opaque non-depth-hacked surfaces carrying world-atlas splats also enable SSR so wet blood/acid/oil puddles reflect on normal floors!
	if( drawSurf->material != NULL && drawSurf->material->Coverage() != MC_TRANSLUCENT
			&& drawSurf->space != NULL && !drawSurf->space->isGuiSurface && !drawSurf->space->weaponDepthHack
			&& drawSurf->space->modelDepthHack == 0.0f
			&& ( drawSurf->material->TestMaterialFlag( MF_SSR ) || ( ( drawSurf->surfFlags & SURF_FLAG_HAS_SPLATS ) != 0 ) ) )
	{
		viewDef->ssrSurfaces = true;
	}
	// WP-K6: the blood / glass SSR stage reads the chain, so a view that draws it builds the chain ( not a GUI's )
	// review K-b ( Neon's K6 review, 10 ): nor a depth-hacked one, which the back end draws in the probe form
	extern idCVar r_stagePassOptimize;
	if( drawSurf->material != NULL )
	{
		const bool optStages = r_stagePassOptimize.GetBool();
		const bool activeBlood = optStages ? drawSurf->material->HasActiveSsrBloodStage( drawSurf->shaderRegisters ) : drawSurf->material->HasSsrBloodStage();
		const bool activeGlass = optStages ? drawSurf->material->HasActiveSsrGlassStage( drawSurf->shaderRegisters ) : drawSurf->material->HasSsrGlassStage();
		const bool activeGlassPbr = r_glassPbr.GetBool() && drawSurf->material->IsGlassPbr() && !drawSurf->material->GetGlassPbrParms().useCustomCube;
		if( activeBlood || activeGlass || activeGlassPbr )
		{
			if( activeBlood || activeGlass )
			{
				viewDef->hasBumpyEnv2 = true;
			}
			if( drawSurf->space != NULL && !drawSurf->space->isGuiSurface
					&& !drawSurf->space->weaponDepthHack && drawSurf->space->modelDepthHack == 0.0f )
			{
				if( activeBlood )
				{
					viewDef->ssrBlood = true;
				}
				if( activeGlass || activeGlassPbr )
				{
					viewDef->ssrGlass = true;
				}
			}
		}
	}
	// ---- TRACK K end ----
	// ---- WP-DEC1 ( Wave 3A / H5 ): the view draws a decalNormals stamp, so the back end has to run the
	// _currentNormals pass before GTAO and SSR. A GUI or depth-hacked surface is not in the G-buffer and does not count ----
	if( drawSurf->material != NULL && drawSurf->material->TestMaterialFlag( MF_DECAL_NORMALS )
			&& drawSurf->space != NULL && !drawSurf->space->isGuiSurface
			&& !drawSurf->space->weaponDepthHack && drawSurf->space->modelDepthHack == 0.0f )
	{
		viewDef->hasDecalNormals = true;
		if( drawSurf->material->GetDecalRoughness() >= 0.0f )
		{
			viewDef->hasDecalRoughness = true;
		}
	}
	// ---- END WP-DEC1 ----
	// ---- WP-PPR0..2 ( Wave 3C ): flag opaque and translucent MF_PPR views ( excluding GUI & depth-hacked surfaces ) ----
	if( drawSurf->material != NULL && drawSurf->material->TestMaterialFlag( MF_PPR )
			&& drawSurf->space != NULL && !drawSurf->space->isGuiSurface
			&& !drawSurf->space->weaponDepthHack && drawSurf->space->modelDepthHack == 0.0f )
	{
		if( drawSurf->material->Coverage() == MC_TRANSLUCENT )
		{
			if( drawSurf->material->GetSort() >= SS_FAR )
			{
				viewDef->pprTranslucentSurfaces = true;
			}
		}
		else
		{
			viewDef->pprOpaqueSurfaces = true;
		}
	}
	// ---- END WP-PPR0..2 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) ----
	if( drawSurf->material != NULL && drawSurf->material->TestMaterialFlag( MF_SSS ) )
	{
		viewDef->hasSssSurfaces = true;
	}
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ): track refractive / frosted / hero-mirror surfaces ----
	if( drawSurf->material != NULL && drawSurf->material->TestMaterialFlag( MF_REFRACT )
			&& drawSurf->numIndexes > 0
			&& drawSurf->material->GetSort() >= SS_FAR
			&& !drawSurf->material->SuppressInSubview()
			&& !drawSurf->material->IsPortalSky() )
	{
		const int refractIdx = drawSurf->material->GetRefractStageIndex();
		const bool canEvalCond = r_stagePassOptimize.GetBool() && drawSurf->shaderRegisters != NULL
								 && refractIdx >= 0 && refractIdx < drawSurf->material->GetNumStages();
		const shaderStage_t* refractStage = canEvalCond ? drawSurf->material->GetStage( refractIdx ) : NULL;
		if( !canEvalCond || drawSurf->shaderRegisters[refractStage->conditionRegister] != 0.0f )
		{
			viewDef->hasRefractSurfaces = true;
			if( drawSurf->material->RefractUsesFrost() )
			{
				bool frostActive = true;
				if( canEvalCond && refractStage->newStage != NULL && refractStage->newStage->numVertexParms > 1 )
				{
					const int fReg = refractStage->newStage->vertexParms[1][3];
					if( fReg >= 0 )
					{
						frostActive = ( drawSurf->shaderRegisters[fReg] > 0.0f );
					}
				}
				if( r_glassPbr.GetBool() && drawSurf->material->IsGlassPbr() )
				{
					const glassPbrParms_t& gp = drawSurf->material->GetGlassPbrParms();
					frostActive = ( gp.maskEncoding != GLASS_MASK_NONE || gp.dirtMode == GLASS_DIRT_FILTER || gp.normalRegime == GLASS_NORM_CRACK_SHARD );
				}
				if( frostActive )
				{
					viewDef->hasRefractFrostSurfaces = true;
				}
			}
			if( drawSurf->material->HasRefractMirror() )
			{
				viewDef->hasRefractMirrorSurfaces = true;
			}
		}
	}
	// ---- END WP-J15 & WP-J25 ----
	// ---- GX6: track views with at least one fractalMap surface for O(1) idle skip ----
	if( drawSurf->material != NULL && drawSurf->material->HasFractalMap() )
	{
		viewDef->hasFractalSurfaces = true;
	}
	// ---- END GX6 ----
	// ---- WP-DL1 ( Wave 3D ): flag views carrying brush-blended decal projections for frame snapshot ----
	if( ( drawSurf->surfFlags & SURF_FLAG_DECAL_PROJ ) != 0 && drawSurf->decalProjId != 0 )
	{
		viewDef->hasDecalProjSurfaces = true;
	}
	// ---- END WP-DL1 ----
}

/*
===================
R_AddModels

The end result of running this is the addition of drawSurf_t to the
tr.viewDef->drawSurfs[] array and light link chains, along with
frameData and vertexCache allocations to support the drawSurfs.
===================
*/
void R_AddModels()
{
	SCOPED_PROFILE_EVENT( "R_AddModels" );

	const bool feCensus = r_frontendCensus.GetBool();
	uint64 feStartTicks = 0;
	if( unlikely( feCensus ) )
	{
		R_FrontendCensusCacheClockHz();
		feStartTicks = ( uint64 )Sys_GetClockTicks();
	}

	//puncho - capture diagnostic cvars once; no projection work with stats disabled.
	const int skinProfileMode = R_SkinProfileFrontendMode();
	tr.viewDef->shadowSideStats = com_concurrencyStats.GetBool();
	if( tr.viewDef->shadowSideStats )
	{
		//puncho - this is the frontend's FOV; the backend reads the live cvar, so changes can skew this statistic.
		tr.viewDef->shadowSideFrustumFOV = r_shadowMapFrustumFOV.GetFloat();
		// Retain all sides throughout PSX mode, including zero or invalid jitter settings.
		tr.viewDef->shadowSidePSX = r_renderMode.GetInteger() == RENDERMODE_PSX;
	}

	// RB: already done in R_FillMaskedOcclusionBufferWithModels
	// tr.viewDef->viewEntitys = R_SortViewEntities( tr.viewDef->viewEntitys );

	//-------------------------------------------------
	// Go through each view entity that is either visible to the view, or to
	// any light that intersects the view (for shadows).
	//-------------------------------------------------

	// ---- TRACK T ( WP-T2 ) ----
	tr.softParticleQuadsCulled.SetValue( 0 );
	// ---- END TRACK T ----

#if !defined( ID_RETAIL )
	r_ad2ContactedVerifyMismatches.SetValue( 0 );
#endif

	// WP-AD2: Serial 3-pass preContactedLights builder (preserves exact viewDef->viewLights order)
	tr.viewDef->hasPreContactedLights = false;
	tr.viewDef->worldSpace.preSkinEntityKey = 0;
	tr.viewDef->worldSpace.preSkinPoseVersion = 0;
	tr.viewDef->worldSpace.preSkinModelId = 0;
	tr.viewDef->worldSpace.preSkinGeomGen = 0;
	tr.viewDef->worldSpace.preSkinEntryIdx = -1;
	for( viewEntity_t* vEntity = tr.viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
	{
		vEntity->preContactedLights = NULL;
		vEntity->numPreContactedLights = 0;
	}

	idRenderWorldLocal* world = static_cast<idRenderWorldLocal*>( tr.viewDef->renderWorld );
	const bool useAreaPack = r_areaEntityPack.GetBool() && world != NULL && world->cullHot != NULL;
	if( useAreaPack && tr.viewDef->lightContactLists != NULL && tr.viewDef->lightContactDefToSlot != NULL )
	{
		bool canUsePreContacted = true;
		for( viewLight_t* vLight = tr.viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			if( vLight->scissorRect.IsEmpty() )
			{
				continue;
			}
			const int lIdx = vLight->lightDef->index;
			if( lIdx < 0 || lIdx >= tr.viewDef->lightContactDefToSlotCap )
			{
				canUsePreContacted = false;
				break;
			}
			const int slot = tr.viewDef->lightContactDefToSlot[ lIdx ];
			if( slot < 0 || slot >= tr.viewDef->numLightContactLists || !tr.viewDef->lightContactLists[ slot ].populated )
			{
				canUsePreContacted = false;
				break;
			}
		}

		if( canUsePreContacted )
		{
			const renderEntityCullHot_t* cullHot = world->cullHot;
			const int cullHotCap = world->cullHotCap;
			const int curViewCount = tr.viewCount;
			int totalPairs = 0;

			// Pass 1: count contacted lights per viewEntity
			for( viewLight_t* vLight = tr.viewDef->viewLights; vLight != NULL; vLight = vLight->next )
			{
				if( vLight->scissorRect.IsEmpty() )
				{
					continue;
				}
				const int slot = tr.viewDef->lightContactDefToSlot[ vLight->lightDef->index ];
				const lightContactList_t& list = tr.viewDef->lightContactLists[ slot ];
				for( const lightContactChunk_t* chunk = list.head; chunk != NULL; chunk = chunk->next )
				{
					for( int ci = 0; ci < chunk->count; ci++ )
					{
						const int eIdx = chunk->entities[ ci ];
						if( eIdx >= 0 && eIdx < cullHotCap && cullHot[ eIdx ].viewCount == curViewCount )
						{
							viewEntity_t* vEnt = cullHot[ eIdx ].viewEntity;
							if( vEnt != NULL )
							{
								vEnt->numPreContactedLights++;
								totalPairs++;
							}
						}
					}
				}
			}

			// Pass 2: single contiguous frame allocation and slice assignment
			if( totalPairs > 0 )
			{
				viewLight_t** pool = ( viewLight_t** )R_FrameAlloc( totalPairs * ( int )sizeof( viewLight_t* ), FRAME_ALLOC_INTERACTION_STATE );
				viewLight_t** cursor = pool;
				for( viewEntity_t* vEnt = tr.viewDef->viewEntitys; vEnt != NULL; vEnt = vEnt->next )
				{
					if( vEnt->numPreContactedLights > 0 )
					{
						vEnt->preContactedLights = cursor;
						cursor += vEnt->numPreContactedLights;
						vEnt->numPreContactedLights = 0;
					}
				}

				// Pass 3: populate slices in exact viewDef->viewLights order
				for( viewLight_t* vLight = tr.viewDef->viewLights; vLight != NULL; vLight = vLight->next )
				{
					if( vLight->scissorRect.IsEmpty() )
					{
						continue;
					}
					const int slot = tr.viewDef->lightContactDefToSlot[ vLight->lightDef->index ];
					const lightContactList_t& list = tr.viewDef->lightContactLists[ slot ];
					for( const lightContactChunk_t* chunk = list.head; chunk != NULL; chunk = chunk->next )
					{
						for( int ci = 0; ci < chunk->count; ci++ )
						{
							const int eIdx = chunk->entities[ ci ];
							if( eIdx >= 0 && eIdx < cullHotCap && cullHot[ eIdx ].viewCount == curViewCount )
							{
								viewEntity_t* vEnt = cullHot[ eIdx ].viewEntity;
								if( vEnt != NULL && vEnt->preContactedLights != NULL )
								{
									vEnt->preContactedLights[ vEnt->numPreContactedLights++ ] = vLight;
								}
							}
						}
					}
				}
			}

			tr.viewDef->hasPreContactedLights = true;
		}
	}

	// WP-F1 + WP-AD2 B2.3: Two-phase entity callbacks strictly after preContactedLights and before model lanes
	R_RunViewEntityCallbacks( tr.viewDef );

	if( r_useParallelAddModels.GetBool() )
	{
		const int batchSize = idMath::ClampInt( 1, 256, r_modelJobBatchSize.GetInteger() );
		if( useAreaPack && batchSize > 1 )
		{
			const renderEntityCullHot_t* cullHot = world->cullHot;
			const int cullHotCap = world->cullHotCap;

			auto isHeavyEntity = [cullHot, cullHotCap]( const viewEntity_t* vEntity ) -> bool
			{
				if( vEntity->isGuiSurface || vEntity->entityDef == NULL )
				{
					return true;
				}
				const int eIdx = vEntity->entityDef->index;
				if( eIdx < 0 || eIdx >= cullHotCap )
				{
					return true;
				}
				const renderEntityCullHot_t& hot = cullHot[ eIdx ];
				return ( ( hot.flags & ( REHF_STATIC_WORLD_MODEL | REHF_DYNAMIC_MODEL | REHF_HAS_CALLBACK ) ) != 0 ) ||
					   ( hot.numSurfaces >= 16 );
			};

			int numLightEntities = 0;
			for( viewEntity_t* vEntity = tr.viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
			{
				if( !isHeavyEntity( vEntity ) )
				{
					numLightEntities++;
				}
			}

			viewEntity_t** lightEntities = NULL;
			addModelBatch_t* batches = NULL;
			if( numLightEntities > 0 )
			{
				const int numBatches = ( numLightEntities + batchSize - 1 ) / batchSize;
				lightEntities = ( viewEntity_t** )R_FrameAlloc( numLightEntities * ( int )sizeof( viewEntity_t* ), FRAME_ALLOC_VIEW_ENTITY );
				batches = ( addModelBatch_t* )R_FrameAlloc( numBatches * ( int )sizeof( addModelBatch_t ), FRAME_ALLOC_VIEW_ENTITY );
			}

			int lightCursor = 0;
			int batchIdx = 0;
			int batchStart = 0;
			for( viewEntity_t* vEntity = tr.viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
			{
				if( isHeavyEntity( vEntity ) )
				{
					tr.frontEndJobList->AddJob( ( jobRun_t )R_AddSingleModel, vEntity );
				}
				else
				{
					lightEntities[ lightCursor++ ] = vEntity;
					if( lightCursor - batchStart == batchSize )
					{
						batches[ batchIdx ].entities = lightEntities + batchStart;
						batches[ batchIdx ].count = batchSize;
						tr.frontEndJobList->AddJob( ( jobRun_t )R_AddModelBatch, &batches[ batchIdx ] );
						batchIdx++;
						batchStart = lightCursor;
					}
				}
			}
			if( lightCursor > batchStart )
			{
				batches[ batchIdx ].entities = lightEntities + batchStart;
				batches[ batchIdx ].count = lightCursor - batchStart;
				tr.frontEndJobList->AddJob( ( jobRun_t )R_AddModelBatch, &batches[ batchIdx ] );
				batchIdx++;
			}
		}
		else
		{
			for( viewEntity_t* vEntity = tr.viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
			{
				tr.frontEndJobList->AddJob( ( jobRun_t )R_AddSingleModel, vEntity );
			}
		}
		s_inParallelModelLanes = true;
		tr.frontEndJobList->Submit();
		tr.frontEndJobList->Wait();
		s_inParallelModelLanes = false;
	}
	else
	{
		for( viewEntity_t* vEntity = tr.viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
		{
			R_AddSingleModel( vEntity );
		}
	}

#if !defined( ID_RETAIL )
	if( unlikely( r_ad2ContactedVerifyMismatches.GetValue() > 0 ) )
	{
		common->Error( "r_areaEntityVerify: contactedLights mismatch on %d viewEntity(s)", r_ad2ContactedVerifyMismatches.GetValue() );
	}
#endif

	// ---- TRACK T ( WP-T2 ) ----
	tr.pc.c_softParticleQuadsCulled += tr.softParticleQuadsCulled.GetValue();
	tr.softParticleQuadsCulled.SetValue( 0 );
	// ---- END TRACK T ----

	//-------------------------------------------------
	// Move the draw surfs to the view.
	//-------------------------------------------------

	tr.viewDef->numDrawSurfs = 0;	// clear the ambient surface list
	tr.viewDef->maxDrawSurfs = 0;	// will be set to INITIAL_DRAWSURFS on R_LinkDrawSurfToView
	tr.viewDef->readsSceneCopy = false;	// TRACK J ( WP-J32 ): set again by R_LinkDrawSurfToView ( a subview copies its parent's )
	tr.viewDef->readsCurrentRender = false;
	tr.viewDef->ssrBlood = false;
	tr.viewDef->ssrGlass = false;
	tr.viewDef->hasBumpyEnv2 = false;
	// ---- WP-DEC1 ( Wave 3A / H5 ): set again by R_LinkDrawSurfToView ----
	tr.viewDef->hasDecalNormals = false;
	tr.viewDef->hasDecalRoughness = false;
	// ---- END WP-DEC1 ----
	// ---- WP-DL1 ( Wave 3D ): reset before linking so subviews never inherit parent snapshot ----
	tr.viewDef->hasDecalProjSurfaces = false;
	tr.viewDef->decalProjRuntimes = NULL;
	tr.viewDef->numDecalProjRuntimes = 0;
	// ---- END WP-DL1 ----
	// ---- WP-PPR0..2 ( Wave 3C ): set again by R_LinkDrawSurfToView ----
	tr.viewDef->pprOpaqueSurfaces = false;
	tr.viewDef->pprTranslucentSurfaces = false;
	// ---- END WP-PPR0..2 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) ----
	tr.viewDef->hasSssSurfaces = false;
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- GX6 ----
	tr.viewDef->hasFractalSurfaces = false;
	// ---- END GX6 ----
	// ---- WP-RR10 ( RR-D6 ): reset per-view wound snapshot before scanning viewEntitys ----
	tr.viewDef->woundRecords = NULL;
	tr.viewDef->numWoundRecords = 0;
	// ---- END WP-RR10 ----

	struct woundPreSkinCand_t
	{
		viewEntity_t*	vEntity;
		float			distSq;
		int				entityIdx;
		int				orderIdx;
		uint8			shadowOnly; // 0 = emitted >= 1 view drawSurf, 1 = shadow/light-only caster
	};
	const bool capWoundedPreSkin = r_skinCompute.GetBool() && r_useGPUSkinning.GetBool() && r_woundCutouts.GetBool();
	const int woundPreSkinCap = capWoundedPreSkin ? Max( 0, r_skinComputeWoundMax.GetInteger() ) : 0;
	const idVec3 viewOrg = tr.viewDef->renderView.vieworg;
	woundPreSkinCand_t stackWoundCands[64];
	woundPreSkinCand_t* woundCands = stackWoundCands;
	int woundCandCap = 64;
	int numWoundCands = 0;

	uint64 poseViewEntities = 0;
	for( viewEntity_t* vEntity = tr.viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
	{
		// WP-U0: serial per-entity 64-bit FNV-1a repeat-pose audit of models instantiated this frame.
		if( unlikely( skinProfileMode >= 2 ) && !vEntity->isGuiSurface && vEntity->entityDef != NULL )
		{
			const idRenderEntityLocal* def = vEntity->entityDef;
			if( def->parms.joints != NULL && def->parms.numJoints > 0 )
			{
				poseViewEntities++;
				if( def->dynamicModel != NULL && def->dynamicModelFrameCount == tr.frameCount )
				{
					R_SkinProfileAuditEntityPose( def->world, def->uniqueId, def->parms.hModel,
												  def->parms.joints, ( size_t )def->parms.numJoints * sizeof( idJointMat ), tr.frameCount );
				}
			}
		}

		//puncho - all model entities passed through R_AddSingleModel above. GUI spaces
		// can be linked separately by EmitSurfaces and have no model-job output to merge.
		if( tr.viewDef->shadowSideStats )
		{
			if( !vEntity->isGuiSurface )
			{
				for( int sideCount = 1; sideCount <= 6; sideCount++ )
				{
					const int pairs = vEntity->shadowSideHist[sideCount - 1];
					tr.pc.c_shadowSidePairs += pairs;
					tr.pc.c_shadowSideTotal += sideCount * pairs;
					tr.pc.c_shadowSideHist[sideCount - 1] += pairs;
				}
			}
		}
		tr.pc.c_contactedCapHits += vEntity->contactedCapHits;
		tr.pc.c_surfLightPairs += vEntity->surfLightPairs;		// track F ( F7a )
		tr.pc.c_lodEntities1 += vEntity->lodLevel == 1;
		tr.pc.c_lodEntities2 += vEntity->lodLevel == 2;
		tr.pc.c_lodEntities3 += vEntity->lodLevel == 3;
		tr.pc.c_lodTrisSaved += vEntity->lodTrisSaved;
		tr.pc.c_lodSwitches += vEntity->lodSwitches;
		tr.pc.c_lodThrash += vEntity->lodThrash;
		tr.pc.c_lodCacheBuilds += vEntity->lodCacheBuilds;
		if( r_showModelLod.GetBool() )
		{
			tr.viewDef->renderWorld->DrawText( va( "LOD %d", vEntity->lodLevel ), vEntity->entityDef->globalReferenceBounds.GetCenter(), 0.2f, colorWhite, tr.viewDef->renderView.viewaxis );
		}
		tr.pc.c_mocIndexes += vEntity->mocIndexes;
		tr.pc.c_mocVerts += vEntity->mocVerts;
		tr.pc.c_mocTests += vEntity->mocTests;
		tr.pc.c_mocCulledSurfaces += vEntity->mocCulled;
		// RB
		const bool emittedAnySurf = ( vEntity->drawSurfs != NULL );
		bool emittedViewSurf = false;
		if( emittedAnySurf )
		{
			tr.pc.c_visibleViewEntities++;
		}

		for( drawSurf_t* ds = vEntity->drawSurfs; ds != NULL; )
		{
			drawSurf_t* next = ds->nextOnLight;
			if( ds->linkChain == NULL )
			{
				emittedViewSurf = true;
				R_LinkDrawSurfToView( ds, tr.viewDef );
			}
			else
			{
				ds->nextOnLight = *ds->linkChain;
				*ds->linkChain = ds;
			}
			ds = next;
		}

		vEntity->drawSurfs = NULL;

		if( !emittedAnySurf )
		{
			// Fully MOC/frustum culled in this view: steal neither pre-skin nor wound slots.
			vEntity->preSkinEntityKey = 0;
			vEntity->preSkinEntryIdx = -1;
			vEntity->woundSlot = 0u;
		}
		else if( capWoundedPreSkin && vEntity->preSkinEntityKey != 0 && vEntity->woundSlot != 0u )
		{
			if( woundPreSkinCap <= 0 )
			{
				// Cap == 0 fast path: keep all on compute pre-skinning, suppress per-view wound cutout.
				vEntity->woundSlot = 0u;
			}
			else
			{
				const idRenderEntityLocal* edef = vEntity->entityDef;
				const idVec3 entPos = ( edef != NULL && !edef->globalReferenceBounds.IsCleared() )
					? edef->globalReferenceBounds.GetCenter()
					: idVec3( vEntity->modelMatrixAbs[12], vEntity->modelMatrixAbs[13], vEntity->modelMatrixAbs[14] );
				const float rawDistSq = ( entPos - viewOrg ).LengthSqr();
				const float distSq = std::isfinite( rawDistSq ) ? rawDistSq : FLT_MAX;

				if( numWoundCands == woundCandCap )
				{
					const int newCap = woundCandCap * 2;
					woundPreSkinCand_t* grown = ( woundPreSkinCand_t* )R_FrameAlloc(
						newCap * ( int )sizeof( woundPreSkinCand_t ), FRAME_ALLOC_VIEW_ENTITY );
					memcpy( grown, woundCands, ( size_t )numWoundCands * sizeof( woundPreSkinCand_t ) );
					woundCands = grown;
					woundCandCap = newCap;
				}

				woundPreSkinCand_t& c = woundCands[numWoundCands];
				c.vEntity    = vEntity;
				c.distSq     = distSq;
				c.entityIdx  = ( edef != NULL ) ? edef->index : INT_MAX;
				c.orderIdx   = numWoundCands;
				c.shadowOnly = emittedViewSurf ? 0u : 1u;
				numWoundCands++;
			}
		}
	}

	if( unlikely( poseViewEntities > 0 ) )
	{
		R_SkinProfileRecordPoseViewEntities( poseViewEntities );
	}

	// Ruling 1A: drop up to closest woundPreSkinCap wounded skinned entities to VS skinning (preSkinEntityKey = 0);
	// keep rank >= woundPreSkinCap on compute pre-skinning and suppress their per-view woundSlot (never mutating entityDef->woundSlot).
	if( numWoundCands > 0 )
	{
		if( numWoundCands <= woundPreSkinCap )
		{
			for( int i = 0; i < numWoundCands; i++ )
			{
				woundCands[i].vEntity->preSkinEntityKey = 0;
				woundCands[i].vEntity->preSkinEntryIdx = -1;
			}
		}
		else
		{
			std::partial_sort(
				woundCands,
				woundCands + woundPreSkinCap,
				woundCands + numWoundCands,
				[]( const woundPreSkinCand_t& a, const woundPreSkinCand_t& b )
				{
					if( a.shadowOnly != b.shadowOnly ) return a.shadowOnly < b.shadowOnly;
					if( a.distSq != b.distSq )         return a.distSq < b.distSq;
					if( a.entityIdx != b.entityIdx )   return a.entityIdx < b.entityIdx;
					return a.orderIdx < b.orderIdx;
				} );
			for( int i = 0; i < woundPreSkinCap; i++ )
			{
				woundCands[i].vEntity->preSkinEntityKey = 0;
				woundCands[i].vEntity->preSkinEntryIdx = -1;
			}
			for( int i = woundPreSkinCap; i < numWoundCands; i++ )
			{
				woundCands[i].vEntity->woundSlot = 0u;
			}
		}
	}

	// ---- WP-RR10 ( RR-D6 ): snapshot active entity wound records into frame memory (0 alloc when unwounded) ----
	if( r_woundCutouts.GetBool() && tr.viewDef->renderWorld != NULL && tr.viewDef->renderWorld->entityWounds.Num() > 1 )
	{
		uint16 maxWoundSlot = 0u;
		for( viewEntity_t* vEntity = tr.viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
		{
			if( vEntity->woundSlot > maxWoundSlot )
			{
				maxWoundSlot = vEntity->woundSlot;
			}
		}
		if( maxWoundSlot > 0u )
		{
			const idList<gpuWoundRecord_t, TAG_RENDER>& srcWounds = tr.viewDef->renderWorld->entityWounds;
			const int count = Min( ( int )maxWoundSlot + 1, srcWounds.Num() );
			if( count > 1 )
			{
				gpuWoundRecord_t* snap = ( gpuWoundRecord_t* )R_FrameAlloc( count * ( int )sizeof( gpuWoundRecord_t ), FRAME_ALLOC_UNKNOWN );
				memcpy( snap, srcWounds.Ptr(), ( size_t )count * sizeof( gpuWoundRecord_t ) );
				tr.viewDef->woundRecords = snap;
				tr.viewDef->numWoundRecords = count;
				for( viewEntity_t* vEntity = tr.viewDef->viewEntitys; vEntity != NULL; vEntity = vEntity->next )
				{
					if( ( int )vEntity->woundSlot >= count )
					{
						vEntity->woundSlot = 0u;
					}
				}
			}
		}
	}
	// ---- END WP-RR10 ----

	// ---- WP-DL1 ( Wave 3D ): snapshot referenced decalProjRuntime_t entries into frame memory so backend never reads renderWorld ----
	if( tr.viewDef->hasDecalProjSurfaces && tr.viewDef->renderWorld != NULL )
	{
		uint16 maxWorldId = 0;
		for( int i = 0; i < tr.viewDef->numDrawSurfs; i++ )
		{
			const drawSurf_t* surf = tr.viewDef->drawSurfs[i];
			if( ( surf->surfFlags & SURF_FLAG_DECAL_PROJ ) != 0 && surf->decalProjId > maxWorldId )
			{
				maxWorldId = surf->decalProjId;
			}
		}
		if( maxWorldId > 0 )
		{
			uint16* remap = ( uint16* )R_ClearedFrameAlloc( ( ( int )maxWorldId + 1 ) * ( int )sizeof( uint16 ), FRAME_ALLOC_UNKNOWN );
			int uniqueCount = 0;
			for( int i = 0; i < tr.viewDef->numDrawSurfs; i++ )
			{
				const drawSurf_t* surf = tr.viewDef->drawSurfs[i];
				if( ( surf->surfFlags & SURF_FLAG_DECAL_PROJ ) == 0 || surf->decalProjId == 0 )
				{
					continue;
				}
				const uint16 worldId = surf->decalProjId;
				if( remap[worldId] == 0 && tr.viewDef->renderWorld->GetDecalProjRuntime( worldId ) != NULL )
				{
					remap[worldId] = ( uint16 )( ++uniqueCount );
				}
			}
			if( uniqueCount > 0 )
			{
				decalProjRuntime_t* runtimes = ( decalProjRuntime_t* )R_FrameAlloc( uniqueCount * ( int )sizeof( decalProjRuntime_t ), FRAME_ALLOC_UNKNOWN );
				bool* copied = ( bool* )R_ClearedFrameAlloc( uniqueCount * ( int )sizeof( bool ), FRAME_ALLOC_UNKNOWN );
				for( int i = 0; i < tr.viewDef->numDrawSurfs; i++ )
				{
					drawSurf_t* surf = tr.viewDef->drawSurfs[i];
					if( ( surf->surfFlags & SURF_FLAG_DECAL_PROJ ) == 0 || surf->decalProjId == 0 )
					{
						continue;
					}
					const uint16 viewId = remap[ surf->decalProjId ];
					if( viewId == 0 )
					{
						surf->decalProjId = 0;
						surf->surfFlags &= ~SURF_FLAG_DECAL_PROJ;
						continue;
					}
					if( !copied[ viewId - 1 ] )
					{
						runtimes[ viewId - 1 ] = *tr.viewDef->renderWorld->GetDecalProjRuntime( surf->decalProjId );
						copied[ viewId - 1 ] = true;
					}
					surf->decalProjId = viewId;
				}
				tr.viewDef->decalProjRuntimes = runtimes;
				tr.viewDef->numDecalProjRuntimes = uniqueCount;
			}
			else
			{
				for( int i = 0; i < tr.viewDef->numDrawSurfs; i++ )
				{
					drawSurf_t* surf = tr.viewDef->drawSurfs[i];
					if( ( surf->surfFlags & SURF_FLAG_DECAL_PROJ ) != 0 )
					{
						surf->decalProjId = 0;
						surf->surfFlags &= ~SURF_FLAG_DECAL_PROJ;
					}
				}
			}
		}
	}

	if( unlikely( feCensus ) )
	{
		const uint64 feEndTicks = ( uint64 )Sys_GetClockTicks();
		const uint64 feElapsedTicks = ( feEndTicks > feStartTicks ) ? ( feEndTicks - feStartTicks ) : 0ull;
		R_FrontendCensusAddModelsTotal( feElapsedTicks );
	}
}
