/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2023 Robert Beckebans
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

idCVar image_pixelLook( "image_pixelLook", "0", CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "Turn off linear filtering on most textures to achieve the 90s software renderer look" );

#include "../RenderCommon.h"

#include "sys/DeviceManager.h"

extern DeviceManager* deviceManager;

#if defined( USE_AMD_ALLOCATOR )
#include "vk_mem_alloc.h"

extern VmaAllocator 	m_VmaAllocator;

int						idImage::garbageIndex = 0;
idList< VkImage >		idImage::imageGarbage[ NUM_FRAME_DATA ] = {};
idList< VmaAllocation > idImage::allocationGarbage[ NUM_FRAME_DATA ] = {};

/*
========================
pickImageUsage - copied from nvrhi vulkan-texture.cpp
========================
* Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
* DEALINGS IN THE SOFTWARE.
*/
VkImageUsageFlags pickImageUsage( const nvrhi::TextureDesc& desc )
{
	const nvrhi::FormatInfo& formatInfo = nvrhi::getFormatInfo( desc.format );

	VkImageUsageFlags usageFlags = VkImageUsageFlagBits::VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
								   VkImageUsageFlagBits::VK_IMAGE_USAGE_TRANSFER_DST_BIT |
								   VkImageUsageFlagBits::VK_IMAGE_USAGE_SAMPLED_BIT;

	if( desc.isRenderTarget )
	{
		if( formatInfo.hasDepth || formatInfo.hasStencil )
		{
			usageFlags |= VkImageUsageFlagBits::VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
		}
		else
		{
			usageFlags |= VkImageUsageFlagBits::VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		}
	}

	if( desc.isUAV )
	{
		usageFlags |= VkImageUsageFlagBits::VK_IMAGE_USAGE_STORAGE_BIT;
	}

	if( desc.isShadingRateSurface )
	{
		usageFlags |= VkImageUsageFlagBits::VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
	}

	return usageFlags;
}
#endif

/*
====================
idImage::idImage
====================
*/
idImage::idImage( const char* name ) : imgName( name )
{
	texture.Reset();
	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		scratchRingTextures[i].Reset();
	}
	scratchRingIndex = 0;

#if defined( USE_AMD_ALLOCATOR )
	image = VK_NULL_HANDLE;
	allocation = NULL;
#endif

	generatorFunction = NULL;
	filter = TF_DEFAULT;
	repeat = TR_REPEAT;
	usage = TD_DEFAULT;
	cubeFiles = CF_2D;
	cubeMapSize = 0;
	isLoaded = false;

	referencedOutsideLevelLoad = false;
	levelLoadReferenced = false;
	defaulted = false;
	sourceFileTime = FILE_NOT_FOUND_TIMESTAMP;
	binaryFileTime = FILE_NOT_FOUND_TIMESTAMP;
	refCount = 0;

#if 0
	// debugging code
	idStr ext;
	imgName.ExtractFileExtension( ext );
	if( ext.Length() > 0 )
	{
		common->Printf( "Image %s has extension\n", imgName.c_str() );
	}
#endif

	DeferredLoadImage();
}

/*
====================
idImage::~idImage
====================
*/
idImage::~idImage()
{
	PurgeImage();
#if !defined( DMAP )
	FreePendingUpload();
#endif

	// SRS - if image found in deferred load list, remove it now to avoid problems later
	DeferredPurgeImage();
}

/*
====================
idImage::IsLoaded
====================
*/
bool idImage::IsLoaded() const
{
	return isLoaded;
}

