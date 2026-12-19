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
// ---- TRACK K ( WP-K1 ) ----
#include "../ColorLut.h"
// ---- END TRACK K ----
#include "../Passes/LightFroxelPass.h"			// TRACK L ( WP-L1 )
#include "../Passes/PprPass.h"				// WP-PPR0..2 ( Wave 3C )
#include "../Passes/AvboitPass.h"			// WP-R8 ( Wave 4D )
#include "../Passes/SsrRtPass.h"			// WP-RTSSR

#include "nvrhi/utils.h"
#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;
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

	void	operator=( NvrhiContext& other );
	bool	operator==( NvrhiContext& other ) const;
	bool	operator!=( NvrhiContext& other ) const;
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
NvrhiContext::operator==
==================
*/
bool NvrhiContext::operator==( NvrhiContext& other ) const
{
	if( this == &other )
	{
		return true;
	}

	if( currentImageParm != other.currentImageParm )
	{
		return false;
	}

	for( int i = 0; i < imageParms.Num(); i++ )
	{
		if( imageParms[i] != other.imageParms[i] )
		{
			return false;
		}
	}

	if( scissor != other.scissor )
	{
		return false;
	}

	return true;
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
	nvrhi::GraphicsAPI api = nvrhi::GraphicsAPI::D3D12;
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
	Sys_InitInput();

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
	hiZGenPass = nullptr;
	gtaoPass = nullptr;		// GTAO ( 2026-12-03 )
	aoDumpStaging = nullptr;
	aoDumpFrame = -1;
	volumetricFogPass = nullptr;
	lightFroxelPass = nullptr;	// TRACK L ( WP-L1 )
	lightFroxelRows = nullptr;
	lightFroxelAtlas = nullptr;
	currentInteractionLightFroxelRow = 0;
	bloomPass = nullptr;		// TRACK G: the bloom pass; GL_StartFrame makes it while r_bloom is on
	supersamplePass = nullptr;	// TRACK J ( WP-J32 ): GL_StartFrame makes it while the images are above the window's size
	ssrRtPass = nullptr;
	ssrRtDebugOverlay = false;
	// ---- TRACK J ( WP-J17 ) ----
	MsaaClearCaches();
	ObjMvClearCaches();
	msaaLastSamples = 1;
	msaaLastSeeded = false;
	msaaLastDepthResolved = false;
	msaaSubviewDrew = false;
	msaaSubviewRect.Clear();
	// ---- END TRACK J ----
	msaaDepthOnlyEligible = false;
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
	// ---- WP-PPR0..2 ( Wave 3C ) ----
	pprOpaqueView = false;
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

	// allocate the vertex array range or vertex objects
	commandList->open();
	vertexCache.Init( glConfig.uniformBufferOffsetAlignment, commandList );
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
	if( ssrRtPass )
	{
		delete ssrRtPass;
		ssrRtPass = nullptr;
	}
	SsrRtPass::SetDeviceSupported( false );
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
	// ---- WP-PPR0..2 ( Wave 3C ) ----
	pprOpaqueView = false;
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
idRenderBackend::DrawElementsWithCounters
=============
*/
void idRenderBackend::DrawElementsWithCounters( const drawSurf_t* surf, bool shadowCounter )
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

		// F9: upload the joint-buffer vec4 base offset (raw uint32 bits in .x, decoded via asuint() in HLSL)
		// Only set for skinned draws so unskinned transitions do not dirty unskinned layouts.
		assert( ( currentJointOffset % sizeof( idVec4 ) ) == 0 );
		const uint32_t jointVecOffset = static_cast<uint32_t>( currentJointOffset / sizeof( idVec4 ) );
		idVec4 jointOffsetParm( 0.0f, 0.0f, 0.0f, 0.0f );
		memcpy( &jointOffsetParm.x, &jointVecOffset, sizeof( jointVecOffset ) );
		renderProgManager.SetRenderParm( RENDERPARM_JOINT_OFFSET, jointOffsetParm.ToFloatPtr() );
	}
	else
	{
		//puncho - preserve the unskinned assignment without forcing a state change.
		currentJointBuffer = nullptr;
		currentJointOffset = 0;
	}

	//
	// set up matching binding layout
	//
	const int bindingLayoutType = renderProgManager.BindingLayoutType();

	idStaticList<nvrhi::BindingLayoutHandle, nvrhi::c_MaxBindingLayouts>* layouts
		= renderProgManager.GetBindingLayout( bindingLayoutType );

	if( changeState || bindingLayoutType != prevBindingLayoutType || context != prevContext )
	{
		GetCurrentBindingLayout( bindingLayoutType );

		for( int i = 0; i < layouts->Num(); i++ )
		{
			if( !currentBindingSets[i] || *currentBindingSets[i]->getDesc() != pendingBindingSetDescs[bindingLayoutType][i] || bindingLayoutType != prevBindingLayoutType )
			{
				currentBindingSets[i] = bindingCache.GetOrCreateBindingSet( pendingBindingSetDescs[bindingLayoutType][i], ( *layouts )[i] );
				changeState = true;
			}
		}
	}

	const int program = renderProgManager.CurrentProgram();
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
	const PipelineKey key{ glStateBits, program, static_cast<int>( keyDepthBias ), keySlopeBias, currentFrameBuffer };
#else
	const bool keyOffset = ( glStateBits & GLS_POLYGON_OFFSET ) != 0;		// F5 ( review O2-5 of F4 ): as above
	const PipelineKey key{ glStateBits, program, keyOffset ? static_cast<int>( depthBias ) : 0, keyOffset ? slopeScaleBias : 0.0f, currentFrameBuffer };
#endif
	const auto pipeline = pipelineCache.GetOrCreatePipeline( key );

	if( currentPipeline != pipeline )
	{
		currentPipeline = pipeline;
		changeState = true;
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
	if( renderProgManager.CommitConstantBuffer( commandList, bindingLayoutType != prevBindingLayoutType ) )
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
		state.pipeline = pipeline;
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
	commandList->drawIndexed( args );

	// keep track of last context to avoid setting up the binding layout and binding set again.
	prevContext = context;
	prevBindingLayoutType = bindingLayoutType;

	if( shadowCounter )
	{
		pc.c_shadowElements++;
		pc.c_shadowIndexes += surf->numIndexes;
	}
	else
	{
		pc.c_drawElements++;
		pc.c_drawIndexes += surf->numIndexes;
	}
}

/*
====================
R_ForwardDefaultLightImage

//puncho - reconcile: emitter in place of the math light.
Track F ( F2 ): the three light images of the forward layouts ( t21 to t23, D39 ). A listed texture light
carries the default textures of its own kind, so the forward shader needs only these: 0 = the projection
image the two default light shaders share, 1 = the default point light's falloff, 2 = the default projected light's.
====================
*/
nvrhi::ITexture* R_ForwardDefaultLightImage( int which )		// declared in RenderBackend.h: the froxel fog's inject binds the same three
{
	const idMaterial* shader = ( which == 2 ) ? tr.defaultProjectedLight : tr.defaultPointLight;
	idImage* image = ( which == 0 ) ? shader->GetStage( 0 )->texture.image : shader->LightFalloffImage();
	if( image == NULL || !image->IsLoaded() )
	{
		image = globalImages->whiteImage;
	}
	return ( nvrhi::ITexture* )image->GetTextureID();
}

nvrhi::ITexture* R_ShadowCacheAtlasTexture()
{
	nvrhi::ITexture* viewTex = backEnd.GetShadowCacheAtlasViewTexture();
	if( viewTex != nullptr )
	{
		return viewTex;
	}
	if( globalImages->shadowAtlasImage != NULL && globalImages->shadowAtlasImage->IsLoaded() )
	{
		nvrhi::ITexture* tex = globalImages->shadowAtlasImage->GetTextureHandle().Get();
		if( tex != NULL )
		{
			return tex;
		}
	}
	return ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
}

static void CopyBindingSetDescInPlace( nvrhi::BindingSetDesc& dst, const nvrhi::BindingSetDesc& src, size_t extraSlots = 0 )
{
	const size_t baseCount = src.bindings.size();
	dst.bindings.resize( baseCount + extraSlots );
	for( size_t i = 0; i < baseCount; i++ )
	{
		dst.bindings[i] = src.bindings[i];
	}
	dst.trackLiveness = src.trackLiveness;
}

static void SetFogBindingSetInPlace( nvrhi::BindingSetDesc& fogSet, nvrhi::IBuffer* froxelFogParms, nvrhi::ITexture* froxelVolume, nvrhi::ISampler* linearClamp )
{
	if( fogSet.bindings.empty() )
	{
		fogSet.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
			nvrhi::BindingSetItem::Sampler( 5, linearClamp )
		};
	}
	else
	{
		fogSet.bindings[0].resourceHandle = froxelFogParms;
		fogSet.bindings[1].resourceHandle = froxelVolume;
		fogSet.bindings[2].resourceHandle = linearClamp;
	}
}

