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
#include "Passes/SsrRtPass.h"
#include "RenderBackend_local.h"

bool R_SurfaceUsesGlassPbr( const drawSurf_t* surf )
{
	return r_glassPbr.GetBool() && surf != NULL && surf->material != NULL && surf->material->IsGlassPbr()
		   && surf->space != NULL && !surf->space->isGuiSurface
		   && !surf->space->weaponDepthHack && surf->space->modelDepthHack == 0.0f;
}

bool RB_IsActiveRefractSurface( const viewDef_t* viewDef, const drawSurf_t* surf, const int stereoEye )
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

	const int capX1 = ( rb_refractCaptureRectValid && !rb_refractCaptureRect.IsEmpty() ) ? Max( vpX, ( int )rb_refractCaptureRect.x1 ) : vpX;
	const int capY1 = ( rb_refractCaptureRectValid && !rb_refractCaptureRect.IsEmpty() ) ? Max( vpY, ( int )rb_refractCaptureRect.y1 ) : vpY;
	const int capX2 = ( rb_refractCaptureRectValid && !rb_refractCaptureRect.IsEmpty() ) ? Min( vpX + vpW - 1, ( int )rb_refractCaptureRect.x2 ) : ( vpX + vpW - 1 );
	const int capY2 = ( rb_refractCaptureRectValid && !rb_refractCaptureRect.IsEmpty() ) ? Min( vpY + vpH - 1, ( int )rb_refractCaptureRect.y2 ) : ( vpY + vpH - 1 );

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
	const float obliqueX = ( fabsf( projX ) > 1e-6f ) ? ( viewDef->projectionMatrix[0 * 4 + 2] / projX ) : 0.0f;
	const float obliqueY = ( fabsf( projY ) > 1e-6f ) ? ( viewDef->projectionMatrix[1 * 4 + 2] / projY ) : 0.0f;
	const float projZOffset = viewDef->projectionMatrix[2 * 4 + 2]
							  - obliqueX * viewDef->projectionMatrix[2 * 4 + 0]
							  - obliqueY * viewDef->projectionMatrix[2 * 4 + 1];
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

	// Probe parallax uniforms (WOBBLESKY_X/Y/Z match forward.ps.hlsl: mins, maxs, center; X.w = depth march valid, Z.w = contactFloor)
	// WP-RR1 (R-16): decouple valid radiance/SH probes from depth-cube march eligibility, zeroing cleared idBounds (+/-1e30) when !canMarchDepth
	const bool hasValidRadianceProbe = !isCaptureView && (
		( viewDef->radianceImages[0] != NULL && viewDef->radianceImages[0] != globalImages->defaultUACRadianceCube ) ||
		( viewDef->radianceImages[1] != NULL && viewDef->radianceImages[1] != globalImages->defaultUACRadianceCube ) ||
		( viewDef->radianceImages[2] != NULL && viewDef->radianceImages[2] != globalImages->defaultUACRadianceCube ) );
	const bool canMarchDepth = hasValidRadianceProbe && !viewDef->probeBoundsRel.IsCleared();
	outProbesActive = hasValidRadianceProbe;
	const float probeContactFloor = idMath::ClampFloat( 0.0f, 1.0f, r_probeContactFloor.GetFloat() );
	const idVec4 probeMins = canMarchDepth
							 ? idVec4( viewDef->probeBoundsRel[0][0], viewDef->probeBoundsRel[0][1], viewDef->probeBoundsRel[0][2], 1.0f )
							 : idVec4( 0.0f, 0.0f, 0.0f, 0.0f );
	const idVec4 probeMaxs = canMarchDepth
							 ? idVec4( viewDef->probeBoundsRel[1][0], viewDef->probeBoundsRel[1][1], viewDef->probeBoundsRel[1][2], 0.0f )
							 : idVec4( 0.0f, 0.0f, 0.0f, 0.0f );
	const idVec3 center = canMarchDepth ? viewDef->probeBoundsRel.GetCenter() : vec3_origin;
	const idVec4 probeCenter( center.x, center.y, center.z, probeContactFloor );
	SetVertexParm( RENDERPARM_WOBBLESKY_X, probeMins.ToFloatPtr() );
	SetVertexParm( RENDERPARM_WOBBLESKY_Y, probeMaxs.ToFloatPtr() );
	SetVertexParm( RENDERPARM_WOBBLESKY_Z, probeCenter.ToFloatPtr() );
	if( canMarchDepth )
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
		const float shadowBias[4] = { R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), sunHalvings ), R_LocalShadowBiasScale(), sunRows, sunFade };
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

	// A-P4: pass frame index (0..63) in rpShadingTune.z for TAA-animated IGN jitter; WP-RR0 (T1.1): obliqueTerms in .xy.
	const idVec4 shadingTune( obliqueX, obliqueY, ( float )( tr.frameCount & 63 ), r_specularAA.GetBool() ? ( 0.15915494f * idMath::ClampFloat( 0.25f, 2.0f, r_specularAAStrength.GetFloat() ) ) : 0.0f );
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
							 | ( taaActiveForView ? ( 1u << 16u ) : 0u )
							 | ( ( !viewDef->isSubview && !viewDef->isObliqueProjection ) ? ( 1u << 17u ) : 0u );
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