void idImage::CreateSampler()
{
	sampler.Reset();

	samplerDesc = nvrhi::SamplerDesc()
				  .setAllFilters( false )
				  .setAllAddressModes( nvrhi::SamplerAddressMode::Clamp )
				  .setMaxAnisotropy( 1.0f );

	if( opts.format == FMT_DEPTH || opts.format == FMT_DEPTH_STENCIL )
	{
		samplerDesc.setReductionType( nvrhi::SamplerReductionType::Comparison );
	}

	switch( filter )
	{
		case TF_DEFAULT:
			samplerDesc.setAllFilters( true )
			.setMaxAnisotropy( idMath::ClampInt( 1, 16, r_maxAnisotropicFiltering.GetInteger() ) );	// 16: Vulkan's and D3D12's limit; 0 or a typed 32 is not a valid sampler
			break;

		case TF_LINEAR:
			samplerDesc.setAllFilters( true );
			break;

		case TF_NEAREST:
			samplerDesc.setAllFilters( false );
			break;

		// RB:
		case TF_NEAREST_MIPMAP:
			samplerDesc.setMipFilter( true );
			break;

		default:
			idLib::FatalError( "idImage::CreateSampler: unrecognized texture filter %d", filter );
	}

	switch( repeat )
	{
		case TR_REPEAT:
			samplerDesc.setAddressU( nvrhi::SamplerAddressMode::Repeat )
			.setAddressV( nvrhi::SamplerAddressMode::Repeat )
			.setAddressW( nvrhi::SamplerAddressMode::Repeat );
			break;

		case TR_CLAMP:
			samplerDesc.setAddressU( nvrhi::SamplerAddressMode::ClampToEdge )
			.setAddressV( nvrhi::SamplerAddressMode::ClampToEdge )
			.setAddressW( nvrhi::SamplerAddressMode::ClampToEdge );
			break;

		case TR_CLAMP_TO_ZERO_ALPHA:
			samplerDesc.setBorderColor( nvrhi::Color( 0.f, 0.f, 0.f, 0.f ) )
			.setAddressU( nvrhi::SamplerAddressMode::ClampToBorder )
			.setAddressV( nvrhi::SamplerAddressMode::ClampToBorder )
			.setAddressW( nvrhi::SamplerAddressMode::ClampToBorder );
			break;

		case TR_CLAMP_TO_ZERO:
			samplerDesc.setBorderColor( nvrhi::Color( 0.f, 0.f, 0.f, 1.f ) )
			.setAddressU( nvrhi::SamplerAddressMode::ClampToBorder )
			.setAddressV( nvrhi::SamplerAddressMode::ClampToBorder )
			.setAddressW( nvrhi::SamplerAddressMode::ClampToBorder );
			break;
		default:
			idLib::FatalError( "idImage::CreateSampler: unrecognized texture repeat mode %d", repeat );
	}

	//sampler = deviceManager->GetDevice()->createSampler( samplerDesc );
}

/*
==============
Bind

Automatically enables 2D mapping or cube mapping if needed
==============
*/
void idImage::Bind()
{
	backEnd.SetCurrentImage( this );
}

/*
====================
CopyFramebuffer
====================
*/
void idImage::CopyFramebuffer( int x, int y, int imageWidth, int imageHeight )
{
	backEnd.pc.c_copyFrameBuffer++;
}

/*
====================
CopyDepthbuffer
====================
*/
void idImage::CopyDepthbuffer( int x, int y, int imageWidth, int imageHeight )
{
	backEnd.pc.c_copyFrameBuffer++;
}

namespace
{
	struct subImageTempTexEntry_t
	{
		nvrhi::IDevice*			device = nullptr;
		nvrhi::Format			format = nvrhi::Format::UNKNOWN;
		uint32					width = 0;
		uint32					height = 0;
		uint64					lastUseSeq = 0;
		nvrhi::TextureHandle	texture;
	};

	static const int SUBIMAGE_TEMP_POOL_SIZE = 8;
	static subImageTempTexEntry_t s_subImageTempPool[ SUBIMAGE_TEMP_POOL_SIZE ];
	static uint64 s_subImageTempSeq = 0;

	static nvrhi::ITexture* GetOrCreateSubImageTempTexture( nvrhi::IDevice* device, nvrhi::Format format, uint32 width, uint32 height )
	{
		if( device == nullptr || width == 0u || height == 0u )
		{
			return nullptr;
		}

		// Reset cached temp textures if the NVRHI device changed (e.g. vid_restart).
		for( int i = 0; i < SUBIMAGE_TEMP_POOL_SIZE; i++ )
		{
			if( s_subImageTempPool[i].texture && s_subImageTempPool[i].device != device )
			{
				idImage::ClearSubImageUploadCache();
				break;
			}
		}

		int lruIdx = 0;
		uint64 lruSeq = UINT64_MAX;
		for( int i = 0; i < SUBIMAGE_TEMP_POOL_SIZE; i++ )
		{
			subImageTempTexEntry_t& entry = s_subImageTempPool[i];
			if( entry.texture && entry.format == format && entry.width == width && entry.height == height )
			{
				entry.lastUseSeq = ++s_subImageTempSeq;
				return entry.texture.Get();
			}
			if( !entry.texture )
			{
				lruIdx = i;
				lruSeq = 0;
			}
			else if( entry.lastUseSeq < lruSeq )
			{
				lruSeq = entry.lastUseSeq;
				lruIdx = i;
			}
		}

		nvrhi::TextureDesc tempDesc;
		tempDesc.dimension = nvrhi::TextureDimension::Texture2D;
		tempDesc.width = width;
		tempDesc.height = height;
		tempDesc.depth = 1;
		tempDesc.arraySize = 1;
		tempDesc.mipLevels = 1;
		tempDesc.format = format;
		tempDesc.initialState = nvrhi::ResourceStates::CopySource;
		tempDesc.keepInitialState = true;
		tempDesc.debugName = "SubImageUploadTemp";

		nvrhi::TextureHandle created = device->createTexture( tempDesc );
		if( !created )
		{
			return nullptr;
		}

		subImageTempTexEntry_t& slot = s_subImageTempPool[lruIdx];
		slot.device = device;
		slot.format = format;
		slot.width = width;
		slot.height = height;
		slot.lastUseSeq = ++s_subImageTempSeq;
		slot.texture = created;
		return slot.texture.Get();
	}
}

