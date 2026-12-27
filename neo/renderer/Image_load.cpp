/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel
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

#include "../framework/Common_local.h"
#include "RenderCommon.h"
#include "NormalVariance.h"		// TRACK J ( WP-J12 )
#include "DXT/DXTCodec.h"
#include "../framework/Prefetch.h"	// TRACK J ( WP-J12c ), fix check 2: prefetchServing
#include <atomic>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

idCVar image_highPrecisionNormals( "image_highPrecisionNormals", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "Store normal maps (TD_BUMP) as uncompressed 8-bit RGBA8 (1) instead of default 4-channel BC7 (0) to eliminate any residual 4x4 block faceting on smooth metals" );

static const int BOUNCE_DECODE_MAX_TEXELS = 256 * 256;

static bool R_BounceMakeSrgbTable( float* table )
{
	for( int i = 0; i <= 1024; i++ )
	{
		const float v = i / 1024.0f;
		table[i] = ( v <= 0.04045f ) ? v * ( 1.0f / 12.92f ) : idMath::Pow( ( v + 0.055f ) * ( 1.0f / 1.055f ), 2.4f );
	}
	return true;
}

static float R_BounceSrgbToLinear( float c )
{
	static float table[1025];
	static const bool made = R_BounceMakeSrgbTable( table );
	( void )made;
	const float x = ( c > 0.0f ) ? ( ( c < 1.0f ) ? c * 1024.0f : 1024.0f ) : 0.0f;
	const int i = idMath::ClampInt( 0, 1023, idMath::Ftoi( x ) );
	const float f = x - i;
	return table[i] * ( 1.0f - f ) + table[i + 1] * f;
}

static bool R_BounceDecodeLevel( const byte* pic, int width, int height, textureFormat_t format, textureColor_t colorFormat, float* out )
{
	const int n = width * height;
	if( colorFormat == CFM_GREEN_ALPHA )
	{
		for( int i = 0; i < n * 3; i++ )
		{
			out[i] = 1.0f;
		}
		return true;
	}
	switch( format )
	{
		case FMT_RGBA8:
			for( int i = 0; i < n; i++ )
			{
				out[i * 3 + 0] = pic[i * 4 + 0] * ( 1.0f / 255.0f );
				out[i * 3 + 1] = pic[i * 4 + 1] * ( 1.0f / 255.0f );
				out[i * 3 + 2] = pic[i * 4 + 2] * ( 1.0f / 255.0f );
			}
			return true;
		case FMT_RGB565:
			for( int i = 0; i < n; i++ )
			{
				const int v = ( pic[i * 2 + 0] << 8 ) | pic[i * 2 + 1];
				out[i * 3 + 0] = ( ( v >> 11 ) & 31 ) * ( 1.0f / 31.0f );
				out[i * 3 + 1] = ( ( v >> 5 ) & 63 ) * ( 1.0f / 63.0f );
				out[i * 3 + 2] = ( v & 31 ) * ( 1.0f / 31.0f );
			}
			return true;
		case FMT_INT8:
		case FMT_LUM8:
			for( int i = 0; i < n; i++ )
			{
				out[i * 3 + 0] = out[i * 3 + 1] = out[i * 3 + 2] = pic[i] * ( 1.0f / 255.0f );
			}
			return true;
		case FMT_L8A8:
			for( int i = 0; i < n; i++ )
			{
				out[i * 3 + 0] = out[i * 3 + 1] = out[i * 3 + 2] = pic[i * 2] * ( 1.0f / 255.0f );
			}
			return true;
		case FMT_ALPHA:
			for( int i = 0; i < n * 3; i++ )
			{
				out[i] = 1.0f;
			}
			return true;
		case FMT_DXT1:
		case FMT_DXT5:
		{
			if( ( colorFormat != CFM_DEFAULT && colorFormat != CFM_YCOCG_DXT5 ) || ( width & 3 ) != 0 || ( height & 3 ) != 0 )
			{
				return false;
			}
			idTempArray<byte> rgba( n * 4 );
			idDxtDecoder dxt;
			if( format == FMT_DXT1 )
			{
				dxt.DecompressImageDXT1( pic, rgba.Ptr(), width, height );
			}
			else
			{
				dxt.DecompressImageDXT5( pic, rgba.Ptr(), width, height );
			}
			for( int i = 0; i < n; i++ )
			{
				const byte* t = &rgba[i * 4];
				float* o = &out[i * 3];
				if( colorFormat == CFM_YCOCG_DXT5 )
				{
					const float z = 1.0f / ( t[2] * ( 31.875f / 255.0f ) + 1.0f );
					const float co = t[0] * ( 1.0f / 255.0f ) * z;
					const float cg = t[1] * ( 1.0f / 255.0f ) * z;
					const float y = t[3] * ( 1.0f / 255.0f );
					o[0] = idMath::ClampFloat( 0.0f, 1.0f, co - cg + y );
					o[1] = idMath::ClampFloat( 0.0f, 1.0f, cg - 0.50196078f * z + y );
					o[2] = idMath::ClampFloat( 0.0f, 1.0f, -co - cg + 1.00392156f * z + y );
				}
				else
				{
					o[0] = t[0] * ( 1.0f / 255.0f );
					o[1] = t[1] * ( 1.0f / 255.0f );
					o[2] = t[2] * ( 1.0f / 255.0f );
				}
			}
			return true;
		}
		case FMT_BC7:
		case FMT_BC7_SRGB:
		{
			if( colorFormat != CFM_DEFAULT )
			{
				return false;
			}
			idTempArray<byte> rgba( n * 4 );
			idDxtDecoder dxt;
			dxt.DecompressImageBC7( pic, rgba.Ptr(), width, height );
			for( int i = 0; i < n; i++ )
			{
				const byte* t = &rgba[i * 4];
				float* o = &out[i * 3];
				o[0] = t[0] * ( 1.0f / 255.0f );
				o[1] = t[1] * ( 1.0f / 255.0f );
				o[2] = t[2] * ( 1.0f / 255.0f );
			}
			return true;
		}
		default:
			return false;
	}
}

void idImage::BounceKeepLevel( const byte* pic, int width, int height )
{
	if( pic == NULL || width <= 0 || height <= 0 || width * height > BOUNCE_DECODE_MAX_TEXELS )
	{
		ClearBounceAverage();
		return;
	}
	idTempArray<float> texels( width * height * 3 );
	if( !R_BounceDecodeLevel( pic, width, height, opts.format, opts.colorFormat, texels.Ptr() ) )
	{
		ClearBounceAverage();
		return;
	}
	double sum[3] = { 0.0, 0.0, 0.0 };
	double sumLinear[3] = { 0.0, 0.0, 0.0 };
	for( int i = 0; i < width * height; i++ )
	{
		for( int c = 0; c < 3; c++ )
		{
			sum[c] += texels[i * 3 + c];
			sumLinear[c] += R_BounceSrgbToLinear( texels[i * 3 + c] );
		}
	}
	const double inv = 1.0 / ( double )( width * height );
	const idVec3 avgRaw( ( float )( sum[0] * inv ), ( float )( sum[1] * inv ), ( float )( sum[2] * inv ) );
	const idVec3 avgLinear( ( float )( sumLinear[0] * inv ), ( float )( sumLinear[1] * inv ), ( float )( sumLinear[2] * inv ) );
	SetBounceAverage( avgRaw, avgLinear );
}

static void R_BounceKeepFromUpload( idImage* image, const idBinaryImage& im, const idImageOpts& opts )
{
	if( opts.textureType != DTT_2D )
	{
		image->ClearBounceAverage();
		return;
	}
	const bool dxt = ( opts.format == FMT_DXT1 || opts.format == FMT_DXT5 );
	int pick = -1;
	for( int i = 0; i < im.NumImages(); i++ )
	{
		const bimageImage_t& img = im.GetImageHeader( i );
		if( img.destZ != 0 || img.width * img.height > BOUNCE_DECODE_MAX_TEXELS || ( dxt && ( ( img.width & 3 ) != 0 || ( img.height & 3 ) != 0 ) ) )
		{
			continue;
		}
		if( pick < 0 || img.width * img.height < im.GetImageHeader( pick ).width * im.GetImageHeader( pick ).height )
		{
			pick = i;
		}
	}
	if( pick >= 0 )
	{
		const bimageImage_t& img = im.GetImageHeader( pick );
		image->BounceKeepLevel( im.GetImageData( pick ), img.width, img.height );
	}
	else
	{
		image->ClearBounceAverage();
	}
}

bool R_IntensityLightImageName( const char* name );	// BinaryImage.cpp, VB ( light image banding )
#if !defined( _WIN32 )
	#include <sys/stat.h>			// TRACK J ( WP-J12c ), review fix F10: the exact name of a base on disk
#endif

/*
================
BitsForFormat
================
*/
int BitsForFormat( textureFormat_t format )
{
	switch( format )
	{
		case FMT_NONE:
			return 0;
		case FMT_RGBA8:
		case FMT_SRGBA8:
			return 32;
		case FMT_XRGB8:
			return 32;
		case FMT_RGB565:
			return 16;
		case FMT_L8A8:
			return 16;
		case FMT_ALPHA:
			return 8;
		case FMT_LUM8:
			return 8;
		case FMT_INT8:
			return 8;
		case FMT_DXT1:
			return 4;
		case FMT_DXT5:
			return 8;
		// RB: added ETC compression
		case FMT_ETC1_RGB8_OES:
			return 4;
		case FMT_SHADOW_ARRAY:
			return ( 32 * 6 );
		case FMT_RG16F:
			return 32;
		case FMT_RGBA16F:
			return 64;
		case FMT_RGBA16S:
			return 64;
		case FMT_RGBA32F:
			return 128;
		case FMT_R32F:
			return 32;
		case FMT_R11G11B10F:
			return 32;
		case FMT_BC6H:
			return 8;
		case FMT_BC7:
			return 8;
		case FMT_BC7_SRGB:
			return 8;
		// RB end
		case FMT_DEPTH:
			return 32;
		case FMT_DEPTH_STENCIL:
			return 32;
		case FMT_X16:
			return 16;
		case FMT_Y16_X16:
			return 32;
		case FMT_R8F:
			return 8;
		default:
			assert( 0 );
			return 0;
	}
}

int BlockSizeForFormat( const textureFormat_t& format )
{
	switch( format )
	{
		case FMT_NONE:
			return 0;
		case FMT_DXT1:
			return 8;
		case FMT_DXT5:
			return 16;
		case FMT_BC6H:
			return 16;
		case FMT_BC7:
		case FMT_BC7_SRGB:
			return 16;
		default:
			return 1;
	}
}

/*
=========================
GetRowBytes
Returns the row bytes for the given image.
=========================
*/
int GetRowPitch( const textureFormat_t& format, int width )
{
	bool bc = ( format == FMT_DXT1 || format == FMT_DXT5 || format == FMT_BC6H || format == FMT_BC7 || format == FMT_BC7_SRGB );

	if( bc )
	{
		int blockSize = BlockSizeForFormat( format );
		return std::max( 1, ( width + 3 ) / 4 ) * blockSize;
	}

	int bpe = BitsForFormat( format );
	return width * ( bpe / 8 );
}

