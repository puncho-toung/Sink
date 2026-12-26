/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2022 Robert Beckebans
Copyright (C) 2016-2017 Dustin Land
Copyright (C) 2022 Stephen Pridham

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

#include "../RenderCommon.h"
#include "../RenderBackend.h"
#include "../Passes/VolumetricFogPass_cb.h"		// X0: froxelFogParms_t for the parms buffer
#include "../../framework/Common_local.h"
#include "imgui.h"
#include "../ImmediateMode.h"
#include "../ColorLut.h"
#include "../Passes/LightFroxelPass.h"			// TRACK L ( WP-L1 )
#include "../Passes/PprPass.h"				// WP-PPR0..2 ( Wave 3C )
#include "../Passes/AvboitPass.h"			// WP-R8 ( Wave 4D )
#include "../Passes/SsrRtPass.h"			// WP-RTSSR

#include "nvrhi/utils.h"
#include <sys/DeviceManager.h>
#include "RenderBackend_NVRHI_local.h"

extern idCVar r_graphicsAPI;
void R_HDRShotRequest( bool want );		// TRACK J ( WP-J35 ): RenderBackend.cpp

idCVar r_drawFlickerBox( "r_drawFlickerBox", "0", CVAR_RENDERER | CVAR_BOOL, "visual test for dropping frames" );
idCVar stereoRender_warp( "stereoRender_warp", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "use the optical warping renderprog instead of stereoDeGhost" );
idCVar stereoRender_warpStrength( "stereoRender_warpStrength", "1.45", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "amount of pre-distortion" );

