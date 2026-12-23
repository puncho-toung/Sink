/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2025 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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



/*
================================================================================================

	idBinaryImage

================================================================================================
*/

#include "RenderCommon.h"
#include "DXT/DXTCodec.h"
#include "Color/ColorSpace.h"
#include "../framework/AtomicFileStage.h"
#include "../framework/PositionedIO.h"

#include "../libs/mesa/format_r11g11b10f.h"

idCVar image_highQualityCompression( "image_highQualityCompression", "0", CVAR_BOOL, "Compression quality for BC1/BC3/BC6H/BC7: 0 = fast profile (interactive dev loads), 1 = slow HQ profile (offline bakes/packaging)" );
// ---- MS ( M-name ) ----
idCVar image_mipFilter( "image_mipFilter", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "0 = today's mips byte for byte, 1 = RGBA-first rounded/sRGB/RMAO mips to 1x1 with coverage and Kaiser (needs reloadImages); images named with a leading '_', the engine's own generated or placeholder ones, keep mode 0", 0, 1 );
// ---- END MS ----
// ---- VB ( light image banding, 2026-12-02 ) ----
idCVar image_lightDeband( "image_lightDeband", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "1 = light images are smoothed at load, with no stepped bands of light on smooth surfaces: an image stored as RGB565 ( every retail projection image ) inside the half step its 5 or 6 bits left open, and a makeintensity( lights/... ) falloff image stored as DXT5 as RGBA8, inside the half steps of its colour and its alpha. No texel moves more than 4 of 255. 0 = the stored steps. Read when an image loads ( reloadImages )" );
// ---- END VB ----

static void R_PadRGBA8EdgeReplicate( const byte* src, int srcWidth, int srcHeight, byte* dst, int dstWidth, int dstHeight )
{
	for( int y = 0; y < dstHeight; y++ )
	{
		const int sy = ( y < srcHeight ) ? y : ( srcHeight - 1 );
		const byte* srcRow = src + sy * srcWidth * 4;
		byte* dstRow = dst + y * dstWidth * 4;
		memcpy( dstRow, srcRow, srcWidth * 4 );
		const byte* edgePx = srcRow + ( srcWidth - 1 ) * 4;
		for( int x = srcWidth; x < dstWidth; x++ )
		{
			dstRow[x * 4 + 0] = edgePx[0];
			dstRow[x * 4 + 1] = edgePx[1];
			dstRow[x * 4 + 2] = edgePx[2];
			dstRow[x * 4 + 3] = edgePx[3];
		}
	}
}

/*
========================
idBinaryImage::Load2DFromMemory
========================
*/
void idBinaryImage::Load2DFromMemory( int width, int height, const byte* pic_const, int numLevels, textureFormat_t& textureFormat, textureColor_t& colorFormat, bool gammaMips, textureUsage_t usage, textureRepeat_t repeat, byte coverageThreshold, bool useMipFilter )
{
	// ---- MS ( M-rgba ) ----
	if( useMipFilter )
	{
		Load2DFromMemory_M1( width, height, pic_const, numLevels, textureFormat, colorFormat, gammaMips, usage, repeat, coverageThreshold );
		return;
	}
	// ---- END MS ----
#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)
	if( textureFormat == FMT_BC7_SRGB )
	{
		textureFormat = FMT_DXT5;
		colorFormat = CFM_YCOCG_DXT5;
	}
	else if( textureFormat == FMT_BC7 )
	{
		textureFormat = FMT_RGBA8;
	}
#endif
	fileData.textureType = DTT_2D;
	fileData.format = textureFormat;
	fileData.colorFormat = colorFormat;
	fileData.width = width;
	fileData.height = height;
	fileData.numLevels = numLevels;

	common->LoadPacifierBinarizeInfo( va( "(%d x %d)", width, height ) );

#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
	const bool useBc7Alpha = ( textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB ) && ( colorFormat == CFM_NORMAL_DXT5 || R_BC7ShouldUseAlpha( usage, pic_const, width, height ) );
#endif

	byte* pic = ( byte* )Mem_Alloc( width * height * 4, TAG_TEMP );
	memcpy( pic, pic_const, width * height * 4 );

	if( colorFormat == CFM_YCOCG_DXT5 )
	{
		// convert the image data to YCoCg and use the YCoCgDXT5 compressor
		idColorSpace::ConvertRGBToCoCg_Y( pic, pic, width, height );
	}
	else if( colorFormat == CFM_NORMAL_DXT5 )
	{
		// Blah, HQ swizzles automatically for DXT5, Fast and RGBA8/BC7 don't
		if( !image_highQualityCompression.GetBool() || textureFormat != FMT_DXT5 )
		{
			const byte normalBlue = ( textureFormat == FMT_RGBA8 || textureFormat == FMT_BC7 ) ? 123 : 0;
			for( int i = 0; i < width * height; i++ )
			{
				pic[i * 4 + 3] = pic[i * 4 + 0];
				pic[i * 4 + 0] = 0;
				pic[i * 4 + 2] = normalBlue;
			}
		}
	}
	else if( colorFormat == CFM_GREEN_ALPHA )
	{
		for( int i = 0; i < width * height; i++ )
		{
			pic[i * 4 + 1] = pic[i * 4 + 3];
			pic[i * 4 + 0] = 0;
			pic[i * 4 + 2] = 0;
			pic[i * 4 + 3] = 0;
		}
	}

	int	scaledWidth = width;
	int scaledHeight = height;
	images.SetNum( numLevels );
	for( int level = 0; level < images.Num(); level++ )
	{
		idBinaryImageData& img = images[ level ];

		common->LoadPacifierBinarizeMiplevel( level + 1, numLevels );

		// Images that are going to be DXT compressed and aren't multiples of 4 need to be
		// padded out before compressing.
		byte* dxtPic = pic;
		int	dxtWidth = 0;
		int	dxtHeight = 0;
		if( textureFormat == FMT_DXT5 || textureFormat == FMT_DXT1 || textureFormat == FMT_BC6H || textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB )
		{
			if( ( scaledWidth & 3 ) || ( scaledHeight & 3 ) )
			{
				dxtWidth = ( scaledWidth + 3 ) & ~3;
				dxtHeight = ( scaledHeight + 3 ) & ~3;
				if( textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB )
				{
					dxtPic = ( byte* )Mem_Alloc( dxtWidth * 4 * dxtHeight, TAG_IMAGE );
					R_PadRGBA8EdgeReplicate( pic, scaledWidth, scaledHeight, dxtPic, dxtWidth, dxtHeight );
				}
				else
				{
					dxtPic = ( byte* )Mem_ClearedAlloc( dxtWidth * 4 * dxtHeight, TAG_IMAGE );
					for( int i = 0; i < scaledHeight; i++ )
					{
						memcpy( dxtPic + i * dxtWidth * 4, pic + i * scaledWidth * 4, scaledWidth * 4 );
					}
				}
			}
			else
			{
				dxtPic = pic;
				dxtWidth = scaledWidth;
				dxtHeight = scaledHeight;
			}
		}

		img.level = level;
		img.destZ = 0;
		img.width = scaledWidth;
		img.height = scaledHeight;

		// compress data or convert floats as necessary
		if( textureFormat == FMT_DXT1 )
		{
			idDxtEncoder dxt;
			img.Alloc( dxtWidth * dxtHeight / 2 );
			if( image_highQualityCompression.GetBool() )
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT1HQ", width, height ) );

				dxt.CompressImageDXT1HQ( dxtPic, img.data, dxtWidth, dxtHeight );
			}
			else
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT1Fast", width, height ) );

				dxt.CompressImageDXT1Fast( dxtPic, img.data, dxtWidth, dxtHeight );
			}
		}
		else if( textureFormat == FMT_DXT5 )
		{
			idDxtEncoder dxt;
			img.Alloc( dxtWidth * dxtHeight );
			if( colorFormat == CFM_NORMAL_DXT5 )
			{
				if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - NormalMapDXT5HQ", width, height ) );

					dxt.CompressNormalMapDXT5HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - NormalMapDXT5Fast", width, height ) );

					dxt.CompressNormalMapDXT5Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
			else if( colorFormat == CFM_YCOCG_DXT5 )
			{
				if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - YCoCgDXT5HQ", width, height ) );

					dxt.CompressYCoCgDXT5HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - YCoCgDXT5Fast", width, height ) );

					dxt.CompressYCoCgDXT5Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
			else
			{
				fileData.colorFormat = colorFormat = CFM_DEFAULT;
				if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT5HQ", width, height ) );

					dxt.CompressImageDXT5HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT5Fast", width, height ) );

					dxt.CompressImageDXT5Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
		}
		else if( textureFormat == FMT_BC6H )
		{
#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)

			// RB: store as R11G11B10 because the generic fallback is too slow
			fileData.format = textureFormat = FMT_R11G11B10F;
			img.Alloc( scaledWidth * scaledHeight * 4 );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i ];
			}
#else
			img.Alloc( dxtWidth * dxtHeight );
			idDxtEncoder dxt;

			// ---- MS ( M2 ) ----
			if( image_highQualityCompression.GetBool() )
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC6HQ", width, height ) );

				dxt.CompressImageR11G11B10_BC6HQ( dxtPic, img.data, dxtWidth, dxtHeight );
			}
			else
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC6Fast", width, height ) );

				dxt.CompressImageR11G11B10_BC6Fast( dxtPic, img.data, dxtWidth, dxtHeight );
			}
			// ---- END MS ----
