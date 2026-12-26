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

===========================================================================
*/
#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "MediaLayers.h"
#include "MediaLayersCases.h"
#include <ShaderMake/ShaderBlob.h>
#include <sys/DeviceManager.h>

extern DeviceManager* deviceManager;

/*
===============================================================================

	The layer core's CPU twin ( track M, WP-M1a ), in double.

	Every function below is the reference model's function of the same name ( layers_model.py: noise2, shape_pair,
	plan_inset, layer_pair, bounds_of, clip_segment, ray_sphere, plan_clip, step_plan, shape_region, roots01,
	sqrt_line_roots, int_sqrt, plan_knots, tau_march, tau_layer ), in the same order of operations, so that the
	model's table ( MediaLayersCases.h ) is met within 1e-9; media_layers.inc.hlsl is the same again in float. A change
	here is a change in all three, and the table is exported again.

===============================================================================
*/


static const double ML_PI				= 3.14159265358979323846;
static const int	ML_MAX_STEPS		= 64;		// the step rule's cap, whatever the caller asks
static const int	ML_MAX_KNOTS		= 24;		// a box's ten rim kinks; a lying capsule's two borders and five crossings a region
static const int	ML_MAX_CUTS			= 8;		// a piece's two ends and four roots; a step's two ends and two tear roots
// lane L S1 ( the S1 review's finding 4 ): the march's knots at a penumbra band's inner edge, as the GPU's ML_BAND_KNOTS: the self-shadow
// forms alone take them ( froxel_inject_shadow.cs.hlsl ). The twin follows the field and look kernels ( fogProbe, mediaLayersTest ), which
// do not: 0. 1 gives a twin of the self-shadow's march
#define ML_BAND_KNOTS		0

// the layer as the march evaluates it: the softness widened by the vertical footprint, each noise cut by the step rule
struct mediaLayerWork_t
{
	const mediaLayerCore_t*	core;
	double					softness;
	double					edgeCut;
	double					interiorCut;
};

// a plan region: inside it the shape's ceiling is h0 + ezp sqrt( 1 - |P|^2 ), P = ( ( x - cx ) ix, y iy ); the floor
// is its mirror. index tells the lying capsule's three regions apart ( 0 its -x end, 1 its middle, 2 its +x end )
struct mediaLayerRegion_t
{
	int		index;
	double	cx;
	double	ix;
	double	iy;
	double	h0;
	double	ezp;
};

// a step's plan line in its region's frame: s = s0 + qn t from the point nearest the centre ( distance h ), rho the
// unit circle's half chord on it; the dome is S = sqrt( ( rho - |s| ) ( rho + |s| ) )
struct mediaLayerLine_t
{
	double	s0;
	double	qn;
	double	h;
	double	rho;
};

static ID_INLINE double ML_Clamp( const double x, const double lo, const double hi )
{
	return ( x < lo ) ? lo : ( ( x > hi ) ? hi : x );
}

static ID_INLINE double ML_Max( const double a, const double b )
{
	return ( a > b ) ? a : b;
}

static ID_INLINE double ML_Min( const double a, const double b )
{
	return ( a < b ) ? a : b;
}

/*
====================
ML_Noise

The model's stand-in for the noise slots: two products of sines, 0..1. A term whose period is under the cut is left
out, faded in up to twice the cut ( V4's octave cut ). M1c replaces it with V4's 2D slots.
====================
*/
static double ML_Noise( const double x, const double y, const double freq, const double seed, const double cut )
{
	double keep1 = 1.0;
	double keep2 = 1.0;
	if( cut > 0.0 )
	{
		keep1 = ML_Clamp( ( 2.0 * ML_PI / ( freq * 1.28 ) - cut ) / ML_Max( cut, 1e-9 ), 0.0, 1.0 );
		keep2 = ML_Clamp( ( 2.0 * ML_PI / ( freq * 1.98 ) - cut ) / ML_Max( cut, 1e-9 ), 0.0, 1.0 );
	}
	const double a = sin( freq * x * 1.0 + 0.3 + seed ) * sin( freq * y * 0.8 + 1.1 + seed );
	const double b = sin( freq * 1.7 * ( x + 0.6 * y ) + 2.0 + seed );
	return 0.5 + 0.3 * keep1 * a + 0.2 * keep2 * b;
}

/*
===============================================================================

	M1c: the 2D noise slots ( shaders/builtin/media/media_noise.inc.hlsl, function for function, in double; the hashes are
	the same integers )

===============================================================================
*/

static void ML_Pcg3d( uint32 v[3] )
{
	for( int i = 0; i < 3; i++ )
	{
		v[i] = v[i] * 1664525u + 1013904223u;
	}
	v[0] += v[1] * v[2];
	v[1] += v[2] * v[0];
	v[2] += v[0] * v[1];
	for( int i = 0; i < 3; i++ )
	{
		v[i] ^= v[i] >> 16u;
	}
	v[0] += v[1] * v[2];
	v[1] += v[2] * v[0];
	v[2] += v[0] * v[1];
}

static void ML_CellHash01( const int cx, const int cy, const uint32 seed, double& hx, double& hy )
{
	uint32 v[3] = { ( uint32 )cx + seed * 0x9E3779B9u, ( uint32 )cy + seed * 0x7F4A7C15u, 0u + seed * 0x6A09E667u };
	ML_Pcg3d( v );
	hx = ( double )( v[0] >> 8u ) * ( 1.0 / 16777216.0 );
	hy = ( double )( v[1] >> 8u ) * ( 1.0 / 16777216.0 );
}

static void ML_GradientNoise( const double px, const double py, const uint32 seed, double& value, double& gx, double& gy )
{
	const double ix = floor( px );
	const double iy = floor( py );
	const double fx = px - ix;
	const double fy = py - iy;
	const int cx = ( int )ix;
	const int cy = ( int )iy;
	const double ux = fx * fx * fx * ( fx * ( fx * 6.0 - 15.0 ) + 10.0 );
	const double uy = fy * fy * fy * ( fy * ( fy * 6.0 - 15.0 ) + 10.0 );
	const double dux = 30.0 * fx * fx * ( fx * ( fx - 2.0 ) + 1.0 );
	const double duy = 30.0 * fy * fy * ( fy * ( fy - 2.0 ) + 1.0 );
	double g[4][2];
	const int ox[4] = { 0, 1, 0, 1 };
	const int oy[4] = { 0, 0, 1, 1 };
	double v[4];
	for( int k = 0; k < 4; k++ )
	{
		double hx, hy;
		ML_CellHash01( cx + ox[k], cy + oy[k], seed, hx, hy );
		g[k][0] = hx * 2.0 - 1.0;
		g[k][1] = hy * 2.0 - 1.0;
		v[k] = g[k][0] * ( fx - ox[k] ) + g[k][1] * ( fy - oy[k] );
	}
	const double k0 = v[1] - v[0];
	const double k1 = v[2] - v[0];
	const double k2 = v[0] - v[1] - v[2] + v[3];
	value = v[0] + ux * k0 + uy * k1 + ux * uy * k2;
	gx = g[0][0] + ux * ( g[1][0] - g[0][0] ) + uy * ( g[2][0] - g[0][0] ) + ux * uy * ( g[0][0] - g[1][0] - g[2][0] + g[3][0] ) + dux * ( k0 + uy * k2 );
	gy = g[0][1] + ux * ( g[1][1] - g[0][1] ) + uy * ( g[2][1] - g[0][1] ) + ux * uy * ( g[0][1] - g[1][1] - g[2][1] + g[3][1] ) + duy * ( k1 + ux * k2 );
}

static void ML_DecodeSteerableMetric( const double metric, double& ux, double& uy, double& alpha )
{
	const uint32 m = ( uint32 )( ML_Max( metric, 0.0 ) + 0.5 );
	const double theta = ( double )( m & 255u ) * ( 6.28318530718 / 256.0 );
	ux = cos( theta );
	uy = sin( theta );
	const uint32 code = ( m >> 8u ) & 255u;
	alpha = ( code == 0u ) ? 2.0 : ( 1.0 + 3.0 * ( ( double )( code - 1u ) / 254.0 ) );
}

static void ML_SteerablePerlin2D( const double px, const double py, const double dirX, const double dirY, const double alphaIn, const double swirlAngle,
								  const uint32 seed, double& value, double& gx, double& gy )
{
	const double uLen2 = dirX * dirX + dirY * dirY;
	const double ux = ( uLen2 > 1e-12 ) ? ( dirX / sqrt( uLen2 ) ) : 1.0;
	const double uy = ( uLen2 > 1e-12 ) ? ( dirY / sqrt( uLen2 ) ) : 0.0;
	const double a = ML_Clamp( alphaIn, 1.0, 4.0 );
	const double aCoeff = a * a - 1.0;
	const double invAlpha = 1.0 / a;
	const bool doSwirl = ( swirlAngle != 0.0 );
	const double sn = doSwirl ? sin( swirlAngle ) : 0.0;
	const double cs = doSwirl ? cos( swirlAngle ) : 1.0;

	const double ix = floor( px );
	const double iy = floor( py );
	const double fx = px - ix;
	const double fy = py - iy;
	const int cx = ( int )ix;
	const int cy = ( int )iy;
	const double uQx = fx * fx * fx * ( fx * ( fx * 6.0 - 15.0 ) + 10.0 );
	const double uQy = fy * fy * fy * ( fy * ( fy * 6.0 - 15.0 ) + 10.0 );
	const double duQx = 30.0 * fx * fx * ( fx * ( fx - 2.0 ) + 1.0 );
	const double duQy = 30.0 * fy * fy * ( fy * ( fy - 2.0 ) + 1.0 );

	double W = 0.0, dWx = 0.0, dWy = 0.0;
	double S = 0.0, dSx = 0.0, dSy = 0.0;

	for( int oy = 0; oy <= 1; oy++ )
	{
		const double sy = ( oy == 0 ) ? ( 1.0 - uQy ) : uQy;
		const double dsy = ( oy == 0 ) ? -duQy : duQy;
		for( int ox = 0; ox <= 1; ox++ )
		{
			const double sx = ( ox == 0 ) ? ( 1.0 - uQx ) : uQx;
			const double dsx = ( ox == 0 ) ? -duQx : duQx;
			const double s = sx * sy;
			const double dsx2 = dsx * sy;
			const double dsy2 = sx * dsy;

			const double dx = fx - ( double )ox;
			const double dy = fy - ( double )oy;
			const double dPar = dx * ux + dy * uy;
			const double dPerpX = dx - dPar * ux;
			const double dPerpY = dy - dPar * uy;
			const double e = ( aCoeff > 0.0 ) ? exp( -0.5 * aCoeff * ( dPerpX * dPerpX + dPerpY * dPerpY ) ) : 1.0;
			const double w = s * e;
			const double dwx = e * ( dsx2 - ( s * aCoeff ) * dPerpX );
			const double dwy = e * ( dsy2 - ( s * aCoeff ) * dPerpY );

			double hx, hy;
			ML_CellHash01( cx + ox, cy + oy, seed, hx, hy );
			double gx0 = hx * 2.0 - 1.0;
			double gy0 = hy * 2.0 - 1.0;
			if( doSwirl )
			{
				const double rx = gx0 * cs - gy0 * sn;
				const double ry = gx0 * sn + gy0 * cs;
				gx0 = rx;
				gy0 = ry;
			}
			const double gDotU = gx0 * ux + gy0 * uy;
			const double Bgx = gx0 + ( invAlpha - 1.0 ) * gDotU * ux;
			const double Bgy = gy0 + ( invAlpha - 1.0 ) * gDotU * uy;
			const double v = Bgx * dx + Bgy * dy;

			W += w;
			dWx += dwx;
			dWy += dwy;
			S += w * v;
			dSx += dwx * v + w * Bgx;
			dSy += dwy * v + w * Bgy;
		}
	}

	const double invW = 1.0 / ML_Max( W, 1e-12 );
	value = S * invW;
	gx = ( dSx - value * dWx ) * invW;
	gy = ( dSy - value * dWy ) * invW;
}

static double ML_Worley( const double px, const double py, const uint32 seed, const double jitter, const int metric )
{
	const double ix = floor( px );
	const double iy = floor( py );
	const double fx = px - ix;
	const double fy = py - iy;
	const int cx = ( int )ix;
	const int cy = ( int )iy;
	const double spread = ( metric == 1 ) ? ML_Min( jitter, 0.5 ) : jitter;
	double f1 = 64.0;
	double f2 = 64.0;
	for( int y = -1; y <= 1; y++ )
	{
		for( int x = -1; x <= 1; x++ )
		{
			double hx, hy;
			ML_CellHash01( cx + x, cy + y, seed, hx, hy );
			const double ex = x + 0.5 + spread * ( hx - 0.5 ) - fx;
			const double ey = y + 0.5 + spread * ( hy - 0.5 ) - fy;
			const double d = ex * ex + ey * ey;
			f2 = ( d < f1 ) ? f1 : ML_Min( f2, d );
			f1 = ML_Min( f1, d );
		}
	}
	return ( metric == 1 ) ? ML_Clamp( sqrt( f2 ) - sqrt( f1 ), 0.0, 1.0 ) : ML_Clamp( 1.0 - sqrt( f1 ), 0.0, 1.0 );
}

static double ML_NoiseOctaves( const int type, const double qx, const double qy, const double frequency, const int octaves, const double gain,
							   const double jitter, const int metric, const uint32 seed, const double width )
{
	double steerUx = 1.0, steerUy = 0.0, steerAlpha = 1.0;
	const bool steerable = ( type == MEDIA_NOISE_STEERABLE );
	if( steerable )
	{
		ML_DecodeSteerableMetric( ( double )metric, steerUx, steerUy, steerAlpha );
	}
	const double effWidth = width * steerAlpha;
	const double wanted = ML_Clamp( log2( 1.0 / ML_Max( frequency * 2.0 * effWidth, 1e-6 ) ) + 1.0, 0.0, ( double )octaves );
	double sum = 0.0;
	double total = 0.0;
	double amplitude = 1.0;
	double f = frequency;
	for( int o = 0; o < octaves; o++ )
	{
		total += amplitude;
		const double fade = ML_Clamp( wanted - o, 0.0, 1.0 );
		if( fade > 0.0 )
		{
			double n;
			if( type == MEDIA_NOISE_WORLEY )
			{
				n = ML_Worley( qx * f, qy * f, seed + o, jitter, metric );
			}
			else if( steerable )
			{
				double v, gx, gy;
				ML_SteerablePerlin2D( qx * f, qy * f, steerUx, steerUy, steerAlpha, 0.0, seed + o, v, gx, gy );
				n = ML_Clamp( 0.5 + 0.5 * v, 0.0, 1.0 );
			}
			else
			{
				double v, gx, gy;
				ML_GradientNoise( qx * f, qy * f, seed + o, v, gx, gy );
				n = ML_Clamp( 0.5 + 0.5 * v, 0.0, 1.0 );
			}
			sum += amplitude * fade * ( n - 0.5 );
		}
		amplitude *= gain;
		f *= 2.0;
	}
	return ML_Clamp( 0.5 + sum / ML_Max( total, 1e-6 ), 0.0, 1.0 );
}

static void ML_Curl( const double qx, const double qy, const double frequency, const int octaves, const double gain, const uint32 seed, const double width, double& cx, double& cy )
{
	const double wanted = ML_Clamp( log2( 1.0 / ML_Max( frequency * 2.0 * width, 1e-6 ) ) + 1.0, 0.0, ( double )octaves );
	double sx = 0.0, sy = 0.0;
	double total = 0.0;
	double amplitude = 1.0;
	double f = frequency;
	for( int o = 0; o < octaves; o++ )
	{
		total += amplitude;
		const double fade = ML_Clamp( wanted - o, 0.0, 1.0 );
		if( fade > 0.0 )
		{
			double v, gx, gy;
			ML_GradientNoise( qx * f, qy * f, seed + o, v, gx, gy );
			sx += amplitude * fade * gy;
			sy += amplitude * fade * -gx;
		}
		amplitude *= gain;
		f *= 2.0;
	}
	cx = sx / ML_Max( total, 1e-6 );
	cy = sy / ML_Max( total, 1e-6 );
}

static int ML_Octaves( const double v )
{
	return idMath::ClampInt( 1, 8, ( int )v );
}

// kind: type, op, octaves, metric; shape: frequency, gain, strength, bias
static double ML_SlotNoise( const double kind[4], const double shape[4], const double qx, const double qy, const uint32 seed, const double width )
{
	const int type = ( int )kind[0];
	const int octaves = ML_Octaves( kind[2] );
	double n;
	if( type == MEDIA_NOISE_PERLINWORLEY )
	{
		const double fbm = ML_NoiseOctaves( MEDIA_NOISE_FBM, qx, qy, shape[0], octaves, shape[1], 1.0, 0, seed, width );
		const double worley = ML_NoiseOctaves( MEDIA_NOISE_WORLEY, qx, qy, shape[0], octaves, shape[1], 1.0, 0, seed + 32u, width );
		n = ML_Clamp( ( fbm - ( worley - 1.0 ) ) / ML_Max( 2.0 - worley, 1e-3 ), 0.0, 1.0 );
	}
	else
	{
		n = ML_NoiseOctaves( type, qx, qy, shape[0], octaves, shape[1], 1.0, ( int )kind[3], seed, width );
	}
	return ML_Clamp( n + shape[3], 0.0, 1.0 );
}

/*
====================
ML_SlotNoiseGrad ( lane L S1, the billows )

The GPU's MediaSlotNoiseGrad in double ( media_noise.inc.hlsl ): an fBm slot's n and its gradient per unit of q, the same sum as
ML_SlotNoise's; 0 where the sum or the bias clamps it. Only an fBm slot ( valid false otherwise )
====================
*/
static void ML_SlotNoiseGrad( const double kind[4], const double shape[4], const double qx, const double qy, const uint32 seed, const double width,
							  double& n, double& gx, double& gy, bool& valid )
{
	n = 0.5;
	gx = gy = 0.0;
	const int type = ( int )kind[0];
	valid = ( type == MEDIA_NOISE_FBM || type == MEDIA_NOISE_STEERABLE );
	if( !valid )
	{
		return;
	}
	double steerUx = 1.0, steerUy = 0.0, steerAlpha = 1.0;
	const bool steerable = ( type == MEDIA_NOISE_STEERABLE );
	if( steerable )
	{
		ML_DecodeSteerableMetric( kind[3], steerUx, steerUy, steerAlpha );
	}
	const int octaves = ML_Octaves( kind[2] );
	const double frequency = shape[0];
	const double effWidth = width * steerAlpha;
	const double wanted = ML_Clamp( log2( 1.0 / ML_Max( frequency * 2.0 * effWidth, 1e-6 ) ) + 1.0, 0.0, ( double )octaves );
	double sum = 0.0, sx = 0.0, sy = 0.0;
	double total = 0.0;
	double amplitude = 1.0;
	double f = frequency;
	for( int o = 0; o < octaves; o++ )
	{
		total += amplitude;
		const double fade = ML_Clamp( wanted - o, 0.0, 1.0 );
		if( fade > 0.0 )
		{
			double v, vx, vy;
			if( steerable )
			{
				ML_SteerablePerlin2D( qx * f, qy * f, steerUx, steerUy, steerAlpha, 0.0, seed + o, v, vx, vy );
			}
			else
			{
				ML_GradientNoise( qx * f, qy * f, seed + o, v, vx, vy );
			}
			const double u = 0.5 + 0.5 * v;
			sum += amplitude * fade * ( ML_Clamp( u, 0.0, 1.0 ) - 0.5 );
			if( u > 0.0 && u < 1.0 )
			{
				sx += amplitude * fade * 0.5 * f * vx;
				sy += amplitude * fade * 0.5 * f * vy;
			}
		}
		amplitude *= shape[1];
		f *= 2.0;
	}
	const double inner = 0.5 + sum / ML_Max( total, 1e-6 );
	const double outer = ML_Clamp( inner, 0.0, 1.0 ) + shape[3];
	n = ML_Clamp( outer, 0.0, 1.0 );
	if( inner > 0.0 && inner < 1.0 && outer > 0.0 && outer < 1.0 )
	{
		gx = sx / ML_Max( total, 1e-6 );
		gy = sy / ML_Max( total, 1e-6 );
	}
}

static bool ML_IsSlot( const double type )
{
	const int t = ( int )type;
	return ( t >= MEDIA_NOISE_FBM && t <= MEDIA_NOISE_CURL ) || t == MEDIA_NOISE_STEERABLE;
}

static double ML_DensitySlots( const mediaLayerCore_t& L, double qx, double qy, const uint32 seed, const double width )
{
	double v = 1.0;
	for( int s = 0; s < 2; s++ )
	{
		const double* kind = ( s == 0 ) ? L.noise1 : L.noise2;
		const double* shape = ( s == 0 ) ? L.shape1 : L.shape2;
		const int type = ( int )kind[0];
		const uint32 slotSeed = seed + 1u + 64u * s;
		if( type == MEDIA_NOISE_CURL )
		{
			double cx, cy;
			ML_Curl( qx, qy, shape[0], ML_Octaves( kind[2] ), shape[1], slotSeed, width, cx, cy );
			qx += cx * shape[2];
			qy += cy * shape[2];
			continue;
		}
		if( !( ( type >= MEDIA_NOISE_FBM && type <= MEDIA_NOISE_PERLINWORLEY ) || type == MEDIA_NOISE_STEERABLE ) )
		{
			continue;
		}
		const double n = ML_SlotNoise( kind, shape, qx, qy, slotSeed, width );
		const int op = ( int )kind[1];
		if( op == MEDIA_OP_ADD )
		{
			v = ML_Clamp( v + n * shape[2], 0.0, 1.0 );
		}
		else if( op == MEDIA_OP_ERODE )
		{
			v = ML_Clamp( ( v - n * shape[2] ) / ML_Max( 1.0 - n * shape[2], 1e-3 ), 0.0, 1.0 );
		}
		else if( op == MEDIA_OP_REMAP )
		{
			v = ML_Clamp( ( v - n ) / ML_Max( 1.0 - n, 1e-3 ), 0.0, 1.0 );
		}
		else
		{
			v *= n;
		}
	}
	return v;
}

