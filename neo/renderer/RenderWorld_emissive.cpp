/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Robert Beckebans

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
#include "BinaryImage.h"
#include "DXT/DXTCodec.h"
#include "Model_local.h"
#include "VolumetricFog.h"

#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;
extern int c_materialFrees;
extern void RB_GetShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture, float matrix[16] );

// ================================================================================================
// WP-EMISSIVE-LIGHTS ( SFX-D13 ): Tier-1 Zero-Entity-Slot Shadow-Casting Emissive Proxy Lights
// ================================================================================================

namespace
{

ID_INLINE float R_EmissiveProxySrgbToLinear( float c )
{
	c = idMath::ClampFloat( 0.0f, 1.0f, c );
	return ( c <= 0.04045f ) ? ( c / 12.92f ) : idMath::Pow( ( c + 0.055f ) / 1.055f, 2.4f );
}

struct emissiveDecodedMip_t
{
	const idImage*			img;
	bool					convertSrgb;
	bool					valid;
	int						width;
	int						height;
	textureRepeat_t			repeat;
	idList<float, TAG_TEMP>	rgb;	// width * height * 3
};

static bool R_DecodeBinaryMipRGB( const byte* data, int dataSize, int w, int h,
								  textureFormat_t format, textureColor_t colorFormat,
								  bool convertSrgb, idList<float, TAG_TEMP>& outRgb )
{
	if( data == NULL || w <= 0 || h <= 0 )
	{
		return false;
	}
	const int numTexels = w * h;
	outRgb.SetNum( numTexels * 3 );

	if( colorFormat == CFM_GREEN_ALPHA )
	{
		for( int i = 0; i < numTexels * 3; i++ )
		{
			outRgb[i] = 1.0f;
		}
		return true;
	}

	switch( format )
	{
		case FMT_RGBA8:
		{
			if( dataSize < numTexels * 4 )
			{
				return false;
			}
			for( int i = 0; i < numTexels; i++ )
			{
				outRgb[i * 3 + 0] = data[i * 4 + 0] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 1] = data[i * 4 + 1] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 2] = data[i * 4 + 2] * ( 1.0f / 255.0f );
			}
			break;
		}
		case FMT_RGB565:
		{
			if( dataSize < numTexels * 2 )
			{
				return false;
			}
			for( int i = 0; i < numTexels; i++ )
			{
				const int v = ( data[i * 2 + 0] << 8 ) | data[i * 2 + 1];
				outRgb[i * 3 + 0] = ( ( v >> 11 ) & 31 ) * ( 1.0f / 31.0f );
				outRgb[i * 3 + 1] = ( ( v >> 5 ) & 63 ) * ( 1.0f / 63.0f );
				outRgb[i * 3 + 2] = ( v & 31 ) * ( 1.0f / 31.0f );
			}
			break;
		}
		case FMT_INT8:
		case FMT_LUM8:
		{
			if( dataSize < numTexels )
			{
				return false;
			}
			for( int i = 0; i < numTexels; i++ )
			{
				const float v = data[i] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 0] = v;
				outRgb[i * 3 + 1] = v;
				outRgb[i * 3 + 2] = v;
			}
			break;
		}
		case FMT_L8A8:
		{
			if( dataSize < numTexels * 2 )
			{
				return false;
			}
			for( int i = 0; i < numTexels; i++ )
			{
				const float v = data[i * 2] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 0] = v;
				outRgb[i * 3 + 1] = v;
				outRgb[i * 3 + 2] = v;
			}
			break;
		}
		case FMT_ALPHA:
		{
			for( int i = 0; i < numTexels * 3; i++ )
			{
				outRgb[i] = 1.0f;
			}
			return true;
		}
		case FMT_DXT1:
		case FMT_DXT5:
		{
			if( colorFormat != CFM_DEFAULT && colorFormat != CFM_YCOCG_DXT5 )
			{
				return false;
			}
			const int pitch = ( w + 3 ) & ~3;
			const int rows = ( h + 3 ) & ~3;
			const int blockBytes = ( format == FMT_DXT1 ) ? 8 : 16;
			const int needBytes = ( pitch / 4 ) * ( rows / 4 ) * blockBytes;
			if( dataSize < needBytes )
			{
				return false;
			}
			idTempArray<byte> rgba( ( size_t )pitch * ( size_t )rows * 4 );
			idDxtDecoder dxt;
			if( format == FMT_DXT1 )
			{
				dxt.DecompressImageDXT1( data, rgba.Ptr(), pitch, rows );
			}
			else
			{
				dxt.DecompressImageDXT5( data, rgba.Ptr(), pitch, rows );
			}
			for( int y = 0; y < h; y++ )
			{
				for( int x = 0; x < w; x++ )
				{
					const byte* t = &rgba[( y * pitch + x ) * 4];
					float* o = &outRgb[( y * w + x ) * 3];
					if( colorFormat == CFM_YCOCG_DXT5 )
					{
						const float z = 1.0f / ( t[2] * ( 31.875f / 255.0f ) + 1.0f );
						const float co = t[0] * ( 1.0f / 255.0f ) * z;
						const float cg = t[1] * ( 1.0f / 255.0f ) * z;
						const float yv = t[3] * ( 1.0f / 255.0f );
						o[0] = idMath::ClampFloat( 0.0f, 1.0f, co - cg + yv );
						o[1] = idMath::ClampFloat( 0.0f, 1.0f, cg - 0.50196078f * z + yv );
						o[2] = idMath::ClampFloat( 0.0f, 1.0f, -co - cg + 1.00392156f * z + yv );
					}
					else
					{
						o[0] = t[0] * ( 1.0f / 255.0f );
						o[1] = t[1] * ( 1.0f / 255.0f );
						o[2] = t[2] * ( 1.0f / 255.0f );
					}
				}
			}
			break;
		}
		case FMT_BC7:
		case FMT_BC7_SRGB:
		{
			if( colorFormat != CFM_DEFAULT )
			{
				return false;
			}
			const int blocksX = ( w + 3 ) / 4;
			const int blocksY = ( h + 3 ) / 4;
			if( dataSize < blocksX * blocksY * 16 )
			{
				return false;
			}
			idTempArray<byte> rgba( ( size_t )w * ( size_t )h * 4 );
			idDxtDecoder dxt;
			dxt.DecompressImageBC7( data, rgba.Ptr(), w, h );
			for( int i = 0; i < numTexels; i++ )
			{
				outRgb[i * 3 + 0] = rgba[i * 4 + 0] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 1] = rgba[i * 4 + 1] * ( 1.0f / 255.0f );
				outRgb[i * 3 + 2] = rgba[i * 4 + 2] * ( 1.0f / 255.0f );
			}
			break;
		}
		default:
			return false;
	}

	if( convertSrgb )
	{
		for( int i = 0; i < numTexels * 3; i++ )
		{
			outRgb[i] = R_EmissiveProxySrgbToLinear( outRgb[i] );
		}
	}
	return true;
}

