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
#ifndef RENDERER_PASSES_GTAOPASS_H_
#define RENDERER_PASSES_GTAOPASS_H_

/*
================================================================================================

GTAO ( 2026-12-03; plans/renderer-upgrade/gtao-2026-12-03/README.md )

Ground-truth ambient occlusion, the engine's one ambient occlusion: the term the lit passes read at t4 ( _ao0 ), made from
the prepass depth and the G-buffer's normals of a view, in up to five compute stages. The horizon search, the depth levels, the edge packing and the 3 x 3
denoiser are ported from Intel's XeGTAO 1.30 ( MIT; the notice is in shaders/builtin/SSAO/gtao.inc.hlsl ). The rest is this
engine's own arithmetic after published papers: visibility bitmasks ( Therrien, Levesque and Gilet 2023 ), the checkerboard
and quarter resolutions, the upscale ( after FidelityFX Super Resolution 1.0's kernel, AMD, MIT ), the temporal filter,
the surface-aligned kernel. No library is linked.

	gtao_depth		_gtaoDepth: the distance in front of the eye, R16F, five levels ( level L a texel of 2^L pixels,
					the weighted mean that leans to the farthest ). A surface that casts no occlusion is negative in level 0.
					And _gtaoShade for quarter resolution: the farthest distance of each block of four pixels
	gtao_main		the search: slices x steps a side in the depth levels, by the horizon of each side or by 32 visibility
					sectors a slice; the term / 1.5 in 8 bits and the packed depth edges. At every pixel; at every second
					pixel in a checkerboard; or at one pixel a block of four, the farthest ( a mean distance, as level 1's,
					lies in the air between a thing and the wall behind it, and drew a dark line along the thing's outline )
	gtao_denoise	a spatial pass: the 3 x 3 edge kernel, the checkerboard's fill, or the surface-aligned ring
	gtao_temporal	the term over the frames: reprojected by the camera's matrix, rejected by last frame's depth, held inside
					this frame's range, shortened in motion. History 16 bits: the term in 12, the frames it holds in 4.
					Last frame's depth is last frame's _gtaoDepth: with this filter on the pass keeps two and writes them
					in turn, and the checkerboard shades the other half of the pixels each frame
	gtao_upscale	quarter resolution back to every pixel: twelve taps, turned along the term's edge, weighted by depth

The last stage a configuration runs writes _ao0, dithered by under one step of its 8 bits.

Images follow the render size ( WP-J32 ) of the depth they are given and the resolution and filter in use; they are made
when a view first needs them and made again when one of those changes. The pass is made by GL_StartFrame while ambient
occlusion is on ( r_useSSAO, whose name is kept for saved configs ) and deleted by ClearCaches with every resize.

GTAO replaced the engine's two SSAO passes ( Donut's compute pass and the older pixel-shader one ), which are removed: the
owner's order of 2026-12-03, on the measurement that the low quality level costs less than SSAO did and draws a cleaner
term.

Only the game's main view keeps a history ( the back end's last-frame matrix is the main view's ); any other view that
takes ambient occlusion is filtered in space alone.

================================================================================================
*/

// the constants of the gtao_* shaders ( gtao.inc.hlsl's GtaoConstants ), lane for lane
struct gtaoConstants_t
{
	int32_t		viewRect[4];
	float		viewBounds[4];
	float		imagePixelSize[4];
	float		pixToView[4];
	float		depthParms[4];
	float		radiusParms[4];
	float		shapeParms[4];
	float		pixelParms[4];
	float		fadeParms[4];
	int32_t		workParms[4];
	int32_t		countParms[4];
	float		worldToView[3][4];
	float		reproject[4][4];
	float		temporalParms[4];
	float		mipParms[4];
	float		jitterParms[4];		// xy: prevJitterShiftPx - currJitterShiftPx ( pixels )
};

