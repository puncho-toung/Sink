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
#ifndef RENDERER_PASSES_SSRPASS_H_
#define RENDERER_PASSES_SSRPASS_H_

#include "VolumetricFogPass_cb.h"

/*
================================================================================================

TRACK K ( WP-K4 ): what the screen-space reflections' trace reads ( plans/renderer-upgrade/reflections-lut-2026-11-25/
00-PROPOSAL.md 5.2, 5.3; jkl-2026-12-02/lanes/k/K4/NOTES.md )

Reflections are an opt-in: a material with the keyword "ssr" flags the view that draws it ( viewDef_t::ssrSurfaces ), and
only a main view with that flag records any of this ( idRenderBackend::ssrView ). Its G-buffer draws of those materials
write the forward program's roughness into _currentNormals' alpha ( ssr_gbuffer.ps.hlsl ); then this pass makes:

	_ssrDepth	the nearest-depth pyramid, R32F, pixel levels 1 to 7 in mips 0 to 6, padded so each level halves the one
				below exactly ( level 1 is ceil( W / 2 ) rounded up to a multiple of 64 ) and addressed by pixel: the texel of
				pixel p at level L is p >> L, mip L - 1. Level 0 is _cszBuffer's mip 0, the single-sampled depth. Built right
				after the engine's Hi-Z ( BuildDepth )
	_ssrColor	the colour chain, R11G11B10F, level 0 at ceil( W / 2 ) x ceil( H / 2 ), 6 levels, each texel the mean of the
				frame's pixels under it; made at the end of the view from the picture the tonemap or the shrink reads
				( BuildColor ), so the next frame's trace reads last frame's finished picture

Both at the render size ( WP-J32 ): taken from their sources' own sizes at each build, made again when a size changes, and
not made at all until a view first wants them. The pass itself ( its shaders and pipelines ) is made by GL_StartFrame
while r_ssr is on or a console request waits, and deleted with every resize by ClearCaches; the census's counters wait for
the first census.

Also here: r_ssrDebug's pictures ( DrawDebug ), the census of ssrCensus ( a buffer the census rows of ssr_gbuffer add
into: per material slot, its pixels, those under the cutoff and those whose probe weight passes the bound ), and ssrDump's
read-backs. A read-back is copied in one frame and read three frames later, as lutProbe's.

For WP-K5: GetDepth(), GetColor(), and ColorValidFor(): the chain was built by the main view of the frame before.

TRACK K ( WP-K5 ): TraceAndResolve() runs right after the G-buffer of a view that traces ( ssr_trace.cs.hlsl ):

	_ssrTrace		RGBA16F, half the render size: one mirror ray a 2 x 2 of the view's pixels, premultiplied ( colour x
					confidence, confidence ), its colour from last frame's chain blurred by the roughness lobe
	_ssrResolved	RGBA16F, the render size: the four nearest rays by depth and normal agreement, faded on each pixel's own
					roughness toward r_ssrRoughnessCutoff; the forward's and the ambient programs' SSR twins read it at t26

================================================================================================
*/

// the push constants of ssr_reduce.cs.hlsl, lane for lane
struct ssrReduceConstants_t
{
	int32_t		srcSize[4];		// the source level's size; z, w the render size
	int32_t		dstSize[4];		// the level written; z the colour level written
	int32_t		origin[4];		// x, y the view's top-left pixel in the render-size images ( the first level's source only )
	float		ceiling;		// the colour's ceiling ( the first reduction )
	float		testScrub;		// r_ssrTestScrub: the first reduction reads a NaN, +Inf and -1 at three pixels of row 0
	float		pad[2];
};

// the push constants of ssr_debug.cs.hlsl
struct ssrDebugConstants_t
{
	int32_t		size[4];		// the view's size; z the level
	int32_t		origin[4];		// x, y the view's top-left pixel in the render-size images
};

