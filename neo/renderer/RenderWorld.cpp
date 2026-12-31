/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Robert Beckebans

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
#include "TraceSkinCache.h"
#include "RenderWorld_lightsets.h"		// TRACK J ( WP-J29 ): lightSetsLightWas_t
// ---- TRACK V: the froxel fog's frontend hooks ----
#include "VolumetricFog.h"
// ---- END TRACK V ----

/*
===================
R_ListRenderLightDefs_f
===================
*/
void R_ListRenderLightDefs_f( const idCmdArgs& args )
{
	int			i;
	idRenderLightLocal*	ldef;

	if( !tr.primaryWorld )
	{
		return;
	}
	int active = 0;
	int	totalRef = 0;
	int	totalIntr = 0;

	for( i = 0; i < tr.primaryWorld->lightDefs.Num(); i++ )
	{
		ldef = tr.primaryWorld->lightDefs[i];
		if( !ldef )
		{
			common->Printf( "%4i: FREED\n", i );
			continue;
		}

		// count up the interactions
		int	iCount = 0;
		for( idInteraction* inter = ldef->firstInteraction; inter != NULL; inter = inter->lightNext )
		{
			iCount++;
		}
		totalIntr += iCount;

		// count up the references
		int	rCount = 0;
		for( areaReference_t* ref = ldef->references; ref; ref = ref->ownerNext )
		{
			rCount++;
		}
		totalRef += rCount;

		common->Printf( "%4i: %3i intr %2i refs %s\n", i, iCount, rCount, ldef->lightShader->GetName() );
		active++;
	}

	common->Printf( "%i lightDefs, %i interactions, %i areaRefs\n", active, totalIntr, totalRef );
}

/*
===================
R_ListRenderEntityDefs_f
===================
*/
void R_CheckOpenAreas_f( const idCmdArgs& args )
{
	if( tr.primaryWorld == NULL )
	{
		common->Printf( "checkOpenAreas: no world\n" );
		return;
	}
	const float guideExtent = args.Argc() > 1 ? Max( 1.0f, ( float )atof( args.Argv( 1 ) ) ) : 4096.0f;
	const int maxLights = args.Argc() > 2 ? Max( 1, atoi( args.Argv( 2 ) ) ) : 64;
	const int maxRefs = args.Argc() > 3 ? Max( 1, atoi( args.Argv( 3 ) ) ) : 1024;
	int overBudget = 0, largeAreas = 0;
	for( int a = 0; a < tr.primaryWorld->numPortalAreas; a++ )
	{
		const portalArea_t& area = tr.primaryWorld->portalAreas[a];
		int refs = 0, lights = 0, occluders = 0;
		for( const areaReference_t* ref = area.entityRefs.areaNext; ref != &area.entityRefs; ref = ref->areaNext )
		{
			refs++;
			const idRenderModel* model = ref->entity->parms.hModel;
			if( model == NULL )
			{
				continue;
			}
			for( int i = 0; i < model->NumSurfaces(); i++ )
			{
				const modelSurface_t* surface = model->Surface( i );
				occluders += surface->shader != NULL && surface->shader->IsOccluder();
			}
		}
		for( const areaReference_t* ref = area.lightRefs.areaNext; ref != &area.lightRefs; ref = ref->areaNext )
		{
			lights += ref->light->LightCastsShadows();
		}
		const idVec3 extent = area.globalBounds[1] - area.globalBounds[0];
		const int64 width = ( int64 )area.lightGrid.lightGridBounds[0] * area.lightGrid.lightGridBounds[2] * 16;
		const int64 height = ( int64 )area.lightGrid.lightGridBounds[1] * 16;
		const bool large = extent.x > guideExtent || extent.y > guideExtent;
		const bool over = lights > maxLights || refs > maxRefs || width > 16384 || height > 16384;
		largeAreas += large;
		overBudget += over;
		if( large || over || occluders )
		{
			common->Printf( "area %d: extent %.0fx%.0f shadowedLights %d refs %d gridPoints %d atlas %lldx%lld occluders %d%s\n",
				a, extent.x, extent.y, lights, refs, area.lightGrid.lightGridPoints.Num(), ( long long )width, ( long long )height, occluders,
				large ? " (extent guidance only)" : "" );
		}
	}
	common->Printf( "checkOpenAreas: %d areas, %d over budget, %d above extent guidance (not enforced)\n", tr.primaryWorld->numPortalAreas, overBudget, largeAreas );
}

void R_ListRenderEntityDefs_f( const idCmdArgs& args )
{
	int			i;
	idRenderEntityLocal*	mdef;

	if( !tr.primaryWorld )
	{
		return;
	}
	int active = 0;
	int	totalRef = 0;
	int	totalIntr = 0;

	for( i = 0; i < tr.primaryWorld->entityDefs.Num(); i++ )
	{
		mdef = tr.primaryWorld->entityDefs[i];
		if( !mdef )
		{
			common->Printf( "%4i: FREED\n", i );
			continue;
		}

		// count up the interactions
		int	iCount = 0;
		for( idInteraction* inter = mdef->firstInteraction; inter != NULL; inter = inter->entityNext )
		{
			iCount++;
		}
		totalIntr += iCount;

		// count up the references
		int	rCount = 0;
		for( areaReference_t* ref = mdef->entityRefs; ref; ref = ref->ownerNext )
		{
			rCount++;
		}
		totalRef += rCount;

		common->Printf( "%4i: %3i intr %2i refs %s\n", i, iCount, rCount, mdef->parms.hModel->Name() );
		active++;
	}

	common->Printf( "total active: %i\n", active );
}

/*
===================
R_ListRenderDefCounts_f

puncho - render defs (2R R4.3): one line for the three lists: the definitions alive, the list's length ( the highest
handle ever given out, plus one; the MAP handles row prints this number ) and the cap
===================
*/
void R_ListRenderDefCounts_f( const idCmdArgs& args )
{
	if( !tr.primaryWorld )
	{
		return;
	}
	const idRenderWorldLocal* world = tr.primaryWorld;
	int entities = 0;
	for( int i = 0; i < world->entityDefs.Num(); i++ )
	{
		entities += world->entityDefs[i] != NULL;
	}
	int lights = 0;
	for( int i = 0; i < world->lightDefs.Num(); i++ )
	{
		lights += world->lightDefs[i] != NULL;
	}
	int probes = 0;
	for( int i = 0; i < world->envprobeDefs.Num(); i++ )
	{
		probes += world->envprobeDefs[i] != NULL;
	}
	common->Printf( "render defs: entities %i alive, length %i, cap %i; lights %i alive, length %i, cap %i; probes %i alive, length %i, cap %i\n",
					entities, world->entityDefs.Num(), MAX_RENDER_ENTITY_DEFS, lights, world->lightDefs.Num(), MAX_RENDER_LIGHT_DEFS,
					probes, world->envprobeDefs.Num(), MAX_RENDER_ENVPROBE_DEFS );
}

