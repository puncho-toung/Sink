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
#include "emitter.inc.hlsl"
// ---- TRACK J ( WP-J9 ) ----
#include "lightkeys.inc.hlsl"
// ---- END TRACK J ----
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
#include "slot_rmaod.inc.hlsl"
#endif
#if defined( USE_SSS ) && USE_SSS
#include "sss_transmission.inc.hlsl"
#endif
#if MS_LIVE
#include "material_slots.inc.hlsl"
#include "wound_cutout.inc.hlsl"
#endif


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
	// ---- MS ( S-b1 C1 ): centroid: the lighting directions are taken inside the covered part of a pixel under MSAA ( a no-op without MSAA ) ----
	centroid float4 texcoord0	: TEXCOORD0_centroid;
	// ---- END MS ----
	float4 texcoord1	: TEXCOORD1_centroid;
	float4 texcoord2	: TEXCOORD2_centroid;
	float4 texcoord3	: TEXCOORD3_centroid;
	float4 texcoord4	: TEXCOORD4_centroid;
	float4 texcoord5	: TEXCOORD5_centroid;
	// ---- MS ( S-b1 C1 ): centroid: the lighting directions are taken inside the covered part of a pixel under MSAA ( a no-op without MSAA ) ----
	centroid float4 texcoord6	: TEXCOORD6_centroid;
	// ---- END MS ----
	float4 color		: COLOR0;
	float3 woundPos0	: TEXCOORD10;
	float3 woundPos1	: TEXCOORD11;
};

struct PS_OUT
{
	float4 color : SV_Target0;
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

#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
	const float2 baseUVdx = ddx( baseUV );
	const float2 baseUVdy = ddy( baseUV );
	const float2 bumpUVdx = ddx( bumpUV );
	const float2 bumpUVdy = ddy( bumpUV );
	const float2 specUVdx = ddx( specUV );
	const float2 specUVdy = ddy( specUV );
	const float3 slotViewTS = SlotSafeNormalize( fragment.texcoord6.xyz, float3( 0.0, 0.0, 1.0 ) );
#if USE_SLOT_MODE == 2
	float2 pomUV;
	float pomH;
	float pomMip;
	float pomFade;
	SlotPomMarch( specUV, specUVdx, specUVdy, slotViewTS, pc.rpSlotParms, t_Specular, s_Material, pomUV, pomH, pomMip, pomFade );
	const float2 pomDelta = pomUV - specUV;
	baseUV += pomDelta;
	bumpUV += pomDelta;
	specUV = pomUV;
	float4 bumpMap =		t_Normal.SampleGrad( s_Material, bumpUV, bumpUVdx, bumpUVdy );
	float4 YCoCG =			t_BaseColor.SampleGrad( s_Material, baseUV, baseUVdx, baseUVdy );
	float4 specMapSRGB =	t_Specular.SampleGrad( s_Material, specUV, specUVdx, specUVdy );
#else
	float4 specMapSRGB =	t_Specular.SampleGrad( s_Material, specUV, specUVdx, specUVdy );
	if( int( pc.rpSlotParms.w + 0.5 ) == SLOT_KIND_OFFSET )
	{
		const float2 offDelta = SlotOffsetUV( specUV, slotViewTS, specMapSRGB.a, pc.rpSlotParms.x ) - specUV;
		baseUV += offDelta;
		bumpUV += offDelta;
	}
	float4 bumpMap =		t_Normal.SampleGrad( s_Material, bumpUV, bumpUVdx, bumpUVdy );
	float4 YCoCG =			t_BaseColor.SampleGrad( s_Material, baseUV, baseUVdx, baseUVdy );
#endif
	float4 emUser2 =		pc.rpUser2;
#if USE_SLOT_MODE == 1
	if( int( pc.rpSlotParms.w + 0.5 ) == SLOT_KIND_CAUSTICS && ( int( pc.rpUser0.y + 0.5 ) >> 6 ) == EMP_CAUSTIC )
	{
		emUser2.x *= saturate( specMapSRGB.a * saturate( pc.rpSlotParms.x ) );
	}
#endif
	float3 lightFalloffRGB;
	float3 lightProjRGB;
	bool emEarlyOut;
	bool emOn = EMEvaluate(
		fragment.texcoord2, fragment.texcoord3,
		pc.rpUser0, pc.rpUser1, emUser2,
		lightFalloffRGB, lightProjRGB, emEarlyOut);
	if (!emOn)
	{
		lightFalloffRGB = idtex2Dproj(s_Lighting, t_LightFalloff, fragment.texcoord2).xyz;
		lightProjRGB = idtex2Dproj(s_Lighting, t_LightProjection, fragment.texcoord3).xyz;
	}
#else
	float4 bumpMap =		t_Normal.Sample( s_Material, bumpUV );
    float3 lightFalloffRGB;
    float3 lightProjRGB;
    //puncho start - the emitter path, else the light's textures
    bool emEarlyOut;
    bool emOn = EMEvaluate(
        fragment.texcoord2, fragment.texcoord3,
        pc.rpUser0, pc.rpUser1, pc.rpUser2,
        lightFalloffRGB, lightProjRGB, emEarlyOut);
    if (!emOn)
    {
    // legacy path
        lightFalloffRGB = idtex2Dproj(s_Lighting, t_LightFalloff, fragment.texcoord2).xyz;
        lightProjRGB = idtex2Dproj(s_Lighting, t_LightProjection, fragment.texcoord3).xyz;
    }
    //puncho end
	float4 YCoCG =			t_BaseColor.Sample( s_Material, baseUV );
	float4 specMapSRGB =	t_Specular.Sample( s_Material, specUV );
#endif

