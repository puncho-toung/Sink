/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2024 Robert Beckebans
Copyright (C) 2020 Panos Karabelas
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
#include "renderParmSet11.inc.hlsl"
#include "BRDF.inc.hlsl"
#include "emitter.inc.hlsl"
// ---- TRACK J ( WP-J9 ) ----
#include "lightkeys.inc.hlsl"
// ---- END TRACK J ----
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
#include "slot_rmaod.inc.hlsl"
#endif
// ---- MS ( S-a F2 ) ----
#include "vogel.inc.hlsl"
// ---- END MS ----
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
#if USE_SHADOW_ATLAS
Texture2D				t_ShadowAtlas		: register( t5 VK_DESCRIPTOR_SET( 2 ) );
Texture2D				t_ShadowCacheAtlas	: register( t7 VK_DESCRIPTOR_SET( 2 ) );
#else
Texture2DArray<float>	t_ShadowMapArray	: register( t5 VK_DESCRIPTOR_SET( 2 ) );
#endif
Texture2D				t_Jitter			: register( t6 VK_DESCRIPTOR_SET( 2 ) );

SamplerState			s_Material : register( s0 VK_DESCRIPTOR_SET( 3 ) ); // for the normal/specular/basecolor
SamplerState 			s_Lighting : register( s1 VK_DESCRIPTOR_SET( 3 ) ); // for sampling the jitter
SamplerComparisonState  s_Shadow   : register( s2 VK_DESCRIPTOR_SET( 3 ) ); // for the depth shadow map sampler with a compare function
SamplerState 			s_Jitter   : register( s3 VK_DESCRIPTOR_SET( 3 ) ); // for sampling the jitter
#if defined( USE_LIGHTFROXEL ) && USE_LIGHTFROXEL
StructuredBuffer<float4> t_LightFroxelRows	: register( t8 VK_DESCRIPTOR_SET( 2 ) );
Texture3D<float>		 t_LightFroxelAtlas	: register( t9 VK_DESCRIPTOR_SET( 2 ) );
SamplerState			 s_LightFroxelClamp	: register( s4 VK_DESCRIPTOR_SET( 3 ) );
#include "lightfroxel.inc.hlsl"
#endif
#if defined( USE_SSS ) && USE_SSS
#include "sss_transmission.inc.hlsl"
StructuredBuffer<sssProfile_t> t_SssProfiles : register( t27 VK_DESCRIPTOR_SET( 2 ) );
#endif

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	// the froxel fog permutation ( D33 ): the lit glass after the fog view's apply ( V5, D83 )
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
	float4 texcoord7	: TEXCOORD7_centroid;
	float4 texcoord8	: TEXCOORD8_centroid;
	float4 texcoord9	: TEXCOORD9_centroid;
	float4 color		: COLOR0;
	float3 woundPos0	: TEXCOORD10;
	float3 woundPos1	: TEXCOORD11;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

float BlueNoise( float2 n, float x )
{
	float2 uv = n.xy * pv.rpJitterTexOffset.xy;

	// ---- MS ( S-a F1 ) ----
	float noise = t_Jitter.SampleLevel( s_Jitter, uv, 0 ).r;
	// ---- END MS ----

	noise = frac( noise + c_goldenRatioConjugate * pv.rpJitterTexOffset.w * x );

	//noise = RemapNoiseTriErp( noise );
	//noise = noise * 2.0 - 0.5;

	return noise;
}

#if defined( USE_SSS ) && USE_SSS
int SssSelectShadowIndex( float3 toLightGlobalIn, float viewZ, out bool beyondCascades )
{
	int shadowIndex = 0;
	beyondCascades = false;
#if LIGHT_POINT
	const float3 toLightGlobal = normalize( toLightGlobalIn );
	float axis[6];
	axis[0] = -toLightGlobal.x;
	axis[1] =  toLightGlobal.x;
	axis[2] = -toLightGlobal.y;
	axis[3] =  toLightGlobal.y;
	axis[4] = -toLightGlobal.z;
	axis[5] =  toLightGlobal.z;
	for( int i = 1; i < 6; i++ )
	{
		if( axis[i] > axis[shadowIndex] )
		{
			shadowIndex = i;
		}
	}
#elif LIGHT_PARALLEL
	shadowIndex = 4;
	for( int ci = 0; ci < 4; ci++ )
	{
		if( viewZ < pv.rpCascadeDistances[ci] )
		{
			shadowIndex = ci;
			break;
		}
	}
	beyondCascades = ( viewZ > pv.rpShadowCascadeFar.x );
#endif
	return shadowIndex;
}

float SssSampleRawShadowSM( float4 Pshadow, int shadowIndex, float2 fragPosXY, float unplacedValue )
{
	const float4 shadowMatrixX = pv.rpShadowMatrices[ int( shadowIndex * 4 + 0 ) ];
	const float4 shadowMatrixY = pv.rpShadowMatrices[ int( shadowIndex * 4 + 1 ) ];
	const float4 shadowMatrixZ = pv.rpShadowMatrices[ int( shadowIndex * 4 + 2 ) ];
	const float4 shadowMatrixW = pv.rpShadowMatrices[ int( shadowIndex * 4 + 3 ) ];
#if !LIGHT_PARALLEL
	if( dot( shadowMatrixW.xyz, shadowMatrixW.xyz ) < 1e-10 )
	{
		return unplacedValue;
	}
	if( dot4( Pshadow, shadowMatrixW ) <= 1e-6 )
	{
		return 0.0;
	}
#endif
	float4 shadowTexcoord;
	shadowTexcoord.x = dot4( Pshadow, shadowMatrixX );
	shadowTexcoord.y = dot4( Pshadow, shadowMatrixY );
	shadowTexcoord.z = dot4( Pshadow, shadowMatrixZ );
	shadowTexcoord.w = dot4( Pshadow, shadowMatrixW );
	shadowTexcoord.xyz /= shadowTexcoord.w;
	const float receiver = shadowTexcoord.z * pv.rpScreenCorrectionFactor.w;
#if USE_SHADOW_ATLAS
	const float4 atlasOff = pv.rpShadowAtlasOffsets[ shadowIndex ];
	if( atlasOff.z < 0.0 )
	{
		return unplacedValue;
	}
#endif
	const float vogelPhi = BlueNoise( fragPosXY, 1.0 ) * 6.2831853;
	const uint sampleCount = min( uint( pv.rpJitterTexScale.w ), 64u );
	const float invSqrtSamples = rsqrt( max( float( sampleCount ), 1.0 ) );
	float vogelSinPhi, vogelCosPhi;
	sincos( vogelPhi, vogelSinPhi, vogelCosPhi );
	float shadowTexelSize = pv.rpScreenCorrectionFactor.z * pv.rpJitterTexScale.x;
	float shadow = 0.0;
#if USE_SHADOW_ATLAS
	const bool useCache = ( atlasOff.x >= 1.5 );
	const float2 rectOrigin = float2( useCache ? ( atlasOff.x - 2.0 ) : atlasOff.x, atlasOff.y );
	float tileScale = pv.rpJitterTexScale.y;
	if( useCache )
	{
		tileScale *= pv.rpShadowCascadeFar.y;
		shadowTexelSize *= pv.rpShadowCascadeFar.y;
	}
	const float clampPad = useCache ? pv.rpShadowCascadeFar.w : pv.rpShadowCascadeFar.z;
	const bool tileClamp = ( clampPad > 0.0 );
	const float2 clampMin = tileClamp ? ( rectOrigin + clampPad ) : float2( -3.4e38, -3.4e38 );
	const float2 clampMax = tileClamp ? ( rectOrigin + tileScale - clampPad ) : float2( 3.4e38, 3.4e38 );
	const float2 shadowTexcoordAtlas = shadowTexcoord.xy * tileScale + rectOrigin;
	[branch]
	if( useCache )
	{
		for( uint si = 0u; si < sampleCount; ++si )
		{
			const float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
			const float2 uvTap = clamp( shadowTexcoordAtlas + jitter * shadowTexelSize, clampMin, clampMax );
			shadow += t_ShadowCacheAtlas.SampleCmpLevelZero( s_Shadow, uvTap, receiver );
		}
	}
	else
	{
		for( uint si = 0u; si < sampleCount; ++si )
		{
			const float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
			const float2 uvTap = clamp( shadowTexcoordAtlas + jitter * shadowTexelSize, clampMin, clampMax );
			shadow += t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, uvTap, receiver );
		}
	}
