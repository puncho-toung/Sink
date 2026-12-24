/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/

// WP-J15 & WP-J25 ( Wave 4C ): unified refractive / frosted glass, liquid H1 ripples,
// foreground depth guard, Beer-Lambert absorption, WP-J14 transmission energy split,
// and opt-in WP-J25 hero planar mirror composite.

#include "global_inc.hlsl"
#include "renderParmSet9.inc.hlsl"
#include "builtin/media/steerable_noise.inc.hlsl"
#include "flowmap.inc.hlsl"

// *INDENT-OFF*
Texture2D			t_CurrentRender	: register( t0 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_NormalMap		: register( t1 VK_DESCRIPTOR_SET( 1 ) );
Texture2D<float>	t_CszBuffer		: register( t2 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_FrostChain	: register( t3 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_MirrorRender	: register( t4 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_FlowMap		: register( t5 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_FlowNoise		: register( t6 VK_DESCRIPTOR_SET( 1 ) );
Texture2D			t_SludgeMap		: register( t7 VK_DESCRIPTOR_SET( 1 ) );

SamplerState		s_MaterialWrap	: register( s0 VK_DESCRIPTOR_SET( 2 ) );
SamplerState		s_LinearClamp	: register( s1 VK_DESCRIPTOR_SET( 2 ) );

#if USE_FROXEL_FOG
#define FROXEL_FOG_SET 3
#include "froxel_fog.inc.hlsl"
#endif

struct PS_IN
{
	float4 position				: SV_Position;
	centroid float4 texcoord0	: TEXCOORD0_centroid;	// xy = bump UV, zw = modelPosition.xy
	centroid float4 texcoord1	: TEXCOORD1_centroid;	// xyz = world-relative T, w = modelPosition.z
	centroid float4 texcoord2	: TEXCOORD2_centroid;	// xyz = world-relative B, w = linear view depth zSurf
	centroid float4 texcoord3	: TEXCOORD3_centroid;	// xyz = world-relative N
	centroid float4 texcoord4	: TEXCOORD4_centroid;	// xyz = world-relative position P_rel
	float4 color				: COLOR0;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

float RefractScrubFinite( float v )
{
	return ( ( asuint( v ) & 0x7FFFFFFFu ) <= 0x7F7FFFFFu ) ? max( v, 0.0 ) : 0.0;
}

float3 RefractScrub3( float3 v )
{
	return float3( RefractScrubFinite( v.r ), RefractScrubFinite( v.g ), RefractScrubFinite( v.b ) );
}

float RefractLinearizeDepth( float deviceZ, int2 px, float2 viewOrigin, float2 invVpSize, float2 obliqueTerms, float projZScale, float projZOffset )
{
	const float2 vUV = ( float2( px ) + 0.5 - viewOrigin ) * invVpSize;
	const float2 ndcXY = float2( vUV.x * 2.0 - 1.0, 1.0 - vUV.y * 2.0 );
	const float denom = deviceZ - dot( ndcXY, obliqueTerms ) + projZOffset;
	if( projZScale > 0.0 )
	{
		return ( denom > 1e-7 ) ? ( projZScale / denom ) : 1e5;
	}
	return ( denom < -1e-7 ) ? ( projZScale / denom ) : 1e5;
}

float RefractDepthSample( int2 px, float2 viewOrigin, float2 invVpSize, float2 obliqueTerms, float projZScale, float projZOffset )
{
	return RefractLinearizeDepth( t_CszBuffer.Load( int3( px, 0 ) ).r, px, viewOrigin, invVpSize, obliqueTerms, projZScale, projZOffset );
}

// A-P2-23: Evaluate blended room L2 diffuse SH irradiance (matches ambient_lighting_IBL.ps.hlsl normalization).
float3 RefractEvalDiffuseSH( float3 n )
{
	const float x = n.x, yv = n.y, z = n.z;
	const float c0 = 0.28209479;					// 1 / (2 * sqrt(PI))
	const float c1 = 0.48860251;					// sqrt(3 / (4 * PI))
	const float c2 = 1.09254843;					// sqrt(15 / (4 * PI))
	const float c3 = 0.31539157;					// sqrt(5 / (16 * PI))
	const float c4 = 0.54627422;					// sqrt(15 / (16 * PI))

	float3 r = pv.rpSHIrradiance[0].rgb * c0;
	r += ( pv.rpSHIrradiance[1].rgb * ( -c1 * yv ) + pv.rpSHIrradiance[2].rgb * ( c1 * z ) + pv.rpSHIrradiance[3].rgb * ( -c1 * x ) ) * ( 2.0 / 3.0 );
	r += ( pv.rpSHIrradiance[4].rgb * ( c2 * yv * x )
		 + pv.rpSHIrradiance[5].rgb * ( -c2 * yv * z )
		 + pv.rpSHIrradiance[6].rgb * ( c3 * ( 3.0 * z * z - 1.0 ) )
		 + pv.rpSHIrradiance[7].rgb * ( -c2 * x * z )
		 + pv.rpSHIrradiance[8].rgb * ( c4 * ( x * x - yv * yv ) ) ) * 0.25;
	return RefractScrub3( max( r, 0.0 ) );
}

void main( PS_IN fragment, out PS_OUT result )
{
	// Unpack Set 9 refract uniforms written by idRenderBackend::DrawRefractPass
	const float4 user0 = pc.rpDiffuseModifier;			// ior, dispScaled, thickness, normalScale
	const float4 user1 = pc.rpSpecularModifier;			// sigmaR, sigmaG, sigmaB, frostPhiScaled
	const float4 user2 = pc.rpLayerBDiffuseModifier;	// waveFocusDepth, waveLength, waveSpeed, waveTime
	const float4 user3 = pc.rpLayerBSpecularModifier;	// scrollU, scrollV, waveDirDeg, s_glass

	const float3 camRight = pc.rpLayerBBumpMatrixS.xyz;
	const float  projX    = pc.rpLayerBBumpMatrixS.w;
	const float3 camUp    = pc.rpLayerBBumpMatrixT.xyz;
	const float  projY    = pc.rpLayerBBumpMatrixT.w;
	const float3 camFwd   = pc.rpLayerBDiffuseMatrixS.xyz;
	const float  projZScale = pc.rpLayerBDiffuseMatrixS.w;
	const float2 viewOrigin   = pc.rpLayerBDiffuseMatrixT.xy;
	const float2 invSceneSize = pc.rpLayerBDiffuseMatrixT.zw;

	const uint   flagsMask   = uint( pc.rpSlotParms.x + 0.5 );
	const float  projZOffset = pc.rpSlotParms.y;
	const float2 frostMaxUV  = pc.rpSlotParms.zw;

	const bool   isLiquid           = ( flagsMask & 1u ) != 0u;
	const bool   hasFrostTex        = ( flagsMask & 2u ) != 0u;
	const bool   hasDstAlphaStage   = ( flagsMask & 4u ) != 0u;
	const bool   skipRefractFresnel = ( flagsMask & 8u ) != 0u;
	const uint   debugMode          = ( flagsMask >> 4u ) & 7u;
	const bool   hasFlowMap         = ( flagsMask & 128u ) != 0u;
	const bool   hasSludgeMap       = ( flagsMask & 256u ) != 0u;
	const bool   sludgeIsLinearBC7  = ( flagsMask & 512u ) != 0u;
	const bool   sludgeIsYCoCg      = ( flagsMask & 1024u ) != 0u;

	const float  timeSec      = pv.rpAmbientColor.x;
	const float2 sceneMinUV   = float2( pv.rpAmbientColor.y, pv.rpTexGen0T.x );
	const float2 frostUvScale = pv.rpTexGen0T.yz;
	const float2 sceneMaxUV   = pv.rpAmbientColor.zw;
	const float2 frostMinUV     = pv.rpTexGen0S.xy;
	const float2 frostMip0InvSz = pv.rpTexGen0S.zw;
	const float2 obliqueTerms   = pv.rpTexGen0Q.xy;

	const float zNear = max( abs( projZScale ), 0.1 );

	const float3 T_ws = normalize( fragment.texcoord1.xyz );
	const float3 B_ws = normalize( fragment.texcoord2.xyz );
	const float3 geoN_ws = normalize( fragment.texcoord3.xyz );
	const float3 V_ws = normalize( pv.rpGlobalEyePos.xyz - fragment.texcoord4.xyz );

	// 1. Tangent-space normal: WP-RR10 dual-phase FLOWMAP advection (+ sludge) or legacy normal + H1 ripples
	float3 n_ts;
	float3 flowSludgeRgb = float3( 0.0, 0.0, 0.0 );
	float flowSubmerged = 0.0;
	float flowFloating = 0.0;
	[branch]
	if( hasFlowMap )
	{
		const float3 flowViewTS = normalize( float3( dot( V_ws, T_ws ), dot( V_ws, B_ws ), dot( V_ws, geoN_ws ) ) );
		const FlowAdvectResult flowRes = FlowEvaluateSurface(
			t_FlowMap, t_FlowNoise, t_SludgeMap, t_NormalMap, s_MaterialWrap,
			fragment.texcoord0.xy, fragment.texcoord0.xy + user3.xy, flowViewTS, timeSec,
			pc.rpDiffuseSlotParms, pc.rpSpecGParms, hasSludgeMap, sludgeIsLinearBC7, sludgeIsYCoCg );
		n_ts = flowRes.normalTS;
		flowSludgeRgb = flowRes.sludgeColor.rgb;
		flowSubmerged = flowRes.submerged;
		flowFloating = flowRes.floating;
	}
	else
	{
		const float4 bumpSample = t_NormalMap.Sample( s_MaterialWrap, fragment.texcoord0.xy + user3.xy );
		float2 nXY = ( bumpSample.wy * 2.0 - 1.0 ) * user0.w;

		if( isLiquid || user2.x > 0.0 )
		{
			const float waveAng = user3.z * 0.0174532925;
			const float2 flowDir = float2( cos( waveAng ), sin( waveAng ) );
			const float2 perpDir = float2( -flowDir.y, flowDir.x );
			const float invLam = 1.0 / max( ( user2.y > 0.0 ) ? user2.y : 32.0, 2.0 );
			const float tAnim = ( user2.w != 0.0 ) ? user2.w : timeSec;
			const float spd = ( user2.z > 0.0 ) ? user2.z : 1.0;
			const float2 q = fragment.texcoord0.zw * invLam;
			const float3 n1 = SteerablePerlin2D( q + flowDir * ( tAnim * spd * 0.55 ), flowDir, 1.6, 0.0, 17u );
			const float3 n2 = SteerablePerlin2D( q * 1.45 - flowDir * ( tAnim * spd * 0.40 ) + perpDir * ( tAnim * spd * 0.25 ), flowDir, 1.4, 0.0, 53u );
			nXY += ( n1.yz + n2.yz * 0.65 ) * ( 0.18 * user0.w );
		}

		const float xyLen2 = dot( nXY, nXY );
		if( xyLen2 > 0.96 )
		{
			nXY *= rsqrt( xyLen2 ) * sqrt( 0.96 );
		}
		n_ts = normalize( float3( nXY, sqrt( max( 1.0 - dot( nXY, nXY ), 1e-4 ) ) ) );
	}

	const float3 N_ws = normalize( T_ws * n_ts.x + B_ws * n_ts.y + geoN_ws * n_ts.z );

	float3 v_vs = normalize( float3( dot( V_ws, camRight ), dot( V_ws, camUp ), -dot( V_ws, camFwd ) ) );
	float3 n_vs = normalize( float3( dot( N_ws, camRight ), dot( N_ws, camUp ), -dot( N_ws, camFwd ) ) );
	float3 geoN_vs = normalize( float3( dot( geoN_ws, camRight ), dot( geoN_ws, camUp ), -dot( geoN_ws, camFwd ) ) );

	const bool backSide = ( dot( geoN_vs, v_vs ) < 0.0 );
	if( dot( n_vs, v_vs ) < 0.0 )
	{
		n_vs = -n_vs;
	}
	if( dot( geoN_vs, v_vs ) < 0.0 )
	{
		geoN_vs = -geoN_vs;
	}

	// 2. Scene depth & slab / water gap
	const int2 px0 = int2( clamp( fragment.position.xy, viewOrigin, viewOrigin + pv.rpWindowCoord.zw - 1.0 ) );
	const float zBehind0 = RefractDepthSample( px0, viewOrigin, pv.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset );
	const float zSurf = max( fragment.texcoord2.w, zNear );
	const float gap0 = max( zBehind0 - zSurf, 0.0 );
	const bool useFullGap = ( isLiquid || user2.x > 0.0 ) && ( user0.z <= 0.0 );
	const float path0 = useFullGap ? gap0 : min( max( user0.z, 0.05 ), gap0 );

	// 3. Snell's law refraction & foreground depth guard
	const float ior = clamp( user0.x, 1.0, 2.5 );
	const float eta = ( backSide && ( isLiquid || user2.x > 0.0 ) ) ? ior : ( 1.0 / ior );
	const float3 refrDir = refract( -v_vs, n_vs, eta );
	const bool tir = ( dot( refrDir, refrDir ) < 1e-6 );
	const float cosT = max( dot( -refrDir, n_vs ), 0.25 );
	const float3 dispVS = tir ? float3( 0.0, 0.0, 0.0 ) : ( refrDir + v_vs ) * ( path0 / cosT );

	const float2 viewFrac = pv.rpWindowCoord.zw * invSceneSize;
	const float2 rawUvOffset = clamp( float2( 0.5 * dispVS.x * projX, -0.5 * dispVS.y * projY ) / max( zBehind0, zSurf ), -0.25, 0.25 ) * viewFrac;
	const float2 sceneUV0 = fragment.position.xy * invSceneSize;
	float2 sampleUV = clamp( sceneUV0 + rawUvOffset, sceneMinUV, sceneMaxUV );

	const int2 pxMin = int2( viewOrigin );
	const int2 pxMax = int2( viewOrigin + pv.rpWindowCoord.zw - 1.0 );
	const int2 px1 = clamp( int2( sampleUV / invSceneSize ), pxMin, pxMax );
	float zBehind1 = RefractDepthSample( px1, viewOrigin, pv.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset );
	bool guardRejected = false;
	if( zBehind1 < zSurf - 0.5 )
	{
		sampleUV = clamp( sceneUV0, sceneMinUV, sceneMaxUV );
		zBehind1 = zBehind0;
		guardRejected = true;
	}

	const float gap1 = max( zBehind1 - zSurf, 0.0 );
	const float absorbPath = useFullGap ? gap1 : min( max( user0.z, 0.05 ), gap1 );

	// 4. Scene / distance-dependent frost / chromatic dispersion fetch
	const float frostPhi = max( user1.w, 0.0 );
	const float disp = max( user0.y, 0.0 );
	float3 bgColor = float3( 0.0, 0.0, 0.0 );
	float mipF = 0.0;
	float sigmaPx = 0.0;

	if( frostPhi > 1e-4 && hasFrostTex )
	{
		const float rPx = frostPhi * gap1 * abs( projY ) * ( 0.5 * pv.rpWindowCoord.w ) / max( zBehind1, zNear );
		sigmaPx = 0.5 * rPx;
		mipF = clamp( log2( max( sigmaPx, 1.3 ) / 1.3 ), 0.0, 2.0 );
		const float2 stepUV = 0.5 * exp2( mipF ) * frostMip0InvSz;

		const float2 frostSampleUV = sampleUV * frostUvScale;
		const float2 uv00 = clamp( frostSampleUV + float2( -stepUV.x, -stepUV.y ), frostMinUV, frostMaxUV );
		const float2 uv10 = clamp( frostSampleUV + float2(  stepUV.x, -stepUV.y ), frostMinUV, frostMaxUV );
		const float2 uv01 = clamp( frostSampleUV + float2( -stepUV.x,  stepUV.y ), frostMinUV, frostMaxUV );
		const float2 uv11 = clamp( frostSampleUV + float2(  stepUV.x,  stepUV.y ), frostMinUV, frostMaxUV );

		const float3 frostColor = 0.25 * (
			RefractScrub3( t_FrostChain.SampleLevel( s_LinearClamp, uv00, mipF ).rgb ) +
			RefractScrub3( t_FrostChain.SampleLevel( s_LinearClamp, uv10, mipF ).rgb ) +
			RefractScrub3( t_FrostChain.SampleLevel( s_LinearClamp, uv01, mipF ).rgb ) +
			RefractScrub3( t_FrostChain.SampleLevel( s_LinearClamp, uv11, mipF ).rgb ) );

		if( sigmaPx < 1.3 )
		{
			const float3 sharpColor = RefractScrub3( t_CurrentRender.SampleLevel( s_LinearClamp, sampleUV, 0.0 ).rgb );
			bgColor = lerp( sharpColor, frostColor, smoothstep( 0.0, 1.3, sigmaPx ) );
		}
		else
		{
			bgColor = frostColor;
		}
	}
	else if( disp > 1e-4 && !tir && !guardRejected )
	{
		const float2 offR = clamp( sceneUV0 + rawUvOffset * ( 1.0 + disp ), sceneMinUV, sceneMaxUV );
		const float2 offB = clamp( sceneUV0 + rawUvOffset * max( 1.0 - disp, 0.0 ), sceneMinUV, sceneMaxUV );

		const int2 pxR = clamp( int2( offR / invSceneSize ), pxMin, pxMax );
		const int2 pxB = clamp( int2( offB / invSceneSize ), pxMin, pxMax );

		const float2 uvR = ( RefractDepthSample( pxR, viewOrigin, pv.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset ) >= zSurf - 0.5 ) ? offR : sampleUV;
		const float2 uvB = ( RefractDepthSample( pxB, viewOrigin, pv.rpWindowCoord.xy, obliqueTerms, projZScale, projZOffset ) >= zSurf - 0.5 ) ? offB : sampleUV;

		bgColor.r = RefractScrubFinite( t_CurrentRender.SampleLevel( s_LinearClamp, uvR, 0.0 ).r );
		bgColor.g = RefractScrubFinite( t_CurrentRender.SampleLevel( s_LinearClamp, sampleUV, 0.0 ).g );
		bgColor.b = RefractScrubFinite( t_CurrentRender.SampleLevel( s_LinearClamp, uvB, 0.0 ).b );
	}
	else
	{
		bgColor = RefractScrub3( t_CurrentRender.SampleLevel( s_LinearClamp, sampleUV, 0.0 ).rgb );
	}

	// 5. Beer-Lambert absorption, Schlick Fresnel, WP-RR10 dual-regime sludge, WP-J14 energy conservation, WP-J25 hero mirror
	// A-P2-23 + R1-F2: Drive sludge illumination directly from ambient room L2 SH irradiance at geoN_ws when
	// present (skipping t_FrostChain for zero view-dependent pop when unrelated frosted glass enters/leaves view),
	// falling back to clamped coarse frost-chain mip 2.0 or desaturated background color when SH is absent.
	float3 sludgeIllum = float3( 0.0, 0.0, 0.0 );
	if( hasSludgeMap )
	{
		const float3 shN = backSide ? -geoN_ws : geoN_ws;
		const float3 shIrrad = min( RefractEvalDiffuseSH( shN ), float3( 4.0, 4.0, 4.0 ) );
		const bool hasShIrrad = ( dot( shIrrad, float3( 1.0, 1.0, 1.0 ) ) > 1e-4 );
		if( hasShIrrad )
		{
			sludgeIllum = shIrrad;
		}
		else if( hasFrostTex )
		{
			const float2 coarseUV = clamp( sceneUV0 * frostUvScale, frostMinUV, frostMaxUV );
			const float3 coarseRaw = RefractScrub3( t_FrostChain.SampleLevel( s_LinearClamp, coarseUV, 2.0 ).rgb );
			const float coarseLuma = dot( coarseRaw, float3( 0.2126, 0.7152, 0.0722 ) );
			sludgeIllum = min( lerp( float3( coarseLuma, coarseLuma, coarseLuma ), coarseRaw, 0.35 ), float3( 4.0, 4.0, 4.0 ) );
		}
		else
		{
			const float bgLuma = dot( bgColor, float3( 0.2126, 0.7152, 0.0722 ) );
			sludgeIllum = min( lerp( float3( bgLuma, bgLuma, bgLuma ), bgColor, 0.35 ), float3( 4.0, 4.0, 4.0 ) );
		}
		// Submerged sludge absorbs/tints the lit underwater background prior to Beer-Lambert water absorption
		const float subW = flowSubmerged * ( 1.0 - flowFloating );
		const float3 submergedLit = bgColor * lerp( float3( 1.0, 1.0, 1.0 ), flowSludgeRgb, 0.75 ) + ( flowSludgeRgb * sludgeIllum ) * 0.25;
		bgColor = lerp( bgColor, submergedLit, subW );
	}
	const float3 absorb = exp( -max( user1.xyz, 0.0 ) * absorbPath );
	const float f0Sqrt = ( ior - 1.0 ) / ( ior + 1.0 );
	const float f0 = f0Sqrt * f0Sqrt;
	const float ndotv = saturate( dot( n_vs, v_vs ) );
	// Floating scum sits atop the water meniscus, attenuating dielectric water Fresnel
	const float F = ( tir ? 1.0 : saturate( f0 + ( 1.0 - f0 ) * pow( 1.0 - ndotv, 5.0 ) ) ) * ( 1.0 - flowFloating );

	const float T_scene = ( skipRefractFresnel ? 1.0 : ( 1.0 - F ) ) * ( 1.0 - saturate( user3.w ) ) * ( 1.0 - flowFloating );
	float3 finalRgb = bgColor * absorb * T_scene;
	float m = 0.0;

#if USE_MIRROR
	{
		const float2 viewUV = ( fragment.position.xy - viewOrigin ) * pv.rpWindowCoord.xy;
		const float2 dN = n_vs.xy - geoN_vs.xy;
		const float2 mirrorBend = float2( dN.x * projX, -dN.y * projY ) * 0.5;
		const float2 mirrorUV = saturate( viewUV + mirrorBend );
		const float4 mirrorSample = t_MirrorRender.SampleLevel( s_LinearClamp, mirrorUV, 0.0 );
		m = saturate( mirrorSample.a );
		float3 mirrorRgb = RefractScrub3( mirrorSample.rgb );
		const float3 floatingSludgeLit = flowSludgeRgb * max( sludgeIllum, mirrorRgb * ( 0.5 * m ) );
#if USE_FROXEL_FOG
		const float4 fog = FroxelFogSamplePixel( fragment.position.xy, zSurf );
		mirrorRgb = mirrorRgb * fog.a + fog.rgb;
		const float3 T_total = absorb * T_scene;
		finalRgb += ( floatingSludgeLit * fog.a ) * flowFloating + mirrorRgb * ( F * m ) + max( 1.0 - T_total - F * m, 0.0 ) * fog.rgb;
#else
		finalRgb += floatingSludgeLit * flowFloating + mirrorRgb * ( F * m );
#endif
	}
#elif USE_FROXEL_FOG
	{
		const float3 T_total = absorb * T_scene;
		const float4 fog = FroxelFogSamplePixel( fragment.position.xy, zSurf );
		const float3 floatingSludgeLit = flowSludgeRgb * sludgeIllum;
		finalRgb += ( floatingSludgeLit * fog.a ) * flowFloating + ( 1.0 - T_total ) * fog.rgb;
	}
#else
	finalRgb += ( flowSludgeRgb * sludgeIllum ) * flowFloating;
#endif

	if( debugMode == 1u )
	{
		finalRgb = float3( abs( rawUvOffset ) * 20.0, tir ? 1.0 : 0.0 );
	}
	else if( debugMode == 2u )
	{
		finalRgb = guardRejected ? float3( 1.0, 0.05, 0.05 ) : float3( 0.05, 0.75, 0.05 );
	}
	else if( debugMode == 3u )
	{
		finalRgb = float3( mipF * 0.5, saturate( sigmaPx / 12.0 ), hasFrostTex ? 1.0 : 0.0 );
	}
	else if( debugMode == 4u )
	{
		finalRgb = float3( m, F, 0.0 );
	}

	// Never write alpha == 0.0 on refract when a trailing blend gl_dst_alpha stage exists,
	// so motionBlur.ps.hlsl:66 does not misclassify hero mirror pixels as the view weapon.
	const float outAlpha = hasDstAlphaStage ? max( F * ( 1.0 - m ), 6.1035e-5 ) : 1.0;
	result.color = float4( finalRgb, outAlpha );
}