/*
===================
idRenderWorldLocal::idRenderWorldLocal
===================
*/
idRenderWorldLocal::idRenderWorldLocal()
{
	lightSets = NULL;		// TRACK J ( WP-J29 )
	worldSplats = NULL;		// WP-RR11
	bprocOwned = NULL;		// WP-BC2
	loadedLightGridHasMapCRC = false;
	loadedLightGridMapCRC = 0;
	loadedLightGridSourceVersion = 0;
	mapName.Clear();
	mapTimeStamp = FILE_NOT_FOUND_TIMESTAMP;

	generateAllInteractionsCalled = false;

	areaNodes = NULL;
	numAreaNodes = 0;

	portalAreas = NULL;
	numPortalAreas = 0;

	doublePortals = NULL;
	numInterAreaPortals = 0;

	nextUniqueId = 1;			// X0 ( D44 ): 0 means "never assigned", so the ids start at 1
	shadowCacheWorldSerial = 0;

	cullHotRaw = NULL;
	cullHot = NULL;
	cullHotCap = 0;
	cullHotReloadGen = -1;

	interactionTable = NULL;
	interactionIndex = NULL;
	interactionIndexLights = NULL;
	interactionIndexCapacity = interactionIndexEntries = 0;
	interactionMaxProbe = interactionLateInserts = interactionGenerateMS = 0;
	interactionIndexSparse = interactionIndexVerify = false;
	interactionMismatches.SetValue( 0 );
	interactionTableWidth = 0;
	interactionTableHeight = 0;
	tightSpotBoundsState = -1;

	// WP-EMISSIVE-LIGHTS (SFX-D13)
	emissiveProxyLightsBuilt = false;
	lightGridHasBakedFile = false;
	lightGridEmissiveProxiesBaked = false;
	emissiveProxyBakeOverride = false;
	emissivePanelDialSerial = 0;
	emissiveProxyCachedPanelSerial = -1;
	emissiveProxyCachedMinArea = -1.0f;
	emissiveProxyCachedMaxSpan = -1.0f;
	emissiveProxyCachedCone = -1.0f;
	emissiveProxyCachedMode = -1;
	emissiveProxyCachedActive = false;
	emissiveProxyCachedScale = -1.0f;
	emissiveProxyCachedLightScale = -1.0f;
	emissiveProxyCachedShadowSoftness = -1.0f;
	emissiveProxyCachedSpecular = false;
	emissiveProxyCachedMaxDist = -1.0f;
	emissiveProxyCachedVolumetric = false;
	emissiveProxyLastUpdateFrame = -1;
	emissiveProxyInteractionsBuilt = false;
	emissiveProxyRebuildPendingFrames = 0;
	emissiveProxyInteractBuildPending = false;
	emissiveProxyCachedIsBake = false;
	emissiveProxyCachedMaterialFrees = -1;

	for( int i = 0; i < decals.Num(); i++ )
	{
		decals[i].entityHandle = -1;
		decals[i].lastStartTime = 0;
		decals[i].decals = new( TAG_MODEL ) idRenderModelDecal();
	}

	for( int i = 0; i < overlays.Num(); i++ )
	{
		overlays[i].entityHandle = -1;
		overlays[i].lastStartTime = 0;
		overlays[i].overlays = new( TAG_MODEL ) idRenderModelOverlay();
	}

	ResetEntityWounds();
}

/*
===================
idRenderWorldLocal::~idRenderWorldLocal
===================
*/
idRenderWorldLocal::~idRenderWorldLocal()
{
	// free all the entityDefs, lightDefs, portals, etc
	FreeWorld();
	FreeCullHot();

	for( int i = 0; i < decals.Num(); i++ )
	{
		delete decals[i].decals;
	}

	for( int i = 0; i < overlays.Num(); i++ )
	{
		delete overlays[i].overlays;
	}
}

/*
=================================================================================

WP-AD2: 64 B CULL HOT ROWS & FORWARD PORTAL AREA ENTITY PACK

=================================================================================
*/