idCVar stereoRender_warpCenterX( "stereoRender_warpCenterX", "0.5", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE, "center for left eye, right eye will be 1.0 - this" );
idCVar stereoRender_warpCenterY( "stereoRender_warpCenterY", "0.5", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE, "center for both eyes" );
idCVar stereoRender_warpParmZ( "stereoRender_warpParmZ", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE, "development parm" );
idCVar stereoRender_warpParmW( "stereoRender_warpParmW", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE, "development parm" );
idCVar stereoRender_warpTargetFraction( "stereoRender_warpTargetFraction", "1.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE, "fraction of half-width the through-lens view covers" );

idCVar r_showSwapBuffers( "r_showSwapBuffers", "0", CVAR_BOOL, "Show timings from GL_BlockingSwapBuffers" );
idCVar r_syncEveryFrame( "r_syncEveryFrame", "1", CVAR_BOOL, "Don't let the GPU buffer execution past swapbuffers" );

idCVar r_vkUploadBufferSizeMB( "r_vkUploadBufferSizeMB", "64", CVAR_INTEGER | CVAR_INIT | CVAR_NEW, "Size of gpu upload buffer in MB (Vulkan; on D3D12 the model manager's command list, 2R R3.3)" );


constexpr std::size_t MAX_IMAGE_PARMS = 20;

class NvrhiContext
{
public:
	int										currentImageParm = 0;
	idArray< idImage*, MAX_IMAGE_PARMS >	imageParms;
	idScreenRect							scissor;		// set by GL_Scissor

	void		operator=( NvrhiContext& other );
	bool		operator==( NvrhiContext& other ) const;
	bool		operator!=( NvrhiContext& other ) const;
	uint32_t	DiffImageMask( const NvrhiContext& other ) const;
};

/*
==================
NvrhiContext::operator=
==================
*/
void NvrhiContext::operator=( NvrhiContext& other )
{
	currentImageParm = other.currentImageParm;
	for( int i = 0; i < imageParms.Num(); i++ )
	{
		imageParms[i] = other.imageParms[i];
	}

	scissor = other.scissor;
}

/*
==================
NvrhiContext::DiffImageMask
==================
*/
uint32_t NvrhiContext::DiffImageMask( const NvrhiContext& other ) const
{
	if( this == &other )
	{
		return 0u;
	}

	uint32_t mask = 0u;
	for( int i = 0; i < imageParms.Num(); i++ )
	{
		if( imageParms[i] != other.imageParms[i] )
		{
			mask |= ( 1u << i );
		}
	}

	return mask;
}

/*
==================
NvrhiContext::operator==
==================
*/
bool NvrhiContext::operator==( NvrhiContext& other ) const
{
	// WP-RR7 (R-13): compare bound image pointers only; currentImageParm is cursor state
	// and scissor is already tracked dynamically via stateScissor.
	return DiffImageMask( other ) == 0u;
}

/*
==================
NvrhiContext::operator!=
==================
*/
bool NvrhiContext::operator!=( NvrhiContext& other ) const
{
	return !( *this == other );
}

static NvrhiContext context;
static NvrhiContext prevContext;

// ---- TRACK J ( WP-J32 ): an image about to be purged or deleted leaves the units it may still be bound to: the draw
// state's take _currentRender ( every unit holds a live image, which GetCurrentBindingLayout reads ), the state before
// takes none, so the next draw makes its binding set again ----
void R_ForgetBoundImage( idImage* image )
{
	for( int i = 0; i < context.imageParms.Num(); i++ )
	{
		if( context.imageParms[i] == image )
		{
			context.imageParms[i] = globalImages->currentRenderImage;
		}
		if( prevContext.imageParms[i] == image )
		{
			prevContext.imageParms[i] = NULL;
		}
	}
}
// ---- END TRACK J ----


/*
==================
idRenderBackend::Init

This function is responsible for initializing a valid DX12/Vulkan subsystem
for rendering.  This is done by calling the system specific GLimp_Init/VKimp_Init,
which gives us a working subsystem, then setting all necessary renderer
state, including images, vertex programs, and display lists.

Changes to the vertex cache size or smp state require a vid_restart.

If R_IsInitialized() is false, no rendering can take place, but
all renderSystem functions will still operate properly, notably the material
and model information functions.
==================
*/
void idRenderBackend::Init()
{
	common->Printf( "----- idRenderBackend::Init -----\n" );

	if( tr.IsInitialized() )
	{
		common->FatalError( "idRenderBackend::Init called while active" );
	}

	// SRS - create deviceManager here to prevent allocation loop via R_SetNewMode( true )
	nvrhi::GraphicsAPI api = nvrhi::GraphicsAPI::VULKAN;
	if( !idStr::Icmp( r_graphicsAPI.GetString(), "vulkan" ) )
	{
		api = nvrhi::GraphicsAPI::VULKAN;
	}
	else if( !idStr::Icmp( r_graphicsAPI.GetString(), "dx12" ) )
	{
		api = nvrhi::GraphicsAPI::D3D12;
	}
	deviceManager = DeviceManager::Create( api );

	// DG: make sure SDL has setup video so getting supported modes in R_SetNewMode() works
#if defined( VULKAN_USE_PLATFORM_SDL )
	VKimp_PreInit();
#else
	GLimp_PreInit();
#endif
	// DG end

	R_SetNewMode( true );

	// input and sound systems need to be tied to the new window
	if( deviceManager == nullptr || !deviceManager->IsHeadless() )
	{
		Sys_InitInput();
	}

	// clear NVRHI context
	context.currentImageParm = 0;
	context.imageParms.Zero();

	// Need to reinitialize this pass once this image is resized.
	renderProgManager.Init( deviceManager->GetDevice() );
	renderLog.Init();

	bindingCache.Init( deviceManager->GetDevice() );
	samplerCache.Init( deviceManager->GetDevice() );
	pipelineCache.Init( deviceManager->GetDevice() );
	commonPasses.Init( deviceManager->GetDevice() );
	preSkinManager.Init( deviceManager->GetDevice() );
	hiZGenPass = nullptr;
	gtaoPass = nullptr;		// GTAO ( 2026-12-03 )
	aoDumpStaging = nullptr;
	aoDumpFrame = -1;
	volumetricFogPass = nullptr;
	lightFroxelPass = nullptr;	// TRACK L ( WP-L1 )
	lightFroxelRows = nullptr;
	lightFroxelAtlas = nullptr;
	currentInteractionLightFroxelRow = 0;
	worldSplatAtlasTex = nullptr;
	worldSplatTileTableBuf = nullptr;
	worldSplatActiveView = false;
	bloomPass = nullptr;		// TRACK G: the bloom pass; GL_StartFrame makes it while r_bloom is on
	supersamplePass = nullptr;	// TRACK J ( WP-J32 ): GL_StartFrame makes it while the images are above the window's size
	ssrRtPass = nullptr;
	ssrRtDebugOverlay = false;
	// ---- TRACK J ( WP-J17 ) ----
	MsaaClearCaches();
	ObjMvClearCaches();
	currentDepthInstanceBuffer = nullptr;
	depthInstanceFrameSlot = 0;
	depthInstanceFrameOffset = 0u;
	lastWindSwayActive = false;
	msaaLastSamples = 1;
	msaaLastSeeded = false;
	msaaLastDepthResolved = false;
	msaaSubviewDrew = false;
	msaaSubviewRect.Clear();
	// ---- END TRACK J ----
	msaaDepthOnlyEligible = false;
	hdrDepthOnlyEligible = false;
	swapchainNeedsBlit = false;
	hiZCleared = false;
	hiZForceAllMips = false;
	shadowCacheDirectSampleView = false;
	shadowCacheAtlasViewTex = nullptr;
	shadowAtlasClearedTex = nullptr;

	// X0: the froxel fog parms - a volatile constant buffer, zeroed at the start of every 3D view ( D66 ).
	// Created here ( not in ClearCaches ): it does not depend on the render size, and the device and
	// commonPasses already exist at this point in Init. One write per 3D view per frame plus the fog view's
	// second write, so 256 versions is ample for the 3-frame ring.
	const int MAX_FROXEL_FOG_PARMS_VERSIONS = 256;

	nvrhi::BufferDesc fogParmsDesc;
	fogParmsDesc.byteSize = sizeof( froxelFogParms_t );
	fogParmsDesc.debugName = "FroxelFogParms";
	fogParmsDesc.isConstantBuffer = true;
	fogParmsDesc.isVolatile = true;
	fogParmsDesc.maxVersions = MAX_FROXEL_FOG_PARMS_VERSIONS;
	froxelFogParms = deviceManager->GetDevice()->createBuffer( fogParmsDesc );

	// ---- TRACK T ( WP-T1 ) ----
	// written once in every 3D view whose depth soft particles may read ( WriteSoftParticleViewParms ): the fog's count
	const int MAX_SOFT_PARTICLE_PARMS_VERSIONS = 256;
	nvrhi::BufferDesc softParmsDesc;
	softParmsDesc.byteSize = sizeof( softParticleParms_t );
	softParmsDesc.debugName = "SoftParticleParms";
	softParmsDesc.isConstantBuffer = true;
	softParmsDesc.isVolatile = true;
	softParmsDesc.maxVersions = MAX_SOFT_PARTICLE_PARMS_VERSIONS;
	softParticleParms = deviceManager->GetDevice()->createBuffer( softParmsDesc );
	// the constructor's zeroing does not survive a backend restart: Init runs again on a re-init
	softParticleDepthValid = false;
	alphaTestExtParmsDirty = false;
	// ---- END TRACK T ----
	// ---- WP-R6 / WP-DEC1 ( Wave 3A / H5 ) ----
	gtaoBentNormalForView = false;
	aoImageIsRgba8ForView = false;
	aoDumpIsRGBA8 = false;
	decalNormalsScratch = nullptr;
	// ---- END WP-R6 / WP-DEC1 ----
	// ---- WP-R7 ( Wave 3B ) ----
	brdfConeLut.Reset();
	brdfConeLutTried = false;
	// ---- END WP-R7 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) ----
	sssProfilesBuffer.Reset();
	// ---- WP-J15 & WP-J25 ( Wave 4C ) ----
	frostPass = nullptr;
	refractSceneTex = nullptr;
	refractFrostTex = nullptr;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	heroMirrorUsedThisFrame = false;
	heroMirrorIdleFrames = -1;
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-R8 ( Wave 4D ) ----
	avboitPass = nullptr;
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();
	// ---- END WP-R8 ----
	// ---- WP-SPRITE-FX ( Stage 4 ) ----
	fxVolumePass = nullptr;
	// ---- END WP-SPRITE-FX ----
	// ---- GX6 ----
	fractalMaterialPass = nullptr;
	// ---- END GX6 ----
	// ---- GX1 ----
	clothPass = nullptr;
	// ---- END GX1 ----
	sssDummyBuffer.Reset();
	sssViewMaterials.Clear();
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-RR10 ----
	entityWoundsBuffer.Reset();
	entityWoundsDummyBuffer.Reset();
	entityWoundsBufferCap = 0;
	// ---- END WP-RR10 ----
	// ---- WP-PPR0..2 ( Wave 3C ) ----
	pprOpaqueView = false;
	pprWantPrevColor = false;
	pprFallbackWantPrevFrames = 0;
	ssrLastMainTrFrame = -1;
	pprTranslucentView = false;
	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	// ---- END WP-PPR0..2 ----

	// Maximum resolution of one tile within tiled shadow map. Resolution must be power of two and
	// square, since quad-tree for managing tiles will not work correctly otherwise. Furthermore
	// resolution must be at least 16.
	const int MAX_TILE_RES = shadowMapResolutions[ 0 ];

	// Specifies how many levels the quad-tree for managing tiles within tiled shadow map should
	// have. The higher the value, the smaller the resolution of the smallest used tile will be.
	// In the current configuration of 8192 resolution and 8 levels, the smallest tile will have
	// a resolution of 64. 16 is the smallest allowed value for the min tile resolution.
	const int NUM_QUAD_TREE_LEVELS = 8;

	tileMap.Init( r_shadowMapAtlasSize.GetInteger(), MAX_TILE_RES, NUM_QUAD_TREE_LEVELS );

	tr.SetInitialized();

	if( !commandList )
	{
		nvrhi::CommandListParameters params = {};
		if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
		{
			// SRS - set upload buffer size to avoid Vulkan staging buffer fragmentation
			size_t maxBufferSize = ( size_t )( r_vkUploadBufferSizeMB.GetInteger() * 1024 * 1024 );
			params.setUploadChunkSize( maxBufferSize );
		}
		commandList = deviceManager->GetDevice()->createCommandList( params );
	}

	// allocate the vertex array range or vertex objects and eagerly populate dummy SSBOs outside any render pass
	commandList->open();
	vertexCache.Init( glConfig.uniformBufferOffsetAlignment, commandList );
	{
		nvrhi::BufferDesc sssDesc;
		sssDesc.byteSize = sizeof( sssProfile_t );
		sssDesc.structStride = sizeof( sssProfile_t );
		sssDesc.debugName = "SssDummyProfile";
		sssDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		sssDesc.keepInitialState = true;
		sssDummyBuffer = deviceManager->GetDevice()->createBuffer( sssDesc );
		sssProfile_t zeroProf;
		memset( &zeroProf, 0, sizeof( zeroProf ) );
		commandList->writeBuffer( sssDummyBuffer, &zeroProf, sizeof( zeroProf ) );
	}
	{
		nvrhi::BufferDesc woundDesc;
		woundDesc.byteSize = sizeof( gpuWoundRecord_t );
		woundDesc.structStride = sizeof( gpuWoundRecord_t );
		woundDesc.debugName = "EntityWoundsDummy";
		woundDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		woundDesc.keepInitialState = true;
		entityWoundsDummyBuffer = deviceManager->GetDevice()->createBuffer( woundDesc );
		const gpuWoundRecord_t inactive = R_MakeInactiveWoundRecord();
		commandList->writeBuffer( entityWoundsDummyBuffer, &inactive, sizeof( inactive ) );
	}
	commandList->close();
	deviceManager->GetDevice()->executeCommandList( commandList );

	fhImmediateMode::Init( commandList );

	// allocate the frame data, which may be more if smp is enabled
	R_InitFrameData();

	// TODO REMOVE: reset our gamma
	R_SetColorMappings();

	slopeScaleBias = 0.f;
	depthBias = 0.f;

	currentBindingSets.SetNum( currentBindingSets.Max() );
	pendingBindingSetDescs.SetNum( pendingBindingSetDescs.Max() );

	prevMVP[0] = renderMatrix_identity;
	prevMVP[1] = renderMatrix_identity;
	prevJitteredMVP[0] = renderMatrix_identity;
	prevJitteredMVP[1] = renderMatrix_identity;
	prevJitterShiftPx[0].Zero();
	prevJitterShiftPx[1].Zero();
	prevRenderOrigin[0].Zero();
	prevRenderOrigin[1].Zero();
	prevViewsValid = false;

	currentVertexBuffer = nullptr;
	currentIndexBuffer = nullptr;
	currentJointBuffer = nullptr;
	currentVertexOffset = 0;
	currentIndexOffset = 0;
	currentIndexFormat = nvrhi::Format::R16_UINT;
	currentJointOffset = 0;
	prevBindingLayoutType = -1;
	prevBindingLayoutCount = 0;
	memset( &lastPipelineKey, 0, sizeof( lastPipelineKey ) );
	lastPipelineKeyValid = false;

	deviceManager->GetDevice()->waitForIdle();
	deviceManager->GetDevice()->runGarbageCollection();
	{
		nvrhi::IDevice* dev = deviceManager->GetDevice();
		SsrRtPass::SetDeviceSupported( dev != nullptr && dev->getGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN &&
									   dev->queryFeatureSupport( nvrhi::Feature::RayQuery ) &&
									   dev->queryFeatureSupport( nvrhi::Feature::RayTracingAccelStruct ) );
	}
}

void idRenderBackend::Shutdown()
{
	// SRS - Clean up NVRHI resources before Sys_Quit(), otherwise non-zero exit code (destructors too late)

	pipelineCache.WriteList( true );

	// Clear all cached pipeline data
	backEnd.ClearCaches();
	idImage::ClearSubImageUploadCache();
	ReleaseDepthInstanceBuffers();
	depthInstanceStaging.Clear();
	depthInstBatches.Clear();
	depthInstMarked.Clear();
	depthInstHashHeads.Clear();
	depthInstNext.Clear();
	depthInstBucketCount.Clear();
	depthInstBucketRep.Clear();
	depthInstCandidates.Clear();
	for( int r = 0; r < 6; r++ )
	{
		shadowRectBuckets[r].Clear();
	}
	shadowAddBucket.Clear();
	if( ssrRtPass )
	{
		delete ssrRtPass;
		ssrRtPass = nullptr;
	}
	SsrRtPass::SetDeviceSupported( false );
	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		preSkinTimerQueries[s].Reset();
		preSkinTimerUsed[s] = false;
		preSkinTimerFrame[s] = -1000;
	}
	preSkinTimerSlot = 0;
	preSkinManager.Shutdown();
	pipelineCache.Shutdown();

	// ---- TRACK J ( WP-J29 ): the light sets' program, layout and buffer, before the device goes ( a static's destructor
	// after it crashed the engine's exit ) ----
	extern void R_LightSetsShutdown();
	R_LightSetsShutdown();
	// ---- END TRACK J ----

	// ---- TRACK K ( WP-K1 ): the colour LUT's strips and table ----
	colorLut.Shutdown();
	// ---- END TRACK K ----

	// Delete all renderpass resources
	commonPasses.Shutdown();

	// Delete current binding sets
	for( int i = 0; i < currentBindingSets.Num(); i++ )
	{
		currentBindingSets[i].Reset();
	}

	// X0: release the fog resources created in Init / GL_StartFrame ( ClearCaches leaves them alone )
	froxelFogParms.Reset();
	froxelDummyVolume.Reset();
	froxelVolume.Reset();
	froxelFogParmsWindow.Reset();		// TRACK J ( WP-J32 )
	lightFroxelDummyRows.Reset();		// TRACK L ( WP-L1 )
	lightFroxelDummyAtlas.Reset();
	lightFroxelRows = nullptr;
	lightFroxelAtlas = nullptr;
	currentInteractionLightFroxelRow = 0;
	// ---- WP-RR11 ----
	worldSplatDummyAtlas.Reset();
	worldSplatDummyTable.Reset();
	worldSplatAtlasTex = nullptr;
	worldSplatTileTableBuf = nullptr;
	worldSplatActiveView = false;
	// ---- END WP-RR11 ----

	// ---- TRACK T ( WP-T1 ) ----
	softParticleParms.Reset();
	// ---- END TRACK T ----
	// ---- WP-DEC1 ( Wave 3A / H5 ) ----
	decalNormalsScratch.Reset();
	// ---- END WP-DEC1 ----
	// ---- WP-R7 ( Wave 3B ) ----
	brdfConeLut.Reset();
	brdfConeLutTried = false;
	// ---- END WP-R7 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) ----
	sssProfilesBuffer.Reset();
	// ---- WP-J15 & WP-J25 ( Wave 4C ) ----
	if( frostPass )
	{
		delete frostPass;
		frostPass = nullptr;
	}
	refractSceneTex = nullptr;
	refractFrostTex = nullptr;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	heroMirrorUsedThisFrame = false;
	heroMirrorIdleFrames = -1;
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-R8 ( Wave 4D ) ----
	if( avboitPass )
	{
		delete avboitPass;
		avboitPass = nullptr;
	}
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();
	// ---- GX1: unregister pre-view callback and release gxHandles BEFORE R_GxResetAll() ----
	if( clothPass )
	{
		delete clothPass;
		clothPass = nullptr;
	}
	// ---- END GX1 ----
	R_GxResetAll();
	// ---- END WP-R8 ----
	// ---- WP-SPRITE-FX ( Stage 4 ) ----
	if( fxVolumePass )
	{
		delete fxVolumePass;
		fxVolumePass = nullptr;
	}
	// ---- END WP-SPRITE-FX ----
	// ---- GX6 ----
	if( fractalMaterialPass )
	{
		delete fractalMaterialPass;
		fractalMaterialPass = nullptr;
	}
	// ---- END GX6 ----
	sssDummyBuffer.Reset();
	sssViewMaterials.Clear();
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-RR10 ----
	entityWoundsBuffer.Reset();
	entityWoundsDummyBuffer.Reset();
	entityWoundsBufferCap = 0;
	// ---- END WP-RR10 ----
	// ---- WP-PPR0..2 ( Wave 3C ) ----
	pprOpaqueView = false;
	pprWantPrevColor = false;
	pprFallbackWantPrevFrames = 0;
	ssrLastMainTrFrame = -1;
	pprTranslucentView = false;
	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	// ---- END WP-PPR0..2 ----

	// ---- TRACK J ( WP-J35 ): screenshotHDR's texture, still held if an error left the command before it released it ----
	R_HDRShotRequest( false );
	// ---- END TRACK J ----

	// Unload shaders, delete binding layouts, and unmap memory
	renderProgManager.Shutdown();

	// Delete renderlog command buffer and timer query resources
	renderLog.Shutdown();

	// Delete command list
	commandList.Reset();

	// Delete immediate mode buffer objects
	fhImmediateMode::Shutdown();

#if defined( VULKAN_USE_PLATFORM_SDL )
	VKimp_Shutdown( true );		// SRS - shutdown SDL on quit
#else
	GLimp_Shutdown();
#endif

	// SRS - delete deviceManager instance on backend shutdown
	if( deviceManager )
	{
		delete deviceManager;
		deviceManager = NULL;
	}
}

