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

#include "global_inc.hlsl"
#include "builtin/rt/ssr_rt_common.inc.hlsl"

// *INDENT-OFF*
cbuffer c_Ssr : register( b0 )
{
	SsrTraceConstants g_Ssr;
};

cbuffer c_Rt : register( b2 )
{
	ssrRtConstants_t g_Rt;
};

Texture2D<float>	t_Depth0	: register( t0 );
Texture2D<float4>	t_Normals	: register( t2 );

VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Trace : register( u0 );
RWStructuredBuffer<uint>	u_MissList		: register( u1 );
RWStructuredBuffer<uint>	u_MissCounter	: register( u2 );
// *INDENT-ON*

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID )
{
	const int2 h = int2( dispatchId.xy );
	if( h.x >= g_Ssr.viewOrigin.z || h.y >= g_Ssr.viewOrigin.w )
	{
		return;
	}

	const int2 pixel = min( h * 2, int2( g_Ssr.viewSize.xy ) - 1 );
	const float4 normalRoughness = SsrRtLoadNormalRoughness( g_Ssr, t_Normals, pixel );
	const float maxRough = min( g_Ssr.parms0.y, g_Rt.rtParms0.x );
	if( !( normalRoughness.w < maxRough ) || dot( normalRoughness.xyz, normalRoughness.xyz ) <= 0.25 )
	{
		return;
	}

	const float z0 = SsrRtLoadDepth0( g_Ssr, t_Depth0, pixel );
	if( !( z0 > SSR_DEPTH_FAR ) )
	{
		return;
	}

	const float3 pos = SsrRtUnproject( g_Ssr, float3( float2( pixel ) + 0.5, z0 ) );
	const float3 toPixel = normalize( pos - g_Ssr.eye.xyz );
	const float3 dir = reflect( toPixel, normalRoughness.xyz );
	if( dot( dir, normalRoughness.xyz ) <= 0.0 )
	{
		return;
	}

	const float4 ssrVal = u_Trace[h];
	const int debugMode = int( g_Rt.rtParms0.w + 0.5 );
	const bool needRt = ( ssrVal.a < g_Rt.rtParms0.y ) || ( debugMode == 2 ) || ( debugMode == 3 );

	if( !needRt )
	{
		if( debugMode == 1 )
		{
			u_Trace[h] = float4( 0.0, 0.6, 0.0, max( ssrVal.a, 1.0 ) );
		}
		return;
	}

	uint dstIdx = 0u;
	InterlockedAdd( u_MissCounter[0], 1u, dstIdx );
	if( dstIdx < g_Rt.counts.z )
	{
		u_MissList[dstIdx] = ( uint( h.x ) & 0xFFFFu ) | ( ( uint( h.y ) & 0xFFFFu ) << 16u );
	}
}