void idImage::ClearSubImageUploadCache()
{
	for( int i = 0; i < SUBIMAGE_TEMP_POOL_SIZE; i++ )
	{
		s_subImageTempPool[i].texture.Reset();
		s_subImageTempPool[i].device = nullptr;
		s_subImageTempPool[i].format = nvrhi::Format::UNKNOWN;
		s_subImageTempPool[i].width = 0;
		s_subImageTempPool[i].height = 0;
		s_subImageTempPool[i].lastUseSeq = 0;
	}
	s_subImageTempSeq = 0;
}

/*
========================
idImage::SubImageUpload
WP-RR11: Full-slice writeTexture fast path + partial-rect reusable device-local temp texture copyTexture path.
CRITICAL: Callers MUST NOT invoke this inside an active Vulkan/DX12 render pass.
========================
*/
void idImage::SubImageUpload( int mipLevel, int x, int y, int z, int width, int height, const void* pic, nvrhi::ICommandList* commandList, int pixelPitch )
{
	if( width <= 0 || height <= 0 || pic == NULL || !texture )
	{
		return;
	}

	assert( x >= 0 && y >= 0 && z >= 0 && mipLevel >= 0 && mipLevel < opts.numLevels );
	if( x < 0 || y < 0 || z < 0 || mipLevel < 0 || mipLevel >= opts.numLevels )
	{
		return;
	}

	const nvrhi::TextureDesc& desc = texture->getDesc();
	const uint32 mipWidth = Max( 1u, desc.width >> mipLevel );
	const uint32 mipHeight = Max( 1u, desc.height >> mipLevel );

	if( ( uint32 )x >= mipWidth || ( uint32 )y >= mipHeight || ( uint32 )z >= desc.arraySize )
	{
		return;
	}

	const uint32 uploadW = Min( ( uint32 )width, mipWidth - ( uint32 )x );
	const uint32 uploadH = Min( ( uint32 )height, mipHeight - ( uint32 )y );
	if( uploadW == 0u || uploadH == 0u )
	{
		return;
	}

	const nvrhi::FormatInfo& fmtInfo = nvrhi::getFormatInfo( desc.format );
	const uint32 blockSize = Max( 1u, ( uint32 )fmtInfo.blockSize );
	if( blockSize > 1u )
	{
		const bool originAligned = ( ( ( uint32 )x % blockSize ) == 0u ) && ( ( ( uint32 )y % blockSize ) == 0u );
		const bool widthValid = ( ( uploadW % blockSize ) == 0u ) || ( ( uint32 )x + uploadW == mipWidth );
		const bool heightValid = ( ( uploadH % blockSize ) == 0u ) || ( ( uint32 )y + uploadH == mipHeight );
		if( !originAligned || !widthValid || !heightValid )
		{
			static int s_bcAlignWarnCount = 0;
			if( s_bcAlignWarnCount < 16 )
			{
				s_bcAlignWarnCount++;
				common->Warning( "idImage::SubImageUpload('%s'): misaligned BC partial rect (%d,%d %ux%u) on %ux%u mip %d (blockSize=%u)",
								 GetName(), x, y, uploadW, uploadH, mipWidth, mipHeight, mipLevel, blockSize );
			}
			return;
		}
	}

	const int srcWidthForPitch = ( pixelPitch > 0 ) ? pixelPitch : width;
	const size_t srcRowPitch = ( size_t )GetRowPitch( opts.format, srcWidthForPitch );
	if( srcRowPitch == 0 )
	{
		return;
	}

	nvrhi::CommandListHandle localCommandList;
	nvrhi::ICommandList* cl = commandList;
	if( cl == NULL )
	{
		localCommandList = deviceManager->GetDevice()->createCommandList();
		cl = localCommandList.Get();
		cl->open();
	}

	if( x == 0 && y == 0 && uploadW == mipWidth && uploadH == mipHeight )
	{
		// Full-slice fast path
		cl->writeTexture( texture, ( uint32 )z, ( uint32 )mipLevel, pic, srcRowPitch );
	}
	else
	{
		// Partial-rect path via reusable device-local temp texture + writeTexture + copyTexture.
		// Avoids Vulkan non-coherent mapStagingTexture flush hazards and per-call staging churn.
		nvrhi::ITexture* tempTex = GetOrCreateSubImageTempTexture( deviceManager->GetDevice(), desc.format, uploadW, uploadH );
		if( tempTex != nullptr )
		{
			cl->writeTexture( tempTex, 0, 0, pic, srcRowPitch );

			nvrhi::TextureSlice dstSlice;
			dstSlice.setOrigin( ( uint32 )x, ( uint32 )y, 0 )
					.setSize( uploadW, uploadH, 1 )
					.setMipLevel( ( uint32 )mipLevel )
					.setArraySlice( ( uint32 )z );

			nvrhi::TextureSlice srcSlice;
			srcSlice.setOrigin( 0, 0, 0 )
					.setSize( uploadW, uploadH, 1 )
					.setMipLevel( 0 )
					.setArraySlice( 0 );

			cl->copyTexture( texture, dstSlice, tempTex, srcSlice );
		}
	}

	if( localCommandList )
	{
		cl->close();
		deviceManager->GetDevice()->executeCommandList( cl );
	}
	else
	{
		backEnd.ResetGraphicsStateCache();
	}
}

