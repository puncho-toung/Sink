/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2024 Robert Beckebans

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
#include "renderParmSet11.inc.hlsl"
#include "wind_sway.inc.hlsl"
#include "wound_cutout.inc.hlsl"

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	// X0 stub ( D33, D83 ): the froxel fog permutation. Track V ( V5 ) fogs this stage here; nothing is sampled yet.
#endif

// *INDENT-OFF*
#if USE_GPU_SKINNING && !( defined( USE_PRESKINNED ) && USE_PRESKINNED )
StructuredBuffer<float4> matrices: register(t11);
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
	precise float4 position		: SV_Position;
	float4 texcoord0	: TEXCOORD0_centroid;
	float4 texcoord1	: TEXCOORD1_centroid;
	float4 texcoord2	: TEXCOORD2_centroid;
	float4 texcoord3	: TEXCOORD3_centroid;
	float4 texcoord4	: TEXCOORD4_centroid;
	float4 texcoord5	: TEXCOORD5_centroid;
	float4 texcoord6	: TEXCOORD6_centroid;
	float4 texcoord7	: TEXCOORD7_centroid;
	float4 texcoord8	: TEXCOORD8_centroid;
	float4 texcoord9	: TEXCOORD9_centroid;
	float4 color		: COLOR0;
	float3 woundPos0	: TEXCOORD10;
	float3 woundPos1	: TEXCOORD11;
};
// *INDENT-ON*