	float3 lightVector = normalize( fragment.texcoord0.xyz );
	float3 viewVector = normalize( fragment.texcoord6.xyz );
	// rpShading.z bit 9 ( 512 ): the base color is BC7_SRGB, hardware-linearized on sample ( no YCoCg decode, no sRGB conversion )
	const bool baseColorIsLinearBC7 = ( uint( pc.rpShading.z + 0.5 ) & 512u ) != 0u;
	float3 diffuseMap = baseColorIsLinearBC7 ? YCoCG.rgb : sRGBToLinearRGB( ConvertYCoCgToRGB( YCoCG ) );

	float3 localNormal;
	// RB begin
#if USE_NORMAL_FMT_RGB8
	localNormal.xy = bumpMap.rg - 0.5;
#else
	localNormal.xy = bumpMap.wy - 0.5;
#endif
	// RB end
	localNormal.z = sqrt( abs( dot( localNormal.xy, localNormal.xy ) - 0.25 ) );
	localNormal = normalize( localNormal );
	// ---- MS ( T1 ) + TRACK J ( WP-J12 ) ----
#if MS_LIVE || MS_DEF
	// interaction.vs.hlsl transforms light/view into tangent space and has no world Ng interpolant; the tangent-space
	// half-vector rotates with smooth TBN curvature ( |dH_ts| == |dNg| at specular highlights ), evaluated in uniform flow.
	const float3 aaHvRaw = lightVector + viewVector;
	const float aaHvLen2 = dot( aaHvRaw, aaHvRaw );
	const float3 aaHalfVec = ( aaHvLen2 > 1e-8 ) ? ( aaHvRaw * rsqrt( aaHvLen2 ) ) : float3( 0.0, 0.0, 1.0 );
#endif
#if MS_LIVE
	const uint shadingSwitches = uint( round( pc.rpShading.z ) );
	const bool t1On = ( shadingSwitches & 8u ) != 0u;
	const bool nvOn = ( shadingSwitches & 16u ) != 0u;
	const bool specAAOn = t1On || nvOn;
	float xSpecAdd = 0.0;
	[branch]
	if( t1On )
	{
		xSpecAdd = min( SpecularAAKernel( localNormal, pc.rpShadingTune.w ) + SpecularAAKernel( aaHalfVec, pc.rpShadingTune.w ), 0.18 );
	}
	// WP-J12b: the stretched pair's widening, wx along the tangent and wy along the bitangent, decided once per pixel
	bool nvStretched = false;
	float nvWideX = 0.0;
	float nvWideY = 0.0;
#if !USE_NORMAL_FMT_RGB8
	// WP-J12: the bumpiness the normal map's mip lost ( red, where the decode above leaves it free; the test is the
	// decode's own, as this program's permutations may define USE_NORMAL_FMT_RGB8 as 0 ), added to T1's in GGX's alpha
	// squared under the one cap
	if( nvOn )
	{
		// WP-J12b: with bit 32 ( set only beside bit 16 ), its direction from blue of the same sample
		if( ( shadingSwitches & 32u ) != 0u )
		{
			nvStretched = NormalVarianceAxes( xSpecAdd, bumpMap.x, bumpMap.z, nvWideX, nvWideY );
		}
		xSpecAdd = min( xSpecAdd + NormalVarianceKernel( bumpMap.x ), 0.18 );
	}
#endif
#elif MS_DEF
	// the _def rows: Distant Bump Roughness on, round ( the _ext arm's bit 16, bit 32 off; 2026-12-01 ), and T1 on ( bit 8,
	// the owner's defaults of 2026-12-05; its strength in the lane the _ext arm reads ): the same widening, no switch read
	float xSpecAdd = min( SpecularAAKernel( localNormal, pc.rpShadingTune.w ) + SpecularAAKernel( aaHalfVec, pc.rpShadingTune.w ), 0.18 );
#if !USE_NORMAL_FMT_RGB8
	xSpecAdd = min( xSpecAdd + NormalVarianceKernel( bumpMap.x ), 0.18 );
#endif
#endif
	// ---- END MS / TRACK J ----
#if MS_LIVE
	float woundBloodMask = 0.0;
	float woundBloodRoughness = 0.06;
	const float woundClip = WoundEvalFragment( fragment.woundPos0, fragment.woundPos1, asuint( pc.rpJointOffset.y ), s_Material, woundBloodMask, woundBloodRoughness );
	clip( woundClip );
#endif

