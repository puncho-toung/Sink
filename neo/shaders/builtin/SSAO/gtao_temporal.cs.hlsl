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

// gtao_temporal.cs.hlsl - GTAO's temporal filter ( GtaoPass.h ): the term averaged over the frames. Arithmetic of this
// file, no library.
//   Where a pixel was. Its view position goes through last frame's matrix ( the camera's move and turn ): that gives where
//   on screen it was AND how far from the eye it was then, the two and a half dimensions of its motion.
//   Rejection. Each of the four history texels round that place is taken only if last frame's depth there agrees with the
//   distance the pixel must have had: what was hidden last frame, or belonged to another surface, has no history and
//   starts again from this frame.
//   Moving occlusion. A thing that moves on its own is not in the camera's matrix; its occlusion moves with it. The
//   history is held inside the range of this frame's term round the pixel ( widened by the slack ), so the darkening a
//   mover left behind is cut at once and does not trail it.
//   Sharp in motion. The history's length is cut as the pixel's screen motion grows: each reprojection reads between
//   texels and so blurs a little, and a long history would add those blurs into a smear.
//   The checkerboard. With this filter on, the search shades the other half of the pixels each frame; a pixel it skipped
//   this frame keeps its history ( held inside this frame's range ) and takes the fill's value only where it has none, so
//   after two frames every pixel holds searched values and the fill's pattern is gone.
// History, 16 bits a texel ( two 16-bit lanes cost 46 microseconds more a frame at 1080p ): the term / 1.5 in the upper
// 12, and in the lower 4 a level that stands for the frames it holds, on a scale that reaches 192 ( g_HistoryFrames ). Both
// are rounded by a noise that moves each frame: a count between two levels takes the upper one that often, so its mean is
// exact, and a slow average is not held back by the term's rounding. Last frame's depth is last frame's _gtaoDepth: the
// pass keeps two and writes them in turn.

#include "vulkan.hlsli"
#include "builtin/SSAO/gtao.inc.hlsl"

// *INDENT-OFF*
#if GTAO_BENT_NORMAL
Texture2D<float4>	t_AO		: register( t0 );	// rgb the bent normal * 0.5 + 0.5, a this frame's term / 1.5
#else
Texture2D<float>	t_AO		: register( t0 );	// this frame's term / 1.5
#endif
Texture2D<float>	t_Center	: register( t1 );	// the distance the pass shades at ( level 0, or _gtaoShade )
Texture2D<float>	t_History	: register( t2 );	// last frame's history
Texture2D<float>	t_PrevDepth	: register( t3 );	// last frame's of the same
#if GTAO_BENT_NORMAL
Texture2D<float4>	t_BentHistory : register( t4 );	// last frame's bent history ( R10G10B10A2 Cartesian )
#endif
SamplerState		s_Point		: register( s0 );
VK_IMAGE_FORMAT( "r16" ) RWTexture2D<float>	u_History	: register( u0 );
#if GTAO_BENT_NORMAL
VK_IMAGE_FORMAT( "rgba8" ) RWTexture2D<float4>	u_Out		: register( u1 );
VK_IMAGE_FORMAT( "rgb10a2" ) RWTexture2D<float4>	u_BentHistory : register( u2 );
#else
VK_IMAGE_FORMAT( "r8" ) RWTexture2D<float>	u_Out		: register( u1 );
#endif
// *INDENT-ON*

// the frames a history level stands for; level 0 is no history
static const float g_HistoryFrames[16] = { 0.0, 1.0, 2.0, 3.0, 4.0, 6.0, 8.0, 12.0, 16.0, 24.0, 32.0, 48.0, 64.0, 96.0, 128.0, 192.0 };

// x the term / 1.5, y the frames it holds
float2 GtaoUnpackHistory( float stored )
{
	const uint v = uint( stored * 65535.0 + 0.5 );
	return float2( float( v >> 4 ) * ( 1.0 / 4095.0 ), g_HistoryFrames[v & 15u] );
}

