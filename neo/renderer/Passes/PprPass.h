/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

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

===========================================================================
*/

#ifndef RENDERER_PASSES_PPRPASS_H_
#define RENDERER_PASSES_PPRPASS_H_

#include <nvrhi/nvrhi.h>
#include "VolumetricFogPass_cb.h"

struct pprConstants_t
{
	float		clipFromWorld[4][4];
	float		worldFromClip[4][4];
	float		prevClipFromWorld[4][4];
	float		eye[4];
	float		viewSize[4];
	int32_t		viewOrigin[4];		// xy = viewport origin, z = numPlanes, w = prevColorValid
	float		prevScale[4];		// xy = prevViewSize, zw = 1 / prevTexSize
	float		chain[4];			// xy = ssrColor view size, zw = 1 / ( 2 * ssrColor tex size )
	float		parms0[4];			// x = cutoff, y = fadeWidth, z = lobeConst, w = pixelsPerUnit
	float		parms1[4];			// x = edgeFade, y = maxMip, z = holeFeatherWidth (PASS 0) / debugMode (PASS 1), w = maxExtentMargin
};

struct pprCopyConstants_t
{
	int32_t		viewOriginSize[4];	// xy = view top-left in source, zw = view width, height
	float		parms[4];			// x = ceiling
};

struct alignas( 16 ) pprTransDataGPU_t
{
	pprPlane_t	planes[PPR_MAX_PLANES];	// 8 * 96 = 768 B
	float		worldFromClip[4][4];	// 64 B
	float		clipFromWorld[4][4];	// 64 B
	float		colorUvParms[4];		// 16 B: xy = 1 / srcTexSize, zw = vpOrigin / srcTexSize
	float		pprParms[4];			// 16 B: x = cutoff, y = fadeWidth, z = edgeFade, w = perturbScale
};
compile_time_assert( sizeof( pprTransDataGPU_t ) == 928 );

class PprPass
{
public:
	PprPass( nvrhi::IDevice* device );
	~PprPass();

	bool				IsValid() const
	{
		return m_Valid;
	}
	bool				PrevColorValidFor( int frameIndex, int renderWidth, int renderHeight ) const;
	bool				PrevColorUnfogged() const
	{
		return m_PrevColorUnfogged;
	}
	void				InvalidatePrevColor()
	{
		m_PrevColorFrame = -1;
		m_PrevColorUnfogged = false;
	}
	nvrhi::IBuffer*		GetTransAtlas() const
	{
		return m_TransAtlas.Get();
	}
	nvrhi::IBuffer*		GetTransDataBuffer() const
	{
		return m_TransDataBuffer.Get();
	}

	bool				CopyPrevColor( nvrhi::ICommandList* commandList, nvrhi::ITexture* frame, const idScreenRect& viewport, int frameIndex, nvrhi::ITexture* hiZ, bool unfogged = false );
	nvrhi::ITexture*	PreparePrevColorForFusedCapture( nvrhi::ICommandList* commandList, int renderWidth, int renderHeight );
	void				MarkPrevColorCaptured( int frameIndex, const idScreenRect& viewport, bool unfogged );
	bool				ExecuteOpaque( nvrhi::ICommandList* commandList, pprConstants_t& constants, const pprView_t* pprView,
									   nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* ssrResolved, nvrhi::ITexture* ssrColor, nvrhi::ITexture* ssrDepth, nvrhi::ITexture* ssrPrevDepth,
									   nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, const froxelFogParms_t* fogParms );
	bool				ExecuteTranslucent( nvrhi::ICommandList* commandList, pprConstants_t& constants, pprTransDataGPU_t& transData,
											const pprView_t* pprView, nvrhi::ITexture* hiZ );
	nvrhi::ITexture*	DrawDebug( nvrhi::ICommandList* commandList, int mode, const idScreenRect& viewport, const pprView_t* pprView,
								   nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* ssrResolved, bool hasOpaque = true );

