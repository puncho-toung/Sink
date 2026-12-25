/*
* Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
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

#pragma once

#include <nvrhi/nvrhi.h>
#include <memory>

class CommonRenderPasses;

enum class TemporalAntiAliasingJitter
{
	None,
	MSAA,
	Halton,
	R2,
	WhiteNoise
};

struct TemporalAntiAliasingParameters
{
	float newFrameWeight = 0.1f;
	float clampingFactor = 1.0f;
	float maxRadiance = 10000.f;
	bool enableHistoryClamping = true;
	// ---- TAA REPAIR ----
	float motionFrameWeight = 0.1f;		// the new frame's weight under camera motion; at or below newFrameWeight it changes nothing
	bool clampTakesCenter = false;		// the clamp's box takes in the pixel's own colour
	bool fiveHistoryTaps = false;		// the history's Catmull-Rom read without its corner taps
	float sharpen = 0.0f;				// what is shown is pushed this share from the mean of its nine; 0 = none
	// ---- END TAA REPAIR ----
};

class TemporalAntiAliasingPass
{
private:
	CommonRenderPasses* m_CommonPasses;

	nvrhi::ShaderHandle m_TemporalAntiAliasingCS;
	nvrhi::ShaderHandle m_TemporalAntiAliasingSharpenCS;	// TAA REPAIR: the permutation with the sharpening
	nvrhi::SamplerHandle m_BilinearSampler;
	nvrhi::BufferHandle m_TemporalAntiAliasingCB;

	nvrhi::BindingLayoutHandle m_ResolveBindingLayout;
	nvrhi::BindingSetHandle m_ResolveBindingSet;
	nvrhi::BindingSetHandle m_ResolveBindingSetPrevious;
	nvrhi::ComputePipelineHandle m_ResolvePso;
	nvrhi::ComputePipelineHandle m_ResolveSharpenPso;		// TAA REPAIR: run while the sharpening is above 0

	// Wave 5B (M6): fused _ssrColor mips 0..3 pipelines and per-ping-pong binding sets
	nvrhi::DeviceHandle m_Device;
	nvrhi::TextureHandle m_UnresolvedColor;
	nvrhi::TextureHandle m_MotionVectors;
	nvrhi::TextureHandle m_ResolvedColor;
	nvrhi::TextureHandle m_Feedback1;
	nvrhi::TextureHandle m_Feedback2;
	nvrhi::BindingLayoutHandle m_ResolveSsrBindingLayout;
	nvrhi::BindingSetHandle m_ResolveSsrBindingSet[2];
	nvrhi::ComputePipelineHandle m_ResolveSsrPso;
	nvrhi::ComputePipelineHandle m_ResolveSharpenSsrPso;
	nvrhi::ITexture* m_ResolveSsrColor = nullptr;
	int m_PingPong = 0;

	uint32_t m_FrameIndex;
	uint32_t m_StencilMask;

	// ---- TRACK J ( WP-J32 ): the history images' own size, which the history's read scale is made from ( the window's at
	// factor 1, the render size under supersampling with TAA ) ----
	idVec2 m_HistoryTextureSize;
	// ---- END TRACK J ----

	bool pcEnabled = false; // true if push constants are used

public:
	struct CreateParameters
	{
		nvrhi::ITexture* sourceDepth = nullptr;
		nvrhi::ITexture* motionVectors = nullptr;
		nvrhi::ITexture* unresolvedColor = nullptr;
		nvrhi::ITexture* resolvedColor = nullptr;
		nvrhi::ITexture* feedback1 = nullptr;
		nvrhi::ITexture* feedback2 = nullptr;
		bool useCatmullRomFilter = true;
		uint32_t motionVectorStencilMask = 0;
		uint32_t numConstantBufferVersions = 16;
	};

	TemporalAntiAliasingPass();

	void Init(
		nvrhi::IDevice* device,
		CommonRenderPasses* commonPasses,
		const viewDef_t* viewDef,
		const CreateParameters& params );

	bool TemporalResolve(
		nvrhi::ICommandList* commandList,
		const TemporalAntiAliasingParameters& params,
		bool feedbackIsValid,
		const viewDef_t* viewDef,
		nvrhi::ITexture* ssrColor = nullptr );

	void ClearSsrCache();
	void ResetForLevelLoad();

	void AdvanceFrame();
	idVec2 GetCurrentPixelOffset( int frameIndex );

	uint32_t GetFrameIndex() const
	{
		return m_FrameIndex;
	}
};