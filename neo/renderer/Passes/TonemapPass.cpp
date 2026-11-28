/*
* Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
* Copyright (C) 2022-2025 Robert Beckebans (id Tech 4x integration)
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
* DEALINGS IN THE SOFTWARE.
*/

#include "precompiled.h"
#pragma hdrstop

#include "renderer/RenderCommon.h"
#include "TonemapPass.h"
#include "TonemapPass_cb.h"
// ---- TRACK G: the bloom pass whose chain the bloom variant of the draw mixes in ----
#include "BloomPass.h"
// ---- END TRACK G ----

#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;

TonemapPass::TonemapPass()
	: isLoaded( false )
	, colorLut( nullptr )
	, colorLutSize( 0 )
	, commonPasses( nullptr )
	, exposureWritten( false )
	, pcEnabledTonemap( false )
	// ---- TRACK G: no bloom pass until the backend gives one; the variant's handles wait for the first mix ----
	, bloomPass( NULL )
	, bloomChainSerial( 0 )
	, pcEnabledBloom( false )
	, numConstantBufferVersions( 0 )
	// ---- END TRACK G ----
{
}

void TonemapPass::Init( nvrhi::DeviceHandle _device, CommonRenderPasses* _commonPasses, const CreateParameters& _params, nvrhi::IFramebuffer* _sampleFramebuffer )
{
	device = _device;
	commonPasses = _commonPasses;

	auto tonemapShaderInfo = renderProgManager.GetProgramInfo( BUILTIN_TONEMAPPING );

	tonemapShader = tonemapShaderInfo.ps;

	// Determine if push constants can be used
	size_t pcSize = sizeof( ToneMappingConstants );
	pcEnabledTonemap = tonemapShaderInfo.usesPushConstants;

	// ---- TRACK G: kept for the bloom variant's volatile buffer, made at the first draw that has a mix ----
	numConstantBufferVersions = _params.numConstantBufferVersions;
	// ---- END TRACK G ----

	if( !pcEnabledTonemap )
	{
		nvrhi::BufferDesc constantBufferDesc;
		constantBufferDesc.byteSize = pcSize;
		constantBufferDesc.debugName = "ToneMappingConstants";
		constantBufferDesc.isConstantBuffer = true;
		constantBufferDesc.isVolatile = true;
		constantBufferDesc.maxVersions = _params.numConstantBufferVersions;
		toneMappingCb = device->createBuffer( constantBufferDesc );
	}

	// WP-J1: the exposure buffer keeps its form ( a typed R32_UINT buffer the tonemap draw and the bloom's first
	// passes bind at their exposure slot ), so no blob and no binding changes; it is written once, by ResetExposure's
	// clear, and read from then on
	{
		nvrhi::BufferDesc storageBufferDesc;
		storageBufferDesc.byteSize = sizeof( uint );
		storageBufferDesc.format = nvrhi::Format::R32_UINT;
		storageBufferDesc.canHaveUAVs = true;
		storageBufferDesc.debugName = "ExposureBuffer";
		// read as a shader resource in every frame, so it rests in that state; the one clear moves it and puts it back
		storageBufferDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		storageBufferDesc.keepInitialState = true;
		storageBufferDesc.canHaveTypedViews = true;
		exposureBuffer = device->createBuffer( storageBufferDesc );
	}

	colorLut = globalImages->blackImage;

	if( _params.colorLUT )
	{
		int w = _params.colorLUT->GetOpts().width;
		int h = _params.colorLUT->GetOpts().height;

		colorLutSize = h;

		if( w != h * h )
		{
			common->Error( "Color LUT texture size must be: width = (n*n), height = (n)" );
			colorLutSize = 0.f;
		}
		else
		{
			colorLut = _params.colorLUT;
		}
	}

	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Pixel;
		if( pcEnabledTonemap )
		{
			layoutDesc.bindings =
			{
				nvrhi::BindingLayoutItem::PushConstants( 0, pcSize ),
				nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
				nvrhi::BindingLayoutItem::TypedBuffer_SRV( 1 ),
				nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
				nvrhi::BindingLayoutItem::Sampler( 0 )
			};
		}
		else
		{
			layoutDesc.bindings =
			{
				nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
				nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
				nvrhi::BindingLayoutItem::TypedBuffer_SRV( 1 ),
				nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
				nvrhi::BindingLayoutItem::Sampler( 0 )
			};
		}
		renderBindingLayout = device->createBindingLayout( layoutDesc );

		nvrhi::GraphicsPipelineDesc pipelineDesc;
		pipelineDesc.primType = nvrhi::PrimitiveType::TriangleStrip;
		pipelineDesc.VS = tonemapShaderInfo.vs;
		pipelineDesc.PS = tonemapShaderInfo.ps;
		pipelineDesc.bindingLayouts = { renderBindingLayout };

		pipelineDesc.renderState.rasterState.setCullNone();
		pipelineDesc.renderState.depthStencilState.depthTestEnable = false;
		pipelineDesc.renderState.depthStencilState.stencilEnable = false;

		renderPipeline = device->createGraphicsPipeline( pipelineDesc, _sampleFramebuffer );
	}

	isLoaded = true;
}

