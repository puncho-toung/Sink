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
#include "AvboitPass.h"
#include "FxVolumePass.h"

extern idCVar r_fxVolumesDebug;

static bool FxRectsOverlap( const idVec4& a, const idVec4& b )
{
	return ( a.x < b.z && a.z > b.x && a.y < b.w && a.w > b.y );
}

static idVec4 FxProjectBoundsToNdcRect( const viewDef_t* viewDef, const fxVolumeDraw_t& draw )
{
	const float projX = idMath::Fabs( viewDef->projectionMatrix[0 * 4 + 0] );
	const float projY = idMath::Fabs( viewDef->projectionMatrix[1 * 4 + 1] );
	const float invProjX = ( projX > 1e-6f ) ? ( 1.0f / projX ) : 1.0f;
	const float invProjY = ( projY > 1e-6f ) ? ( 1.0f / projY ) : 1.0f;
	const float zNear = Max( idMath::Fabs( viewDef->projectionMatrix[3 * 4 + 2] ), 0.1f );
	const float nearPad = zNear * idMath::Sqrt( 1.0f + invProjX * invProjX + invProjY * invProjY ) + 1.0f;

	idVec3 rx, ry, rz;
	const idVec3 relEye = viewDef->renderView.vieworg - draw.origin;
	if( draw.spec.billboard )
	{
		const float maxExt = Max( 1.0f, draw.radius.Length() );
		const float expandedR = maxExt + nearPad;
		if( relEye.LengthSqr() <= expandedR * expandedR )
		{
			return idVec4( -1.0f, -1.0f, 1.0f, 1.0f );
		}
		rx.Set( maxExt, 0.0f, 0.0f );
		ry.Set( 0.0f, maxExt, 0.0f );
		rz.Set( 0.0f, 0.0f, maxExt );
	}
	else
	{
		const float radX = Max( 0.5f, draw.radius.x );
		const float radY = Max( 0.5f, draw.radius.y );
		const float radZ = Max( 0.5f, draw.radius.z );
		const float ax0Len = Max( draw.axis[0].Length(), 1e-6f );
		const float ax1Len = Max( draw.axis[1].Length(), 1e-6f );
		const float ax2Len = Max( draw.axis[2].Length(), 1e-6f );
		const float ex = idMath::Fabs( relEye * draw.axis[0] ) / ax0Len;
		const float ey = idMath::Fabs( relEye * draw.axis[1] ) / ax1Len;
		const float ez = idMath::Fabs( relEye * draw.axis[2] ) / ax2Len;
		if( ex <= radX * ax0Len + nearPad && ey <= radY * ax1Len + nearPad && ez <= radZ * ax2Len + nearPad )
		{
			return idVec4( -1.0f, -1.0f, 1.0f, 1.0f );
		}
		rx = draw.axis[0] * radX;
		ry = draw.axis[1] * radY;
		rz = draw.axis[2] * radZ;
	}

	idVec4 clipCorners[8];
	float minX = 1.0f;
	float minY = 1.0f;
	float maxX = -1.0f;
	float maxY = -1.0f;
	bool anyVisible = false;

	auto accumulateNdc = [&]( float ndcX, float ndcY )
	{
		minX = Min( minX, ndcX );
		minY = Min( minY, ndcY );
		maxX = Max( maxX, ndcX );
		maxY = Max( maxY, ndcY );
		anyVisible = true;
	};

	for( int c = 0; c < 8; c++ )
	{
		const float sx = ( c & 1 ) ? 1.0f : -1.0f;
		const float sy = ( c & 2 ) ? 1.0f : -1.0f;
		const float sz = ( c & 4 ) ? 1.0f : -1.0f;
		const idVec3 worldCorner = draw.origin + rx * sx + ry * sy + rz * sz;

		viewDef->worldCullMVP.TransformPoint( worldCorner, clipCorners[c] );
		if( clipCorners[c].w >= zNear )
		{
			const float invW = 1.0f / clipCorners[c].w;
			accumulateNdc( clipCorners[c].x * invW, clipCorners[c].y * invW );
		}
	}

	static const int kBoxEdges[12][2] =
	{
		{ 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },
		{ 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },
		{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
	};

	const float invNear = 1.0f / zNear;
	for( int e = 0; e < 12; e++ )
	{
		const idVec4& a = clipCorners[kBoxEdges[e][0]];
		const idVec4& b = clipCorners[kBoxEdges[e][1]];
		const bool aIn = ( a.w >= zNear );
		const bool bIn = ( b.w >= zNear );
		if( aIn != bIn )
		{
			const float denom = b.w - a.w;
			if( idMath::Fabs( denom ) > 1e-6f )
			{
				const float t = idMath::ClampFloat( 0.0f, 1.0f, ( zNear - a.w ) / denom );
				const float cx = a.x + t * ( b.x - a.x );
				const float cy = a.y + t * ( b.y - a.y );
				accumulateNdc( cx * invNear, cy * invNear );
			}
		}
	}

	if( !anyVisible )
	{
		return idVec4( 1.0f, 1.0f, -1.0f, -1.0f );
	}

	// Expand by 2 viewport pixels in NDC to cover TAA projection jitter (projectionMatrix vs worldCullMVP)
	const float vpW = ( float )Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
	const float vpH = ( float )Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );
	const float padX = 2.0f * ( 2.0f / vpW );
	const float padY = 2.0f * ( 2.0f / vpH );

	minX = idMath::ClampFloat( -1.0f, 1.0f, minX - padX );
	minY = idMath::ClampFloat( -1.0f, 1.0f, minY - padY );
	maxX = idMath::ClampFloat( -1.0f, 1.0f, maxX + padX );
	maxY = idMath::ClampFloat( -1.0f, 1.0f, maxY + padY );
	return idVec4( minX, minY, maxX, maxY );
}

