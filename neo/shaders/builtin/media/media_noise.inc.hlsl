// media_noise.inc.hlsl - the 2D noise slots of track M's layers ( WP-M1c ): the 2D form of V4's slots
// ( builtin/volumetrics/froxel_media.inc.hlsl ), the same hashes, kinds, octave cut and operations, over a layer's plan
// ( x, y in the volume's frame ). Like the layer core it includes nothing and reads no resource or constant: the core
// includes it, and its CPU twin is in renderer/MediaLayers.cpp ( ML_Slot* ), function for function.
//
// The lattice is the plane z = 0 of V4's: PCG3D of ( cell.x, cell.y, 0 ) plus the seed times V4's three constants, so a
// layer and a 3D medium with the same seed and frequency see the same field on that plane. No tile ( a layer's noise is in
// its volume's frame, which never wraps ).

#ifndef MEDIA_NOISE_INC_HLSL
#define MEDIA_NOISE_INC_HLSL

#include "builtin/media/steerable_noise.inc.hlsl"

#define MEDIA_NOISE_NONE			0	// off ( V4's FOG_NOISE_NONE )
#define MEDIA_NOISE_FBM				1	// gradient-noise fBm: soft lumps
#define MEDIA_NOISE_WORLEY			2	// cellular: 1 - F1 ( metric 0 ), F2 - F1 ( metric 1 )
#define MEDIA_NOISE_PERLINWORLEY	3	// fBm remapped by Worley's fBm
#define MEDIA_NOISE_CURL			4	// the curl of a noise potential: a warp of the points later slots read
#define MEDIA_NOISE_TEST			5	// the reference model's stand-in ( two products of sines, media_layers.inc.hlsl ): the core's fixed cases
#define MEDIA_NOISE_STEERABLE		6	// WP-R5b / H1: Rice anisotropic steerable Perlin with analytic gradient

// Optional per-thread flow override from Rankine swirl eddies (t8) and stir tiles (t9) in froxel_media_layers; 0 when idle
static float4 g_MediaSteerOverride = float4( 0.0, 0.0, 0.0, 0.0 );
// Optional per-thread 2D coordinate displacement in volume plan units from stir tiles (t9); 0 when idle
static float2 g_MediaNoiseShift = float2( 0.0, 0.0 );

void MediaSteerableParams( uint metric, out float2 dir, out float alpha, out float swirl )
{
	SteerableDecodeMetric( float( metric ), dir, alpha );
	swirl = 0.0;
	if( g_MediaSteerOverride.z > 0.0 )
	{
		dir = g_MediaSteerOverride.xy;
		alpha = g_MediaSteerOverride.z;
		swirl = g_MediaSteerOverride.w;
	}
}

#define MEDIA_OP_MULTIPLY	0
#define MEDIA_OP_ADD		1
#define MEDIA_OP_ERODE		2
#define MEDIA_OP_REMAP		3

// PCG3D ( Jarzynski and Olano 2020 ), V4's FroxelPcg3d
uint3 MediaPcg3d( uint3 v )
{
	v = v * 1664525u + 1013904223u;
	v.x += v.y * v.z;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	v ^= v >> 16u;
	v.x += v.y * v.z;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	return v;
}

// two numbers in [ 0, 1 ) of a plan cell's hash ( V4's FroxelCellHash on z = 0, no tile; its 24 high bits, exact in a float )
float2 MediaCellHash01( int2 cell, uint seed )
{
	const uint3 h = MediaPcg3d( uint3( int3( cell, 0 ) ) + seed * uint3( 0x9E3779B9u, 0x7F4A7C15u, 0x6A09E667u ) );
	return float2( h.xy >> 8u ) * ( 1.0 / 16777216.0 );
}