static const int	GTAO_DEPTH_LEVELS	= 5;
static const float	GTAO_FAR_DISTANCE	= 65000.0f;		// the sky's distance in _gtaoDepth ( under R16F's largest, 65504 )
static const float	GTAO_TERM_SCALE		= 1.5f;			// the working term is stored / 1.5 ( gtao.inc.hlsl )

enum gtaoResolution_t
{
	GTAO_RES_FULL,
	GTAO_RES_CHECKER,
	GTAO_RES_QUARTER
};

enum gtaoFlags_t
{
	GTAO_FLAG_MASK		= 1,
	GTAO_FLAG_FINAL		= 2,
	GTAO_FLAG_HISTORY	= 4,
	GTAO_FLAG_LANCZOS	= 8,
	GTAO_FLAG_SHADE		= 16
};

// what a quality level stands for; each lane can be set on its own by a cvar ( -1 there: the level's )
struct gtaoSettings_t
{
	int		resolution;			// gtaoResolution_t
	int		slices;				// 1 .. 9
	int		steps;				// a side, 1 .. 16
	bool	bitmask;			// visibility bitmasks; else the horizon search
	bool	spatial;
	bool	temporal;
	int		spatialPasses;		// 1 .. 3
	int		spatialKernel;		// 0 the 3 x 3 edge kernel, 1 the surface-aligned ring
	bool	lanczos;			// quarter resolution's upscale: twelve taps; else the four nearest
};

// what the back end hands a view's Render
struct gtaoFrame_t
{
	nvrhi::ITexture*	depth;				// _currentDepth
	nvrhi::ITexture*	normals;			// _currentNormals
	nvrhi::ITexture*	noise;				// _blueNoise256
	nvrhi::ITexture*	mask;				// r: receives none, g: casts none; NULL where nothing is excluded this frame
	nvrhi::ITexture*	dest;				// _ao0
	float				reproject[4][4];	// this frame's view position ( right, up, forward ) -> last frame's clip
	bool				mainView;			// the game's main view: the one view that keeps a history
	bool				historyUsable;		// and the matrix above is last frame's ( no camera cut )
	bool				noiseMoves;			// the view's frames are averaged ( TAA ): the noise may move without a history
	int					frameIndex;			// the back end's frame counter
	bool				bentNormal;			// WP-R6: compute RGBA8 world-space bent normals alongside AO
	float				jitterDelta[2];		// prevJitterShiftPx - currJitterShiftPx ( pixels )
};

class GtaoPass
{
public:
	GtaoPass( nvrhi::IDevice* device, CommonRenderPasses* commonPasses );

	bool					IsValid() const
	{
		return m_Valid;
	}

	// WP-R6: whether the device and shaders support the bent-normal path, and the format its history is stored in
	bool					BentNormalSupported() const { return m_BentNormalSupported; }
	nvrhi::Format			BentHistoryFormat() const { return m_BentHistoryFormat; }

	// the cvars as settings: the quality level's lanes, each replaced where its cvar is set
	static void				Settings( gtaoSettings_t& settings );

	// the view's term into frame.dest; false where nothing was written ( the caller leaves dest cleared to 1 )
	bool					Render( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, const gtaoFrame_t& frame );
	void					ResetForLevelLoad();

	void					PrintImages() const;
	static void				ImagesCommand();		// gtaoImages: the back end's pass ( a friend of the back end )

private:
	bool					MakeImages( int renderWidth, int renderHeight, const gtaoSettings_t& settings, bool history, bool bentNormal );
	void					Dispatch( nvrhi::ICommandList* commandList, nvrhi::IComputePipeline* pipeline, nvrhi::IBindingSet* set, const gtaoConstants_t& constants, int threadsX, int threadsY, int groupX );

	nvrhi::DeviceHandle				m_Device;
	CommonRenderPasses*				m_CommonPasses;
	bool							m_Valid;

