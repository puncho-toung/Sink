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

#ifndef __RENDERER_BACKEND_LOCAL_H__
#define __RENDERER_BACKEND_LOCAL_H__

// Renderer-private shared declarations for the RenderBackend*.cpp translation units.
// Never include this header from RenderBackend.h or outside neo/renderer/RenderBackend*.cpp.
// INVARIANT: ZERO mutable static variables and ZERO non-inline static functions.

class DeviceManager;
class Framebuffer;
struct decalProjRuntime_t;

// ---- Shared external engine pointers & helpers ----
extern DeviceManager* deviceManager;
extern bool R_DebugClearColor( float rgba[4] );

// ---- Consolidated external CVars referenced across RenderBackend TUs ----
extern idCVar com_concurrencyStats;
extern idCVar stereoRender_swapEyes;
extern idCVar rs_enable;
extern idCVar r_ssr;
extern idCVar r_ssrDebug;
extern idCVar r_ssrDebugLevel;
extern idCVar r_ssrIdleSkip;
extern idCVar r_ssrTestColorOwed;
extern idCVar r_ssrTestScrub;
extern idCVar r_ssrRoughnessCutoff;
extern idCVar r_ssrTraceSteps;
extern idCVar r_ssrMaxDistance;
extern idCVar r_ssrBloodTone;
extern idCVar r_ssrTestHitPosition;
extern idCVar r_pprRays;
extern idCVar r_ssrRays;

// ---- CVars canonically defined in RenderBackend.cpp and shared across sibling TUs ----
extern idCVar r_gtaoWeapon;
extern idCVar r_joinDraws;
extern idCVar r_depthShadowInstancing;
extern idCVar r_depthOnlyPrepass;
extern idCVar r_gbufferMergeDepth;
extern idCVar r_coalescePostBlits;
extern idCVar r_hiZFastDispatch;
extern idCVar r_stagePassOptimize;
extern idCVar r_ssrFuseResolve;
extern idCVar r_glowRectOptimize;
extern idCVar r_gbufferNormalFix;
extern idCVar r_msaaResolve;
extern idCVar r_msaaCopy;
extern idCVar r_motionBlur;
extern idCVar r_skipShaderPasses;
extern idCVar r_skipInteractionFastPath;

// ---- Bake screen pass counter enum (TRACK J) ----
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

// ---- Interaction texture unit bindings (compile-time constants) ----
constexpr int INTERACTION_TEXUNIT_BUMP			= 0;
constexpr int INTERACTION_TEXUNIT_SPECULARMIX	= 1;
constexpr int INTERACTION_TEXUNIT_BASECOLOR		= 2;

constexpr int INTERACTION_TEXUNIT_FALLOFF		= 3;	// RB: also _brdfLut
constexpr int INTERACTION_TEXUNIT_PROJECTION	= 4;	// RB: also SSAO render target
constexpr int INTERACTION_TEXUNIT_SHADOWMAPS	= 5;
constexpr int INTERACTION_TEXUNIT_JITTER		= 6;

constexpr int INTERACTION_TEXUNIT_AMBIENT_CUBE1 = 7;
constexpr int INTERACTION_TEXUNIT_SPECULAR_CUBE1 = 8;
constexpr int INTERACTION_TEXUNIT_SPECULAR_CUBE2 = 9;
constexpr int INTERACTION_TEXUNIT_SPECULAR_CUBE3 = 10;
constexpr int INTERACTION_TEXUNIT_DEPTH_CUBE = 12;		// shared IBL binding layout uses SRVs t3/t4/t7/t8/t9/t10, t11 and t12 are free but
														// skinned variant pulls in a joint buffer at StructuredBuffer_SRV(11)
constexpr int INTERACTION_TEXUNIT_DEPTH_CUBE2 = 13;
constexpr int INTERACTION_TEXUNIT_DEPTH_CUBE3 = 14;		// 13 and 14 are inter-probe distances