void main( VS_IN vertex, out VS_OUT result )
{
#if defined( USE_PRESKINNED ) && USE_PRESKINNED
	result.woundPos0 = float3( 1e6, 0.0, 0.0 );
	result.woundPos1 = float3( 1e6, 0.0, 0.0 );
	float4 modelPosition = vertex.position;
	float3 normal = vertex.normal.xyz;
	float3 tangent = vertex.tangent.xyz;
	const float3 skinB = cross( normal, tangent );
	const float skinBLen2 = dot( skinB, skinB );
	float3 bitangent = ( skinBLen2 > 1e-20 ) ? ( skinB * rsqrt( skinBLen2 ) * vertex.tangent.w ) : float3( 0.0, 0.0, 0.0 );
#elif USE_GPU_SKINNING
	WoundEvalVertex( vertex.position.xyz, asuint( pc.rpJointOffset.y ), result.woundPos0, result.woundPos1 );
	float4 vNormal = vertex.normal * 2.0 - 1.0;
	float4 vTangent = vertex.tangent * 2.0 - 1.0;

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

	//--------------------------------------------------------------
	// GPU transformation of the normal / tangent / bitangent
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
	WoundEvalVertex( vertex.position.xyz, asuint( pc.rpJointOffset.y ), result.woundPos0, result.woundPos1 );
	float4 vNormal = vertex.normal * 2.0 - 1.0;
	float4 vTangent = vertex.tangent * 2.0 - 1.0;
	float3 vBitangent = cross( vNormal.xyz, vTangent.xyz ) * vTangent.w;
	float4 modelPosition = vertex.position;
	modelPosition = float4( ApplyWindSwayOS( modelPosition.xyz, vNormal.xyz, vertex.color, pc.rpWindDirPhaseOS, pc.rpWindAmpsAndTime ), 1.0 );
	float3 normal = vNormal.xyz;
	float3 tangent = vTangent.xyz;
	float3 bitangent = vBitangent.xyz;
#endif

	result.position.x = dot4( modelPosition, pc.rpMVPmatrixX );
	result.position.y = dot4( modelPosition, pc.rpMVPmatrixY );
	result.position.z = dot4( modelPosition, pc.rpMVPmatrixZ );
	result.position.w = dot4( modelPosition, pc.rpMVPmatrixW );

	result.position.xyz = psxVertexJitter( pv.rpPSXDistortions, pv.rpProjectionMatrixW, result.position );

	float4 defaultTexCoord = float4( 0.0f, 0.5f, 0.0f, 1.0f );

	//calculate vector to light
	float4 toLightLocal = pc.rpLocalLightOrigin - modelPosition;

	//--------------------------------------------------------------

	//result.texcoord0 is the direction to the light in tangent space
	result.texcoord0.x = dot3( tangent, toLightLocal );
	result.texcoord0.y = dot3( bitangent, toLightLocal );
	result.texcoord0.z = dot3( normal, toLightLocal );
	result.texcoord0.w = 1.0f;

	//textures 1 takes the base coordinates by the texture matrix
	result.texcoord1 = defaultTexCoord;
	result.texcoord1.x = dot4( vertex.texcoord.xy, pc.rpBumpMatrixS );
	result.texcoord1.y = dot4( vertex.texcoord.xy, pc.rpBumpMatrixT );

	//# texture 2 has one texgen
	result.texcoord2 = defaultTexCoord;
	result.texcoord2.x = dot4( modelPosition, pv.rpLightFalloffS );

	//# texture 3 has three texgens
	result.texcoord3.x = dot4( modelPosition, pv.rpLightProjectionS );
	result.texcoord3.y = dot4( modelPosition, pv.rpLightProjectionT );
	result.texcoord3.z = 0.0f;
	result.texcoord3.w = dot4( modelPosition, pv.rpLightProjectionQ );

	//# textures 4 takes the base coordinates by the texture matrix
	result.texcoord4 = defaultTexCoord;
	result.texcoord4.x = dot4( vertex.texcoord.xy, pc.rpDiffuseMatrixS );
	result.texcoord4.y = dot4( vertex.texcoord.xy, pc.rpDiffuseMatrixT );

	//# textures 5 takes the base coordinates by the texture matrix
	result.texcoord5 = defaultTexCoord;
	result.texcoord5.x = dot4( vertex.texcoord.xy, pc.rpSpecularMatrixS );
	result.texcoord5.y = dot4( vertex.texcoord.xy, pc.rpSpecularMatrixT );

	// PSX affine texture mapping
	if( pv.rpPSXDistortions.z > 0.0 )
	{
		float distance = length( pc.rpLocalViewOrigin - modelPosition );
		float warp =  psxAffineWarp( distance );

		result.texcoord1.z = warp;
		result.texcoord1.xy *= warp;
		result.texcoord4.xy *= warp;
		result.texcoord5.xy *= warp;
	}

	//# texture 6's texcoords will be the halfangle in texture space

	//# calculate normalized vector to light in R0
	toLightLocal = normalize( toLightLocal );

	//# calculate normalized vector to viewer in R1
	// row 221 ( Session T ): unnormalized, so the vector interpolates linearly; the pixel shader normalizes it
	float4 toView = pc.rpLocalViewOrigin - modelPosition;

	//# put into texture space
	result.texcoord6.x = dot3( tangent, toView );
	result.texcoord6.y = dot3( bitangent, toView );
	result.texcoord6.z = dot3( normal, toView );
	result.texcoord6.w = 1.0f;

	result.texcoord7 = modelPosition;

	float4 worldPosition;
	worldPosition.x = dot4( modelPosition, pc.rpModelMatrixX );
	worldPosition.y = dot4( modelPosition, pc.rpModelMatrixY );
	worldPosition.z = dot4( modelPosition, pc.rpModelMatrixZ );
	worldPosition.w = dot4( modelPosition, pc.rpModelMatrixW );

	float4 toLightGlobal = pv.rpGlobalLightOrigin - worldPosition;

	result.texcoord8 = toLightGlobal;

	float4 viewPosition;
	viewPosition.x = dot4( modelPosition, pc.rpModelViewMatrixX );
	viewPosition.y = dot4( modelPosition, pc.rpModelViewMatrixY );
	viewPosition.z = dot4( modelPosition, pc.rpModelViewMatrixZ );
	viewPosition.w = dot4( modelPosition, pc.rpModelViewMatrixW );

	result.texcoord9 = viewPosition;

#if USE_GPU_SKINNING
	// for joint transformation of the tangent space, we use color and
	// color2 for weighting information, so hopefully there aren't any
	// effects that need vertex color...
	result.color = float4( 1.0f, 1.0f, 1.0f, 1.0f );
#else
	//# generate the vertex color, which can be 1.0, color, or 1.0 - color
	//# for 1.0 : env[16] = 0, env[17] = 1
	//# for color : env[16] = 1, env[17] = 0
	//# for 1.0-color : env[16] = -1, env[17] = 1
	result.color = ( swizzleColor( vertex.color ) * pc.rpVertexColorModulate ) + pc.rpVertexColorAdd;
#endif
}
