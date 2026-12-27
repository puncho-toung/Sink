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
#include "FrostPass.h"

FrostPass::FrostPass( nvrhi::IDevice* device, CommonRenderPasses* commonPasses )
	: m_Device( device )
	, m_CommonPasses( commonPasses )
	, m_ChainFormat( nvrhi::Format::RGBA16_FLOAT )
	, m_Dead( false )
	, m_ChainFresh( false )
	, m_UsedThisFrame( false )
	, m_IdleFrames( 0 )
	, m_SrcTexW( 0 )
	, m_SrcTexH( 0 )
	, m_CachedSource( NULL )
	, m_CachedDepth( NULL )
{
	for( int m = 0; m < FROST_MIP_LEVELS; m++ )
	{
		m_MipW[m] = 0;
		m_MipH[m] = 0;
	}

	const nvrhi::FormatSupport required = nvrhi::FormatSupport::Texture
										  | nvrhi::FormatSupport::RenderTarget
										  | nvrhi::FormatSupport::ShaderSample;
	if( ( m_Device->queryFormatSupport( nvrhi::Format::R11G11B10_FLOAT ) & required ) == required )
	{
		m_ChainFormat = nvrhi::Format::R11G11B10_FLOAT;
	}

	const idList<shaderMacro_t> firstMacros = { { "FIRST", "1" } };
	const idList<shaderMacro_t> downMacros = { { "FIRST", "0" } };
	m_FirstPS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/frost_down", SHADER_STAGE_FRAGMENT, "_first", firstMacros, true, LAYOUT_DRAW_VERT ) );
	m_DownPS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/frost_down", SHADER_STAGE_FRAGMENT, "", downMacros, true, LAYOUT_DRAW_VERT ) );
	m_VS = renderProgManager.GetProgramInfo( BUILTIN_TONEMAPPING ).vs;

	nvrhi::BindingLayoutDesc firstLayoutDesc;
	firstLayoutDesc.visibility = nvrhi::ShaderType::Pixel;
	firstLayoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( FrostDownConstants ) ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
		nvrhi::BindingLayoutItem::Sampler( 0 )
	};
	m_FirstLayout = m_Device->createBindingLayout( firstLayoutDesc );

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Pixel;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( FrostDownConstants ) ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Sampler( 0 )
	};
	m_Layout = m_Device->createBindingLayout( layoutDesc );

	if( !m_VS || !m_FirstPS || !m_DownPS || !m_FirstLayout || !m_Layout )
	{
		m_Dead = true;
		common->Warning( "FrostPass: missing frost shaders or layout; frosted refraction disabled" );
	}
}

FrostPass::~FrostPass()
{
	ReleaseChain( false );
}

void FrostPass::ReleaseChain( bool dropBackendBindings )
{
	nvrhi::ITexture* oldTex = m_Texture.Get();
	m_FirstSet.Reset();
	m_CachedSource = NULL;
	m_CachedDepth = NULL;
	for( int m = 0; m < FROST_MIP_LEVELS - 1; m++ )
	{
		m_DownSets[m].Reset();
	}
	for( int m = 0; m < FROST_MIP_LEVELS; m++ )
	{
		m_Frames[m].Reset();
		m_MipW[m] = 0;
		m_MipH[m] = 0;
	}
	m_Texture.Reset();
	m_SrcTexW = 0;
	m_SrcTexH = 0;
	m_ChainFresh = false;
	m_IdleFrames = 0;
	if( oldTex != nullptr && dropBackendBindings )
	{
		backEnd.EraseBindingCacheReferencing( oldTex );
		backEnd.ResetGraphicsStateCache();
	}
}

void FrostPass::ReleaseImages()
{
	if( !m_Texture && !m_FirstSet && !m_Frames[0] )
	{
		m_IdleFrames = 0;
		return;
	}
	ReleaseChain( true );
}

void FrostPass::ResetForLevelLoad()
{
	// WP-SFX5 (P0-8): clear external binding set & raw input pointers while preserving compiled Frost PSOs
	m_FirstSet.Reset();
	m_CachedSource = NULL;
	m_CachedDepth = NULL;
	m_UsedThisFrame = false;
	m_IdleFrames = 0;
}

