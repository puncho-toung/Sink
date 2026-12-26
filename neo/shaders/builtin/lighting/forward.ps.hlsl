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

// forward.ps.hlsl - pixel stage of the lit forward pass ( D33 ). X0 landed this as a stub: a copy of
// ambient_lighting_IBL.ps.hlsl in which every place that differs from ambient_lightgrid_IBL.ps.hlsl is
// written as #if USE_LIGHTGRID ( the light-grid code ) #else ( the IBL code ) #endif, so USE_LIGHTGRID=0
// compiles to the IBL shader and USE_LIGHTGRID=1 to the light-grid one.
// Track F ( F2 ): after the ambient term the surface's listed lights are added by the light loop of
// lightloop.inc.hlsl, from the tables of the FORWARD image set. LL_EvaluateRecord gives for one record what the
// legacy interaction shaders add for that light: the body of interaction.ps.hlsl for a light without a placed
// shadow map, the body of interactionSM.ps.hlsl for a light with one ( D48 ). USE_TRANSLUCENT ( F4 ): the lit
// translucent program, drawn after the fog apply: no ambient term, the listed lights times the fog's transmittance to
// the surface.

#include "global_inc.hlsl"
#include "renderParmSet9.inc.hlsl"

#include "BRDF.inc.hlsl"
// ---- WP-BC7-SLOTS ( Stage 2 ): diffuseSlot / specSlot / blanket metallic, the _ext rows only ( no new permutation ) ----
#if MS_LIVE
#include "material_slots.inc.hlsl"
#include "wound_cutout.inc.hlsl"
#if !USE_TRANSLUCENT
#define WORLD_SPLAT_SRV_SET 2
#define WORLD_SPLAT_OWN_SAMPLERS 0
#include "world_splat.inc.hlsl"
#endif
#endif
#if defined( USE_FLOWMAP ) && USE_FLOWMAP
#include "flowmap.inc.hlsl"
#endif
// ---- END WP-BC7-SLOTS ----
#include "emitter.inc.hlsl"	//puncho - reconcile: emitter in place of the math light