#else
	for( uint si = 0u; si < sampleCount; ++si )
	{
		const float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
		const float3 uvTap = float3( shadowTexcoord.xy + jitter * shadowTexelSize, float( shadowIndex ) );
		shadow += t_ShadowMapArray.SampleCmpLevelZero( s_Shadow, uvTap, receiver );
	}
#endif
	return shadow * ( 1.0 / max( float( sampleCount ), 1.0 ) );
}
#endif

void main( PS_IN fragment, out PS_OUT result )
{
	float2 baseUV = fragment.texcoord4.xy;
	float2 bumpUV = fragment.texcoord1.xy;
	float2 specUV = fragment.texcoord5.xy;
#if defined( USE_SSS ) && USE_SSS
	const float3 sssDPdx = ddx( fragment.texcoord7.xyz );
	const float3 sssDPdy = ddy( fragment.texcoord7.xyz );
#endif

	// PSX affine texture mapping
	if( pv.rpPSXDistortions.z > 0.0 )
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
	float4 emUser2 =		pv.rpUser2;
#if USE_SLOT_MODE == 1
	if( int( pc.rpSlotParms.w + 0.5 ) == SLOT_KIND_CAUSTICS && ( int( pv.rpUser0.y + 0.5 ) >> 6 ) == EMP_CAUSTIC )
	{
		emUser2.x *= saturate( specMapSRGB.a * saturate( pc.rpSlotParms.x ) );
	}
#endif
	float3 lightFalloffRGB;
	float3 lightProjRGB;
	bool emEarlyOut;
	bool emOn = EMEvaluate(
		fragment.texcoord2, fragment.texcoord3,
		pv.rpUser0, pv.rpUser1, emUser2,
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
    // emitter output is LINEAR; the legacy light textures are sRGB-authored
    // Carry which branch ran so the sRGB decode stays branch-local: legacy
    // decodes the PRODUCT (bit-identical to stock on this fork's exact EOTF),
    // an emitter is never decoded. emOn is uniform per draw, the branch is free.
    //puncho start - the emitter path, else the light's textures
    bool emEarlyOut;
    bool emOn = EMEvaluate(
        fragment.texcoord2, fragment.texcoord3,
        pv.rpUser0, pv.rpUser1, pv.rpUser2,
        lightFalloffRGB, lightProjRGB, emEarlyOut);
    //puncho end
    if (!emOn)
    {
    // legacy path - raw sRGB samples, decoded as a product at the combine
        lightFalloffRGB = idtex2Dproj(s_Lighting, t_LightFalloff, fragment.texcoord2).xyz;
        lightProjRGB = idtex2Dproj(s_Lighting, t_LightProjection, fragment.texcoord3).xyz;
    }
	float4 YCoCG =			t_BaseColor.Sample( s_Material, baseUV );
	float4 specMapSRGB =	t_Specular.Sample( s_Material, specUV );
#endif

	float3 lightVector = normalize( fragment.texcoord0.xyz );
	float3 viewVector = normalize( fragment.texcoord6.xyz );
	// rpShading.z bit 9 ( 512 ): the base color is BC7_SRGB, hardware-linearized on sample ( no YCoCg decode, no sRGB conversion )
	const bool baseColorIsLinearBC7 = ( uint( round( pc.rpShading.z ) ) & 512u ) != 0u;
	float3 diffuseMap = baseColorIsLinearBC7 ? YCoCG.rgb : sRGBToLinearRGB( ConvertYCoCgToRGB( YCoCG ) );
#if MS_LIVE
	// WP-BC7-SLOTS: carry diffuse.a across the shadow taps; specMapSRGB stays live so spec.g stays bit-exact
	const float diffuseAlpha = YCoCG.a;
#endif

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
	// interactionSM.vs.hlsl transforms light/view into tangent space and has no world Ng interpolant; the tangent-space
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
		xSpecAdd = min( SpecularAAKernel( localNormal, pv.rpShadingTune.w ) + SpecularAAKernel( aaHalfVec, pv.rpShadingTune.w ), 0.18 );
	}
	// WP-J12b: the stretched pair's widening, wx along the tangent and wy along the bitangent, decided once per pixel
	bool nvStretched = false;
	float nvWideX = 0.0;
	float nvWideY = 0.0;
#if !USE_NORMAL_FMT_RGB8
	// WP-J12: the bumpiness the normal map's mip lost ( red, where the decode above leaves it free; the test is the
	// decode's own, as shaders.cfg defines USE_NORMAL_FMT_RGB8 as 0 here ), added to T1's in GGX's alpha squared under
	// the one cap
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
	float xSpecAdd = min( SpecularAAKernel( localNormal, pv.rpShadingTune.w ) + SpecularAAKernel( aaHalfVec, pv.rpShadingTune.w ), 0.18 );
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

	// traditional very dark Lambert light model used in Doom 3, causes problems with deep normal maps
	// float ldotN = saturate( dot3( localNormal, lightVector ) );

	// View-dependent normal contrast
	// ---- MS ( S-b2 BUMP ) ----
#if MS_LIVE
	const float vdContrastMin = 1.0 + ( 0.8 - 1.0 ) * pc.rpShading.w;
	const float vdContrastMax = 1.0 + ( 1.0 - 1.0 ) * pc.rpShading.w;
#elif !MS_DEF
    const float vdContrastMin = 0.8; // contrast head-on  (1.0 = no change, <1 flattens, >1 amplifies)
    const float vdContrastMax = 1.0; // contrast at grazing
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

	// Horizon-bent normal to tame stylistic deep normal premature shadowing
	// ---- MS ( S-b2 BEND ) ----
#if MS_LIVE
	const float horizonBlendStrength = pv.rpShadingTune.x;
	const float horizonBlendOffset = pv.rpShadingTune.y;
#elif !MS_DEF
    const float horizonBlendStrength = 2.5;
    const float horizonBlendOffset = 0.15;
#endif

#if !MS_DEF
    float NbL = dot3(localNormal, lightVector);
    float NgL = lightVector.z;

    float3 N_lit = localNormal;
#if MS_LIVE
    if ((horizonBlendStrength > 0.0) && (NbL < horizonBlendOffset) && (NgL > 0.0))
#else
    if ((NbL < horizonBlendOffset) && (NgL > 0.0))
#endif
    {
        float blend = saturate(
        (horizonBlendOffset - NbL) * horizonBlendStrength
        / max(NgL, 0.001)
    );
        N_lit = normalize(lerp(localNormal, float3(0.0, 0.0, 1.0), blend));
    }
#else
	// the _def rows ( the owner's defaults of 2026-12-05 ): r_horizonBendStrength 0, no bend ( the _ext arm's test fails at 0 )
    const float3 N_lit = localNormal;
#endif
	// ---- END MS ----

    float ldotN = saturate(dot3(N_lit, lightVector));
	//puncho end
	
#if defined(USE_HALF_LAMBERT)
	// RB: http://developer.valvesoftware.com/wiki/Half_Lambert
	float halfLdotN = dot3( localNormal, lightVector ) * 0.5 + 0.5;
	halfLdotN *= halfLdotN;

	// tweak to not loose so many details
	float lambert = lerp( ldotN, halfLdotN, 0.5 );
#else
	float lambert = ldotN;
#endif
#if defined( USE_SSS ) && USE_SSS
	uint sssProfileId = 0u;
	bool sssHasRmaod = false;
	uint sssDebugMode = 0u;
	SssDecodeMeta( uint( pc.rpLightFroxelParms.y + 0.5 ), sssProfileId, sssHasRmaod, sssDebugMode );
	const float softInvShift = pc.rpLightFroxelParms.z;
	int j14Class = 0;
	float j14Str = 0.0;
	float j14Thick = 0.0;
	SssDecodeJ14( pc.rpSlotParms, j14Class, j14Str, j14Thick );
	const float slotSssStr = pc.rpSlotParms.x;
	const float slotSssBleed = pc.rpSlotParms.y;
	const float sssSlotAlpha = sssHasRmaod ? specMapSRGB.a : 1.0;
	const bool isBackLit = ( j14Class == 4 ) ? ( lightVector.z * viewVector.z < 0.0 ) : ( lightVector.z < 0.0 );
	if( emEarlyOut )
	{
		result.color = float4( 0.0, 0.0, 0.0, 1.0 );
		return;
	}
	[branch]
	if( isBackLit )
	{
		if( j14Class == 0 && sssProfileId == 0u )
		{
			result.color = float4( 0.0, 0.0, 0.0, 1.0 );
			return;
		}
		const float4 sssModelPos = float4( fragment.texcoord7.xyz, 1.0 );
		bool sssBeyondCascades = false;
		const int sssShadowIndex = SssSelectShadowIndex( fragment.texcoord8.xyz, -fragment.texcoord9.z, sssBeyondCascades );
		float sssLfTrans = 1.0;
#if defined( USE_LIGHTFROXEL ) && USE_LIGHTFROXEL
		const uint sssLfRow = uint( pc.rpLightFroxelParms.x + 0.5 );
		if( sssLfRow > 0u )
		{
			const float3 sssLfPosRel = float3(
				dot( sssModelPos, pc.rpModelMatrixX ),
				dot( sssModelPos, pc.rpModelMatrixY ),
				dot( sssModelPos, pc.rpModelMatrixZ ) );
			sssLfTrans = LF_Transmittance( t_LightFroxelRows, t_LightFroxelAtlas, s_LightFroxelClamp, sssLfRow, sssLfPosRel );
		}
#endif
		const float3 sssMx = pc.rpModelMatrixX.xyz;
		const float3 sssMy = pc.rpModelMatrixY.xyz;
		const float3 sssMz = pc.rpModelMatrixZ.xyz;
		const float3 sssC0 = cross( sssMy, sssMz );
		const float3 sssC1 = cross( sssMz, sssMx );
		const float3 sssC2 = cross( sssMx, sssMy );
		const float sssDet = dot( sssMx, sssC0 );
		const bool sssValidInvM = ( abs( sssDet ) > 1e-12 );
		const float sssInvDet = sssValidInvM ? ( 1.0 / sssDet ) : 0.0;
		const float sssMask = ( slotSssStr > 0.0 ) ? sssSlotAlpha : 1.0;
		float3 j14Add = float3( 0.0, 0.0, 0.0 );
		float shadowTrans = 0.0;
		if( j14Class > 0 && ( j14Class == 4 || !sssBeyondCascades ) )
		{
			if( j14Class == 4 && sssBeyondCascades )
			{
				shadowTrans = 1.0;
			}
			else
			{
				const float toLightWorldLen = length( fragment.texcoord8.xyz );
				const float j14Step = ( LIGHT_PARALLEL != 0 ) ? j14Thick : min( j14Thick, toLightWorldLen * 0.5 );
				float4 Pshadow = sssModelPos;
				if( j14Class <= 3 && toLightWorldLen > 1e-6 && sssValidInvM )
				{
					const float3 dirW = fragment.texcoord8.xyz / toLightWorldLen;
					const float3 stepLocal = ( sssC0 * dirW.x + sssC1 * dirW.y + sssC2 * dirW.z ) * ( j14Step * sssInvDet );
					Pshadow = float4( sssModelPos.xyz + stepLocal, 1.0 );
				}
				const float rawSh = SssSampleRawShadowSM( Pshadow, sssShadowIndex, fragment.position.xy, ( j14Class == 4 ) ? 1.0 : 0.0 );
				shadowTrans = ( j14Class == 4 ) ? saturate( max( rawSh, pv.rpJitterTexScale.z ) ) : ( saturate( 2.0 * rawSh - 1.0 ) * ( 1.0 - pv.rpJitterTexScale.z ) );
			}
			const float3 nRef = ( j14Class == 4 && viewVector.z < 0.0 ) ? -localNormal : localNormal;
			j14Add = SssEvalJ14Term( j14Class, j14Str * sssMask, nRef, lightVector, viewVector ) * ( shadowTrans * sssLfTrans );
		}
		float3 sssAdd = float3( 0.0, 0.0, 0.0 );
		float dbgChord = 0.0;
		bool hasValidSss = false;
		if( sssProfileId > 0u && j14Class != 4 && !sssBeyondCascades )
		{
			const sssProfile_t profile = t_SssProfiles[ min( sssProfileId, 63u ) ];
			if( profile.color_mode.w > 0.5 )
			{
				const float4 shadowMatrixX = pv.rpShadowMatrices[ int( sssShadowIndex * 4 + 0 ) ];
				const float4 shadowMatrixY = pv.rpShadowMatrices[ int( sssShadowIndex * 4 + 1 ) ];
				const float4 shadowMatrixZ = pv.rpShadowMatrices[ int( sssShadowIndex * 4 + 2 ) ];
				const float4 shadowMatrixW = pv.rpShadowMatrices[ int( sssShadowIndex * 4 + 3 ) ];
				const float3 dPdxW = float3( dot( sssMx, sssDPdx ), dot( sssMy, sssDPdx ), dot( sssMz, sssDPdx ) );
				const float3 dPdyW = float3( dot( sssMx, sssDPdy ), dot( sssMy, sssDPdy ), dot( sssMz, sssDPdy ) );
				float3 gNW = cross( dPdyW, dPdxW );
				const float gNWLen2 = dot( gNW, gNW );
				float3 shrinkLocal = float3( 0.0, 0.0, 0.0 );
				if( gNWLen2 > 1e-12 && sssValidInvM )
				{
					gNW *= rsqrt( gNWLen2 );
					const bool useLightRef = ( abs( fragment.texcoord0.z ) >= abs( fragment.texcoord6.z ) );
					const float3 refVecL = useLightRef ? ( pc.rpLocalLightOrigin.xyz - sssModelPos.xyz ) : ( pc.rpLocalViewOrigin.xyz - sssModelPos.xyz );
					const float3 refVecW = float3( dot( sssMx, refVecL ), dot( sssMy, refVecL ), dot( sssMz, refVecL ) );
					const float refDot = useLightRef ? fragment.texcoord0.z : fragment.texcoord6.z;
					if( dot( gNW, refVecW ) * refDot < 0.0 )
					{
						gNW = -gNW;
					}
					shrinkLocal = ( sssC0 * gNW.x + sssC1 * gNW.y + sssC2 * gNW.z ) * ( -0.08 * sssInvDet );
				}
				const float4 Pshrunk = float4( sssModelPos.xyz + shrinkLocal, 1.0 );
				const bool faceOk = ( LIGHT_PARALLEL != 0 ) || ( dot( shadowMatrixW.xyz, shadowMatrixW.xyz ) >= 1e-10 );
				if( faceOk && dot4( Pshrunk, shadowMatrixW ) > 1e-6 )
				{
					float2 uvCaster = float2( dot4( Pshrunk, shadowMatrixX ), dot4( Pshrunk, shadowMatrixY ) ) / dot4( Pshrunk, shadowMatrixW );
					bool zValid = false;
#if USE_SHADOW_ATLAS
					const float4 atlasOff = pv.rpShadowAtlasOffsets[ sssShadowIndex ];
					const bool useCache = ( atlasOff.x >= 1.5 );
					const float2 rectOrigin = float2( useCache ? ( atlasOff.x - 2.0 ) : atlasOff.x, atlasOff.y );
					const float tileScale = pv.rpJitterTexScale.y * ( useCache ? pv.rpShadowCascadeFar.y : 1.0 );
					uvCaster = uvCaster * tileScale + rectOrigin;
					const float zMap = useCache
						? SssSampleShadowDepthBilinear( t_ShadowCacheAtlas, uvCaster, rectOrigin, float2( tileScale, tileScale ), zValid )
						: SssSampleShadowDepthBilinear( t_ShadowAtlas, uvCaster, rectOrigin, float2( tileScale, tileScale ), zValid );
#else
					const float zMap = SssSampleShadowDepthArrayBilinear( t_ShadowMapArray, uvCaster, sssShadowIndex, zValid );
#endif
					if( zValid )
					{
						const float worldR2Len = ( LIGHT_PARALLEL != 0 && sssValidInvM ) ? length( float3( dot( sssC0, shadowMatrixZ.xyz ), dot( sssC1, shadowMatrixZ.xyz ), dot( sssC2, shadowMatrixZ.xyz ) ) * abs( sssInvDet ) ) : 0.0;
						const float d0 = SssComputeChordThickness( shadowMatrixZ, shadowMatrixW, sssModelPos, length( fragment.texcoord8.xyz ), zMap, softInvShift, LIGHT_PARALLEL != 0, worldR2Len );
						if( d0 < 1e5 )
						{
							const float dEff = max( d0, profile.slabA_dMin.w );
							const float back = saturate( -dot3( localNormal, lightVector ) );
							const float3 Tslab = SssEvalSlabTransmittance( profile, dEff, dot3( viewVector, -lightVector ) );
#if MS_LIVE
							float3 sssBackBase = diffuseMap;
							float sssBackWearUnused;
							float sssBackRetroUnused;
							MatSlotApplyDiffuse( shadingSwitches, pc.rpDiffuseSlotParms, diffuseAlpha, sssBackBase, sssBackWearUnused, sssBackRetroUnused );
							const float sssBackMetal = MatSlotResolveMetallic( shadingSwitches, pc.rpSpecGParms, specMapSRGB.g );
							const float3 sssF0 = lerp( _float3( 0.04 ), sssBackBase, sssBackMetal );
#else
							const float3 sssF0 = lerp( _float3( 0.04 ), diffuseMap, specMapSRGB.g );
#endif
							sssAdd = Tslab * ( back * ( 1.0 - pv.rpJitterTexScale.z ) * sssLfTrans * sssMask ) * saturate( 1.0 - sssF0 );
							dbgChord = saturate( dEff / 4.0 );
							hasValidSss = true;
						}
					}
				}
			}
		}
		if( sssDebugMode == 2u )
		{
			const float dOut = hasValidSss ? dbgChord : shadowTrans;
			result.color = float4( dOut, dOut, dOut, 1.0 );
			return;
		}
		if( sssDebugMode == 3u )
		{
			result.color = ( slotSssStr > 0.0 ) ? float4( sssSlotAlpha, 0.0, 0.0, 1.0 ) : float4( 0.0, 0.0, 0.0, 1.0 );
			return;
		}
		const float3 totalTrans = j14Add + sssAdd;
		if( all( totalTrans <= 0.0 ) )
		{
			result.color = float4( 0.0, 0.0, 0.0, 1.0 );
			return;
		}
		const float3 backLightColor = emOn ? ( lightProjRGB * lightFalloffRGB ) : sRGBToLinearRGB( lightProjRGB * lightFalloffRGB );
#if MS_LIVE
		float3 backBaseColor = diffuseMap;
		float backWearUnused;
		float backRetroUnused;
		MatSlotApplyDiffuse( shadingSwitches, pc.rpDiffuseSlotParms, diffuseAlpha, backBaseColor, backWearUnused, backRetroUnused );
		const float backMetallic = MatSlotResolveMetallic( shadingSwitches, pc.rpSpecGParms, specMapSRGB.g );
		const bool backNoSpec = all( pc.rpSpecularModifier.xyz <= 0.0 ) && ( ( shadingSwitches & 256u ) == 0u );
		const float3 backDiffCol = backNoSpec ? backBaseColor : ( backBaseColor * ( 1.0 - backMetallic ) );
#else
		const bool backNoSpec = all( pc.rpSpecularModifier.xyz <= 0.0 ) && ( ( uint( pc.rpShading.z ) & 256u ) == 0u );
		const float3 backDiffCol = backNoSpec ? diffuseMap : ( diffuseMap * ( 1.0 - specMapSRGB.g ) );
#endif
		float3 backColor = totalTrans * backDiffCol * pc.rpDiffuseModifier.xyz * backLightColor * fragment.color.rgb;
#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
		backColor *= FroxelFogSamplePixel( fragment.position.xy, FroxelFogPixelViewDepth( fragment.position ) ).a;
#endif
		result.color = float4( backColor, 1.0 );
		return;
	}
	if( sssDebugMode == 1u || sssDebugMode == 2u )
	{
		result.color = float4( 0.0, 0.0, 0.0, 1.0 );
		return;
	}
#endif
	// ---- MS ( S2 ) ----
#if MS_LIVE
	float facingGate = 1.0;
	if( ( uint( pc.rpShading.z ) & 1u ) != 0u )
	{
		facingGate = saturate( 1.0 + MS_FACING_STEEPNESS * lightVector.z );
		if( facingGate <= 0.0 )
		{
			result.color = float4( 0.0, 0.0, 0.0, 1.0 );
			return;
		}
	}
#elif MS_DEF
	// the _def rows: S2 on by ruling. The exit here, before the shadow taps; the factor is formed again at the end from
	// lightVector, which stays alive anyway, so no value is carried across the taps
	// written as "not above 0" so that a NaN light vector leaves here too, as the _ext arm's saturate( NaN ) = 0 does
	if( !( 1.0 + MS_FACING_STEEPNESS * lightVector.z > 0.0 ) )
	{
		result.color = float4( 0.0, 0.0, 0.0, 1.0 );
		return;
	}
#endif
	// ---- END MS ----
	// ---- MS ( S-a F1 ) ----
	// Every implicit-derivative read ( normal, emitter fwidth, falloff, projection, baseColor, specular )
	// ran above; BlueNoise uses SampleLevel( 0 ). Leave early before shadow setup, taps, and BRDF.
	if( emEarlyOut || lambert <= 0.0 )
	{
		result.color = float4( 0.0, 0.0, 0.0, 1.0 );
		return;
	}
	// ---- END MS ----


	//
	// shadow mapping
	//
	int shadowIndex = 0;
	bool beyondCascades = false;	// sun only: past the last cascade's far, lit without a lookup

#if LIGHT_POINT
	float3 toLightGlobal = normalize( fragment.texcoord8.xyz );

	float axis[6];
	axis[0] = -toLightGlobal.x;
	axis[1] =  toLightGlobal.x;
	axis[2] = -toLightGlobal.y;
	axis[3] =  toLightGlobal.y;
	axis[4] = -toLightGlobal.z;
	axis[5] =  toLightGlobal.z;

	for( int i = 0; i < 6; i++ )
	{
		if( axis[i] > axis[shadowIndex] )
		{
			shadowIndex = i;
		}
	}

#endif // #if defined( LIGHT_POINT )

#if LIGHT_PARALLEL

	float viewZ = -fragment.texcoord9.z;

	shadowIndex = 4;
	for( int ci = 0; ci < 4; ci++ )
	{
		if( viewZ < pv.rpCascadeDistances[ci] )
		{
			shadowIndex = ci;
			break;
		}
	}

	// the select above falls back to the last cascade for any depth, but that cascade's crop
	// ends at the far the frontend computed ( viewDef_t::shadowCascadeFar ); beyond it is lit
	beyondCascades = ( viewZ > pv.rpShadowCascadeFar.x );
#endif

#if 0
	if( shadowIndex == 0 )
	{
		result.color = float4( 1.0, 0.0, 0.0, 1.0 );
	}
	else if( shadowIndex == 1 )
	{
		result.color = float4( 0.0, 1.0, 0.0, 1.0 );
	}
	else if( shadowIndex == 2 )
	{
		result.color = float4( 0.0, 0.0, 1.0, 1.0 );
	}
	else if( shadowIndex == 3 )
	{
		result.color = float4( 1.0, 1.0, 0.0, 1.0 );
	}
	else if( shadowIndex == 4 )
	{
		result.color = float4( 1.0, 0.0, 1.0, 1.0 );
	}
	else if( shadowIndex == 5 )
	{
		result.color = float4( 0.0, 1.0, 1.0, 1.0 );
	}

	//result.color.xyz *= lightColor;
	return;
#endif

	// pc.rpShadowMatrices contain model -> world -> shadow transformation for evaluation
	float4 shadowMatrixX = pv.rpShadowMatrices[ int ( shadowIndex * 4 + 0 ) ];
	float4 shadowMatrixY = pv.rpShadowMatrices[ int ( shadowIndex * 4 + 1 ) ];
	float4 shadowMatrixZ = pv.rpShadowMatrices[ int ( shadowIndex * 4 + 2 ) ];
	float4 shadowMatrixW = pv.rpShadowMatrices[ int ( shadowIndex * 4 + 3 ) ];

	float4 modelPosition = float4( fragment.texcoord7.xyz, 1.0 );

	float4 shadowTexcoord;
	shadowTexcoord.x = dot4( modelPosition, shadowMatrixX );
	shadowTexcoord.y = dot4( modelPosition, shadowMatrixY );
	shadowTexcoord.z = dot4( modelPosition, shadowMatrixZ );
	shadowTexcoord.w = dot4( modelPosition, shadowMatrixW );

	//float bias = 0.005 * tan( acos( ldotN ) );
	//bias = clamp( bias, 0, 0.01 );
	float bias = 0.001;

	shadowTexcoord.xyz /= shadowTexcoord.w;

	// receiver / occluder terminology like in ESM
	float receiver = shadowTexcoord.z * pv.rpScreenCorrectionFactor.w;
	//shadowTexcoord.z = shadowTexcoord.z * 0.999991;
	//shadowTexcoord.z = shadowTexcoord.z - bias;
	shadowTexcoord.w = float( shadowIndex );

	// multiple taps

#if 0
	float4 base = shadowTexcoord;

	base.xy += pv.rpJitterTexScale.xy * -0.5;

	float shadow = 0.0;

	//float stepSize = 1.0 / 16.0;
	float numSamples = 16;
	float stepSize = 1.0 / numSamples;

	float2 jitterTC = ( fragment.position.xy * pv.rpScreenCorrectionFactor.xy ) + pv.rpJitterTexOffset.ww;
	for( float n = 0.0; n < numSamples; n += 1.0 )
	{
		float4 jitter = base + t_Jitter.Sample( samp1, jitterTC.xy ) * pv.rpJitterTexScale;
		jitter.zw = shadowTexcoord.zw;

		shadow += t_Jitter.Sample( samp1, jitter.xy / jitter.z ).r;
		jitterTC.x += stepSize;
	}

	shadow *= stepSize;


#elif 0

	// Poisson Disk with White Noise used for years int RBDOOM-3-BFG

	const float2 poissonDisk[12] =
	{
		float2( 0.6111618, 0.1050905 ),
		float2( 0.1088336, 0.1127091 ),
		float2( 0.3030421, -0.6292974 ),
		float2( 0.4090526, 0.6716492 ),
		float2( -0.1608387, -0.3867823 ),
		float2( 0.7685862, -0.6118501 ),
		float2( -0.1935026, -0.856501 ),
		float2( -0.4028573, 0.07754025 ),
		float2( -0.6411021, -0.4748057 ),
		float2( -0.1314865, 0.8404058 ),
		float2( -0.7005203, 0.4596822 ),
		float2( -0.9713828, -0.06329931 )
	};

	float shadow = 0.0;

	// RB: casting a float to int and using it as index can really kill the performance ...
	float numSamples = 12.0; //int(pc.rpScreenCorrectionFactor.w);
	float stepSize = 1.0 / numSamples;

	float4 jitterTC = ( fragment.position * pv.rpScreenCorrectionFactor ) + pv.rpJitterTexOffset;
	float4 random = t_Jitter.Sample( s_Jitter, jitterTC.xy ) * PI;
	//float4 random = fragment.position;

	float2 rot;
	rot.x = cos( random.x );
	rot.y = sin( random.x );

	float shadowTexelSize = pv.rpScreenCorrectionFactor.z * pv.rpJitterTexScale.x;
	for( int i = 0; i < 12; i++ )
	{
		float2 jitter = poissonDisk[i];
		float2 jitterRotated;
		jitterRotated.x = jitter.x * rot.x - jitter.y * rot.y;
		jitterRotated.y = jitter.x * rot.y + jitter.y * rot.x;

		float4 shadowTexcoordJittered = float4( shadowTexcoord.xy + jitterRotated * shadowTexelSize, shadowTexcoord.z, shadowTexcoord.w );

		shadow += idtex2Dproj( samp1, t_ShadowMapArray, shadowTexcoordJittered.xywz ).r;
	}

	shadow *= stepSize;

#elif 1

#if 0

	// Poisson Disk with animated Blue Noise or Interleaved Gradient Noise

	const float2 poissonDisk[12] =
	{
		float2( 0.6111618, 0.1050905 ),
		float2( 0.1088336, 0.1127091 ),
		float2( 0.3030421, -0.6292974 ),
		float2( 0.4090526, 0.6716492 ),
		float2( -0.1608387, -0.3867823 ),
		float2( 0.7685862, -0.6118501 ),
		float2( -0.1935026, -0.856501 ),
		float2( -0.4028573, 0.07754025 ),
		float2( -0.6411021, -0.4748057 ),
		float2( -0.1314865, 0.8404058 ),
		float2( -0.7005203, 0.4596822 ),
		float2( -0.9713828, -0.06329931 )
	};

	float shadow = 0.0;

	// RB: casting a float to int and using it as index can really kill the performance ...
	float numSamples = 12.0;
	float stepSize = 1.0 / numSamples;

	float random = BlueNoise( fragment.position.xy, 1.0 );
	//float random = InterleavedGradientNoiseAnim( fragment.position.xy, pc.rpJitterTexOffset.w );

	random *= PI;

	float2 rot;
	rot.x = cos( random );
	rot.y = sin( random );

	float shadowTexelSize = pv.rpScreenCorrectionFactor.z * pv.rpJitterTexScale.x;
	const float4 atlasOff = pv.rpShadowAtlasOffsets[ shadowIndex ];
	const bool useCache = ( atlasOff.x >= 1.5 );
	const float2 rectOrigin = float2( useCache ? ( atlasOff.x - 2.0 ) : atlasOff.x, atlasOff.y );
	float tileScale = pv.rpJitterTexScale.y;
	if( useCache )
	{
		tileScale *= pv.rpShadowCascadeFar.y;
		shadowTexelSize *= pv.rpShadowCascadeFar.y;
	}
	const float clampPad = useCache ? pv.rpShadowCascadeFar.w : pv.rpShadowCascadeFar.z;
	const bool tileClamp = ( clampPad > 0.0 );
	const float2 clampMin = tileClamp ? ( rectOrigin + clampPad ) : float2( -3.4e38, -3.4e38 );
	const float2 clampMax = tileClamp ? ( rectOrigin + tileScale - clampPad ) : float2( 3.4e38, 3.4e38 );
	const float2 shadowTexcoordAtlas = shadowTexcoord.xy * tileScale + rectOrigin;
	for( int si = 0; si < 12; si++ )
	{
		float2 jitter = poissonDisk[si];
		float2 jitterRotated;
		jitterRotated.x = jitter.x * rot.x - jitter.y * rot.y;
		jitterRotated.y = jitter.x * rot.y + jitter.y * rot.x;

		float2 shadowTexcoordJittered = clamp( shadowTexcoordAtlas.xy + jitterRotated * shadowTexelSize, clampMin, clampMax );

		shadow += useCache
			? t_ShadowCacheAtlas.SampleCmpLevelZero( s_Shadow, shadowTexcoordJittered.xy, receiver )
			: t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, shadowTexcoordJittered.xy, receiver );
	}

	shadow *= stepSize;