void FrostPass::WarmUpPipelines()
{
	if( m_Dead || !m_Device )
	{
		return;
	}
	bool needPipelines = ( !m_FirstPipeline );
	for( int m = 1; m < FROST_MIP_LEVELS && !needPipelines; m++ )
	{
		needPipelines = ( !m_DownPipelines[m - 1] );
	}
	if( !needPipelines )
	{
		return;
	}
	nvrhi::TextureDesc dummyDesc;
	dummyDesc.dimension = nvrhi::TextureDimension::Texture2D;
	dummyDesc.width = 1u;
	dummyDesc.height = 1u;
	dummyDesc.mipLevels = 1u;
	dummyDesc.format = m_ChainFormat;
	dummyDesc.isRenderTarget = true;
	dummyDesc.initialState = nvrhi::ResourceStates::RenderTarget;
	dummyDesc.keepInitialState = true;
	dummyDesc.debugName = "Frost/WarmDummy";
	nvrhi::TextureHandle dummyTex = m_Device->createTexture( dummyDesc );
	if( !dummyTex )
	{
		return;
	}
	nvrhi::FramebufferHandle dummyFB = m_Device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( dummyTex ) );
	if( !dummyFB )
	{
		return;
	}
	nvrhi::GraphicsPipelineDesc psoDesc;
	psoDesc.VS = m_VS;
	psoDesc.primType = nvrhi::PrimitiveType::TriangleStrip;
	psoDesc.renderState.rasterState.setCullNone();
	psoDesc.renderState.depthStencilState.depthTestEnable = false;
	psoDesc.renderState.depthStencilState.depthWriteEnable = false;
	psoDesc.renderState.depthStencilState.stencilEnable = false;
	psoDesc.bindingLayouts = { m_FirstLayout };
	if( !m_FirstPipeline )
	{
		psoDesc.PS = m_FirstPS;
		m_FirstPipeline = R_CreateGraphicsPipelineTimed( m_Device, psoDesc, dummyFB );
	}
	psoDesc.bindingLayouts = { m_Layout };
	psoDesc.PS = m_DownPS;
	for( int m = 1; m < FROST_MIP_LEVELS; m++ )
	{
		if( !m_DownPipelines[m - 1] )
		{
			m_DownPipelines[m - 1] = R_CreateGraphicsPipelineTimed( m_Device, psoDesc, dummyFB );
		}
	}
}

void FrostPass::BeginFrame()
{
	m_UsedThisFrame = false;
	m_IdleFrames = 0;
}