#endif
		}
		else if( textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB )
		{
#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
			img.Alloc( dxtWidth * dxtHeight );
			idDxtEncoder dxt;
			if( image_highQualityCompression.GetBool() )
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC7HQ", width, height ) );
				if( useBc7Alpha )
				{
					dxt.CompressImageRGBA_BC7HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					dxt.CompressImageRGB_BC7HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
			else
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC7Fast", width, height ) );
				if( useBc7Alpha )
				{
					dxt.CompressImageRGBA_BC7Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					dxt.CompressImageRGB_BC7Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
#else
			fileData.format = textureFormat = FMT_RGBA8;
			img.Alloc( scaledWidth * scaledHeight * 4 );
			memcpy( img.data, pic, img.dataSize );
#endif
		}
		else if( textureFormat == FMT_LUM8 || textureFormat == FMT_INT8 )
		{
			// LUM8 and INT8 just read the red channel
			img.Alloc( scaledWidth * scaledHeight );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i * 4 ];
			}
		}
		else if( textureFormat == FMT_ALPHA )
		{
			// ALPHA reads the alpha channel
			img.Alloc( scaledWidth * scaledHeight );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i * 4 + 3 ];
			}
		}
		else if( textureFormat == FMT_L8A8 )
		{
			// L8A8 reads the alpha and red channels
			img.Alloc( scaledWidth * scaledHeight * 2 );
			for( int i = 0; i < img.dataSize / 2; i++ )
			{
				img.data[ i * 2 + 0 ] = pic[ i * 4 + 0 ];
				img.data[ i * 2 + 1 ] = pic[ i * 4 + 3 ];
			}
		}
		else if( textureFormat == FMT_RGB565 )
		{
			img.Alloc( scaledWidth * scaledHeight * 2 );
			for( int i = 0; i < img.dataSize / 2; i++ )
			{
				unsigned short color = ( ( pic[ i * 4 + 0 ] >> 3 ) << 11 ) | ( ( pic[ i * 4 + 1 ] >> 2 ) << 5 ) | ( pic[ i * 4 + 2 ] >> 3 );
				img.data[ i * 2 + 0 ] = ( color >> 8 ) & 0xFF;
				img.data[ i * 2 + 1 ] = color & 0xFF;
			}
		}
		else if( textureFormat == FMT_RG16F )
		{
			// RB: copy it as it was a RGBA8 because of the same size
			img.Alloc( scaledWidth * scaledHeight * 4 );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i ];
			}
		}
		else if( textureFormat == FMT_R11G11B10F )
		{
			// RB: copy it as it was a RGBA8 because of the same size
			img.Alloc( scaledWidth * scaledHeight * 4 );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i ];
			}
		}
		else
		{
			fileData.format = textureFormat = FMT_RGBA8;
			img.Alloc( scaledWidth * scaledHeight * 4 );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i ];
			}
		}

		// if we had to pad to quads, free the padded version
		if( pic != dxtPic )
		{
			Mem_Free( dxtPic );
			dxtPic = NULL;
		}

		// downsample for the next level
		byte* shrunk = NULL;
		if( textureFormat == FMT_R11G11B10F || textureFormat == FMT_BC6H )
		{
			shrunk = R_MipMapR11G11B10F( pic, scaledWidth, scaledHeight );
		}
		else if( gammaMips )
		{
			shrunk = R_MipMapWithGamma( pic, scaledWidth, scaledHeight );
		}
		else
		{
			shrunk = R_MipMap( pic, scaledWidth, scaledHeight );
		}
		Mem_Free( pic );
		pic = shrunk;

		scaledWidth = Max( 1, scaledWidth >> 1 );
		scaledHeight = Max( 1, scaledHeight >> 1 );
	}

	Mem_Free( pic );
}


/*
========================
RB idBinaryImage::Load2DAtlasMipchainFromMemory
========================
*/
void idBinaryImage::Load2DAtlasMipchainFromMemory( int width, int height, const byte* pic_const, int numLevels, textureFormat_t& textureFormat, textureColor_t& colorFormat )
{
	int sourceWidth = width * ( 2.0f / 3.0f ); // RB

#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)
	if( textureFormat == FMT_BC7_SRGB )
	{
		textureFormat = FMT_DXT5;
		colorFormat = CFM_YCOCG_DXT5;
	}
	else if( textureFormat == FMT_BC7 )
	{
		textureFormat = FMT_RGBA8;
	}
#endif

	fileData.textureType = DTT_2D;
	fileData.format = textureFormat;
	fileData.colorFormat = colorFormat;
	fileData.width = sourceWidth;
	fileData.height = height;
	fileData.numLevels = numLevels;

	common->LoadPacifierBinarizeInfo( va( "(%d x %d)", width, height ) );

	byte* sourcePic = ( byte* )Mem_Alloc( width * height * 4, TAG_TEMP );
	memcpy( sourcePic, pic_const, width * height * 4 );

	if( colorFormat == CFM_YCOCG_DXT5 )
	{
		// convert the image data to YCoCg and use the YCoCgDXT5 compressor
		idColorSpace::ConvertRGBToCoCg_Y( sourcePic, sourcePic, width, height );
	}
	else if( colorFormat == CFM_NORMAL_DXT5 )
	{
		// Blah, HQ swizzles automatically for DXT5, Fast and RGBA8/BC7 don't
		if( !image_highQualityCompression.GetBool() || textureFormat != FMT_DXT5 )
		{
			const byte normalBlue = ( textureFormat == FMT_RGBA8 || textureFormat == FMT_BC7 ) ? 123 : 0;
			for( int i = 0; i < width * height; i++ )
			{
				sourcePic[i * 4 + 3] = sourcePic[i * 4 + 0];
				sourcePic[i * 4 + 0] = 0;
				sourcePic[i * 4 + 2] = normalBlue;
			}
		}
	}
	else if( colorFormat == CFM_GREEN_ALPHA )
	{
		for( int i = 0; i < width * height; i++ )
		{
			sourcePic[i * 4 + 1] = sourcePic[i * 4 + 3];
			sourcePic[i * 4 + 0] = 0;
			sourcePic[i * 4 + 2] = 0;
			sourcePic[i * 4 + 3] = 0;
		}
	}

	images.SetNum( numLevels );

	const int numColors = 5;
	static idVec4 colors[numColors] = { colorBlue, colorCyan, colorGreen, colorYellow, colorRed };

#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
	bool useBc7Alpha = false;
#endif

	for( int level = 0; level < images.Num(); level++ )
	{
		idBinaryImageData& img = images[ level ];

		// RB: create shrunk image which is a copy of the sub image in the atlas
		idVec4 rect = R_CalculateMipRect( sourceWidth, level );

		int	scaledWidth = rect.z;
		int scaledHeight = rect.w;

		byte* pic = ( byte* )Mem_Alloc( scaledWidth * scaledHeight * 4, TAG_TEMP );

		for( int x = rect.x; x < ( rect.x + rect.z ); x++ )
			//for( int x = 0; x < rect.z; x++ )
		{
			for( int y = rect.y; y < ( rect.y + rect.w ); y++ )
				//for( int y = 0; y < rect.w; y++ )
			{
				int sx = x - rect.x;
				int sy = y - rect.y;

#if 1
				pic[( sy * scaledWidth + sx ) * 4 + 0] = sourcePic[( y * width + x ) * 4 + 0];
				pic[( sy * scaledWidth + sx ) * 4 + 1] = sourcePic[( y * width + x ) * 4 + 1];
				pic[( sy * scaledWidth + sx ) * 4 + 2] = sourcePic[( y * width + x ) * 4 + 2];
				pic[( sy * scaledWidth + sx ) * 4 + 3] = sourcePic[( y * width + x ) * 4 + 3];
#else
				int colorIdx = level % numColors;
				float color[3];
				color[0] = colors[ colorIdx ].x;
				color[0] = colors[ colorIdx ].y;
				color[0] = colors[ colorIdx ].z;

				uint32_t value = float3_to_r11g11b10f( color );

				union
				{
					uint32	i;
					byte	b[4];
				} tmp;

				tmp.i = value;

				//*( uint32_t* )pic[( sy * scaledWidth + sx ) * 3] = value;

				pic[( sy * scaledWidth + sx ) * 4 + 0] = tmp.b[0];
				pic[( sy * scaledWidth + sx ) * 4 + 1] = tmp.b[1];
				pic[( sy * scaledWidth + sx ) * 4 + 2] = tmp.b[2];
				pic[( sy * scaledWidth + sx ) * 4 + 3] = tmp.b[3];
#endif
			}
		}

		common->LoadPacifierBinarizeProgressIncrement( rect.x * rect.y );
		// RB end

#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
		if( level == 0 && ( textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB ) )
		{
			useBc7Alpha = ( colorFormat == CFM_NORMAL_DXT5 ) || R_BC7ShouldUseAlpha( TD_DEFAULT, pic, scaledWidth, scaledHeight );
		}
#endif

		common->LoadPacifierBinarizeMiplevel( level + 1, numLevels );

		// Images that are going to be DXT compressed and aren't multiples of 4 need to be
		// padded out before compressing.
		byte* dxtPic = pic;
		int	dxtWidth = 0;
		int	dxtHeight = 0;
		if( textureFormat == FMT_DXT5 || textureFormat == FMT_DXT1 || textureFormat == FMT_BC6H || textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB )
		{
			if( ( scaledWidth & 3 ) || ( scaledHeight & 3 ) )
			{
				dxtWidth = ( scaledWidth + 3 ) & ~3;
				dxtHeight = ( scaledHeight + 3 ) & ~3;
				if( textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB )
				{
					dxtPic = ( byte* )Mem_Alloc( dxtWidth * 4 * dxtHeight, TAG_IMAGE );
					R_PadRGBA8EdgeReplicate( pic, scaledWidth, scaledHeight, dxtPic, dxtWidth, dxtHeight );
				}
				else
				{
					dxtPic = ( byte* )Mem_ClearedAlloc( dxtWidth * 4 * dxtHeight, TAG_IMAGE );
					for( int i = 0; i < scaledHeight; i++ )
					{
						memcpy( dxtPic + i * dxtWidth * 4, pic + i * scaledWidth * 4, scaledWidth * 4 );
					}
				}
			}
			else
			{
				dxtPic = pic;
				dxtWidth = scaledWidth;
				dxtHeight = scaledHeight;
			}
		}

		img.level = level;
		img.destZ = 0;
		img.width = scaledWidth;
		img.height = scaledHeight;

		// compress data or convert floats as necessary
		if( textureFormat == FMT_DXT1 )
		{
			idDxtEncoder dxt;
			img.Alloc( dxtWidth * dxtHeight / 2 );
			if( image_highQualityCompression.GetBool() )
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT1HQ", width, height ) );

				dxt.CompressImageDXT1HQ( dxtPic, img.data, dxtWidth, dxtHeight );
			}
			else
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT1Fast", width, height ) );

				dxt.CompressImageDXT1Fast( dxtPic, img.data, dxtWidth, dxtHeight );
			}
		}
		else if( textureFormat == FMT_DXT5 )
		{
			idDxtEncoder dxt;
			img.Alloc( dxtWidth * dxtHeight );
			if( colorFormat == CFM_NORMAL_DXT5 )
			{
				if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - NormalMapDXT5HQ", width, height ) );

					dxt.CompressNormalMapDXT5HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - NormalMapDXT5Fast", width, height ) );

					dxt.CompressNormalMapDXT5Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
			else if( colorFormat == CFM_YCOCG_DXT5 )
			{
				if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - YCoCgDXT5HQ", width, height ) );

					dxt.CompressYCoCgDXT5HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - YCoCgDXT5Fast", width, height ) );

					dxt.CompressYCoCgDXT5Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
			else
			{
				fileData.colorFormat = colorFormat = CFM_DEFAULT;
				if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT5HQ", width, height ) );

					dxt.CompressImageDXT5HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT5Fast", width, height ) );

					dxt.CompressImageDXT5Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
		}
		else if( textureFormat == FMT_BC6H )
		{
#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)

			// RB: store as R11G11B10 because the generic fallback is too slow
			fileData.format = textureFormat = FMT_R11G11B10F;
			img.Alloc( scaledWidth * scaledHeight * 4 );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i ];
			}
#else
			img.Alloc( dxtWidth * dxtHeight );
			idDxtEncoder dxt;

			// ---- MS ( M2 ) ----
			if( image_highQualityCompression.GetBool() )
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC6HQ", width, height ) );

				dxt.CompressImageR11G11B10_BC6HQ( dxtPic, img.data, dxtWidth, dxtHeight );
			}
			else
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC6Fast", width, height ) );

				dxt.CompressImageR11G11B10_BC6Fast( dxtPic, img.data, dxtWidth, dxtHeight );
			}
			// ---- END MS ----