#else

	// Vogel Disk Sampling
	// https://twitter.com/panoskarabelas1/status/1222663889659355140

	// this approach is more dynamic and can be controlled by r_shadowMapSamples

	float shadow = 0.0;

	float numSamples = pv.rpJitterTexScale.w;

	//float vogelPhi = InterleavedGradientNoiseAnim( fragment.position.xy, pc.rpJitterTexOffset.w );

	// ---- MS ( S-a F2 ) / WP-RR3 ( F-07, R-14, RR-D7 ) ----
	if( !beyondCascades )
	{
		float vogelPhi = BlueNoise( fragment.position.xy, 1.0 ) * 6.2831853;
		const uint sampleCount = min( uint( numSamples ), 64u );
		const float invSqrtSamples = rsqrt( max( float( sampleCount ), 1.0 ) );
		const float invSamples = 1.0 / max( float( sampleCount ), 1.0 );
		const bool earlyOut = ( pc.rpLightFroxelParms.w > 0.5 ) && ( sampleCount >= 12u );
		float vogelSinPhi, vogelCosPhi;
		sincos( vogelPhi, vogelSinPhi, vogelCosPhi );
		float shadowTexelSize = pv.rpScreenCorrectionFactor.z * pv.rpJitterTexScale.x;
#if USE_SHADOW_ATLAS
		const float4 atlasOff = pv.rpShadowAtlasOffsets[ shadowIndex ];
		if( atlasOff.z < 0.0 )
		{
			shadow = 1.0;
		}
		else
		{
			const bool useCache = ( atlasOff.x >= 1.5 );
			const float2 rectOrigin = float2( useCache ? ( atlasOff.x - 2.0 ) : atlasOff.x, atlasOff.y );
			float tileScale = pv.rpJitterTexScale.y;
			if( useCache )
			{
				tileScale *= pv.rpShadowCascadeFar.y;
				shadowTexelSize *= pv.rpShadowCascadeFar.y;
			}
			const float clampPad = useCache ? pv.rpShadowCascadeFar.w : pv.rpShadowCascadeFar.z;
			const bool tileClamp = ( clampPad > 0.0 );
			const float2 clampMin = tileClamp ? ( rectOrigin + clampPad ) : float2( -3.4e38, -3.4e38 );
			const float2 clampMax = tileClamp ? ( rectOrigin + tileScale - clampPad ) : float2( 3.4e38, 3.4e38 );
			const float2 shadowTexcoordAtlas = shadowTexcoord.xy * tileScale + rectOrigin;
			[branch]
			if( useCache )
			{
				[branch]
				if( earlyOut )
				{
					float earlySum = t_ShadowCacheAtlas.SampleCmpLevelZero( s_Shadow, clamp( shadowTexcoordAtlas + VogelDiskOffset( 0u, invSqrtSamples, vogelSinPhi, vogelCosPhi ) * shadowTexelSize, clampMin, clampMax ), receiver );
					[unroll]
					for( uint ei = 0u; ei < 5u; ++ei )
					{
						const uint si = ( sampleCount - 5u ) + ei;
						const float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
						earlySum += t_ShadowCacheAtlas.SampleCmpLevelZero( s_Shadow, clamp( shadowTexcoordAtlas + jitter * shadowTexelSize, clampMin, clampMax ), receiver );
					}
					if( earlySum <= 0.0001 || earlySum >= 5.9999 )
					{
						shadow = earlySum * ( 1.0 / 6.0 );
					}
					else
					{
						shadow = earlySum;
						const uint remEnd = sampleCount - 5u;
						[loop]
						for( uint si = 1u; si < remEnd; ++si )
						{
							const float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
							shadow += t_ShadowCacheAtlas.SampleCmpLevelZero( s_Shadow, clamp( shadowTexcoordAtlas + jitter * shadowTexelSize, clampMin, clampMax ), receiver );
						}
						shadow *= invSamples;
					}
				}
				else
				{
					[loop]
					for( uint si = 0u; si < sampleCount; ++si )
					{
						float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
						float2 shadowTexcoordJittered = clamp( shadowTexcoordAtlas + jitter * shadowTexelSize, clampMin, clampMax );
						shadow += t_ShadowCacheAtlas.SampleCmpLevelZero( s_Shadow, shadowTexcoordJittered, receiver );
					}
					shadow *= invSamples;
				}
			}
			else
			{
				[branch]
				if( earlyOut )
				{
					float earlySum = t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, clamp( shadowTexcoordAtlas + VogelDiskOffset( 0u, invSqrtSamples, vogelSinPhi, vogelCosPhi ) * shadowTexelSize, clampMin, clampMax ), receiver );
					[unroll]
					for( uint ei = 0u; ei < 5u; ++ei )
					{
						const uint si = ( sampleCount - 5u ) + ei;
						const float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
						earlySum += t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, clamp( shadowTexcoordAtlas + jitter * shadowTexelSize, clampMin, clampMax ), receiver );
					}
					if( earlySum <= 0.0001 || earlySum >= 5.9999 )
					{
						shadow = earlySum * ( 1.0 / 6.0 );
					}
					else
					{
						shadow = earlySum;
						const uint remEnd = sampleCount - 5u;
						[loop]
						for( uint si = 1u; si < remEnd; ++si )
						{
							const float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
							shadow += t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, clamp( shadowTexcoordAtlas + jitter * shadowTexelSize, clampMin, clampMax ), receiver );
						}
						shadow *= invSamples;
					}
				}
				else
				{
					[loop]
					for( uint si = 0u; si < sampleCount; ++si )
					{
						float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
						float2 shadowTexcoordJittered = clamp( shadowTexcoordAtlas + jitter * shadowTexelSize, clampMin, clampMax );
						shadow += t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, shadowTexcoordJittered, receiver );
					}
					shadow *= invSamples;
				}
			}
		}