/*
========================
idImage::DeriveOpts
========================
*/
ID_INLINE void idImage::DeriveOpts()
{
	if( opts.format == FMT_NONE )
	{
		opts.colorFormat = CFM_DEFAULT;

		switch( usage )
		{
			case TD_COVERAGE:
				opts.format = FMT_DXT1;
				opts.colorFormat = CFM_GREEN_ALPHA;
				break;

			// WP-BC7-SLOTS: same BC7_UNORM_SRGB + gamma mips as TD_DIFFUSE; R_BC7ShouldUseAlpha keeps its linear .a mask
			case TD_DIFFUSE_SLOT:
			case TD_DIFFUSE:
				// TD_DIFFUSE gets only set to when its a diffuse texture for an interaction
				opts.gammaMips = true;
				opts.format = FMT_BC7_SRGB;
				opts.colorFormat = CFM_DEFAULT;
				break;

			case TD_SPECULAR:
				opts.gammaMips = false;
				opts.format = FMT_DXT1;
				opts.colorFormat = CFM_DEFAULT;
				break;

			case TD_SPECULAR_PBR_RMAO:
				opts.gammaMips = false;
				opts.format = FMT_BC7;
				opts.colorFormat = CFM_DEFAULT;
				break;

			case TD_SPECULAR_PBR_RMAOD:
				opts.gammaMips = false;
				opts.format = FMT_BC7;
				opts.colorFormat = CFM_DEFAULT;
				break;

			case TD_DEFAULT:
				opts.gammaMips = true;
				opts.format = R_IntensityLightImageName( GetName() ) ? FMT_RGBA8 : FMT_BC7;
				opts.colorFormat = CFM_DEFAULT;
				break;

			case TD_BUMP:
				opts.format = image_highPrecisionNormals.GetBool() ? FMT_RGBA8 : FMT_BC7;
				opts.colorFormat = CFM_NORMAL_DXT5;
				break;

			case TD_FONT:
				opts.format = FMT_DXT1;
				opts.colorFormat = CFM_GREEN_ALPHA;
				opts.numLevels = 4; // We only support 4 levels because we align to 16 in the exporter
				opts.gammaMips = true;
				break;

			case TD_LIGHT:
				// RB: TODO check binary format version
				// D3 BFG assets require RGB565 but it introduces color banding
				// mods would prefer FMT_RGBA8
#if defined(STANDALONE)
				opts.format = FMT_RGBA8;
#else
				opts.format = FMT_RGB565;
#endif
				opts.gammaMips = true;
				break;

			case TD_LOOKUP_TABLE_MONO:
				opts.format = FMT_INT8;
				break;

			case TD_LOOKUP_TABLE_ALPHA:
				opts.format = FMT_ALPHA;
				break;

			case TD_LOOKUP_TABLE_RGB1:
			case TD_LOOKUP_TABLE_RGBA:
				opts.format = FMT_RGBA8;
				break;

			case TD_HDR_LIGHTPROBE:
				opts.format = FMT_BC6H;
				break;

			case TD_HDRI:
				opts.format = FMT_BC6H;
				//opts.numLevels = 1;
				break;

			// motorsep 05-17-2015; added this for uncompressed cubemap/skybox textures
			case TD_HIGHQUALITY_CUBE:
				opts.colorFormat = CFM_DEFAULT;
				opts.format = FMT_RGBA8;
				opts.gammaMips = true;
				break;


			//------------------------
			// Render targets only
			//------------------------

			case TD_DEPTH:
				opts.format = FMT_DEPTH;
				break;

			case TD_DEPTH_STENCIL:
				opts.format = FMT_DEPTH_STENCIL;
				break;

			case TD_SHADOW_ARRAY:
				opts.format = FMT_SHADOW_ARRAY;
				break;

			case TD_RG16F:
				opts.format = FMT_RG16F;
				break;

			case TD_RGBA16F:
				opts.format = FMT_RGBA16F;
				break;

			case TD_R11G11B10F:		// TRACK J ( WP-J29 )
				opts.format = FMT_R11G11B10F;
				break;

			case TD_RGBA16S:
				opts.format = FMT_RGBA16S;
				break;

			case TD_RGBA32F:
				opts.format = FMT_RGBA32F;
				break;

			case TD_R32F:
				opts.format = FMT_R32F;
				break;

			case TD_R8F:
				opts.format = FMT_R8F;
				break;

			default:
				assert( false );
				opts.format = FMT_RGBA8;
		}
	}

	if( opts.numLevels == 0 )
	{
		opts.numLevels = 1;

		if( filter == TF_LINEAR || filter == TF_NEAREST )
		{
			// don't create mip maps if we aren't going to be using them
		}
		else
		{
			int	temp_width = opts.width;
			int	temp_height = opts.height;
			while( temp_width > 1 || temp_height > 1 )
			{
				temp_width >>= 1;
				temp_height >>= 1;
				// ---- MS ( M2 ) ----
				if( !opts.mipFilter && ( opts.format == FMT_DXT1 || opts.format == FMT_DXT5 || opts.format == FMT_BC6H || opts.format == FMT_BC7 || opts.format == FMT_BC7_SRGB || opts.format == FMT_ETC1_RGB8_OES ) &&
				// ---- END MS ----
						( ( temp_width & 0x3 ) != 0 || ( temp_height & 0x3 ) != 0 ) )
				{
					break;
				}
				opts.numLevels++;
			}
		}
	}
}

/*
========================
idImage::AllocImage
========================
*/
void idImage::AllocImage( const idImageOpts& imgOpts, textureFilter_t tf, textureRepeat_t tr )
{
	filter = tf;
	repeat = tr;
	opts = imgOpts;
	DeriveOpts();
	AllocImage();
}

/*
================
GenerateImage
================
*/
void idImage::GenerateImage( const byte* pic, int width, int height, textureFilter_t filterParm, textureRepeat_t repeatParm, textureUsage_t usageParm, nvrhi::ICommandList* commandList, bool isRenderTarget, bool isUAV, uint sampleCount, cubeFiles_t _cubeFiles )
{
	PurgeImage();

	filter = filterParm;
	repeat = repeatParm;
	usage = usageParm;
	cubeFiles = _cubeFiles;

	opts.textureType = ( sampleCount > 1 ) ? DTT_2D_MULTISAMPLE : DTT_2D;
	opts.width = width;
	opts.height = height;
	opts.numLevels = 0;
	opts.samples = sampleCount;
	opts.isRenderTarget = isRenderTarget;
	opts.isUAV = isUAV;
	// ---- MS ( M-name ) ----
	opts.mipFilter = false;
	// ---- END MS ----
	opts.format = FMT_NONE;
	opts.colorFormat = CFM_DEFAULT;
	opts.gammaMips = false;

	// RB
	if( cubeFiles == CF_2D_PACKED_MIPCHAIN )
	{
		opts.width = width * ( 2.0f / 3.0f );
	}

	DeriveOpts();

	// RB: allow pic == NULL for internal framebuffer images
	if( pic == NULL || opts.textureType == DTT_2D_MULTISAMPLE )
	{
		ClearBounceAverage();
		AllocImage();
		isLoaded = true;
	}
	else
	{
		idBinaryImage im( GetName() );
		if( cubeFiles == CF_2D_PACKED_MIPCHAIN )
		{
			im.Load2DAtlasMipchainFromMemory( width, opts.height, pic, opts.numLevels, opts.format, opts.colorFormat );
		}
		else
		{
			// ---- MS ( M-rgba ) ----
			im.Load2DFromMemory( width, height, pic, opts.numLevels, opts.format, opts.colorFormat, opts.gammaMips, usage, repeat, 0, false );
			// ---- END MS ----
		}

		// don't show binarize info for generated images
		common->LoadPacifierBinarizeEnd();

		R_BounceKeepFromUpload( this, im, opts );

		highPrecisionNormalOn = ( usage == TD_BUMP ) ? image_highPrecisionNormals.GetBool() : false;

		AllocImage();

#if defined( USE_NVRHI ) && !defined( DMAP )
		if( commandList )
		{
			commandList->beginTrackingTextureState( texture, nvrhi::AllSubresources, nvrhi::ResourceStates::Common );

			for( int i = 0; i < im.NumImages(); i++ )
			{
				const bimageImage_t& img = im.GetImageHeader( i );
				const byte* data = im.GetImageData( i );

				int rowPitch = GetRowPitch( opts.format, img.width );
				commandList->writeTexture( texture, img.destZ, img.level, data, rowPitch );
			}

			commandList->setPermanentTextureState( texture, nvrhi::ResourceStates::ShaderResource );
			commandList->commitBarriers();
			backEnd.ResetGraphicsStateCache();
		}
#else
		/*
		for( int i = 0; i < im.NumImages(); i++ )
		{
			const bimageImage_t& img = im.GetImageHeader( i );
			const byte* data = im.GetImageData( i );
			SubImageUpload( img.level, 0, 0, img.destZ, img.width, img.height, data );
		}
		*/
#endif

		isLoaded = true;
	}
	// RB end
}

/*
====================
GenerateCubeImage

Non-square cube sides are not allowed
====================
*/
void idImage::GenerateCubeImage( const byte* pic[6], int size, textureFilter_t filterParm, textureUsage_t usageParm, nvrhi::ICommandList* commandList )
{
	PurgeImage();

	filter = filterParm;
	repeat = TR_CLAMP;
	usage = usageParm;
	cubeFiles = CF_NATIVE;

	opts.textureType = DTT_CUBIC;
	opts.width = size;
	opts.height = size;
	opts.numLevels = 0;
	DeriveOpts();

	// if we don't have a rendering context, just return after we
	// have filled in the parms.  We must have the values set, or
	// an image match from a shader before the render starts would miss
	// the generated texture
#if !defined( DMAP )
	if( !tr.IsInitialized() )
	{
		return;
	}
#endif

	idBinaryImage im( GetName() );
	im.LoadCubeFromMemory( size, pic, opts.numLevels, opts.format, opts.gammaMips );

	// don't show binarize info for generated images
	common->LoadPacifierBinarizeEnd();

	AllocImage();

#if defined( USE_NVRHI ) && !defined( DMAP )
	//const nvrhi::FormatInfo& info = nvrhi::getFormatInfo( texture->getDesc().format );
	//bytesPerPixel = info.bytesPerBlock;

	commandList->beginTrackingTextureState( texture, nvrhi::AllSubresources, nvrhi::ResourceStates::Common );

	for( int i = 0; i < im.NumImages(); i++ )
	{
		const bimageImage_t& img = im.GetImageHeader( i );
		const byte* data = im.GetImageData( i );

		commandList->writeTexture( texture, 0, img.level, data, GetRowPitch( opts.format, img.width ) );
	}

	commandList->setPermanentTextureState( texture, nvrhi::ResourceStates::ShaderResource );
	commandList->commitBarriers();
	backEnd.ResetGraphicsStateCache();
	ClearBounceAverage();
#else
	/*
	for( int i = 0; i < im.NumImages(); i++ )
	{
		const bimageImage_t& img = im.GetImageHeader( i );
		const byte* data = im.GetImageData( i );
		SubImageUpload( img.level, 0, 0, img.destZ, img.width, img.height, data );
	}
	*/
#endif

	isLoaded = true;
}

// RB begin
void idImage::GenerateShadowArray( int width, int height, textureFilter_t filterParm, textureRepeat_t repeatParm, textureUsage_t usageParm, nvrhi::ICommandList* commandList )
{
	PurgeImage();

	filter = filterParm;
	repeat = repeatParm;
	usage = usageParm;
	cubeFiles = CF_2D_ARRAY;

	opts.textureType = DTT_2D_ARRAY;
	opts.width = width;
	opts.height = height;
	opts.numLevels = 0;
	opts.isRenderTarget = true;

	DeriveOpts();

	// The image will be uploaded to the gpu on a deferred state.
	AllocImage();

	isLoaded = true;
}
// RB end


/*
===============
GetGeneratedName

name contains GetName() upon entry
===============
*/
void idImage::GetGeneratedName( idStr& _name, const textureUsage_t& _usage, const cubeFiles_t& _cube, int _mipFilter, byte _coverageThreshold )
{
	GetGeneratedName( _name, _usage, _cube, _mipFilter, _coverageThreshold, false );
}

void idImage::GetGeneratedName( idStr& _name, const textureUsage_t& _usage, const cubeFiles_t& _cube, int _mipFilter, byte _coverageThreshold, bool _highPrecisionNormal )
{
	idStrStatic< 64 > extension;

	_name.ExtractFileExtension( extension );
	_name.StripFileExtension();

	_name += va( "#__%02d%02d", ( int )_usage, ( int )_cube );
	// ---- MS ( M-name ) ----
	if( _mipFilter != 0 )
	{
		_name += va( "_m%d", _mipFilter );
		if( _usage == TD_COVERAGE && _coverageThreshold != 0 )
		{
			_name += va( "_c%02x", ( unsigned int )_coverageThreshold );
		}
	}
	// ---- END MS ----
	if( _usage == TD_BUMP && _highPrecisionNormal )
	{
		_name += "_hp";
	}
	if( extension.Length() > 0 )
	{
		_name.SetFileExtension( extension );
	}
}

//puncho - instruments (P2 review): the frontend (the game thread under smp) and the backend both load images, so the
// sum is atomic; std::atomic because idSysInterlockedInteger is 32 bits and a session can load more than 4 GB
static std::atomic<uint64> imageLoadBytes( 0 );

uint64 R_GetImageLoadBytes()
{
	return imageLoadBytes.load( std::memory_order_relaxed );
}

// ---- TRACK J ( WP-J12 ) ----
#if !defined( DMAP )
/*
===============
R_NormalVarianceSideFileWhole

fix check G4: a side file is whole when its length is exactly its header and every level's header and dataSize, read
from the file itself. LoadFromGeneratedFile accepts a short last read, so a file cut inside its last level ( a crash, or
a full disk before G2 ) would upload whatever the buffer held; such a file, or one with bytes after its last level, is a
miss. The file is left at its start for LoadFromGeneratedFile
===============
*/
static bool R_NormalVarianceSideFileWhole( idFile* file )
{
	const int length = file->Length();
	bimageFile_t header;
	if( length < ( int )sizeof( header ) || file->Read( &header, sizeof( header ) ) != ( int )sizeof( header ) )
	{
		return false;
	}
	int numLevels = header.numLevels;
	int textureType = header.textureType;
	idSwap::Big( numLevels );
	idSwap::Big( textureType );
	if( textureType != DTT_2D || numLevels < 1 || numLevels > MAX_TEXTURE_LEVELS )
	{
		return false;
	}
	int64 expected = sizeof( header );
	for( int i = 0; i < numLevels; i++ )
	{
		bimageImage_t level;
		if( file->Read( &level, sizeof( level ) ) != ( int )sizeof( level ) )
		{
			return false;
		}
		int dataSize = level.dataSize;
		idSwap::Big( dataSize );
		expected += ( int64 )sizeof( level ) + dataSize;
		if( dataSize <= 0 || expected > length || file->Seek( dataSize, FS_SEEK_CUR ) != 0 )
		{
			return false;
		}
	}
	return ( expected == length ) && ( file->Seek( 0, FS_SEEK_SET ) == 0 );
}

enum nvSideFile_t
{
	NVS_BASE,		// not a chain the bake takes, or the bake failed: upload the base
	NVS_SIDE,		// nv holds the side file, read or made here: upload it
	NVS_WANTED		// the backend's first bind found no matching side file and may not make one: upload the base, mark it
};

