/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2021 Robert Beckebans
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

#ifndef IMAGE_H_
#define IMAGE_H_

#include <atomic>

enum textureType_t
{
	// RB: renamed to DDT_ to solve conflict with AMD compressonator
	DTT_DISABLED,
	DTT_2D,
	DTT_CUBIC,
	DTT_2D_ARRAY,		// new
	DTT_2D_MULTISAMPLE,	// new
};

/*
================================================
The internal *Texture Format Types*, ::textureFormat_t, are:
================================================
*/
enum textureFormat_t
{
	FMT_NONE,

	//------------------------
	// Standard color image formats
	//------------------------

	FMT_RGBA8,			// 32 bpp
	FMT_XRGB8,			// 32 bpp

	//------------------------
	// Alpha channel only
	//------------------------

	// Alpha ends up being the same as L8A8 in our current implementation, because straight
	// alpha gives 0 for color, but we want 1.
	FMT_ALPHA,

	//------------------------
	// Luminance replicates the value across RGB with a constant A of 255
	// Intensity replicates the value across RGBA
	//------------------------

	FMT_L8A8,			// 16 bpp
	FMT_LUM8,			//  8 bpp
	FMT_INT8,			//  8 bpp

	//------------------------
	// Compressed texture formats
	//------------------------

	FMT_DXT1,			// 4 bpp
	FMT_DXT5,			// 8 bpp

	//------------------------
	// Depth buffer formats
	//------------------------

	FMT_DEPTH,			// 24 bpp

	//------------------------
	//
	//------------------------

	FMT_X16,			// 16 bpp
	FMT_Y16_X16,		// 32 bpp
	FMT_RGB565,			// 16 bpp

	// ^-- used in BFG edition, don't change above for original .bimage compatibility

	FMT_ETC1_RGB8_OES,	// 4 bpp
	FMT_SHADOW_ARRAY,	// 32 bpp * 6
	FMT_RG16F,			// 32 bpp
	FMT_RGBA16F,		// 64 bpp
	FMT_RGBA32F,		// 128 bpp
	FMT_R32F,			// 32 bpp
	FMT_R11G11B10F,		// 32 bpp

	// ^-- used up until RBDOOM-3-BFG 1.5 == BIMAGE_VERSION_BFG

	FMT_BC6H,			// 8 bpp
	FMT_BC7,			// 8 bpp

	// ^-- introduced with RBDOOM-3-BFG 1.6 >= BIMAGE_VERSION_BC6

	//------------------------
	// Render targets only
	//------------------------

	FMT_R8F,			// 8 bpp, RT only
	FMT_DEPTH_STENCIL,  // 32 bpp, RT only
	FMT_RGBA16S,		// 64 bpp, RT only
	FMT_BC7_SRGB,		// 8 bpp
	FMT_SRGBA8,			// 32 bpp hardware-sRGB RGBA8 (Sink Render Bridge live diffuse overrides)
};

ID_INLINE bool R_IsHardwareSrgbFormat( textureFormat_t format )
{
	return format == FMT_BC7_SRGB || format == FMT_SRGBA8;
}

int BitsForFormat( textureFormat_t format );
int GetRowPitch( const textureFormat_t& format, int width );

/*
================================================
DXT5 color formats
================================================
*/
enum textureColor_t
{
	CFM_DEFAULT,			// RGBA
	CFM_NORMAL_DXT5,		// XY format and use the fast DXT5 compressor
	CFM_YCOCG_DXT5,			// convert RGBA to CoCg_Y format
	CFM_GREEN_ALPHA,		// Copy the alpha channel to green
	// ---- TRACK J ( WP-J12 ) ----
	CFM_NORMAL_DXT5_NV,		// a CFM_NORMAL_DXT5 side file ( _nv ) whose red endpoints hold the normal variance its mips lost
	// ---- END TRACK J ----
};

/*
================================================
idImageOpts hold parameters for texture operations.
================================================
*/
class idImageOpts
{
public:
	idImageOpts();

	bool	operator==( const idImageOpts& opts );

	//---------------------------------------------------
	// these determine the physical memory size and layout
	//---------------------------------------------------

	textureType_t		textureType;
	textureFormat_t		format;
	textureColor_t		colorFormat;
	uint				samples;
	int					width;
	int					height;			// not needed for cube maps
	int					numLevels;		// if 0, will be 1 for NEAREST / LINEAR filters, otherwise based on size
	bool				gammaMips;		// if true, mips will be generated with gamma correction
	bool				readback;		// 360 specific - cpu reads back from this texture, so allocate with cached memory
	bool				isRenderTarget;
	bool				isUAV;
	// ---- MS ( M-name ) ----
	byte				coverageThreshold;	// M3: quantised constant alphaTest threshold (0 = off / expression)
	bool				mipFilter;			// true when resolved under image_mipFilter != 0
	// ---- END MS ----
	// ---- WP-RR11: dynamic R8_UNORM 2D-array atlas support (in-memory only, 0 .bimage change) ----
	int					arraySize;			// slice count for DTT_2D_ARRAY (0 = default 6 for shadow arrays)
	bool				isDynamic;			// ShaderResource initialState + keepInitialState for frequent SubImageUpload
	// ---- END WP-RR11 ----
};