void TonemapPass::Render(
	nvrhi::ICommandList* commandList,
	const ToneMappingParameters& params,
	const viewDef_t* viewDef,
	nvrhi::ITexture* sourceTexture,
	nvrhi::FramebufferHandle _targetFb,
	const BloomMix* bloom )
{
	// ---- TRACK J ( WP-J3 ): at r_useFilmicPostFX 1 and r_renderMode 0 the views the filmic pass of before reached draw a
	// FINISH variant ( FinishWantedForView ), the bloom form when there is a mix; everything below is then not reached. A
	// variant that could not be made leaves the draw to the programs below ----
	if( FinishWantedForView( viewDef ) )
	{
		const finishVariant_t variant = ( bloom != NULL ) ? FINISH_BLOOM : FINISH_PLAIN;
		if( !finishDraws[variant].tried )
		{
			InitFinish( commandList, _targetFb, variant );
		}
		if( finishDraws[variant].pipeline )
		{
			RenderFinish( commandList, params, viewDef, sourceTexture, _targetFb, bloom );
			return;
		}
	}
	// ---- END TRACK J ----

	// ---- TRACK G: with a mix the bloom variant draws, in its own function; without one everything below is
	// the path without bloom, untouched. A missing bloom blob or permutation stops the engine as for every
	// builtin shader; the null pipeline test only guards a null handle from any other cause ----
	if( bloom != NULL )
	{
		if( !bloomRenderPipeline )
		{
			InitBloom( _targetFb );
		}
		if( bloomRenderPipeline )
		{
			RenderBloom( commandList, params, viewDef, sourceTexture, _targetFb, bloom );
			return;
		}
	}
	// ---- END TRACK G ----

	size_t renderHash = std::hash<nvrhi::ITexture*>()( sourceTexture );
	nvrhi::BindingSetHandle renderBindingSet;
	for( int i = renderBindingHash.First( renderHash ); i != -1; i = renderBindingHash.Next( i ) )
	{
		nvrhi::BindingSetHandle bindingSet = renderBindingSets[i];
		if( sourceTexture == bindingSet->getDesc()->bindings[1].resourceHandle )
		{
			renderBindingSet = bindingSet;
			break;
		}
	}

	if( !renderBindingSet )
	{
		nvrhi::BindingSetDesc bindingSetDesc;
		if( pcEnabledTonemap )
		{
			bindingSetDesc.bindings =
			{
				nvrhi::BindingSetItem::PushConstants( 0, sizeof( ToneMappingConstants ) ),
				nvrhi::BindingSetItem::Texture_SRV( 0, sourceTexture ),
				nvrhi::BindingSetItem::TypedBuffer_SRV( 1, exposureBuffer ),
				nvrhi::BindingSetItem::Texture_SRV( 2, colorLut->GetTextureHandle() ),
				nvrhi::BindingSetItem::Sampler( 0, commonPasses->m_LinearClampSampler )
			};
		}
		else
		{
			bindingSetDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, toneMappingCb ),
				nvrhi::BindingSetItem::Texture_SRV( 0, sourceTexture ),
				nvrhi::BindingSetItem::TypedBuffer_SRV( 1, exposureBuffer ),
				nvrhi::BindingSetItem::Texture_SRV( 2, colorLut->GetTextureHandle() ),
				nvrhi::BindingSetItem::Sampler( 0, commonPasses->m_LinearClampSampler )
			};
		}
		renderBindingSet = device->createBindingSet( bindingSetDesc, renderBindingLayout );
		renderBindingSets.Append( renderBindingSet );
		renderBindingHash.Add( renderHash, renderBindingSets.Num() - 1 );
	}

	{
		nvrhi::GraphicsState state;
		state.pipeline = renderPipeline;
		state.framebuffer = _targetFb;
		state.bindings = { renderBindingSet };
		// ---- TRACK J ( WP-J32 ): the view's place in the window, where a scaled view's shrink put its frame ----
		const idScreenRect& rect = R_ViewWindowRect( viewDef );
		nvrhi::Viewport viewport{ ( float )rect.x1,
								  ( float )rect.x2 + 1,
								  ( float )rect.y1,
								  ( float )rect.y2 + 1,
								  rect.zmin,
								  rect.zmax };
		// ---- END TRACK J ----
		state.viewport.addViewportAndScissorRect( viewport );

		bool enableColorLUT = params.enableColorLUT && colorLutSize > 0;

		ToneMappingConstants toneMappingConstants = {};
		toneMappingConstants.exposureScale = R_ViewExposureScale( viewDef );	// WP-J1: exp2( r_exposure + the main view's offset )
		toneMappingConstants.whitePointInvSquared = 1.f / powf( params.whitePoint, 2.f );
		// WP-J1: the shader's fallback for an exposure buffer that holds nothing positive is the one value too
		toneMappingConstants.minAdaptedLuminance = TONEMAP_ADAPTED_LUMINANCE;
		toneMappingConstants.maxAdaptedLuminance = TONEMAP_ADAPTED_LUMINANCE;
		toneMappingConstants.sourceSlice = 0;
		toneMappingConstants.colorLUTTextureSize = enableColorLUT ? idVec2( colorLutSize * colorLutSize, colorLutSize ) : idVec2( 0.f, 0.f );
		toneMappingConstants.colorLUTTextureSizeInv = enableColorLUT ? 1.f / toneMappingConstants.colorLUTTextureSize : idVec2( 0.f, 0.f );

		if( !pcEnabledTonemap )
		{
			commandList->writeBuffer( toneMappingCb, &toneMappingConstants, sizeof( toneMappingConstants ) );
		}

		commandList->setGraphicsState( state );

		if( pcEnabledTonemap )
		{
			commandList->setPushConstants( &toneMappingConstants, sizeof( toneMappingConstants ) );
		}

		nvrhi::DrawArguments args;
		args.instanceCount = 1;
		args.vertexCount = 4;
		commandList->draw( args );
	}
}