bool RB_RefractSurfaceHasPostStages( const drawSurf_t* surf )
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

	const int capX1 = ( rb_refractCaptureRectValid && !rb_refractCaptureRect.IsEmpty() ) ? Max( vpX, ( int )rb_refractCaptureRect.x1 ) : vpX;
	const int capY1 = ( rb_refractCaptureRectValid && !rb_refractCaptureRect.IsEmpty() ) ? Max( vpY, ( int )rb_refractCaptureRect.y1 ) : vpY;
	const int capX2 = ( rb_refractCaptureRectValid && !rb_refractCaptureRect.IsEmpty() ) ? Min( vpX + vpW - 1, ( int )rb_refractCaptureRect.x2 ) : ( vpX + vpW - 1 );
	const int capY2 = ( rb_refractCaptureRectValid && !rb_refractCaptureRect.IsEmpty() ) ? Min( vpY + vpH - 1, ( int )rb_refractCaptureRect.y2 ) : ( vpY + vpH - 1 );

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
	const float obliqueX = ( fabsf( projX ) > 1e-6f ) ? ( viewDef->projectionMatrix[0 * 4 + 2] / projX ) : 0.0f;
	const float obliqueY = ( fabsf( projY ) > 1e-6f ) ? ( viewDef->projectionMatrix[1 * 4 + 2] / projY ) : 0.0f;
	const float projZOffset = viewDef->projectionMatrix[2 * 4 + 2]
							  - obliqueX * viewDef->projectionMatrix[2 * 4 + 0]
							  - obliqueY * viewDef->projectionMatrix[2 * 4 + 1];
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
	const idVec4 texGenOblique( obliqueX, obliqueY, 0.0f, 0.0f );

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

		// WP-RR10: Dual-Phase FLOWMAP & Sludge textures on units 5..7 (t5..t7 in BINDING_LAYOUT_REFRACT*)
		bool useFlowMap = r_flowMap.GetBool() && shader->HasFlowMap();
		bool useSludgeMap = useFlowMap && shader->HasSludgeMap();
		idImage* flowImg = useFlowMap ? shader->GetFlowMapImage() : NULL;
		idImage* flowNoiseImg = useFlowMap ? shader->GetFlowNoiseImage() : NULL;
		idImage* sludgeImg = useSludgeMap ? shader->GetSludgeMapImage() : NULL;
		if( flowImg != NULL && !flowImg->IsLoaded() && !flowImg->IsDefaulted() )
		{
			flowImg->ActuallyLoadImage( true, commandList );
			ResetGraphicsStateCache();
		}
		if( flowImg == NULL || flowImg->IsDefaulted() || flowImg->GetTextureHandle() == NULL )
		{
			useFlowMap = false;
			useSludgeMap = false;
			flowImg = globalImages->flatNormalMap;
		}
		if( flowNoiseImg != NULL && !flowNoiseImg->IsLoaded() && !flowNoiseImg->IsDefaulted() )
		{
			flowNoiseImg->ActuallyLoadImage( true, commandList );
			ResetGraphicsStateCache();
		}
		if( flowNoiseImg == NULL || flowNoiseImg->IsDefaulted() || flowNoiseImg->GetTextureHandle() == NULL )
		{
			flowNoiseImg = globalImages->blueNoiseImage256;
		}
		if( sludgeImg != NULL && !sludgeImg->IsLoaded() && !sludgeImg->IsDefaulted() )
		{
			sludgeImg->ActuallyLoadImage( true, commandList );
			ResetGraphicsStateCache();
		}
		if( !useSludgeMap || sludgeImg == NULL || sludgeImg->IsDefaulted() || sludgeImg->GetTextureHandle() == NULL )
		{
			useSludgeMap = false;
			sludgeImg = globalImages->blackImage;
		}

		const bool sludgeLinearBC7 = useSludgeMap && R_IsHardwareSrgbFormat( sludgeImg->GetOpts().format );
		const bool sludgeYCoCg = useSludgeMap && !sludgeLinearBC7 && ( sludgeImg->GetOpts().colorFormat == CFM_YCOCG_DXT5 );

		const bool hasFrost = ( refractFrostTex != NULL );
		const uint flagsMask = ( shader->IsRefractLiquid() ? 1u : 0u )
							   | ( hasFrost ? 2u : 0u )
							   | ( hasDstAlphaStage ? 4u : 0u )
							   | ( hasPremultGlassSsr ? 8u : 0u )
							   | ( debugMode << 4u )
							   | ( useFlowMap ? 128u : 0u )
							   | ( useSludgeMap ? 256u : 0u )
							   | ( sludgeLinearBC7 ? 512u : 0u )
							   | ( sludgeYCoCg ? 1024u : 0u );
		const idVec4 slotParms( ( float )flagsMask, projZOffset, frostMaxUV.x, frostMaxUV.y );
		SetFragmentParm( RENDERPARM_SLOT_PARMS, slotParms.ToFloatPtr() );
		if( useFlowMap )
		{
			SetFragmentParm( RENDERPARM_DIFFUSE_SLOT_PARMS, shader->GetFlowParams().ToFloatPtr() );
			SetFragmentParm( RENDERPARM_SPEC_G_PARMS, shader->GetSludgeParams().ToFloatPtr() );
		}

		GL_SelectTexture( 1 );
		bumpImg->Bind();
		GL_SelectTexture( 4 );
		( ( useMirror && mirrorImg != NULL ) ? mirrorImg : globalImages->blackImage )->Bind();
		GL_SelectTexture( 5 );
		flowImg->Bind();
		GL_SelectTexture( 6 );
		flowNoiseImg->Bind();
		GL_SelectTexture( 7 );
		sludgeImg->Bind();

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
		SetFragmentParm( RENDERPARM_TEXGEN_0_Q, texGenOblique.ToFloatPtr() );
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
	// cut and a map load break the link ( Neon's review, 2 ). WP-RR2: advance at most once per stereo frame pair.
	if( _viewDef->renderView.viewEyeBuffer != 1 || ssrLastMainTrFrame != tr.frameCount )
	{
		ssrFrameIndex++;
		ssrLastMainTrFrame = tr.frameCount;
	}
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
	const bool pprFallbackActive = pprOpaqueView && pprRaysView && ( pprFallbackWantPrevFrames > 0 );
	if( pprFallbackWantPrevFrames > 0 )
	{
		pprFallbackWantPrevFrames--;
	}
	const bool needSsrDepthPyramid = ( ssrView && ( !ssrRaysView || ssrPass->DumpArmed() ) ) || ( pprOpaqueView && !pprRaysView );
	pprWantPrevColor = pprOpaqueView && ( !pprRaysView || pprFallbackActive );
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
		const bool shouldClear = pprOpaqueView
								 ? ( ssrView ? !ssrPass->ResolvedIsZero() : ssrPass->ResolvedHasSsrPixels() )
								 : !( idleSkip && ssrPass->ResolvedIsZero() );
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
		// WP-RR2: the fill did not run — latch prev-color capture for upcoming frames, skip wasted black dispatch if prev color isn't ready yet
		pprFallbackWantPrevFrames = 2;
		const bool prevReady = pprPass != NULL
							   && pprPass->PrevColorValidFor( ssrFrameIndex, hiZDesc.width, hiZDesc.height )
							   && ssrPass->ColorValidFor( ssrFrameIndex, hiZDesc.width, hiZDesc.height )
							   && ssrPass->GetColor() != NULL;
		if( !prevReady )
		{
			if( !ssrTraced && !ssrPass->ResolvedIsZero() )
			{
				ssrPass->ClearResolved( commandList );
			}
			pprOpaqueRan = false;
		}
		else
		{
			if( !ssrTraced )
			{
				const bool needClear = ssrView ? !ssrPass->ResolvedIsZero() : ssrPass->ResolvedHasSsrPixels();
				if( needClear )
				{
					ssrPass->ClearResolved( commandList );
				}
			}
			bool depthReady = ssrView && !ssrRaysView;
			if( !depthReady )
			{
				depthReady = ssrPass->BuildDepth( commandList, hiZ, _viewDef->viewport, true, true, false, ssrFrameIndex, ssrWantColorChain );
			}
			pprOpaqueRan = depthReady ? PprTraceOpaque( _viewDef, false ) : false;
		}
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
	if( rb_refractCaptureRectValid && !rb_refractCaptureRect.IsEmpty() )
	{
		const nvrhi::TextureDesc& srcDesc = sourceTex->getDesc();
		if( copyTarget->GetWidth() <= ( int )srcDesc.width && copyTarget->GetHeight() <= ( int )srcDesc.height
				&& ( !R_ViewIsScaled( _viewDef ) || copyTarget != globalFramebuffers.postProcFBO ) )
		{
			const int rx0 = idMath::ClampInt( 0, copyTarget->GetWidth() - 1, ( int )rb_refractCaptureRect.x1 );
			const int ry0 = idMath::ClampInt( 0, copyTarget->GetHeight() - 1, ( int )rb_refractCaptureRect.y1 );
			const int rx1 = idMath::ClampInt( rx0 + 1, copyTarget->GetWidth(), ( int )rb_refractCaptureRect.x2 + 1 );
			const int ry1 = idMath::ClampInt( ry0 + 1, copyTarget->GetHeight(), ( int )rb_refractCaptureRect.y2 + 1 );
			const float invSrcW = 1.0f / ( float )Max( 1u, srcDesc.width );
			const float invSrcH = 1.0f / ( float )Max( 1u, srcDesc.height );
			blitParms.targetViewport = nvrhi::Viewport( ( float )rx0, ( float )rx1, ( float )ry0, ( float )ry1, 0.0f, 1.0f );
			blitParms.sourceBox = idVec4( ( float )rx0 * invSrcW, ( float )ry0 * invSrcH, ( float )( rx1 - rx0 ) * invSrcW, ( float )( ry1 - ry0 ) * invSrcH );
		}
		else
		{
			rb_refractCaptureRectValid = false;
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

