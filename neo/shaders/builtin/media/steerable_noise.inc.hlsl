// steerable_noise.inc.hlsl - WP-R5b / H1: Rice (SIGGRAPH Talks '25) quadratic-form anisotropic SteerablePerlin2D/3D
// with quotient-rule exact analytic gradients (zero extra hashes, 1/sqrt(lambda_perp) Cauchy-Schwarz bound).
//
// Standalone dependency-free header (no includes, no buffers/textures/cbuffers read here) shared across Track M
// (MEDIA_NOISE_STEERABLE = 6), WP-B2 shaded billows, bounded 3D dust (FOG_NOISE_STEERABLE = 5), t8 Rankine swirls,
// WP-J15 liquids, and WP-J16 caustics.

#ifndef STEERABLE_NOISE_INC_HLSL
#define STEERABLE_NOISE_INC_HLSL

// WP-R5b / H1: kinematic Rankine vortex eddy (32 bytes, max 16 per view = 512 bytes)
struct swirlEddy_t
{
	float4	centerRadius;	// xyz = center in view-relative space, w = core radius R (units, >= 1)
	float4	axisStrength;	// xyz = unit vortex axis, w = signed swirl strength
};

// PCG3D (Jarzynski and Olano 2020), matching MediaPcg3d / FroxelPcg3d
uint3 SteerablePcg3d( uint3 v )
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

float2 SteerableHash2( int2 cell, uint seed )
{
	const uint3 h = SteerablePcg3d( uint3( int3( cell, 0 ) ) + seed * uint3( 0x9E3779B9u, 0x7F4A7C15u, 0x6A09E667u ) );
	return float2( h.xy >> 8u ) * ( 1.0 / 16777216.0 );
}

float3 SteerableHash3( int3 cell, uint tile, uint seed )
{
	if( tile > 0u )
	{
		const int t = int( tile );
		cell = ( cell % t + t ) % t;
	}
	const uint3 h = SteerablePcg3d( uint3( cell ) + seed * uint3( 0x9E3779B9u, 0x7F4A7C15u, 0x6A09E667u ) );
	return float3( h >> 8u ) * ( 1.0 / 16777216.0 );
}

// Unpack packed metric float: bits 0..7 = angle (0..255 -> 0..2pi), bits 8..15 = anisotropy code
// (0 -> default alpha 2.0; 1..255 -> alpha in [1.0, 4.0], 256 -> exact isotropic alpha = 1.0 at angle 0).
void SteerableDecodeMetric( float metric, out float2 dir, out float aniso )
{
	const uint m = uint( max( metric, 0.0 ) + 0.5 );
	const float theta = float( m & 255u ) * ( 6.28318530718 / 256.0 );
	sincos( theta, dir.y, dir.x );
	const uint code = ( m >> 8u ) & 255u;
	aniso = ( code == 0u ) ? 2.0 : ( 1.0 + 3.0 * ( float( code - 1u ) / 254.0 ) );
}

// Smooth regularized Rankine vortex contribution at view-relative point relPos:
// returns xyz = tangential flow velocity vector, w = signed vorticity twist angle.
float4 SteerableEvalEddy( float3 relPos, swirlEddy_t e )
{
	const float R = max( e.centerRadius.w, 1.0 );
	const float invR = 1.0 / R;
	const float3 rVec = relPos - e.centerRadius.xyz;
	const float3 a = e.axisStrength.xyz;
	const float zAlong = dot( rVec, a );
	const float3 rPerp = rVec - zAlong * a;
	const float zNorm2 = ( zAlong * invR ) * ( zAlong * invR );
	const float rNorm2 = dot( rPerp, rPerp ) * ( invR * invR );
	if( rNorm2 > 16.0 || zNorm2 > 9.0 )
	{
		return float4( 0.0, 0.0, 0.0, 0.0 );
	}
	const float zFade = exp( -zNorm2 );
	const float edgeFade = ( 1.0 - smoothstep( 9.0, 16.0, rNorm2 ) ) * ( 1.0 - smoothstep( 6.0, 9.0, zNorm2 ) );
	const float invDen = 1.0 / ( 1.0 + rNorm2 );
	const float3 vTang = cross( a, rPerp ) * ( e.axisStrength.w * zFade * edgeFade * invDen * invR );
	const float omega = e.axisStrength.w * zFade * edgeFade * ( invDen * invDen ) * 0.25;
	return float4( vTang, omega );
}