#else
		[branch]
		if( earlyOut )
		{
			float earlySum = t_ShadowMapArray.SampleCmpLevelZero( s_Shadow, float3( shadowTexcoord.xy + VogelDiskOffset( 0u, invSqrtSamples, vogelSinPhi, vogelCosPhi ) * shadowTexelSize, shadowTexcoord.w ), receiver );
			[unroll]
			for( uint ei = 0u; ei < 5u; ++ei )
			{
				const uint si = ( sampleCount - 5u ) + ei;
				const float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
				earlySum += t_ShadowMapArray.SampleCmpLevelZero( s_Shadow, float3( shadowTexcoord.xy + jitter * shadowTexelSize, shadowTexcoord.w ), receiver );
			}
			if( earlySum <= 0.0001 || earlySum >= 5.9999 )
			{
				shadow = earlySum * ( 1.0 / 6.0 );
			}
			else
			{
				shadow = earlySum;
				const uint remEnd = sampleCount - 5u;
				[loop]
				for( uint si = 1u; si < remEnd; ++si )
				{
					const float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
					shadow += t_ShadowMapArray.SampleCmpLevelZero( s_Shadow, float3( shadowTexcoord.xy + jitter * shadowTexelSize, shadowTexcoord.w ), receiver );
				}
				shadow *= invSamples;
			}
		}
		else
		{
			[loop]
			for( uint si = 0u; si < sampleCount; ++si )
			{
				float2 jitter = VogelDiskOffset( si, invSqrtSamples, vogelSinPhi, vogelCosPhi );
				float3 shadowTexcoordJittered = float3( shadowTexcoord.xy + jitter * shadowTexelSize, shadowTexcoord.w );
				shadow += t_ShadowMapArray.SampleCmpLevelZero( s_Shadow, shadowTexcoordJittered, receiver );
			}
			shadow *= invSamples;
		}
