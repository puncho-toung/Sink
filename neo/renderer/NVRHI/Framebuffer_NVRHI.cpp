/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2014-2022 Robert Beckebans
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
#include "../Framebuffer.h"

#include "sys/DeviceManager.h"

extern DeviceManager* deviceManager;

static void R_ListFramebuffers_f( const idCmdArgs& args )
{
	// TODO
}

Framebuffer::Framebuffer( const char* name, int w, int h )
	: fboName( name )
	, frameBuffer( 0 )
	, colorFormat( 0 )
	, depthBuffer( 0 )
	, depthFormat( 0 )
	, stencilFormat( 0 )
	, stencilBuffer( 0 )
	, width( w )
	, height( h )
	, msaaSamples( false )
{
	framebuffers.Append( this );
}

Framebuffer::Framebuffer( const char* name, const nvrhi::FramebufferDesc& desc )
	: fboName( name )
	, frameBuffer( 0 )
	, colorFormat( 0 )
	, depthBuffer( 0 )
	, depthFormat( 0 )
	, stencilFormat( 0 )
	, stencilBuffer( 0 )
	, msaaSamples( false )
{
	framebuffers.Append( this );
	apiObject = deviceManager->GetDevice()->createFramebuffer( desc );
	width = apiObject->getFramebufferInfo().width;
	height = apiObject->getFramebufferInfo().height;
}

Framebuffer::~Framebuffer()
{
	apiObject.Reset();
}

void Framebuffer::Init()
{
	cmdSystem->AddCommand( "listFramebuffers", R_ListFramebuffers_f, CMD_FL_RENDERER, "lists framebuffers" );

	// HDR
	ResizeFramebuffers();
}

void Framebuffer::CheckFramebuffers()
{
	//int screenWidth = renderSystem->GetWidth();
	//int screenHeight = renderSystem->GetHeight();
}

// ---- TRACK J ( WP-J32 ): _ldr's own depth above factor 1 ( ResizeFramebuffers ); none at factor 1 ----
static nvrhi::TextureHandle ldrDepthTexture;

// ---- TRACK J ( WP-J17 ): MSAA's targets ( ResizeFramebuffers ): none at a count of 1 ----
static nvrhi::TextureHandle msaaColorTexture;
static nvrhi::TextureHandle msaaDepthTexture;
static nvrhi::TextureHandle msaaGlowTexture;

static void R_MsaaRelease()
{
	msaaColorTexture = nullptr;
	msaaDepthTexture = nullptr;
	msaaGlowTexture = nullptr;
	globalFramebuffers.msaaFBO = NULL;		// the framebuffers are deleted with the framebuffer list
	globalFramebuffers.msaaDepthFBO = NULL;
	globalFramebuffers.msaaGlowFBO = NULL;
	globalFramebuffers.msaaColorFBO = NULL;
	for( int i = 0; i < 2; i++ )
	{
		globalFramebuffers.msaaResolveFBO[i] = NULL;
	}
	globalFramebuffers.msaaColor = NULL;
	globalFramebuffers.msaaDepth = NULL;
	globalFramebuffers.msaaGlowMask = NULL;
	globalFramebuffers.msaaSamples = 1;
}

// a multisampled twin of a single-sampled target: its format, size and first state, one level, no UAV
static nvrhi::TextureHandle R_MsaaTwin( nvrhi::ITexture* single, const int samples, const char* name )
{
	if( single == NULL )
	{
		return nullptr;
	}
	nvrhi::TextureDesc desc = single->getDesc();
	desc.dimension = nvrhi::TextureDimension::Texture2DMS;
	desc.sampleCount = samples;
	desc.sampleQuality = 0;
	desc.mipLevels = 1;
	desc.arraySize = 1;
	desc.isUAV = false;
	desc.debugName = name;
	return deviceManager->GetDevice()->createTexture( desc );
}

