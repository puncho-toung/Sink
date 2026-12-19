/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "CmdlineProgressbar.h"
#include "../framework/Common_local.h" // commonLocal.WaitGameThread();

#include <sys/DeviceManager.h>
// ---- TRACK J ( WP-J33 ) ----
#include "RenderWorld_lightgrid_rays.h"
// ---- END TRACK J ----
#include "RenderWorld_lightgrid_local.h"

/*
===============================================================================

Baking light grids files

===============================================================================
*/

static const char* envDirection[6] = { "_px", "_nx", "_py", "_ny", "_pz", "_nz" };

/// http://www.mpia-hd.mpg.de/~mathar/public/mathar20051002.pdf
/// http://www.rorydriscoll.com/2012/01/15/cubemap-texel-solid-angle/
static inline float AreaElement( float _x, float _y )
{
	return atan2f( _x * _y, sqrtf( _x * _x + _y * _y + 1.0f ) );
}

/// u and v should be center adressing and in [-1.0 + invSize.. 1.0 - invSize] range.
static inline float CubemapTexelSolidAngle( float u, float v, float _invFaceSize )
{
	// Specify texel area.
	const float x0 = u - _invFaceSize;
	const float x1 = u + _invFaceSize;
	const float y0 = v - _invFaceSize;
	const float y1 = v + _invFaceSize;

	// Compute solid angle of texel area.
	const float solidAngle = AreaElement( x1, y1 )
							 - AreaElement( x0, y1 )
							 - AreaElement( x1, y0 )
							 + AreaElement( x0, y0 )
							 ;

	return solidAngle;
}

static inline idVec3 MapXYSToDirection( uint64 x, uint64 y, uint64 s, uint64 width, uint64 height )
{
	float u = ( ( x + 0.5f ) / float( width ) ) * 2.0f - 1.0f;
	float v = ( ( y + 0.5f ) / float( height ) ) * 2.0f - 1.0f;
	v *= -1.0f;

	idVec3 dir( 0, 0, 0 );

	// +x, -x, +y, -y, +z, -z
	switch( s )
	{
		case 0:
			dir = idVec3( 1.0f, v, -u );
			break;
		case 1:
			dir = idVec3( -1.0f, v, u );
			break;
		case 2:
			dir = idVec3( u, 1.0f, -v );
			break;
		case 3:
			dir = idVec3( u, -1.0f, v );
			break;
		case 4:
			dir = idVec3( u, v, 1.0f );
			break;
		case 5:
			dir = idVec3( -u, v, -1.0f );
			break;
	}

	dir.Normalize();

	return dir;
}

/*
==================
R_BuildLightGridShTable

//puncho - concurrency TB1c: the shared table of CalculateLightGridPointJob, built once a bake on its thread. The
same loops, the same functions and the same expressions as the job's own loop, in its order, stopping where the job
reads radiance; R_CubeMapTexelHDR16F is the texel choice of R_SampleCubeMapHDR16F, and u and v are its texel
coordinates as the sampler returns them. Invalid samples ( a NaN basis value ) are left out, as the job skips them.
The caller allocates the table ( LIGHTGRID_SH_TABLE_SAMPLES entries ) and records it in the bake context first ( RB3-01 );
this fills it and returns how many entries it used.
==================
*/

// ---- TRACK J ( WP-J33 ) ----
// the face sizes a light-grid table can be built for: a cosine bin is a block of faceSize / 32 texels a side, and the
// tables hold at most LIGHTGRID_SH_TABLE_SAMPLES entries
bool R_LightGridFaceSizeValid( const int faceSize )
{
	return faceSize == 32 || faceSize == 64 || faceSize == 128 || faceSize == ENVPROBE_CAPTURE_SIZE;
}

// the offset from a texel's index to the point CubemapTexelSolidAngle takes as its centre. At ENVPROBE_CAPTURE_SIZE the
// capture bake's corner rule stays ( 0, today's bytes; its skew is 0.8 % on a corner bin ); a smaller ray face takes the
// true centre ( 0.5 ), where the corner rule would skew a 64-texel face's corner bin by 3.1 %
static float R_LightGridTexelCentre( const int faceSize )
{
	return ( faceSize == ENVPROBE_CAPTURE_SIZE ) ? 0.0f : 0.5f;
}
// ---- END TRACK J ----

int R_BuildLightGridShTable( lightGridShSample_t* table, const int faceSize )	// TRACK J ( WP-J33 ): faceSize
{
	// ---- TRACK J ( WP-J33 ) ----
	if( !R_LightGridFaceSizeValid( faceSize ) )
	{
		assert( 0 );
		return 0;
	}
	const float centre = R_LightGridTexelCentre( faceSize );
	const float invDstSize = 1.0f / float( faceSize );
	const idVec2i sourceImageSize( faceSize, faceSize );
	// ---- END TRACK J ----

	int numSamples = 0;

	for( int side = 0; side < 6; side++ )
	{
		for( int x = 0; x < sourceImageSize.x; x++ )
		{
			for( int y = 0; y < sourceImageSize.y; y++ )
			{
				// convert UV coord to 3D direction
				idVec3 dir = MapXYSToDirection( x, y, side, sourceImageSize.x, sourceImageSize.y );

				int axis, texelX, texelY;
				R_CubeMapTexelHDR16F( dir, faceSize, axis, texelX, texelY );	// TRACK J ( WP-J33 )

				// R_SampleCubeMapHDR16F: u = x; v = y;
				float u, v;
				u = texelX + centre;	// TRACK J ( WP-J33 ): + 0 at ENVPROBE_CAPTURE_SIZE
				v = texelY + centre;

				// convert from [0 .. size-1] to [-1.0 + invSize .. 1.0 - invSize]
				const float uu = 2.0f * ( u * invDstSize ) - 1.0f;
				const float vv = 2.0f * ( v * invDstSize ) - 1.0f;

				float texelArea = CubemapTexelSolidAngle( uu, vv, invDstSize );

				const SphericalHarmonicsT<float, 4>& sh = shEvaluate<4>( dir );

				bool shValid = true;
				for( int i = 0; i < shSize( 4 ); i++ )
				{
					if( IsNAN( sh[i] ) )
					{
						shValid = false;
						break;
					}
				}

				if( shValid )
				{
					lightGridShSample_t& sample = table[numSamples++];
					sample.sh = sh;
					sample.texelArea = texelArea;
					sample.face = axis;
					sample.texel = ( texelY * faceSize + texelX ) * 3;	// TRACK J ( WP-J33 )
				}
			}
		}
	}

	return numSamples;
}

// ---- TRACK J ( WP-J7 ) ----
/*
==================
R_BuildLightGridCosineTable

The shared table of R_LightGridTileByCosineSum, built once a bake on its thread: the same enumeration of sides, x and
y as R_BuildLightGridShTable, the same MapXYSToDirection, R_CubeMapTexelHDR16F and CubemapTexelSolidAngle calls, but
no SH basis - a cosine weighted tile only needs each texel's direction, its face, its texel and its solid angle.
Every block of block x block texels of a face shares one bin, and a bin's direction is the area weighted mean of its
texels'. No sample is dropped for a NaN basis ( there is none ); only one whose direction or area is not finite is.
The caller allocates the table ( LIGHTGRID_SH_TABLE_SAMPLES entries ) and records it in the bake context first
( RB3-01 ); this fills it and returns how many entries it used.
==================
*/
int R_BuildLightGridCosineTable( lightGridCosineTable_t* table, const int faceSize )	// TRACK J ( WP-J33 ): faceSize
{
	// ---- TRACK J ( WP-J33 ) ----
	if( !R_LightGridFaceSizeValid( faceSize ) )
	{
		assert( 0 );
		table->numSamples = 0;
		return 0;
	}
	const float centre = R_LightGridTexelCentre( faceSize );
	const float invDstSize = 1.0f / float( faceSize );
	const int block = faceSize / LIGHTGRID_COSINE_FACE_SIZE;
	// ---- END TRACK J ----
	idTempArray<idVec3> binDirSum( LIGHTGRID_COSINE_BINS );
	binDirSum.Zero();

	int numSamples = 0;
	for( int side = 0; side < 6; side++ )
	{
		for( int x = 0; x < faceSize; x++ )	// TRACK J ( WP-J33 ): faceSize, here and below
		{
			const int bx = x / block;
			for( int y = 0; y < faceSize; y++ )
			{
				const int by = y / block;
				const int bin = ( side * LIGHTGRID_COSINE_FACE_SIZE + by ) * LIGHTGRID_COSINE_FACE_SIZE + bx;
				const idVec3 dir = MapXYSToDirection( x, y, side, faceSize, faceSize );

				int axis, texelX, texelY;
				R_CubeMapTexelHDR16F( dir, faceSize, axis, texelX, texelY );

				// R_SampleCubeMapHDR16F: u = x; v = y;
				const float uu = 2.0f * ( ( float( texelX ) + centre ) * invDstSize ) - 1.0f;
				const float vv = 2.0f * ( ( float( texelY ) + centre ) * invDstSize ) - 1.0f;
				const float texelArea = CubemapTexelSolidAngle( uu, vv, invDstSize );

				if( IsNAN( dir ) || IsNAN( texelArea ) )
				{
					continue;
				}

				binDirSum[bin] += dir * texelArea;

				lightGridCosineSample_t& s = table->samples[numSamples++];
				s.texelArea = texelArea;
				s.face = axis;
				s.texel = ( texelY * faceSize + texelX ) * 3;
				s.bin = bin;
			}
		}
	}

	for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
	{
		table->binDirs[b] = binDirSum[b];
		if( table->binDirs[b].LengthSqr() > 0.0f )
		{
			table->binDirs[b].Normalize();
		}
		else
		{
			// there should be none: every bin holds a whole block of texels
			table->binDirs[b] = idVec3( 0.0f, 0.0f, 1.0f );
		}
	}

	assert( numSamples <= LIGHTGRID_SH_TABLE_SAMPLES );
	table->numSamples = numSamples;

	return numSamples;
}

