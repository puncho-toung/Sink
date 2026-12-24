/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014 Robert Beckebans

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
#include <sys/DeviceManager.h>
#include "ShadowCache_local.h"

/*
==========================================================================================

The backend half ( S2b ). Members of idRenderBackend, declared in the TRACK S block of
RenderBackend.h. They run on the thread that executes the frame's commands and touch no
frontend state.

==========================================================================================
*/

/*
=============
idRenderBackend::ShadowCacheClearCaches

Release what the copy draw created. Called by ClearCaches, which runs on a framebuffer resize,
an image reload, a level load, a vid_restart and at shutdown, where the device's caches go too.
=============
*/
void idRenderBackend::ShadowCacheClearCaches()
{
	// a member sees its own private members: the layout checks live here
	static_assert( sizeof( shadowCacheBuilt ) == sizeof( unsigned int ) * SHADOWCACHE_MAX_SLOTS, "one stamp per slot" );
	static_assert( sizeof( shadowCacheMissed ) == sizeof( unsigned int ) * SHADOWCACHE_MISS_RING, "the frontend's copy is as wide as the backend's ring" );
	static_assert( sizeof( shadowRectBuckets ) / sizeof( shadowRectBuckets[0] ) == SHADOWCACHE_MAX_RECTS, "one bucket per cascade repair/strip rect" );

	shadowCacheCopyVS = nullptr;
	shadowCacheCopyPS = nullptr;
	shadowCacheCopyLayout = nullptr;
	shadowCacheCopySource = nullptr;
	shadowCacheCopyBindingSet = nullptr;
	for( int i = 0; i < 2; i++ )
	{
		shadowCacheCopyPipeline[i] = nullptr;
	}
	shadowCacheCopyInstVS = nullptr;
	shadowCacheCopyInstPS = nullptr;
	shadowCacheCopyInstLayout = nullptr;
	shadowCacheCopyInstPipeline = nullptr;
	shadowCacheCopyInstanceBuffer = nullptr;
	shadowCacheCopyInstanceCapacity = 0;
	shadowCacheClearVS = nullptr;
	shadowCacheClearPipeline = nullptr;
	shadowCacheDirectSampleView = false;
	shadowCacheAtlasViewTex = nullptr;
	shadowAtlasClearedTex = nullptr;
	// S3a: the cache images may be new ones: no stamp may match until a map is drawn again
	memset( shadowCacheBuilt, 0, sizeof( shadowCacheBuilt ) );
}

/*
=============
idRenderBackend::ShadowCacheTarget

The render target of one cache image, as an engine Framebuffer found by name; never keep the
pointer past the frame: Framebuffer::ResizeFramebuffers deletes every Framebuffer object ( D45 ).
A new one is made when there is none ( every resize and image reload deletes the engine's
Framebuffer objects ); *recreated then tells the caller that the image's contents are lost.
=============
*/
Framebuffer* idRenderBackend::ShadowCacheTarget( int which, bool* recreated )
{
	idImage* image = ( which < 0 ) ? globalImages->shadowCacheAtlasImage : globalImages->shadowCacheCascadeImage[which];
	nvrhi::ITexture* texture = image->GetTextureHandle().Get();
	if( texture == NULL )
	{
		return NULL;
	}

	// the name in one idStr: va() returns the buffer of a temporary idStr that dies at the end of the
	// statement, so each piece is copied into kind and name right away
	const idStr kind = ( which < 0 ) ? "Atlas" : va( "Cascade%i", which );
	const idStr name = va( "_shadowCache%s_%i", kind.c_str(), shadowCacheTargetSerial );

	Framebuffer* fb = Framebuffer::Find( name );
	if( fb != NULL && fb->GetApiObject()->getDesc().depthAttachment.texture == texture )
	{
		return fb;
	}

	// none ( a resize deleted it ), or a stale one ( the image has a new texture ): a new name, so that the
	// stale one is never found again; the engine's list owns the object and deletes it at the next resize.
	// All six cache images share the serial: after a bump the other five are not found under the new name
	// and are made again, and the event that replaced this texture threw their contents away too.
	if( fb != NULL )
	{
		shadowCacheTargetSerial++;
	}
	if( recreated != NULL )
	{
		*recreated = true;
	}
	return new Framebuffer( va( "_shadowCache%s_%i", kind.c_str(), shadowCacheTargetSerial ),
							nvrhi::FramebufferDesc().setDepthAttachment( texture ) );
}