// TRACK K ( WP-K5 ): the constants of ssr_trace.cs.hlsl ( PASS 0 the trace, 1 the resolve, 2 r_ssrDebug 4-6 ), lane for lane;
// filled by the back end ( idRenderBackend::SsrTraceView ), which holds the view's and last frame's matrices
struct ssrTraceConstants_t
{
	float		clipFromWorld[4][4];		// rows: the matrix that rasterized the depth ( worldSpace.mvp )
	float		worldFromClip[4][4];		// its inverse
	float		prevClipFromWorld[4][4];	// last frame's unjittered MVP, the render origin's move folded in
	float		eye[4];						// xyz the eye ( render-origin relative ), w zNear
	float		viewSize[4];				// the view's width, height, 1 / width, 1 / height
	int32_t		viewOrigin[4];				// xy the view's top-left in the render-size images; zw the trace's size
	float		chain[4];					// xy the chain's view size; zw 1 / ( 2 x the chain image's width, height )
	float		parms0[4];					// x the longest ray ( units ), y the roughness cutoff, z its fade width, w thickness ( units )
	float		parms1[4];					// x thickness per unit of distance, y origin bias, z screen-edge fade, w ray-end fade
	float		parms2[4];					// x, y the toward-the-eye fade, z the lobe constant, w pixels per unit at distance 1
	int32_t		parms3[4];					// x iterations, y the march's coarsest level, z the debug mode, w the chain's coarsest level
};

static const int	SSR_DEPTH_LEVELS	= 7;		// pixel levels 1 .. 7 ( level 0 is _cszBuffer mip 0 )
static const int	SSR_COLOR_LEVELS	= 6;
static const int	SSR_CENSUS_SLOTS	= 4096;		// materials a census can tell apart; the rest share the last slot
static const float	SSR_COLOR_CEILING	= 256.0f;	// the bloom's ceiling ( r_bloomCeiling's default ): the brightest emitter is 64
static const int	SSR_REQUEST_NAME	= 256;		// a console request's name ( ssrDump, ssrCensus )

class SsrPass
{
public:
	SsrPass( nvrhi::IDevice* device );

	bool					IsValid() const
	{
		return m_Valid;
	}
	nvrhi::IBuffer*			GetCensusBuffer() const
	{
		return m_CensusBuffer;
	}
	nvrhi::ITexture*		GetDepth() const
	{
		return m_Depth[m_DepthIdx];
	}
	nvrhi::ITexture*		GetPrevDepth( int frameIndex ) const
	{
		return ( m_PrevDepthFrame >= 0 && m_PrevDepthFrame == frameIndex - 1 && m_Depth[1 - m_DepthIdx] ) ? m_Depth[1 - m_DepthIdx].Get() : m_Depth[m_DepthIdx].Get();
	}
	nvrhi::ITexture*		GetColor() const
	{
		return m_Color;
	}
	// the chain was made by the main view of the frame before frameIndex, at this render size ( WP-K5 )
	bool					ColorValidFor( int frameIndex, int renderWidth, int renderHeight ) const;
	// the chain was captured pre-translucent by the main view of frameIndex itself, at this render size
	bool					ColorValidForCurrent( int frameIndex, int renderWidth, int renderHeight ) const;
	bool					ColorUnfogged() const
	{
		return m_ColorUnfogged;
	}
	// the view the chain was made for: x, y its top-left in the render-size images, z, w its size; the chain's texel t of
	// level L covers the view's pixels t * 2^( L + 1 ) and on, the pyramid's texel t of level L the pixels t * 2^L and on
	const int*				GetColorViewport() const
	{
		return m_ColorViewport;
	}
	void					InvalidateColor()
	{
		m_ColorFrame = -1;
		m_ColorUnfogged = false;
	}