/*
==================
R_LightGridTileByCosineSum

The tile the default bake writes: the irradiance integral straight off the six captured faces, cosine weighted, with
no L4 projection in between. Each bin holds the flux of its block of capture texels and one direction, so a texel of
the tile costs one dot product per bin instead of the 25 basis values and 25 coefficient multiplies of the harmonic
tile; a bin whose direction faces away is skipped, its cosine weight is 0. D5 ( r_lightGridDirGain, the last bounce
only ) darkens the side of a direction the light does not come from: the sum's own L1 dipole, evaluated per texel
and added where it is negative, before the clamp at 0. Every channel ends at or above LIGHTGRID_VALID_FLOOR, so no
texel of the atlas is a bare zero ( the reader's validity rule ).
==================
*/
static void R_LightGridTileByCosineSum( calcLightGridPointParms_t* parms, halfFloat_t* buffers[6] )
{
	idTempArray<idVec3> binFlux( LIGHTGRID_COSINE_BINS );
	idTempArray<idVec3> localBinDirs( parms->cosineTable == NULL ? LIGHTGRID_COSINE_BINS : 1 );
	binFlux.Zero();

	const idVec3* binDirs = NULL;
	// TRACK J ( WP-J33 ): a later ray bounce's faces are a change to bounce 0's ( the shortcut ): a negative change ( a
	// stage whose slope is negative ) is kept, as the capture's clamp acts on the sum ( Neon, part D review 2 )
	const float lowest = ( parms->bounce0 != NULL && parms->bounce0Mode == LIGHTGRID_BOUNCE0_ADD ) ? -idMath::INFINITUM : 0.0f;
	if( parms->cosineTable != NULL )
	{
		const float* halfToFloat = parms->halfToFloat;
		const lightGridCosineSample_t* samples = parms->cosineTable->samples;
		const int numSamples = parms->cosineTable->numSamples;
		for( int i = 0; i < numSamples; i++ )
		{
			const lightGridCosineSample_t& sample = samples[i];
			const halfFloat_t* texel = &buffers[sample.face][sample.texel];

			idVec3 radiance;
			if( halfToFloat != NULL )
			{
				radiance[0] = Max( lowest, halfToFloat[texel[0]] );
				radiance[1] = Max( lowest, halfToFloat[texel[1]] );
				radiance[2] = Max( lowest, halfToFloat[texel[2]] );
			}
			else
			{
				radiance[0] = Max( lowest, F16toF32( texel[0] ) );
				radiance[1] = Max( lowest, F16toF32( texel[1] ) );
				radiance[2] = Max( lowest, F16toF32( texel[2] ) );
			}
			binFlux[sample.bin] += radiance * sample.texelArea;
		}
		binDirs = parms->cosineTable->binDirs;
	}
	else	// bakeLightGrids -exactSh: the same sum, with no table under it
	{
		// TRACK J ( WP-J33 ): the corner rule below is the capture's; the ray bake must refuse -exactSh with a smaller face
		assert( parms->faceSize == ENVPROBE_CAPTURE_SIZE );
		const int faceSize = ENVPROBE_CAPTURE_SIZE;
		const float invDstSize = 1.0f / float( faceSize );
		const int block = faceSize / LIGHTGRID_COSINE_FACE_SIZE;
		localBinDirs.Zero();
		for( int side = 0; side < 6; side++ )
		{
			for( int x = 0; x < faceSize; x++ )
			{
				const int bx = x / block;
				for( int y = 0; y < faceSize; y++ )
				{
					const int by = y / block;
					const int bin = ( side * LIGHTGRID_COSINE_FACE_SIZE + by ) * LIGHTGRID_COSINE_FACE_SIZE + bx;
					const idVec3 dir = MapXYSToDirection( x, y, side, faceSize, faceSize );

					float u, v;
					idVec3 radiance;
					R_SampleCubeMapHDR16F( dir, faceSize, buffers, &radiance[0], u, v );

					radiance[0] = Max( lowest, radiance[0] );	// TRACK J ( WP-J33 ): lowest 0 but in a later ray bounce
					radiance[1] = Max( lowest, radiance[1] );
					radiance[2] = Max( lowest, radiance[2] );

					// convert from [0 .. size-1] to [-1.0 + invSize .. 1.0 - invSize]
					const float uu = 2.0f * ( u * invDstSize ) - 1.0f;
					const float vv = 2.0f * ( v * invDstSize ) - 1.0f;
					const float texelArea = CubemapTexelSolidAngle( uu, vv, invDstSize );

					binFlux[bin] += radiance * texelArea;
					localBinDirs[bin] += dir * texelArea;
				}
			}
		}
		for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
		{
			if( localBinDirs[b].LengthSqr() > 0.0f )
			{
				localBinDirs[b].Normalize();
			}
			else
			{
				localBinDirs[b] = idVec3( 0.0f, 0.0f, 1.0f );
			}
		}
		binDirs = localBinDirs.Ptr();
	}

	// D5: the sum's own L1 dipole per channel; E1( dir )_c = ( dipole[c] * dir ) / ( 2 * PI )
	const float dirGain = parms->dirGain;
	const bool applyDirGain = ( dirGain > 1.0f );
	// ---- TRACK J ( WP-J33 ) ----
	// the bounce-0 store ( ray bake only ): bounce 0 keeps this sum's tile and dipoles before D5 and the floor; a later
	// bounce adds them to its own, which equals a full re-trace because both parts are linear in the face radiance and
	// clamped at 0 per texel before the binning ( lanes/j/J33/NOTES.md B.3 item 3 )
	float* const bounce0 = ( parms->bounce0Mode != LIGHTGRID_BOUNCE0_NONE ) ? parms->bounce0 : NULL;
	const bool storeBounce0 = ( bounce0 != NULL && parms->bounce0Mode == LIGHTGRID_BOUNCE0_STORE );
	const bool addBounce0 = ( bounce0 != NULL && parms->bounce0Mode == LIGHTGRID_BOUNCE0_ADD );
	assert( bounce0 == NULL || storeBounce0 || addBounce0 );
	// only D5 reads the dipoles: bounce 0 stores them for the last bounce, which adds them to its own
	const bool needDipoles = applyDirGain || storeBounce0;
	// ---- END TRACK J ----
	idVec3 dipole[3] = { vec3_zero, vec3_zero, vec3_zero };
	if( needDipoles )	// TRACK J ( WP-J33 ): applyDirGain alone before
	{
		for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
		{
			const idVec3& f = binFlux[b];
			const idVec3& w = binDirs[b];
			dipole[0] += w * f.x;
			dipole[1] += w * f.y;
			dipole[2] += w * f.z;
		}
	}
	// ---- TRACK J ( WP-J33 ) ----
	if( storeBounce0 || ( addBounce0 && applyDirGain ) )
	{
		float* storedDipole = bounce0 + LIGHTGRID_BOUNCE0_TILE_FLOATS;
		for( int c = 0; c < 3; c++ )
		{
			if( storeBounce0 )
			{
				storedDipole[c * 3 + 0] = dipole[c].x;
				storedDipole[c * 3 + 1] = dipole[c].y;
				storedDipole[c * 3 + 2] = dipole[c].z;
			}
			else
			{
				dipole[c].x += storedDipole[c * 3 + 0];
				dipole[c].y += storedDipole[c * 3 + 1];
				dipole[c].z += storedDipole[c * 3 + 2];
			}
		}
	}
	// ---- END TRACK J ----

	const float invPi = 1.0f / idMath::PI;
	const float invTwoPi = 1.0f / ( 2.0f * idMath::PI );

	for( int x = 0; x < parms->outWidth; x++ )
	{
		for( int y = 0; y < parms->outHeight; y++ )
		{
			idVec2 octCoord = NormalizedOctCoord( x, y, parms->outWidth );

			// convert UV coord to 3D direction
			idVec3 dir;

			dir.FromOctahedral( octCoord );

			idVec3 irrad( 0.0f, 0.0f, 0.0f );
			for( int b = 0; b < LIGHTGRID_COSINE_BINS; b++ )
			{
				const float ndotl = dir * binDirs[b];
				if( ndotl > 0.0f )
				{
					irrad += binFlux[b] * ndotl;
				}
			}
			irrad *= invPi;

			// ---- TRACK J ( WP-J33 ) ----
			if( bounce0 != NULL )
			{
				const int t = ( y * parms->outWidth + x ) * 3;
				assert( t + 2 < LIGHTGRID_BOUNCE0_TILE_FLOATS );
				if( storeBounce0 )
				{
					bounce0[t + 0] = irrad.x;
					bounce0[t + 1] = irrad.y;
					bounce0[t + 2] = irrad.z;
				}
				else if( addBounce0 )
				{
					irrad.x += bounce0[t + 0];
					irrad.y += bounce0[t + 1];
					irrad.z += bounce0[t + 2];
				}
			}
			// ---- END TRACK J ----

			if( applyDirGain )
			{
				for( int c = 0; c < 3; c++ )
				{
					const float e1 = ( dipole[c] * dir ) * invTwoPi;
					if( e1 < 0.0f )
					{
						irrad[c] += ( dirGain - 1.0f ) * e1;
					}
				}
			}

			idVec3 outColor;
			outColor[0] = Max( LIGHTGRID_VALID_FLOOR, irrad.x );
			outColor[1] = Max( LIGHTGRID_VALID_FLOOR, irrad.y );
			outColor[2] = Max( LIGHTGRID_VALID_FLOOR, irrad.z );

			//outColor = dir * 0.5 + idVec3( 0.5f, 0.5f, 0.5f );

			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 0] = F32toF16( outColor[0] );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 1] = F32toF16( outColor[1] );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 2] = F32toF16( outColor[2] );
		}
	}
}
// ---- END TRACK J ----