// 2D gradient noise at p ( in cells ): x the value ( about -1 .. 1 ), yz its gradient in cells. Random gradients in the
// square at the corners, V4's quintic blend
float3 MediaGradientNoise( float2 p, uint seed )
{
	const float2 i = floor( p );
	const float2 f = p - i;
	const int2 c = int2( i );
	const float2 u = f * f * f * ( f * ( f * 6.0 - 15.0 ) + 10.0 );
	const float2 du = 30.0 * f * f * ( f * ( f - 2.0 ) + 1.0 );
	const float2 ga = MediaCellHash01( c, seed ) * 2.0 - 1.0;
	const float2 gb = MediaCellHash01( c + int2( 1, 0 ), seed ) * 2.0 - 1.0;
	const float2 gc = MediaCellHash01( c + int2( 0, 1 ), seed ) * 2.0 - 1.0;
	const float2 gd = MediaCellHash01( c + int2( 1, 1 ), seed ) * 2.0 - 1.0;
	const float va = dot( ga, f );
	const float vb = dot( gb, f - float2( 1.0, 0.0 ) );
	const float vc = dot( gc, f - float2( 0.0, 1.0 ) );
	const float vd = dot( gd, f - float2( 1.0, 1.0 ) );
	const float k0 = vb - va;
	const float k1 = vc - va;
	const float k2 = va - vb - vc + vd;
	const float value = va + u.x * k0 + u.y * k1 + u.x * u.y * k2;
	const float2 gradient = ga + u.x * ( gb - ga ) + u.y * ( gc - ga ) + u.x * u.y * ( ga - gb - gc + gd ) + du * float2( k0 + u.y * k2, k1 + u.x * k2 );
	return float3( value, gradient );
}

// 2D cellular noise at p ( in cells ): one feature a cell, moved inside it by jitter, the nine cells round p; metric 0
// gives 1 - F1, 1 gives F2 - F1 ( jitter at most 0.5 there, as V4 ), each cut to 0 .. 1
float MediaWorley( float2 p, uint seed, float jitter, uint metric )
{
	const float2 i = floor( p );
	const float2 f = p - i;
	const int2 c = int2( i );
	const float spread = ( metric == 1 ) ? min( jitter, 0.5 ) : jitter;
	float f1 = 64.0;
	float f2 = 64.0;
	[unroll]
	for( int y = -1; y <= 1; y++ )
	{
		[unroll]
		for( int x = -1; x <= 1; x++ )
		{
			const float2 feature = float2( x, y ) + 0.5 + spread * ( MediaCellHash01( c + int2( x, y ), seed ) - 0.5 );
			const float2 e = feature - f;
			const float d = dot( e, e );
			f2 = ( d < f1 ) ? f1 : min( f2, d );
			f1 = min( f1, d );
		}
	}
	return ( metric == 1 ) ? saturate( sqrt( f2 ) - sqrt( f1 ) ) : saturate( 1.0 - sqrt( f1 ) );
}

// one kind as fBm with V4's octave cut: an octave whose cell is under width is left out, faded in up to twice the width
// ( V4: the width is two froxel widths' half; here the core's cut ). 0 .. 1, middle 0.5
float MediaNoiseOctaves( uint type, float2 q, float frequency, uint octaves, float gain, float jitter, uint metric, uint seed, float width )
{
	float2 steerDir = float2( 1.0, 0.0 );
	float steerAlpha = 1.0;
	float steerSwirl = 0.0;
	const bool steerable = ( type == MEDIA_NOISE_STEERABLE );
	if( steerable )
	{
		MediaSteerableParams( metric, steerDir, steerAlpha, steerSwirl );
	}
	const float effWidth = width * steerAlpha;
	const float wanted = clamp( log2( 1.0 / max( frequency * 2.0 * effWidth, 1e-6 ) ) + 1.0, 0.0, float( octaves ) );
	float sum = 0.0;
	float total = 0.0;
	float amplitude = 1.0;
	float f = frequency;
	for( uint o = 0; o < octaves; o++ )
	{
		total += amplitude;
		const float fade = saturate( wanted - float( o ) );
		if( fade > 0.0 )
		{
			float n;
			if( type == MEDIA_NOISE_WORLEY )
			{
				n = MediaWorley( q * f, seed + o, jitter, metric );
			}
			else if( steerable )
			{
				n = saturate( 0.5 + 0.5 * SteerablePerlin2DValue( q * f, steerDir, steerAlpha, steerSwirl, seed + o ) );
			}
			else
			{
				n = saturate( 0.5 + 0.5 * MediaGradientNoise( q * f, seed + o ).x );
			}
			sum += amplitude * fade * ( n - 0.5 );
		}
		amplitude *= gain;
		f *= 2.0;
	}
	return saturate( 0.5 + sum / max( total, 1e-6 ) );
}

