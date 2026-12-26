/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2024 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel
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

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "RenderSystem_init_local.h"

#include "sys/DeviceManager.h"

// foresthale 2014-03-01: fixed custom screenshot resolution by doing a more direct render path
#define BUGFIXEDSCREENSHOTRESOLUTION 1
#ifdef BUGFIXEDSCREENSHOTRESOLUTION
	#include "../framework/Common_local.h"
#endif

const char* fileExten[4] = { "tga", "png", "jpg", "exr" };
const char* envDirection[6] = { "_px", "_nx", "_py", "_ny", "_pz", "_nz" };
const char* skyDirection[6] = { "_forward", "_back", "_left", "_right", "_up", "_down" };

/*
==============================================================================

						SCREEN SHOTS

==============================================================================
*/

bool R_ReadPixelsRGB8( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, const char* fullname )
{
	nvrhi::TextureDesc desc = texture->getDesc();
	nvrhi::TextureHandle tempTexture;
	nvrhi::FramebufferHandle tempFramebuffer;

	nvrhi::CommandListHandle commandList = device->createCommandList();
	commandList->open();

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->beginTrackingTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
	}

	switch( desc.format )
	{
		case nvrhi::Format::RGBA8_UNORM:
		case nvrhi::Format::SRGBA8_UNORM:
			tempTexture = texture;
			break;
		default:
			desc.format = nvrhi::Format::SRGBA8_UNORM;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;

			tempTexture = device->createTexture( desc );
			tempFramebuffer = device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( tempTexture ) );

			pPasses->BlitTexture( commandList, tempFramebuffer, texture );
	}

	nvrhi::StagingTextureHandle stagingTexture = device->createStagingTexture( desc, nvrhi::CpuAccessMode::Read );
	commandList->copyTexture( stagingTexture, nvrhi::TextureSlice(), tempTexture, nvrhi::TextureSlice() );

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->setTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
		commandList->commitBarriers();
	}

	commandList->close();
	device->executeCommandList( commandList );

	size_t rowPitch = 0;
	void* pData = device->mapStagingTexture( stagingTexture, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );

	if( !pData )
	{
		return false;
	}

	uint32_t* newData = nullptr;

	if( rowPitch != desc.width * 4 )
	{
		newData = new uint32_t[desc.width * desc.height];

		for( uint32_t row = 0; row < desc.height; row++ )
		{
			memcpy( newData + row * desc.width, static_cast<char*>( pData ) + row * rowPitch, desc.width * sizeof( uint32_t ) );
		}

		pData = newData;
	}

	byte* data = static_cast<byte*>( pData );

#if 0
	// fill with red for debugging
	for( int i = 0; i < ( desc.width * desc.height ); i++ )
	{
		data[ i * 4 + 0 ] = 255;
		data[ i * 4 + 1 ] = 0;
		data[ i * 4 + 2 ] = 0;
	}
#endif

	// fix alpha
	for( uint32_t i = 0; i < ( desc.width * desc.height ); i++ )
	{
		data[ i * 4 + 3 ] = 0xff;
	}

	// SRS - Save screen shots to fs_savepath on macOS (i.e. don't save into an app bundle's basepath)
#if defined(__APPLE__)
	R_WritePNG( fullname, static_cast<byte*>( pData ), 4, desc.width, desc.height, "fs_savepath" );
#else
	R_WritePNG( fullname, static_cast<byte*>( pData ), 4, desc.width, desc.height, "fs_basepath" );
#endif

	if( newData )
	{
		delete[] newData;
		newData = nullptr;
	}

	device->unmapStagingTexture( stagingTexture );

	return true;
}

//puncho start - concurrency TB0/RA2-06: the readback's tail is chosen once, by its caller. R_MapConvertFilterRGB16F is
// today's tail and reads neither the bake nor the clock; R_MapConvertFilterRGB16FInBake adds the bake's timers and half
// table. The bodies below take the tail as a function, so an ordinary readback makes no test for a bake
typedef bool ( *readbackTail_t )( nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture, const nvrhi::TextureDesc& desc,
								  int picWidth, int picHeight, byte** pic, bakeContext_t* bake, uint64 waitStart );

static bool R_MapConvertFilterRGB16F( nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture,
									  const nvrhi::TextureDesc& desc, int picWidth, int picHeight, byte** pic, bakeContext_t*, uint64 );
static bool R_MapConvertFilterRGB16FInBake( nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture,
		const nvrhi::TextureDesc& desc, int picWidth, int picHeight, byte** pic, bakeContext_t* bake, uint64 waitStart );
//puncho end

static bool R_ReadPixelsRGB16FWith( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, byte** pic, int picWidth, int picHeight,
									readbackTail_t tail, bakeContext_t* bake, uint64 waitStart )
{
	nvrhi::TextureDesc desc = texture->getDesc();
	nvrhi::TextureHandle tempTexture;
	nvrhi::FramebufferHandle tempFramebuffer;

#if 0
	if( desc.width != picWidth || desc.height != picHeight )
	{
		return false;
	}
#endif

	nvrhi::CommandListHandle commandList = device->createCommandList();
	commandList->open();

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->beginTrackingTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
	}

	switch( desc.format )
	{
		case nvrhi::Format::RGBA16_FLOAT:
			tempTexture = texture;
			break;
		default:
			desc.format = nvrhi::Format::RGBA16_FLOAT;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;

			tempTexture = device->createTexture( desc );
			tempFramebuffer = device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( tempTexture ) );

			pPasses->BlitTexture( commandList, tempFramebuffer, texture );
	}

	nvrhi::StagingTextureHandle stagingTexture = device->createStagingTexture( desc, nvrhi::CpuAccessMode::Read );
	commandList->copyTexture( stagingTexture, nvrhi::TextureSlice(), tempTexture, nvrhi::TextureSlice() );

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->setTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
		commandList->commitBarriers();
	}

	commandList->close();
	device->executeCommandList( commandList );

	//puncho - concurrency TB0: the tail is R_MapConvertFilterRGB16F's, token for token; one copy keeps D13 in one place
	return tail( device, stagingTexture, desc, picWidth, picHeight, pic, bake, waitStart );
}

