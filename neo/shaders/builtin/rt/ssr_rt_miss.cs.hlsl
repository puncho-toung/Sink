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

#define USE_SHADING_EXT 2
#define FROXEL_FOG_SET 0
#include "global_inc.hlsl"
#include "BRDF.inc.hlsl"
#include "emitter.inc.hlsl"
#include "froxel_fog.inc.hlsl"
#include "builtin/rt/ssr_rt_common.inc.hlsl"

// *INDENT-OFF*
cbuffer c_Ssr : register( b0 VK_DESCRIPTOR_SET( 0 ) )
{
	SsrTraceConstants g_Ssr;
};

cbuffer c_Rt : register( b2 VK_DESCRIPTOR_SET( 0 ) )
{
	ssrRtConstants_t g_Rt;
};

RaytracingAccelerationStructure	t_Scene		: register( t0 VK_DESCRIPTOR_SET( 0 ) );
Texture2D<float>				t_Depth0	: register( t1 VK_DESCRIPTOR_SET( 0 ) );
Texture2D<float4>				t_Normals	: register( t2 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_MissList	: register( t3 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtInstanceData_t> t_Instances : register( t4 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>		t_Tris		: register( t5 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint4>			t_TriVerts	: register( t6 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtVertex_t>	t_Vertexes	: register( t7 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtSurface_t>	t_Surfaces	: register( t8 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtInter_t>		t_Inters	: register( t9 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtAlpha_t>		t_Alphas	: register( t10 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtStage_t>		t_Stages	: register( t11 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtLight_t>		t_RtLights	: register( t12 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtGridArea_t>	t_GridAreas	: register( t13 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_MissCounter : register( t14 VK_DESCRIPTOR_SET( 0 ) );
Texture3D<float4>				t_FroxelResolved : register( t16 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_SkyCube0	: register( t17 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_SkyCube1	: register( t18 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_SkyCube2	: register( t19 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_SkyCube3	: register( t20 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_DynSurfMap	: register( t21 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtSurface_t>	t_DynSurfaces	: register( t22 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtInter_t>		t_DynInters		: register( t23 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtAlpha_t>		t_DynAlphas		: register( t24 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtStage_t>		t_DynStages		: register( t25 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_LightAreas	: register( t26 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_InstAreas		: register( t27 VK_DESCRIPTOR_SET( 0 ) );

SamplerState					s_Material		: register( s0 VK_DESCRIPTOR_SET( 0 ) );
SamplerState					s_LightBorder	: register( s1 VK_DESCRIPTOR_SET( 0 ) );
SamplerState					s_LinearClamp	: register( s2 VK_DESCRIPTOR_SET( 0 ) );
SamplerState					s_ZeroAlpha		: register( s3 VK_DESCRIPTOR_SET( 0 ) );

VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Trace : register( u0 VK_DESCRIPTOR_SET( 0 ) );
VK_IMAGE_FORMAT( "rgba8" )   RWTexture2D<float4> u_Debug : register( u1 VK_DESCRIPTOR_SET( 0 ) );

Texture2D						t_Tex2D[]	: register( t0 VK_DESCRIPTOR_SET( 1 ) );
// *INDENT-ON*

void RtWriteDebug2x2( int2 h, float4 col )
{
	const int2 origin = g_Ssr.viewOrigin.xy;
	const int2 limit = origin + int2( g_Ssr.viewSize.xy );
	const int2 base = origin + h * 2;
	[unroll]
	for( int dy = 0; dy < 2; ++dy )
	{
		[unroll]
		for( int dx = 0; dx < 2; ++dx )
		{
			const int2 p = base + int2( dx, dy );
			if( p.x < limit.x && p.y < limit.y )
			{
				u_Debug[p] = col;
			}
		}
	}
}

rtSurface_t RtResolveSurface( rtInstanceData_t inst, uint localSurf, out bool isDyn )
{
	if( ( inst.extra.y & RT_DYN_BIT ) != 0u )
	{
		const uint mapped = t_DynSurfMap[( inst.extra.y & ~RT_DYN_BIT ) + localSurf];
		if( ( mapped & RT_DYN_BIT ) != 0u )
		{
			isDyn = true;
			return t_DynSurfaces[mapped & ~RT_DYN_BIT];
		}
	}
	isDyn = false;
	return t_Surfaces[inst.extra.x + localSurf];
}

float4 RtSampleTex2D( uint image, uint samplerCode, float2 uv, float lod )
{
	if( samplerCode == 1u )
	{
		return t_Tex2D[NonUniformResourceIndex( image )].SampleLevel( s_LightBorder, uv, lod );
	}
	if( samplerCode == 2u )
	{
		return t_Tex2D[NonUniformResourceIndex( image )].SampleLevel( s_LinearClamp, uv, lod );
	}
	if( samplerCode == 3u )
	{
		return t_Tex2D[NonUniformResourceIndex( image )].SampleLevel( s_ZeroAlpha, uv, lod );
	}
	return t_Tex2D[NonUniformResourceIndex( image )].SampleLevel( s_Material, uv, lod );
}

bool RtAlphaPasses( bool isDyn, uint alphaIndex, uint firstVertex, uint tri, float2 bary, float footprint )
{
	if( alphaIndex == RT_NO_INDEX )
	{
		return true;
	}
	rtAlpha_t A;
	if( isDyn )
	{
		A = t_DynAlphas[alphaIndex];
	}
	else
	{
		A = t_Alphas[alphaIndex];
	}
	const uint3 vi = t_TriVerts[tri].xyz;
	const float3 b = RtBary3( bary );
	const rtVertex_t v0 = t_Vertexes[firstVertex + vi.x];
	const rtVertex_t v1 = t_Vertexes[firstVertex + vi.y];
	const rtVertex_t v2 = t_Vertexes[firstVertex + vi.z];
	const float2 st0 = float2( v0.normalS.w, v0.tangentT.w );
	const float2 st1 = float2( v1.normalS.w, v1.tangentT.w );
	const float2 st2 = float2( v2.normalS.w, v2.tangentT.w );
	const float2 st = b.x * st0 + b.y * st1 + b.z * st2;
	const float2 uv = RtStageUV( st, A.s, A.t );
	float lod = 0.0;
	if( footprint > 0.0 )
	{
		const float worldArea = length( cross( v1.pos - v0.pos, v2.pos - v0.pos ) );
		const float2 uv0 = RtStageUV( st0, A.s, A.t );
		const float2 uv1 = RtStageUV( st1, A.s, A.t );
		const float2 uv2 = RtStageUV( st2, A.s, A.t );
		const float uvArea = abs( ( uv1.x - uv0.x ) * ( uv2.y - uv0.y ) - ( uv2.x - uv0.x ) * ( uv1.y - uv0.y ) );
		const float texels = footprint * sqrt( uvArea / max( worldArea, 1e-12 ) ) * A.parms.z;
		lod = clamp( log2( max( texels, 1e-6 ) ), 0.0, 8.0 );
	}
	const float alpha = RtSampleTex2D( A.image.x, A.image.y, uv, lod ).a * A.parms.y;
	return alpha >= A.parms.x;
}

float4 RtSampleSkyCube( uint slot, uint samplerCode, float3 dir )
{
	if( samplerCode == 2u )
	{
		if( slot == 0u ) return t_SkyCube0.SampleLevel( s_LinearClamp, dir, 0.0 );
		if( slot == 1u ) return t_SkyCube1.SampleLevel( s_LinearClamp, dir, 0.0 );
		if( slot == 2u ) return t_SkyCube2.SampleLevel( s_LinearClamp, dir, 0.0 );
		return t_SkyCube3.SampleLevel( s_LinearClamp, dir, 0.0 );
	}
	if( slot == 0u ) return t_SkyCube0.SampleLevel( s_Material, dir, 0.0 );
	if( slot == 1u ) return t_SkyCube1.SampleLevel( s_Material, dir, 0.0 );
	if( slot == 2u ) return t_SkyCube2.SampleLevel( s_Material, dir, 0.0 );
	return t_SkyCube3.SampleLevel( s_Material, dir, 0.0 );
}

float4 RtEvaluateStage( rtStage_t S, float2 st, float stPerUnit, float footprint, float4 vcol, float3 relDir )
{
	if( ( S.image.y & RT_STAGE_CUBE ) != 0u )
	{
		const float3 dir = float3( dot( S.s.xyz, relDir ), dot( S.t.xyz, relDir ), dot( S.cube.xyz, relDir ) );
		const float4 tex = RtSampleSkyCube( S.image.x, S.image.z, dir );
		return sRGBAToLinearRGBA( tex ) * ( ( vcol * S.vertexColor.x + S.vertexColor.y ) * S.color );
	}
	const float2 uv = RtStageUV( st, S.s, S.t );
	const float scale = max( length( S.s.xy ), length( S.t.xy ) );
	const float lod = clamp( log2( max( footprint * stPerUnit * scale * float( max( S.image.w, 1u ) ), 1e-6 ) ), 0.0, 8.0 );
	const float4 tex = RtSampleTex2D( S.image.x, S.image.z, uv, lod );
	float4 c = sRGBAToLinearRGBA( tex * ( vcol * S.vertexColor.x + S.vertexColor.y ) * S.color );
	if( ( S.image.y & RT_STAGE_EMISSIVE ) != 0u )
	{
		float mask = 1.0;
		const float maskStrength = S.cube.y;
		const uint meta = asuint( S.cube.w );
		const uint maskMode = meta & 0xFu;
		if( maskStrength > 0.0 && maskMode != 0u )
		{
			const uint specImg = asuint( S.cube.z );
			const uint specSampler = meta >> 4u;
			const float3 specSample = RtSampleTex2D( specImg, specSampler, uv, lod ).rgb;
			if( maskMode == 1u )
			{
				mask = 1.0 - specSample.r;
			}
			else if( maskMode == 2u )
			{
				mask = specSample.r;
			}
			else
			{
				mask = dot( specSample, float3( 0.2126, 0.7152, 0.0722 ) );
			}
		}
		c.rgb *= ( S.cube.x * g_Rt.renderOrigin.w ) * lerp( 1.0, mask, maskStrength );
	}
	return c;
}

float3 RtEvaluateLightGrid( rtGridArea_t G, float3 hitPosRel, float3 worldN )
{
	if( G.image.y == 0u )
	{
		return g_Rt.rtParms1.z.xxx * g_Rt.rtParms1.w;
	}
	const float2 normalizedOctCoord = octEncode( worldN );
	float2 normalizedOctCoordZeroOne = ( normalizedOctCoord + 1.0 ) * 0.5;
	const int3 lightGridBounds = int3( G.bounds.xyz );
	if( lightGridBounds.x <= 0 || lightGridBounds.y <= 0 || lightGridBounds.z <= 0 )
	{
		return g_Rt.rtParms1.z.xxx * g_Rt.rtParms1.w;
	}
	const float invXZ = 1.0 / float( lightGridBounds.x * lightGridBounds.z );
	const float invY = 1.0 / float( lightGridBounds.y );
	normalizedOctCoordZeroOne.x *= invXZ;
	normalizedOctCoordZeroOne.y *= invY;

	const float3 lightOrigin = hitPosRel - G.origin.xyz;
	int3 gridCoord = int3( 0, 0, 0 );
	float3 fracCoord = float3( 0.0, 0.0, 0.0 );
	[unroll]
	for( int j = 0; j < 3; j++ )
	{
		const float v = max( 0.0, lightOrigin[j] / max( G.size[j], 1e-4 ) );
		int gIdx = int( floor( v ) );
		fracCoord[j] = v - float( gIdx );
		if( gIdx < 0 )
		{
			gIdx = 0;
		}
		else if( gIdx >= lightGridBounds[j] - 1 )
		{
			gIdx = lightGridBounds[j] - 1;
		}
		gridCoord[j] = gIdx;
	}

	const int step0 = 1;
	const int step1 = lightGridBounds.x;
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

	float totalFactor = 0.0;
	float3 irradiance = float3( 0.0, 0.0, 0.0 );
	for( int i = 0; i < 8; i++ )
	{
		float factor = 1.0;
		int3 gc = gridCoord;
		[unroll]
		for( int j = 0; j < 3; j++ )
		{
			if( cornerOffsets[i][j] > 0.0 )
			{
				factor *= fracCoord[j];
				gc[j] = min( gc[j] + 1, lightGridBounds[j] - 1 );
			}
			else
			{
				factor *= ( 1.0 - fracCoord[j] );
			}
		}
		float2 atlasOffset;
		atlasOffset.x = float( gc.x * step0 + gc.z * step1 ) * invXZ;
		atlasOffset.y = float( gc.y ) * invY;

		const float2 octNorm = ( normalizedOctCoordZeroOne + atlasOffset ) * G.tile.w;
		float2 topLeft;
		topLeft.x = float( gc.x * step0 + gc.z * step1 ) * G.tile.z + G.tile.z * 0.5;
		topLeft.y = float( gc.y ) * G.tile.z + G.tile.z * 0.5;
		const float2 atlasCoord = topLeft * G.texSize.zw + octNorm;

		const float3 color = t_Tex2D[NonUniformResourceIndex( G.image.x )].SampleLevel( s_LinearClamp, atlasCoord, 0.0 ).rgb;
		if( ( color.r + color.g + color.b ) < 0.0001 )
		{
			continue;
		}
		irradiance += color * factor;
		totalFactor += factor;
	}
	if( totalFactor > 0.0 && totalFactor < 0.9999 )
	{
		irradiance /= totalFactor;
	}
	const float3 baseIrr = ( totalFactor > 0.0 ) ? irradiance : g_Rt.rtParms1.z.xxx;
	return baseIrr * g_Rt.rtParms1.w;
}

float3 RtApplyFroxelFog( float3 origin, float3 hitPos, float3 color )
{
	if( froxelFogParms.fogParms.x <= 0.0 || froxelFogParms.fogParms.y != 0.0 )
	{
		return color;
	}
	const float4 c0 = SsrRtClip( g_Ssr, origin );
	const float4 c1 = SsrRtClip( g_Ssr, hitPos );
	const float wNear = g_Ssr.eye.w * 1.01;
	float t0 = 0.0;
	float t1 = 1.0;
	const float dw = c1.w - c0.w;
	if( c0.w < wNear && c1.w < wNear )
	{
		return color;
	}
	if( c0.w < wNear && dw > 1e-6 )
	{
		t0 = saturate( ( wNear - c0.w ) / dw );
	}
	else if( c1.w < wNear && dw < -1e-6 )
	{
		t1 = saturate( ( wNear - c0.w ) / dw );
	}
	if( t1 <= t0 )
	{
		return color;
	}

	const float rayLen = length( hitPos - origin ) * ( t1 - t0 );
	static const int RT_FOG_STEPS = 8;
	const float ds = rayLen / float( RT_FOG_STEPS );
	const float invStoreScale = froxelFogParms.boundsParms.z;
	const bool bounded = froxelFogParms.boundsParms.x > 0.0;

	float3 segInScatter = float3( 0.0, 0.0, 0.0 );
	float segT = 1.0;
	[unroll]
	for( int stepIdx = 0; stepIdx < RT_FOG_STEPS; ++stepIdx )
	{
		const float u = lerp( t0, t1, ( float( stepIdx ) + 0.5 ) / float( RT_FOG_STEPS ) );
		const float4 c = lerp( c0, c1, u );
		const float viewDepth = c.w;
		const float s = FroxelSliceOfWarped( viewDepth, froxelFogParms.depthParms.x, froxelFogParms.depthParms.y, froxelFogParms.warpParms, froxelFogParms.warpSeg );
		if( viewDepth > wNear && s < froxelFogParms.volumeParms.z )
		{
			const float2 uv = float2( 0.5 + 0.5 * c.x / viewDepth, 0.5 - 0.5 * c.y / viewDepth );
			if( !bounded || ( all( uv >= froxelFogParms.boundsRect.xy ) && all( uv <= froxelFogParms.boundsRect.zw ) && s >= froxelFogParms.boundsParms.y ) )
			{
				const float3 uvw = float3( min( saturate( uv ) * froxelFogParms.volumeParms.xy, froxelFogParms.reserved.zw ), s * froxelFogParms.volumeParms.w );
				const float4 raw = t_FroxelResolved.SampleLevel( s_FroxelLinearClamp, uvw, 0.0 );
				const float sigmaT = max( raw.a, 0.0 ) * invStoreScale;
				const float3 scatter = max( raw.rgb, 0.0 ) * invStoreScale;
				const float tau = sigmaT * ds;
				const float slabT = exp( -tau );
				const float slabW = ( tau > 1e-2 ) ? ( 1.0 - slabT ) / max( sigmaT, 1e-7 ) : ds * ( 1.0 - tau * ( 0.5 - tau / 6.0 ) );
				segInScatter += segT * scatter * slabW;
				segT *= slabT;
			}
		}
	}
	return color * segT + segInScatter;
}

float RtRayBoxExit( float3 ro, float3 rd, float3 bmin, float3 bmax )
{
	const float3 safeRd = float3( abs( rd.x ) > 1e-6 ? rd.x : ( rd.x >= 0.0 ? 1e-6 : -1e-6 ),
								  abs( rd.y ) > 1e-6 ? rd.y : ( rd.y >= 0.0 ? 1e-6 : -1e-6 ),
								  abs( rd.z ) > 1e-6 ? rd.z : ( rd.z >= 0.0 ? 1e-6 : -1e-6 ) );
	const float3 inv = 1.0 / safeRd;
	const float3 t0 = ( bmin - ro ) * inv;
	const float3 t1 = ( bmax - ro ) * inv;
	const float3 tmax = max( t0, t1 );
	return max( min( tmax.x, min( tmax.y, tmax.z ) ), 0.0 );
}

bool RtLightReachesInstance( uint lightIdx, rtInstanceData_t inst )
{
	const uint words = g_Rt.counts2.y;
	if( words == 0u || inst.extra.w == 0u )
	{
		return true;
	}
	const uint lightBase = lightIdx * words;
	for( uint ai = 0u; ai < inst.extra.w; ai++ )
	{
		const uint areaIdx = t_InstAreas[inst.extra.z + ai];
		const uint wordIdx = areaIdx >> 5u;
		if( wordIdx < words && ( t_LightAreas[lightBase + wordIdx] & ( 1u << ( areaIdx & 31u ) ) ) != 0u )
		{
			return true;
		}
	}
	return false;
}

bool RtShadowRay( float3 shadowOrigin, float3 Ldir, float maxDist, uint lightId )
{
	if( maxDist <= 0.02 )
	{
		return true;
	}
	RayDesc sRay;
	sRay.Origin = shadowOrigin;
	sRay.Direction = Ldir;
	sRay.TMin = 0.01;
	sRay.TMax = maxDist;
	RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> sq;
	sq.TraceRayInline( t_Scene, RAY_FLAG_NONE, RT_MASK_CASTER, sRay );
	while( sq.Proceed() )
	{
		if( sq.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE )
		{
			const rtInstanceData_t cInst = t_Instances[sq.CandidateInstanceID()];
			const uint cSuppress = cInst.meta.w;
			if( lightId != 0u && cSuppress == lightId )
			{
				continue;
			}
			const uint cTri = cInst.meta.x + sq.CandidatePrimitiveIndex();
			const uint cLocalSurf = asuint( t_Tris[cTri].w );
			bool cIsDyn = false;
			const rtSurface_t cSurf = RtResolveSurface( cInst, cLocalSurf, cIsDyn );
			if( RtAlphaPasses( cIsDyn, cSurf.info.z, cInst.meta.y, cTri, sq.CandidateTriangleBarycentrics(), 0.0 ) )
			{
				sq.CommitNonOpaqueTriangleHit();
			}
		}
	}
	return sq.CommittedStatus() == COMMITTED_NOTHING;
}

float3 RtReconstructDepthGeomNormal( int2 pixel, float3 position, float distance0, float3 fallbackN )
{
	const int2 viewDim = int2( g_Ssr.viewSize.xy );
	const int dx = ( pixel.x + 1 < viewDim.x ) ? 1 : -1;
	const int dy = ( pixel.y + 1 < viewDim.y ) ? 1 : -1;
	const float zx = SsrRtLoadDepth0( g_Ssr, t_Depth0, pixel + int2( dx, 0 ) );
	const float zy = SsrRtLoadDepth0( g_Ssr, t_Depth0, pixel + int2( 0, dy ) );
	if( !( zx > SSR_DEPTH_FAR ) || !( zy > SSR_DEPTH_FAR ) )
	{
		return fallbackN;
	}
	const float distX = SsrRtDistance( g_Ssr, zx );
	const float distY = SsrRtDistance( g_Ssr, zy );
	if( abs( distX - distance0 ) > 0.2 * distance0 || abs( distY - distance0 ) > 0.2 * distance0 )
	{
		return fallbackN;
	}
	const float3 px = SsrRtUnproject( g_Ssr, float3( float2( pixel + int2( dx, 0 ) ) + 0.5, zx ) );
	const float3 py = SsrRtUnproject( g_Ssr, float3( float2( pixel + int2( 0, dy ) ) + 0.5, zy ) );
	float3 gn = cross( ( px - position ) * float( dx ), ( py - position ) * float( dy ) );
	const float len2 = dot( gn, gn );
	if( len2 <= 1e-20 )
	{
		return fallbackN;
	}
	gn *= rsqrt( len2 );
	if( dot( gn, fallbackN ) < 0.0 )
	{
		gn = -gn;
	}
	return gn;
}

bool RtTracePrimary( RayDesc ray, out uint outInstanceId, out uint outPrimitiveIndex, out float2 outBary, out float outRayT )
{
	RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
	q.TraceRayInline( t_Scene, RAY_FLAG_CULL_BACK_FACING_TRIANGLES, RT_MASK_OPAQUE | RT_MASK_ALPHA, ray );
	while( q.Proceed() )
	{
		if( q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE )
		{
			const rtInstanceData_t cInst = t_Instances[q.CandidateInstanceID()];
			const uint cTri = cInst.meta.x + q.CandidatePrimitiveIndex();
			const uint cLocalSurf = asuint( t_Tris[cTri].w );
			bool cIsDyn = false;
			const rtSurface_t cSurf = RtResolveSurface( cInst, cLocalSurf, cIsDyn );
			const float cFoot = q.CandidateTriangleRayT() * 0.01;
			if( RtAlphaPasses( cIsDyn, cSurf.info.z, cInst.meta.y, cTri, q.CandidateTriangleBarycentrics(), cFoot ) )
			{
				q.CommitNonOpaqueTriangleHit();
			}
		}
	}
	if( q.CommittedStatus() != COMMITTED_TRIANGLE_HIT )
	{
		outInstanceId = 0u;
		outPrimitiveIndex = 0u;
		outBary = float2( 0.0, 0.0 );
		outRayT = 0.0;
		return false;
	}
	outInstanceId = q.CommittedInstanceID();
	outPrimitiveIndex = q.CommittedPrimitiveIndex();
	outBary = q.CommittedTriangleBarycentrics();
	outRayT = q.CommittedRayT();
	return true;
}

[numthreads( 64, 1, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID )
{
	const uint idx = dispatchId.y * 65536u + dispatchId.x;
	const uint missCount = t_MissCounter[0];
	if( idx >= missCount )
	{
		return;
	}

	const uint packed = t_MissList[idx];
	const int2 h = int2( int( packed & 0xFFFFu ), int( packed >> 16u ) );
	const int2 pixel = min( h * 2, int2( g_Ssr.viewSize.xy ) - 1 );

	const float z0 = SsrRtLoadDepth0( g_Ssr, t_Depth0, pixel );
	const float4 normalRoughness = SsrRtLoadNormalRoughness( g_Ssr, t_Normals, pixel );
	const float3 position = SsrRtUnproject( g_Ssr, float3( float2( pixel ) + 0.5, z0 ) );
	const float3 surfNormal = normalRoughness.xyz;
	const float3 toPixel = normalize( position - g_Ssr.eye.xyz );
	const float distance0 = SsrRtDistance( g_Ssr, z0 );
	const float3 depthGeomN = RtReconstructDepthGeomNormal( pixel, position, distance0, surfNormal );

	float3 dir = reflect( toPixel, surfNormal );
	const float gDotD = dot( dir, depthGeomN );
	if( gDotD < 0.02 )
	{
		dir = normalize( dir + depthGeomN * ( 0.02 - gDotD ) );
	}
	const float3 origin = position + depthGeomN * max( g_Ssr.parms1.y * distance0, g_Rt.rtParms1.x );

	RayDesc ray;
	ray.Origin = origin;
	ray.Direction = dir;
	ray.TMin = 0.02;
	ray.TMax = g_Rt.rtParms0.z;

	uint hitInstId, hitPrimIdx;
	float2 hitBary;
	float tHit;
	bool hit = RtTracePrimary( ray, hitInstId, hitPrimIdx, hitBary, tHit );

	// Skip near-start same-surface bump self-hits matching ssr_trace.cs.hlsl
	if( hit )
	{
		const float startFoot = 2.0 * distance0 / max( g_Ssr.parms2.w, 1.0 );
		if( tHit < startFoot )
		{
			const rtInstanceData_t firstInst = t_Instances[hitInstId];
			const uint firstTri = firstInst.meta.x + hitPrimIdx;
			const float3 firstHitGeomN = RtTransformNormal( firstInst.modelToWorld, t_Tris[firstTri].xyz );
			if( abs( dot( firstHitGeomN, surfNormal ) ) > 0.95 )
			{
				const float nextTMin = tHit + max( 0.02, 0.001 * tHit );
				if( nextTMin < ray.TMax )
				{
					ray.TMin = nextTMin;
					hit = RtTracePrimary( ray, hitInstId, hitPrimIdx, hitBary, tHit );
				}
				else
				{
					hit = false;
				}
			}
		}
	}

	const int debugMode = int( g_Rt.rtParms0.w + 0.5 );
	if( !hit )
	{
		if( debugMode == 1 )
		{
			RtWriteDebug2x2( h, float4( 0.0, 0.2, 1.0, 1.0 ) );
		}
		else if( debugMode == 3 )
		{
			RtWriteDebug2x2( h, float4( 0.0, 0.05, 0.2, 1.0 ) );
		}
		else if( debugMode == 2 )
		{
			u_Trace[h] = float4( 0.0, 0.0, 0.0, 0.0 );
		}
		return;
	}

	if( debugMode == 1 )
	{
		RtWriteDebug2x2( h, float4( 1.0, 0.0, 1.0, 1.0 ) );
		return;
	}

	const rtInstanceData_t inst = t_Instances[hitInstId];
	const uint tri = inst.meta.x + hitPrimIdx;
	const float4 triRec = t_Tris[tri];
	bool surfIsDyn = false;
	const rtSurface_t surf = RtResolveSurface( inst, asuint( triRec.w ), surfIsDyn );
	const float3 hitPos = origin + dir * tHit;

	const float3 b = RtBary3( hitBary );
	const uint3 vi = t_TriVerts[tri].xyz;
	const rtVertex_t v0 = t_Vertexes[inst.meta.y + vi.x];
	const rtVertex_t v1 = t_Vertexes[inst.meta.y + vi.y];
	const rtVertex_t v2 = t_Vertexes[inst.meta.y + vi.z];

	const float2 st0 = float2( v0.normalS.w, v0.tangentT.w );
	const float2 st1 = float2( v1.normalS.w, v1.tangentT.w );
	const float2 st2 = float2( v2.normalS.w, v2.tangentT.w );
	const float2 st = b.x * st0 + b.y * st1 + b.z * st2;
	const float4 vcol = b.x * RtUnpackColor( v0.color ) + b.y * RtUnpackColor( v1.color ) + b.z * RtUnpackColor( v2.color );

	const float3 p0W = RtTransformPoint( inst.modelToWorld, v0.pos );
	const float3 p1W = RtTransformPoint( inst.modelToWorld, v1.pos );
	const float3 p2W = RtTransformPoint( inst.modelToWorld, v2.pos );
	const float worldArea = length( cross( p1W - p0W, p2W - p0W ) );
	const float uvArea = abs( ( st1.x - st0.x ) * ( st2.y - st0.y ) - ( st2.x - st0.x ) * ( st1.y - st0.y ) );
	const float stPerUnit = sqrt( uvArea / max( worldArea, 1e-12 ) );
	const float rayFootprint = ( distance0 + tHit ) * max( normalRoughness.w * 0.25, 0.002 );

	const float3 localT = b.x * v0.tangentT.xyz + b.y * v1.tangentT.xyz + b.z * v2.tangentT.xyz;
	const float3 localB = b.x * v0.bitangent.xyz + b.y * v1.bitangent.xyz + b.z * v2.bitangent.xyz;
	const float3 localN = b.x * v0.normalS.xyz + b.y * v1.normalS.xyz + b.z * v2.normalS.xyz;
	float3 worldGeomN = RtTransformNormal( inst.modelToWorld, triRec.xyz );
	if( dot( worldGeomN, dir ) > 0.0 )
	{
		worldGeomN = -worldGeomN;
	}
	const float3 wVN = RtTransformNormal( inst.modelToWorld, localN );
	const bool flipNormal = ( dot( wVN, worldGeomN ) < 0.0 );

	float3 hitColor = float3( 0.0, 0.0, 0.0 );
	float3 debugNormal = worldGeomN;

	const uint numInter = surf.info.y & RT_SURF_COUNT_MASK;
	const bool receivesLight = ( surf.info.y & RT_SURF_RECEIVES_LIGHT ) != 0u;
	const uint areaIdx = inst.meta.z;
	const uint surfSpectrum = surf.extra.y & 0xFFFFu;
	const uint lastInter = surf.info.x + numInter;

	for( uint g = surf.info.x; g < lastInter; g++ )
	{
		rtInter_t I;
		if( surfIsDyn )
		{
			I = t_DynInters[g];
		}
		else
		{
			I = t_Inters[g];
		}
		const float2 bumpUV = RtStageUV( st, I.bumpS, I.bumpT );
		const float2 baseUV = RtStageUV( st, I.diffuseS, I.diffuseT );
		const float2 specUV = RtStageUV( st, I.specularS, I.specularT );
		const float texScale = max( length( I.diffuseS.xy ), length( I.diffuseT.xy ) );
		const float texLod = clamp( log2( max( rayFootprint * stPerUnit * texScale * 512.0, 1.0 ) ), 0.0, 6.0 );

		const float4 bumpMap = t_Tex2D[NonUniformResourceIndex( I.images.x )].SampleLevel( s_Material, bumpUV, texLod );
		const float4 YCoCG = t_Tex2D[NonUniformResourceIndex( I.images.y )].SampleLevel( s_Material, baseUV, texLod );
		const float4 specMapSRGB = t_Tex2D[NonUniformResourceIndex( I.images.z )].SampleLevel( s_Material, specUV, texLod );
		const float3 diffuseMap = sRGBToLinearRGB( ConvertYCoCgToRGB( YCoCG ) );

		float3 localBump;
		localBump.xy = bumpMap.wy - 0.5;
		localBump.z = sqrt( abs( dot( localBump.xy, localBump.xy ) - 0.25 ) );
		localBump = normalize( localBump );

		float3 nModel = localBump.x * localT + localBump.y * localB + localBump.z * localN;
		if( flipNormal )
		{
			nModel = -nModel;
		}
		const float3 worldN = RtTransformNormal( inst.modelToWorld, nModel );
		debugNormal = worldN;

		const float rNorm = normalRoughness.w;
		const float specAAAdd = min( NormalVarianceKernel( bumpMap.x ) + 0.00035 + 0.02 * ( rNorm * rNorm ) * ( rNorm * rNorm ), 0.18 );
		const bool isPBR = ( I.images.w & RT_INTER_PBR ) != 0u;
		float3 diffuseColor;
		const float3 diffuseNoSpec = diffuseMap;
		float3 specularColor;
		float hitRoughness;
		if( isPBR )
		{
			hitRoughness = ApplySpecularAA( max( 0.045, specMapSRGB.r ), specAAAdd );
			const float metallic = specMapSRGB.g;
			diffuseColor = diffuseMap * ( 1.0 - metallic );
			specularColor = lerp( float3( 0.04, 0.04, 0.04 ), diffuseMap, metallic );
		}
		else
		{
			diffuseColor = diffuseMap;
			PBRFromSpecmap( specMapSRGB.rgb, specularColor, hitRoughness, 0.3 );
			hitRoughness = ApplySpecularAA( hitRoughness, specAAAdd );
		}
		const float rr = hitRoughness * hitRoughness;
		const float energyFactor = 1.0 / max( EnvBRDFEnergyApprox( hitRoughness, 0.0 ), 1e-3 ) - 1.0;
		const float3 vcolMod = vcol.rgb * I.vertexColor.x + I.vertexColor.y;

		const float3 gridIrr = ( areaIdx < g_Rt.counts.y ) ? RtEvaluateLightGrid( t_GridAreas[areaIdx], hitPos, worldN ) : ( g_Rt.rtParms1.z.xxx * g_Rt.rtParms1.w );
		hitColor += diffuseColor * I.diffuseColor.rgb * gridIrr * vcolMod;

		if( receivesLight )
		{
			const float4 P4 = float4( hitPos, 1.0 );
			const float3 V = -dir;
			const float vdotN = clamp( dot( worldN, V ), 0.001, 1.0 );
			uint lightHits = 0u;

			for( uint li = 0u; li < g_Rt.counts.x && lightHits < RT_MAX_LIGHTS_PER_HIT; li++ )
			{
				const rtLight_t L = t_RtLights[li];
				if( ( L.meta.x >> 16u ) != surfSpectrum )
				{
					continue;
				}
				if( any( hitPos < L.boundsMin.xyz ) || any( hitPos > L.boundsMax.xyz ) )
				{
					continue;
				}
				if( !RtLightReachesInstance( li, inst ) )
				{
					continue;
				}
				const float projS = dot( P4, L.lightProject[0] );
				const float projT = dot( P4, L.lightProject[1] );
				const float projQ = dot( P4, L.lightProject[2] );
				const float fallS = dot( P4, L.lightProject[3] );
				const bool hasMatrix = ( L.meta.x & RT_LIGHT_MATRIX ) != 0u;
				const float volS = hasMatrix ? dot( P4, L.volumeS ) : projS;
				const float volT = hasMatrix ? dot( P4, L.volumeT ) : projT;
				if( !RtPlanesHold( volS, volT, projQ, fallS ) )
				{
					continue;
				}

				float3 lightColor;
				if( ( L.meta.x & RT_LIGHT_EMITTER ) != 0u )
				{
					bool emEarlyOut = false;
					float3 emFallRGB;
					float3 emProjRGB;
					EMEvaluateFootprint( float4( fallS, 0.5, 0.0, 1.0 ), float4( projS, projT, 0.0, projQ ), float3( 0.0, 0.0, 0.0 ),
										 L.emitter[0], L.emitter[1], L.emitter[2], emFallRGB, emProjRGB, emEarlyOut );
					if( emEarlyOut )
					{
						continue;
					}
					lightColor = emProjRGB * emFallRGB * L.color.rgb;
				}
				else
				{
					const float invQ = 1.0 / projQ;
					const float2 projUV = float2( projS, projT ) * invQ;
					const float2 fallUV = float2( fallS, 0.5 );
					const float4 projTex = t_Tex2D[NonUniformResourceIndex( L.meta.z )].SampleLevel( s_LightBorder, projUV, 0.0 );
					const float4 fallTex = t_Tex2D[NonUniformResourceIndex( L.meta.w )].SampleLevel( s_LightBorder, fallUV, 0.0 );
					lightColor = sRGBToLinearRGB( projTex.rgb * fallTex.rgb ) * L.color.rgb;
				}
				if( dot( lightColor, lightColor ) <= 1e-8 )
				{
					continue;
				}

				if( ( L.meta.x & RT_LIGHT_AMBIENT ) != 0u )
				{
					hitColor += diffuseNoSpec * I.diffuseColor.rgb * lightColor * vcolMod;
					continue;
				}

				const bool parallel = ( L.meta.x & RT_LIGHT_PARALLEL ) != 0u;
				const bool isPointLight = ( L.meta.x & RT_LIGHT_POINT ) != 0u && !parallel;
				const float3 toLight = L.originInvRadiusSq.xyz - hitPos;
				const float lightDist = length( toLight );
				const float3 Lvec = ( lightDist > 1e-4 ) ? ( toLight / lightDist ) : float3( 0.0, 0.0, 1.0 );
				const float ldotN = saturate( dot( worldN, Lvec ) );
				const float gdotL = dot( worldGeomN, Lvec );
				const float facingGate = saturate( 1.0 + 8.0 * gdotL );
				if( ldotN <= 0.0 || facingGate <= 0.0 )
				{
					continue;
				}

				if( ( L.meta.x & RT_LIGHT_SHADOWS ) != 0u )
				{
					if( gdotL <= 0.0 )
					{
						continue;
					}
					const float3 shadowOrigin = hitPos + worldGeomN * g_Rt.rtParms1.y;
					float maxSDist;
					if( parallel )
					{
						maxSDist = RtRayBoxExit( shadowOrigin, Lvec, L.boundsMin.xyz, L.boundsMax.xyz );
					}
					else
					{
						float endMargin = g_Rt.rtParms1.y;
						if( isPointLight )
						{
							const float dom = max( max( abs( Lvec.x ), abs( Lvec.y ) ), max( abs( Lvec.z ), 1e-4 ) );
							endMargin = max( endMargin, ( 8.0 / 0.999 ) / dom );
						}
						maxSDist = max( lightDist - dot( worldGeomN, Lvec ) * g_Rt.rtParms1.y - endMargin, 0.0 );
					}
					if( !RtShadowRay( shadowOrigin, Lvec, maxSDist, L.meta.y ) )
					{
						continue;
					}
				}

				const float3 hv = V + Lvec;
				const float hvLen2 = dot( hv, hv );
				const float3 H = ( hvLen2 > 1e-8 ) ? ( hv * rsqrt( hvLen2 ) ) : worldN;
				const float hdotN = saturate( dot( worldN, H ) );
				const float vdotH = saturate( dot( V, H ) );
				const float D = Distribution_GGX( hdotN, rr );
				const float Vis = Visibility_SmithGGXHammon( vdotN, ldotN, rr );
				const float3 F = Fresnel_Schlick( specularColor, vdotH );
				float3 specLight = D * Vis * F * ldotN * I.specularColor.rgb * ( isPBR ? 1.0 : PI );
				specLight = min( specLight * ( 1.0 + specularColor * energyFactor ), float3( 12.0, 12.0, 12.0 ) );

				const bool noSpec = ( L.meta.x & RT_LIGHT_NOSPECULAR ) != 0u;
				if( noSpec )
				{
					specLight = float3( 0.0, 0.0, 0.0 );
				}
				const float3 dCol = noSpec ? diffuseNoSpec : diffuseColor;
				float3 diffLight = dCol * ldotN * I.diffuseColor.rgb;
				if( isPBR && !noSpec && any( I.specularColor.rgb > 0.0 ) )
				{
					diffLight *= saturate( 1.0 - F );
				}
				hitColor += ( diffLight + specLight ) * facingGate * lightColor * vcolMod;
				lightHits++;
			}
		}
	}

	const uint lastStage = surf.info.w + surf.extra.x;
	for( uint si = surf.info.w; si < lastStage; si++ )
	{
		rtStage_t S;
		if( surfIsDyn )
		{
			S = t_DynStages[si];
		}
		else
		{
			S = t_Stages[si];
		}
		const float4 src = RtEvaluateStage( S, st, stPerUnit, rayFootprint, vcol, dir );
		hitColor = RtBlend( hitColor, src, S.image.y );
	}

	// Blend lights (after unlit stages, matching BlendLight() raster order & lightgrid_shade.cs.hlsl)
	const uint totalLights = g_Rt.counts.x + g_Rt.counts2.x;
	if( receivesLight && g_Rt.counts2.x > 0u )
	{
		const float4 P4 = float4( hitPos, 1.0 );
		for( uint bi = g_Rt.counts.x; bi < totalLights; bi++ )
		{
			const rtLight_t BL = t_RtLights[bi];
			if( ( BL.meta.x >> 16u ) != surfSpectrum )
			{
				continue;
			}
			if( any( hitPos < BL.boundsMin.xyz ) || any( hitPos > BL.boundsMax.xyz ) )
			{
				continue;
			}
			if( !RtLightReachesInstance( bi, inst ) )
			{
				continue;
			}
			const float projS = dot( P4, BL.lightProject[0] );
			const float projT = dot( P4, BL.lightProject[1] );
			const float projQ = dot( P4, BL.lightProject[2] );
			const float fallS = dot( P4, BL.lightProject[3] );
			if( !RtPlanesHold( projS, projT, projQ, fallS ) )
			{
				continue;
			}
			const float2 projUV = float2( projS, projT ) / projQ;
			const float2 fallUV = float2( fallS, 0.5 );
			const float4 projTex = t_Tex2D[NonUniformResourceIndex( BL.meta.z )].SampleLevel( s_LinearClamp, projUV, 0.0 );
			const float4 fallTex = t_Tex2D[NonUniformResourceIndex( BL.meta.w )].SampleLevel( s_LinearClamp, fallUV, 0.0 );
			const float4 bsrc = sRGBAToLinearRGBA( projTex * fallTex * BL.color );
			hitColor = RtBlend( hitColor, bsrc, BL.meta.y );
		}
	}

	if( debugMode == 3 )
	{
		RtWriteDebug2x2( h, float4( saturate( debugNormal * 0.5 + 0.5 ), 1.0 ) );
		return;
	}

	hitColor = RtApplyFroxelFog( origin, hitPos, hitColor );
	hitColor = clamp( hitColor, 0.0, RT_COLOR_CEILING );
	if( any( isnan( hitColor ) ) || any( isinf( hitColor ) ) )
	{
		hitColor = float3( 0.0, 0.0, 0.0 );
	}

	const float maxRough = min( g_Ssr.parms0.y, g_Rt.rtParms0.x );
	const float rtRoughFade = 1.0 - smoothstep( 0.5 * maxRough, max( maxRough, 1e-4 ), normalRoughness.w );
	const float rtEndFade = 1.0 - smoothstep( 0.8, 1.0, saturate( tHit / max( ray.TMax, 1e-4 ) ) );
	const float rtConf = rtRoughFade * rtEndFade;

	const float4 ssrVal = u_Trace[h];
	const float thresh = max( g_Rt.rtParms0.y, 1e-4 );
	const float ssrA = ( debugMode == 2 ) ? 0.0 : ssrVal.a;
	const float ssrW = ( debugMode == 2 ) ? 0.0 : saturate( ssrA / thresh );
	const float3 ssrCol = ( ssrA > 1e-5 ) ? ( ssrVal.rgb / ssrA ) : float3( 0.0, 0.0, 0.0 );
	const float3 merged = lerp( hitColor, ssrCol, ssrW );
	const float mergedConf = lerp( rtConf, max( ssrA, rtConf ), ssrW );
	u_Trace[h] = float4( merged * mergedConf, mergedConf );
}
