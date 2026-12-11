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
#include "precompiled.h"
#pragma hdrstop

#include "SsrRtPass.h"
#include "../RenderWorld_local.h"

#include <nvrhi/utils.h>
#include <limits.h>

extern idCVar r_lightScale;
extern idCVar r_emissiveScale;
extern idCVar r_forceShadowMapsOnAlphaTestedSurfaces;

// CVars defined for WP-RTSSR (declared extern in RenderCommon.h)
idCVar r_ssrRtFallback( "r_ssrRtFallback", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "WP-RTSSR: fall back to VK_KHR_ray_query tracing when screen-space reflections miss or have low confidence" );
idCVar r_ssrRtMaxRoughness( "r_ssrRtMaxRoughness", "0.55", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-RTSSR: maximum surface roughness eligible for RT reflection fallback (0..1)", 0.0f, 1.0f );
idCVar r_ssrRtConfThreshold( "r_ssrRtConfThreshold", "0.85", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-RTSSR: SSR confidence below this value triggers RT fallback blending (0.05..1)", 0.05f, 1.0f );
idCVar r_ssrRtDebug( "r_ssrRtDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-RTSSR debug overlay: 0=off, 1=source mask (green=SSR, magenta=RT hit, blue=RT miss), 2=force RT on all smooth pixels, 3=RT hit normals", 0, 3 );

// External render helpers verified in tr_frontend_addlights.cpp / tr_frontend_lightlists.cpp / RenderBackend.cpp
extern bool R_BakeViewLight( const idRenderLightLocal* light, const renderView_t& view, float* regs, viewEmitter_t* emitter, viewLight_t* vLight, bool reference = false );
extern void R_LightListBakeRecord( const viewLight_t* vLight, float lightScale, recordLight_t& rec );
extern void RB_GetShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture, float matrix[16] );
extern void RB_BakeTextureMatrixIntoTexgen( idPlane lightProject[3], const float* textureMatrix );

// Measured in RenderWorld_lightgrid_rays.cpp: Doom's front faces are CCW against Vulkan default CW.
static const bool SSR_RT_FRONT_COUNTERCLOCKWISE = true;

// Local blend codes matching ssr_rt_common.inc.hlsl
static const int SSR_RT_BLEND_ZERO					= 0;
static const int SSR_RT_BLEND_ONE					= 1;
static const int SSR_RT_BLEND_OTHER_COLOR			= 2;
static const int SSR_RT_BLEND_ONE_MINUS_OTHER_COLOR	= 3;
static const int SSR_RT_BLEND_SRC_ALPHA				= 4;
static const int SSR_RT_BLEND_ONE_MINUS_SRC_ALPHA	= 5;

static int RtBlendCode( uint64 factor, bool source )
{
	if( source )
	{
		switch( factor )
		{
			case GLS_SRCBLEND_ZERO:					return SSR_RT_BLEND_ZERO;
			case GLS_SRCBLEND_ONE:					return SSR_RT_BLEND_ONE;
			case GLS_SRCBLEND_DST_COLOR:			return SSR_RT_BLEND_OTHER_COLOR;
			case GLS_SRCBLEND_ONE_MINUS_DST_COLOR:	return SSR_RT_BLEND_ONE_MINUS_OTHER_COLOR;
			case GLS_SRCBLEND_SRC_ALPHA:			return SSR_RT_BLEND_SRC_ALPHA;
			case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:	return SSR_RT_BLEND_ONE_MINUS_SRC_ALPHA;
			default:								return -1;
		}
	}
	switch( factor )
	{
		case GLS_DSTBLEND_ZERO:					return SSR_RT_BLEND_ZERO;
		case GLS_DSTBLEND_ONE:					return SSR_RT_BLEND_ONE;
		case GLS_DSTBLEND_SRC_COLOR:			return SSR_RT_BLEND_OTHER_COLOR;
		case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR:	return SSR_RT_BLEND_ONE_MINUS_OTHER_COLOR;
		case GLS_DSTBLEND_SRC_ALPHA:			return SSR_RT_BLEND_SRC_ALPHA;
		case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA:	return SSR_RT_BLEND_ONE_MINUS_SRC_ALPHA;
		default:								return -1;
	}
}

static int RtBlendWord( uint64 bits )
{
	if( ( bits & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
	{
		return -1;
	}
	const int src = RtBlendCode( bits & GLS_SRCBLEND_BITS, true );
	const int dst = RtBlendCode( bits & GLS_DSTBLEND_BITS, false );
	if( src < 0 || dst < 0 )
	{
		return -1;
	}
	const int mask = ( ( bits & GLS_REDMASK ) ? 1 : 0 ) | ( ( bits & GLS_GREENMASK ) ? 2 : 0 ) | ( ( bits & GLS_BLUEMASK ) ? 4 : 0 );
	return src | ( dst << 4 ) | ( mask << 8 );
}

static uint32 RtSamplerCode( idImage* image )
{
	if( image == NULL )
	{
		return 0u;
	}
	const nvrhi::SamplerDesc* desc = image->GetSamplerDesc();
	if( desc == NULL || desc->addressU == nvrhi::SamplerAddressMode::Repeat || desc->addressU == nvrhi::SamplerAddressMode::Wrap )
	{
		return 0u;
	}
	if( desc->addressU == nvrhi::SamplerAddressMode::ClampToBorder || desc->addressU == nvrhi::SamplerAddressMode::Border )
	{
		return ( desc->borderColor.a < 0.5f ) ? 3u : 1u;
	}
	return 2u;
}

static void RtEvalStageMatrix( const shaderStage_t* stage, const float* regs, idVec4& S, idVec4& T )
{
	if( stage->texture.hasMatrix )
	{
		S.Set( regs[stage->texture.matrix[0][0]], regs[stage->texture.matrix[0][1]], 0.0f, regs[stage->texture.matrix[0][2]] );
		T.Set( regs[stage->texture.matrix[1][0]], regs[stage->texture.matrix[1][1]], 0.0f, regs[stage->texture.matrix[1][2]] );
		if( S.w < -40.0f || S.w > 40.0f )
		{
			S.w -= idMath::Ftoi( S.w );
		}
		if( T.w < -40.0f || T.w > 40.0f )
		{
			T.w -= idMath::Ftoi( T.w );
		}
	}
	else
	{
		S.Set( 1.0f, 0.0f, 0.0f, 0.0f );
		T.Set( 0.0f, 1.0f, 0.0f, 0.0f );
	}
}

static void RtEvalStageColor( const shaderStage_t* stage, const float* regs, idVec4& color )
{
	for( int i = 0; i < 4; i++ )
	{
		color[i] = idMath::ClampFloat( 0.0f, 1.0f, regs[stage->color.registers[i]] );
	}
}

static nvrhi::BufferHandle RtCreateStructBuffer( nvrhi::IDevice* device, const char* name, uint64 elementCount, uint32 stride )
{
	nvrhi::BufferDesc desc;
	desc.byteSize = Max( elementCount * ( uint64 )stride, ( uint64 )Max( stride, 64u ) );
	desc.structStride = stride;
	desc.debugName = name;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	return device->createBuffer( desc );
}

SsrRtPass::SsrRtPass( nvrhi::IDevice* device )
	: m_Device( device )
	, m_Valid( false )
	, m_DummyCubeInitialized( false )
	, m_MissListCapacity( 0 )
	, m_SceneAttribsDirty( false )
	, m_VertCap( 0 )
	, m_TriVertCap( 0 )
	, m_TriCap( 0 )
	, m_SurfaceCap( 0 )
	, m_InterCap( 0 )
	, m_AlphaCap( 0 )
	, m_StageCap( 0 )
	, m_CachedWorld( NULL )
	, m_CachedWorldSerial( -1 )
	, m_GatherStamp( 1 )
	, m_ImageGen( 1 )
{
	memset( m_ClassifyInputs, 0, sizeof( m_ClassifyInputs ) );
	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		m_TlasCapacity[i] = 0;
		m_InstanceCap[i] = 0;
		m_LightCap[i] = 0;
		m_GridAreaCap[i] = 0;
		m_TableGen[i] = 0;
		m_TableWrittenCount[i] = 0;
		m_TableMaxWritten[i] = 0;
		memset( m_MissSetKeys[i], 0, sizeof( m_MissSetKeys[i] ) );
	}

	if( m_Device == NULL || m_Device->getGraphicsAPI() != nvrhi::GraphicsAPI::VULKAN )
	{
		return;
	}
	if( !m_Device->queryFeatureSupport( nvrhi::Feature::RayQuery ) || !m_Device->queryFeatureSupport( nvrhi::Feature::RayTracingAccelStruct ) )
	{
		return;
	}

	const idList<shaderMacro_t> noMacros;
	m_ClassifyShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_classify", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_FinalizeShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_finalize", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_MissShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_miss", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( !m_ClassifyShader || !m_FinalizeShader || !m_MissShader )
	{
		common->Warning( "SsrRtPass: SPIR-V RT fallback shaders missing (renderprogs2/spirv*/builtin/rt/); RT fallback disabled" );
		return;
	}

	// Samplers matching raybake.inc.hlsl
	{
		nvrhi::SamplerDesc sd;
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::Repeat ).setMaxAnisotropy( 4.0f );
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
	}

	// Stand-in 1x1 cube texture for unused t_SkyCube0..3 slots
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
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 2 )
		};
		m_ClassifyLayout = m_Device->createBindingLayout( desc );

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_ClassifyLayout };
		pd.CS = m_ClassifyShader;
		m_ClassifyPipeline = m_Device->createComputePipeline( pd );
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

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_FinalizeLayout };
		pd.CS = m_FinalizeShader;
		m_FinalizePipeline = m_Device->createComputePipeline( pd );
	}
	{
		nvrhi::BindlessLayoutDesc tableDesc;
		tableDesc.visibility = nvrhi::ShaderType::Compute;
		tableDesc.firstSlot = 0;
		tableDesc.maxCapacity = SSR_RT_MAX_BINDLESS;
		tableDesc.registerSpaces = { nvrhi::BindingLayoutItem::Texture_SRV( 0 ) };
		m_TableLayout = m_Device->createBindlessLayout( tableDesc );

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
			nvrhi::BindingLayoutItem::Sampler( 0 ),
			nvrhi::BindingLayoutItem::Sampler( 1 ),
			nvrhi::BindingLayoutItem::Sampler( 2 ),
			nvrhi::BindingLayoutItem::Sampler( 3 ),
			nvrhi::BindingLayoutItem::Sampler( 5 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )
		};
		m_MissLayout = m_Device->createBindingLayout( desc );

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_MissLayout, m_TableLayout };
		pd.CS = m_MissShader;
		m_MissPipeline = m_Device->createComputePipeline( pd );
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
	}

	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		m_BindlessTable[i] = m_Device->createDescriptorTable( m_TableLayout );
		m_Device->resizeDescriptorTable( m_BindlessTable[i], SSR_RT_MAX_BINDLESS, false );
	}

	m_Valid = m_ClassifyLayout && m_FinalizeLayout && m_MissLayout && m_TableLayout &&
			  m_ClassifyPipeline && m_FinalizePipeline && m_MissPipeline &&
			  m_DummyCube && m_RtConstants && m_IndirectArgs && m_MissCounter && m_FinalizeSet &&
			  m_MaterialSampler && m_LightBorderSampler && m_LinearClampSampler && m_ZeroAlphaSampler;
}