	// the pyramid from hiZ's mip 0 ( _cszBuffer, the render size ); review K-b, stage 2, 5: traced false ( a view whose only
	// reader is the blood stage ) sets the view's sizes and makes the chain's image alone unless needResolved ( WP-PPR1 )
	bool					BuildDepth( nvrhi::ICommandList* commandList, nvrhi::ITexture* hiZ, const idScreenRect& viewport, bool traced, bool needResolved = false, bool needTrace = false, int frameIndex = -1, bool needColor = true );
	bool					EnsureRtImages( nvrhi::ICommandList* commandList, nvrhi::ITexture* hiZ, const idScreenRect& viewport, bool needResolved, bool needTrace, bool needColor = false );
	bool					EnsureColorImages( nvrhi::ICommandList* commandList, int renderWidth, int renderHeight );
	void					GetColorInfo( int outViewport[4], int outTexSize[2] ) const;
	// the chain from the frame the tonemap or the shrink reads; frameIndex is the back end's frame counter
	// TRACK K ( bloodcost ): levels: how many levels to make now ( 1: level 0 alone, which is all the blood stage reads );
	// the rest wait, owed, until CompleteColor makes them from level 0 as BuildColor would have
	bool					BuildColor( nvrhi::ICommandList* commandList, nvrhi::ITexture* frame, int frameIndex, int levels = SSR_COLOR_LEVELS, bool unfogged = false );
	// TRACK K ( bloodcost ): the owed levels of the chain in the image, from its level 0 with the sizes it was made at;
	// nothing where the chain is whole or none. The trace calls it before it reads the chain
	void					CompleteColor( nvrhi::ICommandList* commandList );
	// Wave 5B (M6): fuse mips 0..3 into TAA resolve or compute MSAA resolve, then finish mips 4..5 via PASS 7
	bool					CanFuseColor( nvrhi::ITexture* frame, const idScreenRect& viewport ) const;
	bool					FinishFusedColor( nvrhi::ICommandList* commandList, int frameIndex, bool unfogged = false );
	bool					ReduceFusedEnabled() const;
	bool					CanBuildColorFusedMsaa( int sampleCount ) const;
	bool					BuildColorFused( nvrhi::ICommandList* commandList, nvrhi::ITexture* frame, nvrhi::ITexture* depth0, nvrhi::ITexture* skyMask, nvrhi::IBuffer* fogParmsBuf, nvrhi::ITexture* fogIntegrated, nvrhi::ISampler* fogSampler, nvrhi::ITexture* pprPrev, int frameIndex, bool unfog );
	void					ClearCaptureFusedCache();
	// r_ssrDebug's picture at the render size; NULL where it could not be drawn
	nvrhi::ITexture*		DrawDebug( nvrhi::ICommandList* commandList, int mode, int level, nvrhi::ITexture* normals, nvrhi::ITexture* hiZ );
	nvrhi::ITexture*		EnsureDebugTexture();
	nvrhi::ITexture*		GetDebug() const { return m_Debug.Get(); }

	// ---- TRACK K ( WP-K5 ): the trace ( half size ) and the resolve ( _ssrResolved, the render size ) of this frame's view,
	// from the pyramid BuildDepth made and last frame's chain; Clear writes _ssrResolved 0 ( a view whose chain is not last
	// frame's: the SSR twins then draw the probe under the bounded weight ). The constants' view and chain lanes are the
	// caller's; the pass fills the trace's size and the chain image's scale ----
	static int				PackResolveFlags( bool forceRt, bool hasPprRt = false, bool isCheckerboard = false )
	{
		return ( forceRt ? 1 : 0 ) | ( hasPprRt ? 2 : 0 ) | ( isCheckerboard ? 4 : 0 );
	}
	bool					TraceAndResolve( nvrhi::ICommandList* commandList, ssrTraceConstants_t& constants, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, const froxelFogParms_t* fogParms );
	bool					TraceOnly( nvrhi::ICommandList* commandList, ssrTraceConstants_t& constants, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, const froxelFogParms_t* fogParms );
	bool					PrepareForRt( nvrhi::ICommandList* commandList, ssrTraceConstants_t& constants, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, const froxelFogParms_t* fogParms, bool forceRt = false, bool hasPprRt = false, bool isCheckerboard = false );
	void					SetResolveForceRt( nvrhi::ICommandList* commandList, bool forceRt, bool hasPprRt = false, bool isCheckerboard = false );
	void					ClearFogCache();
	void					ResetForLevelLoad();
	bool					Resolve( nvrhi::ICommandList* commandList );		// after TraceAndResolve, timed apart
	nvrhi::ITexture*		TraceTexture() const { return m_Trace.Get(); }
	nvrhi::IBuffer*			TraceConstantsBuffer() const { return m_TraceConstants.Get(); }
	nvrhi::IBuffer*			FogParmsBuffer() const { return m_FogParms.Get(); }
	const ssrTraceConstants_t& LastConstants() const { return m_LastConstants; }
	bool					ClearResolved( nvrhi::ICommandList* commandList );
	void					MarkResolvedDirty()
	{
		m_ResolvedZero = false;
	}
	bool					ColorSupported() const			// the device writes the chain ( R11G11B10 as a UAV ): without it nothing traces
	{
		return m_ColorSupported;
	}
	nvrhi::ITexture*		GetResolved() const
	{
		return m_Resolved;
	}
	void					SetRenderOrigin( const idVec3& origin )
	{
		m_RenderOrigin = origin;
	}
	nvrhi::ITexture*		GetTrace() const
	{
		return m_Trace;
	}
	// ---- TRACK K end ----