bool FrostPass::EnsureChain( int srcTexW, int srcTexH )
{
	if( m_Dead || srcTexW < 1 || srcTexH < 1 )
	{
		return false;
	}
	if( m_Texture != nullptr && srcTexW <= m_SrcTexW && srcTexH <= m_SrcTexH )
	{
		return true;
	}

	const int allocW = Max( srcTexW, m_SrcTexW );
	const int allocH = Max( srcTexH, m_SrcTexH );
	ReleaseImages();
	m_SrcTexW = allocW;
	m_SrcTexH = allocH;

	// Exact power-of-two sizing anchored at mip 2 so m_MipW[0]/m_MipW[1]/m_MipW[2] hold exact 4:2:1 ratios
	// and mip steps stay pixel-locked across non-multiple-of-8 viewports.
	m_MipW[FROST_MIP_LEVELS - 1] = Max( 1, ( allocW + 7 ) >> 3 );
	m_MipH[FROST_MIP_LEVELS - 1] = Max( 1, ( allocH + 7 ) >> 3 );
	for( int m = FROST_MIP_LEVELS - 2; m >= 0; m-- )
	{
		m_MipW[m] = m_MipW[m + 1] * 2;
		m_MipH[m] = m_MipH[m + 1] * 2;
	}

	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture2D;
	desc.width = m_MipW[0];
	desc.height = m_MipH[0];
	desc.mipLevels = FROST_MIP_LEVELS;
	desc.format = m_ChainFormat;
	desc.isRenderTarget = true;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	desc.debugName = "Frost/Chain";
	m_Texture = m_Device->createTexture( desc );
	if( !m_Texture )
	{
		common->Warning( "FrostPass: failed to allocate 3-mip frost chain (%d x %d)", m_MipW[0], m_MipH[0] );
		return false;
	}

	for( int m = 0; m < FROST_MIP_LEVELS; m++ )
	{
		nvrhi::FramebufferDesc fbDesc;
		fbDesc.addColorAttachment( nvrhi::FramebufferAttachment().setTexture( m_Texture ).setMipLevel( m ) );
		m_Frames[m] = m_Device->createFramebuffer( fbDesc );
		if( !m_Frames[m] )
		{
			ReleaseImages();
			m_SrcTexW = srcTexW;
			m_SrcTexH = srcTexH;
			return false;
		}
	}

	for( int m = 1; m < FROST_MIP_LEVELS; m++ )
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( FrostDownConstants ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, m_Texture, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( m - 1, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Sampler( 0, m_CommonPasses->m_LinearClampSampler )
		};
		m_DownSets[m - 1] = m_Device->createBindingSet( setDesc, m_Layout );
		if( !m_DownSets[m - 1] )
		{
			ReleaseImages();
			m_SrcTexW = srcTexW;
			m_SrcTexH = srcTexH;
			return false;
		}
	}

	bool needPipelines = ( !m_FirstPipeline );
	for( int m = 1; m < FROST_MIP_LEVELS && !needPipelines; m++ )
	{
		needPipelines = ( !m_DownPipelines[m - 1] );
	}
	if( needPipelines )
	{
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.VS = m_VS;
		psoDesc.primType = nvrhi::PrimitiveType::TriangleStrip;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.depthStencilState.depthTestEnable = false;
		psoDesc.renderState.depthStencilState.depthWriteEnable = false;
		psoDesc.renderState.depthStencilState.stencilEnable = false;
		psoDesc.bindingLayouts = { m_FirstLayout };
		if( !m_FirstPipeline )
		{
			psoDesc.PS = m_FirstPS;
			m_FirstPipeline = R_CreateGraphicsPipelineTimed( m_Device, psoDesc, m_Frames[0] );
		}
		psoDesc.bindingLayouts = { m_Layout };
		psoDesc.PS = m_DownPS;
		bool pipelinesReady = ( m_FirstPipeline != nullptr );
		for( int m = 1; m < FROST_MIP_LEVELS; m++ )
		{
			if( !m_DownPipelines[m - 1] )
			{
				m_DownPipelines[m - 1] = R_CreateGraphicsPipelineTimed( m_Device, psoDesc, m_Frames[m] );
			}
			if( !m_DownPipelines[m - 1] )
			{
				pipelinesReady = false;
			}
		}
		if( !pipelinesReady )
		{
			ReleaseImages();
			m_SrcTexW = srcTexW;
			m_SrcTexH = srcTexH;
			return false;
		}
	}

	m_ChainFresh = true;
	return true;
}

bool FrostPass::EnsureFirstSet( nvrhi::ITexture* sourceTexture, nvrhi::ITexture* depthTexture )
{
	if( m_FirstSet && m_CachedSource == sourceTexture && m_CachedDepth == depthTexture )
	{
		return true;
	}
	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::PushConstants( 0, sizeof( FrostDownConstants ) ),
		nvrhi::BindingSetItem::Texture_SRV( 0, sourceTexture ),
		nvrhi::BindingSetItem::Texture_SRV( 1, depthTexture, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
		nvrhi::BindingSetItem::Sampler( 0, m_CommonPasses->m_LinearClampSampler )
	};
	m_FirstSet = m_Device->createBindingSet( setDesc, m_FirstLayout );
	if( !m_FirstSet )
	{
		m_CachedSource = NULL;
		m_CachedDepth = NULL;
		return false;
	}
	m_CachedSource = sourceTexture;
	m_CachedDepth = depthTexture;
	return true;
}