// Rice quadratic-form anisotropic 2D Perlin noise at p (in cells) elongated along uDir by factor alpha in [1, 4]:
// returns x = value (~ -1 .. 1), yz = exact analytic quotient-rule gradient in cells.
// Degenerates to standard isotropic gradient noise when alpha <= 1.0 and swirlAngle == 0.0.
float3 SteerablePerlin2D( float2 p, float2 uDir, float alpha, float swirlAngle, uint seed )
{
	const float uLen2 = dot( uDir, uDir );
	const float2 u = ( uLen2 > 1e-12 ) ? ( uDir * rsqrt( uLen2 ) ) : float2( 1.0, 0.0 );
	const float a = clamp( alpha, 1.0, 4.0 );
	const float aCoeff = a * a - 1.0;
	const float invAlpha = 1.0 / a;

	float sn = 0.0;
	float cs = 1.0;
	const bool doSwirl = ( swirlAngle != 0.0 );
	if( doSwirl )
	{
		sincos( swirlAngle, sn, cs );
	}

	const float2 i = floor( p );
	const float2 f = p - i;
	const int2 c = int2( i );
	const float2 uQ = f * f * f * ( f * ( f * 6.0 - 15.0 ) + 10.0 );
	const float2 duQ = 30.0 * f * f * ( f * ( f - 2.0 ) + 1.0 );

	float W = 0.0;
	float2 dW = float2( 0.0, 0.0 );
	float S = 0.0;
	float2 dS = float2( 0.0, 0.0 );

	[unroll]
	for( int oy = 0; oy <= 1; oy++ )
	{
		const float sy = ( oy == 0 ) ? ( 1.0 - uQ.y ) : uQ.y;
		const float dsy = ( oy == 0 ) ? -duQ.y : duQ.y;
		[unroll]
		for( int ox = 0; ox <= 1; ox++ )
		{
			const float sx = ( ox == 0 ) ? ( 1.0 - uQ.x ) : uQ.x;
			const float dsx = ( ox == 0 ) ? -duQ.x : duQ.x;
			const float s = sx * sy;
			const float2 ds = float2( dsx * sy, sx * dsy );

			const float2 d = f - float2( ox, oy );
			const float dPar = dot( d, u );
			const float2 dPerp = d - dPar * u;
			const float e = ( aCoeff > 0.0 ) ? exp( -0.5 * aCoeff * dot( dPerp, dPerp ) ) : 1.0;
			const float w = s * e;
			const float2 dw = e * ( ds - ( s * aCoeff ) * dPerp );

			float2 g = SteerableHash2( c + int2( ox, oy ), seed ) * 2.0 - 1.0;
			if( doSwirl )
			{
				g = float2( g.x * cs - g.y * sn, g.x * sn + g.y * cs );
			}
			const float2 Bg = g + ( invAlpha - 1.0 ) * dot( g, u ) * u;
			const float v = dot( Bg, d );

			W += w;
			dW += dw;
			S += w * v;
			dS += dw * v + w * Bg;
		}
	}

	const float invW = 1.0 / max( W, 1e-12 );
	const float val = S * invW;
	const float2 grad = ( dS - val * dW ) * invW;
	return float3( val, grad );
}