static uint32 R_BuildEntityCullHotFlags( const idRenderEntityLocal* def, uint16& outNumSurfaces )
{
	const renderEntity_t& parms = def->parms;
	const idRenderModel* hModel = parms.hModel;

	uint32 flags = REHF_LIVE;
	uint16 numSurfs = 0;
	dynamicModel_t dynType = DM_STATIC;
	bool isDynamicModel = false;
	bool hasLods = false;
	bool isStaticWorld = false;

	if( hModel != NULL )
	{
		flags |= REHF_HAS_HMODEL;
		isStaticWorld = hModel->IsStaticWorldModel();
		if( isStaticWorld )
		{
			flags |= REHF_STATIC_WORLD_MODEL;
		}
		dynType = hModel->IsDynamicModel();
		isDynamicModel = ( dynType != DM_STATIC );
		if( isDynamicModel )
		{
			flags |= REHF_DYNAMIC_MODEL;
		}
		hasLods = ( hModel->NumLods() > 0 );
		if( hasLods )
		{
			flags |= REHF_HAS_LODS;
		}
		if( hModel->ModelHasShadowCastingSurfaces() )
		{
			flags |= REHF_HAS_SHADOW_SURFS;
		}
		if( hModel->ModelHasInteractingSurfaces() )
		{
			flags |= REHF_HAS_INTERACTING_SURFS;
		}
		const int n = hModel->NumSurfaces();
		numSurfs = ( n <= 0 ) ? ( uint16 )0 : ( ( n > 0xFFFF ) ? ( uint16 )0xFFFF : ( uint16 )n );
	}

	if( parms.noShadow )
	{
		flags |= REHF_NO_SHADOW;
	}
	if( parms.noDynamicInteractions )
	{
		flags |= REHF_NO_DYN_INTERACTIONS;
	}
	if( parms.weaponDepthHack )
	{
		flags |= REHF_WEAPON_DEPTH_HACK;
	}
	if( parms.modelDepthHack != 0.0f || ( hModel != NULL && hModel->DepthHack() != 0.0f ) )
	{
		flags |= REHF_MODEL_DEPTH_HACK;
	}
	if( def->decals != NULL )
	{
		flags |= REHF_HAS_DECALS;
	}
	if( parms.callback != NULL )
	{
		flags |= REHF_HAS_CALLBACK;
	}
	if( parms.cullShadow != 0 )
	{
		flags |= REHF_CULL_SHADOW;
	}
	if( parms.suppressShadowInLightID != 0 )
	{
		flags |= REHF_SHADOW_LIGHT_SUPPRESS;
	}

	// Mirror static shadow-cache eligibility from ShadowCache.cpp (R_ShadowCacheEntityCacheable);
	// dynamic r_distanceCull + cullShadow is evaluated per-view in HotShadowCacheEntityCacheable.
	if( hModel != NULL && !isDynamicModel && !hasLods &&
		parms.callback == NULL && parms.joints == NULL && !parms.noShadow &&
		def->woundSlot == 0u &&
		( parms.entityFlags & ( RE_FLAG_NO_STATIC_SHADOW_CACHE | RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) == 0 &&
		parms.suppressShadowInViewID == 0 && parms.suppressShadowInLightID == 0 )
	{
		flags |= REHF_SHADOW_CACHEABLE_STATIC;
	}

	// WP-RR6 (R-19 / F-09): RT-SSR static/skinned eligibility and MOC occluder candidacy in hot 64-B row.
	if( hModel != NULL && ( parms.entityFlags & ( RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) == 0 )
	{
		if( parms.xrayIndex != 2 )
		{
			if( dynType == DM_STATIC && hModel->AsStaticModel() != NULL &&
				parms.callback == NULL && ( parms.entityFlags & RE_FLAG_NO_STATIC_SHADOW_CACHE ) == 0 )
			{
				flags |= REHF_RT_STATIC_MODEL;
			}
			else if( dynType == DM_CACHED && hModel->NumJoints() > 0 && hModel->NumRtSkinSurfaces() > 0 )
			{
				flags |= REHF_RT_SKINNED_MODEL;
			}
		}

		const bool isStructuralFlagged = parms.callback == NULL && parms.joints == NULL &&
			!isDynamicModel && !hasLods &&
			( parms.entityFlags & RE_FLAG_STRUCTURAL_OCCLUDER ) != 0;
		if( isStaticWorld ||
			isStructuralFlagged ||
			hModel->ModelHasOccluderSurfaces() ||
			( parms.customShader != NULL && parms.customShader->IsOccluder() ) ||
			( parms.customSkin != NULL && parms.customSkin->HasOccluderMapping() ) )
		{
			flags |= REHF_MOC_CANDIDATE;
		}
	}

	outNumSurfaces = numSurfs;
	return flags;
}

void idRenderWorldLocal::EnsureCullHotCapacity( int count )
{
	if( count <= cullHotCap )
	{
		return;
	}

	int newCap = ( cullHotCap > 0 ) ? cullHotCap : 256;
	while( newCap < count )
	{
		newCap <<= 1;
	}

	const size_t allocBytes = ( size_t )newCap * sizeof( renderEntityCullHot_t ) + 64u;
	void* newRaw = Mem_Alloc16( allocBytes, TAG_RENDER );
	if( newRaw == NULL )
	{
		common->FatalError( "idRenderWorldLocal::EnsureCullHotCapacity: Mem_Alloc16 failed (%zu bytes)", allocBytes );
	}
	renderEntityCullHot_t* newHot = ( renderEntityCullHot_t* )( ( ( uintptr_t )newRaw + ( uintptr_t )63u ) & ~uintptr_t( 63u ) );

	if( cullHot != NULL && cullHotCap > 0 )
	{
		memcpy( newHot, cullHot, ( size_t )cullHotCap * sizeof( renderEntityCullHot_t ) );
	}
	memset( newHot + cullHotCap, 0, ( size_t )( newCap - cullHotCap ) * sizeof( renderEntityCullHot_t ) );

	if( cullHotRaw != NULL )
	{
		Mem_Free16( cullHotRaw );
	}
	cullHotRaw = newRaw;
	cullHot = newHot;
	cullHotCap = newCap;
}

void idRenderWorldLocal::FreeCullHot()
{
	if( cullHotRaw != NULL )
	{
		Mem_Free16( cullHotRaw );
		cullHotRaw = NULL;
	}
	cullHot = NULL;
	cullHotCap = 0;
	cullHotReloadGen = -1;
}

void idRenderWorldLocal::SyncEntityCullHot( const idRenderEntityLocal* def )
{
	if( def == NULL || def->index < 0 )
	{
		return;
	}
	EnsureCullHotCapacity( def->index + 1 );

	renderEntityCullHot_t& hot = cullHot[def->index];
	const renderEntity_t& parms = def->parms;

	uint16 numSurfs = 0;
	const uint32 flags = R_BuildEntityCullHotFlags( def, numSurfs );

	hot.globalBounds            = def->globalReferenceBounds;
	hot.maxVisDist              = parms.maxVisDist;
	hot.minVisPixels            = parms.minVisPixels;
	hot.modelDepthHack          = parms.modelDepthHack;
	hot.flags                   = flags;
	hot.suppressSurfaceInViewID = HotPackViewID( parms.suppressSurfaceInViewID );
	hot.allowSurfaceInViewID    = HotPackViewID( parms.allowSurfaceInViewID );
	hot.suppressShadowInViewID  = HotPackViewID( parms.suppressShadowInViewID );
	hot.numSurfaces             = numSurfs;
	hot.viewCount               = def->viewCount;
	hot.cullCountView           = def->cullCountView;
	hot.viewEntity              = def->viewEntity;
}

void idRenderWorldLocal::SyncEntityCullHotDynamicModel( const idRenderEntityLocal* def )
{
	// Called from R_EntityDefDynamicModel (possibly inside parallel R_AddSingleModel jobs):
	// NEVER reallocate cullHot and NEVER touch per-view viewCount / cullCountView / viewEntity or globalBounds.
	if( def == NULL || cullHot == NULL || def->index < 0 || def->index >= cullHotCap )
	{
		return;
	}

	renderEntityCullHot_t& hot = cullHot[def->index];
	const renderEntity_t& parms = def->parms;

	uint16 numSurfs = 0;
	const uint32 flags = R_BuildEntityCullHotFlags( def, numSurfs );

	hot.maxVisDist              = parms.maxVisDist;
	hot.minVisPixels            = parms.minVisPixels;
	hot.modelDepthHack          = parms.modelDepthHack;
	hot.flags                   = flags;
	hot.suppressSurfaceInViewID = HotPackViewID( parms.suppressSurfaceInViewID );
	hot.allowSurfaceInViewID    = HotPackViewID( parms.allowSurfaceInViewID );
	hot.suppressShadowInViewID  = HotPackViewID( parms.suppressShadowInViewID );
	hot.numSurfaces             = numSurfs;
}

void idRenderWorldLocal::SyncEntityCullHotDecalFlag( const idRenderEntityLocal* def )
{
	if( def == NULL || cullHot == NULL || def->index < 0 || def->index >= cullHotCap )
	{
		return;
	}
	if( def->decals != NULL )
	{
		cullHot[def->index].flags |= REHF_HAS_DECALS;
	}
	else
	{
		cullHot[def->index].flags &= ~REHF_HAS_DECALS;
	}
}

void idRenderWorldLocal::ClearEntityCullHot( int index )
{
	if( cullHot == NULL || index < 0 || index >= cullHotCap )
	{
		return;
	}
	memset( &cullHot[index], 0, sizeof( renderEntityCullHot_t ) );
}

void idRenderWorldLocal::SyncAllLiveCullHot()
{
	if( entityDefs.Num() > 0 )
	{
		EnsureCullHotCapacity( entityDefs.Num() );
	}
	for( int i = 0; i < entityDefs.Num(); i++ )
	{
		const idRenderEntityLocal* def = entityDefs[i];
		// Skip unlinked defs (def->entityRefs == NULL): FreeModel() via R_CheckForEntityDefsUsingModel unlinks them
		// before deleting hModel, so dereferencing def->parms.hModel on unlinked defs would be a UAF.
		if( def != NULL && def->entityRefs != NULL )
		{
			SyncEntityCullHot( def );
		}
		else if( cullHot != NULL && i < cullHotCap )
		{
			memset( &cullHot[i], 0, sizeof( renderEntityCullHot_t ) );
		}
	}
	cullHotReloadGen = r_modelReloadGen.GetValue();
}

void idRenderWorldLocal::PackAppendEntityRef( portalArea_t* area, areaReference_t* ref, int entityIndex )
{
	assert( area != NULL && ref != NULL );
	assert( entityIndex >= 0 && entityIndex < MAX_RENDER_ENTITY_DEFS );

	portalAreaEntityPack_t& pack = area->entityPack;
	if( pack.num >= pack.cap && pack.live < pack.num && pack.live * 2 <= pack.cap )
	{
		PackCompactArea( area );
	}
	if( pack.num >= pack.cap )
	{
		const int newCap = ( pack.cap > 0 ) ? ( pack.cap * 2 ) : 32;
		uint32* newEntries = ( uint32* )Mem_Alloc( ( size_t )newCap * sizeof( uint32 ), TAG_RENDER );
		areaReference_t** newRefs = ( areaReference_t** )Mem_Alloc( ( size_t )newCap * sizeof( areaReference_t* ), TAG_RENDER );
		if( pack.num > 0 )
		{
			memcpy( newEntries, pack.entries, ( size_t )pack.num * sizeof( uint32 ) );
			memcpy( newRefs, pack.refs, ( size_t )pack.num * sizeof( areaReference_t* ) );
		}
		if( pack.entries != NULL )
		{
			Mem_Free( pack.entries );
		}
		if( pack.refs != NULL )
		{
			Mem_Free( pack.refs );
		}
		pack.entries = newEntries;
		pack.refs = newRefs;
		pack.cap = newCap;
	}

	const int slot = pack.num++;
	pack.entries[slot] = ( uint32 )entityIndex;
	pack.refs[slot] = ref;
	pack.live++;
	ref->packSlot = slot;
}

void idRenderWorldLocal::PackRemoveEntityRef( portalArea_t* area, areaReference_t* ref )
{
	if( area == NULL || ref == NULL )
	{
		return;
	}
	const int slot = ref->packSlot;
	if( slot < 0 )
	{
		return;
	}

	portalAreaEntityPack_t& pack = area->entityPack;
	assert( slot < pack.num );
	assert( pack.refs[slot] == ref );
	assert( ( pack.entries[slot] & AREA_ENTITY_TOMBSTONE ) == 0 );

	pack.entries[slot] |= AREA_ENTITY_TOMBSTONE;
	pack.refs[slot] = NULL;
	ref->packSlot = -1;
	pack.live--;

	if( pack.live * 2 < pack.num && pack.num >= 32 )
	{
		PackCompactArea( area );
	}
}

void idRenderWorldLocal::PackCompactArea( portalArea_t* area )
{
	if( area == NULL )
	{
		return;
	}
	portalAreaEntityPack_t& pack = area->entityPack;
	int w = 0;
	for( int r = 0; r < pack.num; r++ )
	{
		const uint32 entry = pack.entries[r];
		if( ( entry & AREA_ENTITY_TOMBSTONE ) != 0 )
		{
			continue;
		}
		areaReference_t* ref = pack.refs[r];
		if( w != r )
		{
			pack.entries[w] = entry;
			pack.refs[w] = ref;
			if( ref != NULL )
			{
				ref->packSlot = w;
			}
		}
		w++;
	}
	assert( w == pack.live );
	pack.num = w;
}

void idRenderWorldLocal::FreeAreaEntityPack( portalArea_t* area )
{
	if( area == NULL )
	{
		return;
	}
	portalAreaEntityPack_t& pack = area->entityPack;
	if( pack.entries != NULL )
	{
		Mem_Free( pack.entries );
		pack.entries = NULL;
	}
	if( pack.refs != NULL )
	{
		Mem_Free( pack.refs );
		pack.refs = NULL;
	}
	pack.num = 0;
	pack.cap = 0;
	pack.live = 0;
}

void idRenderWorldLocal::ResetAllAreaEntityPacksKeepBuffers()
{
	if( portalAreas == NULL )
	{
		return;
	}
	for( int i = 0; i < numPortalAreas; i++ )
	{
		portalAreaEntityPack_t& pack = portalAreas[i].entityPack;
		pack.num = 0;
		pack.live = 0;
	}
}

#if !defined( ID_RETAIL )
void idRenderWorldLocal::VerifyAreaEntityPack( const char* where ) const
{
	if( portalAreas == NULL || numPortalAreas <= 0 )
	{
		return;
	}

	const char* tag = ( where != NULL ) ? where : "?";
	int mismatches = 0;
	const int maxLogs = 8;

	for( int a = 0; a < numPortalAreas; a++ )
	{
		const portalArea_t* area = &portalAreas[a];
		const portalAreaEntityPack_t& pack = area->entityPack;
		int p = 0;
		int liveCount = 0;

		for( const areaReference_t* ref = area->entityRefs.areaNext; ref != &area->entityRefs; ref = ref->areaNext )
		{
			while( p < pack.num && ( pack.entries[p] & AREA_ENTITY_TOMBSTONE ) != 0 )
			{
				if( pack.refs[p] != NULL )
				{
					mismatches++;
					if( mismatches <= maxLogs )
					{
						common->Warning( "VerifyAreaEntityPack(%s): area %d slot %d tombstoned with non-NULL ref", tag, a, p );
					}
				}
				p++;
			}

			if( p >= pack.num )
			{
				mismatches++;
				if( mismatches <= maxLogs )
				{
					common->Warning( "VerifyAreaEntityPack(%s): area %d pack ended early at ref entity %d",
						tag, a, ref->entity != NULL ? ref->entity->index : -1 );
				}
				break;
			}

			const int packedIndex = ( int )( pack.entries[p] & ~AREA_ENTITY_TOMBSTONE );
			const idRenderEntityLocal* def = ref->entity;

			if( def == NULL || packedIndex != def->index || pack.refs[p] != ref || ref->packSlot != p || ref->area != area )
			{
				mismatches++;
				if( mismatches <= maxLogs )
				{
					common->Warning( "VerifyAreaEntityPack(%s): area %d slot %d order/ref mismatch (packed=%d def=%d packSlot=%d)",
						tag, a, p, packedIndex, def != NULL ? def->index : -1, ref->packSlot );
				}
			}
			else if( packedIndex < 0 || packedIndex >= entityDefs.Num() || entityDefs[packedIndex] != def )
			{
				mismatches++;
				if( mismatches <= maxLogs )
				{
					common->Warning( "VerifyAreaEntityPack(%s): area %d slot %d entityDefs[%d] pointer mismatch", tag, a, p, packedIndex );
				}
			}
			else if( cullHot == NULL || packedIndex >= cullHotCap )
			{
				mismatches++;
				if( mismatches <= maxLogs )
				{
					common->Warning( "VerifyAreaEntityPack(%s): area %d slot %d index %d out of cullHotCap %d", tag, a, p, packedIndex, cullHotCap );
				}
			}
			else
			{
				const renderEntityCullHot_t& hot = cullHot[packedIndex];
				uint16 expectedSurfs = 0;
				const uint32 expectedFlags = R_BuildEntityCullHotFlags( def, expectedSurfs );
				if( ( hot.flags & REHF_LIVE ) == 0 ||
					hot.flags != expectedFlags ||
					hot.numSurfaces != expectedSurfs ||
					hot.globalBounds != def->globalReferenceBounds ||
					hot.maxVisDist != def->parms.maxVisDist ||
					hot.minVisPixels != def->parms.minVisPixels ||
					hot.modelDepthHack != def->parms.modelDepthHack ||
					hot.suppressSurfaceInViewID != HotPackViewID( def->parms.suppressSurfaceInViewID ) ||
					hot.allowSurfaceInViewID != HotPackViewID( def->parms.allowSurfaceInViewID ) ||
					hot.suppressShadowInViewID != HotPackViewID( def->parms.suppressShadowInViewID ) )
				{
					mismatches++;
					if( mismatches <= maxLogs )
					{
						common->Warning( "VerifyAreaEntityPack(%s): area %d entity %d cullHot parity mismatch (flags 0x%x vs 0x%x, surfs %u vs %u)",
							tag, a, packedIndex, hot.flags, expectedFlags, ( unsigned )hot.numSurfaces, ( unsigned )expectedSurfs );
					}
				}
			}

			liveCount++;
			p++;
		}

		while( p < pack.num )
		{
			if( ( pack.entries[p] & AREA_ENTITY_TOMBSTONE ) == 0 )
			{
				mismatches++;
				if( mismatches <= maxLogs )
				{
					common->Warning( "VerifyAreaEntityPack(%s): area %d trailing live pack entry %d at slot %d",
						tag, a, ( int )( pack.entries[p] & ~AREA_ENTITY_TOMBSTONE ), p );
				}
			}
			p++;
		}

		if( liveCount != pack.live )
		{
			mismatches++;
			if( mismatches <= maxLogs )
			{
				common->Warning( "VerifyAreaEntityPack(%s): area %d live count mismatch (walked=%d pack.live=%d)", tag, a, liveCount, pack.live );
			}
		}
	}

	if( mismatches > 0 )
	{
		common->Error( "r_areaEntityVerify: VerifyAreaEntityPack(%s) found %d mismatch(es) across %d areas", tag, mismatches, numPortalAreas );
	}
}
#endif

/*
===================
AddEntityDef
===================
*/
qhandle_t idRenderWorldLocal::AddEntityDef( const renderEntity_t* re )
{
	// try and reuse a free spot
	int entityHandle = entityDefs.FindNull();
	if( entityHandle == -1 )
	{
		//puncho - render defs (2R R4.3): a full list is refused before it grows, so its length stays within the cap; a
		// freed slot is still taken above
		if( entityDefs.Num() >= MAX_RENDER_ENTITY_DEFS )
		{
			common->Error( "idRenderWorld::AddEntityDef: no free entity definition, %i of %i in use", entityDefs.Num(), MAX_RENDER_ENTITY_DEFS );
		}
		entityHandle = entityDefs.Append( NULL );

	}

	UpdateEntityDef( entityHandle, re );

	return entityHandle;
}

/*
==============
UpdateEntityDef

Does not write to the demo file, which will only be updated for
visible entities
==============
*/
int c_callbackUpdate;

void idRenderWorldLocal::UpdateEntityDef( qhandle_t entityHandle, const renderEntity_t* re )
{
	//puncho - render defs (2R R4.3): the handle is checked first, even when r_skipUpdates is set
	if( entityHandle < 0 || entityHandle >= MAX_RENDER_ENTITY_DEFS )
	{
		common->Error( "idRenderWorld::UpdateEntityDef: index = %i", entityHandle );
	}

	if( r_skipUpdates.GetBool() )
	{
		return;
	}

	tr.pc.c_entityUpdates++;

	if( !re->hModel && !re->callback )
	{
		common->Error( "idRenderWorld::UpdateEntityDef: NULL hModel" );
	}

	// create new slots if needed
	while( entityHandle >= entityDefs.Num() )
	{
		entityDefs.Append( NULL );
	}

	idRenderEntityLocal*	def = entityDefs[entityHandle];
	if( def != NULL )
	{

		if( !re->forceUpdate )
		{

			// check for exact match (OPTIMIZE: check through pointers more)
			if( !re->joints && !re->callbackData && !def->dynamicModel && !memcmp( re, &def->parms, sizeof( *re ) ) )
			{
				return;
			}

			// if the only thing that changed was shaderparms, we can just leave things as they are
			// after updating parms

			// if we have a callback function and the bounds, origin, axis and model match,
			// then we can leave the references as they are
			if( re->callback != NULL && def->parms.callback != NULL )
			{

				bool axisMatch = ( re->axis == def->parms.axis );
				bool originMatch = ( re->origin == def->parms.origin );
				bool boundsMatch = ( ( ( def->appliedWindPad > 0.0f && !re->bounds.IsCleared() ) ? re->bounds.Expand( def->appliedWindPad ) : re->bounds ) == def->localReferenceBounds );
				bool modelMatch = ( re->hModel == def->parms.hModel );
				bool cacheKeysMatch = ( def->parms.entityFlags == re->entityFlags ) &&
									  ( def->parms.noShadow == re->noShadow ) &&
									  ( def->parms.joints == re->joints ) &&
									  ( def->parms.customShader == re->customShader ) &&
									  ( def->parms.customSkin == re->customSkin );

				const bool preserveRefs = boundsMatch && originMatch && axisMatch && modelMatch && cacheKeysMatch;
				if( preserveRefs )
				{
					const uint64 curPose = R_ReadEntityPoseVersion( re );
					const bool keepCachedPose =
						r_frontendPoseCache.GetBool() &&
						( curPose != 0 && curPose == def->lastBuiltPoseVersion && def->dynamicModel != NULL ) &&
						( re->entityNum == def->parms.entityNum ) &&
						( re->bodyId == def->parms.bodyId ) &&
						( re->customSkin == def->parms.customSkin ) &&
						( re->customShader == def->parms.customShader ) &&
						( re->referenceShader == def->parms.referenceShader ) &&
						( re->numJoints == def->parms.numJoints ) &&
						( re->callback == def->parms.callback ) &&
						( re->callbackData == def->parms.callbackData ) &&
						( re->suppressSurfaceInViewID == def->parms.suppressSurfaceInViewID ) &&
						( re->suppressShadowInViewID == def->parms.suppressShadowInViewID ) &&
						( re->suppressShadowInLightID == def->parms.suppressShadowInLightID ) &&
						( re->allowSurfaceInViewID == def->parms.allowSurfaceInViewID ) &&
						( re->weaponDepthHack == def->parms.weaponDepthHack ) &&
						( re->modelDepthHack == def->parms.modelDepthHack ) &&
						( re->noSelfShadow == def->parms.noSelfShadow ) &&
						( re->noDynamicInteractions == def->parms.noDynamicInteractions ) &&
						( re->noOverlays == def->parms.noOverlays ) &&
						( re->skipMotionBlur == def->parms.skipMotionBlur ) &&
						( re->noGlow == def->parms.noGlow ) &&
						( re->timeGroup == def->parms.timeGroup ) &&
						( re->xrayIndex == def->parms.xrayIndex ) &&
						( re->maxVisDist == def->parms.maxVisDist ) &&
						( re->minVisPixels == def->parms.minVisPixels ) &&
						( re->cullShadow == def->parms.cullShadow ) &&
						( re->lodScale == def->parms.lodScale ) &&
						( memcmp( &re->bloomStyle, &def->parms.bloomStyle, sizeof( re->bloomStyle ) ) == 0 );

					c_callbackUpdate++;
					if( keepCachedPose )
					{
						def->parms = *re;
						SyncEntityCullHot( def );
						def->dynamicModelFrameCount = 0;
						def->dynamicModelGameTime = -1;
						def->callbackFrameCount = 0;
						def->callbackViewCount = 0;
						def->callbackGameTime = -1;
						def->prepareTraceFrameCount = 0;
						def->prepareTraceGameTime = -1;
						def->lastCallbackPoseVersion = 0;
						return;
					}

					// only clear the dynamic model and interaction surfaces if they exist
					// ---- TRACK V ( V3 ): the froxel fog hears of a caster that changes in place ----
					R_VolumetricFogCasterChanged( def );
					// ---- END TRACK V ----
					R_ClearEntityDefDynamicModel( def );
					if( def->parms.hModel != re->hModel || def->parms.joints != re->joints || def->parms.numJoints != re->numJoints || re->forceUpdate )
					{
						R_TraceSkinCache_InvalidateEntity( def );
					}
					def->parms = *re;
					SyncEntityCullHot( def );
					def->dynamicModelGameTime = -1;
					def->callbackFrameCount = 0;
					def->callbackViewCount = 0;
					def->callbackGameTime = -1;
					def->prepareTraceFrameCount = 0;
					def->prepareTraceGameTime = -1;
					def->lastCallbackPoseVersion = 0;
					return;
				}
			}
		}

		// X0 ( H5, D67 ): the shadow cache hears of the frees an update or a free of one def makes; it filters the changes
		// that matter itself. R_FreeDerivedData and R_CheckForEntityDefsUsingModel free without a call: those are epochs ( track S )
		R_ShadowCacheNotifyEntity( def, re, SC_UPDATE );
		// ---- TRACK V ( V3 ): the froxel fog hears where a caster stood before it changed ----
		R_VolumetricFogCasterChanged( def );
		// ---- END TRACK V ----

		// save any decals if the model is the same, allowing marks to move with entities
		if( def->parms.hModel == re->hModel )
		{
			R_FreeEntityDefDerivedData( def, true, true );
			if( def->parms.joints != re->joints || def->parms.numJoints != re->numJoints || re->forceUpdate )
			{
				R_TraceSkinCache_InvalidateEntity( def );
			}
			if( ( re->joints == NULL || re->numJoints <= 0 ) && ( def->prevJoints != NULL || def->stagedJoints != NULL ) )
			{
				def->FreeJointHistory();
			}
		}
		else
		{
			R_FreeEntityDefDerivedData( def, false, false );
			R_TraceSkinCache_InvalidateEntity( def );
			def->prevModelFrame = -1;
			def->stagedModelFrame = -1;
			def->hasPrevModelMatrix = false;
			def->hasStagedModelMatrix = false;
			def->FreeJointHistory();
		}
	}
	else
	{
		// creating a new one
		def = new( TAG_RENDER_ENTITY ) idRenderEntityLocal;
		entityDefs[entityHandle] = def;

		def->world = this;
		def->index = entityHandle;
		def->uniqueId = nextUniqueId++;
	}

	def->parms = *re;

	def->lastModifiedFrameNum = tr.frameCount;

	// optionally immediately issue any callbacks
	if( !r_useEntityCallbacks.GetBool() && def->parms.callback != NULL )
	{
		R_EnsureEntityDefCallback( def, ( tr.viewDef != NULL ) ? &tr.viewDef->renderView : NULL );
	}

	// trigger entities don't need to get linked in and processed,
	// they only exist for editor use
	if( def->parms.hModel != NULL && !def->parms.hModel->ModelHasDrawingSurfaces() )
	{
		SyncEntityCullHot( def );
		return;
	}

	// based on the model bounds, add references in each area
	// that may contain the updated surface
	R_CreateEntityRefs( def );
}

/*
===================
FreeEntityDef

Frees all references and lit surfaces from the model, and
NULL's out it's entry in the world list
===================
*/
void idRenderWorldLocal::FreeEntityDef( qhandle_t entityHandle )
{
	idRenderEntityLocal*	def;

	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		common->Printf( "idRenderWorld::FreeEntityDef: handle %i > %i\n", entityHandle, entityDefs.Num() );
		return;
	}

	def = entityDefs[entityHandle];
	if( !def )
	{
		common->Printf( "idRenderWorld::FreeEntityDef: handle %i is NULL\n", entityHandle );
		return;
	}

	R_ShadowCacheNotifyEntity( def, NULL, SC_FREE );
	// ---- TRACK V ( V3 ): the froxel fog hears where a caster stood before it went ----
	R_VolumetricFogCasterChanged( def );
	// ---- END TRACK V ----
	ClearEntityWoundSlot( entityHandle );
	R_FreeEntityDefDerivedData( def, false, false );
	def->FreeJointHistory();

	// if we are playing a demo, these will have been freed
	// in R_FreeEntityDefDerivedData(), otherwise the gui
	// object still exists in the game

	def->parms.gui[ 0 ] = NULL;
	def->parms.gui[ 1 ] = NULL;
	def->parms.gui[ 2 ] = NULL;

	delete def;
	entityDefs[ entityHandle ] = NULL;
	ClearEntityCullHot( entityHandle );
}

/*
===================
SetEntityPbrStatus / ClearEntityPbrStatus / GetEntityPbrStatusPacked

WP-RR1 ( T1.8 / RR-D6 ): ephemeral per-entity runtime PBR status overrides stored strictly on
idRenderEntityLocal ( never mutating def->parms, keeping sizeof(renderEntity_t) and UpdateEntityDef memcmp intact ).
===================
*/
void idRenderWorldLocal::SetEntityPbrStatus( qhandle_t entityHandle, const renderEntityPbrStatus_t& status )
{
	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return;
	}
	idRenderEntityLocal* def = entityDefs[entityHandle];
	if( def == NULL )
	{
		return;
	}
	def->pbrStatusPacked = R_PackPbrStatusRGBA8( status );
}

