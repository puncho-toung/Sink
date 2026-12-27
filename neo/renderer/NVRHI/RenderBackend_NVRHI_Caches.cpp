/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2022 Robert Beckebans
Copyright (C) 2016-2017 Dustin Land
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

#include "../RenderCommon.h"
#include "../RenderBackend.h"
#include "../../framework/Common_local.h"
#include "imgui.h"
#include "../ColorLut.h"
#include "../Passes/LightFroxelPass.h"			// TRACK L ( WP-L1 )
#include "../Passes/PprPass.h"				// WP-PPR0..2 ( Wave 3C )
#include "../Passes/AvboitPass.h"			// WP-R8 ( Wave 4D )
#include "../Passes/SsrRtPass.h"			// WP-RTSSR

#include "nvrhi/utils.h"
#include <sys/DeviceManager.h>
#include "RenderBackend_NVRHI_local.h"

/*
====================
R_ForwardDefaultLightImage

//puncho - reconcile: emitter in place of the math light.
Track F ( F2 ): the three light images of the forward layouts ( t21 to t23, D39 ). A listed texture light
carries the default textures of its own kind, so the forward shader needs only these: 0 = the projection
image the two default light shaders share, 1 = the default point light's falloff, 2 = the default projected light's.
====================
*/
nvrhi::ITexture* R_ForwardDefaultLightImage( int which )		// declared in RenderBackend.h: the froxel fog's inject binds the same three
{
	const idMaterial* shader = ( which == 2 ) ? tr.defaultProjectedLight : tr.defaultPointLight;
	idImage* image = ( which == 0 ) ? shader->GetStage( 0 )->texture.image : shader->LightFalloffImage();
	if( image == NULL || !image->IsLoaded() )
	{
		image = globalImages->whiteImage;
	}
	return ( nvrhi::ITexture* )image->GetTextureID();
}

nvrhi::ITexture* R_ShadowCacheAtlasTexture()
{
	nvrhi::ITexture* viewTex = backEnd.GetShadowCacheAtlasViewTexture();
	if( viewTex != nullptr )
	{
		return viewTex;
	}
	if( globalImages->shadowAtlasImage != NULL && globalImages->shadowAtlasImage->IsLoaded() )
	{
		nvrhi::ITexture* tex = globalImages->shadowAtlasImage->GetTextureHandle().Get();
		if( tex != NULL )
		{
			return tex;
		}
	}
	return ( nvrhi::ITexture* )globalImages->whiteImage->GetTextureID();
}

/*
=========================================================================================================

GL COMMANDS

=========================================================================================================
*/

/*
==================
idRenderBackend::EnsureBrdfConeLut

WP-R7 ( Wave 3B ): startup-integrated 32x32x8 RG16F 3D cone EnvBRDF LUT bound at t25.
Slices z=0..7 map cos(theta) = z/7 (micro-cavity openness V = 1 - z^2/49), using
Smith heightfield cone visibility at slice level and unoccluded GGX at z=0.
==================
*/
void idRenderBackend::EnsureBrdfConeLut()
{
	if( brdfConeLut || brdfConeLutTried )
	{
		return;
	}
	brdfConeLutTried = true;

	const int sizeX = 32;
	const int sizeY = 32;
	const int sizeZ = 8;
	const int sampleCount = 1024;

	idTempArray<halfFloat_t> texels( sizeX * sizeY * sizeZ * 2 );
	memset( texels.Ptr(), 0, sizeX * sizeY * sizeZ * 2 * sizeof( halfFloat_t ) );

	float occSlice[sizeZ];
	float aoSlice[sizeZ];
	for( int z = 0; z < sizeZ; z++ )
	{
		const float cosT = ( float )z / 7.0f;
		occSlice[z] = cosT * cosT;
		aoSlice[z] = 1.0f - occSlice[z];
	}

	auto radicalInverseVdC = []( uint32 bits ) -> float
	{
		bits = ( bits << 16u ) | ( bits >> 16u );
		bits = ( ( bits & 0x55555555u ) << 1u ) | ( ( bits & 0xAAAAAAAAu ) >> 1u );
		bits = ( ( bits & 0x33333333u ) << 2u ) | ( ( bits & 0xCCCCCCCCu ) >> 2u );
		bits = ( ( bits & 0x0F0F0F0Fu ) << 4u ) | ( ( bits & 0xF0F0F0F0u ) >> 4u );
		bits = ( ( bits & 0x00FF00FFu ) << 8u ) | ( ( bits & 0xFF00FF00u ) >> 8u );
		return float( bits ) * 2.3283064365386963e-10f;
	};

	float xi1Tab[sampleCount];
	float cosPhiTab[sampleCount];
	for( int i = 0; i < sampleCount; i++ )
	{
		const float xi0 = ( float )i / ( float )sampleCount;
		xi1Tab[i] = radicalInverseVdC( ( uint32 )i );
		cosPhiTab[i] = idMath::Cos( 2.0f * idMath::PI * xi0 );
	}

	float hxTab[sampleCount];
	float hzTab[sampleCount];

	for( int y = 0; y < sizeY; y++ )
	{
		const float roughness = Max( ( float )y / float( sizeY - 1 ), 1.0f / 512.0f );
		const float a = roughness * roughness;
		const double a2d = ( double )a * ( double )a;
		const float k = a * 0.5f;

		for( int i = 0; i < sampleCount; i++ )
		{
			const double xi1d = ( double )xi1Tab[i];
			const double denom = 1.0 + ( a2d - 1.0 ) * xi1d;
			const float ct = idMath::Sqrt( ( float )Max( 0.0, ( 1.0 - xi1d ) / denom ) );
			const float st = idMath::Sqrt( ( float )Max( 0.0, ( a2d * xi1d ) / denom ) );
			hxTab[i] = st * cosPhiTab[i];
			hzTab[i] = ct;
		}

		for( int x = 0; x < sizeX; x++ )
		{
			const float NdotV = Max( ( float )x / float( sizeX - 1 ), 1.0f / 512.0f );
			const float Vx = idMath::Sqrt( Max( 0.0f, 1.0f - NdotV * NdotV ) );
			const float Vz = NdotV;
			const float gV = NdotV / ( NdotV * ( 1.0f - k ) + k );

			float sumA[sizeZ - 1] = {};
			float sumB[sizeZ - 1] = {};

			for( int i = 0; i < sampleCount; i++ )
			{
				const float Hx = hxTab[i];
				const float Hz = hzTab[i];
				const float VdotH = Vx * Hx + Vz * Hz;
				const float NdotL = 2.0f * VdotH * Hz - Vz;

				if( NdotL > 0.0f && VdotH > 0.0f && Hz > 0.0f )
				{
					const float gL = NdotL / ( NdotL * ( 1.0f - k ) + k );
					const float G_Vis = ( gV * gL * VdotH ) / ( Hz * NdotV );
					const float omVH = Max( 0.0f, 1.0f - VdotH );
					const float omVH2 = omVH * omVH;
					const float Fc = omVH2 * omVH2 * omVH;
					const float dA = ( 1.0f - Fc ) * G_Vis;
					const float dB = Fc * G_Vis;

					sumA[0] += dA;
					sumB[0] += dB;

					const float tanT = idMath::Sqrt( Max( 0.0f, 1.0f - NdotL * NdotL ) ) / Max( NdotL, 1e-4f );
					for( int z = 1; z < sizeZ - 1; z++ )
					{
						const float w = aoSlice[z] / ( aoSlice[z] + occSlice[z] * tanT );
						sumA[z] += w * dA;
						sumB[z] += w * dB;
					}
				}
			}

			const float invSamples = 1.0f / ( float )sampleCount;
			for( int z = 0; z < sizeZ - 1; z++ )
			{
				float A = idMath::ClampFloat( 0.0f, 1.0f, sumA[z] * invSamples );
				float B = idMath::ClampFloat( 0.0f, 1.0f, sumB[z] * invSamples );
				const float sumAB = A + B;
				if( sumAB > 1.0f )
				{
					const float invSum = 1.0f / sumAB;
					A *= invSum;
					B *= invSum;
				}
				const int idx = ( ( z * sizeY + y ) * sizeX + x ) * 2;
				texels[idx + 0] = F32toF16( A );
				texels[idx + 1] = F32toF16( B );
			}
			// z = sizeZ - 1 stays (0, 0)
		}
	}

	nvrhi::TextureDesc lutDesc;
	lutDesc.dimension = nvrhi::TextureDimension::Texture3D;
	lutDesc.width = sizeX;
	lutDesc.height = sizeY;
	lutDesc.depth = sizeZ;
	lutDesc.mipLevels = 1;
	lutDesc.format = nvrhi::Format::RG16_FLOAT;
	lutDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	lutDesc.keepInitialState = true;
	lutDesc.debugName = "BrdfConeLut";
	brdfConeLut = deviceManager->GetDevice()->createTexture( lutDesc );
	if( brdfConeLut )
	{
		commandList->writeTexture( brdfConeLut, 0, 0, texels.Ptr(), sizeX * 2 * sizeof( halfFloat_t ), sizeX * sizeY * 2 * sizeof( halfFloat_t ) );
	}
	else
	{
		common->Warning( "idRenderBackend::EnsureBrdfConeLut: failed to create BrdfConeLut texture\n" );
	}
}

