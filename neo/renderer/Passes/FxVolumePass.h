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

#pragma once

#include "CommonPasses.h"
#include "FxVolumePass_cb.h"
#include "../BindingCache.h"

struct viewDef_t;

// WP-SPRITE-FX (Stage 4): Lazy post-Forward+ / pre-tonemap 3D FX volume evaluator & distortion pass.
// Allocates 0 B VRAM and executes 0 GPU commands until a view contains >= 1 visible fx_volume.
class FxVolumePass
{
public:
	FxVolumePass( nvrhi::IDevice* device, CommonRenderPasses* commonPasses );
	~FxVolumePass();

	void	BeginFrame( uint32 worldSerial );
	void	EndFrame();
	void	ClearBindingCache();
	int		EraseBindingCacheReferencing( nvrhi::ITexture* tex );
	int		EraseBindingCacheReferencingResource( nvrhi::IResource* res );
	void	Render( nvrhi::ICommandList* commandList,
					const viewDef_t* viewDef,
					nvrhi::ITexture* hdrColorTex,
					nvrhi::IFramebuffer* copyFramebuffer,
					nvrhi::ITexture* copyColorTex,
					int copyWidth,
					int copyHeight,
					nvrhi::ITexture* depthTex,
					const idVec4& blitSourceBox );
	void	ReleaseImages();
	void	ResetForLevelLoad();
	void	ClearPipelines();
	void	WarmUpPipelines( nvrhi::IFramebuffer* dummyColorFB, nvrhi::Format colorFormat, uint32_t sampleCount );

private:
	bool	EnsurePipeline( nvrhi::ITexture* hdrColorTex );
	bool	CreatePipelineForFramebuffer( nvrhi::IFramebuffer* fb, nvrhi::Format colorFormat, uint32_t sampleCount );

	nvrhi::DeviceHandle				m_Device;
	CommonRenderPasses*				m_CommonPasses;
	BindingCache					m_BindingCache;
	uint32							m_WorldSerial;
	bool							m_Dead;

	nvrhi::ShaderHandle				m_VS;
	nvrhi::ShaderHandle				m_PS;
	nvrhi::BindingLayoutHandle		m_Layout;
	nvrhi::BufferHandle				m_ConstantBuffer;

	nvrhi::ITexture*				m_CachedHdrColor;
	nvrhi::Format					m_CachedColorFormat;
	uint32_t						m_CachedSampleCount;
	nvrhi::FramebufferHandle		m_ColorFBO;
	nvrhi::GraphicsPipelineHandle	m_Pipeline;
};