#endif
		}
		else if( textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB )
		{
#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
			img.Alloc( dxtWidth * dxtHeight );
			idDxtEncoder dxt;
			if( image_highQualityCompression.GetBool() )
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC7HQ", width, height ) );
				if( useBc7Alpha )
				{
					dxt.CompressImageRGBA_BC7HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					dxt.CompressImageRGB_BC7HQ( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
			else
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC7Fast", width, height ) );
				if( useBc7Alpha )
				{
					dxt.CompressImageRGBA_BC7Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
				else
				{
					dxt.CompressImageRGB_BC7Fast( dxtPic, img.data, dxtWidth, dxtHeight );
				}
			}
#else
			fileData.format = textureFormat = FMT_RGBA8;
			img.Alloc( scaledWidth * scaledHeight * 4 );
			memcpy( img.data, pic, img.dataSize );
#endif
		}
		else if( textureFormat == FMT_LUM8 || textureFormat == FMT_INT8 )
		{
			// LUM8 and INT8 just read the red channel
			img.Alloc( scaledWidth * scaledHeight );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i * 4 ];
			}
		}
		else if( textureFormat == FMT_ALPHA )
		{
			// ALPHA reads the alpha channel
			img.Alloc( scaledWidth * scaledHeight );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i * 4 + 3 ];
			}
		}
		else if( textureFormat == FMT_L8A8 )
		{
			// L8A8 reads the alpha and red channels
			img.Alloc( scaledWidth * scaledHeight * 2 );
			for( int i = 0; i < img.dataSize / 2; i++ )
			{
				img.data[ i * 2 + 0 ] = pic[ i * 4 + 0 ];
				img.data[ i * 2 + 1 ] = pic[ i * 4 + 3 ];
			}
		}
		else if( textureFormat == FMT_RGB565 )
		{
			img.Alloc( scaledWidth * scaledHeight * 2 );
			for( int i = 0; i < img.dataSize / 2; i++ )
			{
				unsigned short color = ( ( pic[ i * 4 + 0 ] >> 3 ) << 11 ) | ( ( pic[ i * 4 + 1 ] >> 2 ) << 5 ) | ( pic[ i * 4 + 2 ] >> 3 );
				img.data[ i * 2 + 0 ] = ( color >> 8 ) & 0xFF;
				img.data[ i * 2 + 1 ] = color & 0xFF;
			}
		}
		else if( textureFormat == FMT_R11G11B10F )
		{
			// RB: copy it as it was a RGBA8 because of the same size
			img.Alloc( scaledWidth * scaledHeight * 4 );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i ];
			}
		}
		else
		{
			fileData.format = textureFormat = FMT_RGBA8;
			img.Alloc( scaledWidth * scaledHeight * 4 );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[ i ] = pic[ i ];
			}
		}

		// if we had to pad to quads, free the padded version
		if( pic != dxtPic )
		{
			Mem_Free( dxtPic );
			dxtPic = NULL;
		}

		Mem_Free( pic );
	}

	Mem_Free( sourcePic );
}

/*
========================
PadImageTo4x4

DXT Compression requres a complete 4x4 block, even if the GPU will only be sampling
a subset of it, so pad to 4x4 with replicated texels to maximize compression.
========================
*/
static void PadImageTo4x4( const byte* src, int width, int height, byte dest[64] )
{
	// we probably will need to support this for non-square images, but I'll address
	// that when needed
	assert( width <= 4 && height <= 4 );
	assert( width > 0 && height > 0 );

	for( int y = 0 ; y < 4 ; y++ )
	{
		int	sy = y % height;
		for( int x = 0 ; x < 4 ; x++ )
		{
			int	sx = x % width;
			for( int c = 0 ; c < 4 ; c++ )
			{
				dest[( y * 4 + x ) * 4 + c] = src[( sy * width + sx ) * 4 + c];
			}
		}
	}
}