// the step rule's view of a slot ( media_noise.inc.hlsl MediaSlotNeed, MediaSlotCutWidth )
static double ML_SlotNeed( const double kind[4], const double frequency, const double gain, const double amplitude, const double tol, const double plan, const double width )
{
	const int octaves = ML_Octaves( kind[2] );
	const int type = ( int )kind[0];
	double steerAlpha = 1.0;
	if( type == MEDIA_NOISE_STEERABLE )
	{
		double ux, uy;
		ML_DecodeSteerableMetric( kind[3], ux, uy, steerAlpha );
	}
	const double k2 = ( type == MEDIA_NOISE_WORLEY ) ? 0.0 : ( ( type == MEDIA_NOISE_STEERABLE ) ? ( 6.5 * steerAlpha * steerAlpha ) : 6.5 );
	const double k1 = ( type == MEDIA_NOISE_WORLEY ) ? ( ( ( int )kind[3] == 1 ) ? 2.0 : 1.0 ) : ( ( type == MEDIA_NOISE_PERLINWORLEY ) ? 1.0 : 0.0 );
	const double effWidth = width * steerAlpha;
	double total = 0.0;
	double amp = 1.0;
	for( int o = 0; o < octaves; o++ )
	{
		total += amp;
		amp *= gain;
	}
	double c2 = 0.0, c1 = 0.0;
	amp = 1.0 / ML_Max( total, 1e-6 );
	double f = frequency;
	for( int o = 0; o < octaves; o++ )
	{
		const double fade = ML_Clamp( log2( ML_Max( 1.0 / ML_Max( f, 1e-12 ), 1e-12 ) / ML_Max( effWidth, 1e-12 ) ), 0.0, 1.0 );
		c2 += amp * fade * f * f;
		c1 += amp * fade * f;
		amp *= gain;
		f *= 2.0;
	}
	return ML_Max( plan * sqrt( amplitude * k2 * c2 / ( 8.0 * tol ) ), plan * amplitude * k1 * c1 / ( 2.0 * tol ) );
}

static double ML_SlotCutWidth( const double kind[4], const double frequency, const double gain, const double amplitude, const double tol, const double plan, const double N, const double footprint )
{
	if( ML_SlotNeed( kind, frequency, gain, amplitude, tol, plan, footprint ) <= N )
	{
		return footprint;
	}
	const int octaves = ML_Octaves( kind[2] );
	double steerScale = 1.0;
	if( ( int )kind[0] == MEDIA_NOISE_STEERABLE )
	{
		double ux, uy;
		ML_DecodeSteerableMetric( kind[3], ux, uy, steerScale );
	}
	double before = 0.0;
	for( int o = 0; o < octaves; o++ )
	{
		const double cell = 1.0 / ML_Max( frequency * exp2( ( double )o ), 1e-12 );
		const double after = ML_SlotNeed( kind, frequency, gain, amplitude, tol, plan, ML_Max( 0.5 * cell / steerScale, footprint ) );
		if( after > N )
		{
			// the need grows with the square root of the fade where the curvature rules it, linearly where Worley's slope does:
			// the smaller of the two fractions keeps N either way ( Neon's review )
			const double fracLin = ( N - before ) / ML_Max( after - before, 1e-12 );
			const double fracSq = ( N * N - before * before ) / ML_Max( after * after - before * before, 1e-12 );
			const double frac = ML_Clamp( ML_Min( fracLin, fracSq ), 0.0, 1.0 );
			return ML_Max( ( cell / steerScale ) / exp2( frac ), footprint );
		}
		before = after;
	}
	return footprint;
}

static uint32 ML_Seed( const mediaLayerCore_t& L )
{
	return ( uint32 )ML_Max( L.noiseSeed, 0.0 ) * 131u + 7u;
}

static bool ML_RimByHeight( const mediaLayerCore_t& L )
{
	return L.rimForm > 0.5 && L.rim > 0.0 && ( L.shape == MEDIA_SHAPE_ELLIPSOID || L.shape == MEDIA_SHAPE_CAPSULE_X );
}

static bool ML_HasDensitySlots( const mediaLayerCore_t& L )
{
	return ML_IsSlot( L.noise1[0] ) || ML_IsSlot( L.noise2[0] );
}

static double ml_noiseOffset[2] = { 0.0, 0.0 };		// WP-B1b ( R_MediaLayerSetNoiseOffset )

void R_MediaLayerSetNoiseOffset( const double x, const double y )
{
	ml_noiseOffset[0] = x;
	ml_noiseOffset[1] = y;
}

static double ML_EdgeNoise( const mediaLayerCore_t& L, const double x, const double y, const double width )
{
	const int t3 = ( int )L.noise3[0];
	if( t3 == MEDIA_NOISE_TEST )
	{
		return ML_Noise( x, y, L.noiseFreq, L.noiseSeed, width );
	}
	if( !( ( t3 >= MEDIA_NOISE_FBM && t3 <= MEDIA_NOISE_PERLINWORLEY ) || t3 == MEDIA_NOISE_STEERABLE ) )
	{
		return 0.5;
	}
	const double kind[4] = { L.noise3[0], 0.0, L.noise3[1], L.noise3[3] };
	const double shape[4] = { L.noiseFreq, L.noise3[2], 0.0, 0.0 };
	return ML_SlotNoise( kind, shape, x + ml_noiseOffset[0], y + ml_noiseOffset[1], ML_Seed( L ), width );		// WP-B1b: 0 but for the blanket's and a drifting top's
}

/*
====================
ML_ShapeCeiling

The undisplaced shape's ceiling c0 at a plan point ( the floor is -c0 ), taken as inside its outline: the march asks
only at points it has clipped to the outline, where rounding must not empty a column
====================
*/
static double ML_ShapeCeiling( const mediaLayerCore_t& L, const double x, const double y )
{
	const double ex = L.extents[0];
	const double ey = L.extents[1];
	const double ez = L.extents[2];
	switch( L.shape )
	{
		case MEDIA_SHAPE_BOX:
			return ez;
		case MEDIA_SHAPE_ELLIPSOID:
		{
			const double r2 = 1.0 - ( x / ex ) * ( x / ex ) - ( y / ey ) * ( y / ey );
			return ez * sqrt( ML_Max( r2, 0.0 ) );
		}
		case MEDIA_SHAPE_CAPSULE_X:
		{
			const double r = ey;
			const double Lh = ex - r;
			const double dx = x - ML_Clamp( x, -Lh, Lh );
			const double r2 = 1.0 - ( dx / r ) * ( dx / r ) - ( y / r ) * ( y / r );
			return r * sqrt( ML_Max( r2, 0.0 ) );
		}
		default:
		{
			const double r = ex;
			const double r2 = 1.0 - ( x / r ) * ( x / r ) - ( y / r ) * ( y / r );
			return ( ez - r ) + r * sqrt( ML_Max( r2, 0.0 ) );
		}
	}
}

/*
====================
ML_PlanInset

How far inside the outline a plan point lies ( units, 0 on the rim ); the ellipse's is its radial scale
====================
*/
static double ML_PlanInset( const mediaLayerCore_t& L, const double x, const double y )
{
	const double ex = L.extents[0];
	const double ey = L.extents[1];
	switch( L.shape )
	{
		case MEDIA_SHAPE_BOX:
			return ML_Min( ex - fabs( x ), ey - fabs( y ) );
		case MEDIA_SHAPE_ELLIPSOID:
			return ( 1.0 - sqrt( ( x / ex ) * ( x / ex ) + ( y / ey ) * ( y / ey ) ) ) * ML_Min( ex, ey );
		case MEDIA_SHAPE_CAPSULE_X:
		{
			const double Lh = ex - ey;
			return ey - hypot( x - ML_Clamp( x, -Lh, Lh ), y );
		}
		default:
			return ex - hypot( x, y );
	}
}

/*
====================
ML_Falloff, ML_SideAxis, ML_Sides ( WP-B1 )

The look bite's sides on the CPU ( media_layers.inc.hlsl MediaLayerFalloff, MediaLayerSideAxis, MediaLayerSides without the
outline noise ): the emitter's falloff curves on s ( 0 at the outline, 1 inside the band ); a box thins along each axis over the
penumbra's share of its half extent, a round outline radially over the share of its smaller radius.
====================
*/
static double ML_Falloff( const double s, const double curve )
{
	const double u = 1.0 - ML_Clamp( s, 0.0, 1.0 );
	if( curve > 1.5 )
	{
		const double w = ML_Clamp( 1.0 - u * u * u * u, 0.0, 1.0 );
		return ( w * w ) * exp( -4.0 * u );
	}
	if( curve > 0.5 )
	{
		return 1.0 - u * u * ( 3.0 - 2.0 * u );
	}
	return 1.0 - u;
}

static double ML_SideAxis( const double d, const double band, const double curve )
{
	if( band <= 0.0 )
	{
		return ( d > 0.0 ) ? 1.0 : 0.0;
	}
	return ML_Falloff( d / band, curve );
}

static double ML_Sides( const mediaLayerCore_t& L, const double x, const double y )
{
	if( L.penumbra[0] <= 0.0 && ( L.shape != MEDIA_SHAPE_BOX || L.penumbra[1] <= 0.0 ) )
	{
		return 1.0;
	}
	const double ex = L.extents[0];
	const double ey = L.extents[1];
	if( L.shape == MEDIA_SHAPE_BOX )
	{
		return ML_SideAxis( ex - fabs( x ), L.penumbra[0] * ex, L.falloff ) * ML_SideAxis( ey - fabs( y ), L.penumbra[1] * ey, L.falloff );
	}
	const double scale = ( L.shape == MEDIA_SHAPE_ELLIPSOID ) ? ML_Min( ex, ey ) : ( ( L.shape == MEDIA_SHAPE_CAPSULE_X ) ? ey : ex );
	return ML_SideAxis( ML_PlanInset( L, x, y ), L.penumbra[0] * scale, L.falloff );
}

/*
====================
ML_LayerAt

The layer's raw floor f and ceiling c at a plan point of the clipped segment ( c < f where the noise tears it ), its
modulation m and the edge noise n ( less one half, plus the bias )
====================
*/
static void ML_LayerAt( const mediaLayerWork_t& W, const double x, const double y, const double scale, double& f, double& c, double& m, double& n )
{
	const mediaLayerCore_t& L = *W.core;
	const double c0 = ML_ShapeCeiling( L, x, y );
	const double f0 = -c0;
	const double span = c0 - f0;
	f = f0 + L.layerBottom * span;
	c = f0 + L.layerTop * span;
	n = 0.0;
	if( L.edgeTop != 0.0 || L.edgeBottom != 0.0 )
	{
		n = ML_EdgeNoise( L, x, y, W.edgeCut ) - 0.5 + L.noiseBias;
		const double k = ML_Clamp( span / ( L.edgeTop + L.edgeBottom ), 0.0, 1.0 );
		c = c + L.edgeTop * n * k;
		f = f - L.edgeBottom * n * k;
	}
	m = 1.0;
	if( L.rim > 0.0 && !ML_RimByHeight( L ) )
	{
		m = m * ML_Clamp( ML_PlanInset( L, x, y ) / L.rim, 0.0, 1.0 );
	}
	if( ( int )L.noise1[0] == MEDIA_NOISE_TEST )
	{
		if( L.interior != 0.0 )
		{
			m = m * ( 1.0 - L.interior * ML_Noise( x, y, L.interiorFreq, 5.0, W.interiorCut ) );
		}
	}
	else if( ML_HasDensitySlots( L ) )
	{
		m = m * ML_DensitySlots( L, x, y, ML_Seed( L ) + 100u, W.interiorCut );
	}
	m = m * ML_Sides( L, x, y );		// WP-B1 ( 1 without a penumbra: M1c's numbers do not move )
	if( scale != 1.0 )
	{
		if( L.anchor < 0.5 )
		{
			c = f + scale * ( c - f );
		}
		else
		{
			f = c - scale * ( c - f );
		}
	}
}

static bool ML_ClipSegment( const double p0[3], const double p1[3], const double lo[3], const double hi[3], double& t0, double& t1 )
{
	t0 = 0.0;
	t1 = 1.0;
	for( int i = 0; i < 3; i++ )
	{
		const double d = p1[i] - p0[i];
		if( fabs( d ) < 1e-12 )
		{
			if( p0[i] < lo[i] || p0[i] > hi[i] )
			{
				return false;
			}
			continue;
		}
		const double a = ( lo[i] - p0[i] ) / d;
		const double b = ( hi[i] - p0[i] ) / d;
		t0 = ML_Max( t0, ML_Min( a, b ) );
		t1 = ML_Min( t1, ML_Max( a, b ) );
	}
	return t1 > t0;
}

/*
====================
ML_UnitDiscClip

The parameter range of the plan line p + t d inside the unit circle, clipped to [ 0, 1 ]. The roots of
dd t^2 + 2 b t + C by the stable pair q / dd, C / q, with C = ( |p| - 1 )( |p| + 1 ) and the discriminant
dd ( 1 - hp )( 1 + hp ), hp the line's distance from the centre: nothing cancels on a long line against a small circle.
A line whose plan point hardly moves ( dd < 1e-10 ) is in or out whole.
====================
*/
static bool ML_UnitDiscClip( const double px, const double py, const double dx, const double dy, double& t0, double& t1 )
{
	const double dd = dx * dx + dy * dy;
	const double pl = hypot( px, py );
	if( dd < 1e-10 )
	{
		t0 = 0.0;
		t1 = 1.0;
		return pl <= 1.0;
	}
	const double hp = fabs( px * dy - py * dx ) / sqrt( dd );
	if( hp >= 1.0 )
	{
		return false;
	}
	const double b = px * dx + py * dy;
	const double disc = sqrt( ( 1.0 - hp ) * ( 1.0 + hp ) * dd );
	const double C = ( pl - 1.0 ) * ( pl + 1.0 );
	const double q = -( b + ( b >= 0.0 ? disc : -disc ) );
	const double r1 = ( q != 0.0 ) ? q / dd : -disc / dd;
	const double r2 = ( q != 0.0 ) ? C / q : disc / dd;
	t0 = ML_Max( ML_Min( r1, r2 ), 0.0 );
	t1 = ML_Min( ML_Max( r1, r2 ), 1.0 );
	return t1 > t0;
}