/*
========================
idImageOpts::idImageOpts
========================
*/
ID_INLINE idImageOpts::idImageOpts()
{
	// ---- MS ( M3 ) ----
	memset( this, 0, sizeof( *this ) );
	// ---- END MS ----
	format			= FMT_NONE;
	colorFormat		= CFM_DEFAULT;
	samples			= 1;
	width			= 0;
	height			= 0;
	numLevels		= 0;
	textureType		= DTT_2D;
	gammaMips		= false;
	readback		= false;
	isRenderTarget	= false;
	isUAV			= false;
	arraySize		= 0;
	isDynamic		= false;
}

/*
========================
idImageOpts::operator==
========================
*/
ID_INLINE bool idImageOpts::operator==( const idImageOpts& opts )
{
	return ( memcmp( this, &opts, sizeof( *this ) ) == 0 );
}

/*
====================================================================

IMAGE

idImage have a one to one correspondance with GL/DX/GCM textures.

No texture is ever used that does not have a corresponding idImage.

====================================================================
*/

static const int	MAX_TEXTURE_LEVELS = 14;

// How is this texture used?  Determines the storage and color format
// NOTE: be very careful when editing these because it might break older .bimage files or the lookup name
// Only add new entries at the bottom
typedef enum
{
	TD_SPECULAR,			// may be compressed, and always zeros the alpha channel
	TD_DIFFUSE,				// may be compressed
	TD_DEFAULT,				// generic RGBA texture (particles, etc...)
	TD_BUMP,				// may be compressed with 8 bit lookup
	TD_FONT,				// Font image
	TD_LIGHT,				// Light image
	TD_LOOKUP_TABLE_MONO,	// Mono lookup table (including alpha)
	TD_LOOKUP_TABLE_ALPHA,	// Alpha lookup table with a white color channel
	TD_LOOKUP_TABLE_RGB1,	// RGB lookup table with a solid white alpha
	TD_LOOKUP_TABLE_RGBA,	// RGBA lookup table
	TD_COVERAGE,			// coverage map for fill depth pass when YCoCG is used
	TD_DEPTH,				// depth buffer copy for motion blur
	// RB begin
	TD_SPECULAR_PBR_RMAO,	// may be compressed, and always zeros the alpha channel, linear RGB R = roughness, G = metal, B = ambient occlusion
	TD_SPECULAR_PBR_RMAOD,	// may be compressed, alpha channel contains displacement map
	TD_HIGHQUALITY_CUBE,	// motorsep - Uncompressed cubemap texture (RGB colorspace)
	TD_LOWQUALITY_CUBE,		// motorsep - REMOVED
	TD_SHADOW_ARRAY,		// 2D depth buffer array for shadow mapping
	TD_RG16F,				// BRDF lookup table
	TD_RGBA16F,				// RT = render target format only, not written to disk
	TD_RGBA16S,				// RT only
	TD_RGBA32F,				// RT only
	TD_HDR_LIGHTPROBE,		// RB: 2D HDR octahedron probes stored as R11G11B10F in v1.3 - v1.5 and BC6 now
	// ^-- used up until RBDOOM-3-BFG 1.5
	TD_HDRI,				// RB: R11G11B10F or BC6
	// RB end
	TD_R32F,				// RT only
	TD_R8F,					// SP: RT only, added for ambient occlusion
	TD_LDR,					// SP: RT only, added for SRGB render target when tonemapping
	TD_DEPTH_STENCIL,       // SP: RT only, depth buffer and stencil buffer
	TD_R11G11B10F,			// TRACK J ( WP-J29 ): RT and UAV only, the light sets' live atlas in its packed test form ( r_lightSetsFormat 1 )
	TD_DIFFUSE_SLOT,		// WP-BC7-SLOTS ( value 28 ): TD_DIFFUSE whose material carries diffuseSlot tint/wear/retroreflective;
							// BC7_UNORM_SRGB like TD_DIFFUSE, but 4-channel BC7 keeping the linear .a mask ( own #__2800 .bimage name )
} textureUsage_t;

// NOTE: be very careful when editing these because it might break older .bimage files or the lookup name
// Only add new entries at the bottom
typedef enum
{
	CF_2D,			// not a cube map
	CF_NATIVE,		// _px, _nx, _py, etc, directly sent to GL
	CF_CAMERA,		// _forward, _back, etc, rotated and flipped as needed before sending to GL
	CF_PANORAMA,	// RB: latlong encoded HDRI panorama typically used by Substance or Blender
	CF_2D_ARRAY,	// not a cube map but not a single 2d texture either
	CF_2D_PACKED_MIPCHAIN, // usually 2d but can be an octahedron, packed mipmaps into single 2d texture atlas and limited to dim^2
	// ^-- used up until RBDOOM-3-BFG 1.3
	CF_SINGLE,      // SP: A single texture cubemap. All six sides in one image.
	CF_QUAKE1,		// RB: _ft, _bk, etc, rotated and flipped as needed before sending to GL
	CF_NATIVE_HDR,	// HDR float cube

} cubeFiles_t;