/*
===============
R_LoadNormalVarianceSideFile

The base's _nv2 side file into nv ( WP-J12b: _nv2, so WP-J12's _nv files are neither read nor overwritten ). Its name
is the base's resolved generated name with _nv2 ( mode 0 and mode 1's shipped fallback share #__0300_nv2; mode 1 with a
source has #__0300_m1_nv2; R_NormalVarianceSideName ), its key the base's CRC where a generated
file keeps its source time, and its header and every level's size are checked against the base's.

On a miss it is derived from the base and written, only when mayBake: the backend's first bind ( SetCurrentImage, on
the render thread while the game thread runs ) never derives, writes or calls the pacifier ( review fix F1 ). It is
written under fs_basepath, else under fs_savepath, which reads search first ( F3 ); a side file found stale under
fs_savepath is written there first, so the new one is the one read. When neither can be written the derived file
still serves this load, with one warning a session
===============
*/
static nvSideFile_t R_LoadNormalVarianceSideFile( const idBinaryImage& base, const char* generatedName, idBinaryImage& nv, bool mayBake, bool showPacifier )
{
	if( !R_NormalVarianceEligible( base ) )
	{
		return NVS_BASE;
	}
	const uint32 key = R_NormalVarianceBaseCRC( base );
	idStr sideName;
	R_NormalVarianceSideName( sideName, generatedName );
	nv.SetName( sideName );
	idStr fileName;
	idBinaryImage::GetGeneratedFileName( fileName, sideName );

	// one walk of the search paths ( review fix F5 ): the file found, read with the base's key
	const char* reason = "side file not found";
	bool staleInSavePath = false;
	const idStr savePathFile = fileSystem->RelativePathToOSPath( fileName, "fs_savepath" );
	{
		idFileLocal file( fileSystem->OpenFileRead( fileName ) );
		if( file != NULL )
		{
			if( !R_NormalVarianceSideFileWhole( file ) )
			{
				reason = "side file cut short or overlong";		// fix check G4: a crash or a full disk mid-write
			}
			else if( nv.LoadFromGeneratedFile( file, ( ID_TIME_T )key ) )
			{
				// the key again here: LoadFromGeneratedFile skips its own comparison in production mode
				const bimageFile_t& baseHeader = base.GetFileHeader();
				const bimageFile_t& nvHeader = nv.GetFileHeader();
				bool matches = ( nvHeader.sourceFileTime == ( ID_TIME_T )key && nvHeader.textureType == baseHeader.textureType && nvHeader.format == baseHeader.format
								 && ( nvHeader.format == FMT_DXT5 || nvHeader.format == FMT_RGBA8 || nvHeader.format == FMT_BC7 )
								 && nvHeader.colorFormat == CFM_NORMAL_DXT5_NV && nvHeader.width == baseHeader.width && nvHeader.height == baseHeader.height
								 && nvHeader.numLevels == baseHeader.numLevels && nv.NumImages() == base.NumImages() );
				for( int i = 0; matches && i < base.NumImages(); i++ )
				{
					const bimageImage_t& baseLevel = base.GetImageHeader( i );
					const bimageImage_t& nvLevel = nv.GetImageHeader( i );
					matches = ( nvLevel.level == baseLevel.level && nvLevel.destZ == baseLevel.destZ && nvLevel.width == baseLevel.width
								&& nvLevel.height == baseLevel.height && nvLevel.dataSize == baseLevel.dataSize );
				}
				if( matches )
				{
					return NVS_SIDE;
				}
				reason = "side file does not match its base";
			}
			else
			{
				reason = "base changed";		// a file of another key ( its base was rebuilt ), or a damaged one
			}
			staleInSavePath = ( savePathFile.Icmp( file->GetFullPath() ) == 0 );
		}
	}
	if( !mayBake )
	{
		return NVS_WANTED;
	}

	if( showPacifier )
	{
		commonLocal.LoadPacifierBinarizeFilename( sideName.c_str(), va( "binarize: normal variance, %s ( key %08x )", reason, key ) );
		R_NormalVariancePacifierBegin( base.GetFileHeader().width, base.GetFileHeader().height );		// the reviews of 2026-12-01
	}
	const bool derived = nv.DeriveNormalVarianceFrom( base, showPacifier ? R_NormalVariancePacifierStep : NULL );
	if( showPacifier )
	{
		R_NormalVariancePacifierEnd( sideName.c_str() );
	}
	if( derived )
	{
		bool saved;
		if( staleInSavePath )
		{
			// fix check G3: fs_savepath is read first, so a copy under fs_basepath is read only once the stale one there
			// is gone; a write that opened it and then failed has removed it ( G2 ), one that could not open it has not
			saved = nv.WriteGeneratedFileUnder( ( ID_TIME_T )key, "fs_savepath" );
			if( !saved )
			{
				idFileLocal stale( fileSystem->OpenExplicitFileRead( savePathFile ) );
				saved = ( stale == NULL ) && nv.WriteGeneratedFileUnder( ( ID_TIME_T )key, "fs_basepath" );
			}
		}
		else
		{
			saved = nv.WriteGeneratedFileUnder( ( ID_TIME_T )key, "fs_basepath" ) || nv.WriteGeneratedFileUnder( ( ID_TIME_T )key, "fs_savepath" );
		}
		if( !saved )
		{
			// only the main thread gets here
			static bool warned = false;
			if( !warned )
			{
				warned = true;
				idLib::Warning( "image_normalVariance: cannot write side files where loads read them ( fs_basepath, fs_savepath; first '%s' ): each load derives them again", fileName.c_str() );
			}
		}
	}
	if( showPacifier )
	{
		commonLocal.LoadPacifierBinarizeEnd();
	}
	return derived ? NVS_SIDE : NVS_BASE;
}

/*
===============
R_NormalVarianceBaseIsLoose

WP-J12c ( review 3 ): true when the base was read from exactly the loose file under fs_basepath that a packed base's
rename replaces ( the same test as the side file's staleInSavePath ). A copy under fs_savepath ( read first ), in
another layer or inside a pack is not: rewriting the fs_basepath file would leave the one read as it was, and each load
would bake again. Review fix F5: a file the prefetch store served ( an idFile_Memory ) carries only its relative name, as
a pack's entry does, so it is not loose either; that load takes the side file, and the next load without the store
packs it. Review fix F10: on POSIX the path is compared exactly, and the exact name must be on disk: OpenOSFile falls
back to a case-folded name only when the exact one is missing, and fullPath keeps the requested spelling either way, so
a base found by case folding takes the side file and no second, differently-cased copy is made. Main thread only
===============
*/
static bool R_NormalVarianceBaseIsLoose( const nvBaseFile_t& baseFile, const char* generatedName )
{
	idStr fileName;
	idBinaryImage::GetGeneratedFileName( fileName, generatedName );
	const idStr basePathFile = fileSystem->RelativePathToOSPath( fileName, "fs_basepath" );
#if defined( _WIN32 )
	return ( basePathFile.Icmp( baseFile.fullPath ) == 0 );
#else
	struct stat exact;
	return ( basePathFile.Cmp( baseFile.fullPath ) == 0 ) && ( stat( basePathFile.c_str(), &exact ) == 0 ) && S_ISREG( exact.st_mode );
#endif
}

/*
===============
R_NormalVarianceBaseFromStore

WP-J12c, fix check 2: true when the base may have come from the prefetch store: the store is serving and the file
carries only its relative name. That is no lasting reason not to pack it ( the next load reads the loose file ), so a
pack owed stays for it. A pack's entry, which also carries its relative name, keeps it for one load more at most
===============
*/
static bool R_NormalVarianceBaseFromStore( const nvBaseFile_t& baseFile, const char* generatedName )
{
	if( !prefetchServing )
	{
		return false;
	}
	idStr fileName;
	idBinaryImage::GetGeneratedFileName( fileName, generatedName );
	return ( fileName.Cmp( baseFile.fullPath ) == 0 );
}

/*
===============
R_PackNormalVarianceInPlace

WP-J12c, the director's decision 6.2: a plain own base packed into packed and written over its file
( idBinaryImage::WritePackedGeneratedFile: a temporary file renamed over it ), then its orphan _nv2 side file removed
( decision 7 ). The temporary file is opened before the bake, so a folder that cannot be written costs no bake: the
load takes the side file, under fs_savepath if need be, and the next load reads that. False, the base on disk as it
was, on any failure. Main thread only
===============
*/
static bool R_PackNormalVarianceInPlace( const idBinaryImage& base, const char* generatedName, idBinaryImage& packed, bool showPacifier )
{
	idFile* temporary = R_NormalVarianceOpenTemporary( generatedName );
	if( temporary == NULL )
	{
		return false;
	}
	if( showPacifier )
	{
		commonLocal.LoadPacifierBinarizeFilename( generatedName, "binarize: normal variance packed into its base" );
		R_NormalVariancePacifierBegin( base.GetFileHeader().width, base.GetFileHeader().height );		// the reviews of 2026-12-01
	}
	// a failed bake leaves packed empty, and the write then removes the temporary file
	packed.PackNormalVarianceFrom( base, showPacifier ? R_NormalVariancePacifierStep : NULL );
	if( showPacifier )
	{
		R_NormalVariancePacifierEnd( generatedName );
	}
	const bool written = ( packed.WritePackedGeneratedFile( base.GetFileHeader().sourceFileTime, temporary ) != FILE_NOT_FOUND_TIMESTAMP );
	if( written )
	{
		R_NormalVarianceRemoveSideFile( generatedName );
	}
	if( showPacifier )
	{
		commonLocal.LoadPacifierBinarizeEnd();
	}
	return written;
}
#endif
// ---- END TRACK J ----

// ---- MS ( M-name ): one rule for the load and for PrepareSettingsReload's test ( 2026-12-01 ) ----
// whether an image takes image_mipFilter's mode-1 chain. A leading '_' is reserved for the engine's own generated or
// placeholder images ( a render target, a scratch image, or a placeholder such as the decl manager's _emptyName for a
// material with no image, which no file holds and is defaulted; ImageFromFile's lookup treats such names as built in
// too ): they never take mode 1, even where a file of that name exists, so a texture of a mod or map must not begin
// with '_' ( the reviews of 2026-12-01, Neon 4 ). The load took mode 1 for _emptyName while the test did not, so with
// image_mipFilter 1 on by default it was purged at the second level load of every session
static bool R_ImageTakesMipFilter( const idStr& name, textureUsage_t usage, cubeFiles_t cubeFiles, textureFilter_t filter )
{
	return ( name.Length() > 0 && name[0] != '_' ) && R_UseMipFilterFor2D( usage, cubeFiles, filter );
}
// ---- END MS ----

#if !defined( DMAP )
struct idImagePendingUpload
{
	idBinaryImage*	image;
	idImageOpts		opts;
	textureRepeat_t	repeat;
	ID_TIME_T		sourceFileTime;
	ID_TIME_T		binaryFileTime;
	idStr			generatedName;
	nvBaseFile_t	baseFile;
	bool			packedBaked;
	bool			loadedSlotFallback;
	bool			hasSource;
	bool			useMipFilter;
	bool			useHighPrecisionNormal;

	idImagePendingUpload()
		: image( NULL )
		, repeat( TR_REPEAT )
		, sourceFileTime( FILE_NOT_FOUND_TIMESTAMP )
		, binaryFileTime( FILE_NOT_FOUND_TIMESTAMP )
		, packedBaked( false )
		, loadedSlotFallback( false )
		, hasSource( false )
		, useMipFilter( false )
		, useHighPrecisionNormal( false )
	{
	}

	~idImagePendingUpload()
	{
		delete image;
		image = NULL;
	}
};

bool idImage::FreePendingUpload()
{
	idImagePendingUpload* p = pendingUpload.exchange( nullptr, std::memory_order_acq_rel );
	delete p;
	return p != nullptr;
}