	// View-dependent normal contrast
	// ---- MS ( S-b2 BUMP ) ----
#if MS_LIVE
	const float vdContrastMin = 1.0 + ( 0.8 - 1.0 ) * pc.rpShading.w;
	const float vdContrastMax = 1.0 + ( 1.2 - 1.0 ) * pc.rpShading.w;
#elif !MS_DEF
    const float vdContrastMin = 0.8; // contrast head-on  (1.0 = no change, <1 flattens, >1 amplifies)
    const float vdContrastMax = 1.2; // contrast at grazing
#endif
	// ---- END MS ----
#if !MS_DEF
{
        float NdotV = saturate(viewVector.z);
        float grazing = 1.0 - NdotV; // 0 head-on, 1 grazing
        float contrast = lerp(vdContrastMin, vdContrastMax, grazing);
        localNormal.xy *= contrast;
        localNormal = normalize(localNormal);
    }
#else
	// the _def rows ( the owner's defaults of 2026-12-05 ): r_normalContrastScale 0, a flat contrast of 1. What is left of the
	// block is its normalize, kept so the defaults draw what the _ext arm draws at 0
	localNormal = normalize( localNormal );
#endif

	// traditional very dark Lambert light model used in Doom 3
	float ldotN = saturate( dot3( localNormal, lightVector ) );

#if defined(USE_HALF_LAMBERT)
	// RB: http://developer.valvesoftware.com/wiki/Half_Lambert
	float halfLdotN = dot3( localNormal, lightVector ) * 0.5 + 0.5;
	halfLdotN *= halfLdotN;

	// tweak to not loose so many details
	float lambert = lerp( ldotN, halfLdotN, 0.5 );
#else
	float lambert = ldotN;
#endif
	// ---- MS ( S-a F1 ) ----
	if( emEarlyOut || lambert <= 0.0 )
	{
		result.color = float4( 0.0, 0.0, 0.0, 1.0 );
		return;
	}
	// ---- END MS ----


	// ---- MS ( S1; the _def rows keep the guard the defaults have had since S-b2: no NaN where L = -V ) ----
#if MS_LIVE || MS_DEF
	const float3 hvRaw = lightVector + viewVector;
	const float hvLen2 = dot( hvRaw, hvRaw );
	float3 halfAngleVector = ( hvLen2 > 1e-8 ) ? ( hvRaw * rsqrt( hvLen2 ) ) : localNormal;
#else
	float3 halfAngleVector = normalize( lightVector + viewVector );
#endif
	// ---- END MS ----
	float hdotN = clamp( dot3( halfAngleVector, localNormal ), 0.0, 1.0 );

