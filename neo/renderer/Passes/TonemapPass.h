/*
* Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
* Copyright (C) 2022 Stephen Pridham (id Tech 4x integration)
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

#ifndef RENDERER_PASSES_TONEMAPPASS
#define RENDERER_PASSES_TONEMAPPASS

#include "CommonPasses.h"

// ---- TRACK G: the bloom pass and what its chain hands the tonemap draw ( Passes/BloomPass.h ) ----
class BloomPass;
struct BloomMix;
// ---- END TRACK G ----

struct ToneMappingParameters
{
	float exposureBias = -0.5f;
	float whitePoint = 3.f;
	bool enableColorLUT = true;
};

class TonemapPass
{
public:
	struct CreateParameters
	{
		uint32_t numConstantBufferVersions = 32;
		idImage* colorLUT = nullptr;
	};

	TonemapPass();

	void Init( nvrhi::DeviceHandle deviceHandle, CommonRenderPasses* commonPasses, const CreateParameters& params, nvrhi::IFramebuffer* _sampleFramebuffer );

	void SimpleRender( nvrhi::ICommandList* commandList, const ToneMappingParameters& params, const viewDef_t* viewDef, nvrhi::ITexture* sourceTexture, nvrhi::FramebufferHandle _fbHandle );

	bool IsLoaded() const
	{
		return isLoaded;
	}

	// ---- TRACK G: the bloom pass whose chain this pass's bloom variant mixes in. The pointer is not owned:
	// the backend sets it before every tonemap block, NULL for a view without bloom ----
	void SetBloomPass( BloomPass* pass )
	{
		bloomPass = pass;
	}

	// empty the bloom variant's binding-set list and its hash: a set must never outlive the chain whose level
	// it names, nor keep a dead level alive; the backend calls this where it deletes the bloom pass on the cvar
	void ReleaseBloomSets();
	void ResetForLevelLoad();
	void WarmUpPipelines( nvrhi::IFramebuffer* sampleFramebuffer, bool withBloom, bool withFinish, bool withLut );
	// ---- END TRACK G ----

	// ---- TRACK J ( WP-J3 ): true where the draw is a FINISH variant ( today's tone response after the gamma; in the main
	// view, viewDef_t::isMainView, the grain and the 8-bit dither too ): r_useFilmicPostFX 1, r_renderMode 0 and a view
	// the filmic pass of before reached, one that is not a subview ( the main view, the portal sky's, a GUI's 3D world, an
	// envshot face ). Subviews, and every view at r_useFilmicPostFX 0, draw the programs without FINISH as before ----
	static bool FinishWantedForView( const viewDef_t* viewDef );
	// ---- END TRACK J ----

private:
	// the draw; only SimpleRender calls it, after the exposure buffer's one write ( WP-J1 )
	void Render( nvrhi::ICommandList* commandList, const ToneMappingParameters& params, const viewDef_t* viewDef, nvrhi::ITexture* sourceTexture, nvrhi::FramebufferHandle _targetFb, const BloomMix* bloom = NULL );	// TRACK G: with a mix the bloom variant of the pixel shader draws; NULL is the draw without bloom

	// WP-J1: fills the exposure buffer with one value; SimpleRender calls it once, with TONEMAP_ADAPTED_LUMINANCE
	void ResetExposure( nvrhi::ICommandList* commandList, float initialExposure );

	// ---- TRACK G: the bloom variant of the draw, made at the first draw that has a mix ( a run with
	// r_bloom 0 makes none ) ----
	void InitBloom( nvrhi::IFramebuffer* sampleFramebuffer );
	void RenderBloom( nvrhi::ICommandList* commandList, const ToneMappingParameters& params, const viewDef_t* viewDef, nvrhi::ITexture* sourceTexture, nvrhi::FramebufferHandle _targetFb, const BloomMix* bloom );
	// ---- END TRACK G ----

	// ---- TRACK J ( WP-J3 ): the FINISH variants, each made at its first draw ( a run with r_useFilmicPostFX 0 makes
	// neither ); RenderFinish draws the one for a mix when there is one ----
	enum finishVariant_t
	{
		FINISH_PLAIN,		// tonemapping_finish: the draw without bloom, 96 bytes of constants
		FINISH_BLOOM,		// tonemapping_bloom_finish: with the bloom mix, 144 bytes
		NUM_FINISH_VARIANTS
	};
	void InitFinish( nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* sampleFramebuffer, const finishVariant_t variant );
	void RenderFinish( nvrhi::ICommandList* commandList, const ToneMappingParameters& params, const viewDef_t* viewDef, nvrhi::ITexture* sourceTexture, nvrhi::FramebufferHandle _targetFb, const BloomMix* bloom );
	// ---- END TRACK J ----

	// ---- TRACK K ( WP-K1 ): the LUT variants of the four programs, drawn in place of the program the view would draw when
	// the map has a colour table ( idColorLut::WantedForView: the main view only ); each made at its first draw on a layout
	// of its own, so no existing program's binding changes. Without a table the draw is exactly the one of before ----
	enum lutVariant_t
	{
		LUT_PLAIN,			// tonemapping_lut: 80 bytes of constants
		LUT_BLOOM,			// tonemapping_bloom_lut: 128
		LUT_FINISH,			// tonemapping_finish_lut: 96
		LUT_BLOOM_FINISH,	// tonemapping_bloom_finish_lut: 144
		NUM_LUT_VARIANTS
	};
	void InitLut( nvrhi::IFramebuffer* sampleFramebuffer, const lutVariant_t variant );
	bool UploadLut( nvrhi::ICommandList* commandList );
	void RenderLut( nvrhi::ICommandList* commandList, const ToneMappingParameters& params, const viewDef_t* viewDef, nvrhi::ITexture* sourceTexture, nvrhi::FramebufferHandle _targetFb, const BloomMix* bloom, const lutVariant_t variant );
	void LutProbeCopy( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::FramebufferHandle _targetFb );
	void LutProbeRead();
	// ---- END TRACK K ----

	bool                            isLoaded;
	idImage*                        colorLut;
	int                             colorLutSize;
	CommonRenderPasses*             commonPasses;
	nvrhi::DeviceHandle             device;
	nvrhi::ShaderHandle             tonemapShader;
	nvrhi::BufferHandle             toneMappingCb;
	nvrhi::BufferHandle             exposureBuffer;				// WP-J1: 4 bytes, written once with TONEMAP_ADAPTED_LUMINANCE; the draw and the bloom read it
	nvrhi::BindingLayoutHandle      renderBindingLayout;
	nvrhi::GraphicsPipelineHandle   renderPipeline;
	idList<nvrhi::BindingSetHandle> renderBindingSets;
	idHashIndex                     renderBindingHash;
	bool                            exposureWritten;			// WP-J1: true once SimpleRender has recorded the buffer's one write; a new pass ( vid_restart, a resize, a map load ) writes it again
	bool                            pcEnabledTonemap = false;	// true if push constants are used for Tonemap
	// ---- TRACK G: the bloom variant: the pass whose chain is mixed in ( not owned, NULL until the backend
	// gives one ), its shader, layout, pipeline and 128-byte constants, and its binding sets looked up by the
	// source texture and the level texture together ----
	BloomPass*                      bloomPass;
	nvrhi::ShaderHandle             bloomShader;
	nvrhi::BindingLayoutHandle      bloomBindingLayout;
	nvrhi::GraphicsPipelineHandle   bloomRenderPipeline;
	nvrhi::BufferHandle             toneMappingBloomCb;         // the 128-byte constants, when push constants are off
	idList<nvrhi::BindingSetHandle> bloomBindingSets;
	idHashIndex                     bloomBindingHash;
	int                             bloomChainSerial;           // the chain the set list was filled under; a new one empties the list
	bool                            pcEnabledBloom = false;     // true if push constants are used for the bloom variant
	uint32_t                        numConstantBufferVersions;  // _params' count, kept for the bloom variant's buffer made later
	// ---- END TRACK G ----
	// ---- TRACK J ( WP-J3 ): one FINISH variant: its pixel shader, layout, pipeline, constants buffer ( when push
	// constants are off ) and binding sets, looked up as the plain draw's and the bloom variant's are; the bloom form's
	// sets go with the chain's serial, in ReleaseBloomSets ----
	struct finishDraw_t
	{
		nvrhi::ShaderHandle             shader;
		nvrhi::BindingLayoutHandle      bindingLayout;
		nvrhi::GraphicsPipelineHandle   pipeline;
		nvrhi::BufferHandle             constantBuffer;
		idList<nvrhi::BindingSetHandle> bindingSets;
		idHashIndex                     bindingHash;
		bool                            pcEnabled = false;      // true if push constants carry the constants
		bool                            tried = false;          // InitFinish ran: a variant whose pipeline could not be made is not tried again
	};
	finishDraw_t                    finishDraws[NUM_FINISH_VARIANTS];
	nvrhi::TextureHandle            finishPlaceholder;          // t2 in FINISH: a 1 x 1 x 1 RGBA8 3D texture ( 4 bytes ), never read; made with the first FINISH variant
	// ---- END TRACK J ----
	// ---- TRACK K ( WP-K1 ): the LUT variants ( drawn as FINISH's are ), the table and the probe's readback ----
	finishDraw_t                    lutDraws[NUM_LUT_VARIANTS];
	nvrhi::TextureHandle            lutTexture;                 // _lutActive: 32^3 R10G10B10A2, 131 KB, made at the first graded draw; dies with the pass
	nvrhi::TextureHandle            lutRingTextures[NUM_FRAME_DATA]; // WP-RR0 (T1.11): rotating handles so live LUT writes avoid in-flight stalls
	int                             lutRingIndex = 0;
	int                             lutUploadedSerial = -1;     // idColorLut::Serial() of the table lutTexture holds
	nvrhi::StagingTextureHandle     lutProbeStaging;            // the debug strip's 1024 x 32 pixels, made at the first lutProbe
	int                             lutProbeFrame = -1;         // tr.frameCount of the pending readback's copy; -1 = none pending
	bool                            lutTextureTried = false;    // UploadLut tried to make lutTexture: a failure is not tried again in every frame
	// ---- END TRACK K ----
};

#endif