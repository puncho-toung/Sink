/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/
#include <precompiled.h>
#pragma hdrstop

#include "renderer/RenderCommon.h"
#include "renderer/RenderBackend.h"
#include "sys/DeviceManager.h"
#include "AvboitPass.h"

extern void RB_GetShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture, float matrix[16] );
extern DeviceManager* deviceManager;
extern idCVar r_skipShaderPasses;
extern idCVar stereoRender_swapEyes;

static const float AVBOIT_SLICE_BIAS = 16.0f;
static const float AVBOIT_FAR_RANGE  = 8192.0f;

static AvboitPass* s_AvboitInstance = NULL;

static int AvboitNextPow2( int v )
{
	int p = 1;
	while( p < v )
	{
		p <<= 1;
	}
	return p;
}

static int AvboitBlendKind( uint64 stateBits )
{
	const uint64 src = stateBits & GLS_SRCBLEND_BITS;
	const uint64 dst = stateBits & GLS_DSTBLEND_BITS;
	if( src == GLS_SRCBLEND_SRC_ALPHA && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA )
	{
		return 1;
	}
	if( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA )
	{
		return 2;
	}
	if( dst == GLS_DSTBLEND_ONE && ( src == GLS_SRCBLEND_ONE || src == GLS_SRCBLEND_SRC_ALPHA ) )
	{
		return 0;
	}
	return -1;
}

static uint8_t AvboitComputeCullIndex( const drawSurf_t* surf, const idMaterial* shader, bool isMirror )
{
	if( surf->space != NULL && surf->space->isGuiSurface )
	{
		return 0;
	}
	switch( shader->GetCullType() )
	{
		case CT_TWO_SIDED:
			return 0;
		case CT_BACK_SIDED:
			return isMirror ? 1 : 2;
		case CT_FRONT_SIDED:
		default:
			return isMirror ? 2 : 1;
	}
}

static void AvboitApplyCullMode( nvrhi::RasterState& rasterState, int cullIdx )
{
	rasterState.setFrontCounterClockwise( true );
	rasterState.enableScissor().enableDepthClip();
	switch( cullIdx )
	{
		case 1:
			rasterState.setCullFront();
			break;
		case 2:
			rasterState.setCullBack();
			break;
		case 0:
		default:
			rasterState.setCullNone();
			break;
	}
}

static idScreenRect AvboitStageGlowRect( const viewDef_t* viewDef, const drawSurf_t* surf )
{
	idScreenRect glowSurfRect;
	if( !r_useScissor.GetBool() || surf->scissorRect.IsEmpty() )
	{
		glowSurfRect.x1 = viewDef->viewport.x1;
		glowSurfRect.y1 = viewDef->viewport.y1;
		glowSurfRect.x2 = viewDef->viewport.x2;
		glowSurfRect.y2 = viewDef->viewport.y2;
	}
	else
	{
		glowSurfRect.x1 = Max( ( int )viewDef->viewport.x1, viewDef->viewport.x1 + surf->scissorRect.x1 );
		glowSurfRect.x2 = Min( ( int )viewDef->viewport.x2, viewDef->viewport.x1 + surf->scissorRect.x2 );
		glowSurfRect.y1 = Max( ( int )viewDef->viewport.y1, viewDef->viewport.y2 - surf->scissorRect.y2 );
		glowSurfRect.y2 = Min( ( int )viewDef->viewport.y2, viewDef->viewport.y2 - surf->scissorRect.y1 );
	}
	return glowSurfRect;
}

AvboitPass::AvboitPass( nvrhi::IDevice* device )
	: m_Device( device )
	, m_FragmentAtomicsSupported( false )
	, m_IndependentBlendSupported( false )
	, m_ShadersLoaded( false )
	, m_LayoutsCreated( false )
	, m_ActiveForView( false )
	, m_HasAlphaThisView( false )
	, m_SawAlphaThisFrame( false )
	, m_SawAnyDrawThisFrame( false )
	, m_AllocHalfRes( false )
	, m_IdleAlphaFrames( 0 )
	, m_IdleFrames( 0 )
	, m_AllocWidth( 0 )
	, m_AllocHeight( 0 )
	, m_AllocGridW( 0 )
	, m_AllocGridH( 0 )
	, m_DrawsCapacity( 0 )
	, m_AccumDepthFormat( nvrhi::Format::R16_FLOAT )
	, m_LastViewOriginX( 0 )
	, m_LastViewOriginY( 0 )
	, m_LastViewWidth( 0 )
	, m_LastViewHeight( 0 )
	, m_LastGridW( 0 )
	, m_LastGridH( 0 )
	, m_FgReady( false )
	, m_FgAnyGlow( false )
	, m_FgFroxelFogActive( false )
	, m_FgSoftDepthValid( false )
	, m_FgMsaaActive( false )
	, m_FgViewport( 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f )
	, m_FgViewScissor( 0, 0, 0, 0 )
{
	memset( m_AddPipeSampleCount, 0, sizeof( m_AddPipeSampleCount ) );
	memset( m_AddPipeReversed, 0, sizeof( m_AddPipeReversed ) );
	memset( m_AddPipeColorFmt, 0, sizeof( m_AddPipeColorFmt ) );
	memset( m_CompPipeSampleCount, 0, sizeof( m_CompPipeSampleCount ) );
	memset( m_CompPipeColorFmt, 0, sizeof( m_CompPipeColorFmt ) );

	s_AvboitInstance = this;

	if( !m_Device )
	{
		return;
	}

	m_FragmentAtomicsSupported = deviceManager ? deviceManager->GetFragmentStoresAndAtomicsSupported() : false;
	m_IndependentBlendSupported = deviceManager ? deviceManager->GetIndependentBlendSupported() : false;

	const nvrhi::FormatSupport reqDepthSupport = m_Device->queryFormatSupport( nvrhi::Format::R32_FLOAT );
	const nvrhi::FormatSupport needed = nvrhi::FormatSupport::Texture | nvrhi::FormatSupport::RenderTarget | nvrhi::FormatSupport::Blendable | nvrhi::FormatSupport::ShaderLoad;
	if( ( reqDepthSupport & needed ) == needed )
	{
		m_AccumDepthFormat = nvrhi::Format::R32_FLOAT;
	}
	else
	{
		m_AccumDepthFormat = nvrhi::Format::R16_FLOAT;
	}

	nvrhi::VertexAttributeDesc drawVertAttrs[] =
	{
		nvrhi::VertexAttributeDesc()
		.setName( "POSITION" )
		.setFormat( nvrhi::Format::RGB32_FLOAT )
		.setOffset( offsetof( idDrawVert, xyz ) )
		.setElementStride( sizeof( idDrawVert ) ),
		nvrhi::VertexAttributeDesc()
		.setName( "TEXCOORD" )
		.setFormat( nvrhi::Format::RG16_FLOAT )
		.setOffset( offsetof( idDrawVert, st ) )
		.setElementStride( sizeof( idDrawVert ) ),
		nvrhi::VertexAttributeDesc()
		.setName( "NORMAL" )
		.setFormat( nvrhi::Format::RGBA8_UNORM )
		.setOffset( offsetof( idDrawVert, normal ) )
		.setElementStride( sizeof( idDrawVert ) ),
		nvrhi::VertexAttributeDesc()
		.setName( "TANGENT" )
		.setFormat( nvrhi::Format::RGBA8_UNORM )
		.setOffset( offsetof( idDrawVert, tangent ) )
		.setElementStride( sizeof( idDrawVert ) ),
		nvrhi::VertexAttributeDesc()
		.setName( "COLOR" )
		.setArraySize( 2 )
		.setFormat( nvrhi::Format::RGBA8_UNORM )
		.setOffset( offsetof( idDrawVert, color ) )
		.setElementStride( sizeof( idDrawVert ) )
	};

	m_DrawInputLayout = m_Device->createInputLayout( drawVertAttrs, sizeof( drawVertAttrs ) / sizeof( drawVertAttrs[0] ), nullptr );

	nvrhi::SamplerDesc clampDesc;
	clampDesc.setAllFilters( true );
	clampDesc.setAllAddressModes( nvrhi::SamplerAddressMode::Clamp );
	m_LinearClamp = m_Device->createSampler( clampDesc );

	nvrhi::BufferDesc cbDesc;
	cbDesc.byteSize = sizeof( AvboitViewCB );
	cbDesc.debugName = "AvboitViewCB";
	cbDesc.isConstantBuffer = true;
	cbDesc.isVolatile = true;
	cbDesc.maxVersions = 16;
	m_ViewCB = m_Device->createBuffer( cbDesc );

	LoadShaders();
	CreateStaticLayouts();
}

AvboitPass::~AvboitPass()
{
	if( s_AvboitInstance == this )
	{
		s_AvboitInstance = NULL;
	}
	ReleaseImages();
	ClearPipelines();
}

bool AvboitPass::LoadShaders()
{
	m_ShadersLoaded = false;

	m_SplatVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/oit/avboit_splat", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
	m_SplatPS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/oit/avboit_splat", SHADER_STAGE_FRAGMENT, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
	m_IntegrateCS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/oit/avboit_integrate", SHADER_STAGE_COMPUTE, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
	m_CompVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/oit/avboit_composite", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
	static const char* msaaDepthZeroOne[2] = { "0", "1" };
	for( int m = 0; m < 2; m++ )
	{
		const idList<shaderMacro_t> depthMacros = { { "USE_MSAA_DEPTH", msaaDepthZeroOne[m] } };
		m_MsaaDepthPS[m] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/oit/avboit_msaa_depth", SHADER_STAGE_FRAGMENT, va( "_m%d", m ), depthMacros, true, LAYOUT_DRAW_VERT ) );
	}

	if( !m_SplatVS || !m_SplatPS || !m_IntegrateCS || !m_CompVS || !m_MsaaDepthPS[0] || !m_MsaaDepthPS[1] )
	{
		common->Warning( "AvboitPass: core shaders missing; AVBOIT disabled" );
		return false;
	}

	static const char* zeroOne[2] = { "0", "1" };
	for( int fog = 0; fog < 2; fog++ )
	{
		for( int glow = 0; glow < 2; glow++ )
		{
			for( int msaa = 0; msaa < 2; msaa++ )
			{
				const idList<shaderMacro_t> macros =
				{
					{ "AVBOIT_ADDITIVE", "0" },
					{ "USE_FROXEL_FOG", zeroOne[fog] },
					{ "USE_GLOW", zeroOne[glow] },
					{ "USE_MSAA_DEPTH", zeroOne[msaa] }
				};
				const idStr suffix = va( "_a_f%d_g%d_m%d", fog, glow, msaa );
				m_AccumPS[fog][glow][msaa] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/oit/avboit_accum", SHADER_STAGE_FRAGMENT, suffix, macros, true, LAYOUT_DRAW_VERT ) );
				if( !m_AccumPS[fog][glow][msaa] )
				{
					common->Warning( "AvboitPass: accum shader missing (%s); AVBOIT disabled", suffix.c_str() );
					return false;
				}
			}

			const idList<shaderMacro_t> addMacros =
			{
				{ "AVBOIT_ADDITIVE", "1" },
				{ "USE_FROXEL_FOG", zeroOne[fog] },
				{ "USE_GLOW", zeroOne[glow] },
				{ "USE_MSAA_DEPTH", "0" }
			};
			const idStr addSuffix = va( "_d_f%d_g%d", fog, glow );
			m_AddPS[fog][glow] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/oit/avboit_accum", SHADER_STAGE_FRAGMENT, addSuffix, addMacros, true, LAYOUT_DRAW_VERT ) );
			if( !m_AddPS[fog][glow] )
			{
				common->Warning( "AvboitPass: additive shader missing (%s); AVBOIT disabled", addSuffix.c_str() );
				return false;
			}
		}
	}

	for( int glow = 0; glow < 2; glow++ )
	{
		for( int msaa = 0; msaa < 2; msaa++ )
		{
			const idList<shaderMacro_t> compMacros =
			{
				{ "USE_GLOW", zeroOne[glow] },
				{ "USE_MSAA_DEPTH", zeroOne[msaa] }
			};
			const idStr suffix = va( "_g%d_m%d", glow, msaa );
			m_CompPS[glow][msaa] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/oit/avboit_composite", SHADER_STAGE_FRAGMENT, suffix, compMacros, true, LAYOUT_DRAW_VERT ) );
			if( !m_CompPS[glow][msaa] )
			{
				common->Warning( "AvboitPass: composite shader missing (%s); AVBOIT disabled", suffix.c_str() );
				return false;
			}
		}
	}

	m_ShadersLoaded = true;
	return true;
}

bool AvboitPass::CreateStaticLayouts()
{
	m_LayoutsCreated = false;
	if( !m_Device || !m_ShadersLoaded )
	{
		return false;
	}

	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::AllGraphics;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
			nvrhi::BindingLayoutItem::Sampler( 0 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
			nvrhi::BindingLayoutItem::PushConstants( 2, sizeof( AvboitPushCB ) )
		};
		m_SplatLayout = m_Device->createBindingLayout( desc );
		if( !m_SplatLayout )
		{
			return false;
		}
	}

	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::Compute;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )
		};
		m_IntegrateLayout = m_Device->createBindingLayout( desc );
		if( !m_IntegrateLayout )
		{
			return false;
		}
	}

	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::AllGraphics;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( AvboitMsaaDepthCB ) ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 )
		};
		m_MsaaDepthLayout = m_Device->createBindingLayout( desc );
		if( !m_MsaaDepthLayout )
		{
			return false;
		}
	}

	for( int fog = 0; fog < 2; fog++ )
	{
		{
			nvrhi::BindingLayoutDesc desc;
			desc.visibility = nvrhi::ShaderType::AllGraphics;
			desc.bindings.push_back( nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Sampler( 0 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Sampler( 1 ) );
			if( fog )
			{
				desc.bindings.push_back( nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ) );
				desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 15 ) );
				desc.bindings.push_back( nvrhi::BindingLayoutItem::Sampler( 5 ) );
			}
			desc.bindings.push_back( nvrhi::BindingLayoutItem::PushConstants( 2, sizeof( AvboitPushCB ) ) );
			m_AccumLayouts[fog] = m_Device->createBindingLayout( desc );
			if( !m_AccumLayouts[fog] )
			{
				return false;
			}
		}

		{
			nvrhi::BindingLayoutDesc desc;
			desc.visibility = nvrhi::ShaderType::AllGraphics;
			desc.bindings.push_back( nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Sampler( 0 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Sampler( 1 ) );
			if( fog )
			{
				desc.bindings.push_back( nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ) );
				desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 15 ) );
				desc.bindings.push_back( nvrhi::BindingLayoutItem::Sampler( 5 ) );
			}
			desc.bindings.push_back( nvrhi::BindingLayoutItem::PushConstants( 2, sizeof( AvboitPushCB ) ) );
			m_AddLayouts[fog] = m_Device->createBindingLayout( desc );
			if( !m_AddLayouts[fog] )
			{
				return false;
			}
		}
	}

	for( int glow = 0; glow < 2; glow++ )
	{
		for( int msaa = 0; msaa < 2; msaa++ )
		{
			nvrhi::BindingLayoutDesc desc;
			desc.visibility = nvrhi::ShaderType::AllGraphics;
			desc.bindings.push_back( nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( AvboitCompositeCB ) ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 1 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) );
			if( glow )
			{
				desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 4 ) );
			}
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 5 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 6 ) );
			desc.bindings.push_back( nvrhi::BindingLayoutItem::Sampler( 0 ) );
			m_CompLayouts[glow][msaa] = m_Device->createBindingLayout( desc );
			if( !m_CompLayouts[glow][msaa] )
			{
				return false;
			}
		}
	}

	m_LayoutsCreated = true;
	return true;
}

bool AvboitPass::EnsureIntegratePipeline()
{
	if( m_IntegratePipeline )
	{
		return true;
	}
	if( !m_Device || !m_IntegrateLayout || !m_IntegrateCS )
	{
		return false;
	}
	nvrhi::ComputePipelineDesc pso;
	pso.bindingLayouts = { m_IntegrateLayout };
	pso.CS = m_IntegrateCS;
	m_IntegratePipeline = R_CreateComputePipelineTimed( m_Device, pso );
	return m_IntegratePipeline != nullptr;
}