void CalculateLightGridPointJob( calcLightGridPointParms_t* parms )
{
	halfFloat_t*		buffers[6];

	int	start = Sys_Milliseconds();

	for( int i = 0; i < 6; i++ )
	{
		buffers[ i ] = ( halfFloat_t* ) parms->radiance[ i ];
	}

	// ---- TRACK J ( WP-J7 ) ----
	// the owner's choice: by default the tile is the direct cosine sum of the six faces, and today's harmonic tile
	// is only there behind -harmonics. This early return is that else: it leaves the body below exactly where it
	// was, so both tiles stay easy to bake and compare
	if( !parms->useHarmonics )
	{
		R_LightGridTileByCosineSum( parms, buffers );

		parms->time = Sys_Milliseconds() - start;
		return;
	}
	// ---- END TRACK J ----

	// TRACK J ( WP-J33 ): only -exactSh's loop below reads these, and it is the capture's ( corner rule ): the ray bake must
	// refuse -exactSh with a smaller face; with the table, the table was built for parms->faceSize
	assert( parms->shTable != NULL || parms->faceSize == ENVPROBE_CAPTURE_SIZE );
	const int faceSize = ENVPROBE_CAPTURE_SIZE;
	const float invDstSize = 1.0f / float( faceSize );
	const idVec2i sourceImageSize( faceSize, faceSize );

	// build L4 Spherical Harmonics from source image
	SphericalHarmonicsT<idVec3, 4> shRadiance;

	for( int i = 0; i < shSize( 4 ); i++ )
	{
		shRadiance[i].Zero();
	}

	// build SH by iterating over all cubemap pixels

	//puncho start - concurrency TB1c: the bake's table holds, for each valid ( side, x, y ) of the loop below and in
	// its order, what that loop computes before it reads radiance; left per sample are the radiance read, through
	// the half table (TB1a), and today's accumulation
	if( parms->shTable != NULL )
	{
		const float* halfToFloat = parms->halfToFloat;

		for( int i = 0; i < parms->shTableNum; i++ )
		{
			const lightGridShSample_t& sample = parms->shTable[i];
			const halfFloat_t* texel = &buffers[ sample.face ][ sample.texel ];

			idVec3 radiance;
			if( halfToFloat != NULL )
			{
				radiance[0] = halfToFloat[ texel[0] ];
				radiance[1] = halfToFloat[ texel[1] ];
				radiance[2] = halfToFloat[ texel[2] ];
			}
			else
			{
				radiance[0] = F16toF32( texel[0] );
				radiance[1] = F16toF32( texel[1] );
				radiance[2] = F16toF32( texel[2] );
			}

			shAddWeighted( shRadiance, sample.sh, radiance * sample.texelArea );
		}
	}
	else	// bakeLightGrids -exactSh: today's loop, the one the table is built from
	//puncho end
	for( int side = 0; side < 6; side++ )
	{
		for( int x = 0; x < sourceImageSize.x; x++ )
		{
			for( int y = 0; y < sourceImageSize.y; y++ )
			{
				// convert UV coord to 3D direction
				idVec3 dir = MapXYSToDirection( x, y, side, sourceImageSize.x, sourceImageSize.y );

				float u, v;
				idVec3 radiance;
				R_SampleCubeMapHDR16F( dir, faceSize, buffers, &radiance[0], u, v );	// TRACK J ( WP-J33 ): faceSize

				//radiance = dir * 0.5 + idVec3( 0.5f, 0.5f, 0.5f );

				// convert from [0 .. size-1] to [-1.0 + invSize .. 1.0 - invSize]
				const float uu = 2.0f * ( u * invDstSize ) - 1.0f;
				const float vv = 2.0f * ( v * invDstSize ) - 1.0f;

				float texelArea = CubemapTexelSolidAngle( uu, vv, invDstSize );

				const SphericalHarmonicsT<float, 4>& sh = shEvaluate<4>( dir );

				bool shValid = true;
				for( int i = 0; i < shSize( 4 ); i++ )
				{
					if( IsNAN( sh[i] ) )
					{
						shValid = false;
						break;
					}
				}

				if( shValid )
				{
					shAddWeighted( shRadiance, sh, radiance * texelArea );
				}
			}
		}
	}

	// ---- TRACK J ( WP-J33 ) ----
	// the bounce-0 store with -harmonics: the 25 RGB coefficients, linear in the face radiance as the tile's sum is
	compile_time_assert( 25 * 3 <= LIGHTGRID_BOUNCE0_FLOATS );	// shSize( 4 ) = 25 RGB coefficients
	if( parms->bounce0 != NULL && parms->bounce0Mode != LIGHTGRID_BOUNCE0_NONE )
	{
		assert( parms->bounce0Mode == LIGHTGRID_BOUNCE0_STORE || parms->bounce0Mode == LIGHTGRID_BOUNCE0_ADD );
		for( int i = 0; i < shSize( 4 ); i++ )
		{
			float* stored = parms->bounce0 + i * 3;
			if( parms->bounce0Mode == LIGHTGRID_BOUNCE0_STORE )
			{
				stored[0] = shRadiance[i].x;
				stored[1] = shRadiance[i].y;
				stored[2] = shRadiance[i].z;
			}
			else
			{
				shRadiance[i].x += stored[0];
				shRadiance[i].y += stored[1];
				shRadiance[i].z += stored[2];
			}
		}
	}
	// ---- END TRACK J ----

#if STORE_LIGHTGRID_SHDATA
	for( int i = 0; i < shSize( 4 ); i++ )
	{
		parms->shRadiance[i] = shRadiance[i];
	}
#endif

	// reset image to black
	for( int x = 0; x < parms->outWidth; x++ )
	{
		for( int y = 0; y < parms->outHeight; y++ )
		{
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 0] = F32toF16( 0 );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 1] = F32toF16( 0 );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 2] = F32toF16( 0 );
		}
	}

	// ---- TRACK J ( WP-J7 ) ----
	// D5 ( r_lightGridDirGain, the last bounce only ): shRadiance with only its L1 band left, which is what the
	// one-sided darkening evaluates; every other coefficient is zero, zeroed the way shRadiance was above
	const float dirGain = parms->dirGain;
	const bool applyDirGain = ( dirGain > 1.0f );
	SphericalHarmonicsT<idVec3, 4> shL1Radiance;
	for( int i = 0; i < shSize( 4 ); i++ )
	{
		shL1Radiance[i].Zero();
	}
	shL1Radiance[1] = shRadiance[1];
	shL1Radiance[2] = shRadiance[2];
	shL1Radiance[3] = shRadiance[3];
	// ---- END TRACK J ----

	for( int x = 0; x < parms->outWidth; x++ )
	{
		for( int y = 0; y < parms->outHeight; y++ )
		{
			idVec2 octCoord = NormalizedOctCoord( x, y, parms->outWidth );

			// convert UV coord to 3D direction
			idVec3 dir;

			dir.FromOctahedral( octCoord );

			idVec3 outColor( 0, 0, 0 );

			// generate ambient colors by evaluating the L4 Spherical Harmonics
			SphericalHarmonicsT<float, 4> shDirection = shEvaluate<4>( dir );

			idVec3 sampleIrradianceSh = shEvaluateDiffuse<idVec3, 4>( shRadiance, dir ) / idMath::PI;

			// ---- TRACK J ( WP-J7 ) ----
			// D5: the same evaluation with only the L1 band kept, added where it is dark, before the clamp at 0
			if( applyDirGain )
			{
				const idVec3 e1 = shEvaluateDiffuse<idVec3, 4>( shL1Radiance, dir ) / idMath::PI;

				if( e1.x < 0.0f )
				{
					sampleIrradianceSh.x += ( dirGain - 1.0f ) * e1.x;
				}
				if( e1.y < 0.0f )
				{
					sampleIrradianceSh.y += ( dirGain - 1.0f ) * e1.y;
				}
				if( e1.z < 0.0f )
				{
					sampleIrradianceSh.z += ( dirGain - 1.0f ) * e1.z;
				}
			}
			// ---- END TRACK J ----

			// ---- TRACK J ( WP-J7 ) ----
			// the valid floor: no texel of the tile is a bare zero ( the reader's validity rule )
			outColor[0] = Max( LIGHTGRID_VALID_FLOOR, sampleIrradianceSh.x );
			outColor[1] = Max( LIGHTGRID_VALID_FLOOR, sampleIrradianceSh.y );
			outColor[2] = Max( LIGHTGRID_VALID_FLOOR, sampleIrradianceSh.z );
			// ---- END TRACK J ----

			//outColor = dir * 0.5 + idVec3( 0.5f, 0.5f, 0.5f );

			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 0] = F32toF16( outColor[0] );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 1] = F32toF16( outColor[1] );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 2] = F32toF16( outColor[2] );
		}
	}

	int	end = Sys_Milliseconds();

	parms->time = end - start;
}