bool R_ReadPixelsRGB16F( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, byte** pic, int picWidth, int picHeight )
{
	return R_ReadPixelsRGB16FWith( device, pPasses, texture, textureState, pic, picWidth, picHeight, R_MapConvertFilterRGB16F, NULL, 0 );
}

//puncho - concurrency TB0: a bake's readback; its wait stage starts here
bool R_ReadPixelsRGB16FInBake( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, byte** pic, int picWidth, int picHeight, bakeContext_t* bake )
{
	const uint64 waitStart = Sys_Microseconds();
	return R_ReadPixelsRGB16FWith( device, pPasses, texture, textureState, pic, picWidth, picHeight, R_MapConvertFilterRGB16FInBake, bake, waitStart );
}

//puncho - concurrency D17 (GA-05): a half with all five exponent bits set is infinity or NaN; such a pixel becomes
// black, every other pixel stays as read. The test is on the bits, since F16toF32 turns both into finite values
static int R_BlackenNonFiniteRGB16F(uint16_t* rgb, uint32_t numPixels)
{
	int blackened = 0;

	for (uint32_t i = 0; i < numPixels; i++)
	{
		uint16_t* p = rgb + i * 3;

		if ((p[0] & 0x7C00) == 0x7C00 || (p[1] & 0x7C00) == 0x7C00 || (p[2] & 0x7C00) == 0x7C00)
		{
			p[0] = 0;
			p[1] = 0;
			p[2] = 0;
			blackened++;
		}
	}

	return blackened;
}

// shared tail of R_ReadPixelsRGB16F: today's code, D13 aside
static bool R_MapConvertFilterRGB16F(nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture,
	const nvrhi::TextureDesc& desc, int picWidth, int picHeight, byte** pic, bakeContext_t*, uint64)
{
	size_t rowPitch = 0;
	void* pData = device->mapStagingTexture(stagingTexture, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);

	if (!pData)
	{
		return false;
	}

	uint16_t* newData = nullptr;

	if (rowPitch != desc.width * 8)
	{
		//puncho - concurrency D13: four values a pixel, so a row is desc.width * 4 of them ( it allocated two and
		// stepped one; not taken at today's 256-wide RGBA16F rows )
		newData = new uint16_t[desc.width * desc.height * 4];

		for (uint32_t row = 0; row < desc.height; row++)
		{
			memcpy(newData + row * desc.width * 4, static_cast<char*>(pData) + row * rowPitch, desc.width * sizeof(uint16_t) * 4);
		}

		pData = newData;
	}

	int pix = picWidth * picHeight;
	const int bufferSize = pix * 3 * 2;

	void* floatRGB16F = R_StaticAlloc(bufferSize);
	*pic = (byte*)floatRGB16F;

	// copy from RGBA16F to RGB16F
	uint16_t* data = static_cast<uint16_t*>(pData);
	uint16_t* outData = static_cast<uint16_t*>(floatRGB16F);

	for (uint32_t i = 0; i < (desc.width * desc.height); i++)
	{
		outData[i * 3 + 0] = data[i * 4 + 0];
		outData[i * 3 + 1] = data[i * 4 + 1];
		outData[i * 3 + 2] = data[i * 4 + 2];
	}

	//puncho - concurrency D17 (GA-05): bright pixels are kept; only non-finite values are set to black, pixel by
	// pixel. The depth target passes through here too and is finite
	const int nonFinite = R_BlackenNonFiniteRGB16F(outData, desc.width * desc.height);

	if (newData)
	{
		delete[] newData;
		newData = nullptr;
	}

	device->unmapStagingTexture(stagingTexture);

	return (nonFinite == 0);
}

//puncho - concurrency TB0/TB1a: the same tail inside a bake ( bake is never NULL ): the wait stage runs from waitStart to
// the end of the map ( waitStart 0: the map is not timed as a wait ), the convert stage from there to the end, and the
// scan's count of non-finite pixels goes to bake->nonFinitePixels ( D17 )
static bool R_MapConvertFilterRGB16FInBake(nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture,
	const nvrhi::TextureDesc& desc, int picWidth, int picHeight, byte** pic, bakeContext_t* bake, uint64 waitStart)
{
	size_t rowPitch = 0;
	void* pData = device->mapStagingTexture(stagingTexture, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);

	if (!pData)
	{
		return false;
	}

	const uint64 convertStart = ( waitStart != 0 ) ? R_BakeStage(bake, BAKE_STAGE_READBACK_WAIT, waitStart) : Sys_Microseconds();

	uint16_t* newData = nullptr;

	if (rowPitch != desc.width * 8)
	{
		//puncho - concurrency D13: four values a pixel, so a row is desc.width * 4 of them ( it allocated two and
		// stepped one; not taken at today's 256-wide RGBA16F rows )
		newData = new uint16_t[desc.width * desc.height * 4];

		for (uint32_t row = 0; row < desc.height; row++)
		{
			memcpy(newData + row * desc.width * 4, static_cast<char*>(pData) + row * rowPitch, desc.width * sizeof(uint16_t) * 4);
		}

		pData = newData;
	}

	int pix = picWidth * picHeight;
	const int bufferSize = pix * 3 * 2;

	void* floatRGB16F = R_StaticAlloc(bufferSize);
	*pic = (byte*)floatRGB16F;

	// copy from RGBA16F to RGB16F
	uint16_t* data = static_cast<uint16_t*>(pData);
	uint16_t* outData = static_cast<uint16_t*>(floatRGB16F);

	for (uint32_t i = 0; i < (desc.width * desc.height); i++)
	{
		outData[i * 3 + 0] = data[i * 4 + 0];
		outData[i * 3 + 1] = data[i * 4 + 1];
		outData[i * 3 + 2] = data[i * 4 + 2];
	}

	//puncho - concurrency D17 (GA-05): bright pixels are kept; only non-finite values are set to black, pixel by
	// pixel. The depth target passes through here too and is finite
	const int nonFinite = R_BlackenNonFiniteRGB16F(outData, desc.width * desc.height);
	bake->nonFinitePixels += nonFinite;

	if (newData)
	{
		delete[] newData;
		newData = nullptr;
	}

	device->unmapStagingTexture(stagingTexture);

	R_BakeStage(bake, BAKE_STAGE_READBACK_CONVERT, convertStart);	//puncho - concurrency TB0

	return (nonFinite == 0);
}