static nvrhi::ITexture* FxResolveSlotTexture( idImage* img,
		nvrhi::ITexture* fallbackTex,
		bool& outHasTex,
		bool& outIsYCoCg,
		bool& outIsNormalSwizzle,
		bool& outNeedsSrgbDecode )
{
	outHasTex = false;
	outIsYCoCg = false;
	outIsNormalSwizzle = false;
	outNeedsSrgbDecode = false;
	if( img == NULL )
	{
		return fallbackTex;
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
	// WP-SFX4: UNORM / FMT_RGBA8 / TD_DEFAULT textures need explicit sRGB->linear decode in HLSL
	outNeedsSrgbDecode = ( !R_IsHardwareSrgbFormat( img->GetOpts().format ) && !outIsYCoCg && !outIsNormalSwizzle );
	return tex;
}

FxVolumePass::FxVolumePass( nvrhi::IDevice* device, CommonRenderPasses* commonPasses )
	: m_Device( device )
	, m_CommonPasses( commonPasses )
	, m_WorldSerial( R_FxVolumesWorldSerial() )
	, m_Dead( false )
	, m_CachedHdrColor( NULL )
	, m_CachedGlowMask( NULL )
	, m_CachedColorFormat( nvrhi::Format::UNKNOWN )
	, m_CachedGlowFormat( nvrhi::Format::UNKNOWN )
	, m_CachedSampleCount( 0 )
{
	m_BindingCache.Init( m_Device );

	m_VS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/fx_volume", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_UNKNOWN ) );
	bool allPsLoaded = true;
	for( int f = 0; f < 2; f++ )
	{
		for( int g = 0; g < 2; g++ )
		{
			idList<shaderMacro_t> macros;
			macros.Append( { "USE_FROXEL_FOG", f ? "1" : "0" } );
			macros.Append( { "USE_GLOW", g ? "1" : "0" } );
			m_PS[f][g] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/fx_volume", SHADER_STAGE_FRAGMENT, "", macros, true, LAYOUT_UNKNOWN ) );
			if( !m_PS[f][g] )
			{
				allPsLoaded = false;
			}
		}
	}

	for( int f = 0; f < 2; f++ )
	{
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
			nvrhi::BindingLayoutItem::Texture_SRV( 5 ),
			nvrhi::BindingLayoutItem::Sampler( 0 ),
			nvrhi::BindingLayoutItem::Sampler( 1 )
		};
		if( f == 1 )
		{
			layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::ConstantBuffer( 1 ) );
			layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 15 ) );
			layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Sampler( 5 ) );
		}
		m_Layouts[f] = m_Device->createBindingLayout( layoutDesc );
	}

	nvrhi::BufferDesc cbDesc;
	cbDesc.byteSize = sizeof( FxVolumeConstants );
	cbDesc.debugName = "FxVolumeConstants";
	cbDesc.isConstantBuffer = true;
	cbDesc.isVolatile = true;
	cbDesc.maxVersions = 512;
	m_ConstantBuffer = m_Device->createBuffer( cbDesc );

	if( !m_VS || !allPsLoaded || !m_Layouts[0] || !m_Layouts[1] || !m_ConstantBuffer )
	{
		m_Dead = true;
		common->Warning( "FxVolumePass: failed to initialize shaders/layout/CB; WP-SPRITE-FX pass disabled" );
	}
}