bool AvboitPass::EnsureMsaaDepthPipeline( bool useMsaaDepth )
{
	return EnsureMsaaDepthPipelineForFB( useMsaaDepth, m_MsaaFarDepthFBO );
}

bool AvboitPass::EnsureMsaaDepthPipelineForFB( bool useMsaaDepth, nvrhi::IFramebuffer* fb )
{
	const int m = useMsaaDepth ? 1 : 0;
	if( m_MsaaDepthPipe[m] )
	{
		return true;
	}
	if( !m_Device || !m_CompVS || !m_MsaaDepthPS[m] || !m_MsaaDepthLayout || !fb )
	{
		return false;
	}
	nvrhi::GraphicsPipelineDesc desc;
	desc.setVertexShader( m_CompVS ).setFragmentShader( m_MsaaDepthPS[m] );
	desc.inputLayout = nullptr;
	desc.bindingLayouts = { m_MsaaDepthLayout };
	desc.primType = nvrhi::PrimitiveType::TriangleList;

	AvboitApplyCullMode( desc.renderState.rasterState, 0 );
	desc.renderState.depthStencilState
		.enableDepthTest()
		.enableDepthWrite()
		.setDepthFunc( nvrhi::ComparisonFunc::Always )
		.disableStencil();

	m_MsaaDepthPipe[m] = R_CreateGraphicsPipelineTimed( m_Device, desc, fb );
	return m_MsaaDepthPipe[m] != nullptr;
}

bool AvboitPass::IsSupported() const
{
	return m_Device != nullptr && m_FragmentAtomicsSupported && m_IndependentBlendSupported
		   && m_ShadersLoaded && m_LayoutsCreated && m_DrawInputLayout && m_ViewCB && m_LinearClamp;
}

avboitStageKind_t AvboitPass::ClassifyStage( const viewDef_t* viewDef,
											 const drawSurf_t* surf,
											 const idMaterial* shader,
											 const shaderStage_t* pStage,
											 const float* regs,
											 uint64 stageGLState ) const
{
	if( r_particleOIT.GetInteger() <= 0 || !IsSupported() )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( viewDef == NULL || viewDef->is2Dgui || viewDef->viewEntitys == NULL || viewDef->targetRender != NULL
		|| viewDef->isObliqueProjection || viewDef->isRefractMirror )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 || R_LightGridCaptureView( viewDef ) || R_ProbeCaptureView( viewDef ) )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( viewDef->softParticles && viewDef->softParticlesDebug != 0 )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( surf == NULL || shader == NULL || pStage == NULL || regs == NULL || surf->space == NULL )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( ( surf->surfFlags & SURF_FLAG_PARTICLE_QUAD ) == 0 )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( !shader->HasAmbient() || shader->IsPortalSky() || surf->numIndexes == 0 || shader->SuppressInSubview() )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( viewDef->isXraySubview && surf->space->entityDef != NULL && surf->space->xrayIndex != 2 )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( shader->Coverage() != MC_TRANSLUCENT )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( surf->sort < SS_FAR || surf->sort >= SS_POST_PROCESS )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( regs[ pStage->conditionRegister ] == 0.0f || pStage->lighting != SL_AMBIENT )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( pStage->newStage != NULL || pStage->stencilStage != NULL )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( pStage->texture.texgen != TG_EXPLICIT || pStage->texture.cinematic != NULL || pStage->texture.dynamic != DI_STATIC )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( surf->space->isGuiSurface || shader->HasGui() )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( surf->jointCache != 0 || surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( pStage->isEmissive != 0 && shader->IsEmissive() )
	{
		// WP-SFX3 (SFX-D9): admit mask-free HDR emissive particles into AVBOIT; masked emissives fall through to DrawShaderPasses (WP-SFX2)
		if( shader->GetEmissiveMaskMode() != EMISSIVE_MASK_NONE && shader->GetEmissiveMaskStrength() > 0.0f )
		{
			return AVBOIT_STAGE_NONE;
		}
	}
	if( shader->TestMaterialFlag( MF_REFRACT ) )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( ( stageGLState & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( ( stageGLState & ( GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK | GLS_ALPHAMASK ) ) != 0 )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( ( stageGLState & GLS_DEPTHFUNC_BITS ) != GLS_DEPTHFUNC_LESS )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( ( stageGLState & ( GLS_STENCIL_FUNC_BITS | GLS_STENCIL_OP_BITS | GLS_SEPARATE_STENCIL ) ) != 0 )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( ( surf->extraGLState & GLS_CLOCKWISE ) != 0 )
	{
		return AVBOIT_STAGE_NONE;
	}
	if( pStage->texture.image != NULL )
	{
		const idImage* img = pStage->texture.image;
		if( img == globalImages->currentRenderImage || img == globalImages->originalCurrentRenderImage || img == globalImages->currentDepthImage )
		{
			return AVBOIT_STAGE_NONE;
		}
	}

	const uint64 src = stageGLState & GLS_SRCBLEND_BITS;
	const uint64 dst = stageGLState & GLS_DSTBLEND_BITS;
	if( ( src == GLS_SRCBLEND_SRC_ALPHA && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA )
		|| ( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) )
	{
		return AVBOIT_STAGE_ALPHA;
	}
	if( ( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ONE )
		|| ( src == GLS_SRCBLEND_SRC_ALPHA && dst == GLS_DSTBLEND_ONE ) )
	{
		return AVBOIT_STAGE_ADDITIVE;
	}

	return AVBOIT_STAGE_NONE;
}

void AvboitPass::BeginView( const viewDef_t* viewDef )
{
	m_ActiveForView = false;
	m_HasAlphaThisView = false;
	m_DrawDataScratch.SetNum( 0 );
	m_AlphaDraws.SetNum( 0 );
	m_AdditiveDrawsBg.SetNum( 0 );
	m_AdditiveDrawsFg.SetNum( 0 );
	m_FgReady = false;

	if( r_particleOIT.GetInteger() <= 0 || !IsSupported() || viewDef == NULL )
	{
		return;
	}
	if( viewDef->is2Dgui || viewDef->viewEntitys == NULL || viewDef->targetRender != NULL
		|| viewDef->isObliqueProjection || viewDef->isRefractMirror )
	{
		return;
	}
	if( ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 || R_LightGridCaptureView( viewDef ) || R_ProbeCaptureView( viewDef ) )
	{
		return;
	}
	if( r_skipShaderPasses.GetBool() || r_skipAmbient.GetBool() || ( viewDef->softParticles && viewDef->softParticlesDebug != 0 ) )
	{
		return;
	}

	m_ActiveForView = true;
}

void AvboitPass::BeginFrame()
{
	const bool sawAlpha = m_SawAlphaThisFrame;
	const bool sawAny = m_SawAnyDrawThisFrame;
	m_SawAlphaThisFrame = false;
	m_SawAnyDrawThisFrame = false;

	const bool hasAlphaTargets = ( m_SplatDummy || m_Extinction || m_Transmittance
								   || m_AccumColor || m_AccumWeight || m_AccumGlow
								   || m_AccumDepth || m_MsaaFarDepth );
	if( sawAlpha || !hasAlphaTargets )
	{
		m_IdleAlphaFrames = 0;
	}
	else
	{
		m_IdleAlphaFrames++;
	}

	const bool hasAnyResources = hasAlphaTargets || m_DrawsBuffer || m_DummyTransmittance || m_DummyExtinction;
	if( sawAny || !hasAnyResources )
	{
		m_IdleFrames = 0;
	}
	else
	{
		m_IdleFrames++;
	}

	static const int AVBOIT_IDLE_RELEASE_FRAMES = 1800;
	compile_time_assert( AVBOIT_IDLE_RELEASE_FRAMES > NUM_FRAME_DATA );
	if( m_IdleAlphaFrames >= AVBOIT_IDLE_RELEASE_FRAMES || m_IdleFrames >= AVBOIT_IDLE_RELEASE_FRAMES )
	{
		ReleaseImages();
	}
}

bool AvboitPass::HasCandidateSurfaces( const viewDef_t* viewDef,
									   const drawSurf_t* const* drawSurfs,
									   int numDrawSurfs,
									   int stereoEye ) const
{
	if( !m_ActiveForView || viewDef == NULL || drawSurfs == NULL || numDrawSurfs <= 0 )
	{
		return false;
	}

	// drawSurfs is sorted ascending by surf->sort (R_SortDrawSurfs) whenever numDrawSurfs <= MAX_SORTED_DRAW_SURFS.
	// Skip all opaque surfaces below SS_FAR in O(1) when absent or O(log N) via binary search.
	int startIdx = 0;
	if( numDrawSurfs <= MAX_SORTED_DRAW_SURFS )
	{
		const drawSurf_t* lastSurf = drawSurfs[numDrawSurfs - 1];
		if( lastSurf != NULL && lastSurf->sort < SS_FAR )
		{
			return false;
		}
		int lo = 0;
		int hi = numDrawSurfs;
		while( lo < hi )
		{
			const int mid = lo + ( ( hi - lo ) >> 1 );
			const drawSurf_t* midSurf = drawSurfs[mid];
			if( midSurf != NULL && midSurf->sort < SS_FAR )
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid;
			}
		}
		startIdx = lo;
	}

	for( int i = startIdx; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = drawSurfs[i];
		if( surf == NULL )
		{
			continue;
		}
		const idMaterial* shader = surf->material;
		if( shader == NULL )
		{
			continue;
		}
		if( shader->GetSort() >= SS_POST_PROCESS )
		{
			break;
		}
		if( ( surf->surfFlags & SURF_FLAG_PARTICLE_QUAD ) == 0 )
		{
			continue;
		}
		if( surf->sort < SS_FAR || surf->sort >= SS_POST_PROCESS )
		{
			continue;
		}
		if( !shader->HasAmbient() || shader->IsPortalSky() || surf->numIndexes == 0 || shader->SuppressInSubview() )
		{
			continue;
		}
		if( viewDef->isXraySubview && surf->space != NULL && surf->space->entityDef != NULL && surf->space->xrayIndex != 2 )
		{
			continue;
		}
		const int shaderStereoEye = shader->GetStereoEye();
		const bool isEyeValid = stereoRender_swapEyes.GetBool() ? ( shaderStereoEye == stereoEye ) : ( shaderStereoEye != stereoEye );
		if( ( stereoEye != 0 ) && ( shaderStereoEye != 0 ) && isEyeValid )
		{
			continue;
		}

		const uint64 cullBits = ( surf->space && surf->space->isGuiSurface ) ? GLS_CULL_TWOSIDED
								: ( ( shader->GetCullType() == CT_TWO_SIDED ) ? GLS_CULL_TWOSIDED
									: ( shader->GetCullType() == CT_BACK_SIDED ? GLS_CULL_BACKSIDED : GLS_CULL_FRONTSIDED ) );
		const uint64 surfGLState = surf->extraGLState | cullBits;
		const float* regs = surf->shaderRegisters;
		for( int stage = 0; stage < shader->GetNumStages(); stage++ )
		{
			const shaderStage_t* pStage = shader->GetStage( stage );
			uint64 stageGLState = surfGLState;
			if( ( surfGLState & GLS_OVERRIDE ) == 0 )
			{
				stageGLState |= pStage->drawStateBits;
			}
			if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
			{
				continue;
			}
			if( ClassifyStage( viewDef, surf, shader, pStage, regs, stageGLState ) != AVBOIT_STAGE_NONE )
			{
				return true;
			}
		}
	}
	return false;
}

bool AvboitPass::IsActiveForView() const
{
	return m_ActiveForView;
}

bool AvboitPass::HasAlphaThisView() const
{
	return m_HasAlphaThisView;
}

nvrhi::ITexture* AvboitPass::GetTransmittanceTexture() const
{
	return m_Transmittance.Get();
}

nvrhi::ITexture* AvboitPass::GetTransmittanceOrDummy() const
{
	if( m_HasAlphaThisView && m_Transmittance )
	{
		return m_Transmittance.Get();
	}
	if( m_DummyTransmittance )
	{
		return m_DummyTransmittance.Get();
	}
	return backEnd.froxelDummyVolume.Get();
}

idVec4 AvboitPass::GetHeatHazeParms( const viewDef_t* viewDef ) const
{
	if( viewDef == NULL || r_particleOIT.GetInteger() < 2 || !m_ActiveForView || !m_HasAlphaThisView || !m_Transmittance || m_AllocGridW <= 0 || m_AllocGridH <= 0 )
	{
		return vec4_zero;
	}
	const float sliceStep = logf( 1.0f + AVBOIT_FAR_RANGE / AVBOIT_SLICE_BIAS ) / ( float )AVBOIT_SLICES;
	return idVec4(
		1.0f / AVBOIT_SLICE_BIAS,
		1.0f / ( ( float )AVBOIT_SLICES * sliceStep ),
		( float )m_LastViewWidth / ( 8.0f * ( float )m_AllocGridW ),
		( float )m_LastViewHeight / ( 8.0f * ( float )m_AllocGridH ) );
}

bool AvboitPass::EnsureDummyResources( nvrhi::ICommandList* commandList )
{
	if( !m_Device || !commandList )
	{
		return false;
	}

	if( !m_DummyTransmittance )
	{
		nvrhi::TextureDesc desc;
		desc.dimension = nvrhi::TextureDimension::Texture3D;
		desc.width = 1;
		desc.height = 1;
		desc.depth = 1;
		desc.mipLevels = 1;
		desc.format = nvrhi::Format::R16_FLOAT;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.debugName = "AvboitDummyTransmittance";
		m_DummyTransmittance = m_Device->createTexture( desc );
		if( !m_DummyTransmittance )
		{
			return false;
		}
		const uint16 oneHalf = 0x3C00;
		commandList->writeTexture( m_DummyTransmittance, 0, 0, &oneHalf, sizeof( uint16 ) );
	}

	if( !m_DummyExtinction )
	{
		nvrhi::TextureDesc desc;
		desc.dimension = nvrhi::TextureDimension::Texture3D;
		desc.width = 1;
		desc.height = 1;
		desc.depth = 1;
		desc.mipLevels = 1;
		desc.format = nvrhi::Format::R32_UINT;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.debugName = "AvboitDummyExtinction";
		m_DummyExtinction = m_Device->createTexture( desc );
		if( !m_DummyExtinction )
		{
			return false;
		}
		const uint32 zeroUint = 0u;
		commandList->writeTexture( m_DummyExtinction, 0, 0, &zeroUint, sizeof( uint32 ) );
	}

	return true;
}

bool AvboitPass::EnsureRenderTargets( int accumW, int accumH, int gridW, int gridH, bool halfRes, bool needGlow, bool needAccumDepth )
{
	if( !m_Device || accumW <= 0 || accumH <= 0 || gridW <= 0 || gridH <= 0 )
	{
		return false;
	}

	const bool modeChanged = ( m_AllocHalfRes != halfRes );
	const bool sizeChanged = ( modeChanged || accumW > m_AllocWidth || accumH > m_AllocHeight
							   || gridW > m_AllocGridW || gridH > m_AllocGridH
							   || !m_Extinction || !m_Transmittance || !m_AccumColor || !m_AccumWeight || !m_SplatDummy );
	if( sizeChanged )
	{
		const int newW = modeChanged ? accumW : Max( accumW, m_AllocWidth );
		const int newH = modeChanged ? accumH : Max( accumH, m_AllocHeight );
		const int newGridW = modeChanged ? gridW : Max( gridW, m_AllocGridW );
		const int newGridH = modeChanged ? gridH : Max( gridH, m_AllocGridH );

		nvrhi::IResource* const oldResources[] =
		{
			m_SplatDummy.Get(),
			m_Extinction.Get(),
			m_Transmittance.Get(),
			m_AccumColor.Get(),
			m_AccumWeight.Get(),
			m_AccumGlow.Get(),
			m_AccumDepth.Get(),
			m_MsaaFarDepth.Get()
		};
		m_SplatDummy = nullptr;
		m_Extinction = nullptr;
		m_Transmittance = nullptr;
		m_AccumColor = nullptr;
		m_AccumWeight = nullptr;
		m_AccumGlow = nullptr;
		m_AccumDepth = nullptr;
		m_MsaaFarDepth = nullptr;
		m_SplatFBO = nullptr;
		m_MsaaFarDepthFBO = nullptr;
		for( int g = 0; g < 2; g++ )
		{
			for( int m = 0; m < 2; m++ )
			{
				m_AccumFBOs[g][m] = nullptr;
			}
		}
		for( nvrhi::IResource* res : oldResources )
		{
			if( res != nullptr )
			{
				backEnd.EraseBindingCacheReferencing( res );
			}
		}
		backEnd.ResetGraphicsStateCache();

		{
			nvrhi::TextureDesc desc;
			desc.width = ( uint32_t )newGridW;
			desc.height = ( uint32_t )newGridH;
			desc.format = nvrhi::Format::R8_UNORM;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;
			desc.debugName = "_avboitSplatDummy";
			m_SplatDummy = m_Device->createTexture( desc );
		}

		{
			nvrhi::TextureDesc desc;
			desc.dimension = nvrhi::TextureDimension::Texture3D;
			desc.width = ( uint32_t )newGridW;
			desc.height = ( uint32_t )newGridH;
			desc.depth = AVBOIT_SLICES;
			desc.mipLevels = 1;
			desc.format = nvrhi::Format::R32_UINT;
			desc.isUAV = true;
			desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
			desc.keepInitialState = true;
			desc.debugName = "_avboitExtinction";
			m_Extinction = m_Device->createTexture( desc );
		}

		{
			nvrhi::TextureDesc desc;
			desc.dimension = nvrhi::TextureDimension::Texture3D;
			desc.width = ( uint32_t )newGridW;
			desc.height = ( uint32_t )newGridH;
			desc.depth = AVBOIT_SLICES;
			desc.mipLevels = 1;
			desc.format = nvrhi::Format::R16_FLOAT;
			desc.isUAV = true;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			desc.debugName = "_avboitTransmittance";
			m_Transmittance = m_Device->createTexture( desc );
		}

		{
			nvrhi::TextureDesc desc;
			desc.width = ( uint32_t )newW;
			desc.height = ( uint32_t )newH;
			desc.format = nvrhi::Format::RGBA16_FLOAT;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;
			desc.debugName = "_avboitAccumColor";
			m_AccumColor = m_Device->createTexture( desc );

			desc.format = nvrhi::Format::R16_FLOAT;
			desc.debugName = "_avboitAccumWeight";
			m_AccumWeight = m_Device->createTexture( desc );
		}

		if( !m_SplatDummy || !m_Extinction || !m_Transmittance || !m_AccumColor || !m_AccumWeight )
		{
			ReleaseImages();
			return false;
		}

		m_SplatFBO = m_Device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( m_SplatDummy ) );
		if( !m_SplatFBO )
		{
			ReleaseImages();
			return false;
		}

		m_AllocHalfRes = halfRes;
		m_AllocWidth = newW;
		m_AllocHeight = newH;
		m_AllocGridW = newGridW;
		m_AllocGridH = newGridH;
	}

	if( needGlow && !m_AccumGlow )
	{
		nvrhi::TextureDesc desc;
		desc.width = ( uint32_t )m_AllocWidth;
		desc.height = ( uint32_t )m_AllocHeight;
		desc.format = nvrhi::Format::RG16_FLOAT;
		desc.isRenderTarget = true;
		desc.initialState = nvrhi::ResourceStates::RenderTarget;
		desc.keepInitialState = true;
		desc.debugName = "_avboitAccumGlow";
		m_AccumGlow = m_Device->createTexture( desc );
		if( !m_AccumGlow )
		{
			return false;
		}
	}

	if( needAccumDepth && !m_AccumDepth )
	{
		nvrhi::TextureDesc desc;
		desc.width = ( uint32_t )m_AllocWidth;
		desc.height = ( uint32_t )m_AllocHeight;
		desc.format = m_AccumDepthFormat;
		desc.isRenderTarget = true;
		desc.initialState = nvrhi::ResourceStates::RenderTarget;
		desc.keepInitialState = true;
		desc.debugName = "_avboitAccumDepth";
		m_AccumDepth = m_Device->createTexture( desc );
		if( !m_AccumDepth )
		{
			return false;
		}
	}

	if( needAccumDepth && !m_MsaaFarDepth )
	{
		nvrhi::TextureDesc desc;
		desc.width = ( uint32_t )m_AllocWidth;
		desc.height = ( uint32_t )m_AllocHeight;
		desc.format = nvrhi::Format::D32;
		desc.isRenderTarget = true;
		desc.initialState = nvrhi::ResourceStates::DepthWrite;
		desc.keepInitialState = true;
		desc.debugName = "_avboitMsaaFarDepth";
		m_MsaaFarDepth = m_Device->createTexture( desc );
		if( !m_MsaaFarDepth )
		{
			return false;
		}
	}

	if( needAccumDepth && !m_MsaaFarDepthFBO )
	{
		m_MsaaFarDepthFBO = m_Device->createFramebuffer(
			nvrhi::FramebufferDesc().setDepthAttachment( m_MsaaFarDepth ) );
		if( !m_MsaaFarDepthFBO )
		{
			return false;
		}
	}

	const int gIdx = needGlow ? 1 : 0;
	const int mIdx = needAccumDepth ? 1 : 0;
	if( !m_AccumFBOs[gIdx][mIdx] )
	{
		nvrhi::FramebufferDesc fbDesc;
		fbDesc.addColorAttachment( m_AccumColor );
		fbDesc.addColorAttachment( m_AccumWeight );
		if( needGlow )
		{
			fbDesc.addColorAttachment( m_AccumGlow );
		}
		if( needAccumDepth )
		{
			fbDesc.addColorAttachment( m_AccumDepth );
			fbDesc.setDepthAttachment( m_MsaaFarDepth );
		}
		m_AccumFBOs[gIdx][mIdx] = m_Device->createFramebuffer( fbDesc );
		if( !m_AccumFBOs[gIdx][mIdx] )
		{
			return false;
		}
	}

	return true;
}