/*
=============
idRenderBackend::ResolveDrawSurfBuffers
=============
*/
bool idRenderBackend::ResolveDrawSurfBuffers( const drawSurf_t* surf, nvrhi::IBuffer*& outVB, uint& outVOffset, nvrhi::IBuffer*& outIB, uint& outIOffset, nvrhi::Format& outIndexFormat ) const
{
	if( surf == nullptr )
	{
		return false;
	}

	if( surf->gxBufferHandle != 0 )
	{
		gxBufferBinding_t binding;
		if( !R_GxGetBuffer( surf->gxBufferHandle, binding ) || binding.vertexBuffer.Get() == nullptr || binding.indexBuffer.Get() == nullptr || binding.vertexStride != sizeof( idDrawVert ) )
		{
			static bool s_warnedInvalidGx = false;
			if( !s_warnedInvalidGx )
			{
				s_warnedInvalidGx = true;
				idLib::Warning( "idRenderBackend::ResolveDrawSurfBuffers: invalid gxBufferHandle %u", ( unsigned )surf->gxBufferHandle );
			}
			return false;
		}
		outVB = binding.vertexBuffer.Get();
		outVOffset = binding.vertexOffset;
		outIB = binding.indexBuffer.Get();
		outIOffset = binding.indexOffset;
		outIndexFormat = binding.index32Bit ? nvrhi::Format::R32_UINT : nvrhi::Format::R16_UINT;
		return true;
	}

	//
	// get vertex buffer
	//
	const vertCacheHandle_t vbHandle = surf->ambientCache;
	idVertexBuffer* vertexBuffer;
	uint vertOffset;	//puncho - static index (2R R3.1): bytes; decoded in the branch that knows the handle's kind (a constant shift)
	if( vertexCache.CacheIsStatic( vbHandle ) )
	{
		//puncho - static arena (P2b.1.8): stage 4 inherits this bind: no generation test here (the frontend's
		// CacheIsCurrent did, light tris excepted); P2b.4.11 adds it
		vertexBuffer = &vertexCache.staticData.vertexBuffer;
		vertOffset = static_cast<uint>( idVertexCache::CacheStaticOffsetBytes( vbHandle ) );
	}
	else
	{
		const uint64 frameNum = static_cast<uint64>( vbHandle >> VERTCACHE_FRAME_SHIFT ) & VERTCACHE_FRAME_MASK;
		if( frameNum != ( ( vertexCache.currentFrame - 1 ) & VERTCACHE_FRAME_MASK ) )
		{
			idLib::Warning( "RB_DrawElementsWithCounters, vertexBuffer == NULL" );
			return false;
		}
		vertexBuffer = &vertexCache.frameData[vertexCache.drawListNum].vertexBuffer;
		vertOffset = static_cast<uint>( idVertexCache::CacheFrameOffsetBytes( vbHandle ) );
	}

	//
	// get index buffer
	//
	const vertCacheHandle_t ibHandle = surf->indexCache;
	idIndexBuffer* indexBuffer;
	uint indexOffset;	//puncho - static index (2R R3.1): bytes; decoded in the branch that knows the handle's kind
	if( vertexCache.CacheIsStatic( ibHandle ) )
	{
		//puncho - static arena (P2b.1.8): stage 4 inherits this bind: no generation test here (the frontend's
		// CacheIsCurrent did, light tris excepted); P2b.4.11 adds it
		indexBuffer = &vertexCache.staticData.indexBuffer;
		indexOffset = static_cast<uint>( idVertexCache::CacheStaticOffsetBytes( ibHandle ) );
	}
	else
	{
		const uint64 frameNum = static_cast<uint64>( ibHandle >> VERTCACHE_FRAME_SHIFT ) & VERTCACHE_FRAME_MASK;
		if( frameNum != ( ( vertexCache.currentFrame - 1 ) & VERTCACHE_FRAME_MASK ) )
		{
			idLib::Warning( "RB_DrawElementsWithCounters, indexBuffer == NULL" );
			return false;
		}
		indexBuffer = &vertexCache.frameData[vertexCache.drawListNum].indexBuffer;
		indexOffset = static_cast<uint>( idVertexCache::CacheFrameOffsetBytes( ibHandle ) );
	}

	outVB = vertexBuffer->GetAPIObject();
	outVOffset = vertOffset;
	outIB = indexBuffer->GetAPIObject();
	outIOffset = indexOffset;
	outIndexFormat = nvrhi::Format::R16_UINT;
	return true;
}

/*
=============
idRenderBackend::ResolveJointBufferHandle
=============
*/
bool idRenderBackend::ResolveJointBufferHandle( vertCacheHandle_t jointHandle, nvrhi::IBuffer*& outBuffer, uint& outOffset ) const
{
	if( jointHandle == 0 )
	{
		return false;
	}

	const idUniformBuffer* jointBuffer = nullptr;
	uint offset = 0;
	if( vertexCache.CacheIsStatic( jointHandle ) )
	{
		jointBuffer = &vertexCache.staticData.jointBuffer;
		offset = static_cast<uint>( idVertexCache::CacheStaticOffsetBytes( jointHandle ) );
	}
	else
	{
		const uint64 frameNum = static_cast<uint64>( jointHandle >> VERTCACHE_FRAME_SHIFT ) & VERTCACHE_FRAME_MASK;
		if( frameNum != ( ( vertexCache.currentFrame - 1 ) & VERTCACHE_FRAME_MASK ) )
		{
			return false;
		}
		jointBuffer = &vertexCache.frameData[vertexCache.drawListNum].jointBuffer;
		offset = static_cast<uint>( idVertexCache::CacheFrameOffsetBytes( jointHandle ) );
	}

	outBuffer = jointBuffer->GetAPIObject();
	outOffset = offset;
	return ( outBuffer != nullptr ) && ( ( offset % sizeof( idVec4 ) ) == 0 );
}

/*
=============
idRenderBackend::EnsureDepthInstanceBuffer / ReleaseDepthInstanceBuffers / UploadDepthInstances

WP-RR9: per-frame NUM_FRAME_DATA-buffered GPU StructuredBuffer<depthInstance_t> ring (t11).
=============
*/
bool idRenderBackend::EnsureDepthInstanceBuffer()
{
	if( deviceManager == nullptr || deviceManager->GetDevice() == nullptr )
	{
		return false;
	}
	const int slot = depthInstanceFrameSlot % NUM_FRAME_DATA;
	if( !depthInstanceBuffers[slot] )
	{
		nvrhi::BufferDesc desc;
		desc.byteSize = ( uint64_t )MAX_DEPTH_INSTANCES * sizeof( depthInstance_t );
		desc.structStride = sizeof( depthInstance_t );
		desc.cpuAccess = nvrhi::CpuAccessMode::None;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.debugName = va( "DepthShadowInstances_%d", slot );
		depthInstanceBuffers[slot] = deviceManager->GetDevice()->createBuffer( desc );
	}
	currentDepthInstanceBuffer = depthInstanceBuffers[slot].Get();
	return ( currentDepthInstanceBuffer != nullptr );
}

void idRenderBackend::ReleaseDepthInstanceBuffers()
{
	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		if( depthInstanceBuffers[i] )
		{
			EraseBindingCacheReferencing( depthInstanceBuffers[i] );
			depthInstanceBuffers[i].Reset();
		}
	}
	currentDepthInstanceBuffer = nullptr;
	depthInstanceFrameOffset = 0u;
}

void idRenderBackend::UploadDepthInstances( uint32_t baseInstance, const depthInstance_t* data, uint32_t count )
{
	if( count == 0u || data == nullptr || baseInstance > MAX_DEPTH_INSTANCES || count > MAX_DEPTH_INSTANCES - baseInstance || !EnsureDepthInstanceBuffer() )
	{
		return;
	}
	const int slot = depthInstanceFrameSlot % NUM_FRAME_DATA;
	commandList->writeBuffer( depthInstanceBuffers[slot], data, ( size_t )count * sizeof( depthInstance_t ), ( size_t )baseInstance * sizeof( depthInstance_t ) );
	commandList->setBufferState( depthInstanceBuffers[slot], nvrhi::ResourceStates::ShaderResource );
	commandList->commitBarriers();
	ResetGraphicsStateCache();
}