void idImage::UploadBinaryImage( bool fromBackEnd, nvrhi::ICommandList* commandList,
								 const idBinaryImage& im, const idBinaryImage& packed, bool packedBaked,
								 const nvBaseFile_t& baseFile, const char* generatedName,
								 bool hasSource, bool loadedSlotFallback )
{
	// ---- TRACK J ( WP-J12, WP-J12c ) ----
	// a normal map's levels carry the bumpiness they lost in red and blue, which the shaders read only with
	// image_normalVariance on. Three states ( the director's decision 8 ):
	// - packed: the base holds them itself ( a conversion of this build, or a trailer of this bake or a later one ), and
	//   is uploaded as it is with the setting on or off, opts.colorFormat CFM_NORMAL_DXT5;
	// - side file: with the setting on, its _nv2 side file is uploaded in place of the base it was derived from ( same
	//   header, sizes, x and y ), opts.colorFormat CFM_NORMAL_DXT5_NV;
	// - plain: the base as it is.
	// With the setting on, in this order ( decision 6 ): a packed base is uploaded; a plain base with a source, on the main
	// thread, read from exactly the loose file under fs_basepath a rewrite replaces, is packed in place; anything else ( a
	// pack, a copy under fs_savepath, no source, production mode, a damaged base, a base the prefetch store served ) takes
	// its side file, which the backend's first bind only reads ( review fix F1 of J-c ): with none it uploads the base and
	// marks the image, and the next level load or reloadImages loads it again on the main thread, which packs it or makes
	// the side file. With the setting off, a base converted plain where packing may not write ( review fix F2 ) is packed
	// in place the same way. A pack in place that fails is not tried again this session ( review fix F4 ). On any failure
	// the base as it is
	idBinaryImage nv( "" );
	idBinaryImage inPlace( "" );
	normalVarianceOn = image_normalVariance.GetBool();
	normalVarianceWanted = false;
	normalVariancePacked = false;
	normalVariancePackedChecked = false;
	nvSideFile_t sideFile = NVS_BASE;
	const idBinaryImage* uploadFrom = &im;
	if( usage == TD_BUMP && opts.textureType == DTT_2D && ( opts.format == FMT_DXT5 || opts.format == FMT_RGBA8 || opts.format == FMT_BC7 ) && opts.colorFormat == CFM_NORMAL_DXT5 && opts.numLevels > 1 )
	{
		if( packedBaked )
		{
			// review fix F1: baked by this conversion, uploaded from memory whether its write succeeded or not
			normalVariancePacked = true;
			normalVariancePackedChecked = true;
			uploadFrom = &packed;
		}
		else if( baseFile.packVersion >= NORMAL_VARIANCE_PACK_VERSION )
		{
			normalVariancePacked = true;		// a later bake's too: never rewritten by this one ( decision 2 )
			normalVariancePackedChecked = baseFile.crcChecked;
		}
		else
		{
			const bool showPacifier = !fromBackEnd && !globalImages->cacheImages && common->LoadPacifierRunning();
			if( ( normalVarianceOn || normalVariancePackOwed ) && !fromBackEnd && hasSource && !normalVariancePackFailed && R_NormalVarianceBaseMayPack( baseFile )
					&& R_NormalVarianceEligible( im ) && R_NormalVarianceBaseIsLoose( baseFile, generatedName ) )
			{
				normalVariancePacked = R_PackNormalVarianceInPlace( im, generatedName, inPlace, showPacifier );
				normalVariancePackFailed = !normalVariancePacked;
				if( normalVariancePacked )
				{
					normalVariancePackedChecked = true;
					uploadFrom = &inPlace;
				}
			}
			if( !normalVariancePacked && normalVarianceOn )
			{
				sideFile = R_LoadNormalVarianceSideFile( im, generatedName, nv, !fromBackEnd, showPacifier );
			}
		}
		// review fix F2: a main-thread load settles a pack owed, packed or not ( a base it may not pack for a lasting
		// reason, under fs_savepath, in a pack, found by case folding, without a source, ineligible, or after a failed
		// pack, is not purged again for it ); the backend's first bind leaves it for the next level load, and so does
		// ( fix check 2 ) a load whose base the prefetch store served
		if( normalVariancePacked || ( !fromBackEnd && !R_NormalVarianceBaseFromStore( baseFile, generatedName ) ) )
		{
			normalVariancePackOwed = false;
		}
	}
	normalVarianceWanted = ( sideFile == NVS_WANTED );
	if( sideFile == NVS_SIDE )
	{
		opts.colorFormat = CFM_NORMAL_DXT5_NV;
		uploadFrom = &nv;
	}
	const idBinaryImage& upload = *uploadFrom;
	// ---- END TRACK J ----

	highPrecisionNormalOn = ( usage == TD_BUMP ) ? image_highPrecisionNormals.GetBool() : false;

	AllocImage();
	slotFallbackBaseColor = loadedSlotFallback;
	slotWarnedNoAlpha = false;

#if defined( USE_NVRHI )
	commandList->beginTrackingTextureState( texture, nvrhi::AllSubresources, nvrhi::ResourceStates::Common );

	// ---- TRACK J ( WP-J12 ) ----
	for( int i = 0; i < upload.NumImages(); i++ )
	{
		const bimageImage_t& img = upload.GetImageHeader( i );
		const byte* pic = upload.GetImageData( i );

		commandList->writeTexture( texture, img.destZ, img.level, pic, GetRowPitch( opts.format, img.width ) );
	}
	// ---- END TRACK J ----
	commandList->setPermanentTextureState( texture, nvrhi::ResourceStates::ShaderResource );
	commandList->commitBarriers();
	backEnd.ResetGraphicsStateCache();
	R_BounceKeepFromUpload( this, upload, opts );
#endif

	isLoaded.store( true, std::memory_order_release );
}
#endif

