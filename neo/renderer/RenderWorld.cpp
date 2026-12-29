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
#include "BinaryImage.h"
#include "DXT/DXTCodec.h"
#include "Model_local.h"
#include "TraceSkinCache.h"
#include "RenderWorld_lightsets.h"		// TRACK J ( WP-J29 ): lightSetsLightWas_t
// ---- TRACK V: the froxel fog's frontend hooks ----
#include "VolumetricFog.h"
// ---- END TRACK V ----

#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;
extern int c_materialFrees;
extern void RB_GetShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture, float matrix[16] );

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
ResizeInteractionTable
===================
*/
static idCVar r_interactionTableMaxMB( "r_interactionTableMaxMB", "64", CVAR_RENDERER | CVAR_INTEGER, "dense interaction budget in MB; 0 always dense, -1 always sparse" );
static idCVar r_interactionIndexVerify( "r_interactionIndexVerify", "0", CVAR_RENDERER | CVAR_BOOL, "build both interaction indices and compare lookups" );

size_t idRenderWorldLocal::InteractionIndexBytes() const
{
	return ( interactionTable ? ( size_t )interactionTableWidth * interactionTableHeight * sizeof( *interactionTable ) : 0 ) +
		( size_t )interactionIndexCapacity * sizeof( interactionIndexSlot_t ) +
		( interactionIndexLights ? ( size_t )interactionTableHeight * sizeof( interactionIndexLight_t ) : 0 );
}

void idRenderWorldLocal::FreeInteractionIndex()
{
	lazyInteractionLights.Clear();
	lazyInteractionCursor = lazyInteractionCount = 0;
	lazyInteractionTotalUs = 0;
	lazyInteractionCommands = nullptr;
	if( interactionTable != NULL )
	{
		R_StaticFree( interactionTable );
		interactionTable = NULL;
	}
	if( interactionIndex != NULL )
	{
		R_StaticFree( interactionIndex );
		interactionIndex = NULL;
	}
	if( interactionIndexLights != NULL )
	{
		R_StaticFree( interactionIndexLights );
		interactionIndexLights = NULL;
	}
	interactionIndexCapacity = interactionIndexEntries = 0;
	interactionTableWidth = interactionTableHeight = 0;
}

//puncho - interaction index (P2 review): the sparse index and the verify mode; GetInteraction ( RenderWorld_local.h )
// reads the dense table alone inline
idInteraction* idRenderWorldLocal::GetIndexedInteraction( int light, int entity ) const
{
	if( light < 0 || entity < 0 || light >= interactionTableHeight || entity >= interactionTableWidth )
	{
		return NULL;
	}
	idInteraction* sparseValue = NULL;
	if( interactionIndex != NULL && interactionIndexLights[light].base >= 0 )
	{
		const interactionIndexLight_t& segment = interactionIndexLights[light];
		const interactionIndexSlot_t* slots = interactionIndex + segment.base;
		const int mask = ( int )( ~0u >> segment.shift );
		int slot = ( int )( ( ( unsigned int )entity * 0x9E3779B1u ) >> segment.shift );
		while( slots[slot].value != NULL )
		{
			if( slots[slot].entity == entity )
			{
				sparseValue = slots[slot].value;
				break;
			}
			slot = ( slot + 1 ) & mask;
		}
	}
	idInteraction* denseValue = interactionTable ? interactionTable[( size_t )light * interactionTableWidth + entity] : NULL;
	if( interactionIndexVerify && denseValue != sparseValue )
	{
		interactionMismatches.Increment();
	}
	return interactionIndexSparse ? sparseValue : denseValue;
}

void idRenderWorldLocal::SetInteraction( int light, int entity, idInteraction* value )
{
	if( light < 0 || entity < 0 || light >= interactionTableHeight || entity >= interactionTableWidth )
	{
		return;
	}
	//puncho - interaction index (P2b.1.7): a refused insert leaves the sparse index alone and still reaches the dense
	// table of the verify mode, which then counts the refusal as mismatches and keeps a dense primary whole
	if( interactionIndex != NULL && interactionIndexLights[light].base < 0 )
	{
		// a light with no pairs when the index was sized, or added since: it has no segment to insert into
		if( value != NULL )
		{
			interactionLateInserts++;
		}
	}
	else if( interactionIndex != NULL )
	{
		interactionIndexLight_t& segment = interactionIndexLights[light];
		interactionIndexSlot_t* slots = interactionIndex + segment.base;
		const int mask = ( int )( ~0u >> segment.shift );
		int slot = ( int )( ( ( unsigned int )entity * 0x9E3779B1u ) >> segment.shift );
		int probes = 1;
		while( slots[slot].value != NULL && slots[slot].entity != entity )
		{
			slot = ( slot + 1 ) & mask;
			probes++;
		}
		interactionMaxProbe = Max( interactionMaxProbe, probes );
		if( value != NULL && slots[slot].value == NULL && generateAllInteractionsCalled )
		{
			interactionLateInserts++;
			assert( !generateAllInteractionsCalled );
		}
		else if( value != NULL && slots[slot].value == NULL && segment.entries >= mask )
		{
			// a pair the sizing walk did not count ( a transition member that entered the light's areas before the
			// light's lazy slice ) when only one slot is left: refused like a late insert, so every chain ends
			interactionLateInserts++;
		}
		else if( value != NULL )
		{
			if( slots[slot].value == NULL )
			{
				segment.entries++;
				interactionIndexEntries++;
			}
			slots[slot].entity = entity;
			slots[slot].value = value;
		}
		else if( slots[slot].value != NULL )
		{
			// Shift only entries whose probe chain crosses the hole; no tombstones accumulate.
			int hole = slot;
			for( int next = ( hole + 1 ) & mask; slots[next].value != NULL; next = ( next + 1 ) & mask )
			{
				const int home = ( int )( ( ( unsigned int )slots[next].entity * 0x9E3779B1u ) >> segment.shift );
				if( ( ( next - home ) & mask ) >= ( ( next - hole ) & mask ) )
				{
					slots[hole] = slots[next];
					hole = next;
				}
			}
			slots[hole].value = NULL;
			segment.entries--;
			interactionIndexEntries--;
		}
	}
	if( interactionTable != NULL )
	{
		const size_t index = ( size_t )light * interactionTableWidth + entity;
		if( interactionIndex == NULL && ( interactionTable[index] == NULL ) != ( value == NULL ) )
		{
			interactionIndexEntries += value != NULL ? 1 : -1;
		}
		interactionTable[index] = value;
	}
}

void idRenderWorldLocal::ListInteractionIndex() const
{
	common->Printf( "itab_mode %s interactionKB %" PRIuSIZE " itab_entries %i itab_capacity %i itab_maxProbe %i itab_mismatches %i lateInserts %i\n",
		interactionIndexSparse ? "sparse" : "dense", InteractionIndexBytes() >> 10, interactionIndexEntries, interactionIndexCapacity,
		interactionMaxProbe, interactionMismatches.GetValue(), interactionLateInserts );
	int longest[10] = { 0 };
	if( interactionIndex != NULL )
	{
		for( int light = 0; light < interactionTableHeight; light++ )
		{
			const interactionIndexLight_t& segment = interactionIndexLights[light];
			if( segment.base < 0 )
			{
				continue;
			}
			const interactionIndexSlot_t* slots = interactionIndex + segment.base;
			const int mask = ( int )( ~0u >> segment.shift );
			for( int i = 0; i <= mask; i++ )
			{
				if( slots[i].value == NULL )
				{
					continue;
				}
				const int home = ( int )( ( ( unsigned int )slots[i].entity * 0x9E3779B1u ) >> segment.shift );
				int probes = ( ( i - home ) & mask ) + 1;
				for( int rank = 0; rank < 10; rank++ )
				{
					if( probes > longest[rank] )
					{
						const int displaced = longest[rank];
						longest[rank] = probes;
						probes = displaced;
					}
				}
			}
		}
		// one Printf for the line: its twelve were most of the sparse index's own cost in a small map's INTERACTIONS row
		char line[160];
		int length = idStr::snPrintf( line, sizeof( line ), "longest lookup probes:" );
		for( int rank = 0; rank < 10; rank++ )
		{
			length += idStr::snPrintf( line + length, sizeof( line ) - length, " %i", longest[rank] );
		}
		common->Printf( "%s\n", line );
	}
}

CONSOLE_COMMAND( listInteractionIndex, "prints the current map interaction index", NULL )
{
	if( tr.primaryWorld != NULL )
	{
		tr.primaryWorld->ListInteractionIndex();
	}
}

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
================
idRenderWorldLocal::ProjectDecalOntoWorld
================
*/
void idRenderWorldLocal::ProjectDecalOntoWorld( const idFixedWinding& winding, const idVec3& projectionOrigin, const bool parallel, const float fadeDepth, const idMaterial* material, const int startTime )
{
	decalProjectionParms_t globalParms;

	if( !idRenderModelDecal::CreateProjectionParms( globalParms, winding, projectionOrigin, parallel, fadeDepth, material, startTime ) )
	{
		return;
	}

	// get the world areas touched by the projection volume
	int areas[10];
	int numAreas = BoundsInAreas( globalParms.projectionBounds, areas, 10 );

	idStaticList<const idRenderEntityLocal*, 64> seenEntities;
	idList<const idRenderEntityLocal*> seenOverflow;

	// check all areas for models
	for( int i = 0; i < numAreas; i++ )
	{

		const portalArea_t* area = &portalAreas[ areas[i] ];

		// check all models in this area
		for( const areaReference_t* ref = area->entityRefs.areaNext; ref != &area->entityRefs; ref = ref->areaNext )
		{
			idRenderEntityLocal* def = ref->entity;

			if( def->parms.noOverlays )
			{
				continue;
			}

			if( def->parms.customShader != NULL && !def->parms.customShader->AllowOverlays() )
			{
				continue;
			}

			// completely ignore any dynamic or callback models
			const idRenderModel* model = def->parms.hModel;
			if( def->parms.callback != NULL || model == NULL || model->IsDynamicModel() != DM_STATIC )
			{
				continue;
			}

			idBounds bounds;
			bounds.FromTransformedBounds( model->Bounds( &def->parms ), def->parms.origin, def->parms.axis );

			// if the model bounds do not overlap with the projection bounds
			decalProjectionParms_t localParms;
			if( !globalParms.projectionBounds.IntersectsBounds( bounds ) )
			{
				continue;
			}

			if( numAreas > 1 )
			{
				if( seenEntities.FindIndex( def ) >= 0 || seenOverflow.FindIndex( def ) >= 0 )
				{
					continue;
				}
				if( seenEntities.Num() < seenEntities.Max() )
				{
					seenEntities.Append( def );
				}
				else
				{
					seenOverflow.Append( def );
				}
			}

			// transform the bounding planes, fade planes and texture axis into local space
			idRenderModelDecal::GlobalProjectionParmsToLocal( localParms, globalParms, def->parms.origin, def->parms.axis );
			localParms.force = ( def->parms.customShader != NULL );

			if( def->decals == NULL )
			{
				def->decals = AllocDecal( def->index, startTime );
				SyncEntityCullHotDecalFlag( def );
			}
			def->decals->AddDeferredDecal( localParms );
		}
	}
}

/*
====================
idRenderWorldLocal::ProjectDecal
====================
*/
void idRenderWorldLocal::ProjectDecal( qhandle_t entityHandle, const idFixedWinding& winding, const idVec3& projectionOrigin, const bool parallel, const float fadeDepth, const idMaterial* material, const int startTime )
{
	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		common->Error( "idRenderWorld::ProjectOverlay: index = %i", entityHandle );
		return;
	}

	idRenderEntityLocal*	def = entityDefs[ entityHandle ];
	if( def == NULL )
	{
		return;
	}

	const idRenderModel* model = def->parms.hModel;

	if( model == NULL || model->IsDynamicModel() != DM_STATIC || def->parms.callback != NULL )
	{
		return;
	}

	decalProjectionParms_t globalParms;
	if( !idRenderModelDecal::CreateProjectionParms( globalParms, winding, projectionOrigin, parallel, fadeDepth, material, startTime ) )
	{
		return;
	}

	idBounds bounds;
	bounds.FromTransformedBounds( model->Bounds( &def->parms ), def->parms.origin, def->parms.axis );

	// if the model bounds do not overlap with the projection bounds
	if( !globalParms.projectionBounds.IntersectsBounds( bounds ) )
	{
		return;
	}

	// transform the bounding planes, fade planes and texture axis into local space
	decalProjectionParms_t localParms;
	idRenderModelDecal::GlobalProjectionParmsToLocal( localParms, globalParms, def->parms.origin, def->parms.axis );
	localParms.force = ( def->parms.customShader != NULL );

	if( def->decals == NULL )
	{
		def->decals = AllocDecal( def->index, startTime );
		SyncEntityCullHotDecalFlag( def );
	}
	def->decals->AddDeferredDecal( localParms );
}

/*
====================
idRenderWorldLocal::ProjectOverlay
====================
*/
void idRenderWorldLocal::ProjectOverlay( qhandle_t entityHandle, const idPlane localTextureAxis[2], const idMaterial* material, const int startTime )
{
	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		common->Error( "idRenderWorld::ProjectOverlay: index = %i", entityHandle );
		return;
	}

	idRenderEntityLocal*	def = entityDefs[ entityHandle ];
	if( def == NULL )
	{
		return;
	}

	const idRenderModel* model = def->parms.hModel;
	if( model->IsDynamicModel() != DM_CACHED )  	// FIXME: probably should be MD5 only
	{
		return;
	}

	overlayProjectionParms_t localParms;
	localParms.localTextureAxis[0] = localTextureAxis[0];
	localParms.localTextureAxis[1] = localTextureAxis[1];
	localParms.material = material;
	localParms.startTime = startTime;

	if( def->overlays == NULL )
	{
		def->overlays = AllocOverlay( def->index, startTime );
	}
	def->overlays->AddDeferredOverlay( localParms );
}

/*
====================
idRenderWorldLocal::AllocDecal
====================
*/
idRenderModelDecal* idRenderWorldLocal::AllocDecal( qhandle_t newEntityHandle, int startTime )
{
	int oldest = 0;
	int oldestTime = MAX_TYPE( oldestTime );
	for( int i = 0; i < decals.Num(); i++ )
	{
		if( decals[i].lastStartTime < oldestTime )
		{
			oldestTime = decals[i].lastStartTime;
			oldest = i;
		}
	}

	// remove any reference another model may still have to this decal
	if( decals[oldest].entityHandle >= 0 && decals[oldest].entityHandle < entityDefs.Num() )
	{
		idRenderEntityLocal*	def = entityDefs[decals[oldest].entityHandle];
		if( def != NULL && def->decals == decals[oldest].decals )
		{
			def->decals = NULL;
			SyncEntityCullHotDecalFlag( def );
		}
	}

	decals[oldest].entityHandle = newEntityHandle;
	decals[oldest].lastStartTime = startTime;
	decals[oldest].decals->ReUse();

	return decals[oldest].decals;
}

/*
====================
idRenderWorldLocal::AllocOverlay
====================
*/
idRenderModelOverlay* idRenderWorldLocal::AllocOverlay( qhandle_t newEntityHandle, int startTime )
{
	int oldest = 0;
	int oldestTime = MAX_TYPE( oldestTime );
	for( int i = 0; i < overlays.Num(); i++ )
	{
		if( overlays[i].lastStartTime < oldestTime )
		{
			oldestTime = overlays[i].lastStartTime;
			oldest = i;
		}
	}

	// remove any reference another model may still have to this overlay
	if( overlays[oldest].entityHandle >= 0 && overlays[oldest].entityHandle < entityDefs.Num() )
	{
		idRenderEntityLocal*	def = entityDefs[overlays[oldest].entityHandle];
		if( def != NULL && def->overlays == overlays[oldest].overlays )
		{
			def->overlays = NULL;
		}
	}

	overlays[oldest].entityHandle = newEntityHandle;
	overlays[oldest].lastStartTime = startTime;
	overlays[oldest].overlays->ReUse();

	return overlays[oldest].overlays;
}

/*
====================
idRenderWorldLocal::RemoveDecals
====================
*/
void idRenderWorldLocal::RemoveDecals( qhandle_t entityHandle )
{
	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		common->Error( "idRenderWorld::ProjectOverlay: index = %i", entityHandle );
		return;
	}

	idRenderEntityLocal*	def = entityDefs[ entityHandle ];
	if( !def )
	{
		return;
	}

	R_FreeEntityDefDecals( def );
	R_FreeEntityDefOverlay( def );
}

/*
====================
idRenderWorldLocal::SetRenderView

Sets the current view so any calls to the render world will use the correct parms.
====================
*/
void idRenderWorldLocal::SetRenderView( const renderView_t* renderView )
{
	tr.primaryRenderView = *renderView;
}

/*
====================
idRenderWorldLocal::RenderScene

Draw a 3D view into a part of the window, then return
to 2D drawing.

Rendering a scene may require multiple views to be rendered
to handle mirrors,
====================
*/
void idRenderWorldLocal::RenderScene( const renderView_t* renderView )
{
	if( !tr.IsInitialized() )
	{
		return;
	}

	renderView_t copy = *renderView;

	// skip front end rendering work, which will result
	// in only gui drawing
	if( r_skipFrontEnd.GetBool() )
	{
		return;
	}

	SCOPED_PROFILE_EVENT( "RenderWorld::RenderScene" );

	if( renderView->fov_x <= 0 || renderView->fov_y <= 0 )
	{
		common->Error( "idRenderWorld::RenderScene: bad FOVs: %f, %f", renderView->fov_x, renderView->fov_y );
	}

	// close any gui drawing
	tr.guiModel->EmitFullScreen();
	tr.guiModel->Clear();

	int startTime = Sys_Microseconds();

	// setup view parms for the initial view
	viewDef_t* parms = ( viewDef_t* )R_ClearedFrameAlloc( sizeof( *parms ), FRAME_ALLOC_VIEW_DEF );
	parms->renderView = *renderView;
	parms->targetRender = nullptr;

	if( tr.takingScreenshot )
	{
		parms->renderView.forceUpdate = true;
	}

	int windowWidth = tr.GetWidth();
	int windowHeight = tr.GetHeight();

	if( parms->renderView.rdflags & RDF_IRRADIANCE )
	{
		windowWidth = ENVPROBE_CAPTURE_SIZE;
		windowHeight = ENVPROBE_CAPTURE_SIZE;

		tr.CropRenderSize( 0, 0, windowWidth, windowHeight, true );
		tr.GetCroppedViewport( &parms->viewport );
	}
	else
	{
		tr.PerformResolutionScaling( windowWidth, windowHeight );

		// screenFraction is just for quickly testing fill rate limitations
		if( r_screenFraction.GetInteger() != 100 )
		{
			windowWidth = ( windowWidth * r_screenFraction.GetInteger() ) / 100;
			windowHeight = ( windowHeight * r_screenFraction.GetInteger() ) / 100;
		}
		tr.CropRenderSize( windowWidth, windowHeight );
		tr.GetCroppedViewport( &parms->viewport );
	}

	// ---- TRACK J ( WP-J32 ): the view's place in the window is its crop; under a method that supersamples, a view that is
	// not a capture is drawn at the frame's factor: its viewport is that place scaled edge by edge, so a full-window view
	// fills the render-size images exactly. The crop stays in window pixels, for the 2D and the captures between views.
	// Mirror and portal subviews copy this view and follow it ( tr_frontend_subview.cpp ) ----
	// The frame's factor is decided again at its first RenderScene where the window or a cvar changed since the frame's
	// commands started, so it is capped for the window size these views are built at; the images are made for that size
	// and factor. A crop that reaches past that window ( a crop stack of the size before ) is held inside it, so the
	// scaled viewport never passes the render-size images ----
	R_SupersampleFrameRefresh();
	parms->windowRect = parms->viewport;
	parms->superSample = 1.0f;
	parms->readsSceneCopy = false;
	parms->readsCurrentRender = false;
	parms->hasBumpyEnv2 = false;
	parms->hasDecalNormals = false;
	parms->hasDecalRoughness = false;
	if( tr.superSampleQuarters > 4 && !( parms->renderView.rdflags & RDF_IRRADIANCE ) )
	{
		idScreenRect& windowRect = parms->windowRect;
		windowRect.x1 = ( short )idMath::ClampInt( 0, tr.superSampleWindow[0] - 1, windowRect.x1 );
		windowRect.x2 = ( short )idMath::ClampInt( windowRect.x1, tr.superSampleWindow[0] - 1, windowRect.x2 );
		windowRect.y1 = ( short )idMath::ClampInt( 0, tr.superSampleWindow[1] - 1, windowRect.y1 );
		windowRect.y2 = ( short )idMath::ClampInt( windowRect.y1, tr.superSampleWindow[1] - 1, windowRect.y2 );
		parms->viewport = R_SupersampleRect( windowRect, tr.superSampleQuarters );
		parms->superSample = tr.superSampleQuarters * 0.25f;
	}
	// ---- END TRACK J ----

	// the scissor bounds may be shrunk in subviews even if
	// the viewport stays the same
	// this scissor range is local inside the viewport
	parms->scissor.x1 = 0;
	parms->scissor.y1 = 0;
	parms->scissor.x2 = parms->viewport.x2 - parms->viewport.x1;
	parms->scissor.y2 = parms->viewport.y2 - parms->viewport.y1;

	parms->isSubview = false;
	parms->isObliqueProjection = false;
	parms->initialViewAreaOrigin = renderView->vieworg;
	parms->renderWorld = this;

	// see if the view needs to reverse the culling sense in mirrors
	// or environment cube sides
	idVec3	cross;
	cross = parms->renderView.viewaxis[1].Cross( parms->renderView.viewaxis[2] );
	if( cross * parms->renderView.viewaxis[0] > 0 )
	{
		parms->isMirror = false;
	}
	else
	{
		parms->isMirror = true;
	}

	// save this world for use by some console commands; do not let nested or non-main GUI render windows clobber it
	if( tr.viewDef == NULL && ( ( renderView->rdflags & RDF_MAINVIEW ) != 0 || tr.primaryWorld == NULL ) )
	{
		tr.primaryWorld = this;
		tr.primaryRenderView = *renderView;
		tr.primaryView = parms;
	}

	// Re-derive spot-emitter globalLightBounds if r_emitterTightSpotBounds or r_showEmitters != 0 changed
	const int wantTightSpotBounds = ( r_emitterTightSpotBounds.GetBool() && r_showEmitters.GetInteger() == 0 ) ? 1 : 0;
	if( tightSpotBoundsState != wantTightSpotBounds )
	{
		const int prevTightState = tightSpotBoundsState;
		tightSpotBoundsState = wantTightSpotBounds;
		for( int i = 0; i < lightDefs.Num(); i++ )
		{
			idRenderLightLocal* light = lightDefs[i];
			if( light != NULL && R_LightUsesEmitterPath( light->parms.emitter ) && light->parms.emitter.shape == EM_SPOT )
			{
				R_DeriveLightData( light );
				if( prevTightState != -1 )
				{
					light->lastShapeFrameNum = tr.frameCount;
				}
			}
		}
	}

	// WP-EMISSIVE-LIGHTS (SFX-D13, F1 P1-1): update Tier-1 emissive proxy lights on main thread before R_AddLights
	UpdateEmissiveProxyLights( parms, &parms->renderView );

	// rendering this view may cause other views to be rendered
	// for mirrors / portals / shadows / environment maps
	// this will also cause any necessary entities and lights to be
	// updated to the demo file
	R_RenderView( parms );

	// render any post processing after the view and all its subviews has been draw
	R_RenderPostProcess( parms );

#if 0
	for( int i = 0; i < entityDefs.Num(); i++ )
	{
		idRenderEntityLocal*	def = entityDefs[i];
		if( !def )
		{
			continue;
		}
		if( def->parms.callback )
		{
			continue;
		}
		if( def->parms.hModel->IsDynamicModel() == DM_CONTINUOUS )
		{
		}
	}
#endif

	tr.UnCrop();

	int endTime = Sys_Microseconds();

	tr.pc.frontEndMicroSec += endTime - startTime;

	// prepare for any 2D drawing after this
	tr.guiModel->Clear();
}