// MSAA's targets for the held count, made after the single-sampled images and their framebuffers; never above factor 1
// ( the methods exclude it: supersampling acts at r_antiAliasing 1, MSAA at 3 and 4 ). The count was already lowered to what
// the device reports it makes for these formats ( DeviceManager::GetMsaaSampleMask, before anything is allocated ); the twins
// go through NVRHI's own createTexture, so an allocation that fails anyway comes back empty inside the soft errors, none is
// made, the main view draws single-sampled and the console says so
static void R_MsaaMake()
{
	R_MsaaRelease();
	const int samples = R_MsaaHeldSamples();
	R_MsaaTargetsMade( samples );
	int quarters;
	bool taa;
	R_SupersampleHeld( quarters, taa );
	if( samples <= 1 || quarters > 4 )
	{
		return;
	}

	DefaultMessageCallback::GetInstance().BeginSoftErrors();
	msaaColorTexture = R_MsaaTwin( globalImages->currentRenderHDRImage->GetTextureHandle(), samples, "_msaaColor" );
	msaaDepthTexture = R_MsaaTwin( globalImages->currentDepthImage->GetTextureHandle(), samples, "_msaaDepth" );
	if( globalFramebuffers.hdrGlowFBO != NULL )
	{
		msaaGlowTexture = R_MsaaTwin( globalImages->glowMaskImage->GetTextureHandle(), samples, "_msaaGlowMask" );
	}
	DefaultMessageCallback::GetInstance().EndSoftErrors();
	if( !msaaColorTexture || !msaaDepthTexture || ( globalFramebuffers.hdrGlowFBO != NULL && !msaaGlowTexture ) )
	{
		common->Warning( "MSAA: the graphics card could not make the %d-sample targets; the main view draws single-sampled", samples );
		R_MsaaRelease();
		return;
	}

	globalFramebuffers.msaaFBO = new Framebuffer( "_msaa",
			nvrhi::FramebufferDesc()
			.addColorAttachment( msaaColorTexture )
			.setDepthAttachment( msaaDepthTexture ) );
	globalFramebuffers.msaaDepthFBO = new Framebuffer( "_msaaDepth",
			nvrhi::FramebufferDesc()
			.setDepthAttachment( msaaDepthTexture ) );
	globalFramebuffers.msaaColorFBO = new Framebuffer( "_msaaColor",
			nvrhi::FramebufferDesc()
			.addColorAttachment( msaaColorTexture ) );
	if( msaaGlowTexture )
	{
		globalFramebuffers.msaaGlowFBO = new Framebuffer( "_msaaGlow",
				nvrhi::FramebufferDesc()
				.addColorAttachment( msaaColorTexture )
				.addColorAttachment( msaaGlowTexture )
				.setDepthAttachment( msaaDepthTexture ) );
	}

	// the colour resolve's targets: the frame, and the frame with the glow mask where that is multisampled
	for( int i = 0; i < 2; i++ )
	{
		if( i == 1 && !msaaGlowTexture )
		{
			continue;
		}
		nvrhi::FramebufferDesc desc;
		desc.addColorAttachment( globalImages->currentRenderHDRImage->GetTextureHandle() );
		if( i == 1 )
		{
			desc.addColorAttachment( globalImages->glowMaskImage->GetTextureHandle() );
		}
		globalFramebuffers.msaaResolveFBO[i] = new Framebuffer( va( "_msaaResolve%d", i ), desc );
	}

	globalFramebuffers.msaaColor = msaaColorTexture;
	globalFramebuffers.msaaDepth = msaaDepthTexture;
	globalFramebuffers.msaaGlowMask = msaaGlowTexture;
	globalFramebuffers.msaaSamples = samples;
	common->Printf( "MSAA: %d-sample targets, %d x %d\n", samples, msaaColorTexture->getDesc().width, msaaColorTexture->getDesc().height );
}
// ---- END TRACK J ----

// The scene's copy of the screen at the render size ( 00-PROPOSAL.md, 2.7 ): a scaled view's copies for reflections and
// the post process go into it, whole image to whole image, and _currentRender binds it from the copy to the view's end
// ( idRenderBackend::SetCurrentImage ). An image of the back end's own, outside the image manager's list ( which stays
// factor 1's ), made at the first copy that needs it, so a map with no reader pays nothing; its texture is purged with
// the images it is sized by, the object kept until Shutdown so no pointer to it dangles
static bool R_SupersampleFreeSceneCopy( const bool deleteImage )
{
	idImage* image = globalFramebuffers.sceneCopyImage;
	globalFramebuffers.sceneCopyFBO = NULL;		// deleted with the framebuffer list
	if( image == NULL )
	{
		return false;
	}
	R_ForgetBoundImage( image );
	if( deleteImage )
	{
		delete image;
		globalFramebuffers.sceneCopyImage = NULL;
	}
	else
	{
		image->PurgeImage();
	}
	return true;
}