/*
===============
ActuallyLoadImage

Absolutely every image goes through this path
On exit, the idImage will have a valid OpenGL texture number that can be bound
===============
*/
void idImage::ActuallyLoadImage( bool fromBackEnd, nvrhi::ICommandList* commandList )
{
	//puncho - P2b.0.4b: every call is a span, the already-loaded return included; the kind is read off the name only
	// while spans run. imageBytes is the image's share of imageLoadBytes, so the IMG_* rows sum to the phase rows
	idScopedLoadSpan imageSpan( SPAN_IMG_MAT );
	if( imageSpan.IsOn() )
	{
		if( imgName.Find( "_lightgrid_", false ) >= 0 )
		{
			imageSpan.span = SPAN_IMG_GRID;
		}
		else if( imgName.Find( "_envprobe_", false ) >= 0 )
		{
			imageSpan.span = SPAN_IMG_PROBE;
		}
		else if( generatorFunction )
		{
			imageSpan.span = SPAN_IMG_GEN;
		}
	}

	// RB: might have been called doubled by nested LoadDeferredImages
	if( isLoaded.load( std::memory_order_acquire ) )
	{
		return;
	}

	// if we don't have a rendering context yet, just return
	//if( !tr.IsInitialized() )
	//{
	//	return;
	//}

	// this is the ONLY place generatorFunction will ever be called
	if( generatorFunction )
	{
		generatorFunction( this, commandList );
		return;
	}

#if !defined( DMAP )
	if( !commandList && !globalImages->cacheImages
		&& ( pendingUpload.load( std::memory_order_acquire ) != nullptr
			 || commandListUploading.load( std::memory_order_acquire )
			 || isLoaded.load( std::memory_order_acquire ) ) )
	{
		return;
	}

	if( globalImages->cacheImages && !fromBackEnd )
	{
		globalImages->cacheBakeOutcome = idImageManager::CACHE_BAKE_UP_TO_DATE;
		globalImages->cacheBakeNvPacked = false;
	}

	struct commandListUploadGuard_t
	{
		std::atomic<bool>* flag;
		explicit commandListUploadGuard_t( std::atomic<bool>* f ) : flag( f )
		{
			if( flag != nullptr )
			{
				flag->store( true, std::memory_order_release );
			}
		}
		~commandListUploadGuard_t()
		{
			if( flag != nullptr )
			{
				flag->store( false, std::memory_order_release );
			}
		}
	};
	commandListUploadGuard_t uploadGuard( ( commandList != NULL && !globalImages->cacheImages ) ? &commandListUploading : nullptr );

	// If a prior front-end lazy load staged the ready-to-upload binary payload in RAM, consume it directly
	// on the first commandList load instead of reopening and re-reading the .bimage from disk.
	if( commandList != NULL && !globalImages->cacheImages )
	{
		struct pendingUploadGuard_t
		{
			idImagePendingUpload* ptr;
			explicit pendingUploadGuard_t( idImagePendingUpload* p ) : ptr( p ) {}
			~pendingUploadGuard_t() { delete ptr; }
		};

		pendingUploadGuard_t consumedGuard( pendingUpload.exchange( nullptr, std::memory_order_acq_rel ) );
		if( consumedGuard.ptr != nullptr && consumedGuard.ptr->image != NULL )
		{
			idImagePendingUpload& pend = *consumedGuard.ptr;
			const bool curMipFilter = R_ImageTakesMipFilter( imgName, usage, cubeFiles, filter );
			const bool curHighPrecisionNormal = ( usage == TD_BUMP ) && image_highPrecisionNormals.GetBool();
			bool canConsume = ( pend.useMipFilter == curMipFilter && pend.useHighPrecisionNormal == curHighPrecisionNormal );

			if( canConsume && usage == TD_BUMP )
			{
				if( image_normalVariance.GetBool() && pend.baseFile.hasTrailer && !pend.baseFile.crcChecked )
				{
					pend.baseFile.crcChecked = true;
					if( pend.baseFile.trailerCrc != R_NormalVarianceBaseCRC( *pend.image ) )
					{
						pend.baseFile.packVersion = 0;
						pend.baseFile.damaged = true;
						if( R_NormalVarianceBaseStale( pend.baseFile, pend.hasSource ) )
						{
							canConsume = false;
						}
					}
				}
				if( canConsume && !fromBackEnd && pend.hasSource && !pend.packedBaked
					&& !normalVariancePackFailed && ( image_normalVariance.GetBool() || normalVariancePackOwed )
					&& pend.image->GetFileHeader().format == FMT_BC7 && pend.image->GetFileHeader().colorFormat == CFM_NORMAL_DXT5
					&& R_NormalVarianceBaseMayPack( pend.baseFile ) && R_NormalVarianceEligible( *pend.image )
					&& R_NormalVarianceBaseIsLoose( pend.baseFile, pend.generatedName )
					&& R_NormalVarianceProbeWritable( pend.generatedName ) )
				{
					canConsume = false; // fall through to lossless bc7RepackFromSource
				}
			}

			if( canConsume )
			{
				opts = pend.opts;
				repeat = pend.repeat;
				sourceFileTime = pend.sourceFileTime;
				binaryFileTime = pend.binaryFileTime;
				UploadBinaryImage( fromBackEnd, commandList,
								   *pend.image, *pend.image, pend.packedBaked,
								   pend.baseFile, pend.generatedName.c_str(),
								   pend.hasSource, pend.loadedSlotFallback );
				imageSpan.imageBytes = StorageSize();
				imageLoadBytes.fetch_add( ( uint64 )imageSpan.imageBytes, std::memory_order_relaxed );
				return;
			}
			opts.format = FMT_NONE;
			opts.numLevels = 0;
		}
	}
#endif

	// RB: the following does not load the source images from disk because pic is NULL
	// but it tries to get the timestamp to see if we have a newer file than the one in the compressed .bimage

	if( com_productionMode.GetInteger() != 0 )
	{
		sourceFileTime = FILE_NOT_FOUND_TIMESTAMP;
		if( cubeFiles == CF_2D_ARRAY )
		{
			opts.textureType = DTT_2D_ARRAY;
		}
		else if( cubeFiles == CF_NATIVE || cubeFiles == CF_NATIVE_HDR || cubeFiles == CF_CAMERA || cubeFiles == CF_QUAKE1 || cubeFiles == CF_SINGLE || CF_PANORAMA == cubeFiles )
		{
			opts.textureType = DTT_CUBIC;
			repeat = TR_CLAMP;
		}
		else
		{
			opts.textureType = DTT_2D;
		}
	}
	else
	{
		// RB: added CF_2D_ARRAY
		if( cubeFiles == CF_2D_ARRAY )
		{
			opts.textureType = DTT_2D_ARRAY;
		}
		else if( cubeFiles == CF_NATIVE || cubeFiles == CF_NATIVE_HDR || cubeFiles == CF_CAMERA || cubeFiles == CF_QUAKE1 || cubeFiles == CF_SINGLE || cubeFiles == CF_PANORAMA )
		{
			opts.textureType = DTT_CUBIC;
			repeat = TR_CLAMP;
			R_LoadCubeImages( GetName(), cubeFiles, NULL, NULL, &sourceFileTime, cubeMapSize );
		}
		else
		{
			opts.textureType = DTT_2D;
			R_LoadImageProgram( GetName(), NULL, NULL, NULL, &sourceFileTime, NULL );
		}
	}

	// Legacy _s -> _rmao resolution is performed pre-hash in idImageManager::ImageFromFile.
	if( usage == TD_SPECULAR && imgName.Icmp( "_defaultRmao" ) != 0 && imgName.Icmp( "_black" ) != 0 )
	{
		static std::mutex legacySpecWarnMutex;
		static std::unordered_set<std::string> legacySpecWarned;
		bool shouldWarn = false;
		{
			std::lock_guard<std::mutex> lock( legacySpecWarnMutex );
			shouldWarn = legacySpecWarned.emplace( imgName.c_str() ).second;
		}
		if( shouldWarn )
		{
			idLib::Warning( "Unconverted legacy specular map '%s' loaded under PBR-only renderer; convert with neo/tools/convert_legacy_spec_to_rmao.py", imgName.c_str() );
		}
	}
	// RB end

	// ---- MS ( M-name ) ----
	const bool useMipFilter = R_ImageTakesMipFilter( imgName, usage, cubeFiles, filter );
	opts.mipFilter = useMipFilter;
	// ---- END MS ----

	// ---- TRACK J ( WP-J12 ) ----
	// a reload of a normal map last uploaded from its _nv2 side file: the base file is what the checks below compare
	if( opts.colorFormat == CFM_NORMAL_DXT5_NV )
	{
		opts.colorFormat = CFM_NORMAL_DXT5;
	}
	// ---- END TRACK J ----

	// Figure out opts.colorFormat and opts.format so we can make sure the binary image is up to date
	DeriveOpts();

	const bool useHighPrecisionNormal = ( usage == TD_BUMP ) && image_highPrecisionNormals.GetBool();
	idStrStatic< MAX_OSPATH > generatedName = GetName();
	// ---- MS ( M-name ) ----
	GetGeneratedName( generatedName, usage, cubeFiles, useMipFilter ? 1 : 0, ( useMipFilter && usage == TD_COVERAGE ) ? opts.coverageThreshold : 0, useHighPrecisionNormal );
	// ---- END MS ----

	//if( generatedName.Find( "textures/base_floor/a_stairs_d02", false ) >= 0 )
	//{
	// #924
	//int c = 1;
	//}

	// RB: try to load the .bimage and skip if sourceFileTime is newer
#if !defined( DMAP )
	const bool canStashPending = ( commandList == NULL && !globalImages->cacheImages );
	struct stagedBinaryGuard_t
	{
		idBinaryImage* im;
		idBinaryImage* packed;
		stagedBinaryGuard_t( idBinaryImage* a, idBinaryImage* b ) : im( a ), packed( b ) {}
		~stagedBinaryGuard_t()
		{
			delete im;
			delete packed;
		}
	};
	stagedBinaryGuard_t stagedGuard(
		canStashPending ? new( TAG_IMAGE ) idBinaryImage( generatedName ) : NULL,
		canStashPending ? new( TAG_IMAGE ) idBinaryImage( "" ) : NULL );
	idBinaryImage localIm( canStashPending ? "" : generatedName.c_str() );
	idBinaryImage localPacked( "" );
	idBinaryImage& im = canStashPending ? *stagedGuard.im : localIm;
	idBinaryImage& packed = canStashPending ? *stagedGuard.packed : localPacked;
#else
	idBinaryImage im( generatedName );
	idBinaryImage packed( "" );			// a conversion's packed base
#endif
	// ---- TRACK J ( WP-J12c ) ----
	// a normal map's base through a file the loader opens itself, so the trailer after its levels and its length are read
	// with it ( the director's decision 2 ); every other image as before.
	// Review fix F6: the trailer's CRC only where the upload's red and blue are read, an engine load with a command list and
	// the setting on; elsewhere ( the setting off, rbdmap, a front-end load without a command list ) the trailer's magics,
	// version and length.
	// Review fix F2: a packed base is written, renamed over the base and its orphan side file removed only by a load that
	// carries a command list and is not the backend's first bind. Only the main thread's loads do: LoadLevelImages and
	// LoadDeferredImages ( a level load, reloadImages, the bake commands ), where J-c already writes side files. The game
	// thread loads through ImageFromFile and TouchImage with no command list, and the backend's binds pass fromBackEnd.
	// rbdmap converts serially on its one thread
#if defined( DMAP )
	const bool verifyTrailer = false;
	const bool mayWritePacked = true;
#else
	const bool verifyTrailer = ( ( commandList != NULL ) && image_normalVariance.GetBool() ) || ( globalImages->cacheImages && !fromBackEnd );
	const bool mayWritePacked = ( ( commandList != NULL ) || globalImages->cacheImages ) && !fromBackEnd;
#endif
	nvBaseFile_t baseFile;
	bool packedBaked = false;			// review fix F1: baked, written or not
	binaryFileTime = ( usage == TD_BUMP ) ? R_NormalVarianceLoadBase( im, sourceFileTime, baseFile, verifyTrailer ) : im.LoadFromGeneratedFile( sourceFileTime );
	// ---- END TRACK J ----

	// ---- MS ( M-name ) ----
	const bool hasSource = ( sourceFileTime != FILE_NOT_FOUND_TIMESTAMP && sourceFileTime != 0 );
#if !defined( DMAP )
	const bool forceRebake = ( globalImages->cacheImages && globalImages->cacheImagesForce && !fromBackEnd && hasSource );
	if( forceRebake )
	{
		binaryFileTime = FILE_NOT_FOUND_TIMESTAMP;
	}
#else
	const bool forceRebake = false;
#endif
	if( binaryFileTime == FILE_NOT_FOUND_TIMESTAMP && !hasSource && ( useMipFilter || useHighPrecisionNormal ) )
	{
		for( int hpTry = useHighPrecisionNormal ? 1 : 0; hpTry >= 0 && binaryFileTime == FILE_NOT_FOUND_TIMESTAMP; hpTry-- )
		{
			for( int mode = useMipFilter ? 1 : 0; mode >= 0 && binaryFileTime == FILE_NOT_FOUND_TIMESTAMP; mode-- )
			{
				if( ( hpTry != 0 ) == useHighPrecisionNormal && ( mode != 0 ) == useMipFilter )
				{
					continue;
				}
				idStrStatic< MAX_OSPATH > fallbackName = GetName();
				GetGeneratedName( fallbackName, usage, cubeFiles, mode, 0, hpTry != 0 );
				generatedName = fallbackName;
				im.SetName( generatedName );
				binaryFileTime = ( usage == TD_BUMP ) ? R_NormalVarianceLoadBase( im, sourceFileTime, baseFile, verifyTrailer ) : im.LoadFromGeneratedFile( sourceFileTime );	// TRACK J ( WP-J12c )
			}
		}
	}
	// ---- WP-BC7-SLOTS ----
	// a diffuseSlot picture without its source ( a retail .resources asset, no loose PNG/TGA ) has no #__2800 file of its
	// own: take the TD_DIFFUSE one ( #__0100, mode 1 then mode 0 as above ). Its slotFallbackBaseColor flag and
	// CFM_YCOCG_DXT5 color format tell the backend that .a holds no valid slot mask, so the slot stays off for it.
	// Kept local until after AllocImage() ( which calls PurgeImage() ) so a front-end load neither races nor gets wiped.
	bool loadedSlotFallback = false;
	if( usage == TD_DIFFUSE_SLOT && binaryFileTime == FILE_NOT_FOUND_TIMESTAMP && !hasSource )
	{
		const idStrStatic< MAX_OSPATH > slotName = generatedName;
		for( int mode = useMipFilter ? 1 : 0; mode >= 0 && binaryFileTime == FILE_NOT_FOUND_TIMESTAMP; mode-- )
		{
			idStrStatic< MAX_OSPATH > fallbackName = GetName();
			GetGeneratedName( fallbackName, TD_DIFFUSE, cubeFiles, mode );
			im.SetName( fallbackName );
			binaryFileTime = im.LoadFromGeneratedFile( sourceFileTime );
			if( binaryFileTime != FILE_NOT_FOUND_TIMESTAMP )
			{
				generatedName = fallbackName;
				loadedSlotFallback = true;
			}
		}
		// WP-SFX1 (SFX-D7): optional #__0000 (TD_DEFAULT) fallback for fxSprite materials under com_productionMode 1
		// when neither #__2800 nor #__0100 exists in retail .resources.
		for( int mode = useMipFilter ? 1 : 0; mode >= 0 && binaryFileTime == FILE_NOT_FOUND_TIMESTAMP; mode-- )
		{
			idStrStatic< MAX_OSPATH > fallbackName = GetName();
			GetGeneratedName( fallbackName, TD_DEFAULT, cubeFiles, mode );
			im.SetName( fallbackName );
			binaryFileTime = im.LoadFromGeneratedFile( sourceFileTime );
			if( binaryFileTime != FILE_NOT_FOUND_TIMESTAMP )
			{
				generatedName = fallbackName;
				loadedSlotFallback = true;
			}
		}
		if( binaryFileTime == FILE_NOT_FOUND_TIMESTAMP )
		{
			// keep the slot's own name for the messages below
			im.SetName( slotName );
		}
	}
	// ---- END WP-BC7-SLOTS ----
	// review fix ( Neon fix check 2 ): a mode-1 file of a block-compressed picture whose levels hold fewer blocks than the
	// GPU's ( a base not a multiple of 4, written before the fix of Neon's review 1 ) would be read past its end at the
	// upload; with a source at hand it is stale and built again. Mode 0 and the shipped fallback are not checked
	if( useMipFilter && hasSource && binaryFileTime != FILE_NOT_FOUND_TIMESTAMP )
	{
		const bimageFile_t& m1Header = im.GetFileHeader();
		const textureFormat_t m1Format = ( textureFormat_t )m1Header.format;
		if( m1Format == FMT_DXT1 || m1Format == FMT_DXT5 || m1Format == FMT_BC6H || m1Format == FMT_BC7 || m1Format == FMT_BC7_SRGB )
		{
			for( int i = 0; i < im.NumImages(); i++ )
			{
				const bimageImage_t& m1Level = im.GetImageHeader( i );
				const int gpuWidth = Max( 1, ( ( m1Header.width + 3 ) & ~3 ) >> m1Level.level );
				const int gpuHeight = Max( 1, ( ( m1Header.height + 3 ) & ~3 ) >> m1Level.level );
				if( ( m1Level.width + 3 ) / 4 < ( gpuWidth + 3 ) / 4 || ( m1Level.height + 3 ) / 4 < ( gpuHeight + 3 ) / 4 )
				{
					binaryFileTime = FILE_NOT_FOUND_TIMESTAMP;
					break;
				}
			}
		}
	}
	// ---- END MS ----

	// ---- TRACK J ( WP-J12c ) ----
	// a normal map's base that ends inside its levels ( an engine killed or a disk full while a build without the checked
	// writer wrote it ): LoadFromGeneratedFile takes the short last read and its source time still matches, so it would
	// be uploaded, and packed, as it is. Review fix F7: or a whole trailer whose CRC fails ( damaged ). With its source at
	// hand it is built again instead ( review 14's cut file ); without, it is used as it is, and never packed over
	const bool baseStale = ( usage == TD_BUMP && binaryFileTime != FILE_NOT_FOUND_TIMESTAMP && R_NormalVarianceBaseStale( baseFile, hasSource ) );
	if( baseStale )
	{
		binaryFileTime = FILE_NOT_FOUND_TIMESTAMP;
	}
#if !defined( DMAP )
	bool bc7RepackFromSource = ( usage == TD_BUMP && binaryFileTime != FILE_NOT_FOUND_TIMESTAMP && hasSource && mayWritePacked
								 && !normalVariancePackFailed && ( image_normalVariance.GetBool() || normalVariancePackOwed || globalImages->cacheImages )
								 && im.GetFileHeader().format == FMT_BC7 && im.GetFileHeader().colorFormat == CFM_NORMAL_DXT5
								 && R_NormalVarianceBaseMayPack( baseFile ) && R_NormalVarianceEligible( im )
								 && R_NormalVarianceBaseIsLoose( baseFile, generatedName ) );
	if( bc7RepackFromSource )
	{
		if( R_NormalVarianceProbeWritable( generatedName ) )
		{
			binaryFileTime = FILE_NOT_FOUND_TIMESTAMP;
		}
		else
		{
			bc7RepackFromSource = false;
			normalVariancePackFailed = true;
		}
	}
#endif
	// ---- END TRACK J ----

	// BFHACK, do not want to tweak on buildgame so catch these images here.
	// Keep origGeneratedName so if the fallback file is missing OR fails format/colorFormat
	// compatibility below (e.g. bulletglass1_d#__0100 BC7_SRGB vs #__0200 RGBA8), we restore
	// origGeneratedName before binarizing instead of overwriting the sibling .bimage on disk.
	const idStr origGeneratedName = generatedName;
	bool usedFallbackGeneratedName = false;
	if( binaryFileTime == FILE_NOT_FOUND_TIMESTAMP && fileSystem->UsingResourceBuild() )
	{
		int c = 1;
		while( c-- > 0 )
		{
			if( generatedName.Find( "guis/assets/white#__0000", false ) >= 0 )
			{
				generatedName.Replace( "white#__0000", "white#__0200" );
				im.SetName( generatedName );
				binaryFileTime = im.LoadFromGeneratedFile( sourceFileTime );
				usedFallbackGeneratedName = true;
				break;
			}
			if( generatedName.Find( "guis/assets/white#__0100", false ) >= 0 )
			{
				generatedName.Replace( "white#__0100", "white#__0200" );
				im.SetName( generatedName );
				binaryFileTime = im.LoadFromGeneratedFile( sourceFileTime );
				usedFallbackGeneratedName = true;
				break;
			}
			if( generatedName.Find( "textures/black#__0100", false ) >= 0 )
			{
				generatedName.Replace( "black#__0100", "black#__0200" );
				im.SetName( generatedName );
				binaryFileTime = im.LoadFromGeneratedFile( sourceFileTime );
				usedFallbackGeneratedName = true;
				break;
			}
			if( generatedName.Find( "textures/decals/bulletglass1_d#__0100", false ) >= 0 )
			{
				generatedName.Replace( "bulletglass1_d#__0100", "bulletglass1_d#__0200" );
				im.SetName( generatedName );
				binaryFileTime = im.LoadFromGeneratedFile( sourceFileTime );
				usedFallbackGeneratedName = true;
				break;
			}
			if( generatedName.Find( "models/monsters/skeleton/skeleton01_d#__1000", false ) >= 0 )
			{
				generatedName.Replace( "skeleton01_d#__1000", "skeleton01_d#__0100" );
				im.SetName( generatedName );
				binaryFileTime = im.LoadFromGeneratedFile( sourceFileTime );
				usedFallbackGeneratedName = true;
				break;
			}
		}
	}
	const bimageFile_t& header = im.GetFileHeader();

	if( binaryFileTime != FILE_NOT_FOUND_TIMESTAMP && ( fileSystem->InProductionMode()
			|| ( !hasSource && header.textureType == opts.textureType )
#if !defined( USE_INTRINSICS_SSE ) && !defined( USE_INTRINSICS_NEON )
			|| ( ( header.textureType == opts.textureType )
				 && ( ( header.colorFormat == opts.colorFormat && header.format == FMT_RGBA8 && opts.format == FMT_BC7 )
					  || ( header.colorFormat == CFM_YCOCG_DXT5 && header.format == FMT_DXT5 && opts.colorFormat == CFM_DEFAULT && opts.format == FMT_BC7_SRGB ) ) )
#endif
			|| ( ( header.colorFormat == opts.colorFormat )
				 // SRS: handle case when image read is cached and RGB565 format conversion is already done
				 // RB: allow R11G11B10 instead of BC6
				 // VB ( light image banding ): or a makeintensity light image the loader rebuilt from DXT5 as RGBA8
				 && ( header.format == opts.format || ( header.format == FMT_RGBA8 && opts.format == FMT_RGB565 ) || ( header.format == FMT_R11G11B10F && opts.format == FMT_BC6H )
					  || ( header.format == FMT_RGBA8 && ( opts.format == FMT_DXT5 || opts.format == FMT_BC7 ) && R_IntensityLightImageName( GetName() ) ) )
				 && ( header.textureType == opts.textureType ) ) ) )
	{
		opts.width = header.width;
		opts.height = header.height;
		opts.numLevels = header.numLevels;
		opts.colorFormat = ( textureColor_t )header.colorFormat;
		opts.format = ( textureFormat_t )header.format;
		opts.textureType = ( textureType_t )header.textureType;

		if( cvarSystem->GetCVarBool( "fs_buildresources" ) )
		{
			// for resource gathering write this image to the preload file for this map
			fileSystem->AddImagePreload( GetName(), filter, repeat, usage, cubeFiles );
		}
	}
	else
	{
		if( usedFallbackGeneratedName )
		{
			generatedName = origGeneratedName;
			im.SetName( generatedName );
		}

		// RB: try to read the source image from disk

		idStr binarizeReason = "binarize: unknown reason";
		if( forceRebake )
		{
			binarizeReason = va( "binarize: forced rebake '%s'", generatedName.c_str() );
		}
		else if( binaryFileTime == FILE_NOT_FOUND_TIMESTAMP )
		{
			binarizeReason = va( "binarize: binary file not found '%s'", generatedName.c_str() );
		}
		else if( header.colorFormat != opts.colorFormat )
		{
			binarizeReason = va( "binarize: mismatched color format '%s'", generatedName.c_str() );
		}
		else if( header.format != opts.format )
		{
			binarizeReason = va( "binarize: mismatched format '%s'", generatedName.c_str() );
		}
		else if( header.textureType != opts.textureType )
		{
			binarizeReason = va( "binarize: mismatched texture type '%s'", generatedName.c_str() );
		}
		//else if( toolUsage )
		//	binarizeReason = va( "binarize: tool usage '%s'", generatedName.c_str() );
		// ---- TRACK J ( WP-J12c ) ----
		if( baseStale || ( usage == TD_BUMP && baseFile.cut ) )
		{
			binarizeReason = va( "binarize: normal map %s '%s'", baseFile.cut ? "cut short" : "damaged", generatedName.c_str() );
		}
#if !defined( DMAP )
		if( bc7RepackFromSource )
		{
			binarizeReason = va( "binarize: normal variance BC7 pre-encode '%s'", generatedName.c_str() );
		}
#endif
		// review fix F1: what the base read held says nothing about what this conversion makes ( a mode-1 base rejected for
		// its block count above could otherwise leave its packed state or its whole levels behind )
		baseFile = nvBaseFile_t();
		// ---- END TRACK J ----

		if( cubeFiles == CF_NATIVE || cubeFiles == CF_NATIVE_HDR || cubeFiles == CF_CAMERA || cubeFiles == CF_QUAKE1 || cubeFiles == CF_SINGLE || cubeFiles == CF_PANORAMA )
		{
			int size = 0;
			byte* pics[6] = { NULL, NULL, NULL, NULL, NULL, NULL };

			if( !R_LoadCubeImages( GetName(), cubeFiles, pics, &size, &sourceFileTime, cubeMapSize ) || size == 0 )
			{
				idLib::Warning( "Couldn't load cube image: %s", GetName() );
#if !defined( DMAP )
				if( globalImages->cacheImages && !fromBackEnd )
				{
					globalImages->cacheBakeOutcome = idImageManager::CACHE_BAKE_MISSING;
				}
#endif
				defaulted = true; // RB
				isLoaded = true;
				return;
			}

			repeat = TR_CLAMP;

			opts.textureType = DTT_CUBIC;
			opts.width = size;
			opts.height = size;
			opts.numLevels = 0;

			DeriveOpts();

			// foresthale 2014-05-30: give a nice progress display when binarizing
			if( !globalImages->cacheImages )
			{
				commonLocal.LoadPacifierBinarizeFilename( generatedName.c_str(), binarizeReason.c_str() );
			}

			if( opts.numLevels > 1 )
			{
				commonLocal.LoadPacifierBinarizeProgressTotal( opts.width * opts.width * 6 * 4 / 3 );
			}
			else
			{
				commonLocal.LoadPacifierBinarizeProgressTotal( opts.width * opts.width * 6 );
			}

			im.LoadCubeFromMemory( size, ( const byte** )pics, opts.numLevels, opts.format, opts.gammaMips );

			commonLocal.LoadPacifierBinarizeEnd();

			repeat = TR_CLAMP;

			for( int i = 0; i < 6; i++ )
			{
				if( pics[i] )
				{
					Mem_Free( pics[i] );
				}
			}
		}
		else
		{
			int width, height;
			byte* pic;

			// load the full specification, and perform any image program calculations
			R_LoadImageProgram( GetName(), &pic, &width, &height, &sourceFileTime, NULL );

			if( pic == NULL )
			{
				idLib::Warning( "Couldn't load image: %s : %s", GetName(), generatedName.c_str() );
#if !defined( DMAP )
				if( globalImages->cacheImages && !fromBackEnd )
				{
					globalImages->cacheBakeOutcome = idImageManager::CACHE_BAKE_MISSING;
				}
#endif

				// create a default so it doesn't get continuously reloaded
				opts.width = 8;
				opts.height = 8;
				opts.numLevels = 1;
				DeriveOpts();
				const bool isSpecDefault = ( usage == TD_SPECULAR || usage == TD_SPECULAR_PBR_RMAO || usage == TD_SPECULAR_PBR_RMAOD );
				if( isSpecDefault )
				{
					// Missing specular textures must fall back to neutral matte dielectric RMAO (R=255, G=0, B=255, A=128)
					// rather than zeroed DXT blocks (roughness=0 mirror, AO=0 black ambient).
					opts.format = FMT_RGBA8;
					opts.colorFormat = CFM_DEFAULT;
				}

				defaulted = true; // RB

				if( !commandList )
				{
					return;
				}

				AllocImage();

				// default it again because it was unset by AllocImage().PurgeImage()
				defaulted = true;
				SetBounceAverage( vec3_zero, vec3_zero );

				// clear the data so it's not left uninitialized
				idTempArray<byte> clear( opts.width * opts.height * 4 );
				if( isSpecDefault )
				{
					byte* dst = clear.Ptr();
					for( int i = 0; i < opts.width * opts.height; i++, dst += 4 )
					{
						dst[0] = 255;
						dst[1] = 0;
						dst[2] = 255;
						dst[3] = 128;
					}
				}
				else if( opts.format == FMT_BC7 || opts.format == FMT_BC7_SRGB )
				{
					memset( clear.Ptr(), 0, clear.Size() );
					const int numBlocks = ( ( opts.width + 3 ) / 4 ) * ( ( opts.height + 3 ) / 4 );
					for( int b = 0; b < numBlocks; b++ )
					{
						clear[b * 16] = 0x40;
					}
				}
				else
				{
					memset( clear.Ptr(), 0, clear.Size() );
				}

#if defined( USE_NVRHI ) && !defined( DMAP )
				commandList->beginTrackingTextureState( texture, nvrhi::AllSubresources, nvrhi::ResourceStates::Common );
				for( int level = 0; level < opts.numLevels; level++ )
				{
					commandList->writeTexture( texture, 0, level, clear.Ptr(), GetRowPitch( opts.format, opts.width ) );
				}
				commandList->setPermanentTextureState( texture, nvrhi::ResourceStates::ShaderResource );
				commandList->commitBarriers();
#else
				/*
				for( int level = 0; level < opts.numLevels; level++ )
				{
					SubImageUpload( level, 0, 0, 0, opts.width >> level, opts.height >> level, clear.Ptr() );
				}
				*/
#endif
				isLoaded = true;
				return;
			}

			opts.width = width;
			opts.height = height;
			opts.numLevels = 0;

			// RB
			if( cubeFiles == CF_2D_PACKED_MIPCHAIN )
			{
				opts.width = width * ( 2.0f / 3.0f );
			}

			DeriveOpts();

			// RB: convert to compressed DXT or whatever choosen target format
			bool bc7PreEncoded = false;
			if( cubeFiles == CF_2D_PACKED_MIPCHAIN )
			{
				if( !globalImages->cacheImages )
				{
					commonLocal.LoadPacifierBinarizeFilename( generatedName.c_str(), binarizeReason.c_str() );
				}
				commonLocal.LoadPacifierBinarizeProgressTotal( width * opts.height );

				im.Load2DAtlasMipchainFromMemory( width, opts.height, pic, opts.numLevels, opts.format, opts.colorFormat );
			}
			else
			{
				if( !globalImages->cacheImages )
				{
					commonLocal.LoadPacifierBinarizeFilename( generatedName.c_str(), binarizeReason.c_str() );
				}

				if( opts.numLevels > 1 )
				{
					commonLocal.LoadPacifierBinarizeProgressTotal( opts.width * opts.height * 4 / 3 );
				}
				else
				{
					commonLocal.LoadPacifierBinarizeProgressTotal( opts.width * opts.height );
				}

#if defined( USE_INTRINSICS_SSE ) || defined( USE_INTRINSICS_NEON )
				if( usage == TD_BUMP && opts.textureType == DTT_2D && opts.format == FMT_BC7 && opts.colorFormat == CFM_NORMAL_DXT5 && opts.numLevels > 1 && mayWritePacked )
				{
					idBinaryImage rgbaChain( generatedName );
					textureFormat_t nvFmt = FMT_RGBA8;
					textureColor_t nvCol = CFM_NORMAL_DXT5;
					rgbaChain.Load2DFromMemory( opts.width, opts.height, pic, opts.numLevels, nvFmt, nvCol, false, usage, repeat, 0, useMipFilter );

					idBinaryImage rgbaPacked( generatedName );
					bool rgbaPackedOk = false;
#if !defined( DMAP )
					const bool bakePacifier = !fromBackEnd && !globalImages->cacheImages && common->LoadPacifierRunning() && R_NormalVarianceEligible( rgbaChain );
					if( bakePacifier )
					{
						R_NormalVariancePacifierBegin( rgbaChain.GetFileHeader().width, rgbaChain.GetFileHeader().height );
					}
					rgbaPackedOk = rgbaPacked.PackNormalVarianceFrom( rgbaChain, bakePacifier ? R_NormalVariancePacifierStep : NULL );
					if( bakePacifier )
					{
						R_NormalVariancePacifierEnd( generatedName.c_str() );
					}
#else
					rgbaPackedOk = rgbaPacked.PackNormalVarianceFrom( rgbaChain );
#endif
					if( rgbaPackedOk && packed.CompressLevelsFromRGBA8( rgbaPacked, FMT_BC7, CFM_NORMAL_DXT5, true, useMipFilter ) )
					{
						packedBaked = true;
						bc7PreEncoded = true;
						opts.format = FMT_BC7;
						opts.numLevels = packed.GetFileHeader().numLevels;
					}
				}
#endif

				if( !bc7PreEncoded )
				{
					// ---- MS ( M-rgba ) ----
					im.Load2DFromMemory( opts.width, opts.height, pic, opts.numLevels, opts.format, opts.colorFormat, opts.gammaMips, usage, repeat, opts.coverageThreshold, useMipFilter );
					// ---- END MS ----
				}
			}
			// ---- TRACK J ( WP-J12c ) ----
			// the director's decision 3: a normal map is packed at its conversion, with Distant Bump Roughness on or off, in
			// the engine and in rbdmap, inside this conversion's pacifier bracket. PackNormalVarianceFrom takes only 2D DXT5/RGBA8/BC7
			// CFM_NORMAL_DXT5 chains of more than one level, either mode, either encoder. Review fix F2: only a load that
			// may write the packed base bakes; any other ( the game thread's, the backend's first bind ) writes the base
			// plain as before, with no bake, and marks the image, whose next level load packs it in place
			if( usage == TD_BUMP && !bc7PreEncoded )
			{
				if( mayWritePacked )
				{
#if !defined( DMAP )
					// the reviews of 2026-12-01 ( Neon 1 ): the bake on this conversion's pacifier, where the load shows it
					const bool bakePacifier = !fromBackEnd && !globalImages->cacheImages && common->LoadPacifierRunning() && R_NormalVarianceEligible( im );
					if( bakePacifier )
					{
						R_NormalVariancePacifierBegin( im.GetFileHeader().width, im.GetFileHeader().height );
					}
					packedBaked = packed.PackNormalVarianceFrom( im, bakePacifier ? R_NormalVariancePacifierStep : NULL );
					if( bakePacifier )
					{
						R_NormalVariancePacifierEnd( generatedName.c_str() );
					}
#else
					packedBaked = packed.PackNormalVarianceFrom( im );
#endif
				}
#if !defined( DMAP )
				else if( R_NormalVarianceEligible( im ) )
				{
					normalVariancePackOwed = true;
				}
#endif
			}
			// ---- END TRACK J ----
			commonLocal.LoadPacifierBinarizeEnd();

			Mem_Free( pic );
		}

		// RB: write the compressed .bimage which contains the optimized GPU format
		// ---- TRACK J ( WP-J12c ) ----
		// a packed normal map through the checked writer only ( a temporary file renamed over the base, never under
		// fs_savepath ), its orphan _nv2 side file removed once the packed base is in place. Review fix F1: a failed write
		// changes nothing on disk and never falls back to the unchecked writer; this load uploads the packed image from
		// memory, and the next converts again. Any other image: the plain base as before.
		// WP-BC4: suppress loose generated/ writes when fs_resourceLoadPriority == 1 and a write-layer pack already shadows it.
		idStr generatedBimagePath;
		idBinaryImage::GetGeneratedFileName( generatedBimagePath, generatedName );
		const bool suppressPackShadowWrite = ( cvarSystem->GetCVarInteger( "fs_resourceLoadPriority" ) == 1 ) &&
			FS_LayerPackHoldsFile( generatedBimagePath, fileSystem->GetWriteLayer() );
		if( suppressPackShadowWrite )
		{
			binaryFileTime = FILE_NOT_FOUND_TIMESTAMP;
		}
		else
		{
			binaryFileTime = R_NormalVarianceWriteConversion( im, packed, packedBaked, sourceFileTime, packedBaked ? R_NormalVarianceOpenTemporary( generatedName ) : NULL );
		}
#if !defined( DMAP )
		if( bc7RepackFromSource && binaryFileTime == FILE_NOT_FOUND_TIMESTAMP )
		{
			normalVariancePackFailed = true;
		}
		if( globalImages->cacheImages && !fromBackEnd )
		{
			const bool wroteOk = ( binaryFileTime != FILE_NOT_FOUND_TIMESTAMP );
			globalImages->cacheBakeOutcome = wroteOk ? idImageManager::CACHE_BAKE_BAKED : idImageManager::CACHE_BAKE_FAILED;
			globalImages->cacheBakeNvPacked = wroteOk && packedBaked;
		}
#endif
		// ---- END TRACK J ----
	}

#if !defined( DMAP )
	if( !commandList )
	{
		if( !globalImages->cacheImages )
		{
			idBinaryImage* readyImage = packedBaked ? stagedGuard.packed : stagedGuard.im;
			if( readyImage != NULL && readyImage->NumImages() > 0
				&& !isLoaded.load( std::memory_order_acquire )
				&& !commandListUploading.load( std::memory_order_acquire ) )
			{
				idImagePendingUpload* pending = new( TAG_IMAGE ) idImagePendingUpload();
				pending->image = readyImage;
				if( packedBaked )
				{
					stagedGuard.packed = NULL;
				}
				else
				{
					stagedGuard.im = NULL;
				}
				pending->opts = opts;
				pending->repeat = repeat;
				pending->sourceFileTime = sourceFileTime;
				pending->binaryFileTime = binaryFileTime;
				pending->generatedName = generatedName;
				pending->baseFile = baseFile;
				pending->packedBaked = packedBaked;
				pending->loadedSlotFallback = loadedSlotFallback;
				pending->hasSource = hasSource;
				pending->useMipFilter = useMipFilter;
				pending->useHighPrecisionNormal = useHighPrecisionNormal;

				idImagePendingUpload* prev = pendingUpload.exchange( pending, std::memory_order_acq_rel );
				delete prev;
				if( isLoaded.load( std::memory_order_acquire ) || commandListUploading.load( std::memory_order_acquire ) )
				{
					FreePendingUpload();
				}
			}
			return;
		}

		if( globalImages->cacheImages && !fromBackEnd && globalImages->cacheBakeOutcome == idImageManager::CACHE_BAKE_UP_TO_DATE
				&& usage == TD_BUMP && opts.textureType == DTT_2D && ( opts.format == FMT_DXT5 || opts.format == FMT_RGBA8 || opts.format == FMT_BC7 )
				&& opts.colorFormat == CFM_NORMAL_DXT5 && opts.numLevels > 1 )
		{
			if( baseFile.packVersion >= NORMAL_VARIANCE_PACK_VERSION )
			{
				globalImages->cacheBakeNvPacked = true;
			}
			else if( hasSource && !normalVariancePackFailed && R_NormalVarianceBaseMayPack( baseFile ) && R_NormalVarianceEligible( im )
					 && R_NormalVarianceBaseIsLoose( baseFile, generatedName ) )
			{
				idBinaryImage inPlace( "" );
				if( R_PackNormalVarianceInPlace( im, generatedName, inPlace, false ) )
				{
					globalImages->cacheBakeOutcome = idImageManager::CACHE_BAKE_BAKED;
					globalImages->cacheBakeNvPacked = true;
				}
				else
				{
					normalVariancePackFailed = true;
					globalImages->cacheBakeOutcome = idImageManager::CACHE_BAKE_FAILED;
				}
			}
		}
		return;
	}

	UploadBinaryImage( fromBackEnd, commandList, im, packed, packedBaked, baseFile, generatedName.c_str(), hasSource, loadedSlotFallback );
#else
	highPrecisionNormalOn = ( usage == TD_BUMP ) ? image_highPrecisionNormals.GetBool() : false;

	AllocImage();
	slotFallbackBaseColor = loadedSlotFallback;
	slotWarnedNoAlpha = false;
	isLoaded = true;
#endif
	imageSpan.imageBytes = StorageSize();
	imageLoadBytes.fetch_add( ( uint64 )imageSpan.imageBytes, std::memory_order_relaxed );
}

