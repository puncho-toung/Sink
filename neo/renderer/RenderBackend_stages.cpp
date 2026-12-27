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

#include "VolumetricFog.h"
#include "Passes/PprPass.h"
#include "RenderBackend_local.h"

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
		const uint64 cinStartUs = Sys_Microseconds();
		cin = texture->cinematic->ImageForTime( viewDef->renderView.time[0] + idMath::Ftoi( 1000.0f * viewDef->renderView.shaderParms[11] ), commandList );
		const uint64 cinEndUs = Sys_Microseconds();
		if( cinEndUs > cinStartUs )
		{
			R_NoteCinematicUs( cinEndUs - cinStartUs );
		}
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

/*
================
idRenderBackend::PrepareStageTexturing
================
*/
void idRenderBackend::PrepareStageTexturing( const shaderStage_t* pStage, const drawSurf_t* surf, int fogKind, uint32 extraStageFlags, bool softActive, int softBlendRule, int softDebugMode )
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
		// WP-EMISSIVE (SFX-D2 / F2 P1-2): set ONLY .x = 1.0f so TG_SCREEN never pollutes .y (fogKind), .z (glowSlot), or .w (stageFlags)
		useTexGenParm[0] = 1.0f;
		useTexGenParm[1] = 0.0f;
		useTexGenParm[2] = 0.0f;
		useTexGenParm[3] = 0.0f;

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
	else if( pStage->texture.texgen == TG_EXPLICIT )
	{
		// ---- WP-SFX1 + WP-SFX2 + WP-EMISSIVE (F2 P1-2, F2 P1-4): centralized Set 4 upload ----
		// Animates alpha-tested MC_PERFORATED sprite sheets in prepass/shadows/reflections too,
		// and packs rpTexGen0S (grid/inset), rpTexGen0T (soft xyz + uniformFrame w), and rpTexGen0Enabled.w (flags 0..4) cleanly.
		spriteSheetDrawParms_t ssParms;
		const bool ssActive = R_ResolveSpriteSheetDraw( surf, surf->material, pStage, surf->shaderRegisters, viewDef, GetImageAt( 0 ), ssParms );
		uint32 stageFlags = ( ssActive ? ssParms.stageFlags : 0u ) | extraStageFlags;
		if( stageFlags != 0u && !ssActive )
		{
			const idImage* img0 = GetImageAt( 0 );
			if( img0 != NULL && R_IsHardwareSrgbFormat( img0->GetOpts().format ) )
			{
				stageFlags |= STAGE_FLAG_TEX_LINEAR;
			}
		}
		if( ssActive )
		{
			const idVec4 ssGridParms( ( float )ssParms.cols, ( float )ssParms.rows, ( float )ssParms.frameCount, ( ssParms.playMode == SPRITE_PLAY_LOOP ) ? 1.0f : 0.0f );
			SetVertexParm( RENDERPARM_TEXGEN_0_S, ssGridParms.ToFloatPtr() );
		}
		if( softActive )
		{
			SetSoftParticleStageParms( surf->material, softBlendRule, softDebugMode, ssActive ? ssParms.uniformFrame : 0.0f );
		}
		else if( ssActive )
		{
			const idVec4 ssFrameParms( 0.0f, 0.0f, 0.0f, ssParms.uniformFrame );
			SetVertexParm( RENDERPARM_TEXGEN_0_T, ssFrameParms.ToFloatPtr() );
		}
		useTexGenParm[3] = ( float )stageFlags;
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

	if( pStage->texture.texgen == TG_EXPLICIT && surf != NULL
			&& ( surf->particleStripFrames > 1 || ( surf->material != NULL && surf->material->GetSpriteSheetSpec() != NULL ) ) )
	{
		SetVertexParm( RENDERPARM_TEXGEN_0_ENABLED, vec4_zero.ToFloatPtr() );
	}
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
int FroxelFogBlendKind( const uint64 stateBits )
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

// WP-SFX2 (SFX-D6/D8): per-stage soft-particle parms live in rpTexGen0T.xyz (invDistance, blendRule, debugMode)
// with WP-SFX1's static uniformSpriteFrame preserved in rpTexGen0T.w, leaving rpAlphaTest free for USE_EMISSIVE.
void idRenderBackend::SetSoftParticleStageParms( const idMaterial* shader, int blendRule, int debugMode, float uniformSpriteFrame )
{
	const float matDist = shader->GetSoftParticleDistance();
	const float dist = ( matDist > 0.0f ) ? Max( matDist, 1.0f ) : viewDef->softParticlesDistance;
	const idVec4 stageParms( 1.0f / dist, ( float )blendRule, ( float )debugMode, uniformSpriteFrame );
	renderProgManager.SetRenderParm( RENDERPARM_TEXGEN_0_T, stageParms.ToFloatPtr() );
}

// ---- WP-E1 ( Wave 2C ) + WP-EMISSIVE ( SFX-D2 ) + WP-SFX1 / WP-SFX3: shared emissive scale, sprite-sheet resolver & linear stage color ----
bool R_ViewIsIrradianceBake( const viewDef_t* viewDef )
{
	for( const viewDef_t* v = viewDef; v != NULL; v = v->superView )
	{
		if( ( v->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
		{
			return true;
		}
	}
	return false;
}

float R_SurfaceEmissiveBoost( const drawSurf_t* surf, const idMaterial* shader, bool isBake )
{
	if( isBake || surf == NULL || shader == NULL )
	{
		return 1.0f;
	}
	if( ( surf->surfFlags & SURF_FLAG_PROJECTILE ) != 0 )
	{
		return Max( 0.0f, r_projectileEmissiveScale.GetFloat() );
	}
	if( ( surf->surfFlags & SURF_FLAG_PARTICLE_QUAD ) != 0 && !shader->IsFxSpriteLaneA() )
	{
		return Max( 0.0f, r_particleEmissiveScale.GetFloat() );
	}
	return 1.0f;
}

float R_ComputeEmissiveStageScale( const idMaterial* shader, const float* regs, const viewEntity_t* space, const viewDef_t* viewDef, const drawSurf_t* surf )
{
	const float baseScale = space->isBeamOrMd3
		? regs[ shader->GetEmissiveBaseReg() ]
		: regs[ shader->GetEmissiveScaleReg() ];
	const bool isBake = R_ViewIsIrradianceBake( viewDef );
	const float bakeFactor = isBake
		? ( ( space->isBeamOrMd3 ? 1.0f : regs[ shader->GetEmissiveBakeReg() ] ) * r_bakeEmissiveScale.GetFloat() )
		: 1.0f;
	const float surfBoost = R_SurfaceEmissiveBoost( surf, shader, isBake );
	return Max( 0.0f, baseScale * r_emissiveScale.GetFloat() * bakeFactor * surfBoost );
}

bool R_ResolveSpriteSheetDraw( const drawSurf_t* surf, const idMaterial* shader, const shaderStage_t* pStage, const float* regs, const viewDef_t* viewDef, const idImage* boundImage, spriteSheetDrawParms_t& out )
{
	if( surf == NULL || shader == NULL || pStage == NULL || surf->jointCache != 0
			|| pStage->texture.texgen != TG_EXPLICIT || pStage->texture.cinematic != NULL )
	{
		return false;
	}

	const spriteSheetSpec_t* spec = shader->GetSpriteSheetSpec();
	const bool hasStrip = ( surf->particleStripFrames > 1 );
	if( spec == NULL && !hasStrip )
	{
		return false;
	}

	memset( &out, 0, sizeof( out ) );

	if( spec != NULL )
	{
		out.cols = Max<uint16>( 1, spec->cols );
		out.rows = Max<uint16>( 1, spec->rows );
		out.frameCount = ( uint16 )idMath::ClampInt( 1, ( int )out.cols * ( int )out.rows, ( int )spec->frameCount );
		out.crossFade = ( spec->crossFade != 0 );
		out.playMode = spec->playMode;
	}
	else
	{
		out.cols = surf->particleStripFrames;
		out.rows = 1;
		out.frameCount = surf->particleStripFrames;
		out.crossFade = true;
		out.playMode = SPRITE_PLAY_ONCE;
	}

	out.active = true;
	out.perVertexColor2 = ( ( surf->surfFlags & SURF_FLAG_PARTICLE_QUAD ) != 0 );

	if( !out.perVertexColor2 && spec != NULL )
	{
		const int N = Max( 1, ( int )out.frameCount );
		const float timeSec = ( regs != NULL ) ? regs[EXP_REG_TIME] : ( ( viewDef != NULL ) ? ( ( float )viewDef->renderView.time[0] * 0.001f ) : 0.0f );
		float cf = 0.0f;
		if( spec->playMode == SPRITE_PLAY_SCRUB )
		{
			const int parmIdx = idMath::ClampInt( 0, MAX_ENTITY_SHADER_PARMS - 1, ( int )spec->scrubParm );
			const float scrub = ( regs != NULL ) ? regs[EXP_REG_PARM0 + parmIdx] : 0.0f;
			cf = idMath::ClampFloat( 0.0f, ( float )( N - 1 ), idMath::ClampFloat( 0.0f, 0.99999f, scrub + spec->phase ) * ( float )N );
		}
		else if( spec->playMode == SPRITE_PLAY_PINGPONG )
		{
			const float period = ( float )Max( N - 1, 1 );
			const float rawF = Max( timeSec * idMath::Fabs( spec->fps ) + spec->phase, 0.0f );
			const float cycle = fmodf( rawF, 2.0f * period );
			cf = ( cycle <= period ) ? cycle : ( 2.0f * period - cycle );
		}
		else if( spec->playMode == SPRITE_PLAY_ONCE )
		{
			cf = idMath::ClampFloat( 0.0f, ( float )( N - 1 ), timeSec * Max( spec->fps, 0.0f ) + spec->phase );
		}
		else // SPRITE_PLAY_LOOP
		{
			const float rawF = timeSec * spec->fps + spec->phase;
			const float modF = fmodf( rawF, ( float )N );
			cf = ( modF < 0.0f ) ? ( modF + ( float )N ) : modF;
		}
		out.uniformFrame = cf;
	}

	const idImage* img = ( boundImage != NULL ) ? boundImage : pStage->texture.image;
	int texW = 1;
	int texH = 1;
	bool isLinearTex = false;
	if( img != NULL )
	{
		texW = Max( 1, img->GetUploadWidth() );
		texH = Max( 1, img->GetUploadHeight() );
		isLinearTex = R_IsHardwareSrgbFormat( img->GetOpts().format );
	}
	out.insetBaseU = 0.5f / ( float )texW;
	out.insetBaseV = 0.5f / ( float )texH;
	out.isLinearTexture = isLinearTex;

	out.stageFlags = STAGE_FLAG_SPRITESHEET
					 | ( out.perVertexColor2 ? STAGE_FLAG_SPRITE_PER_VERT : 0u )
					 | ( out.crossFade ? STAGE_FLAG_SPRITE_CROSSFADE : 0u )
					 | ( isLinearTex ? STAGE_FLAG_TEX_LINEAR : 0u );
	return true;
}

float R_SrgbToLinearFloat( float c )
{
	c = idMath::ClampFloat( 0.0f, 1.0f, c );
	return ( c <= 0.04045f ) ? ( c / 12.92f ) : idMath::Pow( ( c + 0.055f ) / 1.055f, 2.4f );
}

bool R_StageEligibleForLinearColor( const idMaterial* shader, const shaderStage_t* pStage, const float* regs, uint64 stageGLState, const drawSurf_t* surf )
{
	if( shader == NULL || pStage == NULL || regs == NULL )
	{
		return false;
	}
	if( pStage->texture.texgen != TG_EXPLICIT || pStage->texture.cinematic != NULL )
	{
		return false;
	}
	if( shader->IsFxSpriteLaneA() )
	{
		return true;
	}
	// Explicit emissive stages (including unlit blend blend sprites) always evaluate in linear HDR color
	if( pStage->isEmissive != 0 && shader->IsEmissive() )
	{
		return true;
	}
	const bool hdrAdditive =
		( ( stageGLState & GLS_DSTBLEND_BITS ) == GLS_DSTBLEND_ONE ) &&
		( ( stageGLState & GLS_BLENDOP_BITS ) == GLS_BLENDOP_ADD );
	if( !hdrAdditive )
	{
		return false;
	}
	const float rawMaxRgb = Max( regs[pStage->color.registers[0]],
								 Max( regs[pStage->color.registers[1]], regs[pStage->color.registers[2]] ) );
	return pStage->glowMark == GLOW_MARK_SELFLIT ||
		   pStage->glowMark == GLOW_MARK_UNLIT_ADD ||
		   pStage->glowMark == GLOW_MARK_KEY ||
		   R_IsProjectileAdditiveEmittingStage( surf, shader, pStage, stageGLState ) ||
		   rawMaxRgb > 1.0f;
}

bool R_EvalLinearStageColor( const idMaterial* shader, const shaderStage_t* pStage, const float* regs, const viewDef_t* viewDef, bool isBake, idVec4& outLinearColor, const drawSurf_t* surf )
{
	const float rgbMax = 16.0f;
	for( int c = 0; c < 3; c++ )
	{
		float v = idMath::ClampFloat( 0.0f, rgbMax, regs[pStage->color.registers[c]] );
		if( !pStage->colorUsesEntityParms )
		{
			v = ( v <= 1.0f ) ? R_SrgbToLinearFloat( v ) : v;
		}
		outLinearColor[c] = v;
	}
	outLinearColor[3] = idMath::ClampFloat( 0.0f, 1.0f, regs[pStage->color.registers[3]] );

	const uint64 projStageBits = ( surf != NULL )
		? ( ( ( surf->extraGLState & GLS_OVERRIDE ) != 0 ) ? surf->extraGLState : ( surf->extraGLState | pStage->drawStateBits ) )
		: pStage->drawStateBits;
	const bool isUntaggedOrProjAdd = R_IsUntaggedEmittingStage( shader, pStage )
		|| ( shader != NULL && !shader->IsEmissive() && !shader->IsFxSpriteLaneA()
			 && R_IsProjectileAdditiveEmittingStage( surf, shader, pStage, projStageBits ) );
	if( isUntaggedOrProjAdd )
	{
		const float lightScale = isBake ? LIGHTGRID_BAKE_LIGHT_SCALE : R_LightScaleForView( viewDef );
		const float surfaceUnit = 0.5f * lightScale;
		const float bakeFactor = isBake ? r_bakeEmissiveScale.GetFloat() : 1.0f;
		const float surfBoost = R_SurfaceEmissiveBoost( surf, shader, isBake );
		const float selfLitScale = Max( 0.0f, surfaceUnit * r_emissiveScale.GetFloat() * bakeFactor * surfBoost );
		if( selfLitScale <= 0.0f )
		{
			return false;
		}
		outLinearColor[0] *= selfLitScale;
		outLinearColor[1] *= selfLitScale;
		outLinearColor[2] *= selfLitScale;
	}
	return true;
}

static bool R_ProgramIsNonSrgbTextureColor( int prog, int layout )
{
	if( prog == BUILTIN_TEXTURE_VERTEXCOLOR_SRGB || prog == BUILTIN_TEXTURED )
	{
		return false;
	}
	switch( layout )
	{
		case BINDING_LAYOUT_TEXTURE:
		case BINDING_LAYOUT_TEXTURE_SKINNED:
		case BINDING_LAYOUT_TEXTURE_FOG:
		case BINDING_LAYOUT_TEXTURE_SKINNED_FOG:
		case BINDING_LAYOUT_TEXTURE_SOFT:
		case BINDING_LAYOUT_TEXTURE_SOFT_FOG:
		case BINDING_LAYOUT_TEXTURE_EMISSIVE:
		case BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG:
		case BINDING_LAYOUT_TEXTURE_EMISSIVE_SKINNED:
		case BINDING_LAYOUT_TEXTURE_EMISSIVE_SKINNED_FOG:
		case BINDING_LAYOUT_TEXTURE_EMISSIVE_SOFT:
		case BINDING_LAYOUT_TEXTURE_EMISSIVE_SOFT_FOG:
		case BINDING_LAYOUT_TEXTURE_WINDSWAY:
		case BINDING_LAYOUT_TEXTURE_WINDSWAY_FOG:
		case BINDING_LAYOUT_TEXTURE_WOUND:
		case BINDING_LAYOUT_TEXTURE_WOUND_SKINNED:
		case BINDING_LAYOUT_TEXTURE_WOUND_FOG:
		case BINDING_LAYOUT_TEXTURE_WOUND_SKINNED_FOG:
		case BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE:
		case BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_FOG:
		case BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED:
		case BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED_FOG:
			return true;
		default:
			return false;
	}
}
// ---- END WP-E1 / WP-EMISSIVE ----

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
idRenderBackend::DrawFxVolumePass

WP-SPRITE-FX (Stage 4): renders placeable 3D FX volumes (Bottom <-> Middle Sprite Sheet <-> Top)
docked right after Render_ShaderPassesPost and before DBG_RenderDebugTools / R_HDRShotCopy / TAA.
=====================
*/
void idRenderBackend::DrawFxVolumePass( const viewDef_t* _viewDef, bool hiZBuiltThisView, bool fxSoftDepthValid )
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
	if( ( hiZBuiltThisView || fxSoftDepthValid ) && globalImages->hierarchicalZbufferImage != NULL && globalImages->hierarchicalZbufferImage->IsLoaded() )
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
	bool linearStageColorDirty = false;		// WP-EMISSIVE (SFX-D2): tracks whether rpTexGen0Enabled.w was set to STAGE_FLAG_LINEAR_COLOR
	// WP-SFX5 (REF-2 / R2 P1-8): SMP-safe backend glow FBO bind counter + per-view peak tracker
	static thread_local int s_lastGlowBindFrame = -1;
	static thread_local const viewDef_t* s_lastGlowBindView = NULL;
	static thread_local int s_curViewGlowFboBinds = 0;
	auto noteGlowFboBind = [&]()
	{
		if( s_lastGlowBindFrame != tr.frameCount || s_lastGlowBindView != viewDef )
		{
			s_lastGlowBindFrame = tr.frameCount;
			s_lastGlowBindView = viewDef;
			s_curViewGlowFboBinds = 0;
		}
		pc.c_glowFboBinds++;
		s_curViewGlowFboBinds++;
		pc.c_maxViewGlowFboBinds = Max( pc.c_maxViewGlowFboBinds, s_curViewGlowFboBinds );
	};
	// WP-SFX5 (SFX-D11 / P1-9 / F2 P1-13): hybrid unbind of _msaaGlow / _hdrGlow ONLY before heavy/non-glow paths
	auto unbindGlowForHeavyNonGlow = [&]()
	{
		if( glowFramebufferBound )
		{
			Framebuffer* sceneFB = ( msaaActive && globalFramebuffers.msaaFBO != NULL )
								   ? globalFramebuffers.msaaFBO
								   : globalFramebuffers.hdrFBO;
			if( sceneFB != NULL )
			{
				sceneFB->Bind();
				noteGlowFboBind();
			}
			glowFramebufferBound = false;
		}
	};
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
						// WP-SFX5 (SFX-D11 / Site 1): unbind _msaaGlow/_hdrGlow BEFORE GLASS_DIRT_FILTER & DrawGlassPbrSurface
						unbindGlowForHeavyNonGlow();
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
				// WP-SFX5 (SFX-D11 / Site 2): unbind _msaaGlow/_hdrGlow before all custom/post/heatHaze newStage draws
				unbindGlowForHeavyNonGlow();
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
						unbindGlowForHeavyNonGlow();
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

			// ---- WP-E1 ( Wave 2C ) + WP-EMISSIVE ( SFX-D4 ): emissive stage scale & zero-skip (skinned + wounded-skinned enabled, windSway gated) ----
			const bool emissiveCandidate = ( pStage->isEmissive != 0 && shader->IsEmissive() && pStage->texture.texgen == TG_EXPLICIT
											 && !surf->space->isGuiSurface && !shader->HasGui() && !pStage->texture.cinematic );
			float emissiveScale = 0.0f;
			if( emissiveCandidate )
			{
				if( ( surf->surfFlags & SURF_FLAG_SKIP_EMISSIVE_BAKE ) != 0 )
				{
					continue;
				}
				emissiveScale = R_ComputeEmissiveStageScale( shader, regs, surf->space, viewDef, surf );
				if( emissiveScale <= 0.0f )
				{
					continue;
				}
			}
			const bool emissiveStage = ( emissiveCandidate && !shader->HasWindSway() );
			// ---- END WP-E1 / WP-EMISSIVE ----

			// ---- WP-EMISSIVE (SFX-D2): pre-evaluate eligible physical linear stage color & honor untagged GLOW_MARK_SELFLIT zero-skip ----
			const bool linearColorCandidate =
				!viewDef->is2Dgui && !surf->space->isGuiSurface && !viewDef->targetRender &&
				R_StageEligibleForLinearColor( shader, pStage, regs, stageGLState, surf );
			idVec4 linearStageColor;
			if( linearColorCandidate )
			{
				if( !R_EvalLinearStageColor( shader, pStage, regs, viewDef, R_ViewIsIrradianceBake( viewDef ), linearStageColor, surf ) )
				{
					continue;
				}
				// R1 P2-4: windSway emissives do not bind USE_EMISSIVE, so fold emissiveScale into linearStageColor
				if( emissiveCandidate && !emissiveStage )
				{
					linearStageColor.x *= emissiveScale;
					linearStageColor.y *= emissiveScale;
					linearStageColor.z *= emissiveScale;
				}
			}
			// ---- END WP-EMISSIVE ----

			stageVertexColor_t svc = pStage->vertexColor;

			renderLog.OpenBlock( "Standard Shader Stage", colorGreen );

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

			// ---- TRACK T ( WP-T1 ) + WP-SFX2 ----
			bool softDebugActive = false;		// set by a debug-mode bind below; it keeps the glow twin and its mask out
			bool stageSoftActive = false;
			int stageSoftRule = 0;
			int stageSoftDebug = 0;
			// ---- END TRACK T / WP-SFX2 ----
			const bool woundedSurf = R_SurfaceIsWounded( surf );
			const bool woundedStage = woundedSurf && !surf->space->isGuiSurface && !pStage->texture.cinematic && pStage->texture.texgen == TG_EXPLICIT;
			idImage* emissiveMaskImg = NULL;
			bool stageEmissiveBound = false;
			if( emissiveStage )
			{
				// ---- WP-E1 ( Wave 2C ) + WP-EMISSIVE + WP-SFX2: emissive + soft-particle unified path ----
				bool emissiveSoftDebugBound = false;
				bool emissiveSoftStage = false;
				if( !woundedStage && !surf->jointCache && surf->softParticle != 0 && viewDef->softParticles )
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
					if( softDebug == 2 && softParticleDepthValid && pStage->texture.texgen == TG_EXPLICIT )
					{
						renderProgManager.BindShader_TextureVertexColorSoft();
						stageSoftActive = true;
						stageSoftRule = Max( softRule, 0 );
						stageSoftDebug = softStage ? 2 : 3;
						stageGLState = ( stageGLState & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_BLENDOP_BITS | GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK | GLS_ALPHAMASK ) ) | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO;
						softDebugActive = true;
						emissiveSoftDebugBound = true;
					}
					else if( softStage && softDebug == 1 )
					{
						renderProgManager.BindShader_TextureVertexColorSoft();
						stageSoftActive = true;
						stageSoftRule = softRule;
						stageSoftDebug = 1;
						stageGLState = ( stageGLState & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_BLENDOP_BITS | GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK | GLS_ALPHAMASK ) ) | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO;
						softDebugActive = true;
						emissiveSoftDebugBound = true;
					}
					else if( softStage )
					{
						emissiveSoftStage = true;
						stageSoftActive = true;
						stageSoftRule = softRule;
						stageSoftDebug = 0;
					}
				}
				if( !emissiveSoftDebugBound )
				{
					if( woundedStage )
					{
						renderProgManager.BindShader_TextureVertexColorWoundEmissive( surf->jointCache != 0, fogKind >= 0 );
					}
					else if( surf->jointCache )
					{
						if( fogKind >= 0 )
						{
							renderProgManager.BindShader_TextureVertexColorEmissiveSkinnedFog();
						}
						else
						{
							renderProgManager.BindShader_TextureVertexColorEmissiveSkinned();
						}
					}
					else if( emissiveSoftStage )
					{
						if( fogKind >= 0 )
						{
							renderProgManager.BindShader_TextureVertexColorEmissiveSoftFog();
						}
						else
						{
							renderProgManager.BindShader_TextureVertexColorEmissiveSoft();
						}
					}
					else if( fogKind >= 0 )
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
						// WP-EMISSIVE (§2.5): texture upload ends the active NVRHI render pass
						ResetGraphicsStateCache();
					}
					float maskStrength = 0.0f;
					int maskMode = shader->ResolveEmissiveMask( &emissiveMaskImg, maskStrength );
					if( emissiveMaskImg == NULL || emissiveMaskImg->IsDefaulted() || emissiveMaskImg->GetTextureHandle() == NULL )
					{
						emissiveMaskImg = globalImages->whiteImage;
						if( !emissiveMaskImg->IsLoaded() )
						{
							emissiveMaskImg->ActuallyLoadImage( true, commandList );
							ResetGraphicsStateCache();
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
						// WP-SFX5 (SFX-D11 / Site 4): unbind _msaaGlow/_hdrGlow before SWF 3D GUI shader
						unbindGlowForHeavyNonGlow();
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
				// WP-SFX5 (SFX-D11 / Site 3): unbind _msaaGlow/_hdrGlow before screen-texgen draws
				unbindGlowForHeavyNonGlow();
				renderProgManager.BindShader_TextureTexGenVertexColor( portalSkyStage, fogKind >= 0 );
			}
			else if( pStage->texture.cinematic )
			{
				renderProgManager.BindShader_Bink();
			}
			else if( woundedStage && !surf->softParticle )
			{
				// P1-WOUND-SHADING + A-P2-15: clip additive/blend stages on wounded models while preserving
				// froxel fog, soft-particle fade (for surf->softParticle != 0), and GlowTwin() bloom mask.
				renderProgManager.BindShader_TextureVertexColorWound( surf->jointCache != 0, false, fogKind >= 0 );
				if( pStage->hasAlphaTest )
				{
					const idVec4 alphaParms( regs[ pStage->alphaTestRegister ], 0.0f, 0.0f, 0.0f );
					renderProgManager.SetRenderParm( RENDERPARM_ALPHA_TEST, alphaParms.ToFloatPtr() );
					alphaTestExtParmsDirty = true;
				}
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
							stageSoftActive = true;
							stageSoftRule = Max( softRule, 0 );
							stageSoftDebug = softStage ? 2 : 3;
							stageGLState = ( stageGLState & ~( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_BLENDOP_BITS | GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK | GLS_ALPHAMASK ) ) | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO;
							softDebugActive = true;
						}
						else if( softStage && softDebug == 1 )
						{
							renderProgManager.BindShader_TextureVertexColorSoft();
							stageSoftActive = true;
							stageSoftRule = softRule;
							stageSoftDebug = 1;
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
							stageSoftActive = true;
							stageSoftRule = softRule;
							stageSoftDebug = 0;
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
					if( !woundedSurf && !surf->space->isGuiSurface && r_windSway.GetBool() && shader->HasWindSway() )
					{
						// P1-WINDSWAY + A-P2-16 + A-P2-18 + R1-F1: preserve wind sway with froxel fog, GlowTwin() bloom mask,
						// and per-surface world-space baseZ anchoring.
						RB_SetWindSwayParms( surf, shader );
						if( fogKind >= 0 )
						{
							renderProgManager.BindShader_TextureVertexColorWindSwayFog();
						}
						else
						{
							renderProgManager.BindShader_TextureVertexColorWindSway();
						}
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
			}

			// WP-EMISSIVE (P1-3): bind variable stage image & fractal slot-0 BEFORE GlowStagePasses so all 3
			// cinematic branches in BindVariableStageImage select their base shader first and upgrade cleanly to GlowTwin().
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

			// ---- WP-J21 + WP-SFX5 (SFX-D11 / Site 3 & Carbon P1-2): exclude heavy cube/sky/screen texgens
			// from entering the glow branch and unbind _msaaGlow/_hdrGlow before them or non-glow BUILTIN_BINK ----
			const bool heavyTexGen = ( pStage->texture.texgen == TG_REFLECT_CUBE || pStage->texture.texgen == TG_REFLECT_CUBE2
									|| pStage->texture.texgen == TG_SKYBOX_CUBE || pStage->texture.texgen == TG_WOBBLESKY_CUBE
									|| pStage->texture.texgen == TG_SCREEN || pStage->texture.texgen == TG_SCREEN2 );
			if( !softDebugActive && !heavyTexGen && glowGateView && GlowStagePasses( shader, pStage, surf, stageGLState )
					&& idRenderProgManager::GlowTwin( renderProgManager.CurrentProgram() ) >= 0 )
			{
				glowMaskWritten = true;
				// WP-EMISSIVE (P1-4): separate MSAA vs single-sampled glow mask clear tracking
				if( msaaActive && globalFramebuffers.msaaGlowMask != NULL )
				{
					if( !msaaGlowMaskCleared )
					{
						msaaGlowMaskCleared = true;
						// TRACK J ( WP-J17 ): the multisampled mask, resolved into _glowMask with the colour ( MsaaResolveColor )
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
					noteGlowFboBind();
				}
				renderProgManager.BindShader_GlowTwin();
				// WP-J27: the source's own bloom, by its slot ( 0: the view's )
				glowStyleDrawSlot = ( float )GlowStyleSlot( surf->space, stageGLState );
			}
			else if( heavyTexGen || renderProgManager.CurrentProgram() == BUILTIN_BINK )
			{
				unbindGlowForHeavyNonGlow();
			}
			// ---- END WP-J21 ----

			RB_SetVertexColorParms( svc );

			// set privatePolygonOffset if necessary
			if( pStage->privatePolygonOffset )
			{
				GL_PolygonOffset( r_offsetFactor.GetFloat(), r_offsetUnits.GetFloat() * pStage->privatePolygonOffset );
				stageGLState |= GLS_POLYGON_OFFSET;
			}

			// set the state
			GL_State( stageGLState );

			// WP-EMISSIVE (SFX-D2) + WP-SFX1/WP-SFX2 (F2 P1-2): centralized post-program-selection stage color & Set 4 upload
			const bool useLinearStageColor =
				linearColorCandidate && !softDebugActive &&
				R_ProgramIsNonSrgbTextureColor( renderProgManager.CurrentProgram(), renderProgManager.BindingLayoutType() );
			if( useLinearStageColor )
			{
				GL_ColorLinear( linearStageColor );
				linearStageColorDirty = true;
			}
			else
			{
				GL_Color( color );
			}
			const uint32 extraStageFlags = useLinearStageColor ? STAGE_FLAG_LINEAR_COLOR : 0u;
			PrepareStageTexturing( pStage, surf, fogKind, extraStageFlags, stageSoftActive, stageSoftRule, stageSoftDebug );		// TRACK V ( V5e ) + WP-SFX1/WP-SFX2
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
		Framebuffer* sceneFB = ( msaaActive && globalFramebuffers.msaaFBO != NULL ) ? globalFramebuffers.msaaFBO : globalFramebuffers.hdrFBO;
		if( sceneFB != NULL )
		{
			sceneFB->Bind();
			noteGlowFboBind();
		}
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
	if( linearStageColorDirty )
	{
		SetVertexParm( RENDERPARM_TEXGEN_0_ENABLED, vec4_zero.ToFloatPtr() );
		linearStageColorDirty = false;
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
	// Exempt additive projectile stages (e.g. BFG/electric beams) from R_GlowDoubtName suppression while keeping map light-shafts untouched
	if( R_IsProjectileAdditiveEmittingStage( surf, shader, pStage, stageGLState ) )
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
					&& R_ComputeEmissiveStageScale( shader, regs, surf->space, viewDef, surf ) <= 0.0f )
			{
				continue;
			}
			const bool untaggedOrProjAdd = R_IsUntaggedEmittingStage( shader, pStage )
					|| ( !shader->IsEmissive() && !shader->IsFxSpriteLaneA()
						 && R_IsProjectileAdditiveEmittingStage( surf, shader, pStage, stageGLState ) );
			if( untaggedOrProjAdd
					&& !viewDef->is2Dgui && !surf->space->isGuiSurface && !viewDef->targetRender
					&& R_StageEligibleForLinearColor( shader, pStage, regs, stageGLState, surf ) )
			{
				idVec4 linearColor;
				if( !R_EvalLinearStageColor( shader, pStage, regs, viewDef, R_ViewIsIrradianceBake( viewDef ), linearColor, surf ) )
				{
					continue;
				}
			}
			if( GlowStagePasses( shader, pStage, surf, stageGLState ) )
			{
				return true;
			}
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

