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

#include "precompiled.h"
#pragma hdrstop

#include "renderer/RenderCommon.h"
#include "renderer/FxVolume.h"
#include "FxVolumePass.h"

extern idCVar r_fxVolumesDebug;

static bool FxRectsOverlap( const idVec4& a, const idVec4& b )
{
	return ( a.x < b.z && a.z > b.x && a.y < b.w && a.w > b.y );
}

static idVec4 FxProjectBoundsToNdcRect( const viewDef_t* viewDef, const fxVolumeDraw_t& draw )
{
	idVec3 rx, ry, rz;
	if( draw.spec.billboard )
	{
		const float maxExt = Max( 1.0f, draw.radius.Length() );
		rx.Set( maxExt, 0.0f, 0.0f );
		ry.Set( 0.0f, maxExt, 0.0f );
		rz.Set( 0.0f, 0.0f, maxExt );
	}
	else
	{
		rx = draw.axis[0] * Max( 0.5f, draw.radius.x );
		ry = draw.axis[1] * Max( 0.5f, draw.radius.y );
		rz = draw.axis[2] * Max( 0.5f, draw.radius.z );
	}

	float minX = 1.0f;
	float minY = 1.0f;
	float maxX = -1.0f;
	float maxY = -1.0f;

	for( int c = 0; c < 8; c++ )
	{
		const float sx = ( c & 1 ) ? 1.0f : -1.0f;
		const float sy = ( c & 2 ) ? 1.0f : -1.0f;
		const float sz = ( c & 4 ) ? 1.0f : -1.0f;
		const idVec3 worldCorner = draw.origin + rx * sx + ry * sy + rz * sz;

		idVec4 clip;
		viewDef->worldCullMVP.TransformPoint( worldCorner, clip );
		if( clip.w <= 0.001f )
		{
			return idVec4( -1.0f, -1.0f, 1.0f, 1.0f );
		}
		const float invW = 1.0f / clip.w;
		const float ndcX = clip.x * invW;
		const float ndcY = clip.y * invW;
		minX = Min( minX, ndcX );
		minY = Min( minY, ndcY );
		maxX = Max( maxX, ndcX );
		maxY = Max( maxY, ndcY );
	}

	minX = idMath::ClampFloat( -1.0f, 1.0f, minX );
	minY = idMath::ClampFloat( -1.0f, 1.0f, minY );
	maxX = idMath::ClampFloat( -1.0f, 1.0f, maxX );
	maxY = idMath::ClampFloat( -1.0f, 1.0f, maxY );
	return idVec4( minX, minY, maxX, maxY );
}

static nvrhi::ITexture* FxResolveSlotTexture( nvrhi::ICommandList* commandList,
		idImage* img,
		nvrhi::ITexture* fallbackTex,
		bool& outHasTex,
		bool& outIsYCoCg,
		bool& outIsNormalSwizzle )
{
	outHasTex = false;
	outIsYCoCg = false;
	outIsNormalSwizzle = false;
	if( img == NULL )
	{
		return fallbackTex;
	}
	if( !img->IsLoaded() )
	{
		img->ActuallyLoadImage( true, commandList );
	}
	nvrhi::ITexture* tex = img->GetTextureHandle().Get();
	if( tex == NULL )
	{
		return fallbackTex;
	}
	outHasTex = true;
	const textureColor_t cf = img->GetOpts().colorFormat;
	outIsYCoCg = ( cf == CFM_YCOCG_DXT5 );
	outIsNormalSwizzle = ( cf == CFM_NORMAL_DXT5 || cf == CFM_NORMAL_DXT5_NV );
	return tex;
}