// Value-only version of SteerablePerlin2D (identical scalar output without gradient math).
float SteerablePerlin2DValue( float2 p, float2 uDir, float alpha, float swirlAngle, uint seed )
{
	const float uLen2 = dot( uDir, uDir );
	const float2 u = ( uLen2 > 1e-12 ) ? ( uDir * rsqrt( uLen2 ) ) : float2( 1.0, 0.0 );
	const float a = clamp( alpha, 1.0, 4.0 );
	const float aCoeff = a * a - 1.0;
	const float invAlpha = 1.0 / a;

	float sn = 0.0;
	float cs = 1.0;
	const bool doSwirl = ( swirlAngle != 0.0 );
	if( doSwirl )
	{
		sincos( swirlAngle, sn, cs );
	}

	const float2 i = floor( p );
	const float2 f = p - i;
	const int2 c = int2( i );
	const float2 uQ = f * f * f * ( f * ( f * 6.0 - 15.0 ) + 10.0 );

	float W = 0.0;
	float S = 0.0;

	[unroll]
	for( int oy = 0; oy <= 1; oy++ )
	{
		const float sy = ( oy == 0 ) ? ( 1.0 - uQ.y ) : uQ.y;
		[unroll]
		for( int ox = 0; ox <= 1; ox++ )
		{
			const float sx = ( ox == 0 ) ? ( 1.0 - uQ.x ) : uQ.x;
			const float s = sx * sy;

			const float2 d = f - float2( ox, oy );
			const float dPar = dot( d, u );
			const float2 dPerp = d - dPar * u;
			const float e = ( aCoeff > 0.0 ) ? exp( -0.5 * aCoeff * dot( dPerp, dPerp ) ) : 1.0;
			const float w = s * e;

			float2 g = SteerableHash2( c + int2( ox, oy ), seed ) * 2.0 - 1.0;
			if( doSwirl )
			{
				g = float2( g.x * cs - g.y * sn, g.x * sn + g.y * cs );
			}
			const float2 Bg = g + ( invAlpha - 1.0 ) * dot( g, u ) * u;
			const float v = dot( Bg, d );

			W += w;
			S += w * v;
		}
	}

	return S / max( W, 1e-12 );
}

// Rice quadratic-form anisotropic 3D Perlin noise at p (in cells) elongated along 3D uDir by factor alpha in [1, 4],
// supporting optional periodic tile wrapping (tile == 0 disables wrap). Returns x = value, yzw = exact analytic gradient.
float4 SteerablePerlin3D( float3 p, float3 uDir, float alpha, uint tile, uint seed )
{
	const float uLen2 = dot( uDir, uDir );
	const float3 u = ( uLen2 > 1e-12 ) ? ( uDir * rsqrt( uLen2 ) ) : float3( 1.0, 0.0, 0.0 );
	const float a = clamp( alpha, 1.0, 4.0 );
	const float aCoeff = a * a - 1.0;
	const float invAlpha = 1.0 / a;

	const float3 i = floor( p );
	const float3 f = p - i;
	const int3 c = int3( i );
	const float3 uQ = f * f * f * ( f * ( f * 6.0 - 15.0 ) + 10.0 );
	const float3 duQ = 30.0 * f * f * ( f * ( f - 2.0 ) + 1.0 );

	float W = 0.0;
	float3 dW = float3( 0.0, 0.0, 0.0 );
	float S = 0.0;
	float3 dS = float3( 0.0, 0.0, 0.0 );

	[unroll]
	for( int oz = 0; oz <= 1; oz++ )
	{
		const float sz = ( oz == 0 ) ? ( 1.0 - uQ.z ) : uQ.z;
		const float dsz = ( oz == 0 ) ? -duQ.z : duQ.z;
		[unroll]
		for( int oy = 0; oy <= 1; oy++ )
		{
			const float sy = ( oy == 0 ) ? ( 1.0 - uQ.y ) : uQ.y;
			const float dsy = ( oy == 0 ) ? -duQ.y : duQ.y;
			[unroll]
			for( int ox = 0; ox <= 1; ox++ )
			{
				const float sx = ( ox == 0 ) ? ( 1.0 - uQ.x ) : uQ.x;
				const float dsx = ( ox == 0 ) ? -duQ.x : duQ.x;
				const float s = sx * sy * sz;
				const float3 ds = float3( dsx * sy * sz, sx * dsy * sz, sx * sy * dsz );

				const float3 d = f - float3( ox, oy, oz );
				const float dPar = dot( d, u );
				const float3 dPerp = d - dPar * u;
				const float e = ( aCoeff > 0.0 ) ? exp( -0.5 * aCoeff * dot( dPerp, dPerp ) ) : 1.0;
				const float w = s * e;
				const float3 dw = e * ( ds - ( s * aCoeff ) * dPerp );

				const float3 g = SteerableHash3( c + int3( ox, oy, oz ), tile, seed ) * 2.0 - 1.0;
				const float3 Bg = g + ( invAlpha - 1.0 ) * dot( g, u ) * u;
				const float v = dot( Bg, d );

				W += w;
				dW += dw;
				S += w * v;
				dS += dw * v + w * Bg;
			}
		}
	}

	const float invW = 1.0 / max( W, 1e-12 );
	const float val = S * invW;
	const float3 grad = ( dS - val * dW ) * invW;
	return float4( val, grad );
}

#endif // STEERABLE_NOISE_INC_HLSL