// ---- TRACK G: the bloom variant of the tonemap draw ----

/*
========================
TonemapPass::InitBloom

Makes the bloom variant at the first draw that has a mix: the plain layout plus the bloom level at t3, the
128-byte constants as push constants where the device takes them ( 128 is Vulkan's guaranteed push-constant size
and under D3D12's 240, so the bool that gates the 80-byte struct gates this one too wherever the device offers
less ), the pixel shader found by name as the fog pass finds its kernels ( the vertex shader stays the
tonemapping program's ), and the pipeline against the framebuffer the draw is given. A missing blob or
permutation stops the engine as for every builtin shader; a null shader handle from any other cause leaves the
pipeline null and the draw goes without bloom, and the layout standing keeps this from being tried again in
every frame.
========================
*/
void TonemapPass::InitBloom( nvrhi::IFramebuffer* sampleFramebuffer )
{
	if( bloomBindingLayout != nullptr )
	{
		return;
	}

	pcEnabledBloom = pcEnabledTonemap && sizeof( ToneMappingBloomConstants ) <= deviceManager->GetMaxPushConstantSize();

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Pixel;
	if( pcEnabledBloom )
	{
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( ToneMappingBloomConstants ) ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::TypedBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 3 ),
			nvrhi::BindingLayoutItem::Sampler( 0 )
		};
	}
	else
	{
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::TypedBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 3 ),
			nvrhi::BindingLayoutItem::Sampler( 0 )
		};

		nvrhi::BufferDesc constantBufferDesc;
		constantBufferDesc.byteSize = sizeof( ToneMappingBloomConstants );
		constantBufferDesc.debugName = "ToneMappingBloomConstants";
		constantBufferDesc.isConstantBuffer = true;
		constantBufferDesc.isVolatile = true;
		constantBufferDesc.maxVersions = numConstantBufferVersions;
		toneMappingBloomCb = device->createBuffer( constantBufferDesc );
	}
	bloomBindingLayout = device->createBindingLayout( layoutDesc );

	const idList<shaderMacro_t> bloomMacros = { { "HISTOGRAM_BINS", "256" }, { "SOURCE_ARRAY", "0" }, { "QUAD_Z", "0" }, { "USE_PUSH_CONSTANTS", pcEnabledBloom ? "1" : "0" } };
	bloomShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/tonemapping_bloom", SHADER_STAGE_FRAGMENT, "", bloomMacros, true, LAYOUT_DRAW_VERT ) );
	if( !bloomShader )
	{
		return;		// the program manager has printed why the blob or the permutation is missing
	}

	auto tonemapShaderInfo = renderProgManager.GetProgramInfo( BUILTIN_TONEMAPPING );

	nvrhi::GraphicsPipelineDesc pipelineDesc;
	pipelineDesc.primType = nvrhi::PrimitiveType::TriangleStrip;
	pipelineDesc.VS = tonemapShaderInfo.vs;
	pipelineDesc.PS = bloomShader;
	pipelineDesc.bindingLayouts = { bloomBindingLayout };

	pipelineDesc.renderState.rasterState.setCullNone();
	pipelineDesc.renderState.depthStencilState.depthTestEnable = false;
	pipelineDesc.renderState.depthStencilState.stencilEnable = false;

	bloomRenderPipeline = device->createGraphicsPipeline( pipelineDesc, sampleFramebuffer );
}