// the 2D curl of a potential of gradient noise ( d/dy, -d/dx ), fBm with the same cut, in cells of each octave
float2 MediaCurl( float2 q, float frequency, uint octaves, float gain, uint seed, float width )
{
	q += g_MediaNoiseShift;
	const float wanted = clamp( log2( 1.0 / max( frequency * 2.0 * width, 1e-6 ) ) + 1.0, 0.0, float( octaves ) );
	float2 sum = float2( 0.0, 0.0 );
	float total = 0.0;
	float amplitude = 1.0;
	float f = frequency;
	for( uint o = 0; o < octaves; o++ )
	{
		total += amplitude;
		const float fade = saturate( wanted - float( o ) );
		if( fade > 0.0 )
		{
			const float2 g = MediaGradientNoise( q * f, seed + o ).yz;
			sum += amplitude * fade * float2( g.y, -g.x );
		}
		amplitude *= gain;
		f *= 2.0;
	}
	return sum / max( total, 1e-6 );
}

/*
	One slot's noise n, 0 .. 1, at q ( a curl slot gives 0: it only warps ). kind: x type, y op, z octaves, w metric;
	shape: x frequency ( 1 / the base cell in units ), y gain, z strength, w bias. Worley's jitter is 1 ( 0.5 for F2 - F1 ).
*/
float MediaSlotNoise( float4 kind, float4 shape, float2 q, uint seed, float width )
{
	q += g_MediaNoiseShift;
	const uint type = uint( kind.x );
	const uint octaves = clamp( uint( kind.z ), 1u, 8u );
	float n;
	if( type == MEDIA_NOISE_PERLINWORLEY )
	{
		const float fbm = MediaNoiseOctaves( MEDIA_NOISE_FBM, q, shape.x, octaves, shape.y, 1.0, 0, seed, width );
		const float worley = MediaNoiseOctaves( MEDIA_NOISE_WORLEY, q, shape.x, octaves, shape.y, 1.0, 0, seed + 32u, width );
		n = saturate( ( fbm - ( worley - 1.0 ) ) / max( 2.0 - worley, 1e-3 ) );
	}
	else
	{
		n = MediaNoiseOctaves( type, q, shape.x, octaves, shape.y, 1.0, uint( kind.w ), seed, width );
	}
	return saturate( n + shape.w );
}