FxVolumePass::FxVolumePass( nvrhi::IDevice* device, CommonRenderPasses* commonPasses )
	: m_Device( device )
	, m_CommonPasses( commonPasses )
	, m_WorldSerial( R_FxVolumesWorldSerial() )
	, m_Dead( false )
	, m_CachedHdrColor( NULL )
	, m_CachedColorFormat( nvrhi::Format::UNKNOWN )
	, m_CachedSampleCount( 0 )
{
	m_BindingCache.Init( m_Device );

	m_VS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/fx_volume", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_UNKNOWN ) );
	m_PS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/fx_volume", SHADER_STAGE_FRAGMENT, "", idList<shaderMacro_t>(), true, LAYOUT_UNKNOWN ) );

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::AllGraphics;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 3 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 4 ),
		nvrhi::BindingLayoutItem::Sampler( 0 ),
		nvrhi::BindingLayoutItem::Sampler( 1 )
	};
	m_Layout = m_Device->createBindingLayout( layoutDesc );

	nvrhi::BufferDesc cbDesc;
	cbDesc.byteSize = sizeof( FxVolumeConstants );
	cbDesc.debugName = "FxVolumeConstants";
	cbDesc.isConstantBuffer = true;
	cbDesc.isVolatile = true;
	cbDesc.maxVersions = 512;
	m_ConstantBuffer = m_Device->createBuffer( cbDesc );

	if( !m_VS || !m_PS || !m_Layout || !m_ConstantBuffer )
	{
		m_Dead = true;
		common->Warning( "FxVolumePass: failed to initialize shaders/layout/CB; WP-SPRITE-FX pass disabled" );
	}
}

FxVolumePass::~FxVolumePass()
{
	ReleaseImages();
}

void FxVolumePass::BeginFrame( uint32 worldSerial )
{
	if( worldSerial != m_WorldSerial )
	{
		m_WorldSerial = worldSerial;
		ReleaseImages();
	}
}

void FxVolumePass::ClearBindingCache()
{
	m_BindingCache.Clear();
}

void FxVolumePass::ReleaseImages()
{
	m_BindingCache.Clear();
	m_Pipeline.Reset();
	m_ColorFBO.Reset();
	m_CachedHdrColor = NULL;
	m_CachedColorFormat = nvrhi::Format::UNKNOWN;
	m_CachedSampleCount = 0;
}

bool FxVolumePass::EnsurePipeline( nvrhi::ITexture* hdrColorTex )
{
	if( m_Dead || hdrColorTex == NULL )
	{
		return false;
	}
	const nvrhi::TextureDesc& texDesc = hdrColorTex->getDesc();
	if( m_ColorFBO && m_Pipeline && m_CachedHdrColor == hdrColorTex
			&& m_CachedColorFormat == texDesc.format && m_CachedSampleCount == texDesc.sampleCount )
	{
		return true;
	}

	m_BindingCache.Clear();
	m_Pipeline.Reset();
	m_ColorFBO.Reset();

	nvrhi::FramebufferDesc fbDesc;
	fbDesc.addColorAttachment( hdrColorTex );
	m_ColorFBO = m_Device->createFramebuffer( fbDesc );
	if( !m_ColorFBO )
	{
		m_CachedHdrColor = NULL;
		return false;
	}

	nvrhi::GraphicsPipelineDesc psoDesc;
	psoDesc.VS = m_VS;
	psoDesc.PS = m_PS;
	psoDesc.inputLayout = nullptr;
	psoDesc.primType = nvrhi::PrimitiveType::TriangleStrip;
	psoDesc.bindingLayouts = { m_Layout };
	psoDesc.renderState.rasterState.setCullNone();
	psoDesc.renderState.rasterState.enableScissor();
	psoDesc.renderState.depthStencilState.disableDepthTest().disableDepthWrite().disableStencil();
	psoDesc.renderState.blendState.targets[0]
		.enableBlend()
		.setSrcBlend( nvrhi::BlendFactor::SrcAlpha )
		.setDestBlend( nvrhi::BlendFactor::InvSrcAlpha )
		.setBlendOp( nvrhi::BlendOp::Add )
		.setSrcBlendAlpha( nvrhi::BlendFactor::Zero )
		.setDestBlendAlpha( nvrhi::BlendFactor::One )
		.setBlendOpAlpha( nvrhi::BlendOp::Add )
		.setColorWriteMask( nvrhi::ColorMask::All );

	m_Pipeline = m_Device->createGraphicsPipeline( psoDesc, m_ColorFBO );
	if( !m_Pipeline )
	{
		m_ColorFBO.Reset();
		m_CachedHdrColor = NULL;
		return false;
	}

	m_CachedHdrColor = hdrColorTex;
	m_CachedColorFormat = texDesc.format;
	m_CachedSampleCount = texDesc.sampleCount;
	return true;
}

