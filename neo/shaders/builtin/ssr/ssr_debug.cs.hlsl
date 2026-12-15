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

// ssr_debug.cs.hlsl - TRACK K ( WP-K4 ): r_ssrDebug's pictures, one a render pixel, blitted over the view after the tonemap.
//   MODE 1  the roughness the G-buffer wrote ( _currentNormals' alpha ): grey for a tagged material's pixels, green where it
//           is under the owner's cutoff 0.6; dark blue where the plain program wrote 1 ( an untagged material, or the sky )
//   MODE 2  the depth pyramid at r_ssrDebugLevel ( 0 = _cszBuffer mip 0, 1 .. 7 = _ssrDepth ), on a log scale of the device
//           depth ( reversed-Z: 1 at the near plane, 0 at infinity )
//   MODE 3  the colour chain at r_ssrDebugLevel ( 0 .. 5 ), x / ( 1 + x )

#include "vulkan.hlsli"

// *INDENT-OFF*
struct SsrDebugConstants
{
	int4	size;		// x, y the view's size; z the level; w unused
	int4	origin;		// x, y the view's top-left pixel in the render-size images
};
VK_PUSH_CONSTANT ConstantBuffer<SsrDebugConstants> g_Debug : register( b0 );

#if MODE == 1
Texture2D<float4> t_Source : register( t0 );		// _currentNormals
#elif MODE == 2
Texture2D<float> t_Source : register( t0 );			// _cszBuffer ( level 0 ) or _ssrDepth
#else
Texture2D<float4> t_Source : register( t0 );		// _ssrColor
#endif
VK_IMAGE_FORMAT( "rgba8" ) RWTexture2D<float4> u_Debug : register( u0 );
// *INDENT-ON*

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID )
{
	const int2 p = int2( dispatchId.xy );			// the view's pixel
	if( p.x >= g_Debug.size.x || p.y >= g_Debug.size.y )
	{
		return;
	}
	const int2 q = g_Debug.origin.xy + p;			// the render-size images' pixel
	const int level = g_Debug.size.z;
	float3 c;
#if MODE == 1
	const float r = t_Source.Load( int3( q, 0 ) ).a;
	if( r >= 1.0 )
	{
		c = float3( 0.05, 0.05, 0.25 );
	}
	else
	{
		c = ( r < 0.6 ) ? float3( 0.6 * r, r, 0.6 * r ) : float3( r, r, r );
	}
#elif MODE == 2
	// level 0 is _cszBuffer's mip 0 ( the pixel itself ); level L of _ssrDepth is its mip L - 1, at p >> L
	const int2 t = ( level <= 0 ) ? q : ( p >> level );
	const float d = t_Source.Load( int3( t, 0 ) );
	const float g = saturate( ( log2( max( d, 1e-30 ) ) + 14.0 ) / 14.0 );
	c = ( d > 0.0 ) ? float3( g, g, g ) : float3( 0.3, 0.0, 0.0 );
#else
	const float3 v = t_Source.Load( int3( p >> ( level + 1 ), 0 ) ).rgb;
	c = v / ( 1.0 + v );
#endif
	u_Debug[q] = float4( c, 1.0 );
}