	// ---- TRACK K ( K5b ): the images are let go ( r_ssr 0; the first main view after a map load that traces nothing ) and the
	// next view that traces makes them again; ssrImages prints what the pass holds ----
	bool					HasColorImages() const
	{
		return m_Color != nullptr;
	}
	bool					HasDepthImages() const
	{
		return m_Depth[0] != nullptr || m_Depth[1] != nullptr;
	}
	void					ReleaseImages();
	void					ReleaseColorImages();
	void					ReleaseDepthImages();
	void					UpdateHysteresis( bool wantColor, bool wantDepth );
	void					PrintImages() const;
	int64					HeldBytes() const;		// WP-K6: what PrintImages sums ( the HUD's SSR row )
	static void				ImagesCommand();		// ssrImages: the back end's pass ( a friend of the back end )
	// form A, the idle skip ( r_ssrIdleSkip, 0 by default ): a half-size count of the view's smooth tagged pixels, read back
	// three frames later; while the last count read is 0 the pyramid, the trace, the resolve and the chain wait ----
	bool					WakeTest( nvrhi::ICommandList* commandList, ssrTraceConstants_t& constants, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, int frameIndex );
	void					DecideSleep( bool idleSkip );		// at the start of a view that traces
	bool					ResolvedIsZero() const;
	bool					ResolvedHasSsrPixels() const;
	bool					Sleeping() const
	{
		return m_Sleeping;
	}
	// ---- TRACK K end ----

	// the colour chain's level sizes ( texels; each level has one more column and row, copies of its last ) and the
	// pyramid's ( padded ), and the view the pyramid was made for this frame ( its top-left in the render-size images )
	const int*				GetColorLevelSize( int level ) const
	{
		return m_ColorSize[ idMath::ClampInt( 0, SSR_COLOR_LEVELS - 1, level ) ];
	}
	const int*				GetDepthLevelSize( int level ) const		// pixel level 1 .. 7
	{
		return m_DepthSize[ idMath::ClampInt( 1, SSR_DEPTH_LEVELS, level ) - 1 ];
	}
	const int*				GetViewOrigin() const
	{
		return m_ViewOrigin;
	}

	// ssrCensus: the next main view draws every opaque lit material with the census rows. The console's requests are
	// static, so they arm the pass before it exists ( GL_StartFrame makes it while one is pending, RequestsPending )
	static void				RequestCensus( const char* fileName );
	static bool				RequestsPending()
	{
		return s_CensusArmed || s_DumpArmed;
	}
	bool					CensusArmed() const;
	bool					CensusBegin( nvrhi::ICommandList* commandList );	// makes ( once ) and clears the counters
	int						CensusSlot( const idMaterial* material );			// the material's slot this census
	void					CensusEnd( nvrhi::ICommandList* commandList, int frameIndex );

	// ssrDump: the next ssr view's images read back to files
	static void				RequestDump( const char* name );
	static void				CancelDump()
	{
		s_DumpArmed = false;
	}
	bool					DumpArmed() const;
	void					DumpCopy( nvrhi::ICommandList* commandList, nvrhi::ITexture* normals, nvrhi::ITexture* hiZ, nvrhi::ITexture* frame, int frameIndex );

	// reads what was copied three frames ago ( the census and the dump ); the back end calls it once a frame
	void					Poll( int frameIndex );

private:
	bool					MakeImages( int renderWidth, int renderHeight, bool needDepth, bool needResolved, bool needTrace, bool needColor );
	bool					MakeImagesAt( int renderWidth, int renderHeight, bool needDepth, bool needResolved, bool needTrace, bool needColor );		// TRACK K ( K5b ): after ReleaseImages
	bool					MakeColorImage();		// _ssrColor 6-mip chain at half the render size (lazy: only when chain is wanted)
	bool					MakeResolvedImage();	// WP-PPR1: _ssrResolved separated from _ssrDepth/_ssrTrace
	bool					MakeDepthImage();		// _ssrDepth pyramid at the render size
	bool					MakeTraceImage();		// _ssrTrace at half the render size (SSR and/or PPR RT fallback)
	void					ClearFreshImages( nvrhi::ICommandList* commandList );
	void					ClearReduceSets();
	void					FillViewConstants( ssrTraceConstants_t& constants, int vw, int vh ) const;
	bool					EnsureResolveSet( nvrhi::ITexture* hiZ, nvrhi::ITexture* normals );
	void					WriteTraceConstantsAndFog( nvrhi::ICommandList* commandList, const ssrTraceConstants_t& constants, const froxelFogParms_t* fogParms );
	void					SetViewSizes( int viewWidth, int viewHeight );
	nvrhi::BindingSetHandle	ReduceSet( int pass, nvrhi::ITexture* source, int sourceMip, nvrhi::ITexture* dest, int destMip );
	nvrhi::BindingSetHandle	ReduceMultiSet( int uavCount, nvrhi::ITexture* source, int sourceMip, nvrhi::ITexture* dest, int baseDestMip );
	bool					ColorLevel( nvrhi::ICommandList* commandList, nvrhi::ITexture* frame, int level, int viewWidth, int viewHeight, int originX, int originY );	// TRACK K ( bloodcost )