REGISTER_PARALLEL_JOB( CalculateLightGridPointJob, "CalculateLightGridPointJob" );



/*
==================
R_PrepareLightGridJob, R_LightGridStreamSubmit, R_LightGridStreamRetire

//puncho - concurrency TB2: streaming. The capture fills a batch of LIGHTGRID_STREAM_BATCH probes, submits it on one
of two job lists and goes on capturing into the other while its jobs run; before a list takes a new batch, the bake
waits for it and frees that batch's six faces, so at most two batches of faces live at once. Everything else a job
made ( its outBuffer, the parms ) stays in tr.lightGridJobs until today's assembly after the area, which is unchanged,
so the atlas is filled in today's order from the same buffers. The faces are owned and freed by the bake's thread.
==================
*/

void R_PrepareLightGridJob( calcLightGridPointParms_t* jobParms, const bakeContext_t* bake )
{
	jobParms->outWidth = LIGHTGRID_IRRADIANCE_SIZE;
	jobParms->outHeight = LIGHTGRID_IRRADIANCE_SIZE;
	jobParms->outBuffer = ( halfFloat_t* )R_StaticAlloc( idMath::Ceil( LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE * 3 * sizeof( halfFloat_t ) * 1.5f ), TAG_IMAGE );

	//puncho - concurrency TB1: the bake's tables, NULL where a switch asks for today's code
	jobParms->halfToFloat = bake->halfToFloat;
	jobParms->shTable = bake->shTable;
	jobParms->shTableNum = bake->shTableNum;
	// ---- TRACK J ( WP-J7 ) ----
	jobParms->cosineTable = bake->cosineTable;
	jobParms->dirGain = bake->activeDirGain;
	jobParms->useHarmonics = bake->useHarmonics;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J33 ): the store pointer and mode are the ray bake's to set; a capture job keeps them NULL / NONE ----
	jobParms->faceSize = ( bake->lightGridFaceSize > 0 ) ? bake->lightGridFaceSize : ENVPROBE_CAPTURE_SIZE;
	// ---- END TRACK J ----
}

// waits for the batch on this list and frees its faces; the jobs read nothing else the bake's thread frees
void R_LightGridStreamRetire( lightGridStream_t& stream, int list )
{
	if( stream.first[list] < 0 )
	{
		return;
	}

	stream.lists[list]->Wait();

	for( int j = stream.first[list]; j < stream.last[list]; j++ )
	{
		calcLightGridPointParms_t* job = tr.lightGridJobs[ j ];
		for( int i = 0; i < 6; i++ )
		{
			if( job->radiance[i] )
			{
				Mem_Free( job->radiance[i] );
				job->radiance[i] = NULL;
			}
		}
	}

	stream.first[list] = -1;
}

// submits the probes captured since the last batch, then retires the other list's batch before the capture refills it
void R_LightGridStreamSubmit( lightGridStream_t& stream, const bakeContext_t* bake, int numThreads )
{
	const int last = tr.lightGridJobs.Num();
	if( last == stream.batchFirst )
	{
		return;
	}

	idParallelJobList* jobList = stream.lists[stream.current];
	for( int j = stream.batchFirst; j < last; j++ )
	{
		R_PrepareLightGridJob( tr.lightGridJobs[ j ], bake );
		jobList->AddJob( ( jobRun_t )CalculateLightGridPointJob, tr.lightGridJobs[ j ] );
	}
	jobList->Submit( NULL, numThreads );

	stream.first[stream.current] = stream.batchFirst;
	stream.last[stream.current] = last;
	stream.batchFirst = last;

	stream.current ^= 1;
	R_LightGridStreamRetire( stream, stream.current );
}

/*
==================
R_FreeLightGridJobs

//puncho - concurrency RA2-01: R_BakeEnd's release of every light-grid job a bake left in tr.lightGridJobs, after the
job lists are quiet: its faces, its outBuffer, its parms. The parms are zeroed when made, so a probe an error stopped
part way frees only what it has; entries the assembly already deleted are NULL. Empty after a bake that ended normally.
==================
*/
void R_FreeLightGridJobs()
{
	for( int j = 0; j < tr.lightGridJobs.Num(); j++ )
	{
		calcLightGridPointParms_t* job = tr.lightGridJobs[ j ];
		if( job == NULL )
		{
			continue;
		}

		for( int i = 0; i < 6; i++ )
		{
			if( job->radiance[i] )
			{
				Mem_Free( job->radiance[i] );
			}
		}

		if( job->outBuffer )
		{
			Mem_Free( job->outBuffer );
		}

		delete job;
	}

	tr.lightGridJobs.Clear();
}

/*
==================
R_LightGridRayTexelCheck, R_LightGridRayArea, R_LightGridRayProbes, R_LightGridRayInfo, R_LightGridRayCompare

The ray source in the bake ( bakeLightGrids rays; RenderWorld_lightgrid_rays.cpp traces ). A ray face texel's
direction is MapXYSToDirection's at the texel's centre; R_LightGridRayTexelCheck counts the texels whose direction
the job's cube lookup ( R_CubeMapTexelHDR16F ) would place anywhere else ( 0, or the faces would not line up ).
==================
*/
int R_LightGridRayTexelCheck( const int faceSize )
{
	int bad = 0;
	for( int side = 0; side < 6; side++ )
	{
		for( int y = 0; y < faceSize; y++ )
		{
			for( int x = 0; x < faceSize; x++ )
			{
				int axis, tx, ty;
				R_CubeMapTexelHDR16F( MapXYSToDirection( x, y, side, faceSize, faceSize ), faceSize, axis, tx, ty );
				if( axis != side || tx != x || ty != y )
				{
					bad++;
				}
			}
		}
	}
	return bad;
}


void R_LightGridRayCensusAdd( rayCensus_t& c, int back )
{
	const float share = back / ( float )RAYBAKE_CENSUS_RAYS;
	c.probes++;
	c.bins[( back == 0 ) ? 0 : ( share <= 0.05f ) ? 1 : ( share <= 0.25f ) ? 2 : ( share <= 0.5f ) ? 3 : 4]++;
	if( share > RAYBAKE_BACK_FACE_SHARE )
	{
		c.over++;
	}
}

void R_LightGridRayCensusPrint( const char* label, const rayCensus_t& c, bool rayValid )
{
	common->Printf( "rays: census %s: %i probes; rays on back faces ( rayFace32 raySub1, no culling ): none %i, up to 5 %% %i, up to 25 %% %i, up to 50 %% %i, more %i; over a quarter %i%s; %.1f s\n",
					label, c.probes, c.bins[0], c.bins[1], c.bins[2], c.bins[3], c.bins[4], c.over, rayValid ? va( ", marked invalid %i ( rayValid )", c.marked ) : " ( none marked: rayValid not given )", c.ms * 0.001 );
}

// part F: a test-only switch ( never archived, 0 = off ): the abort's proof in a later bounce
idCVar r_bakeRayTestFail( "r_bakeRayTestFail", "0", CVAR_RENDERER | CVAR_INTEGER, "test only ( WP-J33 ): a ray bake's trace fails on this bounce ( 1 = the first ) at its second batch, to prove the abort releases everything; 0 = off" );


