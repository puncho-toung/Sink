/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2016-2017 Dustin Land
Copyright (C) 2017-2023 Robert Beckebans
Copyright (C) 2022 Stephen Pridham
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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __RENDERER_BACKEND_H__
#define __RENDERER_BACKEND_H__

#include "RenderLog.h"

#include "Passes/CommonPasses.h"
#include "Passes/MipMapGenPass.h"
#include "Passes/TonemapPass.h"
// ---- TRACK G: the bloom of the main view; the member beside toneMapPass below ----
#include "Passes/BloomPass.h"
// ---- END TRACK G ----
#include "Passes/TemporalAntiAliasingPass.h"
#include "Passes/VolumetricFogPass.h"
#include "Passes/SupersamplePass.h"		// TRACK J ( WP-J32 )
#include "Passes/SsrPass.h"				// TRACK K ( WP-K4 )
#include "Passes/PprPass.h"				// WP-PPR0..2 ( Wave 3C )
#include "Passes/FrostPass.h"			// WP-J15 ( Wave 4C )
#include "Passes/AvboitPass.h"			// WP-R8 ( Wave 4D )
#include "Passes/FxVolumePass.h"		// WP-SPRITE-FX ( Stage 4 )
#include "Passes/FractalMaterialPass.h"	// GX6: procedural fractal material
#include "Passes/ClothPass.h"			// GX1: GPU XPBD cloth pass
#include "Passes/GtaoPass.h"			// GTAO ( 2026-12-03 )

#include "PipelineCache.h"
#include "PreSkinManager.h"

class PprPass;
class SsrRtPass;
class idRenderWorldLocal;

extern idCVar r_msaaDepthResolve;
extern idCVar r_msaaDepthResolveDebug;

struct tmu_t
{
	unsigned int	current2DMap;
	unsigned int	current2DArray;
	unsigned int	currentCubeMap;
};

const int MAX_MULTITEXTURE_UNITS = 14;

enum stencilFace_t
{
	STENCIL_FACE_FRONT,
	STENCIL_FACE_BACK,
	STENCIL_FACE_NUM
};

// which surfaces of an interaction chain RenderInteractions draws, by material sort ( X0, D83 )
enum interactionSort_t
{
	INTERACTION_SORT_ALL,			// every surface of the chain
	INTERACTION_SORT_BELOW_FAR,		// sort < SS_FAR: lit decals, which lie on opaque surfaces
	INTERACTION_SORT_FAR_AND_ABOVE	// sort >= SS_FAR: free-standing translucents ( glass ), drawn after the fog apply
};

struct gfxImpParms_t
{
	int		x;				// ignored in fullscreen
	int		y;				// ignored in fullscreen
	int		width;
	int		height;
	int		fullScreen;		// 0 = windowed, otherwise 1 based monitor number to go full screen on
	// -1 = borderless window for spanning multiple displays
	int		displayHz;
	int		multiSamples;
};

#define MAX_DEBUG_LINES		16384
#define MAX_DEBUG_TEXT		512
#define MAX_DEBUG_POLYGONS	8192

struct debugLine_t
{
	idVec4		rgb;
	idVec3		start;
	idVec3		end;
	bool		depthTest;
	int			lifeTime;
};

struct debugText_t
{
	idStr		text;
	idVec3		origin;
	float		scale;
	idVec4		color;
	idMat3		viewAxis;
	int			align;
	int			lifeTime;
	bool		depthTest;
};

struct debugPolygon_t
{
	idVec4		rgb;
	idWinding	winding;
	bool		depthTest;
	int			lifeTime;
};

void RB_SetMVP( const idRenderMatrix& mvp );
void RB_SetVertexColorParms( stageVertexColor_t svc );

// ---- TRACK F: the forward pass's free functions ----
// The three default light images of the forward layouts ( renderer/NVRHI/RenderBackend_NVRHI.cpp ): 0 = the
// projection image the two default light shaders share, 1 = the default point light's falloff, 2 = the default
// projected light's. The froxel fog's inject binds the same three ( VolumetricFogPass::CheckInjectSet ): one
// function for both passes, so that the fog and the walls cannot read different images
nvrhi::ITexture* R_ForwardDefaultLightImage( int which );
nvrhi::ITexture* R_ShadowCacheAtlasTexture();
// ---- END TRACK F ----

/*
===========================================================================

idRenderBackend

all state modified by the back end is separated from the front end state

===========================================================================
*/
struct ImDrawData;

class IRenderPass;
class ForwardShadingPass;

class idRenderBackend
{
	friend class Framebuffer;
	friend class fhImmediateMode;
	friend class BindingCache;

public:
	idRenderBackend();
	~idRenderBackend();

	void				Init();
	void				Shutdown();

	void				ExecuteBackEndCommands( const emptyCommand_t* cmds );
	void				StereoRenderExecuteBackEndCommands( const emptyCommand_t* const allCmds );
	void				GL_BlockingSwapBuffers();

	void				CheckCVars();

	void				ClearCaches( bool keepPipelines = false );
	void				WarmUpPipelines();
	static int			GetNumRenderPrograms();
	static idStr		GetRenderProgramId( int index );

	//puncho start - static index (2R R3.3): when a static set of the vertex cache grows, its buffer is replaced by a larger one. The
	// handles and offsets of the buffers bound last must not outlive the old buffer (idVertexCache::GrowStaticSet calls
	// this, with the back end idle). It is the reset every view starts with
	void				ClearGeometryBufferCache();
	//puncho end

	static void			ImGui_RenderDrawLists( ImDrawData* draw_data );

	bool				ResolveDrawSurfBuffers( const drawSurf_t* surf, nvrhi::IBuffer*& outVB, uint& outVOffset, nvrhi::IBuffer*& outIB, uint& outIOffset, nvrhi::Format& outIndexFormat ) const;
	bool				ResolveJointBufferHandle( vertCacheHandle_t jointHandle, nvrhi::IBuffer*& outBuffer, uint& outOffset ) const;
	bool				HasValidMotionHistory() const
	{
		return !viewHistoryCut && prevViewsValid;
	}
	void				DrawElementsWithCounters( const drawSurf_t* surf, bool shadowCounter = false );
	void				DrawElementsWithCountersInstanced( const drawSurf_t* surf, uint32_t baseInstance, uint32_t instanceCount, bool shadowCounter = false );
	void				ResetGraphicsStateCache();
	void				DropBindingSets();
	void				EraseBindingCacheReferencing( nvrhi::IResource* resource );
	void				InvalidateBoundImageSlot( int unit );
	bool				CurrentProgramIsBuiltInHeatHaze() const;

private:
	//puncho - callers test the flag captured by ExecuteBackEndCommands.
	void				MarkBackendPass( backendPass_t nextPass );
	void				DrawFlickerBox();

	void				GetCurrentBindingLayout( int bindingLayoutType );
	bool				CanFastUpdateMaterialSet1( int bindingLayoutType ) const;
	void				UpdateMaterialBindingSet1( int bindingLayoutType );
	void				ResizeImages();

	void				DrawViewInternal( const viewDef_t* viewDef, const int stereoEye );
	void				DrawView( const void* data, const int stereoEye );
	void				CopyRender( const void* data );

	void				BindVariableStageImage( const textureStage_t* texture, const float* shaderRegisters, nvrhi::ICommandList* commandList );
	void				PrepareStageTexturing( const shaderStage_t* pStage, const drawSurf_t* surf, int fogKind = -1, uint32 extraStageFlags = 0u, bool softActive = false, int softBlendRule = 0, int softDebugMode = 0 );	// V5e + WP-SFX1/WP-SFX2: centralized Set 4 upload
	void				FinishStageTexturing( const shaderStage_t* pStage, const drawSurf_t* surf );

	void				ResetViewportAndScissorToDefaultCamera( const viewDef_t* _viewDef );

	void				FillDepthBufferGeneric( const drawSurf_t* const* drawSurfs, int numDrawSurfs );
	void				FillDepthBufferFast( drawSurf_t** drawSurfs, int numDrawSurfs, bool reuseInstBatches = false );
	void				FillDepthAndGbufferMerged( drawSurf_t** drawSurfs, int numDrawSurfs );
	bool				GbufferOpaqueWillDraw( const drawSurf_t* surf, const idVec4& diffuseColor, const idVec4& specularColor );