/*
========================
TonemapPass::ReleaseBloomSets

Empties the bloom variant's set list and its hash. A set holds a reference to the level it names, so a set
left in the list would keep a dead chain's level alive ( memory, nothing worse ); emptying the list lets the
old chain's levels go as soon as the chain is replaced.
The backend calls this where it deletes the bloom pass on the cvar; RenderBloom calls it when the mix's chain
serial differs from the one the list was filled under.
========================
*/
void TonemapPass::ReleaseBloomSets()
{
	bloomBindingSets.Clear();
	bloomBindingHash.Clear();
	// ---- TRACK J ( WP-J3 ): FINISH's bloom form names the chain's level too; its list goes with the same serial ----
	finishDraws[FINISH_BLOOM].bindingSets.Clear();
	finishDraws[FINISH_BLOOM].bindingHash.Clear();
	// ---- END TRACK J ----
}

/*
========================
TonemapPass::RenderBloom

The draw without bloom, with the chain mixed in: the bloom pipeline, a binding set held for the pair of the source
texture and the level texture, and the 128-byte constants - the base filled exactly as the plain constants are,
then the mix, the rectangle and the scale. The set list goes when the chain's serial changes: a set must never
outlive the chain whose level it names, nor keep a dead level alive.
========================
*/
void TonemapPass::RenderBloom(
	nvrhi::ICommandList* commandList,
	const ToneMappingParameters& params,
	const viewDef_t* viewDef,
	nvrhi::ITexture* sourceTexture,
	nvrhi::FramebufferHandle _targetFb,
	const BloomMix* bloom )
{
	if( bloom->chainSerial != bloomChainSerial )
	{
		ReleaseBloomSets();
		bloomChainSerial = bloom->chainSerial;
	}

	size_t renderHash = std::hash<nvrhi::ITexture*>()( sourceTexture );
	nvrhi::BindingSetHandle bloomBindingSet;
	for( int i = bloomBindingHash.First( renderHash ); i != -1; i = bloomBindingHash.Next( i ) )
	{
		nvrhi::BindingSetHandle bindingSet = bloomBindingSets[i];
		// the lookup compares both textures, not the source alone: the level sits at bindings[4] behind the
		// exposure buffer and the color LUT, in both the push-constant and the buffer form of the set
		if( sourceTexture == bindingSet->getDesc()->bindings[1].resourceHandle
			&& bloom->texture == bindingSet->getDesc()->bindings[4].resourceHandle )
		{
			bloomBindingSet = bindingSet;
			break;
		}
	}

	if( !bloomBindingSet )
	{
		nvrhi::BindingSetDesc bindingSetDesc;
		if( pcEnabledBloom )
		{
			bindingSetDesc.bindings =
			{
				nvrhi::BindingSetItem::PushConstants( 0, sizeof( ToneMappingBloomConstants ) ),
				nvrhi::BindingSetItem::Texture_SRV( 0, sourceTexture ),
				nvrhi::BindingSetItem::TypedBuffer_SRV( 1, exposureBuffer ),
				nvrhi::BindingSetItem::Texture_SRV( 2, colorLut->GetTextureHandle() ),
				nvrhi::BindingSetItem::Texture_SRV( 3, bloom->texture ),
				nvrhi::BindingSetItem::Sampler( 0, commonPasses->m_LinearClampSampler )
			};
		}
		else
		{
			bindingSetDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, toneMappingBloomCb ),
				nvrhi::BindingSetItem::Texture_SRV( 0, sourceTexture ),
				nvrhi::BindingSetItem::TypedBuffer_SRV( 1, exposureBuffer ),
				nvrhi::BindingSetItem::Texture_SRV( 2, colorLut->GetTextureHandle() ),
				nvrhi::BindingSetItem::Texture_SRV( 3, bloom->texture ),
				nvrhi::BindingSetItem::Sampler( 0, commonPasses->m_LinearClampSampler )
			};
		}
		bloomBindingSet = device->createBindingSet( bindingSetDesc, bloomBindingLayout );
		bloomBindingSets.Append( bloomBindingSet );
		bloomBindingHash.Add( renderHash, bloomBindingSets.Num() - 1 );
	}

	{
		nvrhi::GraphicsState state;
		state.pipeline = bloomRenderPipeline;
		state.framebuffer = _targetFb;
		state.bindings = { bloomBindingSet };
		// ---- TRACK J ( WP-J32 ): the view's place in the window, where a scaled view's shrink put its frame ----
		const idScreenRect& rect = R_ViewWindowRect( viewDef );
		nvrhi::Viewport viewport{ ( float )rect.x1,
								  ( float )rect.x2 + 1,
								  ( float )rect.y1,
								  ( float )rect.y2 + 1,
								  rect.zmin,
								  rect.zmax };
		// ---- END TRACK J ----
		state.viewport.addViewportAndScissorRect( viewport );

		bool enableColorLUT = params.enableColorLUT && colorLutSize > 0;

		ToneMappingBloomConstants toneMappingBloomConstants = {};
		toneMappingBloomConstants.base.exposureScale = R_ViewExposureScale( viewDef );	// WP-J1, as the draw without bloom
		toneMappingBloomConstants.base.whitePointInvSquared = 1.f / powf( params.whitePoint, 2.f );
		toneMappingBloomConstants.base.minAdaptedLuminance = TONEMAP_ADAPTED_LUMINANCE;	// WP-J1, as the draw without bloom
		toneMappingBloomConstants.base.maxAdaptedLuminance = TONEMAP_ADAPTED_LUMINANCE;
		toneMappingBloomConstants.base.sourceSlice = 0;
		toneMappingBloomConstants.base.colorLUTTextureSize = enableColorLUT ? idVec2( colorLutSize * colorLutSize, colorLutSize ) : idVec2( 0.f, 0.f );
		toneMappingBloomConstants.base.colorLUTTextureSizeInv = enableColorLUT ? 1.f / toneMappingBloomConstants.base.colorLUTTextureSize : idVec2( 0.f, 0.f );
		toneMappingBloomConstants.bloomMix = bloom->mix;
		toneMappingBloomConstants.bloomRect = bloom->rect;
		toneMappingBloomConstants.bloomScale = bloom->scale;

		if( !pcEnabledBloom )
		{
			commandList->writeBuffer( toneMappingBloomCb, &toneMappingBloomConstants, sizeof( toneMappingBloomConstants ) );
		}

		commandList->setGraphicsState( state );

		if( pcEnabledBloom )
		{
			commandList->setPushConstants( &toneMappingBloomConstants, sizeof( toneMappingBloomConstants ) );
		}

		nvrhi::DrawArguments args;
		args.instanceCount = 1;
		args.vertexCount = 4;
		commandList->draw( args );
	}
}