/*
=============
idRenderBackend::ShadowCacheCopyDraw

One depth-writing copy ( or, with constants.res 0, a clear to 1.0 ) of the rectangle
( tileOrigin, tileRes ) of target; source is the cached map's texture and must not be the
target's own depth texture; the caller calls ResetGraphicsStateCache() before the engine draws
again ( D34 ). S4: a clear may cover any rectangle, clearRect, in place of the square ( a piece
of a cascade's strip ).
=============
*/
bool idRenderBackend::ShadowCacheCopyDraw( nvrhi::IFramebuffer* target, int targetKind, nvrhi::ITexture* source, const shadowCacheCopyConstants_t& constants, const shadowCacheRect_t* clearRect )
{
	if( target == NULL || source == NULL )
	{
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();

	if( !shadowCacheCopyVS )
	{
		// found at first use, as the engine's own passes do ( no builtins[] row, no engine binding layout: D34 )
		shadowCacheCopyVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_copy", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
		shadowCacheCopyPS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_copy", SHADER_STAGE_FRAGMENT, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );

		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::All;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( shadowCacheCopyConstants_t ) ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 )
		};
		shadowCacheCopyLayout = device->createBindingLayout( layoutDesc );
	}
	if( !shadowCacheCopyVS || !shadowCacheCopyPS || !shadowCacheCopyLayout )
	{
		return false;
	}

	// the pipeline must agree with the framebuffer's formats
	const nvrhi::FramebufferInfo& info = target->getFramebufferInfo();
	if( !shadowCacheCopyPipeline[targetKind] || !( shadowCacheCopyPipelineInfo[targetKind] == info ) )
	{
		const uint64 compileStart = Sys_Microseconds();
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.bindingLayouts = { shadowCacheCopyLayout };
		psoDesc.VS = shadowCacheCopyVS;
		psoDesc.PS = shadowCacheCopyPS;
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.depthStencilState.depthTestEnable = true;
		psoDesc.renderState.depthStencilState.depthWriteEnable = true;
		psoDesc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Always;
		psoDesc.renderState.depthStencilState.stencilEnable = false;

		shadowCacheCopyPipeline[targetKind] = device->createGraphicsPipeline( psoDesc, target );
		shadowCacheCopyPipelineInfo[targetKind] = info;
		R_NotePipelineCompile( Sys_Microseconds() - compileStart );
	}
	if( !shadowCacheCopyPipeline[targetKind] )
	{
		return false;
	}

	// S3b: one binding set per source image, kept while the source stays the same: the copies of a view
	// follow one another, and the local lights share one cache image
	if( !shadowCacheCopyBindingSet || shadowCacheCopySource.Get() != source )
	{
		nvrhi::BindingSetDesc bindingSetDesc;
		bindingSetDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( shadowCacheCopyConstants_t ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, source )
		};
		shadowCacheCopyBindingSet = bindingCache.GetOrCreateBindingSet( bindingSetDesc, shadowCacheCopyLayout );
		shadowCacheCopySource = source;
	}
	if( !shadowCacheCopyBindingSet )
	{
		return false;
	}

	assert( clearRect == NULL || constants.res == 0 );		// a rectangle that is not the tile is only ever cleared
	const nvrhi::Viewport viewport = ( clearRect != NULL )
									 ? nvrhi::Viewport( ( float )clearRect->x0, ( float )clearRect->x1, ( float )clearRect->y0, ( float )clearRect->y1, 0.0f, 1.0f )
									 : nvrhi::Viewport( ( float )constants.tileOrigin[0], ( float )( constants.tileOrigin[0] + constants.tileRes ),
											 ( float )constants.tileOrigin[1], ( float )( constants.tileOrigin[1] + constants.tileRes ), 0.0f, 1.0f );

	nvrhi::GraphicsState state;
	state.indexBuffer = {};		// the fork leaves this one member uninitialized
	state.pipeline = shadowCacheCopyPipeline[targetKind];
	state.framebuffer = target;
	state.bindings = { shadowCacheCopyBindingSet };
	state.viewport.addViewport( viewport );
	state.viewport.addScissorRect( nvrhi::Rect( viewport ) );

	commandList->setGraphicsState( state );
	commandList->setPushConstants( &constants, sizeof( constants ) );

	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
	//puncho - reconcile: direct NVRHI draws bypass DrawElementsWithCounters.
	if( concurrencyStats )
	{
		pc.passDraws[currentPass]++;
	}
	return true;
}

/*
=============
idRenderBackend::ShadowCacheUploadCopyInstances

Uploads all shadow-cache tile copy descriptors for the current ShadowAtlasPass into a growable StructuredBuffer.
MUST be called outside an active Vulkan render pass (before shadowAtlasFBO->Bind() / depth clear).
=============
*/
void idRenderBackend::ShadowCacheUploadCopyInstances( const shadowCacheCopyConstants_t* instances, int count )
{
	if( count <= 0 || instances == NULL )
	{
		return;
	}

	if( !shadowCacheCopyInstanceBuffer || count > shadowCacheCopyInstanceCapacity )
	{
		int newCap = Max( 64, shadowCacheCopyInstanceCapacity );
		while( newCap < count )
		{
			newCap <<= 1;
		}
		nvrhi::BufferDesc desc;
		desc.byteSize = ( uint64_t )sizeof( shadowCacheCopyConstants_t ) * newCap;
		desc.structStride = sizeof( shadowCacheCopyConstants_t );
		desc.debugName = "ShadowCacheCopyInstances";
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		shadowCacheCopyInstanceBuffer = deviceManager->GetDevice()->createBuffer( desc );
		shadowCacheCopyInstanceCapacity = newCap;
	}

	commandList->writeBuffer( shadowCacheCopyInstanceBuffer, instances, ( uint64_t )sizeof( shadowCacheCopyConstants_t ) * count );
	ResetGraphicsStateCache();
}

