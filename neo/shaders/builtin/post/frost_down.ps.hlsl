// WP-J15 ( Wave 4C ): frosted glass 3-mip prefilter downsample ( FIRST=1 integer Load + scrub; FIRST=0 13-tap 5-box filter ).

#include "vulkan.hlsli"

struct FrostDownConstants
{
	float4 srcRect;		// xy = viewport origin in source pixels, zw = viewport size in source pixels
	float4 srcInvSize;	// xy = 1 / srcTexW, 1 / srcTexH; zw = minU, minV clamp in source UV
	float4 srcMaxUV;	// xy = maxU, maxV clamp in source UV; zw = dstW, dstH ( mip dimensions )
	float4 pad;
};

// *INDENT-OFF*
Texture2D t_Source : register( t0 );
SamplerState s_Linear : register( s0 );
VK_PUSH_CONSTANT ConstantBuffer<FrostDownConstants> g_Frost : register( b0 );
// *INDENT-ON*

// Bitwise NaN / +Inf / -Inf / negative scrub identical in safety to bloom_down.ps.hlsl,
// capped at R11G11B10_FLOAT maximum finite value ( 65024.0 ).
float FrostScrub( float v )
{
	return ( asuint( v ) <= 0x7F7FFFFFu ) ? min( v, 65024.0 ) : 0.0;
}

float3 FrostScrub3( float3 v )
{
	return float3( FrostScrub( v.r ), FrostScrub( v.g ), FrostScrub( v.b ) );
}

#if FIRST == 0
float3 FrostFetch( float2 texelCoord )
{
	const float2 uv = clamp( texelCoord * g_Frost.srcInvSize.xy, g_Frost.srcInvSize.zw, g_Frost.srcMaxUV.xy );
	return FrostScrub3( t_Source.SampleLevel( s_Linear, uv, 0.0 ).rgb );
}
#endif

void main(
	in float4 i_posClip : SV_Position,
	in float2 i_uv : UV,
	out float4 o_color : SV_Target0 )
{
	( void )i_uv;
#if FIRST == 1
	// 16 integer Loads over the 4x4 texel footprint centered between 2*dstPx and 2*dstPx+1:
	// symmetric separable tent weights [ 1, 3, 3, 1 ] / 8, scrubbed per loaded texel BEFORE filtering.
	const int2 srcMinPx = int2( g_Frost.srcRect.xy );
	const int2 srcMaxPx = int2( g_Frost.srcRect.xy + g_Frost.srcRect.zw ) - 1;
	const int2 srcBase = int2( floor( i_posClip.xy ) ) * 2;
	static const float wAxis[4] = { 0.125, 0.375, 0.375, 0.125 };

	float3 sum = float3( 0.0, 0.0, 0.0 );
	[unroll]
	for( int oy = -1; oy <= 2; oy++ )
	{
		const int py = clamp( srcBase.y + oy, srcMinPx.y, srcMaxPx.y );
		const float wy = wAxis[oy + 1];
		[unroll]
		for( int ox = -1; ox <= 2; ox++ )
		{
			const int px = clamp( srcBase.x + ox, srcMinPx.x, srcMaxPx.x );
			const float3 s = FrostScrub3( t_Source.Load( int3( px, py, 0 ) ).rgb );
			sum += s * ( wy * wAxis[ox + 1] );
		}
	}
	o_color = float4( sum, 1.0 );
#else
	// Mips 1..2: 13-tap 5-box filter ( [ 1 3 4 4 3 1 ] / 16 marginal ) centered at 2*dstPx + 1.0.
	const float2 c = floor( i_posClip.xy ) * 2.0 + 1.0;
	const float3 ctr = FrostFetch( c );
	const float3 i00 = FrostFetch( c + float2( -1.0, -1.0 ) );
	const float3 i10 = FrostFetch( c + float2(  1.0, -1.0 ) );
	const float3 i01 = FrostFetch( c + float2( -1.0,  1.0 ) );
	const float3 i11 = FrostFetch( c + float2(  1.0,  1.0 ) );
	const float3 xm2 = FrostFetch( c + float2( -2.0,  0.0 ) );
	const float3 xp2 = FrostFetch( c + float2(  2.0,  0.0 ) );
	const float3 ym2 = FrostFetch( c + float2(  0.0, -2.0 ) );
	const float3 yp2 = FrostFetch( c + float2(  0.0,  2.0 ) );
	const float3 xm2ym2 = FrostFetch( c + float2( -2.0, -2.0 ) );
	const float3 xp2ym2 = FrostFetch( c + float2(  2.0, -2.0 ) );
	const float3 xm2yp2 = FrostFetch( c + float2( -2.0,  2.0 ) );
	const float3 xp2yp2 = FrostFetch( c + float2(  2.0,  2.0 ) );

	const float3 rgb = 0.125 * ( ctr + i00 + i10 + i01 + i11 )
					 + 0.0625 * ( xm2 + xp2 + ym2 + yp2 )
					 + 0.03125 * ( xm2ym2 + xp2ym2 + xm2yp2 + xp2yp2 );
	o_color = float4( FrostScrub3( rgb ), 1.0 );
#endif
}