	// RB: roughness 0 somehow is not shiny so we clamp it
#if MS_LIVE
	float3 baseColor = diffuseMap;
	float wearRoughShift;
	float retroMask;
	MatSlotApplyDiffuse( shadingSwitches, pc.rpDiffuseSlotParms, YCoCG.a, baseColor, wearRoughShift, retroMask );
	const uint specGMode = MatSlotSpecGMode( shadingSwitches );
	const float specGMask = specMapSRGB.g;
	float metallic = MatSlotResolveMetallic( shadingSwitches, pc.rpSpecGParms, specGMask );
	float roughness = clamp( max( 0.045, ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w ) ) + wearRoughShift, 0.045, 1.0 );
	MatSlotApplyPbrStatus( asuint( pc.rpJointOffset.z ), baseColor, metallic, roughness );
	WoundApplyWetBlood( woundBloodMask, woundBloodRoughness, baseColor, metallic, roughness );
	if( specAAOn )
	{
		roughness = ApplySpecularAA( roughness, xSpecAdd );
	}
#else
	float roughness = max( 0.045, ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w ) );
#if MS_DEF
	roughness = ApplySpecularAA( roughness, xSpecAdd );		// the _def rows: J12 on by ruling
#endif
	const float metallic = specMapSRGB.g;
	const float3 baseColor = diffuseMap;
#endif

	// the vast majority of real-world materials (anything not metal or gems) have F(0)
	// values in a very narrow range (~0.02 - 0.08)

	// approximate non-metals with linear RGB 0.04 which is 0.08 * 0.5 (default in UE4)
	const float3 dielectricColor = _float3( 0.04 );

#if ( defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0 ) || ( defined( USE_SSS ) && USE_SSS )
	const bool slotNoSpec = all( pc.rpSpecularModifier.xyz <= 0.0 ) && ( ( uint( round( pc.rpShading.z ) ) & 256u ) == 0u );
	float3 diffuseColor = slotNoSpec ? baseColor : ( baseColor * ( 1.0 - metallic ) );
#elif MS_LIVE
	const bool slotNoSpec = ( ( shadingSwitches & 0x7000u ) != 0u ) && all( pc.rpSpecularModifier.xyz <= 0.0 ) && ( ( shadingSwitches & 256u ) == 0u );
	float3 diffuseColor = slotNoSpec ? baseColor : ( baseColor * ( 1.0 - metallic ) );
#else
	float3 diffuseColor = baseColor * ( 1.0 - metallic );
#endif
	float3 specularColor = lerp( dielectricColor, baseColor, metallic );

	// RB FIXME or not: compensate r_lightScale 3 and the division of Pi
	//lambert *= 1.3;
	// see http://seblagarde.wordpress.com/2012/01/08/pi-or-not-to-pi-in-game-lighting-equation/
	//lambert /= PI;

	// pc.rpDiffuseModifier contains light color multiplier
    //puncho start - emitter output is linear; a light texture is sRGB-authored and decoded
    float3 lightColor = emOn ? (lightProjRGB * lightFalloffRGB)
                             : sRGBToLinearRGB(lightProjRGB * lightFalloffRGB);
    //puncho end

	float vdotN = clamp( dot3( viewVector, localNormal ), 0.0, 1.0 );
	float vdotH = clamp( dot3( viewVector, halfAngleVector ), 0.0, 1.0 );
	float ldotH = clamp( dot3( lightVector, halfAngleVector ), 0.0, 1.0 );


    float rr = roughness * roughness;
    float rrrr = rr * rr;

	// ---- MS ( A2 ) ----