	void				T_BlendLight( const drawSurf_t* drawSurfs, const viewLight_t* vLight );
	void				BlendLight( const drawSurf_t* drawSurfs, const drawSurf_t* drawSurfs2, const viewLight_t* vLight );
	void				T_BasicFog( const drawSurf_t* drawSurfs, const idPlane fogPlanes[ 4 ], const idRenderMatrix* inverseBaseLightProject );
	void				FogPass( const drawSurf_t* drawSurfs,  const drawSurf_t* drawSurfs2, const viewLight_t* vLight );
	void				FogAllLights();

	void				SetupInteractionStage( const shaderStage_t* surfaceStage, const float* surfaceRegs, const float lightColor[4],
			idVec4 matrix[2], float color[4] );

	enum refractFilter_t
	{
		REFRACT_FILTER_NONE = 0,		// draw all surfaces (default)
		REFRACT_FILTER_SKIP_ACTIVE,		// skip surfaces matching RB_IsActiveRefractSurface
		REFRACT_FILTER_ONLY_ACTIVE		// draw only surfaces matching RB_IsActiveRefractSurface
	};

	void				DrawInteractions( const viewDef_t* _viewDef );
	bool				DrawTranslucentInteractions( const viewDef_t* _viewDef, const int stereoEye = 0,
													 const refractFilter_t refractFilter = REFRACT_FILTER_NONE,
													 bool* skippedActiveRefractOut = NULL );
	//puncho start
	void				DrawInteractionsPass( const viewDef_t* _viewDef, bool emitterPass, Framebuffer* previousFramebuffer, bool useLightDepthBounds );
	//puncho end
	void				DrawSingleInteraction( drawInteraction_t* din, bool useFastPath, bool useIBL, bool setInteractionShader );
	void				SetupDualLayerParms( const drawInteraction_t* din, bool isDecalProj, const decalProjRuntime_t* rt, bool useSsr );
	enum drawShaderPassMode_t
	{
		DSP_ALL,				// stops at sort >= SS_POST_PROCESS && !currentRenderCopied
		DSP_PRE_FAR,			// stops at sort >= SS_FAR
		DSP_PRE_REFRACT,		// draws caller-bounded pre-refract slice skipping active MF_REFRACT surfaces
		DSP_REFRACT_REMAINDER	// draws only active MF_REFRACT surfaces within the given slice
	};

	int					DrawShaderPasses( const drawSurf_t* const* const drawSurfs, const int numDrawSurfs,
										  const float guiStereoScreenOffset, const int stereoEye,
										  const drawShaderPassMode_t mode = DSP_ALL,
										  bool* drewAnyOut = NULL, bool* skippedRefractNeedsPostOut = NULL );

	void				RenderInteractions( const drawSurf_t* surfList, const viewLight_t* vLight, int depthFunc, bool performStencilTest, bool useLightDepthBounds, const interactionSort_t sortFilter,
											const int stereoEye = 0, const refractFilter_t refractFilter = REFRACT_FILTER_NONE );
	// track F ( F7j ): RenderInteractions' lists of a light's lit surfaces, emptied per call, their memory kept
	idList< const drawSurf_t* >	interactionSurfaces;
	idList< const drawSurf_t* >	interactionComplexSurfaces;

	// RB
	void				AmbientPass( const drawSurf_t* const* drawSurfs, int numDrawSurfs, bool fillGbuffer,
									 const int stereoEye = 0, const refractFilter_t refractFilter = REFRACT_FILTER_NONE,
									 const bool openMainBlock = true, const bool mergeDepthWrite = false, const bool clearNormals = true );
	bool				IsComplementVertexBlend( const idMaterial* mat, const float* regs, const idVec4& diffuseColor, const idVec4& specularColor );
	void				SetGBufferInteractionState( const drawInteraction_t& din, bool gbufNormalFix, bool hasComplementBlend, int& gbufInteractionNum, bool mergeDepthWrite = false, bool dualLayerSurf = false );

	// ---- X0: renderer upgrade seams ----
	bool				ForwardPass( const drawSurf_t* const* drawSurfs, int numDrawSurfs, bool translucent,
									 const int stereoEye = 0, const refractFilter_t refractFilter = REFRACT_FILTER_NONE,
									 bool* skippedActiveRefractOut = NULL, const bool openMainBlock = true );
	// ---- END X0 ----

	void				SetupShadowMapMatrices( viewLight_t* vLight, int side, idRenderMatrix& lightProjectionRenderMatrix, idRenderMatrix& lightViewRenderMatrix );
	void				ShadowMapPassFast( const drawSurf_t* drawSurfs, viewLight_t* vLight, int side, bool atlas, const byte* casterBits = NULL, int casterMask = 0, int casterWant = 0, const struct shadowCacheOp_t* cacheOp = NULL, Framebuffer* cacheTarget = NULL, const struct shadowCacheToroidalRect_t* cachePiece = NULL );
	void				ShadowMapPassFastArray( const drawSurf_t* const* drawSurfs, int numDrawSurfs, viewLight_t* vLight, int side, bool atlas, const struct shadowCacheOp_t* cacheOp = NULL, Framebuffer* cacheTarget = NULL, const struct shadowCacheToroidalRect_t* cachePiece = NULL );
	void				DrawShadowOpaqueArray( const drawSurf_t* const* drawSurfs, int numDrawSurfs, viewLight_t* vLight, int side, const idRenderMatrix& lightProjectionRenderMatrix, const idRenderMatrix& lightViewRenderMatrix );
	void				ShadowMapPassPerforated( const drawSurf_t** drawSurfs, int numDrawSurfs, viewLight_t* vLight, int side, const idRenderMatrix& lightProjectionRenderMatrix, const idRenderMatrix& lightViewRenderMatrix );
	void				ShadowMapsForLightNoAtlas( const viewLight_t* vLight, Framebuffer* previousFramebuffer );

	void				ShadowAtlasPass( const viewDef_t* _viewDef );
	void				TransitionShadowCacheAtlasForSampling();

	void				DrawMotionVectors();
	void				TemporalAAPass( const viewDef_t* _viewDef );
	// ---- TRACK J ( WP-J32 ): a scaled view's shrink to its place in the window, after TAA; the window-size frame the
	// tonemap then reads, or NULL where the pass could not be made ----
	nvrhi::ITexture*	SupersampleShrink( const viewDef_t* _viewDef );
	// where the shrink could not run: the view's frame copied to its place in the window by a plain filtered blit, into
	// _currentRender ( at the window's size; the view's copies went to the scene's copy ), which the tonemap then reads
	nvrhi::ITexture*	SupersampleBlitDown( const viewDef_t* _viewDef );
	// ---- END TRACK J ----

	void				DrawGtao( const viewDef_t* _viewDef );		// GTAO ( 2026-12-03 ): the ambient occlusion r_useSSAO turns on
	bool				DrawGtaoMask( const viewDef_t* _viewDef );	// its exclusion mask; false where the view excludes nothing
	void				AoDumpView( const viewDef_t* _viewDef );	// aoDump: _ao0 to a file

	// Experimental feature
	void				MotionBlur();

	void				PostProcess( const void* data );
	void				CRTPostProcess();

private:
	bool				GL_StartFrame();
	void				GL_EndFrame();

public:
	uint64				GL_GetCurrentState() const;
	idVec2				GetCurrentPixelOffset( int frameIndex ) const;

	nvrhi::ICommandList* GL_GetCommandList() const
	{
		return commandList;
	}

private:
	uint64				GL_GetCurrentStateMinusStencil() const;
	void				GL_SetDefaultState();

	void				GL_State( uint64 stateBits, bool forceGlState = false );
//	void				GL_SeparateStencil( stencilFace_t face, uint64 stencilBits );

	void				GL_SelectTexture( int unit );
//	void				GL_BindTexture( idImage* image );

//	void				GL_CopyFrameBuffer( idImage* image, int x, int y, int imageWidth, int imageHeight );
//	void				GL_CopyDepthBuffer( idImage* image, int x, int y, int imageWidth, int imageHeight );

	// RB: HDR parm
	void				GL_Clear( bool color, bool depth, bool stencil, byte stencilValue, float r, float g, float b, float a, bool clearHDR = false, bool clearVR = false, const int stereoEye = 0 );

