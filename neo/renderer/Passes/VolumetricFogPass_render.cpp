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
#include <precompiled.h>
#pragma hdrstop

#include "renderer/RenderCommon.h"

#include "VolumetricFogPass.h"
#include "VolumetricFogPass_cb.h"
#include "VolumetricFogPass_local.h"
#include "LightFroxelPass.h"
#include "SsrPass.h"
#include "PprPass.h"
#include "renderer/VolumetricFog.h"		// the take rule and the reach
#include "sys/DeviceManager.h"			// WP-R3: deviceManager->GetComputeWaveOpsSupported() for the wave-cull inject

/*
========================
VolumetricFogPass::DrawSkyMask

Marks the pixels of the fog view that show a sky surface ( a material of sort SS_PORTAL_SKY: it writes depth, so by
its depth the sky would stand as near as the brush that carries it ). The apply fogs a marked pixel as infinitely
far ( D52 ). Called right behind the depth prepass: the sky surfaces are drawn once more with the engine's colour
program, depth test EQUAL and no depth write, into a mask that shares the view's depth image, so a mark stands
exactly where the prepass left a sky surface visible. It opens no main block; the caller resets the graphics
state cache behind it.
========================
*/
void VolumetricFogPass::ClearSkyMask()
{
	m_SkyMask = NULL;
	m_SkyMaskMsaa = NULL;
	m_SkyMaskView = NULL;
}

void VolumetricFogPass::ResetForLevelLoad()
{
	// WP-SFX5 (P0-8): purge external binding caches, raw world/view pointers, and temporal history
	// while keeping all compiled compute/graphics PSOs (including m_ApplyPipelines, m_SkyMaskResolvePipelines, and FroxelMediaLayers PSOs).
	InvalidateInjectSets();
	m_SliceMaskSet = nullptr;
	memset( m_SliceMaskSetKey, 0, sizeof( m_SliceMaskSetKey ) );
	m_HistoryValid = false;
	m_HistoryFrame = -1;
	m_PrevNumRecords = 0;
	m_PrevBoxValid = false;
	m_PrevFallbackStamp = 0;
	m_LastLightGridWorld = NULL;
	m_RenderedView = NULL;
	m_CurrentFogParmsValid = false;
	m_FogLightPath = false;
	m_ApplyTarget = nullptr;
	m_ApplyColor = NULL;
	m_SkyMaskResolveTarget = nullptr;
	m_SkyMaskResolveColor = NULL;
	ClearSkyMask();
	m_ProbeWait = 0;
	m_ProbeStaged = false;
	m_ProbeHasPixel = false;
	m_ProbeHasPixelLate = false;
	m_ProbeLateColor = NULL;
	m_ProbeLateView = NULL;
	m_Layers.ResetForLevelLoad();
}

void VolumetricFogPass::WarmUpPipelines( nvrhi::IFramebuffer* applyColorFB, nvrhi::Format applyColorFmt, uint32_t applySamples, nvrhi::IFramebuffer* skyMaskFB, nvrhi::Format skyMaskFmt )
{
	if( !m_Device )
	{
		return;
	}
	if( applyColorFB != nullptr && m_ApplyVS && m_ApplyLayout )
	{
		if( m_ApplyColorFormat != applyColorFmt || m_ApplySampleCount != applySamples )
		{
			for( int i = 0; i < 3; i++ )
			{
				m_ApplyPipelines[i] = nullptr;
			}
			m_ApplyColorFormat = applyColorFmt;
			m_ApplySampleCount = applySamples;
		}
		auto warmApplyVariant = [&]( int variant, nvrhi::IShader* ps )
		{
			if( ps == nullptr || m_ApplyPipelines[variant] )
			{
				return;
			}
			nvrhi::GraphicsPipelineDesc psoDesc;
			psoDesc.bindingLayouts = { m_ApplyLayout };
			psoDesc.VS = m_ApplyVS;
			psoDesc.PS = ps;
			psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
			psoDesc.renderState.rasterState.setCullNone();
			psoDesc.renderState.depthStencilState.depthTestEnable = false;
			psoDesc.renderState.depthStencilState.depthWriteEnable = false;
			psoDesc.renderState.depthStencilState.stencilEnable = false;
			psoDesc.renderState.blendState.targets[0].blendEnable = true;
			psoDesc.renderState.blendState.targets[0].srcBlend = nvrhi::BlendFactor::One;
			psoDesc.renderState.blendState.targets[0].destBlend = nvrhi::BlendFactor::SrcAlpha;
			psoDesc.renderState.blendState.targets[0].srcBlendAlpha = nvrhi::BlendFactor::Zero;
			psoDesc.renderState.blendState.targets[0].destBlendAlpha = nvrhi::BlendFactor::One;
			m_ApplyPipelines[variant] = R_CreateGraphicsPipelineTimed( m_Device, psoDesc, applyColorFB );
		};
		if( applySamples > 1u )
		{
			warmApplyVariant( 1, m_ApplyPSMsaa );
			warmApplyVariant( 2, m_ApplyPSMsaaSky );
		}
		else
		{
			warmApplyVariant( 0, m_ApplyPS );
		}
	}

	if( applySamples > 1u && skyMaskFB != nullptr && m_ApplyVS && m_SkyMaskResolveLayout )
	{
		if( m_SkyMaskResolveFormat != skyMaskFmt )
		{
			for( int i = 0; i < 3; i++ )
			{
				m_SkyMaskResolvePipelines[i] = nullptr;
			}
			m_SkyMaskResolveFormat = skyMaskFmt;
		}
		const int c = ( applySamples >= 8u ) ? 2 : ( applySamples >= 4u ) ? 1 : 0;
		if( m_SkyMaskResolvePS[c] && !m_SkyMaskResolvePipelines[c] )
		{
			nvrhi::GraphicsPipelineDesc psoDesc;
			psoDesc.bindingLayouts = { m_SkyMaskResolveLayout };
			psoDesc.VS = m_ApplyVS;
			psoDesc.PS = m_SkyMaskResolvePS[c];
			psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
			psoDesc.renderState.rasterState.setCullNone();
			psoDesc.renderState.rasterState.enableScissor();
			psoDesc.renderState.depthStencilState.depthTestEnable = false;
			psoDesc.renderState.depthStencilState.depthWriteEnable = false;
			psoDesc.renderState.depthStencilState.stencilEnable = false;
			m_SkyMaskResolvePipelines[c] = R_CreateGraphicsPipelineTimed( m_Device, psoDesc, skyMaskFB );
		}
	}

	m_Layers.WarmUpPipelines();
}