FxVolumePass::~FxVolumePass()
{
	ReleaseImages();
	ClearPipelines();
}

void FxVolumePass::BeginFrame( uint32 worldSerial )
{
	if( worldSerial != m_WorldSerial )
	{
		m_WorldSerial = worldSerial;
		ReleaseImages();
		return;
	}
	EndFrame();
}

void FxVolumePass::EndFrame()
{
	m_BindingCache.EndFrame();
}

void FxVolumePass::ClearBindingCache()
{
	m_BindingCache.Clear();
}

int FxVolumePass::EraseBindingCacheReferencing( nvrhi::ITexture* tex )
{
	return ( tex != NULL ) ? m_BindingCache.EraseReferencing( tex ) : 0;
}

int FxVolumePass::EraseBindingCacheReferencingResource( nvrhi::IResource* res )
{
	return ( res != nullptr ) ? m_BindingCache.EraseReferencing( res ) : 0;
}

void FxVolumePass::ReleaseImages()
{
	// WP-SFX5 (F2 P0-9): preserve compiled PSOs across worldSerial / level-load resets
	m_BindingCache.Clear();
	m_ColorFBO.Reset();
	m_GlowFBO.Reset();
	m_CachedHdrColor = NULL;
	m_CachedGlowMask = NULL;
}

void FxVolumePass::ResetForLevelLoad()
{
	ReleaseImages();
}

void FxVolumePass::ClearPipelines()
{
	for( int f = 0; f < 2; f++ )
	{
		for( int g = 0; g < 2; g++ )
		{
			m_Pipelines[f][g].Reset();
		}
	}
	m_CachedColorFormat = nvrhi::Format::UNKNOWN;
	m_CachedGlowFormat = nvrhi::Format::UNKNOWN;
	m_CachedSampleCount = 0;
}

bool FxVolumePass::CreatePipelineForFramebuffer( int fogIdx, int glowIdx, nvrhi::IFramebuffer* fb, nvrhi::Format colorFormat, nvrhi::Format glowFormat, uint32_t sampleCount )
{
	if( m_Dead || fb == nullptr || fogIdx < 0 || fogIdx > 1 || glowIdx < 0 || glowIdx > 1 )
	{
		return false;
	}
	nvrhi::GraphicsPipelineDesc psoDesc;
	psoDesc.VS = m_VS;
	psoDesc.PS = m_PS[fogIdx][glowIdx];
	psoDesc.inputLayout = nullptr;
	psoDesc.primType = nvrhi::PrimitiveType::TriangleStrip;
	psoDesc.bindingLayouts = { m_Layouts[fogIdx] };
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
	if( glowIdx == 1 )
	{
		// WP-SFX4 (SFX-D10): MRT1 IndependentBlend One / InvSrcAlpha Red|Green
		psoDesc.renderState.blendState.targets[1]
			.enableBlend()
			.setSrcBlend( nvrhi::BlendFactor::One )
			.setDestBlend( nvrhi::BlendFactor::InvSrcAlpha )
			.setBlendOp( nvrhi::BlendOp::Add )
			.setSrcBlendAlpha( nvrhi::BlendFactor::Zero )
			.setDestBlendAlpha( nvrhi::BlendFactor::One )
			.setBlendOpAlpha( nvrhi::BlendOp::Add )
			.setColorWriteMask( nvrhi::ColorMask::Red | nvrhi::ColorMask::Green );
	}

	m_Pipelines[fogIdx][glowIdx] = R_CreateGraphicsPipelineTimed( m_Device, psoDesc, fb );
	if( !m_Pipelines[fogIdx][glowIdx] )
	{
		return false;
	}
	m_CachedColorFormat = colorFormat;
	if( glowIdx == 1 )
	{
		m_CachedGlowFormat = glowFormat;
	}
	m_CachedSampleCount = sampleCount;
	return true;
}