// ---- WP-DL0/1 ( Wave 3D ): Layer-B / decalProj textures bound in Set 1 at t30..t32 ----
constexpr int INTERACTION_TEXUNIT_BUMP2			= 16;
constexpr int INTERACTION_TEXUNIT_SPECULAR2		= 17;
constexpr int INTERACTION_TEXUNIT_DIFFUSE2		= 18;

// ---- Stateless inline helpers ----
static ID_INLINE void SetVertexParm( renderParm_t rp, const float value[4] )
{
	renderProgManager.SetUniformValue( rp, value );
}

static ID_INLINE void SetVertexParms( renderParm_t rp, const float values[], int num )
{
	for( int i = 0; i < num; i++ )
	{
		renderProgManager.SetUniformValue( ( renderParm_t )( rp + i ), values + ( i * 4 ) );
	}
}

static ID_INLINE void SetFragmentParm( renderParm_t rp, const float value[4] )
{
	renderProgManager.SetUniformValue( rp, value );
}

// ---- WP-DROP-LEGACY-PBR: treat NULL, _black, _defaultRmao, and defaulted missing textures as non-specular fallback ----
static ID_INLINE bool R_IsFallbackSpecular( const idImage* img )
{
	return img == NULL || img == globalImages->blackImage || img == globalImages->defaultRmaoImage || img->IsDefaulted();
}

// ---- WP-RR10 ( RR-D6 ): surface belongs to an entity with active ellipsoid gore cutouts ----
static ID_INLINE bool R_SurfaceIsWounded( const drawSurf_t* surf )
{
	return r_woundCutouts.GetBool() && surf != NULL && surf->space != NULL && surf->space->woundSlot != 0u;
}

// ---- Shared mutable state (single canonical definition in RenderBackend.cpp) ----
extern int ssrFrameCounts[4];
extern bool shadingAnisoView;
extern int shadingSetDraws[3];
extern bool shadingMaterialSlotsView;
extern idScreenRect rb_refractCaptureRect;
extern bool rb_refractCaptureRectValid;

// ---- Cross-TU internal helper prototypes ----
// RenderBackend.cpp
bool RB_JoinTouching( const drawSurf_t* first, vertCacheHandle_t& runIndexCache, int& runNumIndexes, const drawSurf_t* next );
void R_BakeCountScreenPass( const viewDef_t* viewDef, bakeScreenPass_t pass );
Framebuffer* R_SupersampleCopyTarget( const viewDef_t* viewDef, nvrhi::ITexture* source, idVec4& sourceBox );
void RB_GetShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture, float matrix[16] );
void RB_LoadShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture );
void RB_BakeTextureMatrixIntoTexgen( idPlane lightProject[3], const float* textureMatrix );

// RenderBackend_gbuffer.cpp
bool R_ViewHasForwardTranslucent( const viewDef_t* viewDef, const drawSurf_t* const* drawSurfs, int numDrawSurfs, bool pprTransActive );

// RenderBackend_interactions.cpp
uint64 R_MaterialCullBits( const idMaterial* surfaceMaterial );
bool R_PprTranslucentSurf( const drawSurf_t* surf, bool pprTransActive );
bool R_DualLayerDrawActive( const viewDef_t* viewDef, const drawSurf_t* surf, bool& outIsDecalProj, const decalProjRuntime_t*& outDecalRuntime );
bool R_FlowMapDrawActive( const viewDef_t* viewDef, const drawSurf_t* surf );
void RB_SetupForFastPathInteractions( const idVec4& diffuseColor, const idVec4& specularColor );
bool R_ViewHasTranslucentInteractions( const viewDef_t* viewDef );

// RenderBackend_stages.cpp
int FroxelFogBlendKind( const uint64 stateBits );

// RenderBackend_reflections.cpp
bool R_SurfaceUsesGlassPbr( const drawSurf_t* surf );
bool RB_IsActiveRefractSurface( const viewDef_t* viewDef, const drawSurf_t* surf, const int stereoEye );
bool RB_RefractSurfaceHasPostStages( const drawSurf_t* surf );

#endif // __RENDERER_BACKEND_LOCAL_H__