//reads the envprobe COLOUR and DEPTH targets with one command list,
//puncho - concurrency RA2-06: the tail, the bake and the wait's start come from the entry point ( see readbackTail_t )
static bool R_ReadProbeColorAndDepthRGB16FWith(nvrhi::IDevice* device, CommonRenderPasses* pPasses,
	nvrhi::ITexture* colorTexture, nvrhi::ITexture* depthTexture,
	byte** colorPic, byte** depthPic, int picWidth, int picHeight,
	readbackTail_t tail, bakeContext_t* bake, uint64 waitStart)
{
	*colorPic = NULL;
	*depthPic = NULL;

	nvrhi::CommandListHandle commandList = device->createCommandList();
	commandList->open();

	//colour source (envprobeHDRImage: RGBA16F render target -> direct copy path)
	nvrhi::TextureDesc colorDesc = colorTexture->getDesc();
	nvrhi::TextureHandle colorTemp;
	nvrhi::FramebufferHandle colorFramebuffer;

	commandList->beginTrackingTextureState(colorTexture, nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::RenderTarget);

	switch (colorDesc.format)
	{
	case nvrhi::Format::RGBA16_FLOAT:
		colorTemp = colorTexture;
		break;
	default:
		colorDesc.format = nvrhi::Format::RGBA16_FLOAT;
		colorDesc.isRenderTarget = true;
		colorDesc.initialState = nvrhi::ResourceStates::RenderTarget;
		colorDesc.keepInitialState = true;

		colorTemp = device->createTexture(colorDesc);
		colorFramebuffer = device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(colorTemp));

		pPasses->BlitTexture(commandList, colorFramebuffer, colorTexture);
	}

	nvrhi::StagingTextureHandle colorStaging = device->createStagingTexture(colorDesc, nvrhi::CpuAccessMode::Read);
	commandList->copyTexture(colorStaging, nvrhi::TextureSlice(), colorTemp, nvrhi::TextureSlice());

	commandList->setTextureState(colorTexture, nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::RenderTarget);
	commandList->commitBarriers();

	//depth source (envprobeDepthImage: depth format -> blit to RGBA16F, then copy) 
	nvrhi::TextureDesc depthDesc = depthTexture->getDesc();

	commandList->beginTrackingTextureState(depthTexture, nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::DepthWrite);

	depthDesc.format = nvrhi::Format::RGBA16_FLOAT;
	depthDesc.isRenderTarget = true;
	depthDesc.initialState = nvrhi::ResourceStates::RenderTarget;
	depthDesc.keepInitialState = true;

	nvrhi::TextureHandle depthTemp = device->createTexture(depthDesc);
	nvrhi::FramebufferHandle depthFramebuffer = device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(depthTemp));

	pPasses->BlitTexture(commandList, depthFramebuffer, depthTexture);

	nvrhi::StagingTextureHandle depthStaging = device->createStagingTexture(depthDesc, nvrhi::CpuAccessMode::Read);
	commandList->copyTexture(depthStaging, nvrhi::TextureSlice(), depthTemp, nvrhi::TextureSlice());

	commandList->setTextureState(depthTexture, nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::DepthWrite);
	commandList->commitBarriers();

	commandList->close();
	device->executeCommandList(commandList);

	bool colorOK = tail(device, colorStaging, colorDesc, picWidth, picHeight, colorPic, bake, waitStart);	// waits for the GPU
	bool depthOK = tail(device, depthStaging, depthDesc, picWidth, picHeight, depthPic, bake, 0);			// returns immediately
	(void)colorOK;																								// colour corruption is already zeroed in-buffer

	return depthOK;
}

bool R_ReadProbeColorAndDepthRGB16F(nvrhi::IDevice* device, CommonRenderPasses* pPasses,
	nvrhi::ITexture* colorTexture, nvrhi::ITexture* depthTexture,
	byte** colorPic, byte** depthPic, int picWidth, int picHeight)
{
	return R_ReadProbeColorAndDepthRGB16FWith(device, pPasses, colorTexture, depthTexture, colorPic, depthPic, picWidth, picHeight, R_MapConvertFilterRGB16F, NULL, 0);
}

//puncho - concurrency TB0: a bake's readback; its wait stage starts here
bool R_ReadProbeColorAndDepthRGB16FInBake(nvrhi::IDevice* device, CommonRenderPasses* pPasses,
	nvrhi::ITexture* colorTexture, nvrhi::ITexture* depthTexture,
	byte** colorPic, byte** depthPic, int picWidth, int picHeight, bakeContext_t* bake)
{
	const uint64 waitStart = Sys_Microseconds();
	return R_ReadProbeColorAndDepthRGB16FWith(device, pPasses, colorTexture, depthTexture, colorPic, depthPic, picWidth, picHeight, R_MapConvertFilterRGB16FInBake, bake, waitStart);
}

/*
==================
R_BakeBegin, R_BakeRestoreCaptureSwitches, R_BakeStage, R_BakeEnd

//puncho - concurrency TB0/TB1a: the context of one bake command ( bakeLightGrids, bakeEnvironmentProbes ), on the
bake's thread. A file-scope instance, not the command's stack, so that a bake an error ended leaves tr.bake pointing
at live memory. R_BakeEnd is its one cleanup ( RA2-01, RA2-02, RA2-04 ): the command calls it when it ends,
R_BakeEndAfterError when an error unwound the command, idRenderSystemLocal::Shutdown before the device goes, and
R_BakeBegin before a new bake if anything of an old one is still there.
==================
*/
static const char* bakeStageNames[BAKE_STAGE_COUNT] =
{
	"setup",
	"frontend",
	"closeout",
	"backend",
	"readback_wait",
	"readback_convert",
	"progress",
	"job_wait",
	"assemble_write",
	"reload",
	// ---- TRACK J ( WP-J34 ) ----
	"gpu_upload",
	"gpu_blur",
	"gpu_readback",
	"encode_jobs",
	"second_drawing",
	// ---- END TRACK J ----
};

