/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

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

===========================================================================
*/
#include <precompiled.h>
#pragma hdrstop

#include "SsrRtPass.h"
#include "VolumetricFogPass.h"
#include "../RenderWorld_local.h"
#include "../Model_local.h"
#include "../RenderBackend.h"
#include "sys/DeviceManager.h"

#include <nvrhi/utils.h>
#include <algorithm>
#include <atomic>
#include <limits.h>
#include <new>

#include "SsrRtPass_local.h"

// CVars defined for WP-RTSSR (declared extern in RenderCommon.h)
idCVar r_ssrRtFallback( "r_ssrRtFallback", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "WP-RTSSR: fall back to VK_KHR_ray_query tracing when screen-space reflections miss or have low confidence" );
idCVar r_ssrRtMaxRoughness( "r_ssrRtMaxRoughness", "0.60", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-RTSSR: maximum surface roughness eligible for RT reflection fallback (0..1)", 0.0f, 1.0f );
idCVar r_ssrRtConfThreshold( "r_ssrRtConfThreshold", "0.85", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-RTSSR: SSR confidence below this value triggers RT fallback blending (0.05..1)", 0.05f, 1.0f );
idCVar r_ssrRtDebug( "r_ssrRtDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-RTSSR debug overlay: 0=off, 1=source mask (green=SSR, magenta=RT hit, blue=RT miss), 2=force RT on all smooth pixels, 3=RT hit normals", 0, 3 );
// no extern in RenderCommon.h: r_ssrRays and r_pprRays are read by RenderBackend.cpp ( local externs ), the rest here
idCVar r_ssrRays( "r_ssrRays", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "a test ( 2026-12-13 ): 1 = surfaces with the keyword ssr take their whole reflection from the ray-traced fill and the screen-space trace is not run; with r_pprRays 1 every opaque reflection is then ray-traced. Needs r_ssrRtFallback 1 and ray tracing; in a frame the fill cannot run the tagged pixels keep the probe. Read by RenderBackend.cpp" );
idCVar r_pprRays( "r_pprRays", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "planar floors ( keyword ppr ) where the ray-traced fill can run: 1 = their whole reflection comes from the fill and the planar projection passes are not run, so no gap between two sources can show under an object ( the default since 2026-12-13 ); 2 = the same with half as many rays ( a checkerboard of the half-size texels ) and the resolve's blur between them; 0 = the planar projection, with the fill in its gaps. Without the fill ( no ray tracing, r_ssrRtFallback 0, a frame in which it cannot run ) the planar projection runs as with 0. Read by RenderBackend.cpp", 0, 2 );
idCVar r_ssrRtScreenBounce( "r_ssrRtScreenBounce", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-RTSSR: 1 gives a ray-traced reflection hit on a material with the keyword ssr the reflection the screen shows on it ( one more ray finds the reflected point; last frame's picture where that point is on the screen ); 0 gives it the baked probe ( the default: measured 2026-12-13 at 0.03 to 0.09 ms of a 5 ms frame, for 3 points of 12 nearer the screen-space reflection with r_ssrRtDebug 2 and little in the gaps alone )" );
idCVar r_ssrRtEyeShade( "r_ssrRtEyeShade", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-RTSSR: 1 shades a ray-traced reflection hit as the eye sees it ( its highlights and its own reflections ) where the hit faces the eye, so the fill matches the screen-space reflection beside it; 0 shades it from the reflected ray, the mirror's own view" );
idCVar r_ssrRtProfile( "r_ssrRtProfile", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Stage 0 RT reflection profiling: 1 = run per-subpass GPU timer queries (gpuSsrHiZTrace, gpuSsrRtBlas, gpuSsrRtTlas, gpuSsrRtClassify, gpuSsrRtMiss, gpuSsrRtSkin)" );
idCVar r_ssrRtTlasMode( "r_ssrRtTlasMode", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Stage 0 TLAS build benchmark mode: 0 = cached PreferFastTrace, 1 = forced every-frame PreferFastTrace rebuild, 2 = forced every-frame PreferFastBuild rebuild", 0, 2 );
idCVar r_ssrRtAnim( "r_ssrRtAnim", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "Milestone 2: include animated skeletal models (MD5 + rigged glTF) in RT reflection TLAS via GPU compute skinning" );
idCVar r_ssrRtAnimBuildMode( "r_ssrRtAnimBuildMode", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Animated RT BLAS build mode: 0 = PreferFastBuild full rebuild, 1 = PreferFastTrace|AllowUpdate refit + staggered rebuild, 2 = PreferFastTrace full rebuild", 0, 2 );
idCVar r_ssrRtAnimOffscreen( "r_ssrRtAnimOffscreen", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Milestone 2: pose off-screen skeletal entities in connected areas within r_ssrRtAnimOffscreenDist for RT reflections" );
idCVar r_ssrRtAnimOffscreenDist( "r_ssrRtAnimOffscreenDist", "1024.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "Milestone 2: maximum distance from eye to pose off-screen skeletal entities for RT reflections", 64.0f, 8192.0f );
idCVar r_ssrRtAnimLodBias( "r_ssrRtAnimLodBias", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Milestone 2: fixed LOD sibling level bias for animated RT models (0..3)", 0, 3 );
idCVar r_ssrRtAnimHalfRateDist( "r_ssrRtAnimHalfRateDist", "0.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "Milestone 2: distance beyond which animated RT entities update at staggered half rate (0 = off)", 0.0f, 8192.0f );
idCVar r_ssrRtAnimMaxNewPerFrame( "r_ssrRtAnimMaxNewPerFrame", "4", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Milestone 2: maximum newly admitted animated RT entities per frame (nearest first)", 1, 32 );
idCVar r_ssrRtPlayerBody( "r_ssrRtPlayerBody", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Milestone 2: include suppressSurfaceInViewID third-person player body in RT reflections" );
idCVar r_ssrRtAnimProtoCount( "r_ssrRtAnimProtoCount", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Milestone 2 scaling benchmark: duplicate first animated RT entity up to N instances (0 = disabled)", 0, 32 );
idCVar r_ssrRtShadowAtlas( "r_ssrRtShadowAtlas", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE, "Reuse raster shadow atlases in SSR/PPR RT miss shading before tracing RtShadowRay" );

// =========================================================================
// Cross-thread invalidation & published state (outlives SsrRtPass instance)
// =========================================================================

struct ssrRtPendingModel_t
{
	uint64	modelId;
	uint32	geomGen;
};

static const int			SSR_RT_MAX_PENDING_MODELS = 4096;
static idSysMutex			s_PendingMutex;
static bool					s_PendingWorldFlush = false;
static bool					s_PendingImagesFlush = false;
static uint64				s_PendingCachedWorld = 0;
static int					s_PendingModelCount = 0;
static ssrRtPendingModel_t	s_PendingModels[SSR_RT_MAX_PENDING_MODELS];

static std::atomic<bool>	s_DeviceSupported( false );
std::atomic<bool>	g_ssrRtPubPassInvalid( false );
std::atomic<bool>	g_ssrRtPubSsrSleeping( false );
std::atomic<uint64>	g_ssrRtPubEpoch( 0 );
std::atomic<uint64>	g_ssrRtPubWorldKey( 0 );
std::atomic<uint64>	g_ssrRtPubExecutedSeq( 0 );
// =========================================================================
// Global Queue / Reclamation / Publication Entrypoints
// =========================================================================

void SsrRtPass::SetDeviceSupported( bool supported )
{
	s_DeviceSupported.store( supported, std::memory_order_release );
	if( !supported )
	{
		g_ssrRtPubPassInvalid.store( false, std::memory_order_release );
		g_ssrRtPubWorldKey.store( 0, std::memory_order_release );
	}
}

bool SsrRtPass::IsDeviceSupported()
{
	return s_DeviceSupported.load( std::memory_order_acquire );
}

bool SsrRtPass::ScreenBounceEnabled()
{
	return r_ssrRtScreenBounce.GetBool() && r_ssrRtFallback.GetBool()
		   && !r_ssrTestHitPosition.GetBool()
		   && backEnd.ssrRtPass != nullptr && backEnd.ssrRtPass->IsValid();
}

void SsrRtPass::QueueInvalidateWorld( const idRenderWorldLocal* world )
{
	idScopedCriticalSection lock( s_PendingMutex );
	if( world != NULL && s_PendingCachedWorld != 0 && ( uint64 )( uintptr_t )world != s_PendingCachedWorld )
	{
		return;
	}
	s_PendingWorldFlush = true;
	s_PendingImagesFlush = false;
	s_PendingModelCount = 0;
}

void SsrRtPass::QueueInvalidateImages()
{
	idScopedCriticalSection lock( s_PendingMutex );
	s_PendingImagesFlush = true;
}

void SsrRtPass::QueueInvalidateModel( uint64 modelId, uint32 geomGen )
{
	if( modelId == 0 )
	{
		return;
	}
	idScopedCriticalSection lock( s_PendingMutex );
	if( s_PendingWorldFlush )
	{
		return;
	}
	for( int i = 0; i < s_PendingModelCount; i++ )
	{
		if( s_PendingModels[i].modelId == modelId && s_PendingModels[i].geomGen == geomGen )
		{
			return;
		}
	}
	if( s_PendingModelCount >= SSR_RT_MAX_PENDING_MODELS )
	{
		s_PendingWorldFlush = true;
		s_PendingModelCount = 0;
		return;
	}
	s_PendingModels[s_PendingModelCount].modelId = modelId;
	s_PendingModels[s_PendingModelCount].geomGen = geomGen;
	s_PendingModelCount++;
}

struct ssrRtScopedPhaseTimer_t
{
	uint64	startUs;
	bool*	activeFlag;

	explicit ssrRtScopedPhaseTimer_t( bool* flag = nullptr )
		: startUs( Sys_Microseconds() )
		, activeFlag( flag )
	{
		if( activeFlag != nullptr )
		{
			*activeFlag = true;
		}
	}

	~ssrRtScopedPhaseTimer_t()
	{
		if( activeFlag != nullptr )
		{
			*activeFlag = false;
		}
		const uint64 endUs = Sys_Microseconds();
		if( endUs > startUs )
		{
			R_NoteSsrRtUs( endUs - startUs );
		}
	}
};

void SsrRtPass::BeginBackendFrame( SsrRtPass* pass, int frameIndex, bool featureEnabled )
{
	ssrRtScopedPhaseTimer_t rtPhaseTimer;
	memset( backEnd.pc.gpuSsrRtZoneMicroSec, 0, sizeof( backEnd.pc.gpuSsrRtZoneMicroSec ) );
	backEnd.pc.gpuSsrRtBlasStaticMicroSec = 0;
	backEnd.pc.gpuSsrRtBlasAnimMicroSec = 0;
	const int baseSlot = ( ( frameIndex >= 0 ) ? frameIndex : 0 ) % NUM_FRAME_DATA;
	const int retireSlotA = baseSlot * 2;
	const int retireSlotB = baseSlot * 2 + 1;

	bool worldFlush = false;
	bool imagesFlush = false;
	int pendingCount = 0;
	ssrRtPendingModel_t localModels[SSR_RT_MAX_PENDING_MODELS];

	{
		idScopedCriticalSection lock( s_PendingMutex );
		worldFlush = s_PendingWorldFlush;
		imagesFlush = s_PendingImagesFlush;
		pendingCount = s_PendingModelCount;
		if( !worldFlush && !imagesFlush && pendingCount > 0 )
		{
			memcpy( localModels, s_PendingModels, ( size_t )pendingCount * sizeof( ssrRtPendingModel_t ) );
		}
		s_PendingWorldFlush = false;
		s_PendingImagesFlush = false;
		s_PendingModelCount = 0;
	}

	if( pass == nullptr )
	{
		return;
	}

	pass->m_FrameExecIndex = 0;
	pass->m_FrameExecSeq = frameIndex;
	pass->ReadProfileQueries( frameIndex );

	// Frame N - NUM_FRAME_DATA has completed GPU execution; drop its retired resources cleanly
	pass->RetireRetiredSlot( retireSlotA );
	pass->RetireRetiredSlot( retireSlotB );

	// O2-2 / Trap 2: retire any cached miss binding sets holding a stale preSkinPool handle
	// into retireSlotA (freshly drained above) so in-flight GPU frames keep descriptors alive
	// for a full NUM_FRAME_DATA cycle while guaranteeing VRAM release even when SSR RT sleeps.
	{
		const bool preSkinActive = preSkinManager.IsActive();
		const uint64 curPreSkinGen = preSkinManager.GetPreSkinPoolGen();
		for( int s = 0; s < SSR_RT_RING_SLOTS; s++ )
		{
			for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
			{
				if( pass->m_MissBindingSet[s][f] != nullptr &&
					pass->m_MissSetPreSkinGen[s][f] != 0 &&
					( !preSkinActive || pass->m_MissSetPreSkinGen[s][f] != curPreSkinGen ) )
				{
					pass->RetireBindingSet( retireSlotA, pass->m_MissBindingSet[s][f] );
					pass->m_MissSetPreSkinGen[s][f] = 0;
					memset( pass->m_MissSetKeys[s][f], 0, sizeof( pass->m_MissSetKeys[s][f] ) );
				}
			}
		}
	}

	if( !featureEnabled )
	{
		if( pass->m_CachedWorldKey != 0 || pass->m_ModelCache.Num() > 0 || pass->m_VertBuf ||
				pass->m_AnimVertBuf || pass->m_SkinSrcBuf || pass->m_AnimEntities.Num() > 0 ||
				pass->HasLiveRingState() )
		{
			pass->InvalidateWorld( true );
		}
		return;
	}

	if( worldFlush )
	{
		pass->InvalidateWorld( true );
		return;
	}

	if( imagesFlush )
	{
		pass->InvalidateImages( true );
		return;
	}

	for( int i = 0; i < pendingCount; i++ )
	{
		pass->InvalidateModel( localModels[i].modelId, localModels[i].geomGen, retireSlotA );
	}

	if( pass->m_OrphanedBytes > SSR_RT_ORPHAN_FLUSH_BYTES ||
			( pass->m_TotalPoolBytes > SSR_RT_ORPHAN_FLUSH_BYTES * 2ull && pass->m_OrphanedBytes * 2ull > pass->m_TotalPoolBytes ) )
	{
		pass->InvalidateWorldDeferred( retireSlotA );
	}
}

void R_SsrRtRequestWorldFlush()
{
	SsrRtPass::QueueInvalidateWorld( NULL );
}

void SsrRtPass_SetPendingCachedWorld( uint64 worldKey )
{
	idScopedCriticalSection lock( s_PendingMutex );
	s_PendingCachedWorld = worldKey;
}

// =========================================================================
// SsrRtPass Implementation (Backend Thread Only)
// =========================================================================

SsrRtPass::SsrRtPass( nvrhi::IDevice* device )
	: m_Device( device )
	, m_Valid( false )
	, m_InExecute( false )
	, m_MaxBindless( SSR_RT_MAX_BINDLESS )
	, m_CacheEpoch( 1 )
	, m_LastExecutedSeq( 0 )
	, m_FrameExecIndex( 0 )
	, m_FrameExecSeq( -1 )
	, m_DummyCubeInitialized( false )
	, m_DummyShadowInitialized( false )
	, m_MissListCapacity( 0 )
	, m_VertUploaded( 0 )
	, m_TriVertUploaded( 0 )
	, m_TriUploaded( 0 )
	, m_SurfaceUploaded( 0 )
	, m_InterUploaded( 0 )
	, m_AlphaUploaded( 0 )
	, m_StageUploaded( 0 )
	, m_DualLayerUploaded( 0 )
	, m_SkinSrcUploaded( 0 )
	, m_SkinSrcDirty( false )
	, m_OrphanedBytes( 0 )
	, m_TotalPoolBytes( 0 )
	, m_SkinSrcCap( 0 )
	, m_VertCap( 0 )
	, m_TriVertCap( 0 )
	, m_TriCap( 0 )
	, m_SurfaceCap( 0 )
	, m_InterCap( 0 )
	, m_AlphaCap( 0 )
	, m_StageCap( 0 )
	, m_DualLayerCap( 0 )
	, m_AnimVertCap( 0 )
	, m_AnimVertHighWater( 0 )
	, m_AnimVertBufGen( 1 )
	, m_AnimUpdateEpoch( 0 )
	, m_LastAnimBuildMode( -1 )
	, m_CachedWorldKey( 0 )
	, m_CachedWorldSerial( -1 )
	, m_CachedDecalBrushBlend( false )
	, m_ImageGen( 1 )
	, m_MissSetStampSeq( 1 )
	, m_BlasEpoch( 1 )
	, m_ProfileFrameSlot( 0 )
{
	compile_time_assert( SSR_RT_ZONE_COUNT == 7 );
	compile_time_assert( sizeof( backEnd.pc.gpuSsrRtZoneMicroSec ) / sizeof( backEnd.pc.gpuSsrRtZoneMicroSec[0] ) == 6 );
	compile_time_assert( sizeof( idJointMat ) == 3 * sizeof( idVec4 ) );
	compile_time_assert( sizeof( nvrhi::rt::InstanceDesc ) == 64 );
	for( int s = 0; s < NUM_FRAME_DATA; s++ )
	{
		m_AnimJointCap[s] = 0;
		m_SkinJobCap[s] = 0;
		m_SkinGroupCap[s] = 0;
		memset( m_SkinSetKeys[s], 0, sizeof( m_SkinSetKeys[s] ) );
		for( int z = 0; z < SSR_RT_ZONE_COUNT; z++ )
		{
			m_ProfileUsed[s][z] = false;
		}
		m_ProfileFrame[s] = -1000;
	}
	memset( m_ProfileOpen, 0, sizeof( m_ProfileOpen ) );
	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		memset( m_ClassifyInputs[i], 0, sizeof( m_ClassifyInputs[i] ) );
		m_TlasBuildFlags[i] = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
		m_TlasCapacity[i] = 0;
		m_TlasBlasEpoch[i] = 0;
		m_TlasAnimEpoch[i] = 0;
		m_TlasBuilt[i] = false;
		m_InstanceCap[i] = 0;
		m_LightCap[i] = 0;
		m_LightCullCap[i] = 0;
		m_GridAreaCap[i] = 0;
		m_DynSurfMapCap[i] = 0;
		m_DynSurfaceCap[i] = 0;
		m_DynInterCap[i] = 0;
		m_DynAlphaCap[i] = 0;
		m_DynStageCap[i] = 0;
		m_DynDualLayerCap[i] = 0;
		m_LightAreaCap[i] = 0;
		m_InstAreaCap[i] = 0;
		m_TableGen[i] = 0;
		m_TableMaxWritten[i] = 0;
		for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
		{
			memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
			m_MissSetPreSkinGen[i][f] = 0;
			m_MissSetStamp[i][f] = 0;
		}
	}

	if( m_Device == NULL || m_Device->getGraphicsAPI() != nvrhi::GraphicsAPI::VULKAN )
	{
		return;
	}
	if( !m_Device->queryFeatureSupport( nvrhi::Feature::RayQuery ) || !m_Device->queryFeatureSupport( nvrhi::Feature::RayTracingAccelStruct ) )
	{
		return;
	}

	if( deviceManager != NULL )
	{
		const uint32 devLimit = deviceManager->GetDeviceParams().maxNonUabSampledImages;
		if( devLimit > 0u )
		{
			const uint32 set0Reserve = 64u;
			if( devLimit <= set0Reserve + 64u )
			{
				common->Warning( "SsrRtPass: device maxNonUabSampledImages (%u) too small for bindless RT table; RT fallback disabled", devLimit );
				return;
			}
			m_MaxBindless = Min( SSR_RT_MAX_BINDLESS, devLimit - set0Reserve );
		}
	}

	const idList<shaderMacro_t> noMacros;
	m_ClassifyShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_classify", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_FinalizeShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_finalize", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_MissShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_miss", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_SkinShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_skin", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( !m_ClassifyShader || !m_FinalizeShader || !m_MissShader || !m_SkinShader )
	{
		common->Warning( "SsrRtPass: SPIR-V RT fallback shaders missing (renderprogs2/spirv*/builtin/rt/); RT fallback disabled" );
		return;
	}

	// Samplers matching raybake.inc.hlsl
	{
		const bool pixelated = R_UsePixelatedLook();
		const float maxAniso = pixelated ? 1.0f : ( float )idMath::ClampInt( 1, 16, r_maxAnisotropicFiltering.GetInteger() );
		nvrhi::SamplerDesc sd;
		sd.setAllFilters( !pixelated ).setAllAddressModes( nvrhi::SamplerAddressMode::Repeat ).setMaxAnisotropy( maxAniso );
		m_MaterialSampler = m_Device->createSampler( sd );
		sd = nvrhi::SamplerDesc();
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::ClampToBorder ).setBorderColor( nvrhi::Color( 0.0f, 0.0f, 0.0f, 1.0f ) );
		m_LightBorderSampler = m_Device->createSampler( sd );
		sd = nvrhi::SamplerDesc();
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::ClampToEdge );
		m_LinearClampSampler = m_Device->createSampler( sd );
		sd = nvrhi::SamplerDesc();
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::ClampToBorder ).setBorderColor( nvrhi::Color( 0.0f, 0.0f, 0.0f, 0.0f ) );
		m_ZeroAlphaSampler = m_Device->createSampler( sd );
		sd = nvrhi::SamplerDesc();
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::ClampToBorder ).setBorderColor( nvrhi::Color( 0.0f, 0.0f, 0.0f, 1.0f ) ).setReductionType( nvrhi::SamplerReductionType::Comparison );
		m_ShadowCompareSampler = m_Device->createSampler( sd );
	}

	// Stand-in 1x1 cube texture for unused t_SkyCube0..3 slots + 1x1 UAV dummy debug texture + 1x1 shadow fallbacks
	{
		nvrhi::TextureDesc cd;
		cd.width = 1;
		cd.height = 1;
		cd.arraySize = 6;
		cd.dimension = nvrhi::TextureDimension::TextureCube;
		cd.format = nvrhi::Format::RGBA8_UNORM;
		cd.debugName = "SsrRt/StandInCube";
		cd.initialState = nvrhi::ResourceStates::ShaderResource;
		cd.keepInitialState = true;
		m_DummyCube = m_Device->createTexture( cd );

		nvrhi::TextureDesc dd;
		dd.width = 1;
		dd.height = 1;
		dd.dimension = nvrhi::TextureDimension::Texture2D;
		dd.format = nvrhi::Format::RGBA8_UNORM;
		dd.isUAV = true;
		dd.debugName = "SsrRt/DummyDebug";
		dd.initialState = nvrhi::ResourceStates::ShaderResource;
		dd.keepInitialState = true;
		m_DummyDebug = m_Device->createTexture( dd );

		nvrhi::TextureDesc sdTex;
		sdTex.width = 1;
		sdTex.height = 1;
		sdTex.dimension = nvrhi::TextureDimension::Texture2D;
		sdTex.format = nvrhi::Format::D32;
		sdTex.isRenderTarget = true;
		sdTex.debugName = "SsrRt/DummyShadow";
		sdTex.initialState = nvrhi::ResourceStates::DepthWrite;
		sdTex.keepInitialState = true;
		m_DummyShadowTex = m_Device->createTexture( sdTex );

		m_DummyShadowRowsBuf = RtCreateStructBuffer( m_Device, "SsrRt/DummyShadowRows", 1, sizeof( shadowRow_t ) );
	}

	// Bindless layout created & checked before descriptor tables
	{
		nvrhi::BindlessLayoutDesc tableDesc;
		tableDesc.visibility = nvrhi::ShaderType::Compute;
		tableDesc.firstSlot = 0;
		tableDesc.maxCapacity = m_MaxBindless;
		tableDesc.registerSpaces = { nvrhi::BindingLayoutItem::Texture_SRV( 0 ) };
		m_TableLayout = m_Device->createBindlessLayout( tableDesc );
		if( !m_TableLayout )
		{
			return;
		}
	}

	// Layouts & pipelines
	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::Compute;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 2 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 2 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 3 )
		};
		m_ClassifyLayout = m_Device->createBindingLayout( desc );
		if( !m_ClassifyLayout )
		{
			return;
		}

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_ClassifyLayout };
		pd.CS = m_ClassifyShader;
		m_ClassifyPipeline = R_CreateComputePipelineTimed( m_Device, pd );
	}
	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::Compute;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 )
		};
		m_FinalizeLayout = m_Device->createBindingLayout( desc );
		if( !m_FinalizeLayout )
		{
			return;
		}

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_FinalizeLayout };
		pd.CS = m_FinalizeShader;
		m_FinalizePipeline = R_CreateComputePipelineTimed( m_Device, pd );
	}
	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::Compute;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 2 ),
			nvrhi::BindingLayoutItem::RayTracingAccelStruct( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 4 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 5 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 6 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 7 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 8 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 9 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 10 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 11 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 12 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 13 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 14 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 15 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 16 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 17 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 18 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 19 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 20 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 21 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 22 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 23 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 24 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 25 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 26 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 27 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 28 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 29 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 30 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 31 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 32 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 33 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 34 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 35 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 36 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 37 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 38 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 39 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 40 ),
			nvrhi::BindingLayoutItem::RawBuffer_SRV( 41 ),
			nvrhi::BindingLayoutItem::Sampler( 0 ),
			nvrhi::BindingLayoutItem::Sampler( 1 ),
			nvrhi::BindingLayoutItem::Sampler( 2 ),
			nvrhi::BindingLayoutItem::Sampler( 3 ),
			nvrhi::BindingLayoutItem::Sampler( 4 ),
			nvrhi::BindingLayoutItem::Sampler( 5 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 1 )
		};
		m_MissLayout = m_Device->createBindingLayout( desc );
		if( !m_MissLayout )
		{
			return;
		}

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_MissLayout, m_TableLayout };
		pd.CS = m_MissShader;
		m_MissPipeline = R_CreateComputePipelineTimed( m_Device, pd );
	}
	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::Compute;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 )
		};
		m_SkinLayout = m_Device->createBindingLayout( desc );
		if( !m_SkinLayout )
		{
			return;
		}

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_SkinLayout };
		pd.CS = m_SkinShader;
		m_SkinPipeline = R_CreateComputePipelineTimed( m_Device, pd );
	}

	// Shared buffers
	{
		nvrhi::BufferDesc cb;
		cb.byteSize = sizeof( ssrRtConstants_t );
		cb.debugName = "SsrRt/Constants";
		cb.isConstantBuffer = true;
		cb.isVolatile = true;
		cb.maxVersions = 16;
		m_RtConstants = m_Device->createBuffer( cb );

		nvrhi::BufferDesc indDesc;
		indDesc.byteSize = 16;
		indDesc.structStride = 4;
		indDesc.debugName = "SsrRt/IndirectArgs";
		indDesc.canHaveUAVs = true;
		indDesc.isDrawIndirectArgs = true;
		indDesc.initialState = nvrhi::ResourceStates::IndirectArgument;
		indDesc.keepInitialState = true;
		m_IndirectArgs = m_Device->createBuffer( indDesc );

		nvrhi::BufferDesc cntDesc;
		cntDesc.byteSize = 16;
		cntDesc.structStride = 4;
		cntDesc.debugName = "SsrRt/MissCounter";
		cntDesc.canHaveUAVs = true;
		cntDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		cntDesc.keepInitialState = true;
		m_MissCounter = m_Device->createBuffer( cntDesc );

		nvrhi::BindingSetDesc finSet;
		finSet.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 2, m_RtConstants ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, m_IndirectArgs ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, m_MissCounter )
		};
		m_FinalizeSet = m_Device->createBindingSet( finSet, m_FinalizeLayout );

		nvrhi::BufferDesc scb;
		scb.byteSize = 16;
		scb.debugName = "SsrRt/SkinConstants";
		scb.isConstantBuffer = true;
		scb.isVolatile = true;
		scb.maxVersions = 16;
		m_SkinConstBuf = m_Device->createBuffer( scb );
	}

	bool tablesOk = true;
	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		m_BindlessTable[i] = m_Device->createDescriptorTable( m_TableLayout );
		if( !m_BindlessTable[i] )
		{
			tablesOk = false;
			break;
		}
		m_Device->resizeDescriptorTable( m_BindlessTable[i], m_MaxBindless, false );
	}

	m_Valid = tablesOk &&
			  m_ClassifyPipeline && m_FinalizePipeline && m_MissPipeline && m_SkinPipeline &&
			  m_DummyCube && m_DummyDebug && m_DummyShadowTex && m_DummyShadowRowsBuf &&
			  m_RtConstants && m_IndirectArgs && m_MissCounter && m_FinalizeSet && m_SkinConstBuf &&
			  m_MaterialSampler && m_LightBorderSampler && m_LinearClampSampler && m_ZeroAlphaSampler && m_ShadowCompareSampler;
}

