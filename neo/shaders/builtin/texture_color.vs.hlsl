/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "global_inc.hlsl"
#include "renderParmSet4.inc.hlsl"
#if defined( USE_WIND_SWAY ) && USE_WIND_SWAY
#include "wind_sway.inc.hlsl"
#endif
#if defined( USE_WOUND_CUTOUT ) && USE_WOUND_CUTOUT
#include "wound_cutout.inc.hlsl"
#endif

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	// X0 stub ( D33, D83 ): the froxel fog permutation. Track V ( V5 ) fogs this stage here; nothing is sampled yet.
#endif

// *INDENT-OFF*
#if USE_GPU_SKINNING && !( defined( USE_PRESKINNED ) && USE_PRESKINNED )
StructuredBuffer<float4> matrices : register(t11);
#endif

struct VS_IN
{
	float4 position	: POSITION;
	float2 texcoord	: TEXCOORD0;
	float4 normal	: NORMAL;
	float4 tangent	: TANGENT;
#if defined( USE_PRESKINNED ) && USE_PRESKINNED
#elif defined( USE_GPU_SKINNING ) && USE_GPU_SKINNING && defined( USE_SKIN_VS_OPT ) && USE_SKIN_VS_OPT
	uint4 color		: BLENDINDICES0;
	float4 color2	: BLENDWEIGHT0;
#else
	float4 color	: COLOR0;
	float4 color2	: COLOR1;
#endif
};

struct VS_OUT
{
	precise float4 position	: SV_Position;
	float3 texcoord0 : TEXCOORD0_centroid;
	float4 color	: COLOR0;
#if defined( USE_WOUND_CUTOUT ) && USE_WOUND_CUTOUT
	float3 woundPos0 : TEXCOORD10;
	float3 woundPos1 : TEXCOORD11;
#endif
#if ( !defined( USE_GPU_SKINNING ) || !USE_GPU_SKINNING ) && ( !defined( USE_SRGB ) || !USE_SRGB )
	nointerpolation uint framePack : TEXCOORD2;
#endif
};
// *INDENT-ON*

