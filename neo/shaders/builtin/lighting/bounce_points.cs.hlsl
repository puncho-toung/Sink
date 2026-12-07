// bounce_points.cs.hlsl - TRACK J ( WP-J30, WP-J31 ): bounce light from moving lights ( renderer/RenderWorld_bounce.cpp, the
// light sets' back end in RenderWorld_lightsets.cpp ). Writes whole tiles of an area's live light-grid atlas: each texel is the
// baked atlas, plus each light set at this frame's weight ( WP-J29's mix, the same arithmetic as lightsets_mix.cs.hlsl ), plus
// the light this frame's bounce points of the area send toward the probe in the texel's direction. A tile no point reaches is
// so given back its mixed value ( the restore ). No history: nothing is read from the live atlas.
//
// A point: its place p, its normal m ( on the light's side ), P ( rgb: the radiance of the lit patch it stands for times the
// patch's area, in the grid's units ) and A ( the patch's area ). Toward a probe at x, texel direction n, v = ( p - x ) / r:
//   added = P * max( 0, -m.v ) * max( 0, n.v ) * w( r ) / ( pi * max( r, floor )^2 + A ),  w( r ) = 1 - smoothstep( 0.75, 1, r / R )
// a Lambertian patch seen from the probe ( the grid holds ( 1 / pi ) x the cosine-weighted integral of radiance ); + A the exact
// on-axis form of a disk of area A, never above the patch's own radiance; w takes the light to 0 at the reach R
#include "vulkan.hlsli"

struct BounceConstants
{
	uint	firstTile;		// this dispatch's first tile in t_Tiles ( three uint4 a tile )
	uint	firstPoint;		// the area's first point in t_Points ( three float4 a point )
	uint	numPoints;		// the area's points; more than 64: every point is tested, the masks not read
	float	reach;
	float	minDistance;
	float	pad0;
	float	pad1;
	float	pad2;
};

// *INDENT-OFF*
VK_PUSH_CONSTANT ConstantBuffer<BounceConstants> g_Bounce : register( b0 );
Texture2D<float4>			t_Base		: register( t0 );	// the baked atlas ( BC6H )
StructuredBuffer<uint4>		t_Tiles		: register( t1 );	// a tile: ( texel x, y, first set term, set terms ), ( asuint probe x, y, z, 0 ), ( point mask low, high, 0, 0 )
StructuredBuffer<float4>	t_Terms		: register( t2 );	// the area's set terms ( WP-J29's: 7 a term )
StructuredBuffer<float4>	t_Weights	: register( t3 );	// the area's sets' weights now
StructuredBuffer<float4>	t_Dirs		: register( t4 );	// a tile texel ( y * 16 + x ): its direction
StructuredBuffer<float4>	t_Points	: register( t5 );	// a point: ( p, A ), ( m, 0 ), ( P, 0 )
#if BOUNCE_PACKED
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3>	u_Live	: register( u0 );
#define LIVE_TEXEL( c ) ( c )
#define LIVE_MAX float3( 65024.0, 65024.0, 64512.0 )
#else
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4>	u_Live	: register( u0 );
#define LIVE_TEXEL( c ) float4( c, 1.0 )
#define LIVE_MAX float3( 65504.0, 65504.0, 65504.0 )
#endif
// *INDENT-ON*

#define BOUNCE_TILE 16
#define BOUNCE_MASK_POINTS 64
#define BOUNCE_PI 3.14159265358979
#define BOUNCE_WINDOW_START 0.75		// the part of the reach at full light; the rest fades to 0

// lightsets_mix.cs.hlsl's guards, the same arithmetic ( the review of WP-J30: Neon 7, Carbon 7 ): a texel held to the live format's
// largest finite value and an ordered compare first, so a NaN or a negative becomes 0 ( SPIR-V FMin and FMax of a NaN are undefined );
// a set's term never below 0, a NaN term 0
float3 LiveClamp( float3 c )
{
	return float3( ( c.x > 0.0 ) ? min( c.x, LIVE_MAX.x ) : 0.0,
				   ( c.y > 0.0 ) ? min( c.y, LIVE_MAX.y ) : 0.0,
				   ( c.z > 0.0 ) ? min( c.z, LIVE_MAX.z ) : 0.0 );
}

