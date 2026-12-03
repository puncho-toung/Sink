/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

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

// ssr_reduce.cs.hlsl - TRACK K ( WP-K4 ): what the reflections' trace reads ( SsrPass.h ), one level a dispatch.
// Every level counts the VIEW's pixels from its top-left ( r_screenFraction, the resolution scaling: the view is a rectangle
// of the render-size images at origin ), as the forward's light tiles do ( rpForwardView ).
//   PASS 0  _ssrDepth level 1 ( its mip 0 ) from _cszBuffer mip 0, the single-sampled depth at the render size
//   PASS 1  _ssrDepth level n + 1 from level n
//   PASS 2  _ssrColor level 0 ( half the render size, rounded up ) from the frame the tonemap or the shrink reads
//   PASS 3  _ssrColor level n + 1 from level n
// The depth pyramid is the skill screen-space-reflections' padded, pixel-addressed nearest pyramid ( references/01 ): level L
// is ceil( W / 2^L ) rounded up to a multiple of 2^( 7 - L ), so every level halves the one below exactly and the texel of
// pixel p at level L is p >> L; each texel is the NEAREST depth of its four children ( DEPTH_CONVENTION_NEARER: the larger
// under reversed-Z ), the padding and everything past the render size hold the far plane. Level 0 is _cszBuffer mip 0.
// The colour chain: each texel is the mean of the frame's pixels under it ( a texel at the right or bottom edge covers
// fewer; its children are weighted by the pixels each covers, so every level keeps the frame's pixel-weighted mean ). The
// first reduction scrubs NaN, infinities and negatives by the bloom's bit test and holds each channel to the ceiling.

#include "vulkan.hlsli"

// *INDENT-OFF*
struct SsrReduceConstants
{
	int4	srcSize;	// x, y the source level's size; z, w the render size ( the frame's pixels )
	int4	dstSize;	// x, y the level written; z the colour level written ( 0 .. 5 ); w unused
	int4	origin;		// x, y the view's top-left pixel in the render-size images ( PASS 0 and 2: their source )
	float	ceiling;	// the colour's ceiling ( PASS 2 )
	float	testScrub;	// r_ssrTestScrub ( a gate ): PASS 2 reads a NaN at pixel ( 0, 0 ), +Inf at ( 2, 0 ), -1 at ( 4, 0 )
	float	pad1;
	float	pad2;
};
VK_PUSH_CONSTANT ConstantBuffer<SsrReduceConstants> g_Reduce : register( b0 );