/*
====================
ML_PlanClip

The parameter range of a -> b whose plan point lies in the shape's outline ( a convex outline: one interval )
====================
*/
static bool ML_PlanClip( const mediaLayerCore_t& L, const double a[3], const double b[3], double& t0, double& t1 )
{
	const double ex = L.extents[0];
	const double ey = L.extents[1];
	const double d[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
	if( L.shape == MEDIA_SHAPE_ELLIPSOID || L.shape == MEDIA_SHAPE_CAPSULE_Z )
	{
		const double rx = ex;
		const double ry = ( L.shape == MEDIA_SHAPE_ELLIPSOID ) ? ey : ex;
		return ML_UnitDiscClip( a[0] / rx, a[1] / ry, d[0] / rx, d[1] / ry, t0, t1 );
	}
	if( L.shape == MEDIA_SHAPE_CAPSULE_X )
	{
		// the stadium: a rectangle and two discs, convex, so the union of their pieces is one interval
		const double r = ey;
		const double Lh = ex - r;
		bool any = false;
		double r0 = 0.0, r1 = 0.0;
		const double lo[3] = { -Lh, -r, -1e30 };
		const double hi[3] = { Lh, r, 1e30 };
		double c0, c1;
		if( ML_ClipSegment( a, b, lo, hi, c0, c1 ) )
		{
			r0 = c0;
			r1 = c1;
			any = true;
		}
		for( int side = 0; side < 2; side++ )
		{
			const double cx = side ? Lh : -Lh;
			double h0, h1;
			if( !ML_UnitDiscClip( ( a[0] - cx ) / r, a[1] / r, d[0] / r, d[1] / r, h0, h1 ) )
			{
				continue;
			}
			r0 = any ? ML_Min( r0, h0 ) : h0;
			r1 = any ? ML_Max( r1, h1 ) : h1;
			any = true;
		}
		t0 = r0;
		t1 = r1;
		return any;
	}
	const double lo[3] = { -ex, -ey, -1e30 };
	const double hi[3] = { ex, ey, 1e30 };
	return ML_ClipSegment( a, b, lo, hi, t0, t1 );
}

/*
====================
ML_StepPlan

THE STEP RULE: N steps and each noise's cut. A linear surface inside a step of plan length h misses a sine of amplitude
A and period P by at most A ( 2 pi / P )^2 h^2 / 8; that is kept under max( softness / 4, 0.5 ) for the edge noise and
0.02 of the density for the interior noise, and steps stay under half the rim. N = ceil( need ), capped. The cut is half
the period N steps can follow, cut = max( 2 footprints, ( need / N ) P / 2 ): continuous, it leaves the noise alone while
need <= N and fades the finest term out between need = cap and twice the cap.
====================
*/
// the look bite ( 2026-12-02 ): the step rule's tolerance scale and a forced step count ( R_MediaLayerSetLook; 1 and 0 leave
// every number as M1c had it )
static double	ml_tolScale = 1.0;
static int		ml_forceSteps = 0;

void R_MediaLayerSetLook( const double tolScale, const int forceSteps )
{
	ml_tolScale = ( tolScale > 0.0 ) ? tolScale : 1.0;
	ml_forceSteps = forceSteps;
}

static void ML_StepPlan( mediaLayerWork_t& W, const double plan, const int nmax, const double footprint, int& N )
{
	const mediaLayerCore_t& L = *W.core;
	const double tol = ML_Max( 0.25 * W.softness, 0.5 ) * ml_tolScale;
	const double tolD = 0.02 * ml_tolScale;		// the density slots' tolerance ( the stand-in keeps its own )
	const double A = L.edgeTop + L.edgeBottom;
	const bool testEdge = ( int )L.noise3[0] == MEDIA_NOISE_TEST;
	const bool testInterior = ( int )L.noise1[0] == MEDIA_NOISE_TEST;
	const bool slotEdge = !testEdge && A > 0.0 && ML_IsSlot( L.noise3[0] );
	const bool slotInterior = !testInterior && ML_HasDensitySlots( L );
	const double kind3[4] = { L.noise3[0], 0.0, L.noise3[1], L.noise3[3] };
	double needE = 0.0;
	double needI = 0.0;
	if( testEdge && A > 0.0 )
	{
		needE = plan * ( 1.98 * L.noiseFreq ) * sqrt( A / ( 8.0 * tol ) );		// 2 pi / P = 1.98 freq: freq = 0 divides nothing
	}
	else if( slotEdge )
	{
		needE = ML_SlotNeed( kind3, L.noiseFreq, L.noise3[2], A, tol, plan, footprint );
	}
	if( testInterior && L.interior != 0.0 )
	{
		needI = plan * ( 1.98 * L.interiorFreq ) * sqrt( L.interior / 0.16 );
	}
	double strength[2] = { 0.0, 0.0 };
	const double* kinds[2] = { L.noise1, L.noise2 };
	const double* shapes[2] = { L.shape1, L.shape2 };
	if( slotInterior )
	{
		for( int s = 0; s < 2; s++ )
		{
			const int op = ( int )kinds[s][1];
			strength[s] = ( op == MEDIA_OP_ADD || op == MEDIA_OP_ERODE ) ? fabs( shapes[s][2] ) : 1.0;
			if( ( int )kinds[s][0] != MEDIA_NOISE_CURL && ML_IsSlot( kinds[s][0] ) )
			{
				needI = ML_Max( needI, ML_SlotNeed( kinds[s], shapes[s][0], shapes[s][1], strength[s], tolD, plan, footprint ) );
			}
		}
	}
	double need = ML_Max( 1.0, ML_Max( needE, needI ) );
	if( L.rim != 0.0 && !ML_RimByHeight( L ) )
	{
		need = ML_Max( need, plan / ( 0.5 * L.rim ) );
	}
	{
		// WP-B1: the sides' bands as the GPU's look core takes them ( MediaLayerStepPlan ): steps under half the narrowest band in
		// use, at least two
		double band = 1e30;
		if( L.shape == MEDIA_SHAPE_BOX )
		{
			band = ( L.penumbra[0] > 0.0 ) ? ML_Min( band, L.penumbra[0] * L.extents[0] ) : band;
			band = ( L.penumbra[1] > 0.0 ) ? ML_Min( band, L.penumbra[1] * L.extents[1] ) : band;
		}
		else if( L.penumbra[0] > 0.0 )
		{
			band = L.penumbra[0] * ML_Min( L.extents[0], L.extents[1] );
		}
		if( band < 1e30 )
		{
			need = ML_Max( ML_Max( need, 2.0 ), plan / ( 0.5 * ML_Max( band, 1.0 ) ) );
		}
	}
	N = ( int )ML_Min( ML_Max( ceil( need - 1e-9 ), 1.0 ), ( double )nmax );
	// ( need / N ) P / 2 with the period cancelled
	W.edgeCut = ( testEdge && A > 0.0 ) ? ML_Max( 2.0 * footprint, ML_PI * plan * sqrt( A / ( 8.0 * tol ) ) / N ) : 2.0 * footprint;
	W.interiorCut = ( testInterior && L.interior != 0.0 ) ? ML_Max( 2.0 * footprint, ML_PI * plan * sqrt( L.interior / 0.16 ) / N ) : 2.0 * footprint;
	if( slotEdge )
	{
		W.edgeCut = ML_SlotCutWidth( kind3, L.noiseFreq, L.noise3[2], A, tol, plan, N, footprint );
	}
	if( slotInterior )
	{
		double cut = footprint;
		for( int s = 0; s < 2; s++ )
		{
			if( ( int )kinds[s][0] != MEDIA_NOISE_CURL && ML_IsSlot( kinds[s][0] ) )
			{
				cut = ML_Max( cut, ML_SlotCutWidth( kinds[s], shapes[s][0], shapes[s][1], strength[s], tolD, plan, N, footprint ) );
			}
		}
		W.interiorCut = cut;
	}
	if( ml_forceSteps > 0 )
	{
		N = ( int )ML_Min( ml_forceSteps, ML_MAX_STEPS );		// the look bite's reference: the same cut, more steps
	}
}

static void ML_Region( const mediaLayerCore_t& L, const double x, mediaLayerRegion_t& r )
{
	const double ex = L.extents[0];
	const double ey = L.extents[1];
	const double ez = L.extents[2];
	r.index = 1;
	r.cx = 0.0;
	r.h0 = 0.0;
	switch( L.shape )
	{
		case MEDIA_SHAPE_BOX:
			r.ix = 0.0;
			r.iy = 0.0;
			r.ezp = ez;
			break;
		case MEDIA_SHAPE_ELLIPSOID:
			r.ix = 1.0 / ex;
			r.iy = 1.0 / ey;
			r.ezp = ez;
			break;
		case MEDIA_SHAPE_CAPSULE_X:
		{
			const double rad = ey;
			const double Lh = ex - rad;
			r.ix = 1.0 / rad;
			r.iy = 1.0 / rad;
			r.ezp = rad;
			if( x > Lh )
			{
				r.index = 2;
				r.cx = Lh;
			}
			else if( x < -Lh )
			{
				r.index = 0;
				r.cx = -Lh;
			}
			else
			{
				r.ix = 0.0;
			}
			break;
		}
		default:
			r.ix = 1.0 / ex;
			r.iy = 1.0 / ex;
			r.h0 = ez - ex;
			r.ezp = ex;
			break;
	}
}

static void ML_LineFrame( const double P0[2], const double Q[2], mediaLayerLine_t& fr )
{
	fr.qn = hypot( Q[0], Q[1] );
	fr.s0 = ( P0[0] * Q[0] + P0[1] * Q[1] ) / fr.qn;
	fr.h = fabs( P0[0] * Q[1] - P0[1] * Q[0] ) / fr.qn;
	fr.rho = sqrt( ML_Max( ( 1.0 - fr.h ) * ( 1.0 + fr.h ), 0.0 ) );
}

static ID_INLINE double ML_S( const double s, const double rho )
{
	return sqrt( ML_Max( ( rho - fabs( s ) ) * ( rho + fabs( s ) ), 0.0 ) );
}

/*
====================
ML_SqrtLineRoots

Appends the t in ( 0, 1 ) where A S( t ) = m0 + m1 t on a step's plan line. With b = m1 / qn the right side is
( m0 - b s0 ) + b s. Where |b| <= |A|: sqrt( rho^2 - s^2 ) = al + be s, whose squared equation has the discriminant
( R - |al| ) ( R + |al| ), R = rho sqrt( 1 + be^2 ): linear in the heights, so its sign holds to the last bit. Else ( a
steep ray ) g S = s - sp, g = A / b, solved for t directly. A root of the wrong sign only adds a cut.
====================
*/
static void ML_SqrtLineRoots( const double A, const double m0, const double m1, const mediaLayerLine_t& fr, double* out, int& count, const int maxCount )
{
	double ts[2];
	int found = 0;
	if( A == 0.0 )
	{
		if( m1 != 0.0 )
		{
			ts[found++] = -m0 / m1;
		}
	}
	else
	{
		const double b = m1 / fr.qn;
		if( fabs( b ) <= fabs( A ) )
		{
			const double al = ( m0 - b * fr.s0 ) / A;
			const double be = b / A;
			const double k = 1.0 + be * be;
			const double R = fr.rho * sqrt( k );
			const double D = ( R - fabs( al ) ) * ( R + fabs( al ) );
			if( D >= 0.0 )
			{
				const double ab = al * be;
				const double q = -( ab + ( ab >= 0.0 ? sqrt( D ) : -sqrt( D ) ) );
				if( q != 0.0 )
				{
					ts[found++] = ( q / k - fr.s0 ) / fr.qn;
					ts[found++] = ( ( ( al - fr.rho ) * ( al + fr.rho ) ) / q - fr.s0 ) / fr.qn;
				}
				else
				{
					ts[found++] = ( 0.0 - fr.s0 ) / fr.qn;
				}
			}
		}
		else
		{
			const double g = A / b;
			const double u = A / m1;
			const double k = 1.0 + g * g;
			const double sp = fr.s0 - m0 / b;
			const double R = fr.rho * sqrt( k );
			const double D = ( R - fabs( sp ) ) * ( R + fabs( sp ) );
			if( D >= 0.0 )
			{
				const double base = -m0 / m1 - g * u * fr.s0;
				const double d = fabs( u ) * sqrt( D );
				ts[found++] = ( base - d ) / k;
				ts[found++] = ( base + d ) / k;
			}
		}
	}
	for( int i = 0; i < found; i++ )
	{
		if( ts[i] > 0.0 && ts[i] < 1.0 && count < maxCount )
		{
			out[count++] = ts[i];
		}
	}
}

// x - sin x, by its series under 0.4 ( float loses it there )
static double ML_XMinusSin( const double x )
{
	if( x < 0.4 )
	{
		const double x2 = x * x;
		return ( x * x2 / 6.0 ) * ( 1.0 - x2 / 20.0 * ( 1.0 - x2 / 42.0 * ( 1.0 - x2 / 72.0 ) ) );
	}
	return x - sin( x );
}

/*
====================
ML_IntSqrt

The closed integrals over the piece [ ta, tb ] of a step: IS of S, E of ( S - S( tm ) ) and J1 of ( t - tm ) S, tm the
middle. In s, S is the height of a circle's arc of radius rho: IS qn is the trapezoid under the chord plus the circular
segment rho^2 ( x - sin x ) / 2, x the arc's angle; J1 q2 = -sm ds^3 / ( 6 ( ha + hb ) ) + sm rho^2 G( x / 2 ) / cos( x / 2 ),
G( d ) = ( 2/3 ) sin^3 d - cos d ( d - sin d cos d ), by its series ( four terms ) under x = 0.8. Nothing cancels. The piece's ends are
clamped to the circle first ( rounding at the plan clip ), and J1 moved back to the unclamped middle.
====================
*/
static void ML_IntSqrt( const mediaLayerLine_t& fr, const double ta, const double tb, double& IS, double& E, double& J1 )
{
	const double rho = fr.rho;
	const double dt = tb - ta;
	const double tm = 0.5 * ( ta + tb );
	const double sau = fr.s0 + fr.qn * ta;
	const double sbu = fr.s0 + fr.qn * tb;
	const double sa = ML_Min( ML_Max( sau, -rho ), rho );
	const double sb = ML_Min( ML_Max( sbu, -rho ), rho );
	const double Sm = ML_S( fr.s0 + fr.qn * tm, rho );
	if( sb <= sa )
	{
		IS = 0.0;
		E = -dt * Sm;
		J1 = 0.0;
		return;
	}
	const double ds = sb - sa;
	const double ha = ML_S( sa, rho );
	const double hb = ML_S( sb, rho );
	const double hs = ha + hb;
	const double dh = ( hs > 0.0 ) ? -ds * ( sa + sb ) / hs : 0.0;
	const double x = ( rho > 0.0 ) ? 2.0 * asin( ML_Min( hypot( ds, dh ) / ( 2.0 * rho ), 1.0 ) ) : 0.0;
	const double seg = 0.5 * rho * rho * ML_XMinusSin( x );
	IS = ( 0.5 * ds * hs + seg ) / fr.qn;
	const double sm = 0.5 * ( sa + sb );
	if( sa == sau && sb == sbu )
	{
		const double hm = ML_S( sm, rho );
		if( ( ha + hm ) > 0.0 && ( hb + hm ) > 0.0 )
		{
			E = 0.25 * ds * ( ( sm + sa ) / ( ha + hm ) - ( sm + sb ) / ( hb + hm ) ) * dt;
			E += seg / fr.qn;		// review L-13: here alone, as the GPU ( the branch below takes IS, which holds seg / qn already )
		}
		else
		{
			E = IS - dt * Sm;
		}
	}
	else
	{
		E = IS - dt * Sm;
	}
	const double d = 0.5 * x;
	double j1;
	if( x < 2.9 && hs > 0.0 )
	{
		double G;
		if( x < 0.8 )
		{
			const double x2 = x * x;
			G = ( x2 * x2 * x / 240.0 ) * ( 1.0 - x2 * ( 11.0 / 168.0 - x2 * ( 17.0 / 8064.0 - x2 * ( 461.0 / 10644480.0 ) ) ) );
		}
		else
		{
			const double sd = sin( d );
			const double cd = cos( d );
			G = ( 2.0 / 3.0 ) * sd * sd * sd - cd * ( d - sd * cd );
		}
		j1 = -sm * ds * ds * ds / ( 6.0 * hs ) + sm * rho * rho * G / cos( d );
	}
	else
	{
		double k3 = 0.0;
		if( hs > 0.0 )
		{
			const double k = sm * ds / hs;
			k3 = ( 2.0 / 3.0 ) * k * k * k;
		}
		j1 = k3 - sm * seg;
	}
	J1 = j1 / ( fr.qn * fr.qn ) + ( ( sm - ( fr.s0 + fr.qn * tm ) ) / fr.qn ) * IS;
}

/*
====================
ML_PlanKnots

Where a -> b crosses a lying capsule's region borders, the noise's zone border 2 c0 = edgeTop + edgeBottom ( inside
it the noise is scaled by the shape's thickness ), and with a rim the band's inner edge, a box's rim kinks and a curved
shape's nearest approach to its centre: steps end there
====================
*/
static void ML_AddLinearKnot( const double c0, const double c1, double* out, int& count )
{
	if( fabs( c1 ) > 1e-6 )
	{
		const double t = -c0 / c1;
		if( t > 0.0 && t < 1.0 && count < ML_MAX_KNOTS )
		{
			out[count++] = t;
		}
	}
}

static void ML_PlanKnots( const mediaLayerCore_t& L, const double a[3], const double b[3], double* out, int& count )
{
	const double ex = L.extents[0];
	const double ey = L.extents[1];
	const double seg[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
	const double rim = L.rim;
	count = 0;
	if( L.shape == MEDIA_SHAPE_BOX )
	{
		if( rim > 0.0 )
		{
			const double kx[3] = { 0.0, ex - rim, rim - ex };
			const double ky[3] = { 0.0, ey - rim, rim - ey };
			for( int i = 0; i < 3; i++ )
			{
				ML_AddLinearKnot( a[0] - kx[i], seg[0], out, count );
			}
			for( int i = 0; i < 3; i++ )
			{
				ML_AddLinearKnot( a[1] - ky[i], seg[1], out, count );
			}
			// the diagonals sx x - sy y = ex - ey, where the nearer edge changes
			for( int i = 0; i < 4; i++ )
			{
				const double sx = ( i < 2 ) ? 1.0 : -1.0;
				const double sy = ( i & 1 ) ? -1.0 : 1.0;
				ML_AddLinearKnot( sx * a[0] - sy * a[1] - ( ex - ey ), sx * seg[0] - sy * seg[1], out, count );
			}
		}
#if ML_BAND_KNOTS
		// lane L S1 ( review 2, finding 4 ): the penumbra bands' inner edges, where the sides' falloff reaches 1 ( the GPU's
		// MediaLayerPlanKnots: ML_Sides' d = e - |x| = pen e )
		if( L.penumbra[0] > 0.0 && L.penumbra[0] <= 1.0 )
		{
			const double bx = ex - L.penumbra[0] * ex;		// 0 at a penumbra of 1: the falloff's kink at the middle
			ML_AddLinearKnot( a[0] - bx, seg[0], out, count );
			ML_AddLinearKnot( a[0] + bx, seg[0], out, count );
		}
		if( L.penumbra[1] > 0.0 && L.penumbra[1] <= 1.0 )
		{
			const double by = ey - L.penumbra[1] * ey;
			ML_AddLinearKnot( a[1] - by, seg[1], out, count );
			ML_AddLinearKnot( a[1] + by, seg[1], out, count );
		}
#endif
		return;
	}
	int numRegions = 1;
	mediaLayerRegion_t regions[3];
	if( L.shape == MEDIA_SHAPE_CAPSULE_X )
	{
		const double Lh = ex - ey;
		ML_AddLinearKnot( a[0] + Lh, seg[0], out, count );
		ML_AddLinearKnot( a[0] - Lh, seg[0], out, count );
		ML_Region( L, -Lh - 1.0, regions[0] );
		ML_Region( L, 0.0, regions[1] );
		ML_Region( L, Lh + 1.0, regions[2] );
		numRegions = 3;
	}
	else
	{
		ML_Region( L, 0.0, regions[0] );
	}
	const double A = L.edgeTop + L.edgeBottom;
	for( int i = 0; i < numRegions; i++ )
	{
		const mediaLayerRegion_t& reg = regions[i];
		const double P0[2] = { ( a[0] - reg.cx ) * reg.ix, a[1] * reg.iy };
		const double Q[2] = { seg[0] * reg.ix, seg[1] * reg.iy };
		if( Q[0] * Q[0] + Q[1] * Q[1] < 1e-20 )
		{
			continue;
		}
		mediaLayerLine_t fr;
		ML_LineFrame( P0, Q, fr );
		double cand[7];
		int numCand = 0;
		double radii[3];
		int numRadii = 0;
		if( A > 0.0 )
		{
			const double st = ( 0.5 * A - reg.h0 ) / reg.ezp;
			if( st > 0.0 && st < 1.0 )
			{
				radii[numRadii++] = sqrt( ( 1.0 - st ) * ( 1.0 + st ) );		// |P| at the zone border
			}
		}
		if( rim > 0.0 )
		{
			const double scale = ( L.shape == MEDIA_SHAPE_ELLIPSOID ) ? ML_Min( ex, ey ) : ( ( L.shape == MEDIA_SHAPE_CAPSULE_X ) ? ey : ex );
			if( ML_RimByHeight( L ) )
			{
				// M1c: the band's inner edge where the dome's height c0 = h0 + ezp S reaches the rim
				const double sr = ( rim - reg.h0 ) / reg.ezp;
				if( sr > 0.0 && sr < 1.0 )
				{
					radii[numRadii++] = sqrt( ( 1.0 - sr ) * ( 1.0 + sr ) );
				}
			}
			else if( rim < scale )
			{
				radii[numRadii++] = 1.0 - rim / scale;							// |P| at the band's inner edge
			}
			cand[numCand++] = -fr.s0 / fr.qn;									// the nearest approach
		}
#if ML_BAND_KNOTS
		// lane L S1 ( review 2, finding 4 ): the penumbra band's inner edge, |P| = 1 - pen in the region's unit frame ( ML_Sides: the
		// inset over the scale is 1 - |P| on an ellipsoid, a standing capsule and a lying capsule's ends and middle alike )
		if( L.penumbra[0] > 0.0 && L.penumbra[0] < 1.0 )
		{
			radii[numRadii++] = 1.0 - L.penumbra[0];
		}
		if( L.penumbra[0] > 0.0 && rim <= 0.0 )
		{
			cand[numCand++] = -fr.s0 / fr.qn;		// the nearest approach ( a rim adds it above ), where a chord inside the band meets its peak
		}
#endif
		for( int k = 0; k < numRadii; k++ )
		{
			if( fr.h < radii[k] )
			{
				const double dd = sqrt( ( radii[k] - fr.h ) * ( radii[k] + fr.h ) );
				cand[numCand++] = ( -dd - fr.s0 ) / fr.qn;
				cand[numCand++] = ( dd - fr.s0 ) / fr.qn;
			}
		}
		for( int k = 0; k < numCand; k++ )
		{
			const double t = cand[k];
			if( t > 0.0 && t < 1.0 )
			{
				mediaLayerRegion_t at;
				ML_Region( L, a[0] + t * seg[0], at );
				if( at.index == reg.index && count < ML_MAX_KNOTS )
				{
					out[count++] = t;
				}
			}
		}
	}
}

// sorts a short list and drops exact repeats ( the model's sorted( set( ... ) ) )
static int ML_SortUnique( double* v, const int count )
{
	for( int i = 1; i < count; i++ )
	{
		const double x = v[i];
		int j = i - 1;
		while( j >= 0 && v[j] > x )
		{
			v[j + 1] = v[j];
			j--;
		}
		v[j + 1] = x;
	}
	int n = 0;
	for( int i = 0; i < count; i++ )
	{
		if( n == 0 || v[i] != v[n - 1] )
		{
			v[n++] = v[i];
		}
	}
	return n;
}

/*
====================
ML_RampIntegral

The integral over [ ua, ub ] of m( t ) R( x( t ) ), x( t ) = A S( t ) + l0 + l1 t a surface's height over the ray ( fr
NULL: S = 0, a linear surface ), R( x ) = clamp( x / w + 1/2, 0, 1 ) ( w = 0: the step ), m( t ) = mm0 + dm t. Cut where
x crosses -w/2 and +w/2; on each piece R is 0, 1 or the ramp, whose integral is closed; each piece is clamped to
[ 0, the integral of m ].
====================
*/
// M1c: the integral over [ ta, tb ] of S ( S - S( tm ) ) ( media_layers.inc.hlsl MediaLayerIntS2 )
static double ML_IntS2( const mediaLayerLine_t& fr, const double ta, const double tb, const double IS, const double E )
{
	const double dt = tb - ta;
	const double tm = 0.5 * ( ta + tb );
	const double sau = fr.s0 + fr.qn * ta;
	const double sbu = fr.s0 + fr.qn * tb;
	const double sa = ML_Clamp( sau, -fr.rho, fr.rho );
	const double sb = ML_Clamp( sbu, -fr.rho, fr.rho );
	const double Sm = ML_S( fr.s0 + fr.qn * tm, fr.rho );
	if( sb <= sa )
	{
		return 0.0;
	}
	if( sa == sau && sb == sbu )
	{
		return -( fr.qn * fr.qn ) * dt * dt * dt / 12.0 - Sm * E;
	}
	const double ds = sb - sa;
	const double ha2 = ( fr.rho - fabs( sa ) ) * ( fr.rho + fabs( sa ) );
	const double hb2 = ( fr.rho - fabs( sb ) ) * ( fr.rho + fabs( sb ) );
	return ds * ( 0.5 * ( ha2 + hb2 ) + ds * ds / 6.0 ) / fr.qn - Sm * IS;
}

static double ML_RampIntegral( const double A, const double l0, const double l1, const double w, const mediaLayerLine_t* fr,
							   const double ua, const double ub, const double mm0, const double dm, const double mS = 0.0 )
{
	double cuts[ML_MAX_CUTS];
	int numCuts = 0;
	cuts[numCuts++] = ua;
	cuts[numCuts++] = ub;
	for( int k = 0; k < ( ( w > 0.0 ) ? 2 : 1 ); k++ )
	{
		const double kap = ( w > 0.0 ) ? ( ( k == 0 ) ? -0.5 * w : 0.5 * w ) : 0.0;
		if( fr == NULL )
		{
			if( l1 != 0.0 )
			{
				const double t = ( kap - l0 ) / l1;
				if( t > ua && t < ub && numCuts < ML_MAX_CUTS )
				{
					cuts[numCuts++] = t;
				}
			}
		}
		else
		{
			double roots[2];
			int numRoots = 0;
			ML_SqrtLineRoots( A, kap - l0, -l1, *fr, roots, numRoots, 2 );
			for( int j = 0; j < numRoots; j++ )
			{
				if( roots[j] > ua && roots[j] < ub && numCuts < ML_MAX_CUTS )
				{
					cuts[numCuts++] = roots[j];
				}
			}
		}
	}
	numCuts = ML_SortUnique( cuts, numCuts );
	double acc = 0.0;
	for( int i = 0; i < numCuts - 1; i++ )
	{
		const double pa = cuts[i];
		const double pb = cuts[i + 1];
		const double du = pb - pa;
		if( du <= 0.0 )
		{
			continue;
		}
		const double um = 0.5 * ( pa + pb );
		const double mm = mm0 + dm * um;
		const double Sm = ( fr != NULL ) ? ML_S( fr->s0 + fr->qn * um, fr->rho ) : 0.0;
		const double xm = A * Sm + l0 + l1 * um;
		// M1c: the modulation's dome term ( the rim over the dome's height )
		const bool domeM = mS != 0.0 && fr != NULL;
		double IS = 0.0, E = 0.0, J1 = 0.0;
		if( domeM )
		{
			ML_IntSqrt( *fr, pa, pb, IS, E, J1 );
		}
		const double full = domeM ? ML_Max( du * mm + mS * IS, 0.0 ) : du * mm;
		double part;
		if( ( w <= 0.0 ) ? ( xm > 0.0 ) : ( xm >= 0.5 * w ) )
		{
			part = full;
		}
		else if( w <= 0.0 || xm <= -0.5 * w )
		{
			part = 0.0;
		}
		else
		{
			if( fr != NULL && A != 0.0 && !domeM )
			{
				ML_IntSqrt( *fr, pa, pb, IS, E, J1 );
			}
			part = ( mm * ( xm * du + A * E ) + dm * ( A * J1 + l1 * du * du * du / 12.0 ) ) / w + 0.5 * full;
			if( domeM )
			{
				part += mS * ( xm * IS + A * ML_IntS2( *fr, pa, pb, IS, E ) + l1 * J1 ) / w;
			}
			part = ML_Min( ML_Max( part, 0.0 ), full );
		}
		acc += part;
	}
	return acc;
}

/*
====================
mediaLayerStep_t, ML_StepIntegral ( M1c )

One step of a layer as its source hands it to the integral: on the step's t in [ 0, 1 ] each surface's height less the
ray's is A S( t ) + l0 + l1 t ( fr NULL: linear surfaces ), the modulation m0 + dm t. A chart fills it in ML_ChartStep;
another source of heights ( the world field's cells ) fills the same struct and calls ML_StepIntegral. The integral:
the tear c - f = ( Ac - Af ) S + g0 + g1 t cut at its roots; on each piece where it is positive the ceiling's and the
floor's ramp integrals are taken apart and the difference clamped at 0.
====================
*/
struct mediaLayerStep_t
{
	mediaLayerLine_t	frame;
	bool				curved;		// frame holds the step's plan line ( else the surfaces are linear )
	double				Ac;
	double				Af;
	double				lc0;
	double				lc1;
	double				lf0;
	double				lf1;
	double				m0;
	double				dm;
	double				mS;			// M1c: the modulation's dome term ( 0 but in a dome's rim band )
	double				tail;		// WP-B1: a flat ceiling's tail ( a box's; 0 none ): above the ceiling the fog thins as exp( x / tail )
};

/*
====================
ML_TailIntegral ( WP-B1 )

The integral over [ ua, ub ] of m( t ) R( x( t ) ), x = l0 + l1 t the ceiling over the ray, m = mm0 + dm t, R( x ) = 1 for
x >= 0 and exp( x / tail ) above the ceiling: the GPU's MediaLayerTailIntegral in double ( the same cut at x = 0 and the same
closed form on a piece above it, written with the piece's largest factor ), the series below |z| = 0.01 where double's form
would cancel.
====================
*/
static double ML_TailIntegral( const double l0, const double l1, const double tail, const double ua, const double ub, const double mm0, const double dm )
{
	// cut at the top ( x = 0 ) and at the tail's end ( x = -5.54 tail, 1/255 left: nothing past it, as the GPU's field core )
	const double root = ( l1 != 0.0 ) ? -l0 / l1 : ub;
	const double rootEnd = ( l1 != 0.0 ) ? ( -5.54 * tail - l0 ) / l1 : ub;
	const double c0 = ( root > ua && root < ub ) ? root : ub;
	const double c1 = ( rootEnd > ua && rootEnd < ub ) ? rootEnd : ub;
	const double cuts[2] = { ML_Min( c0, c1 ), ML_Max( c0, c1 ) };
	double acc = 0.0;
	double pa = ua;
	for( int i = 0; i < 3; i++ )
	{
		const double pb = ( i < 2 ) ? cuts[i] : ub;
		const double du = pb - pa;
		if( du > 0.0 )
		{
			const double um = 0.5 * ( pa + pb );
			const double mm = mm0 + dm * um;
			const double xm = l0 + l1 * um;
			double part = du * mm;
			if( xm < -5.54 * tail )
			{
				part = 0.0;
			}
			else if( xm < 0.0 )
			{
				const double z = 0.5 * l1 * du / tail;
				const double az = fabs( z );
				double s0, s1;
				if( az > 0.01 )
				{
					s0 = -expm1( -2.0 * az ) / ( 2.0 * az );
					s1 = ( ( z > 0.0 ) ? 1.0 : -1.0 ) * ( 0.5 * ( 2.0 + expm1( -2.0 * az ) ) - s0 ) / az;
				}
				else
				{
					s0 = 1.0 - az * ( 1.0 - az * ( ( 2.0 / 3.0 ) - az * ( ( 1.0 / 3.0 ) - az * ( ( 2.0 / 15.0 ) - az * ( 2.0 / 45.0 ) ) ) ) );
					s1 = z * ( ( 1.0 / 3.0 ) - az * ( ( 1.0 / 3.0 ) - az * ( ( 1.0 / 5.0 ) - az * ( ( 4.0 / 45.0 ) - az * ( 2.0 / 63.0 ) ) ) ) );
				}
				const double top = ML_Min( ML_Max( l0 + l1 * pa, l0 + l1 * pb ), 0.0 ) / tail;
				part = ML_Min( ML_Max( exp( top ) * du * ( mm * s0 + dm * 0.5 * du * s1 ), 0.0 ), ML_Max( du * mm, 0.0 ) );
			}
			acc += part;
			pa = pb;
		}
	}
	return acc;
}

static double ML_StepIntegral( const mediaLayerStep_t& st, const double w )
{
	const mediaLayerLine_t* fr = st.curved ? &st.frame : NULL;
	const double Ac = st.Ac;
	const double Af = st.Af;
	const double g0 = st.lc0 - st.lf0;
	const double g1 = st.lc1 - st.lf1;
	double cuts[ML_MAX_CUTS];
	int numCuts = 0;
	cuts[numCuts++] = 0.0;
	cuts[numCuts++] = 1.0;
	if( fr == NULL )
	{
		if( g1 != 0.0 && -g0 / g1 > 0.0 && -g0 / g1 < 1.0 )
		{
			cuts[numCuts++] = -g0 / g1;
		}
	}
	else
	{
		ML_SqrtLineRoots( Ac - Af, -g0, -g1, *fr, cuts, numCuts, ML_MAX_CUTS );
	}
	numCuts = ML_SortUnique( cuts, numCuts );
	double acc = 0.0;
	for( int k = 0; k < numCuts - 1; k++ )
	{
		const double ua = cuts[k];
		const double ub = cuts[k + 1];
		if( ub <= ua )
		{
			continue;
		}
		const double um = 0.5 * ( ua + ub );
		const double Sm = ( fr != NULL ) ? ML_S( fr->s0 + fr->qn * um, fr->rho ) : 0.0;
		if( ( Ac - Af ) * Sm + g0 + g1 * um <= 0.0 )
		{
			continue;	// torn, or no thickness
		}
		// WP-B1: a flat ceiling with a tail takes the tail's closed form ( the GPU's: no softness on that side )
		const double ceiling = ( st.tail > 0.0 && Ac == 0.0 ) ? ML_TailIntegral( st.lc0, st.lc1, st.tail, ua, ub, st.m0, st.dm ) : ML_RampIntegral( Ac, st.lc0, st.lc1, w, fr, ua, ub, st.m0, st.dm, st.mS );
		const double piece = ceiling - ML_RampIntegral( Af, st.lf0, st.lf1, w, fr, ua, ub, st.m0, st.dm, st.mS );
		acc += ML_Max( piece, 0.0 );
	}
	return acc;
}

/*
====================
ML_ThicknessAt, ML_ChartStep ( M1c )

The thickness scale at a plan point ( today the caller's one number; the seam of a departure sheet ). The chart source's
step from pa to pb: each surface as A S( t ) + a linear part through its value at the step's ends, written without A S so
nothing cancels; in zone 2 ( the shape thinner than the noise's reach ) the noise scales with the thickness, so A takes the
ends' mean noise. A step whose plan point does not move has linear surfaces. A scale other than 1 scales c - f about the
layer's anchor: the dome term at the mean scale, the linear parts through the ends' scaled values.
====================
*/
static double ML_GameDeparture( const mediaLayerCore_t& L, const double x, const double y )
{
	return 0.0;		// M1c: the game's departure ( the unified design's 3.8 ), empty until the physics build
}

static double ML_ThicknessAt( const mediaLayerCore_t& L, const double x, const double y, const double scale )
{
	return scale + ML_GameDeparture( L, x, y );
}

static void ML_ChartStep( const mediaLayerCore_t& L, const double pa[3], const double pb[3], const double dseg[3],
						  const double fs[2], const double cs[2], const double ms[2], const double ns[2], const double ss[2], mediaLayerStep_t& st )
{
	const double dz = dseg[2];
	const double top = L.edgeTop;
	const double bottom = L.edgeBottom;
	const double An = top + bottom;
	const double la = L.layerBottom;
	const double lb = L.layerTop;
	mediaLayerRegion_t reg;
	ML_Region( L, 0.5 * ( pa[0] + pb[0] ), reg );
	const double P0[2] = { ( pa[0] - reg.cx ) * reg.ix, pa[1] * reg.iy };
	const double Q[2] = { dseg[0] * reg.ix, dseg[1] * reg.iy };
	st.Ac = 0.0;
	st.Af = 0.0;
	st.curved = false;
	st.m0 = ms[0];
	st.dm = ms[1] - ms[0];
	st.mS = 0.0;
	st.tail = ( L.shape == MEDIA_SHAPE_BOX ) ? L.tail : 0.0;		// WP-B1
	if( Q[0] * Q[0] + Q[1] * Q[1] < 1e-20 )
	{
		st.lc0 = cs[0] - pa[2];
		st.lc1 = ( cs[1] - cs[0] ) - dz;
		st.lf0 = fs[0] - pa[2];
		st.lf1 = ( fs[1] - fs[0] ) - dz;
		if( ML_RimByHeight( L ) )
		{
			// M1c: a step whose plan point does not move: the dome's fade at that point
			const double fade = ML_Clamp( ML_ShapeCeiling( L, pa[0], pa[1] ) / L.rim, 0.0, 1.0 );
			st.m0 *= fade;
			st.dm *= fade;
		}
		return;
	}
	ML_LineFrame( P0, Q, st.frame );
	st.curved = true;
	const mediaLayerLine_t& frame = st.frame;
	const double S0 = ML_S( frame.s0, frame.rho );
	const double S1 = ML_S( frame.s0 + frame.qn, frame.rho );
	const double Sj[2] = { S0, S1 };
	const bool zone2 = An > 0.0 && 2.0 * ( reg.h0 + reg.ezp * ML_S( frame.s0 + 0.5 * frame.qn, frame.rho ) ) < An;
	double Lc[2], Lf[2];
	if( zone2 )
	{
		const double nbar = 0.5 * ( ns[0] + ns[1] );
		const double kc = 2.0 * top / An;
		const double kf = 2.0 * bottom / An;
		st.Ac = reg.ezp * ( ( 2.0 * lb - 1.0 ) + kc * nbar );
		st.Af = reg.ezp * ( ( 2.0 * la - 1.0 ) - kf * nbar );
		for( int j = 0; j < 2; j++ )
		{
			const double nj = ns[j];
			Lc[j] = reg.h0 * ( ( 2.0 * lb - 1.0 ) + kc * nj ) + reg.ezp * Sj[j] * kc * ( nj - nbar );
			Lf[j] = reg.h0 * ( ( 2.0 * la - 1.0 ) - kf * nj ) - reg.ezp * Sj[j] * kf * ( nj - nbar );
		}
	}
	else
	{
		st.Ac = reg.ezp * ( 2.0 * lb - 1.0 );
		st.Af = reg.ezp * ( 2.0 * la - 1.0 );
		for( int j = 0; j < 2; j++ )
		{
			Lc[j] = reg.h0 * ( 2.0 * lb - 1.0 ) + top * ns[j];
			Lf[j] = reg.h0 * ( 2.0 * la - 1.0 ) - bottom * ns[j];
		}
	}
	if( ss[0] != 1.0 || ss[1] != 1.0 )
	{
		const double sbar = 0.5 * ( ss[0] + ss[1] );
		const double dA = st.Ac - st.Af;
		for( int j = 0; j < 2; j++ )
		{
			if( L.anchor < 0.5 )
			{
				Lc[j] = Lf[j] + ss[j] * ( Lc[j] - Lf[j] ) + Sj[j] * ( ss[j] - sbar ) * dA;
			}
			else
			{
				Lf[j] = Lc[j] - ss[j] * ( Lc[j] - Lf[j] ) - Sj[j] * ( ss[j] - sbar ) * dA;
			}
		}
		if( L.anchor < 0.5 )
		{
			st.Ac = st.Af + sbar * dA;
		}
		else
		{
			st.Af = st.Ac - sbar * dA;
		}
	}
	st.lc0 = Lc[0] - pa[2];
	st.lc1 = ( Lc[1] - Lc[0] ) - dz;
	st.lf0 = Lf[0] - pa[2];
	st.lf1 = ( Lf[1] - Lf[0] ) - dz;
	if( ML_RimByHeight( L ) && reg.h0 + reg.ezp * ML_S( frame.s0 + 0.5 * frame.qn, frame.rho ) < L.rim )
	{
		// M1c: the rim over the dome's height, in its band: m = c0 / rim times the other modulation ( media_layers.inc.hlsl )
		const double rim = L.rim;
		const double mbar = 0.5 * ( ms[0] + ms[1] );
		double lin[2];
		for( int j = 0; j < 2; j++ )
		{
			lin[j] = ( reg.h0 / rim ) * ms[j] + ( reg.ezp / rim ) * Sj[j] * ( ms[j] - mbar );
		}
		st.mS = ( reg.ezp / rim ) * mbar;
		st.m0 = lin[0];
		st.dm = lin[1] - lin[0];
	}
}

/*
====================
R_MediaLayerOpticalDepth
====================
*/
double R_MediaLayerOpticalDepth( const mediaLayerCore_t& layer, const double p0[3], const double p1[3], const int maxSteps,
								 const double footprintH, const double footprintV, int* stepsOut, double* edgeCutOut, double* interiorCutOut,
								 const double thicknessScale )
{
	const mediaLayerCore_t& L = layer;
	mediaLayerWork_t W;
	W.core = &layer;
	W.softness = ( footprintV > 0.0 ) ? sqrt( L.softness * L.softness + footprintV * footprintV ) : L.softness;
	W.edgeCut = 0.0;
	W.interiorCut = 0.0;
	if( stepsOut != NULL )
	{
		*stepsOut = -1;
	}
	if( edgeCutOut != NULL )
	{
		*edgeCutOut = 0.0;
	}
	if( interiorCutOut != NULL )
	{
		*interiorCutOut = 0.0;
	}
	if( L.layerTop <= L.layerBottom && L.edgeTop == 0.0 && L.edgeBottom == 0.0 )
	{
		return 0.0;		// no thickness, and no noise to give it one
	}

	// clip to the layer's height range ( the shape's box grown by the noise's reach and half the softness ), then to its outline
	double reach = 0.5 * ML_Max( L.edgeTop, L.edgeBottom ) * ( 1.0 + 2.0 * fabs( L.noiseBias ) ) + 0.5 * W.softness + 1e-3;
	if( thicknessScale > 1.0 )
	{
		reach += ( thicknessScale - 1.0 ) * ( 2.0 * L.extents[2] + L.edgeTop + L.edgeBottom );	// M1c: a layer thickened past its shape
	}
	if( L.shape == MEDIA_SHAPE_BOX )
	{
		reach += 5.54 * L.tail;		// WP-B1: a box's tail reaches 5.54 tails above its ceiling ( 1/255 left ), as the GPU's look core
	}
	const double lo[3] = { -L.extents[0], -L.extents[1], -L.extents[2] - reach };
	const double hi[3] = { L.extents[0], L.extents[1], L.extents[2] + reach };
	double t0, t1;
	if( !ML_ClipSegment( p0, p1, lo, hi, t0, t1 ) )
	{
		return 0.0;
	}
	const double d[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
	const double a0[3] = { p0[0] + t0 * d[0], p0[1] + t0 * d[1], p0[2] + t0 * d[2] };
	const double b0[3] = { p0[0] + t1 * d[0], p0[1] + t1 * d[1], p0[2] + t1 * d[2] };
	double s0, s1;
	if( !ML_PlanClip( L, a0, b0, s0, s1 ) )
	{
		return 0.0;
	}
	const double a[3] = { a0[0] + s0 * ( b0[0] - a0[0] ), a0[1] + s0 * ( b0[1] - a0[1] ), a0[2] + s0 * ( b0[2] - a0[2] ) };
	const double b[3] = { a0[0] + s1 * ( b0[0] - a0[0] ), a0[1] + s1 * ( b0[1] - a0[1] ), a0[2] + s1 * ( b0[2] - a0[2] ) };
	const double seg[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
	const double plan = hypot( seg[0], seg[1] );

	int N = 1;
	ML_StepPlan( W, plan, ( int )ML_Min( maxSteps, ML_MAX_STEPS ), footprintH, N );
	if( stepsOut != NULL )
	{
		*stepsOut = N;
	}
	if( edgeCutOut != NULL )
	{
		*edgeCutOut = W.edgeCut;
	}
	if( interiorCutOut != NULL )
	{
		*interiorCutOut = W.interiorCut;
	}

	// the step ends: N even steps and the knots
	double ts[ML_MAX_STEPS + 1 + ML_MAX_KNOTS];
	int numTs = 0;
	for( int i = 0; i < N; i++ )
	{
		ts[numTs++] = ( double )i / ( double )N;
	}
	ts[numTs++] = 1.0;
	int numKnots = 0;
	ML_PlanKnots( L, a, b, &ts[numTs], numKnots );
	numTs = ML_SortUnique( ts, numTs + numKnots );

	double pts[ML_MAX_STEPS + 1 + ML_MAX_KNOTS][3];
	double fs[ML_MAX_STEPS + 1 + ML_MAX_KNOTS];
	double cs[ML_MAX_STEPS + 1 + ML_MAX_KNOTS];
	double ms[ML_MAX_STEPS + 1 + ML_MAX_KNOTS];
	double ns[ML_MAX_STEPS + 1 + ML_MAX_KNOTS];
	double ss[ML_MAX_STEPS + 1 + ML_MAX_KNOTS];
	for( int i = 0; i < numTs; i++ )
	{
		for( int k = 0; k < 3; k++ )
		{
			pts[i][k] = a[k] + ts[i] * seg[k];
		}
		ss[i] = ML_ThicknessAt( L, pts[i][0], pts[i][1], thicknessScale );
		ML_LayerAt( W, pts[i][0], pts[i][1], ss[i], fs[i], cs[i], ms[i], ns[i] );
	}

	const double seglen = sqrt( seg[0] * seg[0] + seg[1] * seg[1] + seg[2] * seg[2] );
	const double w = W.softness;
	double total = 0.0;
	for( int i = 0; i < numTs - 1; i++ )
	{
		if( ms[i] <= 0.0 && ms[i + 1] <= 0.0 )
		{
			continue;
		}
		// the step's vector from ts, not pb - pa, which cancels on a short step far from the centre
		const double dseg[3] = { ( ts[i + 1] - ts[i] ) * seg[0], ( ts[i + 1] - ts[i] ) * seg[1], ( ts[i + 1] - ts[i] ) * seg[2] };
		mediaLayerStep_t st;
		ML_ChartStep( L, pts[i], pts[i + 1], dseg, &fs[i], &cs[i], &ms[i], &ns[i], &ss[i], st );
		total += L.density * seglen * ( ts[i + 1] - ts[i] ) * ML_StepIntegral( st, w );
	}
	return total;
}

/*
====================
R_MediaLayerDensityAt ( WP-B1 )
====================
*/
double R_MediaLayerDensityAt( const mediaLayerCore_t& layer, const double p[3] )
{
	const mediaLayerCore_t& L = layer;
	if( fabs( p[0] ) > L.extents[0] || fabs( p[1] ) > L.extents[1] || ML_PlanInset( L, p[0], p[1] ) < 0.0 )
	{
		return 0.0;
	}
	mediaLayerWork_t W;
	W.core = &layer;
	W.softness = L.softness;
	W.edgeCut = 0.0;
	W.interiorCut = 0.0;
	double f, c, m, n;
	ML_LayerAt( W, p[0], p[1], 1.0, f, c, m, n );
	auto ramp = []( const double x, const double w )
	{
		return ( w > 0.0 ) ? ML_Clamp( x / w + 0.5, 0.0, 1.0 ) : ( ( x > 0.0 ) ? 1.0 : 0.0 );
	};
	const double x = c - p[2];
	const double tail = ( L.shape == MEDIA_SHAPE_BOX ) ? L.tail : 0.0;
	const double ceiling = ( tail > 0.0 ) ? ( ( x >= 0.0 ) ? 1.0 : ( ( x >= -5.54 * tail ) ? exp( x / tail ) : 0.0 ) ) : ramp( x, W.softness );
	return L.density * m * ML_Max( ceiling - ramp( f - p[2], W.softness ), 0.0 );
}

/*
====================
R_MediaLayerSlabDepth ( lane L S1, the second review's Proposal 1 ( a ) )

The GPU's MediaLayerSlabDepth in double ( media_layers.inc.hlsl ): the optical depth of a box layer at its mean shape with no penumbra,
rim or density slot, its edge noise a line along the segment ( n( t ) = clamp( noise0 + noise1 t, 0, 1 ); 0.5, 0 is the mean shape,
a tilted line the billows' tangent plane ), in closed form: the segment clipped to the layer's height range as the core clips it, cut
where the noise line meets 0 and 1; on each piece the ceiling's integral ( its tail, or its softness ramp ) less the floor's ( its ramp ),
each cut at its kinks, clamped at 0 where the slab has a thickness at the piece's middle. reachRoot: the GPU's look1.z ( the edge noise's
amount times the root of the thickness share ); the twin's core has no such key and takes 0. mediaLayersTest checks it against the
twin's core ( the mean shape ), against a brute force ( a tilted line ) and against the GPU's
====================
*/
static double ML_SlabEdge( const double l0, const double l1, const double w, const double tail )
{
	const double kink0 = ( tail > 0.0 ) ? -5.54 * tail : -0.5 * w;
	const double kink1 = ( tail > 0.0 ) ? 0.0 : 0.5 * w;
	double r[2] = { 1.0, 1.0 };
	if( l1 != 0.0 )
	{
		const double k0 = ( kink0 - l0 ) / l1;
		const double k1 = ( kink1 - l0 ) / l1;
		r[0] = ML_Clamp( ML_Min( k0, k1 ), 0.0, 1.0 );
		r[1] = ML_Clamp( ML_Max( k0, k1 ), 0.0, 1.0 );
	}
	double acc = 0.0;
	double pa = 0.0;
	for( int i = 0; i < 3; i++ )
	{
		const double pb = ( i < 2 ) ? r[i] : 1.0;
		const double du = pb - pa;
		if( du > 0.0 )
		{
			const double xm = l0 + l1 * ( 0.5 * ( pa + pb ) );
			double part;
			if( tail > 0.0 )
			{
				part = du;
				if( xm < -5.54 * tail )
				{
					part = 0.0;
				}
				else if( xm < 0.0 )
				{
					// exp( x / tail ) over the piece: exp( xm / tail ) du sinh( z ) / z, z = l1 du / ( 2 tail ), written from the higher end
					const double az = fabs( 0.5 * l1 * du / tail );
					const double s0 = ( az > 0.0 ) ? -expm1( -2.0 * az ) / ( 2.0 * az ) : 1.0;
					const double top = ML_Min( ML_Max( l0 + l1 * pa, l0 + l1 * pb ), 0.0 ) / tail;
					part = ML_Clamp( exp( top ) * du * s0, 0.0, du );
				}
			}
			else
			{
				part = ( w > 0.0 ) ? du * ML_Clamp( xm / w + 0.5, 0.0, 1.0 ) : ( ( xm > 0.0 ) ? du : 0.0 );
			}
			acc += part;
			pa = pb;
		}
	}
	return acc;
}

double R_MediaLayerSlabDepth( const mediaLayerCore_t& L, const double p0[3], const double p1[3], const double w, const double tail,
							  const double reachRoot, const double noise0, const double noise1 )
{
	if( L.layerTop <= L.layerBottom && L.edgeTop == 0.0 && L.edgeBottom == 0.0 )
	{
		return 0.0;
	}
	const double reach = 0.5 * ML_Max( L.edgeTop, L.edgeBottom ) * ( 1.0 + 2.0 * fabs( L.noiseBias ) ) + 0.5 * w + 1e-3 + 5.54 * tail;
	const double lo[3] = { -L.extents[0], -L.extents[1], -L.extents[2] - reach };
	const double hi[3] = { L.extents[0], L.extents[1], L.extents[2] + reach };
	double t0, t1;
	if( !ML_ClipSegment( p0, p1, lo, hi, t0, t1 ) )
	{
		return 0.0;
	}
	double a[3], seg[3];
	for( int k = 0; k < 3; k++ )
	{
		a[k] = p0[k] + t0 * ( p1[k] - p0[k] );
		seg[k] = ( p0[k] + t1 * ( p1[k] - p0[k] ) ) - a[k];
	}
	const double c0 = L.extents[2];
	const double span = 2.0 * c0;
	const double cBase = -c0 + L.layerTop * span;
	const double fBase = -c0 + L.layerBottom * span;
	double q = 0.0;
	if( L.edgeTop != 0.0 || L.edgeBottom != 0.0 )
	{
		const double share = ML_Clamp( span / ( L.edgeTop + L.edgeBottom ), 0.0, 1.0 );
		q = ( reachRoot > 0.5 ) ? sqrt( share ) : share;
	}
	const double nA = noise0 + noise1 * t0;
	const double dn = noise1 * ( t1 - t0 );
	if( dn == 0.0 )
	{
		// a level noise line: one piece of constant thickness ( the GPU's fast path )
		const double n = ML_Clamp( nA, 0.0, 1.0 ) - 0.5 + L.noiseBias;
		const double c = cBase + L.edgeTop * q * n;
		const double f = fBase - L.edgeBottom * q * n;
		if( c - f <= 0.0 )
		{
			return 0.0;
		}
		const double ic = ML_SlabEdge( c - a[2], -seg[2], w, tail );
		const double jf = ML_SlabEdge( f - a[2], -seg[2], w, 0.0 );
		return L.density * sqrt( seg[0] * seg[0] + seg[1] * seg[1] + seg[2] * seg[2] ) * ML_Max( ic - jf, 0.0 );
	}
	double cuts[2] = { 1.0, 1.0 };
	if( dn != 0.0 )
	{
		const double k0 = ( 0.0 - nA ) / dn;
		const double k1 = ( 1.0 - nA ) / dn;
		cuts[0] = ML_Clamp( ML_Min( k0, k1 ), 0.0, 1.0 );
		cuts[1] = ML_Clamp( ML_Max( k0, k1 ), 0.0, 1.0 );
	}
	double acc = 0.0;
	double u0 = 0.0;
	for( int i = 0; i < 3; i++ )
	{
		const double u1 = ( i < 2 ) ? cuts[i] : 1.0;
		if( u1 > u0 )
		{
			const double na = ML_Clamp( nA + dn * u0, 0.0, 1.0 ) - 0.5 + L.noiseBias;
			const double nb = ML_Clamp( nA + dn * u1, 0.0, 1.0 ) - 0.5 + L.noiseBias;
			double ca = cBase + L.edgeTop * q * na;
			double cb = cBase + L.edgeTop * q * nb;
			double fa = fBase - L.edgeBottom * q * na;
			double fb = fBase - L.edgeBottom * q * nb;
			// the tear, as the GPU's: the part of the piece where c > f ( c - f linear here )
			const double ga = ca - fa;
			const double gb = cb - fb;
			double ua = u0, ub = u1;
			if( ga > 0.0 || gb > 0.0 )
			{
				if( ga < 0.0 || gb < 0.0 )
				{
					const double sTear = ga / ( ga - gb );
					const double uTear = ML_Clamp( u0 + ( u1 - u0 ) * sTear, u0, u1 );
					const double cTear = ca + ( cb - ca ) * sTear;
					const double fTear = fa + ( fb - fa ) * sTear;
					if( ga <= 0.0 )
					{
						ua = uTear;
						ca = cTear;
						fa = fTear;
					}
					else
					{
						ub = uTear;
						cb = cTear;
						fb = fTear;
					}
				}
				if( ub > ua )
				{
					const double dz = seg[2] * ( ub - ua );
					const double z0 = a[2] + seg[2] * ua;
					const double ic = ML_SlabEdge( ca - z0, ( cb - ca ) - dz, w, tail );
					const double jf = ML_SlabEdge( fa - z0, ( fb - fa ) - dz, w, 0.0 );
					acc += ( ub - ua ) * ML_Max( ic - jf, 0.0 );
				}
			}
			u0 = u1;
		}
	}
	return L.density * sqrt( seg[0] * seg[0] + seg[1] * seg[1] + seg[2] * seg[2] ) * acc;
}

/*
====================
R_MediaTopNoiseGrad, R_MediaBillow* ( lane L B2, the billows rebuilt; the owner's ruling 37 )

The GPU's form in double: the map's texel ( MediaSlotNoiseGrad: froxel_billow_map.cs.hlsl ) and the self-shadow's billows on a plain slab
( media_layers.inc.hlsl MediaBillowShare, MediaBillowCross, MediaBillowFade, MediaBillowSlabDepth ): the plane where the segment crosses the
mean top, weighted against the flat top by the segment's plan run across the relief band ( the S1 review's exitF ). mediaLayersTest's billow
section holds the GPU's against these, and these against their own contracts ( the crossing on the mean top, the weight against the
elevation, the skip outside the top's reach exact, the blend exact ); the closed form they call is held against a brute force by its slab
section.
====================
*/
void R_MediaTopNoiseGrad( const double kind[4], const double shape[4], const double qx, const double qy, const uint32 seed, const double width,
						  double& n, double& gx, double& gy )
{
	bool valid;
	ML_SlotNoiseGrad( kind, shape, qx, qy, seed, width, n, gx, gy, valid );
}

static double ML_BillowShare( const mediaLayerCore_t& L, const double reachRoot )
{
	if( L.edgeTop == 0.0 && L.edgeBottom == 0.0 )
	{
		return 0.0;
	}
	const double share = ML_Clamp( 2.0 * L.extents[2] / ( L.edgeTop + L.edgeBottom ), 0.0, 1.0 );
	return ( reachRoot > 0.5 ) ? sqrt( share ) : share;
}

static double ML_BillowMeanTop( const mediaLayerCore_t& L, const double reachRoot )
{
	return -L.extents[2] + L.layerTop * 2.0 * L.extents[2] + L.edgeTop * ML_BillowShare( L, reachRoot ) * L.noiseBias;
}

double R_MediaBillowCross( const mediaLayerCore_t& L, const double a[3], const double b[3], const double reachRoot )
{
	const double dz = b[2] - a[2];
	return ( dz != 0.0 ) ? ML_Clamp( ( ML_BillowMeanTop( L, reachRoot ) - a[2] ) / dz, 0.0, 1.0 ) : 0.0;
}

bool R_MediaBillowOutside( const mediaLayerCore_t& L, const double a[3], const double b[3], const double reachRoot, const double tail )
{
	const double cMean = ML_BillowMeanTop( L, reachRoot );
	const double reach = 0.5 * L.edgeTop * ML_BillowShare( L, reachRoot );
	const double below = cMean - reach - ( ( tail > 0.0 ) ? 0.0 : 0.5 * L.softness );
	const double above = cMean + reach + ( ( tail > 0.0 ) ? 5.54 * tail : 0.5 * L.softness );
	const bool noTear = cMean - reach > -L.extents[2] + L.layerBottom * 2.0 * L.extents[2];		// Neon's review: the top's lowest reach over the floor
	return ( L.edgeBottom == 0.0 && noTear && ML_Max( a[2], b[2] ) < below ) || ML_Min( a[2], b[2] ) > above;
}

double R_MediaBillowFade( const mediaLayerCore_t& L, const double seg[3], const double reachRoot, const double reliefShare, const double cell, const double tail )
{
	const double denom = fabs( seg[2] ) * cell;
	if( !( denom > 0.0 ) )
	{
		return 0.0;
	}
	const double band = ML_Max( L.edgeTop * ML_BillowShare( L, reachRoot ) * reliefShare, ( tail > 0.0 ) ? 0.5 * tail : L.softness );
	return ML_Clamp( 1.5 - 1.5 * band * sqrt( seg[0] * seg[0] + seg[1] * seg[1] ) / denom, 0.0, 1.0 );
}

double R_MediaBillowSlabDepth( const mediaLayerCore_t& L, const double p0[3], const double p1[3], const double w, const double tail,
							   const double reachRoot, const double noise0, const double noise1, const double fade )
{
	const double f = ML_Clamp( fade, 0.0, 1.0 );
	if( f <= 0.0 )
	{
		return R_MediaLayerSlabDepth( L, p0, p1, w, tail, reachRoot, 0.5, 0.0 );
	}
	const double tilted = R_MediaLayerSlabDepth( L, p0, p1, w, tail, reachRoot, noise0, noise1 );
	if( f >= 1.0 )
	{
		return tilted;
	}
	const double level = R_MediaLayerSlabDepth( L, p0, p1, w, tail, reachRoot, 0.5, 0.0 );
	return ( 1.0 - f ) * level + f * tilted;
}

/*
===============================================================================

	mediaLayersTest: the CPU twin against the model's table, and the GPU test kernel against the CPU twin

===============================================================================
*/

static void ML_CaseLayer( const double* row, mediaLayerCore_t& L )
{
	L.shape = ( int )row[0];
	L.extents[0] = row[1];
	L.extents[1] = row[2];
	L.extents[2] = row[3];
	L.layerBottom = row[4];
	L.layerTop = row[5];
	L.density = row[6];
	L.softness = row[7];
	L.edgeTop = row[8];
	L.edgeBottom = row[9];
	L.noiseFreq = row[10];
	L.noiseSeed = row[11];
	L.noiseBias = row[12];
	L.rim = row[13];
	L.interior = row[14];
	L.interiorFreq = row[15];
	L.element = 0;
	L.anchor = 0.0;
	L.rimForm = 0.0;
	for( int i = 0; i < 4; i++ )
	{
		L.noise3[i] = L.noise1[i] = L.shape1[i] = L.noise2[i] = L.shape2[i] = 0.0;
	}
	L.noise3[0] = MEDIA_NOISE_TEST;		// the model's stand-in, edge and interior
	L.noise1[0] = MEDIA_NOISE_TEST;
}

// the test kernel's case: media_layers_test.cs.hlsl's mediaLayerTestCase_t, thirteen float4s ( M1c: the layer's new lanes )
struct mediaLayerTestCaseGPU_t
{
	float	shape[4];		// kind, half extents
	float	span[4];		// layerBottom, layerTop, density, softness
	float	edge[4];		// edgeTop, edgeBottom, noiseFreq, noiseSeed
	float	edge2[4];		// noiseBias, rim, interior, interiorFreq
	float	from[4];		// p0, maxSteps
	float	to[4];			// p1, footprintH
	float	footprint[4];	// footprintV
	float	info[4];		// M1c: element, anchor, rim form, 0
	float	noise3[4];
	float	noise1[4];
	float	shape1[4];
	float	noise2[4];
	float	shape2[4];
};
compile_time_assert( sizeof( mediaLayerTestCaseGPU_t ) == 208 );

// M1c: one case of the GPU test: a layer and a segment
struct mediaLayerCase_t
{
	mediaLayerCore_t	L;
	double				from[3];
	double				to[3];
	int					maxSteps;
	double				footprintH;
	double				footprintV;
};

static void ML_CaseFromRow( const double* row, mediaLayerCase_t& c )
{
	ML_CaseLayer( row, c.L );
	for( int k = 0; k < 3; k++ )
	{
		c.from[k] = row[16 + k];
		c.to[k] = row[19 + k];
	}
	c.maxSteps = ( int )row[22];
	c.footprintH = row[23];
	c.footprintV = row[24];
}

static double ML_F( const double x )
{
	return ( double )( float )x;
}

// the case with every number rounded to float, as the GPU takes it
static void ML_RoundCase( mediaLayerCase_t& c )
{
	mediaLayerCore_t& L = c.L;
	for( int k = 0; k < 3; k++ )
	{
		L.extents[k] = ML_F( L.extents[k] );
		c.from[k] = ML_F( c.from[k] );
		c.to[k] = ML_F( c.to[k] );
	}
	double* fields[] = { &L.layerBottom, &L.layerTop, &L.density, &L.softness, &L.edgeTop, &L.edgeBottom, &L.noiseFreq, &L.noiseSeed,
						 &L.noiseBias, &L.rim, &L.interior, &L.interiorFreq, &L.anchor, &L.rimForm, &c.footprintH, &c.footprintV
					   };
	for( int k = 0; k < ( int )( sizeof( fields ) / sizeof( fields[0] ) ); k++ )
	{
		*fields[k] = ML_F( *fields[k] );
	}
	for( int k = 0; k < 4; k++ )
	{
		L.noise3[k] = ML_F( L.noise3[k] );
		L.noise1[k] = ML_F( L.noise1[k] );
		L.shape1[k] = ML_F( L.shape1[k] );
		L.noise2[k] = ML_F( L.noise2[k] );
		L.shape2[k] = ML_F( L.shape2[k] );
	}
}

static void ML_CaseToGPU( const mediaLayerCase_t& c, mediaLayerTestCaseGPU_t& g )
{
	const mediaLayerCore_t& L = c.L;
	memset( &g, 0, sizeof( g ) );
	g.shape[0] = ( float )L.shape;
	for( int k = 0; k < 3; k++ )
	{
		g.shape[1 + k] = ( float )L.extents[k];
		g.from[k] = ( float )c.from[k];
		g.to[k] = ( float )c.to[k];
	}
	g.span[0] = ( float )L.layerBottom;
	g.span[1] = ( float )L.layerTop;
	g.span[2] = ( float )L.density;
	g.span[3] = ( float )L.softness;
	g.edge[0] = ( float )L.edgeTop;
	g.edge[1] = ( float )L.edgeBottom;
	g.edge[2] = ( float )L.noiseFreq;
	g.edge[3] = ( float )L.noiseSeed;
	g.edge2[0] = ( float )L.noiseBias;
	g.edge2[1] = ( float )L.rim;
	g.edge2[2] = ( float )L.interior;
	g.edge2[3] = ( float )L.interiorFreq;
	g.from[3] = ( float )c.maxSteps;
	g.to[3] = ( float )c.footprintH;
	g.footprint[0] = ( float )c.footprintV;
	g.info[0] = ( float )L.element;
	g.info[1] = ( float )L.anchor;
	g.info[2] = ( float )L.rimForm;
	for( int k = 0; k < 4; k++ )
	{
		g.noise3[k] = ( float )L.noise3[k];
		g.noise1[k] = ( float )L.noise1[k];
		g.shape1[k] = ( float )L.shape1[k];
		g.noise2[k] = ( float )L.noise2[k];
		g.shape2[k] = ( float )L.shape2[k];
	}
}

/*
====================
ML_MakeM1cCases

M1c: cases made here, not by the model ( the model has the stand-in noise only ): V4's 2D slots on the edge and the
density, the rim over the dome's height, every shape, sub-layers, softness, the step caps of a froxel's piece and of a
long segment. A fixed seed: the same cases every run. exact: the cases that are exact in closed form ( the rim over the
dome's height and no noise ), against the brute force at 1e-3; the others at 0.02 ( the step rule's tolerance ).
====================
*/
static void ML_MakeM1cCases( idList<mediaLayerCase_t>& out, idList<bool>& exact )
{
	idRandom rnd( 1202 );
	for( int i = 0; i < 160; i++ )
	{
		mediaLayerCase_t c;
		memset( &c, 0, sizeof( c ) );
		mediaLayerCore_t& L = c.L;
		L.shape = ( i % 4 == 0 ) ? MEDIA_SHAPE_BOX : ( ( i % 4 == 1 ) ? MEDIA_SHAPE_ELLIPSOID : ( ( i % 4 == 2 ) ? MEDIA_SHAPE_CAPSULE_X : MEDIA_SHAPE_CAPSULE_Z ) );
		const double r = 40.0 + 200.0 * rnd.RandomFloat();
		L.extents[0] = r * ( 1.0 + rnd.RandomFloat() );
		L.extents[1] = r;
		L.extents[2] = ( L.shape == MEDIA_SHAPE_BOX ) ? 6.0 + 60.0 * rnd.RandomFloat() : r * ( 0.3 + 0.9 * rnd.RandomFloat() );
		if( L.shape == MEDIA_SHAPE_CAPSULE_X )
		{
			L.extents[2] = L.extents[1];
		}
		else if( L.shape == MEDIA_SHAPE_CAPSULE_Z )
		{
			L.extents[1] = L.extents[0] = r;
			L.extents[2] = r * ( 1.0 + rnd.RandomFloat() );
		}
		const bool sub = ( i % 5 ) == 3;
		L.layerBottom = sub ? 0.2 * rnd.RandomFloat() : 0.0;
		L.layerTop = sub ? 0.4 + 0.5 * rnd.RandomFloat() : 1.0;
		L.density = 0.01 + 0.05 * rnd.RandomFloat();
		L.softness = ( i % 3 == 0 ) ? 0.0 : 8.0 * rnd.RandomFloat();
		L.rim = ( i % 2 == 0 ) ? 4.0 + 30.0 * rnd.RandomFloat() : 0.0;
		L.rimForm = 1.0;
		L.noiseSeed = ( double )( i % 7 );
		L.noise3[1] = 1 + ( i % 4 );
		L.noise3[2] = 0.5;
		L.noise1[2] = 3;
		L.shape1[1] = 0.5;
		const bool noisy = ( i % 8 ) >= 3;
		if( noisy )
		{
			L.edgeTop = 4.0 + 16.0 * rnd.RandomFloat();
			L.edgeBottom = ( i & 1 ) ? 2.0 + 8.0 * rnd.RandomFloat() : 0.0;
			L.noiseFreq = 1.0 / ( 40.0 + 160.0 * rnd.RandomFloat() );
			L.noise3[0] = 1 + ( i % 3 );			// fBm, Worley, Perlin-Worley
			L.noise3[3] = ( i % 6 == 4 ) ? 1 : 0;
			L.noiseBias = ( i % 5 == 1 ) ? 0.1 : 0.0;
			if( i % 3 == 1 )
			{
				L.noise1[0] = 1 + ( ( i / 3 ) % 3 );
				// a multiply, or an add taking 0.6 n off ( an erode of v = 1 is 1 everywhere: Neon's review )
				L.noise1[1] = ( i % 2 ) ? MEDIA_OP_ADD : MEDIA_OP_MULTIPLY;
				L.shape1[0] = 1.0 / ( 60.0 + 200.0 * rnd.RandomFloat() );
				L.shape1[2] = -0.6;
			}
		}
		// a segment through the volume's box grown a little, or grazing the top
		const double* e = L.extents;
		double p[3], q[3];
		for( int k = 0; k < 3; k++ )
		{
			p[k] = ( rnd.RandomFloat() * 2.0 - 1.0 ) * e[k] * 1.4;
			q[k] = ( rnd.RandomFloat() * 2.0 - 1.0 ) * e[k] * 1.4;
		}
		if( i % 6 == 5 )
		{
			p[2] = q[2] = e[2] * ( 0.6 + 0.35 * rnd.RandomFloat() );		// a level ray under the dome's top
		}
		for( int k = 0; k < 3; k++ )
		{
			c.from[k] = p[k];
			c.to[k] = q[k];
		}
		c.maxSteps = ( i % 2 ) ? 4 : 16;
		c.footprintH = ( i % 2 ) ? 2.0 + 10.0 * rnd.RandomFloat() : 0.0;
		c.footprintV = ( i % 2 ) ? 1.0 + 6.0 * rnd.RandomFloat() : 0.0;
		ML_RoundCase( c );
		out.Append( c );
		exact.Append( !noisy && L.shape != MEDIA_SHAPE_BOX && !( L.shape == MEDIA_SHAPE_CAPSULE_Z && L.rim > 0.0 ) );
	}
}

/*
====================
ML_BruteForce

M1c: the optical depth by dense sampling of the same field the march integrates: the noise cut where the march cut it,
the softness widened as it widened it; the density at a point is the layer's m times the share of the blurred slab
[ f, c ] at that height ( the rim over the dome's height by c0 / rim at the point ).
====================
*/
static double ML_BruteForce( const mediaLayerCase_t& c )
{
	const mediaLayerCore_t& L = c.L;
	int steps = 0;
	double cutE = 0.0, cutI = 0.0;
	R_MediaLayerOpticalDepth( L, c.from, c.to, c.maxSteps, c.footprintH, c.footprintV, &steps, &cutE, &cutI );
	mediaLayerWork_t W;
	W.core = &L;
	W.softness = ( c.footprintV > 0.0 ) ? sqrt( L.softness * L.softness + c.footprintV * c.footprintV ) : L.softness;
	W.edgeCut = cutE;
	W.interiorCut = cutI;
	const double w = W.softness;
	const double d[3] = { c.to[0] - c.from[0], c.to[1] - c.from[1], c.to[2] - c.from[2] };
	const double len = sqrt( d[0] * d[0] + d[1] * d[1] + d[2] * d[2] );
	const int n = 100000;
	double sum = 0.0;
	for( int i = 0; i < n; i++ )
	{
		const double t = ( i + 0.5 ) / n;
		const double x = c.from[0] + t * d[0];
		const double y = c.from[1] + t * d[1];
		const double z = c.from[2] + t * d[2];
		if( ML_PlanInset( L, x, y ) <= 0.0 )
		{
			continue;
		}
		double f, cc, m, nn;
		ML_LayerAt( W, x, y, 1.0, f, cc, m, nn );
		if( ML_RimByHeight( L ) )
		{
			m *= ML_Clamp( ML_ShapeCeiling( L, x, y ) / L.rim, 0.0, 1.0 );
		}
		if( cc <= f || m <= 0.0 )
		{
			continue;
		}
		double share;
		if( w > 0.0 )
		{
			share = ML_Max( 0.0, ML_Min( z + 0.5 * w, cc ) - ML_Max( z - 0.5 * w, f ) ) / w;
		}
		else
		{
			share = ( z > f && z < cc ) ? 1.0 : 0.0;
		}
		sum += m * share;
	}
	return L.density * len * sum / n;
}


/*
====================
ML_RunGPU

Runs the test kernel over the table's cases and writes tau, the step count and the cut to out ( four floats a case ).
Cold code: its own command list, waited on, on the main thread where the backend runs ( as fogProbe ).
====================
*/
static bool ML_RunGPU( const idList<mediaLayerTestCaseGPU_t>& cases, idList<float>& out )
{
	if( deviceManager == NULL || deviceManager->GetDevice() == NULL )
	{
		common->Printf( "mediaLayersTest gpu: no device\n" );
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	idStr path;
#if ID_REVERSED_Z
	const char* dirSuffix = "_rz";
#else
	const char* dirSuffix = "";
#endif
	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 )
	{
		path.Format( "renderprogs2/dev/dxil%s/builtin/media/media_layers_test.cs.bin", dirSuffix );
	}
	else
	{
		path.Format( "renderprogs2/dev/spirv%s/builtin/media/media_layers_test.cs.bin", dirSuffix );
	}
	void* blob = NULL;
	const int blobSize = fileSystem->ReadFile( path.c_str(), &blob );
	if( blobSize <= 0 || blob == NULL )
	{
		common->Printf( "mediaLayersTest gpu: no test kernel at %s ( the ShadersDev build target writes it )\n", path.c_str() );
		return false;
	}
	const void* binary = NULL;
	size_t binarySize = 0;
	nvrhi::ShaderHandle shader;
	if( ShaderMake::FindPermutationInBlob( blob, blobSize, NULL, 0, &binary, &binarySize ) )
	{
		nvrhi::ShaderDesc shaderDesc( nvrhi::ShaderType::Compute );
		shaderDesc.debugName = "media_layers_test";
		shaderDesc.entryName = "main";
		shader = device->createShader( shaderDesc, binary, binarySize );
	}
	fileSystem->FreeFile( blob );
	if( !shader )
	{
		common->Printf( "mediaLayersTest gpu: %s did not make a shader\n", path.c_str() );
		return false;
	}

	nvrhi::BufferDesc caseDesc;
	const int numCases = cases.Num();
	caseDesc.byteSize = sizeof( mediaLayerTestCaseGPU_t ) * numCases;
	caseDesc.structStride = sizeof( mediaLayerTestCaseGPU_t );
	caseDesc.debugName = "MediaLayers test cases";
	caseDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	caseDesc.keepInitialState = true;
	nvrhi::BufferHandle caseBuffer = device->createBuffer( caseDesc );

	nvrhi::BufferDesc outDesc;
	outDesc.byteSize = 16 * numCases;
	outDesc.structStride = 16;
	outDesc.canHaveUAVs = true;
	outDesc.debugName = "MediaLayers test out";
	outDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
	outDesc.keepInitialState = true;
	nvrhi::BufferHandle outBuffer = device->createBuffer( outDesc );

	nvrhi::BufferDesc readDesc;
	readDesc.byteSize = outDesc.byteSize;
	readDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
	readDesc.debugName = "MediaLayers test readback";
	readDesc.initialState = nvrhi::ResourceStates::CopyDest;
	readDesc.keepInitialState = true;
	nvrhi::BufferHandle readBuffer = device->createBuffer( readDesc );

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 )
	};
	nvrhi::BindingLayoutHandle layout = device->createBindingLayout( layoutDesc );
	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, caseBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, outBuffer )
	};
	nvrhi::BindingSetHandle set = device->createBindingSet( setDesc, layout );
	nvrhi::ComputePipelineDesc pipelineDesc;
	pipelineDesc.bindingLayouts = { layout };
	pipelineDesc.CS = shader;
	nvrhi::ComputePipelineHandle pipeline = R_CreateComputePipelineTimed( device, pipelineDesc );
	if( !caseBuffer || !outBuffer || !readBuffer || !layout || !set || !pipeline )
	{
		common->Printf( "mediaLayersTest gpu: the device refused a buffer, the layout or the pipeline\n" );
		return false;
	}

	nvrhi::CommandListHandle commandList = device->createCommandList();
	commandList->open();
	commandList->writeBuffer( caseBuffer, cases.Ptr(), caseDesc.byteSize );
	nvrhi::ComputeState state;
	state.pipeline = pipeline;
	state.bindings = { set };
	commandList->setComputeState( state );
	commandList->dispatch( ( numCases + 63 ) / 64, 1, 1 );
	commandList->copyBuffer( readBuffer, 0, outBuffer, 0, outDesc.byteSize );
	commandList->close();
	device->executeCommandList( commandList );
	if( !device->waitForIdle() )
	{
		common->Printf( "mediaLayersTest gpu: the device was lost\n" );
		return false;
	}
	const float* data = ( const float* )device->mapBuffer( readBuffer, nvrhi::CpuAccessMode::Read );
	if( data == NULL )
	{
		common->Printf( "mediaLayersTest gpu: the readback could not be mapped\n" );
		return false;
	}
	out.SetNum( 4 * numCases );
	memcpy( out.Ptr(), data, sizeof( float ) * 4 * numCases );
	device->unmapBuffer( readBuffer );

	// let the device drop what it still tracks of this submission, so repeated runs between frames leave nothing behind
	commandList = nullptr;
	pipeline = nullptr;
	set = nullptr;
	layout = nullptr;
	readBuffer = nullptr;
	outBuffer = nullptr;
	caseBuffer = nullptr;
	shader = nullptr;
	device->runGarbageCollection();
	return true;
}