/*
========================
idImage::SetSamplerState
========================
*/
void idImage::SetSamplerState( textureFilter_t tf, textureRepeat_t tr )
{
}

/*
========================
idImage::SetTexParameters
========================
*/
void idImage::SetTexParameters()
{
}

/*
========================
idImage::GetSampler
========================
*/
void* idImage::GetSampler( SamplerCache& samplerCache )
{
	if( R_UsePixelatedLook() )
	{
		if( !sampler )
		{
			nvrhi::SamplerDesc sampDesc = samplerDesc;

			// turn off linear filtering
			sampDesc.setAllFilters( false );

			sampler = samplerCache.GetOrCreateSampler( sampDesc );
		}
	}
	else
	{
		if( !sampler )
		{
			sampler = samplerCache.GetOrCreateSampler( samplerDesc );
		}
	}

	return ( void* )sampler.Get();
}

/*
========================
idImage::AllocImage

Every image will pass through this function. Allocates all the necessary MipMap levels for the
Image, but doesn't put anything in them.

This should not be done during normal game-play, if you can avoid it.
========================
*/
void idImage::AllocImage()
{
	PurgeImage();

	nvrhi::Format format = nvrhi::Format::RGBA8_UINT;
	int bpp = 4;

	CreateSampler();

	switch( opts.format )
	{
		case FMT_RGBA8:
			format = nvrhi::Format::RGBA8_UNORM;
			break;

		case FMT_XRGB8:
			format = nvrhi::Format::X32G8_UINT;
			break;

		case FMT_RGB565:
			format = nvrhi::Format::B5G6R5_UNORM;
			break;

		case FMT_ALPHA:
			format = nvrhi::Format::R8_UNORM;
			break;

		case FMT_L8A8:
			format = nvrhi::Format::RG8_UNORM;
			break;

		case FMT_LUM8:
			format = nvrhi::Format::R8_UNORM;
			break;

		case FMT_INT8:
			format = nvrhi::Format::R8_UNORM;
			break;

		case FMT_R8F:
			format = nvrhi::Format::R8_UNORM;
			break;

		case FMT_DXT1:
			format = nvrhi::Format::BC1_UNORM;
			break;

		case FMT_DXT5:
			format = nvrhi::Format::BC3_UNORM;
			break;

		case FMT_BC6H:
			format = nvrhi::Format::BC6H_UFLOAT;
			break;

		case FMT_BC7:
			format = nvrhi::Format::BC7_UNORM;
			break;

		case FMT_BC7_SRGB:
			format = nvrhi::Format::BC7_UNORM_SRGB;
			break;

		case FMT_SRGBA8:
			format = nvrhi::Format::SRGBA8_UNORM;
			break;

		case FMT_DEPTH:
			format = nvrhi::Format::D32;
			break;

		case FMT_DEPTH_STENCIL:
#if ID_REVERSED_Z
			// reversed-Z gains nothing in a 24-bit integer buffer, and stencil is still needed
			// ( material stencil stages, SWF masks ), so it is always the float D32S8; that format
			// is also what keys the reversed convention ( R_IsReversedDepth )
			format = nvrhi::Format::D32S8;
#else
			// SRS - Check if D24S8 is supported, otherwise fall back to D32S8
			if( deviceManager->m_DeviceParams.enableImageFormatD24S8 )
			{
				format = nvrhi::Format::D24S8;
			}
			else
			{
				format = nvrhi::Format::D32S8;
			}
#endif
			break;

		case FMT_SHADOW_ARRAY:
			format = nvrhi::Format::D32;
			break;

		case FMT_RG16F:
			format = nvrhi::Format::RG16_FLOAT;
			break;

		case FMT_RGBA16F:
			format = nvrhi::Format::RGBA16_FLOAT;
			break;

		case FMT_RGBA16S:
			format = nvrhi::Format::RGBA16_SNORM;
			break;

		case FMT_RGBA32F:
			format = nvrhi::Format::RGBA32_FLOAT;
			break;

		case FMT_R32F:
			format = nvrhi::Format::R32_FLOAT;
			break;

		case FMT_X16:
			//internalFormat = GL_INTENSITY16;
			//dataFormat = GL_LUMINANCE;
			//dataType = GL_UNSIGNED_SHORT;
			//format = nvrhi::Format::Lum
			break;
		case FMT_Y16_X16:
			//internalFormat = GL_LUMINANCE16_ALPHA16;
			//dataFormat = GL_LUMINANCE_ALPHA;
			//dataType = GL_UNSIGNED_SHORT;
			break;

		// see http://what-when-how.com/Tutorial/topic-615ll9ug/Praise-for-OpenGL-ES-30-Programming-Guide-291.html
		case FMT_R11G11B10F:
			format = nvrhi::Format::R11G11B10_FLOAT;
			break;

		default:
			idLib::Error( "Unhandled image format %d in %s\n", opts.format, GetName() );
	}

	// if we don't have a rendering context, just return after we
	// have filled in the parms.  We must have the values set, or
	// an image match from a shader before OpenGL starts would miss
	// the generated texture
	if( !tr.IsInitialized() )
	{
		return;
	}

	uint originalWidth = opts.width;
	uint originalHeight = opts.height;

	if( IsCompressed() )
	{
		originalWidth = ( originalWidth + 3 ) & ~3;
		originalHeight = ( originalHeight + 3 ) & ~3;
	}

	uint scaledWidth = originalWidth;
	uint scaledHeight = originalHeight;

#if 0
	uint maxTextureSize = 0;

	if( maxTextureSize > 0 &&
			int( Max( originalWidth, originalHeight ) ) > maxTextureSize &&
			opts.isRenderTarget &&
			opts.textureType == DTT_2D )
	{
		if( originalWidth >= originalHeight )
		{
			scaledHeight = originalHeight * maxTextureSize / originalWidth;
			scaledWidth = maxTextureSize;
		}
		else
		{
			scaledWidth = originalWidth * maxTextureSize / originalHeight;
			scaledHeight = maxTextureSize;
		}
	}
#endif

	auto textureDesc = nvrhi::TextureDesc()
					   .setDebugName( GetName() )
					   .setDimension( nvrhi::TextureDimension::Texture2D )
					   .setWidth( scaledWidth )
					   .setHeight( scaledHeight )
					   .setFormat( format )
					   .setIsUAV( opts.isUAV )
					   .setSampleCount( opts.samples )
					   .setMipLevels( opts.numLevels );

	if( opts.colorFormat == CFM_GREEN_ALPHA )
	{
		textureDesc.componentMapping.r = nvrhi::ComponentSwizzle::One;
		textureDesc.componentMapping.g = nvrhi::ComponentSwizzle::One;
		textureDesc.componentMapping.b = nvrhi::ComponentSwizzle::One;
		textureDesc.componentMapping.a = nvrhi::ComponentSwizzle::Green;
	}
	else if( opts.format == FMT_LUM8 )
	{
		textureDesc.componentMapping.r = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.g = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.b = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.a = nvrhi::ComponentSwizzle::One;
	}
	else if( opts.format == FMT_L8A8 )
	{
		textureDesc.componentMapping.r = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.g = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.b = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.a = nvrhi::ComponentSwizzle::Green;
	}
	else if( opts.format == FMT_ALPHA )
	{
		textureDesc.componentMapping.r = nvrhi::ComponentSwizzle::One;
		textureDesc.componentMapping.g = nvrhi::ComponentSwizzle::One;
		textureDesc.componentMapping.b = nvrhi::ComponentSwizzle::One;
		textureDesc.componentMapping.a = nvrhi::ComponentSwizzle::Red;
	}
	else if( opts.format == FMT_INT8 )
	{
		textureDesc.componentMapping.r = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.g = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.b = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.a = nvrhi::ComponentSwizzle::Red;
	}
	else if( opts.format == FMT_R11G11B10F && !opts.isUAV )	// TRACK J ( WP-J29 ): a storage view takes no swizzle ( the missing alpha reads 1 without it )
	{
		textureDesc.componentMapping.r = nvrhi::ComponentSwizzle::Red;
		textureDesc.componentMapping.g = nvrhi::ComponentSwizzle::Green;
		textureDesc.componentMapping.b = nvrhi::ComponentSwizzle::Blue;
		textureDesc.componentMapping.a = nvrhi::ComponentSwizzle::One;
	}

	if( opts.isRenderTarget )
	{
		textureDesc.setInitialState( nvrhi::ResourceStates::RenderTarget )
		.setClearValue( nvrhi::Color( 0.f ) )
		.setIsRenderTarget( true )
		.setKeepInitialState( true );

		if( opts.format == FMT_DEPTH || opts.format == FMT_DEPTH_STENCIL || opts.format == FMT_SHADOW_ARRAY )
		{
			textureDesc.setInitialState( nvrhi::ResourceStates::DepthWrite )
			.setClearValue( nvrhi::Color( 1.f ) );
#if ID_REVERSED_Z
			// the optimized clear value must match GL_Clear's: the reversed D32S8 attachments clear
			// to 0, the D32 shadow maps keep 1
			if( opts.format == FMT_DEPTH_STENCIL )
			{
				textureDesc.setClearValue( nvrhi::Color( DEPTH_CONVENTION_CLEAR ) );
			}
#endif
		}

		if( opts.isUAV )
		{
			// TODO(Stephen): Probably make this an image option.
			// This is a hack to make cszBuffer and ambient occlusion uav work.
			textureDesc.setIsUAV( true );
		}
	}
	// ---- TRACK J ( WP-J29, decision 38 ( c ) ): an image a compute program writes and draws sample, never a render target ( a
	// light set's live atlas at r_lightSetsLiveTarget 0; no other idImage is made with isUAV alone ): it rests as a shader
	// resource between command lists, its state kept, so a frame that does not write it places no barrier on it ----
	else if( opts.isUAV )
	{
		textureDesc.setInitialState( nvrhi::ResourceStates::ShaderResource )
		.setKeepInitialState( true );
	}
	// ---- END TRACK J ----
	// ---- WP-RR11: dynamic sampled textures (world-splat atlas) rest as ShaderResource between passes ----
	else if( opts.isDynamic )
	{
		textureDesc.setInitialState( nvrhi::ResourceStates::ShaderResource )
		.setKeepInitialState( true );
	}
	// ---- END WP-RR11 ----

	if( opts.textureType == DTT_2D )
	{
		textureDesc.setDimension( nvrhi::TextureDimension::Texture2D );
	}
	else if( opts.textureType == DTT_CUBIC )
	{
		textureDesc.setDimension( nvrhi::TextureDimension::TextureCube );
		textureDesc.setArraySize( 6 );
	}
	else if( opts.textureType == DTT_2D_ARRAY )
	{
		textureDesc.setDimension( nvrhi::TextureDimension::Texture2DArray );
		textureDesc.setArraySize( opts.arraySize > 0 ? opts.arraySize : 6 );
	}
	else if( opts.textureType == DTT_2D_MULTISAMPLE )
	{
		textureDesc.setDimension( nvrhi::TextureDimension::Texture2DMS );
		textureDesc.setArraySize( 1 );
	}

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && !opts.isDynamic )
	{
		VkImageCreateInfo imageCreateInfo = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		imageCreateInfo.flags = ( opts.textureType == DTT_CUBIC ) ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
		if( textureDesc.isTypeless )
		{
			imageCreateInfo.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
		}
		imageCreateInfo.imageType = VK_IMAGE_TYPE_2D;
		imageCreateInfo.format = static_cast< VkFormat >( nvrhi::vulkan::convertFormat( format ) );
		imageCreateInfo.extent.width = scaledWidth;
		imageCreateInfo.extent.height = scaledHeight;
		imageCreateInfo.extent.depth = 1;
		imageCreateInfo.mipLevels = opts.numLevels;
		imageCreateInfo.arrayLayers = textureDesc.arraySize;
		imageCreateInfo.samples = static_cast< VkSampleCountFlagBits >( opts.samples );
		imageCreateInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
		imageCreateInfo.usage = pickImageUsage( textureDesc );
		imageCreateInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		imageCreateInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

		// WP-RR7 (T1.7): chain VkImageFormatListCreateInfo ONLY when VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT is set
		// (satisfies VUID-VkImageCreateInfo-flags-04738) so AMD RDNA drivers keep DCC enabled on mutable/sRGB-aliased images.
		VkFormat viewFormats[2] = { imageCreateInfo.format, VK_FORMAT_UNDEFINED };
		VkImageFormatListCreateInfo formatListInfo = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
		const bool hasFormatList = ( deviceManager->GetVulkanDeviceApiVersion() >= VK_API_VERSION_1_2 )
#if defined( VK_KHR_image_format_list )
								   || deviceManager->IsVulkanDeviceExtensionEnabled( VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME )
#endif
								   ;
		if( hasFormatList && ( imageCreateInfo.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT ) != 0 )
		{
			VkFormat twin = VK_FORMAT_UNDEFINED;
			switch( imageCreateInfo.format )
			{
				case VK_FORMAT_R8G8B8A8_UNORM:
					twin = VK_FORMAT_R8G8B8A8_SRGB;
					break;
				case VK_FORMAT_R8G8B8A8_SRGB:
					twin = VK_FORMAT_R8G8B8A8_UNORM;
					break;
				case VK_FORMAT_B8G8R8A8_UNORM:
					twin = VK_FORMAT_B8G8R8A8_SRGB;
					break;
				case VK_FORMAT_B8G8R8A8_SRGB:
					twin = VK_FORMAT_B8G8R8A8_UNORM;
					break;
				case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
					twin = VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
					break;
				case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
					twin = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
					break;
				case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
					twin = VK_FORMAT_BC1_RGB_SRGB_BLOCK;
					break;
				case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
					twin = VK_FORMAT_BC1_RGB_UNORM_BLOCK;
					break;
				case VK_FORMAT_BC3_UNORM_BLOCK:
					twin = VK_FORMAT_BC3_SRGB_BLOCK;
					break;
				case VK_FORMAT_BC3_SRGB_BLOCK:
					twin = VK_FORMAT_BC3_UNORM_BLOCK;
					break;
				case VK_FORMAT_BC7_UNORM_BLOCK:
					twin = VK_FORMAT_BC7_SRGB_BLOCK;
					break;
				case VK_FORMAT_BC7_SRGB_BLOCK:
					twin = VK_FORMAT_BC7_UNORM_BLOCK;
					break;
				default:
					break;
			}
			formatListInfo.viewFormatCount = ( twin != VK_FORMAT_UNDEFINED ) ? 2u : 1u;
			if( twin != VK_FORMAT_UNDEFINED )
			{
				viewFormats[1] = twin;
			}
			formatListInfo.pViewFormats = viewFormats;
			imageCreateInfo.pNext = &formatListInfo;
		}

		VmaAllocationCreateInfo allocCreateInfo = {};
		allocCreateInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

		VkResult result = vmaCreateImage( m_VmaAllocator, &imageCreateInfo, &allocCreateInfo, &image, &allocation, NULL );
		assert( result == VK_SUCCESS );
		if( result == VK_SUCCESS )
		{
			R_NoteVmaAlloc();
		}

		texture = deviceManager->GetDevice()->createHandleForNativeTexture( nvrhi::ObjectTypes::VK_Image, image, textureDesc );
	}
	else