// ---- END TRACK G ----

// ---- TRACK J ( WP-J3 ): the FINISH variants of the tonemap draw ----

/*
========================
TonemapPass::FinishWantedForView

The filmic pass of before ran once for every post-process command, on the picture of the view that issued it: every
view a RenderScene call draws ( R_RenderPostProcess, after R_RenderView ), which is every view that is not a subview -
the main view, the portal sky's own view ( captured into _currentRender and drawn by the main view ), a GUI's 3D world,
an envshot face. RDF_IRRADIANCE captures issue none and are not tonemapped. FINISH draws for exactly those views, so
each keeps today's tone response; RenderFinish gives the grain and the dither to the main view alone. Subviews
( mirrors, portals, remote cameras: isSubview ) never had the pass and keep the programs without FINISH. The retro
modes keep their own pass ( idRenderBackend::PostProcess )
========================
*/
bool TonemapPass::FinishWantedForView( const viewDef_t* viewDef )
{
	return r_useFilmicPostFX.GetBool() && r_renderMode.GetInteger() == RENDERMODE_DOOM && viewDef != NULL && !viewDef->isSubview
		   && ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) == 0;
}

/*
========================
TonemapPass::InitFinish

Makes one FINISH variant at its first draw: the plain or the bloom variant's layout with the 3D placeholder at t2,
its constants as push constants where the plain draw's are pushed and the variant's own size ( 96 or 144 bytes ) is
within the device's limit, else by a volatile constant buffer ( the bloom variant's rule ), the pixel shader found by
name, and the pipeline against the framebuffer the draw is given. The placeholder is made with the first variant and
written once with zeros on this command list, so it is defined, though FINISH never reads it. A missing blob or
permutation stops the engine as for every builtin shader; a placeholder, buffer, layout, shader or pipeline that
could not be made from any other cause leaves the draw to the programs without FINISH, and `tried` keeps this from
running again in every frame
========================
*/
void TonemapPass::InitFinish( nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* sampleFramebuffer, const finishVariant_t variant )
{
	finishDraw_t& draw = finishDraws[variant];
	draw.tried = true;

	const bool withBloom = ( variant == FINISH_BLOOM );
	const size_t constantsSize = withBloom ? sizeof( ToneMappingBloomFinishConstants ) : sizeof( ToneMappingFinishConstants );
	draw.pcEnabled = pcEnabledTonemap && constantsSize <= deviceManager->GetMaxPushConstantSize();

	if( !finishPlaceholder )
	{
		nvrhi::TextureDesc placeholderDesc;
		placeholderDesc.dimension = nvrhi::TextureDimension::Texture3D;
		placeholderDesc.width = 1;
		placeholderDesc.height = 1;
		placeholderDesc.depth = 1;
		placeholderDesc.mipLevels = 1;
		placeholderDesc.format = nvrhi::Format::RGBA8_UNORM;
		placeholderDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		placeholderDesc.keepInitialState = true;
		placeholderDesc.debugName = "TonemapFinishPlaceholder3D";
		finishPlaceholder = device->createTexture( placeholderDesc );
		if( !finishPlaceholder )
		{
			return;
		}

		const uint32_t zeroTexel = 0;
		commandList->writeTexture( finishPlaceholder, 0, 0, &zeroTexel, sizeof( zeroTexel ), sizeof( zeroTexel ) );
	}

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Pixel;
	if( draw.pcEnabled )
	{
		layoutDesc.addItem( nvrhi::BindingLayoutItem::PushConstants( 0, constantsSize ) );
	}
	else
	{
		layoutDesc.addItem( nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ) );

		nvrhi::BufferDesc constantBufferDesc;
		constantBufferDesc.byteSize = constantsSize;
		constantBufferDesc.debugName = withBloom ? "ToneMappingBloomFinishConstants" : "ToneMappingFinishConstants";
		constantBufferDesc.isConstantBuffer = true;
		constantBufferDesc.isVolatile = true;
		constantBufferDesc.maxVersions = numConstantBufferVersions;
		draw.constantBuffer = device->createBuffer( constantBufferDesc );
		if( !draw.constantBuffer )
		{
			return;
		}
	}
	// the items in the order of the sets RenderFinish makes: the source at bindings[1], the bloom level at bindings[4]
	layoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
	layoutDesc.addItem( nvrhi::BindingLayoutItem::TypedBuffer_SRV( 1 ) );
	layoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );
	if( withBloom )
	{
		layoutDesc.addItem( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) );
	}
	layoutDesc.addItem( nvrhi::BindingLayoutItem::Sampler( 0 ) );
	draw.bindingLayout = device->createBindingLayout( layoutDesc );

	const idList<shaderMacro_t> macros = { { "HISTOGRAM_BINS", "256" }, { "SOURCE_ARRAY", "0" }, { "QUAD_Z", "0" }, { "USE_PUSH_CONSTANTS", draw.pcEnabled ? "1" : "0" } };
	draw.shader = renderProgManager.GetShader( renderProgManager.FindShader( withBloom ? "builtin/post/tonemapping_bloom_finish" : "builtin/post/tonemapping_finish", SHADER_STAGE_FRAGMENT, "", macros, true, LAYOUT_DRAW_VERT ) );
	if( !draw.shader || !draw.bindingLayout )
	{
		return;		// the program manager has printed why the blob or the permutation is missing
	}

	auto tonemapShaderInfo = renderProgManager.GetProgramInfo( BUILTIN_TONEMAPPING );

	nvrhi::GraphicsPipelineDesc pipelineDesc;
	pipelineDesc.primType = nvrhi::PrimitiveType::TriangleStrip;
	pipelineDesc.VS = tonemapShaderInfo.vs;
	pipelineDesc.PS = draw.shader;
	pipelineDesc.bindingLayouts = { draw.bindingLayout };

	pipelineDesc.renderState.rasterState.setCullNone();
	pipelineDesc.renderState.depthStencilState.depthTestEnable = false;
	pipelineDesc.renderState.depthStencilState.stencilEnable = false;

	draw.pipeline = device->createGraphicsPipeline( pipelineDesc, sampleFramebuffer );
}