bool VolumetricFogPass::ResolveSkyMaskFromMsaa( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::ITexture* mask, nvrhi::ITexture* maskMsaa, int sampleCount )
{
	if( mask == NULL || maskMsaa == NULL || !m_ApplyVS || !m_SkyMaskResolveLayout )
	{
		return false;
	}
	const int c = ( sampleCount >= 8 ) ? 2 : ( sampleCount >= 4 ) ? 1 : 0;
	if( !m_SkyMaskResolvePS[c] )
	{
		return false;
	}
	const nvrhi::Format maskFmt = mask->getDesc().format;
	if( !m_SkyMaskResolveTarget || m_SkyMaskResolveColor != mask )
	{
		m_SkyMaskResolveTarget = m_Device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( mask ) );
		m_SkyMaskResolveColor = mask;
		if( m_SkyMaskResolveFormat != maskFmt )
		{
			for( int i = 0; i < 3; i++ )
			{
				m_SkyMaskResolvePipelines[i] = nullptr;
			}
			m_SkyMaskResolveFormat = maskFmt;
		}
	}
	if( !m_SkyMaskResolveTarget )
	{
		return false;
	}
	if( !m_SkyMaskResolvePipelines[c] )
	{
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.bindingLayouts = { m_SkyMaskResolveLayout };
		psoDesc.VS = m_ApplyVS;
		psoDesc.PS = m_SkyMaskResolvePS[c];
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.rasterState.enableScissor();
		psoDesc.renderState.depthStencilState.depthTestEnable = false;
		psoDesc.renderState.depthStencilState.depthWriteEnable = false;
		psoDesc.renderState.depthStencilState.stencilEnable = false;
		m_SkyMaskResolvePipelines[c] = R_CreateGraphicsPipelineTimed( m_Device, psoDesc, m_SkyMaskResolveTarget );
	}
	if( !m_SkyMaskResolvePipelines[c] )
	{
		return false;
	}

	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::Texture_SRV( 0, maskMsaa )
	};
	nvrhi::BindingSetHandle bindingSet = backEnd.bindingCache.GetOrCreateBindingSet( setDesc, m_SkyMaskResolveLayout );
	if( !bindingSet )
	{
		return false;
	}

	const nvrhi::TextureDesc& maskDesc = mask->getDesc();
	const bool fullView = ( viewDef->viewport.x1 == 0 && viewDef->viewport.y1 == 0
							&& ( viewDef->viewport.x2 + 1 ) == ( int )maskDesc.width
							&& ( viewDef->viewport.y2 + 1 ) == ( int )maskDesc.height );
	if( !fullView && !m_SkyMaskEmpty )
	{
		commandList->clearTextureFloat( mask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_SkyMaskEmpty = true;
	}

	const nvrhi::Viewport viewport( ( float )viewDef->viewport.x1, ( float )( viewDef->viewport.x2 + 1 ),
									( float )viewDef->viewport.y1, ( float )( viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );
	nvrhi::GraphicsState state;
	state.indexBuffer = {};
	state.pipeline = m_SkyMaskResolvePipelines[c];
	state.framebuffer = m_SkyMaskResolveTarget;
	state.bindings = { bindingSet };
	state.viewport.addViewport( viewport );
	state.viewport.addScissorRect( nvrhi::Rect( viewport ) );
	commandList->setGraphicsState( state );

	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
	backEnd.ResetGraphicsStateCache();
	if( backEnd.concurrencyStats )
	{
		backEnd.pc.passDraws[backEnd.currentPass]++;
	}
	m_SkyMaskEmpty = false;
	return true;
}

void VolumetricFogPass::DrawSkyMask( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, bool msaaDepthResolved )
{
	ZonesRead();				// V6: once a frame, before any zone of the frame begins
	ClearSkyMask();

	if( !FroxelHasMedium( viewDef ) )
	{
		return;					// clear air: the pass does nothing in this view
	}

	nvrhi::ITexture* depth = globalImages->currentDepthImage->GetTextureHandle().Get();
	if( depth == NULL )
	{
		return;
	}

	// The target is an engine framebuffer, because the engine's draw path keys its pipelines by one. The engine
	// deletes every framebuffer on a resize, behind ClearCaches, so no pointer to it is kept past this call; a pass
	// made later ( a map load, the cvar ) finds and takes over the one an earlier pass made
	const nvrhi::TextureDesc& depthDesc = depth->getDesc();
	Framebuffer* target = Framebuffer::Find( FROXEL_SKYMASK_TARGET );
	if( target == NULL )
	{
		nvrhi::TextureDesc desc;
		desc.width = depthDesc.width;
		desc.height = depthDesc.height;
		desc.format = nvrhi::Format::R8_UNORM;
		desc.isRenderTarget = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.debugName = "Fog/SkyMask";
		nvrhi::TextureHandle mask = m_Device->createTexture( desc );

		target = new Framebuffer( FROXEL_SKYMASK_TARGET, nvrhi::FramebufferDesc().addColorAttachment( mask ).setDepthAttachment( depth ) );
		m_SkyMaskEmpty = false;				// a new texture holds anything
	}
	const nvrhi::FramebufferDesc& targetDesc = target->GetApiObject()->getDesc();
	if( targetDesc.depthAttachment.texture != depth )
	{
		// Made for another depth image: no mask, and the apply then leaves the view unfogged. The engine re-makes
		// the depth image only where it deletes every framebuffer too ( Framebuffer::ResizeFramebuffers ), so this
		// is the fault of a later change: say so, once
		static bool warned = false;
		if( !warned )
		{
			warned = true;
			idLib::Warning( "VolumetricFogPass: the framebuffer %s belongs to another depth image, the view gets no fog", FROXEL_SKYMASK_TARGET );
		}
		return;
	}
	nvrhi::ITexture* mask = targetDesc.colorAttachments[0].texture;

	ZoneBegin( commandList, FOG_ZONE_SKY );		// V6: the clear and the draws

	int firstSkySurf = -1;
	for( int i = 0; i < viewDef->numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = viewDef->drawSurfs[i];
		const idMaterial* material = surf->material;
		if( material != NULL && material->GetSort() == SS_PORTAL_SKY && material->Coverage() != MC_TRANSLUCENT )
		{
			firstSkySurf = i;
			break;
		}
	}

	Framebuffer* previous = backEnd.currentFrameBuffer;
	auto emitSkySurfs = [&]( Framebuffer* fb, int startIdx, bool& emptyFlag ) -> bool
	{
		bool drawn = false;
		for( int i = startIdx; i < viewDef->numDrawSurfs; i++ )
		{
			const drawSurf_t* surf = viewDef->drawSurfs[i];
			const idMaterial* material = surf->material;
			if( material == NULL || material->GetSort() != SS_PORTAL_SKY || material->Coverage() == MC_TRANSLUCENT )
			{
				continue;			// not a sky surface, or one that left no depth
			}
			if( !drawn )
			{
				fb->Bind();
				backEnd.GL_State( GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
				backEnd.GL_Color( 1.0f, 1.0f, 1.0f, 1.0f );
				backEnd.currentSpace = NULL;
				drawn = true;
				emptyFlag = false;
			}
			if( surf->space != backEnd.currentSpace )
			{
				RB_SetMVP( surf->space->mvp );
				backEnd.currentSpace = surf->space;
			}
			if( surf->jointCache )
			{
				renderProgManager.BindShader_ColorSkinned();
			}
			else
			{
				renderProgManager.BindShader_Color();
			}
			backEnd.DrawElementsWithCounters( surf );
		}
		return drawn;
	};

	nvrhi::ITexture* msaaDepth = globalFramebuffers.msaaDepth;
	const bool sampleRateOk = ( deviceManager != NULL && deviceManager->GetSampleRateShadingSupported() );
	const bool msaaDepthValid = ( msaaDepth != NULL && sampleRateOk
								  && msaaDepth->getDesc().sampleCount > 1
								  && msaaDepth->getDesc().width == depthDesc.width
								  && msaaDepth->getDesc().height == depthDesc.height );

	auto getOrCreateMsaaTarget = [&]() -> Framebuffer*
	{
		const nvrhi::TextureDesc& msaaDepthDesc = msaaDepth->getDesc();
		idStr msaaName = va( "_fogSkyMaskMsaa_%d", m_SkyMaskMsaaSerial );
		Framebuffer* targetMsaa = Framebuffer::Find( msaaName.c_str() );
		if( targetMsaa != NULL && targetMsaa->GetApiObject()->getDesc().depthAttachment.texture != msaaDepth )
		{
			m_SkyMaskMsaaSerial++;
			msaaName = va( "_fogSkyMaskMsaa_%d", m_SkyMaskMsaaSerial );
			targetMsaa = Framebuffer::Find( msaaName.c_str() );
			m_SkyMaskMsaaEmpty = false;
		}
		if( targetMsaa == NULL )
		{
			nvrhi::TextureDesc desc;
			desc.width = msaaDepthDesc.width;
			desc.height = msaaDepthDesc.height;
			desc.sampleCount = msaaDepthDesc.sampleCount;
			desc.format = nvrhi::Format::R8_UNORM;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			desc.debugName = "Fog/SkyMaskMsaa";
			nvrhi::TextureHandle maskMsaaTex = m_Device->createTexture( desc );
			if( maskMsaaTex )
			{
				targetMsaa = new Framebuffer( msaaName.c_str(), nvrhi::FramebufferDesc().addColorAttachment( maskMsaaTex ).setDepthAttachment( msaaDepth ) );
				m_SkyMaskMsaaEmpty = false;
			}
		}
		return targetMsaa;
	};

	bool restoreNeeded = false;
	if( firstSkySurf < 0 )
	{
		if( !m_SkyMaskEmpty )
		{
			commandList->clearTextureFloat( mask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
			m_SkyMaskEmpty = true;
		}
	}
	else
	{
		Framebuffer* targetMsaa = msaaDepthValid ? getOrCreateMsaaTarget() : NULL;
		if( msaaDepthResolved && targetMsaa != NULL )
		{
			// Track B.1a: _currentDepth was resolved from _msaaDepth (conservative min, not pixel-center EQUAL),
			// so draw _fogSkyMaskMsaa against exact _msaaDepth first and resolve 1x _fogSkyMask from it.
			nvrhi::ITexture* maskMsaa = targetMsaa->GetApiObject()->getDesc().colorAttachments[0].texture;
			if( !m_SkyMaskMsaaEmpty )
			{
				commandList->clearTextureFloat( maskMsaa, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
				m_SkyMaskMsaaEmpty = true;
			}
			if( emitSkySurfs( targetMsaa, firstSkySurf, m_SkyMaskMsaaEmpty ) )
			{
				m_SkyMaskMsaa = maskMsaa;
				restoreNeeded = true;
			}
			if( !ResolveSkyMaskFromMsaa( commandList, viewDef, mask, maskMsaa, msaaDepth->getDesc().sampleCount ) )
			{
				static bool s_warnedSkyResolve = false;
				if( !s_warnedSkyResolve )
				{
					s_warnedSkyResolve = true;
					idLib::Warning( "VolumetricFogPass: MSAA sky mask resolve unavailable; leaving 1x sky mask empty under resolved depth" );
				}
				if( !m_SkyMaskEmpty )
				{
					commandList->clearTextureFloat( mask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
					m_SkyMaskEmpty = true;
				}
			}
		}
		else
		{
			// cleared only when it holds marks, or when this pass does not know what it holds ( a mask taken over )
			if( !m_SkyMaskEmpty )
			{
				commandList->clearTextureFloat( mask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
				m_SkyMaskEmpty = true;
			}
			const bool bound = emitSkySurfs( target, firstSkySurf, m_SkyMaskEmpty );
			restoreNeeded = bound;
			if( bound && targetMsaa != NULL )
			{
				nvrhi::ITexture* maskMsaa = targetMsaa->GetApiObject()->getDesc().colorAttachments[0].texture;
				if( !m_SkyMaskMsaaEmpty )
				{
					commandList->clearTextureFloat( maskMsaa, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
					m_SkyMaskMsaaEmpty = true;
				}
				if( emitSkySurfs( targetMsaa, firstSkySurf, m_SkyMaskMsaaEmpty ) )
				{
					m_SkyMaskMsaa = maskMsaa;
					restoreNeeded = true;
				}
			}
		}
	}

	if( restoreNeeded && previous != NULL )
	{
		previous->Bind();
	}
	ZoneEnd( commandList, FOG_ZONE_SKY );

	m_SkyMask = mask;
	m_SkyMaskView = viewDef;
}

/*
========================
VolumetricFogPass::Render

The three kernels of the fog view, in the backend's MRB_VOLUMETRICS block. The medium is the same everywhere
( the global fog ); the inject lights it with the view's ambient light and its light records ( V2 ), or with the
furnace radiance alone; the resolve copies.
========================
*/
void VolumetricFogPass::Render( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	RunIdleBookkeeping( viewDef );

	if( !FroxelHasMedium( viewDef ) || m_SkyMaskView != viewDef || m_SkyMask == NULL )
	{
		return;
	}

	// The global fog: sigma_t from its distance, sigma_s from the albedo, the in-scatter per unit from the furnace.
	// What goes into the half-float volumes stays finite ( FROXEL_STORE_MAX ): a distance above 0 counts as at least
	// FROXEL_MIN_FOG_DISTANCE, and the in-scatter of a furnace too bright for the store is cut
	const float fogDistance = FroxelGlobalFogDistance();		// TRACK M ( WP-B1 ): 0 where the layered-field fog holds
	const float sigmaT = ( fogDistance > 0.0f ) ? FROXEL_OPACITY_AT_D / Max( fogDistance, FROXEL_MIN_FOG_DISTANCE ) : 0.0f;
	const float sigmaS = sigmaT * idMath::ClampFloat( 0.0f, 1.0f, r_volumetricFogAlbedo.GetFloat() );
	const float source = Min( sigmaS * Max( 0.0f, r_volumetricFogFurnace.GetFloat() ), FROXEL_STORE_MAX / FROXEL_STORE_SCALE );

	// V2: the fog is lit by the view's ambient light and its light records, unless the furnace is on: a furnace
	// radiance above 0 means the uniform test medium lit by nothing else, whose closed form the probe prints. The
	// records are the frontend's, built for this view while r_volumetricFog is on ( R_NumberRecordLights ) and
	// uploaded by the backend right before this pass ( R_BuildShadowRows ). A view that was built before the cvar
	// went up has none, and its fog is lit by the ambient alone; air that scatters nothing ( an albedo of 0, or a
	// debug view in clear air ) reads none
	const bool furnace = r_volumetricFogFurnace.GetFloat() > 0.0f;
	const lightListView_t* llv = viewDef->lightListView;
	// V4: the fog lights are taken as media on V4's path ( r_volumetricFogLights ), never under the furnace. V5: only where the
	// view holds a fog light the frontend's verdict left on ( row 170 a: a view without one runs V3's path and pays nothing )
	const bool takeFogLights = !furnace && FroxelViewHasFogLight( viewDef );
	// V4: the lights only where something scatters them ( review O1-2 ): the global fog, a medium of the media pass, a fog light
	// with an albedo above 0
	const bool takeLights = sigmaS > 0.0f || FroxelMediaScatter() || ( takeFogLights && viewDef->recordLights != NULL
							  && R_FogLightsScatter( viewDef->recordLights, Min( viewDef->numRecordLights, MAX_RECORD_LIGHTS ) ) );
	const int numRecords = ( !furnace && ( sigmaS > 0.0f || FroxelMediaScatter() || takeFogLights ) && llv != NULL && viewDef->recordLights != NULL ) ? viewDef->numRecordLights : 0;
	const int cullMode = idMath::ClampInt( 0, 2, r_volumetricFogCull.GetInteger() );
	const float anisotropy = idMath::ClampFloat( -0.9f, 0.9f, r_volumetricFogAnisotropy.GetFloat() );

	// The volumes are sized by the render size, which is the sky mask's, not by the view: a view that changes its
	// size ( the engine's dynamic resolution ) fills a part of them and nothing is made again. A grid of more than
	// FROXEL_MAX_CELLS froxels gets wider columns
	const nvrhi::TextureDesc& renderDesc = m_SkyMask->getDesc();
	// V5: a quality level sets both; -1 the two cvars
	static const int qualityColumnPixels[3] = { 16, 12, 8 };
	static const int qualitySlices[3] = { 48, 64, 96 };
	const int quality = idMath::ClampInt( -1, 2, r_volumetricFogQuality.GetInteger() );
	const int gridSlices = ( quality >= 0 ) ? qualitySlices[ quality ] : idMath::ClampInt( 8, 256, r_volumetricFogSlices.GetInteger() );
	const int wantedColumnPixels = ( quality >= 0 ) ? qualityColumnPixels[ quality ] : idMath::ClampInt( 4, 64, r_volumetricFogColumnPixels.GetInteger() );
	int columnPixels = wantedColumnPixels;
	// ---- TRACK J ( WP-J32 ): in a scaled view the columns keep their size on the screen: chosen, cap and all, for the
	// window's size ( the images' size at factor 1 ), then times the view's factor, rounded up so the grid is never more
	// columns than the window's; 12 window pixels are 18 render pixels at 1.5 and the grid is factor 1's ( 2.5 ) ----
	const int fogQuarters = R_ViewSupersampleQuarters( viewDef );
	const int capWidth = ( fogQuarters > 4 ) ? renderSystem->GetWidth() : ( int )renderDesc.width;
	const int capHeight = ( fogQuarters > 4 ) ? renderSystem->GetHeight() : ( int )renderDesc.height;
	// ---- END TRACK J ----
	while( columnPixels < 64 && ( ( capWidth + columnPixels - 1 ) / columnPixels ) * ( ( capHeight + columnPixels - 1 ) / columnPixels ) * gridSlices > FROXEL_MAX_CELLS )
	{
		columnPixels += 1;		// V5e ( review O2-3 ): a pixel at a time: a finer level never has fewer froxels than a lower one ( F1-4 )
	}
	if( columnPixels != wantedColumnPixels )
	{
		static bool warned = false;
		if( !warned )
		{
			warned = true;
			idLib::Warning( "VolumetricFogPass: %s %d with %d slices is more than %d froxels at this render size, the columns are %d pixels", ( quality >= 0 ) ? "r_volumetricFogQuality's columns" : "r_volumetricFogColumnPixels", wantedColumnPixels, gridSlices, FROXEL_MAX_CELLS, columnPixels );
		}
	}
	// ---- TRACK J ( WP-J32 ): the window's columns times the factor ----
	if( fogQuarters > 4 )
	{
		columnPixels = ( columnPixels * fogQuarters + 3 ) >> 2;
	}
	// ---- END TRACK J ----
	if( !CheckVolumes( ( ( int )renderDesc.width + columnPixels - 1 ) / columnPixels, ( ( int )renderDesc.height + columnPixels - 1 ) / columnPixels, gridSlices ) )
	{
		m_Layers.BillowMapRequestNotRun( "the fog's volumes could not be made" );		// lane L B2 ( the fix review, Carbon 4 )
		return;
	}
	m_ColumnPixels = columnPixels;
	const float farEnd = idMath::ClampFloat( 64.0f, 65536.0f, r_volumetricFogFar.GetFloat() );
	m_SliceStep = idMath::Log( 1.0f + farEnd / FROXEL_SLICE_BIAS ) / gridSlices;

	// the view's grid: the part of the volumes this view's kernels fill and its lookup reads
	const int viewWidth = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int viewHeight = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;
	const int gridWidth = Min( ( viewWidth + columnPixels - 1 ) / columnPixels, m_GridWidth );
	const int gridHeight = Min( ( viewHeight + columnPixels - 1 ) / columnPixels, m_GridHeight );
	m_ViewGridWidth = gridWidth;
	m_ViewGridHeight = gridHeight;
	R_SupersampleNoteFog( viewDef, columnPixels, gridWidth, gridHeight, gridSlices );		// TRACK J ( WP-J32 ): supersampleInfo
	// The kernels fill one column and one row more, where the volumes have them: at the view's last column and row
	// the lookup's filter also fetches the next froxel, at weight 0, and a froxel that nothing wrote may hold anything
	const int fillWidth = Min( gridWidth + 1, m_GridWidth );
	const int fillHeight = Min( gridHeight + 1, m_GridHeight );

	// the tangents of the view's half angles; these two elements of the projection carry no jitter
	const float tanHalfX = 1.0f / viewDef->projectionMatrix[0 * 4 + 0];
	const float tanHalfY = 1.0f / idMath::Fabs( viewDef->projectionMatrix[1 * 4 + 1] );

	froxelConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	constants.gridSize.Set( ( float )fillWidth, ( float )fillHeight, ( float )gridSlices, ( float )numRecords );
	constants.sliceParms.Set( FROXEL_SLICE_BIAS, m_SliceStep, 1.0f / FROXEL_STORE_SCALE, 0.0f );
	// a column's centre in the view's -1..1, times the tangent: how far the ray moves sideways per unit forward
	constants.rayParms.Set( 2.0f * columnPixels / viewWidth * tanHalfX, 2.0f * columnPixels / viewHeight * tanHalfY, tanHalfX, tanHalfY );
	constants.medium.Set( source * FROXEL_STORE_SCALE, source * FROXEL_STORE_SCALE, source * FROXEL_STORE_SCALE, sigmaT * FROXEL_STORE_SCALE );

	// The inject's lanes ( V2 ). The view frame, in the frame of the light records ( relative to the view's render
	// origin ): a froxel's sample is the eye + depth * ( forward + x * right - y * up ). id's view axis is forward,
	// left, up. The integers travel as float values, each far below 2^24
	const idVec3 eye = R_RelativeEye( viewDef );
	const idMat3& axis = viewDef->renderView.viewaxis;
	constants.viewOrigin.Set( eye.x, eye.y, eye.z, sigmaS * FROXEL_STORE_SCALE );
	constants.viewForward.Set( axis[0].x, axis[0].y, axis[0].z, anisotropy );
	constants.viewRight.Set( -axis[1].x, -axis[1].y, -axis[1].z, ( float )cullMode );
	constants.viewUp.Set( axis[2].x, axis[2].y, axis[2].z, FROXEL_STORE_MAX );
	// The shadows ( V3 ): the legacy pass's two depth bias scales ( a parallel light's, every other light's ), and a
	// parallel light's cascades: the frontend gives every parallel light the same count of rows, the view's splits
	float parallelRows = 0.0f;
	for( int r = 0; r < numRecords; r++ )
	{
		if( ( viewDef->recordLights[r].flags & RLF_PARALLEL ) != 0 && llv->rowsOfRecord[r] > 0 )
		{
			parallelRows = ( float )llv->rowsOfRecord[r];
			break;
		}
	}
	constants.shadowParms.Set( r_shadowMapSunDepthBiasScale.GetFloat(), R_LocalShadowBiasScale(), parallelRows, r_volumetricFogShadows.GetBool() ? 1.0f : 0.0f );
	int numTakeable = 0;
	if( numRecords > 0 )
	{
		const lightListTables_t& t = llv->tables;
		constants.tileParms.Set( ( float )t.parms.tileSize, ( float )t.tilesX, ( float )t.tilesY, ( float )t.wordsPerTile );
		constants.binParms.Set( t.binScale, ( float )t.parms.numBins, ( float )columnPixels, t.parms.zNear );
		// The take mask: a bit per record whose light the fog can take at all ( R_FogCanTakeRecord,
		// renderer/VolumetricFog.h: not a fog light ( V4: a fog light where the inject takes them, R_FogCanTakeFogLight ),
		// not one switched off for the fog or of another spectrum, and
		// ambient, flagged, or with shadow rows ). The kernel reads no record without a bit. Whether a light WITH
		// rows is taken is the row's to say, per sample ( FroxelRecordLight )
		compile_time_assert( sizeof( constants.takeMask ) * 8 >= MAX_RECORD_LIGHTS );
		const int maskRecords = Min( numRecords, MAX_RECORD_LIGHTS );
		for( int r = 0; r < maskRecords; r++ )
		{
			const recordLight_t& rec = viewDef->recordLights[r];
			// V4: a fog light in the sun's slot ( record 0: the world's sun is its largest parallel light, a fog light too ) gets
			// no bit: the inject's sun path would add it as a light ( review QR3-1 )
			if( ( takeLights && R_FogCanTakeRecord( rec, rec.shadowRow >= 0 ) ) || ( takeFogLights && r > 0 && R_FogCanTakeFogLight( rec ) ) )
			{
				constants.takeMask[r >> 5] |= 1u << ( r & 31 );
				numTakeable++;
			}
		}
	}
	// The ambient light: the view's blended SH holds the radiance around the view ( viewDef_t::shIrradiance; the
	// surfaces' ambient is its cosine convolution over pi, times r_lightScale and r_forceAmbient: the ambient pass's
	// diffuse modifier and its rpAmbientColor ). The air scatters toward the camera the radiance from every direction
	// weighted by the phase function, which is a convolution too: band l of the SH times g^l. Scaled as the
	// surfaces' ambient is, so that fog in shadow matches a wall in shadow. An SH of two bands rings under a sharp
	// kernel: past a g of about 0.55 a probe with one bright side would give a dark ring and a bright lobe behind it
	// that no wall shows, so the ambient's bands take a g of at most 0.5 either way
	if( !furnace )
	{
		const float ambientScale = r_lightScale.GetFloat() * r_forceAmbient.GetFloat();
		const float ambientG = idMath::ClampFloat( -0.5f, 0.5f, anisotropy );
		for( int i = 0; i < 9; i++ )
		{
			const float band = ( i == 0 ) ? 1.0f : ( ( i < 4 ) ? ambientG : ambientG * ambientG );
			const idVec4& sh = viewDef->shIrradiance[i];
			constants.ambient[i].Set( sh.x * ambientScale * band, sh.y * ambientScale * band, sh.z * ambientScale * band, 0.0f );
		}
	}
	// V3: the history. It holds last frame's fog where it was made for this view's grid by the last fog view, in the
	// frame right before ( the light lists' frame stamps: lightListView_t::prevFrame names the fog-eligible view before
	// this one ), with no camera cut since ( H10 ). Its view state is the engine's ( H10: the main view's unjittered MVP
	// and render origin of last frame, which the backend replaces after this pass ), not the pass's own, and it must be
	// the history's view's: a main view drawn without the fog's records ( clear air, r_volumetricFogDistance 0, with the
	// forward lists off ) replaces it and leaves the frame stamps as they were
	const float historyWeight = idMath::ClampFloat( 0.0f, 0.98f, r_volumetricFogHistoryWeight.GetFloat() );
	// V4: a flip of r_volumetricFogMedia cuts the history too: the two paths mark the skipped froxels in two ways
	// ( review O2-2: only where the view has a medium besides the global fog, or takes fog lights: a map with the global fog
	// alone runs V3's path and pays nothing for the marks; V5: the fog lights' term follows the view's records, held from the
	// first view that takes a fog light to the next camera cut, below )
	// V5f ( review F1-2 ): the fog lights hold V4's path from the first view that takes one to the next camera cut, so a fog light
	// coming into view or leaving it does not cut the view's history; V4 ran this path on every view with r_volumetricFogLights 1
	if( backEnd.viewHistoryCut || !R_VolumetricFogTakesFogLights() )
	{
		m_FogLightPath = false;
	}
	m_FogLightPath = m_FogLightPath || takeFogLights;
	// ---- TRACK M ( WP-M1b ): placed volumes hold V4's path from the first view that has one to the next camera cut ( their
	// moved boxes reach the inject after the last one left ) ----
	const bool volumePath = r_volumetricFogMedia.GetBool() && ( m_Layers.Held( backEnd.viewHistoryCut ) || FroxelMediaLayers::ViewVolumes( viewDef, true ) > 0 );
	// ---- TRACK M end ----
	const bool mediaPath = r_volumetricFogMedia.GetBool() && ( FroxelHasMediaPass() || m_FogLightPath || volumePath );
	const int historyGrid[9] = { gridWidth, gridHeight, columnPixels, gridSlices, furnace ? 1 : 0, viewWidth, viewHeight, mediaPath ? 1 : 0, r_volumetricFogDepthWarp.GetBool() ? 1 : 0 };
	const int historyEye = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
	const bool historyValid = m_HistoryValid && historyWeight > 0.0f && !backEnd.viewHistoryCut && llv != NULL && llv->prevFrame != 0
							  && llv->prevFrame == m_HistoryFrame && memcmp( historyGrid, m_HistoryGrid, sizeof( historyGrid ) ) == 0 && m_SliceStep == m_HistorySliceStep
							  && memcmp( &backEnd.prevMVP[ historyEye ], &m_HistoryMVP, sizeof( m_HistoryMVP ) ) == 0
							  && memcmp( &backEnd.prevRenderOrigin[ historyEye ], &m_HistoryOrigin, sizeof( m_HistoryOrigin ) ) == 0;
	// the jitter: one offset in the froxel a frame, for every froxel, Halton 2, 3 and 5 over 8 fog views, less each
	// axis's mean over the 8, so the history's sample lies at the froxel's centre on average. 8: no longer than the
	// history's window at its weight of 0.9 ( tools/harness/temporal_harness.py runs this sequence )
	idVec3 jitter( 0.0f, 0.0f, 0.0f );
	if( r_volumetricFogJitter.GetBool() && historyValid )			// without a history nothing averages it
	{
		idVec3 mean( 0.0f, 0.0f, 0.0f );
		for( int k = 1; k <= 8; k++ )
		{
			mean += idVec3( FroxelHalton( k, 2 ), FroxelHalton( k, 3 ), FroxelHalton( k, 5 ) );
		}
		mean *= 1.0f / 8.0f;
		const int n = m_JitterIndex % 8 + 1;
		jitter.Set( FroxelHalton( n, 2 ) - mean.x, FroxelHalton( n, 3 ) - mean.y, FroxelHalton( n, 5 ) - mean.z );
	}
	m_JitterIndex++;
	// what the fog takes of each record, and which of its rows have a place in the atlas ( the rows track F made for this
	// view ): a record whose share of its light jumps with no flag of the light's ( the fog takes it or leaves it, a row
	// gains or loses its place ) is clipped in its last volume, as a light that moved. For every record of the view,
	// those the inject reads this frame or not
	static byte fogBits[ MAX_RECORD_LIGHTS ];
	int numRows = 0;
	const shadowRow_t* rows = R_LightListShadowRows( viewDef, numRows );
	const int bitRecords = ( llv != NULL && viewDef->recordLights != NULL ) ? Min( viewDef->numRecordLights, MAX_RECORD_LIGHTS ) : 0;
	for( int r = 0; r < bitRecords; r++ )
	{
		byte bits = ( ( constants.takeMask[r >> 5] & ( 1u << ( r & 31 ) ) ) != 0 ) ? 0x80 : 0;
		const int first = viewDef->recordLights[r].shadowRow;
		const int count = Min( ( int )llv->rowsOfRecord[r], 6 );
		for( int s = 0; s < count; s++ )
		{
			if( first >= 0 && first + s < numRows )
			{
				const float z = rows[first + s].atlasRect.z;
				if( z >= 0.0f || z < -2.5f || z > -0.75f )
				{
					bits |= ( byte )( 1 << s );
				}
			}
		}
		fogBits[r] = bits;
	}
	// the lights that moved, and those whose share jumped, by their index in last frame's records: the inject clips the
	// history in their last volume
	int numMoved = 0;
	if( historyValid )
	{
		static int moved[ MAX_RECORD_LIGHTS ];
		for( int r = 0; r < numRecords; r++ )
		{
			const recordLight_t& rec = viewDef->recordLights[r];
			const int prev = ( int )rec.ids.z;
			const bool jumped = r < bitRecords && prev >= 0 && prev < MAX_RECORD_LIGHTS && fogBits[r] != m_PrevFogBits[prev];
			if( ( ( rec.flags & RLF_MOVED_THIS_FRAME ) != 0 || jumped ) && prev >= 0 && prev < m_PrevNumRecords )
			{
				moved[ numMoved++ ] = prev;
			}
		}
		if( numMoved > 0 )
		{
			commandList->writeBuffer( m_MovedRecords, moved, numMoved * sizeof( int ) );
		}
	}
	// where a caster that changed shadows, by record ( RLF_FOG_CASTERMOVED ), in the relative frame
	// ( froxelView_t::casterBoxes ): the inject clips the history there
	if( historyValid && numRecords > 0 && viewDef->froxelView != NULL && viewDef->froxelView->casterBoxes != NULL )
	{
		commandList->writeBuffer( m_CasterBounds, viewDef->froxelView->casterBoxes, Min( numRecords, MAX_RECORD_LIGHTS ) * 2 * FOG_CASTER_BOXES * sizeof( idVec4 ) );
	}
	constants.sliceParms.w = historyValid ? m_HistoryMedium : 0.0f;
	// one texel of the shadow atlas ( it is square ): the share keeps a lookup one texel inside its row's tile
	nvrhi::ITexture* atlas = ( nvrhi::ITexture* )globalImages->shadowAtlasImage->GetTextureID();
	constants.ambient[0].w = ( atlas != NULL ) ? 1.0f / ( float )atlas->getDesc().width : 0.0f;
	nvrhi::ITexture* cacheAtlas = R_ShadowCacheAtlasTexture();
	constants.ambient[1].w = ( cacheAtlas != NULL ) ? 1.0f / ( float )cacheAtlas->getDesc().width : constants.ambient[0].w;
	const idVec3d originDelta = viewDef->renderOrigin - backEnd.prevRenderOrigin[ historyEye ];
	constants.jitter.Set( jitter.x, jitter.y, jitter.z, historyValid ? 1.0f : 0.0f );
	constants.historyParms.Set( historyWeight, Min( historyWeight, idMath::ClampFloat( 0.0f, 0.98f, r_volumetricFogHistoryClipWeight.GetFloat() ) ), 0.25f,
								( historyValid && llv->vanishedPrev != NULL ) ? ( float )Min( llv->numVanishedPrev, MAX_RECORD_LIGHTS ) : 0.0f );
	// a screen UV to the volume UV of this view's grid ( the grid is the history's when it is valid ): the view's width
	// over the column side over the volume's columns, and so for the rows
	constants.historyGrid.Set( ( float )viewWidth / ( float )( columnPixels * m_GridWidth ), ( float )viewHeight / ( float )( columnPixels * m_GridHeight ),
							   1.0f / ( float )gridSlices, ( float )m_PrevNumRecords );
	constants.prevOrigin.Set( ( float )originDelta.x, ( float )originDelta.y, ( float )originDelta.z, ( float )numMoved );
	const idVec3 prevEyeInCur = m_HistoryEye - originDelta.ToVec3();
	const bool eyeMoved = historyValid && ( constants.viewOrigin.ToVec3() - prevEyeInCur ).LengthSqr() > 1e-6f;
	constants.prevViewOrigin.Set( prevEyeInCur.x, prevEyeInCur.y, prevEyeInCur.z, eyeMoved ? 1.0f : 0.0f );
	for( int i = 0; i < 4; i++ )
	{
		constants.prevMVP[i].Set( backEnd.prevMVP[ historyEye ][i][0], backEnd.prevMVP[ historyEye ][i][1], backEnd.prevMVP[ historyEye ][i][2], backEnd.prevMVP[ historyEye ][i][3] );
	}
	// V3: the skip of the froxels no pixel's lookup reaches. The columns read the depth the apply reads; under the
	// furnace every slice is filled ( its closed form is printed for every slice )
	// the depth the apply reads ( R_UseHiZ: the pyramid's mip 0, else the depth image ); no skip without it
	nvrhi::ITexture* columnsDepth = R_UseHiZ() ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get() : globalImages->currentDepthImage->GetTextureHandle().Get();
	const bool ssrActive = backEnd.ssrView && ( backEnd.ssrPass == NULL || !backEnd.ssrPass->Sleeping() );
	const bool reflectionsReadFog = r_ssrFogAttenuate.GetBool() && ( ssrActive || backEnd.pprOpaqueView || backEnd.pprTranslucentView );
	const bool skip = r_volumetricFogSkip.GetBool() && !furnace && columnsDepth != NULL;
	const bool wideReach = reflectionsReadFog && r_volumetricFogReflectReach.GetBool();
	constants.skipParms.Set( skip ? ( wideReach ? 2.0f : 1.0f ) : 0.0f, ( float )columnPixels, ( float )viewWidth, ( float )viewHeight );
	constants.pixelParms.Set( viewDef->projectionMatrix[3 * 4 + 2], viewDef->projectionMatrix[2 * 4 + 2], ( float )viewDef->viewport.x1, ( float )viewDef->viewport.y1 );
	// V4: the media. On V4's path the view's media besides the global fog go into the media list, and the media pass sums
	// them with the global fog into the media volume, which the inject reads; where the view has none the pass is not
	// issued and the inject reads the constant as V3 did. The resolve takes the history's medium per froxel on V4's path
	// whatever the view holds
	int numMovedBoxes = 0;
	m_NumMedia = mediaPath ? BuildMedia( commandList, viewDef, numMovedBoxes ) : 0;
	// ---- TRACK M ( WP-M1b ): the view's placed volumes, and the boxes where one came, went or moved, after V4's ----
	m_LayersOn = mediaPath && m_Layers.Begin( commandList, viewDef, m_MediaMoved, numMovedBoxes, FOG_MEDIA_MAX, backEnd.viewHistoryCut, m_Media );
	if( !mediaPath )
	{
		m_Layers.Reset();
	}
	// ---- TRACK M end ----
	constants.mediaParms.Set( ( m_NumMedia > 0 ) ? 1.0f : 0.0f, furnace ? r_volumetricFogFurnace.GetFloat() : 0.0f, mediaPath ? 1.0f : 0.0f, ( float )m_NumMedia );
	constants.mediaParms2.Set( ( float )numMovedBoxes, r_volumetricFogLightRate.GetFloat() * FROXEL_STORE_SCALE, 1.0f / FROXEL_FOGLIGHT_RAMP, takeFogLights ? 1.0f : 0.0f );
	if( m_LayersOn )
	{
		constants.mediaParms.x = 1.0f;		// TRACK M ( WP-M1b ): the inject reads the media volume the layer kernel wrote
	}
	// V8 ( B1 ): clear air returns early where the view's media are its fog lights alone ( no global fog, no medium of the media
	// pass, no furnace ), on V4's path, where a froxel with no medium resolves to clear air whatever its lights and history say.
	// The inject then runs its permutation with the early return ( FROXEL_CLEAR_AIR 1 ), the resolve its return; everywhere else
	// the inject runs the code before V8 ( the return's mere presence slowed its lights' loop: 14 us of lights200p under the global
	// fog ), and the resolve's and the integrate's tests of the switch and the box are uniform and pass ( review O2-12 )
	const bool clearAir = r_volumetricFogBounds.GetBool() && mediaPath && !furnace && sigmaT <= 0.0f && m_NumMedia == 0;
	constants.boundsParms.Set( clearAir ? 1.0f : 0.0f, m_LayersOn ? 1.0f : 0.0f, m_LayersOn ? FroxelMediaLayers::SpanRule() : 0.0f, m_LayersOn ? m_Layers.ShadowVolumes() : 0.0f );		// TRACK M ( WP-M1b ): y = the span forms read the span volume; M1c: z = the share above which a fog light takes its own pass ( 0 none )
	// V8 ( B0 ): the box of the view's bounded media, where B1's clear air holds ( the fog lights the only medium, V4's path: clear air
	// resolves to clear air whatever the history holds ) and no debug view reads the volume
	m_BoundsOn = clearAir && r_volumetricFogDebug.GetInteger() == 0;
	// WP-R4: compute piecewise log-depth warp before BoundsBox so BoundsBox and all GPU kernels use the same slice mapping
	const bool allowDepthWarp = r_volumetricFogDepthWarp.GetBool() && clearAir && !( m_LayersOn && viewDef->mediaView != NULL && viewDef->mediaView->blanket >= 0 ) && gridSlices >= 16;
	BuildDepthWarp( viewDef, constants, allowDepthWarp, farEnd, gridSlices, historyValid );
	BoundsBox( viewDef, constants, viewWidth, viewHeight, fillWidth, fillHeight );
	// V8 ( B4 ): the kernels follow the box where the view is bounded ( boxMin.w ); an empty box where no fog light is taken
	if( m_BoundsOn )
	{
		constants.boxMin.Set( ( float )m_BoxMin[0], ( float )m_BoxMin[1], ( float )m_BoxMin[2], 1.0f );
		constants.boxMax.Set( ( float )m_BoxMax[0], ( float )m_BoxMax[1], ( float )m_BoxMax[2], 0.0f );
	}
	// TRACK M ( review L-19 ): r_fieldFogCutHeight for the self-shadow inject, in a lane nothing read: 0 off, else 1 + the blanket's
	// index ( 128 none ), whose fog is taken away at every height
	if( m_LayersOn && r_fieldFogCutHeight.GetBool() && m_Layers.View() != NULL )
	{
		constants.boxMax.w = 1.0f + ( float )( ( m_Layers.View()->blanket >= 0 ) ? m_Layers.View()->blanket : 127 );
	}
	// WP-R3: r3Parms.x turns on the slice-occupancy mask in resolve, integrate and inject ( lazy allocated only when on and <= 128 slices );
	// keep an already-allocated mask bound while the cvar and grid allow it, and build/verify m_SliceMaskSet BEFORE writing constants.r3Parms
	const bool sliceMaskAllowed = r_volumetricFogSliceMask.GetBool() && gridSlices <= 128 && m_SliceMaskKernel.pipeline != nullptr;
	const bool wantSliceMask = sliceMaskAllowed && clearAir && r_volumetricFogDebug.GetInteger() == 0;
	bool sliceMaskActive = CheckSliceMask( m_GridWidth, m_GridHeight, wantSliceMask, sliceMaskAllowed );
	if( sliceMaskActive )
	{
		nvrhi::IResource* maskKey[4] = { m_Media.Get(), m_Columns.Get(), backEnd.recordLightsBuffer.Get(), m_SliceMask.Get() };
		if( !m_SliceMaskSet || memcmp( maskKey, m_SliceMaskSetKey, sizeof( maskKey ) ) != 0 )
		{
			nvrhi::BindingSetDesc maskDesc;
			maskDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
				nvrhi::BindingSetItem::Texture_SRV( 0, m_Media ),
				nvrhi::BindingSetItem::Texture_SRV( 1, m_Columns ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, backEnd.recordLightsBuffer ),
				nvrhi::BindingSetItem::Texture_UAV( 0, m_SliceMask )
			};
			m_SliceMaskSet = m_Device->createBindingSet( maskDesc, m_SliceMaskKernel.layout );
			memcpy( m_SliceMaskSetKey, maskKey, sizeof( maskKey ) );
		}
		if( !m_SliceMaskSet )
		{
			sliceMaskActive = CheckSliceMask( m_GridWidth, m_GridHeight, false, false );
		}
	}
	// WP-R5: bind up to 4 visible portal-area LightGrids at t25..t28 from the frontend snapshot ( dummies when disabled or idle );
	// preserve slot indices across frames so mere score-order flips do not rebuild inject / glow / Track M binding sets
	nvrhi::ITexture* lgTex[4] = { m_DummyTex2D.Get(), m_DummyTex2D.Get(), m_DummyTex2D.Get(), m_DummyTex2D.Get() };
	if( m_LastLightGridWorld != viewDef->renderWorld )
	{
		for( int i = 0; i < FOG_MAX_LIGHTGRID_AREAS; i++ )
		{
			m_LastLightGridArea[i] = -1;
		}
		m_LastLightGridWorld = viewDef->renderWorld;
	}
	if( r_volumetricFogLightGrid.GetBool() && !furnace && viewDef->froxelView != NULL )
	{
		const froxelView_t* fv = viewDef->froxelView;
		const idRenderWorldLocal* liveWorld = ( R_LightSetsLive() && viewDef->renderWorld != NULL ) ? viewDef->renderWorld : NULL;
		const int candidateCount = Min( fv->numLightGridAreas, FOG_MAX_LIGHTGRID_AREAS );
		struct lgValidArea_t
		{
			const froxelLightGridArea_t*	src;
			nvrhi::ITexture*				tex;
			idVec2i							res;
		};
		lgValidArea_t valid[ FOG_MAX_LIGHTGRID_AREAS ];
		int validAreas = 0;
		for( int i = 0; i < candidateCount; i++ )
		{
			const froxelLightGridArea_t& src = fv->lightGridData[i];
			if( src.gridBounds[0] <= 0 || src.gridBounds[1] <= 0 || src.gridBounds[2] <= 0 )
			{
				continue;
			}
			// liveIrradianceImage is backend-owned (written on this thread by R_LightSetsExecute); all static grid data comes from the frontend snapshot
			idImage* img = src.bakedImage;
			if( liveWorld != NULL && src.areaNum >= 0 && src.areaNum < liveWorld->numPortalAreas )
			{
				idImage* liveImg = liveWorld->portalAreas[ src.areaNum ].lightGrid.liveIrradianceImage;
				if( liveImg != NULL && !liveImg->IsDefaulted() )
				{
					img = liveImg;
				}
			}
			if( img == NULL || img->IsDefaulted() )
			{
				continue;
			}
			if( !img->IsLoaded() )
			{
				img->ActuallyLoadImage( true, commandList );
			}
			if( img->IsDefaulted() )
			{
				continue;
			}
			nvrhi::ITexture* tex = ( nvrhi::ITexture* )img->GetTextureID();
			if( tex == NULL || tex->getDesc().dimension != nvrhi::TextureDimension::Texture2D )
			{
				continue;
			}
			const idVec2i res = img->GetUploadResolution();
			const int tileSize = ( int )src.tileParms.y;
			if( res.x <= 0 || res.y <= 0 || tileSize <= 0
					|| ( int64 )res.x < ( int64 )src.gridBounds[0] * src.gridBounds[2] * tileSize
					|| ( int64 )res.y < ( int64 )src.gridBounds[1] * tileSize )
			{
				continue;
			}
			valid[ validAreas ].src = &src;
			valid[ validAreas ].tex = tex;
			valid[ validAreas ].res = res;
			validAreas++;
		}
		if( validAreas > 0 )
		{
			int slotUsed[ FOG_MAX_LIGHTGRID_AREAS ] = { 0, 0, 0, 0 };
			int assignedSlot[ FOG_MAX_LIGHTGRID_AREAS ] = { -1, -1, -1, -1 };
			for( int i = 0; i < validAreas; i++ )
			{
				for( int s = 0; s < validAreas; s++ )
				{
					if( !slotUsed[s] && m_LastLightGridArea[s] == valid[i].src->areaNum )
					{
						slotUsed[s] = 1;
						assignedSlot[i] = s;
						break;
					}
				}
			}
			int nextFree = 0;
			for( int i = 0; i < validAreas; i++ )
			{
				if( assignedSlot[i] < 0 )
				{
					while( nextFree < validAreas && slotUsed[ nextFree ] )
					{
						nextFree++;
					}
					slotUsed[ nextFree ] = 1;
					assignedSlot[i] = nextFree;
				}
			}
			for( int s = 0; s < FOG_MAX_LIGHTGRID_AREAS; s++ )
			{
				m_LastLightGridArea[s] = -1;
			}
			for( int i = 0; i < validAreas; i++ )
			{
				const int slot = assignedSlot[i];
				const froxelLightGridArea_t& src = *valid[i].src;
				const idVec2i res = valid[i].res;
				m_LastLightGridArea[ slot ] = src.areaNum;
				lgTex[ slot ] = valid[i].tex;
				constants.lgOrigin[ slot ] = src.origin;
				constants.lgInvSize[ slot ] = src.invSize;
				constants.lgBounds[ slot ].Set( ( float )src.gridBounds[0], ( float )src.gridBounds[1], ( float )src.gridBounds[2], 0.0f );
				constants.lgAtlas[ slot ].Set( 1.0f / ( float )res.x, 1.0f / ( float )res.y, src.tileParms.z, src.tileParms.w );
				constants.lgAabbMin[ slot ] = src.aabbMin;
				constants.lgAabbMax[ slot ] = src.aabbMax;
			}
			constants.lgParms.Set( ( float )validAreas, r_lightScale.GetFloat() * r_forceAmbient.GetFloat(), 0.0001f, 0.0f );
		}
	}
	const bool lfActive = ( backEnd.lightFroxelPass != NULL && backEnd.lightFroxelPass->RenderedForView( viewDef ) && backEnd.lightFroxelPass->IsActive() );
	const int lfSlot = lfActive ? backEnd.lightFroxelPass->ActiveSlot() : 0;
	nvrhi::IBuffer* lfRows = lfActive ? backEnd.lightFroxelPass->RowsBuffer() : NULL;
	nvrhi::ITexture* lfAtlas = lfActive ? backEnd.lightFroxelPass->AtlasTexture() : NULL;
	if( !CheckInjectSet( lgTex, lfRows, lfAtlas, lfSlot ) )
	{
		m_Layers.BillowMapRequestNotRun( "the fog's inject binding set could not be made" );
		return;
	}
	const bool waveCullActive = r_volumetricFogWaveCull.GetBool() && deviceManager != NULL && deviceManager->GetComputeWaveOpsSupported();
	constants.r3Parms.Set( sliceMaskActive ? 1.0f : 0.0f, waveCullActive ? 1.0f : 0.0f, lfActive ? 1.0f : 0.0f, 0.0f );
	commandList->writeBuffer( m_ConstantBuffer, &constants, sizeof( constants ) );

	const int groupsX = ( fillWidth + 7 ) / 8;
	const int groupsY = ( fillHeight + 7 ) / 8;
	nvrhi::ComputeState state;
	if( skip )
	{
		// V3: per-column farthest depth followed by separable H+V dilation to precompute reach slice in .g
		OPTICK_GPU_EVENT( "Fog_Columns" );
		nvrhi::BindingSetDesc columnsDesc;
		columnsDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, columnsDepth ),
			nvrhi::BindingSetItem::Texture_SRV( 1, m_SkyMask ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Columns )
		};
		ZoneBegin( commandList, FOG_ZONE_COLUMNS );
		state.pipeline = m_ColumnsKernel.pipeline;
		state.bindings = { backEnd.bindingCache.GetOrCreateBindingSet( columnsDesc, m_ColumnsKernel.layout ) };
		commandList->setComputeState( state );
		commandList->dispatch( fillWidth, fillHeight, 1 );

		nvrhi::BindingSetDesc dilateHDesc;
		dilateHDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, m_Columns ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_ColumnsTmp )
		};
		state.pipeline = m_ColumnsDilateHPipeline;
		state.bindings = { backEnd.bindingCache.GetOrCreateBindingSet( dilateHDesc, m_ColumnsDilateLayout ) };
		commandList->setComputeState( state );
		commandList->dispatch( ( fillWidth + 63 ) / 64, fillHeight, 1 );

		nvrhi::BindingSetDesc dilateVDesc;
		dilateVDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, m_ColumnsTmp ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Columns )
		};
		state.pipeline = m_ColumnsDilateVPipeline;
		state.bindings = { backEnd.bindingCache.GetOrCreateBindingSet( dilateVDesc, m_ColumnsDilateLayout ) };
		commandList->setComputeState( state );
		commandList->dispatch( fillWidth, ( fillHeight + 63 ) / 64, 1 );
		ZoneEnd( commandList, FOG_ZONE_COLUMNS );
	}
	if( m_NumMedia > 0 || m_LayersOn )		// TRACK M ( WP-M1b ): or the view's placed volumes
	{
		// V4: the media pass, before the inject that reads its volume; the same froxels as the inject
		OPTICK_GPU_EVENT( "Fog_Media" );
		ZoneBegin( commandList, FOG_ZONE_MEDIA );
		if( m_NumMedia > 0 )
		{
			state.pipeline = ( m_MediaPlace && m_MediaPlacePipeline ) ? m_MediaPlacePipeline.Get() : m_MediaKernel.pipeline.Get();		// TRACK M ( WP-B1 )
			state.bindings = { m_MediaKernel.bindingSet };
			commandList->setComputeState( state );
			commandList->dispatch( groupsX, groupsY, gridSlices );
		}
		// ---- TRACK M ( WP-M1b ): the layers' exact means, added to the plain pass's sum where it ran; over V8's box where
		// the inject runs over it ( its first column and row rounded down to 8, as the inject's ) ----
		if( m_LayersOn )
		{
			m_Layers.BuildBillowMap( commandList );		// lane L B2: the map of the mist's top, where the billows run and it is stale ( before the inject )
			if( !m_BoundsOn )
			{
				m_Layers.Dispatch( commandList, m_ConstantBuffer, m_Columns, m_Media, m_NumMedia > 0, groupsX, groupsY, gridSlices, 0, 0, 0, skip ? columnsDepth : NULL, m_SkyMask );
			}
			else if( m_BoxMin[0] <= m_BoxMax[0] && m_BoxMin[1] <= m_BoxMax[1] && m_BoxMin[2] <= m_BoxMax[2] )
			{
				const int ox = m_BoxMin[0] & ~7;
				const int oy = m_BoxMin[1] & ~7;
				m_Layers.Dispatch( commandList, m_ConstantBuffer, m_Columns, m_Media, m_NumMedia > 0, ( m_BoxMax[0] - ox ) / 8 + 1, ( m_BoxMax[1] - oy ) / 8 + 1,
								   m_BoxMax[2] - m_BoxMin[2] + 1, ox, oy, m_BoxMin[2], skip ? columnsDepth : NULL, m_SkyMask );		// WP-B1b: the depth and sky mask
			}
		}
		// ---- TRACK M end ----
		ZoneEnd( commandList, FOG_ZONE_MEDIA );
	}
	// WP-R3: build the 128-bit per-column slice occupancy mask once per column before inject/resolve/integrate read it
	if( sliceMaskActive )
	{
		OPTICK_GPU_EVENT( "Fog_SliceMask" );
		state.pipeline = m_SliceMaskKernel.pipeline;
		state.bindings = { m_SliceMaskSet };
		commandList->setComputeState( state );
		commandList->dispatch( groupsX, groupsY, 1 );
	}
	// WP-J21: the glow forms, in a view under the bloom's gate with the fog's glow on and every part of them there
	const bool glow = !m_GlowDead && m_InjectGlowSet && m_IntegrateGlowSets[ 1 - m_ResolvedIndex ] && BloomPass::FogGlowWantedForView( viewDef );
	m_GlowRendered = glow;
	if( glow && m_NoGlowFresh )
	{
		// a new volume holds whatever the allocation held, and the integrate reads every froxel the inject may skip
		commandList->clearTextureFloat( m_NoGlow, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_NoGlowFresh = false;
	}
	{
		OPTICK_GPU_EVENT( "Fog_Inject" );
		if( glow )
		{
			nvrhi::IComputePipeline* basePipe = clearAir ? m_InjectGlowClearAir.Get() : m_InjectGlow.Get();
			nvrhi::IComputePipeline* wavePipe = clearAir ? m_InjectGlowClearAirWave.Get() : m_InjectGlowWave.Get();
			state.pipeline = ( waveCullActive && wavePipe != NULL ) ? wavePipe : basePipe;		// WP-J21 + WP-R3
			state.bindings = { m_InjectGlowSet };
		}
		else
		{
			nvrhi::IComputePipeline* basePipe = clearAir ? m_InjectClearAir.Get() : m_Inject.pipeline.Get();
			nvrhi::IComputePipeline* wavePipe = clearAir ? m_InjectClearAirWave.Get() : m_InjectWave.Get();
			state.pipeline = ( waveCullActive && wavePipe != NULL ) ? wavePipe : basePipe;		// V8 ( B1 ) + WP-R3
			state.bindings = { m_Inject.bindingSet };
		}
		// ---- TRACK M ( WP-M1b ): the span forms, from the first view with placed volumes to the next camera cut ----
		if( m_Layers.SpanForms() )
		{
			nvrhi::IBindingSet* spanSet = m_Layers.InjectSet( lfSlot, glow );
			nvrhi::IComputePipeline* spanPipeline = m_Layers.InjectPipeline( clearAir, glow, waveCullActive );
			if( spanSet != NULL && spanPipeline != NULL )
			{
				state.pipeline = spanPipeline;
				state.bindings = { spanSet };
			}
		}
		// ---- TRACK M end ----
		ZoneBegin( commandList, FOG_ZONE_INJECT );
		commandList->setComputeState( state );
		assert( !m_BoundsOn || clearAir );		// the box's dispatch is the clear-air permutation's ( review O2-13 )
		if( !m_BoundsOn )
		{
			commandList->dispatch( groupsX, groupsY, gridSlices );
		}
		else if( m_BoxMin[0] <= m_BoxMax[0] && m_BoxMin[1] <= m_BoxMax[1] && m_BoxMin[2] <= m_BoxMax[2] )
		{
			// V8 ( B4 ): the box's thread groups alone, its first column and row rounded down to a multiple of 8 ( the kernel adds
			// the same origin to its ids: boxMin ); the groups' margin beyond the box ( up to 7 columns and rows ) is written as the
			// whole work writes it ( review CN4-4 ); an empty box dispatches nothing
			commandList->dispatch( ( m_BoxMax[0] - ( m_BoxMin[0] & ~7 ) ) / 8 + 1, ( m_BoxMax[1] - ( m_BoxMin[1] & ~7 ) ) / 8 + 1, m_BoxMax[2] - m_BoxMin[2] + 1 );
		}
		ZoneEnd( commandList, FOG_ZONE_INJECT );
	}
	// V3: this view's records are last frame's for the next fog view ( after the inject, which read the old ones )
	const int allRecords = ( llv != NULL && viewDef->recordLights != NULL ) ? Min( viewDef->numRecordLights, MAX_RECORD_LIGHTS ) : 0;
	if( allRecords > 0 )
	{
		commandList->copyBuffer( m_PrevRecords, 0, backEnd.recordLightsBuffer, 0, allRecords * sizeof( recordLight_t ) );
	}
	// the resolved volumes take turns: this frame's is the one last frame's was not
	m_ResolvedIndex = 1 - m_ResolvedIndex;
	{
		OPTICK_GPU_EVENT( "Fog_Resolve" );
		state.pipeline = m_Resolve.pipeline;
		state.bindings = { m_ResolveSets[ m_ResolvedIndex ] };
		ZoneBegin( commandList, FOG_ZONE_RESOLVE );
		commandList->setComputeState( state );
		commandList->dispatch( groupsX, groupsY, gridSlices );
		ZoneEnd( commandList, FOG_ZONE_RESOLVE );
	}
	{
		// one thread per column: it walks the slices from the camera outward
		OPTICK_GPU_EVENT( "Fog_Integrate" );
		state.pipeline = glow ? m_IntegrateGlow.pipeline : m_Integrate.pipeline;		// WP-J21
		state.bindings = { glow ? m_IntegrateGlowSets[ m_ResolvedIndex ] : m_IntegrateSets[ m_ResolvedIndex ] };
		ZoneBegin( commandList, FOG_ZONE_INTEGRATE );
		commandList->setComputeState( state );
		commandList->dispatch( groupsX, groupsY, 1 );
		ZoneEnd( commandList, FOG_ZONE_INTEGRATE );
	}
	// what the next fog view's history is made of
	m_HistoryValid = true;
	m_HistoryFrame = ( llv != NULL ) ? llv->viewFrame : 0;
	memcpy( m_HistoryGrid, historyGrid, sizeof( m_HistoryGrid ) );
	m_HistorySliceStep = m_SliceStep;
	m_PrevWarpParms = m_WarpParms;
	memcpy( m_PrevWarpSeg, m_WarpSeg, sizeof( m_PrevWarpSeg ) );
	m_HistoryMVP = viewDef->worldSpace.unjitteredMVP;
	m_HistoryOrigin = viewDef->renderOrigin;
	m_HistoryEye = constants.viewOrigin.ToVec3();
	m_HistoryMedium = constants.medium.w;
	memcpy( m_PrevFogBits, fogBits, bitRecords );
	m_PrevNumRecords = allRecords;

	// the probe: the console command asks for one, and it starts when none is under way
	if( r_fogProbeRequested && m_ProbeWait == 0 )
	{
		r_fogProbeRequested = false;
		m_ProbeSlices = gridSlices;
		m_ProbeColumn[0][0] = gridWidth / 2;
		m_ProbeColumn[0][1] = gridHeight / 2;
		m_ProbeColumn[1][0] = 0;
		m_ProbeColumn[1][1] = 0;
		m_ProbeColumn[2][0] = 0;
		m_ProbeColumn[2][1] = gridHeight / 2;
		m_ProbeRayParms = constants.rayParms;
		m_ProbeSliceStep = m_SliceStep;
		m_ProbeWarpParms = m_WarpParms;
		memcpy( m_ProbeWarpSeg, m_WarpSeg, sizeof( m_ProbeWarpSeg ) );
		m_ProbeSigmaT = sigmaT;
		m_ProbeSource = source;
		m_ProbeLit = !furnace;
		m_ProbeRecords = numRecords;
		m_ProbeTakeable = numTakeable;
		m_ProbeCull = cullMode;
		m_ProbeSigmaS = sigmaS;
		m_ProbeRenderOrigin = viewDef->renderOrigin;
		m_ProbeHistory = historyValid;
		ProbeMedia( constants );
		ProbeCopy( commandList );
		m_ProbeWait = FROXEL_PROBE_WAIT;
	}

	m_RenderedView = viewDef;
	m_RenderedFogLights = takeFogLights;		// V5: the apply tells the backend, whose FogAllLights then skips the fog pass for them
	BuildFogParms( viewDef, m_CurrentFogParms );
	m_CurrentFogParmsValid = true;
	// Populate pre-Apply parms ( fogParms.x = 0 ) so opaque ForwardPass ( USE_SSR ) can march reflected probe fog without fogging primary surfaces early
	froxelFogParms_t preApplyParms = m_CurrentFogParms;
	preApplyParms.fogParms.x = 0.0f;
	commandList->writeBuffer( backEnd.froxelFogParms, &preApplyParms, sizeof( preApplyParms ) );
	backEnd.ResetGraphicsStateCache();
}

/*
========================
VolumetricFogPass::Apply

Fogs the opaque picture of the fog view, in the backend's MRB_VOLUMETRICS_APPLY block: one triangle over the
view, picture = in-scatter + picture * transmittance by blending, so the picture is not read. It writes the fog
set's real constants ( D66 ) and hands the integrated volume to the backend's fog set ( D27 ); the caller resets
the graphics state cache behind it.
========================
*/
bool VolumetricFogPass::HasMedium( const viewDef_t* viewDef ) const
{
	return FroxelHasMedium( viewDef );
}

bool VolumetricFogPass::CanApply( const viewDef_t* viewDef ) const
{
	return m_RenderedView == viewDef && m_SkyMaskView == viewDef && m_SkyMask != NULL;
}

void VolumetricFogPass::BuildFogParms( const viewDef_t* viewDef, froxelFogParms_t& out ) const
{
	const int viewWidth = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int viewHeight = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

	out.volumeParms.Set( ( float )viewWidth / ( m_GridWidth * m_ColumnPixels ), ( float )viewHeight / ( m_GridHeight * m_ColumnPixels ), ( float )m_GridSlices, 1.0f / m_GridSlices );
	out.depthParms.Set( FROXEL_SLICE_BIAS, m_SliceStep, viewDef->projectionMatrix[3 * 4 + 2], viewDef->projectionMatrix[2 * 4 + 2] );
	out.fogParms.Set( 1.0f, ( float )r_volumetricFogDebug.GetInteger(), ( float )viewDef->viewport.x1, ( float )viewDef->viewport.y1 );
	out.reserved.Set( 1.0f / viewWidth, 1.0f / viewHeight, ( m_ViewGridWidth - 0.5f ) / m_GridWidth, ( m_ViewGridHeight - 0.5f ) / m_GridHeight );
	// V8 ( B2 ): where the view's bounded media can be seen ( BoundsBox ); zeros test nothing
	if( m_BoundsOn )
	{
		out.boundsRect = m_BoundsRect;
		out.boundsParms.Set( 1.0f, m_BoundsFirstSlice, 0.0f, 0.0f );
	}
	else
	{
		out.boundsRect.Zero();
		out.boundsParms.Zero();
	}
	out.boundsParms.z = 1.0f / FROXEL_STORE_SCALE;
	out.boundsParms.w = r_ssrFogAttenuate.GetBool() ? 1.0f : 0.0f;
	out.warpParms = m_WarpParms;
	out.warpParms.w = ( float )idMath::ClampInt( 1, 4, r_ssrFogSteps.GetInteger() );
	memcpy( out.warpSeg, m_WarpSeg, sizeof( out.warpSeg ) );
	const idRenderMatrix& mvp = viewDef->worldSpace.mvp;
	for( int r = 0; r < 4; r++ )
	{
		out.clipFromWorld[r].Set( mvp[r][0], mvp[r][1], mvp[r][2], mvp[r][3] );
	}
	FillRtFogFallback( viewDef, out.reflFog0, out.reflFog1 );
	out.reflFog0.y -= ( float )viewDef->renderOrigin.z;
	if( out.reflFog1.w > 0.0f )
	{
		out.reflFog1.w = idMath::ClampFloat( 64.0f, 65536.0f, r_volumetricFogFar.GetFloat() );
	}
}

bool VolumetricFogPass::GetCurrentFogParms( const viewDef_t* viewDef, froxelFogParms_t& out ) const
{
	if( !m_CurrentFogParmsValid || !CanApply( viewDef ) || !m_Integrated || !m_Resolved[ m_ResolvedIndex ] )
	{
		memset( &out, 0, sizeof( out ) );
		return false;
	}
	out = m_CurrentFogParms;
	return true;
}

void VolumetricFogPass::RunIdleBookkeeping( const viewDef_t* viewDef )
{
	ZonesRead();				// V6: once a frame ( DrawSkyMask's call came first where the view has a sky mask )
	m_RenderedView = NULL;
	m_CurrentFogParmsValid = false;

	// a probe's copy is read some fog views after it was made
	if( m_ProbeWait > 0 && --m_ProbeWait == 0 )
	{
		ProbeRead();
	}
	m_Layers.BillowMapRead();		// lane L B2 ( the review ): fogBillowMap's read, counted in fog views, before the early returns
	if( !FroxelHasMedium( viewDef ) )
	{
		ClearSkyMask();
		if( r_fogProbeRequested )
		{
			r_fogProbeRequested = false;
			common->Printf( "fogprobe: the air is clear ( no global fog, no medium, no fog light taken ), there is nothing to read\n" );
		}
		m_Layers.Reset();		// TRACK M ( review L-9 ): no stale volumes or held span forms when the fog wakes up later
	}
	else if( m_SkyMaskView != viewDef || m_SkyMask == NULL )
	{
		m_Layers.BillowMapRequestNotRun( "the view has no sky mask" );		// lane L B2 ( the fix review, Carbon 4 )
	}
}

void VolumetricFogPass::Apply( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( m_RenderedView != viewDef || m_SkyMaskView != viewDef || m_SkyMask == NULL )
	{
		return;					// Render() did not fill the volumes for this view, or the view has no sky mask
	}
	nvrhi::ITexture* skyMask2d = m_SkyMask;
	nvrhi::ITexture* skyMaskMsaa = m_SkyMaskMsaa;
	// Keep m_SkyMask and m_SkyMaskView for post-apply CaptureReflectionHistory of this exact viewDef;
	// RenderBackend clears both via ClearSkyMask() immediately after reflection capture (and CanApply() is already false via m_RenderedView = NULL)
	m_RenderedView = NULL;
	m_SkyMaskMsaa = NULL;
	m_CurrentFogParmsValid = false;

	Framebuffer* active = Framebuffer::GetActiveFramebuffer();
	if( active == NULL )
	{
		return;
	}
	const nvrhi::FramebufferDesc& activeDesc = active->GetApiObject()->getDesc();
	if( activeDesc.colorAttachments.empty() || !activeDesc.colorAttachments[0].valid() )
	{
		return;
	}
	nvrhi::ITexture* color = activeDesc.colorAttachments[0].texture;
	const nvrhi::TextureDesc& colorDesc = color->getDesc();

	// Under MSAA with sampleRateShading, sample per-sample msaaDepth (and msaa sky mask when present) so silhouette edges
	// do not bleed foreground/background fog across samples. Otherwise read single-sampled mip 0 Hi-Z / currentDepth.
	nvrhi::ITexture* msaaDepth = globalFramebuffers.msaaDepth;
	const bool sampleRateOk = ( deviceManager != NULL && deviceManager->GetSampleRateShadingSupported() );
	const bool canUseMsaaDepth = ( colorDesc.sampleCount > 1 ) && sampleRateOk && ( msaaDepth != NULL )
		&& ( msaaDepth->getDesc().sampleCount == colorDesc.sampleCount )
		&& ( msaaDepth->getDesc().width == colorDesc.width )
		&& ( msaaDepth->getDesc().height == colorDesc.height )
		&& m_ApplyPSMsaa;
	const bool canUseMsaaSky = canUseMsaaDepth && ( skyMaskMsaa != NULL )
		&& ( skyMaskMsaa->getDesc().sampleCount == colorDesc.sampleCount )
		&& ( skyMaskMsaa->getDesc().width == colorDesc.width )
		&& ( skyMaskMsaa->getDesc().height == colorDesc.height )
		&& m_ApplyPSMsaaSky;
	const int variant = canUseMsaaSky ? 2 : ( canUseMsaaDepth ? 1 : 0 );

	nvrhi::ITexture* depth = ( variant > 0 ) ? msaaDepth
		: ( R_UseHiZ() ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get() : globalImages->currentDepthImage->GetTextureHandle().Get() );
	nvrhi::ITexture* skyMask = ( variant == 2 ) ? skyMaskMsaa : skyMask2d;
	if( depth == NULL )
	{
		return;
	}

	if( !m_ApplyTarget || m_ApplyColor != color )
	{
		m_ApplyTarget = m_Device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( color ) );
		m_ApplyColor = color;
		if( m_ApplyColorFormat != colorDesc.format || m_ApplySampleCount != colorDesc.sampleCount )
		{
			for( int i = 0; i < 3; i++ )
			{
				m_ApplyPipelines[i] = nullptr;	// a pipeline is made for a framebuffer's formats
			}
			m_ApplyColorFormat = colorDesc.format;
			m_ApplySampleCount = colorDesc.sampleCount;
		}
	}
	if( !m_ApplyPipelines[ variant ] )
	{
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.bindingLayouts = { m_ApplyLayout };
		psoDesc.VS = m_ApplyVS;
		psoDesc.PS = ( variant == 2 ) ? m_ApplyPSMsaaSky : ( ( variant == 1 ) ? m_ApplyPSMsaa : m_ApplyPS );
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.depthStencilState.depthTestEnable = false;
		psoDesc.renderState.depthStencilState.depthWriteEnable = false;
		psoDesc.renderState.depthStencilState.stencilEnable = false;
		// source * ONE + destination * SRC_ALPHA: the shader returns the in-scatter and the transmittance. The
		// target's own alpha stays
		psoDesc.renderState.blendState.targets[0].blendEnable = true;
		psoDesc.renderState.blendState.targets[0].srcBlend = nvrhi::BlendFactor::One;
		psoDesc.renderState.blendState.targets[0].destBlend = nvrhi::BlendFactor::SrcAlpha;
		psoDesc.renderState.blendState.targets[0].srcBlendAlpha = nvrhi::BlendFactor::Zero;
		psoDesc.renderState.blendState.targets[0].destBlendAlpha = nvrhi::BlendFactor::One;
		m_ApplyPipelines[ variant ] = R_CreateGraphicsPipelineTimed( m_Device, psoDesc, m_ApplyTarget );
	}
	if( !m_ApplyPipelines[ variant ] )
	{
		return;
	}

	const int viewWidth = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int viewHeight = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

	froxelFogParms_t parms;
	BuildFogParms( viewDef, parms );
	commandList->writeBuffer( backEnd.froxelFogParms, &parms, sizeof( parms ) );

	// ---- TRACK J ( WP-J32 ): a scaled view's bloom runs after its shrink, in the view's place in the window, and turns its
	// pixel into a place in the fog by a second buffer: the same parms with that place's first pixel and size, so a window
	// pixel finds the screen UV its render pixels have here. Made at the first scaled view with fog, written in each ----
	if( R_ViewIsScaled( viewDef ) )
	{
		if( !backEnd.froxelFogParmsWindow )
		{
			nvrhi::BufferDesc windowParmsDesc = backEnd.froxelFogParms->getDesc();
			windowParmsDesc.debugName = "FroxelFogParmsWindow";
			// the made buffer's desc carries the write access the device gave the volatile buffer; a new volatile buffer
			// must ask for none ( NVRHI's Sys_Error otherwise, phase B's fog run at 1.5 )
			windowParmsDesc.cpuAccess = nvrhi::CpuAccessMode::None;
			backEnd.froxelFogParmsWindow = m_Device->createBuffer( windowParmsDesc );
		}
		if( backEnd.froxelFogParmsWindow )
		{
			const idScreenRect& windowRect = viewDef->windowRect;
			froxelFogParms_t windowParms = parms;
			windowParms.fogParms.z = ( float )windowRect.x1;
			windowParms.fogParms.w = ( float )windowRect.y1;
			windowParms.reserved.x = 1.0f / ( windowRect.x2 - windowRect.x1 + 1 );
			windowParms.reserved.y = 1.0f / ( windowRect.y2 - windowRect.y1 + 1 );
			commandList->writeBuffer( backEnd.froxelFogParmsWindow, &windowParms, sizeof( windowParms ) );
			backEnd.froxelFogParmsWindowWritten = true;
		}
	}
	// ---- END TRACK J ----

	// from here on the engine's fog set binds this view's volume in place of the dummy
	backEnd.froxelVolume = m_Integrated;
	// WP-J21: and the bloom's level-1 pass reads the never-glowing integral where this view's Render made it
	backEnd.froxelGlowView = m_GlowRendered;
	backEnd.froxelNoGlowVolume = m_GlowRendered ? m_NoGlowIntegrated.Get() : NULL;
	// V5: and the translucent draws after the apply fog themselves at their own depth ( D20, D83 ), until the end of
	// the view's translucent shader passes
	// ( review O1-3: also where the inject took fog lights, which the frontend did only with the cvar on: the fog pass skips
	// them, so the swap stays whole when the cvar changes between the frontend's frame and this one )
	backEnd.froxelFogTranslucent = r_volumetricFogTranslucent.GetBool() || m_RenderedFogLights;
	// V5 ( D21 ): the fog lights its inject took are drawn: FogAllLights leaves them to it
	backEnd.froxelFogLightsTaken = m_RenderedFogLights;

	// the set comes from the engine's cache, which ReleaseVolume() clears where the volume dies
	nvrhi::BindingSetDesc bindingSetDesc;
	bindingSetDesc.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 1, backEnd.froxelFogParms ),
		nvrhi::BindingSetItem::Texture_SRV( 15, m_Integrated ),
		nvrhi::BindingSetItem::Sampler( 5, commonRenderPasses->m_LinearClampSampler ),
		nvrhi::BindingSetItem::Texture_SRV( 0, depth ),
		nvrhi::BindingSetItem::Texture_SRV( 1, skyMask )
	};
	nvrhi::BindingSetHandle bindingSet = backEnd.bindingCache.GetOrCreateBindingSet( bindingSetDesc, m_ApplyLayout );

	const nvrhi::Viewport viewport( ( float )viewDef->viewport.x1, ( float )( viewDef->viewport.x2 + 1 ), ( float )viewDef->viewport.y1, ( float )( viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );
	nvrhi::GraphicsState state;
	state.indexBuffer = {};					// the fork leaves this one member uninitialized
	state.pipeline = m_ApplyPipelines[ variant ];
	state.framebuffer = m_ApplyTarget;
	state.bindings = { bindingSet };
	state.viewport.addViewport( viewport );
	// V8 ( B2 ): outside the rectangle the apply would add nothing and keep the picture ( the lookup returns ( 0, 0, 0, 1 ) there ):
	// the pixels whose centres lie in it, a pixel more each side; an empty rectangle keeps one pixel, which adds nothing
	nvrhi::Rect scissor( viewport );
	if( m_BoundsOn )
	{
		const int x0 = Max( 0, ( int )idMath::Floor( m_BoundsRect.x * viewWidth - 0.5f ) - 1 );
		const int x1 = Min( viewWidth - 1, ( int )idMath::Ceil( m_BoundsRect.z * viewWidth - 0.5f ) + 1 );
		const int y0 = Max( 0, ( int )idMath::Floor( m_BoundsRect.y * viewHeight - 0.5f ) - 1 );
		const int y1 = Min( viewHeight - 1, ( int )idMath::Ceil( m_BoundsRect.w * viewHeight - 0.5f ) + 1 );
		scissor = ( x0 <= x1 && y0 <= y1 ) ? nvrhi::Rect( viewDef->viewport.x1 + x0, viewDef->viewport.x1 + x1 + 1, viewDef->viewport.y1 + y0, viewDef->viewport.y1 + y1 + 1 )
				  : nvrhi::Rect( viewDef->viewport.x1, viewDef->viewport.x1 + 1, viewDef->viewport.y1, viewDef->viewport.y1 + 1 );
	}
	state.viewport.addScissorRect( scissor );
	commandList->setGraphicsState( state );

	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
	backEnd.ResetGraphicsStateCache();
	// a direct NVRHI draw goes past DrawElementsWithCounters
	if( backEnd.concurrencyStats )
	{
		backEnd.pc.passDraws[backEnd.currentPass]++;
	}

	// a probe that this view's Render() started reads the picture behind the apply
	if( m_ProbeWait == FROXEL_PROBE_WAIT )
	{
		ProbeStage( commandList, color, viewDef );
	}
}

