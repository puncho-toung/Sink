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

// ppr_project.cs.hlsl - WP-PPR1/2 ( Wave 3C ):
//   TRANSLUCENT == 0: 1x full-res pixel-projected planar scatter with InterlockedMin into _pprIntermediate
//   TRANSLUCENT == 1: 1/2-res pixel-projected planar scatter into scissor-packed _pprTransAtlas ( max-z in 2x2 block, full-res offset )

#include "vulkan.hlsli"
#include "ppr_common.inc.hlsl"

#ifndef TRANSLUCENT
	#define TRANSLUCENT 0
#endif

// *INDENT-OFF*
struct PprConstants
{
	float4	clipFromWorld[4];
	float4	worldFromClip[4];
	float4	prevClipFromWorld[4];
	float4	eye;				// xyz = renderOrigin-relative eye, w = zNear
	float4	viewSize;			// width, height, 1/width, 1/height
	int4	viewOrigin;			// xy = top-left in render targets, z = numPlanes, w = prevColorValid
	float4	prevScale;			// xy = prevViewSize, zw = 1 / prevTexSize
	float4	chain;				// xy = ssrColor view size, zw = 1 / ( 2 * ssrColor tex size )
	float4	parms0;				// x = cutoff, y = fadeWidth, z = lobeConst, w = pixelsPerUnit
	float4	parms1;				// x = edgeFade ( 0.05 ), y = maxMip ( 5 ), z = debugMode, w = maxExtentMargin ( 2.0 )
};
cbuffer c_Ppr : register( b0 )
{
	PprConstants g_Ppr;
};

Texture2D<float>				t_Depth0		: register( t0 );
StructuredBuffer<PprPlaneGPU>	t_Planes		: register( t1 );
RWByteAddressBuffer				u_Intermediate	: register( u0 );
// *INDENT-ON*

float PprLoadDepth0( int2 pixel )
{
	const float z = t_Depth0.Load( int3( g_Ppr.viewOrigin.xy + pixel, 0 ) );
	return ( z > 0.75 ) ? 0.0 : z;	// sky ( 0 ) and squeezed view weapon ( > 0.75 ) excluded
}

float3 PprUnproject( float3 p )
{
	const float4 ndc = float4( p.x * g_Ppr.viewSize.z * 2.0 - 1.0, 1.0 - p.y * g_Ppr.viewSize.w * 2.0, p.z, 1.0 );
	const float4 w = float4(
		dot( g_Ppr.worldFromClip[0], ndc ),
		dot( g_Ppr.worldFromClip[1], ndc ),
		dot( g_Ppr.worldFromClip[2], ndc ),
		dot( g_Ppr.worldFromClip[3], ndc ) );
	return w.xyz / ( abs( w.w ) > 1e-20 ? w.w : 1e-20 );
}