	void				GL_DepthBoundsTest( const float zmin, const float zmax );
	void				GL_PolygonOffset( float scale, float bias );

	void				GL_Scissor( int x /* left*/, int y /* bottom */, int w, int h );
	void				GL_Viewport( int x /* left */, int y /* bottom */, int w, int h );

	ID_INLINE void		GL_Scissor( const idScreenRect& rect )
	{
		GL_Scissor( rect.x1, rect.y1, rect.x2 - rect.x1 + 1, rect.y2 - rect.y1 + 1 );
	}
	ID_INLINE void		GL_Viewport( const idScreenRect& rect )
	{
		GL_Viewport( rect.x1, rect.y1, rect.x2 - rect.x1 + 1, rect.y2 - rect.y1 + 1 );
	}

	ID_INLINE void	GL_ViewportAndScissor( int x, int y, int w, int h )
	{
		GL_Viewport( x, y, w, h );
		GL_Scissor( x, y, w, h );
	}

	ID_INLINE void	GL_ViewportAndScissor( const idScreenRect& rect )
	{
		GL_Viewport( rect );
		GL_Scissor( rect );
	}

	void				GL_Color( float r, float g, float b, float a );
	ID_INLINE void		GL_Color( float r, float g, float b )
	{
		GL_Color( r, g, b, 1.0f );
	}

	ID_INLINE void		GL_Color( const idVec3& color )
	{
		GL_Color( color[0], color[1], color[2], 1.0f );
	}

	ID_INLINE void		GL_Color( const idVec4& color )
	{
		GL_Color( color[0], color[1], color[2], color[3] );
	}
	void				GL_ColorLinear( float r, float g, float b, float a );
	ID_INLINE void		GL_ColorLinear( const idVec4& color )
	{
		GL_ColorLinear( color[0], color[1], color[2], color[3] );
	}

//	void				GL_Color( float* color );