typedef void ( *ImageGeneratorFunction )( idImage* image, nvrhi::ICommandList* commandList );

#include "BinaryImage.h"

// ---- MS ( M-name ) ----
extern idCVar image_mipFilter;
extern idCVar image_highPrecisionNormals;

ID_INLINE bool R_UseMipFilterFor2D( textureUsage_t usage, cubeFiles_t cubeFiles, textureFilter_t filter )
{
	return ( image_mipFilter.GetInteger() != 0 )
		   && ( cubeFiles == CF_2D )
		   && ( filter != TF_LINEAR && filter != TF_NEAREST )
		   && ( usage != TD_FONT && usage != TD_HDR_LIGHTPROBE && usage != TD_HDRI );
}
// ---- END MS ----

// ---- TRACK J ( WP-J12 ) ----
extern idCVar image_normalVariance;		// NormalVariance.cpp, the engine's only: rbdmap neither defines nor reads it
// ---- END TRACK J ----

#if !defined( DMAP )
struct idImagePendingUpload;
struct nvBaseFile_t;
#endif

#define	MAX_IMAGE_NAME	256

class idImage
{
	friend class Framebuffer;

public:
	idImage( const char* name );
	~idImage();

	const char* 	GetName() const
	{
		return imgName;
	}

	// Makes this image active on the current texture unit.
	// automatically enables or disables cube mapping
	// May perform file loading if the image was not preloaded.
	void		Bind();

	// RB begin
	void		GenerateShadowArray( int width, int height, textureFilter_t filter, textureRepeat_t repeat, textureUsage_t usage, nvrhi::ICommandList* commandList );
	// RB end

	void		CopyFramebuffer( int x, int y, int width, int height );
	void		CopyDepthbuffer( int x, int y, int width, int height );

	void		UploadScratch( const byte* pic, int width, int height, nvrhi::ICommandList* commandList );
	void		UploadLiveOverrideRGBA8( const byte* rgba8, int width, int height, nvrhi::ICommandList* commandList );
	void		PurgeForReload();

	// estimates size of the GL image based on dimensions and storage type
	int			StorageSize() const;

	// print a one line summary of the image
	void		Print() const;

	// check for changed timestamp on disk and reload if necessary
	void		Reload( bool force, nvrhi::ICommandList* commandList );

	void		AddReference()
	{
		refCount++;
	};

	void		MakeDefault( nvrhi::ICommandList* commandList );	// fill with a grid pattern

	const idImageOpts& 	GetOpts() const
	{
		return opts;
	}
	int			GetUploadWidth() const
	{
		return opts.width;
	}
	int			GetUploadHeight() const
	{
		return opts.height;
	}

	idVec2i		GetUploadResolution() const
	{
		return idVec2i( opts.width, opts.height );
	}

	void		SetReferencedOutsideLevelLoad()
	{
		referencedOutsideLevelLoad = true;
	}
	void		SetReferencedInsideLevelLoad()
	{
		levelLoadReferenced = true;
	}

	void		ActuallyLoadImage( bool fromBackEnd, nvrhi::ICommandList* commandList );

	// Adds the image to the list of images to load on the main thread to the gpu.
	void		DeferredLoadImage();

	// Removes the image from the list of images to load on the main thread to the gpu.
	void		DeferredPurgeImage();

	//---------------------------------------------
	// Platform specific implementations
	//---------------------------------------------

#if defined( USE_AMD_ALLOCATOR )
	static void	EmptyGarbage();
#endif
	static void	ClearSubImageUploadCache();

	void		AllocImage( const idImageOpts& imgOpts, textureFilter_t filter, textureRepeat_t repeat );

	// Deletes the texture object, but leaves the structure so it can be reloaded
	// or resized.
	void		PurgeImage();

	// z is 0 for 2D textures, 0 - 5 for cube maps, and 0 - uploadDepth for 3D textures. Only
	// one plane at a time of 3D textures can be uploaded. The data is assumed to be correct for
	// the format, either bytes, halfFloats, floats, or DXT compressed. The data is assumed to
	// be in OpenGL RGBA format, the consoles may have to reorganize. pixelPitch is only needed
	// when updating from a source subrect. Width, height, and dest* are always in pixels, so
	// they must be a multiple of four for dxt data.
	void		SubImageUpload( int mipLevel, int destX, int destY, int destZ,
								int width, int height, const void* data,
								nvrhi::ICommandList* commandList,
								int pixelPitch = 0 );