/*
========================
VolumetricFogPass::ProbeStageTranslucent

V5: the probe's centre pixel once more, behind the view's translucent shader passes, which fog themselves at their
own depth; the backend calls it at the end of those passes in every view, and it copies only in the view whose
apply staged the probe. ProbeRead prints both pixels.
========================
*/
bool VolumetricFogPass::ProbeStageTranslucent( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( m_ProbeLateView != viewDef || m_ProbeLateColor == NULL )
	{
		return false;
	}
	const int centreX = ( viewDef->viewport.x1 + viewDef->viewport.x2 + 1 ) / 2;
	const int centreY = ( viewDef->viewport.y1 + viewDef->viewport.y2 + 1 ) / 2;
	commandList->copyTexture( m_ProbePixelLate, nvrhi::TextureSlice(),
							  m_ProbeLateColor, nvrhi::TextureSlice().setOrigin( centreX, centreY, 0 ).setSize( 1, 1, 1 ) );
	commandList->copyTexture( m_ProbePixelLateStaging, nvrhi::TextureSlice(), m_ProbePixelLate, nvrhi::TextureSlice() );
	m_ProbeHasPixelLate = true;
	m_ProbeLateColor = NULL;
	m_ProbeLateView = NULL;
	return true;
}

// The volumetric fog pass's debug-tools overlay; X0 lands it as a no-op and track V fills the body.
void VolumetricFogPass::DebugTools( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
}


