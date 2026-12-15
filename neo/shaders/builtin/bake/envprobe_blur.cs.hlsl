// envprobe_blur.cs.hlsl - TRACK J ( WP-J34 ): the environment probe bake's blur on the GPU. The same arithmetic as the CPU
// job CalculateRadianceJob ( renderer/RenderWorld_envprobes.cpp ), so the reflections are today's and the CPU code checks
// them ( bakeEnvironmentProbes compareBlur ). One thread a texel of one level; a dispatch a level ( mip 0 one bilinear tap
// along the texel's direction, mips 1..8 the bake's 1,000 GGX samples in today's order ). Every float operation is written
// out as the CPU writes it ( idVec3's dot, cross, Normalize, operator/=; MapXYSToDirection; R_SampleCubeMapHDR16F_Bilinear )
// and marked precise, so the compiler may neither reorder nor contract it; the store is F32toF16's truncation in integer
// operations. The GPU's own division and square root are not correctly rounded ( Vulkan allows 2.5 ULP ) and moved
// bilinear taps by a last bit, which at mip 0 ( every tap on a texel's centre ) picked the neighbour texel's weight:
// review J34-r1 replaces both by DivRN and SqrtRN, IEEE round-to-nearest-even in 32-bit integer steps, so every operation
// here gives the CPU's bits ( review/J34/tools/rn_test.c checks the two against SSE's divss and sqrtss ).
#include "vulkan.hlsli"

// *INDENT-OFF*
struct EnvprobeBlurConstants
{
	int4	level;		// x the mip, y its size, z the first output texel of its face 0, w the samples ( 0 at mip 0 )
	int4	table;		// x the first half vector of this mip, y the capture size ( 256 ), z 1 = write the float sums, w 0
};

VK_PUSH_CONSTANT ConstantBuffer<EnvprobeBlurConstants> g_Blur : register( b0 );

Texture2DArray<float4>		t_Faces		: register( t0 );	// the six faces, rgb as the bake's half table decodes them
StructuredBuffer<float4>	t_GgxH		: register( t1 );	// bakeContext_t::ggxH: the tangent-space half vectors
RWStructuredBuffer<uint2>	u_Levels	: register( u0 );	// x = r | g << 16, y = b: F32toF16's bits
RWStructuredBuffer<float4>	u_Sums		: register( u1 );	// compareBlur: the float result before the store
// *INDENT-ON*

// tr.cubeAxis ( RenderSystem_init.cpp ): [axis][row]
static const float3 c_CubeAxis[18] =
{
	float3( 1, 0, 0 ), float3( 0, 0, 1 ), float3( 0, 1, 0 ),
	float3( -1, 0, 0 ), float3( 0, 0, -1 ), float3( 0, 1, 0 ),
	float3( 0, 1, 0 ), float3( -1, 0, 0 ), float3( 0, 0, -1 ),
	float3( 0, -1, 0 ), float3( -1, 0, 0 ), float3( 0, 0, 1 ),
	float3( 0, 0, 1 ), float3( -1, 0, 0 ), float3( 0, 1, 0 ),
	float3( 0, 0, -1 ), float3( 1, 0, 0 ), float3( 0, 1, 0 )
};

static const float c_SmallestNonDenormal = 1.1754944e-38;	// idMath::FLT_SMALLEST_NON_DENORMAL
static const float c_Infinitum = 1e30;						// idMath::INFINITUM