/*
=============
idRenderBackend::ShadowCacheCopyInstancedDraw

Draws instanceCount cached shadow tiles from source into target (shadowAtlasFBO) in one instanced draw.
All source textures MUST be pre-transitioned to ShaderResource before opening the atlas render pass.
=============
*/
void idRenderBackend::ShadowCacheCopyInstancedDraw( nvrhi::IFramebuffer* target, int atlasSize, nvrhi::ITexture* source, uint32 baseInstance, uint32 instanceCount )
{
	if( instanceCount == 0 || source == NULL || !shadowCacheCopyInstanceBuffer )
	{
		return;
	}

	nvrhi::IDevice* device = deviceManager->GetDevice();

	if( !shadowCacheCopyInstVS )
	{
		shadowCacheCopyInstVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_copy_inst", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
		shadowCacheCopyInstPS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_copy_inst", SHADER_STAGE_FRAGMENT, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );

		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::All;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( shadowCacheCopyBatchConstants_t ) ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 )
		};
		shadowCacheCopyInstLayout = device->createBindingLayout( layoutDesc );
	}
	if( !shadowCacheCopyInstVS || !shadowCacheCopyInstPS || !shadowCacheCopyInstLayout )
	{
		return;
	}

	const nvrhi::FramebufferInfo& info = target->getFramebufferInfo();
	if( !shadowCacheCopyInstPipeline || !( shadowCacheCopyInstPipelineInfo == info ) )
	{
		const uint64 compileStart = Sys_Microseconds();
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.bindingLayouts = { shadowCacheCopyInstLayout };
		psoDesc.VS = shadowCacheCopyInstVS;
		psoDesc.PS = shadowCacheCopyInstPS;
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.depthStencilState.depthTestEnable = true;
		psoDesc.renderState.depthStencilState.depthWriteEnable = true;
		psoDesc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Always;
		psoDesc.renderState.depthStencilState.stencilEnable = false;

		shadowCacheCopyInstPipeline = device->createGraphicsPipeline( psoDesc, target );
		shadowCacheCopyInstPipelineInfo = info;
		R_NotePipelineCompile( Sys_Microseconds() - compileStart );
	}
	if( !shadowCacheCopyInstPipeline )
	{
		return;
	}

	nvrhi::BindingSetDesc bindingSetDesc;
	bindingSetDesc.bindings =
	{
		nvrhi::BindingSetItem::PushConstants( 0, sizeof( shadowCacheCopyBatchConstants_t ) ),
		nvrhi::BindingSetItem::Texture_SRV( 0, source ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, shadowCacheCopyInstanceBuffer )
	};
	nvrhi::BindingSetHandle bindingSet = bindingCache.GetOrCreateBindingSet( bindingSetDesc, shadowCacheCopyInstLayout );
	if( !bindingSet )
	{
		return;
	}

	const nvrhi::Viewport viewport( 0.0f, ( float )atlasSize, 0.0f, ( float )atlasSize, 0.0f, 1.0f );

	nvrhi::GraphicsState state;
	state.indexBuffer = {};
	state.pipeline = shadowCacheCopyInstPipeline;
	state.framebuffer = target;
	state.bindings = { bindingSet };
	state.viewport.addViewport( viewport );
	state.viewport.addScissorRect( nvrhi::Rect( viewport ) );

	commandList->setGraphicsState( state );

	shadowCacheCopyBatchConstants_t batch;
	batch.invAtlasSize[0] = 1.0f / ( float )atlasSize;
	batch.invAtlasSize[1] = 1.0f / ( float )atlasSize;
	batch.baseInstance = baseInstance;
	batch.pad = 0;
	commandList->setPushConstants( &batch, sizeof( batch ) );

	nvrhi::DrawArguments args;
	args.vertexCount = 6;
	args.instanceCount = instanceCount;
	commandList->draw( args );
	if( concurrencyStats )
	{
		pc.passDraws[currentPass]++;
	}
}