/*
	Lane L S1 ( the billows, the second review's Proposal 2 ): an fBm slot's n and its gradient at q ( per unit of q ), the same sum as
	MediaSlotNoise's ( MediaNoiseOctaves of MEDIA_NOISE_FBM, then n + bias saturated ): each octave's 0.5 + 0.5 v adds 0.5 f grad v
	where it is not clamped, times its amplitude and fade; the gradient is 0 where the sum or the bias clamps it. x n, yz the gradient,
	w 1 for an fBm slot; any other kind gives ( 0.5, 0, 0, 0 ) ( the caller keeps the mean top )
*/
float4 MediaSlotNoiseGrad( float4 kind, float4 shape, float2 q, uint seed, float width )
{
	q += g_MediaNoiseShift;
	const uint type = uint( kind.x );
	if( type != MEDIA_NOISE_FBM && type != MEDIA_NOISE_STEERABLE )
	{
		return float4( 0.5, 0.0, 0.0, 0.0 );
	}
	float2 steerDir = float2( 1.0, 0.0 );
	float steerAlpha = 1.0;
	float steerSwirl = 0.0;
	const bool steerable = ( type == MEDIA_NOISE_STEERABLE );
	if( steerable )
	{
		MediaSteerableParams( uint( kind.w ), steerDir, steerAlpha, steerSwirl );
	}
	const uint octaves = clamp( uint( kind.z ), 1u, 8u );
	const float frequency = shape.x;
	const float effWidth = width * steerAlpha;
	const float wanted = clamp( log2( 1.0 / max( frequency * 2.0 * effWidth, 1e-6 ) ) + 1.0, 0.0, float( octaves ) );
	float sum = 0.0;
	float2 grad = float2( 0.0, 0.0 );
	float total = 0.0;
	float amplitude = 1.0;
	float f = frequency;
	for( uint o = 0; o < octaves; o++ )
	{
		total += amplitude;
		const float fade = saturate( wanted - float( o ) );
		if( fade > 0.0 )
		{
			const float3 g = steerable ? SteerablePerlin2D( q * f, steerDir, steerAlpha, steerSwirl, seed + o ) : MediaGradientNoise( q * f, seed + o );
			const float v = 0.5 + 0.5 * g.x;
			sum += amplitude * fade * ( saturate( v ) - 0.5 );
			if( v > 0.0 && v < 1.0 )
			{
				grad += ( amplitude * fade * 0.5 * f ) * g.yz;
			}
		}
		amplitude *= shape.y;
		f *= 2.0;
	}
	const float inner = 0.5 + sum / max( total, 1e-6 );
	const float outer = saturate( inner ) + shape.w;
	const bool open = inner > 0.0 && inner < 1.0 && outer > 0.0 && outer < 1.0;
	return float4( saturate( outer ), open ? grad / max( total, 1e-6 ) : float2( 0.0, 0.0 ), 1.0 );
}

// slots 1 and 2 ( density ) applied in order from v = 1, V4's operations; a curl slot warps the point the next reads
float MediaDensitySlots( float4 kind1, float4 shape1, float4 kind2, float4 shape2, float2 q, uint seed, float width )
{
	float v = 1.0;
	[unroll]
	for( uint s = 0; s < 2; s++ )
	{
		const float4 kind = ( s == 0 ) ? kind1 : kind2;
		const float4 shape = ( s == 0 ) ? shape1 : shape2;
		const uint type = uint( kind.x );
		const uint slotSeed = seed + 1u + 64u * s;
		if( type == MEDIA_NOISE_CURL )
		{
			q += MediaCurl( q, shape.x, clamp( uint( kind.z ), 1u, 8u ), shape.y, slotSeed, width ) * shape.z;
			continue;
		}
		if( !( ( type >= MEDIA_NOISE_FBM && type <= MEDIA_NOISE_PERLINWORLEY ) || type == MEDIA_NOISE_STEERABLE ) )
		{
			continue;
		}
		const float n = MediaSlotNoise( kind, shape, q, slotSeed, width );
		const uint op = uint( kind.y );
		if( op == MEDIA_OP_ADD )
		{
			v = saturate( v + n * shape.z );
		}
		else if( op == MEDIA_OP_ERODE )
		{
			v = saturate( ( v - n * shape.z ) / max( 1.0 - n * shape.z, 1e-3 ) );
		}
		else if( op == MEDIA_OP_REMAP )
		{
			v = saturate( ( v - n ) / max( 1.0 - n, 1e-3 ) );
		}
		else
		{
			v *= n;
		}
	}
	return v;
}

/*
	THE STEP RULE'S VIEW OF A SLOT ( the core's MediaLayerStepPlan ). A step's linear surface misses a noise of curvature K
	( per unit^2, times the amplitude ) by at most K h^2 / 8, and a kinked one ( Worley's cones and creases, slope L ) by
	L h / 2. Every kept octave counts by its share of the fBm and its fade at the width ( Neon's read of M1c: the finest
	octave alone over- or under-counts with the gain ). Gradient noise's 0.5 + 0.5 g has a curvature of about 6.5 a cell^2
	( Neon's estimate; the brute-force gate of mediaLayersTest checks it ), Worley's 1 - F1 a slope of 1 a cell, F2 - F1 of 2.
*/
float MediaSlotCurvature( float type, float metric )
{
	if( uint( type ) == MEDIA_NOISE_WORLEY )
	{
		return 0.0;
	}
	if( uint( type ) == MEDIA_NOISE_STEERABLE )
	{
		float2 dir;
		float alpha;
		float swirl;
		MediaSteerableParams( uint( metric ), dir, alpha, swirl );
		return 6.5 * alpha * alpha;
	}
	return 6.5;
}