/*
========================
idBinaryImage::LoadCubeFromMemory
========================
*/
void idBinaryImage::LoadCubeFromMemory( int width, const byte* pics[6], int numLevels, textureFormat_t& textureFormat, bool gammaMips )
{
	common->LoadPacifierBinarizeInfo( va( "cube (%d)", width ) );

	fileData.textureType = DTT_CUBIC;
	fileData.format = textureFormat;
	fileData.colorFormat = CFM_DEFAULT;
#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)
	if( textureFormat == FMT_BC7_SRGB )
	{
		fileData.format = textureFormat = FMT_DXT5;
		fileData.colorFormat = CFM_YCOCG_DXT5;
	}
	else if( textureFormat == FMT_BC7 )
	{
		fileData.format = textureFormat = FMT_RGBA8;
	}
#endif
	fileData.height = fileData.width = width;
	fileData.numLevels = numLevels;

#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
	bool useBc7Alpha = false;
	if( textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB )
	{
		for( int side = 0; side < 6 && !useBc7Alpha; side++ )
		{
			useBc7Alpha = R_BC7ShouldUseAlpha( TD_DEFAULT, pics[side], width, width );
		}
	}
#endif

	images.SetNum( fileData.numLevels * 6 );

	for( int side = 0; side < 6; side++ )
	{
		const byte* orig = pics[side];
		const byte* pic = orig;
		int	scaledWidth = fileData.width;

		for( int level = 0; level < fileData.numLevels; level++ )
		{
			// compress data or convert floats as necessary
			idBinaryImageData& img = images[ level * 6 + side ];

			common->LoadPacifierBinarizeMiplevel( level, fileData.numLevels );

			// handle padding blocks less than 4x4 for the DXT compressors
			ALIGN16( byte padBlock[64] );
			int		padSize;
			const byte* padSrc;

			if( scaledWidth < 4 && ( textureFormat == FMT_DXT1 || textureFormat == FMT_DXT5 || textureFormat == FMT_BC6H || textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB ) )
			{
				PadImageTo4x4( pic, scaledWidth, scaledWidth, padBlock );
				padSize = 4;
				padSrc = padBlock;
			}
			else
			{
				padSize = scaledWidth;
				padSrc = pic;
			}

			img.level = level;
			img.destZ = side;
			img.width = padSize;
			img.height = padSize;

			if( textureFormat == FMT_DXT1 )
			{
				img.Alloc( padSize * padSize / 2 );
				idDxtEncoder dxt;

				if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT1HQ", width, width ) );

					dxt.CompressImageDXT1HQ( padSrc, img.data, padSize, padSize );
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT1Fast", width, width ) );

					dxt.CompressImageDXT1Fast( padSrc, img.data, padSize, padSize );
				}
			}
			else if( textureFormat == FMT_DXT5 )
			{
				img.Alloc( padSize * padSize );
				idDxtEncoder dxt;

				if( fileData.colorFormat == CFM_YCOCG_DXT5 )
				{
					idTempArray<byte> ycocg( padSize * padSize * 4 );
					idColorSpace::ConvertRGBToCoCg_Y( ycocg.Ptr(), padSrc, padSize, padSize );
					if( image_highQualityCompression.GetBool() )
					{
						common->LoadPacifierBinarizeInfo( va( "(%d x %d) - YCoCgDXT5HQ", width, width ) );
						dxt.CompressYCoCgDXT5HQ( ycocg.Ptr(), img.data, padSize, padSize );
					}
					else
					{
						common->LoadPacifierBinarizeInfo( va( "(%d x %d) - YCoCgDXT5Fast", width, width ) );
						dxt.CompressYCoCgDXT5Fast( ycocg.Ptr(), img.data, padSize, padSize );
					}
				}
				else if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT5HQ", width, width ) );

					dxt.CompressImageDXT5HQ( padSrc, img.data, padSize, padSize );
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - DXT5Fast", width, width ) );

					dxt.CompressImageDXT5Fast( padSrc, img.data, padSize, padSize );
				}
			}
			else if( textureFormat == FMT_BC6H )
			{
#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)

				// RB: store as R11G11B10 because the generic fallback is too slow
				fileData.format = textureFormat = FMT_R11G11B10F;
				img.Alloc( padSize * padSize * 4 );
				for( int i = 0; i < img.dataSize; i++ )
				{
					img.data[ i ] = padSrc[ i ];
				}
#else
				img.Alloc( padSize * padSize );
				idDxtEncoder dxt;

				if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC6HQ", width, width ) );

					dxt.CompressImageR11G11B10_BC6HQ( padSrc, img.data, padSize, padSize );
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC6Fast", width, width ) );

					dxt.CompressImageR11G11B10_BC6Fast( padSrc, img.data, padSize, padSize );
				}
#endif
			}
			else if( textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB )
			{
#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
				img.Alloc( padSize * padSize );
				idDxtEncoder dxt;

				if( image_highQualityCompression.GetBool() )
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC7HQ", width, width ) );
					if( useBc7Alpha )
					{
						dxt.CompressImageRGBA_BC7HQ( padSrc, img.data, padSize, padSize );
					}
					else
					{
						dxt.CompressImageRGB_BC7HQ( padSrc, img.data, padSize, padSize );
					}
				}
				else
				{
					common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC7Fast", width, width ) );
					if( useBc7Alpha )
					{
						dxt.CompressImageRGBA_BC7Fast( padSrc, img.data, padSize, padSize );
					}
					else
					{
						dxt.CompressImageRGB_BC7Fast( padSrc, img.data, padSize, padSize );
					}
				}
#else
				fileData.format = textureFormat = FMT_RGBA8;
				img.Alloc( padSize * padSize * 4 );
				memcpy( img.data, padSrc, img.dataSize );
#endif
			}
			else if( textureFormat == FMT_R11G11B10F )
			{
				// RB: copy it as it was a RGBA8 because of the same size
				img.Alloc( padSize * padSize * 4 );
				for( int i = 0; i < img.dataSize; i++ )
				{
					img.data[ i ] = pic[ i ];
				}
			}
			else
			{
				fileData.format = textureFormat = FMT_RGBA8;
				img.Alloc( padSize * padSize * 4 );
				memcpy( img.data, pic, img.dataSize );
			}

			// downsample for the next level
			byte* shrunk = NULL;
			if( textureFormat == FMT_R11G11B10F || textureFormat == FMT_BC6H )
			{
				shrunk = R_MipMapR11G11B10F( pic, scaledWidth, scaledWidth );
			}
			else if( gammaMips )
			{
				shrunk = R_MipMapWithGamma( pic, scaledWidth, scaledWidth );
			}
			else
			{
				shrunk = R_MipMap( pic, scaledWidth, scaledWidth );
			}
			if( pic != orig )
			{
				Mem_Free( ( void* )pic );
				pic = NULL;
			}
			pic = shrunk;

			scaledWidth = Max( 1, scaledWidth >> 1 );
		}
		if( pic != orig )
		{
			// free the down sampled version
			Mem_Free( ( void* )pic );
			pic = NULL;
		}
	}
}

/*
========================
idBinaryImage::LoadCubeMipchainFromMemory

Like LoadCubeFromMemory, but takes one SUPPLIED prefiltered face per mip level and never
box-downsamples. faceMips is indexed [side * numLevels + level]; each face is R11G11B10F.
========================
*/
void idBinaryImage::LoadCubeMipchainFromMemory(int width, const byte* const* faceMips, int numLevels, textureFormat_t& textureFormat)
{
	fileData.textureType = DTT_CUBIC;
	fileData.format = textureFormat;
	fileData.colorFormat = CFM_DEFAULT;
#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)
	if (textureFormat == FMT_BC7_SRGB)
	{
		fileData.format = textureFormat = FMT_DXT5;
		fileData.colorFormat = CFM_YCOCG_DXT5;
	}
	else if (textureFormat == FMT_BC7)
	{
		fileData.format = textureFormat = FMT_RGBA8;
	}
#endif
	fileData.height = fileData.width = width;
	fileData.numLevels = numLevels;

#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
	bool useBc7Alpha = false;
	if (textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB)
	{
		for (int side = 0; side < 6 && !useBc7Alpha; side++)
		{
			useBc7Alpha = R_BC7ShouldUseAlpha(TD_DEFAULT, faceMips[side * numLevels], width, width);
		}
	}
#endif

	images.SetNum(numLevels * 6);

	for (int side = 0; side < 6; side++)
	{
		int scaledWidth = width;
		for (int level = 0; level < numLevels; level++)
		{
			idBinaryImageData& img = images[level * 6 + side];
			const byte* pic = faceMips[side * numLevels + level];	// this level's prefiltered face

			ALIGN16(byte padBlock[64]);
			int padSize;
			const byte* padSrc;
			if (scaledWidth < 4 && (textureFormat == FMT_BC6H || textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB || textureFormat == FMT_DXT1 || textureFormat == FMT_DXT5))
			{
				PadImageTo4x4(pic, scaledWidth, scaledWidth, padBlock);
				padSize = 4;
				padSrc = padBlock;
			}
			else
			{
				padSize = scaledWidth;
				padSrc = pic;
			}

			img.level = level;
			img.destZ = side;
			img.width = padSize;
			img.height = padSize;

			if (textureFormat == FMT_BC6H)
			{
#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)
				// generic fallback, same as LoadCubeFromMemory: store uncompressed R11G11B10F
				fileData.format = textureFormat = FMT_R11G11B10F;
				img.Alloc(padSize * padSize * 4);
				memcpy(img.data, padSrc, img.dataSize);
#else
				img.Alloc(padSize * padSize);
				idDxtEncoder dxt;
				if (image_highQualityCompression.GetBool())
				{
					dxt.CompressImageR11G11B10_BC6HQ(padSrc, img.data, padSize, padSize);
				}
				else
				{
					dxt.CompressImageR11G11B10_BC6Fast(padSrc, img.data, padSize, padSize);
				}
#endif
			}
			else if (textureFormat == FMT_BC7 || textureFormat == FMT_BC7_SRGB)
			{
#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
				img.Alloc(padSize * padSize);
				idDxtEncoder dxt;
				if (image_highQualityCompression.GetBool())
				{
					if (useBc7Alpha)
					{
						dxt.CompressImageRGBA_BC7HQ(padSrc, img.data, padSize, padSize);
					}
					else
					{
						dxt.CompressImageRGB_BC7HQ(padSrc, img.data, padSize, padSize);
					}
				}
				else
				{
					if (useBc7Alpha)
					{
						dxt.CompressImageRGBA_BC7Fast(padSrc, img.data, padSize, padSize);
					}
					else
					{
						dxt.CompressImageRGB_BC7Fast(padSrc, img.data, padSize, padSize);
					}
				}
#else
				fileData.format = textureFormat = FMT_RGBA8;
				img.Alloc(padSize * padSize * 4);
				memcpy(img.data, padSrc, img.dataSize);
#endif
			}
			else if (textureFormat == FMT_DXT5)
			{
				img.Alloc(padSize * padSize);
				idDxtEncoder dxt;
				if (fileData.colorFormat == CFM_YCOCG_DXT5)
				{
					idTempArray<byte> ycocg(padSize * padSize * 4);
					idColorSpace::ConvertRGBToCoCg_Y(ycocg.Ptr(), padSrc, padSize, padSize);
					if (image_highQualityCompression.GetBool())
					{
						dxt.CompressYCoCgDXT5HQ(ycocg.Ptr(), img.data, padSize, padSize);
					}
					else
					{
						dxt.CompressYCoCgDXT5Fast(ycocg.Ptr(), img.data, padSize, padSize);
					}
				}
				else if (image_highQualityCompression.GetBool())
				{
					dxt.CompressImageDXT5HQ(padSrc, img.data, padSize, padSize);
				}
				else
				{
					dxt.CompressImageDXT5Fast(padSrc, img.data, padSize, padSize);
				}
			}
			else if (textureFormat == FMT_R11G11B10F)
			{
				img.Alloc(padSize * padSize * 4);
				memcpy(img.data, pic, img.dataSize);
			}
			else
			{
				fileData.format = textureFormat = FMT_RGBA8;
				img.Alloc(padSize * padSize * 4);
				memcpy(img.data, pic, img.dataSize);
			}

			scaledWidth = Max(1, scaledWidth >> 1);	// advance size only — NO downsample
		}
	}
}

