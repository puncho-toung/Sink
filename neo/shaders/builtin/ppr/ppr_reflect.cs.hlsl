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

// ppr_reflect.cs.hlsl - WP-PPR1 ( Wave 3C ):
//   PASS 0  1x planar gather with 4-neighbor hole fill, HDR-safe YCoCg anti-bleeding, glossy _ssrColor mip cross-fade,
//           and 3D volumetric segment fog re-integration; writes only pixels with _currentNormals.a >= 2.0 to _ssrResolved.
//   PASS 1  r_pprDebug 1..4 overlay into _pprDebug.

#include "vulkan.hlsli"
#include "ppr_common.inc.hlsl"

#define FROXEL_FOG_SET 0
#include "froxel_fog.inc.hlsl"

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
	float4	parms1;				// x = edgeFade ( 0.05 ), y = maxMip ( 5 ), z = debugMode, w = maxExtentMargin
};
cbuffer c_Ppr : register( b0 )
{
	PprConstants g_Ppr;
};

Texture2D<float>				t_Depth0		: register( t0 );
Texture2D<float4>				t_Normals		: register( t1 );
ByteAddressBuffer				t_Intermediate	: register( t2 );
Texture2D<float4>				t_PrevColor		: register( t3 );
Texture2D<float4>				t_Chain			: register( t4 );
StructuredBuffer<PprPlaneGPU>	t_Planes		: register( t5 );
Texture3D<float4>				t_FroxelResolved : register( t16 );
SamplerState					s_LinearClamp	: register( s0 );
SamplerState					s_PointClamp	: register( s1 );
#if PASS == 1
VK_IMAGE_FORMAT( "rgba8" ) RWTexture2D<float4> u_Out : register( u0 );
#else
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Out : register( u0 );
#endif
// *INDENT-ON*

