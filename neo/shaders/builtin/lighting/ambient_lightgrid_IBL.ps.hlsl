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
Texture2D t_IrradianceCubeMap	: register( t7 VK_DESCRIPTOR_SET( 2 ) );
TextureCube t_RadianceCubeMap1	: register( t8 VK_DESCRIPTOR_SET( 2 ) );
TextureCube t_RadianceCubeMap2	: register( t9 VK_DESCRIPTOR_SET( 2 ) );
TextureCube t_RadianceCubeMap3	: register( t10 VK_DESCRIPTOR_SET( 2 ) );
TextureCube t_DepthCubeMap		: register( t12 VK_DESCRIPTOR_SET( 2 ) );
TextureCube t_DepthCubeMap2		: register( t13 VK_DESCRIPTOR_SET( 2 ) );	// inter-probe distance 1
TextureCube t_DepthCubeMap3		: register( t14 VK_DESCRIPTOR_SET( 2 ) );	// inter-probe distance 2
#define NUM_RADIANCE_MIPS 10

SamplerState s_Material			: register( s0 VK_DESCRIPTOR_SET( 3 ) ); // (Wrap) Anisotropic sampler: normal sampler & specular sampler
SamplerState s_LinearClamp		: register( s1 VK_DESCRIPTOR_SET( 3 ) ); // (Clamp) Linear sampler: brdf lut sampler & ssao sampler
//SamplerState s_Light			: register( s2 VK_DESCRIPTOR_SET( 3 )); // (Clamp) Anisotropic sampler: irradiance, radiance 1, 2 and 3.

// ---- TRACK K ( WP-K5 ): the SSR twin's tap ( builtin/ssr/ambient_lightgrid_ssr.ps.hlsl defines USE_SSR ) ----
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