// an area's probes by rays, in the capture's order and through its stream: jobs made, faces traced in batches of
// LIGHTGRID_STREAM_BATCH, each full batch submitted as the capture submits it. Part D: on bounce 0 the census first ( and
// rayValid's marks ); each job's place in the bounce-0 store, stored on bounce 0 and added on the later bounces
void R_LightGridRayArea( portalArea_t* area, const int gridStep[3], lightGridStream_t& stream, bakeContext_t* bake, bool streamJobs,
								int numThreads, const rayBakeTraceParms_t& parms, CommandlineProgressBar& progressBar, rayBakeTimes_t& times, uint64& stageTime,
								const rayAreaBounce_t& ab )
{
	idVec3 origins[LIGHTGRID_STREAM_BATCH];
	calcLightGridPointParms_t* pending[LIGHTGRID_STREAM_BATCH];
	int numPending = 0;

	// the census on bounce 0: every valid probe of the area, before its jobs are made ( not in a light set's pass, WP-J29:
	// the base pass took it and its marks hold )
	if( ab.bounce == 0 && ab.probeMask == NULL )
	{
		const uint64 censusStart = Sys_Microseconds();
		idList<idVec3, TAG_RENDER> probeOrigins;
		idList<int, TAG_RENDER> probeIndexes;
		for( int i = 0; i < area->lightGrid.lightGridBounds[0]; i++ )
		{
			for( int j = 0; j < area->lightGrid.lightGridBounds[1]; j++ )
			{
				for( int k = 0; k < area->lightGrid.lightGridBounds[2]; k++ )
				{
					const int index = i * gridStep[0] + j * gridStep[1] + k * gridStep[2];
					if( area->lightGrid.lightGridPoints[index].valid )
					{
						probeOrigins.Append( area->lightGrid.lightGridPoints[index].origin );
						probeIndexes.Append( index );
					}
				}
			}
		}
		idList<int, TAG_RENDER> back, hits;
		back.SetNum( probeOrigins.Num() );
		hits.SetNum( probeOrigins.Num() );
		if( probeOrigins.Num() > 0 && !R_RayBakeCensus( probeOrigins.Ptr(), probeOrigins.Num(), back.Ptr(), hits.Ptr(), NULL, NULL ) )
		{
			common->Error( "bakeLightGrids rays: the census failed" );
		}
		int over = 0;
		for( int p = 0; p < probeOrigins.Num(); p++ )
		{
			R_LightGridRayCensusAdd( *ab.census, back[p] );
			if( back[p] / ( float )RAYBAKE_CENSUS_RAYS <= RAYBAKE_BACK_FACE_SHARE )
			{
				continue;
			}
			if( over++ < 16 )
			{
				const idVec3& o = probeOrigins[p];
				common->Printf( "rays: census area %i: probe %i at ( %.1f %.1f %.1f ): %.1f %% of its rays on back faces, %.1f %% hit%s\n", ab.areaNum, probeIndexes[p], o.x, o.y, o.z,
								100.0f * back[p] / RAYBAKE_CENSUS_RAYS, 100.0f * hits[p] / RAYBAKE_CENSUS_RAYS, ab.rayValid ? ": marked invalid" : "" );
			}
			if( ab.rayValid )
			{
				area->lightGrid.lightGridPoints[probeIndexes[p]].valid = 0;
				ab.invalid->Append( probeIndexes[p] );
				ab.census->marked++;
			}
		}
		if( over > 16 )
		{
			common->Printf( "rays: census area %i: %i more probes over a quarter\n", ab.areaNum, over - 16 );
		}
		ab.census->ms += ( Sys_Microseconds() - censusStart ) * 0.001;
		stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );
		if( ab.rayValid && over > 0 )
		{
			progressBar.IncrementBatch( over, false );
			stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );
		}
	}
	int order = 0;		// the probe's place in the area, the same ( i, j, k ) order every bounce

	auto flush = [&]()
	{
		{
			halfFloat_t* faces[LIGHTGRID_STREAM_BATCH * 6];
			memset( faces, 0, sizeof( faces ) );
			bool ok = R_RayBakeTrace( origins, numPending, parms, faces, &bake->nonFinitePixels, &times );
			// part F: the abort's test hook ( r_bakeRayTestFail N ): bounce N's second batch fails after its trace, as a real failure
			// would, with the bounce's objects made and the bounce-0 store full
			if( ok && ab.testBatches != NULL && r_bakeRayTestFail.GetInteger() == ab.bounce + 1 )
			{
				if( ++( *ab.testBatches ) == 2 )
				{
					common->Printf( "rays: r_bakeRayTestFail %i: bounce %i's batch %i fails here ( a test )\n", r_bakeRayTestFail.GetInteger(), ab.bounce + 1, *ab.testBatches );
					ok = false;
				}
			}
			// every face made goes to its job at once, so R_FreeLightGridJobs frees it whatever follows
			for( int p = 0; p < numPending; p++ )
			{
				for( int side = 0; side < 6; side++ )
				{
					pending[p]->radiance[side] = ( byte* )faces[p * 6 + side];
				}
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );
			if( !ok )
			{
				common->Error( "bakeLightGrids rays: the trace failed" );
			}
			// review stage 1 ( Carbon C9 ): batch the bar's console stars into one Printf per GPU batch (avoiding per-star
			// Win32 SendMessage / logfile Flush stalls) and swap the screen at most once per 500 ms using a post-swap timestamp
			progressBar.IncrementBatch( numPending, false );
			const int rayProgressNowMs = Sys_Milliseconds();
			if( ab.progressLastMs != NULL && ( rayProgressNowMs - *ab.progressLastMs ) >= 500 )
			{
				common->UpdateScreen( false );
				tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
				*ab.progressLastMs = Sys_Milliseconds();
			}
			numPending = 0;
			stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );

			if( streamJobs && tr.lightGridJobs.Num() - stream.batchFirst >= LIGHTGRID_STREAM_BATCH )
			{
				R_LightGridStreamSubmit( stream, bake, numThreads );
				stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );
			}
		}
	};

	for( int i = 0; i < area->lightGrid.lightGridBounds[0]; i++ )
	{
		for( int j = 0; j < area->lightGrid.lightGridBounds[1]; j++ )
		{
			for( int k = 0; k < area->lightGrid.lightGridBounds[2]; k++ )
			{
				lightGridPoint_t* gridPoint = &area->lightGrid.lightGridPoints[ i * gridStep[0] + j * gridStep[1] + k * gridStep[2] ];
				if( !gridPoint->valid )
				{
					continue;
				}
				// TRACK J ( WP-J29 ): a light set's pass traces the points in the set's reach alone
				if( ab.probeMask != NULL && !ab.probeMask[ i * gridStep[0] + j * gridStep[1] + k * gridStep[2] ] )
				{
					continue;
				}

				// zeroed and listed before its faces exist, as the capture's ( RA2-01 )
				calcLightGridPointParms_t* jobParms = new calcLightGridPointParms_t;
				memset( jobParms, 0, sizeof( *jobParms ) );
				tr.lightGridJobs.Append( jobParms );
				jobParms->gridCoord[0] = i;
				jobParms->gridCoord[1] = j;
				jobParms->gridCoord[2] = k;
				// part D: the job's place in the bounce-0 store ( R_PrepareLightGridJob leaves it as set here )
				if( ab.store != NULL )
				{
					if( ab.bounce == 0 && order == 0 )
					{
						*ab.areaFirst = *ab.storeNext;
					}
					// the place is checked before any job can read it ( Neon D8 )
					if( *ab.areaFirst < 0 || *ab.areaFirst + order >= ab.storeCapacity || ( ab.bounce > 0 && order >= *ab.areaCount ) )
					{
						common->Error( "bakeLightGrids rays: area %i's probe %i has no place in the bounce-0 store", ab.areaNum, order );
					}
					const int64 slot = ( int64 )*ab.areaFirst + order;
					jobParms->bounce0 = ab.store + slot * LIGHTGRID_BOUNCE0_FLOATS;
					jobParms->bounce0Mode = ( ab.bounce == 0 ) ? LIGHTGRID_BOUNCE0_STORE : LIGHTGRID_BOUNCE0_ADD;
				}
				order++;
				origins[numPending] = gridPoint->origin;
				pending[numPending++] = jobParms;
				if( numPending == LIGHTGRID_STREAM_BATCH )
				{
					flush();
				}
			}
		}
	}
	if( numPending > 0 )
	{
		flush();
	}

	// part D: the store's places hold only if every bounce makes the same probes in the same order
	if( ab.store != NULL )
	{
		if( ab.bounce == 0 )
		{
			*ab.areaCount = order;
			*ab.storeNext += order;
		}
		else if( order != *ab.areaCount )
		{
			common->Error( "bakeLightGrids rays: area %i has %i probes on bounce %i and %i on bounce 1", ab.areaNum, order, ab.bounce + 1, *ab.areaCount );
		}
	}
}