/*
=============
idRenderBackend::DrawElementsWithCounters / DrawElementsWithCountersInstanced
=============
*/
void idRenderBackend::DrawElementsWithCounters( const drawSurf_t* surf, bool shadowCounter )
{
	DrawElementsInternal( surf, shadowCounter, false, 0u, 1u );
}

void idRenderBackend::DrawElementsWithCountersInstanced( const drawSurf_t* surf, uint32_t baseInstance, uint32_t instanceCount, bool shadowCounter )
{
	if( instanceCount == 0u )
	{
		return;
	}
	DrawElementsInternal( surf, shadowCounter, true, baseInstance, instanceCount );
}

void idRenderBackend::DrawElementsInternal( const drawSurf_t* surf, bool shadowCounter, bool instanced, uint32_t baseInstance, uint32_t instanceCount )
{
	nvrhi::IBuffer* desiredVB = nullptr;
	uint vertOffset = 0;
	nvrhi::IBuffer* desiredIB = nullptr;
	uint indexOffset = 0;
	nvrhi::Format desiredIndexFormat = nvrhi::Format::R16_UINT;

	if( !ResolveDrawSurfBuffers( surf, desiredVB, vertOffset, desiredIB, indexOffset, desiredIndexFormat ) )
	{
		return;
	}

	const int program = renderProgManager.CurrentProgram();
	uint8 preSkinned = 0;
	if( !instanced &&
		unlikely( ( surf->surfFlags & SURF_FLAG_PRESKINNED ) != 0 ) &&
		preSkinManager.IsActive() &&
		surf->space != NULL &&
		!( r_woundCutouts.GetBool() && surf->space->woundSlot != 0u ) &&
		renderProgManager.HasPreSkinnedVariant( program ) )
	{
		const int32 poolVertBase = preSkinManager.ResolveDrawSurfVertBase( surf->space->preSkinEntryIdx, surf->ambientCache );
		if( poolVertBase >= 0 )
		{
			nvrhi::IBuffer* const poolBuf = preSkinManager.GetPreSkinPoolBuffer();
			if( poolBuf != nullptr )
			{
				desiredVB = poolBuf;
				vertOffset = static_cast<uint>( static_cast<uint64>( poolVertBase ) * idPreSkinManager::PRESKIN_VERT_STRIDE );
				preSkinned = 1;
			}
		}
	}

	bool changeState = false;

	if( currentVertexOffset != vertOffset )
	{
		currentVertexOffset = vertOffset;
	}

	if( currentVertexBuffer != desiredVB || !r_useStateCaching.GetBool() )
	{
		currentVertexBuffer = desiredVB;
		changeState = true;
	}

	if( currentIndexOffset != indexOffset )
	{
		currentIndexOffset = indexOffset;
	}

	if( currentIndexBuffer != desiredIB || currentIndexFormat != desiredIndexFormat || !r_useStateCaching.GetBool() )
	{
		currentIndexBuffer = desiredIB;
		currentIndexFormat = desiredIndexFormat;
		changeState = true;
	}

	//
	// get GPU Skinning joint buffer
	//
	const vertCacheHandle_t jointHandle = surf->jointCache;
	//puncho - retain the last palette until the resolved buffer and offset have been compared.

#if 0
	if( jointHandle )
	{
		//if( !verify( renderProgManager.ShaderUsesJoints() ) )
		if( !renderProgManager.ShaderUsesJoints() )
		{
			return;
		}
	}
	else
	{
		if( !verify( !renderProgManager.ShaderUsesJoints() || renderProgManager.ShaderHasOptionalSkinning() ) )
		{
			return;
		}
	}
#endif

	if( jointHandle )
	{
		const idUniformBuffer* jointBuffer = nullptr;
		uint offset;	//puncho - static index (2R R3.1): bytes; decoded in the branch that knows the handle's kind

		if( vertexCache.CacheIsStatic( jointHandle ) )
		{
			jointBuffer = &vertexCache.staticData.jointBuffer;
			offset = static_cast<uint>( idVertexCache::CacheStaticOffsetBytes( jointHandle ) );
		}
		else
		{
			const uint64 frameNum = static_cast<uint64>( jointHandle >> VERTCACHE_FRAME_SHIFT ) & VERTCACHE_FRAME_MASK;
			if( frameNum != ( ( vertexCache.currentFrame - 1 ) & VERTCACHE_FRAME_MASK ) )
			{
				idLib::Warning( "RB_DrawElementsWithCounters, jointBuffer == NULL" );
				//puncho - neither buffer binding was submitted; also preserve the cleared palette.
				currentVertexBuffer = nullptr;
				currentVertexOffset = 0;
				currentIndexBuffer = nullptr;
				currentIndexOffset = 0;
				currentIndexFormat = nvrhi::Format::R16_UINT;
				currentJointBuffer = nullptr;
				currentJointOffset = 0;
				return;
			}
			jointBuffer = &vertexCache.frameData[vertexCache.drawListNum].jointBuffer;
			offset = static_cast<uint>( idVertexCache::CacheFrameOffsetBytes( jointHandle ) );
		}

		// F9: only a different joint buffer object requires a binding-set / state change;
		// dynamic allocation offsets within the same buffer travel via RENDERPARM_JOINT_OFFSET.
		if( currentJointBuffer != jointBuffer->GetAPIObject() )
		{
			changeState = true;
		}

		currentJointBuffer = jointBuffer->GetAPIObject();
		currentJointOffset = offset;

		// F9 + WP-RR1 (T1.8 / RR-D6) + WP-RR10: upload joint-buffer vec4 base offset in .x, woundSlot in .y,
		// and ephemeral PBR status RGBA8 in .z bitwise so SSE DAZ/FTZ cannot corrupt subnormal uint32 bits.
		assert( ( currentJointOffset % sizeof( idVec4 ) ) == 0 );
		const uint32_t jointVecOffset = static_cast<uint32_t>( currentJointOffset / sizeof( idVec4 ) );
		const uint32_t wantWoundY = ( r_woundCutouts.GetBool() && surf->space != NULL ) ? static_cast<uint32_t>( surf->space->woundSlot ) : 0u;
		const uint32_t wantStatusZ = ( r_pbrStatusOverrides.GetBool() && surf->space != NULL ) ? surf->space->pbrStatusPacked : 0u;
		uint32_t curJointBits[4];
		memcpy( curJointBits, renderProgManager.GetUniformValue( RENDERPARM_JOINT_OFFSET ), sizeof( curJointBits ) );
		if( curJointBits[0] != jointVecOffset || curJointBits[1] != wantWoundY || curJointBits[2] != wantStatusZ )
		{
			curJointBits[0] = jointVecOffset;
			curJointBits[1] = wantWoundY;
			curJointBits[2] = wantStatusZ;
			renderProgManager.SetRenderParm( RENDERPARM_JOINT_OFFSET, reinterpret_cast<const float*>( curJointBits ) );
		}
	}
	else
	{
		//puncho - preserve the unskinned assignment without forcing a state change.
		currentJointBuffer = nullptr;
		currentJointOffset = 0;

		// WP-RR1 (T1.8 / RR-D6) + WP-RR9 + WP-RR10: update .x (baseInstance when instanced), .y (woundSlot),
		// and .z (pbrStatusPacked) bitwise via SetRenderParm, preserving untouched lanes (.x when not instanced, .w).
		const uint32_t wantWoundY = ( r_woundCutouts.GetBool() && surf->space != NULL ) ? static_cast<uint32_t>( surf->space->woundSlot ) : 0u;
		const uint32_t wantStatusZ = ( r_pbrStatusOverrides.GetBool() && surf->space != NULL ) ? surf->space->pbrStatusPacked : 0u;
		uint32_t curJointBits[4];
		memcpy( curJointBits, renderProgManager.GetUniformValue( RENDERPARM_JOINT_OFFSET ), sizeof( curJointBits ) );
		const uint32_t wantX = instanced ? baseInstance : curJointBits[0];
		if( curJointBits[0] != wantX || curJointBits[1] != wantWoundY || curJointBits[2] != wantStatusZ )
		{
			curJointBits[0] = wantX;
			curJointBits[1] = wantWoundY;
			curJointBits[2] = wantStatusZ;
			renderProgManager.SetRenderParm( RENDERPARM_JOINT_OFFSET, reinterpret_cast<const float*>( curJointBits ) );
		}
	}

	//
	// set up matching binding layout
	//
	const int bindingLayoutType = renderProgManager.BindingLayoutType();
	if( unlikely( currentJointBuffer == nullptr && R_IsSkinnedBindingLayout( ( bindingLayoutType_t )bindingLayoutType ) ) )
	{
		// WP-SK1-delta: never bind a null StructuredBuffer_SRV(11) if a skinned draw lost its joint allocation.
		currentVertexBuffer = nullptr;
		currentVertexOffset = 0;
		currentIndexBuffer = nullptr;
		currentIndexOffset = 0;
		currentIndexFormat = nvrhi::Format::R16_UINT;
		currentJointBuffer = nullptr;
		currentJointOffset = 0;
		return;
	}

	idStaticList<nvrhi::BindingLayoutHandle, nvrhi::c_MaxBindingLayouts>* layouts
		= renderProgManager.GetCurrentBindingLayouts();

	const bool bindingLayoutChanged = ( bindingLayoutType != prevBindingLayoutType || layouts->Num() != prevBindingLayoutCount );
	const uint32_t changedImgMask = context.DiffImageMask( prevContext );
	if( changeState || bindingLayoutChanged || changedImgMask != 0u )
	{
		if( !changeState && !bindingLayoutChanged && ( changedImgMask & ~0x7u ) == 0u
				&& CanFastUpdateMaterialSet1( bindingLayoutType )
				&& pendingBindingSetDescs[bindingLayoutType].Num() > 1
				&& pendingBindingSetDescs[bindingLayoutType][1].bindings.size() >= 3
				&& currentBindingSets[1] )
		{
			// WP-RR7 (R-13): only material imageParms[0..2] changed; update and re-probe set 1 only.
			UpdateMaterialBindingSet1( bindingLayoutType );
			if( *currentBindingSets[1]->getDesc() != pendingBindingSetDescs[bindingLayoutType][1] )
			{
				currentBindingSets[1] = bindingCache.GetOrCreateBindingSet( pendingBindingSetDescs[bindingLayoutType][1], ( *layouts )[1] );
				changeState = true;
			}
		}
		else
		{
			GetCurrentBindingLayout( bindingLayoutType );

			for( int i = 0; i < layouts->Num(); i++ )
			{
				if( !currentBindingSets[i] || *currentBindingSets[i]->getDesc() != pendingBindingSetDescs[bindingLayoutType][i] || bindingLayoutChanged )
				{
					if( i == 0 && unlikely( skinProfileMode > 0 ) && R_IsSkinnedBindingLayout( ( bindingLayoutType_t )bindingLayoutType ) )
					{
						nvrhi::BindingSetHandle cachedSet = bindingCache.GetCachedBindingSet( pendingBindingSetDescs[bindingLayoutType][0], ( *layouts )[0] );
						if( cachedSet )
						{
							currentBindingSets[0] = cachedSet;
						}
						else
						{
							currentBindingSets[0] = bindingCache.GetOrCreateBindingSet( pendingBindingSetDescs[bindingLayoutType][0], ( *layouts )[0] );
							if( currentBindingSets[0] )
							{
								SkinProfileRecordBindSkinnedCreated();
							}
						}
					}
					else
					{
						currentBindingSets[i] = bindingCache.GetOrCreateBindingSet( pendingBindingSetDescs[bindingLayoutType][i], ( *layouts )[i] );
					}
					changeState = true;
				}
			}
		}
	}

	PipelineKey key{};
	key.state = glStateBits;
	key.program = program;
#if ID_REVERSED_Z
	// The depth bias is part of the PSO key, so the reversed sign and magnitude are substituted
	// here, before the key is built: a new r_offsetUnitsReversed then builds new pipelines. The
	// GL_PolygonOffset callers keep passing forward values; only reversed attachments
	// ( R_IsReversedDepth ) are substituted, the D32 shadow maps keep the bias they were given.
	// Scaling the units by r_offsetUnitsReversed / |r_offsetUnits| keeps each material's
	// polygonOffset factor, so a decal's reversed bias is r_offsetUnitsReversed * polygonOffset.
	float keyDepthBias = depthBias;
	float keySlopeBias = slopeScaleBias;
	if( ( glStateBits & GLS_POLYGON_OFFSET ) && R_IsReversedDepth( currentFrameBuffer ) )
	{
		const float forwardUnits = idMath::Fabs( r_offsetUnits.GetFloat() );
		const float unitsScale = ( forwardUnits > 0.0f ) ? ( r_offsetUnitsReversed.GetFloat() / forwardUnits ) : 1.0f;
		keyDepthBias = DEPTH_CONVENTION_BIAS_SIGN * depthBias * unitsScale;
		keySlopeBias = DEPTH_CONVENTION_BIAS_SIGN * slopeScaleBias;
	}
	// F5 ( review O2-5 of F4 ): a pipeline takes the biases only under GLS_POLYGON_OFFSET ( PipelineCache's
	// GetRenderState ), so a draw without it keys none: the offset the last decal or shadow pass left set made a second
	// pipeline, the same in all but its key, built at its first draw
	if( ( glStateBits & GLS_POLYGON_OFFSET ) == 0 )
	{
		keyDepthBias = 0.0f;
		keySlopeBias = 0.0f;
	}
	key.depthBias = static_cast<int>( keyDepthBias );
	key.slopeBias = keySlopeBias;
#else
	const bool keyOffset = ( glStateBits & GLS_POLYGON_OFFSET ) != 0;		// F5 ( review O2-5 of F4 ): as above
	key.depthBias = keyOffset ? static_cast<int>( depthBias ) : 0;
	key.slopeBias = keyOffset ? slopeScaleBias : 0.0f;
#endif
	key.framebuffer = currentFrameBuffer;
	key.preSkinned = preSkinned;
	if( !lastPipelineKeyValid || !r_useStateCaching.GetBool() || !( key == lastPipelineKey ) || !currentPipeline )
	{
		const auto pipeline = pipelineCache.GetOrCreatePipeline( key );
		if( !pipeline )
		{
			ResetGraphicsStateCache();
			return;
		}
		lastPipelineKey = key;
		lastPipelineKeyValid = true;

		if( currentPipeline != pipeline )
		{
			currentPipeline = pipeline;
			changeState = true;
		}
	}

	if( !currentViewport.Equals( stateViewport ) )
	{
		stateViewport = currentViewport;
		changeState = true;
	}

	if( !context.scissor.Equals( stateScissor ) )
	{
		changeState = true;
		stateScissor = context.scissor;
	}

	// SRS - generate and commit a new volatile constant buffer if uniforms or binding layout type have changed
	//     - for push constants return change status only, uniforms will be written after set graphics state
	if( renderProgManager.CommitConstantBuffer( commandList, bindingLayoutChanged ) )
	{
		if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
		{
			// Reset the graphics state if the uniforms or binding layout type
			// have changed for Vulkan - either push constants are enabled or
			// the binding layout type has changed and the render pass is
			// ended for vulkan. setGraphicsState will reinstate the
			// render pass or set up for push constants.
			changeState = true;
		}
		else if( renderProgManager.layoutTypeAttributes[bindingLayoutType].pcEnabled )
		{
			// Reset the graphics state if push constants are enabled and
			// the uniforms or binding layout type have changed for DX12.
			// setGraphicsState will set up for push constants.
			changeState = true;
		}
	}

	//
	// create new graphics state if necessary
	//
	if( changeState )
	{
		nvrhi::GraphicsState state;

		for( int i = 0; i < layouts->Num(); i++ )
		{
			state.bindings.push_back( currentBindingSets[i] );
		}

		state.indexBuffer = { currentIndexBuffer, currentIndexFormat, 0 };
		state.vertexBuffers = { { currentVertexBuffer, 0, 0 } };
		state.pipeline = currentPipeline;
		state.framebuffer = currentFrameBuffer->GetApiObject();

		nvrhi::Viewport viewport{ ( float )currentViewport.x1,
								  ( float )currentViewport.x2,
								  ( float )currentViewport.y1,
								  ( float )currentViewport.y2,
								  0.0f,
								  1.0f };
		state.viewport.addViewport( viewport );

		if( !context.scissor.IsEmpty() )
		{
			state.viewport.addScissorRect( nvrhi::Rect( context.scissor.x1, context.scissor.x2, context.scissor.y1, context.scissor.y2 ) );
		}
		else
		{
			state.viewport.addScissorRect( nvrhi::Rect( viewport ) );
		}

		commandList->setGraphicsState( state );

		renderProgManager.CommitPushConstants( commandList, bindingLayoutType );
	}
	else if( renderProgManager.PushConstantsDirty( bindingLayoutType ) )
	{
		renderProgManager.CommitPushConstants( commandList, bindingLayoutType );
	}

	// ---- TRACK F ( F3 ): the forward layouts' per-draw lane ----
	// rpSurfLights is a push-constant range of its own, so a listing surface's lane takes no version of the render
	// parms' volatile buffer. Pushed with every draw of such a layout: a new graphics state needs the range set
	// again, and between two states 16 bytes pushed cost less than remembering the last lane
	if( renderProgManager.layoutTypeAttributes[bindingLayoutType].pcSurfLights )
	{
		commandList->setPushConstants( renderProgManager.GetUniformValue( RENDERPARM_SURFLIGHTS ), sizeof( idVec4 ) );
	}
	// ---- END TRACK F ----

	//
	// draw command
	//
	const uint indexStride = ( currentIndexFormat == nvrhi::Format::R32_UINT ) ? 4u : ( uint )sizeof( triIndex_t );
	assert( ( currentIndexOffset % indexStride ) == 0 );
	nvrhi::DrawArguments args;
	args.startVertexLocation = currentVertexOffset / sizeof( idDrawVert );
	args.startIndexLocation = currentIndexOffset / indexStride;
	args.vertexCount = surf->numIndexes;
	args.instanceCount = instanceCount;
	args.startInstanceLocation = 0; // WP-RR9: ALWAYS 0 on both DX12 and Vulkan; baseInstance travels in rpJointOffset.x
	commandList->drawIndexed( args );

	// keep track of last context to avoid setting up the binding layout and binding set again.
	prevContext = context;
	prevBindingLayoutType = bindingLayoutType;
	prevBindingLayoutCount = layouts->Num();

	if( unlikely( skinProfileMode > 0 ) && jointHandle != 0 )
	{
		SkinProfileRecordDraw( surf, preSkinned != 0 );
	}

	if( shadowCounter )
	{
		pc.c_shadowElements++;
		pc.c_shadowIndexes += surf->numIndexes * ( int )instanceCount;
	}
	else
	{
		pc.c_drawElements++;
		pc.c_drawIndexes += surf->numIndexes * ( int )instanceCount;
	}
}