static int R_GetOrDecodeEmissiveMip( const idImage* img, bool convertSrgb,
									 idList<emissiveDecodedMip_t, TAG_TEMP>& cache )
{
	for( int i = 0; i < cache.Num(); i++ )
	{
		if( cache[i].img == img && cache[i].convertSrgb == convertSrgb )
		{
			return i;
		}
	}

	const int newIdx = cache.Num();
	emissiveDecodedMip_t& entry = cache.Alloc();
	entry.img = img;
	entry.convertSrgb = convertSrgb;
	entry.valid = false;
	entry.width = 0;
	entry.height = 0;
	entry.repeat = ( img != NULL ) ? img->GetRepeat() : TR_REPEAT;

	if( img == NULL )
	{
		return newIdx;
	}
	if( img == globalImages->blackImage )
	{
		entry.width = 1;
		entry.height = 1;
		entry.rgb.SetNum( 3 );
		entry.rgb[0] = entry.rgb[1] = entry.rgb[2] = 0.0f;
		entry.valid = true;
		return newIdx;
	}
	if( img == globalImages->whiteImage )
	{
		entry.width = 1;
		entry.height = 1;
		entry.rgb.SetNum( 3 );
		entry.rgb[0] = entry.rgb[1] = entry.rgb[2] = 1.0f;
		entry.valid = true;
		return newIdx;
	}

	if( !img->IsGenerated() && !img->IsDefaulted() && img->GetCubeFiles() == CF_2D )
	{
		idBinaryImage im( "" );
		bool loaded = false;
		const textureUsage_t usageCandidates[3] = {
			img->GetUsage(),
			( img->GetUsage() == TD_DIFFUSE_SLOT ) ? TD_DIFFUSE : TD_DEFAULT,
			TD_DEFAULT
		};
		const int numUsageTry = ( img->GetUsage() == TD_DIFFUSE_SLOT ) ? 3 : ( ( img->GetUsage() == TD_DEFAULT ) ? 1 : 2 );
		for( int ui = 0; ui < numUsageTry && !loaded; ui++ )
		{
			for( int mode = 1; mode >= 0 && !loaded; mode-- )
			{
				idStrStatic<MAX_OSPATH> genName = img->GetName();
				idImage::GetGeneratedName( genName, usageCandidates[ui], CF_2D, mode );
				im.SetName( genName );
				if( im.LoadFromGeneratedFile( 0 ) != FILE_NOT_FOUND_TIMESTAMP && im.NumImages() > 0 )
				{
					loaded = true;
				}
			}
		}

		if( loaded )
		{
			const bimageFile_t& hdr = im.GetFileHeader();
			if( hdr.textureType == DTT_2D )
			{
				int bestIdx = -1;
				for( int i = 0; i < im.NumImages(); i++ )
				{
					const bimageImage_t& ih = im.GetImageHeader( i );
					if( ih.destZ != 0 || ih.width <= 0 || ih.height <= 0 )
					{
						continue;
					}
					if( ih.width <= 64 && ih.height <= 64 )
					{
						bestIdx = i;
						break;
					}
				}
				if( bestIdx < 0 )
				{
					for( int i = im.NumImages() - 1; i >= 0; i-- )
					{
						const bimageImage_t& ih = im.GetImageHeader( i );
						if( ih.destZ == 0 && ih.width > 0 && ih.height > 0 && ih.width <= 256 && ih.height <= 256 )
						{
							bestIdx = i;
							break;
						}
					}
				}
				if( bestIdx >= 0 )
				{
					const bimageImage_t& ih = im.GetImageHeader( bestIdx );
					if( R_DecodeBinaryMipRGB( im.GetImageData( bestIdx ), ih.dataSize, ih.width, ih.height,
											  ( textureFormat_t )hdr.format, ( textureColor_t )hdr.colorFormat,
											  convertSrgb, entry.rgb ) )
					{
						entry.width = ih.width;
						entry.height = ih.height;
						entry.valid = true;
						return newIdx;
					}
				}
			}
		}
	}

	// Clean fallback: use cached upload bounce average if available
	idVec3 avg;
	const bool gotAvg = convertSrgb ? img->GetBounceAverageLinear( avg ) : img->GetBounceAverage( avg );
	if( gotAvg )
	{
		entry.width = 1;
		entry.height = 1;
		entry.rgb.SetNum( 3 );
		entry.rgb[0] = avg.x;
		entry.rgb[1] = avg.y;
		entry.rgb[2] = avg.z;
		entry.valid = true;
	}
	return newIdx;
}

static idVec3 R_SampleDecodedMipBilinear( const emissiveDecodedMip_t& mip, float u, float v )
{
	if( !mip.valid || mip.width <= 0 || mip.height <= 0 )
	{
		return idVec3( 1.0f, 1.0f, 1.0f );
	}
	if( mip.width == 1 && mip.height == 1 )
	{
		return idVec3( mip.rgb[0], mip.rgb[1], mip.rgb[2] );
	}

	const bool clamp = ( mip.repeat == TR_CLAMP || mip.repeat == TR_CLAMP_TO_ZERO || mip.repeat == TR_CLAMP_TO_ZERO_ALPHA );
	if( clamp )
	{
		u = idMath::ClampFloat( 0.0f, 1.0f, u );
		v = idMath::ClampFloat( 0.0f, 1.0f, v );
	}
	else
	{
		u = u - idMath::Floor( u );
		v = v - idMath::Floor( v );
	}

	const float fx = u * ( float )mip.width - 0.5f;
	const float fy = v * ( float )mip.height - 0.5f;
	const int ix0 = idMath::Ftoi( idMath::Floor( fx ) );
	const int iy0 = idMath::Ftoi( idMath::Floor( fy ) );
	const float tx = fx - ( float )ix0;
	const float ty = fy - ( float )iy0;

	auto wrapCoord = [&]( int c, int dim ) -> int
	{
		if( clamp )
		{
			return idMath::ClampInt( 0, dim - 1, c );
		}
		int r = c % dim;
		return ( r < 0 ) ? ( r + dim ) : r;
	};

	const int x0 = wrapCoord( ix0, mip.width );
	const int x1 = wrapCoord( ix0 + 1, mip.width );
	const int y0 = wrapCoord( iy0, mip.height );
	const int y1 = wrapCoord( iy0 + 1, mip.height );

	const float* c00 = &mip.rgb[( y0 * mip.width + x0 ) * 3];
	const float* c10 = &mip.rgb[( y0 * mip.width + x1 ) * 3];
	const float* c01 = &mip.rgb[( y1 * mip.width + x0 ) * 3];
	const float* c11 = &mip.rgb[( y1 * mip.width + x1 ) * 3];

	const float w00 = ( 1.0f - tx ) * ( 1.0f - ty );
	const float w10 = tx * ( 1.0f - ty );
	const float w01 = ( 1.0f - tx ) * ty;
	const float w11 = tx * ty;

	return idVec3(
		c00[0] * w00 + c10[0] * w10 + c01[0] * w01 + c11[0] * w11,
		c00[1] * w00 + c10[1] * w10 + c01[1] * w01 + c11[1] * w11,
		c00[2] * w00 + c10[2] * w10 + c01[2] * w01 + c11[2] * w11 );
}

static void R_BuildEmissiveProxyBasis( const idVec3& normal, idMat3& outAxis )
{
	outAxis[0] = normal;
	const idVec3 refUp = ( idMath::Fabs( normal.z ) < 0.9f ) ? idVec3( 0.0f, 0.0f, 1.0f ) : idVec3( 1.0f, 0.0f, 0.0f );
	outAxis[1] = refUp.Cross( normal );
	outAxis[1].Normalize();
	outAxis[2] = normal.Cross( outAxis[1] );
	outAxis[2].Normalize();
}

static bool R_EmissiveShaderIsConstant( const idMaterial* shader, const float surfaceParms[MAX_ENTITY_SHADER_PARMS] )
{
	if( shader == NULL )
	{
		return true;
	}
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting == SL_AMBIENT && stage->isEmissive != 0 && stage->texture.cinematic != NULL )
		{
			return false;
		}
	}

	const int numRegs = Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() );
	idList<float, TAG_TEMP> regsBase;
	idList<float, TAG_TEMP> regsProbe;
	regsBase.SetNum( numRegs );
	regsProbe.SetNum( numRegs );

	float zeroGlobal[MAX_GLOBAL_SHADER_PARMS];
	memset( zeroGlobal, 0, sizeof( zeroGlobal ) );
	shader->EvaluateRegisters( regsBase.Ptr(), surfaceParms, zeroGlobal, 0.0f, NULL );

	static const float probeTimes[5] = { 0.37f, 1.73f, 5.19f, 13.5f, 0.0f };
	for( int p = 0; p < 5; p++ )
	{
		float probeGlobal[MAX_GLOBAL_SHADER_PARMS];
		memset( probeGlobal, 0, sizeof( probeGlobal ) );
		if( p == 4 )
		{
			for( int g = 0; g < MAX_GLOBAL_SHADER_PARMS; g++ )
			{
				probeGlobal[g] = 1.0f;
			}
		}
		shader->EvaluateRegisters( regsProbe.Ptr(), surfaceParms, probeGlobal, probeTimes[p], NULL );
		const int scaleReg = shader->GetEmissiveScaleReg();
		if( scaleReg >= 0 && idMath::Fabs( regsBase[scaleReg] - regsProbe[scaleReg] ) > 1e-5f )
		{
			return false;
		}
		for( int st = 0; st < shader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = shader->GetStage( st );
			if( stage->lighting != SL_AMBIENT || stage->isEmissive == 0 )
			{
				continue;
			}
			if( idMath::Fabs( regsBase[stage->conditionRegister] - regsProbe[stage->conditionRegister] ) > 1e-5f )
			{
				return false;
			}
			for( int c = 0; c < 3; c++ )
			{
				const int r = stage->color.registers[c];
				if( idMath::Fabs( regsBase[r] - regsProbe[r] ) > 1e-5f )
				{
					return false;
				}
			}
		}
	}
	return true;
}