// ---- TRACK J ( WP-J34 ): RenderWorld_envprobes.cpp: the GPU blur's objects, the encode jobs, the second drawing's faces ----
void R_EnvprobeBakeRelease( bool print );
// ---- END TRACK J ----

static bakeContext_t bakeContext;

// ---- TRACK J ( bake prep, the owner's ruling 12 of 2026-12-03: "Sound-driven lights: bake them at a fixed level" ): the
// level every `sound` expression takes in a bake's captures and rays ( Material.cpp, materialBakeSoundLevel ); a player's
// view keeps the sound system's amplitude. THE LEVEL IS NOT RULED: the default is lane J's proposal ( lanes/j/prep/NOTES.md ).
// Step 5: the screen passes counted in a bake's capture views ( RenderBackend.cpp ), printed by R_BakeEnd ----
idCVar r_bakeSoundLevel( "r_bakeSoundLevel", "0.5", CVAR_RENDERER | CVAR_FLOAT, "the level ( 0 to 1 ) every sound-driven light and surface takes in a bake's captures and rays; a player's view is not touched ( 0 = black, as rig bakes with no sound were )", 0.0f, 1.0f );
extern float materialBakeSoundLevel;
void R_BakeScreenPasses( bool print );		// RenderBackend.cpp: prints the counts ( print ), then clears them

float R_BakeSoundLevel()
{
	const float level = r_bakeSoundLevel.GetFloat();
	return ( level >= 0.0f ) ? Min( level, 1.0f ) : 0.0f;		// a NaN is 0 ( Neon's review, a note )
}
// ---- END TRACK J ----

// TB3a: one staging texture for each cube face, made by the first copy of a bake from the capture target's own
// description ( as R_ReadPixelsRGB16F makes one a call ) and released by R_BakeEnd; handles, so not in bakeContext_t
static nvrhi::StagingTextureHandle	bakeFaceStaging[6];
static nvrhi::TextureDesc			bakeFaceDesc;
static nvrhi::EventQueryHandle		bakeFaceQuery;		// RA2-05: set after the sixth face's copy

bakeContext_t* R_BakeBegin( bool exactHalf )
{
	if( tr.bake != NULL )
	{
		R_BakeEnd( false );
	}

	bakeContext_t* bake = &bakeContext;
	memset( bake, 0, sizeof( *bake ) );
	bake->startMicroSec = Sys_Microseconds();

	extern idCVar r_useParallelAddModels;
	extern idCVar r_useParallelAddShadows;
	extern idCVar r_useParallelAddLights;

	bake->oldJitter = r_shadowMapRandomizeJitter.GetInteger();
	bake->oldScissor = r_useScissor.GetInteger();
	bake->oldAddModels = r_useParallelAddModels.GetInteger();
	bake->oldAddShadows = r_useParallelAddShadows.GetInteger();
	bake->oldAddLights = r_useParallelAddLights.GetInteger();
	bake->oldSwapInterval = r_swapInterval.GetInteger();
	bake->oldTakingEnvprobe = tr.takingEnvprobe;
	// ---- TRACK J ( WP-J28 ) ----
	bake->bounceGain = 1.0f;
	// ---- END TRACK J ----

	// RB3-01: the context is published before anything is changed or allocated, so that from here on an error finds
	// every saved value and every allocation in it ( R_BakeEndAfterError, or the next R_BakeBegin )
	tr.bake = bake;

	// ---- TRACK J ( bake prep, ruling 12 ): sound-driven lights and surfaces at the bake's fixed level until R_BakeEnd;
	// step 5's counts from 0 ----
	materialBakeSoundLevel = R_BakeSoundLevel();
	R_BakeScreenPasses( false );
	// ---- END TRACK J ----

	// RB3-04: r_clear is a string of any length ( 'r g b' ), kept whole in storage the context owns
	const char* clearString = r_clear.GetString();
	const size_t clearBytes = strlen( clearString ) + 1;
	bake->oldClear = ( char* )Mem_Alloc( clearBytes, TAG_RENDER );
	if( bake->oldClear == NULL )
	{
		common->Error( "R_BakeBegin: out of memory for r_clear" );
	}
	memcpy( bake->oldClear, clearString, clearBytes );

	// the owner's decision ( concurrency plan, decision 2 ): a bake's shadows take no random jitter
	r_shadowMapRandomizeJitter.SetBool( false );

	if( !exactHalf )
	{
		// every pattern from F16toF32 itself, so each entry is the value the conversion it replaces returns
		bake->halfToFloat = ( float* )Mem_Alloc( 65536 * sizeof( float ), TAG_RENDER );
		if( bake->halfToFloat == NULL )
		{
			common->Error( "R_BakeBegin: out of memory for the half table" );
		}
		for( int h = 0; h < 65536; h++ )
		{
			bake->halfToFloat[h] = F16toF32( ( halfFloat_t )h );
		}
	}

	return bake;
}

// the capture's switches as they were before the bake ( it used to set them to true )
void R_BakeRestoreCaptureSwitches( const bakeContext_t* bake )
{
	extern idCVar r_useParallelAddModels;
	extern idCVar r_useParallelAddShadows;
	extern idCVar r_useParallelAddLights;

	r_useScissor.SetInteger( bake->oldScissor );
	r_useParallelAddModels.SetInteger( bake->oldAddModels );
	r_useParallelAddShadows.SetInteger( bake->oldAddShadows );
	r_useParallelAddLights.SetInteger( bake->oldAddLights );
}

uint64 R_BakeStage( bakeContext_t* bake, bakeStage_t stage, uint64 since )
{
	const uint64 now = Sys_Microseconds();
	bake->stats.us[stage] += now - since;
	return now;
}

