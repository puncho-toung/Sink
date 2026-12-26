// WP-J15 ( Wave 4C ): frosted glass 3-mip prefilter downsample ( FIRST=1 integer Load + scrub; FIRST=0 13-tap 5-box filter ).

#include "vulkan.hlsli"

struct FrostDownConstants
{
	float4 srcRect;		// xy = scissor/clamp origin in source pixels, zw = scissor/clamp size in source pixels
	float4 srcInvSize;	// FIRST=0: xy = 1/srcTexW, 1/srcTexH, zw = minU, minV; FIRST=1: xy = fullVpOrigin, zw = invFullVpSize
	float4 srcMaxUV;	// FIRST=0: xy = maxU, maxV; FIRST=1: xy = obliqueTerms (P[2]/P[0], P[6]/P[5]); zw = dstW, dstH
	float4 pad;			// FIRST=1: x = depthValid (0/1), y = weaponDepthThresh (0.75 in reversed-Z), z = projZScale, w = projZOffset
};

// *INDENT-OFF*
Texture2D t_Source : register( t0 );
#if FIRST == 1
Texture2D<float> t_Depth : register( t1 );
#endif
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

#if FIRST == 1
float FrostLinearizeDepth( float deviceZ, int2 px, float2 fullVpOrigin, float2 invFullVpSize, float2 obliqueTerms, float projZScale, float projZOffset )
{
	const float2 vUV = ( float2( px ) + 0.5 - fullVpOrigin ) * invFullVpSize;
	const float2 ndcXY = float2( vUV.x * 2.0 - 1.0, 1.0 - vUV.y * 2.0 );
	const float denom = deviceZ - dot( ndcXY, obliqueTerms ) + projZOffset;
	if( projZScale > 0.0 )
	{
		return ( denom > 1e-7 ) ? ( projZScale / denom ) : 1e5;
	}
	return ( denom < -1e-7 ) ? ( projZScale / denom ) : 1e5;
}

bool FrostIsWeaponDepth( float deviceZ, float weaponThresh, float projZScale )
{
	return ( weaponThresh > 0.0 ) && ( ( projZScale > 0.0 ) ? ( deviceZ > weaponThresh ) : ( deviceZ < weaponThresh ) );
}
#endif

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
	// A-m2: reject weapon-depth pixels (devZ > weaponThresh in reversed-Z) and steep foreground depth jumps.
	const int2 srcMinPx = int2( g_Frost.srcRect.xy );
	const int2 srcMaxPx = int2( g_Frost.srcRect.xy + g_Frost.srcRect.zw ) - 1;
	const int2 srcBase = int2( floor( i_posClip.xy ) ) * 2;
	static const float wAxis[4] = { 0.125, 0.375, 0.375, 0.125 };

	const bool useDepth = ( g_Frost.pad.x > 0.5 );
	const float weaponThresh = g_Frost.pad.y;
	const float projZScale = g_Frost.pad.z;
	const float projZOffset = g_Frost.pad.w;
	const float2 fullVpOrigin = g_Frost.srcInvSize.xy;
	const float2 invFullVpSize = g_Frost.srcInvSize.zw;
	const float2 obliqueTerms = g_Frost.srcMaxUV.xy;

	float zCenter = 0.0;
	bool hasCenterBg = false;
	if( useDepth )
	{
		[unroll]
		for( int cy = 0; cy <= 1; cy++ )
		{
			const int py = clamp( srcBase.y + cy, srcMinPx.y, srcMaxPx.y );
			[unroll]
			for( int cx = 0; cx <= 1; cx++ )
			{
				const int px = clamp( srcBase.x + cx, srcMinPx.x, srcMaxPx.x );
				const float d = t_Depth.Load( int3( px, py, 0 ) ).r;
				if( !FrostIsWeaponDepth( d, weaponThresh, projZScale ) )
				{
					const float zLin = FrostLinearizeDepth( d, int2( px, py ), fullVpOrigin, invFullVpSize, obliqueTerms, projZScale, projZOffset );
					zCenter = hasCenterBg ? max( zCenter, zLin ) : zLin;
					hasCenterBg = true;
				}
			}
		}
	}

	float3 sum = float3( 0.0, 0.0, 0.0 );
	float3 fallbackSum = float3( 0.0, 0.0, 0.0 );
	float weightSum = 0.0;
	[unroll]
	for( int oy = -1; oy <= 2; oy++ )
	{
		const int py = clamp( srcBase.y + oy, srcMinPx.y, srcMaxPx.y );
		const float wy = wAxis[oy + 1];
		[unroll]
		for( int ox = -1; ox <= 2; ox++ )
		{
			const int px = clamp( srcBase.x + ox, srcMinPx.x, srcMaxPx.x );
			const float w = wy * wAxis[ox + 1];
			const float3 s = FrostScrub3( t_Source.Load( int3( px, py, 0 ) ).rgb );
			fallbackSum += s * w;
			if( useDepth )
			{
				const float devZ = t_Depth.Load( int3( px, py, 0 ) ).r;
				if( FrostIsWeaponDepth( devZ, weaponThresh, projZScale ) )
				{
					continue;
				}
				if( hasCenterBg )
				{
					const float zTap = FrostLinearizeDepth( devZ, int2( px, py ), fullVpOrigin, invFullVpSize, obliqueTerms, projZScale, projZOffset );
					if( zTap < zCenter * 0.70 && ( zCenter - zTap ) > 12.0 )
					{
						continue;
					}
				}
			}
			sum += s * w;
			weightSum += w;
		}
	}
	o_color = float4( ( weightSum > 1e-4 ) ? ( sum / weightSum ) : fallbackSum, 1.0 );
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