// review J34-r1: a / b rounded to nearest even as the CPU's divss rounds it, for a normal or zero a and a normal b with a
// normal quotient ( every division here: components in [-1, 1], denominators of at least 1 / sqrt( 3 ), 1 / | v |^2 near 1,
// weights from 1e-4 to 1000 ); anything else falls back to the hardware's division. Restoring division of the 24-bit
// mantissas: 24 quotient bits, a round bit and the remainder as the sticky bit.
float DivRN( float a, float b )
{
	const uint ua = asuint( a );
	const uint ub = asuint( b );
	const uint sign = ( ua ^ ub ) & 0x80000000u;
	const int ea = int( ( ua >> 23 ) & 0xFFu );
	const int eb = int( ( ub >> 23 ) & 0xFFu );
	if( ( ua & 0x7FFFFFFFu ) == 0u )
	{
		return asfloat( sign );
	}
	if( ea == 0 || ea == 255 || eb == 0 || eb == 255 )
	{
		return a / b;
	}
	uint ma = ( ua & 0x7FFFFFu ) | 0x800000u;
	const uint mb = ( ub & 0x7FFFFFu ) | 0x800000u;
	int e = ea - eb + 127;
	if( ma < mb )
	{
		ma <<= 1;
		e -= 1;
	}
	uint q = 0u;
	uint rem = ma;
	[unroll]
	for( int i = 0; i < 25; i++ )
	{
		q <<= 1;
		if( rem >= mb )
		{
			rem -= mb;
			q |= 1u;
		}
		rem <<= 1;
	}
	uint m = q >> 1;
	if( ( q & 1u ) != 0u && ( rem != 0u || ( m & 1u ) != 0u ) )
	{
		m += 1u;
	}
	if( m == 0x1000000u )
	{
		m >>= 1;
		e += 1;
	}
	if( e <= 0 || e >= 255 )
	{
		return a / b;
	}
	return asfloat( sign | ( uint( e ) << 23 ) | ( m & 0x7FFFFFu ) );
}

// review J34-r1: sqrtf's correctly rounded root of a positive normal x ( digit by digit on the mantissa: 25 root bits, the
// last one the round bit, the remainder the sticky bit ); 0, denormals and the rest fall back to the hardware's sqrt
float SqrtRN( float x )
{
	const uint ux = asuint( x );
	const int ex = int( ( ux >> 23 ) & 0xFFu );
	if( ux == 0u )
	{
		return x;
	}
	if( ( ux & 0x80000000u ) != 0u || ex == 0 || ex == 255 )
	{
		return sqrt( x );
	}
	const uint m = ( ux & 0x7FFFFFu ) | 0x800000u;
	// the radicand m * 2^s, s 25 or 26 so that the exponent left over is even: the radicand in [2^48, 2^50), its root in [2^24, 2^25)
	const int s = ( ( ( ex - 175 ) & 1 ) == 0 ) ? 25 : 26;
	uint root = 0u;
	uint rem = 0u;
	[unroll]
	for( int i = 24; i >= 0; i-- )
	{
		const int pos = 2 * i - s;
		const uint pair = ( pos >= 0 ) ? ( ( m >> uint( pos ) ) & 3u ) : ( ( pos == -1 ) ? ( ( m << 1 ) & 3u ) : 0u );
		rem = ( rem << 2 ) | pair;
		const uint trial = ( root << 2 ) | 1u;
		if( rem >= trial )
		{
			rem -= trial;
			root = ( root << 1 ) | 1u;
		}
		else
		{
			root <<= 1;
		}
	}
	uint mm = root >> 1;
	int E = 151 + ( ex - 150 - s ) / 2;
	if( ( root & 1u ) != 0u && ( rem != 0u || ( mm & 1u ) != 0u ) )
	{
		mm += 1u;
	}
	if( mm == 0x1000000u )
	{
		mm >>= 1;
		E += 1;
	}
	if( E <= 0 || E >= 255 )
	{
		return sqrt( x );
	}
	return asfloat( ( uint( E ) << 23 ) | ( mm & 0x7FFFFFu ) );
}

// idVec3::operator*( const idVec3& ): x * a.x + y * a.y + z * a.z, left to right
float Dot3( float3 a, float3 b )
{
	precise float xx = a.x * b.x;
	precise float yy = a.y * b.y;
	precise float zz = a.z * b.z;
	precise float s = xx + yy;
	precise float r = s + zz;
	return r;
}

// idVec3::Normalize: sqrLength, idMath::InvSqrt ( sqrtf( 1.0f / x ) above the smallest normal ), three multiplies
float3 Normalize3( float3 v )
{
	precise float len2 = Dot3( v, v );
	precise float inv = c_Infinitum;
	if( len2 > c_SmallestNonDenormal )
	{
		precise float rcp = DivRN( 1.0, len2 );
		inv = SqrtRN( rcp );
	}
	precise float3 r = float3( v.x * inv, v.y * inv, v.z * inv );
	return r;
}

// idVec3::Cross: ( y * a.z - z * a.y, z * a.x - x * a.z, x * a.y - y * a.x )
float3 Cross3( float3 v, float3 a )
{
	precise float x0 = v.y * a.z;
	precise float x1 = v.z * a.y;
	precise float y0 = v.z * a.x;
	precise float y1 = v.x * a.z;
	precise float z0 = v.x * a.y;
	precise float z1 = v.y * a.x;
	precise float3 r = float3( x0 - x1, y0 - y1, z0 - z1 );
	return r;
}

