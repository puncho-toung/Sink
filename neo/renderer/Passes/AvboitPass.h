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

#include "AvboitPass_cb.h"

enum avboitStageKind_t
{
	AVBOIT_STAGE_NONE = 0,
	AVBOIT_STAGE_ALPHA,
	AVBOIT_STAGE_ADDITIVE
};

struct avboitDrawEntry_t
{
	const drawSurf_t*	surf;
	nvrhi::ITexture*	imageTex;
	nvrhi::ISampler*	imageSampler;
	idScreenRect		scissorRect;
	avboitStageKind_t	kind;
	uint8_t				cullIdx;		// 0 = None, 1 = Front, 2 = Back
	uint8_t				glowPasses;		// 1 if passes bloom glow gate
	int32_t				drawDataIndex;
};

/*
===========================================================================

AvboitPass

Wave 4D ( AVBOIT ): Adaptive Voxel-Based Order-Independent Transparency for
particle quads ( SURF_FLAG_PARTICLE_QUAD ).
  Pass 1:  1/8-res optical-depth voxel splat into R32_UINT 3D volume
  Pass 2:  Front-to-back prefix integration into R16_FLOAT transmittance volume
  Pass 3:  1x order-independent alpha accumulation with energy normalization
  Pass 4:  Depthless composite onto hdrFBO / msaaFBO with SV_Coverage MSAA edge test
  Pass 4b: 1x additive particle pass attenuated by 3D smoke transmittance

===========================================================================
*/
class AvboitPass
{
public:
	explicit AvboitPass( nvrhi::IDevice* device );
	~AvboitPass();

	bool				IsSupported() const;

	avboitStageKind_t	ClassifyStage( const viewDef_t* viewDef,
									   const drawSurf_t* surf,
									   const idMaterial* shader,
									   const shaderStage_t* pStage,
									   const float* regs,
									   uint64 stageGLState ) const;

	void				BeginFrame();
	void				BeginView( const viewDef_t* viewDef );
	bool				HasCandidateSurfaces( const viewDef_t* viewDef,
											  const drawSurf_t* const* drawSurfs,
											  int numDrawSurfs,
											  int stereoEye ) const;
	bool				IsActiveForView() const;
	bool				HasAlphaThisView() const;

	bool				Render( nvrhi::ICommandList* commandList,
								const viewDef_t* viewDef,
								const drawSurf_t* const* drawSurfs,
								int numDrawSurfs,
								int stereoEye,
								float guiStereoScreenOffset,
								int localLastRefractIdx = INT_MAX );

	void				RenderAdditiveForeground( nvrhi::ICommandList* commandList,
												  const viewDef_t* viewDef );

	nvrhi::ITexture*	GetTransmittanceTexture() const;
	nvrhi::ITexture*	GetTransmittanceOrDummy() const;
	idVec4				GetHeatHazeParms( const viewDef_t* viewDef ) const;

	void				ReleaseImages();
	void				ResetForLevelLoad();
	void				ClearPipelines();
	void				ResetPipelines();
	void				WarmUpPipelines( bool useMsaa,
										 bool useFog,
										 nvrhi::IFramebuffer* compFbNoGlow,
										 nvrhi::IFramebuffer* compFbGlow,
										 nvrhi::IFramebuffer* addFbNoGlow,
										 nvrhi::IFramebuffer* addFbGlow,
										 bool addReversed );

	int64				HeldBytes() const;
	void				PrintImages() const;
	static void			ImagesCommand();

private:
	bool				LoadShaders();
	bool				CreateStaticLayouts();
	bool				EnsureIntegratePipeline();
	bool				EnsureMsaaDepthPipeline( bool useMsaaDepth );
	bool				EnsureMsaaDepthPipelineForFB( bool useMsaaDepth, nvrhi::IFramebuffer* fb );
	bool				EnsureDummyResources( nvrhi::ICommandList* commandList );
	bool				EnsureRenderTargets( int accumW, int accumH, int gridW, int gridH, bool halfRes, bool needGlow, bool needAccumDepth );
	bool				EnsureDrawsBuffer( int neededDraws );