SsrRtPass::~SsrRtPass()
{
	InvalidateWorld();
	ReleaseFrameResources();
}

void SsrRtPass::RetireBuffer( int slot, nvrhi::BufferHandle& buf )
{
	if( buf )
	{
		m_RetiredBuffers[slot].Append( buf );
		buf = nullptr;
	}
}

void SsrRtPass::RetireAccelStruct( int slot, nvrhi::rt::AccelStructHandle& as )
{
	if( as )
	{
		m_RetiredAccelStructs[slot].Append( as );
		as = nullptr;
	}
}

void SsrRtPass::RetireBindingSet( int slot, nvrhi::BindingSetHandle& bs )
{
	if( bs )
	{
		m_RetiredBindingSets[slot].Append( bs );
		bs = nullptr;
	}
}

void SsrRtPass::InvalidateWorld()
{
	bool anyLive = ( m_ModelCache.Num() > 0 || m_VertBuf || m_ClassifySet || m_MissList );
	for( int i = 0; i < NUM_FRAME_DATA && !anyLive; i++ )
	{
		anyLive = ( m_Tlas[i] || m_InstanceBuf[i] || m_LightBuf[i] || m_GridAreaBuf[i] || m_MissBindingSet[i] ||
					m_RetiredBuffers[i].Num() > 0 || m_RetiredAccelStructs[i].Num() > 0 || m_RetiredBindingSets[i].Num() > 0 );
	}
	if( m_Device && anyLive )
	{
		m_Device->waitForIdle();
	}
	for( int i = 0; i < m_ModelCache.Num(); i++ )
	{
		delete m_ModelCache[i];
	}
	m_ModelCache.Clear();

	m_Verts.Clear();
	m_TriVerts.Clear();
	m_Tris.Clear();
	m_Surfaces.Clear();
	m_Inters.Clear();
	m_Alphas.Clear();
	m_Stages.Clear();
	m_SceneAttribsDirty = false;

	m_VertBuf = nullptr;		m_VertCap = 0;
	m_TriVertBuf = nullptr;		m_TriVertCap = 0;
	m_TriBuf = nullptr;			m_TriCap = 0;
	m_SurfaceBuf = nullptr;		m_SurfaceCap = 0;
	m_InterBuf = nullptr;		m_InterCap = 0;
	m_AlphaBuf = nullptr;		m_AlphaCap = 0;
	m_StageBuf = nullptr;		m_StageCap = 0;

	m_Images.Clear();
	m_SkyCubes.Clear();
	m_ImageGen++;

	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		m_Tlas[i] = nullptr;
		m_TlasCapacity[i] = 0;
		m_MissBindingSet[i] = nullptr;
		memset( m_MissSetKeys[i], 0, sizeof( m_MissSetKeys[i] ) );
		m_TableWrittenCount[i] = 0;
		m_RetiredBuffers[i].Clear();
		m_RetiredAccelStructs[i].Clear();
		m_RetiredBindingSets[i].Clear();
	}
	m_CachedWorld = NULL;
	m_CachedWorldSerial = -1;
}

void SsrRtPass::InvalidateImages()
{
	if( m_Device && ( m_Images.Num() > 0 || m_SkyCubes.Num() > 0 || m_ModelCache.Num() > 0 ) )
	{
		InvalidateWorld();
	}
}

void SsrRtPass::InvalidateModel( const idRenderModel* model )
{
	if( model == NULL )
	{
		return;
	}
	bool found = false;
	for( int i = 0; i < m_ModelCache.Num(); i++ )
	{
		if( m_ModelCache[i]->model == model )
		{
			found = true;
			break;
		}
	}
	if( !found )
	{
		return;
	}
	if( m_Device )
	{
		m_Device->waitForIdle();
	}
	for( int i = m_ModelCache.Num() - 1; i >= 0; i-- )
	{
		if( m_ModelCache[i]->model == model )
		{
			delete m_ModelCache[i];
			m_ModelCache.RemoveIndex( i );
		}
	}
	if( m_ModelCache.Num() == 0 )
	{
		InvalidateWorld();
	}
}

void SsrRtPass::ClearSsrSetCache()
{
	bool hadSets = ( bool )m_ClassifySet;
	for( int i = 0; i < NUM_FRAME_DATA && !hadSets; i++ )
	{
		hadSets = ( m_MissBindingSet[i] || m_RetiredBindingSets[i].Num() > 0 );
	}
	if( m_Device && hadSets )
	{
		m_Device->waitForIdle();
	}
	m_ClassifySet = nullptr;
	memset( m_ClassifyInputs, 0, sizeof( m_ClassifyInputs ) );
	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		m_MissBindingSet[i] = nullptr;
		memset( m_MissSetKeys[i], 0, sizeof( m_MissSetKeys[i] ) );
		m_RetiredBindingSets[i].Clear();
	}
}

void SsrRtPass::ReleaseFrameResources()
{
	bool anyLive = ( m_ClassifySet || m_MissList );
	for( int i = 0; i < NUM_FRAME_DATA && !anyLive; i++ )
	{
		anyLive = ( m_Tlas[i] || m_InstanceBuf[i] || m_LightBuf[i] || m_GridAreaBuf[i] || m_MissBindingSet[i] ||
					m_RetiredBuffers[i].Num() > 0 || m_RetiredAccelStructs[i].Num() > 0 || m_RetiredBindingSets[i].Num() > 0 );
	}
	if( m_Device && anyLive )
	{
		m_Device->waitForIdle();
	}
	m_ClassifySet = nullptr;
	memset( m_ClassifyInputs, 0, sizeof( m_ClassifyInputs ) );
	m_MissList = nullptr;
	m_MissListCapacity = 0;
	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		m_Tlas[i] = nullptr;			m_TlasCapacity[i] = 0;
		m_InstanceBuf[i] = nullptr;		m_InstanceCap[i] = 0;
		m_LightBuf[i] = nullptr;		m_LightCap[i] = 0;
		m_GridAreaBuf[i] = nullptr;		m_GridAreaCap[i] = 0;
		m_MissBindingSet[i] = nullptr;
		memset( m_MissSetKeys[i], 0, sizeof( m_MissSetKeys[i] ) );
		m_RetiredBuffers[i].Clear();
		m_RetiredAccelStructs[i].Clear();
		m_RetiredBindingSets[i].Clear();
	}
}

uint32 SsrRtPass::RegisterImage( idImage* image, idImage* fallback, nvrhi::ICommandList* commandList )
{
	if( image == NULL )
	{
		image = fallback;
	}
	int idx = m_Images.FindIndex( image );
	if( idx >= 0 )
	{
		return ( uint32 )idx;
	}
	if( !image->IsLoaded() )
	{
		image->ActuallyLoadImage( false, commandList );
	}
	const idImageOpts& opts = image->GetOpts();
	if( !image->IsLoaded() || image->GetTextureHandle() == NULL || opts.textureType != DTT_2D || opts.isRenderTarget || opts.samples > 1 )
	{
		if( image == fallback )
		{
			fallback = globalImages->whiteImage;
		}
		image = fallback;
		if( !image->IsLoaded() )
		{
			image->ActuallyLoadImage( false, commandList );
		}
		idx = m_Images.FindIndex( image );
		if( idx >= 0 )
		{
			return ( uint32 )idx;
		}
	}
	if( ( uint32 )m_Images.Num() >= SSR_RT_MAX_BINDLESS )
	{
		return 0u;
	}
	return ( uint32 )m_Images.Append( image );
}

