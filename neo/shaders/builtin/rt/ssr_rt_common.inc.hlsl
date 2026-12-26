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

#ifndef SSR_RT_COMMON_INC_HLSL
#define SSR_RT_COMMON_INC_HLSL

#include "vulkan.hlsli"

// Instance masks
#define RT_MASK_OPAQUE			0x01u
#define RT_MASK_ALPHA			0x02u
#define RT_MASK_CASTER			0x04u
#define RT_MASK_DECAL			0x08u

// Surface flags stored in rtSurface_t.info.y high 16 bits
#define RT_SURF_COUNT_MASK		0x0000FFFFu
// bit 16 ( once the PBR surface flag ) is retired: every surface is PBR ( WP-DROP-LEGACY-PBR )
#define RT_SURF_TWO_SIDED		( 1u << 17 )
#define RT_SURF_SKY				( 1u << 18 )
#define RT_SURF_RECEIVES_LIGHT	( 1u << 19 )

// Bit 31 selects dynamic per-instance surface map / dynamic surface records
#define RT_DYN_BIT				0x80000000u
// Bit 31 set in rtInstanceData_t.extra.w when instance's bucket actually contains a live alpha surface
#define RT_INST_IS_ALPHA		0x80000000u
// Bit 31 set in rtInstanceData_t.meta.y when instance reads skinned vertices from t_AnimVertexes (t37) and computes worldGeomN on the fly
#define RT_ANIM_VERT_BIT		0x80000000u
// Bit 30 set in rtInstanceData_t.meta.y when instance reads pre-skinned 32-B vertices from t_PreSkinVertexes
static const uint RT_PRESKIN_VERT_BIT = 0x40000000u;
static const uint RT_VERT_INDEX_MASK  = 0x3FFFFFFFu;

// Stage & interaction flags matching raybake.inc.hlsl ( interaction bit 0, once the PBR flag, is retired )
#define RT_INTER_SSR			2u
#define RT_INTER_DIFFUSE_BC7	4u		// the diffuse is BC7_SRGB ( hardware-linearized RGB: no YCoCg decode, no sRGBToLinearRGB )
#define RT_INTER_SCALAR_METALLIC 8u		// bit 3: blanket scalar metallic (or non-metallic specSlot zero) packed in ( images.w >> 8u ) & 255u
#define RT_STAGE_CUBE			( 1u << 12 )
#define RT_STAGE_EMISSIVE		( 1u << 13 )

// Light flags stored in rtLight_t.meta.x low 16 bits (spectrum in high 16 bits)
#define RT_LIGHT_SHADOWS		( 1u << 0 )
#define RT_LIGHT_PARALLEL		( 1u << 1 )
#define RT_LIGHT_AMBIENT		( 1u << 2 )
#define RT_LIGHT_MATRIX			( 1u << 3 )
#define RT_LIGHT_POINT			( 1u << 4 )
#define RT_LIGHT_NOSPECULAR		( 1u << 5 )
#define RT_LIGHT_EMITTER		( 1u << 6 )
#define RT_LIGHT_BLEND			( 1u << 7 )
#define RT_LIGHT_BOUNCE_NOSPEC	( 1u << 8 )

// Blend codes matching raybake.inc.hlsl
#define RT_BLEND_ZERO					0u
#define RT_BLEND_ONE					1u
#define RT_BLEND_OTHER_COLOR			2u
#define RT_BLEND_ONE_MINUS_OTHER_COLOR	3u
#define RT_BLEND_SRC_ALPHA				4u
#define RT_BLEND_ONE_MINUS_SRC_ALPHA	5u

#define RT_MASK_RED				1u
#define RT_MASK_GREEN			2u
#define RT_MASK_BLUE			4u

#define RT_NO_INDEX				0xFFFFFFFFu
#define RT_AREA_NONE			0xFFFFu
#define RT_MAX_LIGHTS_PER_HIT	12u
#define RT_COLOR_CEILING		256.0
#define SSR_DEPTH_FAR			0.0