// ---- TRACK J ( WP-J34 ) ----
/*
========================
idBinaryImage::LoadCubeMipchainBC6HJob

LoadCubeMipchainFromMemory's BC6H path, line for line, for the probe bake's encode jobs: the same padding, headers and
encoder calls ( R_CompressR11G11B10_BC6Fast_Job, CompressImageR11G11B10_BC6Fast_SIMD without its messages ), so the
images are byte for byte the serial loop's. Nothing is printed; a refusal returns false with *error set.
========================
*/
#if defined( USE_INTRINSICS_SSE ) || defined( USE_INTRINSICS_NEON )
bool R_CompressR11G11B10_BC6Fast_Job( const byte* inBuf, byte* outBuf, int width, int height, halfFloat_t* scratch, bool hq );
#endif

bool idBinaryImage::LoadCubeMipchainBC6HJob( int width, const byte* const* faceMips, int numLevels, halfFloat_t* scratch, const char** error, bool hq )
{
#if defined( USE_INTRINSICS_SSE ) || defined( USE_INTRINSICS_NEON )
	fileData.textureType = DTT_CUBIC;
	fileData.format = FMT_BC6H;
	fileData.colorFormat = CFM_DEFAULT;
	fileData.height = fileData.width = width;
	fileData.numLevels = numLevels;

	images.SetNum( numLevels * 6 );

	for( int side = 0; side < 6; side++ )
	{
		int scaledWidth = width;
		for( int level = 0; level < numLevels; level++ )
		{
			idBinaryImageData& img = images[level * 6 + side];
			const byte* pic = faceMips[side * numLevels + level];

			ALIGN16( byte padBlock[64] );
			int padSize;
			const byte* padSrc;
			if( scaledWidth < 4 )
			{
				PadImageTo4x4( pic, scaledWidth, scaledWidth, padBlock );
				padSize = 4;
				padSrc = padBlock;
			}
			else
			{
				padSize = scaledWidth;
				padSrc = pic;
			}

			img.level = level;
			img.destZ = side;
			img.width = padSize;
			img.height = padSize;
			img.Alloc( padSize * padSize );
			if( img.data == NULL )
			{
				*error = "out of memory for a compressed level";
				return false;
			}
			if( !R_CompressR11G11B10_BC6Fast_Job( padSrc, img.data, padSize, padSize, scratch, hq ) )
			{
				*error = "the BC6H encoder refused a level's size";
				return false;
			}

			scaledWidth = Max( 1, scaledWidth >> 1 );
		}
	}
	return true;
#else
	( void )hq;
	*error = "no BC6H encoder in this build";
	return false;
#endif
}
// ---- END TRACK J ----

/*
========================
idBinaryImage::CompressLevelsFromRGBA8
========================
*/
bool idBinaryImage::CompressLevelsFromRGBA8( const idBinaryImage& rgbaSrc, textureFormat_t dstFormat, textureColor_t dstColorFormat, bool useAlpha, bool useMipFilter )
{
#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)
	( void )rgbaSrc;
	( void )dstFormat;
	( void )dstColorFormat;
	( void )useAlpha;
	( void )useMipFilter;
	return false;
#else
	const bimageFile_t& srcHeader = rgbaSrc.GetFileHeader();
	if( &rgbaSrc == this || srcHeader.format != FMT_RGBA8 || rgbaSrc.NumImages() < 1 || ( dstFormat != FMT_BC7 && dstFormat != FMT_BC7_SRGB ) )
	{
		return false;
	}
	for( int i = 0; i < rgbaSrc.NumImages(); i++ )
	{
		const bimageImage_t& src = rgbaSrc.GetImageHeader( i );
		if( src.width < 1 || src.height < 1 || rgbaSrc.GetImageData( i ) == NULL || src.dataSize < src.width * src.height * 4 )
		{
			return false;
		}
	}

	imgName = rgbaSrc.imgName;
	fileData.sourceFileTime = srcHeader.sourceFileTime;
	fileData.headerMagic = BImageMagicForFormat( true );
	fileData.textureType = srcHeader.textureType;
	fileData.format = dstFormat;
	fileData.colorFormat = dstColorFormat;
	fileData.width = srcHeader.width;
	fileData.height = srcHeader.height;
	fileData.numLevels = srcHeader.numLevels;

	const bool hq = image_highQualityCompression.GetBool();
	const int numImages = rgbaSrc.NumImages();
	images.SetNum( numImages );

	idDxtEncoder dxt;
	for( int i = 0; i < numImages; i++ )
	{
		const bimageImage_t& src = rgbaSrc.GetImageHeader( i );
		idBinaryImageData& dst = images[i];

		common->LoadPacifierBinarizeMiplevel( i + 1, numImages );

		int imgWidth = src.width;
		int imgHeight = src.height;
		if( useMipFilter && src.level > 0 )
		{
			imgWidth = Max( src.width, Max( 1, ( ( srcHeader.width + 3 ) & ~3 ) >> src.level ) );
			imgHeight = Max( src.height, Max( 1, ( ( srcHeader.height + 3 ) & ~3 ) >> src.level ) );
		}
		const int dxtWidth = ( imgWidth + 3 ) & ~3;
		const int dxtHeight = ( imgHeight + 3 ) & ~3;

		const byte* srcData = rgbaSrc.GetImageData( i );
		byte* padBuf = NULL;
		const byte* dxtPic = srcData;
		if( dxtWidth != src.width || dxtHeight != src.height )
		{
			padBuf = ( byte* )Mem_Alloc( dxtWidth * 4 * dxtHeight, TAG_IMAGE );
			R_PadRGBA8EdgeReplicate( srcData, src.width, src.height, padBuf, dxtWidth, dxtHeight );
			dxtPic = padBuf;
		}

		dst.level = src.level;
		dst.destZ = src.destZ;
		dst.width = imgWidth;
		dst.height = imgHeight;
		dst.Alloc( dxtWidth * dxtHeight );

		if( hq )
		{
			common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC7HQ", srcHeader.width, srcHeader.height ) );
			if( useAlpha )
			{
				dxt.CompressImageRGBA_BC7HQ( dxtPic, dst.data, dxtWidth, dxtHeight );
			}
			else
			{
				dxt.CompressImageRGB_BC7HQ( dxtPic, dst.data, dxtWidth, dxtHeight );
			}
		}
		else
		{
			common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC7Fast", srcHeader.width, srcHeader.height ) );
			if( useAlpha )
			{
				dxt.CompressImageRGBA_BC7Fast( dxtPic, dst.data, dxtWidth, dxtHeight );
			}
			else
			{
				dxt.CompressImageRGB_BC7Fast( dxtPic, dst.data, dxtWidth, dxtHeight );
			}
		}

		if( padBuf != NULL )
		{
			Mem_Free( padBuf );
		}
	}

	return true;
#endif
}