/*
====================
ML_SlabTest ( lane L S1 )

The plain slab's closed form ( R_MediaLayerSlabDepth; the GPU's MediaLayerSlabDepth, which the self-shadow takes for the blanket and a
plain box ): ( i ) the mean shape against the twin's own march ( the same integral: within 1e-9 of the larger of 1 and tau ); ( ii ) a
tilted noise line ( the billows' plane ) against a brute force of 200,000 midpoints, on slabs thick enough that the ceiling's share never
falls under the floor's ( 1e-4 ); ( iii ) the test kernel's closed form against the twin's on the same float inputs ( 1e-3 of the larger
of 1 and tau, and 1e-3 in transmittance ). A fixed seed: the same 600 cases every run. Boxes as wide as the blanket ( 262,144 ) and
small ones; tails 0 and 1 to 64, softness 0 to 24, noise amounts, biases; segments vertical, level, nearly level and any, 1 to 3,000 long
====================
*/
struct mediaSlabCase_t
{
	mediaLayerCase_t	c;
	double				tail;
	double				reachRoot;
	double				n0;
	double				n1;
};

static void ML_MakeSlabCases( idList<mediaSlabCase_t>& out )
{
	idRandom rnd( 1203 );
	for( int i = 0; i < 600; i++ )
	{
		mediaSlabCase_t& s = out.Alloc();
		memset( &s, 0, sizeof( s ) );
		mediaLayerCore_t& L = s.c.L;
		L.shape = MEDIA_SHAPE_BOX;
		const bool blanket = ( i % 5 ) == 0;
		L.extents[0] = blanket ? 262144.0 : 40.0 + 2000.0 * rnd.RandomFloat();
		L.extents[1] = blanket ? 262144.0 : 40.0 + 2000.0 * rnd.RandomFloat();
		L.extents[2] = blanket ? 300.0 + 2000.0 * rnd.RandomFloat() : 4.0 + 200.0 * rnd.RandomFloat();
		L.layerBottom = ( i % 3 == 0 ) ? 0.0 : 0.3 * rnd.RandomFloat();
		L.layerTop = ( i % 3 == 0 ) ? 1.0 : 0.5 + 0.5 * rnd.RandomFloat();
		L.density = 0.001 + 0.05 * rnd.RandomFloat();
		L.softness = ( i % 4 == 0 ) ? 0.0 : 24.0 * rnd.RandomFloat();
		L.edgeTop = ( i % 6 == 1 ) ? 0.0 : 16.0 * rnd.RandomFloat();
		L.edgeBottom = ( i % 2 == 0 ) ? 0.0 : 4.0 * rnd.RandomFloat();
		L.noiseBias = ( i % 3 == 2 ) ? 0.6 * ( rnd.RandomFloat() - 0.5 ) : 0.0;
		L.noiseFreq = 1.0 / 96.0;
		s.tail = ( ( i / 2 ) % 2 == 0 ) ? 1.0 + 63.0 * rnd.RandomFloat() : 0.0;
		L.tail = s.tail;
		s.reachRoot = ( i % 7 == 3 ) ? 1.0 : 0.0;
		if( i % 10 == 7 )
		{
			// a thin slab the noise line tears part of the way ( Neon's review of S1 ): its ceiling dips under its floor
			L.extents[2] = 4.0 + 4.0 * rnd.RandomFloat();
			L.layerBottom = 0.2;
			L.layerTop = 0.6;
			L.edgeTop = 16.0;
			L.noiseBias = -0.3;
		}
		const bool tilted = ( i % 4 ) >= 2 || ( i % 10 == 7 );
		s.n0 = tilted ? -0.3 + 1.6 * rnd.RandomFloat() : 0.5;
		s.n1 = tilted ? 4.0 * ( rnd.RandomFloat() - 0.5 ) : 0.0;
		const double top = -L.extents[2] + L.layerTop * 2.0 * L.extents[2];
		s.c.from[0] = ( 2.0 * rnd.RandomFloat() - 1.0 ) * ML_Min( L.extents[0], 3000.0 );
		s.c.from[1] = ( 2.0 * rnd.RandomFloat() - 1.0 ) * ML_Min( L.extents[1], 3000.0 );
		s.c.from[2] = top + ( rnd.RandomFloat() - 0.7 ) * 150.0;
		const double len = 1.0 + 2999.0 * rnd.RandomFloat() * rnd.RandomFloat();
		double d[3];
		switch( i % 8 )
		{
			case 0: d[0] = 0.0; d[1] = 0.0; d[2] = 1.0; break;
			case 1: d[0] = 0.0; d[1] = 0.0; d[2] = -1.0; break;
			case 2: d[0] = 0.6; d[1] = 0.8; d[2] = 0.0; break;
			case 3: d[0] = 0.8; d[1] = -0.6; d[2] = 1e-5; break;
			default:
			{
				const double az = 2.0 * idMath::PI * rnd.RandomFloat();
				const double el = DEG2RAD( -60.0 + 140.0 * rnd.RandomFloat() );
				d[0] = cos( el ) * cos( az );
				d[1] = cos( el ) * sin( az );
				d[2] = sin( el );
			}
		}
		for( int k = 0; k < 3; k++ )
		{
			s.c.to[k] = s.c.from[k] + len * d[k];
		}
		s.c.maxSteps = 4;
	}
}