#if MS_LIVE
	float D;
	float Vis;
	const float aniso = ( ( uint( pc.rpShading.z ) & 4u ) != 0u ) ? pc.rpSpecularModifier.w : 0.0;
	// ---- TRACK J ( WP-J12b; fix F1, F2 ) ----
	// the stretched pair, faded in from the round one ( NormalVarianceAlphas ): where the two alphas are equal the pixel
	// takes the round lines below
	float nvAlphaX = 0.0;
	float nvAlphaY = 0.0;
	[branch]
	if( nvStretched )
	{
		NormalVarianceAlphas( rrrr, xSpecAdd, nvWideX, nvWideY, nvAlphaX, nvAlphaY );
	}
	const bool nvAniso = ( nvAlphaX != nvAlphaY );
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J10 ): the lamp's highlight, Karis's representative point ( BRDF.inc.hlsl, LampSpecHalfVector ), in this
	// _ext twin only: a light with a lamp draws with it ( DrawSingleInteraction's drawLamp ), so the _def and plain rows keep
	// today's code and registers. rpLocalLightOrigin.w holds the lamp, uniform for the draw: its radius R, s = R / d; on a
	// parallel light MINUS s, sin of the sun's angular radius ( the sign for interaction.ps.hlsl, which has no parallel
	// permutation ). The distance is the tangent-space light vector's length, in the model's units.
	// A draw without a lamp takes today's D in every arm's else ----
	const bool lampOn = pc.rpLocalLightOrigin.w != 0.0;
	float lampS = 0.0;
	float3 lampH = halfAngleVector;
	float lampHdotN = hdotN;
	[branch]
	if( lampOn )
	{
		lampS = ( pc.rpLocalLightOrigin.w < 0.0 ) ? -pc.rpLocalLightOrigin.w : pc.rpLocalLightOrigin.w * rsqrt( max( dot3( fragment.texcoord0.xyz, fragment.texcoord0.xyz ), 1e-6 ) );
		lampS = LampGrazingFade( lampS, vdotN );		// a point light as the view grazes ( BRDF.inc.hlsl )
		float lampVdotHUnused;
		LampSpecHalfVector( lightVector, viewVector, localNormal, vdotN, lampS, lampH, lampHdotN, lampVdotHUnused );
	}
	// ---- END TRACK J ----
	[branch]
	if( aniso != 0.0 )
	{
		float ax, ay;
		float3 anisoT, anisoB;
		AnisoRoughness( rr, aniso, ax, ay );
		// ---- TRACK J ( WP-J12b ) ----
		[branch]
		if( nvAniso )
		{
			// the material's pair on the stretched one: each axis's alpha times ( 1 +- the material's anisotropy ), A2's
			// visibility kept, so where the two axes agree this is the line above
			float unused;
			AnisoRoughness( nvAlphaX, aniso, ax, unused );
			AnisoRoughness( nvAlphaY, aniso, unused, ay );
		}
		// ---- END TRACK J ----
		AnisoFrameTS( localNormal, anisoT, anisoB );
		// ---- TRACK J ( WP-J10 ): a lamp's D at its representative half vector, times ( ax ay ) / ( ax' ay' ); the visibility stays ----
		[branch]
		if( lampOn )
		{
			const float lampAx = min( ax + 0.5 * lampS, 1.0 );
			const float lampAy = min( ay + 0.5 * lampS, 1.0 );
			D = Distribution_GGX_Aniso( lampHdotN, dot3( anisoT, lampH ), dot3( anisoB, lampH ), ax, ay ) * ( ( ax * ay ) / ( lampAx * lampAy ) );
		}
		else
		// ---- END TRACK J ----
		{
			D = Distribution_GGX_Aniso( hdotN, dot3( anisoT, halfAngleVector ), dot3( anisoB, halfAngleVector ), ax, ay );
		}
		Vis = Visibility_SmithGGXAniso( vdotN, ldotN, dot3( anisoT, viewVector ), dot3( anisoB, viewVector ), dot3( anisoT, lightVector ), dot3( anisoB, lightVector ), ax, ay );
	}
	else
	{
		// ---- TRACK J ( WP-J12b ) ----
		[branch]
		if( nvAniso )
		{
			// D from the stretched pair in A2's frame; the visibility stays the round one ( below ), and the pair starts
			// from the round alpha, so D has no step where a pixel enters this branch
			float3 anisoT, anisoB;
			AnisoFrameTS( localNormal, anisoT, anisoB );
			// ---- TRACK J ( WP-J10 ): the lamp, as in the anisotropic arm above ----
			[branch]
			if( lampOn )
			{
				const float lampAx = min( nvAlphaX + 0.5 * lampS, 1.0 );
				const float lampAy = min( nvAlphaY + 0.5 * lampS, 1.0 );
				D = Distribution_GGX_Aniso( lampHdotN, dot3( anisoT, lampH ), dot3( anisoB, lampH ), nvAlphaX, nvAlphaY ) * ( ( nvAlphaX * nvAlphaY ) / ( lampAx * lampAy ) );
			}
			else
			// ---- END TRACK J ----
			{
				D = Distribution_GGX_Aniso( hdotN, dot3( anisoT, halfAngleVector ), dot3( anisoB, halfAngleVector ), nvAlphaX, nvAlphaY );
			}
		}
		else
		// ---- END TRACK J ----
		{
			// ---- TRACK J ( WP-J10 ): the lamp, as in the anisotropic arm above ----
			[branch]
			if( lampOn )
			{
				D = LampSpecD( rr, rrrr, lampHdotN, lampS, 3.14159f );
			}
			else
			// ---- END TRACK J ----
			{
				float D_denom = (hdotN * hdotN) * (rrrr - 1.0) + 1.0;
				D = rrrr / (3.14159f * D_denom * D_denom);
			}
		}
		Vis = Visibility_SmithGGXHammon(vdotN, ldotN, rr);
	}