bool AvboitPass::EnsureDrawsBuffer( int neededDraws )
{
	if( !m_Device || neededDraws <= 0 )
	{
		return false;
	}
	if( m_DrawsBuffer && neededDraws <= m_DrawsCapacity )
	{
		return true;
	}

	const int newCap = Max( 128, AvboitNextPow2( neededDraws ) );
	nvrhi::IResource* oldDrawsBuffer = m_DrawsBuffer.Get();
	m_DrawsBuffer = nullptr;
	if( oldDrawsBuffer != nullptr )
	{
		backEnd.EraseBindingCacheReferencing( oldDrawsBuffer );
		backEnd.ResetGraphicsStateCache();
	}

	nvrhi::BufferDesc desc;
	desc.byteSize = ( uint64 )newCap * sizeof( AvboitDrawData );
	desc.structStride = sizeof( AvboitDrawData );
	desc.isVolatile = false;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	desc.debugName = "AvboitDrawsBuffer";
	m_DrawsBuffer = m_Device->createBuffer( desc );
	if( !m_DrawsBuffer )
	{
		m_DrawsCapacity = 0;
		return false;
	}
	m_DrawsCapacity = newCap;
	return true;
}

nvrhi::FramebufferHandle AvboitPass::GetOrCreateCompFBO( bool useMsaa, bool useGlow )
{
	if( useMsaa )
	{
		nvrhi::ITexture* msaaColor = globalFramebuffers.msaaColor;
		if( msaaColor == NULL )
		{
			return nullptr;
		}
		if( useGlow )
		{
			nvrhi::ITexture* msaaGlow = globalFramebuffers.msaaGlowMask;
			if( msaaGlow == NULL )
			{
				return nullptr;
			}
			const bool match = m_CompMsaaGlowFBO
							   && m_CompMsaaGlowFBO->getDesc().colorAttachments.size() >= 2
							   && m_CompMsaaGlowFBO->getDesc().colorAttachments[0].texture == msaaColor
							   && m_CompMsaaGlowFBO->getDesc().colorAttachments[1].texture == msaaGlow;
			if( !match )
			{
				m_CompMsaaGlowFBO = m_Device->createFramebuffer(
					nvrhi::FramebufferDesc().addColorAttachment( msaaColor ).addColorAttachment( msaaGlow ) );
			}
			return m_CompMsaaGlowFBO;
		}
		const bool match = m_CompMsaaFBO
						   && !m_CompMsaaFBO->getDesc().colorAttachments.empty()
						   && m_CompMsaaFBO->getDesc().colorAttachments[0].texture == msaaColor;
		if( !match )
		{
			m_CompMsaaFBO = m_Device->createFramebuffer(
				nvrhi::FramebufferDesc().addColorAttachment( msaaColor ) );
		}
		return m_CompMsaaFBO;
	}

	nvrhi::ITexture* hdrColor = ( globalImages->currentRenderHDRImage != NULL ) ? globalImages->currentRenderHDRImage->GetTextureHandle().Get() : NULL;
	if( hdrColor == NULL )
	{
		return nullptr;
	}
	if( useGlow )
	{
		nvrhi::ITexture* hdrGlow = ( globalImages->glowMaskImage != NULL ) ? globalImages->glowMaskImage->GetTextureHandle().Get() : NULL;
		if( hdrGlow == NULL )
		{
			return nullptr;
		}
		const bool match = m_CompHdrGlowFBO
						   && m_CompHdrGlowFBO->getDesc().colorAttachments.size() >= 2
						   && m_CompHdrGlowFBO->getDesc().colorAttachments[0].texture == hdrColor
						   && m_CompHdrGlowFBO->getDesc().colorAttachments[1].texture == hdrGlow;
		if( !match )
		{
			m_CompHdrGlowFBO = m_Device->createFramebuffer(
				nvrhi::FramebufferDesc().addColorAttachment( hdrColor ).addColorAttachment( hdrGlow ) );
		}
		return m_CompHdrGlowFBO;
	}
	const bool match = m_CompHdrFBO
					   && !m_CompHdrFBO->getDesc().colorAttachments.empty()
					   && m_CompHdrFBO->getDesc().colorAttachments[0].texture == hdrColor;
	if( !match )
	{
		m_CompHdrFBO = m_Device->createFramebuffer(
			nvrhi::FramebufferDesc().addColorAttachment( hdrColor ) );
	}
	return m_CompHdrFBO;
}

nvrhi::IGraphicsPipeline* AvboitPass::GetOrCreateSplatPipeline( int cullIdx )
{
	return GetOrCreateSplatPipelineForFB( cullIdx, m_SplatFBO );
}

nvrhi::IGraphicsPipeline* AvboitPass::GetOrCreateSplatPipelineForFB( int cullIdx, nvrhi::IFramebuffer* fb )
{
	if( cullIdx < 0 || cullIdx >= 3 || !fb )
	{
		return nullptr;
	}
	if( m_SplatPipelines[cullIdx] )
	{
		return m_SplatPipelines[cullIdx];
	}

	nvrhi::GraphicsPipelineDesc desc;
	desc.setVertexShader( m_SplatVS ).setFragmentShader( m_SplatPS );
	desc.inputLayout = m_DrawInputLayout;
	desc.bindingLayouts = { m_SplatLayout };
	desc.primType = nvrhi::PrimitiveType::TriangleList;

	AvboitApplyCullMode( desc.renderState.rasterState, cullIdx );
	desc.renderState.depthStencilState.disableDepthTest().disableDepthWrite().disableStencil();
	desc.renderState.blendState.targets[0].disableBlend().setColorWriteMask( nvrhi::ColorMask( 0 ) );

	m_SplatPipelines[cullIdx] = R_CreateGraphicsPipelineTimed( m_Device, desc, fb );
	return m_SplatPipelines[cullIdx];
}

nvrhi::IGraphicsPipeline* AvboitPass::GetOrCreateAccumPipeline( bool needGlow, bool needMsaaDepth, bool useFog, int cullIdx )
{
	const int g = needGlow ? 1 : 0;
	const int m = needMsaaDepth ? 1 : 0;
	return GetOrCreateAccumPipelineForFB( needGlow, needMsaaDepth, useFog, cullIdx, m_AccumFBOs[g][m] );
}

nvrhi::IGraphicsPipeline* AvboitPass::GetOrCreateAccumPipelineForFB( bool needGlow, bool needMsaaDepth, bool useFog, int cullIdx, nvrhi::IFramebuffer* fb )
{
	const int g = needGlow ? 1 : 0;
	const int m = needMsaaDepth ? 1 : 0;
	const int f = useFog ? 1 : 0;
	if( cullIdx < 0 || cullIdx >= 3 || !fb )
	{
		return nullptr;
	}
	if( m_AccumPipelines[g][m][f][cullIdx] )
	{
		return m_AccumPipelines[g][m][f][cullIdx];
	}

	nvrhi::GraphicsPipelineDesc desc;
	desc.setVertexShader( m_SplatVS ).setFragmentShader( m_AccumPS[f][g][m] );
	desc.inputLayout = m_DrawInputLayout;
	desc.bindingLayouts = { m_AccumLayouts[f] };
	desc.primType = nvrhi::PrimitiveType::TriangleList;

	AvboitApplyCullMode( desc.renderState.rasterState, cullIdx );
	if( needMsaaDepth )
	{
#if ID_REVERSED_Z
		const bool reversed = true;
#else
		const bool reversed = false;
#endif
		desc.renderState.depthStencilState
			.enableDepthTest()
			.disableDepthWrite()
			.setDepthFunc( reversed ? nvrhi::ComparisonFunc::GreaterOrEqual : nvrhi::ComparisonFunc::LessOrEqual )
			.disableStencil();
	}
	else
	{
		desc.renderState.depthStencilState.disableDepthTest().disableDepthWrite().disableStencil();
	}

	// Target 0: AccumColor (RGB = One + One, A = Zero + OneMinusSrcAlpha -> T_pixel = prod(1 - alpha))
	desc.renderState.blendState.targets[0]
		.enableBlend()
		.setSrcBlend( nvrhi::BlendFactor::One )
		.setDestBlend( nvrhi::BlendFactor::One )
		.setBlendOp( nvrhi::BlendOp::Add )
		.setSrcBlendAlpha( nvrhi::BlendFactor::Zero )
		.setDestBlendAlpha( nvrhi::BlendFactor::OneMinusSrcAlpha )
		.setBlendOpAlpha( nvrhi::BlendOp::Add )
		.setColorWriteMask( nvrhi::ColorMask::All );

	// Target 1: AccumWeight (R = One + One)
	desc.renderState.blendState.targets[1]
		.enableBlend()
		.setSrcBlend( nvrhi::BlendFactor::One )
		.setDestBlend( nvrhi::BlendFactor::One )
		.setBlendOp( nvrhi::BlendOp::Add )
		.setSrcBlendAlpha( nvrhi::BlendFactor::One )
		.setDestBlendAlpha( nvrhi::BlendFactor::One )
		.setBlendOpAlpha( nvrhi::BlendOp::Add )
		.setColorWriteMask( nvrhi::ColorMask::Red );

	int nextTarget = 2;
	if( needGlow )
	{
		desc.renderState.blendState.targets[nextTarget]
			.enableBlend()
			.setSrcBlend( nvrhi::BlendFactor::One )
			.setDestBlend( nvrhi::BlendFactor::One )
			.setBlendOp( nvrhi::BlendOp::Add )
			.setSrcBlendAlpha( nvrhi::BlendFactor::One )
			.setDestBlendAlpha( nvrhi::BlendFactor::One )
			.setBlendOpAlpha( nvrhi::BlendOp::Add )
			.setColorWriteMask( nvrhi::ColorMask::Red | nvrhi::ColorMask::Green );
		nextTarget++;
	}
	if( needMsaaDepth )
	{
#if ID_REVERSED_Z
		const nvrhi::BlendOp depthOp = nvrhi::BlendOp::Max;
#else
		const nvrhi::BlendOp depthOp = nvrhi::BlendOp::Min;
#endif
		desc.renderState.blendState.targets[nextTarget]
			.enableBlend()
			.setSrcBlend( nvrhi::BlendFactor::One )
			.setDestBlend( nvrhi::BlendFactor::One )
			.setBlendOp( depthOp )
			.setSrcBlendAlpha( nvrhi::BlendFactor::One )
			.setDestBlendAlpha( nvrhi::BlendFactor::One )
			.setBlendOpAlpha( depthOp )
			.setColorWriteMask( nvrhi::ColorMask::Red );
	}

	m_AccumPipelines[g][m][f][cullIdx] = R_CreateGraphicsPipelineTimed( m_Device, desc, fb );
	return m_AccumPipelines[g][m][f][cullIdx];
}