/*
========================
TonemapPass::RenderFinish

Draws as Render does, or as RenderBloom does with a mix, with FINISH's 16 bytes after the constants: the base filled
as Render fills it ( the colour strip's sizes left 0: FINISH has no strip ), the bloom's three float4s as RenderBloom
fills them, then the grain's strength, the seed, the dither and the response form. The grain and the dither are the
main view's alone ( 0 in the portal sky's, a GUI world's or an envshot face's own draw: FinishWantedForView ). The seed
is the view's game time in milliseconds: a new noise every game tic, the same noise for one game time ( g_stopTime, a
frozen tic )
========================
*/
void TonemapPass::RenderFinish(
	nvrhi::ICommandList* commandList,
	const ToneMappingParameters& params,
	const viewDef_t* viewDef,
	nvrhi::ITexture* sourceTexture,
	nvrhi::FramebufferHandle _targetFb,
	const BloomMix* bloom )
{
	finishDraw_t& draw = finishDraws[( bloom != NULL ) ? FINISH_BLOOM : FINISH_PLAIN];

	if( bloom != NULL && bloom->chainSerial != bloomChainSerial )
	{
		ReleaseBloomSets();
		bloomChainSerial = bloom->chainSerial;
	}

	size_t renderHash = std::hash<nvrhi::ITexture*>()( sourceTexture );
	nvrhi::BindingSetHandle bindingSet;
	for( int i = draw.bindingHash.First( renderHash ); i != -1; i = draw.bindingHash.Next( i ) )
	{
		nvrhi::BindingSetHandle foundSet = draw.bindingSets[i];
		if( sourceTexture == foundSet->getDesc()->bindings[1].resourceHandle
				&& ( bloom == NULL || bloom->texture == foundSet->getDesc()->bindings[4].resourceHandle ) )
		{
			bindingSet = foundSet;
			break;
		}
	}

	if( !bindingSet )
	{
		nvrhi::BindingSetDesc bindingSetDesc;
		if( draw.pcEnabled )
		{
			bindingSetDesc.addItem( nvrhi::BindingSetItem::PushConstants( 0, ( bloom != NULL ) ? sizeof( ToneMappingBloomFinishConstants ) : sizeof( ToneMappingFinishConstants ) ) );
		}
		else
		{
			bindingSetDesc.addItem( nvrhi::BindingSetItem::ConstantBuffer( 0, draw.constantBuffer ) );
		}
		bindingSetDesc.addItem( nvrhi::BindingSetItem::Texture_SRV( 0, sourceTexture ) );
		bindingSetDesc.addItem( nvrhi::BindingSetItem::TypedBuffer_SRV( 1, exposureBuffer ) );
		bindingSetDesc.addItem( nvrhi::BindingSetItem::Texture_SRV( 2, finishPlaceholder ) );
		if( bloom != NULL )
		{
			bindingSetDesc.addItem( nvrhi::BindingSetItem::Texture_SRV( 3, bloom->texture ) );
		}
		bindingSetDesc.addItem( nvrhi::BindingSetItem::Sampler( 0, commonPasses->m_LinearClampSampler ) );
		bindingSet = device->createBindingSet( bindingSetDesc, draw.bindingLayout );
		draw.bindingSets.Append( bindingSet );
		draw.bindingHash.Add( renderHash, draw.bindingSets.Num() - 1 );
	}

	nvrhi::GraphicsState state;
	state.pipeline = draw.pipeline;
	state.framebuffer = _targetFb;
	state.bindings = { bindingSet };
	// ---- TRACK J ( WP-J32 ): the view's place in the window, where a scaled view's shrink put its frame ----
	const idScreenRect& rect = R_ViewWindowRect( viewDef );
	nvrhi::Viewport viewport{ ( float )rect.x1,
							  ( float )rect.x2 + 1,
							  ( float )rect.y1,
							  ( float )rect.y2 + 1,
							  rect.zmin,
							  rect.zmax };
	// ---- END TRACK J ----
	state.viewport.addViewportAndScissorRect( viewport );

	ToneMappingConstants base = {};
	base.exposureScale = R_ViewExposureScale( viewDef );
	base.whitePointInvSquared = 1.f / powf( params.whitePoint, 2.f );
	base.minAdaptedLuminance = TONEMAP_ADAPTED_LUMINANCE;
	base.maxAdaptedLuminance = TONEMAP_ADAPTED_LUMINANCE;
	base.sourceSlice = 0;

	ToneMappingFinish finish = {};
	const float grain = viewDef->isMainView ? r_filmGrain.GetFloat() : 0.0f;
	finish.grain = ( grain > 0.0f ) ? Min( grain, 0.1f ) : 0.0f;		// a NaN is none
	finish.seed = ( uint32_t )viewDef->renderView.time[0];
	finish.dither = ( viewDef->isMainView && r_outputDither.GetBool() ) ? 1 : 0;
	finish.response = ( uint32_t )idMath::ClampInt( 0, 2, r_filmicResponse.GetInteger() );

	ToneMappingFinishConstants plainConstants = {};
	ToneMappingBloomFinishConstants bloomConstants = {};
	const void* constants = &plainConstants;
	size_t constantsSize = sizeof( plainConstants );
	if( bloom != NULL )
	{
		bloomConstants.bloom.base = base;
		bloomConstants.bloom.bloomMix = bloom->mix;
		bloomConstants.bloom.bloomRect = bloom->rect;
		bloomConstants.bloom.bloomScale = bloom->scale;
		bloomConstants.finish = finish;
		constants = &bloomConstants;
		constantsSize = sizeof( bloomConstants );
	}
	else
	{
		plainConstants.base = base;
		plainConstants.finish = finish;
	}

	if( !draw.pcEnabled )
	{
		commandList->writeBuffer( draw.constantBuffer, constants, constantsSize );
	}

	commandList->setGraphicsState( state );

	if( draw.pcEnabled )
	{
		commandList->setPushConstants( constants, constantsSize );
	}

	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 4;
	commandList->draw( args );
}