	// some scratch images are dynamically resized based on the display window size.  This
	// simply purges the image and recreates it if the sizes are different, so it should not be
	// done under any normal circumstances, and probably not at all on consoles.
	void		Resize( int width, int height );

	bool		IsCompressed() const
	{
		return ( opts.format == FMT_DXT1 || opts.format == FMT_DXT5 || opts.format == FMT_BC6H || opts.format == FMT_BC7 || opts.format == FMT_BC7_SRGB );
	}

	textureUsage_t GetUsage() const
	{
		return usage;
	}
	// WP-BC7-SLOTS: sampler / cube state, so a material can re-request the same picture under another usage
	textureFilter_t GetFilter() const
	{
		return filter;
	}
	textureRepeat_t GetRepeat() const
	{
		return repeat;
	}
	cubeFiles_t GetCubeFiles() const
	{
		return cubeFiles;
	}
	bool		IsSlotFallbackBaseColor() const
	{
		return slotFallbackBaseColor;
	}
	bool		IsSlotWarnedNoAlpha() const
	{
		return slotWarnedNoAlpha;
	}
	void		MarkSlotWarnedNoAlpha()
	{
		slotWarnedNoAlpha = true;
	}
	void		SetUsage( textureUsage_t u )
	{
		usage = u;
	}

	// Wait-free CPU bounce average (packed bits: 63 = valid, 0..29 = raw 3x10-bit, 30..59 = linear 3x10-bit)
	void		SetBounceAverage( const idVec3& avgRaw, const idVec3& avgLinear )
	{
		uint64 packed = ( 1ULL << 63 );
		for( int c = 0; c < 3; c++ )
		{
			const float vr = ( avgRaw[c] > 0.0f ) ? ( ( avgRaw[c] < 1.0f ) ? avgRaw[c] : 1.0f ) : 0.0f;
			const float vl = ( avgLinear[c] > 0.0f ) ? ( ( avgLinear[c] < 1.0f ) ? avgLinear[c] : 1.0f ) : 0.0f;
			const uint64 qr = ( uint64 )idMath::Ftoi( vr * 1023.0f + 0.5f ) & 1023ULL;
			const uint64 ql = ( uint64 )idMath::Ftoi( vl * 1023.0f + 0.5f ) & 1023ULL;
			packed |= ( qr << ( c * 10 ) );
			packed |= ( ql << ( 30 + c * 10 ) );
		}
		bounceAveragePacked.store( packed, std::memory_order_release );
	}
	void		ClearBounceAverage()
	{
		bounceAveragePacked.store( 0ULL, std::memory_order_release );
	}
	bool		GetBounceAverage( idVec3& avgRaw ) const
	{
		const uint64 packed = bounceAveragePacked.load( std::memory_order_acquire );
		if( ( packed & ( 1ULL << 63 ) ) == 0 )
		{
			return false;
		}
		for( int c = 0; c < 3; c++ )
		{
			avgRaw[c] = ( float )( ( packed >> ( c * 10 ) ) & 1023ULL ) * ( 1.0f / 1023.0f );
		}
		return true;
	}
	bool		GetBounceAverageLinear( idVec3& avgLinear ) const
	{
		const uint64 packed = bounceAveragePacked.load( std::memory_order_acquire );
		if( ( packed & ( 1ULL << 63 ) ) == 0 )
		{
			return false;
		}
		for( int c = 0; c < 3; c++ )
		{
			avgLinear[c] = ( float )( ( packed >> ( 30 + c * 10 ) ) & 1023ULL ) * ( 1.0f / 1023.0f );
		}
		return true;
	}
	void		BounceKeepLevel( const byte* pic, int width, int height );

	// ---- TRACK J ( WP-J12 ) ----
	// its base was uploaded on the backend's first bind, which never bakes: the next level load, or reloadImages, makes
	// its _nv side file on the main thread ( normalVarianceProbe loaded counts these )
	bool		NormalVarianceWanted() const
	{
		return normalVarianceWanted;
	}
	// WP-J12c: uploaded from a packed base, whose red and blue the shaders read only with the setting on: no reload either way
	bool		NormalVariancePacked() const
	{
		return normalVariancePacked;
	}
	// review fix F6: that packed base's trailer CRC was checked ( a load with the setting on ); unchecked ones are purged at
	// the next level load after the setting turns on, and checked then
	bool		NormalVariancePackedChecked() const
	{
		return normalVariancePackedChecked;
	}
	// review fix F2: converted plain on a load that may not write a packed base ( no command list, or the backend's first
	// bind ); the next level load packs it in place, with the setting on or off
	bool		NormalVariancePackOwed() const
	{
		return normalVariancePackOwed;
	}
	// review fix F4: a pack in place failed this session; the image takes its side file from then on
	bool		NormalVariancePackFailed() const
	{
		return normalVariancePackFailed;
	}
	bool		IsHighPrecisionNormal() const
	{
		return highPrecisionNormalOn;
	}
	// ---- END TRACK J ----

