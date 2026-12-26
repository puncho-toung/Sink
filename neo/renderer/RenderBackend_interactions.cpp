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

#include "RenderCommon.h"
#include "Framebuffer.h"
#include "RenderPass.h"
#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>

#include "Passes/LightFroxelPass.h"
#include "Passes/PprPass.h"
#include "NormalVariance.h"
#include "RenderBackend_local.h"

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

uint64 R_MaterialCullBits( const idMaterial* surfaceMaterial )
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

bool R_PprTranslucentSurf( const drawSurf_t* surf, bool pprTransActive )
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
bool R_DualLayerDrawActive( const viewDef_t* viewDef, const drawSurf_t* surf, bool& outIsDecalProj, const decalProjRuntime_t*& outDecalRuntime )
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
	if( surf == NULL || surf->jointCache != 0 || surf->material == NULL || R_SurfaceIsWounded( surf ) )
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
	const float specLightScale = lightScale * Max( 0.0f, r_specularScale.GetFloat() );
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
		specModB.Set( rt->specularColor.x * specLightScale, rt->specularColor.y * specLightScale, rt->specularColor.z * specLightScale, 0.0f );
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
			specModB.Set( dl->specularColor.x * specLightScale, dl->specularColor.y * specLightScale, dl->specularColor.z * specLightScale, 0.0f );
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
	if( R_IsHardwareSrgbFormat( diffB->GetOpts().format ) )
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

// ---- WP-RR10: Opaque wet PBR FlowMap + floating/submerged sludge activation & Layer-B parm reuse ----
bool R_FlowMapDrawActive( const viewDef_t* viewDef, const drawSurf_t* surf )
{
	if( !r_flowMap.GetBool() || viewDef == NULL || viewDef->isSubview )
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
	if( !mat->TestMaterialFlag( MF_FLOWMAP ) || mat->GetFlowMapImage() == NULL || mat->TestMaterialFlag( MF_DUAL_LAYER ) )
	{
		return false;
	}
	if( !( llv->allMaterials || mat->TestMaterialFlag( MF_FORWARD ) ) )
	{
		return false;
	}
	const bool eligible = llv->expandMaterials ? mat->CanForwardList() : ( mat->GetFastPathBumpImage() != NULL );
	return eligible;
}