nvrhi::IGraphicsPipeline* AvboitPass::GetOrCreateCompositePipeline( bool useGlow, bool useMsaaDepth, nvrhi::IFramebuffer* fb )
{
	if( !fb )
	{
		return nullptr;
	}
	const int g = useGlow ? 1 : 0;
	const int m = useMsaaDepth ? 1 : 0;
	const nvrhi::FramebufferInfo& fbInfo = fb->getFramebufferInfo();
	const uint32_t sampleCount = fbInfo.sampleCount;
	const nvrhi::Format colorFmt = ( !fbInfo.colorFormats.empty() ) ? fbInfo.colorFormats[0] : nvrhi::Format::RGBA16_FLOAT;

	if( m_CompPipelines[g][m] && m_CompPipeSampleCount[g][m] == sampleCount && m_CompPipeColorFmt[g][m] == colorFmt )
	{
		return m_CompPipelines[g][m];
	}

	nvrhi::GraphicsPipelineDesc desc;
	desc.setVertexShader( m_CompVS ).setFragmentShader( m_CompPS[g][m] );
	desc.inputLayout = nullptr;
	desc.bindingLayouts = { m_CompLayouts[g][m] };
	desc.primType = nvrhi::PrimitiveType::TriangleList;

	AvboitApplyCullMode( desc.renderState.rasterState, 0 );
	desc.renderState.depthStencilState.disableDepthTest().disableDepthWrite().disableStencil();

	// Target 0: destination * T_pixel + outColor (T_pixel resides in SV_Target0.a)
	desc.renderState.blendState.targets[0]
		.enableBlend()
		.setSrcBlend( nvrhi::BlendFactor::One )
		.setDestBlend( nvrhi::BlendFactor::SrcAlpha )
		.setBlendOp( nvrhi::BlendOp::Add )
		.setSrcBlendAlpha( nvrhi::BlendFactor::Zero )
		.setDestBlendAlpha( nvrhi::BlendFactor::One )
		.setBlendOpAlpha( nvrhi::BlendOp::Add )
		.setColorWriteMask( nvrhi::ColorMask::All );

	if( useGlow )
	{
		// Target 1: destinationGlow * T_pixel + outGlow (T_pixel resides in SV_Target1.a)
		desc.renderState.blendState.targets[1]
			.enableBlend()
			.setSrcBlend( nvrhi::BlendFactor::One )
			.setDestBlend( nvrhi::BlendFactor::SrcAlpha )
			.setBlendOp( nvrhi::BlendOp::Add )
			.setSrcBlendAlpha( nvrhi::BlendFactor::Zero )
			.setDestBlendAlpha( nvrhi::BlendFactor::One )
			.setBlendOpAlpha( nvrhi::BlendOp::Add )
			.setColorWriteMask( nvrhi::ColorMask::Red | nvrhi::ColorMask::Green );
	}

	m_CompPipelines[g][m] = R_CreateGraphicsPipelineTimed( m_Device, desc, fb );
	m_CompPipeSampleCount[g][m] = sampleCount;
	m_CompPipeColorFmt[g][m] = colorFmt;
	return m_CompPipelines[g][m];
}

nvrhi::IGraphicsPipeline* AvboitPass::GetOrCreateAdditivePipeline( bool useFog, bool useGlow, bool useMsaa, int cullIdx, nvrhi::IFramebuffer* fb, int reversedOverride )
{
	if( !fb || cullIdx < 0 || cullIdx >= 3 )
	{
		return nullptr;
	}
	const int f = useFog ? 1 : 0;
	const int g = useGlow ? 1 : 0;
	const int msaaIdx = useMsaa ? 1 : 0;
	const nvrhi::FramebufferInfo& fbInfo = fb->getFramebufferInfo();
	const uint32_t sampleCount = fbInfo.sampleCount;
	const nvrhi::Format colorFmt = ( !fbInfo.colorFormats.empty() ) ? fbInfo.colorFormats[0] : nvrhi::Format::RGBA16_FLOAT;
	const Framebuffer* rbFb = Framebuffer::GetActiveFramebuffer();
#if ID_REVERSED_Z
	const bool reversed = ( reversedOverride >= 0 ) ? ( reversedOverride != 0 ) : ( rbFb ? R_IsReversedDepth( rbFb ) : true );
#else
	const bool reversed = false;
#endif

	if( m_AddPipelines[f][g][msaaIdx][cullIdx]
		&& m_AddPipeSampleCount[f][g][msaaIdx][cullIdx] == sampleCount
		&& m_AddPipeReversed[f][g][msaaIdx][cullIdx] == reversed
		&& m_AddPipeColorFmt[f][g][msaaIdx][cullIdx] == colorFmt )
	{
		return m_AddPipelines[f][g][msaaIdx][cullIdx];
	}

	nvrhi::GraphicsPipelineDesc desc;
	desc.setVertexShader( m_SplatVS ).setFragmentShader( m_AddPS[f][g] );
	desc.inputLayout = m_DrawInputLayout;
	desc.bindingLayouts = { m_AddLayouts[f] };
	desc.primType = nvrhi::PrimitiveType::TriangleList;

	AvboitApplyCullMode( desc.renderState.rasterState, cullIdx );

	desc.renderState.depthStencilState
		.enableDepthTest()
		.disableDepthWrite()
		.setDepthFunc( reversed ? nvrhi::ComparisonFunc::GreaterOrEqual : nvrhi::ComparisonFunc::LessOrEqual )
		.enableStencil()
		.setFrontFaceStencil( nvrhi::DepthStencilState::StencilOpDesc().setStencilFunc( nvrhi::ComparisonFunc::Always ) )
		.setBackFaceStencil( nvrhi::DepthStencilState::StencilOpDesc().setStencilFunc( nvrhi::ComparisonFunc::Always ) );

	desc.renderState.blendState.targets[0]
		.enableBlend()
		.setSrcBlend( nvrhi::BlendFactor::One )
		.setDestBlend( nvrhi::BlendFactor::One )
		.setBlendOp( nvrhi::BlendOp::Add )
		.setSrcBlendAlpha( nvrhi::BlendFactor::Zero )
		.setDestBlendAlpha( nvrhi::BlendFactor::One )
		.setBlendOpAlpha( nvrhi::BlendOp::Add )
		.setColorWriteMask( nvrhi::ColorMask::All );

	if( useGlow )
	{
		desc.renderState.blendState.targets[1]
			.enableBlend()
			.setSrcBlend( nvrhi::BlendFactor::One )
			.setDestBlend( nvrhi::BlendFactor::One )
			.setBlendOp( nvrhi::BlendOp::Add )
			.setSrcBlendAlpha( nvrhi::BlendFactor::Zero )
			.setDestBlendAlpha( nvrhi::BlendFactor::One )
			.setBlendOpAlpha( nvrhi::BlendOp::Add )
			.setColorWriteMask( nvrhi::ColorMask::Red | nvrhi::ColorMask::Green );
	}

	m_AddPipelines[f][g][msaaIdx][cullIdx] = R_CreateGraphicsPipelineTimed( m_Device, desc, fb );
	m_AddPipeSampleCount[f][g][msaaIdx][cullIdx] = sampleCount;
	m_AddPipeReversed[f][g][msaaIdx][cullIdx] = reversed;
	m_AddPipeColorFmt[f][g][msaaIdx][cullIdx] = colorFmt;
	return m_AddPipelines[f][g][msaaIdx][cullIdx];
}

void AvboitPass::BuildViewParams( const viewDef_t* viewDef,
								  int vpX,
								  int vpY,
								  int vpW,
								  int vpH,
								  int accumW,
								  int accumH,
								  bool halfRes,
								  bool hasTransmittance,
								  bool hasAccumGlow,
								  uint32_t sampleCount,
								  AvboitViewCB& outCB ) const
{
	memset( &outCB, 0, sizeof( outCB ) );

	const int viewGridW = Max( 1, ( vpW + 7 ) >> 3 );
	const int viewGridH = Max( 1, ( vpH + 7 ) >> 3 );
	const int allocGridW = Max( viewGridW, m_AllocGridW );
	const int allocGridH = Max( viewGridH, m_AllocGridH );

	const float sliceStep = logf( 1.0f + AVBOIT_FAR_RANGE / AVBOIT_SLICE_BIAS ) / ( float )AVBOIT_SLICES;
	const float scaleX = ( float )vpW / ( 8.0f * ( float )viewGridW );
	const float scaleY = ( float )vpH / ( 8.0f * ( float )viewGridH );

	outCB.viewOriginSize[0] = vpX;
	outCB.viewOriginSize[1] = vpY;
	outCB.viewOriginSize[2] = vpW;
	outCB.viewOriginSize[3] = vpH;

	outCB.gridParms[0] = ( uint32_t )viewGridW;
	outCB.gridParms[1] = ( uint32_t )viewGridH;
	outCB.gridParms[2] = ( uint32_t )AVBOIT_SLICES;
	outCB.gridParms[3] = hasTransmittance ? 1u : 0u;

	outCB.sliceParms.Set(
		AVBOIT_SLICE_BIAS,
		1.0f / AVBOIT_SLICE_BIAS,
		1.0f / sliceStep,
		1.0f / ( float )AVBOIT_SLICES );

	outCB.depthParms.Set(
		viewDef->projectionMatrix[3 * 4 + 2],
		viewDef->projectionMatrix[2 * 4 + 2],
		( float )vpW / ( 8.0f * ( float )allocGridW ),
		( float )vpH / ( 8.0f * ( float )allocGridH ) );

	outCB.uvClampMax.Set(
		( ( float )viewGridW - 0.5f ) / ( float )allocGridW,
		( ( float )viewGridH - 0.5f ) / ( float )allocGridH,
		0.5f / ( float )allocGridW,
		0.5f / ( float )allocGridH );

	outCB.splatScaleOffset.Set(
		scaleX,
		scaleY,
		scaleX - 1.0f,
		1.0f - scaleY );

	outCB.softViewParms.Set(
		viewDef->projectionMatrix[3 * 4 + 2],
		viewDef->projectionMatrix[2 * 4 + 2],
		viewDef->softParticlesNearStart,
		viewDef->softParticlesNearLength > 0.0f ? 1.0f / viewDef->softParticlesNearLength : 0.0f );

	const float* psx = renderProgManager.GetUniformValue( RENDERPARM_PSX_DISTORTIONS );
	if( psx != NULL )
	{
		outCB.psxDistortions.Set( psx[0], psx[1], psx[2], 0.0f );
	}
	outCB.projMatrixW.Set(
		viewDef->projectionRenderMatrix[3][0],
		viewDef->projectionRenderMatrix[3][1],
		viewDef->projectionRenderMatrix[3][2],
		viewDef->projectionRenderMatrix[3][3] );

	outCB.msaaParms[0] = sampleCount;
	outCB.msaaParms[1] = ( uint32_t )idMath::ClampInt( 0, 4, r_particleOITDebug.GetInteger() );
	outCB.msaaParms[2] = hasAccumGlow ? 1u : 0u;
	outCB.msaaParms[3] = ( uint32_t )allocGridW;

	if( halfRes && accumW > 0 && accumH > 0 )
	{
		const float aScaleX = ( float )vpW / ( 2.0f * ( float )accumW );
		const float aScaleY = ( float )vpH / ( 2.0f * ( float )accumH );
		outCB.accumScaleOffset.Set( aScaleX, aScaleY, aScaleX - 1.0f, 1.0f - aScaleY );
		outCB.accumToView.Set( 2.0f, 2.0f, 1.0f, 0.0f );
	}
	else
	{
		outCB.accumScaleOffset.Set( 1.0f, 1.0f, 0.0f, 0.0f );
		outCB.accumToView.Set( 1.0f, 1.0f, 0.0f, 0.0f );
	}
}