SsrRtPass::~SsrRtPass()
{
	InvalidateWorld( true );
	ReleaseFrameResources( true );
	{
		idScopedCriticalSection lock( s_PendingMutex );
		s_PendingCachedWorld = 0;
	}
}

void SsrRtPass::ResetPipelines()
{
	m_ClassifyPipeline = nullptr;
	m_FinalizePipeline = nullptr;
	m_MissPipeline = nullptr;
	m_SkinPipeline = nullptr;
	m_ClassifyShader = nullptr;
	m_FinalizeShader = nullptr;
	m_MissShader = nullptr;
	m_SkinShader = nullptr;
}

bool SsrRtPass::EnsurePipelines()
{
	if( m_ClassifyPipeline && m_FinalizePipeline && m_MissPipeline && m_SkinPipeline )
	{
		return true;
	}
	if( !m_Device || !m_ClassifyLayout || !m_FinalizeLayout || !m_MissLayout || !m_TableLayout || !m_SkinLayout )
	{
		return false;
	}

	const idList<shaderMacro_t> noMacros;
	m_ClassifyShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_classify", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_FinalizeShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_finalize", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_MissShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_miss", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_SkinShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_skin", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( !m_ClassifyShader || !m_FinalizeShader || !m_MissShader || !m_SkinShader )
	{
		return false;
	}

	{
		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_ClassifyLayout };
		pd.CS = m_ClassifyShader;
		m_ClassifyPipeline = R_CreateComputePipelineTimed( m_Device, pd );
	}
	{
		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_FinalizeLayout };
		pd.CS = m_FinalizeShader;
		m_FinalizePipeline = R_CreateComputePipelineTimed( m_Device, pd );
	}
	{
		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_MissLayout, m_TableLayout };
		pd.CS = m_MissShader;
		m_MissPipeline = R_CreateComputePipelineTimed( m_Device, pd );
	}
	{
		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_SkinLayout };
		pd.CS = m_SkinShader;
		m_SkinPipeline = R_CreateComputePipelineTimed( m_Device, pd );
	}

	return m_ClassifyPipeline && m_FinalizePipeline && m_MissPipeline && m_SkinPipeline;
}

