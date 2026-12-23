/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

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

// Unified PBR + 3D volumetric architectural glass vertex stage.

#include "global_inc.hlsl"
#include "renderParmSet9.inc.hlsl"

// *INDENT-OFF*
#if USE_GPU_SKINNING && !( defined( USE_PRESKINNED ) && USE_PRESKINNED )
StructuredBuffer<float4> matrices : register( t11 );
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
	float4 position		: SV_Position;
	float4 texcoord0	: TEXCOORD0_centroid;	// xy = bump/normal UV, zw = mask UV
	float4 texcoord1	: TEXCOORD1_centroid;	// xy = dirt/diffuse UV, z = linear view depth (position.w), w = 1
	float4 texcoord2	: TEXCOORD2_centroid;	// xyz = world-relative T, w = modelPosition.x
	float4 texcoord3	: TEXCOORD3_centroid;	// xyz = world-relative B, w = modelPosition.y
	float4 texcoord4	: TEXCOORD4_centroid;	// xyz = world-relative N, w = modelPosition.z
	float4 texcoord5	: TEXCOORD5_centroid;	// xyz = world-relative position P_rel
	float4 color		: COLOR0;
};
// *INDENT-ON*

void main( VS_IN vertex, out VS_OUT result )
{
#if defined( USE_PRESKINNED ) && USE_PRESKINNED
	float4 modelPosition = vertex.position;
	float3 normal = vertex.normal.xyz;
	float3 tangent = vertex.tangent.xyz;
	const float3 skinB = cross( normal, tangent );
	const float skinBLen2 = dot( skinB, skinB );
	float3 bitangent = ( skinBLen2 > 1e-20 ) ? ( skinB * rsqrt( skinBLen2 ) * vertex.tangent.w ) : float3( 0.0, 0.0, 0.0 );
#elif USE_GPU_SKINNING
	float4 vNormal = vertex.normal * 2.0 - 1.0;
	float4 vTangent = vertex.tangent * 2.0 - 1.0;

	float4 matX, matY, matZ;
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

	float3 normal;
	normal.x = dot3( matX, vNormal );
	normal.y = dot3( matY, vNormal );
	normal.z = dot3( matZ, vNormal );
	const float skinNLen2 = dot( normal, normal );
	normal = ( skinNLen2 > 1e-20 ) ? ( normal * rsqrt( skinNLen2 ) ) : float3( 0.0, 0.0, 1.0 );

	float3 tangent;
	tangent.x = dot3( matX, vTangent );
	tangent.y = dot3( matY, vTangent );
	tangent.z = dot3( matZ, vTangent );
	const float skinTLen2 = dot( tangent, tangent );
	tangent = ( skinTLen2 > 1e-20 ) ? ( tangent * rsqrt( skinTLen2 ) ) : float3( 1.0, 0.0, 0.0 );

	const float3 skinB = cross( normal, tangent );
	const float skinBLen2 = dot( skinB, skinB );
	float3 bitangent = ( skinBLen2 > 1e-20 ) ? ( skinB * rsqrt( skinBLen2 ) * vTangent.w ) : float3( 0.0, 0.0, 0.0 );
#else
	float3 vBitangent = cross( vNormal.xyz, vTangent.xyz ) * vTangent.w;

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

	float3 normal;
	normal.x = dot3( matX, vNormal );
	normal.y = dot3( matY, vNormal );
	normal.z = dot3( matZ, vNormal );
	normal = normalize( normal );

	float3 tangent;
	tangent.x = dot3( matX, vTangent );
	tangent.y = dot3( matY, vTangent );
	tangent.z = dot3( matZ, vTangent );
	tangent = normalize( tangent );

	float3 bitangent;
	bitangent.x = dot3( matX, vBitangent );
	bitangent.y = dot3( matY, vBitangent );
	bitangent.z = dot3( matZ, vBitangent );
	bitangent = normalize( bitangent );
#endif

	float4 modelPosition;
	modelPosition.x = dot4( matX, vertex.position );
	modelPosition.y = dot4( matY, vertex.position );
	modelPosition.z = dot4( matZ, vertex.position );
	modelPosition.w = 1.0;
#else
	float4 vNormal = vertex.normal * 2.0 - 1.0;
	float4 vTangent = vertex.tangent * 2.0 - 1.0;
	float3 vBitangent = cross( vNormal.xyz, vTangent.xyz ) * vTangent.w;
	float4 modelPosition = vertex.position;
	float3 normal = vNormal.xyz;
	float3 tangent = vTangent.xyz;
	float3 bitangent = vBitangent.xyz;
#endif

	result.position.x = dot4( modelPosition, pc.rpMVPmatrixX );
	result.position.y = dot4( modelPosition, pc.rpMVPmatrixY );
	result.position.z = dot4( modelPosition, pc.rpMVPmatrixZ );
	result.position.w = dot4( modelPosition, pc.rpMVPmatrixW );

	result.position.xyz = psxVertexJitter( pc.rpPSXDistortions, pc.rpProjectionMatrixW, result.position );

	const float4 vTex = float4( vertex.texcoord, 0.0, 1.0 );
	result.texcoord0.x = dot4( vTex, pc.rpBumpMatrixS );
	result.texcoord0.y = dot4( vTex, pc.rpBumpMatrixT );
	result.texcoord0.z = dot4( vTex, pc.rpSpecularMatrixS );
	result.texcoord0.w = dot4( vTex, pc.rpSpecularMatrixT );

	result.texcoord1.x = dot4( vTex, pc.rpDiffuseMatrixS );
	result.texcoord1.y = dot4( vTex, pc.rpDiffuseMatrixT );
	result.texcoord1.z = result.position.w;
	result.texcoord1.w = 1.0;

	const float3 worldT = float3( dot3( tangent, pc.rpModelMatrixX ), dot3( tangent, pc.rpModelMatrixY ), dot3( tangent, pc.rpModelMatrixZ ) );
	const float3 worldB = float3( dot3( bitangent, pc.rpModelMatrixX ), dot3( bitangent, pc.rpModelMatrixY ), dot3( bitangent, pc.rpModelMatrixZ ) );
	const float3 worldN = float3( dot3( normal, pc.rpModelMatrixX ), dot3( normal, pc.rpModelMatrixY ), dot3( normal, pc.rpModelMatrixZ ) );

	float4 worldPosition;
	worldPosition.x = dot4( modelPosition, pc.rpModelMatrixX );
	worldPosition.y = dot4( modelPosition, pc.rpModelMatrixY );
	worldPosition.z = dot4( modelPosition, pc.rpModelMatrixZ );
	worldPosition.w = dot4( modelPosition, pc.rpModelMatrixW );

	result.texcoord2 = float4( worldT, modelPosition.x );
	result.texcoord3 = float4( worldB, modelPosition.y );
	result.texcoord4 = float4( worldN, modelPosition.z );
	result.texcoord5 = float4( worldPosition.xyz, 1.0 );

#if USE_GPU_SKINNING
	result.color = float4( 1.0, 1.0, 1.0, 1.0 );
#else
	result.color = ( swizzleColor( vertex.color ) * pc.rpVertexColorModulate ) + pc.rpVertexColorAdd;
#endif
}
