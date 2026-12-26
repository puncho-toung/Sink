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

// ssr_tap.inc.hlsl - TRACK K ( WP-K5 ): the forward shader's tap of the resolved reflections, for the SSR twins of the
// opaque _ext forward and ambient rows ( builtin/ssr/forward_ssr.ps.hlsl and the two ambient twins ). Included by the base
// programs only under USE_SSR, so no existing permutation sees it.
//
// The specular term of a tagged surface ( reflections-lut-2026-11-25/00-PROPOSAL.md 5.5; plan row K-12, ruled ( a ) ):
//     min( W, 0.9 ) * ( ssr.rgb + ( 1 - ssr.a ) * probe * occlusion )
// W is everything that weighs the probe today besides its occlusion: the specular response ( specularScatter ), the stage
// colour with its light scale ( rpSpecularModifier ), the horizon fade and the vertex colour; the bound, a channel, stops two
// facing mirrors from brightening each other without end ( the colour source is last frame's picture ). probe * occlusion is
// the guarded probe term ( WP-J35 ): radiance * specVisibility * reflOcclusion, times specAO ( the design's three occlusion
// terms, on the probe's share only: a hit has already found what stands in its way ). ssr is premultiplied ( colour times
// coverage, coverage ), _ssrResolved at the render size, read at the pixel's own SV_Position.

// *INDENT-OFF*
Texture2D t_SsrResolved : register( t26 VK_DESCRIPTOR_SET( 2 ) );
// *INDENT-ON*

#ifndef SSR_WEIGHT_BOUND
	#define SSR_WEIGHT_BOUND 0.9
#endif

// K5b ( form G ): the tap is read once, before the probe's march, which is skipped where its coverage is 1
float4 SsrTapLoad( float2 svPosition )
{
	return t_SsrResolved.Load( int3( int2( svPosition ), 0 ) );
}

float3 SsrTapSpecularFrom( float4 ssr, float3 hitWeight, float3 missWeight, float3 probeOccluded )
{
	return min( hitWeight, float3( SSR_WEIGHT_BOUND, SSR_WEIGHT_BOUND, SSR_WEIGHT_BOUND ) ) * ssr.rgb
		 + missWeight * ( saturate( 1.0 - ssr.a ) * probeOccluded );
}
