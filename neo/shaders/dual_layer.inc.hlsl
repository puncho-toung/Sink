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

#ifndef DUAL_LAYER_INC_HLSL
#define DUAL_LAYER_INC_HLSL

// WP-DL0/1 ( Wave 3D ): Layer-B PBR & compile-time func_decal brush projection in Set 1 ( t30..t32 ).
// rpLayerBSpecularModifier.w holds integer flags ( <= 2^18, exact in FP32, zero FTZ/DAZ hazard ):
//   bit 0 (1):     hasRmaodB ( _rmaod.a linear height on t_Specular2 )
//   bit 1 (2):     useSsr ( t26 _ssrResolved active in view )
//   bit 2 (4):     blendFromRed ( DL0 vertex blend weight in vertex.color.r instead of .a )
//   bit 3 (8):     unused ( retired usePbrB; Layer B is always PBR )
//   bit 4 (16):    hasRmaodA ( _rmaod.a linear height on t_Specular )
//   bit 5 (32):    diffuseBIsYCoCg ( t_Diffuse2 is YCoCg-DXT5 vs RGBA sRGB )
//   bit 6 (64):    diffuseBIsLinearBC7 ( t_Diffuse2 is BC7_SRGB: hardware-linearized RGB, no YCoCg decode / sRGB conversion, alpha 1 )
//   bits 8..15:    DL0 heightBias encoded as 0..255 -> [-1, +1]; DL1 opacity encoded as 0..255 -> [0, 1]
//   bits 16..17:   DL1 decalMode ( 0 = full, 1 = normalAO, 2 = heightPbr )
// rpLayerBDiffuseModifier.w: > 0 -> DL0 sharpness; < 0 -> -sharpness in WP-DL1 decalProj mode.

Texture2D t_Bump2		: register( t30 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_Specular2	: register( t31 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_Diffuse2	: register( t32 VK_DESCRIPTOR_SET( 1 ) );

float3 DualLayerDecodeNormal( float4 bumpSample )
{
	float3 n;
#if defined( USE_NORMAL_FMT_RGB8 )
	n.xy = bumpSample.rg - 0.5;
#else
	n.xy = bumpSample.wy - 0.5;
#endif
	const float len2 = dot( n.xy, n.xy );
	n.z = sqrt( max( 0.25 - len2, 0.0 ) );
	const float total2 = dot( n, n );
	return ( total2 > 1e-12 ) ? ( n * rsqrt( total2 ) ) : float3( 0.0, 0.0, 1.0 );
}

float3 DualLayerBlendNormals( float3 nA, float3 nB, float wB )
{
	const float3 blended = lerp( nA, nB, saturate( wB ) );
	const float len2 = dot( blended, blended );
	return ( len2 > 1e-12 ) ? ( blended * rsqrt( len2 ) ) : float3( 0.0, 0.0, 1.0 );
}

float3 DualLayerBlendNormalRNM( float3 nA, float3 nB, float wB )
{
	const float w = saturate( wB );
	const float3 detail = float3( nA.xy + nB.xy * w, max( nA.z, 1e-4 ) * lerp( 1.0, max( nB.z, 0.0 ), w ) );
	const float len2 = dot( detail, detail );
	return ( len2 > 1e-12 ) ? ( detail * rsqrt( len2 ) ) : float3( 0.0, 0.0, 1.0 );
}

float DualLayerHeightWeight( float hA, float hB, float mask, bool useHeight, float sharpness, float bias )
{
	const float m = saturate( mask );
	if( m <= 0.001 )
	{
		return 0.0;
	}
	if( !useHeight )
	{
		return m;
	}
	const float s = max( sharpness, 0.01 );
	const float a = hA + ( 1.0 - m );
	const float b = hB + m + bias;
	const float ma = max( a, b ) - s;
	const float wA = max( a - ma, 0.0 );
	const float wB = max( b - ma, 0.0 );
	const float sum = wA + wB;
	return ( sum > 1e-6 ) ? ( wB / sum ) : m;
}

float DualLayerDecalProj(
	float3 modelPos,
	float3 geomNormal,
	float4 sPlane,
	float4 tPlane,
	float4 midDepthPlane,
	float4 projNormalAndInvFade,
	out float2 uvB )
{
	const float4 p4 = float4( modelPos, 1.0 );
	const float2 rawUV = float2( dot( p4, sPlane ), dot( p4, tPlane ) );
	const float inBox = step( 0.0, rawUV.x ) * step( rawUV.x, 1.0 ) * step( 0.0, rawUV.y ) * step( rawUV.y, 1.0 );
	const float absNorm = abs( dot( p4, midDepthPlane ) );
	const float depthFade = ( projNormalAndInvFade.w > 0.0 )
		? saturate( ( 1.0 - absNorm ) * projNormalAndInvFade.w )
		: step( absNorm, 1.0 );
	const float angleFade = saturate( dot( geomNormal, projNormalAndInvFade.xyz ) * 4.0 );
	uvB = clamp( rawUV, float2( 0.002, 0.002 ), float2( 0.998, 0.998 ) );
	return inBox * depthFade * angleFade;
}

#endif // DUAL_LAYER_INC_HLSL