	bool				IsLoaded() const;

	// Creates a sampler for this texture to use in the shader.
	void				CreateSampler();

	// RB
	bool				IsDefaulted() const
	{
		return defaulted.load( std::memory_order_acquire );
	}

	//puncho - P2b.0.2: GetMapBytes' generated kind
	bool				IsGenerated() const
	{
		return generatorFunction != NULL;
	}

	// ---- MS ( M-name ) ----
	static void	GetGeneratedName( idStr& _name, const textureUsage_t& _usage, const cubeFiles_t& _cube, int _mipFilter = 0, byte _coverageThreshold = 0 );
	static void	GetGeneratedName( idStr& _name, const textureUsage_t& _usage, const cubeFiles_t& _cube, int _mipFilter, byte _coverageThreshold, bool _highPrecisionNormal );
	// ---- END MS ----

	// used by callback functions to specify the actual data
	// data goes from the bottom to the top line of the image, as OpenGL expects it
	// These perform an implicit Bind() on the current texture unit
	// FIXME: should we implement cinematics this way, instead of with explicit calls?
	void		GenerateImage( const byte* pic,
							   int width, int height,
							   textureFilter_t filter,
							   textureRepeat_t repeat,
							   textureUsage_t usage,
							   nvrhi::ICommandList* commandList,
							   bool isRenderTarget = false,
							   bool isUAV = false,
							   uint sampleCount = 1,
							   cubeFiles_t cubeFiles = CF_2D );

	void		GenerateCubeImage( const byte* pic[6], int size,
								   textureFilter_t filter, textureUsage_t usage, nvrhi::ICommandList* commandList );

	void		SetTexParameters();	// update aniso and trilinear

	// DG: added for imgui integration (to be used with ImGui::Image() etc)
	void*		GetImGuiTextureID()
	{
		return nullptr;
	}
	// DG end

	nvrhi::TextureHandle GetTextureHandle()
	{
		return texture;
	}

	void*		GetTextureID()
	{
		return ( void* )texture.Get();
	}

	void* GetSampler( SamplerCache& samplerCache );

	void* GetSampler( nvrhi::IDevice* device )
	{
		if( !sampler )
		{
			sampler = device->createSampler( samplerDesc );
		}

		return ( void* )sampler;
	}

	nvrhi::SamplerDesc* GetSamplerDesc()
	{
		return &samplerDesc;
	}

	void SetSampler( nvrhi::SamplerHandle _sampler )
	{
		sampler = _sampler;
	}

private:
	friend class idImageManager;

	void				DeriveOpts();
	void				AllocImage();
	void				SetSamplerState( textureFilter_t tf, textureRepeat_t tr );

	// ---- TRACK J ( WP-J12 ) ----
	// true when the loaded image no longer matches image_mipFilter or image_normalVariance, or waits for its normal-variance
	// side file; a changed mip filter also clears the format and level count the next load derives. idImage::Reload and
	// idImageManager::BeginLevelLoad reload such an image
	bool				PrepareSettingsReload();
	// ---- END TRACK J ----

#if !defined( DMAP )
	bool				FreePendingUpload();
	bool				RotateScratchTexture();
	void				UploadBinaryImage( bool fromBackEnd, nvrhi::ICommandList* commandList,
										   const idBinaryImage& im, const idBinaryImage& packed, bool packedBaked,
										   const nvBaseFile_t& baseFile, const char* generatedName,
										   bool hasSource, bool loadedSlotFallback );
#endif

	// parameters that define this image
	idStr					imgName;			// game path, including extension (except for cube maps), may be an image program
	cubeFiles_t				cubeFiles;			// If this is a cube map, and if so, what kind
	int						cubeMapSize;
	ImageGeneratorFunction	generatorFunction;	// NULL for files
	textureUsage_t			usage;				// Used to determine the type of compression to use
	idImageOpts				opts;				// Parameters that determine the storage method

	// Sampler settings
	textureFilter_t		filter;
	textureRepeat_t		repeat;

	std::atomic<bool>	isLoaded { false };
	bool				referencedOutsideLevelLoad;
	bool				levelLoadReferenced;	// for determining if it needs to be purged
	int					lastUseLoad = 0;
	// ---- TRACK J ( WP-J12 ) ----
	bool				normalVarianceOn = false;		// image_normalVariance at its last upload
	bool				highPrecisionNormalOn = false;	// image_highPrecisionNormals at its last upload
	bool				normalVarianceWanted = false;	// that upload took the base: the backend found no matching side file
	bool				normalVariancePacked = false;	// WP-J12c: that upload took a packed base ( plain, side file, packed )
	bool				normalVariancePackedChecked = false;	// review fix F6: and its trailer's CRC was checked
	bool				normalVariancePackOwed = false;		// review fix F2: converted plain where packing may not write
	bool				normalVariancePackFailed = false;	// review fix F4: a pack in place failed this session
	bool				reloadAtLevelLoad = false;		// purged by BeginLevelLoad for a setting, loaded again by LoadLevelImages
	// ---- END TRACK J ----
	bool				slotFallbackBaseColor = false;	// WP-BC7-SLOTS: loaded via #__0100 retail fallback ( no guaranteed slot .a )
	bool				slotWarnedNoAlpha = false;		// WP-BC7-SLOTS: YCoCg / fallback diffuseSlot warning already emitted
	std::atomic<uint64>	bounceAveragePacked { 0 };
#if !defined( DMAP )
	std::atomic<idImagePendingUpload*>	pendingUpload { nullptr };
	std::atomic<bool>	commandListUploading { false };
#endif
	std::atomic<bool>	defaulted { false };				// true if the default image was generated because a file couldn't be loaded
	ID_TIME_T			sourceFileTime;			// the most recent of all images used in creation, for reloadImages command
	ID_TIME_T			binaryFileTime;			// the time stamp of the binary file