/*
==================
idRenderBackend::PreSkinReadTimerQuery
==================
*/
void idRenderBackend::PreSkinReadTimerQuery( int frameIndex )
{
	pc.gpuPreSkinMicroSec = 0;
	const int slot = ( ( frameIndex >= 0 ) ? frameIndex : 0 ) % ( int )NUM_FRAME_DATA;
	preSkinTimerSlot = slot;
	const bool older = ( preSkinTimerFrame[slot] < frameIndex );
	const bool current = ( preSkinTimerFrame[slot] == frameIndex - ( int )NUM_FRAME_DATA );
	nvrhi::IDevice* const dev = ( deviceManager != NULL ) ? deviceManager->GetDevice() : NULL;
	if( preSkinTimerUsed[slot] && older && preSkinTimerQueries[slot] && dev != NULL )
	{
		const double seconds = dev->getTimerQueryTime( preSkinTimerQueries[slot] );
		dev->resetTimerQuery( preSkinTimerQueries[slot] );
		preSkinTimerUsed[slot] = false;
		if( current )
		{
			pc.gpuPreSkinMicroSec = ( uint64 )( seconds * 1000000.0 );
		}
	}
	if( older )
	{
		preSkinTimerFrame[slot] = frameIndex;
	}
}

/*
==================
idRenderBackend::GL_StartFrame
==================
*/
bool idRenderBackend::GL_StartFrame()
{
	OPTICK_EVENT( "StartFrame" );

	// fetch GPU timer queries of last frame
	renderLog.FetchGPUTimers( pc );

	deviceManager->BeginFrame();

	if( deviceManager != nullptr && !deviceManager->HasAcquiredSwapChainImage() && !tr.takingEnvprobe && !deviceManager->IsHeadless() )
	{
		pc.gpuPreSkinMicroSec = 0;
		if( nvrhi::IDevice* dev = deviceManager->GetDevice() )
		{
			dev->waitForIdle();
			dev->runGarbageCollection();
		}
#if defined( USE_AMD_ALLOCATOR )
		idImage::EmptyGarbage();
#endif
		return false;
	}

	extern idCVar r_ssr;
	extern idCVar r_ppr;
	PreSkinReadTimerQuery( tr.frameCount );
	preSkinManager.BeginFrame( tr.frameCount );
	SsrRtPass::BeginBackendFrame( ssrRtPass, tr.frameCount, ( r_ssr.GetBool() || r_ppr.GetBool() ) && r_ssrRtFallback.GetBool() );

#if defined( USE_AMD_ALLOCATOR )
	idImage::EmptyGarbage();
#endif

	commandList->open();
	renderProgManager.StartFrame();
	fhImmediateMode::StartFrame();	//puncho - Phase 2C K5 fix1: the frame's debug draws from the immediate buffer's start

	// WP-RR9: rotate per-frame depth/shadow instance ring slot & reset cursor
	depthInstanceFrameSlot = ( depthInstanceFrameSlot + 1 ) % NUM_FRAME_DATA;
	depthInstanceFrameOffset = 0u;
	currentDepthInstanceBuffer = depthInstanceBuffers[depthInstanceFrameSlot].Get();

	renderLog.StartFrame( commandList );
	renderLog.OpenMainBlock( MRB_GPU_TIME );

	// -------------------------
	// make sure textures and render passes are initialized

	void* textureId = globalImages->hierarchicalZbufferImage->GetTextureID();

	// RB: we need to load all images left before rendering
	// this can be expensive here because of the runtime image compression
	//globalImages->LoadDeferredImages( commandList );

	// ---- GTAO ( 2026-12-03 ): the pass lives while ambient occlusion is on; its images wait for the first view and follow
	// the render size from inside ( GtaoPass::MakeImages ) ----
	{
		const bool gtaoWanted = r_useSSAO.GetBool();
		if( gtaoWanted && !gtaoPass )
		{
			gtaoPass = new GtaoPass( deviceManager->GetDevice(), &commonPasses );
		}
		else if( !gtaoWanted && gtaoPass )
		{
			delete gtaoPass;
			gtaoPass = nullptr;
		}
	}
	// ---- GTAO end ----

	// ---- TRACK F: create the light-list buffers once per render size ( D69 ) ----
	LightListCreateBuffers( 0, 0 );
	// ---- END TRACK F ----
	// ---- TRACK V: create the volumetric fog pass ----
	// The pass lives while r_volumetricFog is on. At 0 there is no pass and every fog slot of the view is a no-op:
	// the picture is the engine's without the fog ( D23 ). Its volumes follow the render size and the grid cvars
	// from inside the pass ( VolumetricFogPass::CheckVolumes ), and the pass puts the dummy volume back when it
	// goes; ClearCaches deletes it with every map load, resize and vid_restart
	if( r_volumetricFog.GetBool() )
	{
		if( !volumetricFogPass )
		{
			volumetricFogPass = new VolumetricFogPass( deviceManager->GetDevice(), &commonPasses );
		}
	}
	else if( volumetricFogPass )
	{
		delete volumetricFogPass;
		volumetricFogPass = nullptr;
	}
	// ---- END TRACK V ----
	// ---- TRACK L ( WP-L1 ): lazy light froxel media shadow pass ----
	extern idCVar r_lightFroxels;
	if( r_lightFroxels.GetInteger() > 0 || LightFroxelPass::ProbeRequested() )
	{
		if( !lightFroxelPass )
		{
			lightFroxelPass = new LightFroxelPass( deviceManager->GetDevice() );
		}
	}
	else if( lightFroxelPass )
	{
		lightFroxelPass->ReleaseResources();
	}
	// ---- END TRACK L ----

	if( ( globalImages->hierarchicalZbufferImage->GetTextureID() != textureId || !hiZGenPass ) && R_UseHiZ() )
	{
		if( hiZGenPass )
		{
			delete hiZGenPass;
		}

		hiZGenPass = new MipMapGenPass( deviceManager->GetDevice(), globalImages->hierarchicalZbufferImage->GetTextureHandle() );
		hiZCleared = false;
	}

	if( !toneMapPass )
	{
		TonemapPass::CreateParameters createParms;
		toneMapPass = new TonemapPass();
		toneMapPass->Init( deviceManager->GetDevice(), &commonPasses, createParms, globalFramebuffers.ldrFBO->GetApiObject() );
	}

	// ---- TRACK G: create the bloom pass ----
	// The pass lives while r_bloom is on. At 0 there is no pass and the tonemap draw is the one without bloom: the
	// picture is the engine's without the bloom. Made after the tonemap pass above, so toneMapPass is not NULL here;
	// ClearCaches deletes it with every map load, resize and vid_restart
	if( r_bloom.GetBool() )
	{
		if( !bloomPass )
		{
			bloomPass = new BloomPass( deviceManager->GetDevice(), &commonPasses );
		}
	}
	else if( bloomPass )
	{
		// the tonemap pass must not keep a pointer to the dying pass, nor binding sets naming its dead levels
		toneMapPass->SetBloomPass( NULL );
		toneMapPass->ReleaseBloomSets();
		delete bloomPass;
		bloomPass = nullptr;
	}
	// ---- END TRACK G ----

	// ---- TRACK J ( WP-J32 ): the shrink lives while the images are at a render size above the window's; at factor 1 it is
	// never made ----
	if( !supersamplePass )
	{
		int quarters;
		bool taa;
		R_SupersampleHeld( quarters, taa );
		if( quarters > 4 )
		{
			supersamplePass = new SupersampleShrinkPass( deviceManager->GetDevice(), renderSystem->GetWidth(), renderSystem->GetHeight() );
		}
	}
	// ---- END TRACK J ----
	// ---- TRACK K ( WP-K4 ): the reflections' pass ( its programs; its images and the census's counters wait for a view that
	// wants them ) is made only while r_ssr is on or an ssrDump or ssrCensus waits: nothing of it exists otherwise ----
	extern idCVar r_ssr;
	extern idCVar r_ppr;
	if( !ssrPass && ( r_ssr.GetBool() || r_ppr.GetBool() || SsrPass::RequestsPending() ) )
	{
		ssrPass = new SsrPass( deviceManager->GetDevice() );
	}
	// K5b: at r_ssr 0 && r_ppr 0 the pass lets its images go ( 26 to 100 MB ); the programs stay until ClearCaches
	if( ssrPass && !r_ssr.GetBool() && !r_ppr.GetBool() )
	{
		ssrPass->ReleaseImages();
		if( taaPass )
		{
			taaPass->ClearSsrCache();
		}
	}
	if( !ssrRtPass && ssrPass && ( r_ssr.GetBool() || r_ppr.GetBool() ) && r_ssrRtFallback.GetBool() )
	{
		ssrRtPass = new SsrRtPass( deviceManager->GetDevice() );
	}
	if( !pprPass && r_ppr.GetBool() )
	{
		pprPass = new PprPass( deviceManager->GetDevice() );
	}
	if( pprPass && !r_ppr.GetBool() )
	{
		pprPass->ReleaseImages();
	}
	if( frostPass )
	{
		if( !r_refract.GetBool() || r_refractFrost.GetFloat() <= 0.0f )
		{
			frostPass->ReleaseImages();
		}
		else
		{
			frostPass->BeginFrame();
		}
	}
	// WP-J25: release _mirrorRender0 once idle strictly past in-flight GPU frames (0 us / 0 B when unused)
	if( heroMirrorUsedThisFrame )
	{
		heroMirrorUsedThisFrame = false;
		heroMirrorIdleFrames = 0;
	}
	else if( heroMirrorIdleFrames >= 0 )
	{
		heroMirrorIdleFrames++;
		static const int HERO_MIRROR_IDLE_RELEASE_FRAMES = 60;
		static const int HERO_MIRROR_DISABLED_RELEASE_FRAMES = NUM_FRAME_DATA + 2;
		compile_time_assert( HERO_MIRROR_IDLE_RELEASE_FRAMES > NUM_FRAME_DATA );
		compile_time_assert( HERO_MIRROR_DISABLED_RELEASE_FRAMES > NUM_FRAME_DATA );
		const bool featureOn = r_refract.GetBool() && r_heroMirrors.GetBool();
		const int threshold = featureOn ? HERO_MIRROR_IDLE_RELEASE_FRAMES : HERO_MIRROR_DISABLED_RELEASE_FRAMES;
		if( heroMirrorIdleFrames >= threshold )
		{
			if( globalImages != NULL )
			{
				Framebuffer::ReleaseCaptureTarget( globalImages->GetImage( "_mirrorRender0" ), true );
			}
			heroMirrorIdleFrames = -1;
		}
	}
	if( fxVolumePass )
	{
		if( !r_fxVolumes.GetBool() )
		{
			fxVolumePass->ReleaseImages();
		}
		else
		{
			fxVolumePass->BeginFrame( R_FxVolumesWorldSerial() );
		}
	}
	if( !avboitPass && r_particleOIT.GetInteger() > 0 && deviceManager != NULL
		&& deviceManager->GetFragmentStoresAndAtomicsSupported() && deviceManager->GetIndependentBlendSupported() )
	{
		avboitPass = new AvboitPass( deviceManager->GetDevice() );
	}
	if( avboitPass )
	{
		if( r_particleOIT.GetInteger() <= 0 )
		{
			avboitPass->ReleaseImages();
		}
		else
		{
			avboitPass->BeginFrame();
		}
	}
	if( r_renderMode.GetInteger() <= 0 && r_useCRTPostFX.GetInteger() <= 0 )
	{
		Framebuffer::ReleaseSmaaBlend();
	}
	// ---- GX6: lazy fractal material pass (0 us / 0 B idle when r_fractalQuality == 0 or no fractal materials loaded) ----
	if( r_fractalQuality.GetInteger() > 0 && idMaterial::GetLoadedFractalMaterialCount() > 0 && deviceManager != NULL )
	{
		if( !fractalMaterialPass )
		{
			fractalMaterialPass = new FractalMaterialPass( deviceManager->GetDevice() );
		}
		fractalMaterialPass->BeginFrame();
	}
	else if( fractalMaterialPass )
	{
		fractalMaterialPass->ReleaseImages();
	}
	// ---- GX1: lazy GPU cloth simulation pass (0 us / 0 B idle when r_clothQuality == 0 or no cloth panels) ----
	if( ( r_clothQuality.GetInteger() > 0 && R_ClothHasRegisteredPanels() ) && deviceManager != NULL )
	{
		if( !clothPass )
		{
			clothPass = new ClothPass( deviceManager->GetDevice() );
		}
		clothPass->BeginFrame();
	}
	else if( clothPass )
	{
		clothPass->BeginFrame();
	}
	R_GxAdvanceFrame();
	// ---- TRACK K end ----

	if( !taaPass )
	{
		TemporalAntiAliasingPass::CreateParameters taaParams;
		taaParams.sourceDepth = globalImages->currentDepthImage->GetTextureHandle();
		taaParams.motionVectors = globalImages->taaMotionVectorsImage->GetTextureHandle();
		taaParams.unresolvedColor = globalImages->currentRenderHDRImage->GetTextureHandle();
		taaParams.resolvedColor = globalImages->taaResolvedImage->GetTextureHandle();
		taaParams.feedback1 = globalImages->taaFeedback1Image->GetTextureHandle();
		taaParams.feedback2 = globalImages->taaFeedback2Image->GetTextureHandle();
		taaParams.motionVectorStencilMask = 0; //0x01;
		taaParams.useCatmullRomFilter = true;
		taaPass = new TemporalAntiAliasingPass();
		taaPass->Init( deviceManager->GetDevice(), &commonPasses, NULL, taaParams );
	}

	// X0: the 1x1x1 dummy froxel volume - bound where no fog volume exists ( D35 ). Created and filled once
	// here, on the frame command list this function has just opened. keepInitialState with
	// initialState = ShaderResource gives it a known entry state on both APIs ( nvrhi rule 3 ); the
	// writeTexture moves it to CopyDest and the list close moves it back. The row pitch is the texel's real
	// 8 bytes - a pitch of 0 would upload nothing ( nvrhi rule 12 ).
	if( !froxelDummyVolume )
	{
		nvrhi::TextureDesc volumeDesc;
		volumeDesc.dimension = nvrhi::TextureDimension::Texture3D;
		volumeDesc.width = 1;
		volumeDesc.height = 1;
		volumeDesc.depth = 1;
		volumeDesc.mipLevels = 1;
		volumeDesc.format = nvrhi::Format::RGBA16_FLOAT;
		volumeDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		volumeDesc.keepInitialState = true;
		volumeDesc.debugName = "FroxelVolume";
		froxelDummyVolume = deviceManager->GetDevice()->createTexture( volumeDesc );

		// ( 0, 0, 0, 1 ) as four half floats: no in-scatter, full transmittance
		const uint16 fogOffTexel[4] = { 0x0000, 0x0000, 0x0000, 0x3C00 };
		commandList->writeTexture( froxelDummyVolume, 0, 0, fogOffTexel, 8 );
	}

	EnsureBrdfConeLut();

	if( !froxelVolume )
	{
		froxelVolume = froxelDummyVolume;
	}

	// TRACK L ( WP-L1 ): 1-row / 1x1x1 dummy stand-ins (18 B total) bound at idle
	if( !lightFroxelDummyRows )
	{
		nvrhi::BufferDesc bd;
		bd.byteSize = 16;
		bd.structStride = 16;
		bd.debugName = "LightFroxelDummyRows";
		bd.initialState = nvrhi::ResourceStates::ShaderResource;
		bd.keepInitialState = true;
		lightFroxelDummyRows = deviceManager->GetDevice()->createBuffer( bd );
		const float zeroRow[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		commandList->writeBuffer( lightFroxelDummyRows, zeroRow, sizeof( zeroRow ) );
	}
	if( !lightFroxelDummyAtlas )
	{
		nvrhi::TextureDesc ad;
		ad.dimension = nvrhi::TextureDimension::Texture3D;
		ad.width = 1;
		ad.height = 1;
		ad.depth = 1;
		ad.mipLevels = 1;
		ad.format = nvrhi::Format::R16_FLOAT;
		ad.initialState = nvrhi::ResourceStates::ShaderResource;
		ad.keepInitialState = true;
		ad.debugName = "LightFroxelDummyAtlas";
		lightFroxelDummyAtlas = deviceManager->GetDevice()->createTexture( ad );
		const uint16 oneTexel = 0x3C00; // 1.0f in IEEE FP16 (full transmittance)
		commandList->writeTexture( lightFroxelDummyAtlas, 0, 0, &oneTexel, 2 );
	}
	if( !lightFroxelRows )
	{
		lightFroxelRows = lightFroxelDummyRows.Get();
	}
	if( !lightFroxelAtlas )
	{
		lightFroxelAtlas = lightFroxelDummyAtlas.Get();
	}

	// ---- WP-RR11: 1x1x1 R8_UNORM 2D array + 32 B tile table dummy stand-ins bound when 0 splats active ----
	if( !worldSplatDummyAtlas )
	{
		nvrhi::TextureDesc sd;
		sd.dimension = nvrhi::TextureDimension::Texture2DArray;
		sd.width = 1;
		sd.height = 1;
		sd.arraySize = 1;
		sd.mipLevels = 1;
		sd.format = nvrhi::Format::R8_UNORM;
		sd.initialState = nvrhi::ResourceStates::ShaderResource;
		sd.keepInitialState = true;
		sd.debugName = "WorldSplatDummyAtlas";
		worldSplatDummyAtlas = deviceManager->GetDevice()->createTexture( sd );
		const byte zeroTexel = 0;
		commandList->writeTexture( worldSplatDummyAtlas, 0, 0, &zeroTexel, 1 );
	}
	if( !worldSplatDummyTable )
	{
		nvrhi::BufferDesc td;
		td.byteSize = 32;
		td.structStride = 32;
		td.initialState = nvrhi::ResourceStates::ShaderResource;
		td.keepInitialState = true;
		td.debugName = "WorldSplatDummyTable";
		worldSplatDummyTable = deviceManager->GetDevice()->createBuffer( td );
		const byte zeroEntry[32] = {};
		commandList->writeBuffer( worldSplatDummyTable, zeroEntry, sizeof( zeroEntry ) );
	}
	if( !worldSplatAtlasTex )
	{
		worldSplatAtlasTex = worldSplatDummyAtlas.Get();
	}
	if( !worldSplatTileTableBuf )
	{
		worldSplatTileTableBuf = worldSplatDummyTable.Get();
	}
	// ---- END WP-RR11 ----

	// S6: start each frame's command list with clean cached graphics state
	ResetGraphicsStateCache();
	return true;
}

/*
==================
idRenderBackend::InvalidateWorldSplatBindings
WP-RR11: Evict cached binding sets referencing a resizing/destroyed world-splat GPU resource.
==================
*/
void idRenderBackend::InvalidateWorldSplatBindings( nvrhi::IResource* res )
{
	if( res == nullptr )
	{
		return;
	}
	bindingCache.EraseReferencing( res );
	for( int i = 0; i < currentBindingSets.Num(); i++ )
	{
		currentBindingSets[i].Reset();
	}
	if( worldSplatAtlasTex == res )
	{
		worldSplatAtlasTex = worldSplatDummyAtlas.Get();
	}
	if( worldSplatTileTableBuf == res )
	{
		worldSplatTileTableBuf = worldSplatDummyTable.Get();
	}
	prevBindingLayoutType = -1;
	ResetGraphicsStateCache();
}

/*
==================
idRenderBackend::GL_EndFrame
==================
*/
void idRenderBackend::GL_EndFrame()
{
	uint32_t swapIndex = deviceManager->GetCurrentBackBufferIndex();

	OPTICK_EVENT( "EndFrame" );
	//OPTICK_TAG( "Firing to swapIndex", swapIndex );

	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		tr.SetReadyToPresent();
	}

	renderLog.CloseMainBlock( MRB_GPU_TIME );

	commandList->close();

	// required for Vulkan: transition our swap image to present
	deviceManager->EndFrame();

	// SRS - execute after EndFrame() to avoid need for barrier command list on Vulkan
	deviceManager->GetDevice()->executeCommandList( commandList );
	bindingCache.EndFrame();

	if( fractalMaterialPass )
	{
		fractalMaterialPass->CommitSubmitted();
	}

	// ---- TRACK F ( F3 ): this frame's commits of the render parms, against their rings ----
	renderProgManager.CheckFrameCommits();
	// ---- END TRACK F ----
}