void idRenderBackend::GetCurrentBindingLayout( int type )
{
	// F9: bind the entire joint buffer once per buffer handle; per-draw vec4 base offset
	// is supplied through RENDERPARM_JOINT_OFFSET instead of per-offset BindingSets.
	const nvrhi::BufferRange jointBufferRange = nvrhi::EntireBuffer;
	auto& desc = pendingBindingSetDescs[type];

	if( desc.Num() == 0 )
	{
		desc.SetNum( nvrhi::c_MaxBindingLayouts );
	}

	// ---- TRACK K ( WP-K5 ): an SSR twin's sets are its base's ( built by the base's branch below, item for item ) with the
	// resolved reflections appended to set 2, as its layout appends t26 ( RenderProgs.cpp ). Only tagged draws in a view that
	// traces bind a twin ( DrawSingleInteraction ), and the pass exists there ----
	if( type == BINDING_LAYOUT_FORWARD_SSR || type == BINDING_LAYOUT_FORWARD_SSR_SKINNED || type == BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR || type == BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED )
	{
		const int baseType = ( type == BINDING_LAYOUT_FORWARD_SSR ) ? BINDING_LAYOUT_FORWARD :
							 ( type == BINDING_LAYOUT_FORWARD_SSR_SKINNED ) ? BINDING_LAYOUT_FORWARD_SKINNED :
							 ( type == BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR ) ? BINDING_LAYOUT_AMBIENT_LIGHTING_IBL : BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& ssrDesc = pendingBindingSetDescs[type];
		const bool hasFroxelRes = ( type == BINDING_LAYOUT_FORWARD_SSR || type == BINDING_LAYOUT_FORWARD_SSR_SKINNED );
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( ssrDesc[i], baseDesc[i], ( i == 2 ) ? ( hasFroxelRes ? 2 : 1 ) : 0 );
		}
		const size_t baseSet2Count = baseDesc[2].bindings.size();
		nvrhi::ITexture* resolved = ( ssrPass != NULL ) ? ssrPass->GetResolved() : NULL;
		if( resolved == NULL )
		{
			resolved = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		}
		ssrDesc[2].bindings[baseSet2Count] = nvrhi::BindingSetItem::Texture_SRV( 26, resolved );
		if( hasFroxelRes )
		{
			nvrhi::ITexture* froxelRes = ( volumetricFogPass != NULL && volumetricFogPass->GetResolved() != NULL ) ? volumetricFogPass->GetResolved() : froxelDummyVolume.Get();
			ssrDesc[2].bindings[baseSet2Count + 1] = nvrhi::BindingSetItem::Texture_SRV( 36, froxelRes );
		}
		return;
	}
	// ---- TRACK K end ----
	// Unified Source-caliber + 3D volumetric glass (Sets 0,2,3,4 copied from FORWARD_SSR[_SKINNED]; Set 1 holds 10 glass/scene SRVs)
	if( type == BINDING_LAYOUT_GLASS_PBR || type == BINDING_LAYOUT_GLASS_PBR_SKINNED )
	{
		const bool skinned = ( type == BINDING_LAYOUT_GLASS_PBR_SKINNED );
		const int baseType = skinned ? BINDING_LAYOUT_FORWARD_SSR_SKINNED : BINDING_LAYOUT_FORWARD_SSR;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& glassDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			if( i != 1 )
			{
				CopyBindingSetDescInPlace( glassDesc[i], baseDesc[i], 0 );
			}
		}

		nvrhi::ITexture* blackTex = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		nvrhi::ITexture* whiteTex = ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
		nvrhi::ITexture* flatNormTex = ( nvrhi::ITexture* )globalImages->flatNormalMap->GetTextureID();
		// A-m5: never fall back to a 2D image for a TextureCube slot; validate TextureCube dimension on every candidate.
		auto ResolveCubeTex = []( idImage* img ) -> nvrhi::ITexture*
		{
			if( img == nullptr || !img->IsLoaded() || img->GetCubeFiles() == CF_2D )
			{
				return nullptr;
			}
			nvrhi::ITexture* tex = ( nvrhi::ITexture* )img->GetTextureID();
			if( tex == nullptr || tex->getDesc().dimension != nvrhi::TextureDimension::TextureCube )
			{
				return nullptr;
			}
			return tex;
		};
		nvrhi::ITexture* defaultCubeTex = ResolveCubeTex( globalImages->defaultUACRadianceCube );
		if( defaultCubeTex == nullptr )
		{
			defaultCubeTex = ResolveCubeTex( globalImages->defaultUACIrradianceCube );
		}
		if( defaultCubeTex == nullptr )
		{
			defaultCubeTex = ResolveCubeTex( GetImageAt( 8 ) ); // INTERACTION_TEXUNIT_SPECULAR_CUBE1
		}
		if( defaultCubeTex == nullptr )
		{
			defaultCubeTex = ResolveCubeTex( GetImageAt( 7 ) ); // INTERACTION_TEXUNIT_AMBIENT_CUBE1
		}
		if( defaultCubeTex == nullptr && baseDesc[2].bindings.size() > 3 )
		{
			nvrhi::ITexture* set2Cube = static_cast<nvrhi::ITexture*>( baseDesc[2].bindings[3].resourceHandle );
			if( set2Cube != nullptr && set2Cube->getDesc().dimension == nvrhi::TextureDimension::TextureCube )
			{
				defaultCubeTex = set2Cube;
			}
		}

		idImage* img0 = GetImageAt( 0 );
		idImage* img1 = GetImageAt( 1 );
		idImage* img2 = GetImageAt( 2 );
		idImage* img16 = GetImageAt( 16 );
		idImage* img17 = GetImageAt( 17 );

		nvrhi::ITexture* normTex = ( img0 != nullptr && img0->IsLoaded() ) ? ( nvrhi::ITexture* )img0->GetTextureID() : flatNormTex;
		nvrhi::ITexture* maskTex = ( img1 != nullptr && img1->IsLoaded() ) ? ( nvrhi::ITexture* )img1->GetTextureID() : blackTex;
		nvrhi::ITexture* dirtTex = ( img2 != nullptr && img2->IsLoaded() ) ? ( nvrhi::ITexture* )img2->GetTextureID() : whiteTex;
		nvrhi::ITexture* vtxMaskTex = ( img16 != nullptr && img16->IsLoaded() ) ? ( nvrhi::ITexture* )img16->GetTextureID() : whiteTex;
		nvrhi::ITexture* sceneTex = ( refractSceneTex != nullptr ) ? refractSceneTex : blackTex;
		const bool hasHiZ = ( globalImages->hierarchicalZbufferImage != nullptr && globalImages->hierarchicalZbufferImage->IsLoaded() );
		nvrhi::ITexture* hiZTex = hasHiZ ? ( nvrhi::ITexture* )globalImages->hierarchicalZbufferImage->GetTextureID() : blackTex;
		nvrhi::ITexture* frostTex = ( refractFrostTex != nullptr ) ? refractFrostTex : sceneTex;
		nvrhi::ITexture* ssrColTex = ( ssrPass != NULL && ssrPass->GetColor() != NULL ) ? ssrPass->GetColor() : blackTex;
		nvrhi::ITexture* cubeTex = ResolveCubeTex( img17 );
		if( cubeTex == nullptr )
		{
			cubeTex = defaultCubeTex;
		}
		nvrhi::ITexture* avboitTex = ( avboitPass != NULL ) ? avboitPass->GetTransmittanceOrDummy() : froxelDummyVolume.Get();

		const nvrhi::BindingSetItem hiZItem = hasHiZ
											  ? nvrhi::BindingSetItem::Texture_SRV( 31, hiZTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) )
											  : nvrhi::BindingSetItem::Texture_SRV( 31, blackTex );

		if( glassDesc[1].bindings.empty() )
		{
			glassDesc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, normTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, maskTex ),
				nvrhi::BindingSetItem::Texture_SRV( 2, dirtTex ),
				nvrhi::BindingSetItem::Texture_SRV( 27, vtxMaskTex ),
				nvrhi::BindingSetItem::Texture_SRV( 30, sceneTex ),
				hiZItem,
				nvrhi::BindingSetItem::Texture_SRV( 32, frostTex ),
				nvrhi::BindingSetItem::Texture_SRV( 33, ssrColTex ),
				nvrhi::BindingSetItem::Texture_SRV( 34, cubeTex ),
				nvrhi::BindingSetItem::Texture_SRV( 35, avboitTex )
			};
		}
		else
		{
			auto& b = glassDesc[1].bindings;
			b[0].resourceHandle = normTex;
			b[1].resourceHandle = maskTex;
			b[2].resourceHandle = dirtTex;
			b[3].resourceHandle = vtxMaskTex;
			b[4].resourceHandle = sceneTex;
			b[5] = hiZItem;
			b[6].resourceHandle = frostTex;
			b[7].resourceHandle = ssrColTex;
			b[8].resourceHandle = cubeTex;
			b[9].resourceHandle = avboitTex;
		}
		return;
	}
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): Forward+ SSS layout (+t27 StructuredBuffer<sssProfile_t> in Set 2) ----
	if( type == BINDING_LAYOUT_FORWARD_SSS || type == BINDING_LAYOUT_FORWARD_SSS_SKINNED )
	{
		const int baseType = ( type == BINDING_LAYOUT_FORWARD_SSS ) ? BINDING_LAYOUT_FORWARD : BINDING_LAYOUT_FORWARD_SKINNED;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& sssDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( sssDesc[i], baseDesc[i], ( i == 2 ) ? 1 : 0 );
		}
		sssDesc[2].bindings[baseDesc[2].bindings.size()] = nvrhi::BindingSetItem::StructuredBuffer_SRV( 27, GetSssProfileBuffer() );
		return;
	}
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-PPR2 ( Wave 3C ): translucent planar PPR forward layout extends BINDING_LAYOUT_FORWARD[_SKINNED] set 2 with t26, t33, t34, t35 ----
	if( type == BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR || type == BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED )
	{
		const int baseType = ( type == BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR ) ? BINDING_LAYOUT_FORWARD : BINDING_LAYOUT_FORWARD_SKINNED;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& pprDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( pprDesc[i], baseDesc[i], ( i == 2 ) ? 5 : 0 );
		}
		const size_t baseSet2Count = baseDesc[2].bindings.size();
		nvrhi::ITexture* hiZ = ( globalImages->hierarchicalZbufferImage != NULL ) ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get() : NULL;
		if( hiZ == NULL )
		{
			hiZ = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		}
		nvrhi::ITexture* sceneCol = pprCapturedSceneColor;
		if( sceneCol == NULL )
		{
			sceneCol = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		}
		nvrhi::IBuffer* transAtlas = ( pprPass != NULL ) ? pprPass->GetTransAtlas() : NULL;
		nvrhi::IBuffer* transData = ( pprPass != NULL ) ? pprPass->GetTransDataBuffer() : NULL;
		if( transAtlas == NULL || transData == NULL )
		{
			common->FatalError( "BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR bound without allocated _pprTransAtlas / _pprTransData" );
		}
		nvrhi::ITexture* froxelRes = ( volumetricFogPass != NULL && volumetricFogPass->GetResolved() != NULL ) ? volumetricFogPass->GetResolved() : froxelDummyVolume.Get();
		pprDesc[2].bindings[baseSet2Count + 0] = nvrhi::BindingSetItem::Texture_SRV( 26, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) );
		pprDesc[2].bindings[baseSet2Count + 1] = nvrhi::BindingSetItem::RawBuffer_SRV( 33, transAtlas );
		pprDesc[2].bindings[baseSet2Count + 2] = nvrhi::BindingSetItem::Texture_SRV( 34, sceneCol );
		pprDesc[2].bindings[baseSet2Count + 3] = nvrhi::BindingSetItem::StructuredBuffer_SRV( 35, transData );
		pprDesc[2].bindings[baseSet2Count + 4] = nvrhi::BindingSetItem::Texture_SRV( 36, froxelRes );
		return;
	}
	// ---- END WP-PPR2 ----

	// ---- WP-DL0 ( Wave 3D ): One-Pass Dual-Layer PBR G-buffer & Forward layouts (+t30..t32 in Set 1) ----
	if( type == BINDING_LAYOUT_GBUFFER_DUAL )
	{
		GetCurrentBindingLayout( BINDING_LAYOUT_SSR_GBUFFER );
		const auto& baseDesc = pendingBindingSetDescs[BINDING_LAYOUT_SSR_GBUFFER];
		auto& dualDesc = pendingBindingSetDescs[type];
		CopyBindingSetDescInPlace( dualDesc[0], baseDesc[0] );
		CopyBindingSetDescInPlace( dualDesc[2], baseDesc[2] );
		idImage* bumpA = GetImageAt( 0 ) ? GetImageAt( 0 ) : globalImages->flatNormalMap;
		idImage* specA = GetImageAt( 1 ) ? GetImageAt( 1 ) : globalImages->defaultRmaoImage;
		idImage* diffA = GetImageAt( 2 ) ? GetImageAt( 2 ) : globalImages->whiteImage;
		idImage* bumpB = GetImageAt( 16 ) ? GetImageAt( 16 ) : globalImages->flatNormalMap;
		idImage* specB = GetImageAt( 17 ) ? GetImageAt( 17 ) : globalImages->defaultRmaoImage;
		idImage* diffB = GetImageAt( 18 ) ? GetImageAt( 18 ) : globalImages->whiteImage;
		if( dualDesc[1].bindings.empty() )
		{
			dualDesc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )bumpA->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )specA->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )diffA->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 30, ( nvrhi::ITexture* )bumpB->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 31, ( nvrhi::ITexture* )specB->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 32, ( nvrhi::ITexture* )diffB->GetTextureID() )
			};
		}
		else
		{
			dualDesc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )bumpA->GetTextureID();
			dualDesc[1].bindings[1].resourceHandle = ( nvrhi::ITexture* )specA->GetTextureID();
			dualDesc[1].bindings[2].resourceHandle = ( nvrhi::ITexture* )diffA->GetTextureID();
			dualDesc[1].bindings[3].resourceHandle = ( nvrhi::ITexture* )bumpB->GetTextureID();
			dualDesc[1].bindings[4].resourceHandle = ( nvrhi::ITexture* )specB->GetTextureID();
			dualDesc[1].bindings[5].resourceHandle = ( nvrhi::ITexture* )diffB->GetTextureID();
		}
		return;
	}
	if( type == BINDING_LAYOUT_FORWARD_DUAL )
	{
		GetCurrentBindingLayout( BINDING_LAYOUT_FORWARD_SSR );
		const auto& baseDesc = pendingBindingSetDescs[BINDING_LAYOUT_FORWARD_SSR];
		auto& dualDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( dualDesc[i], baseDesc[i], ( i == 1 ) ? 3 : 0 );
		}
		const size_t baseSet1Count = baseDesc[1].bindings.size();
		idImage* bumpB = GetImageAt( 16 ) ? GetImageAt( 16 ) : globalImages->flatNormalMap;
		idImage* specB = GetImageAt( 17 ) ? GetImageAt( 17 ) : globalImages->defaultRmaoImage;
		idImage* diffB = GetImageAt( 18 ) ? GetImageAt( 18 ) : globalImages->whiteImage;
		dualDesc[1].bindings[baseSet1Count + 0] = nvrhi::BindingSetItem::Texture_SRV( 30, ( nvrhi::ITexture* )bumpB->GetTextureID() );
		dualDesc[1].bindings[baseSet1Count + 1] = nvrhi::BindingSetItem::Texture_SRV( 31, ( nvrhi::ITexture* )specB->GetTextureID() );
		dualDesc[1].bindings[baseSet1Count + 2] = nvrhi::BindingSetItem::Texture_SRV( 32, ( nvrhi::ITexture* )diffB->GetTextureID() );
		return;
	}
	// ---- END WP-DL0 ----

	// ---- TRACK L ( WP-L1 ): interactionSM light froxel twins (+t8/t9 in set 2, +s4 LinearClamp in set 3) ----
	if( type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL || type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED
			|| type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG || type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG )
	{
		const int baseType = ( type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL ) ? BINDING_LAYOUT_DRAW_INTERACTION_SM :
							 ( type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED ) ? BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED :
							 ( type == BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG ) ? BINDING_LAYOUT_INTERACTION_SM_FOG :
							 BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG;
		GetCurrentBindingLayout( baseType );
		const auto& baseDesc = pendingBindingSetDescs[baseType];
		auto& lfDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( lfDesc[i], baseDesc[i], ( i == 2 ) ? 2 : ( ( i == 3 ) ? 1 : 0 ) );
		}
		nvrhi::IBuffer* rowsBuf = ( lightFroxelRows != NULL ) ? lightFroxelRows : lightFroxelDummyRows.Get();
		nvrhi::ITexture* atlasTex = ( lightFroxelAtlas != NULL ) ? lightFroxelAtlas : lightFroxelDummyAtlas.Get();
		const size_t baseSet2Count = baseDesc[2].bindings.size();
		lfDesc[2].bindings[baseSet2Count + 0] = nvrhi::BindingSetItem::StructuredBuffer_SRV( 8, rowsBuf );
		lfDesc[2].bindings[baseSet2Count + 1] = nvrhi::BindingSetItem::Texture_SRV( 9, atlasTex );
		lfDesc[3].bindings[baseDesc[3].bindings.size()] = nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_LinearClampSampler );
		return;
	}
	// ---- TRACK L end ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): interactionSM SSS layouts (+t27 StructuredBuffer<sssProfile_t> in Set 2) ----
	if( type == BINDING_LAYOUT_INTERACTION_SM_SSS || type == BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED
			|| type == BINDING_LAYOUT_INTERACTION_SM_SSS_FOG || type == BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG )
	{
		const int lfBaseType = ( type == BINDING_LAYOUT_INTERACTION_SM_SSS ) ? BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL :
							   ( type == BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED ) ? BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED :
							   ( type == BINDING_LAYOUT_INTERACTION_SM_SSS_FOG ) ? BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG :
							   BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG;
		GetCurrentBindingLayout( lfBaseType );
		const auto& baseDesc = pendingBindingSetDescs[lfBaseType];
		auto& sssDesc = pendingBindingSetDescs[type];
		for( int i = 0; i < baseDesc.Num(); i++ )
		{
			CopyBindingSetDescInPlace( sssDesc[i], baseDesc[i], ( i == 2 ) ? 1 : 0 );
		}
		sssDesc[2].bindings[baseDesc[2].bindings.size()] = nvrhi::BindingSetItem::StructuredBuffer_SRV( 27, GetSssProfileBuffer() );
		return;
	}
	// ---- END WP-SSS0/1 + WP-J14 ----

	nvrhi::IBuffer* paramCb = renderProgManager.ConstantBuffer();
	auto range = nvrhi::EntireBuffer;

	auto uniformsBindingSetItem = nvrhi::BindingSetItem::ConstantBuffer( 0, paramCb, range );
	if( renderProgManager.layoutTypeAttributes[type].pcEnabled )
	{
		uniformsBindingSetItem = nvrhi::BindingSetItem::PushConstants( 0, renderProgManager.layoutTypeAttributes[type].rpBufSize );
	}

	// ---- WP-J15 & WP-J25 ( Wave 4C ): unified refractive / frosted / hero-mirror layouts ----
	if( type == BINDING_LAYOUT_REFRACT || type == BINDING_LAYOUT_REFRACT_SKINNED
			|| type == BINDING_LAYOUT_REFRACT_FOG || type == BINDING_LAYOUT_REFRACT_SKINNED_FOG )
	{
		const bool skinned = ( type == BINDING_LAYOUT_REFRACT_SKINNED || type == BINDING_LAYOUT_REFRACT_SKINNED_FOG );
		const bool fog = ( type == BINDING_LAYOUT_REFRACT_FOG || type == BINDING_LAYOUT_REFRACT_SKINNED_FOG );
		if( skinned )
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
				};
			}
			else
			{
				desc[0].bindings[0] = uniformsBindingSetItem;
				desc[0].bindings[1].resourceHandle = currentJointBuffer;
				desc[0].bindings[1].range = jointBufferRange;
			}
		}
		else
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings = { uniformsBindingSetItem };
			}
			else
			{
				desc[0].bindings[0] = uniformsBindingSetItem;
			}
		}

		nvrhi::ITexture* blackTex = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		nvrhi::ITexture* sceneTex = ( refractSceneTex != nullptr ) ? refractSceneTex : blackTex;
		idImage* bumpImg = GetImageAt( 1 );
		nvrhi::ITexture* bumpTex = ( bumpImg != nullptr ) ? ( nvrhi::ITexture* )bumpImg->GetTextureID() : ( nvrhi::ITexture* )globalImages->flatNormalMap->GetTextureID();
		const bool hasHiZ = ( globalImages->hierarchicalZbufferImage != nullptr && globalImages->hierarchicalZbufferImage->IsLoaded() );
		nvrhi::ITexture* hiZTex = hasHiZ ? ( nvrhi::ITexture* )globalImages->hierarchicalZbufferImage->GetTextureID() : blackTex;
		nvrhi::ITexture* frostTex = ( refractFrostTex != nullptr ) ? refractFrostTex : blackTex;
		idImage* mirrorImg = GetImageAt( 4 );
		nvrhi::ITexture* mirrorTex = ( mirrorImg != nullptr && mirrorImg->IsLoaded() ) ? ( nvrhi::ITexture* )mirrorImg->GetTextureID() : blackTex;

		const nvrhi::BindingSetItem hiZItem = hasHiZ
											  ? nvrhi::BindingSetItem::Texture_SRV( 2, hiZTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) )
											  : nvrhi::BindingSetItem::Texture_SRV( 2, blackTex );
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, sceneTex ),
				nvrhi::BindingSetItem::Texture_SRV( 1, bumpTex ),
				hiZItem,
				nvrhi::BindingSetItem::Texture_SRV( 3, frostTex ),
				nvrhi::BindingSetItem::Texture_SRV( 4, mirrorTex )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = sceneTex;
			desc[1].bindings[1].resourceHandle = bumpTex;
			desc[1].bindings[2] = hiZItem;
			desc[1].bindings[3].resourceHandle = frostTex;
			desc[1].bindings[4].resourceHandle = mirrorTex;
		}

		nvrhi::ISampler* wrapSamp = R_UsePixelatedLook() ? commonPasses.m_PointWrapSampler : commonPasses.m_AnisotropicWrapSampler;
		nvrhi::ISampler* clampSamp = R_UsePixelatedLook() ? commonPasses.m_PointClampSampler : commonPasses.m_LinearClampSampler;
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, wrapSamp ),
				nvrhi::BindingSetItem::Sampler( 1, clampSamp )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = wrapSamp;
			desc[2].bindings[1].resourceHandle = clampSamp;
		}

		if( fog )
		{
			desc[3].bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
				nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
				nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
			};
		}
		return;
	}
	// ---- END WP-J15 & WP-J25 ----

	if( type == BINDING_LAYOUT_DEFAULT || type == BINDING_LAYOUT_GBUFFER || type == BINDING_LAYOUT_TEXTURE || type == BINDING_LAYOUT_TEXGEN || type == BINDING_LAYOUT_LEGACY || type == BINDING_LAYOUT_DEBUG || type == BINDING_LAYOUT_POST_PROCESS )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache ) )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache );
		}
	}
	else if( type == BINDING_LAYOUT_DEFAULT_SKINNED || type == BINDING_LAYOUT_GBUFFER_SKINNED || type == BINDING_LAYOUT_TEXTURE_SKINNED || type == BINDING_LAYOUT_DEBUG_SKINNED )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache ) )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache );
		}
	}
	else if( type == BINDING_LAYOUT_CONSTANT_BUFFER_ONLY )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}
	}
	else if( type == BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}
	}
	else if( type == BINDING_LAYOUT_AMBIENT_LIGHTING_IBL )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[1].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			desc[1].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 7, ( nvrhi::ITexture* )GetImageAt( 7 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 8, ( nvrhi::ITexture* )GetImageAt( 8 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 9, ( nvrhi::ITexture* )GetImageAt( 9 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 10, ( nvrhi::ITexture* )GetImageAt( 10 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 12, (nvrhi::ITexture* )GetImageAt( 12 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 13, (nvrhi::ITexture* )GetImageAt( 13 )->GetTextureID() ),	
				nvrhi::BindingSetItem::Texture_SRV( 14, (nvrhi::ITexture* )GetImageAt( 14 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 25, brdfConeLut ? brdfConeLut : froxelDummyVolume )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			desc[2].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
			desc[2].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 7 )->GetTextureID();
			desc[2].bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 8 )->GetTextureID();
			desc[2].bindings[4].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 9 )->GetTextureID();
			desc[2].bindings[5].resourceHandle = ( nvrhi::ITexture*)GetImageAt( 10 )->GetTextureID();
			desc[2].bindings[6].resourceHandle = ( nvrhi::ITexture*)GetImageAt( 12 )->GetTextureID();
			desc[2].bindings[7].resourceHandle = ( nvrhi::ITexture*)GetImageAt( 13 )->GetTextureID();	
			desc[2].bindings[8].resourceHandle = ( nvrhi::ITexture*)GetImageAt( 14 )->GetTextureID();	
			desc[2].bindings[9].resourceHandle = brdfConeLut ? brdfConeLut : froxelDummyVolume;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
			}
		}
	}
	else if( type == BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[1].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			desc[1].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 7, ( nvrhi::ITexture* )GetImageAt( 7 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 8, ( nvrhi::ITexture* )GetImageAt( 8 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 9, ( nvrhi::ITexture* )GetImageAt( 9 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 10, ( nvrhi::ITexture* )GetImageAt( 10 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 12, ( nvrhi::ITexture* )GetImageAt( 12 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 13, ( nvrhi::ITexture* )GetImageAt( 13 )->GetTextureID() ),	
				nvrhi::BindingSetItem::Texture_SRV( 14, ( nvrhi::ITexture* )GetImageAt( 14 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 25, brdfConeLut ? brdfConeLut : froxelDummyVolume )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			desc[2].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
			desc[2].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 7 )->GetTextureID();
			desc[2].bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 8 )->GetTextureID();
			desc[2].bindings[4].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 9 )->GetTextureID();
			desc[2].bindings[5].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 10 )->GetTextureID();
			desc[2].bindings[6].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 12 )->GetTextureID();
			desc[2].bindings[7].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 13 )->GetTextureID();	
			desc[2].bindings[8].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 14 )->GetTextureID();	
			desc[2].bindings[9].resourceHandle = brdfConeLut ? brdfConeLut : froxelDummyVolume;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
			}
		}
	}
	else if( type == BINDING_LAYOUT_DRAW_INTERACTION || type == BINDING_LAYOUT_DRAW_INTERACTION_FOG )		// TRACK V ( V5 ): and its fog twin
	{
		// renderparms: 0
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		// materials: 1
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[1].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			desc[1].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		// light projection: 2
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			desc[2].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}

		// ---- TRACK V ( V5 ): the fog twin's fog set, 4 - written whole on every call ( see BINDING_LAYOUT_FORWARD ) ----
		if( type == BINDING_LAYOUT_DRAW_INTERACTION_FOG )
		{
			SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
		}
		// ---- END TRACK V ----
	}
	else if( type == BINDING_LAYOUT_DRAW_INTERACTION_SKINNED || type == BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG )		// TRACK V ( V5 ): and its fog twin
	{
		// renderparms / skinning joints: 0
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		// materials: 1
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[1].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			desc[1].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		// light projection: 2
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			desc[2].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}

		// ---- TRACK V ( V5 ): the fog twin's fog set, 4 - written whole on every call ( see BINDING_LAYOUT_FORWARD ) ----
		if( type == BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG )
		{
			SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
		}
		// ---- END TRACK V ----
	}
	else if( type == BINDING_LAYOUT_DRAW_INTERACTION_SM )
	{
		// renderparms: 0
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		// materials: 1
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		// light projection: 2
		if( desc[2].bindings.empty() )
		{
			auto& bindings = desc[2].bindings;
			bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 5, ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 6, ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 7, R_ShadowCacheAtlasTexture() )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID();
			bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID();
			bindings[4].resourceHandle = R_ShadowCacheAtlasTexture();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
	}
	else if( type == BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED )
	{
		// renderparms: 0
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		// materials: 1
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		// light projection: 2
		if( desc[2].bindings.empty() )
		{
			auto& bindings = desc[2].bindings;
			bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 5, ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 6, ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 7, R_ShadowCacheAtlasTexture() )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID();
			bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID();
			bindings[4].resourceHandle = R_ShadowCacheAtlasTexture();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
	}
	else if( type == BINDING_LAYOUT_FOG )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
			bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
		}
	}
	else if( type == BINDING_LAYOUT_FOG_SKINNED )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
			bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
		}
	}
	else if( type == BINDING_LAYOUT_BLENDLIGHT )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearBorderSampler )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = commonPasses.m_LinearBorderSampler;
		}
	}
	else if( type == BINDING_LAYOUT_BLENDLIGHT_SKINNED )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearBorderSampler )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = commonPasses.m_LinearBorderSampler;
		}
	}
	else if( type == BINDING_LAYOUT_POST_PROCESS_INGAME || type == BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED )
	{
		const bool skinnedPost = ( type == BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED );
		nvrhi::ITexture* avboitTransTex = ( avboitDistortionValid && avboitPass != NULL && CurrentProgramIsBuiltInHeatHaze() )
										  ? avboitPass->GetTransmittanceOrDummy()
										  : froxelDummyVolume.Get();
		nvrhi::ITexture* blackTex = ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		nvrhi::ITexture* hiZTex = ( globalImages->hierarchicalZbufferImage != NULL && globalImages->hierarchicalZbufferImage->IsLoaded() )
								  ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get()
								  : NULL;
		nvrhi::BindingSetItem hiZItem = ( hiZTex != NULL )
										? nvrhi::BindingSetItem::Texture_SRV( 4, hiZTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) )
										: nvrhi::BindingSetItem::Texture_SRV( 4, blackTex );
		if( desc[0].bindings.empty() )
		{
			if( skinnedPost )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
					nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
					nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() ),
					nvrhi::BindingSetItem::Texture_SRV( 3, avboitTransTex ),
					hiZItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
				};
			}
			else
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
					nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
					nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() ),
					nvrhi::BindingSetItem::Texture_SRV( 3, avboitTransTex ),
					hiZItem
				};
			}
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[0].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			desc[0].bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
			desc[0].bindings[4].resourceHandle = avboitTransTex;
			desc[0].bindings[5] = hiZItem;
			if( skinnedPost )
			{
				desc[0].bindings[6].resourceHandle = currentJointBuffer;
				desc[0].bindings[6].range = jointBufferRange;
			}
		}

		nvrhi::ISampler* clampSamp = R_UsePixelatedLook() ? commonPasses.m_PointClampSampler : commonPasses.m_LinearClampSampler;
		nvrhi::ISampler* wrapSamp = R_UsePixelatedLook() ? commonPasses.m_PointWrapSampler : commonPasses.m_AnisotropicWrapSampler;
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, clampSamp ),
				nvrhi::BindingSetItem::Sampler( 1, wrapSamp )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = clampSamp;
			desc[1].bindings[1].resourceHandle = wrapSamp;
		}
	}
	else if( type == BINDING_LAYOUT_POST_PROCESS_FINAL )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[0].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearWrapSampler )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
			desc[1].bindings[1].resourceHandle = commonPasses.m_LinearWrapSampler;
		}
	}
	else if( type == BINDING_LAYOUT_POST_PROCESS_FINAL2 )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[0].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			desc[0].bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
			desc[0].bindings[4].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearWrapSampler )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
			desc[1].bindings[1].resourceHandle = commonPasses.m_LinearWrapSampler;
		}
	}
	else if( type == BINDING_LAYOUT_POST_PROCESS_CRT )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[0].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointClampSampler ),
				nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearWrapSampler )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = commonPasses.m_PointClampSampler;
			desc[1].bindings[1].resourceHandle = commonPasses.m_LinearWrapSampler;
		}
	}
	else if( type == BINDING_LAYOUT_NORMAL_CUBE )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearWrapSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_LinearWrapSampler;
			}
		}
	}
	else if( type == BINDING_LAYOUT_NORMAL_CUBE_SKINNED )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearWrapSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_LinearWrapSampler;
			}
		}
	}
	else if( type == BINDING_LAYOUT_OCTAHEDRON_CUBE || type == BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED )
	{
		if( type == BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED )
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
				};
			}
			else
			{
				auto& bindings = desc[0].bindings;
				bindings[0] = uniformsBindingSetItem;
				bindings[1].resourceHandle = currentJointBuffer;
				bindings[1].range = jointBufferRange;
			}
		}
		else
		{
			if( desc[0].bindings.empty() )
			{
				desc[0].bindings =
				{
					uniformsBindingSetItem,
				};
			}
			else
			{
				desc[0].bindings[0] = uniformsBindingSetItem;
			}
		}

		idImage* glassRmaoImg = GetImageAt( 7 ) ? GetImageAt( 7 ) : globalImages->defaultRmaoImage;
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 5, ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 6, ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 7, ( nvrhi::ITexture* )glassRmaoImg->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
			bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			bindings[4].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
			bindings[5].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID();
			bindings[6].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID();
			bindings[7].resourceHandle = ( nvrhi::ITexture* )glassRmaoImg->GetTextureID();
		}
		// ---- TRACK K ( WP-K6 ): the blood stage's SSR form reads WP-K5's colour chain at t1 ( PrepareStageTexturing names it
		// while the stage is drawn; the pass clears the engine's binding cache when the chain dies ) ----
		if( ssrBloodChain != NULL )
		{
			desc[1].bindings[1].resourceHandle = ssrBloodChain;
		}
		// ---- TRACK K end ----

		if( R_UsePixelatedLook() )
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[2].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}
		else
		{
			if( desc[2].bindings.empty() )
			{
				desc[2].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler )
				};
			}
			else
			{
				desc[2].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[2].bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
			}
		}
	}
	else if( type == BINDING_LAYOUT_BINK_VIDEO )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[0].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			desc[0].bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[1].bindings.empty() )
			{
				desc[1].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler )
				};
			}
			else
			{
				desc[1].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[1].bindings.empty() )
			{
				desc[1].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearWrapSampler )
				};
			}
			else
			{
				desc[1].bindings[0].resourceHandle = commonPasses.m_LinearWrapSampler;
			}
		}
	}
	else if( type == BINDING_LAYOUT_TAA_MOTION_VECTORS )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
			desc[0].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[0].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_LinearClampSampler )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = commonPasses.m_LinearClampSampler;
		}
	}
	else if( type == BINDING_LAYOUT_FORWARD )
	{
		// X0: each of the seven seam layouts has a branch of its own although five repeat an existing branch
		// plus the fog set. The plan asks for it ( D35, S82a ): the shared branches serve layouts with one set
		// fewer, and a track must be able to change its own layout's sets without touching another's.
		// ---- TRACK F: the forward layouts' binding sets ( five sets, the fog set last ) ----
		// X0: the forward light-list pass and the froxel-fog twins - one branch per new layout type ( D35 ).
		// Each set supplies exactly what its bindingLayouts[...] object in RenderProgs.cpp declares, item for
		// item in order; NVRHI compares a set with its layout positionally, so a mismatch is a draw-time fatal.
		// F3: the uniforms set ends with the per-draw lane's push-constant range ( uniformsLayout ); the item
		// holds no resource, so only the first item is written again
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::PushConstants( RP_SURFLIGHTS_SLOT, sizeof( idVec4 ) )
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[1].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			desc[1].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		// the IBL images in their order, then the shadow atlas and jitter units, then the five light-list
		// tables ( track F )
		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 7, ( nvrhi::ITexture* )GetImageAt( 7 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 8, ( nvrhi::ITexture* )GetImageAt( 8 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 9, ( nvrhi::ITexture* )GetImageAt( 9 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 10, ( nvrhi::ITexture* )GetImageAt( 10 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 12, ( nvrhi::ITexture* )GetImageAt( 12 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 13, ( nvrhi::ITexture* )GetImageAt( 13 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 14, ( nvrhi::ITexture* )GetImageAt( 14 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 5, ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 6, ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID() ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 16, recordLightsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 17, shadowRowsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 18, lightPoolBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 19, zBinsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 20, tileBitsBuffer ),
				// ---- TRACK F: the three default light images ( D39 ) ----
				nvrhi::BindingSetItem::Texture_SRV( 21, R_ForwardDefaultLightImage( 0 ) ),
				nvrhi::BindingSetItem::Texture_SRV( 22, R_ForwardDefaultLightImage( 1 ) ),
				nvrhi::BindingSetItem::Texture_SRV( 23, R_ForwardDefaultLightImage( 2 ) ),
				// ---- END TRACK F ----
				nvrhi::BindingSetItem::Texture_SRV( 24, R_ShadowCacheAtlasTexture() ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 28, lightFroxelRows ),
				nvrhi::BindingSetItem::Texture_SRV( 29, lightFroxelAtlas ),
				nvrhi::BindingSetItem::Texture_SRV( 25, brdfConeLut ? brdfConeLut : froxelDummyVolume )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 7 )->GetTextureID();
			bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 8 )->GetTextureID();
			bindings[4].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 9 )->GetTextureID();
			bindings[5].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 10 )->GetTextureID();
			bindings[6].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 12 )->GetTextureID();
			bindings[7].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 13 )->GetTextureID();
			bindings[8].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 14 )->GetTextureID();
			bindings[9].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID();
			bindings[10].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID();
			bindings[11].resourceHandle = recordLightsBuffer;
			bindings[12].resourceHandle = shadowRowsBuffer;
			bindings[13].resourceHandle = lightPoolBuffer;
			bindings[14].resourceHandle = zBinsBuffer;
			bindings[15].resourceHandle = tileBitsBuffer;
			// ---- TRACK F: the three default light images ( D39 ) ----
			bindings[16].resourceHandle = R_ForwardDefaultLightImage( 0 );
			bindings[17].resourceHandle = R_ForwardDefaultLightImage( 1 );
			bindings[18].resourceHandle = R_ForwardDefaultLightImage( 2 );
			// ---- END TRACK F ----
			bindings[19].resourceHandle = R_ShadowCacheAtlasTexture();
			bindings[20].resourceHandle = lightFroxelRows;
			bindings[21].resourceHandle = lightFroxelAtlas;
			bindings[22].resourceHandle = brdfConeLut ? brdfConeLut : froxelDummyVolume;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),					// material wrap
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler ),					// brdf lut, ssao
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),			// shadow compare
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_LinearBorderSampler ),					// light images
					nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_PointWrapSampler )						// blue noise
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
				desc[3].bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				desc[3].bindings[3].resourceHandle = commonPasses.m_LinearBorderSampler;
				desc[3].bindings[4].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_PointWrapSampler )						// blue noise
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
				desc[3].bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				desc[3].bindings[3].resourceHandle = commonPasses.m_LinearBorderSampler;
				desc[3].bindings[4].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}

		// fog: 4 - update in-place (track V swaps froxelVolume between dummy and real volume)
		SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
	}
	else if( type == BINDING_LAYOUT_FORWARD_SKINNED )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange ),
				nvrhi::BindingSetItem::PushConstants( RP_SURFLIGHTS_SLOT, sizeof( idVec4 ) )	// F3: the per-draw lane, last as in uniformsLayout
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			desc[1].bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			desc[1].bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 7, ( nvrhi::ITexture* )GetImageAt( 7 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 8, ( nvrhi::ITexture* )GetImageAt( 8 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 9, ( nvrhi::ITexture* )GetImageAt( 9 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 10, ( nvrhi::ITexture* )GetImageAt( 10 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 12, ( nvrhi::ITexture* )GetImageAt( 12 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 13, ( nvrhi::ITexture* )GetImageAt( 13 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 14, ( nvrhi::ITexture* )GetImageAt( 14 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 5, ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 6, ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID() ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 16, recordLightsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 17, shadowRowsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 18, lightPoolBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 19, zBinsBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 20, tileBitsBuffer ),
				// ---- TRACK F: the three default light images ( D39 ) ----
				nvrhi::BindingSetItem::Texture_SRV( 21, R_ForwardDefaultLightImage( 0 ) ),
				nvrhi::BindingSetItem::Texture_SRV( 22, R_ForwardDefaultLightImage( 1 ) ),
				nvrhi::BindingSetItem::Texture_SRV( 23, R_ForwardDefaultLightImage( 2 ) ),
				// ---- END TRACK F ----
				nvrhi::BindingSetItem::Texture_SRV( 24, R_ShadowCacheAtlasTexture() ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 28, lightFroxelRows ),
				nvrhi::BindingSetItem::Texture_SRV( 29, lightFroxelAtlas ),
				nvrhi::BindingSetItem::Texture_SRV( 25, brdfConeLut ? brdfConeLut : froxelDummyVolume )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 7 )->GetTextureID();
			bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 8 )->GetTextureID();
			bindings[4].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 9 )->GetTextureID();
			bindings[5].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 10 )->GetTextureID();
			bindings[6].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 12 )->GetTextureID();
			bindings[7].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 13 )->GetTextureID();
			bindings[8].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 14 )->GetTextureID();
			bindings[9].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID();
			bindings[10].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID();
			bindings[11].resourceHandle = recordLightsBuffer;
			bindings[12].resourceHandle = shadowRowsBuffer;
			bindings[13].resourceHandle = lightPoolBuffer;
			bindings[14].resourceHandle = zBinsBuffer;
			bindings[15].resourceHandle = tileBitsBuffer;
			// ---- TRACK F: the three default light images ( D39 ) ----
			bindings[16].resourceHandle = R_ForwardDefaultLightImage( 0 );
			bindings[17].resourceHandle = R_ForwardDefaultLightImage( 1 );
			bindings[18].resourceHandle = R_ForwardDefaultLightImage( 2 );
			// ---- END TRACK F ----
			bindings[19].resourceHandle = R_ShadowCacheAtlasTexture();
			bindings[20].resourceHandle = lightFroxelRows;
			bindings[21].resourceHandle = lightFroxelAtlas;
			bindings[22].resourceHandle = brdfConeLut ? brdfConeLut : froxelDummyVolume;
		}

		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_PointWrapSampler )						// blue noise
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
				desc[3].bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				desc[3].bindings[3].resourceHandle = commonPasses.m_LinearBorderSampler;
				desc[3].bindings[4].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				desc[3].bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearClampSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 4, commonPasses.m_PointWrapSampler )						// blue noise
				};
			}
			else
			{
				desc[3].bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				desc[3].bindings[1].resourceHandle = commonPasses.m_LinearClampSampler;
				desc[3].bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				desc[3].bindings[3].resourceHandle = commonPasses.m_LinearBorderSampler;
				desc[3].bindings[4].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}

		// fog: 4 - update in-place
		SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
		// ---- END TRACK F ----
	}
	else if( type == BINDING_LAYOUT_TEXTURE_FOG )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache ) )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache );
		}

		// fog: 3 - written whole on every call ( see BINDING_LAYOUT_FORWARD )
		desc[3].bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
			nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
		};
	}
	// ---- TRACK T ( WP-T1 ) ----
	else if( type == BINDING_LAYOUT_TEXTURE_SOFT || type == BINDING_LAYOUT_TEXTURE_SOFT_FOG )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings = { uniformsBindingSetItem };
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings = { nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ) };
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings = { nvrhi::BindingSetItem::Sampler( 0, ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache ) ) };
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache );
		}

		int softSetIndex = 3;
		if( type == BINDING_LAYOUT_TEXTURE_SOFT_FOG )
		{
			desc[3].bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
				nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
				nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
			};
			softSetIndex = 4;
		}

		// written whole every call so _cszBuffer resize / supersample rebuilds are always picked up
		desc[softSetIndex].bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 2, softParticleParms ),
			nvrhi::BindingSetItem::Texture_SRV( 16, globalImages->hierarchicalZbufferImage->GetTextureHandle() )
		};
	}
	// ---- END TRACK T ----
	// ---- WP-E1 ( Wave 2C ): unskinned emissive stage variants (t0 base colour, t1 specular mask) ----
	else if( type == BINDING_LAYOUT_TEXTURE_EMISSIVE || type == BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings = { uniformsBindingSetItem };
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		desc[1].bindings =
		{
			nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
			nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
		};

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings = { nvrhi::BindingSetItem::Sampler( 0, ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache ) ) };
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache );
		}

		if( type == BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG )
		{
			desc[3].bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
				nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
				nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
			};
		}
	}
	// ---- END WP-E1 ----
	// ---- TRACK K ( WP-K4 ): the G-buffer's ROUGHNESS program ( RenderProgs.cpp ). Written whole every call; the program is
	// bound only while the pass exists ( DrawSingleInteraction ), so its census buffer is there ----
	else if( type == BINDING_LAYOUT_SSR_GBUFFER || type == BINDING_LAYOUT_SSR_GBUFFER_SKINNED || type == BINDING_LAYOUT_SSR_CENSUS || type == BINDING_LAYOUT_SSR_CENSUS_SKINNED )
	{
		const bool census = ( type == BINDING_LAYOUT_SSR_CENSUS || type == BINDING_LAYOUT_SSR_CENSUS_SKINNED );
		if( type == BINDING_LAYOUT_SSR_GBUFFER_SKINNED || type == BINDING_LAYOUT_SSR_CENSUS_SKINNED )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			desc[0].bindings = { uniformsBindingSetItem };
		}
		idImage* ssrDiff = GetImageAt( 2 ) ? GetImageAt( 2 ) : globalImages->whiteImage;
		desc[1].bindings =
		{
			nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
			nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
			nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )ssrDiff->GetTextureID() )
		};
		// s0 the normal image's own sampler, as the plain G-buffer program binds it; s1 the forward's material sampler
		desc[2].bindings =
		{
			nvrhi::BindingSetItem::Sampler( 0, ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache ) ),
			nvrhi::BindingSetItem::Sampler( 1, R_UsePixelatedLook() ? commonPasses.m_PointWrapSampler : commonPasses.m_AnisotropicWrapSampler )
		};
		if( census )
		{
			desc[3].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )globalImages->brdfLutImage->GetTextureID() ),
				nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampSampler ),
				nvrhi::BindingSetItem::RawBuffer_UAV( 0, ssrPass != NULL ? ssrPass->GetCensusBuffer() : NULL )
			};
		}
	}
	// ---- TRACK K end ----
	// ---- WP-DEC1 ( Wave 3A / H5 ): decalNormals G-buffer stamp ( normal t0, mask t1, optional prev _currentNormals scratch t2 ) ----
	else if( type == BINDING_LAYOUT_DECAL_NORMALS || type == BINDING_LAYOUT_DECAL_NORMALS_SKINNED || type == BINDING_LAYOUT_DECAL_NORMALS_RMW || type == BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED )
	{
		const bool rmw = ( type == BINDING_LAYOUT_DECAL_NORMALS_RMW || type == BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED );
		if( type == BINDING_LAYOUT_DECAL_NORMALS_SKINNED || type == BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			desc[0].bindings = { uniformsBindingSetItem };
		}
		desc[1].bindings =
		{
			nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
			nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() )
		};
		if( rmw )
		{
			nvrhi::ITexture* prevTex = decalNormalsScratch.Get() != nullptr ? decalNormalsScratch.Get() : ( nvrhi::ITexture* )globalImages->flatNormalMap->GetTextureID();
			desc[1].bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 2, prevTex ) );
		}
		desc[2].bindings =
		{
			nvrhi::BindingSetItem::Sampler( 0, ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache ) ),
			nvrhi::BindingSetItem::Sampler( 1, ( nvrhi::ISampler* )GetImageAt( 1 )->GetSampler( samplerCache ) )
		};
	}
	// ---- END WP-DEC1 ----
	else if( type == BINDING_LAYOUT_TEXTURE_SKINNED_FOG )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache ) )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache );
		}

		// fog: 3 - written whole on every call ( see BINDING_LAYOUT_FORWARD )
		desc[3].bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
			nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
		};
	}
	else if( type == BINDING_LAYOUT_TEXGEN_FOG )
	{
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() )
			};
		}
		else
		{
			desc[1].bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
		}

		if( desc[2].bindings.empty() )
		{
			desc[2].bindings =
			{
				nvrhi::BindingSetItem::Sampler( 0, ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache ) )
			};
		}
		else
		{
			desc[2].bindings[0].resourceHandle = ( nvrhi::ISampler* )GetImageAt( 0 )->GetSampler( samplerCache );
		}

		// fog: 3 - written whole on every call ( see BINDING_LAYOUT_FORWARD )
		desc[3].bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
			nvrhi::BindingSetItem::Sampler( 5, commonPasses.m_LinearClampSampler )
		};
	}
	else if( type == BINDING_LAYOUT_INTERACTION_SM_FOG )
	{
		// renderparms: 0
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem
			};
		}
		else
		{
			desc[0].bindings[0] = uniformsBindingSetItem;
		}

		// materials: 1
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		// light projection: 2
		if( desc[2].bindings.empty() )
		{
			auto& bindings = desc[2].bindings;
			bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 5, ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 6, ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 7, R_ShadowCacheAtlasTexture() )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID();
			bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID();
			bindings[4].resourceHandle = R_ShadowCacheAtlasTexture();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}

		// fog: 4 - update in-place
		SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
	}
	else if( type == BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG )
	{
		// renderparms: 0
		if( desc[0].bindings.empty() )
		{
			desc[0].bindings =
			{
				uniformsBindingSetItem,
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, currentJointBuffer, nvrhi::Format::UNKNOWN, jointBufferRange )
			};
		}
		else
		{
			auto& bindings = desc[0].bindings;
			bindings[0] = uniformsBindingSetItem;
			bindings[1].resourceHandle = currentJointBuffer;
			bindings[1].range = jointBufferRange;
		}

		// materials: 1
		if( desc[1].bindings.empty() )
		{
			desc[1].bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 1, ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 2, ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID() )
			};
		}
		else
		{
			auto& bindings = desc[1].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 0 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 1 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 2 )->GetTextureID();
		}

		// light projection: 2
		if( desc[2].bindings.empty() )
		{
			auto& bindings = desc[2].bindings;
			bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 3, ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 4, ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 5, ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 6, ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID() ),
				nvrhi::BindingSetItem::Texture_SRV( 7, R_ShadowCacheAtlasTexture() )
			};
		}
		else
		{
			auto& bindings = desc[2].bindings;
			bindings[0].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 3 )->GetTextureID();
			bindings[1].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 4 )->GetTextureID();
			bindings[2].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 5 )->GetTextureID();
			bindings[3].resourceHandle = ( nvrhi::ITexture* )GetImageAt( 6 )->GetTextureID();
			bindings[4].resourceHandle = R_ShadowCacheAtlasTexture();
		}

		// samplers: 3
		if( R_UsePixelatedLook() )
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_PointWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_PointWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}
		else
		{
			if( desc[3].bindings.empty() )
			{
				auto& bindings = desc[3].bindings;
				bindings =
				{
					nvrhi::BindingSetItem::Sampler( 0, commonPasses.m_AnisotropicWrapSampler ),
					nvrhi::BindingSetItem::Sampler( 1, commonPasses.m_LinearBorderSampler ),
					nvrhi::BindingSetItem::Sampler( 2, commonPasses.m_LinearClampCompareSampler ),
					nvrhi::BindingSetItem::Sampler( 3, commonPasses.m_PointWrapSampler )  // blue noise
				};
			}
			else
			{
				auto& bindings = desc[3].bindings;
				bindings[0].resourceHandle = commonPasses.m_AnisotropicWrapSampler;
				bindings[1].resourceHandle = commonPasses.m_LinearBorderSampler;
				bindings[2].resourceHandle = commonPasses.m_LinearClampCompareSampler;
				bindings[3].resourceHandle = commonPasses.m_PointWrapSampler;
			}
		}

		// fog: 4 - update in-place
		SetFogBindingSetInPlace( desc[4], froxelFogParms, froxelVolume, commonPasses.m_LinearClampSampler );
	}
	else
	{
		common->FatalError( "Invalid binding set %d\n", renderProgManager.BindingLayoutType() );
	}
}