#endif
	}
	// ---- END MS ----
#endif

#else

#if USE_SHADOW_ATLAS
	float2 uvShadow;
	uvShadow.x = shadowTexcoord.x;
	uvShadow.y = shadowTexcoord.y;

	const float4 atlasOff = pv.rpShadowAtlasOffsets[ shadowIndex ];
	const bool useCache = ( atlasOff.x >= 1.5 );
	const float2 rectOrigin = float2( useCache ? ( atlasOff.x - 2.0 ) : atlasOff.x, atlasOff.y );
	float tileScale = pv.rpJitterTexScale.y;
	if( useCache )
	{
		tileScale *= pv.rpShadowCascadeFar.y;
	}
	const float clampPad = useCache ? pv.rpShadowCascadeFar.w : pv.rpShadowCascadeFar.z;
	uvShadow = uvShadow * tileScale + rectOrigin;
	if( clampPad > 0.0 )
	{
		uvShadow = clamp( uvShadow, rectOrigin + clampPad, rectOrigin + tileScale - clampPad );
	}

	float shadow = useCache
		? t_ShadowCacheAtlas.SampleCmpLevelZero( s_Shadow, uvShadow.xy, receiver )
		: t_ShadowAtlas.SampleCmpLevelZero( s_Shadow, uvShadow.xy, receiver );