/*
=============
GL_BlockingSwapBuffers

We want to exit this with the GPU idle, right at vsync
=============
*/
void idRenderBackend::GL_BlockingSwapBuffers()
{
	uint32_t swapIndex = deviceManager->GetCurrentBackBufferIndex();

	OPTICK_CATEGORY( "BlockingSwapBuffers", Optick::Category::Wait );
	//OPTICK_TAG( "Waiting for swapIndex", swapIndex );

	// Make sure that all frames have finished rendering
	deviceManager->Present();

	// Release all in-flight references to the render targets
	deviceManager->GetDevice()->runGarbageCollection();

	renderLog.EndFrame();
	SkinProfilePublishCompletedFrame();

	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		tr.InvalidateSwapBuffers();
	}
}

/*
========================
GL_SetDefaultState

This should initialize all GL state that any part of the entire program
may touch, including the editor.
========================
*/
void idRenderBackend::GL_SetDefaultState()
{
	renderLog.OpenBlock( "--- GL_SetDefaultState ---\n" );

	glStateBits = 0;

	GL_State( 0, true );

	GL_Scissor( 0, 0, renderSystem->GetWidth(), renderSystem->GetHeight() );

	renderProgManager.Unbind();

	Framebuffer::Unbind();

	renderLog.CloseBlock();
}