void idRenderWorldLocal::ClearEntityPbrStatus( qhandle_t entityHandle )
{
	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return;
	}
	idRenderEntityLocal* def = entityDefs[entityHandle];
	if( def == NULL )
	{
		return;
	}
	def->pbrStatusPacked = 0u;
}

uint32 idRenderWorldLocal::GetEntityPbrStatusPacked( qhandle_t entityHandle ) const
{
	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return 0u;
	}
	const idRenderEntityLocal* def = entityDefs[entityHandle];
	return ( def != NULL ) ? def->pbrStatusPacked : 0u;
}

/*
==================
GetRenderEntity
==================
*/
const renderEntity_t* idRenderWorldLocal::GetRenderEntity( qhandle_t entityHandle ) const
{
	idRenderEntityLocal*	def;

	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		common->Printf( "idRenderWorld::GetRenderEntity: invalid handle %i [0, %i]\n", entityHandle, entityDefs.Num() );
		return NULL;
	}

	def = entityDefs[entityHandle];
	if( !def )
	{
		common->Printf( "idRenderWorld::GetRenderEntity: handle %i is NULL\n", entityHandle );
		return NULL;
	}

	return &def->parms;
}

/*
==================
AddLightDef
==================
*/
qhandle_t idRenderWorldLocal::AddLightDef( const renderLight_t* rlight )
{
	// try and reuse a free spot
	int lightHandle = lightDefs.FindNull();

	if( lightHandle == -1 )
	{
		//puncho - render defs (2R R4.3): a full list is refused before it grows; a freed slot is still taken above
		if( lightDefs.Num() >= MAX_RENDER_LIGHT_DEFS )
		{
			common->Error( "idRenderWorld::AddLightDef: no free light definition, %i of %i in use", lightDefs.Num(), MAX_RENDER_LIGHT_DEFS );
		}
		lightHandle = lightDefs.Append( NULL );
	}
	UpdateLightDef( lightHandle, rlight );

	return lightHandle;
}