// every valid probe of the world's areas as the last SetupLightGrid placed them, in the bake's order
static void R_LightGridRayProbes( idList<idVec3, TAG_RENDER>& origins )
{
	for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
	{
		const LightGrid& grid = tr.primaryWorld->portalAreas[a].lightGrid;
		if( grid.lightGridPoints.Num() == 0 )
		{
			continue;
		}
		const int step1 = grid.lightGridBounds[0];
		const int step2 = grid.lightGridBounds[0] * grid.lightGridBounds[1];
		for( int i = 0; i < grid.lightGridBounds[0]; i++ )
		{
			for( int j = 0; j < grid.lightGridBounds[1]; j++ )
			{
				for( int k = 0; k < grid.lightGridBounds[2]; k++ )
				{
					const lightGridPoint_t& pt = grid.lightGridPoints[i + j * step1 + k * step2];
					if( pt.valid )
					{
						origins.Append( pt.origin );
					}
				}
			}
		}
	}
}

static void R_LightGridRayFreeFaces( halfFloat_t** faces, int num )
{
	for( int i = 0; i < num; i++ )
	{
		if( faces[i] != NULL )
		{
			Mem_Free( faces[i] );
			faces[i] = NULL;
		}
	}
}

// rayInfo: the trial of design 2.11 at the bake's face size and sub-rays ( 1,000 probes spread over the map ), a later
// bounce's shape ( raySub1, no shadow rays ), the front faces' share with culling off ( Doom's winding against the
// instances' ), and the map's time from them. Writes nothing
void R_LightGridRayInfo( const int faceSize, const int sub, const int bounces )
{
	idList<idVec3, TAG_RENDER> all;
	R_LightGridRayProbes( all );
	if( all.Num() == 0 )
	{
		common->Printf( "rays: rayInfo: no valid probe\n" );
		return;
	}
	const int count = Min( 1000, all.Num() );
	idList<idVec3, TAG_RENDER> trial;
	trial.SetNum( count );
	for( int p = 0; p < count; p++ )
	{
		trial[p] = all[( int )( ( ( int64 )p * all.Num() ) / count )];
	}

	const int chunk = LIGHTGRID_STREAM_BATCH;
	halfFloat_t* faces[LIGHTGRID_STREAM_BATCH * 6];
	int nonFinite = 0;
	rayBakeTraceParms_t parms;
	memset( &parms, 0, sizeof( parms ) );	// TRACK J ( WP-J33 ) part D: the new fields 0
	parms.cullBackFaces = true;
	parms.nearPlane = 0.0f;

	// the winding: no culling, every hit's facing counted ( 100 probes at face 32 )
	{
		rayBakeTimes_t t;
		memset( &t, 0, sizeof( t ) );
		parms.faceSize = 32;
		parms.sub = 1;
		parms.shade = RAYBAKE_SHADE_DISTANCE;
		parms.cullBackFaces = false;
		for( int first = 0; first < Min( 100, count ); first += chunk )
		{
			const int n = Min( chunk, Min( 100, count ) - first );
			memset( faces, 0, sizeof( faces ) );
			const bool ok = R_RayBakeTrace( trial.Ptr() + first, n, parms, faces, &nonFinite, &t );
			R_LightGridRayFreeFaces( faces, n * 6 );
			if( !ok )
			{
				return;
			}
		}
		R_RayBakePrintTimes( "rayInfo facing ( no culling )", t, 32, 1 );
		parms.cullBackFaces = true;
	}

	// part D, bite 10: the back-face census of every probe of the map ( gate 9's list )
	{
		rayCensus_t c;
		memset( &c, 0, sizeof( c ) );
		idList<int, TAG_RENDER> back, hits, left;
		back.SetNum( all.Num() );
		hits.SetNum( all.Num() );
		left.SetNum( all.Num() );
		const uint64 censusStart = Sys_Microseconds();
		if( !R_RayBakeCensus( all.Ptr(), all.Num(), back.Ptr(), hits.Ptr(), left.Ptr(), NULL ) )
		{
			return;
		}
		c.ms = ( Sys_Microseconds() - censusStart ) * 0.001;
		// the translucent surfaces the scene leaves out ( RB-2: decals, glass ): the share of each probe's rays that cross one
		// up to a unit beyond their hit ( a decal lies on its wall ), the most a probe's tile can move by them for a filter
		// that darkens fully; the probes by that share
		int leftBins[5] = { 0, 0, 0, 0, 0 };
		double leftSum = 0.0;
		int leftWorst = 0;
		for( int p = 0; p < all.Num(); p++ )
		{
			const float share = left[p] / ( float )RAYBAKE_CENSUS_RAYS;
			leftBins[( left[p] == 0 ) ? 0 : ( share <= 0.01f ) ? 1 : ( share <= 0.05f ) ? 2 : ( share <= 0.10f ) ? 3 : 4]++;
			leftSum += share;
			if( left[p] > left[leftWorst] )
			{
				leftWorst = p;
			}
		}
		common->Printf( "rays: census rayInfo: rays through left-out translucent surfaces ( decals, glass ): none %i probes, up to 1 %% %i, up to 5 %% %i, up to 10 %% %i, more %i; mean %.2f %%; most %.1f %% at ( %.1f %.1f %.1f )\n",
						leftBins[0], leftBins[1], leftBins[2], leftBins[3], leftBins[4], 100.0 * leftSum / Max( 1, all.Num() ),
						100.0f * left[leftWorst] / RAYBAKE_CENSUS_RAYS, all[leftWorst].x, all[leftWorst].y, all[leftWorst].z );
		for( int p = 0; p < all.Num(); p++ )
		{
			R_LightGridRayCensusAdd( c, back[p] );
			if( back[p] / ( float )RAYBAKE_CENSUS_RAYS > RAYBAKE_BACK_FACE_SHARE && c.over <= 16 )
			{
				common->Printf( "rays: census probe at ( %.1f %.1f %.1f ): %.1f %% of its rays on back faces, %.1f %% hit\n", all[p].x, all[p].y, all[p].z,
								100.0f * back[p] / RAYBAKE_CENSUS_RAYS, 100.0f * hits[p] / RAYBAKE_CENSUS_RAYS );
			}
		}
		R_LightGridRayCensusPrint( "rayInfo", c, false );
	}

	// part C: the real shade's trial first, then bite 6's stand-in on the same probes ( the cost the two shades differ by ),
	// then a later bounce's shape
	rayBakeTimes_t t0, t1, tStandin;
	memset( &t0, 0, sizeof( t0 ) );
	memset( &t1, 0, sizeof( t1 ) );
	memset( &tStandin, 0, sizeof( tStandin ) );
	for( int pass = 0; pass < 3; pass++ )
	{
		parms.faceSize = faceSize;
		parms.sub = ( pass < 2 ) ? sub : 1;
		parms.shade = ( pass == 0 ) ? RAYBAKE_SHADE_FULL : ( pass == 1 ) ? RAYBAKE_SHADE_STANDIN : RAYBAKE_SHADE_NOSHADOW;
		rayBakeTimes_t& t = ( pass == 0 ) ? t0 : ( pass == 1 ) ? tStandin : t1;
		for( int first = 0; first < count; first += chunk )
		{
			const int n = Min( chunk, count - first );
			memset( faces, 0, sizeof( faces ) );
			const bool ok = R_RayBakeTrace( trial.Ptr() + first, n, parms, faces, &nonFinite, &t );
			R_LightGridRayFreeFaces( faces, n * 6 );
			if( !ok )
			{
				return;
			}
		}
		R_RayBakePrintTimes( pass == 0 ? "rayInfo trial, bounce 0 ( the shade programs, shadow rays )" : ( pass == 1 ) ? "rayInfo trial, bounce 0 with bite 6's stand-in shade" :
							 "rayInfo trial, a later bounce ( raySub1, the stand-in without shadow rays, no grid read )", t, faceSize, parms.sub );
	}

	const double ms0 = t0.wallMs / Max( 1, t0.probes );
	const double ms1 = t1.wallMs / Max( 1, t1.probes );
	common->Printf( "rays: rayInfo: %i probes in the map: bounce 0 %.3f ms a probe ( wall ) = %.2f min; a later bounce %.3f ms a probe = %.2f min; %i bounces %.2f min ( GPU and read-back only: the projection jobs and the writes come on top ); non-finite texels %i\n",
					all.Num(), ms0, ms0 * all.Num() / 60000.0, ms1, ms1 * all.Num() / 60000.0, bounces,
					( ms0 + ( bounces - 1 ) * ms1 ) * all.Num() / 60000.0, nonFinite );
}

/*
rayCompare<n>: the first n valid probes of each area are captured at 256 with their depth and traced at rayFace256 raySub1
from the capture's near plane, twice: geometry ( bite 6: each texel's distance by the capture's depth, LinearizeProbeDepth
as the probe bake reads it, against the ray's ) and colour ( part C: the shade programs against the capture's picture ).
The colour lines are gate 2's ( plan row WP-J33, gates 2a and 2b ): per face the mean of each channel by both sources
( within 1 % of the capture's or 0.0005 ), the same outside a band of 2 texels round every edge either picture has
( a texel whose luminance differs from a neighbour's by more than a third of the larger: a shadow's border, or a texture's;
gate 2b's form ), and per probe the tile by both sources' faces through the bake's own job ( CalculateLightGridPointJob at
the bake's tables ): each texel within 2 % of the capture tile's mean or 0.0005. A face or tile that fails writes both
pictures as EXR under fs_savepath ( raycompare/<map>/ ). Writes nothing else: no atlas, no .lightgrid.
*/
float LinearizeProbeDepth( float hwDepth, float zNear, int face, int pixel, int size );