// the copy half of R_ReadPixelsRGB16F's RGBA16F path, the same calls, into the bake's staging texture for this face
void R_CopyCaptureFaceRGB16F( nvrhi::IDevice* device, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, int face )
{
	assert( tr.bake != NULL && face >= 0 && face < 6 );
	assert( texture->getDesc().format == nvrhi::Format::RGBA16_FLOAT );

	const uint64 waitStart = Sys_Microseconds();

	if( !bakeFaceStaging[face] )
	{
		bakeFaceDesc = texture->getDesc();
		bakeFaceStaging[face] = device->createStagingTexture( bakeFaceDesc, nvrhi::CpuAccessMode::Read );
	}

	nvrhi::CommandListHandle commandList = device->createCommandList();
	commandList->open();

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->beginTrackingTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
	}

	commandList->copyTexture( bakeFaceStaging[face], nvrhi::TextureSlice(), texture, nvrhi::TextureSlice() );

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->setTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
		commandList->commitBarriers();
	}

	commandList->close();
	device->executeCommandList( commandList );

	// RA2-05: the queue runs the six copies in order, so this query is reached when all six are done
	if( face == 5 )
	{
		if( !bakeFaceQuery )
		{
			bakeFaceQuery = device->createEventQuery();
		}
		device->resetEventQuery( bakeFaceQuery );
		device->setEventQuery( bakeFaceQuery, nvrhi::CommandQueue::Graphics );
	}

	R_BakeStage( tr.bake, BAKE_STAGE_READBACK_WAIT, waitStart );
}

// the map half: one wait for the six copies ( RA2-05 ), then R_ReadPixelsRGB16F's own tail for each face in order;
// each map's own wait finds its copy done
void R_MapCaptureFacesRGB16F( nvrhi::IDevice* device, byte* pics[6], int picWidth, int picHeight )
{
	bakeContext_t* bake = tr.bake;
	assert( bake != NULL );

	const uint64 waitStart = Sys_Microseconds();
	if( bakeFaceQuery )
	{
		device->waitEventQuery( bakeFaceQuery );
	}
	R_BakeStage( bake, BAKE_STAGE_READBACK_WAIT, waitStart );

	for( int face = 0; face < 6; face++ )
	{
		pics[face] = NULL;
		if( bakeFaceStaging[face] )
		{
			R_MapConvertFilterRGB16FInBake( device, bakeFaceStaging[face], bakeFaceDesc, picWidth, picHeight, &pics[face], bake, 0 );
		}
	}
}

// ---- TRACK J ( WP-J33 ): RenderWorld_lightgrid_rays.h ----
void R_RayBakeRelease( bool print );
// ---- END TRACK J ----

void R_BakeEnd( bool printStages )
{
	bakeContext_t* bake = tr.bake;
	if( bake == NULL )
	{
		return;
	}

	// RA2-01: quiet both lists before anything they read is freed. A submitted list is waited for; a list with jobs
	// added and never submitted ( an error between AddJob and Submit ) is submitted first, because Wait returns at once
	// from a list that was never submitted and leaves its jobs in it. Those jobs then run against the faces, outputs and
	// tables that are all still alive here, and Wait empties the list. Submitting an empty list and waiting is a no-op
	idParallelJobList* bakeLists[2] = { tr.envprobeJobList, tr.envprobeJobList2 };
	for( int i = 0; i < 2; i++ )
	{
		if( bakeLists[i] == NULL )
		{
			continue;
		}
		if( !bakeLists[i]->IsSubmitted() )
		{
			bakeLists[i]->Submit( NULL, JOBLIST_PARALLELISM_MAX_CORES );
		}
		//puncho - L-D1 (E-R4-4; Opus reviewer A of the R4.3 follow-up): R_BakeEnd runs from Frame's catch and at shutdown, where an
		// error a job kept must not be raised: Wait would raise it
		bakeLists[i]->WaitAndDropError();
	}

	// RA2-01: every job, face and output a bake left; empty after a bake that ended normally
	R_FreeLightGridJobs();
	R_FreeEnvprobeJobs();
	// ---- TRACK J ( WP-J34 ): on every way out of a bake; printed after an error too ----
	R_EnvprobeBakeRelease( true );
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J29, Carbon's review of the fixes 5 ): every live light-set atlas given back ( a probe bake made them in the
	// full form ); the next view makes them in the play's form ----
	{
		// the GPU done with every list first: a probe bake's last frames, or a list an error left, may still sample them
		// ( Neon's read of the fixes 2; a bake's end is rare, the wait costs nothing that matters )
		if( deviceManager != NULL && deviceManager->GetDevice() != NULL )
		{
			deviceManager->GetDevice()->waitForIdle();
		}
		extern void R_LightSetsBakeEnd();
		R_LightSetsBakeEnd();
	}
	// ---- END TRACK J ----
	for( int j = 0; j < 6; j++ )
	{
		if( bake->probeFaces[j] != NULL )
		{
			Mem_Free( bake->probeFaces[j] );
		}
		if( bake->probeDepth[j] != NULL )
		{
			R_StaticFree( bake->probeDepth[j] );
		}
	}
	for( int i = 0; i < 6 * 16; i++ )
	{
		if( bake->finalMips[i] != NULL )
		{
			R_StaticFree( bake->finalMips[i] );	// RB3-03
		}
	}

	// RA2-04: every setting the bake changed; R_BakeBegin saved them all before it changed one ( RB3-01 )
	R_BakeRestoreCaptureSwitches( bake );
	r_shadowMapRandomizeJitter.SetInteger( bake->oldJitter );
	r_swapInterval.SetInteger( bake->oldSwapInterval );
	if( bake->oldClear != NULL )
	{
		r_clear.SetString( bake->oldClear );	// RB3-04: the whole string
		Mem_Free( bake->oldClear );
	}
	tr.takingEnvprobe = bake->oldTakingEnvprobe;
	// ---- TRACK J ( bake prep, ruling 12 ): the sound system's amplitude again; step 5's counts, printed with the stages ----
	materialBakeSoundLevel = -1.0f;
	R_BakeScreenPasses( printStages );
	// ---- END TRACK J ----

	if( printStages )
	{
		// "other" is the command's time no stage holds; with it the lines add up to "total"
		const uint64 total = Sys_Microseconds() - bake->startMicroSec;
		uint64 staged = 0;
		for( int i = 0; i < BAKE_STAGE_COUNT; i++ )
		{
			common->Printf( "bake phase %s %.1f\n", bakeStageNames[i], bake->stats.us[i] * 0.001 );
			staged += bake->stats.us[i];
		}
		common->Printf( "bake phase other %.1f\n", ( total > staged ) ? ( total - staged ) * 0.001 : 0.0 );
		common->Printf( "bake phase total %.1f\n", total * 0.001 );
		common->Printf( "bake nonfinite pixels %d\n", bake->nonFinitePixels );	//puncho - concurrency D17 (GA-05)
	}

	if( bake->halfToFloat != NULL )
	{
		Mem_Free( bake->halfToFloat );
	}
	if( bake->ggxH != NULL )
	{
		Mem_Free( bake->ggxH );
	}
	if( bake->shTable != NULL )
	{
		Mem_Free( bake->shTable );
	}
	// ---- TRACK J ( WP-J7 ) ----
	if( bake->cosineTable != NULL )
	{
		if( bake->cosineTable->samples != NULL )
		{
			Mem_Free( bake->cosineTable->samples );
			bake->cosineTable->samples = NULL;
		}
		Mem_Free( bake->cosineTable );
		bake->cosineTable = NULL;
	}
	// ---- END TRACK J ----
	for( int face = 0; face < 6; face++ )
	{
		bakeFaceStaging[face] = nullptr;	// TB3a; NVRHI keeps it until the GPU is done with it
	}
	bakeFaceQuery = nullptr;
	// ---- TRACK J ( WP-J33 ): the ray source's scene, programs and buffers, on every way out of a bake ----
	R_RayBakeRelease( true );		// printed after an error too: what an aborted bake gave back
	// ---- END TRACK J ----
	if( tr.primaryWorld != NULL )
	{
		tr.primaryWorld->emissiveProxyBakeOverride = false;
	}
	memset( bake, 0, sizeof( *bake ) );

	tr.bake = NULL;

	extern void R_NoteBakeCompleted();
	R_NoteBakeCompleted();
}

