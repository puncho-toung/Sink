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
//   PASS 4  _ssrDepth levels 1 .. 4 ( mips 0 .. 3 ) from _cszBuffer mip 0 via LDS
//   PASS 5  _ssrDepth levels 5 .. 7 ( mips 4 .. 6 ) from _ssrDepth mip 3 via LDS
//   PASS 6  _ssrColor levels 0 .. 3 from the frame via LDS
//   PASS 7  _ssrColor levels 4 .. 5 from _ssrColor mip 3 via LDS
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

#if PASS == 0 || PASS == 1 || PASS == 4 || PASS == 5
Texture2D<float> t_Source : register( t0 );
#if PASS <= 1
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Dest : register( u0 );
#elif PASS == 4
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Out0 : register( u0 );
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Out1 : register( u1 );
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Out2 : register( u2 );
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Out3 : register( u3 );
#else
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Out0 : register( u0 );
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Out1 : register( u1 );
VK_IMAGE_FORMAT( "r32f" ) RWTexture2D<float> u_Out2 : register( u2 );
#endif
#else
#if PASS == 8
#define FROXEL_FOG_SET 0
#include "froxel_fog.inc.hlsl"
#if defined( MSAA_SAMPLES )
Texture2DMS<float4> t_Source : register( t0 );	// a multisampled main view's colour, read in place of its copy
#else
Texture2D<float4> t_Source : register( t0 );
#endif
Texture2D<float> t_Depth0 : register( t1 );
Texture2D<float> t_SkyMask : register( t2 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out0 : register( u0 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out1 : register( u1 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out2 : register( u2 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out3 : register( u3 );
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_PprPrev : register( u4 );
#else
Texture2D<float4> t_Source : register( t0 );
#if PASS == 2 || PASS == 3
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Dest : register( u0 );
#elif PASS == 6
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out0 : register( u0 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out1 : register( u1 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out2 : register( u2 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out3 : register( u3 );
#else
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out0 : register( u0 );
VK_IMAGE_FORMAT( "r11g11b10f" ) RWTexture2D<float3> u_Out1 : register( u1 );
#endif
#endif
#endif
// *INDENT-ON*

#if PASS == 0 || PASS == 1 || PASS == 4 || PASS == 5
float SsrNearest( float a, float b )
{
	return DEPTH_CONVENTION_NEARER( a, b ) ? a : b;
}

float SsrDepthChild( int2 s )
{
#if PASS == 0 || PASS == 4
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

#if PASS == 4 || PASS == 5
groupshared float s_DepthA[8][8];
groupshared float s_DepthB[4][4];
#elif PASS == 6 || PASS == 7 || PASS == 8
#if PASS == 8
groupshared float4 s_Px[16][16];
#endif
groupshared float3 s_ColorA[8][8];
groupshared float3 s_ColorB[4][4];

int2 SsrColorLevelDim( int vw, int vh, int level )
{
	const uint shift = uint( level + 1 );
	const int step = int( 1u << shift );
	return int2( max( 1, ( vw + step - 1 ) >> shift ), max( 1, ( vh + step - 1 ) >> shift ) );
}

#define SSR_WRITE_COLOR( tex, p, sz, val ) \
	tex[(p)] = (val); \
	if( (p).x + 1 == (sz).x ) { tex[int2( (p).x + 1, (p).y )] = (val); } \
	if( (p).y + 1 == (sz).y ) { tex[int2( (p).x, (p).y + 1 )] = (val); } \
	if( (p).x + 1 == (sz).x && (p).y + 1 == (sz).y ) { tex[int2( (p).x + 1, (p).y + 1 )] = (val); }
#endif

#if PASS == 8
[numthreads( 16, 16, 1 )]
#else
[numthreads( 8, 8, 1 )]
#endif
void main( uint3 dispatchId : SV_DispatchThreadID
#if PASS >= 4
	, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID
#endif
	)
{
#if PASS != 8
	const int2 dst = int2( dispatchId.xy );
#endif
#if PASS == 0 || PASS == 1
	if( dst.x >= g_Reduce.dstSize.x || dst.y >= g_Reduce.dstSize.y )
	{
		return;
	}
	const int2 s = dst * 2;
#elif PASS == 2 || PASS == 3
	// the colour levels have one border column and row past their size, a copy of the last texel inside ( so a filtered tap
	// at the view's edge reads the edge ); the image is made big enough for it
	if( dst.x > g_Reduce.dstSize.x || dst.y > g_Reduce.dstSize.y )
	{
		return;
	}
	const int2 s = min( dst, g_Reduce.dstSize.xy - 1 ) * 2;
#endif

#if PASS == 0 || PASS == 1
	const float a = SsrDepthChild( s );
	const float b = SsrDepthChild( s + int2( 1, 0 ) );
	const float c = SsrDepthChild( s + int2( 0, 1 ) );
	const float d = SsrDepthChild( s + int2( 1, 1 ) );
	u_Dest[dst] = SsrNearest( SsrNearest( a, b ), SsrNearest( c, d ) );
#elif PASS == 4
	const uint2 tid = groupThreadId.xy;
	const int2 gid = int2( groupId.xy );
	const int2 s = dst * 2;
	const float a = SsrDepthChild( s );
	const float b = SsrDepthChild( s + int2( 1, 0 ) );
	const float c = SsrDepthChild( s + int2( 0, 1 ) );
	const float d = SsrDepthChild( s + int2( 1, 1 ) );
	const float val0 = SsrNearest( SsrNearest( a, b ), SsrNearest( c, d ) );
	u_Out0[dst] = val0;
	s_DepthA[tid.y][tid.x] = val0;
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 4u && tid.y < 4u )
	{
		const float val1 = SsrNearest(
			SsrNearest( s_DepthA[tid.y * 2u + 0u][tid.x * 2u + 0u], s_DepthA[tid.y * 2u + 0u][tid.x * 2u + 1u] ),
			SsrNearest( s_DepthA[tid.y * 2u + 1u][tid.x * 2u + 0u], s_DepthA[tid.y * 2u + 1u][tid.x * 2u + 1u] ) );
		u_Out1[gid * 4 + int2( tid )] = val1;
		s_DepthB[tid.y][tid.x] = val1;
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 2u && tid.y < 2u )
	{
		const float val2 = SsrNearest(
			SsrNearest( s_DepthB[tid.y * 2u + 0u][tid.x * 2u + 0u], s_DepthB[tid.y * 2u + 0u][tid.x * 2u + 1u] ),
			SsrNearest( s_DepthB[tid.y * 2u + 1u][tid.x * 2u + 0u], s_DepthB[tid.y * 2u + 1u][tid.x * 2u + 1u] ) );
		u_Out2[gid * 2 + int2( tid )] = val2;
		s_DepthA[tid.y][tid.x] = val2;
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x == 0u && tid.y == 0u )
	{
		const float val3 = SsrNearest(
			SsrNearest( s_DepthA[0][0], s_DepthA[0][1] ),
			SsrNearest( s_DepthA[1][0], s_DepthA[1][1] ) );
		u_Out3[gid] = val3;
	}
#elif PASS == 5
	const uint2 tid = groupThreadId.xy;
	const int2 gid = int2( groupId.xy );
	s_DepthA[tid.y][tid.x] = t_Source.Load( int3( dst, 0 ) );
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 4u && tid.y < 4u )
	{
		const float val4 = SsrNearest(
			SsrNearest( s_DepthA[tid.y * 2u + 0u][tid.x * 2u + 0u], s_DepthA[tid.y * 2u + 0u][tid.x * 2u + 1u] ),
			SsrNearest( s_DepthA[tid.y * 2u + 1u][tid.x * 2u + 0u], s_DepthA[tid.y * 2u + 1u][tid.x * 2u + 1u] ) );
		u_Out0[gid * 4 + int2( tid )] = val4;
		s_DepthB[tid.y][tid.x] = val4;
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 2u && tid.y < 2u )
	{
		const float val5 = SsrNearest(
			SsrNearest( s_DepthB[tid.y * 2u + 0u][tid.x * 2u + 0u], s_DepthB[tid.y * 2u + 0u][tid.x * 2u + 1u] ),
			SsrNearest( s_DepthB[tid.y * 2u + 1u][tid.x * 2u + 0u], s_DepthB[tid.y * 2u + 1u][tid.x * 2u + 1u] ) );
		u_Out1[gid * 2 + int2( tid )] = val5;
		s_DepthA[tid.y][tid.x] = val5;
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x == 0u && tid.y == 0u )
	{
		const float val6 = SsrNearest(
			SsrNearest( s_DepthA[0][0], s_DepthA[0][1] ),
			SsrNearest( s_DepthA[1][0], s_DepthA[1][1] ) );
		u_Out2[gid] = val6;
	}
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
#elif PASS == 3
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
#elif PASS == 6
	const uint2 tid = groupThreadId.xy;
	const int2 gid = int2( groupId.xy );
	const int vw = g_Reduce.srcSize.z;
	const int vh = g_Reduce.srcSize.w;
	const int2 sz0 = SsrColorLevelDim( vw, vh, 0 );
	const int2 sz1 = SsrColorLevelDim( vw, vh, 1 );
	const int2 sz2 = SsrColorLevelDim( vw, vh, 2 );
	const int2 sz3 = SsrColorLevelDim( vw, vh, 3 );

	if( dst.x < sz0.x && dst.y < sz0.y )
	{
		const int2 s = dst * 2;
		float3 sum = float3( 0.0, 0.0, 0.0 );
		float count = 0.0;
		[unroll]
		for( int j = 0; j < 2; j++ )
		{
			[unroll]
			for( int i = 0; i < 2; i++ )
			{
				const int2 p = s + int2( i, j );
				if( p.x < vw && p.y < vh )
				{
					const int2 srcPx = g_Reduce.origin.xy + p;
					float3 v = t_Source.Load( int3( srcPx, 0 ) ).rgb;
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
		const float3 val0 = SsrRoundR11G11B10( sum / max( count, 1.0 ) );
		s_ColorA[tid.y][tid.x] = val0;
		SSR_WRITE_COLOR( u_Out0, dst, sz0, val0 );
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 4u && tid.y < 4u )
	{
		const int2 dst1 = gid * 4 + int2( tid );
		if( dst1.x < sz1.x && dst1.y < sz1.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 p = dst1 * 2 + int2( i, j );
					if( p.x < sz0.x && p.y < sz0.y )
					{
						const float w = float( SsrSpan( p.x, 0, vw ) * SsrSpan( p.y, 0, vh ) );
						sum += s_ColorA[tid.y * 2u + uint( j )][tid.x * 2u + uint( i )] * w;
						weight += w;
					}
				}
			}
			const float3 val1 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			s_ColorB[tid.y][tid.x] = val1;
			SSR_WRITE_COLOR( u_Out1, dst1, sz1, val1 );
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 2u && tid.y < 2u )
	{
		const int2 dst2 = gid * 2 + int2( tid );
		if( dst2.x < sz2.x && dst2.y < sz2.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 p = dst2 * 2 + int2( i, j );
					if( p.x < sz1.x && p.y < sz1.y )
					{
						const float w = float( SsrSpan( p.x, 1, vw ) * SsrSpan( p.y, 1, vh ) );
						sum += s_ColorB[tid.y * 2u + uint( j )][tid.x * 2u + uint( i )] * w;
						weight += w;
					}
				}
			}
			const float3 val2 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			s_ColorA[tid.y][tid.x] = val2;
			SSR_WRITE_COLOR( u_Out2, dst2, sz2, val2 );
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x == 0u && tid.y == 0u )
	{
		if( gid.x < sz3.x && gid.y < sz3.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 p = gid * 2 + int2( i, j );
					if( p.x < sz2.x && p.y < sz2.y )
					{
						const float w = float( SsrSpan( p.x, 2, vw ) * SsrSpan( p.y, 2, vh ) );
						sum += s_ColorA[j][i] * w;
						weight += w;
					}
				}
			}
			const float3 val3 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			SSR_WRITE_COLOR( u_Out3, gid, sz3, val3 );
		}
	}
#elif PASS == 8
	const uint2 tid = groupThreadId.xy;
	const int2 gid = int2( groupId.xy );
	const int2 p = int2( dispatchId.xy );
	const int vw = g_Reduce.srcSize.z;
	const int vh = g_Reduce.srcSize.w;
	const int2 sz0 = SsrColorLevelDim( vw, vh, 0 );
	const int2 sz1 = SsrColorLevelDim( vw, vh, 1 );
	const int2 sz2 = SsrColorLevelDim( vw, vh, 2 );
	const int2 sz3 = SsrColorLevelDim( vw, vh, 3 );
	const bool writePpr = ( g_Reduce.origin.z & 1 ) != 0;
	const bool unfog = ( g_Reduce.origin.z & 2 ) != 0 && froxelFogParms.fogParms.x > 0.0 && froxelFogParms.fogParms.y == 0.0;

	if( p.x < vw && p.y < vh )
	{
		const int2 srcPx = g_Reduce.origin.xy + p;
#if defined( MSAA_SAMPLES )
		// the plain mean of the samples as msaa_copy.ps.hlsl ( COPY_MEAN ) writes it, rounded to the half floats of the copy
		float4 msSum = float4( 0.0, 0.0, 0.0, 0.0 );
		[unroll]
		for( int s = 0; s < MSAA_SAMPLES; s++ )
		{
			msSum += t_Source.Load( srcPx, s );
		}
		float3 v = f16tof32( f32tof16( msSum.rgb * ( 1.0 / MSAA_SAMPLES ) ) );
#else
		float3 v = t_Source.Load( int3( srcPx, 0 ) ).rgb;
#endif
		if( g_Reduce.testScrub > 0.0 && p.y == 0 && ( p.x == 0 || p.x == 2 || p.x == 4 ) )
		{
			const float t = ( p.x == 0 ) ? asfloat( 0x7FC00000u ) : ( ( p.x == 2 ) ? asfloat( 0x7F800000u ) : -1.0 );
			v = float3( t, t, t );
		}
		float3 clean = float3( SsrScrub( v.r ), SsrScrub( v.g ), SsrScrub( v.b ) );
		const float rawZ = ( writePpr || unfog ) ? t_Depth0.Load( int3( srcPx, 0 ) ) : 0.0;
		if( unfog )
		{
			float viewDepth = FroxelFogViewDepth( rawZ );
			if( t_SkyMask.Load( int3( srcPx, 0 ) ) > 0.5 )
			{
				viewDepth = 1e30;
			}
			const float4 fog = FroxelFogSamplePixel( float2( srcPx ) + 0.5, viewDepth );
			clean = min( max( clean - fog.rgb, float3( 0.0, 0.0, 0.0 ) ) / max( fog.a, 0.02 ), g_Reduce.ceiling );
		}
		if( writePpr )
		{
#if ID_REVERSED_Z
			const float prevZ = ( rawZ > 0.75 ) ? 0.0 : rawZ;
#else
			const float prevZ = ( rawZ < 0.25 ) ? 0.0 : rawZ;
#endif
			u_PprPrev[p] = float4( clean, prevZ );
		}
		s_Px[tid.y][tid.x] = float4( clean, 1.0 );
	}
	else
	{
		s_Px[tid.y][tid.x] = float4( 0.0, 0.0, 0.0, 0.0 );
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 8u && tid.y < 8u )
	{
		const int2 dst0 = gid * 8 + int2( tid );
		if( dst0.x < sz0.x && dst0.y < sz0.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float count = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const float4 px = s_Px[tid.y * 2u + uint( j )][tid.x * 2u + uint( i )];
					sum += px.rgb;
					count += px.a;
				}
			}
			const float3 val0 = SsrRoundR11G11B10( sum / max( count, 1.0 ) );
			s_ColorA[tid.y][tid.x] = val0;
			SSR_WRITE_COLOR( u_Out0, dst0, sz0, val0 );
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 4u && tid.y < 4u )
	{
		const int2 dst1 = gid * 4 + int2( tid );
		if( dst1.x < sz1.x && dst1.y < sz1.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 pc = dst1 * 2 + int2( i, j );
					if( pc.x < sz0.x && pc.y < sz0.y )
					{
						const float w = float( SsrSpan( pc.x, 0, vw ) * SsrSpan( pc.y, 0, vh ) );
						sum += s_ColorA[tid.y * 2u + uint( j )][tid.x * 2u + uint( i )] * w;
						weight += w;
					}
				}
			}
			const float3 val1 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			s_ColorB[tid.y][tid.x] = val1;
			SSR_WRITE_COLOR( u_Out1, dst1, sz1, val1 );
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 2u && tid.y < 2u )
	{
		const int2 dst2 = gid * 2 + int2( tid );
		if( dst2.x < sz2.x && dst2.y < sz2.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 pc = dst2 * 2 + int2( i, j );
					if( pc.x < sz1.x && pc.y < sz1.y )
					{
						const float w = float( SsrSpan( pc.x, 1, vw ) * SsrSpan( pc.y, 1, vh ) );
						sum += s_ColorB[tid.y * 2u + uint( j )][tid.x * 2u + uint( i )] * w;
						weight += w;
					}
				}
			}
			const float3 val2 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			s_ColorA[tid.y][tid.x] = val2;
			SSR_WRITE_COLOR( u_Out2, dst2, sz2, val2 );
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x == 0u && tid.y == 0u )
	{
		if( gid.x < sz3.x && gid.y < sz3.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 pc = gid * 2 + int2( i, j );
					if( pc.x < sz2.x && pc.y < sz2.y )
					{
						const float w = float( SsrSpan( pc.x, 2, vw ) * SsrSpan( pc.y, 2, vh ) );
						sum += s_ColorA[j][i] * w;
						weight += w;
					}
				}
			}
			const float3 val3 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			SSR_WRITE_COLOR( u_Out3, gid, sz3, val3 );
		}
	}
#else
	const uint2 tid = groupThreadId.xy;
	const int2 gid = int2( groupId.xy );
	const int vw = g_Reduce.srcSize.z;
	const int vh = g_Reduce.srcSize.w;
	const int2 sz3 = SsrColorLevelDim( vw, vh, 3 );
	const int2 sz4 = SsrColorLevelDim( vw, vh, 4 );
	const int2 sz5 = SsrColorLevelDim( vw, vh, 5 );

	if( dst.x < sz4.x && dst.y < sz4.y )
	{
		float3 sum = float3( 0.0, 0.0, 0.0 );
		float weight = 0.0;
		[unroll]
		for( int j = 0; j < 2; j++ )
		{
			[unroll]
			for( int i = 0; i < 2; i++ )
			{
				const int2 p = dst * 2 + int2( i, j );
				if( p.x < sz3.x && p.y < sz3.y )
				{
					const float w = float( SsrSpan( p.x, 3, vw ) * SsrSpan( p.y, 3, vh ) );
					sum += t_Source.Load( int3( p, 0 ) ).rgb * w;
					weight += w;
				}
			}
		}
		const float3 val4 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
		s_ColorA[tid.y][tid.x] = val4;
		SSR_WRITE_COLOR( u_Out0, dst, sz4, val4 );
	}
	GroupMemoryBarrierWithGroupSync();

	if( tid.x < 4u && tid.y < 4u )
	{
		const int2 dst5 = gid * 4 + int2( tid );
		if( dst5.x < sz5.x && dst5.y < sz5.y )
		{
			float3 sum = float3( 0.0, 0.0, 0.0 );
			float weight = 0.0;
			[unroll]
			for( int j = 0; j < 2; j++ )
			{
				[unroll]
				for( int i = 0; i < 2; i++ )
				{
					const int2 p = dst5 * 2 + int2( i, j );
					if( p.x < sz4.x && p.y < sz4.y )
					{
						const float w = float( SsrSpan( p.x, 4, vw ) * SsrSpan( p.y, 4, vh ) );
						sum += s_ColorA[tid.y * 2u + uint( j )][tid.x * 2u + uint( i )] * w;
						weight += w;
					}
				}
			}
			const float3 val5 = SsrRoundR11G11B10( sum / max( weight, 1.0 ) );
			SSR_WRITE_COLOR( u_Out1, dst5, sz5, val5 );
		}
	}
#endif
}