static float R_RayCompareLuma( const halfFloat_t* f, int p )
{
	return 0.2126f * F16toF32( f[p * 3 + 0] ) + 0.7152f * F16toF32( f[p * 3 + 1] ) + 0.0722f * F16toF32( f[p * 3 + 2] );
}

// texels within 2 of an edge of either picture ( see above )
static void R_RayCompareBand( const halfFloat_t* a, const halfFloat_t* b, int size, byte* band )
{
	idTempArray<byte> edge( size * size );
	memset( edge.Ptr(), 0, size * size );
	for( int pic = 0; pic < 2; pic++ )
	{
		const halfFloat_t* f = pic ? b : a;
		for( int y = 0; y < size; y++ )
		{
			for( int x = 0; x < size; x++ )
			{
				const float l = R_RayCompareLuma( f, y * size + x );
				const int nx[2] = { x + 1, x };
				const int ny[2] = { y, y + 1 };
				for( int k = 0; k < 2; k++ )
				{
					if( nx[k] >= size || ny[k] >= size )
					{
						continue;
					}
					const float m = R_RayCompareLuma( f, ny[k] * size + nx[k] );
					const float hi = Max( l, m );
					if( hi > 1e-4f && idMath::Fabs( l - m ) > hi * ( 1.0f / 3.0f ) )
					{
						edge[y * size + x] = 1;
						edge[ny[k] * size + nx[k]] = 1;
					}
				}
			}
		}
	}
	memset( band, 0, size * size );
	for( int y = 0; y < size; y++ )
	{
		for( int x = 0; x < size; x++ )
		{
			if( !edge[y * size + x] )
			{
				continue;
			}
			for( int dy = -2; dy <= 2; dy++ )
			{
				for( int dx = -2; dx <= 2; dx++ )
				{
					const int xx = x + dx;
					const int yy = y + dy;
					if( xx >= 0 && yy >= 0 && xx < size && yy < size )
					{
						band[yy * size + xx] = 1;
					}
				}
			}
		}
	}
}

static bool R_RayCompareWithin( double a, double c, double rel, double absFloor )
{
	return idMath::Fabs( ( float )( a - c ) ) <= Max( rel * idMath::Fabs( ( float )c ), absFloor );
}

struct rayCompareTotals_t
{
	int		faces;
	int		facesPass;
	int		facesBandPass;
	int		tiles;
	int		tilesPass;
	double	worstFace;			// the largest face-mean difference as a share of the allowed one
	double	worstBand;
	double	worstTile;
};