void SsrRtPass::ReadProfileQueries( int frameIndex )
{
	const int slot = ( ( frameIndex >= 0 ) ? frameIndex : 0 ) % ( int )NUM_FRAME_DATA;
	m_ProfileFrameSlot = slot;
	const bool older = ( m_ProfileFrame[slot] < frameIndex );
	const bool current = ( m_ProfileFrame[slot] == frameIndex - ( int )NUM_FRAME_DATA );
	uint64 zoneMicroSec[SSR_RT_ZONE_COUNT];
	for( int z = 0; z < SSR_RT_ZONE_COUNT; z++ )
	{
		uint64 microSec = 0;
		if( m_ProfileUsed[slot][z] && older && m_ProfileQueries[slot][z] && m_Device != NULL )
		{
			const double seconds = m_Device->getTimerQueryTime( m_ProfileQueries[slot][z] );
			m_Device->resetTimerQuery( m_ProfileQueries[slot][z] );
			m_ProfileUsed[slot][z] = false;
			if( current )
			{
				microSec = ( uint64 )( seconds * 1000000.0 );
			}
		}
		zoneMicroSec[z] = microSec;
	}
	backEnd.pc.gpuSsrRtBlasStaticMicroSec = zoneMicroSec[SSR_RT_ZONE_BLAS_STATIC];
	backEnd.pc.gpuSsrRtBlasAnimMicroSec = zoneMicroSec[SSR_RT_ZONE_BLAS_ANIM];
	backEnd.pc.gpuSsrRtZoneMicroSec[SSR_RT_ZONE_HIZ_TRACE] = zoneMicroSec[SSR_RT_ZONE_HIZ_TRACE];
	backEnd.pc.gpuSsrRtZoneMicroSec[SSR_RT_ZONE_BLAS_STATIC] = zoneMicroSec[SSR_RT_ZONE_BLAS_STATIC] + zoneMicroSec[SSR_RT_ZONE_BLAS_ANIM];
	backEnd.pc.gpuSsrRtZoneMicroSec[SSR_RT_ZONE_TLAS] = zoneMicroSec[SSR_RT_ZONE_TLAS];
	backEnd.pc.gpuSsrRtZoneMicroSec[SSR_RT_ZONE_CLASSIFY] = zoneMicroSec[SSR_RT_ZONE_CLASSIFY];
	backEnd.pc.gpuSsrRtZoneMicroSec[SSR_RT_ZONE_MISS] = zoneMicroSec[SSR_RT_ZONE_MISS];
	backEnd.pc.gpuSsrRtZoneMicroSec[SSR_RT_ZONE_SKIN] = zoneMicroSec[SSR_RT_ZONE_SKIN];
	if( older )
	{
		m_ProfileFrame[slot] = frameIndex;
	}
}

void SsrRtPass::ProfileZoneBegin( nvrhi::ICommandList* commandList, ssrRtProfileZone_t zone )
{
	if( !m_Valid || commandList == NULL || m_Device == NULL || !( backEnd.SkinProfileActive() || r_ssrRtProfile.GetBool() ) || !glConfig.timerQueryAvailable )
	{
		return;
	}
	const int slot = m_ProfileFrameSlot;
	if( slot < 0 || slot >= ( int )NUM_FRAME_DATA || m_ProfileUsed[slot][zone] || m_ProfileOpen[zone] )
	{
		return;
	}
	if( !m_ProfileQueries[slot][zone] )
	{
		m_ProfileQueries[slot][zone] = m_Device->createTimerQuery();
	}
	if( !m_ProfileQueries[slot][zone] )
	{
		return;
	}
	commandList->beginTimerQuery( m_ProfileQueries[slot][zone] );
	backEnd.ResetGraphicsStateCache();
	m_ProfileOpen[zone] = true;
}

void SsrRtPass::ProfileZoneEnd( nvrhi::ICommandList* commandList, ssrRtProfileZone_t zone )
{
	if( !m_ProfileOpen[zone] || commandList == NULL )
	{
		return;
	}
	const int slot = m_ProfileFrameSlot;
	commandList->endTimerQuery( m_ProfileQueries[slot][zone] );
	backEnd.ResetGraphicsStateCache();
	m_ProfileOpen[zone] = false;
	m_ProfileUsed[slot][zone] = true;
}