	nvrhi::DeviceHandle				m_Device;
	bool							m_Valid;

	nvrhi::ShaderHandle				m_ReduceShaders[8];		// PASS 0 .. 3 single-level, 4 .. 7 fused SPD
	nvrhi::ComputePipelineHandle	m_ReducePipelines[8];
	nvrhi::BindingLayoutHandle		m_ReduceLayout;
	nvrhi::BindingLayoutHandle		m_ReduceMultiLayouts[3];	// 2, 3, 4 UAVs ( indexed by uavCount - 2 )
	nvrhi::ShaderHandle				m_CaptureFusedShader;		// PASS 8 fused unfog + ppr_copy + ssr_color mips 0..3
	nvrhi::ComputePipelineHandle	m_CaptureFusedPipeline;
	nvrhi::ComputePipelineHandle	m_CaptureFusedMsPipelines[3];	// PASS 8 reading the multisampled colour itself ( 2, 4, 8 samples )
	nvrhi::BindingLayoutHandle		m_CaptureFusedLayout;
	nvrhi::TextureHandle			m_DummyPprPrev;
	static const int				CAPTURE_FUSED_SLOTS = 4;
	nvrhi::BindingSetHandle			m_CaptureFusedSets[CAPTURE_FUSED_SLOTS];
	void*							m_CaptureFusedKeys[CAPTURE_FUSED_SLOTS][7];
	int								m_CaptureFusedNextSlot;
	nvrhi::ShaderHandle				m_DebugShaders[3];		// MODE 1 .. 3
	nvrhi::ComputePipelineHandle	m_DebugPipelines[3];
	nvrhi::BindingLayoutHandle		m_DebugLayout;

	// ---- TRACK K ( WP-K5 ): the trace's programs ( PASS 0 trace, 1 resolve, 2 debug ), their layouts and sets, its constants,
	// and its two images ( made with the others in MakeImages ) ----
	nvrhi::ShaderHandle				m_TraceShaders[4];		// PASS 3: the trace with its hits' positions ( r_ssrTestHitPosition )
	nvrhi::ComputePipelineHandle	m_TracePipelines[4];
	nvrhi::BindingLayoutHandle		m_TraceLayouts[3];
	nvrhi::BindingSetHandle			m_TraceSets[3];
	nvrhi::ITexture*				m_TraceSetInputs[3][2];	// the scene images a set was made with ( hiZ, normals )
	static const int				TRACE_FOG_SLOTS = 4;	// WP-R7: ping-pong slot cache for resolved fog volume + ping-pong _ssrDepth[2]
	nvrhi::BindingSetHandle			m_TraceFogSets[TRACE_FOG_SLOTS];
	nvrhi::ITexture*				m_TraceFogSetInputs[TRACE_FOG_SLOTS][6];	// hiZ, normals, fogVolume, fogResolved, curDepth, prevDepth
	int								m_TraceFogNextSlot;
	nvrhi::BufferHandle				m_TraceConstants;
	nvrhi::BufferHandle				m_FogParms;				// WP-R7: volatile froxelFogParms_t CB bound at b1 in m_TraceSets[0]
	nvrhi::SamplerHandle			m_LinearClamp;
	nvrhi::TextureHandle			m_Trace;				// _ssrTrace, RGBA16F, ceil( W / 2 ) x ceil( H / 2 )
	nvrhi::TextureHandle			m_Resolved;				// _ssrResolved, RGBA16F, W x H
	ssrTraceConstants_t				m_LastConstants;		// the debug views' view lanes
	idVec3							m_RenderOrigin;			// the view's render origin ( ssrDump writes it beside the constants )
	// K5b form A: the wake test's program, layout, set, counter and its three read-back buffers
	nvrhi::ShaderHandle				m_WakeShader;
	nvrhi::ComputePipelineHandle	m_WakePipeline;
	nvrhi::BindingLayoutHandle		m_WakeLayout;
	nvrhi::BindingSetHandle			m_WakeSet;
	nvrhi::ITexture*				m_WakeSetInputs[2];
	nvrhi::BufferHandle				m_WakeCount;
	nvrhi::BufferHandle				m_WakeStaging[3];
	int								m_WakeFrame[3];			// the frame each was copied in, -1 none
	int								m_WakeDiscardBefore;	// copies of earlier frames are not read ( a reset )
	int								m_WakeCountRead;		// the last count read back, -1 none yet
	int								m_WakeZeroReads;		// review K-b ( Carbon 2 ): counts of 0 read in a row; it sleeps after SSR_SLEEP_AFTER_ZERO_READS
	bool							m_Sleeping;
	bool							m_ResolvedZero;			// _ssrResolved holds 0 since its last clear
	bool							m_ResolvedHasSsrPixels;	// WP-RR2: true after SsrPass::Resolve() wrote non-PPR pixels into _ssrResolved
	// ---- TRACK K end ----