void idImage::DeferredLoadImage()
{
	if( !globalImages->cacheImages )
	{
		globalImages->imagesToLoad.AddUnique( this );
	}
}

void idImage::DeferredPurgeImage()
{
	globalImages->imagesToLoad.Remove( this );
}

/*
=============
RB_UploadScratchImage

if rows = cols * 6, assume it is a cube map animation
=============
*/
void idImage::UploadScratch( const byte* data, int cols, int rows, nvrhi::ICommandList* commandList )
{
#if !defined( DMAP )
	if( data == NULL || cols <= 0 || rows <= 0 )
	{
		return;
	}

	// if rows = cols * 6, assume it is a cube map animation
	if( rows == cols * 6 )
	{
		rows /= 6;
		const byte* pic[6];

		for( int i = 0; i < 6; i++ )
		{
			pic[i] = data + ( size_t )cols * ( size_t )rows * 4u * ( size_t )i;
		}

		if( opts.textureType != DTT_CUBIC || usage != TD_LOOKUP_TABLE_RGBA )
		{
			opts.isDynamic = true;
			GenerateCubeImage( pic, cols, TF_LINEAR, TD_LOOKUP_TABLE_RGBA, commandList );
			return;
		}

		if( !texture || opts.width != cols || opts.height != rows )
		{
			opts.width = cols;
			opts.height = rows;
			opts.isDynamic = true;

			AllocImage();
		}

#if defined( USE_NVRHI )
		if( commandList != NULL )
		{
			SetSamplerState( TF_LINEAR, TR_CLAMP );

			if( RotateScratchTexture() )
			{
				for( int i = 0; i < 6; i++ )
				{
					commandList->writeTexture( texture, i, 0, pic[i], GetRowPitch( opts.format, opts.width ) );
				}
				isLoaded = true;
			}
			backEnd.ResetGraphicsStateCache();
		}
#else
		/*
		for( int i = 0; i < 6; i++ )
		{
			SubImageUpload( 0, 0, 0, i, opts.width, opts.height, pic[i] );
		}
		*/
#endif
	}
	else
	{
#if defined( USE_NVRHI )
		if( !texture || opts.width != cols || opts.height != rows )
		{
			opts.width = cols;
			opts.height = rows;
			opts.isDynamic = true;

			AllocImage();
		}

		if( commandList != NULL )
		{
			SetSamplerState( TF_LINEAR, TR_REPEAT );

			if( RotateScratchTexture() )
			{
				commandList->writeTexture( texture, 0, 0, data, GetRowPitch( opts.format, opts.width ) );
				isLoaded = true;
			}
			backEnd.ResetGraphicsStateCache();
		}
#else
		if( opts.textureType != DTT_2D || usage != TD_LOOKUP_TABLE_RGBA )
		{
			GenerateImage( data, cols, rows, TF_LINEAR, TR_REPEAT, TD_LOOKUP_TABLE_RGBA, commandList );
			return;
		}

		if( opts.width != cols || opts.height != rows )
		{
			opts.width = cols;
			opts.height = rows;

			AllocImage();
		}

		SetSamplerState( TF_LINEAR, TR_REPEAT );
		SubImageUpload( 0, 0, 0, 0, opts.width, opts.height, data );
		isLoaded = true;
#endif
	}

#endif
}