Framebuffer* R_SupersampleSceneCopy()
{
	if( globalFramebuffers.sceneCopyFBO != NULL )
	{
		return globalFramebuffers.sceneCopyFBO;
	}
	int quarters;
	bool taa;
	R_SupersampleHeld( quarters, taa );
	if( quarters <= 4 )
	{
		return NULL;
	}
	if( globalFramebuffers.sceneCopyImage == NULL )
	{
		globalFramebuffers.sceneCopyImage = new idImage( "_currentRenderScene" );
		globalFramebuffers.sceneCopyImage->DeferredPurgeImage();		// made here, never loaded from a file
	}
	int width, height;
	R_SupersampleImageSize( false, width, height );
	// _currentRender's form ( R_HDR_RGBA16FImage_ResNative ) at the render size
	globalFramebuffers.sceneCopyImage->GenerateImage( NULL, width, height, TF_NEAREST, TR_CLAMP, TD_RGBA16F, nullptr, true );
	if( !globalFramebuffers.sceneCopyImage->GetTextureHandle() )
	{
		return NULL;
	}
	globalFramebuffers.sceneCopyFBO = new Framebuffer( "_sceneCopy",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalFramebuffers.sceneCopyImage->GetTextureHandle() ) );
	return globalFramebuffers.sceneCopyFBO;
}
// ---- END TRACK J ----

// ---- TRACK K ( review K-b, stage 2, 4 ): the portal sky's own picture. PlayerView captures the sky view into it
// ( CaptureRenderToImage( "_portalSkyRender" ), CopyRender ), and a portal-sky stage that maps _currentRender binds it
// ( idRenderBackend::SetCurrentImage ) in the frame it was captured, black in any other. _currentRender's form ( its size and
// format, R_HDR_RGBA16FImage_ResNative ), so the sky's picture is the one the capture into _currentRender gave. Made at the
// first capture, so a map without a portal sky pays nothing; the object kept until Shutdown so no pointer to it dangles ----
static void R_LazyCaptureFree( Framebuffer*& fbo, idImage*& image, idImage** aliasPtr, const bool deleteImage )
{
	fbo = NULL;		// deleted with the framebuffer list, or here
	if( image == NULL )
	{
		return;
	}
	R_ForgetBoundImage( image );
	if( deleteImage )
	{
		delete image;
		image = NULL;
		if( aliasPtr != NULL )
		{
			*aliasPtr = NULL;
		}
	}
	else
	{
		image->PurgeImage();
	}
}

static Framebuffer* R_LazyCaptureFBO( Framebuffer*& fbo, idImage*& image, idImage** aliasPtr,
		const char* imageName, const char* fboName, int width, int height,
		textureFilter_t filter, textureUsage_t usage )
{
	if( fbo != NULL )
	{
		return fbo;
	}
	if( image == NULL )
	{
		image = new idImage( imageName );
		image->DeferredPurgeImage();		// made here, never loaded from a file
	}
	if( aliasPtr != NULL )
	{
		*aliasPtr = image;
	}
	image->GenerateImage( NULL, width, height, filter, TR_CLAMP, usage, nullptr, true );
	if( !image->GetTextureHandle() )
	{
		return NULL;
	}
	fbo = new Framebuffer( fboName,
			nvrhi::FramebufferDesc()
			.addColorAttachment( image->GetTextureHandle() ) );
	return fbo;
}

void R_PortalSkyFree( const bool deleteImage )
{
	R_LazyCaptureFree( globalFramebuffers.portalSkyFBO, globalFramebuffers.portalSkyImage, NULL, deleteImage );
}

Framebuffer* R_PortalSkyCopy()
{
	return R_LazyCaptureFBO( globalFramebuffers.portalSkyFBO, globalFramebuffers.portalSkyImage, NULL,
			"_portalSkyRender", "_portalSky", renderSystem->GetWidth(), renderSystem->GetHeight(),
			TF_NEAREST, TD_RGBA16F );
}

void R_SmaaBlendFree( const bool deleteImage )
{
	R_LazyCaptureFree( globalFramebuffers.smaaBlendFBO, globalFramebuffers.smaaBlendImage, &globalImages->smaaBlendImage, deleteImage );
}

