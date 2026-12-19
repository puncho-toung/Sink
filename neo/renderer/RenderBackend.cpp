/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014 Carl Kenner
Copyright (C) 2016-2017 Dustin Land
Copyright (C) 2013-2024 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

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

#include "precompiled.h"
#pragma hdrstop

#include "framework/Common_local.h"
#include "RenderCommon.h"
#include "Framebuffer.h"

#include "imgui/ImGui_Hooks.h"

#include "RenderPass.h"
#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>

#include "VolumetricFog.h"		// TRACK V ( V5 ): R_FroxelFogTookFogLight ( FogAllLights )
#include "Passes/VolumetricFogPass_cb.h"		//puncho - reconcile: keep X0's per-view "fog off" write
#include "Passes/LightFroxelPass.h"			// TRACK L ( WP-L1 )
#include "Passes/PprPass.h"					// WP-PPR0..2 ( Wave 3C )
#include "Passes/SsrRtPass.h"				// WP-RTSSR
#include "NormalVariance.h"		// TRACK J ( WP-J12b ): r_normalVarianceAniso
#include "RenderWorld_lightsets.h"	// TRACK J ( WP-J29 ): RC_LIGHT_SETS

// GTAO ( 2026-12-03 ): the ambient occlusion r_useSSAO turns on is GTAO ( Passes/GtaoPass.h ). The two passes it replaced
// ( the Donut SSAO and the older pixel-shader one, with r_useNewSSAOPass and r_aoMethod between them ) are removed, by the
// owner's order: "get rid of the other ambient occluders and just have the gtao"
idCVar r_gtaoWeapon( "r_gtaoWeapon", "3", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the view weapon and hands in GTAO: 0 = as any surface, 1 = they receive no occlusion, 2 = they cast none, 3 = neither", 0, 3 );

// TRACK J ( WP-J9, 2026-12-03 ): AO microshadows in the opening-cone form ( shaders/lightkeys.inc.hlsl ). The owner's order:
// "also add the tabled cone microshadows that was dropped". One value for the view, in rpPSXDistortions.w ( DrawView )
idCVar r_aoMicroShadows( "r_aoMicroShadows", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "AO microshadows: on a material with an occlusion map ( the blue channel of an _rmao image ) a light that grazes the surface is cut inside the map's crevices, a light shining straight in is not. 0 = off ( the picture as it was ), 1 = the full term", 0.0f, 1.0f );

// track F ( F7k ): neighbouring draws of one static vertex block whose index ranges touch, drawn as one
idCVar r_joinDraws( "r_joinDraws", "1", CVAR_RENDERER | CVAR_BOOL, "draw neighbouring surfaces of one static vertex block whose indexes touch as one draw ( the depth pre-pass, shadow maps, the G-buffer fill ); 0 = a draw each" );

// Wave 4 cvars ( default on, toggleable 0 for A/B and #off gates )
idCVar r_depthOnlyPrepass( "r_depthOnlyPrepass", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Wave 4 (M1/M2): draw MSAA Pass-1 and single-sampled Pass-2 opaque prepass on depth-only FBO with PS=nullptr, weapon-first" );
idCVar r_coalescePostBlits( "r_coalescePostBlits", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Wave 4 (T4): coalesce redundant ldrImage->swapchain blits, guard ldrImage->postProcFBO copy, skip unscaled SS_SUBVIEW tonemap, and skip idle CRTPostProcess" );
idCVar r_hiZFastDispatch( "r_hiZFastDispatch", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Wave 4 (H1): fix per-pass Hi-Z dispatch scaling, clear _cszBuffer once per resize, and cap mips dynamically to actual consumers" );
idCVar r_stagePassOptimize( "r_stagePassOptimize", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Wave 4 (H2/H3/H4/H5/H7/H8a): skip redundant G-buffer clears/parms/passes, coalesce empty stage splits, pre-clear glow mask, and cache blood SSR matrices" );
// Wave 5B cvars ( default on, toggleable 0 for A/B and #off gates )
idCVar r_ssrFuseResolve( "r_ssrFuseResolve", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Wave 5B (M6): fuse _ssrColor mips 0..3 into TAA resolve" );
idCVar r_glowRectOptimize( "r_glowRectOptimize", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Wave 5B (M7): skip glow mask loads in msaa_resolve and tile dispatches in bloom_gate outside emitting stages' scissor union" );

// WP-RETRO ( Wave 1A ): the minimal retroreflective microfacet BRDF ( Portsmouth et al., JCGT 2026 ) on materials
// with the keyword "retroreflective" ( Material.cpp ). On by default: 0 is the legacy picture, byte for byte
idCVar r_retroreflective( "r_retroreflective", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "enable minimal retroreflective microfacet BRDF on retroreflective-tagged materials" );

// WP-R0 ( Wave 1A ): the G-buffer fill's normal/alpha parity fixes ( gbuffer.ps.hlsl and ssr_gbuffer.ps.hlsl read
// rpPSXDistortions.w as the mode: -1 plain, -2 complementary vertex blend ). On by default: 0 is the legacy picture
idCVar r_gbufferNormalFix( "r_gbufferNormalFix", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "fix G-buffer normal normalization, vertex-color darkening/blending, ssr_gbuffer duplicate fetch and MS_LIVE parity" );

static ID_INLINE bool R_LightListParmsMatch( const lightListSurface_t* a, const lightListSurface_t* b )
{
	if( a == b )
	{
		return true;
	}
	if( a == NULL || b == NULL )
	{
		return false;
	}
	if( a->run == NULL && b->run == NULL )
	{
		return true;
	}
	if( ( a->run != NULL ) != ( b->run != NULL ) )
	{
		return false;
	}
	if( a->path != b->path || a->count != b->count || a->featureMask != b->featureMask )
	{
		return false;
	}
	if( a->path == LLP_LIST && a->count == 0 )
	{
		return true;
	}
	return a->first == b->first;
}

/*
==================
RB_JoinTouching

Track F ( F7k ): next joins the run that starts with first ( its first index at runIndexCache's offset, runNumIndexes long )
when both are static, of one vertex block ( the same ambientCache, so the same base vertex ), of one entity, without joints,
and next's indexes lie right after the run's or right before them. The caller has checked that next draws in this pass
with first's state. A joined draw holds the members' triangles, each as its own draw would; only the draw count changes.
==================
*/
static bool RB_JoinTouching( const drawSurf_t* first, vertCacheHandle_t& runIndexCache, int& runNumIndexes, const drawSurf_t* next )
{
	if( !r_joinDraws.GetBool() || first->gxBufferHandle != 0 || next->gxBufferHandle != 0 ||
			next->space != first->space || next->ambientCache != first->ambientCache ||
			first->jointCache != 0 || next->jointCache != 0 || !vertexCache.CacheIsStatic( first->ambientCache ) ||
			!vertexCache.CacheIsStatic( runIndexCache ) || !vertexCache.CacheIsStatic( next->indexCache ) )
	{
		return false;
	}
	//puncho start - renderer join v0001.3w: both offsets in bytes by the vertex cache's decoder ( a static handle's field counts 16-byte
	// units, 2R R3.1 ). A block member's run is padded to STATIC_BLOCK_RUN_ALIGN indexes with degenerate triangles and its handle
	// reaches to its block's end ( R_CreateStaticBuffersForAreaModel ): two handles that end alike are members of one block, and between
	// them lies only the first one's pad, which the joined draw takes along. Every other pair joins only where its indexes touch exactly
	const uint64 runFirst = ( uint64 )idVertexCache::CacheStaticOffsetBytes( runIndexCache );
	const uint64 nextFirst = ( uint64 )idVertexCache::CacheStaticOffsetBytes( next->indexCache );
	const bool oneBlock = runFirst + ( uint64 )idVertexCache::CacheSizeBytes( runIndexCache ) == nextFirst + ( uint64 )idVertexCache::CacheSizeBytes( next->indexCache );
	const int runSpan = oneBlock ? R_StaticBlockRun( runNumIndexes ) : runNumIndexes;
	const int nextSpan = oneBlock ? R_StaticBlockRun( next->numIndexes ) : next->numIndexes;
	if( nextFirst == runFirst + ( uint64 )runSpan * sizeof( triIndex_t ) )
	{
		runNumIndexes = runSpan + next->numIndexes;		// right after the run ( its last member's pad between )
		return true;
	}
	if( nextFirst + ( uint64 )nextSpan * sizeof( triIndex_t ) == runFirst )
	{
		runIndexCache = next->indexCache;		// right before it ( next's pad between )
		runNumIndexes += nextSpan;
		return true;
	}
	return false;
	//puncho end
}
extern DeviceManager* deviceManager;

//puncho - owned by lane P; captured once for each backend command frame.
extern idCVar com_concurrencyStats;
const char* const backendPassNames[BP_COUNT] =
{
	//puncho - reconcile: same order as backendPass_t, including the new pass slots.
	"start", "commands", "viewsetup", "depth", "fogsky", "hiz", "gbuffer", "ssao",
	"shadowcache", "shadow", "lightlists", "volumetrics", "ambient", "forward",
	"intertexture", "interemitter", "lightdiff", "ssr", "stages", "volumetricsapply",
	"intertranslucent", "forwardtranslucent", "fog", "post", "debug", "motion", "taa",
	"tonemap", "blit", "end"
};

//puncho - switch intervals instead of nesting timers: non-atlas shadow maps are
// charged only to SHADOW, even though they run inside each interaction phase.
ID_INLINE void idRenderBackend::MarkBackendPass( backendPass_t nextPass )
{
	const uint64 now = Sys_Microseconds();
	const int draws = pc.c_drawElements + pc.c_shadowElements;
	pc.passMicroSec[currentPass] += static_cast<uint32>( now - passStartMicroSec );
	pc.passDraws[currentPass] += static_cast<uint32>( draws - passStartDraws );
	passStartMicroSec = now;
	passStartDraws = draws;
	currentPass = nextPass;
}

idCVar r_drawEyeColor( "r_drawEyeColor", "0", CVAR_RENDERER | CVAR_BOOL, "Draw a colored box, red = left eye, blue = right eye, grey = non-stereo" );
// ---- TRACK J ( WP-J17 ): the colour resolve's weight, a developer's comparison ( msaa_resolve.ps.hlsl ) ----
idCVar r_msaaResolve( "r_msaaResolve", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "developer, WP-J17: MSAA's colour resolve: 2 = matched to the tone curve ( the samples' tonemapped mean, made linear again ), 1 = each sample weighted 1 / ( 1 + E max( r, g, b ) ) ( the timing prototype's ), 0 = the plain mean", 0, 2 );
// the reflection copy's form: the three cost the same ( phase B, alphalabs2 at 4x: 133, 135 and 132 us; mc_underground 111
// and 107 for 0 and 1 ): the cost is the graphics card's decompression of the multisampled colour read in the middle of the
// frame, not the reads. So the plain mean, which keeps the edges' smoothing in the reflections
idCVar r_msaaCopy( "r_msaaCopy", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "developer, WP-J17: a multisampled main view's copy of the screen for its reflection stages: 1 = the plain mean of the samples ( the default ); 0 = sample 0, one sample a pixel as without MSAA; 2 = the graphics API's resolve ( a box resolve )", 0, 2 );
// ---- END TRACK J ----
idCVar r_motionBlur( "r_motionBlur", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE, "1 - 5, log2 of the number of motion blur samples" );
idCVar r_forceZPassStencilShadows( "r_forceZPassStencilShadows", "0", CVAR_RENDERER | CVAR_BOOL, "force Z-pass rendering for performance testing" );
idCVar r_useStencilShadowPreload( "r_useStencilShadowPreload", "0", CVAR_RENDERER | CVAR_BOOL, "use stencil shadow preload algorithm instead of Z-fail" );
idCVar r_skipShaderPasses( "r_skipShaderPasses", "0", CVAR_RENDERER | CVAR_BOOL, "" );
idCVar r_skipInteractionFastPath( "r_skipInteractionFastPath", "1", CVAR_RENDERER | CVAR_BOOL, "" );
idCVar r_useLightStencilSelect( "r_useLightStencilSelect", "0", CVAR_RENDERER | CVAR_BOOL, "use stencil select pass" );
static idCVar r_logCameraCuts( "r_logCameraCuts", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "print a line for every camera cut that drops the motion vectors and the TAA history" );

// ---- TRACK J ( WP-J32 ): supersampling's copies of the screen ( supersample-2026-11-27/00-PROPOSAL.md, 2.7 ) ----
static idCVar r_supersampleCopyAlways( "r_supersampleCopyAlways", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "developer: 1 = a view drawn above factor 1 makes the first copy of the screen ( for reflections ) whether or not it draws a surface that reads it, as every view does at factor 1" );

// the first copies of the screen in the views drawn above factor 1: made, and skipped because no surface of the view reads
// it; this frame's ( counted by the back end ), the last whole frame's and all since start-up ( supersampleInfo )
static int ssFirstCopies[2];
static int ssFirstCopiesLastFrame[2];
static int64 ssFirstCopiesTotal[2];

void R_SupersampleFirstCopies( int lastFrame[2], int64 total[2] )
{
	lastFrame[0] = ssFirstCopiesLastFrame[0];
	lastFrame[1] = ssFirstCopiesLastFrame[1];
	total[0] = ssFirstCopiesTotal[0];
	total[1] = ssFirstCopiesTotal[1];
}

// ---- TRACK K ( WP-K6 ): this frame's and the last frame's first copies made, views without one, blood stages drawn with the
// chain and with the probe alone ( ssrImages prints the last frame's: a batch reads them in its log ) ----
static int ssrFrameCounts[4];
static int ssrLastFrameCounts[4];
void R_SsrLastFrameCounts( int counts[4] )
{
	memcpy( counts, ssrLastFrameCounts, sizeof( ssrLastFrameCounts ) );
}
// ---- TRACK K end ----

// ---- TRACK J ( bake prep, step 5 ): the screen passes that ran in a bake's capture views ( a view with RDF_IRRADIANCE while
// a bake runs ), cleared by R_BakeBegin and printed by R_BakeEnd: the proof that a grid capture and a probe capture with
// bounce build no Hi-Z pyramid, make no scene copy and run neither GTAO nor the reflections' passes ----
enum bakeScreenPass_t
{
	BAKE_PASS_VIEWS,
	BAKE_PASS_HIZ,
	BAKE_PASS_SCENE_COPY,
	BAKE_PASS_GTAO,
	BAKE_PASS_SSR_DEPTH,
	BAKE_PASS_SSR_COLOUR,
	BAKE_PASS_SSR_TRACE,
	BAKE_PASS_GBUFFER,		// counted, not skipped: nothing in a grid capture reads it either ( a follow-up )
	BAKE_PASS_POST_COPY,	// counted, not skipped: a post-process surface in the capture reads it
	BAKE_PASS_COUNT
};
static int bakeScreenPassCounts[BAKE_PASS_COUNT];
static const char* const bakeScreenPassNames[BAKE_PASS_COUNT] = { "capture views", "hiZ", "sceneCopy", "gtao", "ssrDepth", "ssrColour", "ssrTrace", "gbuffer", "postCopy" };

static void R_BakeCountScreenPass( const viewDef_t* viewDef, bakeScreenPass_t pass )
{
	if( tr.bake != NULL && viewDef != NULL && ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
	{
		bakeScreenPassCounts[pass]++;
	}
}

// a grid capture, or a probe capture with bounce: the bake's own captures, whose views read neither the Hi-Z nor the scene
// copy ( review J34, 4e: reflection stages are skipped there; GTAO, the soft particles, the fog and the reflections' passes
// leave RDF_IRRADIANCE views out ). A noBounce probe capture keeps today's passes ( the bake before )
static bool R_BakeCaptureSkipsScreenPasses( const viewDef_t* viewDef )
{
	return R_LightGridCaptureView( viewDef ) || R_ProbeCaptureView( viewDef );
}

void R_BakeScreenPasses( bool print )
{
	if( print )
	{
		idStr line( "bake screen passes in capture views:" );
		for( int i = 0; i < BAKE_PASS_COUNT; i++ )
		{
			line += va( " %s %d", bakeScreenPassNames[i], bakeScreenPassCounts[i] );
		}
		common->Printf( "%s\n", line.c_str() );
	}
	memset( bakeScreenPassCounts, 0, sizeof( bakeScreenPassCounts ) );
}
// ---- END TRACK J ----

/*
=================
R_SupersampleFirstCopyWanted

Whether a view makes the first copy of the screen, the one for reflections ( r_useSSR ). Every view at factor 1, as before
( TRACK K, WP-K6: no longer; at every factor only where a surface reads it, the portal sky since the reflect2 stage reads
WP-K5's chain ).
A view drawn above factor 1 only where it draws a surface whose material reads that copy ( viewDef_t::readsSceneCopy,
set by R_LinkDrawSurfToView from idMaterial::ReadsSceneCopy: a portal sky with a _currentRender stage, a reflect2 stage
over a bump stage ), or under r_supersampleCopyAlways; a copy no surface reads would only cost the render size's
bandwidth. Counted for supersampleInfo
=================
*/
static bool R_SupersampleFirstCopyWanted( const viewDef_t* viewDef )
{
	// ---- TRACK K ( WP-K6 ): at every factor now. The reflect2 stage reads WP-K5's colour chain, so the copy's one reader
	// left is the portal sky ( idMaterial::ReadsSceneCopy ): a view without one makes no copy ( the later copies for the
	// post process stay ). Each view's choice is counted for the HUD's SSR row and ssrImages ----
	const bool wanted = viewDef->readsSceneCopy || r_supersampleCopyAlways.GetBool();
	if( wanted )
	{
		backEnd.pc.c_ssrSceneCopies++;
		ssrFrameCounts[0]++;
	}
	else
	{
		backEnd.pc.c_ssrSceneCopiesSkipped++;
		ssrFrameCounts[1]++;
	}
	if( !R_ViewIsScaled( viewDef ) )
	{
		return wanted;
	}
	// ---- TRACK K end ----
	ssFirstCopies[ wanted ? 0 : 1 ]++;
	return wanted;
}

/*
=================
R_SupersampleCopyTarget

Where a copy of the screen goes: in a scaled view the scene's copy at the render size, made at the first copy that needs
it ( R_SupersampleSceneCopy; NULL where the device could not make it, and the copy then goes to _currentRender as in any
other view ); _currentRender at the window's size in every other view. sourceBox: the part of the source a view that is
not scaled copies. In a frame whose scene images are at a render size above the window's, such a view ( a texture subview,
a capture ) still draws in window pixels from the images' corner, so it copies that corner one for one, as at factor 1;
where the source is not larger than the target the box is the whole source, as before
=================
*/
static Framebuffer* R_SupersampleCopyTarget( const viewDef_t* viewDef, nvrhi::ITexture* source, idVec4& sourceBox )
{
	if( R_ViewIsScaled( viewDef ) )
	{
		Framebuffer* sceneCopy = R_SupersampleSceneCopy();
		if( sceneCopy != NULL )
		{
			return sceneCopy;
		}
	}
	Framebuffer* target = globalFramebuffers.postProcFBO;
	const nvrhi::TextureDesc& sourceDesc = source->getDesc();
	if( !R_ViewIsScaled( viewDef ) && ( ( int )sourceDesc.width > target->GetWidth() || ( int )sourceDesc.height > target->GetHeight() ) )
	{
		sourceBox = idVec4( 0.0f, 0.0f, Min( 1.0f, target->GetWidth() / ( float )sourceDesc.width ), Min( 1.0f, target->GetHeight() / ( float )sourceDesc.height ) );
	}
	return target;
}
// ---- END TRACK J ----

// TRACK J ( WP-J17 ): the frame's debug clear colour ( r_clear, r_singleArea, r_showOverDraw; RenderBackend_NVRHI.cpp ), for
// MSAA's clear of its multisampled colour
extern bool R_DebugClearColor( float rgba[4] );

extern idCVar stereoRender_swapEyes;

// SRS - flag indicating whether we are drawing a 3d view vs. a 2d-only view (e.g. menu or pda)
bool drawView3D;

/*
================
SetVertexParm
================
*/
static ID_INLINE void SetVertexParm( renderParm_t rp, const float value[4] )
{
	renderProgManager.SetUniformValue( rp, value );
}

/*
================
SetVertexParms
================
*/
static ID_INLINE void SetVertexParms( renderParm_t rp, const float values[], int num )
{
	for( int i = 0; i < num; i++ )
	{
		renderProgManager.SetUniformValue( ( renderParm_t )( rp + i ), values + ( i * 4 ) );
	}
}

/*
================
SetFragmentParm
================
*/
static ID_INLINE void SetFragmentParm( renderParm_t rp, const float value[4] )
{
	renderProgManager.SetUniformValue( rp, value );
}

/*
================
RB_SetMVP
================
*/
void RB_SetMVP( const idRenderMatrix& mvp )
{
	SetVertexParms( RENDERPARM_MVPMATRIX_X, mvp[0], 4 );
}

/*
================
RB_SetMVPWithStereoOffset
================
*/
static void RB_SetMVPWithStereoOffset( const idRenderMatrix& mvp, const float stereoOffset )
{
	idRenderMatrix offset = mvp;
	offset[0][3] += stereoOffset;

	SetVertexParms( RENDERPARM_MVPMATRIX_X, offset[0], 4 );
}

static const float zero[4] = { 0, 0, 0, 0 };
static const float one[4] = { 1, 1, 1, 1 };
static const float negOne[4] = { -1, -1, -1, -1 };

// ---- MS ( A2 ) ----
// latched once per view in DrawViewInternal, so a mid-frame cvar flip never mixes _ext bindings with rpShading.z bit 4
static bool shadingAnisoView = false;
// ---- END MS ----
// ---- TRACK K ( the owner's defaults, 2026-12-05 ): which lit program set a frame takes, for shadingSetInfo. The set the last
// main 3D view latched ( 0 plain, 1 _ext, 2 _def, -1 none yet ) and that view's lit draws by the set they bound ( an
// anisotropic material, a lamp's legacy draw or a reflection-tagged one take _ext in any view ) ----
static int shadingSetLastMain = -1;
static int shadingSetDraws[3] = { 0, 0, 0 };			// the view being drawn ( counted since its latch )
static int shadingSetDrawsLastMain[3] = { 0, 0, 0 };
static int shadingSetView = -1;							// the set the view being drawn latched
static bool shadingSetViewMain = false;
// ---- TRACK K end ----

/*
================
RB_SetVertexColorParms
================
*/
void RB_SetVertexColorParms( stageVertexColor_t svc )
{
	switch( svc )
	{
		case SVC_IGNORE:
			SetVertexParm( RENDERPARM_VERTEXCOLOR_MODULATE, zero );
			SetVertexParm( RENDERPARM_VERTEXCOLOR_ADD, one );
			break;
		case SVC_MODULATE:
			SetVertexParm( RENDERPARM_VERTEXCOLOR_MODULATE, one );
			SetVertexParm( RENDERPARM_VERTEXCOLOR_ADD, zero );
			break;
		case SVC_INVERSE_MODULATE:
			SetVertexParm( RENDERPARM_VERTEXCOLOR_MODULATE, negOne );
			SetVertexParm( RENDERPARM_VERTEXCOLOR_ADD, one );
			break;
	}
}



/*
======================
RB_GetShaderTextureMatrix
======================
*/
void RB_GetShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture, float matrix[16] )
{
	matrix[0 * 4 + 0] = shaderRegisters[ texture->matrix[0][0] ];
	matrix[1 * 4 + 0] = shaderRegisters[ texture->matrix[0][1] ];
	matrix[2 * 4 + 0] = 0.0f;
	matrix[3 * 4 + 0] = shaderRegisters[ texture->matrix[0][2] ];

	matrix[0 * 4 + 1] = shaderRegisters[ texture->matrix[1][0] ];
	matrix[1 * 4 + 1] = shaderRegisters[ texture->matrix[1][1] ];
	matrix[2 * 4 + 1] = 0.0f;
	matrix[3 * 4 + 1] = shaderRegisters[ texture->matrix[1][2] ];

	// we attempt to keep scrolls from generating incredibly large texture values, but
	// center rotations and center scales can still generate offsets that need to be > 1
	if( matrix[3 * 4 + 0] < -40.0f || matrix[12] > 40.0f )
	{
		matrix[3 * 4 + 0] -= ( int )matrix[3 * 4 + 0];
	}
	if( matrix[13] < -40.0f || matrix[13] > 40.0f )
	{
		matrix[13] -= ( int )matrix[13];
	}

	matrix[0 * 4 + 2] = 0.0f;
	matrix[1 * 4 + 2] = 0.0f;
	matrix[2 * 4 + 2] = 1.0f;
	matrix[3 * 4 + 2] = 0.0f;

	matrix[0 * 4 + 3] = 0.0f;
	matrix[1 * 4 + 3] = 0.0f;
	matrix[2 * 4 + 3] = 0.0f;
	matrix[3 * 4 + 3] = 1.0f;
}

/*
======================
RB_LoadShaderTextureMatrix
======================
*/
void RB_LoadShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture )
{
	float texS[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
	float texT[4] = { 0.0f, 1.0f, 0.0f, 0.0f };

	if( texture->hasMatrix )
	{
		float matrix[16];
		RB_GetShaderTextureMatrix( shaderRegisters, texture, matrix );
		texS[0] = matrix[0 * 4 + 0];
		texS[1] = matrix[1 * 4 + 0];
		texS[2] = matrix[2 * 4 + 0];
		texS[3] = matrix[3 * 4 + 0];

		texT[0] = matrix[0 * 4 + 1];
		texT[1] = matrix[1 * 4 + 1];
		texT[2] = matrix[2 * 4 + 1];
		texT[3] = matrix[3 * 4 + 1];
	}

	SetVertexParm( RENDERPARM_TEXTUREMATRIX_S, texS );
	SetVertexParm( RENDERPARM_TEXTUREMATRIX_T, texT );
}

/*
=====================
RB_BakeTextureMatrixIntoTexgen
=====================
*/
void RB_BakeTextureMatrixIntoTexgen( idPlane lightProject[3], const float* textureMatrix )
{
	float genMatrix[16];
	float final[16];

	genMatrix[0 * 4 + 0] = lightProject[0][0];
	genMatrix[1 * 4 + 0] = lightProject[0][1];
	genMatrix[2 * 4 + 0] = lightProject[0][2];
	genMatrix[3 * 4 + 0] = lightProject[0][3];

	genMatrix[0 * 4 + 1] = lightProject[1][0];
	genMatrix[1 * 4 + 1] = lightProject[1][1];
	genMatrix[2 * 4 + 1] = lightProject[1][2];
	genMatrix[3 * 4 + 1] = lightProject[1][3];

	genMatrix[0 * 4 + 2] = 0.0f;
	genMatrix[1 * 4 + 2] = 0.0f;
	genMatrix[2 * 4 + 2] = 0.0f;
	genMatrix[3 * 4 + 2] = 0.0f;

	genMatrix[0 * 4 + 3] = lightProject[2][0];
	genMatrix[1 * 4 + 3] = lightProject[2][1];
	genMatrix[2 * 4 + 3] = lightProject[2][2];
	genMatrix[3 * 4 + 3] = lightProject[2][3];

	R_MatrixMultiply( genMatrix, textureMatrix, final );

	lightProject[0][0] = final[0 * 4 + 0];
	lightProject[0][1] = final[1 * 4 + 0];
	lightProject[0][2] = final[2 * 4 + 0];
	lightProject[0][3] = final[3 * 4 + 0];

	lightProject[1][0] = final[0 * 4 + 1];
	lightProject[1][1] = final[1 * 4 + 1];
	lightProject[1][2] = final[2 * 4 + 1];
	lightProject[1][3] = final[3 * 4 + 1];
}

/*
======================
idRenderBackend::BindVariableStageImage

Handles generating a cinematic frame if needed
======================
*/
void idRenderBackend::BindVariableStageImage( const textureStage_t* texture, const float* shaderRegisters, nvrhi::ICommandList* commandList )
{
	if( texture->cinematic )
	{
		cinData_t cin;

		if( r_skipDynamicTextures.GetBool() )
		{
			globalImages->defaultImage->Bind();
			return;
		}

		// offset time by shaderParm[7] (FIXME: make the time offset a parameter of the shader?)
		// We make no attempt to optimize for multiple identical cinematics being in view, or
		// for cinematics going at a lower framerate than the renderer.
		cin = texture->cinematic->ImageForTime( viewDef->renderView.time[0] + idMath::Ftoi( 1000.0f * viewDef->renderView.shaderParms[11] ), commandList );
		if( cin.imageY != NULL )
		{
			GL_SelectTexture( 0 );
			cin.imageY->Bind();

			GL_SelectTexture( 1 );
			cin.imageCr->Bind();

			GL_SelectTexture( 2 );
			cin.imageCb->Bind();

			// DG: imageY is only used for bink videos (with libbinkdec), so the bink shader must be used
			if( viewDef->is2Dgui )
			{
				renderProgManager.BindShader_BinkGUI();
			}
			else
			{
				renderProgManager.BindShader_Bink();
			}
		}
		else if( cin.image != NULL )
		{
			// Carl: A single RGB image works better with the FFMPEG BINK codec.
			GL_SelectTexture( 0 );
			cin.image->Bind();

			// SRS - Reenable shaders so ffmpeg and RoQ decoder cinematics are rendered with correct colour
			if( viewDef->is2Dgui )
			{
				renderProgManager.BindShader_TextureVertexColor_sRGB();
			}
			else
			{
				renderProgManager.BindShader_TextureVertexColor();
			}
		}
		else
		{
			globalImages->blackImage->Bind();

			// because the shaders may have already been set - we need to make sure we are not using a bink shader which would
			// display incorrectly.  We may want to get rid of RB_BindVariableStageImage and inline the code so that the
			// SWF GUI case is handled better, too
			renderProgManager.BindShader_TextureVertexColor();
		}
	}
	else
	{
		if( texture->image != NULL )
		{
			if( !texture->image->IsDefaulted() )
			{
				texture->image->Bind();
			}
			if( texture->image->IsDefaulted() )
			{
				const cubeFiles_t cf = texture->image->GetCubeFiles();
				if( cf != CF_2D && cf != CF_2D_ARRAY && cf != CF_2D_PACKED_MIPCHAIN )
				{
					globalImages->defaultUACRadianceCube->Bind();
				}
				else
				{
					globalImages->defaultImage->Bind();
				}
			}
		}
	}
}

extern idCVar r_ssrBloodTone;		// TRACK K ( WP-K6 ): Passes/SsrPass.cpp
extern idCVar r_ssrTestHitPosition;	// TRACK K ( WP-K5 ): Passes/SsrPass.cpp

/*
================
idRenderBackend::PrepareStageTexturing
================
*/
void idRenderBackend::PrepareStageTexturing( const shaderStage_t* pStage,  const drawSurf_t* surf, int fogKind )
{
	float useTexGenParm[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

	// set the texture matrix if needed
	RB_LoadShaderTextureMatrix( surf->shaderRegisters, &pStage->texture );

	// texgens
	const bool isGlassSsr = surf->material->IsGlassSsr();
	if( pStage->texture.texgen == TG_REFLECT_CUBE && !isGlassSsr )
	{
		// see if there is also a bump map specified
		const shaderStage_t* bumpStage = surf->material->GetBumpStage();
		if( bumpStage != NULL )
		{
			// per-pixel reflection mapping with bump mapping
			GL_SelectTexture( 1 );
			bumpStage->texture.image->Bind();

			GL_SelectTexture( 0 );

			if( surf->jointCache )
			{
				renderProgManager.BindShader_BumpyEnvironmentSkinned();
			}
			else
			{
				renderProgManager.BindShader_BumpyEnvironment();
			}
		}
		else
		{
			if( surf->jointCache )
			{
				renderProgManager.BindShader_EnvironmentSkinned();
			}
			else
			{
				renderProgManager.BindShader_Environment();
			}
		}
	}
	else if( pStage->texture.texgen == TG_REFLECT_CUBE2 || ( pStage->texture.texgen == TG_REFLECT_CUBE && isGlassSsr ) )
	{
		// see if there is a bump map or glass RMAO map specified (lazy-load before binding/parms if needed)
		const shaderStage_t* bumpStage = surf->material->GetBumpStage();
		idImage* bumpImg = ( bumpStage != NULL ) ? bumpStage->texture.image : NULL;
		if( bumpImg != NULL && !bumpImg->IsLoaded() && !bumpImg->IsDefaulted() )
		{
			bumpImg->ActuallyLoadImage( true, commandList );
			ResetGraphicsStateCache();
		}
		if( bumpImg == NULL || bumpImg->IsDefaulted() || bumpImg->GetTextureHandle() == NULL )
		{
			bumpImg = globalImages->flatNormalMap;
		}

		idImage* glassRmaoImg = globalImages->defaultRmaoImage;
		bool hasGlassRmao = false;
		if( isGlassSsr )
		{
			const shaderStage_t* specStage = surf->material->GetSpecularStage();
			idImage* specImg = ( specStage != NULL ) ? specStage->texture.image : NULL;
			if( specImg != NULL && !specImg->IsLoaded() && !specImg->IsDefaulted() )
			{
				specImg->ActuallyLoadImage( true, commandList );
				ResetGraphicsStateCache();
			}
			if( specImg != NULL && specImg != globalImages->blackImage && specImg != globalImages->defaultRmaoImage
					&& !specImg->IsDefaulted() && specImg->GetTextureHandle() != NULL )
			{
				glassRmaoImg = specImg;
				hasGlassRmao = true;
			}
		}

		// Wave 4 (H8a): per-view blood SSR parms/matrices computed once per viewDef instead of per stage
		const bool cacheBlood = r_stagePassOptimize.GetBool();
		if( !cacheBlood || bloodViewCached != viewDef )
		{
			bloodProbeMins[0] = viewDef->probeBoundsRel[0][0];
			bloodProbeMins[1] = viewDef->probeBoundsRel[0][1];
			bloodProbeMins[2] = viewDef->probeBoundsRel[0][2];
			bloodProbeMins[3] = viewDef->probeBoundsRel.IsCleared() ? 0.0f : 1.0f;

			bloodProbeMaxs[0] = viewDef->probeBoundsRel[1][0];
			bloodProbeMaxs[1] = viewDef->probeBoundsRel[1][1];
			bloodProbeMaxs[2] = viewDef->probeBoundsRel[1][2];
			bloodProbeMaxs[3] = ( float )viewDef->viewport.x1;

			idVec3 center = viewDef->probeBoundsRel.GetCenter();
			bloodProbeCenter.Set( center.x, center.y, center.z, ( float )viewDef->viewport.y1 );

			bloodBlendsParms = viewDef->radianceImageBlends;
			bloodBlendsParms.w = r_specularAA.GetBool()
								 ? ( 0.15915494f * idMath::ClampFloat( 0.25f, 2.0f, r_specularAAStrength.GetFloat() ) )
								 : 0.0f;

			bloodSsrParms.x = idMath::ClampFloat( 1.0f, 64.0f, r_ssrStride.GetFloat() );
			if( R_ViewIsScaled( viewDef ) )
			{
				bloodSsrParms.x *= viewDef->superSample;
			}
			bloodSsrParms.y = idMath::ClampFloat( 0.1f, 1000.0f, r_ssrMaxDistance.GetFloat() );
			bloodSsrParms.z = idMath::ClampFloat( 0.05f, 32.0f, r_ssrZThickness.GetFloat() );
			bloodSsrParms.w = idMath::ClampFloat( 0.0f, 1.0f, r_ssrJitter.GetFloat() );

			idRenderMatrix::Transpose( *( idRenderMatrix* ) viewDef->worldSpace.modelViewMatrix, bloodViewMatrix );

			ALIGNTYPE16 const idRenderMatrix matClipToUvzw(
				0.5f,  0.0f, 0.0f, 0.5f,
				0.0f,  -0.5f, 0.0f, 0.5f,
				0.0f,  0.0f, 1.0f, 0.0f,
				0.0f,  0.0f, 0.0f, 1.0f
			);

			const int w = viewDef->viewport.x2 + 1 - viewDef->viewport.x1;
			const int h = viewDef->viewport.y2 + 1 - viewDef->viewport.y1;

			ALIGNTYPE16 const idRenderMatrix screenScale(
				w,  0.0f, 0.0f, 0.0f,
				0.0f, h, 0.0f, 0.0f,
				0.0f,  0.0f, 1.0f, 0.0f,
				0.0f,  0.0f, 0.0f, 1.0f
			);

			idRenderMatrix screenSpaceScaled;
			idRenderMatrix::Multiply( screenScale, matClipToUvzw, screenSpaceScaled );
			idRenderMatrix::Multiply( screenSpaceScaled, viewDef->projectionRenderMatrix, bloodScreenSpace );

			bloodViewCached = viewDef;
			bloodPrevClipComputed = false;
			bloodPrevClipIsPreTrans = false;
		}

		SetVertexParm( RENDERPARM_WOBBLESKY_X, bloodProbeMins.ToFloatPtr() );
		SetVertexParm( RENDERPARM_WOBBLESKY_Y, bloodProbeMaxs.ToFloatPtr() );
		SetVertexParm( RENDERPARM_WOBBLESKY_Z, bloodProbeCenter.ToFloatPtr() );

		SetVertexParm( RENDERPARM_TEXGEN_0_S, viewDef->probePositionsRel[0].ToFloatPtr() );
		SetVertexParm( RENDERPARM_TEXGEN_0_T, viewDef->probePositionsRel[1].ToFloatPtr() );
		SetVertexParm( RENDERPARM_TEXGEN_0_Q, viewDef->probePositionsRel[2].ToFloatPtr() );

		renderProgManager.SetUniformValue( RENDERPARM_LOCALLIGHTORIGIN, bloodBlendsParms.ToFloatPtr() );

		idVec4 jitterTexScale;
		jitterTexScale.x = idMath::ClampFloat( 1.0f, 1000.0f, r_ssrMaxSteps.GetFloat() );
		jitterTexScale.y = isGlassSsr ? ( hasGlassRmao ? 3.0f : 2.0f ) : ( ( surf->material->Coverage() == MC_TRANSLUCENT ) ? 1.0f : 0.0f );
		jitterTexScale.z = ( float )( tr.frameCount % 64 );
		jitterTexScale.w = ( r_ssrBloodTone.GetInteger() != 0 ) ? 1.0f : 0.0f;
		SetFragmentParm( RENDERPARM_JITTERTEXSCALE, jitterTexScale.ToFloatPtr() ); // rpJitterTexScale

		renderProgManager.SetUniformValue( RENDERPARM_GLOBALLIGHTORIGIN, bloodSsrParms.ToFloatPtr() );

		// allow reconstruction of depth buffer value to full view space position
		SetVertexParms( RENDERPARM_SHADOW_MATRIX_0_X, viewDef->unprojectionToCameraRenderMatrix[0], 4 );

		// ---- TRACK K ( WP-K6 ): the shader turns a WORLD normal into view space: the view's matrix, not the space's ( defect 3:
		// right on the world, wrong on movers and monsters ); FinishStageTexturing puts the space's back ----
		SetVertexParms( RENDERPARM_MODELVIEWMATRIX_X, bloodViewMatrix[0], 4 );
		// ---- TRACK K end ----

		SetVertexParms( RENDERPARM_SHADOW_MATRIX_1_X, bloodScreenSpace[0], 4 );

		if( bumpStage != NULL || isGlassSsr )
		{
			// per-pixel reflection mapping with bump mapping (and glass RMAO roughness on t7)
			GL_SelectTexture( 0 );
			bumpImg->Bind();

			GL_SelectTexture( 1 );
			globalImages->currentRenderImage->Bind();

			GL_SelectTexture( 2 );
			globalImages->gbufferNormalsRoughnessImage->Bind();

			GL_SelectTexture( 3 );
			// use hierachical Z to avoid read & write at the same time on the depth buffer
			globalImages->hierarchicalZbufferImage->Bind();

			GL_SelectTexture( 4 );
			( viewDef->radianceImages[0] != NULL ? viewDef->radianceImages[0] : globalImages->defaultUACRadianceCube )->Bind();

			GL_SelectTexture( 5 );
			( viewDef->radianceImages[1] != NULL ? viewDef->radianceImages[1] : globalImages->defaultUACRadianceCube )->Bind();

			GL_SelectTexture( 6 );
			( viewDef->radianceImages[2] != NULL ? viewDef->radianceImages[2] : globalImages->defaultUACRadianceCube )->Bind();

			GL_SelectTexture( 7 );
			glassRmaoImg->Bind();

			GL_SelectTexture( 0 );

			// ---- TRACK K ( WP-K6 ): the SSR form reads WP-K5's colour chain ( last frame's picture ) at t1 in place of the copy
			// into _currentRender: only in a view that builds the chain, while it is last frame's and exists; else the probe
			// form ( a subview, a capture, r_ssr 0, r_useSSR 0, the first frame ). The hit goes through one matrix, this view's
			// camera space to last frame's clip ( last frame's unjittered MVP with the render origin's move, as the motion vectors
			// and ssr_trace.cs.hlsl take it ), into the chain's view ----
			ssrBloodChain = NULL;
			// a depth-hacked surface ( the view weapon, a model hack ) does not reconstruct to where it is: the probe form
			const bool depthHacked = surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f;
			if( ssrChainView && r_useSSR.GetBool() && !depthHacked && ssrPass != NULL && ssrPass->GetColor() != NULL )
			{
				const nvrhi::TextureDesc& hiZDesc = globalImages->hierarchicalZbufferImage->GetTextureHandle()->getDesc();
				const bool colorValid = ssrColorCapturedPreTrans
										? ssrPass->ColorValidForCurrent( ssrFrameIndex, hiZDesc.width, hiZDesc.height )
										: ssrPass->ColorValidFor( ssrFrameIndex, hiZDesc.width, hiZDesc.height );
				if( colorValid )
				{
					ssrBloodChain = ssrPass->GetColor();
				}
			}
			// the sets are built only when the binding context changes: a new t1 must force it ( Neon's design read, E1 )
			if( ssrBloodChain != ssrBloodChainLast )
			{
				if( cacheBlood )
				{
					InvalidateBoundImageSlot( 1 );
				}
				else
				{
					ResetGraphicsStateCache();
				}
				ssrBloodChainLast = ssrBloodChain;
			}
			if( ssrBloodChain != NULL )
			{
				if( !cacheBlood || !bloodPrevClipComputed || bloodPrevClipIsPreTrans != ssrColorCapturedPreTrans )
				{
					idRenderMatrix worldFromView;
					idRenderMatrix::Inverse( bloodViewMatrix, worldFromView );
					if( ssrColorCapturedPreTrans )
					{
						// _ssrColor was captured from THIS frame's pre-translucent scene (rendered with worldSpace.mvp)
						idRenderMatrix::Multiply( viewDef->worldSpace.mvp, worldFromView, bloodPrevClipFromView );
					}
					else
					{
						// _ssrColor holds LAST frame's chain (rendered with prevMVP relative to prevRenderOrigin)
						const int historyIndex = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
						const idVec3d d = viewDef->renderOrigin - prevRenderOrigin[historyIndex];
						idRenderMatrix translation;
						translation.Identity();
						translation[0][3] = float( d.x );
						translation[1][3] = float( d.y );
						translation[2][3] = float( d.z );
						idRenderMatrix prevTranslatedMvp;
						idRenderMatrix::Multiply( prevMVP[historyIndex], translation, prevTranslatedMvp );
						idRenderMatrix::Multiply( prevTranslatedMvp, worldFromView, bloodPrevClipFromView );
					}

					const int* chainView = ssrPass->GetColorViewport();
					const nvrhi::TextureDesc& chainDesc = ssrBloodChain->getDesc();
					bloodChainParms.Set( ( float )chainView[2], ( float )chainView[3], 1.0f / ( 2.0f * ( float )chainDesc.width ), 1.0f / ( 2.0f * ( float )chainDesc.height ) );
					bloodPrevClipComputed = true;
					bloodPrevClipIsPreTrans = ssrColorCapturedPreTrans;
				}
				SetVertexParms( RENDERPARM_SHADOW_MATRIX_2_X, bloodPrevClipFromView[0], 4 );
				SetFragmentParm( RENDERPARM_JITTERTEXOFFSET, bloodChainParms.ToFloatPtr() );
				pc.c_ssrBloodStages++;
				ssrFrameCounts[2]++;
			}
			else
			{
				pc.c_ssrBloodProbe++;
				ssrFrameCounts[3]++;
			}
			if( ssrBloodChain != NULL )
			// ---- TRACK K end ----
			{
				if( surf->jointCache )
				{
					renderProgManager.BindShader_BumpyEnvironment2_SSR_Skinned();
				}
				else
				{
					renderProgManager.BindShader_BumpyEnvironment2_SSR();
				}
			}
			else
			{
				if( surf->jointCache )
				{
					renderProgManager.BindShader_BumpyEnvironment2Skinned();
				}
				else
				{
					renderProgManager.BindShader_BumpyEnvironment2();
				}
			}
		}
	}
	else if( pStage->texture.texgen == TG_SKYBOX_CUBE )
	{
		renderProgManager.BindShader_SkyBox();
	}
	else if( pStage->texture.texgen == TG_WOBBLESKY_CUBE )
	{
		const int* parms = surf->material->GetTexGenRegisters();

		float wobbleDegrees = surf->shaderRegisters[ parms[0] ] * ( idMath::PI / 180.0f );
		float wobbleSpeed = surf->shaderRegisters[ parms[1] ] * ( 2.0f * idMath::PI / 60.0f );
		float rotateSpeed = surf->shaderRegisters[ parms[2] ] * ( 2.0f * idMath::PI / 60.0f );

		idVec3 axis[3];
		{
			// very ad-hoc "wobble" transform
			float s, c;
			idMath::SinCos( wobbleSpeed * viewDef->renderView.time[0] * 0.001f, s, c );

			float ws, wc;
			idMath::SinCos( wobbleDegrees, ws, wc );

			axis[2][0] = ws * c;
			axis[2][1] = ws * s;
			axis[2][2] = wc;

			axis[1][0] = -s * s * ws;
			axis[1][2] = -s * ws * ws;
			axis[1][1] = idMath::Sqrt( idMath::Fabs( 1.0f - ( axis[1][0] * axis[1][0] + axis[1][2] * axis[1][2] ) ) );

			// make the second vector exactly perpendicular to the first
			axis[1] -= ( axis[2] * axis[1] ) * axis[2];
			axis[1].Normalize();

			// construct the third with a cross
			axis[0].Cross( axis[1], axis[2] );
		}

		// add the rotate
		float rs, rc;
		idMath::SinCos( rotateSpeed * viewDef->renderView.time[0] * 0.001f, rs, rc );

		float transform[12];
		transform[0 * 4 + 0] = axis[0][0] * rc + axis[1][0] * rs;
		transform[0 * 4 + 1] = axis[0][1] * rc + axis[1][1] * rs;
		transform[0 * 4 + 2] = axis[0][2] * rc + axis[1][2] * rs;
		transform[0 * 4 + 3] = 0.0f;

		transform[1 * 4 + 0] = axis[1][0] * rc - axis[0][0] * rs;
		transform[1 * 4 + 1] = axis[1][1] * rc - axis[0][1] * rs;
		transform[1 * 4 + 2] = axis[1][2] * rc - axis[0][2] * rs;
		transform[1 * 4 + 3] = 0.0f;

		transform[2 * 4 + 0] = axis[2][0];
		transform[2 * 4 + 1] = axis[2][1];
		transform[2 * 4 + 2] = axis[2][2];
		transform[2 * 4 + 3] = 0.0f;

		SetVertexParms( RENDERPARM_WOBBLESKY_X, transform, 3 );
		renderProgManager.BindShader_WobbleSky();

	}
	else if( ( pStage->texture.texgen == TG_SCREEN ) || ( pStage->texture.texgen == TG_SCREEN2 ) )
	{
		useTexGenParm[0] = 1.0f;
		useTexGenParm[1] = 1.0f;
		useTexGenParm[2] = 1.0f;
		useTexGenParm[3] = 1.0f;

		float mat[16];
		R_MatrixMultiply( surf->space->modelViewMatrix, viewDef->projectionMatrix, mat );

		//RENDERLOG_PRINTF( "TexGen : %s\n", ( pStage->texture.texgen == TG_SCREEN ) ? "TG_SCREEN" : "TG_SCREEN2" );
		//renderLog.Indent();

		float plane[4];
		plane[0] = mat[0 * 4 + 0];
		plane[1] = mat[1 * 4 + 0];
		plane[2] = mat[2 * 4 + 0];
		plane[3] = mat[3 * 4 + 0];
		SetVertexParm( RENDERPARM_TEXGEN_0_S, plane );
		//RENDERLOG_PRINTF( "TEXGEN_S = %4.3f, %4.3f, %4.3f, %4.3f\n",  plane[0], plane[1], plane[2], plane[3] );

		plane[0] = mat[0 * 4 + 1];
		plane[1] = mat[1 * 4 + 1];
		plane[2] = mat[2 * 4 + 1];
		plane[3] = mat[3 * 4 + 1];
		SetVertexParm( RENDERPARM_TEXGEN_0_T, plane );
		//RENDERLOG_PRINTF( "TEXGEN_T = %4.3f, %4.3f, %4.3f, %4.3f\n",  plane[0], plane[1], plane[2], plane[3] );

		plane[0] = mat[0 * 4 + 3];
		plane[1] = mat[1 * 4 + 3];
		plane[2] = mat[2 * 4 + 3];
		plane[3] = mat[3 * 4 + 3];
		SetVertexParm( RENDERPARM_TEXGEN_0_Q, plane );
		//RENDERLOG_PRINTF( "TEXGEN_Q = %4.3f, %4.3f, %4.3f, %4.3f\n",  plane[0], plane[1], plane[2], plane[3] );

		//renderLog.Outdent();

	}
	else if( pStage->texture.texgen == TG_DIFFUSE_CUBE )
	{
		// As far as I can tell, this is never used
		idLib::Warning( "Using Diffuse Cube! Please contact Brian!" );

	}
	else if( pStage->texture.texgen == TG_GLASSWARP )
	{
		// As far as I can tell, this is never used
		idLib::Warning( "Using GlassWarp! Please contact Brian!" );
	}

	// ---- TRACK V ( V5, V5e ): a fog twin reads the stage's blend kind from rpTexGen0Enabled.y, which no other program reads
	// ( texture_color.vs and texture.vs read .x ); written with the vector, so a draw's parms change once ( review O2-2 ) ----
	if( fogKind >= 0 )
	{
		useTexGenParm[1] = ( float )fogKind;
	}
	// ---- END TRACK V ----
	// WP-J27: a glow twin reads its style's slot from rpTexGen0Enabled.z, which no other program reads; set only for an
	// emitting stage of a source with a style of its own ( the stage loop sets it for that draw alone ), so every other draw
	// sends what it sent before ( review R2-N3 )
	if( glowStyleDrawSlot > 0.0f )
	{
		useTexGenParm[2] = glowStyleDrawSlot;
	}
	SetVertexParm( RENDERPARM_TEXGEN_0_ENABLED, useTexGenParm );
}

/*
================
idRenderBackend::FinishStageTexturing
================
*/
void idRenderBackend::FinishStageTexturing( const shaderStage_t* pStage, const drawSurf_t* surf )
{
	if( pStage->texture.cinematic )
	{
		// unbind the extra bink textures
		GL_SelectTexture( 0 );
	}

	if( pStage->texture.texgen == TG_REFLECT_CUBE || pStage->texture.texgen == TG_REFLECT_CUBE2 )
	{
		const bool isGlassSsr = surf->material->IsGlassSsr();
		// see if there is also a bump map specified
		const shaderStage_t* bumpStage = surf->material->GetBumpStage();
		if( bumpStage != NULL || isGlassSsr )
		{
			// per-pixel reflection mapping with bump mapping
			GL_SelectTexture( 0 );
		}
		else
		{
			// per-pixel reflection mapping without bump mapping
		}

		// ---- TRACK K ( WP-K6 ): the blood/glass SSR stage set the view's matrix and named the chain: the space's own matrix back for
		// the stages and surfaces after it in the same space ( DrawShaderPasses sends it only when the space changes ) ----
		if( pStage->texture.texgen == TG_REFLECT_CUBE2 || ( pStage->texture.texgen == TG_REFLECT_CUBE && isGlassSsr ) )
		{
			float modelViewMatrixTranspose[16];
			R_MatrixTranspose( surf->space->modelViewMatrix, modelViewMatrixTranspose );
			SetVertexParms( RENDERPARM_MODELVIEWMATRIX_X, modelViewMatrixTranspose, 4 );
			ssrBloodChain = NULL;
		}
		// ---- TRACK K end ----

		renderProgManager.Unbind();
	}
}

// RB: moved this up because we need to call this several times for shadow mapping
void idRenderBackend::ResetViewportAndScissorToDefaultCamera( const viewDef_t* _viewDef )
{
	// set the window clipping
	GL_Viewport( _viewDef->viewport.x1,
				 _viewDef->viewport.y1,
				 _viewDef->viewport.x2 + 1 - _viewDef->viewport.x1,
				 _viewDef->viewport.y2 + 1 - _viewDef->viewport.y1 );

	// the scissor may be smaller than the viewport for subviews

	// RB: (0, 0) starts in the upper left corner compared to OpenGL!
	// convert light scissor to from GL coordinates to DX
	GL_Scissor( viewDef->viewport.x1 + _viewDef->scissor.x1,
				viewDef->viewport.y2 - _viewDef->scissor.y2,
				_viewDef->scissor.x2 + 1 - _viewDef->scissor.x1,
				_viewDef->scissor.y2 + 1 - _viewDef->scissor.y1 );

	currentScissor = viewDef->scissor;
}
// RB end

/*
=========================================================================================

DEPTH BUFFER RENDERING

=========================================================================================
*/

/*
==================
idRenderBackend::FillDepthBufferGeneric
==================
*/
void idRenderBackend::FillDepthBufferGeneric( const drawSurf_t* const* drawSurfs, int numDrawSurfs )
{
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* drawSurf = drawSurfs[i];
		const idMaterial* shader = drawSurf->material;

		// translucent surfaces don't put anything in the depth buffer and don't
		// test against it, which makes them fail the mirror clip plane operation
		if( shader->Coverage() == MC_TRANSLUCENT )
		{
			continue;
		}

		// get the expressions for conditionals / color / texcoords
		const float* regs = drawSurf->shaderRegisters;

		// if all stages of a material have been conditioned off, don't do anything
		int stage = 0;
		for( ; stage < shader->GetNumStages(); stage++ )
		{
			const shaderStage_t* pStage = shader->GetStage( stage );
			// check the stage enable condition
			if( regs[ pStage->conditionRegister ] != 0 )
			{
				break;
			}
		}

		if( stage == shader->GetNumStages() )
		{
			continue;
		}

		// change the matrix if needed
		if( drawSurf->space != currentSpace )
		{
			RB_SetMVP( drawSurf->space->mvp );

			currentSpace = drawSurf->space;
		}

		uint64 surfGLState = depthFillMask;		// TRACK J ( WP-J17 ): 0 but in a multisampled main view's single-sampled prepass

		// set polygon offset if necessary
		if( shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
		{
			surfGLState |= GLS_POLYGON_OFFSET;
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
		}

		// subviews will just down-modulate the color buffer
		idVec4 color;
		if( shader->GetSort() == SS_SUBVIEW )
		{
			surfGLState |= GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS;
			color[0] = 1.0f;
			color[1] = 1.0f;
			color[2] = 1.0f;
			color[3] = 1.0f;
		}
		else
		{
			// others just draw black
			color[0] = 0.0f;
			color[1] = 0.0f;
			color[2] = 0.0f;
			color[3] = 1.0f;
		}

		renderLog.OpenBlock( shader->GetName(), colorMdGrey );

		bool drawSolid = false;
		if( shader->Coverage() == MC_OPAQUE )
		{
			drawSolid = true;
		}
		else if( shader->Coverage() == MC_PERFORATED )
		{
			// we may have multiple alpha tested stages
			// if the only alpha tested stages are condition register omitted,
			// draw a normal opaque surface
			bool didDraw = false;

			// perforated surfaces may have multiple alpha tested stages
			for( stage = 0; stage < shader->GetNumStages(); stage++ )
			{
				const shaderStage_t* pStage = shader->GetStage( stage );

				if( !pStage->hasAlphaTest )
				{
					continue;
				}

				// check the stage enable condition
				if( regs[ pStage->conditionRegister ] == 0 )
				{
					continue;
				}

				// if we at least tried to draw an alpha tested stage,
				// we won't draw the opaque surface
				didDraw = true;

				// set the alpha modulate
				color[3] = regs[ pStage->color.registers[3] ];

				// skip the entire stage if alpha would be black
				if( color[3] <= 0.0f )
				{
					continue;
				}

				uint64 stageGLState = surfGLState;

				// set privatePolygonOffset if necessary
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * pStage->privatePolygonOffset );
					stageGLState |= GLS_POLYGON_OFFSET;
				}

				GL_Color( color );

				idVec4 alphaTestValue( regs[ pStage->alphaTestRegister ] );
				// ---- TRACK J ( WP-J17 ): in a multisampled main view's prepass the alpha test becomes alpha to coverage ( a program
				// variant that sharpens the alpha to the edge, and the pipeline's coverage from it ), so the cut-out edges of grates
				// and foliage take MSAA's samples, and every later pass draws them depth-equal ----
				const bool alphaToCoverage = msaaActive && r_msaaAlphaToCoverage.GetBool() && shader->GetSort() != SS_SUBVIEW && alphaTestValue.x > 0.0f;
				if( alphaToCoverage )
				{
					stageGLState |= GLS_ALPHA_TO_COVERAGE;
				}
				// ---- END TRACK J ----
				GL_State( stageGLState );
				SetFragmentParm( RENDERPARM_ALPHA_TEST, alphaTestValue.ToFloatPtr() );

				if( alphaToCoverage )
				{
					// TRACK J ( WP-J17 )
					if( drawSurf->jointCache )
					{
						renderProgManager.BindShader_TextureVertexColorSkinnedA2C();
					}
					else
					{
						renderProgManager.BindShader_TextureVertexColorA2C();
					}
				}
				else if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_TextureVertexColorSkinned();
				}
				else
				{
					renderProgManager.BindShader_TextureVertexColor();
				}

				RB_SetVertexColorParms( SVC_IGNORE );

				// bind the texture
				GL_SelectTexture( 0 );
				pStage->texture.image->Bind();

				// set texture matrix and texGens
				PrepareStageTexturing( pStage, drawSurf );

				// must render with less-equal for Z-Cull to work properly
				assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

				// draw it
				DrawElementsWithCounters( drawSurf );

				// clean up
				FinishStageTexturing( pStage, drawSurf );

				// unset privatePolygonOffset if necessary
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
				}
			}

			if( !didDraw )
			{
				drawSolid = true;
			}
		}

		// draw the entire surface solid
		if( drawSolid )
		{
			if( shader->GetSort() == SS_SUBVIEW )
			{
				if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_ColorSkinned();
				}
				else
				{
					renderProgManager.BindShader_Color();
				}
				GL_Color( color );
				GL_State( surfGLState );
			}
			else
			{
				if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_DepthSkinned();
				}
				else
				{
					renderProgManager.BindShader_Depth();
				}
				GL_State( surfGLState | GLS_ALPHAMASK );
			}

			// must render with less-equal for Z-Cull to work properly
			assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

			// draw it
			DrawElementsWithCounters( drawSurf );
		}

		renderLog.CloseBlock();
	}

	SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );
}

/*
=====================
idRenderBackend::FillDepthBufferFast

Optimized fast path code.

If there are subview surfaces, they must be guarded in the depth buffer to allow
the mirror / subview to show through underneath the current view rendering.

Surfaces with perforated shaders need the full shader setup done, but should be
drawn after the opaque surfaces.

The bulk of the surfaces should be simple opaque geometry that can be drawn very rapidly.

If there are no subview surfaces, we could clear to black and use fast-Z rendering
on the 360.
=====================
*/
void idRenderBackend::FillDepthBufferFast( drawSurf_t** drawSurfs, int numDrawSurfs )
{
	if( numDrawSurfs == 0 )
	{
		return;
	}

	// if we are just doing 2D rendering, no need to fill the depth buffer
	if( viewDef->viewEntitys == NULL )
	{
		return;
	}

	//OPTICK_EVENT( "Render_FillDepthBufferFast" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_FillDepthBufferFast" );

	// TRACK J ( WP-J17 ): a multisampled main view's prepass is timed as a block of its own
	const renderLogMainBlock_t depthBlock = msaaActive ? MRB_MSAA_DEPTH : MRB_FILL_DEPTH_BUFFER;
	renderLog.OpenMainBlock( depthBlock );
	renderLog.OpenBlock( "Render_FillDepthBufferFast", colorBlue );

	// force MVP change on first surface
	currentSpace = NULL;

	// draw all the subview surfaces, which will already be at the start of the sorted list,
	// with the general purpose path
	GL_State( GLS_DEFAULT | depthFillMask );		// TRACK J ( WP-J17 ): the mask is 0 but in a multisampled main view's single-sampled prepass

	int	surfNum;
	for( surfNum = 0; surfNum < numDrawSurfs; surfNum++ )
	{
		if( drawSurfs[surfNum]->material->GetSort() != SS_SUBVIEW )
		{
			break;
		}

		FillDepthBufferGeneric( &drawSurfs[surfNum], 1 );
	}

	//puncho - stack (2R R4.3): one pointer for every surface of the view, from the back end's own list. It was taken
	// from the main thread's stack: half of its 1 MiB for a view of 65,536 surfaces. The list grows by doubling
	if( numDrawSurfs > perforatedScratch.Num() )
	{
		perforatedScratch.SetNum( idMath::CeilPowerOfTwo( Max( numDrawSurfs, 1024 ) ) );
	}
	const drawSurf_t** perforatedSurfaces = perforatedScratch.Ptr();
	int numPerforatedSurfaces = 0;

	// draw all the opaque surfaces and build up a list of perforated surfaces that
	// we will defer drawing until all opaque surfaces are done
	GL_State( GLS_DEFAULT | depthFillMask );		// TRACK J ( WP-J17 )

	const bool weaponFirst = r_depthOnlyPrepass.GetBool();
	const bool depthOnlyOpaque = weaponFirst
		&& ( ( msaaActive && msaaDepthOnlyEligible && globalFramebuffers.msaaDepthFBO != NULL )
			 || ( !msaaActive && depthFillMask == ( GLS_COLORMASK | GLS_ALPHAMASK ) && globalFramebuffers.hdrDepthFBO != NULL ) );
	Framebuffer* restoreFBO = Framebuffer::GetActiveFramebuffer();
	Framebuffer* depthOnlyFBO = msaaActive ? globalFramebuffers.msaaDepthFBO : globalFramebuffers.hdrDepthFBO;
	bool depthOnlyBound = false;

	auto drawOpaqueRun = [&]( int& idx, const drawSurf_t* surf, bool onlyWeapon )
	{
		if( depthOnlyOpaque && !depthOnlyBound )
		{
			depthOnlyFBO->Bind();
			ResetGraphicsStateCache();
			GL_State( GLS_DEFAULT );
			depthOnlyBound = true;
			currentSpace = NULL;
		}

		// set mvp matrix
		if( surf->space != currentSpace )
		{
			RB_SetMVP( surf->space->mvp );
			currentSpace = surf->space;
		}

		renderLog.OpenBlock( surf->material->GetName(), colorMdGrey );

		if( depthOnlyOpaque )
		{
			if( surf->jointCache )
			{
				renderProgManager.BindShader_DepthOnlySkinned();
			}
			else
			{
				renderProgManager.BindShader_DepthOnly();
			}
		}
		else
		{
			if( surf->jointCache )
			{
				renderProgManager.BindShader_DepthSkinned();
			}
			else
			{
				renderProgManager.BindShader_Depth();
			}
		}

		// must render with less-equal for Z-Cull to work properly
		assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

		// track F ( F7k ): with the next opaque surfaces of its static vertex block whose indexes touch, as one draw; no
		// material is compared because this loop sets no per-material state for an opaque surface ( the MVP of its space
		// and the depth shader only: review O2-S S-7 )
		vertCacheHandle_t runIndexCache = surf->indexCache;
		int runNumIndexes = surf->numIndexes;
		while( idx + 1 < numDrawSurfs )
		{
			const drawSurf_t* next = drawSurfs[ idx + 1 ];
			const materialCoverage_t nextCoverage = next->material->Coverage();
			if( nextCoverage == MC_TRANSLUCENT || nextCoverage == MC_PERFORATED
					|| ( weaponFirst && ( ( bool )next->space->weaponDepthHack != onlyWeapon ) )
					|| !RB_JoinTouching( surf, runIndexCache, runNumIndexes, next ) )
			{
				break;
			}
			idx++;
		}

		// draw it solid
		if( runNumIndexes != surf->numIndexes )
		{
			drawSurf_t joined = *surf;
			joined.indexCache = runIndexCache;
			joined.numIndexes = runNumIndexes;
			DrawElementsWithCounters( &joined );
		}
		else
		{
			DrawElementsWithCounters( surf );
		}

		renderLog.CloseBlock();
	};

	// M2: draw weaponDepthHack opaque surfaces first for early-Z occlusion of background world
	if( weaponFirst )
	{
		for( int wNum = surfNum; wNum < numDrawSurfs; wNum++ )
		{
			const drawSurf_t* surf = drawSurfs[ wNum ];
			const materialCoverage_t cov = surf->material->Coverage();
			if( !surf->space->weaponDepthHack || cov == MC_TRANSLUCENT || cov == MC_PERFORATED )
			{
				continue;
			}
			drawOpaqueRun( wNum, surf, true );
		}
	}

	// continue checking past the subview surfaces
	for( ; surfNum < numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[ surfNum ];
		const idMaterial* shader = surf->material;

		// translucent surfaces don't put anything in the depth buffer
		if( shader->Coverage() == MC_TRANSLUCENT )
		{
			continue;
		}
		if( shader->Coverage() == MC_PERFORATED )
		{
			// save for later drawing
			perforatedSurfaces[ numPerforatedSurfaces ] = surf;
			numPerforatedSurfaces++;
			continue;
		}
		if( weaponFirst && surf->space->weaponDepthHack )
		{
			continue;
		}

		drawOpaqueRun( surfNum, surf, false );
	}

	if( depthOnlyBound )
	{
		restoreFBO->Bind();
		ResetGraphicsStateCache();
		currentSpace = NULL;
		GL_State( GLS_DEFAULT | depthFillMask );
	}

	// draw all perforated surfaces with the general code path
	if( numPerforatedSurfaces > 0 )
	{
		const uint64 savedDepthFillMask = depthFillMask;
		if( depthOnlyOpaque && msaaActive )
		{
			// MSAA color was cleared to (0,0,0,1); mask color/alpha writes so A2C retains attachment 0 without color overwrite
			depthFillMask = GLS_COLORMASK | GLS_ALPHAMASK;
		}
		FillDepthBufferGeneric( perforatedSurfaces, numPerforatedSurfaces );
		depthFillMask = savedDepthFillMask;
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock( depthBlock );
}

/*
=========================================================================================

GENERAL INTERACTION RENDERING

=========================================================================================
*/

const int INTERACTION_TEXUNIT_BUMP			= 0;
const int INTERACTION_TEXUNIT_SPECULARMIX	= 1;
const int INTERACTION_TEXUNIT_BASECOLOR		= 2;

const int INTERACTION_TEXUNIT_FALLOFF		= 3;	// RB: also _brdfLut
const int INTERACTION_TEXUNIT_PROJECTION	= 4;	// RB: also SSAO render target
const int INTERACTION_TEXUNIT_SHADOWMAPS	= 5;
const int INTERACTION_TEXUNIT_JITTER		= 6;

const int INTERACTION_TEXUNIT_AMBIENT_CUBE1 = 7;
const int INTERACTION_TEXUNIT_SPECULAR_CUBE1 = 8;
const int INTERACTION_TEXUNIT_SPECULAR_CUBE2 = 9;
const int INTERACTION_TEXUNIT_SPECULAR_CUBE3 = 10;
const int INTERACTION_TEXUNIT_DEPTH_CUBE = 12;		//shared IBL binding layout uses SRVs t3/t4/t7/t8/t9/t10, t11 and t12 are free but 
													//skinned variant pulls in a joint buffer at StructuredBuffer_SRV(11)
const int INTERACTION_TEXUNIT_DEPTH_CUBE2 = 13;		
const int INTERACTION_TEXUNIT_DEPTH_CUBE3 = 14;		//13 and 14 are inter-probe distances

// ---- WP-DL0/1 ( Wave 3D ): Layer-B / decalProj textures bound in Set 1 at t30..t32 ----
const int INTERACTION_TEXUNIT_BUMP2			= 16;
const int INTERACTION_TEXUNIT_SPECULAR2		= 17;
const int INTERACTION_TEXUNIT_DIFFUSE2		= 18;

/*
==================
idRenderBackend::SetupInteractionStage
==================
*/
void idRenderBackend::SetupInteractionStage( const shaderStage_t* surfaceStage, const float* surfaceRegs, const float lightColor[4],
		idVec4 matrix[2], float color[4] )
{

	if( surfaceStage->texture.hasMatrix )
	{
		matrix[0][0] = surfaceRegs[surfaceStage->texture.matrix[0][0]];
		matrix[0][1] = surfaceRegs[surfaceStage->texture.matrix[0][1]];
		matrix[0][2] = 0.0f;
		matrix[0][3] = surfaceRegs[surfaceStage->texture.matrix[0][2]];

		matrix[1][0] = surfaceRegs[surfaceStage->texture.matrix[1][0]];
		matrix[1][1] = surfaceRegs[surfaceStage->texture.matrix[1][1]];
		matrix[1][2] = 0.0f;
		matrix[1][3] = surfaceRegs[surfaceStage->texture.matrix[1][2]];

		// we attempt to keep scrolls from generating incredibly large texture values, but
		// center rotations and center scales can still generate offsets that need to be > 1
		if( matrix[0][3] < -40.0f || matrix[0][3] > 40.0f )
		{
			matrix[0][3] -= idMath::Ftoi( matrix[0][3] );
		}
		if( matrix[1][3] < -40.0f || matrix[1][3] > 40.0f )
		{
			matrix[1][3] -= idMath::Ftoi( matrix[1][3] );
		}
	}
	else
	{
		matrix[0][0] = 1.0f;
		matrix[0][1] = 0.0f;
		matrix[0][2] = 0.0f;
		matrix[0][3] = 0.0f;

		matrix[1][0] = 0.0f;
		matrix[1][1] = 1.0f;
		matrix[1][2] = 0.0f;
		matrix[1][3] = 0.0f;
	}

	if( color != NULL )
	{
		for( int i = 0; i < 4; i++ )
		{
			// clamp here, so cards with a greater range don't look different.
			// we could perform overbrighting like we do for lights, but
			// it doesn't currently look worth it.
			color[i] = idMath::ClampFloat( 0.0f, 1.0f, surfaceRegs[surfaceStage->color.registers[i]] ) * lightColor[i];
		}
	}
}

/*
=================
idRenderBackend::DrawSingleInteraction
=================
*/
// ---- TRACK K ( WP-K4 ): a material the keyword "ssr" may take ( Material.cpp drops it otherwise ): one bump stage, one
// interaction. ssrCensus counts only such materials, as if each had the word ----
static bool R_SsrOneInteraction( const idMaterial* material )
{
	int counts[3] = { 0, 0, 0 };
	for( int i = 0; i < material->GetNumStages(); i++ )
	{
		const stageLighting_t lighting = material->GetStage( i )->lighting;
		counts[0] += ( lighting == SL_BUMP ) ? 1 : 0;
		counts[1] += ( lighting == SL_DIFFUSE ) ? 1 : 0;
		counts[2] += ( lighting == SL_SPECULAR ) ? 1 : 0;
	}
	return counts[0] <= 1 && counts[1] <= 1 && counts[2] <= 1;
}
// ---- TRACK K end ----

// ---- WP-RETRO ( Wave 1A ): the material's three retro parms packed into one float32 for rpDiffuseModifier.w:
// w7 in bits 0..6, f7 in 7..13, d7 in 14..20 ( [1 .. 2,097,151], exact in IEEE-754 float32; the shaders decode it
// with RetroDecodeParms, BRDF.inc.hlsl ). A draw without the lobe keeps 0 there: the shaders trigger on w >= 1 ----
static float RB_PackRetroParms( const idMaterial* mat )
{
	const int w7 = idMath::ClampInt( 1, 127, idMath::Ftoi( mat->GetRetroWeight() * 127.0f + 0.5f ) );
	const int f7 = idMath::ClampInt( 0, 127, idMath::Ftoi( mat->GetRetroFalloff() * 127.0f + 0.5f ) );
	const int d7 = idMath::ClampInt( 0, 127, idMath::Ftoi( mat->GetRetroDispersion() * 127.0f + 0.5f ) );
	const uint32 pack = ( uint32 )w7 | ( ( uint32 )f7 << 7 ) | ( ( uint32 )d7 << 14 );
	return ( float )pack; // [1 .. 2,097,151], exact in IEEE-754 float32
}
// ---- END WP-RETRO ----

// ---- WP-DROP-LEGACY-PBR: treat NULL, _black, _defaultRmao, and defaulted missing textures as non-specular fallback ----
static ID_INLINE bool R_IsFallbackSpecular( const idImage* img )
{
	return img == NULL || img == globalImages->blackImage || img == globalImages->defaultRmaoImage || img->IsDefaulted();
}

// ---- WP-BC7-SLOTS ( Stage 2 ): r_materialSlots, latched per 3D view in DrawViewInternal beside shadingRetroView. It gates
// the diffuseSlot / specSlot lobes only: a material whose RMAO.g is not metalness ( HasRepurposedSpecG ) still takes _ext
// and the blanket scalar metal ( rpShading.z bit 14 ) with it off, and HasMaterialSlots keeps it off the fast paths ----
static bool shadingMaterialSlotsView = true;
// ---- END WP-BC7-SLOTS ----

// ---- WP-R0 ( Wave 1A ): keep G-buffer normal blending and skipped-draw counting uniform across the stage loop ----
static bool RB_InteractionWillDraw( const drawInteraction_t* din )
{
	if( din->bumpImage == NULL )
	{
		return false;
	}
	const idImage* diffImg = din->diffuseImage;
	const idImage* specImg = din->specularImage;
	idVec4 specCol = din->specularColor;
	if( r_skipDiffuse.GetInteger() == 3 )
	{
		diffImg = globalImages->redClayImage;
		specImg = globalImages->plasticSpecImage;
		specCol = colorWhite;
	}
	else if( r_skipDiffuse.GetInteger() == 2 )
	{
		diffImg = globalImages->whiteImage;
	}
	else if( diffImg == NULL || r_skipDiffuse.GetInteger() > 0 )
	{
		diffImg = globalImages->blackDiffuseImage;
	}
	if( R_IsFallbackSpecular( specImg ) || r_skipSpecular.GetBool() || ( din->vLight && din->vLight->lightShader->IsAmbientLight() ) )
	{
		specImg = globalImages->defaultRmaoImage;
		specCol.Zero();
	}
	const bool diffuseIsBlack = ( diffImg == globalImages->blackImage )
								|| ( ( din->diffuseColor[0] <= 0 ) && ( din->diffuseColor[1] <= 0 ) && ( din->diffuseColor[2] <= 0 ) );
	const bool specularIsBlack = R_IsFallbackSpecular( specImg )
								 || ( ( specCol[0] <= 0 ) && ( specCol[1] <= 0 ) && ( specCol[2] <= 0 ) );
	return !( diffuseIsBlack && specularIsBlack );
}

bool idRenderBackend::IsComplementVertexBlend( const idMaterial* mat, const float* regs, const idVec4& diffuseColor, const idVec4& specularColor )
{
	// Fast pre-check: only SL_DIFFUSE / SL_SPECULAR stages set sim.vertexColor, and returning true requires
	// both an SVC_MODULATE and an SVC_INVERSE_MODULATE stage. Skip the full stage simulation for ordinary materials.
	const int numStages = mat->GetNumStages();
	bool hasModulate = false;
	bool hasInverse = false;
	for( int s = 0; s < numStages; s++ )
	{
		const shaderStage_t* st = mat->GetStage( s );
		if( st->lighting != SL_DIFFUSE && st->lighting != SL_SPECULAR )
		{
			continue;
		}
		if( st->vertexColor == SVC_MODULATE )
		{
			hasModulate = true;
		}
		else if( st->vertexColor == SVC_INVERSE_MODULATE )
		{
			hasInverse = true;
		}
		if( hasModulate && hasInverse )
		{
			break;
		}
	}
	if( !hasModulate || !hasInverse )
	{
		return false;
	}

	drawInteraction_t sim = {};
	sim.diffuseColor.Set( 1.0f, 1.0f, 1.0f, 1.0f );
	sim.specularColor.Set( 0.0f, 0.0f, 0.0f, 0.0f );
	sim.vertexColor = SVC_IGNORE;

	int drawnCount = 0;
	bool sawModulate = false;
	bool sawInverse = false;
	bool allComplement = true;

	auto flushSim = [&]()
	{
		if( !RB_InteractionWillDraw( &sim ) )
		{
			return;
		}
		drawnCount++;
		if( sim.vertexColor == SVC_MODULATE )
		{
			sawModulate = true;
		}
		else if( sim.vertexColor == SVC_INVERSE_MODULATE )
		{
			sawInverse = true;
		}
		else
		{
			allComplement = false;
		}
	};

	for( int s = 0; s < mat->GetNumStages(); s++ )
	{
		const shaderStage_t* st = mat->GetStage( s );
		if( !regs[ st->conditionRegister ] )
		{
			continue;
		}
		switch( st->lighting )
		{
			case SL_BUMP:
				if( sim.bumpImage != NULL )
				{
					flushSim();
				}
				sim.bumpImage = st->texture.image;
				sim.diffuseImage = NULL;
				sim.specularImage = NULL;
				sim.specularColor.Zero();
				break;
			case SL_DIFFUSE:
				if( sim.diffuseImage != NULL )
				{
					flushSim();
				}
				sim.diffuseImage = st->texture.image;
				sim.vertexColor = st->vertexColor;
				SetupInteractionStage( st, regs, diffuseColor.ToFloatPtr(), sim.diffuseMatrix, sim.diffuseColor.ToFloatPtr() );
				break;
			case SL_SPECULAR:
				if( sim.specularImage != NULL )
				{
					flushSim();
				}
				sim.specularImage = st->texture.image;
				sim.vertexColor = st->vertexColor;
				SetupInteractionStage( st, regs, specularColor.ToFloatPtr(), sim.specularMatrix, sim.specularColor.ToFloatPtr() );
				break;
			default:
				break;
		}
	}
	flushSim();
	return drawnCount == 2 && allComplement && sawModulate && sawInverse;
}

void idRenderBackend::SetGBufferInteractionState( const drawInteraction_t& din, bool gbufNormalFix, bool hasComplementBlend, int& gbufInteractionNum )
{
	const bool willDraw = RB_InteractionWillDraw( &din );
#if BLEND_NORMALS
	if( gbufNormalFix )
	{
		if( willDraw )
		{
			// interaction 0 always overwrites the G-buffer clear; only a complementary
			// vertex-blend surface adds its later interactions ( the shader weights them )
			GL_State( ( gbufInteractionNum == 0 || !hasComplementBlend )
				? ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL )
				: ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL ) );
		}
	}
	else if( din.vertexColor == SVC_IGNORE )
	{
		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
	}
	else
	{
		// RB: this is a bit hacky: use additive blending to blend the normals
		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
	}
#endif
	if( !gbufNormalFix || willDraw )
	{
		gbufInteractionNum++;
	}
}
// ---- END WP-R0 ----

// ---- WP-R6 ( Wave 3A ): centralize RGBA8 bent-normal format check and safe projection binding ----
static bool R_AoImageIsRgba8()
{
	if( globalImages == NULL || globalImages->ambientOcclusionImage[0] == NULL )
	{
		return false;
	}
	const nvrhi::ITexture* aoTex = ( const nvrhi::ITexture* )globalImages->ambientOcclusionImage[0]->GetTextureID();
	return ( aoTex != nullptr && aoTex->getDesc().format == nvrhi::Format::RGBA8_UNORM );
}

static bool R_ShouldUseBentAo( const viewDef_t* viewDef, bool gtaoBentNormalForView, bool aoImageIsRgba8 )
{
	return gtaoBentNormalForView && aoImageIsRgba8 && r_useSSAO.GetBool()
		&& !( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE ) )
		&& !viewDef->isSubview;
}

static void R_BindProjectionAoOrWhite( const viewDef_t* viewDef, int ambientFlags, bool aoImageIsRgba8, bool depthHacked = false )
{
	const bool useBentAo = ( ( ambientFlags & 256 ) != 0 );
	// DrawGtao skips subviews, so subviews must never bind stale main-view _ao0 even in R8_UNORM mode ( r_gtaoBentNormal 0 ).
	// F1: weapon / depth-hacked surfaces must never read _ao0 either.
	if( depthHacked || !r_useSSAO.GetBool() || viewDef->isSubview || ( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE ) ) || ( !useBentAo && aoImageIsRgba8 ) )
	{
		globalImages->whiteImage->Bind();
	}
	else
	{
		globalImages->ambientOcclusionImage[0]->Bind();
	}
}
// ---- END WP-R6 ----

static uint64 R_MaterialCullBits( const idMaterial* surfaceMaterial )
{
	switch( surfaceMaterial->GetCullType() )
	{
		case CT_TWO_SIDED:
			return GLS_CULL_TWOSIDED;
		case CT_BACK_SIDED:
			return GLS_CULL_BACKSIDED;
		case CT_FRONT_SIDED:
		default:
			return GLS_CULL_FRONTSIDED;
	}
}

static bool R_PprTranslucentSurf( const drawSurf_t* surf, bool pprTransActive )
{
	return pprTransActive && surf != NULL && surf->material != NULL
		   && surf->material->Coverage() == MC_TRANSLUCENT
		   && surf->material->GetSort() >= SS_FAR
		   && surf->material->TestMaterialFlag( MF_PPR )
		   && surf->pprPanelId >= 1 && surf->pprPanelId <= PPR_MAX_PLANES
		   && surf->space != NULL && !surf->space->weaponDepthHack
		   && surf->space->modelDepthHack == 0.0f;
}

// ---- WP-DL0/1 ( Wave 3D ): One-pass Forward+ & G-buffer dual-layer activation & Layer-B parms ----
static bool R_DualLayerDrawActive( const viewDef_t* viewDef, const drawSurf_t* surf, bool& outIsDecalProj, const decalProjRuntime_t*& outDecalRuntime )
{
	outIsDecalProj = false;
	outDecalRuntime = NULL;
	if( !r_dualLayerPbr.GetBool() || viewDef == NULL || viewDef->isSubview )
	{
		return false;
	}
	if( ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
	{
		return false;
	}
	const lightListView_t* llv = viewDef->lightListView;
	if( !viewDef->listsBuilt || llv == NULL || !llv->lists )
	{
		return false;
	}
	if( surf == NULL || surf->jointCache != 0 || surf->material == NULL )
	{
		return false;
	}
	const idMaterial* mat = surf->material;
	if( mat->Coverage() == MC_TRANSLUCENT || mat->Deform() != DFRM_NONE )
	{
		return false;
	}
	if( !( llv->allMaterials || mat->TestMaterialFlag( MF_FORWARD ) ) )
	{
		return false;
	}
	const bool eligible = llv->expandMaterials ? mat->CanForwardList() : ( mat->GetFastPathBumpImage() != NULL );
	if( !eligible )
	{
		return false;
	}
	if( mat->TestMaterialFlag( MF_DUAL_LAYER ) )
	{
		return true;
	}
	if( r_decalBrushBlend.GetBool() && ( surf->surfFlags & SURF_FLAG_DECAL_PROJ ) != 0
			&& surf->decalProjId != 0 && viewDef->decalProjRuntimes != NULL
			&& ( int )surf->decalProjId <= viewDef->numDecalProjRuntimes )
	{
		outIsDecalProj = true;
		outDecalRuntime = &viewDef->decalProjRuntimes[ ( int )surf->decalProjId - 1 ];
		return true;
	}
	return false;
}

void idRenderBackend::SetupDualLayerParms( const drawInteraction_t* din, bool isDecalProj, const decalProjRuntime_t* rt, bool useSsr )
{
	const float lightScale = R_LightScaleForView( viewDef );
	const bool hasRmaodA = ( din->specularImage != NULL && din->specularImage->GetUsage() == TD_SPECULAR_PBR_RMAOD );

	idImage* bumpB = globalImages->flatNormalMap;
	idImage* specB = globalImages->defaultRmaoImage;
	idImage* diffB = globalImages->whiteImage;
	idVec4 diffModB( lightScale, lightScale, lightScale, 0.15f );
	idVec4 specModB( 0.0f, 0.0f, 0.0f, 0.0f );
	idVec4 bumpS( 1.0f, 0.0f, 0.0f, 0.0f );
	idVec4 bumpT( 0.0f, 1.0f, 0.0f, 0.0f );
	idVec4 diffS( 1.0f, 0.0f, 0.0f, 0.0f );
	idVec4 diffT( 0.0f, 1.0f, 0.0f, 0.0f );

	uint32 dlFlags = 0u;
	if( useSsr )
	{
		dlFlags |= 2u;
	}
	if( hasRmaodA )
	{
		dlFlags |= 16u;
	}

	if( isDecalProj && rt != NULL )
	{
		bumpB = ( rt->bumpImage != NULL ) ? rt->bumpImage : globalImages->flatNormalMap;
		specB = ( rt->specularImage != NULL ) ? rt->specularImage : globalImages->defaultRmaoImage;
		diffB = ( rt->diffuseImage != NULL ) ? rt->diffuseImage : globalImages->whiteImage;

		const uint32 opacityByte = ( uint32 )idMath::Ftoi( idMath::ClampFloat( 0.0f, 1.0f, rt->opacity ) * 255.0f + 0.5f );
		dlFlags |= ( opacityByte & 255u ) << 8u;
		dlFlags |= ( ( uint32 )rt->decalMode & 3u ) << 16u;

		diffModB.Set( rt->diffuseColor.x * lightScale, rt->diffuseColor.y * lightScale, rt->diffuseColor.z * lightScale, -rt->heightSharpness );
		specModB.Set( rt->specularColor.x * lightScale, rt->specularColor.y * lightScale, rt->specularColor.z * lightScale, 0.0f );
		bumpS = rt->sPlane;
		bumpT = rt->tPlane;
		diffS = rt->farFadePlane;
		diffT.Set( rt->projNormal.x, rt->projNormal.y, rt->projNormal.z, rt->invFadeDepth );
	}
	else if( din->surf != NULL && din->surf->material != NULL )
	{
		const idMaterial::dualLayer_t* dl = din->surf->material->GetDualLayer();
		if( dl != NULL )
		{
			bumpB = ( dl->bumpImage != NULL ) ? dl->bumpImage : globalImages->flatNormalMap;
			specB = ( dl->specularImage != NULL ) ? dl->specularImage : globalImages->defaultRmaoImage;
			diffB = ( dl->diffuseImage != NULL ) ? dl->diffuseImage : globalImages->whiteImage;

			if( dl->blendFromRed )
			{
				dlFlags |= 4u;
			}
			const uint32 biasByte = ( uint32 )idMath::Ftoi( idMath::ClampFloat( 0.0f, 1.0f, dl->heightBias * 0.5f + 0.5f ) * 255.0f + 0.5f );
			dlFlags |= ( biasByte & 255u ) << 8u;

			diffModB.Set( dl->diffuseColor.x * lightScale, dl->diffuseColor.y * lightScale, dl->diffuseColor.z * lightScale, dl->heightSharpness );
			specModB.Set( dl->specularColor.x * lightScale, dl->specularColor.y * lightScale, dl->specularColor.z * lightScale, 0.0f );
			bumpS = dl->bumpMatrix[0];
			bumpT = dl->bumpMatrix[1];
			diffS = dl->diffuseMatrix[0];
			diffT = dl->diffuseMatrix[1];
		}
	}

	if( R_IsFallbackSpecular( specB ) )
	{
		specB = globalImages->defaultRmaoImage;
		specModB.x = specModB.y = specModB.z = 0.0f;
	}

	// Bind ( lazy-load ) Layer-B images before deriving format bits: GetOpts().format / colorFormat are only valid once loaded
	GL_SelectTexture( INTERACTION_TEXUNIT_BUMP2 );
	bumpB->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR2 );
	specB->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_DIFFUSE2 );
	diffB->Bind();

	// Derive Layer-B format bits from the live image: BC7_SRGB ( hardware-linearized ) diffuse vs YCoCg-DXT5 vs plain RGBA sRGB
	// ( omitted or _white/_black diffuse is plain RGBA )
	if( specB->GetUsage() == TD_SPECULAR_PBR_RMAOD )
	{
		dlFlags |= 1u;
	}
	if( diffB->GetOpts().format == FMT_BC7_SRGB )
	{
		dlFlags |= 64u;
	}
	else if( diffB->GetOpts().colorFormat == CFM_YCOCG_DXT5 )
	{
		dlFlags |= 32u;
	}
	specModB.w = ( float )dlFlags;

	SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMODIFIER, diffModB.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_LAYERB_SPECULARMODIFIER, specModB.ToFloatPtr() );
	SetVertexParm( RENDERPARM_LAYERB_BUMPMATRIX_S, bumpS.ToFloatPtr() );
	SetVertexParm( RENDERPARM_LAYERB_BUMPMATRIX_T, bumpT.ToFloatPtr() );
	SetVertexParm( RENDERPARM_LAYERB_DIFFUSEMATRIX_S, diffS.ToFloatPtr() );
	SetVertexParm( RENDERPARM_LAYERB_DIFFUSEMATRIX_T, diffT.ToFloatPtr() );
}
// ---- END WP-DL0/1 ----

// Wave 9 (seg_17 M1): scale weight-space probe specular early-cull threshold by the brightest active bound probe's
// L2 radiance luminance upper bound (from viewDef->probeGuardSH, already folded on CPU in R_FindClosestEnvironmentProbes),
// clamped below at 1.0 so dim probes never loosen the cull while bright HDR probes stay bounded in linear output units.
static float R_ComputeProbeCullThreshold( const viewDef_t* viewDef )
{
	if( viewDef == NULL || ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 || r_probeReflectionDim.GetInteger() == 2 )
	{
		return 0.0f;
	}
	const float baseThresh = r_probeSpecularCullThreshold.GetFloat();
	if( !( baseThresh > 0.0f ) )
	{
		return 0.0f;
	}
	// probeGuardSH[0..8][p] stores probe p's Rec. 709 radiance luminance SH folded by diffuse band factors
	// (1, 2/3, 1/4) and basis constants. Undo the diffuse band factors (1, 3/2, 4) and multiply by each
	// monomial's sphere maximum (1, 1, 1, 1, 0.5, 0.5, 2, 0.5, 1) to upper-bound the L2 radiance luminance.
	static const float shRadianceMaxScale[9] = { 1.0f, 1.5f, 1.5f, 1.5f, 2.0f, 2.0f, 8.0f, 2.0f, 4.0f };
	float maxProbeLum = 1.0f;
	for( int p = 0; p < 3; p++ )
	{
		if( viewDef->radianceImageBlends[p] > 0.0f && viewDef->probeGuardSH[p][3] > 0.0f )
		{
			float lumBound = Max( 0.0f, viewDef->probeGuardSH[0][p] );
			for( int j = 1; j < 9; j++ )
			{
				lumBound += idMath::Fabs( viewDef->probeGuardSH[j][p] ) * shRadianceMaxScale[j];
			}
			if( IsValid( lumBound ) && lumBound > maxProbeLum )
			{
				maxProbeLum = lumBound;
			}
		}
	}
	return baseThresh / maxProbeLum;
}

void idRenderBackend::DrawSingleInteraction( drawInteraction_t* din, bool useFastPath, bool useIBL, bool setInteractionShader )
{
	// ---- WP-RETRO ( Wave 1A ): this draw carries the retro lobe: the view's switch, the material's word and a
	// non-zero weight ( the fast-path exclusions in RenderInteractions and AmbientPass keep tagged surfaces off
	// the fast path under the same test, so a fast-path draw never takes it ) ----
	const bool drawRetro = ( useIBL || setInteractionShader ) && shadingRetroView && din->surf != NULL && din->surf->material != NULL
		&& din->surf->material->TestMaterialFlag( MF_RETROREFLECTIVE ) && din->surf->material->GetRetroWeight() > 0.0f;
	// ---- END WP-RETRO ----
	// ---- WP-BC7-SLOTS ( Stage 2 ): the material's metallic / diffuseSlot / specSlot ( the fast paths never carry one:
	// RenderInteractions and AmbientPass keep HasMaterialSlots materials off them ) ----
	const idMaterial* slotsMat = ( din->surf != NULL ) ? din->surf->material : NULL;
	const bool matHasDiffuseSlot = ( slotsMat != NULL && slotsMat->GetDiffuseSlotMode() != DIFFUSE_SLOT_NONE );
	const bool matHasRepurposedSpecG = ( slotsMat != NULL && slotsMat->HasRepurposedSpecG() );
	// a G-buffer roughness draw that reads BaseColor for the slots: wear's .a mask shifts the roughness it writes ( and the
	// census rows read albedo for every slot material )
	const bool slotsBaseColorInGbuffer = ssrRoughSurf && slotsMat != NULL
										 && ( ( shadingMaterialSlotsView && slotsMat->GetDiffuseSlotMode() == DIFFUSE_SLOT_WEAR )
											  || ( ssrCensusView && slotsMat->HasMaterialSlots() ) );
	// ---- END WP-BC7-SLOTS ----
	// ---- WP-PPR2 ( Wave 3C ): translucent planar PPR surface ( lit or unlit dielectric glass/water ) ----
	const bool pprTransSurf = useIBL && !setInteractionShader && forwardTranslucent && pprTranslucentReady
							  && !r_skipSpecular.GetBool() && R_PprTranslucentSurf( din->surf, true );
	const bool pprHasSpecStage = !R_IsFallbackSpecular( din->specularImage );
	// ---- END WP-PPR2 ----
	// ---- WP-DL0/1 ( Wave 3D ): dual-layer Form (c) & func_decal brush blending ----
	const bool gbufferOnly = !useIBL && !setInteractionShader;
	bool dlIsDecalProj = false;
	const decalProjRuntime_t* dlRuntime = NULL;
	const bool dualLayerActive = !setInteractionShader && !forwardTranslucent
		&& !( gbufferOnly && ssrCensusView )
		&& R_DualLayerDrawActive( viewDef, din->surf, dlIsDecalProj, dlRuntime );
	// ---- END WP-DL0/1 ----

	idVec4 fastSavedSpecMod;
	bool fastRestoreSpecMod = false;
	if( useFastPath )
	{
		if( R_IsFallbackSpecular( din->specularImage ) || r_skipSpecular.GetBool() || ( din->vLight && din->vLight->lightShader->IsAmbientLight() ) )
		{
			din->specularImage = globalImages->defaultRmaoImage;
			memcpy( fastSavedSpecMod.ToFloatPtr(), renderProgManager.GetUniformValue( RENDERPARM_SPECULARMODIFIER ), sizeof( idVec4 ) );
			SetFragmentParm( RENDERPARM_SPECULARMODIFIER, vec4_zero.ToFloatPtr() );
			fastRestoreSpecMod = true;
		}
	}
	else
	{
		if( din->bumpImage == NULL )
		{
			if( !pprTransSurf && !dualLayerActive )
			{
				// stage wasn't actually an interaction
				return;
			}
			din->bumpImage = globalImages->flatNormalMap;
			din->bumpMatrix[0].Set( 1.0f, 0.0f, 0.0f, 0.0f );
			din->bumpMatrix[1].Set( 0.0f, 1.0f, 0.0f, 0.0f );
		}
		if( din->diffuseImage == NULL )
		{
			din->diffuseMatrix[0].Set( 1.0f, 0.0f, 0.0f, 0.0f );
			din->diffuseMatrix[1].Set( 0.0f, 1.0f, 0.0f, 0.0f );
		}
		if( din->specularImage == NULL )
		{
			din->specularMatrix[0].Set( 1.0f, 0.0f, 0.0f, 0.0f );
			din->specularMatrix[1].Set( 0.0f, 1.0f, 0.0f, 0.0f );
			din->specularColor.Zero();
		}

		if( r_pbrDebug.GetInteger() != 0 && !gbufferOnly )
		{
			const textureUsage_t dbgSpecUsage = ( din->specularImage != NULL ) ? din->specularImage->GetUsage() : TD_SPECULAR;
			const bool hasAuthoredPbr = !R_IsFallbackSpecular( din->specularImage )
										&& ( dbgSpecUsage == TD_SPECULAR_PBR_RMAO || dbgSpecUsage == TD_SPECULAR_PBR_RMAOD );
			din->diffuseImage = globalImages->whiteImage;
			din->diffuseColor = hasAuthoredPbr ? idVec4( 0.0f, 1.0f, 0.0f, 1.0f ) : idVec4( 1.0f, 0.0f, 0.0f, 1.0f );
		}
		else if( r_skipDiffuse.GetInteger() == 3 )
		{
			// RB: for testing specular aliasing
			din->diffuseImage = globalImages->redClayImage;
			din->specularImage = globalImages->plasticSpecImage;
			din->specularColor = colorWhite;
		}
		else if( r_skipDiffuse.GetInteger() == 2 )
		{
			din->diffuseImage = globalImages->whiteImage;
		}
		else if( din->diffuseImage == NULL || r_skipDiffuse.GetInteger() > 0 )
		{
			din->diffuseImage = globalImages->blackDiffuseImage;
		}
		if( R_IsFallbackSpecular( din->specularImage ) || r_skipSpecular.GetBool() || ( din->vLight && din->vLight->lightShader->IsAmbientLight() ) )
		{
			din->specularImage = globalImages->defaultRmaoImage;
			din->specularColor.Zero();
		}
		if( r_skipBump.GetBool() )
		{
			din->bumpImage = globalImages->flatNormalMap;
		}

		// if we wouldn't draw anything, don't call the Draw function
		const bool diffuseIsBlack = ( din->diffuseImage == globalImages->blackImage )
									|| ( ( din->diffuseColor[0] <= 0 ) && ( din->diffuseColor[1] <= 0 ) && ( din->diffuseColor[2] <= 0 ) );
		const bool specularIsBlack = R_IsFallbackSpecular( din->specularImage )
									 || ( ( din->specularColor[0] <= 0 ) && ( din->specularColor[1] <= 0 ) && ( din->specularColor[2] <= 0 ) );
		if( diffuseIsBlack && specularIsBlack && !pprTransSurf && !dualLayerActive )
		{
			return;
		}

		const bool optGbuffer = gbufferOnly && r_stagePassOptimize.GetBool();

		// bump matrix
		SetVertexParm( RENDERPARM_BUMPMATRIX_S, din->bumpMatrix[0].ToFloatPtr() );
		SetVertexParm( RENDERPARM_BUMPMATRIX_T, din->bumpMatrix[1].ToFloatPtr() );

		if( !optGbuffer || dualLayerActive || ( ssrRoughSurf && ssrCensusView ) || slotsBaseColorInGbuffer )	// WP-BC7-SLOTS: slotsBaseColorInGbuffer
		{
			// diffuse matrix
			SetVertexParm( RENDERPARM_DIFFUSEMATRIX_S, din->diffuseMatrix[0].ToFloatPtr() );
			SetVertexParm( RENDERPARM_DIFFUSEMATRIX_T, din->diffuseMatrix[1].ToFloatPtr() );
			// ---- WP-RETRO ( Wave 1A ): rpDiffuseModifier.w carries the retro lobe's packed parms ( or 0: the
			// shaders trigger on w >= 1, and din->diffuseColor enters with w == 1, so every draw must clear it ) ----
			idVec4 diffMod = din->diffuseColor;
			diffMod[3] = drawRetro ? RB_PackRetroParms( din->surf->material ) : 0.0f;
			SetFragmentParm( RENDERPARM_DIFFUSEMODIFIER, diffMod.ToFloatPtr() );
			// ---- END WP-RETRO ----
		}

		if( !optGbuffer || ssrRoughSurf || dualLayerActive )
		{
			// specular matrix
			SetVertexParm( RENDERPARM_SPECULARMATRIX_S, din->specularMatrix[0].ToFloatPtr() );
			SetVertexParm( RENDERPARM_SPECULARMATRIX_T, din->specularMatrix[1].ToFloatPtr() );

			// ---- MS ( A2 ) ----
			idVec4 specMod = din->specularColor;
			specMod[3] = ( !specularIsBlack && din->surf != NULL && din->surf->material != NULL ) ? din->surf->material->GetAnisotropy() : 0.0f;
			SetFragmentParm( RENDERPARM_SPECULARMODIFIER, specMod.ToFloatPtr() );
			// ---- END MS ----
		}

		if( optGbuffer )
		{
			if( din->vertexColor != SVC_IGNORE || prevFillGbufferSvc != SVC_IGNORE )
			{
				RB_SetVertexColorParms( din->vertexColor );
				prevFillGbufferSvc = din->vertexColor;
			}
		}
		else
		{
			RB_SetVertexColorParms( din->vertexColor );
		}
	}

	const textureUsage_t specUsage = din->specularImage->GetUsage();

	// ---- TRACK K ( WP-K4 ): a G-buffer draw of a material with the keyword "ssr" in a view that traces reflections ( or of
	// any lit material in an ssrCensus view ) takes the ROUGHNESS program in place of the plain one AmbientPass bound: the
	// forward's PBR choice, the view's shading set ( an anisotropic draw's _ext twin reads the view's switches, so its
	// roughness is the set's ). The census rows take the light-grid choice and the material's slot in rpLocalLightOrigin,
	// which the IBL draws set for themselves; it is put back after the draw ----
	idVec4 ssrSavedLane;
	if( dualLayerActive && gbufferOnly )
	{
		renderProgManager.BindShader_GBufferDual( ssrRoughSurf );
		memcpy( ssrSavedLane.ToFloatPtr(), renderProgManager.GetUniformValue( RENDERPARM_LOCALLIGHTORIGIN ), sizeof( idVec4 ) );
		const bool pprOpaqueSurf = pprOpaqueView && din->surf != NULL && din->surf->material != NULL
									 && din->surf->material->TestMaterialFlag( MF_PPR )
									 && din->surf->material->Coverage() != MC_TRANSLUCENT
									 && din->surf->pprPanelId >= 1 && din->surf->pprPanelId <= PPR_MAX_PLANES
									 && din->surf->space != NULL && !din->surf->space->weaponDepthHack
									 && din->surf->space->modelDepthHack == 0.0f;
		const bool ssrGridSurf = din->surf->area != NULL && r_useLightGrid.GetBool();
		idVec4 lane = ssrSavedLane;
		lane[0] = ssrGridSurf ? 1.0f : 0.0f;
		lane[3] = pprOpaqueSurf ? 1.0f : 0.0f;
		renderProgManager.SetUniformValue( RENDERPARM_LOCALLIGHTORIGIN, lane.ToFloatPtr() );
	}
	else if( ssrRoughSurf && gbufferOnly )
	{
		int ssrSet = shadingExtView ? 1 : ( shadingDefView ? 2 : 0 );
		// ---- WP-R0 ( Wave 1A ): an anisotropic "ssr" draw takes the _xset row too, so the
		// G-buffer's bent normal matches the forward's MS_LIVE one ( ssr_gbuffer.ps.hlsl ) ----
		if( r_gbufferNormalFix.GetBool() && shadingAnisoView && din->surf != NULL && din->surf->material != NULL
			&& din->surf->material->GetAnisotropy() != 0.0f && ssrSet != 1 )
		{
			ssrSet = 1;
		}
		// ---- END WP-R0 ----
		// ---- WP-BC7-SLOTS ( Stage 2 ): a material with metallic / diffuseSlot / specSlot writes its G-buffer roughness
		// and metalness through the _ext row's material_slots path ( wear's roughness shift, the blanket metal ), as its
		// forward _ext draw does ----
		if( din->surf != NULL && din->surf->material != NULL && din->surf->material->HasMaterialSlots() && ssrSet != 1 )
		{
			ssrSet = 1;
		}
		// ---- END WP-BC7-SLOTS ----
		renderProgManager.BindShader_SsrGBuffer( din->surf->jointCache != 0, ssrSet, ssrCensusView );
		memcpy( ssrSavedLane.ToFloatPtr(), renderProgManager.GetUniformValue( RENDERPARM_LOCALLIGHTORIGIN ), sizeof( idVec4 ) );
		const bool pprOpaqueSurf = pprOpaqueView && din->surf != NULL && din->surf->material != NULL
									 && din->surf->material->TestMaterialFlag( MF_PPR )
									 && din->surf->material->Coverage() != MC_TRANSLUCENT
									 && din->surf->pprPanelId >= 1 && din->surf->pprPanelId <= PPR_MAX_PLANES
									 && din->surf->space != NULL && !din->surf->space->weaponDepthHack
									 && din->surf->space->modelDepthHack == 0.0f;
		idVec4 lane = ssrSavedLane;
		if( ssrCensusView )
		{
			// z: the material is tagged in a view that traces, so the census rows write its roughness; every other material
			// keeps the plain program's 1 there ( Neon's review, 1 )
			const bool ssrGridSurf = din->surf->area != NULL && r_useLightGrid.GetBool();
			const bool ssrTagged = ssrView && ( din->surf->material->TestMaterialFlag( MF_SSR )
												|| ( din->surf->material->TestMaterialFlag( MF_PPR ) && din->surf->pprPanelId == 0xFF ) );
			lane = idVec4( ssrGridSurf ? 1.0f : 0.0f, ( float )ssrPass->CensusSlot( din->surf->material ), ssrTagged ? 1.0f : 0.0f, pprOpaqueSurf ? 1.0f : 0.0f );
		}
		else
		{
			if( r_gbufferNormalFix.GetBool() )
			{
				const bool ssrGridSurf = din->surf->area != NULL && r_useLightGrid.GetBool();
				lane[0] = ssrGridSurf ? 1.0f : 0.0f;
			}
			lane[3] = pprOpaqueSurf ? 1.0f : 0.0f;
		}
		renderProgManager.SetUniformValue( RENDERPARM_LOCALLIGHTORIGIN, lane.ToFloatPtr() );
	}
	// ---- TRACK K end ----

	// ---- TRACK F: bind the forward program ( F36 ) ----
	// A view surface that lists lights is drawn by the forward program: the ambient term that the two branches
	// below set up, and in the same shader the surface's listed lights. Its lane rpSurfLights says which. The
	// program itself is bound after the branches, in place of the ambient program they bind. A material the
	// frontend lists gets exactly one interaction here ( one bump, one diffuse, one specular stage ), so the
	// surface is drawn once. viewDef->listsBuilt, never the cvar ( C3 )
	const bool listsActive = viewDef->listsBuilt && viewDef->lightListView != NULL;
	const bool hasLightList = listsActive && din->surf->lightList != NULL && din->surf->lightList->run != NULL;
	const bool forwardSurf = useIBL && ( hasLightList || pprTransSurf || ( listsActive && dualLayerActive ) );
	// F5 ( review F1-4 ): r_useLightGrid read once for this draw, so the set-up below and the program agree
	// ---- TRACK J ( WP-J28 ) ----
	// a light-grid capture always reads the grid: its bounces 2+ are made of it, and the probes are kept out of it
	// TRACK J ( WP-J34 ): a probe capture reads the grid as a grid capture does
	const bool lightGridSurf = din->surf->area != NULL && ( r_useLightGrid.GetBool() || R_LightGridCaptureView( viewDef ) || R_ProbeCaptureView( viewDef ) );
	// ---- END TRACK J ----
	if( forwardSurf )
	{
		float surfLights[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		if( hasLightList )
		{
			R_LightListDrawParms( *din->surf->lightList, surfLights );
		}
		if( pprTransSurf )
		{
			uint32 packedFlags = hasLightList ? uint32( surfLights[3] ) : 0u;
			packedFlags |= ( uint32( din->surf->pprPanelId & 0x3F ) << 8u );
			if( !pprHasSpecStage )
			{
				packedFlags |= ( 1u << 14u );
			}
			surfLights[3] = ( float )packedFlags;
		}
		renderProgManager.SetUniformValue( RENDERPARM_SURFLIGHTS, surfLights );	// F3: no parm set holds the lane; the draw pushes it ( DrawElementsWithCounters )
	}
	// ---- END TRACK F ----
	// RB begin
	if( useIBL && lightGridSurf )	// F5 ( review F1-4 ): read once above
	{
		// the bounds, their centre and the positions are relative to the render origin; cleared
		// bounds ( .w = 0 ) were never converted, and the shaders then read none of them
		idVec4 probeMins, probeMaxs, probeCenter;

		probeMins[0] = viewDef->probeBoundsRel[0][0];
		probeMins[1] = viewDef->probeBoundsRel[0][1];
		probeMins[2] = viewDef->probeBoundsRel[0][2];
		probeMins[3] = viewDef->probeBoundsRel.IsCleared() ? 0.0f : 1.0f;

		probeMaxs[0] = viewDef->probeBoundsRel[1][0];
		probeMaxs[1] = viewDef->probeBoundsRel[1][1];
		probeMaxs[2] = viewDef->probeBoundsRel[1][2];
		// ---- TRACK J ( WP-J8 ) ----
		const int multiBounce = r_ambientMultiBounce.GetInteger();
		int ambientFlags = 0;
		if( !( viewDef->renderView.rdflags & RDF_IRRADIANCE ) )
		{
			if( r_probeNormalize.GetBool() )
			{
				ambientFlags |= 1;
			}
			if( multiBounce == 1 )
			{
				ambientFlags |= 2;
			}
			// ---- TRACK J ( WP-J35 ): the guard ( bit 4 ) and its debug view ( bit 8 ), the grid path only ----
			const int probeDim = r_probeReflectionDim.GetInteger();
			if( probeDim > 0 )
			{
				ambientFlags |= ( probeDim == 2 ) ? ( 4 | 8 ) : 4;
			}
			// ---- END TRACK J ----
			// ---- WP-R1 / WP-R2 ( Wave 1B ): Stewart-Langer AO ( 16 ), rough march cap ( 32 ), SH HLSH ( 64 ), cone steer ( 128 ) ----
			if( multiBounce >= 2 )
			{
				ambientFlags |= 16;
			}
			if( r_probeRoughMarchCap.GetBool() )
			{
				ambientFlags |= 32;
			}
			if( r_shHemisphereOcclusion.GetBool() )
			{
				ambientFlags |= 64;
			}
			if( r_lightGridConeSteer.GetBool() )
			{
				ambientFlags |= 128;
			}
			// ---- END WP-R1 / WP-R2 ----
			// ---- WP-R6 ( Wave 3A ): bit 256 enables bent-normal .a=AO / .rgb=Nb decode ----
			// F1: weapon and model-depth-hacked surfaces must never read _ao0.
			const bool depthHacked = din->surf->space->weaponDepthHack || din->surf->space->modelDepthHack != 0.0f;
			if( !depthHacked && R_ShouldUseBentAo( viewDef, gtaoBentNormalForView, aoImageIsRgba8ForView ) )
			{
				ambientFlags |= 256;
			}
			// ---- END WP-R6 ----
			// ---- WP-R7 ( Wave 3B ): bit 512 enables 3D cone BRDF LUT & scale-separated specAO ----
			if( r_coneSpecularAO.GetBool() && brdfConeLut != nullptr )
			{
				ambientFlags |= 512;
			}
			// ---- END WP-R7 ----
		}
		probeMaxs[3] = ( float )ambientFlags;
		// ---- END TRACK J ----

		idVec3 center = viewDef->probeBoundsRel.GetCenter();
		const float probeCullThresh = R_ComputeProbeCullThreshold( viewDef );
		probeCenter.Set( center.x, center.y, center.z, probeCullThresh );

		SetVertexParm( RENDERPARM_WOBBLESKY_X, probeMins.ToFloatPtr() );
		SetVertexParm( RENDERPARM_WOBBLESKY_Y, probeMaxs.ToFloatPtr() );
		SetVertexParm( RENDERPARM_WOBBLESKY_Z, probeCenter.ToFloatPtr() );

		SetVertexParm( RENDERPARM_TEXGEN_0_S, viewDef->probePositionsRel[0].ToFloatPtr() );
		SetVertexParm( RENDERPARM_TEXGEN_0_T, viewDef->probePositionsRel[1].ToFloatPtr() );
		SetVertexParm( RENDERPARM_TEXGEN_0_Q, viewDef->probePositionsRel[2].ToFloatPtr() );

		// use rpGlobalLightOrigin for lightGrid center
		const LightGrid& lightGrid = din->surf->area->lightGrid;

		// the grid origin is relative to the render origin, as the shading position is; the cell
		// size and counts below are not positions
		idVec3 gridOrigin = lightGrid.lightGridOrigin;
		if( !viewDef->renderOrigin.IsZero() )
		{
			gridOrigin = ( idVec3d( lightGrid.lightGridOrigin ) - viewDef->renderOrigin ).ToVec3();
		}

		idVec4 lightGridOrigin( gridOrigin.x, gridOrigin.y, gridOrigin.z, 1.0f );
		idVec4 lightGridSize( lightGrid.lightGridSize.x, lightGrid.lightGridSize.y, lightGrid.lightGridSize.z, 1.0f );
		idVec4 lightGridBounds( lightGrid.lightGridBounds[0], lightGrid.lightGridBounds[1], lightGrid.lightGridBounds[2], 1.0f );

		renderProgManager.SetUniformValue( RENDERPARM_GLOBALLIGHTORIGIN, lightGridOrigin.ToFloatPtr() );
		renderProgManager.SetUniformValue( RENDERPARM_JITTERTEXSCALE, lightGridSize.ToFloatPtr() );
		renderProgManager.SetUniformValue( RENDERPARM_JITTERTEXOFFSET, lightGridBounds.ToFloatPtr() );

		// individual probe sizes on the atlas image
		// ---- TRACK J ( WP-J6 ) ----
		idVec4 probeSize;
		R_LightGridTileParms( lightGrid, probeSize );
		renderProgManager.SetUniformValue( RENDERPARM_SCREENCORRECTIONFACTOR, probeSize.ToFloatPtr() ); // rpScreenCorrectionFactor
		// ---- END TRACK J ----

		// specular cubemap blend weights
		renderProgManager.SetUniformValue( RENDERPARM_LOCALLIGHTORIGIN, viewDef->radianceImageBlends.ToFloatPtr() );
		// ---- TRACK J ( WP-J8 ) ----
		// ---- TRACK J ( WP-J35 ): with the guard on, the slots hold its folded luminance harmonics, not D2's RGB ones ----
		if( ( ambientFlags & 4 ) != 0 )
		{
			SetVertexParms( RENDERPARM_SH_IRRADIANCE_0, viewDef->probeGuardSH[0].ToFloatPtr(), 9 );
		}
		else
		// ---- END TRACK J ----
		if( ( ambientFlags & 1 ) != 0 )
		{
			SetVertexParms( RENDERPARM_SH_IRRADIANCE_0, viewDef->shIrradiance[0].ToFloatPtr(), 9 );
		}
		// ---- END TRACK J ----

		if( din->surf->jointCache )
		{
			renderProgManager.BindShader_ImageBasedLightGridSkinned();
		}
		else
		{
			renderProgManager.BindShader_ImageBasedLightGrid();
		}

		GL_SelectTexture( INTERACTION_TEXUNIT_FALLOFF );
		globalImages->brdfLutImage->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_PROJECTION );
		const bool aoDepthHacked = din->surf->space->weaponDepthHack || din->surf->space->modelDepthHack != 0.0f;
		R_BindProjectionAoOrWhite( viewDef, ambientFlags, aoImageIsRgba8ForView, aoDepthHacked );

		GL_SelectTexture( INTERACTION_TEXUNIT_AMBIENT_CUBE1 );
		lightGrid.GetIrradianceImage()->Bind();

		idVec2i res = lightGrid.GetIrradianceImage()->GetUploadResolution();
		idVec4 textureSize( res.x, res.y, 1.0f / res.x, 1.0f / res.y );

		renderProgManager.SetUniformValue( RENDERPARM_CASCADEDISTANCES, textureSize.ToFloatPtr() );

		GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR_CUBE1 );
		viewDef->radianceImages[0]->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR_CUBE2 );
		viewDef->radianceImages[1]->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR_CUBE3 );
		viewDef->radianceImages[2]->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_DEPTH_CUBE );	
		viewDef->depthImage->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_DEPTH_CUBE2 );	
		viewDef->probeDepthImages[0]->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_DEPTH_CUBE3 );	
		viewDef->probeDepthImages[1]->Bind();
	}
	else if( useIBL )
	{
		// the bounds, their centre and the positions are relative to the render origin; cleared
		// bounds ( .w = 0 ) were never converted, and the shaders then read none of them
		idVec4 probeMins, probeMaxs, probeCenter;

		probeMins[0] = viewDef->probeBoundsRel[0][0];
		probeMins[1] = viewDef->probeBoundsRel[0][1];
		probeMins[2] = viewDef->probeBoundsRel[0][2];
		probeMins[3] = viewDef->probeBoundsRel.IsCleared() ? 0.0f : 1.0f;

		probeMaxs[0] = viewDef->probeBoundsRel[1][0];
		probeMaxs[1] = viewDef->probeBoundsRel[1][1];
		probeMaxs[2] = viewDef->probeBoundsRel[1][2];
		// ---- TRACK J ( WP-J8 ) ----
		const int multiBounce = r_ambientMultiBounce.GetInteger();
		int ambientFlags = 0;
		if( !( viewDef->renderView.rdflags & RDF_IRRADIANCE ) )
		{
			if( r_probeNormalize.GetBool() )
			{
				ambientFlags |= 1;
			}
			if( multiBounce == 1 )
			{
				ambientFlags |= 2;
			}
			// ---- WP-R1 / WP-R2 ( Wave 1B ): Stewart-Langer AO ( 16 ), rough march cap ( 32 ), SH HLSH ( 64 ), cone steer ( 128 ) ----
			if( multiBounce >= 2 )
			{
				ambientFlags |= 16;
			}
			if( r_probeRoughMarchCap.GetBool() )
			{
				ambientFlags |= 32;
			}
			if( r_shHemisphereOcclusion.GetBool() )
			{
				ambientFlags |= 64;
			}
			// bit 128 (r_lightGridConeSteer) is lightgrid-only
			// ---- END WP-R1 / WP-R2 ----
			// ---- WP-R6 ( Wave 3A ): bit 256 enables bent-normal .a=AO / .rgb=Nb decode ----
			// F1: weapon and model-depth-hacked surfaces must never read _ao0.
			const bool depthHacked = din->surf->space->weaponDepthHack || din->surf->space->modelDepthHack != 0.0f;
			if( !depthHacked && R_ShouldUseBentAo( viewDef, gtaoBentNormalForView, aoImageIsRgba8ForView ) )
			{
				ambientFlags |= 256;
			}
			// ---- END WP-R6 ----
			// ---- WP-R7 ( Wave 3B ): bit 512 enables 3D cone BRDF LUT & scale-separated specAO ----
			if( r_coneSpecularAO.GetBool() && brdfConeLut != nullptr )
			{
				ambientFlags |= 512;
			}
			// ---- END WP-R7 ----
		}
		probeMaxs[3] = ( float )ambientFlags;
		// ---- END TRACK J ----

		idVec3 center = viewDef->probeBoundsRel.GetCenter();
		const float probeCullThresh = R_ComputeProbeCullThreshold( viewDef );
		probeCenter.Set( center.x, center.y, center.z, probeCullThresh );

		SetVertexParm( RENDERPARM_WOBBLESKY_X, probeMins.ToFloatPtr() );
		SetVertexParm( RENDERPARM_WOBBLESKY_Y, probeMaxs.ToFloatPtr() );
		SetVertexParm( RENDERPARM_WOBBLESKY_Z, probeCenter.ToFloatPtr() );

		SetVertexParm( RENDERPARM_TEXGEN_0_S, viewDef->probePositionsRel[0].ToFloatPtr() );	
		SetVertexParm( RENDERPARM_TEXGEN_0_T, viewDef->probePositionsRel[1].ToFloatPtr() );	
		SetVertexParm( RENDERPARM_TEXGEN_0_Q, viewDef->probePositionsRel[2].ToFloatPtr() );	

		// specular cubemap blend weights
		renderProgManager.SetUniformValue( RENDERPARM_LOCALLIGHTORIGIN, viewDef->radianceImageBlends.ToFloatPtr() );

		// blended L2 SH irradiance (9 contiguous vec4 parms)
		SetVertexParms(RENDERPARM_SH_IRRADIANCE_0, viewDef->shIrradiance[0].ToFloatPtr(), 9);

		if( din->surf->jointCache )
		{
			renderProgManager.BindShader_ImageBasedLightingSkinned();
		}
		else
		{
			renderProgManager.BindShader_ImageBasedLighting();
		}

		GL_SelectTexture( INTERACTION_TEXUNIT_FALLOFF );
		globalImages->brdfLutImage->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_PROJECTION );
		const bool aoDepthHacked = din->surf->space->weaponDepthHack || din->surf->space->modelDepthHack != 0.0f;
		R_BindProjectionAoOrWhite( viewDef, ambientFlags, aoImageIsRgba8ForView, aoDepthHacked );

		GL_SelectTexture( INTERACTION_TEXUNIT_AMBIENT_CUBE1 );
		viewDef->irradianceImage->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR_CUBE1 );
		viewDef->radianceImages[0]->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR_CUBE2 );
		viewDef->radianceImages[1]->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR_CUBE3 );
		viewDef->radianceImages[2]->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_DEPTH_CUBE );	
		viewDef->depthImage->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_DEPTH_CUBE2 );
		viewDef->probeDepthImages[0]->Bind();

		GL_SelectTexture( INTERACTION_TEXUNIT_DEPTH_CUBE3 );
		viewDef->probeDepthImages[1]->Bind();
	}
	else if( setInteractionShader )
	{
		// TODO extra paths for foliage, terrain and skin

		if( din->vLight->lightShader->IsAmbientLight() )
		{
			if( din->surf->jointCache )
			{
				renderProgManager.BindShader_InteractionAmbientSkinned();
			}
			else
			{
				renderProgManager.BindShader_InteractionAmbient();
			}
		}
		else
		{
			if( !r_skipShadows.GetBool() && R_ViewLightHasShadowMap( din->vLight ) )
			{
				// RB: we have shadow mapping enabled and shadow maps so do a shadow compare

				if( r_useShadowAtlas.GetBool() )
				{
					if( din->vLight->ImageAtlasPlaced() )
					{
						if( din->vLight->parallel )
						{
							if( din->surf->jointCache )
							{
								renderProgManager.BindShader_Interaction_ShadowAtlas_Parallel_Skinned();
							}
							else
							{
								renderProgManager.BindShader_Interaction_ShadowAtlas_Parallel();
							}
						}
						else if( din->vLight->pointLight )
						{
							if( din->surf->jointCache )
							{
								renderProgManager.BindShader_Interaction_ShadowAtlas_Point_Skinned();
							}
							else
							{
								renderProgManager.BindShader_Interaction_ShadowAtlas_Point();
							}
						}
						else
						{
							if( din->surf->jointCache )
							{
								renderProgManager.BindShader_Interaction_ShadowAtlas_Spot_Skinned();
							}
							else
							{
								renderProgManager.BindShader_Interaction_ShadowAtlas_Spot();
							}
						}
					}
					else
					{
						// no shadowmap allocation possible
						if( din->surf->jointCache )
						{
							renderProgManager.BindShader_InteractionSkinned();
						}
						else
						{
							renderProgManager.BindShader_Interaction();
						}
					}
				}
				else
				{
					// regular shadow mapping

					if( din->vLight->parallel )
					{
						if( din->surf->jointCache )
						{
							renderProgManager.BindShader_Interaction_ShadowMapping_Parallel_Skinned();
						}
						else
						{
							renderProgManager.BindShader_Interaction_ShadowMapping_Parallel();
						}
					}
					else if( din->vLight->pointLight )
					{
						if( din->surf->jointCache )
						{
							renderProgManager.BindShader_Interaction_ShadowMapping_Point_Skinned();
						}
						else
						{
							renderProgManager.BindShader_Interaction_ShadowMapping_Point();
						}
					}
					else
					{
						if( din->surf->jointCache )
						{
							renderProgManager.BindShader_Interaction_ShadowMapping_Spot_Skinned();
						}
						else
						{
							renderProgManager.BindShader_Interaction_ShadowMapping_Spot();
						}
					}
				}
			}
			else
			{
				if( din->surf->jointCache )
				{
					renderProgManager.BindShader_InteractionSkinned();
				}
				else
				{
					renderProgManager.BindShader_Interaction();
				}
			}
		}
	}
	// RB end

	// ---- TRACK V ( V5 ): the lit glass after the fog view's apply ( D83 ) takes the fog twin of the program chosen above,
	// where it has one ( RenderProgs.h, FroxelFogTwin ). While the flag is up the legacy translucent interactions are the
	// only draws of this function the rebind takes: the forward glass ( F4 ) comes here with setInteractionShader false
	// and binds its own program below ( consultant CN2-3 ) ----
	if( setInteractionShader && !useIBL && froxelFogTranslucent )
	{
		renderProgManager.BindShader_FroxelFogTwin();
	}
	// ---- END TRACK V ----

	// ---- TRACK F: the forward program takes the place of the ambient program bound above ( F36 ) ----
	if( forwardSurf )
	{
		if( forwardTranslucent )
		{
			// F4 ( D50, C6 ): the listed glass, its lights alone, in the second state: tested against the opaque depth
			// ( LESS ), added to what lies behind ( ONE, ONE ), no depth write, as RenderInteractions draws a translucent
			// chain. Set here, after the ambient pass's loop has set its own
			uint64 transState = GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_LESS | GLS_STENCIL_FUNC_ALWAYS;
			if( pprTransSurf )
			{
				renderProgManager.BindShader_ForwardTranslucentPpr( din->surf->jointCache != 0 );
				if( din->surf->material != NULL && !din->surf->material->ShouldCreateBackSides() )
				{
					transState |= R_MaterialCullBits( din->surf->material );
				}
			}
			else
			{
				renderProgManager.BindShader_ForwardTranslucent( din->surf->jointCache != 0 );
			}
			GL_State( transState );
		}
		else
		{
			if( dualLayerActive )
			{
				renderProgManager.BindShader_ForwardDual( lightGridSurf );
			}
			else
			{
				renderProgManager.BindShader_Forward( din->surf->jointCache != 0, lightGridSurf );
			}
		}
	}
	// ---- END TRACK F ----
	// ---- MS ( A2 ) ----
	const bool drawAniso = shadingAnisoView && !useFastPath && din->surf != NULL && din->surf->material != NULL && din->surf->material->GetAnisotropy() != 0.0f;
	// TRACK J ( WP-J10 ): a light with a lamp draws its legacy interactions with the _ext twin, the only legacy row that holds
	// the lamp's highlight ( the _def and plain rows stay today's code: one more value across interactionSM's shadow taps cost
	// a register granule, 48 -> 60 VGPRs, +37 us on mc_underground with no lamp anywhere ); its twin reads the view's switches,
	// so the rest of the draw is as the view's set draws it. The fast path may take it: RB_SetupForFastPathInteractions writes 0
	// in rpSpecularModifier.w, so the twin reads no anisotropy there
	// ( a draw with no specular stage, the fallback image, has no highlight to widen: it keeps its set, review A-3; a nospecular
	// light has lampRadius 0 here, R_AddSingleLight )
	const bool drawLamp = setInteractionShader && !useIBL && din->vLight != NULL && din->vLight->lampRadius > 0.0f && !R_IsFallbackSpecular( din->specularImage );
	// ---- TRACK K ( WP-K5 ): an opaque lit draw of a material with the keyword "ssr" in a view that traces takes its _ext
	// twin in every view state ( LEDGER ruling 12 ), then that row's SSR twin below; not the view weapon or a depth-hacked
	// model ( their depth is not where they are ), not lit glass ----
	const bool ssrEligibleSurf = useIBL && !setInteractionShader && !forwardTranslucent && din->surf != NULL && din->surf->material != NULL
								 && din->surf->material->Coverage() != MC_TRANSLUCENT
								 && din->surf->space != NULL && !din->surf->space->weaponDepthHack
								 && din->surf->space->modelDepthHack == 0.0f;
	const bool ssrOpaqueSurf = ssrEligibleSurf && ssrView
							   && ( din->surf->material->TestMaterialFlag( MF_SSR )
									|| ( din->surf->material->TestMaterialFlag( MF_PPR ) && din->surf->pprPanelId == 0xFF ) );
	const bool pprOpaqueSurfTwin = ssrEligibleSurf && pprOpaqueView
								   && din->surf->material->TestMaterialFlag( MF_PPR )
								   && din->surf->pprPanelId >= 1 && din->surf->pprPanelId <= PPR_MAX_PLANES;
	const bool ssrTwin = ssrOpaqueSurf || pprOpaqueSurfTwin;
	// ---- TRACK K end ----
	// ---- WP-SLOT & WP-J16 ( Wave 4A ): per-draw _xslot / _xpom promotion & inline analytical caustics ----
	const int slotCvar = r_slotMode.GetInteger();
	const bool isAmbientLight = ( din->vLight != NULL && din->vLight->lightShader->IsAmbientLight() );
	const bool slotMatEligible = ( useIBL || setInteractionShader ) && slotCvar > 0 && !gbufferOnly && !forwardTranslucent
								 && !dualLayerActive && !pprTransSurf && !useFastPath && !isAmbientLight && !froxelFogTranslucent
								 && din->surf != NULL && din->surf->material != NULL && din->surf->material->HasActiveSlotFamily()
								 && specUsage == TD_SPECULAR_PBR_RMAOD && !din->specularImage->IsDefaulted();
	int effectiveSlotMode = 0;
	int slotVariant = 0;
	if( slotMatEligible )
	{
		effectiveSlotMode = din->surf->material->GetSlotMode();
		if( effectiveSlotMode == SLOT_POM && slotCvar == 1 )
		{
			effectiveSlotMode = SLOT_OFFSET;
		}
		if( forwardSurf || setInteractionShader || effectiveSlotMode == SLOT_OFFSET || effectiveSlotMode == SLOT_POM )
		{
			slotVariant = ( effectiveSlotMode == SLOT_POM ) ? 2 : 1;
		}
	}
	const bool drawCaustic = forwardSurf && !forwardTranslucent && r_caustics.GetBool()
							 && din->surf != NULL && din->surf->lightList != NULL
							 && ( din->surf->lightList->featureMask & LLF_CAUSTIC ) != 0;
	// ---- END WP-SLOT & WP-J16 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): per-draw _xsss eligibility and metadata setup ----
	const int curLayout = renderProgManager.BindingLayoutType();
	const bool isLegacySm = setInteractionShader && !useIBL
							&& ( curLayout == BINDING_LAYOUT_DRAW_INTERACTION_SM
								 || curLayout == BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED
								 || curLayout == BINDING_LAYOUT_INTERACTION_SM_FOG
								 || curLayout == BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG );
	const bool sssMatEligible = ( useIBL || setInteractionShader ) && !gbufferOnly && !dualLayerActive && !pprTransSurf
								&& !useFastPath && !isAmbientLight
								&& din->surf != NULL && din->surf->material != NULL
								&& din->surf->material->TestMaterialFlag( MF_SSS )
								&& ( r_sss.GetBool() || r_transmission.GetBool() );
	bool hasRmaod = false;
	bool useSlotSss = false;
	bool useSubsurface = false;
	uint32 sssProfileId = 0u;
	int j14Class = 0;
	float j14Str = 0.0f;
	if( sssMatEligible )
	{
		const idMaterial* mat = din->surf->material;
		hasRmaod = ( specUsage == TD_SPECULAR_PBR_RMAOD && din->specularImage != NULL && !din->specularImage->IsDefaulted() );
		const bool entityNoShadow = ( din->surf->space != NULL && ( din->surf->space->noShadow || din->surf->space->weaponDepthHack || din->surf->space->modelDepthHack != 0.0f ) );
		const bool bodyShadowOk = !forwardTranslucent && !entityNoShadow && mat->SurfaceCastsShadow()
								  && !mat->TestMaterialFlag( MF_NOSELFSHADOW ) && ( r_shadowMapOccluderFacing.GetInteger() == 2 );
		useSlotSss = r_sss.GetBool() && !forwardTranslucent && !froxelFogTranslucent && mat->HasSlotSss() && hasRmaod && ( forwardSurf || setInteractionShader );
		useSubsurface = r_sss.GetBool() && bodyShadowOk && mat->HasSubsurface() && ( forwardSurf || isLegacySm );
		if( useSubsurface )
		{
			for( int pi = 1; pi < sssViewMaterials.Num(); pi++ )
			{
				if( sssViewMaterials[pi] == mat )
				{
					sssProfileId = ( uint32 )pi;
					break;
				}
			}
			if( sssProfileId == 0u )
			{
				useSubsurface = false;
			}
		}
		if( r_transmission.GetBool() && mat->GetTransStrength() > 0.0f && ( forwardSurf || isLegacySm ) )
		{
			const int tc = mat->GetTransClass();
			if( tc == TRANS_GLASS && !mat->SurfaceCastsShadow() )
			{
				j14Class = tc;
				j14Str = mat->GetTransStrength();
			}
			else if( tc >= TRANS_SKIN && tc <= TRANS_THIN && bodyShadowOk )
			{
				j14Class = tc;
				j14Str = mat->GetTransStrength();
			}
		}
	}
	const bool drawSss = useSlotSss || useSubsurface || ( j14Class > 0 );
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-BC7-SLOTS ( Stage 2 ): the slots live in material_slots.inc.hlsl inside _ext ( and its _xslot / _xpom / _xsss /
	// _xssr twins ). A repurposed RMAO.g always promotes ( the scalar metal must replace .g even with r_materialSlots 0 ) ----
	const bool drawMaterialSlots = matHasRepurposedSpecG || ( shadingMaterialSlotsView && matHasDiffuseSlot );
	// ---- END WP-BC7-SLOTS ----
	int shadingBucket = -1;
	if( pprTransSurf )
	{
		// WP-PPR2: forward_translucent_ppr is already compiled with USE_SHADING_EXT=1 ( _xppr )
		shadingBucket = 1;
		shadingSetDraws[1]++;
	}
	else if( forwardSurf && dualLayerActive )
	{
		// WP-DL0/1: forward_dual is already compiled with USE_SHADING_EXT=1 and inline USE_SSR=1 ( _xdual )
		shadingBucket = 1;
		shadingSetDraws[1]++;
	}
	else if( ( useIBL || setInteractionShader ) && ( shadingExtView || drawAniso || drawLamp || ssrTwin || drawRetro || ( slotVariant > 0 ) || drawCaustic || drawSss || drawMaterialSlots ) )	// TRACK K ( WP-K5 ): ssrTwin; WP-RETRO: drawRetro; WP-SLOT/WP-J16; WP-SSS; WP-BC7-SLOTS
	{
		renderProgManager.BindShader_ShadingExtTwin();
		shadingBucket = 1;
		shadingSetDraws[1]++;		// TRACK K ( the owner's defaults ): shadingSetInfo
	}
	else if( ( useIBL || setInteractionShader ) && shadingDefView )
	{
		// the ruled defaults ( 2026-11-30, J12 since 2026-12-01 ): the _def row, which holds no other option's code. The
		// ambient programs have theirs too since J12 ( its round widening ); interactionAmbient has none and keeps its row
		renderProgManager.BindShader_ShadingDefTwin();
		shadingBucket = 2;
		shadingSetDraws[2]++;		// TRACK K ( the owner's defaults ): shadingSetInfo
	}
	else if( useIBL || setInteractionShader )
	{
		shadingBucket = 0;
		shadingSetDraws[0]++;		// TRACK K ( the owner's defaults ): shadingSetInfo, a plain row
	}
	// ---- END MS ----
	// ---- WP-SLOT ( Wave 4A ): upload rpSlotParms and promote to _xslot / _xpom (inline SSR gated by rpShading.z & 128) ----
	if( slotVariant == 2 )
	{
		const idVec4& sp = din->surf->material->GetSlotParms();
		const float maxS = idMath::ClampFloat( 4.0f, ( float )idMath::ClampInt( 4, 32, r_pomMaxSteps.GetInteger() ), sp.z );
		const float minS = Min( sp.y, maxS );
		const float shadowStr = r_pomShadow.GetBool() ? sp.w : 0.0f;
		const float slotVec[4] = { sp.x, minS, maxS, shadowStr };
		SetFragmentParm( RENDERPARM_SLOT_PARMS, slotVec );
	}
	else if( slotVariant == 1 )
	{
		const idVec4& sp = din->surf->material->GetSlotParms();
		float slotKind = 1.0f;
		if( effectiveSlotMode == SLOT_CURVATURE )
		{
			slotKind = 2.0f;
		}
		else if( effectiveSlotMode == SLOT_CAUSTICS )
		{
			slotKind = 3.0f;
		}
		const float slotVec[4] = { sp.x, ( effectiveSlotMode == SLOT_CURVATURE ) ? sp.y : 0.0f, 0.0f, slotKind };
		SetFragmentParm( RENDERPARM_SLOT_PARMS, slotVec );
	}
	else if( drawSss )
	{
		const idMaterial* mat = din->surf->material;
		const idVec4& sp = mat->GetSlotParms();
		const float sssVec[4] =
		{
			useSlotSss ? sp.x : 0.0f,
			useSlotSss ? sp.y : 0.0f,
			( j14Class > 0 ) ? ( float( j14Class ) + idMath::ClampFloat( 0.0f, 1.0f, j14Str ) * 0.5f ) : 0.0f,
			( j14Class > 0 ) ? mat->GetTransThickness() : 0.0f
		};
		SetFragmentParm( RENDERPARM_SLOT_PARMS, sssVec );
	}
	else if( slotCvar > 0 || r_sss.GetBool() || r_transmission.GetBool() )
	{
		SetFragmentParm( RENDERPARM_SLOT_PARMS, vec4_zero.ToFloatPtr() );
	}
	bool slotBound = false;
	if( slotVariant > 0 )
	{
		slotBound = renderProgManager.BindShader_SlotTwin( slotVariant );
	}
	// inline SSR on the slot twin ( rpShading.z bit 7 ) is ORed into RENDERPARM_SHADING right before the draw, below
	const bool wantSlotInlineSsr = ( slotBound && ssrTwin && useIBL );
	// ---- END WP-SLOT ----
	// ---- TRACK K ( WP-K5 ): the _ext row's SSR twin, which reads the resolved reflections ( t26 ) ----
	if( ssrTwin && !dualLayerActive && !slotBound )
	{
		renderProgManager.BindShader_SsrTwin();
	}
	// ---- TRACK K end ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): bind _xsss twin & push packed SSS metadata ----
	bool sssBound = false;
	idVec4 sssSavedLf;
	bool sssRestoreLf = false;
	if( drawSss && !dualLayerActive && !slotBound )
	{
		sssBound = renderProgManager.BindShader_SssTwin();
		if( sssBound )
		{
			uint32 sssDbgMode = 0u;
			if( r_sssDebug.GetInteger() > 0 )
			{
				sssDbgMode = ( uint32 )idMath::ClampInt( 1, 3, r_sssDebug.GetInteger() );
			}
			else if( r_transmissionDebug.GetInteger() > 0 )
			{
				sssDbgMode = ( uint32 )idMath::ClampInt( 1, 2, r_transmissionDebug.GetInteger() );
			}
			const uint32 sssMetaBits = ( ( sssProfileId & 0x3Fu ) << 8u )
									   | ( hasRmaod ? ( 1u << 14u ) : 0u )
									   | ( ( sssDbgMode & 3u ) << 15u );
			if( forwardSurf )
			{
				float surfLights[4];
				memcpy( surfLights, renderProgManager.GetUniformValue( RENDERPARM_SURFLIGHTS ), sizeof( surfLights ) );
				uint32 packedFlags = uint32( surfLights[3] + 0.5f ) & 0xFFu;
				packedFlags |= sssMetaBits;
				surfLights[3] = ( float )packedFlags;
				renderProgManager.SetUniformValue( RENDERPARM_SURFLIGHTS, surfLights );
			}
			else if( isLegacySm )
			{
				memcpy( sssSavedLf.ToFloatPtr(), renderProgManager.GetUniformValue( RENDERPARM_LIGHTFROXEL_PARMS ), sizeof( idVec4 ) );
				idVec4 modLf = sssSavedLf;
				modLf.y = ( float )sssMetaBits;
				modLf.z = ( din->vLight != NULL && !din->vLight->parallel ) ? R_SoftShadowInvDepthShift( din->vLight->shadowSoftHalvings ) : 1.0f;
				modLf.w = 0.0f;
				SetFragmentParm( RENDERPARM_LIGHTFROXEL_PARMS, modLf.ToFloatPtr() );
				sssRestoreLf = true;
			}
		}
	}
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- TRACK L ( WP-L1 ): light froxel _xlf twin on shadow-mapped interactions ----
	if( setInteractionShader && !useIBL && currentInteractionLightFroxelRow > 0 && !sssBound )
	{
		if( renderProgManager.BindShader_LightFroxelTwin() && shadingBucket >= 0 && shadingBucket != 1 )
		{
			shadingSetDraws[shadingBucket]--;
			shadingSetDraws[1]++;
		}
	}
	// ---- TRACK L end ----

	if( dualLayerActive )
	{
		SetupDualLayerParms( din, dlIsDecalProj, dlRuntime, gbufferOnly ? false : ssrOpaqueSurf );
	}

	const bool optGbufferBind = gbufferOnly && r_stagePassOptimize.GetBool();

	// texture 0 will be the per-surface bump map
	GL_SelectTexture( INTERACTION_TEXUNIT_BUMP );
	din->bumpImage->Bind();

	// texture 1 is the per-surface specular map (unused in plain fillGbuffer)
	if( !optGbufferBind || ssrRoughSurf || dualLayerActive )
	{
		GL_SelectTexture( INTERACTION_TEXUNIT_SPECULARMIX );
		din->specularImage->Bind();
	}

	// texture 2 is the per-surface diffuse map (unused unless ssrCensusView or dual-layer in fillGbuffer)
	// WP-BC7-SLOTS: or a G-buffer roughness draw whose wear mask shifts the roughness it writes ( slotsBaseColorInGbuffer )
	const bool baseColorBound = ( !optGbufferBind || dualLayerActive || ( ssrRoughSurf && ssrCensusView ) || slotsBaseColorInGbuffer );
	if( baseColorBound )
	{
		GL_SelectTexture( INTERACTION_TEXUNIT_BASECOLOR );
		din->diffuseImage->Bind();
	}
	else if( ssrRoughSurf )
	{
		// WP-BC7-SLOTS: BINDING_LAYOUT_SSR_GBUFFER* always includes t2 ( t_BaseColor ), so bind _white instead of
		// leaving a stale RT or cubemap on unit 2
		GL_SelectTexture( INTERACTION_TEXUNIT_BASECOLOR );
		globalImages->whiteImage->Bind();
	}

	// per-draw RENDERPARM_SHADING.z bits updated lazily in place ( preserves view bits and bounceNoSpecOnly's 256 )
	// without per-draw save/restore CB version churn: bit 7 ( 128 ) slot-twin inline SSR, bit 9 ( 512 ) base color
	// skips YCoCg decode ( BC7_SRGB hardware-linearized or non-YCoCg CFM_DEFAULT intrinsics such as _white/_black ).
	// Checked after Bind(), which lazy-loads the image and fills GetOpts().format / colorFormat
	const bool baseColorIsLinear = baseColorBound && din->diffuseImage != NULL
		&& ( din->diffuseImage->GetOpts().format == FMT_BC7_SRGB
			 || din->diffuseImage->GetOpts().colorFormat != CFM_YCOCG_DXT5 );
	// ---- WP-BC7-SLOTS ( Stage 2 ): bits 10..11 diffuseSlot, 12..13 specSlot, 14 blanket scalar metal, cleared and
	// rewritten on every draw ( an untagged draw clears them ), so the lanes rpDiffuseSlotParms / rpSpecGParms are only
	// written by a draw that reads them and never zeroed by one that does not.
	// diffuseSlot needs a bound linear BaseColor ( BC7_UNORM_SRGB or a non-YCoCg picture ): a source-less retail
	// .bimage fallback (#__0100, YCoCg-DXT5 or RGB-only BC7) holds no guaranteed linear mask, so the slot stays off there
	uint32 activeDiffuseSlot = 0u;
	if( baseColorBound && shadingMaterialSlotsView && matHasDiffuseSlot && din->diffuseImage != NULL && !din->diffuseImage->IsDefaulted() )
	{
		const bool isYCoCg = ( din->diffuseImage->GetOpts().colorFormat == CFM_YCOCG_DXT5 );
		const bool isRetailSlotFallback = din->diffuseImage->IsSlotFallbackBaseColor();
		if( ( isYCoCg || isRetailSlotFallback ) && !din->diffuseImage->IsSlotWarnedNoAlpha() )
		{
			din->diffuseImage->MarkSlotWarnedNoAlpha();
			common->Warning( "material '%s': diffuseSlot ignored on '%s' ( %s ); rebuild it from a BC7 source",
				slotsMat->GetName(), din->diffuseImage->GetName(),
				isYCoCg ? "YCoCg-DXT5 without source, .a holds luminance" : "source-less retail fallback without linear slot .a" );
		}
		if( baseColorIsLinear && !isRetailSlotFallback && r_pbrDebug.GetInteger() == 0 && r_skipDiffuse.GetInteger() == 0 )
		{
			activeDiffuseSlot = ( uint32 )slotsMat->GetDiffuseSlotMode() & 3u;
		}
	}
	// the specular map is bound and is the material's own ( not the fallback RMAO, whose .g is no mask )
	const bool specValid = ( !optGbufferBind || ssrRoughSurf || dualLayerActive ) && !r_skipSpecular.GetBool() && !R_IsFallbackSpecular( din->specularImage );
	const uint32 activeSpecGSlot = ( shadingMaterialSlotsView && slotsMat != NULL && slotsMat->GetSpecGSlotMode() != SPEC_G_SLOT_METALLIC && specValid )
								   ? ( ( uint32 )slotsMat->GetSpecGSlotMode() & 3u ) : 0u;
	const uint32 activeScalarMetal = ( matHasRepurposedSpecG && specValid ) ? 1u : 0u;
	if( activeDiffuseSlot == ( uint32 )DIFFUSE_SLOT_TINT || activeDiffuseSlot == ( uint32 )DIFFUSE_SLOT_WEAR )
	{
		SetFragmentParm( RENDERPARM_DIFFUSE_SLOT_PARMS, slotsMat->GetDiffuseSlotParms().ToFloatPtr() );
	}
	if( activeSpecGSlot != 0u || activeScalarMetal != 0u )
	{
		idVec4 specG = slotsMat->GetSpecGSlotParms();
		specG.w = slotsMat->GetResolvedScalarMetallic();
		SetFragmentParm( RENDERPARM_SPEC_G_PARMS, specG.ToFloatPtr() );
	}
	// ---- END WP-BC7-SLOTS ----
	const float* curShading = renderProgManager.GetUniformValue( RENDERPARM_SHADING );
	const uint32 curSw = ( uint32 )idMath::Ftoi( curShading[2] + 0.5f );
	uint32 newSw = ( curSw & ~( uint32 )( 128u | 0x7C00u ) ) | ( wantSlotInlineSsr ? 128u : 0u )
				   | ( activeDiffuseSlot << 10u ) | ( activeSpecGSlot << 12u ) | ( activeScalarMetal << 14u );	// WP-BC7-SLOTS: bits 10..14
	if( baseColorBound )
	{
		newSw = ( newSw & ~512u ) | ( baseColorIsLinear ? 512u : 0u );
	}
	if( newSw != curSw )
	{
		idVec4 modShading;
		memcpy( modShading.ToFloatPtr(), curShading, sizeof( idVec4 ) );
		modShading.z = ( float )newSw;
		renderProgManager.SetUniformValue( RENDERPARM_SHADING, modShading.ToFloatPtr() );
	}

	DrawElementsWithCounters( din->surf );

	if( fastRestoreSpecMod )
	{
		SetFragmentParm( RENDERPARM_SPECULARMODIFIER, fastSavedSpecMod.ToFloatPtr() );
	}

	if( sssRestoreLf )
	{
		SetFragmentParm( RENDERPARM_LIGHTFROXEL_PARMS, sssSavedLf.ToFloatPtr() );
	}

	// ---- TRACK K ( WP-K4 ) ----
	if( ( ssrRoughSurf || dualLayerActive ) && gbufferOnly )
	{
		renderProgManager.SetUniformValue( RENDERPARM_LOCALLIGHTORIGIN, ssrSavedLane.ToFloatPtr() );
	}
	// ---- TRACK K end ----
}

/*
=================
RB_SetupForFastPathInteractions

These are common for all fast path surfaces
=================
*/
static void RB_SetupForFastPathInteractions( const idVec4& diffuseColor, const idVec4& specularColor )
{
	const idVec4 sMatrix( 1, 0, 0, 0 );
	const idVec4 tMatrix( 0, 1, 0, 0 );

	// bump matrix
	SetVertexParm( RENDERPARM_BUMPMATRIX_S, sMatrix.ToFloatPtr() );
	SetVertexParm( RENDERPARM_BUMPMATRIX_T, tMatrix.ToFloatPtr() );

	// diffuse matrix
	SetVertexParm( RENDERPARM_DIFFUSEMATRIX_S, sMatrix.ToFloatPtr() );
	SetVertexParm( RENDERPARM_DIFFUSEMATRIX_T, tMatrix.ToFloatPtr() );

	// specular matrix
	SetVertexParm( RENDERPARM_SPECULARMATRIX_S, sMatrix.ToFloatPtr() );
	SetVertexParm( RENDERPARM_SPECULARMATRIX_T, tMatrix.ToFloatPtr() );

	RB_SetVertexColorParms( SVC_IGNORE );

	// ---- WP-RETRO ( Wave 1A ): the fast path never carries the retro lobe ( the tagged surfaces are kept off it in
	// RenderInteractions and AmbientPass ): clear the lane the shaders trigger on, as the MS block below does ----
	idVec4 diffMod = diffuseColor;
	diffMod[3] = 0.0f;
	SetFragmentParm( RENDERPARM_DIFFUSEMODIFIER, diffMod.ToFloatPtr() );
	// ---- END WP-RETRO ----
	// ---- MS ( A2 ) ----
	idVec4 specMod = specularColor;
	specMod[3] = 0.0f;
	SetFragmentParm( RENDERPARM_SPECULARMODIFIER, specMod.ToFloatPtr() );
	// ---- END MS ----
	SetFragmentParm( RENDERPARM_SLOT_PARMS, vec4_zero.ToFloatPtr() );
}

static void RB_SetupForFastPathGBuffer( int& prevFillGbufferSvc )
{
	const idVec4 sMatrix( 1, 0, 0, 0 );
	const idVec4 tMatrix( 0, 1, 0, 0 );
	SetVertexParm( RENDERPARM_BUMPMATRIX_S, sMatrix.ToFloatPtr() );
	SetVertexParm( RENDERPARM_BUMPMATRIX_T, tMatrix.ToFloatPtr() );
	if( prevFillGbufferSvc != SVC_IGNORE )
	{
		RB_SetVertexColorParms( SVC_IGNORE );
		prevFillGbufferSvc = SVC_IGNORE;
	}
}

static bool R_SurfaceUsesGlassPbr( const drawSurf_t* surf )
{
	return r_glassPbr.GetBool() && surf != NULL && surf->material != NULL && surf->material->IsGlassPbr()
		   && surf->space != NULL && !surf->space->isGuiSurface
		   && !surf->space->weaponDepthHack && surf->space->modelDepthHack == 0.0f;
}

static bool RB_IsActiveRefractSurface( const viewDef_t* viewDef, const drawSurf_t* surf, const int stereoEye )
{
	if( viewDef == NULL || surf == NULL || surf->material == NULL || surf->numIndexes == 0 )
	{
		return false;
	}
	if( viewDef->isXraySubview && surf->space->entityDef && surf->space->xrayIndex != 2 )
	{
		return false;
	}
	const idMaterial* shader = surf->material;
	if( !shader->TestMaterialFlag( MF_REFRACT ) || shader->GetSort() < SS_FAR || shader->SuppressInSubview() || shader->IsPortalSky() )
	{
		return false;
	}
	const int shaderStereoEye = shader->GetStereoEye();
	const bool isEyeInvalid = stereoRender_swapEyes.GetBool() ? ( shaderStereoEye == stereoEye ) : ( shaderStereoEye != stereoEye );
	if( ( stereoEye != 0 ) && ( shaderStereoEye != 0 ) && isEyeInvalid )
	{
		return false;
	}
	const int refractIdx = shader->GetRefractStageIndex();
	if( refractIdx < 0 || refractIdx >= shader->GetNumStages() )
	{
		return false;
	}
	const shaderStage_t* refractStage = shader->GetStage( refractIdx );
	const float* regs = surf->shaderRegisters;
	if( refractStage->newStage == NULL || regs == NULL || regs[refractStage->conditionRegister] == 0.0f )
	{
		return false;
	}
	return true;
}

/*
=============
idRenderBackend::RenderInteractions

With added sorting and trivial path work.
=============
*/
void idRenderBackend::RenderInteractions( const drawSurf_t* surfList, const viewLight_t* vLight, int depthFunc, bool performStencilTest, bool useLightDepthBounds, const interactionSort_t sortFilter,
										  const int stereoEye, const refractFilter_t refractFilter )
{
	if( surfList == NULL )
	{
		return;
	}

	currentInteractionLightFroxelRow = ( lightFroxelPass != NULL && lightFroxelPass->RenderedForView( viewDef ) ) ? lightFroxelPass->RowForViewLight( vLight ) : 0;
	const float lfParms[4] = { ( float )currentInteractionLightFroxelRow, 0.0f, 0.0f, 0.0f };
	SetFragmentParm( RENDERPARM_LIGHTFROXEL_PARMS, lfParms );

	// change the scissor if needed, it will be constant across all the surfaces lit by the light
	if( !currentScissor.Equals( vLight->scissorRect ) && r_useScissor.GetBool() )
	{
		// RB: (0, 0) starts in the upper left corner compared to OpenGL!
		// convert light scissor to from GL coordinates to DX
		GL_Scissor( viewDef->viewport.x1 + vLight->scissorRect.x1,
					viewDef->viewport.y2 - vLight->scissorRect.y2,
					vLight->scissorRect.x2 + 1 - vLight->scissorRect.x1,
					vLight->scissorRect.y2 + 1 - vLight->scissorRect.y1 );

		currentScissor = vLight->scissorRect;
	}

	// perform setup here that will be constant for all interactions
	if( performStencilTest )
	{
		GL_State(
			GLS_SRCBLEND_ONE |
			GLS_DSTBLEND_ONE |
			GLS_DEPTHMASK |
			depthFunc |
			GLS_STENCIL_FUNC_EQUAL |
			GLS_STENCIL_MAKE_REF( STENCIL_SHADOW_TEST_VALUE ) |
			GLS_STENCIL_MAKE_MASK( STENCIL_SHADOW_MASK_VALUE ) );

	}
	else
	{
		GL_State(
			GLS_SRCBLEND_ONE |
			GLS_DSTBLEND_ONE |
			GLS_DEPTHMASK |
			depthFunc |
			GLS_STENCIL_FUNC_ALWAYS );
	}

	// some rare lights have multiple animating stages, loop over them outside the surface list
	const idMaterial* lightShader = vLight->lightShader;
	const float* lightRegs = vLight->shaderRegisters;

	drawInteraction_t inter = {};
	inter.vLight = vLight;

	//---------------------------------
	// Split out the complex surfaces from the fast-path surfaces
	// so we can do the fast path ones all in a row.
	// The surfaces should already be sorted by space because they
	// are added single-threaded, and there is only a negligable amount
	// of benefit to trying to sort by materials.
	//---------------------------------
	// track F ( F7j ): no cap ( the idStaticLists of 2,048 and 256 dropped the rest of a light's surfaces unlit in a
	// release build; a chunked floor under one light passes 256 ); the lists keep their memory between calls
	idList< const drawSurf_t* >& allSurfaces = interactionSurfaces;
	idList< const drawSurf_t* >& complexSurfaces = interactionComplexSurfaces;
	if( allSurfaces.GetGranularity() != 1024 )		// F7m ( O1-S S-5, O2-S S-8 ): a light's first long chain grows in few steps;
	{											// once, while empty ( SetGranularity resizes a list that holds memory )
		allSurfaces.SetGranularity( 1024 );
		complexSurfaces.SetGranularity( 1024 );
	}
	allSurfaces.SetNum( 0 );
	complexSurfaces.SetNum( 0 );
	for( const drawSurf_t* walk = surfList; walk != NULL; walk = walk->nextOnLight )
	{
		const idMaterial* surfaceShader = walk->material;

		// track F ( F2, D49 ): the difference view's forward picture: the loop lights the listed pairs, so their
		// twins, the lit surfaces kept for the legacy picture, stay out
		if( lightDiffPassA && walk->lightList == &lightListTwinMark )
		{
			continue;
		}

		// X0 ( D83 ): the caller says which side of the SS_FAR split this chain draws
		if( sortFilter == INTERACTION_SORT_BELOW_FAR && surfaceShader->GetSort() >= SS_FAR )
		{
			continue;
		}
		if( sortFilter == INTERACTION_SORT_FAR_AND_ABOVE && surfaceShader->GetSort() < SS_FAR )
		{
			continue;
		}

		if( R_SurfaceUsesGlassPbr( walk ) && surfaceShader->GetGlassPbrParms().dirtMode == GLASS_DIRT_DIFFUSE )
		{
			continue;
		}
		if( refractFilter != REFRACT_FILTER_NONE )
		{
			const bool isActiveRefract = RB_IsActiveRefractSurface( viewDef, walk, stereoEye );
			if( ( refractFilter == REFRACT_FILTER_SKIP_ACTIVE && isActiveRefract )
				|| ( refractFilter == REFRACT_FILTER_ONLY_ACTIVE && !isActiveRefract ) )
			{
				continue;
			}
		}

		// MS A2 ( review fix ): an anisotropic material goes with the complex surfaces, as the draw below never takes it by the
		// fast path; ahead of them it would reset the modifiers the fast-path draws after it rely on ( Neon fix check 1 )
		// WP-RETRO ( Wave 1A ): same for a retroreflective draw in a retro view: its draw carries the packed parms
		if( surfaceShader->GetFastPathBumpImage() && surfaceShader->GetAnisotropy() == 0.0f
			&& !r_pbrDebug.GetBool()
			&& !( shadingRetroView && surfaceShader->TestMaterialFlag( MF_RETROREFLECTIVE ) && surfaceShader->GetRetroWeight() > 0.0f )
			&& !( r_slotMode.GetInteger() > 0 && surfaceShader->HasActiveSlotFamily() )
			&& !( ( r_sss.GetBool() || r_transmission.GetBool() ) && surfaceShader->TestMaterialFlag( MF_SSS ) )
			&& !surfaceShader->HasMaterialSlots() )	// WP-BC7-SLOTS: whatever r_materialSlots, a repurposed RMAO.g needs _ext
		{
			allSurfaces.Append( walk );
		}
		else
		{
			complexSurfaces.Append( walk );
		}
	}
	for( int i = 0; i < complexSurfaces.Num(); i++ )
	{
		allSurfaces.Append( complexSurfaces[i] );
	}

	bool lightDepthBoundsDisabled = false;

	// RB begin
	if( !r_skipShadows.GetBool() && R_ViewLightHasShadowMap( vLight ) )
	{
		const static int JITTER_SIZE = 128;

		// default high quality
		float jitterSampleScale = 1.0f;
		float shadowMapSamples = ( float )r_shadowMapSamples.GetInteger();
		if( ( vLight->noSpecular & viewLight_t::VLSF_FAST_PCF ) != 0 )
		{
			const int dynCap = r_dynamicShadowSamples.GetInteger();
			if( dynCap > 0 && dynCap < ( int )shadowMapSamples )
			{
				shadowMapSamples = ( float )dynCap;
			}
		}

		float jitterTexOffset[4];
		jitterTexOffset[0] = 1.0f / globalImages->blueNoiseImage256->GetUploadWidth();
		jitterTexOffset[1] = 1.0f / globalImages->blueNoiseImage256->GetUploadWidth();

		// TRACK J ( WP-J17 ): the filter rotates only where TAA averages it ( R_ShadowFilterRotates ), held still otherwise
		if( R_ShadowFilterRotates( viewDef ) )
		{
			jitterTexOffset[2] = Sys_Milliseconds() / 1000.0f;
			jitterTexOffset[3] = tr.frameCount % 64;
		}
		else
		{
			jitterTexOffset[2] = 0.0f;
			jitterTexOffset[3] = 0.0f;
		}
		SetFragmentParm( RENDERPARM_JITTERTEXOFFSET, jitterTexOffset ); // rpJitterTexOffset

		if( vLight->parallel )
		{
			float cascadeDistances[4];
			cascadeDistances[0] = viewDef->frustumSplitDistances[0];
			cascadeDistances[1] = viewDef->frustumSplitDistances[1];
			cascadeDistances[2] = viewDef->frustumSplitDistances[2];
			cascadeDistances[3] = viewDef->frustumSplitDistances[3];
			SetFragmentParm( RENDERPARM_CASCADEDISTANCES, cascadeDistances ); // rpCascadeDistances

			// the frontend's far of the last cascade, not the cvar: view depth beyond it has no
			// cascade texels and the shader lights it without a lookup
			float cascadeFar[4];
			cascadeFar[0] = viewDef->shadowCascadeFar;
			cascadeFar[1] = 0.0f;
			cascadeFar[2] = 0.0f;
			cascadeFar[3] = 0.0f;
			SetFragmentParm( RENDERPARM_SHADOWCASCADEFAR, cascadeFar ); // rpShadowCascadeFar
		}

		if( r_useShadowAtlas.GetBool() && vLight->ImageAtlasPlaced() )
		{
			const int atlasSz = r_shadowMapAtlasSize.GetInteger();
			nvrhi::ITexture* cacheTex = R_ShadowCacheAtlasTexture();
			const int cacheSz = ( cacheTex != NULL && cacheTex->getDesc().width > 0 ) ? ( int )cacheTex->getDesc().width : atlasSz;
			const float invAtlas = 1.0f / ( float )atlasSz;
			const float invCache = 1.0f / ( float )cacheSz;
			const bool tileClamp = r_shadowTileClamp.GetBool();

			// cascadeFar[0] preserves viewDef->shadowCascadeFar for parallel lights; [1..3] carry cache scaling & R2-08 clamp pads for all atlas lights
			float cascadeFar[4];
			cascadeFar[0] = vLight->parallel ? viewDef->shadowCascadeFar : 0.0f;
			cascadeFar[1] = ( float )atlasSz * invCache;
			cascadeFar[2] = tileClamp ? ( 0.55f * invAtlas ) : 0.0f;
			cascadeFar[3] = tileClamp ? ( 0.55f * invCache ) : 0.0f;
			SetFragmentParm( RENDERPARM_SHADOWCASCADEFAR, cascadeFar );

			// screen power of two correction factor
			float screenCorrectionParm[4];
			screenCorrectionParm[0] = 1.0f / ( JITTER_SIZE * shadowMapSamples ) ;
			screenCorrectionParm[1] = 1.0f / JITTER_SIZE;
			screenCorrectionParm[2] = invAtlas; // atlas sample scale
			screenCorrectionParm[3] = vLight->parallel ? R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), vLight->shadowSoftHalvings ) : r_shadowMapRegularDepthBiasScale.GetFloat();	// TRACK J ( WP-J10 ): a softened sun's bias grows ( a local light's in its matrices )
			SetFragmentParm( RENDERPARM_SCREENCORRECTIONFACTOR, screenCorrectionParm ); // rpScreenCorrectionFactor

			float jitterTexScale[4];
			// TRACK J ( WP-J10 ): times the light's step share ( 1 = today ); interactionSM's taps take x as their step
			jitterTexScale[0] = r_shadowMapJitterScale.GetFloat() * jitterSampleScale * vLight->ShadowStepScale();	// TODO shadow buffer size fraction shadowMapSize / maxShadowMapSize
			jitterTexScale[1] = vLight->imageSize.x * invAtlas;
			jitterTexScale[2] = vLight->shadowFadeOut;
			jitterTexScale[3] = shadowMapSamples;
			SetFragmentParm( RENDERPARM_JITTERTEXSCALE, jitterTexScale ); // rpJitterTexScale

			// float4
			idVec4 shadowOffsets[6];

			for( int i = 0; i < 6; i++ )
			{
				if( !vLight->IsSidePlaced( i ) )
				{
					shadowOffsets[ i ].Set( 0.0f, 0.0f, 0.0f, 0.0f );
				}
				else
				{
					const bool directCache = vLight->IsSideDirectCache( i );
					const idVec2i origin = vLight->SideAtlasOrigin( i );
					const float invTarget = directCache ? invCache : invAtlas;
					shadowOffsets[ i ].x = origin.x * invTarget + ( directCache ? 2.0f : 0.0f );
					shadowOffsets[ i ].y = origin.y * invTarget;
					shadowOffsets[ i ].z = 0.0f;
					shadowOffsets[ i ].w = 0.0f;
				}
			}

			SetVertexParms( RENDERPARM_SHADOW_ATLAS_OFFSET_0, &shadowOffsets[0][0], 6 );
		}
		else
		{
			// screen power of two correction factor
			float screenCorrectionParm[4];
			screenCorrectionParm[0] = 1.0f / ( JITTER_SIZE * shadowMapSamples ) ;
			screenCorrectionParm[1] = 1.0f / JITTER_SIZE;
			screenCorrectionParm[2] = 1.0f / shadowMapResolutions[vLight->shadowLOD];
			screenCorrectionParm[3] = vLight->parallel ? R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), vLight->shadowSoftHalvings ) : r_shadowMapRegularDepthBiasScale.GetFloat();	// TRACK J ( WP-J10 ): a softened sun's bias grows ( a local light's in its matrices )
			SetFragmentParm( RENDERPARM_SCREENCORRECTIONFACTOR, screenCorrectionParm ); // rpScreenCorrectionFactor

			float jitterTexScale[4];
			// TRACK J ( WP-J10 ): times the light's step share, as above
			jitterTexScale[0] = r_shadowMapJitterScale.GetFloat() * jitterSampleScale * vLight->ShadowStepScale();	// TODO shadow buffer size fraction shadowMapSize / maxShadowMapSize
			jitterTexScale[1] = r_shadowMapJitterScale.GetFloat() * jitterSampleScale * vLight->ShadowStepScale();
			jitterTexScale[2] = vLight->shadowFadeOut;
			jitterTexScale[3] = shadowMapSamples;
			SetFragmentParm( RENDERPARM_JITTERTEXSCALE, jitterTexScale ); // rpJitterTexScale
		}

	}
	// RB end

	const float lightScale = R_LightScaleForView( viewDef ) * vLight->cullFade;	// TRACK J ( WP-J33 ): RB-4, 3 in a grid capture

	const bool bounceNoSpecOnly = ( vLight->noSpecular & viewLight_t::VLSF_BOUNCE_NOSPEC ) != 0
								  && ( vLight->noSpecular & viewLight_t::VLSF_NO_SPECULAR ) == 0;
	if( bounceNoSpecOnly )
	{
		idVec4 modShading;
		memcpy( modShading.ToFloatPtr(), renderProgManager.GetUniformValue( RENDERPARM_SHADING ), sizeof( idVec4 ) );
		uint32 sw = ( uint32 )idMath::Ftoi( modShading.z + 0.5f );
		sw |= 256u;
		modShading.z = ( float )sw;
		SetFragmentParm( RENDERPARM_SHADING, modShading.ToFloatPtr() );
	}

	for( int lightStageNum = 0; lightStageNum < lightShader->GetNumStages(); lightStageNum++ )
	{
		const shaderStage_t*	lightStage = lightShader->GetStage( lightStageNum );

		// ignore stages that fail the condition
		if( !lightRegs[ lightStage->conditionRegister ] )
		{
			continue;
		}

		const idVec4 lightColor(
			lightScale * lightRegs[ lightStage->color.registers[0] ],
			lightScale * lightRegs[ lightStage->color.registers[1] ],
			lightScale * lightRegs[ lightStage->color.registers[2] ],
			lightRegs[ lightStage->color.registers[3] ] );

		// apply the world-global overbright and the 2x factor for specular
		idVec4 diffuseColor = lightColor;

		// RB: the BFG edition has exagerated specular lighting compared to vanilla Doom 3
		// turn this back to 1.0
		idVec4 specularColor = lightColor * 1.0f;
// jmarshall
		if( ( vLight->noSpecular & viewLight_t::VLSF_NOSPEC_MASK ) != 0 )	//puncho - E-R4-3 (L-D1): the view light's copy, not the definition
		{
			specularColor.Zero();
		}
// jmarshall end

		float lightTextureMatrix[16];
		if( lightStage->texture.hasMatrix )
		{
			RB_GetShaderTextureMatrix( lightRegs, &lightStage->texture, lightTextureMatrix );
		}

		//puncho start - an emitter samples neither of these: in main() of interaction.ps.hlsl and
		// interactionSM.ps.hlsl, EMEvaluate replaces the two idtex2Dproj samples ( an emitter is never
		// ambient ). Binding a shared neutral image instead of the light's own makes the two paths visibly
		// different in a capture, drops two per-stage image binds, and keeps units 3 and 4 of slot 2
		// identical across the whole emitter phase. Substitute, never skip: GetCurrentBindingLayout builds
		// that slot unconditionally from GetImageAt( 3 ) and GetImageAt( 4 ), GetImageAt does not
		// null-check, and those units are also the ambient pass's BRDF LUT and SSAO target. White is the
		// identity of the lightProjRGB * lightFalloffRGB product, and is the same neutral the IBL path
		// already binds to unit 4.
		if( R_LightUsesEmitterPath( vLight ) )
		{
			GL_SelectTexture( INTERACTION_TEXUNIT_FALLOFF );
			globalImages->whiteImage->Bind();

			GL_SelectTexture( INTERACTION_TEXUNIT_PROJECTION );
			globalImages->whiteImage->Bind();
		}
		else
		{
			// texture 1 will be the light falloff texture
			GL_SelectTexture( INTERACTION_TEXUNIT_FALLOFF );
			vLight->falloffImage->Bind();

			// texture 2 will be the light projection texture
			GL_SelectTexture( INTERACTION_TEXUNIT_PROJECTION );
			lightStage->texture.image->Bind();
		}
		//puncho end

		//puncho start
		if( R_LightUsesEmitterPath( vLight ) )
		{
			//puncho - reconcile: emitter in place of the math light; packed once per view by R_AddSingleLight
			const viewEmitter_t* em = vLight->emitter;
			SetFragmentParm( RENDERPARM_USER0, em->parms[0].ToFloatPtr() );
			SetFragmentParm( RENDERPARM_USER1, em->parms[1].ToFloatPtr() );
			SetFragmentParm( RENDERPARM_USER2, em->parms[2].ToFloatPtr() );
		}
		else
		{
			// mode 0 selects the light's textures; the slots are still written, so no draw of this light
			// sees the previous emitter's values
			const idVec4 zero( 0.0f, 0.0f, 0.0f, 0.0f );
			SetFragmentParm( RENDERPARM_USER0, zero.ToFloatPtr() );
			SetFragmentParm( RENDERPARM_USER1, zero.ToFloatPtr() );
			SetFragmentParm( RENDERPARM_USER2, zero.ToFloatPtr() );
		}
		//puncho end

		// texture 5 will be the shadow maps array
		GL_SelectTexture( INTERACTION_TEXUNIT_SHADOWMAPS );
		if( r_useShadowAtlas.GetBool() )
		{
			globalImages->shadowAtlasImage->Bind();
		}
		else if( R_ViewLightHasShadowMap( vLight ) )
		{
			// A light with no shadow map would index shadowImage[-1]. Binding nothing is safe:
			// the unshadowed program's binding layout never reads this unit.
			globalImages->shadowImage[vLight->shadowLOD]->Bind();
		}

		// texture 6 will be the jitter texture for soft shadowing
		GL_SelectTexture( INTERACTION_TEXUNIT_JITTER );
		globalImages->blueNoiseImage256->Bind();

		// force the light textures to not use anisotropic filtering, which is wasted on them
		// all of the texture sampler parms should be constant for all interactions, only
		// the actual texture image bindings will change

		//----------------------------------
		// For all surfaces on this light list, generate an interaction for this light stage
		//----------------------------------

		// setup renderparms assuming we will be drawing trivial surfaces first
		RB_SetupForFastPathInteractions( diffuseColor, specularColor );

		// even if the space does not change between light stages, each light stage may need a different lightTextureMatrix baked in
		currentSpace = NULL;

		for( int sortedSurfNum = 0; sortedSurfNum < allSurfaces.Num(); sortedSurfNum++ )
		{
			const drawSurf_t* const surf = allSurfaces[ sortedSurfNum ];

			const idMaterial* surfaceShader = surf->material;
			const float* surfaceRegs = surf->shaderRegisters;

			inter.surf = surf;

			// track F ( F7m, review O2-S S-1 ): this pass does not join draws: its lookahead, run for every lit draw, cost
			// more on many-light maps than the joins of lights that keep chunks whole saved

			// change the MVP matrix, view/light origin and light projection vectors if needed
			if( surf->space != currentSpace )
			{
				currentSpace = surf->space;

				// turn off the light depth bounds test if this model is rendered with a depth hack
				if( useLightDepthBounds )
				{
					if( !surf->space->weaponDepthHack && surf->space->modelDepthHack == 0.0f )
					{
						if( lightDepthBoundsDisabled )
						{
							GL_DepthBoundsTest( vLight->scissorRect.zmin, vLight->scissorRect.zmax );
							lightDepthBoundsDisabled = false;
						}
					}
					else
					{
						if( !lightDepthBoundsDisabled )
						{
							GL_DepthBoundsTest( 0.0f, 0.0f );
							lightDepthBoundsDisabled = true;
						}
					}
				}

				// model-view-projection
				RB_SetMVP( surf->space->mvp );

				// RB begin
				idRenderMatrix modelMatrix;
				idRenderMatrix::Transpose( *( idRenderMatrix* )surf->space->modelMatrixRel, modelMatrix );

				SetVertexParms( RENDERPARM_MODELMATRIX_X, modelMatrix[0], 4 );

				// for determining the shadow mapping cascades
				idRenderMatrix modelViewMatrix, tmp;
				idRenderMatrix::Transpose( *( idRenderMatrix* )surf->space->modelViewMatrix, modelViewMatrix );
				SetVertexParms( RENDERPARM_MODELVIEWMATRIX_X, modelViewMatrix[0], 4 );

				idVec4 globalLightOrigin( vLight->globalLightOrigin.x, vLight->globalLightOrigin.y, vLight->globalLightOrigin.z, 1.0f );
				SetVertexParm( RENDERPARM_GLOBALLIGHTORIGIN, globalLightOrigin.ToFloatPtr() );
				// RB end

				// tranform the light/view origin into model local space
				idVec4 localLightOrigin( 0.0f );
				idVec4 localViewOrigin( 1.0f );
				R_GlobalPointToLocal( surf->space->modelMatrixRel, vLight->globalLightOrigin, localLightOrigin.ToVec3() );
				// TRACK J ( WP-J10 ): w = the lamp ( 0 = a point, today ): its radius R, or on a parallel light MINUS sin of the sun's angular
				// radius, the sign telling interaction.ps.hlsl ( no parallel permutation ) to take it as it is; interaction.vs.hlsl and
				// interactionSM.vs.hlsl take only dot3 of the vector built from it, their pixel stages read it for the highlight.
				// interactionAmbient.vs.hlsl normalizes that vector with its w: an ambient light's lampRadius is 0 ( R_LightLampRadius )
				localLightOrigin.w = vLight->parallel ? -vLight->lampRadius : vLight->lampRadius;
				localViewOrigin.ToVec3() = surf->space->localViewOrigin;

				// set the local light/view origin
				SetVertexParm( RENDERPARM_LOCALLIGHTORIGIN, localLightOrigin.ToFloatPtr() );
				SetVertexParm( RENDERPARM_LOCALVIEWORIGIN, localViewOrigin.ToFloatPtr() );

				// transform the light project into model local space
				idPlane lightProjection[4];
				for( int i = 0; i < 4; i++ )
				{
					R_GlobalPlaneToLocal( surf->space->modelMatrixRel, vLight->lightProject[i], lightProjection[i] );
				}

				// optionally multiply the local light projection by the light texture matrix
				//puncho start - an emitter's S and T are its light-local position, never a texture's
				if( lightStage->texture.hasMatrix && !R_LightUsesEmitterPath( vLight ) )
				{
					RB_BakeTextureMatrixIntoTexgen( lightProjection, lightTextureMatrix );
				}
				//puncho end

				// set the light projection
				SetVertexParm( RENDERPARM_LIGHTPROJECTION_S, lightProjection[0].ToFloatPtr() );
				SetVertexParm( RENDERPARM_LIGHTPROJECTION_T, lightProjection[1].ToFloatPtr() );
				SetVertexParm( RENDERPARM_LIGHTPROJECTION_Q, lightProjection[2].ToFloatPtr() );
				SetVertexParm( RENDERPARM_LIGHTFALLOFF_S, lightProjection[3].ToFloatPtr() );

				// RB begin
				if( !r_skipShadows.GetBool() && vLight->ImageAtlasPlaced() )
				{
					if( vLight->parallel )
					{
						for( int i = 0; i < ( r_shadowMapSplits.GetInteger() + 1 ); i++ )
						{
							idRenderMatrix modelToShadowMatrix;
							idRenderMatrix::Multiply( vLight->shadowV[i], modelMatrix, modelToShadowMatrix );

							idRenderMatrix shadowClipMVP;
							idRenderMatrix::Multiply( vLight->shadowP[i], modelToShadowMatrix, shadowClipMVP );

							idRenderMatrix shadowWindowMVP;
							idRenderMatrix::Multiply( renderMatrix_clipSpaceToWindowSpace, shadowClipMVP, shadowWindowMVP );

							SetVertexParms( ( renderParm_t )( RENDERPARM_SHADOW_MATRIX_0_X + i * 4 ), shadowWindowMVP[0], 4 );
						}
					}
					else if( vLight->pointLight )
					{
						static const float alwaysLitShadowMVP[16] =
						{
							0.0f, 0.0f, 0.0f,  0.0f,
							0.0f, 0.0f, 0.0f,  0.0f,
							0.0f, 0.0f, 0.0f, -1.0f,
							0.0f, 0.0f, 0.0f,  1.0f
						};
						for( int i = 0; i < 6; i++ )
						{
							if( r_useShadowAtlas.GetBool() && !vLight->IsSidePlaced( i ) )
							{
								SetVertexParms( ( renderParm_t )( RENDERPARM_SHADOW_MATRIX_0_X + i * 4 ), alwaysLitShadowMVP, 4 );
								continue;
							}
							idRenderMatrix modelToShadowMatrix;
							idRenderMatrix::Multiply( vLight->shadowV[i], modelMatrix, modelToShadowMatrix );

							idRenderMatrix shadowClipMVP;
							idRenderMatrix::Multiply( vLight->shadowP[i], modelToShadowMatrix, shadowClipMVP );

							idRenderMatrix shadowWindowMVP;
							idRenderMatrix::Multiply( renderMatrix_clipSpaceToWindowSpace, shadowClipMVP, shadowWindowMVP );
							R_SoftShadowDepthShift( shadowWindowMVP[2], shadowWindowMVP[3], vLight->shadowSoftHalvings );		// TRACK J ( WP-J10 ): a softened light's receivers nearer

							SetVertexParms( ( renderParm_t )( RENDERPARM_SHADOW_MATRIX_0_X + i * 4 ), shadowWindowMVP[0], 4 );
						}
					}
					else
					{
						// spot light

						idRenderMatrix modelToShadowMatrix;
						idRenderMatrix::Multiply( vLight->shadowV[0], modelMatrix, modelToShadowMatrix );

						idRenderMatrix shadowClipMVP;
						idRenderMatrix::Multiply( vLight->shadowP[0], modelToShadowMatrix, shadowClipMVP );
						R_SoftShadowDepthShift( shadowClipMVP[2], shadowClipMVP[3], vLight->shadowSoftHalvings );		// TRACK J ( WP-J10 ): a softened light's receivers nearer

						SetVertexParms( ( renderParm_t )( RENDERPARM_SHADOW_MATRIX_0_X ), shadowClipMVP[0], 4 );
					}
				}
				// RB end
			}

			// check for the fast path ( MS A2: not for an anisotropic material, whose anisotropy the fast path cannot carry;
			// WP-RETRO ( Wave 1A ): nor for a retroreflective one in a retro view, whose packed parms it cannot carry either )
			if( surfaceShader->GetFastPathBumpImage() && !r_skipInteractionFastPath.GetBool() && surfaceShader->GetAnisotropy() == 0.0f
				&& !r_pbrDebug.GetBool()
				&& !( shadingRetroView && surfaceShader->TestMaterialFlag( MF_RETROREFLECTIVE ) && surfaceShader->GetRetroWeight() > 0.0f )
				&& !( r_slotMode.GetInteger() > 0 && surfaceShader->HasActiveSlotFamily() )
				&& !( ( r_sss.GetBool() || r_transmission.GetBool() ) && surfaceShader->TestMaterialFlag( MF_SSS ) )
				&& !surfaceShader->HasMaterialSlots() )	// WP-BC7-SLOTS: whatever r_materialSlots, a repurposed RMAO.g needs _ext
			{
				renderLog.OpenBlock( surf->material->GetName(), colorMdGrey );

				inter.bumpImage = surfaceShader->GetFastPathBumpImage();
				inter.specularImage = surfaceShader->GetFastPathSpecularImage();
				inter.diffuseImage = surfaceShader->GetFastPathDiffuseImage();

				DrawSingleInteraction( &inter, true, false, true );

				renderLog.CloseBlock();
				continue;
			}

			renderLog.OpenBlock( surf->material->GetName(), colorMdGrey );

			inter.bumpImage = NULL;
			inter.specularImage = NULL;
			inter.diffuseImage = NULL;
			inter.diffuseColor[0] = inter.diffuseColor[1] = inter.diffuseColor[2] = inter.diffuseColor[3] = 0;
			inter.specularColor[0] = inter.specularColor[1] = inter.specularColor[2] = inter.specularColor[3] = 0;

			// go through the individual surface stages
			//
			// This is somewhat arcane because of the old support for video cards that had to render
			// interactions in multiple passes.
			//
			// We also have the very rare case of some materials that have conditional interactions
			// for the "hell writing" that can be shined on them.
			for( int surfaceStageNum = 0; surfaceStageNum < surfaceShader->GetNumStages(); surfaceStageNum++ )
			{
				const shaderStage_t*	surfaceStage = surfaceShader->GetStage( surfaceStageNum );

				switch( surfaceStage->lighting )
				{
					case SL_COVERAGE:
					{
						// ignore any coverage stages since they should only be used for the depth fill pass
						// for diffuse stages that use alpha test.
						break;
					}
					case SL_AMBIENT:
					{
						// ignore ambient stages while drawing interactions
						break;
					}
					case SL_BUMP:
					{
						// ignore stage that fails the condition
						if( !surfaceRegs[ surfaceStage->conditionRegister ] )
						{
							break;
						}
						// draw any previous interaction
						if( inter.bumpImage != NULL )
						{
							DrawSingleInteraction( &inter, false, false, true );
						}
						inter.bumpImage = surfaceStage->texture.image;
						inter.diffuseImage = NULL;
						inter.specularImage = NULL;
						inter.specularColor.Zero();
						SetupInteractionStage( surfaceStage, surfaceRegs, NULL, inter.bumpMatrix, NULL );
						break;
					}
					case SL_DIFFUSE:
					{
						// ignore stage that fails the condition
						if( !surfaceRegs[ surfaceStage->conditionRegister ] )
						{
							break;
						}
						// draw any previous interaction
						if( inter.diffuseImage != NULL )
						{
							DrawSingleInteraction( &inter, false, false, true );
						}
						inter.diffuseImage = surfaceStage->texture.image;
						inter.vertexColor = surfaceStage->vertexColor;
						SetupInteractionStage( surfaceStage, surfaceRegs, diffuseColor.ToFloatPtr(),
											   inter.diffuseMatrix, inter.diffuseColor.ToFloatPtr() );
						break;
					}
					case SL_SPECULAR:
					{
						// ignore stage that fails the condition
						if( !surfaceRegs[ surfaceStage->conditionRegister ] )
						{
							break;
						}
						const bool legacyNoSpec = ( vLight->noSpecular & viewLight_t::VLSF_NO_SPECULAR ) != 0;
						const bool bounceNoSpec = ( vLight->noSpecular & viewLight_t::VLSF_BOUNCE_NOSPEC ) != 0;
						const bool isPbrRmaod = surfaceStage->texture.image != NULL && surfaceStage->texture.image->GetUsage() == TD_SPECULAR_PBR_RMAOD;
						const bool slotKeepNoSpec = legacyNoSpec && ( ( r_slotMode.GetInteger() > 0 && surfaceShader->HasActiveSlotFamily() ) || ( r_sss.GetBool() && surfaceShader->HasSlotSss() ) )
													&& isPbrRmaod;
						// WP-BC7-SLOTS: specSlot sss reads its wrap mask from the specular map's .g, so a noSpecular light keeps the stage
						// ( with a zero colour ) as slot sss does for .a
						const bool specGSssKeepNoSpec = legacyNoSpec && shadingMaterialSlotsView && surfaceShader->GetSpecGSlotMode() == SPEC_G_SLOT_SSS
														&& surfaceStage->texture.image != NULL
														&& ( isPbrRmaod || surfaceStage->texture.image->GetUsage() == TD_SPECULAR_PBR_RMAO );
						const bool keepPbrBounceNoSpec = bounceNoSpec && !legacyNoSpec;
						const bool keepSpecZero = slotKeepNoSpec || specGSssKeepNoSpec || keepPbrBounceNoSpec;
						if( ( ( vLight->noSpecular & viewLight_t::VLSF_NOSPEC_MASK ) != 0 ) && !keepSpecZero ) // SRS - From RB forums //puncho - E-R4-3 (L-D1): the view light's copy
						{
							break;
						}
						// draw any previous interaction
						if( inter.specularImage != NULL )
						{
							DrawSingleInteraction( &inter, false, false, true );
						}
						inter.specularImage = surfaceStage->texture.image;
						inter.vertexColor = surfaceStage->vertexColor;
						SetupInteractionStage( surfaceStage, surfaceRegs, keepSpecZero ? vec4_zero.ToFloatPtr() : specularColor.ToFloatPtr(),
											   inter.specularMatrix, inter.specularColor.ToFloatPtr() );
						break;
					}
				}
			}

			// draw the final interaction
			DrawSingleInteraction( &inter, false, false, true );

			renderLog.CloseBlock();
		}
	}

	if( bounceNoSpecOnly )
	{
		// WP-BC7-SLOTS: clear only bounceNoSpecOnly's bit 8 in the live value; the per-draw lazy bits ( 7, 9..14 ) the
		// light's last draw left stay as DrawSingleInteraction tracks them, instead of a stale snapshot from before the light
		idVec4 restShading;
		memcpy( restShading.ToFloatPtr(), renderProgManager.GetUniformValue( RENDERPARM_SHADING ), sizeof( idVec4 ) );
		const uint32 restSw = ( uint32 )idMath::Ftoi( restShading.z + 0.5f ) & ~256u;
		restShading.z = ( float )restSw;
		SetFragmentParm( RENDERPARM_SHADING, restShading.ToFloatPtr() );
	}

	if( useLightDepthBounds && lightDepthBoundsDisabled )
	{
		GL_DepthBoundsTest( vLight->scissorRect.zmin, vLight->scissorRect.zmax );
	}

	const float zeroLfParms[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	SetFragmentParm( RENDERPARM_LIGHTFROXEL_PARMS, zeroLfParms );
	renderProgManager.Unbind();
	currentInteractionLightFroxelRow = 0;
}

// RB begin

/*
=========================================================================================

AMBIENT PASS RENDERING

=========================================================================================
*/

// ---- TRACK F ( F4 ): the surfaces ForwardPass( translucent ) draws ----
/*
==================
R_ForwardTranslucentSurf

A view surface that ForwardPass( translucent ) draws: translucent, of sort SS_FAR or above, and listing lights ( the
frontend lists a translucent surface's lights only then, R_LightListTakePair ). The same test of the list as
DrawSingleInteraction's, after the material's, whose fields the loop reads anyway
==================
*/
static bool R_ForwardTranslucentSurf( const drawSurf_t* surf, bool listsActive, bool pprTransActive )
{
	if( surf == NULL || surf->material == NULL || surf->material->Coverage() != MC_TRANSLUCENT || surf->material->GetSort() < SS_FAR )
	{
		return false;
	}
	if( R_SurfaceUsesGlassPbr( surf ) && surf->material->GetGlassPbrParms().dirtMode == GLASS_DIRT_DIFFUSE )
	{
		return false;
	}
	if( listsActive && surf->lightList != NULL && surf->lightList->run != NULL )
	{
		return true;
	}
	return R_PprTranslucentSurf( surf, pprTransActive );
}
// ---- END TRACK F ----

/*
==================
idRenderBackend::AmbientPass
==================
*/
void idRenderBackend::AmbientPass( const drawSurf_t* const* drawSurfs, int numDrawSurfs, bool fillGbuffer,
								   const int stereoEye, const refractFilter_t refractFilter, const bool openMainBlock )
{
	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();

	if( numDrawSurfs == 0 )
	{
		return;
	}

	if( !drawSurfs )
	{
		return;
	}

	// if we are just doing 2D rendering, no need to fill the depth buffer
	if( viewDef->viewEntitys == NULL )
	{
		return;
	}

	if( viewDef->renderView.rdflags & RDF_NOAMBIENT )
	{
		return;
	}

	// ---- TRACK J ( WP-J34 ): a probe capture fills no G-buffer ( nothing in it reads one ), as RDF_NOAMBIENT skipped it ----
	if( fillGbuffer && ( viewDef->renderView.rdflags & RDF_PROBECAPTURE ) )
	{
		return;
	}
	// ---- END TRACK J ----
	if( fillGbuffer )
	{
		R_BakeCountScreenPass( viewDef, BAKE_PASS_GBUFFER );		// TRACK J ( bake prep, step 5; Neon's review B3: a grid capture after bounce 1 fills it )
	}

	// track F ( F2 ): in a view with light lists this pass is the forward pass ( the lit surfaces' ambient term and
	// their listed lights in one draw ), timed as such: the HUD's Forward row
	// F4: and when ForwardPass( translucent ) draws the listed glass through this loop, a block of its own ( D70 )
	const renderLogMainBlock_t litBlock = forwardTranslucent ? MRB_FORWARD_TRANSLUCENT : ( ( viewDef->listsBuilt && ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) == 0 ) ? MRB_FORWARD_PASS : MRB_AMBIENT_PASS );
	if( openMainBlock )
	{
		renderLog.OpenMainBlock( fillGbuffer ? MRB_FILL_GEOMETRY_BUFFER : litBlock );
	}
	renderLog.OpenBlock( fillGbuffer ? "Fill_GeometryBuffer" : ( forwardTranslucent ? "Render_ForwardTranslucent" : "Render_AmbientPass" ), colorBlue );
	ResetGraphicsStateCache();

	// make sure rpWindowCoord is set even without post processing surfaces in the view
	int x = viewDef->viewport.x1;
	int y = viewDef->viewport.y1;
	int	w = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	int	h = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

	// window coord to 0.0 to 1.0 conversion
	float windowCoordParm[4];
	windowCoordParm[0] = 1.0f / w;
	windowCoordParm[1] = 1.0f / h;
	windowCoordParm[2] = w;
	windowCoordParm[3] = h;
	renderProgManager.SetUniformValue( RENDERPARM_WINDOWCOORD, windowCoordParm ); // rpWindowCoord

	if( fillGbuffer )
	{
		nvrhi::ITexture* normalsTex = globalImages->gbufferNormalsRoughnessImage->GetTextureHandle();
		const nvrhi::TextureDesc& nDesc = normalsTex->getDesc();
		if( x > 0 || y > 0 || ( x + w ) < ( int )nDesc.width || ( y + h ) < ( int )nDesc.height )
		{
			commandList->clearTextureFloat( normalsTex, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
			ResetGraphicsStateCache();
		}
	}

	// RB: TODO remove this
	// ---- TRACK J ( WP-J28 ) ----
	// the SSAO debug quad never draws in a bake capture: it would draw over the atlas the bake is writing
	if( !fillGbuffer && r_useSSAO.GetBool() && r_ssaoDebug.GetBool() && !forwardTranslucent && !( viewDef->renderView.rdflags & RDF_IRRADIANCE ) )		// F4: the glass's call draws no debug quad
	// ---- END TRACK J ----
	{
		GL_State( GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS | GLS_CULL_TWOSIDED );

		// We just want to do a quad pass - so make sure we disable any texgen and
		// set the texture matrix to the identity so we don't get anomalies from
		// any stale uniform data being present from a previous draw call
		const float texS[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
		const float texT[4] = { 0.0f, 1.0f, 0.0f, 0.0f };
		renderProgManager.SetRenderParm( RENDERPARM_TEXTUREMATRIX_S, texS );
		renderProgManager.SetRenderParm( RENDERPARM_TEXTUREMATRIX_T, texT );

		// disable any texgen
		const float texGenEnabled[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		renderProgManager.SetRenderParm( RENDERPARM_TEXGEN_0_ENABLED, texGenEnabled );

		currentSpace = NULL;
		RB_SetMVP( renderMatrix_fullscreen );

		renderProgManager.BindShader_Texture();
		GL_Color( 1, 1, 1, 1 );

		GL_SelectTexture( 0 );
		globalImages->ambientOcclusionImage[0]->Bind();

		//commonPasses.BlitTexture( commandList, (nvrhi::IFramebuffer*)globalFramebuffers.hdrFBO->GetApiObject(), globalImages->ambientOcclusionImage[0]->GetTextureHandle().Get(), &bindingCache );

		DrawElementsWithCounters( &unitSquareSurface );

		renderProgManager.Unbind();
		GL_State( GLS_DEFAULT );

		SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );

		renderLog.CloseBlock();
		if( openMainBlock )
		{
			renderLog.CloseMainBlock( fillGbuffer ? MRB_FILL_GEOMETRY_BUFFER : litBlock );
		}
		return;
	}

	if( fillGbuffer )
	{
		globalFramebuffers.geometryBufferFBO->Bind();

		GL_Clear( true, false, false, 0, 0.0f, 0.0f, 0.0f, 1.0f );
	}

	// RB: not needed
	// GL_StartDepthPass( backEnd.viewDef->scissor );

	// force MVP change on first surface
	currentSpace = NULL;

	// draw all the subview surfaces, which will already be at the start of the sorted list,
	// with the general purpose path
	GL_State( GLS_DEFAULT );

#define BLEND_NORMALS 1

	// RB: even use additive blending to blend the normals
	//GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );

	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );

	GL_Color( colorWhite );

	idVec4 diffuseColor;
	idVec4 specularColor;
	idVec4 ambientColor;

	if( viewDef->renderView.rdflags & RDF_IRRADIANCE )
	{
		// ---- TRACK J ( WP-J28 ) ----
		const float bounceGain = ( tr.bake != NULL ) ? tr.bake->bounceGain : 1.0f;
		diffuseColor = colorWhite;
		specularColor = vec4_zero;
		ambientColor.Set( bounceGain, bounceGain, bounceGain, 1.0f );
		// ---- END TRACK J ----
		// ---- TRACK J ( WP-J34 ): PB-3 ( a ): a probe capture's bounce, 1.5 for the reflection, 1 for the harmonics ----
		if( viewDef->renderView.rdflags & RDF_PROBECAPTURE )
		{
			const float probeAmbient = ( viewDef->renderView.rdflags & RDF_PROBEHARMONICS ) ? ENVPROBE_BOUNCE_AMBIENT_HARMONICS : ENVPROBE_BOUNCE_AMBIENT_REFLECTION;
			ambientColor.Set( probeAmbient, probeAmbient, probeAmbient, 1.0f );
		}
		// ---- END TRACK J ----
	}
	else
	{
		const float lightScale = R_LightScaleForView( viewDef );	// TRACK J ( WP-J33 ): RB-4, 3 in a grid capture's subview
		const idVec4 lightColor = colorWhite * lightScale;

		// apply the world-global overbright and tune down specular a bit so we have less fresnel overglow
		diffuseColor = lightColor;
		specularColor = lightColor;// * 0.5f;

		float ambientBoost = 1.0f;

		ambientColor.x = r_forceAmbient.GetFloat() * ambientBoost;
		ambientColor.y = r_forceAmbient.GetFloat() * ambientBoost;
		ambientColor.z = r_forceAmbient.GetFloat() * ambientBoost;
		ambientColor.w = 1;
	}

	renderProgManager.SetRenderParm( RENDERPARM_AMBIENT_COLOR, ambientColor.ToFloatPtr() );

	bool useIBL = !fillGbuffer;

	// setup renderparms assuming we will be drawing trivial surfaces first
	RB_SetupForFastPathInteractions( diffuseColor, specularColor );
	prevFillGbufferSvc = SVC_IGNORE;

	// ---- WP-R0 ( Wave 1A ): the G-buffer fill's normal fix. rpPSXDistortions.w is the fill's mode for
	// gbuffer.ps.hlsl and ssr_gbuffer.ps.hlsl: -1 a plain surface, -2 a complementary vertex-blend one whose later
	// interactions add weighted ( SetVertexParm writes the lane both stages read ). The lane holds
	// r_aoMicroShadows for the lit passes: save it here, put it back before returning ----
	const bool gbufNormalFix = fillGbuffer && r_gbufferNormalFix.GetBool();
	float savedPsx[4];
	float psxParms[4];
	if( gbufNormalFix )
	{
		memcpy( savedPsx, renderProgManager.GetUniformValue( RENDERPARM_PSX_DISTORTIONS ), sizeof( savedPsx ) );
		psxParms[0] = savedPsx[0];
		psxParms[1] = savedPsx[1];
		psxParms[2] = savedPsx[2];
		psxParms[3] = -1.0f;
		SetVertexParm( RENDERPARM_PSX_DISTORTIONS, psxParms );
	}
	// ---- END WP-R0 ----

	const bool listsActive = viewDef->listsBuilt && viewDef->lightListView != NULL && !r_skipInteractions.GetBool();
	const bool pprTransActive = pprTranslucentReady;
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* drawSurf = drawSurfs[i];
		const idMaterial* surfaceMaterial = drawSurf->material;

		// ---- TRACK F ( F4 ): ForwardPass( translucent ) draws the listed glass + translucent PPR planes ----
		const bool transPprSurf = forwardTranslucent && R_PprTranslucentSurf( drawSurf, pprTransActive );
		if( forwardTranslucent && !R_ForwardTranslucentSurf( drawSurf, listsActive, pprTransActive ) )
		{
			continue;
		}
		if( forwardTranslucent && refractFilter != REFRACT_FILTER_NONE )
		{
			const bool isActiveRefract = RB_IsActiveRefractSurface( viewDef, drawSurf, stereoEye );
			if( ( refractFilter == REFRACT_FILTER_SKIP_ACTIVE && isActiveRefract )
				|| ( refractFilter == REFRACT_FILTER_ONLY_ACTIVE && !isActiveRefract ) )
			{
				continue;
			}
		}
		// ---- END TRACK F ----

		bool dlAmbientDecalTmp = false;
		const decalProjRuntime_t* dlAmbientRtTmp = NULL;
		const bool dualLayerSurf = !forwardTranslucent && R_DualLayerDrawActive( viewDef, drawSurf, dlAmbientDecalTmp, dlAmbientRtTmp );

		// translucent surfaces don't put anything in the depth buffer and don't
		// test against it, which makes them fail the mirror clip plane operation
		if( surfaceMaterial->Coverage() == MC_TRANSLUCENT && !forwardTranslucent )
		{
			continue;
		}

		// get the expressions for conditionals / color / texcoords
		const float* surfaceRegs = drawSurf->shaderRegisters;

		// if all stages of a material have been conditioned off, don't do anything
		int stage = 0;
		for( ; stage < surfaceMaterial->GetNumStages(); stage++ )
		{
			const shaderStage_t* pStage = surfaceMaterial->GetStage( stage );
			// check the stage enable condition
			if( surfaceRegs[ pStage->conditionRegister ] != 0 )
			{
				break;
			}
		}
		if( stage == surfaceMaterial->GetNumStages() && !( surfaceMaterial->GetNumStages() == 0 && transPprSurf ) )
		{
			continue;
		}

		//bool isWorldModel = ( drawSurf->space->entityDef->parms.origin == vec3_origin );

		//if( isWorldModel )
		//{
		//	renderProgManager.BindShader_VertexLighting();
		//}
		//else
		{
			if( fillGbuffer )
			{
				// TODO support PBR textures and store roughness in the alpha channel

				// fill geometry buffer with normal/roughness information
				if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_SmallGeometryBufferSkinned();
				}
				else
				{
					renderProgManager.BindShader_SmallGeometryBuffer();
				}
				// ---- TRACK K ( WP-K4 ): DrawSingleInteraction binds the ROUGHNESS program for it ----
				// the view weapon, drawn with a depth hack, never writes a roughness: it reflects nothing and is never a mirror
				// ( the proposal's 7: WP-K5 keeps it out of the trace )
				// TRACK K ( WP-K5 ): nor a depth-hacked model ( Neon's design read, D ); WP-PPR1: planar MF_PPR or curved 0xFF fallback
				const bool depthEligible = !drawSurf->space->weaponDepthHack && drawSurf->space->modelDepthHack == 0.0f;
				const bool isPprOpaqueSurf = depthEligible && pprOpaqueView && surfaceMaterial->TestMaterialFlag( MF_PPR )
											 && drawSurf->pprPanelId >= 1 && drawSurf->pprPanelId <= PPR_MAX_PLANES;
				const bool isSsrSurf = depthEligible && ssrView
									   && ( surfaceMaterial->TestMaterialFlag( MF_SSR )
											|| ( surfaceMaterial->TestMaterialFlag( MF_PPR ) && drawSurf->pprPanelId == 0xFF ) );
				ssrRoughSurf = isPprOpaqueSurf || isSsrSurf || ( depthEligible && ssrCensusView && R_SsrOneInteraction( surfaceMaterial ) );
				// ---- TRACK K end ----
			}
		}

		// change the matrix if needed
		if( drawSurf->space != currentSpace )
		{
			currentSpace = drawSurf->space;

			RB_SetMVP( drawSurf->space->mvp );

			// tranform the view origin into model local space
			idVec4 localViewOrigin( 1.0f );
			localViewOrigin.ToVec3() = drawSurf->space->localViewOrigin;
			SetVertexParm( RENDERPARM_LOCALVIEWORIGIN, localViewOrigin.ToFloatPtr() );

			// RB: if we want to store the normals in world space so we need the model -> world matrix
			idRenderMatrix modelMatrix;
			idRenderMatrix::Transpose( *( idRenderMatrix* )drawSurf->space->modelMatrixRel, modelMatrix );

			SetVertexParms( RENDERPARM_MODELMATRIX_X, modelMatrix[0], 4 );

			if( !fillGbuffer || !r_stagePassOptimize.GetBool() )
			{
				// RB: if we want to store the normals in camera space so we need the model -> camera matrix
				float modelViewMatrixTranspose[16];
				R_MatrixTranspose( drawSurf->space->modelViewMatrix, modelViewMatrixTranspose );
				SetVertexParms( RENDERPARM_MODELVIEWMATRIX_X, modelViewMatrixTranspose, 4 );
			}
		}

		/*
		uint64 surfGLState = 0;

		// set polygon offset if necessary
		if( surfaceMaterial->TestMaterialFlag( MF_POLYGONOFFSET ) )
		{
			surfGLState |= GLS_POLYGON_OFFSET;
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * surfaceMaterial->GetPolygonOffset() );
		}

		// subviews will just down-modulate the color buffer
		idVec4 color;
		if( surfaceMaterial->GetSort() == SS_SUBVIEW )
		{
			surfGLState |= GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS;
			color[0] = 1.0f;
			color[1] = 1.0f;
			color[2] = 1.0f;
			color[3] = 1.0f;
		}
		else
		{
			// others just draw black
		#if 0
			color[0] = 0.0f;
			color[1] = 0.0f;
			color[2] = 0.0f;
			color[3] = 1.0f;
		#else
			color = colorWhite;
		#endif
		}
		*/

		drawInteraction_t inter = {};
		inter.surf = drawSurf;

		// track F ( F7l ): in the G-buffer fill, the next surfaces of the same material and registers whose indexes touch
		// in one static vertex block with this one draw with it, through either path ( r_skipInteractionFastPath is 1 by
		// default: the slow path ); the fill reads no light list ( review SD3 )
		// WP-G2 ( Track G-Core ): extend RB_JoinTouching into ForwardPass / AmbientPass(..., false) opaque surfaces
		// when r_staticModelBlocks is enabled and area + lightList parms also match
		drawSurf_t joined;
		const bool canJoin = r_joinDraws.GetBool() && ( fillGbuffer || ( !forwardTranslucent && r_staticModelBlocks.GetBool() && surfaceMaterial->Coverage() == MC_OPAQUE ) );
		if( canJoin )		// F7m: no lookahead when joining is off
		{
			vertCacheHandle_t runIndexCache = drawSurf->indexCache;
			int runNumIndexes = drawSurf->numIndexes;
			while( i + 1 < numDrawSurfs )
			{
				const drawSurf_t* next = drawSurfs[ i + 1 ];
				if( next->material != surfaceMaterial || next->shaderRegisters != surfaceRegs ||
						next->extraGLState != drawSurf->extraGLState ||
						next->surfFlags != drawSurf->surfFlags ||
						next->decalProjId != drawSurf->decalProjId ||
						next->pprPanelId != drawSurf->pprPanelId ||
						next->gxBufferHandle != drawSurf->gxBufferHandle ||
						next->gxBufferHandle != 0 ||
						( fillGbuffer && ssrRoughSurf && ( ( next->area == NULL ) != ( drawSurf->area == NULL ) ) ) ||
						( !fillGbuffer && ( next->area != drawSurf->area || !R_LightListParmsMatch( next->lightList, drawSurf->lightList ) ) ) ||
						!RB_JoinTouching( drawSurf, runIndexCache, runNumIndexes, next ) )
				{
					break;
				}
				i++;
			}
			if( runNumIndexes != drawSurf->numIndexes )
			{
				joined = *drawSurf;
				joined.indexCache = runIndexCache;
				joined.numIndexes = runNumIndexes;
				inter.surf = &joined;
			}
		}

		inter.diffuseColor[0] = inter.diffuseColor[1] = inter.diffuseColor[2] = inter.diffuseColor[3] = 1;
		inter.specularColor[0] = inter.specularColor[1] = inter.specularColor[2] = inter.specularColor[3] = 0;

		// check for the fast path ( MS A2: not for an anisotropic material, whose anisotropy the fast path cannot carry;
		// WP-RETRO ( Wave 1A ): nor for a retroreflective one in a retro view, whose packed parms it cannot carry either;
		// WP-PPR2 ( Wave 3C ): translucent PPR planes run slow path to default missing stages cleanly;
		// WP-DL0/1 ( Wave 3D ): dual-layer Form (c) & func_decal brush blending run slow path to upload Layer B cleanly )
		if( surfaceMaterial->GetFastPathBumpImage() && !r_skipInteractionFastPath.GetBool() && surfaceMaterial->GetAnisotropy() == 0.0f
			&& !r_pbrDebug.GetBool()
			&& !transPprSurf && !dualLayerSurf
			&& !( shadingRetroView && surfaceMaterial->TestMaterialFlag( MF_RETROREFLECTIVE ) && surfaceMaterial->GetRetroWeight() > 0.0f )
			&& !( r_slotMode.GetInteger() > 0 && surfaceMaterial->HasActiveSlotFamily() )
			&& !( ( r_sss.GetBool() || r_transmission.GetBool() ) && surfaceMaterial->TestMaterialFlag( MF_SSS ) )
			&& !surfaceMaterial->HasMaterialSlots() )	// WP-BC7-SLOTS: whatever r_materialSlots, a repurposed RMAO.g needs _ext
		{
			renderLog.OpenBlock( surfaceMaterial->GetName(), colorMdGrey );

			inter.bumpImage = surfaceMaterial->GetFastPathBumpImage();
			inter.specularImage = surfaceMaterial->GetFastPathSpecularImage();
			inter.diffuseImage = surfaceMaterial->GetFastPathDiffuseImage();

			// track F ( F2 ): the surfaces come in sort order here, not fast path first as in RenderInteractions, so
			// a surface of the slow path drawn before this one left ITS texture matrices, vertex colour and modifiers
			// behind. The forward loop multiplies its lights by those modifiers. ( r_skipInteractionFastPath 0 only )
			if( fillGbuffer && !ssrRoughSurf && r_stagePassOptimize.GetBool() )
			{
				RB_SetupForFastPathGBuffer( prevFillGbufferSvc );
			}
			else
			{
				RB_SetupForFastPathInteractions( diffuseColor, specularColor );
				prevFillGbufferSvc = SVC_IGNORE;
			}
#if BLEND_NORMALS
			GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );	// and the state: a vertex-coloured surface of the slow path leaves the additive one
#endif
			// ---- WP-R0: a fast-path draw is one interaction: the plain mode, whatever the last slow-path surface left ----
			if( gbufNormalFix && psxParms[3] != -1.0f )
			{
				psxParms[3] = -1.0f;
				SetVertexParm( RENDERPARM_PSX_DISTORTIONS, psxParms );
			}
			// ---- END WP-R0 ----
			DrawSingleInteraction( &inter, true, useIBL, false );

			renderLog.CloseBlock();
			continue;
		}

		renderLog.OpenBlock( surfaceMaterial->GetName(), colorMdGrey );

		//bool drawSolid = false;

		inter.bumpImage = NULL;
		inter.specularImage = NULL;
		inter.diffuseImage = NULL;

		// we may have multiple alpha tested stages
		// if the only alpha tested stages are condition register omitted,
		// draw a normal opaque surface
		bool didDraw = false;

		// ---- WP-R0 ( Wave 1A ): a complementary vertex-blend surface ( active matching modulate & inverse-modulate
		// diffuse or specular stages ) has its G-buffer interactions weighted and added; every other surface's first
		// interaction overwrites the clear ( the shaders' rpPSXDistortions.w ) ----
		const bool hasComplementBlend = gbufNormalFix && IsComplementVertexBlend( surfaceMaterial, surfaceRegs, diffuseColor, specularColor );
		if( gbufNormalFix )
		{
			const float wantW = hasComplementBlend ? -2.0f : -1.0f;
			if( psxParms[3] != wantW )
			{
				psxParms[3] = wantW;
				SetVertexParm( RENDERPARM_PSX_DISTORTIONS, psxParms );
			}
		}
		int gbufInteractionNum = 0;
		// ---- END WP-R0 ----

		// perforated surfaces may have multiple alpha tested stages
		for( stage = 0; stage < surfaceMaterial->GetNumStages(); stage++ )
		{
			const shaderStage_t* surfaceStage = surfaceMaterial->GetStage( stage );

			switch( surfaceStage->lighting )
			{
				case SL_COVERAGE:
				{
					// ignore any coverage stages since they should only be used for the depth fill pass
					// for diffuse stages that use alpha test.
					break;
				}

				case SL_AMBIENT:
				{
					// ignore ambient stages while drawing interactions
					break;
				}

				case SL_BUMP:
				{
					// ignore stage that fails the condition
					if( !surfaceRegs[ surfaceStage->conditionRegister ] )
					{
						break;
					}
					// draw any previous interaction
					if( inter.bumpImage != NULL )
					{
						SetGBufferInteractionState( inter, gbufNormalFix, hasComplementBlend, gbufInteractionNum );
						DrawSingleInteraction( &inter, false, useIBL, false );
					}
					inter.bumpImage = surfaceStage->texture.image;
					inter.diffuseImage = NULL;
					inter.specularImage = NULL;
					inter.specularColor.Zero();
					SetupInteractionStage( surfaceStage, surfaceRegs, NULL,
										   inter.bumpMatrix, NULL );
					break;
				}

				case SL_DIFFUSE:
				{
					// ignore stage that fails the condition
					if( !surfaceRegs[ surfaceStage->conditionRegister ] )
					{
						break;
					}

					// draw any previous interaction
					if( inter.diffuseImage != NULL )
					{
						SetGBufferInteractionState( inter, gbufNormalFix, hasComplementBlend, gbufInteractionNum );
						DrawSingleInteraction( &inter, false, useIBL, false );
					}

					inter.diffuseImage = surfaceStage->texture.image;
					inter.vertexColor = surfaceStage->vertexColor;
					SetupInteractionStage( surfaceStage, surfaceRegs, diffuseColor.ToFloatPtr(),
										   inter.diffuseMatrix, inter.diffuseColor.ToFloatPtr() );
					break;
				}

				case SL_SPECULAR:
				{
					// ignore stage that fails the condition
					if( !surfaceRegs[ surfaceStage->conditionRegister ] )
					{
						break;
					}
					// draw any previous interaction
					if( inter.specularImage != NULL )
					{
						SetGBufferInteractionState( inter, gbufNormalFix, hasComplementBlend, gbufInteractionNum );
						DrawSingleInteraction( &inter, false, useIBL, false );
					}
					inter.specularImage = surfaceStage->texture.image;
					inter.vertexColor = surfaceStage->vertexColor;
					SetupInteractionStage( surfaceStage, surfaceRegs, specularColor.ToFloatPtr(),
										   inter.specularMatrix, inter.specularColor.ToFloatPtr() );
					break;
				}
			}
		}

		// draw the final interaction
		SetGBufferInteractionState( inter, gbufNormalFix, hasComplementBlend, gbufInteractionNum );
		DrawSingleInteraction( &inter, false, useIBL, false );

		renderLog.CloseBlock();
	}

	// ---- WP-R0: put the lit passes' rpPSXDistortions.w ( r_aoMicroShadows ) back before they read it ----
	if( gbufNormalFix )
	{
		SetVertexParm( RENDERPARM_PSX_DISTORTIONS, savedPsx );
	}
	// ---- END WP-R0 ----

	// disable blending
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
	SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );

	GL_SelectTexture( 0 );

	if( fillGbuffer )
	{
		// go back to main render target
		if( previousFramebuffer != NULL )
		{
			previousFramebuffer->Bind();
		}
		else
		{
			Framebuffer::Unbind();
		}
	}

	renderProgManager.Unbind();

	renderLog.CloseBlock();
	if( openMainBlock )
	{
		renderLog.CloseMainBlock( fillGbuffer ? MRB_FILL_GEOMETRY_BUFFER : litBlock );
	}
}

/*
==================
idRenderBackend::RB_StampDecalNormals

WP-DEC1 ( Wave 3A / H5 ): draws normal-only (GLS_ALPHAMASK) and optional roughness-RMW (decalNormalsScratch)
MF_DECAL_NORMALS surfaces into _currentNormals + _currentDepth between AmbientPass and GTAO / SSR.
==================
*/
void idRenderBackend::RB_StampDecalNormals( const drawSurf_t* const* drawSurfs, int numDrawSurfs )
{
	if( !r_decalNormals.GetBool() || !viewDef->hasDecalNormals || r_decalNormalsStrength.GetFloat() <= 0.0f )
	{
		return;
	}
	if( !drawSurfs || numDrawSurfs <= 0 || !viewDef->viewEntitys || ( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_PROBECAPTURE ) ) )
	{
		return;
	}

	const float strength = Max( 0.0f, r_decalNormalsStrength.GetFloat() );
	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();
	bool fboBound = false;
	auto ensureFboBound = [&]()
	{
		if( !fboBound )
		{
			globalFramebuffers.geometryBufferFBO->Bind();
			ResetViewportAndScissorToDefaultCamera( viewDef );
			fboBound = true;
		}
	};

	struct texBox_t
	{
		int x0;
		int y0;
		int x1;
		int y1;
	};
	const bool useScissor = r_useScissor.GetBool();
	auto surfToTexBox = [&]( const drawSurf_t* ds, const nvrhi::TextureDesc& desc, texBox_t& outBox ) -> bool
	{
		idScreenRect rect = useScissor ? ds->scissorRect : viewDef->scissor;
		if( useScissor )
		{
			rect.Intersect( viewDef->scissor );
		}
		if( rect.IsEmpty() )
		{
			return false;
		}
		// Convert viewport-relative GL Y-up inclusive scissor to texture top-left exclusive [x0, x1) x [y0, y1)
		// matching GL_Scissor / ResetViewportAndScissorToDefaultCamera, clamped strictly within desc.width/desc.height.
		outBox.x0 = Max( 0, ( int )viewDef->viewport.x1 + ( int )rect.x1 );
		outBox.x1 = Min( ( int )desc.width, ( int )viewDef->viewport.x1 + ( int )rect.x2 + 1 );
		outBox.y0 = Max( 0, ( int )viewDef->viewport.y2 - ( int )rect.y2 );
		outBox.y1 = Min( ( int )desc.height, ( int )viewDef->viewport.y2 - ( int )rect.y1 + 1 );
		return ( outBox.x1 > outBox.x0 ) && ( outBox.y1 > outBox.y0 );
	};

	auto drawPass = [&]( bool rmwPass ) -> bool
	{
		bool drewAny = false;
		texBox_t rmwBoxes[64];
		int numRmwBoxes = 0;
		bool copiedRmwScratch = false;
		texBox_t activeScissorBox = { 0, 0, 0, 0 };
		bool activeScissorValid = false;
		const uint64 baseState = rmwPass
			? ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_POLYGON_OFFSET )
			: ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_ALPHAMASK | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_POLYGON_OFFSET );

		currentSpace = NULL;
		for( int i = 0; i < numDrawSurfs; i++ )
		{
			const drawSurf_t* drawSurf = drawSurfs[i];
			const idMaterial* surfaceMaterial = drawSurf->material;
			if( surfaceMaterial == NULL || !surfaceMaterial->TestMaterialFlag( MF_DECAL_NORMALS ) )
			{
				continue;
			}
			if( drawSurf->space == NULL || drawSurf->space->isGuiSurface || drawSurf->space->weaponDepthHack || drawSurf->space->modelDepthHack != 0.0f || drawSurf->numIndexes <= 0 )
			{
				continue;
			}

			const float roughness = surfaceMaterial->GetDecalRoughness();
			if( rmwPass ? ( roughness < 0.0f ) : ( roughness >= 0.0f ) )
			{
				continue;
			}

			const float* surfaceRegs = drawSurf->shaderRegisters;
			bool anyActiveStage = false;
			bool hasAnyBumpStage = false;
			bool hasAnyMaskStage = false;
			const shaderStage_t* bumpStage = NULL;
			const shaderStage_t* coverageStage = NULL;
			const shaderStage_t* ambientStage = NULL;
			for( int st = 0; st < surfaceMaterial->GetNumStages(); st++ )
			{
				const shaderStage_t* pStage = surfaceMaterial->GetStage( st );
				if( pStage->texture.image != NULL )
				{
					if( pStage->lighting == SL_BUMP )
					{
						hasAnyBumpStage = true;
					}
					else if( pStage->lighting == SL_COVERAGE || pStage->lighting == SL_AMBIENT )
					{
						hasAnyMaskStage = true;
					}
				}
				if( surfaceRegs[pStage->conditionRegister] == 0.0f )
				{
					continue;
				}
				anyActiveStage = true;
				if( bumpStage == NULL && pStage->lighting == SL_BUMP && pStage->texture.image != NULL )
				{
					bumpStage = pStage;
				}
				else if( coverageStage == NULL && pStage->lighting == SL_COVERAGE && pStage->texture.image != NULL )
				{
					coverageStage = pStage;
				}
				else if( ambientStage == NULL && pStage->lighting == SL_AMBIENT && pStage->texture.image != NULL )
				{
					ambientStage = pStage;
				}
			}
			const shaderStage_t* maskStage = ( coverageStage != NULL ) ? coverageStage : ambientStage;
			if( !anyActiveStage || ( hasAnyMaskStage && maskStage == NULL ) )
			{
				continue;
			}

			idImage* normalImg = ( bumpStage != NULL ) ? bumpStage->texture.image : ( !hasAnyBumpStage ? surfaceMaterial->GetDecalNormalImage() : NULL );
			idImage* maskImg = ( maskStage != NULL ) ? maskStage->texture.image : ( !hasAnyMaskStage ? surfaceMaterial->GetDecalMaskImage() : NULL );
			if( !rmwPass && normalImg == NULL )
			{
				continue;
			}

			texBox_t curBox = { 0, 0, 0, 0 };
			if( rmwPass )
			{
				nvrhi::ITexture* curNormalsTex = globalImages->gbufferNormalsRoughnessImage->GetTextureHandle();
				if( curNormalsTex == NULL )
				{
					return false;
				}
				const nvrhi::TextureDesc& normDesc = curNormalsTex->getDesc();
				if( !surfToTexBox( drawSurf, normDesc, curBox ) )
				{
					continue;
				}
				const bool needAlloc = ( decalNormalsScratch == nullptr )
					|| ( decalNormalsScratch->getDesc().width != normDesc.width )
					|| ( decalNormalsScratch->getDesc().height != normDesc.height )
					|| ( decalNormalsScratch->getDesc().format != normDesc.format );
				if( needAlloc )
				{
					const bool replacing = ( decalNormalsScratch != nullptr );
					nvrhi::TextureDesc sDesc;
					sDesc.dimension = nvrhi::TextureDimension::Texture2D;
					sDesc.width = normDesc.width;
					sDesc.height = normDesc.height;
					sDesc.mipLevels = 1;
					sDesc.format = normDesc.format;
					sDesc.debugName = "_decalNormalsScratch";
					sDesc.initialState = nvrhi::ResourceStates::ShaderResource;
					sDesc.keepInitialState = true;
					sDesc.isRenderTarget = false;
					decalNormalsScratch = deviceManager->GetDevice()->createTexture( sDesc );
					if( replacing )
					{
						DropBindingSets();
					}
				}
				if( decalNormalsScratch == nullptr )
				{
					return false;
				}

				texBox_t syncBox = { 0, 0, 0, 0 };
				bool needCopy = false;
				if( !copiedRmwScratch )
				{
					// Initial sync: copy the clamped union of all RMW decal boxes in this view so disjoint
					// decals later in the loop never read stale previous-frame scratch pixels.
					syncBox = curBox;
					for( int j = i + 1; j < numDrawSurfs; j++ )
					{
						const drawSurf_t* other = drawSurfs[j];
						const idMaterial* otherMat = other->material;
						if( otherMat == NULL || !otherMat->TestMaterialFlag( MF_DECAL_NORMALS ) || otherMat->GetDecalRoughness() < 0.0f )
						{
							continue;
						}
						if( other->space == NULL || other->space->isGuiSurface || other->space->weaponDepthHack || other->space->modelDepthHack != 0.0f || other->numIndexes <= 0 )
						{
							continue;
						}
						texBox_t otherBox;
						if( surfToTexBox( other, normDesc, otherBox ) )
						{
							syncBox.x0 = Min( syncBox.x0, otherBox.x0 );
							syncBox.y0 = Min( syncBox.y0, otherBox.y0 );
							syncBox.x1 = Max( syncBox.x1, otherBox.x1 );
							syncBox.y1 = Max( syncBox.y1, otherBox.y1 );
						}
					}
					needCopy = true;
					numRmwBoxes = 0;
				}
				else if( numRmwBoxes >= 64 )
				{
					syncBox = rmwBoxes[0];
					for( int ri = 1; ri < numRmwBoxes; ri++ )
					{
						syncBox.x0 = Min( syncBox.x0, rmwBoxes[ri].x0 );
						syncBox.y0 = Min( syncBox.y0, rmwBoxes[ri].y0 );
						syncBox.x1 = Max( syncBox.x1, rmwBoxes[ri].x1 );
						syncBox.y1 = Max( syncBox.y1, rmwBoxes[ri].y1 );
					}
					needCopy = true;
					numRmwBoxes = 0;
				}
				else
				{
					int kept = 0;
					for( int ri = 0; ri < numRmwBoxes; ri++ )
					{
						const texBox_t& prevBox = rmwBoxes[ri];
						if( curBox.x0 < prevBox.x1 && curBox.x1 > prevBox.x0 && curBox.y0 < prevBox.y1 && curBox.y1 > prevBox.y0 )
						{
							if( !needCopy )
							{
								syncBox = prevBox;
								needCopy = true;
							}
							else
							{
								syncBox.x0 = Min( syncBox.x0, prevBox.x0 );
								syncBox.y0 = Min( syncBox.y0, prevBox.y0 );
								syncBox.x1 = Max( syncBox.x1, prevBox.x1 );
								syncBox.y1 = Max( syncBox.y1, prevBox.y1 );
							}
						}
						else
						{
							rmwBoxes[kept++] = prevBox;
						}
					}
					if( needCopy )
					{
						numRmwBoxes = kept;
					}
				}

				if( needCopy )
				{
					const int copyX0 = Max( 0, Min( syncBox.x0, ( int )normDesc.width ) );
					const int copyY0 = Max( 0, Min( syncBox.y0, ( int )normDesc.height ) );
					const int copyX1 = Max( copyX0, Min( syncBox.x1, ( int )normDesc.width ) );
					const int copyY1 = Max( copyY0, Min( syncBox.y1, ( int )normDesc.height ) );
					const int copyW = copyX1 - copyX0;
					const int copyH = copyY1 - copyY0;
					if( copyW > 0 && copyH > 0 )
					{
						const nvrhi::TextureSlice copySlice = nvrhi::TextureSlice()
							.setOrigin( ( uint32_t )copyX0, ( uint32_t )copyY0, 0 )
							.setSize( ( uint32_t )copyW, ( uint32_t )copyH, 1 );
						commandList->copyTexture( decalNormalsScratch, copySlice, curNormalsTex, copySlice );
						commandList->setTextureState( decalNormalsScratch, nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource );
						fboBound = false;
						activeScissorValid = false;
						ResetGraphicsStateCache();
						currentSpace = NULL;
					}
					copiedRmwScratch = true;
				}
				if( numRmwBoxes < 64 )
				{
					rmwBoxes[numRmwBoxes++] = curBox;
				}
			}
			ensureFboBound();
			if( rmwPass )
			{
				if( !activeScissorValid || activeScissorBox.x0 != curBox.x0 || activeScissorBox.y0 != curBox.y0
					|| activeScissorBox.x1 != curBox.x1 || activeScissorBox.y1 != curBox.y1 )
				{
					GL_Scissor( curBox.x0, curBox.y0, curBox.x1 - curBox.x0, curBox.y1 - curBox.y0 );
					activeScissorBox = curBox;
					activeScissorValid = true;
				}
			}
			drewAny = true;

			if( drawSurf->space != currentSpace )
			{
				currentSpace = drawSurf->space;
				RB_SetMVP( drawSurf->space->mvp );
				idVec4 localViewOrigin( 1.0f );
				localViewOrigin.ToVec3() = drawSurf->space->localViewOrigin;
				SetVertexParm( RENDERPARM_LOCALVIEWORIGIN, localViewOrigin.ToFloatPtr() );

				idRenderMatrix modelMatrix;
				idRenderMatrix::Transpose( *( idRenderMatrix* )drawSurf->space->modelMatrixRel, modelMatrix );
				SetVertexParms( RENDERPARM_MODELMATRIX_X, modelMatrix[0], 4 );
			}

			const shaderStage_t* txStage = ( bumpStage != NULL && bumpStage->texture.hasMatrix ) ? bumpStage : maskStage;
			idVec4 texMat[2];
			if( txStage != NULL )
			{
				SetupInteractionStage( txStage, surfaceRegs, NULL, texMat, NULL );
			}
			else
			{
				texMat[0].Set( 1.0f, 0.0f, 0.0f, 0.0f );
				texMat[1].Set( 0.0f, 1.0f, 0.0f, 0.0f );
			}
			SetVertexParm( RENDERPARM_BUMPMATRIX_S, texMat[0].ToFloatPtr() );
			SetVertexParm( RENDERPARM_BUMPMATRIX_T, texMat[1].ToFloatPtr() );

			RB_SetVertexColorParms( maskStage != NULL ? maskStage->vertexColor : SVC_IGNORE );

			const float stageAlpha = ( maskStage != NULL ) ? idMath::ClampFloat( 0.0f, 1.0f, surfaceRegs[maskStage->color.registers[3]] ) : 1.0f;
			const float decalParms[4] = {
				strength * stageAlpha,
				rmwPass ? roughness : 0.0f,
				( normalImg != NULL ) ? 1.0f : 0.0f,
				0.002f
			};
			SetFragmentParm( RENDERPARM_SPECULARMATRIX_S, decalParms );

			const float polyScale = surfaceMaterial->TestMaterialFlag( MF_POLYGONOFFSET ) ? surfaceMaterial->GetPolygonOffset() : 1.0f;
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * polyScale );
			GL_State( baseState | R_MaterialCullBits( surfaceMaterial ) );

			GL_SelectTexture( 0 );
			( normalImg != NULL ? normalImg : globalImages->flatNormalMap )->Bind();
			GL_SelectTexture( 1 );
			( maskImg != NULL ? maskImg : globalImages->whiteImage )->Bind();

			if( rmwPass )
			{
				if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_DecalNormalsRMWSkinned();
				}
				else
				{
					renderProgManager.BindShader_DecalNormalsRMW();
				}
			}
			else
			{
				if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_DecalNormalsSkinned();
				}
				else
				{
					renderProgManager.BindShader_DecalNormals();
				}
			}

			DrawElementsWithCounters( drawSurf );
		}
		return drewAny;
	};

	renderLog.OpenBlock( "Stamp_DecalNormals", colorBlue );
	ResetGraphicsStateCache();

	drawPass( false );
	if( viewDef->hasDecalRoughness )
	{
		drawPass( true );
	}

	if( fboBound )
	{
		ResetViewportAndScissorToDefaultCamera( viewDef );
		GL_PolygonOffset( 0.0f, 0.0f );
		GL_State( GLS_DEFAULT );
		GL_SelectTexture( 0 );
		renderProgManager.Unbind();
		if( previousFramebuffer != NULL )
		{
			previousFramebuffer->Bind();
		}
		else
		{
			Framebuffer::Unbind();
		}
		ResetGraphicsStateCache();
	}
	renderLog.CloseBlock();
}

void idRenderBackend::RB_RunH5GbufferStamps( const viewDef_t* _viewDef )
{
	// H5 G-buffer stamp socket for future dynamic wet/char decal passes; zero idle cost when unused.
}

void idRenderBackend::RB_RunH5PostForwardStamps( const viewDef_t* _viewDef )
{
	// H5 post-forward stain/multiply socket before volumetric fog apply; zero idle cost when unused.
}

/*
==================
idRenderBackend::ForwardPass

X0 seam ( H1, D37 ): the lit opaque pass and, from F4 on, the lit translucent pass. It opens no main block: the
ambient pass's loop does.

F2: the opaque call is the ambient pass's loop, in which a surface that lists lights is drawn by the forward
program instead of the ambient program ( DrawSingleInteraction ). Here, once per view, what that program needs
beyond the ambient pass's own parms and images: the view's lanes and the two image units the ambient pass
never binds. A view without lists ( viewDef->listsBuilt false ) is the ambient pass as it was.

F4 ( D50, D83, C6 ): the translucent call, after the fog apply and the legacy pass's translucent chains, is the same
loop in a mode of its own ( forwardTranslucent ): it draws only the view surfaces that are translucent, of sort
SS_FAR or above, and list lights, with the translucent program, in the second state and in the block
MRB_FORWARD_TRANSLUCENT. A view that lists no such surface returns before any of it and opens no block. An
RDF_NOAMBIENT view lists nothing ( C5 ), so its glass keeps the legacy pass's light.
==================
*/
bool idRenderBackend::ForwardPass( const drawSurf_t* const* drawSurfs, int numDrawSurfs, bool translucent,
								   const int stereoEye, const refractFilter_t refractFilter,
								   bool* skippedActiveRefractOut, const bool openMainBlock )
{
	if( skippedActiveRefractOut != NULL )
	{
		*skippedActiveRefractOut = false;
	}
	// ---- TRACK F ( F2 ): the forward program's lanes and images of this view ----
	const lightListView_t* llv = viewDef->lightListView;
	const bool listsActive = viewDef->listsBuilt && llv != NULL && !r_skipInteractions.GetBool();
	int glassFirst = 0;
	if( translucent )
	{
		// F4 + WP-PPR2: draw listed translucent glass and/or active translucent planar PPR surfaces
		const bool pprTransActive = pprTranslucentReady;
		if( r_skipTranslucent.GetBool() || ( !listsActive && !pprTransActive ) )
		{
			return false;
		}
		// the glass sorts last: R_SortDrawSurfs orders the view's surfaces by drawSurf_t::sort, the material's sort for
		// every 3D surface, so only the tail of sort SS_FAR and above is scanned, and only it goes to the loop
		glassFirst = numDrawSurfs;
		while( glassFirst > 0 && drawSurfs[glassFirst - 1]->sort >= SS_FAR )
		{
			glassFirst--;
		}
		bool anyGlass = false;
		for( int i = glassFirst; i < numDrawSurfs; i++ )
		{
			if( !R_ForwardTranslucentSurf( drawSurfs[i], listsActive, pprTransActive ) )
			{
				continue;
			}
			if( refractFilter != REFRACT_FILTER_NONE )
			{
				const bool isActiveRefract = RB_IsActiveRefractSurface( viewDef, drawSurfs[i], stereoEye );
				if( refractFilter == REFRACT_FILTER_SKIP_ACTIVE && isActiveRefract )
				{
					if( skippedActiveRefractOut != NULL )
					{
						*skippedActiveRefractOut = true;
					}
					continue;
				}
				if( refractFilter == REFRACT_FILTER_ONLY_ACTIVE && !isActiveRefract )
				{
					continue;
				}
			}
			anyGlass = true;
			if( refractFilter != REFRACT_FILTER_SKIP_ACTIVE || skippedActiveRefractOut == NULL || *skippedActiveRefractOut )
			{
				break;
			}
		}
		if( !anyGlass )
		{
			return false;
		}
		// the legacy pass's translucent chains, drawn just before, left their last light's scissor behind
		ResetViewportAndScissorToDefaultCamera( viewDef );
	}
	if( viewDef->listsBuilt && llv != NULL )
	{
		float zbinParms[4];
		float zbinScale[4];
		R_LightListViewParms( llv, zbinParms, zbinScale );
		renderProgManager.SetUniformValue( RENDERPARM_ZBINPARMS, zbinParms );
		renderProgManager.SetUniformValue( RENDERPARM_ZBINSCALE, zbinScale );
		// the tiles count from the view's own corner; the surface's stage colours reach the loop times r_lightScale
		// ( the ambient pass's modifiers ), which a record's colour already holds; in the twin mode the legacy pass
		// lights the listed pairs and the loop adds nothing. F5 ( review O1-6 of F4 ): with r_skipInteractions the loop
		// adds nothing either, as the legacy pass and the glass draw nothing, and the ambient term stays
		const bool addNoLight = ( llv->twin && !lightDiffPassA ) || r_skipInteractions.GetBool();
		const float forwardView[4] = { ( float )viewDef->viewport.x1, ( float )viewDef->viewport.y1, 1.0f / Max( llv->lightScale, 0.001f ), addNoLight ? 1.0f : 0.0f };
		renderProgManager.SetUniformValue( RENDERPARM_FORWARDVIEW, forwardView );
		// the shadow lookup's constants, each as RenderInteractions sets its own for an atlas light: the bias scales
		// ( rpScreenCorrectionFactor.w there ), the sample count ( rpJitterTexScale.w ), the texel step ( 1 / atlas
		// size times the jitter scale: rpScreenCorrectionFactor.z x rpJitterTexScale.x ), the noise scale and the
		// frame index ( rpJitterTexOffset.x and .w ). F4: then the sun's rows, as many as the frontend gave record 0
		// ( its cascades: frame data, not r_shadowMapSplits, which may have changed since ), and the sun's fade to
		// unshadowed on its last shadow LOD ( rpJitterTexScale.z there ), which its rows cannot carry: a sun's row holds
		// its cascade's far end in w ( C2 )
		float sunFade = 0.0f;
		int sunHalvings = 0;		// TRACK J ( WP-J10 ): record 0's softness halvings, for its bias ( R_SoftShadowBiasScale; a local light's shifts in its rows, R_BuildShadowRows )
		for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			if( vLight->recordNumber == 0 )
			{
				sunFade = vLight->shadowFadeOut;
				sunHalvings = vLight->parallel ? vLight->shadowSoftHalvings : 0;
				break;
			}
		}
		const float sunRows = ( llv->tables.numRecords > 0 ) ? ( float )llv->rowsOfRecord[0] : 0.0f;
		const float shadowBias[4] = { R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), sunHalvings ), r_shadowMapRegularDepthBiasScale.GetFloat(), sunRows, sunFade };
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWBIAS, shadowBias );
		const float shadowFilter[4] = { ( float )r_shadowMapSamples.GetInteger(), ( 1.0f / r_shadowMapAtlasSize.GetInteger() ) * r_shadowMapJitterScale.GetFloat(),
										1.0f / globalImages->blueNoiseImage256->GetUploadWidth(), R_ShadowFilterRotates( viewDef ) ? ( float )( tr.frameCount % 64 ) : 0.0f		// TRACK J ( WP-J17 )
									  };
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWFILTER, shadowFilter );
		const int atlasSz = r_shadowMapAtlasSize.GetInteger();
		nvrhi::ITexture* cacheTex = R_ShadowCacheAtlasTexture();
		const int cacheSz = ( cacheTex != NULL && cacheTex->getDesc().width > 0 ) ? ( int )cacheTex->getDesc().width : atlasSz;
		const float invAtlas = 1.0f / ( float )atlasSz;
		const float invCache = 1.0f / ( float )cacheSz;
		const bool tileClamp = r_shadowTileClamp.GetBool();
		const float recordCounts[4] =
		{
			( float )atlasSz * invCache,
			tileClamp ? ( 0.55f * invAtlas ) : 0.0f,
			tileClamp ? ( 0.55f * invCache ) : 0.0f,
			tileClamp ? 1.0f : 0.0f
		};
		renderProgManager.SetUniformValue( RENDERPARM_RECORDCOUNTS, recordCounts );
		// the forward layout reads units 5 and 6 at every draw
		GL_SelectTexture( INTERACTION_TEXUNIT_SHADOWMAPS );
		globalImages->shadowAtlasImage->Bind();
		GL_SelectTexture( INTERACTION_TEXUNIT_JITTER );
		globalImages->blueNoiseImage256->Bind();
	}
	else if( translucent && pprTranslucentReady )
	{
		// WP-PPR2: forward_translucent_ppr in a view without light lists ( r_useLightLists 0 / unlit ) still binds
		// forwardLayout set 2 and reads rpForwardView.xy / .z
		const float zbinZero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		renderProgManager.SetUniformValue( RENDERPARM_ZBINPARMS, zbinZero );
		renderProgManager.SetUniformValue( RENDERPARM_ZBINSCALE, zbinZero );
		const float lightScale = R_LightScaleForView( viewDef );
		const float forwardView[4] = { ( float )viewDef->viewport.x1, ( float )viewDef->viewport.y1, 1.0f / Max( lightScale, 0.001f ), 1.0f };
		renderProgManager.SetUniformValue( RENDERPARM_FORWARDVIEW, forwardView );
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWBIAS, zbinZero );
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWFILTER, zbinZero );
		renderProgManager.SetUniformValue( RENDERPARM_RECORDCOUNTS, zbinZero );
		GL_SelectTexture( INTERACTION_TEXUNIT_SHADOWMAPS );
		globalImages->shadowAtlasImage->Bind();
		GL_SelectTexture( INTERACTION_TEXUNIT_JITTER );
		globalImages->blueNoiseImage256->Bind();
	}
	// ---- END TRACK F ----

	const float forwardCausticParms[4] = { 0.0f, 0.0f, r_caustics.GetBool() ? r_causticsScale.GetFloat() : 0.0f, 0.0f };
	renderProgManager.SetUniformValue( RENDERPARM_LIGHTFROXEL_PARMS, forwardCausticParms );

	forwardTranslucent = translucent;			// F4: the glass's call takes only the listed glass ( AmbientPass, DrawSingleInteraction )
	AmbientPass( drawSurfs + glassFirst, numDrawSurfs - glassFirst, false, stereoEye, refractFilter, openMainBlock );
	forwardTranslucent = false;
	renderProgManager.SetUniformValue( RENDERPARM_LIGHTFROXEL_PARMS, vec4_zero.ToFloatPtr() );
	return true;
}

// RB end

/*
==============================================================================================

SHADOW MAPS RENDERING

==============================================================================================
*/

/*
same as D3DXMatrixOrthoOffCenterRH

http://msdn.microsoft.com/en-us/library/bb205348(VS.85).aspx
*/
static void MatrixOrthogonalProjectionRH( float m[16], float left, float right, float bottom, float top, float zNear, float zFar )
{
	m[0] = 2 / ( right - left );
	m[4] = 0;
	m[8] = 0;
	m[12] = ( left + right ) / ( left - right );
	m[1] = 0;
	m[5] = 2 / ( top - bottom );
	m[9] = 0;
	m[13] = ( top + bottom ) / ( bottom - top );
	m[2] = 0;
	m[6] = 0;
	m[10] = 1 / ( zNear - zFar );
	m[14] = zNear / ( zNear - zFar );
	m[3] = 0;
	m[7] = 0;
	m[11] = 0;
	m[15] = 1;
}

void MatrixCrop( float m[16], const idVec3 mins, const idVec3 maxs )
{
	float			scaleX, scaleY, scaleZ;
	float			offsetX, offsetY, offsetZ;

	scaleX = 2.0f / ( maxs[0] - mins[0] );
	scaleY = 2.0f / ( maxs[1] - mins[1] );

	offsetX = -0.5f * ( maxs[0] + mins[0] ) * scaleX;
	offsetY = -0.5f * ( maxs[1] + mins[1] ) * scaleY;

	scaleZ = 1.0f / ( maxs[2] - mins[2] );
	offsetZ = -mins[2] * scaleZ;

	m[ 0] = scaleX;
	m[ 4] = 0;
	m[ 8] = 0;
	m[12] = offsetX;
	m[ 1] = 0;
	m[ 5] = scaleY;
	m[ 9] = 0;
	m[13] = offsetY;
	m[ 2] = 0;
	m[ 6] = 0;
	m[10] = scaleZ;
	m[14] = offsetZ;
	m[ 3] = 0;
	m[ 7] = 0;
	m[11] = 0;
	m[15] = 1;
}

void MatrixLookAtRH( float m[16], const idVec3& eye, const idVec3& dir, const idVec3& up )
{
	idVec3 dirN;
	idVec3 upN;
	idVec3 sideN;

	sideN = dir.Cross( up );
	sideN.Normalize();

	upN = sideN.Cross( dir );
	upN.Normalize();

	dirN = dir;
	dirN.Normalize();

	m[ 0] = sideN[0];
	m[ 4] = sideN[1];
	m[ 8] = sideN[2];
	m[12] = -( sideN * eye );
	m[ 1] = upN[0];
	m[ 5] = upN[1];
	m[ 9] = upN[2];
	m[13] = -( upN * eye );
	m[ 2] = -dirN[0];
	m[ 6] = -dirN[1];
	m[10] = -dirN[2];
	m[14] = ( dirN * eye );
	m[ 3] = 0;
	m[ 7] = 0;
	m[11] = 0;
	m[15] = 1;
}


/*
=====================
idRenderBackend::SetupShadowMapMatrices
=====================
*/
void idRenderBackend::SetupShadowMapMatrices( viewLight_t* vLight, int side, idRenderMatrix& lightProjectionRenderMatrix, idRenderMatrix& lightViewRenderMatrix )
{
	if( vLight->parallel && side >= 0 )
	{
		assert( side >= 0 && side < 6 );

		// ---- TRACK S ( S1 ): the primary sun's cascade on the map-anchored grid ----
		// the frontend's decide pass placed this cascade's window ( r_shadowCache >= 1, main view );
		// without a record this is today's crop below
		const shadowCacheCascade_t* cascade = R_ShadowCacheCascade( viewDef, vLight, side );
		if( cascade != NULL )
		{
			R_ShadowCacheParallelMatrices( *viewDef->shadowCacheView, *cascade, lightViewRenderMatrix, lightProjectionRenderMatrix );

			vLight->shadowV[side] = lightViewRenderMatrix;
			vLight->shadowP[side] = lightProjectionRenderMatrix;

#if defined( USE_NVRHI )
			ALIGNTYPE16 const idRenderMatrix matClipToUvzw(
				1.0f,  0.0f, 0.0f,  0.0f,
				0.0f, -1.0f, 0.0f,  0.0f,
				0.0f,  0.0f, 2.0f, -1.0f,
				0.0f,  0.0f, 0.0f,  1.0f
			);

			idRenderMatrix::Multiply( matClipToUvzw, lightProjectionRenderMatrix, vLight->shadowP[side] );
#endif
			return;
		}
		// ---- END TRACK S ----

		// original light direction is from surface to light origin
		idVec3 lightDir = -vLight->lightCenter;
		if( lightDir.Normalize() == 0.0f )
		{
			lightDir[2] = -1.0f;
		}

		idMat3 rotation = lightDir.ToMat3();
		//idAngles angles = lightDir.ToAngles();
		//idMat3 rotation = angles.ToMat3();

		const idVec3 viewDir = viewDef->renderView.viewaxis[0];
		// relative eye: the light volume ( inverseBaseLightProject ) and the cascade corners
		// ( frustumMVPs ) below are both relative to the view's renderOrigin
		const idVec3 viewPos = R_RelativeEye( viewDef );

#if 1
		idRenderMatrix::CreateViewMatrix( viewPos, rotation, lightViewRenderMatrix );
#else
		float lightViewMatrix[16];
		MatrixLookAtRH( lightViewMatrix, viewPos, lightDir, viewDir );
		idRenderMatrix::Transpose( *( idRenderMatrix* )lightViewMatrix, lightViewRenderMatrix );
#endif

		idBounds lightBounds;
		lightBounds.Clear();

		ALIGNTYPE16 frustumCorners_t corners;
		idRenderMatrix::GetFrustumCorners( corners, vLight->inverseBaseLightProject, bounds_zeroOneCube );

		idVec4 point, transf;
		for( int j = 0; j < 8; j++ )
		{
			point[0] = corners.x[j];
			point[1] = corners.y[j];
			point[2] = corners.z[j];
			point[3] = 1;

			lightViewRenderMatrix.TransformPoint( point, transf );
			transf[0] /= transf[3];
			transf[1] /= transf[3];
			transf[2] /= transf[3];

			lightBounds.AddPoint( transf.ToVec3() );
		}

		float lightProjectionMatrix[16];
		MatrixOrthogonalProjectionRH( lightProjectionMatrix, lightBounds[0][0], lightBounds[1][0], lightBounds[0][1], lightBounds[1][1], -lightBounds[1][2], -lightBounds[0][2] );
		idRenderMatrix::Transpose( *( idRenderMatrix* )lightProjectionMatrix, lightProjectionRenderMatrix );


		// 	'frustumMVP' goes from global space -> camera local space -> camera projective space
		// invert the MVP projection so we can deform zero-to-one cubes into the frustum pyramid shape and calculate global bounds

		idRenderMatrix splitFrustumInverse;
		if( !idRenderMatrix::Inverse( viewDef->frustumMVPs[FRUSTUM_CASCADE1 + side], splitFrustumInverse ) )
		{
			idLib::Warning( "splitFrustumMVP invert failed" );
		}

		// splitFrustumCorners in global space
		ALIGNTYPE16 frustumCorners_t splitFrustumCorners;
		idRenderMatrix::GetFrustumCorners( splitFrustumCorners, splitFrustumInverse, bounds_unitCube );

#if 0
		idBounds splitFrustumBounds;
		splitFrustumBounds.Clear();
		for( int j = 0; j < 8; j++ )
		{
			point[0] = splitFrustumCorners.x[j];
			point[1] = splitFrustumCorners.y[j];
			point[2] = splitFrustumCorners.z[j];

			splitFrustumBounds.AddPoint( point.ToVec3() );
		}

		idVec3 center = splitFrustumBounds.GetCenter();
		float radius = splitFrustumBounds.GetRadius( center );

		//ALIGNTYPE16 frustumCorners_t splitFrustumCorners;
		splitFrustumBounds[0] = idVec3( -radius, -radius, -radius );
		splitFrustumBounds[1] = idVec3( radius, radius, radius );
		splitFrustumBounds.TranslateSelf( viewPos );
		idVec3 splitFrustumCorners2[8];
		splitFrustumBounds.ToPoints( splitFrustumCorners2 );

		for( int j = 0; j < 8; j++ )
		{
			splitFrustumCorners.x[j] = splitFrustumCorners2[j].x;
			splitFrustumCorners.y[j] = splitFrustumCorners2[j].y;
			splitFrustumCorners.z[j] = splitFrustumCorners2[j].z;
		}
#endif


		idRenderMatrix lightViewProjectionRenderMatrix;
		idRenderMatrix::Multiply( lightProjectionRenderMatrix, lightViewRenderMatrix, lightViewProjectionRenderMatrix );

		// find the bounding box of the current split in the light's clip space
		idBounds cropBounds;
		cropBounds.Clear();
		for( int j = 0; j < 8; j++ )
		{
			point[0] = splitFrustumCorners.x[j];
			point[1] = splitFrustumCorners.y[j];
			point[2] = splitFrustumCorners.z[j];
			point[3] = 1;

			lightViewRenderMatrix.TransformPoint( point, transf );
			transf[0] /= transf[3];
			transf[1] /= transf[3];
			transf[2] /= transf[3];

			cropBounds.AddPoint( transf.ToVec3() );
		}

		// don't let the frustum AABB be bigger than the light AABB
		if( cropBounds[0][0] < lightBounds[0][0] )
		{
			cropBounds[0][0] = lightBounds[0][0];
		}

		if( cropBounds[0][1] < lightBounds[0][1] )
		{
			cropBounds[0][1] = lightBounds[0][1];
		}

		if( cropBounds[1][0] > lightBounds[1][0] )
		{
			cropBounds[1][0] = lightBounds[1][0];
		}

		if( cropBounds[1][1] > lightBounds[1][1] )
		{
			cropBounds[1][1] = lightBounds[1][1];
		}

		cropBounds[0][2] = lightBounds[0][2];
		cropBounds[1][2] = lightBounds[1][2];

		// ---- TRACK J ( WP-J17 ): without TAA ( a view whose projection takes no jitter; captures excepted, which keep their
		// picture ) this cascade is snapped, as the shadow cache's windows of the main view's primary sun are: a window of the
		// split's bounding sphere's diameter, which turning the camera does not change, on a grid of its own texels anchored to
		// the map, so a moving camera moves the window by whole texels and the sun's edges stand still instead of crawling
		// ( the owner's "fold them in", 2026-11-28 ). The light's box replaces the window on an axis only where it fits whole,
		// as the cache clamps. With TAA, as before ----
		if( !viewDef->taaJittered && !( viewDef->renderView.rdflags & RDF_IRRADIANCE ) )
		{
			idVec3 splitCorners[8];
			idVec3 centre( 0.0f, 0.0f, 0.0f );
			for( int j = 0; j < 8; j++ )
			{
				point[0] = splitFrustumCorners.x[j];
				point[1] = splitFrustumCorners.y[j];
				point[2] = splitFrustumCorners.z[j];
				point[3] = 1;
				lightViewRenderMatrix.TransformPoint( point, transf );
				splitCorners[j].Set( transf[0] / transf[3], transf[1] / transf[3], transf[2] / transf[3] );
				centre += splitCorners[j];
			}
			centre *= 1.0f / 8.0f;
			// the split's radius from its near, far and the field of view ( viewDef_t::frustumSplitRadius ), the same in every
			// frame the camera turns in; the light's view is rigid, so it is the radius here too. Measured from the corners only
			// where the front end made none. Held to an eighth of a unit either way ( phase B, the reviews' cascade-snap finding )
			float radius = viewDef->frustumSplitRadius[ idMath::ClampInt( 0, MAX_FRUSTUMS - 1, FRUSTUM_CASCADE1 + side ) ];
			if( !( radius > 0.0f ) )
			{
				for( int j = 0; j < 8; j++ )
				{
					radius = Max( radius, ( splitCorners[j] - centre ).Length() );
				}
			}
			radius = idMath::Ceil( radius * 8.0f ) / 8.0f;
			const int res = shadowMapResolutions[ idMath::ClampInt( 0, MAX_SHADOWMAP_RESOLUTIONS - 1, vLight->shadowLOD ) ];
			if( radius > 0.0f && res > 1 )
			{
				// res texels cover the diameter and one texel more, so the window snapped down still holds the sphere
				const double texel = ( 2.0 * radius ) / ( res - 1 );
				const double window = texel * res;
				// the light view's x and y axes ( its first two rows ) at the light view's origin in map coordinates
				const idVec3d originAbs( viewDef->renderOrigin.x + viewPos.x, viewDef->renderOrigin.y + viewPos.y, viewDef->renderOrigin.z + viewPos.z );
				for( int k = 0; k < 2; k++ )
				{
					const double anchor = ( double )lightViewRenderMatrix[k][0] * originAbs.x + ( double )lightViewRenderMatrix[k][1] * originAbs.y + ( double )lightViewRenderMatrix[k][2] * originAbs.z;
					const double lo = floor( ( ( double )centre[k] - radius + anchor ) / texel ) * texel - anchor;
					if( lightBounds[1][k] - lightBounds[0][k] <= window )
					{
						cropBounds[0][k] = lightBounds[0][k];
						cropBounds[1][k] = lightBounds[1][k];
					}
					else
					{
						cropBounds[0][k] = ( float )lo;
						cropBounds[1][k] = ( float )( lo + window );
					}
				}
			}
		}
		// ---- END TRACK J ----

		//float cropMatrix[16];
		//MatrixCrop(cropMatrix, cropBounds[0], cropBounds[1]);

		//idRenderMatrix cropRenderMatrix;
		//idRenderMatrix::Transpose( *( idRenderMatrix* )cropMatrix, cropRenderMatrix );

		//idRenderMatrix tmp = lightProjectionRenderMatrix;
		//idRenderMatrix::Multiply( cropRenderMatrix, tmp, lightProjectionRenderMatrix );

		MatrixOrthogonalProjectionRH( lightProjectionMatrix, cropBounds[0][0], cropBounds[1][0], cropBounds[0][1], cropBounds[1][1], -cropBounds[1][2], -cropBounds[0][2] );
		idRenderMatrix::Transpose( *( idRenderMatrix* )lightProjectionMatrix, lightProjectionRenderMatrix );

		vLight->shadowV[side] = lightViewRenderMatrix;
		vLight->shadowP[side] = lightProjectionRenderMatrix;

#if defined( USE_NVRHI )
		ALIGNTYPE16 const idRenderMatrix matClipToUvzw(
			1.0f,  0.0f, 0.0f,  0.0f,
			0.0f, -1.0f, 0.0f,  0.0f,
			0.0f,  0.0f, 2.0f, -1.0f,
			0.0f,  0.0f, 0.0f,  1.0f
		);

		idRenderMatrix::Multiply( matClipToUvzw, lightProjectionRenderMatrix, vLight->shadowP[side] );
#endif
	}
	else if( vLight->pointLight && side >= 0 )
	{
		assert( side >= 0 && side < 6 );

		float	viewMatrix[16] = {0};

		idVec3	vec;
		idVec3	origin = vLight->globalLightOrigin;

		// side of a point light
		switch( side )
		{
			case 0:
				viewMatrix[0] = 1;
				viewMatrix[9] = 1;
				viewMatrix[6] = -1;
				break;
			case 1:
				viewMatrix[0] = -1;
				viewMatrix[9] = -1;
				viewMatrix[6] = -1;
				break;
			case 2:
				viewMatrix[4] = 1;
				viewMatrix[1] = -1;
				viewMatrix[10] = 1;
				break;
			case 3:
				viewMatrix[4] = -1;
				viewMatrix[1] = -1;
				viewMatrix[10] = -1;
				break;
			case 4:
				viewMatrix[8] = 1;
				viewMatrix[1] = -1;
				viewMatrix[6] = -1;
				break;
			case 5:
				viewMatrix[8] = -1;
				viewMatrix[1] = 1;
				viewMatrix[6] = -1;
				break;
		}

		viewMatrix[12] = -origin[0] * viewMatrix[0] + -origin[1] * viewMatrix[4] + -origin[2] * viewMatrix[8];
		viewMatrix[13] = -origin[0] * viewMatrix[1] + -origin[1] * viewMatrix[5] + -origin[2] * viewMatrix[9];
		viewMatrix[14] = -origin[0] * viewMatrix[2] + -origin[1] * viewMatrix[6] + -origin[2] * viewMatrix[10];

		viewMatrix[3] = 0;
		viewMatrix[7] = 0;
		viewMatrix[11] = 0;
		viewMatrix[15] = 1;

		// from world space to light origin, looking down the X axis
		float	unflippedLightViewMatrix[16];

		// from world space to OpenGL view space, looking down the negative Z axis
		float	lightViewMatrix[16];

		static float	s_flipMatrix[16] =
		{
			// convert from our coordinate system (looking down X)
			// to OpenGL's coordinate system (looking down -Z)
			0, 0, -1, 0,
			-1, 0, 0, 0,
			0, 1, 0, 0,
			0, 0, 0, 1
		};

		memcpy( unflippedLightViewMatrix, viewMatrix, sizeof( unflippedLightViewMatrix ) );
		R_MatrixMultiply( viewMatrix, s_flipMatrix, lightViewMatrix );

		idRenderMatrix::Transpose( *( idRenderMatrix* )lightViewMatrix, lightViewRenderMatrix );

		// set up 90 degree projection matrix
		const float zNear = 4;
		// TRACK S ( S2a ): with a snapshot the faces are the ones the frontend culled the casters against
		const float	fov = viewDef->shadowSkipSet.valid ? viewDef->shadowSkipSet.shadowMapFrustumFOV : r_shadowMapFrustumFOV.GetFloat();

		float ymax = zNear * tan( fov * idMath::PI / 360.0f );
		float ymin = -ymax;

		float xmax = zNear * tan( fov * idMath::PI / 360.0f );
		float xmin = -xmax;

		const float width = xmax - xmin;
		const float height = ymax - ymin;

		// from OpenGL view space to OpenGL NDC ( -1 : 1 in XYZ )
		float lightProjectionMatrix[16];

		lightProjectionMatrix[0 * 4 + 0] = -2.0f * zNear / width;
		lightProjectionMatrix[1 * 4 + 0] = 0.0f;
		lightProjectionMatrix[2 * 4 + 0] = ( xmax + xmin ) / width;	// normally 0
		lightProjectionMatrix[3 * 4 + 0] = 0.0f;

		lightProjectionMatrix[0 * 4 + 1] = 0.0f;
		lightProjectionMatrix[1 * 4 + 1] = 2.0f * zNear / height;
		lightProjectionMatrix[2 * 4 + 1] = ( ymax + ymin ) / height;	// normally 0
		lightProjectionMatrix[3 * 4 + 1] = 0.0f;

		// this is the far-plane-at-infinity formulation, and
		// crunches the Z range slightly so w=0 vertexes do not
		// rasterize right at the wraparound point
		lightProjectionMatrix[0 * 4 + 2] = 0.0f;
		lightProjectionMatrix[1 * 4 + 2] = 0.0f;
		lightProjectionMatrix[2 * 4 + 2] = -0.999f; // adjust value to prevent imprecision issues

		// the D3D clip space Z is in range [0,1] instead of [-1,1]
		// FIXME -1.0f * zNear kills shadow depth
		lightProjectionMatrix[3 * 4 + 2] = -2.0f * zNear;

		lightProjectionMatrix[0 * 4 + 3] = 0.0f;
		lightProjectionMatrix[1 * 4 + 3] = 0.0f;
		lightProjectionMatrix[2 * 4 + 3] = -1.0f;
		lightProjectionMatrix[3 * 4 + 3] = 0.0f;

		idRenderMatrix::Transpose( *( idRenderMatrix* )lightProjectionMatrix, lightProjectionRenderMatrix );

		vLight->shadowV[side] = lightViewRenderMatrix;
		vLight->shadowP[side] = lightProjectionRenderMatrix;

#if defined( USE_NVRHI )
		ALIGNTYPE16 const idRenderMatrix matClipToUvzw(
			1.0f,  0.0f, 0.0f,  0.0f,
			0.0f, -1.0f, 0.0f,  0.0f,
			0.0f,  0.0f, 2.0f, -1.0f,
			0.0f,  0.0f, 0.0f,  1.0f
		);

		idRenderMatrix::Multiply( matClipToUvzw, lightProjectionRenderMatrix, vLight->shadowP[side] );
#endif
	}
	else
	{
		// spot light
		lightViewRenderMatrix.Identity();
		//puncho start - an emitter spot culls with a frustum whose apex is behind the bulb; it shadows from
		// the bulb. The shape test matches the frontend, which fills the matrix for a spot only
		lightProjectionRenderMatrix = ( vLight->emitter != NULL && vLight->emitter->shape == EM_SPOT ) ? vLight->emitter->shadowProject : vLight->baseLightProject;
		//puncho end

		vLight->shadowV[0] = lightViewRenderMatrix;
		vLight->shadowP[0] = lightProjectionRenderMatrix;

#if defined( USE_NVRHI )
		// Calculate alternate matrix that maps to [0, 1] UV space instead of [-1, 1] clip space
		ALIGNTYPE16 const idRenderMatrix matClipToUvzw(
			0.5f,  0.0f, 0.0f, 0.5f,
			0.0f, -0.5f, 0.0f, 0.5f,
			0.0f,  0.0f, 1.0f, 0.0f,
			0.0f,  0.0f, 0.0f, 1.0f
		);

		idRenderMatrix shadowToClip;
		idRenderMatrix::Multiply( renderMatrix_windowSpaceToClipSpace, lightProjectionRenderMatrix, shadowToClip );
		idRenderMatrix::Multiply( matClipToUvzw, shadowToClip, vLight->shadowP[0] );
#endif
	}
}

/*
=====================
idRenderBackend::ShadowMapPassPerforated
=====================
*/
void idRenderBackend::ShadowMapPassPerforated( const drawSurf_t** drawSurfs, int numDrawSurfs, viewLight_t* vLight, int side, const idRenderMatrix& lightProjectionRenderMatrix, const idRenderMatrix& lightViewRenderMatrix )
{
	if( r_skipShadows.GetBool() )
	{
		return;
	}

	if( drawSurfs == NULL || numDrawSurfs <= 0 )
	{
		return;
	}

	if( viewDef->renderView.rdflags & RDF_NOSHADOWS )
	{
		return;
	}

	renderLog.OpenBlock( "Render_ShadowMapsPerforated", colorBrown );

	const float polygonFactor = r_shadowMapPolygonFactor.GetFloat();
	float polygonOffset = r_dxShadowMapPolygonOffset.GetFloat();
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		polygonOffset = r_vkShadowMapPolygonOffset.GetFloat();
	}

	uint64 baseGLState = GLS_POLYGON_OFFSET;
	float basePolygonFactor = polygonFactor;
	float basePolygonOffset = polygonOffset;
	switch( r_shadowMapOccluderFacing.GetInteger() )
	{
		case 0:
			baseGLState |= GLS_CULL_FRONTSIDED;
			break;

		case 1:
			baseGLState |= GLS_CULL_BACKSIDED;
			basePolygonFactor = -polygonFactor;
			basePolygonOffset = -polygonOffset;
			break;

		default:
			baseGLState |= GLS_CULL_TWOSIDED;
			break;
	}

	GL_State( baseGLState );
	GL_PolygonOffset( basePolygonFactor, basePolygonOffset );

	// process the chain of shadows with the current rendering state
	currentSpace = NULL;

	for( int surfNum = 0; surfNum < numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* drawSurf = drawSurfs[ surfNum ];

		if( drawSurf->space != currentSpace )
		{
			// model -> world
			idRenderMatrix modelRenderMatrix;
			idRenderMatrix::Transpose( *( idRenderMatrix* )drawSurf->space->modelMatrixRel, modelRenderMatrix );

			// world -> light = light camera view of model in Doom
			idRenderMatrix modelToLightRenderMatrix;
			idRenderMatrix::Multiply( lightViewRenderMatrix, modelRenderMatrix, modelToLightRenderMatrix );

			idRenderMatrix clipMVP;
			idRenderMatrix::Multiply( lightProjectionRenderMatrix, modelToLightRenderMatrix, clipMVP );

			if( vLight->parallel )
			{
				// cascaded sun light shadowmap
				RB_SetMVP( clipMVP );
			}
			else if( side < 0 )
			{
				// spot light
				idRenderMatrix MVP;
				idRenderMatrix::Multiply( renderMatrix_windowSpaceToClipSpace, clipMVP, MVP );

				RB_SetMVP( MVP );
			}
			else
			{
				// point light
				RB_SetMVP( clipMVP );
			}

			// set the local light position to allow the vertex program to project the shadow volume end cap to infinity
			/*
			idVec4 localLight( 0.0f );
			R_GlobalPointToLocal( drawSurf->space->modelMatrix, vLight->globalLightOrigin, localLight.ToVec3() );
			SetVertexParm( RENDERPARM_LOCALLIGHTORIGIN, localLight.ToFloatPtr() );
			*/

			currentSpace = drawSurf->space;
		}

		bool didDraw = false;

		const idMaterial* shader = drawSurf->material;

		// get the expressions for conditionals / color / texcoords
		const float* regs = drawSurf->shaderRegisters;
		idVec4 color( 0, 0, 0, 1 );

		const uint64 surfGLState = baseGLState;
		float surfPolygonFactor = basePolygonFactor;
		float surfPolygonOffset = basePolygonOffset;
		const bool hasSurfPolygonOffset = ( shader && shader->TestMaterialFlag( MF_POLYGONOFFSET ) );

		// set polygon offset if necessary
		if( hasSurfPolygonOffset )
		{
			surfPolygonFactor = r_offsetFactor.GetFloat();
			surfPolygonOffset = r_offsetUnits.GetFloat() * shader->GetPolygonOffset();
			GL_PolygonOffset( surfPolygonFactor, surfPolygonOffset );
		}

		if( shader && shader->Coverage() == MC_PERFORATED )
		{
			// perforated surfaces may have multiple alpha tested stages
			for( int stage = 0; stage < shader->GetNumStages(); stage++ )
			{
				const shaderStage_t* pStage = shader->GetStage( stage );

				if( !pStage->hasAlphaTest )
				{
					continue;
				}

				// check the stage enable condition
				if( regs[ pStage->conditionRegister ] == 0 )
				{
					continue;
				}

				// if we at least tried to draw an alpha tested stage,
				// we won't draw the opaque surface
				didDraw = true;

				// set the alpha modulate
				color[3] = regs[ pStage->color.registers[3] ];

				// skip the entire stage if alpha would be black
				if( color[3] <= 0.0f )
				{
					continue;
				}

				uint64 stageGLState = surfGLState;

				// set privatePolygonOffset if necessary
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * pStage->privatePolygonOffset );
					stageGLState |= GLS_POLYGON_OFFSET;
				}

				GL_Color( color );

				GL_State( stageGLState );
				idVec4 alphaTestValue( regs[ pStage->alphaTestRegister ] );
				SetFragmentParm( RENDERPARM_ALPHA_TEST, alphaTestValue.ToFloatPtr() );

				if( drawSurf->jointCache )
				{
					renderProgManager.BindShader_TextureVertexColorSkinned();
				}
				else
				{
					renderProgManager.BindShader_TextureVertexColor();
				}

				RB_SetVertexColorParms( SVC_IGNORE );

				// bind the texture
				GL_SelectTexture( 0 );
				pStage->texture.image->Bind();

				// set texture matrix and texGens
				PrepareStageTexturing( pStage, drawSurf );

				// must render with less-equal for Z-Cull to work properly
				assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

				// draw it
				DrawElementsWithCounters( drawSurf, true );

				// clean up
				FinishStageTexturing( pStage, drawSurf );

				// unset privatePolygonOffset if necessary
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( surfPolygonFactor, surfPolygonOffset );
				}
			}
		}

		if( !didDraw )
		{
			GL_State( surfGLState );
			if( drawSurf->jointCache )
			{
				renderProgManager.BindShader_DepthSkinned();
			}
			else
			{
				renderProgManager.BindShader_Depth();
			}

			DrawElementsWithCounters( drawSurf, true );
		}

		if( hasSurfPolygonOffset )
		{
			GL_PolygonOffset( basePolygonFactor, basePolygonOffset );
		}
	}

	renderLog.CloseBlock();
}

/*
=====================
idRenderBackend::ShadowMapPassFast
=====================
*/
void idRenderBackend::ShadowMapPassFast( const drawSurf_t* drawSurfs, viewLight_t* vLight, int side, bool atlas, const byte* casterBits, int casterMask, int casterWant, const shadowCacheOp_t* cacheOp, Framebuffer* cacheTarget, const shadowCacheToroidalRect_t* cachePiece )
{
	if( r_skipShadows.GetBool() )
	{
		return;
	}

	if( drawSurfs == NULL )
	{
		return;
	}

	if( viewDef->renderView.rdflags & RDF_NOSHADOWS )
	{
		return;
	}

	renderLog.OpenBlock( "Render_ShadowMaps", colorBrown );

	renderProgManager.BindShader_Depth();
	bool lastSkinned = false;

	const float polygonFactor = r_shadowMapPolygonFactor.GetFloat();
	float polygonOffset = r_dxShadowMapPolygonOffset.GetFloat();
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		polygonOffset = r_vkShadowMapPolygonOffset.GetFloat();
	}

	uint64 cullBits = GLS_CULL_TWOSIDED;
	switch( r_shadowMapOccluderFacing.GetInteger() )
	{
		case 0:
			cullBits = GLS_CULL_FRONTSIDED;
			GL_PolygonOffset( polygonFactor, polygonOffset );
			break;

		case 1:
			cullBits = GLS_CULL_BACKSIDED;
			GL_PolygonOffset( -polygonFactor, -polygonOffset );
			break;

		default:
			GL_PolygonOffset( polygonFactor, polygonOffset );
			break;
	}
	GL_State( GLS_POLYGON_OFFSET | cullBits );

	idRenderMatrix lightProjectionRenderMatrix;
	idRenderMatrix lightViewRenderMatrix;
	SetupShadowMapMatrices( vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );

	int slice = Max( 0, side );

	if( cacheOp != NULL )
	{
		// TRACK S ( S2c ): the static casters of a cached unit, into the unit's region of its cache image
		if( cacheTarget == NULL )
		{
			renderLog.CloseBlock();
			return;
		}
		cacheTarget->Bind();

		if( cachePiece != NULL )
		{
			assert( cacheOp->x == 0 && cacheOp->y == 0 );		// a cascade map sits at ( 0, 0 ) of its own image
			// TRACK S ( S4 ): one piece of a strip of a cascade in toroidal storage: the window's own projection through a
			// viewport of the map's size whose corner the wrap moved ( it may reach past the map ), and the piece as the
			// scissor ( which may not )
			GL_Viewport( cachePiece->viewportX, cachePiece->viewportY, cacheOp->size, cacheOp->size );
			GL_Scissor( cachePiece->physical.x0, cachePiece->physical.y0, cachePiece->physical.x1 - cachePiece->physical.x0, cachePiece->physical.y1 - cachePiece->physical.y0 );
		}
		else
		{
			GL_ViewportAndScissor( cacheOp->x, cacheOp->y, cacheOp->size, cacheOp->size );
		}
	}
	else if( atlas )
	{
		assert( !vLight->IsSideDirectCache( slice ) );
		globalFramebuffers.shadowAtlasFBO->Bind();

		GL_ViewportAndScissor( vLight->imageAtlasOffset[slice].x, vLight->imageAtlasOffset[slice].y, vLight->imageSize.x, vLight->imageSize.y );
	}
	else
	{
		globalFramebuffers.shadowFBO[vLight->shadowLOD][slice]->Bind();

		GL_ViewportAndScissor( 0, 0, shadowMapResolutions[vLight->shadowLOD], shadowMapResolutions[vLight->shadowLOD] );

		const nvrhi::FramebufferAttachment& att = currentFrameBuffer->GetApiObject()->getDesc().depthAttachment;
		if( att.texture )
		{
			commandList->clearDepthStencilTexture( att.texture, nvrhi::TextureSubresourceSet().setArraySlices( slice, 1 ), true, 1.f, false, 0x80 );
			ResetGraphicsStateCache();
		}
	}

	pc.c_shadowViews++;

	// process the chain of shadows with the current rendering state
	currentSpace = NULL;

	//puncho - stack (2R R4.3): single-pass dynamic growth into perforatedScratch without pre-counting
	int numPerforatedSurfaces = 0;
	const bool logSurfs = r_logLevel.GetInteger() > 0;

	int casterIndex = -1;
	for( const drawSurf_t* drawSurf = drawSurfs; drawSurf != NULL; drawSurf = drawSurf->nextOnLight )
	{
		casterIndex++;

		// TRACK S ( S2a ): the frontend's bits for this caster ( the per-side cull, later static or active )
		if( casterBits != NULL )
		{
			// the chain must be the one the decide pass walked; a surface past its end is drawn into every
			// side, as an active caster ( SCB_SIDE_MASK has no static bit )
			assert( casterIndex < vLight->numShadowCasterBits );
			const int bits = ( casterIndex < vLight->numShadowCasterBits ) ? casterBits[casterIndex] : SCB_SIDE_MASK;
			if( ( bits & casterMask ) != casterWant )
			{
				continue;
			}
		}

		if( drawSurf->numIndexes == 0 )
		{
			continue;	// a job may have created an empty shadow geometry
		}

		const idMaterial* shader = drawSurf->material;

		if( shader == NULL )
		{
			continue;
		}

		// translucent surfaces don't put anything in the depth buffer
		if( shader->Coverage() == MC_TRANSLUCENT )
		{
			continue;
		}

		if( shader->Coverage() == MC_PERFORATED )
		{
			// save for later drawing
			if( numPerforatedSurfaces >= perforatedScratch.Num() )
			{
				perforatedScratch.SetNum( Max( perforatedScratch.Num() * 2, 1024 ) );
			}
			perforatedScratch[ numPerforatedSurfaces++ ] = drawSurf;
			continue;
		}

		if( drawSurf->space != currentSpace )
		{
			// model -> world
			idRenderMatrix modelRenderMatrix;
			idRenderMatrix::Transpose( *( idRenderMatrix* )drawSurf->space->modelMatrixRel, modelRenderMatrix );

			// world -> light = light camera view of model in Doom
			idRenderMatrix modelToLightRenderMatrix;
			idRenderMatrix::Multiply( lightViewRenderMatrix, modelRenderMatrix, modelToLightRenderMatrix );

			idRenderMatrix clipMVP;
			idRenderMatrix::Multiply( lightProjectionRenderMatrix, modelToLightRenderMatrix, clipMVP );

			if( vLight->parallel )
			{
				// cascaded sun light shadowmap
				RB_SetMVP( clipMVP );
			}
			else if( side < 0 )
			{
				// spot light
				idRenderMatrix MVP;
				idRenderMatrix::Multiply( renderMatrix_windowSpaceToClipSpace, clipMVP, MVP );

				RB_SetMVP( MVP );
			}
			else
			{
				// point light
				RB_SetMVP( clipMVP );
			}

			currentSpace = drawSurf->space;
		}

		if( logSurfs )
		{
			renderLog.OpenBlock( shader->GetName(), colorMdGrey );
		}

		const bool skinned = ( drawSurf->jointCache != 0 );
		if( skinned != lastSkinned )
		{
			if( skinned )
			{
				renderProgManager.BindShader_DepthSkinned();
			}
			else
			{
				renderProgManager.BindShader_Depth();
			}
			lastSkinned = skinned;
		}

		// must render with less-equal for Z-Cull to work properly
		assert( ( GL_GetCurrentState() & GLS_DEPTHFUNC_BITS ) == GLS_DEPTHFUNC_LESS );

		// track F ( F7k ): with the next casters of its static vertex block whose indexes touch, each drawn into this side
		// and opaque, as one draw; no material is compared because this loop sets no per-material state for an opaque
		// caster ( the MVP of its space and the depth shader only: review O2-S S-7 )
		const drawSurf_t* runFirst = drawSurf;
		vertCacheHandle_t runIndexCache = drawSurf->indexCache;
		int runNumIndexes = drawSurf->numIndexes;
		while( drawSurf->nextOnLight != NULL )
		{
			const drawSurf_t* next = drawSurf->nextOnLight;
			const int nextBits = ( casterBits != NULL && casterIndex + 1 < vLight->numShadowCasterBits ) ? casterBits[casterIndex + 1] : SCB_SIDE_MASK;
			const bool nextDrawn = ( casterBits == NULL || ( nextBits & casterMask ) == casterWant ) && next->numIndexes > 0 && next->material != NULL &&
								  next->material->Coverage() != MC_TRANSLUCENT && next->material->Coverage() != MC_PERFORATED;
			if( !nextDrawn || !RB_JoinTouching( runFirst, runIndexCache, runNumIndexes, next ) )
			{
				break;
			}
			drawSurf = next;
			casterIndex++;
		}

		// draw it solid
		if( runNumIndexes != runFirst->numIndexes )
		{
			drawSurf_t joined = *runFirst;
			joined.indexCache = runIndexCache;
			joined.numIndexes = runNumIndexes;
			DrawElementsWithCounters( &joined , true );
		}
		else
		{
			DrawElementsWithCounters( runFirst , true );
		}

		if( logSurfs )
		{
			renderLog.CloseBlock();
		}
	}

	// draw all perforated surfaces with the general code path
	if( numPerforatedSurfaces > 0 )
	{
		ShadowMapPassPerforated( perforatedScratch.Ptr(), numPerforatedSurfaces, vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );
	}

	renderLog.CloseBlock();
}


class idSortrects : public idSort_Quick< int, idSortrects >
{
public:
	int SizeMetric( idVec2i v ) const
	{
		// skinny rects will sort earlier than square ones, because
		// they are more likely to grow the entire region
		return v.x * v.x + v.y * v.y;
	}
	int Compare( const int& a, const int& b ) const
	{
		return SizeMetric( ( *inputSizes )[b] ) - SizeMetric( ( *inputSizes )[a] );
	}
	const idList<idVec2i>* inputSizes;
};

static ID_INLINE int R_CountActiveBits6( const byte mask )
{
	int c = 0;
	for( int s = 0; s < 6; s++ )
	{
		c += ( mask >> s ) & 1;
	}
	return c;
}

// S2: returns bitmask of active cube faces whose conservative camera-space pyramid intersects the 5-plane
// camera frustum (Left, Right, Bottom, Top, + camera eye plane with >= -pad tolerance).
static byte R_ShadowComputeAllocatedSides( const viewLight_t* vLight, const idPlane planes[5],
										  const float faceTan, const float pad, const byte activeMask )
{
	if( activeMask == 0 )
	{
		return 0;
	}
	idBounds lightRelBounds;
	idRenderMatrix::ProjectedBounds( lightRelBounds, vLight->inverseBaseLightProject, bounds_zeroOneCube, false );
	const idBounds expandedBounds = lightRelBounds.Expand( pad );
	const idVec3& lightOrg = vLight->globalLightOrigin;

	byte allocMask = 0;
	for( int s = 0; s < 6; s++ )
	{
		const byte bit = ( byte )( 1u << s );
		if( ( activeMask & bit ) == 0 )
		{
			continue;
		}
		const int axis = s >> 1;
		const bool neg = ( s & 1 ) != 0;
		const int u = ( axis + 1 ) % 3;
		const int v = ( axis + 2 ) % 3;
		const float r_s = neg ? ( lightOrg[axis] - lightRelBounds[0][axis] ) : ( lightRelBounds[1][axis] - lightOrg[axis] );
		const float d = Max( r_s, 0.0f ) + pad;
		const float spread = d * faceTan;

		idVec3 verts[5];
		verts[0] = lightOrg;
		for( int k = 1; k <= 4; k++ )
		{
			verts[k] = lightOrg;
			verts[k][axis] += neg ? -d : d;
			verts[k][u] += ( ( k & 1 ) != 0 ) ? spread : -spread;
			verts[k][v] += ( ( k & 2 ) != 0 ) ? spread : -spread;
		}

		bool culled = false;
		for( int p = 0; p < 5; p++ )
		{
			if( planes[p].Distance( verts[0] ) < -pad
				&& planes[p].Distance( verts[1] ) < -pad
				&& planes[p].Distance( verts[2] ) < -pad
				&& planes[p].Distance( verts[3] ) < -pad
				&& planes[p].Distance( verts[4] ) < -pad )
			{
				culled = true;
				break;
			}
		}
		if( culled )
		{
			continue;
		}

		idBounds faceBox;
		faceBox.Clear();
		for( int k = 0; k < 5; k++ )
		{
			faceBox.AddPoint( verts[k] );
		}
		faceBox.IntersectSelf( expandedBounds );
		if( faceBox[0].x > faceBox[1].x || faceBox[0].y > faceBox[1].y || faceBox[0].z > faceBox[1].z )
		{
			continue;
		}
		for( int p = 0; p < 5; p++ )
		{
			const idVec3 pMax(
				( planes[p][0] >= 0.0f ) ? faceBox[1][0] : faceBox[0][0],
				( planes[p][1] >= 0.0f ) ? faceBox[1][1] : faceBox[0][1],
				( planes[p][2] >= 0.0f ) ? faceBox[1][2] : faceBox[0][2] );
			if( planes[p].Distance( pMax ) < -pad )
			{
				culled = true;
				break;
			}
		}
		if( !culled )
		{
			allocMask |= bit;
		}
	}
	return allocMask;
}

void idRenderBackend::TransitionShadowCacheAtlasForSampling()
{
	if( shadowCacheDirectSampleView && shadowCacheAtlasViewTex != nullptr )
	{
		commandList->setTextureState( shadowCacheAtlasViewTex, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), nvrhi::ResourceStates::ShaderResource );
		commandList->commitBarriers();
		ResetGraphicsStateCache();
	}
}

void idRenderBackend::ShadowAtlasPass( const viewDef_t* _viewDef )
{
	shadowCacheDirectSampleView = false;
	shadowCacheAtlasViewTex = nullptr;

	// ---- TRACK S ( S2a ): the frontend's snapshot ( D36 ). With a valid one the pass takes from it what must
	// match the frontend's own data: the cascade count, the single-side setting, the caster bits. Whether shadows
	// and the atlas are on is read from the cvars here, as every other backend reader of them does ( the
	// interaction program select, the matrix upload, the non-atlas path ): a toggle between the frontend and the
	// backend of one frame must not make the backend disagree with itself
	const shadowSkipSet_t& skipSet = viewDef->shadowSkipSet;
	const bool snapshot = skipSet.valid;
	const int numCascades = ( snapshot ? skipSet.shadowMapSplits : r_shadowMapSplits.GetInteger() ) + 1;
	const int singleSide = snapshot ? skipSet.shadowMapSingleSide : r_shadowMapSingleSide.GetInteger();
	// ---- END TRACK S ----

	if( r_skipShadows.GetBool() || !r_useShadowAtlas.GetBool() || viewDef->viewLights == NULL )
	{
		TransitionShadowCacheAtlasForSampling();
		return;
	}

	// ---- TRACK S ( S2c ): the static maps of this view's cached units, in their own main block, opened and
	// closed before the atlas block opens ( D70 ) ----
	if( snapshot && viewDef->numShadowOps > 0 )
	{
		//puncho - reconcile: account for the renderer upgrade pass.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_SHADOW_CACHE );
		}
		ShadowCacheDrawStaticMaps();
		//puncho - reconcile: resume atlas work after static cache builds.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_SHADOW );
		}
	}
	// ---- END TRACK S ----

	nvrhi::ITexture* cacheAtlasTex = ( r_shadowCacheDirectSample.GetBool() && r_shadowCache.GetInteger() >= 2
									   && globalImages->shadowCacheAtlasImage != NULL && globalImages->shadowCacheAtlasImage->IsLoaded() )
									 ? globalImages->shadowCacheAtlasImage->GetTextureHandle().Get()
									 : nullptr;
	const bool directSampleEnabled = ( cacheAtlasTex != nullptr );
	shadowCacheDirectSampleView = directSampleEnabled;
	shadowCacheAtlasViewTex = cacheAtlasTex;

	// ---- Wave 4e: Defer shadowAtlasFBO bind, clear, and MRB_SHADOW_ATLAS_PASS until after CPU tile collection ----
	// S2: 5-plane camera-space frustum for uncached (and Wave 5A cached) omni cube-face culling
	const bool s2CullEnabled = r_shadowFaceFrustumCull.GetBool();
	const bool s2CachedEnabled = s2CullEnabled && r_shadowCacheS2Cull.GetBool();
	idPlane s2Planes[5];
	float s2FaceTan = 1.0f;
	const float s2Pad = 4.0f;
	if( s2CullEnabled )
	{
		idPlane relFrustum[6];
		idRenderMatrix::GetFrustumPlanes( relFrustum, viewDef->worldSpace.unjitteredMVP, false, true );
		for( int p = 0; p < 4; p++ )
		{
			s2Planes[p] = relFrustum[p];
		}
		const idVec3 relViewOrg(
			( float )( ( double )viewDef->renderView.vieworg.x - viewDef->renderOrigin.x ),
			( float )( ( double )viewDef->renderView.vieworg.y - viewDef->renderOrigin.y ),
			( float )( ( double )viewDef->renderView.vieworg.z - viewDef->renderOrigin.z ) );
		idVec3 viewFwd = viewDef->renderView.viewaxis[0];
		viewFwd.Normalize();
		s2Planes[4].SetNormal( viewFwd );
		s2Planes[4].FitThroughPoint( relViewOrg );
		const float fov = snapshot ? skipSet.shadowMapFrustumFOV : r_shadowMapFrustumFOV.GetFloat();
		s2FaceTan = Max( 1.0f, idMath::Tan( DEG2RAD( Min( fov, 170.0f ) * 0.5f ) ) ) * 1.05f;
	}

	//
	// sort lights into atlas
	//

	int				shadowIndex = 0;
	idList<idVec2i>	inputSizes;
	//idStrList		inputNames;

	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->lightShader->IsFogLight() )
		{
			continue;
		}

		if( vLight->lightShader->IsBlendLight() )
		{
			continue;
		}

		if( !R_ViewLightIsLit( vLight ) )
		{
			continue;
		}

		if( !R_ViewLightHasShadowMap( vLight ) )
		{
			// light doesn't cast shadows
			continue;
		}

		for( int s = 0; s < 6; s++ )
		{
			vLight->imageAtlasOffset[ s ].Set( -1, -1 );
		}

		int	side, sideStop;

		if( vLight->parallel )
		{
			side = 0;
			sideStop = numCascades;
		}
		else if( vLight->pointLight )
		{
			if( singleSide != -1 )
			{
				side = singleSide;
				sideStop = side + 1;
			}
			else
			{
				side = 0;
				sideStop = 6;
			}
		}
		else
		{
			side = -1;
			sideStop = 0;
		}

		vLight->shadowAllocatedSides = 0x3F;
		const bool s2UncachedEligible = s2CullEnabled && !vLight->parallel && vLight->pointLight && singleSide == -1
										&& vLight->shadowOp == 0 && !vLight->shadowFullGather;
		const bool s2CachedEligible = s2CachedEnabled && !vLight->parallel && vLight->pointLight && singleSide == -1
									  && vLight->shadowOp != 0;
		if( s2UncachedEligible )
		{
			const byte activeMask = ( snapshot && vLight->shadowCasterBits != NULL && vLight->localShadows == NULL )
									? vLight->shadowActiveSides
									: ( ( vLight->globalShadows != NULL || vLight->localShadows != NULL ) ? 0x3F : 0x00 );
			vLight->shadowAllocatedSides = R_ShadowComputeAllocatedSides( vLight, s2Planes, s2FaceTan, s2Pad, activeMask );
		}
		else if( s2CachedEligible )
		{
			// Cached omni faces hold static casters even when shadowActiveSides == 0: frustum-cull only.
			vLight->shadowAllocatedSides = R_ShadowComputeAllocatedSides( vLight, s2Planes, s2FaceTan, s2Pad, 0x3F );
		}

		const int lodSize = shadowMapResolutions[ vLight->shadowLOD ];
		const idMaterial* lightShader = vLight->lightShader;

		for( ; side < sideStop ; side++ )
		{
			const int slice = Max( 0, side );
			if( ( s2UncachedEligible || s2CachedEligible ) && ( vLight->shadowAllocatedSides & ( 1u << slice ) ) == 0 )
			{
				continue;
			}

			if( directSampleEnabled && snapshot && vLight->shadowOp != 0 && !vLight->parallel )
			{
				const int bit = 1 << slice;
				if( ( vLight->shadowActiveSides & bit ) == 0 )
				{
					const shadowCacheOp_t& cacheOp = viewDef->shadowOps[ vLight->shadowOp - 1 + slice ];
					if( cacheOp.target < 0 && cacheOp.size == lodSize && cacheOp.serial != 0
							&& shadowCacheBuilt[ R_ShadowCacheSlot( cacheOp ) ] == cacheOp.serial )
					{
						vLight->SetSideDirectCache( slice, cacheOp.x, cacheOp.y );
						continue;
					}
				}
			}

			idVec2i size( lodSize, lodSize );
			inputSizes.Append( size );

			//if( size.x >= 1024 )
			//{
			//	inputNames.Append( lightShader->GetName() );
			//}

			shadowIndex++;
		}
	}

	if( inputSizes.Num() == 0 && ( r_shadowCacheInstancedCopy.GetBool() || directSampleEnabled ) )
	{
		bool viewAnyDirectCache = false;
		for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			if( vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
			{
				continue;
			}
			if( !R_ViewLightIsLit( vLight ) || !R_ViewLightHasShadowMap( vLight ) )
			{
				vLight->imageSize.x = vLight->imageSize.y = -1;
				continue;
			}
			if( !vLight->parallel && vLight->pointLight && singleSide == -1 && ( vLight->shadowAllocatedSides & 0x3F ) == 0 )
			{
				vLight->imageSize.x = -1;
				vLight->imageSize.y = -1;
				for( int s = 0; s < 6; s++ )
				{
					vLight->imageAtlasOffset[s].Set( -1, -1 );
				}
				continue;
			}

			int side, sideStop;
			if( vLight->parallel )
			{
				side = 0;
				sideStop = numCascades;
			}
			else if( vLight->pointLight )
			{
				if( singleSide != -1 )
				{
					side = singleSide;
					sideStop = side + 1;
				}
				else
				{
					side = 0;
					sideStop = 6;
				}
			}
			else
			{
				side = -1;
				sideStop = 0;
			}

			bool anyDirectCache = false;
			for( int s = side; s < sideStop; s++ )
			{
				const int slice = Max( 0, s );
				if( vLight->IsSideDirectCache( slice ) )
				{
					anyDirectCache = true;
					idRenderMatrix lightProjectionRenderMatrix;
					idRenderMatrix lightViewRenderMatrix;
					SetupShadowMapMatrices( vLight, s, lightProjectionRenderMatrix, lightViewRenderMatrix );
				}
			}
			if( anyDirectCache )
			{
				viewAnyDirectCache = true;
				const int lodSize = shadowMapResolutions[ vLight->shadowLOD ];
				vLight->imageSize.x = lodSize;
				vLight->imageSize.y = lodSize;
				if( R_ViewLightLightsOnlyFog( vLight ) )
				{
					pc.c_shadowAtlasFogOnlyLights++;
				}
			}
			else
			{
				vLight->imageSize.x = vLight->imageSize.y = -1;
			}
		}
		if( viewAnyDirectCache && globalFramebuffers.shadowAtlasFBO != NULL && globalFramebuffers.shadowAtlasFBO->GetApiObject() != NULL )
		{
			const nvrhi::FramebufferAttachment& attDepth = globalFramebuffers.shadowAtlasFBO->GetApiObject()->getDesc().depthAttachment;
			if( attDepth.texture != NULL && attDepth.texture != shadowAtlasClearedTex )
			{
				commandList->clearDepthStencilTexture( attDepth.texture, nvrhi::AllSubresources, true, 1.0f, false, 0x80 );
				ResetGraphicsStateCache();
				shadowAtlasClearedTex = attDepth.texture;
			}
		}
		TransitionShadowCacheAtlasForSampling();
		if( snapshot && viewDef->numShadowOps > 0 )
		{
			renderProgManager.Unbind();
			GL_State( GLS_DEFAULT );
			SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );
			ResetViewportAndScissorToDefaultCamera( _viewDef );
			GL_SelectTexture( 0 );
		}
		return;
	}

	idList<idVec2i>	outputPositions;
	idList<int>		outputSizes;
	//idVec2i	totalSize;


	// RB: we don't use RectAllocatorQuadTree here because we don't want to rebuild the quad tree every frame

	outputPositions.SetNum( inputSizes.Num() );
	outputSizes.SetNum( inputSizes.Num() );

	idList<int> sizeRemap;
	sizeRemap.SetNum( inputSizes.Num() );
	for( int i = 0; i < inputSizes.Num(); i++ )
	{
		sizeRemap[i] = i;
	}

	// Sort the rects from largest to smallest (it makes allocating them in the image better)
	idSortrects sortrectsBySize;
	sortrectsBySize.inputSizes = &inputSizes;
	if( snapshot )
	{
		// TRACK S ( S2a ): a stable order, size class first and then the order of the view's lights. Largest
		// first is what the quad tree needs; a stable order gives a light the same tile from frame to frame
		// while the view's lights and their order hold ( these tiles are handed out anew every frame; only
		// the cache atlas keeps places from frame to frame )
		int numSorted = 0;
		for( int size = shadowMapResolutions[0]; size >= shadowMapResolutions[MAX_SHADOWMAP_RESOLUTIONS - 1]; size >>= 1 )
		{
			for( int i = 0; i < inputSizes.Num(); i++ )
			{
				if( inputSizes[i].x == size )
				{
					sizeRemap[numSorted++] = i;
				}
			}
		}
		if( numSorted != inputSizes.Num() )
		{
			// a size outside the table's powers of two: cannot happen with shadowMapResolutions as it is
			assert( false );
			for( int i = 0; i < inputSizes.Num(); i++ )
			{
				sizeRemap[i] = i;
			}
			sizeRemap.SortWithTemplate( sortrectsBySize );
		}
	}
	else
	{
		sizeRemap.SortWithTemplate( sortrectsBySize );
	}

	tileMap.Clear();

	const int atlasSize = r_shadowMapAtlasSize.GetInteger();
	for( int i = 0; i < inputSizes.Num(); i++ )
	{
		shadowIndex = sizeRemap[i];
		//shadowIndex = i;

		idVec2i	size = inputSizes[ shadowIndex ];

		int area = Max( size.x, size.y );
		//int area = 1024;

		Tile tile;
		bool result = tileMap.GetTile( area, tile );

		if( !result )
		{
			outputPositions[ shadowIndex ].Set( -1, -1 );
			outputSizes[ shadowIndex ] = area;
		}
		else
		{
			int imageSize = tile.size * atlasSize;
			outputSizes[ shadowIndex ] = imageSize;

			// convert from [-1..-1] -> [0..1] and flip y
			idVec2 uvPos;
			uvPos.x = tile.position.x * 0.5f + 0.5f;
			uvPos.y = tile.position.y * 0.5f + 0.5f;

			idVec2i iPos;
			iPos.x = uvPos.x * atlasSize;
			iPos.y = uvPos.y * atlasSize;

			// RB: this is really odd but necessary
			iPos.x -= imageSize * 0.5f;
			iPos.y -= imageSize * 0.5f;

			outputPositions[ shadowIndex ].x = iPos.x;
			outputPositions[ shadowIndex ].y = iPos.y;

			pc.c_shadowAtlasUsage += ( imageSize * imageSize );
		}
	}

	// ---- TRACK S / Wave 4e: Collect and group static-cache copies by source texture on CPU before opening the atlas render pass ----
	byte* tileCopied = NULL;
	idList<shadowCacheCopyConstants_t> sortedCopiesList;
	shadowCacheCopyConstants_t* sortedCopies = NULL;
	nvrhi::ITexture* copySrcTex[6] = {};
	int groupStart[6] = {};
	int groupCount[6] = {};
	int totalCopies = 0;
	if( snapshot && viewDef->numShadowOps > 0 && inputSizes.Num() > 0 )
	{
		tileCopied = ( byte* )_alloca( inputSizes.Num() );
		memset( tileCopied, 0, inputSizes.Num() );

		idList<shadowCacheCopyConstants_t> rawCopies;
		rawCopies.SetNum( inputSizes.Num() );
		idList<byte> rawSlots;
		rawSlots.SetNum( inputSizes.Num() );

		int tileIndex = 0;
		for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			if( vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
			{
				continue;
			}
			if( !R_ViewLightIsLit( vLight ) || !R_ViewLightHasShadowMap( vLight ) )
			{
				continue;
			}

			int side, sideStop;
			if( vLight->parallel )
			{
				side = 0;
				sideStop = numCascades;
			}
			else if( vLight->pointLight )
			{
				if( singleSide != -1 )
				{
					side = singleSide;
					sideStop = side + 1;
				}
				else
				{
					side = 0;
					sideStop = 6;
				}
			}
			else
			{
				side = -1;
				sideStop = 0;
			}

			// Walk sides in the exact same order as Loop 1 so tileIndex tracks inputSizes while slice indexes shadowOps.
			for( ; side < sideStop; side++ )
			{
				const int slice = Max( 0, side );
				if( !vLight->parallel && vLight->pointLight && singleSide == -1 && ( vLight->shadowAllocatedSides & ( 1u << slice ) ) == 0 )
				{
					continue;
				}
				if( vLight->IsSideDirectCache( slice ) )
				{
					continue;
				}

				const int curTile = tileIndex++;
				if( vLight->shadowOp == 0 )
				{
					continue;		// drawn without the cache
				}
				if( outputPositions[curTile].x == -1 || outputPositions[curTile].y == -1 )
				{
					continue;		// didn't fit into the atlas: the light loop counts it
				}
				const shadowCacheOp_t& cacheOp = viewDef->shadowOps[vLight->shadowOp - 1 + slice];
				idImage* cacheImage = ( cacheOp.target < 0 ) ? globalImages->shadowCacheAtlasImage : globalImages->shadowCacheCascadeImage[cacheOp.target];
				nvrhi::ITexture* tex = cacheImage->GetTextureHandle().Get();
				if( tex == NULL )
				{
					// no cache image to copy from ( none yet, given back, or failed to create ): the static pass skipped the unit too
					continue;
				}
				if( cacheOp.serial == 0 || shadowCacheBuilt[R_ShadowCacheSlot( cacheOp )] != cacheOp.serial )
				{
					// S3a: the map the frontend expects is not in the cache ( the frame that built it was never
					// executed, or the cache images were lost; serial 0 is the empty stamp, which a build only
					// gets after the 2^32 wrap ). The frontend is told ( D74 )
					shadowCacheMissed[shadowCacheMisses & 127] = cacheOp.serial;
					shadowCacheMisses++;
					continue;
				}

				if( cacheOp.size != outputSizes[curTile] )
				{
					// a cached map is shown only at the tile's own size ( copied reduced it keeps the polygon
					// offset of its own texels and shows acne ). The frontend asks for nothing else; should it
					// ever, the unit is drawn from the chain
					continue;
				}

				assert( cacheOp.target >= -1 && cacheOp.target < SHADOWCACHE_MAX_CASCADES );
				const int slot = ( cacheOp.target < 0 ) ? 0 : ( 1 + cacheOp.target );

				shadowCacheCopyConstants_t constants;
				memset( &constants, 0, sizeof( constants ) );
				constants.tileOrigin[0] = outputPositions[curTile].x;
				constants.tileOrigin[1] = outputPositions[curTile].y;
				constants.sourceOrigin[0] = cacheOp.x;
				constants.sourceOrigin[1] = cacheOp.y;
				constants.res = cacheOp.size;
				constants.tileRes = outputSizes[curTile];
				// S4: a cascade's map is in toroidal storage and the draw unwraps it; every other unit's wrap is ( 0, 0 )
				constants.wrap[0] = cacheOp.wrap[0];
				constants.wrap[1] = cacheOp.wrap[1];

				rawCopies[totalCopies] = constants;
				rawSlots[totalCopies] = ( byte )slot;
				copySrcTex[slot] = tex;
				groupCount[slot]++;
				totalCopies++;
				tileCopied[curTile] = 1;
			}
		}
		assert( tileIndex == inputSizes.Num() );

		if( totalCopies > 0 )
		{
			sortedCopiesList.SetNum( totalCopies );
			sortedCopies = sortedCopiesList.Ptr();
			int cursor[6];
			int running = 0;
			for( int slot = 0; slot < 6; slot++ )
			{
				groupStart[slot] = running;
				cursor[slot] = running;
				running += groupCount[slot];
			}
			for( int i = 0; i < totalCopies; i++ )
			{
				const int slot = rawSlots[i];
				sortedCopies[cursor[slot]++] = rawCopies[i];
			}
		}
	}

	//OPTICK_EVENT( "Render_ShadowAtlas" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_ShadowAtlas" );

	renderLog.OpenMainBlock( MRB_SHADOW_ATLAS_PASS );
	renderLog.OpenBlock( "Render_ShadowAtlas", colorYellow );

	// Upload instance table and pre-transition source cache images BEFORE binding shadowAtlasFBO or clearing depth
	if( totalCopies > 0 )
	{
		if( r_shadowCacheInstancedCopy.GetBool() )
		{
			ShadowCacheUploadCopyInstances( sortedCopies, totalCopies );
		}
		bool anyBarrier = false;
		for( int slot = 0; slot < 6; slot++ )
		{
			if( groupCount[slot] > 0 && copySrcTex[slot] != NULL )
			{
				commandList->setTextureState( copySrcTex[slot], nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), nvrhi::ResourceStates::ShaderResource );
				anyBarrier = true;
			}
		}
		if( anyBarrier )
		{
			commandList->commitBarriers();
		}
	}

	GL_SelectTexture( 0 );

	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();

	globalFramebuffers.shadowAtlasFBO->Bind();

	GL_ViewportAndScissor( 0, 0, atlasSize, atlasSize );

	/*
	const nvrhi::FramebufferAttachment& attColor = currentFrameBuffer->GetApiObject()->getDesc().colorAttachments[0];
	if( attColor.texture )
	{
		commandList->clearTextureFloat( attColor.texture, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
	}
	*/

	const nvrhi::FramebufferAttachment& attDepth = currentFrameBuffer->GetApiObject()->getDesc().depthAttachment;
	if( attDepth.texture )
	{
		commandList->clearDepthStencilTexture( attDepth.texture, nvrhi::AllSubresources, true, 1.0f, false, 0x80 );
		ResetGraphicsStateCache();
		shadowAtlasClearedTex = attDepth.texture;
	}

	// ---- TRACK S ( S3b ): every copy of this view before any light is drawn, so that the copies follow one
	// another on one pipeline and the engine's state cache is reset once instead of once per unit ( reviews
	// SF P1, S3aF P2 ). ----
	if( snapshot && viewDef->numShadowOps > 0 )
	{
		//puncho - reconcile: account for the renderer upgrade pass.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_SHADOW_CACHE );
		}

		renderLog.OpenBlock( "Render_ShadowCacheCopies", colorYellow );

		if( totalCopies > 0 )
		{
			if( r_shadowCacheInstancedCopy.GetBool() )
			{
				for( int slot = 0; slot < 6; slot++ )
				{
					if( groupCount[slot] > 0 )
					{
						ShadowCacheCopyInstancedDraw( globalFramebuffers.shadowAtlasFBO->GetApiObject(), atlasSize, copySrcTex[slot], ( uint32 )groupStart[slot], ( uint32 )groupCount[slot] );
					}
				}
			}
			else
			{
				for( int slot = 0; slot < 6; slot++ )
				{
					for( int k = 0; k < groupCount[slot]; k++ )
					{
						ShadowCacheCopyDraw( globalFramebuffers.shadowAtlasFBO->GetApiObject(), 0, copySrcTex[slot], sortedCopies[groupStart[slot] + k] );
					}
				}
			}

			// the copies set the device's state behind the engine's back ( D34 )
			ResetGraphicsStateCache();
		}

		renderLog.CloseBlock();

		//puncho - reconcile: active casters and fallback maps belong to the atlas.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_SHADOW );
		}
	}
	// ---- END TRACK S ----

	//
	// for each light, perform shadowing to a big atlas Framebuffer
	//
	shadowIndex = 0;
	int failedNum = 0;
	//puncho start
	const int profileLights = r_profileLights.GetInteger();
	PROFILE_STATIC_DESC( descEmitterCpu, "ShadowAtlas_Emitter", Optick::Category::Rendering );
	PROFILE_STATIC_DESC( descEmitterGpu, "ShadowAtlas_Emitter", Optick::Category::GPU_Shadows );
	PROFILE_STATIC_DESC( descLightCpu, "ShadowAtlas_Light", Optick::Category::Rendering );
	PROFILE_STATIC_DESC( descLightGpu, "ShadowAtlas_Light", Optick::Category::GPU_Shadows );
	//puncho end

	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->lightShader->IsFogLight() )
		{
			continue;
		}

		if( vLight->lightShader->IsBlendLight() )
		{
			continue;
		}

		if( !R_ViewLightIsLit( vLight ) )
		{
			continue;
		}

		if( !R_ViewLightHasShadowMap( vLight ) )
		{
			// light doesn't cast shadows
			vLight->imageSize.x = vLight->imageSize.y = -1;
			continue;
		}

		const idMaterial* lightShader = vLight->lightShader;
		//puncho start
		const bool isEmitter = R_LightUsesEmitterPath( vLight );
		const bool profileLight = ( profileLights == 2 ) || ( profileLights == 1 && isEmitter );
		idOptionalGpuProfileScope lightScope( profileLight ? ( isEmitter ? descEmitterCpu : descLightCpu ) : NULL,
											  profileLight ? ( isEmitter ? descEmitterGpu : descLightGpu ) : NULL );
		if( profileLight && isEmitter )
		{
			PROFILE_EVENT_TAG( "lightShader", lightShader->GetName() );
		}
		//puncho end
		renderLog.OpenBlock( lightShader->GetName(), colorMdGrey );

		int	side, sideStop;

		if( vLight->parallel )
		{
			side = 0;
			sideStop = numCascades;
		}
		else if( vLight->pointLight )
		{
			if( singleSide != -1 )
			{
				side = singleSide;
				sideStop = side + 1;
			}
			else
			{
				side = 0;
				sideStop = 6;
			}
		}
		else
		{
			side = -1;
			sideStop = 0;
		}

		//vLight->imageSize.x = shadowMapResolutions[ vLight->shadowLOD ];
		//vLight->imageSize.y = shadowMapResolutions[ vLight->shadowLOD ];

		if( !vLight->parallel && vLight->pointLight && singleSide == -1 && ( vLight->shadowAllocatedSides & 0x3F ) == 0 )
		{
			vLight->imageSize.x = -1;
			vLight->imageSize.y = -1;
			for( int s = 0; s < 6; s++ )
			{
				vLight->imageAtlasOffset[ s ].Set( -1, -1 );
			}
			renderLog.CloseBlock();
			continue;
		}

		const int lodSize = shadowMapResolutions[ vLight->shadowLOD ];
		vLight->imageSize.x = lodSize;
		vLight->imageSize.y = lodSize;

		bool imageFitsIntoAtlas = true;

		for( ; side < sideStop ; side++ )
		{
			int slice = Max( 0, side );
			if( !vLight->parallel && vLight->pointLight && singleSide == -1 && ( vLight->shadowAllocatedSides & ( 1u << slice ) ) == 0 )
			{
				vLight->imageAtlasOffset[ slice ].Set( -1, -1 );
				continue;
			}
			if( vLight->IsSideDirectCache( slice ) )
			{
				idRenderMatrix lightProjectionRenderMatrix;
				idRenderMatrix lightViewRenderMatrix;
				SetupShadowMapMatrices( vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );
				continue;
			}

			assert( outputSizes[ shadowIndex ] == lodSize );
			vLight->imageAtlasOffset[ slice ].x = outputPositions[ shadowIndex ].x;
			vLight->imageAtlasOffset[ slice ].y = outputPositions[ shadowIndex ].y;

			const int tileIndex = shadowIndex;		// TRACK S ( S3b ): this side's tile, as the copy loop counted it
			shadowIndex++;

			if( vLight->imageAtlasOffset[ slice ].x == -1 || vLight->imageAtlasOffset[ slice ].y == -1 )
			{
				// didn't fit into atlas anymore
				imageFitsIntoAtlas = false;
				failedNum++;
				continue;
			}
			// ---- TRACK V ( V5, row 66 ): this side's texels, where the light lights only the fog ----
			if( R_ViewLightLightsOnlyFog( vLight ) )
			{
				pc.c_shadowAtlasFogOnlyTexels += vLight->imageSize.x * vLight->imageSize.y;
			}
			// ---- END TRACK V ----

			if( tileCopied != NULL && tileCopied[tileIndex] != 0 )
			{
				// TRACK S ( S2c, S3b ): a cached unit: its static map was copied into the tile before this
				// loop; its active casters are drawn on top. Shading reads shadowV and shadowP whether or not
				// a caster is drawn: ShadowMapPassFast sets them when it runs, so they are set here only when
				// it does not
				const int bit = 1 << slice;
				if( ( vLight->shadowActiveSides & bit ) != 0 )
				{
					ShadowMapPassFast( vLight->globalShadows, vLight, side, true, vLight->shadowCasterBits, bit | SCB_STATIC, bit );
				}
				else
				{
					idRenderMatrix lightProjectionRenderMatrix;
					idRenderMatrix lightViewRenderMatrix;
					SetupShadowMapMatrices( vLight, side, lightProjectionRenderMatrix, lightViewRenderMatrix );
				}
			}
			else if( snapshot && vLight->shadowCasterBits != NULL )
			{
				// TRACK S ( S2a ): only the casters whose bounds reach this side
				ShadowMapPassFast( vLight->globalShadows, vLight, side, true, vLight->shadowCasterBits, 1 << slice, 1 << slice );
			}
			else
			{
				ShadowMapPassFast( vLight->globalShadows, vLight, side, true );
			}
		}

		if( !imageFitsIntoAtlas )
		{
			vLight->imageSize.x = -1;
		}

		// ---- TRACK V ( V5, row 66 ): what the fog takes of the atlas. A light that lights only the fog and has all its places
		// ( its texels are counted per side above ); a light with surfaces that the atlas refused ( shadows its surfaces lost ) ----
		if( R_ViewLightLightsOnlyFog( vLight ) )
		{
			if( imageFitsIntoAtlas )
			{
				pc.c_shadowAtlasFogOnlyLights++;
			}
			else
			{
				pc.c_shadowAtlasFogOnlyRefused++;		// V6 ( row 181 ): a light that lights only the fog and lost a place
			}
		}
		else if( !imageFitsIntoAtlas )
		{
			pc.c_shadowAtlasSurfaceRefused++;
		}
		// ---- END TRACK V ----

		renderLog.CloseBlock();
	}

	assert( shadowIndex == inputSizes.Num() );

	pc.c_shadowAtlasFailed += failedNum;
	if( failedNum > shadowAtlasFailedHighWater )
	{
		shadowAtlasFailedHighWater = failedNum;
		common->Warning( "shadow atlas overflow: %d lights", failedNum );
	}

	// go back to main render target
	if( previousFramebuffer != NULL )
	{
		previousFramebuffer->Bind();
	}
	else
	{
		Framebuffer::Unbind();
	}
	renderProgManager.Unbind();

	GL_State( GLS_DEFAULT );

	SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );

	// go back from light view to default camera view
	ResetViewportAndScissorToDefaultCamera( _viewDef );

	// unbind texture units
	GL_SelectTexture( 0 );

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();

	TransitionShadowCacheAtlasForSampling();
}

/*
==============================================================================================

DRAW INTERACTIONS

==============================================================================================
*/
//puncho start
/*
====================
R_EmitterShapeName / R_EmitterFalloffName

Short names for a light's debug-marker tag, from static tables so a caller can compose them inside one
va() expression. Table sizes are asserted against the enums in Emitter.h, so adding a shape or falloff
curve without naming it here stops the build instead of printing the wrong name. The clamps matter:
the numbers come from a view emitter whose block can come from a hand-edited map.
====================
*/
static const char* R_EmitterShapeName( int shape )
{
	static const int emShapeNameCount = 3;
	static const char* emShapeNames[emShapeNameCount] =
	{
		"omni",
		"spot",
		"sun",
	};
	compile_time_assert( emShapeNameCount == ( EM_SUN + 1 ) );

	return emShapeNames[idMath::ClampInt( 0, emShapeNameCount - 1, shape )];
}

static const char* R_EmitterFalloffName( int falloff )
{
	static const int emFalloffNameCount = 5;
	static const char* emFalloffNames[emFalloffNameCount] =
	{
		"invsq",
		"linear",
		"smooth",
		"exp",
		"invsq_clamped",
	};
	compile_time_assert( emFalloffNameCount == ( EMF_INVSQUARE_CLAMPED + 1 ) );

	return emFalloffNames[idMath::ClampInt( 0, emFalloffNameCount - 1, falloff )];
}
//puncho end

/*
==================
idRenderBackend::ShadowMapsForLightNoAtlas

One light's shadow maps rendered into the shared per-LOD images - the non-atlas path, moved out of
DrawInteractionsPass so DrawTranslucentInteractions can render them again before that light's
translucent chain samples the same images.
==================
*/
void idRenderBackend::ShadowMapsForLightNoAtlas( const viewLight_t* vLight, Framebuffer* previousFramebuffer )
{
	int	side, sideStop;

	if( vLight->parallel )
	{
		side = 0;
		sideStop = r_shadowMapSplits.GetInteger() + 1;
	}
	else if( vLight->pointLight )
	{
		if( r_shadowMapSingleSide.GetInteger() != -1 )
		{
			side = r_shadowMapSingleSide.GetInteger();
			sideStop = side + 1;
		}
		else
		{
			side = 0;
			sideStop = 6;
		}
	}
	else
	{
		side = -1;
		sideStop = 0;
	}

	for( ; side < sideStop ; side++ )
	{
		// vLight is const but we make an exception here to store the shadow matrices per vLight
		// OPTIMIZE: these calculations could be moved to the renderer frontend into the multithreaded job
		ShadowMapPassFast( vLight->globalShadows, ( viewLight_t* ) vLight, side, false );
	}

	// go back to main render target
	if( previousFramebuffer != NULL )
	{
		previousFramebuffer->Bind();
	}
	else
	{
		Framebuffer::Unbind();
	}
	renderProgManager.Unbind();
}

//puncho start
/*
==================
idRenderBackend::DrawInteractionsPass

One filtered walk of the view's lights: the texture-light phase (emitterPass false) or the emitter
phase (emitterPass true). Split out of DrawInteractions so each phase carries its own GPU timer and its
own Optick GPU event; the loop body is the original, moved verbatim. Each light passes the filter in
exactly one phase, so the per-light Optick scopes and the counters fire once per light per frame.
==================
*/
void idRenderBackend::DrawInteractionsPass( const viewDef_t* _viewDef, bool emitterPass, Framebuffer* previousFramebuffer, bool useLightDepthBounds )
{
	//puncho start
	//puncho - reconcile RO-1: the diagnostic replay draws the same lights without counting or profiling them.
	const bool countLights = !lightDiffPassA;
	const int profileLights = countLights ? r_profileLights.GetInteger() : 0;
	PROFILE_STATIC_DESC( descEmitterCpu, "Interactions_Emitter", Optick::Category::Rendering );
	PROFILE_STATIC_DESC( descEmitterGpu, "Interactions_Emitter", Optick::Category::GPU_Lighting );
	PROFILE_STATIC_DESC( descLightCpu, "Interactions_Light", Optick::Category::Rendering );
	PROFILE_STATIC_DESC( descLightGpu, "Interactions_Light", Optick::Category::GPU_Lighting );
	//puncho end

	//
	// for each light, perform shadowing and adding
	//
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		// do fogging later
		if( vLight->lightShader->IsFogLight() )
		{
			continue;
		}
		if( vLight->lightShader->IsBlendLight() )
		{
			continue;
		}

		if( vLight->localInteractions == NULL && vLight->globalInteractions == NULL && vLight->translucentInteractions == NULL )
		{
			continue;
		}

		//puncho start - classify once, count. Below the fog, blend and no-interaction skips above, so the
		// counters describe lights that entered the interaction path.
		const bool isEmitter = R_LightUsesEmitterPath( vLight );
		// filter to this phase; the continue precedes every marker, scope and counter
		if( isEmitter != emitterPass )
		{
			continue;
		}
		//puncho - reconcile RO-1: one replay test per light; profileLights is masked once per call above.
		if( countLights )
		{
			if( isEmitter )
			{
				pc.c_emitterLights++;
			}
			else
			{
				pc.c_textureLights++;
			}
		}
		//puncho end

		const idMaterial* lightShader = vLight->lightShader;
		//puncho start
		const bool profileLight = ( profileLights == 2 ) || ( profileLights == 1 && isEmitter );
		idOptionalGpuProfileScope lightScope( profileLight ? ( isEmitter ? descEmitterCpu : descLightCpu ) : NULL,
											  profileLight ? ( isEmitter ? descEmitterGpu : descLightGpu ) : NULL );
		if( profileLight && isEmitter )
		{
			PROFILE_EVENT_TAG( "lightShader", lightShader->GetName() );
			PROFILE_EVENT_TAG( "emShape", vLight->emitter->shape );
			PROFILE_EVENT_TAG( "emFalloff", vLight->emitter->falloff );
			PROFILE_EVENT_TAG( "emPattern", vLight->emitter->pattern );
			PROFILE_EVENT_TAG( "origin", vLight->globalLightOrigin.x, vLight->globalLightOrigin.y, vLight->globalLightOrigin.z );
		}
		//puncho end
		//puncho start - name the block by the path the light takes. PC_BeginNamedEvent's r_logLevel
		// early-out is inside the callee, so the composition is gated here or every light pays a va()
		// per frame. va() in this fork is the c_str() of a temporary that lives only to the end of this
		// full expression (idlib/Str.h:407-409): it is passed straight through and never stored.
		if( r_logLevel.GetInteger() > 0 )
		{
			if( isEmitter )
			{
				renderLog.OpenBlock( va( "%s [EM %s/%s]", lightShader->GetName(), R_EmitterShapeName( vLight->emitter->shape ), R_EmitterFalloffName( vLight->emitter->falloff ) ), colorMdGrey );
			}
			else
			{
				renderLog.OpenBlock( va( "%s [TEX]", lightShader->GetName() ), colorMdGrey );
			}
		}
		else
		{
			renderLog.OpenBlock( lightShader->GetName(), colorMdGrey );
		}
		//puncho end

		// set the depth bounds for the whole light
		if( useLightDepthBounds )
		{
			GL_DepthBoundsTest( vLight->scissorRect.zmin, vLight->scissorRect.zmax );
		}

		// RB: render interactions with shadow mapping
		{
			if( !r_useShadowAtlas.GetBool() && R_ViewLightHasShadowMap( vLight ) )
			{
				//puncho - reconcile: keep shadow time out of the resumed interaction interval.
				if( concurrencyStats )
				{
					MarkBackendPass( BP_SHADOW );
				}
				ShadowMapsForLightNoAtlas( vLight, previousFramebuffer );
				if( concurrencyStats )
				{
					//puncho - reconcile: the diagnostic replay resumes its own interval.
					MarkBackendPass( lightDiffPassA ? BP_LIGHT_DIFF : ( emitterPass ? BP_INTER_EMITTER : BP_INTER_TEXTURE ) );
				}
			}

			GL_State( GLS_DEFAULT );

			SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );

			// go back from light view to default camera view
			ResetViewportAndScissorToDefaultCamera( _viewDef );

			if( vLight->localInteractions != NULL )
			{
				renderLog.OpenBlock( "Local Light Interactions", colorPurple );
				RenderInteractions( vLight->localInteractions, vLight, GLS_DEPTHFUNC_EQUAL, false, useLightDepthBounds, INTERACTION_SORT_ALL );
				renderLog.CloseBlock();
			}

			if( vLight->globalInteractions != NULL )
			{
				renderLog.OpenBlock( "Global Light Interactions", colorPurple );
				RenderInteractions( vLight->globalInteractions, vLight, GLS_DEPTHFUNC_EQUAL, false, useLightDepthBounds, INTERACTION_SORT_ALL );
				renderLog.CloseBlock();
			}
		}
		// RB end

		// X0 ( D83 ): only the lit decals ( sort < SS_FAR ) are drawn here; free-standing translucents are drawn after the fog apply, in DrawTranslucentInteractions
		if( vLight->translucentInteractions != NULL && !r_skipTranslucent.GetBool() )
		{
			renderLog.OpenBlock( "Translucent Interactions", colorCyan );

			// Disable the depth bounds test because translucent surfaces don't work with
			// the depth bounds tests since they did not write depth during the depth pass.
			if( useLightDepthBounds )
			{
				GL_DepthBoundsTest( 0.0f, 0.0f );
			}

			// The depth buffer wasn't filled in for translucent surfaces, so they
			// can never be constrained to perforated surfaces with the depthfunc equal.

			// Translucent surfaces do not receive shadows. This is a case where a
			// shadow buffer solution would work but stencil shadows do not because
			// stencil shadows only affect surfaces that contribute to the view depth
			// buffer and translucent surfaces do not contribute to the view depth buffer.

			RenderInteractions( vLight->translucentInteractions, vLight, GLS_DEPTHFUNC_LESS, false, false, INTERACTION_SORT_BELOW_FAR );

			renderLog.CloseBlock();
		}

		renderLog.CloseBlock();
	}
}
//puncho end

/*
==================
idRenderBackend::DrawInteractions
==================
*/
void idRenderBackend::DrawInteractions( const viewDef_t* _viewDef )
{
	if( r_skipInteractions.GetBool() || viewDef->viewLights == NULL )
	{
		return;
	}

	//OPTICK_EVENT( "Render_Interactions" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_Interactions" );

	renderLog.OpenMainBlock( MRB_DRAW_INTERACTIONS );
	renderLog.OpenBlock( "Render_Interactions", colorYellow );

	GL_SelectTexture( 0 );

	const bool useLightDepthBounds = false; //r_useLightDepthBounds.GetBool() && !r_useShadowMapping.GetBool();

	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();
	//puncho start - two ordered phases, one GPU timer each. This cannot be done per light: a main block is
	// measured only on its first Open/Close pair in a frame (the !timerUsed guards, RenderLog.cpp:169 and
	// :196). Reordering is safe because interactions are additive (GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE)
	// with depth writes masked and the test EQUAL against the prepass (LESS for translucent interactions),
	// so no light occludes another; two filtered walks of the same list keep the frontend's largest-first
	// order inside each phase. Each phase has its own braces so the two Optick GPU events do not nest in
	// each other. Both phases open unconditionally, so an empty phase reads a live ~0 instead of a dead 0.
	{
		OPTICK_GPU_EVENT( "Render_Interactions_Tex" );

		renderLog.OpenMainBlock( MRB_DRAW_INTERACTIONS_TEX );
		renderLog.OpenBlock( "Render_Interactions_Tex", colorYellow );

		DrawInteractionsPass( _viewDef, false, previousFramebuffer, useLightDepthBounds );

		renderLog.CloseBlock();
		renderLog.CloseMainBlock( MRB_DRAW_INTERACTIONS_TEX );
	}

	//puncho
	if( concurrencyStats )
	{
		//puncho - reconcile: LightDiffPass replays both phases inside its diagnostic interval.
		MarkBackendPass( lightDiffPassA ? BP_LIGHT_DIFF : BP_INTER_EMITTER );
	}
	{
		OPTICK_GPU_EVENT( "Render_Interactions_Emitter" );

		renderLog.OpenMainBlock( MRB_DRAW_INTERACTIONS_EMITTER );
		renderLog.OpenBlock( "Render_Interactions_Emitter", colorYellow );

		DrawInteractionsPass( _viewDef, true, previousFramebuffer, useLightDepthBounds );

		renderLog.CloseBlock();
		renderLog.CloseMainBlock( MRB_DRAW_INTERACTIONS_EMITTER );
	}
	//puncho end

	// disable stencil shadow test
	GL_State( GLS_DEFAULT );

	// unbind texture units
	GL_SelectTexture( 0 );

	// reset depth bounds
	if( useLightDepthBounds )
	{
		GL_DepthBoundsTest( 0.0f, 0.0f );
	}

	renderLog.CloseBlock();
	//puncho: named - the phase blocks above overwrote idRenderLog::mainBlock (RenderLog.cpp:186-191); an argless close would leave MRB_DRAW_INTERACTIONS begun and never ended
	renderLog.CloseMainBlock( MRB_DRAW_INTERACTIONS );
}

/*
==================
idRenderBackend::DrawTranslucentInteractions

The free-standing lit translucents of every light ( sort >= SS_FAR: glass ), drawn after the fog
apply ( D83 ) so the apply dims what lies behind them. Lit decals ( sort < SS_FAR ) stay in
DrawInteractionsPass: a decal lies on an opaque surface, its light must be added before the blended
surfaces that can lie over it, and the apply then fogs it like the surface under it.
==================
*/
bool idRenderBackend::DrawTranslucentInteractions( const viewDef_t* _viewDef, const int stereoEye,
												   const refractFilter_t refractFilter, bool* skippedActiveRefractOut )
{
	if( skippedActiveRefractOut != NULL )
	{
		*skippedActiveRefractOut = false;
	}
	if( r_skipInteractions.GetBool() || r_skipTranslucent.GetBool() || viewDef->viewLights == NULL )
	{
		return false;
	}

	bool drewAny = false;

	//puncho - reconcile RV2-2: same profile descriptions as DrawInteractionsPass; create none while off.
	const int profileLights = r_profileLights.GetInteger();
	const profileDesc_t* descEmitterCpu = NULL;
	const profileDesc_t* descEmitterGpu = NULL;
	const profileDesc_t* descLightCpu = NULL;
	const profileDesc_t* descLightGpu = NULL;
	if( profileLights != 0 )
	{
		PROFILE_STATIC_DESC( emitterCpu, "Interactions_Emitter", Optick::Category::Rendering );
		PROFILE_STATIC_DESC( emitterGpu, "Interactions_Emitter", Optick::Category::GPU_Lighting );
		PROFILE_STATIC_DESC( lightCpu, "Interactions_Light", Optick::Category::Rendering );
		PROFILE_STATIC_DESC( lightGpu, "Interactions_Light", Optick::Category::GPU_Lighting );
		descEmitterCpu = emitterCpu;
		descEmitterGpu = emitterGpu;
		descLightCpu = lightCpu;
		descLightGpu = lightGpu;
	}

	renderLog.OpenBlock( "Render_Interactions_Translucent", colorCyan );

	GL_SelectTexture( 0 );

	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();

	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->translucentInteractions == NULL )
		{
			continue;
		}
		if( vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
		{
			continue;
		}

		// the chain may hold only lit decals, which DrawInteractionsPass already drew; skip the light
		// before any work, so its shadow maps are not re-rendered for nothing when the atlas is off
		bool hasFarSurface = false;
		for( const drawSurf_t* walk = vLight->translucentInteractions; walk != NULL; walk = walk->nextOnLight )
		{
			if( walk->material->GetSort() < SS_FAR )
			{
				continue;
			}
			if( R_SurfaceUsesGlassPbr( walk ) && walk->material->GetGlassPbrParms().dirtMode == GLASS_DIRT_DIFFUSE )
			{
				continue;
			}
			if( refractFilter != REFRACT_FILTER_NONE )
			{
				const bool isActiveRefract = RB_IsActiveRefractSurface( viewDef, walk, stereoEye );
				if( refractFilter == REFRACT_FILTER_SKIP_ACTIVE && isActiveRefract )
				{
					if( skippedActiveRefractOut != NULL )
					{
						*skippedActiveRefractOut = true;
					}
					continue;
				}
				if( refractFilter == REFRACT_FILTER_ONLY_ACTIVE && !isActiveRefract )
				{
					continue;
				}
			}
			hasFarSurface = true;
			if( refractFilter != REFRACT_FILTER_SKIP_ACTIVE || skippedActiveRefractOut == NULL || *skippedActiveRefractOut )
			{
				break;
			}
		}
		if( !hasFarSurface )
		{
			continue;
		}

		//puncho - reconcile RV2-2: profile the moved light work only after the far-surface filter.
		const bool isEmitter = R_LightUsesEmitterPath( vLight );
		const bool profileLight = ( profileLights == 2 ) || ( profileLights == 1 && isEmitter );
		idOptionalGpuProfileScope lightScope( profileLight ? ( isEmitter ? descEmitterCpu : descLightCpu ) : NULL,
											  profileLight ? ( isEmitter ? descEmitterGpu : descLightGpu ) : NULL );
		if( profileLight && isEmitter )
		{
			PROFILE_EVENT_TAG( "lightShader", vLight->lightShader->GetName() );
			PROFILE_EVENT_TAG( "emShape", vLight->emitter->shape );
			PROFILE_EVENT_TAG( "emFalloff", vLight->emitter->falloff );
			PROFILE_EVENT_TAG( "emPattern", vLight->emitter->pattern );
			PROFILE_EVENT_TAG( "origin", vLight->globalLightOrigin.x, vLight->globalLightOrigin.y, vLight->globalLightOrigin.z );
		}

		// without the atlas every light renders into the same per-LOD shadow images just before its own
		// interactions, so this light's maps are rendered again before its translucent chain samples them
		if( !r_useShadowAtlas.GetBool() && R_ViewLightHasShadowMap( vLight ) )
		{
			//puncho - reconcile: the moved translucent chain also redraws non-atlas maps.
			if( concurrencyStats )
			{
				MarkBackendPass( BP_SHADOW );
			}
			ShadowMapsForLightNoAtlas( vLight, previousFramebuffer );
			//puncho - reconcile: resume the translucent interval.
			if( concurrencyStats )
			{
				MarkBackendPass( BP_INTER_TRANSLUCENT );
			}
		}

		GL_State( GLS_DEFAULT );
		SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );
		ResetViewportAndScissorToDefaultCamera( _viewDef );

		renderLog.OpenBlock( "Translucent Interactions", colorCyan );
		// ---- TRACK V ( V5 ): these draws take their programs' fog twins in the fog view, in DrawSingleInteraction ( D83 ) ----
		// ---- END TRACK V ----
		drewAny = true;
		RenderInteractions( vLight->translucentInteractions, vLight, GLS_DEPTHFUNC_LESS, false, false, INTERACTION_SORT_FAR_AND_ABOVE, stereoEye, refractFilter );
		renderLog.CloseBlock();
	}

	GL_State( GLS_DEFAULT );
	GL_SelectTexture( 0 );

	renderLog.CloseBlock();
	return drewAny;
}

/*
=============================================================================================

NON-INTERACTION SHADER PASSES

=============================================================================================
*/

// ---- TRACK V ( V5 ) ----
/*
=====================
FroxelFogBlendKind

How a translucent stage drawn after the fog view's apply is fogged by its own shader ( froxel_fog.inc.hlsl,
FroxelFogTranslucent ), from the blend it draws with. The picture behind it was fogged by the apply to its own
depth, so what the blend keeps of it keeps that fog, and what the stage adds is seen through the fog to the
stage. -1: every blend not listed below ( a destination-alpha source, ONE with SRC_ALPHA, ... ), and a blend op
other than add: drawn unfogged ( review O1-8 ).
0 adds ( destination factor ONE ): exact where the source factor reads no colour ( ONE, SRC_ALPHA,
ONE_MINUS_SRC_ALPHA ); with a source factor that reads a colour ( DST_COLOR, ONE_MINUS_DST_COLOR ), and
for ZERO or ONE with ONE_MINUS_SRC_COLOR ( a darkening, a screen; V5f, F1-5 ), the stage fades out in the fog instead, which is not exact
( consultant CN1-1 ). 1 lays over ( SRC_ALPHA with ONE_MINUS_SRC_ALPHA, or ONE with ZERO ), 2 lays over
premultiplied ( ONE with ONE_MINUS_SRC_ALPHA ): exact. 3 filters ( DST_COLOR with ZERO, ZERO with SRC_COLOR ), 4
filters twice ( DST_COLOR with SRC_COLOR ): they fade out, not exact. ( ZERO with ONE, "blend none", never draws:
the stage loop skips it first. )
=====================
*/
static int FroxelFogBlendKind( const uint64 stateBits )
{
	if( ( stateBits & GLS_COLORMASK ) == GLS_COLORMASK )
	{
		return -1;
	}
	if( ( stateBits & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
	{
		return -1;
	}
	const uint64 src = stateBits & GLS_SRCBLEND_BITS;
	const uint64 dst = stateBits & GLS_DSTBLEND_BITS;
	if( src == GLS_SRCBLEND_DST_ALPHA || src == GLS_SRCBLEND_ONE_MINUS_DST_ALPHA )
	{
		return -1;
	}
	if( dst == GLS_DSTBLEND_ONE || ( ( src == GLS_SRCBLEND_ZERO || src == GLS_SRCBLEND_ONE ) && dst == GLS_DSTBLEND_ONE_MINUS_SRC_COLOR ) )		// V5f: and the screen blend ( F1-5 )
	{
		return 0;
	}
	if( ( src == GLS_SRCBLEND_SRC_ALPHA && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) || ( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ZERO ) )
	{
		return 1;
	}
	if( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA )
	{
		return 2;
	}
	if( ( src == GLS_SRCBLEND_DST_COLOR && dst == GLS_DSTBLEND_ZERO ) || ( src == GLS_SRCBLEND_ZERO && dst == GLS_DSTBLEND_SRC_COLOR ) )
	{
		return 3;
	}
	if( src == GLS_SRCBLEND_DST_COLOR && dst == GLS_DSTBLEND_SRC_COLOR )
	{
		return 4;
	}
	return -1;
}
// ---- END TRACK V ----

// ---- TRACK T ( WP-T1 ) ----
idCVar r_softParticles( "r_softParticles", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "fade particle quads against scene depth" );
idCVar r_softParticlesDistance( "r_softParticlesDistance", "16", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "default soft-particle fade distance in world units", 1.0f, 1024.0f );
idCVar r_softParticlesDebug( "r_softParticlesDebug", "0", CVAR_RENDERER | CVAR_INTEGER, "0 off, 1 fade factor as grey, 2 soft green / marked hard red", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
// ---- TRACK T ( WP-T2 ) ----
idCVar r_softParticlesNearStart( "r_softParticlesNearStart", "4", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "near-camera fade start distance in world units", 0.0f, 64.0f );
idCVar r_softParticlesNearLength( "r_softParticlesNearLength", "24", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "near-camera fade length in world units; 0 disables near fade", 0.0f, 128.0f );
idCVar r_softParticlesNearCull( "r_softParticlesNearCull", "1", CVAR_RENDERER | CVAR_BOOL, "CPU-cull particle quads wholly nearer than r_softParticlesNearStart" );
// ---- END TRACK T ----

// Writes the view's soft-particle constants once: the depth decode from this view's projection and the near fade from
// the cvars as this view's front end read them ( viewDef_t::softParticles* ). Called where the view's depth becomes
// valid ( DrawViewInternal ), before any stage binds the soft program.
void idRenderBackend::WriteSoftParticleViewParms()
{
	softParticleParms_t parms;
	parms.viewParms.Set( viewDef->projectionMatrix[3 * 4 + 2], viewDef->projectionMatrix[2 * 4 + 2],
		viewDef->softParticlesNearStart, viewDef->softParticlesNearLength > 0.0f ? 1.0f / viewDef->softParticlesNearLength : 0.0f );
	commandList->writeBuffer( softParticleParms, &parms, sizeof( parms ) );
}

// The per-stage values ride the spare lanes of rpAlphaTest ( y invDistance, z blendRule, w debug; .x stays the alpha
// test value, 0 for these stages ), so the volatile buffer is not touched per draw ( the second review wave: a write
// per soft draw whose blend rule or distance differed from the last could exhaust the ring on Vulkan ).
void idRenderBackend::SetSoftParticleStageParms( const idMaterial* shader, int blendRule, int debugMode )
{
	const float matDist = shader->GetSoftParticleDistance();
	const float dist = ( matDist > 0.0f ) ? Max( matDist, 1.0f ) : viewDef->softParticlesDistance;
	const idVec4 stageParms( 0.0f, 1.0f / dist, ( float )blendRule, ( float )debugMode );
	renderProgManager.SetRenderParm( RENDERPARM_ALPHA_TEST, stageParms.ToFloatPtr() );
	alphaTestExtParmsDirty = true;
}

// ---- WP-E1 ( Wave 2C ): final linear scale multiplier for an additive emissive stage ( shared by DrawShaderPasses and ViewHasActiveGlowStage ) ----
static float R_ComputeEmissiveStageScale( const idMaterial* shader, const float* regs, const viewEntity_t* space, const viewDef_t* viewDef )
{
	const float baseScale = space->isBeamOrMd3
		? regs[ shader->GetEmissiveBaseReg() ]
		: regs[ shader->GetEmissiveScaleReg() ];
	bool isBake = false;
	for( const viewDef_t* v = viewDef; v != NULL; v = v->superView )
	{
		if( ( v->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
		{
			isBake = true;
			break;
		}
	}
	const float bakeFactor = isBake
		? ( ( space->isBeamOrMd3 ? 1.0f : regs[ shader->GetEmissiveBakeReg() ] ) * r_bakeEmissiveScale.GetFloat() )
		: 1.0f;
	return Max( 0.0f, baseScale * r_emissiveScale.GetFloat() * bakeFactor );
}
// ---- END WP-E1 ----

bool idRenderBackend::ViewHasSoftParticles( const drawSurf_t* const* drawSurfs, int numDrawSurfs ) const
{
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* ds = drawSurfs[i];
		if( ds->softParticle != 0 && ds->jointCache == 0 && ds->numIndexes > 0 && !ds->space->weaponDepthHack && ds->space->modelDepthHack == 0.0f
			&& !ds->space->isGuiSurface && ds->material != NULL && ds->material->GetSort() < SS_POST_PROCESS && R_MaterialHasSoftStage( ds->material ) )
		{
			return true;
		}
	}
	return false;
}
// ---- END TRACK T ----

/*
=====================
R_GetSurfaceCullBits
=====================
*/
static uint64 R_GetSurfaceCullBits( const drawSurf_t* surf, const idMaterial* shader )
{
	if( surf->space->isGuiSurface )
	{
		return GLS_CULL_TWOSIDED;
	}
	switch( shader->GetCullType() )
	{
		case CT_TWO_SIDED:
			return GLS_CULL_TWOSIDED;
		case CT_BACK_SIDED:
			return GLS_CULL_BACKSIDED;
		case CT_FRONT_SIDED:
		default:
			return GLS_CULL_FRONTSIDED;
	}
}

/*
=====================
idRenderBackend::DrawFxVolumePass

WP-SPRITE-FX (Stage 4): renders placeable 3D FX volumes (Bottom <-> Middle Sprite Sheet <-> Top)
docked right after Render_ShaderPassesPost and before DBG_RenderDebugTools / R_HDRShotCopy / TAA.
=====================
*/
void idRenderBackend::DrawFxVolumePass( const viewDef_t* _viewDef, bool hiZBuiltThisView )
{
	if( _viewDef == NULL || _viewDef->fxVolumes == NULL || _viewDef->fxVolumes->numVolumes <= 0 )
	{
		return;
	}
	Framebuffer* activeFB = ( currentFrameBuffer != NULL && currentFrameBuffer->GetApiObject() != NULL )
							? currentFrameBuffer
							: globalFramebuffers.hdrFBO;
	if( activeFB == NULL || activeFB->GetApiObject() == NULL )
	{
		return;
	}
	nvrhi::IFramebuffer* hdrFB = activeFB->GetApiObject();
	if( hdrFB->getDesc().colorAttachments.empty() )
	{
		return;
	}
	nvrhi::ITexture* hdrColorTex = hdrFB->getDesc().colorAttachments[0].texture;
	if( hdrColorTex == NULL )
	{
		return;
	}

	nvrhi::ITexture* depthTex = NULL;
	if( ( hiZBuiltThisView || softParticleDepthValid ) && globalImages->hierarchicalZbufferImage != NULL && globalImages->hierarchicalZbufferImage->IsLoaded() )
	{
		depthTex = globalImages->hierarchicalZbufferImage->GetTextureHandle().Get();
	}
	else if( globalImages->currentDepthImage != NULL && globalImages->currentDepthImage->IsLoaded() )
	{
		depthTex = globalImages->currentDepthImage->GetTextureHandle().Get();
	}
	if( depthTex == NULL )
	{
		return;
	}

	idVec4 sourceBox( 0.0f, 0.0f, 1.0f, 1.0f );
	Framebuffer* copyTarget = R_SupersampleCopyTarget( _viewDef, hdrColorTex, sourceBox );
	if( copyTarget == NULL || copyTarget->GetApiObject() == NULL || copyTarget->GetApiObject()->getDesc().colorAttachments.empty() )
	{
		return;
	}
	nvrhi::ITexture* copyColorTex = copyTarget->GetApiObject()->getDesc().colorAttachments[0].texture;
	if( copyColorTex == NULL )
	{
		return;
	}

	if( fxVolumePass == nullptr )
	{
		fxVolumePass = new FxVolumePass( deviceManager->GetDevice(), &commonPasses );
	}

	OPTICK_GPU_EVENT( "Render_FxVolumePass" );
	renderLog.OpenBlock( "Render_FxVolumePass", colorYellow );
	fxVolumePass->Render( commandList, _viewDef, hdrColorTex, copyTarget->GetApiObject(), copyColorTex,
						  copyTarget->GetWidth(), copyTarget->GetHeight(), depthTex, sourceBox );
	renderLog.CloseBlock();

	ResetGraphicsStateCache();
	activeFB->Bind();
	ResetViewportAndScissorToDefaultCamera( _viewDef );
}

/*
=====================
idRenderBackend::DrawRefractPass

WP-J15 & WP-J25 ( Wave 4C ): renders unified refractive / frosted glass and liquid surfaces
after VolumetricFogPass::Apply using H3 captured scene HDR color, optional 3-mip FrostPass,
_cszBuffer mip 0 depth guard, and optional WP-J25 _mirrorRender0 linear HDR planar mirror.
Trailing enabled SL_AMBIENT stages (e.g. blend gl_dst_alpha, gl_one cube maps) execute
immediately per surface with GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK before forward translucent
and interaction passes can overwrite dst_alpha.
=====================
*/
static void RB_GlassGetStageMatrix( const float* regs, const shaderStage_t* stage, idVec4& outS, idVec4& outT )
{
	if( stage != NULL && stage->texture.hasMatrix )
	{
		float mat[16];
		RB_GetShaderTextureMatrix( regs, &stage->texture, mat );
		outS.Set( mat[0 * 4 + 0], mat[1 * 4 + 0], mat[2 * 4 + 0], mat[3 * 4 + 0] );
		outT.Set( mat[0 * 4 + 1], mat[1 * 4 + 1], mat[2 * 4 + 1], mat[3 * 4 + 1] );
		if( outS[3] < -40.0f || outS[3] > 40.0f )
		{
			outS[3] -= idMath::Ftoi( outS[3] );
		}
		if( outT[3] < -40.0f || outT[3] > 40.0f )
		{
			outT[3] -= idMath::Ftoi( outT[3] );
		}
	}
	else
	{
		outS.Set( 1.0f, 0.0f, 0.0f, 0.0f );
		outT.Set( 0.0f, 1.0f, 0.0f, 0.0f );
	}
}

static idScreenRect s_refractCaptureRect;
static bool s_refractCaptureRectValid = false;
static float s_glassSavedLightFroxelParms[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

void idRenderBackend::RestoreGlassSavedViewParms()
{
	if( !glassSavedViewParmsValid )
	{
		return;
	}
	// A-m7: RENDERPARM_PROJMATRIX_W and RENDERPARM_PSX_DISTORTIONS are no longer clobbered by glass draws;
	// restore only the free Set-9 lanes borrowed by SetupGlassPbrViewParms.
	renderProgManager.SetUniformValue( RENDERPARM_LIGHTFROXEL_PARMS, s_glassSavedLightFroxelParms );
	SetFragmentParm( RENDERPARM_SHADING, glassSavedShading );
	SetFragmentParm( RENDERPARM_SHADING_TUNE, glassSavedShadingTune );
	glassSavedViewParmsValid = false;
}

void idRenderBackend::SetupGlassPbrViewParms( const viewDef_t* viewDef, const idVec2& frostMinUV, const idVec2& frostMaxUV, const idVec2& frostMip0InvSize, const idVec2& frostUvScale,
		bool& outListsActive, bool& outSsrActive, bool& outProbesActive )
{
	if( !glassSavedViewParmsValid )
	{
		memcpy( s_glassSavedLightFroxelParms, renderProgManager.GetUniformValue( RENDERPARM_LIGHTFROXEL_PARMS ), sizeof( s_glassSavedLightFroxelParms ) );
		memcpy( glassSavedShading, renderProgManager.GetUniformValue( RENDERPARM_SHADING ), sizeof( glassSavedShading ) );
		memcpy( glassSavedShadingTune, renderProgManager.GetUniformValue( RENDERPARM_SHADING_TUNE ), sizeof( glassSavedShadingTune ) );
		glassSavedViewParmsValid = true;
	}

	const bool isCaptureView = ( ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
							   || R_ProbeCaptureView( viewDef )
							   || R_LightGridCaptureView( viewDef );

	int sceneW = Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
	int sceneH = Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );
	if( refractSceneTex != nullptr )
	{
		const nvrhi::TextureDesc& sceneDesc = refractSceneTex->getDesc();
		sceneW = ( int )Max( 1u, sceneDesc.width );
		sceneH = ( int )Max( 1u, sceneDesc.height );
	}
	else if( globalImages->hierarchicalZbufferImage != NULL && globalImages->hierarchicalZbufferImage->IsLoaded() && globalImages->hierarchicalZbufferImage->GetTextureHandle() != nullptr )
	{
		const nvrhi::TextureDesc& hiZDesc = globalImages->hierarchicalZbufferImage->GetTextureHandle()->getDesc();
		sceneW = ( int )Max( 1u, hiZDesc.width );
		sceneH = ( int )Max( 1u, hiZDesc.height );
	}

	const float invSceneW = 1.0f / ( float )sceneW;
	const float invSceneH = 1.0f / ( float )sceneH;
	const int vpX = viewDef->viewport.x1;
	const int vpY = viewDef->viewport.y1;
	const int vpW = Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
	const int vpH = Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );

	const int capX1 = ( s_refractCaptureRectValid && !s_refractCaptureRect.IsEmpty() ) ? Max( vpX, ( int )s_refractCaptureRect.x1 ) : vpX;
	const int capY1 = ( s_refractCaptureRectValid && !s_refractCaptureRect.IsEmpty() ) ? Max( vpY, ( int )s_refractCaptureRect.y1 ) : vpY;
	const int capX2 = ( s_refractCaptureRectValid && !s_refractCaptureRect.IsEmpty() ) ? Min( vpX + vpW - 1, ( int )s_refractCaptureRect.x2 ) : ( vpX + vpW - 1 );
	const int capY2 = ( s_refractCaptureRectValid && !s_refractCaptureRect.IsEmpty() ) ? Min( vpY + vpH - 1, ( int )s_refractCaptureRect.y2 ) : ( vpY + vpH - 1 );

	const float sceneMinU = ( ( float )capX1 + 0.5f ) * invSceneW;
	const float sceneMinV = ( ( float )capY1 + 0.5f ) * invSceneH;
	const float sceneMaxU = Max( sceneMinU, ( ( float )( capX2 + 1 ) - 0.5f ) * invSceneW );
	const float sceneMaxV = Max( sceneMinV, ( ( float )( capY2 + 1 ) - 0.5f ) * invSceneH );

	const idVec3 relEye = R_RelativeEye( viewDef );
	const idVec4 globalEyeParm( relEye.x, relEye.y, relEye.z, 1.0f );
	SetVertexParm( RENDERPARM_GLOBALEYEPOS, globalEyeParm.ToFloatPtr() );

	const float windowCoordParm[4] = { 1.0f / ( float )vpW, 1.0f / ( float )vpH, ( float )vpW, ( float )vpH };
	SetFragmentParm( RENDERPARM_WINDOWCOORD, windowCoordParm );

	const idMat3& axis = viewDef->renderView.viewaxis;
	const idVec3 camRight = -axis[1];
	const idVec3 camUp = axis[2];
	const idVec3 camFwd = axis[0];
	const float projX = viewDef->projectionMatrix[0 * 4 + 0];
	const float projY = viewDef->projectionMatrix[1 * 4 + 1];
	const float projZOffset = viewDef->projectionMatrix[2 * 4 + 2];
	const float projZScale = viewDef->projectionMatrix[3 * 4 + 2];

	const idVec4 layerBBumpS( camRight.x, camRight.y, camRight.z, projX );
	const idVec4 layerBBumpT( camUp.x, camUp.y, camUp.z, projY );
	const idVec4 layerBDiffS( camFwd.x, camFwd.y, camFwd.z, projZScale );
	const idVec4 layerBDiffT( ( float )vpX, ( float )vpY, invSceneW, invSceneH );
	SetFragmentParm( RENDERPARM_LAYERB_BUMPMATRIX_S, layerBBumpS.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_LAYERB_BUMPMATRIX_T, layerBBumpT.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMATRIX_S, layerBDiffS.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMATRIX_T, layerBDiffT.ToFloatPtr() );

	const idVec4 sceneBoundsUV( sceneMinU, sceneMinV, sceneMaxU, sceneMaxV );
	const idVec4 frostMinMaxUV( frostMinUV.x, frostMinUV.y, frostMaxUV.x, frostMaxUV.y );
	const idVec4 specGParms( frostUvScale.x, frostUvScale.y, projZOffset, Max( 0.0f, r_glassVolumeStrength.GetFloat() ) );
	// A-m7: pack glass optics parms in RENDERPARM_LIGHTFROXEL_PARMS (unused by glass_pbr) instead of clobbering RENDERPARM_PROJMATRIX_W.
	const idVec4 glassOpticsParms( frostMip0InvSize.x, frostMip0InvSize.y, Max( 0.0f, r_glassWaveAmp.GetFloat() ), Max( 0.0f, r_glassEnvContrast.GetFloat() ) );
	SetFragmentParm( RENDERPARM_CASCADEDISTANCES, sceneBoundsUV.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_DIFFUSE_SLOT_PARMS, frostMinMaxUV.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_SPEC_G_PARMS, specGParms.ToFloatPtr() );
	renderProgManager.SetUniformValue( RENDERPARM_LIGHTFROXEL_PARMS, glassOpticsParms.ToFloatPtr() );

	const idVec4 avboitParm = ( avboitDistortionValid && avboitPass != NULL && avboitPass->HasAlphaThisView() ) ? avboitDistortionParms : vec4_zero;
	SetFragmentParm( RENDERPARM_LAYERB_SPECULARMODIFIER, avboitParm.ToFloatPtr() );

	// Probe parallax uniforms (WOBBLESKY_X/Y/Z match forward.ps.hlsl: mins, maxs, center)
	outProbesActive = !isCaptureView && !viewDef->probeBoundsRel.IsCleared() && viewDef->radianceImages[0] != NULL;
	const idVec4 probeMins( viewDef->probeBoundsRel[0][0], viewDef->probeBoundsRel[0][1], viewDef->probeBoundsRel[0][2], outProbesActive ? 1.0f : 0.0f );
	const idVec4 probeMaxs( viewDef->probeBoundsRel[1][0], viewDef->probeBoundsRel[1][1], viewDef->probeBoundsRel[1][2], 0.0f );
	const idVec3 center = viewDef->probeBoundsRel.GetCenter();
	const idVec4 probeCenter( center.x, center.y, center.z, 0.0f );
	SetVertexParm( RENDERPARM_WOBBLESKY_X, probeMins.ToFloatPtr() );
	SetVertexParm( RENDERPARM_WOBBLESKY_Y, probeMaxs.ToFloatPtr() );
	SetVertexParm( RENDERPARM_WOBBLESKY_Z, probeCenter.ToFloatPtr() );
	if( outProbesActive )
	{
		SetVertexParm( RENDERPARM_TEXGEN_0_S, viewDef->probePositionsRel[0].ToFloatPtr() );
		SetVertexParm( RENDERPARM_TEXGEN_0_T, viewDef->probePositionsRel[1].ToFloatPtr() );
		SetVertexParm( RENDERPARM_TEXGEN_0_Q, viewDef->probePositionsRel[2].ToFloatPtr() );
	}
	else
	{
		SetVertexParm( RENDERPARM_TEXGEN_0_S, vec4_zero.ToFloatPtr() );
		SetVertexParm( RENDERPARM_TEXGEN_0_T, vec4_zero.ToFloatPtr() );
		SetVertexParm( RENDERPARM_TEXGEN_0_Q, vec4_zero.ToFloatPtr() );
	}
	renderProgManager.SetUniformValue( RENDERPARM_LOCALLIGHTORIGIN, viewDef->radianceImageBlends.ToFloatPtr() );
	SetVertexParms( RENDERPARM_SH_IRRADIANCE_0, viewDef->shIrradiance[0].ToFloatPtr(), 9 );

	// Inline SSR reprojection matrix + chain viewport parms
	// A-m7: store clipForSsr[3] in RENDERPARM_SHADING (unused by glass_pbr) instead of clobbering RENDERPARM_PSX_DISTORTIONS.
	outSsrActive = false;
	idVec4 ssrChainParms = vec4_zero;
	extern idCVar r_ssr;
	if( !isCaptureView && r_useSSR.GetBool() && r_ssr.GetBool() && ssrPass != NULL && ssrPass->GetColor() != NULL
			&& globalImages->hierarchicalZbufferImage != NULL && globalImages->hierarchicalZbufferImage->IsLoaded()
			&& globalImages->hierarchicalZbufferImage->GetTextureHandle() != nullptr )
	{
		const nvrhi::TextureDesc& hiZDesc = globalImages->hierarchicalZbufferImage->GetTextureHandle()->getDesc();
		const bool ssrCurrent = ssrColorCapturedPreTrans && ssrPass->ColorValidForCurrent( ssrFrameIndex, hiZDesc.width, hiZDesc.height );
		const bool ssrHistory = !ssrCurrent && ssrPass->ColorValidFor( ssrFrameIndex, hiZDesc.width, hiZDesc.height );
		if( ssrCurrent || ssrHistory )
		{
			outSsrActive = true;
			idRenderMatrix clipForSsr;
			if( ssrCurrent )
			{
				clipForSsr = viewDef->worldSpace.mvp;
			}
			else
			{
				const int historyIndex = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
				const idVec3d d = viewDef->renderOrigin - prevRenderOrigin[historyIndex];
				idRenderMatrix translation;
				translation.Identity();
				translation[0][3] = float( d.x );
				translation[1][3] = float( d.y );
				translation[2][3] = float( d.z );
				idRenderMatrix::Multiply( prevMVP[historyIndex], translation, clipForSsr );
			}
			renderProgManager.SetUniformValue( RENDERPARM_GLOBALLIGHTORIGIN, clipForSsr[0] );
			renderProgManager.SetUniformValue( RENDERPARM_JITTERTEXSCALE, clipForSsr[1] );
			renderProgManager.SetUniformValue( RENDERPARM_JITTERTEXOFFSET, clipForSsr[2] );
			renderProgManager.SetUniformValue( RENDERPARM_SHADING, clipForSsr[3] );

			const int* chainView = ssrPass->GetColorViewport();
			const nvrhi::TextureDesc& chainDesc = ssrPass->GetColor()->getDesc();
			ssrChainParms.Set( ( float )chainView[2], ( float )chainView[3], 1.0f / ( 2.0f * ( float )Max( 1u, chainDesc.width ) ), 1.0f / ( 2.0f * ( float )Max( 1u, chainDesc.height ) ) );
		}
	}
	if( !outSsrActive )
	{
		renderProgManager.SetUniformValue( RENDERPARM_GLOBALLIGHTORIGIN, vec4_zero.ToFloatPtr() );
		renderProgManager.SetUniformValue( RENDERPARM_JITTERTEXSCALE, vec4_zero.ToFloatPtr() );
		renderProgManager.SetUniformValue( RENDERPARM_JITTERTEXOFFSET, vec4_zero.ToFloatPtr() );
		renderProgManager.SetUniformValue( RENDERPARM_SHADING, vec4_zero.ToFloatPtr() );
	}
	SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMODIFIER, ssrChainParms.ToFloatPtr() );

	// Forward+ clustered light lists & shadow parms
	const lightListView_t* llv = viewDef->lightListView;
	outListsActive = viewDef->listsBuilt && llv != NULL && llv->tables.numRecords > 0 && !isCaptureView && !r_skipInteractions.GetBool();
	if( outListsActive )
	{
		float zbinParms[4];
		float zbinScale[4];
		R_LightListViewParms( llv, zbinParms, zbinScale );
		renderProgManager.SetUniformValue( RENDERPARM_ZBINPARMS, zbinParms );
		renderProgManager.SetUniformValue( RENDERPARM_ZBINSCALE, zbinScale );

		const bool addNoLight = ( llv->twin && !lightDiffPassA ) || r_skipInteractions.GetBool();
		const float forwardView[4] = { ( float )vpX, ( float )vpY, 1.0f / Max( llv->lightScale, 0.001f ), addNoLight ? 1.0f : 0.0f };
		renderProgManager.SetUniformValue( RENDERPARM_FORWARDVIEW, forwardView );

		float sunFade = 0.0f;
		int sunHalvings = 0;
		for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
		{
			if( vLight->recordNumber == 0 )
			{
				sunFade = vLight->shadowFadeOut;
				sunHalvings = vLight->parallel ? vLight->shadowSoftHalvings : 0;
				break;
			}
		}
		const float sunRows = ( llv->tables.numRecords > 0 ) ? ( float )llv->rowsOfRecord[0] : 0.0f;
		const float shadowBias[4] = { R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), sunHalvings ), r_shadowMapRegularDepthBiasScale.GetFloat(), sunRows, sunFade };
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWBIAS, shadowBias );

		const float shadowFilter[4] =
		{
			( float )r_shadowMapSamples.GetInteger(),
			( 1.0f / r_shadowMapAtlasSize.GetInteger() ) * r_shadowMapJitterScale.GetFloat(),
			1.0f / globalImages->blueNoiseImage256->GetUploadWidth(),
			R_ShadowFilterRotates( viewDef ) ? ( float )( tr.frameCount % 64 ) : 0.0f
		};
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWFILTER, shadowFilter );

		const int atlasSz = r_shadowMapAtlasSize.GetInteger();
		nvrhi::ITexture* cacheTex = R_ShadowCacheAtlasTexture();
		const int cacheSz = ( cacheTex != NULL && cacheTex->getDesc().width > 0 ) ? ( int )cacheTex->getDesc().width : atlasSz;
		const float invAtlas = 1.0f / ( float )atlasSz;
		const float invCache = 1.0f / ( float )cacheSz;
		const bool tileClamp = r_shadowTileClamp.GetBool();
		const float recordCounts[4] =
		{
			( float )atlasSz * invCache,
			tileClamp ? ( 0.55f * invAtlas ) : 0.0f,
			tileClamp ? ( 0.55f * invCache ) : 0.0f,
			tileClamp ? 1.0f : 0.0f
		};
		renderProgManager.SetUniformValue( RENDERPARM_RECORDCOUNTS, recordCounts );
	}
	else
	{
		const float zbinZero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		renderProgManager.SetUniformValue( RENDERPARM_ZBINPARMS, zbinZero );
		renderProgManager.SetUniformValue( RENDERPARM_ZBINSCALE, zbinZero );
		const float lightScale = R_LightScaleForView( viewDef );
		const float forwardView[4] = { ( float )vpX, ( float )vpY, 1.0f / Max( lightScale, 0.001f ), 1.0f };
		renderProgManager.SetUniformValue( RENDERPARM_FORWARDVIEW, forwardView );
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWBIAS, zbinZero );
		renderProgManager.SetUniformValue( RENDERPARM_SHADOWFILTER, zbinZero );
		renderProgManager.SetUniformValue( RENDERPARM_RECORDCOUNTS, zbinZero );
	}

	// A-P4: pass frame index (0..63) in rpShadingTune.z for TAA-animated IGN jitter.
	const idVec4 shadingTune( 0.0f, 0.0f, ( float )( tr.frameCount & 63 ), r_specularAA.GetBool() ? ( 0.15915494f * idMath::ClampFloat( 0.25f, 2.0f, r_specularAAStrength.GetFloat() ) ) : 0.0f );
	renderProgManager.SetUniformValue( RENDERPARM_SHADING_TUNE, shadingTune.ToFloatPtr() );

	// Bind Set 2 textures with non-null, type-safe fallbacks (guarantee default cubes are loaded so TextureCube slots never get 2D images)
	idImage* fallback2D = globalImages->whiteImage;
	if( globalImages->defaultUACRadianceCube != NULL && !globalImages->defaultUACRadianceCube->IsLoaded() && !globalImages->defaultUACRadianceCube->IsDefaulted() )
	{
		globalImages->defaultUACRadianceCube->ActuallyLoadImage( true, commandList );
		ResetGraphicsStateCache();
	}
	if( globalImages->defaultUACIrradianceCube != NULL && !globalImages->defaultUACIrradianceCube->IsLoaded() && !globalImages->defaultUACIrradianceCube->IsDefaulted() )
	{
		globalImages->defaultUACIrradianceCube->ActuallyLoadImage( true, commandList );
		ResetGraphicsStateCache();
	}
	idImage* fallbackCube = globalImages->defaultUACRadianceCube;
	idImage* irrCube = ( viewDef->irradianceImage != NULL && viewDef->irradianceImage->IsLoaded() && !viewDef->irradianceImage->IsDefaulted() && viewDef->irradianceImage->GetCubeFiles() != CF_2D )
					   ? viewDef->irradianceImage
					   : globalImages->defaultUACIrradianceCube;

	GL_SelectTexture( INTERACTION_TEXUNIT_FALLOFF );
	( ( globalImages->brdfLutImage != NULL && globalImages->brdfLutImage->IsLoaded() ) ? globalImages->brdfLutImage : fallback2D )->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_PROJECTION );
	fallback2D->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_SHADOWMAPS );
	( ( globalImages->shadowAtlasImage != NULL && globalImages->shadowAtlasImage->IsLoaded() ) ? globalImages->shadowAtlasImage : fallback2D )->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_JITTER );
	( ( globalImages->blueNoiseImage256 != NULL && globalImages->blueNoiseImage256->IsLoaded() ) ? globalImages->blueNoiseImage256 : fallback2D )->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_AMBIENT_CUBE1 );
	irrCube->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR_CUBE1 );
	( ( viewDef->radianceImages[0] != NULL && viewDef->radianceImages[0]->IsLoaded() && !viewDef->radianceImages[0]->IsDefaulted() ) ? viewDef->radianceImages[0] : fallbackCube )->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR_CUBE2 );
	( ( viewDef->radianceImages[1] != NULL && viewDef->radianceImages[1]->IsLoaded() && !viewDef->radianceImages[1]->IsDefaulted() ) ? viewDef->radianceImages[1] : fallbackCube )->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR_CUBE3 );
	( ( viewDef->radianceImages[2] != NULL && viewDef->radianceImages[2]->IsLoaded() && !viewDef->radianceImages[2]->IsDefaulted() ) ? viewDef->radianceImages[2] : fallbackCube )->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_DEPTH_CUBE );
	( ( viewDef->depthImage != NULL && viewDef->depthImage->IsLoaded() && !viewDef->depthImage->IsDefaulted() ) ? viewDef->depthImage : fallbackCube )->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_DEPTH_CUBE2 );
	( ( viewDef->probeDepthImages[0] != NULL && viewDef->probeDepthImages[0]->IsLoaded() && !viewDef->probeDepthImages[0]->IsDefaulted() ) ? viewDef->probeDepthImages[0] : fallbackCube )->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_DEPTH_CUBE3 );
	( ( viewDef->probeDepthImages[1] != NULL && viewDef->probeDepthImages[1]->IsLoaded() && !viewDef->probeDepthImages[1]->IsDefaulted() ) ? viewDef->probeDepthImages[1] : fallbackCube )->Bind();
}

void idRenderBackend::DrawGlassPbrSurface( const drawSurf_t* surf, const int stereoEye, bool noSceneCopy,
		bool listsActive, bool ssrActive, bool probesActive )
{
	if( surf == NULL || surf->material == NULL )
	{
		return;
	}
	const idMaterial* shader = surf->material;
	const glassPbrParms_t& gp = shader->GetGlassPbrParms();
	const float* regs = surf->shaderRegisters;
	if( regs == NULL )
	{
		return;
	}

	renderLog.OpenBlock( shader->GetName(), colorCyan );

	if( surf->space != currentSpace )
	{
		currentSpace = surf->space;
		RB_SetMVP( currentSpace->mvp );

		const idVec4 localViewOrigin( currentSpace->localViewOrigin.x, currentSpace->localViewOrigin.y, currentSpace->localViewOrigin.z, 1.0f );
		SetVertexParm( RENDERPARM_LOCALVIEWORIGIN, localViewOrigin.ToFloatPtr() );

		float modelMatrixTranspose[16];
		R_MatrixTranspose( currentSpace->modelMatrixRel, modelMatrixTranspose );
		SetVertexParms( RENDERPARM_MODELMATRIX_X, modelMatrixTranspose, 4 );

		float modelViewMatrixTranspose[16];
		R_MatrixTranspose( currentSpace->modelViewMatrix, modelViewMatrixTranspose );
		SetVertexParms( RENDERPARM_MODELVIEWMATRIX_X, modelViewMatrixTranspose, 4 );
	}

	if( !currentScissor.Equals( surf->scissorRect ) && r_useScissor.GetBool() )
	{
		GL_Scissor( viewDef->viewport.x1 + surf->scissorRect.x1,
					viewDef->viewport.y2 - surf->scissorRect.y2,
					surf->scissorRect.x2 + 1 - surf->scissorRect.x1,
					surf->scissorRect.y2 + 1 - surf->scissorRect.y1 );
		currentScissor = surf->scissorRect;
	}

	const shaderStage_t* primaryStage = ( gp.primaryStage >= 0 && gp.primaryStage < shader->GetNumStages() ) ? shader->GetStage( gp.primaryStage ) : NULL;
	const shaderStage_t* normalStage = ( gp.normalStageIndex >= 0 && gp.normalStageIndex < shader->GetNumStages() ) ? shader->GetStage( gp.normalStageIndex ) : primaryStage;
	const shaderStage_t* maskStage = ( gp.maskStageIndex >= 0 && gp.maskStageIndex < shader->GetNumStages() ) ? shader->GetStage( gp.maskStageIndex ) : NULL;
	const shaderStage_t* dirtStage = ( gp.dirtStageIndex >= 0 && gp.dirtStageIndex < shader->GetNumStages() ) ? shader->GetStage( gp.dirtStageIndex ) : NULL;
	const shaderStage_t* tintStage = ( gp.tintStageIndex >= 0 && gp.tintStageIndex < shader->GetNumStages() ) ? shader->GetStage( gp.tintStageIndex ) : NULL;

	idVec4 bumpS, bumpT, maskS, maskT, dirtS, dirtT;
	RB_GlassGetStageMatrix( regs, normalStage, bumpS, bumpT );
	if( primaryStage != NULL && primaryStage->newStage != NULL && primaryStage->newStage->numVertexParms >= 4 && regs != NULL )
	{
		const int numRegs = shader->GetNumRegisters();
		const int scrollUReg = primaryStage->newStage->vertexParms[3][0];
		const int scrollVReg = primaryStage->newStage->vertexParms[3][1];
		if( scrollUReg >= 0 && scrollUReg < numRegs )
		{
			bumpS.w += regs[scrollUReg];
			if( idMath::Fabs( bumpS.w ) > 40.0f )
			{
				bumpS.w -= floorf( bumpS.w );
			}
		}
		if( scrollVReg >= 0 && scrollVReg < numRegs )
		{
			bumpT.w += regs[scrollVReg];
			if( idMath::Fabs( bumpT.w ) > 40.0f )
			{
				bumpT.w -= floorf( bumpT.w );
			}
		}
	}
	RB_GlassGetStageMatrix( regs, maskStage, maskS, maskT );
	RB_GlassGetStageMatrix( regs, dirtStage, dirtS, dirtT );
	SetVertexParm( RENDERPARM_BUMPMATRIX_S, bumpS.ToFloatPtr() );
	SetVertexParm( RENDERPARM_BUMPMATRIX_T, bumpT.ToFloatPtr() );
	SetVertexParm( RENDERPARM_SPECULARMATRIX_S, maskS.ToFloatPtr() );
	SetVertexParm( RENDERPARM_SPECULARMATRIX_T, maskT.ToFloatPtr() );
	SetVertexParm( RENDERPARM_DIFFUSEMATRIX_S, dirtS.ToFloatPtr() );
	SetVertexParm( RENDERPARM_DIFFUSEMATRIX_T, dirtT.ToFloatPtr() );

	const stageVertexColor_t vtxColorMode = ( gp.useVertexColor && tintStage != NULL ) ? tintStage->vertexColor : SVC_IGNORE;
	RB_SetVertexColorParms( vtxColorMode );

	idVec4 entTint( 1.0f, 1.0f, 1.0f, gp.slabThickness );
	if( tintStage != NULL )
	{
		entTint[0] = Max( 0.0f, regs[tintStage->color.registers[0]] );
		entTint[1] = Max( 0.0f, regs[tintStage->color.registers[1]] );
		entTint[2] = Max( 0.0f, regs[tintStage->color.registers[2]] );
	}
	SetFragmentParm( RENDERPARM_DIFFUSEMODIFIER, entTint.ToFloatPtr() );

	const idVec4 specParms( gp.ior, gp.dispersion * Max( 0.0f, r_refractDispersion.GetFloat() ), gp.normalScale, gp.baseRoughness );
	SetFragmentParm( RENDERPARM_SPECULARMODIFIER, specParms.ToFloatPtr() );

	const float refractThick = gp.hasRefractStage ? ( gp.refractThickness * Max( 0.0f, r_glassRefractScale.GetFloat() ) ) : 0.0f;
	const idVec4 ambParms( Max( 0.0f, r_glassEnvBoost.GetFloat() ), Max( 0.0f, r_glassSpecBoost.GetFloat() ), Max( 0.0f, r_glassDustStrength.GetFloat() ), refractThick );
	SetFragmentParm( RENDERPARM_AMBIENT_COLOR, ambParms.ToFloatPtr() );

	// Lazy-load and bind Set 1 glass textures (0, 1, 2, 16, 17)
	auto ResolveGlassImg = [&]( idImage* img, idImage* fallback ) -> idImage*
	{
		if( img != NULL && !img->IsLoaded() && !img->IsDefaulted() )
		{
			img->ActuallyLoadImage( true, commandList );
			ResetGraphicsStateCache();
		}
		if( img == NULL || img->IsDefaulted() || img->GetTextureHandle() == nullptr )
		{
			return fallback;
		}
		return img;
	};

	if( globalImages->defaultUACRadianceCube != NULL && !globalImages->defaultUACRadianceCube->IsLoaded() && !globalImages->defaultUACRadianceCube->IsDefaulted() )
	{
		globalImages->defaultUACRadianceCube->ActuallyLoadImage( true, commandList );
		ResetGraphicsStateCache();
	}
	if( globalImages->defaultUACIrradianceCube != NULL && !globalImages->defaultUACIrradianceCube->IsLoaded() && !globalImages->defaultUACIrradianceCube->IsDefaulted() )
	{
		globalImages->defaultUACIrradianceCube->ActuallyLoadImage( true, commandList );
		ResetGraphicsStateCache();
	}
	// A-m5: guarantee a valid TextureCube fallback and defensive null checks before Bind().
	idImage* fallbackCube = ( globalImages->defaultUACRadianceCube != NULL && globalImages->defaultUACRadianceCube->IsLoaded() && globalImages->defaultUACRadianceCube->GetCubeFiles() != CF_2D )
							? globalImages->defaultUACRadianceCube
							: ( ( globalImages->defaultUACIrradianceCube != NULL && globalImages->defaultUACIrradianceCube->IsLoaded() && globalImages->defaultUACIrradianceCube->GetCubeFiles() != CF_2D )
								? globalImages->defaultUACIrradianceCube
								: ( ( viewDef->radianceImages[0] != NULL && viewDef->radianceImages[0]->IsLoaded() && viewDef->radianceImages[0]->GetCubeFiles() != CF_2D )
									? viewDef->radianceImages[0]
									: viewDef->irradianceImage ) );
	idImage* normImg = ResolveGlassImg( gp.normalImage, globalImages->flatNormalMap );
	idImage* maskImg = ResolveGlassImg( gp.maskImage, globalImages->blackImage );
	idImage* dirtImg = ResolveGlassImg( gp.dirtImage, globalImages->whiteImage );
	idImage* vtxImg  = ResolveGlassImg( gp.vertexMaskImage, globalImages->whiteImage );
	idImage* cubeImg = gp.useCustomCube ? ResolveGlassImg( gp.customCubeImage, fallbackCube ) : fallbackCube;
	if( cubeImg == NULL || cubeImg->GetCubeFiles() == CF_2D )
	{
		cubeImg = fallbackCube;
	}

	const bool hasMaskImg = ( gp.maskImage != NULL && maskImg != globalImages->blackImage );
	const bool hasVtxImg = ( gp.vertexMaskImage != NULL && vtxImg != globalImages->whiteImage );
	const bool hasFrost = ( !noSceneCopy && refractFrostTex != NULL );

	GL_SelectTexture( 0 );
	if( normImg != NULL )
	{
		normImg->Bind();
	}
	GL_SelectTexture( 1 );
	if( maskImg != NULL )
	{
		maskImg->Bind();
	}
	GL_SelectTexture( 2 );
	if( dirtImg != NULL )
	{
		dirtImg->Bind();
	}
	GL_SelectTexture( INTERACTION_TEXUNIT_BUMP2 );
	if( vtxImg != NULL )
	{
		vtxImg->Bind();
	}
	GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR2 );
	if( cubeImg != NULL )
	{
		cubeImg->Bind();
	}

	const bool ssrAlreadyFogged = ssrActive && ( ssrPass == NULL || !ssrPass->ColorUnfogged() );
	const bool taaActiveForView = ( viewDef->viewEntitys != NULL )
								  && R_SupersampleViewTaa( viewDef )
								  && !viewDef->isSubview
								  && !( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE | RDF_PORTALSKY ) )
								  && R_SupersampleTaaFits( viewDef );
	const uint32 flagsMask = ( ( uint32 )gp.normalRegime & 3u )
							 | ( ( ( uint32 )gp.maskEncoding & 3u ) << 2u )
							 | ( ( ( uint32 )gp.dirtMode & 3u ) << 4u )
							 | ( ( gp.useCustomCube && cubeImg != fallbackCube ) ? ( 1u << 6u ) : 0u )
							 | ( hasFrost ? ( 1u << 7u ) : 0u )
							 | ( hasMaskImg ? ( 1u << 8u ) : 0u )
							 | ( hasVtxImg ? ( 1u << 9u ) : 0u )
							 | ( noSceneCopy ? ( 1u << 10u ) : 0u )
							 | ( ssrActive ? ( 1u << 11u ) : 0u )
							 | ( probesActive ? ( 1u << 12u ) : 0u )
							 | ( gp.useVertexColor ? ( 1u << 13u ) : 0u )
							 | ( hiZValidThisView ? ( 1u << 14u ) : 0u )
							 | ( ssrAlreadyFogged ? ( 1u << 15u ) : 0u )
							 | ( taaActiveForView ? ( 1u << 16u ) : 0u );
	const int dbgMode = idMath::ClampInt( 0, 5, r_glassDebug.GetInteger() );
	const float frostScale = Max( 0.0f, r_refractFrost.GetFloat() );
	const float ssrFogScale = r_ssrFogAttenuate.GetBool() ? 1.0f : 0.0f;
	idVec4 slotParms( ( float )flagsMask, ( float )dbgMode, frostScale, ssrFogScale );
	SetFragmentParm( RENDERPARM_SLOT_PARMS, slotParms.ToFloatPtr() );

	const lightListView_t* llv = viewDef->lightListView;
	if( listsActive && llv != NULL && llv->tables.numRecords > 0 )
	{
		float surfLights[4] =
		{
			( float )LL_POOL_ALL_ONES,
			( float )llv->tables.wordsPerSurf,
			( float )LLP_ZBIN_ALL,
			( float )( LLF_SHADOWED | LLF_EMITTER | LLF_PROJECTED | LLF_POINT | LLF_LIGHTFROXEL )
		};
		if( surf->lightList != NULL && surf->lightList->run != NULL && surf->lightList->count > 0 )
		{
			R_LightListDrawParms( *surf->lightList, surfLights );
		}
		renderProgManager.SetUniformValue( RENDERPARM_SURFLIGHTS, surfLights );
	}
	else
	{
		renderProgManager.SetUniformValue( RENDERPARM_SURFLIGHTS, vec4_zero.ToFloatPtr() );
	}

	const uint64 cullMode = R_GetSurfaceCullBits( surf, shader );
	const bool splitTwoSidedGlass = ( !noSceneCopy && cullMode == GLS_CULL_TWOSIDED );
	const uint64 firstCullBits = splitTwoSidedGlass ? GLS_CULL_BACKSIDED : cullMode;
	const uint64 blendBits = noSceneCopy ? ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_SRC_ALPHA ) : ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO );
	uint64 glassState = ( surf->extraGLState & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_DEPTHFUNC_BITS | GLS_CULL_MASK ) )
						| firstCullBits | blendBits | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK | GLS_ALPHAMASK;
	if( primaryStage != NULL && primaryStage->privatePolygonOffset )
	{
		GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * primaryStage->privatePolygonOffset );
		glassState |= GLS_POLYGON_OFFSET;
	}
	else if( shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
	{
		GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
		glassState |= GLS_POLYGON_OFFSET;
	}
	GL_State( glassState );

	renderProgManager.BindShader_GlassPbr( surf->jointCache != 0, froxelFogTranslucent && !surf->space->isGuiSurface );
	if( surf->jointCache && renderProgManager.ShaderHasOptionalSkinning() )
	{
		const idVec4 skinningParm( 1.0f );
		SetVertexParm( RENDERPARM_ENABLE_SKINNING, skinningParm.ToFloatPtr() );
	}
	DrawElementsWithCounters( surf );

	// A-M1: for scene-copy CT_TWO_SIDED glass (flat panes or 3D tubes/tanks), draw back faces first (ONE/ZERO)
	// and front faces second (ONE/ZERO) with full flagsMask. Flat twoSided panes render full refract/frost/SSR
	// from either room (0 fragments on the culled pass), and 3D glass tubes draw deterministically back-then-front
	// without index-order clobbering or inverted back-over-front specular.
	// Note: GL_State automatically sets GLS_MIRROR_VIEW when viewDef->isMirror, so GLS_CULL_FRONTSIDED/BACKSIDED flip cleanly in mirrors.
	if( splitTwoSidedGlass )
	{
		const uint64 frontGlassState = ( glassState & ~GLS_CULL_MASK ) | GLS_CULL_FRONTSIDED;
		GL_State( frontGlassState );
		DrawElementsWithCounters( surf );
	}
	if( surf->jointCache && renderProgManager.ShaderHasOptionalSkinning() )
	{
		const idVec4 skinningParm( 0.0f );
		SetVertexParm( RENDERPARM_ENABLE_SKINNING, skinningParm.ToFloatPtr() );
	}
	if( primaryStage != NULL && primaryStage->privatePolygonOffset )
	{
		GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
	}
	GL_SelectTexture( 0 );
	renderProgManager.Unbind();
	renderLog.CloseBlock();
}

static bool RB_RefractSurfaceHasPostStages( const drawSurf_t* surf )
{
	const idMaterial* shader = surf->material;
	const float* regs = surf->shaderRegisters;
	const int refractIdx = shader->GetRefractStageIndex();
	const bool useUnifiedGlass = R_SurfaceUsesGlassPbr( surf ) && shader->GetGlassPbrParms().hasRefractStage;
	const uint32 collapsedMask = useUnifiedGlass ? shader->GetGlassPbrParms().collapsedStageMask : 0u;
	const int numStages = shader->GetNumStages();
	for( int stage = 0; stage < numStages; stage++ )
	{
		if( stage == refractIdx )
		{
			continue;
		}
		const shaderStage_t* pStage = shader->GetStage( stage );
		if( pStage->lighting != SL_AMBIENT || regs[pStage->conditionRegister] == 0.0f )
		{
			continue;
		}
		if( useUnifiedGlass )
		{
			if( stage < 32 && ( collapsedMask & ( 1u << ( uint32 )stage ) ) != 0u )
			{
				continue;
			}
			return true;
		}
		else
		{
			if( pStage->newStage != NULL || ( stage < refractIdx && pStage->stencilStage != NULL ) )
			{
				return true;
			}
		}
	}
	return false;
}

bool idRenderBackend::DrawRefractPass( const drawSurf_t* const* drawSurfs, int numDrawSurfs, const int stereoEye,
									   const idVec2& frostMinUV, const idVec2& frostMaxUV, const idVec2& frostMip0InvSize, const idVec2& frostUvScale )
{
	if( drawSurfs == NULL || numDrawSurfs <= 0 || refractSceneTex == NULL )
	{
		return false;
	}
	if( globalImages->hierarchicalZbufferImage == NULL || !globalImages->hierarchicalZbufferImage->IsLoaded() )
	{
		return false;
	}

	const nvrhi::TextureDesc& sceneDesc = refractSceneTex->getDesc();
	const float invSceneW = 1.0f / ( float )Max( 1u, sceneDesc.width );
	const float invSceneH = 1.0f / ( float )Max( 1u, sceneDesc.height );
	const int vpX = viewDef->viewport.x1;
	const int vpY = viewDef->viewport.y1;
	const int vpW = Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
	const int vpH = Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );

	const int capX1 = ( s_refractCaptureRectValid && !s_refractCaptureRect.IsEmpty() ) ? Max( vpX, ( int )s_refractCaptureRect.x1 ) : vpX;
	const int capY1 = ( s_refractCaptureRectValid && !s_refractCaptureRect.IsEmpty() ) ? Max( vpY, ( int )s_refractCaptureRect.y1 ) : vpY;
	const int capX2 = ( s_refractCaptureRectValid && !s_refractCaptureRect.IsEmpty() ) ? Min( vpX + vpW - 1, ( int )s_refractCaptureRect.x2 ) : ( vpX + vpW - 1 );
	const int capY2 = ( s_refractCaptureRectValid && !s_refractCaptureRect.IsEmpty() ) ? Min( vpY + vpH - 1, ( int )s_refractCaptureRect.y2 ) : ( vpY + vpH - 1 );

	const float sceneMinU = ( ( float )capX1 + 0.5f ) * invSceneW;
	const float sceneMinV = ( ( float )capY1 + 0.5f ) * invSceneH;
	const float sceneMaxU = Max( sceneMinU, ( ( float )( capX2 + 1 ) - 0.5f ) * invSceneW );
	const float sceneMaxV = Max( sceneMinV, ( ( float )( capY2 + 1 ) - 0.5f ) * invSceneH );

	const idVec3 relEye = R_RelativeEye( viewDef );
	const idVec4 globalEyeParm( relEye.x, relEye.y, relEye.z, 1.0f );
	SetVertexParm( RENDERPARM_GLOBALEYEPOS, globalEyeParm.ToFloatPtr() );

	const float windowCoordParm[4] = { 1.0f / ( float )vpW, 1.0f / ( float )vpH, ( float )vpW, ( float )vpH };
	SetFragmentParm( RENDERPARM_WINDOWCOORD, windowCoordParm );

	const idMat3& axis = viewDef->renderView.viewaxis;
	const idVec3 camRight = -axis[1];
	const idVec3 camUp = axis[2];
	const idVec3 camFwd = axis[0];
	const float projX = viewDef->projectionMatrix[0 * 4 + 0];
	const float projY = viewDef->projectionMatrix[1 * 4 + 1];
	const float projZOffset = viewDef->projectionMatrix[2 * 4 + 2];
	const float projZScale = viewDef->projectionMatrix[3 * 4 + 2];

	const idVec4 layerBBumpS( camRight.x, camRight.y, camRight.z, projX );
	const idVec4 layerBBumpT( camUp.x, camUp.y, camUp.z, projY );
	const idVec4 layerBDiffS( camFwd.x, camFwd.y, camFwd.z, projZScale );
	const idVec4 layerBDiffT( ( float )vpX, ( float )vpY, invSceneW, invSceneH );
	SetFragmentParm( RENDERPARM_LAYERB_BUMPMATRIX_S, layerBBumpS.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_LAYERB_BUMPMATRIX_T, layerBBumpT.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMATRIX_S, layerBDiffS.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMATRIX_T, layerBDiffT.ToFloatPtr() );

	const float timeSec = ( float )viewDef->renderView.time[0] * 0.001f;
	const idVec4 ambientScene( timeSec, sceneMinU, sceneMaxU, sceneMaxV );
	const idVec4 texGenFrost( frostMinUV.x, frostMinUV.y, frostMip0InvSize.x, frostMip0InvSize.y );
	const idVec4 texGenSceneV( sceneMinV, frostUvScale.x, frostUvScale.y, 0.0f );

	const float dispScale = Max( 0.0f, r_refractDispersion.GetFloat() );
	const float frostScale = Max( 0.0f, r_refractFrost.GetFloat() );
	const uint debugMode = ( uint )idMath::ClampInt( 0, 4, r_refractDebug.GetInteger() );
	const bool heroMirrorsOn = r_heroMirrors.GetBool();
	idImage* mirrorImg = globalImages->GetImage( "_mirrorRender0" );
	const bool heroMirrorReady = ( mirrorImg != NULL && mirrorImg->IsLoaded() );

	OPTICK_GPU_EVENT( "Render_RefractPass" );
	renderLog.OpenBlock( "Render_RefractPass", colorCyan );

	currentSpace = ( const viewEntity_t* )1;
	bool drewAny = false;
	bool glassViewParmsDirty = true;
	bool glassListsActive = false;
	bool glassSsrActive = false;
	bool glassProbesActive = false;
	bool refractParmsDirty = false;

	// R_SortDrawSurfs already orders drawSurfs[] by sort ascending and back-to-front (dist descending) within each sort band.
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = drawSurfs[i];
		if( !RB_IsActiveRefractSurface( viewDef, surf, stereoEye ) )
		{
			continue;
		}
		const idMaterial* shader = surf->material;
		const int refractIdx = shader->GetRefractStageIndex();
		const shaderStage_t* refractStage = shader->GetStage( refractIdx );
		const float* regs = surf->shaderRegisters;
		const newShaderStage_t* ns = refractStage->newStage;

		if( R_SurfaceUsesGlassPbr( surf ) && shader->GetGlassPbrParms().hasRefractStage )
		{
			if( glassViewParmsDirty )
			{
				SetupGlassPbrViewParms( viewDef, frostMinUV, frostMaxUV, frostMip0InvSize, frostUvScale, glassListsActive, glassSsrActive, glassProbesActive );
				glassViewParmsDirty = false;
			}
			DrawGlassPbrSurface( surf, stereoEye, false, glassListsActive, glassSsrActive, glassProbesActive );
			drewAny = true;
			refractParmsDirty = true;
			currentSpace = ( const viewEntity_t* )1;
			continue;
		}

		if( refractParmsDirty )
		{
			RestoreGlassSavedViewParms();
			SetFragmentParm( RENDERPARM_LAYERB_BUMPMATRIX_S, layerBBumpS.ToFloatPtr() );
			SetFragmentParm( RENDERPARM_LAYERB_BUMPMATRIX_T, layerBBumpT.ToFloatPtr() );
			SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMATRIX_S, layerBDiffS.ToFloatPtr() );
			SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMATRIX_T, layerBDiffT.ToFloatPtr() );
			refractParmsDirty = false;
		}

		renderLog.OpenBlock( shader->GetName(), colorCyan );

		if( surf->space != currentSpace )
		{
			currentSpace = surf->space;
			RB_SetMVP( currentSpace->mvp );

			const idVec4 localViewOrigin( currentSpace->localViewOrigin.x, currentSpace->localViewOrigin.y, currentSpace->localViewOrigin.z, 1.0f );
			SetVertexParm( RENDERPARM_LOCALVIEWORIGIN, localViewOrigin.ToFloatPtr() );

			float modelMatrixTranspose[16];
			R_MatrixTranspose( currentSpace->modelMatrixRel, modelMatrixTranspose );
			SetVertexParms( RENDERPARM_MODELMATRIX_X, modelMatrixTranspose, 4 );

			float modelViewMatrixTranspose[16];
			R_MatrixTranspose( currentSpace->modelViewMatrix, modelViewMatrixTranspose );
			SetVertexParms( RENDERPARM_MODELVIEWMATRIX_X, modelViewMatrixTranspose, 4 );
		}

		if( !currentScissor.Equals( surf->scissorRect ) && r_useScissor.GetBool() )
		{
			GL_Scissor( viewDef->viewport.x1 + surf->scissorRect.x1,
						viewDef->viewport.y2 - surf->scissorRect.y2,
						surf->scissorRect.x2 + 1 - surf->scissorRect.x1,
						surf->scissorRect.y2 + 1 - surf->scissorRect.y1 );
			currentScissor = surf->scissorRect;
		}

		float parms[4][4] =
		{
			{ 1.5f, 0.0f, 0.5f, 1.0f },
			{ 0.0f, 0.0f, 0.0f, 0.0f },
			{ 0.0f, 0.0f, 0.0f, 0.0f },
			{ 0.0f, 0.0f, 0.0f, 0.0f }
		};
		const int parmCount = Min( 4, ns->numVertexParms );
		for( int p = 0; p < parmCount; p++ )
		{
			for( int k = 0; k < 4; k++ )
			{
				const int reg = ns->vertexParms[p][k];
				if( reg >= 0 )
				{
					parms[p][k] = regs[reg];
				}
			}
		}

		parms[0][1] *= dispScale;
		parms[1][3] *= frostScale;
		if( !shader->IsRefractLiquid() && parms[2][0] <= 0.0f && parms[0][2] <= 0.0f )
		{
			parms[0][2] = 0.5f;
		}
		parms[3][3] = ( r_transmission.GetBool() && shader->GetTransClass() == TRANS_GLASS )
					  ? idMath::ClampFloat( 0.0f, 1.0f, shader->GetTransStrength() )
					  : 0.0f;

		SetFragmentParm( RENDERPARM_DIFFUSEMODIFIER, parms[0] );
		SetFragmentParm( RENDERPARM_SPECULARMODIFIER, parms[1] );
		SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMODIFIER, parms[2] );
		SetFragmentParm( RENDERPARM_LAYERB_SPECULARMODIFIER, parms[3] );

		const bool useMirror = heroMirrorsOn && ( ( surf->surfFlags & SURF_FLAG_REFRACT_MIRROR ) != 0 ) && heroMirrorReady;
		if( useMirror )
		{
			heroMirrorUsedThisFrame = true;
		}
		bool hasDstAlphaStage = false;
		bool hasPremultGlassSsr = false;
		if( debugMode == 0 )
		{
			for( int s = refractIdx + 1; s < shader->GetNumStages(); s++ )
			{
				const shaderStage_t* trailing = shader->GetStage( s );
				if( trailing->lighting != SL_AMBIENT || trailing->newStage != NULL || regs[trailing->conditionRegister] == 0.0f )
				{
					continue;
				}
				const uint64 srcBlend = trailing->drawStateBits & GLS_SRCBLEND_BITS;
				if( srcBlend == GLS_SRCBLEND_DST_ALPHA || srcBlend == GLS_SRCBLEND_ONE_MINUS_DST_ALPHA )
				{
					hasDstAlphaStage = true;
				}
				if( !useMirror && shader->IsGlassSsr()
						&& ( trailing->texture.texgen == TG_REFLECT_CUBE || trailing->texture.texgen == TG_REFLECT_CUBE2 )
						&& ( trailing->drawStateBits & GLS_DSTBLEND_BITS ) == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA )
				{
					hasPremultGlassSsr = true;
				}
			}
		}

		const bool hasFrost = ( refractFrostTex != NULL );
		const uint flagsMask = ( shader->IsRefractLiquid() ? 1u : 0u )
							   | ( hasFrost ? 2u : 0u )
							   | ( hasDstAlphaStage ? 4u : 0u )
							   | ( hasPremultGlassSsr ? 8u : 0u )
							   | ( debugMode << 4u );
		const idVec4 slotParms( ( float )flagsMask, projZOffset, frostMaxUV.x, frostMaxUV.y );
		SetFragmentParm( RENDERPARM_SLOT_PARMS, slotParms.ToFloatPtr() );

		// Bump texture UV matrix and vertex color modifiers
		idVec4 bumpS( 1.0f, 0.0f, 0.0f, 0.0f );
		idVec4 bumpT( 0.0f, 1.0f, 0.0f, 0.0f );
		const shaderStage_t* bumpStage = shader->GetBumpStage();
		const shaderStage_t* matStage = refractStage->texture.hasMatrix ? refractStage : bumpStage;
		if( matStage != NULL && matStage->texture.hasMatrix )
		{
			float mat[16];
			RB_GetShaderTextureMatrix( regs, &matStage->texture, mat );
			bumpS.Set( mat[0 * 4 + 0], mat[1 * 4 + 0], mat[2 * 4 + 0], mat[3 * 4 + 0] );
			bumpT.Set( mat[0 * 4 + 1], mat[1 * 4 + 1], mat[2 * 4 + 1], mat[3 * 4 + 1] );
		}
		SetVertexParm( RENDERPARM_BUMPMATRIX_S, bumpS.ToFloatPtr() );
		SetVertexParm( RENDERPARM_BUMPMATRIX_T, bumpT.ToFloatPtr() );
		RB_SetVertexColorParms( refractStage->vertexColor );

		// Bind normal map to unit 1 for BINDING_LAYOUT_REFRACT* t1
		idImage* bumpImg = ns->fragmentProgramImages[1];
		if( bumpImg == NULL && bumpStage != NULL )
		{
			bumpImg = bumpStage->texture.image;
		}
		if( bumpImg != NULL && !bumpImg->IsLoaded() && !bumpImg->IsDefaulted() )
		{
			bumpImg->ActuallyLoadImage( true, commandList );
			ResetGraphicsStateCache();
		}
		if( bumpImg == NULL || bumpImg->IsDefaulted() || bumpImg->GetTextureHandle() == NULL )
		{
			bumpImg = globalImages->flatNormalMap;
		}
		GL_SelectTexture( 1 );
		bumpImg->Bind();
		GL_SelectTexture( 4 );
		( ( useMirror && mirrorImg != NULL ) ? mirrorImg : globalImages->blackImage )->Bind();

		const uint64 cullMode = R_GetSurfaceCullBits( surf, shader );
		uint64 refractState = ( surf->extraGLState & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_DEPTHFUNC_BITS | GLS_CULL_MASK ) )
							  | cullMode | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK;
		if( refractStage->privatePolygonOffset )
		{
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * refractStage->privatePolygonOffset );
			refractState |= GLS_POLYGON_OFFSET;
		}
		else if( shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
		{
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
			refractState |= GLS_POLYGON_OFFSET;
		}
		GL_State( refractState );

		SetFragmentParm( RENDERPARM_AMBIENT_COLOR, ambientScene.ToFloatPtr() );
		SetFragmentParm( RENDERPARM_TEXGEN_0_S, texGenFrost.ToFloatPtr() );
		SetFragmentParm( RENDERPARM_TEXGEN_0_T, texGenSceneV.ToFloatPtr() );
		renderProgManager.BindShader_Refract( surf->jointCache != 0, useMirror, froxelFogTranslucent );
		if( surf->jointCache && renderProgManager.ShaderHasOptionalSkinning() )
		{
			const idVec4 skinningParm( 1.0f );
			SetVertexParm( RENDERPARM_ENABLE_SKINNING, skinningParm.ToFloatPtr() );
		}
		DrawElementsWithCounters( surf );
		drewAny = true;
		glassViewParmsDirty = true;
		if( surf->jointCache && renderProgManager.ShaderHasOptionalSkinning() )
		{
			const idVec4 skinningParm( 0.0f );
			SetVertexParm( RENDERPARM_ENABLE_SKINNING, skinningParm.ToFloatPtr() );
		}
		if( refractStage->privatePolygonOffset )
		{
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
		}
		GL_SelectTexture( 0 );
		renderProgManager.Unbind();

		// Draw trailing SL_AMBIENT stages (e.g. blend gl_dst_alpha, gl_one cube map) right away
		if( debugMode == 0 )
		{
			for( int s = refractIdx + 1; s < shader->GetNumStages(); s++ )
			{
				if( r_glassPbr.GetBool() && shader->IsGlassPbr() && s < 32 && ( shader->GetGlassPbrParms().collapsedStageMask & ( 1u << ( uint32 )s ) ) != 0u )
				{
					continue;
				}
				const shaderStage_t* pStage = shader->GetStage( s );
				if( pStage->lighting != SL_AMBIENT || pStage->newStage != NULL || regs[pStage->conditionRegister] == 0.0f )
				{
					continue;
				}
				if( ( pStage->texture.texgen == TG_REFLECT_CUBE2 || ( pStage->texture.texgen == TG_REFLECT_CUBE && shader->IsGlassSsr() ) )
						&& ( R_LightGridCaptureView( viewDef ) || R_ProbeCaptureView( viewDef ) ) )
				{
					continue;
				}
				uint64 stageGLState = ( surf->extraGLState & ~GLS_CULL_MASK ) | cullMode;
				if( ( stageGLState & GLS_OVERRIDE ) == 0 )
				{
					stageGLState |= pStage->drawStateBits;
				}
				if( shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
				{
					stageGLState |= GLS_POLYGON_OFFSET;
				}
				if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
				{
					continue;
				}
				idVec4 color( regs[pStage->color.registers[0]], regs[pStage->color.registers[1]],
							  regs[pStage->color.registers[2]], regs[pStage->color.registers[3]] );
				if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE )
						&& color[0] <= 0.0f && color[1] <= 0.0f && color[2] <= 0.0f )
				{
					continue;
				}
				if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA )
						&& color[3] <= 0.0f )
				{
					continue;
				}

				stageGLState = ( stageGLState & ~( GLS_DEPTHFUNC_BITS | GLS_DEPTHMASK ) ) | GLS_DEPTHFUNC_LESS | GLS_DEPTHMASK;

				const bool fogTexgen = pStage->texture.texgen == TG_EXPLICIT || pStage->texture.texgen == TG_SCREEN || pStage->texture.texgen == TG_SCREEN2;
				const int fogKind = ( froxelFogTranslucent && fogTexgen && !surf->space->isGuiSurface && !pStage->texture.cinematic )
									? FroxelFogBlendKind( stageGLState ) : -1;
				if( froxelFogTranslucent && froxelFogLightsTaken && fogKind < 0 )
				{
					pc.c_fogStagesUnfogged++;
				}

				if( ( pStage->texture.texgen == TG_SCREEN ) || ( pStage->texture.texgen == TG_SCREEN2 ) )
				{
					const bool portalSkyLinear = ( surf->material->GetSort() == SS_PORTAL_SKY ) && ( surf->material->Coverage() != MC_TRANSLUCENT );
					renderProgManager.BindShader_TextureTexGenVertexColor( portalSkyLinear, fogKind >= 0 );
				}
				else if( pStage->texture.cinematic )
				{
					renderProgManager.BindShader_Bink();
				}
				else if( surf->jointCache )
				{
					if( fogKind >= 0 )
					{
						renderProgManager.BindShader_TextureVertexColorSkinnedFog();
					}
					else
					{
						renderProgManager.BindShader_TextureVertexColorSkinned();
					}
				}
				else if( fogKind >= 0 )
				{
					renderProgManager.BindShader_TextureVertexColorFog();
				}
				else
				{
					renderProgManager.BindShader_TextureVertexColor();
				}

				GL_Color( color );
				RB_SetVertexColorParms( pStage->vertexColor );
				GL_SelectTexture( 0 );
				BindVariableStageImage( &pStage->texture, regs, commandList );
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * pStage->privatePolygonOffset );
					stageGLState |= GLS_POLYGON_OFFSET;
				}
				GL_State( stageGLState );
				PrepareStageTexturing( pStage, surf, fogKind );
				DrawElementsWithCounters( surf );
				FinishStageTexturing( pStage, surf );
				renderProgManager.Unbind();
				glassViewParmsDirty = true;
				if( pStage->privatePolygonOffset )
				{
					GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
				}
			}
		}

		renderLog.CloseBlock();
	}

	RestoreGlassSavedViewParms();
	GL_SelectTexture( 4 );
	globalImages->blackImage->Bind();
	GL_SelectTexture( 0 );
	GL_Color( 1.0f, 1.0f, 1.0f );
	GL_State( GLS_DEFAULT );
	renderLog.CloseBlock();
	return drewAny;
}

bool idRenderBackend::CurrentProgramIsBuiltInHeatHaze() const
{
	const int layout = renderProgManager.BindingLayoutType();
	if( layout != BINDING_LAYOUT_POST_PROCESS_INGAME && layout != BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED )
	{
		return false;
	}
	if( renderProgManager.currentIndex < 0 || renderProgManager.currentIndex >= renderProgManager.renderProgs.Num() )
	{
		return false;
	}
	const int fragIdx = renderProgManager.renderProgs[renderProgManager.currentIndex].fragmentShaderIndex;
	if( fragIdx < 0 || fragIdx >= renderProgManager.shaders.Num() )
	{
		return false;
	}
	const idStr& name = renderProgManager.shaders[fragIdx].name;
	return name.Icmp( "heathaze" ) == 0 || name.Icmp( "heatHazeWithMask" ) == 0 || name.Icmp( "heatHazeWithMaskAndVertex" ) == 0;
}

/*
=====================
idRenderBackend::DrawShaderPasses

Draw non-light dependent passes

If we are rendering Guis, the drawSurf_t::sort value is a depth offset that can
be multiplied by guiEye for polarity and screenSeparation for scale.
=====================
*/
int idRenderBackend::DrawShaderPasses( const drawSurf_t* const* const drawSurfs, const int numDrawSurfs,
									   const float guiStereoScreenOffset, const int stereoEye,
									   const drawShaderPassMode_t mode,
									   bool* drewAnyOut, bool* skippedRefractNeedsPostOut )
{
	if( drewAnyOut != NULL )
	{
		*drewAnyOut = false;
	}
	if( skippedRefractNeedsPostOut != NULL )
	{
		*skippedRefractNeedsPostOut = false;
	}

	// only obey skipAmbient if we are rendering a view
	if( viewDef->viewEntitys && r_skipAmbient.GetBool() )
	{
		return numDrawSurfs;
	}

	//OPTICK_EVENT( "Render_GenericShaderPasses" );

	renderLog.OpenBlock( "Render_GenericShaderPasses", colorBlue );
	if( viewDef->targetRender )
	{
		viewDef->targetRender->Bind();
	}

	GL_SelectTexture( 0 );

	currentSpace = ( const viewEntity_t* )1;	// using NULL makes /analyze think surf->space needs to be checked...
	float currentGuiStereoOffset = 0.0f;
	bool glowFramebufferBound = false;		// WP-J21: an emitting stage of this call bound _hdrGlow; _hdr is bound again at its end
	bool postSkinningParmDirty = false;
	bool glassViewParmsDirty = true;
	bool glassDirtyParms = false;			// A-P6: only restore glass-saved view parms on a glass->non-glass transition
	bool glassFallbackRenderCopied = false;	// A-M3: on-demand _currentRender copy for r_glassPbr 0 fallback without breaking SS_POST_PROCESS split
	bool glassListsActive = false;
	bool glassSsrActive = false;
	bool glassProbesActive = false;
	bool drewAny = false;
	bool skippedRefractNeedsPost = false;

	int i = 0;
	for( ; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = drawSurfs[i];
		const idMaterial* shader = surf->material;

		if( !shader->HasAmbient() )
		{
			continue;
		}

		if( shader->IsPortalSky() )
		{
			continue;
		}

		// some deforms may disable themselves by setting numIndexes = 0
		if( surf->numIndexes == 0 )
		{
			continue;
		}

		if( shader->SuppressInSubview() )
		{
			continue;
		}

		if( viewDef->isXraySubview && surf->space->entityDef )
		{
			if( surf->space->xrayIndex != 2 )	//puncho - E-R4-3 (L-D1): the view entity's copy, not the definition
			{
				continue;
			}
		}

		// X0 ( C8 ): stop at the first blended surface so that the caller can draw the fog apply and the lit
		// translucent light before it; the caller resumes from the returned index
		if( mode == DSP_PRE_FAR && shader->GetSort() >= SS_FAR )
		{
			break;
		}

		// we need to draw the post process shaders after we have drawn the fog lights
		if( shader->GetSort() >= SS_POST_PROCESS && !currentRenderCopied )
		{
			break;
		}

		// if we are rendering a 3D view and the surface's eye index doesn't match
		// the current view's eye index then we skip the surface
		// if the stereoEye value of a surface is 0 then we need to draw it for both eyes.
		const int shaderStereoEye = shader->GetStereoEye();
		const bool isEyeValid = stereoRender_swapEyes.GetBool() ? ( shaderStereoEye == stereoEye ) : ( shaderStereoEye != stereoEye );
		if( ( stereoEye != 0 ) && ( shaderStereoEye != 0 ) && ( isEyeValid ) )
		{
			continue;
		}

		const bool isActiveRefract = RB_IsActiveRefractSurface( viewDef, surf, stereoEye );
		if( mode == DSP_PRE_REFRACT )
		{
			if( isActiveRefract )
			{
				if( !skippedRefractNeedsPost && RB_RefractSurfaceHasPostStages( surf ) )
				{
					skippedRefractNeedsPost = true;
				}
				continue;
			}
		}
		else if( mode == DSP_REFRACT_REMAINDER )
		{
			if( !isActiveRefract )
			{
				continue;
			}
		}

		renderLog.OpenBlock( shader->GetName(), colorMdGrey );

		// determine the stereoDepth offset
		// guiStereoScreenOffset will always be zero for 3D views, so the !=
		// check will never force an update due to the current sort value.
		const float thisGuiStereoOffset = guiStereoScreenOffset * surf->sort;

		// change the matrix and other space related vars if needed
		if( surf->space != currentSpace || thisGuiStereoOffset != currentGuiStereoOffset )
		{
			currentSpace = surf->space;
			currentGuiStereoOffset = thisGuiStereoOffset;

			const viewEntity_t* space = currentSpace;

			if( guiStereoScreenOffset != 0.0f )
			{
				RB_SetMVPWithStereoOffset( space->mvp, currentGuiStereoOffset );
			}
			else
			{
				RB_SetMVP( space->mvp );
			}

			// set eye position in local space
			idVec4 localViewOrigin( 1.0f );
			localViewOrigin.ToVec3() = space->localViewOrigin;
			SetVertexParm( RENDERPARM_LOCALVIEWORIGIN, localViewOrigin.ToFloatPtr() );

			// set model Matrix
			float modelMatrixTranspose[16];
			R_MatrixTranspose( space->modelMatrixRel, modelMatrixTranspose );
			SetVertexParms( RENDERPARM_MODELMATRIX_X, modelMatrixTranspose, 4 );

			// Set ModelView Matrix
			float modelViewMatrixTranspose[16];
			R_MatrixTranspose( space->modelViewMatrix, modelViewMatrixTranspose );
			SetVertexParms( RENDERPARM_MODELVIEWMATRIX_X, modelViewMatrixTranspose, 4 );
		}

		// change the scissor if needed
		if( !currentScissor.Equals( surf->scissorRect ) && r_useScissor.GetBool() )
		{
			// RB: (0, 0) starts in the upper left corner compared to OpenGL!
			GL_Scissor( viewDef->viewport.x1 + surf->scissorRect.x1,
						viewDef->viewport.y2 - surf->scissorRect.y2,
						surf->scissorRect.x2 + 1 - surf->scissorRect.x1,
						surf->scissorRect.y2 + 1 - surf->scissorRect.y1 );

			currentScissor = surf->scissorRect;
		}

		// get the expressions for conditionals / color / texcoords
		const float*	regs = surf->shaderRegisters;

		// set face culling appropriately
		uint64 cullMode;
		if( surf->space->isGuiSurface )
		{
			cullMode = GLS_CULL_TWOSIDED;
		}
		else
		{
			switch( shader->GetCullType() )
			{
				case CT_TWO_SIDED:
					cullMode = GLS_CULL_TWOSIDED;
					break;

				case CT_BACK_SIDED:
					cullMode = GLS_CULL_BACKSIDED;
					break;

				case CT_FRONT_SIDED:
				default:
					cullMode = GLS_CULL_FRONTSIDED;
					break;
			}
		}

		uint64 surfGLState = surf->extraGLState | cullMode;

		// TRACK K ( review K-b, stage 2, 4 ): this surface's stages bind the portal sky's own capture for _currentRender
		// ( SetCurrentImage ); cleared after the loop. Only 3D opaque portal-sky surfaces qualify: Doom 3 BFG 2D fullscreen
		// FX ( grabber warp, berserk bloodorb, blendBack, etc. ) also specify `sort portalSky` + `translucent` + `_currentRender`
		// so Material::FinishSurfaces won't promote them above SS_POST_PROCESS; those must read the screen _currentRender
		portalSkyStage = ( shader->GetSort() == SS_PORTAL_SKY ) && viewDef->viewEntitys != NULL && !viewDef->is2Dgui
						 && !surf->space->isGuiSurface && shader->Coverage() != MC_TRANSLUCENT;

		// set polygon offset if necessary

		if( shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
		{
			GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
			surfGLState |= GLS_POLYGON_OFFSET;
		}

		const int refractIdx = shader->TestMaterialFlag( MF_REFRACT ) ? shader->GetRefractStageIndex() : -1;
		const bool refractSurfHandled = refractPassDrew && isActiveRefract;

		for( int stage = 0; stage < shader->GetNumStages(); stage++ )
		{
			const shaderStage_t* pStage = shader->GetStage( stage );

			// check the enable condition
			if( regs[ pStage->conditionRegister ] == 0 )
			{
				continue;
			}

			// skip the stages involved in lighting
			if( pStage->lighting != SL_AMBIENT )
			{
				continue;
			}

			const bool useUnifiedGlass = R_SurfaceUsesGlassPbr( surf );
			if( useUnifiedGlass )
			{
				const glassPbrParms_t& gp = shader->GetGlassPbrParms();
				if( gp.hasRefractStage && refractSurfHandled )
				{
					if( stage == refractIdx || ( stage < 32 && ( gp.collapsedStageMask & ( 1u << ( uint32 )stage ) ) != 0u ) )
					{
						continue;
					}
				}
				else
				{
					if( stage == gp.primaryStage )
					{
						if( gp.dirtMode == GLASS_DIRT_FILTER && gp.dirtStageIndex >= 0 && gp.dirtStageIndex < shader->GetNumStages() )
						{
							const shaderStage_t* fStage = shader->GetStage( gp.dirtStageIndex );
							if( regs[fStage->conditionRegister] != 0.0f )
							{
								if( glassDirtyParms )
								{
									RestoreGlassSavedViewParms();
									glassDirtyParms = false;
									glassViewParmsDirty = true;
								}
								uint64 fState = ( ( surfGLState & GLS_OVERRIDE ) == 0 ) ? ( surfGLState | fStage->drawStateBits ) : surfGLState;
								const int fogKind = ( froxelFogTranslucent && !surf->space->isGuiSurface ) ? FroxelFogBlendKind( fState ) : -1;
								if( surf->jointCache )
								{
									if( fogKind >= 0 ) renderProgManager.BindShader_TextureVertexColorSkinnedFog();
									else renderProgManager.BindShader_TextureVertexColorSkinned();
								}
								else
								{
									if( fogKind >= 0 ) renderProgManager.BindShader_TextureVertexColorFog();
									else renderProgManager.BindShader_TextureVertexColor();
								}
								GL_Color( regs[fStage->color.registers[0]], regs[fStage->color.registers[1]], regs[fStage->color.registers[2]], regs[fStage->color.registers[3]] );
								RB_SetVertexColorParms( fStage->vertexColor );
								GL_SelectTexture( 0 );
								BindVariableStageImage( &fStage->texture, regs, commandList );
								GL_State( fState );
								PrepareStageTexturing( fStage, surf, fogKind );
								DrawElementsWithCounters( surf );
								drewAny = true;
								FinishStageTexturing( fStage, surf );
								renderProgManager.Unbind();
								glassViewParmsDirty = true;
							}
						}
						if( glassViewParmsDirty )
						{
							const idVec2 zeroV( 0.0f, 0.0f );
							const idVec2 oneV( 1.0f, 1.0f );
							SetupGlassPbrViewParms( viewDef, zeroV, oneV, zeroV, oneV, glassListsActive, glassSsrActive, glassProbesActive );
							glassViewParmsDirty = false;
							glassDirtyParms = true;
						}
						DrawGlassPbrSurface( surf, stereoEye, true, glassListsActive, glassSsrActive, glassProbesActive );
						drewAny = true;
						currentSpace = NULL;
						RB_SetMVP( surf->space->mvp );
						GL_SelectTexture( 0 );
						GL_State( GLS_DEFAULT );
						continue;
					}
					if( stage == refractIdx || ( stage < 32 && ( gp.collapsedStageMask & ( 1u << ( uint32 )stage ) ) != 0u ) )
					{
						continue;
					}
				}
			}

			// WP-J15 ( Wave 4C ): refract stage runs in DrawRefractPass (skipped when r_refract=0);
			// non-stenciled SL_AMBIENT non-newStage stages on handled refract surfaces are either superseded
			// (stage < refractIdx, overwritten by legacy opaque heatHaze) or already drawn by DrawRefractPass (stage > refractIdx).
			if( refractIdx >= 0 && !useUnifiedGlass )
			{
				const bool dropRefractStage = ( stage == refractIdx ) && ( refractSurfHandled || pStage->newStage == NULL || pStage->newStage->glslProgram < 0 );
				if( dropRefractStage || ( refractSurfHandled && pStage->newStage == NULL && ( stage > refractIdx || pStage->stencilStage == NULL ) ) )
				{
					continue;
				}
			}

			// ---- TRACK J ( WP-J28 ) ----
			// a light-grid capture draws no probe reflection ( WP-J28: a bounce returns only what the surface's colour sends )
			if( ( pStage->texture.texgen == TG_REFLECT_CUBE2 || ( pStage->texture.texgen == TG_REFLECT_CUBE && shader->IsGlassSsr() ) ) && R_LightGridCaptureView( viewDef ) )
			{
				continue;
			}
			// ---- TRACK J ( WP-J34 ): PB-4 ( a ): nor does a probe capture ( it would read the old probes, or with r_useSSR the
			// player's last frame ) ----
			if( ( pStage->texture.texgen == TG_REFLECT_CUBE2 || ( pStage->texture.texgen == TG_REFLECT_CUBE && shader->IsGlassSsr() ) ) && R_ProbeCaptureView( viewDef ) )
			{
				continue;
			}
			// ---- END TRACK J ----
			// ---- END TRACK J ----

			uint64 stageGLState = surfGLState;
			if( ( surfGLState & GLS_OVERRIDE ) == 0 )
			{
				stageGLState |= pStage->drawStateBits;
			}

			// skip if the stage is ( GL_ZERO, GL_ONE ), which is used for some alpha masks
			if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
			{
				continue;
			}

			if( avboitRanThisView && avboitPass != NULL && avboitPass->IsActiveForView()
				&& avboitPass->ClassifyStage( viewDef, surf, shader, pStage, regs, stageGLState ) != AVBOIT_STAGE_NONE )
			{
				continue;
			}

			if( pStage->stencilStage != nullptr )
			{
				switch( pStage->stencilStage->comp )
				{
					case STENCIL_COMP_ALWAYS:
						stageGLState |= GLS_STENCIL_FUNC_ALWAYS;
						break;
					case STENCIL_COMP_EQUAL:
						stageGLState |= GLS_STENCIL_FUNC_EQUAL;
						break;
				};

				switch( pStage->stencilStage->pass )
				{
					case STENCIL_OP_REPLACE:
						stageGLState |= GLS_STENCIL_OP_PASS_REPLACE;
						break;
					case STENCIL_OP_KEEP:
						stageGLState |= GLS_STENCIL_OP_PASS_KEEP;
						break;
					case STENCIL_OP_DECRWRAP:
						stageGLState |= GLS_STENCIL_OP_PASS_DECR_WRAP;
						break;
				};

				switch( pStage->stencilStage->zFail )
				{
					case STENCIL_OP_DECRWRAP:
						stageGLState |= GLS_STENCIL_OP_ZFAIL_DECR_WRAP;
						break;
					case STENCIL_OP_KEEP:
						stageGLState |= GLS_STENCIL_OP_ZFAIL_KEEP;
						break;
				};

				switch( pStage->stencilStage->fail )
				{
					case STENCIL_OP_KEEP:
						stageGLState |= GLS_STENCIL_OP_FAIL_KEEP;
						break;
				};

				stageGLState |= GLS_STENCIL_MAKE_REF( pStage->stencilStage->ref )
								| GLS_STENCIL_MAKE_MASK( pStage->stencilStage->writeMask );
			}

			if( glassDirtyParms )
			{
				RestoreGlassSavedViewParms();
				glassDirtyParms = false;
				glassViewParmsDirty = true;
			}

			// see if we are a new-style stage
			newShaderStage_t* newStage = pStage->newStage;
			if( newStage != NULL )
			{
				//--------------------------
				//
				// new style stages
				//
				//--------------------------
				if( r_skipNewAmbient.GetBool() || newStage->glslProgram < 0 )
				{
					continue;
				}
				// A-M3: when r_glassPbr 0 and an MF_GLASS_PBR surface was not drawn by DrawRefractPass,
				// copy the active scene color into _currentRender on demand instead of silently dropping the legacy distortion stage.
				if( !r_glassPbr.GetBool() && shader->IsGlassPbr() && !currentRenderCopied && !glassFallbackRenderCopied )
				{
					bool readsCurrentRender = false;
					for( int fi = 0; fi < newStage->numFragmentProgramImages; fi++ )
					{
						if( newStage->fragmentProgramImages[fi] == globalImages->originalCurrentRenderImage )
						{
							readsCurrentRender = true;
							break;
						}
					}
					if( readsCurrentRender )
					{
						Framebuffer* sceneFB = ( msaaActive && globalFramebuffers.msaaFBO != NULL ) ? globalFramebuffers.msaaFBO : globalFramebuffers.hdrFBO;
						if( glowFramebufferBound && sceneFB != NULL )
						{
							sceneFB->Bind();
							glowFramebufferBound = false;
						}
						if( msaaActive )
						{
							MsaaCopyColor( viewDef, globalFramebuffers.postProcFBO );
							ssSceneCopyBound = false;
							ResetGraphicsStateCache();
						}
						else if( currentFrameBuffer != NULL && currentFrameBuffer->GetApiObject() != NULL )
						{
							Framebuffer* prevFBO = currentFrameBuffer;
							nvrhi::IFramebuffer* fbApi = ( nvrhi::IFramebuffer* )prevFBO->GetApiObject();
							if( !fbApi->getDesc().colorAttachments.empty() && fbApi->getDesc().colorAttachments[0].texture != NULL )
							{
								BlitParameters blitParms;
								blitParms.sourceTexture = fbApi->getDesc().colorAttachments[0].texture;
								Framebuffer* copyTarget = R_SupersampleCopyTarget( viewDef, blitParms.sourceTexture, blitParms.sourceBox );
								if( copyTarget != NULL && copyTarget->GetApiObject() != NULL )
								{
									blitParms.targetFramebuffer = copyTarget->GetApiObject();
									blitParms.targetViewport = nvrhi::Viewport( copyTarget->GetWidth(), copyTarget->GetHeight() );
									ssSceneCopyBound = ( copyTarget != globalFramebuffers.postProcFBO );
									commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
								}
							}
							prevFBO->Bind();
							ResetGraphicsStateCache();
						}
						ResetViewportAndScissorToDefaultCamera( viewDef );
						if( r_useScissor.GetBool() )
						{
							GL_Scissor( viewDef->viewport.x1 + surf->scissorRect.x1,
										viewDef->viewport.y2 - surf->scissorRect.y2,
										surf->scissorRect.x2 + 1 - surf->scissorRect.x1,
										surf->scissorRect.y2 + 1 - surf->scissorRect.y1 );
							currentScissor = surf->scissorRect;
						}
						const int vpW = Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
						const int vpH = Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );
						const float screenCorrectionParm[4] = { 1.0f, 1.0f, 0.0f, 1.0f };
						const float windowCoordParm[4] = { 1.0f / ( float )vpW, 1.0f / ( float )vpH, ( float )vpW, ( float )vpH };
						SetFragmentParm( RENDERPARM_SCREENCORRECTIONFACTOR, screenCorrectionParm );
						SetFragmentParm( RENDERPARM_WINDOWCOORD, windowCoordParm );
						glassFallbackRenderCopied = true;
					}
				}
				renderLog.OpenBlock( "Custom Renderproc Shader Stage", colorRed );

				GL_State( stageGLState );

				// A-M2: bind skinned post-process program (BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED) for skinned meshes.
				const bool useSkinnedPost = ( surf->jointCache != 0 && newStage->glslProgramSkinned >= 0 );
				renderProgManager.BindProgram( useSkinnedPost ? newStage->glslProgramSkinned : newStage->glslProgram );

				for( int j = 0; j < newStage->numVertexParms; j++ )
				{
					float parm[4];
					parm[0] = regs[ newStage->vertexParms[j][0] ];
					parm[1] = regs[ newStage->vertexParms[j][1] ];
					parm[2] = regs[ newStage->vertexParms[j][2] ];
					parm[3] = regs[ newStage->vertexParms[j][3] ];
					SetVertexParm( ( renderParm_t )( RENDERPARM_USER0 + j ), parm );
				}

				// set rpEnableSkinning.x for skinned post programs and rpEnableSkinning.y for legacy heatHaze foreground depth guard
				const int postLayout = renderProgManager.BindingLayoutType();
				const bool isPostIngame = ( postLayout == BINDING_LAYOUT_POST_PROCESS_INGAME || postLayout == BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED );
				const bool enableSkin = useSkinnedPost || ( surf->jointCache && renderProgManager.ShaderHasOptionalSkinning() );
				const bool enablePostDepthGuard = isPostIngame && hiZValidThisView
												  && viewDef->viewport.x1 == 0 && viewDef->viewport.y1 == 0
												  && globalImages->hierarchicalZbufferImage != NULL
												  && globalImages->hierarchicalZbufferImage->IsLoaded();
				if( enableSkin || enablePostDepthGuard || postSkinningParmDirty )
				{
					const idVec4 skinningParm( enableSkin ? 1.0f : 0.0f, enablePostDepthGuard ? 1.0f : 0.0f, 0.0f, 0.0f );
					SetVertexParm( RENDERPARM_ENABLE_SKINNING, skinningParm.ToFloatPtr() );
					postSkinningParmDirty = ( enableSkin || enablePostDepthGuard );
				}

				// bind texture units (guarantee deterministic 2D bindings on t0..t2 for BINDING_LAYOUT_POST_PROCESS_INGAME)
				const int numBindUnits = isPostIngame ? Max( 3, newStage->numFragmentProgramImages ) : newStage->numFragmentProgramImages;
				for( int j = 0; j < numBindUnits; j++ )
				{
					idImage* image = ( j < newStage->numFragmentProgramImages ) ? newStage->fragmentProgramImages[j] : NULL;
					if( isPostIngame && j < 3 && ( image == NULL || image->GetCubeFiles() != CF_2D ) )
					{
						image = ( j == 0 ) ? globalImages->blackImage : ( ( j == 1 ) ? globalImages->flatNormalMap : globalImages->whiteImage );
					}
					if( image != NULL )
					{
						GL_SelectTexture( j );
						image->Bind();
					}
				}

				// ---- TRACK V ( V5f, review F1-1 ): a stage with a program of its own has no fog twin ----
				if( froxelFogTranslucent && froxelFogLightsTaken )
				{
					pc.c_fogStagesUnfogged++;
				}
				// ---- END TRACK V ----

				// draw it
				const bool applyAvboitHeatHaze = avboitDistortionValid && avboitPass != NULL && avboitPass->HasAlphaThisView()
												 && CurrentProgramIsBuiltInHeatHaze();
				if( applyAvboitHeatHaze )
				{
					SetFragmentParm( RENDERPARM_ALPHA_TEST, avboitDistortionParms.ToFloatPtr() );
				}
				DrawElementsWithCounters( surf );
				drewAny = true;
				if( applyAvboitHeatHaze )
				{
					SetFragmentParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );
				}

				GL_SelectTexture( 0 );
				renderProgManager.Unbind();

				renderLog.CloseBlock();
				continue;
			}

			//--------------------------
			//
			// old style stages
			//
			//--------------------------

			// set the color
			idVec4 color;
			color[0] = regs[ pStage->color.registers[0] ];
			color[1] = regs[ pStage->color.registers[1] ];
			color[2] = regs[ pStage->color.registers[2] ];
			color[3] = regs[ pStage->color.registers[3] ];

			// skip the entire stage if an add would be black
			if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE )
					&& color[0] <= 0 && color[1] <= 0 && color[2] <= 0 )
			{
				continue;
			}

			// skip the entire stage if a blend would be completely transparent
			if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA )
					&& color[3] <= 0 )
			{
				continue;
			}

			// ---- WP-E1 ( Wave 2C ): emissive stage scale & zero-skip (skinned honors zero-skip cleanly) ----
			const bool emissiveCandidate = ( pStage->isEmissive != 0 && shader->IsEmissive() && pStage->texture.texgen == TG_EXPLICIT
											 && !surf->space->isGuiSurface && !shader->HasGui() && !pStage->texture.cinematic );
			float emissiveScale = 0.0f;
			if( emissiveCandidate )
			{
				emissiveScale = R_ComputeEmissiveStageScale( shader, regs, surf->space, viewDef );
				if( emissiveScale <= 0.0f )
				{
					continue;
				}
			}
			const bool emissiveStage = ( emissiveCandidate && !surf->jointCache );
			// ---- END WP-E1 ----

			stageVertexColor_t svc = pStage->vertexColor;

			renderLog.OpenBlock( "Standard Shader Stage", colorGreen );
			GL_Color( color );

			// ---- TRACK V ( V5 ): after the fog view's apply a world stage is fogged by its own shader ( D20, D35 ); a gui
			// surface ( sort SS_GUI ) and a cinematic stay as they were, and so does a stage whose texgen makes
			// PrepareStageTexturing bind a program of its own ( a reflection or sky cube: consultant CN1-2 ) ----
			const bool fogTexgen = pStage->texture.texgen == TG_EXPLICIT || pStage->texture.texgen == TG_SCREEN || pStage->texture.texgen == TG_SCREEN2;
			const int fogKind = ( froxelFogTranslucent && fogTexgen && !surf->space->isGuiSurface && !pStage->texture.cinematic ) ? FroxelFogBlendKind( stageGLState ) : -1;
			// V5f ( review F1-1 ): a stage drawn unfogged where the fog lights are the froxel fog's lost the fog the fog pass gave it
			if( froxelFogTranslucent && froxelFogLightsTaken && fogKind < 0 )		// gui surfaces too ( V5g, R-2 )
			{
				pc.c_fogStagesUnfogged++;
			}
			// ---- END TRACK V ----

			// ---- TRACK T ( WP-T1 ) ----
			bool softDebugActive = false;		// set by a debug-mode bind below; it keeps the glow twin and its mask out
			// ---- END TRACK T ----
			idImage* emissiveMaskImg = NULL;
			bool stageEmissiveBound = false;
			if( emissiveStage )
			{
				// ---- WP-E1 ( Wave 2C ): emissive stage checked BEFORE soft-particle path ( mutual exclusion ) ----
				if( surf->softParticle != 0 )
				{
					static bool warnedSoftEmissive = false;
					if( !warnedSoftEmissive )
					{
						warnedSoftEmissive = true;
						common->Warning( "material '%s': soft-particle skipped on emissive stage (mutually exclusive)", shader->GetName() );
					}
				}
				if( fogKind >= 0 )
				{
					renderProgManager.BindShader_TextureVertexColorEmissiveFog();
				}
				else
				{
					renderProgManager.BindShader_TextureVertexColorEmissive();
				}
				idImage* rawSpec = shader->GetEmissiveSpecImage();
				if( rawSpec != NULL && shader->GetEmissiveMaskMode() != EMISSIVE_MASK_NONE && shader->GetEmissiveMaskStrength() > 0.0f && !rawSpec->IsLoaded() )
				{
					rawSpec->ActuallyLoadImage( true, commandList );
				}
				float maskStrength = 0.0f;
				int maskMode = shader->ResolveEmissiveMask( &emissiveMaskImg, maskStrength );
				if( emissiveMaskImg == NULL || emissiveMaskImg->IsDefaulted() || emissiveMaskImg->GetTextureHandle() == NULL )
				{
					emissiveMaskImg = globalImages->whiteImage;
					if( !emissiveMaskImg->IsLoaded() )
					{
						emissiveMaskImg->ActuallyLoadImage( true, commandList );
					}
					maskMode = EMISSIVE_MASK_NONE;
					maskStrength = 0.0f;
				}
				const float alphaThresh = pStage->hasAlphaTest ? regs[ pStage->alphaTestRegister ] : 0.0f;
				const idVec4 emissiveParms( alphaThresh, emissiveScale, maskStrength, ( float )maskMode );
				renderProgManager.SetRenderParm( RENDERPARM_ALPHA_TEST, emissiveParms.ToFloatPtr() );
				alphaTestExtParmsDirty = true;
				stageEmissiveBound = true;
			}
			else if( surf->space->isGuiSurface )
			{
				// Force gui surfaces to always be SVC_MODULATE
				svc = SVC_MODULATE;

				// use special shaders for bink cinematics
				if( pStage->texture.cinematic )
				{
					if( ( stageGLState & GLS_OVERRIDE ) != 0 || viewDef->targetRender )
					{
						// This is a hack... Only SWF Guis set GLS_OVERRIDE
						// Old style guis do not, and we don't want them to use the new GUI renederProg
						renderProgManager.BindShader_TextureVertexColor_sRGB();
					}
					else
					{
						renderProgManager.BindShader_TextureVertexColor();
					}
				}
				else
				{
					if( ( stageGLState & GLS_OVERRIDE ) != 0 )
					{
						// This is a hack... Only SWF Guis set GLS_OVERRIDE
						// Old style guis do not, and we don't want them to use the new GUI renderProg
						renderProgManager.BindShader_GUI();
					}
					else
					{
						if( surf->jointCache )
						{
							renderProgManager.BindShader_TextureVertexColorSkinned();
						}
						else
						{
							// For now, don't render to linear unless it's being directly rendererd to either the backbuffer or an offline framebuffer
							if( viewDef->is2Dgui || viewDef->targetRender )
							{
								// RB: 2D fullscreen drawing like warp or damage blend effects
								renderProgManager.BindShader_TextureVertexColor_sRGB();
							}
							else
							{
								renderProgManager.BindShader_TextureVertexColor();
							}
						}
					}
				}
			}
			else if( ( pStage->texture.texgen == TG_SCREEN ) || ( pStage->texture.texgen == TG_SCREEN2 ) )
			{
				renderProgManager.BindShader_TextureTexGenVertexColor( portalSkyStage, fogKind >= 0 );
			}
			else if( pStage->texture.cinematic )
			{
				renderProgManager.BindShader_Bink();
			}
			else
			{
				if( surf->jointCache )
				{
					if( fogKind >= 0 )
					{
						renderProgManager.BindShader_TextureVertexColorSkinnedFog();		// TRACK V ( V5 )
					}
					else
					{
						renderProgManager.BindShader_TextureVertexColorSkinned();
					}
				}
				else
				{
					// ---- TRACK T ( WP-T1 ) ----
					if( surf->softParticle != 0 && viewDef->softParticles )
					{
						const int softRule = R_SoftParticleBlendRule( stageGLState );
						const bool depthHack = surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f;
						const bool softStage = softParticleDepthValid && !depthHack && !shader->NoSoftParticle() && softRule >= 0
							&& shader->Coverage() == MC_TRANSLUCENT && pStage->texture.texgen == TG_EXPLICIT;
						const int softDebug = viewDef->softParticlesDebug;
						if( softStage )
						{
							pc.c_softParticleStages++;
						}
						else
						{
							pc.c_softParticleStagesHard++;
						}

						// debug 2 acts only where the soft program would really bind ( valid depth, explicit texgen ): the
						// program rebinds over PrepareStageTexturing's choices otherwise ( probe captures, portals, cube
						// texgen ), so elsewhere the stage takes the normal path below
						if( softDebug == 2 && softParticleDepthValid && pStage->texture.texgen == TG_EXPLICIT )
						{
							renderProgManager.BindShader_TextureVertexColorSoft();
							SetSoftParticleStageParms( shader, Max( softRule, 0 ), softStage ? 2 : 3 );
							stageGLState = ( stageGLState & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_BLENDOP_BITS | GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK | GLS_ALPHAMASK ) ) | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO;
							softDebugActive = true;
						}
						else if( softStage && softDebug == 1 )
						{
							renderProgManager.BindShader_TextureVertexColorSoft();
							SetSoftParticleStageParms( shader, softRule, 1 );
							stageGLState = ( stageGLState & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_BLENDOP_BITS | GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK | GLS_ALPHAMASK ) ) | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO;
							softDebugActive = true;
						}
						else if( softStage )
						{
							if( fogKind >= 0 )
							{
								renderProgManager.BindShader_TextureVertexColorSoftFog();
							}
							else
							{
								renderProgManager.BindShader_TextureVertexColorSoft();
							}
							SetSoftParticleStageParms( shader, softRule, 0 );
						}
						else if( fogKind >= 0 )
						{
							renderProgManager.BindShader_TextureVertexColorFog();		// TRACK V ( V5 )
						}
						else
						{
							renderProgManager.BindShader_TextureVertexColor();
						}
					}
					else
					// ---- END TRACK T ----
					if( fogKind >= 0 )
					{
						renderProgManager.BindShader_TextureVertexColorFog();		// TRACK V ( V5 )
					}
					else
					{
						renderProgManager.BindShader_TextureVertexColor();
					}
				}
			}

			// ---- WP-J21: a stage that passes the bloom's gate draws with its glow twin, which also adds its luminance to the
			// glow mask, into _hdrGlow; the mask is cleared at the view's first such stage ( a clear ends the render
			// pass ), and _hdrGlow stays bound to the end of this call. A stage whose program has no twin writes no mask ----
			if( !softDebugActive && glowGateView && GlowStagePasses( shader, pStage, surf, stageGLState )
					&& idRenderProgManager::GlowTwin( renderProgManager.CurrentProgram() ) >= 0 )
			{
				if( !glowMaskWritten )
				{
					glowMaskWritten = true;
					if( !glowMaskCleared )
					{
						glowMaskCleared = true;
						if( msaaActive && globalFramebuffers.msaaGlowMask != NULL )
						{
							// TRACK J ( WP-J17 ): the multisampled mask, resolved into _glowMask with the colour ( MsaaResolveColor )
							commandList->clearTextureFloat( globalFramebuffers.msaaGlowMask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
						}
						else
						{
							commandList->clearTextureFloat( globalImages->glowMaskImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
						}
						ResetGraphicsStateCache();
					}
				}
				if( !r_useScissor.GetBool() || surf->scissorRect.IsEmpty() )
				{
					idScreenRect glowSurfRect;
					glowSurfRect.x1 = viewDef->viewport.x1;
					glowSurfRect.y1 = viewDef->viewport.y1;
					glowSurfRect.x2 = viewDef->viewport.x2;
					glowSurfRect.y2 = viewDef->viewport.y2;
					glowMaskRect.Union( glowSurfRect );
				}
				else
				{
					idScreenRect glowSurfRect;
					glowSurfRect.x1 = Max( ( int )viewDef->viewport.x1, viewDef->viewport.x1 + surf->scissorRect.x1 );
					glowSurfRect.x2 = Min( ( int )viewDef->viewport.x2, viewDef->viewport.x1 + surf->scissorRect.x2 );
					glowSurfRect.y1 = Max( ( int )viewDef->viewport.y1, viewDef->viewport.y2 - surf->scissorRect.y2 );
					glowSurfRect.y2 = Min( ( int )viewDef->viewport.y2, viewDef->viewport.y2 - surf->scissorRect.y1 );
					if( !glowSurfRect.IsEmpty() )
					{
						glowMaskRect.Union( glowSurfRect );
					}
				}
				Framebuffer* glowFramebuffer = ( msaaActive && globalFramebuffers.msaaGlowFBO != NULL ) ? globalFramebuffers.msaaGlowFBO : globalFramebuffers.hdrGlowFBO;		// TRACK J ( WP-J17 )
				if( Framebuffer::GetActiveFramebuffer() != glowFramebuffer )
				{
					glowFramebuffer->Bind();
					glowFramebufferBound = true;
				}
				renderProgManager.BindShader_GlowTwin();
				// WP-J27: the source's own bloom, by its slot ( 0: the view's )
				glowStyleDrawSlot = ( float )GlowStyleSlot( surf->space, stageGLState );
			}
			// ---- END WP-J21 ----

			RB_SetVertexColorParms( svc );

			// bind the texture (GX6: substitute live fractal texture only for its unique ordinary static ambient stage)
			idImage* fractalImg = NULL;
			if( fractalMaterialPass != nullptr && !viewDef->is2Dgui && ( surf->extraGLState & GLS_OVERRIDE ) == 0 &&
					pStage->lighting == SL_AMBIENT && pStage->texture.texgen == TG_EXPLICIT &&
					shader->HasFractalMap() )
			{
				const fractalDecl_t* fDecl = shader->GetFractalDecl();
				if( fDecl != NULL && stage == ( int )fDecl->stageIndex )
				{
					fractalImg = fractalMaterialPass->GetImageForMaterial( shader );
				}
			}
			if( fractalImg != NULL )
			{
				GL_SelectTexture( 0 );
				fractalImg->Bind();
			}
			else
			{
				BindVariableStageImage( &pStage->texture, regs, commandList );
			}
			if( stageEmissiveBound )
			{
				GL_SelectTexture( 1 );
				( emissiveMaskImg != NULL ? emissiveMaskImg : globalImages->whiteImage )->Bind();
				GL_SelectTexture( 0 );
			}

			// set privatePolygonOffset if necessary
			if( pStage->privatePolygonOffset )
			{
				GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * pStage->privatePolygonOffset );
				stageGLState |= GLS_POLYGON_OFFSET;
			}

			// set the state
			GL_State( stageGLState );

			PrepareStageTexturing( pStage, surf, fogKind );		// TRACK V ( V5e ): the blend kind for a fog twin
			glowStyleDrawSlot = 0.0f;		// WP-J27: sent with this draw's parms; every later draw sends 0

			// draw it
			DrawElementsWithCounters( surf );
			drewAny = true;

			FinishStageTexturing( pStage, surf );

			if( alphaTestExtParmsDirty )
			{
				renderProgManager.SetRenderParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );
				alphaTestExtParmsDirty = false;
			}

			// unset privatePolygonOffset if necessary
			if( pStage->privatePolygonOffset )
			{
				GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * shader->GetPolygonOffset() );
			}

			renderLog.CloseBlock();
		}

		renderLog.CloseBlock();
	}

	if( glassDirtyParms )
	{
		RestoreGlassSavedViewParms();
		glassDirtyParms = false;
	}
	GL_Color( 1.0f, 1.0f, 1.0f );
	GL_State( GLS_DEFAULT );

	GL_SelectTexture( 0 );

	// WP-J21: the passes between and after the stage loop's calls draw into _hdr ( TRACK J, WP-J17: into the multisampled
	// targets while a multisampled main view's multisampled part lasts )
	if( glowFramebufferBound )
	{
		( ( msaaActive && globalFramebuffers.msaaFBO != NULL ) ? globalFramebuffers.msaaFBO : globalFramebuffers.hdrFBO )->Bind();
	}

	// ---- TRACK T ( WP-T1 ) & WP-E1: the extended lanes of rpAlphaTest back to zero, as every other pass leaves it ----
	if( alphaTestExtParmsDirty )
	{
		renderProgManager.SetRenderParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );
		alphaTestExtParmsDirty = false;
	}
	if( postSkinningParmDirty )
	{
		SetVertexParm( RENDERPARM_ENABLE_SKINNING, vec4_zero.ToFloatPtr() );
		postSkinningParmDirty = false;
	}
	// ---- END TRACK T & WP-E1 ----
	portalSkyStage = false;		// TRACK K ( review K-b, stage 2, 4 )

	if( drewAnyOut != NULL )
	{
		*drewAnyOut = drewAny;
	}
	if( skippedRefractNeedsPostOut != NULL )
	{
		*skippedRefractNeedsPostOut = skippedRefractNeedsPost;
	}

	renderLog.CloseBlock();
	return i;
}

/*
=========================
idRenderBackend::GlowStagePasses

WP-J21: true where an ambient stage of the stage loop passes the bloom's gate: its material's parse marked it
( shaderStage_t::glowMark, idMaterial::Parse's rule ), or it is a stage of an in-world gui surface ( a screen emits ),
unless the gui stage is one that never passes ( R_GlowStageNever with the state it draws with: a masked colour, a
blend reading the destination's alpha, the picture already drawn, a dynamic render ... ) or its material or stage says
"noGlow"; and never for an entity whose light switched its glow off ( emit_glow 0 on the light that owns the visual
model )
=========================
*/
bool idRenderBackend::GlowStagePasses( const idMaterial* shader, const shaderStage_t* pStage, const drawSurf_t* surf, uint64 stageGLState ) const
{
	// a light's visual model under the light's emit_glow 0 ( renderEntity_t::noGlow, copied into the view entity: the back
	// end does not read the entityDef, which the game thread may change or free meanwhile; review R2-N4 )
	if( surf->space->noGlow )
	{
		return false;
	}
	if( pStage->glowMark != GLOW_MARK_NONE )
	{
		return true;
	}
	if( !surf->space->isGuiSurface )
	{
		return false;
	}
	if( shader->GetGlowKey() == GLOW_KEY_NOGLOW || pStage->glowKey == GLOW_KEY_NOGLOW )
	{
		return false;
	}
	// review R1-7: the "never" list as the parse's, with the state the gui stage draws with
	return !R_GlowStageNever( pStage, stageGLState );
}

bool idRenderBackend::ViewHasActiveGlowStage( const drawSurf_t* const* drawSurfs, int numDrawSurfs, int stereoEye ) const
{
	if( !glowGateView || r_skipShaderPasses.GetBool() || ( viewDef->viewEntitys && r_skipAmbient.GetBool() ) )
	{
		return false;
	}
	const bool viewCanRefract = r_refract.GetBool() && !r_skipTranslucent.GetBool()
								&& viewDef->hasRefractSurfaces
								&& globalImages->hierarchicalZbufferImage != NULL
								&& globalImages->hierarchicalZbufferImage->IsLoaded();
	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = drawSurfs[i];
		const idMaterial* shader = surf->material;
		if( !shader->HasAmbient() || shader->IsPortalSky() || surf->numIndexes == 0 || shader->SuppressInSubview() )
		{
			continue;
		}
		if( viewDef->isXraySubview && surf->space->entityDef && surf->space->xrayIndex != 2 )
		{
			continue;
		}
		if( shader->GetSort() >= SS_POST_PROCESS && !currentRenderCopied )
		{
			break;
		}
		const int shaderStereoEye = shader->GetStereoEye();
		const bool isEyeValid = stereoRender_swapEyes.GetBool() ? ( shaderStereoEye == stereoEye ) : ( shaderStereoEye != stereoEye );
		if( ( stereoEye != 0 ) && ( shaderStereoEye != 0 ) && isEyeValid )
		{
			continue;
		}
		if( surf->space->noGlow )
		{
			continue;
		}
		const float* regs = surf->shaderRegisters;
		uint64 cullMode = surf->extraGLState & GLS_CULL_MASK;
		if( cullMode == 0 )
		{
			cullMode = GLS_CULL_FRONTSIDED;
		}
		const uint64 surfGLState = surf->extraGLState | cullMode;
		const int refractIdx = shader->GetRefractStageIndex();
		const shaderStage_t* refractStage = ( refractIdx >= 0 && refractIdx < shader->GetNumStages() ) ? shader->GetStage( refractIdx ) : NULL;
		const bool refractSurfHandled = viewCanRefract && shader->TestMaterialFlag( MF_REFRACT )
										&& shader->GetSort() >= SS_FAR
										&& refractStage != NULL && refractStage->newStage != NULL
										&& regs[refractStage->conditionRegister] != 0.0f;
		for( int stage = 0; stage < shader->GetNumStages(); stage++ )
		{
			const shaderStage_t* pStage = shader->GetStage( stage );
			if( regs[ pStage->conditionRegister ] == 0 || pStage->lighting != SL_AMBIENT || pStage->newStage != NULL )
			{
				continue;
			}
			if( refractIdx >= 0 && ( stage == refractIdx || ( refractSurfHandled && ( stage > refractIdx || pStage->stencilStage == NULL ) ) ) )
			{
				continue;
			}
			if( ( pStage->texture.texgen == TG_REFLECT_CUBE2 || ( pStage->texture.texgen == TG_REFLECT_CUBE && shader->IsGlassSsr() ) )
					&& ( R_LightGridCaptureView( viewDef ) || R_ProbeCaptureView( viewDef ) ) )
			{
				continue;
			}
			uint64 stageGLState = surfGLState;
			if( ( surfGLState & GLS_OVERRIDE ) == 0 )
			{
				stageGLState |= pStage->drawStateBits;
			}
			if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
			{
				continue;
			}
			const float r = regs[ pStage->color.registers[0] ];
			const float g = regs[ pStage->color.registers[1] ];
			const float b = regs[ pStage->color.registers[2] ];
			const float a = regs[ pStage->color.registers[3] ];
			if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE )
					&& r <= 0 && g <= 0 && b <= 0 )
			{
				continue;
			}
			if( ( stageGLState & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA )
					&& a <= 0 )
			{
				continue;
			}
			if( pStage->isEmissive != 0 && shader->IsEmissive() && pStage->texture.texgen == TG_EXPLICIT
					&& !surf->space->isGuiSurface && !shader->HasGui() && !pStage->texture.cinematic
					&& R_ComputeEmissiveStageScale( shader, regs, surf->space, viewDef ) <= 0.0f )
			{
				continue;
			}
			if( GlowStagePasses( shader, pStage, surf, stageGLState ) )
			{
				return true;
			}
		}
	}
	return false;
}

static bool R_ViewHasTranslucentInteractions( const viewDef_t* viewDef )
{
	if( r_skipInteractions.GetBool() || r_skipTranslucent.GetBool() || viewDef->viewLights == NULL )
	{
		return false;
	}
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->translucentInteractions == NULL || vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
		{
			continue;
		}
		for( const drawSurf_t* walk = vLight->translucentInteractions; walk != NULL; walk = walk->nextOnLight )
		{
			if( walk->material->GetSort() >= SS_FAR )
			{
				return true;
			}
		}
	}
	return false;
}

static bool R_ViewHasForwardTranslucent( const viewDef_t* viewDef, const drawSurf_t* const* drawSurfs, int numDrawSurfs, bool pprTransActive )
{
	if( r_skipTranslucent.GetBool() )
	{
		return false;
	}
	const bool listsActive = viewDef->listsBuilt && viewDef->lightListView != NULL && !r_skipInteractions.GetBool();
	if( !listsActive && !pprTransActive )
	{
		return false;
	}
	int i = numDrawSurfs;
	while( i > 0 && drawSurfs[i - 1]->sort >= SS_FAR )
	{
		i--;
		if( R_ForwardTranslucentSurf( drawSurfs[i], listsActive, pprTransActive ) )
		{
			return true;
		}
	}
	return false;
}

/*
=========================
idRenderBackend::GlowStyleSlot

WP-J27: the slot an emitting stage of this entity writes into the glow mask: 0 for the view's bloom, else the slot that holds
the entity's style ( renderBloomStyle_t, copied into the view entity by the front end ). A style already in a slot keeps it;
a new one takes a slot no stage of this view has drawn with, the longest unused first, so a style that stays in view keeps
its slot, and the bloom its kernel, from frame to frame. Where this view has taken every slot, or the stage's blend reads a
colour ( the mask's green would no longer be its luminance times the slot ), the stage takes the view's
=========================
*/
int idRenderBackend::GlowStyleSlot( const viewEntity_t* space, uint64 stageGLState )
{
	if( space == NULL || R_BloomStyleIsView( space->bloomStyle ) )
	{
		return 0;
	}
	const uint64 src = stageGLState & GLS_SRCBLEND_BITS;
	const uint64 dst = stageGLState & GLS_DSTBLEND_BITS;
	if( src == GLS_SRCBLEND_DST_COLOR || src == GLS_SRCBLEND_ONE_MINUS_DST_COLOR || dst == GLS_DSTBLEND_SRC_COLOR || dst == GLS_DSTBLEND_ONE_MINUS_SRC_COLOR )
	{
		return 0;
	}
	int found = 0;
	for( int i = 1; i < BLOOM_STYLE_SLOTS; i++ )
	{
		if( glowStyleView[i] != 0 && memcmp( &glowStyles[i], &space->bloomStyle, sizeof( renderBloomStyle_t ) ) == 0 )
		{
			found = i;
			break;
		}
	}
	if( found == 0 )
	{
		// a slot no style drew with in this view or the last: never used first, then the one unused longest. A style that
		// held its slot in the last view keeps it, so with more styles in view than slots the same ones keep theirs and the
		// newcomer takes the view's, whatever the draw order ( review R2-N6 )
		int oldest = 0;
		for( int i = 1; i < BLOOM_STYLE_SLOTS; i++ )
		{
			if( glowStyleView[i] != 0 && glowStyleView[i] >= glowStyleSerial - 1 )
			{
				continue;
			}
			if( oldest == 0 || glowStyleView[i] < glowStyleView[oldest] )
			{
				oldest = i;
			}
		}
		if( oldest == 0 )
		{
			glowStyleOverflow++;
			return 0;
		}
		found = oldest;
		glowStyles[found] = space->bloomStyle;
	}
	glowStyleView[found] = glowStyleSerial;
	return found;
}

/*
=============================================================================================

BLEND LIGHT PROJECTION

=============================================================================================
*/

/*
=====================
idRenderBackend::T_BlendLight
=====================
*/
void idRenderBackend::T_BlendLight( const drawSurf_t* drawSurfs, const viewLight_t* vLight )
{
	currentSpace = NULL;

	for( const drawSurf_t* drawSurf = drawSurfs; drawSurf != NULL; drawSurf = drawSurf->nextOnLight )
	{
		if( drawSurf->scissorRect.IsEmpty() )
		{
			continue;	// !@# FIXME: find out why this is sometimes being hit!
			// temporarily jump over the scissor and draw so the gl error callback doesn't get hit
		}

		if( !currentScissor.Equals( drawSurf->scissorRect ) && r_useScissor.GetBool() )
		{
			// RB: (0, 0) starts in the upper left corner compared to OpenGL!
			// convert light scissor to from GL coordinates to DX
			GL_Scissor( viewDef->viewport.x1 + drawSurf->scissorRect.x1,
						viewDef->viewport.y2 - drawSurf->scissorRect.y2,
						drawSurf->scissorRect.x2 + 1 - drawSurf->scissorRect.x1,
						drawSurf->scissorRect.y2 + 1 - drawSurf->scissorRect.y1 );

			currentScissor = drawSurf->scissorRect;
		}

		if( drawSurf->space != currentSpace )
		{
			// change the matrix
			RB_SetMVP( drawSurf->space->mvp );

			// change the light projection matrix
			idPlane	lightProjectInCurrentSpace[4];
			for( int i = 0; i < 4; i++ )
			{
				R_GlobalPlaneToLocal( drawSurf->space->modelMatrixRel, vLight->lightProject[i], lightProjectInCurrentSpace[i] );
			}

			SetVertexParm( RENDERPARM_TEXGEN_0_S, lightProjectInCurrentSpace[0].ToFloatPtr() );
			SetVertexParm( RENDERPARM_TEXGEN_0_T, lightProjectInCurrentSpace[1].ToFloatPtr() );
			SetVertexParm( RENDERPARM_TEXGEN_0_Q, lightProjectInCurrentSpace[2].ToFloatPtr() );
			SetVertexParm( RENDERPARM_TEXGEN_1_S, lightProjectInCurrentSpace[3].ToFloatPtr() );	// falloff

			currentSpace = drawSurf->space;
		}

		if( drawSurf->jointCache )
		{
			renderProgManager.BindShader_BlendLightSkinned();
		}
		else
		{
			renderProgManager.BindShader_BlendLight();
		}

		DrawElementsWithCounters( drawSurf );
	}
}

/*
=====================
idRenderBackend::BlendLight

Dual texture together the falloff and projection texture with a blend
mode to the framebuffer, instead of interacting with the surface texture
=====================
*/
void idRenderBackend::BlendLight( const drawSurf_t* drawSurfs, const drawSurf_t* drawSurfs2, const viewLight_t* vLight )
{
	if( drawSurfs == NULL )
	{
		return;
	}
	if( r_skipBlendLights.GetBool() )
	{
		return;
	}
	renderLog.OpenBlock( vLight->lightShader->GetName(), colorPink );

	const idMaterial* lightShader = vLight->lightShader;
	const float*	 regs = vLight->shaderRegisters;

	// texture 1 will get the falloff texture
	GL_SelectTexture( 1 );
	vLight->falloffImage->Bind();

	// texture 0 will get the projected texture
	GL_SelectTexture( 0 );

	for( int i = 0; i < lightShader->GetNumStages(); i++ )
	{
		const shaderStage_t*	stage = lightShader->GetStage( i );

		if( !regs[ stage->conditionRegister ] )
		{
			continue;
		}

		GL_State( GLS_DEPTHMASK | stage->drawStateBits | GLS_DEPTHFUNC_EQUAL );

		GL_SelectTexture( 0 );
		stage->texture.image->Bind();

		if( stage->texture.hasMatrix )
		{
			RB_LoadShaderTextureMatrix( regs, &stage->texture );
		}

		// get the modulate values from the light, including alpha, unlike normal lights
		idVec4 lightColor;
		lightColor[0] = regs[ stage->color.registers[0] ];
		lightColor[1] = regs[ stage->color.registers[1] ];
		lightColor[2] = regs[ stage->color.registers[2] ];
		lightColor[3] = regs[ stage->color.registers[3] ];
		GL_Color( lightColor );

		T_BlendLight( drawSurfs, vLight );
		T_BlendLight( drawSurfs2, vLight );
	}

	GL_SelectTexture( 0 );

	renderProgManager.Unbind();
	renderLog.CloseBlock();
}

/*
=========================================================================================================

FOG LIGHTS

=========================================================================================================
*/

/*
=====================
idRenderBackend::T_BasicFog
=====================
*/
void idRenderBackend::T_BasicFog( const drawSurf_t* drawSurfs, const idPlane fogPlanes[4], const idRenderMatrix* inverseBaseLightProject )
{
	currentSpace = NULL;

	for( const drawSurf_t* drawSurf = drawSurfs; drawSurf != NULL; drawSurf = drawSurf->nextOnLight )
	{
		if( drawSurf->scissorRect.IsEmpty() )
		{
			continue;	// !@# FIXME: find out why this is sometimes being hit!
			// temporarily jump over the scissor and draw so the gl error callback doesn't get hit
		}

		if( !currentScissor.Equals( drawSurf->scissorRect ) && r_useScissor.GetBool() )
		{
			// RB: (0, 0) starts in the upper left corner compared to OpenGL!
			// convert light scissor to from GL coordinates to DX
			GL_Scissor( viewDef->viewport.x1 + drawSurf->scissorRect.x1,
						viewDef->viewport.y2 - drawSurf->scissorRect.y2,
						drawSurf->scissorRect.x2 + 1 - drawSurf->scissorRect.x1,
						drawSurf->scissorRect.y2 + 1 - drawSurf->scissorRect.y1 );

			currentScissor = drawSurf->scissorRect;
		}

		if( drawSurf->space != currentSpace )
		{
			idPlane localFogPlanes[4];
			if( inverseBaseLightProject == NULL )
			{
				RB_SetMVP( drawSurf->space->mvp );
				for( int i = 0; i < 4; i++ )
				{
					R_GlobalPlaneToLocal( drawSurf->space->modelMatrixRel, fogPlanes[i], localFogPlanes[i] );
				}
			}
			else
			{
				idRenderMatrix invProjectMVPMatrix;
				idRenderMatrix::Multiply( viewDef->worldSpace.mvp, *inverseBaseLightProject, invProjectMVPMatrix );
				RB_SetMVP( invProjectMVPMatrix );
				for( int i = 0; i < 4; i++ )
				{
					inverseBaseLightProject->InverseTransformPlane( fogPlanes[i], localFogPlanes[i], false );
				}
			}

			SetVertexParm( RENDERPARM_TEXGEN_0_S, localFogPlanes[0].ToFloatPtr() );
			SetVertexParm( RENDERPARM_TEXGEN_0_T, localFogPlanes[1].ToFloatPtr() );
			SetVertexParm( RENDERPARM_TEXGEN_1_T, localFogPlanes[2].ToFloatPtr() );
			SetVertexParm( RENDERPARM_TEXGEN_1_S, localFogPlanes[3].ToFloatPtr() );

			currentSpace = ( inverseBaseLightProject == NULL ) ? drawSurf->space : NULL;
		}

		if( drawSurf->jointCache )
		{
			renderProgManager.BindShader_FogSkinned();
		}
		else
		{
			renderProgManager.BindShader_Fog();
		}

		DrawElementsWithCounters( drawSurf );
	}
}

/*
==================
idRenderBackend::FogPass
==================
*/
void idRenderBackend::FogPass( const drawSurf_t* drawSurfs,  const drawSurf_t* drawSurfs2, const viewLight_t* vLight )
{
	renderLog.OpenBlock( vLight->lightShader->GetName(), colorCyan );

	// find the current color and density of the fog
	const idMaterial* lightShader = vLight->lightShader;
	const float* regs = vLight->shaderRegisters;
	// assume fog shaders have only a single stage
	const shaderStage_t* stage = lightShader->GetStage( 0 );

	idVec4 lightColor;
	lightColor[0] = regs[ stage->color.registers[0] ];
	lightColor[1] = regs[ stage->color.registers[1] ];
	lightColor[2] = regs[ stage->color.registers[2] ];
	lightColor[3] = regs[ stage->color.registers[3] ];

	GL_Color( lightColor );

	// calculate the falloff planes
	float a;

	// if they left the default value on, set a fog distance of 500
	if( lightColor[3] <= 1.0f )
	{
		a = -0.5f / DEFAULT_FOG_DISTANCE;
	}
	else
	{
		// otherwise, distance = alpha color
		a = -0.5f / lightColor[3];
	}

	// texture 0 is the falloff image
	GL_SelectTexture( 0 );
	globalImages->fogImage->Bind();

	// texture 1 is the entering plane fade correction
	GL_SelectTexture( 1 );
	globalImages->fogEnterImage->Bind();

	// S is based on the view origin, in the fog plane's relative frame
	const float s = vLight->fogPlane.Distance( R_RelativeEye( viewDef ) );

	const float FOG_SCALE = 0.001f;

	idPlane fogPlanes[4];

	// S-0
	fogPlanes[0][0] = a * viewDef->worldSpace.modelViewMatrix[0 * 4 + 2];
	fogPlanes[0][1] = a * viewDef->worldSpace.modelViewMatrix[1 * 4 + 2];
	fogPlanes[0][2] = a * viewDef->worldSpace.modelViewMatrix[2 * 4 + 2];
	fogPlanes[0][3] = a * viewDef->worldSpace.modelViewMatrix[3 * 4 + 2] + 0.5f;

	// T-0
	fogPlanes[1][0] = 0.0f;//a * backEnd.viewDef->worldSpace.modelViewMatrix[0*4+0];
	fogPlanes[1][1] = 0.0f;//a * backEnd.viewDef->worldSpace.modelViewMatrix[1*4+0];
	fogPlanes[1][2] = 0.0f;//a * backEnd.viewDef->worldSpace.modelViewMatrix[2*4+0];
	fogPlanes[1][3] = 0.5f;//a * backEnd.viewDef->worldSpace.modelViewMatrix[3*4+0] + 0.5f;

	// T-1 will get a texgen for the fade plane, which is always the "top" plane on unrotated lights
	fogPlanes[2][0] = FOG_SCALE * vLight->fogPlane[0];
	fogPlanes[2][1] = FOG_SCALE * vLight->fogPlane[1];
	fogPlanes[2][2] = FOG_SCALE * vLight->fogPlane[2];
	fogPlanes[2][3] = FOG_SCALE * vLight->fogPlane[3] + FOG_ENTER;

	// S-1
	fogPlanes[3][0] = 0.0f;
	fogPlanes[3][1] = 0.0f;
	fogPlanes[3][2] = 0.0f;
	fogPlanes[3][3] = FOG_SCALE * s + FOG_ENTER;

	// draw it
	GL_State( GLS_DEPTHMASK | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_EQUAL );
	T_BasicFog( drawSurfs, fogPlanes, NULL );
	T_BasicFog( drawSurfs2, fogPlanes, NULL );

	// the light frustum bounding planes aren't in the depth buffer, so use depthfunc_less instead
	// of depthfunc_equal
	GL_State( GLS_DEPTHMASK | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_LESS | GLS_CULL_BACKSIDED );

	zeroOneCubeSurface.space = &viewDef->worldSpace;
	zeroOneCubeSurface.scissorRect = viewDef->scissor;
	T_BasicFog( &zeroOneCubeSurface, fogPlanes, &vLight->inverseBaseLightProject );

	GL_State( ( glStateBits & ~( GLS_CULL_MASK ) ) | GLS_CULL_FRONTSIDED );

	GL_SelectTexture( 0 );

	renderProgManager.Unbind();

	renderLog.CloseBlock();
}

/*
==================
idRenderBackend::FogAllLights
==================
*/
void idRenderBackend::FogAllLights()
{
	if( r_skipFogLights.GetBool() || r_showOverDraw.GetInteger() != 0 || viewDef->viewLights == NULL
			|| viewDef->isXraySubview /* don't fog in xray mode*/ )
	{
		return;
	}

	//OPTICK_EVENT( "Render_FogAllLights" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_FogAllLights" );

	renderLog.OpenMainBlock( MRB_FOG_ALL_LIGHTS );
	renderLog.OpenBlock( "Render_FogAllLights", colorBlue );

	// force fog plane to recalculate
	currentSpace = NULL;

	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( vLight->lightShader->IsFogLight() )
		{
			// ---- TRACK V ( V5, D21, D29 ): a fog light the froxel fog took in this view is its medium now ----
			if( froxelFogLightsTaken && R_FroxelFogTookFogLight( viewDef, vLight ) )
			{
				pc.c_fogLightsFroxel++;
				continue;
			}
			pc.c_fogLightsFogPass++;
			// ---- END TRACK V ----
			FogPass( vLight->globalInteractions, vLight->localInteractions, vLight );
		}
		else if( vLight->lightShader->IsBlendLight() )
		{
			BlendLight( vLight->globalInteractions, vLight->localInteractions, vLight );
		}
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
}

bool idRenderBackend::MotionVectorsWanted() const
{
	if( !viewDef->viewEntitys )
	{
		// 3D views only
		return false;
	}

	// TRACK J ( WP-J32 ): in a scaled view TAA is what the frame decided ( R_SupersampleViewTaa ), not the cvar of now
	if( !R_SupersampleViewTaa( viewDef ) && r_motionBlur.GetInteger() <= 0 )
	{
		return false;
	}

	if( viewDef->isSubview )
	{
		return false;
	}

	// ---- TRACK J ( WP-J32 ): under SSAA alone the motion vectors' image is the window's size and nothing reads it ----
	if( !R_SupersampleTaaFits( viewDef ) )
	{
		return false;
	}
	// ---- END TRACK J ----

	if( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE ) )
	{
		return false;
	}

	return true;
}

static bool R_ClothHasObjectMotionVectors( const drawSurf_t* surf, const viewDef_t* viewDef )
{
	if( !r_objectMotionVectors.GetBool() || !backEnd.HasValidMotionHistory() || viewDef == NULL || !viewDef->isMainView )
	{
		return false;
	}
	if( surf == NULL || surf->gxBufferHandle == 0 || surf->space == NULL || !surf->space->hasPrevModelMatrix )
	{
		return false;
	}
	gxBufferBinding_t gb;
	if( !R_GxGetBuffer( surf->gxBufferHandle, gb ) )
	{
		return false;
	}
	return gb.hasPrevVertexBuffer && gb.prevVertexBuffer != nullptr;
}

/*
==================
idRenderBackend::DrawMotionVectorMask

TRACK J ( WP-J17 ): the hands and the weapon as alpha 0 in the picture, everything else 1, so the motion vectors leave
them out; into the bound framebuffer, from DrawMotionVectors, after the post-process stages, as before. A multisampled main
view draws it there too, into its resolved colour against its single-sampled prepass's depth ( phase B; phase A drew it
into the multisampled colour before the post-process stages, which could then overwrite it: the reviews' weapon-mask finding )
==================
*/
void idRenderBackend::DrawMotionVectorMask()
{
	// clear the alpha buffer
	GL_State( GLS_COLORMASK | GLS_DEPTHMASK );

	// draw only the hands + weapon into the alpha buffer so
	// we can avoid blurring them
	GL_State( GLS_COLORMASK | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS | GLS_CULL_TWOSIDED );
	GL_Color( 0, 0, 0, 1 );

	renderProgManager.BindShader_Color();

	currentSpace = NULL;
	RB_SetMVP( renderMatrix_fullscreen );

	DrawElementsWithCounters( &unitSquareSurface );

	// draw the hands + weapon with alpha 0
	GL_State( GLS_COLORMASK | GLS_DEPTHMASK );
	GL_Color( 0, 0, 0, 0 );

	GL_SelectTexture( 0 );
	globalImages->blackImage->Bind();
	currentSpace = NULL;

	drawSurf_t** drawSurfs = ( drawSurf_t** )&viewDef->drawSurfs[0];
	for( int surfNum = 0; surfNum < viewDef->numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[ surfNum ];

		if( !surf->space->weaponDepthHack && !( surf->space->skipMotionBlur && !R_ClothHasObjectMotionVectors( surf, viewDef ) ) && !surf->material->HasSubview() )//&& !surf->space->isGuiSurface )
		{
			// don't apply TAA to this object
			continue;
		}

		const idMaterial* shader = surf->material;
		if( shader->Coverage() == MC_TRANSLUCENT )
		{
			// muzzle flash, etc
			continue;
		}

		// set mvp matrix
		if( surf->space != currentSpace )
		{
			RB_SetMVP( surf->space->mvp );
			currentSpace = surf->space;
		}

		// this could just be a color, but we don't have a skinned color-only prog
		if( surf->jointCache )
		{
			renderProgManager.BindShader_TextureVertexColorSkinned();
		}
		else
		{
			renderProgManager.BindShader_TextureVertexColor();
		}

		// draw it solid
		DrawElementsWithCounters( surf );
	}

}

/*
==================
idRenderBackend::DrawMotionVectors
==================
*/
void idRenderBackend::DrawMotionVectors()
{
	// TRACK J ( WP-J17 ): the early outs are MotionVectorsWanted's, the weapon's mask DrawMotionVectorMask's
	if( !MotionVectorsWanted() )
	{
		return;
	}

	//OPTICK_EVENT( "Render_MotionVectors" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_MotionVectors" );

	renderLog.OpenMainBlock( MRB_MOTION_VECTORS );
	renderLog.OpenBlock( "Render_MotionVectors" );

	DrawMotionVectorMask();

	globalFramebuffers.taaMotionVectorsFBO->Bind();

	commandList->clearTextureFloat( globalImages->taaMotionVectorsImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 0.f ) );
	ResetGraphicsStateCache();

	// in stereo rendering, each eye needs to get a separate previous frame mvp
	int mvpIndex = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;

	// derive the matrix to go from current pixels to previous frame pixels
	// motionMatrix is written only where cameraMoved is set, and read only when it is
	bool cameraMoved = false;
	idRenderMatrix	motionMatrix;

	// only the player's main view keeps previous-frame state: the portal sky and GUI-world views
	// look through other cameras and would make every main view a cut
	if( viewDef->isMainView )
	{
		// the eye's translation since the previous frame, in double; with a relative MVP a pure
		// strafe leaves unjitteredMVP bit-identical and the whole motion is in d
		const idVec3d d = viewDef->renderOrigin - prevRenderOrigin[mvpIndex];

		if( viewHistoryCut )
		{
			// a camera cut or the first main view after a map load: the draw below is skipped and
			// TemporalAAPass resolves without history, then sets prevViewsValid again
			prevViewsValid = false;
		}
		else if( memcmp( &viewDef->worldSpace.unjitteredMVP[0][0], &prevMVP[mvpIndex][0][0], sizeof( idRenderMatrix ) ) != 0 || !d.IsZero() )
		{
			// Track A.5: _currentDepth was rasterized with jittered worldSpace.mvp; unproject with
			// its inverse so moving-camera motion vectors do not inherit subpixel jitter bias
			idRenderMatrix	inverseMVP;
			idRenderMatrix::Inverse( viewDef->worldSpace.mvp, inverseMVP );

			if( d.IsZero() )
			{
				// every frame at r_cameraRelative 0 ( both origins zero ): today's product, bit for bit
				idRenderMatrix::Multiply( prevMVP[mvpIndex], inverseMVP, motionMatrix );
			}
			else
			{
				// prevMVP takes points relative to the previous origin; T( d ) first moves a point relative
				// to this frame's origin there, so it sits on the right of prevMVP
				idRenderMatrix	translation;
				translation.Identity();
				translation[0][3] = float( d.x );
				translation[1][3] = float( d.y );
				translation[2][3] = float( d.z );

				idRenderMatrix	prevTranslatedMVP;
				idRenderMatrix::Multiply( prevMVP[mvpIndex], translation, prevTranslatedMVP );
				idRenderMatrix::Multiply( prevTranslatedMVP, inverseMVP, motionMatrix );
			}

			cameraMoved = true;
		}
	}

	// make sure rpWindowCoord is set even without post processing surfaces in the view
	int x = viewDef->viewport.x1;
	int y = viewDef->viewport.y1;
	int	w = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	int	h = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

	// window coord to 0.0 to 1.0 conversion
	float windowCoordParm[4];
	windowCoordParm[0] = 1.0f / w;
	windowCoordParm[1] = 1.0f / h;
	windowCoordParm[2] = w;
	windowCoordParm[3] = h;
	SetFragmentParm( RENDERPARM_WINDOWCOORD, windowCoordParm ); // rpWindowCoord

	// Track A.5: current TAA pixel jitter shift relative to unjittered screen coords
	// (matching prevJitterShiftPx = (-0.5*vw*p8, +0.5*vh*p9))
	const float p8 = viewDef->projectionMatrix[2 * 4 + 0];
	const float p9 = viewDef->projectionMatrix[2 * 4 + 1];
	const float jitterShiftX = -0.5f * float( w ) * p8;
	const float jitterShiftY = 0.5f * float( h ) * p9;
	float screenCorrectionParm[4];
	screenCorrectionParm[0] = jitterShiftX;
	screenCorrectionParm[1] = jitterShiftY;
	screenCorrectionParm[2] = jitterShiftX / float( w );
	screenCorrectionParm[3] = jitterShiftY / float( h );
	SetFragmentParm( RENDERPARM_SCREENCORRECTIONFACTOR, screenCorrectionParm ); // rpScreenCorrectionFactor

	if( r_taaMotionVectors.GetBool() && prevViewsValid && cameraMoved )
	{
		RB_SetMVP( motionMatrix );

		GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_CULL_TWOSIDED );

		renderProgManager.BindShader_MotionVectors();

		GL_SelectTexture( 0 );
		globalImages->currentRenderHDRImage->Bind();

		GL_SelectTexture( 1 );
		globalImages->currentDepthImage->Bind();

		DrawElementsWithCounters( &unitSquareSurface );
	}

	if( r_taaMotionVectors.GetBool() && r_objectMotionVectors.GetBool() && !viewHistoryCut && prevViewsValid && viewDef->isMainView )
	{
		DrawObjectMotionVectors();
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
}

// ---- Track A.5: per-object motion vectors (0: rigid, 1: skinned, 2: cloth dual-stream) ----

struct objectMotionVectorsCB_t
{
	idRenderMatrix	currMVP;
	idRenderMatrix	currUnjitteredMVP;
	idRenderMatrix	prevUnjitteredMVP;
	idVec4			viewportSize;		// xy = (w, h), zw = (1/w, 1/h)
	idVec4			pad[3];				// pad[0].xy = asuint(currJointVecOffset, prevJointVecOffset) for MV_MODE == 1
};
compile_time_assert( sizeof( objectMotionVectorsCB_t ) == 256 );

static const uint32_t OBJ_MV_MAX_CB_VERSIONS = 4096;

void idRenderBackend::ObjMvClearCaches()
{
	objMvSharedTried = false;
	objMvSharedFailed = false;
	objMvPS = nullptr;
	objMvCB = nullptr;
	objMvSimpleLayout = nullptr;
	objMvSimpleBindingSet = nullptr;
	objMvSkinnedLayout = nullptr;
	for( int m = 0; m < OBJ_MV_NUM_MODES; m++ )
	{
		objMvModeTried[m] = false;
		objMvModeFailed[m] = false;
		objMvVS[m] = nullptr;
		objMvInputLayout[m] = nullptr;
		for( int c = 0; c < 3; c++ )
		{
			objMvPipelines[m][c] = nullptr;
			objMvPipelineFailed[m][c] = false;
		}
	}
	for( int i = 0; i < OBJ_MV_MAX_SKINNED_BINDING_SETS; i++ )
	{
		objMvSkinnedBindings[i].currBuffer = nullptr;
		objMvSkinnedBindings[i].prevBuffer = nullptr;
		objMvSkinnedBindings[i].bindingSet = nullptr;
	}
	objMvNumSkinnedBindings = 0;
	objMvSkinnedNextEvict = 0;
	objMvPipelineTarget = NULL;
}

bool idRenderBackend::ObjMvEnsureShared()
{
	if( objMvSharedFailed )
	{
		return false;
	}
	if( objMvSharedTried )
	{
		return objMvPS != nullptr && objMvCB != nullptr;
	}
	objMvSharedTried = true;

	nvrhi::IDevice* device = deviceManager != nullptr ? deviceManager->GetDevice() : nullptr;
	if( device == nullptr )
	{
		objMvSharedFailed = true;
		return false;
	}

	const idList<shaderMacro_t> noMacros;
	const int psIdx = renderProgManager.FindOptionalShader( "builtin/post/object_motion_vectors", SHADER_STAGE_FRAGMENT, "", noMacros, true, LAYOUT_DRAW_VERT );
	objMvPS = ( psIdx >= 0 ) ? renderProgManager.GetShader( psIdx ) : nullptr;
	if( objMvPS == nullptr )
	{
		objMvSharedFailed = true;
		common->Warning( "Track A.5: object_motion_vectors pixel shader missing from blobs; per-object motion vectors disabled" );
		return false;
	}

	nvrhi::BufferDesc cbDesc;
	cbDesc.byteSize = sizeof( objectMotionVectorsCB_t );
	cbDesc.debugName = "ObjectMotionVectorsCB";
	cbDesc.isConstantBuffer = true;
	cbDesc.isVolatile = true;
	cbDesc.maxVersions = OBJ_MV_MAX_CB_VERSIONS * 4;
	objMvCB = device->createBuffer( cbDesc );
	if( objMvCB == nullptr )
	{
		objMvPS = nullptr;
		objMvSharedFailed = true;
		return false;
	}

	return true;
}

bool idRenderBackend::ObjMvEnsureMode( int mode )
{
	if( mode < 0 || mode >= OBJ_MV_NUM_MODES )
	{
		return false;
	}
	if( objMvModeFailed[mode] )
	{
		return false;
	}
	if( objMvModeTried[mode] )
	{
		if( mode == 1 )
		{
			return objMvVS[1] != nullptr && objMvInputLayout[1] != nullptr && objMvSkinnedLayout != nullptr;
		}
		return objMvVS[mode] != nullptr && objMvInputLayout[mode] != nullptr && objMvSimpleLayout != nullptr && objMvSimpleBindingSet != nullptr;
	}
	objMvModeTried[mode] = true;

	nvrhi::IDevice* device = deviceManager != nullptr ? deviceManager->GetDevice() : nullptr;
	if( device == nullptr || !ObjMvEnsureShared() )
	{
		objMvModeFailed[mode] = true;
		return false;
	}

	static const char* const modeSuffixes[OBJ_MV_NUM_MODES] = { "_mv0", "_mv1", "_mv2" };
	static const char* const modeDefs[OBJ_MV_NUM_MODES] = { "0", "1", "2" };
	const idList<shaderMacro_t> vsMacros = { { "MV_MODE", modeDefs[mode] } };
	const int vsIdx = renderProgManager.FindOptionalShader( "builtin/post/object_motion_vectors", SHADER_STAGE_VERTEX, modeSuffixes[mode], vsMacros, true, LAYOUT_DRAW_VERT );
	objMvVS[mode] = ( vsIdx >= 0 ) ? renderProgManager.GetShader( vsIdx ) : nullptr;
	if( objMvVS[mode] == nullptr )
	{
		objMvModeFailed[mode] = true;
		common->Warning( "Track A.5: object_motion_vectors vertex shader (MV_MODE=%d) missing from blobs", mode );
		return false;
	}

	if( mode == 0 )
	{
		static const nvrhi::VertexAttributeDesc rigidAttr = nvrhi::VertexAttributeDesc()
			.setName( "POSITION" )
			.setFormat( nvrhi::Format::RGB32_FLOAT )
			.setOffset( offsetof( idDrawVert, xyz ) )
			.setElementStride( sizeof( idDrawVert ) );
		objMvInputLayout[0] = device->createInputLayout( &rigidAttr, 1, objMvVS[0] );
	}
	else if( mode == 1 )
	{
		static const nvrhi::VertexAttributeDesc skinnedAttrs[2] =
		{
			nvrhi::VertexAttributeDesc()
				.setName( "POSITION" )
				.setFormat( nvrhi::Format::RGB32_FLOAT )
				.setOffset( offsetof( idDrawVert, xyz ) )
				.setElementStride( sizeof( idDrawVert ) ),
			nvrhi::VertexAttributeDesc()
				.setName( "COLOR" )
				.setArraySize( 2 )
				.setFormat( nvrhi::Format::RGBA8_UNORM )
				.setOffset( offsetof( idDrawVert, color ) )
				.setElementStride( sizeof( idDrawVert ) )
		};
		objMvInputLayout[1] = device->createInputLayout( skinnedAttrs, 2, objMvVS[1] );
	}
	else
	{
		static const nvrhi::VertexAttributeDesc clothAttrs[2] =
		{
			nvrhi::VertexAttributeDesc()
				.setName( "POSITION" )
				.setFormat( nvrhi::Format::RGB32_FLOAT )
				.setBufferIndex( 0 )
				.setOffset( offsetof( idDrawVert, xyz ) )
				.setElementStride( sizeof( idDrawVert ) ),
			nvrhi::VertexAttributeDesc()
				.setName( "TEXCOORD" )
				.setFormat( nvrhi::Format::RGB32_FLOAT )
				.setBufferIndex( 1 )
				.setOffset( offsetof( idDrawVert, xyz ) )
				.setElementStride( sizeof( idDrawVert ) )
		};
		objMvInputLayout[2] = device->createInputLayout( clothAttrs, 2, objMvVS[2] );
	}

	if( objMvInputLayout[mode] == nullptr )
	{
		objMvVS[mode] = nullptr;
		objMvModeFailed[mode] = true;
		return false;
	}

	if( mode == 1 )
	{
		if( objMvSkinnedLayout == nullptr )
		{
			nvrhi::BindingLayoutDesc layoutDesc;
			layoutDesc.visibility = nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel;
			layoutDesc.bindings =
			{
				nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 )
			};
			objMvSkinnedLayout = device->createBindingLayout( layoutDesc );
			if( objMvSkinnedLayout == nullptr )
			{
				objMvInputLayout[1] = nullptr;
				objMvVS[1] = nullptr;
				objMvModeFailed[1] = true;
				return false;
			}
		}
	}
	else
	{
		if( objMvSimpleLayout == nullptr )
		{
			nvrhi::BindingLayoutDesc layoutDesc;
			layoutDesc.visibility = nvrhi::ShaderType::Vertex | nvrhi::ShaderType::Pixel;
			layoutDesc.bindings =
			{
				nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 )
			};
			objMvSimpleLayout = device->createBindingLayout( layoutDesc );
		}
		if( objMvSimpleLayout != nullptr && objMvSimpleBindingSet == nullptr )
		{
			nvrhi::BindingSetDesc setDesc;
			setDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, objMvCB )
			};
			objMvSimpleBindingSet = device->createBindingSet( setDesc, objMvSimpleLayout );
		}
		if( objMvSimpleLayout == nullptr || objMvSimpleBindingSet == nullptr )
		{
			objMvInputLayout[mode] = nullptr;
			objMvVS[mode] = nullptr;
			objMvModeFailed[mode] = true;
			return false;
		}
	}

	return true;
}

nvrhi::IBindingSet* idRenderBackend::ObjMvGetSkinnedBindingSet( nvrhi::IBuffer* currJointBuf, nvrhi::IBuffer* prevJointBuf )
{
	if( currJointBuf == nullptr || prevJointBuf == nullptr || objMvSkinnedLayout == nullptr || objMvCB == nullptr )
	{
		return nullptr;
	}
	for( int i = 0; i < objMvNumSkinnedBindings; i++ )
	{
		if( objMvSkinnedBindings[i].currBuffer == currJointBuf && objMvSkinnedBindings[i].prevBuffer == prevJointBuf )
		{
			return objMvSkinnedBindings[i].bindingSet.Get();
		}
	}

	nvrhi::IDevice* device = deviceManager != nullptr ? deviceManager->GetDevice() : nullptr;
	if( device == nullptr )
	{
		return nullptr;
	}

	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 0, objMvCB ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, currJointBuf, nvrhi::Format::UNKNOWN, nvrhi::EntireBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, prevJointBuf, nvrhi::Format::UNKNOWN, nvrhi::EntireBuffer )
	};
	nvrhi::BindingSetHandle created = device->createBindingSet( setDesc, objMvSkinnedLayout );
	if( created == nullptr )
	{
		return nullptr;
	}

	int slot = 0;
	if( objMvNumSkinnedBindings < OBJ_MV_MAX_SKINNED_BINDING_SETS )
	{
		slot = objMvNumSkinnedBindings++;
	}
	else
	{
		slot = objMvSkinnedNextEvict;
		objMvSkinnedNextEvict = ( objMvSkinnedNextEvict + 1 ) % OBJ_MV_MAX_SKINNED_BINDING_SETS;
	}
	objMvSkinnedBindings[slot].currBuffer = currJointBuf;
	objMvSkinnedBindings[slot].prevBuffer = prevJointBuf;
	objMvSkinnedBindings[slot].bindingSet = created;
	return created.Get();
}

nvrhi::IGraphicsPipeline* idRenderBackend::ObjMvGetPipeline( int mode, int cullIdx, Framebuffer* target )
{
	if( target == NULL || mode < 0 || mode >= OBJ_MV_NUM_MODES || cullIdx < 0 || cullIdx >= 3 )
	{
		return nullptr;
	}
	if( objMvPipelineTarget != target )
	{
		for( int m = 0; m < OBJ_MV_NUM_MODES; m++ )
		{
			for( int c = 0; c < 3; c++ )
			{
				objMvPipelines[m][c] = nullptr;
				objMvPipelineFailed[m][c] = false;
			}
		}
		objMvPipelineTarget = target;
	}
	if( objMvPipelines[mode][cullIdx] != nullptr || objMvPipelineFailed[mode][cullIdx] )
	{
		return objMvPipelines[mode][cullIdx];
	}
	if( !ObjMvEnsureMode( mode ) )
	{
		objMvPipelineFailed[mode][cullIdx] = true;
		return nullptr;
	}

	nvrhi::IBindingLayout* layout = ( mode == 1 ) ? objMvSkinnedLayout.Get() : objMvSimpleLayout.Get();
	if( layout == nullptr || objMvInputLayout[mode] == nullptr || objMvVS[mode] == nullptr || objMvPS == nullptr )
	{
		objMvPipelineFailed[mode][cullIdx] = true;
		return nullptr;
	}

	nvrhi::GraphicsPipelineDesc desc;
	desc.bindingLayouts = { layout };
	desc.inputLayout = objMvInputLayout[mode];
	desc.VS = objMvVS[mode];
	desc.PS = objMvPS;
	desc.primType = nvrhi::PrimitiveType::TriangleList;
	desc.renderState.rasterState.setFrontCounterClockwise( true );
	desc.renderState.rasterState.setFillMode( nvrhi::RasterFillMode::Solid );
	desc.renderState.rasterState.enableScissor().enableDepthClip();
	if( cullIdx == 2 )
	{
		desc.renderState.rasterState.setCullNone();
	}
	else if( cullIdx == 1 )
	{
		desc.renderState.rasterState.setCullBack();
	}
	else
	{
		desc.renderState.rasterState.setCullFront();
	}
	desc.renderState.depthStencilState.depthTestEnable = true;
	desc.renderState.depthStencilState.depthWriteEnable = false;
	desc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Equal;
	desc.renderState.depthStencilState.stencilEnable = false;

	nvrhi::BlendState::RenderTarget blendTarget;
	blendTarget.disableBlend();
	blendTarget.setColorWriteMask( nvrhi::ColorMask::All );
	desc.renderState.blendState.setRenderTarget( 0, blendTarget );

	objMvPipelines[mode][cullIdx] = deviceManager->GetDevice()->createGraphicsPipeline( desc, target->GetApiObject() );
	if( objMvPipelines[mode][cullIdx] == nullptr )
	{
		objMvPipelineFailed[mode][cullIdx] = true;
		common->Warning( "Track A.5: failed to create object_motion_vectors pipeline (mode %d, cull %d)", mode, cullIdx );
	}
	return objMvPipelines[mode][cullIdx];
}

static bool R_IsEligibleMotionSurf( const drawSurf_t* surf, const viewDef_t* viewDef, int* outMode = NULL )
{
	if( surf == NULL || viewDef == NULL || surf->space == NULL || surf->space == &viewDef->worldSpace || surf->space->isGuiSurface )
	{
		return false;
	}
	if( !surf->space->hasPrevModelMatrix )
	{
		return false;
	}
	if( surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f )
	{
		return false;
	}
	const bool clothHasMv = R_ClothHasObjectMotionVectors( surf, viewDef );
	if( surf->space->skipMotionBlur && !clothHasMv )
	{
		return false;
	}
	if( ( surf->surfFlags & SURF_FLAG_PARTICLE_QUAD ) != 0 || surf->softParticle != 0 || surf->numIndexes <= 0 )
	{
		return false;
	}
	const idMaterial* shader = surf->material;
	if( shader == NULL )
	{
		return false;
	}
	const materialCoverage_t cov = shader->Coverage();
	if( cov == MC_TRANSLUCENT )
	{
		return false;
	}
	if( cov == MC_PERFORATED && shader->TestMaterialFlag( MF_POLYGONOFFSET ) )
	{
		return false;
	}
	if( shader->GetSort() == SS_SUBVIEW || shader->HasSubview() || shader->Deform() != DFRM_NONE || shader->IsPortalSky() )
	{
		return false;
	}

	int mode = -1;
	if( surf->gxBufferHandle != 0 )
	{
		if( !clothHasMv )
		{
			return false;
		}
		mode = 2;
	}
	else if( surf->jointCache != 0 )
	{
		if( surf->space->prevJointCache == 0 || !surf->space->skinMotionChanged )
		{
			return false;
		}
		mode = 1;
	}
	else
	{
		if( !surf->space->rigidMotionChanged )
		{
			return false;
		}
		mode = 0;
	}

	if( outMode != NULL )
	{
		*outMode = mode;
	}
	return true;
}

static bool R_ComputeObjMvScissor( const viewDef_t* viewDef, const idScreenRect& rect, nvrhi::Rect& outRect )
{
	const int vx1 = viewDef->viewport.x1;
	const int vy1 = viewDef->viewport.y1;
	const int vx2 = viewDef->viewport.x2 + 1;
	const int vy2 = viewDef->viewport.y2 + 1;

	int sx1 = vx1 + viewDef->scissor.x1;
	int sy1 = viewDef->viewport.y2 - viewDef->scissor.y2;
	int sx2 = sx1 + ( viewDef->scissor.x2 + 1 - viewDef->scissor.x1 );
	int sy2 = sy1 + ( viewDef->scissor.y2 + 1 - viewDef->scissor.y1 );

	if( r_useScissor.GetBool() && !rect.IsEmpty() )
	{
		const int rsx1 = vx1 + rect.x1;
		const int rsy1 = viewDef->viewport.y2 - rect.y2;
		const int rsx2 = rsx1 + ( rect.x2 + 1 - rect.x1 );
		const int rsy2 = rsy1 + ( rect.y2 + 1 - rect.y1 );
		sx1 = Max( sx1, rsx1 );
		sy1 = Max( sy1, rsy1 );
		sx2 = Min( sx2, rsx2 );
		sy2 = Min( sy2, rsy2 );
	}

	sx1 = Max( sx1, vx1 );
	sy1 = Max( sy1, vy1 );
	sx2 = Min( sx2, vx2 );
	sy2 = Min( sy2, vy2 );
	if( sx1 >= sx2 || sy1 >= sy2 )
	{
		return false;
	}

	outRect = nvrhi::Rect( sx1, sx2, sy1, sy2 );
	return true;
}

void idRenderBackend::DrawObjectMotionVectors()
{
	Framebuffer* target = globalFramebuffers.taaMotionVectorsDepthFBO;
	if( target == NULL || viewDef == NULL || viewDef->drawSurfs == NULL || viewDef->numDrawSurfs <= 0 )
	{
		return;
	}

	const int mvpIndex = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
	const int w = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int h = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;
	if( w <= 0 || h <= 0 )
	{
		return;
	}

	const nvrhi::Viewport viewport( ( float )viewDef->viewport.x1, ( float )( viewDef->viewport.x2 + 1 ),
									( float )viewDef->viewport.y1, ( float )( viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );

	bool passStarted = false;
	uint32_t cbWrites = 0;
	const viewEntity_t* lastSpace = NULL;
	int lastCbMode = -1;
	vertCacheHandle_t lastCurrJointCache = 0;
	vertCacheHandle_t lastPrevJointCache = 0;
	nvrhi::IGraphicsPipeline* lastPipeline = nullptr;
	nvrhi::IBindingSet* lastBindingSet = nullptr;
	nvrhi::IBuffer* lastVB = nullptr;
	uint lastVBOffset = 0;
	nvrhi::IBuffer* lastPrevVB = nullptr;
	uint lastPrevVBOffset = 0;
	nvrhi::IBuffer* lastIB = nullptr;
	nvrhi::Format lastIndexFormat = nvrhi::Format::R16_UINT;
	nvrhi::Rect lastScissor( 0, 0, 0, 0 );

	const drawSurf_t* const* drawSurfs = ( const drawSurf_t* const* )&viewDef->drawSurfs[0];
	for( int surfNum = 0; surfNum < viewDef->numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[surfNum];
		int mode = -1;
		if( !R_IsEligibleMotionSurf( surf, viewDef, &mode ) )
		{
			continue;
		}

		nvrhi::Rect scissorRect( 0, 0, 0, 0 );
		if( !R_ComputeObjMvScissor( viewDef, surf->scissorRect, scissorRect ) )
		{
			continue;
		}

		nvrhi::IBuffer* vb = nullptr;
		nvrhi::IBuffer* prevVB = nullptr;
		nvrhi::IBuffer* ib = nullptr;
		uint vertOffset = 0;
		uint indexOffset = 0;
		uint vbOffset = 0;
		uint prevVBOffset = 0;
		nvrhi::Format indexFormat = nvrhi::Format::R16_UINT;
		if( mode == 2 )
		{
			gxBufferBinding_t gb;
			if( !R_GxGetBuffer( surf->gxBufferHandle, gb ) || !gb.hasPrevVertexBuffer
					|| gb.vertexBuffer.Get() == nullptr || gb.prevVertexBuffer.Get() == nullptr
					|| gb.indexBuffer.Get() == nullptr || gb.vertexStride != sizeof( idDrawVert ) )
			{
				continue;
			}
			vb = gb.vertexBuffer.Get();
			vertOffset = gb.vertexOffset;
			vbOffset = vertOffset;
			prevVB = gb.prevVertexBuffer.Get();
			prevVBOffset = gb.prevVertexOffset;
			ib = gb.indexBuffer.Get();
			indexOffset = gb.indexOffset;
			indexFormat = gb.index32Bit ? nvrhi::Format::R32_UINT : nvrhi::Format::R16_UINT;
		}
		else
		{
			if( !ResolveDrawSurfBuffers( surf, vb, vertOffset, ib, indexOffset, indexFormat ) || vb == nullptr || ib == nullptr )
			{
				continue;
			}
		}

		nvrhi::IBuffer* currJointBuf = nullptr;
		nvrhi::IBuffer* prevJointBuf = nullptr;
		uint currJointOffset = 0;
		uint prevJointOffset = 0;
		if( mode == 1 )
		{
			if( !ResolveJointBufferHandle( surf->jointCache, currJointBuf, currJointOffset )
					|| !ResolveJointBufferHandle( surf->space->prevJointCache, prevJointBuf, prevJointOffset ) )
			{
				continue;
			}
		}

		if( !ObjMvEnsureShared() )
		{
			if( passStarted )
			{
				globalFramebuffers.taaMotionVectorsFBO->Bind();
				ResetGraphicsStateCache();
				renderLog.CloseBlock();
			}
			return;
		}

		int cullIdx = 0;
		switch( surf->material->GetCullType() )
		{
			case CT_TWO_SIDED:
				cullIdx = 2;
				break;
			case CT_BACK_SIDED:
				cullIdx = 1;
				break;
			case CT_FRONT_SIDED:
			default:
				cullIdx = 0;
				break;
		}
		nvrhi::IGraphicsPipeline* pipeline = ObjMvGetPipeline( mode, cullIdx, target );
		if( pipeline == nullptr )
		{
			continue;
		}

		nvrhi::IBindingSet* bindingSet = ( mode == 1 ) ? ObjMvGetSkinnedBindingSet( currJointBuf, prevJointBuf ) : objMvSimpleBindingSet.Get();
		if( bindingSet == nullptr )
		{
			continue;
		}

		const bool needCbUpdate = ( surf->space != lastSpace )
								  || ( mode == 1 && ( lastCbMode != 1 || surf->jointCache != lastCurrJointCache || surf->space->prevJointCache != lastPrevJointCache ) );
		if( needCbUpdate && cbWrites >= OBJ_MV_MAX_CB_VERSIONS )
		{
			break;
		}

		if( !passStarted )
		{
			renderLog.OpenBlock( "Render_ObjectMotionVectors" );
			target->Bind();
			ResetGraphicsStateCache();
			passStarted = true;
		}

		if( needCbUpdate )
		{
			const viewEntity_t* space = surf->space;
			float prevModelRel[16];
			memcpy( prevModelRel, space->prevModelMatrix, sizeof( prevModelRel ) );
			if( !prevRenderOrigin[mvpIndex].IsZero() )
			{
				prevModelRel[3 * 4 + 0] = float( double( prevModelRel[3 * 4 + 0] ) - prevRenderOrigin[mvpIndex].x );
				prevModelRel[3 * 4 + 1] = float( double( prevModelRel[3 * 4 + 1] ) - prevRenderOrigin[mvpIndex].y );
				prevModelRel[3 * 4 + 2] = float( double( prevModelRel[3 * 4 + 2] ) - prevRenderOrigin[mvpIndex].z );
			}
			idRenderMatrix prevModelRow;
			idRenderMatrix::Transpose( *( const idRenderMatrix* )prevModelRel, prevModelRow );

			objectMotionVectorsCB_t cb = {};
			cb.currMVP = space->mvp;
			cb.currUnjitteredMVP = space->unjitteredMVP;
			idRenderMatrix::Multiply( prevMVP[mvpIndex], prevModelRow, cb.prevUnjitteredMVP );
			cb.viewportSize.Set( float( w ), float( h ), 1.0f / float( w ), 1.0f / float( h ) );
			if( mode == 1 )
			{
				const uint32_t currVecOff = static_cast<uint32_t>( currJointOffset / sizeof( idVec4 ) );
				const uint32_t prevVecOff = static_cast<uint32_t>( prevJointOffset / sizeof( idVec4 ) );
				memcpy( &cb.pad[0].x, &currVecOff, sizeof( currVecOff ) );
				memcpy( &cb.pad[0].y, &prevVecOff, sizeof( prevVecOff ) );
				lastCurrJointCache = surf->jointCache;
				lastPrevJointCache = space->prevJointCache;
			}
			else
			{
				lastCurrJointCache = 0;
				lastPrevJointCache = 0;
			}
			commandList->writeBuffer( objMvCB, &cb, sizeof( cb ) );

			cbWrites++;
			lastSpace = space;
			lastCbMode = mode;
		}

		if( needCbUpdate || pipeline != lastPipeline || bindingSet != lastBindingSet || vb != lastVB || vbOffset != lastVBOffset
				|| prevVB != lastPrevVB || prevVBOffset != lastPrevVBOffset || ib != lastIB || indexFormat != lastIndexFormat || scissorRect != lastScissor )
		{
			nvrhi::GraphicsState state = {};
			state.indexBuffer = { ib, indexFormat, 0 };
			if( mode == 2 )
			{
				state.vertexBuffers = { { vb, 0, vbOffset }, { prevVB, 1, prevVBOffset } };
			}
			else
			{
				state.vertexBuffers = { { vb, 0, 0 } };
			}
			state.pipeline = pipeline;
			state.framebuffer = target->GetApiObject();
			state.bindings = { bindingSet };
			state.viewport.addViewport( viewport );
			state.viewport.addScissorRect( scissorRect );
			commandList->setGraphicsState( state );

			lastPipeline = pipeline;
			lastBindingSet = bindingSet;
			lastVB = vb;
			lastVBOffset = vbOffset;
			lastPrevVB = prevVB;
			lastPrevVBOffset = prevVBOffset;
			lastIB = ib;
			lastIndexFormat = indexFormat;
			lastScissor = scissorRect;
		}

		const uint indexStride = ( indexFormat == nvrhi::Format::R32_UINT ) ? 4u : ( uint )sizeof( triIndex_t );
		nvrhi::DrawArguments args;
		args.instanceCount = 1;
		args.startVertexLocation = ( mode == 2 ) ? 0u : ( vertOffset / sizeof( idDrawVert ) );
		args.startIndexLocation = indexOffset / indexStride;
		args.vertexCount = surf->numIndexes;
		commandList->drawIndexed( args );
		if( concurrencyStats )
		{
			pc.passDraws[currentPass]++;
		}
	}

	if( passStarted )
	{
		globalFramebuffers.taaMotionVectorsFBO->Bind();
		ResetGraphicsStateCache();
		renderLog.CloseBlock();
	}
}
// ---- END Track A.5 ----

void idRenderBackend::TemporalAAPass( const viewDef_t* _viewDef )
{
	// if we are just doing 2D rendering, no need for HDR TAA
	if( viewDef->viewEntitys == NULL )
	{
		return;
	}

	// TRACK J ( WP-J32 ): in a scaled view TAA is what the frame decided ( R_SupersampleViewTaa ), not the cvar of now
	if( !R_SupersampleViewTaa( viewDef ) )
	{
		return;
	}

	if( viewDef->isSubview )
	{
		return;
	}

	if( viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE | RDF_PORTALSKY ) )
	{
		return;
	}

	// ---- TRACK J ( WP-J32 ): TAA's images are the window's size under SSAA alone; a frame made under SSAA and drawn after
	// the cvar turned TAA on runs none ( the next frame's resize gives TAA its images ) ----
	if( !R_SupersampleTaaFits( viewDef ) )
	{
		return;
	}
	// ---- END TRACK J ----

	//OPTICK_EVENT( "Render_TemporalAA" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_TemporalAA" );

	renderLog.OpenMainBlock( MRB_TAA );
	renderLog.OpenBlock( "Render_TemporalAA" );

	TemporalAntiAliasingParameters params =
	{
		r_taaNewFrameWeight.GetFloat(),
		r_taaClampingFactor.GetFloat(),
		r_taaMaxRadiance.GetFloat(),
		r_taaEnableHistoryClamping.GetBool()
	};
	// ---- TAA REPAIR ----
	params.motionFrameWeight = r_taaMotionFrameWeight.GetFloat();
	params.clampTakesCenter = r_taaClampCenter.GetBool();
	params.fiveHistoryTaps = r_taaHistoryTaps.GetInteger() <= 5;
	params.sharpen = r_taaSharpen.GetFloat();
	// ---- END TAA REPAIR ----
	// ---- TRACK J ( WP-J32 ): TAA sharpens the render pixel and the shrink averages part of that away, so in a scaled view
	// the strength is r_taaSharpen times the factor's number ( R_SupersampleSharpenScale: 1.9 at 1.5 an axis, 1 at 2 );
	// every other view takes r_taaSharpen itself ----
	if( R_ViewIsScaled( _viewDef ) )
	{
		params.sharpen *= R_SupersampleSharpenScale( _viewDef->superSample );
	}
	// ---- END TRACK J ----
	// Wave 5B (M6): fuse _ssrColor mips 0..3 into TAA resolve when eligible; drop cached binding sets if _ssrColor was released
	nvrhi::ITexture* ssrColorTex = ( ssrPass != NULL ) ? ssrPass->GetColor() : NULL;
	if( ssrColorTex == NULL )
	{
		taaPass->ClearSsrCache();
	}
	const bool taaWillFuseSsr = CanFuseSsrColor( globalImages->taaResolvedImage->GetTextureHandle(), _viewDef );
	const bool fusedSsr = taaPass->TemporalResolve( commandList, params, prevViewsValid, _viewDef, taaWillFuseSsr ? ssrColorTex : NULL );
	if( fusedSsr )
	{
		ssrColorPrebuiltMips = 4;
	}
	prevViewsValid = true;
	taaResolvedThisView = true;		// TRACK J ( WP-J32 ): the shrink reads _taaResolved

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
	ResetGraphicsStateCache();
}

/*
==================
idRenderBackend::SupersampleShrink

TRACK J ( WP-J32 ): a scaled view's shrink ( SupersamplePass.h ), from TAA's output where TAA resolved this view and
from the scene's frame otherwise ( SSAA alone ). The glow mask is shrunk where the bloom's gate reads one ( a view under
the gate in which a stage wrote it ); the depth's two levels wherever the bloom serves the view and the Hi-Z exists, gated
or not, so the weapon rule and the distance tail hold under the open gate too. From here the view's bloom reads the
shrink's images ( ssBloomView ); where no stage wrote a mask the bloom clears the shrink's, as it clears the scene's
==================
*/
nvrhi::ITexture* idRenderBackend::SupersampleShrink( const viewDef_t* _viewDef )
{
	if( supersamplePass == NULL || !supersamplePass->IsValid() )
	{
		return NULL;
	}

	nvrhi::ITexture* frame = taaResolvedThisView ? globalImages->taaResolvedImage->GetTextureHandle().Get() : globalImages->currentRenderHDRImage->GetTextureHandle().Get();

	// the view's bloom, as the tonemap's block decides it
	const bool bloomView = ( bloomPass != NULL ) && BloomPass::WantedForView( _viewDef );
	uint32 flags = 0;
	if( bloomView && glowGateView && glowMaskWritten )
	{
		flags |= SUPERSAMPLE_SHRINK_MASK;
	}
	if( bloomView && R_UseHiZ() )
	{
		flags |= SUPERSAMPLE_SHRINK_DEPTH;
	}

	OPTICK_GPU_EVENT( "Render_SupersampleShrink" );
	// the shrink's own GPU timer ( the map rows' gpuSupersample ), named at its close as the tonemap's is
	renderLog.OpenMainBlock( MRB_SUPERSAMPLE );
	renderLog.OpenBlock( "Render_SupersampleShrink", colorBlue );
	const bool shrunk = supersamplePass->Shrink( commandList, _viewDef, frame, globalImages->glowMaskImage->GetTextureHandle(), globalImages->hierarchicalZbufferImage->GetTextureHandle(), flags );
	renderLog.CloseBlock();
	renderLog.CloseMainBlock( MRB_SUPERSAMPLE );
	ResetGraphicsStateCache();
	if( !shrunk )
	{
		return NULL;
	}

	if( bloomView )
	{
		ssBloomView = true;
		ssBloomMask = supersamplePass->GetMask();
		ssBloomDepth = ( flags & SUPERSAMPLE_SHRINK_DEPTH ) ? supersamplePass->GetDepth() : NULL;
	}
	return supersamplePass->GetColor();
}

/*
==================
idRenderBackend::SupersampleBlitDown

TRACK J ( WP-J32 ): the fallback where the shrink could not run. The view's frame ( TAA's output, or the scene's frame )
is copied by a plain filtered blit from its viewport in the render-size image to its place in the window in
_currentRender, which is the window's size and free at this point ( a scaled view's copies of the screen went to the
scene's copy ): the picture is whole, softer than the shrink's, and the tonemap reads it there. The bloom is left out of
the view, since its inputs are the shrink's
==================
*/
nvrhi::ITexture* idRenderBackend::SupersampleBlitDown( const viewDef_t* _viewDef )
{
	nvrhi::ITexture* frame = taaResolvedThisView ? globalImages->taaResolvedImage->GetTextureHandle().Get() : globalImages->currentRenderHDRImage->GetTextureHandle().Get();
	const nvrhi::TextureDesc& frameDesc = frame->getDesc();
	const idScreenRect& src = _viewDef->viewport;
	const idScreenRect& dst = _viewDef->windowRect;

	renderLog.OpenBlock( "Render_SupersampleBlitDown", colorBlue );
	BlitParameters blitParms;
	blitParms.sourceTexture = frame;
	blitParms.sourceBox = idVec4( src.x1 / ( float )frameDesc.width, src.y1 / ( float )frameDesc.height,
								  ( src.x2 - src.x1 + 1 ) / ( float )frameDesc.width, ( src.y2 - src.y1 + 1 ) / ( float )frameDesc.height );
	blitParms.targetFramebuffer = globalFramebuffers.postProcFBO->GetApiObject();
	blitParms.targetViewport = nvrhi::Viewport( ( float )dst.x1, ( float )( dst.x2 + 1 ), ( float )dst.y1, ( float )( dst.y2 + 1 ), 0.0f, 1.0f );
	commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
	renderLog.CloseBlock();
	ResetGraphicsStateCache();
	return globalImages->currentRenderImage->GetTextureHandle().Get();
}

// ---- TRACK K ( WP-K4 ): what the reflections' trace reads ( Passes/SsrPass.h ) ----
extern idCVar r_ssr;
extern idCVar r_ssrDebug;
extern idCVar r_ssrDebugLevel;
extern idCVar r_ssrIdleSkip;		// K5b, form A
extern idCVar r_ssrTestColorOwed;	// TRACK K ( bloodcost ): a gate of the owed levels
extern idCVar r_ssrTestScrub;
extern idCVar r_pprRays;			// planar floors from the ray-traced fill alone ( 2026-12-13 ): Passes/SsrRtPass.cpp
extern idCVar r_ssrRays;			// a test ( 2026-12-13 ): ssr surfaces from the fill alone: Passes/SsrRtPass.cpp

bool idRenderBackend::SsrUsesPlanarRays( const viewDef_t* _viewDef ) const
{
	return r_pprRays.GetInteger() > 0 && r_ssrRtDebug.GetInteger() == 0
		   && pprOpaqueView && pprPass != NULL && pprPass->IsValid() && _viewDef != NULL && _viewDef->pprView != NULL && _viewDef->pprView->numOpaquePlanes > 0
		   && ssrRtPass != nullptr && r_ssrRtFallback.GetBool() && ssrRtPass->IsValid() && !r_ssrTestHitPosition.GetBool() && _viewDef->ssrRtView != NULL;
}

bool idRenderBackend::SsrUsesAllRays( const viewDef_t* _viewDef ) const
{
	return r_ssrRays.GetBool() && r_ssrRtDebug.GetInteger() == 0 && ssrView && ssrPass != NULL && !ssrPass->Sleeping()
		   && ssrRtPass != nullptr && r_ssrRtFallback.GetBool() && ssrRtPass->IsValid() && !r_ssrTestHitPosition.GetBool() && _viewDef != NULL && _viewDef->ssrRtView != NULL;
}

bool idRenderBackend::SsrWantsWholeColorChain( const viewDef_t* _viewDef ) const
{
	const bool needSsr = ssrView && !SsrUsesAllRays( _viewDef );
	// RT screen bounce only consumes the color chain when needSsr already requests it
	const bool needBloodMips = ( _viewDef != NULL && r_useSSR.GetBool() && ( ( _viewDef->ssrBlood && r_specularAA.GetBool() ) || _viewDef->ssrGlass ) );
	return ( ( needSsr || pprWantPrevColor || needBloodMips ) && !r_ssrTestColorOwed.GetBool() )
		   || ( ssrPass != NULL && ssrPass->DumpArmed() );
}

/*
==================
idRenderBackend::SsrViewBegin

At the start of every view: whether it records the reflections' inputs ( ssrView ) and whether an ssrCensus takes it.
Only the main view of a 3D frame that is not a capture, not drawn into a texture and has the Hi-Z can; of those, ssrView
asks r_ssr and a surface of a material with the keyword "ssr" in the view ( viewDef_t::ssrSurfaces ). Every other view
records nothing of track K and its frame is r_ssr 0's. A main view that does not build the chain breaks the chain's link to
the next frame, and so does a map load
==================
*/
void idRenderBackend::SsrViewBegin( const viewDef_t* _viewDef, bool is3D )
{
	// review K-b, stage 2, 4: a map load whose frame captured no portal sky drops the last map's sky picture ( black until the
	// first capture of this map )
	if( is3D && _viewDef->isMainView && !_viewDef->isSubview && _viewDef->invalidateHistory && !portalSkyCaptured )
	{
		portalSkyValid = false;
	}
	ssrView = false;
	ssrRtDebugOverlay = false;
	ssrCensusView = false;
	ssrRoughSurf = false;
	ssrChainView = false;		// WP-K6
	ssrWantColorChain = false;
	ssrBloodChain = NULL;		// WP-K6
	ssrColorCapturedPreTrans = false;
	pprPrevCapturedPreTrans = false;
	pprOpaqueView = false;		// WP-PPR1
	pprWantPrevColor = false;
	pprTranslucentView = false;	// WP-PPR2
	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	refractSceneTex = NULL;
	refractFrostTex = NULL;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();
	if( ssrPass == NULL || !ssrPass->IsValid() )
	{
		if( pprPass != NULL )
		{
			pprPass->InvalidatePrevColor();
		}
		return;
	}
	// read-backs are read three frames after their copy, in any view ( a menu does not hold them )
	ssrPass->Poll( tr.frameCount );
	const bool mainView = is3D && _viewDef->isMainView && !_viewDef->isSubview;
	if( !mainView )
	{
		return;
	}
	// every main 3D view counts a frame for the chain's link ( ColorValidFor ); one that cannot make the chain, a camera
	// cut and a map load break the link ( Neon's review, 2 )
	ssrFrameIndex++;
	const bool eligible = _viewDef->targetRender == NULL && !( _viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT ) )
						  && R_UseHiZ() && r_renderMode.GetInteger() == RENDERMODE_DOOM;
	if( !eligible || viewHistoryCut || _viewDef->invalidateHistory )
	{
		ssrPass->InvalidateColor();
		if( pprPass != NULL )
		{
			pprPass->InvalidatePrevColor();
		}
	}
	// K5b: the first main view after a map load that would trace nothing lets the pass's images go ( a map without a tagged
	// surface holds none of them ); the next view that traces makes them again
	// WP-K6: a view whose blood stage reads the chain builds it ( the pyramid and the chain; no trace, no resolve )
	const bool bloodView = _viewDef->ssrBlood && r_useSSR.GetBool();
	const bool glassView = _viewDef->ssrGlass && r_useSSR.GetBool();
	const bool hasPprOpaque = r_ppr.GetBool() && pprPass != NULL && pprPass->IsValid()
							  && _viewDef->pprView != NULL && _viewDef->pprView->numOpaquePlanes > 0;
	const bool hasPprTrans = r_ppr.GetBool() && pprPass != NULL && pprPass->IsValid()
							 && _viewDef->pprView != NULL && _viewDef->pprView->numTranslucentPlanes > 0;
	if( _viewDef->invalidateHistory && !( eligible && ( ( r_ssr.GetBool() && ( _viewDef->ssrSurfaces || bloodView || glassView ) ) || hasPprOpaque ) ) )
	{
		ssrPass->ReleaseImages();
	}
	if( _viewDef->invalidateHistory && pprPass != NULL )
	{
		if( !( eligible && hasPprOpaque ) )
		{
			pprPass->ReleaseOpaqueImages();
		}
		if( !( eligible && hasPprTrans ) )
		{
			pprPass->ReleaseTranslucentImages();
		}
	}
	if( !eligible )
	{
		if( pprPass != NULL )
		{
			pprPass->UpdateOpaqueHysteresis( false );
		}
		ssrPass->UpdateHysteresis( false, false );
		return;
	}
	ssrView = r_ssr.GetBool() && _viewDef->ssrSurfaces;
	// TRACK K ( WP-K5 ): a device that cannot write the chain traces nothing, so it binds no twin and bounds no weight ( Neon's review, 1 )
	ssrView = ssrView && ssrPass->ColorSupported();
	pprOpaqueView = hasPprOpaque && ssrPass->ColorSupported();
	pprTranslucentView = hasPprTrans;
	ssrChainView = ssrView || pprOpaqueView || ( r_ssr.GetBool() && ( bloodView || glassView ) && ssrPass->ColorSupported() );	// WP-K6 / WP-PPR1
	// K5b, form A ( r_ssrIdleSkip ): whether this view sleeps, from the last count read back; WP-K6: never with blood or glass SSR in
	// view, whose stage needs the chain every frame
	if( ssrView )
	{
		ssrPass->DecideSleep( r_ssrIdleSkip.GetBool() && !bloodView && !glassView && !pprOpaqueView );
	}
	else
	{
		// WP-K6: a blood-only or glass-only view is awake. Review K-b ( Neon 8.2 ): so is a view without a tagged surface: a count of 0 read in
		// a rough room no longer holds the pass asleep through untagged rooms into the next smooth one
		ssrPass->DecideSleep( false );
	}
	// a dump waits for a view that makes the images; a main view without a tagged surface ends it ( Neon's check )
	if( !ssrView && ssrPass->DumpArmed() )
	{
		common->Printf( "ssrDump: no material with the keyword ssr in this view ( r_ssr %i ); nothing dumped\n", r_ssr.GetInteger() );
		SsrPass::CancelDump();
	}
	const bool pprRaysView = SsrUsesPlanarRays( _viewDef );
	const bool ssrRaysView = SsrUsesAllRays( _viewDef );
	const bool bloodChain = r_ssr.GetBool() && bloodView && ssrPass->ColorSupported();
	const bool glassChain = r_ssr.GetBool() && glassView && ssrPass->ColorSupported();
	const bool needSsrDepthPyramid = ( ssrView && ( !ssrRaysView || ssrPass->DumpArmed() ) ) || ( pprOpaqueView && !pprRaysView );
	pprWantPrevColor = pprOpaqueView && !pprRaysView;
	ssrWantColorChain = ( ssrView && !ssrRaysView ) || pprWantPrevColor || bloodChain || glassChain || ( ssrChainView && ssrPass->DumpArmed() );
	if( _viewDef->invalidateHistory )
	{
		if( pprPass != NULL && !pprWantPrevColor )
		{
			pprPass->ReleaseOpaqueImages();
		}
		if( !ssrWantColorChain )
		{
			ssrPass->ReleaseColorImages();
		}
		if( !needSsrDepthPyramid )
		{
			ssrPass->ReleaseDepthImages();
		}
	}
	if( pprPass != NULL )
	{
		pprPass->UpdateOpaqueHysteresis( pprWantPrevColor );
	}
	ssrPass->UpdateHysteresis( ssrWantColorChain, needSsrDepthPyramid );
	// WP-K6: the HUD's SSR row ( the main view's state )
	{
		const nvrhi::TextureDesc& hiZDesc = globalImages->hierarchicalZbufferImage->GetTextureHandle()->getDesc();
		pc.c_ssrView = ssrView ? 2 : ( ssrChainView ? 1 : 0 );
		pc.c_ssrChainValid = ssrPass->ColorValidFor( ssrFrameIndex, hiZDesc.width, hiZDesc.height ) ? 1 : 0;
		pc.c_ssrImageKiB = ( int )( ssrPass->HeldBytes() / 1024 );
		pc.c_ssrColorPreTrans = 0;
	}
	ssrCensusView = ssrPass->CensusArmed();
}

/*
==================
idRenderBackend::SsrFrameTexture

The render-size picture the view's shrink or tonemap reads: TAA's output where TAA resolved this view ( the shrink's rule,
SupersampleShrink; the tonemap's R_UseTemporalAA() agrees in every view TAA runs in ), else _currentRenderHDR, which a
multisampled view's colour resolve has written by then ( Neon's design read, A )
==================
*/
nvrhi::ITexture* idRenderBackend::SsrFrameTexture( const viewDef_t* _viewDef ) const
{
	return taaResolvedThisView ? globalImages->taaResolvedImage->GetTextureHandle().Get() : globalImages->currentRenderHDRImage->GetTextureHandle().Get();
}

/*
==================
idRenderBackend::SsrViewEnd

After TAA, before the shrink and the tonemap: the colour chain from the picture they read, for the next frame's trace;
then a pending ssrDump copies its images
==================
*/
void idRenderBackend::SsrViewEnd( const viewDef_t* _viewDef )
{
	// every other view leaves the chain as it is: a main view without it counts a frame ( SsrViewBegin ), which ColorValidFor
	// sees; subviews and 2D views between do not. WP-K6: a blood view builds it too
	if( !ssrWantColorChain && !pprWantPrevColor && !( ssrChainView && ssrPass != NULL && ssrPass->DumpArmed() ) )
	{
		return;
	}
	// K5b, form A: asleep, the chain waits ( the view after the wake finds it stale and draws the probe one frame more )
	if( ssrPass->Sleeping() )
	{
		ssrPass->InvalidateColor();
		if( ssrPass->DumpArmed() )
		{
			common->Printf( "ssrDump: the reflections sleep ( r_ssrIdleSkip 1, nothing smooth in view ); nothing dumped\n" );
			SsrPass::CancelDump();
		}
		return;
	}
	nvrhi::ITexture* frame = SsrFrameTexture( _viewDef );
	const bool capturedUnfogged = !froxelFogAppliedThisView;
	if( ssrWantColorChain && !ssrColorCapturedPreTrans )
	{
		R_BakeCountScreenPass( _viewDef, BAKE_PASS_SSR_COLOUR );		// TRACK J ( bake prep, step 5 )
		OPTICK_GPU_EVENT( "Render_SsrColor" );
		renderLog.OpenMainBlock( MRB_SSR_COLOR );
		renderLog.OpenBlock( "Render_SsrColor" );
		// TRACK K ( bloodcost ): build all colour levels when tracing SSR or when blood specular AA needs mips;
		// r_ssrTestColorOwed still leaves levels 1-5 owed for CompleteColor testing
		const bool wholeChain = SsrWantsWholeColorChain( _viewDef );
		if( wholeChain && ssrColorPrebuiltMips == 4 )
		{
			if( !ssrPass->FinishFusedColor( commandList, ssrFrameIndex, capturedUnfogged ) )
			{
				ssrPass->BuildColor( commandList, frame, ssrFrameIndex, SSR_COLOR_LEVELS, capturedUnfogged );
			}
		}
		else
		{
			ssrPass->BuildColor( commandList, frame, ssrFrameIndex, wholeChain ? SSR_COLOR_LEVELS : 1, capturedUnfogged );
		}
		renderLog.CloseBlock();
		renderLog.CloseMainBlock( MRB_SSR_COLOR );
	}
	if( !pprPrevCapturedPreTrans && pprWantPrevColor && pprPass != NULL && pprPass->IsValid() )
	{
		OPTICK_GPU_EVENT( "Render_PprPrevColor" );
		pprPass->CopyPrevColor( commandList, frame, _viewDef->viewport, ssrFrameIndex, globalImages->hierarchicalZbufferImage->GetTextureHandle(), capturedUnfogged );
	}
	if( ssrPass->DumpArmed() )
	{
		ssrPass->DumpCopy( commandList, globalImages->gbufferNormalsRoughnessImage->GetTextureHandle(),
						   globalImages->hierarchicalZbufferImage->GetTextureHandle(), frame, tr.frameCount );
	}
	ResetGraphicsStateCache();
}
// ---- TRACK K end ----

// ---- TRACK K ( WP-K5 ): the trace and the resolve ( Passes/SsrPass.h, shaders/builtin/ssr/ssr_trace.cs.hlsl ) ----
extern idCVar r_ssrRoughnessCutoff;
extern idCVar r_ssrTraceSteps;
extern idCVar r_ssrMaxDistance;

/*
==================
idRenderBackend::SsrTraceView

Right after the G-buffer of a view that traces: the trace and the resolve, from this frame's depth, pyramid and G-buffer and
last frame's chain. Where the chain is not last frame's ( the first frame a tagged surface is seen, a camera cut, a map load,
a resize ) _ssrResolved is cleared and the SSR twins draw the probe under the bounded weight. The constants: the matrix that
rasterized the depth ( worldSpace.mvp, its jitter included ) and its inverse; last frame's unjittered MVP with the render
origin's move folded in, as the motion vectors take it ( RB_DrawMotionVectors ); the eye and zNear; the trace's fixed terms
( the skill screen-space-reflections' defaults, references/04: thickness, origin bias, the fades )
==================
*/
void idRenderBackend::SsrTraceView( const viewDef_t* _viewDef )
{
	if( ( !ssrView && !pprOpaqueView ) || ssrPass == NULL )
	{
		return;
	}
	nvrhi::ITexture* hiZ = globalImages->hierarchicalZbufferImage->GetTextureHandle();
	nvrhi::ITexture* normals = globalImages->gbufferNormalsRoughnessImage->GetTextureHandle();
	if( hiZ == NULL || normals == NULL )
	{
		return;
	}
	const nvrhi::TextureDesc& hiZDesc = hiZ->getDesc();
	const bool chainValid = ssrView && ssrPass->ColorValidFor( ssrFrameIndex, hiZDesc.width, hiZDesc.height );
	if( ssrView )
	{
		R_BakeCountScreenPass( _viewDef, BAKE_PASS_SSR_TRACE );		// TRACK J ( bake prep, step 5 )
	}

	OPTICK_GPU_EVENT( "Render_SsrTrace" );
	renderLog.OpenMainBlock( MRB_SSR_TRACE );
	renderLog.OpenBlock( "Render_SsrTrace" );
	bool ssrTraced = false;
	bool rtRan = false;
	// K5b, form A; review K-b ( Neon's K6 review, 12 ): not in a view with blood, glass SSR, or opaque PPR, which never sleep ( SsrViewBegin )
	const bool idleSkip = ssrView && r_ssrIdleSkip.GetBool() && !( _viewDef->ssrBlood && r_useSSR.GetBool() ) && !( _viewDef->ssrGlass && r_useSSR.GetBool() ) && !pprOpaqueView;
	// r_ssrRays ( 2026-12-13, a test ): surfaces with the keyword ssr take their whole reflection from the ray-traced fill and
	// the screen-space trace is not run. PrepareForRt ( Stage 3 ) then clears the trace image and writes the constants, so the
	// classify pass finds no screen-space result on any tagged pixel and sends each a ray. Should the fill not run in a
	// frame, the tagged pixels keep the probe for that frame ( a test: no fallback to the trace )
	const bool ssrRaysView = SsrUsesAllRays( _viewDef );

	ssrTraceConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	froxelFogParms_t ssrFogParms;
	memset( &ssrFogParms, 0, sizeof( ssrFogParms ) );
	nvrhi::ITexture* ssrFogVolume = froxelDummyVolume.Get();
	nvrhi::ITexture* ssrFogResolved = froxelDummyVolume.Get();

	const bool needTraceConstants = ( ssrView && ( chainValid || idleSkip || ssrRaysView ) ) || pprOpaqueView;
	if( needTraceConstants )
	{
		const idRenderMatrix& mvp = _viewDef->worldSpace.mvp;
		idRenderMatrix inverseMvp;
		idRenderMatrix::Inverse( mvp, inverseMvp );

		const int historyIndex = ( _viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
		const idVec3d d = _viewDef->renderOrigin - prevRenderOrigin[historyIndex];
		idRenderMatrix translation;
		translation.Identity();
		translation[0][3] = float( d.x );
		translation[1][3] = float( d.y );
		translation[2][3] = float( d.z );
		idRenderMatrix prevTranslatedMvp;
		idRenderMatrix::Multiply( prevMVP[historyIndex], translation, prevTranslatedMvp );

		for( int r = 0; r < 4; r++ )
		{
			for( int c = 0; c < 4; c++ )
			{
				constants.clipFromWorld[r][c] = mvp[r][c];
				constants.worldFromClip[r][c] = inverseMvp[r][c];
				constants.prevClipFromWorld[r][c] = prevTranslatedMvp[r][c];
			}
		}
		const idVec3 eye = R_RelativeEye( _viewDef );
		const float zNear = _viewDef->projectionMatrix[3 * 4 + 2];		// reversed-Z, far at infinity: z = zNear / distance
		constants.eye[0] = eye.x;
		constants.eye[1] = eye.y;
		constants.eye[2] = eye.z;
		constants.eye[3] = zNear;

		const float viewHeight = ( float )( _viewDef->viewport.y2 - _viewDef->viewport.y1 + 1 );
		const float maxDistance = r_ssrMaxDistance.GetFloat();		// metres, as the blood stage reads it; it has no range of its own
		constants.parms0[0] = ( IsNAN( maxDistance ) || maxDistance < 0.1f ) ? ( 0.1f / 0.0254f ) : Min( maxDistance, 10000.0f ) * ( 1.0f / 0.0254f );
		const float cutoff = r_ssrRoughnessCutoff.GetFloat();
		constants.parms0[1] = IsNAN( cutoff ) ? 0.6f : idMath::ClampFloat( 0.0f, 1.0f, cutoff );		// ( Neon's review, 3 )
		constants.parms0[2] = Max( Min( 0.1f, 0.5f * constants.parms0[1] ), 1e-4f );	// the fade below the cutoff ( review K-b, Neon 11: at most half the cutoff, so a mirror keeps full coverage under a low cutoff )
		constants.parms0[3] = 4.0f;			// a depth sample's assumed thickness, units ( about 10 cm ) ...
		constants.parms1[0] = 0.01f;		// ... plus 1 % of its distance
		constants.parms1[1] = 0.002f;		// the ray's start off the surface, of its distance
		constants.parms1[2] = 0.05f;		// the screen-edge fade, of the view's height
		constants.parms1[3] = 0.2f;			// the ray-end fade, of r_ssrMaxDistance
		constants.parms2[0] = 0.8f;			// rays toward the eye fade out from this cosine ...
		constants.parms2[1] = 1.0f;			// ... to this
		constants.parms2[2] = 0.41421356f;	// GGX's half maximum: sqrt( 2 ) - 1 ( ssr_trace.cs.hlsl, the blur )
		constants.parms2[3] = 0.5f * viewHeight * idMath::Fabs( _viewDef->projectionMatrix[1 * 4 + 1] );
		constants.parms3[0] = r_ssrTraceSteps.GetInteger();
		const bool pprRaysConst = SsrUsesPlanarRays( _viewDef );
		const bool rtEligibleConst = ssrRtPass != nullptr && r_ssrRtFallback.GetBool() && ssrRtPass->IsValid() && !r_ssrTestHitPosition.GetBool() && _viewDef->ssrRtView != NULL;
		constants.parms3[2] = SsrPass::PackResolveFlags( rtEligibleConst && ( r_ssrRtDebug.GetInteger() == 2 || pprRaysConst ), rtEligibleConst, rtEligibleConst && pprRaysConst && r_pprRays.GetInteger() == 2 );

		if( r_ssrFogAttenuate.GetBool() && volumetricFogPass != NULL && volumetricFogPass->GetCurrentFogParms( _viewDef, ssrFogParms ) )
		{
			nvrhi::ITexture* integrated = volumetricFogPass->GetIntegrated();
			nvrhi::ITexture* resolved = volumetricFogPass->GetResolved();
			if( integrated != NULL && resolved != NULL )
			{
				ssrFogVolume = integrated;
				ssrFogResolved = resolved;
				if( ssrPass->ColorUnfogged() )
				{
					ssrFogParms.boundsParms.w = 2.0f;
				}
			}
			else
			{
				memset( &ssrFogParms, 0, sizeof( ssrFogParms ) );
			}
		}
	}

	// Stage 1: Half-res SSR trace (into _ssrTrace, leaving _ssrResolved untouched)
	if( ssrView && ( chainValid || idleSkip ) )
	{
		// K5b, form A: the count of smooth tagged pixels in every view that would trace; asleep, the trace and the resolve wait
		if( idleSkip )
		{
			ssrPass->WakeTest( commandList, constants, hiZ, normals, tr.frameCount );
		}
		if( chainValid && !ssrPass->Sleeping() && !ssrRaysView )
		{
			ssrPass->SetRenderOrigin( idVec3( float( _viewDef->renderOrigin.x ), float( _viewDef->renderOrigin.y ), float( _viewDef->renderOrigin.z ) ) );
			if( ssrRtPass != nullptr )
			{
				ssrRtPass->ProfileZoneBegin( commandList, SSR_RT_ZONE_HIZ_TRACE );
			}
			ssrTraced = ssrPass->TraceOnly( commandList, constants, hiZ, normals, ssrFogVolume, ssrFogResolved, &ssrFogParms );
			if( ssrRtPass != nullptr )
			{
				ssrRtPass->ProfileZoneEnd( commandList, SSR_RT_ZONE_HIZ_TRACE );
			}
		}
	}

	const bool pprRaysView = SsrUsesPlanarRays( _viewDef );

	// ClearResolved zeroes m_LastConstants (SsrPass.cpp), so it must run BEFORE PprTraceOpaque and PrepareForRt
	// Under r_pprRays > 0 with !ssrTraced, Resolve(forceRt=true) overwrites every view pixel cleanly; only clear if RT fails below
	if( !ssrTraced && !pprRaysView )
	{
		const bool shouldClear = pprOpaqueView ? !ssrPass->ResolvedIsZero() : !( idleSkip && ssrPass->ResolvedIsZero() );
		if( shouldClear )
		{
			ssrPass->ClearResolved( commandList );
		}
	}

	// Stage 2: 1x opaque PPR into _ssrResolved for _currentNormals.a >= 2.0
	// r_pprRays ( the default, the owner's order of 2026-12-13 ): where the ray-traced fill can run, a planar floor takes its
	// whole reflection from the fill and the planar passes are not run, so no gap between two sources can show under an
	// object. "Ran" still starts the fill ( Stage 3 ); should the fill not run this frame, the planar passes run after it.
	// r_ssrRtDebug's views keep the planar passes they were made to show
	bool pprOpaqueRan = pprRaysView ? true : PprTraceOpaque( _viewDef );

	// Stage 3: Inline VK_KHR_ray_query RT fallback for both SSR misses and opaque PPR misses
	if( ( ssrTraced || pprOpaqueRan || ssrRaysView ) && ssrRtPass != nullptr && r_ssrRtFallback.GetBool() && ssrRtPass->IsValid() && !r_ssrTestHitPosition.GetBool() && _viewDef->ssrRtView != NULL )
	{
		bool rtPrepOk = ssrTraced;
		if( !rtPrepOk )
		{
			ssrPass->SetRenderOrigin( idVec3( float( _viewDef->renderOrigin.x ), float( _viewDef->renderOrigin.y ), float( _viewDef->renderOrigin.z ) ) );
			rtPrepOk = ssrPass->PrepareForRt( commandList, constants, hiZ, normals, &ssrFogParms, r_ssrRtDebug.GetInteger() == 2 || pprRaysView, true, pprRaysView && r_pprRays.GetInteger() == 2 );
		}
		if( rtPrepOk )
		{
			rtRan = ssrRtPass->Execute( commandList, _viewDef, ssrPass, hiZ, normals, ssrFogVolume, ssrFogResolved, tr.frameCount, ssrTraced, pprRaysView ? r_pprRays.GetInteger() : 0 );
			const int rtDbg = r_ssrRtDebug.GetInteger();
			ssrRtDebugOverlay = rtRan && ( rtDbg == 1 || rtDbg == 3 );
		}
	}
	if( pprRaysView && !rtRan )
	{
		// the fill did not run ( its scene or its buffers were not ready ): clear resolved first if deferred, ensure _ssrDepth is built, then run planar without RT holes
		if( !ssrTraced && !ssrPass->ResolvedIsZero() )
		{
			ssrPass->ClearResolved( commandList );
		}
		bool depthReady = ssrView && !ssrRaysView;
		if( !depthReady )
		{
			depthReady = ssrPass->BuildDepth( commandList, hiZ, _viewDef->viewport, true, true, false, ssrFrameIndex, ssrWantColorChain );
		}
		pprOpaqueRan = depthReady ? PprTraceOpaque( _viewDef, false ) : false;
	}
	renderLog.CloseBlock();
	renderLog.CloseMainBlock( MRB_SSR_TRACE );

	// Stage 4: Resolve SSR and composite RT fallback into opaque PPR misses
	if( ssrTraced || ( ( pprOpaqueRan || ssrRaysView ) && rtRan ) )
	{
		// r_pprRays: no planar pass wrote the planar pixels, so the resolve takes the fill alone on them ( as r_ssrRtDebug 2 ).
		// Where neither the fill nor a planar pass wrote them this frame the resolve zeroes them, or they would keep an
		// earlier frame's reflection ( Neon's review, 2026-12-13 )
		const bool planarUnwritten = pprOpaqueView && !pprOpaqueRan && !rtRan;
		const bool pprChecker = rtRan && pprRaysView && r_pprRays.GetInteger() == 2;
		ssrPass->SetResolveForceRt( commandList, ( rtRan && ( r_ssrRtDebug.GetInteger() == 2 || pprRaysView ) ) || planarUnwritten, rtRan, pprChecker );
		OPTICK_GPU_EVENT( "Render_SsrResolve" );
		renderLog.OpenMainBlock( MRB_SSR_RESOLVE );
		renderLog.OpenBlock( "Render_SsrResolve" );
		ssrPass->Resolve( commandList );
		renderLog.CloseBlock();
		renderLog.CloseMainBlock( MRB_SSR_RESOLVE );
	}
	ResetGraphicsStateCache();
}
// ---- TRACK K end ----

/*
==================
idRenderBackend::PprTraceOpaque

WP-PPR1 ( Wave 3C ): 1x pixel-projected planar reflection into _ssrResolved for _currentNormals.a >= 2.0,
preserving MF_SSR pixels when ssrView is also active.
==================
*/
bool idRenderBackend::PprTraceOpaque( const viewDef_t* _viewDef, bool rtFallbackAllowed )
{
	if( !pprOpaqueView || pprPass == NULL || !pprPass->IsValid() || ssrPass == NULL
			|| _viewDef->pprView == NULL || _viewDef->pprView->numOpaquePlanes <= 0 )
	{
		return false;
	}
	nvrhi::ITexture* hiZ = globalImages->hierarchicalZbufferImage->GetTextureHandle();
	nvrhi::ITexture* normals = globalImages->gbufferNormalsRoughnessImage->GetTextureHandle();
	nvrhi::ITexture* ssrResolved = ssrPass->GetResolved();
	if( hiZ == NULL || normals == NULL || ssrResolved == NULL )
	{
		return false;
	}

	const nvrhi::TextureDesc& hiZDesc = hiZ->getDesc();
	if( ssrPass->ColorValidFor( ssrFrameIndex, hiZDesc.width, hiZDesc.height ) )
	{
		ssrPass->CompleteColor( commandList );
	}
	const bool prevValid = pprPass->PrevColorValidFor( ssrFrameIndex, hiZDesc.width, hiZDesc.height )
						   && ssrPass->ColorValidFor( ssrFrameIndex, hiZDesc.width, hiZDesc.height )
						   && ssrPass->GetColor() != NULL;

	const int vw = _viewDef->viewport.x2 - _viewDef->viewport.x1 + 1;
	const int vh = _viewDef->viewport.y2 - _viewDef->viewport.y1 + 1;
	if( vw < 2 || vh < 2 )
	{
		return false;
	}

	pprConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );

	const idRenderMatrix& mvp = _viewDef->worldSpace.mvp;
	idRenderMatrix inverseMvp;
	idRenderMatrix::Inverse( mvp, inverseMvp );

	const int historyIndex = ( _viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
	const idVec3d d = _viewDef->renderOrigin - prevRenderOrigin[historyIndex];
	idRenderMatrix translation;
	translation.Identity();
	translation[0][3] = float( d.x );
	translation[1][3] = float( d.y );
	translation[2][3] = float( d.z );
	idRenderMatrix prevTranslatedMvp;
	idRenderMatrix::Multiply( prevMVP[historyIndex], translation, prevTranslatedMvp );

	for( int r = 0; r < 4; r++ )
	{
		for( int c = 0; c < 4; c++ )
		{
			constants.clipFromWorld[r][c] = mvp[r][c];
			constants.worldFromClip[r][c] = inverseMvp[r][c];
			constants.prevClipFromWorld[r][c] = prevTranslatedMvp[r][c];
		}
	}

	const idVec3 eye = R_RelativeEye( _viewDef );
	const float zNear = _viewDef->projectionMatrix[3 * 4 + 2];
	constants.eye[0] = eye.x;
	constants.eye[1] = eye.y;
	constants.eye[2] = eye.z;
	constants.eye[3] = zNear;

	constants.viewSize[0] = ( float )vw;
	constants.viewSize[1] = ( float )vh;
	constants.viewSize[2] = 1.0f / ( float )vw;
	constants.viewSize[3] = 1.0f / ( float )vh;
	constants.viewOrigin[0] = _viewDef->viewport.x1;
	constants.viewOrigin[1] = _viewDef->viewport.y1;
	constants.viewOrigin[2] = Min( _viewDef->pprView->numOpaquePlanes, PPR_MAX_PLANES );
	constants.viewOrigin[3] = prevValid ? 1 : 0;

	int chainVp[4] = { 0, 0, 0, 0 };
	int chainTex[2] = { 0, 0 };
	ssrPass->GetColorInfo( chainVp, chainTex );
	constants.chain[0] = ( float )chainVp[2];
	constants.chain[1] = ( float )chainVp[3];
	constants.chain[2] = ( chainTex[0] > 0 ) ? ( 1.0f / ( 2.0f * ( float )chainTex[0] ) ) : 0.0f;
	constants.chain[3] = ( chainTex[1] > 0 ) ? ( 1.0f / ( 2.0f * ( float )chainTex[1] ) ) : 0.0f;

	const float rawCutoff = r_ssrRoughnessCutoff.GetFloat();
	const float cutoff = IsNAN( rawCutoff ) ? 0.6f : idMath::ClampFloat( 0.0f, 1.0f, rawCutoff );
	const float fadeWidth = Max( Min( 0.1f, 0.5f * cutoff ), 1e-4f );
	constants.parms0[0] = cutoff;
	constants.parms0[1] = fadeWidth;
	constants.parms0[2] = 0.41421356f;
	constants.parms0[3] = 0.5f * ( float )vh * idMath::Fabs( _viewDef->projectionMatrix[1 * 4 + 1] );

	constants.parms1[0] = 0.05f;
	constants.parms1[1] = float( SSR_COLOR_LEVELS - 1 );
	const bool rtFallbackActive = rtFallbackAllowed && ( ssrRtPass != nullptr && r_ssrRtFallback.GetBool() && ssrRtPass->IsValid() && !r_ssrTestHitPosition.GetBool() && _viewDef->ssrRtView != NULL );
	constants.parms1[2] = rtFallbackActive ? 5.0f : 0.0f;
	constants.parms1[3] = 0.0f;

	froxelFogParms_t pprFogParms;
	memset( &pprFogParms, 0, sizeof( pprFogParms ) );
	nvrhi::ITexture* pprFogVolume = froxelDummyVolume.Get();
	nvrhi::ITexture* pprFogResolved = froxelDummyVolume.Get();
	if( r_ssrFogAttenuate.GetBool() && volumetricFogPass != NULL && volumetricFogPass->GetCurrentFogParms( _viewDef, pprFogParms ) )
	{
		nvrhi::ITexture* integrated = volumetricFogPass->GetIntegrated();
		nvrhi::ITexture* resolved = volumetricFogPass->GetResolved();
		if( integrated != NULL && resolved != NULL )
		{
			pprFogVolume = integrated;
			pprFogResolved = resolved;
			if( pprPass->PrevColorUnfogged() && ssrPass->ColorUnfogged() )
			{
				pprFogParms.boundsParms.w = 2.0f;
			}
		}
		else
		{
			memset( &pprFogParms, 0, sizeof( pprFogParms ) );
		}
	}

	nvrhi::ITexture* ssrColor = ( ssrPass->GetColor() != NULL ) ? ssrPass->GetColor() : ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();

	OPTICK_GPU_EVENT( "Render_PprOpaque" );
	renderLog.OpenBlock( "Render_PprOpaque" );
	const bool pprOk = pprPass->ExecuteOpaque( commandList, constants, _viewDef->pprView, hiZ, normals, ssrResolved, ssrColor, ssrPass->GetDepth(), ssrPass->GetPrevDepth( ssrFrameIndex ), pprFogVolume, pprFogResolved, &pprFogParms );
	if( pprOk )
	{
		ssrPass->MarkResolvedDirty();
	}
	renderLog.CloseBlock();
	ResetGraphicsStateCache();
	return pprOk;
}

/*
==================
idRenderBackend::CaptureSceneColorForRefractPpr

H3 ( Wave 3C ): captures current scene HDR color before forward translucent water/glass and future WP-J15
refraction draws, handling MSAA resolve copy and supersampled scene copy without touching currentRenderCopied.
==================
*/
nvrhi::ITexture* idRenderBackend::CaptureSceneColorForRefractPpr( const viewDef_t* _viewDef )
{
	if( _viewDef == NULL )
	{
		return NULL;
	}
	if( msaaActive )
	{
		OPTICK_GPU_EVENT( "H3_CaptureSceneColor_MSAA" );
		renderLog.OpenBlock( "CaptureSceneColorForRefractPpr_MSAA" );
		MsaaCopyColor( _viewDef, globalFramebuffers.postProcFBO );
		renderLog.CloseBlock();
		ResetGraphicsStateCache();
		return globalImages->currentRenderImage->GetTextureHandle().Get();
	}
	if( currentFrameBuffer == NULL || currentFrameBuffer->GetApiObject() == NULL )
	{
		return NULL;
	}
	nvrhi::IFramebuffer* currentFB = ( nvrhi::IFramebuffer* )currentFrameBuffer->GetApiObject();
	if( currentFB->getDesc().colorAttachments.empty() )
	{
		return NULL;
	}
	nvrhi::ITexture* sourceTex = currentFB->getDesc().colorAttachments[0].texture;
	if( sourceTex == NULL )
	{
		return NULL;
	}
	OPTICK_GPU_EVENT( "H3_CaptureSceneColor" );
	renderLog.OpenBlock( "CaptureSceneColorForRefractPpr" );
	BlitParameters blitParms;
	blitParms.sourceTexture = sourceTex;
	Framebuffer* copyTarget = R_SupersampleCopyTarget( _viewDef, sourceTex, blitParms.sourceBox );
	if( copyTarget == NULL || copyTarget->GetApiObject() == NULL )
	{
		renderLog.CloseBlock();
		return NULL;
	}
	blitParms.targetFramebuffer = copyTarget->GetApiObject();
	blitParms.targetViewport = nvrhi::Viewport( copyTarget->GetWidth(), copyTarget->GetHeight() );
	// A-P1: when capturing exclusively for the refract pass with a padded union rect, blit only that sub-rect (1:1 pixel coords).
	if( s_refractCaptureRectValid && !s_refractCaptureRect.IsEmpty() )
	{
		const nvrhi::TextureDesc& srcDesc = sourceTex->getDesc();
		if( copyTarget->GetWidth() <= ( int )srcDesc.width && copyTarget->GetHeight() <= ( int )srcDesc.height
				&& ( !R_ViewIsScaled( _viewDef ) || copyTarget != globalFramebuffers.postProcFBO ) )
		{
			const int rx0 = idMath::ClampInt( 0, copyTarget->GetWidth() - 1, ( int )s_refractCaptureRect.x1 );
			const int ry0 = idMath::ClampInt( 0, copyTarget->GetHeight() - 1, ( int )s_refractCaptureRect.y1 );
			const int rx1 = idMath::ClampInt( rx0 + 1, copyTarget->GetWidth(), ( int )s_refractCaptureRect.x2 + 1 );
			const int ry1 = idMath::ClampInt( ry0 + 1, copyTarget->GetHeight(), ( int )s_refractCaptureRect.y2 + 1 );
			const float invSrcW = 1.0f / ( float )Max( 1u, srcDesc.width );
			const float invSrcH = 1.0f / ( float )Max( 1u, srcDesc.height );
			blitParms.targetViewport = nvrhi::Viewport( ( float )rx0, ( float )rx1, ( float )ry0, ( float )ry1, 0.0f, 1.0f );
			blitParms.sourceBox = idVec4( ( float )rx0 * invSrcW, ( float )ry0 * invSrcH, ( float )( rx1 - rx0 ) * invSrcW, ( float )( ry1 - ry0 ) * invSrcH );
		}
		else
		{
			s_refractCaptureRectValid = false;
		}
	}
	commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
	ResetGraphicsStateCache();
	renderLog.CloseBlock();
	const nvrhi::FramebufferDesc& targetDesc = copyTarget->GetApiObject()->getDesc();
	return targetDesc.colorAttachments.empty() ? NULL : targetDesc.colorAttachments[0].texture;
}

void idRenderBackend::CaptureReflectionHistory( const viewDef_t* _viewDef, bool capturePpr, bool captureSsr, bool unfogged, bool cacheForRefract )
{
	if( !capturePpr && !captureSsr )
	{
		return;
	}
	nvrhi::ITexture* srcTex = NULL;
	bool didCaptureWork = false;
	if( msaaActive && captureSsr && !cacheForRefract && r_msaaCopy.GetInteger() == 1 && ssrPass->ReduceFusedEnabled() && ssrPass->CanBuildColorFusedMsaa( globalFramebuffers.msaaSamples ) )
	{
		// the fused capture averages the samples itself ( SsrPass PASS 8, MSAA_SAMPLES ): no copy of the screen is made for it
		// alone ( the plain mean, r_msaaCopy 1; its other modes keep the copy ). The refraction and the translucent PPR still
		// make theirs when they draw
		srcTex = globalFramebuffers.msaaColor;
	}
	else if( msaaActive )
	{
		if( cacheForRefract )
		{
			if( pprCapturedSceneColor == NULL )
			{
				pprCapturedSceneColor = CaptureSceneColorForRefractPpr( _viewDef );
				didCaptureWork = ( pprCapturedSceneColor != NULL );
			}
			srcTex = pprCapturedSceneColor;
		}
		else
		{
			srcTex = CaptureSceneColorForRefractPpr( _viewDef );
			didCaptureWork = ( srcTex != NULL );
		}
	}
	else
	{
		srcTex = globalImages->currentRenderHDRImage->GetTextureHandle().Get();
	}
	nvrhi::ITexture* hiZTex = globalImages->hierarchicalZbufferImage->GetTextureHandle();
	if( srcTex != NULL && hiZTex != NULL )
	{
		const nvrhi::TextureDesc& preDesc = srcTex->getDesc();
		const nvrhi::TextureDesc& hiZDesc = hiZTex->getDesc();
		const int vw = _viewDef->viewport.x2 - _viewDef->viewport.x1 + 1;
		const int vh = _viewDef->viewport.y2 - _viewDef->viewport.y1 + 1;
		const bool dimsOk = ( preDesc.width == hiZDesc.width && preDesc.height == hiZDesc.height
							  && vw >= 2 && vh >= 2
							  && _viewDef->viewport.x1 >= 0 && _viewDef->viewport.y1 >= 0
							  && _viewDef->viewport.x1 + vw <= ( int )preDesc.width
							  && _viewDef->viewport.y1 + vh <= ( int )preDesc.height );
		if( dimsOk )
		{
			const bool wholeChain = captureSsr && SsrWantsWholeColorChain( _viewDef );
			bool usedFusedCapture = false;
			if( captureSsr && wholeChain && ssrPass->ReduceFusedEnabled() )
			{
				nvrhi::ITexture* pprPrevTex = ( capturePpr && pprPass != NULL && pprPass->IsValid() )
											  ? pprPass->PreparePrevColorForFusedCapture( commandList, ( int )preDesc.width, ( int )preDesc.height )
											  : NULL;
				nvrhi::ITexture* depth0 = R_UseHiZ() ? hiZTex : globalImages->currentDepthImage->GetTextureHandle().Get();
				nvrhi::ITexture* skyMask = ( unfogged && volumetricFogPass != NULL && froxelFogAppliedThisView ) ? volumetricFogPass->GetSkyMask( _viewDef ) : NULL;
				nvrhi::ITexture* fogInt = ( unfogged && volumetricFogPass != NULL && froxelFogAppliedThisView ) ? volumetricFogPass->GetIntegrated() : froxelDummyVolume.Get();
				R_BakeCountScreenPass( _viewDef, BAKE_PASS_SSR_COLOUR );
				OPTICK_GPU_EVENT( "Render_SsrColor" );
				renderLog.OpenMainBlock( MRB_SSR_COLOR );
				renderLog.OpenBlock( "Render_SsrColorCaptureFused" );
				if( ssrPass->BuildColorFused( commandList, srcTex, depth0, skyMask, froxelFogParms, fogInt, commonPasses.m_LinearClampSampler, pprPrevTex, ssrFrameIndex, unfogged ) )
				{
					usedFusedCapture = true;
					ssrColorCapturedPreTrans = true;
					pc.c_ssrColorPreTrans = 1;
					if( pprPrevTex != NULL )
					{
						pprPass->MarkPrevColorCaptured( ssrFrameIndex, _viewDef->viewport, unfogged );
						pprPrevCapturedPreTrans = true;
					}
					didCaptureWork = true;
				}
				renderLog.CloseBlock();
				renderLog.CloseMainBlock( MRB_SSR_COLOR );
			}
			if( !usedFusedCapture && srcTex->getDesc().sampleCount > 1 )
			{
				// the fused capture did not run: the passes below read a single-sampled copy
				if( !cacheForRefract || pprCapturedSceneColor == NULL )
				{
					srcTex = CaptureSceneColorForRefractPpr( _viewDef );
					didCaptureWork = didCaptureWork || ( srcTex != NULL );
					if( cacheForRefract )
					{
						pprCapturedSceneColor = srcTex;
					}
				}
				else
				{
					srcTex = pprCapturedSceneColor;
				}
			}
			if( !usedFusedCapture && srcTex != NULL )
			{
				const bool fallbackUnfogged = unfogged && !froxelFogAppliedThisView;
				if( capturePpr && pprPass != NULL && pprPass->IsValid() )
				{
					OPTICK_GPU_EVENT( "Render_PprPrevColor" );
					if( pprPass->CopyPrevColor( commandList, srcTex, _viewDef->viewport, ssrFrameIndex, hiZTex, fallbackUnfogged ) )
					{
						pprPrevCapturedPreTrans = true;
						didCaptureWork = true;
					}
				}
				if( captureSsr )
				{
					R_BakeCountScreenPass( _viewDef, BAKE_PASS_SSR_COLOUR );
					OPTICK_GPU_EVENT( "Render_SsrColor" );
					renderLog.OpenMainBlock( MRB_SSR_COLOR );
					renderLog.OpenBlock( "Render_SsrColor" );
					if( ssrPass->BuildColor( commandList, srcTex, ssrFrameIndex, wholeChain ? SSR_COLOR_LEVELS : 1, fallbackUnfogged ) )
					{
						ssrColorCapturedPreTrans = true;
						pc.c_ssrColorPreTrans = 1;
					}
					didCaptureWork = true;
					renderLog.CloseBlock();
					renderLog.CloseMainBlock( MRB_SSR_COLOR );
				}
			}
		}
	}
	if( didCaptureWork )
	{
		if( msaaActive && globalFramebuffers.msaaFBO != NULL )
		{
			globalFramebuffers.msaaFBO->Bind();
		}
		else
		{
			globalFramebuffers.hdrFBO->Bind();
		}
		ResetGraphicsStateCache();
		ResetViewportAndScissorToDefaultCamera( _viewDef );
	}
}

/*
==================
idRenderBackend::PprTraceTranslucent

WP-PPR2 ( Wave 3C ): captures scene color via H3 and dispatches 1/2-res translucent planar PPR scatter into
_pprTransAtlas before ForwardPass( translucent ).
==================
*/
void idRenderBackend::PprTraceTranslucent( const viewDef_t* _viewDef )
{
	pprTranslucentReady = false;
	if( !pprTranslucentView || pprPass == NULL || !pprPass->IsValid()
			|| _viewDef == NULL || _viewDef->pprView == NULL || _viewDef->pprView->numTranslucentPlanes <= 0 )
	{
		return;
	}
	nvrhi::ITexture* hiZ = globalImages->hierarchicalZbufferImage->GetTextureHandle();
	if( hiZ == NULL )
	{
		return;
	}
	const int vw = _viewDef->viewport.x2 - _viewDef->viewport.x1 + 1;
	const int vh = _viewDef->viewport.y2 - _viewDef->viewport.y1 + 1;
	if( vw < 2 || vh < 2 )
	{
		return;
	}

	if( pprCapturedSceneColor == NULL )
	{
		pprCapturedSceneColor = CaptureSceneColorForRefractPpr( _viewDef );
	}
	if( pprCapturedSceneColor == NULL )
	{
		return;
	}

	pprConstants_t constants;
	pprTransDataGPU_t transData;
	memset( &constants, 0, sizeof( constants ) );
	memset( &transData, 0, sizeof( transData ) );

	const idRenderMatrix& mvp = _viewDef->worldSpace.mvp;
	idRenderMatrix inverseMvp;
	idRenderMatrix::Inverse( mvp, inverseMvp );

	for( int r = 0; r < 4; r++ )
	{
		for( int c = 0; c < 4; c++ )
		{
			constants.clipFromWorld[r][c] = mvp[r][c];
			constants.worldFromClip[r][c] = inverseMvp[r][c];
			transData.clipFromWorld[r][c] = mvp[r][c];
			transData.worldFromClip[r][c] = inverseMvp[r][c];
		}
	}

	const idVec3 eye = R_RelativeEye( _viewDef );
	const float zNear = _viewDef->projectionMatrix[3 * 4 + 2];
	constants.eye[0] = eye.x;
	constants.eye[1] = eye.y;
	constants.eye[2] = eye.z;
	constants.eye[3] = zNear;

	constants.viewSize[0] = ( float )vw;
	constants.viewSize[1] = ( float )vh;
	constants.viewSize[2] = 1.0f / ( float )vw;
	constants.viewSize[3] = 1.0f / ( float )vh;
	constants.viewOrigin[0] = _viewDef->viewport.x1;
	constants.viewOrigin[1] = _viewDef->viewport.y1;
	constants.viewOrigin[2] = Min( _viewDef->pprView->numTranslucentPlanes, PPR_MAX_PLANES );
	constants.viewOrigin[3] = 1;

	const nvrhi::TextureDesc& colorDesc = pprCapturedSceneColor->getDesc();
	transData.colorUvParms[0] = 1.0f / ( float )Max( 1u, colorDesc.width );
	transData.colorUvParms[1] = 1.0f / ( float )Max( 1u, colorDesc.height );
	transData.colorUvParms[2] = ( float )_viewDef->viewport.x1 * transData.colorUvParms[0];
	transData.colorUvParms[3] = ( float )_viewDef->viewport.y1 * transData.colorUvParms[1];

	const float rawCutoff = r_ssrRoughnessCutoff.GetFloat();
	const float cutoff = IsNAN( rawCutoff ) ? 0.6f : idMath::ClampFloat( 0.0f, 1.0f, rawCutoff );
	const float fadeWidth = Max( Min( 0.1f, 0.5f * cutoff ), 1e-4f );
	constants.parms0[0] = cutoff;
	constants.parms0[1] = fadeWidth;
	constants.parms0[2] = 0.41421356f;
	constants.parms0[3] = 0.5f * ( float )vh * idMath::Fabs( _viewDef->projectionMatrix[1 * 4 + 1] );
	constants.parms1[0] = 0.05f;

	transData.pprParms[0] = cutoff;
	transData.pprParms[1] = fadeWidth;
	transData.pprParms[2] = 0.05f;
	transData.pprParms[3] = 1.0f;

	OPTICK_GPU_EVENT( "Render_PprTranslucent" );
	renderLog.OpenBlock( "Render_PprTranslucent" );
	if( pprPass->ExecuteTranslucent( commandList, constants, transData, _viewDef->pprView, hiZ )
			&& pprPass->GetTransAtlas() != NULL && pprPass->GetTransDataBuffer() != NULL )
	{
		pprTranslucentReady = true;
	}
	renderLog.CloseBlock();
	ResetGraphicsStateCache();
}

idVec2 idRenderBackend::GetCurrentPixelOffset( int frameIndex ) const
{
	if( taaPass )
	{
		return taaPass->GetCurrentPixelOffset( frameIndex );
	}

	return idVec2( 0, 0 );
}

/*
==================
idRenderBackend::AoDumpView

GTAO ( 2026-12-03 ): aoDump <name> writes the ambient occlusion term of the next main view, the 8-bit image the lit passes
read at t4 ( _ao0 ), to aodump/<name>.pgm in the save path: the term value for value ( r_ssaoDebug's picture has the lights
drawn over it; this is how GTAO's term was compared with the removed SSAO's ). Copied in the frame it is asked for, read
three frames later, as ssrDump's images.
==================
*/
static bool	aoDumpArmed = false;
static char	aoDumpName[256];

CONSOLE_COMMAND_SHIP( aoDump, "writes the ambient occlusion term of the next main view ( the image the lit passes read ) to aodump/<name>.pgm in the save path, three frames later", NULL )
{
	if( args.Argc() < 2 )
	{
		common->Printf( "usage: aoDump <name>\n" );
		return;
	}
	idStr::Copynz( aoDumpName, args.Argv( 1 ), sizeof( aoDumpName ) );
	aoDumpArmed = true;
}

void idRenderBackend::AoDumpView( const viewDef_t* _viewDef )
{
	if( aoDumpFrame >= 0 && tr.frameCount - aoDumpFrame >= 3 && aoDumpStaging )
	{
		aoDumpFrame = -1;
		size_t rowPitch = 0;
		const byte* data = ( const byte* )deviceManager->GetDevice()->mapStagingTexture( aoDumpStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
		if( data == NULL )
		{
			common->Printf( "aoDump: the copy could not be mapped\n" );
		}
		else
		{
			const idStr header = va( "P5\n%i %i\n255\n", aoDumpSize[0], aoDumpSize[1] );
			idTempArray<byte> out( header.Length() + aoDumpSize[0] * aoDumpSize[1] );
			memcpy( out.Ptr(), header.c_str(), header.Length() );
			for( int y = 0; y < aoDumpSize[1]; y++ )
			{
				const byte* srcRow = data + y * rowPitch;
				byte* dstRow = out.Ptr() + header.Length() + y * aoDumpSize[0];
				if( aoDumpIsRGBA8 )
				{
					for( int x = 0; x < aoDumpSize[0]; x++ )
					{
						dstRow[x] = srcRow[x * 4 + 3];
					}
				}
				else
				{
					memcpy( dstRow, srcRow, aoDumpSize[0] );
				}
			}
			deviceManager->GetDevice()->unmapStagingTexture( aoDumpStaging );
			const idStr path = va( "aodump/%s.pgm", aoDumpName );
			fileSystem->WriteFile( path.c_str(), out.Ptr(), out.Size(), "fs_savepath" );
			common->Printf( "aoDump: wrote %s ( %i x %i )\n", path.c_str(), aoDumpSize[0], aoDumpSize[1] );
		}
		aoDumpStaging = nullptr;
	}

	if( !aoDumpArmed || aoDumpFrame >= 0 || !_viewDef->isMainView || !_viewDef->viewEntitys || _viewDef->is2Dgui )
	{
		return;
	}
	aoDumpArmed = false;

	nvrhi::ITexture* term = globalImages->ambientOcclusionImage[0]->GetTextureHandle();
	const nvrhi::TextureDesc& termDesc = term->getDesc();
	if( termDesc.format != nvrhi::Format::R8_UNORM && termDesc.format != nvrhi::Format::RGBA8_UNORM )
	{
		common->Printf( "aoDump: the term is not an 8-bit image; nothing dumped\n" );
		return;
	}
	aoDumpIsRGBA8 = ( termDesc.format == nvrhi::Format::RGBA8_UNORM );
	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture2D;
	desc.width = termDesc.width;
	desc.height = termDesc.height;
	desc.mipLevels = 1;
	desc.format = termDesc.format;
	desc.debugName = "_aoDumpStaging";
	desc.initialState = nvrhi::ResourceStates::CopyDest;
	desc.keepInitialState = true;
	aoDumpStaging = deviceManager->GetDevice()->createStagingTexture( desc, nvrhi::CpuAccessMode::Read );
	if( !aoDumpStaging )
	{
		return;
	}
	commandList->copyTexture( aoDumpStaging, nvrhi::TextureSlice().setWidth( termDesc.width ).setHeight( termDesc.height ), term,
							  nvrhi::TextureSlice().setWidth( termDesc.width ).setHeight( termDesc.height ) );
	aoDumpSize[0] = termDesc.width;
	aoDumpSize[1] = termDesc.height;
	aoDumpFrame = tr.frameCount;
	ResetGraphicsStateCache();
}

/*
==================
R_GtaoExclusion

GTAO ( 2026-12-03 ): how a surface is left out of GTAO: bit 0 it receives no occlusion, bit 1 it casts none. By its
material's keywords ( aoNoReceive, aoNoCast ), and for the view weapon and hands by r_gtaoWeapon. Only what the prepass
drew can be marked: a translucent surface has no depth of its own
==================
*/
static int R_GtaoExclusion( const drawSurf_t* surf, const int weapon )
{
	const idMaterial* material = surf->material;
	if( material == NULL || material->Coverage() == MC_TRANSLUCENT )
	{
		return 0;
	}
	int bits = 0;
	if( material->TestMaterialFlag( MF_AO_NORECEIVE ) )
	{
		bits |= 1;
	}
	if( material->TestMaterialFlag( MF_AO_NOCAST ) )
	{
		bits |= 2;
	}
	if( surf->space->weaponDepthHack || surf->space->modelDepthHack != 0.0f )
	{
		bits |= weapon;
	}
	return bits;
}

/*
==================
idRenderBackend::DrawGtaoMask

GTAO ( 2026-12-03 ): _gtaoMask for this view: red where a pixel's surface receives no occlusion, green where it casts
none. The excluded surfaces are drawn again, depth-equal against the prepass, so each marks exactly its own visible
pixels. A view that excludes nothing ( every view, until a material or r_gtaoWeapon says otherwise ) draws nothing and
returns false: the pass then binds no mask and its shaders never read one.
==================
*/
bool idRenderBackend::DrawGtaoMask( const viewDef_t* _viewDef )
{
	const int weapon = idMath::ClampInt( 0, 3, r_gtaoWeapon.GetInteger() );
	drawSurf_t** drawSurfs = ( drawSurf_t** )&_viewDef->drawSurfs[0];
	int first = -1;
	for( int surfNum = 0; surfNum < _viewDef->numDrawSurfs; surfNum++ )
	{
		if( R_GtaoExclusion( drawSurfs[surfNum], weapon ) != 0 )
		{
			first = surfNum;
			break;
		}
	}
	if( first < 0 )
	{
		return false;
	}

	renderLog.OpenBlock( "Render_GtaoMask", colorBlue );
	Framebuffer* previousFramebuffer = Framebuffer::GetActiveFramebuffer();

	globalFramebuffers.gtaoMaskFBO->Bind();
	commandList->clearTextureFloat( globalImages->gtaoMaskImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 0.f ) );
	ResetGraphicsStateCache();

	// depth-equal, no depth write, both faces: what is hidden fails the test
	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL | GLS_CULL_TWOSIDED );
	RB_SetVertexColorParms( SVC_IGNORE );

	GL_SelectTexture( 0 );
	globalImages->whiteImage->Bind();
	currentSpace = NULL;

	for( int surfNum = first; surfNum < _viewDef->numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[surfNum];
		const int bits = R_GtaoExclusion( surf, weapon );
		if( bits == 0 )
		{
			continue;
		}

		if( surf->space != currentSpace )
		{
			RB_SetMVP( surf->space->mvp );
			currentSpace = surf->space;
		}

		GL_Color( ( bits & 1 ) ? 1.0f : 0.0f, ( bits & 2 ) ? 1.0f : 0.0f, 0.0f, 1.0f );

		// a colour alone would do, but there is no skinned colour-only program ( as DrawMotionVectorMask )
		if( surf->jointCache )
		{
			renderProgManager.BindShader_TextureVertexColorSkinned();
		}
		else
		{
			renderProgManager.BindShader_TextureVertexColor();
		}

		DrawElementsWithCounters( surf );
	}

	renderProgManager.Unbind();
	if( previousFramebuffer != NULL )
	{
		previousFramebuffer->Bind();
	}
	else
	{
		Framebuffer::Unbind();
	}
	GL_State( GLS_DEFAULT );
	currentSpace = NULL;
	renderLog.CloseBlock();
	return true;
}

/*
==================
idRenderBackend::DrawGtao

GTAO ( 2026-12-03, Passes/GtaoPass.h ): the view's ambient occlusion into _ao0, in the place and for the views of the SSAO
it replaced and under its timer ( MRB_SSAO_PASS: the HUD's SSAO row and the map rows' gpuSSAO ). The back end
gives the pass what only it holds: last frame's matrix. A pixel's view position ( right, up, forward ) goes to this
frame's eye space ( forward is -z ), to the render world by the inverse of the view matrix, and to last frame's clip by
last frame's unjittered MVP with the render origin's move folded in, as the motion vectors take it ( DrawMotionVectors ).
Only the main view has such a matrix, and not across a camera cut ( viewHistoryCut ).
==================
*/
void idRenderBackend::DrawGtao( const viewDef_t* _viewDef )
{
	if( !r_useSSAO.GetBool() || gtaoPass == NULL || !gtaoPass->IsValid() )
	{
		return;
	}

	if( !_viewDef->viewEntitys || _viewDef->is2Dgui )
	{
		// 3D views only
		return;
	}

	// skipped in subviews, as SSAO
	if( _viewDef->isSubview )
	{
		return;
	}

	if( _viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE ) )
	{
		return;
	}

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "Render_GTAO" );
	R_BakeCountScreenPass( _viewDef, BAKE_PASS_GTAO );		// TRACK J ( bake prep, step 5 )

	renderLog.OpenMainBlock( MRB_SSAO_PASS );
	renderLog.OpenBlock( "Render_GTAO", colorBlue );

	if( r_gtaoBentNormal.GetBool() && !gtaoPass->BentNormalSupported() )
	{
		r_gtaoBentNormal.SetBool( false );
	}
	const bool wantBent = r_gtaoBentNormal.GetBool() && gtaoPass->BentNormalSupported();
	const nvrhi::Format wantFormat = wantBent ? nvrhi::Format::RGBA8_UNORM : nvrhi::Format::R8_UNORM;
	nvrhi::ITexture* aoTex = globalImages->ambientOcclusionImage[0]->GetTextureHandle();
	if( aoTex == nullptr || aoTex->getDesc().format != wantFormat )
	{
		R_ForgetBoundImage( globalImages->ambientOcclusionImage[0] );
		globalImages->ambientOcclusionImage[0]->Reload( true, commandList );
		DropBindingSets();
	}

	gtaoFrame_t frame;
	memset( &frame, 0, sizeof( frame ) );
	frame.bentNormal = wantBent;
	frame.depth = globalImages->currentDepthImage->GetTextureHandle();
	frame.normals = globalImages->gbufferNormalsRoughnessImage->GetTextureHandle();
	frame.noise = globalImages->blueNoiseImage256->GetTextureHandle();
	frame.mask = DrawGtaoMask( _viewDef ) ? globalImages->gtaoMaskImage->GetTextureHandle() : NULL;
	frame.dest = globalImages->ambientOcclusionImage[0]->GetTextureHandle();
	frame.noiseMoves = R_ShadowFilterRotates( _viewDef );		// where TAA averages the frames, as the shadow filter's rotation
	frame.frameIndex = tr.frameCount;

	const int historyIndex = ( _viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
	frame.mainView = _viewDef->isMainView && historyIndex == 0;
	frame.historyUsable = frame.mainView && !viewHistoryCut;
	if( frame.historyUsable )
	{
		idRenderMatrix viewMatrix;
		idRenderMatrix::Transpose( *( idRenderMatrix* ) _viewDef->worldSpace.modelViewMatrix, viewMatrix );
		idRenderMatrix inverseView;
		if( idRenderMatrix::Inverse( viewMatrix, inverseView ) )
		{
			const idVec3d d = _viewDef->renderOrigin - prevRenderOrigin[historyIndex];
			idRenderMatrix translation;
			translation.Identity();
			translation[0][3] = float( d.x );
			translation[1][3] = float( d.y );
			translation[2][3] = float( d.z );
			idRenderMatrix prevTranslatedMvp;
			idRenderMatrix::Multiply( prevJitteredMVP[historyIndex], translation, prevTranslatedMvp );
			idRenderMatrix reproject;
			idRenderMatrix::Multiply( prevTranslatedMvp, inverseView, reproject );
			for( int r = 0; r < 4; r++ )
			{
				frame.reproject[r][0] = reproject[r][0];
				frame.reproject[r][1] = reproject[r][1];
				frame.reproject[r][2] = -reproject[r][2];		// forward is the eye's -z
				frame.reproject[r][3] = reproject[r][3];
			}
			const float vw = ( float )( _viewDef->viewport.x2 - _viewDef->viewport.x1 + 1 );
			const float vh = ( float )( _viewDef->viewport.y2 - _viewDef->viewport.y1 + 1 );
			const float p8 = _viewDef->projectionMatrix[2 * 4 + 0];
			const float p9 = _viewDef->projectionMatrix[2 * 4 + 1];
			frame.jitterDelta[0] = prevJitterShiftPx[historyIndex].x - ( -0.5f * vw * p8 );
			frame.jitterDelta[1] = prevJitterShiftPx[historyIndex].y - ( 0.5f * vh * p9 );
		}
		else
		{
			frame.historyUsable = false;
		}
	}

	// a view the pass cannot draw ( too small, an image not made ) keeps a clear term
	if( gtaoPass->Render( commandList, _viewDef, frame ) )
	{
		gtaoBentNormalForView = wantBent;
	}
	else
	{
		// gtaoBentNormalForView is turned off below, so shaders read .r as AO; clear to 1.0 in all channels
		commandList->clearTextureFloat( globalImages->ambientOcclusionImage[0]->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 1.0f ) );
		gtaoBentNormalForView = false;
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
	ResetGraphicsStateCache();
}

/*
=========================================================================================================

BACKEND COMMANDS

=========================================================================================================
*/

/*
====================
RB_ExecuteBackEndCommands

This function will be called syncronously if running without
smp extensions, or asyncronously by another thread.
====================
*/
void idRenderBackend::ExecuteBackEndCommands( const emptyCommand_t* cmds )
{
	SCOPED_PROFILE_EVENT( "ExecuteBackEndCommands" );

	// r_debugRenderToTexture
	int c_draw3d = 0;
	int c_draw2d = 0;
	int c_setBuffers = 0;
	int c_copyRenders = 0;

	resolutionScale.SetCurrentGPUFrameTime( commonLocal.GetRendererGPUMicroseconds() );

	portalSkyCaptured = false;		// TRACK K ( review K-b, stage 2, 4 ): a capture counts in its own frame only

	// ---- TRACK J ( WP-J32 ): the frame's first RC_SET_BUFFER carries the supersampling its views were scaled by: the factor,
	// whether TAA's images take it, and the window size it was capped for. It becomes what the images are made for before
	// the window's own check below, so that where the window was resized too one remaking makes them for both; where the
	// window's check made nothing, they are made after it. Either way once in the frame, by the path a window resize takes
	// ( the caches cleared, the passes made again, TAA's history marked invalid ), before the frame's command list opens.
	// The GPU is let finish first: the frames in flight still read the old images ----
	for( const emptyCommand_t* cmd = cmds; cmd != NULL; cmd = ( const emptyCommand_t* )cmd->next )
	{
		if( cmd->commandId == RC_SET_BUFFER )
		{
			const setBufferCommand_t* frameHead = ( const setBufferCommand_t* )cmd;
			const bool supersampleChanged = R_SupersampleSetHeld( frameHead->superSampleQuarters, frameHead->superSampleTaa, frameHead->superSampleWindow[0], frameHead->superSampleWindow[1] );
			const bool msaaChanged = R_MsaaSetHeld( frameHead->msaaSamples );		// TRACK J ( WP-J17 ): MSAA's count, by the same path
			if( supersampleChanged || msaaChanged )
			{
				deviceManager->GetDevice()->waitForIdle();
			}
			break;
		}
	}
	// ---- END TRACK J ----

	// make sure the swapchains and rendertargets have the size requested
	// by the window system
	ResizeImages();

	// ---- TRACK J ( WP-J32 ): the frame's supersampling changed and the window's check did not make the images again ----
	if( R_SupersampleImagesStale() )
	{
		Framebuffer::ResizeFramebuffers();
	}
	// ---- END TRACK J ----

	// ---- TRACK J ( WP-J17 ): MSAA's count changed and nothing above made the targets again: the resize's path, once ( the
	// GPU was let finish above ). At a steady count nothing happens here ----
	if( R_MsaaTargetsStale() )
	{
		Framebuffer::ResizeFramebuffers();
	}
	// ---- END TRACK J ----

	if( cmds->commandId == RC_NOP && !cmds->next )
	{
		return;
	}

	// ---- TRACK J ( WP-J32 ): the first copies of the screen the last frame made and skipped above factor 1 ( supersampleInfo ) ----
	for( int i = 0; i < 2; i++ )
	{
		ssFirstCopiesLastFrame[i] = ssFirstCopies[i];
		ssFirstCopiesTotal[i] += ssFirstCopies[i];
		ssFirstCopies[i] = 0;
	}
	// ---- END TRACK J ----
	// ---- TRACK K ( WP-K6 ) ----
	memcpy( ssrLastFrameCounts, ssrFrameCounts, sizeof( ssrFrameCounts ) );
	memset( ssrFrameCounts, 0, sizeof( ssrFrameCounts ) );
	// ---- TRACK K end ----


	//if( renderSystem->GetStereo3DMode() != STEREO3D_OFF )
	//{
	//	StereoRenderExecuteBackEndCommands( cmds );
	//	return;
	//}

	//puncho - include command-list opening, uploads and submission in the frame edges.
	concurrencyStats = com_concurrencyStats.GetBool();
	if( concurrencyStats )
	{
		currentPass = BP_START;
		passStartDraws = pc.c_drawElements + pc.c_shadowElements;
		passStartMicroSec = Sys_Microseconds();
	}
	GL_StartFrame();
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_COMMANDS );
	}

	uint64 backEndStartTime = Sys_Microseconds();

	// needed for editor rendering
	GL_SetDefaultState();

	// SRS - Save glConfig.timerQueryAvailable state so it can be disabled for RC_DRAW_VIEW_GUI then restored after it is finished
	const bool timerQueryAvailable = glConfig.timerQueryAvailable;
	drawView3D = false;
	swapchainNeedsBlit = false;

	for( ; cmds != NULL; cmds = ( const emptyCommand_t* )cmds->next )
	{
		switch( cmds->commandId )
		{
			case RC_NOP:
				break;

			case RC_DRAW_VIEW_GUI:
				if( drawView3D )
				{
					// SRS - Capture separate timestamps for overlay GUI rendering when RC_DRAW_VIEW_3D timestamps are active
					renderLog.OpenMainBlock( MRB_DRAW_GUI );
					renderLog.OpenBlock( "Render_DrawViewGUI", colorBlue );
					// SRS - Disable detailed timestamps during overlay GUI rendering so they do not overwrite timestamps from 3D rendering
					glConfig.timerQueryAvailable = false;

					DrawView( cmds, 0 );

					// SRS - Restore timestamp capture state after overlay GUI rendering is finished
					glConfig.timerQueryAvailable = timerQueryAvailable;
					renderLog.CloseBlock();
					renderLog.CloseMainBlock( MRB_DRAW_GUI );
				}
				else
				{
					DrawView( cmds, 0 );
				}
				c_draw2d++;
				break;

			case RC_DRAW_VIEW_3D:
				drawView3D = true;
				// X0 ( D64 ): a block is timed only on its first open/close pair in a frame, and the sky view,
				// subviews and GUI worlds are drawn before the main view: time the main view only.
				if( ( ( const drawSurfsCommand_t* )cmds )->viewDef->isMainView )
				{
					DrawView( cmds, 0 );
				}
				else
				{
					glConfig.timerQueryAvailable = false;
					DrawView( cmds, 0 );
					glConfig.timerQueryAvailable = timerQueryAvailable;
				}
				c_draw3d++;
				break;

			case RC_SET_BUFFER:
				SetBuffer( cmds );
				c_setBuffers++;
				break;

			case RC_COPY_RENDER:
				CopyRender( cmds );
				c_copyRenders++;
				break;

			case RC_POST_PROCESS:
			{
				// apply optional post processing
				// X0 ( D64 ): a block is timed only on its first open/close pair in a frame, and the sky view,
				// subviews and GUI worlds are drawn before the main view: time the main view only.
				if( ( ( const postProcessCommand_t* )cmds )->viewDef->isMainView )
				{
					PostProcess( cmds );
				}
				else
				{
					glConfig.timerQueryAvailable = false;
					PostProcess( cmds );
					glConfig.timerQueryAvailable = timerQueryAvailable;
				}
				break;
			}

			case RC_CRT_POST_PROCESS:
				CRTPostProcess();
				break;

			// ---- TRACK J ( WP-J29 ): the light sets' live atlases, before the view that asked draws ----
			case RC_LIGHT_SETS:
				if( R_LightSetsExecute( ( const lightSetsCommand_t* )cmds, commandList ) )
				{
					ResetGraphicsStateCache();		// only after a dispatch: a view whose atlases are as they were changes no state
				}
				break;
			// ---- END TRACK J ----

			default:
				common->Error( "ExecuteBackEndCommands: bad commandId" );
				break;
		}
	}

	if( r_coalescePostBlits.GetBool() && swapchainNeedsBlit )
	{
		OPTICK_GPU_EVENT( "Blit_Rendered2SwapChain" );
		renderLog.OpenBlock( "Blit_Rendered2SwapChain", colorBlue );

		BlitParameters blitParms;
		blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
		blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
		blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetNativeWidth(), renderSystem->GetNativeHeight() );
		commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		ResetGraphicsStateCache();
		swapchainNeedsBlit = false;

		renderLog.CloseBlock();
	}

	DrawFlickerBox();

	// stop rendering on this thread
	uint64 backEndFinishTime = Sys_Microseconds();
	pc.cpuTotalMicroSec = backEndFinishTime - backEndStartTime;
	//puncho - share the total's ending sample with the main-thread tail timer.
	if( concurrencyStats )
	{
		pc.timedEndMicroSec = backEndFinishTime;
	}

	// SRS - capture backend timing before GL_EndFrame() since it can block when r_mvkSynchronousQueueSubmits is enabled on macOS/MoltenVK
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_END );
	}
	GL_EndFrame();
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_COUNT );
	}

	if( r_debugRenderToTexture.GetInteger() == 1 )
	{
		common->Printf( "3d: %i, 2d: %i, SetBuf: %i, CpyRenders: %i, CpyFrameBuf: %i\n", c_draw3d, c_draw2d, c_setBuffers, c_copyRenders, pc.c_copyFrameBuffer );
		pc.c_copyFrameBuffer = 0;
	}
}


/*
==================
idRenderBackend::MsaaView

TRACK J ( WP-J17 ): true for the view that draws into MSAA's targets: the game's main view, 3D, in the Doom 3 render mode, at
factor 1 ( MSAA and supersampling never run together ), while the targets exist ( a count above 1 at r_antiAliasing 3 or 4 ).
Subviews ( mirrors, portals, remote cameras, the x-ray view ), the portal sky's view, captures ( probe and light-grid bakes,
envshots ), GUI views and views without ambient draw single-sampled as before; an in-place subview's picture is seeded into
the multisampled colour ( DrawViewInternal )
==================
*/
bool idRenderBackend::MsaaView( const viewDef_t* _viewDef ) const
{
	return globalFramebuffers.msaaFBO != NULL && globalFramebuffers.msaaSamples > 1
		   && _viewDef->viewEntitys != NULL && !_viewDef->is2Dgui && _viewDef->isMainView && !_viewDef->isSubview
		   && _viewDef->targetRender == NULL && !( _viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT ) )
		   && !R_ViewIsScaled( _viewDef ) && r_renderMode.GetInteger() == RENDERMODE_DOOM;
}

// TRACK J ( WP-J17 ): the push constants of msaa_resolve.ps.hlsl ( the copy is given them too, unread )
struct msaaResolveConstants_t
{
	float		toneExposure;			// the tonemap's exposure over its adapted luminance
	float		whitePointInvSquared;
	float		maxRadiance;
	float		weightMode;				// r_msaaResolve
	float		weightExposure;			// the tonemap's exposure scale ( mode 1 )
	float		pad[3];
	int			glowRect[4];			// Wave 5B (M7): inclusive [x1, y1, x2, y2] of emitting stages in top-down pixels
};
compile_time_assert( sizeof( msaaResolveConstants_t ) == 48 );

// TRACK J ( WP-J17 ): the index of a count in the shader and pipeline tables
static int R_MsaaCountIndex( const int samples )
{
	return ( samples >= 8 ) ? 2 : ( samples >= 4 ) ? 1 : 0;
}

/*
==================
idRenderBackend::MsaaFindShaders

TRACK J ( WP-J17 ): the colour resolve's and the reflection copy's shaders and their binding layout, found once ( their
pipelines are made per framebuffer ); false where one is missing, and the view then draws single-sampled
==================
*/
bool idRenderBackend::MsaaFindShaders()
{
	if( msaaShadersFound )
	{
		return msaaResolveLayout != NULL;
	}
	msaaShadersFound = true;

	static const char* counts[3] = { "2", "4", "8" };
	const idList<shaderMacro_t> noMacros;
	msaaResolveVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/msaa_resolve", SHADER_STAGE_VERTEX, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	bool found = msaaResolveVS != NULL;
	bool depthFound = msaaResolveVS != NULL;
	for( int c = 0; c < 3; c++ )
	{
		for( int i = 0; i < 2; i++ )
		{
			const idList<shaderMacro_t> macros = { { "SAMPLE_COUNT", counts[c] }, { "RESOLVE_GLOW", i ? "1" : "0" } };
			msaaResolvePS[c][i] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/msaa_resolve", SHADER_STAGE_FRAGMENT, va( "_%s_%d", counts[c], i ), macros, true, LAYOUT_DRAW_VERT ) );
			const idList<shaderMacro_t> copyMacros = { { "SAMPLE_COUNT", counts[c] }, { "COPY_MEAN", i ? "1" : "0" } };
			msaaCopyPS[c][i] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/msaa_copy", SHADER_STAGE_FRAGMENT, va( "_%s_%d", counts[c], i ), copyMacros, true, LAYOUT_DRAW_VERT ) );
			found = found && msaaResolvePS[c][i] != NULL && msaaCopyPS[c][i] != NULL;
		}
		const idList<shaderMacro_t> depthResolveMacros = { { "SAMPLE_COUNT", counts[c] } };
		msaaDepthResolvePS[c] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/post/msaa_depth_resolve", SHADER_STAGE_FRAGMENT, va( "_%s", counts[c] ), depthResolveMacros, true, LAYOUT_DRAW_VERT ) );
		depthFound = depthFound && msaaDepthResolvePS[c] != NULL;
	}
	if( !found )
	{
		common->Warning( "MSAA: a resolve's shader is missing from the blobs; the main view draws single-sampled" );
		return false;
	}

	// both draw with it: the copy reads the colour alone and is given the constants all the same
	nvrhi::BindingLayoutDesc colorLayout;
	colorLayout.visibility = nvrhi::ShaderType::Pixel;
	colorLayout.bindings =
	{
		nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( msaaResolveConstants_t ) ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 )
	};
	msaaResolveLayout = deviceManager->GetDevice()->createBindingLayout( colorLayout );

	if( depthFound )
	{
		nvrhi::BindingLayoutDesc depthLayout;
		depthLayout.visibility = nvrhi::ShaderType::Pixel;
		depthLayout.bindings =
		{
			nvrhi::BindingLayoutItem::Texture_SRV( 0 )
		};
		msaaDepthResolveLayout = deviceManager->GetDevice()->createBindingLayout( depthLayout );
	}
	else
	{
		common->Warning( "MSAA: depth resolve shader is missing from the blobs; Pass-2 depth prepass takes its place" );
	}

	return msaaResolveLayout != NULL;
}

// one triangle over the view's rectangle into a framebuffer, with a resolve's shaders; the pipeline is made at its first use.
// Where the device does not make it, failed is set and it is not asked for again until the caches are cleared
// ( MsaaClearCaches ); the caller's plain resolve then takes its place, said once for each such failure
static nvrhi::GraphicsPipelineHandle R_MsaaResolvePipeline( nvrhi::GraphicsPipelineHandle& pipeline, bool& failed, nvrhi::IShader* vs, nvrhi::IShader* ps,
		nvrhi::IBindingLayout* layout, Framebuffer* target, const char* what )
{
	if( !pipeline && !failed )
	{
		nvrhi::GraphicsPipelineDesc desc;
		desc.bindingLayouts = { layout };
		desc.VS = vs;
		desc.PS = ps;
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		desc.renderState.rasterState.setCullNone();
		desc.renderState.rasterState.enableScissor();
		desc.renderState.depthStencilState.depthTestEnable = false;
		desc.renderState.depthStencilState.depthWriteEnable = false;
		desc.renderState.depthStencilState.stencilEnable = false;
		for( auto& blendTarget : desc.renderState.blendState.targets )
		{
			blendTarget.disableBlend();
		}
		pipeline = deviceManager->GetDevice()->createGraphicsPipeline( desc, target->GetApiObject() );
		if( !pipeline )
		{
			failed = true;
			common->Warning( "MSAA: the %s's pipeline could not be made; a plain resolve takes its place", what );
		}
	}
	return pipeline;
}

static void R_MsaaResolveDraw( nvrhi::ICommandList* commandList, nvrhi::IGraphicsPipeline* pipeline, Framebuffer* target, nvrhi::IBindingSet* bindings,
							   const viewDef_t* viewDef, const void* constants, const size_t constantsSize, const idScreenRect* scissorRect = NULL )
{
	const nvrhi::Viewport viewport( ( float )viewDef->viewport.x1, ( float )( viewDef->viewport.x2 + 1 ), ( float )viewDef->viewport.y1, ( float )( viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );
	nvrhi::GraphicsState state;
	state.indexBuffer = {};					// the fork leaves this one member uninitialized
	state.pipeline = pipeline;
	state.framebuffer = target->GetApiObject();
	state.bindings = { bindings };
	state.viewport.addViewport( viewport );
	const nvrhi::Rect scissor = ( scissorRect != NULL && !scissorRect->IsEmpty() )
								? nvrhi::Rect( Max( ( int )viewDef->viewport.x1, ( int )scissorRect->x1 ),
											   Min( ( int )viewDef->viewport.x2 + 1, ( int )scissorRect->x2 + 1 ),
											   Max( ( int )viewDef->viewport.y1, ( int )scissorRect->y1 ),
											   Min( ( int )viewDef->viewport.y2 + 1, ( int )scissorRect->y2 + 1 ) )
								: nvrhi::Rect( viewport );
	state.viewport.addScissorRect( scissor );
	commandList->setGraphicsState( state );
	commandList->setPushConstants( constants, constantsSize );
	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
}

/*
==================
idRenderBackend::MsaaCopyColor

TRACK J ( WP-J17 ): a multisampled main view's copy of the screen for its reflection stages, where every other view blits
_currentRenderHDR into _currentRender ( DrawViewInternal, behind the lit passes ): the multisampled colour drawn so far, one
sample a pixel, into the copy's target ( _currentRender ): r_msaaCopy 1 ( the default ) the samples' plain mean, 0 sample 0,
2 the graphics API's resolve. The reflections so read the frame they are drawn in, as without MSAA ( phase A read the frame
before: a lag of one frame in motion, and a stale picture where no reflection was drawn for a while )
==================
*/
void idRenderBackend::MsaaCopyColor( const viewDef_t* _viewDef, Framebuffer* target )
{
	const int c = R_MsaaCountIndex( globalFramebuffers.msaaSamples );
	const int mean = ( r_msaaCopy.GetInteger() == 1 ) ? 1 : 0;
	if( msaaCopyTarget != target )
	{
		// made for another framebuffer ( the list was made again since )
		for( int i = 0; i < 3; i++ )
		{
			msaaCopyPipeline[i][0] = nullptr;
			msaaCopyPipeline[i][1] = nullptr;
			msaaCopyPipelineFailed[i][0] = false;
			msaaCopyPipelineFailed[i][1] = false;
		}
		msaaCopyTarget = target;
	}
	nvrhi::IGraphicsPipeline* pipeline = ( r_msaaCopy.GetInteger() == 2 ) ? NULL : R_MsaaResolvePipeline( msaaCopyPipeline[c][mean], msaaCopyPipelineFailed[c][mean], msaaResolveVS, msaaCopyPS[c][mean], msaaResolveLayout, target, "reflection copy" );
	if( pipeline != NULL )
	{
		msaaResolveConstants_t constants;
		memset( &constants, 0, sizeof( constants ) );
		nvrhi::BindingSetDesc bindingSetDesc;
		bindingSetDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( msaaResolveConstants_t ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, globalFramebuffers.msaaColor ),
			nvrhi::BindingSetItem::Texture_SRV( 1, globalFramebuffers.msaaColor )		// not read
		};
		nvrhi::BindingSetHandle bindings = bindingCache.GetOrCreateBindingSet( bindingSetDesc, msaaResolveLayout );
		R_MsaaResolveDraw( commandList, pipeline, target, bindings, _viewDef, &constants, sizeof( constants ), s_refractCaptureRectValid ? &s_refractCaptureRect : NULL );
		if( concurrencyStats )
		{
			pc.passDraws[currentPass]++;
		}
	}
	else
	{
		// no pipeline: a box resolve ( _currentRender has _currentRenderHDR's format )
		commandList->resolveTexture( target->GetApiObject()->getDesc().colorAttachments[0].texture, nvrhi::AllSubresources, globalFramebuffers.msaaColor, nvrhi::AllSubresources );
	}
	globalFramebuffers.msaaFBO->Bind();
	ResetGraphicsStateCache();
}

/*
==================
idRenderBackend::MsaaResolveColor

TRACK J ( WP-J17 ): the end of a multisampled main view's multisampled part, behind its fog lights and before its post
process: the colour into _currentRenderHDR matched to the tone curve ( msaa_resolve.ps.hlsl; r_msaaResolve picks another
weight for comparison ), and the glow mask, where the stage loops wrote one, into _glowMask keeping each pixel's brightest
sample whole. _hdr is bound behind it: everything after draws single-sampled, the weapon's mask for the motion vectors
too, against the single-sampled prepass's depth, as in every other view. Timed as MRB_MSAA_RESOLVE
==================
*/
bool idRenderBackend::CanFuseSsrColor( nvrhi::ITexture* frame, const viewDef_t* _viewDef ) const
{
	return !ssrColorCapturedPreTrans && r_ssrFuseResolve.GetBool() && ssrWantColorChain && ssrPass != NULL
		   && ssrPass->ReduceFusedEnabled() && !ssrPass->Sleeping()
		   && SsrWantsWholeColorChain( _viewDef )
		   && !r_ssrTestScrub.GetBool() && !r_ssrTestColorOwed.GetBool()
		   && ssrPass->CanFuseColor( frame, _viewDef->viewport );
}

void idRenderBackend::MsaaResolveColor( const viewDef_t* _viewDef )
{
	msaaActive = false;

	const int c = R_MsaaCountIndex( globalFramebuffers.msaaSamples );
	const int glow = ( glowMaskWritten && globalFramebuffers.msaaGlowMask != NULL && globalFramebuffers.msaaResolveFBO[1] != NULL ) ? 1 : 0;

	ToneMappingParameters toneParms;
	msaaResolveConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	constants.weightExposure = R_ViewExposureScale( _viewDef );
	constants.toneExposure = constants.weightExposure / TONEMAP_ADAPTED_LUMINANCE;
	constants.whitePointInvSquared = 1.0f / ( toneParms.whitePoint * toneParms.whitePoint );
	constants.maxRadiance = Max( r_taaMaxRadiance.GetFloat(), 1.0f );
	constants.weightMode = ( float )idMath::ClampInt( 0, 2, r_msaaResolve.GetInteger() );
	if( glow && r_glowRectOptimize.GetBool() && !glowMaskRect.IsEmpty() )
	{
		constants.glowRect[0] = glowMaskRect.x1;
		constants.glowRect[1] = glowMaskRect.y1;
		constants.glowRect[2] = glowMaskRect.x2;
		constants.glowRect[3] = glowMaskRect.y2;
	}
	else
	{
		constants.glowRect[0] = 0;
		constants.glowRect[1] = 0;
		constants.glowRect[2] = 0x3fffffff;
		constants.glowRect[3] = 0x3fffffff;
	}

	Framebuffer* target = globalFramebuffers.msaaResolveFBO[glow];

	nvrhi::IGraphicsPipeline* pipeline = ( target != NULL ) ? R_MsaaResolvePipeline( msaaResolvePipeline[c][glow], msaaResolvePipelineFailed[c][glow], msaaResolveVS, msaaResolvePS[c][glow], msaaResolveLayout, target, "colour resolve" ) : NULL;
	if( pipeline != NULL )
	{
		nvrhi::BindingSetDesc bindingSetDesc;
		bindingSetDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( msaaResolveConstants_t ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, globalFramebuffers.msaaColor ),
			nvrhi::BindingSetItem::Texture_SRV( 1, glow ? globalFramebuffers.msaaGlowMask : globalFramebuffers.msaaColor )		// not read without the glow
		};
		nvrhi::BindingSetHandle bindings = bindingCache.GetOrCreateBindingSet( bindingSetDesc, msaaResolveLayout );
		R_MsaaResolveDraw( commandList, pipeline, target, bindings, _viewDef, &constants, sizeof( constants ) );
		if( concurrencyStats )
		{
			pc.passDraws[currentPass]++;
		}
	}
	else
	{
		// no pipeline ( said by R_MsaaResolvePipeline where it failed ) or no target: a box resolve, so the picture is whole
		static bool warned = false;
		if( target == NULL && !warned )
		{
			warned = true;
			common->Warning( "MSAA: the colour resolve's framebuffer is missing; a plain resolve takes its place" );
		}
		commandList->resolveTexture( globalImages->currentRenderHDRImage->GetTextureHandle(), nvrhi::AllSubresources, globalFramebuffers.msaaColor, nvrhi::AllSubresources );
		if( glowMaskWritten && globalFramebuffers.msaaGlowMask != NULL )
		{
			commandList->resolveTexture( globalImages->glowMaskImage->GetTextureHandle(), nvrhi::AllSubresources, globalFramebuffers.msaaGlowMask, nvrhi::AllSubresources );
		}
	}

	globalFramebuffers.hdrFBO->Bind();
	ResetGraphicsStateCache();
}

/*
==================
idRenderBackend::MsaaResolveDepth

Track B.1a: resolves single-sampled _currentDepth (via globalFramebuffers.hdrDepthFBO) from multisampled
_msaaDepth using conservative farthest depth (min under reversed-Z) when G-buffer and motion vectors are
not needed, replacing the single-sampled Pass-2 FillDepthBufferFast. Timed as MRB_FILL_DEPTH_BUFFER.
==================
*/
bool idRenderBackend::MsaaResolveDepth( const viewDef_t* _viewDef )
{
	Framebuffer* target = globalFramebuffers.hdrDepthFBO;
	if( _viewDef == NULL || target == NULL || globalFramebuffers.msaaDepth == NULL
			|| msaaResolveVS == nullptr || msaaDepthResolveLayout == nullptr )
	{
		return false;
	}
	if( _viewDef->viewport.x2 < _viewDef->viewport.x1 || _viewDef->viewport.y2 < _viewDef->viewport.y1 )
	{
		return false;
	}
	const int c = R_MsaaCountIndex( globalFramebuffers.msaaSamples );
	if( msaaDepthResolvePS[c] == nullptr )
	{
		return false;
	}
	if( msaaDepthResolveTarget != target )
	{
		for( int i = 0; i < 3; i++ )
		{
			msaaDepthResolvePipeline[i] = nullptr;
			msaaDepthResolvePipelineFailed[i] = false;
		}
		msaaDepthResolveTarget = target;
	}
	if( !msaaDepthResolvePipeline[c] && !msaaDepthResolvePipelineFailed[c] )
	{
		nvrhi::GraphicsPipelineDesc desc;
		desc.bindingLayouts = { msaaDepthResolveLayout };
		desc.VS = msaaResolveVS;
		desc.PS = msaaDepthResolvePS[c];
		desc.primType = nvrhi::PrimitiveType::TriangleList;
		desc.renderState.rasterState.setCullNone();
		desc.renderState.rasterState.enableScissor();
		desc.renderState.depthStencilState.depthTestEnable = true;
		desc.renderState.depthStencilState.depthWriteEnable = true;
		desc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Always;
		desc.renderState.depthStencilState.stencilEnable = false;
		msaaDepthResolvePipeline[c] = deviceManager->GetDevice()->createGraphicsPipeline( desc, target->GetApiObject() );
		if( !msaaDepthResolvePipeline[c] )
		{
			msaaDepthResolvePipelineFailed[c] = true;
			common->Warning( "MSAA: the depth resolve's pipeline could not be made; Pass-2 depth prepass takes its place" );
		}
	}
	if( !msaaDepthResolvePipeline[c] )
	{
		return false;
	}

	nvrhi::BindingSetDesc bindingSetDesc;
	bindingSetDesc.bindings =
	{
		nvrhi::BindingSetItem::Texture_SRV( 0, globalFramebuffers.msaaDepth )
	};
	nvrhi::BindingSetHandle bindings = bindingCache.GetOrCreateBindingSet( bindingSetDesc, msaaDepthResolveLayout );
	if( !bindings )
	{
		return false;
	}

	OPTICK_GPU_EVENT( "Render_MsaaDepthResolve" );
	renderLog.OpenMainBlock( MRB_FILL_DEPTH_BUFFER );
	renderLog.OpenBlock( "Render_MsaaDepthResolve", colorBlue );

	const nvrhi::Viewport viewport( ( float )_viewDef->viewport.x1, ( float )( _viewDef->viewport.x2 + 1 ),
									( float )_viewDef->viewport.y1, ( float )( _viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );
	nvrhi::GraphicsState state;
	state.indexBuffer = {};					// the fork leaves this one member uninitialized
	state.pipeline = msaaDepthResolvePipeline[c];
	state.framebuffer = target->GetApiObject();
	state.bindings = { bindings };
	state.viewport.addViewport( viewport );
	state.viewport.addScissorRect( nvrhi::Rect( viewport ) );
	commandList->setGraphicsState( state );
	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
	if( concurrencyStats )
	{
		pc.passDraws[currentPass]++;
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock( MRB_FILL_DEPTH_BUFFER );

	globalFramebuffers.hdrFBO->Bind();
	ResetGraphicsStateCache();
	ResetViewportAndScissorToDefaultCamera( _viewDef );
	return true;
}

/*
==================
idRenderBackend::BuildHierarchicalDepth

The Hi-Z pyramid from _currentDepth, right behind the view's prepass ( TRACK J, WP-J17: a function of its own since phase A;
a multisampled main view builds it from its single-sampled prepass, as every other view )
==================
*/
void idRenderBackend::BuildHierarchicalDepth()
{
	OPTICK_GPU_EVENT( "Render_HiZ" );
	renderLog.OpenMainBlock( MRB_FILL_HIZ_BUFFER );
	renderLog.OpenBlock( "Render_HiZ" );

	const bool fastHiZ = r_hiZFastDispatch.GetBool();
	if( !fastHiZ || !hiZCleared )
	{
		// cleared to the far plane; the mip reduction keeps the farthest depth ( MODE_MAX, or
		// MODE_MIN under reversed-Z, picked in the BUILTIN_MIPMAPGEN_CS table entry )
		commandList->clearTextureFloat( globalImages->hierarchicalZbufferImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( DEPTH_CONVENTION_CLEAR ) );
		if( fastHiZ )
		{
			hiZCleared = true;
		}
	}

	commonPasses.BlitTexture(
		commandList,
		globalFramebuffers.csDepthFBO[0]->GetApiObject(),
		globalImages->currentDepthImage->GetTextureHandle(),
		&bindingCache );

	int maxLOD = MAX_HIERARCHICAL_ZBUFFERS;
	if( fastHiZ )
	{
		maxLOD = 0;
		if( hiZForceAllMips || r_showDepth.GetInteger() != 0 )
		{
			maxLOD = MAX_HIERARCHICAL_ZBUFFERS;
		}
		else if( viewDef != NULL )
		{
			const bool fogViewEligible = viewDef->isMainView && viewDef->viewEntitys
										 && !( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT | RDF_NOFOG ) );
			if( !R_ViewIsScaled( viewDef ) && fogViewEligible && volumetricFogPass != NULL
					&& BloomPass::FogGlowWantedForView( viewDef ) && volumetricFogPass->HasMedium( viewDef ) )
			{
				maxLOD = Max( maxLOD, 2 );
			}
			if( R_ViewIsScaled( viewDef ) && bloomPass != NULL && BloomPass::WantedForView( viewDef ) )
			{
				const int srcW = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
				const int srcH = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;
				const int dstW = viewDef->windowRect.x2 - viewDef->windowRect.x1 + 1;
				const int dstH = viewDef->windowRect.y2 - viewDef->windowRect.y1 + 1;
				if( srcW == 2 * dstW && srcH == 2 * dstH )
				{
					maxLOD = Max( maxLOD, 3 );
				}
			}
		}
	}

	if( maxLOD > 0 )
	{
		hiZGenPass->Dispatch( commandList, maxLOD );
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
	ResetGraphicsStateCache();
}

// ---- TRACK J ( WP-J35 ): screenshotHDR ( RenderSystem_init.cpp ). The command asks for one copy, draws one frame through
// TakeScreenshot's flow, then reads the copy back and releases it. The copy is _currentRenderHDR as it stands before
// TemporalAAPass in a main 3D view ( isMainView: no portal sky, no subview, no render target, no capture ): single-sampled ( a multisampled view
// resolved into it already ), at the render size ( before supersampling's shrink ). The first such view takes the one copy a
// request makes; the back end's Shutdown releases a texture an error left behind ----
static bool					hdrShotWanted = false;
static bool					hdrShotCopied = false;
static nvrhi::TextureHandle	hdrShotTexture;

void R_HDRShotRequest( bool want )
{
	hdrShotWanted = want;
	hdrShotCopied = false;
	if( !want )
	{
		hdrShotTexture = nullptr;
	}
}

nvrhi::ITexture* R_HDRShotTexture()
{
	return hdrShotCopied ? hdrShotTexture.Get() : NULL;
}

static bool R_HDRShotCopy( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, bool is3D )
{
	if( !hdrShotWanted || !is3D || !viewDef->isMainView || viewDef->isSubview || viewDef->targetRender != NULL || ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) )
	{
		return false;
	}
	nvrhi::ITexture* src = globalImages->currentRenderHDRImage->GetTextureHandle();
	if( src == NULL )
	{
		return false;
	}
	const nvrhi::TextureDesc& srcDesc = src->getDesc();
	// the view's own rectangle ( review stage 2 ): below r_screenFraction 100 the rest of the target holds an older frame's
	// pixels; the rectangle is in the target's texels, as the MSAA resolve's viewport takes it ( R_MsaaResolveDraw )
	const int shotX = Max( 0, ( int )viewDef->viewport.x1 ), shotY = Max( 0, ( int )viewDef->viewport.y1 );
	const int shotW = Min( ( int )srcDesc.width, ( int )viewDef->viewport.x2 + 1 ) - shotX, shotH = Min( ( int )srcDesc.height, ( int )viewDef->viewport.y2 + 1 ) - shotY;
	if( shotW <= 0 || shotH <= 0 || srcDesc.sampleCount != 1 )
	{
		return false;
	}
	if( !hdrShotTexture || hdrShotTexture->getDesc().width != ( uint32_t )shotW || hdrShotTexture->getDesc().height != ( uint32_t )shotH || hdrShotTexture->getDesc().format != srcDesc.format )
	{
		nvrhi::TextureDesc desc;
		desc.width = shotW;
		desc.height = shotH;
		desc.format = srcDesc.format;
		desc.dimension = nvrhi::TextureDimension::Texture2D;
		desc.debugName = "_hdrShot";
		desc.initialState = nvrhi::ResourceStates::CopyDest;
		desc.keepInitialState = true;
		hdrShotTexture = deviceManager->GetDevice()->createTexture( desc );
		if( !hdrShotTexture )
		{
			return false;
		}
	}
	commandList->copyTexture( hdrShotTexture, nvrhi::TextureSlice().setSize( shotW, shotH, 1 ), src, nvrhi::TextureSlice().setOrigin( shotX, shotY, 0 ).setSize( shotW, shotH, 1 ) );
	backEnd.ResetGraphicsStateCache();
	hdrShotCopied = true;
	hdrShotWanted = false;		// one copy a request: an error that leaves the command before its release cannot start a copy every frame
	return true;
}
// ---- END TRACK J ----

/*
==================
idRenderBackend::DrawViewInternal
==================
*/
void idRenderBackend::DrawViewInternal( const viewDef_t* _viewDef, const int stereoEye )
{
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_VIEW_SETUP );
	}

	//OPTICK_EVENT( "Backend_DrawViewInternal" );
	//OPTICK_TAG( "stereoEye", stereoEye );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	//OPTICK_GPU_EVENT( "DrawView" );	// SRS - now in DrawView() for 3D vs. GUI

	bool is3D = _viewDef->viewEntitys && !_viewDef->is2Dgui;
	// ---- TRACK J ( bake prep, step 5 ) ----
	if( is3D )
	{
		R_BakeCountScreenPass( _viewDef, BAKE_PASS_VIEWS );
	}
	const bool bakeCaptureView = R_BakeCaptureSkipsScreenPasses( _viewDef );
	// ---- END TRACK J ----

	// X0 ( H10 ): the previous main-view state ( prevMVP, prevRenderOrigin ) is shared by TAA, motion blur and the
	// fog history. The camera cut is decided once, here, so every reader in this view agrees on it.
	viewHistoryCut = false;
	ssrColorPrebuiltMips = 0;
	ssrColorCapturedPreTrans = false;
	pprPrevCapturedPreTrans = false;
	froxelFogAppliedThisView = false;
	const bool keepsViewHistory = _viewDef->isMainView && _viewDef->viewEntitys
								  && !( _viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE ) );
	const int historyIndex = ( _viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
	if( keepsViewHistory )
	{
		// a jump this far along one axis in one frame is a teleport or a camera change, not motion
		const double cutDistance = 4096.0;
		const idVec3d d = _viewDef->renderOrigin - prevRenderOrigin[historyIndex];

		if( _viewDef->invalidateHistory || fabs( d.x ) > cutDistance || fabs( d.y ) > cutDistance || fabs( d.z ) > cutDistance )
		{
			viewHistoryCut = true;

			if( r_logCameraCuts.GetBool() )
			{
				common->Printf( "camera cut: |d| = %.1f%s\n", sqrt( d.x * d.x + d.y * d.y + d.z * d.z ), _viewDef->invalidateHistory ? " ( map load )" : "" );
			}
		}
	}

	// ---- TRACK V ( V5 ): no draw of this view binds a fog twin before its apply has written the parms ( B22 ), and the fog
	// pass draws every fog light until the apply says which the froxel fog took ----
	froxelFogTranslucent = false;
	froxelFogLightsTaken = false;
	// ---- END TRACK V ----

	// ---- TRACK T ( WP-T1 ) ----
	softParticleDepthValid = false;
	// ---- END TRACK T ----
	// ---- WP-R6 ( Wave 3A ) ----
	gtaoBentNormalForView = false;
	aoImageIsRgba8ForView = R_AoImageIsRgba8();
	// ---- END WP-R6 ----

	// X0 ( D66, B22 ): a binding set that holds a volatile constant buffer which was not written in this command
	// list is a fatal error at the draw. Every 3D view therefore starts with "fog off"; the fog pass ( V1 )
	// overwrites it at the apply slot of the one view that has fog.
	if( is3D )
	{
		froxelFogParms_t fogOff;
		memset( &fogOff, 0, sizeof( fogOff ) );
		commandList->writeBuffer( froxelFogParms, &fogOff, sizeof( fogOff ) );
	}
	froxelGlowView = false;		// WP-J21: until this view's fog apply says otherwise
	// ---- WP-J15 & WP-J25 ( Wave 4C ) ----
	refractSceneTex = NULL;
	refractFrostTex = NULL;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-R8 ( Wave 4D ): scoped monochrome particleQuads AVBOIT ----
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();
	if( avboitPass != NULL )
	{
		avboitPass->BeginView( _viewDef );
	}
	// ---- END WP-R8 ----
	// ---- TRACK J ( WP-J32 ): the bloom reads the scene's images until this view's shrink says otherwise; the fog's
	// window-size parms are this view's only once its apply wrote them ----
	ssBloomView = false;
	ssBloomMask = NULL;
	ssBloomDepth = NULL;
	froxelFogParmsWindowWritten = false;
	taaResolvedThisView = false;
	// ---- END TRACK J ----

	// ugly but still faster than building the string
	if( !is3D )
	{
		if( stereoEye == -1 )
		{
			renderLog.OpenBlock( "Render_DrawView2D_LeftEye", colorRed );
		}
		else if( stereoEye == 1 )
		{
			renderLog.OpenBlock( "Render_DrawView2D_RightEye", colorRed );
		}
		else
		{
			renderLog.OpenBlock( "Render_DrawView2D", colorRed );
		}
	}
	else
	{
		if( stereoEye == -1 )
		{
			renderLog.OpenBlock( "Render_DrawView3D_LeftEye", colorRed );
		}
		else if( stereoEye == 1 )
		{
			renderLog.OpenBlock( "Render_DrawView3D_RightEye", colorRed );
		}
		else
		{
			renderLog.OpenBlock( "Render_DrawView3D", colorRed );
		}
	}

	//-------------------------------------------------
	// guis can wind up referencing purged images that need to be loaded.
	// this used to be in the gui emit code, but now that it can be running
	// in a separate thread, it must not try to load images, so do it here.
	//-------------------------------------------------
	drawSurf_t** drawSurfs = ( drawSurf_t** )&_viewDef->drawSurfs[0];
	const int numDrawSurfs = _viewDef->numDrawSurfs;

	for( int i = 0; i < numDrawSurfs; i++ )
	{
		const drawSurf_t* ds = _viewDef->drawSurfs[ i ];
		if( ds->material != NULL )
		{
			const_cast<idMaterial*>( ds->material )->EnsureNotPurged();
		}
	}

	// SP: reset the graphics state for validation layers
	currentVertexBuffer = nullptr;
	currentIndexBuffer = nullptr;
	currentJointBuffer = nullptr;
	currentVertexOffset = 0;
	currentIndexOffset = 0;
	currentJointOffset = 0;

	// SRS - clear renderparms and initialize/set change status for all binding layout types
	renderProgManager.ZeroUniforms();

	//-------------------------------------------------
	// RB_BeginDrawingView
	//
	// Any mirrored or portaled views have already been drawn, so prepare
	// to actually render the visible surfaces for this view
	//
	// clear the z buffer, set the projection matrix, etc
	//-------------------------------------------------
	ResetViewportAndScissorToDefaultCamera( _viewDef );

	// ensures that depth writes are enabled for the depth clear
	GL_State( GLS_DEFAULT | GLS_CULL_FRONTSIDED, true );

	bool clearColor = false;

	if( _viewDef->renderView.rdflags & RDF_IRRADIANCE )
	{
		globalFramebuffers.envprobeFBO->Bind();
		clearColor = true;
	}
	else if( is3D )
	{
		globalFramebuffers.hdrFBO->Bind();
		if( _viewDef->isRefractMirror )
		{
			clearColor = true;
		}
	}
	else if( viewDef->targetRender )
	{
		viewDef->targetRender->Bind();
	}
	else
	{
		globalFramebuffers.ldrFBO->Bind();
	}
	// ---- WP-J21: the stage loops of a main view drawn into _hdr under the bloom's gate write the glow mask, from the
	// view's first emitting stage on ( DrawShaderPasses ); every other view writes none ----
	glowGateView = is3D && !( _viewDef->renderView.rdflags & RDF_IRRADIANCE ) && globalFramebuffers.hdrGlowFBO != NULL
				   && BloomPass::GateWantedForView( _viewDef );
	glowMaskWritten = false;
	glowMaskCleared = false;
	glowMaskRect.Clear();
	bloodViewCached = NULL;
	// ---- END WP-J21 ----
	// WP-J27: a new view for the styles' slots ( a slot is this view's once a stage of it draws )
	if( glowGateView )
	{
		if( ++glowStyleSerial <= 0 )
		{
			// after 2^31 views: every slot is free again
			glowStyleSerial = 1;
			memset( glowStyleView, 0, sizeof( glowStyleView ) );
		}
		glowStyleOverflow = 0;
	}
	glowStyleDrawSlot = 0.0f;

	// Clear the depth buffer and clear the stencil to 128 for gui masking
	{
		OPTICK_GPU_EVENT( "Render_ClearDepthStencil" );

		GL_Clear( clearColor, true, true, STENCIL_SHADOW_TEST_VALUE, 0.0f, 0.0f, 0.0f, 0.0f );
	}

	//------------------------------------
	// sets variables that can be used by all programs
	//------------------------------------
	{
		//
		// set eye position relative to the render origin ( eye-centred world axes ):
		// vieworg itself at r_cameraRelative 0, about zero otherwise
		//
		const idVec3 relativeEye = R_RelativeEye( viewDef );
		float parm[4];
		parm[0] = relativeEye[0];
		parm[1] = relativeEye[1];
		parm[2] = relativeEye[2];
		parm[3] = 1.0f;

		SetVertexParm( RENDERPARM_GLOBALEYEPOS, parm ); // rpGlobalEyePos

		// sets overbright to make world brighter
		// This value is baked into the specularScale and diffuseScale values so
		// the interaction programs don't need to perform the extra multiply,
		// but any other renderprogs that want to obey the brightness value
		// can reference this.
		float overbright = R_LightScaleForView( _viewDef ) * 0.5f;	// TRACK J ( WP-J33 ): RB-4, 3 in a grid capture
		parm[0] = overbright;
		parm[1] = overbright;
		parm[2] = overbright;
		parm[3] = overbright;
		SetFragmentParm( RENDERPARM_OVERBRIGHT, parm );

		// Set Projection Matrix
		SetVertexParms( RENDERPARM_PROJMATRIX_X, viewDef->projectionRenderMatrix[0], 4 );

		// PSX jitter parms
		if( ( r_renderMode.GetInteger() == RENDERMODE_PSX ) && ( _viewDef->viewEntitys && !_viewDef->is2Dgui ) )
		{
			int	w = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
			int	h = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

			w /= 4;
			h /= 4;

			parm[0] = r_psxVertexJitter.GetFloat() * w;
			parm[1] = r_psxVertexJitter.GetFloat() * h;
			parm[2] = r_psxAffineTextures.GetFloat();
			parm[3] = 0;
		}
		else
		{
			parm[0] = 0;
			parm[1] = 0;
			parm[2] = 0;
			parm[3] = 0;
		}
		// TRACK J ( WP-J9 ): the fourth lane, which no PSX shader reads, is the AO microshadow's strength for the lit passes
		// ( the forward pass's light loop and the two legacy interaction shaders ); 0 leaves their arithmetic as it was
		parm[3] = idMath::ClampFloat( 0.0f, 1.0f, r_aoMicroShadows.GetFloat() );

		SetVertexParm( RENDERPARM_PSX_DISTORTIONS, parm );

		// make sure rpWindowCoord is set even without post processing surfaces in the view
		int x = viewDef->viewport.x1;
		int y = viewDef->viewport.y1;
		int	w = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
		int	h = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

		float windowCoordParm[4];
		windowCoordParm[0] = 1.0f / w;
		windowCoordParm[1] = 1.0f / h;
		windowCoordParm[2] = w;
		windowCoordParm[3] = h;
		SetFragmentParm( RENDERPARM_WINDOWCOORD, windowCoordParm ); // rpWindowCoord
		// ---- MS ( S-b1 EXT ) ----
		// ---- MS ( S1 ) ----
		const int diffuseModel = idMath::ClampInt( 0, 4, r_diffuseModel.GetInteger() );
		float modelValue = 0.0f;
		switch( diffuseModel )
		{
			case 1:
				modelValue = idMath::ClampFloat( 0.0f, 2.0f, r_diffuseOrenNayarScale.GetFloat() );
				break;
			case 2:
				modelValue = idMath::ClampFloat( 1.0f, 2.0f, r_diffuseMinnaertK.GetFloat() );
				break;
			case 3:
				modelValue = idMath::ClampFloat( 0.0f, 1.0f, r_diffuseChanRetro.GetFloat() );
				break;
			case 4:
				modelValue = r_diffuseBurleyRenorm.GetBool() ? 1.0f : 0.0f;
				break;
			default:
				break;
		}
		// ---- END MS ----
		// ---- MS ( S-b2 BUMP ) ----
		const float contrastScale = idMath::ClampFloat( 0.0f, 2.0f, r_normalContrastScale.GetFloat() );
		// ---- END MS ----
		// ---- MS ( S-b2 BEND ) ----
		const float bendStrength = idMath::ClampFloat( 0.0f, 5.0f, r_horizonBendStrength.GetFloat() );
		const float bendOffset = idMath::ClampFloat( 0.0f, 0.5f, r_horizonBendOffset.GetFloat() );
		// ---- END MS ----
		int switchBits = 0;
		// ---- MS ( S2 ) ----
		if( r_lightFacingGate.GetBool() )
		{
			switchBits |= 1;
		}
		// ---- END MS ----
		// ---- MS ( S3 ) ----
		if( r_diffuseSpecularShare.GetBool() )
		{
			switchBits |= 2;
		}
		// ---- END MS ----
		// ---- MS ( T1 ) ----
		if( r_specularAA.GetBool() )
		{
			switchBits |= 8;
		}
		// ---- END MS ----
		// ---- TRACK J ( WP-J12 ) ----
		// the normal maps' baked variance ( red of a packed base or of its _nv2 side file ) widens roughness, added to T1's
		// under the one 0.18 cap: round, a constant of the _def rows, a switch of the _ext twins ( the three sets below )
		const bool nvOn = image_normalVariance.GetBool();
		if( nvOn )
		{
			switchBits |= 16;
			// WP-J12b: the widening shaped by the bumps' direction ( blue ), only beside bit 16; an option of the _ext twins
			// alone ( its registers would cost the _def rows about 0.1 ms a frame, 2026-12-01 )
			if( r_normalVarianceAniso.GetBool() )
			{
				switchBits |= 32;
			}
		}
		// ---- END TRACK J ----

		// ---- MS ( A2 ) ----
		shadingAnisoView = r_anisotropicSpecular.GetBool();
		if( shadingAnisoView )
		{
			switchBits |= 4;
		}
		// ---- END MS ----
		// ---- WP-RETRO ( Wave 1A ): bit 6: the retro lobe's switch. Outside ruledBits, so a view without one
		// keeps its set ( the _def rows never read the bit: a retro draw takes the _ext twin in
		// DrawSingleInteraction, as an anisotropic draw does ) ----
		shadingRetroView = r_retroreflective.GetBool();
		if( shadingRetroView )
		{
			switchBits |= 64;
		}
		// ---- END WP-RETRO ----
		// ---- WP-BC7-SLOTS ( Stage 2 ): per draw, not a switch bit of the view ( bits 10..14 are written in
		// DrawSingleInteraction ); the _def rows never see a slot material, which takes _ext ----
		shadingMaterialSlotsView = r_materialSlots.GetBool();
		// ---- END WP-BC7-SLOTS ----

		// The three sets ( 2026-11-30, the Fable consult B; J12 added 2026-12-01; the owner's defaults 2026-12-05 ). The defaults
		// are: S2 and S3 on, Distant Bump Roughness ( J12 ) on and round ( its stretched mode J12b off ), the Lambert diffuse model,
		// and since 2026-12-05 the owner's settings ( "Update the defaults to use all of my current graphics settings as the default
		// settings" ): T1 on, no bump contrast ( 0 ), no horizon bend ( strength 0 ).
		// - the defaults: the _def rows ( the on options as constants, no other option's code or registers ). A switch decides
		//   the set; the values the _ext twins read from a lane ride in the same lane: T1's strength ( rpShadingTune.w ).
		//   The bend's offset does nothing at strength 0 in any set;
		// - S2, S3 and J12 off, everything else as the plain rows hold it ( the code before the options: T1 off, bump
		//   contrast 1, horizon bend 2.5 at 0.15 ): the plain rows;
		// - any other state ( the stretched mode among them ), or r_shadingExtForce: the _ext twins with every option live.
		// Bit 4 ( A2 ) is per draw, not per view: an anisotropic material's draw takes _ext in DrawSingleInteraction
		const bool othersAsDefault = ( diffuseModel == 0 )
			&& ( contrastScale <= 0.0f )
			&& ( bendStrength <= 0.0f )
			&& ( ( switchBits & 8 ) != 0 );
		const bool othersAsPlain = ( diffuseModel == 0 )
			&& ( idMath::Fabs( contrastScale - 1.0f ) <= 1e-5f )
			&& ( idMath::Fabs( bendStrength - 2.5f ) <= 1e-5f )
			&& ( idMath::Fabs( bendOffset - 0.15f ) <= 1e-5f )
			&& ( ( switchBits & 8 ) == 0 );
		const int ruledBits = 1 | 2 | 16 | 32;			// S2, S3, J12, J12b
		const int ruledOnBits = 1 | 2 | 16;				// the defaults: S2, S3 and J12 on, J12b off
		const bool atRuledDefaults = othersAsDefault && ( switchBits & ruledBits ) == ruledOnBits;
		const bool atToday = othersAsPlain && ( switchBits & ruledBits ) == 0;
		shadingDefView = !r_shadingExtForce.GetBool() && atRuledDefaults;
		shadingExtView = r_shadingExtForce.GetBool() || !( atRuledDefaults || atToday );
		// ---- TRACK K ( the owner's defaults, 2026-12-05 ): shadingSetInfo's record of the last main 3D view ----
		// the view before this one is complete: kept when it was a main view
		if( shadingSetViewMain )
		{
			shadingSetLastMain = shadingSetView;
			shadingSetDrawsLastMain[0] = shadingSetDraws[0];
			shadingSetDrawsLastMain[1] = shadingSetDraws[1];
			shadingSetDrawsLastMain[2] = shadingSetDraws[2];
		}
		shadingSetDraws[0] = shadingSetDraws[1] = shadingSetDraws[2] = 0;
		shadingSetView = shadingExtView ? 1 : ( shadingDefView ? 2 : 0 );
		shadingSetViewMain = _viewDef->isMainView;
		// ---- TRACK K end ----

		const float shading[4] = { ( float )diffuseModel, modelValue, ( float )switchBits, contrastScale };
		// w: T1's filter variance, Tokuyoshi's 1 / ( 2 pi ) times r_specularAAStrength ( 2026-11-30 ); S2's steepness, which held
		// this lane, is the shaders' constant MS_FACING_STEEPNESS ( 8 )
		const float specAAStrength = idMath::ClampFloat( 0.25f, 2.0f, r_specularAAStrength.GetFloat() );
		const float shadingTune[4] = { bendStrength, bendOffset, 0.0f, 0.15915494f * specAAStrength };
		SetFragmentParm( RENDERPARM_SHADING, shading );
		SetFragmentParm( RENDERPARM_SHADING_TUNE, shadingTune );
		// ---- END MS ----
	}

	// ---- TRACK K ( WP-K4 ): whether this view records the reflections' inputs ----
	SsrViewBegin( _viewDef, is3D );
	if( is3D && ( ssrView || pprOpaqueView ) && ssrRtPass != nullptr && r_ssrRtFallback.GetBool() && ssrRtPass->IsValid() && _viewDef->ssrRtView != NULL )
	{
		if( ssrRtPass->PrebuildNewModels( commandList, _viewDef ) )
		{
			ResetGraphicsStateCache();
		}
	}
	// ---- TRACK K end ----

	// ---- H6: pre-view GPU simulation socket (0 us / no state reset when idle) ----
	if( is3D && R_RunPreViewGpuSim( commandList, _viewDef ) )
	{
		ResetGraphicsStateCache();
	}
	// ---- GX6: 5-mip procedural fractal generation before view draws ----
	if( is3D && _viewDef->hasFractalSurfaces && fractalMaterialPass != nullptr && r_fractalQuality.GetInteger() > 0 &&
			fractalMaterialPass->PreViewUpdate( commandList, _viewDef ) )
	{
		ResetGraphicsStateCache();
	}

	//-------------------------------------------------
	// fill the depth buffer and clear color buffer to black except on subviews
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_DEPTH );
	}
	// ---- TRACK J ( WP-J17 ): a multisampled main view ( MsaaView: r_antiAliasing 3 or 4 ) draws its prepass, and from its lit
	// passes to its fog lights, into MSAA's targets ( msaaActive ), cleared here. Where an in-place subview ( a mirror or
	// portal of sort SS_SUBVIEW ) drew its picture into _currentRenderHDR this frame, that picture is seeded into the
	// multisampled colour inside the subviews' scissors ( MRB_MSAA_SEED ), and the prepass's subview surfaces keep it under
	// them. Its depth, sky mask, Hi-Z and normals come from a single-sampled prepass of their own ( below ), its colour and
	// glow mask are resolved before the post process ( MsaaResolveColor ) ----
	const bool msaaView = MsaaView( _viewDef ) && MsaaFindShaders();
	msaaActive = false;
	// the seed's rectangle in the multisampled colour's pixels, held to the image, the ends exclusive; a rectangle with
	// nothing in it seeds nothing, since BlitTexture takes a viewport of 0 x 0 for the whole framebuffer ( the Neon review of
	// phase B, 1 )
	int seedX1 = 0, seedY1 = 0, seedX2 = 0, seedY2 = 0;
	if( msaaView && msaaSubviewDrew && !msaaSubviewRect.IsEmpty() )
	{
		const nvrhi::TextureDesc& colorDesc = globalFramebuffers.msaaColor->getDesc();
		seedX1 = idMath::ClampInt( 0, colorDesc.width, msaaSubviewRect.x1 );
		seedY1 = idMath::ClampInt( 0, colorDesc.height, msaaSubviewRect.y1 );
		seedX2 = idMath::ClampInt( seedX1, colorDesc.width, msaaSubviewRect.x2 + 1 );
		seedY2 = idMath::ClampInt( seedY1, colorDesc.height, msaaSubviewRect.y2 + 1 );
	}
	const bool msaaSeed = seedX2 > seedX1 && seedY2 > seedY1;
	if( _viewDef->isMainView && is3D )
	{
		msaaLastSamples = msaaView ? globalFramebuffers.msaaSamples : 1;
		msaaLastSeeded = msaaSeed;
		msaaLastDepthResolved = false;
		pc.c_msaaSamples = msaaLastSamples;
		pc.c_msaaSeeded = msaaSeed ? 1 : 0;
		msaaSubviewDrew = false;
		msaaSubviewRect.Clear();
	}
	// an in-place subview leaves its picture in _currentRenderHDR for its parent ( R_GenerateSurfaceSubview ), inside its
	// scissor: the union of those, in window pixels, is what the seed copies. Only a subview of a main view that draws
	// multisampled counts: one inside a remote camera's or the portal sky's view is drawn over by that view, and must not
	// make the next main view seed _currentRenderHDR's old rows ( the Neon review of phase B, 1 ). The scissor counts y
	// from the bottom, as OpenGL did, and the window's rows the subview drew into, which the seed copies, from the top:
	// they are turned over as ResetViewportAndScissorToDefaultCamera turns them ( both reviews of phase B, 1 )
	if( is3D && _viewDef->isSubview && _viewDef->subviewSurface != NULL && _viewDef->subviewSurface->material != NULL
			&& _viewDef->subviewSurface->material->GetSort() == SS_SUBVIEW
			&& _viewDef->superView != NULL && MsaaView( _viewDef->superView ) )
	{
		msaaSubviewDrew = true;
		idScreenRect rect;
		rect.x1 = _viewDef->viewport.x1 + _viewDef->scissor.x1;
		rect.x2 = _viewDef->viewport.x1 + _viewDef->scissor.x2;
		rect.y1 = _viewDef->viewport.y2 - _viewDef->scissor.y2;
		rect.y2 = _viewDef->viewport.y2 - _viewDef->scissor.y1;
		rect.Expand();		// a pixel each way
		msaaSubviewRect.Union( rect );
	}
	msaaDepthOnlyEligible = false;
	if( msaaView )
	{
		globalFramebuffers.msaaFBO->Bind();
		// cleared as the frame's debug clear cleared _hdr where that is on ( r_clear, r_singleArea, r_showOverDraw ), else (0,0,0,1)
		float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
		const bool debugClear = R_DebugClearColor( clear );
		if( ( !r_depthOnlyPrepass.GetBool() || msaaSeed ) && !debugClear )
		{
			clear[3] = 0.0f;
		}
		GL_Clear( true, true, true, STENCIL_SHADOW_TEST_VALUE, clear[0], clear[1], clear[2], clear[3] );
		if( msaaSeed )
		{
			renderLog.OpenMainBlock( MRB_MSAA_SEED );
			renderLog.OpenBlock( "Render_MsaaSeed", colorBlue );
			const nvrhi::TextureDesc& colorDesc = globalFramebuffers.msaaColor->getDesc();
			BlitParameters seedParms;
			seedParms.targetFramebuffer = globalFramebuffers.msaaColorFBO->GetApiObject();
			seedParms.targetViewport = nvrhi::Viewport( ( float )seedX1, ( float )seedX2, ( float )seedY1, ( float )seedY2, 0.0f, 1.0f );
			seedParms.sourceTexture = globalImages->currentRenderHDRImage->GetTextureHandle();
			seedParms.sourceBox = idVec4( seedX1 / ( float )colorDesc.width, seedY1 / ( float )colorDesc.height, ( seedX2 - seedX1 ) / ( float )colorDesc.width, ( seedY2 - seedY1 ) / ( float )colorDesc.height );
			seedParms.sampler = BlitSampler::Point;
			commonPasses.BlitTexture( commandList, seedParms, &bindingCache );
			renderLog.CloseBlock();
			renderLog.CloseMainBlock( MRB_MSAA_SEED );
		}
		ResetGraphicsStateCache();
		msaaActive = true;
		msaaDepthOnlyEligible = !msaaSeed && !debugClear;
	}
	// ---- END TRACK J ----
	const bool optStages = r_stagePassOptimize.GetBool();
	const bool needGtaoGbuffer = r_useSSAO.GetBool() && gtaoPass != NULL && gtaoPass->IsValid()
								 && !_viewDef->isSubview && _viewDef->viewEntitys != NULL
								 && !( _viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_IRRADIANCE ) );
	const bool needSsrGbuffer = ssrView || ssrChainView || ssrCensusView || pprOpaqueView;
	const bool needBloodGbuffer = _viewDef->hasBumpyEnv2 || _viewDef->ssrBlood || _viewDef->ssrGlass;
	const bool needRetroGbuffer = _viewDef->isMainView && r_renderMode.GetInteger() != RENDERMODE_DOOM && !_viewDef->targetRender;
	const bool needDebugGbuffer = ( r_showDepth.GetInteger() != 0 ) || r_ssaoDebug.GetBool() || ( tr.testImage != NULL );
	const bool needGbuffer = is3D && !_viewDef->isRefractMirror && ( !optStages
									   || ( !( _viewDef->renderView.rdflags & RDF_IRRADIANCE )
											&& ( needGtaoGbuffer || needSsrGbuffer || needBloodGbuffer || needRetroGbuffer || needDebugGbuffer ) ) );

	FillDepthBufferFast( drawSurfs, numDrawSurfs );
	msaaDepthOnlyEligible = false;

	// ---- TRACK J ( WP-J17 ): a multisampled main view draws its prepass a second time, single-sampled into _currentDepth
	// ( cleared with the view above ), and its fog sky mask, Hi-Z and G-buffer normals from that depth as every other view
	// does, so every screen-space reader ( SSAO, the fog, the reflections, the motion vectors, TAA, the post process ) reads
	// the pixel's own centre as without MSAA. Phase B: about a third of the cost of a multisampled G-buffer and its resolve
	// to one sample a pixel. The multisampled passes resume at the lit passes. It writes depth alone ( depthFillMask ): its
	// colour, black and the subview surfaces' modulation of _currentRenderHDR, is read by nothing before the colour resolve
	// overwrites the view's _currentRenderHDR ( both reviews of phase B, 4 / 5 ).
	// Track B.1a: when G-buffer and motion vectors are not needed (and sampleRateShading is supported for per-sample fog),
	// resolve conservative farthest depth from _msaaDepth instead of re-rasterizing Pass-2 geometry ----
	bool msaaDepthResolved = false;
	if( msaaView )
	{
		msaaActive = false;
		const bool motionWanted = MotionVectorsWanted();
		const bool sampleRateOk = ( deviceManager != NULL && deviceManager->GetSampleRateShadingSupported() );
		const bool allowDepthResolve = ( r_msaaDepthResolve.GetInteger() >= 1 ) && !needGbuffer && !motionWanted && sampleRateOk && ( r_showLightCount.GetInteger() == 0 );
		if( allowDepthResolve && MsaaResolveDepth( _viewDef ) )
		{
			msaaDepthResolved = true;
		}
		else
		{
			globalFramebuffers.hdrFBO->Bind();
			ResetGraphicsStateCache();
			depthFillMask = GLS_COLORMASK | GLS_ALPHAMASK;
			FillDepthBufferFast( drawSurfs, numDrawSurfs );
			depthFillMask = 0;
		}
		if( _viewDef->isMainView && is3D )
		{
			msaaLastDepthResolved = msaaDepthResolved;
		}
		if( r_msaaDepthResolveDebug.GetInteger() > 0 && _viewDef->isMainView && is3D )
		{
			const char* reason = msaaDepthResolved ? "active"
								 : ( r_msaaDepthResolve.GetInteger() < 1 ) ? "cvar=0"
								 : needGbuffer ? "needGbuffer"
								 : motionWanted ? "motionVectors"
								 : !sampleRateOk ? "noSampleRateShading"
								 : ( r_showLightCount.GetInteger() != 0 ) ? "showLightCount"
								 : "resolveFailed";
			static int s_lastMode = -1;
			static const char* s_lastReason = NULL;
			const int mode = msaaDepthResolved ? 1 : 0;
			if( r_msaaDepthResolveDebug.GetInteger() >= 2 )
			{
				if( ( tr.frameCount % 60 ) == 0 )
				{
					common->Printf( "MSAA depth resolve: %s (samples=%d cvar=%d needGbuffer=%d motion=%d)\n",
									reason, globalFramebuffers.msaaSamples, r_msaaDepthResolve.GetInteger(), needGbuffer ? 1 : 0, motionWanted ? 1 : 0 );
				}
			}
			else if( s_lastMode != mode || s_lastReason != reason )
			{
				s_lastMode = mode;
				s_lastReason = reason;
				common->Printf( "MSAA depth resolve: %s (samples=%d cvar=%d needGbuffer=%d motion=%d)\n",
								reason, globalFramebuffers.msaaSamples, r_msaaDepthResolve.GetInteger(), needGbuffer ? 1 : 0, motionWanted ? 1 : 0 );
			}
		}
	}
	// ---- END TRACK J ----

	//puncho - reconcile: account for the renderer upgrade pass.
	if( concurrencyStats )
	{
		MarkBackendPass( BP_FOG_SKY );
	}
	// X0 ( C8 ): the one view the froxel fog runs in. froxelApplied guards the apply: true from the start
	// everywhere else.
	const bool fogEligible = _viewDef->isMainView && _viewDef->viewEntitys
							 && !( _viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT | RDF_NOFOG ) );
	bool froxelApplied = !fogEligible;

	// the fog's sky mask ( V1, D52 ); it opens no main block
	if( volumetricFogPass && fogEligible )
	{
		if( !r_stagePassOptimize.GetBool() || volumetricFogPass->HasMedium( _viewDef ) )
		{
			OPTICK_GPU_EVENT( "Render_FogSkyMask" );
			volumetricFogPass->DrawSkyMask( commandList, _viewDef, msaaDepthResolved );
			ResetGraphicsStateCache();
		}
	}

	//-------------------------------------------------
	// build hierarchical depth buffer
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_HIZ );
	}
	// ---- TRACK T ( WP-T1 ) ----
	const bool softDepthTarget = R_SoftParticleDepthTarget( _viewDef );
	const bool hiZBuiltThisView = R_UseHiZ() && is3D && !bakeCaptureView && !_viewDef->isRefractMirror;
	if( hiZBuiltThisView )		// TRACK J ( bake prep, step 5 ): not in a bake's own captures
	{
		BuildHierarchicalDepth();
		hiZValidThisView = true;
		R_BakeCountScreenPass( _viewDef, BAKE_PASS_HIZ );		// TRACK J ( bake prep, step 5 )
		// ---- TRACK K ( WP-K4 ): the nearest-depth pyramid, from the Hi-Z's mip 0 ( the single-sampled depth in every mode ) ----
		if( ssrChainView )		// WP-K6: a blood view makes the images and the view's sizes here too
		{
			// review K-b, stage 2, 5: the pyramid and the trace's images only in a view that traces ( ssrView );
			// WP-PPR1 allocates _ssrResolved even when r_ssr == 0 without tracing/building _ssrDepth
			const bool needSsrDepthPyramid = ( ssrView && ( !SsrUsesAllRays( _viewDef ) || ssrPass->DumpArmed() ) ) || ( pprOpaqueView && !SsrUsesPlanarRays( _viewDef ) );
			const bool needPprTrace = pprOpaqueView && r_ssrRtFallback.GetBool();
			nvrhi::ITexture* hiZTex = globalImages->hierarchicalZbufferImage->GetTextureHandle();
			bool ssrDepthOk = false;
			if( needSsrDepthPyramid )
			{
				R_BakeCountScreenPass( _viewDef, BAKE_PASS_SSR_DEPTH );		// TRACK J ( bake prep, step 5 )
				OPTICK_GPU_EVENT( "Render_SsrDepth" );
				renderLog.OpenMainBlock( MRB_SSR_DEPTH );
				renderLog.OpenBlock( "Render_SsrDepth" );
				ssrDepthOk = ssrPass->BuildDepth( commandList, hiZTex, _viewDef->viewport, true, ssrView || pprOpaqueView, ssrView || needPprTrace, ssrFrameIndex, ssrWantColorChain );
				renderLog.CloseBlock();
				renderLog.CloseMainBlock( MRB_SSR_DEPTH );
				ResetGraphicsStateCache();
			}
			else
			{
				ssrDepthOk = ssrPass->EnsureRtImages( commandList, hiZTex, _viewDef->viewport, ssrView || pprOpaqueView, ssrView || needPprTrace, ssrWantColorChain );
			}
			if( !ssrDepthOk )
			{
				ssrView = false;
				ssrChainView = false;		// WP-K6
				ssrWantColorChain = false;
				pprOpaqueView = false;
				pprWantPrevColor = false;
			}
		}
		// ---- TRACK K end ----
		if( softDepthTarget && _viewDef->softParticles )
		{
			softParticleDepthValid = true;
			WriteSoftParticleViewParms();
		}
	}
	else if( !_viewDef->isRefractMirror )
	{
		const bool wantSoftDepth = softDepthTarget && _viewDef->softParticles && ViewHasSoftParticles( drawSurfs, numDrawSurfs );
		const bool wantRefractDepth = softDepthTarget && is3D && !bakeCaptureView && !r_skipTranslucent.GetBool()
									  && r_refract.GetBool() && _viewDef->hasRefractSurfaces
									  && !( _viewDef->renderView.rdflags & RDF_IRRADIANCE )
									  && globalFramebuffers.csDepthFBO[0] != NULL && globalImages->currentDepthImage != NULL;
		if( wantSoftDepth || wantRefractDepth )
		{
			OPTICK_GPU_EVENT( "SoftParticle_Depth" );
			renderLog.OpenMainBlock( MRB_SOFT_PARTICLE_DEPTH );
			renderLog.OpenBlock( "SoftParticle_Depth" );
			// no clear: the blit writes every texel of mip 0 ( _cszBuffer and _currentDepth are both the render size ), and the shader reads mip 0 alone
			commonPasses.BlitTexture( commandList, globalFramebuffers.csDepthFBO[0]->GetApiObject(), globalImages->currentDepthImage->GetTextureHandle(), &bindingCache );
			renderLog.CloseBlock();
			renderLog.CloseMainBlock();
			ResetGraphicsStateCache();
			if( wantRefractDepth )
			{
				hiZValidThisView = true;
			}
			if( wantSoftDepth )
			{
				softParticleDepthValid = true;
				WriteSoftParticleViewParms();
			}
		}
	}
	// ---- END TRACK T ----

	//-------------------------------------------------
	// FIXME, OPTIMIZE: merge this with FillDepthBufferFast like in a light prepass deferred renderer
	//
	// fill the geometric buffer with normals and roughness
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_GBUFFER );
	}
	if( needGbuffer )
	{
		//OPTICK_EVENT( "Render_GeometryBuffer" );
		OPTICK_GPU_EVENT( "Render_GeometryBuffer" );

		// ---- TRACK K ( WP-K4 ): a census's counters, cleared right before the G-buffer that adds into them ----
		if( ssrCensusView )
		{
			ssrCensusView = ssrPass->CensusBegin( commandList );
			ResetGraphicsStateCache();
		}
		// ---- TRACK K end ----
		AmbientPass( drawSurfs, numDrawSurfs, true );
		// ---- TRACK K ( WP-K4 ) ----
		ssrRoughSurf = false;
		if( ssrCensusView )
		{
			ssrPass->CensusEnd( commandList, tr.frameCount );
			ssrCensusView = false;
		}
		// ---- TRACK K end ----
		// ---- WP-DEC1 / H5 ( Wave 3A ): stamp runtime decalNormals + H5 G-buffer stamps before GTAO and SSR read _currentNormals ----
		RB_StampDecalNormals( drawSurfs, numDrawSurfs );
		RB_RunH5GbufferStamps( _viewDef );
		// ---- END WP-DEC1 / H5 ----
	}

	//-------------------------------------------------
	// build hierarchical depth buffer and SSAO render target
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_SSAO );
	}
	// ---- GTAO ( 2026-12-03 ) ----
	DrawGtao( _viewDef );
	aoImageIsRgba8ForView = R_AoImageIsRgba8();
	AoDumpView( _viewDef );		// aoDump
	// ---- GTAO end ----

	//-------------------------------------------------
	// render all light <-> geometry interactions to a depth buffer atlas
	//-------------------------------------------------
	//puncho - reconcile: account for the renderer upgrade pass.
	if( concurrencyStats )
	{
		MarkBackendPass( BP_SHADOW );
	}
	ShadowAtlasPass( _viewDef );			// moved up: the lit pass and the fog inject sample the atlas ( H1 )
	if( lightFroxelPass != NULL )
	{
		lightFroxelPass->Render( commandList, _viewDef );	// WP-L1: fills froxel shadow atlas & stamps RLF_LIGHTFROXEL before recordLights upload
	}
	//puncho - reconcile: account for the renderer upgrade pass.
	if( concurrencyStats )
	{
		MarkBackendPass( BP_LIGHT_LISTS );
	}
	R_BuildShadowRows( _viewDef );			// C2 rows; a no-op until F1

	//puncho - reconcile: account for the renderer upgrade pass.
	if( concurrencyStats )
	{
		MarkBackendPass( BP_VOLUMETRICS );
	}
	if( fogEligible )
	{
		if( !optStages || ( volumetricFogPass != NULL && volumetricFogPass->HasMedium( _viewDef ) ) )
		{
			// froxel inject, resolve, integrate ( V1 ). The pair stays even while the pass is NULL: the block's HUD row
			OPTICK_GPU_EVENT( "Render_Volumetrics" );
			renderLog.OpenMainBlock( MRB_VOLUMETRICS );
			if( volumetricFogPass )
			{
				volumetricFogPass->Render( commandList, _viewDef );
			}
			renderLog.CloseMainBlock( MRB_VOLUMETRICS );
			ResetGraphicsStateCache();
		}
		else if( volumetricFogPass != NULL )
		{
			volumetricFogPass->RunIdleBookkeeping( _viewDef );
			froxelApplied = true;
		}
	}

	// ---- WP-R7 ( Wave 3B / D3 ): run SSR/PPR + RT fallback after VolumetricFogPass::Render so reflected rays sample current m_Integrated ----
	if( needGbuffer )
	{
		SsrTraceView( _viewDef );
	}
	// ---- END WP-R7 ----

	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): upload per-view SSS profile buffer before MSAA/HDR passes ----
	sssViewMaterials.Clear();
	if( is3D && _viewDef->hasSssSurfaces && ( r_sss.GetBool() || r_transmission.GetBool() ) )
	{
		RB_UploadSssProfiles( _viewDef );
	}
	// ---- END WP-SSS0/1 + WP-J14 ----

	// ---- TRACK J ( WP-J17 ): the lit passes, stages, translucents, particles and fog lights of a multisampled main view draw
	// into MSAA's targets, depth-equal against its multisampled prepass, until MsaaResolveColor ----
	if( msaaView )
	{
		globalFramebuffers.msaaFBO->Bind();
		ResetGraphicsStateCache();
		msaaActive = true;
	}
	// ---- END TRACK J ----

	//-------------------------------------------------
	// render static lighting and consider SSAO results
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		//puncho - reconcile: the no-list forward fallback and probe bakes keep the ambient interval.
		MarkBackendPass( _viewDef->listsBuilt && !( _viewDef->renderView.rdflags & RDF_IRRADIANCE ) ? BP_FORWARD : BP_AMBIENT );
	}
	if( is3D )
	{
		OPTICK_GPU_EVENT( "Render_ForwardPass" );		// this zone was "Render_AmbientPass"

		if( _viewDef->renderView.rdflags & RDF_IRRADIANCE )
		{
			AmbientPass( drawSurfs, numDrawSurfs, false );	// probe bakes keep the ambient pass ( D6 )
		}
		else
		{
			ForwardPass( drawSurfs, numDrawSurfs, false );
		}
	}

	//-------------------------------------------------
	// main light renderer
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_INTER_TEXTURE );
	}
	DrawInteractions( _viewDef );
	if( is3D )
	{
		RB_RunH5PostForwardStamps( _viewDef );
	}
	//puncho - reconcile: account for the renderer upgrade pass.
	if( concurrencyStats )
	{
		MarkBackendPass( BP_LIGHT_DIFF );
	}
	// ---- TRACK F: the twin difference passes ( D49, D79 ) ----
	if( is3D )
	{
		LightDiffPass( drawSurfs, numDrawSurfs );		// r_showLightDiff 2 in a listing view; returns at once otherwise
	}
	// ---- END TRACK F ----

	//-------------------------------------------------
	// resolve the screen for SSR
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_SSR );
	}
	// TRACK J ( WP-J32 ): above factor 1 only where a surface reads it ( R_SupersampleFirstCopyWanted )
	// TRACK K ( WP-K6 ): its one reader left is the portal sky, which needs neither the blood's switch nor the Hi-Z ( Neon's review, 5 )
	// TRACK J ( bake prep, step 5 ): not in a bake's own captures, where nothing reads it ( reflection stages are skipped
	// there; since review K-b the portal sky binds its own image, and readsSceneCopy is false for every material )
	if( is3D && !bakeCaptureView && !_viewDef->isRefractMirror && R_SupersampleFirstCopyWanted( _viewDef ) )
	{
		OPTICK_GPU_EVENT( "Resolve_Screen4SSR" );
		R_BakeCountScreenPass( _viewDef, BAKE_PASS_SCENE_COPY );		// TRACK J ( bake prep, step 5 )

		if( msaaView )
		{
			// ---- TRACK J ( WP-J17 ): the multisampled colour drawn so far into _currentRender, one sample a pixel, for this
			// frame's reflection stages ( MsaaCopyColor; a multisampled view is never scaled, so the target is _currentRender ),
			// only where a surface of the view reads that copy ( a reflection stage, the portal sky ), as a scaled view's first
			// copy: reading the multisampled colour in the middle of the frame costs the graphics card a decompression of it ----
			if( _viewDef->readsSceneCopy || r_supersampleCopyAlways.GetBool() )
			{
				renderLog.OpenMainBlock( MRB_MSAA_COPY );
				renderLog.OpenBlock( "Copy the multisampled colour to _currentRender" );
				MsaaCopyColor( _viewDef, globalFramebuffers.postProcFBO );
				renderLog.CloseBlock();
				renderLog.CloseMainBlock( MRB_MSAA_COPY );
			}
			ResetGraphicsStateCache();
			// ---- END TRACK J ----
		}
		else
		{
			renderLog.OpenBlock( "Blit to _currentRender" );

			BlitParameters blitParms;
			nvrhi::IFramebuffer* currentFB = ( nvrhi::IFramebuffer* )currentFrameBuffer->GetApiObject();
			blitParms.sourceTexture = currentFB->getDesc().colorAttachments[0].texture;
			// ---- TRACK J ( WP-J32 ): in a scaled view the render-size scene's copy, whole image to whole image, which
			// _currentRender then binds; _currentRender itself, at the window's size, in every other view ----
			Framebuffer* copyTarget = R_SupersampleCopyTarget( _viewDef, blitParms.sourceTexture, blitParms.sourceBox );
			blitParms.targetFramebuffer = copyTarget->GetApiObject(); // _currentRender image
			blitParms.targetViewport = nvrhi::Viewport( copyTarget->GetWidth(), copyTarget->GetHeight() );
			ssSceneCopyBound = ( copyTarget != globalFramebuffers.postProcFBO );
			// ---- END TRACK J ----
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
			ResetGraphicsStateCache();

			renderLog.CloseBlock();
		}
	}

	//-------------------------------------------------
	// now draw any non-light dependent shading passes
	//-------------------------------------------------

	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_STAGES );
	}
	if( ssrChainView && ( _viewDef->ssrBlood || _viewDef->ssrGlass ) && r_useSSR.GetBool() && r_ssrTestColorOwed.GetBool() && ssrPass != NULL )
	{
		ssrPass->CompleteColor( commandList );
		ResetGraphicsStateCache();
	}
	int processed = 0;
	const bool drawShaderPasses = !r_skipShaderPasses.GetBool();
	float guiScreenOffset = 0.0f;
	const bool willApplyFog = is3D && !froxelApplied && ( !optStages || ( volumetricFogPass != NULL && volumetricFogPass->CanApply( _viewDef ) ) );
	const bool hasTransInteractions = is3D && ( !optStages || R_ViewHasTranslucentInteractions( _viewDef ) );
	const bool hasFwdTranslucent = is3D && !( _viewDef->renderView.rdflags & RDF_IRRADIANCE )
								   && ( !optStages || R_ViewHasForwardTranslucent( _viewDef, drawSurfs, numDrawSurfs, pprTranslucentView ) );
	const bool hasH5PostForwardStamps = false;	// WP-DEC1 / H5 hook: wire future active post-forward stamp check here
	const bool refractView = is3D && !bakeCaptureView && r_refract.GetBool()
							 && !r_skipTranslucent.GetBool()
							 && _viewDef->hasRefractSurfaces
							 && !_viewDef->isRefractMirror
							 && !( _viewDef->renderView.rdflags & RDF_IRRADIANCE );
	const bool hasAvboitParticles = is3D && avboitPass != NULL && avboitPass->IsActiveForView()
									&& !r_skipTranslucent.GetBool() && !r_skipShaderPasses.GetBool()
									&& !( _viewDef->viewEntitys && r_skipAmbient.GetBool() )
									&& !( _viewDef->renderView.rdflags & RDF_IRRADIANCE )
									&& !_viewDef->isXraySubview
									&& avboitPass->HasCandidateSurfaces( _viewDef, drawSurfs, numDrawSurfs, stereoEye );
	const bool needMidStageSplit = is3D && ( !optStages || willApplyFog || hasTransInteractions || hasFwdTranslucent || hasH5PostForwardStamps || refractView || hasAvboitParticles || ( _viewDef->ssrGlass && r_useSSR.GetBool() ) );

	if( drawShaderPasses )
	{
		if( optStages && glowGateView && !glowMaskCleared && ViewHasActiveGlowStage( drawSurfs, numDrawSurfs, stereoEye ) )
		{
			glowMaskCleared = true;
			if( msaaActive && globalFramebuffers.msaaGlowMask != NULL )
			{
				commandList->clearTextureFloat( globalFramebuffers.msaaGlowMask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
			}
			else
			{
				commandList->clearTextureFloat( globalImages->glowMaskImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
			}
			ResetGraphicsStateCache();
		}

		OPTICK_GPU_EVENT( "Render_GenericShaderPasses" );

		// one pair spans the first call, the slot below and the resumed call ( D70 ); the blocks nested in it
		// are closed with their ids and the HUD subtracts their time from this one
		renderLog.OpenMainBlock( MRB_DRAW_SHADER_PASSES );
		if( _viewDef->viewEntitys != NULL )
		{
			// guiScreenOffset will be 0 in non-gui views
			guiScreenOffset = 0.0f;
		}
		else
		{
			guiScreenOffset = stereoEye * _viewDef->renderView.stereoScreenSeparation;
		}
		// every 3D view stops at its first blended surface ( sort >= SS_FAR ) only when mid-stage passes will run
		processed = DrawShaderPasses( drawSurfs, numDrawSurfs, guiScreenOffset, stereoEye, needMidStageSplit ? DSP_PRE_FAR : DSP_ALL );
	}

	if( is3D )
	{
		//puncho - reconcile: account for the renderer upgrade pass.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_VOLUMETRICS_APPLY );
		}
		if( willApplyFog )
		{
			// the fog apply ( V1 ): once per fog-eligible view, also when the shader passes are skipped
			OPTICK_GPU_EVENT( "Render_VolumetricsApply" );
			renderLog.OpenMainBlock( MRB_VOLUMETRICS_APPLY );
			if( volumetricFogPass )
			{
				if( volumetricFogPass->CanApply( _viewDef ) )
				{
					froxelFogAppliedThisView = true;
				}
				volumetricFogPass->Apply( commandList, _viewDef );
			}
			renderLog.CloseMainBlock( MRB_VOLUMETRICS_APPLY );
			froxelApplied = true;
			ResetGraphicsStateCache();
		}
		else if( !optStages )
		{
			// even an empty main-block pair ends the Vulkan render pass ( S69 )
			ResetGraphicsStateCache();
		}

		// Capture post-fog, pre-translucent scene color for _pprPrevColor & _ssrColor (un-fogged in BuildColorFused
		// when froxel fog applied) so translucent surfaces never bake into next frame's reflection history and
		// VolumetricFogPass::Apply runs while MSAA targets remain hot in cache.
		const bool bloodUsesChain = _viewDef->ssrBlood && r_useSSR.GetBool();
		const bool wantUnfoggedCapture = froxelFogAppliedThisView && r_ssrFogAttenuate.GetBool() && !bloodUsesChain
										  && ( ( ssrView && !SsrUsesAllRays( _viewDef ) ) || pprWantPrevColor || ( _viewDef->ssrGlass && r_useSSR.GetBool() ) );
		const bool hasTranslucentOrPost = refractView || pprTranslucentView || hasTransInteractions || hasFwdTranslucent || hasAvboitParticles || ( drawShaderPasses && ( !optStages || needMidStageSplit ) && processed < numDrawSurfs );
		if( ( ssrWantColorChain || pprWantPrevColor ) && ssrPass != NULL && ssrPass->IsValid() && !ssrPass->Sleeping() && ( hasTranslucentOrPost || wantUnfoggedCapture ) )
		{
			const bool needPreTransPpr = !pprPrevCapturedPreTrans && pprWantPrevColor && pprPass != NULL && pprPass->IsValid();
			const bool needPreTransSsr = !ssrColorCapturedPreTrans && ssrWantColorChain && !bloodUsesChain;
			// the copy of the screen this capture makes under MSAA is shared with translucent PPR / refraction
			// only when neither AVBOIT nor lit translucent interactions draw between; when fused MSAA capture is
			// available, let CaptureReflectionHistory use its zero-copy fused MSAA path so refraction does only its
			// single scissored refractUnionRect MsaaCopyColor
			const bool fusedMsaaAvail = msaaActive && needPreTransSsr && r_msaaCopy.GetInteger() == 1
										&& ssrPass->ReduceFusedEnabled()
										&& ssrPass->CanBuildColorFusedMsaa( globalFramebuffers.msaaSamples );
			const bool copySharedLater = !r_skipTranslucent.GetBool() && !hasTransInteractions && !hasAvboitParticles
										 && ( pprTranslucentView || ( refractView && !fusedMsaaAvail ) );
			CaptureReflectionHistory( _viewDef, needPreTransPpr, needPreTransSsr, wantUnfoggedCapture, copySharedLater );
			if( ssrColorCapturedPreTrans && _viewDef->ssrGlass && r_useSSR.GetBool() && ssrPass != NULL )
			{
				ssrPass->CompleteColor( commandList );
				ResetGraphicsStateCache();
			}
		}
		if( volumetricFogPass != NULL )
		{
			volumetricFogPass->ClearSkyMask();
		}

		// ---- WP-R8 ( Wave 4D ): render particleQuads AVBOIT after pre-translucent reflections capture, before refract/translucent passes ----
		if( hasAvboitParticles && processed < numDrawSurfs )
		{
			avboitRanThisView = avboitPass->Render( commandList, _viewDef, drawSurfs + processed, numDrawSurfs - processed, stereoEye, guiScreenOffset );
			if( avboitRanThisView )
			{
				// Force subsequent refract glass / translucent PPR to re-capture post-AVBOIT smoke into _currentRender,
				// while opaque _pprPrevColor / _ssrColor stay particle-free.
				pprCapturedSceneColor = NULL;
				if( r_particleOIT.GetInteger() >= 2 && avboitPass->HasAlphaThisView() && _viewDef->viewport.x1 == 0 && _viewDef->viewport.y1 == 0 )
				{
					avboitDistortionValid = true;
					avboitDistortionParms = avboitPass->GetHeatHazeParms( _viewDef );
				}
			}
		}
		// ---- END WP-R8 ----

		// Scan active refract surfaces upfront to compute tight slice bound (lastActiveRefractIdx) and scissor union.
		// Everything after lastActiveRefractIdx (foreground SS_MEDIUM translucents in front of the nearest window,
		// plus SS_CLOSE..SS_NEAREST) stays in [processed, numDrawSurfs) and composites cleanly on top of glass.
		idScreenRect refractUnionRect;
		refractUnionRect.Clear();
		int numActiveRefract = 0;
		int lastActiveRefractIdx = -1;
		bool anyActiveFrost = false;
		if( refractView )
		{
			for( int i = 0; i < numDrawSurfs; i++ )
			{
				const drawSurf_t* surf = drawSurfs[i];
				if( !RB_IsActiveRefractSurface( _viewDef, surf, stereoEye ) )
				{
					continue;
				}
				const idMaterial* shader = surf->material;
				numActiveRefract++;
				lastActiveRefractIdx = i;
				if( shader->RefractUsesFrost() )
				{
					anyActiveFrost = true;
				}
				if( !r_useScissor.GetBool() || surf->scissorRect.IsEmpty() )
				{
					idScreenRect fullRect;
					fullRect.Clear();
					fullRect.x1 = _viewDef->viewport.x1;
					fullRect.y1 = _viewDef->viewport.y1;
					fullRect.x2 = _viewDef->viewport.x2;
					fullRect.y2 = _viewDef->viewport.y2;
					refractUnionRect.Union( fullRect );
				}
				else
				{
					idScreenRect r;
					r.Clear();
					r.x1 = Max( ( int )_viewDef->viewport.x1, _viewDef->viewport.x1 + surf->scissorRect.x1 );
					r.x2 = Min( ( int )_viewDef->viewport.x2, _viewDef->viewport.x1 + surf->scissorRect.x2 );
					r.y1 = Max( ( int )_viewDef->viewport.y1, _viewDef->viewport.y2 - surf->scissorRect.y2 );
					r.y2 = Min( ( int )_viewDef->viewport.y2, _viewDef->viewport.y2 - surf->scissorRect.y1 );
					if( !r.IsEmpty() )
					{
						refractUnionRect.Union( r );
					}
				}
			}
		}

		//puncho - reconcile: account for the renderer upgrade pass.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_INTER_TRANSLUCENT );
		}
		bool skippedRefractTransInter = false;
		if( hasTransInteractions )
		{
			// lit translucent light, after the apply ( D83 )
			OPTICK_GPU_EVENT( "Render_Interactions_Translucent" );
			renderLog.OpenMainBlock( MRB_DRAW_INTERACTIONS_TRANSLUCENT );
			ResetGraphicsStateCache();
			if( DrawTranslucentInteractions( _viewDef, stereoEye,
					( numActiveRefract > 0 ) ? REFRACT_FILTER_SKIP_ACTIVE : REFRACT_FILTER_NONE,
					&skippedRefractTransInter ) )
			{
				pprCapturedSceneColor = NULL;
			}
			renderLog.CloseMainBlock( MRB_DRAW_INTERACTIONS_TRANSLUCENT );
			// F4 ( D70 b ): the forward glass draws after this pair, so the pair is followed by a reset of its own
			ResetGraphicsStateCache();
		}

		// WP-PPR2 / H3: capture fogged + lit HDR scene color and scatter 1/2-res translucent PPR planes
		pprTranslucentReady = false;
		if( pprTranslucentView && !r_skipTranslucent.GetBool() && !( _viewDef->renderView.rdflags & RDF_IRRADIANCE ) )
		{
			PprTraceTranslucent( _viewDef );
		}
		//puncho - reconcile: account for the renderer upgrade pass.
		if( concurrencyStats )
		{
			MarkBackendPass( BP_FORWARD_TRANSLUCENT );
		}
		bool fwdTransDrew = false;
		bool skippedRefractFwdTrans = false;
		if( hasFwdTranslucent )
		{
			OPTICK_GPU_EVENT( "Render_ForwardTranslucent" );
			// probe bakes keep the ambient pass ( D6 ); an RDF_NOAMBIENT view lists nothing ( C5 ), so ForwardPass draws
			// nothing there and its glass keeps the legacy light drawn above ( F4 )
			if( !( _viewDef->renderView.rdflags & RDF_IRRADIANCE ) )
			{
				fwdTransDrew = ForwardPass( drawSurfs, numDrawSurfs, true, stereoEye,
											( numActiveRefract > 0 ) ? REFRACT_FILTER_SKIP_ACTIVE : REFRACT_FILTER_NONE,
											&skippedRefractFwdTrans, true );
				if( fwdTransDrew )
				{
					pprCapturedSceneColor = NULL;
				}
				if( fwdTransDrew || !optStages )
				{
					ResetGraphicsStateCache();
				}
			}
			else if( !optStages )
			{
				ResetGraphicsStateCache();
			}
		}

		// Draw non-refract translucent ambient stages behind the nearest active refract surface (goggles, visors,
		// glowing monitors, Pattern-B glass) BEFORE capturing t_SceneColor so they refract seamlessly with opaque geometry.
		const int preRefractStart = processed;
		int preRefractEnd = processed;
		bool skippedRefractNeedsPost = false;
		if( numActiveRefract > 0 && drawShaderPasses && ( !optStages || needMidStageSplit ) && lastActiveRefractIdx >= processed )
		{
			if( concurrencyStats )
			{
				MarkBackendPass( BP_STAGES );
			}
			OPTICK_GPU_EVENT( "Render_GenericShaderPasses_PreRefract" );
			const int preRefractLimit = lastActiveRefractIdx + 1;
			bool preRefractDrew = false;
			const int preRefractCount = DrawShaderPasses( drawSurfs + processed, preRefractLimit - processed, guiScreenOffset, stereoEye,
										DSP_PRE_REFRACT, &preRefractDrew, &skippedRefractNeedsPost );
			processed += preRefractCount;
			preRefractEnd = processed;
			if( preRefractDrew )
			{
				pprCapturedSceneColor = NULL;
				ResetGraphicsStateCache();
			}
		}

		// ---- WP-J15 & WP-J25 ( Wave 4C ) + A-m6 + A-m2 + A-P1: capture scene HDR color (+ lazy depth-aware 3-mip FrostPass)
		// AFTER lit translucent + pre-refract ambient stages so translucent surfaces behind windows are captured into t_SceneColor ----
		if( numActiveRefract > 0 )
		{
			if( refractUnionRect.IsEmpty() )
			{
				refractUnionRect.x1 = _viewDef->viewport.x1;
				refractUnionRect.y1 = _viewDef->viewport.y1;
				refractUnionRect.x2 = _viewDef->viewport.x2;
				refractUnionRect.y2 = _viewDef->viewport.y2;
			}
			else
			{
				const int vpW = Max( 1, _viewDef->viewport.x2 - _viewDef->viewport.x1 + 1 );
				const int vpH = Max( 1, _viewDef->viewport.y2 - _viewDef->viewport.y1 + 1 );
				const int padPx = Max( 64, ( Max( vpW, vpH ) + 23 ) / 24 );
				refractUnionRect.x1 = ( short )Max( ( int )_viewDef->viewport.x1, ( int )refractUnionRect.x1 - padPx );
				refractUnionRect.y1 = ( short )Max( ( int )_viewDef->viewport.y1, ( int )refractUnionRect.y1 - padPx );
				refractUnionRect.x2 = ( short )Min( ( int )_viewDef->viewport.x2, ( int )refractUnionRect.x2 + padPx );
				refractUnionRect.y2 = ( short )Min( ( int )_viewDef->viewport.y2, ( int )refractUnionRect.y2 + padPx );
			}

			bool usedScissoredCapture = false;
			s_refractCaptureRectValid = false;
			if( pprCapturedSceneColor == NULL )
			{
				s_refractCaptureRect = refractUnionRect;
				s_refractCaptureRectValid = true;
				pprCapturedSceneColor = CaptureSceneColorForRefractPpr( _viewDef );
				usedScissoredCapture = ( pprCapturedSceneColor != NULL );
			}
			if( pprCapturedSceneColor != NULL )
			{
				idVec2 frostMinUV( 0.0f, 0.0f );
				idVec2 frostMaxUV( 1.0f, 1.0f );
				idVec2 frostMip0InvSize( 0.0f, 0.0f );
				idVec2 frostUvScale( 1.0f, 1.0f );
				refractSceneTex = pprCapturedSceneColor;
				refractFrostTex = NULL;
				if( anyActiveFrost && _viewDef->hasRefractFrostSurfaces && r_refractFrost.GetFloat() > 0.0f )
				{
					if( frostPass == nullptr )
					{
						frostPass = new FrostPass( deviceManager->GetDevice(), &commonPasses );
					}
					nvrhi::ITexture* singleDepthTex = ( globalImages->currentDepthImage != NULL && globalImages->currentDepthImage->IsLoaded() )
													  ? globalImages->currentDepthImage->GetTextureHandle().Get()
													  : NULL;
					refractFrostTex = frostPass->Render( commandList, _viewDef, pprCapturedSceneColor, singleDepthTex, !refractUnionRect.IsEmpty() ? &refractUnionRect : NULL, frostMinUV, frostMaxUV, frostMip0InvSize, frostUvScale );
					ResetGraphicsStateCache();
				}

				if( msaaActive && globalFramebuffers.msaaFBO != NULL )
				{
					globalFramebuffers.msaaFBO->Bind();
				}
				else
				{
					globalFramebuffers.hdrFBO->Bind();
				}
				ResetGraphicsStateCache();
				ResetViewportAndScissorToDefaultCamera( _viewDef );

				refractPassDrew = DrawRefractPass( drawSurfs, numDrawSurfs, stereoEye, frostMinUV, frostMaxUV, frostMip0InvSize, frostUvScale );
				if( refractPassDrew || usedScissoredCapture )
				{
					pprCapturedSceneColor = NULL;
				}

				refractSceneTex = NULL;
				refractFrostTex = NULL;
				ResetGraphicsStateCache();
				ResetViewportAndScissorToDefaultCamera( _viewDef );
			}
			s_refractCaptureRectValid = false;
		}
		// ---- END WP-J15 & WP-J25 ----

		// Draw deferred uncollapsed lit stages on active refract surfaces (e.g. r_glassPbr 0 glass3 / gridglass*,
		// or non-MF_GLASS_PBR lit refractive liquids) ON TOP of their refracted background.
		if( skippedRefractTransInter )
		{
			if( concurrencyStats )
			{
				MarkBackendPass( BP_INTER_TRANSLUCENT );
			}
			OPTICK_GPU_EVENT( "Render_Interactions_Translucent_PostRefract" );
			ResetGraphicsStateCache();
			DrawTranslucentInteractions( _viewDef, stereoEye, REFRACT_FILTER_ONLY_ACTIVE );
			ResetGraphicsStateCache();
		}
		if( skippedRefractFwdTrans )
		{
			if( concurrencyStats )
			{
				MarkBackendPass( BP_FORWARD_TRANSLUCENT );
			}
			OPTICK_GPU_EVENT( "Render_ForwardTranslucent_PostRefract" );
			if( ForwardPass( drawSurfs, numDrawSurfs, true, stereoEye, REFRACT_FILTER_ONLY_ACTIVE, NULL, !fwdTransDrew ) )
			{
				ResetGraphicsStateCache();
			}
		}

		if( numActiveRefract > 0 && drawShaderPasses && preRefractEnd > preRefractStart
				&& ( skippedRefractNeedsPost || !refractPassDrew ) )
		{
			if( concurrencyStats )
			{
				MarkBackendPass( BP_STAGES );
			}
			OPTICK_GPU_EVENT( "Render_GenericShaderPasses_RefractRemainder" );
			DrawShaderPasses( drawSurfs + preRefractStart, preRefractEnd - preRefractStart, guiScreenOffset, stereoEye, DSP_REFRACT_REMAINDER );
		}
	}

	//puncho - reconcile: charge the resumed shader stages to the original interval.
	if( concurrencyStats )
	{
		MarkBackendPass( BP_STAGES );
	}
	if( drawShaderPasses )
	{
		if( ( !optStages || needMidStageSplit ) && processed < numDrawSurfs )
		{
			OPTICK_GPU_EVENT( "Render_GenericShaderPasses" );
			processed += DrawShaderPasses( drawSurfs + processed, numDrawSurfs - processed, guiScreenOffset, stereoEye, DSP_ALL );
		}
		renderLog.CloseMainBlock( MRB_DRAW_SHADER_PASSES );
		ResetGraphicsStateCache();
	}
	// ---- TRACK V ( V5 ): the fog lights and the post-process surfaces draw unfogged, as before V5: a post-process
	// surface reads the picture, which the apply fogged already. A fog probe under way reads the picture first ----
	if( volumetricFogPass && volumetricFogPass->ProbeStageTranslucent( commandList, _viewDef ) )
	{
		ResetGraphicsStateCache();		// V5e ( review O2-5 ): the copy ended the render pass
	}
	froxelFogTranslucent = false;
	// ---- END TRACK V ----

	// ---- TRACK T ( WP-T1 ) ----
	softParticleDepthValid = false;
	// ---- END TRACK T ----
	// ---- WP-R6 ( Wave 3A ) ----
	gtaoBentNormalForView = false;
	aoImageIsRgba8ForView = false;
	// ---- END WP-R6 ----

	//-------------------------------------------------
	// use direct light and emissive light contributions to add indirect screen space light
	//-------------------------------------------------
	//RB_SSGI( viewDef );

	//-------------------------------------------------
	// fog and blend lights, drawn after emissive surfaces
	// so they are properly dimmed down
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_FOG );
	}
	FogAllLights();

	// ---- TRACK J ( WP-J17 ): a multisampled main view's multisampled part ends here, before its post process: the colour and
	// glow mask resolve. Everything after draws single-sampled into _hdr, as in every other view, the weapon's mask for the
	// motion vectors too ( DrawMotionVectors, against the single-sampled prepass's depth ) ----
	if( msaaView )
	{
		OPTICK_GPU_EVENT( "Render_MsaaResolve" );
		renderLog.OpenMainBlock( MRB_MSAA_RESOLVE );
		renderLog.OpenBlock( "Render_MsaaResolve", colorBlue );
		MsaaResolveColor( _viewDef );
		renderLog.CloseBlock();
		renderLog.CloseMainBlock( MRB_MSAA_RESOLVE );
		ResetGraphicsStateCache();
	}
	// ---- END TRACK J ----

	//-------------------------------------------------
	// now draw any screen warping post-process effects using _currentRender
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_POST );
	}
	if( !_viewDef->isRefractMirror && processed < numDrawSurfs && !r_skipPostProcess.GetBool() )
	{
		OPTICK_GPU_EVENT( "Render_ShaderPassesPost" );
		R_BakeCountScreenPass( viewDef, BAKE_PASS_POST_COPY );		// TRACK J ( bake prep, step 5; Neon's review B1: the copy a post-process surface of the view reads )

		renderLog.OpenMainBlock( MRB_DRAW_SHADER_PASSES_POST );
		int x = viewDef->viewport.x1;
		int y = viewDef->viewport.y1;
		int	w = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
		int	h = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

		GL_SelectTexture( 0 );

		// resolve the screen ( TRACK J, WP-J17: a multisampled main view resolved its colour into _currentRenderHDR already, which
		// is bound here, so the copy is the blit of every other view; the dead MSAA box resolve is gone )
		{
			renderLog.OpenBlock( "Blit to _currentRender" );

			BlitParameters blitParms;
			nvrhi::IFramebuffer* currentFB = ( nvrhi::IFramebuffer* )currentFrameBuffer->GetApiObject();
			blitParms.sourceTexture = currentFB->getDesc().colorAttachments[0].texture;
			// ---- TRACK J ( WP-J32 ): in a scaled view the render-size scene's copy, whole image to whole image, which
			// _currentRender then binds; _currentRender itself, at the window's size, in every other view ----
			Framebuffer* copyTarget = R_SupersampleCopyTarget( _viewDef, blitParms.sourceTexture, blitParms.sourceBox );
			blitParms.targetFramebuffer = copyTarget->GetApiObject(); // _currentRender image
			blitParms.targetViewport = nvrhi::Viewport( copyTarget->GetWidth(), copyTarget->GetHeight() );
			ssSceneCopyBound = ( copyTarget != globalFramebuffers.postProcFBO );
			// ---- END TRACK J ----
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		}
		ResetGraphicsStateCache();

		renderLog.CloseBlock();

		currentRenderCopied = true;

		// RENDERPARM_SCREENCORRECTIONFACTOR amd RENDERPARM_WINDOWCOORD overlap
		// diffuseScale and specularScale

		// screen power of two correction factor (no longer relevant now)
		float screenCorrectionParm[4];
		screenCorrectionParm[0] = 1.0f;
		screenCorrectionParm[1] = 1.0f;
		screenCorrectionParm[2] = 0.0f;
		screenCorrectionParm[3] = 1.0f;
		SetFragmentParm( RENDERPARM_SCREENCORRECTIONFACTOR, screenCorrectionParm ); // rpScreenCorrectionFactor

		// window coord to 0.0 to 1.0 conversion
		float windowCoordParm[4];
		windowCoordParm[0] = 1.0f / w;
		windowCoordParm[1] = 1.0f / h;
		windowCoordParm[2] = w;
		windowCoordParm[3] = h;
		SetFragmentParm( RENDERPARM_WINDOWCOORD, windowCoordParm ); // rpWindowCoord

		// render the remaining surfaces
		DrawShaderPasses( drawSurfs + processed, numDrawSurfs - processed, 0.0f /* definitely not a gui */, stereoEye, DSP_ALL );
		avboitDistortionValid = false;
		renderLog.CloseMainBlock( MRB_DRAW_SHADER_PASSES_POST );
	}

	// ---- WP-SPRITE-FX ( Stage 4 ): placeable 3D FX volumes & post-Forward+ distortion pass (0 B / 0 us idle) ----
	if( is3D && ( _viewDef->renderView.rdflags & RDF_IRRADIANCE ) == 0 && !bakeCaptureView && !_viewDef->isRefractMirror
			&& _viewDef->fxVolumes != NULL && _viewDef->fxVolumes->numVolumes > 0 && !r_skipPostProcess.GetBool() )
	{
		DrawFxVolumePass( _viewDef, hiZBuiltThisView );
	}
	// ---- END WP-SPRITE-FX ----

	//-------------------------------------------------
	// render debug tools
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_DEBUG );
	}
	DBG_RenderDebugTools( drawSurfs, numDrawSurfs );

	//-------------------------------------------------
	// motion vectors are useful for TAA and motion blur
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_MOTION );
	}
	DrawMotionVectors();

	// X0 ( H10 ): written in every frame for the main view, whether or not TAA or motion blur ran
	if( keepsViewHistory )
	{
		prevMVP[historyIndex] = _viewDef->worldSpace.unjitteredMVP;
		prevJitteredMVP[historyIndex] = _viewDef->worldSpace.mvp;
		const float vw = ( float )( _viewDef->viewport.x2 - _viewDef->viewport.x1 + 1 );
		const float vh = ( float )( _viewDef->viewport.y2 - _viewDef->viewport.y1 + 1 );
		const float p8 = _viewDef->projectionMatrix[2 * 4 + 0];
		const float p9 = _viewDef->projectionMatrix[2 * 4 + 1];
		prevJitterShiftPx[historyIndex].Set( -0.5f * vw * p8, 0.5f * vh * p9 );
		prevRenderOrigin[historyIndex] = _viewDef->renderOrigin;
	}

	//-------------------------------------------------
	// resolve of HDR target using temporal anti aliasing before any tonemapping and post processing
	//
	// use this to eat all stochastic noise like from volumetric light sampling or SSAO
	// runs at full resolution
	//-------------------------------------------------
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_TAA );
	}
	// ---- TRACK J ( WP-J35 ): screenshotHDR's copy of the main view's scene colour, after the MSAA resolve, the translucent
	// passes and the fog, before TAA, the supersample shrink, the bloom and the tone pass ----
	if( R_HDRShotCopy( commandList, _viewDef, is3D ) )
	{
		ResetGraphicsStateCache();		// a copy leaves NVRHI's render pass: the next draw sets its state again
	}
	// ---- END TRACK J ----
	TemporalAAPass( _viewDef );
	// ---- TRACK K ( WP-K4 ): the colour chain, the dump ----
	SsrViewEnd( _viewDef );
	// ---- TRACK K end ----

	// ---- TRACK J ( WP-J32 ): supersampling's shrink from the render size to the view's place in the window, after TAA and
	// before the tonemap ( supersample-2026-11-27/00-PROPOSAL.md, 2.3 ), in a scaled view that is tonemapped. A mirror or
	// portal subview of a scaled view is not shrunk, tonemapped or blitted: it runs no TAA, gets no bloom, and its parent
	// draws over all three. A view at factor 1 takes the path of before untouched ----
	const bool scaledView = R_ViewIsScaled( _viewDef );
	const bool portalSkyView = ( _viewDef->renderView.rdflags & RDF_PORTALSKY ) != 0;
	nvrhi::ITexture* shrunkFrame = NULL;
	bool shrinkFellBack = false;
	if( scaledView && is3D && !( _viewDef->renderView.rdflags & RDF_IRRADIANCE ) && !_viewDef->targetRender && !_viewDef->isSubview && !portalSkyView )
	{
		shrunkFrame = SupersampleShrink( _viewDef );
		if( shrunkFrame == NULL )
		{
			// the shrink could not run ( a shader, pipeline, image or binding set the device did not make ): a plain
			// filtered copy to the window's size, so the picture is whole, and no bloom, whose inputs it does not make
			shrunkFrame = SupersampleBlitDown( _viewDef );
			shrinkFellBack = true;
		}
	}
	// ---- END TRACK J ----

	//-------------------------------------------------
	// tonemapping: convert back from HDR to LDR range
	//-------------------------------------------------

	const bool inPlaceSubview = _viewDef->isSubview
								&& _viewDef->subviewSurface != NULL
								&& _viewDef->subviewSurface->material != NULL
								&& _viewDef->subviewSurface->material->GetSort() == SS_SUBVIEW;
	const bool skipInPlaceSubviewOutput = r_coalescePostBlits.GetBool() && inPlaceSubview && !r_subviewOnly.GetBool();

	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_TONEMAP );
	}
	// TRACK J ( WP-J32 ): not in a scaled subview ( above ); nor in WP-J25 hero mirror; nor portal sky HDR view
	if( is3D && !( _viewDef->renderView.rdflags & RDF_IRRADIANCE ) && !_viewDef->targetRender && !skipInPlaceSubviewOutput && !( scaledView && _viewDef->isSubview ) && !_viewDef->isRefractMirror && !portalSkyView )
	{
		OPTICK_GPU_EVENT( "Render_ToneMapPass" );

		renderLog.OpenMainBlock( MRB_TONE_MAP_PASS );
		renderLog.OpenBlock( "Render_ToneMapPass", colorBlue );

		// ---- TRACK G: this view's bloom, if it gets one: WantedForView says no for every view that does not
		// ( mirrors, remote cameras, other render modes ), and the tonemap draw is then the one without bloom ----
		toneMapPass->SetBloomPass( ( bloomPass != NULL && BloomPass::WantedForView( _viewDef ) && !shrinkFellBack ) ? bloomPass : NULL );		// TRACK J ( WP-J32 ): shrinkFellBack
		// ---- END TRACK G ----

		ToneMappingParameters parms;
		if( shrunkFrame != NULL )		// TRACK J ( WP-J32 ): a scaled view's window-size frame, in its place in the window ( R_ViewWindowRect )
		{
			toneMapPass->SimpleRender( commandList, parms, viewDef, shrunkFrame, globalFramebuffers.ldrFBO->GetApiObject() );
		}
		else if( taaResolvedThisView )
		{
			toneMapPass->SimpleRender( commandList, parms, viewDef, globalImages->taaResolvedImage->GetTextureHandle(), globalFramebuffers.ldrFBO->GetApiObject() );
		}
		else
		{
			// TRACK J ( WP-J17 ): _currentRenderHDR is single-sampled always ( a multisampled main view resolved into it )
			toneMapPass->SimpleRender( commandList, parms, viewDef, globalImages->currentRenderHDRImage->GetTextureHandle(), globalFramebuffers.ldrFBO->GetApiObject() );
		}

		renderLog.CloseBlock();
		// ---- TRACK G: named: the bloom's MRB_BLOOM block nests inside this one and idRenderLog keeps one
		// current block, so an unnamed close after it would close the bloom's block a second time and leave
		// this timer open. The tonemap block's time therefore INCLUDES the chain; the chain alone is MRB_BLOOM ----
		renderLog.CloseMainBlock( MRB_TONE_MAP_PASS );
		ResetGraphicsStateCache();
		// ---- END TRACK G ----
	}
	// ---- TRACK K ( WP-K4 ): r_ssrDebug's picture over the view's place in the window ----
	if( ( ssrView && r_ssrDebug.GetInteger() > 0 ) || ssrRtDebugOverlay )
	{
		nvrhi::ITexture* debug = ssrPass->DrawDebug( commandList, r_ssrDebug.GetInteger(), r_ssrDebugLevel.GetInteger(),
									 globalImages->gbufferNormalsRoughnessImage->GetTextureHandle(), globalImages->hierarchicalZbufferImage->GetTextureHandle() );
		if( debug != NULL )
		{
			const nvrhi::TextureDesc& debugDesc = debug->getDesc();
			const idScreenRect& src = _viewDef->viewport;
			const idScreenRect& dst = _viewDef->windowRect;
			BlitParameters blitParms;
			blitParms.sourceTexture = debug;
			blitParms.sourceBox = idVec4( src.x1 / ( float )debugDesc.width, src.y1 / ( float )debugDesc.height,
										  ( src.x2 - src.x1 + 1 ) / ( float )debugDesc.width, ( src.y2 - src.y1 + 1 ) / ( float )debugDesc.height );
			blitParms.targetFramebuffer = globalFramebuffers.ldrFBO->GetApiObject();
			blitParms.targetViewport = nvrhi::Viewport( ( float )dst.x1, ( float )( dst.x2 + 1 ), ( float )dst.y1, ( float )( dst.y2 + 1 ), 0.0f, 1.0f );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
			ResetGraphicsStateCache();
		}
	}
	// ---- TRACK K end ----
	// ---- WP-PPR1/2 ( Wave 3C ): r_pprDebug 1..4 overlay over the view's place in the window ----
	if( ( pprOpaqueView || pprTranslucentView ) && pprPass != NULL && r_pprDebug.GetInteger() > 0 )
	{
		nvrhi::ITexture* dbgSsrResolved = ( ssrPass != NULL && ssrPass->GetResolved() != NULL )
										  ? ssrPass->GetResolved()
										  : ( nvrhi::ITexture* )globalImages->blackImage->GetTextureID();
		nvrhi::ITexture* debug = pprPass->DrawDebug( commandList, r_pprDebug.GetInteger(), _viewDef->viewport, _viewDef->pprView,
									 globalImages->hierarchicalZbufferImage->GetTextureHandle(),
									 globalImages->gbufferNormalsRoughnessImage->GetTextureHandle(),
									 dbgSsrResolved, pprOpaqueView );
		if( debug != NULL )
		{
			const nvrhi::TextureDesc& debugDesc = debug->getDesc();
			const idScreenRect& src = _viewDef->viewport;
			const idScreenRect& dst = _viewDef->windowRect;
			BlitParameters blitParms;
			blitParms.sourceTexture = debug;
			blitParms.sourceBox = idVec4( src.x1 / ( float )debugDesc.width, src.y1 / ( float )debugDesc.height,
										  ( src.x2 - src.x1 + 1 ) / ( float )debugDesc.width, ( src.y2 - src.y1 + 1 ) / ( float )debugDesc.height );
			blitParms.targetFramebuffer = globalFramebuffers.ldrFBO->GetApiObject();
			blitParms.targetViewport = nvrhi::Viewport( ( float )dst.x1, ( float )( dst.x2 + 1 ), ( float )dst.y1, ( float )( dst.y2 + 1 ), 0.0f, 1.0f );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
			ResetGraphicsStateCache();
		}
	}
	// ---- END WP-PPR1 ----

	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_BLIT );
	}

	if( _viewDef->renderView.rdflags & RDF_IRRADIANCE )
	{
		//puncho - concurrency TB3a: a bake's capture view ( RDF_BAKE_NODISPLAY, RenderCommon.h ) is not shown
		if( !( _viewDef->renderView.rdflags & RDF_BAKE_NODISPLAY ) )
		{
			OPTICK_GPU_EVENT( "Blit_EnvProbeRendered" );

			// copy LDR result to DX12 / Vulkan swapchain image

			// we haven't changed ldrImage so it's basically the previewsRenderLDR
			BlitParameters blitParms;
			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
			blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
			blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetNativeWidth(), renderSystem->GetNativeHeight() );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );

			// blit envprobe over it for quick review where we are

			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->envprobeHDRImage->GetTextureID();
			blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
			blitParms.targetViewport = nvrhi::Viewport( ENVPROBE_CAPTURE_SIZE, ENVPROBE_CAPTURE_SIZE );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
			ResetGraphicsStateCache();
		}
	}
	else
	{
		if( r_coalescePostBlits.GetBool() )
		{
			if( !_viewDef->targetRender && !skipInPlaceSubviewOutput && !( scaledView && _viewDef->isSubview ) && !_viewDef->isRefractMirror && !portalSkyView )
			{
				swapchainNeedsBlit = true;
			}
		}
		else
		{
			OPTICK_GPU_EVENT( "Blit_Rendered2SwapChain" );
			renderLog.OpenBlock( "Blit_Rendered2SwapChain", colorBlue );

			// copy LDR result to DX12 / Vulkan swapchain image
#if 0
			if( vrSystem->IsActive() )
			{
				uint32_t swapChainIndex = deviceManager->GetCurrentBackBufferIndex();

				globalFramebuffers.swapFramebuffers[ swapChainIndex ]->Bind();

				int width = globalFramebuffers.swapFramebuffers[ swapChainIndex ]->GetWidth();
				int height = globalFramebuffers.swapFramebuffers[ swapChainIndex ]->GetHeight();

				// set the window clipping
				GL_Viewport( 0, 0, width, width );
				GL_Scissor( 0, 0, width, height );

				renderProgManager.BindShader_TextureVertexColor_sRGB();
				//renderProgManager.BindShader_Screen();

				currentSpace = NULL;
				RB_SetMVP( renderMatrix_fullscreen );

				renderProgManager.SetRenderParm( RENDERPARM_ALPHA_TEST, vec4_zero.ToFloatPtr() );

				float texS[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
				float texT[4] = { 0.0f, 1.0f, 0.0f, 0.0f };
				renderProgManager.SetRenderParm( RENDERPARM_TEXTUREMATRIX_S, texS );
				renderProgManager.SetRenderParm( RENDERPARM_TEXTUREMATRIX_T, texT );

				float texGenEnabled[4] = { 0, 0, 0, 0 };
				renderProgManager.SetRenderParm( RENDERPARM_TEXGEN_0_ENABLED, texGenEnabled );
				RB_SetVertexColorParms( SVC_IGNORE );

				GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_DEPTHMASK | GLS_CULL_TWOSIDED );

				GL_SelectTexture( 0 );
				globalImages->ldrImage->Bind();

				DrawElementsWithCounters( &unitSquareSurface );

				ResetViewportAndScissorToDefaultCamera( _viewDef );
			}
			else
#endif
				//if( stereoEye == 1 || stereoEye == 0 )
				// TRACK J ( WP-J32 ): not in a scaled mirror or portal subview, which left _ldr as it was ( above ); nor in WP-J25 hero mirror
				if( !( scaledView && _viewDef->isSubview ) && !_viewDef->isRefractMirror )
				{
					BlitParameters blitParms;
					blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
					blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
					blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetNativeWidth(), renderSystem->GetNativeHeight() );
					commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
					ResetGraphicsStateCache();
				}

			renderLog.CloseBlock();
		}
	}

	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	refractSceneTex = NULL;
	refractFrostTex = NULL;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();

	renderLog.CloseBlock();
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_COMMANDS );
	}
}

/*
==================
idRenderBackend::MotionBlur

Experimental feature
Dead ( compiled out, its call in DrawView is commented out ); reviving it needs DrawMotionVectors' T( d ) and main-view handling
==================
*/
void idRenderBackend::MotionBlur()
{
#if 0
	if( !viewDef->viewEntitys )
	{
		// 3D views only
		return;
	}
	if( r_motionBlur.GetInteger() <= 0 )
	{
		return;
	}
	if( viewDef->isSubview )
	{
		return;
	}

	// clear the alpha buffer and draw only the hands + weapon into it so
	// we can avoid blurring them
	GL_State( GLS_COLORMASK | GLS_DEPTHMASK );

	GL_Color( 0, 0, 0, 0 );
	GL_SelectTexture( 0 );
	globalImages->blackImage->Bind();
	currentSpace = NULL;

	drawSurf_t** drawSurfs = ( drawSurf_t** )&viewDef->drawSurfs[0];
	for( int surfNum = 0; surfNum < viewDef->numDrawSurfs; surfNum++ )
	{
		const drawSurf_t* surf = drawSurfs[ surfNum ];

		if( !surf->space->weaponDepthHack && !( surf->space->skipMotionBlur && !R_ClothHasObjectMotionVectors( surf, viewDef ) ) && !surf->material->HasSubview() )
		{
			// Apply motion blur to this object
			continue;
		}

		const idMaterial* shader = surf->material;
		if( shader->Coverage() == MC_TRANSLUCENT )
		{
			// muzzle flash, etc
			continue;
		}

		// set mvp matrix
		if( surf->space != currentSpace )
		{
			RB_SetMVP( surf->space->mvp );
			currentSpace = surf->space;
		}

		// this could just be a color, but we don't have a skinned color-only prog
		if( surf->jointCache )
		{
			renderProgManager.BindShader_TextureVertexColorSkinned();
		}
		else
		{
			renderProgManager.BindShader_TextureVertexColor();
		}

		// draw it solid
		DrawElementsWithCounters( surf );
	}

	GL_State( GLS_DEPTHFUNC_ALWAYS );

	// copy off the color buffer and the depth buffer for the motion blur prog
	// we use the viewport dimensions for copying the buffers in case resolution scaling is enabled.
	const idScreenRect& viewport = viewDef->viewport;
	globalImages->currentRenderImage->CopyFramebuffer( viewport.x1, viewport.y1, viewport.GetWidth(), viewport.GetHeight() );

	// in stereo rendering, each eye needs to get a separate previous frame mvp
	int mvpIndex = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;

	// derive the matrix to go from current pixels to previous frame pixels
	idRenderMatrix	inverseMVP;
	idRenderMatrix::Inverse( viewDef->worldSpace.mvp, inverseMVP );

	idRenderMatrix	motionMatrix;
	idRenderMatrix::Multiply( prevMVP[mvpIndex], inverseMVP, motionMatrix );

	prevMVP[mvpIndex] = viewDef->worldSpace.mvp;

	RB_SetMVP( motionMatrix );

	GL_State( GLS_DEPTHFUNC_ALWAYS | GLS_CULL_TWOSIDED );

	renderProgManager.BindShader_MotionBlur();

	// let the fragment program know how many samples we are going to use
	idVec4 samples( ( float )( 1 << r_motionBlur.GetInteger() ) );
	SetFragmentParm( RENDERPARM_OVERBRIGHT, samples.ToFloatPtr() );

	GL_SelectTexture( 0 );
	globalImages->currentRenderImage->Bind();

	GL_SelectTexture( 1 );
	globalImages->currentDepthImage->Bind();

	DrawElementsWithCounters( &unitSquareSurface );
#endif
}

/*
==================
idRenderBackend::DrawView

StereoEye will always be 0 in mono modes, or -1 / 1 in stereo modes.
If the view is a GUI view that is repeated for both eyes, the viewDef.stereoEye value
is 0, so the stereoEye parameter is not always the same as that.
==================
*/
void idRenderBackend::DrawView( const void* data, const int stereoEye )
{
	//OPTICK_EVENT( "Backend_DrawView" );

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );

	const drawSurfsCommand_t* cmd = ( const drawSurfsCommand_t* )data;

	viewDef = cmd->viewDef;

	// we will need to do a new copyTexSubImage of the screen
	// when a SS_POST_PROCESS material is used
	currentRenderCopied = false;
	ssSceneCopyBound = false;		// TRACK J ( WP-J32 ): _currentRender is the window's until a scaled view copies the screen

	// if there aren't any drawsurfs, do nothing
	if( !viewDef->numDrawSurfs )
	{
		if( viewDef->renderView.rdflags & RDF_IRRADIANCE )
		{
			nvrhi::utils::ClearColorAttachment( commandList, globalFramebuffers.envprobeFBO->GetApiObject(), 0, nvrhi::Color( 0.f ) );

			//puncho - concurrency D14: else the face keeps the previous face's depth, and the environment bake saves it;
			// the depth and stencil clear a view that draws makes ( DrawViewInternal ), whose clear value follows the
			// attachment's depth convention ( GL_Clear )
			if( r_bakeClearEmptyFaceDepth.GetBool() )
			{
				globalFramebuffers.envprobeFBO->Bind();
				GL_Clear( false, true, true, STENCIL_SHADOW_TEST_VALUE, 0.0f, 0.0f, 0.0f, 0.0f );
			}
		}
		else if( viewDef->isRefractMirror && globalFramebuffers.hdrFBO != NULL )
		{
			nvrhi::utils::ClearColorAttachment( commandList, globalFramebuffers.hdrFBO->GetApiObject(), 0, nvrhi::Color( 0.f ) );
		}

		return;
	}

	// skip render bypasses everything that has models, assuming
	// them to be 3D views, but leaves 2D rendering visible
	if( r_skipRender.GetBool() && viewDef->viewEntitys )
	{
		return;
	}

	pc.c_surfaces += viewDef->numDrawSurfs;

	DBG_ShowOverdraw();

	// render the scene
	if( viewDef->viewEntitys )
	{
		OPTICK_GPU_EVENT( "DrawView_3D" );
		OPTICK_TAG( "stereoEye", stereoEye );

		DrawViewInternal( cmd->viewDef, stereoEye );
	}
	else
	{
		OPTICK_GPU_EVENT( "DrawView_GUI" );
		OPTICK_TAG( "stereoEye", stereoEye );

		DrawViewInternal( cmd->viewDef, stereoEye );
	}
	ssSceneCopyBound = false;		// TRACK J ( WP-J32 ): and again at the view's end: the post process and the 2D read the window's
	msaaActive = false;

	// RB: Support motion blur in the future again?
	// It is the worst thing next to depth of field
	//MotionBlur();

	// optionally draw a box colored based on the eye number
	if( r_drawEyeColor.GetBool() )
	{
		const idScreenRect& r = viewDef->viewport;
		GL_Scissor( ( r.x1 + r.x2 ) / 2, ( r.y1 + r.y2 ) / 2, 32, 32 );
		switch( stereoEye )
		{
			case -1:
				GL_Clear( true, false, false, 0, 1.0f, 0.0f, 0.0f, 1.0f );
				break;
			case 1:
				GL_Clear( true, false, false, 0, 0.0f, 1.0f, 0.0f, 1.0f );
				break;
			default:
				GL_Clear( true, false, false, 0, 0.5f, 0.5f, 0.5f, 1.0f );
				break;
		}
	}
}

/*
==================
idRenderBackend::CopyRender

Copy part of the current framebuffer to an image
==================
*/
void idRenderBackend::CopyRender( const void* data )
{
	const copyRenderCommand_t* cmd = ( const copyRenderCommand_t* )data;

	if( r_skipCopyTexture.GetBool() )
	{
		return;
	}

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "CopyRender" );

	renderLog.OpenBlock( "***************** RB_CopyRender *****************" );

	if( cmd->image )
	{
		renderLog.OpenBlock( cmd->image->GetName() );

		nvrhi::ITexture* srcTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
		if( srcTexture != NULL )
		{
			const nvrhi::TextureDesc& srcDesc = srcTexture->getDesc();
			const float srcW = ( float )srcDesc.width;
			const float srcH = ( float )srcDesc.height;

			BlitParameters blitParms;
			blitParms.sourceTexture = srcTexture;
			nvrhi::IFramebuffer* framebuffer = NULL;
			if( cmd->image == globalImages->accumImage )
			{
				framebuffer = globalFramebuffers.accumFBO->GetApiObject();
			}
			// ---- TRACK K ( review K-b, stage 2, 4 ): the portal sky's capture goes into its own picture ( R_PortalSkyCopy ), which
			// a portal-sky stage binds for _currentRender; where it cannot be made, into _currentRender as before and the sky
			// draws the last capture or black ----
			else if( idStr::Icmp( cmd->image->GetName(), "_portalSkyRender" ) == 0 )
			{
				nvrhi::ITexture* hdrTex = ( nvrhi::ITexture* )globalImages->currentRenderHDRImage->GetTextureID();
				if( hdrTex != NULL )
				{
					srcTexture = hdrTex;
					blitParms.sourceTexture = hdrTex;
				}
				Framebuffer* skyCopy = R_PortalSkyCopy();
				if( skyCopy != NULL )
				{
					framebuffer = skyCopy->GetApiObject();
					portalSkyCaptured = true;
					portalSkyValid = true;
				}
				else
				{
					framebuffer = globalFramebuffers.postProcFBO->GetApiObject();
				}
				const int winW = Max( 1, renderSystem->GetWidth() );
				const int winH = Max( 1, renderSystem->GetHeight() );
				if( cmd->x != 0 || cmd->y != 0 || cmd->imageWidth != winW || cmd->imageHeight != winH )
				{
					blitParms.sourceBox = idVec4( ( float )cmd->x / ( float )winW, ( float )cmd->y / ( float )winH,
												  ( float )cmd->imageWidth / ( float )winW, ( float )cmd->imageHeight / ( float )winH );
				}
			}
			else if( idStr::Icmp( cmd->image->GetName(), "_mirrorRender0" ) == 0 )
			{
				// WP-J25 ( Wave 4C ): linear RGBA16F copy from _currentRenderHDR with NO Y-flip
				nvrhi::ITexture* hdrTex = ( nvrhi::ITexture* )globalImages->currentRenderHDRImage->GetTextureID();
				if( hdrTex != NULL )
				{
					const nvrhi::TextureDesc& hdrDesc = hdrTex->getDesc();
					const float hdrW = ( float )Max( 1u, hdrDesc.width );
					const float hdrH = ( float )Max( 1u, hdrDesc.height );
					blitParms.sourceTexture = hdrTex;
					framebuffer = Framebuffer::CaptureTargetFBO( cmd->image, cmd->imageWidth, cmd->imageHeight, true );
					if( framebuffer != NULL )
					{
						heroMirrorUsedThisFrame = true;
						blitParms.sourceBox = idVec4( ( float )cmd->x / hdrW, ( float )cmd->y / hdrH,
													  ( float )cmd->imageWidth / hdrW, ( float )cmd->imageHeight / hdrH );
					}
				}
			}
			else if( cmd->image == globalImages->currentRenderImage || cmd->image == globalImages->originalCurrentRenderImage )
			{
				framebuffer = globalFramebuffers.postProcFBO->GetApiObject();
			}
			else
			{
				// remoteRenderMap / mirrorRenderMap / xrayRenderMap into its own render-target framebuffer,
				// cropping the subview region inside _currentRenderLDR and flipping Y for Doom 3 camera materials
				framebuffer = Framebuffer::CaptureTargetFBO( cmd->image, cmd->imageWidth, cmd->imageHeight );
				if( framebuffer != NULL )
				{
					const float sx = ( float )cmd->x / srcW;
					const float sy = ( float )cmd->y / srcH;
					const float sw = ( float )cmd->imageWidth / srcW;
					const float sh = ( float )cmd->imageHeight / srcH;
					blitParms.sourceBox = idVec4( sx, sy + sh, sw, -sh );
				}
			}
			// ---- TRACK K end ----
			if( framebuffer != NULL )
			{
				blitParms.targetFramebuffer = framebuffer;
				blitParms.targetViewport = nvrhi::Viewport( ( float )cmd->imageWidth, ( float )cmd->imageHeight );
				commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
			}
		}

		cmd->image->CopyFramebuffer( cmd->x, cmd->y, cmd->imageWidth, cmd->imageHeight );

		renderLog.CloseBlock();
	}

	if( cmd->clearColorAfterCopy )
	{
		nvrhi::IFramebuffer* clearFB = ( cmd->image == globalImages->accumImage )
										   ? globalFramebuffers.accumFBO->GetApiObject()
										   : globalFramebuffers.ldrFBO->GetApiObject();
		nvrhi::utils::ClearColorAttachment( commandList, clearFB, 0, nvrhi::Color( 0.f ) );
		if( cmd->image != globalImages->accumImage )
		{
			swapchainNeedsBlit = true;
		}
	}
	ResetGraphicsStateCache();

	renderLog.CloseBlock();
}

/*
==================
idRenderBackend::PostProcess

==================
*/
extern idCVar rs_enable;
void idRenderBackend::PostProcess( const void* data )
{
	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "PostProcess" );

	if( viewDef->renderView.rdflags & RDF_IRRADIANCE )
	{
		OPTICK_GPU_EVENT( "Blit_EnvProbePostFX" );

		// we haven't changed ldrImage so it's basically the previewsRenderLDR
		BlitParameters blitParms;
		blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
		blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
		blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetNativeWidth(), renderSystem->GetNativeHeight() );
		commonPasses.BlitTexture( commandList, blitParms, &bindingCache );

		blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->envprobeHDRImage->GetTextureID();
		blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
		blitParms.targetViewport = nvrhi::Viewport( ENVPROBE_CAPTURE_SIZE, ENVPROBE_CAPTURE_SIZE );
		commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		ResetGraphicsStateCache();
		swapchainNeedsBlit = false;

		return;
	}

	postProcessCommand_t* cmd = ( postProcessCommand_t* )data;
	const bool coalesce = r_coalescePostBlits.GetBool();
	const bool retroActive = r_renderMode.GetInteger() > 0 && !R_ViewIsScaled( cmd->viewDef );
	bool needPostProcCopy = !coalesce || ( tr.testImage != NULL );
	if( !needPostProcCopy )
	{
		for( const emptyCommand_t* next = ( const emptyCommand_t* )cmd->next; next != NULL; next = ( const emptyCommand_t* )next->next )
		{
			if( next->commandId == RC_COPY_RENDER )
			{
				const copyRenderCommand_t* copyCmd = ( const copyRenderCommand_t* )next;
				if( copyCmd->image == globalImages->currentRenderImage || copyCmd->image == globalImages->originalCurrentRenderImage )
				{
					break;
				}
			}
			else if( next->commandId == RC_DRAW_VIEW_GUI || next->commandId == RC_DRAW_VIEW_3D )
			{
				const viewDef_t* nv = ( ( const drawSurfsCommand_t* )next )->viewDef;
				if( nv != NULL && nv->readsCurrentRender )
				{
					needPostProcCopy = true;
					break;
				}
			}
		}
	}

	if( coalesce && !retroActive && !needPostProcCopy )
	{
		return;
	}

	renderLog.OpenMainBlock( MRB_POSTPROCESS );
	renderLog.OpenBlock( "Render_PostProcessing", colorBlue );

	// TRACK J ( WP-J32 ): after a scaled view's shrink its picture is in its place in the window
	const idScreenRect& viewport = R_ViewWindowRect( cmd->viewDef );

	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS |  GLS_CULL_TWOSIDED );

	int screenWidth = renderSystem->GetWidth();
	int screenHeight = renderSystem->GetHeight();

	// set the window clipping
	GL_Viewport( 0, 0, screenWidth, screenHeight );
	GL_Scissor( 0, 0, screenWidth, screenHeight );

	// ---- TRACK J ( WP-J32 ): SMAA removed at the owner's word ( plan row 367 ): its three passes ( edge detection, blending
	// weights, neighbourhood blending ) ran here at r_antiAliasing 1. _smaaBlend stays, the owner's "Only the image":
	// the filmic pass below and the CRT pass copy the LDR picture into it and read it back ----
	// ---- END TRACK J ----

	// ---- TRACK J ( WP-J3 ): the filmic pass runs for the retro modes alone, as it did there ( it was
	// r_useFilmicPostFX.GetBool() || r_renderMode.GetInteger() > 0 ). In the Doom 3 mode the view's own tonemap draws the
	// film finish ( TonemapPass's FINISH variants at r_useFilmicPostFX 1: today's response in every view that issues this
	// command, the grain and the dither in the main view ), so ldrImage already holds the finished picture. _smaaBlend
	// only ever held the pass's input; the CRT pass fills it before it reads it ( SMAA did too: removed, WP-J32 ) ----
	// ---- END TRACK J ----
	// TRACK J ( WP-J32 ): not for a view its frame drew scaled ( in the Doom 3 mode ): the retro modes read the normals and
	// the depth at the window's pixel, and the cvar may already say the next frame's mode
	Framebuffer* retroSmaaFbo = NULL;
	if( r_renderMode.GetInteger() > 0 && !R_ViewIsScaled( cmd->viewDef ) && ( retroSmaaFbo = R_SmaaBlendFBO() ) != NULL )
	{
		OPTICK_GPU_EVENT( "Render_FilmicPostFX" );

		BlitParameters blitParms;
		blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
		blitParms.targetFramebuffer = retroSmaaFbo->GetApiObject();

		blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetWidth(), renderSystem->GetHeight() );
		commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		ResetGraphicsStateCache();

		retroSmaaFbo->Bind();

		//GL_Viewport( 0, 0, screenWidth, screenHeight );
		//GL_Scissor( 0, 0, screenWidth, screenHeight );

		if( r_renderMode.GetInteger() == RENDERMODE_CPC || r_renderMode.GetInteger() == RENDERMODE_CPC_HIGHRES )
		{
			// clear the alpha buffer and draw only the hands + weapon into it so
			// we can avoid blurring them
			renderLog.OpenBlock( "Render_HandsAlpha" );

			GL_State( GLS_COLORMASK | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS |  GLS_CULL_TWOSIDED );
			GL_Color( 0, 0, 0, 1 );

			renderProgManager.BindShader_Color();

			currentSpace = NULL;

			// draw shader over entire screen
			RB_SetMVP( renderMatrix_identity );

			DrawElementsWithCounters( &unitSquareSurface );

			// draw the hands + weapon with alpha 0
			GL_Color( 0, 0, 0, 0 );

			drawSurf_t** drawSurfs = ( drawSurf_t** )&viewDef->drawSurfs[0];
			for( int surfNum = 0; surfNum < viewDef->numDrawSurfs; surfNum++ )
			{
				const drawSurf_t* surf = drawSurfs[ surfNum ];

				if( !surf->space->weaponDepthHack && !( surf->space->skipMotionBlur && !R_ClothHasObjectMotionVectors( surf, viewDef ) ) && !surf->material->HasSubview() )
				{
					// Apply motion blur to this object
					continue;
				}

				const idMaterial* shader = surf->material;
				if( shader->Coverage() == MC_TRANSLUCENT )
				{
					// muzzle flash, etc
					continue;
				}

				// set mvp matrix
				if( surf->space != currentSpace )
				{
					RB_SetMVP( surf->space->mvp );
					currentSpace = surf->space;
				}

				// this could just be a color, but we don't have a skinned color-only prog
				if( surf->jointCache )
				{
					renderProgManager.BindShader_TextureVertexColorSkinned();
				}
				else
				{
					renderProgManager.BindShader_TextureVertexColor();
				}

				// draw it solid
				DrawElementsWithCounters( surf );
			}

			renderLog.CloseBlock();
		}

		GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS |  GLS_CULL_TWOSIDED );

		GL_SelectTexture( 0 );
		globalImages->smaaBlendImage->Bind();

		GL_SelectTexture( 1 );
		globalImages->blueNoiseImage256->Bind();

		GL_SelectTexture( 2 );
		globalImages->gbufferNormalsRoughnessImage->Bind();

		GL_SelectTexture( 3 );
		if( R_UseHiZ() )
		{
			globalImages->hierarchicalZbufferImage->Bind();
		}
		else
		{
			globalImages->currentDepthImage->Bind();
		}

		globalFramebuffers.ldrFBO->Bind();

		float jitterTexScale[4] = {};

		if( r_renderMode.GetInteger() == RENDERMODE_2BIT || r_renderMode.GetInteger() == RENDERMODE_2BIT_HIGHRES )
		{
			jitterTexScale[0] = r_renderMode.GetInteger() == RENDERMODE_2BIT_HIGHRES ? 2.0 : 1.0;

			renderProgManager.BindShader_PostProcess_Retro2Bit();
		}
		else if( r_renderMode.GetInteger() == RENDERMODE_C64 || r_renderMode.GetInteger() == RENDERMODE_C64_HIGHRES )
		{
			jitterTexScale[0] = r_renderMode.GetInteger() == RENDERMODE_C64_HIGHRES ? 2.0 : 1.0;

			renderProgManager.BindShader_PostProcess_RetroC64();
		}
		else if( r_renderMode.GetInteger() == RENDERMODE_CPC || r_renderMode.GetInteger() == RENDERMODE_CPC_HIGHRES )
		{
			jitterTexScale[0] = r_renderMode.GetInteger() == RENDERMODE_CPC_HIGHRES ? 2.0 : 1.0;

			renderProgManager.BindShader_PostProcess_RetroCPC();
		}
		else if( r_renderMode.GetInteger() == RENDERMODE_GENESIS || r_renderMode.GetInteger() == RENDERMODE_GENESIS_HIGHRES )
		{
			jitterTexScale[0] = r_renderMode.GetInteger() == RENDERMODE_GENESIS_HIGHRES ? 2.0 : 1.0;

			renderProgManager.BindShader_PostProcess_RetroGenesis();
		}
		else if( r_renderMode.GetInteger() == RENDERMODE_PSX )
		{
			renderProgManager.BindShader_PostProcess_RetroPSX();
		}
		else
		{
			renderProgManager.BindShader_PostProcess();		// WP-J3: not reached: the block runs for r_renderMode 1 to 9 ( the cvar holds 0 to 9 ), each named above
		}

		jitterTexScale[1] = r_retroDitherScale.GetFloat();
		SetFragmentParm( RENDERPARM_JITTERTEXSCALE, jitterTexScale ); // rpJitterTexScale

		float jitterTexOffset[4];
		jitterTexOffset[0] = 1.0f / globalImages->blueNoiseImage256->GetUploadWidth();
		jitterTexOffset[1] = 1.0f / globalImages->blueNoiseImage256->GetUploadHeight();

		if( r_shadowMapRandomizeJitter.GetBool() )
		{
			jitterTexOffset[2] = Sys_Milliseconds() / 1000.0f;
			jitterTexOffset[3] = tr.frameCount % 64;
		}
		else
		{
			jitterTexOffset[2] = 0.0f;
			jitterTexOffset[3] = 0.0f;
		}

		SetFragmentParm( RENDERPARM_JITTERTEXOFFSET, jitterTexOffset ); // rpJitterTexOffset

		//SetVertexParms( RENDERPARM_MODELMATRIX_X, viewDef->unprojectionToCameraRenderMatrix[0], 4 );
		SetVertexParms( RENDERPARM_MODELMATRIX_X, viewDef->unprojectionToWorldRenderMatrix[0], 4 );

		// unprojectionToWorld is relative to renderOrigin, so a world-fixed pattern adds the origin
		// back; only its remainder modulo 1024, a whole number of dither periods, matters. Wrapping
		// in double before the float conversion keeps the value small at any distance; it is
		// exactly zero at a zero origin ( r_cameraRelative 0 )
		float worldOffset[4];
		worldOffset[0] = ( float )( viewDef->renderOrigin.x - 1024.0 * floor( viewDef->renderOrigin.x / 1024.0 ) );
		worldOffset[1] = ( float )( viewDef->renderOrigin.y - 1024.0 * floor( viewDef->renderOrigin.y / 1024.0 ) );
		worldOffset[2] = ( float )( viewDef->renderOrigin.z - 1024.0 * floor( viewDef->renderOrigin.z / 1024.0 ) );
		worldOffset[3] = 0.0f;
		SetFragmentParm( RENDERPARM_WORLDOFFSET, worldOffset ); // rpWorldOffset

		// Draw
		DrawElementsWithCounters( &unitSquareSurface );
		if( coalesce )
		{
			swapchainNeedsBlit = true;
		}
	}

	GL_SelectTexture( 0 );
	renderProgManager.Unbind();

	if( !coalesce || needPostProcCopy )
	{
		OPTICK_GPU_EVENT( "Blit_FilmicPostFX" );

		BlitParameters blitParms;
		if( !coalesce )
		{
			// copy LDR result to DX12 / Vulkan swapchain image
			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
			blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
			blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetNativeWidth(), renderSystem->GetNativeHeight() );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		}

		if( needPostProcCopy )
		{
			// copy LDR result to postProcFBO which is HDR but also used by postFX
			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
			blitParms.targetFramebuffer = globalFramebuffers.postProcFBO->GetApiObject();
			blitParms.targetViewport = nvrhi::Viewport( viewport.x1, viewport.x2, viewport.y1, viewport.y2, viewport.zmin, viewport.zmax );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		}
		ResetGraphicsStateCache();
	}

	GL_SelectTexture( 0 );
	globalImages->currentRenderImage->Bind();

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
}

void idRenderBackend::CRTPostProcess()
{
#define CRT_QUARTER_RES 0

	const bool coalesce = r_coalescePostBlits.GetBool();
	if( coalesce && r_useCRTPostFX.GetInteger() <= 0 )
	{
		return;
	}

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "CRTPostProcess" );

	renderLog.OpenMainBlock( MRB_CRT_POSTPROCESS );
	renderLog.OpenBlock( "Render_CRTPostFX", colorBlue );

	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO | GLS_DEPTHMASK | GLS_DEPTHFUNC_ALWAYS |  GLS_CULL_TWOSIDED );

	int screenWidth = renderSystem->GetWidth();
	int screenHeight = renderSystem->GetHeight();

	// set the window clipping
	GL_Viewport( 0, 0, screenWidth, screenHeight );
	GL_Scissor( 0, 0, screenWidth, screenHeight );

#if CRT_QUARTER_RES
#if defined(USE_DOOMCLASSIC)
	bool quarterRes = r_useCRTPostFX.GetInteger() == 3 && ( !game->Shell_IsActive() && !game->IsPDAOpen() || ( !console->Active() && ( common->GetCurrentGame() == DOOM_CLASSIC || common->GetCurrentGame() == DOOM2_CLASSIC ) ) );
#else
	bool quarterRes = false; //r_useCRTPostFX.GetInteger() == 3 && ( !game->Shell_IsActive() && !game->IsPDAOpen() && !console->Active() );
#endif
#else
	bool quarterRes = false;
#endif


	Framebuffer* crtSmaaFbo = NULL;
	if( r_useCRTPostFX.GetInteger() > 0 && ( crtSmaaFbo = R_SmaaBlendFBO() ) != NULL )
	{
		OPTICK_GPU_EVENT( "Render_CRTPostFX" );

		// ---- TRACK G: the quarter-size CRT path ( CRT_QUARTER_RES, never compiled ) drew into the old
		// bloom's quarter-size target; that target is gone and the path with it ----
		// ---- END TRACK G ----
		{
			BlitParameters blitParms;
			blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
			blitParms.targetFramebuffer = crtSmaaFbo->GetApiObject();

			blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetWidth(), renderSystem->GetHeight() );
			commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
			ResetGraphicsStateCache();

			GL_SelectTexture( 0 );
			globalFramebuffers.smaaBlendImage->Bind();
		}

		globalFramebuffers.ldrFBO->Bind();

		GL_SelectTexture( 1 );
		globalImages->blueNoiseImage256->Bind();

		if( r_useCRTPostFX.GetInteger() == 1 )
		{
			renderProgManager.BindShader_CrtMattias();
		}
		else if( r_useCRTPostFX.GetInteger() == 2 )
		{
			renderProgManager.BindShader_CrtNewPixie();
		}
		else
		{
			renderProgManager.BindShader_CrtEasyMode();
		}

		// screen power of two correction factor
		idVec4 sourceSizeParam;
		if( quarterRes )
		{
			sourceSizeParam.x = renderSystem->GetWidth() / 4;
			sourceSizeParam.y = renderSystem->GetHeight() / 4;
		}
		else
		{
			sourceSizeParam.x = screenWidth;
			sourceSizeParam.y = screenHeight;
		}
		sourceSizeParam.z = 1.0f / sourceSizeParam.x;
		sourceSizeParam.w = 1.0f / sourceSizeParam.y;

		SetFragmentParm( RENDERPARM_SCREENCORRECTIONFACTOR, sourceSizeParam.ToFloatPtr() ); // rpScreenCorrectionFactor

		float windowCoordParm[4];
		windowCoordParm[0] = r_crtCurvature.GetFloat();
		windowCoordParm[1] = r_crtVignette.GetFloat();
		windowCoordParm[2] = screenWidth;
		windowCoordParm[3] = screenHeight;
		SetFragmentParm( RENDERPARM_WINDOWCOORD, windowCoordParm ); // rpWindowCoord

		float jitterTexOffset[4];
		jitterTexOffset[0] = 1.0f / globalImages->blueNoiseImage256->GetUploadWidth();
		jitterTexOffset[1] = 1.0f / globalImages->blueNoiseImage256->GetUploadHeight();

		if( r_shadowMapRandomizeJitter.GetBool() )
		{
			jitterTexOffset[2] = Sys_Milliseconds() / 1000.0f;
			jitterTexOffset[3] = tr.frameCount % 64;
		}
		else
		{
			jitterTexOffset[2] = 0.0f;
			jitterTexOffset[3] = 0.0f;
		}

		SetFragmentParm( RENDERPARM_JITTERTEXOFFSET, jitterTexOffset ); // rpJitterTexOffset

		// JINC2 interpolation settings
		idVec4 jincParms;
		jincParms.x = 0.44f;
		jincParms.y = 0.82f;
		jincParms.z = 0.5f;
		jincParms.w = 0;

		SetFragmentParm( RENDERPARM_DIFFUSEMODIFIER, jincParms.ToFloatPtr() );

		// Draw
		DrawElementsWithCounters( &unitSquareSurface );
		if( coalesce )
		{
			swapchainNeedsBlit = true;
		}
	}

	//GL_SelectTexture( 0 );
	//renderProgManager.Unbind();

	if( !coalesce )
	{
		OPTICK_GPU_EVENT( "Blit_CRTPostFX" );

		// copy LDR result to DX12 / Vulkan swapchain image
		BlitParameters blitParms;
		blitParms.sourceTexture = ( nvrhi::ITexture* )globalImages->ldrImage->GetTextureID();
		blitParms.targetFramebuffer = deviceManager->GetCurrentFramebuffer();
		blitParms.targetViewport = nvrhi::Viewport( renderSystem->GetNativeWidth(), renderSystem->GetNativeHeight() );
		commonPasses.BlitTexture( commandList, blitParms, &bindingCache );
		ResetGraphicsStateCache();
	}

	GL_SelectTexture( 0 );
	globalImages->currentRenderImage->Bind();

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
}

// ---- TRACK K ( the owner's defaults, 2026-12-05 ): which lit program set a frame takes ----
CONSOLE_COMMAND( shadingSetInfo, "prints the lit program set the last main 3D view took ( _def at the defaults, plain, or the _ext twins with every shading option live ) and its lit draws by the set they bound", NULL )
{
	static const char* const names[3] = { "plain", "_ext", "_def" };
	common->Printf( "shadingSetInfo: lastMainView %s draws plain %d ext %d def %d; r_shadingExtForce %d r_specularAA %d r_normalContrastScale %g r_horizonBendStrength %g r_horizonBendOffset %g\n",
					( shadingSetLastMain >= 0 ) ? names[shadingSetLastMain] : "none", shadingSetDrawsLastMain[0], shadingSetDrawsLastMain[1], shadingSetDrawsLastMain[2],
					r_shadingExtForce.GetInteger(), r_specularAA.GetInteger(), r_normalContrastScale.GetFloat(),
					r_horizonBendStrength.GetFloat(), r_horizonBendOffset.GetFloat() );
}
// ---- TRACK K end ----