float PprLoadDepth0( int2 pixel )
{
	const float z = t_Depth0.Load( int3( g_Ppr.viewOrigin.xy + pixel, 0 ) );
	return ( z > 0.75 ) ? 0.0 : z;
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

float PprEdgeFade( float2 px, float2 size )
{
	const float border = max( g_Ppr.parms1.x * size.y, 1e-3 );
	return smoothstep( 0.0, border, px.x ) * ( 1.0 - smoothstep( size.x - border, size.x, px.x ) ) *
		   smoothstep( 0.0, border, px.y ) * ( 1.0 - smoothstep( size.y - border, size.y, px.y ) );
}

uint PprReadIntermediate( int2 px, int vw, int vh )
{
	const int2 c = clamp( px, int2( 0, 0 ), int2( vw - 1, vh - 1 ) );
	return t_Intermediate.Load( ( uint( c.x ) + uint( c.y ) * uint( vw ) ) * 4u );
}

uint PprReadPprNeighbor( int2 px, int vw, int vh )
{
	const int2 c = clamp( px, int2( 0, 0 ), int2( vw - 1, vh - 1 ) );
	if( !( t_Normals.Load( int3( g_Ppr.viewOrigin.xy + c, 0 ) ).a >= 2.0 ) )
	{
		return PPR_CLEAR_VALUE;
	}
	return t_Intermediate.Load( ( uint( c.x ) + uint( c.y ) * uint( vw ) ) * 4u );
}

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID )
{
	const int2 pixel = int2( dispatchId.xy );
	const int vw = int( g_Ppr.viewSize.x );
	const int vh = int( g_Ppr.viewSize.y );
	if( pixel.x >= vw || pixel.y >= vh )
	{
		return;
	}
	const int2 outCoord = g_Ppr.viewOrigin.xy + pixel;

#if PASS == 1
	const int mode = int( g_Ppr.parms1.z + 0.5 );
	const bool hasOpaque = ( g_Ppr.viewOrigin.w != 0 );
	const float4 nr = hasOpaque ? t_Normals.Load( int3( outCoord, 0 ) ) : float4( 0.0, 0.0, 0.0, 0.0 );
	float3 dbg = float3( 0.02, 0.02, 0.05 );
	if( mode == 1 )
	{
		const bool isPpr = hasOpaque && ( nr.a >= 2.0 );
		if( isPpr )
		{
			const float r = nr.a - 2.0;
			dbg = float3( 0.15, 0.45 + 0.4 * ( 1.0 - saturate( r ) ), 0.15 );
		}
		const int numPlanes = min( g_Ppr.viewOrigin.z, PPR_MAX_PLANES );
		for( int i = 0; i < numPlanes; ++i )
		{
			const PprPlaneGPU dbgPl = t_Planes[ i ];
			const int4 sc = dbgPl.scissor;
			const bool isTransPlane = ( dbgPl.meta.w & 1u ) != 0u;
			if( pixel.x >= sc.x && pixel.x <= sc.z && pixel.y >= sc.y && pixel.y <= sc.w )
			{
				const bool onBorder = ( pixel.x <= sc.x + 1 || pixel.x >= sc.z - 1 || pixel.y <= sc.y + 1 || pixel.y >= sc.w - 1 );
				if( onBorder )
				{
					dbg = isTransPlane ? float3( 0.15, 0.9, 1.0 ) : float3( 1.0, 0.85, 0.15 );
				}
				else if( isTransPlane && !isPpr )
				{
					dbg += float3( 0.02, 0.06, 0.08 );
				}
				else if( !isPpr )
				{
					dbg += float3( 0.08, 0.04, 0.02 );
				}
			}
		}
	}
	else if( mode == 2 )
	{
		if( hasOpaque )
		{
			const uint v = PprReadIntermediate( pixel, vw, vh );
			if( v != PPR_CLEAR_VALUE )
			{
				float2 w, f;
				uint b;
				PPR_DecodeOffset( v, w, f, b );
				const float mag = length( PPR_FromBasis( b, w + f ) ) * g_Ppr.viewSize.w;
				const float3 basisTint = ( b == 0u ) ? float3( 1.0, 0.3, 0.3 ) : ( ( b == 1u ) ? float3( 0.3, 1.0, 0.3 ) : ( ( b == 2u ) ? float3( 0.3, 0.5, 1.0 ) : float3( 1.0, 0.9, 0.2 ) ) );
				dbg = basisTint * saturate( 0.2 + 2.0 * mag );
			}
			else if( nr.a >= 2.0 )
			{
				dbg = float3( 0.25, 0.0, 0.25 );
			}
		}
	}
	else if( mode == 3 )
	{
		if( hasOpaque )
		{
			const float4 res = t_PrevColor.Load( int3( outCoord, 0 ) );	// PASS 1 reuses t_PrevColor slot for _ssrResolved
			dbg = res.rgb / ( 1.0 + max( res.rgb, 0.0 ) );
		}
	}
	else
	{
		if( hasOpaque )
		{
			const float4 res = t_PrevColor.Load( int3( outCoord, 0 ) );
			dbg = float3( res.a, res.a, res.a );
		}
	}
	u_Out[ outCoord ] = float4( dbg, 1.0 );
	return;
#else
	const float4 nr = t_Normals.Load( int3( outCoord, 0 ) );
	if( !( nr.a >= 2.0 ) )
	{
		return;		// Never touch MF_SSR or non-PPR pixels in _ssrResolved
	}

	const float roughness = nr.a - 2.0;
	const float cutoff = g_Ppr.parms0.x;
	const float fadeWidth = max( g_Ppr.parms0.y, 1e-4 );
	const float roughFade = 1.0 - smoothstep( max( cutoff - fadeWidth, 0.0 ), cutoff, roughness );
	const float z0 = PprLoadDepth0( pixel );
	if( g_Ppr.viewOrigin.w == 0 || !( roughness < cutoff ) || !( roughFade > 0.0 ) || !( z0 > 0.0 ) )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}

	// 4-neighbor hole fill
	int2 readPx = pixel;
	float2 holesOffset = float2( 0.0, 0.0 );
	const uint v0 = PprReadIntermediate( pixel, vw, vh );
	{
		static const int2 holeOffsets[4] = { int2( 1, 0 ), int2( 0, 1 ), int2( 1, 1 ), int2( -1, 0 ) };
		const uint v1 = PprReadPprNeighbor( pixel + holeOffsets[0], vw, vh );
		const uint v2 = PprReadPprNeighbor( pixel + holeOffsets[1], vw, vh );
		const uint v3 = PprReadPprNeighbor( pixel + holeOffsets[2], vw, vh );
		const uint v4 = PprReadPprNeighbor( pixel + holeOffsets[3], vw, vh );
		const uint minv = min( min( min( v0, v1 ), min( v2, v3 ) ), v4 );
		if( minv != PPR_CLEAR_VALUE )
		{
			bool allowHoleFill = ( v0 == PPR_CLEAR_VALUE );
			if( !allowHoleFill && minv != v0 )
			{
				float2 w0, f0, wm, fm;
				uint b0, bm;
				PPR_DecodeOffset( v0, w0, f0, b0 );
				PPR_DecodeOffset( minv, wm, fm, bm );
				const float2 off0 = PPR_FromBasis( b0, w0 + f0 );
				const float2 offm = PPR_FromBasis( bm, wm + fm );
				const float2 diff = off0 - offm;
				allowHoleFill = dot( diff, diff ) > 36.0;	// minDist = 6.0 texels
			}
			if( allowHoleFill )
			{
				if( minv == v1 ) readPx = pixel + holeOffsets[0];
				else if( minv == v2 ) readPx = pixel + holeOffsets[1];
				else if( minv == v3 ) readPx = pixel + holeOffsets[2];
				else if( minv == v4 ) readPx = pixel + holeOffsets[3];
				readPx = clamp( readPx, int2( 0, 0 ), int2( vw - 1, vh - 1 ) );
				holesOffset = float2( readPx - pixel );
			}
		}
	}

	const uint packed = PprReadIntermediate( readPx, vw, vh );
	if( packed == PPR_CLEAR_VALUE )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}

	float2 dWhole, dFract;
	uint dBasis;
	PPR_DecodeOffset( packed, dWhole, dFract, dBasis );
	float2 predictedDist = PPR_FromBasis( dBasis, dWhole + dFract );
	const float predLen = length( predictedDist );
	if( predLen > 1e-4 )
	{
		const float2 predDir = predictedDist / predLen;
		predictedDist -= 2.0 * predDir * dot( predDir, holesOffset );
	}
	else
	{
		predictedDist -= holesOffset;
	}

	const float2 srcCrd = float2( pixel ) + 0.5 - predictedDist;
	if( srcCrd.x < 0.0 || srcCrd.y < 0.0 || srcCrd.x >= g_Ppr.viewSize.x || srcCrd.y >= g_Ppr.viewSize.y )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}

	const int2 srcInt = clamp( int2( floor( srcCrd ) ), int2( 0, 0 ), int2( vw - 1, vh - 1 ) );
	const float hitZ = PprLoadDepth0( srcInt );
	if( !( hitZ > 0.0 ) )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}

	const float3 surfPos = PprUnproject( float3( float2( pixel ) + 0.5, z0 ) );
	const float3 hitWorld = PprUnproject( float3( srcCrd, hitZ ) );

	// Reject self-reflection or below-plane samples caused by quantized offsets or silhouette hole-fill
	{
		const int numPlanes = min( g_Ppr.viewOrigin.z, PPR_MAX_PLANES );
		float bestAbsDist = 2.0;
		float4 bestPlane = float4( 0.0, 0.0, 0.0, 0.0 );
		[loop]
		for( int pi = 0; pi < numPlanes; ++pi )
		{
			const float4 plEq = t_Planes[ pi ].plane;
			const float absDist = abs( dot( plEq.xyz, surfPos ) + plEq.w );
			if( absDist < bestAbsDist )
			{
				bestAbsDist = absDist;
				bestPlane = plEq;
			}
		}
		if( bestAbsDist < 2.0 )
		{
			const float hitPlaneDist = dot( bestPlane.xyz, hitWorld ) + bestPlane.w;
			if( !( hitPlaneDist > 0.05 ) )
			{
				u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
				return;
			}
		}
	}

	// Reproject 3D reflected point into previous frame's color targets ( zero parallax lag on camera turn )
	const float4 prevClip = float4(
		dot( g_Ppr.prevClipFromWorld[0], float4( hitWorld, 1.0 ) ),
		dot( g_Ppr.prevClipFromWorld[1], float4( hitWorld, 1.0 ) ),
		dot( g_Ppr.prevClipFromWorld[2], float4( hitWorld, 1.0 ) ),
		dot( g_Ppr.prevClipFromWorld[3], float4( hitWorld, 1.0 ) ) );
	if( !( prevClip.w > 1e-4 ) )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}
	const float2 prevNorm = float2( prevClip.x / prevClip.w * 0.5 + 0.5, 0.5 - prevClip.y / prevClip.w * 0.5 );
	const float2 prevPx = prevNorm * g_Ppr.prevScale.xy;
	if( !( prevPx.x >= 0.0 && prevPx.y >= 0.0 && prevPx.x <= g_Ppr.prevScale.x && prevPx.y <= g_Ppr.prevScale.y ) )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}

	const float confidence = roughFade * min( PprEdgeFade( srcCrd, g_Ppr.viewSize.xy ), PprEdgeFade( prevPx, g_Ppr.prevScale.xy ) );
	if( !( confidence > 0.0 ) )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}

	// GGX roughness lobe projection -> contact-hardened blend between 1x _pprPrevColor and glossy _ssrColor mips
	const float rayLength = length( hitWorld - surfPos );
	const float alpha = roughness * roughness;
	const float tanHalf = alpha * sqrt( g_Ppr.parms0.z / max( 1.0 - 1.41421356 * alpha * alpha, 0.05 ) );
	const float tanLobe = 2.0 * tanHalf / max( 1.0 - tanHalf * tanHalf, 0.05 );
	const float radiusPixels = rayLength * tanLobe * g_Ppr.parms0.w * ( g_Ppr.prevScale.y * g_Ppr.viewSize.w ) / max( prevClip.w, 1e-3 );
	const float mipBlend = smoothstep( 0.75, 1.75, radiusPixels );
	const float level = clamp( log2( max( 2.0 * radiusPixels, 1.0 ) ) - 1.0, 0.0, g_Ppr.parms1.y );

	const float2 prevUV = clamp( prevPx, float2( 0.5, 0.5 ), g_Ppr.prevScale.xy - 0.5 ) * g_Ppr.prevScale.zw;
	const float2 prevUnfUV = ( clamp( floor( prevPx ), float2( 0.0, 0.0 ), g_Ppr.prevScale.xy - 1.0 ) + 0.5 ) * g_Ppr.prevScale.zw;
	const float3 prevLin = t_PrevColor.SampleLevel( s_LinearClamp, prevUV, 0.0 ).rgb;
	const float3 prevPt = t_PrevColor.SampleLevel( s_PointClamp, prevUnfUV, 0.0 ).rgb;
	const float3 sharpColor = PPR_FixColorBleeding( prevLin, prevPt );

	float3 colour = sharpColor;
	if( mipBlend > 0.0 )
	{
		const float2 qChain = prevNorm * g_Ppr.chain.xy;
		const float3 blurColor = t_Chain.SampleLevel( s_LinearClamp, qChain * g_Ppr.chain.zw, level ).rgb;
		colour = lerp( sharpColor, blurColor, mipBlend );
	}

	// WP-R7 volumetric fog segment attenuation along surfPos -> hitWorld ( when r_ssrFogAttenuate 1 )
	if( froxelFogParms.fogParms.x > 0.0 && froxelFogParms.fogParms.y == 0.0 )
	{
		const float2 hitUV = saturate( srcCrd * g_Ppr.viewSize.zw );
		const float4 fogHit = FroxelFogSample( hitUV, FroxelFogViewDepth( hitZ ) );

		float3 segInScatter = float3( 0.0, 0.0, 0.0 );
		float segT = 1.0;

		const float4 c0 = PprClip( surfPos );
		const float4 c1 = PprClip( hitWorld );
		const float invStoreScale = froxelFogParms.boundsParms.z;
		if( c0.w > 1e-3 && c1.w > 1e-3 && rayLength > 1e-3 && invStoreScale > 0.0 )
		{
			const bool bounded = froxelFogParms.boundsParms.x > 0.0;
			static const int PPR_FOG_STEPS = 8;
			const float ds = rayLength / float( PPR_FOG_STEPS );
			[unroll]
			for( int stepIdx = 0; stepIdx < PPR_FOG_STEPS; ++stepIdx )
			{
				const float u = ( float( stepIdx ) + 0.5 ) / float( PPR_FOG_STEPS );
				const float4 c = lerp( c0, c1, u );
				const float viewDepth = c.w;
				const float s = FroxelSliceOfWarped( viewDepth, froxelFogParms.depthParms.x, froxelFogParms.depthParms.y, froxelFogParms.warpParms, froxelFogParms.warpSeg );
				if( s < froxelFogParms.volumeParms.z )
				{
					const float2 uv = float2( 0.5 + 0.5 * c.x / viewDepth, 0.5 - 0.5 * c.y / viewDepth );
					if( !bounded || ( all( uv >= froxelFogParms.boundsRect.xy ) && all( uv <= froxelFogParms.boundsRect.zw ) && s >= froxelFogParms.boundsParms.y ) )
					{
						const float3 uvw = float3( min( saturate( uv ) * froxelFogParms.volumeParms.xy, froxelFogParms.reserved.zw ), s * froxelFogParms.volumeParms.w );
						const float4 raw = t_FroxelResolved.SampleLevel( s_FroxelLinearClamp, uvw, 0.0 );
						const float sigmaT = max( raw.a, 0.0 ) * invStoreScale;
						const float3 scatter = max( raw.rgb, 0.0 ) * invStoreScale;
						const float tau = sigmaT * ds;
						const float slabT = exp( -tau );
						const float slabW = ( tau > 1e-2 ) ? ( 1.0 - slabT ) / max( sigmaT, 1e-7 ) : ds * ( 1.0 - tau * ( 0.5 - tau / 6.0 ) );
						segInScatter += segT * scatter * slabW;
						segT *= slabT;
					}
				}
			}
		}

		const float hitT = max( fogHit.a, 0.05 );
		const float effLevel = level * mipBlend;
		const float maxGain = lerp( 4.0, 1.0, saturate( effLevel * 0.5 ) );
		const float unfogScale = min( segT / hitT, maxGain );
		colour = segInScatter + max( colour - fogHit.rgb, 0.0 ) * unfogScale;
	}

	const float4 result = float4( colour * confidence, confidence );
	u_Out[ outCoord ] = ( all( result >= 0.0 ) && all( result <= 65504.0 ) ) ? result : float4( 0.0, 0.0, 0.0, 0.0 );
#endif
}