struct emissiveClusterTri_t
{
	idVec3		p0, p1, p2;
	idVec2		uv0, uv1, uv2;
	idVec3		normal;
	idVec3		centroid;
	idBounds	bounds;
	float		area;
	int			surfaceNum;
	int			groupSurfIdx;
};

} // namespace

/*
=========================
idRenderWorldLocal::AreEmissiveProxiesActive
=========================
*/
bool idRenderWorldLocal::AreEmissiveProxiesActive() const
{
	const int mode = r_emissiveLights.GetInteger();
	if( mode == 2 )
	{
		return true;
	}
	if( mode == 1 )
	{
		if( emissiveProxyBakeOverride )
		{
			return true;
		}
		return !lightGridHasBakedFile || lightGridEmissiveProxiesBaked;
	}
	return false;
}

/*
=========================
idRenderWorldLocal::FindEmissiveProxyByLightHandle
=========================
*/
const emissiveProxyLight_t* idRenderWorldLocal::FindEmissiveProxyByLightHandle( qhandle_t lightHandle ) const
{
	if( lightHandle < 0 || lightHandle >= lightHandleToEmissiveProxy.Num() )
	{
		return NULL;
	}
	const int idx = lightHandleToEmissiveProxy[lightHandle];
	if( idx < 0 || idx >= emissiveProxyLights.Num() )
	{
		return NULL;
	}
	return &emissiveProxyLights[idx];
}

/*
=========================
idRenderWorldLocal::IsAreaSurfaceCoveredByEmissiveProxy
=========================
*/
bool idRenderWorldLocal::IsAreaSurfaceCoveredByEmissiveProxy( int areaNum, int surfaceNum ) const
{
	if( areaNum < 0 || areaNum >= areaSurfaceHasEmissiveProxy.Num() )
	{
		return false;
	}
	const idList<byte, TAG_RENDER>& areaBits = areaSurfaceHasEmissiveProxy[areaNum];
	if( surfaceNum < 0 || surfaceNum >= areaBits.Num() )
	{
		return false;
	}
	return areaBits[surfaceNum] != 0;
}

/*
=========================
idRenderWorldLocal::EvaluateEmissiveProxyRadiance
=========================
*/
static idVec3 R_EvaluateEmissiveProxyRadianceInternal( const idRenderWorldLocal* world, const emissiveProxyLight_t& proxy,
													   const renderView_t* view, bool isBake, bool reference, bool referenceImmutableRange )
{
	const idMaterial* shader = proxy.shader;
	if( shader == NULL || !shader->IsEmissive() )
	{
		return vec3_zero;
	}

	float surfaceParms[MAX_ENTITY_SHADER_PARMS];
	memset( surfaceParms, 0, sizeof( surfaceParms ) );
	surfaceParms[0] = 1.0f;
	surfaceParms[1] = 1.0f;
	surfaceParms[2] = 1.0f;
	surfaceParms[3] = 1.0f;
	if( proxy.emissivePanelId >= 0 && proxy.emissivePanelId < world->emissivePanels.Num() )
	{
		const emissivePanel_t& ep = world->emissivePanels[proxy.emissivePanelId];
		surfaceParms[0] = ep.color.x;
		surfaceParms[1] = ep.color.y;
		surfaceParms[2] = ep.color.z;
		const float effScale = referenceImmutableRange ? Max( ep.scale, 1.0f ) : ep.scale;
		surfaceParms[SHADERPARM_EMISSIVE_SCALE] = effScale - 1.0f;
		surfaceParms[SHADERPARM_EMISSIVE_BAKE] = ep.bake - 1.0f;
	}

	float zeroGlobal[MAX_GLOBAL_SHADER_PARMS];
	memset( zeroGlobal, 0, sizeof( zeroGlobal ) );
	const float* globalParms = ( view != NULL ) ? view->shaderParms : zeroGlobal;
	const float timeSec = ( view != NULL ) ? ( view->time[0] * 0.001f ) : 0.0f;

	const int numRegs = Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() );
	idTempArray<float> regs( numRegs );
	if( reference || referenceImmutableRange )
	{
		shader->EvaluateRegistersReference( regs.Ptr(), surfaceParms, globalParms, timeSec );
	}
	else
	{
		shader->EvaluateRegisters( regs.Ptr(), surfaceParms, globalParms, timeSec, NULL );
	}

	const int scaleReg = shader->GetEmissiveScaleReg();
	const float scaleRegVal = ( scaleReg >= 0 ) ? regs[scaleReg] : 0.0f;
	const float globalScale = referenceImmutableRange ? 1.0f : r_emissiveScale.GetFloat();
	float bakeMult = 1.0f;
	if( isBake )
	{
		const int bakeReg = shader->GetEmissiveBakeReg();
		const float bakeRegVal = ( bakeReg >= 0 ) ? regs[bakeReg] : 1.0f;
		bakeMult = Max( 0.0f, bakeRegVal * r_bakeEmissiveScale.GetFloat() );
	}
	const float totalEmissiveScale = Max( 0.0f, scaleRegVal * globalScale * bakeMult );
	if( totalEmissiveScale <= 0.0f )
	{
		return vec3_zero;
	}

	idVec3 stageSum( 0.0f, 0.0f, 0.0f );
	bool anyStage = false;
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting != SL_AMBIENT || stage->isEmissive == 0 )
		{
			continue;
		}
		if( !referenceImmutableRange && regs[stage->conditionRegister] == 0.0f )
		{
			continue;
		}
		idVec4 linearColor;
		if( !R_EvalLinearStageColor( shader, stage, regs.Ptr(), NULL, isBake, linearColor ) )
		{
			continue;
		}
		stageSum.x += linearColor.x;
		stageSum.y += linearColor.y;
		stageSum.z += linearColor.z;
		anyStage = true;
	}
	if( !anyStage )
	{
		return vec3_zero;
	}

	return idVec3(
		Max( 0.0f, proxy.baseLinearRGB.x * stageSum.x * totalEmissiveScale ),
		Max( 0.0f, proxy.baseLinearRGB.y * stageSum.y * totalEmissiveScale ),
		Max( 0.0f, proxy.baseLinearRGB.z * stageSum.z * totalEmissiveScale ) );
}

idVec3 idRenderWorldLocal::EvaluateEmissiveProxyRadiance( const emissiveProxyLight_t& proxy, const renderView_t* view, bool isBake, bool reference ) const
{
	return R_EvaluateEmissiveProxyRadianceInternal( this, proxy, view, isBake, reference, false );
}

/*
=========================
idRenderWorldLocal::ClearEmissiveProxyLights
=========================
*/
void idRenderWorldLocal::ClearEmissiveProxyLights( bool freeLightDefs )
{
	if( freeLightDefs )
	{
		for( int i = 0; i < emissiveProxyLights.Num(); i++ )
		{
			const qhandle_t h = emissiveProxyLights[i].lightHandle;
			if( h >= 0 && h < lightHandleIsEmissiveProxy.Num() )
			{
				lightHandleIsEmissiveProxy[h] = 0;
			}
			if( h >= 0 && h < lightHandleToEmissiveProxy.Num() )
			{
				lightHandleToEmissiveProxy[h] = -1;
			}
			if( h >= 0 && h < lightDefs.Num() && lightDefs[h] != NULL )
			{
				FreeLightDef( h );
				if( interactionTable != NULL && interactionIndex == NULL && h < interactionTableHeight )
				{
					for( int e = 0; e < interactionTableWidth; e++ )
					{
						if( interactionTable[( size_t )h * interactionTableWidth + e] != NULL )
						{
							SetInteraction( h, e, NULL );
						}
					}
				}
			}
		}
	}
	emissiveProxyLights.Clear();
	lightHandleIsEmissiveProxy.Clear();
	lightHandleToEmissiveProxy.Clear();
	areaSurfaceHasEmissiveProxy.Clear();
	emissiveProxyLightsBuilt = false;
	emissiveProxyInteractionsBuilt = false;
	emissiveProxyCachedIsBake = false;
	emissiveProxyCachedPanelSerial = -1;
	emissiveProxyCachedMode = -1;
	emissiveProxyLastUpdateFrame = -1;
	if( !freeLightDefs )
	{
		emissiveProxyBakeOverride = false;
		emissiveProxyRebuildPendingFrames = 0;
		emissiveProxyInteractBuildPending = false;
		emissiveProxyCachedMaterialFrees = -1;
	}
}