void AvboitPass::CollectViewDraws( const viewDef_t* viewDef,
								   const drawSurf_t* const* drawSurfs,
								   int numDrawSurfs,
								   int stereoEye,
								   float guiStereoScreenOffset,
								   int localLastRefractIdx,
								   bool froxelFogActive,
								   bool softDepthValid,
								   bool& outAnyAlphaGlow,
								   bool& outAnyAddBgGlow,
								   bool& outAnyAddFgGlow )
{
	m_DrawDataScratch.SetNum( 0 );
	m_AlphaDraws.SetNum( 0 );
	m_AdditiveDrawsBg.SetNum( 0 );
	m_AdditiveDrawsFg.SetNum( 0 );
	outAnyAlphaGlow = false;
	outAnyAddBgGlow = false;
	outAnyAddFgGlow = false;

	if( drawSurfs == NULL || numDrawSurfs <= 0 )
	{
		return;
	}

	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = drawSurfs[i];
		const idMaterial* shader = surf->material;
		if( shader == NULL )
		{
			continue;
		}
		if( shader->GetSort() >= SS_POST_PROCESS )
		{
			break;
		}
		if( ( surf->surfFlags & SURF_FLAG_PARTICLE_QUAD ) == 0 )
		{
			continue;
		}
		if( !shader->HasAmbient() || shader->IsPortalSky() || surf->numIndexes == 0 || shader->SuppressInSubview() )
		{
			continue;
		}
		if( viewDef->isXraySubview && surf->space != NULL && surf->space->entityDef != NULL && surf->space->xrayIndex != 2 )
		{
			continue;
		}
		const int shaderStereoEye = shader->GetStereoEye();
		const bool isEyeValid = stereoRender_swapEyes.GetBool() ? ( shaderStereoEye == stereoEye ) : ( shaderStereoEye != stereoEye );
		if( ( stereoEye != 0 ) && ( shaderStereoEye != 0 ) && isEyeValid )
		{
			continue;
		}

		const uint64 cullBits = ( surf->space && surf->space->isGuiSurface ) ? GLS_CULL_TWOSIDED
								: ( ( shader->GetCullType() == CT_TWO_SIDED ) ? GLS_CULL_TWOSIDED
									: ( shader->GetCullType() == CT_BACK_SIDED ? GLS_CULL_BACKSIDED : GLS_CULL_FRONTSIDED ) );
		const uint64 surfGLState = surf->extraGLState | cullBits;
		const float* regs = surf->shaderRegisters;
		const uint8_t cullIdx = AvboitComputeCullIndex( surf, shader, viewDef->isMirror );

		for( int stage = 0; stage < shader->GetNumStages(); stage++ )
		{
			const shaderStage_t* pStage = shader->GetStage( stage );
			uint64 stageGLState = surfGLState;
			if( ( surfGLState & GLS_OVERRIDE ) == 0 )
			{
				stageGLState |= pStage->drawStateBits;
			}
			if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
			{
				continue;
			}

			const avboitStageKind_t kind = ClassifyStage( viewDef, surf, shader, pStage, regs, stageGLState );
			if( kind == AVBOIT_STAGE_NONE )
			{
				continue;
			}

			// WP-SFX3 (P1-8) + P0-2: skip direct emissive in bakeLightGrids capture when covered by emissive proxy light
			float emissiveScale = 1.0f;
			const bool emissiveCandidate = ( pStage->isEmissive != 0 && shader->IsEmissive() );
			if( emissiveCandidate )
			{
				if( ( surf->surfFlags & SURF_FLAG_SKIP_EMISSIVE_BAKE ) != 0 )
				{
					continue;
				}
				emissiveScale = R_ComputeEmissiveStageScale( shader, regs, surf->space, viewDef, surf );
				if( emissiveScale <= 0.0f )
				{
					continue;
				}
			}

			idVec4 color;
			bool useLinearStageColor = false;
			if( !viewDef->is2Dgui && !surf->space->isGuiSurface && !viewDef->targetRender
					&& R_StageEligibleForLinearColor( shader, pStage, regs, stageGLState, surf ) )
			{
				if( !R_EvalLinearStageColor( shader, pStage, regs, viewDef, R_ViewIsIrradianceBake( viewDef ), color, surf ) )
				{
					continue;
				}
				useLinearStageColor = true;
			}
			else
			{
				color[0] = idMath::ClampFloat( 0.0f, 1.0f, regs[ pStage->color.registers[0] ] );
				color[1] = idMath::ClampFloat( 0.0f, 1.0f, regs[ pStage->color.registers[1] ] );
				color[2] = idMath::ClampFloat( 0.0f, 1.0f, regs[ pStage->color.registers[2] ] );
				color[3] = idMath::ClampFloat( 0.0f, 1.0f, regs[ pStage->color.registers[3] ] );
			}

			const uint64 src = stageGLState & GLS_SRCBLEND_BITS;
			const uint64 dst = stageGLState & GLS_DSTBLEND_BITS;
			if( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ONE && color[0] <= 0.0f && color[1] <= 0.0f && color[2] <= 0.0f )
			{
				continue;
			}
			if( src == GLS_SRCBLEND_SRC_ALPHA && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA && color[3] <= 0.0f )
			{
				continue;
			}
			if( src == GLS_SRCBLEND_SRC_ALPHA && dst == GLS_DSTBLEND_ONE && ( color[3] <= 0.0f || ( color[0] <= 0.0f && color[1] <= 0.0f && color[2] <= 0.0f ) ) )
			{
				continue;
			}
			if( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA && color[3] <= 0.0f && color[0] <= 0.0f && color[1] <= 0.0f && color[2] <= 0.0f )
			{
				continue;
			}

			idImage* image = pStage->texture.image;
			if( image == NULL || !image->IsLoaded() || image->IsDefaulted() || !image->GetTextureHandle() )
			{
				image = globalImages->defaultImage;
			}
			if( image == NULL || !image->GetTextureHandle() )
			{
				continue;
			}
			nvrhi::ISampler* sampler = ( nvrhi::ISampler* )image->GetSampler( backEnd.samplerCache );
			if( sampler == NULL )
			{
				sampler = m_LinearClamp.Get();
			}

			AvboitDrawData dd;
			memset( &dd, 0, sizeof( dd ) );

			idRenderMatrix mvp = surf->space->mvp;
			if( guiStereoScreenOffset != 0.0f )
			{
				mvp[0][3] += guiStereoScreenOffset * surf->sort;
			}
			memcpy( dd.mvp, mvp[0], sizeof( float ) * 16 );

			if( pStage->texture.hasMatrix )
			{
				float texMat[16];
				RB_GetShaderTextureMatrix( regs, &pStage->texture, texMat );
				dd.texMatrixS.Set( texMat[0 * 4 + 0], texMat[1 * 4 + 0], texMat[2 * 4 + 0], texMat[3 * 4 + 0] );
				dd.texMatrixT.Set( texMat[0 * 4 + 1], texMat[1 * 4 + 1], texMat[2 * 4 + 1], texMat[3 * 4 + 1] );
			}
			else
			{
				dd.texMatrixS.Set( 1.0f, 0.0f, 0.0f, 0.0f );
				dd.texMatrixT.Set( 0.0f, 1.0f, 0.0f, 0.0f );
			}

			switch( pStage->vertexColor )
			{
				case SVC_MODULATE:
					dd.vertexColorModulate.Set( 1.0f, 1.0f, 1.0f, 1.0f );
					dd.vertexColorAdd.Set( 0.0f, 0.0f, 0.0f, 0.0f );
					break;
				case SVC_INVERSE_MODULATE:
					dd.vertexColorModulate.Set( -1.0f, -1.0f, -1.0f, -1.0f );
					dd.vertexColorAdd.Set( 1.0f, 1.0f, 1.0f, 1.0f );
					break;
				case SVC_IGNORE:
				default:
					dd.vertexColorModulate.Set( 0.0f, 0.0f, 0.0f, 0.0f );
					dd.vertexColorAdd.Set( 1.0f, 1.0f, 1.0f, 1.0f );
					break;
			}

			dd.color = color;
			dd.localViewOrigin.Set( surf->space->localViewOrigin.x, surf->space->localViewOrigin.y, surf->space->localViewOrigin.z, 1.0f );

			// WP-SFX1 Stage 1A (F2 P0-1) + WP-SFX3: resolve sprite-sheet parameters via shared C++ resolver
			spriteSheetDrawParms_t ssParms;
			const bool ssActive = R_ResolveSpriteSheetDraw( surf, shader, pStage, regs, viewDef, image, ssParms );

			const float alphaThresh = pStage->hasAlphaTest ? regs[ pStage->alphaTestRegister ] : 0.0f;
			dd.alphaTestParms.Set( alphaThresh, emissiveScale, ssActive ? ( float )ssParms.cols : 1.0f, ssActive ? ( float )ssParms.rows : 1.0f );

			float invSoftDist = 0.0f;
			float softRuleF = 0.0f;
			if( surf->softParticle != 0 && viewDef->softParticles && softDepthValid && !shader->NoSoftParticle() )
			{
				const int softRule = R_SoftParticleBlendRule( stageGLState );
				if( softRule >= 0 )
				{
					const float matDist = shader->GetSoftParticleDistance();
					const float dist = ( matDist > 0.0f ) ? Max( matDist, 1.0f ) : viewDef->softParticlesDistance;
					invSoftDist = 1.0f / dist;
					softRuleF = ( float )softRule;
				}
			}
			const float signedFrameCount = ssActive
				? ( ( ssParms.playMode == SPRITE_PLAY_LOOP ) ? ( float )ssParms.frameCount : -( float )ssParms.frameCount )
				: 1.0f;
			dd.softStageParms.Set( signedFrameCount, invSoftDist, softRuleF, ssActive ? ssParms.uniformFrame : 0.0f );

			const int fogKind = froxelFogActive ? AvboitBlendKind( stageGLState ) : -1;
			float premulOrSrcAlpha = 0.0f;
			if( kind == AVBOIT_STAGE_ALPHA )
			{
				premulOrSrcAlpha = ( src == GLS_SRCBLEND_ONE ) ? 1.0f : 0.0f;
			}
			else
			{
				premulOrSrcAlpha = ( src == GLS_SRCBLEND_SRC_ALPHA ) ? 1.0f : 0.0f;
			}

			const bool isFgAdditive = ( kind == AVBOIT_STAGE_ADDITIVE && i > localLastRefractIdx );

			float glowSlot = -1.0f;
			bool stageGlow = false;
			if( backEnd.glowGateView && backEnd.GlowStagePasses( shader, pStage, surf, stageGLState ) )
			{
				stageGlow = true;
				glowSlot = ( float )backEnd.GlowStyleSlot( surf->space, stageGLState );
				if( kind == AVBOIT_STAGE_ALPHA )
				{
					outAnyAlphaGlow = true;
				}
				else if( isFgAdditive )
				{
					outAnyAddFgGlow = true;
				}
				else
				{
					outAnyAddBgGlow = true;
				}
			}

			// WP-SFX1 Stage 1A + WP-SFX3: miscParms.z carries stageFlags bits 0..4 (1:1 with rpTexGen0Enabled.w)
			uint32 miscFlags = ssActive ? ssParms.stageFlags : 0u;
			if( useLinearStageColor )
			{
				miscFlags |= STAGE_FLAG_LINEAR_COLOR;
				if( R_IsHardwareSrgbFormat( image->GetOpts().format ) )
				{
					miscFlags |= STAGE_FLAG_TEX_LINEAR;
				}
			}
			dd.miscParms.Set( ( float )fogKind, premulOrSrcAlpha, ( float )miscFlags, glowSlot );

			const int32_t dataIdx = m_DrawDataScratch.Append( dd );

			avboitDrawEntry_t entry;
			entry.surf = surf;
			entry.imageTex = image->GetTextureHandle().Get();
			entry.imageSampler = sampler;
			entry.scissorRect = surf->scissorRect;
			entry.kind = kind;
			entry.cullIdx = cullIdx;
			entry.glowPasses = stageGlow ? 1 : 0;
			entry.drawDataIndex = dataIdx;

			if( kind == AVBOIT_STAGE_ALPHA )
			{
				m_AlphaDraws.Append( entry );
			}
			else if( isFgAdditive )
			{
				m_AdditiveDrawsFg.Append( entry );
			}
			else
			{
				m_AdditiveDrawsBg.Append( entry );
			}
		}
	}
}