static uint64 g_bakeCompletedCount = 0;

void R_NoteBakeCompleted()
{
	g_bakeCompletedCount++;
}

bool R_IsTakingEnvprobe()
{
	return tr.takingEnvprobe;
}

bool R_IsBaking()
{
	return tr.bake != NULL;
}

uint64 R_GetBakeCount()
{
	return g_bakeCompletedCount;
}

// RA2-04: idCommonLocal::Frame's catch, after an error unwound a command; nothing to do unless a bake was running
void R_BakeEndAfterError()
{
	materialBakeSoundLevel = -1.0f;		// TRACK J ( bake prep, Neon's review A2 ): whatever unwound, the sound system's amplitude again
	if( tr.primaryWorld != NULL )
	{
		tr.primaryWorld->emissiveProxyBakeOverride = false;
	}
	if( tr.bake != NULL )
	{
		common->Warning( "a bake was ended by an error; its settings are restored and what it held is freed" );
		R_BakeEnd( false );
	}
}
//puncho end

/*
==================
TakeScreenshot

Move to tr_imagefiles.c...

If ref == NULL, common->UpdateScreen will be used
==================
*/
void idRenderSystemLocal::TakeScreenshot( int widthIgnored, int heightIgnored, const char* fileName, renderView_t* ref )
{
	takingScreenshot = true;

	// make sure the game / draw thread has completed
	commonLocal.WaitGameThread();

	// discard anything currently on the list
	tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	// SRS - Update finishSyncTime so frame-over-frame timers display correctly for screenshots
	commonLocal.frameTiming.finishSyncTime = Sys_Microseconds();

	if( ref )
	{
		// ref is only used by envShot, Event_camShot, etc to grab screenshots of things in the world,
		// so this omits the hud and other effects
		tr.primaryWorld->RenderScene( ref );
	}
	else
	{
		// build all the draw commands without running a new game tic
		commonLocal.Draw();
	}
	// this should exit right after vsync, with the GPU idle and ready to draw
	const emptyCommand_t* cmd = tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	// get the GPU busy with new commands
	tr.RenderCommandBuffers( cmd );

	// discard anything currently on the list (this triggers SwapBuffers)
	tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	R_ReadPixelsRGB8( deviceManager->GetDevice(), &backEnd.GetCommonPasses(), globalImages->ldrImage->GetTextureHandle() , nvrhi::ResourceStates::RenderTarget, fileName );

	// discard anything currently on the list
	tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	takingScreenshot = false;
}

// RB: TODO FINISH or REMOVE
byte* idRenderSystemLocal::CaptureRenderToBuffer( int width, int height, renderView_t* ref )
{
	byte*		buffer;

	takingScreenshot = true;

	int pix = width * height;
	//const int bufferSize = pix * 3 * 2;

	// HDR only for now
	//if( exten == EXR )
	{
		buffer = ( byte* )R_StaticAlloc( pix * 3 * 2 );
	}
	//else if( exten == PNG )
	//{
	//	buffer = ( byte* )R_StaticAlloc( pix * 3 );
	//}

	//R_ReadTiledPixels( width, height, buffer, ref );

	takingScreenshot = false;

	return buffer;
}