/*
=========================
idRenderWorldLocal::BuildEmissiveProxyLights
=========================
*/
void idRenderWorldLocal::BuildEmissiveProxyLights()
{
	ClearEmissiveProxyLights( true );

	const float minArea = Max( 1.0f, r_emissiveLightMinArea.GetFloat() );
	const float maxClusterSpan = Max( 16.0f, r_emissiveLightMaxClusterSpan.GetFloat() );
	const float coneDeg = idMath::ClampFloat( 30.0f, 170.0f, r_emissiveLightCone.GetFloat() );
	const float tanHalf = idMath::Tan( DEG2RAD( coneDeg * 0.5f ) );
	const float shadowSoftness = idMath::ClampFloat( 0.4f, 4.0f, r_emissiveLightShadowSoftness.GetFloat() );
	const bool allowSpecular = r_emissiveLightSpecular.GetBool();
	const float maxVisDist = Max( 64.0f, r_emissiveLightMaxDist.GetFloat() );
	const bool allowVolumetric = r_emissiveLightsVolumetric.GetBool();
	const bool active = AreEmissiveProxiesActive();
	const float lightScale = Max( r_lightScale.GetFloat(), 1e-4f );

	emissiveProxyCachedMinArea = minArea;
	emissiveProxyCachedMaxSpan = maxClusterSpan;
	emissiveProxyCachedCone = coneDeg;
	emissiveProxyCachedMode = r_emissiveLights.GetInteger();
	emissiveProxyCachedActive = active;
	emissiveProxyCachedScale = r_emissiveScale.GetFloat();
	emissiveProxyCachedLightScale = lightScale;
	emissiveProxyCachedShadowSoftness = shadowSoftness;
	emissiveProxyCachedSpecular = allowSpecular;
	emissiveProxyCachedMaxDist = maxVisDist;
	emissiveProxyCachedVolumetric = allowVolumetric;
	emissiveProxyCachedPanelSerial = emissivePanelDialSerial;
	emissiveProxyCachedMaterialFrees = c_materialFrees;
	emissiveProxyCachedIsBake = false;
	emissiveProxyInteractionsBuilt = false;
	emissiveProxyLightsBuilt = true;

	if( numPortalAreas <= 0 )
	{
		return;
	}

	const idMaterial* defaultLightShader = declManager->FindMaterial( "lights/defaultPointLight", false );
	if( defaultLightShader == NULL )
	{
		defaultLightShader = tr.defaultPointLight;
	}

	// Map each portal area to its static world model from localModels[]
	idList<const idRenderModel*, TAG_TEMP> areaModels;
	areaModels.SetNum( numPortalAreas );
	for( int a = 0; a < numPortalAreas; a++ )
	{
		areaModels[a] = NULL;
	}
	for( int i = 0; i < localModels.Num(); i++ )
	{
		const idRenderModel* m = localModels[i];
		if( m == NULL || !m->IsStaticWorldModel() )
		{
			continue;
		}
		const int areaNum = AreaNumForWorldModel( m );
		if( areaNum >= 0 && areaNum < numPortalAreas )
		{
			areaModels[areaNum] = m;
		}
	}

	areaSurfaceHasEmissiveProxy.SetNum( numPortalAreas );
	for( int a = 0; a < numPortalAreas; a++ )
	{
		const int numSurfs = ( areaModels[a] != NULL ) ? areaModels[a]->NumSurfaces() : 0;
		areaSurfaceHasEmissiveProxy[a].SetNum( numSurfs );
		if( numSurfs > 0 )
		{
			memset( areaSurfaceHasEmissiveProxy[a].Ptr(), 0, ( size_t )numSurfs );
		}
	}

	idList<emissiveDecodedMip_t, TAG_TEMP> mipCache;

	for( int areaNum = 0; areaNum < numPortalAreas; areaNum++ )
	{
		const idRenderModel* hModel = areaModels[areaNum];
		if( hModel == NULL )
		{
			continue;
		}
		const idVec3 chunkOrigin = ( areaNum < areaChunks.Num() && areaChunks[areaNum].valid ) ? areaChunks[areaNum].origin : vec3_origin;

		struct surfGroup_t
		{
			const idMaterial*		shader;
			int						emissivePanelId;
			idList<int, TAG_TEMP>	surfaceNums;
		};
		idList<surfGroup_t, TAG_TEMP> groups;

		for( int s = 0; s < hModel->NumSurfaces(); s++ )
		{
			const modelSurface_t* surf = hModel->Surface( s );
			if( surf == NULL || surf->shader == NULL || surf->geometry == NULL )
			{
				continue;
			}
			const idMaterial* shader = surf->shader;
			if( !shader->IsEmissive() || shader->NoEmissiveLight() || shader->HasGui() || shader->IsPortalSky() || shader->GetCullType() == CT_TWO_SIDED )
			{
				continue;
			}
			if( surf->geometry->verts == NULL || surf->geometry->indexes == NULL || surf->geometry->numIndexes < 3 )
			{
				continue;
			}

			int panelId = -1;
			if( areaNum < areaSurfaceToPanel.Num() && s < areaSurfaceToPanel[areaNum].Num() )
			{
				panelId = areaSurfaceToPanel[areaNum][s];
			}

			int gIdx = -1;
			for( int g = 0; g < groups.Num(); g++ )
			{
				if( groups[g].shader == shader && groups[g].emissivePanelId == panelId )
				{
					gIdx = g;
					break;
				}
			}
			if( gIdx < 0 )
			{
				gIdx = groups.Num();
				surfGroup_t& grp = groups.Alloc();
				grp.shader = shader;
				grp.emissivePanelId = panelId;
			}
			groups[gIdx].surfaceNums.Append( s );
		}

		for( int g = 0; g < groups.Num(); g++ )
		{
			const idMaterial* shader = groups[g].shader;
			const int panelId = groups[g].emissivePanelId;
			const bool backSided = ( shader->GetCullType() == CT_BACK_SIDED );

			// Gather triangles for this (areaNum, shader, panelId) group and pre-accumulate per-surface area
			const int numGroupSurfs = groups[g].surfaceNums.Num();
			idList<float, TAG_TEMP> surfTotalArea;
			idList<float, TAG_TEMP> surfCoveredArea;
			surfTotalArea.SetNum( numGroupSurfs );
			surfCoveredArea.SetNum( numGroupSurfs );
			for( int si = 0; si < numGroupSurfs; si++ )
			{
				surfTotalArea[si] = 0.0f;
				surfCoveredArea[si] = 0.0f;
			}

			idList<emissiveClusterTri_t, TAG_TEMP> tris;
			for( int si = 0; si < numGroupSurfs; si++ )
			{
				const int s = groups[g].surfaceNums[si];
				const srfTriangles_t* tri = hModel->Surface( s )->geometry;
				const int numTris = tri->numIndexes / 3;
				for( int t = 0; t < numTris; t++ )
				{
					const idDrawVert& v0 = tri->verts[tri->indexes[t * 3 + 0]];
					const idDrawVert& v1 = tri->verts[tri->indexes[t * 3 + 1]];
					const idDrawVert& v2 = tri->verts[tri->indexes[t * 3 + 2]];

					const idVec3 p0 = chunkOrigin + v0.xyz;
					const idVec3 p1 = chunkOrigin + v1.xyz;
					const idVec3 p2 = chunkOrigin + v2.xyz;

					idVec3 cross = ( p2 - p0 ).Cross( p1 - p0 );	// Doom outward normal
					if( backSided )
					{
						cross = -cross;
					}
					const float crossLen = cross.Length();
					const float area = 0.5f * crossLen;
					if( area <= 1e-4f )
					{
						continue;
					}

					emissiveClusterTri_t& ct = tris.Alloc();
					ct.p0 = p0;
					ct.p1 = p1;
					ct.p2 = p2;
					ct.uv0 = v0.GetTexCoord();
					ct.uv1 = v1.GetTexCoord();
					ct.uv2 = v2.GetTexCoord();
					ct.normal = cross * ( 1.0f / crossLen );
					ct.centroid = ( p0 + p1 + p2 ) * ( 1.0f / 3.0f );
					ct.bounds.Clear();
					ct.bounds.AddPoint( p0 );
					ct.bounds.AddPoint( p1 );
					ct.bounds.AddPoint( p2 );
					ct.area = area;
					ct.surfaceNum = s;
					ct.groupSurfIdx = si;
					surfTotalArea[si] += area;
				}
			}

			if( tris.Num() == 0 )
			{
				continue;
			}

			// Resolve active emissive stage texture + optional mask for UV-footprint mean color
			float staticParms[MAX_ENTITY_SHADER_PARMS];
			memset( staticParms, 0, sizeof( staticParms ) );
			staticParms[0] = staticParms[1] = staticParms[2] = staticParms[3] = 1.0f;
			if( panelId >= 0 && panelId < emissivePanels.Num() )
			{
				staticParms[0] = emissivePanels[panelId].color.x;
				staticParms[1] = emissivePanels[panelId].color.y;
				staticParms[2] = emissivePanels[panelId].color.z;
				staticParms[SHADERPARM_EMISSIVE_SCALE] = emissivePanels[panelId].scale - 1.0f;
				staticParms[SHADERPARM_EMISSIVE_BAKE] = emissivePanels[panelId].bake - 1.0f;
			}
			float zeroGlobal[MAX_GLOBAL_SHADER_PARMS];
			memset( zeroGlobal, 0, sizeof( zeroGlobal ) );
			const int numRegs = Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() );
			idTempArray<float> staticRegs( numRegs );
			shader->EvaluateRegisters( staticRegs.Ptr(), staticParms, zeroGlobal, 0.0f, NULL );

			const shaderStage_t* primaryEmissiveStage = NULL;
			for( int st = 0; st < shader->GetNumStages(); st++ )
			{
				const shaderStage_t* stage = shader->GetStage( st );
				if( stage->lighting == SL_AMBIENT && stage->isEmissive != 0 )
				{
					if( primaryEmissiveStage == NULL )
					{
						primaryEmissiveStage = stage;
					}
					if( staticRegs[stage->conditionRegister] != 0.0f )
					{
						primaryEmissiveStage = stage;
						break;
					}
				}
			}

			const idImage* baseImage = ( primaryEmissiveStage != NULL ) ? primaryEmissiveStage->texture.image : NULL;
			const int baseMipIdx = R_GetOrDecodeEmissiveMip( baseImage, true, mipCache );

			idImage* resolvedMaskImg = NULL;
			float maskStrength = 0.0f;
			const int maskMode = shader->ResolveEmissiveMask( &resolvedMaskImg, maskStrength );
			int maskMipIdx = -1;
			if( maskMode != EMISSIVE_MASK_NONE && maskStrength > 0.0f && resolvedMaskImg != NULL )
			{
				const int decodedMaskIdx = R_GetOrDecodeEmissiveMip( resolvedMaskImg, false, mipCache );
				if( mipCache[decodedMaskIdx].valid )
				{
					maskMipIdx = decodedMaskIdx;
				}
			}
			// Safe references taken AFTER all potential mipCache reallocations above
			const emissiveDecodedMip_t& baseMip = mipCache[baseMipIdx];
			const emissiveDecodedMip_t* maskMip = ( maskMipIdx >= 0 ) ? &mipCache[maskMipIdx] : NULL;

			bool hasTexMatrix = false;
			float texMatrix[16];
			if( primaryEmissiveStage != NULL && primaryEmissiveStage->texture.hasMatrix )
			{
				RB_GetShaderTextureMatrix( staticRegs.Ptr(), &primaryEmissiveStage->texture, texMatrix );
				hasTexMatrix = true;
			}

			const bool materialIsConstant = R_EmissiveShaderIsConstant( shader, staticParms );

			// Connected coplanar BFS components (step normal dot >= 0.98, seed normal dot >= 0.94, plane distance <= 4 u, bounds expand 2 u)
			struct pendingEmissiveProxy_t
			{
				emissiveProxyLight_t	proxy;
				renderLight_t			rl;
				idList<int, TAG_TEMP>	groupSurfIndices;
			};
			idList<pendingEmissiveProxy_t, TAG_TEMP> pendingProxies;

			idList<byte, TAG_TEMP> visited;
			visited.SetNum( tris.Num() );
			memset( visited.Ptr(), 0, ( size_t )tris.Num() );
			idList<int, TAG_TEMP> bfsQueue;
			idList<int, TAG_TEMP> compTris;

			for( int seed = 0; seed < tris.Num(); seed++ )
			{
				if( visited[seed] )
				{
					continue;
				}
				bfsQueue.SetNum( 0 );
				compTris.SetNum( 0 );
				visited[seed] = 1;
				bfsQueue.Append( seed );

				for( int qi = 0; qi < bfsQueue.Num(); qi++ )
				{
					const int cur = bfsQueue[qi];
					compTris.Append( cur );
					const emissiveClusterTri_t& a = tris[cur];
					const idBounds expandedA = a.bounds.Expand( 2.0f );

					for( int cand = 0; cand < tris.Num(); cand++ )
					{
						if( visited[cand] )
						{
							continue;
						}
						const emissiveClusterTri_t& b = tris[cand];
						if( a.normal * b.normal < 0.98f )
						{
							continue;
						}
						if( tris[seed].normal * b.normal < 0.94f )
						{
							continue;
						}
						if( idMath::Fabs( ( b.centroid - a.centroid ) * a.normal ) > 4.0f )
						{
							continue;
						}
						if( !expandedA.IntersectsBounds( b.bounds ) )
						{
							continue;
						}
						visited[cand] = 1;
						bfsQueue.Append( cand );
					}
				}

				// Compute component mean normal & tangent extents for maxClusterSpan subdivision
				idVec3 compNormal( 0.0f, 0.0f, 0.0f );
				for( int ci = 0; ci < compTris.Num(); ci++ )
				{
					const emissiveClusterTri_t& ct = tris[compTris[ci]];
					compNormal += ct.normal * ct.area;
				}
				if( compNormal.Normalize() <= 1e-5f )
				{
					continue;
				}

				idMat3 compAxis;
				R_BuildEmissiveProxyBasis( compNormal, compAxis );
				const idVec3& axisT = compAxis[1];
				const idVec3& axisB = compAxis[2];

				float minT = idMath::INFINITUM, maxT = -idMath::INFINITUM;
				float minB = idMath::INFINITUM, maxB = -idMath::INFINITUM;
				for( int ci = 0; ci < compTris.Num(); ci++ )
				{
					const emissiveClusterTri_t& ct = tris[compTris[ci]];
					const idVec3 pts[3] = { ct.p0, ct.p1, ct.p2 };
					for( int k = 0; k < 3; k++ )
					{
						const float pt = pts[k] * axisT;
						const float pb = pts[k] * axisB;
						minT = Min( minT, pt );
						maxT = Max( maxT, pt );
						minB = Min( minB, pb );
						maxB = Max( maxB, pb );
					}
				}

				const float spanT = Max( 0.0f, maxT - minT );
				const float spanB = Max( 0.0f, maxB - minB );
				const int binsT = Max( 1, idMath::Ftoi( ceilf( spanT / maxClusterSpan ) ) );
				const int binsB = Max( 1, idMath::Ftoi( ceilf( spanB / maxClusterSpan ) ) );
				const int numBins = binsT * binsB;

				idList<idList<int, TAG_TEMP>, TAG_TEMP> bins;
				bins.SetNum( numBins );
				for( int ci = 0; ci < compTris.Num(); ci++ )
				{
					const int tIdx = compTris[ci];
					const emissiveClusterTri_t& ct = tris[tIdx];
					const int bt = ( binsT > 1 && spanT > 1e-4f )
								   ? idMath::ClampInt( 0, binsT - 1, idMath::Ftoi( idMath::Floor( ( ( ct.centroid * axisT ) - minT ) / spanT * ( float )binsT ) ) )
								   : 0;
					const int bb = ( binsB > 1 && spanB > 1e-4f )
								   ? idMath::ClampInt( 0, binsB - 1, idMath::Ftoi( idMath::Floor( ( ( ct.centroid * axisB ) - minB ) / spanB * ( float )binsB ) ) )
								   : 0;
					bins[bb * binsT + bt].Append( tIdx );
				}

				for( int bi = 0; bi < numBins; bi++ )
				{
					const idList<int, TAG_TEMP>& clusterTris = bins[bi];
					if( clusterTris.Num() == 0 )
					{
						continue;
					}

					float totalArea = 0.0f;
					idVec3 weightedCentroid( 0.0f, 0.0f, 0.0f );
					idVec3 weightedNormal( 0.0f, 0.0f, 0.0f );
					for( int ci = 0; ci < clusterTris.Num(); ci++ )
					{
						const emissiveClusterTri_t& ct = tris[clusterTris[ci]];
						totalArea += ct.area;
						weightedCentroid += ct.centroid * ct.area;
						weightedNormal += ct.normal * ct.area;
					}
					const float projectedArea = weightedNormal.Normalize();
					if( projectedArea < minArea || projectedArea <= 1e-5f )
					{
						continue;
					}
					const idVec3 centroid = weightedCentroid * ( 1.0f / totalArea );
					const idVec3 normal = weightedNormal;

					// Portal-safe bulb placement (F1 P1-5): verify PointInArea(bulb) == areaNum
					static const float kOffsets[4] = { 2.0f, 1.0f, 0.5f, 0.1f };
					bool placed = false;
					idVec3 bulbOrigin = centroid;
					for( int oi = 0; oi < 4; oi++ )
					{
						const idVec3 cand = centroid + normal * kOffsets[oi];
						if( PointInArea( cand ) == areaNum )
						{
							bulbOrigin = cand;
							placed = true;
							break;
						}
					}
					if( !placed )
					{
						continue;
					}

					// UV-footprint area-weighted mean linear RGB * emissiveMask (F1 P1-7)
					idVec3 sumRGB( 0.0f, 0.0f, 0.0f );
					for( int ci = 0; ci < clusterTris.Num(); ci++ )
					{
						const emissiveClusterTri_t& ct = tris[clusterTris[ci]];
						const float minU = Min( ct.uv0.x, Min( ct.uv1.x, ct.uv2.x ) );
						const float maxU = Max( ct.uv0.x, Max( ct.uv1.x, ct.uv2.x ) );
						const float minV = Min( ct.uv0.y, Min( ct.uv1.y, ct.uv2.y ) );
						const float maxV = Max( ct.uv0.y, Max( ct.uv1.y, ct.uv2.y ) );
						const float mipDimW = baseMip.valid ? ( float )baseMip.width : 1.0f;
						const float mipDimH = baseMip.valid ? ( float )baseMip.height : 1.0f;
						const int subN = ( baseMip.valid && ( baseMip.width > 1 || baseMip.height > 1 ) )
										 ? idMath::ClampInt( 4, 8, idMath::Ftoi( Max( ( maxU - minU ) * mipDimW, ( maxV - minV ) * mipDimH ) * 0.5f ) + 1 )
										 : 1;
						const float invSubN = 1.0f / ( float )subN;
						const int totalSamples = subN * subN;

						idVec3 triSum( 0.0f, 0.0f, 0.0f );
						for( int row = 0; row < subN; row++ )
						{
							for( int col = 0; col < subN - row; col++ )
							{
								const float b1 = ( ( float )col + ( 1.0f / 3.0f ) ) * invSubN;
								const float b2 = ( ( float )row + ( 1.0f / 3.0f ) ) * invSubN;
								const float b0 = 1.0f - b1 - b2;
								float u = ct.uv0.x * b0 + ct.uv1.x * b1 + ct.uv2.x * b2;
								float v = ct.uv0.y * b0 + ct.uv1.y * b1 + ct.uv2.y * b2;
								if( hasTexMatrix )
								{
									const float tu = u * texMatrix[0] + v * texMatrix[4] + texMatrix[12];
									const float tv = u * texMatrix[1] + v * texMatrix[5] + texMatrix[13];
									u = tu;
									v = tv;
								}
								idVec3 c = baseMip.valid ? R_SampleDecodedMipBilinear( baseMip, u, v ) : idVec3( 1.0f, 1.0f, 1.0f );
								if( maskMip != NULL )
								{
									const idVec3 spec = R_SampleDecodedMipBilinear( *maskMip, u, v );
									float m = 1.0f;
									if( maskMode == EMISSIVE_MASK_GLOSS )
									{
										m = 1.0f - spec.x;
									}
									else if( maskMode == EMISSIVE_MASK_ROUGH )
									{
										m = spec.x;
									}
									else if( maskMode == EMISSIVE_MASK_SPEC )
									{
										m = 0.2126f * spec.x + 0.7152f * spec.y + 0.0722f * spec.z;
									}
									c *= ( 1.0f + ( m - 1.0f ) * maskStrength );
								}
								triSum += c;
							}
							for( int col = 0; col < subN - 1 - row; col++ )
							{
								const float b1 = ( ( float )col + ( 2.0f / 3.0f ) ) * invSubN;
								const float b2 = ( ( float )row + ( 2.0f / 3.0f ) ) * invSubN;
								const float b0 = 1.0f - b1 - b2;
								float u = ct.uv0.x * b0 + ct.uv1.x * b1 + ct.uv2.x * b2;
								float v = ct.uv0.y * b0 + ct.uv1.y * b1 + ct.uv2.y * b2;
								if( hasTexMatrix )
								{
									const float tu = u * texMatrix[0] + v * texMatrix[4] + texMatrix[12];
									const float tv = u * texMatrix[1] + v * texMatrix[5] + texMatrix[13];
									u = tu;
									v = tv;
								}
								idVec3 c = baseMip.valid ? R_SampleDecodedMipBilinear( baseMip, u, v ) : idVec3( 1.0f, 1.0f, 1.0f );
								if( maskMip != NULL )
								{
									const idVec3 spec = R_SampleDecodedMipBilinear( *maskMip, u, v );
									float m = 1.0f;
									if( maskMode == EMISSIVE_MASK_GLOSS )
									{
										m = 1.0f - spec.x;
									}
									else if( maskMode == EMISSIVE_MASK_ROUGH )
									{
										m = spec.x;
									}
									else if( maskMode == EMISSIVE_MASK_SPEC )
									{
										m = 0.2126f * spec.x + 0.7152f * spec.y + 0.0722f * spec.z;
									}
									c *= ( 1.0f + ( m - 1.0f ) * maskStrength );
								}
								triSum += c;
							}
						}
						sumRGB += triSum * ( ct.area / ( float )totalSamples );
					}

					const idVec3 baseLinearRGB = sumRGB * ( 1.0f / totalArea );
					if( Max( baseLinearRGB.x, Max( baseLinearRGB.y, baseLinearRGB.z ) ) < 1e-4f )
					{
						continue;
					}

					emissiveProxyLight_t candidate;
					candidate.lightHandle = -1;
					candidate.areaNum = areaNum;
					candidate.emissivePanelId = panelId;
					candidate.shader = shader;
					candidate.bulbOrigin = bulbOrigin;
					candidate.normal = normal;
					R_BuildEmissiveProxyBasis( normal, candidate.axis );
					candidate.area = projectedArea;
					candidate.diskRadius = idMath::Sqrt( projectedArea * ( 1.0f / idMath::PI ) );
					candidate.baseLinearRGB = baseLinearRGB;
					candidate.materialIsConstant = materialIsConstant;

					// Immutable reference cutoff range (F1 P0-3, F1 P0-5): derived strictly from geometry + reference radiance
					const idVec3 refL = R_EvaluateEmissiveProxyRadianceInternal( this, candidate, NULL, false, true, true );
					const float peakRefL = Max( refL.x, Max( refL.y, refL.z ) );
					if( peakRefL <= 1e-4f )
					{
						continue;
					}
					candidate.range = idMath::ClampFloat( 64.0f, 768.0f,
														  candidate.diskRadius * idMath::Sqrt( Max( peakRefL / 0.005f - 1.0f, 1.0f ) ) );

					const idVec3 liveL = active ? R_EvaluateEmissiveProxyRadianceInternal( this, candidate, NULL, false, false, false ) : vec3_zero;
					const idVec3 uploadRGB = active ? ( liveL * ( 1.0f / lightScale ) ) : vec3_zero;
					candidate.lastUploadedRGB = uploadRGB;

					renderLight_t rl;
					memset( &rl, 0, sizeof( rl ) );
					rl.axis = candidate.axis;
					rl.origin = candidate.bulbOrigin;
					rl.pointLight = false;	// EM_SPOT is a 1-face spot emitter, not a 6-face point light
					rl.parallel = false;
					rl.noShadows = false;
					rl.forceShadows = false;
					rl.noSpecular = false;
					rl.noSpecularDiffuseOnly = !allowSpecular;
					rl.volumetricMode = allowVolumetric ? ( byte )LIGHT_VOLUMETRIC_AUTO : ( byte )LIGHT_VOLUMETRIC_NEVER;
					rl.noGlow = true;
					rl.lampRadius = candidate.diskRadius;
					rl.shadowSoftness = shadowSoftness;
					rl.lightRadius.Set( candidate.range, candidate.range, candidate.range );
					rl.lightCenter.Zero();
					rl.shader = defaultLightShader;
					rl.shaderParms[0] = uploadRGB.x;
					rl.shaderParms[1] = uploadRGB.y;
					rl.shaderParms[2] = uploadRGB.z;
					rl.shaderParms[3] = 1.0f;
					rl.maxVisDist = maxVisDist;
					rl.minVisPixels = 8.0f;

					rl.emitter.enabled = true;
					rl.emitter.shape = EM_SPOT;	// renderLight_t stays EM_SPOT; R_AddSingleLight / R_BakeViewLight pack EM_SPOT_PANEL
					rl.emitter.falloff = EMF_INVSQUARE_CLAMPED;
					rl.emitter.pattern = EMP_NONE;
					rl.emitter.effect = EME_NONE;
					rl.emitter.size = candidate.diskRadius;
					rl.emitter.start = 0.0f;
					rl.emitter.coneH = coneDeg;
					rl.emitter.coneV = coneDeg;
					rl.emitter.tanHalfH = tanHalf;
					rl.emitter.tanHalfV = tanHalf;
					rl.emitter.penumbra = 0.35f;
					rl.emitter.squareness = 2.0f;
					rl.emitter.energyClamp = true;
					rl.emitter.textureMode = EMT_OWN;

					// Defer AddLightDef until majority surface coverage check passes for this (areaNum, group)
					pendingEmissiveProxy_t& pending = pendingProxies.Alloc();
					pending.proxy = candidate;
					pending.rl = rl;
					for( int ci = 0; ci < clusterTris.Num(); ci++ )
					{
						const emissiveClusterTri_t& ct = tris[clusterTris[ci]];
						pending.groupSurfIndices.AddUnique( ct.groupSurfIdx );
						surfCoveredArea[ct.groupSurfIdx] += ct.area * Max( 0.0f, ct.normal * normal );
					}
				}
			}

			// Majority surface coverage guard (REF-1 / R1 P1-4): a surface qualifies iff >= 50% of its area
			// is covered by valid projected proxy clusters. Only commit proxies covering at least one qualified surface.
			idList<byte, TAG_TEMP> surfQualified;
			surfQualified.SetNum( numGroupSurfs );
			for( int si = 0; si < numGroupSurfs; si++ )
			{
				surfQualified[si] = ( surfTotalArea[si] > 0.0f && surfCoveredArea[si] >= 0.5f * surfTotalArea[si] ) ? 1 : 0;
			}

			for( int pi = 0; pi < pendingProxies.Num(); pi++ )
			{
				pendingEmissiveProxy_t& pending = pendingProxies[pi];
				bool anyQualified = false;
				for( int gi = 0; gi < pending.groupSurfIndices.Num(); gi++ )
				{
					if( surfQualified[pending.groupSurfIndices[gi]] != 0 )
					{
						anyQualified = true;
						break;
					}
				}
				if( !anyQualified )
				{
					continue;
				}

				const qhandle_t handle = AddLightDef( &pending.rl );
				if( handle < 0 || handle >= lightDefs.Num() || lightDefs[handle] == NULL )
				{
					continue;
				}
				pending.proxy.lightHandle = handle;

				const int proxyIdx = emissiveProxyLights.Num();
				emissiveProxyLights.Append( pending.proxy );
				emissiveProxyLight_t& storedProxy = emissiveProxyLights[proxyIdx];
				storedProxy.surfaceNums.Clear();

				for( int gi = 0; gi < pending.groupSurfIndices.Num(); gi++ )
				{
					const int si = pending.groupSurfIndices[gi];
					if( surfQualified[si] != 0 )
					{
						const int sNum = groups[g].surfaceNums[si];
						storedProxy.surfaceNums.AddUnique( sNum );
						if( sNum >= 0 && sNum < areaSurfaceHasEmissiveProxy[areaNum].Num() )
						{
							areaSurfaceHasEmissiveProxy[areaNum][sNum] = 1;
						}
					}
				}

				if( handle >= lightHandleIsEmissiveProxy.Num() )
				{
					const int oldNum = lightHandleIsEmissiveProxy.Num();
					lightHandleIsEmissiveProxy.SetNum( handle + 1 );
					memset( lightHandleIsEmissiveProxy.Ptr() + oldNum, 0, ( size_t )( handle + 1 - oldNum ) );
				}
				lightHandleIsEmissiveProxy[handle] = 1;

				if( handle >= lightHandleToEmissiveProxy.Num() )
				{
					const int oldNum = lightHandleToEmissiveProxy.Num();
					lightHandleToEmissiveProxy.SetNum( handle + 1 );
					for( int k = oldNum; k <= handle; k++ )
					{
						lightHandleToEmissiveProxy[k] = -1;
					}
				}
				lightHandleToEmissiveProxy[handle] = proxyIdx;
			}
		}
	}
}

