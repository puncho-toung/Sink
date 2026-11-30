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

#include "../libs/mesa/format_r11g11b10f.h"

// ---- MS ( M-rgba ) ----
extern idCVar image_highQualityCompression;

/*
========================
idBinaryImage::Load2DFromMemory_M1
========================
*/
void idBinaryImage::Load2DFromMemory_M1( int width, int height, const byte* pic_const, int numLevels, textureFormat_t& textureFormat, textureColor_t& colorFormat, bool gammaMips, textureUsage_t usage, textureRepeat_t repeat, byte coverageThreshold )
{
	fileData.textureType = DTT_2D;
	fileData.format = textureFormat;
	fileData.colorFormat = colorFormat;
	fileData.width = width;
	fileData.height = height;
	fileData.numLevels = numLevels;

	common->LoadPacifierBinarizeInfo( va( "(%d x %d)", width, height ) );

	const byte* curPic = pic_const;
	bool curOwned = false;
	int scaledWidth = width;
	int scaledHeight = height;
	const bool hq = image_highQualityCompression.GetBool();
	const bool needConvert = ( colorFormat == CFM_YCOCG_DXT5 )
							 || ( colorFormat == CFM_NORMAL_DXT5 && !hq )
							 || ( colorFormat == CFM_GREEN_ALPHA );

	images.SetNum( numLevels );
	for( int level = 0; level < images.Num(); level++ )
	{
		idBinaryImageData& img = images[ level ];
		common->LoadPacifierBinarizeMiplevel( level + 1, numLevels );

		byte* levelBuf = NULL;
		const byte* levelPic = curPic;
		if( needConvert )
		{
			levelBuf = ( byte* )Mem_Alloc( scaledWidth * scaledHeight * 4, TAG_TEMP );
			memcpy( levelBuf, curPic, scaledWidth * scaledHeight * 4 );
			if( colorFormat == CFM_YCOCG_DXT5 )
			{
				idColorSpace::ConvertRGBToCoCg_Y( levelBuf, levelBuf, scaledWidth, scaledHeight );
			}
			else if( colorFormat == CFM_NORMAL_DXT5 )
			{
				for( int i = 0; i < scaledWidth * scaledHeight; i++ )
				{
					levelBuf[i * 4 + 3] = levelBuf[i * 4 + 0];
					levelBuf[i * 4 + 0] = 0;
					levelBuf[i * 4 + 2] = 0;
				}
			}
			else if( colorFormat == CFM_GREEN_ALPHA )
			{
				for( int i = 0; i < scaledWidth * scaledHeight; i++ )
				{
					levelBuf[i * 4 + 1] = levelBuf[i * 4 + 3];
					levelBuf[i * 4 + 0] = 0;
					levelBuf[i * 4 + 2] = 0;
					levelBuf[i * 4 + 3] = 0;
				}
			}
			levelPic = levelBuf;
		}

		// ---- MS ( M2 ) ----
		const byte* dxtPic = levelPic;
		int dxtWidth = 0;
		int dxtHeight = 0;
		if( textureFormat == FMT_DXT5 || textureFormat == FMT_DXT1 || textureFormat == FMT_BC6H || textureFormat == FMT_BC7 )
		{
			if( ( scaledWidth & 3 ) || ( scaledHeight & 3 ) )
			{
				dxtWidth = ( scaledWidth + 3 ) & ~3;
				dxtHeight = ( scaledHeight + 3 ) & ~3;
				byte* padBuf = ( byte* )Mem_Alloc( dxtWidth * 4 * dxtHeight, TAG_IMAGE );
				for( int y = 0; y < dxtHeight; y++ )
				{
					const int sy = ( y < scaledHeight ) ? y : ( scaledHeight - 1 );
					const byte* srcRow = levelPic + sy * scaledWidth * 4;
					byte* dstRow = padBuf + y * dxtWidth * 4;
					memcpy( dstRow, srcRow, scaledWidth * 4 );
					const byte* edgePx = srcRow + ( scaledWidth - 1 ) * 4;
					for( int x = scaledWidth; x < dxtWidth; x++ )
					{
						dstRow[x * 4 + 0] = edgePx[0];
						dstRow[x * 4 + 1] = edgePx[1];
						dstRow[x * 4 + 2] = edgePx[2];
						dstRow[x * 4 + 3] = edgePx[3];
					}
				}
				dxtPic = padBuf;
			}
			else
			{
				dxtWidth = scaledWidth;
				dxtHeight = scaledHeight;
			}
		}
		// ---- END MS ----

		img.level = level;
		img.destZ = 0;
		img.width = scaledWidth;
		img.height = scaledHeight;

		if( textureFormat == FMT_DXT1 )
		{
			idDxtEncoder dxt;
			img.Alloc( dxtWidth * dxtHeight / 2 );
			if( hq )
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
				if( hq )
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
				if( hq )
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
				if( hq )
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
			fileData.format = textureFormat = FMT_R11G11B10F;
			img.Alloc( scaledWidth * scaledHeight * 4 );
			memcpy( img.data, levelPic, img.dataSize );
#else
			img.Alloc( dxtWidth * dxtHeight );
			idDxtEncoder dxt;
			if( hq )
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC6HQ", width, height ) );
				dxt.CompressImageR11G11B10_BC6HQ( dxtPic, img.data, dxtWidth, dxtHeight );
			}
			else
			{
				common->LoadPacifierBinarizeInfo( va( "(%d x %d) - BC6Fast", width, height ) );
				dxt.CompressImageR11G11B10_BC6Fast( dxtPic, img.data, dxtWidth, dxtHeight );
			}
#endif
		}
		else if( textureFormat == FMT_LUM8 || textureFormat == FMT_INT8 )
		{
			img.Alloc( scaledWidth * scaledHeight );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[i] = levelPic[i * 4];
			}
		}
		else if( textureFormat == FMT_ALPHA )
		{
			img.Alloc( scaledWidth * scaledHeight );
			for( int i = 0; i < img.dataSize; i++ )
			{
				img.data[i] = levelPic[i * 4 + 3];
			}
		}
		else if( textureFormat == FMT_L8A8 )
		{
			img.Alloc( scaledWidth * scaledHeight * 2 );
			for( int i = 0; i < img.dataSize / 2; i++ )
			{
				img.data[i * 2 + 0] = levelPic[i * 4 + 0];
				img.data[i * 2 + 1] = levelPic[i * 4 + 3];
			}
		}
		else if( textureFormat == FMT_RGB565 )
		{
			img.Alloc( scaledWidth * scaledHeight * 2 );
			for( int i = 0; i < img.dataSize / 2; i++ )
			{
				unsigned short color = ( ( levelPic[i * 4 + 0] >> 3 ) << 11 ) | ( ( levelPic[i * 4 + 1] >> 2 ) << 5 ) | ( levelPic[i * 4 + 2] >> 3 );
				img.data[i * 2 + 0] = ( color >> 8 ) & 0xFF;
				img.data[i * 2 + 1] = color & 0xFF;
			}
		}
		else if( textureFormat == FMT_RG16F || textureFormat == FMT_R11G11B10F )
		{
			img.Alloc( scaledWidth * scaledHeight * 4 );
			memcpy( img.data, levelPic, img.dataSize );
		}
		else
		{
			fileData.format = textureFormat = FMT_RGBA8;
			img.Alloc( scaledWidth * scaledHeight * 4 );
			memcpy( img.data, levelPic, img.dataSize );
		}

		if( dxtPic != levelPic )
		{
			Mem_Free( ( void* )dxtPic );
		}
		if( levelBuf != NULL )
		{
			Mem_Free( levelBuf );
		}

		if( level + 1 < images.Num() )
		{
			// ---- MS ( M1 ) ----
			byte* shrunk = NULL;
			if( textureFormat == FMT_R11G11B10F || textureFormat == FMT_BC6H )
			{
				shrunk = R_MipMapR11G11B10F( curPic, scaledWidth, scaledHeight );
			}
			else if( usage == TD_SPECULAR_PBR_RMAO || usage == TD_SPECULAR_PBR_RMAOD )
			{
				shrunk = R_MipMapRMAO_M1( curPic, scaledWidth, scaledHeight );
			}
			else if( gammaMips )
			{
				shrunk = R_MipMapWithGamma_M1( curPic, scaledWidth, scaledHeight );
			}
			else
			{
				shrunk = R_MipMap_M1( curPic, scaledWidth, scaledHeight );
			}
			// ---- END MS ----
			if( curOwned )
			{
				Mem_Free( ( void* )curPic );
			}
			curPic = shrunk;
			curOwned = true;
			scaledWidth = Max( 1, scaledWidth >> 1 );
			scaledHeight = Max( 1, scaledHeight >> 1 );
		}
	}

	if( curOwned )
	{
		Mem_Free( ( void* )curPic );
	}
}
// ---- END MS ----
