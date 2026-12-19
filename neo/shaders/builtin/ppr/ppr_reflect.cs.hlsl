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
	float4	parms1;				// x = edgeFade ( 0.05 ), y = maxMip ( 5 ), z = holeFeatherWidth ( PASS 0 ) / debugMode ( PASS 1 ), w = maxExtentMargin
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
Texture2D<float>				t_DepthPyr		: register( t6 );
Texture2D<float>				t_PrevDepthPyr	: register( t7 );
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

float PprLoadDepth0Safe( int2 pixel, int2 viewDim )
{
	return PprLoadDepth0( clamp( pixel, int2( 0, 0 ), viewDim - 1 ) );
}

#if PASS == 0
groupshared uint gs_AnyPpr;
groupshared uint gs_AnyHole;
groupshared uint gs_HoleRow[20];
groupshared uint gs_HoleRowB[20];

float PprDepthPyrQuadMax( float2 srcCrd, int mip, int2 viewDim )
{
	const int m = clamp( mip, 0, int( g_Ppr.parms1.y ) );
	const uint sh = uint( m + 1 );
	const float scale = float( 1u << sh );
	const int2 maxCell = max( int2( 0, 0 ), ( viewDim - 1 ) >> sh );
	const int2 c00 = int2( floor( srcCrd / scale - 0.5 ) );
	float zMax = 0.0;
	[unroll]
	for( int qy = 0; qy < 2; ++qy )
	{
		[unroll]
		for( int qx = 0; qx < 2; ++qx )
		{
			const int2 cell = clamp( c00 + int2( qx, qy ), int2( 0, 0 ), maxCell );
			zMax = max( zMax, t_DepthPyr.Load( int3( cell, m ) ) );
		}
	}
	return zMax;
}

float PprPrevDepthPyrQuadMax( float2 prevCrd, int mip, int2 prevDim )
{
	const int m = clamp( mip, 0, int( g_Ppr.parms1.y ) );
	const uint sh = uint( m + 1 );
	const float scale = float( 1u << sh );
	const int2 maxCell = max( int2( 0, 0 ), ( prevDim - 1 ) >> sh );
	const int2 c00 = int2( floor( prevCrd / scale - 0.5 ) );
	float zMax = 0.0;
	[unroll]
	for( int qy = 0; qy < 2; ++qy )
	{
		[unroll]
		for( int qx = 0; qx < 2; ++qx )
		{
			const int2 cell = clamp( c00 + int2( qx, qy ), int2( 0, 0 ), maxCell );
			zMax = max( zMax, t_PrevDepthPyr.Load( int3( cell, m ) ) );
		}
	}
	return zMax;
}

float3 PprSampleSharpSafe( float2 prevPx, float prevExpZ, out bool sharpValid )
{
	const int2 p00 = int2( floor( prevPx - 0.5 ) );
	const float2 pf = ( prevPx - 0.5 ) - float2( p00 );
	const int2 maxPrev = max( int2( 0, 0 ), int2( g_Ppr.prevScale.xy ) - 1 );
	const int2 nearIdx = int2( ( pf.x >= 0.5 ) ? 1 : 0, ( pf.y >= 0.5 ) ? 1 : 0 );

	bool quadClean = true;
	float3 sumC = float3( 0.0, 0.0, 0.0 );
	float sumW = 0.0;
	float3 prevPt = float3( 0.0, 0.0, 0.0 );
	[unroll]
	for( int qy = 0; qy < 2; ++qy )
	{
		[unroll]
		for( int qx = 0; qx < 2; ++qx )
		{
			const int2 pTap = p00 + int2( qx, qy );
			const float wx = ( qx == 0 ) ? ( 1.0 - pf.x ) : pf.x;
			const float wy = ( qy == 0 ) ? ( 1.0 - pf.y ) : pf.y;
			const float wb = max( wx * wy, 1e-4 );
			const int2 clampedTap = clamp( pTap, int2( 0, 0 ), maxPrev );
			const float4 tap4 = t_PrevColor.Load( int3( clampedTap, 0 ) );
			if( qx == nearIdx.x && qy == nearIdx.y )
			{
				prevPt = tap4.rgb;
			}
			if( ( tap4.a > 0.0 ) && ( tap4.a <= prevExpZ * 1.15 ) && ( tap4.a >= prevExpZ * 0.65 ) )
			{
				sumC += tap4.rgb * wb;
				sumW += wb;
			}
			else
			{
				quadClean = false;
			}
		}
	}

	if( quadClean )
	{
		sharpValid = true;
		return PPR_FixColorBleeding( sumC / sumW, prevPt );
	}
	if( sumW > 1e-4 )
	{
		sharpValid = true;
		return sumC / sumW;
	}
	sharpValid = false;
	return float3( 0.0, 0.0, 0.0 );
}