/*
===================
idRenderWorldLocal::NumAreas
===================
*/
int idRenderWorldLocal::NumAreas() const
{
	return numPortalAreas;
}

/*
===================
idRenderWorldLocal::NumPortalsInArea
===================
*/
int idRenderWorldLocal::NumPortalsInArea( int areaNum )
{
	portalArea_t*	area;
	int				count;
	portal_t*		portal;

	if( areaNum >= numPortalAreas || areaNum < 0 )
	{
		common->Error( "idRenderWorld::NumPortalsInArea: bad areanum %i", areaNum );
	}
	area = &portalAreas[areaNum];

	count = 0;
	for( portal = area->portals; portal; portal = portal->next )
	{
		count++;
	}
	return count;
}

/*
===================
idRenderWorldLocal::GetPortal
===================
*/
exitPortal_t idRenderWorldLocal::GetPortal( int areaNum, int portalNum )
{
	portalArea_t*	area;
	int				count;
	portal_t*		portal;
	exitPortal_t	ret;

	if( areaNum > numPortalAreas )
	{
		common->Error( "idRenderWorld::GetPortal: areaNum > numAreas" );
	}
	area = &portalAreas[areaNum];

	count = 0;
	for( portal = area->portals; portal; portal = portal->next )
	{
		if( count == portalNum )
		{
			ret.areas[0] = areaNum;
			ret.areas[1] = portal->intoArea;
			ret.w = portal->w;
			ret.blockingBits = portal->doublePortal->blockingBits;
			ret.portalHandle = portal->doublePortal - doublePortals + 1;
			return ret;
		}
		count++;
	}

	common->Error( "idRenderWorld::GetPortal: portalNum > numPortals" );

	memset( &ret, 0, sizeof( ret ) );
	return ret;
}

/*
===================
RB: idRenderWorldLocal::AreaBounds
===================
*/
idBounds idRenderWorldLocal::AreaBounds( int areaNum ) const
{
	if( areaNum < 0 || areaNum > numPortalAreas )
	{
		common->Error( "idRenderWorld::GetPortal: areaNum > numAreas" );
	}

	portalArea_t* area = &portalAreas[areaNum];

	return area->globalBounds;
}

/*
===============
idRenderWorldLocal::PointInAreaNum

Will return -1 if the point is not in an area, otherwise
it will return 0 <= value < tr.world->numPortalAreas
===============
*/
int idRenderWorldLocal::PointInArea( const idVec3& point ) const
{
	areaNode_t*	node;
	int			nodeNum;
	float		d;

	node = areaNodes;
	if( !node )
	{
		return -1;
	}
	while( 1 )
	{
		d = point * node->plane.Normal() + node->plane[3];
		if( d > 0 )
		{
			nodeNum = node->children[0];
		}
		else
		{
			nodeNum = node->children[1];
		}
		if( nodeNum == 0 )
		{
			return -1;		// in solid
		}
		if( nodeNum < 0 )
		{
			nodeNum = -1 - nodeNum;
			if( nodeNum >= numPortalAreas )
			{
				common->Error( "idRenderWorld::PointInArea: area out of range" );
			}
			return nodeNum;
		}
		node = areaNodes + nodeNum;
	}

	return -1;
}

/*
===================
idRenderWorldLocal::BoundsInAreas_r
===================
*/
void idRenderWorldLocal::BoundsInAreas_r( int nodeNum, const idBounds& bounds, int* areas, int* numAreas, int maxAreas ) const
{
	int side, i;
	areaNode_t* node;

	do
	{
		if( nodeNum < 0 )
		{
			nodeNum = -1 - nodeNum;

			for( i = 0; i < ( *numAreas ); i++ )
			{
				if( areas[i] == nodeNum )
				{
					break;
				}
			}
			if( i >= ( *numAreas ) && ( *numAreas ) < maxAreas )
			{
				areas[( *numAreas )++] = nodeNum;
			}
			return;
		}

		node = areaNodes + nodeNum;

		side = bounds.PlaneSide( node->plane );
		if( side == PLANESIDE_FRONT )
		{
			nodeNum = node->children[0];
		}
		else if( side == PLANESIDE_BACK )
		{
			nodeNum = node->children[1];
		}
		else
		{
			if( node->children[1] != 0 )
			{
				BoundsInAreas_r( node->children[1], bounds, areas, numAreas, maxAreas );
				if( ( *numAreas ) >= maxAreas )
				{
					return;
				}
			}
			nodeNum = node->children[0];
		}
	}
	while( nodeNum != 0 );

	return;
}

/*
===================
idRenderWorldLocal::BoundsInAreas

  fills the *areas array with the number of the areas the bounds are in
  returns the total number of areas the bounds are in
===================
*/
int idRenderWorldLocal::BoundsInAreas( const idBounds& bounds, int* areas, int maxAreas ) const
{
	int numAreas = 0;

	assert( areas );
	assert( bounds[0][0] <= bounds[1][0] && bounds[0][1] <= bounds[1][1] && bounds[0][2] <= bounds[1][2] );

	// Sink Render Bridge fast-path: synthetic single-area world bypasses < 1e4f BSP assert
	if( numPortalAreas == 1 && numAreaNodes == 0 && areaNodes != NULL )
	{
		if( maxAreas > 0 )
		{
			areas[0] = 0;
			return 1;
		}
		return 0;
	}

	assert( bounds[1][0] - bounds[0][0] < 1e4f && bounds[1][1] - bounds[0][1] < 1e4f && bounds[1][2] - bounds[0][2] < 1e4f );

	if( !areaNodes )
	{
		return numAreas;
	}
	BoundsInAreas_r( 0, bounds, areas, &numAreas, maxAreas );
	return numAreas;
}

/*
================
idRenderWorldLocal::GuiTrace

checks a ray trace against any gui surfaces in an entity, returning the
fraction location of the trace on the gui surface, or -1,-1 if no hit.
this doesn't do any occlusion testing, simply ignoring non-gui surfaces.
start / end are in global world coordinates.
================
*/
guiPoint_t idRenderWorldLocal::GuiTrace( qhandle_t entityHandle, const idVec3 start, const idVec3 end ) const
{
	guiPoint_t	pt;
	pt.x = pt.y = -1;
	pt.guiId = 0;

	if( ( entityHandle < 0 ) || ( entityHandle >= entityDefs.Num() ) )
	{
		common->Printf( "idRenderWorld::GuiTrace: invalid handle %i\n", entityHandle );
		return pt;
	}

	idRenderEntityLocal* def = entityDefs[entityHandle];
	if( def == NULL )
	{
		common->Printf( "idRenderWorld::GuiTrace: handle %i is NULL\n", entityHandle );
		return pt;
	}

	idRenderModel* model = def->parms.hModel;
	if( model == NULL || model->IsDynamicModel() != DM_STATIC || def->parms.callback != NULL )
	{
		return pt;
	}

	// transform the points into local space
	idVec3 localStart, localEnd;
	R_GlobalPointToLocal( def->modelMatrix, start, localStart );
	R_GlobalPointToLocal( def->modelMatrix, end, localEnd );

	for( int i = 0; i < model->NumSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );

		const srfTriangles_t* tri = surf->geometry;
		if( tri == NULL )
		{
			continue;
		}

		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );
		if( shader == NULL )
		{
			continue;
		}
		// only trace against gui surfaces
		if( !shader->HasGui() )
		{
			continue;
		}

		localTrace_t local = R_LocalTrace( localStart, localEnd, 0.0f, tri );
		if( local.fraction < 1.0f )
		{
			idVec3 origin, axis[3];

			R_SurfaceToTextureAxis( tri, origin, axis );
			const idVec3 cursor = local.point - origin;

			float axisLen[2];
			axisLen[0] = axis[0].Length();
			axisLen[1] = axis[1].Length();

			pt.x = ( cursor * axis[0] ) / ( axisLen[0] * axisLen[0] );
			pt.y = ( cursor * axis[1] ) / ( axisLen[1] * axisLen[1] );
			pt.guiId = shader->GetEntityGui();

			return pt;
		}
	}

	return pt;
}

/*
===================
R_TransformTraceToModelLocal / R_TransformLocalNormalToWorld

Handles orthogonal scaled refEnt->axis (S * R) without transpose-inverting scale or
emitting non-unit normals in ModelTrace / Trace. Fast-path untouched for unit axes.
===================
*/
static void R_PrepareScaledTrace( const idMat3& axis, const idVec3& origin, const idVec3& start, const idVec3& end, float radius,
								  float modelMatrix[16], idVec3& localStart, idVec3& localEnd, float& localRadius,
								  bool& outScaled, idVec3& outInvRowLenSqr )
{
	R_AxisToModelMatrix( axis, origin, modelMatrix );
	R_GlobalPointToLocal( modelMatrix, start, localStart );
	R_GlobalPointToLocal( modelMatrix, end, localEnd );
	localRadius = radius;
	outScaled = false;
	outInvRowLenSqr.Set( 1.0f, 1.0f, 1.0f );

	const float lenSqr0 = axis[0].LengthSqr();
	const float lenSqr1 = axis[1].LengthSqr();
	const float lenSqr2 = axis[2].LengthSqr();
	if( ( idMath::Fabs( lenSqr0 - 1.0f ) > 1e-4f || idMath::Fabs( lenSqr1 - 1.0f ) > 1e-4f || idMath::Fabs( lenSqr2 - 1.0f ) > 1e-4f ) &&
		lenSqr0 > 1e-6f && lenSqr1 > 1e-6f && lenSqr2 > 1e-6f )
	{
		outScaled = true;
		outInvRowLenSqr.Set( 1.0f / lenSqr0, 1.0f / lenSqr1, 1.0f / lenSqr2 );
		localStart.x *= outInvRowLenSqr.x;
		localStart.y *= outInvRowLenSqr.y;
		localStart.z *= outInvRowLenSqr.z;
		localEnd.x *= outInvRowLenSqr.x;
		localEnd.y *= outInvRowLenSqr.y;
		localEnd.z *= outInvRowLenSqr.z;
		if( radius > 0.0f )
		{
			const float minLenSqr = Min( lenSqr0, Min( lenSqr1, lenSqr2 ) );
			localRadius = radius * idMath::InvSqrt( minLenSqr );
		}
	}
}

static ID_INLINE idVec3 R_TransformLocalNormalToWorld( const idVec3& localNormal, const idMat3& axis, bool scaled, const idVec3& invRowLenSqr )
{
	if( !scaled )
	{
		return localNormal * axis;
	}
	idVec3 worldNormal = idVec3( localNormal.x * invRowLenSqr.x, localNormal.y * invRowLenSqr.y, localNormal.z * invRowLenSqr.z ) * axis;
	if( worldNormal.Normalize() == 0.0f )
	{
		worldNormal = localNormal * axis;
		worldNormal.Normalize();
	}
	return worldNormal;
}

/*
===================
R_RaySegmentIntersectsBounds

WP-CQ3: Conservative slab test for local segment start + t * (end - start), t in [0, maxFraction],
against bounds expanded by a scale-aware + radius margin. Returns true on cleared/non-finite bounds.
===================
*/
static ID_INLINE bool R_RaySegmentIntersectsBounds( const idVec3& start, const idVec3& end,
													const idBounds& bounds, const float margin,
													const float maxFraction )
{
	if( bounds.IsCleared() || !std::isfinite( margin ) || !std::isfinite( maxFraction ) )
	{
		return true;
	}
	float tmin = 0.0f;
	float tmax = maxFraction;
	if( tmax < 0.0f )
	{
		return false;
	}
	for( int axis = 0; axis < 3; axis++ )
	{
		const float bmin = bounds[0][axis] - margin;
		const float bmax = bounds[1][axis] + margin;
		const float s = start[axis];
		const float d = end[axis] - s;
		if( !std::isfinite( bmin ) || !std::isfinite( bmax ) || !std::isfinite( s ) || !std::isfinite( d ) )
		{
			return true;
		}
		if( idMath::Fabs( d ) < 1e-12f )
		{
			const float segEnd = s + d * maxFraction;
			if( ( s < bmin && segEnd < bmin ) || ( s > bmax && segEnd > bmax ) )
			{
				return false;
			}
		}
		else
		{
			const float invD = 1.0f / d;
			float t0 = ( bmin - s ) * invD;
			float t1 = ( bmax - s ) * invD;
			if( t0 > t1 )
			{
				SwapValues( t0, t1 );
			}
			if( t0 > tmin )
			{
				tmin = t0;
			}
			if( t1 < tmax )
			{
				tmax = t1;
			}
			if( tmin > tmax )
			{
				return false;
			}
		}
	}
	return true;
}

/*
===================
R_TraceBaselineModel / R_VerifyModelTraceResult

WP-CQ3: Unculled baseline trace against an already-resolved model (never instantiating twice)
and exact A/B verification under r_traceVerify 1.
===================
*/
static idSysInterlockedInteger s_traceVerifyMismatches;

static void R_TraceBaselineModel( modelTrace_t& outTrace, const idRenderEntityLocal* def, const idRenderModel* model,
								  const float modelMatrix[16], const idVec3& localStart, const idVec3& localEnd,
								  const float localRadius, const bool axisScaled, const idVec3& invRowLenSqr,
								  const idVec3& worldEnd )
{
	memset( &outTrace, 0, sizeof( outTrace ) );
	outTrace.fraction = 1.0f;
	outTrace.point = worldEnd;

	if( model == NULL )
	{
		return;
	}

	const renderEntity_t* refEnt = &def->parms;
	const int numBase = model->NumBaseSurfaces();

	bool collisionSurface = false;
	for( int i = 0; i < numBase; i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL )
		{
			continue;
		}
		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );
		if( shader != NULL && ( shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			collisionSurface = true;
			break;
		}
	}

	for( int i = 0; i < numBase; i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL || surf->geometry == NULL )
		{
			continue;
		}
		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );
		if( shader == NULL )
		{
			continue;
		}

		if( collisionSurface )
		{
			if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
			{
				continue;
			}
		}
		else
		{
			if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
			{
				continue;
			}
		}

		localTrace_t localTrace = R_LocalTrace( localStart, localEnd, localRadius, surf->geometry );

		if( localTrace.fraction < outTrace.fraction )
		{
			outTrace.fraction = localTrace.fraction;
			R_LocalPointToGlobal( modelMatrix, localTrace.point, outTrace.point );
			outTrace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
			outTrace.material = shader;
			outTrace.entity = &def->parms;
			outTrace.jointNumber = refEnt->hModel->NearestJoint( surf->id, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
		}
	}
}

static void R_VerifyModelTraceResult( const modelTrace_t& fastTrace, const modelTrace_t& baseTrace,
									  qhandle_t entityHandle, const char* modelName,
									  const idVec3& start, const idVec3& end )
{
	const bool fastHit = ( fastTrace.fraction < 1.0f );
	const bool baseHit = ( baseTrace.fraction < 1.0f );

	bool mismatch = ( fastHit != baseHit );
	if( !mismatch && fastHit )
	{
		const float fracDiff = idMath::Fabs( fastTrace.fraction - baseTrace.fraction );
		const float pointTol = 0.03f;
		const float pointDiff = ( fastTrace.point - baseTrace.point ).Length();
		const float normalDiff = ( fastTrace.normal - baseTrace.normal ).Length();

		if( fracDiff > 1e-3f || pointDiff > pointTol || normalDiff > 1e-2f ||
			fastTrace.material != baseTrace.material || fastTrace.jointNumber != baseTrace.jointNumber )
		{
			mismatch = true;
		}
	}

	if( mismatch )
	{
		const int count = s_traceVerifyMismatches.Increment();
		if( count <= 64 || ( count % 1000 ) == 0 )
		{
			common->Warning( "r_traceVerify mismatch #%d on entity %d (%s): hit=%d/%d frac=%.6f/%.6f pt=(%.3f %.3f %.3f)/(%.3f %.3f %.3f) n=(%.3f %.3f %.3f)/(%.3f %.3f %.3f) mat=%s/%s joint=%d/%d",
							 count, ( int )entityHandle, ( modelName != NULL ) ? modelName : "<null>",
							 fastHit ? 1 : 0, baseHit ? 1 : 0,
							 fastTrace.fraction, baseTrace.fraction,
							 fastTrace.point.x, fastTrace.point.y, fastTrace.point.z,
							 baseTrace.point.x, baseTrace.point.y, baseTrace.point.z,
							 fastTrace.normal.x, fastTrace.normal.y, fastTrace.normal.z,
							 baseTrace.normal.x, baseTrace.normal.y, baseTrace.normal.z,
							 ( fastTrace.material != NULL ) ? fastTrace.material->GetName() : "<null>",
							 ( baseTrace.material != NULL ) ? baseTrace.material->GetName() : "<null>",
							 fastTrace.jointNumber, baseTrace.jointNumber );
		}
	}
}

/*
===================
R_CanUseFastSkeletalModelTrace / R_ModelTraceCallbackIsPrepared

WP-CQ4 (Hazard 7): Shared fast-skeletal eligibility predicate and read-only callback
freshness check used by ModelTrace, PrepareModelTrace, and ModelTraceReadOnly.
===================
*/
static ID_INLINE bool R_CanUseFastSkeletalModelTrace( const renderEntity_t* refEnt )
{
	if( refEnt == NULL || !( r_traceSurfaceCull.GetBool() || r_traceSkinCache.GetBool() ) || r_showSkel.GetInteger() > 1 )
	{
		return false;
	}
	const idRenderModel* baseModel = refEnt->hModel;
	if( baseModel == NULL || baseModel->IsDynamicModel() == DM_STATIC )
	{
		return false;
	}
	const int numTraceSurfaces = baseModel->NumTraceSurfaces();
	const idJointMat* invDefaultPose = baseModel->GetInvertedDefaultPose();
	const int numModelJoints = baseModel->NumJoints();
	return ( numTraceSurfaces > 0 &&
			 invDefaultPose != NULL &&
			 refEnt->joints != NULL &&
			 numModelJoints > 0 &&
			 numModelJoints <= 256 &&
			 refEnt->numJoints == numModelJoints );
}

