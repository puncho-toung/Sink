// media_layers.inc.hlsl - the layer core of track M ( placed volumes as layered height fields, WP-M1a ).
//
// A volume's shape is a floor and a ceiling over its outline seen from above; a layer is the medium between fractions of
// that height, its surfaces moved by 2D noise and blurred over its softness. MediaLayerOpticalDepth is the optical depth
// of one layer along a segment of the volume's frame, in closed form between cuts: inside each step the shape's own
// dome is exact ( c0 = h0 + ezp sqrt( 1 - |P|^2 ) over a plan region ) and only the noise is linear.
//
// This file stands alone: it includes nothing and reads no resource or constant, so any kernel of any renderer can
// call it ( the GPU test kernel media_layers_test.cs.hlsl includes it and nothing else, which is the check ).
// It is the float port of the reference model ( plans/renderer-upgrade/media-heightfield-2026-12-02/tools/
// layers_model.py, tau_layer ); its CPU twin in double is renderer/MediaLayers.cpp. A change here is a change in all
// three, and the model's case table ( renderer/MediaLayersCases.h ) is exported again. Every closed form is written in
// the step's own line frame ( s from the point nearest the region's centre ), so that nothing cancels near a rim in float.

#ifndef MEDIA_LAYERS_INC_HLSL
#define MEDIA_LAYERS_INC_HLSL

// M1c: the 2D form of V4's noise slots ( it includes nothing and reads no resource either )
#include "builtin/media/media_noise.inc.hlsl"

#define MEDIA_SHAPE_BOX			0
#define MEDIA_SHAPE_ELLIPSOID	1	// a sphere when the radii match
#define MEDIA_SHAPE_CAPSULE_X	2	// lying along x: radius ey ( = ez ), total half length ex
#define MEDIA_SHAPE_CAPSULE_Z	3	// standing on z: radius ex ( = ey ), total half height ez

#define ML_PI			3.14159265358979323846
#ifndef ML_MAX_STEPS
#define ML_MAX_STEPS	16			// the step rule's cap: 4 for a short piece of a ray, 16 for a long segment ( a kernel of short pieces defines 4 first, M1b )
#endif
#define ML_MAX_KNOTS	16			// a box's ten rim kinks and four penumbra band edges ( lane L S1, ML_BAND_KNOTS ); a lying capsule's two borders and seven crossings a region
// review L-12: the array of this size holds the knots alone ( the even steps are merged as the march goes, M1b ), and the CPU twin
// keeps 24 of them ( MediaLayers.cpp, ML_MAX_KNOTS ): at most 24 here, where 16 steps made it 33 floats live across the march in
// the look and field kernels. The kernels of 4 steps keep their 21 ( their blobs do not change )
#if ( ML_MAX_STEPS + 1 + ML_MAX_KNOTS ) > 24
#define ML_MAX_TS		24
#else
#define ML_MAX_TS		( ML_MAX_STEPS + 1 + ML_MAX_KNOTS )
#endif

// one layer in its volume's frame ( z up ), plain units
struct mediaLayerCore_t
{
	float4	shape;		// x the kind ( MEDIA_SHAPE_* ), yzw the half extents
	float4	span;		// x layerBottom, y layerTop ( fractions 0..1 of the shape's height ), z density ( per unit ), w softness ( units )
	float4	edge;		// x edgeTop, y edgeBottom ( units the edge noise moves the ceiling up and the floor down ), z noise frequency, w noise seed
	float4	edge2;		// x noise bias, y rim ( units of the fade toward the outline, 0 none ), z interior noise amount ( 0 off ), w its frequency
	float4	info;		// M1c: x the element index ( the caller's element table; the core does not read it ), y the anchor of the thickness
						// scale ( 0 the floor stays, 1 the ceiling stays ), z the rim's form ( 0 the plan inset, 1 the dome's height ), w 0
	float4	noise3;		// M1c: slot 3, the edge: x type ( MEDIA_NOISE_*; its frequency and seed are edge.zw ), y octaves, z gain, w metric
	float4	noise1;		// M1c: slot 1, the density: x type, y op, z octaves, w metric ( MEDIA_NOISE_TEST: the stand-in, edge2.zw )
	float4	shape1;		//		x frequency ( cells a unit ), y gain, z strength, w bias
	float4	noise2;		// M1c: slot 2, as slot 1
	float4	shape2;
#if MEDIA_LAYERS_LOOK
	float4	look0;		// the look bite: x, y the penumbra's share of each half extent ( a round outline takes x ), z the falloff curve
						// ( 0 linear, 1 smooth, 2 exponential ), w the tail above a flat top ( units, 0 none )
	float4	look1;		// x the outline noise ( units it moves the outline inward ), y its frequency ( 1 / its cell ), z 1 = the edge
						// noise keeps its full reach up to the outline, w 0
#endif
};

#if MEDIA_LAYERS_LOOK
// the look bite's options ( the caller sets them once a thread before the first layer; froxel_media_layers_look.cs.hlsl )
static float	g_MediaTolScale = 1.0;				// the step rule's tolerances times this
static float	g_MediaDetail = 0.0;				// 1: the octaves the step rule cuts are held over the piece at its middle
static float2	g_MediaDetailOffset = float2( 0.0, 0.0 );	// that held detail: x the edge noise, y the density ( per layer and piece )
#if MEDIA_LAYERS_FIELD
static bool	g_MediaTopHeld = true;				// WP-B1b: a top noise holds its cut octaves ( 0: cut, the CPU twin's form )
static float2	g_MediaNoiseOffset = float2( 0.0, 0.0 );	// WP-B1b: the volume's plan origin in the world ( the blanket's frame is recentred on the eye )
#endif
static float	g_MediaFootprint = 0.0;				// the piece's footprint across the view ( the outline noise's cut )
static float	g_MediaTail = 0.0;					// the tail of the layer in work ( a box's; 0 none )
#define ML_TOL( v )	( ( v ) * g_MediaTolScale )
#else
#define ML_TOL( v )	( v )
#endif

#if MEDIA_LAYERS_LOOK
// the look bite: the layer as the view's buffer stores it ( mediaGpuLayer_t, 160 bytes, the M1c kernel's stride ); the look keys
// come from a second buffer, two lanes a layer
struct mediaLayerStored_t
{
	float4	shape;
	float4	span;
	float4	edge;
	float4	edge2;
	float4	info;
	float4	noise3;
	float4	noise1;
	float4	shape1;
	float4	noise2;
	float4	shape2;
};

mediaLayerCore_t MediaLayerFromStored( mediaLayerStored_t s, float4 look0, float4 look1 )
{
	mediaLayerCore_t L;
	L.shape = s.shape;
	L.span = s.span;
	L.edge = s.edge;
	L.edge2 = s.edge2;
	L.info = s.info;
	L.noise3 = s.noise3;
	L.noise1 = s.noise1;
	L.shape1 = s.shape1;
	L.noise2 = s.noise2;
	L.shape2 = s.shape2;
	L.look0 = look0;
	L.look1 = look1;
	return L;
}
#endif

// a plan region: the ceiling is h0 + ezp sqrt( 1 - |P|^2 ), P = ( ( x - cx ) ix, y iy ); the floor its mirror
struct mediaLayerRegion_t
{
	int		index;		// a lying capsule's -x end 0, middle 1, +x end 2
	float	cx;
	float	ix;
	float	iy;
	float	h0;
	float	ezp;
};

// a step's plan line: s = s0 + qn t from the point nearest the centre ( distance h ); rho = sqrt( 1 - h^2 );
// the dome is S = sqrt( ( rho - |s| ) ( rho + |s| ) )
struct mediaLayerLine_t
{
	float	s0;
	float	qn;
	float	h;
	float	rho;
};

/*
	The edge and interior noise: the model's stand-in of two products of sines, 0..1. A term whose period is under the
	cut is left out, faded in up to twice the cut. WP-M1c replaces this one function with the 2D form of V4's slots.
*/
float MediaLayerNoise( float x, float y, float freq, float seed, float cut )
{
	float keep1 = 1.0;
	float keep2 = 1.0;
	if( cut > 0.0 )
	{
		keep1 = saturate( ( 2.0 * ML_PI / ( freq * 1.28 ) - cut ) / max( cut, 1e-9 ) );
		keep2 = saturate( ( 2.0 * ML_PI / ( freq * 1.98 ) - cut ) / max( cut, 1e-9 ) );
	}
	const float a = sin( freq * x + 0.3 + seed ) * sin( freq * y * 0.8 + 1.1 + seed );
	const float b = sin( freq * 1.7 * ( x + 0.6 * y ) + 2.0 + seed );
	return 0.5 + 0.3 * keep1 * a + 0.2 * keep2 * b;
}

// the undisplaced shape's ceiling at a plan point the march has clipped to the outline ( rounding there must not empty a column )
float MediaLayerShapeCeiling( mediaLayerCore_t L, float x, float y )
{
	const float3 e = L.shape.yzw;
	const int kind = int( L.shape.x );
	if( kind == MEDIA_SHAPE_BOX )
	{
		return e.z;
	}
	if( kind == MEDIA_SHAPE_ELLIPSOID )
	{
		const float2 p = float2( x / e.x, y / e.y );
		return e.z * sqrt( max( 1.0 - dot( p, p ), 0.0 ) );
	}
	if( kind == MEDIA_SHAPE_CAPSULE_X )
	{
		const float r = e.y;
		const float Lh = e.x - r;
		const float2 p = float2( x - clamp( x, -Lh, Lh ), y ) / r;
		return r * sqrt( max( 1.0 - dot( p, p ), 0.0 ) );
	}
	const float r = e.x;
	const float2 p = float2( x, y ) / r;
	return ( e.z - r ) + r * sqrt( max( 1.0 - dot( p, p ), 0.0 ) );
}

// how far inside the outline a plan point lies ( units, 0 on the rim )
float MediaLayerPlanInset( mediaLayerCore_t L, float x, float y )
{
	const float3 e = L.shape.yzw;
	const int kind = int( L.shape.x );
	if( kind == MEDIA_SHAPE_BOX )
	{
		return min( e.x - abs( x ), e.y - abs( y ) );
	}
	if( kind == MEDIA_SHAPE_ELLIPSOID )
	{
		return ( 1.0 - length( float2( x / e.x, y / e.y ) ) ) * min( e.x, e.y );
	}
	if( kind == MEDIA_SHAPE_CAPSULE_X )
	{
		const float Lh = e.x - e.y;
		return e.y - length( float2( x - clamp( x, -Lh, Lh ), y ) );
	}
	return e.x - length( float2( x, y ) );
}

// M1c: a layer's noise seed ( edge.w ), the slots in use, the rim's form
uint MediaLayerSeed( mediaLayerCore_t L )
{
	return uint( max( L.edge.w, 0.0 ) ) * 131u + 7u;
}

bool MediaLayerIsSlot( float type )
{
	const uint t = uint( type );
	return ( t >= MEDIA_NOISE_FBM && t <= MEDIA_NOISE_CURL ) || t == MEDIA_NOISE_STEERABLE;
}

bool MediaLayerHasDensitySlots( mediaLayerCore_t L )
{
	return MediaLayerIsSlot( L.noise1.x ) || MediaLayerIsSlot( L.noise2.x );
}