float3 PprSampleChainSafe( float2 srcCrd, float hitZ, int2 srcInt, float2 prevPx, float2 prevNorm, float prevExpZ, float3 sharpColor, float radiusPixels, float horizScale, float level, int2 viewDim )
{
	const float zL = PprLoadDepth0Safe( srcInt + int2( -1,  0 ), viewDim );
	const float zR = PprLoadDepth0Safe( srcInt + int2(  1,  0 ), viewDim );
	const float zU = PprLoadDepth0Safe( srcInt + int2(  0, -1 ), viewDim );
	const float zD = PprLoadDepth0Safe( srcInt + int2(  0,  1 ), viewDim );
	float dzdx = 0.0;
	if( zL > 0.0 && zR > 0.0 )
	{
		dzdx = ( abs( zR - hitZ ) < abs( hitZ - zL ) ) ? ( zR - hitZ ) : ( hitZ - zL );
	}
	else if( zR > 0.0 ) { dzdx = zR - hitZ; }
	else if( zL > 0.0 ) { dzdx = hitZ - zL; }
	float dzdy = 0.0;
	if( zU > 0.0 && zD > 0.0 )
	{
		dzdy = ( abs( zD - hitZ ) < abs( hitZ - zU ) ) ? ( zD - hitZ ) : ( hitZ - zU );
	}
	else if( zD > 0.0 ) { dzdy = zD - hitZ; }
	else if( zU > 0.0 ) { dzdy = hitZ - zU; }
	const float maxSlope = 0.05 * hitZ;
	dzdx = clamp( dzdx, -maxSlope, maxSlope );
	dzdy = clamp( dzdy, -maxSlope, maxSlope );
	const float slopeSum = abs( dzdx ) + abs( dzdy );

	const float diskRadius = clamp( 1.5 * radiusPixels, 1.5, 48.0 );
	const int mCheck = clamp( int( ceil( level ) ), 0, int( g_Ppr.parms1.y ) );
	const float pyrFootprint = float( 1u << uint( mCheck + 1 ) );
	const float zExpPyrMax = min( hitZ + slopeSum * pyrFootprint, hitZ * 1.35 );

	const float2 prevPerSrc = g_Ppr.prevScale.xy * g_Ppr.viewSize.zw;
	const int2 maxPrev = max( int2( 0, 0 ), int2( g_Ppr.prevScale.xy ) - 1 );
	const int2 prevDim = max( int2( 1, 1 ), int2( g_Ppr.chain.xy ) );
	const float2 qChainBase = prevNorm * g_Ppr.chain.xy;
	const float prevZScale = prevExpZ / max( hitZ, 1e-6 );
	const float prevSlopeSum = slopeSum * prevZScale;
	const int2 maxPrevCell0 = max( int2( 0, 0 ), ( prevDim - 1 ) >> 1u );
	const float2 chainPerSrc = g_Ppr.chain.xy * g_Ppr.viewSize.zw;

	bool fastChainOk = ( PprDepthPyrQuadMax( srcCrd, mCheck, viewDim ) <= zExpPyrMax * 1.15 );
	if( fastChainOk )
	{
		const float zc0 = PprLoadDepth0Safe( int2( floor( srcCrd + float2(  diskRadius * horizScale, 0.0 ) ) ), viewDim );
		const float zc1 = PprLoadDepth0Safe( int2( floor( srcCrd + float2( -diskRadius * horizScale, 0.0 ) ) ), viewDim );
		const float zc2 = PprLoadDepth0Safe( int2( floor( srcCrd + float2( 0.0,  diskRadius ) ) ), viewDim );
		const float zc3 = PprLoadDepth0Safe( int2( floor( srcCrd + float2( 0.0, -diskRadius ) ) ), viewDim );
		const float minCardZ = min( min( zc0, zc1 ), min( zc2, zc3 ) );
		const float maxCardZ = max( max( zc0, zc1 ), max( zc2, zc3 ) );
		const float zExpDiskMin = max( hitZ - slopeSum * diskRadius, hitZ * 0.65 );
		const float zExpDiskMax = min( hitZ + slopeSum * diskRadius, hitZ * 1.35 );
		fastChainOk = ( minCardZ > 0.0 ) && ( minCardZ >= zExpDiskMin * 0.85 ) && ( maxCardZ <= zExpDiskMax * 1.15 );
	}
	if( fastChainOk )
	{
		const float prevZPyrMax = PprPrevDepthPyrQuadMax( qChainBase, mCheck, prevDim );
		const float prevExpPyrMax = min( prevExpZ + prevSlopeSum * pyrFootprint, prevExpZ * 1.35 );
		fastChainOk = ( prevZPyrMax <= prevExpPyrMax * 1.15 );
	}
	if( fastChainOk )
	{
		const float prevZCenter = t_PrevDepthPyr.Load( int3( clamp( int2( floor( qChainBase * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 ), 0 ) );
		const float2 prevDiskR = diskRadius * chainPerSrc * float2( horizScale, 1.0 );
		const float pz0 = t_PrevDepthPyr.Load( int3( clamp( int2( floor( ( qChainBase + float2(  prevDiskR.x, 0.0 ) ) * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 ), 0 ) );
		const float pz1 = t_PrevDepthPyr.Load( int3( clamp( int2( floor( ( qChainBase + float2( -prevDiskR.x, 0.0 ) ) * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 ), 0 ) );
		const float pz2 = t_PrevDepthPyr.Load( int3( clamp( int2( floor( ( qChainBase + float2( 0.0,  prevDiskR.y ) ) * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 ), 0 ) );
		const float pz3 = t_PrevDepthPyr.Load( int3( clamp( int2( floor( ( qChainBase + float2( 0.0, -prevDiskR.y ) ) * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 ), 0 ) );
		const float minPrevZ = min( min( prevZCenter, pz0 ), min( min( pz1, pz2 ), pz3 ) );
		const float maxPrevZ = max( max( prevZCenter, pz0 ), max( max( pz1, pz2 ), pz3 ) );
		fastChainOk = ( minPrevZ > 0.0 ) && ( minPrevZ >= prevExpZ * 0.65 ) && ( maxPrevZ <= prevExpZ * 1.15 );
	}
	if( fastChainOk )
	{
		return t_Chain.SampleLevel( s_LinearClamp, qChainBase * g_Ppr.chain.zw, level ).rgb;
	}

	const float subLevel = max( level - 1.8, 0.0 );
	const int subMip = clamp( int( ceil( subLevel ) ), 0, int( g_Ppr.parms1.y ) );
	const float subFootprint = float( 1u << uint( subMip + 1 ) );
	const uint subSh = uint( subMip + 1 );
	const int2 maxSubCell = max( int2( 0, 0 ), ( prevDim - 1 ) >> subSh );

	float3 sumC = float3( 0.0, 0.0, 0.0 );
	float sumW = 0.0;
	// Precomputed 8-tap Vogel disk (xy = cos/sin(k * goldenAngle) * sqrt((k + 0.5) / 8), z = exp(-2 * (k + 0.5) / 8))
	static const float3 kVogel8[8] = {
		float3(  0.25000000,  0.00000000,  0.88249690 ),
		float3( -0.31929009,  0.29249588,  0.68728928 ),
		float3(  0.04887247, -0.55687654,  0.53526143 ),
		float3(  0.40244448,  0.52491756,  0.41686202 ),
		float3( -0.73853511, -0.13063646,  0.32465247 ),
		float3(  0.69960493, -0.44503139,  0.25283960 ),
		float3( -0.23400416,  0.87048380,  0.19691168 ),
		float3( -0.44627131, -0.85926825,  0.15335497 )
	};
	[loop]
	for( int k = 0; k < 8; ++k )
	{
		const float3 tap = kVogel8[k];
		const float2 off = float2( tap.x * horizScale, tap.y ) * diskRadius;
		const float2 srcTap = srcCrd + off;
		if( srcTap.x < 0.0 || srcTap.y < 0.0 || srcTap.x >= g_Ppr.viewSize.x || srcTap.y >= g_Ppr.viewSize.y )
		{
			continue;
		}
		const float2 prevTap = prevPx + off * prevPerSrc;
		if( prevTap.x < 0.0 || prevTap.y < 0.0 || prevTap.x >= g_Ppr.prevScale.x || prevTap.y >= g_Ppr.prevScale.y )
		{
			continue;
		}
		const float zExp = clamp( hitZ + dzdx * off.x + dzdy * off.y, hitZ * 0.5, hitZ * 1.5 );
		const float zTap = PprLoadDepth0Safe( int2( floor( srcTap ) ), viewDim );
		if( !( zTap > 0.0 ) || zTap > zExp * 1.15 || zTap < zExp * 0.65 )
		{
			continue;
		}
		const int2 clampedTap = clamp( int2( floor( prevTap ) ), int2( 0, 0 ), maxPrev );
		const float4 tap4 = t_PrevColor.Load( int3( clampedTap, 0 ) );
		const float prevExpTapZ = prevExpZ * ( zTap / max( hitZ, 1e-6 ) );
		if( !( tap4.a > 0.0 ) || tap4.a > prevExpTapZ * 1.15 || tap4.a < prevExpTapZ * 0.65 )
		{
			continue;
		}

		float3 cTap;
		const float2 qTap = qChainBase + off * chainPerSrc;
		const float2 tapChainUV = clamp( qTap, float2( 0.5, 0.5 ), g_Ppr.chain.xy - 0.5 ) * g_Ppr.chain.zw;
		const int2 subCell = clamp( int2( floor( qTap ) ) >> subSh, int2( 0, 0 ), maxSubCell );
		const int2 cell0 = clamp( int2( floor( qTap * 0.5 ) ), int2( 0, 0 ), maxPrevCell0 );
		if( subLevel >= 0.5 && t_PrevDepthPyr.Load( int3( subCell, subMip ) ) <= min( prevExpTapZ + prevSlopeSum * subFootprint, prevExpTapZ * 1.35 ) * 1.15 )
		{
			cTap = t_Chain.SampleLevel( s_LinearClamp, tapChainUV, subLevel ).rgb;
		}
		else if( t_PrevDepthPyr.Load( int3( cell0, 0 ) ) <= min( prevExpTapZ + prevSlopeSum * 2.0, prevExpTapZ * 1.25 ) * 1.15 )
		{
			cTap = t_Chain.SampleLevel( s_LinearClamp, tapChainUV, 0.0 ).rgb;
		}
		else
		{
			cTap = tap4.rgb;
		}

		const float w = tap.z;
		sumC += cTap * w;
		sumW += w;
	}
	return ( sumW > 1e-4 ) ? ( sumC / sumW ) : sharpColor;
}
#endif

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
	const float edgeFrac = ( g_Ppr.parms1.z > 0.0 ) ? min( g_Ppr.parms1.x, 0.015 ) : g_Ppr.parms1.x;
	const float border = max( edgeFrac * size.y, 1e-3 );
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
	if( !( t_Normals.Load( int3( g_Ppr.viewOrigin.xy + c, 0 ) ).a >= 1.75 ) )
	{
		return PPR_CLEAR_VALUE;
	}
	return t_Intermediate.Load( ( uint( c.x ) + uint( c.y ) * uint( vw ) ) * 4u );
}

[numthreads( 8, 8, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex )
{
	const int2 pixel = int2( dispatchId.xy );
	const int vw = int( g_Ppr.viewSize.x );
	const int vh = int( g_Ppr.viewSize.y );
	const int2 outCoord = g_Ppr.viewOrigin.xy + pixel;

#if PASS == 1
	if( pixel.x >= vw || pixel.y >= vh )
	{
		return;
	}
	const int mode = int( g_Ppr.parms1.z + 0.5 );
	const bool hasOpaque = ( g_Ppr.viewOrigin.w != 0 );
	const float4 nr = hasOpaque ? t_Normals.Load( int3( outCoord, 0 ) ) : float4( 0.0, 0.0, 0.0, 0.0 );
	float3 dbg = float3( 0.02, 0.02, 0.05 );
	if( mode == 1 )
	{
		const bool isPpr = hasOpaque && ( nr.a >= 1.75 );
		if( isPpr )
		{
			const float r = max( nr.a - 2.0, 0.0 );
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
			else if( nr.a >= 1.75 )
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
	const bool inView = ( pixel.x < vw && pixel.y < vh );
	const int2 viewDim = int2( vw, vh );
	float4 nr = float4( 0.0, 0.0, 0.0, 0.0 );
	float z0 = 0.0;
	float roughness = 1.0;
	float roughFade = 0.0;
	bool isPprThread = false;
	if( inView )
	{
		nr = t_Normals.Load( int3( outCoord, 0 ) );
		if( nr.a >= 1.75 )
		{
			roughness = max( nr.a - 2.0, 0.0 );
			const float cutoff = g_Ppr.parms0.x;
			const float fadeWidth = max( g_Ppr.parms0.y, 1e-4 );
			roughFade = 1.0 - smoothstep( max( cutoff - fadeWidth, 0.0 ), cutoff, roughness );
			z0 = PprLoadDepth0( pixel );
			isPprThread = ( g_Ppr.viewOrigin.w != 0 ) && ( roughness < cutoff ) && ( roughFade > 0.0 ) && ( z0 > 0.0 );
			if( !isPprThread )
			{
				u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
			}
		}
	}

	if( groupIndex < 20u )
	{
		gs_HoleRow[ groupIndex ] = 0u;
	}
	if( groupIndex == 0u )
	{
		gs_AnyPpr = 0u;
		gs_AnyHole = 0u;
	}
	GroupMemoryBarrierWithGroupSync();

	if( isPprThread )
	{
		InterlockedOr( gs_AnyPpr, 1u );
	}
	GroupMemoryBarrierWithGroupSync();

	if( gs_AnyPpr == 0u )
	{
		return;
	}

	if( g_Ppr.parms1.z > 0.0 )
	{
		const int2 tileBase = int2( groupId.xy ) * 8 - 6;
		for( uint k = groupIndex; k < 400u; k += 64u )
		{
			const int ty = int( k / 20u );
			const int tx = int( k - uint( ty ) * 20u );
			const int2 p = tileBase + int2( tx, ty );
			if( p.x >= 0 && p.y >= 0 && p.x < vw && p.y < vh )
			{
				if( PprReadIntermediate( p, vw, vh ) == PPR_CLEAR_VALUE
						&& t_Normals.Load( int3( g_Ppr.viewOrigin.xy + p, 0 ) ).a >= 1.75 )
				{
					InterlockedOr( gs_HoleRow[ ty ], 1u << uint( tx ) );
					InterlockedOr( gs_AnyHole, 1u );
				}
			}
		}
		GroupMemoryBarrierWithGroupSync();

		if( gs_AnyHole != 0u )
		{
			// Morphological 2x2 opening: keeps only genuine >= 2x2 macro disocclusion holes,
			// filtering out 1-px horizontal, vertical, and curved diagonal PPR scatter moire cracks.
			if( groupIndex < 20u )
			{
				const uint raw = gs_HoleRow[ groupIndex ];
				gs_HoleRowB[ groupIndex ] = raw & ( raw >> 1u );
			}
			GroupMemoryBarrierWithGroupSync();

			if( groupIndex < 20u )
			{
				const uint cur = gs_HoleRowB[ groupIndex ];
				uint sq = 0u;
				if( groupIndex > 0u )
				{
					sq |= ( cur & gs_HoleRowB[ groupIndex - 1u ] );
				}
				if( groupIndex < 19u )
				{
					sq |= ( cur & gs_HoleRowB[ groupIndex + 1u ] );
				}
				gs_HoleRow[ groupIndex ] = sq | ( sq << 1u );
			}
			GroupMemoryBarrierWithGroupSync();
		}
	}

	if( !isPprThread )
	{
		return;
	}

	uint minD2 = 256u;
	if( g_Ppr.parms1.z > 0.0 && gs_AnyHole != 0u )
	{
		[unroll]
		for( int dy = -5; dy <= 5; ++dy )
		{
			const uint win = ( gs_HoleRow[ int( groupThreadId.y ) + 6 + dy ] >> ( groupThreadId.x + 1u ) ) & 0x7FFu;
			if( win == 0u )
			{
				continue;
			}
			const uint dy2 = uint( dy * dy );
			if( ( win & 32u ) != 0u )
			{
				minD2 = min( minD2, dy2 );
			}
			else
			{
				const uint rBits = ( win >> 6u ) & 0x1Fu;
				if( rBits != 0u )
				{
					const uint dx = 1u + firstbitlow( rBits );
					minD2 = min( minD2, dy2 + dx * dx );
				}
				const uint lBits = win & 0x1Fu;
				if( lBits != 0u )
				{
					const uint dx = 5u - firstbithigh( lBits );
					minD2 = min( minD2, dy2 + dx * dx );
				}
			}
		}
		if( minD2 == 1u )
		{
			const uint rUp  = ( gs_HoleRow[ int( groupThreadId.y ) + 5 ] >> ( groupThreadId.x + 1u ) ) & 0x7FFu;
			const uint rMid = ( gs_HoleRow[ int( groupThreadId.y ) + 6 ] >> ( groupThreadId.x + 1u ) ) & 0x7FFu;
			const uint rDn  = ( gs_HoleRow[ int( groupThreadId.y ) + 7 ] >> ( groupThreadId.x + 1u ) ) & 0x7FFu;
			const bool sandV = ( ( rUp & 32u ) != 0u ) && ( ( rDn & 32u ) != 0u );
			const bool sandH = ( ( rMid & 16u ) != 0u ) && ( ( rMid & 64u ) != 0u );
			if( sandV || sandH )
			{
				minD2 = 0u;
			}
		}
		if( minD2 == 0u )
		{
			u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
			return;
		}
	}

	// 4-neighbor hole fill (preventing 1-px foreground silhouette dilation)
	int2 readPx = pixel;
	float2 holesOffset = float2( 0.0, 0.0 );
	const uint v0 = PprReadIntermediate( pixel, vw, vh );
	uint packed = v0;
	{
		static const int2 holeOffsets[5] = { int2( 1, 0 ), int2( 0, 1 ), int2( 1, 1 ), int2( -1, 0 ), int2( 0, -1 ) };
		const uint v1 = PprReadPprNeighbor( pixel + holeOffsets[0], vw, vh );
		const uint v2 = PprReadPprNeighbor( pixel + holeOffsets[1], vw, vh );
		const uint v3 = PprReadPprNeighbor( pixel + holeOffsets[2], vw, vh );
		const uint v4 = PprReadPprNeighbor( pixel + holeOffsets[3], vw, vh );
		const uint vUp = PprReadPprNeighbor( pixel + holeOffsets[4], vw, vh );
		const uint minv = min( min( min( v0, v1 ), min( v2, v3 ) ), min( v4, vUp ) );
		if( minv != PPR_CLEAR_VALUE )
		{
			bool allowHoleFill = ( v0 == PPR_CLEAR_VALUE );
			if( !allowHoleFill && minv != v0 )
			{
				float2 w0, f0;
				uint b0;
				PPR_DecodeOffset( v0, w0, f0, b0 );
				const float2 off0 = PPR_FromBasis( b0, w0 + f0 );
				const uint axialV[4] = { v1, v4, v2, vUp };
				bool axialJump[4] = { false, false, false, false };
				int jumpCount = 0;
				[unroll]
				for( int ni = 0; ni < 4; ++ni )
				{
					const uint vn = axialV[ ni ];
					if( vn != PPR_CLEAR_VALUE && vn < v0 )
					{
						float2 wn, fn;
						uint bn;
						PPR_DecodeOffset( vn, wn, fn, bn );
						const float2 diff = off0 - PPR_FromBasis( bn, wn + fn );
						if( dot( diff, diff ) > 36.0 )
						{
							axialJump[ ni ] = true;
							jumpCount++;
						}
					}
				}
				allowHoleFill = ( axialJump[0] && axialJump[1] ) || ( axialJump[2] && axialJump[3] ) || ( jumpCount >= 2 );
			}
			if( allowHoleFill )
			{
				if( minv == v1 ) readPx = pixel + holeOffsets[0];
				else if( minv == v2 ) readPx = pixel + holeOffsets[1];
				else if( minv == v3 ) readPx = pixel + holeOffsets[2];
				else if( minv == v4 ) readPx = pixel + holeOffsets[3];
				else if( minv == vUp ) readPx = pixel + holeOffsets[4];
				readPx = clamp( readPx, int2( 0, 0 ), int2( vw - 1, vh - 1 ) );
				holesOffset = float2( readPx - pixel );
				packed = minv;
			}
		}
	}

	if( packed == PPR_CLEAR_VALUE )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}

	float2 dWhole, dFract;
	uint dBasis;
	PPR_DecodeOffset( packed, dWhole, dFract, dBasis );
	const float2 offDecoded = PPR_FromBasis( dBasis, dWhole + dFract );
	float2 predictedDist = offDecoded;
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
	if( readPx.x != pixel.x || readPx.y != pixel.y )
	{
		const float2 srcCrdNb = float2( readPx ) + 0.5 - offDecoded;
		if( srcCrdNb.x < 0.0 || srcCrdNb.y < 0.0 || srcCrdNb.x >= g_Ppr.viewSize.x || srcCrdNb.y >= g_Ppr.viewSize.y )
		{
			u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
			return;
		}
		const float zNb = PprLoadDepth0Safe( int2( floor( srcCrdNb ) ), viewDim );
		if( !( zNb > 0.0 ) || hitZ > zNb * 1.25 || hitZ < zNb * 0.75 )
		{
			u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
			return;
		}
	}

	const float3 surfPos = PprUnproject( float3( float2( pixel ) + 0.5, z0 ) );
	const float3 hitWorld = PprUnproject( float3( srcCrd, hitZ ) );

	// Reject self-reflection or below-plane samples caused by quantized offsets or silhouette hole-fill
	float bestAbsDist = 2.0;
	float4 bestPlane = float4( 0.0, 0.0, 0.0, 0.0 );
	{
		const int numPlanes = min( g_Ppr.viewOrigin.z, PPR_MAX_PLANES );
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

	// Reject background wall samples whose reflected ray intersects a foreground occluder's thickness (world units)
	if( g_Ppr.parms1.z > 0.0 )
	{
		const float2 segStart = float2( pixel ) + 0.5;
		const float2 segDelta = srcCrd - segStart;
		const float segLen2 = dot( segDelta, segDelta );
		if( segLen2 > 256.0 )
		{
			const int2 maxCell1 = max( int2( 0, 0 ), ( viewDim - 1 ) >> 2u );
			const int numTaps = clamp( int( sqrt( segLen2 ) * 0.02 ), 3, 7 );
			const float uStep = 0.79 / float( max( numTaps - 1, 1 ) );
			for( int si = 0; si < numTaps; ++si )
			{
				const float u = 0.12 + uStep * float( si );
				if( u * u * segLen2 < 64.0 )
				{
					continue;
				}
				const float2 pSeg = segStart + segDelta * u;
				const int2 cell1 = clamp( int2( floor( pSeg ) ) >> 2, int2( 0, 0 ), maxCell1 );
				const float occZ = t_DepthPyr.Load( int3( cell1, 1 ) );
				const float rayZ = lerp( z0, hitZ, u );
				if( !( occZ > rayZ * 1.015 ) )
				{
					continue;
				}
				const float dOcc = g_Ppr.eye.w / max( occZ, 1e-20 );
				const float dRay = g_Ppr.eye.w / max( rayZ, 1e-20 );
				const float behind = dRay - dOcc;
				if( behind > max( 3.0, dOcc * 0.015 ) && behind < 66.0 )
				{
					const float occZ0 = PprLoadDepth0Safe( int2( floor( pSeg ) ), viewDim );
					if( occZ0 > rayZ * 1.015 )
					{
						const float dOcc0 = g_Ppr.eye.w / max( occZ0, 1e-20 );
						const float behind0 = dRay - dOcc0;
						if( behind0 > max( 3.0, dOcc0 * 0.015 ) && behind0 < 66.0 )
						{
							u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
							return;
						}
					}
				}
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
	const float prevExpZ = prevClip.z / prevClip.w;
	if( !( prevExpZ > 0.0 ) )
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

	float feather = 1.0;
	if( g_Ppr.parms1.z > 0.0 && minD2 <= 25u )
	{
		const float dHole = sqrt( float( minD2 ) );
		feather = smoothstep( 0.0, g_Ppr.parms1.z, dHole );
		if( !( feather > 0.0 ) )
		{
			u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
			return;
		}
	}

	const float confidence = feather * roughFade * min( PprEdgeFade( srcCrd, g_Ppr.viewSize.xy ), PprEdgeFade( prevPx, g_Ppr.prevScale.xy ) );
	if( !( confidence > 0.0 ) )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}

	// GGX roughness lobe projection -> depth-rejected contact-hardened blend between 1x _pprPrevColor and glossy _ssrColor mips
	const float rayLength = length( hitWorld - surfPos );
	const float alpha = roughness * roughness;
	const float tanHalf = alpha * sqrt( g_Ppr.parms0.z / max( 1.0 - 1.41421356 * alpha * alpha, 0.05 ) );
	const float tanLobe = 2.0 * tanHalf / max( 1.0 - tanHalf * tanHalf, 0.05 );
	const float radiusPixels = rayLength * tanLobe * g_Ppr.parms0.w * ( g_Ppr.prevScale.y * g_Ppr.viewSize.w ) / max( prevClip.w, 1e-3 );
	const float ndotv = ( bestAbsDist < 2.0 ) ? saturate( dot( bestPlane.xyz, normalize( g_Ppr.eye.xyz - surfPos ) ) ) : 1.0;
	const float horizScale = lerp( ndotv, 1.0, 0.25 );
	const float horizRadius = radiusPixels * horizScale;
	const float mipBlend = smoothstep( 0.75, 1.75, radiusPixels );
	const float level = clamp( log2( max( 2.0 * horizRadius, 1.0 ) ) - 1.0, 0.0, g_Ppr.parms1.y );

	bool sharpValid = false;
	const float3 sharpColor = PprSampleSharpSafe( prevPx, prevExpZ, sharpValid );
	if( !sharpValid )
	{
		u_Out[ outCoord ] = float4( 0.0, 0.0, 0.0, 0.0 );
		return;
	}

	float3 colour = sharpColor;
	if( mipBlend > 0.0 )
	{
		const float3 blurColor = PprSampleChainSafe( srcCrd, hitZ, srcInt, prevPx, prevNorm, prevExpZ, sharpColor, radiusPixels, horizScale, level, viewDim );
		colour = lerp( sharpColor, blurColor, mipBlend );
	}

	// WP-R7 volumetric fog segment attenuation along surfPos -> hitWorld ( when r_ssrFogAttenuate 1 )
	if( froxelFogParms.fogParms.x > 0.0 && froxelFogParms.boundsParms.w > 0.0 && froxelFogParms.fogParms.y == 0.0 )
	{
		float3 segInScatter = float3( 0.0, 0.0, 0.0 );
		float segT = 1.0;
		const int fogSteps = ( rayLength < 96.0 ) ? 2 : ( ( rayLength < 224.0 ) ? 3 : 4 );
		FroxelMarchReflectedSegment( t_FroxelResolved, surfPos, hitWorld, fogSteps, segInScatter, segT );

		if( froxelFogParms.boundsParms.w > 1.5 )
		{
			colour = segInScatter + colour * segT;
		}
		else
		{
			const float2 hitUV = saturate( srcCrd * g_Ppr.viewSize.zw );
			const float4 fogHit = FroxelFogSample( hitUV, FroxelFogViewDepth( hitZ ) );
			const float hitT = max( fogHit.a, 0.02 );
			const float maxGain = 12.0;
			const float unfogScale = min( segT / hitT, maxGain );
			colour = segInScatter + max( colour - fogHit.rgb, 0.0 ) * unfogScale;
		}
	}

	const float4 result = float4( colour * confidence, confidence );
	u_Out[ outCoord ] = ( all( result >= 0.0 ) && all( result <= 65504.0 ) ) ? result : float4( 0.0, 0.0, 0.0, 0.0 );
#endif
}
