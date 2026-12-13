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
Texture2D<float4>	t_Resolved	: register( t1 );
Texture2D<float4>	t_Normals	: register( t2 );

VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Trace : register( u0 );
RWStructuredBuffer<uint>	u_MissList		: register( u1 );
RWStructuredBuffer<uint>	u_MissCounter	: register( u2 );
VK_IMAGE_FORMAT( "rgba8" ) RWTexture2D<float4> u_Debug : register( u3 );
// *INDENT-ON*

groupshared uint gs_Misses[64];
groupshared uint gs_Count;
groupshared uint gs_Base;

void RtWriteDebug2x2( int2 h, float4 col )
{
	const int2 origin = g_Ssr.viewOrigin.xy;
	const int2 limit = origin + int2( g_Ssr.viewSize.xy );
	const int2 base = origin + h * 2;
	[unroll]
	for( int dy = 0; dy < 2; ++dy )
	{
		[unroll]
		for( int dx = 0; dx < 2; ++dx )
		{
			const int2 p = base + int2( dx, dy );
			if( p.x < limit.x && p.y < limit.y )
			{
				u_Debug[p] = col;
			}
		}
	}
}

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex )
{
	if( groupIndex == 0u )
	{
		gs_Count = 0u;
		gs_Base = 0u;
	}
	GroupMemoryBarrierWithGroupSync();

	const int2 h = int2( dispatchId.xy );
	const bool inBounds = ( h.x < g_Ssr.viewOrigin.z && h.y < g_Ssr.viewOrigin.w );
	bool emitMiss = false;
	uint packedMiss = 0u;

	if( inBounds )
	{
		const int debugMode = int( g_Rt.rtParms0.w + 0.5 );
		const float4 debugBg = ( debugMode == 1 ) ? float4( 0.05, 0.05, 0.05, 1.0 ) : float4( 0.0, 0.0, 0.0, 1.0 );

		const int2 viewDim = int2( g_Ssr.viewSize.xy );
		const int2 pixel0 = min( h * 2, viewDim - 1 );
		const float4 nr0 = SsrRtLoadNormalRoughness( g_Ssr, t_Normals, pixel0 );
		const float ssrCutoff = g_Ssr.parms0.y;
		const float fadeWidth = max( g_Ssr.parms0.z, 1e-4 );
		const float maxRough = min( ssrCutoff, g_Rt.rtParms0.x );
		const bool p0MaybeSsr = ( nr0.w < ssrCutoff ) && ( dot( nr0.xyz, nr0.xyz ) > 0.25 );

		float z0 = 0.0;
		bool p0IsSsr = false;
		if( p0MaybeSsr )
		{
			z0 = SsrRtLoadDepth0( g_Ssr, t_Depth0, pixel0 );
			p0IsSsr = ( z0 > SSR_DEPTH_FAR );
		}

		if( p0IsSsr )
		{
			if( !( nr0.w < maxRough ) )
			{
				if( debugMode == 1 || debugMode == 3 )
				{
					RtWriteDebug2x2( h, debugBg );
				}
			}
			else
			{
				const float4 ssrVal = u_Trace[h];
				const bool needRt = ( ssrVal.a < g_Rt.rtParms0.y ) || ( debugMode == 2 ) || ( debugMode == 3 );
				if( !needRt )
				{
					if( debugMode == 1 )
					{
						RtWriteDebug2x2( h, float4( 0.0, 0.6, 0.0, 1.0 ) );
					}
				}
				else
				{
					const float3 pos0 = SsrRtUnproject( g_Ssr, float3( float2( pixel0 ) + 0.5, z0 ) );
					const float3 dir0 = reflect( normalize( pos0 - g_Ssr.eye.xyz ), nr0.xyz );
					if( dot( dir0, nr0.xyz ) <= 0.0 )
					{
						if( debugMode == 1 || debugMode == 3 )
						{
							RtWriteDebug2x2( h, debugBg );
						}
					}
					else
					{
						emitMiss = true;
						packedMiss = ( uint( h.x ) & 0x3FFFu ) | ( ( uint( h.y ) & 0x3FFFu ) << 14u );
					}
				}
			}
		}
		else
		{
			// Opaque MF_PPR path (_currentNormals.a = 2.0 + roughness): check coverage BEFORE unproject & 8-plane search
			bool hasAnyPpr = false;
			int chosenSub = -1;
			float bestCov = 2.0;
			const float pprThresh = max( g_Rt.rtParms0.y, 0.995 );
			[unroll]
			for( uint sub = 0u; sub < 4u; ++sub )
			{
				// modes 4 and 5 ( r_pprRays 1, 2 ): no planar pass ran, so every planar pixel under the cutoff takes a ray: the
				// first sub-pixel that qualifies is the texel's, and nothing more is loaded for it. In mode 5 every second
				// half-size texel is left out, in a checkerboard ( the resolve's 3 x 3 kernel finds its neighbours )
				if( ( debugMode == 5 && ( ( ( h.x + h.y ) & 1 ) != 0 ) ) || ( debugMode >= 4 && chosenSub >= 0 ) )
				{
					continue;
				}
				const int2 p = min( h * 2 + int2( int( sub & 1u ), int( sub >> 1u ) ), viewDim - 1 );
				const float4 nr = ( sub == 0u ) ? nr0 : SsrRtLoadNormalRoughness( g_Ssr, t_Normals, p );
				if( !( nr.w >= 2.0 ) )
				{
					continue;
				}
				const float r = nr.w - 2.0;
				if( !( r < maxRough ) || dot( nr.xyz, nr.xyz ) <= 0.25 )
				{
					continue;
				}
				const float roughFade = 1.0 - smoothstep( max( ssrCutoff - fadeWidth, 0.0 ), ssrCutoff, r );
				// the planar pass's coverage; in modes 4 and 5 the resolved image holds nothing of this frame and is not read
				float pprCov = 1.0;
				if( roughFade > 1e-4 )
				{
					pprCov = ( debugMode >= 4 ) ? 0.0 : saturate( t_Resolved.Load( int3( g_Ssr.viewOrigin.xy + p, 0 ) ).a / roughFade );
				}
				const bool candMiss = ( pprCov < pprThresh ) || ( debugMode == 2 ) || ( debugMode == 3 );
				if( !candMiss )
				{
					if( debugMode == 1 )
					{
						hasAnyPpr = true;
					}
					continue;
				}
				if( chosenSub >= 0 && !( pprCov < bestCov ) )
				{
					continue;
				}
				const float zp = SsrRtLoadDepth0( g_Ssr, t_Depth0, p );
				if( !( zp > SSR_DEPTH_FAR ) )
				{
					continue;
				}
				const float3 pos = SsrRtUnproject( g_Ssr, float3( float2( p ) + 0.5, zp ) );
				float3 reflN = nr.xyz;
				if( g_Rt.counts2.z > 0u )
				{
					const uint numPlanes = min( g_Rt.counts2.z, 8u );
					float bestDist = 2.0;
					float3 bestPlaneN = nr.xyz;
					bool foundPlane = false;
					for( uint pi = 0u; pi < numPlanes; ++pi )
					{
						const float4 pl = g_Rt.pprPlanes[pi];
						const float pd = abs( dot( pl.xyz, pos ) + pl.w );
						if( pd < bestDist && dot( pl.xyz, nr.xyz ) > 0.25 )
						{
							bestDist = pd;
							bestPlaneN = pl.xyz;
							foundPlane = true;
						}
					}
					if( foundPlane )
					{
						reflN = bestPlaneN;
					}
				}
				const float3 dir = reflect( normalize( pos - g_Ssr.eye.xyz ), reflN );
				if( dot( dir, reflN ) <= 0.0 )
				{
					continue;
				}
				hasAnyPpr = true;
				bestCov = pprCov;
				chosenSub = int( sub );
			}

			if( chosenSub >= 0 )
			{
				emitMiss = true;
				packedMiss = ( uint( h.x ) & 0x3FFFu ) | ( ( uint( h.y ) & 0x3FFFu ) << 14u ) | ( uint( chosenSub ) << 28u ) | ( 1u << 30u );
			}
			else if( debugMode == 1 )
			{
				RtWriteDebug2x2( h, hasAnyPpr ? float4( 0.0, 0.6, 0.0, 1.0 ) : debugBg );
			}
			else if( debugMode == 3 )
			{
				RtWriteDebug2x2( h, debugBg );
			}
		}
	}

	if( emitMiss )
	{
		uint localIdx = 0u;
		InterlockedAdd( gs_Count, 1u, localIdx );
		gs_Misses[ localIdx ] = packedMiss;
	}
	GroupMemoryBarrierWithGroupSync();
	if( groupIndex == 0u && gs_Count > 0u )
	{
		InterlockedAdd( u_MissCounter[0], gs_Count, gs_Base );
	}
	GroupMemoryBarrierWithGroupSync();
	if( groupIndex < gs_Count )
	{
		const uint dstIdx = gs_Base + groupIndex;
		if( dstIdx < g_Rt.counts.z )
		{
			u_MissList[ dstIdx ] = gs_Misses[ groupIndex ];
		}
	}
}