/*
=============
idRenderBackend::ShadowCacheClearDraw

Depth-only (PS = nullptr) full-screen triangle clear to z = 1.0 over [x0, x1) x [y0, y1) of target.
=============
*/
bool idRenderBackend::ShadowCacheClearDraw( nvrhi::IFramebuffer* target, int x0, int x1, int y0, int y1 )
{
	if( target == NULL )
	{
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();

	if( !shadowCacheClearVS )
	{
		shadowCacheClearVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_clear", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
	}
	if( !shadowCacheClearVS )
	{
		return false;
	}

	const nvrhi::FramebufferInfo& info = target->getFramebufferInfo();
	if( !shadowCacheClearPipeline || !( shadowCacheClearPipelineInfo == info ) )
	{
		const uint64 compileStart = Sys_Microseconds();
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.VS = shadowCacheClearVS;
		psoDesc.PS = nullptr;
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.depthStencilState.depthTestEnable = true;
		psoDesc.renderState.depthStencilState.depthWriteEnable = true;
		psoDesc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Always;
		psoDesc.renderState.depthStencilState.stencilEnable = false;

		shadowCacheClearPipeline = device->createGraphicsPipeline( psoDesc, target );
		shadowCacheClearPipelineInfo = info;
		R_NotePipelineCompile( Sys_Microseconds() - compileStart );
	}
	if( !shadowCacheClearPipeline )
	{
		return false;
	}

	const nvrhi::Viewport viewport( ( float )x0, ( float )x1, ( float )y0, ( float )y1, 0.0f, 1.0f );

	nvrhi::GraphicsState state;
	state.indexBuffer = {};
	state.pipeline = shadowCacheClearPipeline;
	state.framebuffer = target;
	state.viewport.addViewport( viewport );
	state.viewport.addScissorRect( nvrhi::Rect( viewport ) );

	commandList->setGraphicsState( state );

	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
	if( concurrencyStats )
	{
		pc.passDraws[currentPass]++;
	}
	return true;
}

/*
=============
idRenderBackend::ShadowCacheWarmUpPipelines

Pre-compiles the shadow-cache copy, instanced copy, and depth-only clear PSOs during level-load
warmup so they never stall mid-gameplay on first shadow-cache draw.
=============
*/
void idRenderBackend::ShadowCacheWarmUpPipelines()
{
	if( deviceManager == nullptr )
	{
		return;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	if( device == nullptr || globalFramebuffers.shadowAtlasFBO == NULL || globalFramebuffers.shadowAtlasFBO->GetApiObject() == NULL )
	{
		return;
	}

	nvrhi::IFramebuffer* atlasTarget = globalFramebuffers.shadowAtlasFBO->GetApiObject();
	const nvrhi::FramebufferInfo& atlasInfo = atlasTarget->getFramebufferInfo();

	if( !shadowCacheCopyVS )
	{
		shadowCacheCopyVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_copy", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
		shadowCacheCopyPS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_copy", SHADER_STAGE_FRAGMENT, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );

		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::All;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( shadowCacheCopyConstants_t ) ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 )
		};
		shadowCacheCopyLayout = device->createBindingLayout( layoutDesc );
	}
	if( shadowCacheCopyVS && shadowCacheCopyPS && shadowCacheCopyLayout
			&& ( !shadowCacheCopyPipeline[0] || !( shadowCacheCopyPipelineInfo[0] == atlasInfo ) ) )
	{
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.bindingLayouts = { shadowCacheCopyLayout };
		psoDesc.VS = shadowCacheCopyVS;
		psoDesc.PS = shadowCacheCopyPS;
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.depthStencilState.depthTestEnable = true;
		psoDesc.renderState.depthStencilState.depthWriteEnable = true;
		psoDesc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Always;
		psoDesc.renderState.depthStencilState.stencilEnable = false;

		shadowCacheCopyPipeline[0] = device->createGraphicsPipeline( psoDesc, atlasTarget );
		shadowCacheCopyPipelineInfo[0] = atlasInfo;
	}
	if( shadowCacheCopyPipeline[0] && !shadowCacheCopyPipeline[1] )
	{
		// Cache target images share the same depth-only D32 format as shadowAtlasFBO; adopt directly
		// (ShadowCacheCopyDraw verifies shadowCacheCopyPipelineInfo[1] == info if formats ever differ).
		shadowCacheCopyPipeline[1] = shadowCacheCopyPipeline[0];
		shadowCacheCopyPipelineInfo[1] = shadowCacheCopyPipelineInfo[0];
	}

	if( !shadowCacheCopyInstVS )
	{
		shadowCacheCopyInstVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_copy_inst", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
		shadowCacheCopyInstPS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_copy_inst", SHADER_STAGE_FRAGMENT, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );

		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::All;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( shadowCacheCopyBatchConstants_t ) ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 )
		};
		shadowCacheCopyInstLayout = device->createBindingLayout( layoutDesc );
	}
	if( shadowCacheCopyInstVS && shadowCacheCopyInstPS && shadowCacheCopyInstLayout
			&& ( !shadowCacheCopyInstPipeline || !( shadowCacheCopyInstPipelineInfo == atlasInfo ) ) )
	{
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.bindingLayouts = { shadowCacheCopyInstLayout };
		psoDesc.VS = shadowCacheCopyInstVS;
		psoDesc.PS = shadowCacheCopyInstPS;
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.depthStencilState.depthTestEnable = true;
		psoDesc.renderState.depthStencilState.depthWriteEnable = true;
		psoDesc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Always;
		psoDesc.renderState.depthStencilState.stencilEnable = false;

		shadowCacheCopyInstPipeline = device->createGraphicsPipeline( psoDesc, atlasTarget );
		shadowCacheCopyInstPipelineInfo = atlasInfo;
	}

	if( !shadowCacheClearVS )
	{
		shadowCacheClearVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/shadow_cache_clear", SHADER_STAGE_VERTEX, "", idList<shaderMacro_t>(), true, LAYOUT_DRAW_VERT ) );
	}
	if( shadowCacheClearVS && ( !shadowCacheClearPipeline || !( shadowCacheClearPipelineInfo == atlasInfo ) ) )
	{
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.VS = shadowCacheClearVS;
		psoDesc.PS = nullptr;
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.depthStencilState.depthTestEnable = true;
		psoDesc.renderState.depthStencilState.depthWriteEnable = true;
		psoDesc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Always;
		psoDesc.renderState.depthStencilState.stencilEnable = false;

		shadowCacheClearPipeline = device->createGraphicsPipeline( psoDesc, atlasTarget );
		shadowCacheClearPipelineInfo = atlasInfo;
	}
}

// S5: what drew a place of a cache image ( idRenderBackend::shadowCacheMark_t::kind ), and its colour in r_shadowCacheDebug
enum shadowCacheDebugKind_t
{
	SCDM_BUILT,			// a build in full: blue
	SCDM_STRIP,			// a strip a cascade window gained: yellow
	SCDM_REPAIR,		// a rectangle that holds a repair: green
	SCDM_ADDED,			// casters drawn on top of the whole map: a magenta frame inside the panel's edge
	SCDM_HEALED,		// a scroll drawn as a whole window: cyan
	SCDM_NUM_KINDS
};

#define SHADOWCACHE_DEBUG_FADE		120		// S5: main views a mark stays on r_shadowCacheDebug's panels, fading