void FxVolumePass::WarmUpPipelines( nvrhi::IFramebuffer* dummyColorFB, nvrhi::IFramebuffer* dummyGlowFB, nvrhi::Format colorFormat, nvrhi::Format glowFormat, uint32_t sampleCount )
{
	if( m_Dead )
	{
		return;
	}
	const bool fmtChanged = ( m_CachedColorFormat != colorFormat || m_CachedSampleCount != sampleCount
							  || ( dummyGlowFB != nullptr && m_CachedGlowFormat != nvrhi::Format::UNKNOWN && m_CachedGlowFormat != glowFormat ) );
	if( fmtChanged )
	{
		ClearPipelines();
	}
	if( dummyColorFB != nullptr )
	{
		for( int f = 0; f < 2; f++ )
		{
			if( !m_Pipelines[f][0] )
			{
				CreatePipelineForFramebuffer( f, 0, dummyColorFB, colorFormat, glowFormat, sampleCount );
			}
		}
	}
	if( dummyGlowFB != nullptr )
	{
		for( int f = 0; f < 2; f++ )
		{
			if( !m_Pipelines[f][1] )
			{
				CreatePipelineForFramebuffer( f, 1, dummyGlowFB, colorFormat, glowFormat, sampleCount );
			}
		}
	}
}