/*
==================
R_ScreenshotFilename

Returns a filename with digits appended
if we have saved a previous screenshot, don't scan
from the beginning, because recording demo avis can involve
thousands of shots
==================
*/
void R_ScreenshotFilename( int& lastNumber, const char* base, idStr& fileName )
{
	bool restrict = cvarSystem->GetCVarBool( "fs_restrict" );
	cvarSystem->SetCVarBool( "fs_restrict", false );

	lastNumber++;
	if( lastNumber > 99999 )
	{
		lastNumber = 99999;
	}
	for( ; lastNumber < 99999 ; lastNumber++ )
	{

		// RB: added date to screenshot name
#if 0
		int	frac = lastNumber;
		int	a, b, c, d, e;

		a = frac / 10000;
		frac -= a * 10000;
		b = frac / 1000;
		frac -= b * 1000;
		c = frac / 100;
		frac -= c * 100;
		d = frac / 10;
		frac -= d * 10;
		e = frac;

		sprintf( fileName, "%s%i%i%i%i%i.png", base, a, b, c, d, e );
#else
		time_t aclock;
		time( &aclock );
		struct tm* t = localtime( &aclock );

		sprintf( fileName, "%s%s-%04d%02d%02d-%02d%02d%02d-%03d.png", base, "rbdoom-3-bfg",
				 1900 + t->tm_year, 1 + t->tm_mon, t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec, lastNumber );
#endif
		// RB end
		if( lastNumber == 99999 )
		{
			break;
		}
		int len = fileSystem->ReadFile( fileName, NULL, NULL );
		if( len <= 0 )
		{
			break;
		}
		// check again...
	}
	cvarSystem->SetCVarBool( "fs_restrict", restrict );
}

/*
==================
R_BlendedScreenShot

screenshot
screenshot [filename]
screenshot [width] [height]
==================
*/
void R_ScreenShot_f( const idCmdArgs& args )
{
	static int lastNumber = 0;
	idStr checkname;

	int width = renderSystem->GetWidth();
	int height = renderSystem->GetHeight();
	int	blends = 0;

	switch( args.Argc() )
	{
		case 1:
			width = renderSystem->GetWidth();
			height = renderSystem->GetHeight();
			blends = 1;
			R_ScreenshotFilename( lastNumber, "screenshots/", checkname );
			break;

		case 2:
			width = renderSystem->GetWidth();
			height = renderSystem->GetHeight();
			blends = 1;
			checkname = args.Argv( 1 );
			break;

		case 3:
			width = atoi( args.Argv( 1 ) );
			height = atoi( args.Argv( 2 ) );
			common->Printf( "screenshot: custom dimensions (%d x %d) are not supported; use 'screenshot' or 'screenshot <filename>' to capture at the window resolution (%d x %d).\n",
							width, height, renderSystem->GetWidth(), renderSystem->GetHeight() );
			return;

		default:
			common->Printf( "usage: screenshot\n       screenshot <filename>\n       screenshot <width> <height>" );
			return;
	}

	// put the console away
	console->Close();

	tr.TakeScreenshot( width, height, checkname, NULL );

	common->Printf( "Wrote %s\n", checkname.c_str() );
}

// ---- TRACK J ( WP-J35 ): screenshotHDR <file.exr> : the main view's scene colour in linear HDR, before TAA, the supersample
// shrink, the bloom and the tone pass ( the copy in RenderBackend.cpp, R_HDRShotCopy ), as a half-float RGB EXR at the render
// size, under fs_basepath. The same frame's tonemapped picture is written beside it as <file>.ldr.png ( TakeScreenshot's
// flow draws the frame ). Non-finite pixels are written black and counted ( the readback's rule ) ----
void R_HDRShotRequest( bool want );
nvrhi::ITexture* R_HDRShotTexture();

void R_ScreenShotHDR_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "usage: screenshotHDR <file.exr>\n" );
		return;
	}
	idStr name = args.Argv( 1 );
	name.DefaultFileExtension( ".exr" );
	idStr ldrName = name;
	ldrName.StripFileExtension();
	ldrName += ".ldr.png";

	if( !tr.IsInitialized() || deviceManager == NULL )
	{
		common->Printf( "screenshotHDR: the renderer is not running\n" );
		return;
	}

	// every way out of this command, an error's unwinding included ( common->Error throws ), releases the request, the copy's
	// texture and the read-back picture ( review stages 1 and 2 )
	struct hdrShotScope_t
	{
		byte* pic = NULL;
		~hdrShotScope_t()
		{
			R_HDRShotRequest( false );
			if( pic != NULL )
			{
				R_StaticFree( pic );
			}
		}
	} scope;

	console->Close();
	R_HDRShotRequest( true );
	tr.TakeScreenshot( renderSystem->GetWidth(), renderSystem->GetHeight(), ldrName, NULL );

	nvrhi::ITexture* shot = R_HDRShotTexture();
	if( shot == NULL )
	{
		common->Warning( "screenshotHDR: no main 3D view drew in the frame: no EXR written ( %s may be )", ldrName.c_str() );
		return;
	}
	const nvrhi::TextureDesc& desc = shot->getDesc();
	byte*& pic = scope.pic;
	const bool finite = R_ReadPixelsRGB16F( deviceManager->GetDevice(), &backEnd.GetCommonPasses(), shot, nvrhi::ResourceStates::Unknown, &pic, desc.width, desc.height );
	const int width = desc.width, height = desc.height;
	R_HDRShotRequest( false );		// the texture is not needed for the write ( the scope releases it too )
	if( pic != NULL )
	{
		R_WriteEXR( name, pic, 3, width, height, "fs_basepath" );
		R_StaticFree( pic );
		pic = NULL;
		common->Printf( "screenshotHDR: wrote %s ( %d x %d )%s\n", name.c_str(), width, height, finite ? "" : ", NON-FINITE pixels written black" );
	}
	else
	{
		common->Warning( "screenshotHDR: the readback failed: nothing written" );
	}
}
// ---- END TRACK J ----



