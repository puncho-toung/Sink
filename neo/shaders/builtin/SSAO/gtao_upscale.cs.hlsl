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

// gtao_upscale.cs.hlsl - GTAO's term from quarter resolution ( one value a block of four pixels, searched at the block's
// farthest pixel ) back to every pixel ( GtaoPass.h ). Arithmetic of this file, no library; the kernel's shape follows the published FidelityFX
// Super Resolution 1.0 upscaler ( EASU, AMD, MIT ): twelve taps
//       b c
//     e f g h
//     i j k l
//       n o
// under a Lanczos-like window that is turned along the term's local gradient and stretched along an edge, with the result
// held inside the range of the four nearest taps. Added here: every tap is also weighted by how well its distance agrees
// with the pixel's own ( level 0 ), so the term of a wall does not bleed onto the thing in front of it; where no tap
// agrees, the tap nearest in distance is taken. Without GTAO_FLAG_LANCZOS only the four nearest taps are used, by their
// bilinear weights and the same agreement.

#include "vulkan.hlsli"
#include "builtin/SSAO/gtao.inc.hlsl"

// *INDENT-OFF*
Texture2D<float4>	t_Low		: register( t0 );	// r the term at quarter resolution, stored / fadeParms.w
Texture2D<float>	t_LowDepth	: register( t1 );	// _gtaoShade: the distance each low value was searched at
Texture2D<float>	t_Depth		: register( t2 );	// depth level 0
SamplerState		s_Point		: register( s0 );
#if GTAO_BENT_NORMAL
VK_IMAGE_FORMAT( "rgba8" ) RWTexture2D<float4>	u_Out	: register( u0 );
#else
VK_IMAGE_FORMAT( "r8" ) RWTexture2D<float>	u_Out	: register( u0 );
#endif
// *INDENT-ON*

// EASU's direction and length from one '+' of five values ( a above, b left, c centre, d right, e below ), by the
// bilinear weight of its centre
void GtaoEdgeSet( inout float2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE )
{
	const float dc = lD - lC;
	const float cb = lC - lB;
	float lenX = max( abs( dc ), abs( cb ) );
	lenX = 1.0 / max( lenX, 1e-5 );
	const float dirX = lD - lB;
	dir.x += dirX * w;
	lenX = saturate( abs( dirX ) * lenX );
	lenX *= lenX;
	len += lenX * w;

	const float ec = lE - lC;
	const float ca = lC - lA;
	float lenY = max( abs( ec ), abs( ca ) );
	lenY = 1.0 / max( lenY, 1e-5 );
	const float dirY = lE - lA;
	dir.y += dirY * w;
	lenY = saturate( abs( dirY ) * lenY );
	lenY *= lenY;
	len += lenY * w;
}

// one tap under the turned, stretched window
void GtaoTap( inout float sum, inout float sumWeight, float2 offset, float2 dir, float2 len2, float lob, float clp, float value, float agreement )
{
	float2 v;
	v.x = ( offset.x * dir.x ) + ( offset.y * dir.y );
	v.y = ( offset.x * -dir.y ) + ( offset.y * dir.x );
	v *= len2;
	const float d2 = min( v.x * v.x + v.y * v.y, clp );
	float wB = 2.0 / 5.0 * d2 - 1.0;
	float wA = lob * d2 - 1.0;
	wB *= wB;
	wA *= wA;
	wB = 25.0 / 16.0 * wB - ( 25.0 / 16.0 - 1.0 );
	const float w = wB * wA * agreement;
	sum += value * w;
	sumWeight += w;
}