// the slab's density at a point of a -> b's parameter t, pointwise ( the brute force of a tilted noise line )
static double ML_SlabPoint( const mediaSlabCase_t& s, const double t, double& thick )
{
	const mediaLayerCore_t& L = s.c.L;
	double p[3];
	for( int k = 0; k < 3; k++ )
	{
		p[k] = s.c.from[k] + t * ( s.c.to[k] - s.c.from[k] );
	}
	thick = 1e30;
	if( fabs( p[0] ) > L.extents[0] || fabs( p[1] ) > L.extents[1] )
	{
		return 0.0;
	}
	const double span = 2.0 * L.extents[2];
	double q = 0.0;
	if( L.edgeTop != 0.0 || L.edgeBottom != 0.0 )
	{
		const double share = ML_Clamp( span / ( L.edgeTop + L.edgeBottom ), 0.0, 1.0 );
		q = ( s.reachRoot > 0.5 ) ? sqrt( share ) : share;
	}
	const double n = ML_Clamp( s.n0 + s.n1 * t, 0.0, 1.0 ) - 0.5 + L.noiseBias;
	const double c = -L.extents[2] + L.layerTop * span + L.edgeTop * q * n;
	const double f = -L.extents[2] + L.layerBottom * span - L.edgeBottom * q * n;
	thick = c - f;
	const double w = L.softness;
	auto ramp = [w]( const double x )
	{
		return ( w > 0.0 ) ? ML_Clamp( x / w + 0.5, 0.0, 1.0 ) : ( ( x > 0.0 ) ? 1.0 : 0.0 );
	};
	const double x = c - p[2];
	const double ceiling = ( s.tail > 0.0 ) ? ( ( x >= 0.0 ) ? 1.0 : ( ( x >= -5.54 * s.tail ) ? exp( x / s.tail ) : 0.0 ) ) : ramp( x );
	return L.density * ML_Max( ceiling - ramp( f - p[2] ), 0.0 );
}

