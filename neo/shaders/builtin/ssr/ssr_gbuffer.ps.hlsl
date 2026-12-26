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

===========================================================================
*/

// ssr_gbuffer.ps.hlsl - TRACK K ( WP-K4 ): the G-buffer's ROUGHNESS program, drawn instead of gbuffer.ps.hlsl for the
// surfaces of a material with the keyword "ssr" in a view that traces reflections ( plans/renderer-upgrade/
// reflections-lut-2026-11-25/00-PROPOSAL.md 5.3; jkl-2026-12-02/lanes/k/K4/NOTES.md point 4 ).
//   rgb  the world normal exactly as gbuffer.ps.hlsl writes it ( the normal map through the image's own sampler ), so every
//        reader of _currentNormals' colour ( SSAO, the blood stage ) sees what the plain program writes;
//   a    the roughness the forward program ( and the two ambient programs ) use for the probe term of the same pixel: the
//        specular map's red ( RMAO / RMAOD ), widened in the _def and _ext sets as those
//        programs widen it, from the same samples through the same sampler ( s_Material ) at the same coordinates ( the
//        forward vertex stage's, ssr_gbuffer.vs.hlsl ). Every other material keeps the plain program's 1.
// USE_SHADING_EXT picks the set as global_inc.hlsl defines it: 0 plain, 1 _ext ( the switches live ), 2 _def.
// SSR_CENSUS 1 ( ssrCensus ): the same output, and per material the pixels, those under the cutoff and those whose probe
// weight exceeds the bound in a channel, added into a buffer.

#include "global_inc.hlsl"
#include "renderParmSet9.inc.hlsl"
#include "BRDF.inc.hlsl"
#if MS_LIVE
#include "material_slots.inc.hlsl"
#include "wound_cutout.inc.hlsl"
#if SSR_CENSUS
#define WORLD_SPLAT_SRV_SET 4
#else
#define WORLD_SPLAT_SRV_SET 3
#endif
#define WORLD_SPLAT_OWN_SAMPLERS 1
#include "world_splat.inc.hlsl"
#endif
#if defined( USE_FLOWMAP ) && USE_FLOWMAP
#include "flowmap.inc.hlsl"
#endif