/*
========================
idBinaryImage::WriteGeneratedFile
========================
*/
ID_TIME_T idBinaryImage::WriteGeneratedFile( ID_TIME_T sourceFileTime )
{
	idStr binaryFileName;
	MakeGeneratedFileName( binaryFileName );
	if( cvarSystem->GetCVarInteger( "fs_resourceLoadPriority" ) == 1 &&
		FS_LayerPackHoldsFile( binaryFileName, fileSystem->GetWriteLayer() ) )
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}

	idAtomicFileStage stage;
	if( !stage.BeginRelative( binaryFileName, "fs_basepath", false ) )
	{
		idLib::Warning( "idBinaryImage: Could not open file '%s'", binaryFileName.c_str() );
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	idFile* file = stage.GetFile();
	//idLib::Printf( "Writing %s: %ix%i\n", binaryFileName.c_str(), fileData.width, fileData.height );

	fileData.headerMagic = BImageMagicForFormat( fileData.format == FMT_BC7 || fileData.format == FMT_BC7_SRGB );
	fileData.sourceFileTime = sourceFileTime;

	bool writeOk =
		file->WriteBig( fileData.sourceFileTime ) == sizeof( fileData.sourceFileTime ) &&
		file->WriteBig( fileData.headerMagic ) == sizeof( fileData.headerMagic ) &&
		file->WriteBig( fileData.textureType ) == sizeof( fileData.textureType ) &&
		file->WriteBig( fileData.format ) == sizeof( fileData.format ) &&
		file->WriteBig( fileData.colorFormat ) == sizeof( fileData.colorFormat ) &&
		file->WriteBig( fileData.width ) == sizeof( fileData.width ) &&
		file->WriteBig( fileData.height ) == sizeof( fileData.height ) &&
		file->WriteBig( fileData.numLevels ) == sizeof( fileData.numLevels );

	for( int i = 0; writeOk && i < images.Num(); i++ )
	{
		idBinaryImageData& img = images[ i ];
		if( img.dataSize < 0 || ( img.dataSize > 0 && img.data == NULL ) )
		{
			writeOk = false;
			break;
		}
		writeOk =
			file->WriteBig( img.level ) == sizeof( img.level ) &&
			file->WriteBig( img.destZ ) == sizeof( img.destZ ) &&
			file->WriteBig( img.width ) == sizeof( img.width ) &&
			file->WriteBig( img.height ) == sizeof( img.height ) &&
			file->WriteBig( img.dataSize ) == sizeof( img.dataSize ) &&
			( img.dataSize == 0 || file->Write( img.data, img.dataSize ) == img.dataSize );
	}

	const idStr finalOSPath = stage.GetFinalOSPath();
	if( !writeOk || !stage.Commit() )
	{
		stage.Abort();
		idLib::Warning( "idBinaryImage: Failed writing file '%s'", binaryFileName.c_str() );
		return FILE_NOT_FOUND_TIMESTAMP;
	}

	fsStat64_t st;
	if( FS_Stat64( finalOSPath.c_str(), st ) )
	{
		return st.mtime;
	}
	return FILE_NOT_FOUND_TIMESTAMP;
}

// ---- VB ( light image banding, 2026-12-02 ) ----
/*
==========================
R_DebandBlur121

dst = src under a 1-2-1 blur along x, then along y, the edge texel repeated. scratch holds the x pass.
==========================
*/
static void R_DebandBlur121( const float* src, float* dst, float* scratch, const int width, const int height )
{
	for( int y = 0; y < height; y++ )
	{
		const float* s = &src[ y * width ];
		float* d = &scratch[ y * width ];
		d[ 0 ] = ( 3.0f * s[ 0 ] + s[ 1 ] ) * 0.25f;
		for( int x = 1; x < width - 1; x++ )
		{
			d[ x ] = ( s[ x - 1 ] + 2.0f * s[ x ] + s[ x + 1 ] ) * 0.25f;
		}
		d[ width - 1 ] = ( s[ width - 2 ] + 3.0f * s[ width - 1 ] ) * 0.25f;
	}
	for( int y = 0; y < height; y++ )
	{
		const float* s0 = &scratch[ Max( y - 1, 0 ) * width ];
		const float* s1 = &scratch[ y * width ];
		const float* s2 = &scratch[ Min( y + 1, height - 1 ) * width ];
		float* d = &dst[ y * width ];
		for( int x = 0; x < width; x++ )
		{
			d[ x ] = ( s0[ x ] + 2.0f * s1[ x ] + s2[ x ] ) * 0.25f;
		}
	}
}

/*
==========================
R_DebandSmooth

cur, smoothed in place inside lo..hi per texel: 8 times the pass 2 B - B B of the 1-2-1 blur B, then the clamp.
once, twice and scratch are work space of the same size.
==========================
*/
static void R_DebandSmooth( float* cur, const float* lo, const float* hi, float* once, float* twice, float* scratch, const int width, const int height )
{
	const int DEBAND_PASSES = 8;						// squarelight1 is as smooth after 8 as after 64
	const int count = width * height;
	for( int pass = 0; pass < DEBAND_PASSES; pass++ )
	{
		R_DebandBlur121( cur, once, scratch, width, height );
		R_DebandBlur121( once, twice, scratch, width, height );
		for( int i = 0; i < count; i++ )
		{
			const float v = 2.0f * once[ i ] - twice[ i ];
			cur[ i ] = Min( Max( v, lo[ i ] ), hi[ i ] );
		}
	}
}

/*
==========================
R_DebandRGB565Level

One level of a light image, just widened from RGB565 to RGBA8. Its red and blue hold 32 values and its green 64, so
a slow gradient is a staircase: 2 to 4 texels of one value, then a step of 8 ( 4 in green ) of 255. Magnified over a
light's volume and filtered bilinearly, every step is a faint band of light on a smooth surface ( lights/squarelight1,
the default lights' image: 128 x 128 over a light 400 units wide is 3 units a texel ).

The stored code says only that the source lay within half a step of it. This picks, inside that half step, a smooth
value: a smoothing pass, then a clamp back into the texel's own half step, a fixed number of times. The pass is
2 B - B B of the 1-2-1 blur B, which leaves a curved profile where it is. B alone flattens a hump, and under the clamp
that lowered squarelight1's mean by 0.6 of 255; this pass moves it by 0.08, all of it at the black border.
No texel leaves the range its code stands for ( at most 4 of 255 in red and blue, 2 in green ), an edge of a pattern
stays where it is, and the lowest and the highest code stay exactly 0 and 255.
==========================
*/
static void R_DebandRGB565Level( byte* rgba, const int width, const int height )
{
	if( width < 4 || height < 4 )
	{
		return;
	}
	const int count = width * height;
	idTempArray<float> lo( count );
	idTempArray<float> hi( count );
	idTempArray<float> cur( count );
	idTempArray<float> once( count );
	idTempArray<float> twice( count );
	idTempArray<float> scratch( count );

	for( int c = 0; c < 3; c++ )
	{
		const int shift = ( c == 1 ) ? 2 : 3;				// the code is the value's top 6 or 5 bits
		const int maxCode = ( c == 1 ) ? 63 : 31;
		const float half = ( c == 1 ) ? 2.0f : 4.0f;		// whole 8-bit values inside half a step ( 2.02 and 4.11 )
		bool flat = true;
		for( int i = 0; i < count; i++ )
		{
			const int v = rgba[ i * 4 + c ];
			const int code = v >> shift;
			if( code == 0 || code == maxCode )
			{
				lo[ i ] = hi[ i ] = ( float )v;
			}
			else
			{
				lo[ i ] = ( float )v - half;
				hi[ i ] = ( float )v + half;
			}
			cur[ i ] = ( float )v;
			flat &= ( v == rgba[ c ] );
		}
		if( flat )
		{
			continue;
		}
		R_DebandSmooth( cur.Ptr(), lo.Ptr(), hi.Ptr(), once.Ptr(), twice.Ptr(), scratch.Ptr(), width, height );
		for( int i = 0; i < count; i++ )
		{
			rgba[ i * 4 + c ] = ( byte )( int )( cur[ i ] + 0.5f );
		}
	}
}

/*
==========================
R_IntensityLightImageName

True for makeintensity( lights/... ), as the image's name or as its generated file's name
( generated/images/makeintensity/lights/squarelight1a#__0200.bimage ): the falloff images of the light materials.
makeintensity writes its red into green, blue and alpha, so such an image holds one ramp four times.
Image_load.cpp asks it too, to take the RGBA8 the loader hands back where it expects DXT5.
==========================
*/
bool R_IntensityLightImageName( const char* name )
{
	if( !image_lightDeband.GetBool() )
	{
		return false;
	}
	idStr n = name;
	n.ToLower();
	n.BackSlashesToSlashes();
	const int at = n.Find( "makeintensity" );
	if( at < 0 )
	{
		return false;
	}
	// the outermost program only: before it nothing, or the generated folder
	for( int i = 0; i < at; i++ )
	{
		if( n[ i ] != ' ' && n[ i ] != '\t' )
		{
			if( at != 17 || idStr::Cmpn( n.c_str(), "generated/images/", 17 ) != 0 )
			{
				return false;
			}
			break;
		}
	}
	const char* rest = n.c_str() + at + 13;
	while( *rest == '(' || *rest == '/' || *rest == ' ' || *rest == '\t' )
	{
		rest++;
	}
	return idStr::Cmpn( rest, "lights/", 7 ) == 0;
}