// the rim over the dome's height ( m = c0 / rim in the band ): exact in closed form on an ellipsoid and a lying capsule; a box
// and a standing capsule keep the plan inset ( a box has no dome; a standing capsule's wall is as high as its middle )
bool MediaLayerRimByHeight( mediaLayerCore_t L )
{
	const int kind = int( L.shape.x );
	return L.info.z > 0.5 && L.edge2.y > 0.0 && ( kind == MEDIA_SHAPE_ELLIPSOID || kind == MEDIA_SHAPE_CAPSULE_X );
}

// the edge noise, 0 .. 1 ( slot 3; the stand-in for the core's fixed cases ), cut at width
float MediaLayerEdgeNoise( mediaLayerCore_t L, float x, float y, float width )
{
#if defined( ML_NO_NOISE ) && ML_NO_NOISE
	return 0.5;
#else
	const uint t3 = uint( L.noise3.x );
	if( t3 == MEDIA_NOISE_TEST )
	{
		return MediaLayerNoise( x, y, L.edge.z, L.edge.w, width );
	}
	if( !( ( t3 >= MEDIA_NOISE_FBM && t3 <= MEDIA_NOISE_PERLINWORLEY ) || t3 == MEDIA_NOISE_STEERABLE ) )
	{
		return 0.5;
	}
#if MEDIA_LAYERS_FIELD
	// WP-B1b: the noise fixed in the world ( the blanket ), moved by its drift along x ( info.w, 0 at rest )
	return MediaSlotNoise( float4( L.noise3.x, 0.0, L.noise3.y, L.noise3.w ), float4( L.edge.z, L.noise3.z, 0.0, 0.0 ), float2( x, y ) + g_MediaNoiseOffset - float2( L.info.w, 0.0 ), MediaLayerSeed( L ), width );
#else
	return MediaSlotNoise( float4( L.noise3.x, 0.0, L.noise3.y, L.noise3.w ), float4( L.edge.z, L.noise3.z, 0.0, 0.0 ), float2( x, y ), MediaLayerSeed( L ), width );
#endif
#endif
}

#if MEDIA_LAYERS_LOOK
// the look bite: the emitter's falloff curves ( emitter.inc.hlsl EMFalloffCurve, k = 4 ) on s, 0 at the outline, 1 inside the band
float MediaLayerFalloff( float s, float curve )
{
	const float u = 1.0 - saturate( s );
	if( curve > 1.5 )
	{
		const float w = saturate( 1.0 - u * u * u * u );
		return ( w * w ) * exp( -4.0 * u );
	}
	if( curve > 0.5 )
	{
		return 1.0 - smoothstep( 0.0, 1.0, u );
	}
	return 1.0 - u;
}

// the look bite: the outline noise ( edge_noise ), 0 .. look1.x units: 2D fBm, three octaves, cut at the piece's footprint
float MediaLayerOutlineNoise( mediaLayerCore_t L, float x, float y )
{
#if defined( ML_NO_NOISE ) && ML_NO_NOISE
	return 0.0;
#else
	if( L.look1.x <= 0.0 )
	{
		return 0.0;
	}
	return L.look1.x * MediaNoiseOctaves( MEDIA_NOISE_FBM, float2( x, y ), L.look1.y, 3u, 0.5, 1.0, 0u, MediaLayerSeed( L ) + 200u, g_MediaFootprint );
#endif
}

// the look bite: on a dome the outline noise shaves the ceiling down and the floor up by up to look1.x units, fading in over
// twice that from the outline ( a cut of the plan outline itself stands straight walls on a dome seen from the side ); a box and
// a standing capsule ( whose side is a wall already ) take it as a plan cut ( MediaLayerSides )
float MediaLayerShave( mediaLayerCore_t L, float x, float y )
{
	const int kind = int( L.shape.x );
	if( L.look1.x <= 0.0 || kind == MEDIA_SHAPE_BOX || kind == MEDIA_SHAPE_CAPSULE_Z )
	{
		return 0.0;
	}
	const float fade = 1.0 - saturate( MediaLayerPlanInset( L, x, y ) / ( 2.0 * L.look1.x ) );
	return ( fade > 0.0 ) ? MediaLayerOutlineNoise( L, x, y ) * fade : 0.0;		// no noise read inside the band ( Neon's review )
}

// the look bite: one axis of a box's side ( d: the distance inside the outline, band: the penumbra's width; 0 a hard side )
float MediaLayerSideAxis( float d, float band, float curve )
{
	if( band <= 0.0 )
	{
		return ( d > 0.0 ) ? 1.0 : 0.0;
	}
	return MediaLayerFalloff( d / band, curve );
}

// the look bite: the placement's sides ( the unified design's 3.6, "A placement's penumbra" ): the fog thins over the
// penumbra's share of each half extent from the outline inward ( a box along each axis, a round outline radially ); on a box
// and a standing capsule the outline noise moves the outline inward by up to look1.x units
float MediaLayerSides( mediaLayerCore_t L, float x, float y )
{
	const float2 pen = L.look0.xy;
	const float3 e = L.shape.yzw;
	const int kind = int( L.shape.x );
	const float amount = L.look1.x;
	if( kind == MEDIA_SHAPE_BOX )
	{
		if( pen.x <= 0.0 && pen.y <= 0.0 && amount <= 0.0 )
		{
			return 1.0;
		}
		const float2 band = pen * e.xy;
		const float2 d = e.xy - abs( float2( x, y ) );
		// the noise only where it can reach ( Neon's review: none read deep inside )
		const float off = any( d < band + amount ) ? MediaLayerOutlineNoise( L, x, y ) : 0.0;
		return MediaLayerSideAxis( d.x - off, band.x, L.look0.z ) * MediaLayerSideAxis( d.y - off, band.y, L.look0.z );
	}
	const float scale = ( kind == MEDIA_SHAPE_ELLIPSOID ) ? min( e.x, e.y ) : ( ( kind == MEDIA_SHAPE_CAPSULE_X ) ? e.y : e.x );
	const float inset = MediaLayerPlanInset( L, x, y );
	float off = 0.0;
	if( kind == MEDIA_SHAPE_CAPSULE_Z && amount > 0.0 && inset < pen.x * scale + amount )
	{
		off = MediaLayerOutlineNoise( L, x, y );
	}
	if( pen.x <= 0.0 && off <= 0.0 )
	{
		return 1.0;
	}
	return MediaLayerSideAxis( inset - off, pen.x * scale, L.look0.z );
}
#endif

// the layer at a plan point of the clipped segment: x the raw floor, y the raw ceiling ( below the floor where the noise
// tears it ), z the modulation m, w the edge noise n ( less one half, plus the bias ). cuts: x edge noise, y interior.
// scale ( M1c ): the thickness scale at this point ( MediaLayerThicknessAt ), about the layer's anchor
float4 MediaLayerAt( mediaLayerCore_t L, float x, float y, float2 cuts, float scale )
{
	const float c0 = MediaLayerShapeCeiling( L, x, y );
	const float span = 2.0 * c0;
	float f = -c0 + L.span.x * span;
	float c = -c0 + L.span.y * span;
	float n = 0.0;
	if( L.edge.x != 0.0 || L.edge.y != 0.0 )
	{
#if MEDIA_LAYERS_LOOK
		n = saturate( MediaLayerEdgeNoise( L, x, y, cuts.x ) + g_MediaDetailOffset.x ) - 0.5 + L.edge2.x;		// the held detail stays in the noise's range
#else
		n = MediaLayerEdgeNoise( L, x, y, cuts.x ) - 0.5 + L.edge2.x;
#endif
#if MEDIA_LAYERS_LOOK
		// the edge noise to the outline: its reach falls with the square root of the shape's thickness, not linearly, so billows
		// stand on the dome nearly to its edge and still close on the outline ( a reach of 1 there would stand a wall of fog on it );
		// folded into n, so that the step's surfaces take it through its ends ( zone 2 is off for such a layer )
		if( L.look1.z > 0.5 )
		{
			n *= sqrt( saturate( span / ( L.edge.x + L.edge.y ) ) );
		}
		const float k = ( L.look1.z > 0.5 ) ? 1.0 : saturate( span / ( L.edge.x + L.edge.y ) );
#else
		const float k = saturate( span / ( L.edge.x + L.edge.y ) );
#endif
		c += L.edge.x * n * k;
		f -= L.edge.y * n * k;
	}
	float m = 1.0;
	if( L.edge2.y > 0.0 && !MediaLayerRimByHeight( L ) )
	{
		m *= saturate( MediaLayerPlanInset( L, x, y ) / L.edge2.y );
	}
#if !defined( ML_NO_NOISE ) || !ML_NO_NOISE
	const uint t1 = uint( L.noise1.x );
	if( t1 == MEDIA_NOISE_TEST )
	{
		if( L.edge2.z != 0.0 )
		{
			m *= 1.0 - L.edge2.z * MediaLayerNoise( x, y, L.edge2.w, 5.0, cuts.y );
		}
	}
	else if( MediaLayerHasDensitySlots( L ) )
	{
#if MEDIA_LAYERS_LOOK
		m *= saturate( MediaDensitySlots( L.noise1, L.shape1, L.noise2, L.shape2, float2( x, y ), MediaLayerSeed( L ) + 100u, cuts.y ) + g_MediaDetailOffset.y );
#else
		m *= MediaDensitySlots( L.noise1, L.shape1, L.noise2, L.shape2, float2( x, y ), MediaLayerSeed( L ) + 100u, cuts.y );
#endif
	}
#endif
#if MEDIA_LAYERS_LOOK
	m *= MediaLayerSides( L, x, y );
	{
		const float shave = MediaLayerShave( L, x, y );
		c -= shave;
		f += shave;
	}
#endif
	if( scale != 1.0 )
	{
		if( L.info.y < 0.5 )
		{
			c = f + scale * ( c - f );
		}
		else
		{
			f = c - scale * ( c - f );
		}
	}
	return float4( f, c, m, n );
}

// M1c: the game's departure at a plan point ( the unified design's 3.8: a second source, published by the game under the
// picture's own; empty until the physics build: 0 )
float MediaLayerGameDeparture( mediaLayerCore_t L, float x, float y )
{
	return 0.0;
}

// M1c: the thickness scale at a plan point of the layer ( the volume's frame ): the picture's departure ( today the caller's
// one number for the whole layer, 1 as authored; later the departure sheet, read at the step ends ) plus the game's. The
// sum is the scale exactly while the game's is 0
float MediaLayerThicknessAt( mediaLayerCore_t L, float x, float y, float scale )
{
	return scale + MediaLayerGameDeparture( L, x, y );
}

// the parameter range [ x, y ] of p0 -> p1 inside the box lo..hi; z > 0 when it is not empty
float3 MediaLayerClipBox( float3 p0, float3 p1, float3 lo, float3 hi )
{
	const float3 d = p1 - p0;
	float t0 = 0.0;
	float t1 = 1.0;
	[unroll]
	for( int i = 0; i < 3; i++ )
	{
		if( abs( d[i] ) < 1e-12 )
		{
			if( p0[i] < lo[i] || p0[i] > hi[i] )
			{
				return float3( 0.0, 0.0, 0.0 );
			}
			continue;
		}
		const float a = ( lo[i] - p0[i] ) / d[i];
		const float b = ( hi[i] - p0[i] ) / d[i];
		t0 = max( t0, min( a, b ) );
		t1 = min( t1, max( a, b ) );
	}
	return float3( t0, t1, t1 > t0 ? 1.0 : 0.0 );
}

