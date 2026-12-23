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

// WP-DL0/1 ( Wave 3D ): G-buffer vertex stage for dual-layer Form (c) & compile-time func_decal brush blending.
// Keeps bit-identical clip position ( dot4 rpMVPmatrix + psxVertexJitter ) for EQUAL depth prepass.
#include "global_inc.hlsl"
#include "renderParmSet9.inc.hlsl"
#include "wind_sway.inc.hlsl"

// *INDENT-OFF*
struct VS_IN
{
	float4 position	: POSITION;
	float2 texcoord	: TEXCOORD0;
	float4 normal	: NORMAL;
	float4 tangent	: TANGENT;
	float4 color	: COLOR0;
	float4 color2	: COLOR1;
};

struct VS_OUT
{
	precise float4 position		: SV_Position;
	float4 texcoord0	: TEXCOORD0_centroid;
	float4 texcoord1	: TEXCOORD1_centroid;
	float4 texcoord2	: TEXCOORD2_centroid;
	float4 texcoord3	: TEXCOORD3_centroid;
	centroid float4 texcoord4	: TEXCOORD4_centroid;
	centroid float4 texcoord5	: TEXCOORD5_centroid;
	centroid float4 texcoord6	: TEXCOORD6_centroid;
	float4 texcoord7	: TEXCOORD7_centroid;
	float4 color		: COLOR0;
};
// *INDENT-ON*

void main( VS_IN vertex, out VS_OUT result )
{
	float4 vNormal = vertex.normal * 2.0 - 1.0;
	float4 vTangent = vertex.tangent * 2.0 - 1.0;
	float3 vBitangent = cross( vNormal.xyz, vTangent.xyz ) * vTangent.w;

	float4 modelPosition = vertex.position;
	modelPosition = float4( ApplyWindSwayOS( modelPosition.xyz, vNormal.xyz, vertex.color, pc.rpWindDirPhaseOS, pc.rpWindAmpsAndTime ), 1.0 );
	float3 normal = vNormal.xyz;
	float3 tangent = vTangent.xyz;
	float3 bitangent = vBitangent.xyz;

	result.position.x = dot4( modelPosition, pc.rpMVPmatrixX );
	result.position.y = dot4( modelPosition, pc.rpMVPmatrixY );
	result.position.z = dot4( modelPosition, pc.rpMVPmatrixZ );
	result.position.w = dot4( modelPosition, pc.rpMVPmatrixW );

	result.position.xyz = psxVertexJitter( pv.rpPSXDistortions, pv.rpProjectionMatrixW, result.position );

	float4 defaultTexCoord = float4( 0.0f, 0.5f, 0.0f, 1.0f );

	result.texcoord0 = defaultTexCoord;
	result.texcoord0.x = dot4( vertex.texcoord.xy, pc.rpBumpMatrixS );
	result.texcoord0.y = dot4( vertex.texcoord.xy, pc.rpBumpMatrixT );

	result.texcoord1 = defaultTexCoord;
	result.texcoord1.x = dot4( vertex.texcoord.xy, pc.rpDiffuseMatrixS );
	result.texcoord1.y = dot4( vertex.texcoord.xy, pc.rpDiffuseMatrixT );
	result.texcoord1.z = dot4( vertex.texcoord.xy, pc.rpLayerBBumpMatrixS );
	result.texcoord1.w = dot4( vertex.texcoord.xy, pc.rpLayerBBumpMatrixT );

	result.texcoord2 = defaultTexCoord;
	result.texcoord2.x = dot4( vertex.texcoord.xy, pc.rpSpecularMatrixS );
	result.texcoord2.y = dot4( vertex.texcoord.xy, pc.rpSpecularMatrixT );
	result.texcoord2.z = dot4( vertex.texcoord.xy, pc.rpLayerBDiffuseMatrixS );
	result.texcoord2.w = dot4( vertex.texcoord.xy, pc.rpLayerBDiffuseMatrixT );

	if( pv.rpPSXDistortions.z > 0.0 )
	{
		float distance = length( pc.rpLocalViewOrigin - modelPosition );
		float warp = psxAffineWarp( distance );

		result.texcoord0.z = warp;
		result.texcoord0.xy *= warp;
		result.texcoord1.xy *= warp;
		result.texcoord1.zw *= warp;
		result.texcoord2.xy *= warp;
		result.texcoord2.zw *= warp;
	}

	const uint dlFlags = uint( pc.rpLayerBSpecularModifier.w + 0.5 );
	const float dlBlendW = ( ( dlFlags & 4u ) != 0u ) ? vertex.color.r : vertex.color.a;
	result.texcoord3 = float4( modelPosition.xyz, dlBlendW );

	result.texcoord4 = defaultTexCoord;
	result.texcoord5 = defaultTexCoord;
	result.texcoord6 = defaultTexCoord;

	result.texcoord4.x = dot3( tangent, pc.rpModelMatrixX );
	result.texcoord5.x = dot3( tangent, pc.rpModelMatrixY );
	result.texcoord6.x = dot3( tangent, pc.rpModelMatrixZ );

	result.texcoord4.y = dot3( bitangent, pc.rpModelMatrixX );
	result.texcoord5.y = dot3( bitangent, pc.rpModelMatrixY );
	result.texcoord6.y = dot3( bitangent, pc.rpModelMatrixZ );

	result.texcoord4.z = dot3( normal, pc.rpModelMatrixX );
	result.texcoord5.z = dot3( normal, pc.rpModelMatrixY );
	result.texcoord6.z = dot3( normal, pc.rpModelMatrixZ );

	float4 worldPosition;
	worldPosition.x = dot4( modelPosition, pc.rpModelMatrixX );
	worldPosition.y = dot4( modelPosition, pc.rpModelMatrixY );
	worldPosition.z = dot4( modelPosition, pc.rpModelMatrixZ );
	worldPosition.w = dot4( modelPosition, pc.rpModelMatrixW );
	result.texcoord7 = worldPosition;
	result.texcoord7.w = result.position.w;

	result.color = ( swizzleColor( vertex.color ) * pc.rpVertexColorModulate ) + pc.rpVertexColorAdd;
}