/*
==========================
R_DebandIntensityDXT5Level

One DXT5 level of a makeintensity light image to RGBA8, red = green = blue = alpha = the smoothed ramp.

The shaders read the colour. DXT5 colour is two RGB565 ends and 4 values a block: squarelight1a's ramp of about 10 a
texel reads 32 45 55 66 | 77 89 98 108, uneven at every block edge, 8 world units a texel, and red and blue differ
from green by up to 4 ( a tint ). DXT5 alpha holds the same ramp again, with two 8-bit ends and 8 values a block.
Neither is reliably the nearer one to the source: on squarelight1a the colour is the smoother, on xfalloff the alpha.
The source lay inside half a step of both, so each texel may move where the two ranges meet: inside half a colour
step of today's green and inside half an alpha step of its alpha, each at most 4 of 255, so that an edge of a pattern
stays where it is. Where the two do not meet, today's green decides. A texel whose colour is 0 or 255 today keeps
exactly that. Inside those ranges the ramp is smoothed as an RGB565 level is.

False, and out not to be used, if a texel is not grey ( not one ramp four times ).
==========================
*/
static bool R_DebandIntensityDXT5Level( const byte* dxt, const int width, const int height, byte* out )
{
	const int count = width * height;
	idDxtDecoder decoder;
	decoder.DecompressImageDXT5( dxt, out, width, height );

	idTempArray<float> lo( count );
	idTempArray<float> hi( count );
	idTempArray<float> cur( count );
	idTempArray<float> once( count );
	idTempArray<float> twice( count );
	idTempArray<float> scratch( count );

	const byte* block = dxt;
	for( int by = 0; by < height; by += 4 )
	{
		for( int bx = 0; bx < width; bx += 4, block += 16 )
		{
			// alpha: 8 values between the two ends, or 6 and 0 and 255
			const int a0 = block[ 0 ];
			const int a1 = block[ 1 ];
			const float halfAlpha = ( a0 > a1 ) ? ( a0 - a1 ) / 14.0f : ( a1 - a0 ) / 10.0f;
			const float tolAlpha = Min( halfAlpha + 0.5f, 4.0f );
			// colour: 4 values between two RGB565 ends; green, the finest, measures the step
			const int g0 = ( ( block[ 8 ] | ( block[ 9 ] << 8 ) ) >> 5 ) & 63;
			const int g1 = ( ( block[ 10 ] | ( block[ 11 ] << 8 ) ) >> 5 ) & 63;
			const float tolColor = Min( idMath::Fabs( ( float )( g0 - g1 ) ) * ( 255.0f / 63.0f / 6.0f ) + 2.0f, 4.0f );	// + 2: an end's own 6 bits
			for( int y = 0; y < 4; y++ )
			{
				for( int x = 0; x < 4; x++ )
				{
					const int i = ( by + y ) * width + bx + x;
					const byte* p = &out[ i * 4 ];
					const int cMin = Min3( p[ 0 ], p[ 1 ], p[ 2 ] );
					const int cMax = Max3( p[ 0 ], p[ 1 ], p[ 2 ] );
					if( cMax == 0 || cMin == 255 )
					{
						lo[ i ] = hi[ i ] = cur[ i ] = ( float )cMin;
						continue;
					}
					if( cMax - cMin > 12 )
					{
						return false;
					}
					const float green = ( float )p[ 1 ];
					float l = Max( green - tolColor, ( float )p[ 3 ] - tolAlpha );
					float h = Min( green + tolColor, ( float )p[ 3 ] + tolAlpha );
					if( l > h )
					{
						l = green - tolColor;
						h = green + tolColor;
					}
					lo[ i ] = Max( l, 0.0f );
					hi[ i ] = Min( h, 255.0f );
					cur[ i ] = Min( Max( green, lo[ i ] ), hi[ i ] );
				}
			}
		}
	}
	R_DebandSmooth( cur.Ptr(), lo.Ptr(), hi.Ptr(), once.Ptr(), twice.Ptr(), scratch.Ptr(), width, height );
	for( int i = 0; i < count; i++ )
	{
		out[ i * 4 + 0 ] = out[ i * 4 + 1 ] = out[ i * 4 + 2 ] = out[ i * 4 + 3 ] = ( byte )( int )( cur[ i ] + 0.5f );
	}
	return true;
}
// ---- END VB ----

/*
==========================
idBinaryImage::LoadFromGeneratedFile

Load the preprocessed image from the generated folder.
==========================
*/
ID_TIME_T idBinaryImage::LoadFromGeneratedFile( ID_TIME_T sourceFileTime )
{
	idStr binaryFileName;
	MakeGeneratedFileName( binaryFileName );
	idFileLocal bFile = fileSystem->OpenFileRead( binaryFileName );
	if( bFile == NULL )
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	if( LoadFromGeneratedFile( bFile, sourceFileTime ) )
	{
		return bFile->Timestamp();
	}
	return FILE_NOT_FOUND_TIMESTAMP;
}