static void ML_SlabTest( const bool gpu )
{
	idList<mediaSlabCase_t> cases;
	ML_MakeSlabCases( cases );
	double worstCore = 0.0, worstBrute = 0.0;
	int numCore = 0, numCoreFog = 0, numBrute = 0, numTorn = 0, overCore = 0, overBrute = 0;
	for( int i = 0; i < cases.Num(); i++ )
	{
		const mediaSlabCase_t& s = cases[i];
		const mediaLayerCore_t& L = s.c.L;
		const double slab = R_MediaLayerSlabDepth( L, s.c.from, s.c.to, L.softness, s.tail, s.reachRoot, s.n0, s.n1 );
		if( s.n1 == 0.0 && s.n0 == 0.5 && s.reachRoot <= 0.5 )
		{
			const double core = R_MediaLayerOpticalDepth( L, s.c.from, s.c.to, 4, 0.0, 0.0, NULL, NULL, NULL );
			const double err = fabs( slab - core ) / ML_Max( 1.0, fabs( core ) );
			worstCore = ML_Max( worstCore, ( err != err ) ? 1e30 : err );
			numCore++;
			numCoreFog += ( core > 0.0 ) ? 1 : 0;
			if( !( err <= 1e-9 ) )
			{
				if( overCore < 8 )
				{
					common->Printf( "mediaLayersTest slab: core case %d: slab %.17g core %.17g\n", i, slab, core );
				}
				overCore++;
			}
		}
		// the brute force ( every case ), over the part of the segment inside the box's plan ( exact: the midpoints never straddle its
		// sides ), where the slab is thick enough everywhere that the piecewise clamp and the pointwise one agree
		const double lo[3] = { -L.extents[0], -L.extents[1], -1e30 };
		const double hi[3] = { L.extents[0], L.extents[1], 1e30 };
		double t0, t1;
		if( !ML_ClipSegment( s.c.from, s.c.to, lo, hi, t0, t1 ) )
		{
			continue;
		}
		const int samples = 200000;
		const double len = sqrt( ( s.c.to[0] - s.c.from[0] ) * ( s.c.to[0] - s.c.from[0] ) + ( s.c.to[1] - s.c.from[1] ) * ( s.c.to[1] - s.c.from[1] ) + ( s.c.to[2] - s.c.from[2] ) * ( s.c.to[2] - s.c.from[2] ) );
		double sum = 0.0;
		double thinnest = 1e30;
		for( int j = 0; j < samples; j++ )
		{
			double thick;
			sum += ML_SlabPoint( s, t0 + ( t1 - t0 ) * ( j + 0.5 ) / samples, thick );
			thinnest = ML_Min( thinnest, thick );
		}
		if( s.tail > 0.0 && thinnest < 0.5 * L.softness + 1e-6 )
		{
			continue;		// with a tail the ceiling's share may fall under the floor's where the slab is thinner than half its softness
		}
		numTorn += ( thinnest < 0.0 ) ? 1 : 0;
		const double brute = sum * len * ( t1 - t0 ) / samples;
		const double err = fabs( slab - brute ) / ML_Max( 1.0, fabs( brute ) );
		worstBrute = ML_Max( worstBrute, ( err != err ) ? 1e30 : err );
		numBrute++;
		if( !( err <= 1e-4 ) )
		{
			if( overBrute < 8 )
			{
				common->Printf( "mediaLayersTest slab: tilted case %d: slab %.12g brute %.12g\n", i, slab, brute );
			}
			overBrute++;
		}
	}
	common->Printf( "mediaLayersTest slab: %d mean-shape cases ( %d with fog on the segment ), the closed form against the twin's march: worst %.3g of max( 1, tau ), %d over 1e-9: %s\n",
					numCore, numCoreFog, worstCore, overCore, ( overCore == 0 && numCore > 0 ) ? "PASS" : "FAIL" );
	common->Printf( "mediaLayersTest slab: %d cases ( mean shape and tilted lines, %d torn ) against a brute force of 200000 midpoints inside the plan: worst %.3g of max( 1, tau ), %d over 1e-4: %s\n",
					numBrute, numTorn, worstBrute, overBrute, ( overBrute == 0 && numBrute > 0 ) ? "PASS" : "FAIL" );
	if( !gpu )
	{
		return;
	}
	idList<mediaLayerTestCaseGPU_t> gpuCases;
	idList<double> cpu;
	for( int i = 0; i < cases.Num(); i++ )
	{
		mediaSlabCase_t s = cases[i];
		ML_RoundCase( s.c );
		s.tail = ML_F( s.tail );
		s.c.L.tail = s.tail;
		s.reachRoot = ML_F( s.reachRoot );
		s.n0 = ML_F( s.n0 );
		s.n1 = ML_F( s.n1 );
		mediaLayerTestCaseGPU_t& g = gpuCases.Alloc();
		ML_CaseToGPU( s.c, g );
		g.footprint[1] = 1.0f;
		g.footprint[2] = ( float )s.tail;
		g.footprint[3] = ( float )s.reachRoot;
		g.shape2[0] = ( float )s.n0;
		g.shape2[1] = ( float )s.n1;
		cpu.Append( R_MediaLayerSlabDepth( s.c.L, s.c.from, s.c.to, s.c.L.softness, s.tail, s.reachRoot, s.n0, s.n1 ) );
	}
	idList<float> out;
	if( !ML_RunGPU( gpuCases, out ) )
	{
		common->Printf( "mediaLayersTest slab gpu: NOT RUN\n" );
		return;
	}
	double worstTau = 0.0, worstT = 0.0;
	int over = 0, worstCase = -1;
	for( int i = 0; i < cpu.Num(); i++ )
	{
		const double g = ( double )out[4 * i];
		const double err = fabs( g - cpu[i] ) / ML_Max( 1.0, fabs( cpu[i] ) );
		const double errT = fabs( exp( -g ) - exp( -cpu[i] ) );
		if( err > worstTau || err != err )
		{
			worstCase = i;
		}
		worstTau = ML_Max( worstTau, ( err != err ) ? 1e30 : err );
		worstT = ML_Max( worstT, ( errT != errT ) ? 1e30 : errT );
		if( !( err <= 1e-3 ) || !( errT <= 1e-3 ) )
		{
			if( over < 8 )
			{
				common->Printf( "mediaLayersTest slab gpu: case %d: gpu %.9g cpu %.9g\n", i, g, cpu[i] );
			}
			over++;
		}
	}
	common->Printf( "mediaLayersTest slab gpu: %d cases, the test kernel's closed form against the twin's: worst %.3g of max( 1, tau ) ( case %d, tau %.6g ), worst %.3g in transmittance, %d over 1e-3: %s\n",
					cpu.Num(), worstTau, worstCase, ( worstCase >= 0 ) ? cpu[worstCase] : 0.0, worstT, over, ( over == 0 ) ? "PASS" : "FAIL" );
}

/*
====================
ML_GradTest ( lane L S1, the billows )

A top noise's n and gradient ( MediaSlotNoiseGrad, the field kernel's read for the billows' plane ): ( i ) the twin's analytic gradient
against its own central difference of ML_SlotNoise ( 1e-4 of the base frequency; points where the sum is at its clamp are left out ),
( ii ) the test kernel's against the twin's on the same float inputs ( n within 1e-4, the gradient within 1e-3 of the base frequency ).
400 points to 5,000 units out, cells 24 to 200, 1 to 5 octaves, gains 0.4 to 0.7, cut widths 0 to 60, biases 0 and -0.15 to 0.15
====================
*/
static void ML_GradTest( const bool gpu )
{
	struct gradCase_t
	{
		double kind[4];
		double shape[4];
		double q[2];
		uint32 seed;
		double width;
	};
	idList<gradCase_t> cases;
	idRandom rnd( 1204 );
	for( int i = 0; i < 400; i++ )
	{
		gradCase_t& c = cases.Alloc();
		c.kind[0] = MEDIA_NOISE_FBM;
		c.kind[1] = 0.0;
		c.kind[2] = 1 + ( i % 5 );
		c.kind[3] = 0.0;
		c.shape[0] = 1.0 / ( 24.0 + 176.0 * rnd.RandomFloat() );
		c.shape[1] = 0.4 + 0.3 * rnd.RandomFloat();
		c.shape[2] = 0.0;
		c.shape[3] = ( i % 4 == 3 ) ? 0.3 * ( rnd.RandomFloat() - 0.5 ) : 0.0;
		c.q[0] = 10000.0 * ( rnd.RandomFloat() - 0.5 );
		c.q[1] = 10000.0 * ( rnd.RandomFloat() - 0.5 );
		c.seed = 7u + 131u * ( uint32 )( i % 9 );
		c.width = ( i % 3 == 0 ) ? 0.0 : 60.0 * rnd.RandomFloat();
	}
	double worstFd = 0.0;
	int numFd = 0, overFd = 0;
	for( int i = 0; i < cases.Num(); i++ )
	{
		const gradCase_t& c = cases[i];
		double n, gx, gy;
		bool valid;
		ML_SlotNoiseGrad( c.kind, c.shape, c.q[0], c.q[1], c.seed, c.width, n, gx, gy, valid );
		if( n <= 1e-6 || n >= 1.0 - 1e-6 )
		{
			continue;		// at the clamp: the difference straddles its kink
		}
		const double h = 1e-4 / c.shape[0];
		const double fx = ( ML_SlotNoise( c.kind, c.shape, c.q[0] + h, c.q[1], c.seed, c.width ) - ML_SlotNoise( c.kind, c.shape, c.q[0] - h, c.q[1], c.seed, c.width ) ) / ( 2.0 * h );
		const double fy = ( ML_SlotNoise( c.kind, c.shape, c.q[0], c.q[1] + h, c.seed, c.width ) - ML_SlotNoise( c.kind, c.shape, c.q[0], c.q[1] - h, c.seed, c.width ) ) / ( 2.0 * h );
		const double err = ML_Max( fabs( fx - gx ), fabs( fy - gy ) ) / c.shape[0];
		worstFd = ML_Max( worstFd, ( err != err ) ? 1e30 : err );
		numFd++;
		if( !( err <= 1e-4 ) )
		{
			if( overFd < 8 )
			{
				common->Printf( "mediaLayersTest grad: case %d: analytic %.9g %.9g difference %.9g %.9g\n", i, gx, gy, fx, fy );
			}
			overFd++;
		}
	}
	common->Printf( "mediaLayersTest grad: %d points, the twin's analytic gradient against its central difference: worst %.3g of the base frequency, %d over 1e-4: %s\n",
					numFd, worstFd, overFd, ( overFd == 0 && numFd > 0 ) ? "PASS" : "FAIL" );
	if( !gpu )
	{
		return;
	}
	idList<mediaLayerTestCaseGPU_t> gpuCases;
	for( int i = 0; i < cases.Num(); i++ )
	{
		gradCase_t& c = cases[i];
		for( int k = 0; k < 4; k++ )
		{
			c.kind[k] = ML_F( c.kind[k] );
			c.shape[k] = ML_F( c.shape[k] );
		}
		c.q[0] = ML_F( c.q[0] );
		c.q[1] = ML_F( c.q[1] );
		c.width = ML_F( c.width );
		mediaLayerTestCaseGPU_t& g = gpuCases.Alloc();
		memset( &g, 0, sizeof( g ) );
		g.footprint[1] = 2.0f;		// the test kernel's noise-gradient form
		g.from[0] = ( float )c.q[0];
		g.from[1] = ( float )c.q[1];
		g.from[2] = ( float )c.seed;
		g.to[3] = ( float )c.width;
		for( int k = 0; k < 4; k++ )
		{
			g.noise1[k] = ( float )c.kind[k];
			g.shape1[k] = ( float )c.shape[k];
		}
	}
	idList<float> out;
	if( !ML_RunGPU( gpuCases, out ) )
	{
		common->Printf( "mediaLayersTest grad gpu: NOT RUN\n" );
		return;
	}
	double worstN = 0.0, worstG = 0.0;
	int over = 0;
	for( int i = 0; i < cases.Num(); i++ )
	{
		const gradCase_t& c = cases[i];
		double n, gx, gy;
		bool valid;
		ML_SlotNoiseGrad( c.kind, c.shape, c.q[0], c.q[1], c.seed, c.width, n, gx, gy, valid );
		const double en = fabs( ( double )out[4 * i] - n );
		const double eg = ML_Max( fabs( ( double )out[4 * i + 1] - gx ), fabs( ( double )out[4 * i + 2] - gy ) ) / c.shape[0];
		worstN = ML_Max( worstN, ( en != en ) ? 1e30 : en );
		worstG = ML_Max( worstG, ( eg != eg ) ? 1e30 : eg );
		if( !( en <= 1e-4 ) || !( eg <= 1e-3 ) || out[4 * i + 3] != 1.0f )
		{
			if( over < 8 )
			{
				common->Printf( "mediaLayersTest grad gpu: case %d: gpu %.7g %.7g %.7g cpu %.7g %.7g %.7g\n", i, out[4 * i], out[4 * i + 1], out[4 * i + 2], n, gx, gy );
			}
			over++;
		}
	}
	common->Printf( "mediaLayersTest grad gpu: %d points, the test kernel against the twin: worst n %.3g, worst gradient %.3g of the base frequency, %d over: %s\n",
					cases.Num(), worstN, worstG, over, ( over == 0 ) ? "PASS" : "FAIL" );
}