// MapXYSToDirection
float3 TexelDirection( uint x, uint y, uint face, uint size )
{
	precise float fx = float( x ) + 0.5;
	precise float fy = float( y ) + 0.5;
	precise float fs = float( size );
	precise float u0 = DivRN( fx, fs );
	precise float v0 = DivRN( fy, fs );
	precise float u1 = u0 * 2.0;
	precise float v1 = v0 * 2.0;
	precise float u = u1 - 1.0;
	precise float v2 = v1 - 1.0;
	precise float v = v2 * -1.0;

	precise float3 dir = float3( 0, 0, 0 );
	if( face == 0 )
	{
		dir = float3( 1.0, v, -u );
	}
	else if( face == 1 )
	{
		dir = float3( -1.0, v, u );
	}
	else if( face == 2 )
	{
		dir = float3( u, 1.0, -v );
	}
	else if( face == 3 )
	{
		dir = float3( u, -1.0, v );
	}
	else if( face == 4 )
	{
		dir = float3( u, v, 1.0 );
	}
	else
	{
		dir = float3( -u, v, -1.0 );
	}
	return Normalize3( dir );
}

float3 LoadFace( int x, int y, int axis )
{
	return t_Faces.Load( int4( x, y, axis, 0 ) ).rgb;
}

// R_SampleCubeMapHDR16F_Bilinear: the face by today's chain of tests in today's order, the four texels clamped to the face
float3 SampleBilinear( float3 dir, int size )
{
	precise float ax = abs( dir.x );
	precise float ay = abs( dir.y );
	precise float az = abs( dir.z );
	precise float nx = -dir.x;
	precise float ny = -dir.y;

	int axis;
	if( dir.x >= ay && dir.x >= az )
	{
		axis = 0;
	}
	else if( nx >= ay && nx >= az )
	{
		axis = 1;
	}
	else if( dir.y >= ax && dir.y >= az )
	{
		axis = 2;
	}
	else if( ny >= ax && ny >= az )
	{
		axis = 3;
	}
	else if( dir.z >= ay && dir.z >= az )
	{
		axis = 4;
	}
	else
	{
		axis = 5;
	}

	precise float denom = Dot3( dir, c_CubeAxis[axis * 3 + 0] );
	precise float fx0 = DivRN( Dot3( dir, c_CubeAxis[axis * 3 + 1] ), denom );
	precise float fy0 = DivRN( Dot3( dir, c_CubeAxis[axis * 3 + 2] ), denom );
	precise float fx = -fx0;
	precise float fy = -fy0;

	// size * 0.5f * ( fx + 1.0f ) - 0.5f: ( ( size * 0.5 ) * ( fx + 1 ) ) - 0.5
	precise float halfSize = float( size ) * 0.5;
	precise float xa = fx + 1.0;
	precise float ya = fy + 1.0;
	precise float xb = halfSize * xa;
	precise float yb = halfSize * ya;
	precise float xf = xb - 0.5;
	precise float yf = yb - 0.5;

	int x0 = int( floor( xf ) );
	int y0 = int( floor( yf ) );
	precise float tx = xf - float( x0 );
	precise float ty = yf - float( y0 );
	int x1 = clamp( x0 + 1, 0, size - 1 );
	int y1 = clamp( y0 + 1, 0, size - 1 );
	x0 = clamp( x0, 0, size - 1 );
	y0 = clamp( y0, 0, size - 1 );

	const float3 c00 = LoadFace( x0, y0, axis );
	const float3 c10 = LoadFace( x1, y0, axis );
	const float3 c01 = LoadFace( x0, y1, axis );
	const float3 c11 = LoadFace( x1, y1, axis );

	// a = c00 + ( c10 - c00 ) * tx; b = c01 + ( c11 - c01 ) * tx; a + ( b - a ) * ty, a channel at a time
	precise float3 d0 = c10 - c00;
	precise float3 e0 = float3( d0.x * tx, d0.y * tx, d0.z * tx );
	precise float3 a = c00 + e0;
	precise float3 d1 = c11 - c01;
	precise float3 e1 = float3( d1.x * tx, d1.y * tx, d1.z * tx );
	precise float3 b = c01 + e1;
	precise float3 d2 = b - a;
	precise float3 e2 = float3( d2.x * ty, d2.y * ty, d2.z * ty );
	precise float3 r = a + e2;
	return r;
}