// ---- END TRACK J ----

void TonemapPass::SimpleRender( nvrhi::ICommandList* commandList, const ToneMappingParameters& params, const viewDef_t* viewDef, nvrhi::ITexture* sourceTexture, nvrhi::FramebufferHandle _fbHandle )
{
	commandList->beginMarker( "ToneMapping" );
	// WP-J1: the eye-adaptation routine is removed ( its clear, histogram and kernel ran in every tonemapped view and
	// settled at TONEMAP_ADAPTED_LUMINANCE ); the buffer is written once, here, and read as it was from then on
	if( !exposureWritten )
	{
		// a new D3D12 buffer is made in the COMMON state whatever its initialState says, and NVRHI would track it as a
		// shader resource; this one write starts from what the buffer really holds, so its barrier is right on both APIs
		commandList->beginTrackingBufferState( exposureBuffer, nvrhi::ResourceStates::Common );
		ResetExposure( commandList, TONEMAP_ADAPTED_LUMINANCE );
		exposureWritten = true;
	}
	// ---- TRACK G: the chain is built between the exposure and the draw, from the very texture the draw reads ----
	const BloomMix* mix = ( bloomPass != NULL ) ? bloomPass->Render( commandList, viewDef, sourceTexture, exposureBuffer ) : NULL;
	Render( commandList, params, viewDef, sourceTexture, _fbHandle, mix );
	// ---- END TRACK G ----
	commandList->endMarker();
}