static ID_INLINE bool R_ModelTraceCallbackIsPrepared( const idRenderEntityLocal* def )
{
	if( def->parms.callback == NULL )
	{
		return true;
	}
	const int curGameTime = R_GetEntityCurrentGameTime( def, tr.viewDef );
	if( curGameTime >= 0 && def->prepareTraceFrameCount == tr.frameCount && def->prepareTraceGameTime == curGameTime )
	{
		if( def->parms.poseSortKey == 0 )
		{
			return true;
		}
		const uint64 curPose = R_ReadEntityPoseVersion( &def->parms );
		const uint64 expectedPose = ( def->dynamicModel != NULL ) ? def->lastBuiltPoseVersion : def->lastCallbackPoseVersion;
		if( curPose == 0 || curPose == expectedPose )
		{
			return true;
		}
	}
	if( tr.viewDef != NULL && def->callbackViewCount == tr.viewCount && def->callbackViewCount != 0 )
	{
		return true;
	}
	if( def->parms.poseSortKey != 0 && curGameTime >= 0 &&
		def->callbackFrameCount == tr.frameCount && def->callbackGameTime == curGameTime )
	{
		const uint64 curPose = R_ReadEntityPoseVersion( &def->parms );
		const uint64 expectedPose = ( def->dynamicModel != NULL ) ? def->lastBuiltPoseVersion : def->lastCallbackPoseVersion;
		if( curPose != 0 && curPose == expectedPose )
		{
			return true;
		}
	}
	if( def->dynamicModel != NULL && tr.frameCount > 0 && def->dynamicModelFrameCount == tr.frameCount &&
		curGameTime >= 0 && def->callbackGameTime == curGameTime &&
		( def->parms.poseSortKey == 0 || R_ReadEntityPoseVersion( &def->parms ) == 0 ) )
	{
		return true;
	}
	return false;
}

/*
===================
idRenderWorldLocal::PrepareModelTrace

WP-CQ4 (Hazard 7): Main-thread-only pre-pass before parallel collision workers run.
Ensures deferred entity callbacks are current and materializes def->dynamicModel for
any non-static entity that cannot use the read-only fast skeletal trace path.
===================
*/
void idRenderWorldLocal::PrepareModelTrace( qhandle_t entityHandle ) const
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

	R_EnsureEntityDefCallback( def, NULL );

	const int curGameTime = R_GetEntityCurrentGameTime( def, tr.viewDef );
	const renderEntity_t* refEnt = &def->parms;
	const idRenderModel* baseModel = refEnt->hModel;
	if( baseModel == NULL )
	{
		def->prepareTraceFrameCount = tr.frameCount;
		def->prepareTraceGameTime = curGameTime;
		return;
	}

	const bool useFastSkeletal = R_CanUseFastSkeletalModelTrace( refEnt );
	const bool needsDynamicModel =
		( baseModel->IsDynamicModel() != DM_STATIC ) &&
		( !useFastSkeletal || ( refEnt->callback != NULL && refEnt->poseSortKey == 0 ) );
	if( needsDynamicModel )
	{
		R_EntityDefDynamicModel( def );
	}
	def->prepareTraceFrameCount = tr.frameCount;
	def->prepareTraceGameTime = curGameTime;
}

/*
===================
idRenderWorldLocal::ModelTraceReadOnly

WP-CQ4 (Hazard 7): Strictly read-only, thread-safe model trace for parallel workers.
Never invokes callbacks, never instantiates or clears dynamicModel, never touches
cullHot, tr.pc, or r_traceVerify. Sets outNeedsSerialPrepare = true and returns false
whenever the entity requires main-thread preparation.
===================
*/
bool idRenderWorldLocal::ModelTraceReadOnly( modelTrace_t& trace, qhandle_t entityHandle, const idVec3& start, const idVec3& end, const float radius, bool& outNeedsSerialPrepare ) const
{
	outNeedsSerialPrepare = false;
	memset( &trace, 0, sizeof( trace ) );
	trace.fraction = 1.0f;
	trace.point = end;

	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return false;
	}

	const idRenderEntityLocal* def = entityDefs[entityHandle];
	if( def == NULL )
	{
		return false;
	}

	if( !R_ModelTraceCallbackIsPrepared( def ) )
	{
		outNeedsSerialPrepare = true;
		return false;
	}

	const renderEntity_t* refEnt = &def->parms;
	const idRenderModel* baseModel = refEnt->hModel;
	if( baseModel == NULL )
	{
		return false;
	}

	float modelMatrix[16];
	idVec3 localStart;
	idVec3 localEnd;
	float localRadius = radius;
	bool axisScaled = false;
	idVec3 invRowLenSqr;
	R_PrepareScaledTrace( refEnt->axis, refEnt->origin, start, end, radius, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr );

	const float maxAbs = Max(
		Max( idMath::Fabs( localStart.x ), Max( idMath::Fabs( localStart.y ), idMath::Fabs( localStart.z ) ) ),
		Max( idMath::Fabs( localEnd.x ), Max( idMath::Fabs( localEnd.y ), idMath::Fabs( localEnd.z ) ) ) );
	const float cullMargin = Max( 1e-4f, 1e-5f * maxAbs ) + Max( 0.0f, localRadius );

	if( R_CanUseFastSkeletalModelTrace( refEnt ) )
	{
		const idJointMat* invDefaultPose = baseModel->GetInvertedDefaultPose();
		const int numTraceSurfaces = baseModel->NumTraceSurfaces();
		const int numModelJoints = baseModel->NumJoints();
		const uint64 curPose = R_ReadEntityPoseVersion( refEnt );

		const bool hasRemap = ( refEnt->customSkin != NULL || refEnt->customShader != NULL );
		struct cachedTraceSurf_t
		{
			traceSurface_t		ts;
			const idMaterial*	shader;
			int					surfIndex;
		};
		static const int STACK_TRACE_SURFS = 32;
		cachedTraceSurf_t cachedSurfs[STACK_TRACE_SURFS];
		const bool useSurfCache = ( numTraceSurfaces <= STACK_TRACE_SURFS );
		int numCached = 0;

		bool collisionSurface = false;
		if( useSurfCache )
		{
			for( int i = 0; i < numTraceSurfaces; i++ )
			{
				traceSurface_t& ts = cachedSurfs[numCached].ts;
				if( !baseModel->GetTraceSurface( i, ts ) )
				{
					continue;
				}
				const idMaterial* shader = hasRemap ? R_RemapShaderBySkin( ts.shader, refEnt->customSkin, refEnt->customShader ) : ts.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				if( shader->GetSurfaceFlags() & SURF_COLLISION )
				{
					collisionSurface = true;
				}
				cachedSurfs[numCached].shader = shader;
				cachedSurfs[numCached].surfIndex = i;
				numCached++;
			}
		}
		else
		{
			for( int i = 0; i < numTraceSurfaces; i++ )
			{
				traceSurface_t ts;
				if( !baseModel->GetTraceSurface( i, ts ) )
				{
					continue;
				}
				const idMaterial* shader = hasRemap ? R_RemapShaderBySkin( ts.shader, refEnt->customSkin, refEnt->customShader ) : ts.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				if( shader->GetSurfaceFlags() & SURF_COLLISION )
				{
					collisionSurface = true;
					break;
				}
			}
		}

		// Compute skinning matrices strictly into worker stack-local storage from immutable
		// refEnt->joints and invDefaultPose (never touching cachedDynamicModel / sharedJointsValid).
		alignas( 16 ) idJointMat localSkinMats[256];
		bool skinMatsReady = false;
		const bool allowCache = ( r_traceSkinCache.GetBool() && curPose != 0 );

		auto ensureSkinMats = [&]() -> const idJointMat*
		{
			if( !skinMatsReady )
			{
				R_TraceSkinComputeJoints( localSkinMats, numModelJoints, refEnt->joints, invDefaultPose );
				skinMatsReady = true;
			}
			return localSkinMats;
		};

		struct scratchPosGuard_t
		{
			idVec3* ptr;
			int		cap;
			scratchPosGuard_t() : ptr( NULL ), cap( 0 ) {}
			~scratchPosGuard_t()
			{
				if( ptr != NULL )
				{
					Mem_Free16( ptr );
					ptr = NULL;
					cap = 0;
				}
			}
		} heapScratch;
		idVec3 stackPositions[2048];

		const int pass2Count = useSurfCache ? numCached : numTraceSurfaces;
		for( int idx = 0; idx < pass2Count; idx++ )
		{
			traceSurface_t fetchedTs;
			const traceSurface_t* tsPtr = NULL;
			const idMaterial* shader = NULL;
			int surfIndex = idx;
			if( useSurfCache )
			{
				tsPtr = &cachedSurfs[idx].ts;
				shader = cachedSurfs[idx].shader;
				surfIndex = cachedSurfs[idx].surfIndex;
			}
			else
			{
				if( !baseModel->GetTraceSurface( idx, fetchedTs ) )
				{
					continue;
				}
				shader = hasRemap ? R_RemapShaderBySkin( fetchedTs.shader, refEnt->customSkin, refEnt->customShader ) : fetchedTs.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				tsPtr = &fetchedTs;
			}
			const traceSurface_t& ts = *tsPtr;

			if( collisionSurface )
			{
				if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
				{
					continue;
				}
			}
			else
			{
				if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
				{
					continue;
				}
			}

			localTrace_t localTrace;
			localTrace.fraction = 1.0f;

			if( allowCache )
			{
				traceSkinPin_t pin;
				bool havePos = R_TraceSkinCache_TryPinSurface( def, baseModel, curPose, surfIndex, ts.numVerts, pin );
				if( havePos )
				{
					if( r_traceSurfaceCull.GetBool() && pin.hasBounds &&
						!R_RaySegmentIntersectsBounds( localStart, localEnd, pin.bounds, cullMargin, trace.fraction ) )
					{
						continue;
					}
				}
				else
				{
					if( r_traceSurfaceCull.GetBool() )
					{
						idBounds surfBounds;
						if( baseModel->TraceSurfaceBounds( surfIndex, refEnt, surfBounds ) )
						{
							if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
							{
								continue;
							}
						}
					}
					const idJointMat* sm = ensureSkinMats();
					havePos = R_TraceSkinCache_AcquireSurface( def, baseModel, curPose, surfIndex, ts.verts, ts.numVerts, sm, numModelJoints, pin );
					if( havePos && r_traceSurfaceCull.GetBool() && pin.hasBounds &&
						!R_RaySegmentIntersectsBounds( localStart, localEnd, pin.bounds, cullMargin, trace.fraction ) )
					{
						continue;
					}
				}
				if( !havePos || !pin.IsValid() )
				{
					continue;
				}
				localTrace = R_LocalTracePositions( localStart, localEnd, localRadius, pin.positions, pin.numVerts, ts.indexes, ts.numIndexes );
			}
			else
			{
				if( r_traceSurfaceCull.GetBool() )
				{
					idBounds surfBounds;
					if( baseModel->TraceSurfaceBounds( surfIndex, refEnt, surfBounds ) )
					{
						if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
						{
							continue;
						}
					}
				}
				const idJointMat* sm = ensureSkinMats();
				idVec3* scratchPos = stackPositions;
				if( ts.numVerts > 2048 )
				{
					if( ts.numVerts > heapScratch.cap )
					{
						if( heapScratch.ptr != NULL )
						{
							Mem_Free16( heapScratch.ptr );
							heapScratch.ptr = NULL;
							heapScratch.cap = 0;
						}
						heapScratch.ptr = ( idVec3* )Mem_Alloc16( ( size_t )ts.numVerts * sizeof( idVec3 ), TAG_TEMP );
						heapScratch.cap = ( heapScratch.ptr != NULL ) ? ts.numVerts : 0;
					}
					scratchPos = heapScratch.ptr;
				}
				if( scratchPos == NULL )
				{
					continue;
				}
				R_TraceSkinPositions( scratchPos, ts.verts, ts.numVerts, sm, numModelJoints );
				localTrace = R_LocalTracePositions( localStart, localEnd, localRadius, scratchPos, ts.numVerts, ts.indexes, ts.numIndexes );
			}

			if( localTrace.fraction < trace.fraction )
			{
				trace.fraction = localTrace.fraction;
				R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
				trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
				trace.material = shader;
				trace.entity = refEnt;
				trace.jointNumber = baseModel->NearestJoint( ts.surfaceId, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
			}
		}

		return ( trace.fraction < 1.0f );
	}

	const idRenderModel* model = NULL;
	if( baseModel->IsDynamicModel() == DM_STATIC )
	{
		model = baseModel;
	}
	else
	{
		const uint64 curPose = R_ReadEntityPoseVersion( refEnt );
		const int curGameTime = R_GetEntityCurrentGameTime( def, tr.viewDef );
		const bool dynTimeCurrent = ( tr.frameCount > 0 ) ? ( def->dynamicModelFrameCount == tr.frameCount ) : ( curGameTime >= 0 && def->dynamicModelGameTime == curGameTime );
		const bool poseFresh = ( curPose == 0 ) || ( curPose == def->lastBuiltPoseVersion );
		const bool contFresh = ( baseModel->IsDynamicModel() != DM_CONTINUOUS ) || dynTimeCurrent;
		const bool skinModeFresh = ( refEnt->numJoints <= 0 ) || ( def->dynamicModelGpuSkinned == r_useGPUSkinning.GetBool() );
		if( def->dynamicModel == NULL )
		{
			if( !dynTimeCurrent || !poseFresh || !skinModeFresh )
			{
				outNeedsSerialPrepare = true;
			}
			return false;
		}
		if( !poseFresh || !contFresh || !skinModeFresh )
		{
			outNeedsSerialPrepare = true;
			return false;
		}
		model = def->dynamicModel;
	}

	bool collisionSurface = false;
	for( int i = 0; i < model->NumBaseSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL )
		{
			continue;
		}
		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, refEnt->customSkin, refEnt->customShader );
		if( shader != NULL && ( shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			collisionSurface = true;
			break;
		}
	}

	for( int i = 0; i < model->NumBaseSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL || surf->geometry == NULL )
		{
			continue;
		}
		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, refEnt->customSkin, refEnt->customShader );
		if( shader == NULL )
		{
			continue;
		}

		if( collisionSurface )
		{
			if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
			{
				continue;
			}
		}
		else
		{
			if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
			{
				continue;
			}
		}

		const srfTriangles_t* tri = surf->geometry;
		if( tri->verts == NULL || tri->indexes == NULL || tri->numVerts <= 0 || tri->numIndexes < 3 )
		{
			continue;
		}

		if( r_traceSurfaceCull.GetBool() )
		{
			const idRenderModel* boundsModel = ( refEnt->hModel != NULL ) ? refEnt->hModel : model;
			const int boundsSurfIdx = ( boundsModel == model ) ? i : surf->id;
			idBounds surfBounds;
			if( boundsModel->TraceSurfaceBounds( boundsSurfIdx, refEnt, surfBounds ) )
			{
				if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
				{
					continue;
				}
			}
		}

		localTrace_t localTrace = R_LocalTrace( localStart, localEnd, localRadius, tri );

		if( localTrace.fraction < trace.fraction )
		{
			trace.fraction = localTrace.fraction;
			R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
			trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
			trace.material = shader;
			trace.entity = refEnt;
			trace.jointNumber = baseModel->NearestJoint( surf->id, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
		}
	}

	return ( trace.fraction < 1.0f );
}