	void				SetBuffer( const void* data );

private:
	void				DBG_SimpleSurfaceSetup( const drawSurf_t* drawSurf );
	void				DBG_SimpleWorldSetup();
	void				DBG_PolygonClear();
	void				DBG_ShowDestinationAlpha();
	void				DBG_ScanStencilBuffer();
	void				DBG_CountStencilBuffer();
	void				DBG_ColorByStencilBuffer();
	void				DBG_ShowOverdraw();
	void				DBG_ShowIntensity();
	void				DBG_ShowDepth();
	void				DBG_ShowLightCount();
//	void				DBG_EnterWeaponDepthHack();
//	void				DBG_EnterModelDepthHack( float depth );
//	void				DBG_LeaveDepthHack();
	void				DBG_RenderDrawSurfListWithFunction( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowSilhouette();
	void				DBG_ShowTris( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowSurfaceInfo( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowViewEntitys( viewEntity_t* vModels );
	void				DBG_ShowTexturePolarity( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowUnsmoothedTangents( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowTangentSpace( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowVertexColor( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowNormals( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowTextureVectors( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowDominantTris( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowEdges( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_ShowLights();
	void				DBG_ShowLightGrid(); // RB
	void				DBG_ShowViewEnvprobes(); // RB
	void				DBG_ShowShadowMapLODs(); // RB
	void				DBG_ShowPortals();
	void				DBG_ShowDebugText();
	void				DBG_ShowDebugLines();
	void				DBG_ShowDebugPolygons();
	void				DBG_ShowCenterOfProjection();
	void				DBG_ShowLines();
	void				DBG_TestGamma();
	void				DBG_TestGammaBias();
	void				DBG_TestImage();
	void				DBG_ShowShadowMaps(); // RB
	void				DBG_ShowTrace( drawSurf_t** drawSurfs, int numDrawSurfs );
	void				DBG_RenderDebugTools( drawSurf_t** drawSurfs, int numDrawSurfs );

public:
	backEndCounters_t	pc;
	int					shadowAtlasFailedHighWater;
	// ---- TRACK J ( WP-J17 ): the count the last main view drew with and whether its colour was seeded ( msaaInfo ); and
	// msaaActive, true from a multisampled main view's prepass to its colour resolve: the passes between draw into the
	// multisampled targets ( the G-buffer's, the stage loop's glow framebuffer and the fog's sky mask pick theirs by it ) ----
	int					msaaLastSamples;
	bool				msaaLastSeeded;
	bool				msaaLastDepthResolved;
	bool				msaaActive;
	// ---- END TRACK J ----

	// surfaces used for code-based drawing
	drawSurf_t			unitSquareSurface;
	drawSurf_t			zeroOneCubeSurface;
	drawSurf_t			zeroOneSphereSurface; // RB
	drawSurf_t			testImageSurface;

	float				slopeScaleBias;
	float				depthBias;

private:
	//puncho - recording-thread state, no timer or counter access at disabled marks.
	uint64				passStartMicroSec;
	int					passStartDraws;
	backendPass_t		currentPass;
	bool				concurrencyStats;
	int					skinProfileMode;		// WP-U0: r_skinProfile latched once per frame at the swap; main/backend thread only

	void				SkinProfileBeginBackendFrame();
	void				SkinProfileEndBackendFrame();
	void				SkinProfilePublishCompletedFrame();
	void				SkinProfileRecordDraw( const drawSurf_t* surf, bool preSkinned );
	void				SkinProfileRecordBindSkinnedCreated();
	void				SkinProfileRecordDepthMsaa( uint32 cpuMicroSec, uint32 draws );

	uint64				glStateBits;			// for all render APIs

	const viewDef_t* 	viewDef;

	const viewEntity_t*	currentSpace;			// for detecting when a matrix must change
	idScreenRect		currentScissor;			// for scissor clipping, local inside renderView viewport

	bool				currentRenderCopied;	// true if any material has already referenced _currentRender

	idRenderMatrix		prevMVP[2];				// world MVP from previous frame for motion blur
	idRenderMatrix		prevJitteredMVP[2];		// previous frame jittered MVP for GTAO temporal reprojection
	idVec2				prevJitterShiftPx[2];	// previous frame TAA subpixel shift (-0.5*vw*P8, +0.5*vh*P9)
	idVec3d				prevRenderOrigin[2];	// the render origin prevMVP is relative to, per eye like prevMVP
	bool				prevViewsValid;

	// RB begin
	// TODO remove
	float				hdrTime;

	// quad-tree for managing tiles within tiled shadow map
	TileMap				tileMap;

private:
	idScreenRect					stateViewport;
	idScreenRect					stateScissor;

	idScreenRect					currentViewport;
	nvrhi::BufferHandle				currentVertexBuffer;
	uint							currentVertexOffset;
	nvrhi::BufferHandle				currentIndexBuffer;
	uint							currentIndexOffset;
	nvrhi::Format					currentIndexFormat;
	nvrhi::BindingLayoutHandle		currentBindingLayout;
	nvrhi::IBuffer*					currentJointBuffer;
	uint							currentJointOffset;
	nvrhi::GraphicsPipelineHandle	currentPipeline;
	PipelineKey						lastPipelineKey;
	bool							lastPipelineKeyValid;

	idStaticList<nvrhi::BindingSetHandle, nvrhi::c_MaxBindingLayouts> currentBindingSets;
	idStaticList<idStaticList<nvrhi::BindingSetDesc, nvrhi::c_MaxBindingLayouts>, NUM_BINDING_LAYOUTS> pendingBindingSetDescs;

	//puncho - stack (2R R4.3): FillDepthBufferFast and ShadowMapPassFast each set aside one pointer for every surface
	// they are given and draw the perforated ones last. The array is this list; it was an _alloca on the main thread's
	// stack. Num() is the list's capacity: it grows by doubling and never shrinks. The two passes never run inside each
	// other, and each has used the array before it returns
	idList<const drawSurf_t*, TAG_RENDER>	perforatedScratch;
	idList<const drawSurf_t*, TAG_RENDER>	gbufOpaqueScratch;
	idList<const drawSurf_t*, TAG_RENDER>	nonGbufOpaqueScratch;
	idList<const drawSurf_t*, TAG_RENDER>	nonGbufPerforatedScratch;

	Framebuffer*					currentFrameBuffer;
	Framebuffer*					lastFrameBuffer;
	nvrhi::CommandListHandle		commandList;
	CommonRenderPasses				commonPasses;
	// ---- GTAO ( 2026-12-03 ): Passes/GtaoPass.h. GL_StartFrame makes the pass while ambient occlusion is on ( r_useSSAO ),
	// ClearCaches deletes it; the pass prints its own images ( gtaoImages ), so it is a friend ----
	GtaoPass*						gtaoPass;
	friend class GtaoPass;
	nvrhi::StagingTextureHandle		aoDumpStaging;			// aoDump: _ao0 as copied, read three frames later
	int								aoDumpFrame;			// the frame it was copied in, -1 none
	int								aoDumpSize[2];
	bool							aoDumpIsRGBA8;			// WP-R6: extract .a when dumping RGBA8_UNORM bent-normal _ao0
	bool							gtaoBentNormalForView;	// WP-R6: true when _ao0 holds valid bent normals for the active view
	bool							aoImageIsRgba8ForView;	// WP-R6: cached _ao0 RGBA8_UNORM format check latched per view
	// ---- GTAO end ----
	// ---- WP-DEC1 ( Wave 3A / H5 ): lazy scratch copy for roughness read-modify-write decal stamps ----
	nvrhi::TextureHandle			decalNormalsScratch;
	// ---- END WP-DEC1 ----
	// ---- WP-R7 ( Wave 3B ): 32x32x8 RG16F 3D cone EnvBRDF LUT bound at t25 ----
	nvrhi::TextureHandle			brdfConeLut;
	bool							brdfConeLutTried;
	void							EnsureBrdfConeLut();
	// ---- END WP-R7 ----
	// ---- X0: renderer upgrade seams ----
	VolumetricFogPass*				volumetricFogPass;		// created by track V; X0 only nulls and guards it
	nvrhi::BufferHandle				froxelFogParms;			// volatile, sizeof( froxelFogParms_t ); zeroed at the start of every 3D view
	nvrhi::TextureHandle			froxelDummyVolume;		// the 1x1x1 "no fog" volume; owned here for the backend's lifetime
	nvrhi::TextureHandle			froxelVolume;			// the volume the fog set binds: the dummy until track V swaps in its own at a pass boundary
	// WP-J21: the fog's glow. Set by the fog's apply where its Render ran the glow forms in this view, false again at the
	// start of every 3D view; the bloom's level-1 pass reads froxelNoGlowVolume beside froxelVolume
	bool							froxelGlowView;
	nvrhi::ITexture*				froxelNoGlowVolume;
	// ResetGraphicsStateCache() after the swap, because a binding set is re-patched only when GetCurrentBindingLayout runs again
	bool							viewHistoryCut;			// H10: this main view's camera cut, decided once at the start of its draw
	// ---- END X0 ----
	// ---- TRACK J ( WP-J32 ): supersampling. The shrink pass lives while the images are at a render size above the window's
	// ( GL_StartFrame makes it, ClearCaches deletes it with every resize ). After a scaled view's shrink the bloom reads the
	// shrink's window-size glow mask and depth, and a second fog parms buffer the fog's apply wrote for the view's place
	// in the window, in place of the scene's ( BloomPass.cpp's BloomMaskTexture and the two beside it ); all are cleared
	// at the start of every view. BloomPass and VolumetricFogPass, which read and write them, are friends of the class ----
	SupersampleShrinkPass*			supersamplePass;
	bool							ssBloomView;			// this view's bloom runs on the shrink's images
	nvrhi::ITexture*				ssBloomMask;
	nvrhi::ITexture*				ssBloomDepth;			// NULL where the shrink wrote no depth
	nvrhi::BufferHandle				froxelFogParmsWindow;	// volatile, made at the first scaled view with fog
	bool							froxelFogParmsWindowWritten;	// the fog's apply wrote it in this view
	bool							taaResolvedThisView;	// TemporalAAPass resolved this view into _taaResolved
	// ---- TRACK K ( WP-K4 ): what the reflections' trace reads ( Passes/SsrPass.h ). The pass lives as the shrink's does
	// ( GL_StartFrame makes it, ClearCaches deletes it ); ssrView is this view's decision ( r_ssr, the main view, a tagged
	// surface in it ), ssrCensusView a view an ssrCensus took, ssrRoughSurf the G-buffer draw in hand takes the ROUGHNESS
	// program. All three are set at the start of every view and are false in every view that is not the main view ----
	SsrPass*						ssrPass;
	SsrRtPass*						ssrRtPass;
	friend class SsrRtPass;
	bool							ssrRtDebugOverlay;
	bool							ssrView;
	bool							ssrCensusView;
	bool							ssrRoughSurf;
	bool							ssrChainView;			// WP-K6: ssrView, or a view whose blood stage reads the chain ( the pyramid and the chain, no trace )
	bool							ssrWantColorChain;		// true when _ssrColor is actually read by SSR, PPR, RT screen bounce, blood, or dump
	nvrhi::ITexture*				ssrBloodChain;			// WP-K6: the chain the blood stage in hand binds at t1 ( PrepareStageTexturing ), else NULL
	nvrhi::ITexture*				ssrBloodChainLast;		// WP-K6: the t1 the last blood draw named; a change forces the sets to be built again
	// Wave 4 (H8a): per-view cached blood SSR matrices/parms (cleared on DrawViewInternal entry)
	const viewDef_t*				bloodViewCached;
	bool							bloodPrevClipComputed;
	bool							bloodPrevClipIsPreTrans;
	idVec4							bloodProbeMins;
	idVec4							bloodProbeMaxs;
	idVec4							bloodProbeCenter;
	idVec4							bloodBlendsParms;
	idVec4							bloodSsrParms;
	idRenderMatrix					bloodViewMatrix;
	idRenderMatrix					bloodScreenSpace;
	idRenderMatrix					bloodPrevClipFromView;
	idVec4							bloodChainParms;
	int								ssrFrameIndex;			// the back end's count of main views that ran the pass's frame logic
	int								ssrLastMainTrFrame;		// WP-RR2: prevents stereo eye 2 from double-incrementing ssrFrameIndex in the same tr.frameCount
	void							SsrViewBegin( const viewDef_t* _viewDef, bool is3D );
	void							SsrViewEnd( const viewDef_t* _viewDef );
	bool							SsrUsesPlanarRays( const viewDef_t* _viewDef ) const;
	bool							SsrUsesAllRays( const viewDef_t* _viewDef ) const;
	bool							SsrWantsWholeColorChain( const viewDef_t* _viewDef ) const;
	nvrhi::ITexture*				SsrFrameTexture( const viewDef_t* _viewDef ) const;
	void							CaptureReflectionHistory( const viewDef_t* _viewDef, bool capturePpr, bool captureSsr, bool unfogged, bool cacheForRefract );
	// ---- TRACK K end ----
	// ---- TRACK K ( WP-K5 ): the trace and the resolve after the G-buffer of a view that traces ( or the resolved image cleared
	// where the chain is not last frame's ); DrawSingleInteraction then binds a tagged opaque draw's SSR twin ----
	void							SsrTraceView( const viewDef_t* _viewDef );
	// ---- TRACK K end ----
	// ---- WP-PPR0..2 ( Wave 3C ): pixel-projected planar reflections ( Passes/PprPass.h ) ----
	PprPass*						pprPass;
	friend class PprPass;
	bool							pprOpaqueView;			// WP-PPR1: main view has >= 1 planar opaque MF_PPR plane
	bool							pprWantPrevColor;		// true when _pprPrevColor may be read by PprTraceOpaque
	int								pprFallbackWantPrevFrames;	// WP-RR2: sticky frames to capture _pprPrevColor after pprRaysView && !rtRan
	bool							pprTranslucentView;		// WP-PPR2: main view has >= 1 planar translucent MF_PPR plane
	bool							pprTranslucentReady;	// WP-PPR2: CaptureSceneColorForRefractPpr + ExecuteTranslucent succeeded
	nvrhi::ITexture*				pprCapturedSceneColor;	// H3: shared scene-color capture for translucent PPR & future refraction
	nvrhi::ITexture*				CaptureSceneColorForRefractPpr( const viewDef_t* _viewDef );
	bool							PprTraceOpaque( const viewDef_t* _viewDef, bool rtFallbackAllowed = true );
	void							PprTraceTranslucent( const viewDef_t* _viewDef );
	// ---- END WP-PPR0..2 ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ): unified refractive / frosted glass, liquids, hero planar mirror ----
	FrostPass*						frostPass;
	friend class FrostPass;
	nvrhi::ITexture*				refractSceneTex;
	nvrhi::ITexture*				refractFrostTex;
	bool							refractPassDrew;
	bool							glassSavedViewParmsValid;
	float							glassSavedProjMatrixW[4];
	float							glassSavedPsxDistortions[4];
	float							glassSavedShading[4];
	float							glassSavedShadingTune[4];
	bool							heroMirrorUsedThisFrame;	// WP-J25: _mirrorRender0 captured or sampled this frame
	int								heroMirrorIdleFrames;		// WP-J25: consecutive frames without _mirrorRender0 use before purge
	bool							DrawRefractPass( const drawSurf_t* const* drawSurfs, int numDrawSurfs, const int stereoEye, const idVec2& frostMinUV, const idVec2& frostMaxUV, const idVec2& frostMip0InvSize, const idVec2& frostUvScale );
	void							RestoreGlassSavedViewParms();
	void							SetupGlassPbrViewParms( const viewDef_t* viewDef, const idVec2& frostMinUV, const idVec2& frostMaxUV, const idVec2& frostMip0InvSize, const idVec2& frostUvScale, bool& outListsActive, bool& outSsrActive, bool& outProbesActive );
	void							DrawGlassPbrSurface( const drawSurf_t* surf, const int stereoEye, bool noSceneCopy, bool listsActive, bool ssrActive, bool probesActive );
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-R8 ( Wave 4D ): scoped monochrome particleQuads AVBOIT ----
	AvboitPass*						avboitPass;
	friend class AvboitPass;
	bool							avboitRanThisView;
	bool							avboitDistortionValid;
	bool							hiZValidThisView;
	idVec4							avboitDistortionParms;
	// ---- END WP-R8 ----
	// ---- WP-SPRITE-FX ( Stage 4 ): placeable 3D FX volumes & post-Forward+ distortion pass ----
	FxVolumePass*					fxVolumePass;
	friend class FxVolumePass;
	void							DrawFxVolumePass( const viewDef_t* _viewDef, bool hiZBuiltThisView, bool fxSoftDepthValid );
	// ---- END WP-SPRITE-FX ----
	// ---- GX6: 5-mip GPU fractal material pass ----
	FractalMaterialPass*			fractalMaterialPass;
	// ---- END GX6 ----
	// ---- GX1: GPU XPBD cloth simulation pass ----
	ClothPass*						clothPass;
	// ---- END GX1 ----
	// ---- TRACK K ( review K-b, stage 2, 4 ): a portal sky was captured into its own picture in this frame ( CopyRender;
	// cleared at the frame's start ), the picture holds a capture of this map ( portalSkyValid: cleared at a map load whose
	// frame captured none ), and the stage being bound belongs to a material of sort portalSky: its _currentRender is that
	// picture, the last capture where the game drew no sky view this frame, black before the map's first ( SetCurrentImage ) ----
	bool							portalSkyCaptured;
	bool							portalSkyValid;
	bool							portalSkyStage;
	// ---- TRACK K end ----
	// a scaled view copied the screen into the scene's copy ( globalFramebuffers.sceneCopyImage ): until the view's end
	// _currentRender binds that ( SetCurrentImage ). Cleared at the start and the end of every view ( DrawView )
	bool							ssSceneCopyBound;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J17 ): MSAA ( DrawViewInternal ). The resolves' shaders are found at their first use; their pipelines are
	// made for the framebuffers they draw into and released by ClearCaches with them. Indexed by the count ( 0: 2, 1: 4, 2: 8 )
	// and, for the colour, the glow mask's output; the copy is the reflection stages' screen copy ( MsaaCopyColor ) ----
	bool							msaaShadersFound;
	nvrhi::ShaderHandle				msaaResolveVS;
	nvrhi::ShaderHandle				msaaResolvePS[3][2];
	nvrhi::ShaderHandle				msaaCopyPS[3][2];			// [count][r_msaaCopy: 0 sample 0, 1 the plain mean]
	nvrhi::ShaderHandle				msaaDepthResolvePS[3];		// Track B.1a: [count]
	nvrhi::BindingLayoutHandle		msaaResolveLayout;
	nvrhi::BindingLayoutHandle		msaaDepthResolveLayout;
	nvrhi::GraphicsPipelineHandle	msaaResolvePipeline[3][2];
	nvrhi::GraphicsPipelineHandle	msaaCopyPipeline[3][2];
	nvrhi::GraphicsPipelineHandle	msaaDepthResolvePipeline[3];
	int								ssrColorPrebuiltMips;			// Wave 5B (M6): mips already written into _ssrColor this view (0 or 4)
	bool							ssrColorCapturedPreTrans;		// pre-translucent _ssrColor captured after VolumetricFogPass::Apply
	bool							pprPrevCapturedPreTrans;		// pre-translucent _pprPrevColor captured after VolumetricFogPass::Apply
	bool							froxelFogAppliedThisView;		// VolumetricFogPass::Apply fogged this view's scene color target
	// a pipeline the device would not make is not asked for again until the caches are cleared ( a resize, a count change,
	// reloadShaders ), and its plain resolve's line is printed once for each such failure ( the Fable review of phase B, 7 )
	bool							msaaResolvePipelineFailed[3][2];
	bool							msaaCopyPipelineFailed[3][2];
	bool							msaaDepthResolvePipelineFailed[3];
	Framebuffer*					msaaCopyTarget;				// the framebuffer msaaCopyPipeline was made for
	Framebuffer*					msaaDepthResolveTarget;		// the framebuffer msaaDepthResolvePipeline was made for
	// GLS_COLORMASK | GLS_ALPHAMASK while a multisampled main view's single-sampled prepass draws ( it is kept for its depth
	// alone: the colour resolve overwrites the view's _currentRenderHDR before anything reads it ), else 0; the depth fill's
	// draws take it into their state ( FillDepthBufferFast, FillDepthBufferGeneric )
	uint64							depthFillMask;
	bool							msaaDepthOnlyEligible;
	bool							hdrDepthOnlyEligible;
	bool							swapchainNeedsBlit;
	// an in-place subview ( a mirror or portal of sort SS_SUBVIEW ) drew its picture into _currentRenderHDR since the last
	// main view: the next multisampled main view seeds its colour from it, inside msaaSubviewRect ( window pixels, the union
	// of the subviews' scissors )
	bool							msaaSubviewDrew;
	idScreenRect					msaaSubviewRect;
	bool							MsaaView( const viewDef_t* _viewDef ) const;
	bool							MsaaFindShaders();
	void							MsaaClearCaches();
	void							MsaaCopyColor( const viewDef_t* _viewDef, Framebuffer* target );
	void							MsaaResolveColor( const viewDef_t* _viewDef );
	bool							MsaaResolveDepth( const viewDef_t* _viewDef );
	bool							CanFuseSsrColor( nvrhi::ITexture* frame, const viewDef_t* _viewDef ) const;
	void							BuildHierarchicalDepth();
	bool							MotionVectorsWanted() const;
	void							DrawMotionVectorMask();
	// ---- END TRACK J ----
	// ---- Track A.5 / WP-SK2: per-object motion vectors (0: rigid, 1: skinned, 2: cloth dual-stream, 3: pre-skinned curr + VS-skinned prev; lazily created per mode x cull) ----
	static const int				OBJ_MV_NUM_MODES = 4;
	static const int				OBJ_MV_MAX_SKINNED_BINDING_SETS = 16;
	struct objMvSkinnedBinding_t
	{
		nvrhi::IBuffer*				currBuffer;
		nvrhi::IBuffer*				prevBuffer;
		nvrhi::BindingSetHandle		bindingSet;
	};
	bool							objMvSharedTried;
	bool							objMvSharedFailed;
	nvrhi::ShaderHandle				objMvPS;
	nvrhi::BufferHandle				objMvCB;
	bool							objMvModeTried[OBJ_MV_NUM_MODES];
	bool							objMvModeFailed[OBJ_MV_NUM_MODES];
	nvrhi::ShaderHandle				objMvVS[OBJ_MV_NUM_MODES];
	nvrhi::InputLayoutHandle		objMvInputLayout[OBJ_MV_NUM_MODES];
	nvrhi::BindingLayoutHandle		objMvSimpleLayout;
	nvrhi::BindingSetHandle			objMvSimpleBindingSet;
	nvrhi::BindingLayoutHandle		objMvSkinnedLayout;
	objMvSkinnedBinding_t			objMvSkinnedBindings[OBJ_MV_MAX_SKINNED_BINDING_SETS];
	int								objMvNumSkinnedBindings;
	int								objMvSkinnedNextEvict;
	nvrhi::GraphicsPipelineHandle	objMvPipelines[OBJ_MV_NUM_MODES][3];	// [mode][cullIdx: 0=front, 1=back, 2=two-sided]
	bool							objMvPipelineFailed[OBJ_MV_NUM_MODES][3];
	Framebuffer*					objMvPipelineTarget;
	void							ObjMvClearCaches();
	bool							ObjMvEnsureShared();
	bool							ObjMvEnsureMode( int mode );
	nvrhi::IBindingSet*				ObjMvGetSkinnedBindingSet( nvrhi::IBuffer* currJointBuf, nvrhi::IBuffer* prevJointBuf );
	nvrhi::IGraphicsPipeline*		ObjMvGetPipeline( int mode, int cullIdx, Framebuffer* target );
	void							DrawObjectMotionVectors();
	// ---- END Track A.5 ----
	// ---- TRACK S: shadow cache members ----
	nvrhi::ShaderHandle				shadowCacheCopyVS;
	nvrhi::ShaderHandle				shadowCacheCopyPS;
	nvrhi::BindingLayoutHandle		shadowCacheCopyLayout;
	nvrhi::GraphicsPipelineHandle	shadowCacheCopyPipeline[2];		// by the kind of target: 0 the per-frame atlas, 1 a cache image; the two kinds differ only in the framebuffer they were made for
	nvrhi::FramebufferInfo			shadowCacheCopyPipelineInfo[2];	// what each pipeline was made for
	nvrhi::TextureHandle			shadowCacheCopySource;			// S3b: the source image of the last copy draw, and its binding set, kept while the source stays the same
	nvrhi::BindingSetHandle			shadowCacheCopyBindingSet;
	// ---- Wave 4e: batched instanced shadow-cache copy & dedicated depth-only clear ----
	nvrhi::ShaderHandle				shadowCacheCopyInstVS;
	nvrhi::ShaderHandle				shadowCacheCopyInstPS;
	nvrhi::BindingLayoutHandle		shadowCacheCopyInstLayout;
	nvrhi::GraphicsPipelineHandle	shadowCacheCopyInstPipeline;
	nvrhi::FramebufferInfo			shadowCacheCopyInstPipelineInfo;
	nvrhi::BufferHandle				shadowCacheCopyInstanceBuffer;
	int								shadowCacheCopyInstanceCapacity;
	nvrhi::ShaderHandle				shadowCacheClearVS;
	nvrhi::GraphicsPipelineHandle	shadowCacheClearPipeline;
	nvrhi::FramebufferInfo			shadowCacheClearPipelineInfo;
	int								shadowCacheTargetSerial;		// in the names of the cache's framebuffers, so a stale one is never found again
	// S3a: the serial of the static map last drawn at each place of the cache images ( R_ShadowCacheSlot ),
	// 0 = none; only the backend writes it ( D74 )
	unsigned int					shadowCacheBuilt[4096 + 5];
	// S5: r_shadowCacheDebug's marks: the places of the cache images this backend drew into ( ShadowCacheDrawStaticMaps ), in
	// the image's own texels, kept for the panels' fading; written only while the cvar is on
	struct shadowCacheMark_t
	{
		int		frame;		// shadowCacheDebugFrame when it was drawn
		short	target;		// -1 the cache atlas, 0..4 a cascade map
		short	kind;		// what drew it ( shadowCacheDebugKind_t in ShadowCache.cpp )
		short	x0;
		short	y0;
		short	x1;
		short	y1;
	};
	static const int				SHADOWCACHE_NUM_MARKS = 2048;	// a power of two: a sun that scrolls makes about 32 marks a view
	shadowCacheMark_t				shadowCacheMarks[SHADOWCACHE_NUM_MARKS];
	unsigned int					shadowCacheNumMarks;			// marks ever made: mark n is at index n & ( SHADOWCACHE_NUM_MARKS - 1 )
	int								shadowCacheDebugFrame;			// main views r_shadowCacheDebug drew, the marks' clock
	bool							shadowCacheDebugWasOn;			// r_shadowCacheDebug was on at the last static maps' pass
public:
	// S3a: the frontend reads these ( R_ShadowCachePublish takes the miss count, the ring of missed serials and, S4,
	// the count of heals ); the rest of the cache stays the backend's
	unsigned int					shadowCacheMisses;				// S3a: copies that found no map, or another one, where the frontend expected one; R_ShadowCachePublish hands the count to the frontend
	unsigned int					shadowCacheHeals;				// S4: scrolls drawn as a whole window because the build they expected was not in the map; R_ShadowCachePublish hands the count to the frontend's log
	unsigned int					shadowCacheMissed[128];			// S3a: the serials of the last 128 missed copies: miss n is at index n & 127 ( a point light that misses takes six ); the frontend's copy is checked against this width by a static_assert in ShadowCache.cpp
	void							ShadowCacheDebugDraw();			// S5: r_shadowCacheDebug's panels, drawn with the debug tools ( R_ShadowCacheDebugTools calls it )
	nvrhi::ITexture*				GetShadowCacheAtlasViewTexture() const
	{
		return shadowCacheAtlasViewTex;
	}
private:
	bool							shadowCacheDirectSampleView;
	nvrhi::ITexture*				shadowCacheAtlasViewTex;
	nvrhi::ITexture*				shadowAtlasClearedTex;
	// WP-RR6 (R-15b): persistent single-walk per-rect caster buckets for ShadowCacheDrawStaticMaps (6 == SHADOWCACHE_MAX_RECTS)
	idList<const drawSurf_t*, TAG_RENDER>	shadowRectBuckets[6];
	idList<const drawSurf_t*, TAG_RENDER>	shadowAddBucket;

	bool				ShadowCacheCopyDraw( nvrhi::IFramebuffer* target, int targetKind, nvrhi::ITexture* source, const struct shadowCacheCopyConstants_t& constants, const struct shadowCacheRect_t* clearRect = NULL );
	void				ShadowCacheUploadCopyInstances( const struct shadowCacheCopyConstants_t* instances, int count );
	void				ShadowCacheCopyInstancedDraw( nvrhi::IFramebuffer* target, int atlasSize, nvrhi::ITexture* source, uint32 baseInstance, uint32 instanceCount );
	bool				ShadowCacheClearDraw( nvrhi::IFramebuffer* target, int x0, int x1, int y0, int y1 );
	Framebuffer*		ShadowCacheTarget( int which, bool* recreated );		// which: -1 the cache atlas, 0..4 a cascade map
	void				ShadowCacheDrawStaticMaps();
	void				ShadowCacheClearCaches();
	void				ShadowCacheWarmUpPipelines();
	// ---- END TRACK S ----
	// ---- TRACK F: light lists ----
	void							R_BuildShadowRows( const viewDef_t* viewDef );
	void							DBG_LightLists();		// track F's debug overlay, called from DBG_RenderDebugTools
	nvrhi::BufferHandle				recordLightsBuffer;		// declared by X0, created by F1 ( D69 )
	nvrhi::BufferHandle				shadowRowsBuffer;
	nvrhi::BufferHandle				lightPoolBuffer;
	nvrhi::BufferHandle				zBinsBuffer;
	nvrhi::BufferHandle				tileBitsBuffer;
	nvrhi::BufferHandle				vanishedPrevBuffer;
	void							LightListCreateBuffers( int tileBitWords, int poolWords );	// F1: creates what is missing, and the tile bits again when a view needs more words; the pool too //puncho - R5 join
	void							LightListReleaseBuffers();					// F1: with ClearCaches
	int								lightListTileBitsWords;						// F1: the uint32 words tileBitsBuffer holds; valid while the buffer exists
	int								lightListPoolWords;							//puncho - R5 join: the uint32 words lightPoolBuffer holds; valid while the buffer exists
	nvrhi::ShaderHandle				lightListHeatmapVS;							// F1: the heatmap pass ( r_showLightLists 1 ), made at first use
	nvrhi::ShaderHandle				lightListHeatmapPS;
	nvrhi::BindingLayoutHandle		lightListHeatmapLayout;
	nvrhi::GraphicsPipelineHandle	lightListHeatmapPipeline;
	nvrhi::FramebufferHandle		lightListHeatmapTarget;						// the colour attachment of the view's framebuffer alone
	nvrhi::ITexture*				lightListHeatmapColor;						// the texture that target was made for; valid while the target exists
	void							LightDiffPass( const drawSurf_t* const* drawSurfs, int numDrawSurfs );	// F2: the difference view ( r_showLightDiff 2 ), after DrawInteractions
	bool							lightDiffPassA;								// F2: true while LightDiffPass draws the forward picture: the loop lights and the legacy pass leaves the twins out
	bool							forwardTranslucent;							// F4: true while ForwardPass( translucent ) draws the listed glass through AmbientPass's loop
	bool							lightDiffHasReadout;						// F2: a reduced picture of the present size has been read
	nvrhi::TextureHandle			lightDiffImageA;							// the forward picture of the view's lit passes
	nvrhi::TextureHandle			lightDiffImageB;							// the legacy picture
	nvrhi::TextureHandle			lightDiffReduced;							// per block of 16 x 16 pixels: the sum and the maximum of their difference
	nvrhi::FramebufferHandle		lightDiffReducedTarget;
	nvrhi::FramebufferHandle		lightDiffShowTarget;						// the colour attachment of the view's framebuffer alone
	nvrhi::ITexture*				lightDiffShowColor;							// the texture that target was made for; valid while the target exists
	nvrhi::StagingTextureHandle		lightDiffStaging[3];						// a ring: a reduced picture is read two frames after it was drawn ( D79 )
	int								lightDiffStagingFrame[3];					// lightDiffFrame when the slot was written; -1 = never
	int								lightDiffFrame;								// counts the passes
	int								lightDiffViewFrame;							// lightListView_t::viewFrame of the last pass; a gap empties the ring
	float							lightDiffMean;								// the last read-out: the mean and the maximum of the difference, the legacy picture's mean
	float							lightDiffMax;
	float							lightDiffLegacyMean;
	nvrhi::ShaderHandle				lightDiffVS;
	nvrhi::ShaderHandle				lightDiffPS;
	nvrhi::BindingLayoutHandle		lightDiffLayout;
	nvrhi::GraphicsPipelineHandle	lightDiffShowPipeline;
	nvrhi::GraphicsPipelineHandle	lightDiffReducePipeline;
	// ---- END TRACK F ----
	// ---- TRACK V: volumetric fog members ----
	// the pass writes froxelFogParms and swaps froxelVolume at its apply ( D27, D66 ), puts the dummy back and clears
	// bindingCache where its volume dies, and draws its sky mask through the backend's draw path
	friend class VolumetricFogPass;
	friend class SsrPass;		// TRACK K ( WP-K5 ): clears bindingCache where _ssrResolved, which the SSR twins' sets name, dies
	friend class LightFroxelPass;	// TRACK L ( WP-L1 ): per-light media shadow volume atlas pass
	// V5: true from the fog view's apply ( which wrote froxelFogParms ) to the end of its translucent shader passes;
	// while it is true the translucent draws bind the fog twins ( D35, D66, B22 ). Every view starts false
	bool							froxelFogTranslucent;
	// V5: the fog view's apply ran with fog lights its inject took ( D21 ): its FogAllLights leaves them to the froxel fog
	bool							froxelFogLightsTaken;
	// ---- END TRACK V ----
	// ---- TRACK L ( WP-L1 ): Light Froxel Media Shadow Volumes ----
	class LightFroxelPass*			lightFroxelPass;
	nvrhi::BufferHandle				lightFroxelDummyRows;
	nvrhi::TextureHandle			lightFroxelDummyAtlas;
	nvrhi::IBuffer*					lightFroxelRows;
	nvrhi::ITexture*				lightFroxelAtlas;
	int								currentInteractionLightFroxelRow;
	idVec4							baseInteractionLfParms;
	bool							interactionLfParmsModified;
	idVec4							fastPathSpecMod;
	// ---- END TRACK L ----
	// ---- WP-RR11: Decoupled sparse world-space splat atlas dummy stand-ins & active view bindings ----
	nvrhi::TextureHandle			worldSplatDummyAtlas;
	nvrhi::BufferHandle				worldSplatDummyTable;
	nvrhi::ITexture*				worldSplatAtlasTex;
	nvrhi::IBuffer*					worldSplatTileTableBuf;
	bool							worldSplatActiveView;
	// ---- END WP-RR11 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): Kulla-Conty SSS profile table (64 B x 64 max, lazy, 0 B idle) ----
	static const int				MAX_SSS_PROFILES = 64;
	nvrhi::BufferHandle				sssProfilesBuffer;
	nvrhi::BufferHandle				sssDummyBuffer;
	idStaticList<const idMaterial*, 64> sssViewMaterials;
	nvrhi::IBuffer*					GetSssProfileBuffer();
	void							RB_UploadSssProfiles( const viewDef_t* viewDef );
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-RR10 ( RR-D6 ): per-view entity ellipsoid gore cutout SSBO (t37) & opaque flowmap parms ----
	nvrhi::BufferHandle				entityWoundsBuffer;
	nvrhi::BufferHandle				entityWoundsDummyBuffer;
	int								entityWoundsBufferCap;
	nvrhi::IBuffer*					GetEntityWoundsBuffer();
	void							RB_UploadEntityWounds( const viewDef_t* viewDef );
	void							SetupFlowMapParms( const drawInteraction_t* din, bool useSsr );
	// ---- END WP-RR10 ----
	// ---- TRACK T ( WP-T1 ) ----
	// the volatile buffer holds only per-VIEW values, written once in every 3D view whose depth soft particles may read ( r_softParticles 1, any particle or none ); the per-stage
	// values ride the spare lanes of the per-draw render parm rpAlphaTest ( y invDistance, z blendRule, w debug )
	struct softParticleParms_t
	{
		idVec4	viewParms;	// x = depthZ (P[14]), y = depthW (P[10]), z = nearStart, w = invNearLength (0 = off)
	};
	compile_time_assert( sizeof( softParticleParms_t ) == 16 );

	nvrhi::BufferHandle				softParticleParms;
	bool							softParticleDepthValid;
	bool							alphaTestExtParmsDirty;		// Track T + WP-E1: a stage set rpAlphaTest's .yzw lanes this DrawShaderPasses; reset per stage and at exit
	void							WriteSoftParticleViewParms();
	void							SetSoftParticleStageParms( const idMaterial* shader, int blendRule, int debugMode, float uniformSpriteFrame = 0.0f );
	bool							ViewHasSoftParticles( const drawSurf_t* const* drawSurfs, int numDrawSurfs ) const;
	// ---- END TRACK T ----
	// ---- MS ( S-b1 EXT ) ----
	bool							shadingExtView;		// set once per view in DrawViewInternal ( the per-view shading block ): the _ext twins
	bool							shadingDefView;		// 2026-11-30: exactly the ruled defaults: the _def rows ( never with shadingExtView )
	// ---- END MS ----
	// ---- WP-RETRO ( Wave 1A ): r_retroreflective latched once per view in DrawViewInternal ( rpShading.z bit 6 );
	// a retro-tagged draw takes the _ext twin in DrawSingleInteraction, every other draw keeps its set ----
	bool							shadingRetroView;
	// ---- END WP-RETRO ----
	MipMapGenPass*					hiZGenPass;
	bool							hiZCleared;
	bool							hiZForceAllMips;
	TonemapPass*					toneMapPass;
	// ---- TRACK G: the bloom of the main view; made and deleted by the backend's GL_StartFrame and ClearCaches ----
	// the bloom's direct NVRHI draws count themselves in the concurrency stats, as the fog's do
	friend class BloomPass;
	BloomPass*						bloomPass;
	// ---- END TRACK G ----
	// ---- WP-J21: the bloom's gate in the stage loop. glowGateView: this view's stage loops write the glow mask ( a main
	// view drawn into _hdr, the gate on, _hdrGlow there ); glowMaskWritten: an emitting stage drew this view, so the mask
	// was cleared and holds what passes the gate ( the bloom reads it ). Both are set where the view binds _hdr ----
	bool							glowGateView;
	bool							glowMaskWritten;
	bool							msaaGlowMaskCleared;	// WP-EMISSIVE (P1-4): pre-cleared MSAA _msaaGlow mask
	bool							glowMaskCleared;		// WP-EMISSIVE (P1-4): pre-cleared single-sampled _glowMask
	idScreenRect					glowMaskRect;			// Wave 5B (M7): union of emitting stages' scissors (top-down pixels)
	int								prevFillGbufferSvc;		// Wave 4 (H5): last vertexColor sent during fillGbuffer
	bool							GlowStagePasses( const idMaterial* shader, const shaderStage_t* pStage, const drawSurf_t* surf, uint64 stageGLState ) const;
	bool							ViewHasActiveGlowStage( const drawSurf_t* const* drawSurfs, int numDrawSurfs, int stereoEye ) const;
	// ---- END WP-J21 ----
	// ---- WP-J27: the sources' own blooms ( renderBloomStyle_t ). An emitting stage of an entity with a style of its own writes
	// its slot into the glow mask ( texture_color's glow twin: green = the luminance times the slot ); the bloom gives each slot
	// its strength, its boost and, under the Fourier bloom, its kernel. Slot 0 is the view's. A style keeps its slot across
	// frames while it is in view, so the bloom keeps its kernel; a style that finds every slot taken in this view takes the
	// view's ( glowStyleOverflow counts them for bloomProbe ) ----
	renderBloomStyle_t				glowStyles[ BLOOM_STYLE_SLOTS ];		// [0] unused ( the view's )
	int							glowStyleView[ BLOOM_STYLE_SLOTS ];		// the glowStyleSerial of the last view that drew with the slot; 0 = never
	int							glowStyleSerial;						// one a view under the gate
	int							glowStyleOverflow;						// this view's styles that took the view's slot for want of one
	float							glowStyleDrawSlot;						// the stage being drawn: its slot, sent in rpTexGen0Enabled.z ( 0 for every other draw )
	int							GlowStyleSlot( const viewEntity_t* space, uint64 stageGLState );
	// ---- END WP-J27 ----
	TemporalAntiAliasingPass*		taaPass;

	BindingCache					bindingCache;
	SamplerCache					samplerCache;
	PipelineCache					pipelineCache;

	// ---- WP-SK2 (O2-3): PreSkin GPU timer query ring (allocated lazily when skinProfileMode > 0) ----
	nvrhi::TimerQueryHandle			preSkinTimerQueries[NUM_FRAME_DATA];
	bool							preSkinTimerUsed[NUM_FRAME_DATA];
	int								preSkinTimerFrame[NUM_FRAME_DATA];
	int								preSkinTimerSlot;
	void							PreSkinReadTimerQuery( int frameIndex );

	nvrhi::InputLayoutHandle		inputLayout;

	nvrhi::ShaderHandle             vertexShader;
	nvrhi::ShaderHandle             pixelShader;

	void				DrawElementsInternal( const drawSurf_t* surf, bool shadowCounter, bool instanced, uint32_t baseInstance, uint32_t instanceCount );
	// ---- WP-RR9: DX12/Vulkan-safe cross-entity depth/shadow instancing & wind sway ----
	struct depthInstance_t
	{
		idVec4			mvpX;
		idVec4			mvpY;
		idVec4			mvpZ;
		idVec4			mvpW;
		idVec4			windDirPhaseOS;
	};
	compile_time_assert( sizeof( depthInstance_t ) == 80 );
	static const uint32_t MAX_DEPTH_INSTANCES = 16384u;

	struct depthInstBatch_t
	{
		const drawSurf_t* repSurf;
		uint32_t		baseInstance;
		uint32_t		count;
		bool			hasWindSway;
	};

	nvrhi::BufferHandle			depthInstanceBuffers[NUM_FRAME_DATA];
	nvrhi::IBuffer*				currentDepthInstanceBuffer;
	int							depthInstanceFrameSlot;
	uint32_t					depthInstanceFrameOffset;
	idList<depthInstance_t>		depthInstanceStaging;
	idList<depthInstBatch_t>	depthInstBatches;
	idList<byte>				depthInstMarked;
	idList<int>					depthInstHashHeads;
	idList<int>					depthInstNext;
	idList<int>					depthInstBucketCount;
	idList<int>					depthInstBucketRep;
	idList<const drawSurf_t*>	depthInstCandidates;
	bool						lastWindSwayActive;

	bool				EnsureDepthInstanceBuffer();
	void				ReleaseDepthInstanceBuffers();
	void				UploadDepthInstances( uint32_t baseInstance, const depthInstance_t* data, uint32_t count );
	static float		RB_ComputeWindWorldBaseZ( const drawSurf_t* surf );
	void				RB_SetWindSwayParms( const drawSurf_t* surf, const idMaterial* material );
	static void			RB_ComputeWindDirPhaseOS( const viewDef_t* vd, const viewEntity_t* space, idVec4& outDirPhase, bool useWorldBaseZ = false, float worldBaseZ = 0.0f );
	static void			RB_ComputeWindAmpsTime( const viewDef_t* vd, const idMaterial* material, idVec4& outAmpsTime );
	// ---- END WP-RR9 ----
	int								prevBindingLayoutType;
	int								prevBindingLayoutCount;

public:

	void				ResetPipelineCache();
	void				InvalidateWorldSplatBindings( nvrhi::IResource* res );	// WP-RR11
	void				SsrRtInvalidateWorld( const idRenderWorldLocal* world = NULL );
	void				SsrRtInvalidateImages();
	void				SsrRtFlushImagesNow();
	void				SsrRtInvalidateModel( uint64 modelId, uint32 geomGen );
	void				SsrRtClearSsrCache();
	friend void			R_SsrRtPublish();
	// ---- WP-DEC1 / H5 ( Wave 3A ): runtime _currentNormals decal stamps & future SinkX stain/decal hooks ----
	void				RB_StampDecalNormals( const drawSurf_t* const* drawSurfs, int numDrawSurfs );
	void				RB_RunH5GbufferStamps( const viewDef_t* _viewDef );
	void				RB_RunH5PostForwardStamps( const viewDef_t* _viewDef );
	// ---- END WP-DEC1 / H5 ----

	void				SetCurrentImage( idImage* image );
	idImage*			GetCurrentImage();
	idImage*			GetImageAt( int index );
	void				SetHiZForceAllMips( bool force )
	{
		hiZForceAllMips = force;
	}
	bool				SkinProfileActive() const
	{
		return skinProfileMode > 0;
	}
	CommonRenderPasses& GetCommonPasses()
	{
		return commonPasses;
	}
	idPreSkinManager& GetPreSkinManager()
	{
		return preSkinManager;
	}
	struct BridgeFrameCaptureState
	{
		bool						active = false;
		bool						wantDepth = false;
		bool						capturedThisFrame = false;
		uint32_t					width = 0;
		uint32_t					height = 0;
		float						effectiveZNear = 1.0f;
		float						jitterPx[2] = { 0.0f, 0.0f };
		uint32_t					numLights = 0;
		uint32_t					numDraws = 0;
		nvrhi::IStagingTexture*		colorStaging = nullptr;
		nvrhi::IStagingTexture*		depthStaging = nullptr;
	};

	void				SetBridgeFrameCapture( BridgeFrameCaptureState* state )
	{
		bridgeCapture = state;
	}
	nvrhi::ICommandList* GetCommandList() const
	{
		return commandList;
	}

	void				SetFastPathSpecMod( const idVec4& specMod )
	{
		fastPathSpecMod = specMod;
	}

private:
	BridgeFrameCaptureState*		bridgeCapture = nullptr;
};

ID_INLINE bool R_IsWorldBrushSpace( const viewDef_t* vd, const viewEntity_t* space )
{
	return ( space != NULL ) && ( ( vd != NULL && space == &vd->worldSpace ) || space->isStaticWorldModel );
}

#endif