/*
==================
R_EnvShot_f

envshot <basename>

Saves out env/<basename>_ft.tga, etc

RB: This is outdated and probably a relict from Rage. It could be updated to dump panorama images for tools like Blender or Substance Painter
==================
*/
void R_EnvShot_f( const idCmdArgs& args )
{
	idStr		fullname;
	const char*	baseName;
	int			i;
	idMat3		axis[6], oldAxis;
	renderView_t	ref;
	viewDef_t	primary;
	int			blends;
	const char*  extension;
	int			size;
	int         res_w, res_h, old_fov_x, old_fov_y;

	res_w = renderSystem->GetWidth();
	res_h = renderSystem->GetHeight();

	if( args.Argc() != 2 && args.Argc() != 3 && args.Argc() != 4 )
	{
		common->Printf( "USAGE: envshot <basename> [size] [blends]\n" );
		return;
	}
	baseName = args.Argv( 1 );

	blends = 1;
	if( args.Argc() == 4 )
	{
		size = atoi( args.Argv( 2 ) );
		blends = atoi( args.Argv( 3 ) );
	}
	else if( args.Argc() == 3 )
	{
		size = atoi( args.Argv( 2 ) );
		blends = 1;
	}
	else
	{
		size = 256;
		blends = 1;
	}

	if( !tr.primaryView )
	{
		common->Printf( "No primary view.\n" );
		return;
	}

	primary = *tr.primaryView;

	memset( &axis, 0, sizeof( axis ) );

	// +X
	axis[0][0][0] = 1;
	axis[0][1][2] = 1;
	axis[0][2][1] = 1;

	// -X
	axis[1][0][0] = -1;
	axis[1][1][2] = -1;
	axis[1][2][1] = 1;

	// +Y
	axis[2][0][1] = 1;
	axis[2][1][0] = -1;
	axis[2][2][2] = -1;

	// -Y
	axis[3][0][1] = -1;
	axis[3][1][0] = -1;
	axis[3][2][2] = 1;

	// +Z
	axis[4][0][2] = 1;
	axis[4][1][0] = -1;
	axis[4][2][1] = 1;

	// -Z
	axis[5][0][2] = -1;
	axis[5][1][0] = 1;
	axis[5][2][1] = 1;

	// let's get the game window to a "size" resolution
	if( ( res_w != size ) || ( res_h != size ) )
	{
		cvarSystem->SetCVarInteger( "r_windowWidth", size );
		cvarSystem->SetCVarInteger( "r_windowHeight", size );
		R_SetNewMode( false ); // the same as "vid_restart"
	} // FIXME that's a hack!!

	// so we return to that axis and fov after the fact.
	oldAxis = primary.renderView.viewaxis;
	old_fov_x = primary.renderView.fov_x;
	old_fov_y = primary.renderView.fov_y;

	for( i = 0 ; i < 6 ; i++ )
	{
		ref = primary.renderView;
		ref.rdflags &= ~RDF_MAINVIEW;	// a capture face is never the main view: it must not store previous-frame state

		extension = envDirection[ i ];

		ref.fov_x = ref.fov_y = 90;
		ref.viewaxis = axis[i];
		fullname.Format( "env/%s%s", baseName, extension );

		tr.TakeScreenshot( size, size, fullname, &ref );
	}

	// restore the original resolution, axis and fov
	ref.viewaxis = oldAxis;
	ref.fov_x = old_fov_x;
	ref.fov_y = old_fov_y;
	cvarSystem->SetCVarInteger( "r_windowWidth", res_w );
	cvarSystem->SetCVarInteger( "r_windowHeight", res_h );
	R_SetNewMode( false ); // the same as "vid_restart"

	common->Printf( "Wrote a env set with the name %s\n", baseName );
}

//============================================================================

void R_TransformCubemap( const char* orgDirection[6], const char* orgDir, const char* destDirection[6], const char* destDir, const char* baseName )
{
	idStr fullname;
	int			i;
	bool        errorInOriginalImages = false;
	byte*		buffers[6];
	int			width = 0, height = 0;

	for( i = 0 ; i < 6 ; i++ )
	{
		// read every image images
		fullname.Format( "%s/%s%s.tga", orgDir, baseName, orgDirection[i] );
		common->Printf( "loading %s\n", fullname.c_str() );
		const bool captureToImage = false;
		common->UpdateScreen( captureToImage );
		R_LoadImage( fullname, &buffers[i], &width, &height, NULL, true, NULL );

		//check if the buffer is troublesome
		if( !buffers[i] )
		{
			common->Printf( "failed.\n" );
			errorInOriginalImages = true;
		}
		else if( width != height )
		{
			common->Printf( "wrong size pal!\n\n\nget your shit together and set the size according to your images!\n\n\ninept programmers are inept!\n" );
			errorInOriginalImages = true; // yeah, but don't just choke on a joke!
		}
		else
		{
			errorInOriginalImages = false;
		}

		if( errorInOriginalImages )
		{
			errorInOriginalImages = false;
			for( i-- ; i >= 0 ; i-- )
			{
				Mem_Free( buffers[i] ); // clean up every buffer from this stage down
			}

			return;
		}

		// apply rotations and flips
		R_ApplyCubeMapTransforms( i, buffers[i], width );

		//save the images with the appropiate skybox naming convention
		fullname.Format( "%s/%s/%s%s.tga", destDir, baseName, baseName, destDirection[i] );
		common->Printf( "writing %s\n", fullname.c_str() );
		common->UpdateScreen( false );
		R_WriteTGA( fullname, buffers[i], width, width, false, "fs_basepath" );
	}

	for( i = 0 ; i < 6 ; i++ )
	{
		if( buffers[i] )
		{
			Mem_Free( buffers[i] );
		}
	}
}

/*
==================
R_TransformEnvToSkybox_f

R_TransformEnvToSkybox_f <basename>

transforms env textures (of the type px, py, pz, nx, ny, nz)
to skybox textures ( forward, back, left, right, up, down)
==================
*/
void R_TransformEnvToSkybox_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "USAGE: envToSky <basename>\n" );
		return;
	}

	R_TransformCubemap( envDirection, "env", skyDirection, "skybox", args.Argv( 1 ) );
}

/*
==================
R_TransformSkyboxToEnv_f

R_TransformSkyboxToEnv_f <basename>

transforms skybox textures ( forward, back, left, right, up, down)
to env textures (of the type px, py, pz, nx, ny, nz)
==================
*/

void R_TransformSkyboxToEnv_f( const idCmdArgs& args )
{

	if( args.Argc() != 2 )
	{
		common->Printf( "USAGE: skyToEnv <basename>\n" );
		return;
	}

	R_TransformCubemap( skyDirection, "skybox", envDirection, "env", args.Argv( 1 ) );
}

//============================================================================