void FxVolumePass::Render( nvrhi::ICommandList* commandList,
						   const viewDef_t* viewDef,
						   nvrhi::ITexture* hdrColorTex,
						   nvrhi::IFramebuffer* copyFramebuffer,
						   nvrhi::ITexture* copyColorTex,
						   int copyWidth,
						   int copyHeight,
						   nvrhi::ITexture* depthTex,
						   const idVec4& blitSourceBox )
{
	if( m_Dead || commandList == nullptr || viewDef == NULL || viewDef->fxVolumes == NULL
			|| viewDef->fxVolumes->numVolumes <= 0 || hdrColorTex == NULL || copyFramebuffer == nullptr
			|| copyColorTex == NULL || depthTex == NULL )
	{
		return;
	}

	if( !EnsurePipeline( hdrColorTex ) )
	{
		return;
	}

	// Keep binding-set cache bounded so evicted/reloaded effect textures do not accumulate indefinitely
	static const int FX_BINDING_CACHE_MAX = 256;
	if( m_BindingCache.Num() > FX_BINDING_CACHE_MAX )
	{
		m_BindingCache.Clear();
	}

	nvrhi::ITexture* blackTex = ( globalImages->blackImage != NULL ) ? globalImages->blackImage->GetTextureHandle().Get() : m_CommonPasses->m_BlackTexture.Get();
	if( blackTex == NULL )
	{
		return;
	}

	const fxVolumeView_t* fxView = viewDef->fxVolumes;
	const int count = Min( fxView->numVolumes, MAX_FX_VIEW_VOLUMES );

	const int vpX = viewDef->viewport.x1;
	const int vpY = viewDef->viewport.y1;
	const int vpW = Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
	const int vpH = Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );

	const nvrhi::TextureDesc& copyDesc = copyColorTex->getDesc();
	const float invSceneW = 1.0f / ( float )Max( 1u, copyDesc.width );
	const float invSceneH = 1.0f / ( float )Max( 1u, copyDesc.height );
	const float sceneMinU = ( ( float )vpX + 0.5f ) * invSceneW;
	const float sceneMinV = ( ( float )vpY + 0.5f ) * invSceneH;
	const float sceneMaxU = ( ( float )( vpX + vpW ) - 0.5f ) * invSceneW;
	const float sceneMaxV = ( ( float )( vpY + vpH ) - 0.5f ) * invSceneH;

	const idMat3& axis = viewDef->renderView.viewaxis;
	const idVec3 camRight = -axis[1];
	const idVec3 camUp = axis[2];
	const idVec3 camFwd = axis[0];
	const float projX = viewDef->projectionMatrix[0 * 4 + 0];
	const float projY = viewDef->projectionMatrix[1 * 4 + 1];
	const float projZOffset = viewDef->projectionMatrix[2 * 4 + 2];
	const float projZScale = viewDef->projectionMatrix[3 * 4 + 2];
	const float zNear = Max( idMath::Fabs( projZScale ), 0.1f );
	const float timeSec = ( float )viewDef->renderView.time[0] * 0.001f;
	const uint32 debugMode = ( uint32 )idMath::ClampInt( 0, 3, r_fxVolumesDebug.GetInteger() );

	idVec4 drawnRects[MAX_FX_VIEW_VOLUMES];
	int numDrawnRects = 0;
	bool hasSceneCopy = false;

	auto copySceneColor = [&]()
	{
		BlitParameters blitParms;
		blitParms.sourceTexture = hdrColorTex;
		blitParms.sourceBox = blitSourceBox;
		blitParms.targetFramebuffer = copyFramebuffer;
		blitParms.targetViewport = nvrhi::Viewport( ( float )copyWidth, ( float )copyHeight );
		m_CommonPasses->BlitTexture( commandList, blitParms, &m_BindingCache );
	};

	const nvrhi::Viewport viewport( ( float )vpX, ( float )( vpX + vpW ), ( float )vpY, ( float )( vpY + vpH ), 0.0f, 1.0f );
	const nvrhi::Rect scissor( vpX, vpX + vpW, vpY, vpY + vpH );

	for( int i = 0; i < count; i++ )
	{
		const fxVolumeDraw_t& draw = fxView->volumes[i];
		const idVec4 screenRect = FxProjectBoundsToNdcRect( viewDef, draw );
		if( screenRect.z <= screenRect.x || screenRect.w <= screenRect.y )
		{
			continue;
		}

		bool overlapsPrevious = false;
		for( int j = 0; j < numDrawnRects; j++ )
		{
			if( FxRectsOverlap( screenRect, drawnRects[j] ) )
			{
				overlapsPrevious = true;
				break;
			}
		}
		if( !hasSceneCopy || overlapsPrevious )
		{
			copySceneColor();
			hasSceneCopy = true;
			numDrawnRects = 0;
		}

		bool hasSprite = false, spriteYCoCg = false, spriteNorm = false;
		bool hasBottom = false, bottomYCoCg = false, bottomNorm = false;
		bool hasTop = false, topYCoCg = false, topNorm = false;
		nvrhi::ITexture* spriteTex = FxResolveSlotTexture( commandList, draw.spec.spriteImage, blackTex, hasSprite, spriteYCoCg, spriteNorm );
		nvrhi::ITexture* bottomTex = FxResolveSlotTexture( commandList, draw.spec.bottom.image, blackTex, hasBottom, bottomYCoCg, bottomNorm );
		nvrhi::ITexture* topTex = FxResolveSlotTexture( commandList, draw.spec.top.image, blackTex, hasTop, topYCoCg, topNorm );

		const uint32 texFlags = ( hasSprite ? 1u : 0u )
								| ( spriteYCoCg ? 2u : 0u )
								| ( hasBottom ? 4u : 0u )
								| ( bottomYCoCg ? 8u : 0u )
								| ( bottomNorm ? 16u : 0u )
								| ( hasTop ? 32u : 0u )
								| ( topYCoCg ? 64u : 0u )
								| ( topNorm ? 128u : 0u );
		const uint32 modeFlags = ( ( uint32 )draw.spec.blendMode & 3u )
								 | ( draw.spec.billboard ? 4u : 0u )
								 | ( ( debugMode & 3u ) << 3u );

		FxVolumeConstants cb = {};
		cb.screenRect = screenRect;
		cb.camOrigin.Set( viewDef->renderView.vieworg.x, viewDef->renderView.vieworg.y, viewDef->renderView.vieworg.z, zNear );
		cb.camRight.Set( camRight.x, camRight.y, camRight.z, ( idMath::Fabs( projX ) > 1e-6f ) ? ( 1.0f / projX ) : 1.0f );
		cb.camUp.Set( camUp.x, camUp.y, camUp.z, ( idMath::Fabs( projY ) > 1e-6f ) ? ( 1.0f / projY ) : 1.0f );
		cb.camFwd.Set( camFwd.x, camFwd.y, camFwd.z, projZScale );
		cb.projParms.Set( projZOffset, viewDef->projectionMatrix[2 * 4 + 0], viewDef->projectionMatrix[2 * 4 + 1], 0.0f );
		cb.viewportParms.Set( ( float )vpX, ( float )vpY, 1.0f / ( float )vpW, 1.0f / ( float )vpH );
		cb.sceneTexParms.Set( invSceneW, invSceneH, sceneMinU, sceneMinV );
		cb.sceneClampParms.Set( sceneMaxU, sceneMaxV, timeSec, draw.startTimeSec );

		cb.volOrigin.Set( draw.origin.x, draw.origin.y, draw.origin.z, draw.spec.opacity );
		cb.volAxis0.Set( draw.axis[0].x, draw.axis[0].y, draw.axis[0].z, draw.radius.x );
		cb.volAxis1.Set( draw.axis[1].x, draw.axis[1].y, draw.axis[1].z, draw.radius.y );
		cb.volAxis2.Set( draw.axis[2].x, draw.axis[2].y, draw.axis[2].z, draw.radius.z );
		cb.entityColor = draw.entityColor;

		cb.spriteGrid.Set( ( float )draw.spec.cols, ( float )draw.spec.rows, ( float )draw.spec.frameCount, draw.spec.fps );
		cb.spriteAnim.Set( draw.spec.phase, ( float )draw.spec.playMode, draw.scrubValue, draw.spec.crossFade ? 1.0f : 0.0f );
		cb.spriteSizeAndFlags.Set( draw.spec.spriteSize.x, draw.spec.spriteSize.y, ( float )texFlags, ( float )modeFlags );
		cb.volumeFeather.Set( draw.spec.depthFeather, draw.spec.edgeFeather, draw.spec.topWarpsBottom, 0.0f );

		cb.bottomTypeFeedSize.Set( ( float )draw.spec.bottom.type, ( float )draw.spec.bottom.feed, draw.spec.bottom.size.x, draw.spec.bottom.size.y );
		cb.bottomScrollDistort.Set( draw.spec.bottom.scroll.x, draw.spec.bottom.scroll.y, draw.spec.bottom.distortStrength, draw.spec.bottom.distortFreq );
		cb.bottomTonal.Set( draw.spec.bottom.exposure, draw.spec.bottom.contrast, draw.spec.bottom.saturation, draw.spec.bottom.hue );
		cb.bottomCurve.Set( draw.spec.bottom.curve.x, draw.spec.bottom.curve.y, draw.spec.bottom.curve.z, 0.0f );

		cb.topTypeFeedSize.Set( ( float )draw.spec.top.type, ( float )draw.spec.top.feed, draw.spec.top.size.x, draw.spec.top.size.y );
		cb.topScrollDistort.Set( draw.spec.top.scroll.x, draw.spec.top.scroll.y, draw.spec.top.distortStrength, draw.spec.top.distortFreq );
		cb.topTonal.Set( draw.spec.top.exposure, draw.spec.top.contrast, draw.spec.top.saturation, draw.spec.top.hue );
		cb.topCurve.Set( draw.spec.top.curve.x, draw.spec.top.curve.y, draw.spec.top.curve.z, 0.0f );

		commandList->writeBuffer( m_ConstantBuffer, &cb, sizeof( cb ) );

		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, copyColorTex ),
			nvrhi::BindingSetItem::Texture_SRV( 1, depthTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 2, spriteTex ),
			nvrhi::BindingSetItem::Texture_SRV( 3, bottomTex ),
			nvrhi::BindingSetItem::Texture_SRV( 4, topTex ),
			nvrhi::BindingSetItem::Sampler( 0, m_CommonPasses->m_LinearClampSampler ),
			nvrhi::BindingSetItem::Sampler( 1, m_CommonPasses->m_LinearWrapSampler )
		};
		nvrhi::BindingSetHandle bindingSet = m_BindingCache.GetOrCreateBindingSet( setDesc, m_Layout );
		if( !bindingSet )
		{
			continue;
		}

		nvrhi::GraphicsState state;
		state.pipeline = m_Pipeline;
		state.framebuffer = m_ColorFBO;
		state.bindings = { bindingSet };
		state.viewport.addViewport( viewport );
		state.viewport.addScissorRect( scissor );
		commandList->setGraphicsState( state );

		nvrhi::DrawArguments args;
		args.vertexCount = 4;
		args.instanceCount = 1;
		commandList->draw( args );

		if( backEnd.concurrencyStats )
		{
			backEnd.pc.passDraws[backEnd.currentPass]++;
		}
		drawnRects[numDrawnRects++] = screenRect;
	}
}