// F32toF16 ( idlib/geometry/DrawVert.h ): truncates; everything below 2^-14 is 0, everything above the largest half 0x7BFF
uint F32toF16Bits( float a )
{
	const uint f = asuint( a );
	const uint signbit = ( f & 0x80000000u ) >> 16;
	const int exponent = int( ( f & 0x7F800000u ) >> 23 ) - 112;
	const uint mantissa = f & 0x007FFFFFu;
	if( exponent <= 0 )
	{
		return 0u;
	}
	if( exponent > 30 )
	{
		return signbit | 0x7BFFu;
	}
	return signbit | ( uint( exponent ) << 10 ) | ( mantissa >> 13 );
}

[numthreads( 8, 8, 1 )]
void main( uint3 id : SV_DispatchThreadID )
{
	const int mipSize = g_Blur.level.y;
	if( int( id.x ) >= mipSize || int( id.y ) >= mipSize )
	{
		return;
	}
	const int captureSize = g_Blur.table.y;
	const uint face = id.z;

	const float3 N = TexelDirection( id.x, id.y, face, uint( mipSize ) );

	precise float3 outColor = float3( 0, 0, 0 );
	if( g_Blur.level.x == 0 )
	{
		outColor = SampleBilinear( N, captureSize );
	}
	else
	{
		const float3 V = N;
		precise float totalWeight = 0.0;

		// the frame of N, once a texel ( abs( N.z ) < 0.999f: the float overload )
		const float3 upVector = ( abs( N.z ) < 0.999 ) ? float3( 0, 0, 1 ) : float3( 1, 0, 0 );
		const float3 tangentX = Normalize3( Cross3( upVector, N ) );
		const float3 tangentY = Cross3( N, tangentX );

		const int samples = g_Blur.level.w;
		const int first = g_Blur.table.x;
		[loop]
		for( int s = 0; s < samples; s++ )
		{
			const float4 h = t_GgxH[first + s];

			// tangentX * h.x + tangentY * h.y + N * h.z, then Normalize
			precise float3 hx = float3( tangentX.x * h.x, tangentX.y * h.x, tangentX.z * h.x );
			precise float3 hy = float3( tangentY.x * h.y, tangentY.y * h.y, tangentY.z * h.y );
			precise float3 hz = float3( N.x * h.z, N.y * h.z, N.z * h.z );
			precise float3 hxy = hx + hy;
			precise float3 hsum = hxy + hz;
			const float3 H = Normalize3( hsum );

			// L = 2.0 * ( H * ( V * H ) ) - V: ( H.x * VdotH ) * 2, less V
			precise float VdotH = Dot3( V, H );
			precise float3 t = float3( H.x * VdotH, H.y * VdotH, H.z * VdotH );
			precise float3 t2 = float3( t.x * 2.0, t.y * 2.0, t.z * 2.0 );
			precise float3 L = t2 - V;

			precise float ndl = Dot3( N, L );
			precise float NdotL = ( ndl > 0.0 ) ? ndl : 0.0;	// Max( a, b ): a > b ? a : b
			if( NdotL > 0.0 )
			{
				const float3 smp = SampleBilinear( L, captureSize );
				precise float3 w = float3( smp.x * NdotL, smp.y * NdotL, smp.z * NdotL );
				outColor = outColor + w;
				totalWeight = totalWeight + NdotL;
			}
		}

		// outColor /= Max( totalWeight, 1e-4f ): one reciprocal, three multiplies
		precise float wmax = ( totalWeight > 1e-4 ) ? totalWeight : 1e-4;
		precise float inva = DivRN( 1.0, wmax );
		outColor = float3( outColor.x * inva, outColor.y * inva, outColor.z * inva );
	}

	const uint index = uint( g_Blur.level.z ) + ( face * uint( mipSize ) + id.y ) * uint( mipSize ) + id.x;
	const uint r = F32toF16Bits( outColor.x );
	const uint g = F32toF16Bits( outColor.y );
	const uint b = F32toF16Bits( outColor.z );
	u_Levels[index] = uint2( r | ( g << 16 ), b );
	if( g_Blur.table.z != 0 )
	{
		u_Sums[index] = float4( outColor, 0.0 );
	}
}