Framebuffer* R_SmaaBlendFBO()
{
	return R_LazyCaptureFBO( globalFramebuffers.smaaBlendFBO, globalFramebuffers.smaaBlendImage, &globalImages->smaaBlendImage,
			"_smaaBlend", "_smaaBlend", renderSystem->GetWidth(), renderSystem->GetHeight(),
			TF_LINEAR, TD_LOOKUP_TABLE_RGBA );
}

void Framebuffer::ReleaseSmaaBlend()
{
	Framebuffer* fbo = globalFramebuffers.smaaBlendFBO;
	idImage* img = globalFramebuffers.smaaBlendImage;
	if( fbo == NULL && ( img == NULL || !img->GetTextureHandle() ) )
	{
		return;
	}

	if( fbo != NULL )
	{
		if( backEnd.currentFrameBuffer == fbo )
		{
			backEnd.currentFrameBuffer = NULL;
			backEnd.currentPipeline = nullptr;
		}
		if( backEnd.lastFrameBuffer == fbo )
		{
			backEnd.lastFrameBuffer = NULL;
		}
		framebuffers.Remove( fbo );
		delete fbo;
		globalFramebuffers.smaaBlendFBO = NULL;
	}

	backEnd.pipelineCache.Clear( true );
	backEnd.DropBindingSets();
	R_SmaaBlendFree( false );
}
// ---- TRACK K end ----

// ---- Package 1 (Item 5): dynamic capture target cache for CopyRender (remoteRenderMap, mirrorRenderMap, xrayRenderMap) ----
struct captureTargetEntry_t
{
	idImage*					image;
	nvrhi::ITexture*			texture;
	nvrhi::FramebufferHandle	fb;
};

static idList< captureTargetEntry_t > captureTargetCache;

static void R_CaptureTargetsFree()
{
	captureTargetCache.Clear();
}

nvrhi::IFramebuffer* Framebuffer::CaptureTargetFBO( idImage* image, int width, int height, bool linearHdr )
{
	if( image == NULL || width < 1 || height < 1 )
	{
		return NULL;
	}

	const nvrhi::Format expectedFormat = linearHdr ? nvrhi::Format::RGBA16_FLOAT : nvrhi::Format::RGBA8_UNORM;
	const textureUsage_t expectedUsage = linearHdr ? TD_RGBA16F : TD_LOOKUP_TABLE_RGBA;

	nvrhi::ITexture* tex = image->GetTextureHandle().Get();
	bool valid = ( tex != NULL );
	if( valid )
	{
		const nvrhi::TextureDesc& desc = tex->getDesc();
		valid = desc.isRenderTarget
				&& ( int )desc.width == width
				&& ( int )desc.height == height
				&& desc.mipLevels == 1
				&& desc.sampleCount == 1
				&& desc.format == expectedFormat;
	}

	if( !valid )
	{
		R_ForgetBoundImage( image );
		for( int i = captureTargetCache.Num() - 1; i >= 0; i-- )
		{
			if( captureTargetCache[i].image == image )
			{
				captureTargetCache.RemoveIndex( i );
			}
		}
		image->PurgeImage();
		image->DeferredPurgeImage();
		image->opts.format = FMT_NONE;
		image->opts.colorFormat = CFM_DEFAULT;
		image->GenerateImage( NULL, width, height, TF_LINEAR, TR_CLAMP, expectedUsage, nullptr, true, false, 1 );
		backEnd.ResetGraphicsStateCache();
		tex = image->GetTextureHandle().Get();
		if( tex == NULL )
		{
			return NULL;
		}
	}

	for( int i = 0; i < captureTargetCache.Num(); i++ )
	{
		if( captureTargetCache[i].image == image )
		{
			if( captureTargetCache[i].texture == tex && captureTargetCache[i].fb )
			{
				return captureTargetCache[i].fb.Get();
			}
			captureTargetCache[i].texture = tex;
			captureTargetCache[i].fb = deviceManager->GetDevice()->createFramebuffer(
				nvrhi::FramebufferDesc().addColorAttachment( tex ) );
			return captureTargetCache[i].fb.Get();
		}
	}

	captureTargetEntry_t entry;
	entry.image = image;
	entry.texture = tex;
	entry.fb = deviceManager->GetDevice()->createFramebuffer(
		nvrhi::FramebufferDesc().addColorAttachment( tex ) );
	captureTargetCache.Append( entry );
	return entry.fb.Get();
}