[numthreads( 8, 8, 1 )]
void main( uint2 threadId : SV_DispatchThreadID )
{
	const int2 pixel = int2( threadId ) + g_Gtao.workParms.xy;
	const float centerZ = abs( t_Depth.Load( int3( pixel, 0 ) ) );

	[branch]
	if( centerZ >= g_Gtao.depthParms.y )
	{
#if GTAO_BENT_NORMAL
		u_Out[pixel] = float4( 0.5, 0.5, 0.5, 1.0 );
#else
		u_Out[pixel] = 1.0;
#endif
		return;
	}

	// the pixel in the low image, whose texel centres sit at whole numbers: texel t covers pixels 2t and 2t + 1
	const float2 pp = ( float2( pixel ) + 0.5 ) * 0.5 - 0.5;
	const float2 fp = floor( pp );
	const float2 f = pp - fp;
	const float2 invLow = g_Gtao.imagePixelSize.zw;

	// a gather at the corner ( x, y ) returns the texels ( x - 1, y ), ( x, y ), ( x, y - 1 ), ( x - 1, y - 1 )
#if GTAO_BENT_NORMAL
	const float4 vFGCB = t_Low.GatherAlpha( s_Point, ( fp + float2( 1.0, 0.0 ) ) * invLow );
	const float4 vIJFE = t_Low.GatherAlpha( s_Point, ( fp + float2( 0.0, 1.0 ) ) * invLow );
	const float4 vKLHG = t_Low.GatherAlpha( s_Point, ( fp + float2( 2.0, 1.0 ) ) * invLow );
	const float4 vNOKJ = t_Low.GatherAlpha( s_Point, ( fp + float2( 1.0, 2.0 ) ) * invLow );
#else
	const float4 vFGCB = t_Low.GatherRed( s_Point, ( fp + float2( 1.0, 0.0 ) ) * invLow );
	const float4 vIJFE = t_Low.GatherRed( s_Point, ( fp + float2( 0.0, 1.0 ) ) * invLow );
	const float4 vKLHG = t_Low.GatherRed( s_Point, ( fp + float2( 2.0, 1.0 ) ) * invLow );
	const float4 vNOKJ = t_Low.GatherRed( s_Point, ( fp + float2( 1.0, 2.0 ) ) * invLow );
#endif
	const float4 zFGCB = abs( t_LowDepth.GatherRed( s_Point, ( fp + float2( 1.0, 0.0 ) ) * invLow ) );
	const float4 zIJFE = abs( t_LowDepth.GatherRed( s_Point, ( fp + float2( 0.0, 1.0 ) ) * invLow ) );
	const float4 zKLHG = abs( t_LowDepth.GatherRed( s_Point, ( fp + float2( 2.0, 1.0 ) ) * invLow ) );
	const float4 zNOKJ = abs( t_LowDepth.GatherRed( s_Point, ( fp + float2( 1.0, 2.0 ) ) * invLow ) );

	const float vB = vFGCB.w, vC = vFGCB.z, vE = vIJFE.w, vF = vFGCB.x, vG = vFGCB.y, vH = vKLHG.z;
	const float vI = vIJFE.x, vJ = vIJFE.y, vK = vKLHG.x, vL = vKLHG.y, vN = vNOKJ.x, vO = vNOKJ.y;
	const float zB = zFGCB.w, zC = zFGCB.z, zE = zIJFE.w, zF = zFGCB.x, zG = zFGCB.y, zH = zKLHG.z;
	const float zI = zIJFE.x, zJ = zIJFE.y, zK = zKLHG.x, zL = zKLHG.y, zN = zNOKJ.x, zO = zNOKJ.y;

	// a tap agrees while its distance is the pixel's, give or take the surface's own slope over the kernel
	const float slopeX = min( abs( zG - zF ), abs( zK - zJ ) );
	const float slopeY = min( abs( zJ - zF ), abs( zK - zG ) );
	const float invTolerance = 1.0 / ( 0.01 * centerZ + 2.0 * ( slopeX + slopeY ) );
	const float4 inner = float4( vF, vG, vJ, vK );
	const float4 innerZ = float4( zF, zG, zJ, zK );
	const float4 innerAgree = saturate( 1.0 - abs( innerZ - centerZ ) * invTolerance );

	// the four nearest, by bilinear weight and agreement; where none agrees, the nearest in distance
	const float4 bilinear = float4( ( 1.0 - f.x ) * ( 1.0 - f.y ), f.x * ( 1.0 - f.y ), ( 1.0 - f.x ) * f.y, f.x * f.y );
	const float4 nearWeights = bilinear * innerAgree;
	const float nearSum = dot( nearWeights, float4( 1.0, 1.0, 1.0, 1.0 ) );
	float value;
	if( nearSum > 1e-3 )
	{
		value = dot( nearWeights, inner ) / nearSum;
	}
	else
	{
		const float4 apart = abs( innerZ - centerZ );
		const float least = min( min( apart.x, apart.y ), min( apart.z, apart.w ) );
		value = ( apart.x == least ) ? vF : ( ( apart.y == least ) ? vG : ( ( apart.z == least ) ? vJ : vK ) );
	}

	[branch]
	if( ( g_Gtao.countParms.z & GTAO_FLAG_LANCZOS ) != 0 && nearSum > 1e-3 )
	{
		float2 dir = float2( 0.0, 0.0 );
		float len = 0.0;
		GtaoEdgeSet( dir, len, bilinear.x, vB, vE, vF, vG, vJ );
		GtaoEdgeSet( dir, len, bilinear.y, vC, vF, vG, vH, vK );
		GtaoEdgeSet( dir, len, bilinear.z, vF, vI, vJ, vK, vN );
		GtaoEdgeSet( dir, len, bilinear.w, vG, vJ, vK, vL, vO );

		const float2 dir2 = dir * dir;
		float dirR = dir2.x + dir2.y;
		const bool zro = dirR < ( 1.0 / 32768.0 );
		dirR = rsqrt( max( dirR, 1e-12 ) );
		dirR = zro ? 1.0 : dirR;
		dir.x = zro ? 1.0 : dir.x;
		dir *= dirR;
		len = len * 0.5;
		len *= len;
		const float stretch = ( dir.x * dir.x + dir.y * dir.y ) / max( abs( dir.x ), abs( dir.y ) );
		const float2 len2 = float2( 1.0 + ( stretch - 1.0 ) * len, 1.0 - 0.5 * len );
		const float lob = 0.5 + ( ( 1.0 / 4.0 - 0.04 ) - 0.5 ) * len;
		const float clp = 1.0 / lob;

		float sum = 0.0;
		float sumWeight = 0.0;
		GtaoTap( sum, sumWeight, float2( 0.0, -1.0 ) - f, dir, len2, lob, clp, vB, saturate( 1.0 - abs( zB - centerZ ) * invTolerance ) );
		GtaoTap( sum, sumWeight, float2( 1.0, -1.0 ) - f, dir, len2, lob, clp, vC, saturate( 1.0 - abs( zC - centerZ ) * invTolerance ) );
		GtaoTap( sum, sumWeight, float2( -1.0, 1.0 ) - f, dir, len2, lob, clp, vI, saturate( 1.0 - abs( zI - centerZ ) * invTolerance ) );
		GtaoTap( sum, sumWeight, float2( 0.0, 1.0 ) - f, dir, len2, lob, clp, vJ, innerAgree.z );
		GtaoTap( sum, sumWeight, float2( 0.0, 0.0 ) - f, dir, len2, lob, clp, vF, innerAgree.x );
		GtaoTap( sum, sumWeight, float2( -1.0, 0.0 ) - f, dir, len2, lob, clp, vE, saturate( 1.0 - abs( zE - centerZ ) * invTolerance ) );
		GtaoTap( sum, sumWeight, float2( 1.0, 1.0 ) - f, dir, len2, lob, clp, vK, innerAgree.w );
		GtaoTap( sum, sumWeight, float2( 2.0, 1.0 ) - f, dir, len2, lob, clp, vL, saturate( 1.0 - abs( zL - centerZ ) * invTolerance ) );
		GtaoTap( sum, sumWeight, float2( 2.0, 0.0 ) - f, dir, len2, lob, clp, vH, saturate( 1.0 - abs( zH - centerZ ) * invTolerance ) );
		GtaoTap( sum, sumWeight, float2( 1.0, 0.0 ) - f, dir, len2, lob, clp, vG, innerAgree.y );
		GtaoTap( sum, sumWeight, float2( 1.0, 2.0 ) - f, dir, len2, lob, clp, vO, saturate( 1.0 - abs( zO - centerZ ) * invTolerance ) );
		GtaoTap( sum, sumWeight, float2( 0.0, 2.0 ) - f, dir, len2, lob, clp, vN, saturate( 1.0 - abs( zN - centerZ ) * invTolerance ) );

		// inside the range of the nearest four that agree
		const float4 lowCandidates = lerp( float4( 1e3, 1e3, 1e3, 1e3 ), inner, step( 1e-3, innerAgree ) );
		const float4 highCandidates = lerp( float4( -1e3, -1e3, -1e3, -1e3 ), inner, step( 1e-3, innerAgree ) );
		const float low = min( min( lowCandidates.x, lowCandidates.y ), min( lowCandidates.z, lowCandidates.w ) );
		const float high = max( max( highCandidates.x, highCandidates.y ), max( highCandidates.z, highCandidates.w ) );
		if( sumWeight > 0.05 && low <= high )
		{
			value = clamp( sum / sumWeight, low, high );
		}
	}

#if GTAO_BENT_NORMAL
	// the bent normal: NEVER the Lanczos window ( it has negative lobes ) — only the four inner taps, by the same near
	// weights, or the nearest in distance where none agrees; then renormalized
	const int2 lowMax = int2( round( 1.0 / invLow ) ) - 1;
	const int2 fpI = int2( fp );
	const float3 nF = t_Low.Load( int3( clamp( fpI + int2( 0, 0 ), int2( 0, 0 ), lowMax ), 0 ) ).rgb * 2.0 - 1.0;
	const float3 nG = t_Low.Load( int3( clamp( fpI + int2( 1, 0 ), int2( 0, 0 ), lowMax ), 0 ) ).rgb * 2.0 - 1.0;
	const float3 nJ = t_Low.Load( int3( clamp( fpI + int2( 0, 1 ), int2( 0, 0 ), lowMax ), 0 ) ).rgb * 2.0 - 1.0;
	const float3 nK = t_Low.Load( int3( clamp( fpI + int2( 1, 1 ), int2( 0, 0 ), lowMax ), 0 ) ).rgb * 2.0 - 1.0;
	const float4 nValid = float4(
		( dot( nF, nF ) > GTAO_BENT_ZERO_LEN2 ) ? 1.0 : 0.0,
		( dot( nG, nG ) > GTAO_BENT_ZERO_LEN2 ) ? 1.0 : 0.0,
		( dot( nJ, nJ ) > GTAO_BENT_ZERO_LEN2 ) ? 1.0 : 0.0,
		( dot( nK, nK ) > GTAO_BENT_ZERO_LEN2 ) ? 1.0 : 0.0 );
	float3 outN;
	if( nearSum > 1e-3 )
	{
		const float4 nw = nearWeights * nValid;
		outN = nw.x * nF + nw.y * nG + nw.z * nJ + nw.w * nK;
	}
	else
	{
		const float4 apart = abs( innerZ - centerZ );
		const float least = min( min( apart.x, apart.y ), min( apart.z, apart.w ) );
		outN = ( apart.x == least ) ? ( nValid.x * nF ) : ( ( apart.y == least ) ? ( nValid.y * nG ) : ( ( apart.z == least ) ? ( nValid.z * nJ ) : ( nValid.w * nK ) ) );
	}
	const float on2 = dot( outN, outN );
	outN = ( on2 > GTAO_BENT_ZERO_LEN2 ) ? ( outN * rsqrt( on2 ) ) : float3( 0.0, 0.0, 0.0 );
	u_Out[pixel] = float4( outN * 0.5 + 0.5, GtaoFinish( value * g_Gtao.fadeParms.w, pixel ) );
#else
	u_Out[pixel] = GtaoFinish( value * g_Gtao.fadeParms.w, pixel );
#endif
}