// where the plan line p0 + t d ( in coordinates where the circle is the unit circle ) is inside it, clipped to [ 0, 1 ];
// z > 0 when it is. The roots of dd t^2 + 2 b t + C by the stable pair q / dd, C / q, with C = ( |p| - 1 )( |p| + 1 ) and
// the discriminant dd ( 1 - hp )( 1 + hp ), hp the line's distance from the centre: nothing cancels on a long line
// against a small circle. A line whose plan point hardly moves ( dd < 1e-10 ) is in or out whole.
float3 MediaLayerUnitDiscClip( float2 p0, float2 d )
{
	const float dd = dot( d, d );
	const float pl = length( p0 );
	if( dd < 1e-10 )
	{
		return float3( 0.0, 1.0, pl <= 1.0 ? 1.0 : 0.0 );
	}
	const float hp = abs( p0.x * d.y - p0.y * d.x ) / sqrt( dd );
	if( hp >= 1.0 )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	const float b = dot( p0, d );
	const float disc = sqrt( ( 1.0 - hp ) * ( 1.0 + hp ) * dd );
	const float C = ( pl - 1.0 ) * ( pl + 1.0 );
	const float q = -( b + ( b >= 0.0 ? disc : -disc ) );
	const float2 r = ( q != 0.0 ) ? float2( q / dd, C / q ) : float2( -disc / dd, disc / dd );
	const float t0 = max( min( r.x, r.y ), 0.0 );
	const float t1 = min( max( r.x, r.y ), 1.0 );
	return float3( t0, t1, t1 > t0 ? 1.0 : 0.0 );
}

// the parameter range of a -> b whose plan point lies in the outline ( convex: one interval ); z > 0 when not empty
float3 MediaLayerPlanClip( mediaLayerCore_t L, float3 a, float3 b )
{
	const float3 e = L.shape.yzw;
	const int kind = int( L.shape.x );
	const float3 d = b - a;
	if( kind == MEDIA_SHAPE_ELLIPSOID || kind == MEDIA_SHAPE_CAPSULE_Z )
	{
		const float2 rr = float2( e.x, kind == MEDIA_SHAPE_ELLIPSOID ? e.y : e.x );
		return MediaLayerUnitDiscClip( a.xy / rr, d.xy / rr );
	}
	if( kind == MEDIA_SHAPE_CAPSULE_X )
	{
		// the stadium: a rectangle and two discs; convex, so the union of their pieces is one interval
		const float r = e.y;
		const float Lh = e.x - r;
		float3 iv = MediaLayerClipBox( a, b, float3( -Lh, -r, -1e30 ), float3( Lh, r, 1e30 ) );
		[unroll]
		for( int side = 0; side < 2; side++ )
		{
			const float3 h = MediaLayerUnitDiscClip( float2( a.x - ( ( side != 0 ) ? Lh : -Lh ), a.y ) / r, d.xy / r );
			if( h.z > 0.0 )
			{
				iv = ( iv.z > 0.0 ) ? float3( min( iv.x, h.x ), max( iv.y, h.y ), 1.0 ) : h;
			}
		}
		return iv;
	}
	return MediaLayerClipBox( a, b, float3( -e.x, -e.y, -1e30 ), float3( e.x, e.y, 1e30 ) );
}

/*
	THE STEP RULE: x the step count, y the edge noise's cut, z the interior noise's cut. A linear surface inside a step
	of plan length h misses a sine of amplitude A and period P by at most A ( 2 pi / P )^2 h^2 / 8; that is kept under
	max( softness / 4, 0.5 ) for the edge noise and 0.02 of the density for the interior noise; steps stay under half
	the rim. N = ceil( need ), capped. The cut is half the period N steps can follow: it leaves the noise alone while
	need <= N and fades the finest term out between need = cap and twice the cap, continuously.
*/
float3 MediaLayerStepPlan( mediaLayerCore_t L, float softness, float plan, int nmax, float footprint )
{
	const float tol = ML_TOL( max( 0.25 * softness, 0.5 ) );
	const float A = L.edge.x + L.edge.y;
	const bool testEdge = uint( L.noise3.x ) == MEDIA_NOISE_TEST;
	const bool testInterior = uint( L.noise1.x ) == MEDIA_NOISE_TEST;
	const bool slotEdge = !testEdge && A > 0.0 && MediaLayerIsSlot( L.noise3.x );
	const bool slotInterior = !testInterior && MediaLayerHasDensitySlots( L );
	// M1c: V4's slots by the curvature of every kept octave ( MediaSlotNeed, at the footprint ); the stand-in as M1a had it
	const float4 kind3 = float4( L.noise3.x, 0.0, L.noise3.y, L.noise3.w );
	const float needE = ( testEdge && A > 0.0 ) ? plan * ( 1.98 * L.edge.z ) * sqrt( A / ( 8.0 * tol ) )
						: ( slotEdge ? MediaSlotNeed( kind3, L.edge.z, L.noise3.z, A, tol, plan, footprint ) : 0.0 );
	float needI = ( testInterior && L.edge2.z != 0.0 ) ? plan * ( 1.98 * L.edge2.w ) * sqrt( L.edge2.z / 0.16 ) : 0.0;
	float strength1 = 0.0;
	float strength2 = 0.0;
	if( slotInterior )
	{
		// a multiply or a remap moves the density by up to the noise itself, an add or an erode by its strength
		strength1 = ( uint( L.noise1.y ) == MEDIA_OP_ADD || uint( L.noise1.y ) == MEDIA_OP_ERODE ) ? abs( L.shape1.z ) : 1.0;
		strength2 = ( uint( L.noise2.y ) == MEDIA_OP_ADD || uint( L.noise2.y ) == MEDIA_OP_ERODE ) ? abs( L.shape2.z ) : 1.0;
		if( uint( L.noise1.x ) != MEDIA_NOISE_CURL && MediaLayerIsSlot( L.noise1.x ) )
		{
			needI = max( needI, MediaSlotNeed( L.noise1, L.shape1.x, L.shape1.y, strength1, ML_TOL( 0.02 ), plan, footprint ) );
		}
		if( uint( L.noise2.x ) != MEDIA_NOISE_CURL && MediaLayerIsSlot( L.noise2.x ) )
		{
			needI = max( needI, MediaSlotNeed( L.noise2, L.shape2.x, L.shape2.y, strength2, ML_TOL( 0.02 ), plan, footprint ) );
		}
	}
	float need = max( 1.0, max( needE, needI ) );
	if( L.edge2.y != 0.0 && !MediaLayerRimByHeight( L ) )
	{
		need = max( need, plan / ( 0.5 * L.edge2.y ) );
	}
#if MEDIA_LAYERS_LOOK
	{
		// the sides' bands, as the rim's: steps under half of the narrowest one in use ( Neon's review: only the bands in use; a
		// dome reads penumbra x alone ); at least two steps, so that a chord the outline clips at both ends ( both ends at 0 )
		// keeps its middle, the nearest approach to the centre
		const bool box = int( L.shape.x ) == MEDIA_SHAPE_BOX;
		const float3 e = L.shape.yzw;
		float band = 1e30;
		if( box )
		{
			band = ( L.look0.x > 0.0 ) ? min( band, L.look0.x * e.x ) : band;
			band = ( L.look0.y > 0.0 ) ? min( band, L.look0.y * e.y ) : band;
		}
		else
		{
			band = ( L.look0.x > 0.0 ) ? min( band, L.look0.x * min( e.x, e.y ) ) : band;
		}
		if( L.look1.x > 0.0 )
		{
			band = min( band, max( 2.0 * L.look1.x, 0.5 / max( L.look1.y, 1e-6 ) ) );		// the shave's fade, or the noise's half cell
		}
		if( band < 1e30 )
		{
			need = max( max( need, 2.0 ), plan / ( 0.5 * max( band, 1.0 ) ) );
		}
	}
#endif
	const float N = min( max( ceil( need - 1e-6 ), 1.0 ), float( nmax ) );
	// ( need / N ) P / 2 with the period cancelled ( no division by the frequency )
	float cutE = ( testEdge && A > 0.0 ) ? max( 2.0 * footprint, ML_PI * plan * sqrt( A / ( 8.0 * tol ) ) / N ) : 2.0 * footprint;
	float cutI = ( testInterior && L.edge2.z != 0.0 ) ? max( 2.0 * footprint, ML_PI * plan * sqrt( L.edge2.z / 0.16 ) / N ) : 2.0 * footprint;
	// M1c: a slot's cut is V4's width ( at least the footprint, V4's own floor ), where its need falls to N
	if( slotEdge )
	{
		cutE = MediaSlotCutWidth( kind3, L.edge.z, L.noise3.z, A, tol, plan, N, footprint );
	}
	if( slotInterior )
	{
		float w1 = footprint;
		float w2 = footprint;
		if( uint( L.noise1.x ) != MEDIA_NOISE_CURL && MediaLayerIsSlot( L.noise1.x ) )
		{
			w1 = MediaSlotCutWidth( L.noise1, L.shape1.x, L.shape1.y, strength1, ML_TOL( 0.02 ), plan, N, footprint );
		}
		if( uint( L.noise2.x ) != MEDIA_NOISE_CURL && MediaLayerIsSlot( L.noise2.x ) )
		{
			w2 = MediaSlotCutWidth( L.noise2, L.shape2.x, L.shape2.y, strength2, ML_TOL( 0.02 ), plan, N, footprint );
		}
		cutI = max( w1, w2 );
	}
	return float3( N, cutE, cutI );
}

mediaLayerRegion_t MediaLayerRegion( mediaLayerCore_t L, float x )
{
	const float3 e = L.shape.yzw;
	const int kind = int( L.shape.x );
	mediaLayerRegion_t r;
	r.index = 1;
	r.cx = 0.0;
	r.h0 = 0.0;
	r.ix = 1.0 / e.x;
	r.iy = 1.0 / e.y;
	r.ezp = e.z;
	if( kind == MEDIA_SHAPE_BOX )
	{
		r.ix = 0.0;
		r.iy = 0.0;
	}
	else if( kind == MEDIA_SHAPE_CAPSULE_X )
	{
		const float Lh = e.x - e.y;
		r.ix = 1.0 / e.y;
		r.iy = 1.0 / e.y;
		r.ezp = e.y;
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
	}
	else if( kind == MEDIA_SHAPE_CAPSULE_Z )
	{
		r.ix = 1.0 / e.x;
		r.iy = 1.0 / e.x;
		r.h0 = e.z - e.x;
		r.ezp = e.x;
	}
	return r;
}

mediaLayerLine_t MediaLayerLineFrame( float2 P0, float2 Q )
{
	mediaLayerLine_t fr;
	fr.qn = length( Q );
	fr.s0 = dot( P0, Q ) / fr.qn;
	fr.h = abs( P0.x * Q.y - P0.y * Q.x ) / fr.qn;
	fr.rho = sqrt( max( ( 1.0 - fr.h ) * ( 1.0 + fr.h ), 0.0 ) );
	return fr;
}

float MediaLayerS( float s, float rho )
{
	return sqrt( max( ( rho - abs( s ) ) * ( rho + abs( s ) ), 0.0 ) );
}