void idRenderBackend::SetupFlowMapParms( const drawInteraction_t* din, bool useSsr )
{
	const idMaterial* mat = ( din->surf != NULL ) ? din->surf->material : NULL;
	idImage* flowImg = ( mat != NULL && mat->GetFlowMapImage() != NULL ) ? mat->GetFlowMapImage() : globalImages->flatNormalMap;
	idImage* noiseImg = ( mat != NULL && mat->GetFlowNoiseImage() != NULL ) ? mat->GetFlowNoiseImage() : globalImages->blueNoiseImage256;
	idImage* sludgeImg = ( mat != NULL && mat->GetSludgeMapImage() != NULL ) ? mat->GetSludgeMapImage() : globalImages->blackImage;

	GL_SelectTexture( INTERACTION_TEXUNIT_BUMP2 );
	flowImg->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_SPECULAR2 );
	noiseImg->Bind();
	GL_SelectTexture( INTERACTION_TEXUNIT_DIFFUSE2 );
	sludgeImg->Bind();

	uint32 flowFlags = 0u;
	const bool hasSludge = ( mat != NULL && mat->TestMaterialFlag( MF_SLUDGE ) && mat->GetSludgeMapImage() != NULL && !sludgeImg->IsDefaulted() );
	if( hasSludge )
	{
		flowFlags |= 1u;
		if( R_IsHardwareSrgbFormat( sludgeImg->GetOpts().format ) )
		{
			flowFlags |= 64u;
		}
		else if( sludgeImg->GetOpts().colorFormat == CFM_YCOCG_DXT5 )
		{
			flowFlags |= 32u;
		}
	}
	if( useSsr )
	{
		flowFlags |= 2u;
	}

	const idVec4 flowP = ( mat != NULL ) ? mat->GetFlowParams() : idVec4( 0.08f, 1.0f, 1.0f, 1.0f );
	const idVec4 sludgeP = ( mat != NULL ) ? mat->GetSludgeParams() : idVec4( 1.0f, 0.0f, 1.0f, 0.72f );
	const float timeSec = ( viewDef != NULL ) ? ( viewDef->renderView.time[0] * 0.001f ) : 0.0f;
	const idVec4 flowMeta( timeSec, ( float )flowFlags, 0.0f, 0.0f );

	SetFragmentParm( RENDERPARM_LAYERB_DIFFUSEMODIFIER, flowP.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_LAYERB_SPECULARMODIFIER, sludgeP.ToFloatPtr() );
	SetFragmentParm( RENDERPARM_LAYERB_BUMPMATRIX_S, flowMeta.ToFloatPtr() );
}
// ---- END WP-RR10 ----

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
	// ---- WP-RR10: opaque wet PBR FlowMap, dual-ellipsoid wound cutouts, and retroEyeGlow ----
	const bool drawWounded = R_SurfaceIsWounded( din->surf );
	const bool drawRetroEye = ( useIBL || setInteractionShader ) && !drawRetro && din->surf != NULL && din->surf->material != NULL
		&& din->surf->material->HasRetroEyeGlow();
	const bool flowMapActive = !setInteractionShader && !forwardTranslucent && !dualLayerActive
		&& !( gbufferOnly && ssrCensusView )
		&& R_FlowMapDrawActive( viewDef, din->surf );
	// ---- END WP-RR10 ----
	// ---- WP-RR11 (OA-06): per-surface world-splat eligibility (AABB-tightened SURF_FLAG_HAS_SPLATS) ----
	const bool drawWorldSplat = worldSplatActiveView && !forwardTranslucent && !setInteractionShader
		&& din->surf != NULL && din->surf->material != NULL
		&& din->surf->material->Coverage() != MC_TRANSLUCENT
		&& din->surf->space != NULL && !din->surf->space->isGuiSurface
		&& !din->surf->space->weaponDepthHack && din->surf->space->modelDepthHack == 0.0f
		&& ( ( din->surf->surfFlags & SURF_FLAG_HAS_SPLATS ) != 0 );
	// ---- END WP-RR11 ----

	// WP-RR7 (R-11): update RENDERPARM_SPECULARMODIFIER directly without per-draw save/restore ping-pong;
	// SetUniformValue skips dirtying when consecutive fast-path draws stay in the same specular lane.
	if( useFastPath )
	{
		if( R_IsFallbackSpecular( din->specularImage ) || r_skipSpecular.GetBool() || ( din->vLight && din->vLight->lightShader->IsAmbientLight() ) )
		{
			din->specularImage = globalImages->defaultRmaoImage;
			SetFragmentParm( RENDERPARM_SPECULARMODIFIER, vec4_zero.ToFloatPtr() );
		}
		else
		{
			SetFragmentParm( RENDERPARM_SPECULARMODIFIER, fastPathSpecMod.ToFloatPtr() );
		}
	}
	else
	{
		if( din->bumpImage == NULL )
		{
			if( !pprTransSurf && !dualLayerActive && !flowMapActive )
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
		if( diffuseIsBlack && specularIsBlack && !pprTransSurf && !dualLayerActive && !flowMapActive )
		{
			return;
		}

		const bool optGbuffer = gbufferOnly && r_stagePassOptimize.GetBool();

		// bump matrix
		SetVertexParm( RENDERPARM_BUMPMATRIX_S, din->bumpMatrix[0].ToFloatPtr() );
		SetVertexParm( RENDERPARM_BUMPMATRIX_T, din->bumpMatrix[1].ToFloatPtr() );

		if( !optGbuffer || dualLayerActive || flowMapActive || ( ssrRoughSurf && ssrCensusView ) || slotsBaseColorInGbuffer )	// WP-BC7-SLOTS: slotsBaseColorInGbuffer; WP-RR10: flowMapActive
		{
			// diffuse matrix
			SetVertexParm( RENDERPARM_DIFFUSEMATRIX_S, din->diffuseMatrix[0].ToFloatPtr() );
			SetVertexParm( RENDERPARM_DIFFUSEMATRIX_T, din->diffuseMatrix[1].ToFloatPtr() );
			// ---- WP-RETRO ( Wave 1A ) + WP-RR10: rpDiffuseModifier.w carries packed retro parms (>0), -retroEyeGlow (<0), or 0 ----
			idVec4 diffMod = din->diffuseColor;
			diffMod[3] = drawRetro ? RB_PackRetroParms( din->surf->material ) : ( drawRetroEye ? -din->surf->material->GetRetroEyeGlow() : 0.0f );
			SetFragmentParm( RENDERPARM_DIFFUSEMODIFIER, diffMod.ToFloatPtr() );
			// ---- END WP-RETRO ----
		}

		if( !optGbuffer || ssrRoughSurf || dualLayerActive || flowMapActive )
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

	// ---- TRACK K ( WP-K4 ) + WP-RR7 (R-11): update rpLocalLightOrigin in place across consecutive G-buffer draws
	// without per-draw save/restore ping-pong; AmbientPass(fillGbuffer=true) saves/restores once at pass boundaries. ----
	if( dualLayerActive && gbufferOnly )
	{
		renderProgManager.BindShader_GBufferDual( ssrRoughSurf );
		const bool pprOpaqueSurf = pprOpaqueView && din->surf != NULL && din->surf->material != NULL
									 && din->surf->material->TestMaterialFlag( MF_PPR )
									 && din->surf->material->Coverage() != MC_TRANSLUCENT
									 && din->surf->pprPanelId >= 1 && din->surf->pprPanelId <= PPR_MAX_PLANES
									 && din->surf->space != NULL && !din->surf->space->weaponDepthHack
									 && din->surf->space->modelDepthHack == 0.0f;
		const bool ssrGridSurf = din->surf->area != NULL && r_useLightGrid.GetBool();
		const idVec4 lane( ssrGridSurf ? 1.0f : 0.0f, 0.0f, 0.0f, pprOpaqueSurf ? 1.0f : 0.0f );
		renderProgManager.SetUniformValue( RENDERPARM_LOCALLIGHTORIGIN, lane.ToFloatPtr() );
	}
	else if( flowMapActive && gbufferOnly )
	{
		renderProgManager.BindShader_GBufferFlow();
		const bool depthEligible = din->surf != NULL && din->surf->space != NULL
								   && !din->surf->space->weaponDepthHack && din->surf->space->modelDepthHack == 0.0f;
		const bool pprOpaqueSurf = depthEligible && pprOpaqueView && din->surf->material != NULL
								   && din->surf->material->TestMaterialFlag( MF_PPR )
								   && din->surf->material->Coverage() != MC_TRANSLUCENT
								   && din->surf->pprPanelId >= 1 && din->surf->pprPanelId <= PPR_MAX_PLANES;
		const bool isRealSsrOrPpr = pprOpaqueSurf
									|| ( depthEligible && ssrView && din->surf->material != NULL
										 && ( din->surf->material->TestMaterialFlag( MF_SSR )
											  || ( din->surf->material->TestMaterialFlag( MF_PPR ) && din->surf->pprPanelId == 0xFF ) ) );
		const bool ssrGridSurf = din->surf->area != NULL && r_useLightGrid.GetBool();
		const float roughModeZ = isRealSsrOrPpr ? 0.0f : ( depthEligible ? -1.0f : -2.0f );
		const idVec4 lane( ssrGridSurf ? 1.0f : 0.0f, 0.0f, roughModeZ, pprOpaqueSurf ? 1.0f : 0.0f );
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
		// ---- WP-BC7-SLOTS ( Stage 2 ) + WP-RR1 ( T1.8 ) + WP-RR10 + WP-RR11: promote to _ext when material slots, PBR status, wounds, or world splats are active ----
		const bool drawPbrStatusGbuf = r_pbrStatusOverrides.GetBool() && din->surf != NULL && din->surf->space != NULL && din->surf->space->pbrStatusPacked != 0u;
		if( ( ( din->surf != NULL && din->surf->material != NULL && din->surf->material->HasMaterialSlots() ) || drawPbrStatusGbuf || drawWounded || drawWorldSplat ) && ssrSet != 1 )
		{
			ssrSet = 1;
		}
		// ---- END WP-BC7-SLOTS ----
		renderProgManager.BindShader_SsrGBuffer( din->surf->jointCache != 0, ssrSet, ssrCensusView );
		const bool depthEligible = din->surf != NULL && din->surf->space != NULL
								   && !din->surf->space->weaponDepthHack && din->surf->space->modelDepthHack == 0.0f;
		const bool pprOpaqueSurf = depthEligible && pprOpaqueView && din->surf->material != NULL
									 && din->surf->material->TestMaterialFlag( MF_PPR )
									 && din->surf->material->Coverage() != MC_TRANSLUCENT
									 && din->surf->pprPanelId >= 1 && din->surf->pprPanelId <= PPR_MAX_PLANES;
		const bool isRealSsrOrPpr = pprOpaqueSurf
									|| ( depthEligible && ssrView && din->surf->material != NULL
										 && ( din->surf->material->TestMaterialFlag( MF_SSR )
											  || ( din->surf->material->TestMaterialFlag( MF_PPR ) && din->surf->pprPanelId == 0xFF ) ) );
		idVec4 lane( 0.0f, 0.0f, 0.0f, pprOpaqueSurf ? 1.0f : 0.0f );
		if( ssrCensusView )
		{
			// z: the material is tagged in a view that traces, so the census rows write its roughness; every other material
			// keeps the plain program's 1 there ( Neon's review, 1 )
			const bool ssrGridSurf = din->surf->area != NULL && r_useLightGrid.GetBool();
			const bool ssrTagged = ssrView && ( din->surf->material->TestMaterialFlag( MF_SSR )
												|| ( din->surf->material->TestMaterialFlag( MF_PPR ) && din->surf->pprPanelId == 0xFF )
												|| drawWorldSplat );
			lane = idVec4( ssrGridSurf ? 1.0f : 0.0f, ( float )ssrPass->CensusSlot( din->surf->material ), ssrTagged ? 1.0f : 0.0f, pprOpaqueSurf ? 1.0f : 0.0f );
		}
		else
		{
			if( r_gbufferNormalFix.GetBool() )
			{
				const bool ssrGridSurf = din->surf->area != NULL && r_useLightGrid.GetBool();
				lane[0] = ssrGridSurf ? 1.0f : 0.0f;
			}
			if( ( drawWounded || drawWorldSplat ) && !isRealSsrOrPpr )
			{
				lane[2] = depthEligible ? -1.0f : -2.0f;
			}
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
	const bool forwardSurf = useIBL && ( hasLightList || pprTransSurf || ( listsActive && ( dualLayerActive || flowMapActive ) ) );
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
			// WP-RR1 (C-03): bits 15..16 carry CT_TWO_SIDED and isMirror for SV_IsFrontFace normal-axis orientation
			if( din->surf->material->GetCullType() == CT_TWO_SIDED )
			{
				packedFlags |= ( 1u << 15u );
			}
			if( viewDef->isMirror )
			{
				packedFlags |= ( 1u << 16u );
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
			// ---- WP-RR1 ( R-03 / RR-D1 ): bit 1024 evaluates SSR/RT taps & IBL specular in 1x physical HDR space ----
			if( r_ssrWeightFix.GetBool() )
			{
				ambientFlags |= 1024;
			}
			// ---- END WP-RR1 ----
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
			// ---- WP-RR1 ( R-03 / RR-D1 ): bit 1024 evaluates SSR/RT taps & IBL specular in 1x physical HDR space ----
			if( r_ssrWeightFix.GetBool() )
			{
				ambientFlags |= 1024;
			}
			// ---- END WP-RR1 ----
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
			else if( flowMapActive )
			{
				renderProgManager.BindShader_ForwardFlow( lightGridSurf );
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
									|| ( din->surf->material->TestMaterialFlag( MF_PPR ) && din->surf->pprPanelId == 0xFF )
									|| drawWorldSplat
									|| drawWounded );
	const bool pprOpaqueSurfTwin = ssrEligibleSurf && pprOpaqueView
								   && din->surf->material->TestMaterialFlag( MF_PPR )
								   && din->surf->pprPanelId >= 1 && din->surf->pprPanelId <= PPR_MAX_PLANES;
	const bool ssrTwin = ssrOpaqueSurf || pprOpaqueSurfTwin;
	// ---- TRACK K end ----
	// ---- WP-SLOT & WP-J16 ( Wave 4A ): per-draw _xslot / _xpom promotion & inline analytical caustics ----
	const int slotCvar = r_slotMode.GetInteger();
	const bool isAmbientLight = ( din->vLight != NULL && din->vLight->lightShader->IsAmbientLight() );
	const bool slotMatEligible = ( useIBL || setInteractionShader ) && slotCvar > 0 && !gbufferOnly && !forwardTranslucent
								 && !dualLayerActive && !flowMapActive && !pprTransSurf && !useFastPath && !isAmbientLight && !froxelFogTranslucent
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
	const bool sssMatEligible = ( useIBL || setInteractionShader ) && !gbufferOnly && !dualLayerActive && !flowMapActive && !pprTransSurf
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
	const bool drawPbrStatus = r_pbrStatusOverrides.GetBool() && din->surf != NULL && din->surf->space != NULL && din->surf->space->pbrStatusPacked != 0u;
	// ---- END WP-BC7-SLOTS ----
	int shadingBucket = -1;
	if( pprTransSurf )
	{
		// WP-PPR2: forward_translucent_ppr is already compiled with USE_SHADING_EXT=1 ( _xppr )
		shadingBucket = 1;
		shadingSetDraws[1]++;
	}
	else if( forwardSurf && ( dualLayerActive || flowMapActive ) )
	{
		// WP-DL0/1 + WP-RR10: forward_dual (_xdual) and forward_flow (_xflow) are already compiled with USE_SHADING_EXT=1 and inline USE_SSR=1
		shadingBucket = 1;
		shadingSetDraws[1]++;
	}
	else if( ( useIBL || setInteractionShader ) && ( shadingExtView || drawAniso || drawLamp || ssrTwin || drawRetro || drawRetroEye || drawWounded || ( slotVariant > 0 ) || drawCaustic || drawSss || drawMaterialSlots || drawPbrStatus || drawWorldSplat ) )	// TRACK K ( WP-K5 ): ssrTwin; WP-RETRO: drawRetro; WP-SLOT/WP-J16; WP-SSS; WP-BC7-SLOTS; WP-RR1: drawPbrStatus; WP-RR10: drawWounded, drawRetroEye; WP-RR11: drawWorldSplat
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
	if( ssrTwin && !dualLayerActive && !flowMapActive && !slotBound )
	{
		renderProgManager.BindShader_SsrTwin();
	}
	// ---- TRACK K end ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) + WP-RR7 (R-11): bind _xsss twin & push packed SSS metadata without per-draw save/restore ping-pong ----
	bool sssBound = false;
	if( drawSss && !dualLayerActive && !flowMapActive && !slotBound )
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
				idVec4 modLf = baseInteractionLfParms;
				modLf.y = ( float )sssMetaBits;
				float invShift = 1.0f;
				if( din->vLight != NULL && !din->vLight->parallel )
				{
					const int drawnRes = ( din->vLight->imageSize.x > 0 )
										 ? din->vLight->imageSize.x
										 : ( ( din->vLight->shadowLOD >= 0 && din->vLight->shadowLOD < MAX_SHADOWMAP_RESOLUTIONS ) ? shadowMapResolutions[din->vLight->shadowLOD] : 0 );
					invShift = R_LocalShadowInvDepthShift( drawnRes, R_LocalShadowTanHalfFov( din->vLight, viewDef ), din->vLight->shadowSoftHalvings );
				}
				modLf.z = invShift;
				SetFragmentParm( RENDERPARM_LIGHTFROXEL_PARMS, modLf.ToFloatPtr() );
				interactionLfParmsModified = true;
			}
		}
	}
	if( setInteractionShader && !useIBL && !( sssBound && isLegacySm ) && interactionLfParmsModified )
	{
		SetFragmentParm( RENDERPARM_LIGHTFROXEL_PARMS, baseInteractionLfParms.ToFloatPtr() );
		interactionLfParmsModified = false;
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
	else if( flowMapActive )
	{
		SetupFlowMapParms( din, gbufferOnly ? false : ssrTwin );
	}

	const bool optGbufferBind = gbufferOnly && r_stagePassOptimize.GetBool();

	// texture 0 will be the per-surface bump map
	GL_SelectTexture( INTERACTION_TEXUNIT_BUMP );
	din->bumpImage->Bind();

	// texture 1 is the per-surface specular map (unused in plain fillGbuffer)
	if( !optGbufferBind || ssrRoughSurf || dualLayerActive || flowMapActive )
	{
		GL_SelectTexture( INTERACTION_TEXUNIT_SPECULARMIX );
		din->specularImage->Bind();
	}

	// texture 2 is the per-surface diffuse map (unused unless ssrCensusView or dual-layer/flowmap in fillGbuffer)
	// WP-BC7-SLOTS: or a G-buffer roughness draw whose wear mask shifts the roughness it writes ( slotsBaseColorInGbuffer )
	const bool baseColorBound = ( !optGbufferBind || dualLayerActive || flowMapActive || ( ssrRoughSurf && ssrCensusView ) || slotsBaseColorInGbuffer );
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
		&& ( R_IsHardwareSrgbFormat( din->diffuseImage->GetOpts().format )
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
	const bool specValid = ( !optGbufferBind || ssrRoughSurf || dualLayerActive || flowMapActive ) && !r_skipSpecular.GetBool() && !R_IsFallbackSpecular( din->specularImage );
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
	uint32 newSw = ( curSw & ~( uint32 )( 128u | 0xFC00u ) ) | ( wantSlotInlineSsr ? 128u : 0u )
				   | ( activeDiffuseSlot << 10u ) | ( activeSpecGSlot << 12u ) | ( activeScalarMetal << 14u )
				   | ( drawWorldSplat ? 32768u : 0u );	// WP-BC7-SLOTS: bits 10..14; WP-RR11: bit 15 (32768u)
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

	// WP-RR11: Set 3 (gbuffer.ps.hlsl) has no RENDERPARM_SHADING; signal splat-active via rpSpecularMatrixT.z > 0.5
	if( gbufferOnly && !ssrRoughSurf && !dualLayerActive && !flowMapActive )
	{
		const float* curSpecT = renderProgManager.GetUniformValue( RENDERPARM_SPECULARMATRIX_T );
		const float wantSplatFlag = drawWorldSplat ? 1.0f : 0.0f;
		if( curSpecT[2] != wantSplatFlag )
		{
			const float modSpecT[4] = { curSpecT[0], curSpecT[1], wantSplatFlag, curSpecT[3] };
			SetVertexParm( RENDERPARM_SPECULARMATRIX_T, modSpecT );
		}
	}

	DrawElementsWithCounters( din->surf );
}

/*
=================
RB_SetupForFastPathInteractions

These are common for all fast path surfaces
=================
*/
void RB_SetupForFastPathInteractions( const idVec4& diffuseColor, const idVec4& specularColor )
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
	// ---- MS ( A2 ) + WP-RR7 (R-11): cache fast-path specular modifier; DrawSingleInteraction applies it lazily without ping-pong ----
	idVec4 specMod = specularColor;
	specMod[3] = 0.0f;
	backEnd.SetFastPathSpecMod( specMod );
	// ---- END MS ----
	SetFragmentParm( RENDERPARM_SLOT_PARMS, vec4_zero.ToFloatPtr() );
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
	const float lfParms[4] = { ( float )currentInteractionLightFroxelRow, 0.0f, 0.0f, r_shadowPcfEarlyOut.GetBool() ? 1.0f : 0.0f };
	baseInteractionLfParms.Set( lfParms[0], lfParms[1], lfParms[2], lfParms[3] );
	interactionLfParmsModified = false;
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
			&& !surfaceShader->HasRetroEyeGlow()
			&& !R_SurfaceIsWounded( walk )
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
		int effectiveSamples = idMath::ClampInt( 1, 64, r_shadowMapSamples.GetInteger() );
		if( ( vLight->noSpecular & viewLight_t::VLSF_FAST_PCF ) != 0 )
		{
			const int dynCap = r_dynamicShadowSamples.GetInteger();
			if( dynCap > 0 && dynCap < effectiveSamples )
			{
				effectiveSamples = dynCap;
			}
		}
		// WP-RR3 (T1.5): scale PCF tap count by picked resolution (preserving full taps on close-up softened lights)
		if( r_shadowLodTapScale.GetBool() && !vLight->parallel && vLight->shadowLOD >= 0 && vLight->shadowLOD < MAX_SHADOWMAP_RESOLUTIONS )
		{
			const int pickedRes = shadowMapResolutions[vLight->shadowLOD] << Min( ( int )vLight->shadowSoftHalvings, 4 );
			const int lodCap = ( pickedRes <= 128 ) ? 4 : ( ( pickedRes <= 256 ) ? 8 : effectiveSamples );
			if( lodCap < effectiveSamples )
			{
				effectiveSamples = lodCap;
			}
		}
		float shadowMapSamples = ( float )effectiveSamples;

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
			screenCorrectionParm[3] = vLight->parallel ? R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), vLight->shadowSoftHalvings ) : R_LocalShadowBiasScale();	// WP-RR3 / TRACK J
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
					shadowOffsets[ i ].Set( 0.0f, 0.0f, -1.0f, 0.0f );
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
			screenCorrectionParm[3] = vLight->parallel ? R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), vLight->shadowSoftHalvings ) : R_LocalShadowBiasScale();	// WP-RR3 / TRACK J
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
		// global PBR specular intensity scale (r_specularScale)
		idVec4 specularColor = lightColor * Max( 0.0f, r_specularScale.GetFloat() );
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
					static const float alwaysLitShadowMVP[16] =
					{
						0.0f, 0.0f, 0.0f,  0.0f,
						0.0f, 0.0f, 0.0f,  0.0f,
						0.0f, 0.0f, 0.0f, -1.0f,
						0.0f, 0.0f, 0.0f,  1.0f
					};
					if( vLight->parallel )
					{
						const int numCascades = ( viewDef->shadowSkipSet.valid ? viewDef->shadowSkipSet.shadowMapSplits : r_shadowMapSplits.GetInteger() ) + 1;
						for( int i = 0; i < numCascades; i++ )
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

							SetVertexParms( ( renderParm_t )( RENDERPARM_SHADOW_MATRIX_0_X + i * 4 ), shadowWindowMVP[0], 4 );
						}
					}
					else if( vLight->pointLight )
					{
						const int drawnRes = ( vLight->imageSize.x > 0 )
											 ? vLight->imageSize.x
											 : ( ( vLight->shadowLOD >= 0 && vLight->shadowLOD < MAX_SHADOWMAP_RESOLUTIONS ) ? shadowMapResolutions[vLight->shadowLOD] : 0 );
						const float tanHalfFov = R_LocalShadowTanHalfFov( vLight, viewDef );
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
							R_LocalShadowDepthShift( shadowWindowMVP[2], shadowWindowMVP[3], drawnRes, tanHalfFov, vLight->shadowSoftHalvings );

							SetVertexParms( ( renderParm_t )( RENDERPARM_SHADOW_MATRIX_0_X + i * 4 ), shadowWindowMVP[0], 4 );
						}
					}
					else
					{
						// spot light
						if( r_useShadowAtlas.GetBool() && !vLight->IsSidePlaced( 0 ) )
						{
							SetVertexParms( ( renderParm_t )( RENDERPARM_SHADOW_MATRIX_0_X ), alwaysLitShadowMVP, 4 );
						}
						else
						{
							const int drawnRes = ( vLight->imageSize.x > 0 )
												 ? vLight->imageSize.x
												 : ( ( vLight->shadowLOD >= 0 && vLight->shadowLOD < MAX_SHADOWMAP_RESOLUTIONS ) ? shadowMapResolutions[vLight->shadowLOD] : 0 );
							const float tanHalfFov = R_LocalShadowTanHalfFov( vLight, viewDef );

							idRenderMatrix modelToShadowMatrix;
							idRenderMatrix::Multiply( vLight->shadowV[0], modelMatrix, modelToShadowMatrix );

							idRenderMatrix shadowClipMVP;
							idRenderMatrix::Multiply( vLight->shadowP[0], modelToShadowMatrix, shadowClipMVP );
							R_LocalShadowDepthShift( shadowClipMVP[2], shadowClipMVP[3], drawnRes, tanHalfFov, vLight->shadowSoftHalvings );

							SetVertexParms( ( renderParm_t )( RENDERPARM_SHADOW_MATRIX_0_X ), shadowClipMVP[0], 4 );
						}
					}
				}
				// RB end
			}

			// WP-RR9 + OB-12 + A-P2-18 + R1-F1: set per-surface GPU wind sway parms (disabled on skinned & wounded surfaces to match unswayed depth prepass)
			const bool allowInterWind = !surf->jointCache && !R_SurfaceIsWounded( surf );
			RB_SetWindSwayParms( surf, allowInterWind ? surfaceShader : NULL );

			// check for the fast path ( MS A2: not for an anisotropic material, whose anisotropy the fast path cannot carry;
			// WP-RETRO ( Wave 1A ): nor for a retroreflective one in a retro view, whose packed parms it cannot carry either )
			if( surfaceShader->GetFastPathBumpImage() && !r_skipInteractionFastPath.GetBool() && surfaceShader->GetAnisotropy() == 0.0f
				&& !r_pbrDebug.GetBool()
				&& !( shadingRetroView && surfaceShader->TestMaterialFlag( MF_RETROREFLECTIVE ) && surfaceShader->GetRetroWeight() > 0.0f )
				&& !surfaceShader->HasRetroEyeGlow()
				&& !R_SurfaceIsWounded( surf )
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
	baseInteractionLfParms.Zero();
	interactionLfParmsModified = false;
	renderProgManager.Unbind();
	currentInteractionLightFroxelRow = 0;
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

bool R_ViewHasTranslucentInteractions( const viewDef_t* viewDef )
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