/*
====================
R_PickPrimarySun

X0 ( D42, D73 ): the world's one sun, the flag the view lights copy. A parallel
light with the primarySun spawnarg wins, lowest index if several; with none set,
the parallel light with the largest globalLightBounds volume wins, which is the
map's sun in the stock maps. Per world, never per view: it runs on the add, the
reshape and the free of a parallel light, not in R_RenderView.
====================
*/
void R_PickPrimarySun( idRenderWorldLocal* world )
{
	int		chosen = -1;
	float	bestVolume = 0.0f;

	for( int i = 0; i < world->lightDefs.Num(); i++ )
	{
		const idRenderLightLocal* light = world->lightDefs[i];
		if( light == NULL || !light->parms.parallel )
		{
			continue;
		}
		if( light->parms.primarySun )
		{
			chosen = i;		// the scan is in index order, so this is the lowest one
			break;
		}
		// GetVolume returns 0 for a cleared bounds, so it loses to any real one
		const float volume = light->globalLightBounds.GetVolume();
		if( chosen == -1 || volume > bestVolume )
		{
			bestVolume = volume;
			chosen = i;
		}
	}

	for( int i = 0; i < world->lightDefs.Num(); i++ )
	{
		if( world->lightDefs[i] != NULL )
		{
			world->lightDefs[i]->isPrimarySun = ( i == chosen );
		}
	}
}