void FrostPass::DrawMip( nvrhi::ICommandList* commandList,
						 nvrhi::IGraphicsPipeline* pipeline,
						 nvrhi::IBindingSet* bindingSet,
						 int mipIndex,
						 const nvrhi::Rect& scissor,
						 const FrostDownConstants& constants )
{
	const nvrhi::Viewport viewport( 0.0f, ( float )m_MipW[mipIndex], 0.0f, ( float )m_MipH[mipIndex], 0.0f, 1.0f );
	nvrhi::GraphicsState state;
	state.indexBuffer = {};
	state.pipeline = pipeline;
	state.framebuffer = m_Frames[mipIndex];
	state.bindings = { bindingSet };
	state.viewport.addViewport( viewport );
	state.viewport.addScissorRect( scissor );
	commandList->setGraphicsState( state );
	commandList->setPushConstants( &constants, sizeof( constants ) );
	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 4;
	commandList->draw( args );
	if( backEnd.concurrencyStats )
	{
		backEnd.pc.passDraws[backEnd.currentPass]++;
	}
}

nvrhi::ITexture* FrostPass::Render( nvrhi::ICommandList* commandList,
									const viewDef_t* viewDef,
									nvrhi::ITexture* sourceTexture,
									nvrhi::ITexture* depthTexture,
									const idScreenRect* scissorRect,
									idVec2& outValidMinUV,
									idVec2& outValidMaxUV,
									idVec2& outMip0InvSize,
									idVec2& outUvScale )
{
	outValidMinUV.Set( 0.0f, 0.0f );
	outValidMaxUV.Set( 1.0f, 1.0f );
	outMip0InvSize.Set( 0.0f, 0.0f );
	outUvScale.Set( 1.0f, 1.0f );

	if( commandList == NULL || viewDef == NULL || sourceTexture == NULL || m_CommonPasses == NULL )
	{
		return NULL;
	}

	const nvrhi::TextureDesc& srcDesc = sourceTexture->getDesc();
	const int srcW = ( int )srcDesc.width;
	const int srcH = ( int )srcDesc.height;

	// A-m2: verify single-sampled 2D depth texture matches source resolution before enabling depth-aware FIRST=1 filter.
	bool depthValid = false;
	nvrhi::ITexture* boundDepth = NULL;
	if( depthTexture != NULL )
	{
		const nvrhi::TextureDesc& depthDesc = depthTexture->getDesc();
		if( depthDesc.dimension == nvrhi::TextureDimension::Texture2D
				&& depthDesc.sampleCount <= 1 && ( int )depthDesc.width == srcW && ( int )depthDesc.height == srcH )
		{
			depthValid = true;
			boundDepth = depthTexture;
		}
	}
	if( boundDepth == NULL )
	{
		boundDepth = ( globalImages != NULL && globalImages->blackImage != NULL ) ? globalImages->blackImage->GetTextureHandle().Get() : sourceTexture;
	}

	if( !EnsureChain( srcW, srcH ) || !EnsureFirstSet( sourceTexture, boundDepth ) )
	{
		return NULL;
	}

	if( m_ChainFresh )
	{
		commandList->clearTextureFloat( m_Texture, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_ChainFresh = false;
	}

	int regX0 = idMath::ClampInt( 0, srcW - 1, viewDef->viewport.x1 );
	int regY0 = idMath::ClampInt( 0, srcH - 1, viewDef->viewport.y1 );
	int regX1 = idMath::ClampInt( regX0 + 1, srcW, viewDef->viewport.x2 + 1 );
	int regY1 = idMath::ClampInt( regY0 + 1, srcH, viewDef->viewport.y2 + 1 );

	// A-P1: restrict mip 0..2 downsample passes to the padded refract union rect (already clamped inside populated source rect).
	if( scissorRect != NULL && !scissorRect->IsEmpty() )
	{
		const int sx0 = idMath::ClampInt( regX0, regX1 - 1, ( int )scissorRect->x1 );
		const int sy0 = idMath::ClampInt( regY0, regY1 - 1, ( int )scissorRect->y1 );
		const int sx1 = idMath::ClampInt( sx0 + 1, regX1, ( int )scissorRect->x2 + 1 );
		const int sy1 = idMath::ClampInt( sy0 + 1, regY1, ( int )scissorRect->y2 + 1 );
		regX0 = sx0;
		regY0 = sy0;
		regX1 = sx1;
		regY1 = sy1;
	}

	const int vpX = regX0;
	const int vpY = regY0;
	const int vpW = regX1 - regX0;
	const int vpH = regY1 - regY0;

	int rx0[FROST_MIP_LEVELS], ry0[FROST_MIP_LEVELS], rx1[FROST_MIP_LEVELS], ry1[FROST_MIP_LEVELS];
	for( int m = 0; m < FROST_MIP_LEVELS; m++ )
	{
		const int roundMask = ( 1 << ( m + 1 ) ) - 1;
		rx0[m] = idMath::ClampInt( 0, m_MipW[m] - 1, vpX >> ( m + 1 ) );
		ry0[m] = idMath::ClampInt( 0, m_MipH[m] - 1, vpY >> ( m + 1 ) );
		rx1[m] = idMath::ClampInt( rx0[m] + 1, m_MipW[m], ( vpX + vpW + roundMask ) >> ( m + 1 ) );
		ry1[m] = idMath::ClampInt( ry0[m] + 1, m_MipH[m], ( vpY + vpH + roundMask ) >> ( m + 1 ) );
	}

	OPTICK_GPU_EVENT( "Frost_Prefilter" );
	renderLog.OpenBlock( "Frost_Prefilter" );

	// Mip 0: 16 integer Load taps with per-texel NaN/Inf/neg scrub + A-m2 depth/weapon rejection + WP-RR0 (T1.1) oblique depth decode.
	{
		const int fullVpX = viewDef->viewport.x1;
		const int fullVpY = viewDef->viewport.y1;
		const int fullVpW = Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
		const int fullVpH = Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );
		const float projX = viewDef->projectionMatrix[0 * 4 + 0];
		const float projY = viewDef->projectionMatrix[1 * 4 + 1];
		const float obliqueX = ( fabsf( projX ) > 1e-6f ) ? ( viewDef->projectionMatrix[0 * 4 + 2] / projX ) : 0.0f;
		const float obliqueY = ( fabsf( projY ) > 1e-6f ) ? ( viewDef->projectionMatrix[1 * 4 + 2] / projY ) : 0.0f;
		const float projZOffset = viewDef->projectionMatrix[2 * 4 + 2]
								  - obliqueX * viewDef->projectionMatrix[2 * 4 + 0]
								  - obliqueY * viewDef->projectionMatrix[2 * 4 + 1];
		const float projZScale = viewDef->projectionMatrix[3 * 4 + 2];

		FrostDownConstants cb = {};
		cb.srcRect.Set( ( float )vpX, ( float )vpY, ( float )vpW, ( float )vpH );
		cb.srcInvSize.Set( ( float )fullVpX, ( float )fullVpY, 1.0f / ( float )fullVpW, 1.0f / ( float )fullVpH );
		cb.srcMaxUV.Set( obliqueX, obliqueY, ( float )m_MipW[0], ( float )m_MipH[0] );
		const float weaponThresh =
#if ID_REVERSED_Z
			0.75f;
#else
			0.25f;
#endif
		const float effWeaponThresh = ( viewDef->isSubview || viewDef->isObliqueProjection ) ? 0.0f : weaponThresh;
		cb.pad.Set( depthValid ? 1.0f : 0.0f, effWeaponThresh, projZScale, projZOffset );
		DrawMip( commandList, m_FirstPipeline, m_FirstSet, 0, nvrhi::Rect( rx0[0], rx1[0], ry0[0], ry1[0] ), cb );
	}

	// Mips 1..2: 13-tap 5-box downsample matching BloomPass filter weights.
	for( int m = 1; m < FROST_MIP_LEVELS; m++ )
	{
		const float prevInvW = 1.0f / ( float )m_MipW[m - 1];
		const float prevInvH = 1.0f / ( float )m_MipH[m - 1];
		const float minU = ( ( float )rx0[m - 1] + 0.5f ) * prevInvW;
		const float minV = ( ( float )ry0[m - 1] + 0.5f ) * prevInvH;
		const float maxU = Max( minU, ( ( float )rx1[m - 1] - 0.5f ) * prevInvW );
		const float maxV = Max( minV, ( ( float )ry1[m - 1] - 0.5f ) * prevInvH );

		FrostDownConstants cb = {};
		cb.srcRect.Set( ( float )rx0[m - 1], ( float )ry0[m - 1], ( float )( rx1[m - 1] - rx0[m - 1] ), ( float )( ry1[m - 1] - ry0[m - 1] ) );
		cb.srcInvSize.Set( prevInvW, prevInvH, minU, minV );
		cb.srcMaxUV.Set( maxU, maxV, ( float )m_MipW[m], ( float )m_MipH[m] );
		DrawMip( commandList, m_DownPipelines[m - 1], m_DownSets[m - 1], m, nvrhi::Rect( rx0[m], rx1[m], ry0[m], ry1[m] ), cb );
	}

	renderLog.CloseBlock();

	// Map scene [0..srcW] -> frost chain [0..chainSpanW] and inset valid UV rectangle by half a mip-2 texel,
	// intersected with the written mip-2 texel centers so cropped/non-multiple-of-8 viewports never sample borders.
	const float chainSpanW = ( float )( m_MipW[0] * 2 );
	const float chainSpanH = ( float )( m_MipH[0] * 2 );
	outUvScale.Set( ( float )srcW / chainSpanW, ( float )srcH / chainSpanH );

	const float halfMip2U = 0.5f / ( float )m_MipW[FROST_MIP_LEVELS - 1];
	const float halfMip2V = 0.5f / ( float )m_MipH[FROST_MIP_LEVELS - 1];
	const float writtenMinU = ( ( float )rx0[FROST_MIP_LEVELS - 1] + 0.5f ) / ( float )m_MipW[FROST_MIP_LEVELS - 1];
	const float writtenMaxU = ( ( float )rx1[FROST_MIP_LEVELS - 1] - 0.5f ) / ( float )m_MipW[FROST_MIP_LEVELS - 1];
	const float writtenMinV = ( ( float )ry0[FROST_MIP_LEVELS - 1] + 0.5f ) / ( float )m_MipH[FROST_MIP_LEVELS - 1];
	const float writtenMaxV = ( ( float )ry1[FROST_MIP_LEVELS - 1] - 0.5f ) / ( float )m_MipH[FROST_MIP_LEVELS - 1];
	const float rawMinU = Max( ( float )vpX / chainSpanW + halfMip2U, writtenMinU );
	const float rawMaxU = Min( ( float )( vpX + vpW ) / chainSpanW - halfMip2U, writtenMaxU );
	const float rawMinV = Max( ( float )vpY / chainSpanH + halfMip2V, writtenMinV );
	const float rawMaxV = Min( ( float )( vpY + vpH ) / chainSpanH - halfMip2V, writtenMaxV );
	const float midU = idMath::ClampFloat( writtenMinU, Max( writtenMinU, writtenMaxU ), 0.5f * ( rawMinU + rawMaxU ) );
	const float midV = idMath::ClampFloat( writtenMinV, Max( writtenMinV, writtenMaxV ), 0.5f * ( rawMinV + rawMaxV ) );
	outValidMinUV.x = ( rawMinU <= rawMaxU ) ? rawMinU : midU;
	outValidMaxUV.x = ( rawMinU <= rawMaxU ) ? rawMaxU : midU;
	outValidMinUV.y = ( rawMinV <= rawMaxV ) ? rawMinV : midV;
	outValidMaxUV.y = ( rawMinV <= rawMaxV ) ? rawMaxV : midV;
	outMip0InvSize.Set( 1.0f / ( float )m_MipW[0], 1.0f / ( float )m_MipH[0] );

	m_UsedThisFrame = true;
	return m_Texture.Get();
}