/*
	The t in ( 0, 1 ) where A S( t ) = m0 + m1 t on a step's plan line: x, y the roots, z how many. With b = m1 / qn the
	right side is ( m0 - b s0 ) + b s. Where |b| <= |A|: sqrt( rho^2 - s^2 ) = al + be s, whose squared equation has the
	discriminant ( R - |al| ) ( R + |al| ), R = rho sqrt( 1 + be^2 ): linear in the heights, so its sign holds to the last
	bit. Else ( a steep ray ) g S = s - sp, g = A / b, solved for t directly. A root of the wrong sign only adds a cut.
	fr.qn == 0: a linear surface ( S constant, folded into m0 by the caller ).
*/
float3 MediaLayerSqrtLineRoots( float A, float m0, float m1, mediaLayerLine_t fr )
{
	float2 t = float2( -1.0, -1.0 );
	if( A == 0.0 || fr.qn == 0.0 )
	{
		if( m1 != 0.0 )
		{
			t.x = -m0 / m1;
		}
	}
	else
	{
		const float b = m1 / fr.qn;
		if( abs( b ) <= abs( A ) )
		{
			const float al = ( m0 - b * fr.s0 ) / A;
			const float be = b / A;
			const float k = 1.0 + be * be;
			const float R = fr.rho * sqrt( k );
			const float D = ( R - abs( al ) ) * ( R + abs( al ) );
			if( D >= 0.0 )
			{
				const float ab = al * be;
				const float q = -( ab + ( ab >= 0.0 ? sqrt( D ) : -sqrt( D ) ) );
				if( q != 0.0 )
				{
					t = ( float2( q / k, ( al - fr.rho ) * ( al + fr.rho ) / q ) - fr.s0 ) / fr.qn;
				}
				else
				{
					t.x = -fr.s0 / fr.qn;
				}
			}
		}
		else
		{
			const float g = A / b;
			const float u = A / m1;
			const float k = 1.0 + g * g;
			const float sp = fr.s0 - m0 / b;
			const float R = fr.rho * sqrt( k );
			const float D = ( R - abs( sp ) ) * ( R + abs( sp ) );
			if( D >= 0.0 )
			{
				const float base = -m0 / m1 - g * u * fr.s0;
				const float d = abs( u ) * sqrt( D );
				t = float2( base - d, base + d ) / k;
			}
		}
	}
	const bool okx = t.x > 0.0 && t.x < 1.0;
	const bool oky = t.y > 0.0 && t.y < 1.0;
	return float3( okx ? t.x : t.y, okx ? t.y : -1.0, float( okx ) + float( oky ) );
}

// x - sin x, by its series under 0.4 ( float loses it there )
float MediaLayerXMinusSin( float x )
{
	if( x < 0.4 )
	{
		const float x2 = x * x;
		return ( x * x2 / 6.0 ) * ( 1.0 - x2 / 20.0 * ( 1.0 - x2 / 42.0 * ( 1.0 - x2 / 72.0 ) ) );
	}
	return x - sin( x );
}

/*
	The closed integrals over the piece [ ta, tb ] of a step: x of S, y of ( S - S( tm ) ), z of ( t - tm ) S, tm the
	middle. In s, S is the height of a circle's arc of radius rho: x qn is the trapezoid under the chord plus the circular
	segment rho^2 ( x - sin x ) / 2, x the arc's angle; z q2 = -sm ds^3 / ( 6 ( ha + hb ) ) + sm rho^2 G( x / 2 ) / cos( x / 2 ),
	G( d ) = ( 2/3 ) sin^3 d - cos d ( d - sin d cos d ), by its series ( four terms ) under x = 0.8. Nothing cancels. The piece's ends
	are clamped to the circle first ( rounding at the plan clip ), and z moved back to the unclamped middle.
*/
float3 MediaLayerIntSqrt( mediaLayerLine_t fr, float ta, float tb )
{
	const float rho = fr.rho;
	const float dt = tb - ta;
	const float tm = 0.5 * ( ta + tb );
	const float sau = fr.s0 + fr.qn * ta;
	const float sbu = fr.s0 + fr.qn * tb;
	const float sa = clamp( sau, -rho, rho );
	const float sb = clamp( sbu, -rho, rho );
	const float Sm = MediaLayerS( fr.s0 + fr.qn * tm, rho );
	if( sb <= sa )
	{
		return float3( 0.0, -dt * Sm, 0.0 );
	}
	const float ds = sb - sa;
	const float ha = MediaLayerS( sa, rho );
	const float hb = MediaLayerS( sb, rho );
	const float hs = ha + hb;
	const float dh = ( hs > 0.0 ) ? -ds * ( sa + sb ) / hs : 0.0;
	const float x = ( rho > 0.0 ) ? 2.0 * asin( min( length( float2( ds, dh ) ) / ( 2.0 * rho ), 1.0 ) ) : 0.0;
	const float seg = 0.5 * rho * rho * MediaLayerXMinusSin( x );
	const float IS = ( 0.5 * ds * hs + seg ) / fr.qn;
	const float sm = 0.5 * ( sa + sb );
	float E = IS - dt * Sm;
	if( sa == sau && sb == sbu )
	{
		const float hm = MediaLayerS( sm, rho );
		if( ( ha + hm ) > 0.0 && ( hb + hm ) > 0.0 )
		{
			E = 0.25 * ds * ( ( sm + sa ) / ( ha + hm ) - ( sm + sb ) / ( hb + hm ) ) * dt + seg / fr.qn;
		}
	}
	const float d = 0.5 * x;
	float j1;
	if( x < 2.9 && hs > 0.0 )
	{
		float G;
		if( x < 0.8 )
		{
			const float x2 = x * x;
			G = ( x2 * x2 * x / 240.0 ) * ( 1.0 - x2 * ( 11.0 / 168.0 - x2 * ( 17.0 / 8064.0 - x2 * ( 461.0 / 10644480.0 ) ) ) );
		}
		else
		{
			float sd, cd;
			sincos( d, sd, cd );
			G = ( 2.0 / 3.0 ) * sd * sd * sd - cd * ( d - sd * cd );
		}
		j1 = -sm * ds * ds * ds / ( 6.0 * hs ) + sm * rho * rho * G / cos( d );
	}
	else
	{
		const float k = ( hs > 0.0 ) ? sm * ds / hs : 0.0;
		j1 = ( 2.0 / 3.0 ) * k * k * k - sm * seg;
	}
	const float J1 = j1 / ( fr.qn * fr.qn ) + ( ( sm - ( fr.s0 + fr.qn * tm ) ) / fr.qn ) * IS;
	return float3( IS, E, J1 );
}

void MediaLayerAddKnot( inout float ts[ML_MAX_TS], inout int count, float t )
{
	if( t > 0.0 && t < 1.0 && count < ML_MAX_TS )
	{
		ts[count] = t;
		count++;
	}
}

void MediaLayerAddLinearKnot( inout float ts[ML_MAX_TS], inout int count, float c0, float c1 )
{
	if( abs( c1 ) > 1e-6 )
	{
		MediaLayerAddKnot( ts, count, -c0 / c1 );
	}
}

// where a -> b crosses a lying capsule's region borders, the noise's zone border 2 c0 = edgeTop + edgeBottom, and with a
// rim the band's inner edge, a box's rim kinks and a curved shape's nearest approach to its centre: steps end there
void MediaLayerPlanKnots( mediaLayerCore_t L, float3 a, float3 b, inout float ts[ML_MAX_TS], inout int count )
{
	const float3 e = L.shape.yzw;
	const int kind = int( L.shape.x );
	const float3 seg = b - a;
	const float rim = L.edge2.y;
	if( kind == MEDIA_SHAPE_BOX )
	{
		if( rim > 0.0 )
		{
			MediaLayerAddLinearKnot( ts, count, a.x, seg.x );
			MediaLayerAddLinearKnot( ts, count, a.x - ( e.x - rim ), seg.x );
			MediaLayerAddLinearKnot( ts, count, a.x + ( e.x - rim ), seg.x );
			MediaLayerAddLinearKnot( ts, count, a.y, seg.y );
			MediaLayerAddLinearKnot( ts, count, a.y - ( e.y - rim ), seg.y );
			MediaLayerAddLinearKnot( ts, count, a.y + ( e.y - rim ), seg.y );
			// the diagonals sx x - sy y = ex - ey, where the nearer edge changes
			[unroll]
			for( int i = 0; i < 4; i++ )
			{
				const float sx = ( i < 2 ) ? 1.0 : -1.0;
				const float sy = ( ( i & 1 ) != 0 ) ? -1.0 : 1.0;
				MediaLayerAddLinearKnot( ts, count, sx * a.x - sy * a.y - ( e.x - e.y ), sx * seg.x - sy * seg.y );
			}
		}
#if MEDIA_LAYERS_LOOK && ML_BAND_KNOTS
		// lane L S1 ( review 2, finding 4 ): the penumbra bands' inner edges, where the sides' falloff reaches 1: steps end there, so a
		// long ray ( the self-shadow's ) does not smear the band over a step of several bands ( MediaLayerSides: d = e - |x| = pen e ).
		// ML_BAND_KNOTS: the self-shadow forms alone ( froxel_inject_shadow.cs.hlsl ); the field and look kernels' pieces are a slice long
		// ( the S1 review's finding 4 )
		if( L.look0.x > 0.0 && L.look0.x <= 1.0 )
		{
			const float bx = e.x - L.look0.x * e.x;		// 0 at a penumbra of 1: the falloff's kink at the middle
			MediaLayerAddLinearKnot( ts, count, a.x - bx, seg.x );
			MediaLayerAddLinearKnot( ts, count, a.x + bx, seg.x );
		}
		if( L.look0.y > 0.0 && L.look0.y <= 1.0 )
		{
			const float by = e.y - L.look0.y * e.y;
			MediaLayerAddLinearKnot( ts, count, a.y - by, seg.y );
			MediaLayerAddLinearKnot( ts, count, a.y + by, seg.y );
		}
#endif
		return;
	}
#if MEDIA_LAYERS_LOOK && ML_BAND_KNOTS
#define ML_KNOT_RADII	3		// lane L S1: the zone border, the rim's band and the penumbra's band
#define ML_KNOT_NEAREST	6		// the nearest approach's candidate, after two a radius
#define ML_KNOT_CANDS	7
#else
#define ML_KNOT_RADII	2
#define ML_KNOT_NEAREST	4
#define ML_KNOT_CANDS	5
#endif
	int numRegions = 1;
	float regionX[3] = { 0.0, 0.0, 0.0 };
	if( kind == MEDIA_SHAPE_CAPSULE_X )
	{
		const float Lh = e.x - e.y;
		MediaLayerAddLinearKnot( ts, count, a.x + Lh, seg.x );
		MediaLayerAddLinearKnot( ts, count, a.x - Lh, seg.x );
		regionX[0] = -Lh - 1.0;
		regionX[2] = Lh + 1.0;
		numRegions = 3;
	}
	const float A = L.edge.x + L.edge.y;
	for( int i = 0; i < numRegions; i++ )
	{
		const mediaLayerRegion_t reg = MediaLayerRegion( L, regionX[i] );
		const float2 P0 = float2( ( a.x - reg.cx ) * reg.ix, a.y * reg.iy );
		const float2 Q = float2( seg.x * reg.ix, seg.y * reg.iy );
		if( dot( Q, Q ) < 1e-20 )
		{
			continue;
		}
		const mediaLayerLine_t fr = MediaLayerLineFrame( P0, Q );
#if MEDIA_LAYERS_LOOK && ML_BAND_KNOTS
		float cand[7] = { -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0 };
		float radii[3] = { -1.0, -1.0, -1.0 };
		// lane L S1 ( review 2, finding 4 ): the penumbra band's inner edge, |P| = 1 - pen ( MediaLayerSides: the inset over the scale
		// is 1 - |P| in the region's unit frame, on an ellipsoid, a standing capsule and a lying capsule's end and middle alike )
		if( L.look0.x > 0.0 && L.look0.x < 1.0 )
		{
			radii[2] = 1.0 - L.look0.x;
		}
		if( L.look0.x > 0.0 )
		{
			cand[ML_KNOT_NEAREST] = -fr.s0 / fr.qn;		// the nearest approach, where a chord inside the band meets its falloff's peak ( Neon's review )
		}
#else
		float cand[5] = { -1.0, -1.0, -1.0, -1.0, -1.0 };
		float radii[2] = { -1.0, -1.0 };
#endif
		if( A > 0.0 )
		{
			const float st = ( 0.5 * A - reg.h0 ) / reg.ezp;
			if( st > 0.0 && st < 1.0 )
			{
				radii[0] = sqrt( ( 1.0 - st ) * ( 1.0 + st ) );		// |P| at the zone border
			}
		}
		if( rim > 0.0 )
		{
			const float scale = ( kind == MEDIA_SHAPE_ELLIPSOID ) ? min( e.x, e.y ) : ( ( kind == MEDIA_SHAPE_CAPSULE_X ) ? e.y : e.x );
			if( MediaLayerRimByHeight( L ) )
			{
				// M1c: the band's inner edge where the dome's height c0 = h0 + ezp S reaches the rim
				const float sr = ( rim - reg.h0 ) / reg.ezp;
				if( sr > 0.0 && sr < 1.0 )
				{
					radii[1] = sqrt( ( 1.0 - sr ) * ( 1.0 + sr ) );
				}
			}
			else if( rim < scale )
			{
				radii[1] = 1.0 - rim / scale;							// |P| at the band's inner edge
			}
			cand[ML_KNOT_NEAREST] = -fr.s0 / fr.qn;						// the nearest approach
		}
		[unroll]
		for( int k = 0; k < ML_KNOT_RADII; k++ )
		{
			if( radii[k] > 0.0 && fr.h < radii[k] )
			{
				const float dd = sqrt( ( radii[k] - fr.h ) * ( radii[k] + fr.h ) );
				cand[2 * k] = ( -dd - fr.s0 ) / fr.qn;
				cand[2 * k + 1] = ( dd - fr.s0 ) / fr.qn;
			}
		}
		[unroll]
		for( int j = 0; j < ML_KNOT_CANDS; j++ )
		{
			const float t = cand[j];
			if( t > 0.0 && t < 1.0 && MediaLayerRegion( L, a.x + t * seg.x ).index == reg.index )
			{
				MediaLayerAddKnot( ts, count, t );
			}
		}
	}
}