	nvrhi::FramebufferHandle	GetOrCreateCompFBO( bool useMsaa, bool useGlow );
	nvrhi::IGraphicsPipeline*	GetOrCreateSplatPipeline( int cullIdx );
	nvrhi::IGraphicsPipeline*	GetOrCreateSplatPipelineForFB( int cullIdx, nvrhi::IFramebuffer* fb );
	nvrhi::IGraphicsPipeline*	GetOrCreateAccumPipeline( bool needGlow, bool needMsaaDepth, bool useFog, int cullIdx );
	nvrhi::IGraphicsPipeline*	GetOrCreateAccumPipelineForFB( bool needGlow, bool needMsaaDepth, bool useFog, int cullIdx, nvrhi::IFramebuffer* fb );
	nvrhi::IGraphicsPipeline*	GetOrCreateCompositePipeline( bool useGlow, bool useMsaaDepth, nvrhi::IFramebuffer* fb );
	nvrhi::IGraphicsPipeline*	GetOrCreateAdditivePipeline( bool useFog, bool useGlow, bool useMsaa, int cullIdx, nvrhi::IFramebuffer* fb, int reversedOverride = -1 );

	void				BuildViewParams( const viewDef_t* viewDef,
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
										 AvboitViewCB& outCB ) const;

	void				CollectViewDraws( const viewDef_t* viewDef,
										  const drawSurf_t* const* drawSurfs,
										  int numDrawSurfs,
										  int stereoEye,
										  float guiStereoScreenOffset,
										  int localLastRefractIdx,
										  bool froxelFogActive,
										  bool softDepthValid,
										  bool& outAnyAlphaGlow,
										  bool& outAnyAddBgGlow,
										  bool& outAnyAddFgGlow );

	void				RenderAdditiveList( nvrhi::ICommandList* commandList,
											const viewDef_t* viewDef,
											const idList<avboitDrawEntry_t, TAG_RENDER>& entries,
											bool anyGlow,
											bool froxelFogActive,
											bool softDepthValid,
											bool msaaActive,
											const nvrhi::Viewport& fullViewport,
											const nvrhi::Rect& viewScissor );

private:
	nvrhi::DeviceHandle			m_Device;
	nvrhi::InputLayoutHandle	m_DrawInputLayout;
	nvrhi::SamplerHandle		m_LinearClamp;

	bool						m_FragmentAtomicsSupported;
	bool						m_IndependentBlendSupported;
	bool						m_ShadersLoaded;
	bool						m_LayoutsCreated;
	bool						m_ActiveForView;
	bool						m_HasAlphaThisView;
	bool						m_SawAlphaThisFrame;
	bool						m_SawAnyDrawThisFrame;
	bool						m_AllocHalfRes;

	int							m_IdleAlphaFrames;
	int							m_IdleFrames;
	int							m_AllocWidth;
	int							m_AllocHeight;
	int							m_AllocGridW;
	int							m_AllocGridH;
	int							m_DrawsCapacity;
	nvrhi::Format				m_AccumDepthFormat;

	int							m_LastViewOriginX;
	int							m_LastViewOriginY;
	int							m_LastViewWidth;
	int							m_LastViewHeight;
	int							m_LastGridW;
	int							m_LastGridH;

	// Shaders
	nvrhi::ShaderHandle			m_SplatVS;
	nvrhi::ShaderHandle			m_SplatPS;
	nvrhi::ShaderHandle			m_IntegrateCS;
	nvrhi::ShaderHandle			m_CompVS;
	nvrhi::ShaderHandle			m_MsaaDepthPS[2];		// [useMsaaDepth]
	nvrhi::ShaderHandle			m_AccumPS[2][2][2];		// [fog][glow][msaaDepth]
	nvrhi::ShaderHandle			m_AddPS[2][2];			// [fog][glow]
	nvrhi::ShaderHandle			m_CompPS[2][2];			// [glow][msaaDepth]