// part F: targets ( rayCompareAt<area>_<point>, repeatable ): only those probes, by their area and index in its grid; perArea
// is then not read
void R_LightGridRayCompare( const int perArea, const viewDef_t& primary, bakeContext_t* bake, const idList<idVec2i, TAG_RENDER>& targets )
{
	const int size = ENVPROBE_CAPTURE_SIZE;
	const float zNear = ( primary.renderView.cramZNear ) ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat();
	const float farDist = 65024.0f * 0.99f;	// LinearizeProbeDepth's PROBE_DEPTH_FAR: no geometry

	commonLocal.WaitGameThread();
	r_useScissor.SetBool( false );
	extern idCVar r_useParallelAddModels;
	extern idCVar r_useParallelAddShadows;
	extern idCVar r_useParallelAddLights;
	r_useParallelAddModels.SetBool( false );
	r_useParallelAddShadows.SetBool( false );
	r_useParallelAddLights.SetBool( false );
	tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	rayBakeTraceParms_t parms;
	memset( &parms, 0, sizeof( parms ) );	// TRACK J ( WP-J33 ) part D: the new fields 0
	parms.faceSize = size;
	parms.sub = 1;
	parms.cullBackFaces = true;
	parms.nearPlane = zNear;

	idStr mapName = tr.primaryWorld->mapName;
	mapName.StripPath();
	mapName.StripFileExtension();

	int64 totBoth = 0, totIn05 = 0, totIn2 = 0, totCaptureOnly = 0, totRayOnly = 0, totNone = 0, totTexels = 0;
	rayCompareTotals_t tot;
	memset( &tot, 0, sizeof( tot ) );
	int probes = 0;
	idList<byte, TAG_RENDER> targetsDone;		// part F: which rayCompareAt targets were compared
	targetsDone.SetNum( targets.Num() );
	for( int t = 0; t < targets.Num(); t++ )
	{
		targetsDone[t] = 0;
	}
	float* dist = ( float* )Mem_Alloc( size * size * sizeof( float ), TAG_RENDER );
	byte* band = ( byte* )Mem_Alloc( size * size, TAG_RENDER );

	for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
	{
		const LightGrid& grid = tr.primaryWorld->portalAreas[a].lightGrid;
		if( grid.lightGridPoints.Num() == 0 )
		{
			continue;
		}
		const int step1 = grid.lightGridBounds[0];
		const int step2 = grid.lightGridBounds[0] * grid.lightGridBounds[1];
		int taken = 0;
		const int areaMax = ( targets.Num() > 0 ) ? grid.lightGridPoints.Num() : perArea;
		for( int i = 0; i < grid.lightGridBounds[0] && taken < areaMax; i++ )
		{
			for( int j = 0; j < grid.lightGridBounds[1] && taken < areaMax; j++ )
			{
				for( int k = 0; k < grid.lightGridBounds[2] && taken < areaMax; k++ )
				{
					const lightGridPoint_t& pt = grid.lightGridPoints[i + j * step1 + k * step2];
					if( !pt.valid )
					{
						continue;
					}
					if( targets.Num() > 0 )
					{
						const int target = targets.FindIndex( idVec2i( a, i + j * step1 + k * step2 ) );
						if( target < 0 )
						{
							continue;
						}
						targetsDone[target] = 1;
						common->Printf( "rays: rayCompare: area %i point %i is the probe at ( %.1f %.1f %.1f )\n", a, i + j * step1 + k * step2, pt.origin.x, pt.origin.y, pt.origin.z );
					}
					taken++;
					probes++;

					halfFloat_t* faces[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
					halfFloat_t* colors[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
					halfFloat_t* captures[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
					rayBakeTimes_t t;
					memset( &t, 0, sizeof( t ) );
					parms.shade = RAYBAKE_SHADE_DISTANCE;
					bool ok = R_RayBakeTrace( &pt.origin, 1, parms, faces, &bake->nonFinitePixels, &t );
					parms.shade = RAYBAKE_SHADE_FULL;
					ok = ok && R_RayBakeTrace( &pt.origin, 1, parms, colors, &bake->nonFinitePixels, &t );

					tr.takingEnvprobe = true;
					for( int side = 0; side < 6 && ok; side++ )
					{
						renderView_t ref = primary.renderView;
						ref.rdflags = RDF_IRRADIANCE | RDF_NOAMBIENT;
						ref.fov_x = ref.fov_y = 90;
						ref.vieworg = pt.origin;
						ref.viewaxis = tr.cubeAxis[ side ];
						tr.primaryWorld->RenderScene( &ref );
						const emptyCommand_t* cmd = tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
						tr.RenderCommandBuffers( cmd );
						tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

						byte* color = NULL;
						byte* depth = NULL;
						const bool depthOK = R_ReadProbeColorAndDepthRGB16FInBake( deviceManager->GetDevice(), &backEnd.GetCommonPasses(),
											 globalImages->envprobeHDRImage->GetTextureHandle(), globalImages->envprobeDepthImage->GetTextureHandle(),
											 &color, &depth, size, size, bake );
						captures[side] = ( halfFloat_t* )color;
						if( !depthOK || depth == NULL || color == NULL )
						{
							common->Printf( "rays: rayCompare: area %i probe ( %.1f %.1f %.1f ) side %i: the capture did not read back\n", a, pt.origin.x, pt.origin.y, pt.origin.z, side );
							if( depth != NULL )
							{
								R_StaticFree( depth );
							}
							continue;
						}
						const halfFloat_t* dsrc = ( const halfFloat_t* )depth;
						for( int p = 0; p < size * size; p++ )
						{
							dist[p] = LinearizeProbeDepth( F16toF32( dsrc[p * 3 + 0] ), zNear, side, p, size );
						}
						R_StaticFree( depth );

						// geometry ( bite 6 )
						int both = 0, in05 = 0, in2 = 0, captureOnly = 0, rayOnly = 0, none = 0;
						double sumRel = 0.0;
						const halfFloat_t* rf = faces[side];
						for( int p = 0; p < size * size; p++ )
						{
							const bool rayHit = F16toF32( rf[p * 3 + 2] ) > 0.5f;
							const float rayDist = F16toF32( rf[p * 3 + 0] ) * 16.0f;		// raybake.inc.hlsl RB_DISTANCE_SCALE
							const bool capHit = dist[p] < farDist;
							if( rayHit && capHit )
							{
								both++;
								const float rel = idMath::Fabs( rayDist - dist[p] ) / Max( dist[p], 1e-3f );
								sumRel += rel;
								in05 += ( rel <= 0.005f ) ? 1 : 0;
								in2 += ( rel <= 0.02f ) ? 1 : 0;
							}
							else if( capHit )
							{
								captureOnly++;
							}
							else if( rayHit )
							{
								rayOnly++;
							}
							else
							{
								none++;
							}
						}
						totBoth += both;
						totIn05 += in05;
						totIn2 += in2;
						totCaptureOnly += captureOnly;
						totRayOnly += rayOnly;
						totNone += none;
						totTexels += size * size;

						// colour ( part C ): the face means, all texels and outside the edges' band
						const halfFloat_t* cf = captures[side];
						const halfFloat_t* yf = colors[side];
						R_RayCompareBand( cf, yf, size, band );
						double capSum[3] = { 0, 0, 0 }, raySum[3] = { 0, 0, 0 }, capBand[3] = { 0, 0, 0 }, rayBand[3] = { 0, 0, 0 };
						int outside = 0;
						for( int p = 0; p < size * size; p++ )
						{
							for( int c = 0; c < 3; c++ )
							{
								const double cv = F16toF32( cf[p * 3 + c] );
								const double rv = F16toF32( yf[p * 3 + c] );
								capSum[c] += cv;
								raySum[c] += rv;
								if( !band[p] )
								{
									capBand[c] += cv;
									rayBand[c] += rv;
								}
							}
							outside += band[p] ? 0 : 1;
						}
						bool facePass = true;
						bool bandPass = ( outside > 0 );		// review stage 1 ( Q6-F4 ): a face whose every texel lies in the band compared nothing, so it does not pass
						double faceRatio = 0.0, bandRatio = 0.0;
						for( int c = 0; c < 3; c++ )
						{
							const double cm = capSum[c] / ( size * size );
							const double rm = raySum[c] / ( size * size );
							facePass = facePass && R_RayCompareWithin( rm, cm, 0.01, 0.0005 );
							faceRatio = Max( faceRatio, idMath::Fabs( ( float )( rm - cm ) ) / Max( 0.01 * idMath::Fabs( ( float )cm ), 0.0005 ) );
							if( outside > 0 )
							{
								const double cb = capBand[c] / outside;
								const double rbm = rayBand[c] / outside;
								bandPass = bandPass && R_RayCompareWithin( rbm, cb, 0.01, 0.0005 );
								bandRatio = Max( bandRatio, idMath::Fabs( ( float )( rbm - cb ) ) / Max( 0.01 * idMath::Fabs( ( float )cb ), 0.0005 ) );
							}
						}
						tot.faces++;
						tot.facesPass += facePass ? 1 : 0;
						tot.facesBandPass += bandPass ? 1 : 0;
						tot.worstFace = Max( tot.worstFace, faceRatio );
						tot.worstBand = Max( tot.worstBand, bandRatio );
						common->Printf( "rays: rayCompare: area %i probe ( %.1f %.1f %.1f ) side %i: depth both %i ( 0.5 %% %.2f %%, 2 %% %.2f %% ), capture only %i, rays only %i; "
										"colour mean capture ( %.5f %.5f %.5f ) rays ( %.5f %.5f %.5f ) %s ( %.2f of the bound ); outside the band ( %i texels ) %s ( %.2f )\n",
										a, pt.origin.x, pt.origin.y, pt.origin.z, side, both, both ? 100.0 * in05 / both : 0.0, both ? 100.0 * in2 / both : 0.0, captureOnly, rayOnly,
										capSum[0] / ( size * size ), capSum[1] / ( size * size ), capSum[2] / ( size * size ),
										raySum[0] / ( size * size ), raySum[1] / ( size * size ), raySum[2] / ( size * size ),
										facePass ? "PASS" : "FAIL", faceRatio, outside, bandPass ? "PASS" : "FAIL", bandRatio );
						if( !facePass || !bandPass )
						{
							R_WriteEXR( va( "raycompare/%s/a%i_x%i_y%i_z%i_s%i_capture.exr", mapName.c_str(), a, ( int )pt.origin.x, ( int )pt.origin.y, ( int )pt.origin.z, side ), cf, 3, size, size );
							R_WriteEXR( va( "raycompare/%s/a%i_x%i_y%i_z%i_s%i_rays.exr", mapName.c_str(), a, ( int )pt.origin.x, ( int )pt.origin.y, ( int )pt.origin.z, side ), yf, 3, size, size );
						}
					}
					tr.takingEnvprobe = false;

					// the tile by both sources' faces, through the bake's job at its tables
					bool haveAll = ok;
					for( int side = 0; side < 6; side++ )
					{
						haveAll = haveAll && captures[side] != NULL && colors[side] != NULL;
					}
					if( haveAll )
					{
						calcLightGridPointParms_t jobs[2];
						for( int src = 0; src < 2; src++ )
						{
							memset( &jobs[src], 0, sizeof( jobs[src] ) );
							R_PrepareLightGridJob( &jobs[src], bake );
							for( int side = 0; side < 6; side++ )
							{
								jobs[src].radiance[side] = ( byte* )( src ? colors[side] : captures[side] );
							}
							CalculateLightGridPointJob( &jobs[src] );
						}
						const int tw = jobs[0].outWidth;
						const int th = jobs[0].outHeight;
						double capMean[3] = { 0, 0, 0 };
						for( int p = 0; p < tw * th; p++ )
						{
							for( int c = 0; c < 3; c++ )
							{
								capMean[c] += F16toF32( jobs[0].outBuffer[p * 3 + c] ) / ( tw * th );
							}
						}
						int bad = 0;
						double worst = 0.0;
						for( int p = 0; p < tw * th; p++ )
						{
							for( int c = 0; c < 3; c++ )
							{
								const double cv = F16toF32( jobs[0].outBuffer[p * 3 + c] );
								const double rv = F16toF32( jobs[1].outBuffer[p * 3 + c] );
								const double bound = Max( 0.02 * idMath::Fabs( ( float )capMean[c] ), 0.0005 );
								worst = Max( worst, idMath::Fabs( ( float )( rv - cv ) ) / bound );
								bad += ( idMath::Fabs( ( float )( rv - cv ) ) <= bound ) ? 0 : 1;
							}
						}
						tot.tiles++;
						tot.tilesPass += ( bad == 0 ) ? 1 : 0;
						tot.worstTile = Max( tot.worstTile, worst );
						common->Printf( "rays: rayCompare: area %i probe ( %.1f %.1f %.1f ) tile: capture mean ( %.5f %.5f %.5f ), texels off by more than 2 %% of it or 0.0005: %i of %i ( worst %.2f of the bound ) %s\n",
										a, pt.origin.x, pt.origin.y, pt.origin.z, capMean[0], capMean[1], capMean[2], bad, tw * th * 3, worst, bad == 0 ? "PASS" : "FAIL" );
						for( int src = 0; src < 2; src++ )
						{
							R_StaticFree( jobs[src].outBuffer );
						}
					}

					for( int side = 0; side < 6; side++ )
					{
						if( captures[side] != NULL )
						{
							Mem_Free( captures[side] );
						}
					}
					R_LightGridRayFreeFaces( faces, 6 );
					R_LightGridRayFreeFaces( colors, 6 );
					if( !ok )
					{
						Mem_Free( dist );
						Mem_Free( band );
						R_BakeRestoreCaptureSwitches( bake );
						common->Printf( "rays: rayCompare: the trace failed\n" );
						return;
					}
				}
			}
		}
	}
	Mem_Free( dist );
	Mem_Free( band );
	R_BakeRestoreCaptureSwitches( bake );
	for( int t = 0; t < targets.Num(); t++ )
	{
		if( !targetsDone[t] )
		{
			common->Printf( "rays: rayCompare: area %i point %i not compared: no such area, point or valid probe\n", targets[t].x, targets[t].y );	// Neon F5
		}
	}

	common->Printf( "rays: rayCompare: %i probes, %lld texels: both hit %lld ( within 0.5 %% of the capture's distance %.3f %%, within 2 %% %.3f %% ), capture only %lld ( %.3f %% ), rays only %lld ( %.3f %% ), neither %lld\n",
					probes, ( long long )totTexels, ( long long )totBoth, totBoth ? 100.0 * totIn05 / totBoth : 0.0, totBoth ? 100.0 * totIn2 / totBoth : 0.0,
					( long long )totCaptureOnly, totTexels ? 100.0 * totCaptureOnly / totTexels : 0.0, ( long long )totRayOnly, totTexels ? 100.0 * totRayOnly / totTexels : 0.0, ( long long )totNone );
	common->Printf( "rays: rayCompare colour: faces %i, within the bound %i ( worst %.2f of it ), outside the edges' band %i ( worst %.2f ); tiles %i, within %i ( worst %.2f )\n",
					tot.faces, tot.facesPass, tot.worstFace, tot.facesBandPass, tot.worstBand, tot.tiles, tot.tilesPass, tot.worstTile );
}
// ---- END TRACK J ----