// Mirror of SsrPass.h ssrTraceConstants_t
// *INDENT-OFF*
struct SsrTraceConstants
{
	float4	clipFromWorld[4];
	float4	worldFromClip[4];
	float4	prevClipFromWorld[4];
	float4	eye;
	float4	viewSize;
	int4	viewOrigin;
	float4	chain;
	float4	parms0;
	float4	parms1;
	float4	parms2;
	int4	parms3;
};

struct ssrRtConstants_t
{
	float4	rtParms0;		// x = maxRoughness, y = confThreshold, z = maxRayDist, w = debugMode (as int float): r_ssrRtDebug's 0 .. 3, or 4, 5 for r_pprRays 1, 2 ( planar floors from rays alone; 5 traces every second half-size texel )
	float4	rtParms1;		// x = rayBiasMin, y = shadowBias, z = ambientFallback, w = ambientScale
	float4	renderOrigin;	// xyz = viewDef->renderOrigin, w = emissiveScale
	uint4	counts;			// x = numLights, y = numGridAreas, z = maxMissPixels, w = numSkyCubes
	uint4	counts2;		// x = numBlendLights, y = lightAreaWords, z = numOpaquePlanes, w = hasDecals (1/0)
	float4	fogFallback0;	// x = heightSigmaT, y = heightTopWorldZ, z = invHeightFalloff, w = globalSigmaT
	float4	fogFallback1;	// xyz = ambientL0 * effectiveAlbedo, w = 1 when analytic fallback active
	float4	probeParms0;	// x = lightScale, y = probeBlend0, z = probeBlend1, w = probeBlend2
	float4	probeParms1;	// x = probeFarDist, y = useLightGrid (1/0), z = probeNormalize (1/0), w = multiBounceAO (1/0)
	float4	probePos[3];	// viewDef->probePositionsRel[0..2]
	float4	probeSh[9];		// viewDef->shIrradiance[0..8]
	float4	pprPlanes[8];	// opaquePlanes[0..min(n,8)-1] normal.xyz + dist in .w
	float4	shadeParms;		// x = aoMicroShadowStrength, y = depthCubeActive (1/0), z = decalNormalsStrength (0 when off), w = flags: 1 shades a hit as the eye sees it ( r_ssrRtEyeShade ), 2 the colour chain is bound ( r_ssrRtScreenBounce ), 4 shadow atlases are bound ( r_ssrRtShadowAtlas )
	float4	decalBoundsMin;	// xyz = world-rel min of active decal instances, w = reserved
	float4	decalBoundsMax;	// xyz = world-rel max of active decal instances, w = reserved
	float4	shadowBias;		// x = sunBiasScale, y = regBiasScale, z = numCascades (0 when atlas disabled), w = sunFade
	float4	shadowFilter;	// x = desiredSamples, y = invAtlasSize, z = invCacheSize, w = jitterScale
	float4	pbrScaleParms;	// x = r_specularScale, y = r_roughnessScale, zw = reserved
};

struct rtLightCull_t
{
	float4	boundsMin;
	float4	boundsMax;
	uint4	meta;			// x = RT_LIGHT_* | (spectrum << 16), y = lightAreaWord0 (areas 0..31; ~0u when empty), zw = reserved
};

struct rtInstanceData_t
{
	uint4	meta;				// x = firstTriangle, y = firstVertex | RT_ANIM_VERT_BIT, z = areaIndex (low 16) | (singleArea << 16), w = suppressLightId (32-bit)
	uint4	extra;				// x = staticSurfaceBase, y = dynSurfMapOffset | RT_DYN_BIT, z = firstInstArea, w = numInstAreas | RT_INST_IS_ALPHA
	float4	modelToWorld[3];	// 3x4 affine transform relative to viewDef->renderOrigin
};

struct rtVertex_t
{
	float3	pos;			// model-local position
	uint	color;			// RGBA8 packed
	float4	normalS;		// xyz local normal, w s
	float4	tangentT;		// xyz local tangent, w t
	float4	bitangent;		// xyz local bitangent, w unused
};

struct rtSurface_t
{
	uint4	info;			// x = firstInter, y = numInter | RT_SURF_*, z = alphaIndex (RT_NO_INDEX = none), w = firstStage
	uint4	extra;			// x = numStages, y = spectrum, z = dualLayerIndex (RT_NO_INDEX = none), w = decalRoughness float bits (< 0 = none)
};

