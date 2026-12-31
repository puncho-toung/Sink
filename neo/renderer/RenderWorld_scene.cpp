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

#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;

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