bool SsrRtPass::Execute( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, SsrPass* ssrPass, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, int frameIndex, bool chainWhole, int planarRayLevel )
{
	ssrRtScopedPhaseTimer_t rtPhaseTimer( &m_InExecute );
	if( !m_Valid || commandList == NULL || viewDef == NULL || viewDef->ssrRtView == NULL || ssrPass == NULL )
	{
		return false;
	}
	if( !EnsurePipelines() )
	{
		return false;
	}
	nvrhi::ITexture* traceTex = ssrPass->TraceTexture();
	nvrhi::ITexture* resolvedTex = ssrPass->GetResolved();
	nvrhi::IBuffer* ssrConstBuf = ssrPass->TraceConstantsBuffer();
	nvrhi::IBuffer* fogParmsBuf = ssrPass->FogParmsBuffer();
	if( traceTex == NULL || resolvedTex == NULL || ssrConstBuf == NULL || fogParmsBuf == NULL || hiZ == NULL || normals == NULL || fogVolume == NULL || fogResolved == NULL )
	{
		return false;
	}

	if( m_FrameExecSeq != frameIndex )
	{
		m_FrameExecIndex = 0;
		m_FrameExecSeq = frameIndex;
	}
	if( m_FrameExecIndex >= 2 )
	{
		return false;
	}
	const int baseSlot = ( ( frameIndex >= 0 ) ? frameIndex : 0 ) % NUM_FRAME_DATA;
	const int slot = baseSlot * 2 + m_FrameExecIndex;
	m_FrameExecIndex++;
	const bool firstExecInFrame = ( m_FrameExecIndex == 1 );

	const ssrTraceConstants_t& ssrConst = ssrPass->LastConstants();
	if( !m_DummyCubeInitialized )
	{
		const uint32 blackPixel = 0u;
		for( uint32 face = 0; face < 6u; face++ )
		{
			commandList->writeTexture( m_DummyCube, face, 0, &blackPixel, sizeof( uint32 ) );
		}
		m_DummyCubeInitialized = true;
	}
	if( !m_DummyShadowInitialized )
	{
		commandList->clearDepthStencilTexture( m_DummyShadowTex, nvrhi::AllSubresources, true, 1.0f, false, 0 );
		shadowRow_t zeroRow;
		memset( &zeroRow, 0, sizeof( zeroRow ) );
		zeroRow.atlasRect.z = -1.0f;
		commandList->writeBuffer( m_DummyShadowRowsBuf, &zeroRow, sizeof( zeroRow ) );
		m_DummyShadowInitialized = true;
	}

	const int traceW = ssrConst.viewOrigin[2];
	const int traceH = ssrConst.viewOrigin[3];
	if( traceW <= 0 || traceH <= 0 )
	{
		return false;
	}

	const ssrRtView_t* rtView = viewDef->ssrRtView;
	m_FrameUavTexes.SetNum( 0 );
	PrebuildNewModels( commandList, viewDef );

	m_LastExecutedSeq = rtView->gatherSeq;

	const int numAreas = rtView->numGridAreas;
	if( numAreas <= 0 )
	{
		return false;
	}
	if( !UploadScenePools( commandList ) )
	{
		return false;
	}
	ProcessAnimatedEntities( commandList, rtView, frameIndex, baseSlot, slot, firstExecInFrame );

	// Build per-area lightgrid table (backend resolves liveIrradianceImage vs bakedImage)
	m_FrameGridAreas.SetNum( numAreas );
	memset( m_FrameGridAreas.Ptr(), 0, ( size_t )numAreas * sizeof( rtGridArea_t ) );

	idRenderWorldLocal* liveWorld = ( R_LightSetsLive() && viewDef->renderWorld != NULL && ( uint64 )( uintptr_t )viewDef->renderWorld == rtView->worldKey ) ? viewDef->renderWorld : NULL;
	for( int a = 0; a < numAreas; a++ )
	{
		const ssrRtGridAreaSnapshot_t& srcG = rtView->gridAreas[a];
		if( !srcG.valid )
		{
			continue;
		}
		idImage* lgImg = NULL;
		if( liveWorld != NULL && a < liveWorld->NumAreas() )
		{
			idImage* live = liveWorld->portalAreas[a].lightGrid.liveIrradianceImage;
			if( live != NULL && live->GetOpts().textureType == DTT_2D && !live->GetOpts().isRenderTarget && live->GetOpts().samples <= 1 )
			{
				lgImg = live;
			}
		}
		if( lgImg == NULL )
		{
			lgImg = srcG.bakedImage;
		}
		if( lgImg == NULL )
		{
			continue;
		}
		const uint32 imgIdx = RegisterImage( lgImg, srcG.bakedImage, commandList, true );
		if( imgIdx == SSR_RT_NO_INDEX )
		{
			continue;
		}
		const idVec2i res = m_Images[imgIdx]->GetUploadResolution();
		if( res.x <= 0 || res.y <= 0 )
		{
			continue;
		}
		rtGridArea_t& G = m_FrameGridAreas[a];
		G.origin = srcG.origin;
		G.size = srcG.size;
		G.bounds = srcG.bounds;
		G.tile = srcG.tile;
		G.texSize.Set( ( float )res.x, ( float )res.y, 1.0f / ( float )res.x, 1.0f / ( float )res.y );
		G.image[0] = imgIdx;
		G.image[1] = 1u;
	}

	// Translate dynamic per-instance material tables from snapshot into GPU structs
	m_FrameDynSurfMap.SetNum( rtView->numDynSurfMap );
	if( rtView->numDynSurfMap > 0 )
	{
		memcpy( m_FrameDynSurfMap.Ptr(), rtView->dynSurfMap, ( size_t )rtView->numDynSurfMap * sizeof( uint32 ) );
	}
	m_FrameDynInters.SetNum( rtView->numDynInters );
	for( int i = 0; i < rtView->numDynInters; i++ )
	{
		const ssrRtInterEval_t& isrc = rtView->dynInters[i];
		const uint32 bumpIdx = RegisterImage( isrc.bump, globalImages->flatNormalMap, commandList, false );
		const uint32 diffIdx = RegisterImage( isrc.diffuse, globalImages->blackDiffuseImage, commandList, false );
		const uint32 specIdx = RegisterImage( isrc.specular, globalImages->defaultRmaoImage, commandList, false );
		SsrRtFillInter( isrc, bumpIdx, diffIdx, specIdx, m_Images[bumpIdx], m_Images[diffIdx], m_FrameDynInters[i] );
	}
	m_FrameDynAlphas.SetNum( 0 );
	m_FrameDynStages.SetNum( 0 );
	m_FrameDynDualLayers.SetNum( 0 );
	const float noDecalRough = -1.0f;
	uint32 noDecalRoughBits = 0u;
	memcpy( &noDecalRoughBits, &noDecalRough, sizeof( float ) );
	m_FrameDynSurfaces.SetNum( rtView->numDynSurfaces );
	for( int s = 0; s < rtView->numDynSurfaces; s++ )
	{
		const ssrRtSurfaceEval_t& src = rtView->dynSurfaces[s];
		rtSurface_t& dst = m_FrameDynSurfaces[s];
		memset( &dst, 0, sizeof( dst ) );
		dst.info[2] = SSR_RT_NO_INDEX;
		dst.extra[2] = SSR_RT_NO_INDEX;
		dst.extra[3] = noDecalRoughBits;

		uint32 dualLayerIdx = SSR_RT_NO_INDEX;
		if( src.hasDualLayer )
		{
			const uint32 bumpBIdx = RegisterImage( src.dualLayer.bump, globalImages->flatNormalMap, commandList, false );
			const uint32 diffBIdx = RegisterImage( src.dualLayer.diffuse, globalImages->whiteImage, commandList, false );
			const uint32 specBIdx = RegisterImage( src.dualLayer.specular, globalImages->defaultRmaoImage, commandList, false );
			const idImage* specAImg = ( src.numInter > 0u ) ? m_Images[m_FrameDynInters[( int )src.firstInter].images[2]] : NULL;
			rtDualLayer_t ddst;
			SsrRtFillDualLayer( src.dualLayer, bumpBIdx, diffBIdx, specBIdx, m_Images[bumpBIdx], m_Images[diffBIdx], m_Images[specBIdx], specAImg, ddst );
			dualLayerIdx = ( uint32 )m_FrameDynDualLayers.Append( ddst );
		}

		uint32 alphaIdx = SSR_RT_NO_INDEX;
		if( src.hasAlpha )
		{
			rtAlpha_t a;
			memset( &a, 0, sizeof( a ) );
			a.image[0] = RegisterImage( src.alpha.image, globalImages->whiteImage, commandList, false );
			a.image[1] = src.alpha.samplerCode;
			a.s = src.alpha.s;
			a.t = src.alpha.t;
			const idVec2i res = m_Images[a.image[0]]->GetUploadResolution();
			const float maxDim = ( src.alpha.parms.z > 0.0f ) ? src.alpha.parms.z : ( float )Max( 1, Max( res.x, res.y ) );
			a.parms.Set( src.alpha.parms.x, src.alpha.parms.y, maxDim, 0.0f );
			alphaIdx = ( uint32 )m_FrameDynAlphas.Append( a );
		}

		const uint32 firstStage = ( uint32 )m_FrameDynStages.Num();
		uint32 extraSurfFlags = 0u;
		for( uint32 si = 0; si < src.numStages; si++ )
		{
			const ssrRtStageEval_t& ssrc = rtView->dynStages[( int )( src.firstStage + si )];
			rtStage_t sdst;
			memset( &sdst, 0, sizeof( sdst ) );
			if( ( ssrc.flags & SSR_RT_STAGE_CUBE ) != 0u )
			{
				const int cubeSlot = RegisterCube( ssrc.image, commandList );
				if( cubeSlot < 0 )
				{
					continue;
				}
				extraSurfFlags |= SSR_RT_SURF_SKY;
				sdst.image[0] = ( uint32 )cubeSlot;
				sdst.image[1] = ssrc.blendWord | SSR_RT_STAGE_CUBE;
				sdst.image[2] = ssrc.samplerCode;
				sdst.image[3] = ( uint32 )Max( 1, ssrc.image->GetUploadResolution().x );
				sdst.s = ssrc.s;
				sdst.t = ssrc.t;
				sdst.color = ssrc.color;
				sdst.vertexColor = ssrc.vertexColor;
				sdst.cube = ssrc.cube;
			}
			else
			{
				const uint32 texIdx = RegisterImage( ssrc.image, globalImages->whiteImage, commandList, true );
				if( texIdx == SSR_RT_NO_INDEX )
				{
					continue;
				}
				sdst.image[0] = texIdx;
				sdst.image[2] = ssrc.samplerCode;
				const idVec2i res = m_Images[texIdx]->GetUploadResolution();
				sdst.image[3] = ( uint32 )Max( 1, Max( res.x, res.y ) );
				if( ( ssrc.flags & SSR_RT_STAGE_EMISSIVE ) != 0u )
				{
					uint32 specIdx = 0u;
					uint32 maskMode = EMISSIVE_MASK_NONE;
					float maskStrength = 0.0f;
					if( ssrc.specImage != NULL && ssrc.maskMode != EMISSIVE_MASK_NONE && ssrc.maskStrength > 0.0f )
					{
						const uint32 regSpec = RegisterImage( ssrc.specImage, globalImages->whiteImage, commandList, true );
						if( regSpec != SSR_RT_NO_INDEX && m_Images[regSpec] == ssrc.specImage )
						{
							specIdx = regSpec;
							maskMode = ssrc.maskMode;
							maskStrength = ssrc.maskStrength;
						}
					}
					const uint32 specMeta = ( maskMode & 0xFu ) | ( sdst.image[2] << 4 );
					sdst.image[1] = ssrc.blendWord | SSR_RT_STAGE_EMISSIVE;
					sdst.cube.x = ssrc.emissiveScale;
					sdst.cube.y = maskStrength;
					memcpy( &sdst.cube.z, &specIdx, sizeof( specIdx ) );
					memcpy( &sdst.cube.w, &specMeta, sizeof( specMeta ) );
				}
				else
				{
					sdst.image[1] = ssrc.blendWord;
				}
				sdst.s = ssrc.s;
				sdst.t = ssrc.t;
				sdst.color = ssrc.color;
				sdst.vertexColor = ssrc.vertexColor;
			}
			m_FrameDynStages.Append( sdst );
		}
		const uint32 numStages = ( uint32 )m_FrameDynStages.Num() - firstStage;

		dst.info[0] = src.firstInter;
		dst.info[1] = ( src.numInter & 0xFFFFu ) | src.flags | extraSurfFlags;
		dst.info[2] = alphaIdx;
		dst.info[3] = firstStage;
		dst.extra[0] = numStages;
		dst.extra[1] = src.spectrum;
		dst.extra[2] = dualLayerIdx;
		memcpy( &dst.extra[3], &src.decalRoughness, sizeof( float ) );
	}

	// Build TLAS instances from snapshot
	nvrhi::IBuffer* const preSkinPoolBuf = preSkinManager.GetPreSkinPoolBuffer();
	const uint64 curPreSkinPoolGen = ( preSkinPoolBuf != nullptr ) ? preSkinManager.GetPreSkinPoolGen() : 0ull;
	m_FrameInstances.SetNum( 0 );
	m_FrameInstanceData.SetNum( 0 );
	bool anyDecalInst = false;
	idBounds decalWorldBounds;
	decalWorldBounds.Clear();
	for( int i = 0; i < rtView->numInstances; i++ )
	{
		const ssrRtInstSnapshot_t& src = rtView->instances[i];
		const int cacheIdx = FindCachedModel( src.modelId, src.geomGen, src.customShader, src.customSkin );
		if( cacheIdx < 0 )
		{
			continue;
		}
		const rtModelEntry_t* entry = m_ModelCache[cacheIdx];
		if( !entry->hasAnyGeometry )
		{
			continue;
		}

		const rtAnimEntity_t* animEnt = NULL;
		int animSubSlot = -1;
		if( src.isAnimated )
		{
			if( !entry->isAnimated )
			{
				continue;
			}
			animEnt = FindAnimEntity( src.entityUniqueId );
			if( animEnt == NULL || animEnt->activeSubSlot < 0 ||
				animEnt->modelId != src.modelId || animEnt->geomGen != src.geomGen ||
				animEnt->customShader != src.customShader || animEnt->customSkin != src.customSkin )
			{
				continue;
			}
			animSubSlot = animEnt->activeSubSlot;
		}
		else if( entry->isAnimated )
		{
			continue;
		}

		nvrhi::rt::AffineTransform xf =
		{
			src.modelToWorld[0].x, src.modelToWorld[0].y, src.modelToWorld[0].z, src.modelToWorld[0].w,
			src.modelToWorld[1].x, src.modelToWorld[1].y, src.modelToWorld[1].z, src.modelToWorld[1].w,
			src.modelToWorld[2].x, src.modelToWorld[2].y, src.modelToWorld[2].z, src.modelToWorld[2].w
		};
		const uint32 suppressId = src.suppressShadowInLightID;
		const uint32 rawSingleArea = ( src.numInstAreas == 1u && rtView->instAreas != NULL ) ? rtView->instAreas[src.firstInstArea] : SSR_RT_AREA_NONE;
		const uint32 singleArea = ( rawSingleArea < SSR_RT_AREA_NONE ) ? rawSingleArea : SSR_RT_AREA_NONE;
		const uint32 packedAreaMeta = ( src.areaIndex & 0xFFFFu ) | ( ( singleArea & 0xFFFFu ) << 16u );
		const uint32 clampedNumAreas = ( src.numInstAreas & 0x7FFFFFFFu );

		const int loopCount = src.isAnimated ? animEnt->buckets.Num() : SSR_RT_NUM_BUCKETS;
		for( int idx = 0; idx < loopCount; idx++ )
		{
			const int b = src.isAnimated ? animEnt->buckets[idx].bucketIdx : idx;
			const rtModelBucket_t& bucket = entry->buckets[b];
			if( !bucket.valid )
			{
				continue;
			}
			nvrhi::rt::IAccelStruct* blasPtr = nullptr;
			uint32 vertMeta = bucket.firstVertex;
			if( src.isAnimated )
			{
				const rtAnimEntityBucket_t& ab = animEnt->buckets[idx];
				if( !ab.blasBuilt[animSubSlot] || !ab.blas[animSubSlot] )
				{
					continue;
				}
				blasPtr = ab.blas[animSubSlot].Get();
				if( animEnt->activeUsesPreSkin )
				{
					if( preSkinPoolBuf == nullptr || animEnt->preSkinPoolGen != curPreSkinPoolGen )
					{
						continue;
					}
					vertMeta = RT_PRESKIN_VERT_BIT | ( ( animEnt->preSkinVertBase[animSubSlot] + bucket.animLocalVertOffset ) & RT_VERT_INDEX_MASK );
				}
				else
				{
					vertMeta = ( animEnt->vertBase[animSubSlot] + bucket.animLocalVertOffset ) | SSR_RT_ANIM_VERT_BIT;
				}
			}
			else
			{
				if( !bucket.blas )
				{
					continue;
				}
				blasPtr = bucket.blas.Get();
			}

			bool liveAlpha = false;
			if( bucket.isAlpha )
			{
				for( int sIdx = 0; sIdx < bucket.localSurfaces.Num(); sIdx++ )
				{
					const uint32 localSurf = bucket.localSurfaces[sIdx];
					const uint32 dynWord = ( src.numDynSurfMap > 0u && localSurf < src.numDynSurfMap ) ? m_FrameDynSurfMap[( int )( src.firstDynSurfMap + localSurf )] : 0u;
					if( ( dynWord & SSR_RT_DYN_BIT ) != 0u )
					{
						const uint32 dynIdx = dynWord & ~SSR_RT_DYN_BIT;
						if( dynIdx < ( uint32 )m_FrameDynSurfaces.Num() && m_FrameDynSurfaces[( int )dynIdx].info[2] != SSR_RT_NO_INDEX )
						{
							liveAlpha = true;
							break;
						}
					}
					else
					{
						const uint32 staticIdx = entry->firstSurface + localSurf;
						if( staticIdx < ( uint32 )m_Surfaces.Num() && m_Surfaces[( int )staticIdx].info[2] != SSR_RT_NO_INDEX )
						{
							liveAlpha = true;
							break;
						}
					}
				}
			}
			const uint32 visMask = bucket.isDecal ? SSR_RT_MASK_DECAL : ( bucket.drawn ? ( liveAlpha ? SSR_RT_MASK_ALPHA : SSR_RT_MASK_OPAQUE ) : 0u );
			const uint32 castMask = ( !bucket.isDecal && bucket.caster && !src.noShadow ) ? SSR_RT_MASK_CASTER : 0u;
			if( ( visMask | castMask ) == 0u )
			{
				continue;
			}
			if( bucket.isDecal )
			{
				anyDecalInst = true;
				if( !bucket.localBounds.IsCleared() )
				{
					const idVec3& bMin = bucket.localBounds[0];
					const idVec3& bMax = bucket.localBounds[1];
					for( int corner = 0; corner < 8; corner++ )
					{
						const idVec3 lp( ( corner & 1 ) ? bMax.x : bMin.x, ( corner & 2 ) ? bMax.y : bMin.y, ( corner & 4 ) ? bMax.z : bMin.z );
						const idVec3 wp(
							src.modelToWorld[0].x * lp.x + src.modelToWorld[0].y * lp.y + src.modelToWorld[0].z * lp.z + src.modelToWorld[0].w,
							src.modelToWorld[1].x * lp.x + src.modelToWorld[1].y * lp.y + src.modelToWorld[1].z * lp.z + src.modelToWorld[1].w,
							src.modelToWorld[2].x * lp.x + src.modelToWorld[2].y * lp.y + src.modelToWorld[2].z * lp.z + src.modelToWorld[2].w );
						decalWorldBounds.AddPoint( wp );
					}
				}
			}
			nvrhi::rt::InstanceFlags baseFlags = nvrhi::rt::InstanceFlags::None;
			if( bucket.twoSided )
			{
				baseFlags = baseFlags | nvrhi::rt::InstanceFlags::TriangleCullDisable;
			}
			// Vulkan tests facing in object space; keep CCW front flag unconditionally for negative-det transforms
			if( SSR_RT_FRONT_COUNTERCLOCKWISE )
			{
				baseFlags = baseFlags | nvrhi::rt::InstanceFlags::TriangleFrontCounterclockwise;
			}

			auto emitInstance = [&]( uint32 instMask, nvrhi::rt::InstanceFlags instFlags, uint32 instSuppressId )
			{
				const uint32 instIdx = ( uint32 )m_FrameInstances.Num();
				nvrhi::rt::InstanceDesc instDesc;
				instDesc.setBLAS( blasPtr );
				instDesc.setInstanceID( instIdx );
				instDesc.setInstanceMask( instMask );
				instDesc.setFlags( instFlags );
				instDesc.setTransform( xf );
				m_FrameInstances.Append( instDesc );

				rtInstanceData_t instData;
				instData.meta[0] = bucket.firstTriangle;
				instData.meta[1] = vertMeta;
				instData.meta[2] = packedAreaMeta;
				instData.meta[3] = instSuppressId;
				instData.extra[0] = entry->firstSurface;
				instData.extra[1] = ( src.numDynSurfMap > 0u ) ? ( src.firstDynSurfMap | SSR_RT_DYN_BIT ) : 0u;
				instData.extra[2] = src.firstInstArea;
				instData.extra[3] = clampedNumAreas | ( liveAlpha ? SSR_RT_INST_IS_ALPHA : 0u );
				instData.modelToWorld[0] = src.modelToWorld[0];
				instData.modelToWorld[1] = src.modelToWorld[1];
				instData.modelToWorld[2] = src.modelToWorld[2];
				m_FrameInstanceData.Append( instData );
			};

			if( suppressId != 0u && !liveAlpha && !bucket.isDecal && visMask != 0u && castMask != 0u )
			{
				emitInstance( visMask, baseFlags | nvrhi::rt::InstanceFlags::ForceOpaque, 0u );
				emitInstance( castMask, baseFlags | nvrhi::rt::InstanceFlags::ForceNonOpaque, suppressId );
			}
			else
			{
				const nvrhi::rt::InstanceFlags alphaFlag = ( liveAlpha || bucket.isDecal || ( suppressId != 0u && castMask != 0u ) )
					? nvrhi::rt::InstanceFlags::ForceNonOpaque
					: nvrhi::rt::InstanceFlags::ForceOpaque;
				emitInstance( visMask | castMask, baseFlags | alphaFlag, suppressId );
			}
		}
	}

	if( m_FrameInstances.Num() == 0 )
	{
		return false;
	}

	// Resolve raster shadow atlases and match viewDef->recordLights before packing frame lights
	nvrhi::ITexture* const rawShadowAtlasTex = ( globalImages != NULL && globalImages->shadowAtlasImage != NULL && globalImages->shadowAtlasImage->IsLoaded() )
		? globalImages->shadowAtlasImage->GetTextureHandle().Get() : NULL;
	nvrhi::ITexture* const rawShadowCacheTex = ( backEnd.GetShadowCacheAtlasViewTexture() != NULL )
		? backEnd.GetShadowCacheAtlasViewTexture() : rawShadowAtlasTex;
	const bool shadowAtlasEnabled = r_ssrRtShadowAtlas.GetBool()
		&& !r_skipShadows.GetBool()
		&& ( r_useShadowAtlas.GetInteger() != 0 )
		&& ( backEnd.shadowRowsBuffer != NULL )
		&& viewDef->listsBuilt
		&& ( viewDef->recordLights != NULL )
		&& ( viewDef->numRecordLights > 0 )
		&& ( viewDef->numShadowRows > 0 )
		&& ( rawShadowAtlasTex != NULL )
		&& ( rawShadowAtlasTex->getDesc().width > 0 );
	nvrhi::ITexture* const shadowAtlasTex = shadowAtlasEnabled ? rawShadowAtlasTex : m_DummyShadowTex.Get();
	nvrhi::ITexture* const shadowCacheAtlasTex = ( shadowAtlasEnabled && rawShadowCacheTex != NULL && rawShadowCacheTex->getDesc().width > 0 ) ? rawShadowCacheTex : shadowAtlasTex;
	nvrhi::IBuffer* const shadowRowsSrv = shadowAtlasEnabled ? backEnd.shadowRowsBuffer.Get() : m_DummyShadowRowsBuf.Get();
	nvrhi::ISampler* const shadowCompareSampler = backEnd.GetCommonPasses().m_LinearClampCompareSampler
		? backEnd.GetCommonPasses().m_LinearClampCompareSampler.Get() : m_ShadowCompareSampler.Get();

	static const int REC_HASH_SIZE = 2048;
	uint16 recHash[REC_HASH_SIZE];
	int maxShadowRows = 0;
	int sunRec = -1;
	float sunFade = 0.0f;
	int sunHalvings = 0;
	int numCascades = 0;
	if( shadowAtlasEnabled )
	{
		memset( recHash, 0, sizeof( recHash ) );
		const int recCount = Min( viewDef->numRecordLights, REC_HASH_SIZE - 1 );
		maxShadowRows = Min( viewDef->numShadowRows, MAX_RECORD_LIGHTS * 6 );
		for( int r = 0; r < recCount; r++ )
		{
			const recordLight_t& rec = viewDef->recordLights[r];
			if( sunRec < 0 && ( rec.flags & RLF_PARALLEL ) != 0u )
			{
				sunRec = r;
			}
			const int uid = rec.uniqueId;
			if( uid <= 0 )
			{
				continue;
			}
			uint32 slotIdx = ( ( uint32 )uid * 2654435761u ) & ( REC_HASH_SIZE - 1 );
			for( int probe = 0; probe < REC_HASH_SIZE; probe++ )
			{
				if( recHash[slotIdx] == 0u )
				{
					recHash[slotIdx] = ( uint16 )( r + 1 );
					break;
				}
				slotIdx = ( slotIdx + 1u ) & ( REC_HASH_SIZE - 1 );
			}
		}
		if( sunRec >= 0 && viewDef->lightListView != NULL )
		{
			const int sunFirst = viewDef->recordLights[sunRec].shadowRow;
			if( sunFirst >= 0 && sunFirst < maxShadowRows )
			{
				numCascades = Min( ( int )viewDef->lightListView->rowsOfRecord[sunRec], maxShadowRows - sunFirst );
			}
			for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
			{
				if( vLight->recordNumber == sunRec )
				{
					sunFade = vLight->shadowFadeOut;
					sunHalvings = vLight->parallel ? vLight->shadowSoftHalvings : 0;
					break;
				}
			}
		}
	}

	// Build lights + compact matching light-area masks when images are skipped on overflow
	const int totalSnapLights = rtView->numLights + rtView->numBlendLights;
	const uint32 lightAreaWords = rtView->lightAreaWords;
	m_FrameLights.SetNum( 0 );
	m_FrameLightCull.SetNum( 0 );
	m_FrameLightAreas.SetNum( 0 );
	int finalRegLights = 0;
	int finalBlendLights = 0;

	for( int i = 0; i < totalSnapLights; i++ )
	{
		const ssrRtLightSnapshot_t& srcL = rtView->lights[i];
		rtLight_t L = srcL.data;
		if( srcL.isEmitter )
		{
			L.meta[2] = 0u;
			L.meta[3] = 0u;
		}
		else
		{
			const uint32 projIdx = RegisterImage( srcL.projImage, globalImages->whiteImage, commandList, true );
			const uint32 fallIdx = RegisterImage( srcL.falloffImage, globalImages->whiteImage, commandList, true );
			if( projIdx == SSR_RT_NO_INDEX || fallIdx == SSR_RT_NO_INDEX )
			{
				continue;
			}
			L.meta[2] = projIdx;
			L.meta[3] = fallIdx;
		}
		int shadowRow = -1;
		uint32 recFlags = 0u;
		if( shadowAtlasEnabled && i < rtView->numLights && ( L.meta[0] & SSR_RT_LIGHT_SHADOWS ) != 0u && srcL.recordUniqueId > 0 )
		{
			const int uid = srcL.recordUniqueId;
			uint32 slotIdx = ( ( uint32 )uid * 2654435761u ) & ( REC_HASH_SIZE - 1 );
			for( int probe = 0; probe < REC_HASH_SIZE; probe++ )
			{
				const uint16 entry = recHash[slotIdx];
				if( entry == 0u )
				{
					break;
				}
				const int r = ( int )entry - 1;
				const recordLight_t& rec = viewDef->recordLights[r];
				if( rec.uniqueId == uid )
				{
					const bool parallelRec = ( rec.flags & RLF_PARALLEL ) != 0u;
					const bool pointRec = !parallelRec && ( rec.flags & RLF_POINT ) != 0u;
					const int neededRows = parallelRec ? numCascades : ( pointRec ? 6 : 1 );
					if( ( rec.flags & RLF_SHADOW_BODY ) != 0u && neededRows > 0 && rec.shadowRow >= 0 && rec.shadowRow + neededRows <= maxShadowRows )
					{
						shadowRow = rec.shadowRow;
						recFlags = rec.flags;
						L.spotDir = rec.spotDir;
					}
					break;
				}
				slotIdx = ( slotIdx + 1u ) & ( REC_HASH_SIZE - 1 );
			}
		}
		const int dstLightIdx = m_FrameLights.Append( L );
		uint32 atlasFlags = 0u;
		if( ( recFlags & RLF_SHADOW_BODY ) != 0u )
		{
			atlasFlags |= 1u;
		}
		if( ( recFlags & RLF_PARALLEL ) != 0u )
		{
			atlasFlags |= 2u;
		}
		if( ( recFlags & RLF_POINT ) != 0u )
		{
			atlasFlags |= 4u;
		}
		m_FrameLights[dstLightIdx].boundsMin.w = ( shadowRow >= 0 ) ? float( shadowRow ) : -1.0f;
		m_FrameLights[dstLightIdx].boundsMax.w = float( atlasFlags );
		rtLightCull_t lc;
		lc.boundsMin = L.boundsMin;
		lc.boundsMax = L.boundsMax;
		lc.boundsMin.w = 0.0f;
		lc.boundsMax.w = 0.0f;
		lc.meta[0] = L.meta[0];
		lc.meta[1] = ( lightAreaWords > 0u ) ? rtView->lightAreas[( size_t )i * ( size_t )lightAreaWords] : 0xFFFFFFFFu;
		lc.meta[2] = 0u;
		lc.meta[3] = 0u;
		m_FrameLightCull.Append( lc );
		if( lightAreaWords > 0u )
		{
			const int oldA = m_FrameLightAreas.Num();
			m_FrameLightAreas.SetNum( oldA + ( int )lightAreaWords );
			memcpy( m_FrameLightAreas.Ptr() + oldA, rtView->lightAreas + i * ( int )lightAreaWords, ( size_t )lightAreaWords * sizeof( uint32 ) );
		}
		if( i < rtView->numLights )
		{
			finalRegLights++;
		}
		else
		{
			finalBlendLights++;
		}
	}

	const uint32 maxMissPixels = ( uint32 )traceW * ( uint32 )traceH;
	if( !EnsurePerFrameBuffers(
			maxMissPixels,
			( uint32 )m_FrameInstances.Num(),
			( uint32 )m_FrameLights.Num(),
			( uint32 )m_FrameGridAreas.Num(),
			( uint32 )m_FrameDynSurfMap.Num(),
			( uint32 )m_FrameDynSurfaces.Num(),
			( uint32 )m_FrameDynInters.Num(),
			( uint32 )m_FrameDynAlphas.Num(),
			( uint32 )m_FrameDynStages.Num(),
			( uint32 )m_FrameDynDualLayers.Num(),
			( uint32 )m_FrameLightAreas.Num(),
			( uint32 )rtView->numInstAreas,
			slot ) )
	{
		return false;
	}

	// Upload per-frame TLAS (fast trace; early-out on forced mode, epoch change, or count change before exact memcmp), SSBOs, constants & bindless descriptors
	const bool forceTlasRebuild = ( r_ssrRtTlasMode.GetInteger() > 0 );
	bool needTlasRebuild = forceTlasRebuild ||
						   !m_TlasBuilt[slot] ||
						   m_TlasBlasEpoch[slot] != m_BlasEpoch ||
						   m_TlasAnimEpoch[slot] != m_AnimUpdateEpoch ||
						   m_TlasInstCache[slot].Num() != m_FrameInstances.Num();
	if( !needTlasRebuild && m_FrameInstances.Num() > 0 )
	{
		needTlasRebuild = ( memcmp( m_TlasInstCache[slot].Ptr(), m_FrameInstances.Ptr(), ( size_t )m_FrameInstances.Num() * sizeof( nvrhi::rt::InstanceDesc ) ) != 0 );
	}
	if( needTlasRebuild )
	{
		ProfileZoneBegin( commandList, SSR_RT_ZONE_TLAS );
		commandList->buildTopLevelAccelStruct( m_Tlas[slot], m_FrameInstances.Ptr(), m_FrameInstances.Num(), m_TlasBuildFlags[slot] );
		ProfileZoneEnd( commandList, SSR_RT_ZONE_TLAS );
		m_TlasBlasEpoch[slot] = m_BlasEpoch;
		m_TlasAnimEpoch[slot] = m_AnimUpdateEpoch;
		m_TlasBuilt[slot] = true;
		if( !forceTlasRebuild )
		{
			m_TlasInstCache[slot].SetNum( m_FrameInstances.Num() );
			if( m_FrameInstances.Num() > 0 )
			{
				memcpy( m_TlasInstCache[slot].Ptr(), m_FrameInstances.Ptr(), ( size_t )m_FrameInstances.Num() * sizeof( nvrhi::rt::InstanceDesc ) );
			}
		}
		else
		{
			m_TlasInstCache[slot].SetNum( 0 );
		}
	}
	commandList->writeBuffer( m_InstanceBuf[slot], m_FrameInstanceData.Ptr(), ( size_t )m_FrameInstanceData.Num() * sizeof( rtInstanceData_t ) );
	if( m_FrameLights.Num() > 0 )
	{
		commandList->writeBuffer( m_LightBuf[slot], m_FrameLights.Ptr(), ( size_t )m_FrameLights.Num() * sizeof( rtLight_t ) );
		commandList->writeBuffer( m_LightCullBuf[slot], m_FrameLightCull.Ptr(), ( size_t )m_FrameLightCull.Num() * sizeof( rtLightCull_t ) );
	}
	commandList->writeBuffer( m_GridAreaBuf[slot], m_FrameGridAreas.Ptr(), ( size_t )m_FrameGridAreas.Num() * sizeof( rtGridArea_t ) );
	if( m_FrameDynSurfMap.Num() > 0 )
	{
		commandList->writeBuffer( m_DynSurfMapBuf[slot], m_FrameDynSurfMap.Ptr(), ( size_t )m_FrameDynSurfMap.Num() * sizeof( uint32 ) );
	}
	if( m_FrameDynSurfaces.Num() > 0 )
	{
		commandList->writeBuffer( m_DynSurfaceBuf[slot], m_FrameDynSurfaces.Ptr(), ( size_t )m_FrameDynSurfaces.Num() * sizeof( rtSurface_t ) );
	}
	if( m_FrameDynInters.Num() > 0 )
	{
		commandList->writeBuffer( m_DynInterBuf[slot], m_FrameDynInters.Ptr(), ( size_t )m_FrameDynInters.Num() * sizeof( rtInter_t ) );
	}
	if( m_FrameDynAlphas.Num() > 0 )
	{
		commandList->writeBuffer( m_DynAlphaBuf[slot], m_FrameDynAlphas.Ptr(), ( size_t )m_FrameDynAlphas.Num() * sizeof( rtAlpha_t ) );
	}
	if( m_FrameDynStages.Num() > 0 )
	{
		commandList->writeBuffer( m_DynStageBuf[slot], m_FrameDynStages.Ptr(), ( size_t )m_FrameDynStages.Num() * sizeof( rtStage_t ) );
	}
	if( m_FrameDynDualLayers.Num() > 0 )
	{
		commandList->writeBuffer( m_DynDualLayerBuf[slot], m_FrameDynDualLayers.Ptr(), ( size_t )m_FrameDynDualLayers.Num() * sizeof( rtDualLayer_t ) );
	}
	if( m_FrameLightAreas.Num() > 0 )
	{
		commandList->writeBuffer( m_LightAreaBuf[slot], m_FrameLightAreas.Ptr(), ( size_t )m_FrameLightAreas.Num() * sizeof( uint32 ) );
	}
	if( rtView->numInstAreas > 0 )
	{
		commandList->writeBuffer( m_InstAreaBuf[slot], rtView->instAreas, ( size_t )rtView->numInstAreas * sizeof( uint32 ) );
	}

	UpdateBindlessSlot( slot );

	// Ensure non-permanent UAV textures bound via bindless descriptor table are in ShaderResource state
	if( m_FrameUavTexes.Num() > 0 )
	{
		for( int u = 0; u < m_FrameUavTexes.Num(); u++ )
		{
			commandList->setTextureState( m_FrameUavTexes[u], nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource );
		}
		commandList->commitBarriers();
	}

	const int debugMode = r_ssrRtDebug.GetInteger();
	nvrhi::ITexture* debugTex = m_DummyDebug.Get();
	if( debugMode == 1 || debugMode == 3 )
	{
		nvrhi::ITexture* ssrDbg = ssrPass->EnsureDebugTexture();
		if( ssrDbg != NULL )
		{
			debugTex = ssrDbg;
		}
	}

	ssrRtConstants_t rtConst;
	// the shaders' mode: r_ssrRtDebug's, or 4 / 5 where the caller skipped the planar passes and every planar pixel ( 4 ) or
	// every second half-size texel of them ( 5 ) takes a ray ( r_pprRays 1 / 2; ssr_rt_classify.cs.hlsl )
	const int shaderMode = ( debugMode == 0 && planarRayLevel > 0 ) ? ( 3 + Min( planarRayLevel, 2 ) ) : debugMode;
	rtConst.rtParms0.Set( r_ssrRtMaxRoughness.GetFloat(), r_ssrRtConfThreshold.GetFloat(), Max( ssrConst.parms0[0], 100.0f ), ( float )shaderMode );
	rtConst.rtParms1.Set( 0.05f, 0.25f, 0.05f, rtView->ambientScale );
	rtConst.renderOrigin.Set( ( float )viewDef->renderOrigin.x, ( float )viewDef->renderOrigin.y, ( float )viewDef->renderOrigin.z, r_emissiveScale.GetFloat() );
	rtConst.counts[0] = ( uint32 )finalRegLights;
	rtConst.counts[1] = ( uint32 )m_FrameGridAreas.Num();
	rtConst.counts[2] = maxMissPixels;
	rtConst.counts[3] = ( uint32 )m_SkyCubes.Num();
	rtConst.counts2[0] = ( uint32 )finalBlendLights;
	rtConst.counts2[1] = lightAreaWords;
	uint32 numOpaquePlanes = 0u;
	if( viewDef->pprView != NULL && viewDef->pprView->numOpaquePlanes > 0 )
	{
		numOpaquePlanes = ( uint32 )Min( viewDef->pprView->numOpaquePlanes, Min( PPR_MAX_PLANES, 8 ) );
		for( uint32 pi = 0u; pi < numOpaquePlanes; pi++ )
		{
			rtConst.pprPlanes[pi] = viewDef->pprView->opaquePlanes[pi].plane;
		}
	}
	for( uint32 pi = numOpaquePlanes; pi < 8u; pi++ )
	{
		rtConst.pprPlanes[pi].Zero();
	}
	nvrhi::ITexture* depthCubeTex = m_DummyCube.Get();
	{
		idImage* img = viewDef->depthImage;
		if( img != NULL )
		{
			if( !img->IsLoaded() )
			{
				img->ActuallyLoadImage( true, commandList );
			}
			nvrhi::ITexture* tex = img->GetTextureHandle().Get();
			if( tex != NULL && img->GetOpts().textureType == DTT_CUBIC && !img->GetOpts().isRenderTarget && tex->getDesc().dimension == nvrhi::TextureDimension::TextureCube )
			{
				depthCubeTex = tex;
			}
		}
	}
	const bool depthCubeValid = ( depthCubeTex != m_DummyCube.Get() );

	rtConst.counts2[2] = numOpaquePlanes;
	if( anyDecalInst && !decalWorldBounds.IsCleared() )
	{
		decalWorldBounds.ExpandSelf( 0.5f );
		rtConst.counts2[3] = 1u;
		rtConst.decalBoundsMin.Set( decalWorldBounds[0].x, decalWorldBounds[0].y, decalWorldBounds[0].z, 0.0f );
		rtConst.decalBoundsMax.Set( decalWorldBounds[1].x, decalWorldBounds[1].y, decalWorldBounds[1].z, 0.0f );
	}
	else
	{
		rtConst.counts2[3] = 0u;
		rtConst.decalBoundsMin.Zero();
		rtConst.decalBoundsMax.Zero();
	}
	// WP-RR1 (R-16): plumb r_probeContactFloor unconditionally in unused decalBoundsMin.w
	rtConst.decalBoundsMin.w = idMath::ClampFloat( 0.0f, 1.0f, r_probeContactFloor.GetFloat() );
	VolumetricFogPass::FillRtFogFallback( viewDef, rtConst.fogFallback0, rtConst.fogFallback1 );

	const float lightScale = R_LightScaleForView( viewDef );
	// WP-RR1 (R-16): decouple valid radiance/SH probes from depth-cube march eligibility
	const bool canMarchDepth = !viewDef->probeBoundsRel.IsCleared();
	const bool hasProbes =
		( viewDef->radianceImages[0] != NULL && viewDef->radianceImages[0] != globalImages->defaultUACRadianceCube ) ||
		( viewDef->radianceImages[1] != NULL && viewDef->radianceImages[1] != globalImages->defaultUACRadianceCube ) ||
		( viewDef->radianceImages[2] != NULL && viewDef->radianceImages[2] != globalImages->defaultUACRadianceCube );
	const float probeFarDist = ( hasProbes && canMarchDepth ) ? ( viewDef->probeBoundsRel[1] - viewDef->probeBoundsRel.GetCenter() ).Length() : 0.0f;
	float blend0 = 0.0f;
	float blend1 = 0.0f;
	float blend2 = 0.0f;
	if( hasProbes )
	{
		blend0 = ( viewDef->radianceImages[0] != NULL && viewDef->radianceImages[0] != globalImages->defaultUACRadianceCube ) ? Max( 0.0f, viewDef->radianceImageBlends.x ) : 0.0f;
		blend1 = ( viewDef->radianceImages[1] != NULL && viewDef->radianceImages[1] != globalImages->defaultUACRadianceCube ) ? Max( 0.0f, viewDef->radianceImageBlends.y ) : 0.0f;
		blend2 = ( viewDef->radianceImages[2] != NULL && viewDef->radianceImages[2] != globalImages->defaultUACRadianceCube ) ? Max( 0.0f, viewDef->radianceImageBlends.z ) : 0.0f;
		const float blendSum = blend0 + blend1 + blend2;
		if( blendSum > 1e-4f )
		{
			const float invSum = 1.0f / blendSum;
			blend0 *= invSum;
			blend1 *= invSum;
			blend2 *= invSum;
		}
		else if( viewDef->radianceImages[0] != NULL && viewDef->radianceImages[0] != globalImages->defaultUACRadianceCube )
		{
			blend0 = 1.0f;
		}
		else if( viewDef->radianceImages[1] != NULL && viewDef->radianceImages[1] != globalImages->defaultUACRadianceCube )
		{
			blend1 = 1.0f;
		}
		else
		{
			blend2 = 1.0f;
		}
	}
	const bool ssrWeightFix = r_ssrWeightFix.GetBool();
	const float rtIblScale = ssrWeightFix ? Max( 0.0f, r_iblSpecularScale.GetFloat() ) : lightScale;
	rtConst.probeParms0.Set( rtIblScale, blend0, blend1, blend2 );
	rtConst.probeParms1.Set(
		probeFarDist,
		r_useLightGrid.GetBool() ? 1.0f : 0.0f,
		( r_probeNormalize.GetBool() || r_probeReflectionDim.GetInteger() > 0 ) ? 1.0f : 0.0f,
		( r_ambientMultiBounce.GetInteger() > 0 ) ? 1.0f : 0.0f );
	for( int i = 0; i < 3; i++ )
	{
		rtConst.probePos[i] = ( hasProbes && canMarchDepth ) ? viewDef->probePositionsRel[i] : vec4_zero;
	}
	bool hasProbeSh = hasProbes;
	if( !hasProbeSh )
	{
		const idVec4& sh0 = viewDef->shIrradiance[0];
		hasProbeSh = ( sh0.x * sh0.x + sh0.y * sh0.y + sh0.z * sh0.z ) > 0.0f;
	}
	for( int i = 0; i < 9; i++ )
	{
		rtConst.probeSh[i] = hasProbeSh ? viewDef->shIrradiance[i] : vec4_zero;
	}
	const float decalNormStrength = r_decalNormals.GetBool() ? Max( 0.0f, r_decalNormalsStrength.GetFloat() ) : 0.0f;
	// TRACK K ( 2026-12-13 ): last frame's picture ( the reflections' colour chain ) gives a reflecting hit the reflection the
	// screen shows on it ( ssr_rt_miss.cs.hlsl, RtScreenBounce ). It is whole, and described in the trace's constants, only
	// in a view whose screen-space trace ran ( the caller's chainWhole ); elsewhere the shader keeps the probe
	nvrhi::ITexture* const chainColor = ssrPass->GetColor();
	const bool useChain = chainWhole && chainColor != NULL && ScreenBounceEnabled();
	const float shadeFlags = ( r_ssrRtEyeShade.GetBool() ? 1.0f : 0.0f )
							 + ( useChain ? 2.0f : 0.0f )
							 + ( shadowAtlasEnabled ? 4.0f : 0.0f )
							 + ( ssrWeightFix ? 8.0f : 0.0f );
	rtConst.shadeParms.Set( idMath::ClampFloat( 0.0f, 1.0f, r_aoMicroShadows.GetFloat() ), depthCubeValid ? 1.0f : 0.0f, decalNormStrength, shadeFlags );
	const float invShadowAtlas = 1.0f / ( float )Max( 1u, shadowAtlasTex->getDesc().width );
	const float invShadowCache = 1.0f / ( float )Max( 1u, shadowCacheAtlasTex->getDesc().width );
	rtConst.shadowBias.Set(
		R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), sunHalvings ),
		R_LocalShadowBiasScale(),
		( shadowAtlasEnabled && numCascades > 0 ) ? ( float )numCascades : 0.0f,
		sunFade );
	rtConst.shadowFilter.Set(
		shadowAtlasEnabled ? ( float )r_shadowMapSamples.GetInteger() : 0.0f,
		invShadowAtlas,
		invShadowCache,
		r_shadowMapJitterScale.GetFloat() );
	rtConst.pbrScaleParms.Set(
		Max( 0.0f, r_specularScale.GetFloat() ),
		idMath::ClampFloat( 0.1f, 2.0f, r_roughnessScale.GetFloat() ),
		0.0f,
		0.0f );

	commandList->writeBuffer( m_RtConstants, &rtConst, sizeof( rtConst ) );

	void* classifyKeys[7] = { hiZ, normals, resolvedTex, traceTex, debugTex, ssrConstBuf, m_MissList.Get() };
	if( !m_ClassifySet[slot] || memcmp( m_ClassifyInputs[slot], classifyKeys, sizeof( classifyKeys ) ) != 0 )
	{
		nvrhi::BindingSetDesc csDesc;
		csDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, ssrConstBuf ),
			nvrhi::BindingSetItem::ConstantBuffer( 2, m_RtConstants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 1, resolvedTex ),
			nvrhi::BindingSetItem::Texture_SRV( 2, normals ),
			nvrhi::BindingSetItem::Texture_UAV( 0, traceTex ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, m_MissList ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 2, m_MissCounter ),
			nvrhi::BindingSetItem::Texture_UAV( 3, debugTex )
		};
		m_ClassifySet[slot] = m_Device->createBindingSet( csDesc, m_ClassifyLayout );
		memcpy( m_ClassifyInputs[slot], classifyKeys, sizeof( classifyKeys ) );
	}

	auto skyTex = [&]( int c ) -> nvrhi::ITexture*
	{
		if( c < m_SkyCubes.Num() && m_SkyCubes[c] != NULL && m_SkyCubes[c]->GetTextureHandle() != NULL )
		{
			return m_SkyCubes[c]->GetTextureHandle();
		}
		if( m_SkyCubes.Num() > 0 && m_SkyCubes[0] != NULL && m_SkyCubes[0]->GetTextureHandle() != NULL )
		{
			return m_SkyCubes[0]->GetTextureHandle();
		}
		return m_DummyCube.Get();
	};
	auto radTex = [&]( int c ) -> nvrhi::ITexture*
	{
		idImage* img = ( c >= 0 && c < 3 ) ? viewDef->radianceImages[c] : NULL;
		if( img != NULL )
		{
			if( !img->IsLoaded() )
			{
				img->ActuallyLoadImage( true, commandList );
			}
			nvrhi::ITexture* tex = img->GetTextureHandle().Get();
			if( tex != NULL && img->GetOpts().textureType == DTT_CUBIC && !img->GetOpts().isRenderTarget && tex->getDesc().dimension == nvrhi::TextureDimension::TextureCube )
			{
				return tex;
			}
		}
		return m_DummyCube.Get();
	};
	nvrhi::ITexture* brdfTex = NULL;
	{
		idImage* img = globalImages->brdfLutImage;
		if( img != NULL )
		{
			if( !img->IsLoaded() )
			{
				img->ActuallyLoadImage( true, commandList );
			}
			nvrhi::ITexture* tex = img->GetTextureHandle().Get();
			if( tex != NULL && img->GetOpts().textureType == DTT_2D && !img->GetOpts().isRenderTarget && img->GetOpts().samples <= 1 )
			{
				brdfTex = tex;
			}
		}
		if( brdfTex == NULL && globalImages->whiteImage != NULL )
		{
			if( !globalImages->whiteImage->IsLoaded() )
			{
				globalImages->whiteImage->ActuallyLoadImage( true, commandList );
			}
			brdfTex = globalImages->whiteImage->GetTextureHandle().Get();
		}
	}
	nvrhi::ITexture* blackTex = NULL;
	if( globalImages != NULL && globalImages->blackImage != NULL )
	{
		if( !globalImages->blackImage->IsLoaded() )
		{
			globalImages->blackImage->ActuallyLoadImage( true, commandList );
		}
		nvrhi::ITexture* tex = globalImages->blackImage->GetTextureHandle().Get();
		if( tex != NULL && globalImages->blackImage->GetOpts().textureType == DTT_2D && !globalImages->blackImage->GetOpts().isRenderTarget && globalImages->blackImage->GetOpts().samples <= 1 )
		{
			blackTex = tex;
		}
	}
	// the chain's slot is never left empty: blackImage (or the BRDF LUT) stands in where !useChain or _ssrColor is unallocated
	nvrhi::ITexture* const dummyChainTex = ( blackTex != NULL ) ? blackTex : brdfTex;
	nvrhi::ITexture* const chainTex = ( useChain && chainColor != NULL ) ? chainColor : dummyChainTex;
	if( brdfTex == NULL || chainTex == NULL )
	{
		return false;
	}
	nvrhi::IBuffer* const preSkinVertSrv = ( preSkinPoolBuf != nullptr ) ? preSkinPoolBuf : preSkinManager.GetDummyRawBuffer();
	if( preSkinVertSrv == nullptr )
	{
		return false;
	}
	// 2B-P2-1: refresh m_MaterialSampler if pixelated/anisotropic settings changed since Init()
	// (or after invalidation), retiring cached miss binding sets that hold the previous sampler.
	{
		const bool wantPixelated = R_UsePixelatedLook();
		const float wantMaxAniso = wantPixelated ? 1.0f : ( float )idMath::ClampInt( 1, 16, r_maxAnisotropicFiltering.GetInteger() );
		const bool wantLinear = !wantPixelated;
		bool needSamplerRefresh = !m_MaterialSampler;
		if( !needSamplerRefresh )
		{
			const nvrhi::SamplerDesc& curDesc = m_MaterialSampler->getDesc();
			if( curDesc.minFilter != wantLinear || curDesc.magFilter != wantLinear || curDesc.mipFilter != wantLinear
					|| curDesc.maxAnisotropy != wantMaxAniso )
			{
				needSamplerRefresh = true;
			}
		}
		if( needSamplerRefresh )
		{
			nvrhi::SamplerDesc sd;
			sd.setAllFilters( wantLinear ).setAllAddressModes( nvrhi::SamplerAddressMode::Repeat ).setMaxAnisotropy( wantMaxAniso );
			nvrhi::SamplerHandle newSampler = m_Device->createSampler( sd );
			if( newSampler )
			{
				m_MaterialSampler = newSampler;
				for( int rs = 0; rs < SSR_RT_RING_SLOTS; rs++ )
				{
					for( int fs = 0; fs < SSR_RT_FOG_SLOTS; fs++ )
					{
						RetireBindingSet( slot, m_MissBindingSet[rs][fs] );
						m_MissBindingSet[rs][fs] = nullptr;
						m_MissSetPreSkinGen[rs][fs] = 0;
						m_MissSetStamp[rs][fs] = 0;
						memset( m_MissSetKeys[rs][fs], 0, sizeof( m_MissSetKeys[rs][fs] ) );
					}
				}
			}
		}
	}
	nvrhi::IBuffer* const animVertSrv = m_AnimVertBuf ? m_AnimVertBuf.Get() : m_VertBuf.Get();
	void* keys[47] =
	{
		m_Tlas[slot].Get(), ssrConstBuf, fogParmsBuf, hiZ, normals,
		fogVolume, fogResolved, traceTex, debugTex,
		m_InstanceBuf[slot].Get(), m_LightBuf[slot].Get(), m_LightCullBuf[slot].Get(), m_GridAreaBuf[slot].Get(),
		m_DynSurfMapBuf[slot].Get(), m_DynSurfaceBuf[slot].Get(), m_DynInterBuf[slot].Get(),
		m_DynAlphaBuf[slot].Get(), m_DynStageBuf[slot].Get(), m_DynDualLayerBuf[slot].Get(),
		m_LightAreaBuf[slot].Get(), m_InstAreaBuf[slot].Get(),
		m_VertBuf.Get(), m_TriVertBuf.Get(), m_TriBuf.Get(), m_SurfaceBuf.Get(), m_InterBuf.Get(),
		m_AlphaBuf.Get(), m_StageBuf.Get(), m_DualLayerBuf.Get(), m_MissList.Get(), m_MissCounter.Get(),
		skyTex( 0 ), skyTex( 1 ), skyTex( 2 ), skyTex( 3 ),
		radTex( 0 ), radTex( 1 ), radTex( 2 ), brdfTex, depthCubeTex, chainTex, animVertSrv,
		shadowRowsSrv, shadowAtlasTex, shadowCacheAtlasTex, preSkinVertSrv, shadowCompareSampler
	};
	static_assert( sizeof( m_MissSetKeys[0][0] ) == sizeof( keys ), "m_MissSetKeys size mismatch" );

	// 2-slot cache per execution slot for ping-ponging fogResolved without set churn (R2-10)
	int fogIdx = -1;
	for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
	{
		if( m_MissBindingSet[slot][f] && m_MissSetPreSkinGen[slot][f] == curPreSkinPoolGen && memcmp( m_MissSetKeys[slot][f], keys, sizeof( keys ) ) == 0 )
		{
			fogIdx = f;
			break;
		}
	}
	if( fogIdx < 0 )
	{
		fogIdx = ( m_MissSetStamp[slot][0] <= m_MissSetStamp[slot][1] ) ? 0 : 1;
		nvrhi::BindingSetDesc msDesc;
		msDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, ssrConstBuf ),
			nvrhi::BindingSetItem::ConstantBuffer( 1, fogParmsBuf ),
			nvrhi::BindingSetItem::ConstantBuffer( 2, m_RtConstants ),
			nvrhi::BindingSetItem::RayTracingAccelStruct( 0, m_Tlas[slot] ),
			nvrhi::BindingSetItem::Texture_SRV( 1, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 2, normals ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, m_MissList ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 4, m_InstanceBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, m_TriBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 6, m_TriVertBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 7, m_VertBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 8, m_SurfaceBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 9, m_InterBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 10, m_AlphaBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, m_StageBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 12, m_LightBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 13, m_GridAreaBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 14, m_MissCounter ),
			nvrhi::BindingSetItem::Texture_SRV( 15, fogVolume ),
			nvrhi::BindingSetItem::Texture_SRV( 16, fogResolved ),
			nvrhi::BindingSetItem::Texture_SRV( 17, skyTex( 0 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 18, skyTex( 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 19, skyTex( 2 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 20, skyTex( 3 ) ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 21, m_DynSurfMapBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 22, m_DynSurfaceBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 23, m_DynInterBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 24, m_DynAlphaBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 25, m_DynStageBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 26, m_LightAreaBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 27, m_InstAreaBuf[slot] ),
			nvrhi::BindingSetItem::Texture_SRV( 28, radTex( 0 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 29, radTex( 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 30, radTex( 2 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 31, brdfTex ),
			nvrhi::BindingSetItem::Texture_SRV( 32, depthCubeTex ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 33, m_DualLayerBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 34, m_DynDualLayerBuf[slot] ),
			nvrhi::BindingSetItem::Texture_SRV( 35, chainTex ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 36, m_LightCullBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, animVertSrv ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 38, shadowRowsSrv ),
			nvrhi::BindingSetItem::Texture_SRV( 39, shadowAtlasTex ),
			nvrhi::BindingSetItem::Texture_SRV( 40, shadowCacheAtlasTex ),
			nvrhi::BindingSetItem::RawBuffer_SRV( 41, preSkinVertSrv ),
			nvrhi::BindingSetItem::Sampler( 0, m_MaterialSampler ),
			nvrhi::BindingSetItem::Sampler( 1, m_LightBorderSampler ),
			nvrhi::BindingSetItem::Sampler( 2, m_LinearClampSampler ),
			nvrhi::BindingSetItem::Sampler( 3, m_ZeroAlphaSampler ),
			nvrhi::BindingSetItem::Sampler( 4, shadowCompareSampler ),
			nvrhi::BindingSetItem::Sampler( 5, m_LinearClampSampler ),
			nvrhi::BindingSetItem::Texture_UAV( 0, traceTex ),
			nvrhi::BindingSetItem::Texture_UAV( 1, debugTex )
		};
		RetireBindingSet( slot, m_MissBindingSet[slot][fogIdx] );
		m_MissBindingSet[slot][fogIdx] = m_Device->createBindingSet( msDesc, m_MissLayout );
		memcpy( m_MissSetKeys[slot][fogIdx], keys, sizeof( keys ) );
		m_MissSetPreSkinGen[slot][fogIdx] = curPreSkinPoolGen;
	}
	m_MissSetStamp[slot][fogIdx] = m_MissSetStampSeq++;

	if( !m_ClassifySet[slot] || !m_MissBindingSet[slot][fogIdx] )
	{
		return false;
	}

	nvrhi::utils::TextureUavBarrier( commandList, traceTex );
	if( debugMode == 1 || debugMode == 3 )
	{
		nvrhi::utils::TextureUavBarrier( commandList, debugTex );
	}
	commandList->clearBufferUInt( m_MissCounter, 0u );

	// 1. Classify SSR misses & low-confidence pixels
	ProfileZoneBegin( commandList, SSR_RT_ZONE_CLASSIFY );
	{
		nvrhi::ComputeState state;
		state.pipeline = m_ClassifyPipeline;
		state.bindings = { m_ClassifySet[slot] };
		commandList->setComputeState( state );
		commandList->dispatch( ( uint32 )( traceW + 7 ) / 8u, ( uint32 )( traceH + 7 ) / 8u, 1u );
	}
	nvrhi::utils::BufferUavBarrier( commandList, m_MissCounter );
	nvrhi::utils::BufferUavBarrier( commandList, m_MissList );
	if( debugMode == 1 || debugMode == 3 )
	{
		nvrhi::utils::TextureUavBarrier( commandList, debugTex );
	}

	// 2. Finalize DispatchIndirect arguments
	{
		nvrhi::ComputeState state;
		state.pipeline = m_FinalizePipeline;
		state.bindings = { m_FinalizeSet };
		commandList->setComputeState( state );
		commandList->dispatch( 1u, 1u, 1u );
	}
	nvrhi::utils::BufferUavBarrier( commandList, m_IndirectArgs );
	ProfileZoneEnd( commandList, SSR_RT_ZONE_CLASSIFY );

	commandList->setTextureState( shadowAtlasTex, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), nvrhi::ResourceStates::ShaderResource );
	if( shadowCacheAtlasTex != shadowAtlasTex )
	{
		commandList->setTextureState( shadowCacheAtlasTex, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), nvrhi::ResourceStates::ShaderResource );
	}
	commandList->commitBarriers();

	// 3. Inline RayQuery trace + shading + froxel fog for classified pixels
	ProfileZoneBegin( commandList, SSR_RT_ZONE_MISS );
	{
		nvrhi::ComputeState state;
		state.pipeline = m_MissPipeline;
		state.bindings = { m_MissBindingSet[slot][fogIdx], m_BindlessTable[slot] };
		state.indirectParams = m_IndirectArgs;
		commandList->setComputeState( state );
		commandList->dispatchIndirect( 0u );
	}
	nvrhi::utils::TextureUavBarrier( commandList, traceTex );
	ProfileZoneEnd( commandList, SSR_RT_ZONE_MISS );

	return true;
}