struct rtDualLayer_t
{
	uint4	images;			// x = bumpB, y = diffB, z = specB, w = dlFlags | packed maxDim log2 & maxMip for diffB/bumpB
	float4	bumpS;
	float4	bumpT;
	float4	diffuseS;
	float4	diffuseT;
	float4	diffuseColor;	// xyz = Layer-B diffuseColor, w = heightSharpness
	float4	specularColor;	// xyz = Layer-B specularColor, w = heightBias
};

struct rtInter_t
{
	uint4	images;			// x = bump, y = diffuse, z = specular, w = RT_INTER_* ( RT_INTER_SSR, RT_INTER_DIFFUSE_BC7 )
	float4	vertexColor;	// x = modulate, y = add, z = diffMaxDim, w = bumpMaxDim
	float4	bumpS;
	float4	bumpT;
	float4	diffuseS;
	float4	diffuseT;
	float4	specularS;
	float4	specularT;
	float4	diffuseColor;	// rgb = diffuseColor, w = diffMaxMip
	float4	specularColor;	// rgb = specularColor, w = bumpMaxMip
};

struct rtAlpha_t
{
	uint4	image;			// x = texture index, y = sampler code, zw = unused
	float4	s;
	float4	t;
	float4	parms;			// x = alphaTestRef, y = stage alpha, z = max dim
};

struct rtStage_t
{
	uint4	image;			// x = tex/cube index, y = blendWord | RT_STAGE_*, z = sampler code, w = tex max dim
	float4	s;
	float4	t;
	float4	color;
	float4	vertexColor;
	float4	cube;
};

struct rtGridArea_t
{
	float4	origin;
	float4	size;
	float4	bounds;
	float4	tile;
	float4	texSize;
	uint4	image;			// x = atlas texture index, y = valid (0/1)
};

struct rtLight_t
{
	float4	originInvRadiusSq;	// xyz = rel origin (or parallel dir), w = 1/r^2
	float4	color;				// rgb * scale (or RGBA for blend light), w = lamp radius
	float4	spotDir;			// x..w
	uint4	meta;				// x = RT_LIGHT_* | (spectrum << 16), y = lightId (or blendWord for blend light), z = projImage, w = falloffImage
	float4	boundsMin;			// xyz = rel AABB min, w = shadowRow as float (< -0.5 when none)
	float4	boundsMax;			// xyz = rel AABB max, w = atlasFlags as float (1=shadowBody, 2=parallel, 4=point)
	float4	lightProject[4];	// S, T, Q, falloff in rel space
	float4	volumeS;			// un-matrixed S when RT_LIGHT_MATRIX
	float4	volumeT;			// un-matrixed T when RT_LIGHT_MATRIX
	float4	emitter[3];			// emitter parms[0..2] when RT_LIGHT_EMITTER
};
// *INDENT-ON*

float SsrRtDistance( SsrTraceConstants ssr, float deviceZ )
{
	return ssr.eye.w / max( deviceZ, 1e-20 );
}

float SsrRtLoadDepth0( SsrTraceConstants ssr, Texture2D<float> depth0, int2 pixel )
{
	const float z = depth0.Load( int3( ssr.viewOrigin.xy + pixel, 0 ) );
	return ( z > 0.75 ) ? SSR_DEPTH_FAR : z;
}

float4 SsrRtLoadNormalRoughness( SsrTraceConstants ssr, Texture2D<float4> normals, int2 pixel )
{
	const float4 g = normals.Load( int3( ssr.viewOrigin.xy + pixel, 0 ) );
	if( dot( g.rgb, g.rgb ) <= 1e-4 )
	{
		return float4( 0.0, 0.0, 0.0, g.a );
	}
	const float3 n = g.rgb * 2.0 - 1.0;
	const float len = length( n );
	return float4( ( len > 1e-4 ) ? ( n / len ) : float3( 0.0, 0.0, 1.0 ), g.a );
}