int SsrRtPass::RegisterCube( idImage* image, nvrhi::ICommandList* commandList )
{
	if( image == NULL )
	{
		return -1;
	}
	const int idx = m_SkyCubes.FindIndex( image );
	if( idx >= 0 )
	{
		return idx;
	}
	if( m_SkyCubes.Num() >= SSR_RT_CUBE_SLOTS )
	{
		return -1;
	}
	if( !image->IsLoaded() )
	{
		image->ActuallyLoadImage( false, commandList );
	}
	const idImageOpts& opts = image->GetOpts();
	if( !image->IsLoaded() || image->GetTextureHandle() == NULL || opts.textureType != DTT_CUBIC || opts.isRenderTarget || image->GetTextureHandle()->getDesc().dimension != nvrhi::TextureDimension::TextureCube )
	{
		return -1;
	}
	return m_SkyCubes.Append( image );
}

SsrRtPass::rtModelEntry_t* SsrRtPass::FindOrCreateModel( const idRenderModel* model, const idMaterial* customShader, const idDeclSkin* customSkin, int areaNum, idRenderWorldLocal* world, const renderView_t& view, const renderEntity_t& parms, nvrhi::ICommandList* commandList )
{
	const bool hasGui = ( parms.gui[0] != NULL || parms.gui[1] != NULL || parms.gui[2] != NULL );
	for( int i = 0; i < m_ModelCache.Num(); i++ )
	{
		rtModelEntry_t* e = m_ModelCache[i];
		if( e->model == model && e->customShader == customShader && e->customSkin == customSkin && e->hasGui == hasGui )
		{
			return e;
		}
	}

	rtModelEntry_t* entry = new rtModelEntry_t();
	entry->model = model;
	entry->customShader = customShader;
	entry->customSkin = customSkin;
	entry->hasGui = hasGui;
	entry->hasAnyGeometry = false;
	for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
	{
		memset( &entry->buckets[b], 0, sizeof( entry->buckets[b] ) );
		entry->buckets[b].twoSided = ( ( b & 1 ) != 0 );
		entry->buckets[b].isAlpha = ( ( b & 2 ) != 0 );
		entry->buckets[b].drawn = ( ( b & 4 ) != 0 );
		entry->buckets[b].caster = ( ( b & 8 ) != 0 );
	}

	int worldAreaNum = -1;
	if( idStr::Icmpn( model->Name(), "_area", 5 ) == 0 )
	{
		worldAreaNum = atoi( model->Name() + 5 );
		if( areaNum >= 0 && worldAreaNum != areaNum )
		{
			worldAreaNum = areaNum;
		}
	}

	struct bucketBuild_t
	{
		idList<idVec3, TAG_RENDER>		posVerts;
		idList<rtVertex_t, TAG_RENDER>	verts;
		idList<uint32, TAG_RENDER>		indexes;
		idList<uint32, TAG_RENDER>		triVerts;
		idList<idVec4, TAG_RENDER>		tris;
	};
	bucketBuild_t builds[SSR_RT_NUM_BUCKETS];

	for( int s = 0; s < model->NumSurfaces(); s++ )
	{
		const modelSurface_t* surf = model->Surface( s );
		const srfTriangles_t* tri = ( surf != NULL ) ? surf->geometry : NULL;
		const idMaterial* shader = ( surf != NULL ) ? surf->shader : NULL;
		if( tri == NULL || shader == NULL || tri->verts == NULL || tri->indexes == NULL || tri->numVerts == 0 || tri->numIndexes < 3 )
		{
			continue;
		}

		if( customShader != NULL )
		{
			if( shader->Deform() != DFRM_NONE )
			{
				continue;
			}
			shader = customShader;
		}
		else if( customSkin != NULL )
		{
			shader = customSkin->RemapShaderBySkin( shader );
			if( shader == NULL )
			{
				continue;
			}
		}

		if( shader->Deform() != DFRM_NONE || shader->GetSort() >= SS_POST_PROCESS || shader->IsPortalSky() || shader->IsLOD() )
		{
			continue;
		}

		const materialCoverage_t cov = shader->Coverage();
		const bool caster = ( cov != MC_TRANSLUCENT ) &&
							( shader->SurfaceCastsShadow() || ( r_forceShadowMapsOnAlphaTestedSurfaces.GetBool() && cov == MC_PERFORATED ) );
		const bool drawn = shader->IsDrawn() && ( cov == MC_OPAQUE || cov == MC_PERFORATED );
		if( !drawn && !caster )
		{
			continue;
		}

		// Evaluate registers using parms + emissive panels
		m_ScratchRegs.SetNum( Max( 1, shader->GetNumRegisters() ) );
		const float* surfaceParms = parms.shaderParms;
		float generatedParms[MAX_ENTITY_SHADER_PARMS];
		if( parms.referenceShader != NULL )
		{
			float refRegs[MAX_EXPRESSION_REGISTERS];
			parms.referenceShader->EvaluateRegisters( refRegs, parms.shaderParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );
			const shaderStage_t* refStage = parms.referenceShader->GetStage( 0 );
			memcpy( generatedParms, parms.shaderParms, sizeof( generatedParms ) );
			if( refStage != NULL )
			{
				generatedParms[0] = refRegs[refStage->color.registers[0]];
				generatedParms[1] = refRegs[refStage->color.registers[1]];
				generatedParms[2] = refRegs[refStage->color.registers[2]];
			}
			surfaceParms = generatedParms;
		}
		const emissivePanel_t* emissivePanel = ( worldAreaNum >= 0 && world != NULL ) ? world->FindEmissivePanelForAreaSurface( worldAreaNum, s ) : NULL;
		if( emissivePanel != NULL )
		{
			if( surfaceParms != generatedParms )
			{
				memcpy( generatedParms, parms.shaderParms, sizeof( generatedParms ) );
			}
			generatedParms[0] = emissivePanel->color.x;
			generatedParms[1] = emissivePanel->color.y;
			generatedParms[2] = emissivePanel->color.z;
			generatedParms[SHADERPARM_EMISSIVE_SCALE] = emissivePanel->scale - 1.0f;
			generatedParms[SHADERPARM_EMISSIVE_BAKE] = emissivePanel->bake - 1.0f;
			surfaceParms = generatedParms;
		}
		shader->EvaluateRegisters( m_ScratchRegs.Ptr(), surfaceParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );

		bool anyStageOn = false;
		for( int st = 0; st < shader->GetNumStages() && !anyStageOn; st++ )
		{
			anyStageOn = ( m_ScratchRegs[shader->GetStage( st )->conditionRegister] != 0.0f );
		}
		if( !anyStageOn && !caster )
		{
			continue;
		}

		// Alpha test
		uint32 alphaIdx = SSR_RT_NO_INDEX;
		if( cov == MC_PERFORATED )
		{
			bool tested = false;
			for( int st = 0; st < shader->GetNumStages(); st++ )
			{
				const shaderStage_t* stage = shader->GetStage( st );
				if( !stage->hasAlphaTest || m_ScratchRegs[stage->conditionRegister] == 0.0f )
				{
					continue;
				}
				tested = true;
				if( m_ScratchRegs[stage->color.registers[3]] <= 0.0f )
				{
					continue;
				}
				rtAlpha_t a;
				memset( &a, 0, sizeof( a ) );
				a.image[0] = RegisterImage( stage->texture.image, globalImages->whiteImage, commandList );
				a.image[1] = RtSamplerCode( stage->texture.image );
				float matrix[16];
				RB_GetShaderTextureMatrix( m_ScratchRegs.Ptr(), &stage->texture, matrix );
				if( stage->texture.hasMatrix )
				{
					a.s.Set( matrix[0], matrix[4], 0.0f, matrix[12] );
					a.t.Set( matrix[1], matrix[5], 0.0f, matrix[13] );
				}
				else
				{
					a.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
					a.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				}
				const idVec2i res = m_Images[a.image[0]]->GetUploadResolution();
				a.parms.Set( m_ScratchRegs[stage->alphaTestRegister], m_ScratchRegs[stage->color.registers[3]], ( float )Max( 1, Max( res.x, res.y ) ), 0.0f );
				alphaIdx = ( uint32 )m_Alphas.Append( a );
				break;
			}
			if( alphaIdx == SSR_RT_NO_INDEX && tested )
			{
				rtAlpha_t a;
				memset( &a, 0, sizeof( a ) );
				a.image[0] = RegisterImage( globalImages->whiteImage, globalImages->whiteImage, commandList );
				a.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
				a.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				a.parms.Set( 2.0f, 1.0f, 1.0f, 0.0f );
				alphaIdx = ( uint32 )m_Alphas.Append( a );
			}
		}

		// Build rtSurface_t + interactions + unlit stages
		const uint32 surfIndex = ( uint32 )m_Surfaces.Num();
		rtSurface_t rs;
		memset( &rs, 0, sizeof( rs ) );
		rs.info[0] = ( uint32 )m_Inters.Num();
		rs.info[2] = alphaIdx;
		uint32 surfFlags = 0u;
		if( drawn && anyStageOn )
		{
			rtInter_t cur;
			memset( &cur, 0, sizeof( cur ) );
			idImage* bump = NULL;
			idImage* diffuse = NULL;
			idImage* specular = NULL;
			stageVertexColor_t vcMode = SVC_IGNORE;

			auto emitInter = [&]()
			{
				if( bump == NULL )
				{
					return;
				}
				idImage* d = ( diffuse != NULL ) ? diffuse : globalImages->blackDiffuseImage;
				idImage* sp = ( specular != NULL ) ? specular : globalImages->blackImage;
				const bool diffuseBlack = ( d == globalImages->blackImage ) || ( cur.diffuseColor.x <= 0.0f && cur.diffuseColor.y <= 0.0f && cur.diffuseColor.z <= 0.0f );
				const bool specularBlack = ( sp == globalImages->blackImage ) || ( cur.specularColor.x <= 0.0f && cur.specularColor.y <= 0.0f && cur.specularColor.z <= 0.0f );
				if( diffuseBlack && specularBlack )
				{
					return;
				}
				rtInter_t out = cur;
				out.images[0] = RegisterImage( bump, globalImages->flatNormalMap, commandList );
				out.images[1] = RegisterImage( d, globalImages->blackDiffuseImage, commandList );
				out.images[2] = RegisterImage( sp, globalImages->blackImage, commandList );
				const textureUsage_t usage = sp->GetUsage();
				out.images[3] = ( usage == TD_SPECULAR_PBR_RMAO || usage == TD_SPECULAR_PBR_RMAOD ) ? SSR_RT_INTER_PBR : 0u;
				if( out.images[3] & SSR_RT_INTER_PBR )
				{
					surfFlags |= SSR_RT_SURF_PBR;
				}
				switch( vcMode )
				{
					case SVC_MODULATE:			out.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f ); break;
					case SVC_INVERSE_MODULATE:	out.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f ); break;
					default:					out.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f ); break;
				}
				m_Inters.Append( out );
			};

			for( int st = 0; st < shader->GetNumStages(); st++ )
			{
				const shaderStage_t* stage = shader->GetStage( st );
				if( stage->lighting != SL_BUMP && stage->lighting != SL_DIFFUSE && stage->lighting != SL_SPECULAR )
				{
					continue;
				}
				if( m_ScratchRegs[stage->conditionRegister] == 0.0f )
				{
					continue;
				}
				if( stage->lighting == SL_BUMP )
				{
					if( bump != NULL )
					{
						emitInter();
					}
					bump = stage->texture.image;
					diffuse = NULL;
					specular = NULL;
					RtEvalStageMatrix( stage, m_ScratchRegs.Ptr(), cur.bumpS, cur.bumpT );
				}
				else if( stage->lighting == SL_DIFFUSE )
				{
					if( diffuse != NULL )
					{
						emitInter();
					}
					diffuse = stage->texture.image;
					vcMode = stage->vertexColor;
					RtEvalStageMatrix( stage, m_ScratchRegs.Ptr(), cur.diffuseS, cur.diffuseT );
					RtEvalStageColor( stage, m_ScratchRegs.Ptr(), cur.diffuseColor );
				}
				else
				{
					if( specular != NULL )
					{
						emitInter();
					}
					specular = stage->texture.image;
					vcMode = stage->vertexColor;
					RtEvalStageMatrix( stage, m_ScratchRegs.Ptr(), cur.specularS, cur.specularT );
					RtEvalStageColor( stage, m_ScratchRegs.Ptr(), cur.specularColor );
				}
			}
			emitInter();
		}
		const uint32 numInter = ( uint32 )m_Inters.Num() - rs.info[0];

		rs.info[3] = ( uint32 )m_Stages.Num();
		if( drawn && anyStageOn )
		{
			for( int st = 0; st < shader->GetNumStages(); st++ )
			{
				const shaderStage_t* stage = shader->GetStage( st );
				if( stage->lighting != SL_AMBIENT || m_ScratchRegs[stage->conditionRegister] == 0.0f || stage->newStage != NULL || stage->texture.cinematic != NULL )
				{
					continue;
				}
				const uint64 bits = stage->drawStateBits;
				if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
				{
					continue;
				}
				const bool sky = ( stage->texture.texgen == TG_SKYBOX_CUBE || stage->texture.texgen == TG_WOBBLESKY_CUBE );
				if( stage->texture.texgen != TG_EXPLICIT && !sky )
				{
					continue;
				}
				const int blend = RtBlendWord( bits );
				if( blend < 0 )
				{
					continue;
				}
				idVec4 color( m_ScratchRegs[stage->color.registers[0]], m_ScratchRegs[stage->color.registers[1]], m_ScratchRegs[stage->color.registers[2]], m_ScratchRegs[stage->color.registers[3]] );
				if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE ) && color.x <= 0.0f && color.y <= 0.0f && color.z <= 0.0f )
				{
					continue;
				}
				if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) && color.w <= 0.0f )
				{
					continue;
				}
				for( int c = 0; c < 4; c++ )
				{
					color[c] = idMath::ClampFloat( 0.0f, 1.0f, color[c] );
				}

				rtStage_t rstage;
				memset( &rstage, 0, sizeof( rstage ) );
				if( sky )
				{
					const int slot = RegisterCube( stage->texture.image, commandList );
					if( slot < 0 )
					{
						continue;
					}
					surfFlags |= SSR_RT_SURF_SKY;
					const nvrhi::SamplerDesc* sd = stage->texture.image->GetSamplerDesc();
					rstage.image[0] = ( uint32 )slot;
					rstage.image[1] = ( uint32 )blend | SSR_RT_STAGE_CUBE;
					rstage.image[2] = ( sd != NULL && sd->maxAnisotropy > 1.0f ) ? 0u : 2u;
					rstage.image[3] = ( uint32 )Max( 1, stage->texture.image->GetUploadResolution().x );
					rstage.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
					rstage.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
					rstage.cube.Set( 0.0f, 0.0f, 1.0f, 0.0f );
					rstage.color = color;
					rstage.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				}
				else
				{
					const bool isEmissiveStage = ( stage->isEmissive != 0 && shader->IsEmissive() && !shader->HasGui() && parms.gui[0] == NULL && parms.gui[1] == NULL && parms.gui[2] == NULL );
					float totalScale = 1.0f;
					if( isEmissiveStage )
					{
						totalScale = Max( 0.0f, m_ScratchRegs[shader->GetEmissiveScaleReg()] );
						if( totalScale <= 0.0f )
						{
							continue;
						}
					}
					rstage.image[0] = RegisterImage( stage->texture.image, globalImages->whiteImage, commandList );
					rstage.image[2] = RtSamplerCode( stage->texture.image );
					const idVec2i res = m_Images[rstage.image[0]]->GetUploadResolution();
					rstage.image[3] = ( uint32 )Max( 1, Max( res.x, res.y ) );
					if( isEmissiveStage )
					{
						idImage* rawSpec = shader->GetEmissiveSpecImage();
						uint32 specIdx = 0;
						uint32 maskMode = EMISSIVE_MASK_NONE;
						float maskStrength = 0.0f;
						if( rawSpec != NULL && shader->GetEmissiveMaskMode() != EMISSIVE_MASK_NONE && shader->GetEmissiveMaskStrength() > 0.0f )
						{
							specIdx = RegisterImage( rawSpec, globalImages->whiteImage, commandList );
							if( m_Images[specIdx] == rawSpec && !rawSpec->IsDefaulted() )
							{
								idImage* resolvedSpec = NULL;
								maskMode = ( uint32 )shader->ResolveEmissiveMask( &resolvedSpec, maskStrength );
								if( maskMode == EMISSIVE_MASK_NONE || resolvedSpec == NULL )
								{
									maskMode = EMISSIVE_MASK_NONE;
									maskStrength = 0.0f;
								}
							}
						}
						if( maskMode == EMISSIVE_MASK_NONE )
						{
							specIdx = RegisterImage( globalImages->whiteImage, globalImages->whiteImage, commandList );
						}
						const uint32 specMeta = ( maskMode & 0xFu ) | ( rstage.image[2] << 4 );
						rstage.image[1] = ( uint32 )blend | SSR_RT_STAGE_EMISSIVE;
						rstage.cube.x = totalScale;
						rstage.cube.y = maskStrength;
						memcpy( &rstage.cube.z, &specIdx, sizeof( specIdx ) );
						memcpy( &rstage.cube.w, &specMeta, sizeof( specMeta ) );
					}
					else
					{
						rstage.image[1] = ( uint32 )blend;
					}
					RtEvalStageMatrix( stage, m_ScratchRegs.Ptr(), rstage.s, rstage.t );
					rstage.color = color;
					switch( stage->vertexColor )
					{
						case SVC_MODULATE:			rstage.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f ); break;
						case SVC_INVERSE_MODULATE:	rstage.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f ); break;
						default:					rstage.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f ); break;
					}
				}
				m_Stages.Append( rstage );
			}
		}

		const cullType_t cull = shader->GetCullType();
		const bool twoSided = ( cull == CT_TWO_SIDED );
		const bool flip = ( cull == CT_BACK_SIDED );
		if( twoSided )
		{
			surfFlags |= SSR_RT_SURF_TWO_SIDED;
		}
		if( shader->ReceivesLighting() )
		{
			surfFlags |= SSR_RT_SURF_RECEIVES_LIGHT;
		}
		rs.info[1] = ( numInter & 0xFFFFu ) | surfFlags;
		rs.extra[0] = ( uint32 )m_Stages.Num() - rs.info[3];
		rs.extra[1] = ( uint32 )shader->Spectrum();
		m_Surfaces.Append( rs );

		const bool isAlpha = ( alphaIdx != SSR_RT_NO_INDEX );
		const int bucketIdx = ( twoSided ? 1 : 0 ) | ( isAlpha ? 2 : 0 ) | ( drawn ? 4 : 0 ) | ( caster ? 8 : 0 );
		bucketBuild_t& bb = builds[bucketIdx];

		const int localBaseVert = bb.posVerts.Num();
		bb.posVerts.SetNum( localBaseVert + tri->numVerts );
		bb.verts.SetNum( localBaseVert + tri->numVerts );
		for( int v = 0; v < tri->numVerts; v++ )
		{
			const idDrawVert& dv = tri->verts[v];
			bb.posVerts[localBaseVert + v] = dv.xyz;

			const idVec3 n( VERTEX_BYTE_TO_FLOAT( dv.normal[0] ), VERTEX_BYTE_TO_FLOAT( dv.normal[1] ), VERTEX_BYTE_TO_FLOAT( dv.normal[2] ) );
			const idVec3 t( VERTEX_BYTE_TO_FLOAT( dv.tangent[0] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[1] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[2] ) );
			const idVec3 bt = n.Cross( t ) * VERTEX_BYTE_TO_FLOAT( dv.tangent[3] );
			const idVec2 st = dv.GetTexCoord();
			const uint32 color = ( uint32 )dv.color[0] | ( ( uint32 )dv.color[1] << 8 ) | ( ( uint32 )dv.color[2] << 16 ) | ( ( uint32 )dv.color[3] << 24 );

			rtVertex_t& rv = bb.verts[localBaseVert + v];
			rv.pos = dv.xyz;
			rv.color = color;
			rv.normalS.Set( n.x, n.y, n.z, st.x );
			rv.tangentT.Set( t.x, t.y, t.z, st.y );
			rv.bitangent.Set( bt.x, bt.y, bt.z, 0.0f );
		}

		const int numTris = tri->numIndexes / 3;
		const int baseIdx = bb.indexes.Num();
		const int baseTri = bb.tris.Num();
		bb.indexes.SetNum( baseIdx + numTris * 3 );
		bb.triVerts.SetNum( ( baseTri + numTris ) * 4 );
		bb.tris.SetNum( baseTri + numTris );
		for( int t = 0; t < numTris; t++ )
		{
			uint32 i0 = tri->indexes[t * 3 + 0];
			uint32 i1 = tri->indexes[t * 3 + 1];
			uint32 i2 = tri->indexes[t * 3 + 2];
			if( flip )
			{
				SwapValues( i1, i2 );
			}
			const uint32 li0 = ( uint32 )localBaseVert + i0;
			const uint32 li1 = ( uint32 )localBaseVert + i1;
			const uint32 li2 = ( uint32 )localBaseVert + i2;
			bb.indexes[baseIdx + t * 3 + 0] = li0;
			bb.indexes[baseIdx + t * 3 + 1] = li1;
			bb.indexes[baseIdx + t * 3 + 2] = li2;

			uint32* tv = &bb.triVerts[( baseTri + t ) * 4];
			tv[0] = li0;
			tv[1] = li1;
			tv[2] = li2;
			tv[3] = 0u;

			const idVec3& a = bb.posVerts[li0];
			const idVec3& bPos = bb.posVerts[li1];
			const idVec3& c = bb.posVerts[li2];
			idVec3 gn = ( c - a ).Cross( bPos - a );
			if( gn.LengthSqr() > 1e-20f )
			{
				gn.Normalize();
			}
			else
			{
				gn.Set( 0.0f, 0.0f, 1.0f );
			}
			idVec4 rec( gn.x, gn.y, gn.z, 0.0f );
			memcpy( &rec.w, &surfIndex, sizeof( surfIndex ) );
			bb.tris[baseTri + t] = rec;
		}
	}

	for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
	{
		const bucketBuild_t& bb = builds[b];
		if( bb.tris.Num() == 0 )
		{
			continue;
		}
		rtModelBucket_t& dst = entry->buckets[b];
		dst.firstVertex = ( uint32 )m_Verts.Num();
		dst.firstTriangle = ( uint32 )m_Tris.Num();

		const int oldV = m_Verts.Num();
		m_Verts.SetNum( oldV + bb.verts.Num() );
		memcpy( m_Verts.Ptr() + oldV, bb.verts.Ptr(), bb.verts.Num() * sizeof( rtVertex_t ) );

		const int oldTV = m_TriVerts.Num();
		m_TriVerts.SetNum( oldTV + bb.triVerts.Num() );
		memcpy( m_TriVerts.Ptr() + oldTV, bb.triVerts.Ptr(), bb.triVerts.Num() * sizeof( uint32 ) );

		const int oldT = m_Tris.Num();
		m_Tris.SetNum( oldT + bb.tris.Num() );
		memcpy( m_Tris.Ptr() + oldT, bb.tris.Ptr(), bb.tris.Num() * sizeof( idVec4 ) );

		// Build dedicated BLAS buffers with AccelStructBuildInput (never aliasing vertexCache)
		nvrhi::BufferDesc vbd;
		vbd.byteSize = Max( ( uint64 )bb.posVerts.Num() * sizeof( idVec3 ), ( uint64 )64 );
		vbd.debugName = "SsrRt/BlasVerts";
		vbd.isAccelStructBuildInput = true;
		vbd.initialState = nvrhi::ResourceStates::AccelStructBuildInput;
		vbd.keepInitialState = true;
		dst.blasVertBuf = m_Device->createBuffer( vbd );

		nvrhi::BufferDesc ibd;
		ibd.byteSize = Max( ( uint64 )bb.indexes.Num() * sizeof( uint32 ), ( uint64 )64 );
		ibd.debugName = "SsrRt/BlasIndexes";
		ibd.isAccelStructBuildInput = true;
		ibd.initialState = nvrhi::ResourceStates::AccelStructBuildInput;
		ibd.keepInitialState = true;
		dst.blasIndexBuf = m_Device->createBuffer( ibd );

		if( !dst.blasVertBuf || !dst.blasIndexBuf )
		{
			continue;
		}

		commandList->writeBuffer( dst.blasVertBuf, bb.posVerts.Ptr(), bb.posVerts.Num() * sizeof( idVec3 ) );
		commandList->writeBuffer( dst.blasIndexBuf, bb.indexes.Ptr(), bb.indexes.Num() * sizeof( uint32 ) );

		nvrhi::rt::GeometryTriangles triangles;
		triangles.setVertexBuffer( dst.blasVertBuf ).setVertexOffset( 0 ).setVertexFormat( nvrhi::Format::RGB32_FLOAT )
		.setVertexStride( sizeof( idVec3 ) ).setVertexCount( bb.posVerts.Num() )
		.setIndexBuffer( dst.blasIndexBuf ).setIndexOffset( 0 ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( bb.indexes.Num() );

		nvrhi::rt::GeometryDesc geom;
		geom.setTriangles( triangles );
		geom.setFlags( dst.isAlpha ? nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation : nvrhi::rt::GeometryFlags::Opaque );

		nvrhi::rt::AccelStructDesc blasDesc;
		blasDesc.setDebugName( "SsrRt/BLAS" );
		blasDesc.addBottomLevelGeometry( geom );
		blasDesc.setBuildFlags( nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );
		dst.blas = m_Device->createAccelStruct( blasDesc );
		if( !dst.blas )
		{
			continue;
		}
		commandList->buildBottomLevelAccelStruct( dst.blas, &geom, 1, nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );

		dst.valid = true;
		entry->hasAnyGeometry = true;
		m_SceneAttribsDirty = true;
	}

	m_ModelCache.Append( entry );
	return entry;
}