bool FxVolumePass::EnsurePipeline( nvrhi::ITexture* hdrColorTex, nvrhi::ITexture* glowMaskTex, bool useFog, bool useGlow )
{
	if( m_Dead || hdrColorTex == NULL || ( useGlow && glowMaskTex == NULL ) )
	{
		return false;
	}
	const int f = useFog ? 1 : 0;
	const int g = useGlow ? 1 : 0;
	const nvrhi::TextureDesc& colorDesc = hdrColorTex->getDesc();
	const nvrhi::Format glowFmt = ( glowMaskTex != NULL ) ? glowMaskTex->getDesc().format : nvrhi::Format::UNKNOWN;

	if( m_CachedColorFormat != nvrhi::Format::UNKNOWN
			&& ( m_CachedColorFormat != colorDesc.format || m_CachedSampleCount != colorDesc.sampleCount ) )
	{
		ClearPipelines();
	}
	if( useGlow && m_CachedGlowFormat != nvrhi::Format::UNKNOWN && m_CachedGlowFormat != glowFmt )
	{
		m_Pipelines[0][1].Reset();
		m_Pipelines[1][1].Reset();
		m_CachedGlowFormat = nvrhi::Format::UNKNOWN;
	}

	if( !useGlow )
	{
		if( !m_ColorFBO || m_CachedHdrColor != hdrColorTex )
		{
			m_BindingCache.Clear();
			m_ColorFBO.Reset();
			m_GlowFBO.Reset();
			m_CachedGlowMask = NULL;

			// Depth-less 1-MRT FBO avoids DSV+SRV hazard with _currentDepth (t1)
			nvrhi::FramebufferDesc fbDesc;
			fbDesc.addColorAttachment( hdrColorTex );
			m_ColorFBO = m_Device->createFramebuffer( fbDesc );
			if( !m_ColorFBO )
			{
				m_CachedHdrColor = NULL;
				return false;
			}
			m_CachedHdrColor = hdrColorTex;
		}
		if( !m_Pipelines[f][0] )
		{
			if( !CreatePipelineForFramebuffer( f, 0, m_ColorFBO, colorDesc.format, glowFmt, colorDesc.sampleCount ) )
			{
				return false;
			}
		}
	}
	else
	{
		if( !m_GlowFBO || m_CachedHdrColor != hdrColorTex || m_CachedGlowMask != glowMaskTex )
		{
			if( m_CachedHdrColor != hdrColorTex )
			{
				m_BindingCache.Clear();
				m_ColorFBO.Reset();
			}
			m_GlowFBO.Reset();

			// Depth-less 2-MRT FBO (hdrColorTex + glowMaskTex, NO depth attachment!) avoids DSV+SRV hazard with t1
			nvrhi::FramebufferDesc fbDesc;
			fbDesc.addColorAttachment( hdrColorTex );
			fbDesc.addColorAttachment( glowMaskTex );
			m_GlowFBO = m_Device->createFramebuffer( fbDesc );
			if( !m_GlowFBO )
			{
				m_CachedGlowMask = NULL;
				return false;
			}
			m_CachedHdrColor = hdrColorTex;
			m_CachedGlowMask = glowMaskTex;
		}
		if( !m_Pipelines[f][1] )
		{
			if( !CreatePipelineForFramebuffer( f, 1, m_GlowFBO, colorDesc.format, glowFmt, colorDesc.sampleCount ) )
			{
				return false;
			}
		}
	}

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

	const fxVolumeView_t* fxView = viewDef->fxVolumes;
	const int count = Min( fxView->numVolumes, MAX_FX_VIEW_VOLUMES );

	// WP-SFX0: Pre-load any unloaded slot textures BEFORE any copySceneColor() / setGraphicsState()
	// so image uploads never interrupt an active NVRHI render pass.
	bool anyImageUploaded = false;
	auto preloadSlotImage = [&]( idImage* img )
	{
		if( img != NULL && !img->IsLoaded() )
		{
			img->ActuallyLoadImage( true, commandList );
			anyImageUploaded = true;
		}
	};
	for( int i = 0; i < count; i++ )
	{
		const fxVolumeDraw_t& draw = fxView->volumes[i];
		preloadSlotImage( draw.spec.spriteImage );
		preloadSlotImage( draw.spec.bottom.image );
		preloadSlotImage( draw.spec.top.image );
	}
	if( anyImageUploaded )
	{
		backEnd.ResetGraphicsStateCache();
	}

	const uint32 debugMode = ( uint32 )idMath::ClampInt( 0, 3, r_fxVolumesDebug.GetInteger() );
	const bool useFog = ( debugMode == 0u ) && backEnd.froxelFogAppliedThisView
						&& backEnd.froxelFogParms != nullptr && backEnd.froxelVolume != nullptr;
	nvrhi::ITexture* glowMaskTex = ( globalImages->glowMaskImage != NULL ) ? globalImages->glowMaskImage->GetTextureHandle().Get() : NULL;
	bool anyVolumeEmitsGlow = false;
	bool anyVolumeAlphaOccludes = false;
	if( debugMode == 0u && backEnd.glowGateView && glowMaskTex != NULL )
	{
		for( int i = 0; i < count; i++ )
		{
			const fxVolumeDraw_t& draw = fxView->volumes[i];
			const bool emits = ( draw.glowKey != GLOW_KEY_NOGLOW )
							   && ( draw.spec.blendMode == FX_BLEND_ADD || draw.glowKey == GLOW_KEY_GLOW );
			if( emits )
			{
				anyVolumeEmitsGlow = true;
			}
			if( draw.spec.blendMode == FX_BLEND_ALPHA )
			{
				anyVolumeAlphaOccludes = true;
			}
		}
	}
	const bool useGlow = backEnd.glowGateView && glowMaskTex != NULL
						 && ( anyVolumeEmitsGlow || ( anyVolumeAlphaOccludes && backEnd.glowMaskWritten ) );

	if( !EnsurePipeline( hdrColorTex, useGlow ? glowMaskTex : NULL, useFog, useGlow ) )
	{
		return;
	}

	nvrhi::ITexture* blackTex = ( globalImages->blackImage != NULL ) ? globalImages->blackImage->GetTextureHandle().Get() : m_CommonPasses->m_BlackTexture.Get();
	if( blackTex == NULL )
	{
		return;
	}

	// WP-SFX4 (SFX-D10): clear single-sampled _glowMask if needed before Lane B glow writes
	if( useGlow && anyVolumeEmitsGlow )
	{
		if( !backEnd.glowMaskCleared )
		{
			commandList->clearTextureFloat( glowMaskTex, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
			backEnd.glowMaskCleared = true;
		}
		backEnd.glowMaskWritten = true;
	}

	nvrhi::ITexture* avboitTransTex = ( backEnd.avboitDistortionValid && backEnd.avboitPass != nullptr )
									  ? backEnd.avboitPass->GetTransmittanceOrDummy()
									  : backEnd.froxelDummyVolume.Get();
	const bool avboitActive = ( debugMode == 0u && backEnd.avboitDistortionValid && avboitTransTex != NULL
								&& backEnd.avboitDistortionParms.x > 0.0f );
	if( avboitTransTex == NULL )
	{
		return;
	}

	const int vpX = viewDef->viewport.x1;
	const int vpY = viewDef->viewport.y1;
	const int vpW = Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
	const int vpH = Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );

	// WP-SFX0: Map render-res viewport UV -> copyColorTex UV explicitly (supports r_supersample != 1.0 and non-zero sourceBox.xy)
	const nvrhi::TextureDesc& hdrDesc = hdrColorTex->getDesc();
	const nvrhi::TextureDesc& copyDesc = copyColorTex->getDesc();
	const float invHdrW = 1.0f / ( float )Max( 1u, hdrDesc.width );
	const float invHdrH = 1.0f / ( float )Max( 1u, hdrDesc.height );
	const float invCopyW = 1.0f / ( float )Max( 1u, copyDesc.width );
	const float invCopyH = 1.0f / ( float )Max( 1u, copyDesc.height );
	const float srcBoxW = Max( blitSourceBox.z, 1e-6f );
	const float srcBoxH = Max( blitSourceBox.w, 1e-6f );
	const float copyFracW = ( float )Max( 1, copyWidth ) * invCopyW;
	const float copyFracH = ( float )Max( 1, copyHeight ) * invCopyH;

	const float copyUvScaleX = ( ( ( float )vpW * invHdrW ) / srcBoxW ) * copyFracW;
	const float copyUvScaleY = ( ( ( float )vpH * invHdrH ) / srcBoxH ) * copyFracH;
	const float copyUvOffsetX = ( ( ( float )vpX * invHdrW - blitSourceBox.x ) / srcBoxW ) * copyFracW;
	const float copyUvOffsetY = ( ( ( float )vpY * invHdrH - blitSourceBox.y ) / srcBoxH ) * copyFracH;

	const float sceneMinU = idMath::ClampFloat( 0.5f * invCopyW, 1.0f - 0.5f * invCopyW, copyUvOffsetX + 0.5f * invCopyW );
	const float sceneMinV = idMath::ClampFloat( 0.5f * invCopyH, 1.0f - 0.5f * invCopyH, copyUvOffsetY + 0.5f * invCopyH );
	const float sceneMaxU = idMath::ClampFloat( sceneMinU, 1.0f - 0.5f * invCopyW, copyUvOffsetX + copyUvScaleX - 0.5f * invCopyW );
	const float sceneMaxV = idMath::ClampFloat( sceneMinV, 1.0f - 0.5f * invCopyH, copyUvOffsetY + copyUvScaleY - 0.5f * invCopyH );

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

		bool hasSprite = false, spriteYCoCg = false, spriteNorm = false, spriteNeedsSrgb = false;
		bool hasBottom = false, bottomYCoCg = false, bottomNorm = false, bottomNeedsSrgb = false;
		bool hasTop = false, topYCoCg = false, topNorm = false, topNeedsSrgb = false;
		nvrhi::ITexture* spriteTex = FxResolveSlotTexture( draw.spec.spriteImage, blackTex, hasSprite, spriteYCoCg, spriteNorm, spriteNeedsSrgb );
		nvrhi::ITexture* bottomTex = FxResolveSlotTexture( draw.spec.bottom.image, blackTex, hasBottom, bottomYCoCg, bottomNorm, bottomNeedsSrgb );
		nvrhi::ITexture* topTex = FxResolveSlotTexture( draw.spec.top.image, blackTex, hasTop, topYCoCg, topNorm, topNeedsSrgb );

		const uint32 texFlags = ( hasSprite ? 1u : 0u )
								| ( spriteYCoCg ? 2u : 0u )
								| ( hasBottom ? 4u : 0u )
								| ( bottomYCoCg ? 8u : 0u )
								| ( bottomNorm ? 16u : 0u )
								| ( hasTop ? 32u : 0u )
								| ( topYCoCg ? 64u : 0u )
								| ( topNorm ? 128u : 0u )
								| ( spriteNeedsSrgb ? 256u : 0u )
								| ( bottomNeedsSrgb ? 512u : 0u )
								| ( topNeedsSrgb ? 1024u : 0u );
		// WP-SFX4 (P0-7): 3-bit blendMode (& 7u), billboard shifted to bit 3 (8u), debugMode shifted to << 4u
		const uint32 modeFlags = ( ( uint32 )draw.spec.blendMode & 7u )
								 | ( draw.spec.billboard ? 8u : 0u )
								 | ( ( debugMode & 3u ) << 4u );

		const bool volumeEmitsGlow = useGlow && ( debugMode == 0u ) && ( draw.glowKey != GLOW_KEY_NOGLOW )
									 && ( draw.spec.blendMode == FX_BLEND_ADD || draw.glowKey == GLOW_KEY_GLOW );
		if( volumeEmitsGlow )
		{
			// Top-down render-resolution pixel bounds matching RenderBackend_stages.cpp:1913-1916 & bloom_gate.cs.hlsl
			idScreenRect glowSurfRect;
			glowSurfRect.Clear();
			glowSurfRect.x1 = ( short )idMath::ClampInt( vpX, vpX + vpW - 1, vpX + ( int )floorf( ( screenRect.x * 0.5f + 0.5f ) * ( float )vpW ) );
			glowSurfRect.x2 = ( short )idMath::ClampInt( ( int )glowSurfRect.x1, vpX + vpW - 1, vpX + ( int )ceilf( ( screenRect.z * 0.5f + 0.5f ) * ( float )vpW ) );
			glowSurfRect.y1 = ( short )idMath::ClampInt( vpY, vpY + vpH - 1, vpY + ( int )floorf( ( 0.5f - screenRect.w * 0.5f ) * ( float )vpH ) );
			glowSurfRect.y2 = ( short )idMath::ClampInt( ( int )glowSurfRect.y1, vpY + vpH - 1, vpY + ( int )ceilf( ( 0.5f - screenRect.y * 0.5f ) * ( float )vpH ) );
			if( !glowSurfRect.IsEmpty() )
			{
				backEnd.glowMaskRect.Union( glowSurfRect );
			}
		}

		FxVolumeConstants cb = {};
		cb.screenRect = screenRect;
		cb.camOrigin.Set( viewDef->renderView.vieworg.x, viewDef->renderView.vieworg.y, viewDef->renderView.vieworg.z, zNear );
		cb.camRight.Set( camRight.x, camRight.y, camRight.z, ( idMath::Fabs( projX ) > 1e-6f ) ? ( 1.0f / projX ) : 1.0f );
		cb.camUp.Set( camUp.x, camUp.y, camUp.z, ( idMath::Fabs( projY ) > 1e-6f ) ? ( 1.0f / projY ) : 1.0f );
		cb.camFwd.Set( camFwd.x, camFwd.y, camFwd.z, projZScale );
		cb.projParms.Set( projZOffset, viewDef->projectionMatrix[2 * 4 + 0], viewDef->projectionMatrix[2 * 4 + 1], copyUvOffsetX );
		cb.viewportParms.Set( ( float )vpX, ( float )vpY, 1.0f / ( float )vpW, 1.0f / ( float )vpH );
		cb.sceneTexParms.Set( copyUvScaleX, copyUvScaleY, sceneMinU, sceneMinV );
		cb.sceneClampParms.Set( sceneMaxU, sceneMaxV, timeSec, draw.startTimeSec );

		cb.volOrigin.Set( draw.origin.x, draw.origin.y, draw.origin.z, draw.spec.opacity );
		cb.volAxis0.Set( draw.axis[0].x, draw.axis[0].y, draw.axis[0].z, draw.radius.x );
		cb.volAxis1.Set( draw.axis[1].x, draw.axis[1].y, draw.axis[1].z, draw.radius.y );
		cb.volAxis2.Set( draw.axis[2].x, draw.axis[2].y, draw.axis[2].z, draw.radius.z );
		cb.entityColor = draw.entityColor;
		cb.entityColor.x *= draw.emissiveScale;
		cb.entityColor.y *= draw.emissiveScale;
		cb.entityColor.z *= draw.emissiveScale;

		cb.spriteGrid.Set( ( float )draw.spec.cols, ( float )draw.spec.rows, ( float )draw.spec.frameCount, draw.spec.fps );
		cb.spriteAnim.Set( draw.spec.phase, ( float )draw.spec.playMode, draw.scrubValue, draw.spec.crossFade ? 1.0f : 0.0f );
		cb.spriteSizeAndFlags.Set( draw.spec.spriteSize.x, draw.spec.spriteSize.y, ( float )texFlags, ( float )modeFlags );
		cb.volumeFeather.Set( draw.spec.depthFeather, draw.spec.edgeFeather, draw.spec.topWarpsBottom, copyUvOffsetY );

		cb.bottomTypeFeedSize.Set( ( float )draw.spec.bottom.type, ( float )draw.spec.bottom.feed, draw.spec.bottom.size.x, draw.spec.bottom.size.y );
		cb.bottomScrollDistort.Set( draw.spec.bottom.scroll.x, draw.spec.bottom.scroll.y, draw.spec.bottom.distortStrength, draw.spec.bottom.distortFreq );
		cb.bottomTonal.Set( draw.spec.bottom.exposure, draw.spec.bottom.contrast, draw.spec.bottom.saturation, draw.spec.bottom.hue );
		cb.bottomCurve.Set( draw.spec.bottom.curve.x, draw.spec.bottom.curve.y, draw.spec.bottom.curve.z, 0.0f );

		cb.topTypeFeedSize.Set( ( float )draw.spec.top.type, ( float )draw.spec.top.feed, draw.spec.top.size.x, draw.spec.top.size.y );
		cb.topScrollDistort.Set( draw.spec.top.scroll.x, draw.spec.top.scroll.y, draw.spec.top.distortStrength, draw.spec.top.distortFreq );
		cb.topTonal.Set( draw.spec.top.exposure, draw.spec.top.contrast, draw.spec.top.saturation, draw.spec.top.hue );
		cb.topCurve.Set( draw.spec.top.curve.x, draw.spec.top.curve.y, draw.spec.top.curve.z, 0.0f );

		if( draw.emissiveScale != 1.0f )
		{
			const bool zeroEmissive = !( draw.emissiveScale > 1e-6f );
			const float stopDelta = zeroEmissive ? -12.0f : ( logf( draw.emissiveScale ) * 1.4426950408889634f );
			if( draw.spec.bottom.type == FX_LAYER_GRADE && draw.spec.bottom.feed == FX_FEED_EMISSIVE )
			{
				cb.bottomTonal.x = idMath::ClampFloat( -12.0f, 12.0f, cb.bottomTonal.x + stopDelta );
				if( zeroEmissive )
				{
					cb.bottomCurve.x = Min( 0.0f, cb.bottomCurve.x );
					cb.bottomCurve.z = 0.0f;
				}
			}
			if( draw.spec.top.type == FX_LAYER_GRADE && draw.spec.top.feed == FX_FEED_EMISSIVE )
			{
				cb.topTonal.x = idMath::ClampFloat( -12.0f, 12.0f, cb.topTonal.x + stopDelta );
				if( zeroEmissive )
				{
					cb.topCurve.x = Min( 0.0f, cb.topCurve.x );
					cb.topCurve.z = 0.0f;
				}
			}
		}

		cb.avboitParms = avboitActive ? backEnd.avboitDistortionParms : vec4_zero;
		cb.glowParms.Set( volumeEmitsGlow ? 0.0f : -1.0f, 0.0f, 0.0f, 0.0f );

		commandList->writeBuffer( m_ConstantBuffer, &cb, sizeof( cb ) );

		const int fogIdx = useFog ? 1 : 0;
		const int glowIdx = useGlow ? 1 : 0;
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, copyColorTex ),
			nvrhi::BindingSetItem::Texture_SRV( 1, depthTex, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 2, spriteTex ),
			nvrhi::BindingSetItem::Texture_SRV( 3, bottomTex ),
			nvrhi::BindingSetItem::Texture_SRV( 4, topTex ),
			nvrhi::BindingSetItem::Texture_SRV( 5, avboitTransTex ),
			nvrhi::BindingSetItem::Sampler( 0, m_CommonPasses->m_LinearClampSampler ),
			nvrhi::BindingSetItem::Sampler( 1, m_CommonPasses->m_LinearWrapSampler )
		};
		if( useFog )
		{
			setDesc.bindings.push_back( nvrhi::BindingSetItem::ConstantBuffer( 1, backEnd.froxelFogParms ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 15, backEnd.froxelVolume ) );
			setDesc.bindings.push_back( nvrhi::BindingSetItem::Sampler( 5, m_CommonPasses->m_LinearClampSampler ) );
		}
		nvrhi::BindingSetHandle bindingSet = m_BindingCache.GetOrCreateBindingSet( setDesc, m_Layouts[fogIdx] );
		if( !bindingSet )
		{
			continue;
		}

		nvrhi::GraphicsState state;
		state.pipeline = m_Pipelines[fogIdx][glowIdx];
		state.framebuffer = useGlow ? m_GlowFBO : m_ColorFBO;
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