	nvrhi::ShaderHandle				m_DepthShader;
	nvrhi::ShaderHandle				m_MainShaders[2][3];		// [ bitmask ][ steps: read, 2, 3 ]
	nvrhi::ShaderHandle				m_DenoiseShaders[3];		// 3 x 3, the checkerboard's fill, the surface-aligned ring
	nvrhi::ShaderHandle				m_TemporalShader;
	nvrhi::ShaderHandle				m_UpscaleShader;
	nvrhi::ComputePipelineHandle	m_DepthPipeline;
	nvrhi::ComputePipelineHandle	m_MainPipelines[2][3];
	nvrhi::ComputePipelineHandle	m_DenoisePipelines[3];
	nvrhi::ComputePipelineHandle	m_TemporalPipeline;
	nvrhi::ComputePipelineHandle	m_UpscalePipeline;
	nvrhi::BindingLayoutHandle		m_DepthLayout;
	nvrhi::BindingLayoutHandle		m_MainLayout;
	nvrhi::BindingLayoutHandle		m_DenoiseLayout;
	nvrhi::BindingLayoutHandle		m_TemporalLayout;
	nvrhi::BindingLayoutHandle		m_UpscaleLayout;
	// WP-R6: the bent-normal programs and their temporal layout, made only when the device can write RGBA8 and R10G10B10A2
	nvrhi::ShaderHandle				m_MainBentShaders[2][3];		// [ bitmask ][ steps: read, 2, 3 ]
	nvrhi::ShaderHandle				m_DenoiseBentShaders[3];		// 3 x 3, the checkerboard's fill, the surface-aligned ring
	nvrhi::ShaderHandle				m_TemporalBentShader;
	nvrhi::ShaderHandle				m_UpscaleBentShader;
	nvrhi::ComputePipelineHandle	m_MainBentPipelines[2][3];
	nvrhi::ComputePipelineHandle	m_DenoiseBentPipelines[3];
	nvrhi::ComputePipelineHandle	m_TemporalBentPipeline;
	nvrhi::ComputePipelineHandle	m_UpscaleBentPipeline;
	nvrhi::BindingLayoutHandle		m_TemporalBentLayout;			// m_TemporalLayout + Texture_SRV( 4 ) + Texture_UAV( 2 )
	nvrhi::BufferHandle				m_Constants;
	BindingCache					m_Sets;						// by their images; emptied whenever the images are made again

	// the images, for the render size, resolution and filter they were made for
	int								m_RenderSize[2];
	int								m_GridSize[2];				// the working images': the render size, or half of it each way
	int								m_Resolution;
	nvrhi::TextureHandle			m_Depth[2];					// _gtaoDepth0, 1: this frame's, and with the temporal filter last frame's
	nvrhi::TextureHandle			m_Shade[2];					// _gtaoShade0, 1: what quarter resolution shades, half the render size each way
	int								m_DepthIndex;				// the one this frame's views write, of either pair
	nvrhi::TextureHandle			m_Work[2];					// _gtaoWork0, 1: the term / 1.5, R8
	nvrhi::TextureHandle			m_Edges;					// _gtaoEdges, R8
	nvrhi::TextureHandle			m_History[2];				// _gtaoHistory0, 1, R16; made with the first temporal frame
	bool							m_HistorySupported;			// the device writes R16 from a shader
	int								m_HistoryFrame;				// the frame m_History[ m_HistoryIndex ] was written in, -1: it holds nothing
	int								m_HistoryIndex;
	int								m_HistoryUsed;				// the last frame the temporal filter ran in
	int								m_HistoryRect[4];			// the view it was written for
	// WP-R6: the bent-normal history ( R10G10B10A2 Cartesian N_b * 0.5 + 0.5 ) and the mode's state
	nvrhi::TextureHandle			m_BentHistory[2];			// _gtaoBentHistory0, 1; m_History stays R16 ( 12-bit AO + 4-bit frames )
	bool							m_BentNormalSupported;		// the device and shaders can run the bent-normal path
	bool							m_BentNormal;				// the images were made for the bent-normal mode
	nvrhi::Format					m_BentHistoryFormat;		// the format m_BentHistory is stored in
};

#endif // RENDERER_PASSES_GTAOPASS_H_