bool SsrRtPass::UploadScenePools( nvrhi::ICommandList* commandList, int slot )
{
	if( !m_SceneAttribsDirty && m_VertBuf && m_TriVertBuf && m_TriBuf && m_SurfaceBuf && m_InterBuf && m_AlphaBuf && m_StageBuf )
	{
		return true;
	}

	auto syncPool = [&]( auto& list, nvrhi::BufferHandle& buf, uint32& cap, uint32 stride, const char* name ) -> bool
	{
		const uint32 count = Max( 1u, ( uint32 )list.Num() );
		if( !buf || count > cap )
		{
			RetireBuffer( slot, buf );
			cap = Max( count, Max( cap * 2u, 64u ) );
			buf = RtCreateStructBuffer( m_Device, name, cap, stride );
			if( !buf )
			{
				return false;
			}
		}
		if( list.Num() > 0 )
		{
			commandList->writeBuffer( buf, list.Ptr(), ( size_t )list.Num() * stride );
		}
		return true;
	};

	if( !syncPool( m_Verts, m_VertBuf, m_VertCap, sizeof( rtVertex_t ), "SsrRt/Verts" ) ) return false;
	if( !syncPool( m_TriVerts, m_TriVertBuf, m_TriVertCap, sizeof( uint32 ), "SsrRt/TriVerts" ) ) return false;
	if( !syncPool( m_Tris, m_TriBuf, m_TriCap, sizeof( idVec4 ), "SsrRt/Tris" ) ) return false;
	if( !syncPool( m_Surfaces, m_SurfaceBuf, m_SurfaceCap, sizeof( rtSurface_t ), "SsrRt/Surfaces" ) ) return false;
	if( !syncPool( m_Inters, m_InterBuf, m_InterCap, sizeof( rtInter_t ), "SsrRt/Inters" ) ) return false;
	if( !syncPool( m_Alphas, m_AlphaBuf, m_AlphaCap, sizeof( rtAlpha_t ), "SsrRt/Alphas" ) ) return false;
	if( !syncPool( m_Stages, m_StageBuf, m_StageCap, sizeof( rtStage_t ), "SsrRt/Stages" ) ) return false;

	m_SceneAttribsDirty = false;
	return true;
}