void Framebuffer::ReleaseCaptureTarget( idImage* image, bool purgeImage, bool dropBindings )
{
	if( image == NULL )
	{
		return;
	}

	bool removed = false;
	for( int i = captureTargetCache.Num() - 1; i >= 0; i-- )
	{
		if( captureTargetCache[i].image == image )
		{
			captureTargetCache.RemoveIndex( i );
			removed = true;
		}
	}

	const bool hadTexture = ( image->GetTextureID() != NULL ) || image->IsLoaded();
	if( !removed && !hadTexture )
	{
		return;
	}

	R_ForgetBoundImage( image );
	if( purgeImage )
	{
		image->PurgeImage();
		image->DeferredPurgeImage();
		image->opts.format = FMT_NONE;
		image->opts.colorFormat = CFM_DEFAULT;
	}
	if( dropBindings )
	{
		backEnd.DropBindingSets();
	}
}

void Framebuffer::Shutdown()
{
	R_CaptureTargetsFree();
	globalFramebuffers.taaMotionVectorsFBO = nullptr;
	globalFramebuffers.taaMotionVectorsDepthFBO = nullptr;
	framebuffers.DeleteContents( true );
	globalFramebuffers.swapFramebuffers.Clear();
	globalFramebuffers.ldrFBO = NULL;
	globalFramebuffers.hdrFBO = NULL;
	globalFramebuffers.hdrDepthFBO = NULL;
	globalFramebuffers.hdrGlowFBO = NULL;
	globalFramebuffers.postProcFBO = NULL;
	globalFramebuffers.taaResolvedFBO = NULL;
	globalFramebuffers.envprobeFBO = NULL;
	globalFramebuffers.gtaoMaskFBO = NULL;
	globalFramebuffers.geometryBufferFBO = NULL;
	globalFramebuffers.guiRenderTargetFBO = NULL;
	globalFramebuffers.accumFBO = NULL;
	globalFramebuffers.shadowAtlasFBO = NULL;
	for( int i = 0; i < MAX_HIERARCHICAL_ZBUFFERS; i++ )
	{
		globalFramebuffers.csDepthFBO[i] = NULL;
	}
	for( int mip = 0; mip < MAX_SHADOWMAP_RESOLUTIONS; mip++ )
	{
		for( int arr = 0; arr < 6; arr++ )
		{
			globalFramebuffers.shadowFBO[mip][arr] = NULL;
		}
	}
	backEnd.currentFrameBuffer = NULL;
	backEnd.lastFrameBuffer = NULL;
	ldrDepthTexture = nullptr;		// TRACK J ( WP-J32 )
	// ---- TRACK J ( WP-J17 ): MSAA's targets; the count decided again when they are made next ----
	R_MsaaRelease();
	R_MsaaResetHeld();
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J32 ): the scene's copy ( its framebuffer went with the list above ); and what the images are made
	// for, decided again when they are made next ( vid_restart ) ----
	R_SupersampleFreeSceneCopy( true );
	R_SupersampleResetHeld();
	// ---- END TRACK J ----
	R_PortalSkyFree( true );		// TRACK K ( review K-b, stage 2, 4 )
	R_SmaaBlendFree( true );
}

