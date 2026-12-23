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
#include "../framework/AtomicFileStage.h"
#include <atomic>					// WP-J12c, review fix F3: the temporary files' sequence
#if !defined( _WIN32 )
	#include <unistd.h>				// getpid
#endif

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

WP-J12b ( "Stretched Distant Highlights", 2026-12-01 ): blue holds the direction of the same lost spread, a in [-1, 1]
( +1: the spread lies along the map's x, the tangent; -1: along y ), from the variances of the level-0 unit normals' x
and y over each texel's footprint ( R_NormalVarianceTexel ). Its two 5-bit endpoints are fitted under green's indices as
red's are, each texel weighted by its widening; 15 is neutral ( the GPU expands it to 123 / 255, which the shaders read
as a = 0 ), 0 and 30 the ends. Level 0 stores 15, so the sampler's blend of level 0 into level 1 stays neutral. Red is
WP-J12's to the bit. The side file is named _nv2, so WP-J12's _nv files are neither read nor overwritten.

WP-J12c ( "pack it into the textures at conversion time, keep side files only for retail" ): a normal map converted
from its source picture, by the engine or by rbdmap, is packed: the same bake written into its own generated file, which
keeps its name, header ( CFM_NORMAL_DXT5 ), source time and the encoders' level sizes, with a 16-byte trailer after its
last level ( NormalVariance.h ). An own base converted before this build is packed in place at its first load with the
setting on. A base without a source ( retail ) keeps its _nv2 side file. The shaders read red and blue only with the
setting on, so a packed map needs no reload when it flips.

================================================================================================
*/