[numthreads( 8, 8, 1 )]
void main( uint2 threadId : SV_DispatchThreadID )
{
	const int2 pixel = int2( threadId ) + g_Gtao.workParms.xy;
	const float texelPixels = g_Gtao.depthParms.w;
	const float2 invGrid = g_Gtao.imagePixelSize.zw;
	const float2 gatherCenter = float2( pixel ) * invGrid;

	// TL T / L C of the distance and term; C R / B BR is gathered only when history is valid
	const float4 depthUL = abs( t_Center.GatherRed( s_Point, gatherCenter ) );
#if GTAO_BENT_NORMAL
	const float4 visUL = t_AO.GatherAlpha( s_Point, gatherCenter );
#else
	const float4 visUL = t_AO.GatherRed( s_Point, gatherCenter );
#endif

	const float viewspaceZ = depthUL.y;
	const float current = visUL.y;

	float result = current;
	float frames = 0.0;
	float added = 1.0;		// the frames this frame adds to the history

	// the checkerboard's pixel the search skipped this frame ( its value is the fill's )
	const bool filled = g_Gtao.workParms.z == GTAO_RES_CHECKER && ( ( ( pixel.x ^ pixel.y ^ g_Gtao.countParms.w ) & 1 ) != 0 );

#if GTAO_BENT_NORMAL
	// WP-R6: this frame's bent normal; the 3x3 clamp box is built inside the valid-history branch below
	const float4 currTap = t_AO.Load( int3( pixel, 0 ) );
	const float3 currRawN = currTap.rgb * 2.0 - 1.0;
	const float cn2 = dot( currRawN, currRawN );
	const bool currValid = ( cn2 > GTAO_BENT_ZERO_LEN2 );
	const float3 currN = currValid ? ( currRawN * rsqrt( cn2 ) ) : float3( 0.0, 0.0, 0.0 );
	float3 resN = currN;
#endif

	[branch]
	if( ( g_Gtao.countParms.z & GTAO_FLAG_HISTORY ) != 0 && viewspaceZ < g_Gtao.depthParms.y )
	{
		// where the pixel was, and how far from the eye
		const float2 position = ( float2( pixel ) + 0.5 ) * texelPixels;
		const float4 viewPos = float4( GtaoViewPos( position, viewspaceZ ), 1.0 );
		const float4 prevClip = float4( dot( g_Gtao.reproject[0], viewPos ), dot( g_Gtao.reproject[1], viewPos ), dot( g_Gtao.reproject[2], viewPos ), dot( g_Gtao.reproject[3], viewPos ) );
		const float prevDistance = prevClip.w;
		const float2 prevUV = ( prevClip.xy / max( prevDistance, 1e-6 ) ) * float2( 0.5, -0.5 ) + 0.5;
		const float2 prevPosition = float2( g_Gtao.viewRect.xy ) + prevUV * float2( g_Gtao.viewRect.zw );

		[branch]
		if( prevDistance > 0.0 && all( prevUV >= 0.0 ) && all( prevUV <= 1.0 ) )
		{
			// a history texel within one texel of the place may lie that much up or down the surface's slope
			const float tolerance = g_Gtao.temporalParms.z * prevDistance + abs( viewspaceZ - depthUL.x ) + abs( viewspaceZ - depthUL.z );

			const float2 texel = prevPosition / texelPixels - 0.5;
			const float2 texel0 = floor( texel );
			const float2 f = texel - texel0;
			const int2 base = int2( texel0 );
			const int2 gridMax = int2( round( 1.0 / invGrid ) ) - 1;

			// the four texels round the place: last frame's distance there ( one gather ) and its history
			const float4 prevDepth = abs( t_PrevDepth.GatherRed( s_Point, ( texel0 + 1.0 ) * invGrid ) );		// 01 11 10 00
			const float2 h00 = GtaoUnpackHistory( t_History.Load( int3( clamp( base + int2( 0, 0 ), int2( 0, 0 ), gridMax ), 0 ) ) );
			const float2 h10 = GtaoUnpackHistory( t_History.Load( int3( clamp( base + int2( 1, 0 ), int2( 0, 0 ), gridMax ), 0 ) ) );
			const float2 h01 = GtaoUnpackHistory( t_History.Load( int3( clamp( base + int2( 0, 1 ), int2( 0, 0 ), gridMax ), 0 ) ) );
			const float2 h11 = GtaoUnpackHistory( t_History.Load( int3( clamp( base + int2( 1, 1 ), int2( 0, 0 ), gridMax ), 0 ) ) );

			float4 weights = float4( ( 1.0 - f.x ) * ( 1.0 - f.y ), f.x * ( 1.0 - f.y ), ( 1.0 - f.x ) * f.y, f.x * f.y );
			const float4 distances = float4( prevDepth.w, prevDepth.z, prevDepth.x, prevDepth.y );
			weights *= 1.0 - step( tolerance, abs( distances - prevDistance ) );
			// a texel that holds no frame is no history
			weights *= step( 0.5, float4( h00.y, h10.y, h01.y, h11.y ) );
			const float weightSum = dot( weights, float4( 1.0, 1.0, 1.0, 1.0 ) );

			[branch]
			if( weightSum > 0.01 )
			{
				float history = dot( weights, float4( h00.x, h10.x, h01.x, h11.x ) ) / weightSum;
				frames = dot( weights, float4( h00.y, h10.y, h01.y, h11.y ) ) / weightSum;

				// the history's length, cut by the screen motion ( subtract TAA jitter delta so still cameras have 0 motion )
				const float motion = length( ( prevPosition - position ) - g_Gtao.jitterParms.xy );
				const float mostFrames = lerp( g_Gtao.temporalParms.x, g_Gtao.mipParms.z, saturate( motion * g_Gtao.temporalParms.w ) );
				frames = min( frames, mostFrames );

				// inside this frame's range round the pixel
#if GTAO_BENT_NORMAL
				const float4 visBR = t_AO.GatherAlpha( s_Point, gatherCenter, int2( 1, 1 ) );
#else
				const float4 visBR = t_AO.GatherRed( s_Point, gatherCenter, int2( 1, 1 ) );
#endif
				const float low = min( min( min( visUL.x, visUL.y ), min( visUL.z, visUL.w ) ), min( min( visBR.x, visBR.y ), visBR.z ) ) - g_Gtao.temporalParms.y;
				const float high = max( max( max( visUL.x, visUL.y ), max( visUL.z, visUL.w ) ), max( max( visBR.x, visBR.y ), visBR.z ) ) + g_Gtao.temporalParms.y;
				history = clamp( history, low, high );

				if( filled )
				{
					result = history;
					added = 0.0;
				}
				else
				{
					result = lerp( history, current, 1.0 / ( frames + 1.0 ) );
				}
#if GTAO_BENT_NORMAL
				// the bent history: the same four texels' bent normals, weighted like the term (skipping (0.5,0.5,0.5) sentinels),
				// held inside this frame's Cartesian box round the pixel, then blended with this frame's like the term
				const float3 slackN = g_Gtao.temporalParms.y * 1.5;
				const float3 b00 = t_BentHistory.Load( int3( clamp( base + int2( 0, 0 ), int2( 0, 0 ), gridMax ), 0 ) ).rgb * 2.0 - 1.0;
				const float3 b10 = t_BentHistory.Load( int3( clamp( base + int2( 1, 0 ), int2( 0, 0 ), gridMax ), 0 ) ).rgb * 2.0 - 1.0;
				const float3 b01 = t_BentHistory.Load( int3( clamp( base + int2( 0, 1 ), int2( 0, 0 ), gridMax ), 0 ) ).rgb * 2.0 - 1.0;
				const float3 b11 = t_BentHistory.Load( int3( clamp( base + int2( 1, 1 ), int2( 0, 0 ), gridMax ), 0 ) ).rgb * 2.0 - 1.0;
				const float4 bentWeights = float4(
					( dot( b00, b00 ) > GTAO_BENT_ZERO_LEN2 ) ? weights.x : 0.0,
					( dot( b10, b10 ) > GTAO_BENT_ZERO_LEN2 ) ? weights.y : 0.0,
					( dot( b01, b01 ) > GTAO_BENT_ZERO_LEN2 ) ? weights.z : 0.0,
					( dot( b11, b11 ) > GTAO_BENT_ZERO_LEN2 ) ? weights.w : 0.0 );
				float3 histN = bentWeights.x * b00 + bentWeights.y * b10 + bentWeights.z * b01 + bentWeights.w * b11;
				const float hn2 = dot( histN, histN );
				if( hn2 > GTAO_BENT_ZERO_LEN2 )
				{
					float3 nMin = float3( 1.0, 1.0, 1.0 );
					float3 nMax = float3( -1.0, -1.0, -1.0 );
					bool hasBox = false;
					[unroll]
					for( int dy = -1; dy <= 1; dy++ )
					{
						[unroll]
						for( int dx = -1; dx <= 1; dx++ )
						{
							const float3 n = ( dx == 0 && dy == 0 ) ? currRawN : ( t_AO.Load( int3( clamp( pixel + int2( dx, dy ), int2( 0, 0 ), gridMax ), 0 ) ).rgb * 2.0 - 1.0 );
							if( dot( n, n ) > GTAO_BENT_ZERO_LEN2 )
							{
								nMin = min( nMin, n );
								nMax = max( nMax, n );
								hasBox = true;
							}
						}
					}
					histN *= rsqrt( hn2 );
					if( hasBox )
					{
						histN = clamp( histN, nMin - slackN, nMax + slackN );
						const float hn3 = dot( histN, histN );
						histN = ( hn3 > GTAO_BENT_ZERO_LEN2 ) ? ( histN * rsqrt( hn3 ) ) : currN;
					}
					resN = ( filled || !currValid ) ? histN : lerp( histN, currN, 1.0 / ( frames + 1.0 ) );
					const float rn2 = dot( resN, resN );
					resN = ( rn2 > GTAO_BENT_ZERO_LEN2 ) ? ( resN * rsqrt( rn2 ) ) : currN;
				}
				else
				{
					resN = currN;
				}
#endif
			}
		}
	}

	// the history: the term, and the frames it now holds ( a fill with no history counts as one, so it is replaced fast ),
	// each rounded to its bits by its own noise of this pixel and frame
	const float2 seed = float2( pixel ) + 0.5 + 5.588238 * float( g_Gtao.workParms.w );
	const float roundTerm = GtaoGradientNoise( seed );
	const float roundFrames = GtaoGradientNoise( seed.yx + 17.0 );
	const float heldFrames = clamp( frames + added, 1.0, g_HistoryFrames[15] );
	uint level = 1u;
	[unroll]
	for( uint i = 2u; i < 16u; i++ )
	{
		level = ( heldFrames >= g_HistoryFrames[i] ) ? i : level;
	}
	const uint above = min( level + 1u, 15u );
	const float share = ( heldFrames - g_HistoryFrames[level] ) / max( g_HistoryFrames[above] - g_HistoryFrames[level], 1.0 );
	level = ( roundFrames < share ) ? above : level;
	const float storedTerm = min( floor( saturate( result ) * 4095.0 + roundTerm ), 4095.0 );
	u_History[pixel] = ( storedTerm * 16.0 + float( level ) ) * ( 1.0 / 65535.0 );

#if GTAO_BENT_NORMAL
	const float finalAO = ( g_Gtao.countParms.z & GTAO_FLAG_FINAL ) ? GtaoFinish( result * GTAO_TERM_SCALE, pixel ) : result;
	u_BentHistory[pixel] = float4( resN * 0.5 + 0.5, 1.0 );
	u_Out[pixel] = float4( resN * 0.5 + 0.5, finalAO );
#else
	// the last stage writes the finished term; before quarter resolution's upscale, the term as the other stages store it
	u_Out[pixel] = ( g_Gtao.countParms.z & GTAO_FLAG_FINAL ) ? GtaoFinish( result * GTAO_TERM_SCALE, pixel ) : result;
#endif
}