#else
	float3 uvzShadow;
	uvzShadow.x = shadowTexcoord.x;
	uvzShadow.y = shadowTexcoord.y;
	uvzShadow.z = shadowTexcoord.w;
	float shadow = t_ShadowMapArray.SampleCmpLevelZero( samp2, uvzShadow, receiver );
#endif

#if 0
	if( shadowIndex == 0 )
	{
		result.color = float4( 1.0, 0.0, 0.0, 1.0 );
	}
	else if( shadowIndex == 1 )
	{
		result.color = float4( 0.0, 1.0, 0.0, 1.0 );
	}
	else if( shadowIndex == 2 )
	{
		result.color = float4( 0.0, 0.0, 1.0, 1.0 );
	}
	else if( shadowIndex == 3 )
	{
		result.color = float4( 1.0, 1.0, 0.0, 1.0 );
	}
	else if( shadowIndex == 4 )
	{
		result.color = float4( 1.0, 0.0, 1.0, 1.0 );
	}
	else if( shadowIndex == 5 )
	{
		result.color = float4( 0.0, 1.0, 1.0, 1.0 );
	}

	result.color.rgb *= shadow;
	return;
#endif

#endif

	// allow shadows to fade out
	shadow = saturate( max( shadow, pv.rpJitterTexScale.z ) );

	// past the last sun cascade the lookup was skipped: fully lit
	if( beyondCascades )
	{
		shadow = 1.0;
	}