/*
==========================
idBinaryImage::LoadFromGeneratedFile

Load the preprocessed image from the generated folder.
==========================
*/
bool idBinaryImage::LoadFromGeneratedFile( idFile* bFile, ID_TIME_T sourceTimeStamp )
{
	if( bFile == NULL )
	{
		return false;
	}
	if( bFile->Read( &fileData, sizeof( fileData ) ) != ( int )sizeof( fileData ) )
	{
		return false;
	}
	idSwapClass<bimageFile_t> swap;
	swap.Big( fileData.sourceFileTime );
	swap.Big( fileData.headerMagic );
	swap.Big( fileData.textureType );
	swap.Big( fileData.format );
	swap.Big( fileData.colorFormat );
	swap.Big( fileData.width );
	swap.Big( fileData.height );
	swap.Big( fileData.numLevels );

	const unsigned int hdrMagic = ( unsigned int )fileData.headerMagic;
	if( hdrMagic != BIMAGE_MAGIC_BFG && hdrMagic != BIMAGE_MAGIC && hdrMagic != BIMAGE_MAGIC_BC7 )
	{
		return false;
	}

	// RB: source might be from .resources, so we ignore the time stamp and assume a release build
	if( !fileSystem->InProductionMode() && ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 ) && ( sourceTimeStamp != fileData.sourceFileTime ) )
	{
		return false;
	}
	// RB end

	static constexpr int BIMAGE_MAX_DIM = 32768;
	static constexpr int BIMAGE_MAX_LEVELS = 16;
	static constexpr int BIMAGE_MAX_DISK_BYTES = 256 * 1024 * 1024;
	static constexpr int64 BIMAGE_MAX_ALLOC_BYTES = 512LL * 1024LL * 1024LL;

	if( ( fileData.textureType != DTT_2D && fileData.textureType != DTT_CUBIC ) ||
		fileData.format <= FMT_NONE || fileData.format > FMT_BC7_SRGB ||
		BitsForFormat( ( textureFormat_t )fileData.format ) <= 0 ||
		fileData.colorFormat < CFM_DEFAULT || fileData.colorFormat > CFM_NORMAL_DXT5_NV ||
		fileData.width <= 0 || fileData.width > BIMAGE_MAX_DIM ||
		fileData.height <= 0 || fileData.height > BIMAGE_MAX_DIM ||
		fileData.numLevels <= 0 || fileData.numLevels > BIMAGE_MAX_LEVELS )
	{
		images.Clear();
		return false;
	}

	int numImages = fileData.numLevels;
	if( fileData.textureType == DTT_CUBIC )
	{
		numImages *= 6;
	}

	if( !CacheFile_Fits( bFile, numImages, ( int64 )sizeof( bimageImage_t ) + 1, BIMAGE_MAX_LEVELS * 6 ) )
	{
		images.Clear();
		return false;
	}

	images.SetNum( numImages );

	int finalFormat = fileData.format;

	for( int i = 0; i < numImages; i++ )
	{
		idBinaryImageData& img = images[ i ];
		if( bFile->Read( &img, sizeof( bimageImage_t ) ) != ( int )sizeof( bimageImage_t ) )
		{
			images.Clear();
			return false;
		}
		idSwapClass<bimageImage_t> swap;
		swap.Big( img.level );
		swap.Big( img.destZ );
		swap.Big( img.width );
		swap.Big( img.height );
		swap.Big( img.dataSize );

		if( img.level < 0 || img.level >= fileData.numLevels ||
			img.destZ < 0 || ( img.destZ != 0 && fileData.textureType != DTT_CUBIC ) ||
			( fileData.textureType == DTT_CUBIC && img.destZ >= 6 ) ||
			img.width <= 0 || img.width > BIMAGE_MAX_DIM ||
			img.height <= 0 || img.height > BIMAGE_MAX_DIM ||
			img.dataSize <= 0 || img.dataSize > BIMAGE_MAX_DISK_BYTES ||
			( int64 )img.dataSize > CacheFile_BytesLeft( bFile ) )
		{
			images.Clear();
			return false;
		}

		// DXT images need to be padded to 4x4 block sizes, but the original image
		// sizes are still retained, so the stored data size may be larger than
		// just the multiplication of dimensions
		const int64 minRawBytes = ( ( int64 )img.width * ( int64 )img.height * ( int64 )BitsForFormat( ( textureFormat_t )fileData.format ) ) / 8;
		if( ( int64 )img.dataSize < minRawBytes )
		{
			images.Clear();
			return false;
		}

#if ( defined( __APPLE__ ) && defined( USE_VULKAN ) ) || defined( USE_NVRHI )
		int imgfile_dataSize = img.dataSize;

		// SRS - Allocate 2x memory to prepare for in-place conversion from FMT_RGB565 to FMT_RGBA8
		if( ( textureFormat_t )fileData.format == FMT_RGB565 )
		{
			const int mipWidth = Max( img.width, Max( 1, fileData.width >> img.level ) );
			const int mipHeight = Max( img.height, Max( 1, fileData.height >> img.level ) );
			const int rowPitch = GetRowPitch( FMT_RGB565, mipWidth );
			const int64 minDiskBytes = ( int64 )rowPitch * ( int64 )mipHeight;
			if( rowPitch <= 0 || mipHeight <= 0 || ( imgfile_dataSize & 1 ) != 0 ||
				( int64 )imgfile_dataSize < minDiskBytes || imgfile_dataSize > ( BIMAGE_MAX_DISK_BYTES / 2 ) )
			{
				images.Clear();
				return false;
			}
			img.Alloc( imgfile_dataSize * 2 );
		}
		// SRS - For compressed formats, match allocation to what NVRHI expects for the texture's mip variants
		else if( ( textureFormat_t )fileData.format == FMT_DXT1 || ( textureFormat_t )fileData.format == FMT_DXT5 || ( textureFormat_t )fileData.format == FMT_BC6H || ( textureFormat_t )fileData.format == FMT_BC7 || ( textureFormat_t )fileData.format == FMT_BC7_SRGB )
		{
			const int rowPitch = GetRowPitch( ( textureFormat_t )fileData.format, img.width );
			// ---- MS ( M2 ) ----
			const int mipRows = ( Max( 1, Max( img.height, ( ( fileData.height + 3 ) & ~3 ) >> img.level ) ) + 3 ) / 4;
			// ---- END MS ----
			const int64 paddedBytes = ( int64 )rowPitch * ( int64 )mipRows;
			const int64 allocBytes = Max( ( int64 )imgfile_dataSize, paddedBytes );
			if( rowPitch <= 0 || mipRows <= 0 || allocBytes <= 0 || allocBytes > BIMAGE_MAX_ALLOC_BYTES )
			{
				images.Clear();
				return false;
			}
			img.Alloc( ( int )allocBytes );
		}
		else
		{
			const int mipWidth = Max( img.width, Max( 1, fileData.width >> img.level ) );
			const int mipHeight = Max( img.height, Max( 1, fileData.height >> img.level ) );
			const int rowPitch = GetRowPitch( ( textureFormat_t )fileData.format, mipWidth );
			const int64 minDiskBytes = ( int64 )rowPitch * ( int64 )mipHeight;
			if( rowPitch <= 0 || mipHeight <= 0 || ( int64 )imgfile_dataSize < minDiskBytes )
			{
				images.Clear();
				return false;
			}
			img.Alloc( imgfile_dataSize );
		}

		if( img.data == NULL )
		{
			images.Clear();
			return false;
		}

		// SRS - Read image data using actual on-disk data size
		if( bFile->Read( img.data, imgfile_dataSize ) != imgfile_dataSize )
		{
			images.Clear();
			return false;
		}
		if( img.dataSize > imgfile_dataSize && ( textureFormat_t )fileData.format != FMT_RGB565 )
		{
			memset( img.data + imgfile_dataSize, 0, ( size_t )( img.dataSize - imgfile_dataSize ) );
		}

		// SRS - Convert FMT_RGB565 16-bits to FMT_RGBA8 32-bits in place using pre-allocated space
		if( ( textureFormat_t )fileData.format == FMT_RGB565 )
		{
			//SRS - Make sure we have an integer number of RGBA8 storage slots
			assert( img.dataSize % 4 == 0 );
			for( int pixelIndex = img.dataSize / 2 - 2; pixelIndex >= 0; pixelIndex -= 2 )
			{
#if 1
				// SRS - Option 1: Scale and shift algorithm
				uint16 pixelValue_rgb565 = img.data[pixelIndex + 0] << 8 | img.data[pixelIndex + 1];
				img.data[pixelIndex * 2 + 0] = ( ( ( pixelValue_rgb565 ) >> 11 ) * 527 + 23 ) >> 6;
				img.data[pixelIndex * 2 + 1] = ( ( ( pixelValue_rgb565 & 0x07E0 ) >>  5 ) * 259 + 33 ) >> 6;
				img.data[pixelIndex * 2 + 2] = ( ( ( pixelValue_rgb565 & 0x001F ) ) * 527 + 23 ) >> 6;
#else
				// SRS - Option 2: Shift and combine algorithm - is this faster?
				uint8 pixelValue_rgb565_hi = img.data[pixelIndex + 0];
				uint8 pixelValue_rgb565_lo = img.data[pixelIndex + 1];
				img.data[pixelIndex * 2 + 0] = ( pixelValue_rgb565_hi & 0xF8 ) | ( pixelValue_rgb565_hi          >> 5 );
				img.data[pixelIndex * 2 + 1] = ( pixelValue_rgb565_hi        << 5 ) | ( ( pixelValue_rgb565_lo & 0xE0 ) >> 3 ) | ( ( pixelValue_rgb565_hi & 0x07 ) >> 1 );
				img.data[pixelIndex * 2 + 2] = ( pixelValue_rgb565_lo        << 3 ) | ( ( pixelValue_rgb565_lo & 0x1F ) >> 2 );
#endif
				img.data[pixelIndex * 2 + 3] = 0xFF;
			}
			// ---- VB ( light image banding ) ----
			if( image_lightDeband.GetBool() && ( int64 )img.dataSize >= ( int64 )img.width * ( int64 )img.height * 4 )
			{
				R_DebandRGB565Level( img.data, img.width, img.height );
			}
			// ---- END VB ----

			finalFormat = FMT_RGBA8;
		}
#else
		img.Alloc( img.dataSize );
		if( img.data == NULL )
		{
			images.Clear();
			return false;
		}

		if( bFile->Read( img.data, img.dataSize ) != img.dataSize )
		{
			images.Clear();
			return false;
		}
#endif
	}

#if ( defined( __APPLE__ ) && defined( USE_VULKAN ) ) || defined( USE_NVRHI )
	// ---- VB ( light image banding ) ----
	// a makeintensity light image ( a falloff ramp ) stored as DXT5: every level rebuilt from its alpha as RGBA8, or,
	// if one level is not grey or not whole 4 x 4 blocks, none
	if( finalFormat == FMT_DXT5 && fileData.textureType == DTT_2D && fileData.colorFormat == CFM_DEFAULT && R_IntensityLightImageName( GetName() ) )
	{
		idList<byte*> rebuilt;
		bool ok = true;
		for( int i = 0; i < numImages && ok; i++ )
		{
			const idBinaryImageData& img = images[ i ];
			ok = ( img.width >= 4 && img.height >= 4 && ( img.width & 3 ) == 0 && ( img.height & 3 ) == 0 && img.dataSize >= img.width * img.height );
			if( ok )
			{
				byte* out = ( byte* )Mem_Alloc( img.width * img.height * 4, TAG_CRAP );
				rebuilt.Append( out );
				ok = R_DebandIntensityDXT5Level( img.data, img.width, img.height, out );
			}
		}
		if( ok )
		{
			for( int i = 0; i < numImages; i++ )
			{
				idBinaryImageData& img = images[ i ];
				const int size = img.width * img.height * 4;
				img.Alloc( size );
				memcpy( img.data, rebuilt[ i ], size );
			}
			finalFormat = FMT_RGBA8;
		}
		for( int i = 0; i < rebuilt.Num(); i++ )
		{
			Mem_Free( rebuilt[ i ] );
		}
	}
	// ---- END VB ----
#endif

	fileData.format = finalFormat;

	return true;
}

/*
==========================
idBinaryImage::MakeGeneratedFileName
==========================
*/
void idBinaryImage::MakeGeneratedFileName( idStr& gfn )
{
	GetGeneratedFileName( gfn, GetName() );
}
/*
==========================
idBinaryImage::GetGeneratedFileName
==========================
*/
void idBinaryImage::GetGeneratedFileName( idStr& gfn, const char* name )
{
	gfn.Format( "generated/images/%s.bimage", name );
	gfn.Replace( "(", "/" );
	gfn.Replace( ",", "/" );
	gfn.Replace( ")", "" );
	gfn.Replace( " ", "" );
}