// ---------------------------------------------------------------------------
// can this probe see worldPos? 1 = fully visible, -> 0 = behind geometry.
// Bias keeps points lying ON a surface visible; fade softens the wall transition.
// ---------------------------------------------------------------------------
float ProbeVisibility(TextureCube depthCube, float3 worldPos, float3 probePos, float probeFarDist)
{
    float3 toP = worldPos - probePos;
    float dP = length(toP);
    float scn = depthCube.SampleLevel(s_LinearClamp, normalize(toP), 0).r;

    const float bias = probeFarDist * 0.02; // tunable
    const float fade = probeFarDist * 0.10; // tunable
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
// ---- TRACK J ( WP-J8 ) ----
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
// ---- END TRACK J ----

// ---- TRACK J ( WP-J35 ) + WP-R1 ( Wave 1B ): the probe-reflection guard, split into three so the two-stage cull can price
// the probe before it is fetched ( the same three functions as forward.ps.hlsl's grid rows, line for line ).
// J35_EvalProbeLuminances folds the three probes' luminance harmonics ( rpSHIrradiance[0..8].xyz, folded on the CPU by
// R_FindClosestEnvironmentProbes: band factor, basis constant and sign, 1 / pi; lane x / y / z = probe 1 / 2 / 3; .w of slots
// 0..2 is 1 where that probe has harmonics; .w of slot 3 is K ) onto a normal. J35_ProbeReflectionGuardUpperBound is a
// provable upper bound ( never below the exact guard ) for Stage A's cull; J35_ProbeReflectionGuardFromE is the exact guard,
// the same arithmetic the old single function had, taking the already-folded e / eBlendRaw. cameraBlend is the front end's,
// pixelBlend the radiance's own weights ( after each probe's visibility ). withD2: also WP-J8's ratio with the camera's
// weights, so the result is never brighter than today's D2. rawRatio: the unclamped ratio for the debug view, -1 where the
// factor is 1 for want of data. Every test is written so a NaN takes the factor 1
void J35_EvalProbeLuminances( float3 n, float3 cameraBlend, out float3 e, out float eBlendRaw )
{
	const float x = n.x, y = n.y, z = n.z;
	e = pc.rpSHIrradiance[0].xyz;
	e += pc.rpSHIrradiance[1].xyz * y;
	e += pc.rpSHIrradiance[2].xyz * z;
	e += pc.rpSHIrradiance[3].xyz * x;
	e += pc.rpSHIrradiance[4].xyz * ( x * y );
	e += pc.rpSHIrradiance[5].xyz * ( y * z );
	e += pc.rpSHIrradiance[6].xyz * ( 3.0 * z * z - 1.0 );
	e += pc.rpSHIrradiance[7].xyz * ( x * z );
	e += pc.rpSHIrradiance[8].xyz * ( x * x - y * y );
	eBlendRaw = dot( e, cameraBlend );			// the camera blend's luminance before any clamp: sum_c W_c B_c( n )
	e = max( e, 0.0 );							// each probe's light clamped at 0 before the blend
}

float J35_ProbeReflectionGuardUpperBound( float surfaceLum, float3 e, float eBlendRaw, float3 cameraBlend, bool withD2 )
{
	if( !( surfaceLum > 0.0 ) )
	{
		return 1.0;								// every grid tap skipped: missing data, not a dark room ( J8's rule )
	}
	float factor = 1.0;
	const float3 has = float3( pc.rpSHIrradiance[0].w, pc.rpSHIrradiance[1].w, pc.rpSHIrradiance[2].w );
	bool anyMissingHas = false;
	int activeCount = 0;
	float minActiveE = 1e30;
	[unroll]
	for( int i = 0; i < 3; i++ )
	{
		if( cameraBlend[i] > 0.0 )
		{
			if( has[i] > 0.0 && e[i] >= 0.0 )
			{
				minActiveE = min( minActiveE, e[i] );
				activeCount++;
			}
			else
			{
				anyMissingHas = true;
			}
		}
	}
	if( !anyMissingHas && activeCount > 0 && minActiveE > 0.0 )
	{
		factor = saturate( surfaceLum / max( minActiveE, 1e-4 ) );
	}
	if( withD2 )
	{
		const float eCamera = max( dot( e, cameraBlend ), eBlendRaw + pc.rpSHIrradiance[3].w );
		if( eCamera >= 0.0 && ( eCamera > 0.0 || dot( has, cameraBlend ) > 0.0 ) )
		{
			factor = min( factor, saturate( ( surfaceLum * ( 1.0 - 1.0 / 4096.0 ) ) / max( eCamera, 1e-4 ) ) );
		}
	}
	return factor;
}

float J35_ProbeReflectionGuardFromE( float surfaceLum, float3 e, float eBlendRaw, float3 pixelBlend, float3 cameraBlend, bool withD2, out float rawRatio )
{
	rawRatio = -1.0;
	if( !( surfaceLum > 0.0 ) )
	{
		return 1.0;
	}
	float factor = 1.0;
	const float3 has = float3( pc.rpSHIrradiance[0].w, pc.rpSHIrradiance[1].w, pc.rpSHIrradiance[2].w );
	const float3 w = pixelBlend * has;
	const float wSum = w.x + w.y + w.z;
	const float eProbes = dot( e, w ) / max( wSum, 1e-6 );
	if( wSum > 1e-6 && eProbes > 0.0 )
	{
		rawRatio = min( surfaceLum / max( eProbes, 1e-4 ), 60000.0 );
		factor = saturate( surfaceLum / max( eProbes, 1e-4 ) );
	}
	if( withD2 )
	{
		// WP-J8 clamps each colour channel of the camera blend B: its denominator sum_c W_c max( B_c, 0 ) is at most
		// eBlendRaw + K ( K = rpSHIrradiance[3].w, the front end's bound on the blend's negative channels ), which the per-probe
		// clamp alone can fall below where a channel of the blend goes below zero. With the larger of the two this copy of D2's
		// denominator is never below J8's; where K is 0 the max returns the per-probe sum as before ( review stage 2 )
		const float eCamera = max( dot( e, cameraBlend ), eBlendRaw + pc.rpSHIrradiance[3].w );
		// a probe with harmonics and a denominator at or below 0 ( rounding at a zero of the blend ): the floor, not a skip, so
		// this copy never stays at 1 where J8's ratio darkens; no probe with harmonics: J8's rule, left as the gate has it
		if( eCamera > 0.0 || dot( has, cameraBlend ) > 0.0 )
		{
			// D2's ratio with the surface's light less 2^-12, inside the saturate ( so a fully lit surface keeps 1 ): this recomputation
			// from luminance harmonics differs from J8's RGB one in the last bits, and the margin keeps a pixel where D2 binds at or
			// below D2's ( gate 3 found single half-float steps above it without it )
			factor = min( factor, saturate( ( surfaceLum * ( 1.0 - 1.0 / 4096.0 ) ) / max( eCamera, 1e-4 ) ) );
		}
	}
	return factor;
}
// ---- END TRACK J ----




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

	// globalPosition, rpGlobalEyePos, the probe parms (rpWobbleSky*, rpTexGen0*) and the grid origin
	// (rpGlobalLightOrigin) are relative to the render origin (eye-centred world axes)
    float3 globalPosition = fragment.texcoord7.xyz;
    float3 globalView = normalize(pc.rpGlobalEyePos.xyz - globalPosition);


	// View-dependent normal contrast
	// ---- MS ( S-b2 BUMP ) ----
#if MS_LIVE
	const float vdContrastMin = 1.0 + ( 0.8 - 1.0 ) * pc.rpShading.w;
	const float vdContrastMax = 1.0 + ( 1.2 - 1.0 ) * pc.rpShading.w;
#elif !MS_DEF
    const float vdContrastMin = 0.8;
    const float vdContrastMax = 1.2;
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
	[branch]
	if( ( ambientFlags & 256u ) != 0u )
	{
		const float3 rawBent = ssaoSample.rgb * 2.0 - 1.0;
		const float bentLen2 = dot( rawBent, rawBent );
		bentN = ( bentLen2 > 1e-3 ) ? ( rawBent * rsqrt( bentLen2 ) ) : Ng;
	}
	// ---- END WP-R1 / WP-R2 / WP-R6 ----

	// evaluate diffuse IBL
	// ---- WP-R2 ( Wave 1B ) + WP-R6: r_lightGridConeSteer ( bit 128 ): steer toward bentN ( when bit 256 ) else Ng ----
	float3 gridNormal = globalNormal;
	[branch]
	if( ( ambientFlags & 128u ) != 0u )
	{
		const float3 steerTarget = ( ( ambientFlags & 256u ) != 0u ) ? bentN : Ng;
		const float3 steered = lerp( steerTarget, globalNormal, sqrt( saturate( ao ) ) );
		const float stLen2 = dot( steered, steered );
		gridNormal = ( stLen2 > 1e-12 ) ? ( steered * rsqrt( stLen2 ) ) : steerTarget;
		const float gnd = dot( gridNormal, Ng );
		if( gnd < -0.1 )
		{
			const float3 tangent = gridNormal - gnd * Ng;
			const float tLen2 = dot( tangent, tangent );
			gridNormal = ( tLen2 > 1e-12 ) ? ( tangent * ( sqrt( 1.0 - 0.1 * 0.1 ) * rsqrt( tLen2 ) ) - 0.1 * Ng ) : Ng;
		}
	}
	float2 normalizedOctCoord = octEncode( gridNormal );
	// ---- END WP-R2 ----
	float2 normalizedOctCoordZeroOne = ( normalizedOctCoord + float2( 1.0, 1.0 ) ) * 0.5;

// lightgrid atlas

	//float3 lightGridOrigin = float3( -192.0, -128.0, 0 );
	//float3 lightGridSize = float3( 64.0, 64.0, 128.0 );
	//int3 lightGridBounds = int3( 7, 7, 3 );

	// grid origin relative to the render origin (eye-centred world axes); size and counts are not positions
	float3 lightGridOrigin = pc.rpGlobalLightOrigin.xyz;
	float3 lightGridSize = pc.rpJitterTexScale.xyz;
	int3 lightGridBounds = int3( pc.rpJitterTexOffset.x, pc.rpJitterTexOffset.y, pc.rpJitterTexOffset.z );

	float invXZ = ( 1.0 / ( lightGridBounds[0] * lightGridBounds[2] ) );
	float invY = ( 1.0 / lightGridBounds[1] );

	normalizedOctCoordZeroOne.x *= invXZ;
	normalizedOctCoordZeroOne.y *= invY;

	int3 gridCoord = int3( 0, 0, 0 );
	float3 frac;
	float3 lightOrigin = globalPosition - lightGridOrigin;

	for( int j = 0; j < 3; j++ )
	{
		float           v;

		// walls can be sampled behind the grid sometimes so avoid negative weights
		v = max( 0, lightOrigin[j] * ( 1.0 / lightGridSize[j] ) );
		gridCoord[j] = int( floor( v ) );
		frac[ j ] = v - gridCoord[ j ];

		if( gridCoord[j] < 0 )
		{
			gridCoord[j] = 0;
		}
		else if( gridCoord[j] >= lightGridBounds[j] - 1 )
		{
			gridCoord[j] = lightGridBounds[j] - 1;
		}
	}

	// trilerp the light value
	int3 gridStep;

	gridStep[0] = 1;
	gridStep[1] = lightGridBounds[0];
	gridStep[2] = lightGridBounds[0] * lightGridBounds[1];

	float totalFactor = 0.0;
	float3 irradiance = float3( 0.0, 0.0, 0.0 );

	/*
	for( int i = 0; i < 8; i++ )
	{
		for( int j = 0; j < 3; j++ )
		{
			if( i & ( 1 << j ) )

		results in these offsets
	*/
	const float3 cornerOffsets[8] =
	{
		float3( 0.0, 0.0, 0.0 ),
		float3( 1.0, 0.0, 0.0 ),
		float3( 0.0, 2.0, 0.0 ),
		float3( 1.0, 2.0, 0.0 ),
		float3( 0.0, 0.0, 4.0 ),
		float3( 1.0, 0.0, 4.0 ),
		float3( 0.0, 2.0, 4.0 ),
		float3( 1.0, 2.0, 4.0 )
	};

	for( int i = 0; i < 8; i++ )
	{
		float factor = 1.0;

		int3 gridCoord2 = gridCoord;

		for( int j = 0; j < 3; j++ )
		{
			if( cornerOffsets[ i ][ j ] > 0.0 )
			{
				factor *= frac[ j ];

				// ---- TRACK J ( WP-J6 ) ----
				gridCoord2[ j ] = min( gridCoord2[ j ] + 1, lightGridBounds[ j ] - 1 );
				// ---- END TRACK J ----
			}
			else
			{
				factor *= ( 1.0 - frac[ j ] );
			}
		}

		// build P
		//float3 P = lightGridOrigin + ( gridCoord2[0] * gridStep[0] + gridCoord2[1] * gridStep[1] + gridCoord2[2] * gridStep[2] );

		float2 atlasOffset;

		atlasOffset.x = ( gridCoord2[0] * gridStep[0] + gridCoord2[2] * gridStep[1] ) * invXZ;
		atlasOffset.y = ( gridCoord2[1] * invY );

		// offset by one pixel border bleed size for linear filtering
#if 1
		// ---- TRACK J ( WP-J6 ) ----
		// pc.rpScreenCorrectionFactor.x = interior texels of each tile ( 12 )
		// pc.rpScreenCorrectionFactor.y = tile size including borders ( 16 )
		// pc.rpScreenCorrectionFactor.z = both borders together ( 4 )
		// pc.rpScreenCorrectionFactor.w = interior over size ( 0.75 )
		// all from R_LightGridTileParms; octahedral -1 .. +1 lands on texel positions 2 .. 14 of each
		// tile, which is the bake's interior ( RenderWorld_envprobes.cpp NormalizedOctCoord )
		// ---- END TRACK J ----
		float2 octCoordNormalizedToTextureDimensions = ( normalizedOctCoordZeroOne + atlasOffset ) * pc.rpScreenCorrectionFactor.w;

		float2 probeTopLeftPosition;
		probeTopLeftPosition.x = ( gridCoord2[0] * gridStep[0] + gridCoord2[2] * gridStep[1] ) * pc.rpScreenCorrectionFactor.z + pc.rpScreenCorrectionFactor.z * 0.5;
		probeTopLeftPosition.y = ( gridCoord2[1] ) * pc.rpScreenCorrectionFactor.z + pc.rpScreenCorrectionFactor.z * 0.5;

		float2 normalizedProbeTopLeftPosition = probeTopLeftPosition * pc.rpCascadeDistances.zw;

		float2 atlasCoord = normalizedProbeTopLeftPosition + octCoordNormalizedToTextureDimensions;
#else
		float2 atlasCoord = normalizedOctCoordZeroOne + atlasOffset;
#endif

		float3 color = t_IrradianceCubeMap.SampleLevel( s_LinearClamp, atlasCoord, 0 ).rgb;	// MS ( S-b1 C1 ): one mip, no derivative

		if( ( color.r + color.g + color.b ) < 0.0001 )
		{
			// ignore samples in walls
			continue;
		}

		irradiance += color * factor;
		totalFactor += factor;
	}

	if( totalFactor > 0.0 && totalFactor < 0.9999 )
	{
		totalFactor = 1.0 / totalFactor;

		irradiance *= totalFactor;
	}

// lightgrid atlas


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

	// ---- TRACK J ( WP-J8 ) + WP-R2 ( Wave 1B ): the diffuse AO. ambientFlags is hoisted above the lightgrid lookup.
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
	// ---- END WP-RETRO ----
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
	// Gate specular IBL by local lightgrid irradiance independent of ambient slider,
	float irradianceLum = dot( irradiance, float3( 0.2126, 0.7152, 0.0722 ) );
	// Tunable: irradiance level below which specular IBL begins to fade.
	const float specGateThreshold = 0.005;
	float specGate = smoothstep( 0.0, specGateThreshold, irradianceLum );
	// Gate dielectric IBL specular to kill bleed in dim areas,
	float specVisibility = lerp( specGate, 1.0, metallic );
	[branch]
	if( ( ambientFlags & 5u ) == 1u )	// TRACK J ( WP-J35 ): D2 as built, while J35 is off
	{
		float3 probeSh[9];
		[unroll]
		for( int shIdx = 0; shIdx < 9; shIdx++ )
		{
			probeSh[shIdx] = pc.rpSHIrradiance[shIdx].rgb;
		}
		float3 probeIrradiance = max( shEvaluateDiffuseL2RGB( probeSh, globalNormal ) / 3.14159265, 0.0 );
		float probeIrrLum = dot( probeIrradiance, float3( 0.2126, 0.7152, 0.0722 ) );
		// ---- TRACK J ( WP-J8 ) ----
		// where every grid tap was skipped the irradiance is 0: that is missing data, not a dark room, so the
		// reflection is left as the gate above has it
		if( probeIrrLum > 0.0 && irradianceLum > 0.0 )
		// ---- END TRACK J ----
		{
			float probeNormRatio = saturate( irradianceLum / max( probeIrrLum, 1e-4 ) );
			specVisibility = min( specVisibility, probeNormRatio );
		}
	}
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
	// Marmoset Horizon Fade trick ( Ng hoisted above the lightgrid lookup )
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
	// ---- WP-R1 ( Wave 1B ): the probe early-cull controls ( rpWobbleSkyZ.w and ambientFlags ) ----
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
	// ---- Stage A: price the probe with zero cubemap taps ----
	float3 j35E = float3( 0.0, 0.0, 0.0 );
	float j35EBlendRaw = 0.0;
	float j35RawRatio = -1.0;
	float j35Upper = 1.0;
	[branch]
	if( ( ambientFlags & 4u ) != 0u )
	{
		J35_EvalProbeLuminances( globalNormal, blend, j35E, j35EBlendRaw );
		if( probeCullOn )
		{
			j35Upper = J35_ProbeReflectionGuardUpperBound( irradianceLum, j35E, j35EBlendRaw, blend, ( ambientFlags & 1u ) != 0u );
		}
	}
#if MS_LIVE
	const float probeCullSpecAO = retroBlend ? max( specAO, retroSpecAO ) : specAO;
#else
	const float probeCullSpecAO = specAO;
#endif
	float3 maxProbeW_A = specularScatterMat * pc.rpSpecularModifier.xyz * probeHorizShare * fragment.color.rgb * ( specVisibility * j35Upper * probeCullSpecAO );
#if MS_LIVE
	maxProbeW_A += pc.rpSpecularModifier.xyz * fragment.color.rgb * ( coatMask * coatFresnel * coatSpecAO * coatHoriz * probeShare * specVisibility * j35Upper );
#endif
	const bool passStageA = !probeCullOn || ( max( maxProbeW_A.r, max( maxProbeW_A.g, maxProbeW_A.b ) ) > probeCullThresh );
	// ---- Stage B: the probes' visibility, the exact guard, then the march and the three taps ----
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
	[branch]
	if( passStageA && ( ambientFlags & 4u ) != 0u )
	{
		specVisibility *= J35_ProbeReflectionGuardFromE( irradianceLum, j35E, j35EBlendRaw, blend, pc.rpLocalLightOrigin.xyz, ( ambientFlags & 1u ) != 0u, j35RawRatio );
	}
	float3 maxProbeW_B = specularScatterMat * pc.rpSpecularModifier.xyz * probeHorizShare * fragment.color.rgb * ( specVisibility * probeCullSpecAO );
#if MS_LIVE
	maxProbeW_B += pc.rpSpecularModifier.xyz * fragment.color.rgb * ( coatMask * coatFresnel * coatSpecAO * coatHoriz * probeShare * specVisibility );
#endif
	const bool passStageB = passStageA && ( !probeCullOn || ( max( maxProbeW_B.r, max( maxProbeW_B.g, maxProbeW_B.b ) ) > probeCullThresh ) );
	float3 radiance = float3( 0.0, 0.0, 0.0 );
#if MS_LIVE
	float3 coatRadiance = float3( 0.0, 0.0, 0.0 );
	float coatOcclusion = 1.0;
#endif
	[branch]
	if( passStageB && ssrProbeShare )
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
	if( passStageB && retroBlend )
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

	// TRACK J ( WP-J35 ): the guard rides in specVisibility, so the guarded probe term is radiance * specVisibility * reflOcclusion
	// ( probe x occlusion for track K's WP-K5 ), weighted here by specularScatter * specAO * rpSpecularModifier; specularLight
	// is today's whole probe reflection, and the fade horiz multiplies it below
	float3 specularLight = radiance * specularScatterMat * specAO * specVisibility * reflOcclusion * pc.rpSpecularModifier.xyz;
#if MS_LIVE
	const float3 coatWeight = ( coatMask * coatFresnel * coatHoriz ) * pc.rpSpecularModifier.xyz;
	const float3 coatProbeOccluded = coatRadiance * ( specVisibility * coatOcclusion * coatSpecAO );
#endif

	//float3 lightColor = sRGBToLinearRGB( pc.rpAmbientColor.rgb );
    float3 lightColor = (pc.rpAmbientColor.rgb);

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
	// ---- TRACK J ( WP-J35 ): r_probeReflectionDim 2, the debug view ( as forward.ps.hlsl ) ----
	[branch]
	if( ( ambientFlags & 8u ) != 0u )
	{
		result.color.rgb = ( j35RawRatio >= 0.0 ) ? float3( j35RawRatio, j35RawRatio, j35RawRatio ) : float3( 0.0, 0.0, 1.0 );
	}
	// ---- END TRACK J ----
}