void Framebuffer::ResizeFramebuffers( bool reloadImages )
{
	backEnd.ClearCaches();
	R_CaptureTargetsFree();

	// RB: FIXME I think allocating new Framebuffers lead to a memory leak
	framebuffers.DeleteContents( true );

	if( reloadImages )
	{
		ReloadImages();
	}

	// ---- TRACK J ( WP-J32 ): the images are made again, so TAA's history holds nothing to read: the next frame takes
	// its new frame whole, as after a camera cut. A window resize, reloadImages, vid_restart and a change of supersampling
	// all come here ( until now the history stayed marked valid across them ). The images are made for what is held; the
	// scene's copy is made again at its next first copy ----
	backEnd.prevViewsValid = false;
	R_SupersampleFreeSceneCopy( false );
	R_SupersampleImagesMade();
	// ---- END TRACK J ----
	R_PortalSkyFree( false );		// TRACK K ( review K-b, stage 2, 4 ): made again at the next capture, at the new size
	R_SmaaBlendFree( false );

	uint32_t backBufferCount = deviceManager->GetBackBufferCount();
	globalFramebuffers.swapFramebuffers.Resize( backBufferCount );
	globalFramebuffers.swapFramebuffers.SetNum( backBufferCount );

	for( uint32_t index = 0; index < backBufferCount; index++ )
	{
		globalFramebuffers.swapFramebuffers[index] = new Framebuffer(
			va( "_swapChain%d", index ),
			nvrhi::FramebufferDesc()
			.addColorAttachment( deviceManager->GetBackBuffer( index ) ) );
	}

	for( int arr = 0; arr < 6; arr++ )
	{
		for( int mip = 0; mip < MAX_SHADOWMAP_RESOLUTIONS; mip++ )
		{
			globalFramebuffers.shadowFBO[mip][arr] = new Framebuffer( va( "_shadowMap%i_%i", mip, arr ),
					nvrhi::FramebufferDesc().setDepthAttachment(
						nvrhi::FramebufferAttachment()
						.setTexture( globalImages->shadowImage[mip]->GetTextureHandle().Get() )
						.setArraySlice( arr ) ) );
		}
	}

	globalFramebuffers.shadowAtlasFBO = new Framebuffer( "_shadowAtlas",
			nvrhi::FramebufferDesc()
			.setDepthAttachment( globalImages->shadowAtlasImage->texture ) );

	// ---- TRACK J ( WP-J32 ): above factor 1 the scene's depth is at the render size, and _ldr, at the window's, gets a depth
	// of its own in the scene depth's format ( the depth convention's clear and test are keyed to the format ). At factor 1
	// it shares _currentDepth as before. Nothing drawn into _ldr in the Doom 3 mode reads the scene's depth: every view
	// clears depth first, and the tonemap draws with the depth test off ----
	ldrDepthTexture = nullptr;
	nvrhi::ITexture* ldrDepth = globalImages->currentDepthImage->texture;
	{
		int quarters;
		bool taa;
		R_SupersampleHeld( quarters, taa );
		if( quarters > 4 && ldrDepth != NULL )
		{
			nvrhi::TextureDesc depthDesc = ldrDepth->getDesc();
			depthDesc.width = renderSystem->GetWidth();
			depthDesc.height = renderSystem->GetHeight();
			depthDesc.mipLevels = 1;
			depthDesc.sampleCount = 1;
			depthDesc.debugName = "_ldrDepth";
			ldrDepthTexture = deviceManager->GetDevice()->createTexture( depthDesc );
			ldrDepth = ldrDepthTexture;
		}
	}
	// ---- END TRACK J ----

	globalFramebuffers.ldrFBO = new Framebuffer( "_ldr",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->ldrImage->texture )
			.setDepthAttachment( ldrDepth ) );

	globalFramebuffers.hdrFBO = new Framebuffer( "_hdr",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->currentRenderHDRImage->texture )
			.setDepthAttachment( globalImages->currentDepthImage->texture ) );

	globalFramebuffers.hdrDepthFBO = new Framebuffer( "_hdrDepth",
			nvrhi::FramebufferDesc()
			.setDepthAttachment( globalImages->currentDepthImage->texture ) );

	// ---- WP-J21: the frame, the glow mask as a second target and the same depth: bound for the stage loop's calls in a
	// main view under the bloom's gate, from the first emitting stage on. Not on a device whose pipelines cannot give the
	// mask its own blend state ( Vulkan's independentBlend ). WP-J17: the frame is always single-sampled; under MSAA the
	// main view's stage loops draw into the multisampled twin of this one ( _msaaGlow ) and the mask is resolved into it ----
	globalFramebuffers.hdrGlowFBO = NULL;
	if( globalImages->currentRenderHDRImage->texture->getDesc().sampleCount == 1 && deviceManager->GetIndependentBlendSupported() )
	{
		globalFramebuffers.hdrGlowFBO = new Framebuffer( "_hdrGlow",
				nvrhi::FramebufferDesc()
				.addColorAttachment( globalImages->currentRenderHDRImage->texture )
				.addColorAttachment( globalImages->glowMaskImage->texture )
				.setDepthAttachment( globalImages->currentDepthImage->texture ) );
	}
	// ---- END WP-J21 ----

	R_MsaaMake();		// TRACK J ( WP-J17 ): nothing at a count of 1

	globalFramebuffers.postProcFBO = new Framebuffer( "_postProc",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->currentRenderImage->texture ) );

	globalFramebuffers.taaMotionVectorsFBO = new Framebuffer( "_taaMotionVectors",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->taaMotionVectorsImage->texture ) );

	globalFramebuffers.taaMotionVectorsDepthFBO = nullptr;
	if( globalImages->taaMotionVectorsImage && globalImages->taaMotionVectorsImage->texture
			&& globalImages->currentDepthImage && globalImages->currentDepthImage->texture )
	{
		const nvrhi::TextureDesc& mvDesc = globalImages->taaMotionVectorsImage->texture->getDesc();
		const nvrhi::TextureDesc& depthDesc = globalImages->currentDepthImage->texture->getDesc();
		if( mvDesc.width == depthDesc.width && mvDesc.height == depthDesc.height && mvDesc.sampleCount == depthDesc.sampleCount )
		{
			globalFramebuffers.taaMotionVectorsDepthFBO = new Framebuffer( "_taaMotionVectorsDepth",
					nvrhi::FramebufferDesc()
					.addColorAttachment( globalImages->taaMotionVectorsImage->texture )
					.setDepthAttachment( globalImages->currentDepthImage->texture ) );
		}
	}

	globalFramebuffers.taaResolvedFBO = new Framebuffer( "_taaResolved",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->taaResolvedImage->texture ) );

	globalFramebuffers.envprobeFBO = new Framebuffer( "_envprobeRender",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->envprobeHDRImage->texture )
			.setDepthAttachment( globalImages->envprobeDepthImage->texture ) );

	// GTAO ( 2026-12-03 ): the exclusion mask, drawn depth-equal against the prepass
	globalFramebuffers.gtaoMaskFBO = new Framebuffer( "_gtaoMask",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->gtaoMaskImage->texture )
			.setDepthAttachment( globalImages->currentDepthImage->texture ) );

	// HIERARCHICAL Z BUFFER
	for( int i = 0; i < MAX_HIERARCHICAL_ZBUFFERS; i++ )
	{
		globalFramebuffers.csDepthFBO[i] = new Framebuffer( va( "_csz%d", i ),
				nvrhi::FramebufferDesc().addColorAttachment(
					nvrhi::FramebufferAttachment()
					.setTexture( globalImages->hierarchicalZbufferImage->texture )
					.setMipLevel( i ) ) );
	}

	globalFramebuffers.geometryBufferFBO = new Framebuffer( "_gbuffer",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->gbufferNormalsRoughnessImage->texture )
			.setDepthAttachment( globalImages->currentDepthImage->texture ) );

	// ---- TRACK J ( WP-J32 ): SMAA's _smaaInput and _smaaEdges removed; _smaaBlend is lazy in R_SmaaBlendFBO() ----

	globalFramebuffers.guiRenderTargetFBO = new Framebuffer( "_guiEdit",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->guiEdit->texture )
			.setDepthAttachment( globalImages->guiEditDepthStencilImage->texture ) );

	globalFramebuffers.accumFBO = new Framebuffer( "_accum",
			nvrhi::FramebufferDesc()
			.addColorAttachment( globalImages->accumImage->texture ) );

	Framebuffer::Unbind();
}