/*
=================
R_SpotTightBoundsEligible

Predicate matching R_ComputeTightEmitterSpotLocalBounds so UpdateLightDef re-derives
globalLightBounds if start or squareness crosses its tightening threshold.
=================
*/
static bool R_SpotTightBoundsEligible( const renderLight_t& rl )
{
	if( !R_LightUsesEmitterPath( rl.emitter ) || rl.emitter.shape != EM_SPOT )
	{
		return false;
	}
	if( !( rl.emitter.squareness > 0.0f ) || !( rl.emitter.tanHalfH >= 0.0f ) || !( rl.emitter.tanHalfV >= 0.0f ) )
	{
		return false;
	}
	const float range = Max( EM_Range( rl.lightRadius ), 1.0f );
	const float start = idMath::ClampFloat( 0.0f, range - 1.0f, rl.emitter.start );
	return ( 1.0f - start / range ) >= 1e-3f;
}

/*
=================
UpdateLightDef

The generation of all the derived interaction data will
usually be deferred until it is visible in a scene

Does not write to the demo file, which will only be done for visible lights
=================
*/
void idRenderWorldLocal::UpdateLightDef( qhandle_t lightHandle, const renderLight_t* rlight )
{
	//puncho - render defs (2R R4.3): the handle is checked first, even when r_skipUpdates is set
	if( lightHandle < 0 || lightHandle >= MAX_RENDER_LIGHT_DEFS )
	{
		common->Error( "idRenderWorld::UpdateLightDef: index = %i", lightHandle );
	}

	if( r_skipUpdates.GetBool() )
	{
		return;
	}

	tr.pc.c_lightUpdates++;

	// create new slots if needed
	while( lightHandle >= lightDefs.Num() )
	{
		lightDefs.Append( NULL );
	}

	bool justUpdate = false;
	bool created = false;
	// X0 ( D73 ): the two flags that steer the primary-sun pick, captured before the parms overwrite them
	bool wasParallel = false;
	bool wasPrimarySun = false;
	lightSetsLightWas_t lightSetsWas;		// TRACK J ( WP-J29, Carbon's review of the fixes 7, Neon's read of them 4 and 6 )
	lightSetsWas.bounceSet = 0;
	lightSetsWas.bounceId = 0;
	lightSetsWas.allowLightInViewID = 0;
	lightSetsWas.shader = NULL;
	lightSetsWas.origin.Zero();
	lightSetsWas.effect = false;
	idRenderLightLocal* light = lightDefs[lightHandle];
	if( light )
	{
		lightSetsWas.bounceSet = light->parms.bounceSet;
		lightSetsWas.bounceId = light->parms.bounceId;
		lightSetsWas.allowLightInViewID = light->parms.allowLightInViewID;
		lightSetsWas.shader = light->parms.shader;
		lightSetsWas.origin = light->parms.origin;
		lightSetsWas.effect = light->parms.emitter.enabled && light->parms.emitter.effect != 0;
		wasParallel = light->parms.parallel;
		wasPrimarySun = light->parms.primarySun;

		// if the shape of the light stays the same, we don't need to dump
		// any of our derived data, because shader parms are calculated every frame
		//puncho start - the last four terms: the emitter block shapes the derived volume, and is compared
		// nowhere else
		if( rlight->axis == light->parms.axis && rlight->end == light->parms.end &&
				rlight->lightCenter == light->parms.lightCenter && rlight->lightRadius == light->parms.lightRadius &&
				rlight->noShadows == light->parms.noShadows && rlight->forceShadows == light->parms.forceShadows &&
				rlight->origin == light->parms.origin &&
				rlight->parallel == light->parms.parallel && rlight->pointLight == light->parms.pointLight &&
				rlight->right == light->parms.right && rlight->start == light->parms.start &&
				rlight->target == light->parms.target && rlight->up == light->parms.up &&
				rlight->shader == light->lightShader &&
				rlight->emitter.enabled == light->parms.emitter.enabled &&
				rlight->emitter.shape == light->parms.emitter.shape &&
				rlight->emitter.tanHalfH == light->parms.emitter.tanHalfH &&
				rlight->emitter.tanHalfV == light->parms.emitter.tanHalfV &&
				rlight->emitter.textureMode == light->parms.emitter.textureMode &&		// TRACK J ( WP-J26 ): 2 derives as a texture light
				R_SpotTightBoundsEligible( *rlight ) == R_SpotTightBoundsEligible( light->parms ) )
		{
			justUpdate = true;
		}
		else
		{
			// if we are updating shadows, the prelight model is no longer valid
			light->lightHasMoved = true;
			R_ShadowCacheNotifyLight( light, rlight, SC_UPDATE );
			R_FreeLightDefDerivedData( light );
		}
		//puncho end
	}
	else
	{
		// create a new one
		light = new( TAG_RENDER_LIGHT ) idRenderLightLocal;
		lightDefs[lightHandle] = light;

		light->world = this;
		light->index = lightHandle;
		light->uniqueId = nextUniqueId++;
		created = true;
	}

	light->parms = *rlight;
	light->lastModifiedFrameNum = tr.frameCount;
	// ---- TRACK J ( WP-J29 ): the light sets' lists follow a change that can change what a set holds ( a colour update, or a
	// set light found by its identity that moves, does not: Carbon's review of the fixes 7 ) ----
	{
		R_LightSetsLightUpdated( this, light, created, lightSetsWas );
	}
	// ---- END TRACK J ----

	// new for BFG edition: force noShadows on spectrum lights so teleport spawns
	// don't cause such a slowdown.  Hell writing shouldn't be shadowed anyway...
	if( light->parms.shader && light->parms.shader->Spectrum() )
	{
		light->parms.noShadows = true;
	}

	if( !justUpdate )
	{
		R_CreateLightRefs( light );
		light->lastShapeFrameNum = tr.frameCount;		// TRACK V ( V5 ): made, or its shape changed
	}

	// X0 ( D73 ): re-pick the world's sun when a parallel light is added, reshaped, or has
	// parallel or primarySun changed; a colour-only update of a sun must not walk the light
	// list every frame. globalLightBounds is valid again here: R_CreateLightRefs derived it,
	// and a justUpdate left the shape, and with it the bounds, alone
	if( ( light->parms.parallel || wasParallel ) &&
			( created || !justUpdate || light->parms.parallel != wasParallel || light->parms.primarySun != wasPrimarySun ) )
	{
		R_PickPrimarySun( this );
	}
}