void MediaLayerSortUnique( inout float v[ML_MAX_TS], inout int count )
{
	for( int i = 1; i < count; i++ )
	{
		const float x = v[i];
		int j = i - 1;
		while( j >= 0 && v[j] > x )
		{
			v[j + 1] = v[j];
			j--;
		}
		v[j + 1] = x;
	}
	int n = 0;
	for( int k = 0; k < count; k++ )
	{
		if( n == 0 || v[k] != v[n - 1] )
		{
			v[n] = v[k];
			n++;
		}
	}
	count = n;
}

// sorts four values in registers ( a comparator network )
float4 MediaLayerSort4( float4 v )
{
	float2 lo = min( v.xy, v.zw );
	float2 hi = max( v.xy, v.zw );
	const float a = min( lo.x, lo.y );
	const float b = max( lo.x, lo.y );
	const float c = min( hi.x, hi.y );
	const float d = max( hi.x, hi.y );
	return float4( a, min( b, c ), max( b, c ), d );
}

/*
	The integral over [ ua, ub ] of m( t ) R( x( t ) ), x( t ) = A S( t ) + l0 + l1 t a surface's height over the ray ( on a
	step with fr.qn = 0 the surface is linear and A is 0 ), R( x ) = clamp( x / w + 1/2, 0, 1 ) ( w = 0: the step ),
	m( t ) = mm0 + dm t. Cut where x crosses -w/2 and +w/2 ( four roots at most, sorted in registers ); on each piece R is
	0, 1 or the ramp, whose integral is closed; each piece is clamped to [ 0, the integral of m ].
*/
// M1c: the integral over [ ta, tb ] of S ( S - S( tm ) ), tm the middle ( the rim over the dome's height ). Unclamped:
// -qn^2 dt^3 / 12 - S( tm ) E exactly ( the mean of S^2 over the piece is S( tm )^2 - ds^2 / 12 ): nothing cancels; on a
// piece clamped at the circle by the sum of non-negative terms ds ( ( ha^2 + hb^2 ) / 2 + ds^2 / 6 ) / qn less S( tm ) IS
float MediaLayerIntS2( mediaLayerLine_t fr, float ta, float tb, float3 ISEJ )
{
	const float dt = tb - ta;
	const float tm = 0.5 * ( ta + tb );
	const float sau = fr.s0 + fr.qn * ta;
	const float sbu = fr.s0 + fr.qn * tb;
	const float sa = clamp( sau, -fr.rho, fr.rho );
	const float sb = clamp( sbu, -fr.rho, fr.rho );
	const float Sm = MediaLayerS( fr.s0 + fr.qn * tm, fr.rho );
	if( sb <= sa )
	{
		return 0.0;		// first: a piece whose ends round to one s ( MediaLayerIntSqrt's own test; Neon's review )
	}
	if( sa == sau && sb == sbu )
	{
		return -( fr.qn * fr.qn ) * dt * dt * dt / 12.0 - Sm * ISEJ.y;
	}
	const float ds = sb - sa;
	const float ha2 = ( fr.rho - abs( sa ) ) * ( fr.rho + abs( sa ) );
	const float hb2 = ( fr.rho - abs( sb ) ) * ( fr.rho + abs( sb ) );
	return ds * ( 0.5 * ( ha2 + hb2 ) + ds * ds / 6.0 ) / fr.qn - Sm * ISEJ.x;
}

#if MEDIA_LAYERS_LOOK
/*
	The look bite: a flat ceiling's tail ( the unified design's 3.6 ). The integral over [ ua, ub ] of m( t ) R( x( t ) ),
	x = l0 + l1 t the ceiling over the ray, m = mm0 + dm t, R( x ) = 1 for x >= 0 and exp( x / tail ) above the ceiling. Cut at
	x = 0; on a piece above it, with X = x( middle ) / tail, z = l1 du / ( 2 tail ): the integral is
	exp( X ) du ( m( middle ) sinh z / z + dm du / 2 ( cosh z - sinh z / z ) / z ), written with exp( X + |z| ) ( the piece's
	largest factor, at most 1 ) times the same less exp( -|z| ), so nothing overflows on a steep ray.
*/
float MediaLayerTailIntegral( float l0, float l1, float tail, float ua, float ub, float mm0, float dm, inout float2 hull )
{
	const float root = ( l1 != 0.0 ) ? -l0 / l1 : ub;
	const float cut = ( root > ua && root < ub ) ? root : ub;
	// WP-B1: the tail ends where it has thinned to 1/255, 5.54 tails above the top ( the unified design's 3.6 ): a second cut there,
	// past it nothing ( the CPU twin and the plane's closed form end it there too ). Review L-3: in every kernel that takes the tail
	// ( the look kernel and the self-shadow inject integrated it to infinity, the field kernel and the twin did not )
	const float rootEnd = ( l1 != 0.0 ) ? ( -5.54 * tail - l0 ) / l1 : ub;
	const float cut2 = ( rootEnd > ua && rootEnd < ub ) ? rootEnd : ub;
	const float2 cuts = float2( min( cut, cut2 ), max( cut, cut2 ) );
	float acc = 0.0;
	float pa = ua;
	[unroll]
	for( int i = 0; i < 3; i++ )
	{
		const float pb = ( i < 2 ) ? cuts[i] : ub;
		const float du = pb - pa;
		if( du > 0.0 )
		{
			const float um = 0.5 * ( pa + pb );
			const float mm = mm0 + dm * um;
			const float xm = l0 + l1 * um;
			float part = du * mm;
			if( xm < -5.54 * tail )
			{
				part = 0.0;
			}
			else if( xm < 0.0 )
			{
				const float z = 0.5 * l1 * du / tail;
				const float az = abs( z );
				float s0;
				float s1;
				if( az > 0.2 )
				{
					const float e2 = exp( -2.0 * az );
					s0 = ( 1.0 - e2 ) / ( 2.0 * az );
					s1 = sign( z ) * ( 0.5 * ( 1.0 + e2 ) - s0 ) / az;
				}
				else
				{
					// the series ( Neon's review: the closed form cancels below 0.2 in float )
					s0 = 1.0 - az * ( 1.0 - az * ( ( 2.0 / 3.0 ) - az * ( ( 1.0 / 3.0 ) - az * ( ( 2.0 / 15.0 ) - az * ( 2.0 / 45.0 ) ) ) ) );
					s1 = z * ( ( 1.0 / 3.0 ) - az * ( ( 1.0 / 3.0 ) - az * ( ( 1.0 / 5.0 ) - az * ( ( 4.0 / 45.0 ) - az * ( 2.0 / 63.0 ) ) ) ) );
				}
				// the piece's largest factor from its higher end ( never above 1, no cancellation of two large terms )
				const float top = min( max( l0 + l1 * pa, l0 + l1 * pb ), 0.0 ) / tail;
				part = clamp( exp( top ) * du * ( mm * s0 + dm * 0.5 * du * s1 ), 0.0, max( du * mm, 0.0 ) );
			}
			acc += part;
			if( part > 0.0 )
			{
				hull = float2( min( hull.x, pa ), max( hull.y, pb ) );
			}
			pa = pb;
		}
	}
	return acc;
}
#endif

float MediaLayerRampIntegral( float A, float l0, float l1, float w, mediaLayerLine_t fr, float ua, float ub, float mm0, float dm, float mS, bool belowFull, inout float2 hull )
{
#if MEDIA_LAYERS_LOOK
	if( !belowFull && g_MediaTail > 0.0 && A == 0.0 )
	{
		return MediaLayerTailIntegral( l0, l1, g_MediaTail, ua, ub, mm0, dm, hull );
	}
#endif
	const float hw = 0.5 * w;
	float4 r = float4( ub, ub, ub, ub );
	{
		const float3 lo = MediaLayerSqrtLineRoots( A, ( w > 0.0 ? -hw : 0.0 ) - l0, -l1, fr );
		r.x = ( lo.z > 0.0 && lo.x > ua && lo.x < ub ) ? lo.x : ub;
		r.y = ( lo.z > 1.0 && lo.y > ua && lo.y < ub ) ? lo.y : ub;
	}
	if( w > 0.0 )
	{
		const float3 up = MediaLayerSqrtLineRoots( A, hw - l0, -l1, fr );
		r.z = ( up.z > 0.0 && up.x > ua && up.x < ub ) ? up.x : ub;
		r.w = ( up.z > 1.0 && up.y > ua && up.y < ub ) ? up.y : ub;
	}
	r = MediaLayerSort4( r );
	float acc = 0.0;
	float pa = ua;
	[loop]		// M1b: a loop, not five copies of the closed integrals ( the media pass's code size )
	for( int i = 0; i < 5; i++ )
	{
		const float pb = ( i < 4 ) ? r[min( i, 3 )] : ub;
		const float du = pb - pa;
		if( du > 0.0 )
		{
			const float um = 0.5 * ( pa + pb );
			const float mm = mm0 + dm * um;
			const float Sm = ( fr.qn > 0.0 ) ? MediaLayerS( fr.s0 + fr.qn * um, fr.rho ) : 0.0;
			const float xm = A * Sm + l0 + l1 * um;
			// M1c: with the rim over the dome's height the modulation is mm0 + dm u + mS S( u ): its integral holds IS
			const bool domeM = mS != 0.0 && fr.qn > 0.0;
			float3 ISEJ = float3( 0.0, 0.0, 0.0 );
			if( domeM )
			{
				ISEJ = MediaLayerIntSqrt( fr, pa, pb );
			}
			const float full = domeM ? max( du * mm + mS * ISEJ.x, 0.0 ) : du * mm;
			float part = 0.0;
			if( ( w <= 0.0 ) ? ( xm > 0.0 ) : ( xm >= hw ) )
			{
				part = full;
			}
			else if( w > 0.0 && xm > -hw )
			{
				if( fr.qn > 0.0 && A != 0.0 && !domeM )
				{
					ISEJ = MediaLayerIntSqrt( fr, pa, pb );
				}
				part = ( mm * ( xm * du + A * ISEJ.y ) + dm * ( A * ISEJ.z + l1 * du * du * du / 12.0 ) ) / w + 0.5 * full;
				if( domeM )
				{
					part += mS * ( xm * ISEJ.x + A * MediaLayerIntS2( fr, pa, pb, ISEJ ) + l1 * ISEJ.z ) / w;
				}
				part = clamp( part, 0.0, full );
			}
			acc += part;
			// M1b: the hull of the pieces where the ramp is above 0 ( a ceiling's ) or below full ( a floor's )
			if( belowFull ? ( part < full ) : ( part > 0.0 ) )
			{
				hull = float2( min( hull.x, pa ), max( hull.y, pb ) );
			}
			pa = pb;
		}
	}
	return acc;
}