void Framebuffer::ReloadImages()
{
	backEnd.commandList->open();
	renderProgManager.StartFrame();
	globalImages->ldrImage->Reload( false, backEnd.commandList );
	globalImages->currentRenderImage->Reload( false, backEnd.commandList );
	globalImages->currentDepthImage->Reload( false, backEnd.commandList );
	globalImages->currentRenderHDRImage->Reload( false, backEnd.commandList );
	globalImages->ambientOcclusionImage[0]->Reload( false, backEnd.commandList );
	globalImages->hierarchicalZbufferImage->Reload( false, backEnd.commandList );
	globalImages->gtaoMaskImage->Reload( false, backEnd.commandList );		// GTAO ( 2026-12-03 )
	globalImages->gbufferNormalsRoughnessImage->Reload( false, backEnd.commandList );
	globalImages->taaMotionVectorsImage->Reload( false, backEnd.commandList );
	globalImages->taaFeedback1Image->Reload( false, backEnd.commandList );
	globalImages->taaFeedback2Image->Reload( false, backEnd.commandList );
	globalImages->taaResolvedImage->Reload( false, backEnd.commandList );
	globalImages->glowMaskImage->Reload( false, backEnd.commandList );		// WP-J21

	// ---- TRACK J ( WP-J32 ): _smaaInput's and _smaaEdges' reloads removed with SMAA; _smaaBlend is lazy ----
	// ---- END TRACK J ----

	globalImages->shadowAtlasImage->Reload( false, backEnd.commandList );
	for( int i = 0; i < MAX_SHADOWMAP_RESOLUTIONS; i++ )
	{
		globalImages->shadowImage[i]->Reload( false, backEnd.commandList );
	}
	globalImages->guiEdit->Reload( false, backEnd.commandList );
	globalImages->accumImage->Reload( false, backEnd.commandList );
	backEnd.commandList->close();
	deviceManager->GetDevice()->executeCommandList( backEnd.commandList );
	R_CaptureTargetsFree();
}

