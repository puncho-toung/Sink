// froxel_media_stir.cs.hlsl - WP-M2 / B2: batched per-tile 64x64 RG16F departure-offset simulation step ( 4 u/texel, 256 u/tile )
// Steps all active tiles in one (8, 8, activeTiles) dispatch from Texture2DArray SRV -> RWTexture2DArray scratch UAV (D3D12 TypedUAVLoad-free & Vulkan portable)
// and computes per-tile peak(|dx|, |dy|) in u_TilePeaks[slice] for stall-free auto-sleep (< 0.05 u).

#include "vulkan.hlsli"

static const uint STIR_EVENT_WAKE	= 0u;
static const uint STIR_EVENT_BLAST	= 1u;
static const uint STIR_EVENT_CARVE	= 2u;
static const uint STIR_EVENT_PUSH	= 3u;
static const uint STIR_EVENT_ADD	= 4u;
static const uint STIR_EVENT_STIR	= 5u;

struct stirStepConstants_t
{
	float4	simParams;				// x = dt (seconds), y = decayRate, z = diffusion, w = numEvents
	float4	tileOriginParams[32];	// [activeIdx]: xy = tile world-space min corner, z = slice index, w = 1 if needs clear before step
};

struct mediaStirEventGpu_t
{
	float4	originRadius;		// xyz = world origin, w = radius
	float4	velStrength;		// xyz = velocity / axis, w = signed strength
	uint4	typeFlags;			// x = fieldEventType_t, yzw = 0
};

// *INDENT-OFF*
cbuffer c_StirStep : register( b0 )
{
	stirStepConstants_t stepConstants;
};
Texture2DArray<float2> t_StirPrev : register( t0 );
StructuredBuffer<mediaStirEventGpu_t> t_StirEvents : register( t1 );
VK_IMAGE_FORMAT( "rg16f" ) RWTexture2DArray<float2> u_StirOut : register( u0 );
RWStructuredBuffer<uint> u_TilePeaks : register( u1 );
// *INDENT-ON*

groupshared uint gs_MaxPeakBits[64];

[numthreads( 8, 8, 1 )]
void main( uint3 id : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex )
{
	if( id.z >= 32u )
	{
		return;
	}
	const float4 tileParams = stepConstants.tileOriginParams[ id.z ];
	const int slice = int( tileParams.z + 0.5 );
	const float dt = max( stepConstants.simParams.x, 0.0 );
	const float decayRate = max( stepConstants.simParams.y, 0.0 );
	const float diffusion = max( stepConstants.simParams.z, 0.0 );
	const uint numEvents = uint( max( stepConstants.simParams.w, 0.0 ) + 0.5 );

	float2 val = float2( 0.0, 0.0 );
	if( tileParams.w < 0.5 )
	{
		const int2 p = int2( id.xy );
		const float2 c = t_StirPrev.Load( int4( p, slice, 0 ) );
		const float2 l = ( p.x > 0 ) ? t_StirPrev.Load( int4( p.x - 1, p.y, slice, 0 ) ) : float2( 0.0, 0.0 );
		const float2 r = ( p.x < 63 ) ? t_StirPrev.Load( int4( p.x + 1, p.y, slice, 0 ) ) : float2( 0.0, 0.0 );
		const float2 d = ( p.y > 0 ) ? t_StirPrev.Load( int4( p.x, p.y - 1, slice, 0 ) ) : float2( 0.0, 0.0 );
		const float2 u = ( p.y < 63 ) ? t_StirPrev.Load( int4( p.x, p.y + 1, slice, 0 ) ) : float2( 0.0, 0.0 );
		const float2 lap = 0.25 * ( l + r + d + u ) - c;
		val = ( c + lap * saturate( dt * diffusion ) ) * exp( -decayRate * dt );
	}

	// Texel centre in world-space XY (256 u / 64 = 4.0 u/texel)
	const float2 worldXY = tileParams.xy + ( float2( id.xy ) + 0.5 ) * 4.0;
	[loop]
	for( uint i = 0; i < numEvents; i++ )
	{
		const mediaStirEventGpu_t ev = t_StirEvents[ i ];
		const float R = max( ev.originRadius.w, 1.0 );
		const float2 rel = worldXY - ev.originRadius.xy;
		const float dist = length( rel );
		if( dist >= R )
		{
			continue;
		}
		// Ascending smoothstep bounds (0 < 1) for clean SPIR-V + DXIL lowering
		const float t = saturate( dist / R );
		const float w = 1.0 - smoothstep( 0.0, 1.0, t );
		const float str = ev.velStrength.w;
		const uint kind = ev.typeFlags.x;
		if( kind == STIR_EVENT_BLAST || kind == STIR_EVENT_CARVE )
		{
			const float2 dir = rel / max( dist, 1.0 );
			val += dir * ( t * str * w );
		}
		else if( kind == STIR_EVENT_WAKE || kind == STIR_EVENT_PUSH )
		{
			float2 v = ev.velStrength.xy;
			const float vLen2 = dot( v, v );
			v = ( vLen2 > 1e-8 ) ? ( v * rsqrt( vLen2 ) ) : float2( 1.0, 0.0 );
			val += v * ( str * w );
		}
		else if( kind == STIR_EVENT_STIR )
		{
			const float2 tang = float2( -rel.y, rel.x ) / max( dist, 1.0 );
			val += tang * ( t * str * w );
		}
		else if( kind == STIR_EVENT_ADD )
		{
			const float2 dir = rel / max( dist, 1.0 );
			val -= dir * ( t * str * w );
		}
	}

	// Bound departure offset cleanly inside FP16 range
	const float mag2 = dot( val, val );
	if( mag2 > 64.0 * 64.0 )
	{
		val *= 64.0 * rsqrt( mag2 );
	}
	u_StirOut[ uint3( id.xy, uint( slice ) ) ] = val;

	const float peak = max( abs( val.x ), abs( val.y ) );
	gs_MaxPeakBits[ groupIndex ] = asuint( peak );
	GroupMemoryBarrierWithGroupSync();
	[unroll]
	for( uint s = 32u; s > 0u; s >>= 1u )
	{
		if( groupIndex < s )
		{
			gs_MaxPeakBits[ groupIndex ] = max( gs_MaxPeakBits[ groupIndex ], gs_MaxPeakBits[ groupIndex + s ] );
		}
		GroupMemoryBarrierWithGroupSync();
	}
	if( groupIndex == 0u )
	{
		InterlockedMax( u_TilePeaks[ uint( slice ) ], gs_MaxPeakBits[ 0 ] );
	}
}