/*
=============
idRenderBackend::CheckCVars

See if some cvars that we watch have changed
=============
*/
void idRenderBackend::CheckCVars()
{
	// ---- TRACK K ( WP-K1 ): the colour LUT latches its cvars and rebuilds its table here, at the frame's still point ----
	colorLut.Update();
	// ---- END TRACK K ----
	R_SsrRtPublish();

	// TODO remove, gamma stuff doesn't work and isn't used using the latest Nvidia drivers
	if( r_gamma.IsModified() || r_brightness.IsModified() )
	{
		r_gamma.ClearModified();
		r_brightness.ClearModified();
		R_SetColorMappings();
	}

	// SRS - support dynamic changes to vsync setting
	if( r_swapInterval.IsModified() )
	{
		r_swapInterval.ClearModified();
		deviceManager->SetVsyncEnabled( r_swapInterval.GetInteger() );
	}

	// retro rendering & pixelated texture look
	const bool renderModeChanged = r_renderMode.IsModified();
	const bool pixelLookChanged = image_pixelLook.IsModified();
	if( renderModeChanged || pixelLookChanged )
	{
		r_renderMode.ClearModified();
		image_pixelLook.ClearModified();
		for( int i = 0; i < globalImages->images.Num(); i++ )
		{
			idImage* image = globalImages->images[i];
			if( image != NULL )
			{
				image->SetSampler( nullptr );
			}
		}
		if( renderModeChanged )
		{
			// clear caches because PSX rendering will use nearest texture filtering instead of linear
			ClearCaches();
		}
		else
		{
			DropBindingSets();
			samplerCache.Clear();
		}
	}

	// ---- TRACK J ( WP-J28 ) ----
	// binding sets hold strong references to the textures they bind, so after a light-grid atlas reload the sets of the
	// old textures are dropped
	if( R_TakeLightGridReloadFlag() )
	{
		DropBindingSets();
		SsrRtInvalidateImages();
		if( volumetricFogPass )
		{
			volumetricFogPass->InvalidateInjectSets();
		}
	}
	// WP-J29 ( review Opus 8, Neon 5 b, Neon's third read ): each frame, a light sets' area whose baked atlas is another texture
	// than it was filled from drops the old one and its binding set ( an area not seen since kept the old texture ); it fills
	// again at its next view
	{
		extern void R_LightSetsDropBaseReferences();
		R_LightSetsDropBaseReferences();
	}
	// ---- END TRACK J ----
	// anisotropic filtering ( the System Options panel's Texture Filtering row, the owner's word 2026-11-28 ): read where an
	// image's sampler is made ( idImage::CreateSampler ), so a change makes every loaded image's sampler again, and the
	// binding sets and cached samplers that hold the old ones are dropped ( the GPU keeps what frames in flight still use )
	if( r_maxAnisotropicFiltering.IsModified() )
	{
		r_maxAnisotropicFiltering.ClearModified();
		for( int i = 0; i < globalImages->images.Num(); i++ )
		{
			idImage* image = globalImages->images[i];
			if( image != NULL && image->IsLoaded() )
			{
				image->CreateSampler();
			}
		}
		DropBindingSets();
		samplerCache.Clear();
	}

	// the lit, ambient and shader passes bind the common anisotropic samplers ( made at 16 in CommonRenderPasses::Init ), not
	// the images' own: they follow the same value, made again whenever theirs differs ( after a change, and after Init made
	// them again at 16 on a restart ); the binding sets that hold the old ones are dropped
	const float anisotropy = ( float )idMath::ClampInt( 1, 16, r_maxAnisotropicFiltering.GetInteger() );
	if( commonPasses.m_AnisotropicWrapSampler && commonPasses.m_AnisotropicWrapSampler->getDesc().maxAnisotropy != anisotropy )
	{
		nvrhi::IDevice* device = deviceManager->GetDevice();
		nvrhi::SamplerDesc wrapDesc = commonPasses.m_AnisotropicWrapSampler->getDesc();
		commonPasses.m_AnisotropicWrapSampler = device->createSampler( wrapDesc.setMaxAnisotropy( anisotropy ) );
		if( commonPasses.m_AnisotropicClampEdgeSampler )
		{
			nvrhi::SamplerDesc edgeDesc = commonPasses.m_AnisotropicClampEdgeSampler->getDesc();
			commonPasses.m_AnisotropicClampEdgeSampler = device->createSampler( edgeDesc.setMaxAnisotropy( anisotropy ) );
		}
		DropBindingSets();
	}
}

/*
=============
idRenderBackend::MsaaClearCaches

TRACK J ( WP-J17 ): MSAA's resolve objects forgotten ( ClearCaches, Init ): found and made again at their next use
=============
*/
void idRenderBackend::MsaaClearCaches()
{
	msaaShadersFound = false;
	msaaResolveVS = nullptr;
	for( int c = 0; c < 3; c++ )
	{
		msaaDepthResolvePS[c] = nullptr;
		msaaDepthResolvePipeline[c] = nullptr;
		msaaDepthResolvePipelineFailed[c] = false;
		for( int i = 0; i < 2; i++ )
		{
			msaaResolvePS[c][i] = nullptr;
			msaaResolvePipeline[c][i] = nullptr;
			msaaResolvePipelineFailed[c][i] = false;
			msaaCopyPS[c][i] = nullptr;
			msaaCopyPipeline[c][i] = nullptr;
			msaaCopyPipelineFailed[c][i] = false;
		}
	}
	msaaResolveLayout = nullptr;
	msaaDepthResolveLayout = nullptr;
	msaaCopyTarget = NULL;		// deleted with the framebuffer list
	msaaDepthResolveTarget = NULL;
	msaaActive = false;
	ssrColorPrebuiltMips = 0;
	depthFillMask = 0;
	msaaDepthOnlyEligible = false;
	hdrDepthOnlyEligible = false;
}

/*
=============
idRenderBackend::DropBindingSets

WP-L1: Clears cached binding sets, drops active binding-set slot references so freed
resources are released promptly, and resets cached graphics state.
=============
*/
void idRenderBackend::DropBindingSets()
{
	bindingCache.Clear();
	if( fxVolumePass )
	{
		fxVolumePass->ClearBindingCache();
	}
	for( int i = 0; i < currentBindingSets.Num(); i++ )
	{
		currentBindingSets[i] = nullptr;
	}
	ResetGraphicsStateCache();
}