// *INDENT-OFF*
Texture2D t_Normal				: register( t0 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_Specular			: register( t1 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_BaseColor			: register( t2 VK_DESCRIPTOR_SET( 1 ) );
#if defined( USE_FLOWMAP ) && USE_FLOWMAP
Texture2D t_FlowMap				: register( t30 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_FlowNoise			: register( t31 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_SludgeMap			: register( t32 VK_DESCRIPTOR_SET( 1 ) );
#endif
SamplerState s_Image			: register( s0 VK_DESCRIPTOR_SET( 2 ) );	// the normal map's own sampler, as gbuffer.ps.hlsl's s_Sampler
SamplerState s_Material			: register( s1 VK_DESCRIPTOR_SET( 2 ) );	// the forward's s_Material: anisotropic wrap ( point wrap in the pixelated look )
#if SSR_CENSUS
Texture2D t_BrdfLut				: register( t3 VK_DESCRIPTOR_SET( 3 ) );
SamplerState s_LinearClamp		: register( s2 VK_DESCRIPTOR_SET( 3 ) );
RWByteAddressBuffer u_Census	: register( u0 VK_DESCRIPTOR_SET( 3 ) );
#endif

// lean vertex stage output ( ssr_gbuffer.vs.hlsl )
struct PS_IN
{
	float4 position		: SV_Position;
	float4 texcoord0	: TEXCOORD0_centroid;
	float4 texcoord1	: TEXCOORD1_centroid;
	float4 texcoord2	: TEXCOORD2_centroid;
	centroid float4 texcoord4	: TEXCOORD4_centroid;
	centroid float4 texcoord5	: TEXCOORD5_centroid;
	centroid float4 texcoord6	: TEXCOORD6_centroid;
	float4 texcoord7	: TEXCOORD7_centroid;
	float4 color		: COLOR0;
	float3 woundPos0	: TEXCOORD10;
	float3 woundPos1	: TEXCOORD11;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

#if SSR_CENSUS
// the census's bounds ( the proposal 5.4 and 5.5 ): the owner's cutoff and the weight's bound
#define SSR_CENSUS_CUTOFF		0.6
#define SSR_CENSUS_BOUND		0.9
#endif

#if SSR_CENSUS
// the counters are added to only by fragments that pass the depth test ( EQUAL against the prepass ): without this a UAV write
// would turn the early test off and hidden fragments would count ( Neon's design read, F )
[earlydepthstencil]
#endif
void main( PS_IN fragment, out PS_OUT result )
{
	float2 bumpUV = fragment.texcoord0.xy;
	float2 specUV = fragment.texcoord2.xy;
	float2 baseUV = fragment.texcoord1.xy;

	// PSX affine texture mapping
	if( pv.rpPSXDistortions.z > 0.0 )
	{
		bumpUV /= fragment.texcoord0.z;
		specUV /= fragment.texcoord0.z;
		baseUV /= fragment.texcoord0.z;
	}

	// ---- WP-R0 ( Wave 1A ): keep exact legacy path when r_gbufferNormalFix == 0 ( w >= 0.0 );
	// when < 0.0 perform a single t_Normal fetch via s_Material, guard sqrt, apply MS_LIVE bump contrast &
	// aniso bent-normal parity, weight complementary vertex blends and output alpha * w ----
	const bool gbufFix = ( pv.rpPSXDistortions.w < 0.0 );
	const float2 bumpUVdx = ddx( bumpUV );
	const float2 bumpUVdy = ddy( bumpUV );
	const float2 baseUVdx = ddx( baseUV );
	const float2 baseUVdy = ddy( baseUV );
#if MS_LIVE
	const float3 splatRelPosDx = ddx( fragment.texcoord7.xyz );
	const float3 splatRelPosDy = ddy( fragment.texcoord7.xyz );
#endif
	float4 bumpMap = t_Normal.Sample( s_Material, bumpUV );
	float4 specMapSRGB = t_Specular.Sample( s_Material, specUV );

	float3 fwdLocalNormal;
	fwdLocalNormal.xy = bumpMap.wy - 0.5;
	const float fn2 = dot( fwdLocalNormal.xy, fwdLocalNormal.xy );
	fwdLocalNormal.z = sqrt( gbufFix ? max( 0.25 - fn2, 0.0 ) : abs( fn2 - 0.25 ) );
	fwdLocalNormal = normalize( fwdLocalNormal );

#if defined( USE_FLOWMAP ) && USE_FLOWMAP
	const float3 flowViewW = normalize( pv.rpGlobalEyePos.xyz - fragment.texcoord7.xyz );
	const float3 flowT = float3( fragment.texcoord4.x, fragment.texcoord5.x, fragment.texcoord6.x );
	const float3 flowB = float3( fragment.texcoord4.y, fragment.texcoord5.y, fragment.texcoord6.y );
	const float3 flowN = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
	const float3 rawFlowViewTS = float3( dot( flowT, flowViewW ), dot( flowB, flowViewW ), dot( flowN, flowViewW ) );
	const float fvLen2 = dot( rawFlowViewTS, rawFlowViewTS );
	const float3 flowViewTS = ( fvLen2 > 1e-12 ) ? ( rawFlowViewTS * rsqrt( fvLen2 ) ) : float3( 0.0, 0.0, 1.0 );
	const uint flowFlags = uint( pc.rpLayerBBumpMatrixS.y + 0.5 );
	const FlowAdvectResult flowRes = FlowEvaluateSurface(
		t_FlowMap, t_FlowNoise, t_SludgeMap, t_Normal, s_Material,
		baseUV, bumpUV, flowViewTS, pc.rpLayerBBumpMatrixS.x,
		pc.rpLayerBDiffuseModifier, pc.rpLayerBSpecularModifier,
		( flowFlags & 1u ) != 0u, ( flowFlags & 64u ) != 0u, ( flowFlags & 32u ) != 0u );
	fwdLocalNormal = flowRes.normalTS;
	bumpMap = flowRes.advectedBump;
#endif

#if MS_LIVE
	const uint shadingSwitches = uint( round( pc.rpShading.z ) );
	const bool t1On = ( shadingSwitches & 8u ) != 0u;
	const bool nvOn = ( shadingSwitches & 16u ) != 0u;
	const bool specAAOn = t1On || nvOn;
	// Hoist SpecularAAKernel (uses ddx/ddy) BEFORE clip(woundClip) so OpKill cannot corrupt helper lanes.
	float xSpecAdd = 0.0;
	[branch]
	if( t1On )
	{
		xSpecAdd = SpecularAAKernel( fwdLocalNormal, pv.rpShadingTune.w );
	}
	if( nvOn )
	{
		xSpecAdd = min( xSpecAdd + NormalVarianceKernel( bumpMap.x ), 0.18 );
	}

	// Clip wounds even when SSR_CENSUS == 1 so census frames never write unwounded depth/normal over holes.
	float woundBloodMask = 0.0;
	float woundBloodRoughness = 0.06;
	const float woundClip = WoundEvalFragment( fragment.woundPos0, fragment.woundPos1, asuint( pc.rpJointOffset.y ), s_Material, woundBloodMask, woundBloodRoughness );
	clip( woundClip );
#elif MS_DEF
	// the _def rows: J12 on ( 2026-12-01 ) and T1 on ( the owner's defaults of 2026-12-05; its strength in the _ext arm's lane )
	float xSpecAdd = SpecularAAKernel( fwdLocalNormal, pv.rpShadingTune.w );
	xSpecAdd = min( xSpecAdd + NormalVarianceKernel( bumpMap.x ), 0.18 );
#endif

#if MS_LIVE
	const uint specGMode = MatSlotSpecGMode( shadingSwitches );
	const uint diffSlotMode = MatSlotDiffuseMode( shadingSwitches );
#if SSR_CENSUS
	const float4 YCoCG = t_BaseColor.SampleGrad( s_Material, baseUV, baseUVdx, baseUVdy );
	const bool baseColorIsLinearBC7 = ( ( shadingSwitches & MAT_SLOT_SW_DIFFUSE_BC7 ) != 0u );
	float3 slotBaseColor = baseColorIsLinearBC7 ? YCoCG.rgb : sRGBToLinearRGB( ConvertYCoCgToRGB( YCoCG ) );
	const float baseAlpha = YCoCG.a;
#else
	float3 slotBaseColor = float3( 1.0, 1.0, 1.0 );
	float baseAlpha = 0.0;
	[branch]
	if( diffSlotMode == MAT_SLOT_DIFFUSE_WEAR )
	{
		baseAlpha = t_BaseColor.SampleGrad( s_Material, baseUV, baseUVdx, baseUVdy ).a;
	}
#endif
	float wearRoughShift;
	float unusedRetroMask;
	MatSlotApplyDiffuse( shadingSwitches, pc.rpDiffuseSlotParms, baseAlpha, slotBaseColor, wearRoughShift, unusedRetroMask );
	float roughness = saturate( ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w ) + wearRoughShift );
#if SSR_CENSUS
	float slotMetallic = MatSlotResolveMetallic( shadingSwitches, pc.rpSpecGParms, specMapSRGB.g );
	MatSlotApplyPbrStatus( asuint( pc.rpJointOffset.z ), slotBaseColor, slotMetallic, roughness );
#if defined( USE_FLOWMAP ) && USE_FLOWMAP
	roughness = lerp( roughness, flowRes.sludgeRoughness, flowRes.floating );
#endif
	if( woundBloodMask > 0.001 )
	{
		WoundApplyWetBlood( woundBloodMask, woundBloodRoughness, slotBaseColor, slotMetallic, roughness );
	}
#else
	MatSlotApplyPbrStatusRoughness( asuint( pc.rpJointOffset.z ), roughness );
#if defined( USE_FLOWMAP ) && USE_FLOWMAP
	roughness = lerp( roughness, flowRes.sludgeRoughness, flowRes.floating );
#endif
	if( woundBloodMask > 0.001 )
	{
		roughness = lerp( roughness, woundBloodRoughness, woundBloodMask );
	}
#endif
	if( specAAOn )
	{
		roughness = ApplySpecularAA( roughness, xSpecAdd );
	}
	float gbufRoughness = roughness;
	[branch]
	if( specGMode == MAT_SLOT_SPECG_CLEARCOAT )
	{
		const float coatMask = saturate( specMapSRGB.g * pc.rpSpecGParms.x );
		if( coatMask > 0.01 )
		{
			const float coatRough = MatSlotCoatRoughness( pc.rpSpecGParms, specAAOn, xSpecAdd );
			gbufRoughness = min( roughness, lerp( roughness, coatRough, coatMask ) );
		}
	}
#elif MS_DEF
	const float roughness = ApplySpecularAA( ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w ), xSpecAdd );
	const float gbufRoughness = roughness;
#else
	const float roughness = ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w );
	const float gbufRoughness = roughness;
#endif

#if SSR_CENSUS
	// a census draws every lit material: only a tagged one in a view that traces ( or an opaque PPR surface ) writes its roughness ( rpLocalLightOrigin.z / .w ),
	// every other keeps the plain program's 1, so a census frame's alpha is the frame's as without it
	float alphaOut = ( pv.rpLocalLightOrigin.z > 0.5 || pv.rpLocalLightOrigin.w > 0.5 ) ? gbufRoughness : 1.0;
#elif MS_LIVE
	// WP-RR10: rpLocalLightOrigin.z < -1.5 = depth-hacked non-SSR (1.0); < -0.5 = non-SSR matte promoted for wound/flowmap (matte 1.0 except wet-blood rim); >= -0.5 = real SSR/PPR
	float alphaOut = ( pv.rpLocalLightOrigin.z < -1.5 ) ? 1.0
		: ( ( pv.rpLocalLightOrigin.z < -0.5 ) ? lerp( 1.0, woundBloodRoughness, woundBloodMask ) : gbufRoughness );
#else
	float alphaOut = gbufRoughness;
#endif

	float3 globalNormal;
	float3 unbentGlobalNormal = float3( 0.0, 0.0, 1.0 );
	float3 fixGlobalPosition = float3( 0.0, 0.0, 0.0 );
	float3 fixGlobalView = float3( 0.0, 0.0, 1.0 );
	[branch]
	if( !gbufFix )
	{
#if defined( USE_FLOWMAP ) && USE_FLOWMAP
		float3 localNormal = fwdLocalNormal;
#else
		float4 bump = t_Normal.SampleGrad( s_Image, bumpUV, bumpUVdx, bumpUVdy ) * 2.0f - 1.0f;

		float3 localNormal;
		localNormal = float3( bump.wy, 0.0f );
		localNormal.z = sqrt( 1.0f - dot3( localNormal, localNormal ) );
#endif

		globalNormal.x = dot3( localNormal, fragment.texcoord4.xyz );
		globalNormal.y = dot3( localNormal, fragment.texcoord5.xyz );
		globalNormal.z = dot3( localNormal, fragment.texcoord6.xyz );

#if MS_LIVE
		// WP-RR11: sparse world-splat meniscus normal & roughness override (0 cost when rpShading.z bit 15 is 0)
		[branch]
		if( ( shadingSwitches & 32768u ) != 0u )
		{
			const float gn2 = dot( globalNormal, globalNormal );
			const float3 unitN = ( gn2 > 1e-12 ) ? ( globalNormal * rsqrt( gn2 ) ) : float3( 0.0, 0.0, 1.0 );
			const float3 rawSplatNg = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
			const float splatNg2 = dot( rawSplatNg, rawSplatNg );
			const float3 splatNg = ( splatNg2 > 1e-12 ) ? ( rawSplatNg * rsqrt( splatNg2 ) ) : unitN;
			WorldSplatSample ws;
			if( WorldSplatEvaluateWithGrad( fragment.texcoord7.xyz, splatRelPosDx, splatRelPosDy, splatNg, unitN, float3( 0.0, 0.0, 1.0 ), false, s_SplatClamp, s_SplatWrap, ws ) )
			{
				globalNormal = ws.normalWS;
				unbentGlobalNormal = ws.normalWS;
				gbufRoughness = lerp( gbufRoughness, ws.roughness, ws.thickness );
				roughness = lerp( roughness, ws.roughness, ws.thickness );
#if SSR_CENSUS
				slotBaseColor = lerp( slotBaseColor, ws.albedo, ws.thickness );
				slotMetallic = lerp( slotMetallic, 0.0, ws.thickness );
				alphaOut = ( pv.rpLocalLightOrigin.z > 0.5 || pv.rpLocalLightOrigin.w > 0.5 ) ? gbufRoughness : lerp( 1.0, ws.roughness, ws.thickness );
#else
				alphaOut = ( pv.rpLocalLightOrigin.z < -1.5 ) ? 1.0
					: ( ( pv.rpLocalLightOrigin.z < -0.5 ) ? lerp( alphaOut, ws.roughness, ws.thickness ) : gbufRoughness );
#endif
			}
		}
#endif

		result.color.rgb = ( globalNormal.xyz * 0.5 + 0.5 ) * fragment.color.rgb;
		const float pprBias = ( pv.rpLocalLightOrigin.w > 0.5 ) ? 2.0 : 0.0;
		result.color.a = alphaOut + pprBias;
	}
	else
	{
		fixGlobalPosition = fragment.texcoord7.xyz;
		const float3 viewVec = pv.rpGlobalEyePos.xyz - fixGlobalPosition;
		const float vv2 = dot( viewVec, viewVec );
		fixGlobalView = ( vv2 > 1e-12 ) ? ( viewVec * rsqrt( vv2 ) ) : float3( 0.0, 0.0, 1.0 );

		float3 localNormal = fwdLocalNormal;
#if !MS_DEF
		{
			float3 nPre;
			nPre.x = dot3( localNormal, fragment.texcoord4.xyz );
			nPre.y = dot3( localNormal, fragment.texcoord5.xyz );
			nPre.z = dot3( localNormal, fragment.texcoord6.xyz );
			const float nPre2 = dot( nPre, nPre );
			nPre = ( nPre2 > 1e-12 ) ? ( nPre * rsqrt( nPre2 ) ) : float3( 0.0, 0.0, 1.0 );
			const float grazing = 1.0 - saturate( dot3( nPre, fixGlobalView ) );
			const bool gridSurf = pv.rpLocalLightOrigin.x > 0.5;
#if MS_LIVE
			const float cMin = 1.0 + ( ( gridSurf ? 0.8 : 1.0 ) - 1.0 ) * pc.rpShading.w;
			const float cMax = 1.0 + ( ( gridSurf ? 1.2 : 1.4 ) - 1.0 ) * pc.rpShading.w;
#else
			const float cMin = gridSurf ? 0.8 : 1.0;
			const float cMax = gridSurf ? 1.2 : 1.4;
#endif
			localNormal.xy *= lerp( cMin, cMax, grazing );
			localNormal = normalize( localNormal );
		}
#endif
		globalNormal.x = dot3( localNormal, fragment.texcoord4.xyz );
		globalNormal.y = dot3( localNormal, fragment.texcoord5.xyz );
		globalNormal.z = dot3( localNormal, fragment.texcoord6.xyz );
		const float gn2 = dot( globalNormal, globalNormal );
		globalNormal = ( gn2 > 1e-12 ) ? ( globalNormal * rsqrt( gn2 ) ) : float3( 0.0, 0.0, 1.0 );
		unbentGlobalNormal = globalNormal;

#if MS_LIVE
		const float anisoAmt = ( ( shadingSwitches & 4u ) != 0u ) ? pc.rpSpecularModifier.w : 0.0;
		[branch]
		if( anisoAmt != 0.0 )
		{
			float3 anisoT, anisoB;
			AnisoFrameWS( globalNormal,
				float3( fragment.texcoord4.x, fragment.texcoord5.x, fragment.texcoord6.x ),
				float3( fragment.texcoord4.y, fragment.texcoord5.y, fragment.texcoord6.y ),
				anisoT, anisoB );
			globalNormal = AnisoBentNormal( globalNormal, anisoT, anisoB, fixGlobalView, roughness, anisoAmt );
		}

		// WP-RR11: sparse world-splat meniscus normal & roughness override (0 cost when rpShading.z bit 15 is 0)
		[branch]
		if( ( shadingSwitches & 32768u ) != 0u )
		{
			const float3 rawSplatNg = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
			const float splatNg2 = dot( rawSplatNg, rawSplatNg );
			const float3 splatNg = ( splatNg2 > 1e-12 ) ? ( rawSplatNg * rsqrt( splatNg2 ) ) : globalNormal;
			WorldSplatSample ws;
			if( WorldSplatEvaluateWithGrad( fixGlobalPosition, splatRelPosDx, splatRelPosDy, splatNg, globalNormal, fixGlobalView, false, s_SplatClamp, s_SplatWrap, ws ) )
			{
				globalNormal = ws.normalWS;
				unbentGlobalNormal = ws.normalWS;
				gbufRoughness = lerp( gbufRoughness, ws.roughness, ws.thickness );
				roughness = lerp( roughness, ws.roughness, ws.thickness );
#if SSR_CENSUS
				slotBaseColor = lerp( slotBaseColor, ws.albedo, ws.thickness );
				slotMetallic = lerp( slotMetallic, 0.0, ws.thickness );
				alphaOut = ( pv.rpLocalLightOrigin.z > 0.5 || pv.rpLocalLightOrigin.w > 0.5 ) ? gbufRoughness : lerp( 1.0, ws.roughness, ws.thickness );
#else
				alphaOut = ( pv.rpLocalLightOrigin.z < -1.5 ) ? 1.0
					: ( ( pv.rpLocalLightOrigin.z < -0.5 ) ? lerp( alphaOut, ws.roughness, ws.thickness ) : gbufRoughness );
#endif
			}
		}
#endif

		const float w = ( pv.rpPSXDistortions.w < -1.5 ) ? saturate( dot( fragment.color.rgb, float3( 0.2126, 0.7152, 0.0722 ) ) ) : 1.0;
		const float pprBias = ( pv.rpLocalLightOrigin.w > 0.5 ) ? 2.0 : 0.0;
		result.color.rgb = ( globalNormal * 0.5 + 0.5 ) * w;
		result.color.a = ( alphaOut + pprBias ) * w;
	}
	// ---- END WP-R0 ----

#if SSR_CENSUS
	// The probe weight W of forward.ps.hlsl's specular term, the factors besides radiance, specAO, specVisibility and
	// reflOcclusion: specularScatter * rpSpecularModifier * the horizon fade * the vertex colour. Its normal and view are
	// the forward's ( the view-dependent contrast is the light grid's 0.8 .. 1.2 or the probes' 1.0 .. 1.4, picked by
	// rpLocalLightOrigin.x, which the census sets per draw as the forward picks USE_LIGHTGRID; the _ext set's scale as the
	// forward's ). The material slot is rpLocalLightOrigin.y ( the census writes slots of four words: pixels, under the cutoff,
	// over the bound, and a spare )
	float3 globalPosition = fixGlobalPosition;
	float3 globalView = fixGlobalView;
	float3 cNormal = unbentGlobalNormal;
	[branch]
	if( !gbufFix )
	{
		float3 cLocal = fwdLocalNormal;
		globalPosition = fragment.texcoord7.xyz;
		globalView = normalize( pv.rpGlobalEyePos.xyz - globalPosition );
#if MS_DEF
		// the _def rows ( the owner's defaults of 2026-12-05 ): no bump contrast; the block's last normalize kept, as forward.ps.hlsl's
		cLocal = normalize( cLocal );
#else
		{
			float3 nPre;
			nPre.x = dot3( cLocal, fragment.texcoord4.xyz );
			nPre.y = dot3( cLocal, fragment.texcoord5.xyz );
			nPre.z = dot3( cLocal, fragment.texcoord6.xyz );
			nPre = normalize( nPre );
			const float grazing = 1.0 - saturate( dot3( nPre, globalView ) );
			const bool gridSurf = pv.rpLocalLightOrigin.x > 0.5;
#if MS_LIVE
			// the _ext set's bump contrast scale, as forward.ps.hlsl's
			const float cMin = 1.0 + ( ( gridSurf ? 0.8 : 1.0 ) - 1.0 ) * pc.rpShading.w;
			const float cMax = 1.0 + ( ( gridSurf ? 1.2 : 1.4 ) - 1.0 ) * pc.rpShading.w;
#else
			const float cMin = gridSurf ? 0.8 : 1.0;
			const float cMax = gridSurf ? 1.2 : 1.4;
#endif
			cLocal.xy *= lerp( cMin, cMax, grazing );
			cLocal = normalize( cLocal );
		}
#endif
		cNormal.x = dot3( cLocal, fragment.texcoord4.xyz );
		cNormal.y = dot3( cLocal, fragment.texcoord5.xyz );
		cNormal.z = dot3( cLocal, fragment.texcoord6.xyz );
		cNormal = normalize( cNormal );
	}

	float3 reflectionVector = cNormal * dot3( globalView, cNormal );
	reflectionVector = normalize( ( reflectionVector * 2.0f ) - globalView );
	const float vDotN = saturate( dot3( globalView, cNormal ) );

#if MS_LIVE
	const float metallic = slotMetallic;
	const float3 baseColor = slotBaseColor;
#else
	const float metallic = specMapSRGB.g;
	// rpShading.z bit 9 ( 512 ): the base color is BC7_SRGB, hardware-linearized on sample ( no YCoCg decode, no sRGB conversion )
	const bool baseColorIsLinearBC7 = ( uint( round( pc.rpShading.z ) ) & 512u ) != 0u;
	const float4 YCoCG = t_BaseColor.Sample( s_Material, baseUV );
	const float3 baseColor = baseColorIsLinearBC7 ? YCoCG.rgb : sRGBToLinearRGB( ConvertYCoCgToRGB( YCoCG ) );
#endif
	const float3 specularColor = lerp( _float3( 0.04 ), baseColor, metallic );
	const float2 envBRDF = t_BrdfLut.SampleLevel( s_LinearClamp, float2( max( vDotN, 0.0 ), roughness ), 0 ).rg;
	const float3 singleScatterSpec = specularColor * envBRDF.x + envBRDF.y;
	const float singleScatterEnergy = envBRDF.x + envBRDF.y;
	const float multiScatterEnergy = max( 1.0 - singleScatterEnergy, 0.0 );
	const float3 averageFresnel = specularColor + ( 1.0 - specularColor ) * ( 1.0 / 21.0 );
	const float3 multiScatterSpec = singleScatterSpec * averageFresnel / max( 1.0 - multiScatterEnergy * averageFresnel, 1e-4 );
	float3 specularScatter = singleScatterSpec + multiScatterSpec * multiScatterEnergy;
#if MS_LIVE
	float coatMaskCensus = 0.0;
	if( specGMode == MAT_SLOT_SPECG_CLEARCOAT )
	{
		coatMaskCensus = saturate( specMapSRGB.g * pc.rpSpecGParms.x );
		if( coatMaskCensus > 0.001 )
		{
			specularScatter *= MatSlotCoatIBLAtten( coatMaskCensus, vDotN );
		}
	}
#endif

	const float3 rawNg = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
	const float lenNg = length( rawNg );
	const float3 Ng = ( lenNg > 1e-6 ) ? ( rawNg / lenNg ) : cNormal;
	float horiz = saturate( 1.0 + 1.3 * min( dot3( reflectionVector, cNormal ), dot3( reflectionVector, Ng ) ) );
	horiz *= horiz;

	float3 W = specularScatter * pc.rpSpecularModifier.xyz * horiz * fragment.color.rgb;
#if MS_LIVE
	if( coatMaskCensus > 0.001 )
	{
		const float3 coatW = ( coatMaskCensus * MatSlotCoatFresnel( vDotN ) * horiz ) * pc.rpSpecularModifier.xyz * fragment.color.rgb;
		W = max( W, coatW );
	}
#endif
	const uint slot = uint( pv.rpLocalLightOrigin.y + 0.5 ) * 16u;
	u_Census.InterlockedAdd( slot + 0u, 1u );
	if( gbufRoughness < SSR_CENSUS_CUTOFF )
	{
		u_Census.InterlockedAdd( slot + 4u, 1u );
	}
	if( max( W.r, max( W.g, W.b ) ) > SSR_CENSUS_BOUND )
	{
		u_Census.InterlockedAdd( slot + 8u, 1u );
	}
#endif
}