/*
====================
FreeLightDef

Frees all references and lit surfaces from the light, and
NULL's out it's entry in the world list
====================
*/
void idRenderWorldLocal::FreeLightDef( qhandle_t lightHandle )
{
	idRenderLightLocal*	light;

	if( lightHandle < 0 || lightHandle >= lightDefs.Num() )
	{
		common->Printf( "idRenderWorld::FreeLightDef: invalid handle %i [0, %i]\n", lightHandle, lightDefs.Num() );
		return;
	}

	light = lightDefs[lightHandle];
	if( !light )
	{
		common->Printf( "idRenderWorld::FreeLightDef: handle %i is NULL\n", lightHandle );
		return;
	}

	// X0 ( D73 ): captured before the delete; the re-pick below must not touch the freed light
	const bool wasParallel = light->parms.parallel;
	// ---- TRACK J ( WP-J29 ): a light a set holds that goes leaves the light sets' lists ----
	{
		R_LightSetsLightFreed( this, light );
	}
	// ---- END TRACK J ----

	R_ShadowCacheNotifyLight( light, NULL, SC_FREE );
	R_FreeLightDefDerivedData( light );

	delete light;
	lightDefs[lightHandle] = NULL;

	if( wasParallel )
	{
		R_PickPrimarySun( this );
	}
}

/*
==================
GetRenderLight
==================
*/
const renderLight_t* idRenderWorldLocal::GetRenderLight( qhandle_t lightHandle ) const
{
	idRenderLightLocal* def;

	if( lightHandle < 0 || lightHandle >= lightDefs.Num() )
	{
		common->Printf( "idRenderWorld::GetRenderLight: handle %i > %i\n", lightHandle, lightDefs.Num() );
		return NULL;
	}

	def = lightDefs[lightHandle];
	if( !def )
	{
		common->Printf( "idRenderWorld::GetRenderLight: handle %i is NULL\n", lightHandle );
		return NULL;
	}

	return &def->parms;
}


// RB begin
qhandle_t idRenderWorldLocal::AddEnvprobeDef( const renderEnvironmentProbe_t* ep )
{
	// try and reuse a free spot
	int envprobeHandle = envprobeDefs.FindNull();

	if( envprobeHandle == -1 )
	{
		//puncho - render defs (2R R4.3): a full list is refused before it grows; a freed slot is still taken above
		if( envprobeDefs.Num() >= MAX_RENDER_ENVPROBE_DEFS )
		{
			common->Error( "idRenderWorld::AddEnvprobeDef: no free probe definition, %i of %i in use", envprobeDefs.Num(), MAX_RENDER_ENVPROBE_DEFS );
		}
		envprobeHandle = envprobeDefs.Append( NULL );

		// TODO
		//if( interactionTable && envprobeDefs.Num() > interactionTableHeight )
		//{
		//	ResizeEnvprobeInteractionTable();
		//}
	}

	UpdateEnvprobeDef( envprobeHandle, ep );

	return envprobeHandle;
}

/*
=================
UpdateEnvprobeDef

The generation of all the derived interaction data will
usually be deferred until it is visible in a scene

Does not write to the demo file, which will only be done for visible lights
=================
*/
void idRenderWorldLocal::UpdateEnvprobeDef( qhandle_t envprobeHandle, const renderEnvironmentProbe_t* ep )
{
	//puncho - render defs (2R R4.3): the handle is checked first, even when r_skipUpdates is set
	if( envprobeHandle < 0 || envprobeHandle >= MAX_RENDER_ENVPROBE_DEFS )
	{
		common->Error( "idRenderWorld::UpdateEnvprobeDef: index = %i", envprobeHandle );
	}

	if( r_skipUpdates.GetBool() )
	{
		return;
	}

	tr.pc.c_envprobeUpdates++;

	// create new slots if needed
	while( envprobeHandle >= envprobeDefs.Num() )
	{
		envprobeDefs.Append( NULL );
	}

	bool justUpdate = false;
	RenderEnvprobeLocal* probe = envprobeDefs[envprobeHandle];
	if( probe )
	{
		// if the shape of the envprobe stays the same, we don't need to dump
		// any of our derived data, because shader parms are calculated every frame
		if( ep->origin == probe->parms.origin )
		{
			justUpdate = true;
		}
		else
		{
			probe->envprobeHasMoved = true;
			R_FreeEnvprobeDefDerivedData( probe );
		}
	}
	else
	{
		// create a new one
		probe = new( TAG_RENDER_LIGHT ) RenderEnvprobeLocal;
		envprobeDefs[envprobeHandle] = probe;

		probe->world = this;
		probe->index = envprobeHandle;
		probe->viewCount = 0;
	}

	probe->parms = *ep;
	probe->lastModifiedFrameNum = tr.frameCount;

	if( !justUpdate )
	{
		R_CreateEnvprobeRefs( probe );
	}
}

/*
====================
FreeEnvprobeDef

Frees all references and lit surfaces from the light, and
NULL's out it's entry in the world list
====================
*/
void idRenderWorldLocal::FreeEnvprobeDef( qhandle_t envprobeHandle )
{
	RenderEnvprobeLocal*	probe;

	if( envprobeHandle < 0 || envprobeHandle >= envprobeDefs.Num() )
	{
		common->Printf( "idRenderWorld::FreeEnvprobeDef: invalid handle %i [0, %i]\n", envprobeHandle, envprobeDefs.Num() );
		return;
	}

	probe = envprobeDefs[envprobeHandle];
	if( !probe )
	{
		common->Printf( "idRenderWorld::FreeEnvprobeDef: handle %i is NULL\n", envprobeHandle );
		return;
	}

	R_FreeEnvprobeDefDerivedData( probe );

	delete probe;
	envprobeDefs[envprobeHandle] = NULL;
}

const renderEnvironmentProbe_t* idRenderWorldLocal::GetRenderEnvprobe( qhandle_t envprobeHandle ) const
{
	RenderEnvprobeLocal* def;

	if( envprobeHandle < 0 || envprobeHandle >= envprobeDefs.Num() )
	{
		common->Printf( "idRenderWorld::GetRenderEnvprobe: handle %i > %i\n", envprobeHandle, envprobeDefs.Num() );
		return NULL;
	}

	def = envprobeDefs[envprobeHandle];
	if( !def )
	{
		common->Printf( "idRenderWorld::GetRenderEnvprobe: handle %i is NULL\n", envprobeHandle );
		return NULL;
	}

	return &def->parms;
}
// RB end

/*
=================================================================================

CREATE MODEL REFS

=================================================================================
*/