void idRenderBackend::EraseBindingCacheReferencing( nvrhi::IResource* resource )
{
	if( resource == nullptr )
	{
		return;
	}
	const int erased = bindingCache.EraseReferencing( resource );
	const int fxErased = ( fxVolumePass != nullptr ) ? fxVolumePass->EraseBindingCacheReferencingResource( resource ) : 0;
	bool clearedCurrent = false;
	for( int i = 0; i < currentBindingSets.Num(); i++ )
	{
		if( currentBindingSets[i] )
		{
			const nvrhi::BindingSetDesc* desc = currentBindingSets[i]->getDesc();
			if( desc != nullptr )
			{
				for( const nvrhi::BindingSetItem& item : desc->bindings )
				{
					if( item.resourceHandle == resource )
					{
						currentBindingSets[i] = nullptr;
						clearedCurrent = true;
						break;
					}
				}
			}
		}
	}
	if( erased > 0 || fxErased > 0 || clearedCurrent )
	{
		ResetGraphicsStateCache();
	}
}

/*
=============
idRenderBackend::ClearCaches

Clear cached pipeline data when framebuffers get updated or images are reloaded.
A pipeline holds no image: a level load, which makes no framebuffer anew, keeps them ( their keys hold framebuffers by pointer )
=============
*/
void idRenderBackend::ClearCaches( bool keepPipelines )
{
	if( keepPipelines )
	{
		pipelineCache.WriteList( false, false );
	}
	else
	{
		pipelineCache.Clear( true );
	}
	bindingCache.Clear();
	samplerCache.Clear();

	if( hiZGenPass )
	{
		if( keepPipelines )
		{
			hiZGenPass->ResetForLevelLoad();
		}
		else
		{
			delete hiZGenPass;
			hiZGenPass = nullptr;
		}
	}
	hiZCleared = false;

	// ---- GTAO ( 2026-12-03 ) ----
	if( gtaoPass )
	{
		if( keepPipelines )
		{
			gtaoPass->ResetForLevelLoad();
		}
		else
		{
			delete gtaoPass;
			gtaoPass = nullptr;
		}
	}
	aoDumpStaging = nullptr;		// an aoDump not yet read is dropped with the images
	aoDumpFrame = -1;
	aoDumpIsRGBA8 = false;
	// ---- GTAO end ----
	// ---- WP-DEC1 ( Wave 3A / H5 ) ----
	decalNormalsScratch = nullptr;
	// ---- END WP-DEC1 ----

	// ---- TRACK S: release the shadow cache's copy pipeline ----
	if( !keepPipelines )
	{
		ShadowCacheClearCaches();
	}
	// ---- END TRACK S ----
	// ---- TRACK F: release the light-list buffers ----
	LightListReleaseBuffers();
	// ---- END TRACK F ----
	// ---- TRACK V: volumetric fog pass ----
	if( volumetricFogPass )
	{
		if( keepPipelines )
		{
			volumetricFogPass->ResetForLevelLoad();
		}
		else
		{
			delete volumetricFogPass;
			volumetricFogPass = nullptr;
		}
	}
	// the fog set binds the dummy again; before the first frame there is none yet and GL_StartFrame sets it
	froxelVolume = froxelDummyVolume;
	// ---- END TRACK V ----
	// ---- TRACK L ( WP-L1 ) ----
	if( lightFroxelPass )
	{
		if( keepPipelines )
		{
			lightFroxelPass->ResetForLevelLoad();
		}
		else
		{
			delete lightFroxelPass;
			lightFroxelPass = nullptr;
		}
	}
	lightFroxelRows = lightFroxelDummyRows.Get();
	lightFroxelAtlas = lightFroxelDummyAtlas.Get();
	currentInteractionLightFroxelRow = 0;
	// ---- END TRACK L ----

	// ---- TRACK G: bloom pass ----
	if( bloomPass )
	{
		if( keepPipelines )
		{
			bloomPass->ResetForLevelLoad();
		}
		else
		{
			delete bloomPass;
			bloomPass = nullptr;
		}
	}
	// ---- END TRACK G ----

	if( toneMapPass )
	{
		if( keepPipelines )
		{
			toneMapPass->ResetForLevelLoad();
		}
		else
		{
			delete toneMapPass;
			toneMapPass = nullptr;
		}
	}

	if( taaPass )
	{
		if( keepPipelines )
		{
			taaPass->ResetForLevelLoad();
		}
		else
		{
			delete taaPass;
			taaPass = nullptr;
		}
	}
	prevViewsValid = false;
	taaResolvedThisView = false;

	// ---- TRACK J ( WP-J32 ): the shrink's images are the window's size and its sets name the scene's images ----
	if( supersamplePass )
	{
		if( keepPipelines )
		{
			supersamplePass->ResetForLevelLoad();
		}
		else
		{
			delete supersamplePass;
			supersamplePass = nullptr;
		}
	}
	// ---- WP-PPR0..2 ( Wave 3C ): reset/delete before SsrPass so cached binding sets release cleanly ----
	pprOpaqueView = false;
	pprWantPrevColor = false;
	pprFallbackWantPrevFrames = 0;
	ssrLastMainTrFrame = -1;
	pprTranslucentView = false;
	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	if( pprPass )
	{
		if( keepPipelines )
		{
			pprPass->ResetForLevelLoad();
		}
		else
		{
			delete pprPass;
			pprPass = nullptr;
		}
	}
	// ---- END WP-PPR0..2 ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ): reset/release FrostPass, _mirrorRender0 target, and refract texture aliases ----
	refractSceneTex = nullptr;
	refractFrostTex = nullptr;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	heroMirrorUsedThisFrame = false;
	heroMirrorIdleFrames = -1;
	if( globalImages != NULL )
	{
		Framebuffer::ReleaseCaptureTarget( globalImages->GetImage( "_mirrorRender0" ), true, false );
	}
	if( frostPass )
	{
		if( keepPipelines )
		{
			frostPass->ResetForLevelLoad();
		}
		else
		{
			delete frostPass;
			frostPass = nullptr;
		}
	}
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-R8 ( Wave 4D ) ----
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();
	if( avboitPass )
	{
		if( keepPipelines )
		{
			avboitPass->ResetForLevelLoad();
		}
		else
		{
			delete avboitPass;
			avboitPass = nullptr;
		}
	}
	// ---- END WP-R8 ----
	// ---- WP-SPRITE-FX ( Stage 4 ) ----
	if( fxVolumePass )
	{
		if( keepPipelines )
		{
			fxVolumePass->ResetForLevelLoad();
		}
		else
		{
			delete fxVolumePass;
			fxVolumePass = nullptr;
		}
	}
	// ---- END WP-SPRITE-FX ----
	// ---- GX6 ----
	if( fractalMaterialPass )
	{
		if( keepPipelines )
		{
			fractalMaterialPass->ReleaseImages();
		}
		else
		{
			delete fractalMaterialPass;
			fractalMaterialPass = nullptr;
		}
	}
	// ---- END GX6 ----
	// ---- GX1 ----
	if( clothPass )
	{
		if( keepPipelines )
		{
			clothPass->ResetForLevelLoad();
		}
		else
		{
			delete clothPass;
			clothPass = nullptr;
		}
	}
	// ---- END GX1 ----
	// ---- TRACK K ( WP-K4 ): its sets name the scene's images, which a resize makes again ----
	SsrRtClearSsrCache();
	if( ssrPass )
	{
		if( keepPipelines )
		{
			ssrPass->ResetForLevelLoad();
		}
		else
		{
			delete ssrPass;
			ssrPass = nullptr;
		}
	}
	// WP-K6 ( Neon's review, 2 ): the sets in hand may name the pass's images; the blood's last chain is gone with it
	for( int i = 0; i < currentBindingSets.Num(); i++ )
	{
		currentBindingSets[i] = nullptr;
	}
	ssrBloodChain = NULL;
	ssrBloodChainLast = NULL;
	bloodViewCached = NULL;
	bloodPrevClipComputed = false;
	bloodPrevClipIsPreTrans = false;
	portalSkyCaptured = false;
	portalSkyValid = false;
	ResetGraphicsStateCache();
	// ---- TRACK K end ----
	ssBloomView = false;
	ssBloomMask = NULL;
	ssBloomDepth = NULL;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J17 ): MSAA's resolve and copy: their pipelines name framebuffers a resize makes again;
	// across map loads (keepPipelines == true) globalFramebuffers survive so keep compiled MSAA & ObjMv PSOs ----
	if( !keepPipelines )
	{
		MsaaClearCaches();
		ObjMvClearCaches();
	}
	ReleaseDepthInstanceBuffers();
	// ---- END TRACK J ----

	currentVertexBuffer = nullptr;
	currentIndexBuffer = nullptr;
	currentJointBuffer = nullptr;
	currentIndexOffset = -1;
	currentIndexFormat = nvrhi::Format::R16_UINT;
	currentVertexOffset = -1;
	currentBindingLayout = nullptr;
	currentPipeline = nullptr;
	lastPipelineKeyValid = false;
}