/*
====================
idRenderBackend::GL_State

This routine is responsible for setting the most commonly changed state
====================
*/
void idRenderBackend::GL_State( uint64 stateBits, bool forceGlState )
{
	glStateBits = stateBits | ( glStateBits & GLS_KEEP );
	if( viewDef != NULL && viewDef->isMirror )
	{
		glStateBits |= GLS_MIRROR_VIEW;
	}

	// the rest of this is handled by PipelineCache::GetOrCreatePipeline and GetRenderState similar to Vulkan
}

/*
====================
idRenderBackend::SelectTexture
====================
*/
void idRenderBackend::GL_SelectTexture( int unit )
{
	context.currentImageParm = unit;
}

/*
====================
idRenderBackend::GL_Scissor
====================
*/
void idRenderBackend::GL_Scissor( int x /* left*/, int y /* bottom */, int w, int h )
{
	context.scissor.Clear();
	context.scissor.AddPoint( x, y );
	context.scissor.AddPoint( x + w, y + h );
}

/*
====================
idRenderBackend::GL_Viewport
====================
*/
void idRenderBackend::GL_Viewport( int x /* left */, int y /* bottom */, int w, int h )
{
	currentViewport.Clear();
	currentViewport.AddPoint( x, y );
	currentViewport.AddPoint( x + w, y + h );
}