#endif
	{
		texture = deviceManager->GetDevice()->createTexture( textureDesc );
	}

	assert( texture );
	if( texture )
	{
		R_NoteGpuTexAlloc();
	}
}

/*
========================
idImage::RotateScratchTexture

WP-RR0 (T1.11): rotate dynamic UploadScratch images across NUM_FRAME_DATA handles
so mid-frame writes never stall in-flight fragment shading from previous frames.
========================
*/
bool idImage::RotateScratchTexture()
{
	if( !tr.IsInitialized() || !texture )
	{
		return false;
	}

	const int curFrame = tr.frameCount;
	if( !scratchRingTextures[0] )
	{
		scratchRingIndex = 0;
	}
	else if( scratchRingLastFrame != curFrame )
	{
		// Advance ring slot at most once per frame so multiple UploadScratch() calls
		// within the same frame never wrap around onto an in-flight frame N-1 / N-2 slot.
		scratchRingIndex = ( scratchRingIndex + 1 ) % NUM_FRAME_DATA;
	}

	if( !scratchRingTextures[scratchRingIndex] )
	{
		const nvrhi::TextureDesc& curDesc = texture->getDesc();
#if defined( USE_AMD_ALLOCATOR )
		const bool hasVmaBacking = ( m_VmaAllocator != NULL && image != VK_NULL_HANDLE );
#else
		const bool hasVmaBacking = false;
#endif
		if( scratchRingIndex == 0 && !hasVmaBacking && curDesc.keepInitialState
				&& curDesc.initialState == nvrhi::ResourceStates::ShaderResource )
		{
			// Adopt the freshly allocated dynamic texture directly into slot 0 without an extra allocation.
			scratchRingTextures[0] = texture;
		}
		else
		{
			nvrhi::TextureDesc desc = curDesc;
			desc.setInitialState( nvrhi::ResourceStates::ShaderResource )
			.setKeepInitialState( true );
			scratchRingTextures[scratchRingIndex] = deviceManager->GetDevice()->createTexture( desc );
			if( !scratchRingTextures[scratchRingIndex] )
			{
				return false;
			}
			R_NoteGpuTexAlloc();
			if( scratchRingIndex == 0 )
			{
				// Evict any cached binding sets referencing the initial texture before releasing it /
				// pushing its VMA VkImage to 3-frame garbage (prevents dangling VkImageView UAF).
				backEnd.EraseBindingCacheReferencing( texture.Get() );
#if defined( USE_AMD_ALLOCATOR )
				if( m_VmaAllocator && image != VK_NULL_HANDLE )
				{
					imageGarbage[ garbageIndex ].Append( image );
					allocationGarbage[ garbageIndex ].Append( allocation );
					image = VK_NULL_HANDLE;
					allocation = NULL;
				}
#endif
			}
		}
	}

	texture = scratchRingTextures[scratchRingIndex];
	scratchRingLastFrame = curFrame;
	return texture != nullptr;
}