void main( VS_IN vertex, out VS_OUT result )
{
#if defined( USE_WOUND_CUTOUT ) && USE_WOUND_CUTOUT
	#if defined( USE_PRESKINNED ) && USE_PRESKINNED
	result.woundPos0 = float3( 1e6, 0.0, 0.0 );
	result.woundPos1 = float3( 1e6, 0.0, 0.0 );
	#else
	WoundEvalVertex( vertex.position.xyz, asuint( pc.rpJointOffset.y ), result.woundPos0, result.woundPos1 );
	#endif
#endif

#if USE_GPU_SKINNING && !( defined( USE_PRESKINNED ) && USE_PRESKINNED )
	float4 matX, matY, matZ;	// must be float4 for vec4
	const uint jointBase = asuint( pc.rpJointOffset.x );
#if defined( USE_SKIN_VS_OPT ) && USE_SKIN_VS_OPT
	const uint j0 = jointBase + vertex.color.x * 3u;
	const float4 j0MatX = matrices[j0 + 0u];
	const float4 j0MatY = matrices[j0 + 1u];
	const float4 j0MatZ = matrices[j0 + 2u];
	const float w1 = vertex.color2.y;
	if( w1 == 0.0 )
	{
		matX = j0MatX;
		matY = j0MatY;
		matZ = j0MatZ;
	}
	else
	{
		const float w0 = vertex.color2.x;
		const uint j1 = jointBase + vertex.color.y * 3u;
		matX = j0MatX * w0 + matrices[j1 + 0u] * w1;
		matY = j0MatY * w0 + matrices[j1 + 1u] * w1;
		matZ = j0MatZ * w0 + matrices[j1 + 2u] * w1;
		const float w2 = vertex.color2.z;
		if( w2 > 0.0 )
		{
			const uint j2 = jointBase + vertex.color.z * 3u;
			matX += matrices[j2 + 0u] * w2;
			matY += matrices[j2 + 1u] * w2;
			matZ += matrices[j2 + 2u] * w2;
			const float w3 = vertex.color2.w;
			if( w3 > 0.0 )
			{
				const uint j3 = jointBase + vertex.color.w * 3u;
				matX += matrices[j3 + 0u] * w3;
				matY += matrices[j3 + 1u] * w3;
				matZ += matrices[j3 + 2u] * w3;
			}
		}
	}
#else
	//--------------------------------------------------------------
	// GPU transformation of the normal / binormal / bitangent
	//
	// multiplying with 255.1 give us the same result and is faster than floor( w * 255 + 0.5 )
	//--------------------------------------------------------------
	const float w0 = vertex.color2.x;
	const float w1 = vertex.color2.y;
	const float w2 = vertex.color2.z;
	const float w3 = vertex.color2.w;

	int joint = int( vertex.color.x * 255.1 * 3.0 );
	matX = matrices[jointBase + uint( joint + 0 )] * w0;
	matY = matrices[jointBase + uint( joint + 1 )] * w0;
	matZ = matrices[jointBase + uint( joint + 2 )] * w0;

	joint = int( vertex.color.y * 255.1 * 3.0 );
	matX += matrices[jointBase + uint( joint + 0 )] * w1;
	matY += matrices[jointBase + uint( joint + 1 )] * w1;
	matZ += matrices[jointBase + uint( joint + 2 )] * w1;

	joint = int( vertex.color.z * 255.1 * 3.0 );
	matX += matrices[jointBase + uint( joint + 0 )] * w2;
	matY += matrices[jointBase + uint( joint + 1 )] * w2;
	matZ += matrices[jointBase + uint( joint + 2 )] * w2;

	joint = int( vertex.color.w * 255.1 * 3.0 );
	matX += matrices[jointBase + uint( joint + 0 )] * w3;
	matY += matrices[jointBase + uint( joint + 1 )] * w3;
	matZ += matrices[jointBase + uint( joint + 2 )] * w3;
#endif

	float4 modelPosition;
	modelPosition.x = dot4( matX, vertex.position );
	modelPosition.y = dot4( matY, vertex.position );
	modelPosition.z = dot4( matZ, vertex.position );
	modelPosition.w = 1.0;

#else

	float4 modelPosition = vertex.position;
#if defined( USE_WIND_SWAY ) && USE_WIND_SWAY
	modelPosition = float4( ApplyWindSwayOS( modelPosition.xyz, vertex.normal.xyz * 2.0 - 1.0, vertex.color, pc.rpWindDirPhaseOS, pc.rpWindAmpsAndTime ), 1.0 );
#endif

#endif

	result.position.x = dot4( modelPosition, pc.rpMVPmatrixX );
	result.position.y = dot4( modelPosition, pc.rpMVPmatrixY );
	result.position.z = dot4( modelPosition, pc.rpMVPmatrixZ );
	result.position.w = dot4( modelPosition, pc.rpMVPmatrixW );

	result.position.xyz = psxVertexJitter( pc.rpPSXDistortions, pc.rpProjectionMatrixW, result.position );

	// compute oldschool texgen or multiply by texture matrix
	BRANCH if( pc.rpTexGen0Enabled.x > 0.0 )
	{
		result.texcoord0.x = dot4( modelPosition, pc.rpTexGen0S );
		result.texcoord0.y = dot4( modelPosition, pc.rpTexGen0T );
	}
	else
	{
		result.texcoord0.x = dot4( vertex.texcoord.xy, pc.rpTextureMatrixS );
		result.texcoord0.y = dot4( vertex.texcoord.xy, pc.rpTextureMatrixT );
	}

	// PSX affine texture mapping
	if( pc.rpPSXDistortions.z > 0.0 )
	{
		float distance = length( pc.rpLocalViewOrigin - modelPosition );
		float warp =  psxAffineWarp( distance );

		result.texcoord0.z = warp;
		result.texcoord0.xy *= warp;
	}

#if defined( USE_PRESKINNED ) && USE_PRESKINNED
	float4 vertexColor = ( float4( 1.0, 1.0, 1.0, 1.0 ) * pc.rpVertexColorModulate ) + pc.rpVertexColorAdd;
#elif defined( USE_GPU_SKINNING ) && USE_GPU_SKINNING && defined( USE_SKIN_VS_OPT ) && USE_SKIN_VS_OPT
	float4 vertexColor = ( swizzleColor( float4( vertex.color ) * ( 1.0 / 255.0 ) ) * pc.rpVertexColorModulate ) + pc.rpVertexColorAdd;
#else
	float4 vertexColor = ( swizzleColor( vertex.color ) * pc.rpVertexColorModulate ) + pc.rpVertexColorAdd;
#endif
#if !defined( USE_SRGB ) || !USE_SRGB
	// WP-EMISSIVE (SFX-D2): flag-gated linear vertex color decode (bit 4 = STAGE_FLAG_LINEAR_COLOR)
	const uint sFlags = uint( pc.rpTexGen0Enabled.w + 0.5 );
	if( ( sFlags & 16u ) != 0u )
	{
		vertexColor.rgb = sRGBToLinearRGB( vertexColor.rgb );
	}
#endif
	result.color = vertexColor * pc.rpColor;

#if ( !defined( USE_GPU_SKINNING ) || !USE_GPU_SKINNING ) && ( !defined( USE_SRGB ) || !USE_SRGB )
	// WP-SFX1: unpack RGBA8_UNORM color2[4] into packed (f0:12, f1:12, blendFrac:8) uint
	const uint4 c2 = uint4( vertex.color2 * 255.0 + 0.5 );
	const uint f0 = c2.x | ( ( c2.y & 0x0Fu ) << 8u );
	const uint f1 = ( c2.y >> 4u ) | ( c2.z << 4u );
	const uint bf = c2.w;
	result.framePack = f0 | ( f1 << 12u ) | ( bf << 24u );
#endif
}