/*
=============
idRenderBackend::ShadowCacheDebugDraw

r_shadowCacheDebug ( S5; 08 section 11: "show where texels came from" ). The main view's cache maps as the cache stores
them, in panels along the bottom of the screen: 1 the primary sun's cascade maps, at the size this view's ops have them,
2 also the cache atlas of the local lights, whole. Over them the marks of the last SHADOWCACHE_DEBUG_FADE main views,
fading: the places ShadowCacheDrawStaticMaps drew into, coloured by what drew them ( shadowCacheDebugKind_t ); a white
cross where a cascade window's logical texel 0 lies in its map ( toroidal storage, S4 ); this frame's reused units of the
atlas framed green. A screenshot draws a fresh frame, whose ops mostly reuse: the fading marks show what came before.
Called from R_ShadowCacheDebugTools inside the debug tools; sets its own state, as they do.
=============
*/
void idRenderBackend::ShadowCacheDebugDraw()
{
	const int mode = r_shadowCacheDebug.GetInteger();
	if( mode <= 0 || viewDef == NULL || !viewDef->isMainView || viewDef->isSubview || renderSystem->GetWidth() <= 0 || renderSystem->GetHeight() <= 0 )
	{
		return;
	}

	struct panel_t
	{
		idImage*	image;
		int			target;		// as a mark's: -1 the cache atlas, 0..4 a cascade map
		int			res;		// the texels the panel shows, from the image's corner ( 0, 0 )
		float		x;			// the panel on the screen, in 0..1 with y down
		float		y;
		float		w;
		float		h;
		int			wrap[2];	// a cascade map's logical texel 0; -1 = none
	};
	panel_t panels[SHADOWCACHE_MAX_CASCADES + 1];
	int numPanels = 0;
	const float aspect = ( float )renderSystem->GetHeight() / ( float )renderSystem->GetWidth();		// panels square in pixels

	// the sun's cascade maps, at the size this view's ops have them
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( !vLight->isPrimarySun || !vLight->parallel || vLight->shadowOp == 0 )
		{
			continue;
		}
		const shadowCacheOp_t* ops = &viewDef->shadowOps[vLight->shadowOp - 1];
		const int numCascades = Min( viewDef->shadowSkipSet.shadowMapSplits + 1, ( int )SHADOWCACHE_MAX_CASCADES );
		for( int i = 0; i < numCascades; i++ )
		{
			if( ops[i].target < 0 || ops[i].target >= SHADOWCACHE_MAX_CASCADES || ops[i].size <= 0 )
			{
				continue;
			}
			panel_t& p = panels[numPanels++];
			p.image = globalImages->shadowCacheCascadeImage[ops[i].target];
			p.target = ops[i].target;
			p.res = ops[i].size;
			p.h = 0.19f;
			p.w = p.h * aspect;
			p.x = 0.01f + ( float )i * ( p.w + 0.005f );
			p.y = 0.8f;
			p.wrap[0] = ops[i].wrap[0];
			p.wrap[1] = ops[i].wrap[1];
		}
		break;
	}
	// 2: the cache atlas, whole
	if( mode >= 2 && r_shadowCache.GetInteger() >= 2 && globalImages->shadowCacheAtlasImage->IsLoaded() )		// below 2 the atlas is stale
	{
		panel_t& p = panels[numPanels++];
		p.image = globalImages->shadowCacheAtlasImage;
		p.target = -1;
		p.res = p.image->GetUploadWidth();
		p.h = 0.36f;
		p.w = p.h * aspect;
		p.x = 0.99f - p.w;
		p.y = 0.63f;
		p.wrap[0] = -1;
		p.wrap[1] = -1;
	}

	// the unit quad ( testImageSurface: x, y and s, t in 0..1 ) over x..x + w, y..y + h of the screen ( 0..1, y down ), with the
	// texture coordinates s0..s1, t0..t1
	auto quad = [this]( float x, float y, float w, float h, float s0, float t0, float s1, float t1 )
	{
		float texS[4] = { s1 - s0, 0.0f, 0.0f, s0 };
		float texT[4] = { 0.0f, t1 - t0, 0.0f, t0 };
		renderProgManager.SetRenderParm( RENDERPARM_TEXTUREMATRIX_S, texS );
		renderProgManager.SetRenderParm( RENDERPARM_TEXTUREMATRIX_T, texT );
		const idRenderMatrix mvp(
			2.0f * w, 0.0f, 0.0f, 2.0f * x - 1.0f,
			0.0f, -2.0f * h, 0.0f, 1.0f - 2.0f * y,
			0.0f, 0.0f, 0.0f, 0.5f,
			0.0f, 0.0f, 0.0f, 1.0f );
		RB_SetMVP( mvp );
		DrawElementsWithCounters( &testImageSurface );
	};
	// a frame two pixels wide just inside x..x + w, y..y + h
	const float lineX = 2.0f / ( float )renderSystem->GetWidth();
	const float lineY = 2.0f / ( float )renderSystem->GetHeight();
	auto frame = [&quad, lineX, lineY]( float x, float y, float w, float h )
	{
		quad( x, y, w, lineY, 0.0f, 0.0f, 0.0f, 0.0f );
		quad( x, y + h - lineY, w, lineY, 0.0f, 0.0f, 0.0f, 0.0f );
		quad( x, y, lineX, h, 0.0f, 0.0f, 0.0f, 0.0f );
		quad( x + w - lineX, y, lineX, h, 0.0f, 0.0f, 0.0f, 0.0f );
	};

	renderProgManager.SetRenderParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );
	float texGenEnabled[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	renderProgManager.SetRenderParm( RENDERPARM_TEXGEN_0_ENABLED, texGenEnabled );
	RB_SetVertexColorParms( SVC_IGNORE );

	// the maps as the cache stores them. A depth image samples as ( depth, 0, 0 ): far is bright red. Drawn at half
	// strength so that the marks over them stand out. Only on Vulkan: a depth image carries a comparison sampler, which a
	// plain Sample may not use on D3D12 ( O2-1 ); there a panel is grey and the marks are drawn over it
	const bool sampleMaps = deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN;
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS | GLS_CULL_TWOSIDED );
	for( int n = 0; n < numPanels; n++ )
	{
		const panel_t& p = panels[n];
		if( p.image == NULL || !p.image->IsLoaded() || p.res <= 0 )
		{
			continue;
		}
		if( !sampleMaps )
		{
			renderProgManager.BindShader_Color();
			GL_Color( 0.15f, 0.15f, 0.15f, 1.0f );
			quad( p.x, p.y, p.w, p.h, 0.0f, 0.0f, 0.0f, 0.0f );
			continue;
		}
		GL_Color( 0.5f, 0.5f, 0.5f, 1.0f );
		const float side = ( float )p.image->GetUploadWidth();
		GL_SelectTexture( 0 );
		p.image->Bind();
		renderProgManager.BindShader_TextureVertexColor();
		quad( p.x, p.y, p.w, p.h, 0.0f, 0.0f, ( float )p.res / side, ( float )p.res / side );
	}

	// over them, the marks, fading; this frame's reused units of the atlas; a cascade's first texel
	GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS | GLS_CULL_TWOSIDED );
	renderProgManager.BindShader_Color();
	static const float colors[SCDM_NUM_KINDS][3] =
	{
		{ 0.2f, 0.4f, 1.0f },		// SCDM_BUILT
		{ 1.0f, 0.9f, 0.1f },		// SCDM_STRIP
		{ 0.15f, 1.0f, 0.25f },		// SCDM_REPAIR ( not red: the maps are red )
		{ 1.0f, 0.2f, 1.0f },		// SCDM_ADDED
		{ 0.1f, 1.0f, 1.0f }		// SCDM_HEALED
	};
	const unsigned int first = ( shadowCacheNumMarks > ( unsigned int )SHADOWCACHE_NUM_MARKS ) ? shadowCacheNumMarks - SHADOWCACHE_NUM_MARKS : 0;
	for( int n = 0; n < numPanels; n++ )
	{
		const panel_t& p = panels[n];
		if( p.res <= 0 )
		{
			continue;
		}
		const float sx = p.w / ( float )p.res;
		const float sy = p.h / ( float )p.res;
		for( unsigned int k = first; k < shadowCacheNumMarks; k++ )
		{
			const shadowCacheMark_t& m = shadowCacheMarks[k & ( SHADOWCACHE_NUM_MARKS - 1 )];
			const int age = shadowCacheDebugFrame - m.frame;
			if( m.target != p.target || age < 0 || age >= SHADOWCACHE_DEBUG_FADE || m.kind < 0 || m.kind >= SCDM_NUM_KINDS )
			{
				continue;
			}
			GL_Color( colors[m.kind][0], colors[m.kind][1], colors[m.kind][2], 0.5f * ( 1.0f - ( float )age / ( float )SHADOWCACHE_DEBUG_FADE ) );
			const float x = p.x + ( float )m.x0 * sx;
			const float y = p.y + ( float )m.y0 * sy;
			const float w = ( float )( m.x1 - m.x0 ) * sx;
			const float h = ( float )( m.y1 - m.y0 ) * sy;
			if( m.kind == SCDM_ADDED )
			{
				// an addition covers the whole window: its frame is drawn two lines inside the panel's edge
				frame( x + 2.0f * lineX, y + 2.0f * lineY, w - 4.0f * lineX, h - 4.0f * lineY );
			}
			else
			{
				quad( x, y, w, h, 0.0f, 0.0f, 0.0f, 0.0f );
			}
		}
		if( p.target < 0 )
		{
			// this frame's reused units of the cache atlas
			GL_Color( 0.2f, 1.0f, 0.3f, 0.8f );
			for( int i = 0; i < viewDef->numShadowOps; i++ )
			{
				const shadowCacheOp_t& op = viewDef->shadowOps[i];
				if( op.target == -1 && ( op.flags & ( SCOP_REBUILD | SCOP_SCROLL ) ) == 0 )
				{
					frame( p.x + ( float )op.x * sx, p.y + ( float )op.y * sy, ( float )op.size * sx, ( float )op.size * sy );
				}
			}
		}
		else if( p.wrap[0] >= 0 && p.wrap[1] >= 0 )
		{
			// where the window's logical texel 0 lies: the seams of toroidal storage
			GL_Color( 1.0f, 1.0f, 1.0f, 0.7f );
			quad( p.x + ( float )p.wrap[0] * sx, p.y, lineX, p.h, 0.0f, 0.0f, 0.0f, 0.0f );
			quad( p.x, p.y + ( float )p.wrap[1] * sy, p.w, lineY, 0.0f, 0.0f, 0.0f, 0.0f );
		}
	}

	shadowCacheDebugFrame++;		// the marks' clock: one tick per main view drawn with the view on
}