/*
====================
idRenderBackend::GL_PolygonOffset
====================
*/
void idRenderBackend::GL_PolygonOffset( float scale, float bias )
{
	slopeScaleBias = scale;
	depthBias = bias;
}

/*
========================
idRenderBackend::GL_DepthBoundsTest
========================
*/
void idRenderBackend::GL_DepthBoundsTest( const float zmin, const float zmax )
{
	if( /*!glConfig.depthBoundsTestAvailable || */zmin > zmax )
	{
		return;
	}

	if( zmin == 0.0f && zmax == 0.0f )
	{
		glStateBits = glStateBits & ~GLS_DEPTH_TEST_MASK;
	}
	else
	{
		glStateBits |= GLS_DEPTH_TEST_MASK;

		// RB: current viewport should be always [0..1] but we store here the values for depth bounds testing
		// NVRHI does not support depth bounds testing at this moment
		currentViewport.zmin = zmin;
		currentViewport.zmax = zmax;
	}
}

/*
====================
idRenderBackend::GL_Color
====================
*/
void idRenderBackend::GL_Color( float r, float g, float b, float a )
{
	float parm[4];
	parm[0] = idMath::ClampFloat( 0.0f, 1.0f, r );
	parm[1] = idMath::ClampFloat( 0.0f, 1.0f, g );
	parm[2] = idMath::ClampFloat( 0.0f, 1.0f, b );
	parm[3] = idMath::ClampFloat( 0.0f, 1.0f, a );
	renderProgManager.SetRenderParm( RENDERPARM_COLOR, parm );
}

/*
====================
idRenderBackend::GL_ColorLinear

WP-EMISSIVE (SFX-D2): uploads a physical linear HDR stage color without LDR RGB clamping.
====================
*/
void idRenderBackend::GL_ColorLinear( float r, float g, float b, float a )
{
	float parm[4];
	parm[0] = idMath::ClampFloat( 0.0f, 1024.0f, r );
	parm[1] = idMath::ClampFloat( 0.0f, 1024.0f, g );
	parm[2] = idMath::ClampFloat( 0.0f, 1024.0f, b );
	parm[3] = idMath::ClampFloat( 0.0f, 1.0f, a );
	renderProgManager.SetRenderParm( RENDERPARM_COLOR, parm );
}

/*
========================
idRenderBackend::GL_Clear
========================
*/
void idRenderBackend::GL_Clear( bool color, bool depth, bool stencil, byte stencilValue, float r, float g, float b, float a, bool clearHDR, bool clearVR, const int stereoEye )
{
	Framebuffer* activeFB = Framebuffer::GetActiveFramebuffer();
	nvrhi::IFramebuffer* framebuffer = ( activeFB != NULL ) ? activeFB->GetApiObject() : NULL;

	nvrhi::Color colorValue( r, g, b, a );

	if( color && framebuffer != NULL )
	{
		nvrhi::utils::ClearColorAttachment( commandList, framebuffer, 0, colorValue );
	}

	if( clearHDR )
	{
		if( globalFramebuffers.hdrFBO != NULL && globalFramebuffers.hdrFBO->GetApiObject() != NULL )
		{
			nvrhi::utils::ClearColorAttachment( commandList, globalFramebuffers.hdrFBO->GetApiObject(), 0, colorValue );
		}
		if( globalFramebuffers.ldrFBO != NULL && globalFramebuffers.ldrFBO->GetApiObject() != NULL )
		{
			nvrhi::utils::ClearColorAttachment( commandList, globalFramebuffers.ldrFBO->GetApiObject(), 0, colorValue );
		}
	}

	if( ( depth || stencil ) && framebuffer != NULL )
	{
		// make sure both depth and stencil are handled

		const nvrhi::FramebufferAttachment& attDepth = framebuffer->getDesc().depthAttachment;
		if( attDepth.texture )
		{
#if ID_REVERSED_Z
			// clear to the far plane of the attachment's own convention ( the shadow maps are
			// cleared elsewhere, to 1.0 )
			const float clearDepth = R_IsReversedDepth( activeFB ) ? DEPTH_CONVENTION_CLEAR : 1.0f;
			assert( attDepth.texture->getDesc().format != nvrhi::Format::D24S8 );
			assert( clearDepth == ( ( attDepth.texture->getDesc().format == nvrhi::Format::D32S8 ) ? 0.0f : 1.0f ) );
			commandList->clearDepthStencilTexture( attDepth.texture, nvrhi::AllSubresources, depth, clearDepth, stencil, stencilValue );
#else
			commandList->clearDepthStencilTexture( attDepth.texture, nvrhi::AllSubresources, depth, 1.0f, stencil, stencilValue );
#endif
		}
	}

	// S6: clear calls end the active Vulkan render pass
	if( color || depth || stencil )
	{
		ResetGraphicsStateCache();
	}
}


/*
=================
idRenderBackend::GL_GetCurrentState
=================
*/
uint64 idRenderBackend::GL_GetCurrentState() const
{
	return glStateBits;
}

/*
========================
idRenderBackend::GL_GetCurrentStateMinusStencil
========================
*/
uint64 idRenderBackend::GL_GetCurrentStateMinusStencil() const
{
	return GL_GetCurrentState() & ~( GLS_STENCIL_OP_BITS | GLS_STENCIL_FUNC_BITS | GLS_STENCIL_FUNC_REF_BITS | GLS_STENCIL_FUNC_MASK_BITS );
}


/*
=============
idRenderBackend::ResetGraphicsStateCache

Forget which pipeline and binding layout the command list has. An NVRHI pass, a blit, or a main-block
open or close ( a timer query ends the Vulkan render pass ) leaves the command list in a state the
engine's cache does not describe; after this call the next engine draw sets its full graphics state again.
=============
*/
void idRenderBackend::ResetGraphicsStateCache()
{
	currentPipeline = nullptr;
	prevBindingLayoutType = -1;
	prevBindingLayoutCount = 0;
	lastPipelineKeyValid = false;
}

void idRenderBackend::InvalidateBoundImageSlot( int unit )
{
	if( unit >= 0 && unit < prevContext.imageParms.Num() )
	{
		prevContext.imageParms[unit] = NULL;
	}
	prevBindingLayoutType = -1;
	prevBindingLayoutCount = 0;
}

void idRenderBackend::SetCurrentImage( idImage* image )
{
	// Allow explicit NULL so RenderBackend_NVRHI_Bindings.cpp applies each slot's true
	// semantic fallback (flatNormalMap, defaultRmaoImage, whiteImage, blueNoise, cubemap, etc.).
	if( image == NULL )
	{
		context.imageParms[context.currentImageParm] = NULL;
		return;
	}

	// load the image if necessary (FIXME: not SMP safe!)
	// RB: don't try again if last time failed
	if( !image->IsLoaded() && !image->IsDefaulted() )
	{
		// TODO(Stephen): Fix me.
		image->ActuallyLoadImage( true, commandList );
		ResetGraphicsStateCache();
	}

	// ---- TRACK J ( WP-J32 ): in a scaled view, after either copy of the screen, _currentRender is the render-size copy
	// ( 00-PROPOSAL.md, 2.7 ): the one place every bind passes ----
	// ---- TRACK K ( review K-b, stage 2, 4 ): a portal-sky stage's _currentRender is the sky's own capture: this frame's, or the
	// map's last where the game drew no sky view this frame ( g_enablePortalSky 0, the sky out of the player's PVS while a sky
	// surface is in view ), black before the map's first. Never what another pass left in _currentRender ( a subview's post
	// copy; before, a sky with no capture showed last frame's whole picture, a frozen hall of mirrors ) ----
	if( portalSkyStage && ( image == globalImages->currentRenderImage || image == globalImages->originalCurrentRenderImage ) )
	{
		idImage* sky = globalFramebuffers.portalSkyImage;
		image = ( portalSkyValid && sky != NULL && sky->GetTextureHandle() ) ? sky : globalImages->blackImage;
	}
	else
	// ---- TRACK K end ----
	if( ssSceneCopyBound && image == globalImages->currentRenderImage && globalFramebuffers.sceneCopyImage != NULL )
	{
		image = globalFramebuffers.sceneCopyImage;
	}
	// ---- END TRACK J ----

	if( image == NULL || image->GetTextureID() == NULL )
	{
		const cubeFiles_t cf = ( image != NULL ) ? image->GetCubeFiles() : CF_2D;
		const bool isCube = ( image != NULL ) && ( image->GetOpts().textureType == DTT_CUBIC
							|| cf == CF_NATIVE || cf == CF_CAMERA || cf == CF_SINGLE || cf == CF_QUAKE1 || cf == CF_NATIVE_HDR );
		static int s_nullTexWarnCount = 0;
		if( s_nullTexWarnCount < 16 )
		{
			s_nullTexWarnCount++;
			common->Warning( "idRenderBackend::SetCurrentImage: null GPU texture on '%s' (unit %d, cube=%d); deferring to slot semantic fallback",
							 ( image != NULL ) ? image->GetName() : "<null>", context.currentImageParm, isCube ? 1 : 0 );
		}
		if( isCube && globalImages->defaultUACRadianceCube != NULL && globalImages->defaultUACRadianceCube->GetTextureID() != NULL )
		{
			image = globalImages->defaultUACRadianceCube;
		}
		else
		{
			image = NULL;
		}
	}

	context.imageParms[context.currentImageParm] = image;
}

idImage* idRenderBackend::GetCurrentImage()
{
	idImage* img = context.imageParms[context.currentImageParm];
	return ( img != NULL && img->GetTextureID() != NULL ) ? img : NULL;
}

idImage* idRenderBackend::GetImageAt( int index )
{
	if( index < 0 || index >= context.imageParms.Num() )
	{
		return NULL;
	}
	idImage* img = context.imageParms[index];
	return ( img != NULL && img->GetTextureID() != NULL ) ? img : NULL;
}