void Framebuffer::Bind()
{
	if( backEnd.currentFrameBuffer != this )
	{
		backEnd.currentPipeline = nullptr;
	}

	backEnd.lastFrameBuffer = backEnd.currentFrameBuffer;
	backEnd.currentFrameBuffer = this;
}

bool Framebuffer::IsBound()
{
	return backEnd.currentFrameBuffer == this;
}

void Framebuffer::Unbind()
{
	if( deviceManager != nullptr && deviceManager->IsHeadless() )
	{
		if( globalFramebuffers.ldrFBO != NULL )
		{
			globalFramebuffers.ldrFBO->Bind();
			return;
		}
	}
	const uint32_t currentBackBuffer = ( deviceManager != nullptr ) ? deviceManager->GetCurrentBackBufferIndex() : 0u;
	if( ( deviceManager != nullptr && !deviceManager->HasAcquiredSwapChainImage() )
		|| globalFramebuffers.swapFramebuffers.Num() == 0 || currentBackBuffer >= ( uint32_t )globalFramebuffers.swapFramebuffers.Num()
		|| globalFramebuffers.swapFramebuffers[currentBackBuffer] == NULL )
	{
		if( backEnd.currentFrameBuffer != NULL )
		{
			backEnd.currentPipeline = nullptr;
		}
		backEnd.lastFrameBuffer = backEnd.currentFrameBuffer;
		backEnd.currentFrameBuffer = NULL;
		return;
	}
	globalFramebuffers.swapFramebuffers[currentBackBuffer]->Bind();
}

bool Framebuffer::IsDefaultFramebufferActive()
{
	const uint32_t currentBackBuffer = ( deviceManager != nullptr ) ? deviceManager->GetCurrentBackBufferIndex() : 0u;
	if( ( deviceManager != nullptr && !deviceManager->HasAcquiredSwapChainImage() )
		|| globalFramebuffers.swapFramebuffers.Num() == 0 || currentBackBuffer >= ( uint32_t )globalFramebuffers.swapFramebuffers.Num()
		|| globalFramebuffers.swapFramebuffers[currentBackBuffer] == NULL )
	{
		return false;
	}
	return backEnd.currentFrameBuffer == globalFramebuffers.swapFramebuffers[currentBackBuffer];
}

Framebuffer* Framebuffer::GetActiveFramebuffer()
{
	return backEnd.currentFrameBuffer;
}

void Framebuffer::AddColorBuffer( int format, int index, int multiSamples )
{
}

void Framebuffer::AddDepthBuffer( int format, int multiSamples )
{
}

void Framebuffer::AddStencilBuffer( int format, int multiSamples )
{
}

void Framebuffer::AttachImage2D( int target, idImage* image, int index, int mipmapLod )
{
}

void Framebuffer::AttachImageDepth( int target, idImage* image )
{
}

void Framebuffer::AttachImageDepthLayer( idImage* image, int layer )
{
}

void Framebuffer::Check()
{
}

idScreenRect Framebuffer::GetViewPortInfo() const
{
	nvrhi::Viewport viewport = apiObject->getFramebufferInfo().getViewport();
	idScreenRect screenRect;
	screenRect.Clear();
	screenRect.AddPoint( viewport.minX, viewport.minY );
	screenRect.AddPoint( viewport.maxX, viewport.maxY );
	return screenRect;
}