/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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
#ifndef __BINARYIMAGE_H__
#define __BINARYIMAGE_H__

#include "BinaryImageData.h"

// ---- TRACK J ( the reviews of 2026-12-01, Neon 1 ) ----
// the normal-variance bake's progress, for a caller that shows the load pacifier: called on the bake's own thread about
// once a row of blocks, with the level being made ( 1-based ), the level count and the share of the bake done ( 0 to 1 ).
// The bake calls nothing when it is NULL and never reaches the pacifier itself
typedef void ( *nvBakeProgressFn_t )( int level, int numLevels, float done );
// ---- END TRACK J ----

/*
================================================
idBinaryImage is used by the idImage class for constructing mipmapped
textures and for loading and saving generated files by idImage.
Also used in a memory-mapped form for imageCPU for offline megatexture
generation.
================================================
*/
class idBinaryImage
{
public:
	idBinaryImage( const char* name ) : imgName( name ) { }

	const char* 		GetName() const
	{
		return imgName.c_str();
	}
	void				SetName( const char* _name )
	{
		imgName = _name;
	}

	// ---- MS ( M-rgba ) ----
	void				Load2DFromMemory( int width, int height, const byte* pic_const, int numLevels, textureFormat_t& textureFormat, textureColor_t& colorFormat, bool gammaMips, textureUsage_t usage = TD_DEFAULT, textureRepeat_t repeat = TR_REPEAT, byte coverageThreshold = 0, bool useMipFilter = false );
	// ---- END MS ----
	void				Load2DAtlasMipchainFromMemory( int width, int height, const byte* pic_const, int numLevels, textureFormat_t& textureFormat, textureColor_t& colorFormat );
	void				LoadCubeFromMemory( int width, const byte* pics[6], int numLevels, textureFormat_t& textureFormat, bool gammaMips );
	void				LoadCubeMipchainFromMemory( int width, const byte* const* faceMips, int numLevels, textureFormat_t& textureFormat );
	// ---- TRACK J ( WP-J34 ): LoadCubeMipchainFromMemory with FMT_BC6H, for a job thread: the same images and bytes, its
	// encoder prints nothing; false ( and *error set ) where the other would warn. scratch: width * width * 4 halves ----
	bool				LoadCubeMipchainBC6HJob( int width, const byte* const* faceMips, int numLevels, halfFloat_t* scratch, const char** error, bool hq = false );
	// ---- END TRACK J ----
	bool				CompressLevelsFromRGBA8( const idBinaryImage& rgbaSrc, textureFormat_t dstFormat, textureColor_t dstColorFormat, bool useAlpha, bool useMipFilter );

	bool				LoadFromGeneratedFile( idFile* f, ID_TIME_T sourceFileTime );
	ID_TIME_T			LoadFromGeneratedFile( ID_TIME_T sourceFileTime );
	ID_TIME_T			WriteGeneratedFile( ID_TIME_T sourceFileTime );

	// ---- TRACK J ( WP-J12 ) ----
	const bimageFile_t& GetFileHeader() const		// const, so R_NormalVarianceBaseCRC can read a const base
	{
		return fileData;
	}

	int					NumImages() const
	{
		return images.Num();
	}
	// ---- END TRACK J ----
	const bimageImage_t& 	GetImageHeader( int i ) const
	{
		return images[i];
	}
	const byte* 			GetImageData( int i ) const
	{
		return images[i].data;
	}
	static void			GetGeneratedFileName( idStr& gfn, const char* imageName );