#if !defined( DMAP )
// on by default since 2026-12-01 ( the owner: "Distant Bump Roughness: on by default" ), round: the lit shaders' _def rows
// carry its round widening as constants ( RenderBackend.cpp, the per-view latch ); the stretched mode is an option
idCVar image_normalVariance( "image_normalVariance", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-J12: 1 = the lit shaders widen distant highlights by the bumpiness each smaller mip of a normal map lost ( red ) and its direction ( blue ): baked into the normal map's own generated file when it is converted from its source ( WP-J12c ), or for a normal map without a source into an _nv2 side file made at its first load ( takes effect at the next map load or with reloadImages )" );
// ---- TRACK J ( WP-J12b ) ----
// live, per view ( RenderBackend.cpp: rpShading.z bit 32, set only beside image_normalVariance's bit 16 ); no ARCHIVE, the
// System Options panel keeps its own lines ( the director's decision 7 ). Off by default since 2026-12-01: on, the view
// takes the _ext twins, whose registers cost about 0.1 ms a frame on the retail views; round is in the _def rows
idCVar r_normalVarianceAniso( "r_normalVarianceAniso", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-J12b: 1 = with image_normalVariance on, the direct lights' highlights take the distant widening shaped by the direction of the bumps the mips lost ( the normal map's blue ): ridged or brushed surfaces keep a long highlight across their ridges at a distance. Live" );
// ---- END TRACK J ( WP-J12b ) ----

/*
========================
R_NormalVariancePacifierBegin, R_NormalVariancePacifierStep, R_NormalVariancePacifierEnd

the reviews of 2026-12-01 ( Neon 1 ): the load pacifier fed by a bake that its caller shows ( the main thread at a
level load: a side file's derivation, a pack in place, a conversion's pack; never the backend's first bind or another
thread, J-c's F1 ). Begin puts the bake's size on the pacifier and starts its bar again, Step is the bake's
nvBakeProgressFn_t, End prints one line after the bake, so a log shows the pacifier was fed. Main thread only, as the
pacifier is
========================
*/
static int		nvPacifierSteps = 0;
static float	nvPacifierDone = 0.0f;
static uint64	nvPacifierStart = 0;

void R_NormalVariancePacifierBegin( int width, int height )
{
	nvPacifierSteps = 0;
	nvPacifierDone = 0.0f;
	nvPacifierStart = Sys_Microseconds();
	common->LoadPacifierBinarizeInfo( va( "(%d x %d) - normal variance", width, height ) );
	common->LoadPacifierBinarizeProgress( 0.0f );
}

void R_NormalVariancePacifierStep( int level, int numLevels, float done )
{
	nvPacifierSteps++;
	nvPacifierDone = done;
	common->LoadPacifierBinarizeMiplevel( level, numLevels );
	common->LoadPacifierBinarizeProgress( done );
}

void R_NormalVariancePacifierEnd( const char* name )
{
	common->Printf( "  normal variance bake on the load pacifier: %s, %d progress steps to %.0f %%, %.1f ms\n", name, nvPacifierSteps, nvPacifierDone * 100.0f, ( Sys_Microseconds() - nvPacifierStart ) / 1000.0 );
}
#endif

extern idCVar image_highQualityCompression;		// BinaryImage.cpp: the encoder Load2DFromMemory takes ( the self-test, fix F5 )

static const double NV_CAP = 0.18;		// NORMAL_VARIANCE_CAP, in double for the bake

// ---- TRACK J ( WP-J12b ) ----
// the sums the bake carries per texel: x, y and z of the level-0 unit normals ( WP-J12, red ), then x^2 and y^2 ( blue )
static const int NV_SUMS = 5;

// a footprint whose mean normal lies within about 6 degrees of the surface ( 1 - m^2 < 0.01 along an axis ) divides that
// axis's variance by at most 100 ( R_NormalVarianceTexel )
static const double NV_TILT_FLOOR = 0.01;

// blue's 5-bit encoding of a: b = 15 ( 1 + a ), 15 neutral, the ends 0 and 30 ( 31 would decode past +1 )
static const int NV_BLUE_NEUTRAL = 15;
static const int NV_BLUE_MAX = 30;

// the census's floor ( normalVarianceProbe loaded ): a normal map whose mean 2 sigma^2 at levels 2 to 4 is below it is
// too flat for its direction to matter, and is not ranked
static const double NV_CENSUS_FLOOR = 0.005;

// the bake's temporary memory at its peak in the last derivation, for the self-test's report. WP-J12c: one a thread, as a
// conversion packs on whatever thread runs it ( the game thread and the backend's first bind at once )
static thread_local int64 nvDerivePeakBytes = 0;
// ---- END TRACK J ( WP-J12b ) ----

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

static ID_INLINE bool R_NormalVarianceFormatSupported( int format )
{
	return ( format == FMT_DXT5 || format == FMT_RGBA8 || format == FMT_BC7 );
}

static int R_NormalVarianceLevelBytes( const bimageImage_t& img, int format )
{
	if( format == FMT_RGBA8 )
	{
		return img.width * img.height * 4;
	}
	return R_NormalVarianceBlockBytes( img );
}

/*
========================
R_NormalVarianceEligible
========================
*/
bool R_NormalVarianceEligible( const idBinaryImage& base )
{
	const bimageFile_t& header = base.GetFileHeader();
	if( header.textureType != DTT_2D || !R_NormalVarianceFormatSupported( header.format ) || header.colorFormat != CFM_NORMAL_DXT5 )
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
		if( img.dataSize < R_NormalVarianceLevelBytes( img, header.format ) )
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
	const bool knownFormat = R_NormalVarianceFormatSupported( header.format );

	uint32 crc = 0xFFFFFFFFu;		// CRC32_InitChecksum
	const int headerFields[6] = { header.textureType, header.format, header.colorFormat, header.width, header.height, header.numLevels };
	crc = R_NormalVarianceCRC32( crc, headerFields, sizeof( headerFields ) );
	for( int i = 0; i < base.NumImages(); i++ )
	{
		const bimageImage_t& img = base.GetImageHeader( i );
		// the encoder's level bytes, not its dataSize: the tail a load adds is not the file's ( above )
		const int bytes = knownFormat ? Min( img.dataSize, R_NormalVarianceLevelBytes( img, header.format ) ) : img.dataSize;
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
	sideName += NORMAL_VARIANCE_SIDE_SUFFIX;		// WP-J12b: _nv2
	if( extension.Length() > 0 )
	{
		sideName.SetFileExtension( extension );
	}
}

/*
========================
R_NormalVarianceTexel

WP-J12b: one texel of a level k >= 1 from the sums of the level-0 unit normals under it ( x, y, z, x^2, y^2; s ) and
their count. Out: e, red's value, formed as WP-J12 forms it ( the same expressions, bit for bit ); k = 2 sigma^2 before
red's quantisation, the weight of the texel in blue's fit; a, the anisotropy blue stores ( the director's decision 3 ).
For a: the variances of x and y over the footprint, each divided by 1 - m^2 of the normalised mean's matching component,
so that a round spread about a tilted mean reads as round ( exact where the tilt lies along one axis ); then
a = s ( 1 - min( 2 Vminor, cap ) / k ), s the sign of Vx - Vy, so the narrow axis keeps exactly its own widening and the
wide one takes the rest up to the cap ( below the cap, ( Vx - Vy ) / ( Vx + Vy ) to first order ). The magnitude is held
to 0..1: a tilted footprint can give 2 Vminor a little above k, which is a round spread, not one of the other sign.
Where k is 0 a does not matter: 0 here, and no weight in the fit
========================
*/
static ID_INLINE void R_NormalVarianceTexel( const double* s, double count, float& e, float& k, float& a )
{
	const double r = sqrt( s[0] * s[0] + s[1] * s[1] + s[2] * s[2] ) / count;
	const double twoSigma2 = R_NormalVarianceFromLength( r );
	e = ( float )sqrt( twoSigma2 / NV_CAP );
	k = ( float )twoSigma2;
	a = 0.0f;
	if( twoSigma2 <= 0.0 )
	{
		return;
	}
	// in few divisions ( the bake forms this for every texel of every level k >= 1 )
	const double invCount = 1.0 / count;
	const double meanX = s[0] * invCount;
	const double meanY = s[1] * invCount;
	const double vx = Max( s[3] * invCount - meanX * meanX, 0.0 );
	const double vy = Max( s[4] * invCount - meanY * meanY, 0.0 );
	// the tilt: 1 - m^2 of the normalised mean m = mean / r, per axis
	double dx = 1.0;
	double dy = 1.0;
	if( r > 1.0e-6 )
	{
		const double invR2 = 1.0 / ( r * r );
		dx = Max( 1.0 - meanX * meanX * invR2, NV_TILT_FLOOR );
		dy = Max( 1.0 - meanY * meanY * invR2, NV_TILT_FLOOR );
	}
	// vx / dx against vy / dy, compared without dividing
	const double cx = vx * dy;
	const double cy = vy * dx;
	if( cx == cy )
	{
		return;
	}
	const double vMinor = ( cx > cy ) ? vy / dy : vx / dx;
	const double magnitude = Max( 0.0, Min( 1.0, 1.0 - Min( 2.0 * vMinor, NV_CAP ) / twoSigma2 ) );
	a = ( float )( ( cx > cy ) ? magnitude : -magnitude );
}

/*
========================
nvBakeTicker_t

the reviews of 2026-12-01 ( Neon 1 ): the bake's progress in texels, the level-0 texels its sums read and the texels of
the blocks it patches, handed to the caller's nvBakeProgressFn_t about once a row of blocks. With no function it only
skips, so a bake no pacifier shows ( the backend's first bind, another thread, rbdmap, the probe ) runs as before
========================
*/
struct nvBakeTicker_t
{
	nvBakeProgressFn_t	fn = NULL;
	int					numLevels = 0;
	double				total = 1.0;
	double				done = 0.0;

	void Step( int level, double texels )
	{
		if( fn != NULL )
		{
			done += texels;
			fn( level, numLevels, ( float )Min( done / total, 1.0 ) );
		}
	}
};

/*
========================
R_NormalVarianceScanRows

the level-0 rows R_NormalVarianceLevel reads for a level hk texels high: each texel's footprint, which overlap where
h0 is not a multiple of hk
========================
*/
static int64 R_NormalVarianceScanRows( int h0, int hk )
{
	int64 rows = 0;
	for( int y = 0; y < hk; y++ )
	{
		const int y0 = ( int )( ( ( int64 )y * h0 ) / hk );
		const int y1 = Max( y0 + 1, ( int )( ( ( int64 )( y + 1 ) * h0 + hk - 1 ) / hk ) );
		rows += y1 - y0;
	}
	return rows;
}

/*
========================
R_NormalVarianceLevel

e, k and a ( R_NormalVarianceTexel ) of every texel of a level of logical size wk x hk, 3 floats a texel in texelOut:
the level-0 unit normals averaged over the texel's footprint, in proportion for any size ( exactly 2^k x 2^k for a power
of two; a side of 1 texel takes its whole axis ). rgba0 is level 0 decoded, pitch0 texels a row; colSum holds
NV_SUMS * w0 doubles. ticker counts the level-0 texels read, a texel row of the level at a time
========================
*/
static void R_NormalVarianceLevel( const byte* rgba0, int pitch0, int w0, int h0, int wk, int hk, float* texelOut, double* colSum, nvBakeTicker_t& ticker, int level )
{
	const nvNormalTable_t& table = R_NormalVarianceTable();
	for( int y = 0; y < hk; y++ )
	{
		const int y0 = ( int )( ( ( int64 )y * h0 ) / hk );
		const int y1 = Max( y0 + 1, ( int )( ( ( int64 )( y + 1 ) * h0 + hk - 1 ) / hk ) );
		ticker.Step( level, ( double )( y1 - y0 ) * w0 );

		memset( colSum, 0, sizeof( double ) * NV_SUMS * w0 );
		for( int row = y0; row < y1; row++ )
		{
			const byte* texel = rgba0 + ( size_t )row * pitch0 * 4;
			double* sum = colSum;
			for( int column = 0; column < w0; column++, texel += 4, sum += NV_SUMS )
			{
				const float* n = table.n[texel[3] * 256 + texel[1]];
				sum[0] += n[0];
				sum[1] += n[1];
				sum[2] += n[2];
				sum[3] += ( double )n[0] * n[0];		// WP-J12b
				sum[4] += ( double )n[1] * n[1];
			}
		}

		for( int x = 0; x < wk; x++ )
		{
			const int x0 = ( int )( ( ( int64 )x * w0 ) / wk );
			const int x1 = Max( x0 + 1, ( int )( ( ( int64 )( x + 1 ) * w0 + wk - 1 ) / wk ) );
			double m[NV_SUMS] = { 0.0, 0.0, 0.0, 0.0, 0.0 };
			for( int column = x0; column < x1; column++ )
			{
				const double* sum = colSum + column * NV_SUMS;
				m[0] += sum[0];
				m[1] += sum[1];
				m[2] += sum[2];
				m[3] += sum[3];
				m[4] += sum[4];
			}
			const double count = ( double )( x1 - x0 ) * ( double )( y1 - y0 );
			float* out = texelOut + ( y * wk + x ) * 3;
			R_NormalVarianceTexel( m, count, out[0], out[1], out[2] );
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
static double* R_NormalVarianceLevel1Sums( const byte* blocks0, int w0, int h0, nvBakeTicker_t& ticker )
{
	const int w1 = w0 >> 1;
	const int h1 = h0 >> 1;
	// fix F3: every size in size_t ( 40 bytes a level-1 texel overflows int at 16384 x 16384 )
	double* sums = ( double* )Mem_ClearedAlloc( sizeof( double ) * NV_SUMS * ( size_t )w1 * ( size_t )h1, TAG_TEMP );
	byte* rows = ( byte* )Mem_Alloc( ( size_t )w0 * 4 * 4, TAG_TEMP );
	const nvNormalTable_t& table = R_NormalVarianceTable();
	idDxtDecoder decoder;
	for( int by = 0; by < h0 / 4; by++ )
	{
		ticker.Step( 1, 4.0 * w0 );		// the reviews of 2026-12-01: a row of blocks of level 0, for level 1's sums
		decoder.DecompressImageDXT5( blocks0 + ( size_t )by * ( w0 / 4 ) * 16, rows, w0, 4 );
		for( int row = 0; row < 4; row++ )
		{
			double* out = sums + ( size_t )( by * 2 + ( row >> 1 ) ) * w1 * NV_SUMS;
			const byte* texel = rows + row * w0 * 4;
			for( int x = 0; x < w0; x++, texel += 4 )
			{
				const float* n = table.n[texel[3] * 256 + texel[1]];
				double* sum = out + ( x >> 1 ) * NV_SUMS;
				sum[0] += n[0];
				sum[1] += n[1];
				sum[2] += n[2];
				sum[3] += ( double )n[0] * n[0];		// WP-J12b
				sum[4] += ( double )n[1] * n[1];
			}
		}
	}
	Mem_Free( rows );
	return sums;
}

static double* R_NormalVarianceLevel1SumsRGBA8( const byte* rgba0, int w0, int h0, nvBakeTicker_t& ticker )
{
	const int w1 = w0 >> 1;
	const int h1 = h0 >> 1;
	double* sums = ( double* )Mem_ClearedAlloc( sizeof( double ) * NV_SUMS * ( size_t )w1 * ( size_t )h1, TAG_TEMP );
	const nvNormalTable_t& table = R_NormalVarianceTable();
	for( int y = 0; y < h0; y++ )
	{
		ticker.Step( 1, ( double )w0 );
		double* out = sums + ( size_t )( y >> 1 ) * w1 * NV_SUMS;
		const byte* texel = rgba0 + ( size_t )y * w0 * 4;
		for( int x = 0; x < w0; x++, texel += 4 )
		{
			const float* n = table.n[texel[3] * 256 + texel[1]];
			double* sum = out + ( x >> 1 ) * NV_SUMS;
			sum[0] += n[0];
			sum[1] += n[1];
			sum[2] += n[2];
			sum[3] += ( double )n[0] * n[0];
			sum[4] += ( double )n[1] * n[1];
		}
	}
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
			double s[NV_SUMS] = { 0.0, 0.0, 0.0, 0.0, 0.0 };
			for( int j = 0; j < fy; j++ )
			{
				const double* child = sums + ( ( size_t )( y * fy + j ) * w + x * fx ) * NV_SUMS;
				for( int i = 0; i < fx; i++, child += NV_SUMS )
				{
					s[0] += child[0];
					s[1] += child[1];
					s[2] += child[2];
					s[3] += child[3];
					s[4] += child[4];
				}
			}
			double* parent = sums + ( ( size_t )y * nw + x ) * NV_SUMS;
			for( int c = 0; c < NV_SUMS; c++ )
			{
				parent[c] = s[c];
			}
		}
	}
	w = nw;
	h = nh;
}

// fix F4: R_NormalVarianceFromSums is gone; the pyramid patches each level's blocks straight from its sums
// ( DeriveNormalVarianceFrom ), with no buffer of the level's texels

// the self-test's switch: the proportional scan for every size, to time it and compare the pyramid with it. WP-J12c: one
// a thread, so a conversion on another thread never takes the self-test's setting ( the self-test runs on the main thread )
static thread_local bool nvTestProportionalOnly = false;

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
R_NormalVariancePatchBlue

WP-J12b: blue's two 5-bit endpoints of one BC3 colour block, after red's ( the director's decision 4 ). Fitted under
green's indices to targets ( b = 15 ( 1 + a ); < 0 for a texel outside the level ), each texel weighted by its k: a
texel without widening has no direction and should not pull the fit. The weighted least-squares line keeps the targets'
weighted mean; its slope may take either sign, as blue has no part in the colour words' order except where red and
green both tie, and there it is held to B0 >= B1 ( which keeps c0 >= c1, the order DecompressNormalMapDXT5 asserts );
its ends stay within 0..30. Then the best of the four roundings. A block without weight stores 15 in both endpoints.
Red, green, the indices and the alpha block are not touched
========================
*/
static void R_NormalVariancePatchBlue( byte* block, const float* targets, const float* weights )
{
	byte* colour = block + 8;
	const uint32 indices = ( uint32 )colour[4] | ( ( uint32 )colour[5] << 8 ) | ( ( uint32 )colour[6] << 16 ) | ( ( uint32 )colour[7] << 24 );
	const int c0 = colour[0] | ( colour[1] << 8 );
	const int c1 = colour[2] | ( colour[3] << 8 );
	const bool redGreenTie = ( ( c0 >> 5 ) == ( c1 >> 5 ) );		// red's patched bits and green's

	double share[16];
	double sumW = 0.0;
	double sumWS = 0.0;
	double sumWT = 0.0;
	double sumWSS = 0.0;
	double sumWST = 0.0;
	for( int i = 0; i < 16; i++ )
	{
		share[i] = nvEndpoint0Share[( indices >> ( 2 * i ) ) & 3];
		if( targets[i] < 0.0f || weights[i] <= 0.0f )
		{
			continue;
		}
		const double w = weights[i];
		sumW += w;
		sumWS += w * share[i];
		sumWT += w * targets[i];
		sumWSS += w * share[i] * share[i];
		sumWST += w * share[i] * targets[i];
	}

	int blue0 = NV_BLUE_NEUTRAL;
	int blue1 = NV_BLUE_NEUTRAL;
	if( sumW > 1.0e-12 )
	{
		const double mean = sumWT / sumW;
		const double meanS = sumWS / sumW;
		const double varS = sumWSS / sumW - meanS * meanS;
		double slope = ( varS > 1.0e-9 ) ? ( sumWST / sumW - meanS * mean ) / varS : 0.0;
		// the line t = B1 + s ( B0 - B1 ) through the weighted mean: B0 = mean + slope ( 1 - meanS ), B1 = mean - slope meanS,
		// both held within 0..30
		const double top = ( double )NV_BLUE_MAX;
		if( slope > 0.0 )
		{
			if( meanS < 1.0 )
			{
				slope = Min( slope, ( top - mean ) / ( 1.0 - meanS ) );
			}
			if( meanS > 0.0 )
			{
				slope = Min( slope, mean / meanS );
			}
		}
		else if( slope < 0.0 )
		{
			if( meanS < 1.0 )
			{
				slope = Max( slope, -mean / ( 1.0 - meanS ) );
			}
			if( meanS > 0.0 )
			{
				slope = Max( slope, -( top - mean ) / meanS );
			}
		}
		if( redGreenTie )
		{
			slope = Max( slope, 0.0 );
		}
		const double fit0 = mean + slope * ( 1.0 - meanS );
		const double fit1 = mean - slope * meanS;

		double bestError = -1.0;
		double bestBias = 0.0;
		for( int a = 0; a < 2; a++ )
		{
			for( int b = 0; b < 2; b++ )
			{
				const int q0 = idMath::ClampInt( 0, NV_BLUE_MAX, ( int )floor( fit0 ) + a );
				const int q1 = idMath::ClampInt( 0, NV_BLUE_MAX, ( int )floor( fit1 ) + b );
				if( redGreenTie && q0 < q1 )
				{
					continue;
				}
				double error = 0.0;
				double bias = 0.0;
				for( int i = 0; i < 16; i++ )
				{
					if( targets[i] < 0.0f || weights[i] <= 0.0f )
					{
						continue;
					}
					const double d = share[i] * q0 + ( 1.0 - share[i] ) * q1 - targets[i];
					error += weights[i] * d * d;
					bias += weights[i] * d;
				}
				error /= sumW;
				bias = fabs( bias / sumW );
				if( bestError < 0.0 || error < bestError - 1.0e-9 || ( error <= bestError + 1.0e-9 && bias < bestBias ) )
				{
					bestError = error;
					bestBias = bias;
					blue0 = q0;
					blue1 = q1;
				}
			}
		}
	}

	// blue is the low 5 bits of each 565 word, the low byte's
	colour[0] = ( byte )( ( colour[0] & 0xE0 ) | blue0 );
	colour[2] = ( byte )( ( colour[2] & 0xE0 ) | blue1 );
}

#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
static void R_NVEncodeBC7Level( const byte* rgbaLevel, int width, int height, byte* dstBlocks )
{
	const int dxtWidth = ( width + 3 ) & ~3;
	const int dxtHeight = ( height + 3 ) & ~3;
	byte* padBuf = NULL;
	const byte* encodeSrc = rgbaLevel;
	if( dxtWidth != width || dxtHeight != height )
	{
		padBuf = ( byte* )Mem_Alloc( ( size_t )dxtWidth * ( size_t )dxtHeight * 4, TAG_TEMP );
		for( int y = 0; y < dxtHeight; y++ )
		{
			const int sy = ( y < height ) ? y : ( height - 1 );
			const byte* srcRow = rgbaLevel + ( size_t )sy * width * 4;
			byte* dstRow = padBuf + ( size_t )y * dxtWidth * 4;
			memcpy( dstRow, srcRow, ( size_t )width * 4 );
			const byte* edgePx = srcRow + ( size_t )( width - 1 ) * 4;
			for( int x = width; x < dxtWidth; x++ )
			{
				dstRow[x * 4 + 0] = edgePx[0];
				dstRow[x * 4 + 1] = edgePx[1];
				dstRow[x * 4 + 2] = edgePx[2];
				dstRow[x * 4 + 3] = edgePx[3];
			}
		}
		encodeSrc = padBuf;
	}
	idDxtEncoder encoder;
	if( image_highQualityCompression.GetBool() )
	{
		encoder.CompressImageRGBA_BC7HQ( encodeSrc, dstBlocks, dxtWidth, dxtHeight );
	}
	else
	{
		encoder.CompressImageRGBA_BC7Fast( encodeSrc, dstBlocks, dxtWidth, dxtHeight );
	}
	if( padBuf != NULL )
	{
		Mem_Free( padBuf );
	}
}
#endif

/*
========================
idBinaryImage::DeriveNormalVarianceFrom
========================
*/
bool idBinaryImage::DeriveNormalVarianceFrom( const idBinaryImage& src, nvBakeProgressFn_t progress )
{
	if( &src == this || !R_NormalVarianceEligible( src ) )
	{
		return false;
	}

	const int numLevels = src.images.Num();
	const int w0 = src.images[0].width;
	const int h0 = src.images[0].height;
	const bool isRgba8 = ( src.fileData.format == FMT_RGBA8 );
	const bool isBc7 = ( src.fileData.format == FMT_BC7 );
#if !defined(USE_INTRINSICS_SSE) && !defined(USE_INTRINSICS_NEON)
	if( isBc7 )
	{
		return false;
	}
#endif
	const int pitch0 = ( isRgba8 || isBc7 ) ? w0 : ( ( w0 + 3 ) & ~3 );
	const int rows0 = ( isRgba8 || isBc7 ) ? h0 : ( ( h0 + 3 ) & ~3 );

	// ---- review fix ( F4 ): power-of-two sizes of at least 4 x 4 whose stored levels hold their logical size, every
	// chain the engine makes from such a picture in either mode, take the pyramid: level 0 read once for level 1's sums,
	// then each level's sums folded from the one before. Other sizes keep the proportional scan, level 0 read a level
	bool pyramid = !nvTestProportionalOnly && idMath::IsPowerOfTwo( w0 ) && idMath::IsPowerOfTwo( h0 ) && w0 >= 4 && h0 >= 4;
	for( int level = 1; pyramid && level < numLevels; level++ )
	{
		pyramid = ( src.images[level].width >= Max( 1, w0 >> level ) && src.images[level].height >= Max( 1, h0 >> level ) );
	}

	// ---- the reviews of 2026-12-01 ( Neon 1 ): the progress the caller asked for, in texels: level 0 read once ( the
	// pyramid's level-1 sums, or the scan's decode ), the scan's footprints of each level, and every level's patched blocks
	nvBakeTicker_t ticker;
	ticker.fn = progress;
	ticker.numLevels = numLevels;
	if( progress != NULL )
	{
		double total = ( double )w0 * h0;
		for( int level = 1; level < numLevels; level++ )
		{
			if( isRgba8 || isBc7 )
			{
				total += ( double )src.images[level].width * src.images[level].height;
			}
			else
			{
				total += 16.0 * ( ( src.images[level].width + 3 ) / 4 ) * ( ( src.images[level].height + 3 ) / 4 );
			}
			if( !pyramid )
			{
				total += ( double )R_NormalVarianceScanRows( h0, Min( src.images[level].height, Max( 1, h0 >> level ) ) ) * w0;
			}
		}
		ticker.total = Max( total, 1.0 );
	}
	// ---- end ----

	byte* rgba0 = NULL;
	const byte* rgba0Read = NULL;
	double* colSum = NULL;
	double* sums = NULL;
	int sumsW = 0;
	int sumsH = 0;
	int64 baseBytes = 0;		// WP-J12b: the bake's temporary memory beside the per-level texels, for the self-test
	if( pyramid )
	{
		sumsW = w0 >> 1;
		sumsH = h0 >> 1;
		baseBytes = ( int64 )sizeof( double ) * NV_SUMS * sumsW * sumsH;
		if( isRgba8 )
		{
			sums = R_NormalVarianceLevel1SumsRGBA8( src.images[0].data, w0, h0, ticker );
			nvDerivePeakBytes = baseBytes;
		}
		else if( isBc7 )
		{
			byte* bc7Rgba0 = ( byte* )Mem_Alloc( ( size_t )w0 * ( size_t )h0 * 4, TAG_TEMP );
			idDxtDecoder decoder;
			decoder.DecompressImageBC7( src.images[0].data, bc7Rgba0, w0, h0 );
			sums = R_NormalVarianceLevel1SumsRGBA8( bc7Rgba0, w0, h0, ticker );
			Mem_Free( bc7Rgba0 );
			nvDerivePeakBytes = baseBytes + ( int64 )w0 * h0 * 4;
		}
		else
		{
			sums = R_NormalVarianceLevel1Sums( src.images[0].data, w0, h0, ticker );
			nvDerivePeakBytes = baseBytes + ( int64 )w0 * 4 * 4;		// level 1's sums and a row of blocks decoded
		}
	}
	else
	{
		// fix F3: every size in size_t
		if( isRgba8 )
		{
			rgba0Read = src.images[0].data;
			ticker.Step( 1, ( double )w0 * h0 );
			colSum = ( double* )Mem_Alloc( sizeof( double ) * NV_SUMS * ( size_t )w0, TAG_TEMP );
			baseBytes = ( int64 )sizeof( double ) * NV_SUMS * w0;
		}
		else if( isBc7 )
		{
			rgba0 = ( byte* )Mem_Alloc( ( size_t )w0 * ( size_t )h0 * 4, TAG_TEMP );
			rgba0Read = rgba0;
			idDxtDecoder decoder;
			decoder.DecompressImageBC7( src.images[0].data, rgba0, w0, h0 );
			ticker.Step( 1, ( double )w0 * h0 );
			colSum = ( double* )Mem_Alloc( sizeof( double ) * NV_SUMS * ( size_t )w0, TAG_TEMP );
			baseBytes = ( int64 )w0 * h0 * 4 + ( int64 )sizeof( double ) * NV_SUMS * w0;
		}
		else
		{
			rgba0 = ( byte* )Mem_Alloc( ( size_t )pitch0 * ( size_t )rows0 * 4, TAG_TEMP );
			rgba0Read = rgba0;
			idDxtDecoder decoder;
			decoder.DecompressImageDXT5( src.images[0].data, rgba0, pitch0, rows0 );
			ticker.Step( 1, ( double )w0 * h0 );		// the reviews of 2026-12-01: level 0 decoded whole
			colSum = ( double* )Mem_Alloc( sizeof( double ) * NV_SUMS * ( size_t )w0, TAG_TEMP );
			baseBytes = ( int64 )pitch0 * rows0 * 4 + ( int64 )sizeof( double ) * NV_SUMS * w0;
		}
		nvDerivePeakBytes = baseBytes;
	}
	// ---- end review fix ----
	// the proportional scan's e, k and a of every texel of a level ( R_NormalVarianceTexel ), 3 floats a texel; the
	// pyramid needs none ( fix F4 )
	float* texels = NULL;
	int texelCapacity = 0;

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

		const int levelBytes = R_NormalVarianceLevelBytes( from, src.fileData.format );
		to.Alloc( from.dataSize );		// the same size as the base's, so the upload reads what it reads from the base
		memcpy( to.data, from.data, levelBytes );
		if( from.dataSize > levelBytes )
		{
			memset( to.data + levelBytes, 0, from.dataSize - levelBytes );	// not the file's: see R_NormalVarianceLevelBytes
		}

		if( level == 0 )
		{
			if( isRgba8 )
			{
				const int texelCount = from.width * from.height;
				for( int t = 0; t < texelCount; t++ )
				{
					to.data[t * 4 + 0] = 0;
					to.data[t * 4 + 2] = 123;
				}
			}
			else if( !isBc7 )
			{
				const int blocksWide = ( from.width + 3 ) / 4;
				const int blocksHigh = ( from.height + 3 ) / 4;
				// level 0 stores red 0 and ( WP-J12b, the director's decision 2 ) blue 15 in both endpoints of every block: the
				// sampler blends level 0 into level 1, and 15 is a = 0, where the base's blue 0 would read as a = -1
				for( int b = 0; b < blocksWide * blocksHigh; b++ )
				{
					to.data[b * 16 + 9] &= 0x07;
					to.data[b * 16 + 11] &= 0x07;
					to.data[b * 16 + 8] = ( byte )( ( to.data[b * 16 + 8] & 0xE0 ) | NV_BLUE_NEUTRAL );
					to.data[b * 16 + 10] = ( byte )( ( to.data[b * 16 + 10] & 0xE0 ) | NV_BLUE_NEUTRAL );
				}
			}
			continue;
		}

		// the level's logical size: mode 1 stores its levels padded to the GPU's size ( BinaryImage_M1.cpp ), the extra
		// texels copies of the edge, so they take the edge's variance below
		const int wk = Min( from.width, Max( 1, w0 >> level ) );
		const int hk = Min( from.height, Max( 1, h0 >> level ) );
		double count = 0.0;		// the pyramid's level-0 texels under a texel
		if( pyramid )
		{
			if( level > 1 )
			{
				R_NormalVarianceFold( sums, sumsW, sumsH );
			}
			assert( sumsW == wk && sumsH == hk );
			count = ( double )( w0 / wk ) * ( double )( h0 / hk );
		}
		else
		{
			if( wk * hk > texelCapacity )
			{
				if( texels != NULL )
				{
					Mem_Free( texels );
				}
				texelCapacity = wk * hk;
				texels = ( float* )Mem_Alloc( ( size_t )texelCapacity * 3 * sizeof( float ), TAG_TEMP );		// fix F3
				nvDerivePeakBytes = Max( nvDerivePeakBytes, baseBytes + ( int64 )texelCapacity * 3 * ( int64 )sizeof( float ) );
			}
			R_NormalVarianceLevel( rgba0Read, pitch0, w0, h0, wk, hk, texels, colSum, ticker, level + 1 );
		}

		if( isRgba8 )
		{
			for( int y = 0; y < from.height; y++ )
			{
				ticker.Step( level + 1, ( double )from.width );
				for( int x = 0; x < from.width; x++ )
				{
					const size_t t = ( size_t )Min( y, hk - 1 ) * wk + Min( x, wk - 1 );
					float e, k, a;
					if( pyramid )
					{
						R_NormalVarianceTexel( sums + t * NV_SUMS, count, e, k, a );
					}
					else
					{
						e = texels[t * 3 + 0];
						k = texels[t * 3 + 1];
						a = texels[t * 3 + 2];
					}
					byte* dstTexel = to.data + ( ( size_t )y * from.width + x ) * 4;
					dstTexel[0] = ( byte )idMath::ClampInt( 0, 255, idMath::Ftoi( e * 255.0f + 0.5f ) );
					dstTexel[2] = ( byte )idMath::ClampInt( 0, 246, idMath::Ftoi( 123.0f * ( 1.0f + a ) + 0.5f ) );
				}
			}
			continue;
		}

		if( isBc7 )
		{
#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
			byte* rgbaLevel = ( byte* )Mem_Alloc( ( size_t )from.width * ( size_t )from.height * 4, TAG_TEMP );
			idDxtDecoder decoder;
			decoder.DecompressImageBC7( from.data, rgbaLevel, from.width, from.height );
			for( int y = 0; y < from.height; y++ )
			{
				ticker.Step( level + 1, ( double )from.width );
				for( int x = 0; x < from.width; x++ )
				{
					const size_t t = ( size_t )Min( y, hk - 1 ) * wk + Min( x, wk - 1 );
					float e, k, a;
					if( pyramid )
					{
						R_NormalVarianceTexel( sums + t * NV_SUMS, count, e, k, a );
					}
					else
					{
						e = texels[t * 3 + 0];
						k = texels[t * 3 + 1];
						a = texels[t * 3 + 2];
					}
					byte* dstTexel = rgbaLevel + ( ( size_t )y * from.width + x ) * 4;
					dstTexel[0] = ( byte )idMath::ClampInt( 0, 255, idMath::Ftoi( e * 255.0f + 0.5f ) );
					dstTexel[2] = ( byte )idMath::ClampInt( 0, 246, idMath::Ftoi( 123.0f * ( 1.0f + a ) + 0.5f ) );
				}
			}
			R_NVEncodeBC7Level( rgbaLevel, from.width, from.height, to.data );
			Mem_Free( rgbaLevel );
#endif
			continue;
		}

		const int blocksWide = ( from.width + 3 ) / 4;
		const int blocksHigh = ( from.height + 3 ) / 4;
		float targets[16];
		float blueTargets[16];		// WP-J12b: b = 15 ( 1 + a ), weighted by k
		float weights[16];
		for( int by = 0; by < blocksHigh; by++ )
		{
			ticker.Step( level + 1, 16.0 * blocksWide );		// the reviews of 2026-12-01: a row of blocks patched
			for( int bx = 0; bx < blocksWide; bx++ )
			{
				for( int i = 0; i < 16; i++ )
				{
					const int x = bx * 4 + ( i & 3 );
					const int y = by * 4 + ( i >> 2 );
					if( x >= from.width || y >= from.height )
					{
						targets[i] = -1.0f;		// the block's padding past the level: never sampled
						blueTargets[i] = -1.0f;
						weights[i] = 0.0f;
						continue;
					}
					// the texel's e, k and a: from the pyramid's sums at once ( fix F4: each texel of a level lies in one
					// block, so it is formed once, by the same function and so to the same bits ), or from the scan's level
					const size_t t = ( size_t )Min( y, hk - 1 ) * wk + Min( x, wk - 1 );
					float e, k, a;
					if( pyramid )
					{
						R_NormalVarianceTexel( sums + t * NV_SUMS, count, e, k, a );
					}
					else
					{
						e = texels[t * 3 + 0];
						k = texels[t * 3 + 1];
						a = texels[t * 3 + 2];
					}
					targets[i] = 31.0f * e;
					blueTargets[i] = ( float )NV_BLUE_NEUTRAL * ( 1.0f + a );
					weights[i] = k;
				}
				byte* block = to.data + ( by * blocksWide + bx ) * 16;
				R_NormalVariancePatchBlock( block, targets );
				R_NormalVariancePatchBlue( block, blueTargets, weights );
			}
		}
	}

	if( texels != NULL )
	{
		Mem_Free( texels );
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
	idAtomicFileStage stage;
	if( !stage.BeginRelative( binaryFileName, basePath, false ) )
	{
		return false;
	}
	idFile* destination = stage.DetachFile();
	if( destination == NULL )
	{
		stage.Abort();
		return false;
	}
	idFile_WriteBuffer file;
	file.Init( destination );		// it owns the staged file from here: Close or Abort closes it

	fileData.headerMagic = BImageMagicForFormat( fileData.format == FMT_BC7 || fileData.format == FMT_BC7_SRGB );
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
		if( img.dataSize < 0 || ( img.dataSize > 0 && img.data == NULL ) )
		{
			file.Abort();
			stage.Abort();
			return false;
		}
		expected += 5 * sizeof( int ) + ( size_t )img.dataSize;
		written += file.WriteBig( img.level );
		written += file.WriteBig( img.destZ );
		written += file.WriteBig( img.width );
		written += file.WriteBig( img.height );
		written += file.WriteBig( img.dataSize );
		if( img.dataSize > 0 )
		{
			const int bytesWritten = file.Write( img.data, img.dataSize );
			if( bytesWritten != img.dataSize )
			{
				file.Abort();
				stage.Abort();
				return false;
			}
			written += ( size_t )bytesWritten;
		}
	}
	if( written != expected || !file.FlushChecked() )
	{
		file.Abort();
		stage.Abort();
		return false;
	}
	if( !file.Close() )
	{
		stage.Abort();
		return false;
	}
	return stage.CommitClosed();
}

/*
================================================================================================

	WP-J12c: the packed base

================================================================================================
*/

static const byte nvTrailerHead[4] = { 'N', 'V', 'P', 'K' };
static const byte nvTrailerTail[4] = { 'J', '1', '2', 'C' };

/*
========================
idBinaryImage::PackNormalVarianceFrom
========================
*/
bool idBinaryImage::PackNormalVarianceFrom( const idBinaryImage& src, nvBakeProgressFn_t progress )
{
	if( !DeriveNormalVarianceFrom( src, progress ) )
	{
		return false;
	}
	// a base, not a side file: src's name and colour format ( CFM_NORMAL_DXT5, as R_NormalVarianceEligible demands ), so
	// every build's load and staleness check takes it as the base it is. The level sizes stay src's: a loaded base's are
	// the GPU's, which the upload reads; R_NormalVarianceWriteBase writes the encoders'
	imgName = src.imgName;
	fileData.colorFormat = src.fileData.colorFormat;
	return true;
}

/*
========================
R_NormalVarianceWriteBase
========================
*/
bool R_NormalVarianceWriteBase( idFile* file, const idBinaryImage& image, ID_TIME_T sourceFileTime, bool trailer )
{
	const bimageFile_t& header = image.GetFileHeader();
	const int magic = ( int )BImageMagicForFormat( header.format == FMT_BC7 || header.format == FMT_BC7_SRGB );

	size_t written = 0;
	size_t expected = sizeof( sourceFileTime ) + 7 * sizeof( int );
	written += file->WriteBig( sourceFileTime );
	written += file->WriteBig( magic );
	written += file->WriteBig( header.textureType );
	written += file->WriteBig( header.format );
	written += file->WriteBig( header.colorFormat );
	written += file->WriteBig( header.width );
	written += file->WriteBig( header.height );
	written += file->WriteBig( header.numLevels );
	for( int i = 0; i < image.NumImages(); i++ )
	{
		const bimageImage_t& img = image.GetImageHeader( i );
		// the encoders' size ( BinaryImage.cpp, BinaryImage_M1.cpp ), not a loaded level's GPU-padded one, whose tail is not
		// the file's: a base packed in place is then the same file as the same source converted and packed
		const int bytes = R_NormalVarianceLevelBytes( img, header.format );
		expected += 5 * sizeof( int ) + bytes;
		written += file->WriteBig( img.level );
		written += file->WriteBig( img.destZ );
		written += file->WriteBig( img.width );
		written += file->WriteBig( img.height );
		written += file->WriteBig( bytes );
		written += file->Write( image.GetImageData( i ), bytes );
	}
	if( trailer )
	{
		const int version = NORMAL_VARIANCE_PACK_VERSION;
		const uint32 crc = R_NormalVarianceBaseCRC( image );
		expected += NORMAL_VARIANCE_TRAILER_BYTES;
		written += file->Write( nvTrailerHead, sizeof( nvTrailerHead ) );
		written += file->WriteBig( version );
		written += file->WriteBig( crc );
		written += file->Write( nvTrailerTail, sizeof( nvTrailerTail ) );
	}
	return written == expected;
}

/*
========================
R_NormalVarianceTemporaryName

review fix F3: <generated file>.<pid>.<sequence>.tmp, a process-wide atomic counter making the sequence, so no two
writers ( two engines on one farm, two loads in one engine ) share a temporary file: with one shared name the second
open truncated the first writer's file, which the first then renamed over the base
========================
*/
static std::atomic<unsigned int> nvTemporarySequence( 0 );

void R_NormalVarianceTemporaryName( idStr& temporaryName, const char* binaryFileName )
{
#if defined( _WIN32 )
	const unsigned int pid = ( unsigned int )GetCurrentProcessId();
#else
	const unsigned int pid = ( unsigned int )getpid();
#endif
	const unsigned int sequence = nvTemporarySequence.fetch_add( 1, std::memory_order_relaxed );
	temporaryName.Format( "%s.%u.%u.tmp", binaryFileName, pid, sequence );
}

/*
========================
R_NormalVarianceIsTemporaryOf
========================
*/
bool R_NormalVarianceIsTemporaryOf( const char* temporaryName, const char* binaryFileName )
{
	const int baseLength = idStr::Length( binaryFileName );
	const int length = idStr::Length( temporaryName );
	if( baseLength <= 0 || length <= baseLength + 5 || idStr::Cmpn( temporaryName, binaryFileName, baseLength ) != 0
			|| temporaryName[baseLength] != '.' || idStr::Cmp( temporaryName + length - 4, ".tmp" ) != 0 )
	{
		return false;
	}
	// fix check 4: at least one character that is not a dot between <base>. and .tmp ( <base>..tmp is not one )
	for( int i = baseLength + 1; i < length - 4; i++ )
	{
		if( temporaryName[i] != '.' )
		{
			return true;
		}
	}
	return false;
}

/*
========================
R_NormalVarianceUnlinkTemporary

review fix F8: a temporary file removed by its own full path, as idFile_WriteBuffer::Abort removes one, never by the
relative name RemoveFile takes, which deletes under every search root and clears the layer sets. Only a name ending in
.tmp is removed
========================
*/
#if defined( _WIN32 )
wchar_t* MakeWindowsLongPathW( const char* utf8Path );		// win_main.cpp ( the engine ), tools/compilers/main.cpp ( rbdmap )
#endif

static void R_NormalVarianceUnlinkTemporary( const idStr& fullPath )
{
	if( fullPath.Length() < 5 || idStr::Cmp( fullPath.c_str() + fullPath.Length() - 4, ".tmp" ) != 0 )
	{
		return;
	}
#if defined( _WIN32 )
	wchar_t* widePath = MakeWindowsLongPathW( fullPath );
	if( widePath != NULL )
	{
		DeleteFileW( widePath );
		free( widePath );
	}
#else
	remove( fullPath.c_str() );
#endif
}

/*
========================
R_NormalVarianceOpenTemporary
========================
*/
idFile* R_NormalVarianceOpenTemporary( const char* generatedName )
{
	idStr binaryFileName;
	idBinaryImage::GetGeneratedFileName( binaryFileName, generatedName );
	idStr temporaryName;
	R_NormalVarianceTemporaryName( temporaryName, binaryFileName );
	return fileSystem->OpenFileWrite( temporaryName, "fs_basepath" );
}

bool R_NormalVarianceProbeWritable( const char* generatedName )
{
	idFile* temporary = R_NormalVarianceOpenTemporary( generatedName );
	if( temporary == NULL )
	{
		return false;
	}
	const idStr fullPath = temporary->GetFullPath();
	fileSystem->CloseFile( temporary );
	R_NormalVarianceUnlinkTemporary( fullPath );
	return true;
}

/*
========================
idBinaryImage::WritePackedGeneratedFile

the director's decision 5 ( review 1 ): never the truncating, unchecked WriteGeneratedFile over the only copy of a base.
The temporary file is written through idFile_WriteBuffer ( Close checks the last flush; Abort closes and removes the
file ), then renamed over the base ( POSIX rename, MoveFileExW MOVEFILE_REPLACE_EXISTING on Windows ): a reader or
another engine on the farm sees the old base or the new one. An engine killed while writing leaves the old base and its
own temporary file ( review fix F3: its name is the process's, so no later write reuses it; normalVarianceProbe loaded
counts such files )
========================
*/
ID_TIME_T idBinaryImage::WritePackedGeneratedFile( ID_TIME_T sourceFileTime, idFile* temporary )
{
	if( temporary == NULL )
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	idStr binaryFileName;
	MakeGeneratedFileName( binaryFileName );
	const idStr temporaryName = temporary->GetName();
	const idStr temporaryPath = temporary->GetFullPath();
	// review fix F3: nothing is written, renamed or removed unless the file is this base's own temporary file
	if( !R_NormalVarianceIsTemporaryOf( temporaryName, binaryFileName ) )
	{
		idLib::Warning( "WritePackedGeneratedFile: '%s' is not a temporary file of '%s': closed and left as it is", temporaryName.c_str(), binaryFileName.c_str() );
		fileSystem->CloseFile( temporary );
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	idFile_WriteBuffer file;
	file.Init( temporary );		// it owns the temporary file from here: Close or Abort closes it
	if( images.Num() < 2 )
	{
		file.Abort();			// not a packed base ( PackNormalVarianceFrom failed )
		return FILE_NOT_FOUND_TIMESTAMP;
	}

	fileData.headerMagic = BImageMagicForFormat( fileData.format == FMT_BC7 || fileData.format == FMT_BC7_SRGB );
	fileData.sourceFileTime = sourceFileTime;
	if( !R_NormalVarianceWriteBase( &file, *this, sourceFileTime, true ) )
	{
		file.Abort();
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	const ID_TIME_T written = file.Timestamp();		// drains the buffer; a failed flush fails Close below too
	if( !file.Close() )
	{
		return FILE_NOT_FOUND_TIMESTAMP;			// Close aborted: the temporary file is removed
	}
	if( written == FILE_NOT_FOUND_TIMESTAMP || !fileSystem->RenameFile( temporaryName, binaryFileName, "fs_basepath" ) )
	{
		R_NormalVarianceUnlinkTemporary( temporaryPath );		// review fix F8
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	return written;
}

/*
========================
R_NormalVarianceWriteConversion
========================
*/
ID_TIME_T R_NormalVarianceWriteConversion( idBinaryImage& im, idBinaryImage& packed, bool packedBaked, ID_TIME_T sourceFileTime, idFile* temporary )
{
	if( !packedBaked )
	{
		if( temporary != NULL )
		{
			// fix check 4: removed only when it is this base's own temporary file, as WritePackedGeneratedFile checks
			idStr binaryFileName;
			idBinaryImage::GetGeneratedFileName( binaryFileName, im.GetName() );
			const bool own = R_NormalVarianceIsTemporaryOf( temporary->GetName(), binaryFileName );
			const idStr temporaryPath = temporary->GetFullPath();
			fileSystem->CloseFile( temporary );
			if( own )
			{
				R_NormalVarianceUnlinkTemporary( temporaryPath );
			}
		}
		return im.WriteGeneratedFile( sourceFileTime );
	}
	const ID_TIME_T written = packed.WritePackedGeneratedFile( sourceFileTime, temporary );
	if( written != FILE_NOT_FOUND_TIMESTAMP )
	{
		R_NormalVarianceRemoveSideFile( packed.GetName() );
	}
	return written;
}

/*
========================
R_NormalVarianceLoadBaseFrom

The trailer is read with the file LoadFromGeneratedFile read the levels from, at the position it left: the levels'
end. A loaded level's dataSize is the GPU's, not the file's, so the levels' end is taken as the encoders write it, and
the file's position after the read says whether its own sizes are those. Review fix F6: the chain's CRC only with
verifyCrc; without it a whole trailer ( both magics, a version above 0, the exact length ) is taken as it reads.
Review fix F7: a whole trailer whose CRC fails, or whose version is not above 0, marks the base damaged
========================
*/
bool R_NormalVarianceLoadBaseFrom( idBinaryImage& image, idFile* file, ID_TIME_T sourceFileTime, nvBaseFile_t& baseFile, bool verifyCrc )
{
	baseFile.packVersion = 0;
	baseFile.levelsWhole = false;
	baseFile.cut = false;
	baseFile.crcChecked = false;
	baseFile.damaged = false;
	baseFile.trailerCrc = 0;
	baseFile.hasTrailer = false;
	baseFile.length = file->Length();
	baseFile.fullPath = file->GetFullPath();
	if( !image.LoadFromGeneratedFile( file, sourceFileTime ) )
	{
		// WP-BC4: LoadFromGeneratedFile now strictly rejects truncated level payloads.
		// Detect when a valid-header normal-map .bimage was cut short inside its levels
		// so baseFile.cut (and normalVarianceProbe self-tests) stay accurate.
		if( baseFile.length >= ( int64 )sizeof( bimageFile_t ) && file->Seek( 0, FS_SEEK_SET ) == 0 )
		{
			bimageFile_t hdr;
			if( file->Read( &hdr, sizeof( hdr ) ) == ( int )sizeof( hdr ) )
			{
				idSwapClass<bimageFile_t> swap;
				swap.Big( hdr.sourceFileTime );
				swap.Big( hdr.headerMagic );
				swap.Big( hdr.textureType );
				swap.Big( hdr.format );
				swap.Big( hdr.colorFormat );
				swap.Big( hdr.width );
				swap.Big( hdr.height );
				swap.Big( hdr.numLevels );

				const unsigned int hdrMagic = ( unsigned int )hdr.headerMagic;
				const bool magicOk = ( hdrMagic == BIMAGE_MAGIC_BFG || hdrMagic == BIMAGE_MAGIC || hdrMagic == BIMAGE_MAGIC_BC7 );
				const bool timeOk = ( fileSystem->InProductionMode() || sourceFileTime == FILE_NOT_FOUND_TIMESTAMP || sourceFileTime == 0 || sourceFileTime == hdr.sourceFileTime );
				if( magicOk && timeOk && hdr.textureType == DTT_2D && R_NormalVarianceFormatSupported( hdr.format )
						&& hdr.colorFormat == CFM_NORMAL_DXT5 && hdr.numLevels >= 1 && hdr.numLevels <= MAX_TEXTURE_LEVELS
						&& hdr.width > 0 && hdr.height > 0 )
				{
					int64 levelsEnd = ( int64 )sizeof( bimageFile_t );
					bool cutDetected = false;
					for( int i = 0; i < hdr.numLevels; i++ )
					{
						bimageImage_t lvl;
						if( file->Read( &lvl, sizeof( lvl ) ) != ( int )sizeof( lvl ) )
						{
							cutDetected = true;
							break;
						}
						idSwapClass<bimageImage_t> lvlSwap;
						lvlSwap.Big( lvl.level );
						lvlSwap.Big( lvl.destZ );
						lvlSwap.Big( lvl.width );
						lvlSwap.Big( lvl.height );
						lvlSwap.Big( lvl.dataSize );
						if( lvl.level < 0 || lvl.level >= hdr.numLevels || lvl.destZ != 0 || lvl.width <= 0 || lvl.height <= 0 || lvl.dataSize <= 0 )
						{
							cutDetected = false;
							break;
						}
						const int expectedBytes = R_NormalVarianceLevelBytes( lvl, hdr.format );
						levelsEnd += ( int64 )sizeof( bimageImage_t ) + ( int64 )Max( lvl.dataSize, expectedBytes );
						if( levelsEnd > baseFile.length )
						{
							cutDetected = true;
							break;
						}
						if( file->Seek( lvl.dataSize, FS_SEEK_CUR ) != 0 )
						{
							cutDetected = true;
							break;
						}
					}
					baseFile.cut = cutDetected;
				}
			}
		}
		return false;
	}
	const bimageFile_t& header = image.GetFileHeader();
	if( header.textureType != DTT_2D || !R_NormalVarianceFormatSupported( header.format ) || header.colorFormat != CFM_NORMAL_DXT5 || image.NumImages() < 1 )
	{
		return true;
	}
	int64 levelsEnd = sizeof( bimageFile_t );
	for( int i = 0; i < image.NumImages(); i++ )
	{
		levelsEnd += sizeof( bimageImage_t ) + R_NormalVarianceLevelBytes( image.GetImageHeader( i ), header.format );
	}
	const int64 length = baseFile.length;
	baseFile.cut = ( length < levelsEnd );
	baseFile.levelsWhole = !baseFile.cut && ( file->Tell() == levelsEnd );
	if( !baseFile.levelsWhole || length != levelsEnd + NORMAL_VARIANCE_TRAILER_BYTES )
	{
		return true;			// no trailer, or a cut or overlong one: plain ( the director's decision 2 )
	}
	byte trailer[NORMAL_VARIANCE_TRAILER_BYTES];
	if( file->Read( trailer, sizeof( trailer ) ) != ( int )sizeof( trailer ) || memcmp( trailer, nvTrailerHead, 4 ) != 0 || memcmp( trailer + 12, nvTrailerTail, 4 ) != 0 )
	{
		return true;
	}
	int version;
	uint32 crc;
	memcpy( &version, trailer + 4, 4 );
	memcpy( &crc, trailer + 8, 4 );
	idSwap::Big( version );
	idSwap::Big( crc );
	if( version <= 0 )
	{
		baseFile.damaged = true;
		return true;
	}
	baseFile.trailerCrc = crc;
	baseFile.hasTrailer = true;
	if( !verifyCrc )
	{
		baseFile.packVersion = version;
		return true;
	}
	baseFile.crcChecked = true;
	if( crc == R_NormalVarianceBaseCRC( image ) )
	{
		baseFile.packVersion = version;
	}
	else
	{
		baseFile.damaged = true;
	}
	return true;
}

/*
========================
R_NormalVarianceLoadBase
========================
*/
ID_TIME_T R_NormalVarianceLoadBase( idBinaryImage& image, ID_TIME_T sourceFileTime, nvBaseFile_t& baseFile, bool verifyCrc )
{
	idStr fileName;
	idBinaryImage::GetGeneratedFileName( fileName, image.GetName() );
	idFileLocal file( fileSystem->OpenFileRead( fileName ) );
	if( file == NULL )
	{
		baseFile = nvBaseFile_t();
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	if( !R_NormalVarianceLoadBaseFrom( image, file, sourceFileTime, baseFile, verifyCrc ) )
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	return file->Timestamp();
}

/*
========================
R_NormalVarianceBaseStale
========================
*/
bool R_NormalVarianceBaseStale( const nvBaseFile_t& baseFile, bool hasSource )
{
	return hasSource && ( baseFile.cut || baseFile.damaged );
}

/*
========================
R_NormalVarianceBaseMayPack
========================
*/
bool R_NormalVarianceBaseMayPack( const nvBaseFile_t& baseFile )
{
	return baseFile.levelsWhole && !baseFile.cut && !baseFile.damaged && baseFile.packVersion < NORMAL_VARIANCE_PACK_VERSION;
}

/*
========================
R_NormalVarianceClearRedBlue
========================
*/
void R_NormalVarianceClearRedBlue( byte* blocks, int blockBytes )
{
	for( int b = 0; b + 16 <= blockBytes; b += 16 )
	{
		blocks[b + 8] &= 0xE0;		// colour 0, low byte: blue is its low 5 bits
		blocks[b + 9] &= 0x07;		// colour 0, high byte: red is its high 5 bits
		blocks[b + 10] &= 0xE0;		// colour 1
		blocks[b + 11] &= 0x07;
	}
}

/*
========================
R_NormalVarianceRemoveSideFile
========================
*/
void R_NormalVarianceRemoveSideFile( const char* generatedName )
{
	idStr sideName;
	R_NormalVarianceSideName( sideName, generatedName );
	idStr fileName;
	idBinaryImage::GetGeneratedFileName( fileName, sideName );
	fileSystem->RemoveFile( fileName );
}

#if !defined( DMAP )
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
	// ---- WP-J12b: blue's a as the shaders decode it, weighted by each texel's 2 sigma^2 ( the director's decision 8 ) ----
	double	sum2s2;			// over the level's texels
	double	sumAbsA2s2;		// | a | 2 sigma^2
	double	sumA2s2;		// a 2 sigma^2: its sign tells the axis ( + along the map's x, the tangent; - along y )
	double	meanAbsA;		// sumAbsA2s2 / sum2s2 ( 0 where the level has no widening )
	double	meanA;			// sumA2s2 / sum2s2
	double	shareStretched;	// the share of the level's 2 sigma^2 in blocks whose weighted mean | a | is above 0.5
};

/*
========================
R_NormalVarianceDecodeAniso

WP-J12b: a from a decoded blue byte, as the shaders take it: ( blue - 123 ) / 123, held to -1..1 ( 123 is the GPU's
expansion of the neutral 5-bit 15, 247 of 30, 0 of 0 )
========================
*/
static ID_INLINE double R_NormalVarianceDecodeAniso( int blue )
{
	return idMath::ClampFloat( -1.0f, 1.0f, ( float )( blue - 123 ) / 123.0f );
}

/*
========================
R_NormalVarianceLevelStats

a DXT5 level's red as the GPU reads it ( red / 255 = e ), as 2 sigma^2 = cap * e^2, and its blue as a
========================
*/
static void R_NormalVarianceLevelStats( const idBinaryImage& image, int i, nvLevelStats_t& stats )
{
	const bimageImage_t& img = image.GetImageHeader( i );
	const int fmt = image.GetFileHeader().format;
	const bool isRgba8 = ( fmt == FMT_RGBA8 );
	const bool isBc7 = ( fmt == FMT_BC7 );
	const int pitch = ( isRgba8 || isBc7 ) ? img.width : ( ( img.width + 3 ) & ~3 );
	const int rows = ( isRgba8 || isBc7 ) ? img.height : ( ( img.height + 3 ) & ~3 );
	const int blocksWide = ( img.width + 3 ) / 4;
	const int blocksHigh = ( img.height + 3 ) / 4;

	idTempArray<byte> decoded( isRgba8 ? 1 : ( pitch * rows * 4 ) );
	const byte* rgba = image.GetImageData( i );
	if( isBc7 )
	{
		idDxtDecoder decoder;
		decoder.DecompressImageBC7( image.GetImageData( i ), decoded.Ptr(), img.width, img.height );
		rgba = decoded.Ptr();
	}
	else if( !isRgba8 )
	{
		idDxtDecoder decoder;
		decoder.DecompressImageDXT5( image.GetImageData( i ), decoded.Ptr(), pitch, rows );
		rgba = decoded.Ptr();
	}

	stats.width = img.width;
	stats.height = img.height;
	stats.blocks = blocksWide * blocksHigh;
	stats.redBlocks = 0;
	stats.mean2s2 = 0.0;
	stats.max2s2 = 0.0;
	if( !isRgba8 && !isBc7 )
	{
		const byte* data = image.GetImageData( i );
		for( int b = 0; b < stats.blocks; b++ )
		{
			if( ( data[b * 16 + 9] & 0xF8 ) != 0 || ( data[b * 16 + 11] & 0xF8 ) != 0 )
			{
				stats.redBlocks++;
			}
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

	// WP-J12b: blue, block by block ( the texels inside the level )
	stats.sum2s2 = 0.0;
	stats.sumAbsA2s2 = 0.0;
	stats.sumA2s2 = 0.0;
	double stretched2s2 = 0.0;
	for( int by = 0; by < blocksHigh; by++ )
	{
		for( int bx = 0; bx < blocksWide; bx++ )
		{
			double block2s2 = 0.0;
			double blockAbsA2s2 = 0.0;
			bool hasRed = false;
			for( int t = 0; t < 16; t++ )
			{
				const int x = bx * 4 + ( t & 3 );
				const int y = by * 4 + ( t >> 2 );
				if( x >= img.width || y >= img.height )
				{
					continue;
				}
				const byte* texel = &rgba[( y * pitch + x ) * 4];
				hasRed = hasRed || ( isBc7 ? ( texel[0] > 3 ) : ( texel[0] != 0 ) );
				const double e = texel[0] / 255.0;
				const double s = NV_CAP * e * e;
				const double a = R_NormalVarianceDecodeAniso( texel[2] );
				block2s2 += s;
				blockAbsA2s2 += fabs( a ) * s;
				stats.sumA2s2 += a * s;
			}
			if( ( isRgba8 || isBc7 ) && hasRed )
			{
				stats.redBlocks++;
			}
			stats.sum2s2 += block2s2;
			stats.sumAbsA2s2 += blockAbsA2s2;
			if( block2s2 > 0.0 && blockAbsA2s2 > 0.5 * block2s2 )
			{
				stretched2s2 += block2s2;
			}
		}
	}
	stats.meanAbsA = ( stats.sum2s2 > 0.0 ) ? stats.sumAbsA2s2 / stats.sum2s2 : 0.0;
	stats.meanA = ( stats.sum2s2 > 0.0 ) ? stats.sumA2s2 / stats.sum2s2 : 0.0;
	stats.shareStretched = ( stats.sum2s2 > 0.0 ) ? stretched2s2 / stats.sum2s2 : 0.0;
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
R_NVTestTexel

the bake's values for one texel, worked out the long way from the decoded level 0 in double ( the self-test's
reference ): returns e; k = 2 sigma^2 and ( WP-J12b ) a as R_NormalVarianceTexel defines them
========================
*/
static double R_NVTestTexel( const byte* rgba0, int pitch0, int w0, int h0, int wk, int hk, int x, int y, double& k, double& a )
{
	const int x0 = ( int )floor( ( double )x * w0 / wk );
	const int x1 = Max( x0 + 1, ( int )ceil( ( double )( x + 1 ) * w0 / wk ) );
	const int y0 = ( int )floor( ( double )y * h0 / hk );
	const int y1 = Max( y0 + 1, ( int )ceil( ( double )( y + 1 ) * h0 / hk ) );
	double mx = 0.0;
	double my = 0.0;
	double mz = 0.0;
	double mxx = 0.0;
	double myy = 0.0;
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
			mxx += Square( nx / length );
			myy += Square( ny / length );
		}
	}
	const double count = ( double )( x1 - x0 ) * ( y1 - y0 );
	const double r = sqrt( mx * mx + my * my + mz * mz ) / count;
	k = 0.0;
	a = 0.0;
	if( r >= 1.0 - 1.0e-6 )
	{
		return 0.0;
	}
	const double kappa = ( 3.0 * r - r * r * r ) / Max( 1.0 - r * r, 1.0e-12 );
	const double twoSigma2 = ( kappa > 0.0 ) ? Min( 2.0 / kappa, NV_CAP ) : NV_CAP;
	k = twoSigma2;
	// a: the variances of x and y, each over 1 - m^2 of the normalised mean, then the narrow axis's share of k
	const double meanX = mx / count;
	const double meanY = my / count;
	double vx = Max( mxx / count - meanX * meanX, 0.0 );
	double vy = Max( myy / count - meanY * meanY, 0.0 );
	if( r > 1.0e-6 )
	{
		vx /= Max( 1.0 - Square( meanX / r ), NV_TILT_FLOOR );
		vy /= Max( 1.0 - Square( meanY / r ), NV_TILT_FLOOR );
	}
	if( vx != vy )
	{
		const double magnitude = Max( 0.0, Min( 1.0, 1.0 - Min( 2.0 * Min( vx, vy ), NV_CAP ) / twoSigma2 ) );
		a = ( vx > vy ) ? magnitude : -magnitude;
	}
	return sqrt( twoSigma2 / NV_CAP );
}

/*
========================
R_NVTestNotBlueCRC

WP-J12b: a CRC-32 of every block byte of every level but blue's 5 bits in the two colour words: the WP-J12 bake's
checksums of the self-test's cases ( below, recorded from 8034cc72's code on 2026-12-01 ) prove red, green, the indices
and the alpha blocks unchanged to the bit
========================
*/
static uint32 R_NVTestNotBlueCRC( const idBinaryImage& image )
{
	uint32 crc = 0xFFFFFFFFu;
	for( int i = 0; i < image.NumImages(); i++ )
	{
		const bimageImage_t& img = image.GetImageHeader( i );
		const int bytes = R_NormalVarianceBlockBytes( img );
		const byte* data = image.GetImageData( i );
		for( int b = 0; b < bytes; b += 16 )
		{
			byte block[16];
			memcpy( block, data + b, 16 );
			block[8] &= 0xE0;
			block[10] &= 0xE0;
			crc = R_NormalVarianceCRC32( crc, block, 16 );
		}
	}
	return crc ^ 0xFFFFFFFFu;
}

/*
========================
R_NVTestIdentical

the reviews of 2026-12-01: two images of the same levels, sizes, colour format and bytes
========================
*/
static bool R_NVTestIdentical( const idBinaryImage& a, const idBinaryImage& b )
{
	if( a.NumImages() != b.NumImages() || a.GetFileHeader().colorFormat != b.GetFileHeader().colorFormat )
	{
		return false;
	}
	for( int i = 0; i < a.NumImages(); i++ )
	{
		const bimageImage_t& ha = a.GetImageHeader( i );
		const bimageImage_t& hb = b.GetImageHeader( i );
		if( ha.width != hb.width || ha.height != hb.height || ha.dataSize != hb.dataSize || memcmp( a.GetImageData( i ), b.GetImageData( i ), ha.dataSize ) != 0 )
		{
			return false;
		}
	}
	return true;
}

/*
========================
R_NVTestCompareDerivations

WP-J12b: two derivations of one base ( the pyramid and the proportional scan ): the blocks that differ in any bit but
blue's and by how many 5-bit steps of red, the blocks that differ in blue and the largest difference of a decoded blue
texel ( 8-bit; one 5-bit step expands to 8 or 9 )
========================
*/
static void R_NVTestCompareDerivations( const idBinaryImage& a, const idBinaryImage& b, int& notBlueBlocks, int& worstRedStep, int& blueBlocks, int& worstBlue )
{
	notBlueBlocks = 0;
	worstRedStep = 0;
	blueBlocks = 0;
	worstBlue = 0;
	for( int i = 0; i < a.NumImages() && i < b.NumImages(); i++ )
	{
		const bimageImage_t& level = a.GetImageHeader( i );
		const int blocks = ( ( level.width + 3 ) / 4 ) * ( ( level.height + 3 ) / 4 );
		const byte* da = a.GetImageData( i );
		const byte* db = b.GetImageData( i );
		bool levelBlue = false;
		for( int k = 0; k < blocks; k++ )
		{
			const byte* pa = da + k * 16;
			const byte* pb = db + k * 16;
			if( memcmp( pa, pb, 16 ) == 0 )
			{
				continue;
			}
			if( memcmp( pa, pb, 8 ) != 0 || ( pa[8] & 0xE0 ) != ( pb[8] & 0xE0 ) || pa[9] != pb[9] || ( pa[10] & 0xE0 ) != ( pb[10] & 0xE0 ) || pa[11] != pb[11] || memcmp( pa + 12, pb + 12, 4 ) != 0 )
			{
				notBlueBlocks++;
				worstRedStep = Max( worstRedStep, Max( idMath::Abs( ( pa[9] >> 3 ) - ( pb[9] >> 3 ) ), idMath::Abs( ( pa[11] >> 3 ) - ( pb[11] >> 3 ) ) ) );
			}
			if( ( pa[8] & 0x1F ) != ( pb[8] & 0x1F ) || ( pa[10] & 0x1F ) != ( pb[10] & 0x1F ) )
			{
				blueBlocks++;
				levelBlue = true;
			}
		}
		if( levelBlue )
		{
			const int pitch = ( level.width + 3 ) & ~3;
			const int rows = ( level.height + 3 ) & ~3;
			idTempArray<byte> ra( pitch * rows * 4 );
			idTempArray<byte> rb( pitch * rows * 4 );
			idDxtDecoder decoder;
			decoder.DecompressImageDXT5( da, ra.Ptr(), pitch, rows );
			decoder.DecompressImageDXT5( db, rb.Ptr(), pitch, rows );
			for( int t = 0; t < pitch * rows; t++ )
			{
				worstBlue = Max( worstBlue, idMath::Abs( ( int )ra[t * 4 + 2] - ( int )rb[t * 4 + 2] ) );
			}
		}
	}
}

enum nvTestPicture_t
{
	NVT_FLAT,
	NVT_CHECKER,		// 1-texel checker of two normals tilted in x: the analytic value at every level ( x alone varies: a = +1 )
	NVT_NOISE,			// 1-texel noise: every block's mean against the long way
	// ---- WP-J12b: named by the component that alternates ( the director's decision 9 ) ----
	NVT_STRIPES_X,		// x alternates from column to column, y flat: a = +1 at every level k >= 1
	NVT_STRIPES_Y,		// y alternates from row to row, x flat: a = -1
	NVT_CROSS			// x alternates by column and y by row, the same two bytes: a about 0
};

struct nvTestCase_t
{
	const char*		name;
	nvTestPicture_t	kind;
	int				width;
	int				height;
	int				lo;
	int				hi;
	uint32			j12NotBlue[2];		// R_NVTestNotBlueCRC of the WP-J12 bake ( 8034cc72 ), modes 0 and 1; 0: the bake does not take the chain
};

// the cases of both modes. Their J12 checksums were recorded on 2026-12-01 from 8034cc72's NormalVariance.cpp with these
// same pictures and R_NVTestNotBlueCRC added ( the run log: ~/claudespace-x0/runs/ms-jca-j12red.log )
static const nvTestCase_t nvTestCases[] =
{
	{ "flat 64x64",						NVT_FLAT,		64,		64,		0,		0,		{ 0xd0faa6bbu, 0x9ea31de3u } },
	{ "flat 512x64",					NVT_FLAT,		512,	64,		0,		0,		{ 0x0afefb79u, 0x60406e4bu } },
	{ "checker 95/160 64x64",			NVT_CHECKER,	64,		64,		95,		160,	{ 0xf91763e0u, 0x826d3f9eu } },
	{ "checker 115/140 64x64",			NVT_CHECKER,	64,		64,		115,	140,	{ 0x55be21f3u, 0xd1555df5u } },
	{ "checker 55/200 64x64",			NVT_CHECKER,	64,		64,		55,		200,	{ 0xfae8a5c7u, 0xc9c887f7u } },
	{ "checker 95/160 512x64",			NVT_CHECKER,	512,	64,		95,		160,	{ 0x6c9af519u, 0xab7b21c6u } },
	{ "checker 95/160 50x50",			NVT_CHECKER,	50,		50,		95,		160,	{ 0u, 0x4419732du } },
	{ "noise 64x64",					NVT_NOISE,		64,		64,		32,		223,	{ 0x257167f3u, 0x4badaf0au } },
	{ "noise 50x50",					NVT_NOISE,		50,		50,		32,		223,	{ 0u, 0x0e179c1eu } },
	{ "noise 512x64",					NVT_NOISE,		512,	64,		32,		223,	{ 0x04963bfeu, 0xdad22cc3u } },
	{ "noise 24x96",					NVT_NOISE,		24,		96,		0,		255,	{ 0x0ba1a68bu, 0xf10e5c2eu } },
	// review fix ( F4 ): the pyramid's smallest and thinnest power-of-two chains, and one the scan keeps
	{ "noise 4x4",						NVT_NOISE,		4,		4,		0,		255,	{ 0u, 0xd7d4ede5u } },
	{ "noise 8x8",						NVT_NOISE,		8,		8,		0,		255,	{ 0xcd1582ccu, 0x53d99d7bu } },
	{ "noise 4x256",					NVT_NOISE,		4,		256,	32,		223,	{ 0u, 0x9f89b99au } },
	{ "noise 256x4",					NVT_NOISE,		256,	4,		32,		223,	{ 0u, 0xd3b60b55u } },
	{ "noise 2x2",						NVT_NOISE,		2,		2,		0,		255,	{ 0u, 0x8348403fu } },
	// WP-J12b
	{ "x stripes 95/160 64x64",			NVT_STRIPES_X,	64,		64,		95,		160,	{ 0x72bdd532u, 0x9f979d7au } },
	{ "x stripes 55/200 64x64",			NVT_STRIPES_X,	64,		64,		55,		200,	{ 0x71421315u, 0xd4322513u } },
	{ "x stripes 95/160 50x50",			NVT_STRIPES_X,	50,		50,		95,		160,	{ 0u, 0xcd3ba667u } },
	{ "y stripes 95/160 64x64",			NVT_STRIPES_Y,	64,		64,		95,		160,	{ 0x494f07a9u, 0x1b61622cu } },
	{ "y stripes 115/140 64x64",		NVT_STRIPES_Y,	64,		64,		115,	140,	{ 0xf93c63f7u, 0xc4a06a06u } },
	{ "y stripes 95/160 512x64",		NVT_STRIPES_Y,	512,	64,		95,		160,	{ 0xc3f378ffu, 0x6aef0274u } },
	{ "x+y alternating 95/160 64x64",	NVT_CROSS,		64,		64,		95,		160,	{ 0xd75872f8u, 0xd982b8a7u } },
	{ "x+y alternating 95/160 50x50",	NVT_CROSS,		50,		50,		95,		160,	{ 0u, 0xa6daceabu } },
	// noise of low amplitude: k stays below the cap, so a measures the two variances ( the noise above caps both axes
	// from level 2 on, where a is 0 by the estimator )
	{ "noise 108/148 64x64",			NVT_NOISE,		64,		64,		108,	148,	{ 0x1ed51232u, 0xbbf6ecb4u } },
	{ "noise 108/148 512x64",			NVT_NOISE,		512,	64,		108,	148,	{ 0xb413b8a8u, 0x34ee4987u } },
	{ "noise 108/148 50x50",			NVT_NOISE,		50,		50,		108,	148,	{ 0u, 0x261aaadeu } },
};

// WP-J12b's tolerances: the x+y case's | a | ( BC3 keeps 8-bit x but 6-bit y, so the two amplitudes differ a little );
// noise: a level's weighted mean | a | at most NV_TEST_NOISE_A + 1 / sqrt( n ), n the level-0 texels under a texel ( two
// independent sample variances of n normals differ by about 0.6 / sqrt( n ) in a; the BC3 quantisation of y adds a bias )
static const double NV_TEST_CROSS_A = 0.1;
static const double NV_TEST_NOISE_A = 0.1;

/*
========================
R_NVTestCase

one picture in one mode: derive, then check the side file against its base; returns the failed checks
========================
*/
static int R_NVTestCase( const nvTestCase_t& test, bool mode1, int& checks )
{
	int failed = 0;
	idStr notes;
	const idStr label = va( "%s %s", test.name, mode1 ? "m1" : "m0" );
	const nvTestPicture_t kind = test.kind;
	const int width = test.width;
	const int height = test.height;
	const int lo = test.lo;
	const int hi = test.hi;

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
			else if( kind == NVT_STRIPES_X )
			{
				p[0] = ( byte )( ( x & 1 ) ? hi : lo );
				p[1] = 128;
			}
			else if( kind == NVT_STRIPES_Y )
			{
				p[0] = 128;
				p[1] = ( byte )( ( y & 1 ) ? hi : lo );
			}
			else if( kind == NVT_CROSS )
			{
				p[0] = ( byte )( ( x & 1 ) ? hi : lo );
				p[1] = ( byte )( ( y & 1 ) ? hi : lo );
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
	const uint32 j12NotBlue = test.j12NotBlue[mode1 ? 1 : 0];

	idBinaryImage nv( "nvselftest_nv2" );
	const bool derived = nv.DeriveNormalVarianceFrom( base );
	checks++;
	if( derived != eligible || eligible != ( j12NotBlue != 0 ) )
	{
		failed++;
		notes += va( " derive returned %d for %d levels;", derived ? 1 : 0, base.NumImages() );
	}
	if( !derived )
	{
		common->Printf( "  %s %-34s %d levels: not a chain the bake takes, as expected%s\n", failed ? "FAIL" : "ok  ", label.c_str(), base.NumImages(), notes.c_str() );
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

	// WP-J12b: red, green, the indices and the alpha blocks are the WP-J12 bake's to the bit
	const uint32 notBlue = R_NVTestNotBlueCRC( nv );
	checks++;
	if( notBlue != j12NotBlue )
	{
		failed++;
		notes += va( " every bit but blue's: %08x, the J12 bake's %08x;", notBlue, j12NotBlue );
	}

	int levelMismatch = 0;
	int channelMismatch = 0;
	int bitsMismatch = 0;
	int orderBroken = 0;
	int level0Red = 0;
	int level0Blue = 0;
	int blueAnalytic = 0;		// texels whose blue is not the case's analytic value
	double worstSteps = 0.0;
	double worstBlueSteps = 0.0;	// a block's weighted mean a against the long way's, in steps of 1 / 15
	double worstNoise = 0.0;		// noise: the largest of a level's weighted mean | a | over its tolerance
	idStr levels;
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
			// x ( alpha ) and y ( green ) decode bit for bit as the base's, in the padding too
			if( baseRgba[t * 4 + 1] != nvRgba[t * 4 + 1] || baseRgba[t * 4 + 3] != nvRgba[t * 4 + 3] )
			{
				channelMismatch++;
			}
			if( i == 0 && nvRgba[t * 4 + 0] != 0 )
			{
				level0Red++;
			}
			// WP-J12b: level 0's blue is the neutral 15, which decodes to 123, in every texel
			if( i == 0 && nvRgba[t * 4 + 2] != 123 )
			{
				level0Blue++;
			}
		}
		const byte* bd = base.GetImageData( i );
		const byte* nd = nv.GetImageData( i );
		for( int b = 0; b < ( pitch / 4 ) * ( rows / 4 ); b++ )
		{
			const byte* bb = bd + b * 16;
			const byte* nb = nd + b * 16;
			const int bc0 = bb[8] | ( bb[9] << 8 );
			const int bc1 = bb[10] | ( bb[11] << 8 );
			const int nc0 = nb[8] | ( nb[9] << 8 );
			const int nc1 = nb[10] | ( nb[11] << 8 );
			// the alpha block, green's bits and the indices byte for byte as the base's
			if( memcmp( bb, nb, 8 ) != 0 || memcmp( bb + 12, nb + 12, 4 ) != 0 || ( bc0 & 0x07E0 ) != ( nc0 & 0x07E0 ) || ( bc1 & 0x07E0 ) != ( nc1 & 0x07E0 ) )
			{
				bitsMismatch++;
			}
			// R0 >= R1; where red and green both tie, B0 >= B1; and the 565 words keep the order DecompressNormalMapDXT5
			// asserts where the base had it
			if( ( nc0 >> 11 ) < ( nc1 >> 11 ) || ( ( nc0 >> 5 ) == ( nc1 >> 5 ) && ( nc0 & 0x1F ) < ( nc1 & 0x1F ) ) || ( bc0 >= bc1 && nc0 < nc1 ) )
			{
				orderBroken++;
			}
		}

		if( kind == NVT_FLAT )
		{
			// no widening anywhere: blue stays 15 at every level
			for( int y = 0; y < bi.height; y++ )
			{
				for( int x = 0; x < bi.width; x++ )
				{
					blueAnalytic += ( nvRgba[( y * pitch + x ) * 4 + 2] != 123 ) ? 1 : 0;
				}
			}
		}

		if( i == 0 )
		{
			continue;
		}

		// the stored e against the expected one, in 5-bit steps, and blue against the long way
		const bimageImage_t& b0 = base.GetImageHeader( 0 );
		const int pitch0 = ( b0.width + 3 ) & ~3;
		const int rows0 = ( b0.height + 3 ) & ~3;
		idTempArray<byte> rgba0( pitch0 * rows0 * 4 );
		decoder.DecompressImageDXT5( base.GetImageData( 0 ), rgba0.Ptr(), pitch0, rows0 );
		const int wk = Min( bi.width, Max( 1, b0.width >> i ) );
		const int hk = Min( bi.height, Max( 1, b0.height >> i ) );

		// the long way's e, k and a of every texel of the level's logical size
		idTempArray<double> reference( wk * hk * 3 );
		for( int y = 0; y < hk; y++ )
		{
			for( int x = 0; x < wk; x++ )
			{
				double* r = &reference[( y * wk + x ) * 3];
				r[0] = R_NVTestTexel( rgba0.Ptr(), pitch0, b0.width, b0.height, wk, hk, x, y, r[1], r[2] );
			}
		}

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

		for( int by = 0; by < rows / 4; by++ )
		{
			for( int bx = 0; bx < pitch / 4; bx++ )
			{
				double stored = 0.0;
				double expectedE = 0.0;
				double weight = 0.0;
				double storedA = 0.0;
				double expectedA = 0.0;
				int count = 0;
				for( int t = 0; t < 16; t++ )
				{
					const int x = bx * 4 + ( t & 3 );
					const int y = by * 4 + ( t >> 2 );
					if( x >= bi.width || y >= bi.height )
					{
						continue;
					}
					const double* r = &reference[( Min( y, hk - 1 ) * wk + Min( x, wk - 1 ) ) * 3];
					const byte* texel = &nvRgba[( y * pitch + x ) * 4];
					stored += texel[0] / 255.0;
					expectedE += r[0];
					weight += r[1];
					storedA += r[1] * R_NormalVarianceDecodeAniso( texel[2] );
					expectedA += r[1] * r[2];
					count++;

					// WP-J12b: the analytic blue of the stripes and the x+y case
					const double aDecoded = R_NormalVarianceDecodeAniso( texel[2] );
					if( ( kind == NVT_CHECKER || kind == NVT_STRIPES_X ) && texel[2] != 247 )
					{
						blueAnalytic++;		// 30, a = +1
					}
					else if( kind == NVT_STRIPES_Y && texel[2] != 0 )
					{
						blueAnalytic++;		// 0, a = -1
					}
					else if( kind == NVT_CROSS && fabs( aDecoded ) > NV_TEST_CROSS_A )
					{
						blueAnalytic++;
					}
				}
				if( count > 0 && kind != NVT_FLAT && kind != NVT_CHECKER )
				{
					// each block's mean e, as decoded, against the mean of the long way's
					worstSteps = Max( worstSteps, fabs( stored - expectedE ) / count * 31.0 );
				}
				if( weight > 1.0e-9 )
				{
					// WP-J12b: each block's weighted mean a, as decoded, against the long way's
					worstBlueSteps = Max( worstBlueSteps, fabs( storedA - expectedA ) / weight * NV_BLUE_NEUTRAL );
				}
			}
		}

		nvLevelStats_t stats;
		R_NormalVarianceLevelStats( nv, i, stats );
		levels += va( " %dx%d:%.4f/%d/%.2f", stats.width, stats.height, stats.max2s2, stats.redBlocks, stats.meanAbsA );
		if( kind == NVT_FLAT && ( stats.max2s2 != 0.0 || stats.redBlocks != 0 ) )
		{
			failed++;
			notes += va( " level %d not 0;", i );
		}
		if( kind == NVT_NOISE && stats.sum2s2 > 0.0 )
		{
			const double n = ( ( double )b0.width * b0.height ) / ( ( double )wk * hk );
			worstNoise = Max( worstNoise, stats.meanAbsA / ( NV_TEST_NOISE_A + 1.0 / sqrt( n ) ) );
		}
	}
	checks += 11;
	if( levelMismatch )
	{
		failed++;
		notes += va( " %d levels differ in size;", levelMismatch );
	}
	if( channelMismatch )
	{
		failed++;
		notes += va( " %d texels' x or y differ;", channelMismatch );
	}
	if( bitsMismatch )
	{
		failed++;
		notes += va( " %d blocks' alpha, green or index bits differ;", bitsMismatch );
	}
	if( orderBroken )
	{
		failed++;
		notes += va( " %d blocks break R0 >= R1, B0 >= B1 under a tie, or c0 >= c1;", orderBroken );
	}
	if( level0Red )
	{
		failed++;
		notes += va( " %d level-0 texels have red;", level0Red );
	}
	if( level0Blue )
	{
		failed++;
		notes += va( " %d level-0 texels' blue is not 123;", level0Blue );
	}
	// within one 5-bit step ( a checker's value is exact up to rounding; a block's mean is the fit's to within a step )
	if( worstSteps > 1.0 )
	{
		failed++;
		notes += va( " red off by %.2f steps;", worstSteps );
	}
	// WP-J12b: a block's weighted mean a within one step of 1 / 15 of the long way's
	if( worstBlueSteps > 1.0 )
	{
		failed++;
		notes += va( " blue off by %.2f steps;", worstBlueSteps );
	}
	if( blueAnalytic )
	{
		failed++;
		notes += va( " %d texels' blue not the case's value;", blueAnalytic );
	}
	if( worstNoise > 1.0 )
	{
		failed++;
		notes += va( " noise's mean |a| at %.2f of its tolerance;", worstNoise );
	}

	// the same base gives the same bytes
	idBinaryImage again( "nvselftest_again" );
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

	// review fix ( F4 ): the proportional scan gives the same red, green, indices and alpha ( for these sizes every
	// footprint's sum is exact, so the pyramid's other order of additions cannot round differently ). WP-J12b: blue
	// within one 5-bit step ( the sums of squares may round by the order of their additions )
	nvTestProportionalOnly = true;
	idBinaryImage scan( "nvselftest_scan" );
	scan.DeriveNormalVarianceFrom( base );
	nvTestProportionalOnly = false;
	int scanNotBlue = 0;
	int scanRedStep = 0;
	int scanBlue = 0;
	int scanWorstBlue = 0;
	R_NVTestCompareDerivations( nv, scan, scanNotBlue, scanRedStep, scanBlue, scanWorstBlue );
	checks++;
	if( scanNotBlue != 0 || scanWorstBlue > 9 || scan.NumImages() != nv.NumImages() )
	{
		failed++;
		notes += va( " %d blocks differ from the proportional scan outside blue, %d in blue by up to %d;", scanNotBlue, scanBlue, scanWorstBlue );
	}

	common->Printf( "  %s %-34s %d levels, red worst %.2f, blue worst %.2f steps;%s%s\n", failed ? "FAIL" : "ok  ", label.c_str(), nv.NumImages(), worstSteps, worstBlueSteps, notes.c_str(), levels.c_str() );
	return failed;
}

/*
========================
R_NVTestPacked

WP-J12c ( the director's decision 10 ): packed bases written to and read back from memory files, in both modes and
with both encoders, sizes not a power of two or not a multiple of 4, and 2 x 2:
- the conversion's path ( the fresh chain packed and written ) and the in-place path ( the plain chain written as
  WriteGeneratedFile lays it out, loaded back with the GPU's level sizes, packed and written ) give the same file;
- its blocks are the side file's ( DeriveNormalVarianceFrom ) to the bit, and a packed base derived again is itself;
- the TrenchBroom exporter's decode gives the plain base's picture, and the plain base's is as before;
- the trailer is read back with its version, and a file cut in its trailer or in its levels, a damaged block, an
  overlong file and a plain one read as plain ( a cut level also as cut ); a later bake's version is read as it is
========================
*/
struct nvTestPackCase_t
{
	const char*		name;
	int				width;
	int				height;
	bool			mode1;
	bool			highQuality;
};

static const nvTestPackCase_t nvTestPackCases[] =
{
	{ "64x64",							64,		64,		false,	false },
	{ "64x64",							64,		64,		true,	false },
	{ "64x64 HQ",						64,		64,		false,	true },
	{ "64x64 HQ",						64,		64,		true,	true },
	{ "24x96 ( not a power of two )",	24,		96,		false,	false },
	{ "50x50 ( not a multiple of 4 )",	50,		50,		true,	false },
	{ "50x50 HQ",						50,		50,		true,	true },
	{ "9x13",							9,		13,		true,	false },
	{ "512x64",							512,	64,		false,	false },
	{ "2x2",							2,		2,		true,	false },
	{ "2x2 ( one level )",				2,		2,		false,	false },
};

static bool R_NVTestSameBlocks( const idBinaryImage& a, const idBinaryImage& b )
{
	if( a.NumImages() != b.NumImages() || a.GetFileHeader().format != b.GetFileHeader().format )
	{
		return false;
	}
	const int format = a.GetFileHeader().format;
	for( int i = 0; i < a.NumImages(); i++ )
	{
		const int bytes = R_NormalVarianceLevelBytes( a.GetImageHeader( i ), format );
		if( R_NormalVarianceLevelBytes( b.GetImageHeader( i ), format ) != bytes || memcmp( a.GetImageData( i ), b.GetImageData( i ), bytes ) != 0 )
		{
			return false;
		}
	}
	return true;
}

// a memory file's bytes read back as a base, with lengthChange bytes off ( < 0 ) or on ( > 0 ) its end and the byte at
// flip ( >= 0 ) flipped, or the trailer's version set to version ( >= 0 ); the trailer's CRC checked with verifyCrc
static bool R_NVTestReadBack( const idFile_Memory& written, int lengthChange, int flip, int version, bool verifyCrc, idBinaryImage& image, nvBaseFile_t& baseFile )
{
	const int length = written.Length() + lengthChange;
	idTempArray<byte> bytes( Max( length, 1 ) );
	memset( bytes.Ptr(), 0, Max( length, 1 ) );
	memcpy( bytes.Ptr(), written.GetDataPtr(), Min( length, written.Length() ) );
	if( flip >= 0 && flip < length )
	{
		bytes[flip] ^= 0x10;
	}
	if( version >= 0 && length >= NORMAL_VARIANCE_TRAILER_BYTES )
	{
		int bigVersion = version;
		idSwap::Big( bigVersion );
		memcpy( bytes.Ptr() + length - NORMAL_VARIANCE_TRAILER_BYTES + 4, &bigVersion, 4 );
	}
	idFile_Memory reader( "nvselftest_readback", ( const char* )bytes.Ptr(), length );
	return R_NormalVarianceLoadBaseFrom( image, &reader, FILE_NOT_FOUND_TIMESTAMP, baseFile, verifyCrc );
}

static int R_NVTestPacked( int& checks )
{
	int failed = 0;
	const ID_TIME_T sourceTime = ( ID_TIME_T )0x5F3759DF;		// any source time: both paths write it
	for( const nvTestPackCase_t& test : nvTestPackCases )
	{
		const int failedBefore = failed;
		idStr notes;
		const idStr label = va( "packed %s %s", test.name, test.mode1 ? "m1" : "m0" );
		idTempArray<byte> picture( test.width * test.height * 4 );
		unsigned int seed = 0x9E3779B9u ^ ( unsigned int )( test.width * 7919 + test.height * 104729 );
		for( int t = 0; t < test.width * test.height; t++ )
		{
			seed = seed * 1664525u + 1013904223u;
			picture[t * 4 + 0] = ( byte )( 32 + ( ( seed >> 8 ) % 192u ) );
			seed = seed * 1664525u + 1013904223u;
			picture[t * 4 + 1] = ( byte )( 32 + ( ( seed >> 8 ) % 192u ) );
			picture[t * 4 + 2] = 255;
			picture[t * 4 + 3] = 255;
		}
		image_highQualityCompression.SetBool( test.highQuality );
		idBinaryImage base( "nvselftest_pack" );
		R_NVTestMakeBase( base, picture.Ptr(), test.width, test.height, test.mode1 );
		image_highQualityCompression.SetBool( false );		// the self-test's held value
		const bool eligible = ( base.NumImages() > 1 );

		// the conversion's path
		idBinaryImage packed( "" );
		const bool packedOk = packed.PackNormalVarianceFrom( base );
		checks++;
		if( packedOk != eligible )
		{
			failed++;
			notes += va( " PackNormalVarianceFrom returned %d for %d levels;", packedOk ? 1 : 0, base.NumImages() );
		}
		idFile_Memory plainFile( "nvselftest_plain" );
		const bool plainWritten = R_NormalVarianceWriteBase( &plainFile, base, sourceTime, false );
		idBinaryImage plainLoaded( "nvselftest_pack" );
		nvBaseFile_t plainState;
		const bool plainRead = R_NVTestReadBack( plainFile, 0, -1, -1, true, plainLoaded, plainState );
		checks++;
		if( !plainWritten || !plainRead || plainState.packVersion != 0 || !plainState.levelsWhole || plainState.cut || plainState.damaged
				|| R_NormalVarianceBaseStale( plainState, true ) || ( eligible && !R_NormalVarianceBaseMayPack( plainState ) ) )
		{
			failed++;
			notes += va( " the plain file reads back as version %d, whole %d, cut %d;", plainState.packVersion, plainState.levelsWhole ? 1 : 0, plainState.cut ? 1 : 0 );
		}
		if( !eligible || !packedOk )
		{
			common->Printf( "  %s %-44s %d levels: not a chain the bake takes, as expected; read back plain%s\n", ( failed != failedBefore ) ? "FAIL" : "ok  ", label.c_str(), base.NumImages(), notes.c_str() );
			continue;
		}

		// a base: the base's name, header and level sizes, colour format CFM_NORMAL_DXT5; the encoders' level sizes are
		// what R_NormalVarianceWriteBase writes, so the plain file is WriteGeneratedFile's
		checks++;
		const bimageFile_t& bh = base.GetFileHeader();
		const bimageFile_t& ph = packed.GetFileHeader();
		bool sizesOk = ( idStr::Cmp( packed.GetName(), base.GetName() ) == 0 && ph.colorFormat == CFM_NORMAL_DXT5 && ph.format == bh.format && ph.textureType == bh.textureType
						 && ph.width == bh.width && ph.height == bh.height && ph.numLevels == bh.numLevels && packed.NumImages() == base.NumImages() );
		for( int i = 0; sizesOk && i < base.NumImages(); i++ )
		{
			sizesOk = ( base.GetImageHeader( i ).dataSize == R_NormalVarianceBlockBytes( base.GetImageHeader( i ) ) && packed.GetImageHeader( i ).dataSize == base.GetImageHeader( i ).dataSize );
		}
		if( !sizesOk )
		{
			failed++;
			notes += " name, header or level sizes not the base's;";
		}

		// the side file's blocks to the bit ( P4 )
		idBinaryImage side( "nvselftest_pack_nv2" );
		side.DeriveNormalVarianceFrom( base );
		checks++;
		if( !R_NVTestSameBlocks( packed, side ) )
		{
			failed++;
			notes += " blocks differ from the side file's;";
		}

		idFile_Memory converted( "nvselftest_converted" );
		const bool convertedWritten = R_NormalVarianceWriteBase( &converted, packed, sourceTime, true );

		// the in-place path: the plain file loaded back ( GPU-padded level sizes ), packed with its own header's time
		idBinaryImage inPlace( "" );
		inPlace.PackNormalVarianceFrom( plainLoaded );
		idFile_Memory rewritten( "nvselftest_rewritten" );
		const bool rewrittenWritten = R_NormalVarianceWriteBase( &rewritten, inPlace, plainLoaded.GetFileHeader().sourceFileTime, true );
		checks++;
		if( !convertedWritten || !rewrittenWritten || converted.Length() != rewritten.Length() || memcmp( converted.GetDataPtr(), rewritten.GetDataPtr(), converted.Length() ) != 0
				|| converted.Length() != plainFile.Length() + NORMAL_VARIANCE_TRAILER_BYTES )
		{
			failed++;
			notes += va( " the two paths' files differ ( %d and %d bytes, the plain one %d );", converted.Length(), rewritten.Length(), plainFile.Length() );
		}

		// read back: packed, whole, the same blocks; derived again, itself
		idBinaryImage readBack( "nvselftest_pack" );
		nvBaseFile_t state;
		const bool read = R_NVTestReadBack( converted, 0, -1, -1, true, readBack, state );
		checks++;
		if( !read || state.packVersion != NORMAL_VARIANCE_PACK_VERSION || !state.levelsWhole || state.cut || !state.crcChecked || state.damaged || R_NormalVarianceBaseMayPack( state ) || !R_NVTestSameBlocks( readBack, packed )
				|| readBack.GetFileHeader().colorFormat != CFM_NORMAL_DXT5 || readBack.GetFileHeader().sourceFileTime != sourceTime )
		{
			failed++;
			notes += va( " read back as version %d, whole %d, cut %d;", state.packVersion, state.levelsWhole ? 1 : 0, state.cut ? 1 : 0 );
		}
		idBinaryImage again( "" );
		again.PackNormalVarianceFrom( readBack );
		checks++;
		if( !R_NVTestSameBlocks( again, readBack ) )
		{
			failed++;
			notes += " not idempotent;";
		}

		// the TrenchBroom exporter's decode ( DeclManager.cpp, the director's decision 9 ): level 0 copied, red and blue
		// cleared ( R_NormalVarianceClearRedBlue ), through DecompressNormalMapDXT5. The packed base's picture equals the
		// plain one's, and the plain one's equals the exporter's before WP-J12c ( no clearing )
		{
			const bimageImage_t& level0 = base.GetImageHeader( 0 );
			const int dxtWidth = ( level0.width + 3 ) & ~3;
			const int dxtHeight = ( level0.height + 3 ) & ~3;
			const int blockBytes = ( dxtWidth / 4 ) * ( dxtHeight / 4 ) * 16;
			const int rgbaBytes = dxtWidth * dxtHeight * 4;
			idTempArray<byte> before( rgbaBytes );
			idTempArray<byte> plainExport( rgbaBytes );
			idTempArray<byte> packedExport( rgbaBytes );
			idTempArray<byte> blocks( blockBytes );
			idDxtDecoder decoder;
			decoder.DecompressNormalMapDXT5( base.GetImageData( 0 ), before.Ptr(), dxtWidth, dxtHeight );
			memcpy( blocks.Ptr(), base.GetImageData( 0 ), blockBytes );
			R_NormalVarianceClearRedBlue( blocks.Ptr(), blockBytes );
			decoder.DecompressNormalMapDXT5( blocks.Ptr(), plainExport.Ptr(), dxtWidth, dxtHeight );
			memcpy( blocks.Ptr(), readBack.GetImageData( 0 ), blockBytes );
			R_NormalVarianceClearRedBlue( blocks.Ptr(), blockBytes );
			decoder.DecompressNormalMapDXT5( blocks.Ptr(), packedExport.Ptr(), dxtWidth, dxtHeight );
			checks++;
			if( memcmp( before.Ptr(), plainExport.Ptr(), rgbaBytes ) != 0 || memcmp( plainExport.Ptr(), packedExport.Ptr(), rgbaBytes ) != 0 )
			{
				failed++;
				notes += " the exporter's decode of the packed base is not the plain one's, or the plain one's not as before;";
			}
		}

		// cut, damaged and overlong files read as plain; a cut level as cut too; a later version as it is. Review fix F7:
		// with the CRC checked, a whole trailer whose CRC fails, or whose version is 0, marks the base damaged: built again
		// with a source, used as it is without, never packed over. Review fix F6: without the CRC, a whole trailer is
		// taken as it reads ( damage inside the levels is not seen there, only with the setting on )
		const int levelByte = ( int )sizeof( bimageFile_t ) + 20 + 5;
		const int crcByte = converted.Length() - 6;
		const int laterVersion = NORMAL_VARIANCE_PACK_VERSION + 1;
		struct
		{
			const char*	what;
			int			lengthChange;
			int			flip;
			int			version;
			int			packVersion;		// with the CRC checked
			bool		damaged;
			int			packVersionUnchecked;
			bool		damagedUnchecked;
			bool		cut;
		} damaged[] =
		{
			{ "cut by 1 in the trailer",			-1,										-1,			-1,				0,				false,	0,				false,	false },
			{ "cut to the levels' end",				-NORMAL_VARIANCE_TRAILER_BYTES,			-1,			-1,				0,				false,	0,				false,	false },
			{ "cut by 1 in the last level",			-NORMAL_VARIANCE_TRAILER_BYTES - 1,		-1,			-1,				0,				false,	0,				false,	true },
			{ "a byte flipped in level 0",			0,										levelByte,	-1,				0,				true,	1,				false,	false },
			{ "a byte flipped in the trailer CRC",	0,										crcByte,	-1,				0,				true,	1,				false,	false },
			{ "the trailer's version 0",			0,										-1,			0,				0,				true,	0,				true,	false },
			{ "1 byte overlong",					1,										-1,			-1,				0,				false,	0,				false,	false },
			{ "a later bake's version",				0,										-1,			laterVersion,	laterVersion,	false,	laterVersion,	false,	false },
		};
		for( const auto& d : damaged )
		{
			idBinaryImage cut( "nvselftest_pack" );
			nvBaseFile_t cutState;
			R_NVTestReadBack( converted, d.lengthChange, d.flip, d.version, true, cut, cutState );
			idBinaryImage unchecked( "nvselftest_pack" );
			nvBaseFile_t uncheckedState;
			R_NVTestReadBack( converted, d.lengthChange, d.flip, d.version, false, unchecked, uncheckedState );
			checks += 2;
			// the load's decisions on it: built again with a source ( cut or damaged ), packed in place only when neither
			const bool stale = d.cut || d.damaged;
			if( cutState.packVersion != d.packVersion || cutState.damaged != d.damaged || cutState.cut != d.cut || R_NormalVarianceBaseStale( cutState, true ) != stale
					|| R_NormalVarianceBaseStale( cutState, false ) || ( stale && R_NormalVarianceBaseMayPack( cutState ) ) )
			{
				failed++;
				notes += va( " %s, CRC checked: version %d, damaged %d, cut %d;", d.what, cutState.packVersion, cutState.damaged ? 1 : 0, cutState.cut ? 1 : 0 );
			}
			if( uncheckedState.packVersion != d.packVersionUnchecked || uncheckedState.damaged != d.damagedUnchecked || uncheckedState.cut != d.cut || uncheckedState.crcChecked )
			{
				failed++;
				notes += va( " %s, CRC unchecked: version %d, damaged %d, cut %d;", d.what, uncheckedState.packVersion, uncheckedState.damaged ? 1 : 0, uncheckedState.cut ? 1 : 0 );
			}
		}

		common->Printf( "  %s %-44s %d levels, %d bytes: the two paths' files equal, the side file's blocks, idempotent, exported as the plain one, cut / damaged / overlong read as plain, damaged built again%s\n",
						( failed != failedBefore ) ? "FAIL" : "ok  ", label.c_str(), base.NumImages(), converted.Length(), notes.c_str() );
	}
	return failed;
}

/*
========================
R_NVTestConversionWrite

Review fix F1: a conversion whose packed write fails after the bake writes nothing, never the unchecked
WriteGeneratedFile, so its load uploads the packed image from memory. The write fails as a full disk would: a temporary
file whose every write is refused ( Abort then warns that it could not remove it: it never existed ). Review fix F3: the
temporary files' names, and a file that is not the base's own temporary file is closed with nothing written
========================
*/
class nvTestRefusingFile_t : public idFile
{
public:
	nvTestRefusingFile_t( const char* fileName ) : name( fileName ) { }

	virtual const char*	GetName() const
	{
		return name.c_str();
	}
	virtual const char*	GetFullPath() const
	{
		return "";
	}
	virtual int			Write( const void* buffer, int len )
	{
		writes++;
		return 0;
	}
	virtual int			Length() const
	{
		return 0;
	}
	virtual ID_TIME_T	Timestamp() const
	{
		return FILE_NOT_FOUND_TIMESTAMP;
	}
	virtual int			Tell() const
	{
		return 0;
	}
	virtual bool		FlushChecked()
	{
		return false;
	}

	static int			writes;

private:
	idStr				name;
};

int nvTestRefusingFile_t::writes = 0;

static int R_NVTestConversionWrite( int& checks )
{
	int failed = 0;
	idStr notes;
	const char* generatedName = "nvselftest_conversion#__0300";
	idStr binaryFileName;
	idBinaryImage::GetGeneratedFileName( binaryFileName, generatedName );
	idStr otherFileName;
	idBinaryImage::GetGeneratedFileName( otherFileName, "nvselftest_conversion#__0300_m1" );

	// the names: a new one each call, each its own base's and no other's
	idStr first;
	idStr second;
	R_NormalVarianceTemporaryName( first, binaryFileName );
	R_NormalVarianceTemporaryName( second, binaryFileName );
	idStr otherName;
	R_NormalVarianceTemporaryName( otherName, otherFileName );
	checks++;
	if( first.Cmp( second ) == 0 || !R_NormalVarianceIsTemporaryOf( first, binaryFileName ) || !R_NormalVarianceIsTemporaryOf( second, binaryFileName )
			|| R_NormalVarianceIsTemporaryOf( first, otherFileName ) || R_NormalVarianceIsTemporaryOf( otherName, binaryFileName )
			|| R_NormalVarianceIsTemporaryOf( binaryFileName, binaryFileName ) || R_NormalVarianceIsTemporaryOf( va( "%s.1.2.bimage", binaryFileName.c_str() ), binaryFileName )
			|| R_NormalVarianceIsTemporaryOf( va( "%s..tmp", binaryFileName.c_str() ), binaryFileName ) || R_NormalVarianceIsTemporaryOf( va( "%s...tmp", binaryFileName.c_str() ), binaryFileName )
			|| !R_NormalVarianceIsTemporaryOf( va( "%s.x.tmp", binaryFileName.c_str() ), binaryFileName ) )
	{
		failed++;
		notes += va( " temporary names wrong ( %s, %s );", first.c_str(), second.c_str() );
	}

	if( fileSystem->ReadFile( binaryFileName, NULL, NULL ) >= 0 )
	{
		common->Printf( "  FAIL conversion write: %s exists before the test\n", binaryFileName.c_str() );
		checks++;
		return failed + 1;
	}
	idTempArray<byte> picture( 64 * 64 * 4 );
	unsigned int seed = 4242u;
	for( int i = 0; i < 64 * 64; i++ )
	{
		seed = seed * 1664525u + 1013904223u;
		picture[i * 4 + 0] = ( byte )( 64 + ( ( seed >> 8 ) & 127 ) );
		picture[i * 4 + 1] = ( byte )( 64 + ( ( seed >> 16 ) & 127 ) );
		picture[i * 4 + 2] = 255;
		picture[i * 4 + 3] = 255;
	}
	idBinaryImage im( generatedName );
	R_NVTestMakeBase( im, picture.Ptr(), 64, 64, false );
	idBinaryImage packed( "" );
	const bool baked = packed.PackNormalVarianceFrom( im );

	// another base's temporary file: closed, nothing written
	common->Printf( "  ( two warnings follow: another base's temporary file refused; then the refused temporary file, which never existed, cannot be removed )\n" );
	nvTestRefusingFile_t::writes = 0;
	const ID_TIME_T wrongFile = packed.WritePackedGeneratedFile( ( ID_TIME_T )1, new( TAG_IDFILE ) nvTestRefusingFile_t( otherName ) );
	checks++;
	if( wrongFile != FILE_NOT_FOUND_TIMESTAMP || nvTestRefusingFile_t::writes != 0 )
	{
		failed++;
		notes += va( " another base's temporary file was written to ( %d writes );", nvTestRefusingFile_t::writes );
	}

	// the base's own temporary file, refusing every write: nothing written anywhere, the plain base included
	nvTestRefusingFile_t::writes = 0;
	const ID_TIME_T written = R_NormalVarianceWriteConversion( im, packed, baked, ( ID_TIME_T )1, new( TAG_IDFILE ) nvTestRefusingFile_t( first ) );
	const bool plainWritten = ( fileSystem->ReadFile( binaryFileName, NULL, NULL ) >= 0 );
	if( plainWritten )
	{
		fileSystem->RemoveFile( binaryFileName );		// the test's own file, in case the fallback came back
	}
	checks++;
	if( !baked || written != FILE_NOT_FOUND_TIMESTAMP || nvTestRefusingFile_t::writes == 0 || plainWritten )
	{
		failed++;
		notes += va( " a failed packed write returned %d, %d writes tried, a base %s written;", ( int )( written != FILE_NOT_FOUND_TIMESTAMP ), nvTestRefusingFile_t::writes, plainWritten ? "WAS" : "not" );
	}
	common->Printf( "  %s conversion write: temporary names unique and checked; another base's temporary file left unwritten; a packed write that fails writes nothing, no plain base%s\n",
					failed ? "FAIL" : "ok  ", notes.c_str() );
	return failed;
}

/*
========================
R_NVTestBC7PreEncode

Stage 1 BC7 pre-encode check ( RGBA8 -> PackNormalVarianceFrom -> CompressLevelsFromRGBA8(FMT_BC7) ):
verifies non-zero max2s2, positive meanA for x-stripes, negative meanA for y-stripes,
near-0 level-0 red and near-123 (+-3) level-0 blue, and NVPK v12 trailer round-trip.
========================
*/
static int R_NVTestBC7PreEncode( int& checks )
{
	int failed = 0;
#if defined(USE_INTRINSICS_SSE) || defined(USE_INTRINSICS_NEON)
	const int size = 64;
	const int numLevels = 7;		// 64..1 (mode 1)
	const int lo = 95;
	const int hi = 160;
	const ID_TIME_T sourceTime = ( ID_TIME_T )0x5F3759DF;

	for( int axis = 0; axis < 2; axis++ )
	{
		const bool xStripes = ( axis == 0 );
		const int failedBefore = failed;
		idStr notes;

		idTempArray<byte> picture( size * size * 4 );
		for( int y = 0; y < size; y++ )
		{
			for( int x = 0; x < size; x++ )
			{
				byte* p = &picture[( y * size + x ) * 4];
				p[0] = xStripes ? ( byte )( ( x & 1 ) ? hi : lo ) : 128;
				p[1] = xStripes ? 128 : ( byte )( ( y & 1 ) ? hi : lo );
				p[2] = 255;
				p[3] = 255;
			}
		}

		idBinaryImage rgbaChain( "nvselftest_bc7" );
		textureFormat_t nvFmt = FMT_RGBA8;
		textureColor_t nvCol = CFM_NORMAL_DXT5;
		rgbaChain.Load2DFromMemory( size, size, picture.Ptr(), numLevels, nvFmt, nvCol, false, TD_BUMP, TR_REPEAT, 0, true );

		idBinaryImage rgbaPacked( "nvselftest_bc7" );
		const bool packedOk = rgbaPacked.PackNormalVarianceFrom( rgbaChain );

		idBinaryImage bc7( "" );
		const bool compOk = packedOk && bc7.CompressLevelsFromRGBA8( rgbaPacked, FMT_BC7, CFM_NORMAL_DXT5, true, true );
		checks++;
		if( !compOk || bc7.GetFileHeader().format != FMT_BC7 || bc7.GetFileHeader().colorFormat != CFM_NORMAL_DXT5 || bc7.NumImages() != numLevels )
		{
			failed++;
			notes += " CompressLevelsFromRGBA8 failed;";
			common->Printf( "  FAIL bc7 pre-encode %s:%s\n", xStripes ? "x-stripes" : "y-stripes", notes.c_str() );
			continue;
		}

		// Level 0: red near 0, blue near 123 (+-3)
		idTempArray<byte> level0Rgba( size * size * 4 );
		idDxtDecoder decoder;
		decoder.DecompressImageBC7( bc7.GetImageData( 0 ), level0Rgba.Ptr(), size, size );
		int maxRed0 = 0;
		int maxBlueDiff0 = 0;
		for( int t = 0; t < size * size; t++ )
		{
			maxRed0 = Max( maxRed0, ( int )level0Rgba[t * 4 + 0] );
			maxBlueDiff0 = Max( maxBlueDiff0, idMath::Abs( ( int )level0Rgba[t * 4 + 2] - 123 ) );
		}
		checks++;
		if( maxRed0 > 3 || maxBlueDiff0 > 3 )
		{
			failed++;
			notes += va( " level-0 red max %d, blue max diff %d from 123;", maxRed0, maxBlueDiff0 );
		}

		// Mip levels >= 1: non-zero max2s2 and signed meanA (+ for x-stripes, - for y-stripes)
		double minMax2s2 = 1.0;
		double level1MeanA = 0.0;
		bool mipStatsOk = true;
		for( int lvl = 1; lvl < bc7.NumImages(); lvl++ )
		{
			nvLevelStats_t stats;
			R_NormalVarianceLevelStats( bc7, lvl, stats );
			minMax2s2 = Min( minMax2s2, stats.max2s2 );
			if( lvl == 1 )
			{
				level1MeanA = stats.meanA;
			}
			if( stats.max2s2 <= 0.01 || ( xStripes ? ( stats.meanA <= 0.5 ) : ( stats.meanA >= -0.5 ) ) )
			{
				mipStatsOk = false;
				notes += va( " level %d max2s2=%.4f meanA=%+.3f;", lvl, stats.max2s2, stats.meanA );
			}
		}
		checks++;
		if( !mipStatsOk )
		{
			failed++;
		}

		// Round-trip packed BC7 with v12 magic and NVPK trailer CRC
		idFile_Memory mem( "nvselftest_bc7_packed" );
		const bool written = R_NormalVarianceWriteBase( &mem, bc7, sourceTime, true );
		idBinaryImage readBack( "nvselftest_bc7" );
		nvBaseFile_t state;
		const bool read = written && R_NVTestReadBack( mem, 0, -1, -1, true, readBack, state );
		checks++;
		if( !read || readBack.GetFileHeader().headerMagic != ( int )BIMAGE_MAGIC_BC7 || state.packVersion != NORMAL_VARIANCE_PACK_VERSION || !state.levelsWhole || !state.crcChecked || state.damaged )
		{
			failed++;
			notes += va( " round-trip magic=0x%08x version=%d damaged=%d;", ( unsigned int )readBack.GetFileHeader().headerMagic, state.packVersion, state.damaged ? 1 : 0 );
		}

		common->Printf( "  %s bc7 pre-encode %-10s %d levels: level-0 red<=%d blueOff<=%d, min max2s2=%.4f, level-1 meanA=%+.3f, v12 NVPK ok%s\n",
						( failed != failedBefore ) ? "FAIL" : "ok  ", xStripes ? "x-stripes" : "y-stripes", numLevels, maxRed0, maxBlueDiff0, minMax2s2, level1MeanA, notes.c_str() );
	}
#else
	( void )checks;
#endif
	return failed;
}

/*
========================
R_NormalVarianceSelfTest
========================
*/
static void R_NormalVarianceSelfTest()
{
	common->Printf( "normalVarianceProbe self-test ( per case: levels, the worst errors in 5-bit steps of red and of blue, then per level k >= 1 size:largest 2s2/blocks with red/weighted mean |a| )\n" );
	// fix F5: the recorded J12 checksums are of bases made by the fast normal-map encoder; image_highQualityCompression
	// picks the other one in Load2DFromMemory, so it is held at 0 while the test makes its bases, and put back after
	const bool highQualityCompression = image_highQualityCompression.GetBool();
	if( highQualityCompression )
	{
		common->Printf( "  image_highQualityCompression is 1: held at 0 for the self-test\n" );
		image_highQualityCompression.SetBool( false );
	}
	int failed = 0;
	int checks = 0;
	for( int mode = 0; mode < 2; mode++ )
	{
		for( const nvTestCase_t& test : nvTestCases )
		{
			failed += R_NVTestCase( test, mode == 1, checks );
		}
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

	// WP-J12c: the packed base
	failed += R_NVTestPacked( checks );
	failed += R_NVTestConversionWrite( checks );		// review fixes F1, F3
	failed += R_NVTestBC7PreEncode( checks );

	// the bake's cost: 1024 x 1024, 2048 x 2048 and ( fix F4 ) 4096 x 4096 noise maps in both modes, the pyramid against
	// the proportional scan ( the scan was the only way before the review fix ), with the blocks the two write
	// differently. WP-J12b: every bit but blue's against the WP-J12 bake's ( recorded from 8034cc72; none for 4096 x 4096 ),
	// blue against the scan within one step, and the bake's temporary memory at its peak
	const uint32 timingJ12NotBlue[3][2] = { { 0xc1464ecdu, 0xb46a23f0u }, { 0xb6aa3212u, 0xabbf0a28u }, { 0u, 0u } };
	for( int sizeIndex = 0; sizeIndex < 3; sizeIndex++ )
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
			idBinaryImage nv( "nvselftest_timing_nv2" );
			idBinaryImage scan( "nvselftest_timing_scan" );
			const uint64 t0 = Sys_Microseconds();
			const uint32 key = R_NormalVarianceBaseCRC( base );
			const uint64 t1 = Sys_Microseconds();
			const bool derived = nv.DeriveNormalVarianceFrom( base );
			const uint64 t2 = Sys_Microseconds();
			const int64 pyramidPeak = nvDerivePeakBytes;
			nvTestProportionalOnly = true;
			const bool scanned = scan.DeriveNormalVarianceFrom( base );
			nvTestProportionalOnly = false;
			const uint64 t3 = Sys_Microseconds();
			const int64 scanPeak = nvDerivePeakBytes;
			int notBlue = 0;
			int redStep = 0;
			int blueBlocks = 0;
			int worstBlue = 0;
			if( derived && scanned )
			{
				R_NVTestCompareDerivations( nv, scan, notBlue, redStep, blueBlocks, worstBlue );
			}
			int64 sideBytes = 0;
			for( int i = 0; derived && i < nv.NumImages(); i++ )
			{
				sideBytes += nv.GetImageHeader( i ).dataSize;
			}
			const uint32 nvNotBlue = derived ? R_NVTestNotBlueCRC( nv ) : 0;
			const uint32 j12NotBlue = timingJ12NotBlue[sizeIndex][mode];
			const bool ok = derived && scanned && key != 0 && notBlue == 0 && worstBlue <= 9 && ( j12NotBlue == 0 || nvNotBlue == j12NotBlue );
			checks++;
			if( !ok )
			{
				failed++;
			}
			common->Printf( "  %s timing %dx%d m%d: %d levels, key %.1f ms, derive %.1f ms ( the proportional scan %.1f ms ); against the scan %d blocks differ outside blue ( by up to %d steps of red ), %d in blue ( a texel by up to %d of 255 ); every bit but blue's %s; peak temporary memory %.1f MB ( the scan %.1f MB ), the side image %.1f MB\n",
							ok ? "ok  " : "FAIL", size, size, mode, base.NumImages(), ( t1 - t0 ) / 1000.0, ( t2 - t1 ) / 1000.0, ( t3 - t2 ) / 1000.0, notBlue, redStep, blueBlocks, worstBlue,
							( j12NotBlue == 0 ) ? "not recorded from J12" : ( ( nvNotBlue == j12NotBlue ) ? "equal to the J12 bake's" : "DIFFER from the J12 bake's" ),
							pyramidPeak / ( 1024.0 * 1024.0 ), scanPeak / ( 1024.0 * 1024.0 ), sideBytes / ( 1024.0 * 1024.0 ) );

			// the reviews of 2026-12-01 ( Neon 1 ): the same bakes feeding the load pacifier's progress, as a first load's
			// bakes do ( outside a level load the pacifier draws nothing, so this is the calls' own cost ): the same blocks,
			// the progress at 100 %, and the time against the plain bake, the best of three each, the two alternated
			double plainBest = 1.0e30;
			double fedBest = 1.0e30;
			bool fedSame = derived;
			bool fedFull = true;
			int fedSteps = 0;
			for( int rep = 0; rep < 3; rep++ )
			{
				idBinaryImage plain( "nvselftest_timing_plain" );
				const uint64 a0 = Sys_Microseconds();
				plain.DeriveNormalVarianceFrom( base );
				const uint64 a1 = Sys_Microseconds();
				idBinaryImage fed( "nvselftest_timing_fed" );
				R_NormalVariancePacifierBegin( size, size );
				const uint64 a2 = Sys_Microseconds();
				fed.DeriveNormalVarianceFrom( base, R_NormalVariancePacifierStep );
				const uint64 a3 = Sys_Microseconds();
				plainBest = Min( plainBest, ( a1 - a0 ) / 1000.0 );
				fedBest = Min( fedBest, ( a3 - a2 ) / 1000.0 );
				fedSame = fedSame && R_NVTestIdentical( plain, nv ) && R_NVTestIdentical( fed, nv );
				fedFull = fedFull && ( nvPacifierDone == 1.0f );
				fedSteps = nvPacifierSteps;
			}
			idBinaryImage fedScan( "nvselftest_timing_fedscan" );
			nvTestProportionalOnly = true;
			R_NormalVariancePacifierBegin( size, size );
			fedScan.DeriveNormalVarianceFrom( base, R_NormalVariancePacifierStep );
			nvTestProportionalOnly = false;
			const bool scanSame = scanned && R_NVTestIdentical( fedScan, scan );
			const bool scanFull = ( nvPacifierDone == 1.0f );
			const int scanSteps = nvPacifierSteps;
			common->LoadPacifierBinarizeEnd();
			const bool fedOk = fedSame && fedFull && scanSame && scanFull;
			checks++;
			if( !fedOk )
			{
				failed++;
			}
			common->Printf( "  %s pacifier %dx%d m%d: fed to the load pacifier the blocks %s, %d steps to %s ( the scan: %d steps to %s, its blocks %s ); derive %.1f ms against %.1f ms without, the best of three ( %+.1f %% )\n",
							fedOk ? "ok  " : "FAIL", size, size, mode, fedSame ? "equal" : "DIFFER", fedSteps, fedFull ? "100 %" : "LESS THAN 100 %", scanSteps, scanFull ? "100 %" : "LESS THAN 100 %",
							scanSame ? "equal" : "DIFFER", fedBest, plainBest, 100.0 * ( fedBest - plainBest ) / Max( plainBest, 1.0e-3 ) );
		}
	}

	if( highQualityCompression )
	{
		image_highQualityCompression.SetBool( true );		// fix F5: put back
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
R_NormalVarianceLoadSideFor

WP-J12b: the side file a loaded normal map was uploaded from, read from disk: its name from the image's resolved
generated name ( mode 1's when the image was resolved under image_mipFilter, else or then mode 0's, the shipped
fallback ), as the load names it. WP-J12c: for a normal map uploaded from a packed base, that base, with its trailer
========================
*/
static bool R_NormalVarianceLoadSideFor( const idImage* image, idBinaryImage& side )
{
	for( int hpTry = image->IsHighPrecisionNormal() ? 1 : 0; hpTry >= 0; hpTry-- )
	{
		for( int mode = image->GetOpts().mipFilter ? 1 : 0; mode >= 0; mode-- )
		{
			idStr generatedName = image->GetName();
			idImage::GetGeneratedName( generatedName, TD_BUMP, CF_2D, mode, 0, hpTry != 0 );
			if( image->NormalVariancePacked() )
			{
				side.SetName( generatedName );
				nvBaseFile_t baseFile;
				if( R_NormalVarianceLoadBase( side, FILE_NOT_FOUND_TIMESTAMP, baseFile, true ) != FILE_NOT_FOUND_TIMESTAMP && baseFile.packVersion > 0 )
				{
					return true;
				}
				continue;
			}
			idStr sideName;
			R_NormalVarianceSideName( sideName, generatedName );
			side.SetName( sideName );
			if( side.LoadFromGeneratedFile( FILE_NOT_FOUND_TIMESTAMP ) != FILE_NOT_FOUND_TIMESTAMP && side.GetFileHeader().colorFormat == CFM_NORMAL_DXT5_NV )
			{
				return true;
			}
		}
	}
	return false;
}

/*
========================
R_NormalVarianceLoadedCensus

normalVarianceProbe loaded: the loaded normal maps by state, so a check can see a changed setting reach them all.
WP-J12c: three states, packed ( from a packed base, right with the setting on or off ), side file and plain.
WP-J12b: then the ten loaded from their side files or packed bases whose blue carries the most direction at middle distance, ranked by
the weighted mean | a | of levels 2 to 4 ( sum of | a | 2 sigma^2 over sum of 2 sigma^2, the director's decision 8 ), a
map whose mean 2 sigma^2 there is below NV_CENSUS_FLOOR left out; read from the side files on disk, each name once ( the
image list may hold one picture twice, under two filters or repeats )
========================
*/
struct nvCensusEntry_t
{
	idStr	name;
	int		width;
	int		height;
	double	meanAbsA;		// levels 2 to 4, weighted by 2 sigma^2
	double	meanA;			// the same, signed: + the spread lies along the map's x ( the tangent ), - along y
	double	mean2s2;		// levels 2 to 4, over their texels
	double	shareStretched;	// the share of their 2 sigma^2 in blocks whose weighted mean | a | is above 0.5
};

class nvCensusByAniso_t : public idSort_Quick< nvCensusEntry_t, nvCensusByAniso_t >
{
public:
	int Compare( const nvCensusEntry_t& a, const nvCensusEntry_t& b ) const
	{
		return ( a.meanAbsA > b.meanAbsA ) ? -1 : ( ( a.meanAbsA < b.meanAbsA ) ? 1 : idStr::Icmp( a.name, b.name ) );
	}
};

static void R_NormalVarianceLoadedCensus()
{
	const bool on = image_normalVariance.GetBool();
	int bumps = 0;
	int fromSide = 0;
	int fromPacked = 0;		// WP-J12c
	int packedUnchecked = 0;	// review fix F6: their trailer's CRC not checked ( loaded with the setting off )
	int packOwed = 0;		// review fix F2: converted plain where packing may not write, packed at the next level load
	int packFailed = 0;		// review fix F4: a pack in place failed this session
	int fromBase = 0;
	int wanted = 0;
	int other = 0;
	int intrinsic = 0;
	idStr examples;
	int listed = 0;
	idList<nvCensusEntry_t> census;		// WP-J12b
	idHashIndex censusNames;
	int unread = 0;
	int tooFlat = 0;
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
		if( opts.textureType != DTT_2D || !R_NormalVarianceFormatSupported( opts.format ) || opts.numLevels < 2 || ( opts.colorFormat != CFM_NORMAL_DXT5 && opts.colorFormat != CFM_NORMAL_DXT5_NV ) )
		{
			other++;
			continue;
		}
		packOwed += image->NormalVariancePackOwed() ? 1 : 0;		// review fixes F2, F4: in any state
		packFailed += image->NormalVariancePackFailed() ? 1 : 0;
		if( opts.colorFormat == CFM_NORMAL_DXT5_NV || image->NormalVariancePacked() )
		{
			if( image->NormalVariancePacked() )
			{
				fromPacked++;		// WP-J12c: in the setting's state either way
				packedUnchecked += image->NormalVariancePackedChecked() ? 0 : 1;
			}
			else
			{
				fromSide++;
				if( !on && listed < 8 )
				{
					examples += va( " %s", image->GetName() );
					listed++;
				}
			}

			// WP-J12b: levels 2 to 4 of its side file, each name once
			const int nameHash = censusNames.GenerateKey( image->GetName(), false );
			bool seen = false;
			for( int c = censusNames.First( nameHash ); c != -1 && !seen; c = censusNames.Next( c ) )
			{
				seen = ( idStr::Icmp( census[c].name, image->GetName() ) == 0 );
			}
			if( seen )
			{
				continue;
			}
			idBinaryImage side( "" );
			if( !R_NormalVarianceLoadSideFor( image, side ) )
			{
				unread++;
				continue;
			}
			double sum2s2 = 0.0;
			double sumAbsA2s2 = 0.0;
			double sumA2s2 = 0.0;
			double stretched2s2 = 0.0;
			double texels = 0.0;
			for( int level = 2; level <= 4 && level < side.NumImages(); level++ )
			{
				nvLevelStats_t stats;
				R_NormalVarianceLevelStats( side, level, stats );
				sum2s2 += stats.sum2s2;
				sumAbsA2s2 += stats.sumAbsA2s2;
				sumA2s2 += stats.sumA2s2;
				stretched2s2 += stats.shareStretched * stats.sum2s2;
				texels += ( double )stats.width * stats.height;
			}
			// kept in the list, flat or not, so the name counts once
			nvCensusEntry_t& entry = census.Alloc();
			censusNames.Add( nameHash, census.Num() - 1 );
			entry.name = image->GetName();
			entry.width = side.GetFileHeader().width;
			entry.height = side.GetFileHeader().height;
			entry.meanAbsA = -1.0;		// flat: ranked last, not printed
			entry.meanA = 0.0;
			entry.mean2s2 = ( texels > 0.0 ) ? sum2s2 / texels : 0.0;
			entry.shareStretched = 0.0;
			if( texels <= 0.0 || sum2s2 < NV_CENSUS_FLOOR * texels )
			{
				tooFlat++;
				continue;
			}
			entry.meanAbsA = sumAbsA2s2 / sum2s2;
			entry.meanA = sumA2s2 / sum2s2;
			entry.shareStretched = stretched2s2 / sum2s2;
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
	// review fix F3: a temporary file of a packed base left by an engine killed while writing it ( each process names its
	// own, so none is written again )
	idFileList* temporaries = fileSystem->ListFilesTree( "generated/images", ".tmp|.tmp.*", false, false );
	const int temporaryFiles = temporaries->GetList().Num();
	fileSystem->FreeFileList( temporaries );
	common->Printf( "normalVarianceProbe loaded: image_normalVariance %d; %d normal maps loaded: %d packed ( %d with the trailer's CRC unchecked ), %d from their side files, %d plain ( %d waiting for a side file the backend may not make ), %d owed a pack at the next level load, %d whose pack in place failed this session, %d not chains the bake takes, %d intrinsic; %d temporary files under generated/images\n",
					on ? 1 : 0, bumps, fromPacked, packedUnchecked, fromSide, fromBase, wanted, packOwed, packFailed, other, intrinsic, temporaryFiles );
	if( listed > 0 )
	{
		common->Printf( "  not in the setting's state:%s\n", examples.c_str() );
	}

	// WP-J12b: the ranking
	if( fromSide + fromPacked > 0 )
	{
		census.SortWithTemplate( nvCensusByAniso_t() );
		common->Printf( "  the direction at levels 2 to 4 ( weighted mean |a| ): %d ranked, %d too flat ( mean 2s2 below %.3f ), %d side files or packed bases not read ( each name once )\n", census.Num() - tooFlat, tooFlat, NV_CENSUS_FLOOR, unread );
		common->Printf( "     mean |a|  mean a  share |a|>0.5  mean 2s2   size         image\n" );
		for( int i = 0; i < census.Num() && i < 10 && census[i].meanAbsA >= 0.0; i++ )
		{
			const nvCensusEntry_t& entry = census[i];
			common->Printf( "  %2d  %6.3f   %+6.3f    %6.3f        %7.4f   %4d x %-4d  %s\n", i + 1, entry.meanAbsA, entry.meanA, entry.shareStretched, entry.mean2s2, entry.width, entry.height, entry.name.c_str() );
		}
	}
}

/*
========================
R_NormalVarianceCompareSideFiles

normalVarianceProbe compare: every _nv2 side file the search paths list under generated/, against its base: is its key
the base's key as this build computes it, and does this build derive the same blocks ( how many differ, by how many
5-bit steps of red and, WP-J12b, of blue; every other bit must be the same ). WP-J12's _nv files are not this build's:
they are counted and left alone. WP-J12c: every normal map's base too: a packed one is derived again, which must give
it back to the bit ( the bake is idempotent: red's and blue's fits read only the indices, green and level 0's alpha and
green ), and a side file whose base is packed is an orphan, counted apart from the stale ones
========================
*/
struct nvPackedCompare_t
{
	int		bases;			// normal maps' bases ( #__0300 ), side files apart
	int		packed;			// with a trailer of a bake this build reads
	int		laterBake;		// of those, a later bake's ( not derived: another bake's bytes )
	int		equal;			// derived again to the same bytes
	int		differ;
	int		blocksDiffer;
	int		plainEligible;	// plain chains the bake takes
	int		cut;			// ending inside their levels
	int		damaged;		// review fix F7: a whole trailer whose CRC fails
	int		orphans;		// packed bases whose _nv2 side file is still on disk
};

static void R_NormalVarianceComparePackedBase( idStr generatedName, nvPackedCompare_t& stats )
{
	generatedName.StripFileExtension();		// .bimage
	idBinaryImage base( generatedName );
	nvBaseFile_t baseFile;
	if( R_NormalVarianceLoadBase( base, FILE_NOT_FOUND_TIMESTAMP, baseFile, true ) == FILE_NOT_FOUND_TIMESTAMP )
	{
		return;
	}
	stats.bases++;
	stats.cut += baseFile.cut ? 1 : 0;
	stats.damaged += baseFile.damaged ? 1 : 0;
	if( baseFile.packVersion == 0 )
	{
		// fix check 3: a cut or damaged base is counted as that, not also as a plain chain
		stats.plainEligible += ( !baseFile.cut && !baseFile.damaged && R_NormalVarianceEligible( base ) ) ? 1 : 0;
		return;
	}
	stats.packed++;
	idStr sideName;
	R_NormalVarianceSideName( sideName, generatedName );
	idStr sideFileName;
	idBinaryImage::GetGeneratedFileName( sideFileName, sideName );
	stats.orphans += ( fileSystem->ReadFile( sideFileName, NULL, NULL ) >= 0 ) ? 1 : 0;
	if( baseFile.packVersion > NORMAL_VARIANCE_PACK_VERSION )
	{
		stats.laterBake++;
		return;
	}
	const int baseFormat = base.GetFileHeader().format;
	if( baseFormat == FMT_BC7 )
	{
		// Pre-encoded 1st-gen BC7 packed bases are verified by the NVPK trailer CRC in R_NormalVarianceLoadBase above;
		// skip 2nd-gen BC7 re-derive comparison.
		stats.equal++;
		return;
	}
	idBinaryImage again( "" );
	// review fix F9: the differing units of every level are counted, not those of the first level that differs
	const bool derived = again.PackNormalVarianceFrom( base ) && again.NumImages() == base.NumImages();
	int blocks = derived ? 0 : 1;
	const int unitBytes = ( baseFormat == FMT_RGBA8 ) ? 4 : 16;
	for( int i = 0; derived && i < base.NumImages(); i++ )
	{
		const int levelUnits = R_NormalVarianceLevelBytes( base.GetImageHeader( i ), baseFormat ) / unitBytes;
		const byte* a = base.GetImageData( i );
		const byte* b = again.GetImageData( i );
		for( int k = 0; k < levelUnits; k++ )
		{
			blocks += ( memcmp( a + k * unitBytes, b + k * unitBytes, unitBytes ) != 0 ) ? 1 : 0;
		}
	}
	if( blocks == 0 )
	{
		stats.equal++;
		return;
	}
	stats.differ++;
	stats.blocksDiffer += blocks;
	if( stats.differ <= 20 )
	{
		common->Printf( "  packed base %s: %d blocks differ from its bake derived again\n", generatedName.c_str(), blocks );
	}
}

static void R_NormalVarianceCompareSideFiles()
{
	idFileList* files = fileSystem->ListFilesTree( "generated", ".bimage", true, true );
	nvPackedCompare_t packedStats;		// WP-J12c
	memset( &packedStats, 0, sizeof( packedStats ) );
	const idStr bumpSuffix = va( "#__%02d%02d", ( int )TD_BUMP, ( int )CF_2D );
	int orphanSideFiles = 0;
	int sideFiles = 0;
	int noBase = 0;
	int keyed = 0;
	int stale = 0;
	int refused = 0;
	int filesDiffer = 0;
	int blocks = 0;
	int blocksDiffer = 0;
	int redBlocks = 0;
	int blueBlocks = 0;
	int otherBits = 0;
	int worstStep = 0;
	int worstBlueStep = 0;
	int oldSideFiles = 0;
	int printed = 0;
	uint64 deriveUs = 0;
	uint64 keyUs = 0;
	for( int f = 0; f < files->GetList().Num(); f++ )
	{
		idStr sideName = files->GetList()[f];
		const int generatedSuffix = sideName.Find( '#' );
		// WP-J12c: a normal map's base ( #__0300, #__0300_m1 ), not a side file
		if( generatedSuffix >= 0 && idStr::Icmpn( sideName.c_str() + generatedSuffix, bumpSuffix, bumpSuffix.Length() ) == 0
				&& idStr::FindText( sideName.c_str() + generatedSuffix, "_nv", false ) == -1 && sideName.StripLeadingOnce( "generated/images/" ) )
		{
			R_NormalVarianceComparePackedBase( sideName, packedStats );
			continue;
		}
		if( generatedSuffix < 0 || idStr::FindText( sideName.c_str() + generatedSuffix, "_nv", false ) == -1 || !sideName.StripLeadingOnce( "generated/images/" ) )
		{
			continue;
		}
		sideName.StripFileExtension();		// .bimage
		idStr baseName = sideName;
		idStr extension;
		baseName.ExtractFileExtension( extension );
		baseName.StripFileExtension();
		if( !baseName.StripTrailingOnce( NORMAL_VARIANCE_SIDE_SUFFIX ) )
		{
			oldSideFiles += baseName.StripTrailingOnce( "_nv" ) ? 1 : 0;		// WP-J12's
			continue;
		}
		if( extension.Length() > 0 )
		{
			baseName.SetFileExtension( extension );
		}

		idBinaryImage base( baseName );
		idBinaryImage onDisk( sideName );
		nvBaseFile_t baseFile;		// WP-J12c
		// with the CRC ( fix check 3 ): a damaged base reads as plain, so its side file, which the load uses, is checked
		// against it and not counted as an orphan
		if( R_NormalVarianceLoadBase( base, FILE_NOT_FOUND_TIMESTAMP, baseFile, true ) == FILE_NOT_FOUND_TIMESTAMP )
		{
			noBase++;
			continue;
		}
		if( baseFile.packVersion > 0 )
		{
			orphanSideFiles++;		// its base is packed: no build of this kind reads it again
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
		int fileWorstBlue = 0;
		const int nvFormat = nv.GetFileHeader().format;
		const bool isBc7 = ( nvFormat == FMT_BC7 );
		const bool isRgba8 = ( nvFormat == FMT_RGBA8 );
		for( int i = 0; i < nv.NumImages(); i++ )
		{
			const bimageImage_t& level = nv.GetImageHeader( i );
			const int unitBytes = isRgba8 ? 4 : 16;
			const int levelBytes = R_NormalVarianceLevelBytes( level, nvFormat );
			const int levelUnits = levelBytes / unitBytes;
			if( onDisk.GetImageHeader( i ).dataSize < levelBytes )
			{
				fileBlocks += levelUnits;
				continue;
			}
			const byte* a = nv.GetImageData( i );
			const byte* b = onDisk.GetImageData( i );
			for( int k = 0; k < levelUnits; k++, a += unitBytes, b += unitBytes )
			{
				blocks++;
				if( memcmp( a, b, unitBytes ) == 0 )
				{
					continue;
				}
				fileBlocks++;
				if( isBc7 )
				{
					continue;
				}
				if( isRgba8 )
				{
					const int step = idMath::Abs( ( int )a[0] - ( int )b[0] );
					const int blueStep = idMath::Abs( ( int )a[2] - ( int )b[2] );
					fileWorst = Max( fileWorst, step );
					fileWorstBlue = Max( fileWorstBlue, blueStep );
					redBlocks += ( step > 0 ) ? 1 : 0;
					blueBlocks += ( blueStep > 0 ) ? 1 : 0;
					if( a[1] != b[1] || a[3] != b[3] )
					{
						otherBits++;
					}
					continue;
				}
				// red: the top 5 bits of each 565 word's high byte; blue ( WP-J12b ): the low 5 of its low byte
				const int step = Max( idMath::Abs( ( a[9] >> 3 ) - ( b[9] >> 3 ) ), idMath::Abs( ( a[11] >> 3 ) - ( b[11] >> 3 ) ) );
				const int blueStep = Max( idMath::Abs( ( a[8] & 0x1F ) - ( b[8] & 0x1F ) ), idMath::Abs( ( a[10] & 0x1F ) - ( b[10] & 0x1F ) ) );
				fileWorst = Max( fileWorst, step );
				fileWorstBlue = Max( fileWorstBlue, blueStep );
				redBlocks += ( step > 0 ) ? 1 : 0;
				blueBlocks += ( blueStep > 0 ) ? 1 : 0;
				if( memcmp( a, b, 8 ) != 0 || ( a[8] & 0xE0 ) != ( b[8] & 0xE0 ) || ( a[9] & 0x07 ) != ( b[9] & 0x07 ) || ( a[10] & 0xE0 ) != ( b[10] & 0xE0 ) || ( a[11] & 0x07 ) != ( b[11] & 0x07 ) || memcmp( a + 12, b + 12, 4 ) != 0 )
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
			worstBlueStep = Max( worstBlueStep, fileWorstBlue );
			if( printed++ < 20 )
			{
				common->Printf( "  %s: %d blocks differ, by up to %d steps of red and %d of blue\n", sideName.c_str(), fileBlocks, fileWorst, fileWorstBlue );
			}
		}
	}
	fileSystem->FreeFileList( files );
	common->Printf( "normalVarianceProbe compare: %d " NORMAL_VARIANCE_SIDE_SUFFIX " side files with a plain base ( %d without a base, %d whose base is packed ): %d keyed to their base by this build's key, %d stale; of the keyed, %d refused, %d differ from this build's derivation in %d of %d blocks: %d in red by up to %d steps, %d in blue by up to %d steps, %d blocks in other bits; keys %.1f ms, derivations %.1f ms in all; %d WP-J12 _nv files left alone\n",
					sideFiles, noBase, orphanSideFiles, keyed, stale, refused, filesDiffer, blocksDiffer, blocks, redBlocks, worstStep, blueBlocks, worstBlueStep, otherBits, keyUs / 1000.0, deriveUs / 1000.0, oldSideFiles );
	// WP-J12c
	common->Printf( "normalVarianceProbe compare: %d normal-map bases: %d packed ( %d derived again to the same bytes, %d differ in %d blocks, %d of a later bake not derived; %d with their " NORMAL_VARIANCE_SIDE_SUFFIX " side file still on disk ), %d plain chains the bake takes, %d cut short inside their levels, %d damaged ( a whole trailer whose CRC fails )\n",
					packedStats.bases, packedStats.packed, packedStats.equal, packedStats.differ, packedStats.blocksDiffer, packedStats.laterBake, packedStats.orphans, packedStats.plainEligible, packedStats.cut, packedStats.damaged );
}

/*
========================
normalVarianceProbe

normalVarianceProbe <normal map>: the image's base file as a 2D TD_BUMP image resolves it ( mode 1's name first when
image_mipFilter is set, then mode 0's, the shipped fallback ), its key, the state of its _nv2 side file, and per level the
blocks with red, the mean and largest 2 sigma^2 the bake gives it and ( WP-J12b ) the weighted mean | a | of blue and the
share of 2 sigma^2 in blocks above 0.5. normalVarianceProbe loaded: the loaded normal maps by state, then the ten with the
most direction at levels 2 to 4. normalVarianceProbe compare: the side files on disk against this build. Without an
argument: the self-test
========================
*/
CONSOLE_COMMAND( normalVarianceProbe, "WP-J12: normalVarianceProbe <normal map> prints per mip level the mean and largest 2 sigma^2 the bake gives it, the blocks it patches and the direction its blue holds, and its _nv2 side file's state; 'loaded' counts the loaded normal maps by state and ranks them by direction; 'compare' checks every side file on disk against this build; without an argument it runs the bake's self-test", NULL )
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
	nvBaseFile_t baseFile;		// WP-J12c
	for( int hpTry = image_highPrecisionNormals.GetBool() ? 1 : 0; hpTry >= 0 && !found; hpTry-- )
	{
		for( int mode = ( image_mipFilter.GetInteger() != 0 ) ? 1 : 0; mode >= 0 && !found; mode-- )
		{
			generatedName = imageName;
			idImage::GetGeneratedName( generatedName, TD_BUMP, CF_2D, mode, 0, hpTry != 0 );
			base.SetName( generatedName );
			found = ( R_NormalVarianceLoadBase( base, FILE_NOT_FOUND_TIMESTAMP, baseFile, true ) != FILE_NOT_FOUND_TIMESTAMP );
		}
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
	// WP-J12c: the base's own state, from its trailer and its length
	common->Printf( "  base: %s, %d bytes ( %s )\n", ( baseFile.packVersion > 0 ) ? va( "packed by bake version %d ( this build's %d ), its trailer's CRC the chain's", baseFile.packVersion, NORMAL_VARIANCE_PACK_VERSION ) : ( baseFile.damaged ? "DAMAGED ( a whole trailer whose CRC fails )" : "plain ( no whole trailer )" ),
					baseFile.length, baseFile.cut ? "CUT SHORT inside its levels" : ( baseFile.levelsWhole ? "its levels as the encoders size them" : "its levels not as the encoders size them" ) );
	if( !R_NormalVarianceEligible( base ) )
	{
		common->Printf( "  not a chain the bake takes ( 2D DXT5/RGBA8/BC7 CFM_NORMAL_DXT5, more than one level ): it loads as it is\n" );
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
		const int nvFormat = nv.GetFileHeader().format;
		bool same = ( onDisk.NumImages() == nv.NumImages() && onDisk.GetFileHeader().format == nvFormat && onDisk.GetFileHeader().colorFormat == CFM_NORMAL_DXT5_NV );
		for( int i = 0; same && i < nv.NumImages(); i++ )
		{
			const bimageImage_t& a = onDisk.GetImageHeader( i );
			const bimageImage_t& b = nv.GetImageHeader( i );
			const int levelBytes = R_NormalVarianceLevelBytes( b, nvFormat );
			same = ( a.level == b.level && a.width == b.width && a.height == b.height && a.dataSize >= levelBytes
					 && memcmp( onDisk.GetImageData( i ), nv.GetImageData( i ), levelBytes ) == 0 );
		}
		common->Printf( "  side file %s: key %08x, %s the base; its blocks %s this derivation ( %.2f ms )\n", sideName.c_str(), ( uint32 )onDisk.GetFileHeader().sourceFileTime,
						keyed ? "matches" : "STALE against", same ? "equal" : "DIFFER from", ( t3 - t2 ) / 1000.0 );
	}

	const idBinaryImage* statsImage = &nv;
	if( baseFile.packVersion > 0 && header.format == FMT_BC7 )
	{
		// 1st-gen pre-encoded packed BC7 base: report stats directly from the loaded packed base (skip 2nd-gen lossy re-encode)
		common->Printf( "  BC7 pre-encoded packed base ( 1st-gen stats; side-file derivation skipped )\n" );
		statsImage = &base;
	}
	common->Printf( "  level   size        blocks  with red  mean 2s2  largest 2s2  mean |a|  mean a  share |a|>0.5\n" );
	for( int i = 0; i < statsImage->NumImages(); i++ )
	{
		nvLevelStats_t stats;
		R_NormalVarianceLevelStats( *statsImage, i, stats );
		common->Printf( "  %5d   %4d x %-4d  %6d  %8d  %8.5f  %8.5f     %6.3f  %+6.3f    %6.3f\n", i, stats.width, stats.height, stats.blocks, stats.redBlocks, stats.mean2s2, stats.max2s2, stats.meanAbsA, stats.meanA, stats.shareStretched );
	}
}
#endif // !defined( DMAP ): the probe
