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
		n = ML_Noise( x, y, L.noiseFreq, L.noiseSeed, W.edgeCut ) - 0.5 + L.noiseBias;
		const double k = ML_Clamp( span / ( L.edgeTop + L.edgeBottom ), 0.0, 1.0 );
		c = c + L.edgeTop * n * k;
		f = f - L.edgeBottom * n * k;
	}
	m = 1.0;
	if( L.rim > 0.0 )
	{
		m = m * ML_Clamp( ML_PlanInset( L, x, y ) / L.rim, 0.0, 1.0 );
	}
	if( L.interior != 0.0 )
	{
		m = m * ( 1.0 - L.interior * ML_Noise( x, y, L.interiorFreq, 5.0, W.interiorCut ) );
	}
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
static void ML_StepPlan( mediaLayerWork_t& W, const double plan, const int nmax, const double footprint, int& N )
{
	const mediaLayerCore_t& L = *W.core;
	const double tol = ML_Max( 0.25 * W.softness, 0.5 );
	const double A = L.edgeTop + L.edgeBottom;
	double needE = 0.0;
	double needI = 0.0;
	if( A > 0.0 )
	{
		needE = plan * ( 1.98 * L.noiseFreq ) * sqrt( A / ( 8.0 * tol ) );		// 2 pi / P = 1.98 freq: freq = 0 divides nothing
	}
	if( L.interior != 0.0 )
	{
		needI = plan * ( 1.98 * L.interiorFreq ) * sqrt( L.interior / 0.16 );
	}
	double need = ML_Max( 1.0, ML_Max( needE, needI ) );
	if( L.rim != 0.0 )
	{
		need = ML_Max( need, plan / ( 0.5 * L.rim ) );
	}
	N = ( int )ML_Min( ML_Max( ceil( need - 1e-9 ), 1.0 ), ( double )nmax );
	// ( need / N ) P / 2 with the period cancelled
	W.edgeCut = ( A > 0.0 ) ? ML_Max( 2.0 * footprint, ML_PI * plan * sqrt( A / ( 8.0 * tol ) ) / N ) : 2.0 * footprint;
	W.interiorCut = ( L.interior != 0.0 ) ? ML_Max( 2.0 * footprint, ML_PI * plan * sqrt( L.interior / 0.16 ) / N ) : 2.0 * footprint;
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
		}
		else
		{
			E = IS - dt * Sm;
		}
		E += seg / fr.qn;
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
		double cand[5];
		int numCand = 0;
		double radii[2];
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
			if( rim < scale )
			{
				radii[numRadii++] = 1.0 - rim / scale;							// |P| at the band's inner edge
			}
			cand[numCand++] = -fr.s0 / fr.qn;									// the nearest approach
		}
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
static double ML_RampIntegral( const double A, const double l0, const double l1, const double w, const mediaLayerLine_t* fr,
							   const double ua, const double ub, const double mm0, const double dm )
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
		const double full = du * mm;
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
			double IS = 0.0, E = 0.0, J1 = 0.0;
			if( fr != NULL && A != 0.0 )
			{
				ML_IntSqrt( *fr, pa, pb, IS, E, J1 );
			}
			part = ( mm * ( xm * du + A * E ) + dm * ( A * J1 + l1 * du * du * du / 12.0 ) ) / w + 0.5 * full;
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
};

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
		const double piece = ML_RampIntegral( Ac, st.lc0, st.lc1, w, fr, ua, ub, st.m0, st.dm ) - ML_RampIntegral( Af, st.lf0, st.lf1, w, fr, ua, ub, st.m0, st.dm );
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
static double ML_ThicknessAt( const mediaLayerCore_t& L, const double x, const double y, const double scale )
{
	return scale;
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
	if( Q[0] * Q[0] + Q[1] * Q[1] < 1e-20 )
	{
		st.lc0 = cs[0] - pa[2];
		st.lc1 = ( cs[1] - cs[0] ) - dz;
		st.lf0 = fs[0] - pa[2];
		st.lf1 = ( fs[1] - fs[0] ) - dz;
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
}

// the test kernel's case: media_layers_test.cs.hlsl's mediaLayerTestCase_t, seven float4s
struct mediaLayerTestCaseGPU_t
{
	float	shape[4];		// kind, half extents
	float	span[4];		// layerBottom, layerTop, density, softness
	float	edge[4];		// edgeTop, edgeBottom, noiseFreq, noiseSeed
	float	edge2[4];		// noiseBias, rim, interior, interiorFreq
	float	from[4];		// p0, maxSteps
	float	to[4];			// p1, footprintH
	float	footprint[4];	// footprintV
};
compile_time_assert( sizeof( mediaLayerTestCaseGPU_t ) == 112 );

/*
====================
ML_RunGPU

Runs the test kernel over the table's cases and writes tau, the step count and the cut to out ( four floats a case ).
Cold code: its own command list, waited on, on the main thread where the backend runs ( as fogProbe ).
====================
*/
static bool ML_RunGPU( idList<float>& out )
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

	idList<mediaLayerTestCaseGPU_t> cases;
	cases.SetNum( MEDIA_LAYER_TEST_CASES );
	for( int i = 0; i < MEDIA_LAYER_TEST_CASES; i++ )
	{
		const double* row = mediaLayerTestCases[i];
		mediaLayerTestCaseGPU_t& c = cases[i];
		for( int k = 0; k < 4; k++ )
		{
			c.shape[k] = ( float )row[k];
			c.span[k] = ( float )row[4 + k];
			c.edge[k] = ( float )row[8 + k];
			c.edge2[k] = ( float )row[12 + k];
			c.from[k] = ( float )row[16 + k];
			c.footprint[k] = 0.0f;
		}
		c.from[3] = ( float )row[22];
		c.to[0] = ( float )row[19];
		c.to[1] = ( float )row[20];
		c.to[2] = ( float )row[21];
		c.to[3] = ( float )row[23];
		c.footprint[0] = ( float )row[24];
	}

	nvrhi::BufferDesc caseDesc;
	caseDesc.byteSize = sizeof( mediaLayerTestCaseGPU_t ) * MEDIA_LAYER_TEST_CASES;
	caseDesc.structStride = sizeof( mediaLayerTestCaseGPU_t );
	caseDesc.debugName = "MediaLayers test cases";
	caseDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	caseDesc.keepInitialState = true;
	nvrhi::BufferHandle caseBuffer = device->createBuffer( caseDesc );

	nvrhi::BufferDesc outDesc;
	outDesc.byteSize = 16 * MEDIA_LAYER_TEST_CASES;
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
	nvrhi::ComputePipelineHandle pipeline = device->createComputePipeline( pipelineDesc );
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
	commandList->dispatch( ( MEDIA_LAYER_TEST_CASES + 63 ) / 64, 1, 1 );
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
	out.SetNum( 4 * MEDIA_LAYER_TEST_CASES );
	memcpy( out.Ptr(), data, sizeof( float ) * 4 * MEDIA_LAYER_TEST_CASES );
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
		return;
	}
	idList<float> gpu;
	if( !ML_RunGPU( gpu ) )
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
}