/*
===================
idRenderWorldLocal::ModelTrace
===================
*/
bool idRenderWorldLocal::ModelTrace( modelTrace_t& trace, qhandle_t entityHandle, const idVec3& start, const idVec3& end, const float radius ) const
{

	memset( &trace, 0, sizeof( trace ) );
	trace.fraction = 1.0f;
	trace.point = end;

	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return false;
	}

	idRenderEntityLocal*	def = entityDefs[entityHandle];
	if( def == NULL )
	{
		return false;
	}

	renderEntity_t* refEnt = &def->parms;

	// Contract 5.2: run entity callback strictly BEFORE reading hModel, joints, or poseVersion.
	R_EnsureEntityDefCallback( def, NULL );

	// transform the points into local space
	float modelMatrix[16];
	idVec3 localStart;
	idVec3 localEnd;
	float localRadius = radius;
	bool axisScaled = false;
	idVec3 invRowLenSqr;
	R_PrepareScaledTrace( refEnt->axis, refEnt->origin, start, end, radius, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr );

	const float maxAbs = Max(
		Max( idMath::Fabs( localStart.x ), Max( idMath::Fabs( localStart.y ), idMath::Fabs( localStart.z ) ) ),
		Max( idMath::Fabs( localEnd.x ), Max( idMath::Fabs( localEnd.y ), idMath::Fabs( localEnd.z ) ) ) );
	const float cullMargin = Max( 1e-4f, 1e-5f * maxAbs ) + Max( 0.0f, localRadius );

	const idRenderModel* baseModel = refEnt->hModel;
	const idJointMat* invDefaultPose = ( baseModel != NULL ) ? baseModel->GetInvertedDefaultPose() : NULL;
	const int numTraceSurfaces = ( baseModel != NULL ) ? baseModel->NumTraceSurfaces() : 0;
	const int numModelJoints = ( baseModel != NULL ) ? baseModel->NumJoints() : 0;

	const bool useFastSkeletal = R_CanUseFastSkeletalModelTrace( refEnt );

	if( useFastSkeletal )
	{
		const uint64 curPose = R_ReadEntityPoseVersion( refEnt );

		const bool hasRemap = ( refEnt->customSkin != NULL || refEnt->customShader != NULL );
		struct cachedTraceSurf_t
		{
			traceSurface_t		ts;
			const idMaterial*	shader;
			int					surfIndex;
		};
		static const int STACK_TRACE_SURFS = 32;
		cachedTraceSurf_t cachedSurfs[STACK_TRACE_SURFS];
		const bool useSurfCache = ( numTraceSurfaces <= STACK_TRACE_SURFS );
		int numCached = 0;

		// Pre-pass: match InstantiateDynamicModel nodraw filtering and detect explicit SURF_COLLISION surfaces
		bool collisionSurface = false;
		if( useSurfCache )
		{
			for( int i = 0; i < numTraceSurfaces; i++ )
			{
				traceSurface_t& ts = cachedSurfs[numCached].ts;
				if( !baseModel->GetTraceSurface( i, ts ) )
				{
					continue;
				}
				const idMaterial* shader = hasRemap ? R_RemapShaderBySkin( ts.shader, refEnt->customSkin, refEnt->customShader ) : ts.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				if( shader->GetSurfaceFlags() & SURF_COLLISION )
				{
					collisionSurface = true;
				}
				cachedSurfs[numCached].shader = shader;
				cachedSurfs[numCached].surfIndex = i;
				numCached++;
			}
		}
		else
		{
			for( int i = 0; i < numTraceSurfaces; i++ )
			{
				traceSurface_t ts;
				if( !baseModel->GetTraceSurface( i, ts ) )
				{
					continue;
				}
				const idMaterial* shader = hasRemap ? R_RemapShaderBySkin( ts.shader, refEnt->customSkin, refEnt->customShader ) : ts.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				if( shader->GetSurfaceFlags() & SURF_COLLISION )
				{
					collisionSurface = true;
					break;
				}
			}
		}

		alignas( 16 ) idJointMat localSkinMats[256];
		const idJointMat* skinMatsPtr = NULL;
		bool skinMatsReady = false;
		const bool allowCache = ( r_traceSkinCache.GetBool() && curPose != 0 );

		auto ensureSkinMats = [&]() -> const idJointMat*
		{
			if( skinMatsReady )
			{
				return skinMatsPtr;
			}
			skinMatsReady = true;
			if( curPose != 0 && def->sharedJointsValid && def->sharedJointsPoseVersion == curPose &&
				def->lastBuiltPoseVersion == curPose && def->dynamicModel != NULL &&
				def->dynamicModel == def->cachedDynamicModel )
			{
				const idRenderModelStatic* dynStatic = static_cast<const idRenderModelStatic*>( def->cachedDynamicModel );
				if( dynStatic != NULL && dynStatic->jointsInverted != NULL && dynStatic->numInvertedJoints >= numModelJoints )
				{
					skinMatsPtr = dynStatic->jointsInverted;
					return skinMatsPtr;
				}
			}
			R_TraceSkinComputeJoints( localSkinMats, numModelJoints, refEnt->joints, invDefaultPose );
			skinMatsPtr = localSkinMats;
			return skinMatsPtr;
		};

		struct scratchPosGuard_t
		{
			idVec3* ptr;
			int		cap;
			scratchPosGuard_t() : ptr( NULL ), cap( 0 ) {}
			~scratchPosGuard_t()
			{
				if( ptr != NULL )
				{
					Mem_Free16( ptr );
					ptr = NULL;
					cap = 0;
				}
			}
		} heapScratch;
		idVec3 stackPositions[2048];

		const int pass2Count = useSurfCache ? numCached : numTraceSurfaces;
		for( int idx = 0; idx < pass2Count; idx++ )
		{
			traceSurface_t fetchedTs;
			const traceSurface_t* tsPtr = NULL;
			const idMaterial* shader = NULL;
			int surfIndex = idx;
			if( useSurfCache )
			{
				tsPtr = &cachedSurfs[idx].ts;
				shader = cachedSurfs[idx].shader;
				surfIndex = cachedSurfs[idx].surfIndex;
			}
			else
			{
				if( !baseModel->GetTraceSurface( idx, fetchedTs ) )
				{
					continue;
				}
				shader = hasRemap ? R_RemapShaderBySkin( fetchedTs.shader, refEnt->customSkin, refEnt->customShader ) : fetchedTs.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				tsPtr = &fetchedTs;
			}
			const traceSurface_t& ts = *tsPtr;

			if( collisionSurface )
			{
				if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
				{
					continue;
				}
			}
			else
			{
				if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
				{
					continue;
				}
			}

			localTrace_t localTrace;
			localTrace.fraction = 1.0f;

			if( allowCache )
			{
				traceSkinPin_t pin;
				bool havePos = R_TraceSkinCache_TryPinSurface( def, baseModel, curPose, surfIndex, ts.numVerts, pin );
				if( havePos )
				{
					if( r_traceSurfaceCull.GetBool() && pin.hasBounds &&
						!R_RaySegmentIntersectsBounds( localStart, localEnd, pin.bounds, cullMargin, trace.fraction ) )
					{
						continue;
					}
				}
				else
				{
					if( r_traceSurfaceCull.GetBool() )
					{
						idBounds surfBounds;
						if( baseModel->TraceSurfaceBounds( surfIndex, refEnt, surfBounds ) )
						{
							if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
							{
								continue;
							}
						}
					}
					const idJointMat* sm = ensureSkinMats();
					havePos = R_TraceSkinCache_AcquireSurface( def, baseModel, curPose, surfIndex, ts.verts, ts.numVerts, sm, numModelJoints, pin );
					if( havePos && r_traceSurfaceCull.GetBool() && pin.hasBounds &&
						!R_RaySegmentIntersectsBounds( localStart, localEnd, pin.bounds, cullMargin, trace.fraction ) )
					{
						continue;
					}
				}
				if( !havePos || !pin.IsValid() )
				{
					continue;
				}
				localTrace = R_LocalTracePositions( localStart, localEnd, localRadius, pin.positions, pin.numVerts, ts.indexes, ts.numIndexes );
			}
			else
			{
				if( r_traceSurfaceCull.GetBool() )
				{
					idBounds surfBounds;
					if( baseModel->TraceSurfaceBounds( surfIndex, refEnt, surfBounds ) )
					{
						if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
						{
							continue;
						}
					}
				}
				const idJointMat* sm = ensureSkinMats();
				idVec3* scratchPos = stackPositions;
				if( ts.numVerts > 2048 )
				{
					if( ts.numVerts > heapScratch.cap )
					{
						if( heapScratch.ptr != NULL )
						{
							Mem_Free16( heapScratch.ptr );
							heapScratch.ptr = NULL;
							heapScratch.cap = 0;
						}
						heapScratch.ptr = ( idVec3* )Mem_Alloc16( ( size_t )ts.numVerts * sizeof( idVec3 ), TAG_TEMP );
						heapScratch.cap = ( heapScratch.ptr != NULL ) ? ts.numVerts : 0;
					}
					scratchPos = heapScratch.ptr;
				}
				if( scratchPos == NULL )
				{
					continue;
				}
				R_TraceSkinPositions( scratchPos, ts.verts, ts.numVerts, sm, numModelJoints );
				localTrace = R_LocalTracePositions( localStart, localEnd, localRadius, scratchPos, ts.numVerts, ts.indexes, ts.numIndexes );
			}

			if( localTrace.fraction < trace.fraction )
			{
				trace.fraction = localTrace.fraction;
				R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
				trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
				trace.material = shader;
				trace.entity = &def->parms;
				trace.jointNumber = refEnt->hModel->NearestJoint( ts.surfaceId, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
			}
		}

		if( r_traceVerify.GetBool() )
		{
			const bool hadDynamicModel = ( def->dynamicModel != NULL );
			const int savedCbFrame = def->callbackFrameCount;
			const int savedCbView = def->callbackViewCount;
			const uint64 savedCbPose = def->lastCallbackPoseVersion;
			def->callbackFrameCount = 0;
			def->callbackViewCount = 0;
			def->lastCallbackPoseVersion = 0;

			idRenderModel* baselineModel = R_EntityDefDynamicModel( def );
			modelTrace_t baseTrace;
			R_TraceBaselineModel( baseTrace, def, baselineModel, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr, end );
			R_VerifyModelTraceResult( trace, baseTrace, entityHandle, baseModel->Name(), start, end );

			if( !hadDynamicModel )
			{
				R_ClearEntityDefDynamicModel( def );
				def->callbackFrameCount = savedCbFrame;
				def->callbackViewCount = savedCbView;
				def->lastCallbackPoseVersion = savedCbPose;
			}
		}

		return ( trace.fraction < 1.0f );
	}

	// Static / non-skeletal path (resolves dynamic model at most ONCE even when r_traceVerify 1)
	idRenderModel* model = R_EntityDefDynamicModel( def );
	if( model == NULL )
	{
		return false;
	}

	// if we have explicit collision surfaces, only collide against them
	// (FIXME, should probably have a parm to control this)
	bool collisionSurface = false;
	for( int i = 0; i < model->NumBaseSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL )
		{
			continue;
		}

		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );

		if( shader != NULL && ( shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			collisionSurface = true;
			break;
		}
	}

	// only use baseSurfaces, not any overlays
	for( int i = 0; i < model->NumBaseSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL || surf->geometry == NULL )
		{
			continue;
		}

		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );
		if( shader == NULL )
		{
			continue;
		}

		if( collisionSurface )
		{
			// only trace vs collision surfaces
			if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
			{
				continue;
			}
		}
		else
		{
			// skip if not drawn or translucent
			if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
			{
				continue;
			}
		}

		const srfTriangles_t* tri = surf->geometry;
		if( tri->verts == NULL || tri->indexes == NULL || tri->numVerts <= 0 || tri->numIndexes < 3 )
		{
			continue;
		}

		if( r_traceSurfaceCull.GetBool() )
		{
			const idRenderModel* boundsModel = ( refEnt->hModel != NULL ) ? refEnt->hModel : model;
			const int boundsSurfIdx = ( boundsModel == model ) ? i : surf->id;
			idBounds surfBounds;
			if( boundsModel->TraceSurfaceBounds( boundsSurfIdx, refEnt, surfBounds ) )
			{
				if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
				{
					continue;
				}
			}
		}

		localTrace_t localTrace = R_LocalTrace( localStart, localEnd, localRadius, tri );

		if( localTrace.fraction < trace.fraction )
		{
			trace.fraction = localTrace.fraction;
			R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
			trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
			trace.material = shader;
			trace.entity = &def->parms;
			trace.jointNumber = refEnt->hModel->NearestJoint( surf->id, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
		}
	}

	if( r_traceVerify.GetBool() )
	{
		modelTrace_t baseTrace;
		R_TraceBaselineModel( baseTrace, def, model, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr, end );
		R_VerifyModelTraceResult( trace, baseTrace, entityHandle, model->Name(), start, end );
	}

	return ( trace.fraction < 1.0f );
}

/*
===================
idRenderWorldLocal::Trace
===================
*/
// FIXME: _D3XP added those.
const char* playerModelExcludeList[] =
{
	"models/md5/characters/player/d3xp_spplayer",
	"models/md5/characters/player/head/d3xp_head",
	"models/md5/weapons/pistol_world/worldpistol",
	NULL
};

const char* playerMaterialExcludeList[] =
{
	"muzzlesmokepuff",
	NULL
};

bool idRenderWorldLocal::Trace( modelTrace_t& trace, const idVec3& start, const idVec3& end, const float radius, bool skipDynamic, bool skipPlayer /*_D3XP*/ ) const
{
	trace.fraction = 1.0f;
	trace.point = end;

	// bounds for the whole trace
	idBounds traceBounds;
	traceBounds.Clear();
	traceBounds.AddPoint( start );
	traceBounds.AddPoint( end );

	// get the world areas the trace is in
	int areas[128];
	int numAreas = BoundsInAreas( traceBounds, areas, 128 );

	int numSurfaces = 0;

	// check all areas for models
	for( int i = 0; i < numAreas; i++ )
	{

		portalArea_t* area = &portalAreas[ areas[i] ];

		// check all models in this area
		for( areaReference_t* ref = area->entityRefs.areaNext; ref != &area->entityRefs; ref = ref->areaNext )
		{
			idRenderEntityLocal* def = ref->entity;

			idRenderModel* model = def->parms.hModel;
			if( model == NULL )
			{
				continue;
			}

			if( model->IsDynamicModel() != DM_STATIC )
			{
				if( skipDynamic )
				{
					continue;
				}

#if 1	/* _D3XP addition. could use a cleaner approach */
				if( skipPlayer )
				{
					const char* mName = model->Name();
					bool exclude = false;
					for( int k = 0; playerModelExcludeList[k] != NULL; k++ )
					{
						const char* excl = playerModelExcludeList[k];
						const int exclLen = idStr::Length( excl );
						if( idStr::Icmpn( mName, excl, exclLen ) == 0 )
						{
							const char next = mName[exclLen];
							if( next == '\0' || next == '.' || next == '#' || next == '@' )
							{
								exclude = true;
								break;
							}
						}
					}
					if( exclude )
					{
						continue;
					}
				}
#endif

				R_EnsureEntityDefCallback( def, NULL );
				model = R_EntityDefDynamicModel( def );
				if( !model )
				{
					continue;	// can happen with particle systems, which don't instantiate without a valid view
				}
			}

			idBounds bounds;
			bounds.FromTransformedBounds( model->Bounds( &def->parms ), def->parms.origin, def->parms.axis );

			// if the model bounds do not overlap with the trace bounds
			if( !traceBounds.IntersectsBounds( bounds ) || !bounds.LineIntersection( start, trace.point ) )
			{
				continue;
			}

			// check all model surfaces
			for( int j = 0; j < model->NumSurfaces(); j++ )
			{
				const modelSurface_t* surf = model->Surface( j );

				const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );

				// if no geometry or no shader
				if( surf->geometry == NULL || shader == NULL )
				{
					continue;
				}

#if 1 /* _D3XP addition. could use a cleaner approach */
				if( skipPlayer )
				{
					bool exclude = false;
					for( int k = 0; playerMaterialExcludeList[k] != NULL; k++ )
					{
						if( idStr::Cmp( shader->GetName(), playerMaterialExcludeList[k] ) == 0 )
						{
							exclude = true;
							break;
						}
					}
					if( exclude )
					{
						continue;
					}
				}
#endif

				const srfTriangles_t* tri = surf->geometry;

				bounds.FromTransformedBounds( tri->bounds, def->parms.origin, def->parms.axis );

				// if triangle bounds do not overlap with the trace bounds
				if( !traceBounds.IntersectsBounds( bounds ) || !bounds.LineIntersection( start, trace.point ) )
				{
					continue;
				}

				numSurfaces++;

				// transform the points into local space
				float modelMatrix[16];
				idVec3 localStart, localEnd;
				float localRadius = radius;
				bool axisScaled = false;
				idVec3 invRowLenSqr;
				R_PrepareScaledTrace( def->parms.axis, def->parms.origin, start, end, radius, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr );

				localTrace_t localTrace = R_LocalTrace( localStart, localEnd, localRadius, surf->geometry );

				if( localTrace.fraction < trace.fraction )
				{
					trace.fraction = localTrace.fraction;
					R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
					trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, def->parms.axis, axisScaled, invRowLenSqr );
					trace.material = shader;
					trace.entity = &def->parms;
					trace.jointNumber = def->parms.hModel->NearestJoint( surf->id, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );

					traceBounds.Clear();
					traceBounds.AddPoint( start );
					traceBounds.AddPoint( start + trace.fraction * ( end - start ) );
				}
			}
		}
	}
	return ( trace.fraction < 1.0f );
}

/*
==================
idRenderWorldLocal::RecurseProcBSP
==================
*/
void idRenderWorldLocal::RecurseProcBSP_r( modelTrace_t* results, int parentNodeNum, int nodeNum, float p1f, float p2f, const idVec3& p1, const idVec3& p2 ) const
{
	float		t1, t2;
	float		frac;
	idVec3		mid;
	int			side;
	float		midf;
	areaNode_t* node;

	if( results->fraction <= p1f )
	{
		return;		// already hit something nearer
	}
	// empty leaf
	if( nodeNum < 0 )
	{
		return;
	}
	// if solid leaf node
	if( nodeNum == 0 )
	{
		if( parentNodeNum != -1 )
		{

			results->fraction = p1f;
			results->point = p1;
			node = &areaNodes[parentNodeNum];
			results->normal = node->plane.Normal();
			return;
		}
	}
	node = &areaNodes[nodeNum];

	// distance from plane for trace start and end
	t1 = node->plane.Normal() * p1 + node->plane[3];
	t2 = node->plane.Normal() * p2 + node->plane[3];

	if( t1 >= 0.0f && t2 >= 0.0f )
	{
		RecurseProcBSP_r( results, nodeNum, node->children[0], p1f, p2f, p1, p2 );
		return;
	}
	if( t1 < 0.0f && t2 < 0.0f )
	{
		RecurseProcBSP_r( results, nodeNum, node->children[1], p1f, p2f, p1, p2 );
		return;
	}
	side = t1 < t2;
	frac = t1 / ( t1 - t2 );
	midf = p1f + frac * ( p2f - p1f );
	mid[0] = p1[0] + frac * ( p2[0] - p1[0] );
	mid[1] = p1[1] + frac * ( p2[1] - p1[1] );
	mid[2] = p1[2] + frac * ( p2[2] - p1[2] );
	RecurseProcBSP_r( results, nodeNum, node->children[side], p1f, midf, p1, mid );
	RecurseProcBSP_r( results, nodeNum, node->children[side ^ 1], midf, p2f, mid, p2 );
}

/*
==================
idRenderWorldLocal::FastWorldTrace
==================
*/
bool idRenderWorldLocal::FastWorldTrace( modelTrace_t& results, const idVec3& start, const idVec3& end ) const
{
	memset( &results, 0, sizeof( modelTrace_t ) );
	results.fraction = 1.0f;
	if( areaNodes != NULL )
	{
		RecurseProcBSP_r( &results, -1, 0, 0.0f, 1.0f, start, end );
		return ( results.fraction < 1.0f );
	}
	return false;
}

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
===================
idRenderWorldLocal::GenerateAllInteractions

Force the generation of all light / surface interactions at the start of a level
If this isn't called, they will all be dynamically generated
===================
*/
static idCVar r_lazyInteractionsMs( "r_lazyInteractionsMs", "0.5", CVAR_NOCHEAT | CVAR_RENDERER | CVAR_FLOAT, "post-transition interaction slice budget", 0.0f, 100.0f );

void idRenderWorldLocal::BeginInteractionTable()
{
	generateAllInteractionsCalled = false;

	// let the interaction creation code know that it shouldn't
	// try and do any view specific optimizations
	tr.viewDef = NULL;

	FreeInteractionIndex();
	interactionTableWidth = entityDefs.Num() + 100;
	interactionTableHeight = lightDefs.Num() + 100;
	const size_t denseBytes = ( size_t )interactionTableWidth * interactionTableHeight * sizeof( *interactionTable );
	const int maxMB = r_interactionTableMaxMB.GetInteger();
	interactionIndexSparse = maxMB < 0 || ( maxMB > 0 && denseBytes > ( size_t )maxMB * 1024 * 1024 );
	interactionIndexVerify = r_interactionIndexVerify.GetBool() && denseBytes <= INT_MAX;
	interactionMaxProbe = interactionLateInserts = interactionGenerateMS = 0;
	interactionMismatches.SetValue( 0 );
	if( !interactionIndexSparse || interactionIndexVerify )
	{
		if( denseBytes > INT_MAX )
		{
			common->Error( "interaction table E=%i L=%i exceeds allocator limit (%" PRIuSIZE " bytes)", interactionTableWidth, interactionTableHeight, denseBytes );
		}
		interactionTable = ( idInteraction** )R_ClearedStaticAlloc( ( int )denseBytes );
	}
	if( interactionIndexSparse || interactionIndexVerify )
	{
		//puncho - interaction index (P2b.1.7): a light's segment is the smallest power of two >= 2 x its pairs, the
		// entity refs of its areas ( an entity in two of them counts twice, so this bounds the pairs a walk inserts );
		// segments lie in light order in one allocation, and a light without pairs has none
		interactionIndexLights = ( interactionIndexLight_t* )R_StaticAlloc( interactionTableHeight * ( int )sizeof( interactionIndexLight_t ) );
		size_t pairs = 0;
		size_t capacity = 0;
		for( int i = 0; i < interactionTableHeight; i++ )
		{
			interactionIndexLight_t& segment = interactionIndexLights[i];
			segment.base = -1;
			segment.shift = 32;
			segment.entries = 0;
			const idRenderLightLocal* light = i < lightDefs.Num() ? lightDefs[i] : NULL;
			if( light == NULL )
			{
				continue;
			}
			size_t lightPairs = 0;
			for( areaReference_t* lref = light->references; lref != NULL; lref = lref->ownerNext )
			{
				portalArea_t* area = lref->area;
				for( areaReference_t* eref = area->entityRefs.areaNext; eref != &area->entityRefs; eref = eref->areaNext )
				{
					lightPairs++;
				}
			}
			if( lightPairs == 0 )
			{
				continue;
			}
			pairs += lightPairs;
			size_t slots = 2;
			int shift = 31;
			while( slots < lightPairs * 2 )
			{
				slots *= 2;
				shift--;
			}
			if( capacity + slots > INT_MAX / sizeof( interactionIndexSlot_t ) )
			{
				common->Error( "sparse interaction index exceeds allocator limit: %" PRIuSIZE " pairs", pairs );
			}
			segment.base = ( int )capacity;
			segment.shift = shift;
			capacity += slots;
		}
		// one slot at least: GetInteraction takes the indexed path on a non-NULL index, and no segment points at it
		interactionIndexCapacity = capacity > 0 ? ( int )capacity : 1;
		interactionIndex = ( interactionIndexSlot_t* )R_ClearedStaticAlloc( interactionIndexCapacity * ( int )sizeof( interactionIndexSlot_t ) );
	}

}

int idRenderWorldLocal::GenerateInteractionsForLight( int index, nvrhi::ICommandList* commands, bool initialOnly )
{
	int count = 0;
	idRenderLightLocal*	ldef = this->lightDefs[index];
	if( ldef == NULL )
	{
		return 0;
	}

	// check all areas the light touches
	for( areaReference_t* lref = ldef->references; lref; lref = lref->ownerNext )
	{
		portalArea_t* area = lref->area;

		// check all the models in this area
		for( areaReference_t* eref = area->entityRefs.areaNext; eref != &area->entityRefs; eref = eref->areaNext )
		{
			idRenderEntityLocal* 	edef = eref->entity;
			if( initialOnly && !edef->transitionInteractionMember )
			{
				continue;
			}

			// scan the doubly linked lists, which may have several dozen entries
			idInteraction*	inter;

			// we could check either model refs or light refs for matches, but it is
			// assumed that there will be less lights in an area than models
			// so the entity chains should be somewhat shorter (they tend to be fairly close).
			for( inter = edef->firstInteraction; inter != NULL; inter = inter->entityNext )
			{
				if( inter->lightDef == ldef )
				{
					break;
				}
			}

			// if we already have an interaction, we don't need to do anything
			if( inter != NULL )
			{
				SetInteraction( ldef->index, edef->index, inter->IsEmpty() ? INTERACTION_EMPTY : inter );
				continue;
			}

			// make an interaction for this light / entity pair
			// and add a pointer to it in the table
			inter = idInteraction::AllocAndLink( edef, ldef );
			count++;

			// the interaction may create geometry
			inter->CreateStaticInteraction( commands );
		}
	}
	return count;
}

void idRenderWorldLocal::GenerateAllInteractions()
{
	if( !tr.IsInitialized() )
	{
		return;
	}
	const int start = Sys_Milliseconds();
	const bool proxiesActive = AreEmissiveProxiesActive();
	BeginInteractionTable();
	tr.commandList->open();
	int count = 0;
	for( int i = 0; i < lightDefs.Num(); i++ )
	{
		if( !proxiesActive && IsLightHandleEmissiveProxy( i ) )
		{
			continue;
		}
		count += GenerateInteractionsForLight( i, tr.commandList, false );
		session->Pump();
	}
	tr.commandList->close();
	deviceManager->GetDevice()->executeCommandList( tr.commandList );
	interactionGenerateMS = Sys_Milliseconds() - start;
	common->Printf( "idRenderWorld::GenerateAllInteractions, msec = %i\n", interactionGenerateMS );
	ListInteractionIndex();
	common->Printf( "%i interactions take %i bytes\n", count, count * sizeof( idInteraction ) );
	generateAllInteractionsCalled = true;
	emissiveProxyInteractionsBuilt = proxiesActive || ( emissiveProxyLights.Num() == 0 );
}