/*
=========================================================================================================

GL COMMANDS

=========================================================================================================
*/

/*
==================
idRenderBackend::EnsureBrdfConeLut

WP-R7 ( Wave 3B ): startup-integrated 32x32x8 RG16F 3D cone EnvBRDF LUT bound at t25.
Slices z=0..7 map cos(theta) = z/7 (micro-cavity openness V = 1 - z^2/49), using
Smith heightfield cone visibility at slice level and unoccluded GGX at z=0.
==================
*/
void idRenderBackend::EnsureBrdfConeLut()
{
	if( brdfConeLut || brdfConeLutTried )
	{
		return;
	}
	brdfConeLutTried = true;

	const int sizeX = 32;
	const int sizeY = 32;
	const int sizeZ = 8;
	const int sampleCount = 1024;

	idTempArray<halfFloat_t> texels( sizeX * sizeY * sizeZ * 2 );
	memset( texels.Ptr(), 0, sizeX * sizeY * sizeZ * 2 * sizeof( halfFloat_t ) );

	float occSlice[sizeZ];
	float aoSlice[sizeZ];
	for( int z = 0; z < sizeZ; z++ )
	{
		const float cosT = ( float )z / 7.0f;
		occSlice[z] = cosT * cosT;
		aoSlice[z] = 1.0f - occSlice[z];
	}

	auto radicalInverseVdC = []( uint32 bits ) -> float
	{
		bits = ( bits << 16u ) | ( bits >> 16u );
		bits = ( ( bits & 0x55555555u ) << 1u ) | ( ( bits & 0xAAAAAAAAu ) >> 1u );
		bits = ( ( bits & 0x33333333u ) << 2u ) | ( ( bits & 0xCCCCCCCCu ) >> 2u );
		bits = ( ( bits & 0x0F0F0F0Fu ) << 4u ) | ( ( bits & 0xF0F0F0F0u ) >> 4u );
		bits = ( ( bits & 0x00FF00FFu ) << 8u ) | ( ( bits & 0xFF00FF00u ) >> 8u );
		return float( bits ) * 2.3283064365386963e-10f;
	};

	float xi1Tab[sampleCount];
	float cosPhiTab[sampleCount];
	for( int i = 0; i < sampleCount; i++ )
	{
		const float xi0 = ( float )i / ( float )sampleCount;
		xi1Tab[i] = radicalInverseVdC( ( uint32 )i );
		cosPhiTab[i] = idMath::Cos( 2.0f * idMath::PI * xi0 );
	}

	float hxTab[sampleCount];
	float hzTab[sampleCount];

	for( int y = 0; y < sizeY; y++ )
	{
		const float roughness = Max( ( float )y / float( sizeY - 1 ), 1.0f / 512.0f );
		const float a = roughness * roughness;
		const double a2d = ( double )a * ( double )a;
		const float k = a * 0.5f;

		for( int i = 0; i < sampleCount; i++ )
		{
			const double xi1d = ( double )xi1Tab[i];
			const double denom = 1.0 + ( a2d - 1.0 ) * xi1d;
			const float ct = idMath::Sqrt( ( float )Max( 0.0, ( 1.0 - xi1d ) / denom ) );
			const float st = idMath::Sqrt( ( float )Max( 0.0, ( a2d * xi1d ) / denom ) );
			hxTab[i] = st * cosPhiTab[i];
			hzTab[i] = ct;
		}

		for( int x = 0; x < sizeX; x++ )
		{
			const float NdotV = Max( ( float )x / float( sizeX - 1 ), 1.0f / 512.0f );
			const float Vx = idMath::Sqrt( Max( 0.0f, 1.0f - NdotV * NdotV ) );
			const float Vz = NdotV;
			const float gV = NdotV / ( NdotV * ( 1.0f - k ) + k );

			float sumA[sizeZ - 1] = {};
			float sumB[sizeZ - 1] = {};

			for( int i = 0; i < sampleCount; i++ )
			{
				const float Hx = hxTab[i];
				const float Hz = hzTab[i];
				const float VdotH = Vx * Hx + Vz * Hz;
				const float NdotL = 2.0f * VdotH * Hz - Vz;

				if( NdotL > 0.0f && VdotH > 0.0f && Hz > 0.0f )
				{
					const float gL = NdotL / ( NdotL * ( 1.0f - k ) + k );
					const float G_Vis = ( gV * gL * VdotH ) / ( Hz * NdotV );
					const float omVH = Max( 0.0f, 1.0f - VdotH );
					const float omVH2 = omVH * omVH;
					const float Fc = omVH2 * omVH2 * omVH;
					const float dA = ( 1.0f - Fc ) * G_Vis;
					const float dB = Fc * G_Vis;

					sumA[0] += dA;
					sumB[0] += dB;

					const float tanT = idMath::Sqrt( Max( 0.0f, 1.0f - NdotL * NdotL ) ) / Max( NdotL, 1e-4f );
					for( int z = 1; z < sizeZ - 1; z++ )
					{
						const float w = aoSlice[z] / ( aoSlice[z] + occSlice[z] * tanT );
						sumA[z] += w * dA;
						sumB[z] += w * dB;
					}
				}
			}

			const float invSamples = 1.0f / ( float )sampleCount;
			for( int z = 0; z < sizeZ - 1; z++ )
			{
				float A = idMath::ClampFloat( 0.0f, 1.0f, sumA[z] * invSamples );
				float B = idMath::ClampFloat( 0.0f, 1.0f, sumB[z] * invSamples );
				const float sumAB = A + B;
				if( sumAB > 1.0f )
				{
					const float invSum = 1.0f / sumAB;
					A *= invSum;
					B *= invSum;
				}
				const int idx = ( ( z * sizeY + y ) * sizeX + x ) * 2;
				texels[idx + 0] = F32toF16( A );
				texels[idx + 1] = F32toF16( B );
			}
			// z = sizeZ - 1 stays (0, 0)
		}
	}

	nvrhi::TextureDesc lutDesc;
	lutDesc.dimension = nvrhi::TextureDimension::Texture3D;
	lutDesc.width = sizeX;
	lutDesc.height = sizeY;
	lutDesc.depth = sizeZ;
	lutDesc.mipLevels = 1;
	lutDesc.format = nvrhi::Format::RG16_FLOAT;
	lutDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	lutDesc.keepInitialState = true;
	lutDesc.debugName = "BrdfConeLut";
	brdfConeLut = deviceManager->GetDevice()->createTexture( lutDesc );
	if( brdfConeLut )
	{
		commandList->writeTexture( brdfConeLut, 0, 0, texels.Ptr(), sizeX * 2 * sizeof( halfFloat_t ), sizeX * sizeY * 2 * sizeof( halfFloat_t ) );
	}
	else
	{
		common->Warning( "idRenderBackend::EnsureBrdfConeLut: failed to create BrdfConeLut texture\n" );
	}
}

