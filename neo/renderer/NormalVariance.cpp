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
#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "DXT/DXTCodec.h"
#include "NormalVariance.h"

/*
================================================================================================

	TRACK J ( WP-J12 ): normal variance in the normal map's red channel

A TD_BUMP image is DXT5 ( BC3 ) with x in alpha and y in green; red and blue are 0 in every block the engine's encoders
write and in the retail data. When a normal map is reduced to a smaller mip its bumps average away, so a distant bumpy
surface reads as polished and its highlight sparkles. The bake measures, for every texel of every level k >= 1, how far
the level-0 unit normals under it spread: r, the length of their mean, gives a von Mises-Fisher lobe of concentration
kappa = ( 3r - r^3 ) / ( 1 - r^2 ) ( Banerjee's fit ) and a slope variance per axis sigma^2 = 1 / kappa; GGX's alpha
squared widens by 2 sigma^2, held at the cap 0.18 ( Tokuyoshi's, the engine's ), and red stores e = sqrt( 2 sigma^2 / 0.18 ).
Level 0 stores 0.

It does not re-encode: the alpha block and green's endpoints and indices stay bit for bit, and only the two 5-bit red
endpoints of each colour block are chosen, by least squares under green's own indices. A BC3 colour block always
decodes in four-colour mode, each channel apart, so x and y decode as before. The level-0 decode is the plain
four-colour reader, DecompressImageDXT5, never DecompressNormalMapDXT5 ( which reads red as a rotation ). The result
is a side file beside the base ( Image_load.cpp ), never the base itself.

================================================================================================
*/