/*
=========================
idRenderWorldLocal::FlushPendingEmissiveProxyWork

Main-thread-only executor for deferred emissive proxy rebuilds (4-frame debounced unless immediate)
and deferred proxy static interaction builds (when r_emissiveLights toggles from inactive to active).
=========================
*/
void idRenderWorldLocal::FlushPendingEmissiveProxyWork( bool immediate )
{
	if( !idLib::IsMainThread() || !tr.IsInitialized() || deviceManager == NULL || deviceManager->GetDevice() == NULL )
	{
		return;
	}

	if( immediate && numPortalAreas > 0 )
	{
		const float wantMinArea = Max( 1.0f, r_emissiveLightMinArea.GetFloat() );
		const float wantMaxSpan = Max( 16.0f, r_emissiveLightMaxClusterSpan.GetFloat() );
		const float wantCone = idMath::ClampFloat( 30.0f, 170.0f, r_emissiveLightCone.GetFloat() );
		if( !emissiveProxyLightsBuilt
			|| wantMinArea != emissiveProxyCachedMinArea
			|| wantMaxSpan != emissiveProxyCachedMaxSpan
			|| wantCone != emissiveProxyCachedCone
			|| c_materialFrees != emissiveProxyCachedMaterialFrees )
		{
			emissiveProxyRebuildPendingFrames = 1;
		}
		else if( AreEmissiveProxiesActive() && !emissiveProxyInteractionsBuilt && emissiveProxyLights.Num() > 0 )
		{
			emissiveProxyInteractBuildPending = true;
		}
	}

	if( emissiveProxyRebuildPendingFrames > 0 )
	{
		if( !immediate && --emissiveProxyRebuildPendingFrames > 0 )
		{
			return;
		}
		emissiveProxyRebuildPendingFrames = 0;
		emissiveProxyInteractBuildPending = false;

		BuildEmissiveProxyLights();
		shadowCacheWorldSerial++;

		const bool active = AreEmissiveProxiesActive();
		if( active && ( generateAllInteractionsCalled || interactionTable != NULL || interactionIndex != NULL ) )
		{
			viewDef_t* previousView = tr.viewDef;
			tr.viewDef = NULL;
			vertexCache.BeginStaticSlice();
			nvrhi::CommandListParameters parameters;
			parameters.enableImmediateExecution = false;
			nvrhi::CommandListHandle cmd = deviceManager->GetDevice()->createCommandList( parameters );
			const bool needFullTable = ( lightDefs.Num() > interactionTableHeight || interactionIndex != NULL );
			if( needFullTable )
			{
				BeginInteractionTable();
				for( int i = 0; i < lightDefs.Num(); i++ )
				{
					if( lightDefs[i] != NULL )
					{
						lightDefs[i]->transitionInteractionPending = false;
					}
				}
			}
			cmd->open();
			if( needFullTable )
			{
				for( int i = 0; i < lightDefs.Num(); i++ )
				{
					GenerateInteractionsForLight( i, cmd, false );
				}
			}
			else
			{
				for( int i = 0; i < emissiveProxyLights.Num(); i++ )
				{
					GenerateInteractionsForLight( emissiveProxyLights[i].lightHandle, cmd, false );
				}
			}
			cmd->close();
			deviceManager->GetDevice()->executeCommandList( cmd );
			vertexCache.EndStaticSlice();
			if( needFullTable )
			{
				lazyInteractionCursor = lazyInteractionLights.Num();
				generateAllInteractionsCalled = true;
			}
			tr.viewDef = previousView;
			emissiveProxyInteractionsBuilt = true;
		}
		else
		{
			emissiveProxyInteractionsBuilt = ( emissiveProxyLights.Num() == 0 );
		}
		emissiveProxyLastUpdateFrame = -1;
		emissiveProxyCachedActive = !active;
		return;
	}

	if( emissiveProxyInteractBuildPending )
	{
		emissiveProxyInteractBuildPending = false;
		if( AreEmissiveProxiesActive() && !emissiveProxyInteractionsBuilt && emissiveProxyLights.Num() > 0 )
		{
			if( interactionTable != NULL || interactionIndex != NULL )
			{
				viewDef_t* previousView = tr.viewDef;
				tr.viewDef = NULL;
				vertexCache.BeginStaticSlice();
				nvrhi::CommandListParameters parameters;
				parameters.enableImmediateExecution = false;
				nvrhi::CommandListHandle cmd = deviceManager->GetDevice()->createCommandList( parameters );
				const bool needFullTable = ( lightDefs.Num() > interactionTableHeight || interactionIndex != NULL );
				if( needFullTable )
				{
					BeginInteractionTable();
					for( int i = 0; i < lightDefs.Num(); i++ )
					{
						if( lightDefs[i] != NULL )
						{
							lightDefs[i]->transitionInteractionPending = false;
						}
					}
				}
				cmd->open();
				if( needFullTable )
				{
					for( int i = 0; i < lightDefs.Num(); i++ )
					{
						GenerateInteractionsForLight( i, cmd, false );
					}
				}
				else
				{
					for( int i = 0; i < emissiveProxyLights.Num(); i++ )
					{
						GenerateInteractionsForLight( emissiveProxyLights[i].lightHandle, cmd, false );
					}
				}
				cmd->close();
				deviceManager->GetDevice()->executeCommandList( cmd );
				vertexCache.EndStaticSlice();
				if( needFullTable )
				{
					lazyInteractionCursor = lazyInteractionLights.Num();
					generateAllInteractionsCalled = true;
				}
				tr.viewDef = previousView;
			}
			emissiveProxyInteractionsBuilt = true;
			emissiveProxyLastUpdateFrame = -1;
			emissiveProxyCachedActive = false;
		}
	}
}