float MediaSlotSlope( float type, float metric )
{
	const uint t = uint( type );
	return ( t == MEDIA_NOISE_WORLEY ) ? ( ( uint( metric ) == 1 ) ? 2.0 : 1.0 ) : ( ( t == MEDIA_NOISE_PERLINWORLEY ) ? 1.0 : 0.0 );
}

// the step count a plan length needs for a slot of the given amplitude and tolerance, its octaves faded at width
float MediaSlotNeed( float4 kind, float frequency, float gain, float amplitude, float tol, float plan, float width )
{
	const uint octaves = clamp( uint( kind.z ), 1u, 8u );
	const float k2 = MediaSlotCurvature( kind.x, kind.w );
	const float k1 = MediaSlotSlope( kind.x, kind.w );
	float steerScale = 1.0;
	if( uint( kind.x ) == MEDIA_NOISE_STEERABLE )
	{
		float2 dir;
		float alpha;
		float swirl;
		MediaSteerableParams( uint( kind.w ), dir, alpha, swirl );
		steerScale = alpha;
	}
	const float effWidth = width * steerScale;
	float total = 0.0;
	float amp = 1.0;
	for( uint o = 0; o < octaves; o++ )
	{
		total += amp;
		amp *= gain;
	}
	float c2 = 0.0;
	float c1 = 0.0;
	amp = 1.0 / max( total, 1e-6 );
	float f = frequency;
	for( uint j = 0; j < octaves; j++ )
	{
		const float fade = saturate( log2( max( 1.0 / max( f, 1e-12 ), 1e-12 ) / max( effWidth, 1e-12 ) ) );
		c2 += amp * fade * f * f;
		c1 += amp * fade * f;
		amp *= gain;
		f *= 2.0;
	}
	return max( plan * sqrt( amplitude * k2 * c2 / ( 8.0 * tol ) ), plan * amplitude * k1 * c1 / ( 2.0 * tol ) );
}

// the width ( V4's cut: an octave whose cell is under it is out, faded in to twice it ) at which a slot's need falls to N
// steps: the octaves from the coarsest are added until the need passes N, and the one that passes it is faded by the
// fraction that keeps N, so the width moves continuously with the plan length. At least the footprint
float MediaSlotCutWidth( float4 kind, float frequency, float gain, float amplitude, float tol, float plan, float N, float footprint )
{
	if( MediaSlotNeed( kind, frequency, gain, amplitude, tol, plan, footprint ) <= N )
	{
		return footprint;
	}
	const uint octaves = clamp( uint( kind.z ), 1u, 8u );
	float steerScale = 1.0;
	if( uint( kind.x ) == MEDIA_NOISE_STEERABLE )
	{
		float2 dir;
		float alpha;
		float swirl;
		MediaSteerableParams( uint( kind.w ), dir, alpha, swirl );
		steerScale = alpha;
	}
	float before = 0.0;
	for( uint o = 0; o < octaves; o++ )
	{
		const float cell = 1.0 / max( frequency * exp2( float( o ) ), 1e-12 );
		// the need with octaves 0 .. o whole: a width of half the cell of octave o keeps it whole and drops the finer
		const float after = MediaSlotNeed( kind, frequency, gain, amplitude, tol, plan, max( 0.5 * cell / steerScale, footprint ) );
		if( after > N )
		{
			// the need grows with the square root of the fade where the curvature rules it, linearly where Worley's slope does:
			// the smaller of the two fractions keeps N either way ( Neon's review )
			const float fracLin = ( N - before ) / max( after - before, 1e-12 );
			const float fracSq = ( N * N - before * before ) / max( after * after - before * before, 1e-12 );
			const float frac = saturate( min( fracLin, fracSq ) );
			return max( ( cell / steerScale ) / exp2( frac ), footprint );
		}
		before = after;
	}
	return footprint;
}

#endif // MEDIA_NOISE_INC_HLSL