/*
	M1c: ONE STEP of a layer, as its source hands it to the integral. On the step's parameter t in [ 0, 1 ] each surface's
	height less the ray's is A S( t ) + l0 + l1 t ( S the dome on the step's plan line fr; fr.qn = 0: linear surfaces,
	A unused ), and the density's modulation is m0 + dm t. A chart ( this file's shapes ) fills it in MediaLayerChartStep;
	another source of floor and ceiling heights ( the world field's cells: A = 0, linear pieces ) fills the same struct and
	calls the same MediaLayerStepIntegral.
*/
struct mediaLayerStep_t
{
	mediaLayerLine_t	fr;
	float				Ac;			// the ceiling's dome term
	float				Af;			// the floor's
	float				lc0;		// the ceiling's linear part less the ray's height: at t = 0, and its change over the step
	float				lc1;
	float				lf0;		// the floor's
	float				lf1;
	float				m0;			// the modulation's linear part at t = 0, and its change over the step
	float				dm;
	float				mS;			// M1c: the modulation's dome term ( m = m0 + dm t + mS S( t ); 0 but in a dome's rim band )
};

/*
	The integral over the step's t in [ 0, 1 ] of m( t ) times the share of the blurred slab [ floor, ceiling ] the ray is in
	( w the widened softness ): the source-blind half of the layer function. The tear: c - f = ( Ac - Af ) S + g0 + g1 t; on
	each piece where it is positive the ceiling's and the floor's ramp integrals are taken apart and the difference clamped
	at 0. occupied: the part of the step ( t ) where the piece holds fog ( x > y: none ).
*/
float MediaLayerStepIntegral( mediaLayerStep_t st, float w, out float2 occupied )
{
	const float g0 = st.lc0 - st.lf0;
	const float g1 = st.lc1 - st.lf1;
	const float3 tear = MediaLayerSqrtLineRoots( st.Ac - st.Af, -g0, -g1, st.fr );
	float4 cuts = float4( tear.z > 0.0 ? tear.x : 1.0, tear.z > 1.0 ? tear.y : 1.0, 1.0, 1.0 );
	cuts.xy = float2( min( cuts.x, cuts.y ), max( cuts.x, cuts.y ) );
	float acc = 0.0;
	occupied = float2( 1.0, 0.0 );
	float ua = 0.0;
	[loop]		// M1b: a loop, not three copies of the two ramp integrals
	for( int k = 0; k < 3; k++ )
	{
		const float ub = ( k < 2 ) ? cuts[k] : 1.0;
		if( ub > ua )
		{
			const float um = 0.5 * ( ua + ub );
			const float Sm = ( st.fr.qn > 0.0 ) ? MediaLayerS( st.fr.s0 + st.fr.qn * um, st.fr.rho ) : 0.0;
			if( ( st.Ac - st.Af ) * Sm + g0 + g1 * um > 0.0 )
			{
				float2 hullC = float2( 1.0, 0.0 );
				float2 hullF = float2( 1.0, 0.0 );
				const float piece = MediaLayerRampIntegral( st.Ac, st.lc0, st.lc1, w, st.fr, ua, ub, st.m0, st.dm, st.mS, false, hullC ) - MediaLayerRampIntegral( st.Af, st.lf0, st.lf1, w, st.fr, ua, ub, st.m0, st.dm, st.mS, true, hullF );
				acc += max( piece, 0.0 );
				// M1b: where the piece holds fog: inside both hulls ( conservative: each set lies in its hull )
				const float2 inside = float2( max( hullC.x, hullF.x ), min( hullC.y, hullF.y ) );
				if( piece > 0.0 && inside.y > inside.x )
				{
					occupied = float2( min( occupied.x, inside.x ), max( occupied.y, inside.y ) );
				}
			}
			ua = ub;
		}
	}
	return acc;
}

/*
	The chart source's step from pa ( layer values va, MediaLayerAt ) to pb ( vb ), dseg the step's vector, sa and sb the
	thickness scales at its ends: each surface as A S( t ) + a linear part through its value at the step's ends, written
	without A S so nothing cancels; in zone 2 ( the shape thinner than the noise's reach ) the noise scales with the thickness,
	so A takes the ends' mean noise. A step whose plan point does not move has linear surfaces. M1c: a thickness scale other
	than 1 scales c - f about the layer's anchor ( MediaLayerAt does it at the ends ); the dome term takes the mean scale and
	the linear parts the ends' own, so the surfaces stay exact at the step's ends.
*/
mediaLayerStep_t MediaLayerChartStep( mediaLayerCore_t L, float3 pa, float3 pb, float4 va, float4 vb, float3 dseg, float sa, float sb )
{
	const float top = L.edge.x;
	const float bottom = L.edge.y;
	const float An = top + bottom;
	const float la = L.span.x;
	const float lb = L.span.y;
	const float dz = dseg.z;
	const mediaLayerRegion_t reg = MediaLayerRegion( L, 0.5 * ( pa.x + pb.x ) );
	const float2 P0 = float2( ( pa.x - reg.cx ) * reg.ix, pa.y * reg.iy );
	const float2 Q = dseg.xy * float2( reg.ix, reg.iy );

	mediaLayerStep_t st;
	st.fr.s0 = 0.0;
	st.fr.qn = 0.0;
	st.fr.h = 0.0;
	st.fr.rho = 0.0;
	st.Ac = 0.0;
	st.Af = 0.0;
	float2 Lc = float2( va.y, vb.y );
	float2 Lf = float2( va.x, vb.x );
	if( dot( Q, Q ) >= 1e-20 )
	{
		st.fr = MediaLayerLineFrame( P0, Q );
		const mediaLayerLine_t fr = st.fr;
		const float2 Sj = float2( MediaLayerS( fr.s0, fr.rho ), MediaLayerS( fr.s0 + fr.qn, fr.rho ) );
#if MEDIA_LAYERS_LOOK
		const bool zone2 = An > 0.0 && L.look1.z <= 0.5 && 2.0 * ( reg.h0 + reg.ezp * MediaLayerS( fr.s0 + 0.5 * fr.qn, fr.rho ) ) < An;
#else
		const bool zone2 = An > 0.0 && 2.0 * ( reg.h0 + reg.ezp * MediaLayerS( fr.s0 + 0.5 * fr.qn, fr.rho ) ) < An;
#endif
		const float2 nj = float2( va.w, vb.w );
		if( zone2 )
		{
			const float nbar = 0.5 * ( va.w + vb.w );
			const float kc = 2.0 * top / An;
			const float kf = 2.0 * bottom / An;
			st.Ac = reg.ezp * ( ( 2.0 * lb - 1.0 ) + kc * nbar );
			st.Af = reg.ezp * ( ( 2.0 * la - 1.0 ) - kf * nbar );
			Lc = reg.h0 * ( ( 2.0 * lb - 1.0 ) + kc * nj ) + reg.ezp * Sj * kc * ( nj - nbar );
			Lf = reg.h0 * ( ( 2.0 * la - 1.0 ) - kf * nj ) - reg.ezp * Sj * kf * ( nj - nbar );
		}
		else
		{
			st.Ac = reg.ezp * ( 2.0 * lb - 1.0 );
			st.Af = reg.ezp * ( 2.0 * la - 1.0 );
			Lc = reg.h0 * ( 2.0 * lb - 1.0 ) + top * nj;
			Lf = reg.h0 * ( 2.0 * la - 1.0 ) - bottom * nj;
		}
#if MEDIA_LAYERS_LOOK
		{
			// the look bite: the outline noise's shave at the step's ends ( a dome's; MediaLayerAt does the same at a point )
			const float2 shave = float2( MediaLayerShave( L, pa.x, pa.y ), MediaLayerShave( L, pb.x, pb.y ) );
			Lc -= shave;
			Lf += shave;
		}
#endif
		if( sa != 1.0 || sb != 1.0 )
		{
			// M1c: c' = f + s ( c - f ) ( anchor 0, the floor stays ) or f' = c - s ( c - f ) ( anchor 1 ); the dome at the mean
			// scale, the linear parts through the ends' scaled values
			const float sbar = 0.5 * ( sa + sb );
			const float2 sj = float2( sa, sb );
			const float dA = st.Ac - st.Af;
			if( L.info.y < 0.5 )
			{
				Lc = Lf + sj * ( Lc - Lf ) + Sj * ( sj - sbar ) * dA;
				st.Ac = st.Af + sbar * dA;
			}
			else
			{
				Lf = Lc - sj * ( Lc - Lf ) - Sj * ( sj - sbar ) * dA;
				st.Af = st.Ac - sbar * dA;
			}
		}
	}
	st.lc0 = Lc.x - pa.z;
	st.lc1 = ( Lc.y - Lc.x ) - dz;
	st.lf0 = Lf.x - pa.z;
	st.lf1 = ( Lf.y - Lf.x ) - dz;
	st.m0 = va.z;
	st.dm = vb.z - va.z;
	st.mS = 0.0;
	if( MediaLayerRimByHeight( L ) )
	{
		// M1c: the rim over the dome's height: in the band ( c0 = h0 + ezp S under the rim; the knots end a step at its edge )
		// m = c0 / rim times the other modulation, taken as the dome term at its mean and the linear part through the ends
		// ( h0 / rim m_j + ezp / rim S_j ( m_j - mbar ): no division by c0, and exact without interior noise )
		const float rim = L.edge2.y;
		if( st.fr.qn > 0.0 )
		{
			const float2 Sj = float2( MediaLayerS( st.fr.s0, st.fr.rho ), MediaLayerS( st.fr.s0 + st.fr.qn, st.fr.rho ) );
			if( reg.h0 + reg.ezp * MediaLayerS( st.fr.s0 + 0.5 * st.fr.qn, st.fr.rho ) < rim )
			{
				const float2 mj = float2( va.z, vb.z );
				const float mbar = 0.5 * ( va.z + vb.z );
				const float2 lin = ( reg.h0 / rim ) * mj + ( reg.ezp / rim ) * Sj * ( mj - mbar );
				st.mS = ( reg.ezp / rim ) * mbar;
				st.m0 = lin.x;
				st.dm = lin.y - lin.x;
			}
		}
		else
		{
			// a step whose plan point does not move: the fade at that point
			const float fade = saturate( MediaLayerShapeCeiling( L, pa.x, pa.y ) / rim );
			st.m0 *= fade;
			st.dm *= fade;
		}
	}
	return st;
}