/*
=============
idRenderBackend::WarmUpPipelines

WP-SFX5 (SFX-D12, F2 P0-9, F2 P1-14): Pre-warms PipelineCache, ShadowCache, and active-configuration
pass PSOs (ObjMv, MsaaResolve, VolumetricFog+FroxelMediaLayers, LightFroxel, Avboit, Bloom, Tonemap,
Frost, FxVolume) using lightweight 1x1 format-only dummy FBOs while tagged with R_SetPipelineWarmUpActive(true).
Idempotent across map loads because ClearCaches(true) preserves pass objects and compiled PSOs.
=============
*/
void idRenderBackend::WarmUpPipelines()
{
	if( !R_PipelineWarmUpEnabled() )
	{
		return;
	}

	struct warmUpScope_t
	{
		warmUpScope_t() { R_SetPipelineWarmUpActive( true ); }
		~warmUpScope_t() { R_SetPipelineWarmUpActive( false ); }
	} warmUpScope;

	pipelineCache.WarmUp();
	ShadowCacheWarmUpPipelines();

	nvrhi::IDevice* dev = ( deviceManager != NULL ) ? deviceManager->GetDevice() : NULL;
	if( dev == NULL )
	{
		return;
	}

	const int msaaSamples = Max( 1, globalFramebuffers.msaaSamples );
	const bool msaaActiveCfg = ( msaaSamples > 1 && globalFramebuffers.msaaFBO != NULL );
	const bool fogActiveCfg = r_volumetricFog.GetBool();
	const bool bloomActiveCfg = r_bloom.GetBool();
	const bool filmicActiveCfg = r_useFilmicPostFX.GetBool();
	const bool lutActiveCfg = ( colorLut.Table() != NULL );

	nvrhi::Format hdrColorFmt = nvrhi::Format::RGBA16_FLOAT;
	nvrhi::Format depthFmt = nvrhi::Format::D32S8;
	if( globalFramebuffers.hdrFBO != NULL && globalFramebuffers.hdrFBO->GetApiObject() != NULL )
	{
		const nvrhi::FramebufferInfo& info = globalFramebuffers.hdrFBO->GetApiObject()->getFramebufferInfo();
		if( !info.colorFormats.empty() )
		{
			hdrColorFmt = info.colorFormats[0];
		}
		if( info.depthFormat != nvrhi::Format::UNKNOWN )
		{
			depthFmt = info.depthFormat;
		}
	}
	const nvrhi::Format glowFmt = nvrhi::Format::RG16_FLOAT;

	// 1. ObjMv (3 modes x 3 cull states against _motionVectors + depth)
	if( globalFramebuffers.taaMotionVectorsDepthFBO != NULL && globalFramebuffers.taaMotionVectorsDepthFBO->GetApiObject() != NULL )
	{
		for( int mode = 0; mode < OBJ_MV_NUM_MODES; mode++ )
		{
			for( int cull = 0; cull < 3; cull++ )
			{
				ObjMvGetPipeline( mode, cull, globalFramebuffers.taaMotionVectorsDepthFBO );
			}
		}
	}

	// 2. MsaaResolve (color, color+glow, copy, depth) when MSAA is active (r_antiAliasing 3 or 4 -> msaaSamples > 1)
	if( msaaSamples > 1 && MsaaFindShaders() )
	{
		const int c = ( msaaSamples >= 8 ) ? 2 : ( msaaSamples >= 4 ) ? 1 : 0;
		auto warmMsaaColorPipe = [&]( nvrhi::GraphicsPipelineHandle& pipe, bool& failed, nvrhi::IShader* ps, Framebuffer* target )
		{
			if( pipe || failed || !msaaResolveVS || !ps || !msaaResolveLayout || target == NULL || target->GetApiObject() == NULL )
			{
				return;
			}
			nvrhi::GraphicsPipelineDesc desc;
			desc.bindingLayouts = { msaaResolveLayout };
			desc.VS = msaaResolveVS;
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
			pipe = R_CreateGraphicsPipelineTimed( dev, desc, target->GetApiObject() );
			if( !pipe )
			{
				failed = true;
			}
		};

		warmMsaaColorPipe( msaaResolvePipeline[c][0], msaaResolvePipelineFailed[c][0], msaaResolvePS[c][0], globalFramebuffers.msaaResolveFBO[0] );
		warmMsaaColorPipe( msaaResolvePipeline[c][1], msaaResolvePipelineFailed[c][1], msaaResolvePS[c][1], globalFramebuffers.msaaResolveFBO[1] );

		if( globalFramebuffers.postProcFBO != NULL && globalFramebuffers.postProcFBO->GetApiObject() != NULL )
		{
			if( msaaCopyTarget != globalFramebuffers.postProcFBO )
			{
				for( int i = 0; i < 3; i++ )
				{
					msaaCopyPipeline[i][0] = nullptr;
					msaaCopyPipeline[i][1] = nullptr;
					msaaCopyPipelineFailed[i][0] = false;
					msaaCopyPipelineFailed[i][1] = false;
				}
				msaaCopyTarget = globalFramebuffers.postProcFBO;
			}
			warmMsaaColorPipe( msaaCopyPipeline[c][0], msaaCopyPipelineFailed[c][0], msaaCopyPS[c][0], globalFramebuffers.postProcFBO );
			warmMsaaColorPipe( msaaCopyPipeline[c][1], msaaCopyPipelineFailed[c][1], msaaCopyPS[c][1], globalFramebuffers.postProcFBO );
		}

		if( globalFramebuffers.hdrDepthFBO != NULL && globalFramebuffers.hdrDepthFBO->GetApiObject() != NULL
				&& msaaResolveVS && msaaDepthResolveLayout && msaaDepthResolvePS[c] )
		{
			if( msaaDepthResolveTarget != globalFramebuffers.hdrDepthFBO )
			{
				for( int i = 0; i < 3; i++ )
				{
					msaaDepthResolvePipeline[i] = nullptr;
					msaaDepthResolvePipelineFailed[i] = false;
				}
				msaaDepthResolveTarget = globalFramebuffers.hdrDepthFBO;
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
				msaaDepthResolvePipeline[c] = R_CreateGraphicsPipelineTimed( dev, desc, globalFramebuffers.hdrDepthFBO->GetApiObject() );
				if( !msaaDepthResolvePipeline[c] )
				{
					msaaDepthResolvePipelineFailed[c] = true;
				}
			}
		}
	}

	// Helper to build lightweight 1x1 format-only dummy textures (auto-released on function exit, 0 full-res VRAM)
	auto makeDummyTex = [&]( nvrhi::Format fmt, uint32_t samples, nvrhi::ResourceStates state, const char* name ) -> nvrhi::TextureHandle
	{
		nvrhi::TextureDesc desc;
		desc.dimension = ( samples > 1u ) ? nvrhi::TextureDimension::Texture2DMS : nvrhi::TextureDimension::Texture2D;
		desc.width = 1u;
		desc.height = 1u;
		desc.mipLevels = 1u;
		desc.sampleCount = samples;
		desc.format = fmt;
		desc.isRenderTarget = true;
		desc.initialState = state;
		desc.keepInitialState = true;
		desc.debugName = name;
		return dev->createTexture( desc );
	};

	const uint32_t activeSamples = ( uint32_t )( msaaActiveCfg ? msaaSamples : 1 );
	nvrhi::TextureHandle dummySceneColor = makeDummyTex( hdrColorFmt, activeSamples, nvrhi::ResourceStates::RenderTarget, "_warmDummySceneColor" );
	nvrhi::TextureHandle dummySceneGlow = makeDummyTex( glowFmt, activeSamples, nvrhi::ResourceStates::RenderTarget, "_warmDummySceneGlow" );
	nvrhi::TextureHandle dummySceneDepth = makeDummyTex( depthFmt, activeSamples, nvrhi::ResourceStates::DepthWrite, "_warmDummySceneDepth" );
	nvrhi::TextureHandle dummy1xColor = ( activeSamples == 1u ) ? dummySceneColor : makeDummyTex( hdrColorFmt, 1u, nvrhi::ResourceStates::RenderTarget, "_warmDummy1xColor" );
	nvrhi::TextureHandle dummy1xGlow = ( activeSamples == 1u ) ? dummySceneGlow : makeDummyTex( glowFmt, 1u, nvrhi::ResourceStates::RenderTarget, "_warmDummy1xGlow" );
	nvrhi::TextureHandle dummySkyMask = ( activeSamples > 1u ) ? makeDummyTex( nvrhi::Format::R8_UNORM, 1u, nvrhi::ResourceStates::RenderTarget, "_warmDummySkyMask" ) : nullptr;

	nvrhi::FramebufferHandle dummySceneColorFB = dummySceneColor ? dev->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( dummySceneColor ) ) : nullptr;
	nvrhi::FramebufferHandle dummySceneColorGlowFB = ( dummySceneColor && dummySceneGlow ) ? dev->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( dummySceneColor ).addColorAttachment( dummySceneGlow ) ) : nullptr;
	nvrhi::FramebufferHandle dummySceneColorDepthFB = ( dummySceneColor && dummySceneDepth ) ? dev->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( dummySceneColor ).setDepthAttachment( dummySceneDepth ) ) : nullptr;
	nvrhi::FramebufferHandle dummySceneColorGlowDepthFB = ( dummySceneColor && dummySceneGlow && dummySceneDepth ) ? dev->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( dummySceneColor ).addColorAttachment( dummySceneGlow ).setDepthAttachment( dummySceneDepth ) ) : nullptr;
	nvrhi::FramebufferHandle dummy1xColorFB = ( activeSamples == 1u ) ? dummySceneColorFB : ( dummy1xColor ? dev->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( dummy1xColor ) ) : nullptr );
	nvrhi::FramebufferHandle dummy1xColorGlowFB = ( activeSamples == 1u ) ? dummySceneColorGlowFB : ( ( dummy1xColor && dummy1xGlow ) ? dev->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( dummy1xColor ).addColorAttachment( dummy1xGlow ) ) : nullptr );
	nvrhi::FramebufferHandle dummySkyMaskFB = dummySkyMask ? dev->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( dummySkyMask ) ) : nullptr;

	// 3. VolumetricFogPass + FroxelMediaLayers
	if( fogActiveCfg )
	{
		if( volumetricFogPass == nullptr )
		{
			volumetricFogPass = new VolumetricFogPass( dev, &commonPasses );
		}
		if( volumetricFogPass != nullptr )
		{
			volumetricFogPass->WarmUpPipelines( dummySceneColorFB, hdrColorFmt, activeSamples, dummySkyMaskFB, nvrhi::Format::R8_UNORM );
		}
	}

	// 3b. LightFroxelPass (R2 P2-2: independent of r_volumetricFog)
	extern idCVar r_lightFroxels;
	if( r_lightFroxels.GetBool() )
	{
		if( lightFroxelPass == nullptr )
		{
			lightFroxelPass = new LightFroxelPass( dev );
		}
		if( lightFroxelPass != nullptr )
		{
			lightFroxelPass->WarmUpPipelines();
		}
	}

	// 4. AvboitPass (1x1 format-only dummy FBOs)
	if( r_particleOIT.GetInteger() > 0 )
	{
		if( avboitPass == nullptr )
		{
			avboitPass = new AvboitPass( dev );
		}
		if( avboitPass != nullptr && avboitPass->IsSupported() )
		{
			Framebuffer* activeSceneFB = msaaActiveCfg ? globalFramebuffers.msaaFBO : globalFramebuffers.hdrFBO;
#if ID_REVERSED_Z
			const bool addReversed = ( activeSceneFB != NULL ) ? R_IsReversedDepth( activeSceneFB ) : true;
#else
			const bool addReversed = false;
#endif
			avboitPass->WarmUpPipelines( msaaActiveCfg, fogActiveCfg, dummySceneColorFB, dummySceneColorGlowFB, dummySceneColorDepthFB, dummySceneColorGlowDepthFB, addReversed );
		}
	}

	// 5. BloomPass, TonemapPass, FrostPass, FxVolumePass
	if( bloomActiveCfg )
	{
		if( bloomPass == nullptr )
		{
			bloomPass = new BloomPass( dev, &commonPasses );
		}
		if( bloomPass != nullptr )
		{
			bloomPass->WarmUpPipelines();
		}
	}

	if( globalFramebuffers.ldrFBO != NULL && globalFramebuffers.ldrFBO->GetApiObject() != NULL )
	{
		if( toneMapPass == nullptr )
		{
			TonemapPass::CreateParameters createParms;
			toneMapPass = new TonemapPass();
			toneMapPass->Init( dev, &commonPasses, createParms, globalFramebuffers.ldrFBO->GetApiObject() );
		}
		if( toneMapPass != nullptr )
		{
			toneMapPass->WarmUpPipelines( globalFramebuffers.ldrFBO->GetApiObject(), bloomActiveCfg, filmicActiveCfg, lutActiveCfg );
		}
	}

	if( frostPass == nullptr )
	{
		frostPass = new FrostPass( dev, &commonPasses );
	}
	if( frostPass != nullptr )
	{
		frostPass->WarmUpPipelines();
	}

	if( r_fxVolumes.GetBool() )
	{
		if( fxVolumePass == nullptr )
		{
			fxVolumePass = new FxVolumePass( dev, &commonPasses );
		}
		if( fxVolumePass != nullptr && ( dummy1xColorFB || dummy1xColorGlowFB ) )
		{
			fxVolumePass->WarmUpPipelines( dummy1xColorFB, dummy1xColorGlowFB, hdrColorFmt, glowFmt, 1u );
		}
	}
}

