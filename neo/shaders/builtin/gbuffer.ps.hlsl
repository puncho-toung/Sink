/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2016-2024 Robert Beckebans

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
#include "renderParmSet3.inc.hlsl"

#define WORLD_SPLAT_SRV_SET 3
#define WORLD_SPLAT_OWN_SAMPLERS 1
#include "world_splat.inc.hlsl"


// *INDENT-OFF*
Texture2D	 t_NormalMap	: register( t0 VK_DESCRIPTOR_SET( 1 ) );
SamplerState s_Sampler		: register( s0 VK_DESCRIPTOR_SET( 2 ) );

struct PS_IN
{
	float4 position		: SV_Position;
	float3 texcoord0	: TEXCOORD0_centroid;
	float3 texcoord1	: TEXCOORD1_centroid;	// WP-RR11: camera-relative world position
	float3 texcoord2	: TEXCOORD2_centroid;
	float3 texcoord3	: TEXCOORD3_centroid;
	float3 texcoord4	: TEXCOORD4_centroid;
	float4 color		: COLOR0;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

void main( PS_IN fragment, out PS_OUT result )
{
	float2 bumpUV = fragment.texcoord0.xy;

	// PSX affine texture mapping
	if( pc.rpPSXDistortions.z > 0.0 )
	{
		bumpUV /= fragment.texcoord0.z;
	}

	float4 bump = t_NormalMap.Sample( s_Sampler, bumpUV ) * 2.0f - 1.0f;

	// TODO sample roughness and put it into the alpha channel

	float3 localNormal;
	localNormal = float3( bump.wy, 0.0f );

	// ---- WP-R0 ( Wave 1A ): guard sqrt against BC5 overshoot, unit-length the world normal so multi-stage
	// blending does not drift, weight only complementary vertex blends ( rpPSXDistortions.w < -1.5 ) and store
	// that weight in alpha; keep exact legacy arithmetic when r_gbufferNormalFix == 0 ( w >= 0.0 ) ----
	if( pc.rpPSXDistortions.w < 0.0 )
	{
		localNormal.z = sqrt( max( 1.0f - dot3( localNormal, localNormal ), 0.0f ) );

		float3 globalNormal;

		// rotate normal into world space
		globalNormal.x = dot3( localNormal, fragment.texcoord2 );
		globalNormal.y = dot3( localNormal, fragment.texcoord3 );
		globalNormal.z = dot3( localNormal, fragment.texcoord4 );
		const float gn2 = dot( globalNormal, globalNormal );
		globalNormal = ( gn2 > 1e-12 ) ? ( globalNormal * rsqrt( gn2 ) ) : float3( 0.0f, 0.0f, 1.0f );

		float alphaOut = 1.0f;
		// WP-RR11: sparse world-splat meniscus normal & roughness write into _currentNormals (0 cost when rpSpecularMatrixT.z <= 0.5)
		[branch]
		if( pc.rpSpecularMatrixT.z > 0.5 )
		{
			const float3 rawNg = float3( fragment.texcoord2.z, fragment.texcoord3.z, fragment.texcoord4.z );
			const float ng2 = dot( rawNg, rawNg );
			const float3 geomN = ( ng2 > 1e-12 ) ? ( rawNg * rsqrt( ng2 ) ) : globalNormal;
			WorldSplatSample ws;
			if( WorldSplatEvaluate( fragment.texcoord1, geomN, globalNormal, float3( 0.0f, 0.0f, 1.0f ), false, s_SplatClamp, s_SplatWrap, ws ) )
			{
				globalNormal = ws.normalWS;
				alphaOut = ( ws.thickness > 0.01 ) ? lerp( 1.0f, ws.roughness, ws.thickness ) : 1.0f;
			}
		}

		const float w = ( pc.rpPSXDistortions.w < -1.5 ) ? saturate( dot( fragment.color.rgb, float3( 0.2126f, 0.7152f, 0.0722f ) ) ) : 1.0f;
		result.color.rgb = ( globalNormal.xyz * 0.5f + 0.5f ) * w;
		result.color.a = alphaOut * w;
	}
	else
	{
		localNormal.z = sqrt( 1.0f - dot3( localNormal, localNormal ) );

		float3 globalNormal;

		// rotate normal into world space
		globalNormal.x = dot3( localNormal, fragment.texcoord2 );
		globalNormal.y = dot3( localNormal, fragment.texcoord3 );
		globalNormal.z = dot3( localNormal, fragment.texcoord4 );

		float alphaOut = 1.0f;
		[branch]
		if( pc.rpSpecularMatrixT.z > 0.5 )
		{
			const float gn2 = dot( globalNormal, globalNormal );
			const float3 unitN = ( gn2 > 1e-12 ) ? ( globalNormal * rsqrt( gn2 ) ) : float3( 0.0f, 0.0f, 1.0f );
			const float3 rawNg = float3( fragment.texcoord2.z, fragment.texcoord3.z, fragment.texcoord4.z );
			const float ng2 = dot( rawNg, rawNg );
			const float3 geomN = ( ng2 > 1e-12 ) ? ( rawNg * rsqrt( ng2 ) ) : unitN;
			WorldSplatSample ws;
			if( WorldSplatEvaluate( fragment.texcoord1, geomN, unitN, float3( 0.0f, 0.0f, 1.0f ), false, s_SplatClamp, s_SplatWrap, ws ) )
			{
				globalNormal = ws.normalWS;
				alphaOut = ( ws.thickness > 0.01 ) ? lerp( 1.0f, ws.roughness, ws.thickness ) : 1.0f;
			}
		}

		// RB: rpColor is white and only used to generate the _fa_ uniform array
		result.color.rgb = ( globalNormal.xyz * 0.5 + 0.5 ) * fragment.color.rgb;// * pc.rpColor;
		result.color.a = alphaOut;
	}
	// ---- END WP-R0 ----
}