bool SsrRtPass::EnsurePerFrameBuffers( uint32 maxMissPixels, uint32 instCount, uint32 lightCount, uint32 gridAreaCount, int slot )
{
	if( !m_MissList || maxMissPixels > m_MissListCapacity )
	{
		RetireBuffer( slot, m_MissList );
		m_MissListCapacity = Max( maxMissPixels, Max( m_MissListCapacity * 2u, 4096u ) );
		nvrhi::BufferDesc md;
		md.byteSize = ( uint64 )m_MissListCapacity * sizeof( uint32 );
		md.structStride = sizeof( uint32 );
		md.debugName = "SsrRt/MissList";
		md.canHaveUAVs = true;
		md.initialState = nvrhi::ResourceStates::UnorderedAccess;
		md.keepInitialState = true;
		m_MissList = m_Device->createBuffer( md );
		if( !m_MissList ) return false;
	}

	if( !m_Tlas[slot] || instCount > m_TlasCapacity[slot] )
	{
		RetireAccelStruct( slot, m_Tlas[slot] );
		m_TlasCapacity[slot] = Max( instCount, Max( m_TlasCapacity[slot] * 2u, 64u ) );
		nvrhi::rt::AccelStructDesc tlasDesc;
		tlasDesc.setDebugName( va( "SsrRt/TLAS_%i", slot ) );
		tlasDesc.setIsTopLevel( true );
		tlasDesc.setTopLevelMaxInstances( m_TlasCapacity[slot] );
		tlasDesc.setBuildFlags( nvrhi::rt::AccelStructBuildFlags::PreferFastBuild );
		m_Tlas[slot] = m_Device->createAccelStruct( tlasDesc );
		if( !m_Tlas[slot] ) return false;
	}

	auto ensureFrameStruct = [&]( nvrhi::BufferHandle& buf, uint32& cap, uint32 needed, uint32 stride, const char* name ) -> bool
	{
		const uint32 req = Max( 1u, needed );
		if( !buf || req > cap )
		{
			RetireBuffer( slot, buf );
			cap = Max( req, Max( cap * 2u, 32u ) );
			buf = RtCreateStructBuffer( m_Device, name, cap, stride );
			if( !buf ) return false;
		}
		return true;
	};

	if( !ensureFrameStruct( m_InstanceBuf[slot], m_InstanceCap[slot], instCount, sizeof( rtInstanceData_t ), va( "SsrRt/Instances_%i", slot ) ) ) return false;
	if( !ensureFrameStruct( m_LightBuf[slot], m_LightCap[slot], lightCount, sizeof( rtLight_t ), va( "SsrRt/Lights_%i", slot ) ) ) return false;
	if( !ensureFrameStruct( m_GridAreaBuf[slot], m_GridAreaCap[slot], gridAreaCount, sizeof( rtGridArea_t ), va( "SsrRt/GridAreas_%i", slot ) ) ) return false;

	return true;
}