bool AvboitPass::Render( nvrhi::ICommandList* commandList,
						 const viewDef_t* viewDef,
						 const drawSurf_t* const* drawSurfs,
						 int numDrawSurfs,
						 int stereoEye,
						 float guiStereoScreenOffset,
						 int localLastRefractIdx )
{
	m_HasAlphaThisView = false;
	m_FgReady = false;

	if( !m_ActiveForView || commandList == NULL || viewDef == NULL || !IsSupported() )
	{
		return false;
	}

	const bool froxelFogActive = backEnd.froxelFogTranslucent && backEnd.froxelFogParms && backEnd.froxelVolume;
	const bool softDepthValid = backEnd.softParticleDepthValid && globalImages->hierarchicalZbufferImage != NULL && globalImages->hierarchicalZbufferImage->IsLoaded();

	bool anyAlphaGlow = false;
	bool anyAddBgGlow = false;
	bool anyAddFgGlow = false;
	CollectViewDraws( viewDef, drawSurfs, numDrawSurfs, stereoEye, guiStereoScreenOffset, localLastRefractIdx,
					  froxelFogActive, softDepthValid, anyAlphaGlow, anyAddBgGlow, anyAddFgGlow );

	// WP-SFX3 (F2 P0-8): upload buffers & return true whenever ANY of the 3 lists (alpha, bg additive, fg additive) is non-empty!
	if( m_AlphaDraws.Num() == 0 && m_AdditiveDrawsBg.Num() == 0 && m_AdditiveDrawsFg.Num() == 0 )
	{
		return false;
	}
	if( !EnsureDummyResources( commandList ) )
	{
		return false;
	}

	nvrhi::ITexture* currentDepthTex = ( globalImages->currentDepthImage != NULL ) ? globalImages->currentDepthImage->GetTextureHandle().Get() : NULL;
	nvrhi::ITexture* blackTex = ( globalImages->blackImage != NULL ) ? globalImages->blackImage->GetTextureHandle().Get() : NULL;
	nvrhi::ITexture* hdrColorTex = ( globalImages->currentRenderHDRImage != NULL ) ? globalImages->currentRenderHDRImage->GetTextureHandle().Get() : NULL;
	if( !currentDepthTex || !blackTex || !hdrColorTex )
	{
		return false;
	}

	const nvrhi::TextureDesc& targetDesc = hdrColorTex->getDesc();
	const int targetW = ( int )targetDesc.width;
	const int targetH = ( int )targetDesc.height;
	const int vpX = idMath::ClampInt( 0, targetW - 1, viewDef->viewport.x1 );
	const int vpY = idMath::ClampInt( 0, targetH - 1, viewDef->viewport.y1 );
	const int vpW = idMath::ClampInt( 1, targetW - vpX, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
	const int vpH = idMath::ClampInt( 1, targetH - vpY, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );

	const bool msaaActive = backEnd.msaaActive && globalFramebuffers.msaaFBO != NULL && globalFramebuffers.msaaColor != NULL && globalFramebuffers.msaaDepth != NULL;
	const uint32_t sampleCount = msaaActive ? globalFramebuffers.msaaColor->getDesc().sampleCount : 1u;

	const bool hasAlpha = ( m_AlphaDraws.Num() > 0 );
	const bool hasAdditiveBg = ( m_AdditiveDrawsBg.Num() > 0 );
	const bool hasAdditiveFg = ( m_AdditiveDrawsFg.Num() > 0 );
	const bool alphaNeedGlow = hasAlpha && backEnd.glowGateView && anyAlphaGlow
							   && ( msaaActive ? ( globalFramebuffers.msaaGlowFBO != NULL && globalFramebuffers.msaaGlowMask != NULL )
											   : ( globalFramebuffers.hdrGlowFBO != NULL && globalImages->glowMaskImage != NULL ) );
	const bool halfRes = r_particleOITHalfRes.GetBool();
	const int accumW = halfRes ? Max( 1, ( vpW + 1 ) >> 1 ) : vpW;
	const int accumH = halfRes ? Max( 1, ( vpH + 1 ) >> 1 ) : vpH;
	const int gridW = Max( 1, ( vpW + 7 ) >> 3 );
	const int gridH = Max( 1, ( vpH + 7 ) >> 3 );
	const bool msaaDepthActive = hasAlpha && msaaActive;
	const bool needAccumDepth = hasAlpha && ( msaaActive || halfRes );

	if( hasAlpha )
	{
		const int allocTargetAccumW = halfRes ? Max( 1, ( targetW + 1 ) >> 1 ) : targetW;
		const int allocTargetAccumH = halfRes ? Max( 1, ( targetH + 1 ) >> 1 ) : targetH;
		const int allocTargetGridW = Max( 1, ( targetW + 7 ) >> 3 );
		const int allocTargetGridH = Max( 1, ( targetH + 7 ) >> 3 );
		if( !EnsureRenderTargets( Max( accumW, allocTargetAccumW ), Max( accumH, allocTargetAccumH ),
								  Max( gridW, allocTargetGridW ), Max( gridH, allocTargetGridH ),
								  halfRes, alphaNeedGlow, needAccumDepth ) )
		{
			return false;
		}
	}

	if( !EnsureDrawsBuffer( m_DrawDataScratch.Num() ) )
	{
		return false;
	}

	m_LastViewOriginX = vpX;
	m_LastViewOriginY = vpY;
	m_LastViewWidth = vpW;
	m_LastViewHeight = vpH;
	m_LastGridW = gridW;
	m_LastGridH = gridH;

	AvboitViewCB viewCB;
	BuildViewParams( viewDef, vpX, vpY, vpW, vpH, accumW, accumH, halfRes, hasAlpha, alphaNeedGlow, sampleCount, viewCB );
	commandList->writeBuffer( m_ViewCB, &viewCB, sizeof( viewCB ) );
	commandList->writeBuffer( m_DrawsBuffer, m_DrawDataScratch.Ptr(), ( size_t )m_DrawDataScratch.Num() * sizeof( AvboitDrawData ) );

	OPTICK_GPU_EVENT( "AVBOIT_Particles" );
	renderLog.OpenBlock( "AVBOIT_Particles", colorMagenta );

	const nvrhi::Viewport fullViewport( ( float )vpX, ( float )( vpX + vpW ), ( float )vpY, ( float )( vpY + vpH ), 0.0f, 1.0f );
	const nvrhi::Viewport accumViewport( 0.0f, ( float )accumW, 0.0f, ( float )accumH, 0.0f, 1.0f );
	nvrhi::Rect viewScissor( vpX, vpX + vpW, vpY, vpY + vpH );
	if( r_useScissor.GetBool() && !viewDef->scissor.IsEmpty() )
	{
		const int vx0 = idMath::ClampInt( vpX, vpX + vpW - 1, viewDef->viewport.x1 + viewDef->scissor.x1 );
		const int vy0 = idMath::ClampInt( vpY, vpY + vpH - 1, viewDef->viewport.y2 - viewDef->scissor.y2 );
		const int vx1 = idMath::ClampInt( vx0 + 1, vpX + vpW, viewDef->viewport.x1 + viewDef->scissor.x2 + 1 );
		const int vy1 = idMath::ClampInt( vy0 + 1, vpY + vpH, viewDef->viewport.y2 - viewDef->scissor.y1 + 1 );
		viewScissor = nvrhi::Rect( vx0, vx1, vy0, vy1 );
	}

	// WP-SFX3 (F2 P0-8): cache view rect/scissor state for deferred RenderAdditiveForeground()
	if( hasAdditiveFg )
	{
		m_FgReady = true;
		m_FgAnyGlow = anyAddFgGlow;
		m_FgFroxelFogActive = froxelFogActive;
		m_FgSoftDepthValid = softDepthValid;
		m_FgMsaaActive = msaaActive;
		m_FgViewport = fullViewport;
		m_FgViewScissor = viewScissor;
	}

	auto computeScissorRect = [&]( const idScreenRect& r ) -> nvrhi::Rect
	{
		if( !r_useScissor.GetBool() || r.IsEmpty() )
		{
			return viewScissor;
		}
		const int x0 = idMath::ClampInt( viewScissor.minX, viewScissor.maxX - 1, viewDef->viewport.x1 + r.x1 );
		const int y0 = idMath::ClampInt( viewScissor.minY, viewScissor.maxY - 1, viewDef->viewport.y2 - r.y2 );
		const int x1 = idMath::ClampInt( x0 + 1, viewScissor.maxX, viewDef->viewport.x1 + r.x2 + 1 );
		const int y1 = idMath::ClampInt( y0 + 1, viewScissor.maxY, viewDef->viewport.y2 - r.y1 + 1 );
		return nvrhi::Rect( x0, x1, y0, y1 );
	};

	auto computeAccumScissorRect = [&]( const idScreenRect& r ) -> nvrhi::Rect
	{
		const nvrhi::Rect pxRect = computeScissorRect( r );
		if( halfRes )
		{
			const int ax0 = idMath::ClampInt( 0, accumW - 1, ( pxRect.minX - vpX ) >> 1 );
			const int ax1 = idMath::ClampInt( ax0 + 1, accumW, ( pxRect.maxX - vpX + 1 ) >> 1 );
			const int ay0 = idMath::ClampInt( 0, accumH - 1, ( pxRect.minY - vpY ) >> 1 );
			const int ay1 = idMath::ClampInt( ay0 + 1, accumH, ( pxRect.maxY - vpY + 1 ) >> 1 );
			return nvrhi::Rect( ax0, ax1, ay0, ay1 );
		}
		const int ax0 = idMath::ClampInt( 0, accumW - 1, pxRect.minX - vpX );
		const int ax1 = idMath::ClampInt( ax0 + 1, accumW, pxRect.maxX - vpX );
		const int ay0 = idMath::ClampInt( 0, accumH - 1, pxRect.minY - vpY );
		const int ay1 = idMath::ClampInt( ay0 + 1, accumH, pxRect.maxY - vpY );
		return nvrhi::Rect( ax0, ax1, ay0, ay1 );
	};

	idScreenRect emptyRect;
	emptyRect.Clear();
	const nvrhi::Rect accumViewScissor = computeAccumScissorRect( emptyRect );

	auto computeTileScissorRect = [&]( const idScreenRect& r ) -> nvrhi::Rect
	{
		const nvrhi::Rect pxRect = computeScissorRect( r );
		const int tx0 = idMath::ClampInt( 0, m_LastGridW - 1, ( pxRect.minX - vpX ) >> 3 );
		const int tx1 = idMath::ClampInt( tx0 + 1, m_LastGridW, ( pxRect.maxX - vpX + 7 ) >> 3 );
		const int ty0 = idMath::ClampInt( 0, m_LastGridH - 1, ( pxRect.minY - vpY ) >> 3 );
		const int ty1 = idMath::ClampInt( ty0 + 1, m_LastGridH, ( pxRect.maxY - vpY + 7 ) >> 3 );
		return nvrhi::Rect( tx0, tx1, ty0, ty1 );
	};

	auto drawGeometryList = [&]( const idList<avboitDrawEntry_t, TAG_RENDER>& entries,
								 uint32_t passMode,
								 nvrhi::IFramebuffer* fb,
								 const nvrhi::Viewport& viewport,
								 int scissorMode,
								 nvrhi::BindingLayoutHandle layout,
								 auto&& getPipelineFn,
								 auto&& fillBindingsFn )
	{
		nvrhi::IBuffer* prevVB = nullptr;
		nvrhi::IBuffer* prevIB = nullptr;
		nvrhi::Format prevIdxFmt = nvrhi::Format::UNKNOWN;
		nvrhi::IGraphicsPipeline* prevPSO = nullptr;
		nvrhi::IBindingSet* prevSet = nullptr;
		nvrhi::Rect prevScissor( -1, -1, -1, -1 );
		bool needGraphicsState = true;

		for( int idx = 0; idx < entries.Num(); idx++ )
		{
			const avboitDrawEntry_t& entry = entries[idx];
			const drawSurf_t* surf = entry.surf;

			nvrhi::IBuffer* vb = nullptr;
			nvrhi::IBuffer* ib = nullptr;
			uint vOff = 0;
			uint iOff = 0;
			nvrhi::Format idxFmt = nvrhi::Format::R16_UINT;
			if( !backEnd.ResolveDrawSurfBuffers( surf, vb, vOff, ib, iOff, idxFmt ) )
			{
				continue;
			}

			nvrhi::IGraphicsPipeline* pso = getPipelineFn( entry.cullIdx );
			if( !pso )
			{
				continue;
			}

			nvrhi::BindingSetDesc setDesc;
			fillBindingsFn( entry, setDesc );
			nvrhi::BindingSetHandle bset = backEnd.bindingCache.GetOrCreateBindingSet( setDesc, layout );
			if( !bset )
			{
				continue;
			}

			const nvrhi::Rect scissor = ( scissorMode == 2 ) ? computeTileScissorRect( entry.scissorRect )
									  : ( scissorMode == 1 ) ? computeAccumScissorRect( entry.scissorRect )
									  : computeScissorRect( entry.scissorRect );

			const uint vbAlign = ( ( vOff % sizeof( idDrawVert ) ) == 0 ) ? 0u : vOff;
			const uint startVtx = ( vbAlign == 0u ) ? ( vOff / ( uint )sizeof( idDrawVert ) ) : 0u;
			const uint idxStride = ( idxFmt == nvrhi::Format::R32_UINT ) ? 4u : ( uint )sizeof( triIndex_t );
			const uint ibAlign = ( ( iOff % idxStride ) == 0 ) ? 0u : iOff;
			const uint startIdx = ( ibAlign == 0u ) ? ( iOff / idxStride ) : 0u;

			if( needGraphicsState || vbAlign != 0u || ibAlign != 0u
				|| prevVB != vb || prevIB != ib || prevIdxFmt != idxFmt
				|| prevPSO != pso || prevSet != bset.Get()
				|| scissor.minX != prevScissor.minX || scissor.maxX != prevScissor.maxX
				|| scissor.minY != prevScissor.minY || scissor.maxY != prevScissor.maxY )
			{
				nvrhi::GraphicsState state;
				state.pipeline = pso;
				state.framebuffer = fb;
				state.bindings = { bset };
				state.vertexBuffers = { { vb, 0, vbAlign } };
				state.indexBuffer = { ib, idxFmt, ibAlign };
				state.viewport.addViewport( viewport );
				state.viewport.addScissorRect( scissor );
				commandList->setGraphicsState( state );

				prevVB = ( vbAlign == 0u ) ? vb : nullptr;
				prevIB = ( ibAlign == 0u ) ? ib : nullptr;
				prevIdxFmt = idxFmt;
				prevPSO = pso;
				prevSet = bset.Get();
				prevScissor = scissor;
				needGraphicsState = ( vbAlign != 0u || ibAlign != 0u );
			}

			AvboitPushCB pushCB;
			pushCB.drawIndex = ( uint32_t )entry.drawDataIndex;
			pushCB.passMode = passMode;
			pushCB.pad0 = 0u;
			pushCB.pad1 = 0u;
			commandList->setPushConstants( &pushCB, sizeof( pushCB ) );

			nvrhi::DrawArguments args;
			args.vertexCount = ( uint32_t )surf->numIndexes;
			args.startIndexLocation = startIdx;
			args.startVertexLocation = startVtx;
			commandList->drawIndexed( args );

			backEnd.pc.c_drawElements++;
			backEnd.pc.c_drawIndexes += surf->numIndexes;
			if( backEnd.concurrencyStats )
			{
				backEnd.pc.passDraws[backEnd.currentPass]++;
			}
		}
	};

	if( hasAlpha )
	{
		// Pass 1: 1/8-res voxel extinction splat
		commandList->clearTextureUInt( m_Extinction, nvrhi::AllSubresources, 0u );

		// Pass 1 only performs commutative InterlockedAdd into m_Extinction. Preserve the post-clear
		// barrier, then suppress redundant per-texture-switch UAV barriers (and Vulkan render-pass
		// splits) across the splat loop. On Vulkan, clearTextureUInt leaves m_Extinction in CopyDest;
		// transitioning it back to UnorderedAccess before Draw 0 lets Draw 0 consume firstUavBarrierPlaced
		// outside any render pass so all particle textures stay in one render pass.
		if( commandList->getTextureSubresourceState( m_Extinction, 0, 0 ) != nvrhi::ResourceStates::UnorderedAccess )
		{
			commandList->setTextureState( m_Extinction, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess );
			commandList->commitBarriers();
		}
		commandList->setEnableUavBarriersForTexture( m_Extinction, false );

		const nvrhi::Viewport splatViewport( 0.0f, ( float )m_LastGridW, 0.0f, ( float )m_LastGridH, 0.0f, 1.0f );
		drawGeometryList(
			m_AlphaDraws, 0u, m_SplatFBO, splatViewport, 2, m_SplatLayout,
			[&]( uint8_t cullIdx ) -> nvrhi::IGraphicsPipeline* { return GetOrCreateSplatPipeline( cullIdx ); },
			[&]( const avboitDrawEntry_t& entry, nvrhi::BindingSetDesc& setDesc )
			{
				setDesc.bindings =
				{
					nvrhi::BindingSetItem::ConstantBuffer( 0, m_ViewCB ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, m_DrawsBuffer ),
					nvrhi::BindingSetItem::Texture_SRV( 1, entry.imageTex ),
					nvrhi::BindingSetItem::Texture_SRV( 2, currentDepthTex ),
					nvrhi::BindingSetItem::Sampler( 0, entry.imageSampler ),
					nvrhi::BindingSetItem::Texture_UAV( 0, m_Extinction ),
					nvrhi::BindingSetItem::PushConstants( 2, sizeof( AvboitPushCB ) )
				};
			} );

		commandList->setEnableUavBarriersForTexture( m_Extinction, true );

		// Pass 2: front-to-back optical-depth prefix integration
		if( EnsureIntegratePipeline() )
		{
			nvrhi::BindingSetDesc intSetDesc;
			intSetDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, m_ViewCB ),
				nvrhi::BindingSetItem::Texture_SRV( 0, m_Extinction ),
				nvrhi::BindingSetItem::Texture_UAV( 0, m_Transmittance )
			};
			nvrhi::BindingSetHandle intSet = backEnd.bindingCache.GetOrCreateBindingSet( intSetDesc, m_IntegrateLayout );
			if( intSet )
			{
				nvrhi::ComputeState csState;
				csState.pipeline = m_IntegratePipeline;
				csState.bindings = { intSet };
				commandList->setComputeState( csState );

				const uint32_t fillW = ( uint32_t )Min( m_LastGridW + 1, m_AllocGridW );
				const uint32_t fillH = ( uint32_t )Min( m_LastGridH + 1, m_AllocGridH );
				commandList->dispatch( ( fillW + 7u ) / 8u, ( fillH + 7u ) / 8u, 1u );
			}
		}

		// Pass 0 (half-res or MSAA): pre-resolve farthest scene depth once per accum texel into 1x D32 for Pass 3 Early-Z
		if( needAccumDepth && EnsureMsaaDepthPipeline( msaaActive ) )
		{
			nvrhi::BindingSetDesc depthSetDesc;
			depthSetDesc.bindings =
			{
				nvrhi::BindingSetItem::PushConstants( 0, sizeof( AvboitMsaaDepthCB ) ),
				nvrhi::BindingSetItem::Texture_SRV( 0, msaaActive ? globalFramebuffers.msaaDepth : currentDepthTex )
			};
			nvrhi::BindingSetHandle depthSet = backEnd.bindingCache.GetOrCreateBindingSet( depthSetDesc, m_MsaaDepthLayout );
			if( depthSet )
			{
				AvboitMsaaDepthCB depthCB = {};
				depthCB.viewOrigin[0] = vpX;
				depthCB.viewOrigin[1] = vpY;
				depthCB.viewMax[0] = vpX + vpW - 1;
				depthCB.viewMax[1] = vpY + vpH - 1;
				depthCB.sampleCount = sampleCount;
				depthCB.isHalfRes = halfRes ? 1u : 0u;

				nvrhi::GraphicsState depthState;
				depthState.pipeline = m_MsaaDepthPipe[msaaActive ? 1 : 0];
				depthState.framebuffer = m_MsaaFarDepthFBO;
				depthState.bindings = { depthSet };
				depthState.viewport.addViewport( accumViewport );
				depthState.viewport.addScissorRect( accumViewScissor );
				commandList->setGraphicsState( depthState );
				commandList->setPushConstants( &depthCB, sizeof( depthCB ) );
				commandList->draw( nvrhi::DrawArguments().setVertexCount( 3 ).setInstanceCount( 1 ) );

				if( backEnd.concurrencyStats )
				{
					backEnd.pc.passDraws[backEnd.currentPass]++;
				}
			}
		}

		// Pass 3: 1/2-res or 1x order-independent alpha accumulation
		commandList->clearTextureFloat( m_AccumColor, nvrhi::AllSubresources, nvrhi::Color( 0.0f, 0.0f, 0.0f, 1.0f ) );
		commandList->clearTextureFloat( m_AccumWeight, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		if( alphaNeedGlow && m_AccumGlow )
		{
			commandList->clearTextureFloat( m_AccumGlow, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		}
		if( needAccumDepth && m_AccumDepth )
		{
#if ID_REVERSED_Z
			commandList->clearTextureFloat( m_AccumDepth, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
#else
			commandList->clearTextureFloat( m_AccumDepth, nvrhi::AllSubresources, nvrhi::Color( 1.0f ) );
#endif
		}

		const int accumG = alphaNeedGlow ? 1 : 0;
		const int accumM = needAccumDepth ? 1 : 0;
		const int accumF = froxelFogActive ? 1 : 0;
		nvrhi::IFramebuffer* accumFB = m_AccumFBOs[accumG][accumM];

		drawGeometryList(
			m_AlphaDraws, 1u, accumFB, accumViewport, 1, m_AccumLayouts[accumF],
			[&]( uint8_t cullIdx ) -> nvrhi::IGraphicsPipeline* { return GetOrCreateAccumPipeline( alphaNeedGlow, needAccumDepth, froxelFogActive, cullIdx ); },
			[&]( const avboitDrawEntry_t& entry, nvrhi::BindingSetDesc& setDesc )
			{
				setDesc.bindings.push_back( nvrhi::BindingSetItem::ConstantBuffer( 0, m_ViewCB ) );
				setDesc.bindings.push_back( nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, m_DrawsBuffer ) );
				setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 1, entry.imageTex ) );
				setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 2, currentDepthTex ) );
				setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 3, m_Transmittance ) );
				setDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 0, entry.imageSampler ) );
				setDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 1, m_LinearClamp ) );
				if( froxelFogActive )
				{
					setDesc.bindings.push_back( nvrhi::BindingSetItem::ConstantBuffer( 1, backEnd.froxelFogParms ) );
					setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 15, backEnd.froxelVolume ) );
					setDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 5, m_LinearClamp ) );
				}
				setDesc.bindings.push_back( nvrhi::BindingSetItem::PushConstants( 2, sizeof( AvboitPushCB ) ) );
			} );

		m_HasAlphaThisView = true;
		m_SawAlphaThisFrame = true;
		m_IdleAlphaFrames = 0;

		// Pass 4: depthless composite onto hdrFBO / msaaFBO (plus glow attenuation/emission when gate active)
		if( alphaNeedGlow )
		{
			backEnd.glowMaskWritten = true;
			if( msaaActive && globalFramebuffers.msaaGlowMask != NULL )
			{
				if( !backEnd.msaaGlowMaskCleared )
				{
					backEnd.msaaGlowMaskCleared = true;
					commandList->clearTextureFloat( globalFramebuffers.msaaGlowMask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
				}
			}
			else if( globalImages->glowMaskImage != NULL )
			{
				if( !backEnd.glowMaskCleared )
				{
					backEnd.glowMaskCleared = true;
					commandList->clearTextureFloat( globalImages->glowMaskImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
				}
			}
			for( int idx = 0; idx < m_AlphaDraws.Num(); idx++ )
			{
				if( m_AlphaDraws[idx].glowPasses )
				{
					const idScreenRect r = AvboitStageGlowRect( viewDef, m_AlphaDraws[idx].surf );
					if( !r.IsEmpty() )
					{
						backEnd.glowMaskRect.Union( r );
					}
				}
			}
		}

		const bool compUseGlow = backEnd.glowGateView && ( alphaNeedGlow || backEnd.glowMaskWritten )
								 && ( msaaActive ? ( globalFramebuffers.msaaGlowFBO != NULL && globalFramebuffers.msaaGlowMask != NULL )
												 : ( globalFramebuffers.hdrGlowFBO != NULL && globalImages->glowMaskImage != NULL ) );
		nvrhi::FramebufferHandle compFBO = GetOrCreateCompFBO( msaaActive, compUseGlow );
		if( compFBO )
		{
			nvrhi::IGraphicsPipeline* compPSO = GetOrCreateCompositePipeline( compUseGlow, msaaDepthActive, compFBO );
			if( compPSO )
			{
				nvrhi::BindingSetDesc compSetDesc;
				compSetDesc.bindings.push_back( nvrhi::BindingSetItem::PushConstants( 0, sizeof( AvboitCompositeCB ) ) );
				compSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 0, m_AccumColor ) );
				compSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 1, m_AccumWeight ) );
				compSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 2, m_Transmittance ) );
				compSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 3, m_Extinction ) );
				if( compUseGlow )
				{
					compSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 4, ( alphaNeedGlow && m_AccumGlow ) ? m_AccumGlow.Get() : blackTex ) );
				}
				compSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 5, ( needAccumDepth && m_AccumDepth ) ? m_AccumDepth.Get() : blackTex ) );
				compSetDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 6, msaaActive ? globalFramebuffers.msaaDepth : currentDepthTex ) );
				compSetDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 0, m_LinearClamp ) );

				const int compG = compUseGlow ? 1 : 0;
				const int compM = msaaDepthActive ? 1 : 0;
				nvrhi::BindingSetHandle compSet = backEnd.bindingCache.GetOrCreateBindingSet( compSetDesc, m_CompLayouts[compG][compM] );
				if( compSet )
				{
					AvboitCompositeCB compCB = {};
					compCB.viewOrigin[0] = vpX;
					compCB.viewOrigin[1] = vpY;
					compCB.sampleCount = ( int32_t )sampleCount;
					compCB.debugMode = idMath::ClampInt( 0, 4, r_particleOITDebug.GetInteger() );
					compCB.uvScale[0] = ( float )vpW / ( 8.0f * ( float )m_AllocGridW );
					compCB.uvScale[1] = ( float )vpH / ( 8.0f * ( float )m_AllocGridH );
					compCB.hasAccumGlow = alphaNeedGlow ? 1.0f : 0.0f;
					compCB.hasTransmittance = 1.0f;
					compCB.invViewSize[0] = 1.0f / ( float )vpW;
					compCB.invViewSize[1] = 1.0f / ( float )vpH;
					compCB.viewGridSize[0] = ( uint32_t )m_LastGridW;
					compCB.viewGridSize[1] = ( uint32_t )m_LastGridH;
					compCB.uvClampMin[0] = 0.5f / ( float )m_AllocGridW;
					compCB.uvClampMin[1] = 0.5f / ( float )m_AllocGridH;
					compCB.uvClampMax[0] = ( ( float )m_LastGridW - 0.5f ) / ( float )m_AllocGridW;
					compCB.uvClampMax[1] = ( ( float )m_LastGridH - 0.5f ) / ( float )m_AllocGridH;
					compCB.accumSize[0] = ( uint32_t )accumW;
					compCB.accumSize[1] = ( uint32_t )accumH;
					compCB.isHalfRes = halfRes ? 1u : 0u;
					compCB.pad0 = 0u;

					nvrhi::GraphicsState state;
					state.pipeline = compPSO;
					state.framebuffer = compFBO;
					state.bindings = { compSet };
					state.viewport.addViewport( fullViewport );
					state.viewport.addScissorRect( viewScissor );
					commandList->setGraphicsState( state );
					commandList->setPushConstants( &compCB, sizeof( compCB ) );
					commandList->draw( nvrhi::DrawArguments().setVertexCount( 3 ).setInstanceCount( 1 ) );

					if( backEnd.concurrencyStats )
					{
						backEnd.pc.passDraws[backEnd.currentPass]++;
					}
				}
			}
		}
	}

	if( hasAdditiveBg )
	{
		RenderAdditiveList( commandList, viewDef, m_AdditiveDrawsBg, anyAddBgGlow,
							froxelFogActive, softDepthValid, msaaActive, fullViewport, viewScissor );
	}
	else if( hasAlpha )
	{
		Framebuffer* restoreFB = msaaActive ? globalFramebuffers.msaaFBO : globalFramebuffers.hdrFBO;
		if( restoreFB != NULL )
		{
			restoreFB->Bind();
		}
		backEnd.ResetViewportAndScissorToDefaultCamera( viewDef );
		backEnd.ResetGraphicsStateCache();
	}
	else
	{
		// Foreground-only view: m_ViewCB & m_DrawsBuffer uploaded; defer rendering until RenderAdditiveForeground().
		backEnd.ResetGraphicsStateCache();
	}

	m_SawAnyDrawThisFrame = true;
	m_IdleFrames = 0;

	renderLog.CloseBlock();
	return true;
}