#else
	// Disney/GGX NDF
    float D_denom = (hdotN * hdotN) * (rrrr - 1.0) + 1.0;
    float D = rrrr / (3.14159f * D_denom * D_denom);

	// Hammon height-correlated Smith G2 approximation
    float Vis = Visibility_SmithGGXHammon(vdotN, ldotN, rr);
#endif
	// ---- END MS ----

	// Schlick Fresnel at the micro-facet vdotH is deliberate
    float3 F = Fresnel_Schlick(specularColor, vdotH);

	// ---- TRACK J ( WP-J10 ): a lamp's highlight takes the Fresnel of its own microfacet; plain point lights apply the grazing firefly guard ----
#if MS_LIVE
	float3 specularLight;
	[branch]
	if( lampOn )
	{
		const float3 specF = Fresnel_Schlick( specularColor, clamp( dot3( viewVector, lampH ), 0.0, 1.0 ) );
		specularLight = D * Vis * specF * ldotN * pc.rpSpecularModifier.rgb;
	}
	else
	{
		const float ptGrazing = smoothstep( 0.0, 0.05, vdotN ) * smoothstep( 0.0, 0.02, ldotN );
		specularLight = ( min( D * Vis, 256.0 ) * ptGrazing ) * F * ldotN * pc.rpSpecularModifier.rgb;
	}
#else
	const float ptGrazing = smoothstep( 0.0, 0.05, vdotN ) * smoothstep( 0.0, 0.02, ldotN );
	float3 specularLight = ( min( D * Vis, 256.0 ) * ptGrazing ) * F * ldotN * pc.rpSpecularModifier.rgb;
#endif
	// ---- END TRACK J ----

	// multiple-scattering energy compensation  no DFG LUT in the direct path
    float singleScatterEnergy = EnvBRDFEnergyApprox(roughness, vdotN);
    float3 energyCompensation = 1.0 + specularColor * (1.0 / max(singleScatterEnergy, 1e-3) - 1.0);
    specularLight *= energyCompensation;

	// ---- WP-RETRO ( Wave 1A ) ----
#if MS_LIVE
	[branch]
	if( ( ( uint( pc.rpShading.z ) & 64u ) != 0u ) && ( pc.rpDiffuseModifier.w >= 1.0 ) )
	{
		specularLight = RetroDirectSpecular(
			specularLight, localNormal, lightVector, viewVector, vdotN, ldotN,
			Vis, rr, rrrr, specularColor, pc.rpSpecularModifier.rgb, energyCompensation,
			3.14159f, lampOn, lampS, aniso, nvAniso, nvAlphaX, nvAlphaY, pc.rpDiffuseModifier.w,
			( MatSlotDiffuseMode( shadingSwitches ) == MAT_SLOT_DIFFUSE_RETRO ) ? retroMask : 1.0 );
	}