void SsrRtPass::UpdateBindlessSlot( int slot )
{
	int startIdx = 0;
	const bool reset = ( m_TableGen[slot] != m_ImageGen );
	if( reset )
	{
		m_TableGen[slot] = m_ImageGen;
		m_TableWrittenCount[slot] = 0;
		startIdx = 0;
	}
	else
	{
		startIdx = m_TableWrittenCount[slot];
	}
	nvrhi::ITexture* fallbackTex = globalImages->whiteImage->GetTextureHandle().Get();
	for( int i = startIdx; i < m_Images.Num(); i++ )
	{
		nvrhi::ITexture* tex = ( m_Images[i] != NULL && m_Images[i]->GetTextureHandle() != NULL ) ? m_Images[i]->GetTextureHandle().Get() : fallbackTex;
		m_Device->writeDescriptorTable( m_BindlessTable[slot], nvrhi::BindingSetItem::Texture_SRV( i, tex ) );
	}
	if( reset && fallbackTex != NULL )
	{
		for( int i = m_Images.Num(); i < m_TableMaxWritten[slot]; i++ )
		{
			m_Device->writeDescriptorTable( m_BindlessTable[slot], nvrhi::BindingSetItem::Texture_SRV( i, fallbackTex ) );
		}
		m_TableMaxWritten[slot] = m_Images.Num();
	}
	else if( m_Images.Num() > m_TableMaxWritten[slot] )
	{
		m_TableMaxWritten[slot] = m_Images.Num();
	}
	m_TableWrittenCount[slot] = m_Images.Num();
}