/*
==================
StorageSize
==================
*/
int idImage::StorageSize() const
{
	if( !IsLoaded() )
	{
		return 0;
	}

	size_t baseSize = opts.width * opts.height;
	if( opts.numLevels > 1 && !opts.isRenderTarget )
	{
		baseSize *= 4;
		baseSize /= 3;
	}

	if( opts.textureType == DTT_2D_ARRAY && opts.format != FMT_SHADOW_ARRAY )
	{
		baseSize *= ( size_t )( opts.arraySize > 0 ? opts.arraySize : 6 );
	}

	baseSize *= BitsForFormat( opts.format );
	baseSize /= 8;

	return int( baseSize );
}

/*
==================
Print
==================
*/
void idImage::Print() const
{
	if( generatorFunction )
	{
		common->Printf( "F" );
	}
	else
	{
		common->Printf( " " );
	}

	switch( opts.textureType )
	{
		case DTT_2D:
			common->Printf( "      " );
			break;
		case DTT_CUBIC:
			common->Printf( "C     " );
			break;

		case DTT_2D_ARRAY:
			common->Printf( "2D-A  " );
			break;

		case DTT_2D_MULTISAMPLE:
			common->Printf( "2D-MS " );
			break;

		default:
			common->Printf( "<BAD TYPE:%i>", opts.textureType );
			break;
	}

	common->Printf( "%4i %4i ",	opts.width, opts.height );

	switch( opts.format )
	{
#define NAME_FORMAT( x ) case FMT_##x: common->Printf( "%-16s ", #x ); break;
			NAME_FORMAT( NONE );
			NAME_FORMAT( RGBA8 );
			NAME_FORMAT( XRGB8 );
			NAME_FORMAT( RGB565 );
			NAME_FORMAT( L8A8 );
			NAME_FORMAT( ALPHA );
			NAME_FORMAT( LUM8 );
			NAME_FORMAT( INT8 );
			NAME_FORMAT( DXT1 );
			NAME_FORMAT( DXT5 );
			// RB begin
			NAME_FORMAT( ETC1_RGB8_OES );
			NAME_FORMAT( SHADOW_ARRAY );
			NAME_FORMAT( RG16F );
			NAME_FORMAT( RGBA16F );
			NAME_FORMAT( RGBA32F );
			NAME_FORMAT( R32F );
			NAME_FORMAT( R8F );
			NAME_FORMAT( R11G11B10F );
			NAME_FORMAT( BC6H );
			NAME_FORMAT( BC7 );
			NAME_FORMAT( BC7_SRGB );
			// RB end
			NAME_FORMAT( DEPTH );
			NAME_FORMAT( DEPTH_STENCIL );
			NAME_FORMAT( X16 );
			NAME_FORMAT( Y16_X16 );
		default:
			common->Printf( "<%3i>", opts.format );
			break;
	}

	switch( filter )
	{
		case TF_DEFAULT:
			common->Printf( "mip  " );
			break;
		case TF_LINEAR:
			common->Printf( "linr " );
			break;
		case TF_NEAREST:
			common->Printf( "nrst " );
			break;
		case TF_NEAREST_MIPMAP:
			common->Printf( "nmip " );
			break;
		default:
			common->Printf( "<BAD FILTER:%i>", filter );
			break;
	}

	switch( repeat )
	{
		case TR_REPEAT:
			common->Printf( "rept " );
			break;
		case TR_CLAMP_TO_ZERO:
			common->Printf( "zero " );
			break;
		case TR_CLAMP_TO_ZERO_ALPHA:
			common->Printf( "azro " );
			break;
		case TR_CLAMP:
			common->Printf( "clmp " );
			break;
		default:
			common->Printf( "<BAD REPEAT:%i>", repeat );
			break;
	}

	common->Printf( "%4ik ", StorageSize() / 1024 );

	common->Printf( " %s\n", GetName() );
}

/*
===============
idImage::PrepareSettingsReload

TRACK J ( WP-J12 ), review fix F2: true when the loaded image no longer matches the settings it was loaded under, so
reloadImages and the next level load reload it whatever its file times, its grace or referencedOutsideLevelLoad:
- image_mipFilter ( the mips package's test, moved here from Reload ); a change also clears the format and level count
  the next load derives again;
- image_normalVariance, for a normal map the bake takes: loaded under the other value, or loaded from its base on the
  backend's first bind, which may not make its side file ( F1 ). WP-J12c: a normal map uploaded from a packed base
  matches both values ( the shaders read its red and blue only with the setting on ) and is never purged for it; a
  plain one loaded with the setting off is, when it turns on, so the next load packs it in place. Review fix F6: a
  packed one whose trailer's CRC went unchecked ( loaded with the setting off ) is purged once the setting is on, so
  the next level load checks it. Review fix F2: one converted plain where packing may not write, so the next level load
  packs it in place. Under DMAP only the first
===============
*/
bool idImage::PrepareSettingsReload()
{
	if( !isLoaded )
	{
		return false;
	}

	// ---- MS ( M-name ) ----
	const bool wantMipFilter = R_ImageTakesMipFilter( imgName, usage, cubeFiles, filter );
	const bool mipFilterChanged = ( opts.mipFilter != wantMipFilter );
	// ---- END MS ----
	const bool hpNormalChanged = ( usage == TD_BUMP ) && ( highPrecisionNormalOn != image_highPrecisionNormals.GetBool() );

#if !defined( DMAP )
	const bool on = image_normalVariance.GetBool();
	const bool nvChanged = usage == TD_BUMP && opts.textureType == DTT_2D && ( opts.format == FMT_DXT5 || opts.format == FMT_RGBA8 || opts.format == FMT_BC7 ) && opts.numLevels > 1
						   && ( opts.colorFormat == CFM_NORMAL_DXT5 || opts.colorFormat == CFM_NORMAL_DXT5_NV )
						   && ( ( !normalVariancePacked && normalVarianceOn != on ) || ( on && normalVarianceWanted )
								|| ( normalVariancePacked && on && !normalVariancePackedChecked )		// review fix F6
								|| normalVariancePackOwed );												// review fix F2
#else
	const bool nvChanged = false;
#endif

	if( mipFilterChanged || hpNormalChanged )
	{
		opts.format = FMT_NONE;
		opts.numLevels = 0;
	}
	return mipFilterChanged || hpNormalChanged || nvChanged;
}