void VolumetricFogPass::FillRtFogFallback( const viewDef_t* viewDef, idVec4& outFallback0, idVec4& outFallback1 )
{
	outFallback0.Zero();
	outFallback1.Zero();
	if( viewDef == NULL || !r_volumetricFog.GetBool() || !r_ssrFogAttenuate.GetBool() || r_volumetricFogFurnace.GetFloat() > 0.0f )
	{
		return;
	}
	const bool layered = R_FieldFogLayered();
	const float heightDist = r_volumetricFogHeightDistance.GetFloat();
	const float heightSigmaT = ( r_volumetricFogMedia.GetBool() && heightDist > 0.0f )
							   ? ( FOG_MEDIA_OPACITY_AT_D / Max( heightDist, FROXEL_MIN_FOG_DISTANCE ) ) : 0.0f;
	const float heightTopWorldZ = r_volumetricFogHeight.GetFloat();
	const float heightFalloff = layered ? r_fieldFogTail.GetFloat() : r_volumetricFogHeightFalloff.GetFloat();
	const float invHeightFalloff = ( heightFalloff > 1e-3f ) ? ( 1.0f / heightFalloff ) : 1000.0f;
	const float heightAlbedo = layered ? idMath::ClampFloat( 0.0f, 1.0f, r_fieldFogAlbedo.GetFloat() )
										: idMath::ClampFloat( 0.0f, 1.0f, r_volumetricFogHeightAlbedo.GetFloat() );

	const float globalDist = FroxelGlobalFogDistance();
	const float globalSigmaT = ( globalDist > 0.0f ) ? ( FROXEL_OPACITY_AT_D / Max( globalDist, FROXEL_MIN_FOG_DISTANCE ) ) : 0.0f;
	const float globalAlbedo = idMath::ClampFloat( 0.0f, 1.0f, r_volumetricFogAlbedo.GetFloat() );

	const float totalSigmaT = heightSigmaT + globalSigmaT;
	if( totalSigmaT <= 1e-7f )
	{
		return;
	}
	const float effAlbedo = ( heightSigmaT * heightAlbedo + globalSigmaT * globalAlbedo ) / totalSigmaT;
	const float ambientScale = r_lightScale.GetFloat() * r_forceAmbient.GetFloat() * 0.2820948f;
	const idVec4& sh0 = viewDef->shIrradiance[0];
	const float sx = Max( sh0.x * ambientScale, 0.0f ) * effAlbedo;
	const float sy = Max( sh0.y * ambientScale, 0.0f ) * effAlbedo;
	const float sz = Max( sh0.z * ambientScale, 0.0f ) * effAlbedo;

	outFallback0.Set( heightSigmaT, heightTopWorldZ, invHeightFalloff, globalSigmaT );
	outFallback1.Set( sx, sy, sz, 1.0f );
}