/*
=========================
idRenderWorldLocal::UpdateEmissiveProxyLights
=========================
*/
void idRenderWorldLocal::UpdateEmissiveProxyLights( const viewDef_t* viewDef, const renderView_t* fallbackView )
{
	if( numPortalAreas <= 0 )
	{
		return;
	}

	const float wantMinArea = Max( 1.0f, r_emissiveLightMinArea.GetFloat() );
	const float wantMaxSpan = Max( 16.0f, r_emissiveLightMaxClusterSpan.GetFloat() );
	const float wantCone = idMath::ClampFloat( 30.0f, 170.0f, r_emissiveLightCone.GetFloat() );

	const bool structuralChanged = !emissiveProxyLightsBuilt
		|| wantMinArea != emissiveProxyCachedMinArea
		|| wantMaxSpan != emissiveProxyCachedMaxSpan
		|| wantCone != emissiveProxyCachedCone
		|| c_materialFrees != emissiveProxyCachedMaterialFrees;

	if( structuralChanged )
	{
		if( !emissiveProxyLightsBuilt && idLib::IsMainThread() )
		{
			BuildEmissiveProxyLights();
			emissiveProxyLastUpdateFrame = tr.frameCount;
			return;
		}
		if( emissiveProxyRebuildPendingFrames <= 0 )
		{
			emissiveProxyRebuildPendingFrames = 4;
		}
		return;
	}

	if( emissiveProxyLights.Num() == 0 )
	{
		return;
	}

	const int wantMode = r_emissiveLights.GetInteger();
	const bool active = AreEmissiveProxiesActive();
	if( active && !emissiveProxyInteractionsBuilt && emissiveProxyLights.Num() > 0 )
	{
		emissiveProxyInteractBuildPending = true;
	}

	bool isBake = false;
	if( viewDef != NULL )
	{
		for( const viewDef_t* v = viewDef; v != NULL; v = v->superView )
		{
			if( ( v->renderView.rdflags & RDF_IRRADIANCE ) != 0 )
			{
				isBake = true;
				break;
			}
		}
	}
	else if( fallbackView != NULL )
	{
		isBake = ( ( fallbackView->rdflags & RDF_IRRADIANCE ) != 0 );
	}

	const float wantScale = r_emissiveScale.GetFloat();
	const float wantLightScale = Max( R_LightScaleForView( viewDef ), 1e-4f );
	const float wantShadowSoftness = idMath::ClampFloat( 0.4f, 4.0f, r_emissiveLightShadowSoftness.GetFloat() );
	const bool wantSpecular = r_emissiveLightSpecular.GetBool();
	const float wantMaxDist = Max( 64.0f, r_emissiveLightMaxDist.GetFloat() );
	const bool wantVolumetric = r_emissiveLightsVolumetric.GetBool();

	const bool flagsChanged = ( wantShadowSoftness != emissiveProxyCachedShadowSoftness )
		|| ( wantSpecular != emissiveProxyCachedSpecular )
		|| ( wantMaxDist != emissiveProxyCachedMaxDist )
		|| ( wantVolumetric != emissiveProxyCachedVolumetric );

	const bool globalChanged = flagsChanged
		|| ( wantMode != emissiveProxyCachedMode )
		|| ( active != emissiveProxyCachedActive )
		|| ( isBake != emissiveProxyCachedIsBake )
		|| ( wantScale != emissiveProxyCachedScale )
		|| ( wantLightScale != emissiveProxyCachedLightScale )
		|| ( emissivePanelDialSerial != emissiveProxyCachedPanelSerial );

	if( !globalChanged )
	{
		if( !active )
		{
			return;
		}
		if( tr.frameCount == emissiveProxyLastUpdateFrame )
		{
			return;
		}
	}

	emissiveProxyCachedMode = wantMode;
	emissiveProxyCachedActive = active;
	emissiveProxyCachedIsBake = isBake;
	emissiveProxyCachedScale = wantScale;
	emissiveProxyCachedLightScale = wantLightScale;
	emissiveProxyCachedShadowSoftness = wantShadowSoftness;
	emissiveProxyCachedSpecular = wantSpecular;
	emissiveProxyCachedMaxDist = wantMaxDist;
	emissiveProxyCachedVolumetric = wantVolumetric;
	emissiveProxyCachedPanelSerial = emissivePanelDialSerial;
	emissiveProxyLastUpdateFrame = tr.frameCount;

	const renderView_t* evalView = ( viewDef != NULL ) ? &viewDef->renderView : fallbackView;
	const float invLightScale = 1.0f / wantLightScale;

	for( int i = 0; i < emissiveProxyLights.Num(); i++ )
	{
		emissiveProxyLight_t& proxy = emissiveProxyLights[i];
		if( !globalChanged && proxy.materialIsConstant )
		{
			continue;
		}
		if( proxy.lightHandle < 0 || proxy.lightHandle >= lightDefs.Num() )
		{
			continue;
		}
		idRenderLightLocal* light = lightDefs[proxy.lightHandle];
		if( light == NULL )
		{
			continue;
		}

		idVec3 newRGB( 0.0f, 0.0f, 0.0f );
		if( active )
		{
			const idVec3 liveL = EvaluateEmissiveProxyRadiance( proxy, evalView, isBake, false );
			newRGB = liveL * invLightScale;
		}

		const bool wasZero = ( proxy.lastUploadedRGB.x == 0.0f && proxy.lastUploadedRGB.y == 0.0f && proxy.lastUploadedRGB.z == 0.0f );
		const bool isZero = ( newRGB.x == 0.0f && newRGB.y == 0.0f && newRGB.z == 0.0f );
		const bool rgbChanged = ( wasZero != isZero )
			|| ( idMath::Fabs( newRGB.x - proxy.lastUploadedRGB.x ) > 1e-6f )
			|| ( idMath::Fabs( newRGB.y - proxy.lastUploadedRGB.y ) > 1e-6f )
			|| ( idMath::Fabs( newRGB.z - proxy.lastUploadedRGB.z ) > 1e-6f );

		if( !rgbChanged && !flagsChanged )
		{
			continue;
		}

		// Color/flag-only UpdateLightDef (justUpdate = true): never invalidates cached shadows or static interactions
		renderLight_t rl = light->parms;
		rl.shader = light->lightShader;
		rl.shaderParms[0] = newRGB.x;
		rl.shaderParms[1] = newRGB.y;
		rl.shaderParms[2] = newRGB.z;
		rl.noSpecularDiffuseOnly = !wantSpecular;
		rl.volumetricMode = wantVolumetric ? ( byte )LIGHT_VOLUMETRIC_AUTO : ( byte )LIGHT_VOLUMETRIC_NEVER;
		rl.shadowSoftness = wantShadowSoftness;
		rl.maxVisDist = wantMaxDist;

		UpdateLightDef( proxy.lightHandle, &rl );
		proxy.lastUploadedRGB = newRGB;
	}
}