	bool				HasOpaqueImages() const
	{
		return m_Intermediate != nullptr || m_PrevColor != nullptr || m_Debug != nullptr;
	}
	bool				HasPrevColor() const
	{
		return m_PrevColor != nullptr;
	}
	void				ReleaseImages();
	void				ReleaseOpaqueImages();
	void				ReleaseTranslucentImages();
	void				UpdateOpaqueHysteresis( bool opaqueWanted );
	void				ClearFogCache();
	void				ClearSsrCache();
	void				ResetForLevelLoad();

	int64				HeldBytes() const;
	void				PrintImages() const;
	static void			ImagesCommand();

private:
	bool				MakePrevColorImage( int renderWidth, int renderHeight );
	bool				MakeIntermediateBuffer( int renderWidth, int renderHeight );
	bool				MakeTranslucentImages( int renderWidth, int renderHeight, uint32_t needElems, int viewWidth, int viewHeight );
	void				ReleaseOpaqueHistoryImages();
	void				ReleaseDebugImage();

	nvrhi::DeviceHandle				m_Device;
	bool							m_Valid;

	nvrhi::ShaderHandle				m_CopyShader;
	nvrhi::BindingLayoutHandle		m_CopyLayout;
	nvrhi::ComputePipelineHandle	m_CopyPipeline;
	nvrhi::BindingSetHandle			m_CopySet;
	nvrhi::ITexture*				m_CopySrcInput;
	nvrhi::ITexture*				m_CopyHiZInput;

	nvrhi::ShaderHandle				m_ProjectShaders[2];		// 0 opaque 1x, 1 translucent 1/2x
	nvrhi::BindingLayoutHandle		m_ProjectLayout;
	nvrhi::ComputePipelineHandle	m_ProjectPipelines[2];
	nvrhi::BindingSetHandle			m_ProjectSet;
	nvrhi::ITexture*				m_ProjectHiZInput;
	nvrhi::BindingSetHandle			m_TransProjectSet;
	nvrhi::ITexture*				m_TransProjectHiZInput;

	nvrhi::ShaderHandle				m_ReflectShaders[2];		// PASS 0 opaque resolve, PASS 1 debug
	nvrhi::BindingLayoutHandle		m_ReflectLayout;
	nvrhi::ComputePipelineHandle	m_ReflectPipelines[2];

	static const int				REFLECT_SLOTS = 4;			// matches VolumetricFogPass m_Resolved[0..1] + _ssrDepth[0..1]
	nvrhi::BindingSetHandle			m_ReflectSets[REFLECT_SLOTS];
	void*							m_ReflectInputs[REFLECT_SLOTS][10];	// hiZ, normals, interBuf, prevColor, ssrColor, fogVol, fogRes, ssrResolved, depthPyr, prevDepthPyr
	int								m_ReflectNextSlot;

	nvrhi::BindingSetHandle			m_DebugSet;
	nvrhi::ITexture*				m_DebugInputs[3];			// hiZ, normals, ssrResolved
	nvrhi::IBuffer*					m_DebugInterInput;

	nvrhi::BufferHandle				m_Constants;
	nvrhi::BufferHandle				m_FogParms;
	nvrhi::BufferHandle				m_PlanesBuffer;
	nvrhi::BufferHandle				m_DummyIntermediate;
	nvrhi::SamplerHandle			m_LinearClamp;
	nvrhi::SamplerHandle			m_PointClamp;

	int								m_RenderSize[2];
	nvrhi::BufferHandle				m_Intermediate;
	nvrhi::TextureHandle			m_PrevColor;
	nvrhi::TextureHandle			m_Debug;

	int								m_TransRenderSize[2];
	uint32_t						m_TransAtlasElems;
	nvrhi::BufferHandle				m_TransAtlas;
	nvrhi::BufferHandle				m_TransDataBuffer;

	int								m_PrevColorFrame;
	bool							m_PrevColorUnfogged;
	int								m_PrevColorViewport[4];
	bool							m_FreshPrevColor;
	bool							m_FreshIntermediate;
	int								m_OpaqueIdleFrames;
	int								m_DebugIdleFrames;
};

#endif // RENDERER_PASSES_PPRPASS_H_
