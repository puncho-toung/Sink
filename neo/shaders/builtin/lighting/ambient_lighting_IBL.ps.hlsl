/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans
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
#include "renderParmSet9.inc.hlsl"

#include "BRDF.inc.hlsl"
#if MS_LIVE
#include "material_slots.inc.hlsl"
#endif


// *INDENT-OFF*
Texture2D t_Normal				: register( t0 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_Specular			: register( t1 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_BaseColor			: register( t2 VK_DESCRIPTOR_SET( 1 ) );

Texture2D t_BrdfLut				: register( t3 VK_DESCRIPTOR_SET( 2 ) );
Texture3D<float2> t_BrdfConeLut	: register( t25 VK_DESCRIPTOR_SET( 2 ) );
Texture2D t_Ssao				: register( t4 VK_DESCRIPTOR_SET( 2 ) );
//Texture2D t_IrradianceCubeMap	: register( t7 VK_DESCRIPTOR_SET( 2 ) );    //no longer used
TextureCube t_RadianceCubeMap1	: register( t8 VK_DESCRIPTOR_SET( 2 ) );
TextureCube t_RadianceCubeMap2	: register( t9 VK_DESCRIPTOR_SET( 2 ) );
TextureCube t_RadianceCubeMap3	: register( t10 VK_DESCRIPTOR_SET( 2 ) );
TextureCube t_DepthCubeMap		: register (t12 VK_DESCRIPTOR_SET( 2 ) );
TextureCube t_DepthCubeMap2		: register( t13 VK_DESCRIPTOR_SET( 2 ) );	// inter-probe distance 1
TextureCube t_DepthCubeMap3		: register( t14 VK_DESCRIPTOR_SET( 2 ) );	// inter-probe distance 2
#define NUM_RADIANCE_MIPS 10

SamplerState s_Material			: register( s0 VK_DESCRIPTOR_SET( 3 ) ); // (Wrap) Anisotropic sampler: normal sampler & specular sampler
SamplerState s_LinearClamp		: register( s1 VK_DESCRIPTOR_SET( 3 ) ); // (Clamp) Linear sampler: brdf lut sampler & ssao sampler
//SamplerState s_Light			: register( s2 VK_DESCRIPTOR_SET( 3 )); // (Clamp) Anisotropic sampler: irradiance, radiance 1, 2 and 3.

// ---- TRACK K ( WP-K5 ): the SSR twin's tap ( builtin/ssr/ambient_lighting_ssr.ps.hlsl defines USE_SSR ) ----
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
#ifndef USE_SSR
#define USE_SSR 1
#endif
#include "slot_rmaod.inc.hlsl"
#endif
#if USE_SSR
#include "builtin/ssr/ssr_tap.inc.hlsl"
#endif
// ---- TRACK K end ----

float3 ParallaxCorrectAndOcclude(float3 worldPos, float3 reflDir, float3 probeCentre,
								  float probeFarDist, float roughness, bool roughMarchCap, out float occlusion, out float hitDist)
{
    occlusion = 1.0;
    hitDist = probeFarDist;

    int steps = (int) lerp(16.0, 4.0, roughness);
    if( roughMarchCap )
    {
        steps = max( 2, (int) lerp( 16.0, 2.0, saturate( roughness / 0.75 ) ) );
    }
    const float rawStep = probeFarDist / max((float) steps, 1.0);
    const float seedDist = min( rawStep * 0.5, probeFarDist * 0.03 );
    const float stepLen = ( probeFarDist - seedDist ) / max((float) steps, 1.0);

    float3 rayPos = worldPos + reflDir * seedDist;
    const float3 dSeed = rayPos - probeCentre;
    const float seedLen = length(dSeed);
    float prevDiff = seedLen - t_DepthCubeMap.SampleLevel(s_LinearClamp, dSeed / max(seedLen, 1e-5), 0).r;

    const int bisectSteps = ( roughness < 0.5 ) ? 4 : 3;
    const float bw = stepLen * exp2( -float( bisectSteps ) );
    const float maxJump = min( max( bw * 6.0, probeFarDist * 0.03 ), probeFarDist * 0.15 );

	[loop]
    for (int i = 0; i < steps; i++)
    {
        float3 nextPos = rayPos + reflDir * stepLen;
        float3 d = nextPos - probeCentre;
        float rayDist = length(d);
        float scnDist = t_DepthCubeMap.SampleLevel(s_LinearClamp, d / max(rayDist, 1e-5), 0).r;
        float diff = rayDist - scnDist;

        // Require front-to-back crossing and reject foreground occluder depth cliffs
        if (prevDiff <= 0.0 && diff > 0.0)
        {
            float3 loPos = rayPos;
            float3 hiPos = nextPos;
            float loDiff = prevDiff;
            float hiDiff = diff;

            [loop]
            for (int b = 0; b < bisectSteps; b++)
            {
                float3 midPos = 0.5 * ( loPos + hiPos );
                float3 dm = midPos - probeCentre;
                float midLen = length( dm );
                float midScn = t_DepthCubeMap.SampleLevel(s_LinearClamp, dm / max(midLen, 1e-5), 0).r;
                float midDiff = midLen - midScn;
                if( midDiff > 0.0 )
                {
                    hiPos = midPos;
                    hiDiff = midDiff;
                }
                else
                {
                    loPos = midPos;
                    loDiff = midDiff;
                }
            }

            if ( ( hiDiff - loDiff ) <= maxJump )
            {
                float t = saturate( loDiff / min( loDiff - hiDiff, -1e-4 ) );
                float3 hitPos = lerp( loPos, hiPos, t );

                hitDist = length( hitPos - worldPos );
                occlusion = saturate( hitDist / ( probeFarDist * 0.5 ) );
                float3 hitD = hitPos - probeCentre;
                return hitD / max( length( hitD ), 1e-5 );
            }
        }

        rayPos = nextPos;
        prevDiff = diff;
    }
    return reflDir;
}



// can this probe see worldPos? 1 = fully visible, -> 0 = behind geometry.
// Bias keeps points lying ON a surface visible; fade softens the wall transition.
float ProbeVisibility(TextureCube depthCube, float3 worldPos, float3 probePos, float probeFarDist)
{
    float3 toP = worldPos - probePos;
    float dP = length(toP);
    float scn = depthCube.SampleLevel(s_LinearClamp, normalize(toP), 0).r;

    const float bias = probeFarDist * 0.02;				// tunable
    const float fade = probeFarDist * 0.10;				// tunable
    return saturate(1.0 - (dP - scn - bias) / fade);
}

struct PS_IN
{
	float4 position		: SV_Position;
	float4 texcoord0	: TEXCOORD0_centroid;
	float4 texcoord1	: TEXCOORD1_centroid;
	float4 texcoord2	: TEXCOORD2_centroid;
	float4 texcoord3	: TEXCOORD3_centroid;
	// ---- MS ( S-b1 C1 ): centroid: the lighting directions are taken inside the covered part of a pixel under MSAA ( a no-op without MSAA ) ----
	centroid float4 texcoord4	: TEXCOORD4_centroid;
	centroid float4 texcoord5	: TEXCOORD5_centroid;
	centroid float4 texcoord6	: TEXCOORD6_centroid;
	// ---- END MS ----
	float4 texcoord7	: TEXCOORD7_centroid;
	float4 color		: COLOR0;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*



void shEvaluateL2(float3 d, out float y[9])
{
    float x = d.x, yv = d.y, z = d.z;
    float x2 = x * x, y2 = yv * yv, z2 = z * z;

    y[0] = 1.0 / ( 2.0 * sqrt( 3.1415927 ) );
    y[1] = -sqrt( 3.0 / ( 4.0 * 3.1415927 ) ) * yv;
    y[2] = sqrt( 3.0 / ( 4.0 * 3.1415927 ) ) * z;
    y[3] = -sqrt( 3.0 / ( 4.0 * 3.1415927 ) ) * x;
    y[4] = sqrt( 15.0 / ( 4.0 * 3.1415927 ) ) * yv * x;
    y[5] = -sqrt( 15.0 / ( 4.0 * 3.1415927 ) ) * yv * z;
    y[6] = sqrt( 5.0 / ( 16.0 * 3.1415927 ) ) * (3.0 * z2 - 1.0);
    y[7] = -sqrt( 15.0 / ( 4.0 * 3.1415927 ) ) * x * z;
    y[8] = sqrt( 15.0 / ( 16.0 * 3.1415927 ) ) * (x2 - y2);
}

// c[9] = the stored RGB coefficients (first 9 / L2). Returns irradiance E(n).
float3 shEvaluateDiffuseL2RGB(float3 c[9], float3 n)
{
    float b[9];
    shEvaluateL2(n, b);

    const float A0 = 3.1415927;              // SphericalHarmonics
    const float A1 = 3.1415927 * 2.0 / 3.0;
    const float A2 = 3.1415927 * 1.0 / 4.0;

    float3 r = c[0] * b[0] * A0;
    r += (c[1] * b[1] + c[2] * b[2] + c[3] * b[3]) * A1;
    r += (c[4] * b[4] + c[5] * b[5] + c[6] * b[6] + c[7] * b[7] + c[8] * b[8]) * A2;
    return r;
}

void main( PS_IN fragment, out PS_OUT result )
{
	float2 baseUV = fragment.texcoord1.xy;
	float2 bumpUV = fragment.texcoord0.xy;
	float2 specUV = fragment.texcoord2.xy;

	// PSX affine texture mapping
	if( pc.rpPSXDistortions.z > 0.0 )
	{
		baseUV /= fragment.texcoord0.z;
		bumpUV /= fragment.texcoord0.z;
		specUV /= fragment.texcoord0.z;
	}

#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
	const float2 baseUVdx = ddx( baseUV );
	const float2 baseUVdy = ddy( baseUV );
	const float2 bumpUVdx = ddx( bumpUV );
	const float2 bumpUVdy = ddy( bumpUV );
	const float2 specUVdx = ddx( specUV );
	const float2 specUVdy = ddy( specUV );
	const float3 slotV = SlotSafeNormalize( pc.rpGlobalEyePos.xyz - fragment.texcoord7.xyz, float3( 0.0, 0.0, 1.0 ) );
	const float3 slotT = SlotSafeNormalize( float3( fragment.texcoord4.x, fragment.texcoord5.x, fragment.texcoord6.x ), float3( 1.0, 0.0, 0.0 ) );
	const float3 slotB = SlotSafeNormalize( float3( fragment.texcoord4.y, fragment.texcoord5.y, fragment.texcoord6.y ), float3( 0.0, 1.0, 0.0 ) );
	const float3 slotN = SlotSafeNormalize( float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z ), float3( 0.0, 0.0, 1.0 ) );
	const float3 slotViewTS = SlotSafeNormalize( float3( dot( slotT, slotV ), dot( slotB, slotV ), dot( slotN, slotV ) ), float3( 0.0, 0.0, 1.0 ) );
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
#else
	float4 bumpMap =		t_Normal.Sample( s_Material, bumpUV );
	float4 YCoCG =		t_BaseColor.Sample( s_Material, baseUV );
	float4 specMapSRGB =	t_Specular.Sample( s_Material, specUV );
#endif

	// rpShading.z bit 9 ( 512 ): the base color is BC7_SRGB, hardware-linearized on sample ( no YCoCg decode, no sRGB conversion )
	const bool baseColorIsLinearBC7 = ( uint( pc.rpShading.z + 0.5 ) & 512u ) != 0u;
	float3 diffuseMap = baseColorIsLinearBC7 ? YCoCG.rgb : sRGBToLinearRGB( ConvertYCoCgToRGB( YCoCG ) );

	float3 localNormal;
#if defined(USE_NORMAL_FMT_RGB8)
	localNormal.xy = bumpMap.rg - 0.5;
#else
	localNormal.xy = bumpMap.wy - 0.5;
#endif
	localNormal.z = sqrt( abs( dot( localNormal.xy, localNormal.xy ) - 0.25 ) );
	localNormal = normalize( localNormal );
	// ---- MS ( T1; review fix ) + TRACK J ( WP-J12 ) ----
	// the forward pass's kernel from the same normal ( the decoded one, before the contrast ), so a surface's probe
	// reflection widens alike on both paths ( Opus review 4, Neon review 5 ); above every exit, in uniform flow
#if MS_LIVE
	const uint shadingSwitches = uint( round( pc.rpShading.z ) );
	const bool t1On = ( shadingSwitches & 8u ) != 0u;
	const bool nvOn = ( shadingSwitches & 16u ) != 0u;
	const bool specAAOn = t1On || nvOn;
	float xSpecAdd = 0.0;
	[branch]
	if( t1On )
	{
		xSpecAdd = SpecularAAKernel( localNormal, pc.rpShadingTune.w );
	}
#if !defined(USE_NORMAL_FMT_RGB8)
	// WP-J12: the bumpiness the normal map's mip lost ( red, where the decode above leaves it free ), added to T1's in
	// GGX's alpha squared under the one cap
	if( nvOn )
	{
		xSpecAdd = min( xSpecAdd + NormalVarianceKernel( bumpMap.x ), 0.18 );
	}
#endif
#elif MS_DEF
	// the _def rows: Distant Bump Roughness on ( the _ext arm's bit 16; 2026-12-01 ) and T1 on ( bit 8, the owner's defaults of
	// 2026-12-05; its strength in the lane the _ext arm reads ): the same round widening of the ambient and probe roughness,
	// with no switch read ( the stretched mode shapes the direct lights' highlights only )
	float xSpecAdd = SpecularAAKernel( localNormal, pc.rpShadingTune.w );
#if !defined(USE_NORMAL_FMT_RGB8)
	xSpecAdd = min( xSpecAdd + NormalVarianceKernel( bumpMap.x ), 0.18 );
#endif
#endif
	// ---- END MS / TRACK J ----

	// globalPosition, rpGlobalEyePos and the probe parms (rpWobbleSky*, rpTexGen0*) are relative
	// to the render origin (eye-centred world axes)
    float3 globalPosition = fragment.texcoord7.xyz;
    float3 globalView = normalize(pc.rpGlobalEyePos.xyz - globalPosition);

	// View-dependent normal contrast
	// ---- MS ( S-b2 BUMP ) ----
#if MS_LIVE
	const float vdContrastMin = 1.0 + ( 1.0 - 1.0 ) * pc.rpShading.w;
	const float vdContrastMax = 1.0 + ( 1.4 - 1.0 ) * pc.rpShading.w;
#elif !MS_DEF
    const float vdContrastMin = 1.0;
    const float vdContrastMax = 1.4;
#endif
	// ---- END MS ----
#if MS_DEF
	// the _def rows ( the owner's defaults of 2026-12-05 ): r_normalContrastScale 0, a flat contrast of 1. What is left of the
	// block below is its last normalize, kept so the defaults draw what the _ext arm draws at 0
	localNormal = normalize( localNormal );
#else
	{

        float3 globalNormalPre;
        globalNormalPre.x = dot3(localNormal, fragment.texcoord4);
        globalNormalPre.y = dot3(localNormal, fragment.texcoord5);
        globalNormalPre.z = dot3(localNormal, fragment.texcoord6);
        globalNormalPre = normalize(globalNormalPre);

        float NdotV = saturate(dot3(globalNormalPre, globalView));
        float grazing = 1.0 - NdotV;
        float contrast = lerp(vdContrastMin, vdContrastMax, grazing);
        localNormal.xy *= contrast;
        localNormal = normalize(localNormal);
    }
#endif

    float3 globalNormal;
    globalNormal.x = dot3(localNormal, fragment.texcoord4);
    globalNormal.y = dot3(localNormal, fragment.texcoord5);
    globalNormal.z = dot3(localNormal, fragment.texcoord6);
    globalNormal = normalize(globalNormal);

	float3 reflectionVector = globalNormal * dot3( globalView, globalNormal );
	reflectionVector = normalize( ( reflectionVector * 2.0f ) - globalView );

#if 0
	// parallax box correction using portal area bounds
	float hitScale = 0.0;
	float3 bounds[2];
	bounds[0].x = pc.rpWobbleSkyX.x;
	bounds[0].y = pc.rpWobbleSkyX.y;
	bounds[0].z = pc.rpWobbleSkyX.z;

	bounds[1].x = pc.rpWobbleSkyY.x;
	bounds[1].y = pc.rpWobbleSkyY.y;
	bounds[1].z = pc.rpWobbleSkyY.z;

	// global fragment position
	float3 rayStart = fragment.texcoord7.xyz;

	// we can't start inside the box so move this outside and use the reverse path
	rayStart += reflectionVector * 10000.0;

	// only do a box <-> ray intersection test if we use a local cubemap
	if( ( pc.rpWobbleSkyX.w > 0.0 ) && AABBRayIntersection( bounds, rayStart, -reflectionVector, hitScale ) )
	{
		float3 hitPoint = rayStart - reflectionVector * hitScale;

		// pc.rpWobbleSkyZ is cubemap center
		reflectionVector = hitPoint - pc.rpWobbleSkyZ.xyz;
	}
#endif

	float vDotN = saturate( dot3( globalView, globalNormal ) );

#if MS_LIVE
	const uint specGMode = MatSlotSpecGMode( shadingSwitches );
	float3 baseColor = diffuseMap;
	float wearRoughShift;
	float retroMask;
	MatSlotApplyDiffuse( shadingSwitches, pc.rpDiffuseSlotParms, YCoCG.a, baseColor, wearRoughShift, retroMask );
	const float metallic = MatSlotResolveMetallic( shadingSwitches, pc.rpSpecGParms, specMapSRGB.g );
	const float slotSpecGMask = specMapSRGB.g;
	float roughness = saturate( specMapSRGB.r + wearRoughShift );
	if( specAAOn )
	{
		roughness = ApplySpecularAA( roughness, xSpecAdd );
	}
#elif MS_DEF
	const float metallic = specMapSRGB.g;
	const float roughness = ApplySpecularAA( specMapSRGB.r, xSpecAdd );		// the _def rows: J12 on by ruling
	const float3 baseColor = diffuseMap;
#else
	const float metallic = specMapSRGB.g;
	const float roughness = specMapSRGB.r;
	const float3 baseColor = diffuseMap;
#endif
	const float glossiness = 1.0 - roughness;
	float ao = specMapSRGB.b;

	// the vast majority of real-world materials (anything not metal or gems) have F(0)
	// values in a very narrow range (~0.02 - 0.08)

	// approximate non-metals with linear RGB 0.04 which is 0.08 * 0.5 (default in UE4)
	const float3 dielectricColor = _float3( 0.04 );

	float3 diffuseColor = baseColor * ( 1.0 - metallic );
	float3 specularColor = lerp( dielectricColor, baseColor, metallic );

	float3 kS = Fresnel_SchlickRoughness( specularColor, vDotN, roughness );
	float3 kD = ( float3( 1.0, 1.0, 1.0 ) - kS );

	//diffuseColor = float3( 1.0, 1.0, 1.0 );
	//diffuseColor = float3( 0.0, 0.0, 0.0 );

	// calculate the screen texcoord in the 0.0 to 1.0 range
	//float2 screenTexCoord = vposToScreenPosTexCoord( fragment.position.xy );
	float2 screenTexCoord = fragment.position.xy * pc.rpWindowCoord.xy;

	// ---- WP-R1 / WP-R2 / WP-R6: ambientFlags & GTAO bent-normal decode ( bit 256 gates RGBA8 .a=AO, .rgb=Nb ) ----
	const uint ambientFlags = ( uint )( pc.rpWobbleSkyY.w + 0.5 );
	const float4 ssaoSample = t_Ssao.Sample( s_LinearClamp, screenTexCoord );
	const float ssaoScalar = ( ( ambientFlags & 256u ) != 0u ) ? ssaoSample.a : ssaoSample.r;
	const float matAO = ao;
	ao = min( ao, ssaoScalar );

	const float3 rawNg = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
	const float lenNg = length( rawNg );
	const float3 Ng = ( lenNg > 1e-6 ) ? ( rawNg / lenNg ) : globalNormal;

	float3 bentN = Ng;
	float cosAlphaBent = 0.0;
	[branch]
	if( ( ambientFlags & 256u ) != 0u )
	{
		const float3 rawBent = ssaoSample.rgb * 2.0 - 1.0;
		const float bentLen2 = dot( rawBent, rawBent );
		bentN = ( bentLen2 > 1e-3 ) ? ( rawBent * rsqrt( bentLen2 ) ) : Ng;
		cosAlphaBent = sqrt( saturate( 1.0 - ssaoScalar ) );
	}
	// ---- END WP-R1 / WP-R2 / WP-R6 ----

	// evaluate diffuse IBL
    // Matches the bake's normalization: it stored shEvaluateDiffuse(...) / PI
	// (RenderWorld_envprobes), so divide by PI here too or be PI x too bright.
    float3 sh[9];
	[unroll]
    for (int i = 0; i < 9; i++)
    {
        sh[i] = pc.rpSHIrradiance[i].rgb;
    }
	// ---- WP-R2 ( Wave 1B ) + WP-R6: r_shHemisphereOcclusion ( bit 64 ): Roughton HLSH cone projection around bentN ( if bit 256 ) or Ng ----
    float3 irradiance;
    [branch]
    if( ( ambientFlags & 64u ) != 0u )
    {
        float3 hlshAxis = Ng;
        float cosAlpha = 0.0;
        float coneNorm = 1.0;
        [branch]
        if( ( ambientFlags & 256u ) != 0u )
        {
            hlshAxis = bentN;
            cosAlpha = min( cosAlphaBent, 0.85 );
            coneNorm = max( 1.0 - cosAlpha * cosAlpha, 0.05 );
        }
        const HLSHRGB hlsh = SH_ProjectToHLSHConeMultiplyRGB( sh, hlshAxis, cosAlpha );
        const float hemiBlocked = saturate( ( 1.0 - dot( hlshAxis, globalNormal ) ) * 0.5 );
        irradiance = ( max( HLSH_Evaluate( hlsh, globalNormal ), 0.0 ) + saturate( diffuseColor ) * max( hlsh.iZ, 0.0 ) * hemiBlocked ) / coneNorm;
    }
    else
    {
        irradiance = max( shEvaluateDiffuseL2RGB( sh, globalNormal ) / 3.14159265, 0.0 );
    }

    float2 envBRDF;
    float3 specularScatter;
    float3 specularScatterMat;
    [branch]
    if( ( ambientFlags & 512u ) != 0u )
    {
        envBRDF = SampleBrdfConeLut( t_BrdfConeLut, s_LinearClamp, vDotN, roughness, 0.0 );
        const float2 envBRDFMat = ( matAO < 0.999 ) ? SampleBrdfConeLut( t_BrdfConeLut, s_LinearClamp, vDotN, roughness, sqrt( saturate( 1.0 - matAO ) ) ) : envBRDF;
        specularScatterMat = EvalConeSpecularScatter( specularColor, envBRDF, envBRDFMat, matAO, specularScatter );
    }
    else
    {
        envBRDF = t_BrdfLut.SampleLevel(s_LinearClamp, float2(max(vDotN, 0.0), roughness), 0).rg;	// MS ( S-b1 C1 ): one mip, no derivative

	// multiple-scattering energy compensation - Fdez-Aguera
        float3 singleScatterSpec = specularColor * envBRDF.x + envBRDF.y;
        float singleScatterEnergy = envBRDF.x + envBRDF.y;
        float multiScatterEnergy = 1.0 - singleScatterEnergy;
        float3 averageFresnel = specularColor + (1.0 - specularColor) * (1.0 / 21.0);
        float3 multiScatterSpec = singleScatterSpec * averageFresnel / (1.0 - multiScatterEnergy * averageFresnel);
        specularScatter = singleScatterSpec + multiScatterSpec * multiScatterEnergy;
        specularScatterMat = specularScatter;
    }

	// energy left for diffuse after specular takes its full (multiscatter) share - replaces kD
    float3 diffuseEnergy = float3(1.0, 1.0, 1.0) - specularScatter;

	// ---- TRACK J ( WP-J8 ) + WP-R2 ( Wave 1B ): the diffuse AO. ambientFlags is hoisted above the SH lookup.
	// bit 5 ( 16 ) = Stewart-Langer physical multi-bounce; bit 2 ( 2 ) = Jimenez fit clamped below scalar AO ----
	float3 diffuseAO = float3( ao, ao, ao );
	[branch]
	if( ( ambientFlags & 16u ) != 0u )
	{
		diffuseAO = ao / max( 1.0 - saturate( diffuseColor ) * ( 1.0 - ao ), 1e-4 );
	}
	else if( ( ambientFlags & 2u ) != 0u )
	{
		float3 mbRho = saturate( diffuseColor );
		float3 mbA = 2.0404 * mbRho - 0.3324;
		float3 mbB = -4.7951 * mbRho + 0.6417;
		float3 mbC = 2.7552 * mbRho + 0.6903;
		float3 mbG = ( ( mbA * ao + mbB ) * ao + mbC ) * ao;
		float mbMax = max( max( mbG.r, mbG.g ), max( mbG.b, 1e-4 ) );
		diffuseAO = ao * mbG / mbMax;
	}
	float3 diffuseLight = ( diffuseEnergy * irradiance * diffuseColor ) * diffuseAO * ( pc.rpDiffuseModifier.xyz * 1.0 );
	// ---- END TRACK J ----
	// ---- WP-BC7-SLOTS ( Stage 2 ): specSlot sheen / clearcoat on ambient IBL ----
#if MS_LIVE
	float coatMask = 0.0;
	float coatRough = 1.0;
	float coatFresnel = 0.0;
	[branch]
	if( specGMode == MAT_SLOT_SPECG_SHEEN )
	{
		float3 sheenColor;
		float sheenRough;
		float sheenStr;
		MatSlotUnpackSheen( pc.rpSpecGParms, sheenColor, sheenRough, sheenStr );
		const float sheenMask = saturate( slotSpecGMask * sheenStr );
		diffuseLight = diffuseLight * MatSlotSheenDiffuseAtten( sheenColor, sheenMask, vDotN, sheenRough )
					   + MatSlotEvalSheenIBL( sheenColor, sheenRough, sheenMask, vDotN, irradiance ) * ao * pc.rpDiffuseModifier.xyz;
	}
	else if( specGMode == MAT_SLOT_SPECG_CLEARCOAT )
	{
		const float coatMaskRaw = saturate( slotSpecGMask * pc.rpSpecGParms.x );
		[branch]
		if( coatMaskRaw > 0.001 )
		{
			coatMask = coatMaskRaw;
			coatRough = MatSlotCoatRoughness( pc.rpSpecGParms, specAAOn, xSpecAdd );
			coatFresnel = MatSlotCoatFresnel( vDotN );
			const float coatAttenIbl = MatSlotCoatIBLAtten( coatMask, vDotN );
			diffuseLight *= coatAttenIbl;
			specularScatterMat *= coatAttenIbl;
		}
	}
#endif
	// ---- END WP-BC7-SLOTS ----
	
	// ---- TRACK J ( noLSAO ): the large-scale depth AO ( LargeScaleDepthAO: six taps of the nearest probe's depth cube, the diffuse ambient times lerp( 1, largeAO, 0.5 ) ) is removed by the owner's ruling 35 of 2026-12-03 ----

	// cube: full chain, hardware seam filtering. No octahedral mip cap
    const float MAX_REFLECTION_LOD = float(NUM_RADIANCE_MIPS - 1);
    float mip = roughness * MAX_REFLECTION_LOD;

	// parallax-correct march, per-probe reprojection, visibility-weighted blend
	// Gated on probe validity (rpWobbleSkyX.w == 1)
	// ---- MS ( A2b ) ----
#if MS_LIVE
	float3 reflRay;
	bool retroOn;
	float retroWeight;
	float retroAtten;
	float3 retroRay;
	const float anisoAmb = ( ( uint( pc.rpShading.z ) & 4u ) != 0u ) ? pc.rpSpecularModifier.w : 0.0;
	RetroComputeIBLRays(
		globalNormal,
		float3( fragment.texcoord4.x, fragment.texcoord5.x, fragment.texcoord6.x ),
		float3( fragment.texcoord4.y, fragment.texcoord5.y, fragment.texcoord6.y ),
		globalView,
		reflectionVector,
		roughness,
		vDotN,
		anisoAmb,
		pc.rpDiffuseModifier.w,
		( uint( pc.rpShading.z ) & 64u ) != 0u,
		reflRay,
		retroOn,
		retroWeight,
		retroAtten,
		retroRay,
		retroMask );
	const bool retroFull = retroOn && ( retroWeight >= 0.995 );
	#define MS_REFL_RAY reflRay
#else
	#define MS_REFL_RAY reflectionVector
#endif
	// ---- END MS ----
    float3 reflDir = MS_REFL_RAY;
    float reflOcclusion = 1.0;
    float3 blend = pc.rpLocalLightOrigin.xyz; // barycentric weights from the frontend
    float3 dir1 = MS_REFL_RAY;
    float3 dir2 = MS_REFL_RAY;
    float3 dir3 = MS_REFL_RAY;
	const float baseMip = mip;

	// ---- TRACK K ( K5b, form G ): where the resolved reflection covers the pixel whole ( coverage 1 ) the probe's share is 0:
	// its parallax march, the probes' visibility and the three cube taps are skipped. The same arithmetic where it runs ----
	const bool probesActive = ( pc.rpWobbleSkyX.w > 0.0 );
	const float probeFarDist = probesActive ? length( pc.rpWobbleSkyY.xyz - pc.rpWobbleSkyZ.xyz ) : 0.0;
	// ---- WP-R1 / WP-R2 ( Wave 1B ): the specular gates hoisted above the march, so Stage A can price the probe before it is fetched ----
	// Gate specular IBL by local irradiance independent of ambient slider,
	float irradianceLum = dot( irradiance, float3( 0.2126, 0.7152, 0.0722 ) );
	// Tunable: irradiance level below which specular IBL begins to fade.
	const float specGateThreshold = 0.005;
	float specGate = smoothstep( 0.0, specGateThreshold, irradianceLum );
	// Gate dielectric IBL specular to kill bleed in dim areas,
	float specVisibility = lerp( specGate, 1.0, metallic );
	float specAO = ComputeSpecularAO( vDotN, ao, roughness );
#if MS_LIVE
	float retroSpecAO = specAO;
#endif
	float3 probeReflRay = MS_REFL_RAY;
	[branch]
	if( ( ambientFlags & 512u ) != 0u )
	{
		[branch]
		if( ( ambientFlags & 256u ) != 0u )
		{
			const float bentSpecVis = ComputeBentSpecularAO( MS_REFL_RAY, bentN, ssaoScalar, roughness );
			specAO = bentSpecVis;
		#if MS_LIVE
			if( !retroFull )
		#endif
			{
				probeReflRay = SteerBentReflection( MS_REFL_RAY, bentN, roughness, bentSpecVis );
			}
		#if MS_LIVE
			retroSpecAO = retroOn ? ComputeBentSpecularAO( retroRay, bentN, ssaoScalar, roughness ) : specAO;
		#endif
			reflDir = probeReflRay;
			dir1 = probeReflRay;
			dir2 = probeReflRay;
			dir3 = probeReflRay;
		}
		else
		{
			specAO = ComputeSpecularAO( vDotN, ssaoScalar, roughness );
		#if MS_LIVE
			retroSpecAO = specAO;
		#endif
		}
	}
	else if( ( ambientFlags & 256u ) != 0u )
	{
		const float bentSpecVis = ComputeBentSpecularAO( MS_REFL_RAY, bentN, ssaoScalar, roughness );
		specAO = ComputeSpecularAO( vDotN, matAO, roughness ) * bentSpecVis;
	#if MS_LIVE
		if( !retroFull )
	#endif
		{
			probeReflRay = SteerBentReflection( MS_REFL_RAY, bentN, roughness, bentSpecVis );
		}
	#if MS_LIVE
		retroSpecAO = specAO;
	#endif
		reflDir = probeReflRay;
		dir1 = probeReflRay;
		dir2 = probeReflRay;
		dir3 = probeReflRay;
	}
	// Marmoset Horizon Fade trick ( Ng hoisted above the SH lookup )
	const half horizonFade = 1.3;
	half horiz = saturate( 1.0 + horizonFade * min( dot3( reflectionVector, globalNormal ), dot3( reflectionVector, Ng ) ) );
	horiz *= horiz;
#if MS_LIVE
	const float coatHoriz = float( horiz );
	const float coatSpecAO = ( coatMask > 0.0 ) ? ComputeSpecularAO( vDotN, ao, coatRough ) : 0.0;
#endif
	// ---- WP-RETRO ( Wave 1A ): involutory ray horizon fade and grazing attenuation ----
#if MS_LIVE
	half retroHoriz = 1.0;
	[branch]
	if( retroOn )
	{
		retroHoriz = saturate( 1.0 + horizonFade * min( dot3( retroRay, globalNormal ), dot3( retroRay, Ng ) ) );
		retroHoriz *= retroHoriz;
		[branch]
		if( retroFull )
		{
			horiz = retroHoriz * retroAtten;
		}
	}
#endif
	// ---- END WP-RETRO ----
	// ---- WP-R2 ( Wave 1B ): the probe early-cull controls ( rpWobbleSkyZ.w and ambientFlags ) ----
	const float probeCullThresh = pc.rpWobbleSkyZ.w;
	const bool probeCullOn = ( probeCullThresh > 0.0 ) && ( ( ambientFlags & 8u ) == 0u );
	const bool roughMarchCap = ( ( ambientFlags & 32u ) != 0u );
#if USE_SSR
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
	const bool slotUseSsr = ( uint( pc.rpShading.z ) & 128u ) != 0u;
	const float4 ssrTap = slotUseSsr ? SsrTapLoad( fragment.position.xy ) : float4( 0.0, 0.0, 0.0, 0.0 );
#else
	const float4 ssrTap = SsrTapLoad( fragment.position.xy );
#endif
	const bool ssrProbeShare = ssrTap.a < 1.0;
	const float probeShare = saturate( 1.0 - ssrTap.a );
#else
	const bool ssrProbeShare = true;
	const float probeShare = 1.0;
#endif
#if MS_LIVE
	const bool retroBlend = retroOn && ( retroWeight < 0.995 );
	const float probeHorizShare = retroBlend
		? ( float( horiz ) * probeShare * ( 1.0 - retroWeight ) + float( retroHoriz * retroAtten ) * retroWeight )
		: ( float( horiz ) * probeShare );
	const bool needProbeSample = ssrProbeShare || retroBlend;
#else
	const float probeHorizShare = float( horiz ) * probeShare;
	const bool needProbeSample = ssrProbeShare;
#endif
	// ---- Stage A: price the probe with zero cubemap taps. This program has no J35: the SH is the view's alone, so there are
	// no per-probe harmonics to fold and the upper bound is the weight itself ----
#if MS_LIVE
	const float probeCullSpecAO = retroBlend ? max( specAO, retroSpecAO ) : specAO;
#else
	const float probeCullSpecAO = specAO;
#endif
	float3 maxProbeW_A = specularScatterMat * pc.rpSpecularModifier.xyz * probeHorizShare * fragment.color.rgb * ( specVisibility * probeCullSpecAO );
#if MS_LIVE
	maxProbeW_A += pc.rpSpecularModifier.xyz * fragment.color.rgb * ( coatMask * coatFresnel * coatSpecAO * coatHoriz * probeShare * specVisibility );
#endif
	const bool passStageA = !probeCullOn || ( max( maxProbeW_A.r, max( maxProbeW_A.g, maxProbeW_A.b ) ) > probeCullThresh );
	// ---- Stage B: the probes' visibility, then the march and the three taps ----
	[branch]
	if( passStageA && probesActive && needProbeSample )
	{
		float v1 = ( pc.rpTexGen0S.w > 0.0 ) ? ProbeVisibility( t_DepthCubeMap, fragment.texcoord7.xyz, pc.rpTexGen0S.xyz, probeFarDist ) : 1.0;
		float v2 = ( pc.rpTexGen0T.w > 0.0 ) ? ProbeVisibility( t_DepthCubeMap2, fragment.texcoord7.xyz, pc.rpTexGen0T.xyz, probeFarDist ) : 1.0;
		float v3 = ( pc.rpTexGen0Q.w > 0.0 ) ? ProbeVisibility( t_DepthCubeMap3, fragment.texcoord7.xyz, pc.rpTexGen0Q.xyz, probeFarDist ) : 1.0;
		float3 w = blend * float3( v1, v2, v3 );
		float s = w.x + w.y + w.z;
		blend = ( s > 0.02 ) ? ( w / s ) : blend;
	}
	float3 radiance = float3( 0.0, 0.0, 0.0 );
#if MS_LIVE
	float3 coatRadiance = float3( 0.0, 0.0, 0.0 );
	float coatOcclusion = 1.0;
#endif
	[branch]
	if( passStageA && ssrProbeShare )
	{
		[branch]
		if( probesActive )
		{
			float reflHitDist;
#if MS_LIVE
			const float marchRough = ( coatMask > 0.01 ) ? min( roughness, lerp( roughness, coatRough, coatMask ) ) : roughness;
#else
			const float marchRough = roughness;
#endif
			// march the depth cube from its capture origin (rpTexGen0S); the box only sizes the march
			reflDir = ParallaxCorrectAndOcclude( fragment.texcoord7.xyz, probeReflRay, pc.rpTexGen0S.xyz, probeFarDist, marchRough, roughMarchCap, reflOcclusion, reflHitDist );
			// distant reflected geometry blurs with roughness (optional)
			mip = min( MAX_REFLECTION_LOD, baseMip + roughness * saturate( reflHitDist / probeFarDist ) * 2.0 );
			// the march walked along the reflection ray from the fragment, so hitPos sits on that ray; re-project it into each probe
			float3 hitPos = fragment.texcoord7.xyz + probeReflRay * reflHitDist;
#undef MS_REFL_RAY
			dir1 = ( pc.rpTexGen0S.w > 0.0 ) ? normalize( hitPos - pc.rpTexGen0S.xyz ) : reflDir;
			dir2 = ( pc.rpTexGen0T.w > 0.0 ) ? normalize( hitPos - pc.rpTexGen0T.xyz ) : reflDir;
			dir3 = ( pc.rpTexGen0Q.w > 0.0 ) ? normalize( hitPos - pc.rpTexGen0Q.xyz ) : reflDir;
		}
		radiance = t_RadianceCubeMap1.SampleLevel( s_LinearClamp, dir1, mip ).rgb * blend.x;
		radiance += t_RadianceCubeMap2.SampleLevel( s_LinearClamp, dir2, mip ).rgb * blend.y;
		radiance += t_RadianceCubeMap3.SampleLevel( s_LinearClamp, dir3, mip ).rgb * blend.z;
#if MS_LIVE
		[branch]
		if( coatMask > 0.001 )
		{
			const bool coatOnMarch = all( probeReflRay == reflectionVector );
			const float coatMip = coatRough * MAX_REFLECTION_LOD;
			coatOcclusion = coatOnMarch ? reflOcclusion : 1.0;
			coatRadiance = t_RadianceCubeMap1.SampleLevel( s_LinearClamp, coatOnMarch ? dir1 : reflectionVector, coatMip ).rgb * blend.x;
			coatRadiance += t_RadianceCubeMap2.SampleLevel( s_LinearClamp, coatOnMarch ? dir2 : reflectionVector, coatMip ).rgb * blend.y;
			coatRadiance += t_RadianceCubeMap3.SampleLevel( s_LinearClamp, coatOnMarch ? dir3 : reflectionVector, coatMip ).rgb * blend.z;
		}
#endif
	}

	// ---- WP-RETRO ( Wave 1A ): a blended material: the involutory ray's own parallax-corrected probe tap ( a full-weight
	// draw took its own through the chain above ) ----
#if MS_LIVE
	float3 retroRadiance = float3( 0.0, 0.0, 0.0 );
	float retroOcclusion = 1.0;
	[branch]
	if( passStageA && retroBlend )
	{
		float3 rDir1 = retroRay;
		float3 rDir2 = retroRay;
		float3 rDir3 = retroRay;
		float retroMip = baseMip;
		[branch]
		if( probesActive )
		{
			float retroHitDist;
			const float3 rDir = ParallaxCorrectAndOcclude( fragment.texcoord7.xyz, retroRay, pc.rpTexGen0S.xyz, probeFarDist, roughness, roughMarchCap, retroOcclusion, retroHitDist );
			retroMip = min( MAX_REFLECTION_LOD, baseMip + roughness * saturate( retroHitDist / probeFarDist ) * 2.0 );
			const float3 retroHitPos = fragment.texcoord7.xyz + retroRay * retroHitDist;
			rDir1 = ( pc.rpTexGen0S.w > 0.0 ) ? normalize( retroHitPos - pc.rpTexGen0S.xyz ) : rDir;
			rDir2 = ( pc.rpTexGen0T.w > 0.0 ) ? normalize( retroHitPos - pc.rpTexGen0T.xyz ) : rDir;
			rDir3 = ( pc.rpTexGen0Q.w > 0.0 ) ? normalize( retroHitPos - pc.rpTexGen0Q.xyz ) : rDir;
		}
		retroRadiance = t_RadianceCubeMap1.SampleLevel( s_LinearClamp, rDir1, retroMip ).rgb * blend.x;
		retroRadiance += t_RadianceCubeMap2.SampleLevel( s_LinearClamp, rDir2, retroMip ).rgb * blend.y;
		retroRadiance += t_RadianceCubeMap3.SampleLevel( s_LinearClamp, rDir3, retroMip ).rgb * blend.z;
	}
#endif
	// ---- END WP-RETRO ----


#if 0
	result.color.rgb = float3( envBRDF.x, envBRDF.y, 0.0 );
	result.color.w = fragment.color.a;
	return;
#endif

	float3 specularLight = radiance * specularScatterMat * specAO * specVisibility * reflOcclusion * pc.rpSpecularModifier.xyz;
#if MS_LIVE
	const float3 coatWeight = ( coatMask * coatFresnel * coatHoriz ) * pc.rpSpecularModifier.xyz;
	const float3 coatProbeOccluded = coatRadiance * ( specVisibility * coatOcclusion * coatSpecAO );
#endif

	//float3 lightColor = sRGBToLinearRGB( pc.rpAmbientColor.rgb );
	float3 lightColor = ( pc.rpAmbientColor.rgb );

	//result.color.rgb = diffuseLight;
	//result.color.rgb = diffuseLight * lightColor;
	//result.color.rgb = specularLight;
	// ---- TRACK K ( WP-K5 ): a tagged surface in a view that traces: the bounded weight over the reflection and the probe's
	// uncovered share ( ssr_tap.inc.hlsl ); untagged draws compile the line below, as today ----
#if USE_SSR
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
	float3 ssrSpec = slotUseSsr
		? SsrTapSpecularFrom( ssrTap, specularScatterMat * pc.rpSpecularModifier.xyz * horiz * fragment.color.rgb,
							  radiance * specVisibility * reflOcclusion * specAO )
		: ( specularLight * horiz * fragment.color.rgb );
#else
	float3 ssrSpec = SsrTapSpecularFrom( ssrTap, specularScatterMat * pc.rpSpecularModifier.xyz * horiz * fragment.color.rgb,
										 radiance * specVisibility * reflOcclusion * specAO );
#endif
	#if MS_LIVE
	[branch]
	if( retroBlend )
	{
		const float3 specRetro = retroRadiance * specularScatterMat * retroSpecAO * specVisibility * retroOcclusion * pc.rpSpecularModifier.xyz * fragment.color.rgb;
		ssrSpec = lerp( ssrSpec, specRetro * retroHoriz * retroAtten, retroWeight );
	}
	[branch]
	if( coatMask > 0.001 )
	{
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
		ssrSpec += slotUseSsr
			? SsrTapSpecularFrom( ssrTap, coatWeight * fragment.color.rgb, coatProbeOccluded )
			: ( ( coatWeight * coatProbeOccluded ) * fragment.color.rgb );
#else
		ssrSpec += SsrTapSpecularFrom( ssrTap, coatWeight * fragment.color.rgb, coatProbeOccluded );
#endif
	}
	#endif
	result.color.rgb = diffuseLight * lightColor * fragment.color.rgb + ssrSpec;
#else
	// ---- WP-RETRO ( Wave 1A ): blended retro composition ----
	#if MS_LIVE
	[branch]
	if( retroBlend )
	{
		const float3 specRetro = retroRadiance * specularScatterMat * retroSpecAO * specVisibility * retroOcclusion * pc.rpSpecularModifier.xyz;
		result.color.rgb = ( diffuseLight * lightColor + lerp( specularLight * horiz, specRetro * retroHoriz * retroAtten, retroWeight ) ) * fragment.color.rgb;
	}
	else
	#endif
	{
		result.color.rgb = (diffuseLight * lightColor + specularLight * horiz) * fragment.color.rgb;
	}
	// ---- END WP-RETRO ----
#if MS_LIVE
	[branch]
	if( coatMask > 0.001 )
	{
		result.color.rgb += ( coatWeight * coatProbeOccluded ) * fragment.color.rgb;
	}
#endif
#endif
	// ---- TRACK K end ----
	//result.color.rgb = localNormal.xyz * 0.5 + 0.5;
	//result.color.rgb = float3( ao );
	result.color.w = fragment.color.a;
}