void idRenderWorldLocal::GenerateTransitionInteractions( const idVec3* origins, int count )
{
	if( count <= 0 )
	{
		GenerateAllInteractions(); return;
	}
	if( !tr.IsInitialized() )
	{
		return;
	}
	const bool proxiesActive = AreEmissiveProxiesActive();
	const uint64 start = Sys_Microseconds();
	BeginInteractionTable();
	lazyInteractionLights.Resize( lightDefs.Num() );
	for( int i = 0; i < entityDefs.Num(); i++ )
	{
		if( entityDefs[i] != NULL )
		{
			entityDefs[i]->transitionInteractionMember = true;
		}
	}
	int noDynamic = 0;
	for( int i = 0; i < entityDefs.Num(); i++ )
	{
		idRenderEntityLocal* entity = entityDefs[i];
		if( entity == NULL || !entity->parms.noDynamicInteractions )
		{
			continue;
		}
		bool landing = false;
		for( areaReference_t* ref = entity->entityRefs; ref != NULL && !landing; ref = ref->ownerNext )
		{
			for( int player = 0; player < count; player++ )
			{
				const int area = PointInArea( origins[player] );
				if( area >= 0 && AreasAreConnected( ref->area->areaNum, area, PS_BLOCK_VIEW ) )
				{
					landing = true; break;
				}
			}
		}
		noDynamic += landing ? 1 : 0;
	}
	nvrhi::CommandListParameters parameters;
	parameters.enableImmediateExecution = false;
	lazyInteractionCommands = deviceManager->GetDevice()->createCommandList( parameters );
	lazyInteractionCommands->open();
	for( int i = 0; i < lightDefs.Num(); i++ )
	{
		idRenderLightLocal* light = lightDefs[i];
		if( light == NULL )
		{
			continue;
		}
		if( !proxiesActive && IsLightHandleEmissiveProxy( i ) )
		{
			light->transitionInteractionPending = false;
			continue;
		}
		bool landing = false;
		for( areaReference_t* ref = light->references; ref != NULL && !landing; ref = ref->ownerNext )
		{
			for( int player = 0; player < count; player++ )
			{
				const int area = PointInArea( origins[player] );
				if( area >= 0 && AreasAreConnected( ref->area->areaNum, area, PS_BLOCK_VIEW ) )
				{
					landing = true; break;
				}
			}
		}
		light->transitionInteractionPending = !landing;
		if( landing )
		{
			lazyInteractionCount += GenerateInteractionsForLight( i, lazyInteractionCommands, true );
		}
		else
		{
			lazyInteractionLights.Append( i );
		}
	}
	lazyInteractionCommands->close();
	deviceManager->GetDevice()->executeCommandList( lazyInteractionCommands );
	lazyInteractionTotalUs = Sys_Microseconds() - start;
	common->ReportTransitionMetric( TRANSITION_INTER_LANDING_US, lazyInteractionTotalUs );
	common->ReportTransitionMetric( TRANSITION_INTER_TOTAL_US, lazyInteractionTotalUs );
	common->Printf( "TRANSITION inter_landing_us=%llu deferredLights=%d landingNoDynamic=%d\n", ( unsigned long long )lazyInteractionTotalUs, lazyInteractionLights.Num(), noDynamic );
	if( lazyInteractionLights.Num() == 0 )
	{
		generateAllInteractionsCalled = true;
	}
	emissiveProxyInteractionsBuilt = proxiesActive || ( emissiveProxyLights.Num() == 0 );
}

void idRenderWorldLocal::FinishInteractionSlice()
{
	FlushPendingEmissiveProxyWork( false );
	if( lazyInteractionCursor >= lazyInteractionLights.Num() || r_lazyInteractionsMs.GetFloat() <= 0.0f )
	{
		return;
	}
	const uint64 start = Sys_Microseconds();
	const uint64 budget = ( uint64 )( r_lazyInteractionsMs.GetFloat() * 1000.0f );
	viewDef_t* previousView = tr.viewDef;
	tr.viewDef = NULL;
	vertexCache.BeginStaticSlice();	//puncho - static index (2R R3.3): light tris made here may grow a static set, through this list
	lazyInteractionCommands->open();
	while( lazyInteractionCursor < lazyInteractionLights.Num() && Sys_Microseconds() - start < budget )
	{
		const int index = lazyInteractionLights[lazyInteractionCursor++];
		idRenderLightLocal* light = index < lightDefs.Num() ? lightDefs[index] : NULL;
		if( light != NULL && light->transitionInteractionPending )
		{
			light->transitionInteractionPending = false;
			lazyInteractionCount += GenerateInteractionsForLight( index, lazyInteractionCommands, true );
		}
	}
	lazyInteractionCommands->close();
	deviceManager->GetDevice()->executeCommandList( lazyInteractionCommands );
	vertexCache.EndStaticSlice();	//puncho - static index (2R R3.3): after the list was executed
	tr.viewDef = previousView;
	const uint64 elapsed = Sys_Microseconds() - start;
	lazyInteractionTotalUs += elapsed;
	common->ReportTransitionMetric( TRANSITION_INTER_TOTAL_US, lazyInteractionTotalUs );
	//puncho - transitions (stage 3 review): no console line per slice (one every frame while slicing); the completion
	// line below reports the total
	if( lazyInteractionCursor == lazyInteractionLights.Num() )
	{
		generateAllInteractionsCalled = true;
		interactionGenerateMS = ( int )( lazyInteractionTotalUs / 1000 );
		ListInteractionIndex();
		common->Printf( "TRANSITION interactions=%d bytes=%d total_us=%llu\n", lazyInteractionCount, lazyInteractionCount * ( int )sizeof( idInteraction ), ( unsigned long long )lazyInteractionTotalUs );
	}
}

/*
===================
idRenderWorldLocal::FreeInteractions
===================
*/
void idRenderWorldLocal::FreeInteractions()
{
	int			i;
	idRenderEntityLocal*	def;

	for( i = 0; i < entityDefs.Num(); i++ )
	{
		def = entityDefs[i];
		if( !def )
		{
			continue;
		}
		// free all the interactions
		while( def->firstInteraction != NULL )
		{
			def->firstInteraction->UnlinkAndFree();
		}
	}
}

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

//===================================================================

/*
====================
idRenderWorldLocal::DebugClearLines
====================
*/
void idRenderWorldLocal::DebugClearLines( int time )
{
	RB_ClearDebugLines( time );
	RB_ClearDebugText( time );
}

/*
====================
idRenderWorldLocal::DebugLine
====================
*/
void idRenderWorldLocal::DebugLine( const idVec4& color, const idVec3& start, const idVec3& end, const int lifetime, const bool depthTest )
{
	RB_AddDebugLine( color, start, end, lifetime, depthTest );
}

/*
================
idRenderWorldLocal::DebugArrow
================
*/
void idRenderWorldLocal::DebugArrow( const idVec4& color, const idVec3& start, const idVec3& end, int size, const int lifetime )
{
	idVec3 forward, right, up, v1, v2;
	float a, s;
	int i;
	static float arrowCos[40];
	static float arrowSin[40];
	static int arrowStep;

	DebugLine( color, start, end, lifetime );

	if( r_debugArrowStep.GetInteger() <= 10 )
	{
		return;
	}
	// calculate sine and cosine when step size changes
	if( arrowStep != r_debugArrowStep.GetInteger() )
	{
		arrowStep = r_debugArrowStep.GetInteger();
		for( i = 0, a = 0; a < 360.0f; a += arrowStep, i++ )
		{
			arrowCos[i] = idMath::Cos16( DEG2RAD( a ) );
			arrowSin[i] = idMath::Sin16( DEG2RAD( a ) );
		}
		arrowCos[i] = arrowCos[0];
		arrowSin[i] = arrowSin[0];
	}
	// draw a nice arrow
	forward = end - start;
	forward.Normalize();
	forward.NormalVectors( right, up );
	for( i = 0, a = 0; a < 360.0f; a += arrowStep, i++ )
	{
		s = 0.5f * size * arrowCos[i];
		v1 = end - size * forward;
		v1 = v1 + s * right;
		s = 0.5f * size * arrowSin[i];
		v1 = v1 + s * up;

		s = 0.5f * size * arrowCos[i + 1];
		v2 = end - size * forward;
		v2 = v2 + s * right;
		s = 0.5f * size * arrowSin[i + 1];
		v2 = v2 + s * up;

		DebugLine( color, v1, end, lifetime );
		DebugLine( color, v1, v2, lifetime );
	}
}

/*
====================
idRenderWorldLocal::DebugWinding
====================
*/
void idRenderWorldLocal::DebugWinding( const idVec4& color, const idWinding& w, const idVec3& origin, const idMat3& axis, const int lifetime, const bool depthTest )
{
	int i;
	idVec3 point, lastPoint;

	if( w.GetNumPoints() < 2 )
	{
		return;
	}

	lastPoint = origin + w[w.GetNumPoints() - 1].ToVec3() * axis;
	for( i = 0; i < w.GetNumPoints(); i++ )
	{
		point = origin + w[i].ToVec3() * axis;
		DebugLine( color, lastPoint, point, lifetime, depthTest );
		lastPoint = point;
	}
}

/*
====================
idRenderWorldLocal::DebugCircle
====================
*/
void idRenderWorldLocal::DebugCircle( const idVec4& color, const idVec3& origin, const idVec3& dir, const float radius, const int numSteps, const int lifetime, const bool depthTest )
{
	int i;
	float a;
	idVec3 left, up, point, lastPoint;

	dir.OrthogonalBasis( left, up );
	left *= radius;
	up *= radius;
	lastPoint = origin + up;
	for( i = 1; i <= numSteps; i++ )
	{
		a = idMath::TWO_PI * i / numSteps;
		point = origin + idMath::Sin16( a ) * left + idMath::Cos16( a ) * up;
		DebugLine( color, lastPoint, point, lifetime, depthTest );
		lastPoint = point;
	}
}

/*
============
idRenderWorldLocal::DebugSphere
============
*/
void idRenderWorldLocal::DebugSphere( const idVec4& color, const idSphere& sphere, const int lifetime, const bool depthTest /*_D3XP*/ )
{
	int i, j, n, num;
	float s, c;
	idVec3 p, lastp, *lastArray;

	num = 360 / 15;
	lastArray = ( idVec3* ) _alloca16( num * sizeof( idVec3 ) );
	lastArray[0] = sphere.GetOrigin() + idVec3( 0, 0, sphere.GetRadius() );
	for( n = 1; n < num; n++ )
	{
		lastArray[n] = lastArray[0];
	}

	for( i = 15; i <= 360; i += 15 )
	{
		s = idMath::Sin16( DEG2RAD( i ) );
		c = idMath::Cos16( DEG2RAD( i ) );
		lastp[0] = sphere.GetOrigin()[0];
		lastp[1] = sphere.GetOrigin()[1] + sphere.GetRadius() * s;
		lastp[2] = sphere.GetOrigin()[2] + sphere.GetRadius() * c;
		for( n = 0, j = 15; j <= 360; j += 15, n++ )
		{
			p[0] = sphere.GetOrigin()[0] + idMath::Sin16( DEG2RAD( j ) ) * sphere.GetRadius() * s;
			p[1] = sphere.GetOrigin()[1] + idMath::Cos16( DEG2RAD( j ) ) * sphere.GetRadius() * s;
			p[2] = lastp[2];

			DebugLine( color, lastp, p, lifetime, depthTest );
			DebugLine( color, lastp, lastArray[n], lifetime, depthTest );

			lastArray[n] = lastp;
			lastp = p;
		}
	}
}

/*
====================
idRenderWorldLocal::DebugBounds
====================
*/
void idRenderWorldLocal::DebugBounds( const idVec4& color, const idBounds& bounds, const idVec3& org, const int lifetime )
{
	int i;
	idVec3 v[8];

	if( bounds.IsCleared() )
	{
		return;
	}

	for( i = 0; i < 8; i++ )
	{
		v[i][0] = org[0] + bounds[( i ^ ( i >> 1 ) ) & 1][0];
		v[i][1] = org[1] + bounds[( i >> 1 ) & 1][1];
		v[i][2] = org[2] + bounds[( i >> 2 ) & 1][2];
	}
	for( i = 0; i < 4; i++ )
	{
		DebugLine( color, v[i], v[( i + 1 ) & 3], lifetime );
		DebugLine( color, v[4 + i], v[4 + ( ( i + 1 ) & 3 )], lifetime );
		DebugLine( color, v[i], v[4 + i], lifetime );
	}
}

/*
====================
idRenderWorldLocal::DebugBox
====================
*/
void idRenderWorldLocal::DebugBox( const idVec4& color, const idBox& box, const int lifetime )
{
	int i;
	idVec3 v[8];

	box.ToPoints( v );
	for( i = 0; i < 4; i++ )
	{
		DebugLine( color, v[i], v[( i + 1 ) & 3], lifetime );
		DebugLine( color, v[4 + i], v[4 + ( ( i + 1 ) & 3 )], lifetime );
		DebugLine( color, v[i], v[4 + i], lifetime );
	}
}

/*
============
idRenderWorldLocal::DebugCone

  dir is the cone axis
  radius1 is the radius at the apex
  radius2 is the radius at apex+dir
============
*/
void idRenderWorldLocal::DebugCone( const idVec4& color, const idVec3& apex, const idVec3& dir, float radius1, float radius2, const int lifetime )
{
	int i;
	idMat3 axis;
	idVec3 top, p1, p2, lastp1, lastp2, d;

	axis[2] = dir;
	axis[2].Normalize();
	axis[2].NormalVectors( axis[0], axis[1] );
	axis[1] = -axis[1];

	top = apex + dir;
	lastp2 = top + radius2 * axis[1];

	if( radius1 == 0.0f )
	{
		for( i = 20; i <= 360; i += 20 )
		{
			d = idMath::Sin16( DEG2RAD( i ) ) * axis[0] + idMath::Cos16( DEG2RAD( i ) ) * axis[1];
			p2 = top + d * radius2;
			DebugLine( color, lastp2, p2, lifetime );
			DebugLine( color, p2, apex, lifetime );
			lastp2 = p2;
		}
	}
	else
	{
		lastp1 = apex + radius1 * axis[1];
		for( i = 20; i <= 360; i += 20 )
		{
			d = idMath::Sin16( DEG2RAD( i ) ) * axis[0] + idMath::Cos16( DEG2RAD( i ) ) * axis[1];
			p1 = apex + d * radius1;
			p2 = top + d * radius2;
			DebugLine( color, lastp1, p1, lifetime );
			DebugLine( color, lastp2, p2, lifetime );
			DebugLine( color, p1, p2, lifetime );
			lastp1 = p1;
			lastp2 = p2;
		}
	}
}

/*
================
idRenderWorldLocal::DebugAxis
================
*/
void idRenderWorldLocal::DebugAxis( const idVec3& origin, const idMat3& axis )
{
	idVec3 start = origin;
	idVec3 end = start + axis[0] * 20.0f;
	DebugArrow( colorWhite, start, end, 2 );
	end = start + axis[0] * -20.0f;
	DebugArrow( colorWhite, start, end, 2 );
	end = start + axis[1] * +20.0f;
	DebugArrow( colorGreen, start, end, 2 );
	end = start + axis[1] * -20.0f;
	DebugArrow( colorGreen, start, end, 2 );
	end = start + axis[2] * +20.0f;
	DebugArrow( colorBlue, start, end, 2 );
	end = start + axis[2] * -20.0f;
	DebugArrow( colorBlue, start, end, 2 );
}

/*
====================
idRenderWorldLocal::DebugClearPolygons
====================
*/
void idRenderWorldLocal::DebugClearPolygons( int time )
{
	RB_ClearDebugPolygons( time );
}

/*
====================
idRenderWorldLocal::DebugPolygon
====================
*/
void idRenderWorldLocal::DebugPolygon( const idVec4& color, const idWinding& winding, const int lifeTime, const bool depthTest )
{
	RB_AddDebugPolygon( color, winding, lifeTime, depthTest );
}

/*
================
idRenderWorldLocal::DebugScreenRect
================
*/
void idRenderWorldLocal::DebugScreenRect( const idVec4& color, const idScreenRect& rect, const viewDef_t* viewDef, const int lifetime )
{
	int i;
	float centerx, centery, dScale, hScale, vScale;
	idBounds bounds;
	idVec3 p[4];

	centerx = ( viewDef->viewport.x2 - viewDef->viewport.x1 ) * 0.5f;
	centery = ( viewDef->viewport.y2 - viewDef->viewport.y1 ) * 0.5f;

	dScale = r_znear.GetFloat() + 1.0f;
	hScale = dScale * idMath::Tan16( DEG2RAD( viewDef->renderView.fov_x * 0.5f ) );
	vScale = dScale * idMath::Tan16( DEG2RAD( viewDef->renderView.fov_y * 0.5f ) );

	bounds[0][0] = bounds[1][0] = dScale;
	bounds[0][1] = -( rect.x1 - centerx ) / centerx * hScale;
	bounds[1][1] = -( rect.x2 - centerx ) / centerx * hScale;
	bounds[0][2] = ( rect.y1 - centery ) / centery * vScale;
	bounds[1][2] = ( rect.y2 - centery ) / centery * vScale;

	for( i = 0; i < 4; i++ )
	{
		p[i].x = bounds[0][0];
		p[i].y = bounds[( i ^ ( i >> 1 ) ) & 1].y;
		p[i].z = bounds[( i >> 1 ) & 1].z;
		p[i] = viewDef->renderView.vieworg + p[i] * viewDef->renderView.viewaxis;
	}
	for( i = 0; i < 4; i++ )
	{
		DebugLine( color, p[i], p[( i + 1 ) & 3], false );
	}
}

/*
================
idRenderWorldLocal::DrawTextLength

  returns the length of the given text
================
*/
float idRenderWorldLocal::DrawTextLength( const char* text, float scale, int len )
{
	return RB_DrawTextLength( text, scale, len );
}

/*
================
idRenderWorldLocal::DrawText

  oriented on the viewaxis
  align can be 0-left, 1-center (default), 2-right
================
*/
void idRenderWorldLocal::DrawText( const char* text, const idVec3& origin, float scale, const idVec4& color, const idMat3& viewAxis, const int align, const int lifetime, const bool depthTest )
{
	RB_AddDebugText( text, origin, scale, color, viewAxis, align, lifetime, depthTest );
}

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

/*
===============
R_RemapShaderBySkin
===============
*/
const idMaterial* R_RemapShaderBySkin( const idMaterial* shader, const idDeclSkin* skin, const idMaterial* customShader )
{
	if( !shader )
	{
		return NULL;
	}

	// never remap surfaces that were originally nodraw, like collision hulls
	if( !shader->IsDrawn() )
	{
		return shader;
	}

	if( customShader )
	{
		// this is sort of a hack, but cause deformed surfaces to map to empty surfaces,
		// so the item highlight overlay doesn't highlight the autosprite surface
		if( shader->Deform() )
		{
			return NULL;
		}
		return const_cast<idMaterial*>( customShader );
	}

	if( !skin )
	{
		return const_cast<idMaterial*>( shader );
	}

	return skin->RemapShaderBySkin( shader );
}

// ================================================================================================
// WP-EMISSIVE-LIGHTS ( SFX-D13 ): Tier-1 Zero-Entity-Slot Shadow-Casting Emissive Proxy Lights
// ================================================================================================