float4 PprClip( float3 x )
{
	const float4 h = float4( x, 1.0 );
	return float4(
		dot( g_Ppr.clipFromWorld[0], h ),
		dot( g_Ppr.clipFromWorld[1], h ),
		dot( g_Ppr.clipFromWorld[2], h ),
		dot( g_Ppr.clipFromWorld[3], h ) );
}

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID )
{
	const int vw = int( g_Ppr.viewSize.x );
	const int vh = int( g_Ppr.viewSize.y );

#if TRANSLUCENT
	const int halfW = ( vw + 1 ) >> 1;
	const int halfH = ( vh + 1 ) >> 1;
	const int2 halfPx = int2( dispatchId.xy );
	if( halfPx.x >= halfW || halfPx.y >= halfH )
	{
		return;
	}
	const int2 basePx = halfPx * 2;
	int2 bestPx = basePx;
	float z = 0.0;
	[unroll]
	for( int oy = 0; oy < 2; ++oy )
	{
		[unroll]
		for( int ox = 0; ox < 2; ++ox )
		{
			const int2 p = min( basePx + int2( ox, oy ), int2( vw - 1, vh - 1 ) );
			const float pz = PprLoadDepth0( p );
			if( pz > z )
			{
				z = pz;
				bestPx = p;
			}
		}
	}
	if( !( z > 0.0 ) )
	{
		return;
	}
	const float2 srcPx = float2( bestPx ) + 0.5;
#else
	const int2 pixel = int2( dispatchId.xy );
	if( pixel.x >= vw || pixel.y >= vh )
	{
		return;
	}

	const float z = PprLoadDepth0( pixel );
	if( !( z > 0.0 ) )
	{
		return;
	}
	const float2 srcPx = float2( pixel ) + 0.5;
#endif

	const float3 worldPos = PprUnproject( float3( srcPx, z ) );
	const float3 eyePos = g_Ppr.eye.xyz;
	const float zNearClip = g_Ppr.eye.w * 1.01;
	const float margin = g_Ppr.parms1.w;
	const int numPlanes = min( g_Ppr.viewOrigin.z, PPR_MAX_PLANES );

	[loop]
	for( int i = 0; i < numPlanes; ++i )
	{
		const PprPlaneGPU pl = t_Planes[ i ];
		const float dist = dot( pl.plane.xyz, worldPos ) + pl.plane.w;
		if( dist <= 0.05 )
		{
			continue;
		}

		const float eyeDist = dot( pl.plane.xyz, eyePos ) + pl.plane.w;
		const float3 mirroredPos = worldPos - ( 2.0 * dist ) * pl.plane.xyz;
		const float4 clipPos = PprClip( mirroredPos );
		if( !( clipPos.w > zNearClip ) )
		{
			continue;
		}
		const float2 ndc = clipPos.xy / clipPos.w;
		if( any( abs( ndc ) >= 1.0 ) )
		{
			continue;
		}

		const float2 targetCrd = float2( ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5 ) * g_Ppr.viewSize.xy;
		const int2 targetInt = int2( floor( targetCrd ) );
		if( targetInt.x < pl.scissor.x || targetInt.x > pl.scissor.z || targetInt.y < pl.scissor.y || targetInt.y > pl.scissor.w )
		{
			continue;
		}

		// Plane-hit rectangle check: reject scatter pixels whose reflected eye-ray intersection misses the cluster's 3D quad
		const float hitDenom = eyeDist + dist;	// eyeDist - ( -dist ) > 0.1
		const float tHit = eyeDist / max( hitDenom, 1e-4 );
		const float3 planeHit = lerp( eyePos, mirroredPos, tHit );
		const float3 dCenter = planeHit - pl.centerAndExtU.xyz;
		if( abs( dot( dCenter, pl.axisUAndExtV.xyz ) ) > pl.centerAndExtU.w + margin
				|| abs( dot( dCenter, pl.axisVAndPad.xyz ) ) > pl.axisUAndExtV.w + margin )
		{
			continue;
		}

		// Occluder plane check ( meta.x bitmask )
		const uint occMask = pl.meta.x;
		bool occluded = false;
		if( occMask != 0u )
		{
			[loop]
			for( int j = 0; j < numPlanes; ++j )
			{
				if( ( occMask & ( 1u << uint( j ) ) ) == 0u )
				{
					continue;
				}
				const PprPlaneGPU occ = t_Planes[ j ];
				const float eOcc = dot( occ.plane.xyz, eyePos ) + occ.plane.w;
				const float mOcc = dot( occ.plane.xyz, mirroredPos ) + occ.plane.w;
				if( eOcc > 0.05 && mOcc < -0.05 )
				{
					const float tOcc = eOcc / ( eOcc - mOcc );
					if( tOcc < tHit - 1e-4 )
					{
						const float3 occHit = lerp( eyePos, mirroredPos, tOcc );
						const float3 dOcc = occHit - occ.centerAndExtU.xyz;
						if( abs( dot( dOcc, occ.axisUAndExtV.xyz ) ) <= occ.centerAndExtU.w + margin
								&& abs( dot( dOcc, occ.axisVAndPad.xyz ) ) <= occ.axisUAndExtV.w + margin )
						{
							occluded = true;
							break;
						}
					}
				}
			}
		}
		if( occluded )
		{
			continue;
		}

		const float2 offset = targetCrd - srcPx;
		const uint packed = PPR_EncodeOffset( offset );
		if( packed != PPR_CLEAR_VALUE )
		{
#if TRANSLUCENT
			const int2 hMin = int2( pl.scissor.x >> 1, pl.scissor.y >> 1 );
			const int2 hTarget = targetInt >> 1;
			const uint elem = pl.meta.y + uint( hTarget.x - hMin.x ) + uint( hTarget.y - hMin.y ) * pl.meta.z;
			const uint writeByteAddr = elem * 4u;
#else
			const uint writeByteAddr = ( uint( targetInt.x ) + uint( targetInt.y ) * uint( vw ) ) * 4u;
#endif
			if( u_Intermediate.Load( writeByteAddr ) > packed )
			{
				uint dummyPrev;
				u_Intermediate.InterlockedMin( writeByteAddr, packed, dummyPrev );
			}
		}
	}
}