/*
	The optical depth of one layer along p0 -> p1 ( volume frame ). maxSteps caps the steps the noise asks for ( 4 for
	a short piece of a ray, 16 for a long segment ); footprintH keeps the noise from periods under two footprints;
	footprintV widens the softness to sqrt( softness^2 + footprintV^2 ). thicknessScale ( M1c ): the layer's thickness
	times this about its anchor ( 1: as authored; the seam of a later departure sheet, MediaLayerThicknessAt ). stepInfo:
	x the step count ( -1 when the segment misses the layer ), y the edge noise's cut, z the interior noise's.
*/
float MediaLayerOpticalDepthSpan( mediaLayerCore_t L, float3 p0, float3 p1, int maxSteps, float footprintH, float footprintV, float thicknessScale, out float3 stepInfo, out float2 occupied )
{
	stepInfo = float3( -1.0, 0.0, 0.0 );
	occupied = float2( 1.0, 0.0 );		// M1b: the part of p0 -> p1 ( parameters 0..1 ) where the layer can be above 0; empty when x > y
	if( L.span.y <= L.span.x && L.edge.x == 0.0 && L.edge.y == 0.0 )
	{
		return 0.0;		// no thickness, and no noise to give it one
	}
	const float w = ( footprintV > 0.0 ) ? sqrt( L.span.w * L.span.w + footprintV * footprintV ) : L.span.w;

	// clip to the layer's height range ( the shape's box grown by the noise's reach and half the softness ), then to its outline
	float reach = 0.5 * max( L.edge.x, L.edge.y ) * ( 1.0 + 2.0 * abs( L.edge2.x ) ) + 0.5 * w + 1e-3;
	if( thicknessScale > 1.0 )
	{
		// M1c: a layer thickened past its shape reaches up to ( s - 1 ) times the shape's whole height and its noise further
		reach += ( thicknessScale - 1.0 ) * ( 2.0 * L.shape.w + L.edge.x + L.edge.y );
	}
#if MEDIA_LAYERS_LOOK
	// the look bite: a box's tail reaches 5.54 tails above its ceiling ( 1/255 left )
	g_MediaTail = ( int( L.shape.x ) == MEDIA_SHAPE_BOX ) ? L.look0.w : 0.0;
	reach += 5.54 * g_MediaTail;
	g_MediaFootprint = footprintH;
	g_MediaDetailOffset = float2( 0.0, 0.0 );
#endif
	const float3 hi = L.shape.yzw + float3( 0.0, 0.0, reach );
	const float3 tt = MediaLayerClipBox( p0, p1, -hi, hi );
	if( tt.z <= 0.0 )
	{
		return 0.0;
	}
	const float3 a0 = p0 + tt.x * ( p1 - p0 );
	const float3 b0 = p0 + tt.y * ( p1 - p0 );
	const float3 tp = MediaLayerPlanClip( L, a0, b0 );
	if( tp.z <= 0.0 )
	{
		return 0.0;
	}
	const float3 a = a0 + tp.x * ( b0 - a0 );
	const float3 b = a0 + tp.y * ( b0 - a0 );
	const float3 seg = b - a;
	const float3 plan = MediaLayerStepPlan( L, w, length( seg.xy ), min( maxSteps, ML_MAX_STEPS ), footprintH );
	const int N = int( plan.x );
	stepInfo = plan;
#if MEDIA_LAYERS_LOOK && ( !defined( ML_NO_NOISE ) || !ML_NO_NOISE )
#if MEDIA_LAYERS_FIELD
	if( g_MediaDetail > 0.0 || ( L.look1.w > 0.5 && g_MediaTopHeld ) )		// WP-B1b: a placement's top noise holds its cut octaves ( r_fieldFogNoiseHeld )
#else
	if( g_MediaDetail > 0.0 )
#endif
	{
		// the third way: what the step rule cut, down to the footprint, read once at the piece's middle and held over it ( a
		// constant offset of the edge noise and of the density: the step's integral stays closed )
		const float2 mid = 0.5 * ( a.xy + b.xy );
		if( ( L.edge.x != 0.0 || L.edge.y != 0.0 ) && uint( L.noise3.x ) != MEDIA_NOISE_TEST && plan.y > footprintH )
		{
			g_MediaDetailOffset.x = MediaLayerEdgeNoise( L, mid.x, mid.y, footprintH ) - MediaLayerEdgeNoise( L, mid.x, mid.y, plan.y );
		}
#if MEDIA_LAYERS_FIELD
		if( g_MediaDetail > 0.0 && MediaLayerHasDensitySlots( L ) && uint( L.noise1.x ) != MEDIA_NOISE_TEST && plan.z > footprintH )		// WP-B1b: the top noise holds the edge noise alone
#else
		if( MediaLayerHasDensitySlots( L ) && uint( L.noise1.x ) != MEDIA_NOISE_TEST && plan.z > footprintH )
#endif
		{
			const uint seed = MediaLayerSeed( L ) + 100u;
			g_MediaDetailOffset.y = MediaDensitySlots( L.noise1, L.shape1, L.noise2, L.shape2, mid, seed, footprintH ) - MediaDensitySlots( L.noise1, L.shape1, L.noise2, L.shape2, mid, seed, plan.z );
		}
	}
#endif

	// the step ends: N even steps and the knots, merged in order as the march goes ( M1b: the knots alone are kept in an
	// array, sorted; a layer without knots - no noise, no rim, not a lying capsule - never reads it, so its even steps cost no
	// scratch memory; the ends are the sorted, unique union of both, as M1a took them )
	float kn[ML_MAX_TS];
	int numKnots = 0;
	MediaLayerPlanKnots( L, a, b, kn, numKnots );
	MediaLayerSortUnique( kn, numKnots );

	const float seglen = length( seg );
	float total = 0.0;
	float3 pa = a + 0.0 * seg;
	float sA = MediaLayerThicknessAt( L, pa.x, pa.y, thicknessScale );
	float4 va = MediaLayerAt( L, pa.x, pa.y, plan.yz, sA );
	float tA = 0.0;
	int nextEven = 1;
	int nextKnot = 0;
	[loop]
	while( nextEven <= N )
	{
		const float even = float( nextEven ) / float( N );
		float tB = even;
		if( nextKnot < numKnots && kn[nextKnot] < even )
		{
			tB = kn[nextKnot];
			nextKnot++;
		}
		else
		{
			if( nextKnot < numKnots && kn[nextKnot] == even )
			{
				nextKnot++;
			}
			nextEven++;
		}
		const float3 pb = a + tB * seg;
		const float sB = MediaLayerThicknessAt( L, pb.x, pb.y, thicknessScale );
		const float4 vb = MediaLayerAt( L, pb.x, pb.y, plan.yz, sB );
		if( va.z > 0.0 || vb.z > 0.0 )
		{
			// the step's vector from ts, not pb - pa, which cancels on a short step far from the centre
			const mediaLayerStep_t st = MediaLayerChartStep( L, pa, pb, va, vb, ( tB - tA ) * seg, sA, sB );
			float2 occStep;
			const float acc = MediaLayerStepIntegral( st, w, occStep );
			total += L.span.z * seglen * ( tB - tA ) * acc;
			if( occStep.y > occStep.x )
			{
				// the step's own parameter to a -> b's ( ts ), then to p0 -> p1's: a = p0 + ( tt.x + tp.x ( tt.y - tt.x ) ) ( p1 - p0 )
				const float2 ab = lerp( tA.xx, tB.xx, occStep );
				const float2 seg01 = lerp( tp.xx, tp.yy, ab );
				const float2 p01 = lerp( tt.xx, tt.yy, seg01 );
				occupied = float2( min( occupied.x, p01.x ), max( occupied.y, p01.y ) );
			}
		}
		pa = pb;
		va = vb;
		sA = sB;
		tA = tB;
	}
	return total;
}

float MediaLayerOpticalDepth( mediaLayerCore_t L, float3 p0, float3 p1, int maxSteps, float footprintH, float footprintV, float thicknessScale, out float3 stepInfo )
{
	float2 occupied;
	return MediaLayerOpticalDepthSpan( L, p0, p1, maxSteps, footprintH, footprintV, thicknessScale, stepInfo, occupied );
}

/*
	Lane L S1 ( the second review's Proposal 1 ( a ) ): A PLAIN SLAB IN CLOSED FORM. A box layer at its mean shape with no penumbra,
	rim, outline noise or density slot has the same floor and ceiling at every plan point ( MediaLayerRegion gives a box no dome,
	MediaLayerChartStep linear surfaces ): its density depends on the height alone. The self-shadow takes such a layer ( the map's
	blanket, a plain box ) here, not through the step march.

	MediaLayerSlabEdge: the integral over t in [ 0, 1 ] of R( l0 + l1 t ), x = l0 + l1 t a surface's height less the ray's: R the
	softness ramp clamp( x / w + 1/2, 0, 1 ) ( w = 0: the step x > 0 ), or with a tail ( a ceiling's, tail > 0 ) 1 for x >= 0,
	exp( x / tail ) down to its end at x = -5.54 tail, 0 past it. Cut at its two kinks; on each piece R is constant, linear or the
	exponential, closed at the piece's middle ( MediaLayerRampIntegral's and MediaLayerTailIntegral's own forms, m = 1 ).
*/
float MediaLayerSlabEdge( float l0, float l1, float w, float tail )
{
	const float2 kink = ( tail > 0.0 ) ? float2( -5.54 * tail, 0.0 ) : float2( -0.5 * w, 0.5 * w );
	float2 r = float2( 1.0, 1.0 );
	if( l1 != 0.0 )
	{
		const float2 k = ( kink - l0 ) / l1;
		r = saturate( float2( min( k.x, k.y ), max( k.x, k.y ) ) );
	}
	float acc = 0.0;
	float pa = 0.0;
	[unroll]
	for( int i = 0; i < 3; i++ )
	{
		const float pb = ( i < 2 ) ? r[i] : 1.0;
		const float du = pb - pa;
		if( du > 0.0 )
		{
			const float xm = l0 + l1 * ( 0.5 * ( pa + pb ) );
			float part;
			if( tail > 0.0 )
			{
				part = du;
				if( xm < -5.54 * tail )
				{
					part = 0.0;
				}
				else if( xm < 0.0 )
				{
					const float z = 0.5 * l1 * du / tail;
					const float az = abs( z );
					float s0;
					if( az > 0.2 )
					{
						s0 = ( 1.0 - exp( -2.0 * az ) ) / ( 2.0 * az );
					}
					else
					{
						s0 = 1.0 - az * ( 1.0 - az * ( ( 2.0 / 3.0 ) - az * ( ( 1.0 / 3.0 ) - az * ( ( 2.0 / 15.0 ) - az * ( 2.0 / 45.0 ) ) ) ) );
					}
					const float top = min( max( l0 + l1 * pa, l0 + l1 * pb ), 0.0 ) / tail;
					part = clamp( exp( top ) * du * s0, 0.0, du );
				}
			}
			else
			{
				part = ( w > 0.0 ) ? du * saturate( xm / w + 0.5 ) : ( ( xm > 0.0 ) ? du : 0.0 );
			}
			acc += part;
			pa = pb;
		}
	}
	return acc;
}