#endif
	// ---- END WP-RETRO ----
	// ---- WP-RR10: retroEyeGlow (dark-room animal tapetum sheen; obeys direct light attenuation) ----
#if MS_LIVE
	[branch]
	if( pc.rpDiffuseModifier.w < 0.0 )
	{
		const float retroEyeLobe = pow( saturate( vdotN ), 30.0 ) * ( -pc.rpDiffuseModifier.w ) * ldotN;
		specularLight += baseColor * retroEyeLobe * pc.rpDiffuseModifier.xyz;
	}
#endif
	// ---- END WP-RR10 ----

#if 0
	result.color = float4( _float3( VFapprox ), 1.0 );
	return;
#endif

	//float3 diffuseColor = mix( diffuseMap, F0, metal ) * pc.rpDiffuseModifier.xyz;
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 1
	float ldotNDiff = lambert;
	if( int( pc.rpSlotParms.w + 0.5 ) == SLOT_KIND_CURVATURE )
	{
		ldotNDiff = SlotCurvatureLdotN( lambert, specMapSRGB.a, pc.rpSlotParms.x, pc.rpSlotParms.y );
	}
#if MS_LIVE
	float3 diffuseLight;
	[branch]
	if( specGMode == MAT_SLOT_SPECG_SSS )
	{
		diffuseLight = diffuseColor * SssFrontSlotWrap( localNormal, lightVector, specGMask, pc.rpSpecGParms.x, pc.rpSpecGParms.y, ldotNDiff ) * ( pc.rpDiffuseModifier.xyz );
	}
	else
	{
		diffuseLight = diffuseColor * ldotNDiff * ( pc.rpDiffuseModifier.xyz );
	}
#else
	float3 diffuseLight = diffuseColor * ldotNDiff * ( pc.rpDiffuseModifier.xyz );
#endif
#elif defined( USE_SSS ) && USE_SSS
	float3 ldotNDiffRGB = float3( lambert, lambert, lambert );
	if( pc.rpSlotParms.x > 0.0 )
	{
		ldotNDiffRGB = SssFrontSlotWrap( localNormal, lightVector, specMapSRGB.a, pc.rpSlotParms.x, pc.rpSlotParms.y, lambert );
	}
#if MS_LIVE
	else if( specGMode == MAT_SLOT_SPECG_SSS )
	{
		ldotNDiffRGB = SssFrontSlotWrap( localNormal, lightVector, specGMask, pc.rpSpecGParms.x, pc.rpSpecGParms.y, lambert );
	}
#endif
	float3 diffuseLight = diffuseColor * ldotNDiffRGB * ( pc.rpDiffuseModifier.xyz );
#else
#if MS_LIVE
	float3 diffuseLight;
	[branch]
	if( specGMode == MAT_SLOT_SPECG_SSS )
	{
		diffuseLight = diffuseColor * SssFrontSlotWrap( localNormal, lightVector, specGMask, pc.rpSpecGParms.x, pc.rpSpecGParms.y, lambert ) * ( pc.rpDiffuseModifier.xyz );
	}
	else
	{
		diffuseLight = diffuseColor * lambert * ( pc.rpDiffuseModifier.xyz );
	}
#else
	float3 diffuseLight = diffuseColor * lambert * ( pc.rpDiffuseModifier.xyz );
#endif
#endif
	// ---- MS ( S1 ) ----
#if MS_LIVE
	const int diffuseModel = int( pc.rpShading.x + 0.5 );
	[branch]
	if( diffuseModel > 0 )
	{
		diffuseLight *= DiffuseModelFactor( diffuseModel, pc.rpShading.y, ldotN, vdotN, dot3( lightVector, viewVector ), ldotH, hdotN, roughness );
	}
#endif
	// ---- END MS ----

	// ---- MS ( S3 ) ----
#if MS_LIVE
	if( ( ( uint( pc.rpShading.z ) & 2u ) != 0u ) && ( diffuseModel < 3 ) && any( pc.rpSpecularModifier.rgb > 0.0 ) )
	{
		diffuseLight *= saturate( 1.0 - F );
	}
