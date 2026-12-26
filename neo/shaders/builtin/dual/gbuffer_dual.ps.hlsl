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

// WP-DL0/1 ( Wave 3D ): G-buffer pixel stage for dual-layer Form (c) & func_decal brush blending.
// Outputs blended world normal into _currentNormals.rgb (for GTAO & SSR) and blended roughness into .a
// when WRITE_ROUGHNESS == 1 (1.0 otherwise).
#include "global_inc.hlsl"
#include "renderParmSet9.inc.hlsl"
#include "BRDF.inc.hlsl"
#include "dual_layer.inc.hlsl"
#if MS_LIVE
#include "material_slots.inc.hlsl"
#define WORLD_SPLAT_SRV_SET 3
#define WORLD_SPLAT_OWN_SAMPLERS 1
#include "world_splat.inc.hlsl"
#endif

// *INDENT-OFF*
Texture2D t_Normal				: register( t0 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_Specular			: register( t1 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_BaseColor			: register( t2 VK_DESCRIPTOR_SET( 1 ) );
SamplerState s_Image			: register( s0 VK_DESCRIPTOR_SET( 2 ) );
SamplerState s_Material			: register( s1 VK_DESCRIPTOR_SET( 2 ) );

struct PS_IN
{
	float4 position		: SV_Position;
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

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

void main( PS_IN fragment, out PS_OUT result )
{
	float2 bumpUV = fragment.texcoord0.xy;
	float2 specUV = fragment.texcoord2.xy;
	float2 bumpBUV = fragment.texcoord1.zw;
	float2 diffBUV = fragment.texcoord2.zw;

	if( pv.rpPSXDistortions.z > 0.0 )
	{
		bumpUV /= fragment.texcoord0.z;
		specUV /= fragment.texcoord0.z;
		bumpBUV /= fragment.texcoord0.z;
		diffBUV /= fragment.texcoord0.z;
	}

	const bool gbufFix = ( pv.rpPSXDistortions.w < 0.0 );
	float4 bumpMap = t_Normal.Sample( s_Material, bumpUV );
	float4 specMapSRGB = t_Specular.Sample( s_Material, specUV );
	float3 localNormalA = DualLayerDecodeNormal( bumpMap );

	const float dlSharpRaw = pc.rpLayerBDiffuseModifier.w;
	const bool dlIsDecal = ( dlSharpRaw < 0.0 );
	const float dlSharpness = abs( dlSharpRaw );
	const uint dlFlags = uint( pc.rpLayerBSpecularModifier.w + 0.5 );
	const bool dlHasRmaodB = ( dlFlags & 1u ) != 0u;
	const bool dlHasRmaodA = ( dlFlags & 16u ) != 0u;
	const bool dlDiffBIsYCoCg = ( dlFlags & 32u ) != 0u;
	const bool dlDiffBIsLinearBC7 = ( dlFlags & 64u ) != 0u;
	const float dlByteParam = float( ( dlFlags >> 8u ) & 255u ) / 255.0;
	const uint dlDecalMode = ( dlFlags >> 16u ) & 3u;

	float3 geomN = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
	const float gnLen2 = dot( geomN, geomN );
	geomN = ( gnLen2 > 1e-12 ) ? ( geomN * rsqrt( gnLen2 ) ) : float3( 0.0, 0.0, 1.0 );

	float2 decalUV = float2( 0.0, 0.0 );
	float dlProjMask = 1.0;
	if( dlIsDecal )
	{
		dlProjMask = DualLayerDecalProj( fragment.texcoord3.xyz, geomN, pc.rpLayerBBumpMatrixS, pc.rpLayerBBumpMatrixT, pc.rpLayerBDiffuseMatrixS, pc.rpLayerBDiffuseMatrixT, decalUV );
		bumpBUV = decalUV;
		diffBUV = decalUV;
	}

	const float4 bumpMapB = t_Bump2.Sample( s_Material, bumpBUV );
	const float4 specMapBSRGB = t_Specular2.Sample( s_Material, diffBUV );
	const float4 diffRawB = t_Diffuse2.Sample( s_Material, diffBUV );
	const float3 diffuseMapB = dlDiffBIsLinearBC7 ? diffRawB.rgb : ( dlDiffBIsYCoCg ? sRGBToLinearRGB( ConvertYCoCgToRGB( diffRawB ) ) : sRGBToLinearRGB( diffRawB.rgb ) );
	const float alphaB = ( dlDiffBIsYCoCg || dlDiffBIsLinearBC7 ) ? 1.0 : diffRawB.a;
	const float3 localNormalB = DualLayerDecodeNormal( bumpMapB );

	float wB = 0.0;
	if( dlIsDecal )
	{
		const float baseMask = dlProjMask * dlByteParam * alphaB;
		if( dlDecalMode == 1u )
		{
			wB = saturate( baseMask );
		}
		else
		{
			const float hA = dlHasRmaodA ? specMapSRGB.a : 0.5;
			const float hB = dlHasRmaodB ? specMapBSRGB.a : dot( diffuseMapB, float3( 0.299, 0.587, 0.114 ) );
			const bool useH = dlHasRmaodA || dlHasRmaodB || ( dlDecalMode == 2u );
			wB = DualLayerHeightWeight( hA, hB, baseMask, useH, dlSharpness, 0.0 );
		}
	}
	else
	{
		const float hA = dlHasRmaodA ? specMapSRGB.a : 0.5;
		const float hB = dlHasRmaodB ? specMapBSRGB.a : 0.5;
		wB = DualLayerHeightWeight( hA, hB, fragment.texcoord3.w, dlHasRmaodA || dlHasRmaodB, dlSharpness, dlByteParam * 2.0 - 1.0 );
	}

	float3 fwdLocalNormal;
	if( dlIsDecal && dlDecalMode == 1u )
	{
		fwdLocalNormal = DualLayerBlendNormalRNM( localNormalA, localNormalB, wB );
		bumpMap = float4( lerp( bumpMap.x, bumpMapB.x, wB ), bumpMap.y, bumpMap.z, bumpMap.w );
	}
	else
	{
		fwdLocalNormal = DualLayerBlendNormals( localNormalA, localNormalB, wB );
		bumpMap = lerp( bumpMap, bumpMapB, wB );
	}

#if WRITE_ROUGHNESS
#if MS_LIVE
	const uint shadingSwitches = uint( round( pc.rpShading.z ) );
	const bool t1On = ( shadingSwitches & 8u ) != 0u;
	const bool nvOn = ( shadingSwitches & 16u ) != 0u;
	const bool specAAOn = t1On || nvOn;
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
#elif MS_DEF
	float xSpecAdd = SpecularAAKernel( fwdLocalNormal, pv.rpShadingTune.w );
	xSpecAdd = min( xSpecAdd + NormalVarianceKernel( bumpMap.x ), 0.18 );
#endif

	float wearRoughShiftA = 0.0;
#if MS_LIVE
	if( dlIsDecal && MatSlotDiffuseMode( shadingSwitches ) == MAT_SLOT_DIFFUSE_WEAR )
	{
		float2 baseUV = fragment.texcoord1.xy;
		if( pv.rpPSXDistortions.z > 0.0 )
		{
			baseUV /= fragment.texcoord0.z;
		}
		const float diffuseAlphaA = t_BaseColor.Sample( s_Material, baseUV ).a;
		float3 unusedBase = float3( 0.0, 0.0, 0.0 );
		float unusedRetro = 1.0;
		MatSlotApplyDiffuse( shadingSwitches, pc.rpDiffuseSlotParms, diffuseAlphaA, unusedBase, wearRoughShiftA, unusedRetro );
	}
#endif
	const float roughnessA = saturate( ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w ) + wearRoughShiftA );

	float roughness = roughnessA;
	if( !( dlIsDecal && dlDecalMode == 1u ) )
	{
		const float roughnessB = ApplyGlobalRoughnessScale( specMapBSRGB.r, pc.rpJointOffset.w );
		roughness = lerp( roughnessA, roughnessB, wB );
	}

#if MS_LIVE
	MatSlotApplyPbrStatusRoughness( asuint( pc.rpJointOffset.z ), roughness );
	if( specAAOn )
	{
		roughness = ApplySpecularAA( roughness, xSpecAdd );
	}
	if( dlIsDecal && MatSlotSpecGMode( shadingSwitches ) == MAT_SLOT_SPECG_CLEARCOAT )
	{
		const float coatMask = saturate( specMapSRGB.g * ( ( dlDecalMode == 1u ) ? 1.0 : ( 1.0 - wB ) ) * pc.rpSpecGParms.x );
		if( coatMask > 0.01 )
		{
			const float coatRough = MatSlotCoatRoughness( pc.rpSpecGParms, specAAOn, xSpecAdd );
			roughness = min( roughness, lerp( roughness, coatRough, coatMask ) );
		}
	}
#elif MS_DEF
	roughness = ApplySpecularAA( roughness, xSpecAdd );
#endif
	float alphaOut = roughness;
#else
	float alphaOut = 1.0;
#endif // WRITE_ROUGHNESS

	float3 globalNormal;
	[branch]
	if( !gbufFix )
	{
		globalNormal.x = dot3( fwdLocalNormal, fragment.texcoord4.xyz );
		globalNormal.y = dot3( fwdLocalNormal, fragment.texcoord5.xyz );
		globalNormal.z = dot3( fwdLocalNormal, fragment.texcoord6.xyz );
		const float gn2 = dot( globalNormal, globalNormal );
		globalNormal = ( gn2 > 1e-12 ) ? ( globalNormal * rsqrt( gn2 ) ) : float3( 0.0, 0.0, 1.0 );

#if MS_LIVE
		[branch]
		if( ( uint( round( pc.rpShading.z ) ) & 32768u ) != 0u )
		{
			WorldSplatSample ws;
			if( WorldSplatEvaluate( fragment.texcoord7.xyz, geomN, globalNormal, float3( 0.0, 0.0, 1.0 ), false, s_SplatClamp, s_SplatWrap, ws ) )
			{
				globalNormal = ws.normalWS;
				alphaOut = lerp( alphaOut, ws.roughness, ws.thickness );
			}
		}
#endif

		result.color.rgb = ( globalNormal.xyz * 0.5 + 0.5 ) * fragment.color.rgb;
#if WRITE_ROUGHNESS
		const float pprBias = ( pv.rpLocalLightOrigin.w > 0.5 ) ? 2.0 : 0.0;
		result.color.a = alphaOut + pprBias;
#else
		result.color.a = alphaOut;
#endif
	}
	else
	{
		const float3 viewVec = pv.rpGlobalEyePos.xyz - fragment.texcoord7.xyz;
		const float vv2 = dot( viewVec, viewVec );
		const float3 fixGlobalView = ( vv2 > 1e-12 ) ? ( viewVec * rsqrt( vv2 ) ) : float3( 0.0, 0.0, 1.0 );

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

#if MS_LIVE && WRITE_ROUGHNESS
		const float anisoAmt = ( ( uint( round( pc.rpShading.z ) ) & 4u ) != 0u ) ? pc.rpSpecularModifier.w : 0.0;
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
#endif

#if MS_LIVE
		[branch]
		if( ( uint( round( pc.rpShading.z ) ) & 32768u ) != 0u )
		{
			WorldSplatSample ws;
			if( WorldSplatEvaluate( fragment.texcoord7.xyz, geomN, globalNormal, fixGlobalView, false, s_SplatClamp, s_SplatWrap, ws ) )
			{
				globalNormal = ws.normalWS;
				alphaOut = lerp( alphaOut, ws.roughness, ws.thickness );
			}
		}
#endif

		const float w = ( pv.rpPSXDistortions.w < -1.5 ) ? saturate( dot( fragment.color.rgb, float3( 0.2126, 0.7152, 0.0722 ) ) ) : 1.0;
		result.color.rgb = ( globalNormal * 0.5 + 0.5 ) * w;
#if WRITE_ROUGHNESS
		const float pprBias = ( pv.rpLocalLightOrigin.w > 0.5 ) ? 2.0 : 0.0;
		result.color.a = ( alphaOut + pprBias ) * w;
#else
		result.color.a = alphaOut * w;
#endif
	}
}