/*
==================
idRenderBackend::GL_StartFrame
==================
*/
void idRenderBackend::GL_StartFrame()
{
	OPTICK_EVENT( "StartFrame" );

	// fetch GPU timer queries of last frame
	renderLog.FetchGPUTimers( pc );

	deviceManager->BeginFrame();

	extern idCVar r_ssr;
	extern idCVar r_ppr;
	SsrRtPass::BeginBackendFrame( ssrRtPass, tr.frameCount, ( r_ssr.GetBool() || r_ppr.GetBool() ) && r_ssrRtFallback.GetBool() );

#if defined( USE_AMD_ALLOCATOR )
	idImage::EmptyGarbage();
#endif

	commandList->open();
	fhImmediateMode::StartFrame();	//puncho - Phase 2C K5 fix1: the frame's debug draws from the immediate buffer's start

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

	// S6: start each frame's command list with clean cached graphics state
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

	// update jitter for perspective matrix
	taaPass->AdvanceFrame();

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
========================
idRenderBackend::GL_Clear
========================
*/
void idRenderBackend::GL_Clear( bool color, bool depth, bool stencil, byte stencilValue, float r, float g, float b, float a, bool clearHDR, bool clearVR, const int stereoEye )
{
	nvrhi::IFramebuffer* framebuffer = Framebuffer::GetActiveFramebuffer()->GetApiObject();

	nvrhi::Color colorValue( r, g, b, a );

	if( color )
	{
		nvrhi::utils::ClearColorAttachment( commandList, framebuffer, 0, colorValue );
	}

	if( clearHDR )
	{
		nvrhi::utils::ClearColorAttachment( commandList, globalFramebuffers.hdrFBO->GetApiObject(), 0, colorValue );
		nvrhi::utils::ClearColorAttachment( commandList, globalFramebuffers.ldrFBO->GetApiObject(), 0, colorValue );
	}

	if( depth || stencil )
	{
		// make sure both depth and stencil are handled

		const nvrhi::FramebufferAttachment& attDepth = framebuffer->getDesc().depthAttachment;
		if( attDepth.texture )
		{
#if ID_REVERSED_Z
			// clear to the far plane of the attachment's own convention ( the shadow maps are
			// cleared elsewhere, to 1.0 )
			const float clearDepth = R_IsReversedDepth( Framebuffer::GetActiveFramebuffer() ) ? DEPTH_CONVENTION_CLEAR : 1.0f;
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
idRenderBackend::CheckCVars

See if some cvars that we watch have changed
=============
*/
void idRenderBackend::CheckCVars()
{
	// ---- TRACK K ( WP-K1 ): the colour LUT latches its cvars and rebuilds its table here, at the frame's still point ----
	colorLut.Update();
	// ---- END TRACK K ----
	R_SsrRtPublish();

	// TODO remove, gamma stuff doesn't work and isn't used using the latest Nvidia drivers
	if( r_gamma.IsModified() || r_brightness.IsModified() )
	{
		r_gamma.ClearModified();
		r_brightness.ClearModified();
		R_SetColorMappings();
	}

	// SRS - support dynamic changes to vsync setting
	if( r_swapInterval.IsModified() )
	{
		r_swapInterval.ClearModified();
		deviceManager->SetVsyncEnabled( r_swapInterval.GetInteger() );
	}

	// retro rendering & pixelated texture look
	const bool renderModeChanged = r_renderMode.IsModified();
	const bool pixelLookChanged = image_pixelLook.IsModified();
	if( renderModeChanged || pixelLookChanged )
	{
		r_renderMode.ClearModified();
		image_pixelLook.ClearModified();
		for( int i = 0; i < globalImages->images.Num(); i++ )
		{
			idImage* image = globalImages->images[i];
			if( image != NULL )
			{
				image->SetSampler( nullptr );
			}
		}
		if( renderModeChanged )
		{
			// clear caches because PSX rendering will use nearest texture filtering instead of linear
			ClearCaches();
		}
		else
		{
			DropBindingSets();
			samplerCache.Clear();
		}
	}

	// ---- TRACK J ( WP-J28 ) ----
	// binding sets hold strong references to the textures they bind, so after a light-grid atlas reload the sets of the
	// old textures are dropped
	if( R_TakeLightGridReloadFlag() )
	{
		DropBindingSets();
		SsrRtInvalidateImages();
		if( volumetricFogPass )
		{
			volumetricFogPass->InvalidateInjectSets();
		}
	}
	// WP-J29 ( review Opus 8, Neon 5 b, Neon's third read ): each frame, a light sets' area whose baked atlas is another texture
	// than it was filled from drops the old one and its binding set ( an area not seen since kept the old texture ); it fills
	// again at its next view
	{
		extern void R_LightSetsDropBaseReferences();
		R_LightSetsDropBaseReferences();
	}
	// ---- END TRACK J ----
	// anisotropic filtering ( the System Options panel's Texture Filtering row, the owner's word 2026-11-28 ): read where an
	// image's sampler is made ( idImage::CreateSampler ), so a change makes every loaded image's sampler again, and the
	// binding sets and cached samplers that hold the old ones are dropped ( the GPU keeps what frames in flight still use )
	if( r_maxAnisotropicFiltering.IsModified() )
	{
		r_maxAnisotropicFiltering.ClearModified();
		for( int i = 0; i < globalImages->images.Num(); i++ )
		{
			idImage* image = globalImages->images[i];
			if( image != NULL && image->IsLoaded() )
			{
				image->CreateSampler();
			}
		}
		bindingCache.Clear();
		samplerCache.Clear();
	}

	// the lit, ambient and shader passes bind the common anisotropic samplers ( made at 16 in CommonRenderPasses::Init ), not
	// the images' own: they follow the same value, made again whenever theirs differs ( after a change, and after Init made
	// them again at 16 on a restart ); the binding sets that hold the old ones are dropped
	const float anisotropy = ( float )idMath::ClampInt( 1, 16, r_maxAnisotropicFiltering.GetInteger() );
	if( commonPasses.m_AnisotropicWrapSampler && commonPasses.m_AnisotropicWrapSampler->getDesc().maxAnisotropy != anisotropy )
	{
		nvrhi::IDevice* device = deviceManager->GetDevice();
		nvrhi::SamplerDesc wrapDesc = commonPasses.m_AnisotropicWrapSampler->getDesc();
		commonPasses.m_AnisotropicWrapSampler = device->createSampler( wrapDesc.setMaxAnisotropy( anisotropy ) );
		if( commonPasses.m_AnisotropicClampEdgeSampler )
		{
			nvrhi::SamplerDesc edgeDesc = commonPasses.m_AnisotropicClampEdgeSampler->getDesc();
			commonPasses.m_AnisotropicClampEdgeSampler = device->createSampler( edgeDesc.setMaxAnisotropy( anisotropy ) );
		}
		bindingCache.Clear();
	}
}

/*
=============
idRenderBackend::MsaaClearCaches

TRACK J ( WP-J17 ): MSAA's resolve objects forgotten ( ClearCaches, Init ): found and made again at their next use
=============
*/
void idRenderBackend::MsaaClearCaches()
{
	msaaShadersFound = false;
	msaaResolveVS = nullptr;
	for( int c = 0; c < 3; c++ )
	{
		msaaDepthResolvePS[c] = nullptr;
		msaaDepthResolvePipeline[c] = nullptr;
		msaaDepthResolvePipelineFailed[c] = false;
		for( int i = 0; i < 2; i++ )
		{
			msaaResolvePS[c][i] = nullptr;
			msaaResolvePipeline[c][i] = nullptr;
			msaaResolvePipelineFailed[c][i] = false;
			msaaCopyPS[c][i] = nullptr;
			msaaCopyPipeline[c][i] = nullptr;
			msaaCopyPipelineFailed[c][i] = false;
		}
	}
	msaaResolveLayout = nullptr;
	msaaDepthResolveLayout = nullptr;
	msaaCopyTarget = NULL;		// deleted with the framebuffer list
	msaaDepthResolveTarget = NULL;
	msaaActive = false;
	ssrColorPrebuiltMips = 0;
	depthFillMask = 0;
	msaaDepthOnlyEligible = false;
}

/*
=============
idRenderBackend::DropBindingSets

WP-L1: Clears cached binding sets, drops active binding-set slot references so freed
resources are released promptly, and resets cached graphics state.
=============
*/
void idRenderBackend::DropBindingSets()
{
	bindingCache.Clear();
	if( fxVolumePass )
	{
		fxVolumePass->ClearBindingCache();
	}
	for( int i = 0; i < currentBindingSets.Num(); i++ )
	{
		currentBindingSets[i] = nullptr;
	}
	ResetGraphicsStateCache();
}

/*
=============
idRenderBackend::ClearCaches

Clear cached pipeline data when framebuffers get updated or images are reloaded.
A pipeline holds no image: a level load, which makes no framebuffer anew, keeps them ( their keys hold framebuffers by pointer )
=============
*/
void idRenderBackend::ClearCaches( bool keepPipelines )
{
	if( keepPipelines )
	{
		pipelineCache.WriteList( false );
	}
	else
	{
		pipelineCache.Clear();
	}
	bindingCache.Clear();
	samplerCache.Clear();

	if( hiZGenPass )
	{
		delete hiZGenPass;
		hiZGenPass = nullptr;
	}
	hiZCleared = false;

	// ---- GTAO ( 2026-12-03 ) ----
	if( gtaoPass )
	{
		delete gtaoPass;
		gtaoPass = nullptr;
	}
	aoDumpStaging = nullptr;		// an aoDump not yet read is dropped with the images
	aoDumpFrame = -1;
	aoDumpIsRGBA8 = false;
	// ---- GTAO end ----
	// ---- WP-DEC1 ( Wave 3A / H5 ) ----
	decalNormalsScratch = nullptr;
	// ---- END WP-DEC1 ----

	// ---- TRACK S: release the shadow cache's copy pipeline ----
	ShadowCacheClearCaches();
	// ---- END TRACK S ----
	// ---- TRACK F: release the light-list buffers ----
	LightListReleaseBuffers();
	// ---- END TRACK F ----
	// ---- TRACK V: delete the volumetric fog pass ----
	if( volumetricFogPass )
	{
		delete volumetricFogPass;
		volumetricFogPass = nullptr;
	}
	// the fog set binds the dummy again; before the first frame there is none yet and GL_StartFrame sets it
	froxelVolume = froxelDummyVolume;
	// ---- END TRACK V ----
	// ---- TRACK L ( WP-L1 ) ----
	if( lightFroxelPass )
	{
		delete lightFroxelPass;
		lightFroxelPass = nullptr;
	}
	lightFroxelRows = lightFroxelDummyRows.Get();
	lightFroxelAtlas = lightFroxelDummyAtlas.Get();
	currentInteractionLightFroxelRow = 0;
	// ---- END TRACK L ----

	// ---- TRACK G: delete the bloom pass before the tonemap pass it feeds; the tonemap pass dies in this same
	// function below, so its SetBloomPass( NULL ) is not needed here ----
	if( bloomPass )
	{
		delete bloomPass;
		bloomPass = nullptr;
	}
	// ---- END TRACK G ----

	if( toneMapPass )
	{
		delete toneMapPass;
		toneMapPass = nullptr;
	}

	if( taaPass )
	{
		delete taaPass;
		taaPass = nullptr;
	}

	// ---- TRACK J ( WP-J32 ): the shrink's images are the window's size and its sets name the scene's images ----
	if( supersamplePass )
	{
		delete supersamplePass;
		supersamplePass = nullptr;
	}
	// ---- WP-PPR0..2 ( Wave 3C ): delete before SsrPass so cached binding sets release cleanly ----
	pprOpaqueView = false;
	pprTranslucentView = false;
	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	if( pprPass )
	{
		delete pprPass;
		pprPass = nullptr;
	}
	// ---- END WP-PPR0..2 ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ): release FrostPass, _mirrorRender0 target, and refract texture aliases ----
	refractSceneTex = nullptr;
	refractFrostTex = nullptr;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	heroMirrorUsedThisFrame = false;
	heroMirrorIdleFrames = -1;
	if( globalImages != NULL )
	{
		Framebuffer::ReleaseCaptureTarget( globalImages->GetImage( "_mirrorRender0" ), true, false );
	}
	if( frostPass )
	{
		delete frostPass;
		frostPass = nullptr;
	}
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-R8 ( Wave 4D ) ----
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();
	if( avboitPass )
	{
		delete avboitPass;
		avboitPass = nullptr;
	}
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
	// ---- GX1 ----
	if( clothPass )
	{
		delete clothPass;
		clothPass = nullptr;
	}
	// ---- END GX1 ----
	// ---- TRACK K ( WP-K4 ): its sets name the scene's images, which a resize makes again ----
	SsrRtClearSsrCache();
	if( ssrPass )
	{
		delete ssrPass;
		ssrPass = nullptr;
	}
	// WP-K6 ( Neon's review, 2 ): the sets in hand may name the pass's images; the blood's last chain is gone with it
	for( int i = 0; i < currentBindingSets.Num(); i++ )
	{
		currentBindingSets[i] = nullptr;
	}
	ssrBloodChain = NULL;
	ssrBloodChainLast = NULL;
	bloodViewCached = NULL;
	bloodPrevClipComputed = false;
	bloodPrevClipIsPreTrans = false;
	portalSkyCaptured = false;
	portalSkyValid = false;
	ResetGraphicsStateCache();
	// ---- TRACK K end ----
	ssBloomView = false;
	ssBloomMask = NULL;
	ssBloomDepth = NULL;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J17 ): MSAA's resolve and copy: their pipelines name framebuffers a resize makes again; the shaders
	// are found and the pipelines made again at their next use ----
	MsaaClearCaches();
	ObjMvClearCaches();
	// ---- END TRACK J ----

	currentVertexBuffer = nullptr;
	currentIndexBuffer = nullptr;
	currentJointBuffer = nullptr;
	currentIndexOffset = -1;
	currentIndexFormat = nvrhi::Format::R16_UINT;
	currentVertexOffset = -1;
	currentBindingLayout = nullptr;
	currentPipeline = nullptr;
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
}

void idRenderBackend::InvalidateBoundImageSlot( int unit )
{
	if( unit >= 0 && unit < prevContext.imageParms.Num() )
	{
		prevContext.imageParms[unit] = NULL;
	}
	prevBindingLayoutType = -1;
}

/*
============================================================================

RENDER BACK END THREAD FUNCTIONS

============================================================================
*/

/*
=============
idRenderBackend::DrawFlickerBox
=============
*/
void idRenderBackend::DrawFlickerBox()
{
	if( !r_drawFlickerBox.GetBool() )
	{
		return;
	}
	//if( tr.frameCount & 1 )
	//{
	//	glClearColor( 1, 0, 0, 1 );
	//}
	//else
	//{
	//	glClearColor( 0, 1, 0, 1 );
	//}
	//glScissor( 0, 0, 256, 256 );
	//glClear( GL_COLOR_BUFFER_BIT );
}

/*
=============
R_DebugClearColor

TRACK J ( WP-J17 ): the colour the frame's debug clear takes ( r_clear, and r_singleArea and r_showOverDraw, which turn it
on ), false where it is off; SetBuffer clears _hdr and _ldr with it, and a multisampled main view its multisampled colour,
so the debug colour shows there too ( phase B )
=============
*/
bool R_DebugClearColor( float rgba[4] )
{
	if( !( r_clear.GetFloat() || idStr::Length( r_clear.GetString() ) != 1 || r_singleArea.GetBool() || r_showOverDraw.GetBool() ) )
	{
		return false;
	}
	float c[3];
	rgba[3] = 1.0f;
	if( sscanf( r_clear.GetString(), "%f %f %f", &c[0], &c[1], &c[2] ) == 3 )
	{
		rgba[0] = c[0];
		rgba[1] = c[1];
		rgba[2] = c[2];
	}
	else if( r_clear.GetInteger() == 2 )
	{
		rgba[0] = rgba[1] = rgba[2] = 0.0f;
	}
	else if( r_showOverDraw.GetBool() )
	{
		rgba[0] = rgba[1] = rgba[2] = 1.0f;
	}
	else
	{
		rgba[0] = 0.4f;
		rgba[1] = 0.0f;
		rgba[2] = 0.25f;
	}
	return true;
}

/*
=============
idRenderBackend::SetBuffer
=============
*/
void idRenderBackend::SetBuffer( const void* data )
{
	// see which draw buffer we want to render the frame to

	const setBufferCommand_t* cmd = ( const setBufferCommand_t* )data;

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "SetBuffer" );

	renderLog.OpenMainBlock( MRB_BEGIN_DRAWING_VIEW );
	renderLog.OpenBlock( "Render_SetBuffer" );

	currentScissor.Clear();
	currentScissor.AddPoint( 0, 0 );
	currentScissor.AddPoint( renderSystem->GetWidth(), renderSystem->GetHeight() );

	// clear screen for debugging
	// automatically enable this with several other debug tools
	// that might leave unrendered portions of the screen
	float debugClear[4];
	if( R_DebugClearColor( debugClear ) )		// TRACK J ( WP-J17 ): the colour chosen as before, by one function
	{
		OPTICK_GPU_EVENT( "Render_ClearBuffer" );

		GL_Clear( true, false, false, 0, debugClear[0], debugClear[1], debugClear[2], debugClear[3], true, true );
		swapchainNeedsBlit = true;
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
}


/*
=============
idRenderBackend::idRenderBackend
=============
*/
idRenderBackend::idRenderBackend()
{
	//puncho
	concurrencyStats = false;
	passStartMicroSec = 0;
	passStartDraws = 0;
	currentPass = BP_START;
	shadowAtlasFailedHighWater = 0;
	// ---- TRACK S: shadow cache ----
	shadowCacheTargetSerial = 0;
	shadowCacheCopyInstanceCapacity = 0;
	memset( shadowCacheBuilt, 0, sizeof( shadowCacheBuilt ) );
	shadowCacheMisses = 0;
	shadowCacheHeals = 0;
	memset( shadowCacheMissed, 0, sizeof( shadowCacheMissed ) );
	shadowCacheNumMarks = 0;		// S5
	shadowCacheDebugFrame = 0;
	shadowCacheDebugWasOn = false;
	shadowCacheDirectSampleView = false;
	shadowCacheAtlasViewTex = nullptr;
	shadowAtlasClearedTex = nullptr;
	// ---- END TRACK S ----
	// ---- TRACK F: light lists ( the handles construct themselves empty ) ----
	lightListTileBitsWords = 0;
	lightListPoolWords = 0;		//puncho - R5 join
	lightListHeatmapColor = NULL;
	lightDiffPassA = false;
	forwardTranslucent = false;
	lightDiffHasReadout = false;
	lightDiffShowColor = NULL;
	lightDiffFrame = 0;
	lightDiffViewFrame = -1;
	lightDiffMean = 0.0f;
	lightDiffMax = 0.0f;
	lightDiffLegacyMean = 0.0f;
	for( int i = 0; i < 3; i++ )
	{
		lightDiffStagingFrame[i] = -1;
	}
	// ---- END TRACK F ----
	hiZGenPass = nullptr;
	gtaoPass = nullptr;		// GTAO ( 2026-12-03 )
	aoDumpStaging = nullptr;
	aoDumpFrame = -1;
	aoDumpIsRGBA8 = false;
	gtaoBentNormalForView = false;
	aoImageIsRgba8ForView = false;
	brdfConeLutTried = false;
	volumetricFogPass = nullptr;
	lightFroxelPass = nullptr;	// TRACK L ( WP-L1 )
	lightFroxelRows = nullptr;
	lightFroxelAtlas = nullptr;
	currentInteractionLightFroxelRow = 0;
	bloomPass = nullptr;		// TRACK G: the bloom pass; GL_StartFrame makes it while r_bloom is on
	// ---- TRACK J ( WP-J32 ): the shrink, made by GL_StartFrame only while the images are above the window's size; the
	// bloom's inputs of a scaled view, set after its shrink ----
	supersamplePass = nullptr;
	ssBloomView = false;
	ssBloomMask = NULL;
	ssBloomDepth = NULL;
	// ---- TRACK K ( WP-K4 ) ----
	ssrPass = nullptr;
	ssrRtPass = nullptr;
	ssrView = false;
	ssrCensusView = false;
	ssrRoughSurf = false;
	ssrChainView = false;		// WP-K6
	ssrBloodChain = NULL;		// WP-K6
	ssrBloodChainLast = NULL;	// WP-K6
	bloodViewCached = NULL;
	bloodPrevClipComputed = false;
	bloodPrevClipIsPreTrans = false;
	ssrFrameIndex = 0;
	// ---- TRACK K end ----
	// ---- WP-PPR0..2 ( Wave 3C ) ----
	pprPass = nullptr;
	pprOpaqueView = false;
	pprTranslucentView = false;
	// ---- END WP-PPR0..2 ----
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
	froxelFogParmsWindowWritten = false;
	// ---- TRACK J ( WP-J17 ) ----
	MsaaClearCaches();
	ObjMvClearCaches();
	msaaLastSamples = 1;
	msaaLastSeeded = false;
	msaaLastDepthResolved = false;
	msaaSubviewDrew = false;
	msaaSubviewRect.Clear();
	// ---- END TRACK J ----
	msaaDepthOnlyEligible = false;
	swapchainNeedsBlit = false;
	hiZCleared = false;
	hiZForceAllMips = false;
	shadowCacheDirectSampleView = false;
	shadowCacheAtlasViewTex = nullptr;
	shadowAtlasClearedTex = nullptr;
	taaResolvedThisView = false;
	ssSceneCopyBound = false;
	// ---- END TRACK J ----
	portalSkyCaptured = false;		// TRACK K ( review K-b, stage 2, 4 )
	portalSkyValid = false;
	portalSkyStage = false;
	glowGateView = false;		// WP-J21: set for each view where it binds _hdr
	glowMaskWritten = false;
	glowMaskCleared = false;
	glowMaskRect.Clear();
	ssrColorPrebuiltMips = 0;
	ssrColorCapturedPreTrans = false;
	pprPrevCapturedPreTrans = false;
	froxelFogAppliedThisView = false;
	prevFillGbufferSvc = -1;
	froxelGlowView = false;		// WP-J21: set by the fog's apply
	froxelNoGlowVolume = NULL;
	viewHistoryCut = false;
	froxelFogTranslucent = false;	// TRACK V ( V5 )
	froxelFogLightsTaken = false;	// TRACK V ( V5 )

	// ---- TRACK T ( WP-T1 ) ----
	softParticleDepthValid = false;
	alphaTestExtParmsDirty = false;
	// ---- END TRACK T ----
	// ---- MS ( S-b1 EXT ) ----
	shadingExtView = false;
	shadingDefView = false;
	// ---- END MS ----
	// ---- WP-RETRO ( Wave 1A ) ----
	shadingRetroView = false;
	// ---- END WP-RETRO ----
	// ---- WP-PPR0..2 ( Wave 3C ) ----
	pprOpaqueView = false;
	pprTranslucentView = false;
	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	// ---- END WP-PPR0..2 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) ----
	sssProfilesBuffer = nullptr;
	sssDummyBuffer = nullptr;
	sssViewMaterials.Clear();
	// ---- END WP-SSS0/1 + WP-J14 ----

	currentVertexBuffer = nullptr;
	currentIndexBuffer = nullptr;
	currentJointBuffer = nullptr;
	currentVertexOffset = 0;
	currentIndexOffset = 0;
	currentIndexFormat = nvrhi::Format::R16_UINT;
	currentJointOffset = 0;

	memset( &glConfig, 0, sizeof( glConfig ) );

	glConfig.uniformBufferOffsetAlignment = 256;
}

/*
=============
idRenderBackend::~idRenderBackend
=============
*/
idRenderBackend::~idRenderBackend()
{

}

/*
====================
R_MakeStereoRenderImage
====================
*/
static void R_MakeStereoRenderImage( idImage* image )
{
	idImageOpts	opts;
	opts.width = renderSystem->GetWidth();
	opts.height = renderSystem->GetHeight();
	opts.numLevels = 1;
	opts.format = FMT_RGBA8;
	image->AllocImage( opts, TF_LINEAR, TR_CLAMP );
}

/*
====================
idRenderBackend::StereoRenderExecuteBackEndCommands

Renders the draw list twice, with slight modifications for left eye / right eye
====================
*/
void idRenderBackend::StereoRenderExecuteBackEndCommands( const emptyCommand_t* const allCmds )
{
}

void idRenderBackend::ImGui_RenderDrawLists( ImDrawData* draw_data )
{
	if( draw_data->CmdListsCount == 0 )
	{
		// Nothing to do.
		return;
	}

	tr.guiModel->EmitImGui( draw_data );
}

/*
====================
idRenderBackend::ResizeImages
====================
*/
void idRenderBackend::ResizeImages()
{
	glimpParms_t parms;

	parms.width = glConfig.nativeScreenWidth;
	parms.height = glConfig.nativeScreenHeight;
	parms.multiSamples = glConfig.multisamples;

	deviceManager->UpdateWindowSize( parms );
}

void idRenderBackend::SetCurrentImage( idImage* image )
{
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

	context.imageParms[context.currentImageParm] = image;
}

idImage* idRenderBackend::GetCurrentImage()
{
	return context.imageParms[context.currentImageParm];
}

idImage* idRenderBackend::GetImageAt( int index )
{
	return context.imageParms[index];
}

int idRenderBackend::GetNumRenderPrograms()
{
	return renderProgManager.renderProgs.Num();
}

idStr idRenderBackend::GetRenderProgramId( int index )
{
	if( index < 0 || index >= renderProgManager.renderProgs.Num() )
	{
		return "";
	}
	const auto& prog = renderProgManager.renderProgs[index];
	idStr id = prog.name;
	if( prog.vertexShaderIndex >= 0 && prog.vertexShaderIndex < renderProgManager.shaders.Num() )
	{
		id += "|v:";
		id += renderProgManager.shaders[prog.vertexShaderIndex].name;
		id += renderProgManager.shaders[prog.vertexShaderIndex].nameOutSuffix;
	}
	if( prog.fragmentShaderIndex >= 0 && prog.fragmentShaderIndex < renderProgManager.shaders.Num() )
	{
		id += "|f:";
		id += renderProgManager.shaders[prog.fragmentShaderIndex].name;
		id += renderProgManager.shaders[prog.fragmentShaderIndex].nameOutSuffix;
	}
	id += va( "|%d", ( int )prog.bindingLayoutType );
	return id;
}

void idRenderBackend::ResetPipelineCache()
{
	pipelineCache.Clear();
	commonPasses.ResetPipelines();
	// ---- TRACK S: the shadow cache's copy pipeline holds the old shaders too ----
	ShadowCacheClearCaches();
	// ---- END TRACK S ----
	// ---- TRACK J ( WP-J17 ): and MSAA's resolve and copy ( reloadShaders; found and made again at their next use ) ----
	MsaaClearCaches();
	ObjMvClearCaches();
	// ---- END TRACK J ----
	// ---- TRACK F: and the heatmap's; DBG_LightLists makes them again at its next use ----
	lightListHeatmapVS = nullptr;
	lightListHeatmapPS = nullptr;
	lightListHeatmapPipeline = nullptr;
	lightDiffVS = nullptr;
	lightDiffPS = nullptr;
	lightDiffShowPipeline = nullptr;
	lightDiffReducePipeline = nullptr;
	// ---- END TRACK F ----
	// ---- TRACK J ( WP-J29, review 16 ): and the light sets' mix ( RenderWorld_lightsets.cpp ), found again at its next use ----
	extern void R_LightSetsResetPrograms();
	R_LightSetsResetPrograms();
	// ---- END TRACK J ----
	if( hiZGenPass )
	{
		delete hiZGenPass;
		hiZGenPass = nullptr;
	}
	hiZCleared = false;
	if( gtaoPass )
	{
		delete gtaoPass;
		gtaoPass = nullptr;
	}
	aoDumpStaging = nullptr;
	aoDumpFrame = -1;
	aoDumpIsRGBA8 = false;
	decalNormalsScratch = nullptr;
	if( volumetricFogPass )
	{
		delete volumetricFogPass;
		volumetricFogPass = nullptr;
	}
	froxelVolume = froxelDummyVolume;
	froxelNoGlowVolume = NULL;
	froxelGlowView = false;
	if( lightFroxelPass )
	{
		lightFroxelPass->ResetPipelines();
	}
	if( bloomPass )
	{
		delete bloomPass;
		bloomPass = nullptr;
	}
	if( toneMapPass )
	{
		delete toneMapPass;
		toneMapPass = nullptr;
	}
	if( taaPass )
	{
		delete taaPass;
		taaPass = nullptr;
	}
	if( supersamplePass )
	{
		delete supersamplePass;
		supersamplePass = nullptr;
	}
	pprOpaqueView = false;
	pprTranslucentView = false;
	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	if( pprPass )
	{
		delete pprPass;
		pprPass = nullptr;
	}
	refractSceneTex = nullptr;
	refractFrostTex = nullptr;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	if( frostPass )
	{
		delete frostPass;
		frostPass = nullptr;
	}
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();
	if( avboitPass )
	{
		delete avboitPass;
		avboitPass = nullptr;
	}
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
	// ---- GX1 ----
	if( clothPass )
	{
		delete clothPass;
		clothPass = nullptr;
	}
	// ---- END GX1 ----
	SsrRtClearSsrCache();
	if( ssrPass )
	{
		delete ssrPass;
		ssrPass = nullptr;
	}
	if( ssrRtPass )
	{
		ssrRtPass->ResetPipelines();
	}
	ssrBloodChain = NULL;
	ssrBloodChainLast = NULL;
	bloodViewCached = NULL;
	bloodPrevClipComputed = false;
	bloodPrevClipIsPreTrans = false;
	portalSkyCaptured = false;
	portalSkyValid = false;
	ssBloomView = false;
	ssBloomMask = NULL;
	ssBloomDepth = NULL;
	DropBindingSets();
}

/*
==================
idRenderBackend::RB_UploadSssProfiles

WP-SSS0 ( Wave 4B ): lazily creates the 64x64B SssProfiles SSBO (t27) and uploads unique subsurface
profiles used in the active 3D view (0 B / 0 us when no MF_SSS surface is visible or both cvars are 0).
==================
*/
nvrhi::IBuffer* idRenderBackend::GetSssProfileBuffer()
{
	if( sssProfilesBuffer != nullptr )
	{
		return sssProfilesBuffer.Get();
	}
	if( sssDummyBuffer == nullptr )
	{
		nvrhi::BufferDesc desc;
		desc.byteSize = sizeof( sssProfile_t );
		desc.structStride = sizeof( sssProfile_t );
		desc.debugName = "SssDummyProfile";
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		sssDummyBuffer = deviceManager->GetDevice()->createBuffer( desc );
		sssProfile_t zeroProf;
		memset( &zeroProf, 0, sizeof( zeroProf ) );
		commandList->writeBuffer( sssDummyBuffer, &zeroProf, sizeof( zeroProf ) );
	}
	return sssDummyBuffer.Get();
}

void idRenderBackend::RB_UploadSssProfiles( const viewDef_t* _viewDef )
{
	sssViewMaterials.Clear();
	if( _viewDef == NULL || !_viewDef->hasSssSurfaces || ( !r_sss.GetBool() && !r_transmission.GetBool() ) )
	{
		return;
	}

	if( sssProfilesBuffer == nullptr )
	{
		nvrhi::BufferDesc desc;
		desc.byteSize = ( uint64_t )MAX_SSS_PROFILES * sizeof( sssProfile_t );
		desc.structStride = sizeof( sssProfile_t );
		desc.debugName = "SssProfiles";
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		sssProfilesBuffer = deviceManager->GetDevice()->createBuffer( desc );
	}

	sssProfile_t profiles[MAX_SSS_PROFILES];
	memset( profiles, 0, sizeof( profiles ) );
	sssViewMaterials.Append( NULL );		// slot 0: inactive sentinel; 1-based IDs live in 1..63

	if( r_sss.GetBool() && _viewDef->drawSurfs != NULL && _viewDef->numDrawSurfs > 0 )
	{
		for( int i = 0; i < _viewDef->numDrawSurfs; i++ )
		{
			const drawSurf_t* surf = _viewDef->drawSurfs[i];
			if( surf == NULL || surf->material == NULL )
			{
				continue;
			}
			const idMaterial* mat = surf->material;
			if( !mat->HasSubsurface() )
			{
				continue;
			}
			bool found = false;
			for( int k = 1; k < sssViewMaterials.Num(); k++ )
			{
				if( sssViewMaterials[k] == mat )
				{
					found = true;
					break;
				}
			}
			if( !found )
			{
				if( sssViewMaterials.Num() < MAX_SSS_PROFILES )
				{
					profiles[sssViewMaterials.Num()] = mat->GetSssProfile();
					sssViewMaterials.Append( mat );
				}
				else
				{
					static bool warnedOverflow = false;
					if( !warnedOverflow )
					{
						warnedOverflow = true;
						common->Warning( "RB_UploadSssProfiles: more than %d distinct subsurface materials in view; excess fall back", MAX_SSS_PROFILES - 1 );
					}
					break;
				}
			}
		}
	}

	commandList->writeBuffer( sssProfilesBuffer, profiles, sizeof( profiles ) );
}

void idRenderBackend::SsrRtInvalidateWorld( const idRenderWorldLocal* world )
{
	SsrRtPass::QueueInvalidateWorld( world );
}

void idRenderBackend::SsrRtInvalidateImages()
{
	SsrRtPass::QueueInvalidateImages();
}

void idRenderBackend::SsrRtInvalidateModel( uint64 modelId, uint32 geomGen )
{
	SsrRtPass::QueueInvalidateModel( modelId, geomGen );
}

void idRenderBackend::SsrRtClearSsrCache()
{
	if( ssrRtPass != nullptr )
	{
		ssrRtPass->ClearSsrSetCache();
	}
}