	int					refCount;				// overall ref count

	static const uint32 TEXTURE_NOT_LOADED = 0xFFFFFFFF;

	nvrhi::TextureHandle	texture;
#if !defined( DMAP )
	nvrhi::TextureHandle	scratchRingTextures[ NUM_FRAME_DATA ];
	int						scratchRingIndex = 0;
	int						scratchRingLastFrame = -1;
#endif
	nvrhi::SamplerHandle	sampler;
	nvrhi::SamplerDesc		samplerDesc;

#if defined( USE_AMD_ALLOCATOR )
	VkImage					image;
	VmaAllocation			allocation;

	static int						garbageIndex;
	static idList< VkImage >		imageGarbage[ NUM_FRAME_DATA ];
	static idList< VmaAllocation >	allocationGarbage[ NUM_FRAME_DATA ];
#endif
};

// data is RGBA
void	LoadSTB_RGBA8( const char* name, byte** pic, int* width, int* height, ID_TIME_T* timestamp );

void	LoadTGA( const char* name, byte** pic, int* width, int* height, ID_TIME_T* timestamp );
void	R_WriteTGA( const char* filename, const byte* data, int width, int height, bool flipVertical = false, const char* basePath = "fs_savepath" );
// data is in top-to-bottom raster order unless flipVertical is set

// RB begin
void	R_WritePNG( const char* filename, const byte* data, int bytesPerPixel, int width, int height, const char* basePath = "fs_savepath" );
void	R_WriteEXR( const char* filename, const void* data, int channelsPerPixel, int width, int height, const char* basePath = "fs_savepath" );
// RB end

class idImageManager
{
	friend class idImage;

public:

	idImageManager()
	{
		insideLevelLoad = false;
		preloadingMapImages = false;
		cacheImages = false;
		commandList = nullptr;
		cacheImagesForce = false;
		cacheBakeOutcome = CACHE_BAKE_UP_TO_DATE;
		cacheBakeNvPacked = false;
	}

	enum cacheBakeOutcome_t
	{
		CACHE_BAKE_UP_TO_DATE = 0,
		CACHE_BAKE_BAKED = 1,
		CACHE_BAKE_MISSING = 2,
		CACHE_BAKE_FAILED = 3
	};

	void TouchImage( idImage* image );
	void PurgeUnusedLevelCache();
	void				Init();
	void				Shutdown();

	// If the exact combination of parameters has been asked for already, an existing
	// image will be returned, otherwise a new image will be created.
	// Be careful not to use the same image file with different filter / repeat / etc parameters
	// if possible, because it will cause a second copy to be loaded.
	// If the load fails for any reason, the image will be filled in with the default
	// grid pattern.
	// Will automatically execute image programs if needed.
	// ---- MS ( M3 ) ----
	idImage* 			ImageFromFile( const char* name,
									   textureFilter_t filter, textureRepeat_t repeat, textureUsage_t usage, cubeFiles_t cubeMap = CF_2D, int cubeMapSize = 0, byte coverageThreshold = 0 );
	// ---- END MS ----

	// look for a loaded image, whatever the parameters
	idImage* 			GetImage( const char* name ) const;

	// look for a loaded image, whatever the parameters
	idImage* 			GetImageWithParameters( const char* name, textureFilter_t filter, textureRepeat_t repeat, textureUsage_t usage, cubeFiles_t cubeMap ) const;

	// The callback will be issued immediately, and later if images are reloaded or vid_restart
	// The callback function should call one of the idImage::Generate* functions to fill in the data
	idImage* 			ImageFromFunction( const char* name, ImageGeneratorFunction generatorFunction );

	// scratch images are for internal renderer use.  ScratchImage names should always begin with an underscore
	idImage* 			ScratchImage( const char* name, idImageOpts* imgOpts, textureFilter_t filter, textureRepeat_t repeat, textureUsage_t usage );

	// These images are for internal renderer use.  Names should start with "_".
	idImage* 			ScratchImage( const char* name, const idImageOpts& opts );