namespace
{

ID_INLINE float R_EmissiveProxySrgbToLinear( float c )
{
	c = idMath::ClampFloat( 0.0f, 1.0f, c );
	return ( c <= 0.04045f ) ? ( c / 12.92f ) : idMath::Pow( ( c + 0.055f ) / 1.055f, 2.4f );
}

struct emissiveDecodedMip_t
{
	const idImage*			img;
	bool					convertSrgb;
	bool					valid;
	int						width;
	int						height;
	textureRepeat_t			repeat;
	idList<float, TAG_TEMP>	rgb;	// width * height * 3
};

static bool R_DecodeBinaryMipRGB( const byte* data, int dataSize, int w, int h,
								  textureFormat_t format, textureColor_t colorFormat,
								  bool convertSrgb, idList<float, TAG_TEMP>& outRgb )
{
	if( data == NULL || w <= 0 || h <= 0 )
	{
		return false;
	}
	const int numTexels = w * h;
	outRgb.SetNum( numTexels * 3 );

	if( colorFormat == CFM_GREEN_ALPHA )
	{
		for( int i = 0; i < numTexels * 3; i++ )
		{
			outRgb[i] = 1.0f;
		}
		return true;
	}

	switch( format )
	{
		case FMT_RGBA8:
		{
			if( dataSize < numTexels * 4 )
			{
				return false;
			}
			for( int i = 0; i < numTexels; i++ )
			{
				outRgb[i * 3 + 0] = data[i * 4 + 0] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 1] = data[i * 4 + 1] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 2] = data[i * 4 + 2] * ( 1.0f / 255.0f );
			}
			break;
		}
		case FMT_RGB565:
		{
			if( dataSize < numTexels * 2 )
			{
				return false;
			}
			for( int i = 0; i < numTexels; i++ )
			{
				const int v = ( data[i * 2 + 0] << 8 ) | data[i * 2 + 1];
				outRgb[i * 3 + 0] = ( ( v >> 11 ) & 31 ) * ( 1.0f / 31.0f );
				outRgb[i * 3 + 1] = ( ( v >> 5 ) & 63 ) * ( 1.0f / 63.0f );
				outRgb[i * 3 + 2] = ( v & 31 ) * ( 1.0f / 31.0f );
			}
			break;
		}
		case FMT_INT8:
		case FMT_LUM8:
		{
			if( dataSize < numTexels )
			{
				return false;
			}
			for( int i = 0; i < numTexels; i++ )
			{
				const float v = data[i] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 0] = v;
				outRgb[i * 3 + 1] = v;
				outRgb[i * 3 + 2] = v;
			}
			break;
		}
		case FMT_L8A8:
		{
			if( dataSize < numTexels * 2 )
			{
				return false;
			}
			for( int i = 0; i < numTexels; i++ )
			{
				const float v = data[i * 2] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 0] = v;
				outRgb[i * 3 + 1] = v;
				outRgb[i * 3 + 2] = v;
			}
			break;
		}
		case FMT_ALPHA:
		{
			for( int i = 0; i < numTexels * 3; i++ )
			{
				outRgb[i] = 1.0f;
			}
			return true;
		}
		case FMT_DXT1:
		case FMT_DXT5:
		{
			if( colorFormat != CFM_DEFAULT && colorFormat != CFM_YCOCG_DXT5 )
			{
				return false;
			}
			const int pitch = ( w + 3 ) & ~3;
			const int rows = ( h + 3 ) & ~3;
			const int blockBytes = ( format == FMT_DXT1 ) ? 8 : 16;
			const int needBytes = ( pitch / 4 ) * ( rows / 4 ) * blockBytes;
			if( dataSize < needBytes )
			{
				return false;
			}
			idTempArray<byte> rgba( ( size_t )pitch * ( size_t )rows * 4 );
			idDxtDecoder dxt;
			if( format == FMT_DXT1 )
			{
				dxt.DecompressImageDXT1( data, rgba.Ptr(), pitch, rows );
			}
			else
			{
				dxt.DecompressImageDXT5( data, rgba.Ptr(), pitch, rows );
			}
			for( int y = 0; y < h; y++ )
			{
				for( int x = 0; x < w; x++ )
				{
					const byte* t = &rgba[( y * pitch + x ) * 4];
					float* o = &outRgb[( y * w + x ) * 3];
					if( colorFormat == CFM_YCOCG_DXT5 )
					{
						const float z = 1.0f / ( t[2] * ( 31.875f / 255.0f ) + 1.0f );
						const float co = t[0] * ( 1.0f / 255.0f ) * z;
						const float cg = t[1] * ( 1.0f / 255.0f ) * z;
						const float yv = t[3] * ( 1.0f / 255.0f );
						o[0] = idMath::ClampFloat( 0.0f, 1.0f, co - cg + yv );
						o[1] = idMath::ClampFloat( 0.0f, 1.0f, cg - 0.50196078f * z + yv );
						o[2] = idMath::ClampFloat( 0.0f, 1.0f, -co - cg + 1.00392156f * z + yv );
					}
					else
					{
						o[0] = t[0] * ( 1.0f / 255.0f );
						o[1] = t[1] * ( 1.0f / 255.0f );
						o[2] = t[2] * ( 1.0f / 255.0f );
					}
				}
			}
			break;
		}
		case FMT_BC7:
		case FMT_BC7_SRGB:
		{
			if( colorFormat != CFM_DEFAULT )
			{
				return false;
			}
			const int blocksX = ( w + 3 ) / 4;
			const int blocksY = ( h + 3 ) / 4;
			if( dataSize < blocksX * blocksY * 16 )
			{
				return false;
			}
			idTempArray<byte> rgba( ( size_t )w * ( size_t )h * 4 );
			idDxtDecoder dxt;
			dxt.DecompressImageBC7( data, rgba.Ptr(), w, h );
			for( int i = 0; i < numTexels; i++ )
			{
				outRgb[i * 3 + 0] = rgba[i * 4 + 0] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 1] = rgba[i * 4 + 1] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 2] = rgba[i * 4 + 2] * ( 1.0f / 255.0f );
			}
			break;
		}
		default:
			return false;
	}

	if( convertSrgb )
	{
		for( int i = 0; i < numTexels * 3; i++ )
		{
			outRgb[i] = R_EmissiveProxySrgbToLinear( outRgb[i] );
		}
	}
	return true;
}

static int R_GetOrDecodeEmissiveMip( const idImage* img, bool convertSrgb,
									 idList<emissiveDecodedMip_t, TAG_TEMP>& cache )
{
	for( int i = 0; i < cache.Num(); i++ )
	{
		if( cache[i].img == img && cache[i].convertSrgb == convertSrgb )
		{
			return i;
		}
	}

	const int newIdx = cache.Num();
	emissiveDecodedMip_t& entry = cache.Alloc();
	entry.img = img;
	entry.convertSrgb = convertSrgb;
	entry.valid = false;
	entry.width = 0;
	entry.height = 0;
	entry.repeat = ( img != NULL ) ? img->GetRepeat() : TR_REPEAT;

	if( img == NULL )
	{
		return newIdx;
	}
	if( img == globalImages->blackImage )
	{
		entry.width = 1;
		entry.height = 1;
		entry.rgb.SetNum( 3 );
		entry.rgb[0] = entry.rgb[1] = entry.rgb[2] = 0.0f;
		entry.valid = true;
		return newIdx;
	}
	if( img == globalImages->whiteImage )
	{
		entry.width = 1;
		entry.height = 1;
		entry.rgb.SetNum( 3 );
		entry.rgb[0] = entry.rgb[1] = entry.rgb[2] = 1.0f;
		entry.valid = true;
		return newIdx;
	}

	if( !img->IsGenerated() && !img->IsDefaulted() && img->GetCubeFiles() == CF_2D )
	{
		idBinaryImage im( "" );
		bool loaded = false;
		const textureUsage_t usageCandidates[3] = {
			img->GetUsage(),
			( img->GetUsage() == TD_DIFFUSE_SLOT ) ? TD_DIFFUSE : TD_DEFAULT,
			TD_DEFAULT
		};
		const int numUsageTry = ( img->GetUsage() == TD_DIFFUSE_SLOT ) ? 3 : ( ( img->GetUsage() == TD_DEFAULT ) ? 1 : 2 );
		for( int ui = 0; ui < numUsageTry && !loaded; ui++ )
		{
			for( int mode = 1; mode >= 0 && !loaded; mode-- )
			{
				idStrStatic<MAX_OSPATH> genName = img->GetName();
				idImage::GetGeneratedName( genName, usageCandidates[ui], CF_2D, mode );
				im.SetName( genName );
				if( im.LoadFromGeneratedFile( 0 ) != FILE_NOT_FOUND_TIMESTAMP && im.NumImages() > 0 )
				{
					loaded = true;
				}
			}
		}

		if( loaded )
		{
			const bimageFile_t& hdr = im.GetFileHeader();
			if( hdr.textureType == DTT_2D )
			{
				int bestIdx = -1;
				for( int i = 0; i < im.NumImages(); i++ )
				{
					const bimageImage_t& ih = im.GetImageHeader( i );
					if( ih.destZ != 0 || ih.width <= 0 || ih.height <= 0 )
					{
						continue;
					}
					if( ih.width <= 64 && ih.height <= 64 )
					{
						bestIdx = i;
						break;
					}
				}
				if( bestIdx < 0 )
				{
					for( int i = im.NumImages() - 1; i >= 0; i-- )
					{
						const bimageImage_t& ih = im.GetImageHeader( i );
						if( ih.destZ == 0 && ih.width > 0 && ih.height > 0 && ih.width <= 256 && ih.height <= 256 )
						{
							bestIdx = i;
							break;
						}
					}
				}
				if( bestIdx >= 0 )
				{
					const bimageImage_t& ih = im.GetImageHeader( bestIdx );
					if( R_DecodeBinaryMipRGB( im.GetImageData( bestIdx ), ih.dataSize, ih.width, ih.height,
											  ( textureFormat_t )hdr.format, ( textureColor_t )hdr.colorFormat,
											  convertSrgb, entry.rgb ) )
					{
						entry.width = ih.width;
						entry.height = ih.height;
						entry.valid = true;
						return newIdx;
					}
				}
			}
		}
	}

	// Clean fallback: use cached upload bounce average if available
	idVec3 avg;
	const bool gotAvg = convertSrgb ? img->GetBounceAverageLinear( avg ) : img->GetBounceAverage( avg );
	if( gotAvg )
	{
		entry.width = 1;
		entry.height = 1;
		entry.rgb.SetNum( 3 );
		entry.rgb[0] = avg.x;
		entry.rgb[1] = avg.y;
		entry.rgb[2] = avg.z;
		entry.valid = true;
	}
	return newIdx;
}

static idVec3 R_SampleDecodedMipBilinear( const emissiveDecodedMip_t& mip, float u, float v )
{
	if( !mip.valid || mip.width <= 0 || mip.height <= 0 )
	{
		return idVec3( 1.0f, 1.0f, 1.0f );
	}
	if( mip.width == 1 && mip.height == 1 )
	{
		return idVec3( mip.rgb[0], mip.rgb[1], mip.rgb[2] );
	}

	const bool clamp = ( mip.repeat == TR_CLAMP || mip.repeat == TR_CLAMP_TO_ZERO || mip.repeat == TR_CLAMP_TO_ZERO_ALPHA );
	if( clamp )
	{
		u = idMath::ClampFloat( 0.0f, 1.0f, u );
		v = idMath::ClampFloat( 0.0f, 1.0f, v );
	}
	else
	{
		u = u - idMath::Floor( u );
		v = v - idMath::Floor( v );
	}

	const float fx = u * ( float )mip.width - 0.5f;
	const float fy = v * ( float )mip.height - 0.5f;
	const int ix0 = idMath::Ftoi( idMath::Floor( fx ) );
	const int iy0 = idMath::Ftoi( idMath::Floor( fy ) );
	const float tx = fx - ( float )ix0;
	const float ty = fy - ( float )iy0;

	auto wrapCoord = [&]( int c, int dim ) -> int
	{
		if( clamp )
		{
			return idMath::ClampInt( 0, dim - 1, c );
		}
		int r = c % dim;
		return ( r < 0 ) ? ( r + dim ) : r;
	};

	const int x0 = wrapCoord( ix0, mip.width );
	const int x1 = wrapCoord( ix0 + 1, mip.width );
	const int y0 = wrapCoord( iy0, mip.height );
	const int y1 = wrapCoord( iy0 + 1, mip.height );

	const float* c00 = &mip.rgb[( y0 * mip.width + x0 ) * 3];
	const float* c10 = &mip.rgb[( y0 * mip.width + x1 ) * 3];
	const float* c01 = &mip.rgb[( y1 * mip.width + x0 ) * 3];
	const float* c11 = &mip.rgb[( y1 * mip.width + x1 ) * 3];

	const float w00 = ( 1.0f - tx ) * ( 1.0f - ty );
	const float w10 = tx * ( 1.0f - ty );
	const float w01 = ( 1.0f - tx ) * ty;
	const float w11 = tx * ty;

	return idVec3(
		c00[0] * w00 + c10[0] * w10 + c01[0] * w01 + c11[0] * w11,
		c00[1] * w00 + c10[1] * w10 + c01[1] * w01 + c11[1] * w11,
		c00[2] * w00 + c10[2] * w10 + c01[2] * w01 + c11[2] * w11 );
}

static void R_BuildEmissiveProxyBasis( const idVec3& normal, idMat3& outAxis )
{
	outAxis[0] = normal;
	const idVec3 refUp = ( idMath::Fabs( normal.z ) < 0.9f ) ? idVec3( 0.0f, 0.0f, 1.0f ) : idVec3( 1.0f, 0.0f, 0.0f );
	outAxis[1] = refUp.Cross( normal );
	outAxis[1].Normalize();
	outAxis[2] = normal.Cross( outAxis[1] );
	outAxis[2].Normalize();
}

static bool R_EmissiveShaderIsConstant( const idMaterial* shader, const float surfaceParms[MAX_ENTITY_SHADER_PARMS] )
{
	if( shader == NULL )
	{
		return true;
	}
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting == SL_AMBIENT && stage->isEmissive != 0 && stage->texture.cinematic != NULL )
		{
			return false;
		}
	}

	const int numRegs = Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() );
	idList<float, TAG_TEMP> regsBase;
	idList<float, TAG_TEMP> regsProbe;
	regsBase.SetNum( numRegs );
	regsProbe.SetNum( numRegs );

	float zeroGlobal[MAX_GLOBAL_SHADER_PARMS];
	memset( zeroGlobal, 0, sizeof( zeroGlobal ) );
	shader->EvaluateRegisters( regsBase.Ptr(), surfaceParms, zeroGlobal, 0.0f, NULL );

	static const float probeTimes[5] = { 0.37f, 1.73f, 5.19f, 13.5f, 0.0f };
	for( int p = 0; p < 5; p++ )
	{
		float probeGlobal[MAX_GLOBAL_SHADER_PARMS];
		memset( probeGlobal, 0, sizeof( probeGlobal ) );
		if( p == 4 )
		{
			for( int g = 0; g < MAX_GLOBAL_SHADER_PARMS; g++ )
			{
				probeGlobal[g] = 1.0f;
			}
		}
		shader->EvaluateRegisters( regsProbe.Ptr(), surfaceParms, probeGlobal, probeTimes[p], NULL );
		const int scaleReg = shader->GetEmissiveScaleReg();
		if( scaleReg >= 0 && idMath::Fabs( regsBase[scaleReg] - regsProbe[scaleReg] ) > 1e-5f )
		{
			return false;
		}
		for( int st = 0; st < shader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = shader->GetStage( st );
			if( stage->lighting != SL_AMBIENT || stage->isEmissive == 0 )
			{
				continue;
			}
			if( idMath::Fabs( regsBase[stage->conditionRegister] - regsProbe[stage->conditionRegister] ) > 1e-5f )
			{
				return false;
			}
			for( int c = 0; c < 3; c++ )
			{
				const int r = stage->color.registers[c];
				if( idMath::Fabs( regsBase[r] - regsProbe[r] ) > 1e-5f )
				{
					return false;
				}
			}
		}
	}
	return true;
}

struct emissiveClusterTri_t
{
	idVec3		p0, p1, p2;
	idVec2		uv0, uv1, uv2;
	idVec3		normal;
	idVec3		centroid;
	idBounds	bounds;
	float		area;
	int			surfaceNum;
	int			groupSurfIdx;
};

} // namespace

/*
=========================
idRenderWorldLocal::AreEmissiveProxiesActive
=========================
*/
bool idRenderWorldLocal::AreEmissiveProxiesActive() const
{
	const int mode = r_emissiveLights.GetInteger();
	if( mode == 2 )
	{
		return true;
	}
	if( mode == 1 )
	{
		if( emissiveProxyBakeOverride )
		{
			return true;
		}
		return !lightGridHasBakedFile || lightGridEmissiveProxiesBaked;
	}
	return false;
}

/*
=========================
idRenderWorldLocal::FindEmissiveProxyByLightHandle
=========================
*/
const emissiveProxyLight_t* idRenderWorldLocal::FindEmissiveProxyByLightHandle( qhandle_t lightHandle ) const
{
	if( lightHandle < 0 || lightHandle >= lightHandleToEmissiveProxy.Num() )
	{
		return NULL;
	}
	const int idx = lightHandleToEmissiveProxy[lightHandle];
	if( idx < 0 || idx >= emissiveProxyLights.Num() )
	{
		return NULL;
	}
	return &emissiveProxyLights[idx];
}

/*
=========================
idRenderWorldLocal::IsAreaSurfaceCoveredByEmissiveProxy
=========================
*/
bool idRenderWorldLocal::IsAreaSurfaceCoveredByEmissiveProxy( int areaNum, int surfaceNum ) const
{
	if( areaNum < 0 || areaNum >= areaSurfaceHasEmissiveProxy.Num() )
	{
		return false;
	}
	const idList<byte, TAG_RENDER>& areaBits = areaSurfaceHasEmissiveProxy[areaNum];
	if( surfaceNum < 0 || surfaceNum >= areaBits.Num() )
	{
		return false;
	}
	return areaBits[surfaceNum] != 0;
}

/*
=========================
idRenderWorldLocal::EvaluateEmissiveProxyRadiance
=========================
*/
static idVec3 R_EvaluateEmissiveProxyRadianceInternal( const idRenderWorldLocal* world, const emissiveProxyLight_t& proxy,
													   const renderView_t* view, bool isBake, bool reference, bool referenceImmutableRange )
{
	const idMaterial* shader = proxy.shader;
	if( shader == NULL || !shader->IsEmissive() )
	{
		return vec3_zero;
	}

	float surfaceParms[MAX_ENTITY_SHADER_PARMS];
	memset( surfaceParms, 0, sizeof( surfaceParms ) );
	surfaceParms[0] = 1.0f;
	surfaceParms[1] = 1.0f;
	surfaceParms[2] = 1.0f;
	surfaceParms[3] = 1.0f;
	if( proxy.emissivePanelId >= 0 && proxy.emissivePanelId < world->emissivePanels.Num() )
	{
		const emissivePanel_t& ep = world->emissivePanels[proxy.emissivePanelId];
		surfaceParms[0] = ep.color.x;
		surfaceParms[1] = ep.color.y;
		surfaceParms[2] = ep.color.z;
		const float effScale = referenceImmutableRange ? Max( ep.scale, 1.0f ) : ep.scale;
		surfaceParms[SHADERPARM_EMISSIVE_SCALE] = effScale - 1.0f;
		surfaceParms[SHADERPARM_EMISSIVE_BAKE] = ep.bake - 1.0f;
	}

	float zeroGlobal[MAX_GLOBAL_SHADER_PARMS];
	memset( zeroGlobal, 0, sizeof( zeroGlobal ) );
	const float* globalParms = ( view != NULL ) ? view->shaderParms : zeroGlobal;
	const float timeSec = ( view != NULL ) ? ( view->time[0] * 0.001f ) : 0.0f;

	const int numRegs = Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() );
	idTempArray<float> regs( numRegs );
	if( reference || referenceImmutableRange )
	{
		shader->EvaluateRegistersReference( regs.Ptr(), surfaceParms, globalParms, timeSec );
	}
	else
	{
		shader->EvaluateRegisters( regs.Ptr(), surfaceParms, globalParms, timeSec, NULL );
	}

	const int scaleReg = shader->GetEmissiveScaleReg();
	const float scaleRegVal = ( scaleReg >= 0 ) ? regs[scaleReg] : 0.0f;
	const float globalScale = referenceImmutableRange ? 1.0f : r_emissiveScale.GetFloat();
	float bakeMult = 1.0f;
	if( isBake )
	{
		const int bakeReg = shader->GetEmissiveBakeReg();
		const float bakeRegVal = ( bakeReg >= 0 ) ? regs[bakeReg] : 1.0f;
		bakeMult = Max( 0.0f, bakeRegVal * r_bakeEmissiveScale.GetFloat() );
	}
	const float totalEmissiveScale = Max( 0.0f, scaleRegVal * globalScale * bakeMult );
	if( totalEmissiveScale <= 0.0f )
	{
		return vec3_zero;
	}

	idVec3 stageSum( 0.0f, 0.0f, 0.0f );
	bool anyStage = false;
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting != SL_AMBIENT || stage->isEmissive == 0 )
		{
			continue;
		}
		if( !referenceImmutableRange && regs[stage->conditionRegister] == 0.0f )
		{
			continue;
		}
		idVec4 linearColor;
		if( !R_EvalLinearStageColor( shader, stage, regs.Ptr(), NULL, isBake, linearColor ) )
		{
			continue;
		}
		stageSum.x += linearColor.x;
		stageSum.y += linearColor.y;
		stageSum.z += linearColor.z;
		anyStage = true;
	}
	if( !anyStage )
	{
		return vec3_zero;
	}

	return idVec3(
		Max( 0.0f, proxy.baseLinearRGB.x * stageSum.x * totalEmissiveScale ),
		Max( 0.0f, proxy.baseLinearRGB.y * stageSum.y * totalEmissiveScale ),
		Max( 0.0f, proxy.baseLinearRGB.z * stageSum.z * totalEmissiveScale ) );
}

idVec3 idRenderWorldLocal::EvaluateEmissiveProxyRadiance( const emissiveProxyLight_t& proxy, const renderView_t* view, bool isBake, bool reference ) const
{
	return R_EvaluateEmissiveProxyRadianceInternal( this, proxy, view, isBake, reference, false );
}

/*
=========================
idRenderWorldLocal::ClearEmissiveProxyLights
=========================
*/
void idRenderWorldLocal::ClearEmissiveProxyLights( bool freeLightDefs )
{
	if( freeLightDefs )
	{
		for( int i = 0; i < emissiveProxyLights.Num(); i++ )
		{
			const qhandle_t h = emissiveProxyLights[i].lightHandle;
			if( h >= 0 && h < lightHandleIsEmissiveProxy.Num() )
			{
				lightHandleIsEmissiveProxy[h] = 0;
			}
			if( h >= 0 && h < lightHandleToEmissiveProxy.Num() )
			{
				lightHandleToEmissiveProxy[h] = -1;
			}
			if( h >= 0 && h < lightDefs.Num() && lightDefs[h] != NULL )
			{
				FreeLightDef( h );
				if( interactionTable != NULL && interactionIndex == NULL && h < interactionTableHeight )
				{
					for( int e = 0; e < interactionTableWidth; e++ )
					{
						if( interactionTable[( size_t )h * interactionTableWidth + e] != NULL )
						{
							SetInteraction( h, e, NULL );
						}
					}
				}
			}
		}
	}
	emissiveProxyLights.Clear();
	lightHandleIsEmissiveProxy.Clear();
	lightHandleToEmissiveProxy.Clear();
	areaSurfaceHasEmissiveProxy.Clear();
	emissiveProxyLightsBuilt = false;
	emissiveProxyInteractionsBuilt = false;
	emissiveProxyCachedIsBake = false;
	emissiveProxyCachedPanelSerial = -1;
	emissiveProxyCachedMode = -1;
	emissiveProxyLastUpdateFrame = -1;
	if( !freeLightDefs )
	{
		emissiveProxyBakeOverride = false;
		emissiveProxyRebuildPendingFrames = 0;
		emissiveProxyInteractBuildPending = false;
		emissiveProxyCachedMaterialFrees = -1;
	}
}