idCVar image_normalVariance( "image_normalVariance", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-J12: 1 = normal maps load from an _nv side file ( made at their first load ) whose red channel holds the bumpiness each smaller mip lost, and the lit shaders widen distant highlights by it ( takes effect at the next map load or with reloadImages )" );

static const double NV_CAP = 0.18;		// NORMAL_VARIANCE_CAP, in double for the bake

/*
========================
R_NormalVarianceDecode

The lit shaders' decode of one texel ( forward.ps.hlsl and the four other lit programs ): xy = ( alpha, green ) / 255 - 0.5,
z = sqrt( abs( dot( xy, xy ) - 0.25 ) ), then normalised
========================
*/
static ID_INLINE void R_NormalVarianceDecode( int a, int g, float* out )
{
	const float x = ( float )a / 255.0f - 0.5f;
	const float y = ( float )g / 255.0f - 0.5f;
	const float z = sqrtf( fabsf( x * x + y * y - 0.25f ) );
	const float invLength = 1.0f / sqrtf( x * x + y * y + z * z );	// never 0: z > 0 or x^2 + y^2 >= 0.25
	out[0] = x * invLength;
	out[1] = y * invLength;
	out[2] = z * invLength;
}

// every alpha and green byte decoded once ( 768 KB, built at the first bake ): a lookup is about three times faster than
// the decode ( 3.5 ms against 10.6 ms for a 1024 x 1024 level 0 on this rig, the same bits )
struct nvNormalTable_t
{
	float	n[256 * 256][3];

	nvNormalTable_t()
	{
		for( int a = 0; a < 256; a++ )
		{
			for( int g = 0; g < 256; g++ )
			{
				R_NormalVarianceDecode( a, g, n[a * 256 + g] );
			}
		}
	}
};

static const nvNormalTable_t& R_NormalVarianceTable()
{
	// C++11 builds a function's static once and safely: the front end and the back end both load images
	static const nvNormalTable_t table;
	return table;
}

/*
========================
R_NormalVarianceFromLength

2 sigma^2 = 2 / kappa for a mean normal of length r, at most the cap; 0 where the normals agree
========================
*/
static double R_NormalVarianceFromLength( double r )
{
	if( r >= 1.0 - 1.0e-6 )
	{
		return 0.0;
	}
	if( r <= 1.0e-6 )
	{
		return NV_CAP;
	}
	const double kappa = ( 3.0 * r - r * r * r ) / ( 1.0 - r * r );
	return Min( 2.0 / kappa, NV_CAP );
}

/*
========================
R_NormalVarianceBlockBytes

the bytes a DXT5 level's whole blocks fill: what the engine's encoders write as its dataSize. A loaded level's dataSize
may be larger ( LoadFromGeneratedFile allocates the GPU's mip rows ), its tail not from the file
========================
*/
static int R_NormalVarianceBlockBytes( const bimageImage_t& img )
{
	return ( ( img.width + 3 ) / 4 ) * ( ( img.height + 3 ) / 4 ) * 16;
}

/*
========================
R_NormalVarianceEligible
========================
*/
bool R_NormalVarianceEligible( const idBinaryImage& base )
{
	const bimageFile_t& header = base.GetFileHeader();
	if( header.textureType != DTT_2D || header.format != FMT_DXT5 || header.colorFormat != CFM_NORMAL_DXT5 )
	{
		return false;
	}
	if( header.numLevels < 2 || base.NumImages() != header.numLevels || header.width < 1 || header.height < 1 )
	{
		return false;
	}
	for( int i = 0; i < base.NumImages(); i++ )
	{
		const bimageImage_t& img = base.GetImageHeader( i );
		if( img.level != i || img.destZ != 0 || img.width < 1 || img.height < 1 || base.GetImageData( i ) == NULL )
		{
			return false;
		}
		if( img.dataSize < R_NormalVarianceBlockBytes( img ) )
		{
			return false;
		}
	}
	const bimageImage_t& level0 = base.GetImageHeader( 0 );
	return ( level0.width == header.width && level0.height == header.height );
}

/*
========================
R_NormalVarianceCRC32

idLib's CRC-32 ( CRC32_UpdateChecksum: reflected, polynomial 0xEDB88320, the same running value in and out ), eight
bytes a step by slicing-by-8: the same result as the byte loop, so the keys of side files written before stay valid
( the self-test and normalVarianceProbe compare check both )
========================
*/
struct nvCrcTables_t
{
	uint32	t[8][256];

	nvCrcTables_t()
	{
		for( uint32 i = 0; i < 256; i++ )
		{
			uint32 c = i;
			for( int k = 0; k < 8; k++ )
			{
				c = ( c & 1u ) ? ( 0xEDB88320u ^ ( c >> 1 ) ) : ( c >> 1 );
			}
			t[0][i] = c;
		}
		for( uint32 i = 0; i < 256; i++ )
		{
			for( int s = 1; s < 8; s++ )
			{
				t[s][i] = ( t[s - 1][i] >> 8 ) ^ t[0][t[s - 1][i] & 0xFFu];
			}
		}
	}
};

static uint32 R_NormalVarianceCRC32( uint32 crc, const void* data, int length )
{
	static const nvCrcTables_t tables;		// built once, safely ( C++11 )
	const byte* p = ( const byte* )data;
	while( length >= 8 )
	{
		// assembled byte by byte, so the order is the byte loop's on any host
		const uint32 lo = crc ^ ( ( uint32 )p[0] | ( ( uint32 )p[1] << 8 ) | ( ( uint32 )p[2] << 16 ) | ( ( uint32 )p[3] << 24 ) );
		const uint32 hi = ( uint32 )p[4] | ( ( uint32 )p[5] << 8 ) | ( ( uint32 )p[6] << 16 ) | ( ( uint32 )p[7] << 24 );
		crc = tables.t[7][lo & 0xFFu] ^ tables.t[6][( lo >> 8 ) & 0xFFu] ^ tables.t[5][( lo >> 16 ) & 0xFFu] ^ tables.t[4][lo >> 24]
			  ^ tables.t[3][hi & 0xFFu] ^ tables.t[2][( hi >> 8 ) & 0xFFu] ^ tables.t[1][( hi >> 16 ) & 0xFFu] ^ tables.t[0][hi >> 24];
		p += 8;
		length -= 8;
	}
	while( length-- > 0 )
	{
		crc = tables.t[0][( crc ^ *p++ ) & 0xFFu] ^ ( crc >> 8 );
	}
	return crc;
}

/*
========================
R_NormalVarianceBaseCRC
========================
*/
uint32 R_NormalVarianceBaseCRC( const idBinaryImage& base )
{
	const bimageFile_t& header = base.GetFileHeader();
	const bool blockFormat = ( header.format == FMT_DXT5 );

	uint32 crc = 0xFFFFFFFFu;		// CRC32_InitChecksum
	const int headerFields[6] = { header.textureType, header.format, header.colorFormat, header.width, header.height, header.numLevels };
	crc = R_NormalVarianceCRC32( crc, headerFields, sizeof( headerFields ) );
	for( int i = 0; i < base.NumImages(); i++ )
	{
		const bimageImage_t& img = base.GetImageHeader( i );
		// a DXT5 level's block bytes, not its dataSize: the tail a load adds is not the file's ( above )
		const int bytes = blockFormat ? Min( img.dataSize, R_NormalVarianceBlockBytes( img ) ) : img.dataSize;
		const int levelFields[5] = { img.level, img.destZ, img.width, img.height, bytes };
		crc = R_NormalVarianceCRC32( crc, levelFields, sizeof( levelFields ) );
		if( bytes > 0 && base.GetImageData( i ) != NULL )
		{
			crc = R_NormalVarianceCRC32( crc, base.GetImageData( i ), bytes );
		}
	}
	crc ^= 0xFFFFFFFFu;				// CRC32_FinishChecksum
	return ( crc != 0 ) ? crc : 1u;
}

/*
========================
R_NormalVarianceSideName
========================
*/
void R_NormalVarianceSideName( idStr& sideName, const char* generatedName )
{
	idStr extension;
	sideName = generatedName;
	sideName.ExtractFileExtension( extension );
	sideName.StripFileExtension();
	sideName += "_nv";
	if( extension.Length() > 0 )
	{
		sideName.SetFileExtension( extension );
	}
}

/*
========================
R_NormalVarianceLevel

e of every texel of a level of logical size wk x hk: the level-0 unit normals averaged over the texel's footprint, in
proportion for any size ( exactly 2^k x 2^k for a power of two; a side of 1 texel takes its whole axis ). rgba0 is
level 0 decoded, pitch0 texels a row; colSum holds 3 * w0 doubles
========================
*/
static void R_NormalVarianceLevel( const byte* rgba0, int pitch0, int w0, int h0, int wk, int hk, float* eOut, double* colSum )
{
	const nvNormalTable_t& table = R_NormalVarianceTable();
	for( int y = 0; y < hk; y++ )
	{
		const int y0 = ( int )( ( ( int64 )y * h0 ) / hk );
		const int y1 = Max( y0 + 1, ( int )( ( ( int64 )( y + 1 ) * h0 + hk - 1 ) / hk ) );

		memset( colSum, 0, sizeof( double ) * 3 * w0 );
		for( int row = y0; row < y1; row++ )
		{
			const byte* texel = rgba0 + ( size_t )row * pitch0 * 4;
			double* sum = colSum;
			for( int column = 0; column < w0; column++, texel += 4, sum += 3 )
			{
				const float* n = table.n[texel[3] * 256 + texel[1]];
				sum[0] += n[0];
				sum[1] += n[1];
				sum[2] += n[2];
			}
		}

		for( int x = 0; x < wk; x++ )
		{
			const int x0 = ( int )( ( ( int64 )x * w0 ) / wk );
			const int x1 = Max( x0 + 1, ( int )( ( ( int64 )( x + 1 ) * w0 + wk - 1 ) / wk ) );
			double mx = 0.0;
			double my = 0.0;
			double mz = 0.0;
			for( int column = x0; column < x1; column++ )
			{
				mx += colSum[column * 3 + 0];
				my += colSum[column * 3 + 1];
				mz += colSum[column * 3 + 2];
			}
			const double count = ( double )( x1 - x0 ) * ( double )( y1 - y0 );
			const double r = sqrt( mx * mx + my * my + mz * mz ) / count;
			eOut[y * wk + x] = ( float )sqrt( R_NormalVarianceFromLength( r ) / NV_CAP );
		}
	}
}

/*
========================
R_NormalVarianceLevel1Sums

The pyramid's start, for power-of-two sizes of at least 4 x 4 ( the footprints nest ): level 1's sums of the level-0 unit
normals under each texel, in one pass over level 0, decoded a row of blocks at a time ( no whole decode is kept ). The
four normals of a texel add in double without rounding ( floats of exponents within a few bits ), so level 1 equals the
proportional scan's to the bit
========================
*/
static double* R_NormalVarianceLevel1Sums( const byte* blocks0, int w0, int h0 )
{
	const int w1 = w0 >> 1;
	const int h1 = h0 >> 1;
	double* sums = ( double* )Mem_ClearedAlloc( ( int )sizeof( double ) * 3 * w1 * h1, TAG_TEMP );
	byte* rows = ( byte* )Mem_Alloc( w0 * 4 * 4, TAG_TEMP );
	const nvNormalTable_t& table = R_NormalVarianceTable();
	idDxtDecoder decoder;
	for( int by = 0; by < h0 / 4; by++ )
	{
		decoder.DecompressImageDXT5( blocks0 + ( size_t )by * ( w0 / 4 ) * 16, rows, w0, 4 );
		for( int row = 0; row < 4; row++ )
		{
			double* out = sums + ( size_t )( by * 2 + ( row >> 1 ) ) * w1 * 3;
			const byte* texel = rows + row * w0 * 4;
			for( int x = 0; x < w0; x++, texel += 4 )
			{
				const float* n = table.n[texel[3] * 256 + texel[1]];
				double* sum = out + ( x >> 1 ) * 3;
				sum[0] += n[0];
				sum[1] += n[1];
				sum[2] += n[2];
			}
		}
	}
	Mem_Free( rows );
	return sums;
}

/*
========================
R_NormalVarianceFold

the next level's sums from this level's, in place: 2 x 2 children a texel, 2 x 1 or 1 x 2 once a side is 1 ( a parent's
index is never above its first child's, so nothing is overwritten before it is read )
========================
*/
static void R_NormalVarianceFold( double* sums, int& w, int& h )
{
	const int nw = Max( 1, w >> 1 );
	const int nh = Max( 1, h >> 1 );
	const int fx = w / nw;
	const int fy = h / nh;
	for( int y = 0; y < nh; y++ )
	{
		for( int x = 0; x < nw; x++ )
		{
			double s0 = 0.0;
			double s1 = 0.0;
			double s2 = 0.0;
			for( int j = 0; j < fy; j++ )
			{
				const double* child = sums + ( ( size_t )( y * fy + j ) * w + x * fx ) * 3;
				for( int i = 0; i < fx; i++, child += 3 )
				{
					s0 += child[0];
					s1 += child[1];
					s2 += child[2];
				}
			}
			double* parent = sums + ( ( size_t )y * nw + x ) * 3;
			parent[0] = s0;
			parent[1] = s1;
			parent[2] = s2;
		}
	}
	w = nw;
	h = nh;
}

/*
========================
R_NormalVarianceFromSums

e of every texel of a level from its sums, count level-0 texels under each ( as R_NormalVarianceLevel )
========================
*/
static void R_NormalVarianceFromSums( const double* sums, int wk, int hk, double count, float* eOut )
{
	for( int t = 0; t < wk * hk; t++ )
	{
		const double* s = sums + ( size_t )t * 3;
		const double r = sqrt( s[0] * s[0] + s[1] * s[1] + s[2] * s[2] ) / count;
		eOut[t] = ( float )sqrt( R_NormalVarianceFromLength( r ) / NV_CAP );
	}
}

// the self-test's switch: the proportional scan for every size, to time it and compare the pyramid with it. Only the
// main thread derives ( Image_load.cpp ), and the self-test runs there
static bool nvTestProportionalOnly = false;

/*
========================
R_NormalVariancePatchBlock

Red's two 5-bit endpoints of one BC3 colour block, fitted under green's indices to targets ( e in 5-bit units; < 0 for a
texel outside the level ). In four-colour mode a texel takes endpoint 0 by the share w of its index ( 1, 0, 2/3, 1/3 ):
the least-squares line t = R1 + w ( R0 - R1 ) keeps the targets' mean, its slope held to R0 >= R1 ( where the free fit
would flip the order both endpoints take the mean, which leaves green's order, and so today's, deciding ) and to the
range 0..31; then the best of the four roundings that keep R0 >= R1. Green's bits, blue's, the indices and the alpha
block are not touched. Returns true when red is not 0
========================
*/
static const double nvEndpoint0Share[4] = { 1.0, 0.0, 2.0 / 3.0, 1.0 / 3.0 };

static bool R_NormalVariancePatchBlock( byte* block, const float* targets )
{
	byte* colour = block + 8;
	const uint32 indices = ( uint32 )colour[4] | ( ( uint32 )colour[5] << 8 ) | ( ( uint32 )colour[6] << 16 ) | ( ( uint32 )colour[7] << 24 );

	double share[16];
	int count = 0;
	double sumW = 0.0;
	double sumT = 0.0;
	double sumWW = 0.0;
	double sumWT = 0.0;
	for( int i = 0; i < 16; i++ )
	{
		share[i] = nvEndpoint0Share[( indices >> ( 2 * i ) ) & 3];
		if( targets[i] < 0.0f )
		{
			continue;
		}
		count++;
		sumW += share[i];
		sumT += targets[i];
		sumWW += share[i] * share[i];
		sumWT += share[i] * targets[i];
	}

	int red0 = 0;
	int red1 = 0;
	if( count > 0 )
	{
		const double mean = sumT / count;
		const double meanW = sumW / count;
		const double varW = sumWW / count - meanW * meanW;
		double slope = ( varW > 1.0e-9 ) ? ( sumWT / count - meanW * mean ) / varW : 0.0;
		if( meanW < 1.0 )
		{
			slope = Min( slope, ( 31.0 - mean ) / ( 1.0 - meanW ) );
		}
		if( meanW > 0.0 )
		{
			slope = Min( slope, mean / meanW );
		}
		slope = Max( slope, 0.0 );
		const double fit0 = mean + slope * ( 1.0 - meanW );
		const double fit1 = mean - slope * meanW;

		double bestError = -1.0;
		double bestBias = 0.0;
		for( int a = 0; a < 2; a++ )
		{
			for( int b = 0; b < 2; b++ )
			{
				const int q0 = idMath::ClampInt( 0, 31, ( int )floor( fit0 ) + a );
				const int q1 = idMath::ClampInt( 0, 31, ( int )floor( fit1 ) + b );
				if( q0 < q1 )
				{
					continue;
				}
				double error = 0.0;
				double bias = 0.0;
				for( int i = 0; i < 16; i++ )
				{
					if( targets[i] < 0.0f )
					{
						continue;
					}
					const double d = share[i] * q0 + ( 1.0 - share[i] ) * q1 - targets[i];
					error += d * d;
					bias += d;
				}
				bias = fabs( bias );
				if( bestError < 0.0 || error < bestError - 1.0e-9 || ( error <= bestError + 1.0e-9 && bias < bestBias ) )
				{
					bestError = error;
					bestBias = bias;
					red0 = q0;
					red1 = q1;
				}
			}
		}
	}

	// the 565 words are little-endian; red is the top 5 bits, the high byte's top 5
	colour[1] = ( byte )( ( colour[1] & 0x07 ) | ( red0 << 3 ) );
	colour[3] = ( byte )( ( colour[3] & 0x07 ) | ( red1 << 3 ) );
	return ( red0 != 0 || red1 != 0 );
}

/*
========================
idBinaryImage::DeriveNormalVarianceFrom
========================
*/
bool idBinaryImage::DeriveNormalVarianceFrom( const idBinaryImage& src )
{
	if( &src == this || !R_NormalVarianceEligible( src ) )
	{
		return false;
	}

	const int numLevels = src.images.Num();
	const int w0 = src.images[0].width;
	const int h0 = src.images[0].height;
	const int pitch0 = ( w0 + 3 ) & ~3;
	const int rows0 = ( h0 + 3 ) & ~3;

	// ---- review fix ( F4 ): power-of-two sizes of at least 4 x 4 whose stored levels hold their logical size, every
	// chain the engine makes from such a picture in either mode, take the pyramid: level 0 read once for level 1's sums,
	// then each level's sums folded from the one before. Other sizes keep the proportional scan, level 0 read a level
	bool pyramid = !nvTestProportionalOnly && idMath::IsPowerOfTwo( w0 ) && idMath::IsPowerOfTwo( h0 ) && w0 >= 4 && h0 >= 4;
	for( int level = 1; pyramid && level < numLevels; level++ )
	{
		pyramid = ( src.images[level].width >= Max( 1, w0 >> level ) && src.images[level].height >= Max( 1, h0 >> level ) );
	}

	byte* rgba0 = NULL;
	double* colSum = NULL;
	double* sums = NULL;
	int sumsW = 0;
	int sumsH = 0;
	if( pyramid )
	{
		sums = R_NormalVarianceLevel1Sums( src.images[0].data, w0, h0 );
		sumsW = w0 >> 1;
		sumsH = h0 >> 1;
	}
	else
	{
		rgba0 = ( byte* )Mem_Alloc( pitch0 * rows0 * 4, TAG_TEMP );
		idDxtDecoder decoder;
		decoder.DecompressImageDXT5( src.images[0].data, rgba0, pitch0, rows0 );
		colSum = ( double* )Mem_Alloc( ( int )sizeof( double ) * 3 * w0, TAG_TEMP );
	}
	// ---- end review fix ----
	float* eLevel = NULL;
	int eCapacity = 0;

	fileData = src.fileData;
	fileData.colorFormat = CFM_NORMAL_DXT5_NV;
	images.SetNum( numLevels );

	for( int level = 0; level < numLevels; level++ )
	{
		const idBinaryImageData& from = src.images[level];
		idBinaryImageData& to = images[level];
		to.level = from.level;
		to.destZ = from.destZ;
		to.width = from.width;
		to.height = from.height;

		const int blocksWide = ( from.width + 3 ) / 4;
		const int blocksHigh = ( from.height + 3 ) / 4;
		const int blockBytes = blocksWide * blocksHigh * 16;
		to.Alloc( from.dataSize );		// the same size as the base's, so the upload reads what it reads from the base
		memcpy( to.data, from.data, blockBytes );
		if( from.dataSize > blockBytes )
		{
			memset( to.data + blockBytes, 0, from.dataSize - blockBytes );	// not the file's: see R_NormalVarianceBlockBytes
		}

		if( level == 0 )
		{
			// level 0 stores 0
			for( int b = 0; b < blocksWide * blocksHigh; b++ )
			{
				to.data[b * 16 + 9] &= 0x07;
				to.data[b * 16 + 11] &= 0x07;
			}
			continue;
		}

		// the level's logical size: mode 1 stores its levels padded to the GPU's size ( BinaryImage_M1.cpp ), the extra
		// texels copies of the edge, so they take the edge's variance below
		const int wk = Min( from.width, Max( 1, w0 >> level ) );
		const int hk = Min( from.height, Max( 1, h0 >> level ) );
		if( wk * hk > eCapacity )
		{
			if( eLevel != NULL )
			{
				Mem_Free( eLevel );
			}
			eCapacity = wk * hk;
			eLevel = ( float* )Mem_Alloc( eCapacity * ( int )sizeof( float ), TAG_TEMP );
		}
		if( pyramid )
		{
			if( level > 1 )
			{
				R_NormalVarianceFold( sums, sumsW, sumsH );
			}
			assert( sumsW == wk && sumsH == hk );
			R_NormalVarianceFromSums( sums, wk, hk, ( double )( w0 / wk ) * ( double )( h0 / hk ), eLevel );
		}
		else
		{
			R_NormalVarianceLevel( rgba0, pitch0, w0, h0, wk, hk, eLevel, colSum );
		}

		float targets[16];
		for( int by = 0; by < blocksHigh; by++ )
		{
			for( int bx = 0; bx < blocksWide; bx++ )
			{
				for( int i = 0; i < 16; i++ )
				{
					const int x = bx * 4 + ( i & 3 );
					const int y = by * 4 + ( i >> 2 );
					if( x >= from.width || y >= from.height )
					{
						targets[i] = -1.0f;		// the block's padding past the level: never sampled
						continue;
					}
					targets[i] = 31.0f * eLevel[Min( y, hk - 1 ) * wk + Min( x, wk - 1 )];
				}
				R_NormalVariancePatchBlock( to.data + ( by * blocksWide + bx ) * 16, targets );
			}
		}
	}

	if( eLevel != NULL )
	{
		Mem_Free( eLevel );
	}
	if( sums != NULL )
	{
		Mem_Free( sums );
	}
	if( colSum != NULL )
	{
		Mem_Free( colSum );
	}
	if( rgba0 != NULL )
	{
		Mem_Free( rgba0 );
	}
	return true;
}

/*
========================
idBinaryImage::WriteGeneratedFileUnder

review fix ( F3 ): WriteGeneratedFile's layout ( BinaryImage.cpp ) under a chosen base path, each write and the final
flush checked, so a full disk or a path that cannot be written reports false. fix check ( G2 ): through
idFile_WriteBuffer, whose Close checks the last flush and whose Abort ( on any failure ) closes and removes the file it
was given, so a failed write leaves no cut-off file behind to be read or to shadow a good one
========================
*/
bool idBinaryImage::WriteGeneratedFileUnder( ID_TIME_T sourceFileTime, const char* basePath )
{
	idStr binaryFileName;
	MakeGeneratedFileName( binaryFileName );
	idFile* destination = fileSystem->OpenFileWrite( binaryFileName, basePath );
	if( destination == NULL )
	{
		return false;
	}
	idFile_WriteBuffer file;
	file.Init( destination );		// it owns the file from here: Close or Abort closes it

	fileData.headerMagic = BIMAGE_MAGIC;
	fileData.sourceFileTime = sourceFileTime;

	size_t written = 0;
	size_t expected = sizeof( fileData.sourceFileTime ) + 7 * sizeof( int );
	written += file.WriteBig( fileData.sourceFileTime );
	written += file.WriteBig( fileData.headerMagic );
	written += file.WriteBig( fileData.textureType );
	written += file.WriteBig( fileData.format );
	written += file.WriteBig( fileData.colorFormat );
	written += file.WriteBig( fileData.width );
	written += file.WriteBig( fileData.height );
	written += file.WriteBig( fileData.numLevels );
	for( int i = 0; i < images.Num(); i++ )
	{
		const idBinaryImageData& img = images[i];
		expected += 5 * sizeof( int ) + img.dataSize;
		written += file.WriteBig( img.level );
		written += file.WriteBig( img.destZ );
		written += file.WriteBig( img.width );
		written += file.WriteBig( img.height );
		written += file.WriteBig( img.dataSize );
		written += file.Write( img.data, img.dataSize );
	}
	if( written != expected )
	{
		file.Abort();
		return false;
	}
	return file.Close();
}

/*
================================================================================================

	normalVarianceProbe: the numeric gate and the self-test

================================================================================================
*/

struct nvLevelStats_t
{
	int		width;
	int		height;
	int		blocks;
	int		redBlocks;		// blocks whose red endpoints are not both 0
	double	mean2s2;		// over the level's texels, as DecompressImageDXT5 decodes red
	double	max2s2;
};

/*
========================
R_NormalVarianceLevelStats

a DXT5 level's red as the GPU reads it ( red / 255 = e ), as 2 sigma^2 = cap * e^2
========================
*/
static void R_NormalVarianceLevelStats( const idBinaryImage& image, int i, nvLevelStats_t& stats )
{
	const bimageImage_t& img = image.GetImageHeader( i );
	const int pitch = ( img.width + 3 ) & ~3;
	const int rows = ( img.height + 3 ) & ~3;
	idTempArray<byte> rgba( pitch * rows * 4 );
	idDxtDecoder decoder;
	decoder.DecompressImageDXT5( image.GetImageData( i ), rgba.Ptr(), pitch, rows );

	stats.width = img.width;
	stats.height = img.height;
	stats.blocks = ( pitch / 4 ) * ( rows / 4 );
	stats.redBlocks = 0;
	stats.mean2s2 = 0.0;
	stats.max2s2 = 0.0;
	const byte* data = image.GetImageData( i );
	for( int b = 0; b < stats.blocks; b++ )
	{
		if( ( data[b * 16 + 9] & 0xF8 ) != 0 || ( data[b * 16 + 11] & 0xF8 ) != 0 )
		{
			stats.redBlocks++;
		}
	}
	double sum = 0.0;
	for( int y = 0; y < img.height; y++ )
	{
		for( int x = 0; x < img.width; x++ )
		{
			const double e = rgba[( y * pitch + x ) * 4 + 0] / 255.0;
			const double s = NV_CAP * e * e;
			sum += s;
			stats.max2s2 = Max( stats.max2s2, s );
		}
	}
	stats.mean2s2 = sum / ( ( double )img.width * img.height );
}

/*
========================
R_NVTestMakeBase

a base chain as ActuallyLoadImage binarizes a TD_BUMP picture: DeriveOpts' level count, Load2DFromMemory in mode 0 or 1
========================
*/
static void R_NVTestMakeBase( idBinaryImage& base, const byte* rgba, int width, int height, bool mode1 )
{
	int numLevels = 1;
	int w = width;
	int h = height;
	while( w > 1 || h > 1 )
	{
		w >>= 1;
		h >>= 1;
		if( !mode1 && ( ( w & 3 ) != 0 || ( h & 3 ) != 0 ) )
		{
			break;
		}
		numLevels++;
	}
	textureFormat_t format = FMT_DXT5;
	textureColor_t colorFormat = CFM_NORMAL_DXT5;
	base.Load2DFromMemory( width, height, rgba, numLevels, format, colorFormat, false, TD_BUMP, TR_REPEAT, 0, mode1 );
}

/*
========================
R_NVTestE

the bake's value for one texel, worked out the long way from the decoded level 0 in double ( the self-test's reference )
========================
*/
static double R_NVTestE( const byte* rgba0, int pitch0, int w0, int h0, int wk, int hk, int x, int y )
{
	const int x0 = ( int )floor( ( double )x * w0 / wk );
	const int x1 = Max( x0 + 1, ( int )ceil( ( double )( x + 1 ) * w0 / wk ) );
	const int y0 = ( int )floor( ( double )y * h0 / hk );
	const int y1 = Max( y0 + 1, ( int )ceil( ( double )( y + 1 ) * h0 / hk ) );
	double mx = 0.0;
	double my = 0.0;
	double mz = 0.0;
	for( int sy = y0; sy < y1; sy++ )
	{
		for( int sx = x0; sx < x1; sx++ )
		{
			const byte* texel = rgba0 + ( sy * pitch0 + sx ) * 4;
			const double nx = texel[3] / 255.0 - 0.5;
			const double ny = texel[1] / 255.0 - 0.5;
			const double nz = sqrt( fabs( nx * nx + ny * ny - 0.25 ) );
			const double length = sqrt( nx * nx + ny * ny + nz * nz );
			mx += nx / length;
			my += ny / length;
			mz += nz / length;
		}
	}
	const double count = ( double )( x1 - x0 ) * ( y1 - y0 );
	const double r = sqrt( mx * mx + my * my + mz * mz ) / count;
	if( r >= 1.0 - 1.0e-6 )
	{
		return 0.0;
	}
	const double kappa = ( 3.0 * r - r * r * r ) / Max( 1.0 - r * r, 1.0e-12 );
	const double twoSigma2 = ( kappa > 0.0 ) ? Min( 2.0 / kappa, NV_CAP ) : NV_CAP;
	return sqrt( twoSigma2 / NV_CAP );
}

enum nvTestPicture_t
{
	NVT_FLAT,
	NVT_CHECKER,		// 1-texel checker of two normals tilted in x: the analytic value at every level
	NVT_NOISE			// 1-texel noise: every block's mean against the long way
};

/*
========================
R_NVTestCase

one picture in one mode: derive, then check the side file against its base; returns the failed checks
========================
*/
static int R_NVTestCase( const char* label, nvTestPicture_t kind, int width, int height, bool mode1, int lo, int hi, int& checks )
{
	int failed = 0;
	idStr notes;

	idTempArray<byte> picture( width * height * 4 );
	unsigned int seed = 0x2545F491u ^ ( unsigned int )( width * 7919 + height * 104729 + lo * 31 + hi );
	for( int y = 0; y < height; y++ )
	{
		for( int x = 0; x < width; x++ )
		{
			byte* p = &picture[( y * width + x ) * 4];
			p[2] = 255;
			p[3] = 255;
			if( kind == NVT_FLAT )
			{
				p[0] = 128;
				p[1] = 128;
			}
			else if( kind == NVT_CHECKER )
			{
				p[0] = ( byte )( ( ( x + y ) & 1 ) ? hi : lo );
				p[1] = 128;
			}
			else
			{
				seed = seed * 1664525u + 1013904223u;
				p[0] = ( byte )( lo + ( ( seed >> 8 ) % ( unsigned int )( hi - lo + 1 ) ) );
				seed = seed * 1664525u + 1013904223u;
				p[1] = ( byte )( lo + ( ( seed >> 8 ) % ( unsigned int )( hi - lo + 1 ) ) );
			}
		}
	}

	idBinaryImage base( "nvselftest" );
	R_NVTestMakeBase( base, picture.Ptr(), width, height, mode1 );
	const bool eligible = base.NumImages() > 1;

	idBinaryImage nv( "nvselftest_nv" );
	const bool derived = nv.DeriveNormalVarianceFrom( base );
	checks++;
	if( derived != eligible )
	{
		failed++;
		notes += va( " derive returned %d for %d levels;", derived ? 1 : 0, base.NumImages() );
	}
	if( !derived )
	{
		common->Printf( "  %s %-30s %d levels: not a chain the bake takes, as expected%s\n", failed ? "FAIL" : "ok  ", label, base.NumImages(), notes.c_str() );
		return failed;
	}

	// the header and every level's size are the base's; only the colour format differs
	const bimageFile_t& bh = base.GetFileHeader();
	const bimageFile_t& nh = nv.GetFileHeader();
	checks++;
	if( nh.textureType != bh.textureType || nh.format != bh.format || nh.colorFormat != CFM_NORMAL_DXT5_NV || nh.width != bh.width || nh.height != bh.height || nh.numLevels != bh.numLevels || nv.NumImages() != base.NumImages() )
	{
		failed++;
		notes += " header differs;";
	}
	int levelMismatch = 0;
	int channelMismatch = 0;
	int orderBroken = 0;
	int level0Red = 0;
	double worstSteps = 0.0;
	for( int i = 0; i < base.NumImages() && i < nv.NumImages(); i++ )
	{
		const bimageImage_t& bi = base.GetImageHeader( i );
		const bimageImage_t& ni = nv.GetImageHeader( i );
		if( bi.level != ni.level || bi.destZ != ni.destZ || bi.width != ni.width || bi.height != ni.height || bi.dataSize != ni.dataSize )
		{
			levelMismatch++;
			continue;
		}
		const int pitch = ( bi.width + 3 ) & ~3;
		const int rows = ( bi.height + 3 ) & ~3;
		idTempArray<byte> baseRgba( pitch * rows * 4 );
		idTempArray<byte> nvRgba( pitch * rows * 4 );
		idDxtDecoder decoder;
		decoder.DecompressImageDXT5( base.GetImageData( i ), baseRgba.Ptr(), pitch, rows );
		decoder.DecompressImageDXT5( nv.GetImageData( i ), nvRgba.Ptr(), pitch, rows );
		for( int t = 0; t < pitch * rows; t++ )
		{
			// x ( alpha ), y ( green ) and blue decode bit for bit as the base's, in the padding too
			if( baseRgba[t * 4 + 1] != nvRgba[t * 4 + 1] || baseRgba[t * 4 + 2] != nvRgba[t * 4 + 2] || baseRgba[t * 4 + 3] != nvRgba[t * 4 + 3] )
			{
				channelMismatch++;
			}
			if( i == 0 && nvRgba[t * 4 + 0] != 0 )
			{
				level0Red++;
			}
		}
		const byte* bd = base.GetImageData( i );
		const byte* nd = nv.GetImageData( i );
		for( int b = 0; b < ( pitch / 4 ) * ( rows / 4 ); b++ )
		{
			const int bc0 = bd[b * 16 + 8] | ( bd[b * 16 + 9] << 8 );
			const int bc1 = bd[b * 16 + 10] | ( bd[b * 16 + 11] << 8 );
			const int nc0 = nd[b * 16 + 8] | ( nd[b * 16 + 9] << 8 );
			const int nc1 = nd[b * 16 + 10] | ( nd[b * 16 + 11] << 8 );
			// R0 >= R1, and the 565 words keep the order DecompressNormalMapDXT5 asserts where the base had it
			if( ( nc0 >> 11 ) < ( nc1 >> 11 ) || ( bc0 >= bc1 && nc0 < nc1 ) )
			{
				orderBroken++;
			}
		}

		if( i == 0 )
		{
			continue;
		}

		// the stored e against the expected one, in 5-bit steps
		const bimageImage_t& b0 = base.GetImageHeader( 0 );
		const int pitch0 = ( b0.width + 3 ) & ~3;
		const int rows0 = ( b0.height + 3 ) & ~3;
		idTempArray<byte> rgba0( pitch0 * rows0 * 4 );
		decoder.DecompressImageDXT5( base.GetImageData( 0 ), rgba0.Ptr(), pitch0, rows0 );
		const int wk = Min( bi.width, Max( 1, b0.width >> i ) );
		const int hk = Min( bi.height, Max( 1, b0.height >> i ) );

		if( kind == NVT_FLAT || kind == NVT_CHECKER )
		{
			double expected = 0.0;
			if( kind == NVT_CHECKER )
			{
				// the two decoded normals of the checker, and the length of their mean
				double n[2][3];
				for( int k = 0; k < 2; k++ )
				{
					const byte* texel = &rgba0[k * 4];
					const double nx = texel[3] / 255.0 - 0.5;
					const double ny = texel[1] / 255.0 - 0.5;
					const double nz = sqrt( fabs( nx * nx + ny * ny - 0.25 ) );
					const double length = sqrt( nx * nx + ny * ny + nz * nz );
					n[k][0] = nx / length;
					n[k][1] = ny / length;
					n[k][2] = nz / length;
				}
				const double r = 0.5 * sqrt( Square( n[0][0] + n[1][0] ) + Square( n[0][1] + n[1][1] ) + Square( n[0][2] + n[1][2] ) );
				const double kappa = ( 3.0 * r - r * r * r ) / ( 1.0 - r * r );
				expected = sqrt( Min( 2.0 / kappa, NV_CAP ) / NV_CAP );
			}
			for( int y = 0; y < bi.height; y++ )
			{
				for( int x = 0; x < bi.width; x++ )
				{
					const double e = nvRgba[( y * pitch + x ) * 4] / 255.0;
					worstSteps = Max( worstSteps, fabs( e - expected ) * 31.0 );
				}
			}
		}
		else
		{
			// each block's mean e, as decoded, against the mean of the long way's
			for( int by = 0; by < rows / 4; by++ )
			{
				for( int bx = 0; bx < pitch / 4; bx++ )
				{
					double stored = 0.0;
					double reference = 0.0;
					int count = 0;
					for( int t = 0; t < 16; t++ )
					{
						const int x = bx * 4 + ( t & 3 );
						const int y = by * 4 + ( t >> 2 );
						if( x >= bi.width || y >= bi.height )
						{
							continue;
						}
						stored += nvRgba[( y * pitch + x ) * 4] / 255.0;
						reference += R_NVTestE( rgba0.Ptr(), pitch0, b0.width, b0.height, wk, hk, Min( x, wk - 1 ), Min( y, hk - 1 ) );
						count++;
					}
					if( count > 0 )
					{
						worstSteps = Max( worstSteps, fabs( stored - reference ) / count * 31.0 );
					}
				}
			}
		}
	}
	checks += 5;
	if( levelMismatch )
	{
		failed++;
		notes += va( " %d levels differ in size;", levelMismatch );
	}
	if( channelMismatch )
	{
		failed++;
		notes += va( " %d texels' x, y or blue differ;", channelMismatch );
	}
	if( orderBroken )
	{
		failed++;
		notes += va( " %d blocks break R0 >= R1 or c0 >= c1;", orderBroken );
	}
	if( level0Red )
	{
		failed++;
		notes += va( " %d level-0 texels have red;", level0Red );
	}
	// within one 5-bit step ( a checker's value is exact up to rounding; a block's mean is the fit's to within a step )
	if( worstSteps > 1.0 )
	{
		failed++;
		notes += va( " off by %.2f steps;", worstSteps );
	}

	// the same base gives the same bytes
	idBinaryImage again( "nvselftest_nv2" );
	again.DeriveNormalVarianceFrom( base );
	int differ = 0;
	for( int i = 0; i < nv.NumImages() && i < again.NumImages(); i++ )
	{
		if( memcmp( nv.GetImageData( i ), again.GetImageData( i ), nv.GetImageHeader( i ).dataSize ) != 0 )
		{
			differ++;
		}
	}
	checks++;
	if( differ || again.NumImages() != nv.NumImages() || R_NormalVarianceBaseCRC( base ) == 0 )
	{
		failed++;
		notes += " not repeatable;";
	}

	// review fix ( F4 ): the proportional scan gives the same bytes ( for these sizes every footprint's sum is exact, so the
	// pyramid's other order of additions cannot round differently )
	nvTestProportionalOnly = true;
	idBinaryImage scan( "nvselftest_scan" );
	scan.DeriveNormalVarianceFrom( base );
	nvTestProportionalOnly = false;
	int scanBlocks = 0;
	for( int i = 0; i < nv.NumImages() && i < scan.NumImages(); i++ )
	{
		const bimageImage_t& level = nv.GetImageHeader( i );
		const int blocks = ( ( level.width + 3 ) / 4 ) * ( ( level.height + 3 ) / 4 );
		for( int b = 0; b < blocks; b++ )
		{
			scanBlocks += ( memcmp( nv.GetImageData( i ) + b * 16, scan.GetImageData( i ) + b * 16, 16 ) != 0 ) ? 1 : 0;
		}
	}
	checks++;
	if( scanBlocks != 0 || scan.NumImages() != nv.NumImages() )
	{
		failed++;
		notes += va( " %d blocks differ from the proportional scan;", scanBlocks );
	}

	// what the probe prints: the largest 2 sigma^2 and the blocks with red, per level
	idStr levels;
	for( int i = 1; i < nv.NumImages(); i++ )
	{
		nvLevelStats_t stats;
		R_NormalVarianceLevelStats( nv, i, stats );
		levels += va( " %dx%d:%.4f/%d", stats.width, stats.height, stats.max2s2, stats.redBlocks );
		if( kind == NVT_FLAT && ( stats.max2s2 != 0.0 || stats.redBlocks != 0 ) )
		{
			failed++;
			notes += va( " level %d not 0;", i );
		}
	}
	checks++;

	common->Printf( "  %s %-30s %d levels, worst %.2f steps;%s%s\n", failed ? "FAIL" : "ok  ", label, nv.NumImages(), worstSteps, notes.c_str(), levels.c_str() );
	return failed;
}

/*
========================
R_NormalVarianceSelfTest
========================
*/
static void R_NormalVarianceSelfTest()
{
	common->Printf( "normalVarianceProbe self-test ( per case: levels, the worst error in 5-bit steps, then per level k >= 1 size:largest 2s2/blocks with red )\n" );
	int failed = 0;
	int checks = 0;
	for( int mode = 0; mode < 2; mode++ )
	{
		const bool mode1 = ( mode == 1 );
		const char* m = mode1 ? "m1" : "m0";
		failed += R_NVTestCase( va( "flat 64x64 %s", m ), NVT_FLAT, 64, 64, mode1, 0, 0, checks );
		failed += R_NVTestCase( va( "flat 512x64 %s", m ), NVT_FLAT, 512, 64, mode1, 0, 0, checks );
		failed += R_NVTestCase( va( "checker 95/160 64x64 %s", m ), NVT_CHECKER, 64, 64, mode1, 95, 160, checks );
		failed += R_NVTestCase( va( "checker 115/140 64x64 %s", m ), NVT_CHECKER, 64, 64, mode1, 115, 140, checks );
		failed += R_NVTestCase( va( "checker 55/200 64x64 %s", m ), NVT_CHECKER, 64, 64, mode1, 55, 200, checks );
		failed += R_NVTestCase( va( "checker 95/160 512x64 %s", m ), NVT_CHECKER, 512, 64, mode1, 95, 160, checks );
		failed += R_NVTestCase( va( "checker 95/160 50x50 %s", m ), NVT_CHECKER, 50, 50, mode1, 95, 160, checks );
		failed += R_NVTestCase( va( "noise 64x64 %s", m ), NVT_NOISE, 64, 64, mode1, 32, 223, checks );
		failed += R_NVTestCase( va( "noise 50x50 %s", m ), NVT_NOISE, 50, 50, mode1, 32, 223, checks );
		failed += R_NVTestCase( va( "noise 512x64 %s", m ), NVT_NOISE, 512, 64, mode1, 32, 223, checks );
		failed += R_NVTestCase( va( "noise 24x96 %s", m ), NVT_NOISE, 24, 96, mode1, 0, 255, checks );
		// review fix ( F4 ): the pyramid's smallest and thinnest power-of-two chains, and one the scan keeps
		failed += R_NVTestCase( va( "noise 4x4 %s", m ), NVT_NOISE, 4, 4, mode1, 0, 255, checks );
		failed += R_NVTestCase( va( "noise 8x8 %s", m ), NVT_NOISE, 8, 8, mode1, 0, 255, checks );
		failed += R_NVTestCase( va( "noise 4x256 %s", m ), NVT_NOISE, 4, 256, mode1, 32, 223, checks );
		failed += R_NVTestCase( va( "noise 256x4 %s", m ), NVT_NOISE, 256, 4, mode1, 32, 223, checks );
		failed += R_NVTestCase( va( "noise 2x2 %s", m ), NVT_NOISE, 2, 2, mode1, 0, 255, checks );
	}

	// review fix ( F1 ): the key's slicing-by-8 CRC-32 equals idLib's byte loop, at every length and alignment
	{
		idTempArray<byte> data( 1 << 20 );
		unsigned int seed = 777u;
		for( unsigned int t = 0; t < data.Num(); t++ )
		{
			seed = seed * 1664525u + 1013904223u;
			data[t] = ( byte )( seed >> 24 );
		}
		int mismatches = 0;
		for( int offset = 0; offset < 8; offset++ )
		{
			for( int length = 0; length <= 80; length++ )
			{
				unsigned int reference;
				CRC32_InitChecksum( reference );
				CRC32_UpdateChecksum( reference, data.Ptr() + offset, length );
				mismatches += ( R_NormalVarianceCRC32( 0xFFFFFFFFu, data.Ptr() + offset, length ) != reference ) ? 1 : 0;
			}
		}
		unsigned int reference;
		CRC32_InitChecksum( reference );
		const uint64 t0 = Sys_Microseconds();
		CRC32_UpdateChecksum( reference, data.Ptr() + 3, data.Num() - 3 );
		const uint64 t1 = Sys_Microseconds();
		const uint32 sliced = R_NormalVarianceCRC32( 0xFFFFFFFFu, data.Ptr() + 3, data.Num() - 3 );
		const uint64 t2 = Sys_Microseconds();
		mismatches += ( sliced != reference ) ? 1 : 0;
		checks++;
		failed += ( mismatches != 0 ) ? 1 : 0;
		common->Printf( "  %s key CRC-32: slicing-by-8 against idLib's byte loop, 648 lengths and alignments and 1 MB: %d differ; 1 MB in %.2f ms against %.2f ms\n",
						mismatches ? "FAIL" : "ok  ", mismatches, ( t2 - t1 ) / 1000.0, ( t1 - t0 ) / 1000.0 );
	}

	// the bake's cost: 1024 x 1024 and 2048 x 2048 noise maps in both modes, the pyramid against the proportional scan
	// ( the scan was the only way before the review fix ), with the blocks the two write differently
	for( int sizeIndex = 0; sizeIndex < 2; sizeIndex++ )
	{
		const int size = 1024 << sizeIndex;
		idTempArray<byte> picture( size * size * 4 );
		unsigned int seed = 12345u;
		for( int t = 0; t < size * size; t++ )
		{
			seed = seed * 1664525u + 1013904223u;
			picture[t * 4 + 0] = ( byte )( 64 + ( ( seed >> 8 ) & 127 ) );
			picture[t * 4 + 1] = ( byte )( 64 + ( ( seed >> 16 ) & 127 ) );
			picture[t * 4 + 2] = 255;
			picture[t * 4 + 3] = 255;
		}
		for( int mode = 0; mode < 2; mode++ )
		{
			idBinaryImage base( "nvselftest_timing" );
			R_NVTestMakeBase( base, picture.Ptr(), size, size, mode == 1 );
			idBinaryImage nv( "nvselftest_timing_nv" );
			idBinaryImage scan( "nvselftest_timing_scan" );
			const uint64 t0 = Sys_Microseconds();
			const uint32 key = R_NormalVarianceBaseCRC( base );
			const uint64 t1 = Sys_Microseconds();
			const bool derived = nv.DeriveNormalVarianceFrom( base );
			const uint64 t2 = Sys_Microseconds();
			nvTestProportionalOnly = true;
			const bool scanned = scan.DeriveNormalVarianceFrom( base );
			nvTestProportionalOnly = false;
			const uint64 t3 = Sys_Microseconds();
			int differ = 0;
			int worstStep = 0;
			for( int i = 0; derived && scanned && i < nv.NumImages(); i++ )
			{
				const bimageImage_t& level = nv.GetImageHeader( i );
				const int blocks = ( ( level.width + 3 ) / 4 ) * ( ( level.height + 3 ) / 4 );
				const byte* a = nv.GetImageData( i );
				const byte* b = scan.GetImageData( i );
				for( int k = 0; k < blocks; k++ )
				{
					if( memcmp( a + k * 16, b + k * 16, 16 ) != 0 )
					{
						differ++;
						worstStep = Max( worstStep, Max( idMath::Abs( ( a[k * 16 + 9] >> 3 ) - ( b[k * 16 + 9] >> 3 ) ), idMath::Abs( ( a[k * 16 + 11] >> 3 ) - ( b[k * 16 + 11] >> 3 ) ) ) );
					}
				}
			}
			checks++;
			if( !derived || !scanned || key == 0 )
			{
				failed++;
			}
			common->Printf( "  %s timing %dx%d m%d: %d levels, key %.1f ms, derive %.1f ms ( the proportional scan %.1f ms ); %d blocks differ from the scan, by up to %d steps\n",
							( derived && scanned ) ? "ok  " : "FAIL", size, size, mode, base.NumImages(), ( t1 - t0 ) / 1000.0, ( t2 - t1 ) / 1000.0, ( t3 - t2 ) / 1000.0, differ, worstStep );
		}
	}

	if( failed == 0 )
	{
		common->Printf( "normalVarianceProbe self-test: PASS, %d checks\n", checks );
	}
	else
	{
		common->Printf( "normalVarianceProbe self-test: FAIL, %d of %d checks\n", failed, checks );
	}
}

/*
========================
R_NormalVarianceLoadedCensus

normalVarianceProbe loaded: the loaded normal maps by state, so a check can see a changed setting reach them all
========================
*/
static void R_NormalVarianceLoadedCensus()
{
	const bool on = image_normalVariance.GetBool();
	int bumps = 0;
	int fromSide = 0;
	int fromBase = 0;
	int wanted = 0;
	int other = 0;
	int intrinsic = 0;
	idStr examples;
	int listed = 0;
	for( int i = 0; i < globalImages->images.Num(); i++ )
	{
		const idImage* image = globalImages->images[i];
		if( image == NULL || !image->IsLoaded() || image->GetUsage() != TD_BUMP )
		{
			continue;
		}
		bumps++;
		if( image->GetName()[0] == '_' )
		{
			intrinsic++;		// _flat and the like: made by a generator, red 0, never baked
			continue;
		}
		const idImageOpts& opts = image->GetOpts();
		if( opts.textureType != DTT_2D || opts.format != FMT_DXT5 || opts.numLevels < 2 || ( opts.colorFormat != CFM_NORMAL_DXT5 && opts.colorFormat != CFM_NORMAL_DXT5_NV ) )
		{
			other++;
			continue;
		}
		if( opts.colorFormat == CFM_NORMAL_DXT5_NV )
		{
			fromSide++;
			if( !on && listed < 8 )
			{
				examples += va( " %s", image->GetName() );
				listed++;
			}
			continue;
		}
		fromBase++;
		wanted += image->NormalVarianceWanted() ? 1 : 0;
		if( on && listed < 8 )
		{
			examples += va( " %s", image->GetName() );
			listed++;
		}
	}
	common->Printf( "normalVarianceProbe loaded: image_normalVariance %d; %d normal maps loaded: %d from their side files, %d from their bases ( %d waiting for a side file the backend may not make ), %d not chains the bake takes, %d intrinsic\n",
					on ? 1 : 0, bumps, fromSide, fromBase, wanted, other, intrinsic );
	if( listed > 0 )
	{
		common->Printf( "  not in the setting's state:%s\n", examples.c_str() );
	}
}

/*
========================
R_NormalVarianceCompareSideFiles

normalVarianceProbe compare: every _nv side file the search paths list under generated/, against its base: is its key
the base's key as this build computes it, and does this build derive the same blocks ( how many differ, and by how many
5-bit steps of red; every bit but red's must be the same )
========================
*/
static void R_NormalVarianceCompareSideFiles()
{
	idFileList* files = fileSystem->ListFilesTree( "generated", ".bimage", true, true );
	int sideFiles = 0;
	int noBase = 0;
	int keyed = 0;
	int stale = 0;
	int refused = 0;
	int filesDiffer = 0;
	int blocks = 0;
	int blocksDiffer = 0;
	int otherBits = 0;
	int worstStep = 0;
	int printed = 0;
	uint64 deriveUs = 0;
	uint64 keyUs = 0;
	for( int f = 0; f < files->GetList().Num(); f++ )
	{
		idStr sideName = files->GetList()[f];
		const int generatedSuffix = sideName.Find( '#' );
		if( generatedSuffix < 0 || idStr::FindText( sideName.c_str() + generatedSuffix, "_nv", false ) == -1 || !sideName.StripLeadingOnce( "generated/images/" ) )
		{
			continue;
		}
		sideName.StripFileExtension();		// .bimage
		idStr baseName = sideName;
		idStr extension;
		baseName.ExtractFileExtension( extension );
		baseName.StripFileExtension();
		if( !baseName.StripTrailingOnce( "_nv" ) )
		{
			continue;
		}
		if( extension.Length() > 0 )
		{
			baseName.SetFileExtension( extension );
		}

		idBinaryImage base( baseName );
		idBinaryImage onDisk( sideName );
		if( base.LoadFromGeneratedFile( FILE_NOT_FOUND_TIMESTAMP ) == FILE_NOT_FOUND_TIMESTAMP )
		{
			noBase++;
			continue;
		}
		if( onDisk.LoadFromGeneratedFile( FILE_NOT_FOUND_TIMESTAMP ) == FILE_NOT_FOUND_TIMESTAMP )
		{
			continue;
		}
		sideFiles++;
		const uint64 t0 = Sys_Microseconds();
		const uint32 key = R_NormalVarianceBaseCRC( base );
		const uint64 t1 = Sys_Microseconds();
		idBinaryImage nv( sideName );
		const bool derived = nv.DeriveNormalVarianceFrom( base );
		const uint64 t2 = Sys_Microseconds();
		keyUs += t1 - t0;
		deriveUs += t2 - t1;
		if( onDisk.GetFileHeader().sourceFileTime != ( ID_TIME_T )key )
		{
			stale++;		// its base changed since: a load would derive it again
			continue;
		}
		keyed++;
		if( !derived || nv.NumImages() != onDisk.NumImages() )
		{
			refused++;
			continue;
		}
		int fileBlocks = 0;
		int fileWorst = 0;
		for( int i = 0; i < nv.NumImages(); i++ )
		{
			const bimageImage_t& level = nv.GetImageHeader( i );
			const int levelBlocks = ( ( level.width + 3 ) / 4 ) * ( ( level.height + 3 ) / 4 );
			if( onDisk.GetImageHeader( i ).dataSize < levelBlocks * 16 )
			{
				fileBlocks += levelBlocks;
				continue;
			}
			const byte* a = nv.GetImageData( i );
			const byte* b = onDisk.GetImageData( i );
			for( int k = 0; k < levelBlocks; k++, a += 16, b += 16 )
			{
				blocks++;
				if( memcmp( a, b, 16 ) == 0 )
				{
					continue;
				}
				fileBlocks++;
				const int step = Max( idMath::Abs( ( a[9] >> 3 ) - ( b[9] >> 3 ) ), idMath::Abs( ( a[11] >> 3 ) - ( b[11] >> 3 ) ) );
				fileWorst = Max( fileWorst, step );
				if( memcmp( a, b, 9 ) != 0 || ( a[9] & 0x07 ) != ( b[9] & 0x07 ) || a[10] != b[10] || ( a[11] & 0x07 ) != ( b[11] & 0x07 ) || memcmp( a + 12, b + 12, 4 ) != 0 )
				{
					otherBits++;
				}
			}
		}
		if( fileBlocks > 0 )
		{
			filesDiffer++;
			blocksDiffer += fileBlocks;
			worstStep = Max( worstStep, fileWorst );
			if( printed++ < 20 )
			{
				common->Printf( "  %s: %d blocks differ, by up to %d steps\n", sideName.c_str(), fileBlocks, fileWorst );
			}
		}
	}
	fileSystem->FreeFileList( files );
	common->Printf( "normalVarianceProbe compare: %d side files with a base ( %d without ): %d keyed to their base by this build's key, %d stale; of the keyed, %d refused, %d differ from this build's derivation in %d of %d blocks, by up to %d steps of red, %d blocks in other bits; keys %.1f ms, derivations %.1f ms in all\n",
					sideFiles, noBase, keyed, stale, refused, filesDiffer, blocksDiffer, blocks, worstStep, otherBits, keyUs / 1000.0, deriveUs / 1000.0 );
}

/*
========================
normalVarianceProbe

normalVarianceProbe <normal map>: the image's base file as a 2D TD_BUMP image resolves it ( mode 1's name first when
image_mipFilter is set, then mode 0's, the shipped fallback ), its key, the state of its _nv side file, and per level the
blocks with red and the mean and largest 2 sigma^2 the bake gives it. normalVarianceProbe loaded: the loaded normal maps
by state. normalVarianceProbe compare: the side files on disk against this build. Without an argument: the self-test
========================
*/
CONSOLE_COMMAND( normalVarianceProbe, "WP-J12: normalVarianceProbe <normal map> prints per mip level the mean and largest 2 sigma^2 the bake gives it and the blocks it patches, and its _nv side file's state; 'loaded' counts the loaded normal maps by state, 'compare' checks every side file on disk against this build; without an argument it runs the bake's self-test", NULL )
{
	if( args.Argc() < 2 )
	{
		R_NormalVarianceSelfTest();
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "loaded" ) == 0 )
	{
		R_NormalVarianceLoadedCensus();
		return;
	}
	if( idStr::Icmp( args.Argv( 1 ), "compare" ) == 0 )
	{
		R_NormalVarianceCompareSideFiles();
		return;
	}

	// review fix ( F6 ): the name as ImageFromFile takes it, so a path copied from a material finds its file
	idStr imageName = args.Argv( 1 );
	const char* imageFormats[] = { ".tga", ".jpg", ".png", ".exr", ".hdr" };
	for( const char* extension : imageFormats )
	{
		imageName.Replace( extension, "" );
	}
	imageName.BackSlashesToSlashes();

	idBinaryImage base( "" );
	idStr generatedName;
	bool found = false;
	for( int mode = ( image_mipFilter.GetInteger() != 0 ) ? 1 : 0; mode >= 0 && !found; mode-- )
	{
		generatedName = imageName;
		idImage::GetGeneratedName( generatedName, TD_BUMP, CF_2D, mode );
		base.SetName( generatedName );
		found = ( base.LoadFromGeneratedFile( FILE_NOT_FOUND_TIMESTAMP ) != FILE_NOT_FOUND_TIMESTAMP );
	}
	if( !found )
	{
		common->Printf( "normalVarianceProbe: no generated TD_BUMP file for '%s'\n", args.Argv( 1 ) );
		return;
	}

	const bimageFile_t& header = base.GetFileHeader();
	const uint64 t0 = Sys_Microseconds();
	const uint32 key = R_NormalVarianceBaseCRC( base );
	const uint64 t1 = Sys_Microseconds();
	common->Printf( "normalVarianceProbe %s: %d x %d, %d levels, format %d, colour format %d, key %08x ( %.2f ms )\n", generatedName.c_str(), header.width, header.height, header.numLevels, header.format, header.colorFormat, key, ( t1 - t0 ) / 1000.0 );
	if( !R_NormalVarianceEligible( base ) )
	{
		common->Printf( "  not a chain the bake takes ( 2D DXT5 CFM_NORMAL_DXT5, more than one level ): it loads as it is\n" );
		return;
	}

	idStr sideName;
	R_NormalVarianceSideName( sideName, generatedName );
	idBinaryImage nv( sideName );
	const uint64 t2 = Sys_Microseconds();
	nv.DeriveNormalVarianceFrom( base );
	const uint64 t3 = Sys_Microseconds();

	idBinaryImage onDisk( sideName );
	if( onDisk.LoadFromGeneratedFile( FILE_NOT_FOUND_TIMESTAMP ) == FILE_NOT_FOUND_TIMESTAMP )
	{
		common->Printf( "  side file %s: none yet; the derivation took %.2f ms\n", sideName.c_str(), ( t3 - t2 ) / 1000.0 );
	}
	else
	{
		const bool keyed = ( onDisk.GetFileHeader().sourceFileTime == ( ID_TIME_T )key );
		bool same = ( onDisk.NumImages() == nv.NumImages() && onDisk.GetFileHeader().colorFormat == CFM_NORMAL_DXT5_NV );
		for( int i = 0; same && i < nv.NumImages(); i++ )
		{
			const bimageImage_t& a = onDisk.GetImageHeader( i );
			const bimageImage_t& b = nv.GetImageHeader( i );
			same = ( a.level == b.level && a.width == b.width && a.height == b.height && a.dataSize >= R_NormalVarianceBlockBytes( b )
					 && memcmp( onDisk.GetImageData( i ), nv.GetImageData( i ), R_NormalVarianceBlockBytes( b ) ) == 0 );
		}
		common->Printf( "  side file %s: key %08x, %s the base; its blocks %s this derivation ( %.2f ms )\n", sideName.c_str(), ( uint32 )onDisk.GetFileHeader().sourceFileTime,
						keyed ? "matches" : "STALE against", same ? "equal" : "DIFFER from", ( t3 - t2 ) / 1000.0 );
	}

	common->Printf( "  level   size        blocks  with red  mean 2s2  largest 2s2\n" );
	for( int i = 0; i < nv.NumImages(); i++ )
	{
		nvLevelStats_t stats;
		R_NormalVarianceLevelStats( nv, i, stats );
		common->Printf( "  %5d   %4d x %-4d  %6d  %8d  %8.5f  %8.5f\n", i, stats.width, stats.height, stats.blocks, stats.redBlocks, stats.mean2s2, stats.max2s2 );
	}
}