/*
	MediaLayerSlabDepth: the optical depth ( the core's units: density share times length ) of such a layer along p0 -> p1. w the
	softness ( the caller's widened one ), tail the ceiling's ( 0 none ), reachRoot 1 where the edge noise keeps its full reach to the
	outline ( look1.z: its amount scales with the root of the thickness share ), noiseLine the edge noise along the segment as a line,
	n( t ) = clamp( noiseLine.x + noiseLine.y t, 0, 1 ): ( 0.5, 0 ) is the mean shape ( MediaLayerEdgeNoise of a layer without a noise ), a
	tilted line the billows' tangent plane. The segment is clipped to the layer's height range as the core clips it, cut where the
	noise line meets 0 and 1; on each piece both surfaces are linear, and the ceiling's integral less the floor's is clamped at 0 where
	the slab has a thickness ( a piece the line tears is cut where the ceiling meets the floor ), as MediaLayerStepIntegral takes a piece. Exact against the core's march of the same
	mean shape ( the twin's R_MediaLayerSlabDepth against R_MediaLayerOpticalDepth, mediaLayersTest )
*/
float MediaLayerSlabDepth( mediaLayerCore_t L, float3 p0, float3 p1, float w, float tail, float reachRoot, float2 noiseLine )
{
	if( L.span.y <= L.span.x && L.edge.x == 0.0 && L.edge.y == 0.0 )
	{
		return 0.0;
	}
	const float reach = 0.5 * max( L.edge.x, L.edge.y ) * ( 1.0 + 2.0 * abs( L.edge2.x ) ) + 0.5 * w + 1e-3 + 5.54 * tail;
	const float3 hi = L.shape.yzw + float3( 0.0, 0.0, reach );
	const float3 tt = MediaLayerClipBox( p0, p1, -hi, hi );
	if( tt.z <= 0.0 )
	{
		return 0.0;
	}
	const float3 a = p0 + tt.x * ( p1 - p0 );
	const float3 seg = ( p0 + tt.y * ( p1 - p0 ) ) - a;
	// the surfaces as MediaLayerAt makes them on a box: c0 = ez, the noise n less one half plus the bias, times the reach's share
	const float c0 = L.shape.w;
	const float span = 2.0 * c0;
	const float cBase = -c0 + L.span.y * span;
	const float fBase = -c0 + L.span.x * span;
	float q = 0.0;
	if( L.edge.x != 0.0 || L.edge.y != 0.0 )
	{
		const float share = saturate( span / ( L.edge.x + L.edge.y ) );
		q = ( reachRoot > 0.5 ) ? sqrt( share ) : share;
	}
	// the noise line on the clipped segment, and where it meets 0 and 1
	const float nA = noiseLine.x + noiseLine.y * tt.x;
	const float dn = noiseLine.y * ( tt.y - tt.x );
	if( dn == 0.0 )
	{
		// a level noise line ( the mean shape, every layer without the billows' plane ): one piece of constant thickness ( part 1's form,
		// the timing's fast path: the general one below costs the self-shadow ~27 us in the blanket's view )
		const float n = saturate( nA ) - 0.5 + L.edge2.x;
		const float c = cBase + L.edge.x * q * n;
		const float f = fBase - L.edge.y * q * n;
		if( c - f <= 0.0 )
		{
			return 0.0;
		}
		const float ic = MediaLayerSlabEdge( c - a.z, -seg.z, w, tail );
		const float jf = MediaLayerSlabEdge( f - a.z, -seg.z, w, 0.0 );
		return L.span.z * length( seg ) * max( ic - jf, 0.0 );
	}
	float2 cuts = float2( 1.0, 1.0 );
	if( dn != 0.0 )
	{
		const float2 k = ( float2( 0.0, 1.0 ) - nA ) / dn;
		cuts = saturate( float2( min( k.x, k.y ), max( k.x, k.y ) ) );
	}
	float acc = 0.0;
	float u0 = 0.0;
	[loop]		// a loop, not three copies of two edge integrals ( the self-shadow inject's registers )
	for( int i = 0; i < 3; i++ )
	{
		const float u1 = ( i < 2 ) ? cuts[i] : 1.0;
		if( u1 > u0 )
		{
			const float2 n = saturate( nA + dn * float2( u0, u1 ) ) - 0.5 + L.edge2.x;
			float2 c = cBase + L.edge.x * q * n;
			float2 f = fBase - L.edge.y * q * n;
			// the tear ( the ceiling under the floor ), as MediaLayerStepIntegral takes it: c - f is linear on the piece; its part where
			// c > f is kept ( Neon's review of S1: a tilted line can tear a thin slab part of the way )
			const float2 g = c - f;
			float2 uu = float2( u0, u1 );
			if( g.x > 0.0 || g.y > 0.0 )
			{
				if( g.x < 0.0 || g.y < 0.0 )
				{
					const float sTear = g.x / ( g.x - g.y );
					const float uTear = clamp( lerp( u0, u1, sTear ), u0, u1 );		// Neon's second review: never past the piece by rounding
					const float cTear = lerp( c.x, c.y, sTear );
					const float fTear = lerp( f.x, f.y, sTear );
					if( g.x <= 0.0 )
					{
						uu.x = uTear;
						c.x = cTear;
						f.x = fTear;
					}
					else
					{
						uu.y = uTear;
						c.y = cTear;
						f.y = fTear;
					}
				}
				if( uu.y > uu.x )
				{
					const float dz = seg.z * ( uu.y - uu.x );
					const float z0 = a.z + seg.z * uu.x;
					const float ic = MediaLayerSlabEdge( c.x - z0, ( c.y - c.x ) - dz, w, tail );
					const float jf = MediaLayerSlabEdge( f.x - z0, ( f.y - f.x ) - dz, w, 0.0 );
					acc += ( uu.y - uu.x ) * max( ic - jf, 0.0 );
				}
			}
			u0 = u1;
		}
	}
	return L.span.z * length( seg ) * acc;
}

#if defined( ML_BILLOWS ) && ML_BILLOWS
/*
	Lane L B2 ( the billows rebuilt; the owner's ruling 37, "Shaded billows: rebuild them the right way, then show me" ): the self-shadow's
	billows on a plain slab ( MediaLayerSlabDepth's layers ), from a map of the noisy top ( froxel_billow_map.cs.hlsl ), in the form of the
	S1 review's finding 1 ( "exitF" ): the top's tangent plane taken where the shadow segment crosses the mean top, its optical depth faded to
	the flat top's as the segment's plan run across the relief band grows from a third of the finest cell to the whole cell, so that it is
	never worse than the flat top ( lanes/l/B2/model ). Compiled only where ML_BILLOWS is set ( the billows' self-shadow forms and the test
	kernel ); the CPU twin's R_MediaBillow* are the same in double ( renderer/MediaLayers.cpp ).

	MediaBillowShare: the share of the edge amounts the slab takes ( MediaLayerSlabDepth's q ).
*/
float MediaBillowShare( mediaLayerCore_t L, float reachRoot )
{
	if( L.edge.x == 0.0 && L.edge.y == 0.0 )
	{
		return 0.0;
	}
	const float share = saturate( 2.0 * L.shape.w / ( L.edge.x + L.edge.y ) );
	return ( reachRoot > 0.5 ) ? sqrt( share ) : share;
}

// the layer's mean top in its frame ( MediaLayerSlabDepth's ceiling at n = 0.5, with the bias )
float MediaBillowMeanTop( mediaLayerCore_t L, float reachRoot )
{
	return -L.shape.w + L.span.y * 2.0 * L.shape.w + L.edge.x * MediaBillowShare( L, reachRoot ) * L.edge2.x;
}

// where along a -> b ( the volume's frame ) the segment meets the layer's mean top, clamped to the segment: the end nearer the top where it
// does not meet it; a level segment takes a
float MediaBillowCross( mediaLayerCore_t L, float3 a, float3 b, float reachRoot )
{
	const float dz = b.z - a.z;
	return ( dz != 0.0 ) ? saturate( ( MediaBillowMeanTop( L, reachRoot ) - a.z ) / dz ) : 0.0;
}

// a -> b lies wholly under the band the top's noise can reach ( full fog whatever the top: the floor does not move with it, and the top's
// lowest reach stays over the floor, so no tear ) or wholly over the ceiling's reach ( no fog ): the plane and the flat top give the same
// depth there ( Neon's design read: no map fetch, no second closed form; its review: the tear's guard )
bool MediaBillowOutside( mediaLayerCore_t L, float3 a, float3 b, float reachRoot, float tail )
{
	const float cMean = MediaBillowMeanTop( L, reachRoot );
	const float reach = 0.5 * L.edge.x * MediaBillowShare( L, reachRoot );
	const float below = cMean - reach - ( ( tail > 0.0 ) ? 0.0 : 0.5 * L.span.w );
	const float above = cMean + reach + ( ( tail > 0.0 ) ? 5.54 * tail : 0.5 * L.span.w );
	const bool noTear = cMean - reach > -L.shape.w + L.span.x * 2.0 * L.shape.w;		// the floor's height ( MediaLayerSlabDepth's fBase )
	return ( L.edge.y == 0.0 && noTear && max( a.z, b.z ) < below ) || min( a.z, b.z ) > above;
}

// the plane's weight from the segment's slope: its plan run across the band where the top's shape counts ( the relief: the edge amount's
// share times reliefShare; or half the tail above it, or the softness where there is no tail, if larger: Neon's design read ) against the
// finest cell: 1 up to a third of the cell, 0 from the whole cell on; 0 for a level segment or no cell, 1 for a vertical one
float MediaBillowFade( mediaLayerCore_t L, float3 seg, float reachRoot, float reliefShare, float cell, float tail )
{
	const float denom = abs( seg.z ) * cell;
	if( !( denom > 0.0 ) )		// a level segment, no cell, or their product under float's range ( Neon's review: no 0 / 0 )
	{
		return 0.0;
	}
	const float band = max( L.edge.x * MediaBillowShare( L, reachRoot ) * reliefShare, ( tail > 0.0 ) ? 0.5 * tail : L.span.w );
	return saturate( 1.5 - 1.5 * band * length( seg.xy ) / denom );
}

// the optical depth along p0 -> p1 with the noise line noiseLine ( the plane ) weighted by fade, the mean top by 1 - fade: two closed forms,
// the level one skipped at fade 1, the plane's at fade 0 ( the flat top alone ). One call site of the closed form for every piece of the
// billows' forms ( Neon's review: a second call with a line the compiler cannot fold doubled the code ), in a loop ( registers )
float MediaBillowSlabDepth( mediaLayerCore_t L, float3 p0, float3 p1, float w, float tail, float reachRoot, float2 noiseLine, float fade )
{
	const float f = saturate( fade );
	float tau = 0.0;
	[loop]
	for( int i = ( f >= 1.0 ) ? 1 : 0; i < ( ( f > 0.0 ) ? 2 : 1 ); i++ )
	{
		const float2 nl = ( i == 0 ) ? float2( 0.5, 0.0 ) : noiseLine;
		tau += ( ( i == 0 ) ? 1.0 - f : f ) * MediaLayerSlabDepth( L, p0, p1, w, tail, reachRoot, nl );
	}
	return tau;
}
#endif

#endif // MEDIA_LAYERS_INC_HLSL