/*
=========================
idRenderWorldLocal::BuildEmissiveProxyLights
=========================
*/
void idRenderWorldLocal::BuildEmissiveProxyLights()
{
	ClearEmissiveProxyLights( true );

	const float minArea = Max( 1.0f, r_emissiveLightMinArea.GetFloat() );
	const float maxClusterSpan = Max( 16.0f, r_emissiveLightMaxClusterSpan.GetFloat() );
	const float coneDeg = idMath::ClampFloat( 30.0f, 170.0f, r_emissiveLightCone.GetFloat() );
	const float tanHalf = idMath::Tan( DEG2RAD( coneDeg * 0.5f ) );
	const float shadowSoftness = idMath::ClampFloat( 0.4f, 4.0f, r_emissiveLightShadowSoftness.GetFloat() );
	const bool allowSpecular = r_emissiveLightSpecular.GetBool();
	const float maxVisDist = Max( 64.0f, r_emissiveLightMaxDist.GetFloat() );
	const bool allowVolumetric = r_emissiveLightsVolumetric.GetBool();
	const bool active = AreEmissiveProxiesActive();
	const float lightScale = Max( r_lightScale.GetFloat(), 1e-4f );

	emissiveProxyCachedMinArea = minArea;
	emissiveProxyCachedMaxSpan = maxClusterSpan;
	emissiveProxyCachedCone = coneDeg;
	emissiveProxyCachedMode = r_emissiveLights.GetInteger();
	emissiveProxyCachedActive = active;
	emissiveProxyCachedScale = r_emissiveScale.GetFloat();
	emissiveProxyCachedLightScale = lightScale;
	emissiveProxyCachedShadowSoftness = shadowSoftness;
	emissiveProxyCachedSpecular = allowSpecular;
	emissiveProxyCachedMaxDist = maxVisDist;
	emissiveProxyCachedVolumetric = allowVolumetric;
	emissiveProxyCachedPanelSerial = emissivePanelDialSerial;
	emissiveProxyCachedMaterialFrees = c_materialFrees;
	emissiveProxyCachedIsBake = false;
	emissiveProxyInteractionsBuilt = false;
	emissiveProxyLightsBuilt = true;

	if( numPortalAreas <= 0 )
	{
		return;
	}

	const idMaterial* defaultLightShader = declManager->FindMaterial( "lights/defaultPointLight", false );
	if( defaultLightShader == NULL )
	{
		defaultLightShader = tr.defaultPointLight;
	}

	// Map each portal area to its static world model from localModels[]
	idList<const idRenderModel*, TAG_TEMP> areaModels;
	areaModels.SetNum( numPortalAreas );
	for( int a = 0; a < numPortalAreas; a++ )
	{
		areaModels[a] = NULL;
	}
	for( int i = 0; i < localModels.Num(); i++ )
	{
		const idRenderModel* m = localModels[i];
		if( m == NULL || !m->IsStaticWorldModel() )
		{
			continue;
		}
		const int areaNum = AreaNumForWorldModel( m );
		if( areaNum >= 0 && areaNum < numPortalAreas )
		{
			areaModels[areaNum] = m;
		}
	}

	areaSurfaceHasEmissiveProxy.SetNum( numPortalAreas );
	for( int a = 0; a < numPortalAreas; a++ )
	{
		const int numSurfs = ( areaModels[a] != NULL ) ? areaModels[a]->NumSurfaces() : 0;
		areaSurfaceHasEmissiveProxy[a].SetNum( numSurfs );
		if( numSurfs > 0 )
		{
			memset( areaSurfaceHasEmissiveProxy[a].Ptr(), 0, ( size_t )numSurfs );
		}
	}

	idList<emissiveDecodedMip_t, TAG_TEMP> mipCache;

	for( int areaNum = 0; areaNum < numPortalAreas; areaNum++ )
	{
		const idRenderModel* hModel = areaModels[areaNum];
		if( hModel == NULL )
		{
			continue;
		}
		const idVec3 chunkOrigin = ( areaNum < areaChunks.Num() && areaChunks[areaNum].valid ) ? areaChunks[areaNum].origin : vec3_origin;

		struct surfGroup_t
		{
			const idMaterial*		shader;
			int						emissivePanelId;
			idList<int, TAG_TEMP>	surfaceNums;
		};
		idList<surfGroup_t, TAG_TEMP> groups;

		for( int s = 0; s < hModel->NumSurfaces(); s++ )
		{
			const modelSurface_t* surf = hModel->Surface( s );
			if( surf == NULL || surf->shader == NULL || surf->geometry == NULL )
			{
				continue;
			}
			const idMaterial* shader = surf->shader;
			if( !shader->IsEmissive() || shader->NoEmissiveLight() || shader->HasGui() || shader->IsPortalSky() || shader->GetCullType() == CT_TWO_SIDED )
			{
				continue;
			}
			if( surf->geometry->verts == NULL || surf->geometry->indexes == NULL || surf->geometry->numIndexes < 3 )
			{
				continue;
			}

			int panelId = -1;
			if( areaNum < areaSurfaceToPanel.Num() && s < areaSurfaceToPanel[areaNum].Num() )
			{
				panelId = areaSurfaceToPanel[areaNum][s];
			}

			int gIdx = -1;
			for( int g = 0; g < groups.Num(); g++ )
			{
				if( groups[g].shader == shader && groups[g].emissivePanelId == panelId )
				{
					gIdx = g;
					break;
				}
			}
			if( gIdx < 0 )
			{
				gIdx = groups.Num();
				surfGroup_t& grp = groups.Alloc();
				grp.shader = shader;
				grp.emissivePanelId = panelId;
			}
			groups[gIdx].surfaceNums.Append( s );
		}

		for( int g = 0; g < groups.Num(); g++ )
		{
			const idMaterial* shader = groups[g].shader;
			const int panelId = groups[g].emissivePanelId;
			const bool backSided = ( shader->GetCullType() == CT_BACK_SIDED );

			// Gather triangles for this (areaNum, shader, panelId) group and pre-accumulate per-surface area
			const int numGroupSurfs = groups[g].surfaceNums.Num();
			idList<float, TAG_TEMP> surfTotalArea;
			idList<float, TAG_TEMP> surfCoveredArea;
			surfTotalArea.SetNum( numGroupSurfs );
			surfCoveredArea.SetNum( numGroupSurfs );
			for( int si = 0; si < numGroupSurfs; si++ )
			{
				surfTotalArea[si] = 0.0f;
				surfCoveredArea[si] = 0.0f;
			}

			idList<emissiveClusterTri_t, TAG_TEMP> tris;
			for( int si = 0; si < numGroupSurfs; si++ )
			{
				const int s = groups[g].surfaceNums[si];
				const srfTriangles_t* tri = hModel->Surface( s )->geometry;
				const int numTris = tri->numIndexes / 3;
				for( int t = 0; t < numTris; t++ )
				{
					const idDrawVert& v0 = tri->verts[tri->indexes[t * 3 + 0]];
					const idDrawVert& v1 = tri->verts[tri->indexes[t * 3 + 1]];
					const idDrawVert& v2 = tri->verts[tri->indexes[t * 3 + 2]];

					const idVec3 p0 = chunkOrigin + v0.xyz;
					const idVec3 p1 = chunkOrigin + v1.xyz;
					const idVec3 p2 = chunkOrigin + v2.xyz;

					idVec3 cross = ( p2 - p0 ).Cross( p1 - p0 );	// Doom outward normal
					if( backSided )
					{
						cross = -cross;
					}
					const float crossLen = cross.Length();
					const float area = 0.5f * crossLen;
					if( area <= 1e-4f )
					{
						continue;
					}

					emissiveClusterTri_t& ct = tris.Alloc();
					ct.p0 = p0;
					ct.p1 = p1;
					ct.p2 = p2;
					ct.uv0 = v0.GetTexCoord();
					ct.uv1 = v1.GetTexCoord();
					ct.uv2 = v2.GetTexCoord();
					ct.normal = cross * ( 1.0f / crossLen );
					ct.centroid = ( p0 + p1 + p2 ) * ( 1.0f / 3.0f );
					ct.bounds.Clear();
					ct.bounds.AddPoint( p0 );
					ct.bounds.AddPoint( p1 );
					ct.bounds.AddPoint( p2 );
					ct.area = area;
					ct.surfaceNum = s;
					ct.groupSurfIdx = si;
					surfTotalArea[si] += area;
				}
			}

			if( tris.Num() == 0 )
			{
				continue;
			}

			// Resolve active emissive stage texture + optional mask for UV-footprint mean color
			float staticParms[MAX_ENTITY_SHADER_PARMS];
			memset( staticParms, 0, sizeof( staticParms ) );
			staticParms[0] = staticParms[1] = staticParms[2] = staticParms[3] = 1.0f;
			if( panelId >= 0 && panelId < emissivePanels.Num() )
			{
				staticParms[0] = emissivePanels[panelId].color.x;
				staticParms[1] = emissivePanels[panelId].color.y;
				staticParms[2] = emissivePanels[panelId].color.z;
				staticParms[SHADERPARM_EMISSIVE_SCALE] = emissivePanels[panelId].scale - 1.0f;
				staticParms[SHADERPARM_EMISSIVE_BAKE] = emissivePanels[panelId].bake - 1.0f;
			}
			float zeroGlobal[MAX_GLOBAL_SHADER_PARMS];
			memset( zeroGlobal, 0, sizeof( zeroGlobal ) );
			const int numRegs = Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() );
			idTempArray<float> staticRegs( numRegs );
			shader->EvaluateRegisters( staticRegs.Ptr(), staticParms, zeroGlobal, 0.0f, NULL );

			const shaderStage_t* primaryEmissiveStage = NULL;
			for( int st = 0; st < shader->GetNumStages(); st++ )
			{
				const shaderStage_t* stage = shader->GetStage( st );
				if( stage->lighting == SL_AMBIENT && stage->isEmissive != 0 )
				{
					if( primaryEmissiveStage == NULL )
					{
						primaryEmissiveStage = stage;
					}
					if( staticRegs[stage->conditionRegister] != 0.0f )
					{
						primaryEmissiveStage = stage;
						break;
					}
				}
			}

			const idImage* baseImage = ( primaryEmissiveStage != NULL ) ? primaryEmissiveStage->texture.image : NULL;
			const int baseMipIdx = R_GetOrDecodeEmissiveMip( baseImage, true, mipCache );

			idImage* resolvedMaskImg = NULL;
			float maskStrength = 0.0f;
			const int maskMode = shader->ResolveEmissiveMask( &resolvedMaskImg, maskStrength );
			int maskMipIdx = -1;
			if( maskMode != EMISSIVE_MASK_NONE && maskStrength > 0.0f && resolvedMaskImg != NULL )
			{
				const int decodedMaskIdx = R_GetOrDecodeEmissiveMip( resolvedMaskImg, false, mipCache );
				if( mipCache[decodedMaskIdx].valid )
				{
					maskMipIdx = decodedMaskIdx;
				}
			}
			// Safe references taken AFTER all potential mipCache reallocations above
			const emissiveDecodedMip_t& baseMip = mipCache[baseMipIdx];
			const emissiveDecodedMip_t* maskMip = ( maskMipIdx >= 0 ) ? &mipCache[maskMipIdx] : NULL;

			bool hasTexMatrix = false;
			float texMatrix[16];
			if( primaryEmissiveStage != NULL && primaryEmissiveStage->texture.hasMatrix )
			{
				RB_GetShaderTextureMatrix( staticRegs.Ptr(), &primaryEmissiveStage->texture, texMatrix );
				hasTexMatrix = true;
			}

			const bool materialIsConstant = R_EmissiveShaderIsConstant( shader, staticParms );

			// Connected coplanar BFS components (step normal dot >= 0.98, seed normal dot >= 0.94, plane distance <= 4 u, bounds expand 2 u)
			struct pendingEmissiveProxy_t
			{
				emissiveProxyLight_t	proxy;
				renderLight_t			rl;
				idList<int, TAG_TEMP>	groupSurfIndices;
			};
			idList<pendingEmissiveProxy_t, TAG_TEMP> pendingProxies;

			idList<byte, TAG_TEMP> visited;
			visited.SetNum( tris.Num() );
			memset( visited.Ptr(), 0, ( size_t )tris.Num() );
			idList<int, TAG_TEMP> bfsQueue;
			idList<int, TAG_TEMP> compTris;

			for( int seed = 0; seed < tris.Num(); seed++ )
			{
				if( visited[seed] )
				{
					continue;
				}
				bfsQueue.SetNum( 0 );
				compTris.SetNum( 0 );
				visited[seed] = 1;
				bfsQueue.Append( seed );

				for( int qi = 0; qi < bfsQueue.Num(); qi++ )
				{
					const int cur = bfsQueue[qi];
					compTris.Append( cur );
					const emissiveClusterTri_t& a = tris[cur];
					const idBounds expandedA = a.bounds.Expand( 2.0f );

					for( int cand = 0; cand < tris.Num(); cand++ )
					{
						if( visited[cand] )
						{
							continue;
						}
						const emissiveClusterTri_t& b = tris[cand];
						if( a.normal * b.normal < 0.98f )
						{
							continue;
						}
						if( tris[seed].normal * b.normal < 0.94f )
						{
							continue;
						}
						if( idMath::Fabs( ( b.centroid - a.centroid ) * a.normal ) > 4.0f )
						{
							continue;
						}
						if( !expandedA.IntersectsBounds( b.bounds ) )
						{
							continue;
						}
						visited[cand] = 1;
						bfsQueue.Append( cand );
					}
				}

				// Compute component mean normal & tangent extents for maxClusterSpan subdivision
				idVec3 compNormal( 0.0f, 0.0f, 0.0f );
				for( int ci = 0; ci < compTris.Num(); ci++ )
				{
					const emissiveClusterTri_t& ct = tris[compTris[ci]];
					compNormal += ct.normal * ct.area;
				}
				if( compNormal.Normalize() <= 1e-5f )
				{
					continue;
				}

				idMat3 compAxis;
				R_BuildEmissiveProxyBasis( compNormal, compAxis );
				const idVec3& axisT = compAxis[1];
				const idVec3& axisB = compAxis[2];

				float minT = idMath::INFINITUM, maxT = -idMath::INFINITUM;
				float minB = idMath::INFINITUM, maxB = -idMath::INFINITUM;
				for( int ci = 0; ci < compTris.Num(); ci++ )
				{
					const emissiveClusterTri_t& ct = tris[compTris[ci]];
					const idVec3 pts[3] = { ct.p0, ct.p1, ct.p2 };
					for( int k = 0; k < 3; k++ )
					{
						const float pt = pts[k] * axisT;
						const float pb = pts[k] * axisB;
						minT = Min( minT, pt );
						maxT = Max( maxT, pt );
						minB = Min( minB, pb );
						maxB = Max( maxB, pb );
					}
				}

				const float spanT = Max( 0.0f, maxT - minT );
				const float spanB = Max( 0.0f, maxB - minB );
				const int binsT = Max( 1, idMath::Ftoi( ceilf( spanT / maxClusterSpan ) ) );
				const int binsB = Max( 1, idMath::Ftoi( ceilf( spanB / maxClusterSpan ) ) );
				const int numBins = binsT * binsB;

				idList<idList<int, TAG_TEMP>, TAG_TEMP> bins;
				bins.SetNum( numBins );
				for( int ci = 0; ci < compTris.Num(); ci++ )
				{
					const int tIdx = compTris[ci];
					const emissiveClusterTri_t& ct = tris[tIdx];
					const int bt = ( binsT > 1 && spanT > 1e-4f )
								   ? idMath::ClampInt( 0, binsT - 1, idMath::Ftoi( idMath::Floor( ( ( ct.centroid * axisT ) - minT ) / spanT * ( float )binsT ) ) )
								   : 0;
					const int bb = ( binsB > 1 && spanB > 1e-4f )
								   ? idMath::ClampInt( 0, binsB - 1, idMath::Ftoi( idMath::Floor( ( ( ct.centroid * axisB ) - minB ) / spanB * ( float )binsB ) ) )
								   : 0;
					bins[bb * binsT + bt].Append( tIdx );
				}

				for( int bi = 0; bi < numBins; bi++ )
				{
					const idList<int, TAG_TEMP>& clusterTris = bins[bi];
					if( clusterTris.Num() == 0 )
					{
						continue;
					}

					float totalArea = 0.0f;
					idVec3 weightedCentroid( 0.0f, 0.0f, 0.0f );
					idVec3 weightedNormal( 0.0f, 0.0f, 0.0f );
					for( int ci = 0; ci < clusterTris.Num(); ci++ )
					{
						const emissiveClusterTri_t& ct = tris[clusterTris[ci]];
						totalArea += ct.area;
						weightedCentroid += ct.centroid * ct.area;
						weightedNormal += ct.normal * ct.area;
					}
					const float projectedArea = weightedNormal.Normalize();
					if( projectedArea < minArea || projectedArea <= 1e-5f )
					{
						continue;
					}
					const idVec3 centroid = weightedCentroid * ( 1.0f / totalArea );
					const idVec3 normal = weightedNormal;

					// Portal-safe bulb placement (F1 P1-5): verify PointInArea(bulb) == areaNum
					static const float kOffsets[4] = { 2.0f, 1.0f, 0.5f, 0.1f };
					bool placed = false;
					idVec3 bulbOrigin = centroid;
					for( int oi = 0; oi < 4; oi++ )
					{
						const idVec3 cand = centroid + normal * kOffsets[oi];
						if( PointInArea( cand ) == areaNum )
						{
							bulbOrigin = cand;
							placed = true;
							break;
						}
					}
					if( !placed )
					{
						continue;
					}

					// UV-footprint area-weighted mean linear RGB * emissiveMask (F1 P1-7)
					idVec3 sumRGB( 0.0f, 0.0f, 0.0f );
					for( int ci = 0; ci < clusterTris.Num(); ci++ )
					{
						const emissiveClusterTri_t& ct = tris[clusterTris[ci]];
						const float minU = Min( ct.uv0.x, Min( ct.uv1.x, ct.uv2.x ) );
						const float maxU = Max( ct.uv0.x, Max( ct.uv1.x, ct.uv2.x ) );
						const float minV = Min( ct.uv0.y, Min( ct.uv1.y, ct.uv2.y ) );
						const float maxV = Max( ct.uv0.y, Max( ct.uv1.y, ct.uv2.y ) );
						const float mipDimW = baseMip.valid ? ( float )baseMip.width : 1.0f;
						const float mipDimH = baseMip.valid ? ( float )baseMip.height : 1.0f;
						const int subN = ( baseMip.valid && ( baseMip.width > 1 || baseMip.height > 1 ) )
										 ? idMath::ClampInt( 4, 8, idMath::Ftoi( Max( ( maxU - minU ) * mipDimW, ( maxV - minV ) * mipDimH ) * 0.5f ) + 1 )
										 : 1;
						const float invSubN = 1.0f / ( float )subN;
						const int totalSamples = subN * subN;

						idVec3 triSum( 0.0f, 0.0f, 0.0f );
						for( int row = 0; row < subN; row++ )
						{
							for( int col = 0; col < subN - row; col++ )
							{
								const float b1 = ( ( float )col + ( 1.0f / 3.0f ) ) * invSubN;
								const float b2 = ( ( float )row + ( 1.0f / 3.0f ) ) * invSubN;
								const float b0 = 1.0f - b1 - b2;
								float u = ct.uv0.x * b0 + ct.uv1.x * b1 + ct.uv2.x * b2;
								float v = ct.uv0.y * b0 + ct.uv1.y * b1 + ct.uv2.y * b2;
								if( hasTexMatrix )
								{
									const float tu = u * texMatrix[0] + v * texMatrix[4] + texMatrix[12];
									const float tv = u * texMatrix[1] + v * texMatrix[5] + texMatrix[13];
									u = tu;
									v = tv;
								}
								idVec3 c = baseMip.valid ? R_SampleDecodedMipBilinear( baseMip, u, v ) : idVec3( 1.0f, 1.0f, 1.0f );
								if( maskMip != NULL )
								{
									const idVec3 spec = R_SampleDecodedMipBilinear( *maskMip, u, v );
									float m = 1.0f;
									if( maskMode == EMISSIVE_MASK_GLOSS )
									{
										m = 1.0f - spec.x;
									}
									else if( maskMode == EMISSIVE_MASK_ROUGH )
									{
										m = spec.x;
									}
									else if( maskMode == EMISSIVE_MASK_SPEC )
									{
										m = 0.2126f * spec.x + 0.7152f * spec.y + 0.0722f * spec.z;
									}
									c *= ( 1.0f + ( m - 1.0f ) * maskStrength );
								}
								triSum += c;
							}
							for( int col = 0; col < subN - 1 - row; col++ )
							{
								const float b1 = ( ( float )col + ( 2.0f / 3.0f ) ) * invSubN;
								const float b2 = ( ( float )row + ( 2.0f / 3.0f ) ) * invSubN;
								const float b0 = 1.0f - b1 - b2;
								float u = ct.uv0.x * b0 + ct.uv1.x * b1 + ct.uv2.x * b2;
								float v = ct.uv0.y * b0 + ct.uv1.y * b1 + ct.uv2.y * b2;
								if( hasTexMatrix )
								{
									const float tu = u * texMatrix[0] + v * texMatrix[4] + texMatrix[12];
									const float tv = u * texMatrix[1] + v * texMatrix[5] + texMatrix[13];
									u = tu;
									v = tv;
								}
								idVec3 c = baseMip.valid ? R_SampleDecodedMipBilinear( baseMip, u, v ) : idVec3( 1.0f, 1.0f, 1.0f );
								if( maskMip != NULL )
								{
									const idVec3 spec = R_SampleDecodedMipBilinear( *maskMip, u, v );
									float m = 1.0f;
									if( maskMode == EMISSIVE_MASK_GLOSS )
									{
										m = 1.0f - spec.x;
									}
									else if( maskMode == EMISSIVE_MASK_ROUGH )
									{
										m = spec.x;
									}
									else if( maskMode == EMISSIVE_MASK_SPEC )
									{
										m = 0.2126f * spec.x + 0.7152f * spec.y + 0.0722f * spec.z;
									}
									c *= ( 1.0f + ( m - 1.0f ) * maskStrength );
								}
								triSum += c;
							}
						}
						sumRGB += triSum * ( ct.area / ( float )totalSamples );
					}

					const idVec3 baseLinearRGB = sumRGB * ( 1.0f / totalArea );
					if( Max( baseLinearRGB.x, Max( baseLinearRGB.y, baseLinearRGB.z ) ) < 1e-4f )
					{
						continue;
					}

					emissiveProxyLight_t candidate;
					candidate.lightHandle = -1;
					candidate.areaNum = areaNum;
					candidate.emissivePanelId = panelId;
					candidate.shader = shader;
					candidate.bulbOrigin = bulbOrigin;
					candidate.normal = normal;
					R_BuildEmissiveProxyBasis( normal, candidate.axis );
					candidate.area = projectedArea;
					candidate.diskRadius = idMath::Sqrt( projectedArea * ( 1.0f / idMath::PI ) );
					candidate.baseLinearRGB = baseLinearRGB;
					candidate.materialIsConstant = materialIsConstant;

					// Immutable reference cutoff range (F1 P0-3, F1 P0-5): derived strictly from geometry + reference radiance
					const idVec3 refL = R_EvaluateEmissiveProxyRadianceInternal( this, candidate, NULL, false, true, true );
					const float peakRefL = Max( refL.x, Max( refL.y, refL.z ) );
					if( peakRefL <= 1e-4f )
					{
						continue;
					}
					candidate.range = idMath::ClampFloat( 64.0f, 768.0f,
														  candidate.diskRadius * idMath::Sqrt( Max( peakRefL / 0.005f - 1.0f, 1.0f ) ) );

					const idVec3 liveL = active ? R_EvaluateEmissiveProxyRadianceInternal( this, candidate, NULL, false, false, false ) : vec3_zero;
					const idVec3 uploadRGB = active ? ( liveL * ( 1.0f / lightScale ) ) : vec3_zero;
					candidate.lastUploadedRGB = uploadRGB;

					renderLight_t rl;
					memset( &rl, 0, sizeof( rl ) );
					rl.axis = candidate.axis;
					rl.origin = candidate.bulbOrigin;
					rl.pointLight = false;	// EM_SPOT is a 1-face spot emitter, not a 6-face point light
					rl.parallel = false;
					rl.noShadows = false;
					rl.forceShadows = false;
					rl.noSpecular = false;
					rl.noSpecularDiffuseOnly = !allowSpecular;
					rl.volumetricMode = allowVolumetric ? ( byte )LIGHT_VOLUMETRIC_AUTO : ( byte )LIGHT_VOLUMETRIC_NEVER;
					rl.noGlow = true;
					rl.lampRadius = candidate.diskRadius;
					rl.shadowSoftness = shadowSoftness;
					rl.lightRadius.Set( candidate.range, candidate.range, candidate.range );
					rl.lightCenter.Zero();
					rl.shader = defaultLightShader;
					rl.shaderParms[0] = uploadRGB.x;
					rl.shaderParms[1] = uploadRGB.y;
					rl.shaderParms[2] = uploadRGB.z;
					rl.shaderParms[3] = 1.0f;
					rl.maxVisDist = maxVisDist;
					rl.minVisPixels = 8.0f;

					rl.emitter.enabled = true;
					rl.emitter.shape = EM_SPOT;	// renderLight_t stays EM_SPOT; R_AddSingleLight / R_BakeViewLight pack EM_SPOT_PANEL
					rl.emitter.falloff = EMF_INVSQUARE_CLAMPED;
					rl.emitter.pattern = EMP_NONE;
					rl.emitter.effect = EME_NONE;
					rl.emitter.size = candidate.diskRadius;
					rl.emitter.start = 0.0f;
					rl.emitter.coneH = coneDeg;
					rl.emitter.coneV = coneDeg;
					rl.emitter.tanHalfH = tanHalf;
					rl.emitter.tanHalfV = tanHalf;
					rl.emitter.penumbra = 0.35f;
					rl.emitter.squareness = 2.0f;
					rl.emitter.energyClamp = true;
					rl.emitter.textureMode = EMT_OWN;

					// Defer AddLightDef until majority surface coverage check passes for this (areaNum, group)
					pendingEmissiveProxy_t& pending = pendingProxies.Alloc();
					pending.proxy = candidate;
					pending.rl = rl;
					for( int ci = 0; ci < clusterTris.Num(); ci++ )
					{
						const emissiveClusterTri_t& ct = tris[clusterTris[ci]];
						pending.groupSurfIndices.AddUnique( ct.groupSurfIdx );
						surfCoveredArea[ct.groupSurfIdx] += ct.area * Max( 0.0f, ct.normal * normal );
					}
				}
			}

			// Majority surface coverage guard (REF-1 / R1 P1-4): a surface qualifies iff >= 50% of its area
			// is covered by valid projected proxy clusters. Only commit proxies covering at least one qualified surface.
			idList<byte, TAG_TEMP> surfQualified;
			surfQualified.SetNum( numGroupSurfs );
			for( int si = 0; si < numGroupSurfs; si++ )
			{
				surfQualified[si] = ( surfTotalArea[si] > 0.0f && surfCoveredArea[si] >= 0.5f * surfTotalArea[si] ) ? 1 : 0;
			}

			for( int pi = 0; pi < pendingProxies.Num(); pi++ )
			{
				pendingEmissiveProxy_t& pending = pendingProxies[pi];
				bool anyQualified = false;
				for( int gi = 0; gi < pending.groupSurfIndices.Num(); gi++ )
				{
					if( surfQualified[pending.groupSurfIndices[gi]] != 0 )
					{
						anyQualified = true;
						break;
					}
				}
				if( !anyQualified )
				{
					continue;
				}

				const qhandle_t handle = AddLightDef( &pending.rl );
				if( handle < 0 || handle >= lightDefs.Num() || lightDefs[handle] == NULL )
				{
					continue;
				}
				pending.proxy.lightHandle = handle;

				const int proxyIdx = emissiveProxyLights.Num();
				emissiveProxyLights.Append( pending.proxy );
				emissiveProxyLight_t& storedProxy = emissiveProxyLights[proxyIdx];
				storedProxy.surfaceNums.Clear();

				for( int gi = 0; gi < pending.groupSurfIndices.Num(); gi++ )
				{
					const int si = pending.groupSurfIndices[gi];
					if( surfQualified[si] != 0 )
					{
						const int sNum = groups[g].surfaceNums[si];
						storedProxy.surfaceNums.AddUnique( sNum );
						if( sNum >= 0 && sNum < areaSurfaceHasEmissiveProxy[areaNum].Num() )
						{
							areaSurfaceHasEmissiveProxy[areaNum][sNum] = 1;
						}
					}
				}

				if( handle >= lightHandleIsEmissiveProxy.Num() )
				{
					const int oldNum = lightHandleIsEmissiveProxy.Num();
					lightHandleIsEmissiveProxy.SetNum( handle + 1 );
					memset( lightHandleIsEmissiveProxy.Ptr() + oldNum, 0, ( size_t )( handle + 1 - oldNum ) );
				}
				lightHandleIsEmissiveProxy[handle] = 1;

				if( handle >= lightHandleToEmissiveProxy.Num() )
				{
					const int oldNum = lightHandleToEmissiveProxy.Num();
					lightHandleToEmissiveProxy.SetNum( handle + 1 );
					for( int k = oldNum; k <= handle; k++ )
					{
						lightHandleToEmissiveProxy[k] = -1;
					}
				}
				lightHandleToEmissiveProxy[handle] = proxyIdx;
			}
		}
	}
}