void AvboitPass::RenderAdditiveList( nvrhi::ICommandList* commandList,
									 const viewDef_t* viewDef,
									 const idList<avboitDrawEntry_t, TAG_RENDER>& entries,
									 bool anyGlow,
									 bool froxelFogActive,
									 bool softDepthValid,
									 bool msaaActive,
									 const nvrhi::Viewport& fullViewport,
									 const nvrhi::Rect& viewScissor )
{
	if( entries.Num() == 0 || commandList == nullptr || viewDef == NULL )
	{
		return;
	}
	nvrhi::ITexture* blackTex = ( globalImages->blackImage != NULL ) ? globalImages->blackImage->GetTextureHandle().Get() : NULL;
	if( blackTex == NULL )
	{
		return;
	}

	const bool addUseGlow = backEnd.glowGateView && anyGlow
							&& ( msaaActive ? ( globalFramebuffers.msaaGlowFBO != NULL && globalFramebuffers.msaaGlowMask != NULL )
											: ( globalFramebuffers.hdrGlowFBO != NULL && globalImages->glowMaskImage != NULL ) );
	if( addUseGlow )
	{
		backEnd.glowMaskWritten = true;
		if( msaaActive && globalFramebuffers.msaaGlowMask != NULL )
		{
			if( !backEnd.msaaGlowMaskCleared )
			{
				backEnd.msaaGlowMaskCleared = true;
				commandList->clearTextureFloat( globalFramebuffers.msaaGlowMask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
			}
		}
		else if( globalImages->glowMaskImage != NULL )
		{
			if( !backEnd.glowMaskCleared )
			{
				backEnd.glowMaskCleared = true;
				commandList->clearTextureFloat( globalImages->glowMaskImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
			}
		}
		for( int idx = 0; idx < entries.Num(); idx++ )
		{
			if( entries[idx].glowPasses )
			{
				const idScreenRect r = AvboitStageGlowRect( viewDef, entries[idx].surf );
				if( !r.IsEmpty() )
				{
					backEnd.glowMaskRect.Union( r );
				}
			}
		}
	}

	Framebuffer* addTargetFB = addUseGlow
							 ? ( msaaActive ? globalFramebuffers.msaaGlowFBO : globalFramebuffers.hdrGlowFBO )
							 : ( msaaActive ? globalFramebuffers.msaaFBO : globalFramebuffers.hdrFBO );
	if( addTargetFB != NULL && addTargetFB->GetApiObject() != NULL )
	{
		addTargetFB->Bind();

		// Pass 4b attaches hdrFBO/msaaFBO depth; read Hi-Z mip 0 (or black dummy if off) so _currentDepth has no DSV+SRV hazard.
		nvrhi::ITexture* addSoftDepthTex = ( softDepthValid && globalImages->hierarchicalZbufferImage != NULL && globalImages->hierarchicalZbufferImage->GetTextureHandle() )
										   ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get()
										   : blackTex;
		nvrhi::ITexture* transTex = GetTransmittanceOrDummy();
		const int addF = froxelFogActive ? 1 : 0;
		nvrhi::IFramebuffer* fbObj = addTargetFB->GetApiObject();
		nvrhi::BindingLayoutHandle layout = m_AddLayouts[addF];

		nvrhi::IBuffer* prevVB = nullptr;
		nvrhi::IBuffer* prevIB = nullptr;
		nvrhi::Format prevIdxFmt = nvrhi::Format::UNKNOWN;
		nvrhi::IGraphicsPipeline* prevPSO = nullptr;
		nvrhi::IBindingSet* prevSet = nullptr;
		nvrhi::Rect prevScissor( -1, -1, -1, -1 );
		bool needGraphicsState = true;

		for( int idx = 0; idx < entries.Num(); idx++ )
		{
			const avboitDrawEntry_t& entry = entries[idx];
			const drawSurf_t* surf = entry.surf;

			nvrhi::IBuffer* vb = nullptr;
			nvrhi::IBuffer* ib = nullptr;
			uint vOff = 0;
			uint iOff = 0;
			nvrhi::Format idxFmt = nvrhi::Format::R16_UINT;
			if( !backEnd.ResolveDrawSurfBuffers( surf, vb, vOff, ib, iOff, idxFmt ) )
			{
				continue;
			}

			nvrhi::IGraphicsPipeline* pso = GetOrCreateAdditivePipeline( froxelFogActive, addUseGlow, msaaActive, entry.cullIdx, fbObj );
			if( !pso )
			{
				continue;
			}

			nvrhi::BindingSetDesc setDesc;
			setDesc.bindings.push_back( nvrhi::BindingSetItem::ConstantBuffer( 0, m_ViewCB ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, m_DrawsBuffer ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 1, entry.imageTex ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 2, addSoftDepthTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 3, transTex ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 0, entry.imageSampler ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 1, m_LinearClamp ) );
			if( froxelFogActive )
			{
				setDesc.bindings.push_back( nvrhi::BindingSetItem::ConstantBuffer( 1, backEnd.froxelFogParms ) );
				setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 15, backEnd.froxelVolume ) );
				setDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 5, m_LinearClamp ) );
			}
			setDesc.bindings.push_back( nvrhi::BindingSetItem::PushConstants( 2, sizeof( AvboitPushCB ) ) );

			nvrhi::BindingSetHandle bset = backEnd.bindingCache.GetOrCreateBindingSet( setDesc, layout );
			if( !bset )
			{
				continue;
			}

			nvrhi::Rect scissor = viewScissor;
			if( r_useScissor.GetBool() && !entry.scissorRect.IsEmpty() )
			{
				const int x0 = idMath::ClampInt( viewScissor.minX, viewScissor.maxX - 1, viewDef->viewport.x1 + entry.scissorRect.x1 );
				const int y0 = idMath::ClampInt( viewScissor.minY, viewScissor.maxY - 1, viewDef->viewport.y2 - entry.scissorRect.y2 );
				const int x1 = idMath::ClampInt( x0 + 1, viewScissor.maxX, viewDef->viewport.x1 + entry.scissorRect.x2 + 1 );
				const int y1 = idMath::ClampInt( y0 + 1, viewScissor.maxY, viewDef->viewport.y2 - entry.scissorRect.y1 + 1 );
				scissor = nvrhi::Rect( x0, x1, y0, y1 );
			}

			const uint vbAlign = ( ( vOff % sizeof( idDrawVert ) ) == 0 ) ? 0u : vOff;
			const uint startVtx = ( vbAlign == 0u ) ? ( vOff / ( uint )sizeof( idDrawVert ) ) : 0u;
			const uint idxStride = ( idxFmt == nvrhi::Format::R32_UINT ) ? 4u : ( uint )sizeof( triIndex_t );
			const uint ibAlign = ( ( iOff % idxStride ) == 0 ) ? 0u : iOff;
			const uint startIdx = ( ibAlign == 0u ) ? ( iOff / idxStride ) : 0u;

			if( needGraphicsState || vbAlign != 0u || ibAlign != 0u
				|| prevVB != vb || prevIB != ib || prevIdxFmt != idxFmt
				|| prevPSO != pso || prevSet != bset.Get()
				|| scissor.minX != prevScissor.minX || scissor.maxX != prevScissor.maxX
				|| scissor.minY != prevScissor.minY || scissor.maxY != prevScissor.maxY )
			{
				nvrhi::GraphicsState state;
				state.pipeline = pso;
				state.framebuffer = fbObj;
				state.bindings = { bset };
				state.vertexBuffers = { { vb, 0, vbAlign } };
				state.indexBuffer = { ib, idxFmt, ibAlign };
				state.viewport.addViewport( fullViewport );
				state.viewport.addScissorRect( scissor );
				commandList->setGraphicsState( state );

				prevVB = ( vbAlign == 0u ) ? vb : nullptr;
				prevIB = ( ibAlign == 0u ) ? ib : nullptr;
				prevIdxFmt = idxFmt;
				prevPSO = pso;
				prevSet = bset.Get();
				prevScissor = scissor;
				needGraphicsState = ( vbAlign != 0u || ibAlign != 0u );
			}

			AvboitPushCB pushCB;
			pushCB.drawIndex = ( uint32_t )entry.drawDataIndex;
			pushCB.passMode = 2u;
			pushCB.pad0 = 0u;
			pushCB.pad1 = 0u;
			commandList->setPushConstants( &pushCB, sizeof( pushCB ) );

			nvrhi::DrawArguments args;
			args.vertexCount = ( uint32_t )surf->numIndexes;
			args.startIndexLocation = startIdx;
			args.startVertexLocation = startVtx;
			commandList->drawIndexed( args );

			backEnd.pc.c_drawElements++;
			backEnd.pc.c_drawIndexes += surf->numIndexes;
			if( backEnd.concurrencyStats )
			{
				backEnd.pc.passDraws[backEnd.currentPass]++;
			}
		}
	}

	Framebuffer* restoreFB = msaaActive ? globalFramebuffers.msaaFBO : globalFramebuffers.hdrFBO;
	if( restoreFB != NULL )
	{
		restoreFB->Bind();
	}
	backEnd.ResetViewportAndScissorToDefaultCamera( viewDef );
	backEnd.ResetGraphicsStateCache();
}

void AvboitPass::RenderAdditiveForeground( nvrhi::ICommandList* commandList,
										   const viewDef_t* viewDef )
{
	if( !m_FgReady || m_AdditiveDrawsFg.Num() == 0 || commandList == nullptr || viewDef == NULL )
	{
		m_FgReady = false;
		return;
	}

	OPTICK_GPU_EVENT( "AVBOIT_AdditiveForeground" );
	renderLog.OpenBlock( "AVBOIT_AdditiveForeground", colorMagenta );
	RenderAdditiveList( commandList, viewDef, m_AdditiveDrawsFg, m_FgAnyGlow,
						m_FgFroxelFogActive, m_FgSoftDepthValid, m_FgMsaaActive,
						m_FgViewport, m_FgViewScissor );
	renderLog.CloseBlock();

	m_FgReady = false;
	m_AdditiveDrawsFg.SetNum( 0 );
}