/*
============================================================================

RENDER BACK END THREAD FUNCTIONS

============================================================================
*/

/*
=============
idRenderBackend::DrawFlickerBox
=============
*/
void idRenderBackend::DrawFlickerBox()
{
	if( !r_drawFlickerBox.GetBool() )
	{
		return;
	}
	//if( tr.frameCount & 1 )
	//{
	//	glClearColor( 1, 0, 0, 1 );
	//}
	//else
	//{
	//	glClearColor( 0, 1, 0, 1 );
	//}
	//glScissor( 0, 0, 256, 256 );
	//glClear( GL_COLOR_BUFFER_BIT );
}

/*
=============
R_DebugClearColor

TRACK J ( WP-J17 ): the colour the frame's debug clear takes ( r_clear, and r_singleArea and r_showOverDraw, which turn it
on ), false where it is off; SetBuffer clears _hdr and _ldr with it, and a multisampled main view its multisampled colour,
so the debug colour shows there too ( phase B )
=============
*/
bool R_DebugClearColor( float rgba[4] )
{
	if( !( r_clear.GetFloat() || idStr::Length( r_clear.GetString() ) != 1 || r_singleArea.GetBool() || r_showOverDraw.GetBool() ) )
	{
		return false;
	}
	float c[3];
	rgba[3] = 1.0f;
	if( sscanf( r_clear.GetString(), "%f %f %f", &c[0], &c[1], &c[2] ) == 3 )
	{
		rgba[0] = c[0];
		rgba[1] = c[1];
		rgba[2] = c[2];
	}
	else if( r_clear.GetInteger() == 2 )
	{
		rgba[0] = rgba[1] = rgba[2] = 0.0f;
	}
	else if( r_showOverDraw.GetBool() )
	{
		rgba[0] = rgba[1] = rgba[2] = 1.0f;
	}
	else
	{
		rgba[0] = 0.4f;
		rgba[1] = 0.0f;
		rgba[2] = 0.25f;
	}
	return true;
}