/*
=================
idRenderWorldLocal::AddEntityRefToArea

This is called by R_PushVolumeIntoTree and also directly
for the world model references that are precalculated.
=================
*/
void idRenderWorldLocal::AddEntityRefToArea( idRenderEntityLocal* def, portalArea_t* area )
{
	areaReference_t*	ref;

	if( def == NULL )
	{
		common->Error( "idRenderWorldLocal::AddEntityRefToArea: NULL def" );
		return;
	}

	assert( def->index >= 0 && def->index < cullHotCap && ( cullHot[def->index].flags & REHF_LIVE ) != 0 );

	for( ref = def->entityRefs; ref != NULL; ref = ref->ownerNext )
	{
		if( ref->area == area )
		{
			return;
		}
	}

	ref = areaReferenceAllocator.Alloc();

	tr.pc.c_entityReferences++;

	ref->entity = def;
	ref->packSlot = -1;

	// link to entityDef
	ref->ownerNext = def->entityRefs;
	def->entityRefs = ref;

	// link to end of area list
	ref->area = area;
	ref->areaNext = &area->entityRefs;
	ref->areaPrev = area->entityRefs.areaPrev;
	ref->areaNext->areaPrev = ref;
	ref->areaPrev->areaNext = ref;

	PackAppendEntityRef( area, ref, def->index );
}

/*
===================
idRenderWorldLocal::AddLightRefToArea
===================
*/
void idRenderWorldLocal::AddLightRefToArea( idRenderLightLocal* light, portalArea_t* area )
{
	areaReference_t*	lref;

	for( lref = light->references; lref != NULL; lref = lref->ownerNext )
	{
		if( lref->area == area )
		{
			return;
		}
	}

	// add a lightref to this area
	lref = areaReferenceAllocator.Alloc();
	lref->light = light;
	lref->area = area;
	lref->packSlot = -1;
	lref->ownerNext = light->references;
	light->references = lref;
	tr.pc.c_lightReferences++;

	// doubly linked list so we can free them easily later
	area->lightRefs.areaNext->areaPrev = lref;
	lref->areaNext = area->lightRefs.areaNext;
	lref->areaPrev = &area->lightRefs;
	area->lightRefs.areaNext = lref;
}

// RB begin
void idRenderWorldLocal::AddEnvprobeRefToArea( RenderEnvprobeLocal* probe, portalArea_t* area )
{
	areaReference_t*	lref;

	for( lref = probe->references; lref != NULL; lref = lref->ownerNext )
	{
		if( lref->area == area )
		{
			return;
		}
	}

	// add a envproberef to this area
	lref = areaReferenceAllocator.Alloc();
	lref->envprobe = probe;
	lref->area = area;
	lref->packSlot = -1;
	lref->ownerNext = probe->references;
	probe->references = lref;
	tr.pc.c_lightReferences++;

	// doubly linked list so we can free them easily later
	area->envprobeRefs.areaNext->areaPrev = lref;
	lref->areaNext = area->envprobeRefs.areaNext;
	lref->areaPrev = &area->envprobeRefs;
	area->envprobeRefs.areaNext = lref;
}
// RB end

/*
==================
idRenderWorldLocal::PushFrustumIntoTree_r

Used for both light volumes and model volumes.

This does not clip the points by the planes, so some slop
occurs.

tr.viewCount should be bumped before calling, allowing it
to prevent double checking areas.

We might alternatively choose to do this with an area flow.
==================
*/
void idRenderWorldLocal::PushFrustumIntoTree_r( idRenderEntityLocal* def, idRenderLightLocal* light,
		const frustumCorners_t& corners, int nodeNum )
{
	if( nodeNum < 0 )
	{
		int areaNum = -1 - nodeNum;
		portalArea_t* area = &portalAreas[ areaNum ];
		if( area->viewCount == tr.viewCount )
		{
			return;	// already added a reference here
		}
		area->viewCount = tr.viewCount;

		if( def != NULL )
		{
			AddEntityRefToArea( def, area );
		}
		if( light != NULL )
		{
			AddLightRefToArea( light, area );
		}

		return;
	}

	areaNode_t* node = areaNodes + nodeNum;

	// if we know that all possible children nodes only touch an area
	// we have already marked, we can early out
	if( node->commonChildrenArea != CHILDREN_HAVE_MULTIPLE_AREAS && r_useNodeCommonChildren.GetBool() )
	{
		// note that we do NOT try to set a reference in this area
		// yet, because the test volume may yet wind up being in the
		// solid part, which would cause bounds slightly poked into
		// a wall to show up in the next room
		if( portalAreas[ node->commonChildrenArea ].viewCount == tr.viewCount )
		{
			return;
		}
	}

	// exact check all the corners against the node plane
	frustumCull_t cull = idRenderMatrix::CullFrustumCornersToPlane( corners, node->plane );

	if( cull != FRUSTUM_CULL_BACK )
	{
		nodeNum = node->children[0];
		if( nodeNum != 0 )  	// 0 = solid
		{
			PushFrustumIntoTree_r( def, light, corners, nodeNum );
		}
	}

	if( cull != FRUSTUM_CULL_FRONT )
	{
		nodeNum = node->children[1];
		if( nodeNum != 0 )  	// 0 = solid
		{
			PushFrustumIntoTree_r( def, light, corners, nodeNum );
		}
	}
}

/*
==============
idRenderWorldLocal::PushFrustumIntoTree
==============
*/
void idRenderWorldLocal::PushFrustumIntoTree( idRenderEntityLocal* def, idRenderLightLocal* light, const idRenderMatrix& frustumTransform, const idBounds& frustumBounds )
{
	if( areaNodes == NULL )
	{
		return;
	}

	// calculate the corners of the frustum in word space
	ALIGNTYPE16 frustumCorners_t corners;
	idRenderMatrix::GetFrustumCorners( corners, frustumTransform, frustumBounds );

	PushFrustumIntoTree_r( def, light, corners, 0 );
}


// RB begin
void idRenderWorldLocal::PushEnvprobeIntoTree_r( RenderEnvprobeLocal* probe, int nodeNum )
{
	if( nodeNum < 0 )
	{
		int areaNum = -1 - nodeNum;
		portalArea_t* area = &portalAreas[ areaNum ];
		if( area->viewCount == tr.viewCount )
		{
			return;	// already added a reference here
		}
		area->viewCount = tr.viewCount;

		if( probe != NULL )
		{
			AddEnvprobeRefToArea( probe, area );
		}

		return;
	}

	areaNode_t* node = areaNodes + nodeNum;

	// if we know that all possible children nodes only touch an area
	// we have already marked, we can early out
	if( node->commonChildrenArea != CHILDREN_HAVE_MULTIPLE_AREAS && r_useNodeCommonChildren.GetBool() )
	{
		// note that we do NOT try to set a reference in this area
		// yet, because the test volume may yet wind up being in the
		// solid part, which would cause bounds slightly poked into
		// a wall to show up in the next room
		if( portalAreas[ node->commonChildrenArea ].viewCount == tr.viewCount )
		{
			return;
		}
	}


	int cull = node->plane.Side( probe->parms.origin );

	if( cull != PLANESIDE_BACK )
	{
		nodeNum = node->children[0];
		if( nodeNum != 0 )  	// 0 = solid
		{
			PushEnvprobeIntoTree_r( probe, nodeNum );
		}
	}

	if( cull != PLANESIDE_FRONT )
	{
		nodeNum = node->children[1];
		if( nodeNum != 0 )  	// 0 = solid
		{
			PushEnvprobeIntoTree_r( probe, nodeNum );
		}
	}
}
// RB end

/*
===============
idRenderWorldLocal::RegenerateWorld
===============
*/
void idRenderWorldLocal::RegenerateWorld()
{
	R_FreeDerivedData();
	R_ReCreateWorldReferences();
}

/*
===============
R_GlobalShaderOverride
===============
*/
bool R_GlobalShaderOverride( const idMaterial** shader )
{

	if( !( *shader )->IsDrawn() )
	{
		return false;
	}

	if( tr.primaryRenderView.globalMaterial )
	{
		*shader = tr.primaryRenderView.globalMaterial;
		return true;
	}

	if( r_materialOverride.GetString()[0] != '\0' )
	{
		*shader = declManager->FindMaterial( r_materialOverride.GetString() );
		return true;
	}

	return false;
}