#if PASS <= 1
Texture2D<float> t_Source : register( t0 );
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Dest : register( u0 );
#else
Texture2D<float4> t_Source : register( t0 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Dest : register( u0 );
#endif
// *INDENT-ON*

#if PASS <= 1
float SsrNearest( float a, float b )
{
	return DEPTH_CONVENTION_NEARER( a, b ) ? a : b;
}

float SsrDepthChild( int2 s )
{
#if PASS == 0
	// the render-size depth; outside it the far plane, so the padding is never the nearest surface
	// review K-b ( Carbon 1 ): the view weapon's depth ( squeezed into the nearest quarter of the range, BloomPass's bound; the
	// world is never that near ) counts as the far plane, so a coarse cell over the weapon does not hold every ray to single
	// steps behind it; the trace's level 0 treats it so too ( ssr_trace.cs.hlsl, SsrLoadDepth0 )
	const float z = ( s.x < g_Reduce.srcSize.x && s.y < g_Reduce.srcSize.y ) ? t_Source.Load( int3( g_Reduce.origin.xy + s, 0 ) ) : DEPTH_CONVENTION_CLEAR;
#if ID_REVERSED_Z
	return ( z > 0.75 ) ? DEPTH_CONVENTION_CLEAR : z;
#else
	return ( z < 0.25 ) ? DEPTH_CONVENTION_CLEAR : z;
#endif
#else
	return t_Source.Load( int3( s, 0 ) );
#endif
}
#else
// the bloom's scrub ( bloom_down.ps.hlsl, BloomScrub ): a positive finite value and +0 take the min, +Inf becomes the
// ceiling, every NaN and every negative value ( the sign bit ) becomes 0; a bit test no compiler rewrites
float SsrScrub( float v )
{
	return ( asuint( v ) <= 0x7F800000u ) ? min( v, g_Reduce.ceiling ) : 0.0;
}

// R11G11B10's store truncates ( RADV ): every level would lose half a step of its 6 ( blue 5 ) mantissa bits, about 0.8 %
// ( blue 1.6 % ) a level, and the chain would darken and turn yellow toward its coarse levels. The value is rounded to the
// nearest representable one first, so the store keeps it exactly and the levels keep the frame's mean ( gate G6 )
float SsrRoundMantissa( float v, uint bits )
{
	const uint drop = 23u - bits;
	// to nearest, ties to even: the mean of four stored values often lands on a tie, and ties rounded up would raise every
	// level by about 0.15 %
	const uint u = asuint( v );
	return ( v > 0.0 ) ? asfloat( ( u + ( 1u << ( drop - 1u ) ) - 1u + ( ( u >> drop ) & 1u ) ) & ~( ( 1u << drop ) - 1u ) ) : 0.0;
}

float3 SsrRoundR11G11B10( float3 v )
{
	return float3( SsrRoundMantissa( v.r, 6u ), SsrRoundMantissa( v.g, 6u ), SsrRoundMantissa( v.b, 5u ) );
}

// the frame's pixels a texel of colour level L covers along one axis, of a render size of n
int SsrSpan( int texel, int level, int n )
{
	const int step = int( 1u << uint( level + 1 ) );
	return clamp( n - texel * step, 0, step );
}
#endif

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID )
{
	const int2 dst = int2( dispatchId.xy );
#if PASS <= 1
	if( dst.x >= g_Reduce.dstSize.x || dst.y >= g_Reduce.dstSize.y )
	{
		return;
	}
	const int2 s = dst * 2;
#else
	// the colour levels have one border column and row past their size, a copy of the last texel inside ( so a filtered tap
	// at the view's edge reads the edge ); the image is made big enough for it
	if( dst.x > g_Reduce.dstSize.x || dst.y > g_Reduce.dstSize.y )
	{
		return;
	}
	const int2 s = min( dst, g_Reduce.dstSize.xy - 1 ) * 2;
#endif

#if PASS <= 1
	const float a = SsrDepthChild( s );
	const float b = SsrDepthChild( s + int2( 1, 0 ) );
	const float c = SsrDepthChild( s + int2( 0, 1 ) );
	const float d = SsrDepthChild( s + int2( 1, 1 ) );
	u_Dest[dst] = SsrNearest( SsrNearest( a, b ), SsrNearest( c, d ) );
#elif PASS == 2
	// level 0: the mean of the frame's pixels under the texel, those inside the frame
	float3 sum = float3( 0.0, 0.0, 0.0 );
	float count = 0.0;
	[unroll]
	for( int j = 0; j < 2; j++ )
	{
		[unroll]
		for( int i = 0; i < 2; i++ )
		{
			const int2 p = s + int2( i, j );
			if( p.x < g_Reduce.srcSize.x && p.y < g_Reduce.srcSize.y )
			{
				float3 v = t_Source.Load( int3( g_Reduce.origin.xy + p, 0 ) ).rgb;
				if( g_Reduce.testScrub > 0.0 && p.y == 0 && ( p.x == 0 || p.x == 2 || p.x == 4 ) )
				{
					const float t = ( p.x == 0 ) ? asfloat( 0x7FC00000u ) : ( ( p.x == 2 ) ? asfloat( 0x7F800000u ) : -1.0 );
					v = float3( t, t, t );
				}
				sum += float3( SsrScrub( v.r ), SsrScrub( v.g ), SsrScrub( v.b ) );
				count += 1.0;
			}
		}
	}
	u_Dest[dst] = SsrRoundR11G11B10( sum / max( count, 1.0 ) );
#else
	// level L from level L - 1: the children weighted by the frame's pixels each covers
	const int level = g_Reduce.dstSize.z;
	float3 sum = float3( 0.0, 0.0, 0.0 );
	float weight = 0.0;
	[unroll]
	for( int j = 0; j < 2; j++ )
	{
		[unroll]
		for( int i = 0; i < 2; i++ )
		{
			const int2 p = s + int2( i, j );
			if( p.x < g_Reduce.srcSize.x && p.y < g_Reduce.srcSize.y )
			{
				const float w = float( SsrSpan( p.x, level - 1, g_Reduce.srcSize.z ) * SsrSpan( p.y, level - 1, g_Reduce.srcSize.w ) );
				sum += t_Source.Load( int3( p, 0 ) ).rgb * w;
				weight += w;
			}
		}
	}
	u_Dest[dst] = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
#endif
}