/*
=============
idRenderBackend::SetBuffer
=============
*/
void idRenderBackend::SetBuffer( const void* data )
{
	// see which draw buffer we want to render the frame to

	const setBufferCommand_t* cmd = ( const setBufferCommand_t* )data;

	nvrhi::ObjectType commandObject = nvrhi::ObjectTypes::D3D12_GraphicsCommandList;
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		commandObject = nvrhi::ObjectTypes::VK_CommandBuffer;
	}
	OPTICK_GPU_CONTEXT( ( void* ) commandList->getNativeObject( commandObject ) );
	OPTICK_GPU_EVENT( "SetBuffer" );

	renderLog.OpenMainBlock( MRB_BEGIN_DRAWING_VIEW );
	renderLog.OpenBlock( "Render_SetBuffer" );

	currentScissor.Clear();
	currentScissor.AddPoint( 0, 0 );
	currentScissor.AddPoint( renderSystem->GetWidth(), renderSystem->GetHeight() );

	// clear screen for debugging
	// automatically enable this with several other debug tools
	// that might leave unrendered portions of the screen
	float debugClear[4];
	if( R_DebugClearColor( debugClear ) )		// TRACK J ( WP-J17 ): the colour chosen as before, by one function
	{
		OPTICK_GPU_EVENT( "Render_ClearBuffer" );

		GL_Clear( true, false, false, 0, debugClear[0], debugClear[1], debugClear[2], debugClear[3], true, true );
		swapchainNeedsBlit = true;
	}

	renderLog.CloseBlock();
	renderLog.CloseMainBlock();
}


/*
=============
idRenderBackend::idRenderBackend
=============
*/
idRenderBackend::idRenderBackend()
{
	//puncho
	concurrencyStats = false;
	skinProfileMode = 0;
	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		preSkinTimerUsed[s] = false;
		preSkinTimerFrame[s] = -1000;
	}
	preSkinTimerSlot = 0;
	passStartMicroSec = 0;
	passStartDraws = 0;
	currentPass = BP_START;
	shadowAtlasFailedHighWater = 0;
	// ---- TRACK S: shadow cache ----
	shadowCacheTargetSerial = 0;
	shadowCacheCopyInstanceCapacity = 0;
	memset( shadowCacheBuilt, 0, sizeof( shadowCacheBuilt ) );
	shadowCacheMisses = 0;
	shadowCacheHeals = 0;
	memset( shadowCacheMissed, 0, sizeof( shadowCacheMissed ) );
	shadowCacheNumMarks = 0;		// S5
	shadowCacheDebugFrame = 0;
	shadowCacheDebugWasOn = false;
	shadowCacheDirectSampleView = false;
	shadowCacheAtlasViewTex = nullptr;
	shadowAtlasClearedTex = nullptr;
	// ---- END TRACK S ----
	// ---- TRACK F: light lists ( the handles construct themselves empty ) ----
	lightListTileBitsWords = 0;
	lightListPoolWords = 0;		//puncho - R5 join
	lightListHeatmapColor = NULL;
	lightDiffPassA = false;
	forwardTranslucent = false;
	lightDiffHasReadout = false;
	lightDiffShowColor = NULL;
	lightDiffFrame = 0;
	lightDiffViewFrame = -1;
	lightDiffMean = 0.0f;
	lightDiffMax = 0.0f;
	lightDiffLegacyMean = 0.0f;
	for( int i = 0; i < 3; i++ )
	{
		lightDiffStagingFrame[i] = -1;
	}
	// ---- END TRACK F ----
	hiZGenPass = nullptr;
	gtaoPass = nullptr;		// GTAO ( 2026-12-03 )
	aoDumpStaging = nullptr;
	aoDumpFrame = -1;
	aoDumpIsRGBA8 = false;
	gtaoBentNormalForView = false;
	aoImageIsRgba8ForView = false;
	brdfConeLutTried = false;
	volumetricFogPass = nullptr;
	lightFroxelPass = nullptr;	// TRACK L ( WP-L1 )
	lightFroxelRows = nullptr;
	lightFroxelAtlas = nullptr;
	currentInteractionLightFroxelRow = 0;
	bloomPass = nullptr;		// TRACK G: the bloom pass; GL_StartFrame makes it while r_bloom is on
	// ---- TRACK J ( WP-J32 ): the shrink, made by GL_StartFrame only while the images are above the window's size; the
	// bloom's inputs of a scaled view, set after its shrink ----
	supersamplePass = nullptr;
	ssBloomView = false;
	ssBloomMask = NULL;
	ssBloomDepth = NULL;
	// ---- TRACK K ( WP-K4 ) ----
	ssrPass = nullptr;
	ssrRtPass = nullptr;
	ssrView = false;
	ssrCensusView = false;
	ssrRoughSurf = false;
	ssrChainView = false;		// WP-K6
	ssrBloodChain = NULL;		// WP-K6
	ssrBloodChainLast = NULL;	// WP-K6
	bloodViewCached = NULL;
	bloodPrevClipComputed = false;
	bloodPrevClipIsPreTrans = false;
	ssrFrameIndex = 0;
	ssrLastMainTrFrame = -1;
	// ---- TRACK K end ----
	// ---- WP-PPR0..2 ( Wave 3C ) ----
	pprPass = nullptr;
	pprOpaqueView = false;
	pprWantPrevColor = false;
	pprFallbackWantPrevFrames = 0;
	pprTranslucentView = false;
	// ---- END WP-PPR0..2 ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ) ----
	frostPass = nullptr;
	refractSceneTex = nullptr;
	refractFrostTex = nullptr;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	heroMirrorUsedThisFrame = false;
	heroMirrorIdleFrames = -1;
	// ---- END WP-J15 & WP-J25 ----
	// ---- WP-R8 ( Wave 4D ) ----
	avboitPass = nullptr;
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();
	// ---- END WP-R8 ----
	// ---- WP-SPRITE-FX ( Stage 4 ) ----
	fxVolumePass = nullptr;
	// ---- END WP-SPRITE-FX ----
	// ---- GX6 ----
	fractalMaterialPass = nullptr;
	// ---- END GX6 ----
	// ---- GX1 ----
	clothPass = nullptr;
	// ---- END GX1 ----
	froxelFogParmsWindowWritten = false;
	// ---- TRACK J ( WP-J17 ) ----
	MsaaClearCaches();
	ObjMvClearCaches();
	currentDepthInstanceBuffer = nullptr;
	depthInstanceFrameSlot = 0;
	depthInstanceFrameOffset = 0u;
	lastWindSwayActive = false;
	prevBindingLayoutType = -1;
	prevBindingLayoutCount = 0;
	msaaLastSamples = 1;
	msaaLastSeeded = false;
	msaaLastDepthResolved = false;
	msaaSubviewDrew = false;
	msaaSubviewRect.Clear();
	// ---- END TRACK J ----
	msaaDepthOnlyEligible = false;
	hdrDepthOnlyEligible = false;
	swapchainNeedsBlit = false;
	hiZCleared = false;
	hiZForceAllMips = false;
	shadowCacheDirectSampleView = false;
	shadowCacheAtlasViewTex = nullptr;
	shadowAtlasClearedTex = nullptr;
	taaResolvedThisView = false;
	ssSceneCopyBound = false;
	// ---- END TRACK J ----
	portalSkyCaptured = false;		// TRACK K ( review K-b, stage 2, 4 )
	portalSkyValid = false;
	portalSkyStage = false;
	glowGateView = false;		// WP-J21: set for each view where it binds _hdr
	glowMaskWritten = false;
	msaaGlowMaskCleared = false;
	glowMaskCleared = false;
	glowMaskRect.Clear();
	ssrColorPrebuiltMips = 0;
	ssrColorCapturedPreTrans = false;
	pprPrevCapturedPreTrans = false;
	froxelFogAppliedThisView = false;
	prevFillGbufferSvc = -1;
	froxelGlowView = false;		// WP-J21: set by the fog's apply
	froxelNoGlowVolume = NULL;
	viewHistoryCut = false;
	froxelFogTranslucent = false;	// TRACK V ( V5 )
	froxelFogLightsTaken = false;	// TRACK V ( V5 )

	// ---- TRACK T ( WP-T1 ) ----
	softParticleDepthValid = false;
	alphaTestExtParmsDirty = false;
	// ---- END TRACK T ----
	// ---- MS ( S-b1 EXT ) ----
	shadingExtView = false;
	shadingDefView = false;
	// ---- END MS ----
	// ---- WP-RETRO ( Wave 1A ) ----
	shadingRetroView = false;
	// ---- END WP-RETRO ----
	// ---- WP-PPR0..2 ( Wave 3C ) ----
	pprOpaqueView = false;
	pprWantPrevColor = false;
	pprFallbackWantPrevFrames = 0;
	pprTranslucentView = false;
	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	// ---- END WP-PPR0..2 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ) ----
	sssProfilesBuffer = nullptr;
	sssDummyBuffer = nullptr;
	sssViewMaterials.Clear();
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-RR10 ----
	entityWoundsBuffer = nullptr;
	entityWoundsDummyBuffer = nullptr;
	entityWoundsBufferCap = 0;
	// ---- END WP-RR10 ----

	currentVertexBuffer = nullptr;
	currentIndexBuffer = nullptr;
	currentJointBuffer = nullptr;
	currentVertexOffset = 0;
	currentIndexOffset = 0;
	currentIndexFormat = nvrhi::Format::R16_UINT;
	currentJointOffset = 0;
	memset( &lastPipelineKey, 0, sizeof( lastPipelineKey ) );
	lastPipelineKeyValid = false;
	baseInteractionLfParms.Zero();
	interactionLfParmsModified = false;
	fastPathSpecMod.Zero();

	memset( &glConfig, 0, sizeof( glConfig ) );

	glConfig.uniformBufferOffsetAlignment = 256;
}