/*
===============
idImage::Reload
===============
*/
void idImage::Reload( bool force, nvrhi::ICommandList* commandList )
{
	// always regenerate functional images
	if( generatorFunction )
	{
		//common->DPrintf( "regenerating %s.\n", GetName() );
		generatorFunction( this, commandList );
		return;
	}

	// ---- TRACK J ( WP-J12 ): review fix F2, the mips package's test and J12's in one predicate, shared with
	// idImageManager::BeginLevelLoad ----
	const bool settingsChanged = PrepareSettingsReload();
	// ---- END TRACK J ----

	// check file times
	if( !force && !settingsChanged )
	{
		ID_TIME_T current;
		if( cubeFiles == CF_NATIVE || cubeFiles == CF_NATIVE_HDR || cubeFiles == CF_CAMERA || cubeFiles == CF_QUAKE1 || cubeFiles == CF_SINGLE || cubeFiles == CF_PANORAMA )
		{
			R_LoadCubeImages( imgName, cubeFiles, NULL, NULL, &current );
		}
		else
		{
			// get the current values
			R_LoadImageProgram( imgName, NULL, NULL, NULL, &current );
		}
		if( current <= sourceFileTime )
		{
			return;
		}
	}

	common->DPrintf( "reloading %s.\n", GetName() );

	opts.format = FMT_NONE;
	opts.numLevels = 0;

	PurgeImage();

	DeferredLoadImage();
}

/*
===============
idImage::PurgeForReload
Purges GPU + pending upload state and resets opts.format/numLevels so a later load
re-derives format/mip opts cleanly instead of inheriting stale live-override opts.
===============
*/
void idImage::PurgeForReload()
{
	opts.format = FMT_NONE;
	opts.numLevels = 0;
	PurgeImage();
	DeferredPurgeImage();
}

/*
===============
idImage::UploadLiveOverrideRGBA8
Sink Render Bridge: format-aware uncompressed live override across sRGB diffuse,
wy-swizzled normals (CFM_NORMAL_DXT5), green-alpha coverage/font (CFM_GREEN_ALPHA),
and linear PBR/emissive maps without writing .bimage caches to disk.
===============
*/
void idImage::UploadLiveOverrideRGBA8( const byte* rgba8, int width, int height, nvrhi::ICommandList* commandList )
{
#if !defined( DMAP ) && defined( USE_NVRHI )
	if( rgba8 == NULL || width <= 0 || height <= 0 || commandList == NULL || cubeFiles != CF_2D )
	{
		return;
	}

	textureFormat_t targetFormat = FMT_RGBA8;
	textureColor_t targetColorFormat = CFM_DEFAULT;
	bool useSrgbMips = false;

	if( usage == TD_DIFFUSE || usage == TD_DIFFUSE_SLOT )
	{
		targetFormat = FMT_SRGBA8;
		targetColorFormat = CFM_DEFAULT;
		useSrgbMips = true;
	}
	else if( usage == TD_DEFAULT || usage == TD_LIGHT )
	{
		// Unlit/default stages linearize in shader ALU; keep UNORM storage with linear-light mips.
		targetFormat = FMT_RGBA8;
		targetColorFormat = CFM_DEFAULT;
		useSrgbMips = true;
	}
	else if( usage == TD_BUMP )
	{
		// Sink normal shaders sample bump.wy (Alpha = X, Green = Y; CFM_NORMAL_DXT5)
		targetFormat = FMT_RGBA8;
		targetColorFormat = CFM_NORMAL_DXT5;
	}
	else if( usage == TD_COVERAGE || usage == TD_FONT )
	{
		// CFM_GREEN_ALPHA swizzles alpha into green
		targetFormat = FMT_RGBA8;
		targetColorFormat = CFM_GREEN_ALPHA;
	}

	const bool wantMips = ( filter != TF_LINEAR && filter != TF_NEAREST );
	int numLevels = 1;
	size_t totalMipBytes = 0;
	size_t mipOffsets[MAX_TEXTURE_LEVELS] = {};
	if( wantMips )
	{
		for( int mw = width, mh = height; ( mw > 1 || mh > 1 ) && numLevels < MAX_TEXTURE_LEVELS; )
		{
			mw = Max( 1, mw >> 1 );
			mh = Max( 1, mh >> 1 );
			mipOffsets[numLevels] = totalMipBytes;
			totalMipBytes += ( size_t )mw * ( size_t )mh * 4u;
			++numLevels;
		}
	}

	// Build un-swizzled source mip chain for levels 1 .. numLevels - 1 in a single uninitialized scratch slab.
	idTempArray<byte> mipSlab( totalMipBytes );
	if( numLevels > 1 )
	{
		// Power-of-two fixed-point LUTs: sRGB -> linear in [0..32768], average of 4 -> [0..8192] -> sRGB byte (0 LSB round-trip error).
		static uint16 srgbToLin15[256];
		static byte lin13ToSrgb[8193];
		static const bool srgbLutInitialized = []() {
			for( int i = 0; i < 256; ++i )
			{
				const float s = ( float )i * ( 1.0f / 255.0f );
				const float lin = ( s <= 0.04045f )
					? ( s * ( 1.0f / 12.92f ) )
					: std::pow( ( s + 0.055f ) * ( 1.0f / 1.055f ), 2.4f );
				srgbToLin15[i] = ( uint16 )idMath::ClampInt( 0, 32768, idMath::Ftoi( lin * 32768.0f + 0.5f ) );
			}
			for( int i = 0; i <= 8192; ++i )
			{
				const float v = ( float )i * ( 1.0f / 8192.0f );
				const float s = ( v <= 0.0031308f )
					? ( v * 12.92f )
					: ( 1.055f * std::pow( v, 1.0f / 2.4f ) - 0.055f );
				lin13ToSrgb[i] = ( byte )idMath::ClampInt( 0, 255, idMath::Ftoi( s * 255.0f + 0.5f ) );
			}
			return true;
		}();
		( void )srgbLutInitialized;

		int curW = width;
		int curH = height;
		const byte* prevPtr = rgba8;

		for( int level = 1; level < numLevels; ++level )
		{
			const int nextW = Max( 1, curW >> 1 );
			const int nextH = Max( 1, curH >> 1 );
			byte* nextPtr = mipSlab.Ptr() + mipOffsets[level];

			for( int y = 0; y < nextH; ++y )
			{
				const int sy0 = y * 2;
				const int sy1 = Min( sy0 + 1, curH - 1 );
				const byte* row0 = prevPtr + ( size_t )sy0 * ( size_t )curW * 4u;
				const byte* row1 = prevPtr + ( size_t )sy1 * ( size_t )curW * 4u;
				byte* dstRow = nextPtr + ( size_t )y * ( size_t )nextW * 4u;

				for( int x = 0; x < nextW; ++x )
				{
					const int sx0 = x * 2;
					const int sx1 = Min( sx0 + 1, curW - 1 );
					const byte* p00 = row0 + ( size_t )sx0 * 4u;
					const byte* p10 = row0 + ( size_t )sx1 * 4u;
					const byte* p01 = row1 + ( size_t )sx0 * 4u;
					const byte* p11 = row1 + ( size_t )sx1 * 4u;
					byte* dst = dstRow + ( size_t )x * 4u;

					if( useSrgbMips )
					{
						for( int c = 0; c < 3; ++c )
						{
							const uint32 sum = ( uint32 )srgbToLin15[p00[c]] + srgbToLin15[p10[c]] + srgbToLin15[p01[c]] + srgbToLin15[p11[c]];
							dst[c] = lin13ToSrgb[( sum + 8u ) >> 4];
						}
						dst[3] = ( byte )( ( ( unsigned int )p00[3] + p10[3] + p01[3] + p11[3] + 2u ) >> 2 );
					}
					else if( usage == TD_BUMP )
					{
						const byte* ps[4] = { p00, p10, p01, p11 };
						float nx = 0.0f;
						float ny = 0.0f;
						float nz = 0.0f;
						for( int k = 0; k < 4; ++k )
						{
							nx += ( float )ps[k][0] * ( 1.0f / 127.5f ) - 1.0f;
							ny += ( float )ps[k][1] * ( 1.0f / 127.5f ) - 1.0f;
							nz += Max( ( float )ps[k][2] * ( 1.0f / 127.5f ) - 1.0f, 0.0f );
						}
						nx *= 0.25f;
						ny *= 0.25f;
						nz *= 0.25f;
						const float len = std::sqrt( nx * nx + ny * ny + nz * nz );
						if( len < 1e-5f )
						{
							nx = 0.0f;
							ny = 0.0f;
							nz = 1.0f;
						}
						else
						{
							const float invLen = 1.0f / len;
							nx *= invLen;
							ny *= invLen;
							nz *= invLen;
						}
						dst[0] = ( byte )idMath::ClampInt( 0, 255, idMath::Ftoi( ( nx * 0.5f + 0.5f ) * 255.0f + 0.5f ) );
						dst[1] = ( byte )idMath::ClampInt( 0, 255, idMath::Ftoi( ( ny * 0.5f + 0.5f ) * 255.0f + 0.5f ) );
						dst[2] = ( byte )idMath::ClampInt( 0, 255, idMath::Ftoi( ( nz * 0.5f + 0.5f ) * 255.0f + 0.5f ) );
						dst[3] = ( byte )( ( ( unsigned int )p00[3] + p10[3] + p01[3] + p11[3] + 2u ) >> 2 );
					}
					else
					{
						for( int c = 0; c < 4; ++c )
						{
							dst[c] = ( byte )( ( ( unsigned int )p00[c] + p10[c] + p01[c] + p11[c] + 2u ) >> 2 );
						}
					}
				}
			}

			curW = nextW;
			curH = nextH;
			prevPtr = nextPtr;
		}
	}

	PurgeImage();
	DeferredPurgeImage();
	opts.textureType = DTT_2D;
	opts.format = targetFormat;
	opts.colorFormat = targetColorFormat;
	opts.width = width;
	opts.height = height;
	opts.numLevels = numLevels;
	opts.samples = 1;
	opts.isDynamic = false;
	opts.isRenderTarget = false;
	opts.isUAV = false;
	opts.gammaMips = useSrgbMips;
	opts.mipFilter = R_ImageTakesMipFilter( imgName, usage, cubeFiles, filter );
	defaulted = false;

	AllocImage();
	if( texture != nullptr )
	{
		const bool needSwizzle = ( targetColorFormat == CFM_NORMAL_DXT5 || targetColorFormat == CFM_GREEN_ALPHA );
		idTempArray<byte> converted( needSwizzle ? ( ( size_t )width * ( size_t )height * 4u ) : 0u );

		commandList->beginTrackingTextureState( texture, nvrhi::AllSubresources, nvrhi::ResourceStates::Common );

		int mipW = width;
		int mipH = height;
		for( int level = 0; level < numLevels; ++level )
		{
			const byte* mipSrc = ( level == 0 ) ? rgba8 : ( mipSlab.Ptr() + mipOffsets[level] );
			const byte* uploadPtr = mipSrc;
			const size_t mipPixels = ( size_t )mipW * ( size_t )mipH;

			if( targetColorFormat == CFM_NORMAL_DXT5 )
			{
				for( size_t i = 0; i < mipPixels; ++i )
				{
					const byte* src = mipSrc + i * 4u;
					byte* dst = converted.Ptr() + i * 4u;
					dst[0] = 0;
					dst[1] = src[1];
					dst[2] = 123;
					dst[3] = src[0];
				}
				uploadPtr = converted.Ptr();
			}
			else if( targetColorFormat == CFM_GREEN_ALPHA )
			{
				for( size_t i = 0; i < mipPixels; ++i )
				{
					const byte* src = mipSrc + i * 4u;
					byte* dst = converted.Ptr() + i * 4u;
					dst[0] = 255;
					dst[1] = src[3];
					dst[2] = 255;
					dst[3] = 255;
				}
				uploadPtr = converted.Ptr();
			}

			commandList->writeTexture( texture, 0, ( uint32 )level, uploadPtr, GetRowPitch( opts.format, mipW ) );
			mipW = Max( 1, mipW >> 1 );
			mipH = Max( 1, mipH >> 1 );
		}

		commandList->setPermanentTextureState( texture, nvrhi::ResourceStates::ShaderResource );
		commandList->commitBarriers();
		backEnd.ResetGraphicsStateCache();
		isLoaded.store( true, std::memory_order_release );
	}
	else
	{
		opts.format = FMT_NONE;
		opts.numLevels = 0;
	}
#else
	( void )rgba8;
	( void )width;
	( void )height;
	( void )commandList;
#endif
}