#elif MS_DEF
	// the _def rows: S3 on by ruling, the diffuse model Lambert
	if( any( pc.rpSpecularModifier.rgb > 0.0 ) )
	{
		diffuseLight *= saturate( 1.0 - F );
	}
#endif
	// ---- END MS ----
	// ---- WP-BC7-SLOTS ( Stage 2 ): specSlot sheen / clearcoat, matching lightrecord.inc.hlsl ----
#if MS_LIVE
	[branch]
	if( specGMode == MAT_SLOT_SPECG_SHEEN && any( pc.rpSpecularModifier.rgb > 0.0 ) )
	{
		float3 sheenColor;
		float sheenRough;
		float sheenStr;
		MatSlotUnpackSheen( pc.rpSpecGParms, sheenColor, sheenRough, sheenStr );
		const float sheenMask = saturate( specGMask * sheenStr );
		[branch]
		if( sheenMask > 0.0 )
		{
			diffuseLight *= MatSlotSheenDiffuseAtten( sheenColor, sheenMask, vdotN, sheenRough );
			specularLight += MatSlotEvalSheenDirect( sheenColor, sheenRough, sheenMask, hdotN, ldotN, vdotN ) * ldotN * pc.rpSpecularModifier.rgb;
		}
	}
	else if( specGMode == MAT_SLOT_SPECG_CLEARCOAT && any( pc.rpSpecularModifier.rgb > 0.0 ) )
	{
		const float coatMask = saturate( specGMask * pc.rpSpecGParms.x );
		[branch]
		if( coatMask > 0.001 )
		{
			const float coatRough = MatSlotCoatRoughness( pc.rpSpecGParms, specAAOn, xSpecAdd );
			const float coatAtten = MatSlotCoatDirectAtten( coatMask, vdotN, ldotN );
			diffuseLight *= coatAtten;
			specularLight *= coatAtten;
			const float coatLampVdotH = lampOn ? clamp( dot3( viewVector, lampH ), 0.0, 1.0 ) : vdotH;
			specularLight += MatSlotEvalCoatDirect( coatMask, coatRough, hdotN, ldotN, vdotN, vdotH, lampOn, lampHdotN, coatLampVdotH, lampS, 3.14159f ) * ldotN * pc.rpSpecularModifier.rgb;
		}
	}
#endif
	// ---- END WP-BC7-SLOTS ----
	// ---- MS ( S2 ) ----
#if MS_LIVE
	if( ( uint( pc.rpShading.z ) & 1u ) != 0u )
	{
		const float facingGate = saturate( 1.0 + MS_FACING_STEEPNESS * lightVector.z );
		diffuseLight *= facingGate;
		specularLight *= facingGate;
	}
#elif MS_DEF
	{
		// the _def rows: S2 on by ruling
		const float facingGate = saturate( 1.0 + MS_FACING_STEEPNESS * lightVector.z );
		diffuseLight *= facingGate;
		specularLight *= facingGate;
	}
#endif
	// ---- END MS ----

	float3 color = ( diffuseLight + specularLight ) * lightColor * fragment.color.rgb;

	// ---- TRACK J ( WP-J9 ): the AO microshadow, as LL_EvaluateRecord's ( lightrecord.inc.hlsl ): the same two calls, the same
	// two tests, on today's product. rpPSXDistortions.w is r_aoMicroShadows ----
	[branch]
	if( pc.rpPSXDistortions.w > 0.0 )
	{
		const float microCone = LK_MicroShadowCone( specMapSRGB.b, rrrr );
		if( microCone > 0.0 )
		{
			color *= LK_MicroShadow( microCone, vdotN, ldotN, pc.rpPSXDistortions.w );
		}
	}
	// ---- END TRACK J ----

	result.color.rgb = color;
	result.color.a = 1.0;

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	// V5: the light is added ( ONE, ONE ), so the fog dims it by the transmittance to the glass; the fog's own light behind
	// the glass is the apply's
	result.color.rgb *= FroxelFogSamplePixel( fragment.position.xy, FroxelFogPixelViewDepth( fragment.position ) ).a;
#endif
}