void AvboitPass::ReleaseImages()
{
	m_IdleAlphaFrames = 0;
	m_IdleFrames = 0;
	m_SawAlphaThisFrame = false;
	m_SawAnyDrawThisFrame = false;

	const bool hadResources = ( m_SplatDummy || m_Extinction || m_Transmittance
								|| m_DummyTransmittance || m_DummyExtinction
								|| m_AccumColor || m_AccumWeight || m_AccumGlow || m_AccumDepth || m_MsaaFarDepth
								|| m_DrawsBuffer || m_SplatFBO || m_MsaaFarDepthFBO
								|| m_CompHdrFBO || m_CompHdrGlowFBO || m_CompMsaaFBO || m_CompMsaaGlowFBO
								|| m_AccumFBOs[0][0] || m_AccumFBOs[0][1] || m_AccumFBOs[1][0] || m_AccumFBOs[1][1] );

	if( !hadResources )
	{
		m_HasAlphaThisView = false;
		m_ActiveForView = false;
		return;
	}

	nvrhi::IResource* const oldResources[] =
	{
		m_SplatDummy.Get(),
		m_Extinction.Get(),
		m_Transmittance.Get(),
		m_DummyTransmittance.Get(),
		m_DummyExtinction.Get(),
		m_AccumColor.Get(),
		m_AccumWeight.Get(),
		m_AccumGlow.Get(),
		m_AccumDepth.Get(),
		m_MsaaFarDepth.Get(),
		m_DrawsBuffer.Get()
	};

	m_SplatDummy = nullptr;
	m_Extinction = nullptr;
	m_Transmittance = nullptr;
	m_DummyTransmittance = nullptr;
	m_DummyExtinction = nullptr;
	m_AccumColor = nullptr;
	m_AccumWeight = nullptr;
	m_AccumGlow = nullptr;
	m_AccumDepth = nullptr;
	m_MsaaFarDepth = nullptr;
	m_DrawsBuffer = nullptr;

	m_SplatFBO = nullptr;
	m_MsaaFarDepthFBO = nullptr;
	for( int g = 0; g < 2; g++ )
	{
		for( int m = 0; m < 2; m++ )
		{
			m_AccumFBOs[g][m] = nullptr;
		}
	}

	m_CompHdrFBO = nullptr;
	m_CompHdrGlowFBO = nullptr;
	m_CompMsaaFBO = nullptr;
	m_CompMsaaGlowFBO = nullptr;

	m_AllocHalfRes = false;
	m_AllocWidth = 0;
	m_AllocHeight = 0;
	m_AllocGridW = 0;
	m_AllocGridH = 0;
	m_DrawsCapacity = 0;
	m_HasAlphaThisView = false;
	m_ActiveForView = false;
	m_FgReady = false;
	m_AdditiveDrawsBg.SetNum( 0 );
	m_AdditiveDrawsFg.SetNum( 0 );

	// WP-SFX5 (F2 P0-9): preserve compiled AVBOIT PSOs across idle release and level loads!
	// ClearPipelines() is only invoked from ~AvboitPass() / ResetPipelines() / ClearCaches(false).
	for( nvrhi::IResource* res : oldResources )
	{
		if( res != nullptr )
		{
			backEnd.EraseBindingCacheReferencing( res );
		}
	}
	backEnd.ResetGraphicsStateCache();
}

void AvboitPass::ResetForLevelLoad()
{
	// Release cached external composite FBOs (rebuilt lazily on demand) and transient state while keeping all PSOs
	m_CompHdrFBO = nullptr;
	m_CompHdrGlowFBO = nullptr;
	m_CompMsaaFBO = nullptr;
	m_CompMsaaGlowFBO = nullptr;
	m_HasAlphaThisView = false;
	m_ActiveForView = false;
	m_SawAlphaThisFrame = false;
	m_SawAnyDrawThisFrame = false;
	m_FgReady = false;
	m_AdditiveDrawsBg.SetNum( 0 );
	m_AdditiveDrawsFg.SetNum( 0 );
}

void AvboitPass::WarmUpPipelines( bool useMsaa,
								  bool useFog,
								  nvrhi::IFramebuffer* compFbNoGlow,
								  nvrhi::IFramebuffer* compFbGlow,
								  nvrhi::IFramebuffer* addFbNoGlow,
								  nvrhi::IFramebuffer* addFbGlow,
								  bool addReversed )
{
	if( !IsSupported() || !m_Device )
	{
		return;
	}

	EnsureIntegratePipeline();

	// Construct temporary 1x1 format-only dummy textures/FBOs so PSO warmup allocates zero full-res VRAM
	auto makeDummyRT = [&]( nvrhi::Format fmt, const char* name, nvrhi::ResourceStates state ) -> nvrhi::TextureHandle
	{
		nvrhi::TextureDesc desc;
		desc.width = 1u;
		desc.height = 1u;
		desc.format = fmt;
		desc.isRenderTarget = true;
		desc.initialState = state;
		desc.keepInitialState = true;
		desc.debugName = name;
		return m_Device->createTexture( desc );
	};

	nvrhi::TextureHandle dummySplat = makeDummyRT( nvrhi::Format::R8_UNORM, "_avboitWarmSplat", nvrhi::ResourceStates::RenderTarget );
	nvrhi::FramebufferHandle dummySplatFBO = dummySplat ? m_Device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( dummySplat ) ) : nullptr;
	if( dummySplatFBO )
	{
		for( int c = 0; c < 3; c++ )
		{
			GetOrCreateSplatPipelineForFB( c, dummySplatFBO );
		}
	}

	nvrhi::TextureHandle dummyFarDepth = makeDummyRT( nvrhi::Format::D32, "_avboitWarmFarDepth", nvrhi::ResourceStates::DepthWrite );
	nvrhi::FramebufferHandle dummyFarDepthFBO = dummyFarDepth ? m_Device->createFramebuffer( nvrhi::FramebufferDesc().setDepthAttachment( dummyFarDepth ) ) : nullptr;
	if( dummyFarDepthFBO )
	{
		EnsureMsaaDepthPipelineForFB( useMsaa, dummyFarDepthFBO );
	}

	nvrhi::TextureHandle dummyAccumColor = makeDummyRT( nvrhi::Format::RGBA16_FLOAT, "_avboitWarmAccumColor", nvrhi::ResourceStates::RenderTarget );
	nvrhi::TextureHandle dummyAccumWeight = makeDummyRT( nvrhi::Format::R16_FLOAT, "_avboitWarmAccumWeight", nvrhi::ResourceStates::RenderTarget );
	nvrhi::TextureHandle dummyAccumGlow = makeDummyRT( nvrhi::Format::RG16_FLOAT, "_avboitWarmAccumGlow", nvrhi::ResourceStates::RenderTarget );
	nvrhi::TextureHandle dummyAccumDepth = makeDummyRT( m_AccumDepthFormat, "_avboitWarmAccumDepth", nvrhi::ResourceStates::RenderTarget );

	if( dummyAccumColor && dummyAccumWeight && dummyAccumGlow && dummyAccumDepth && dummyFarDepth )
	{
		const int maxFog = useFog ? 1 : 0;
		const int mIdx = ( useMsaa || r_particleOITHalfRes.GetBool() ) ? 1 : 0;
		for( int g = 0; g < 2; g++ )
		{
			nvrhi::FramebufferDesc fbDesc;
			fbDesc.addColorAttachment( dummyAccumColor );
			fbDesc.addColorAttachment( dummyAccumWeight );
			if( g != 0 )
			{
				fbDesc.addColorAttachment( dummyAccumGlow );
			}
			if( mIdx != 0 )
			{
				fbDesc.addColorAttachment( dummyAccumDepth );
				fbDesc.setDepthAttachment( dummyFarDepth );
			}
			nvrhi::FramebufferHandle dummyAccumFBO = m_Device->createFramebuffer( fbDesc );
			if( !dummyAccumFBO )
			{
				continue;
			}
			for( int f = 0; f <= maxFog; f++ )
			{
				for( int c = 0; c < 3; c++ )
				{
					GetOrCreateAccumPipelineForFB( g != 0, mIdx != 0, f != 0, c, dummyAccumFBO );
				}
			}
		}
	}

	if( compFbNoGlow )
	{
		GetOrCreateCompositePipeline( false, useMsaa, compFbNoGlow );
	}
	if( compFbGlow )
	{
		GetOrCreateCompositePipeline( true, useMsaa, compFbGlow );
	}

	const int maxFog = useFog ? 1 : 0;
	const int revInt = addReversed ? 1 : 0;
	for( int f = 0; f <= maxFog; f++ )
	{
		for( int c = 0; c < 3; c++ )
		{
			if( addFbNoGlow )
			{
				GetOrCreateAdditivePipeline( f != 0, false, useMsaa, c, addFbNoGlow, revInt );
			}
			if( addFbGlow )
			{
				GetOrCreateAdditivePipeline( f != 0, true, useMsaa, c, addFbGlow, revInt );
			}
		}
	}
}

void AvboitPass::ClearPipelines()
{
	m_IntegratePipeline = nullptr;
	m_MsaaDepthPipe[0] = nullptr;
	m_MsaaDepthPipe[1] = nullptr;
	for( int c = 0; c < 3; c++ )
	{
		m_SplatPipelines[c] = nullptr;
	}
	for( int g = 0; g < 2; g++ )
	{
		for( int m = 0; m < 2; m++ )
		{
			m_CompPipelines[g][m] = nullptr;
			m_CompPipeSampleCount[g][m] = 0u;
			m_CompPipeColorFmt[g][m] = nvrhi::Format::UNKNOWN;
			for( int f = 0; f < 2; f++ )
			{
				for( int c = 0; c < 3; c++ )
				{
					m_AccumPipelines[g][m][f][c] = nullptr;
					m_AddPipelines[g][m][f][c] = nullptr;
					m_AddPipeSampleCount[g][m][f][c] = 0u;
					m_AddPipeReversed[g][m][f][c] = false;
					m_AddPipeColorFmt[g][m][f][c] = nvrhi::Format::UNKNOWN;
				}
			}
		}
	}
}

void AvboitPass::ResetPipelines()
{
	ClearPipelines();
	if( m_Device )
	{
		LoadShaders();
	}
}

int64 AvboitPass::HeldBytes() const
{
	int64 total = 0;
	if( m_SplatDummy )
	{
		const nvrhi::TextureDesc& d = m_SplatDummy->getDesc();
		total += ( int64 )d.width * ( int64 )d.height * 1;
	}
	if( m_Extinction )
	{
		const nvrhi::TextureDesc& d = m_Extinction->getDesc();
		total += ( int64 )d.width * ( int64 )d.height * ( int64 )d.depth * 4;
	}
	if( m_Transmittance )
	{
		const nvrhi::TextureDesc& d = m_Transmittance->getDesc();
		total += ( int64 )d.width * ( int64 )d.height * ( int64 )d.depth * 2;
	}
	if( m_DummyTransmittance )
	{
		total += 2;
	}
	if( m_DummyExtinction )
	{
		total += 4;
	}
	if( m_AccumColor )
	{
		const nvrhi::TextureDesc& d = m_AccumColor->getDesc();
		total += ( int64 )d.width * ( int64 )d.height * 8;
	}
	if( m_AccumWeight )
	{
		const nvrhi::TextureDesc& d = m_AccumWeight->getDesc();
		total += ( int64 )d.width * ( int64 )d.height * 2;
	}
	if( m_AccumGlow )
	{
		const nvrhi::TextureDesc& d = m_AccumGlow->getDesc();
		total += ( int64 )d.width * ( int64 )d.height * 4;
	}
	if( m_AccumDepth )
	{
		const nvrhi::TextureDesc& d = m_AccumDepth->getDesc();
		const int64 bpp = ( d.format == nvrhi::Format::R32_FLOAT ) ? 4 : 2;
		total += ( int64 )d.width * ( int64 )d.height * bpp;
	}
	if( m_MsaaFarDepth )
	{
		const nvrhi::TextureDesc& d = m_MsaaFarDepth->getDesc();
		total += ( int64 )d.width * ( int64 )d.height * 4;
	}
	if( m_DrawsBuffer )
	{
		total += ( int64 )m_DrawsBuffer->getDesc().byteSize;
	}
	return total;
}

void AvboitPass::PrintImages() const
{
	int count = 0;
	int64 total = 0;

	if( m_SplatDummy )
	{
		const nvrhi::TextureDesc& d = m_SplatDummy->getDesc();
		const int64 b = ( int64 )d.width * ( int64 )d.height * 1;
		common->Printf( "avboitImages: _avboitSplatDummy         %5u x %5u, %.2f MB\n", d.width, d.height, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_Extinction )
	{
		const nvrhi::TextureDesc& d = m_Extinction->getDesc();
		const int64 b = ( int64 )d.width * ( int64 )d.height * ( int64 )d.depth * 4;
		common->Printf( "avboitImages: _avboitExtinction         %4u x %4u x %3u (R32_UINT), %.2f MB\n", d.width, d.height, d.depth, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_Transmittance )
	{
		const nvrhi::TextureDesc& d = m_Transmittance->getDesc();
		const int64 b = ( int64 )d.width * ( int64 )d.height * ( int64 )d.depth * 2;
		common->Printf( "avboitImages: _avboitTransmittance      %4u x %4u x %3u (R16F), %.2f MB\n", d.width, d.height, d.depth, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_AccumColor )
	{
		const nvrhi::TextureDesc& d = m_AccumColor->getDesc();
		const int64 b = ( int64 )d.width * ( int64 )d.height * 8;
		common->Printf( "avboitImages: _avboitAccumColor         %5u x %5u (RGBA16F), %.2f MB\n", d.width, d.height, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_AccumWeight )
	{
		const nvrhi::TextureDesc& d = m_AccumWeight->getDesc();
		const int64 b = ( int64 )d.width * ( int64 )d.height * 2;
		common->Printf( "avboitImages: _avboitAccumWeight        %5u x %5u (R16F), %.2f MB\n", d.width, d.height, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_AccumGlow )
	{
		const nvrhi::TextureDesc& d = m_AccumGlow->getDesc();
		const int64 b = ( int64 )d.width * ( int64 )d.height * 4;
		common->Printf( "avboitImages: _avboitAccumGlow          %5u x %5u (RG16F), %.2f MB\n", d.width, d.height, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_AccumDepth )
	{
		const nvrhi::TextureDesc& d = m_AccumDepth->getDesc();
		const int64 bpp = ( d.format == nvrhi::Format::R32_FLOAT ) ? 4 : 2;
		const int64 b = ( int64 )d.width * ( int64 )d.height * bpp;
		common->Printf( "avboitImages: _avboitAccumDepth         %5u x %5u (%s), %.2f MB\n", d.width, d.height,
						( d.format == nvrhi::Format::R32_FLOAT ) ? "R32F" : "R16F", b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_MsaaFarDepth )
	{
		const nvrhi::TextureDesc& d = m_MsaaFarDepth->getDesc();
		const int64 b = ( int64 )d.width * ( int64 )d.height * 4;
		common->Printf( "avboitImages: _avboitMsaaFarDepth       %5u x %5u (D32), %.2f MB\n", d.width, d.height, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	if( m_DrawsBuffer )
	{
		const int64 b = ( int64 )m_DrawsBuffer->getDesc().byteSize;
		common->Printf( "avboitImages: AvboitDrawsBuffer         %u bytes (%i slots), %.2f MB\n", ( unsigned )b, m_DrawsCapacity, b / ( 1024.0 * 1024.0 ) );
		total += b;
		count++;
	}
	common->Printf( "avboitImages: %i resources, %.2f MB held ( alloc %i x %i, grid %i x %i x %i, supported=%i )\n",
					count, total / ( 1024.0 * 1024.0 ), m_AllocWidth, m_AllocHeight, m_AllocGridW, m_AllocGridH, AVBOIT_SLICES, IsSupported() ? 1 : 0 );
}

void AvboitPass::ImagesCommand()
{
	if( s_AvboitInstance == NULL )
	{
		common->Printf( "avboitImages: no AVBOIT pass ( r_particleOIT %i ): 0 resources, 0.00 MB held\n", r_particleOIT.GetInteger() );
	}
	else
	{
		s_AvboitInstance->PrintImages();
	}
}

CONSOLE_COMMAND_SHIP( avboitImages, "prints AVBOIT particle OIT buffers/images held in VRAM and their byte sum", NULL )
{
	AvboitPass::ImagesCommand();
}