#if defined( USE_LIGHTFROXEL ) && USE_LIGHTFROXEL
	const uint lfRow = uint( pc.rpLightFroxelParms.x + 0.5 );
	if( lfRow > 0u )
	{
		const float3 lfPosRel = float3(
			dot( modelPosition, pc.rpModelMatrixX ),
			dot( modelPosition, pc.rpModelMatrixY ),
			dot( modelPosition, pc.rpModelMatrixZ ) );
		shadow *= LF_Transmittance( t_LightFroxelRows, t_LightFroxelAtlas, s_LightFroxelClamp, lfRow, lfPosRel );
	}
#endif
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 2
	if( shadow > 0.0 )
	{
		shadow *= SlotPomSelfShadow( specUV, pomH, lightVector, pc.rpSlotParms, pomMip, pomFade, t_Specular, s_Material );
	}
#endif
#if defined( USE_SSS ) && USE_SSS
	if( sssDebugMode == 3u )
	{
		float3 wrapDbg = ( slotSssStr > 0.0 ) ? ( SssFrontSlotWrap( localNormal, lightVector, sssSlotAlpha, slotSssStr, slotSssBleed, ldotN ) * shadow ) : float3( 0.0, 0.0, 0.0 );
#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
		wrapDbg *= FroxelFogSamplePixel( fragment.position.xy, FroxelFogPixelViewDepth( fragment.position ) ).a;
#endif
		result.color = float4( wrapDbg, 1.0 );
		return;
	}
#endif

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
	MatSlotApplyDiffuse( shadingSwitches, pc.rpDiffuseSlotParms, diffuseAlpha, baseColor, wearRoughShift, retroMask );
	const uint specGMode = MatSlotSpecGMode( shadingSwitches );
	const float specGMask = specMapSRGB.g;
	float metallic = MatSlotResolveMetallic( shadingSwitches, pc.rpSpecGParms, specGMask );
	float roughness = clamp( max( 0.045, specMapSRGB.r ) + wearRoughShift, 0.045, 1.0 );
	MatSlotApplyPbrStatus( asuint( pc.rpJointOffset.z ), baseColor, metallic, roughness );
	WoundApplyWetBlood( woundBloodMask, woundBloodRoughness, baseColor, metallic, roughness );
	if( specAAOn )
	{
		roughness = ApplySpecularAA( roughness, xSpecAdd );
	}