	// purges all the images before a vid_restart
	void				PurgeAllImages();

	// reloads all apropriate images after a vid_restart
	void				ReloadImages( bool all, nvrhi::ICommandList* commandList );

	// Called only by renderSystem::BeginLevelLoad
	void				BeginLevelLoad();

	// Called only by renderSystem::EndLevelLoad
	void				EndLevelLoad();

	void				Preload( const idPreloadManifest& manifest, const bool& mapPreload );

	// Loads unloaded level images
	int					LoadLevelImages( bool pacifier );

	void				PrintMemInfo( MemInfo_t* mi );

	void				LoadDeferredImages( nvrhi::ICommandList* commandList = nullptr );

	// built-in images
	void				CreateIntrinsicImages();
	idImage* 			defaultImage;
	idImage* 			flatNormalMap;				// 128 128 255 in all pixels
	idImage* 			alphaNotchImage;			// 2x1 texture with just 1110 and 1111 with point sampling
	idImage* 			whiteImage;					// full of 0xff
	idImage* 			blackImage;					// full of 0x00
	idImage* 			blackDiffuseImage;			// full of 0x00
	idImage* 			cyanImage;					// cyan
	idImage* 			redClayImage;				// dark red
	idImage* 			noFalloffImage;				// all 255, but zero clamped
	idImage* 			fogImage;					// increasing alpha is denser fog
	idImage* 			fogEnterImage;				// adjust fogImage alpha based on terminator plane
	// RB begin
	idImage*			shadowAtlasImage;			// 8192 * 8192 for clustered forward shading
	// ---- TRACK S: the shadow cache images ( D45 ) ----
	idImage*			shadowCacheAtlasImage;			// r_shadowCacheSize ^ 2, D32: the static maps of local lights ( S2b )
	idImage*			shadowCacheCascadeImage[5];		// one static map per sun cascade, shadowMapResolutions[0] ^ 2, D32
	// ---- END TRACK S ----
	idImage*			shadowImage[5];
	idImage*			jitterImage1;				// shadow jitter
	idImage*			jitterImage4;
	idImage*			jitterImage16;
	idImage*			grainImage1;
	idImage*			randomImage256;
	idImage*			blueNoiseImage256;
	idImage*			woundCutoutMaskImage;			// WP-RR10: procedural 256x256 radial splatter heightfield for ellipsoid gore cutouts
	idImage*			worldSplatDetailImage;			// WP-RR11: 256x256 tileable organic edge breakup + micro-fleck detail mask
	idImage*			currentRenderHDRImage;
	idImage*			ldrImage;						// tonemapped result which can be used for further post processing
	idImage*			taaMotionVectorsImage;			// motion vectors for TAA projection
	idImage*			taaResolvedImage;
	idImage*			glowMaskImage;					// WP-J21: the bloom's gate, RG16F at the frame's size: what the emitting stages drew ( their luminance ) in the main view
	idImage*			taaFeedback1Image;
	idImage*			taaFeedback2Image;
	idImage*			envprobeHDRImage;
	idImage*			envprobeDepthImage;
	idImage*			heatmap5Image;
	idImage*			heatmap7Image;
	// ---- TRACK J ( WP-J32 ): SMAA's _smaaInput, _smaaArea, _smaaSearch and _smaaEdges removed ( plan row 367 ); _smaaBlend
	// stays, name and all, the owner's "Only the image": the filmic and CRT passes copy the LDR picture into it ----
	idImage*			smaaBlendImage;
	// ---- END TRACK J ----
	idImage*			gbufferNormalsRoughnessImage;	// cheap G-Buffer replacement, holds normals and surface roughness
	idImage*			ambientOcclusionImage[1];		// _ao0: the ambient occlusion term the lit passes read ( GTAO writes it; the second image was the removed SSAO's blur )
	idImage*			gtaoMaskImage;					// GTAO ( 2026-12-03 ): r the pixels that receive no occlusion, g those that cast none; drawn only in a frame that excludes a surface
	idImage*			hierarchicalZbufferImage;		// zbuffer with mip maps to accelerate screen space ray tracing
	idImage*			imguiFontImage;

	idImage* 			chromeSpecImage;				// only for the PBR color checker chart
	idImage* 			plasticSpecImage;				// only for the PBR color checker chart
	idImage*			defaultRmaoImage;				// PBR-only safe fallback: R=255 (roughness=1.0), G=0 (metallic=0.0), B=255 (AO=1.0), A=128 (neutral height)
	idImage*			brdfLutImage;
	idImage*			defaultUACIrradianceCube;
	idImage*			defaultUACRadianceCube;
	// RB end
	idImage* 			scratchImage;
	idImage* 			scratchImage2;
	idImage* 			accumImage;
	idImage* 			currentRenderImage;				// for 3D scene SS_POST_PROCESS shaders for effects like heatHaze, in HDR now
	idImage* 			currentDepthImage;				// for motion blur, SSAO and everything that requires depth to world pos reconstruction
	idImage* 			originalCurrentRenderImage;		// currentRenderImage before any changes for stereo rendering
	idImage* 			loadingIconImage;				// loading icon must exist always
	idImage* 			hellLoadingIconImage;			// loading icon must exist always
	idImage*			guiEdit;						// SP: GUI editor image
	idImage*			guiEditDepthStencilImage;		// SP: Gui-editor image depth-stencil