// *INDENT-OFF*
Texture2D t_Normal				: register( t0 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_Specular			: register( t1 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_BaseColor			: register( t2 VK_DESCRIPTOR_SET( 1 ) );
#if defined( USE_FLOWMAP ) && USE_FLOWMAP
Texture2D t_FlowMap				: register( t30 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_FlowNoise			: register( t31 VK_DESCRIPTOR_SET( 1 ) );
Texture2D t_SludgeMap			: register( t32 VK_DESCRIPTOR_SET( 1 ) );
#endif

Texture2D t_BrdfLut				: register( t3 VK_DESCRIPTOR_SET( 2 ) );
Texture3D<float2> t_BrdfConeLut	: register( t25 VK_DESCRIPTOR_SET( 2 ) );
Texture2D t_Ssao				: register( t4 VK_DESCRIPTOR_SET( 2 ) );
#if USE_LIGHTGRID
Texture2D t_IrradianceCubeMap	: register( t7 VK_DESCRIPTOR_SET( 2 ) );
#else
//Texture2D t_IrradianceCubeMap	: register( t7 VK_DESCRIPTOR_SET( 2 ) );    //no longer used
#endif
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

// ---- TRACK K ( WP-K5 ): slot-mode & opaque flowmap permutations also read _ssrResolved & _froxelResolved ----
#if ( defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0 ) || ( defined( USE_FLOWMAP ) && USE_FLOWMAP )
#ifndef USE_SSR
#define USE_SSR 1
#endif
#endif

// ---- track F ( F4 ): the lit translucent & SSR reflection programs read the fog set, the FORWARD layouts' fifth ( D66, C4 ) ----
#if USE_TRANSLUCENT || USE_SSR
#define FROXEL_FOG_SET 4
#include "froxel_fog.inc.hlsl"
#endif

// ---- track F ( F2 ): the tail of the FORWARD image set and its three more samplers ( C4; the order is the layout's ) ----
#include "lightlists.inc.hlsl"

Texture2D						t_ShadowAtlas		: register( t5 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_Jitter			: register( t6 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<recordLight_t>	t_LightRecords		: register( t16 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<shadowRow_t>	t_ShadowRows		: register( t17 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<uint>			t_LightPool			: register( t18 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<uint4>			t_LightBins			: register( t19 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<uint>			t_LightTileBits		: register( t20 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_DefaultProjection	: register( t21 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_PointFalloff		: register( t22 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_ProjectedFalloff	: register( t23 VK_DESCRIPTOR_SET( 2 ) );
Texture2D						t_ShadowCacheAtlas	: register( t24 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<float4>		t_LightFroxelRows	: register( t28 VK_DESCRIPTOR_SET( 2 ) );
Texture3D<float>				t_LightFroxelAtlas	: register( t29 VK_DESCRIPTOR_SET( 2 ) );
#if defined( USE_SSS ) && USE_SSS
#include "sss_transmission.inc.hlsl"
StructuredBuffer<sssProfile_t>	t_SssProfiles		: register( t27 VK_DESCRIPTOR_SET( 2 ) );
#endif

SamplerComparisonState			s_Shadow			: register( s2 VK_DESCRIPTOR_SET( 3 ) );	// the shadow atlas, compared
SamplerState					s_LightBorder		: register( s3 VK_DESCRIPTOR_SET( 3 ) );	// the light images, black beyond their edge
SamplerState					s_PointWrap			: register( s4 VK_DESCRIPTOR_SET( 3 ) );	// the blue noise

// ---- TRACK K ( WP-K5 ): the SSR twin's tap ( builtin/ssr/forward_ssr.ps.hlsl defines USE_SSR ) ----
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
#include "slot_rmaod.inc.hlsl"
#endif
#if USE_SSR
#include "builtin/ssr/ssr_tap.inc.hlsl"
#endif
#if USE_SSR || USE_TRANSLUCENT_PPR
Texture3D<float4>					t_FroxelResolved		: register( t36 VK_DESCRIPTOR_SET( 2 ) );
#endif
#if defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER
#include "dual_layer.inc.hlsl"
#endif
// ---- TRACK K end ----
// ---- WP-PPR2 ( Wave 3C ): translucent planar PPR evaluation ( builtin/ppr/forward_translucent_ppr.ps.hlsl defines USE_TRANSLUCENT_PPR ) ----
#if USE_TRANSLUCENT_PPR
#include "ppr_common.inc.hlsl"

Texture2D<float>					t_PprDepth0				: register( t26 VK_DESCRIPTOR_SET( 2 ) );
ByteAddressBuffer					t_PprTranslucentAtlas	: register( t33 VK_DESCRIPTOR_SET( 2 ) );
Texture2D<float4>					t_PprCurrentColor		: register( t34 VK_DESCRIPTOR_SET( 2 ) );
StructuredBuffer<PprTransDataGPU>	t_PprTrans				: register( t35 VK_DESCRIPTOR_SET( 2 ) );

float3 PprTransUnproject( const float3 p, const float2 invViewSize, const float4 worldFromClip[4] )
{
	const float4 ndc = float4( p.x * invViewSize.x * 2.0 - 1.0, 1.0 - p.y * invViewSize.y * 2.0, p.z, 1.0 );
	const float4 w = float4(
		dot( worldFromClip[0], ndc ),
		dot( worldFromClip[1], ndc ),
		dot( worldFromClip[2], ndc ),
		dot( worldFromClip[3], ndc ) );
	return w.xyz / ( abs( w.w ) > 1e-20 ? w.w : 1e-20 );
}

float4 PprTransClip( const float3 x, const float4 clipFromWorld[4] )
{
	const float4 h = float4( x, 1.0 );
	return float4(
		dot( clipFromWorld[0], h ),
		dot( clipFromWorld[1], h ),
		dot( clipFromWorld[2], h ),
		dot( clipFromWorld[3], h ) );
}

uint PprTransLoadAtlas( const int2 hPx, const PprPlaneGPU pl )
{
	const int2 hMin = int2( pl.scissor.x >> 1, pl.scissor.y >> 1 );
	const int2 hMax = int2( pl.scissor.z >> 1, pl.scissor.w >> 1 );
	if( hPx.x < hMin.x || hPx.x > hMax.x || hPx.y < hMin.y || hPx.y > hMax.y )
	{
		return PPR_CLEAR_VALUE;
	}
	const uint elem = pl.meta.y + uint( hPx.x - hMin.x ) + uint( hPx.y - hMin.y ) * pl.meta.z;
	return t_PprTranslucentAtlas.Load( elem * 4u );
}

float PprTransEdgeFade( const float2 px, const float2 viewSize, const float edgeFade )
{
	const float border = max( edgeFade * viewSize.y, 1e-3 );
	return smoothstep( 0.0, border, px.x ) * ( 1.0 - smoothstep( viewSize.x - border, viewSize.x, px.x ) ) *
		   smoothstep( 0.0, border, px.y ) * ( 1.0 - smoothstep( viewSize.y - border, viewSize.y, px.y ) );
}

bool PprTransTapSafe( const int2 tapPx, const int2 vpOrigin, const float minHitZ, const float4 worldFromClip[4], const PprPlaneGPU pl, const float2 invViewSize )
{
	const float tz = t_PprDepth0.Load( int3( vpOrigin + tapPx, 0 ) );
	if( !( tz > 0.0 ) || tz > 0.75 || tz > minHitZ )
	{
		return false;
	}
	const float3 tapWorld = PprTransUnproject( float3( float2( tapPx ) + 0.5, tz ), invViewSize, worldFromClip );
	return ( dot( pl.plane.xyz, tapWorld ) + pl.plane.w ) > 0.05;
}

float3 PprTransEvaluate( const uint surfFlags, const float2 svPosition, const float3 surfWorldPos, const float3 globalView,
						 const float3 globalNormal, const float3 Ng, const float3 matSpecF0, const float matRoughness, const float3 vertexColor,
						 out float outConf, out float3 outWeight, out float3 outReflVec, out float outRough )
{
	outConf = 1.0;
	outWeight = float3( 0.0, 0.0, 0.0 );
	outReflVec = float3( 0.0, 0.0, 0.0 );
	outRough = 1.0;

	const uint panelId = ( surfFlags >> 8u ) & 0x3Fu;
	if( panelId == 0u || panelId > PPR_MAX_PLANES )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	const PprPlaneGPU pl = t_PprTrans[0].planes[ panelId - 1u ];

	const float3 pprNormal = ( dot( globalNormal, pl.plane.xyz ) < 0.0 ) ? -globalNormal : globalNormal;
	const float3 pprNg = ( dot( Ng, pl.plane.xyz ) < 0.0 ) ? -Ng : Ng;
	const float pprNdotV = saturate( dot( globalView, pprNormal ) );
	const float3 pprReflVec = reflect( -globalView, pprNormal );
	half pprHoriz = saturate( 1.0 + 1.3 * min( dot( pprReflVec, pprNormal ), dot( pprReflVec, pprNg ) ) );
	pprHoriz *= pprHoriz;

	const bool unlitDielectric = ( surfFlags & ( 1u << 14u ) ) != 0u;
	const float pprRough = unlitDielectric ? 0.02 : matRoughness;
	const float3 pprF0 = unlitDielectric ? float3( 0.04, 0.04, 0.04 ) : matSpecF0;
	const float3 pprStageTint = unlitDielectric ? float3( 1.0, 1.0, 1.0 ) : max( pc.rpSpecularModifier.xyz * pv.rpForwardView.z, float3( 0.0, 0.0, 0.0 ) );

	const float4 pprParms = t_PprTrans[0].pprParms;
	const float cutoff = pprParms.x;
	const float fadeWidth = max( pprParms.y, 1e-4 );
	const float roughFade = 1.0 - smoothstep( max( cutoff - fadeWidth, 0.0 ), cutoff, pprRough );
	if( !( pprHoriz > 0.0 ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}

	const float3 fresnel = Fresnel_SchlickRoughness( pprF0, pprNdotV, pprRough );
	const float3 weight = min( fresnel * pprStageTint * float( pprHoriz ) * vertexColor, float3( 0.9, 0.9, 0.9 ) );
	outWeight = weight;
	outReflVec = pprReflVec;
	outRough = pprRough;
	outConf = 0.0;
	if( !( pprRough < cutoff ) || !( roughFade > 0.0 ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}

	const int2 vpOrigin = int2( pv.rpForwardView.xy + 0.5 );
	const float2 viewSize = pv.rpWindowCoord.zw;
	const float2 invViewSize = pv.rpWindowCoord.xy;
	const int vw = int( viewSize.x );
	const int vh = int( viewSize.y );
	const float2 viewPx = svPosition - float2( vpOrigin );
	const int2 hMin = int2( pl.scissor.x >> 1, pl.scissor.y >> 1 );
	const int2 hMax = int2( pl.scissor.z >> 1, pl.scissor.w >> 1 );
	const int2 hPx = clamp( int2( floor( viewPx ) ) >> 1, hMin, hMax );

	int2 readHPx = hPx;
	float2 holesOffset = float2( 0.0, 0.0 );
	const uint v0 = PprTransLoadAtlas( hPx, pl );
	uint packed = v0;
	{
		static const int2 holeOffsets[5] = { int2( 1, 0 ), int2( 0, 1 ), int2( 1, 1 ), int2( -1, 0 ), int2( 0, -1 ) };
		const uint v1 = PprTransLoadAtlas( hPx + holeOffsets[0], pl );
		const uint v2 = PprTransLoadAtlas( hPx + holeOffsets[1], pl );
		const uint v3 = PprTransLoadAtlas( hPx + holeOffsets[2], pl );
		const uint v4 = PprTransLoadAtlas( hPx + holeOffsets[3], pl );
		const uint vUp = PprTransLoadAtlas( hPx + holeOffsets[4], pl );
		const uint minv = min( min( min( v0, v1 ), min( v2, v3 ) ), min( v4, vUp ) );
		if( minv != PPR_CLEAR_VALUE )
		{
			bool allowHoleFill = ( v0 == PPR_CLEAR_VALUE );
			if( !allowHoleFill && minv != v0 )
			{
				float2 w0, f0;
				uint b0;
				PPR_DecodeOffset( v0, w0, f0, b0 );
				const float2 off0 = PPR_FromBasis( b0, w0 + f0 );
				const uint axialV[4] = { v1, v4, v2, vUp };
				bool axialJump[4] = { false, false, false, false };
				int jumpCount = 0;
				[unroll]
				for( int ni = 0; ni < 4; ++ni )
				{
					const uint vn = axialV[ ni ];
					if( vn != PPR_CLEAR_VALUE && vn < v0 )
					{
						float2 wn, fn;
						uint bn;
						PPR_DecodeOffset( vn, wn, fn, bn );
						const float2 diff = off0 - PPR_FromBasis( bn, wn + fn );
						if( dot( diff, diff ) > 36.0 )
						{
							axialJump[ ni ] = true;
							jumpCount++;
						}
					}
				}
				allowHoleFill = ( axialJump[0] && axialJump[1] ) || ( axialJump[2] && axialJump[3] ) || ( jumpCount >= 2 );
			}
			if( allowHoleFill )
			{
				if( minv == v1 ) readHPx = hPx + holeOffsets[0];
				else if( minv == v2 ) readHPx = hPx + holeOffsets[1];
				else if( minv == v3 ) readHPx = hPx + holeOffsets[2];
				else if( minv == v4 ) readHPx = hPx + holeOffsets[3];
				else if( minv == vUp ) readHPx = hPx + holeOffsets[4];
				readHPx = clamp( readHPx, hMin, hMax );
				holesOffset = float2( ( readHPx - hPx ) * 2 );
				packed = minv;
			}
		}
	}

	if( packed == PPR_CLEAR_VALUE )
	{
		return float3( 0.0, 0.0, 0.0 );
	}

	float2 dWhole, dFract;
	uint dBasis;
	PPR_DecodeOffset( packed, dWhole, dFract, dBasis );
	const float2 offDecoded = PPR_FromBasis( dBasis, dWhole + dFract );
	float2 predictedDist = offDecoded;
	const float predLen = length( predictedDist );
	if( predLen > 1e-4 )
	{
		const float2 predDir = predictedDist / predLen;
		predictedDist -= 2.0 * predDir * dot( predDir, holesOffset );
	}
	else
	{
		predictedDist -= holesOffset;
	}

	const float2 baseSrcCrd = viewPx - predictedDist;
	if( baseSrcCrd.x < 0.0 || baseSrcCrd.y < 0.0 || baseSrcCrd.x >= viewSize.x || baseSrcCrd.y >= viewSize.y )
	{
		return float3( 0.0, 0.0, 0.0 );
	}

	const int2 baseSrcInt = clamp( int2( floor( baseSrcCrd ) ), int2( 0, 0 ), int2( vw - 1, vh - 1 ) );
	const float baseHitZ = t_PprDepth0.Load( int3( vpOrigin + baseSrcInt, 0 ) );
	if( !( baseHitZ > 0.0 ) || baseHitZ > 0.75 )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	if( v0 == PPR_CLEAR_VALUE && ( readHPx.x != hPx.x || readHPx.y != hPx.y ) )
	{
		const float2 srcCrdNb = viewPx + holesOffset - offDecoded;
		if( srcCrdNb.x < 0.0 || srcCrdNb.y < 0.0 || srcCrdNb.x >= viewSize.x || srcCrdNb.y >= viewSize.y )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
		const int2 nbInt = clamp( int2( floor( srcCrdNb ) ), int2( 0, 0 ), int2( vw - 1, vh - 1 ) );
		const float zNb = t_PprDepth0.Load( int3( vpOrigin + nbInt, 0 ) );
		if( !( zNb > 0.0 ) || baseHitZ > zNb * 1.25 || baseHitZ < zNb * 0.75 )
		{
			return float3( 0.0, 0.0, 0.0 );
		}
	}
	float4 worldFromClip[4];
	[unroll]
	for( int wi = 0; wi < 4; ++wi )
	{
		worldFromClip[ wi ] = t_PprTrans[0].worldFromClip[ wi ];
	}
	const float3 baseHitWorld = PprTransUnproject( float3( baseSrcCrd, baseHitZ ), invViewSize, worldFromClip );
	if( !( ( dot( pl.plane.xyz, baseHitWorld ) + pl.plane.w ) > 0.05 ) )
	{
		return float3( 0.0, 0.0, 0.0 );
	}

	// Ray-lever L_ray micro-normal perturbation
	float2 pertSrcCrd = baseSrcCrd;
	const float3 idealRefl = reflect( -globalView, pl.plane.xyz );
	const float rayLength = length( baseHitWorld - surfWorldPos );
	const float perturbScale = pprParms.w;
	if( perturbScale > 0.0 )
	{
		float4 clipFromWorld[4];
		[unroll]
		for( int ci = 0; ci < 4; ++ci )
		{
			clipFromWorld[ ci ] = t_PprTrans[0].clipFromWorld[ ci ];
		}
		const float3 pertWorld = baseHitWorld + ( pprReflVec - idealRefl ) * ( min( rayLength, 256.0 ) * perturbScale );
		const float4 pertClip = PprTransClip( pertWorld, clipFromWorld );
		if( pertClip.w > 1e-4 )
		{
			const float2 pertNdc = pertClip.xy / pertClip.w;
			if( all( abs( pertNdc ) < 1.0 ) )
			{
				const float2 cand = float2( pertNdc.x * 0.5 + 0.5, 0.5 - pertNdc.y * 0.5 ) * viewSize;
				float2 delta = cand - baseSrcCrd;
				const float dLen = length( delta );
				if( dLen > 48.0 )
				{
					delta *= 48.0 / dLen;
				}
				const float2 clampedCand = baseSrcCrd + delta;
				if( clampedCand.x >= 0.0 && clampedCand.y >= 0.0 && clampedCand.x < viewSize.x && clampedCand.y < viewSize.y )
				{
					pertSrcCrd = clampedCand;
				}
			}
		}
	}

	// 4-tap reversed-Z foreground-occluder guard over bilinear footprint
	const float maxAllowedZ = baseHitZ * 1.15;
	bool allowBilinear = true;
	float2 sampleSrcCrd = pertSrcCrd;
	const int2 tapBase = int2( floor( pertSrcCrd - 0.5 ) );
	bool pertSafe = true;
	[unroll]
	for( int ty = 0; ty < 2; ++ty )
	{
		[unroll]
		for( int tx = 0; tx < 2; ++tx )
		{
			const int2 tp = clamp( tapBase + int2( tx, ty ), int2( 0, 0 ), int2( vw - 1, vh - 1 ) );
			if( !PprTransTapSafe( tp, vpOrigin, maxAllowedZ, worldFromClip, pl, invViewSize ) )
			{
				pertSafe = false;
			}
		}
	}
	if( !pertSafe )
	{
		sampleSrcCrd = baseSrcCrd;
		const int2 baseTap = int2( floor( baseSrcCrd - 0.5 ) );
		[unroll]
		for( int ty = 0; ty < 2; ++ty )
		{
			[unroll]
			for( int tx = 0; tx < 2; ++tx )
			{
				const int2 tp = clamp( baseTap + int2( tx, ty ), int2( 0, 0 ), int2( vw - 1, vh - 1 ) );
				if( !PprTransTapSafe( tp, vpOrigin, maxAllowedZ, worldFromClip, pl, invViewSize ) )
				{
					allowBilinear = false;
				}
			}
		}
	}

	const float4 colorUvParms = t_PprTrans[0].colorUvParms;
	const float2 sampleUV = clamp( sampleSrcCrd, float2( 0.5, 0.5 ), viewSize - 0.5 ) * colorUvParms.xy + colorUvParms.zw;
	const float2 ptUV = sampleSrcCrd * colorUvParms.xy + colorUvParms.zw;
	uint texW, texH;
	t_PprCurrentColor.GetDimensions( texW, texH );
	const int2 ptCoord = clamp( int2( floor( ptUV * float2( texW, texH ) ) ), int2( 0, 0 ), int2( int( texW ) - 1, int( texH ) - 1 ) );
	const float3 ptCol = max( t_PprCurrentColor.Load( int3( ptCoord, 0 ) ).rgb, 0.0 );
	float3 reflCol = allowBilinear ? PPR_FixColorBleeding( t_PprCurrentColor.SampleLevel( s_LinearClamp, sampleUV, 0.0 ).rgb, ptCol ) : ptCol;
	if( froxelFogParms.fogParms.x > 0.0 && froxelFogParms.boundsParms.w > 0.0 && froxelFogParms.fogParms.y == 0.0 )
	{
		const float4 fogHit = FroxelFogSample( FroxelFogScreenUV( float2( vpOrigin ) + sampleSrcCrd ), FroxelFogViewDepth( baseHitZ ) );
		float3 segInScatter = float3( 0.0, 0.0, 0.0 );
		float segT = 1.0;
		const int fogSteps = clamp( int( froxelFogParms.warpParms.w + 0.5 ), 1, 8 );
		FroxelMarchReflectedSegment( t_FroxelResolved, surfWorldPos, baseHitWorld, fogSteps, segInScatter, segT );
		const float hitT = max( fogHit.a, 0.02 );
		const float unfogScale = min( segT / hitT, 4.0 );
		reflCol = segInScatter + max( reflCol - fogHit.rgb, 0.0 ) * unfogScale;
	}

	const float conf = roughFade * PprTransEdgeFade( sampleSrcCrd, viewSize, pprParms.z );
	const float3 pprOut = reflCol * weight * conf;
	const bool outValid = all( pprOut >= 0.0 ) && all( pprOut <= 65504.0 );
	outConf = outValid ? conf : 0.0;
	return outValid ? pprOut : float3( 0.0, 0.0, 0.0 );
}
#endif
// ---- END WP-PPR2 ----

#include "builtin/lighting/probe_parallax.inc.hlsl"

struct PS_IN
{
	float4 position		: SV_Position;
	centroid float4 texcoord0	: TEXCOORD0_centroid;
	centroid float4 texcoord1	: TEXCOORD1_centroid;
	centroid float4 texcoord2	: TEXCOORD2_centroid;
#if defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER
	centroid float4 texcoord3	: TEXCOORD3_centroid;
#endif
	// ---- MS ( S-b1 C1 ): centroid: the lighting directions are taken inside the covered part of a pixel under MSAA ( a no-op without MSAA ) ----
	centroid float4 texcoord4	: TEXCOORD4_centroid;
	centroid float4 texcoord5	: TEXCOORD5_centroid;
	centroid float4 texcoord6	: TEXCOORD6_centroid;
	// ---- END MS ----
	float4 texcoord7	: TEXCOORD7_centroid;
	// ---- MS ( S-b1 C1 ): centroid: the lighting directions are taken inside the covered part of a pixel under MSAA ( a no-op without MSAA ) ----
	centroid float4 texcoord8	: TEXCOORD8_centroid;
	centroid float4 texcoord9	: TEXCOORD9_centroid;
	// ---- END MS ----
	float4 color		: COLOR0;
	// Non-centroid wound ellipsoid coordinates matching depth.vs/ps for identical MSAA 4x cutout evaluation.
	float3 woundPos0	: TEXCOORD10;
	float3 woundPos1	: TEXCOORD11;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*



// ---- TRACK J ( WP-J8 ): the SH helpers compile in every variant ( D2 reads them in the grid variant ) ----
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

// ---- TRACK J ( WP-J35 ) ----
#if USE_LIGHTGRID
// ---- TRACK J ( WP-J35 ) + WP-R1 ( Wave 1B ): the probe-reflection guard, split into three so the two-stage cull can price
// the probe before it is fetched. J35_EvalProbeLuminances folds the three probes' luminance harmonics ( rpSHIrradiance[0..8].xyz,
// folded on the CPU by R_FindClosestEnvironmentProbes: band factor, basis constant and sign, 1 / pi; lane x / y / z = probe 1 / 2 / 3;
// .w of slots 0..2 is 1 where that probe has harmonics; .w of slot 3 is K ) onto a normal. J35_ProbeReflectionGuardUpperBound is a
// provable upper bound ( never below the exact guard ) for Stage A's cull; J35_ProbeReflectionGuardFromE is the exact guard, the same
// arithmetic the old single function had, taking the already-folded e / eBlendRaw. cameraBlend is the front end's, pixelBlend the
// radiance's own weights ( after each probe's visibility ). withD2: also WP-J8's ratio with the camera's weights, so the result is
// never brighter than today's D2. rawRatio: the unclamped ratio for the debug view, -1 where the factor is 1 for want of data.
// Every test is written so a NaN takes the factor 1
void J35_EvalProbeLuminances( float3 n, float3 cameraBlend, out float3 e, out float eBlendRaw )
{
	const float x = n.x, y = n.y, z = n.z;
	e = pv.rpSHIrradiance[0].xyz;
	e += pv.rpSHIrradiance[1].xyz * y;
	e += pv.rpSHIrradiance[2].xyz * z;
	e += pv.rpSHIrradiance[3].xyz * x;
	e += pv.rpSHIrradiance[4].xyz * ( x * y );
	e += pv.rpSHIrradiance[5].xyz * ( y * z );
	e += pv.rpSHIrradiance[6].xyz * ( 3.0 * z * z - 1.0 );
	e += pv.rpSHIrradiance[7].xyz * ( x * z );
	e += pv.rpSHIrradiance[8].xyz * ( x * x - y * y );
	eBlendRaw = dot( e, cameraBlend );
	e = max( e, 0.0 );
}

float J35_ProbeReflectionGuardUpperBound( float surfaceLum, float3 e, float eBlendRaw, float3 cameraBlend, bool withD2 )
{
	if( !( surfaceLum > 0.0 ) )
	{
		return 1.0;
	}
	float factor = 1.0;
	const float3 has = float3( pv.rpSHIrradiance[0].w, pv.rpSHIrradiance[1].w, pv.rpSHIrradiance[2].w );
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
		const float eCamera = max( dot( e, cameraBlend ), eBlendRaw + pv.rpSHIrradiance[3].w );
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
	const float3 has = float3( pv.rpSHIrradiance[0].w, pv.rpSHIrradiance[1].w, pv.rpSHIrradiance[2].w );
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
		const float eCamera = max( dot( e, cameraBlend ), eBlendRaw + pv.rpSHIrradiance[3].w );
		if( eCamera > 0.0 || dot( has, cameraBlend ) > 0.0 )
		{
			factor = min( factor, saturate( ( surfaceLum * ( 1.0 - 1.0 / 4096.0 ) ) / max( eCamera, 1e-4 ) ) );
		}
	}
	return factor;
}
#endif
// ---- END TRACK J ----

// ---- track F ( F3 ): the draw's lane ----
// rpSurfLights is no member of parm set 9: it is a push-constant range of its own on the two forward layouts ( the
// item PushConstants( RP_SURFLIGHTS_SLOT, 16 ) of their uniforms set; on D3D12 root constants at b2 ), so a surface's
// lane takes no version of the render parms' buffer. Only this stage reads it
struct llSurfLights_t
{
	float4 rpSurfLights;		// x = the first pool word, y = the run length, z = the path, w = the run's features ( LLF_*; F3 reads LLF_SHADOWED )
};

VK_PUSH_CONSTANT ConstantBuffer<llSurfLights_t> pcSurf :
register( b2 );

// ---- track F ( F2 ): the light loop ----
// the view's lanes as the loop names them. The integers arrive as float values ( all far below 2^24, so uint( x )
// is exact ), not as bits: see R_LightListViewParms
#define ll_tileSize			uint( pv.rpZBinParms.x )
#define ll_tilesX			uint( pv.rpZBinParms.y )
#define ll_wordsPerTile		uint( pv.rpZBinParms.z )
#define ll_numBins			uint( pv.rpZBinParms.w )
#define ll_binScale			pv.rpZBinScale.x

// F3 ( D51 ): USE_WAVE_OPS 1 compiles the Z-bin loop's scalarized fetch, with wave intrinsics; the engine picks that
// row when the device runs them in a pixel shader ( idRenderProgManager::Init ). They need shader model 6.0, that
// is DXC: a DXBC build ( FXC ) compiles the row without them, so it stays a valid, slower program there
#if USE_WAVE_OPS && !defined( __hlsl_dx_compiler )
#undef USE_WAVE_OPS
#define USE_WAVE_OPS 0
#endif

// one record at one surface point: LL_SURFACE, LL_RecordShadow and LL_EvaluateRecord ( F3: a file of its own ). TRACK J ( WP-J10 ):
// LL_RecordShadow takes the record's filter parms ( spotDir.xy sample override, spotDir.w step share ) and LL_EvaluateRecord its lamp ( color.w: a representative-point
// highlight since the owner's "add the extra highlight shaping", suns included ). ShaderMake does not
// follow includes, so a change to lightrecord.inc.hlsl rebuilds this program only by a full blob rebuild or a touch of this file
#include "lightfroxel.inc.hlsl"
#include "lightrecord.inc.hlsl"

#include "lightloop.inc.hlsl"

// r_showLightLists 2 and 3, through the spare lane rpZBinScale.w ( 1 is the heatmap pass's, over every pixel ):
// 2 = the surface's path ( green the list, blue the Z-bins, magenta the all-ones mask of a full pool ), 3 = the
// lights this pixel loops on that path ( the run's length on the list path ). A surface the forward pass does not
// draw keeps its picture
float3 LL_Heat( float n )			// the heatmap pass's ramp: none black, then blue, cyan, green, yellow, red at 1, 4, 8, 16, 32, white beyond
{
	if( n <= 0.0 )
	{
		return float3( 0.0, 0.0, 0.0 );
	}
	return ( n <= 4.0 ) ? lerp( float3( 0.0, 0.0, 1.0 ), float3( 0.0, 1.0, 1.0 ), ( n - 1.0 ) / 3.0 )
		   : ( n <= 8.0 ) ? lerp( float3( 0.0, 1.0, 1.0 ), float3( 0.0, 1.0, 0.0 ), ( n - 4.0 ) / 4.0 )
		   : ( n <= 16.0 ) ? lerp( float3( 0.0, 1.0, 0.0 ), float3( 1.0, 1.0, 0.0 ), ( n - 8.0 ) / 8.0 )
		   : ( n <= 32.0 ) ? lerp( float3( 1.0, 1.0, 0.0 ), float3( 1.0, 0.0, 0.0 ), ( n - 16.0 ) / 16.0 )
		   : float3( 1.0, 1.0, 1.0 );
}

float3 LL_DebugView( uint show, uint path, uint first, uint count, uint2 pixel, float viewZ )
{
	if( show == 2 )
	{
		return ( path == 0 ) ? float3( 0.0, 1.0, 0.0 ) : ( ( path == 1 ) ? float3( 0.0, 0.4, 1.0 ) : float3( 1.0, 0.0, 1.0 ) );
	}
	return LL_Heat( float( LL_CountLights( path, first, count, pixel, viewZ ) ) );
}
// ---- end track F ----

#if USE_TRANSLUCENT_PPR
void main( PS_IN fragment, bool isFrontFace : SV_IsFrontFace, out PS_OUT result )
#else
void main( PS_IN fragment, out PS_OUT result )
#endif
{
	float2 baseUV = fragment.texcoord1.xy;
	float2 bumpUV = fragment.texcoord0.xy;
	float2 specUV = fragment.texcoord2.xy;

	// PSX affine texture mapping
	if( pv.rpPSXDistortions.z > 0.0 )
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
	const float3 slotViewTS = SlotSafeNormalize( fragment.texcoord8.xyz, float3( 0.0, 0.0, 1.0 ) );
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
	float3 llLocalNormal = localNormal;				// track F: the decoded normal, before the ambient term's contrast below changes it

#if defined( USE_FLOWMAP ) && USE_FLOWMAP
	const uint flowFlags = uint( pc.rpLayerBBumpMatrixS.y + 0.5 );
	const bool flowUseSsr = ( flowFlags & 2u ) != 0u;
	const float3 flowViewTS = normalize( fragment.texcoord8.xyz );
	const FlowAdvectResult flowRes = FlowEvaluateSurface(
		t_FlowMap, t_FlowNoise, t_SludgeMap, t_Normal, s_Material,
		baseUV, bumpUV, flowViewTS, pc.rpLayerBBumpMatrixS.x,
		pc.rpLayerBDiffuseModifier, pc.rpLayerBSpecularModifier,
		( flowFlags & 1u ) != 0u, ( flowFlags & 64u ) != 0u, ( flowFlags & 32u ) != 0u );
	localNormal = flowRes.normalTS;
	llLocalNormal = localNormal;
	// Feed the advected bump sample (not unadvected bumpMap) into NormalVariance below.
	bumpMap = flowRes.advectedBump;
	if( ( flowFlags & 1u ) != 0u )
	{
		diffuseMap = lerp( diffuseMap, flowRes.sludgeColor.rgb, max( flowRes.submerged * 0.75, flowRes.floating ) );
	}
#endif

#if defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER
	const float dlSharpRaw = pc.rpLayerBDiffuseModifier.w;
	const bool dlIsDecal = ( dlSharpRaw < 0.0 );
	const float dlSharpness = abs( dlSharpRaw );
	const uint dlFlags = uint( pc.rpLayerBSpecularModifier.w + 0.5 );
	const bool dlHasRmaodB = ( dlFlags & 1u ) != 0u;
	const bool dlUseSsr = ( dlFlags & 2u ) != 0u;
	const bool dlHasRmaodA = ( dlFlags & 16u ) != 0u;
	const bool dlDiffBIsYCoCg = ( dlFlags & 32u ) != 0u;
	const bool dlDiffBIsLinearBC7 = ( dlFlags & 64u ) != 0u;
	const float dlByteParam = float( ( dlFlags >> 8u ) & 255u ) / 255.0;
	const uint dlDecalMode = ( dlFlags >> 16u ) & 3u;

	float2 bumpBUV = fragment.texcoord1.zw;
	float2 diffBUV = fragment.texcoord2.zw;
	if( pv.rpPSXDistortions.z > 0.0 )
	{
		bumpBUV /= fragment.texcoord0.z;
		diffBUV /= fragment.texcoord0.z;
	}

	float3 dlGeomN = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
	const float dlGeomLen2 = dot( dlGeomN, dlGeomN );
	dlGeomN = ( dlGeomLen2 > 1e-12 ) ? ( dlGeomN * rsqrt( dlGeomLen2 ) ) : float3( 0.0, 0.0, 1.0 );

	float dlProjMask = 1.0;
	if( dlIsDecal )
	{
		float2 decalUV;
		dlProjMask = DualLayerDecalProj( fragment.texcoord3.xyz, dlGeomN, pc.rpLayerBBumpMatrixS, pc.rpLayerBBumpMatrixT, pc.rpLayerBDiffuseMatrixS, pc.rpLayerBDiffuseMatrixT, decalUV );
		bumpBUV = decalUV;
		diffBUV = decalUV;
	}

	const float4 bumpMapB = t_Bump2.Sample( s_Material, bumpBUV );
	const float4 specMapBSRGB = t_Specular2.Sample( s_Material, diffBUV );
	const float4 diffRawB = t_Diffuse2.Sample( s_Material, diffBUV );
	const float3 diffuseMapB = dlDiffBIsLinearBC7 ? diffRawB.rgb : ( dlDiffBIsYCoCg ? sRGBToLinearRGB( ConvertYCoCgToRGB( diffRawB ) ) : sRGBToLinearRGB( diffRawB.rgb ) );
	const float alphaB = ( dlDiffBIsYCoCg || dlDiffBIsLinearBC7 ) ? 1.0 : diffRawB.a;
	const float3 localNormalB = DualLayerDecodeNormal( bumpMapB );

	float dlW = 0.0;
	if( dlIsDecal )
	{
		const float baseMask = dlProjMask * dlByteParam * alphaB;
		if( dlDecalMode == 1u )
		{
			dlW = saturate( baseMask );
		}
		else
		{
			const float hA = dlHasRmaodA ? specMapSRGB.a : 0.5;
			const float hB = dlHasRmaodB ? specMapBSRGB.a : dot( diffuseMapB, float3( 0.299, 0.587, 0.114 ) );
			const bool useH = dlHasRmaodA || dlHasRmaodB || ( dlDecalMode == 2u );
			dlW = DualLayerHeightWeight( hA, hB, baseMask, useH, dlSharpness, 0.0 );
		}
	}
	else
	{
		const float hA = dlHasRmaodA ? specMapSRGB.a : 0.5;
		const float hB = dlHasRmaodB ? specMapBSRGB.a : 0.5;
		dlW = DualLayerHeightWeight( hA, hB, fragment.texcoord3.w, dlHasRmaodA || dlHasRmaodB, dlSharpness, dlByteParam * 2.0 - 1.0 );
	}

	const bool dlNormalAOOnly = dlIsDecal && ( dlDecalMode == 1u );
	if( dlNormalAOOnly )
	{
		localNormal = DualLayerBlendNormalRNM( localNormal, localNormalB, dlW );
		bumpMap = float4( lerp( bumpMap.x, bumpMapB.x, dlW ), bumpMap.y, bumpMap.z, bumpMap.w );
	}
	else
	{
		localNormal = DualLayerBlendNormals( localNormal, localNormalB, dlW );
		bumpMap = lerp( bumpMap, bumpMapB, dlW );
	}
	llLocalNormal = localNormal;

	const float3 effDiffuseModifier = dlNormalAOOnly ? pc.rpDiffuseModifier.xyz : lerp( pc.rpDiffuseModifier.xyz, pc.rpLayerBDiffuseModifier.xyz, dlW );
	const float3 effSpecularModifier = dlNormalAOOnly ? pc.rpSpecularModifier.xyz : lerp( pc.rpSpecularModifier.xyz, pc.rpLayerBSpecularModifier.xyz, dlW );
#else
#define effDiffuseModifier pc.rpDiffuseModifier.xyz
#define effSpecularModifier pc.rpSpecularModifier.xyz
#endif

	// globalPosition, rpGlobalEyePos and the probe parms (rpWobbleSky*, rpTexGen0*) are relative
	// to the render origin (eye-centred world axes)
    float3 globalPosition = fragment.texcoord7.xyz;
    float3 globalView = normalize(pv.rpGlobalEyePos.xyz - globalPosition);

	// View-dependent normal contrast
	// ---- MS ( S-b2 BUMP ) ----
#if USE_LIGHTGRID
#if MS_LIVE
	const float vdContrastMin = 1.0 + ( 0.8 - 1.0 ) * pc.rpShading.w;
	const float vdContrastMax = 1.0 + ( 1.2 - 1.0 ) * pc.rpShading.w;
#elif !MS_DEF
    const float vdContrastMin = 0.8;
    const float vdContrastMax = 1.2;
#endif
#else
#if MS_LIVE
	const float vdContrastMin = 1.0 + ( 1.0 - 1.0 ) * pc.rpShading.w;
	const float vdContrastMax = 1.0 + ( 1.4 - 1.0 ) * pc.rpShading.w;
#elif !MS_DEF
    const float vdContrastMin = 1.0;
    const float vdContrastMax = 1.4;
#endif
#endif
	// ---- END MS ----
#if USE_TRANSLUCENT_PPR
	// WP-RR1 (C-03): two-sided normal-axis orientation (Doom 3 CW-front with FrontCounterClockwise=true + GLS_MIRROR_VIEW)
	const uint pprSurfFlags = uint( pcSurf.rpSurfLights.w + 0.5 );
	const bool pprTwoSided = ( pprSurfFlags & ( 1u << 15u ) ) != 0u;
	const bool pprIsMirror = ( pprSurfFlags & ( 1u << 16u ) ) != 0u;
	const bool pprFlipBack = pprTwoSided && ( pprIsMirror ? !isFrontFace : isFrontFace );
	if( pprFlipBack )
	{
		localNormal.z = -localNormal.z;
	}
#endif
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

	const float3 rawNg = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
	const float lenNg = length( rawNg );
	const float3 NgUnflipped = ( lenNg > 1e-6 ) ? ( rawNg / lenNg ) : globalNormal;
#if USE_TRANSLUCENT_PPR
	const float3 Ng = pprFlipBack ? -NgUnflipped : NgUnflipped;
#else
	const float3 Ng = NgUnflipped;
#endif

	// ---- MS ( T1 ) + TRACK J ( WP-J12 ) ----
#if MS_LIVE
	const uint shadingSwitches = uint( round( pc.rpShading.z ) );
	const bool t1On = ( shadingSwitches & 8u ) != 0u;
	const bool nvOn = ( shadingSwitches & 16u ) != 0u;
	const bool specAAOn = t1On || nvOn;
	float xSpecAdd = 0.0;
	[branch]
	if( t1On )
	{
		// the decoded tangent-space normal before the contrast plus geometric normal curvature, under the 0.18 cap
		xSpecAdd = min( SpecularAAKernel( llLocalNormal, pv.rpShadingTune.w ) + SpecularAAKernel( Ng, pv.rpShadingTune.w ), 0.18 );
	}
	// WP-J12b: the stretched pair's widening, wx along the tangent and wy along the bitangent, decided once per pixel for
	// the light loop ( the ambient and probe terms here stay round )
	bool nvStretched = false;
	float nvWideX = 0.0;
	float nvWideY = 0.0;
#if !defined(USE_NORMAL_FMT_RGB8)
	// WP-J12: the bumpiness the normal map's mip lost ( red, where the decode above leaves it free ), added to T1's in
	// GGX's alpha squared under the one cap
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
	// the owner's defaults of 2026-12-05; its strength in the lane the _ext arm reads, from the normal before the contrast plus
	// geometric normal curvature as there ): the same widening for the ambient terms and the light loop, with no switch read
	float xSpecAdd = min( SpecularAAKernel( llLocalNormal, pv.rpShadingTune.w ) + SpecularAAKernel( Ng, pv.rpShadingTune.w ), 0.18 );
#if !defined(USE_NORMAL_FMT_RGB8)
	xSpecAdd = min( xSpecAdd + NormalVarianceKernel( bumpMap.x ), 0.18 );
#endif
#endif
	// ---- END MS / TRACK J ----

	// Hoist all remaining implicit-derivative ops (screen-space SSAO sample, world-position ddx/ddy for
	// WorldSplatEvaluateWithGrad and receiver-plane shadow bias) BEFORE clip(woundClip) so Vulkan 1.2 OpKill
	// cannot corrupt helper-lane derivatives.
	const float2 screenTexCoord = fragment.position.xy * pv.rpWindowCoord.xy;
	const float4 ssaoSample = t_Ssao.Sample( s_LinearClamp, screenTexCoord );
	const float3 llDPdx = ddx( fragment.texcoord7.xyz );
	const float3 llDPdy = ddy( fragment.texcoord7.xyz );

#if MS_LIVE
	float woundBloodMask = 0.0;
	float woundBloodRoughness = 0.06;
	const float woundClip = WoundEvalFragment( fragment.woundPos0, fragment.woundPos1, asuint( pc.rpJointOffset.y ), s_Material, woundBloodMask, woundBloodRoughness );
	clip( woundClip );
#endif

	float3 reflectionVector = globalNormal * dot3( globalView, globalNormal );
	reflectionVector = normalize( ( reflectionVector * 2.0f ) - globalView );

#if 0
	// parallax box correction using portal area bounds
	float hitScale = 0.0;
	float3 bounds[2];
	bounds[0].x = pv.rpWobbleSkyX.x;
	bounds[0].y = pv.rpWobbleSkyX.y;
	bounds[0].z = pv.rpWobbleSkyX.z;

	bounds[1].x = pv.rpWobbleSkyY.x;
	bounds[1].y = pv.rpWobbleSkyY.y;
	bounds[1].z = pv.rpWobbleSkyY.z;

	// global fragment position
	float3 rayStart = fragment.texcoord7.xyz;

	// we can't start inside the box so move this outside and use the reverse path
	rayStart += reflectionVector * 10000.0;

	// only do a box <-> ray intersection test if we use a local cubemap
	if( ( pv.rpWobbleSkyX.w > 0.0 ) && AABBRayIntersection( bounds, rayStart, -reflectionVector, hitScale ) )
	{
		float3 hitPoint = rayStart - reflectionVector * hitScale;

		// pc.rpWobbleSkyZ is cubemap center
		reflectionVector = hitPoint - pv.rpWobbleSkyZ.xyz;
	}
#endif

	float vDotN = saturate( dot3( globalView, globalNormal ) );

	// ---- WP-BC7-SLOTS ( Stage 2 ): the material's slots, decoded once for the probe term and the light loop
	// ( material_slots.inc.hlsl ): diffuseSlot tint / wear on the albedo ( before the metallic split ), wear's roughness shift,
	// the retroreflective mask, the resolved metallic and the specSlot lobes' mask ( spec.g ) ----
#if MS_LIVE
	const uint specGMode = MatSlotSpecGMode( shadingSwitches );
	float3 slotBaseColor = diffuseMap;
	float wearRoughShift;
	float retroMask;
	MatSlotApplyDiffuse( shadingSwitches, pc.rpDiffuseSlotParms, YCoCG.a, slotBaseColor, wearRoughShift, retroMask );
	float slotMetallic = MatSlotResolveMetallic( shadingSwitches, pc.rpSpecGParms, specMapSRGB.g );
	float slotSpecGMask = specMapSRGB.g;
#if defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER
	// WP-DL1 func_decal: the slots are layer A's ( the material's ), faded where the decal covers it ( a normalAO decal leaves
	// A's material whole ); a DL0 blend draws no slot
	[branch]
	if( dlIsDecal )
	{
		if( !dlNormalAOOnly )
		{
			slotSpecGMask *= ( 1.0 - dlW );
			if( MatSlotDiffuseMode( shadingSwitches ) == MAT_SLOT_DIFFUSE_RETRO )
			{
				retroMask *= ( 1.0 - dlW );
			}
		}
	}
	else
	{
		slotBaseColor = diffuseMap;
		wearRoughShift = 0.0;
		retroMask = 1.0;
		slotMetallic = specMapSRGB.g;
		slotSpecGMask = 0.0;
	}
#endif
#endif
	// ---- END WP-BC7-SLOTS ----

#if defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER
	const float3 dielectricColor = _float3( 0.04 );
	// ---- WP-BC7-SLOTS: layer A is the material, with its slots ( a decal's; diffuseMap and spec.g on DL0 ) ----
#if MS_LIVE
	const float3 baseColorA = slotBaseColor;
	const float metallicA = slotMetallic;
	const float rawRoughnessA = saturate( ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w ) + wearRoughShift );
#else
	const float3 baseColorA = diffuseMap;
	const float metallicA = specMapSRGB.g;
	const float rawRoughnessA = ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w );
#endif
	// ---- END WP-BC7-SLOTS ----
	const float aoA = specMapSRGB.b;
	const float3 diffuseColorA = baseColorA * ( 1.0 - metallicA );
	const float3 specularColorA = lerp( dielectricColor, baseColorA, metallicA );

	const float metallicB = specMapBSRGB.g;
	const float rawRoughnessB = ApplyGlobalRoughnessScale( specMapBSRGB.r, pc.rpJointOffset.w );
	const float aoB = specMapBSRGB.b;
	const float3 diffuseColorB = diffuseMapB * ( 1.0 - metallicB );
	const float3 specularColorB = lerp( dielectricColor, diffuseMapB, metallicB );

	float metallic = dlNormalAOOnly ? metallicA : lerp( metallicA, metallicB, dlW );
	float dlRawRoughness = dlNormalAOOnly ? rawRoughnessA : lerp( rawRoughnessA, rawRoughnessB, dlW );
	float ao = dlNormalAOOnly ? lerp( aoA, min( aoA, aoB ), dlW ) : lerp( aoA, aoB, dlW );
	float3 diffuseColor = dlNormalAOOnly ? diffuseColorA : lerp( diffuseColorA, diffuseColorB, dlW );
	float3 specularColor = dlNormalAOOnly ? specularColorA : lerp( specularColorA, specularColorB, dlW );
	float3 dlDiffuseNoSpecular = dlNormalAOOnly ? baseColorA : lerp( baseColorA, diffuseMapB, dlW );
#if MS_LIVE
	const uint pbrStatusPacked = asuint( pc.rpJointOffset.z );
	[branch]
	if( pbrStatusPacked != 0u || woundBloodMask > 0.001 )
	{
		MatSlotApplyPbrStatus( pbrStatusPacked, dlDiffuseNoSpecular, metallic, dlRawRoughness );
		WoundApplyWetBlood( woundBloodMask, woundBloodRoughness, dlDiffuseNoSpecular, metallic, dlRawRoughness );
		diffuseColor = dlDiffuseNoSpecular * ( 1.0 - metallic );
		specularColor = lerp( dielectricColor, dlDiffuseNoSpecular, metallic );
	}
	float roughness = dlRawRoughness;
	float llRoughness = max( 0.045, dlRawRoughness );
	if( specAAOn )
	{
		roughness = ApplySpecularAA( roughness, xSpecAdd );
		llRoughness = ApplySpecularAA( llRoughness, xSpecAdd );
	}
#elif MS_DEF
	const float roughness = ApplySpecularAA( dlRawRoughness, xSpecAdd );
	const float llRoughness = ApplySpecularAA( max( 0.045, dlRawRoughness ), xSpecAdd );
#else
	const float roughness = dlRawRoughness;
	const float llRoughness = max( 0.045, dlRawRoughness );
#endif
	float glossiness = 1.0 - roughness;

	float3 kS = Fresnel_SchlickRoughness( specularColor, vDotN, roughness );
	float3 kD = ( float3( 1.0, 1.0, 1.0 ) - kS );
#else
#if MS_LIVE
	float metallic = slotMetallic;		// WP-BC7-SLOTS: scalar > spec.g ( specSlot metallic ) > 0
	float3 baseColor = slotBaseColor;	// WP-BC7-SLOTS: tint / wear before the split
	// WP-BC7-SLOTS + WP-RR1 (T1.8) + WP-RR10: global roughness scale, wear shift, runtime PBR status, flowmap floating sludge, and wet-blood rim before T1 / J12
	const float scaledTexRough = ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w );
	float roughness = saturate( scaledTexRough + wearRoughShift );
	float llRoughness = clamp( max( 0.045, scaledTexRough ) + wearRoughShift, 0.045, 1.0 );
	const uint pbrStatusPacked = asuint( pc.rpJointOffset.z );
	MatSlotApplyPbrStatus( pbrStatusPacked, baseColor, metallic, roughness );
	MatSlotApplyPbrStatusRoughness( pbrStatusPacked, llRoughness );
#if defined( USE_FLOWMAP ) && USE_FLOWMAP
	roughness = lerp( roughness, flowRes.sludgeRoughness, flowRes.floating );
	llRoughness = lerp( llRoughness, max( 0.045, flowRes.sludgeRoughness ), flowRes.floating );
	metallic = lerp( metallic, 0.0, flowRes.floating );
#endif
	WoundApplyWetBlood( woundBloodMask, woundBloodRoughness, baseColor, metallic, roughness );
	if( woundBloodMask > 0.001 )
	{
		llRoughness = lerp( llRoughness, max( 0.045, woundBloodRoughness ), woundBloodMask );
	}
	if( specAAOn )
	{
		roughness = ApplySpecularAA( roughness, xSpecAdd );
		llRoughness = ApplySpecularAA( llRoughness, xSpecAdd );
	}
#elif MS_DEF
	const float metallic = specMapSRGB.g;
	const float scaledTexRough = ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w );
	const float roughness = ApplySpecularAA( scaledTexRough, xSpecAdd );		// the _def rows: J12 on by ruling
	const float llRoughness = ApplySpecularAA( max( 0.045, scaledTexRough ), xSpecAdd );
	const float3 baseColor = diffuseMap;
#else
	const float metallic = specMapSRGB.g;
	const float scaledTexRough = ApplyGlobalRoughnessScale( specMapSRGB.r, pc.rpJointOffset.w );
	const float roughness = scaledTexRough;
	const float llRoughness = max( 0.045, scaledTexRough );
	const float3 baseColor = diffuseMap;
#endif
	// ---- END MS ----
	float glossiness = 1.0 - roughness;
	float ao = specMapSRGB.b;

	// the vast majority of real-world materials (anything not metal or gems) have F(0)
	// values in a very narrow range (~0.02 - 0.08)

	// approximate non-metals with linear RGB 0.04 which is 0.08 * 0.5 (default in UE4)
	const float3 dielectricColor = _float3( 0.04 );

	// derive diffuse and specular from albedo(m) base color

	float3 diffuseColor = baseColor * ( 1.0 - metallic );
	float3 specularColor = lerp( dielectricColor, baseColor, metallic );

	float3 kS = Fresnel_SchlickRoughness( specularColor, vDotN, roughness );
	float3 kD = ( float3( 1.0, 1.0, 1.0 ) - kS );

#endif // USE_DUAL_LAYER

	// ---- WP-RR11: sparse world-space splat atlas evaluation (0 cost when rpShading.z bit 15 is 0) ----
#if MS_LIVE && !USE_TRANSLUCENT
	float3 worldSplatEmissive = float3( 0.0, 0.0, 0.0 );
	[branch]
	if( ( shadingSwitches & 32768u ) != 0u )
	{
		WorldSplatSample ws;
		if( WorldSplatEvaluateWithGrad( globalPosition, llDPdx, llDPdy, Ng, globalNormal, globalView, true, s_LinearClamp, s_Material, ws ) )
		{
			worldSplatEmissive = ws.emissive;

			globalNormal = ws.normalWS;
			reflectionVector = normalize( globalNormal * ( 2.0 * dot3( globalView, globalNormal ) ) - globalView );
			vDotN = saturate( dot3( globalView, globalNormal ) );

			// Transform perturbed world normal back to tangent space for clustered direct lights
			const float3 wsT = float3( fragment.texcoord4.x, fragment.texcoord5.x, fragment.texcoord6.x );
			const float3 wsB = float3( fragment.texcoord4.y, fragment.texcoord5.y, fragment.texcoord6.y );
			const float3 wsN = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
			const float3 splatTS = float3( dot( globalNormal, wsT ), dot( globalNormal, wsB ), dot( globalNormal, wsN ) );
			const float splatTSLen2 = dot( splatTS, splatTS );
			if( splatTSLen2 > 1e-12 )
			{
				llLocalNormal = splatTS * rsqrt( splatTSLen2 );
			}

			roughness = lerp( roughness, ws.roughness, ws.thickness );
			llRoughness = lerp( llRoughness, max( 0.045, ws.roughness ), ws.thickness );
			glossiness = 1.0 - roughness;
			metallic = lerp( metallic, 0.0, ws.thickness );
#if defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER
			dlDiffuseNoSpecular = lerp( dlDiffuseNoSpecular, ws.albedo, ws.thickness );
			diffuseColor = lerp( diffuseColor, ws.albedo, ws.thickness );
			specularColor = lerp( specularColor, dielectricColor, ws.thickness );
#else
			baseColor = lerp( baseColor, ws.albedo, ws.thickness );
			diffuseColor = baseColor * ( 1.0 - metallic );
			specularColor = lerp( dielectricColor, baseColor, metallic );
#endif
			kS = Fresnel_SchlickRoughness( specularColor, vDotN, roughness );
			kD = float3( 1.0, 1.0, 1.0 ) - kS;
		}
	}
#endif
	// ---- END WP-RR11 ----

	//diffuseColor = float3( 1.0, 1.0, 1.0 );
	//diffuseColor = float3( 0.0, 0.0, 0.0 );

	// ---- WP-R1 / WP-R2 / WP-R6: ambientFlags & GTAO bent-normal decode ( bit 256 gates RGBA8 .a=AO, .rgb=Nb ) ----
	const uint ambientFlags = ( uint )( pv.rpWobbleSkyY.w + 0.5 );
	const float ssaoScalar = ( ( ambientFlags & 256u ) != 0u ) ? ssaoSample.a : ssaoSample.r;
	const float matAO = ao;
	ao = min( ao, ssaoScalar );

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
#if USE_LIGHTGRID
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
	float2 normalizedOctCoordZeroOne = ( normalizedOctCoord + float2( 1.0, 1.0 ) ) * 0.5;

// lightgrid atlas

	//float3 lightGridOrigin = float3( -192.0, -128.0, 0 );
	//float3 lightGridSize = float3( 64.0, 64.0, 128.0 );
	//int3 lightGridBounds = int3( 7, 7, 3 );

	// grid origin relative to the render origin (eye-centred world axes); size and counts are not positions
	float3 lightGridOrigin = pv.rpGlobalLightOrigin.xyz;
	float3 lightGridSize = pv.rpJitterTexScale.xyz;
	int3 lightGridBounds = int3( pv.rpJitterTexOffset.x, pv.rpJitterTexOffset.y, pv.rpJitterTexOffset.z );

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
		float2 octCoordNormalizedToTextureDimensions = ( normalizedOctCoordZeroOne + atlasOffset ) * pv.rpScreenCorrectionFactor.w;

		float2 probeTopLeftPosition;
		probeTopLeftPosition.x = ( gridCoord2[0] * gridStep[0] + gridCoord2[2] * gridStep[1] ) * pv.rpScreenCorrectionFactor.z + pv.rpScreenCorrectionFactor.z * 0.5;
		probeTopLeftPosition.y = ( gridCoord2[1] ) * pv.rpScreenCorrectionFactor.z + pv.rpScreenCorrectionFactor.z * 0.5;

		float2 normalizedProbeTopLeftPosition = probeTopLeftPosition * pv.rpCascadeDistances.zw;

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
#else
    // Matches the bake's normalization: it stored shEvaluateDiffuse(...) / PI
	// (RenderWorld_envprobes), so divide by PI here too or be PI x too bright.
    float3 sh[9];
	[unroll]
    for (int i = 0; i < 9; i++)
    {
        sh[i] = pv.rpSHIrradiance[i].rgb;
    }
    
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
#endif
    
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
        float multiScatterEnergy = max(1.0 - singleScatterEnergy, 0.0);
        float3 averageFresnel = specularColor + (1.0 - specularColor) * (1.0 / 21.0);
        float3 multiScatterSpec = singleScatterSpec * averageFresnel / max(1.0 - multiScatterEnergy * averageFresnel, 1e-4);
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
	float3 diffuseLight = ( diffuseEnergy * irradiance * diffuseColor ) * diffuseAO * ( effDiffuseModifier * 1.0 );
	// ---- END TRACK J ----
	// ---- WP-BC7-SLOTS ( Stage 2 ): the specSlot layers on the probe term ( a lit translucent clears its ambient term below ).
	// sheen: the base diffuse under the layer plus the layer's albedo under the same irradiance, AO and modifier ( the units of
	// diffuseLight, which lightColor and the vertex colour scale at the end ). clearcoat: ( 1 - coat F( N.V ) ) on the diffuse
	// and on the base's specular weight, which the probe, the SSR tap and WP-RETRO's tap all take ----
#if MS_LIVE && !USE_TRANSLUCENT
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
					   + MatSlotEvalSheenIBL( sheenColor, sheenRough, sheenMask, vDotN, irradiance ) * ao * effDiffuseModifier;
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
		retroMask );	// WP-BC7-SLOTS: diffuseSlot retroreflective's mask ( 1 otherwise )
	const bool retroFull = retroOn && ( retroWeight >= 0.995 );
	// ---- END WP-RETRO ----
	#define MS_REFL_RAY reflRay
#else
	#define MS_REFL_RAY reflectionVector
#endif
	// ---- END MS ----
    float3 reflDir = MS_REFL_RAY;
    float reflOcclusion = 1.0;
    float3 blend = pv.rpLocalLightOrigin.xyz; // barycentric weights from the frontend
    float3 dir1 = MS_REFL_RAY;
    float3 dir2 = MS_REFL_RAY;
    float3 dir3 = MS_REFL_RAY;
	const float baseMip = mip;

	// ---- TRACK K ( K5b, form G ): where the resolved reflection covers the pixel whole ( coverage 1 ) the probe's share is 0:
	// its parallax march, the probes' visibility and the three cube taps are skipped. The same arithmetic where it runs ----
	const bool probesActive = ( pv.rpWobbleSkyX.w > 0.0 );
	const float probeFarDist = probesActive ? length( pv.rpWobbleSkyY.xyz - pv.rpWobbleSkyZ.xyz ) : 0.0;
	// ---- WP-R1 / WP-R2 ( Wave 1B ): the specular gates hoisted above the march, so Stage A can price the probe before it is fetched ----
	float irradianceLum = dot( irradiance, float3( 0.2126, 0.7152, 0.0722 ) );
#if USE_LIGHTGRID
	float specVisibility = 1.0;
	[branch]
	if( ( ambientFlags & 4u ) == 0u )
	{
		const float specGateThreshold = 0.005;
		const float specGate = smoothstep( 0.0, specGateThreshold, irradianceLum );
		specVisibility = lerp( specGate, 1.0, metallic );
		[branch]
		if( ( ambientFlags & 1u ) != 0u )	// TRACK J ( WP-J35 ): D2 as built, while J35 is off
		{
			float3 probeSh[9];
			[unroll]
			for( int shIdx = 0; shIdx < 9; shIdx++ )
			{
				probeSh[shIdx] = pv.rpSHIrradiance[shIdx].rgb;
			}
			float3 probeIrradiance = max( shEvaluateDiffuseL2RGB( probeSh, globalNormal ) / 3.14159265, 0.0 );
			float probeIrrLum = dot( probeIrradiance, float3( 0.2126, 0.7152, 0.0722 ) );
			if( probeIrrLum > 0.0 && irradianceLum > 0.0 )
			{
				float probeNormRatio = saturate( irradianceLum / max( probeIrrLum, 1e-4 ) );
				specVisibility = min( specVisibility, probeNormRatio );
			}
		}
	}
#else
	const float specGateThreshold = 0.005;
	const float specGate = smoothstep( 0.0, specGateThreshold, irradianceLum );
	float specVisibility = lerp( specGate, 1.0, metallic );
#endif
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
	// ---- WP-BC7-SLOTS: the clearcoat's fade and specular AO: the forward ray's fade ( before WP-RETRO's full-weight override
	// below ) and Lagarde's AO at the coat's roughness from the material and screen AO ----
#if MS_LIVE && !USE_TRANSLUCENT
	const float coatHoriz = float( horiz );
	const float coatSpecAO = ( coatMask > 0.0 ) ? ComputeSpecularAO( vDotN, ao, coatRough ) : 0.0;
#endif
	// ---- END WP-BC7-SLOTS ----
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
	// ---- WP-R1 ( Wave 1B ): the probe early-cull controls ( rpWobbleSkyZ.w and ambientFlags ) ----
	const float probeCullThresh = pv.rpWobbleSkyZ.w;
	const bool probeCullOn = ( probeCullThresh > 0.0 ) && ( ( ambientFlags & 8u ) == 0u );
	const bool roughMarchCap = ( ( ambientFlags & 32u ) != 0u );
#if USE_SSR
#if defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER
	const float4 ssrTap = dlUseSsr ? SsrTapLoad( fragment.position.xy ) : float4( 0.0, 0.0, 0.0, 0.0 );
#elif defined( USE_FLOWMAP ) && USE_FLOWMAP
	// Attenuate SSR hit confidence on floating sludge so it transitions to rough dielectric IBL specular
	// instead of zeroing all indirect specular below.
	const float4 ssrTapRaw = flowUseSsr ? SsrTapLoad( fragment.position.xy ) : float4( 0.0, 0.0, 0.0, 0.0 );
	const float4 ssrTap = float4( ssrTapRaw.rgb, ssrTapRaw.a * ( 1.0 - flowRes.floating ) );
#elif defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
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
#if USE_LIGHTGRID
	[branch]
	if( ( ambientFlags & 4u ) != 0u )
	{
		J35_EvalProbeLuminances( globalNormal, blend, j35E, j35EBlendRaw );
		if( probeCullOn )
		{
			j35Upper = J35_ProbeReflectionGuardUpperBound( irradianceLum, j35E, j35EBlendRaw, blend, ( ambientFlags & 1u ) != 0u );
		}
	}
#endif
#if MS_LIVE
	const float probeCullSpecAO = retroBlend ? max( specAO, retroSpecAO ) : specAO;
#else
	const float probeCullSpecAO = specAO;
#endif
	// WP-RR1 (R-03 / RR-D1): unified 1x physical reflection calibration (strips redundant r_lightScale from SSR/IBL; keeps direct lights untouched)
	const bool ssrWeightFixOn = ( ambientFlags & 1024u ) != 0u;
	const float iblSpecScale = max( pv.rpAmbientColor.w, 0.0 );
	const float3 ssrHitSpecMod = ssrWeightFixOn ? ( effSpecularModifier * pv.rpForwardView.z ) : effSpecularModifier;
	const float3 iblSpecMod = ssrWeightFixOn ? ( effSpecularModifier * ( pv.rpForwardView.z * iblSpecScale ) ) : effSpecularModifier;

	float3 maxProbeW_A = specularScatterMat * iblSpecMod * probeHorizShare * fragment.color.rgb * ( specVisibility * j35Upper * probeCullSpecAO );
#if MS_LIVE && !USE_TRANSLUCENT
	// WP-BC7-SLOTS: the clearcoat's probe weight prices the probe too ( a glossy coat over a rough or dark base )
	maxProbeW_A += iblSpecMod * fragment.color.rgb * ( coatMask * coatFresnel * coatSpecAO * coatHoriz * probeShare * specVisibility * j35Upper );
#endif
	const bool passStageA = !probeCullOn || ( max( maxProbeW_A.r, max( maxProbeW_A.g, maxProbeW_A.b ) ) > probeCullThresh );
	// ---- Stage B: the probes' visibility, the exact guard, then the march and the three taps ----
	[branch]
	if( passStageA && probesActive && needProbeSample )
	{
		float v1 = ( pv.rpTexGen0S.w > 0.0 ) ? ProbeVisibility( t_DepthCubeMap, s_LinearClamp, fragment.texcoord7.xyz, pv.rpTexGen0S.xyz, probeFarDist ) : 1.0;
		float v2 = ( pv.rpTexGen0T.w > 0.0 ) ? ProbeVisibility( t_DepthCubeMap2, s_LinearClamp, fragment.texcoord7.xyz, pv.rpTexGen0T.xyz, probeFarDist ) : 1.0;
		float v3 = ( pv.rpTexGen0Q.w > 0.0 ) ? ProbeVisibility( t_DepthCubeMap3, s_LinearClamp, fragment.texcoord7.xyz, pv.rpTexGen0Q.xyz, probeFarDist ) : 1.0;
		float3 w = blend * float3( v1, v2, v3 );
		float s = w.x + w.y + w.z;
		blend = lerp( blend, w / max( s, 1e-4 ), smoothstep( 0.005, 0.05, s ) );
	}
#if USE_LIGHTGRID
	[branch]
	if( passStageA && ( ambientFlags & 4u ) != 0u )
	{
		specVisibility *= J35_ProbeReflectionGuardFromE( irradianceLum, j35E, j35EBlendRaw, blend, pv.rpLocalLightOrigin.xyz, ( ambientFlags & 1u ) != 0u, j35RawRatio );
	}
#endif
	float3 maxProbeW_B = specularScatterMat * iblSpecMod * probeHorizShare * fragment.color.rgb * ( specVisibility * probeCullSpecAO );
#if MS_LIVE && !USE_TRANSLUCENT
	maxProbeW_B += iblSpecMod * fragment.color.rgb * ( coatMask * coatFresnel * coatSpecAO * coatHoriz * probeShare * specVisibility );
#endif
	const bool passStageB = passStageA && ( !probeCullOn || ( max( maxProbeW_B.r, max( maxProbeW_B.g, maxProbeW_B.b ) ) > probeCullThresh ) );
	float3 radiance = float3( 0.0, 0.0, 0.0 );
	float3 probeHitPosForFog = fragment.texcoord7.xyz + probeReflRay * probeFarDist;
#if MS_LIVE && !USE_TRANSLUCENT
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
			// WP-BC7-SLOTS: a clearcoat marches at the glossier of the two lobes' blend, so the coat's tap finds the hit too
#if MS_LIVE && !USE_TRANSLUCENT
			const float marchRough = ( coatMask > 0.01 ) ? min( roughness, lerp( roughness, coatRough, coatMask ) ) : roughness;
#else
			const float marchRough = roughness;
#endif
			// march the depth cube from its capture origin (rpTexGen0S); the box only sizes the march
			reflDir = ParallaxCorrectAndOcclude( t_DepthCubeMap, s_LinearClamp, fragment.texcoord7.xyz, probeReflRay, pv.rpTexGen0S.xyz, probeFarDist, marchRough, roughMarchCap, pv.rpShadingTune.z, reflOcclusion, reflHitDist );
			// distant reflected geometry blurs with roughness (optional)
			mip = min( MAX_REFLECTION_LOD, baseMip + roughness * saturate( reflHitDist / max( probeFarDist, 1e-4 ) ) * 2.0 );
			// the march walked along the reflection ray from the fragment, so hitPos sits on that ray; re-project it into each probe
			float3 hitPos = fragment.texcoord7.xyz + probeReflRay * reflHitDist;
			probeHitPosForFog = hitPos;
#undef MS_REFL_RAY
			dir1 = ( pv.rpTexGen0S.w > 0.0 ) ? normalize( hitPos - pv.rpTexGen0S.xyz ) : reflDir;
			dir2 = ( pv.rpTexGen0T.w > 0.0 ) ? normalize( hitPos - pv.rpTexGen0T.xyz ) : reflDir;
			dir3 = ( pv.rpTexGen0Q.w > 0.0 ) ? normalize( hitPos - pv.rpTexGen0Q.xyz ) : reflDir;
		}
		radiance = t_RadianceCubeMap1.SampleLevel( s_LinearClamp, dir1, mip ).rgb * blend.x;
		radiance += t_RadianceCubeMap2.SampleLevel( s_LinearClamp, dir2, mip ).rgb * blend.y;
		radiance += t_RadianceCubeMap3.SampleLevel( s_LinearClamp, dir3, mip ).rgb * blend.z;
#if MS_LIVE && !USE_TRANSLUCENT
		// ---- WP-BC7-SLOTS: the clearcoat's tap at its own mip along the unbent forward ray: the march's hit ( its three
		// reprojected directions and occlusion ) where the march walked that very ray ( no A2 bend, no full-weight retro ray,
		// no R6 steer ), else the ray itself, unmarched ----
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

	// ---- WP-RETRO ( Wave 1A ): a blended material: the involutory ray's own parallax-corrected probe tap ( a
	// full-weight draw took its own through the chain above ); the forward tap stays exactly as it is ----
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
			const float3 rDir = ParallaxCorrectAndOcclude( t_DepthCubeMap, s_LinearClamp, fragment.texcoord7.xyz, retroRay, pv.rpTexGen0S.xyz, probeFarDist, roughness, roughMarchCap, pv.rpShadingTune.z, retroOcclusion, retroHitDist );
			retroMip = min( MAX_REFLECTION_LOD, baseMip + roughness * saturate( retroHitDist / max( probeFarDist, 1e-4 ) ) * 2.0 );
			const float3 retroHitPos = fragment.texcoord7.xyz + retroRay * retroHitDist;
			rDir1 = ( pv.rpTexGen0S.w > 0.0 ) ? normalize( retroHitPos - pv.rpTexGen0S.xyz ) : rDir;
			rDir2 = ( pv.rpTexGen0T.w > 0.0 ) ? normalize( retroHitPos - pv.rpTexGen0T.xyz ) : rDir;
			rDir3 = ( pv.rpTexGen0Q.w > 0.0 ) ? normalize( retroHitPos - pv.rpTexGen0Q.xyz ) : rDir;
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
	// ( probe x occlusion for track K's WP-K5 ), weighted here by specularScatter * specAO * iblSpecMod; specularLight
	// is the whole probe reflection, and the fade horiz multiplies it below
	float3 specularLight = radiance * specularScatterMat * specAO * specVisibility * reflOcclusion * iblSpecMod;
	// ---- WP-BC7-SLOTS: the clearcoat's probe term, split as the base's for the SSR tap: its weight ( mask x Fresnel x the
	// modifier x its own fade ) over its occluded radiance ( specVisibility with WP-J35's guard, the march's occlusion where it
	// rode the march, the coat's specular AO ). Added after WP-RETRO's blend, which is the base lobe's alone ----
#if MS_LIVE && !USE_TRANSLUCENT
	const float3 coatHitWeight = ( coatMask * coatFresnel * coatHoriz ) * ssrHitSpecMod;
	const float3 coatIblWeight = ( coatMask * coatFresnel * coatHoriz ) * iblSpecMod;
	float3 coatProbeOccluded = coatRadiance * ( specVisibility * coatOcclusion * coatSpecAO );
#endif
	// ---- END WP-BC7-SLOTS ----

	//float3 lightColor = sRGBToLinearRGB( pc.rpAmbientColor.rgb );
	float3 lightColor = ( pv.rpAmbientColor.rgb );

	//result.color.rgb = diffuseLight;
	//result.color.rgb = diffuseLight * lightColor;
	//result.color.rgb = specularLight;
	// ---- TRACK K ( WP-K5 ): a tagged surface in a view that traces: the bounded weight over the reflection and the probe's
	// uncovered share ( ssr_tap.inc.hlsl ); untagged draws compile the line below, as today ----
#if USE_SSR
#if USE_DUAL_LAYER
	const bool ssrProbeFogActive = dlUseSsr;
#elif defined( USE_FLOWMAP ) && USE_FLOWMAP
	const bool ssrProbeFogActive = flowUseSsr;
#elif defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
	const bool ssrProbeFogActive = slotUseSsr;
#else
	const bool ssrProbeFogActive = true;
#endif
	float3 ssrProbeOccluded = radiance * specVisibility * reflOcclusion * specAO;
	[branch]
	if( ssrProbeFogActive && passStageB && ssrProbeShare && probesActive && froxelFogParms.boundsParms.w > 0.0 && froxelFogParms.fogParms.y == 0.0 )
	{
		float3 probeFogIn = float3( 0.0, 0.0, 0.0 );
		float probeFogT = 1.0;
		FroxelMarchReflectedSegment( t_FroxelResolved, fragment.texcoord7.xyz, probeHitPosForFog, 4, probeFogIn, probeFogT );
		ssrProbeOccluded = ssrProbeOccluded * probeFogT + probeFogIn * specAO;
#if MS_LIVE && !USE_TRANSLUCENT
		if( coatMask > 0.001 )
		{
			coatProbeOccluded = coatProbeOccluded * probeFogT + probeFogIn * coatSpecAO;
		}
#endif
	}
	const float3 ssrBaseHitW = specularScatterMat * ssrHitSpecMod * horiz * fragment.color.rgb;
	const float3 ssrBaseMissW = ssrWeightFixOn
		? ( specularScatterMat * iblSpecMod * horiz * fragment.color.rgb )
		: min( ssrBaseHitW, float3( SSR_WEIGHT_BOUND, SSR_WEIGHT_BOUND, SSR_WEIGHT_BOUND ) );
#if USE_DUAL_LAYER
	float3 ssrSpec = dlUseSsr
		? SsrTapSpecularFrom( ssrTap, ssrBaseHitW, ssrBaseMissW, ssrProbeOccluded )
		: ( specularLight * horiz * fragment.color.rgb );
#elif defined( USE_FLOWMAP ) && USE_FLOWMAP
	float3 ssrSpec = flowUseSsr
		? SsrTapSpecularFrom( ssrTap, ssrBaseHitW, ssrBaseMissW, ssrProbeOccluded )
		: ( specularLight * horiz * fragment.color.rgb );
#elif defined( USE_SLOT_MODE ) && USE_SLOT_MODE > 0
	float3 ssrSpec = slotUseSsr
		? SsrTapSpecularFrom( ssrTap, ssrBaseHitW, ssrBaseMissW, ssrProbeOccluded )
		: ( specularLight * horiz * fragment.color.rgb );
#else
	float3 ssrSpec = SsrTapSpecularFrom( ssrTap, ssrBaseHitW, ssrBaseMissW, ssrProbeOccluded );
#endif
	#if MS_LIVE
	[branch]
	if( retroBlend )
	{
		const float3 specRetro = retroRadiance * specularScatterMat * retroSpecAO * specVisibility * retroOcclusion * iblSpecMod * fragment.color.rgb;
		ssrSpec = lerp( ssrSpec, specRetro * retroHoriz * retroAtten, retroWeight );
	}
	#endif
#if MS_LIVE && !USE_TRANSLUCENT
	// WP-BC7-SLOTS: gate clearcoat SSR tap on ssrProbeFogActive (active SSR), avoiding SsrTapSpecularFrom's 0.9 weight
	// clamp on non-SSR _xslot / _xpom / forward_dual surfaces
	[branch]
	if( coatMask > 0.001 )
	{
		const float3 coatHitW = coatHitWeight * fragment.color.rgb;
		const float3 coatMissW = ssrWeightFixOn
			? ( coatIblWeight * fragment.color.rgb )
			: min( coatHitW, float3( SSR_WEIGHT_BOUND, SSR_WEIGHT_BOUND, SSR_WEIGHT_BOUND ) );
		ssrSpec += ssrProbeFogActive
			? SsrTapSpecularFrom( ssrTap, coatHitW, coatMissW, coatProbeOccluded )
			: ( ( coatIblWeight * coatProbeOccluded ) * fragment.color.rgb );
	}
#endif
	result.color.rgb = diffuseLight * lightColor * fragment.color.rgb + ssrSpec;
#else
	// ---- WP-RETRO ( Wave 1A ): a blended material: forward and involutory taps, each with its own horizon fade
	// ( a full-weight draw already rides its own through specularLight and horiz above ) ----
	#if MS_LIVE
	[branch]
	if( retroBlend )
	{
		const float3 specRetro = retroRadiance * specularScatterMat * retroSpecAO * specVisibility * retroOcclusion * iblSpecMod;
		result.color.rgb = ( diffuseLight * lightColor + lerp( specularLight * horiz, specRetro * retroHoriz * retroAtten, retroWeight ) ) * fragment.color.rgb;
	}
	else
	#endif
	{
		result.color.rgb = (diffuseLight * lightColor + specularLight * horiz) * fragment.color.rgb;
	}
	// ---- END WP-RETRO ----
#if MS_LIVE && !USE_TRANSLUCENT
	// WP-BC7-SLOTS: the coat's probe term ( its own fade inside coatIblWeight; no lightColor, as the base's specular )
	[branch]
	if( coatMask > 0.001 )
	{
		result.color.rgb += ( coatIblWeight * coatProbeOccluded ) * fragment.color.rgb;
	}
#endif
#endif
	// ---- TRACK K end ----
	//result.color.rgb = localNormal.xyz * 0.5 + 0.5;
	//result.color.rgb = float3( ao );
	result.color.w = fragment.color.a;
	// ---- TRACK J ( WP-J35 ): r_probeReflectionDim 2, the debug view: the unclamped ratio in r, g and b, ( 0, 0, 1 ) where the
	// guard has no data, and no listed light added ----
#if USE_LIGHTGRID
	[branch]
	if( ( ambientFlags & 8u ) != 0u )
	{
		result.color.rgb = ( j35RawRatio >= 0.0 ) ? float3( j35RawRatio, j35RawRatio, j35RawRatio ) : float3( 0.0, 0.0, 1.0 );
		return;
	}
#endif
	// ---- END TRACK J ----
#if MS_LIVE && !USE_TRANSLUCENT
	// Fold world-splat emissive before the Forward+ light loop so its 3 VGPRs do not cross LL_AccumulateLights.
	result.color.rgb += worldSplatEmissive;
#endif
#if USE_TRANSLUCENT
	// F4 ( D50, C6 ): a lit translucent adds its listed lights alone over what lies behind it ( ONE, ONE ): no ambient,
	// IBL or SSAO term, and the target's alpha stays as it is ( a legacy interaction adds 1 per light there, which no
	// pass of the engine reads: F2's review O2-4 )
	result.color = float4( 0.0, 0.0, 0.0, 0.0 );
#endif
#if defined( USE_SSS ) && USE_SSS
	uint sssProfileId = 0u;
	bool sssHasRmaod = false;
	uint sssDebugMode = 0u;
	SssDecodeMeta( uint( pcSurf.rpSurfLights.w + 0.5 ), sssProfileId, sssHasRmaod, sssDebugMode );
	if( sssDebugMode >= 1u )
	{
		result.color.rgb = float3( 0.0, 0.0, 0.0 );
	}
#endif

	// ---- track F ( F2 ): the surface's listed lights, after the ambient term. rpSurfLights says which ----
	const uint llFirst = uint( pcSurf.rpSurfLights.x );			// the first pool word, the run length, the path
	const uint llCount = uint( pcSurf.rpSurfLights.y );
	const uint llPath = uint( pcSurf.rpSurfLights.z );
	const uint2 llPixel = uint2( max( fragment.position.xy - pv.rpForwardView.xy, float2( 0.0, 0.0 ) ) );	// the tiles count from the view's corner
	const float llViewZ = fragment.texcoord7.w;					// the linear view depth from the vertex stage ( D54 )
	LL_SURFACE llSurface;
	llSurface.position = fragment.texcoord7.xyz;
	llSurface.dPdx = llDPdx;
	llSurface.dPdy = llDPdy;
	// the vertex frame: texcoord4, 5 and 6 hold its x, y and z components ( tangent, bitangent, normal in .x, .y, .z )
	llSurface.tangent = float3( fragment.texcoord4.x, fragment.texcoord5.x, fragment.texcoord6.x );
	llSurface.bitangent = float3( fragment.texcoord4.y, fragment.texcoord5.y, fragment.texcoord6.y );
	llSurface.normal = float3( fragment.texcoord4.z, fragment.texcoord5.z, fragment.texcoord6.z );
	// the view vector: taken into the frame per vertex ( texcoord8 ), unnormalized ( row 221 ), normalised again per
	// pixel, as the legacy interaction stages do; and the position in the frame ( texcoord9 )
	llSurface.positionTS = fragment.texcoord9.xyz;
	llSurface.viewTS = normalize( fragment.texcoord8.xyz );
#if USE_TRANSLUCENT_PPR
	if( pprFlipBack )
	{
		llSurface.normal = -llSurface.normal;
		llSurface.viewTS.z = -llSurface.viewTS.z;
	}
#endif
	// the two bodies' contrast: 0.8 head-on to 1.2 ( interaction.ps.hlsl ) or to 1.0 ( interactionSM.ps.hlsl ) at
	// grazing, against the vertex normal
	const float llGrazing = 1.0 - saturate( llSurface.viewTS.z );
	float3 llNormal = llLocalNormal;
	// ---- MS ( S-b2 BUMP ) ----
#if MS_DEF
	// the _def rows ( the owner's defaults of 2026-12-05 ): r_normalContrastScale 0, a flat contrast of 1 on both bodies: one
	// normal, normalised as the _ext arm normalises its two at 0
	llSurface.nPlain = normalize( llNormal );
#if !LL_COMPACT_SURFACE
	llSurface.nShadowed = llSurface.nPlain;
#endif
#else
#if MS_LIVE
	llNormal.xy *= lerp( 1.0 + ( 0.8 - 1.0 ) * pc.rpShading.w, 1.0 + ( 1.2 - 1.0 ) * pc.rpShading.w, llGrazing );
#else
	llNormal.xy *= lerp( 0.8, 1.2, llGrazing );
#endif
	llSurface.nPlain = normalize( llNormal );
	llNormal = llLocalNormal;
#if MS_LIVE
	llNormal.xy *= lerp( 1.0 + ( 0.8 - 1.0 ) * pc.rpShading.w, 1.0 + ( 1.0 - 1.0 ) * pc.rpShading.w, llGrazing );
#else
	llNormal.xy *= lerp( 0.8, 1.0, llGrazing );
#endif
	llSurface.nShadowed = normalize( llNormal );
#endif
	// ---- END MS ----
#if !LL_COMPACT_SURFACE
	llSurface.vdotNPlain = clamp( dot( llSurface.viewTS, llSurface.nPlain ), 0.0, 1.0 );
	llSurface.vdotNShadowed = clamp( dot( llSurface.viewTS, llSurface.nShadowed ), 0.0, 1.0 );
#endif
	// the interaction shaders' material ( their roughness is not the ambient term's: the 0.045 floor; llRoughness formed above )
	const float llRR = llRoughness * llRoughness;
	const float llRrrr = llRR * llRR;
#if LL_COMPACT_SURFACE
	llSurface.roughness = llRoughness;
#else
	llSurface.rr = llRR;
#endif
	llSurface.microCone = 0.0;
	[branch]
	if( pv.rpPSXDistortions.w > 0.0 )
	{
#if defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER
		llSurface.microCone = LK_MicroShadowCone( matAO, llRrrr );
#else
		llSurface.microCone = LK_MicroShadowCone( specMapSRGB.b, llRrrr );
#endif
	}
#if defined( USE_DUAL_LAYER ) && USE_DUAL_LAYER
	llSurface.diffuseColor = diffuseColor;
	llSurface.diffuseNoSpecular = dlDiffuseNoSpecular;
	llSurface.specularColor = specularColor;
#else
#if MS_LIVE
	// WP-BC7-SLOTS: the probe term's material, decoded once ( tinted / worn albedo, resolved metallic ); a nospecular light
	// takes the unsplit albedo
	llSurface.diffuseColor = diffuseColor;
	llSurface.diffuseNoSpecular = baseColor;
	llSurface.specularColor = specularColor;
#elif LL_COMPACT_SURFACE
	llSurface.diffuseNoSpecular = diffuseMap;
	llSurface.metallic = specMapSRGB.g;
#else
	const float llMetallic = specMapSRGB.g;
	llSurface.diffuseColor = diffuseMap * ( 1.0 - llMetallic );
	llSurface.diffuseNoSpecular = diffuseMap;
	llSurface.specularColor = lerp( _float3( 0.04 ), diffuseMap, llMetallic );
#endif
#endif // USE_DUAL_LAYER
	// ---- WP-R2 ( Wave 1B ): the Chan diffuse precompute for the forward light loop ( BRDF.inc.hlsl ); formed once a pixel, only when the model is Chan ----
#if MS_LIVE
	llSurface.chanT = 0.0;
	llSurface.chanFbScale = 0.0;
	llSurface.chanFbExp = -8.9;
	[branch]
	if( int( pc.rpShading.x + 0.5 ) == 3 )
	{
		const ChanDiffusePrecomp chanP = ChanDiffusePrecompute( sqrt( llSurface.rr ) );
		llSurface.chanT = chanP.t;
		llSurface.chanFbScale = chanP.fbScale;
		llSurface.chanFbExp = chanP.fbExp;
	}
#endif
	// ---- END WP-R2 ----
	// ---- TRACK J ( WP-J12b ) ----
#if MS_LIVE
	// the stretched pair of GGX alphas for every light of the loop, before A2's, faded in from the round alpha ( fix F1, F2 );
	// an equal pair ( 0, 0, or both the round alpha ) is the round path
	llSurface.nvAlphaX = 0.0;
	llSurface.nvAlphaY = 0.0;
	if( nvStretched )
	{
		NormalVarianceAlphas( llRrrr, xSpecAdd, nvWideX, nvWideY, llSurface.nvAlphaX, llSurface.nvAlphaY );
	}
#endif
	// ---- END TRACK J ----
	// ---- MS ( S1, A2; review fix ) ----
	// S1's roughness and A2's frame are formed per light in LL_EvaluateRecord, inside their branches
	// ---- END MS ----
	// ---- MS ( S-a F3 ) ----
#if !LL_COMPACT_SURFACE
	llSurface.energyFactor = 1.0 / max( EnvBRDFEnergyApprox( llRoughness, 0.0 ), 1e-3 ) - 1.0;
#endif
	// ---- END MS ----
	// the ambient pass's modifiers hold the surface's stage colours times r_lightScale, which a record's colour holds too
	llSurface.diffuseStage = effDiffuseModifier * pv.rpForwardView.z;
	llSurface.specularStage = effSpecularModifier * pv.rpForwardView.z;
	llSurface.vertexColor = fragment.color.rgb;
	// The shadow filter's set-up, once per pixel. interactionSM.ps.hlsl's BlueNoise: the shadow disk's rotation, from
	// the pixel alone. Its frac( x ) is written x - floor( x ) here: main has a local variable named frac
	// Wave 3 ( F3 ): gate t_Jitter / sincos / rsqrt on uniform LLF_SHADOWED and active forward loop
	llSurface.vogelSinPhi = 0.0;
	llSurface.vogelCosPhi = 1.0;
#if !LL_COMPACT_SURFACE
	llSurface.vogelInvSqrtSamples = 0.0;
#endif
	[branch]
	if( pv.rpForwardView.w == 0.0 && ( uint( pcSurf.rpSurfLights.w ) & LLF_SHADOWED ) != 0u )
	{
		const float llNoise = t_Jitter.SampleLevel( s_PointWrap, fragment.position.xy * pv.rpShadowFilter.z, 0 ).r + c_goldenRatioConjugate * pv.rpShadowFilter.w;
		// ---- MS ( S-a F2 ) / WP-RR3 ( F-07 ): full [0, 2*pi) Vogel disk rotation ----
		const float llVogelPhi = ( llNoise - floor( llNoise ) ) * 6.2831853;
		sincos( llVogelPhi, llSurface.vogelSinPhi, llSurface.vogelCosPhi );
#if !LL_COMPACT_SURFACE
		llSurface.vogelInvSqrtSamples = rsqrt( max( pv.rpShadowFilter.x, 1.0 ) );
#endif
		// ---- END MS ----
	}
	llSurface.viewDepth = llViewZ;								// F4: the sun's cascade, chosen on the depth the bins use
	// ---- WP-BC7-SLOTS: the slots' masks for every light ( spec.g, the retro mask, the coat's roughness widened here, where
	// T1's derivatives exist ) ----
#if MS_LIVE
	llSurface.matSlotMasks = MatSlotPackSurfaceMasks( slotSpecGMask, retroMask,
							 ( specGMode == MAT_SLOT_SPECG_CLEARCOAT ) ? MatSlotCoatRoughness( pc.rpSpecGParms, specAAOn, xSpecAdd ) : 0.0 );
#endif
	// ---- END WP-BC7-SLOTS ----
#if defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 2
	llSurface.slotUv = pomUV;
	llSurface.slotHeight = pomH;
	llSurface.slotMip = pomMip;
	llSurface.slotFade = pomFade;
#elif defined( USE_SLOT_MODE ) && USE_SLOT_MODE == 1
	llSurface.slotAlpha = specMapSRGB.a;
#endif
#if defined( USE_SSS ) && USE_SSS
	llSurface.sssProfileId = sssProfileId;
	llSurface.sssHasRmaod = sssHasRmaod;
	llSurface.sssSlotAlpha = sssHasRmaod ? specMapSRGB.a : 1.0;
	llSurface.sssDebugMode = sssDebugMode;
#endif
#if USE_TRANSLUCENT
#if USE_TRANSLUCENT_PPR
	const float llFogTrans = FroxelFogSamplePixel( fragment.position.xy, llViewZ ).a;
	if( pv.rpForwardView.w == 0.0 && llCount > 0u )				// 1: the twin mode, the legacy pass lights these pairs
	{
		// F4 ( D66, D83 ): drawn after the fog apply, the light is dimmed by the fog between the eye and the surface: the
		// transmittance to its own depth ( 1 where no fog view wrote the parms )
		result.color.rgb += LL_AccumulateLights( llPath, llFirst, llCount, llPixel, llViewZ, llSurface ) * llFogTrans;
	}
	float pprConf = 1.0;
	float3 pprWeight = float3( 0.0, 0.0, 0.0 );
	float3 pprReflVec = float3( 0.0, 0.0, 0.0 );
	float pprRough = 1.0;
	const float3 pprHit = PprTransEvaluate( uint( pcSurf.rpSurfLights.w ), fragment.position.xy, globalPosition, globalView,
											globalNormal, Ng, specularColor, roughness, fragment.color.rgb,
											pprConf, pprWeight, pprReflVec, pprRough );
	result.color.rgb += pprHit * llFogTrans;
	[branch]
	if( pprConf < 0.98 && any( pprWeight > 0.0 ) )
	{
		float pprMip = pprRough * float( NUM_RADIANCE_MIPS - 1 );
		float3 pprDir1 = pprReflVec;
		float3 pprDir2 = pprReflVec;
		float3 pprDir3 = pprReflVec;
		float pprProbeOcc = 1.0;
		float3 pprHitPos = fragment.texcoord7.xyz + pprReflVec * probeFarDist;
		[branch]
		if( probesActive )
		{
			float pprHitDist = probeFarDist;
			const float3 pprParDir = ParallaxCorrectAndOcclude( t_DepthCubeMap, s_LinearClamp, fragment.texcoord7.xyz, pprReflVec, pv.rpTexGen0S.xyz, probeFarDist, pprRough, roughMarchCap, pv.rpShadingTune.z, pprProbeOcc, pprHitDist );
			pprMip = min( float( NUM_RADIANCE_MIPS - 1 ), pprMip + pprRough * saturate( pprHitDist / max( probeFarDist, 1e-4 ) ) * 2.0 );
			pprHitPos = fragment.texcoord7.xyz + pprReflVec * pprHitDist;
			pprDir1 = ( pv.rpTexGen0S.w > 0.0 ) ? normalize( pprHitPos - pv.rpTexGen0S.xyz ) : pprParDir;
			pprDir2 = ( pv.rpTexGen0T.w > 0.0 ) ? normalize( pprHitPos - pv.rpTexGen0T.xyz ) : pprParDir;
			pprDir3 = ( pv.rpTexGen0Q.w > 0.0 ) ? normalize( pprHitPos - pv.rpTexGen0Q.xyz ) : pprParDir;
		}
		float3 pprProbeRad = t_RadianceCubeMap1.SampleLevel( s_LinearClamp, pprDir1, pprMip ).rgb * blend.x;
		pprProbeRad += t_RadianceCubeMap2.SampleLevel( s_LinearClamp, pprDir2, pprMip ).rgb * blend.y;
		pprProbeRad += t_RadianceCubeMap3.SampleLevel( s_LinearClamp, pprDir3, pprMip ).rgb * blend.z;
		pprProbeRad *= pprProbeOcc;
		[branch]
		if( probesActive && froxelFogParms.boundsParms.w > 0.0 && froxelFogParms.fogParms.y == 0.0 )
		{
			float3 pprProbeFogIn = float3( 0.0, 0.0, 0.0 );
			float pprProbeFogT = 1.0;
			const int probeFogSteps = clamp( int( froxelFogParms.warpParms.w + 0.5 ), 1, 8 );
			FroxelMarchReflectedSegment( t_FroxelResolved, fragment.texcoord7.xyz, pprHitPos, probeFogSteps, pprProbeFogIn, pprProbeFogT );
			pprProbeRad = pprProbeRad * pprProbeFogT + pprProbeFogIn;
		}
		const float3 probeFallback = pprProbeRad * pprWeight;
		result.color.rgb += probeFallback * ( 1.0 - pprConf ) * llFogTrans;
	}
#else
	if( pv.rpForwardView.w == 0.0 )								// 1: the twin mode, the legacy pass lights these pairs
	{
		// F4 ( D66, D83 ): drawn after the fog apply, the light is dimmed by the fog between the eye and the surface: the
		// transmittance to its own depth ( 1 where no fog view wrote the parms )
		result.color.rgb += LL_AccumulateLights( llPath, llFirst, llCount, llPixel, llViewZ, llSurface ) * FroxelFogSamplePixel( fragment.position.xy, llViewZ ).a;
	}
#endif
#else
	if( pv.rpForwardView.w == 0.0 )								// 1: the twin mode, the legacy pass lights these pairs
	{
		result.color.rgb += LL_AccumulateLights( llPath, llFirst, llCount, llPixel, llViewZ, llSurface );
	}
#endif
	const uint llShow = uint( pv.rpZBinScale.w );
	if( llShow >= 2 )											// uniform: off, the views cost one branch per pixel
	{
		result.color.rgb = LL_DebugView( llShow, llPath, llFirst, llCount, llPixel, llViewZ );
	}
	// ---- end track F ----
}