/*
=========================
idRenderWorldLocal::FlushPendingEmissiveProxyWork

Main-thread-only executor for deferred emissive proxy rebuilds (4-frame debounced unless immediate)
and deferred proxy static interaction builds (when r_emissiveLights toggles from inactive to active).
=========================
*/
void idRenderWorldLocal::FlushPendingEmissiveProxyWork( bool immediate )
{
	if( !idLib::IsMainThread() || !tr.IsInitialized() || deviceManager == NULL || deviceManager->GetDevice() == NULL )
	{
		return;
	}

	if( immediate && numPortalAreas > 0 )
	{
		const float wantMinArea = Max( 1.0f, r_emissiveLightMinArea.GetFloat() );
		const float wantMaxSpan = Max( 16.0f, r_emissiveLightMaxClusterSpan.GetFloat() );
		const float wantCone = idMath::ClampFloat( 30.0f, 170.0f, r_emissiveLightCone.GetFloat() );
		if( !emissiveProxyLightsBuilt
			|| wantMinArea != emissiveProxyCachedMinArea
			|| wantMaxSpan != emissiveProxyCachedMaxSpan
			|| wantCone != emissiveProxyCachedCone
			|| c_materialFrees != emissiveProxyCachedMaterialFrees )
		{
			emissiveProxyRebuildPendingFrames = 1;
		}
		else if( AreEmissiveProxiesActive() && !emissiveProxyInteractionsBuilt && emissiveProxyLights.Num() > 0 )
		{
			emissiveProxyInteractBuildPending = true;
		}
	}

	if( emissiveProxyRebuildPendingFrames > 0 )
	{
		if( !immediate && --emissiveProxyRebuildPendingFrames > 0 )
		{
			return;
		}
		emissiveProxyRebuildPendingFrames = 0;
		emissiveProxyInteractBuildPending = false;

		BuildEmissiveProxyLights();
		shadowCacheWorldSerial++;

		const bool active = AreEmissiveProxiesActive();
		if( active && ( generateAllInteractionsCalled || interactionTable != NULL || interactionIndex != NULL ) )
		{
			viewDef_t* previousView = tr.viewDef;
			tr.viewDef = NULL;
			vertexCache.BeginStaticSlice();
			nvrhi::CommandListParameters parameters;
			parameters.enableImmediateExecution = false;
			nvrhi::CommandListHandle cmd = deviceManager->GetDevice()->createCommandList( parameters );
			const bool needFullTable = ( lightDefs.Num() > interactionTableHeight || interactionIndex != NULL );
			if( needFullTable )
			{
				BeginInteractionTable();
				for( int i = 0; i < lightDefs.Num(); i++ )
				{
					if( lightDefs[i] != NULL )
					{
						lightDefs[i]->transitionInteractionPending = false;
					}
				}
			}
			cmd->open();
			if( needFullTable )
			{
				for( int i = 0; i < lightDefs.Num(); i++ )
				{
					GenerateInteractionsForLight( i, cmd, false );
				}
			}
			else
			{
				for( int i = 0; i < emissiveProxyLights.Num(); i++ )
				{
					GenerateInteractionsForLight( emissiveProxyLights[i].lightHandle, cmd, false );
				}
			}
			cmd->close();
			deviceManager->GetDevice()->executeCommandList( cmd );
			vertexCache.EndStaticSlice();
			if( needFullTable )
			{
				lazyInteractionCursor = lazyInteractionLights.Num();
				generateAllInteractionsCalled = true;
			}
			tr.viewDef = previousView;
			emissiveProxyInteractionsBuilt = true;
		}
		else
		{
			emissiveProxyInteractionsBuilt = ( emissiveProxyLights.Num() == 0 );
		}
		emissiveProxyLastUpdateFrame = -1;
		emissiveProxyCachedActive = !active;
		return;
	}

	if( emissiveProxyInteractBuildPending )
	{
		emissiveProxyInteractBuildPending = false;
		if( AreEmissiveProxiesActive() && !emissiveProxyInteractionsBuilt && emissiveProxyLights.Num() > 0 )
		{
			if( interactionTable != NULL || interactionIndex != NULL )
			{
				viewDef_t* previousView = tr.viewDef;
				tr.viewDef = NULL;
				vertexCache.BeginStaticSlice();
				nvrhi::CommandListParameters parameters;
				parameters.enableImmediateExecution = false;
				nvrhi::CommandListHandle cmd = deviceManager->GetDevice()->createCommandList( parameters );
				const bool needFullTable = ( lightDefs.Num() > interactionTableHeight || interactionIndex != NULL );
				if( needFullTable )
				{
					BeginInteractionTable();
					for( int i = 0; i < lightDefs.Num(); i++ )
					{
						if( lightDefs[i] != NULL )
						{
							lightDefs[i]->transitionInteractionPending = false;
						}
					}
				}
				cmd->open();
				if( needFullTable )
				{
					for( int i = 0; i < lightDefs.Num(); i++ )
					{
						GenerateInteractionsForLight( i, cmd, false );
					}
				}
				else
				{
					for( int i = 0; i < emissiveProxyLights.Num(); i++ )
					{
						GenerateInteractionsForLight( emissiveProxyLights[i].lightHandle, cmd, false );
					}
				}
				cmd->close();
				deviceManager->GetDevice()->executeCommandList( cmd );
				vertexCache.EndStaticSlice();
				if( needFullTable )
				{
					lazyInteractionCursor = lazyInteractionLights.Num();
					generateAllInteractionsCalled = true;
				}
				tr.viewDef = previousView;
			}
			emissiveProxyInteractionsBuilt = true;
			emissiveProxyLastUpdateFrame = -1;
			emissiveProxyCachedActive = false;
		}
	}
}

/*
=========================
idRenderWorldLocal::UpdateEmissiveProxyLights
=========================
*/
void idRenderWorldLocal::UpdateEmissiveProxyLights( const viewDef_t* viewDef, const renderView_t* fallbackView )
{
	if( numPortalAreas <= 0 )
	{
		return;
	}

	const float wantMinArea = Max( 1.0f, r_emissiveLightMinArea.GetFloat() );
	const float wantMaxSpan = Max( 16.0f, r_emissiveLightMaxClusterSpan.GetFloat() );
	const float wantCone = idMath::ClampFloat( 30.0f, 170.0f, r_emissiveLightCone.GetFloat() );

	const bool structuralChanged = !emissiveProxyLightsBuilt
		|| wantMinArea != emissiveProxyCachedMinArea
		|| wantMaxSpan != emissiveProxyCachedMaxSpan
		|| wantCone != emissiveProxyCachedCone
		|| c_materialFrees != emissiveProxyCachedMaterialFrees;

	if( structuralChanged )
	{
		if( !emissiveProxyLightsBuilt && idLib::IsMainThread() )
		{
			BuildEmissiveProxyLights();
			emissiveProxyLastUpdateFrame = tr.frameCount;
			return;
		}
		if( emissiveProxyRebuildPendingFrames <= 0 )
		{
			emissiveProxyRebuildPendingFrames = 4;
		}
		return;
	}

	if( emissiveProxyLights.Num() == 0 )
	{
		return;
	}

	const int wantMode = r_emissiveLights.GetInteger();
	const bool active = AreEmissiveProxiesActive();
	if( active && !emissiveProxyInteractionsBuilt && emissiveProxyLights.Num() > 0 )
	{
		emissiveProxyInteractBuildPending = true;
	}

	bool isBake = false;
	if( viewDef != NULL )
	{
		for( const viewDef_t* v = viewDef; v != NULL; v = v->superView )
		{
			if( ( v->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
			{
				isBake = true;
				break;
			}
		}
	}
	else if( fallbackView != NULL )
	{
		isBake = ( ( fallbackView->rdflags & RDF_IRRADIANCE ) != 0 );
	}

	const float wantScale = r_emissiveScale.GetFloat();
	const float wantLightScale = Max( R_LightScaleForView( viewDef ), 1e-4f );
	const float wantShadowSoftness = idMath::ClampFloat( 0.4f, 4.0f, r_emissiveLightShadowSoftness.GetFloat() );
	const bool wantSpecular = r_emissiveLightSpecular.GetBool();
	const float wantMaxDist = Max( 64.0f, r_emissiveLightMaxDist.GetFloat() );
	const bool wantVolumetric = r_emissiveLightsVolumetric.GetBool();

	const bool flagsChanged = ( wantShadowSoftness != emissiveProxyCachedShadowSoftness )
		|| ( wantSpecular != emissiveProxyCachedSpecular )
		|| ( wantMaxDist != emissiveProxyCachedMaxDist )
		|| ( wantVolumetric != emissiveProxyCachedVolumetric );

	const bool globalChanged = flagsChanged
		|| ( wantMode != emissiveProxyCachedMode )
		|| ( active != emissiveProxyCachedActive )
		|| ( isBake != emissiveProxyCachedIsBake )
		|| ( wantScale != emissiveProxyCachedScale )
		|| ( wantLightScale != emissiveProxyCachedLightScale )
		|| ( emissivePanelDialSerial != emissiveProxyCachedPanelSerial );

	if( !globalChanged )
	{
		if( !active )
		{
			return;
		}
		if( tr.frameCount == emissiveProxyLastUpdateFrame )
		{
			return;
		}
	}

	emissiveProxyCachedMode = wantMode;
	emissiveProxyCachedActive = active;
	emissiveProxyCachedIsBake = isBake;
	emissiveProxyCachedScale = wantScale;
	emissiveProxyCachedLightScale = wantLightScale;
	emissiveProxyCachedShadowSoftness = wantShadowSoftness;
	emissiveProxyCachedSpecular = wantSpecular;
	emissiveProxyCachedMaxDist = wantMaxDist;
	emissiveProxyCachedVolumetric = wantVolumetric;
	emissiveProxyCachedPanelSerial = emissivePanelDialSerial;
	emissiveProxyLastUpdateFrame = tr.frameCount;

	const renderView_t* evalView = ( viewDef != NULL ) ? &viewDef->renderView : fallbackView;
	const float invLightScale = 1.0f / wantLightScale;

	for( int i = 0; i < emissiveProxyLights.Num(); i++ )
	{
		emissiveProxyLight_t& proxy = emissiveProxyLights[i];
		if( !globalChanged && proxy.materialIsConstant )
		{
			continue;
		}
		if( proxy.lightHandle < 0 || proxy.lightHandle >= lightDefs.Num() )
		{
			continue;
		}
		idRenderLightLocal* light = lightDefs[proxy.lightHandle];
		if( light == NULL )
		{
			continue;
		}

		idVec3 newRGB( 0.0f, 0.0f, 0.0f );
		if( active )
		{
			const idVec3 liveL = EvaluateEmissiveProxyRadiance( proxy, evalView, isBake, false );
			newRGB = liveL * invLightScale;
		}

		const bool wasZero = ( proxy.lastUploadedRGB.x == 0.0f && proxy.lastUploadedRGB.y == 0.0f && proxy.lastUploadedRGB.z == 0.0f );
		const bool isZero = ( newRGB.x == 0.0f && newRGB.y == 0.0f && newRGB.z == 0.0f );
		const bool rgbChanged = ( wasZero != isZero )
			|| ( idMath::Fabs( newRGB.x - proxy.lastUploadedRGB.x ) > 1e-6f )
			|| ( idMath::Fabs( newRGB.y - proxy.lastUploadedRGB.y ) > 1e-6f )
			|| ( idMath::Fabs( newRGB.z - proxy.lastUploadedRGB.z ) > 1e-6f );

		if( !rgbChanged && !flagsChanged )
		{
			continue;
		}

		// Color/flag-only UpdateLightDef (justUpdate = true): never invalidates cached shadows or static interactions
		renderLight_t rl = light->parms;
		rl.shader = light->lightShader;
		rl.shaderParms[0] = newRGB.x;
		rl.shaderParms[1] = newRGB.y;
		rl.shaderParms[2] = newRGB.z;
		rl.noSpecularDiffuseOnly = !wantSpecular;
		rl.volumetricMode = wantVolumetric ? ( byte )LIGHT_VOLUMETRIC_AUTO : ( byte )LIGHT_VOLUMETRIC_NEVER;
		rl.shadowSoftness = wantShadowSoftness;
		rl.maxVisDist = wantMaxDist;

		UpdateLightDef( proxy.lightHandle, &rl );
		proxy.lastUploadedRGB = newRGB;
	}
}
