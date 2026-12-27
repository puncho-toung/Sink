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
#include "RenderWorld_splats.h"
#include "Framebuffer.h"

#include "imgui/ImGui_Hooks.h"

#include "RenderPass.h"
#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>

#include "VolumetricFog.h"		// TRACK V ( V5 ): R_FroxelFogTookFogLight
#include "Passes/VolumetricFogPass_cb.h"		//puncho - reconcile: keep X0's per-view "fog off" write
#include "Passes/LightFroxelPass.h"			// TRACK L ( WP-L1 )
#include "Passes/PprPass.h"					// WP-PPR0..2 ( Wave 3C )
#include "Passes/SsrRtPass.h"				// WP-RTSSR
#include "NormalVariance.h"		// TRACK J ( WP-J12b ): r_normalVarianceAniso
#include "RenderWorld_lightsets.h"	// TRACK J ( WP-J29 ): RC_LIGHT_SETS
#include "RenderBackend_local.h"

// GTAO ( 2026-12-03 ): the ambient occlusion r_useSSAO turns on is GTAO ( Passes/GtaoPass.h ). The two passes it replaced
// ( the Donut SSAO and the older pixel-shader one, with r_useNewSSAOPass and r_aoMethod between them ) are removed, by the
// owner's order: "get rid of the other ambient occluders and just have the gtao"
idCVar r_gtaoWeapon( "r_gtaoWeapon", "3", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the view weapon and hands in GTAO: 0 = as any surface, 1 = they receive no occlusion, 2 = they cast none, 3 = neither", 0, 3 );

// TRACK J ( WP-J9, 2026-12-03 ): AO microshadows in the opening-cone form ( shaders/lightkeys.inc.hlsl ). The owner's order:
// "also add the tabled cone microshadows that was dropped". One value for the view, in rpPSXDistortions.w ( DrawView )
idCVar r_aoMicroShadows( "r_aoMicroShadows", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "AO microshadows: on a material with an occlusion map ( the blue channel of an _rmao image ) a light that grazes the surface is cut inside the map's crevices, a light shining straight in is not. 0 = off ( the picture as it was ), 1 = the full term", 0.0f, 1.0f );

// track F ( F7k ): neighbouring draws of one static vertex block whose index ranges touch, drawn as one
idCVar r_joinDraws( "r_joinDraws", "1", CVAR_RENDERER | CVAR_BOOL, "draw neighbouring surfaces of one static vertex block whose indexes touch as one draw ( the depth pre-pass, shadow maps, the G-buffer fill ); 0 = a draw each" );

// WP-RR9: DX12/Vulkan-safe cross-entity depth/shadow instancing (promoted to "1" after multi-batch DX12+VK Gate RR9-1 passed)
idCVar r_depthShadowInstancing( "r_depthShadowInstancing", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-RR9: batch repeated non-skinned static/mover meshes across entities into instanced depth and shadow draws" );

// Wave 4 cvars ( default on, toggleable 0 for A/B and #off gates )
idCVar r_depthOnlyPrepass( "r_depthOnlyPrepass", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Wave 4 (M1/M2): draw MSAA Pass-1 and single-sampled Pass-2 opaque prepass on depth-only FBO with PS=nullptr, weapon-first" );
idCVar r_gbufferMergeDepth( "r_gbufferMergeDepth", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-RR5 5C: merge single-sampled Pass-2 depth write into G-buffer normals pass under MSAA (keep 0 unless Gate RR5-3 proves net GPU-ms win)" );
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

/*
==================
RB_JoinTouching

Track F ( F7k ): next joins the run that starts with first ( its first index at runIndexCache's offset, runNumIndexes long )
when both are static, of one vertex block ( the same ambientCache, so the same base vertex ), of one entity, without joints,
and next's indexes lie right after the run's or right before them. The caller has checked that next draws in this pass
with first's state. A joined draw holds the members' triangles, each as its own draw would; only the draw count changes.
==================
*/
bool RB_JoinTouching( const drawSurf_t* first, vertCacheHandle_t& runIndexCache, int& runNumIndexes, const drawSurf_t* next )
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
const char* const backendPassNames[] =
{
	//puncho - reconcile: same order as backendPass_t, including the new pass slots.
	"start", "commands", "viewsetup", "depth", "fogsky", "hiz", "gbuffer", "ssao",
	"shadowcache", "shadow", "lightlists", "volumetrics", "ambient", "forward",
	"intertexture", "interemitter", "lightdiff", "ssr", "stages", "volumetricsapply",
	"intertranslucent", "forwardtranslucent", "refract", "fog", "post", "debug", "motion", "taa",
	"tonemap", "blit", "end"
};
compile_time_assert( sizeof( backendPassNames ) / sizeof( backendPassNames[0] ) == BP_COUNT );

//puncho - switch intervals instead of nesting timers: non-atlas shadow maps are
// charged only to SHADOW, even though they run inside each interaction phase.
void idRenderBackend::MarkBackendPass( backendPass_t nextPass )
{
	const uint64 now = Sys_Microseconds();
	const int draws = pc.c_drawElements + pc.c_shadowElements;
	pc.passMicroSec[currentPass] += static_cast<uint32>( now - passStartMicroSec );
	pc.passDraws[currentPass] += static_cast<uint32>( draws - passStartDraws );
	passStartMicroSec = now;
	passStartDraws = draws;
	currentPass = nextPass;
}

void idRenderBackend::ClearGeometryBufferCache()
{
	currentVertexBuffer = nullptr;
	currentIndexBuffer = nullptr;
	currentJointBuffer = nullptr;
	currentVertexOffset = 0;
	currentIndexOffset = 0;
	currentIndexFormat = nvrhi::Format::R16_UINT;
	currentJointOffset = 0;
	preSkinManager.ClearComputeBindingSets();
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
int ssrFrameCounts[4];
static int ssrLastFrameCounts[4];
void R_SsrLastFrameCounts( int counts[4] )
{
	memcpy( counts, ssrLastFrameCounts, sizeof( ssrLastFrameCounts ) );
}
// ---- TRACK K end ----

// ---- TRACK J ( bake prep, step 5 ): the screen passes that ran in a bake's capture views ( a view with RDF_IRRADIANCE while
// a bake runs ), cleared by R_BakeBegin and printed by R_BakeEnd: the proof that a grid capture and a probe capture with
// bounce build no Hi-Z pyramid, make no scene copy and run neither GTAO nor the reflections' passes ----
static int bakeScreenPassCounts[BAKE_PASS_COUNT];
static const char* const bakeScreenPassNames[BAKE_PASS_COUNT] = { "capture views", "hiZ", "sceneCopy", "gtao", "ssrDepth", "ssrColour", "ssrTrace", "gbuffer", "postCopy" };

void R_BakeCountScreenPass( const viewDef_t* viewDef, bakeScreenPass_t pass )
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
Framebuffer* R_SupersampleCopyTarget( const viewDef_t* viewDef, nvrhi::ITexture* source, idVec4& sourceBox )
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

// SRS - flag indicating whether we are drawing a 3d view vs. a 2d-only view (e.g. menu or pda)
bool drawView3D;

/*
================
RB_SetMVP
================
*/
void RB_SetMVP( const idRenderMatrix& mvp )
{
	SetVertexParms( RENDERPARM_MVPMATRIX_X, mvp[0], 4 );
}

static const float zero[4] = { 0, 0, 0, 0 };
static const float one[4] = { 1, 1, 1, 1 };
static const float negOne[4] = { -1, -1, -1, -1 };

// ---- MS ( A2 ) ----
// latched once per view in DrawViewInternal, so a mid-frame cvar flip never mixes _ext bindings with rpShading.z bit 4
bool shadingAnisoView = false;
// ---- END MS ----
// ---- TRACK K ( the owner's defaults, 2026-12-05 ): which lit program set a frame takes, for shadingSetInfo. The set the last
// main 3D view latched ( 0 plain, 1 _ext, 2 _def, -1 none yet ) and that view's lit draws by the set they bound ( an
// anisotropic material, a lamp's legacy draw or a reflection-tagged one take _ext in any view ) ----
static int shadingSetLastMain = -1;
int shadingSetDraws[3] = { 0, 0, 0 };			// the view being drawn ( counted since its latch )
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

// ---- WP-RR9: GPU Procedural Wind Sway uniform helpers ----
static ID_INLINE uint16_t R_WindFloatToHalfNonNeg( float v )
{
	if( !( v > 0.0f ) )
	{
		return 0u;
	}
	if( v >= 65504.0f )
	{
		return 0x7BFFu;
	}
	uint32_t fbits = 0u;
	memcpy( &fbits, &v, sizeof( fbits ) );
	const int exp = ( int )( ( fbits >> 23 ) & 0xFFu ) - 127 + 15;
	const uint32_t mant = fbits & 0x7FFFFFu;
	if( exp <= 0 )
	{
		if( exp < -10 )
		{
			return 0u;
		}
		return ( uint16_t )( ( mant | 0x800000u ) >> ( 14 - exp ) );
	}
	if( exp >= 31 )
	{
		return 0x7BFFu;
	}
	return ( uint16_t )( ( ( uint32_t )exp << 10 ) | ( mant >> 13 ) );
}

float idRenderBackend::RB_ComputeWindWorldBaseZ( const drawSurf_t* surf )
{
	if( surf != NULL && surf->frontEndGeo != NULL && !surf->frontEndGeo->bounds.IsCleared() )
	{
		return surf->frontEndGeo->bounds[0].z;
	}
	return 0.0f;
}

void idRenderBackend::RB_ComputeWindDirPhaseOS( const viewDef_t* vd, const viewEntity_t* space, idVec4& outDirPhase, bool useWorldBaseZ, float worldBaseZ )
{
	if( vd == NULL || space == NULL || vd->windIntensity <= 0.0f )
	{
		outDirPhase.Zero();
		return;
	}
	if( space == &vd->worldSpace )
	{
		const idVec3 dir = vd->windDirWorld * vd->windIntensity;
		outDirPhase.Set( dir.x, dir.y, dir.z, useWorldBaseZ ? worldBaseZ : 0.0f );
		return;
	}
	const float* m = space->modelMatrixAbs;
	const idVec3& w = vd->windDirWorld;
	idVec3 localDir(
		w.x * m[0] + w.y * m[1] + w.z * m[2],
		w.x * m[4] + w.y * m[5] + w.z * m[6],
		w.x * m[8] + w.y * m[9] + w.z * m[10] );
	const float len = localDir.Length();
	if( len > 1e-6f )
	{
		localDir *= ( vd->windIntensity / len );
	}
	else
	{
		localDir = w * vd->windIntensity;
	}
	// Keep phase continuously unwrapped so moving entities never snap on non-integer harmonics in wind_sway.inc.hlsl.
	const float phase = useWorldBaseZ ? worldBaseZ : ( m[12] * 0.037f + m[13] * 0.053f + m[14] * 0.029f );
	outDirPhase.Set( localDir.x, localDir.y, localDir.z, phase );
}

void idRenderBackend::RB_ComputeWindAmpsTime( const viewDef_t* vd, const idMaterial* material, idVec4& outAmpsTime )
{
	if( vd == NULL || material == NULL || !r_windSway.GetBool() || !material->HasWindSway() || vd->windIntensity <= 0.0f )
	{
		outAmpsTime.Zero();
		return;
	}
	const idVec4& p = material->GetWindSwayParms();
	if( material->GetWindSwayMode() == 2 )
	{
		// Mode 2: corner-pinned tarp (bit 31 of .z set to 1)
		const uint32_t mode2Bits = 0x80000000u;
		outAmpsTime.x = p.x;
		outAmpsTime.y = p.y;
		memcpy( &outAmpsTime.z, &mode2Bits, sizeof( mode2Bits ) );
		outAmpsTime.w = vd->windTime;
	}
	else
	{
		// Mode 1: tree 3-tier sway (bit 31 of .z = 0; lo16 = flutterAmp, hi15 = invHeightScale)
		const float invHeightScale = 1.0f / Max( 1.0f, p.w );
		const uint32_t packedZ = ( uint32_t )R_WindFloatToHalfNonNeg( p.z )
								 | ( ( uint32_t )R_WindFloatToHalfNonNeg( invHeightScale ) << 16 );
		outAmpsTime.x = p.x;
		outAmpsTime.y = p.y;
		memcpy( &outAmpsTime.z, &packedZ, sizeof( packedZ ) );
		outAmpsTime.w = vd->windTime;
	}
}

void idRenderBackend::RB_SetWindSwayParms( const drawSurf_t* surf, const idMaterial* material )
{
	const viewEntity_t* space = ( surf != NULL ) ? surf->space : NULL;
	const bool wantWind = r_windSway.GetBool() && viewDef != NULL && viewDef->viewEntitys != NULL
						  && space != NULL && !space->isGuiSurface
						  && material != NULL && material->HasWindSway() && viewDef->windIntensity > 0.0f;
	if( !wantWind )
	{
		if( lastWindSwayActive )
		{
			renderProgManager.SetRenderParm( RENDERPARM_WIND_AMPS_TIME, vec4_zero.ToFloatPtr() );
			lastWindSwayActive = false;
		}
		return;
	}
	const bool worldBrushMode1 = ( material->GetWindSwayMode() == 1 && R_IsWorldBrushSpace( viewDef, space ) );
	const float worldBaseZ = worldBrushMode1 ? RB_ComputeWindWorldBaseZ( surf ) : 0.0f;
	idVec4 dirPhase;
	idVec4 ampsTime;
	RB_ComputeWindDirPhaseOS( viewDef, space, dirPhase, worldBrushMode1, worldBaseZ );
	RB_ComputeWindAmpsTime( viewDef, material, ampsTime );
	if( worldBrushMode1 )
	{
		// Bit 15 of packedZ (unused sign bit of non-negative f16 flutterAmp) flags static world-space .proc brushes.
		uint32_t packedZ = 0u;
		memcpy( &packedZ, &ampsTime.z, sizeof( packedZ ) );
		packedZ |= 0x00008000u;
		memcpy( &ampsTime.z, &packedZ, sizeof( packedZ ) );
	}
	renderProgManager.SetRenderParm( RENDERPARM_WIND_DIR_PHASE_OS, dirPhase.ToFloatPtr() );
	renderProgManager.SetRenderParm( RENDERPARM_WIND_AMPS_TIME, ampsTime.ToFloatPtr() );
	lastWindSwayActive = true;
}
// ---- END WP-RR9 ----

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

// ---- WP-BC7-SLOTS ( Stage 2 ): r_materialSlots, latched per 3D view in DrawViewInternal beside shadingRetroView. It gates
// the diffuseSlot / specSlot lobes only: a material whose RMAO.g is not metalness ( HasRepurposedSpecG ) still takes _ext
// and the blanket scalar metal ( rpShading.z bit 14 ) with it off, and HasMaterialSlots keeps it off the fast paths ----
bool shadingMaterialSlotsView = true;
// ---- END WP-BC7-SLOTS ----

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

// ---- TRACK T ( WP-T1 ) ----
idCVar r_softParticles( "r_softParticles", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "fade particle quads against scene depth" );
idCVar r_softParticlesDistance( "r_softParticlesDistance", "16", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "default soft-particle fade distance in world units", 1.0f, 1024.0f );
idCVar r_softParticlesDebug( "r_softParticlesDebug", "0", CVAR_RENDERER | CVAR_INTEGER, "0 off, 1 fade factor as grey, 2 soft green / marked hard red", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
// ---- TRACK T ( WP-T2 ) ----
idCVar r_softParticlesNearStart( "r_softParticlesNearStart", "4", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "near-camera fade start distance in world units", 0.0f, 64.0f );
idCVar r_softParticlesNearLength( "r_softParticlesNearLength", "24", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "near-camera fade length in world units; 0 disables near fade", 0.0f, 128.0f );
idCVar r_softParticlesNearCull( "r_softParticlesNearCull", "1", CVAR_RENDERER | CVAR_BOOL, "CPU-cull particle quads wholly nearer than r_softParticlesNearStart" );
// ---- END TRACK T ----

idScreenRect rb_refractCaptureRect;
bool rb_refractCaptureRectValid = false;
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
	const bool collectConcurrencyStats = com_concurrencyStats.GetBool();
	concurrencyStats = collectConcurrencyStats || ( skinProfileMode > 0 );
	if( concurrencyStats )
	{
		currentPass = BP_START;
		passStartDraws = pc.c_drawElements + pc.c_shadowElements;
		passStartMicroSec = Sys_Microseconds();
	}
	if( !GL_StartFrame() )
	{
		return;
	}
	const uint64 rbCmdsStartUs = Sys_Microseconds();
	renderHitchPhaseCounters_t rbPhaseBefore = {};
	R_GetHitchPhaseCounters( rbPhaseBefore );
	if( unlikely( skinProfileMode > 0 ) )
	{
		SkinProfileBeginBackendFrame();
	}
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

	if( r_coalescePostBlits.GetBool() && swapchainNeedsBlit
		&& ( deviceManager == nullptr || deviceManager->HasAcquiredSwapChainImage() ) )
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

	if( deviceManager == nullptr || deviceManager->HasAcquiredSwapChainImage() )
	{
		DrawFlickerBox();
	}

	// stop rendering on this thread
	uint64 backEndFinishTime = Sys_Microseconds();
	pc.cpuTotalMicroSec = backEndFinishTime - backEndStartTime;
	//puncho - share the total's ending sample with the main-thread tail timer.
	if( collectConcurrencyStats )
	{
		pc.timedEndMicroSec = backEndFinishTime;
	}

	// SRS - capture backend timing before GL_EndFrame() since it can block when r_mvkSynchronousQueueSubmits is enabled on macOS/MoltenVK
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_END );
	}
	const uint64 rbCmdsEndUs = Sys_Microseconds();
	if( rbCmdsEndUs > rbCmdsStartUs )
	{
		renderHitchPhaseCounters_t rbPhaseAfter = {};
		R_GetHitchPhaseCounters( rbPhaseAfter );
		const uint64 nestedRtUs = ( rbPhaseAfter.ssrRtUs >= rbPhaseBefore.ssrRtUs ) ? ( rbPhaseAfter.ssrRtUs - rbPhaseBefore.ssrRtUs ) : 0;
		const uint64 totalRbUs = rbCmdsEndUs - rbCmdsStartUs;
		const uint64 exclRbUs = ( totalRbUs > nestedRtUs ) ? ( totalRbUs - nestedRtUs ) : 0;
		R_NoteRbCmdsUs( exclRbUs );
	}
	const uint64 presentStartUs = rbCmdsEndUs;
	GL_EndFrame();
	const uint64 presentEndUs = Sys_Microseconds();
	if( presentEndUs > presentStartUs )
	{
		R_NotePresentUs( presentEndUs - presentStartUs );
	}
	//puncho
	if( concurrencyStats )
	{
		MarkBackendPass( BP_COUNT );
		currentPass = BP_START;
	}
	if( unlikely( skinProfileMode > 0 ) )
	{
		SkinProfileEndBackendFrame();
	}

	if( r_debugRenderToTexture.GetInteger() == 1 )
	{
		common->Printf( "3d: %i, 2d: %i, SetBuf: %i, CpyRenders: %i, CpyFrameBuf: %i\n", c_draw3d, c_draw2d, c_setBuffers, c_copyRenders, pc.c_copyFrameBuffer );
		pc.c_copyFrameBuffer = 0;
	}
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
	msaaGlowMaskCleared = false;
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

		// WP-RR9: guarantee wind sway uniforms start cleanly zeroed at every view (2D/HUD and 3D)
		renderProgManager.SetRenderParm( RENDERPARM_WIND_DIR_PHASE_OS, vec4_zero.ToFloatPtr() );
		renderProgManager.SetRenderParm( RENDERPARM_WIND_AMPS_TIME, vec4_zero.ToFloatPtr() );
		lastWindSwayActive = false;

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
		// z: WP-RR1 (R-16) probe contact floor (reuses retired S4 lane); w: T1's filter variance, Tokuyoshi's 1 / ( 2 pi ) times r_specularAAStrength
		const float specAAStrength = idMath::ClampFloat( 0.25f, 2.0f, r_specularAAStrength.GetFloat() );
		const float probeContactFloor = idMath::ClampFloat( 0.0f, 1.0f, r_probeContactFloor.GetFloat() );
		const float shadingTune[4] = { bendStrength, bendOffset, probeContactFloor, 0.15915494f * specAAStrength };
		SetFragmentParm( RENDERPARM_SHADING, shading );
		SetFragmentParm( RENDERPARM_SHADING_TUNE, shadingTune );
		// ---- END MS ----

		// Global PBR texture roughness multiplier carried in pc.rpJointOffset.w (preserved across draws by RenderBackend_NVRHI)
		uint32_t jointBits[4];
		memcpy( jointBits, renderProgManager.GetUniformValue( RENDERPARM_JOINT_OFFSET ), sizeof( jointBits ) );
		const float roughScale = idMath::ClampFloat( 0.1f, 2.0f, r_roughnessScale.GetFloat() );
		memcpy( &jointBits[3], &roughScale, sizeof( float ) );
		renderProgManager.SetRenderParm( RENDERPARM_JOINT_OFFSET, reinterpret_cast<const float*>( jointBits ) );
	}

	// ---- TRACK K ( WP-K4 ): whether this view records the reflections' inputs ----
	SsrViewBegin( _viewDef, is3D );

	// ---- WP-SK2 (O2-3): unified GPU compute pre-skinning (before SsrRtPass so RT sees freshly pre-skinned verts) ----
	if( is3D && ( r_skinCompute.GetBool() || preSkinManager.IsActive() ) )
	{
		renderLog.OpenBlock( "PreSkin" );
		const bool recordGpuTimer = ( skinProfileMode > 0 ) && _viewDef->isMainView && glConfig.timerQueryAvailable &&
									( preSkinTimerSlot >= 0 && preSkinTimerSlot < ( int )NUM_FRAME_DATA ) &&
									!preSkinTimerUsed[preSkinTimerSlot];
		nvrhi::ITimerQuery* gpuQuery = nullptr;
		if( recordGpuTimer )
		{
			nvrhi::IDevice* const dev = ( deviceManager != NULL ) ? deviceManager->GetDevice() : NULL;
			if( !preSkinTimerQueries[preSkinTimerSlot] && dev != NULL )
			{
				preSkinTimerQueries[preSkinTimerSlot] = dev->createTimerQuery();
			}
			gpuQuery = preSkinTimerQueries[preSkinTimerSlot].Get();
			if( gpuQuery != nullptr )
			{
				commandList->beginTimerQuery( gpuQuery );
			}
		}
		const uint64 preSkinStartUs = ( skinProfileMode > 0 ) ? Sys_Microseconds() : 0ull;
		const bool preSkinnedAny = preSkinManager.PreSkinView( commandList, _viewDef );
		if( skinProfileMode > 0 )
		{
			const uint64 preSkinEndUs = Sys_Microseconds();
			if( preSkinEndUs > preSkinStartUs )
			{
				pc.cpuPreSkinMicroSec += ( preSkinEndUs - preSkinStartUs );
			}
		}
		if( gpuQuery != nullptr )
		{
			commandList->endTimerQuery( gpuQuery );
			preSkinTimerUsed[preSkinTimerSlot] = true;
		}
		if( preSkinnedAny || gpuQuery != nullptr )
		{
			ResetGraphicsStateCache();
		}
		renderLog.CloseBlock();
	}
	// ---- END WP-SK2 ----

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

	// ---- WP-RR10 ( RR-D6 ): ensure dummy wound buffer exists and upload active per-view wound SSBO once before depth & shadow passes ----
	if( is3D )
	{
		RB_UploadEntityWounds( _viewDef );
	}
	// ---- END WP-RR10 ----

	// ---- WP-RR11: flush dirty world-splat atlas sub-rects, pendingGpuClear, & per-view renderOrigin before any render pass ----
	// Do NOT gate on HasAnyWorldSplats() here: pendingGpuClear after a retained-map reload has activeTileCount == 0
	// and must flush immediately rather than staying dead code until the first new splat hitches.
	worldSplatAtlasTex = worldSplatDummyAtlas.Get();
	worldSplatTileTableBuf = worldSplatDummyTable.Get();
	worldSplatActiveView = false;
	if( is3D && _viewDef->renderWorld != NULL && R_WorldSplatsNeedsFlush( _viewDef->renderWorld ) )
	{
		nvrhi::ITexture* atlasTex = NULL;
		nvrhi::IBuffer* tableBuf = NULL;
		R_WorldSplatsFlushForView( _viewDef->renderWorld, commandList, _viewDef, atlasTex, tableBuf );
		if( atlasTex != NULL && tableBuf != NULL )
		{
			worldSplatAtlasTex = atlasTex;
			worldSplatTileTableBuf = tableBuf;
			worldSplatActiveView = true;
		}
	}
	// ---- END WP-RR11 ----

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
	hdrDepthOnlyEligible = false;
	// cleared as the frame's debug clear cleared _hdr where that is on ( r_clear, r_singleArea, r_showOverDraw ), else (0,0,0,1)
	float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	const bool debugClear = R_DebugClearColor( clear );
	const bool nonBlackDebugClear = debugClear && ( clear[0] != 0.0f || clear[1] != 0.0f || clear[2] != 0.0f );
	if( msaaView )
	{
		globalFramebuffers.msaaFBO->Bind();
		if( ( !r_depthOnlyPrepass.GetBool() || msaaSeed ) && !nonBlackDebugClear )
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
		msaaDepthOnlyEligible = !msaaSeed && !nonBlackDebugClear;
	}
	else
	{
		// WP-RR5 Step 5B (RR-D2): capture-safe non-MSAA depth-only prepass into hdrDepthFBO
		const bool hasSubview = ( numDrawSurfs > 0 && drawSurfs[0]->material->GetSort() == SS_SUBVIEW );
		hdrDepthOnlyEligible = r_depthOnlyPrepass.GetBool()
			&& globalFramebuffers.hdrDepthFBO != NULL
			&& Framebuffer::GetActiveFramebuffer() == globalFramebuffers.hdrFBO
			&& is3D
			&& !_viewDef->isSubview
			&& _viewDef->targetRender == NULL
			&& ( _viewDef->renderView.rdflags & RDF_IRRADIANCE ) == 0
			&& !bakeCaptureView
			&& !hasSubview
			&& !nonBlackDebugClear;
		if( hdrDepthOnlyEligible )
		{
			GL_Clear( true, false, false, 0, 0.0f, 0.0f, 0.0f, 1.0f );
		}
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
	hdrDepthOnlyEligible = false;
	if( msaaView && unlikely( skinProfileMode > 0 ) )
	{
		const uint64 msaaEndUs = Sys_Microseconds();
		const int msaaEndDraws = pc.c_drawElements + pc.c_shadowElements;
		SkinProfileRecordDepthMsaa( static_cast<uint32>( msaaEndUs - passStartMicroSec ), static_cast<uint32>( msaaEndDraws - passStartDraws ) );
	}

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
	bool gbufferFilledInDepthPass = false;
	if( msaaView )
	{
		msaaActive = false;
		const bool motionWanted = MotionVectorsWanted();
		const bool sampleRateOk = ( deviceManager != NULL && deviceManager->GetSampleRateShadingSupported() );
		const bool allowDepthResolve = ( r_msaaDepthResolve.GetInteger() >= 1 ) && !needGbuffer && !motionWanted && sampleRateOk && ( r_showLightCount.GetInteger() == 0 );
		const bool mergeDepthGbuffer = !allowDepthResolve
			&& needGbuffer
			&& r_gbufferMergeDepth.GetBool()
			&& r_gbufferNormalFix.GetBool()
			&& !ssrCensusView
			&& !motionWanted
			&& globalFramebuffers.geometryBufferFBO != NULL
			&& globalFramebuffers.hdrDepthFBO != NULL
			&& ( _viewDef->renderView.rdflags & ( RDF_NOAMBIENT | RDF_PROBECAPTURE ) ) == 0;
		if( allowDepthResolve && MsaaResolveDepth( _viewDef ) )
		{
			msaaDepthResolved = true;
		}
		else if( mergeDepthGbuffer )
		{
			globalFramebuffers.hdrFBO->Bind();
			ResetGraphicsStateCache();
			FillDepthAndGbufferMerged( drawSurfs, numDrawSurfs );
			gbufferFilledInDepthPass = true;
		}
		else
		{
			globalFramebuffers.hdrFBO->Bind();
			ResetGraphicsStateCache();
			depthFillMask = GLS_COLORMASK | GLS_ALPHAMASK;
			FillDepthBufferFast( drawSurfs, numDrawSurfs, true );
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
		if( !gbufferFilledInDepthPass )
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
		}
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
		if( optStages && glowGateView && ViewHasActiveGlowStage( drawSurfs, numDrawSurfs, stereoEye ) )
		{
			if( msaaActive && globalFramebuffers.msaaGlowMask != NULL )
			{
				if( !msaaGlowMaskCleared )
				{
					msaaGlowMaskCleared = true;
					commandList->clearTextureFloat( globalFramebuffers.msaaGlowMask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
					ResetGraphicsStateCache();
				}
			}
			else if( !glowMaskCleared )
			{
				glowMaskCleared = true;
				commandList->clearTextureFloat( globalImages->glowMaskImage->GetTextureHandle(), nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
				ResetGraphicsStateCache();
			}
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

		// WP-SFX3 (P0-6): Scan active refract surfaces BEFORE AVBOIT so Pass 4b can partition additive particles
		// cleanly into background (<= localLastRefractIdx, refracted/frosted through glass) vs foreground (> localLastRefractIdx).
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

		// ---- WP-R8 ( Wave 4D ) + WP-SFX3: render particleQuads AVBOIT after pre-translucent reflections capture, before refract/translucent passes ----
		if( hasAvboitParticles && processed < numDrawSurfs )
		{
			const int localLastRefractIdx = ( numActiveRefract > 0 ) ? ( lastActiveRefractIdx - processed ) : INT_MAX;
			avboitRanThisView = avboitPass->Render( commandList, _viewDef, drawSurfs + processed, numDrawSurfs - processed, stereoEye, guiScreenOffset, localLastRefractIdx );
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
		// ---- END WP-R8 / WP-SFX3 ----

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
			if( concurrencyStats )
			{
				MarkBackendPass( BP_REFRACT );
			}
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
			rb_refractCaptureRectValid = false;
			if( pprCapturedSceneColor == NULL )
			{
				rb_refractCaptureRect = refractUnionRect;
				rb_refractCaptureRectValid = true;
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

				// A-P2-23: Upload blended room L2 RGB SH irradiance so refract.ps.hlsl sludge illumination
				// reads actual room lighting even when opaque passes uploaded lightgrid probeGuardSH.
				SetVertexParms( RENDERPARM_SH_IRRADIANCE_0, _viewDef->shIrradiance[0].ToFloatPtr(), 9 );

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
			rb_refractCaptureRectValid = false;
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

		// WP-SFX3 (SFX-D9 / F2 P0-8): draw foreground-of-glass additive particles after DrawRefractPass / DSP_REFRACT_REMAINDER
		// (0.00 us idle fast path when m_AdditiveDrawsFg is empty, e.g., numActiveRefract == 0).
		if( avboitRanThisView && avboitPass != nullptr )
		{
			avboitPass->RenderAdditiveForeground( commandList, _viewDef );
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

	// ---- TRACK T ( WP-T1 ) + WP-SFX0 (F2 P1-10): capture soft depth validity before clearing for fog/blend lights ----
	const bool fxSoftDepthValid = softParticleDepthValid;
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

			// WP-RR4 (H-03): copy only the padded union scissor of SS_POST_PROCESS surfaces when it covers < 55% of the viewport
			const nvrhi::TextureDesc& srcDesc = blitParms.sourceTexture->getDesc();
			const bool canScissorCopy = r_useScissor.GetBool()
				&& !avboitDistortionValid
				&& copyTarget->GetWidth() <= ( int )srcDesc.width
				&& copyTarget->GetHeight() <= ( int )srcDesc.height
				&& ( !R_ViewIsScaled( _viewDef ) || copyTarget != globalFramebuffers.postProcFBO );
			if( canScissorCopy )
			{
				idScreenRect postUnionRect;
				postUnionRect.Clear();
				bool forceFullCopy = false;
				int padPx = Max( 64, idMath::Ftoi( 64.0f * ( float )h / 1080.0f + 0.5f ) );
				const int maxDim = Max( w, h );
				for( int i = processed; i < numDrawSurfs; i++ )
				{
					const drawSurf_t* surf = drawSurfs[i];
					if( surf->scissorRect.IsEmpty() )
					{
						forceFullCopy = true;
						break;
					}
					// A-P2-11: Size copy pad from each active heatHaze stage's deformMagnitude (0.02 * mag * max(w, h) + 4)
					// and fall back to a full copy for unknown custom post-process stages.
					const idMaterial* mat = surf->material;
					const float* regs = surf->shaderRegisters;
					if( mat != NULL && regs != NULL )
					{
						const int numStages = mat->GetNumStages();
						for( int s = 0; s < numStages; s++ )
						{
							const shaderStage_t* pStage = mat->GetStage( s );
							if( pStage->lighting != SL_AMBIENT || pStage->newStage == NULL || regs[pStage->conditionRegister] == 0.0f )
							{
								continue;
							}
							const newShaderStage_t* ns = pStage->newStage;
							if( ns->glslProgram < 0 )
							{
								continue;
							}
							const char* fragName = renderProgManager.GetShaderName( ns->fragmentProgram );
							const bool isHeatHaze = ( idStr::Icmp( fragName, "heatHaze" ) == 0
													  || idStr::Icmp( fragName, "heatHazeWithMask" ) == 0
													  || idStr::Icmp( fragName, "heatHazeWithMaskAndVertex" ) == 0 );
							if( isHeatHaze )
							{
								float mag = 0.0f;
								if( ns->numVertexParms >= 2 )
								{
									const int rx = ns->vertexParms[1][0];
									const int ry = ns->vertexParms[1][1];
									const float mx = ( rx >= 0 ) ? idMath::Fabs( regs[rx] ) : 0.0f;
									const float my = ( ry >= 0 ) ? idMath::Fabs( regs[ry] ) : 0.0f;
									mag = Max( mx, my );
								}
								if( !( mag >= 0.0f && mag <= 50.0f ) )
								{
									forceFullCopy = true;
									break;
								}
								const int stagePad = ( int )idMath::Ceil( 0.02f * mag * ( float )maxDim ) + 4;
								padPx = Max( padPx, stagePad );
							}
							else
							{
								forceFullCopy = true;
								break;
							}
						}
						if( forceFullCopy )
						{
							break;
						}
					}
					idScreenRect r;
					r.Clear();
					r.x1 = ( short )Max( ( int )_viewDef->viewport.x1, _viewDef->viewport.x1 + surf->scissorRect.x1 );
					r.x2 = ( short )Min( ( int )_viewDef->viewport.x2, _viewDef->viewport.x1 + surf->scissorRect.x2 );
					r.y1 = ( short )Max( ( int )_viewDef->viewport.y1, _viewDef->viewport.y2 - surf->scissorRect.y2 );
					r.y2 = ( short )Min( ( int )_viewDef->viewport.y2, _viewDef->viewport.y2 - surf->scissorRect.y1 );
					if( !r.IsEmpty() )
					{
						postUnionRect.Union( r );
					}
				}
				if( !forceFullCopy && !postUnionRect.IsEmpty() )
				{
					const int rx0 = idMath::ClampInt( 0, copyTarget->GetWidth() - 1, Max( ( int )_viewDef->viewport.x1, ( int )postUnionRect.x1 - padPx ) );
					const int ry0 = idMath::ClampInt( 0, copyTarget->GetHeight() - 1, Max( ( int )_viewDef->viewport.y1, ( int )postUnionRect.y1 - padPx ) );
					const int rx1 = idMath::ClampInt( rx0 + 1, copyTarget->GetWidth(), Min( ( int )_viewDef->viewport.x2, ( int )postUnionRect.x2 + padPx ) + 1 );
					const int ry1 = idMath::ClampInt( ry0 + 1, copyTarget->GetHeight(), Min( ( int )_viewDef->viewport.y2, ( int )postUnionRect.y2 + padPx ) + 1 );
					const int64 rectArea = ( int64 )( rx1 - rx0 ) * ( int64 )( ry1 - ry0 );
					const int64 vpArea = ( int64 )Max( 1, w ) * ( int64 )Max( 1, h );
					if( rectArea * 100 < vpArea * 55 )
					{
						const float invSrcW = 1.0f / ( float )Max( 1u, srcDesc.width );
						const float invSrcH = 1.0f / ( float )Max( 1u, srcDesc.height );
						blitParms.targetViewport = nvrhi::Viewport( ( float )rx0, ( float )rx1, ( float )ry0, ( float )ry1, 0.0f, 1.0f );
						blitParms.sourceBox = idVec4( ( float )rx0 * invSrcW, ( float )ry0 * invSrcH, ( float )( rx1 - rx0 ) * invSrcW, ( float )( ry1 - ry0 ) * invSrcH );
					}
				}
			}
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
		renderLog.CloseMainBlock( MRB_DRAW_SHADER_PASSES_POST );
	}

	// ---- WP-SPRITE-FX ( Stage 4 ): placeable 3D FX volumes & post-Forward+ distortion pass (0 B / 0 us idle) ----
	if( is3D && ( _viewDef->renderView.rdflags & RDF_IRRADIANCE ) == 0 && !bakeCaptureView && !_viewDef->isRefractMirror
			&& _viewDef->fxVolumes != NULL && _viewDef->fxVolumes->numVolumes > 0 && !r_skipPostProcess.GetBool() )
	{
		DrawFxVolumePass( _viewDef, hiZBuiltThisView, fxSoftDepthValid );
	}
	avboitDistortionValid = false;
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
		if( !( _viewDef->renderView.rdflags & RDF_BAKE_NODISPLAY )
			&& ( deviceManager == nullptr || deviceManager->HasAcquiredSwapChainImage() ) )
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
				if( !( scaledView && _viewDef->isSubview ) && !_viewDef->isRefractMirror
					&& ( deviceManager == nullptr || deviceManager->HasAcquiredSwapChainImage() ) )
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

	if( bridgeCapture != nullptr && bridgeCapture->active && viewDef->isMainView && bridgeCapture->colorStaging != nullptr )
	{
		if( bridgeCapture->wantDepth && bridgeCapture->depthStaging != nullptr
				&& globalImages->hierarchicalZbufferImage != NULL && globalImages->currentDepthImage != NULL
				&& globalFramebuffers.csDepthFBO[0] != NULL )
		{
			if( !hiZValidThisView )
			{
				commonPasses.BlitTexture( commandList, globalFramebuffers.csDepthFBO[0]->GetApiObject(), globalImages->currentDepthImage->GetTextureHandle(), &bindingCache );
				ResetGraphicsStateCache();
			}
			nvrhi::ITexture* depthTex = globalImages->hierarchicalZbufferImage->GetTextureHandle();
			if( depthTex != nullptr )
			{
				const uint32_t copyW = Min( bridgeCapture->width, depthTex->getDesc().width );
				const uint32_t copyH = Min( bridgeCapture->height, depthTex->getDesc().height );
				if( copyW > 0 && copyH > 0 )
				{
					nvrhi::TextureSlice srcSlice;
					srcSlice.mipLevel = 0;
					srcSlice.width = copyW;
					srcSlice.height = copyH;
					nvrhi::TextureSlice dstSlice;
					dstSlice.mipLevel = 0;
					dstSlice.width = copyW;
					dstSlice.height = copyH;
					commandList->copyTexture( bridgeCapture->depthStaging, dstSlice, depthTex, srcSlice );
				}
			}
		}
		if( globalImages->ldrImage != NULL )
		{
			nvrhi::ITexture* ldrTex = globalImages->ldrImage->GetTextureHandle();
			if( ldrTex != nullptr )
			{
				const uint32_t copyW = Min( bridgeCapture->width, ldrTex->getDesc().width );
				const uint32_t copyH = Min( bridgeCapture->height, ldrTex->getDesc().height );
				if( copyW > 0 && copyH > 0 )
				{
					nvrhi::TextureSlice srcSlice;
					srcSlice.mipLevel = 0;
					srcSlice.width = copyW;
					srcSlice.height = copyH;
					nvrhi::TextureSlice dstSlice;
					dstSlice.mipLevel = 0;
					dstSlice.width = copyW;
					dstSlice.height = copyH;
					commandList->copyTexture( bridgeCapture->colorStaging, dstSlice, ldrTex, srcSlice );
				}
			}
		}
		bridgeCapture->effectiveZNear = idMath::Fabs( viewDef->projectionMatrix[3 * 4 + 2] );
		if( bridgeCapture->effectiveZNear <= 0.0f )
		{
			bridgeCapture->effectiveZNear = r_znear.GetFloat();
		}
		bridgeCapture->jitterPx[0] = 0.0f;
		bridgeCapture->jitterPx[1] = 0.0f;
		bridgeCapture->numDraws = ( uint32_t )viewDef->numDrawSurfs;
		uint32_t lightCount = 0;
		for( const viewLight_t* vl = viewDef->viewLights; vl != NULL; vl = vl->next )
		{
			lightCount++;
		}
		bridgeCapture->numLights = lightCount;
		bridgeCapture->capturedThisFrame = true;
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
		else if( bridgeCapture != nullptr && bridgeCapture->active && ( viewDef->renderView.rdflags & RDF_MAINVIEW ) != 0 )
		{
			if( globalFramebuffers.ldrFBO != NULL )
			{
				nvrhi::utils::ClearColorAttachment( commandList, globalFramebuffers.ldrFBO->GetApiObject(), 0, nvrhi::Color( 0.0f, 0.0f, 0.0f, 1.0f ) );
			}
			if( bridgeCapture->wantDepth && globalImages->hierarchicalZbufferImage != NULL )
			{
				commandList->clearTextureFloat( globalImages->hierarchicalZbufferImage->GetTextureHandle(), nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), nvrhi::Color( DEPTH_CONVENTION_CLEAR ) );
			}
			if( bridgeCapture->colorStaging != nullptr && globalImages->ldrImage != NULL )
			{
				nvrhi::ITexture* ldrTex = globalImages->ldrImage->GetTextureHandle();
				if( ldrTex != nullptr )
				{
					const uint32_t copyW = Min( bridgeCapture->width, ldrTex->getDesc().width );
					const uint32_t copyH = Min( bridgeCapture->height, ldrTex->getDesc().height );
					if( copyW > 0 && copyH > 0 )
					{
						nvrhi::TextureSlice srcSlice;
						srcSlice.mipLevel = 0;
						srcSlice.width = copyW;
						srcSlice.height = copyH;
						nvrhi::TextureSlice dstSlice;
						dstSlice.mipLevel = 0;
						dstSlice.width = copyW;
						dstSlice.height = copyH;
						commandList->copyTexture( bridgeCapture->colorStaging, dstSlice, ldrTex, srcSlice );
					}
				}
			}
			if( bridgeCapture->wantDepth && bridgeCapture->depthStaging != nullptr && globalImages->hierarchicalZbufferImage != NULL )
			{
				nvrhi::ITexture* depthTex = globalImages->hierarchicalZbufferImage->GetTextureHandle();
				if( depthTex != nullptr )
				{
					const uint32_t copyW = Min( bridgeCapture->width, depthTex->getDesc().width );
					const uint32_t copyH = Min( bridgeCapture->height, depthTex->getDesc().height );
					if( copyW > 0 && copyH > 0 )
					{
						nvrhi::TextureSlice srcSlice;
						srcSlice.mipLevel = 0;
						srcSlice.width = copyW;
						srcSlice.height = copyH;
						nvrhi::TextureSlice dstSlice;
						dstSlice.mipLevel = 0;
						dstSlice.width = copyW;
						dstSlice.height = copyH;
						commandList->copyTexture( bridgeCapture->depthStaging, dstSlice, depthTex, srcSlice );
					}
				}
			}
			bridgeCapture->effectiveZNear = idMath::Fabs( viewDef->projectionMatrix[3 * 4 + 2] );
			if( bridgeCapture->effectiveZNear <= 0.0f )
			{
				bridgeCapture->effectiveZNear = r_znear.GetFloat();
			}
			bridgeCapture->jitterPx[0] = 0.0f;
			bridgeCapture->jitterPx[1] = 0.0f;
			bridgeCapture->numDraws = 0;
			bridgeCapture->numLights = 0;
			bridgeCapture->capturedThisFrame = true;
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