/*
=============
idRenderBackend::ShadowCacheDrawStaticMaps

The static maps of this view's cached units ( S2c ): each unit's region of its cache image is cleared and
its static casters are drawn into it, with the state ShadowMapPassFast draws any caster with. S3a: only
the ops flagged SCOP_REBUILD are drawn ( a reused unit's map is already in its cache image ); each region
drawn is stamped with the op's serial ( D74 ), the stamp the copy pass checks. Runs in its own main block,
MRB_SHADOW_CACHE, before the atlas block opens ( D70 ); every rebuild of the view precedes every copy.
S4: an op flagged SCOP_SCROLL clears and draws only the strips its cascade's window gained, in toroidal
storage, on top of the build it names; when that build is not in the map, the whole window instead.
S5: its rectangles are the strips and the repairs; with SCOP_ADD the casters that joined the static
maps this frame are then drawn over the whole window, without a clear. With r_shadowCacheDebug on,
every place drawn into is marked for the debug view.
=============
*/
void idRenderBackend::ShadowCacheDrawStaticMaps()
{
	// S5: r_shadowCacheDebug's marks, in the cache image's own texels
	const bool debugMarks = r_shadowCacheDebug.GetInteger() > 0;
	if( debugMarks && !shadowCacheDebugWasOn )
	{
		shadowCacheNumMarks = 0;		// marks made before the view went off would look fresh: their clock stood still
	}
	shadowCacheDebugWasOn = debugMarks;
	auto mark = [this, debugMarks]( int target, int kind, int x0, int y0, int x1, int y1 )
	{
		if( debugMarks )
		{
			shadowCacheMark_t& m = shadowCacheMarks[shadowCacheNumMarks++ & ( SHADOWCACHE_NUM_MARKS - 1 )];
			m.frame = shadowCacheDebugFrame;
			m.target = ( short )target;
			m.kind = ( short )kind;
			m.x0 = ( short )x0;
			m.y0 = ( short )y0;
			m.x1 = ( short )x1;
			m.y1 = ( short )y1;
		}
	};

	// S3a: a view whose units are all reused has nothing to draw here, and opens no block
	bool anyRebuild = false;
	for( int i = 0; i < viewDef->numShadowOps && !anyRebuild; i++ )
	{
		anyRebuild = ( viewDef->shadowOps[i].flags & ( SCOP_REBUILD | SCOP_SCROLL ) ) != 0;
	}
	if( !anyRebuild )
	{
		return;
	}

	renderLog.OpenMainBlock( MRB_SHADOW_CACHE );
	renderLog.OpenBlock( "Render_ShadowCache", colorYellow );

	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();

	// the six cache targets, found once for this view: the atlas at index 0, cascade map i at i + 1
	// ( Framebuffer::Find is a string search; never keep these past the view )
	Framebuffer* targets[6];
	for( int i = 0; i < 6; i++ )
	{
		targets[i] = ShadowCacheTarget( i - 1, NULL );
	}

	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->shadowOp == 0 )
		{
			continue;
		}
		const shadowCacheOp_t* ops = &viewDef->shadowOps[vLight->shadowOp - 1];
		const bool spot = !vLight->parallel && !vLight->pointLight;
		const int numSides = vLight->parallel ? ( viewDef->shadowSkipSet.shadowMapSplits + 1 ) : ( spot ? 1 : 6 );

		for( int i = 0; i < numSides; i++ )
		{
			const shadowCacheOp_t& op = ops[i];
			if( ( op.flags & ( SCOP_REBUILD | SCOP_SCROLL ) ) == 0 )
			{
				continue;		// the map is in the cache from an earlier frame
			}
			Framebuffer* target = targets[op.target + 1];
			if( target == NULL )
			{
				continue;
			}
			const int bit = 1 << i;

			if( ( op.flags & SCOP_SCROLL ) != 0 )
			{
				// S4: a cascade whose window moved by whole texels. Its strips are cleared and drawn, each in the 1, 2 or 4 pieces
				// it occupies in toroidal storage, on top of the build the frontend names. When that build is not in the map ( a
				// frame that drew it was never executed, or the images were lost ) the whole window is drawn instead, from the same
				// chain: a frame that scrolls has gathered in full ( the heal ). S5: the op's rectangles are its strips and its
				// repairs, up to SHADOWCACHE_MAX_RECTS, all cleared before any is drawn; then, with SCOP_ADD, the casters that
				// joined the static maps this frame are drawn over the whole window without a clear: a depth map keeps the
				// nearest depth, so the map then holds what it would drawn again with them. The heal draws them with the rest
				shadowCacheRect_t rects[SHADOWCACHE_MAX_RECTS];
				int masks[SHADOWCACHE_MAX_RECTS];
				int numRects = op.numRects;
				const byte* bits = op.stripBits;
				const bool heal = op.baseSerial == 0 || shadowCacheBuilt[R_ShadowCacheSlot( op )] != op.baseSerial;
				if( heal )
				{
					rects[0] = { 0, 0, op.size, op.size };
					masks[0] = bit | SCB_STATIC;
					numRects = 1;
					bits = vLight->shadowCasterBits;
					shadowCacheHeals++;
				}
				else
				{
					assert( numRects >= 0 && numRects <= SHADOWCACHE_MAX_RECTS );
					numRects = Min( Max( numRects, 0 ), SHADOWCACHE_MAX_RECTS );
					for( int r = 0; r < numRects; r++ )
					{
						rects[r] = op.rects[r];
						masks[r] = SCB_STATIC | ( 1 << r );		// a rectangle's bit and the static bit ( R_ShadowCacheCasterBits )
					}
				}
				shadowCacheToroidalRect_t pieces[SHADOWCACHE_MAX_RECTS][4];
				int numPieces[SHADOWCACHE_MAX_RECTS];
				bool clearOk = true;
				for( int r = 0; r < numRects; r++ )
				{
					numPieces[r] = R_ShadowCacheToroidalRects( op.wrap[0], op.wrap[1], op.size, rects[r], pieces[r] );
					for( int p = 0; p < numPieces[r]; p++ )
					{
						const shadowCacheRect_t& ph = pieces[r][p].physical;
						mark( op.target, heal ? SCDM_HEALED : ( ( ( op.repairs >> r ) & 1 ) ? SCDM_REPAIR : SCDM_STRIP ), ph.x0, ph.y0, ph.x1, ph.y1 );
						// the piece back to the far depth ( res 0: a clear, as below )
						bool ok = false;
						if( r_shadowCacheInstancedCopy.GetBool() )
						{
							ok = ShadowCacheClearDraw( target->GetApiObject(), ph.x0, ph.x1, ph.y0, ph.y1 );
						}
						else
						{
							shadowCacheCopyConstants_t constants;
							memset( &constants, 0, sizeof( constants ) );
							ok = ShadowCacheCopyDraw( target->GetApiObject(), 1, globalImages->blackImage->GetTextureHandle().Get(), constants, &pieces[r][p].physical );
						}
						if( !ok )
						{
							clearOk = false;
						}
					}
				}
				ResetGraphicsStateCache();
				if( !clearOk )
				{
					continue;
				}

				// WP-RR6 (R-15b): single walk over vLight->globalShadows bucketing matching static casters
				// into per-rect and SCOP_ADD flat arrays instead of re-walking the chain per (rect, piece).
				const bool wantAdd = !heal && ( op.flags & SCOP_ADD ) != 0;
				if( bits != NULL && ( numRects > 0 || wantAdd ) )
				{
					for( int r = 0; r < numRects; r++ )
					{
						shadowRectBuckets[r].SetNum( 0 );
					}
					shadowAddBucket.SetNum( 0 );

					int casterIndex = 0;
					const int numBits = vLight->numShadowCasterBits;
					for( const drawSurf_t* drawSurf = vLight->globalShadows; drawSurf != NULL; drawSurf = drawSurf->nextOnLight, casterIndex++ )
					{
						assert( casterIndex < numBits );
						const int b = ( casterIndex < numBits ) ? bits[casterIndex] : SCB_SIDE_MASK;
						if( ( b & SCB_STATIC ) == 0 )
						{
							continue;
						}
						if( drawSurf->numIndexes == 0 || drawSurf->material == NULL || drawSurf->material->Coverage() == MC_TRANSLUCENT )
						{
							continue;
						}
						if( heal )
						{
							if( ( b & masks[0] ) == masks[0] )
							{
								shadowRectBuckets[0].Append( drawSurf );
							}
						}
						else
						{
							for( int r = 0; r < numRects; r++ )
							{
								if( ( b & ( 1 << r ) ) != 0 )
								{
									shadowRectBuckets[r].Append( drawSurf );
								}
							}
							if( wantAdd && ( b & SCB_ADDED ) != 0 )
							{
								shadowAddBucket.Append( drawSurf );
							}
						}
					}

					for( int r = 0; r < numRects; r++ )
					{
						const int bucketNum = shadowRectBuckets[r].Num();
						if( bucketNum == 0 )
						{
							continue;
						}
						for( int p = 0; p < numPieces[r]; p++ )
						{
							ShadowMapPassFastArray( shadowRectBuckets[r].Ptr(), bucketNum, vLight, i, false, &op, target, &pieces[r][p] );
						}
					}

					// S5: the casters that joined the static maps this frame, on top of the whole window
					if( wantAdd )
					{
						mark( op.target, SCDM_ADDED, 0, 0, op.size, op.size );
						const int addNum = shadowAddBucket.Num();
						if( addNum > 0 )
						{
							const shadowCacheRect_t whole = { 0, 0, op.size, op.size };
							shadowCacheToroidalRect_t wholePieces[4];
							const int numWhole = R_ShadowCacheToroidalRects( op.wrap[0], op.wrap[1], op.size, whole, wholePieces );
							for( int p = 0; p < numWhole; p++ )
							{
								ShadowMapPassFastArray( shadowAddBucket.Ptr(), addNum, vLight, i, false, &op, target, &wholePieces[p] );
							}
						}
					}
				}

				shadowCacheBuilt[R_ShadowCacheSlot( op )] = op.serial;		// D74: only the backend knows that the map was drawn
				continue;
			}

			bool clearOk = false;
			if( r_shadowCacheInstancedCopy.GetBool() )
			{
				clearOk = ShadowCacheClearDraw( target->GetApiObject(), op.x, op.x + op.size, op.y, op.y + op.size );
			}
			else
			{
				shadowCacheCopyConstants_t constants;
				memset( &constants, 0, sizeof( constants ) );
				constants.tileOrigin[0] = op.x;
				constants.tileOrigin[1] = op.y;
				constants.tileRes = op.size;
				// the unit's region back to the far depth. The clear mode reads no texel, but the layout needs a
				// texture: one that is never a render target, so the clear causes no state change anywhere
				clearOk = ShadowCacheCopyDraw( target->GetApiObject(), 1, globalImages->blackImage->GetTextureHandle().Get(), constants );
			}
			ResetGraphicsStateCache();
			if( !clearOk )
			{
				continue;
			}

			// the static casters that reach this side
			ShadowMapPassFast( vLight->globalShadows, vLight, spot ? -1 : i, false, vLight->shadowCasterBits, bit | SCB_STATIC, bit | SCB_STATIC, &op, target );
			mark( op.target, SCDM_BUILT, op.x, op.y, op.x + op.size, op.y + op.size );

			shadowCacheBuilt[R_ShadowCacheSlot( op )] = op.serial;		// D74: only the backend knows that the map was drawn
		}
	}

	if( previousFramebuffer != NULL )
	{
		previousFramebuffer->Bind();
	}
	else
	{
		Framebuffer::Unbind();
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();

	// X0's rule for a main block ( the doc comment of ResetGraphicsStateCache ): a main-block open or
	// close ends the Vulkan render pass, so the engine's state cache must forget what it thinks is bound
	ResetGraphicsStateCache();
}