	//--------------------------------------------------------

	idImage* 			AllocImage( const char* name );
	idImage* 			AllocStandaloneImage( const char* name );

	bool				ExcludePreloadImage( const char* name );

	idList<idImage*, TAG_IDLIB_LIST_IMAGE>	images;
private:
	idHashIndex								imageHash;

	static void			CacheGlobalIlluminationData_f( const idCmdArgs& args ); // RB
	static void			CacheMaterialImages_f( const idCmdArgs& args );
	static void			R_ListImages_f( const idCmdArgs& args );

	// Transient list of images to load on the main thread to the gpu. Freed after images are loaded.
	idList<idImage*, TAG_IDLIB_LIST_IMAGE>	imagesToLoad;

	bool									insideLevelLoad;			// don't actually load images now
	bool									preloadingMapImages;		// unless this is set
	bool									cacheImages;				// similar to preload but surpresses prints

	nvrhi::CommandListHandle				commandList;

	bool									cacheImagesForce;			// force-rebinarize from source during cacheMaterialImages
	cacheBakeOutcome_t						cacheBakeOutcome;			// outcome of last ActuallyLoadImage during cacheMaterialImages
	bool									cacheBakeNvPacked;			// last ActuallyLoadImage during cacheMaterialImages has packed NV trailer
};

extern idImageManager*	globalImages;		// pointer to global list for the rest of the system

/*
====================================================================

IMAGEPROCESS

FIXME: make an "imageBlock" type to hold byte*,width,height?
====================================================================
*/

byte* R_Dropsample( const byte* in, int inwidth, int inheight, int outwidth, int outheight );
byte* R_ResampleTexture( const byte* in, int inwidth, int inheight, int outwidth, int outheight );
byte* R_MipMapWithAlphaSpecularity( const byte* in, int width, int height );
byte* R_MipMapWithGamma( const byte* in, int width, int height );
byte* R_MipMap( const byte* in, int width, int height );
byte* R_MipMapR11G11B10F( const byte* in, int width, int height );
// ---- MS ( M1 ) ----
byte* R_MipMap_M1( const byte* in, int width, int height );
byte* R_MipMapWithGamma_M1( const byte* in, int width, int height );
byte* R_MipMapRMAO_M1( const byte* in, int width, int height );
// ---- END MS ----
// ---- MS ( M3 ) ----
void R_ScaleAlphaForCoverage_M1( byte* pic, int width, int height, byte threshold, float targetCoverage );
// ---- END MS ----
// ---- MS ( M4 ) ----
byte* R_MipMapKaiser_M1( const byte* src, int srcWidth, int srcHeight, int dstWidth, int dstHeight, textureRepeat_t repeat );
// ---- END MS ----

// these operate in-place on the provided pixels
void R_BlendOverTexture( byte* data, int pixelCount, const byte blend[4] );
void R_HorizontalFlip( byte* data, int width, int height );
void R_VerticalFlip( byte* data, int width, int height );
void R_VerticalFlipRGB16F( byte* data, int width, int height );
void R_RotatePic( byte* data, int width );
void R_ApplyCubeMapTransforms( int i, byte* data, int size );
// SP begin
// This method takes in a cubemap from a single image. Depending on the side (0-5),
// the image will be extracted from data and returned. The dimensions will be size x size.
byte* R_GenerateCubeMapSideFromSingleImage( const byte* in, int srcWidth, int srcHeight, int size, int side );
// SP end
// RB
byte* R_GenerateCubeMapSideFromPanoramaImage( const byte* in, int srcWidth, int srcHeight, int size, int side );

idVec4 R_CalculateMipRect( uint dimensions, uint mip );
int R_CalculateUsedAtlasPixels( int dimensions );

/*
====================================================================

IMAGEFILES

====================================================================
*/

// RB: added texture usage for PBR _rmao[d] HACK
void R_LoadImage( const char* name, byte** pic, int* width, int* height, ID_TIME_T* timestamp, bool makePowerOf2, textureUsage_t* usage );

// pic is in top to bottom raster format
bool R_LoadCubeImages( const char* cname, cubeFiles_t extensions, byte* pic[6], int* size, ID_TIME_T* timestamp, int cubeMapSize = 0 );

/*
====================================================================

IMAGEPROGRAM

====================================================================
*/

void R_LoadImageProgram( const char* name, byte** pic, int* width, int* height, ID_TIME_T* timestamp, textureUsage_t* usage = NULL );
const char* R_ParsePastImageProgram( idLexer& src );

#endif