void TonemapPass::ResetExposure( nvrhi::ICommandList* commandList, float initialExposure )
{
	uint32_t uintValue = *( uint32_t* )&initialExposure;
	commandList->clearBufferUInt( exposureBuffer, uintValue );
}

/*
========================
R_ViewExposureScale

WP-J1: the one exposure, exp2( r_exposure + s ), that the tonemap draw ( both forms ) and the bloom's first passes of a
view take. s is the scene's renderView_t::exposureStops in the main view, the offset an effect in the player view sets
while it runs ( only g_testViewExposure today ), and 0 in every other view. A mirror or portal subview draws into the
main view's frame and is tonemapped with it; a portal sky, a remote camera or a mirror texture is tonemapped into the
LDR image and copied into a texture that the main view draws into its own frame. Either way it reaches the screen
through the main view's tonemap and takes the offset once, with every other pixel. At s = 0 this is exp2f( r_exposure ), the
scale every view had. s is held to -10 ... 4 stops; a NaN or an infinity counts as 0 ( IsNAN takes both )
========================
*/
float R_ViewExposureScale( const viewDef_t* viewDef )
{
	float stops = 0.0f;
	if( viewDef != NULL && viewDef->isMainView )
	{
		stops = viewDef->renderView.exposureStops;
		stops = IsNAN( stops ) ? 0.0f : idMath::ClampFloat( -10.0f, 4.0f, stops );
	}
	return ::exp2f( r_exposure.GetFloat() + stops );
}