/*
=============
idRenderBackend::~idRenderBackend
=============
*/
idRenderBackend::~idRenderBackend()
{

}

/*
====================
R_MakeStereoRenderImage
====================
*/
static void R_MakeStereoRenderImage( idImage* image )
{
	idImageOpts	opts;
	opts.width = renderSystem->GetWidth();
	opts.height = renderSystem->GetHeight();
	opts.numLevels = 1;
	opts.format = FMT_RGBA8;
	image->AllocImage( opts, TF_LINEAR, TR_CLAMP );
}

/*
====================
idRenderBackend::StereoRenderExecuteBackEndCommands

Renders the draw list twice, with slight modifications for left eye / right eye
====================
*/
void idRenderBackend::StereoRenderExecuteBackEndCommands( const emptyCommand_t* const allCmds )
{
}

void idRenderBackend::ImGui_RenderDrawLists( ImDrawData* draw_data )
{
	if( draw_data->CmdListsCount == 0 )
	{
		// Nothing to do.
		return;
	}

	tr.guiModel->EmitImGui( draw_data );
}

/*
====================
idRenderBackend::ResizeImages
====================
*/
void idRenderBackend::ResizeImages()
{
	glimpParms_t parms;

	parms.width = glConfig.nativeScreenWidth;
	parms.height = glConfig.nativeScreenHeight;
	parms.multiSamples = glConfig.multisamples;

	deviceManager->UpdateWindowSize( parms );
}

int idRenderBackend::GetNumRenderPrograms()
{
	return renderProgManager.renderProgs.Num();
}

idStr idRenderBackend::GetRenderProgramId( int index )
{
	if( index < 0 || index >= renderProgManager.renderProgs.Num() )
	{
		return "";
	}
	const auto& prog = renderProgManager.renderProgs[index];
	idStr id = prog.name;
	if( prog.vertexShaderIndex >= 0 && prog.vertexShaderIndex < renderProgManager.shaders.Num() )
	{
		id += "|v:";
		id += renderProgManager.shaders[prog.vertexShaderIndex].name;
		id += renderProgManager.shaders[prog.vertexShaderIndex].nameOutSuffix;
	}
	if( prog.fragmentShaderIndex >= 0 && prog.fragmentShaderIndex < renderProgManager.shaders.Num() )
	{
		id += "|f:";
		id += renderProgManager.shaders[prog.fragmentShaderIndex].name;
		id += renderProgManager.shaders[prog.fragmentShaderIndex].nameOutSuffix;
	}
	id += va( "|%d", ( int )prog.bindingLayoutType );
	return id;
}

void idRenderBackend::ResetPipelineCache()
{
	lastPipelineKeyValid = false;
	pipelineCache.Clear();
	commonPasses.ResetPipelines();
	// ---- TRACK S: the shadow cache's copy pipeline holds the old shaders too ----
	ShadowCacheClearCaches();
	// ---- END TRACK S ----
	// ---- TRACK J ( WP-J17 ): and MSAA's resolve and copy ( reloadShaders; found and made again at their next use ) ----
	MsaaClearCaches();
	ObjMvClearCaches();
	ReleaseDepthInstanceBuffers();
	// ---- END TRACK J ----
	// ---- TRACK F: and the heatmap's; DBG_LightLists makes them again at its next use ----
	lightListHeatmapVS = nullptr;
	lightListHeatmapPS = nullptr;
	lightListHeatmapPipeline = nullptr;
	lightDiffVS = nullptr;
	lightDiffPS = nullptr;
	lightDiffShowPipeline = nullptr;
	lightDiffReducePipeline = nullptr;
	// ---- END TRACK F ----
	// ---- TRACK J ( WP-J29, review 16 ): and the light sets' mix ( RenderWorld_lightsets.cpp ), found again at its next use ----
	extern void R_LightSetsResetPrograms();
	R_LightSetsResetPrograms();
	// ---- END TRACK J ----
	if( hiZGenPass )
	{
		delete hiZGenPass;
		hiZGenPass = nullptr;
	}
	hiZCleared = false;
	if( gtaoPass )
	{
		delete gtaoPass;
		gtaoPass = nullptr;
	}
	aoDumpStaging = nullptr;
	aoDumpFrame = -1;
	aoDumpIsRGBA8 = false;
	decalNormalsScratch = nullptr;
	if( volumetricFogPass )
	{
		delete volumetricFogPass;
		volumetricFogPass = nullptr;
	}
	froxelVolume = froxelDummyVolume;
	froxelNoGlowVolume = NULL;
	froxelGlowView = false;
	if( lightFroxelPass )
	{
		lightFroxelPass->ResetPipelines();
	}
	if( bloomPass )
	{
		delete bloomPass;
		bloomPass = nullptr;
	}
	if( toneMapPass )
	{
		delete toneMapPass;
		toneMapPass = nullptr;
	}
	if( taaPass )
	{
		delete taaPass;
		taaPass = nullptr;
	}
	if( supersamplePass )
	{
		delete supersamplePass;
		supersamplePass = nullptr;
	}
	pprOpaqueView = false;
	pprWantPrevColor = false;
	pprFallbackWantPrevFrames = 0;
	ssrLastMainTrFrame = -1;
	pprTranslucentView = false;
	pprTranslucentReady = false;
	pprCapturedSceneColor = NULL;
	if( pprPass )
	{
		delete pprPass;
		pprPass = nullptr;
	}
	refractSceneTex = nullptr;
	refractFrostTex = nullptr;
	refractPassDrew = false;
	glassSavedViewParmsValid = false;
	if( frostPass )
	{
		delete frostPass;
		frostPass = nullptr;
	}
	hiZValidThisView = false;
	avboitRanThisView = false;
	avboitDistortionValid = false;
	avboitDistortionParms.Zero();
	if( avboitPass )
	{
		delete avboitPass;
		avboitPass = nullptr;
	}
	// ---- WP-SPRITE-FX ( Stage 4 ) ----
	if( fxVolumePass )
	{
		delete fxVolumePass;
		fxVolumePass = nullptr;
	}
	// ---- END WP-SPRITE-FX ----
	// ---- GX6 ----
	if( fractalMaterialPass )
	{
		delete fractalMaterialPass;
		fractalMaterialPass = nullptr;
	}
	// ---- END GX6 ----
	// ---- GX1 ----
	if( clothPass )
	{
		delete clothPass;
		clothPass = nullptr;
	}
	// ---- END GX1 ----
	SsrRtClearSsrCache();
	if( ssrPass )
	{
		delete ssrPass;
		ssrPass = nullptr;
	}
	if( ssrRtPass )
	{
		ssrRtPass->ResetPipelines();
	}
	ssrBloodChain = NULL;
	ssrBloodChainLast = NULL;
	bloodViewCached = NULL;
	bloodPrevClipComputed = false;
	bloodPrevClipIsPreTrans = false;
	portalSkyCaptured = false;
	portalSkyValid = false;
	ssBloomView = false;
	ssBloomMask = NULL;
	ssBloomDepth = NULL;
	DropBindingSets();
}