/*
====================
ML_BillowTest ( lane L B2, the billows rebuilt; the owner's ruling 37 )

The self-shadow's billows on a plain slab as the inject composes them per piece ( froxel_inject.cs.hlsl FroxelBillowLine without the map's
fetch and its edge band ): ( i ) the twin's crossing of the piece lies on the mean top where the piece meets it ( within 1e-9 of the larger of
1 and the piece's height ) and at its nearer end where it does not; the weight against the piece's elevation, ( cell - band / tan el ) /
( 2/3 cell ) clamped ( within 1e-12 ); a piece the twin finds outside the top's reach gives the plane's closed form equal to the flat top's
( within 1e-9 of the larger of 1 and tau: the skip is exact ); the blend is ( 1 - w ) flat + w plane exactly ( 1e-12 ); ( ii ) the test kernel's
crossing, weight, outside test and optical depth against the twin's on the same float inputs ( the crossing within 1e-2 units of height
where the plane counts, the weight within 1e-5, the outside test equal where the twin's margin from either bound is over 1e-3 units, tau within
1e-3 of the larger of 1 and tau and 1e-3 in transmittance ). The slab test's 600 cases ( ML_MakeSlabCases ) with a random plane ( n at the
crossing 0.25 .. 0.75, a slope up to 2 x the base frequency in a random direction ), a random piece of the segment in every other case,
relief shares 1 and 0.505, finest cells 4 to 96
====================
*/
struct mediaBillowCase_t
{
	mediaSlabCase_t		s;
	double				nX;			// the plane's n at the piece's crossing
	double				g[2];		// its gradient per unit
	double				reliefShare;
	double				cell;
	double				piece[2];	// the part of the segment ( the inject's winner pieces )
};

static void ML_MakeBillowCases( idList<mediaBillowCase_t>& out )
{
	idList<mediaSlabCase_t> slabs;
	ML_MakeSlabCases( slabs );
	idRandom rnd( 3705 );
	for( int i = 0; i < slabs.Num(); i++ )
	{
		mediaBillowCase_t& b = out.Alloc();
		b.s = slabs[i];
		mediaLayerCore_t& L = b.s.c.L;
		// Neon's review: the slab cases' periods never give the blanket's own keys ( no edgeBottom, a tail and a softness together ) nor a torn
		// slab without edgeBottom; every third case is the blanket's, every seventh ( from 5 ) a thin slab whose top's lowest reach is under
		// its floor, its segment low in it ( the outside test's tear guard )
		if( i % 3 == 0 || i % 7 == 5 )
		{
			const bool blanket = ( i % 3 == 0 );
			double d[3], len = 0.0;
			for( int k = 0; k < 3; k++ )
			{
				d[k] = b.s.c.to[k] - b.s.c.from[k];
				len += d[k] * d[k];
			}
			len = sqrt( len );
			L.extents[2] = blanket ? 300.0 + 2000.0 * rnd.RandomFloat() : 4.0 + 4.0 * rnd.RandomFloat();
			L.layerBottom = blanket ? 0.0 : 0.2;
			L.layerTop = blanket ? 1.0 : 0.6;
			L.edgeTop = blanket ? 8.0 + 40.0 * rnd.RandomFloat() : 16.0;
			L.edgeBottom = 0.0;
			L.noiseBias = blanket ? 0.0 : -0.3;
			L.softness = blanket ? 12.0 : 6.0;
			b.s.tail = blanket ? 4.0 + 60.0 * rnd.RandomFloat() : 8.0;
			L.tail = b.s.tail;
			b.s.reachRoot = 0.0;
			const double top = -L.extents[2] + L.layerTop * 2.0 * L.extents[2];
			const double fBase = -L.extents[2] + L.layerBottom * 2.0 * L.extents[2];
			b.s.c.from[2] = blanket ? top + ( rnd.RandomFloat() - 0.7 ) * 150.0 : fBase - 2.0 + 4.0 * rnd.RandomFloat();
			for( int k = 0; k < 3; k++ )
			{
				b.s.c.to[k] = b.s.c.from[k] + ( ( len > 0.0 ) ? d[k] : 0.0 );
			}
			if( !blanket )
			{
				b.s.c.to[2] = b.s.c.from[2] + 0.05 * ( b.s.c.to[2] - b.s.c.from[2] );		// nearly level, low in the slab
			}
		}
		const double az = 2.0 * idMath::PI * rnd.RandomFloat();
		const double slope = 2.0 * L.noiseFreq * rnd.RandomFloat();
		b.nX = 0.25 + 0.5 * rnd.RandomFloat();
		b.g[0] = slope * cos( az );
		b.g[1] = slope * sin( az );
		b.reliefShare = ( i % 2 == 0 ) ? 1.0 : 0.505;
		b.cell = 4.0 + 92.0 * rnd.RandomFloat();
		if( i % 2 == 1 )
		{
			const double t0 = rnd.RandomFloat();
			const double t1 = rnd.RandomFloat();
			b.piece[0] = ML_Min( t0, t1 );
			b.piece[1] = ML_Max( t0, t1 );
		}
		else
		{
			b.piece[0] = 0.0;
			b.piece[1] = 1.0;
		}
	}
}

// the piece's ends, as the inject takes them ( a whole piece keeps the segment's own ends )
static void ML_BillowPiece( const mediaBillowCase_t& b, double pa[3], double pb[3] )
{
	for( int k = 0; k < 3; k++ )
	{
		const double d = b.s.c.to[k] - b.s.c.from[k];
		pa[k] = ( b.piece[0] > 0.0 ) ? b.s.c.from[k] + b.piece[0] * d : b.s.c.from[k];
		pb[k] = ( b.piece[1] < 1.0 ) ? b.s.c.from[k] + b.piece[1] * d : b.s.c.to[k];
	}
}