	// Binding layouts
	nvrhi::BindingLayoutHandle	m_SplatLayout;
	nvrhi::BindingLayoutHandle	m_IntegrateLayout;
	nvrhi::BindingLayoutHandle	m_MsaaDepthLayout;
	nvrhi::BindingLayoutHandle	m_AccumLayouts[2];		// [fog]
	nvrhi::BindingLayoutHandle	m_AddLayouts[2];		// [fog]
	nvrhi::BindingLayoutHandle	m_CompLayouts[2][2];	// [glow][msaaDepth]

	// Pipelines
	nvrhi::ComputePipelineHandle	m_IntegratePipeline;
	nvrhi::GraphicsPipelineHandle	m_MsaaDepthPipe[2];		// [useMsaaDepth]
	nvrhi::GraphicsPipelineHandle	m_SplatPipelines[3];
	nvrhi::GraphicsPipelineHandle	m_AccumPipelines[2][2][2][3];
	nvrhi::GraphicsPipelineHandle	m_AddPipelines[2][2][2][3];
	nvrhi::GraphicsPipelineHandle	m_CompPipelines[2][2];

	// Cached pipeline metadata for FBO-dependent Pass 4 & Pass 4b
	uint32_t					m_AddPipeSampleCount[2][2][2][3];
	bool						m_AddPipeReversed[2][2][2][3];
	nvrhi::Format				m_AddPipeColorFmt[2][2][2][3];
	uint32_t					m_CompPipeSampleCount[2][2];
	nvrhi::Format				m_CompPipeColorFmt[2][2];

	// Buffers
	nvrhi::BufferHandle			m_ViewCB;
	nvrhi::BufferHandle			m_DrawsBuffer;

	// Textures & Framebuffers
	nvrhi::TextureHandle		m_SplatDummy;
	nvrhi::TextureHandle		m_Extinction;
	nvrhi::TextureHandle		m_Transmittance;
	nvrhi::TextureHandle		m_DummyTransmittance;
	nvrhi::TextureHandle		m_DummyExtinction;
	nvrhi::TextureHandle		m_AccumColor;
	nvrhi::TextureHandle		m_AccumWeight;
	nvrhi::TextureHandle		m_AccumGlow;
	nvrhi::TextureHandle		m_AccumDepth;
	nvrhi::TextureHandle		m_MsaaFarDepth;

	nvrhi::FramebufferHandle	m_SplatFBO;
	nvrhi::FramebufferHandle	m_MsaaFarDepthFBO;
	nvrhi::FramebufferHandle	m_AccumFBOs[2][2];		// [needGlow][needMsaaDepth]

	nvrhi::FramebufferHandle	m_CompHdrFBO;
	nvrhi::FramebufferHandle	m_CompHdrGlowFBO;
	nvrhi::FramebufferHandle	m_CompMsaaFBO;
	nvrhi::FramebufferHandle	m_CompMsaaGlowFBO;

	// Per-view scratch
	idList<AvboitDrawData, TAG_RENDER>		m_DrawDataScratch;
	idList<avboitDrawEntry_t, TAG_RENDER>	m_AlphaDraws;
	idList<avboitDrawEntry_t, TAG_RENDER>	m_AdditiveDrawsBg;
	idList<avboitDrawEntry_t, TAG_RENDER>	m_AdditiveDrawsFg;

	// WP-SFX3 (F2 P0-8): cached per-view state for deferred Pass 4b foreground-of-glass additive particles
	bool									m_FgReady;
	bool									m_FgAnyGlow;
	bool									m_FgFroxelFogActive;
	bool									m_FgSoftDepthValid;
	bool									m_FgMsaaActive;
	nvrhi::Viewport							m_FgViewport;
	nvrhi::Rect								m_FgViewScissor;
};