bool SsrRtPass::Execute( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, SsrPass* ssrPass, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, int frameIndex )
{
	if( !m_Valid || commandList == NULL || viewDef == NULL || viewDef->renderWorld == NULL || ssrPass == NULL )
	{
		return false;
	}
	nvrhi::ITexture* traceTex = ssrPass->TraceTexture();
	nvrhi::IBuffer* ssrConstBuf = ssrPass->TraceConstantsBuffer();
	nvrhi::IBuffer* fogParmsBuf = ssrPass->FogParmsBuffer();
	if( traceTex == NULL || ssrConstBuf == NULL || fogParmsBuf == NULL || hiZ == NULL || normals == NULL || fogVolume == NULL || fogResolved == NULL )
	{
		return false;
	}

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

	const int traceW = ssrConst.viewOrigin[2];
	const int traceH = ssrConst.viewOrigin[3];
	if( traceW <= 0 || traceH <= 0 )
	{
		return false;
	}

	idRenderWorldLocal* world = viewDef->renderWorld;
	if( world != m_CachedWorld || world->shadowCacheWorldSerial != m_CachedWorldSerial )
	{
		InvalidateWorld();
		m_CachedWorld = world;
		m_CachedWorldSerial = world->shadowCacheWorldSerial;
	}

	const int slot = ( ( frameIndex >= 0 ) ? frameIndex : 0 ) % NUM_FRAME_DATA;
	// Safe to drop previous resources retired NUM_FRAME_DATA frames ago
	m_RetiredBuffers[slot].Clear();
	m_RetiredAccelStructs[slot].Clear();
	m_RetiredBindingSets[slot].Clear();

	if( m_Images.Num() == 0 )
	{
		RegisterImage( globalImages->whiteImage, globalImages->whiteImage, commandList );
	}

	const int numAreas = world->NumAreas();
	if( numAreas <= 0 )
	{
		return false;
	}

	if( world->entityDefs.Num() > m_EntitySeenStamp.Num() )
	{
		const int old = m_EntitySeenStamp.Num();
		m_EntitySeenStamp.SetNum( world->entityDefs.Num() );
		memset( m_EntitySeenStamp.Ptr() + old, 0, ( m_EntitySeenStamp.Num() - old ) * sizeof( int ) );
	}
	if( world->lightDefs.Num() > m_LightSeenStamp.Num() )
	{
		const int old = m_LightSeenStamp.Num();
		m_LightSeenStamp.SetNum( world->lightDefs.Num() );
		memset( m_LightSeenStamp.Ptr() + old, 0, ( m_LightSeenStamp.Num() - old ) * sizeof( int ) );
	}
	m_GatherStamp++;
	if( m_GatherStamp >= INT_MAX - 1 )
	{
		memset( m_EntitySeenStamp.Ptr(), 0, m_EntitySeenStamp.Num() * sizeof( int ) );
		memset( m_LightSeenStamp.Ptr(), 0, m_LightSeenStamp.Num() * sizeof( int ) );
		m_GatherStamp = 1;
	}

	// Build per-area lightgrid table
	m_FrameGridAreas.SetNum( numAreas );
	memset( m_FrameGridAreas.Ptr(), 0, numAreas * sizeof( rtGridArea_t ) );
	for( int a = 0; a < numAreas; a++ )
	{
		const LightGrid& grid = world->portalAreas[a].lightGrid;
		idImage* lgImg = grid.GetIrradianceImage();
		if( lgImg == NULL )
		{
			continue;
		}
		if( !lgImg->IsLoaded() )
		{
			lgImg->ActuallyLoadImage( false, commandList );
		}
		if( !lgImg->IsLoaded() || lgImg->GetTextureHandle() == NULL || lgImg->GetOpts().textureType != DTT_2D )
		{
			continue;
		}
		const idVec3 gridOrigRel = ( idVec3d( grid.lightGridOrigin ) - viewDef->renderOrigin ).ToVec3();
		const idVec2i res = lgImg->GetUploadResolution();
		if( res.x <= 0 || res.y <= 0 )
		{
			continue;
		}
		rtGridArea_t& G = m_FrameGridAreas[a];
		G.origin.Set( gridOrigRel.x, gridOrigRel.y, gridOrigRel.z, 1.0f );
		G.size.Set( grid.lightGridSize.x, grid.lightGridSize.y, grid.lightGridSize.z, 1.0f );
		G.bounds.Set( ( float )grid.lightGridBounds[0], ( float )grid.lightGridBounds[1], ( float )grid.lightGridBounds[2], 1.0f );
		R_LightGridTileParms( grid, G.tile );
		G.texSize.Set( ( float )res.x, ( float )res.y, 1.0f / ( float )res.x, 1.0f / ( float )res.y );
		G.image[0] = RegisterImage( lgImg, globalImages->blackImage, commandList );
		G.image[1] = 1u;
	}

	// Gather 360-degree portal-connected entities (static world + rigid DM_STATIC movers) and lights
	m_FrameInstances.Clear();
	m_FrameInstanceData.Clear();
	m_FrameLights.Clear();

	const idVec3 eyeAbs = viewDef->renderView.vieworg;
	struct rtLightCand_t
	{
		rtLight_t	data;
		float		distSq;
	};
	idList<rtLightCand_t, TAG_RENDER> lightCands;

	for( int a = 0; a < numAreas; a++ )
	{
		if( viewDef->connectedAreas != NULL && !viewDef->connectedAreas[a] )
		{
			continue;
		}
		portalArea_t* area = &world->portalAreas[a];

		// Entities (static world + rigid movers/doors/props)
		for( areaReference_t* eref = area->entityRefs.areaNext; eref != &area->entityRefs; eref = eref->areaNext )
		{
			idRenderEntityLocal* edef = eref->entity;
			if( edef == NULL || edef->index < 0 || edef->index >= m_EntitySeenStamp.Num() )
			{
				continue;
			}
			if( m_EntitySeenStamp[edef->index] == m_GatherStamp )
			{
				continue;
			}
			m_EntitySeenStamp[edef->index] = m_GatherStamp;

			const renderEntity_t& parms = edef->parms;
			if( parms.hModel == NULL || parms.callback != NULL || parms.weaponDepthHack || parms.modelDepthHack )
			{
				continue;
			}
			if( parms.suppressSurfaceInViewID && parms.suppressSurfaceInViewID == viewDef->renderView.viewID )
			{
				continue;
			}
			if( parms.allowSurfaceInViewID && parms.allowSurfaceInViewID != viewDef->renderView.viewID )
			{
				continue;
			}
			// Phase 4 (H6): dynamic/skinned models (!= DM_STATIC) will dock pre-skinned gxBufferHandle BLASes onto this same rtInstanceData_t seam.
			if( parms.hModel->IsDynamicModel() != DM_STATIC )
			{
				continue;
			}

			rtModelEntry_t* entry = FindOrCreateModel( parms.hModel, parms.customShader, parms.customSkin, a, world, viewDef->renderView, parms, commandList );
			if( entry == NULL || !entry->hasAnyGeometry )
			{
				continue;
			}

			uint32 gridAreaIdx = ( m_FrameGridAreas[a].image[1] != 0u ) ? ( uint32 )a : SSR_RT_AREA_NONE;
			if( gridAreaIdx == SSR_RT_AREA_NONE )
			{
				for( areaReference_t* r = edef->entityRefs; r != NULL; r = r->ownerNext )
				{
					if( r->area != NULL && r->area->areaNum >= 0 && r->area->areaNum < numAreas && m_FrameGridAreas[r->area->areaNum].image[1] != 0u )
					{
						gridAreaIdx = ( uint32 )r->area->areaNum;
						break;
					}
				}
			}

			const idVec3 relOrigin = ( idVec3d( parms.origin ) - viewDef->renderOrigin ).ToVec3();
			const bool mirrored = ( parms.axis.Determinant() < 0.0f );
			nvrhi::rt::AffineTransform xf =
			{
				parms.axis[0][0], parms.axis[1][0], parms.axis[2][0], relOrigin.x,
				parms.axis[0][1], parms.axis[1][1], parms.axis[2][1], relOrigin.y,
				parms.axis[0][2], parms.axis[1][2], parms.axis[2][2], relOrigin.z
			};

			const uint32 suppressId = ( uint32 )( parms.suppressShadowInLightID & 0xFFFF );
			for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
			{
				const rtModelBucket_t& bucket = entry->buckets[b];
				if( !bucket.valid )
				{
					continue;
				}
				const uint32 visMask = bucket.drawn ? ( bucket.isAlpha ? SSR_RT_MASK_ALPHA : SSR_RT_MASK_OPAQUE ) : 0u;
				const uint32 castMask = ( bucket.caster && !parms.noShadow ) ? SSR_RT_MASK_CASTER : 0u;
				if( ( visMask | castMask ) == 0u )
				{
					continue;
				}
				const uint32 instIdx = ( uint32 )m_FrameInstances.Num();
				nvrhi::rt::InstanceFlags flags = ( bucket.isAlpha || suppressId != 0u ) ? nvrhi::rt::InstanceFlags::ForceNonOpaque : nvrhi::rt::InstanceFlags::ForceOpaque;
				if( bucket.twoSided )
				{
					flags = flags | nvrhi::rt::InstanceFlags::TriangleCullDisable;
				}
				if( mirrored != SSR_RT_FRONT_COUNTERCLOCKWISE )
				{
					flags = flags | nvrhi::rt::InstanceFlags::TriangleFrontCounterclockwise;
				}

				nvrhi::rt::InstanceDesc instDesc;
				instDesc.setBLAS( bucket.blas );
				instDesc.setInstanceID( instIdx );
				instDesc.setInstanceMask( visMask | castMask );
				instDesc.setFlags( flags );
				instDesc.setTransform( xf );
				m_FrameInstances.Append( instDesc );

				rtInstanceData_t instData;
				instData.meta[0] = bucket.firstTriangle;
				instData.meta[1] = bucket.firstVertex;
				instData.meta[2] = gridAreaIdx;
				instData.meta[3] = ( mirrored ? SSR_RT_INST_NEGATIVE_DET : 0u ) | ( suppressId << 16u );
				instData.modelToWorld[0].Set( xf[0], xf[1], xf[2], xf[3] );
				instData.modelToWorld[1].Set( xf[4], xf[5], xf[6], xf[7] );
				instData.modelToWorld[2].Set( xf[8], xf[9], xf[10], xf[11] );
				m_FrameInstanceData.Append( instData );
			}
		}

		// Lights reachable in connected areas
		for( areaReference_t* lref = area->lightRefs.areaNext; lref != &area->lightRefs; lref = lref->areaNext )
		{
			idRenderLightLocal* ldef = lref->light;
			if( ldef == NULL || ldef->index < 0 || ldef->index >= m_LightSeenStamp.Num() )
			{
				continue;
			}
			if( m_LightSeenStamp[ldef->index] == m_GatherStamp )
			{
				continue;
			}
			m_LightSeenStamp[ldef->index] = m_GatherStamp;

			if( ldef->parms.allowLightInViewID && ldef->parms.allowLightInViewID != viewDef->renderView.viewID )
			{
				continue;
			}
			if( ldef->parms.suppressLightInViewID && ldef->parms.suppressLightInViewID == viewDef->renderView.viewID )
			{
				continue;
			}
			const idMaterial* lightShader = ldef->lightShader;
			if( lightShader == NULL || lightShader->IsFogLight() || lightShader->IsBlendLight() )
			{
				continue;
			}

			m_ScratchRegs.SetNum( Max( 1, lightShader->GetNumRegisters() ) );
			viewLight_t vLight;
			viewEmitter_t vEmitter;
			if( !R_BakeViewLight( ldef, viewDef->renderView, m_ScratchRegs.Ptr(), &vEmitter, &vLight, false ) )
			{
				continue;
			}
			recordLight_t base;
			R_LightListBakeRecord( &vLight, r_lightScale.GetFloat(), base );

			const bool emitter = R_LightUsesEmitterPath( &vLight );
			const bool shadows = ldef->LightCastsShadows();
			const bool ambient = lightShader->IsAmbientLight();
			uint32 baseFlags = 0u;
			if( shadows )				baseFlags |= SSR_RT_LIGHT_SHADOWS;
			if( ldef->parms.parallel )	baseFlags |= SSR_RT_LIGHT_PARALLEL;
			if( ambient )				baseFlags |= SSR_RT_LIGHT_AMBIENT;
			if( ldef->parms.pointLight )baseFlags |= SSR_RT_LIGHT_POINT;
			if( ldef->parms.noSpecular )baseFlags |= SSR_RT_LIGHT_NOSPECULAR;
			if( emitter )				baseFlags |= SSR_RT_LIGHT_EMITTER;
			const uint32 spectrumBits = ( ( uint32 )lightShader->Spectrum() & 0xFFFFu ) << 16u;

			const double ox = viewDef->renderOrigin.x;
			const double oy = viewDef->renderOrigin.y;
			const double oz = viewDef->renderOrigin.z;
			const idVec3 origRel( ( float )( ( double )base.originInvRadiusSq.x - ox ),
								  ( float )( ( double )base.originInvRadiusSq.y - oy ),
								  ( float )( ( double )base.originInvRadiusSq.z - oz ) );
			const idBounds& gb = ldef->globalLightBounds;
			const idVec4 boundsMinRel( ( float )( ( double )gb[0].x - ox ), ( float )( ( double )gb[0].y - oy ), ( float )( ( double )gb[0].z - oz ), 0.0f );
			const idVec4 boundsMaxRel( ( float )( ( double )gb[1].x - ox ), ( float )( ( double )gb[1].y - oy ), ( float )( ( double )gb[1].z - oz ), 0.0f );

			auto shiftPlane = [&]( const idVec4& p ) -> idVec4
			{
				const double nw = ( double )p.w + ( double )p.x * ox + ( double )p.y * oy + ( double )p.z * oz;
				return idVec4( p.x, p.y, p.z, ( float )nw );
			};

			const float distSq = ldef->parms.parallel ? 0.0f : ( ldef->globalLightOrigin - eyeAbs ).LengthSqr();
			for( int st = 0; st < lightShader->GetNumStages(); st++ )
			{
				const shaderStage_t* stage = lightShader->GetStage( st );
				if( !m_ScratchRegs[stage->conditionRegister] )
				{
					continue;
				}
				const int* reg = stage->color.registers;
				if( emitter && ldef->parms.emitter.textureMode == EMT_COLOR &&
						m_ScratchRegs[reg[0]] <= 0.0f && m_ScratchRegs[reg[1]] <= 0.0f && m_ScratchRegs[reg[2]] <= 0.0f )
				{
					continue;
				}
				rtLightCand_t cand;
				cand.distSq = distSq;
				rtLight_t& L = cand.data;
				memset( &L, 0, sizeof( L ) );
				L.originInvRadiusSq.Set( origRel.x, origRel.y, origRel.z, base.originInvRadiusSq.w );
				L.color.Set( r_lightScale.GetFloat() * m_ScratchRegs[reg[0]],
							 r_lightScale.GetFloat() * m_ScratchRegs[reg[1]],
							 r_lightScale.GetFloat() * m_ScratchRegs[reg[2]],
							 base.color.w );
				if( L.color.x <= 0.0f && L.color.y <= 0.0f && L.color.z <= 0.0f )
				{
					continue;
				}
				L.spotDir = base.spotDir;
				L.boundsMin = boundsMinRel;
				L.boundsMax = boundsMaxRel;

				idPlane projPlanes[4];
				for( int p = 0; p < 4; p++ )
				{
					projPlanes[p] = vLight.lightProject[p];
				}
				L.volumeS = shiftPlane( projPlanes[0].ToVec4() );
				L.volumeT = shiftPlane( projPlanes[1].ToVec4() );

				uint32 stFlags = baseFlags;
				if( stage->texture.hasMatrix && !emitter )
				{
					float matrix[16];
					RB_GetShaderTextureMatrix( m_ScratchRegs.Ptr(), &stage->texture, matrix );
					idPlane matPlanes[3] = { projPlanes[0], projPlanes[1], projPlanes[2] };
					RB_BakeTextureMatrixIntoTexgen( matPlanes, matrix );
					projPlanes[0] = matPlanes[0];
					projPlanes[1] = matPlanes[1];
					stFlags |= SSR_RT_LIGHT_MATRIX;
				}
				for( int p = 0; p < 4; p++ )
				{
					L.lightProject[p] = shiftPlane( projPlanes[p].ToVec4() );
				}

				L.meta[0] = ( stFlags & 0xFFFFu ) | spectrumBits;
				L.meta[1] = ( uint32 )ldef->parms.lightId;
				if( emitter )
				{
					L.meta[2] = 0u;
					L.meta[3] = 0u;
					L.emitter[0] = vEmitter.parms[0];
					L.emitter[1] = vEmitter.parms[1];
					L.emitter[2] = vEmitter.parms[2];
					lightCands.Append( cand );
					break;
				}
				L.meta[2] = RegisterImage( stage->texture.image, globalImages->whiteImage, commandList );
				L.meta[3] = RegisterImage( vLight.falloffImage, globalImages->whiteImage, commandList );
				lightCands.Append( cand );
			}
		}
	}

	if( m_FrameInstances.Num() == 0 )
	{
		return false;
	}

	if( lightCands.Num() > SSR_RT_MAX_LIGHTS )
	{
		for( int i = 0; i < SSR_RT_MAX_LIGHTS; i++ )
		{
			int best = i;
			for( int j = i + 1; j < lightCands.Num(); j++ )
			{
				if( lightCands[j].distSq < lightCands[best].distSq )
				{
					best = j;
				}
			}
			if( best != i )
			{
				SwapValues( lightCands[i], lightCands[best] );
			}
		}
		lightCands.SetNum( SSR_RT_MAX_LIGHTS );
	}
	m_FrameLights.SetNum( lightCands.Num() );
	for( int i = 0; i < lightCands.Num(); i++ )
	{
		m_FrameLights[i] = lightCands[i].data;
	}

	if( !UploadScenePools( commandList, slot ) )
	{
		return false;
	}
	const uint32 maxMissPixels = ( uint32 )traceW * ( uint32 )traceH;
	if( !EnsurePerFrameBuffers( maxMissPixels, ( uint32 )m_FrameInstances.Num(), ( uint32 )m_FrameLights.Num(), ( uint32 )m_FrameGridAreas.Num(), slot ) )
	{
		return false;
	}

	// Update per-frame TLAS, SSBOs, constants & descriptors
	commandList->buildTopLevelAccelStruct( m_Tlas[slot], m_FrameInstances.Ptr(), m_FrameInstances.Num(), nvrhi::rt::AccelStructBuildFlags::PreferFastBuild );
	commandList->writeBuffer( m_InstanceBuf[slot], m_FrameInstanceData.Ptr(), m_FrameInstanceData.Num() * sizeof( rtInstanceData_t ) );
	if( m_FrameLights.Num() > 0 )
	{
		commandList->writeBuffer( m_LightBuf[slot], m_FrameLights.Ptr(), m_FrameLights.Num() * sizeof( rtLight_t ) );
	}
	commandList->writeBuffer( m_GridAreaBuf[slot], m_FrameGridAreas.Ptr(), m_FrameGridAreas.Num() * sizeof( rtGridArea_t ) );

	UpdateBindlessSlot( slot );

	ssrRtConstants_t rtConst;
	rtConst.rtParms0.Set( r_ssrRtMaxRoughness.GetFloat(), r_ssrRtConfThreshold.GetFloat(), Max( ssrConst.parms0[0], 100.0f ), ( float )r_ssrRtDebug.GetInteger() );
	rtConst.rtParms1.Set( 0.05f, 0.25f, 0.05f, r_lightScale.GetFloat() );
	rtConst.renderOrigin.Set( ( float )viewDef->renderOrigin.x, ( float )viewDef->renderOrigin.y, ( float )viewDef->renderOrigin.z, r_emissiveScale.GetFloat() );
	rtConst.counts[0] = ( uint32 )m_FrameLights.Num();
	rtConst.counts[1] = ( uint32 )m_FrameGridAreas.Num();
	rtConst.counts[2] = maxMissPixels;
	rtConst.counts[3] = ( uint32 )m_SkyCubes.Num();
	commandList->writeBuffer( m_RtConstants, &rtConst, sizeof( rtConst ) );

	void* classifyKeys[5] = { hiZ, normals, traceTex, ssrConstBuf, m_MissList.Get() };
	if( !m_ClassifySet || memcmp( m_ClassifyInputs, classifyKeys, sizeof( classifyKeys ) ) != 0 )
	{
		RetireBindingSet( slot, m_ClassifySet );
		nvrhi::BindingSetDesc csDesc;
		csDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, ssrConstBuf ),
			nvrhi::BindingSetItem::ConstantBuffer( 2, m_RtConstants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 2, normals ),
			nvrhi::BindingSetItem::Texture_UAV( 0, traceTex ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, m_MissList ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 2, m_MissCounter )
		};
		m_ClassifySet = m_Device->createBindingSet( csDesc, m_ClassifyLayout );
		memcpy( m_ClassifyInputs, classifyKeys, sizeof( classifyKeys ) );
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
	void* keys[24] =
	{
		m_Tlas[slot].Get(), ssrConstBuf, fogParmsBuf, hiZ, normals,
		fogVolume, fogResolved, traceTex,
		m_InstanceBuf[slot].Get(), m_LightBuf[slot].Get(), m_GridAreaBuf[slot].Get(),
		m_VertBuf.Get(), m_TriVertBuf.Get(), m_TriBuf.Get(), m_SurfaceBuf.Get(), m_InterBuf.Get(),
		m_AlphaBuf.Get(), m_StageBuf.Get(), m_MissList.Get(), m_MissCounter.Get(),
		skyTex( 0 ), skyTex( 1 ), skyTex( 2 ), skyTex( 3 )
	};
	if( !m_MissBindingSet[slot] || memcmp( m_MissSetKeys[slot], keys, sizeof( keys ) ) != 0 )
	{
		RetireBindingSet( slot, m_MissBindingSet[slot] );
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
			nvrhi::BindingSetItem::Sampler( 0, m_MaterialSampler ),
			nvrhi::BindingSetItem::Sampler( 1, m_LightBorderSampler ),
			nvrhi::BindingSetItem::Sampler( 2, m_LinearClampSampler ),
			nvrhi::BindingSetItem::Sampler( 3, m_ZeroAlphaSampler ),
			nvrhi::BindingSetItem::Sampler( 5, m_LinearClampSampler ),
			nvrhi::BindingSetItem::Texture_UAV( 0, traceTex )
		};
		m_MissBindingSet[slot] = m_Device->createBindingSet( msDesc, m_MissLayout );
		memcpy( m_MissSetKeys[slot], keys, sizeof( keys ) );
	}
	if( !m_ClassifySet || !m_MissBindingSet[slot] )
	{
		return false;
	}

	nvrhi::utils::TextureUavBarrier( commandList, traceTex );
	commandList->clearBufferUInt( m_MissCounter, 0u );

	// 1. Classify SSR misses & low-confidence pixels
	{
		nvrhi::ComputeState state;
		state.pipeline = m_ClassifyPipeline;
		state.bindings = { m_ClassifySet };
		commandList->setComputeState( state );
		commandList->dispatch( ( uint32 )( traceW + 7 ) / 8u, ( uint32 )( traceH + 7 ) / 8u, 1u );
	}
	nvrhi::utils::BufferUavBarrier( commandList, m_MissCounter );
	nvrhi::utils::BufferUavBarrier( commandList, m_MissList );

	// 2. Finalize DispatchIndirect arguments
	{
		nvrhi::ComputeState state;
		state.pipeline = m_FinalizePipeline;
		state.bindings = { m_FinalizeSet };
		commandList->setComputeState( state );
		commandList->dispatch( 1u, 1u, 1u );
	}
	nvrhi::utils::BufferUavBarrier( commandList, m_IndirectArgs );

	// 3. Inline RayQuery trace + shading + froxel fog for classified pixels
	{
		nvrhi::ComputeState state;
		state.pipeline = m_MissPipeline;
		state.bindings = { m_MissBindingSet[slot], m_BindlessTable[slot] };
		state.indirectParams = m_IndirectArgs;
		commandList->setComputeState( state );
		commandList->dispatchIndirect( 0u );
	}
	nvrhi::utils::TextureUavBarrier( commandList, traceTex );

	return true;
}