	// the images, at the render size they were made for
	int								m_RenderSize[2];
	nvrhi::TextureHandle			m_Depth[2];
	int								m_DepthIdx;
	int								m_DepthFrame;
	int								m_PrevDepthFrame;
	nvrhi::TextureHandle			m_Color;
	nvrhi::TextureHandle			m_Debug;
	int								m_DepthSize[SSR_DEPTH_LEVELS][2];
	int								m_ColorSize[SSR_COLOR_LEVELS][2];
	int								m_ColorFrame;			// the frame the chain was made in, -1 none
	bool							m_ColorUnfogged;		// true when the chain was captured before VolumetricFogPass::Apply
	int								m_ColorViewport[4];		// the view it was made for
	int								m_ColorLevels;			// TRACK K ( bloodcost ): the levels of it made, from 0 ( the rest owed )
	int								m_ViewSize[2];			// this frame's view: its size, the levels' sizes follow it
	int								m_ViewOrigin[2];
	bool							m_Fresh;				// the chain's image is not cleared yet
	bool							m_FreshResolved;		// WP-PPR1: _ssrResolved is not cleared yet
	bool							m_FreshDepth;			// _ssrDepth is not cleared yet
	bool							m_FreshTrace;			// _ssrTrace is not cleared yet
	bool							m_ColorSupported;		// R11G11B10 as an unordered access view
	int								m_ColorIdleFrames;
	int								m_DepthIdleFrames;

	// binding sets by their inputs; dropped whenever the images are made again
	static const int				MAX_SETS = 32;
	struct setKey_t
	{
		int					pass;
		nvrhi::ITexture*	source;
		int					sourceMip;
		nvrhi::ITexture*	dest;
		int					destMip;
	};
	nvrhi::BindingSetHandle			m_Sets[MAX_SETS];
	setKey_t						m_SetKeys[MAX_SETS];
	int								m_NumSets;
	int								m_NextSet;				// the slot a full table gives up next

	static const int				MAX_MULTI_SETS = 16;
	struct multiSetKey_t
	{
		int					uavCount;
		nvrhi::ITexture*	source;
		int					sourceMip;
		nvrhi::ITexture*	dest;
		int					baseDestMip;
	};
	nvrhi::BindingSetHandle			m_MultiSets[MAX_MULTI_SETS];
	multiSetKey_t					m_MultiSetKeys[MAX_MULTI_SETS];
	int								m_NumMultiSets;
	int								m_NextMultiSet;

	// the census
	nvrhi::BufferHandle				m_CensusBuffer;
	nvrhi::BufferHandle				m_CensusStaging;
	int								m_CensusFrame;			// the frame its counters were copied in, -1 none
	idStr							m_CensusFile;
	idList<const idMaterial*>		m_CensusMaterials;		// by slot, of the census being read
	idList<const idMaterial*>		m_CensusPending;		// by slot, of the census that was copied

	// the dump
	int								m_DumpFrame;
	idStr							m_DumpName;
	int								m_DumpView[4];
	struct dumpItem_t
	{
		nvrhi::StagingTextureHandle	staging;
		idStr						tag;
		int							width;
		int							height;
		int							bytesPerTexel;
		const char*					format;
	};
	idList<dumpItem_t>				m_DumpItems;

	// plain arrays: a static idStr would free its heap through Mem_Free after the engine's shutdown ( Neon's check )
	static bool						s_DumpArmed;
	static char						s_DumpName[SSR_REQUEST_NAME];
	static bool						s_CensusArmed;
	static char						s_CensusFile[SSR_REQUEST_NAME];
};

#endif // RENDERER_PASSES_SSRPASS_H_