float3 PositivePart( float3 e )
{
	return float3( ( e.x > 0.0 ) ? e.x : 0.0, ( e.y > 0.0 ) ? e.y : 0.0, ( e.z > 0.0 ) ? e.z : 0.0 );
}

float3 BouncePoint( uint index, float3 probe, float3 n )
{
	const uint at = ( g_Bounce.firstPoint + index ) * 3;
	const float4 pa = t_Points[at];
	const float3 m = t_Points[at + 1].xyz;
	const float3 power = t_Points[at + 2].xyz;
	const float3 d = pa.xyz - probe;
	const float r = sqrt( dot( d, d ) );
	if( r >= g_Bounce.reach )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	const float3 v = d / max( r, 1e-3 );
	const float cosSend = max( 0.0, -dot( m, v ) );
	const float cosRecv = max( 0.0, dot( n, v ) );
	// the window: full light to three quarters of the reach, then a smooth fade to 0 at the reach ( the director's choice, 2026-12-04:
	// the old saturate( 1 - q^4 )^2 left the last lattice plane inside the reach lit and the next one dark, a straight line across a floor )
	const float w = 1.0 - smoothstep( BOUNCE_WINDOW_START, 1.0, r / g_Bounce.reach );
	const float rr = max( r, g_Bounce.minDistance );
	return power * ( cosSend * cosRecv * w / ( BOUNCE_PI * rr * rr + pa.w ) );
}

[numthreads( BOUNCE_TILE, BOUNCE_TILE, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID )
{
	const uint ti = ( g_Bounce.firstTile + groupId.x ) * 3;
	const uint4 tile = t_Tiles[ti];
	const float3 probe = asfloat( t_Tiles[ti + 1].xyz );
	const uint2 mask = t_Tiles[ti + 2].xy;
	const uint2 texel = tile.xy + threadId.xy;
	const float3 n = t_Dirs[threadId.y * BOUNCE_TILE + threadId.x].xyz;

	// ---- WP-J29's mix, as lightsets_mix.cs.hlsl writes it ----
	float bas[9];
	bas[0] = 1.0;
	bas[1] = n.x;
	bas[2] = n.y;
	bas[3] = n.z;
	bas[4] = n.x * n.y;
	bas[5] = n.y * n.z;
	bas[6] = n.x * n.z;
	bas[7] = n.x * n.x - n.y * n.y;
	bas[8] = 3.0 * n.z * n.z - 1.0;
	float3 c = t_Base.Load( int3( texel, 0 ) ).rgb;
	for( uint i = 0; i < tile.w; i++ )
	{
		const uint t = ( tile.z + i ) * 7;
		float k[28];
		[unroll] for( uint qd = 0; qd < 7; qd++ )
		{
			const float4 v = t_Terms[t + qd];
			k[qd * 4 + 0] = v.x;
			k[qd * 4 + 1] = v.y;
			k[qd * 4 + 2] = v.z;
			k[qd * 4 + 3] = v.w;
		}
		float3 e = float3( 0.0, 0.0, 0.0 );
		[unroll] for( uint j = 0; j < 9; j++ )
		{
			e += float3( k[j], k[9 + j], k[18 + j] ) * bas[j];
		}
		c += t_Weights[asuint( k[27] )].rgb * PositivePart( e );
	}

	// ---- the points that reach this probe ( the tile's mask: the same for the whole group ) ----
	if( g_Bounce.numPoints > BOUNCE_MASK_POINTS )
	{
		for( uint p = 0; p < g_Bounce.numPoints; p++ )
		{
			c += BouncePoint( p, probe, n );
		}
	}
	else
	{
		uint bits = mask.x;
		while( bits != 0 )
		{
			const uint p = firstbitlow( bits );
			bits &= bits - 1;
			c += BouncePoint( p, probe, n );
		}
		bits = mask.y;
		while( bits != 0 )
		{
			const uint p = firstbitlow( bits );
			bits &= bits - 1;
			c += BouncePoint( 32 + p, probe, n );
		}
	}
	// held to the largest value the live format keeps finite, NaN and below 0 to 0 ( as the mix )
	u_Live[texel] = LIVE_TEXEL( LiveClamp( c ) );
}
