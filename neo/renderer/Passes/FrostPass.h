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
#include "FrostPass_cb.h"

struct viewDef_t;

// WP-J15 ( Wave 4C ): lazy 3-mip R11G11B10_FLOAT frosted-glass prefilter chain.
// Allocates 0 B VRAM until a frame draws an MF_REFRACT material referencing _currentRenderFrost
// with r_refract != 0 && r_refractFrost > 0.
class FrostPass
{
public:
	static const int FROST_MIP_LEVELS = 3;

	FrostPass( nvrhi::IDevice* device, CommonRenderPasses* commonPasses );
	~FrostPass();

	void				BeginFrame();
	nvrhi::ITexture*	Render( nvrhi::ICommandList* commandList,
								const viewDef_t* viewDef,
								nvrhi::ITexture* sourceTexture,
								nvrhi::ITexture* depthTexture,
								const idScreenRect* scissorRect,
								idVec2& outValidMinUV,
								idVec2& outValidMaxUV,
								idVec2& outMip0InvSize,
								idVec2& outUvScale );
	void				ReleaseImages();
	void				ResetForLevelLoad();
	void				WarmUpPipelines();

private:
	void				ReleaseChain( bool dropBackendBindings );
	bool				EnsureChain( int srcTexW, int srcTexH );
	bool				EnsureFirstSet( nvrhi::ITexture* sourceTexture, nvrhi::ITexture* depthTexture );
	void				DrawMip( nvrhi::ICommandList* commandList,
								 nvrhi::IGraphicsPipeline* pipeline,
								 nvrhi::IBindingSet* bindingSet,
								 int mipIndex,
								 const nvrhi::Rect& scissor,
								 const FrostDownConstants& constants );

	nvrhi::DeviceHandle				m_Device;
	CommonRenderPasses*				m_CommonPasses;
	nvrhi::Format					m_ChainFormat;
	bool							m_Dead;
	bool							m_ChainFresh;
	bool							m_UsedThisFrame;
	int								m_IdleFrames;

	nvrhi::ShaderHandle				m_VS;
	nvrhi::ShaderHandle				m_FirstPS;
	nvrhi::ShaderHandle				m_DownPS;
	nvrhi::BindingLayoutHandle		m_FirstLayout;
	nvrhi::BindingLayoutHandle		m_Layout;
	nvrhi::GraphicsPipelineHandle	m_FirstPipeline;
	nvrhi::GraphicsPipelineHandle	m_DownPipelines[FROST_MIP_LEVELS - 1];

	int								m_SrcTexW;
	int								m_SrcTexH;
	int								m_MipW[FROST_MIP_LEVELS];
	int								m_MipH[FROST_MIP_LEVELS];
	nvrhi::TextureHandle			m_Texture;
	nvrhi::FramebufferHandle		m_Frames[FROST_MIP_LEVELS];
	nvrhi::BindingSetHandle			m_FirstSet;
	nvrhi::ITexture*				m_CachedSource;
	nvrhi::ITexture*				m_CachedDepth;
	nvrhi::BindingSetHandle			m_DownSets[FROST_MIP_LEVELS - 1];
};