// the inject's composition in double: the outside test, the piece's crossing, the weight, the plane over the piece, the blend; out the
// crossing, the weight, the outside test and the plane's line ( n at pa, its change to pb )
static double ML_BillowCaseDepth( const mediaBillowCase_t& b, double& tStar, double& w, bool& outside, double line[2] )
{
	const mediaLayerCore_t& L = b.s.c.L;
	double pa[3], pb[3];
	ML_BillowPiece( b, pa, pb );
	const double seg[3] = { pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
	outside = R_MediaBillowOutside( L, pa, pb, b.s.reachRoot, b.s.tail );
	tStar = R_MediaBillowCross( L, pa, pb, b.s.reachRoot );
	w = outside ? 0.0 : R_MediaBillowFade( L, seg, b.s.reachRoot, b.reliefShare, b.cell, b.s.tail );
	const double dn = b.g[0] * seg[0] + b.g[1] * seg[1];
	line[0] = b.nX - dn * tStar;
	line[1] = dn;
	if( !( w > 0.0 ) )
	{
		return R_MediaLayerSlabDepth( L, pa, pb, L.softness, b.s.tail, b.s.reachRoot, 0.5, 0.0 );
	}
	return R_MediaBillowSlabDepth( L, pa, pb, L.softness, b.s.tail, b.s.reachRoot, line[0], line[1], w );
}

static void ML_BillowTest( const bool gpu )
{
	idList<mediaBillowCase_t> cases;
	ML_MakeBillowCases( cases );
	int overCross = 0, overFade = 0, overBlend = 0, overOutside = 0, numCross = 0, numWeighted = 0, numOutside = 0;
	double worstCross = 0.0, worstFade = 0.0, worstOutside = 0.0;
	for( int i = 0; i < cases.Num(); i++ )
	{
		const mediaBillowCase_t& b = cases[i];
		const mediaLayerCore_t& L = b.s.c.L;
		double pa[3], pb[3];
		ML_BillowPiece( b, pa, pb );
		const double seg[3] = { pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
		double tStar, w, line[2];
		bool outside;
		const double tau = ML_BillowCaseDepth( b, tStar, w, outside, line );
		double q = 0.0;
		if( L.edgeTop != 0.0 || L.edgeBottom != 0.0 )
		{
			const double share = ML_Clamp( 2.0 * L.extents[2] / ( L.edgeTop + L.edgeBottom ), 0.0, 1.0 );
			q = ( b.s.reachRoot > 0.5 ) ? sqrt( share ) : share;
		}
		// the crossing: on the mean top where the piece meets it, else the nearer end
		const double cMean = -L.extents[2] + L.layerTop * 2.0 * L.extents[2] + L.edgeTop * q * L.noiseBias;
		const bool crosses = ( pa[2] - cMean ) * ( pb[2] - cMean ) <= 0.0 && seg[2] != 0.0;
		double errCross;
		if( crosses )
		{
			errCross = fabs( pa[2] + tStar * seg[2] - cMean ) / ML_Max( 1.0, fabs( seg[2] ) );
			numCross++;
		}
		else
		{
			const double nearer = ( seg[2] == 0.0 ) ? 0.0 : ( ( fabs( pa[2] - cMean ) <= fabs( pb[2] - cMean ) ) ? 0.0 : 1.0 );
			errCross = fabs( tStar - nearer );
		}
		worstCross = ML_Max( worstCross, ( errCross != errCross ) ? 1e30 : errCross );
		overCross += ( errCross <= 1e-9 ) ? 0 : 1;
		// the weight against the elevation: run = band / tan( el ), band the relief or half the tail ( the softness without one )
		if( !outside )
		{
			const double plan = sqrt( seg[0] * seg[0] + seg[1] * seg[1] );
			double wRef = 0.0;
			if( seg[2] != 0.0 )
			{
				const double el = atan2( fabs( seg[2] ), plan );
				const double band = ML_Max( L.edgeTop * q * b.reliefShare, ( b.s.tail > 0.0 ) ? 0.5 * b.s.tail : L.softness );
				wRef = ML_Clamp( ( b.cell - band / tan( el ) ) / ( b.cell - b.cell / 3.0 ), 0.0, 1.0 );
			}
			const double errFade = fabs( w - wRef );
			worstFade = ML_Max( worstFade, ( errFade != errFade ) ? 1e30 : errFade );
			overFade += ( errFade <= 1e-12 ) ? 0 : 1;
		}
		const double level = R_MediaLayerSlabDepth( L, pa, pb, L.softness, b.s.tail, b.s.reachRoot, 0.5, 0.0 );
		const double tilted = R_MediaLayerSlabDepth( L, pa, pb, L.softness, b.s.tail, b.s.reachRoot, line[0], line[1] );
		// outside the top's reach the plane changes nothing: the skip is exact
		if( outside )
		{
			numOutside++;
			const double err = fabs( tilted - level ) / ML_Max( 1.0, fabs( level ) );
			worstOutside = ML_Max( worstOutside, ( err != err ) ? 1e30 : err );
			overOutside += ( err <= 1e-9 ) ? 0 : 1;
		}
		// the blend of the flat top's and the plane's closed forms by the weight, exactly ( Neon's review: a range check passed a wrong weight )
		const double blend = ( w > 0.0 ) ? ( 1.0 - w ) * level + w * tilted : level;
		numWeighted += ( w > 0.0 ) ? 1 : 0;
		overBlend += ( fabs( tau - blend ) <= 1e-12 * ML_Max( 1.0, fabs( tau ) ) && tau >= 0.0 ) ? 0 : 1;
	}
	common->Printf( "mediaLayersTest billow: %d pieces ( %d cross the mean top, %d weighted, %d outside the top's reach ): the crossing worst %.3g ( %d over 1e-9 ), the weight against the elevation worst %.3g ( %d over 1e-12 ), the plane against the flat top outside worst %.3g ( %d over 1e-9 ), %d blends not ( 1 - w ) flat + w plane: %s\n",
					cases.Num(), numCross, numWeighted, numOutside, worstCross, overCross, worstFade, overFade, worstOutside, overOutside, overBlend,
					( overCross == 0 && overFade == 0 && overOutside == 0 && overBlend == 0 && numWeighted > 0 && numOutside > 0 ) ? "PASS" : "FAIL" );
	if( !gpu )
	{
		return;
	}
	idList<mediaLayerTestCaseGPU_t> gpuCases;
	idList<double> cpu;
	idList<double> cpuCross;
	idList<double> cpuWeight;
	idList<int> cpuOutside;
	idList<double> margin;
	idList<double> pieceZ;		// the rounded piece's height ( Neon's review: the crossing's error on the GPU's own inputs )
	for( int i = 0; i < cases.Num(); i++ )
	{
		mediaBillowCase_t b = cases[i];
		ML_RoundCase( b.s.c );
		b.s.tail = ML_F( b.s.tail );
		b.s.c.L.tail = b.s.tail;
		b.s.reachRoot = ML_F( b.s.reachRoot );
		b.nX = ML_F( b.nX );
		b.g[0] = ML_F( b.g[0] );
		b.g[1] = ML_F( b.g[1] );
		b.reliefShare = ML_F( b.reliefShare );
		b.cell = ML_F( b.cell );
		b.piece[0] = ML_F( b.piece[0] );
		b.piece[1] = ML_F( b.piece[1] );
		mediaLayerTestCaseGPU_t& g = gpuCases.Alloc();
		ML_CaseToGPU( b.s.c, g );
		g.footprint[1] = 3.0f;
		g.footprint[2] = ( float )b.s.tail;
		g.footprint[3] = ( float )b.s.reachRoot;
		g.shape2[0] = ( float )b.nX;
		g.shape2[1] = ( float )b.g[0];
		g.shape2[2] = ( float )b.g[1];
		g.shape2[3] = ( float )b.reliefShare;
		g.shape1[0] = ( float )b.piece[0];
		g.shape1[1] = ( float )b.piece[1];
		g.shape1[2] = ( float )b.cell;
		g.shape1[3] = 0.0f;
		double tStar, w, line[2];
		bool outside;
		cpu.Append( ML_BillowCaseDepth( b, tStar, w, outside, line ) );
		cpuCross.Append( tStar );
		cpuWeight.Append( w );
		cpuOutside.Append( outside ? 1 : 0 );
		// how far the piece lies from the outside test's bounds ( float rounding may flip a piece within a hair of one )
		double pa[3], pb[3];
		ML_BillowPiece( b, pa, pb );
		const mediaLayerCore_t& L = b.s.c.L;
		double q = 0.0;
		if( L.edgeTop != 0.0 || L.edgeBottom != 0.0 )
		{
			const double share = ML_Clamp( 2.0 * L.extents[2] / ( L.edgeTop + L.edgeBottom ), 0.0, 1.0 );
			q = ( b.s.reachRoot > 0.5 ) ? sqrt( share ) : share;
		}
		const double cMean = -L.extents[2] + L.layerTop * 2.0 * L.extents[2] + L.edgeTop * q * L.noiseBias;
		const double below = cMean - 0.5 * L.edgeTop * q - ( ( b.s.tail > 0.0 ) ? 0.0 : 0.5 * L.softness );
		const double above = cMean + 0.5 * L.edgeTop * q + ( ( b.s.tail > 0.0 ) ? 5.54 * b.s.tail : 0.5 * L.softness );
		// the B2 review: only the bounds the test takes count. Below, with no bottom noise, the test is noTear && maxZ < below, that is
		// min( the top's lowest reach over the floor, below - maxZ ) > 0: only that minimum near 0 can flip ( the fix review, Carbon 5 )
		const double fBase = -L.extents[2] + L.layerBottom * 2.0 * L.extents[2];
		double belowMargin = 1e30;
		if( L.edgeBottom == 0.0 )
		{
			belowMargin = fabs( ML_Min( ( cMean - 0.5 * L.edgeTop * q ) - fBase, below - ML_Max( pa[2], pb[2] ) ) );
		}
		margin.Append( ML_Min( belowMargin, fabs( ML_Min( pa[2], pb[2] ) - above ) ) );
		pieceZ.Append( fabs( pb[2] - pa[2] ) );
	}
	idList<float> out;
	if( !ML_RunGPU( gpuCases, out ) )
	{
		common->Printf( "mediaLayersTest billow gpu: NOT RUN\n" );
		return;
	}
	double worstTau = 0.0, worstT = 0.0, worstX = 0.0, worstW = 0.0;
	int over = 0, worstCase = -1, outsideDiffer = 0;
	for( int i = 0; i < cpu.Num(); i++ )
	{
		const double g = ( double )out[4 * i];
		const double err = fabs( g - cpu[i] ) / ML_Max( 1.0, fabs( cpu[i] ) );
		const double errT = fabs( exp( -g ) - exp( -cpu[i] ) );
		// the crossing as a height on the piece ( a nearly level piece's t* is ill-conditioned in float and its weight is 0 ), where the plane counts
		const double segZ = pieceZ[i];
		const double errX = ( cpuWeight[i] > 0.0 ) ? fabs( ( double )out[4 * i + 1] - cpuCross[i] ) * segZ : 0.0;
		const double errW = fabs( ( double )out[4 * i + 2] - cpuWeight[i] );
		const bool outsideOk = ( ( out[4 * i + 3] > 0.5f ) == ( cpuOutside[i] != 0 ) ) || margin[i] <= 1e-3;
		outsideDiffer += ( ( out[4 * i + 3] > 0.5f ) == ( cpuOutside[i] != 0 ) ) ? 0 : 1;
		if( err > worstTau || err != err )
		{
			worstCase = i;
		}
		worstTau = ML_Max( worstTau, ( err != err ) ? 1e30 : err );
		worstT = ML_Max( worstT, ( errT != errT ) ? 1e30 : errT );
		worstX = ML_Max( worstX, ( errX != errX ) ? 1e30 : errX );
		worstW = ML_Max( worstW, ( errW != errW ) ? 1e30 : errW );
		if( !( err <= 1e-3 ) || !( errT <= 1e-3 ) || !( errX <= 1e-2 ) || !( errW <= 1e-5 ) || !outsideOk )
		{
			if( over < 8 )
			{
				common->Printf( "mediaLayersTest billow gpu: case %d: gpu %.9g t* %.7g w %.7g outside %g, cpu %.9g t* %.7g w %.7g outside %d\n", i, g, out[4 * i + 1], out[4 * i + 2], out[4 * i + 3], cpu[i], cpuCross[i], cpuWeight[i], cpuOutside[i] );
			}
			over++;
		}
	}
	common->Printf( "mediaLayersTest billow gpu: %d pieces, the test kernel's billows against the twin's: worst %.3g of max( 1, tau ) ( case %d ), worst %.3g in transmittance, the crossing's height %.3g units ( weighted pieces ), the weight %.3g, the outside test differs in %d ( within 1e-3 units of a bound: allowed ), %d over ( 1e-3, 1e-3, 1e-2, 1e-5 ): %s\n",
					cpu.Num(), worstTau, worstCase, worstT, worstX, worstW, outsideDiffer, over, ( over == 0 ) ? "PASS" : "FAIL" );
}

static void ML_SteerableTest( const bool gpu )
{
	// 1. Isotropic equivalence (alpha = 1.0, swirl = 0.0) against ML_GradientNoise (< 1e-12)
	idRandom rnd( 5209 );
	double worstIso = 0.0;
	for( int i = 0; i < 64; i++ )
	{
		const double px = ( rnd.RandomFloat() - 0.5 ) * 20.0;
		const double py = ( rnd.RandomFloat() - 0.5 ) * 20.0;
		const double ang = 6.28318530718 * rnd.RandomFloat();
		const uint32 seed = 7u + 131u * ( uint32 )( i % 5 );
		double v0, gx0, gy0, v1, gx1, gy1;
		ML_GradientNoise( px, py, seed, v0, gx0, gy0 );
		ML_SteerablePerlin2D( px, py, cos( ang ), sin( ang ), 1.0, 0.0, seed, v1, gx1, gy1 );
		worstIso = ML_Max( worstIso, ML_Max( fabs( v1 - v0 ), ML_Max( fabs( gx1 - gx0 ), fabs( gy1 - gy0 ) ) ) );
	}
	// 2. Analytic quotient-rule gradient vs central finite difference (< 1e-4 of base freq)
	const uint32 metrics[4] = { 256u, ( 64u << 8 ) | 0u, ( 128u << 8 ) | 37u, ( 220u << 8 ) | 145u };
	struct steerCase_t
	{
		double kind[4];
		double shape[4];
		double q[2];
		uint32 seed;
		double width;
	};
	idList<steerCase_t> gradCases;
	double worstFd = 0.0;
	int numFd = 0, overFd = 0;
	for( int i = 0; i < 120; i++ )
	{
		steerCase_t& c = gradCases.Alloc();
		c.kind[0] = MEDIA_NOISE_STEERABLE;
		c.kind[1] = 0.0;
		c.kind[2] = 1 + ( i % 3 );
		c.kind[3] = ( double )metrics[ i & 3 ];
		c.shape[0] = 1.0 / ( 32.0 + 96.0 * rnd.RandomFloat() );
		c.shape[1] = 0.45 + 0.2 * rnd.RandomFloat();
		c.shape[2] = 0.0;
		c.shape[3] = 0.0;
		c.q[0] = 2000.0 * ( rnd.RandomFloat() - 0.5 );
		c.q[1] = 2000.0 * ( rnd.RandomFloat() - 0.5 );
		c.seed = 7u + 131u * ( uint32 )( i % 5 );
		c.width = ( i % 3 == 0 ) ? 0.0 : 12.0 * rnd.RandomFloat();

		double n, gx, gy;
		bool valid;
		ML_SlotNoiseGrad( c.kind, c.shape, c.q[0], c.q[1], c.seed, c.width, n, gx, gy, valid );
		if( n > 1e-6 && n < 1.0 - 1e-6 )
		{
			const double h = 1e-4 / c.shape[0];
			const double fx = ( ML_SlotNoise( c.kind, c.shape, c.q[0] + h, c.q[1], c.seed, c.width ) - ML_SlotNoise( c.kind, c.shape, c.q[0] - h, c.q[1], c.seed, c.width ) ) / ( 2.0 * h );
			const double fy = ( ML_SlotNoise( c.kind, c.shape, c.q[0], c.q[1] + h, c.seed, c.width ) - ML_SlotNoise( c.kind, c.shape, c.q[0], c.q[1] - h, c.seed, c.width ) ) / ( 2.0 * h );
			const double err = ML_Max( fabs( fx - gx ), fabs( fy - gy ) ) / c.shape[0];
			worstFd = ML_Max( worstFd, ( err != err ) ? 1e30 : err );
			numFd++;
			if( !( err <= 1e-4 ) )
			{
				overFd++;
			}
		}
	}
	// 3. Optical depth brute-force parity on MEDIA_NOISE_STEERABLE layers
	idList<mediaLayerCase_t> optCases;
	double worstBrute = 0.0;
	int overBrute = 0;
	for( int i = 0; i < 32; i++ )
	{
		mediaLayerCase_t c;
		memset( &c, 0, sizeof( c ) );
		mediaLayerCore_t& L = c.L;
		L.shape = ( i & 1 ) ? MEDIA_SHAPE_ELLIPSOID : MEDIA_SHAPE_BOX;
		L.extents[0] = 120.0;
		L.extents[1] = 90.0;
		L.extents[2] = 48.0;
		L.layerBottom = 0.0;
		L.layerTop = 0.7;
		L.density = 0.02;
		L.softness = 6.0;
		L.edgeTop = 10.0;
		L.edgeBottom = ( i & 2 ) ? 4.0 : 0.0;
		L.noiseFreq = 1.0 / 64.0;
		L.noiseSeed = ( double )( i % 5 );
		L.noise3[0] = MEDIA_NOISE_STEERABLE;
		L.noise3[1] = 1 + ( i % 3 );
		L.noise3[2] = 0.5;
		L.noise3[3] = ( double )metrics[ i & 3 ];
		L.noise1[0] = ( i % 3 == 0 ) ? MEDIA_NOISE_STEERABLE : MEDIA_NOISE_NONE;
		L.noise1[1] = MEDIA_OP_MULTIPLY;
		L.noise1[2] = 2;
		L.noise1[3] = ( double )metrics[ ( i + 1 ) & 3 ];
		L.shape1[0] = 1.0 / 80.0;
		L.shape1[1] = 0.5;
		L.shape1[2] = 1.0;
		for( int k = 0; k < 3; k++ )
		{
			c.from[k] = ( rnd.RandomFloat() * 2.0 - 1.0 ) * L.extents[k] * 1.2;
			c.to[k] = ( rnd.RandomFloat() * 2.0 - 1.0 ) * L.extents[k] * 1.2;
		}
		c.maxSteps = ( i & 1 ) ? 4 : 16;
		c.footprintH = ( i & 1 ) ? 4.0 : 0.0;
		c.footprintV = ( i & 1 ) ? 2.0 : 0.0;
		ML_RoundCase( c );
		optCases.Append( c );
		const double tau = R_MediaLayerOpticalDepth( c.L, c.from, c.to, c.maxSteps, c.footprintH, c.footprintV, NULL, NULL, NULL );
		const double brute = ML_BruteForce( c );
		const double err = fabs( tau - brute );
		worstBrute = ML_Max( worstBrute, ( err != err ) ? 1e30 : err );
		if( !( err <= 0.02 ) )
		{
			overBrute++;
		}
	}
	common->Printf( "mediaLayersTest steerable cpu: isoDiff %.3g (<1e-12), %d grad fd worst %.3g (<1e-4, %d over), %d opt brute worst %.3g (<0.02, %d over): %s\n",
					worstIso, numFd, worstFd, overFd, optCases.Num(), worstBrute, overBrute,
					( worstIso <= 1e-12 && overFd == 0 && overBrute == 0 ) ? "PASS" : "FAIL" );
	if( !gpu )
	{
		return;
	}
	idList<mediaLayerTestCaseGPU_t> gpuCases;
	for( int i = 0; i < gradCases.Num(); i++ )
	{
		steerCase_t& c = gradCases[i];
		for( int k = 0; k < 4; k++ )
		{
			c.kind[k] = ML_F( c.kind[k] );
			c.shape[k] = ML_F( c.shape[k] );
		}
		c.q[0] = ML_F( c.q[0] );
		c.q[1] = ML_F( c.q[1] );
		c.width = ML_F( c.width );
		mediaLayerTestCaseGPU_t& g = gpuCases.Alloc();
		memset( &g, 0, sizeof( g ) );
		g.footprint[1] = 2.0f;
		g.from[0] = ( float )c.q[0];
		g.from[1] = ( float )c.q[1];
		g.from[2] = ( float )c.seed;
		g.to[3] = ( float )c.width;
		for( int k = 0; k < 4; k++ )
		{
			g.noise1[k] = ( float )c.kind[k];
			g.shape1[k] = ( float )c.shape[k];
		}
	}
	for( int i = 0; i < optCases.Num(); i++ )
	{
		ML_CaseToGPU( optCases[i], gpuCases.Alloc() );
	}
	idList<float> out;
	if( !ML_RunGPU( gpuCases, out ) )
	{
		common->Printf( "mediaLayersTest steerable gpu: NOT RUN\n" );
		return;
	}
	double worstN = 0.0, worstG = 0.0, worstOpt = 0.0;
	int overGradGpu = 0, overOptGpu = 0;
	for( int i = 0; i < gradCases.Num(); i++ )
	{
		const steerCase_t& c = gradCases[i];
		double n, gx, gy;
		bool valid;
		ML_SlotNoiseGrad( c.kind, c.shape, c.q[0], c.q[1], c.seed, c.width, n, gx, gy, valid );
		const double en = fabs( ( double )out[4 * i] - n );
		const double eg = ML_Max( fabs( ( double )out[4 * i + 1] - gx ), fabs( ( double )out[4 * i + 2] - gy ) ) / c.shape[0];
		worstN = ML_Max( worstN, ( en != en ) ? 1e30 : en );
		worstG = ML_Max( worstG, ( eg != eg ) ? 1e30 : eg );
		if( !( en <= 1e-4 ) || !( eg <= 1e-3 ) || out[4 * i + 3] != 1.0f )
		{
			overGradGpu++;
		}
	}
	for( int i = 0; i < optCases.Num(); i++ )
	{
		const mediaLayerCase_t& c = optCases[i];
		const double cpuTau = R_MediaLayerOpticalDepth( c.L, c.from, c.to, c.maxSteps, c.footprintH, c.footprintV, NULL, NULL, NULL );
		const int gIdx = gradCases.Num() + i;
		const double err = fabs( ( double )out[4 * gIdx] - cpuTau );
		worstOpt = ML_Max( worstOpt, ( err != err ) ? 1e30 : err );
		if( !( err <= 1e-3 ) )
		{
			overOptGpu++;
		}
	}
	common->Printf( "mediaLayersTest steerable gpu: %d grad (worst n %.3g g %.3g, %d over), %d opt (worst %.3g, %d over): %s\n",
					gradCases.Num(), worstN, worstG, overGradGpu, optCases.Num(), worstOpt, overOptGpu,
					( overGradGpu == 0 && overOptGpu == 0 ) ? "PASS" : "FAIL" );
}

CONSOLE_COMMAND( mediaLayersTest, "track M ( M1a ): the layer core's CPU twin against the model's fixed cases ( within 1e-9 ); 'gpu' also runs the test kernel against the CPU twin ( within 1e-4 in optical depth )", NULL )
{
	const double cpuBound = 1e-9;
	const double gpuBound = 1e-4;
	idList<double> cpuTau;
	cpuTau.SetNum( MEDIA_LAYER_TEST_CASES );
	double worst = 0.0;
	int worstCase = -1;
	int stepMismatch = 0;
	int failed = 0;
	for( int i = 0; i < MEDIA_LAYER_TEST_CASES; i++ )
	{
		const double* row = mediaLayerTestCases[i];
		mediaLayerCore_t L;
		ML_CaseLayer( row, L );
		int steps = 0;
		double cut = 0.0;
		double cutI = 0.0;
		cpuTau[i] = R_MediaLayerOpticalDepth( L, &row[16], &row[19], ( int )row[22], row[23], row[24], &steps, &cut, &cutI );
		const double err = fabs( cpuTau[i] - row[25] );
		if( err > worst || worstCase < 0 )
		{
			worst = err;
			worstCase = i;
		}
		if( steps != ( int )row[26] || fabs( cut - row[27] ) > 1e-9 * ML_Max( 1.0, fabs( row[27] ) ) || fabs( cutI - row[28] ) > 1e-9 * ML_Max( 1.0, fabs( row[28] ) ) )
		{
			stepMismatch++;
		}
		if( err > cpuBound )
		{
			if( failed < 8 )
			{
				common->Printf( "mediaLayersTest cpu: case %d shape %d: cpu %.17g model %.17g ( %.3g )\n", i, L.shape, cpuTau[i], row[25], err );
			}
			failed++;
		}
	}
	common->Printf( "mediaLayersTest cpu: %d cases, worst |cpu - model| %.3g ( case %d, tau %.6g ), %d over %g, %d with other steps or cut: %s\n",
					MEDIA_LAYER_TEST_CASES, worst, worstCase, mediaLayerTestCases[worstCase][25], failed, cpuBound, stepMismatch,
					( failed == 0 && stepMismatch == 0 ) ? "PASS" : "FAIL" );

	if( args.Argc() < 2 || idStr::Icmp( args.Argv( 1 ), "gpu" ) != 0 )
	{
		ML_SlabTest( false );		// lane L S1: the closed form's CPU checks
		ML_GradTest( false );		// lane L S1 ( the billows )
		ML_BillowTest( false );		// lane L B2 ( the billows rebuilt )
		ML_SteerableTest( false );	// WP-R5b: steerable Perlin CPU checks
		return;
	}
	// the table's cases rounded to float ( as M1a ), then M1c's cases ( made in float )
	idList<mediaLayerTestCaseGPU_t> gpuCases;
	gpuCases.SetNum( MEDIA_LAYER_TEST_CASES );
	for( int i = 0; i < MEDIA_LAYER_TEST_CASES; i++ )
	{
		double row[MEDIA_LAYER_TEST_COLUMNS];
		for( int k = 0; k < MEDIA_LAYER_TEST_COLUMNS; k++ )
		{
			row[k] = ( double )( float )mediaLayerTestCases[i][k];
		}
		mediaLayerCase_t c;
		ML_CaseFromRow( row, c );
		ML_CaseToGPU( c, gpuCases[i] );
	}
	idList<mediaLayerCase_t> m1c;
	idList<bool> m1cExact;
	ML_MakeM1cCases( m1c, m1cExact );
	for( int i = 0; i < m1c.Num(); i++ )
	{
		ML_CaseToGPU( m1c[i], gpuCases.Alloc() );
	}
	idList<float> gpu;
	if( !ML_RunGPU( gpuCases, gpu ) )
	{
		common->Printf( "mediaLayersTest gpu: NOT RUN\n" );
		return;
	}
	// the GPU takes the case in float: the CPU twin is run again on the same float inputs, so the comparison measures
	// the shader's arithmetic, not the rounding of the case ( printed apart as the drift of the inputs )
	// The band: the CPU twin with both ends' coordinates one float step lower and higher ( heights, then plan ). A ray
	// grazing a hard dome far from the volume's centre can flip within that step ( Neon's case: 2.7e-5 under the top of a
	// 2,000-unit sphere ), where no float evaluation can tell the answers apart; the second verdict allows that and nothing
	// more. Steps and cuts are compared with the CPU twin's on the same float inputs.
	double worstDrift = 0.0;
	idList<double> cpuLo;
	idList<double> cpuHi;
	idList<int> cpuSteps;
	idList<double> cpuCuts;
	cpuLo.SetNum( MEDIA_LAYER_TEST_CASES );
	cpuHi.SetNum( MEDIA_LAYER_TEST_CASES );
	cpuSteps.SetNum( MEDIA_LAYER_TEST_CASES );
	cpuCuts.SetNum( 2 * MEDIA_LAYER_TEST_CASES );
	for( int i = 0; i < MEDIA_LAYER_TEST_CASES; i++ )
	{
		double row[MEDIA_LAYER_TEST_COLUMNS];
		for( int k = 0; k < MEDIA_LAYER_TEST_COLUMNS; k++ )
		{
			row[k] = ( double )( float )mediaLayerTestCases[i][k];
		}
		mediaLayerCore_t L;
		ML_CaseLayer( row, L );
		const double rounded = R_MediaLayerOpticalDepth( L, &row[16], &row[19], ( int )row[22], row[23], row[24], &cpuSteps[i], &cpuCuts[2 * i], &cpuCuts[2 * i + 1] );
		worstDrift = ML_Max( worstDrift, fabs( rounded - cpuTau[i] ) );
		cpuTau[i] = rounded;
		cpuLo[i] = rounded;
		cpuHi[i] = rounded;
		for( int shift = 0; shift < 4; shift++ )
		{
			double from[3] = { row[16], row[17], row[18] };
			double to[3] = { row[19], row[20], row[21] };
			const float toward = ( shift & 1 ) ? 1e30f : -1e30f;
			const int first = ( shift < 2 ) ? 2 : 0;
			const int last = ( shift < 2 ) ? 2 : 1;
			for( int k = first; k <= last; k++ )
			{
				from[k] = ( double )nextafterf( ( float )from[k], toward );
				to[k] = ( double )nextafterf( ( float )to[k], toward );
			}
			const double shifted = R_MediaLayerOpticalDepth( L, from, to, ( int )row[22], row[23], row[24], NULL, NULL, NULL );
			cpuLo[i] = ML_Min( cpuLo[i], shifted );
			cpuHi[i] = ML_Max( cpuHi[i], shifted );
		}
	}
	common->Printf( "mediaLayersTest gpu: the CPU twin on the cases rounded to float moves by %.3g at most\n", worstDrift );
	worst = 0.0;
	worstCase = -1;
	failed = 0;
	stepMismatch = 0;
	double worstRel = 0.0;
	for( int i = 0; i < MEDIA_LAYER_TEST_CASES; i++ )
	{
		const double err = fabs( ( double )gpu[4 * i] - cpuTau[i] );
		if( err > worst || worstCase < 0 || err != err )
		{
			worst = ( err != err ) ? 1e30 : err;
			worstCase = i;
		}
		worstRel = ML_Max( worstRel, err / ML_Max( cpuTau[i], 0.05 ) );
		const double cutTol = 1e-4 * ML_Max( 1.0, ML_Max( fabs( cpuCuts[2 * i] ), fabs( cpuCuts[2 * i + 1] ) ) );
		if( ( int )gpu[4 * i + 1] != cpuSteps[i] || fabs( ( double )gpu[4 * i + 2] - cpuCuts[2 * i] ) > cutTol || fabs( ( double )gpu[4 * i + 3] - cpuCuts[2 * i + 1] ) > cutTol )
		{
			stepMismatch++;
		}
		if( !( err <= gpuBound ) )
		{
			if( failed < 8 )
			{
				common->Printf( "mediaLayersTest gpu: case %d shape %d: gpu %.9g cpu %.9g ( %.3g ), steps %d / %d\n", i, ( int )mediaLayerTestCases[i][0],
								gpu[4 * i], cpuTau[i], err, ( int )gpu[4 * i + 1], cpuSteps[i] );
			}
			failed++;
		}
	}
	common->Printf( "mediaLayersTest gpu: %d cases, worst |gpu - cpu| %.3g ( case %d, tau %.6g ), worst relative %.3g, %d over %g, %d with other steps or cuts: %s\n",
					MEDIA_LAYER_TEST_CASES, worst, worstCase, cpuTau[worstCase], worstRel, failed, gpuBound, stepMismatch, ( failed == 0 && stepMismatch == 0 ) ? "PASS" : "FAIL" );
	int outside = 0;
	for( int i = 0; i < MEDIA_LAYER_TEST_CASES; i++ )
	{
		const double g = ( double )gpu[4 * i];
		if( !( g >= cpuLo[i] - gpuBound && g <= cpuHi[i] + gpuBound ) )
		{
			outside++;
		}
	}
	common->Printf( "mediaLayersTest gpu: %d cases outside the CPU twin's band ( coordinates one float step either way ) by more than %g: %s\n",
					outside, gpuBound, ( outside == 0 ) ? "PASS" : "FAIL" );

	// M1c: the cases of V4's 2D slots and the rim over the dome's height: the CPU twin against the brute force, the GPU
	// against the CPU twin ( strict and in the band, as above )
	double worstExact = 0.0, worstNoisy = 0.0, worstGpu = 0.0;
	int overExact = 0, overNoisy = 0, overGpu = 0, outsideBand = 0, m1cSteps = 0, numExact = 0;
	for( int i = 0; i < m1c.Num(); i++ )
	{
		const mediaLayerCase_t& c = m1c[i];
		int steps = 0;
		double cE = 0.0, cI = 0.0;
		const double tau = R_MediaLayerOpticalDepth( c.L, c.from, c.to, c.maxSteps, c.footprintH, c.footprintV, &steps, &cE, &cI );
		const double brute = ML_BruteForce( c );
		const double errB = fabs( tau - brute );
		if( m1cExact[i] )
		{
			numExact++;
			worstExact = ML_Max( worstExact, errB );
			if( errB > 1e-3 )
			{
				overExact++;
				common->Printf( "mediaLayersTest m1c: exact case %d shape %d: march %.9g brute %.9g ( %.3g )\n", i, c.L.shape, tau, brute, errB );
			}
		}
		else
		{
			worstNoisy = ML_Max( worstNoisy, errB );
			if( errB > 0.02 )
			{
				overNoisy++;
				common->Printf( "mediaLayersTest m1c: noisy case %d shape %d edge %d: march %.9g brute %.9g ( %.3g ), steps %d\n", i, c.L.shape, ( int )c.L.noise3[0], tau, brute, errB, steps );
			}
		}
		const int g = MEDIA_LAYER_TEST_CASES + i;
		const double errG = fabs( ( double )gpu[4 * g] - tau );
		worstGpu = ML_Max( worstGpu, ( errG != errG ) ? 1e30 : errG );
		if( ( int )gpu[4 * g + 1] != steps )
		{
			m1cSteps++;
		}
		if( !( errG <= gpuBound ) )
		{
			overGpu++;
			double lo = tau, hi = tau;
			for( int shift = 0; shift < 4; shift++ )
			{
				double from[3] = { c.from[0], c.from[1], c.from[2] };
				double to[3] = { c.to[0], c.to[1], c.to[2] };
				const float toward = ( shift & 1 ) ? 1e30f : -1e30f;
				const int first = ( shift < 2 ) ? 2 : 0;
				const int last = ( shift < 2 ) ? 2 : 1;
				for( int k = first; k <= last; k++ )
				{
					from[k] = ( double )nextafterf( ( float )from[k], toward );
					to[k] = ( double )nextafterf( ( float )to[k], toward );
				}
				const double shifted = R_MediaLayerOpticalDepth( c.L, from, to, c.maxSteps, c.footprintH, c.footprintV, NULL, NULL, NULL );
				lo = ML_Min( lo, shifted );
				hi = ML_Max( hi, shifted );
			}
			const double gv = ( double )gpu[4 * g];
			const bool inBand = gv >= lo - gpuBound && gv <= hi + gpuBound;
			outsideBand += inBand ? 0 : 1;
			if( overGpu <= 8 )
			{
				common->Printf( "mediaLayersTest m1c: gpu case %d shape %d edge %d: gpu %.9g cpu %.9g ( %.3g )%s, steps %d / %d\n", i, c.L.shape, ( int )c.L.noise3[0],
								gpu[4 * g], tau, errG, inBand ? " in the band" : "", ( int )gpu[4 * g + 1], steps );
			}
		}
	}
	common->Printf( "mediaLayersTest m1c: %d exact cases ( the rim over the dome's height, no noise ) against the brute force: worst %.3g, %d over 1e-3: %s\n",
					numExact, worstExact, overExact, ( overExact == 0 ) ? "PASS" : "FAIL" );
	common->Printf( "mediaLayersTest m1c: %d noisy cases ( V4's 2D slots ) against the brute force of the same cut field: worst %.3g, %d over 0.02: %s\n",
					m1c.Num() - numExact, worstNoisy, overNoisy, ( overNoisy == 0 ) ? "PASS" : "FAIL" );
	common->Printf( "mediaLayersTest m1c: gpu against the cpu twin, %d cases: worst %.3g, %d over %g, %d with other steps: %s; outside the band %d: %s\n",
					m1c.Num(), worstGpu, overGpu, gpuBound, m1cSteps, ( overGpu == 0 && m1cSteps == 0 ) ? "PASS" : "FAIL", outsideBand, ( outsideBand == 0 ) ? "PASS" : "FAIL" );
	ML_SlabTest( true );		// lane L S1
	ML_GradTest( true );		// lane L S1 ( the billows )
	ML_BillowTest( true );		// lane L B2 ( the billows rebuilt )
	ML_SteerableTest( true );	// WP-R5b: steerable Perlin CPU + GPU parity
}