float3 SsrRtUnproject( SsrTraceConstants ssr, float3 p )
{
	const float4 ndc = float4( p.x * ssr.viewSize.z * 2.0 - 1.0, 1.0 - p.y * ssr.viewSize.w * 2.0, p.z, 1.0 );
	const float4 w = float4( dot( ssr.worldFromClip[0], ndc ), dot( ssr.worldFromClip[1], ndc ), dot( ssr.worldFromClip[2], ndc ), dot( ssr.worldFromClip[3], ndc ) );
	return w.xyz / ( abs( w.w ) > 1e-20 ? w.w : 1e-20 );
}

float4 SsrRtClip( SsrTraceConstants ssr, float3 x )
{
	const float4 h = float4( x, 1.0 );
	return float4( dot( ssr.clipFromWorld[0], h ), dot( ssr.clipFromWorld[1], h ), dot( ssr.clipFromWorld[2], h ), dot( ssr.clipFromWorld[3], h ) );
}

float3 RtTransformPoint( float4 m[3], float3 p )
{
	return float3( dot( m[0], float4( p, 1.0 ) ), dot( m[1], float4( p, 1.0 ) ), dot( m[2], float4( p, 1.0 ) ) );
}

float3 RtTransformVector( float4 m[3], float3 v )
{
	return float3( dot( m[0].xyz, v ), dot( m[1].xyz, v ), dot( m[2].xyz, v ) );
}

float3 RtTransformNormal( float4 m[3], float3 n )
{
	const float3 r0 = m[0].xyz;
	const float3 r1 = m[1].xyz;
	const float3 r2 = m[2].xyz;
	const float3 c0 = cross( r1, r2 );
	const float3 c1 = cross( r2, r0 );
	const float3 c2 = cross( r0, r1 );
	const float3 nw = float3( dot( c0, n ), dot( c1, n ), dot( c2, n ) );
	const float len2 = dot( nw, nw );
	const float det = dot( r0, c0 );
	const float s = ( det < 0.0 ) ? -1.0 : 1.0;
	return ( len2 > 1e-20 ) ? ( nw * ( s * rsqrt( len2 ) ) ) : float3( 0.0, 0.0, 1.0 );
}

float3 RtBary3( float2 bary )
{
	return float3( 1.0 - bary.x - bary.y, bary.x, bary.y );
}

float2 RtStageUV( float2 st, float4 S, float4 T )
{
	return float2( dot( float4( st, 0.0, 1.0 ), S ), dot( float4( st, 0.0, 1.0 ), T ) );
}

float4 RtUnpackColor( uint c )
{
	return float4( c & 0xFFu, ( c >> 8u ) & 0xFFu, ( c >> 16u ) & 0xFFu, ( c >> 24u ) & 0xFFu ) * ( 1.0 / 255.0 );
}

bool RtPlanesHold( float projS, float projT, float projQ, float fallS )
{
	return !( projQ <= 0.0 || projS < 0.0 || projS > projQ || projT < 0.0 || projT > projQ || fallS < 0.0 || fallS > 1.0 );
}

float3 RtBlendFactor( uint code, float3 other, float alpha )
{
	if( code == RT_BLEND_ONE )
	{
		return float3( 1.0, 1.0, 1.0 );
	}
	if( code == RT_BLEND_OTHER_COLOR )
	{
		return other;
	}
	if( code == RT_BLEND_ONE_MINUS_OTHER_COLOR )
	{
		return 1.0 - other;
	}
	if( code == RT_BLEND_SRC_ALPHA )
	{
		return alpha.xxx;
	}
	if( code == RT_BLEND_ONE_MINUS_SRC_ALPHA )
	{
		return ( 1.0 - alpha ).xxx;
	}
	return float3( 0.0, 0.0, 0.0 );
}

float3 RtBlend( float3 dst, float4 src, uint blend )
{
	const float3 result = src.rgb * RtBlendFactor( blend & 15u, dst, src.a ) + dst * RtBlendFactor( ( blend >> 4u ) & 15u, src.rgb, src.a );
	const uint mask = ( blend >> 8u ) & 7u;
	return float3( ( mask & RT_MASK_RED ) != 0u ? dst.r : result.r, ( mask & RT_MASK_GREEN ) != 0u ? dst.g : result.g, ( mask & RT_MASK_BLUE ) != 0u ? dst.b : result.b );
}

#endif // SSR_RT_COMMON_INC_HLSL