/*
========================
idImage::PurgeImage
========================
*/
void idImage::PurgeImage()
{
#if !defined( DMAP )
	FreePendingUpload();
#endif
	// Evict BindingCache / active binding-set references BEFORE releasing handles or deferring
	// VMA VkImages to 3-frame imageGarbage so BindingCache never retains a dangling VkImageView.
	nvrhi::ITexture* curTex = texture.Get();
	if( curTex != nullptr )
	{
		backEnd.EraseBindingCacheReferencing( curTex );
	}
	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		nvrhi::ITexture* ringTex = scratchRingTextures[i].Get();
		if( ringTex != nullptr && ringTex != curTex )
		{
			backEnd.EraseBindingCacheReferencing( ringTex );
		}
		scratchRingTextures[i].Reset();
	}
	texture.Reset();
	scratchRingIndex = 0;
	scratchRingLastFrame = -1;

#if defined( USE_AMD_ALLOCATOR )
	if( m_VmaAllocator && image != VK_NULL_HANDLE )
	{
		imageGarbage[ garbageIndex ].Append( image );
		allocationGarbage[ garbageIndex ].Append( allocation );

		image = VK_NULL_HANDLE;
		allocation = NULL;
	}
#endif

	sampler.Reset();
	isLoaded = false;
	defaulted = false;
	slotFallbackBaseColor = false;
	slotWarnedNoAlpha = false;
}

/*
========================
idImage::Resize
========================
*/
void idImage::Resize( int width, int height )
{
	if( opts.width == width && opts.height == height )
	{
		return;
	}
	opts.width = width;
	opts.height = height;
	AllocImage();
}

#if defined( USE_AMD_ALLOCATOR )
/*
====================
idImage::EmptyGarbage
====================
*/
void idImage::EmptyGarbage()
{
	if( m_VmaAllocator )
	{
		garbageIndex = ( garbageIndex + 1 ) % NUM_FRAME_DATA;

		idList< VkImage >& imagesToFree = imageGarbage[ garbageIndex ];
		idList< VmaAllocation >& allocationsToFree = allocationGarbage[ garbageIndex ];

		const int numAllocations = allocationsToFree.Num();
		for( int i = 0; i < numAllocations; ++i )
		{
			vmaDestroyImage( m_VmaAllocator, imagesToFree[ i ], allocationsToFree[ i ] );
		}

		imagesToFree.Clear();
		allocationsToFree.Clear();
	}
}
#endif