	// ---- TRACK J ( WP-J12 ) ----
	// NormalVariance.cpp ( WP-J12c: in the engine and in rbdmap ): this image becomes src ( a 2D DXT5 CFM_NORMAL_DXT5 chain of
	// more than one level ) with the normal variance each level k >= 1 lost written into its colour blocks' red endpoints;
	// every other bit, header and size as src's; colour format CFM_NORMAL_DXT5_NV. False, and this image left as it was,
	// when src is not such a chain. progress ( the reviews of 2026-12-01 ): see nvBakeProgressFn_t
	bool				DeriveNormalVarianceFrom( const idBinaryImage& src, nvBakeProgressFn_t progress = NULL );
	// NormalVariance.cpp: WriteGeneratedFile's file under basePath ( "fs_basepath" or "fs_savepath" ), every write and the
	// final flush checked: false when the file cannot be opened or comes up short
	bool				WriteGeneratedFileUnder( ID_TIME_T sourceFileTime, const char* basePath );
	// WP-J12c, NormalVariance.cpp: this image becomes src packed, a base: src's name, header ( colour format
	// CFM_NORMAL_DXT5 ) and level sizes, with red and blue as DeriveNormalVarianceFrom writes them. False as it
	bool				PackNormalVarianceFrom( const idBinaryImage& src, nvBakeProgressFn_t progress = NULL );
	// WP-J12c, NormalVariance.cpp: this packed base written over its generated file under fs_basepath, never under
	// fs_savepath: into temporary ( R_NormalVarianceOpenTemporary's <name>.bimage.<pid>.<sequence>.tmp beside it, which
	// this call owns and closes ) with every write checked, then renamed over it, so the file is either the old one or the
	// whole new one. On any failure the temporary file is removed by its own path and the old file left as it was; a file
	// that is not this base's temporary file is closed and left alone. Returns the written file's time,
	// FILE_NOT_FOUND_TIMESTAMP on failure or when temporary is NULL
	ID_TIME_T			WritePackedGeneratedFile( ID_TIME_T sourceFileTime, idFile* temporary );
	// ---- END TRACK J ----

private:
	idStr				imgName;			// game path, including extension (except for cube maps), may be an image program
	bimageFile_t		fileData;

	class idBinaryImageData : public bimageImage_t
	{
	public:
		byte* data;

		idBinaryImageData() : data( NULL ) { }
		~idBinaryImageData()
		{
			Free();
		}
		idBinaryImageData& operator=( idBinaryImageData& other )
		{
			if( this == &other )
			{
				return *this;
			}

			Alloc( other.dataSize );
			memcpy( data, other.data, other.dataSize );
			return *this;
		}
		idBinaryImageData& operator=( idBinaryImageData&& other )
		{
			if( this == &other )
			{
				return *this;
			}
			dataSize = other.dataSize;
			data = other.data;
			other.data = NULL;
			return *this;
		}
		void Free()
		{
			if( data != NULL )
			{
				Mem_Free( data );
				data = NULL;
				dataSize = 0;
			}
		}
		void Alloc( int size )
		{
			Free();
			dataSize = size;
			data = ( byte* )Mem_Alloc( size, TAG_CRAP );
		}
	};

	idList< idBinaryImageData, TAG_IDLIB_LIST_IMAGE > images;

private:
	void				MakeGeneratedFileName( idStr& gfn );
	// ---- MS ( M-rgba ) ----
	void				Load2DFromMemory_M1( int width, int height, const byte* pic_const, int numLevels, textureFormat_t& textureFormat, textureColor_t& colorFormat, bool gammaMips, textureUsage_t usage, textureRepeat_t repeat, byte coverageThreshold );
	// ---- END MS ----
};

static ID_INLINE bool R_BC7ShouldUseAlpha( textureUsage_t usage, const byte* mip0, int width, int height )
{
	( void )mip0;
	( void )width;
	( void )height;
	// Alpha-free RGB BC7 profiles (GetProfile_fast/slow) can quantize opaque alpha=255 down to 254 on Mode 6 P-bits.
	// Restrict alpha-free BC7 strictly to TD_SPECULAR_PBR_RMAO (alpha=128 unused) and TD_DIFFUSE (alpha is coverage-tested
	// elsewhere or unused); all other usages (TD_SPECULAR_PBR_RMAOD, TD_BUMP, TD_DEFAULT, cubes, atlases, SWF) use RGBA BC7.
	// WP-BC7-SLOTS: TD_DIFFUSE_SLOT ( diffuseSlot tint/wear/retroreflective ) deliberately takes the RGBA profile so the
	// linear .a mask survives, under its own #__2800 .bimage name; plain TD_DIFFUSE stays RGB-only ( alphaTest / legacy TGAs ).
	return ( usage != TD_SPECULAR_PBR_RMAO && usage != TD_DIFFUSE );
}

#endif // __BINARYIMAGE_H__