/*
==================
idRenderBackend::RB_UploadSssProfiles

WP-SSS0 ( Wave 4B ): lazily creates the 64x64B SssProfiles SSBO (t27) and uploads unique subsurface
profiles used in the active 3D view (0 B / 0 us when no MF_SSS surface is visible or both cvars are 0).
==================
*/
nvrhi::IBuffer* idRenderBackend::GetSssProfileBuffer()
{
	if( sssProfilesBuffer != nullptr )
	{
		return sssProfilesBuffer.Get();
	}
	assert( sssDummyBuffer != nullptr );
	return sssDummyBuffer.Get();
}

void idRenderBackend::RB_UploadSssProfiles( const viewDef_t* _viewDef )
{
	sssViewMaterials.Clear();
	if( _viewDef == NULL || !_viewDef->hasSssSurfaces || ( !r_sss.GetBool() && !r_transmission.GetBool() ) )
	{
		return;
	}

	if( sssProfilesBuffer == nullptr )
	{
		nvrhi::BufferDesc desc;
		desc.byteSize = ( uint64_t )MAX_SSS_PROFILES * sizeof( sssProfile_t );
		desc.structStride = sizeof( sssProfile_t );
		desc.debugName = "SssProfiles";
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		sssProfilesBuffer = deviceManager->GetDevice()->createBuffer( desc );
	}

	sssProfile_t profiles[MAX_SSS_PROFILES];
	memset( profiles, 0, sizeof( profiles ) );
	sssViewMaterials.Append( NULL );		// slot 0: inactive sentinel; 1-based IDs live in 1..63

	if( r_sss.GetBool() && _viewDef->drawSurfs != NULL && _viewDef->numDrawSurfs > 0 )
	{
		for( int i = 0; i < _viewDef->numDrawSurfs; i++ )
		{
			const drawSurf_t* surf = _viewDef->drawSurfs[i];
			if( surf == NULL || surf->material == NULL )
			{
				continue;
			}
			const idMaterial* mat = surf->material;
			if( !mat->HasSubsurface() )
			{
				continue;
			}
			bool found = false;
			for( int k = 1; k < sssViewMaterials.Num(); k++ )
			{
				if( sssViewMaterials[k] == mat )
				{
					found = true;
					break;
				}
			}
			if( !found )
			{
				if( sssViewMaterials.Num() < MAX_SSS_PROFILES )
				{
					profiles[sssViewMaterials.Num()] = mat->GetSssProfile();
					sssViewMaterials.Append( mat );
				}
				else
				{
					static bool warnedOverflow = false;
					if( !warnedOverflow )
					{
						warnedOverflow = true;
						common->Warning( "RB_UploadSssProfiles: more than %d distinct subsurface materials in view; excess fall back", MAX_SSS_PROFILES - 1 );
					}
					break;
				}
			}
		}
	}

	commandList->writeBuffer( sssProfilesBuffer, profiles, sizeof( profiles ) );
}

/*
==================
idRenderBackend::GetEntityWoundsBuffer / RB_UploadEntityWounds

WP-RR10 ( RR-D6 ): maintains the persistent per-view StructuredBuffer<gpuWoundRecord_t> (t37, Set 0)
and its 1-slot inactive dummy fallback. Uploaded ONCE per 3D view before FillDepthBufferFast and
ShadowAtlasPass (outside any render pass so Vulkan validation stays 100% clean).
==================
*/
nvrhi::IBuffer* idRenderBackend::GetEntityWoundsBuffer()
{
	if( entityWoundsBuffer != nullptr )
	{
		return entityWoundsBuffer.Get();
	}
	// entityWoundsDummyBuffer is eagerly created and uploaded in idRenderBackend::Init()
	// outside any render pass so this draw-time lookup NEVER issues writeBuffer() mid-pass.
	assert( entityWoundsDummyBuffer != nullptr );
	return entityWoundsDummyBuffer.Get();
}

void idRenderBackend::RB_UploadEntityWounds( const viewDef_t* _viewDef )
{
	bool wrote = false;
	if( entityWoundsDummyBuffer == nullptr )
	{
		nvrhi::BufferDesc desc;
		desc.byteSize = sizeof( gpuWoundRecord_t );
		desc.structStride = sizeof( gpuWoundRecord_t );
		desc.debugName = "EntityWoundsDummy";
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		entityWoundsDummyBuffer = deviceManager->GetDevice()->createBuffer( desc );
		const gpuWoundRecord_t inactive = R_MakeInactiveWoundRecord();
		commandList->writeBuffer( entityWoundsDummyBuffer, &inactive, sizeof( inactive ) );
		wrote = true;
	}

	if( _viewDef != NULL && _viewDef->woundRecords != NULL && _viewDef->numWoundRecords > 1 && r_woundCutouts.GetBool() )
	{
		const int needed = _viewDef->numWoundRecords;
		if( entityWoundsBuffer == nullptr || needed > entityWoundsBufferCap )
		{
			if( entityWoundsBuffer != nullptr )
			{
				bindingCache.EraseReferencing( entityWoundsBuffer.Get() );
				if( currentBindingSets.Num() > 0 )
				{
					currentBindingSets[0] = nullptr;
				}
			}
			const int newCap = idMath::CeilPowerOfTwo( Max( needed, 32 ) );
			nvrhi::BufferDesc desc;
			desc.byteSize = static_cast<uint64_t>( newCap ) * sizeof( gpuWoundRecord_t );
			desc.structStride = sizeof( gpuWoundRecord_t );
			desc.debugName = "EntityWounds";
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			entityWoundsBuffer = deviceManager->GetDevice()->createBuffer( desc );
			entityWoundsBufferCap = newCap;
		}
		commandList->writeBuffer( entityWoundsBuffer, _viewDef->woundRecords, static_cast<size_t>( needed ) * sizeof( gpuWoundRecord_t ) );
		wrote = true;
	}

	if( wrote )
	{
		ResetGraphicsStateCache();
	}
}

void idRenderBackend::SsrRtInvalidateWorld( const idRenderWorldLocal* world )
{
	SsrRtPass::QueueInvalidateWorld( world );
}

void idRenderBackend::SsrRtInvalidateImages()
{
	SsrRtPass::QueueInvalidateImages();
}

extern void R_SsrRtPublish();

void idRenderBackend::SsrRtFlushImagesNow()
{
	SsrRtPass::QueueInvalidateImages();
	if( ssrRtPass != nullptr )
	{
		ssrRtPass->InvalidateImages( false );
	}
	R_SsrRtPublish();
}

void idRenderBackend::SsrRtInvalidateModel( uint64 modelId, uint32 geomGen )
{
	SsrRtPass::QueueInvalidateModel( modelId, geomGen );
}

void idRenderBackend::SsrRtClearSsrCache()
{
	if( ssrRtPass != nullptr )
	{
		ssrRtPass->ClearSsrSetCache( false );
	}
}

