/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2024 Robert Beckebans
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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "global_inc.hlsl"
#include "renderParmSet10.inc.hlsl"
#include "BRDF.inc.hlsl"
#include "material_slots.inc.hlsl"
#include "wound_cutout.inc.hlsl"


// *INDENT-OFF*
Texture2D				t_Normal			: register( t0 VK_DESCRIPTOR_SET( 1 ) );
Texture2D				t_Specular			: register( t1 VK_DESCRIPTOR_SET( 1 ) );
Texture2D				t_BaseColor			: register( t2 VK_DESCRIPTOR_SET( 1 ) );

Texture2D				t_LightFalloff		: register( t3 VK_DESCRIPTOR_SET( 2 ) );
Texture2D				t_LightProjection	: register( t4 VK_DESCRIPTOR_SET( 2 ) );

SamplerState			s_Material : register( s0 VK_DESCRIPTOR_SET( 3 ) ); // for the normal/specular/basecolor
SamplerState 			s_Lighting : register( s1 VK_DESCRIPTOR_SET( 3 ) ); // for sampling the jitter

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	// the froxel fog permutation ( D33 ): the lit glass after the fog view's apply ( V5, D83 ); the fog set is the fifth
#define FROXEL_FOG_SET 4
#include "froxel_fog.inc.hlsl"
#endif

struct PS_IN
{
	float4 position		: SV_Position;
//	float4 texcoord0		: TEXCOORD0_centroid;
	float4 texcoord1		: TEXCOORD1_centroid;
	float4 texcoord2		: TEXCOORD2_centroid;
	float4 texcoord3		: TEXCOORD3_centroid;
	float4 texcoord4		: TEXCOORD4_centroid;
	float4 texcoord5		: TEXCOORD5_centroid;
	float4 texcoord6		: TEXCOORD6_centroid;
	float4 color			: COLOR0;
	float3 woundPos0		: TEXCOORD10;
	float3 woundPos1		: TEXCOORD11;
};

struct PS_OUT
{
	half4 color : SV_Target0;
};
// *INDENT-ON*

void main( PS_IN fragment, out PS_OUT result )
{
	float2 baseUV = fragment.texcoord4.xy;
	float2 bumpUV = fragment.texcoord1.xy;
	float2 specUV = fragment.texcoord5.xy;

	// PSX affine texture mapping
	if( pc.rpPSXDistortions.z > 0.0 )
	{
		baseUV /= fragment.texcoord1.z;
		bumpUV /= fragment.texcoord1.z;
		specUV /= fragment.texcoord1.z;
	}

	float4 bumpMap =		t_Normal.Sample( s_Material, bumpUV );
    float3 lightFalloffRGB;
    float3 lightProjRGB;
    //puncho start - the light's textures only: this program is bound only for an ambient light
    // material, and an emitter's material is lights/defaultPointLight
    lightFalloffRGB = idtex2Dproj(s_Lighting, t_LightFalloff, fragment.texcoord2).xyz;
    lightProjRGB = idtex2Dproj(s_Lighting, t_LightProjection, fragment.texcoord3).xyz;
    //puncho end

	float4 YCoCG =			t_BaseColor.Sample( s_Material, baseUV );
	float4 specMapSRGB =	t_Specular.Sample( s_Material, specUV );

	const float3 ambientLightVector = half3( 0.5f, 9.5f - 0.385f, 0.8925f );
	float3 lightVector = normalize( ambientLightVector );
	// rpShading.z bit 9 ( 512 ): the base color is BC7_SRGB, hardware-linearized on sample ( no YCoCg decode, no sRGB conversion )
	const bool baseColorIsLinearBC7 = ( uint( pc.rpShading.z + 0.5 ) & 512u ) != 0u;
	float3 diffuseMap = baseColorIsLinearBC7 ? YCoCG.rgb : sRGBToLinearRGB( ConvertYCoCgToRGB( YCoCG ) );

	float woundBloodMask = 0.0;
	float woundBloodRoughness = 0.06;
	const float woundClip = WoundEvalFragment( fragment.woundPos0, fragment.woundPos1, asuint( pc.rpJointOffset.y ), s_Material, woundBloodMask, woundBloodRoughness );
	clip( woundClip );

	float3 localNormal;
	// RB begin
#if defined(USE_NORMAL_FMT_RGB8)
	localNormal.xy = bumpMap.rg - 0.5;
#else
	localNormal.xy = bumpMap.wy - 0.5;
#endif
	// RB end
	localNormal.z = sqrt( abs( dot( localNormal.xy, localNormal.xy ) - 0.25 ) );
	localNormal = normalize( localNormal );

	// traditional very dark Lambert light model used in Doom 3
	float ldotN = saturate( dot3( localNormal, lightVector ) );
	
	// View-dependent normal contrast
    float3 viewVector = normalize(fragment.texcoord6.xyz);
    const float vdContrastMin = 1.0;
    const float vdContrastMax = 1.4;
{
        float NdotV = saturate(viewVector.z);
        float grazing = 1.0 - NdotV;
        float contrast = lerp(vdContrastMin, vdContrastMax, grazing);
        localNormal.xy *= contrast;
        localNormal = normalize(localNormal);
    }

#if defined(USE_HALF_LAMBERT)
	// RB: http://developer.valvesoftware.com/wiki/Half_Lambert
	float halfLdotN = dot3( localNormal, lightVector ) * 0.5 + 0.5;
	halfLdotN *= halfLdotN;
	float lambert = halfLdotN;
#else
	float lambert = ldotN;
#endif

    const uint shadingSwitches = uint( round( pc.rpShading.z ) );
    float3 baseColor = diffuseMap;
    float wearRoughShift;
    float retroMaskUnused;
    MatSlotApplyDiffuse( shadingSwitches, pc.rpDiffuseSlotParms, YCoCG.a, baseColor, wearRoughShift, retroMaskUnused );

    float roughness = saturate( ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w ) + wearRoughShift );
    float metallic  = MatSlotResolveMetallic( shadingSwitches, pc.rpSpecGParms, specMapSRGB.g );
    MatSlotApplyPbrStatus( asuint( pc.rpJointOffset.z ), baseColor, metallic, roughness );
    WoundApplyWetBlood( woundBloodMask, woundBloodRoughness, baseColor, metallic, roughness );
    float3 diffuseColor = baseColor * (pc.rpDiffuseModifier.xyz);
    float ao        = specMapSRGB.b;

    float3 F0 = lerp( _float3( 0.04 ), baseColor, metallic );

    float vDotN = saturate( dot3( viewVector, localNormal ) );
    float3 kS = Fresnel_SchlickRoughness( F0, vDotN, roughness );

    float specAO = ComputeSpecularAO( vDotN, ao, roughness );
    float3 specularColor = kS * specAO * ( pc.rpSpecularModifier.xyz );

    // metals have no diffuse
    diffuseColor *= ( 1.0 - metallic );
	
    float3 lightColor = sRGBToLinearRGB(lightProjRGB * lightFalloffRGB);

	result.color.xyz = ( diffuseColor + specularColor ) * lightColor * fragment.color.xyz;
	result.color.w = 1.0;

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	// V5: the light is added ( ONE, ONE ), so the fog dims it by the transmittance to the glass; the fog's own light behind
	// the glass is the apply's
	result.color.rgb *= FroxelFogSamplePixel( fragment.position.xy, FroxelFogPixelViewDepth( fragment.position ) ).a;
#endif
}