#else
	float roughness = max( 0.045, specMapSRGB.r );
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

	//puncho start - the block below takes screen derivatives ( fwidth in AxisAlignedNDFFiltering ), which
	// the emitter early-out above leaves undefined: move it above the early-out before enabling it
	//puncho end
#if 0
	// specular AA - https://yusuketokuyoshi.com/papers/2021/Tokuyoshi2021SAA.pdf

	//roughness = IsotropicNDFFiltering( localNormal, roughness * roughness );

	float r2 = roughness * roughness;
	roughness = AxisAlignedNDFFiltering( halfAngleVector, float2( r2, r2 ) ).x;
#endif


	// RB FIXME or not: compensate r_lightScale 3 and the division of Pi
	//lambert *= 1.3;
	// see http://seblagarde.wordpress.com/2012/01/08/pi-or-not-to-pi-in-game-lighting-equation/
	//lambert /= PI;

	// pc.rpDiffuseModifier contains light color multiplier
    float3 lightColor = emOn ? (lightProjRGB * lightFalloffRGB)
                             : sRGBToLinearRGB(lightProjRGB * lightFalloffRGB);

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
	// permutation ). The distance is the world vector to the light's origin ( texcoord8, as the forward loop's ).
	// A draw without a lamp takes today's D in every arm's else ----
	const bool lampOn = pc.rpLocalLightOrigin.w != 0.0;
	float lampS = 0.0;
	float3 lampH = halfAngleVector;
	float lampHdotN = hdotN;
	[branch]
	if( lampOn )
	{
#if LIGHT_PARALLEL
		lampS = abs( pc.rpLocalLightOrigin.w );
#else
		lampS = ( pc.rpLocalLightOrigin.w < 0.0 ) ? -pc.rpLocalLightOrigin.w : pc.rpLocalLightOrigin.w * rsqrt( max( dot3( fragment.texcoord8.xyz, fragment.texcoord8.xyz ), 1e-6 ) );
#endif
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
				D = LampSpecD( rr, rrrr, lampHdotN, lampS, PI );
			}
			else
			// ---- END TRACK J ----
			{
				float D_denom = (hdotN * hdotN) * (rrrr - 1.0) + 1.0;
				D = rrrr / (PI * D_denom * D_denom);
			}
		}
		Vis = Visibility_SmithGGXHammon(vdotN, ldotN, rr);
	}
#else
	// Disney/GGX normal distribution
    float D_denom = (hdotN * hdotN) * (rrrr - 1.0) + 1.0;
    float D = rrrr / (PI * D_denom * D_denom);


	// Hammon visibility
    float Vis = Visibility_SmithGGXHammon(vdotN, ldotN, rr);
#endif
	// ---- END MS ----
	
	// Schlick Fresnel at the micro-facet (use vdotH, not vdotN)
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

	// multiple-scattering energy compensation (analytic Ess; no DFG LUT in the direct path)
	float  singleScatterEnergy = EnvBRDFEnergyApprox( roughness, vdotN );
	float3 energyCompensation  = 1.0 + specularColor * ( 1.0 / max( singleScatterEnergy, 1e-3 ) - 1.0 );
	specularLight *= energyCompensation;

	// ---- WP-RETRO ( Wave 1A ) ----
#if MS_LIVE
	[branch]
	if( ( ( uint( pc.rpShading.z ) & 64u ) != 0u ) && ( pc.rpDiffuseModifier.w >= 1.0 ) )
	{
		specularLight = RetroDirectSpecular(
			specularLight, localNormal, lightVector, viewVector, vdotN, ldotN,
			Vis, rr, rrrr, specularColor, pc.rpSpecularModifier.rgb, energyCompensation,
			PI, lampOn, lampS, aniso, nvAniso, nvAlphaX, nvAlphaY, pc.rpDiffuseModifier.w,
			( MatSlotDiffuseMode( shadingSwitches ) == MAT_SLOT_DIFFUSE_RETRO ) ? retroMask : 1.0 );
	}
#endif
	// ---- END WP-RETRO ----
	// ---- WP-RR10: retroEyeGlow (dark-room animal tapetum sheen; obeys direct light attenuation & shadows) ----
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
	float3 sssDiffFactor = float3( lambert, lambert, lambert );
	if( slotSssStr > 0.0 )
	{
		sssDiffFactor = SssFrontSlotWrap( localNormal, lightVector, sssSlotAlpha, slotSssStr, slotSssBleed, lambert );
	}
#if MS_LIVE
	else if( specGMode == MAT_SLOT_SPECG_SSS )
	{
		sssDiffFactor = SssFrontSlotWrap( localNormal, lightVector, specGMask, pc.rpSpecGParms.x, pc.rpSpecGParms.y, lambert );
	}
#endif
	float3 diffuseLight = diffuseColor * sssDiffFactor * ( pc.rpDiffuseModifier.xyz );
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
		const float nvLit = saturate( dot3( viewVector, N_lit ) );
		const float nhLit = saturate( dot3( halfAngleVector, N_lit ) );
		diffuseLight *= DiffuseModelFactor( diffuseModel, pc.rpShading.y, ldotN, nvLit, dot3( lightVector, viewVector ), ldotH, nhLit, roughness );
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
			specularLight += MatSlotEvalCoatDirect( coatMask, coatRough, hdotN, ldotN, vdotN, vdotH, lampOn, lampHdotN, coatLampVdotH, lampS, PI ) * ldotN * pc.rpSpecularModifier.rgb;
		}
	}
#endif
	// ---- END WP-BC7-SLOTS ----
	// ---- MS ( S2 ) ----
#if MS_LIVE
	diffuseLight *= facingGate;
	specularLight *= facingGate;
#elif MS_DEF
	{
		const float facingGate = saturate( 1.0 + MS_FACING_STEEPNESS * lightVector.z );
		diffuseLight *= facingGate;
		specularLight *= facingGate;
	}
#endif
	// ---- END MS ----

	float3 color = ( diffuseLight + specularLight ) * lightColor * fragment.color.rgb * shadow;

	// ---- TRACK J ( WP-J9 ): the AO microshadow, as LL_EvaluateRecord's ( lightrecord.inc.hlsl ): the same two calls, the same
	// two tests, on today's product, behind the map's shadow. ldotN is the bent normal's. rpPSXDistortions.w is r_aoMicroShadows ----
	[branch]
	if( pv.rpPSXDistortions.w > 0.0 )
	{
		const float microCone = LK_MicroShadowCone( specMapSRGB.b, rrrr );
		if( microCone > 0.0 )
		{
			color *= LK_MicroShadow( microCone, vdotN, ldotN, pv.rpPSXDistortions.w );
		}
	}
	// ---- END TRACK J ----

	result.color.rgb = color;
	result.color.a = 1.0;

#if defined( USE_FROXEL_FOG ) && USE_FROXEL_FOG
	// V5: the light is added ( ONE, ONE ), so the fog dims it by the transmittance to the glass; the fog's own light behind
	// the glass is the apply's. The emEarlyOut return above writes black, which needs no fog ( consultant CN2-2 )
	result.color.rgb *= FroxelFogSamplePixel( fragment.position.xy, FroxelFogPixelViewDepth( fragment.position ) ).a;
#endif
}
