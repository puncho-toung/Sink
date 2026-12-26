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
#include "lightkeys.inc.hlsl"
#include "lightlists.inc.hlsl"
#include "vogel.inc.hlsl"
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
TextureCube						t_RadianceCube0	: register( t28 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_RadianceCube1	: register( t29 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_RadianceCube2	: register( t30 VK_DESCRIPTOR_SET( 0 ) );
Texture2D						t_BrdfLut		: register( t31 VK_DESCRIPTOR_SET( 0 ) );
TextureCube						t_DepthCube0	: register( t32 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtDualLayer_t>	t_DualLayers	: register( t33 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtDualLayer_t>	t_DynDualLayers	: register( t34 VK_DESCRIPTOR_SET( 0 ) );
Texture2D<float4>				t_Chain			: register( t35 VK_DESCRIPTOR_SET( 0 ) );	// _ssrColor: last frame's picture, 6 levels ( read only when shadeParms.w holds 2: RtScreenBounce )
StructuredBuffer<rtLightCull_t>	t_RtLightCull	: register( t36 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtVertex_t>	t_AnimVertexes	: register( t37 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<shadowRow_t>	t_ShadowRows	: register( t38 VK_DESCRIPTOR_SET( 0 ) );
Texture2D						t_ShadowAtlas	: register( t39 VK_DESCRIPTOR_SET( 0 ) );
Texture2D						t_ShadowCacheAtlas : register( t40 VK_DESCRIPTOR_SET( 0 ) );
ByteAddressBuffer				t_PreSkinVertexes : register( t41 VK_DESCRIPTOR_SET( 0 ) );
#define NUM_RADIANCE_MIPS 10

SamplerState					s_Material		: register( s0 VK_DESCRIPTOR_SET( 0 ) );
SamplerState					s_LightBorder	: register( s1 VK_DESCRIPTOR_SET( 0 ) );
SamplerState					s_LinearClamp	: register( s2 VK_DESCRIPTOR_SET( 0 ) );
SamplerState					s_ZeroAlpha		: register( s3 VK_DESCRIPTOR_SET( 0 ) );
SamplerComparisonState			s_ShadowCompare	: register( s4 VK_DESCRIPTOR_SET( 0 ) );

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

float2 RtUnpackSnorm16x2( uint packed )
{
	const int lo = int( packed << 16u ) >> 16;
	const int hi = int( packed ) >> 16;
	return float2( max( float( lo ) * ( 1.0 / 32767.0 ), -1.0 ), max( float( hi ) * ( 1.0 / 32767.0 ), -1.0 ) );
}

float3 RtLoadPreSkinPos( uint vertIdx )
{
	return asfloat( t_PreSkinVertexes.Load3( vertIdx * 32u ) );
}

rtVertex_t RtLoadPreSkinVert( uint vertIdx )
{
	const uint byteOff = vertIdx * 32u;
	const uint4 w0 = t_PreSkinVertexes.Load4( byteOff );
	const uint4 w1 = t_PreSkinVertexes.Load4( byteOff + 16u );

	const float3 pos = asfloat( w0.xyz );
	const float2 st = float2( f16tof32( w0.w & 0xFFFFu ), f16tof32( w0.w >> 16u ) );
	const float2 nXY = RtUnpackSnorm16x2( w1.x );
	const float2 nZW = RtUnpackSnorm16x2( w1.y );
	const float2 tXY = RtUnpackSnorm16x2( w1.z );
	const float2 tZW = RtUnpackSnorm16x2( w1.w );

	float3 outN = float3( nXY, nZW.x );
	const float nLen2 = dot( outN, outN );
	outN = ( nLen2 > 1e-20 ) ? ( outN * rsqrt( nLen2 ) ) : float3( 0.0, 0.0, 1.0 );

	float3 outT = float3( tXY, tZW.x );
	const float tLen2 = dot( outT, outT );
	outT = ( tLen2 > 1e-20 ) ? ( outT * rsqrt( tLen2 ) ) : float3( 1.0, 0.0, 0.0 );

	const float signB = ( tZW.y >= 0.0 ) ? 1.0 : -1.0;
	const float3 rawB = cross( outN, outT );
	const float bLen2 = dot( rawB, rawB );
	const float3 outB = ( bLen2 > 1e-20 ) ? ( rawB * rsqrt( bLen2 ) * signB ) : float3( 0.0, 0.0, 0.0 );

	rtVertex_t v;
	v.pos = pos;
	v.color = 0xFFFFFFFFu;
	v.normalS = float4( outN, st.x );
	v.tangentT = float4( outT, st.y );
	v.bitangent = float4( outB, 0.0 );
	return v;
}

rtVertex_t RtLoadVertex( uint firstVertexMeta, uint localVert )
{
	const uint baseVert = firstVertexMeta & RT_VERT_INDEX_MASK;
	if( ( firstVertexMeta & RT_PRESKIN_VERT_BIT ) != 0u )
	{
		return RtLoadPreSkinVert( baseVert + localVert );
	}
	if( ( firstVertexMeta & RT_ANIM_VERT_BIT ) != 0u )
	{
		return t_AnimVertexes[baseVert + localVert];
	}
	return t_Vertexes[baseVert + localVert];
}

float3 RtComputeWorldGeomNormal( rtInstanceData_t inst, uint tri, float3 staticLocalN )
{
	if( ( inst.meta.y & RT_PRESKIN_VERT_BIT ) != 0u )
	{
		const uint3 vi = t_TriVerts[tri].xyz;
		const uint baseVert = inst.meta.y & RT_VERT_INDEX_MASK;
		const float3 p0 = RtLoadPreSkinPos( baseVert + vi.x );
		const float3 p1 = RtLoadPreSkinPos( baseVert + vi.y );
		const float3 p2 = RtLoadPreSkinPos( baseVert + vi.z );
		const float3 localGn = cross( p2 - p0, p1 - p0 );
		if( dot( localGn, localGn ) > 1e-20 )
		{
			return RtTransformNormal( inst.modelToWorld, localGn );
		}
		return RtTransformNormal( inst.modelToWorld, RtLoadPreSkinVert( baseVert + vi.x ).normalS.xyz );
	}
	if( ( inst.meta.y & RT_ANIM_VERT_BIT ) == 0u )
	{
		return RtTransformNormal( inst.modelToWorld, staticLocalN );
	}
	const uint3 vi = t_TriVerts[tri].xyz;
	const uint baseVert = inst.meta.y & RT_VERT_INDEX_MASK;
	const float3 p0 = t_AnimVertexes[baseVert + vi.x].pos;
	const float3 p1 = t_AnimVertexes[baseVert + vi.y].pos;
	const float3 p2 = t_AnimVertexes[baseVert + vi.z].pos;
	const float3 localGn = cross( p2 - p0, p1 - p0 );
	if( dot( localGn, localGn ) > 1e-20 )
	{
		return RtTransformNormal( inst.modelToWorld, localGn );
	}
	return RtTransformNormal( inst.modelToWorld, t_AnimVertexes[baseVert + vi.x].normalS.xyz );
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

bool RtAlphaPasses( bool isDyn, uint alphaIndex, uint firstVertex, float4 modelToWorld[3], uint tri, float2 bary, float footprint )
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
	const rtVertex_t v0 = RtLoadVertex( firstVertex, vi.x );
	const rtVertex_t v1 = RtLoadVertex( firstVertex, vi.y );
	const rtVertex_t v2 = RtLoadVertex( firstVertex, vi.z );
	const float2 st0 = float2( v0.normalS.w, v0.tangentT.w );
	const float2 st1 = float2( v1.normalS.w, v1.tangentT.w );
	const float2 st2 = float2( v2.normalS.w, v2.tangentT.w );
	const float2 st = b.x * st0 + b.y * st1 + b.z * st2;
	const float2 uv = RtStageUV( st, A.s, A.t );
	float lod = 0.0;
	if( footprint > 0.0 )
	{
		const float3 e1W = RtTransformVector( modelToWorld, v1.pos - v0.pos );
		const float3 e2W = RtTransformVector( modelToWorld, v2.pos - v0.pos );
		const float worldArea = length( cross( e1W, e2W ) );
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

#define RT_STAGE_LINEAR_COLOR			( 1u << 14 )	// WP-EMISSIVE (SFX-D2): S.color.rgb is physical linear HDR; decode tex & vc separately

float4 RtEvaluateStageEx( rtStage_t S, float2 st, float stPerUnit, float footprint, float4 vcol, float3 relDir, out float outTexAlpha )
{
	if( ( S.image.y & RT_STAGE_CUBE ) != 0u )
	{
		outTexAlpha = 1.0;
		const float3 dir = float3( dot( S.s.xyz, relDir ), dot( S.t.xyz, relDir ), dot( S.cube.xyz, relDir ) );
		const float4 tex = RtSampleSkyCube( S.image.x, S.image.z, dir );
		return sRGBAToLinearRGBA( tex ) * ( ( vcol * S.vertexColor.x + S.vertexColor.y ) * S.color );
	}
	const float2 uv = RtStageUV( st, S.s, S.t );
	const float scale = max( length( S.s.xy ), length( S.t.xy ) );
	const float lod = clamp( log2( max( footprint * stPerUnit * scale * float( max( S.image.w, 1u ) ), 1e-6 ) ), 0.0, 8.0 );
	const float4 tex = RtSampleTex2D( S.image.x, S.image.z, uv, lod );
	outTexAlpha = tex.a;
	const float4 vc = vcol * S.vertexColor.x + S.vertexColor.y;
	float4 c;
	if( ( S.image.y & RT_STAGE_LINEAR_COLOR ) != 0u )
	{
		c = float4( sRGBToLinearRGB( tex.rgb ) * sRGBToLinearRGB( vc.rgb ) * S.color.rgb, saturate( tex.a * vc.a * S.color.a ) );
	}
	else
	{
		c = sRGBAToLinearRGBA( tex * vc * S.color );
	}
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

float4 RtEvaluateStage( rtStage_t S, float2 st, float stPerUnit, float footprint, float4 vcol, float3 relDir )
{
	float unusedTexAlpha = 1.0;
	return RtEvaluateStageEx( S, st, stPerUnit, footprint, vcol, relDir, unusedTexAlpha );
}

float3 RtEvaluateLightGrid( rtGridArea_t G, float3 hitPosRel, float3 worldN )
{
	if( G.image.y == 0u )
	{
		return g_Rt.rtParms1.z.xxx;
	}
	const float2 normalizedOctCoord = octEncode( worldN );
	float2 normalizedOctCoordZeroOne = ( normalizedOctCoord + 1.0 ) * 0.5;
	const int3 lightGridBounds = int3( G.bounds.xyz );
	if( lightGridBounds.x <= 0 || lightGridBounds.y <= 0 || lightGridBounds.z <= 0 )
	{
		return g_Rt.rtParms1.z.xxx;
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
		if( factor <= 1e-4 )
		{
			continue;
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
	return ( totalFactor > 0.0 ) ? irradiance : g_Rt.rtParms1.z.xxx;
}

float3 RtEvalShDiffuseL2( float4 c[9], float3 n )
{
	const float x = n.x;
	const float yv = n.y;
	const float z = n.z;
	const float x2 = x * x;
	const float y2 = yv * yv;
	const float z2 = z * z;

	float b[9];
	b[0] = 1.0 / ( 2.0 * sqrt( 3.1415927 ) );
	b[1] = -sqrt( 3.0 / ( 4.0 * 3.1415927 ) ) * yv;
	b[2] = sqrt( 3.0 / ( 4.0 * 3.1415927 ) ) * z;
	b[3] = -sqrt( 3.0 / ( 4.0 * 3.1415927 ) ) * x;
	b[4] = sqrt( 15.0 / ( 4.0 * 3.1415927 ) ) * yv * x;
	b[5] = -sqrt( 15.0 / ( 4.0 * 3.1415927 ) ) * yv * z;
	b[6] = sqrt( 5.0 / ( 16.0 * 3.1415927 ) ) * ( 3.0 * z2 - 1.0 );
	b[7] = -sqrt( 15.0 / ( 4.0 * 3.1415927 ) ) * x * z;
	b[8] = sqrt( 15.0 / ( 16.0 * 3.1415927 ) ) * ( x2 - y2 );

	const float A0 = 3.1415927;
	const float A1 = 3.1415927 * 2.0 / 3.0;
	const float A2 = 3.1415927 * 1.0 / 4.0;

	float3 r = c[0].rgb * b[0] * A0;
	r += ( c[1].rgb * b[1] + c[2].rgb * b[2] + c[3].rgb * b[3] ) * A1;
	r += ( c[4].rgb * b[4] + c[5].rgb * b[5] + c[6].rgb * b[6] + c[7].rgb * b[7] + c[8].rgb * b[8] ) * A2;
	return r;
}

float RtDualLayerHeightWeight( float hA, float hB, float mask, bool useHeight, float sharpness, float bias )
{
	const float m = saturate( mask );
	if( m <= 0.001 )
	{
		return 0.0;
	}
	if( !useHeight )
	{
		return m;
	}
	const float s = max( sharpness, 0.01 );
	const float a = hA + ( 1.0 - m );
	const float b = hB + m + bias;
	const float ma = max( a, b ) - s;
	const float wA = max( a - ma, 0.0 );
	const float wB = max( b - ma, 0.0 );
	const float sum = wA + wB;
	return ( sum > 1e-6 ) ? ( wB / sum ) : m;
}

float3 RtParallaxCorrectAndOcclude( float3 worldPos, float3 reflDir, float3 probeCentre, float probeFarDist, float roughness, float contactFloor, out float occlusion, out float hitDist )
{
	occlusion = 1.0;
	hitDist = probeFarDist;

	const int steps = max( 2, int( lerp( 8.0, 2.0, roughness ) ) );
	const float rawStep = probeFarDist / float( steps );
	const float seedDist = min( rawStep * 0.5, probeFarDist * 0.03 );
	const float stepLen = ( probeFarDist - seedDist ) / float( steps );

	float3 rayPos = worldPos + reflDir * seedDist;
	const float3 dSeed = rayPos - probeCentre;
	const float seedLen = length( dSeed );
	float prevScn = t_DepthCube0.SampleLevel( s_LinearClamp, dSeed / max( seedLen, 1e-5 ), 0.0 ).r;
	float prevDiff = seedLen - prevScn;

	const int bisectSteps = 3;
	const float bw = stepLen * exp2( -float( bisectSteps ) );
	const float maxJump = min( max( bw * 2.5, probeFarDist * 0.01 ), probeFarDist * 0.08 );
	const float maxScnDrop = max( bw * 1.5, probeFarDist * 0.006 );

	bool hasCliff = false;
	float cliffScn = 0.0;
	float3 lastFreePos = rayPos;
	float lastFreeDiff = prevDiff;
	float3 recovPos = rayPos;
	float recovDiff = 1e9;
	float3 fallbackPos = rayPos;
	float fallbackDiff = 1e9;

	for( int i = 0; i < steps; ++i )
	{
		const float3 nextPos = rayPos + reflDir * stepLen;
		const float3 d = nextPos - probeCentre;
		const float rayDist = length( d );
		const float scnDist = t_DepthCube0.SampleLevel( s_LinearClamp, d / max( rayDist, 1e-5 ), 0.0 ).r;
		const float diff = rayDist - scnDist;

		if( diff <= 0.0 )
		{
			hasCliff = false;
			lastFreePos = nextPos;
			lastFreeDiff = diff;
			recovDiff = 1e9;
			fallbackDiff = 1e9;
		}
		else if( prevDiff <= 0.0 && diff > 0.0 )
		{
			float3 loPos = rayPos;
			float3 hiPos = nextPos;
			float loDiff = prevDiff;
			float hiDiff = diff;
			float loScn = prevScn;
			float hiScn = scnDist;

			[unroll]
			for( int bi = 0; bi < bisectSteps; ++bi )
			{
				const float3 midPos = 0.5 * ( loPos + hiPos );
				const float3 dm = midPos - probeCentre;
				const float midLen = length( dm );
				const float midScn = t_DepthCube0.SampleLevel( s_LinearClamp, dm / max( midLen, 1e-5 ), 0.0 ).r;
				const float midDiff = midLen - midScn;
				if( midDiff > 0.0 )
				{
					hiPos = midPos;
					hiDiff = midDiff;
					hiScn = midScn;
				}
				else
				{
					loPos = midPos;
					loDiff = midDiff;
					loScn = midScn;
				}
			}

			bool isCliff = ( ( hiDiff - loDiff ) > maxJump )
						|| ( ( loScn - hiScn ) > maxScnDrop )
						|| ( ( prevScn - scnDist ) > stepLen * 0.75 && ( loScn - hiScn ) > bw * 0.5 );
			if( !isCliff )
			{
				const float t = saturate( loDiff / min( loDiff - hiDiff, -1e-4 ) );
				const float3 hitPos = lerp( loPos, hiPos, t );
				const float3 afterPos = hitPos + reflDir * stepLen;
				const float3 da = afterPos - probeCentre;
				const float afterLen = length( da );
				const float afterScn = t_DepthCube0.SampleLevel( s_LinearClamp, da / max( afterLen, 1e-5 ), 0.0 ).r;
				if( ( afterLen - afterScn ) > 0.0 && ( afterScn - hiScn ) <= stepLen * 0.5 )
				{
					hitDist = length( hitPos - worldPos );
					const float contactRange = ( contactFloor > 0.0 ) ? min( probeFarDist * 0.15, 64.0 ) : ( probeFarDist * 0.5 );
					occlusion = lerp( contactFloor, 1.0, saturate( hitDist / max( contactRange, 1e-4 ) ) );
					const float3 hitD = hitPos - probeCentre;
					return hitD / max( length( hitD ), 1e-5 );
				}
				isCliff = true;
			}
			if( isCliff )
			{
				hasCliff = true;
				cliffScn = scnDist;
				lastFreePos = rayPos;
				lastFreeDiff = prevDiff;
				recovDiff = 1e9;
				fallbackPos = nextPos;
				fallbackDiff = diff;
			}
		}
		else if( hasCliff )
		{
			if( scnDist > cliffScn + stepLen * 0.35 )
			{
				if( diff < recovDiff )
				{
					recovDiff = diff;
					recovPos = nextPos;
				}
			}
			else
			{
				cliffScn = min( cliffScn, scnDist );
			}
			if( diff < fallbackDiff )
			{
				fallbackDiff = diff;
				fallbackPos = nextPos;
			}
		}

		rayPos = nextPos;
		prevDiff = diff;
		prevScn = scnDist;
	}

	if( hasCliff && ( recovDiff < 1e8 || fallbackDiff < 1e8 ) )
	{
		const bool useRecov = ( recovDiff < 1e8 );
		const float endDiff = useRecov ? recovDiff : fallbackDiff;
		const float3 endPos = useRecov ? recovPos : fallbackPos;
		const float t = saturate( lastFreeDiff / min( lastFreeDiff - endDiff, -1e-4 ) );
		const float3 hitPos = lerp( lastFreePos, endPos, t );
		hitDist = length( hitPos - worldPos );
		const float contactRange = ( contactFloor > 0.0 ) ? min( probeFarDist * 0.15, 64.0 ) : ( probeFarDist * 0.5 );
		occlusion = lerp( contactFloor, 1.0, saturate( hitDist / max( contactRange, 1e-4 ) ) );
		const float3 hitD = hitPos - probeCentre;
		return hitD / max( length( hitD ), 1e-5 );
	}
	return reflDir;
}

float3 RtApplyFroxelFog( float3 origin, float3 hitPos, float3 color )
{
	if( froxelFogParms.fogParms.x <= 0.0 || froxelFogParms.fogParms.y != 0.0 )
	{
		return color;
	}
	float3 segIn = float3( 0.0, 0.0, 0.0 );
	float segT = 1.0;
	FroxelMarchReflectedSegment( t_FroxelResolved, origin, hitPos, 4, segIn, segT );
	return color * segT + segIn;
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
	const uint numInstAreas = inst.extra.w & 0x7FFFFFFFu;
	if( words == 0u || numInstAreas == 0u )
	{
		return true;
	}
	const uint lightBase = lightIdx * words;
	for( uint ai = 0u; ai < numInstAreas; ai++ )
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

bool RtLightCullReachesInstance( uint lightIdx, rtLightCull_t lc, rtInstanceData_t inst )
{
	const uint words = g_Rt.counts2.y;
	const uint numInstAreas = inst.extra.w & 0x7FFFFFFFu;
	if( words == 0u || numInstAreas == 0u )
	{
		return true;
	}
	const uint singleArea = inst.meta.z >> 16u;
	if( singleArea != RT_AREA_NONE )
	{
		const uint wordIdx = singleArea >> 5u;
		if( wordIdx == 0u )
		{
			return ( lc.meta.y & ( 1u << singleArea ) ) != 0u;
		}
		return wordIdx < words && ( t_LightAreas[lightIdx * words + wordIdx] & ( 1u << ( singleArea & 31u ) ) ) != 0u;
	}
	return RtLightReachesInstance( lightIdx, inst );
}

uint RtPointLightFace( float3 toLight )
{
	float best = -toLight.x;
	uint face = 0u;
	if( toLight.x > best )
	{
		best = toLight.x;
		face = 1u;
	}
	if( -toLight.y > best )
	{
		best = -toLight.y;
		face = 2u;
	}
	if( toLight.y > best )
	{
		best = toLight.y;
		face = 3u;
	}
	if( -toLight.z > best )
	{
		best = -toLight.z;
		face = 4u;
	}
	if( toLight.z > best )
	{
		best = toLight.z;
		face = 5u;
	}
	return face;
}

bool RtTryAtlasShadow( rtLight_t L, float3 hitPos, float3 worldGeomN, float3 toLight, float3 Lvec, int2 pixel, out float outShadow )
{
	outShadow = 1.0;
	if( ( uint( g_Rt.shadeParms.w + 0.5 ) & 4u ) == 0u )
	{
		return false;
	}
	if( L.boundsMin.w < -0.5 )
	{
		return false;
	}
	const uint atlasFlags = uint( L.boundsMax.w + 0.5 );
	if( ( atlasFlags & 1u ) == 0u )
	{
		return false;
	}

	// Frontend drops casters whose shadow bounds miss the main view frustum, so only
	// frustum-interior hits are guaranteed complete shadow coverage in the raster atlas.
	const float4 viewClip = SsrRtClip( g_Ssr, hitPos );
	if( viewClip.w < g_Ssr.eye.w || abs( viewClip.x ) > viewClip.w || abs( viewClip.y ) > viewClip.w || viewClip.z < 0.0 )
	{
		return false;
	}

	uint row = uint( L.boundsMin.w + 0.5 );
	const bool parallel = ( atlasFlags & 2u ) != 0u;
	if( parallel )
	{
		const uint cascades = uint( g_Rt.shadowBias.z + 0.5 );
		if( cascades == 0u )
		{
			return false;
		}
		const float viewDepth = viewClip.w;
		uint c = 0u;
		while( c + 1u < cascades && viewDepth >= t_ShadowRows[row + c].atlasRect.w )
		{
			c++;
		}
		row += c;
		if( viewDepth > t_ShadowRows[row].atlasRect.w )
		{
			return false;
		}
	}
	else if( ( atlasFlags & 4u ) != 0u )
	{
		row += RtPointLightFace( toLight );
	}

	const shadowRow_t R = t_ShadowRows[row];
	if( R.atlasRect.z < 0.0 )
	{
		return false;
	}

	const float gdotL = dot( worldGeomN, Lvec );
	const float3 Pshadow = hitPos + worldGeomN * ( ( gdotL > 0.0 ) ? g_Rt.rtParms1.x : 0.0 );
	const float4 P4 = float4( Pshadow, 1.0 );
	float4 proj;
	proj.x = dot( P4, R.worldToShadow[0] );
	proj.y = dot( P4, R.worldToShadow[1] );
	proj.z = dot( P4, R.worldToShadow[2] );
	proj.w = dot( P4, R.worldToShadow[3] );
	if( proj.w <= 1e-6 )
	{
		return false;
	}
	const float3 coord = proj.xyz / proj.w;
	if( coord.z <= 0.0 || coord.z >= 1.0 )
	{
		return false;
	}

	const bool useCache = ( R.atlasRect.x >= 1.5 );
	const float2 rectOrigin = float2( useCache ? ( R.atlasRect.x - 2.0 ) : R.atlasRect.x, R.atlasRect.y );
	const float texelSize = useCache ? g_Rt.shadowFilter.z : g_Rt.shadowFilter.y;
	const float clampPad = 0.55 * texelSize;
	if( R.atlasRect.z <= 2.0 * clampPad )
	{
		return false;
	}
	const float2 atlasUV = coord.xy * R.atlasRect.z + rectOrigin;
	const float2 tileMin = rectOrigin + clampPad;
	const float2 tileMax = rectOrigin + R.atlasRect.z - clampPad;
	if( any( atlasUV < tileMin ) || any( atlasUV > tileMax ) )
	{
		return false;
	}

	const float receiver = coord.z * ( parallel ? g_Rt.shadowBias.x : g_Rt.shadowBias.y );
	const float desiredSamples = ( L.spotDir.x > 0.0 ) ? L.spotDir.x : g_Rt.shadowFilter.x;
	const float stepScale = ( L.spotDir.w > 0.0 ) ? L.spotDir.w : 1.0;
	const float filterStep = texelSize * g_Rt.shadowFilter.w * stepScale;
	float shadow = 0.0;
	if( desiredSamples <= 1.5 || filterStep <= 0.0 )
	{
		shadow = useCache
			? t_ShadowCacheAtlas.SampleCmpLevelZero( s_ShadowCompare, atlasUV, receiver )
			: t_ShadowAtlas.SampleCmpLevelZero( s_ShadowCompare, atlasUV, receiver );
	}
	else
	{
		const float ign = frac( 52.9829189 * frac( dot( float2( pixel ), float2( 0.06711056, 0.00583715 ) ) ) );
		float sinPhi, cosPhi;
		sincos( ign * 6.2831853, sinPhi, cosPhi );
		if( useCache )
		{
			[unroll]
			for( uint si = 0u; si < 4u; ++si )
			{
				const float2 tapUV = clamp( atlasUV + VogelDiskOffset( si, 0.5, sinPhi, cosPhi ) * filterStep, tileMin, tileMax );
				shadow += t_ShadowCacheAtlas.SampleCmpLevelZero( s_ShadowCompare, tapUV, receiver );
			}
		}
		else
		{
			[unroll]
			for( uint si = 0u; si < 4u; ++si )
			{
				const float2 tapUV = clamp( atlasUV + VogelDiskOffset( si, 0.5, sinPhi, cosPhi ) * filterStep, tileMin, tileMax );
				shadow += t_ShadowAtlas.SampleCmpLevelZero( s_ShadowCompare, tapUV, receiver );
			}
		}
		shadow *= 0.25;
	}

	const float fade = parallel ? g_Rt.shadowBias.w : R.atlasRect.w;
	outShadow = saturate( max( shadow, fade ) );
	return true;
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
			if( ( cInst.extra.w & RT_INST_IS_ALPHA ) == 0u )
			{
				sq.CommitNonOpaqueTriangleHit();
				continue;
			}
			const uint cTri = cInst.meta.x + sq.CandidatePrimitiveIndex();
			const uint cLocalSurf = asuint( t_Tris[cTri].w );
			bool cIsDyn = false;
			const rtSurface_t cSurf = RtResolveSurface( cInst, cLocalSurf, cIsDyn );
			// Shadow rays keep mip 0 (footprint = 0.0, matching lightgrid_shade.cs.hlsl) to preserve crisp alpha-tested grate/foliage cutouts
			if( RtAlphaPasses( cIsDyn, cSurf.info.z, cInst.meta.y, cInst.modelToWorld, cTri, sq.CandidateTriangleBarycentrics(), 0.0 ) )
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
			if( RtAlphaPasses( cIsDyn, cSurf.info.z, cInst.meta.y, cInst.modelToWorld, cTri, q.CandidateTriangleBarycentrics(), cFoot ) )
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

bool RtQueryDecals(
	bool blendColor,
	float3 origin,
	float3 dir,
	float tHit,
	float3 hitPos,
	float3 worldGeomN,
	float rayFootprint,
	inout float decalRoughRemain,
	inout float decalRoughTerm,
	inout float3 hitColor )
{
	const float cosInc = max( abs( dot( dir, worldGeomN ) ), 0.05 );
	const float backOff = min( 0.5 / cosInc, 10.0 );
	RayDesc dRay;
	dRay.Origin = origin;
	dRay.Direction = dir;
	dRay.TMin = max( tHit - backOff, 0.02 );
	dRay.TMax = tHit + 0.15;
	RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> dq;
	dq.TraceRayInline( t_Scene, RAY_FLAG_CULL_BACK_FACING_TRIANGLES, RT_MASK_DECAL, dRay );
	uint decalCount = 0u;
	bool anyHit = false;
	while( dq.Proceed() )
	{
		if( dq.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE )
		{
			continue;
		}
		const rtInstanceData_t dInst = t_Instances[dq.CandidateInstanceID()];
		const uint dTriIdx = dInst.meta.x + dq.CandidatePrimitiveIndex();
		const float4 dTriRec = t_Tris[dTriIdx];
		const float3 dGeomN = RtComputeWorldGeomNormal( dInst, dTriIdx, dTriRec.xyz );
		if( abs( dot( dGeomN, worldGeomN ) ) < 0.7 )
		{
			continue;
		}
		const float3 dHitPos = origin + dir * dq.CandidateTriangleRayT();
		if( abs( dot( dHitPos - hitPos, worldGeomN ) ) > 0.5 )
		{
			continue;
		}
		anyHit = true;
		bool dSurfIsDyn = false;
		const rtSurface_t dSurf = RtResolveSurface( dInst, asuint( dTriRec.w ), dSurfIsDyn );
		const float dRough = asfloat( dSurf.extra.w );
		if( !blendColor && ( dRough < 0.0 || dSurf.extra.x == 0u ) )
		{
			continue;
		}
		const float3 dB = RtBary3( dq.CandidateTriangleBarycentrics() );
		const uint3 dVi = t_TriVerts[dTriIdx].xyz;
		const rtVertex_t dv0 = RtLoadVertex( dInst.meta.y, dVi.x );
		const rtVertex_t dv1 = RtLoadVertex( dInst.meta.y, dVi.y );
		const rtVertex_t dv2 = RtLoadVertex( dInst.meta.y, dVi.z );
		const float2 dst0 = float2( dv0.normalS.w, dv0.tangentT.w );
		const float2 dst1 = float2( dv1.normalS.w, dv1.tangentT.w );
		const float2 dst2 = float2( dv2.normalS.w, dv2.tangentT.w );
		const float2 dSt = dB.x * dst0 + dB.y * dst1 + dB.z * dst2;
		const float4 dVcol = dB.x * RtUnpackColor( dv0.color ) + dB.y * RtUnpackColor( dv1.color ) + dB.z * RtUnpackColor( dv2.color );
		const float3 dp0W = RtTransformPoint( dInst.modelToWorld, dv0.pos );
		const float3 dp1W = RtTransformPoint( dInst.modelToWorld, dv1.pos );
		const float3 dp2W = RtTransformPoint( dInst.modelToWorld, dv2.pos );
		const float dWorldArea = length( cross( dp1W - dp0W, dp2W - dp0W ) );
		const float dUvArea = abs( ( dst1.x - dst0.x ) * ( dst2.y - dst0.y ) - ( dst2.x - dst0.x ) * ( dst1.y - dst0.y ) );
		const float dStPerUnit = sqrt( dUvArea / max( dWorldArea, 1e-12 ) );
		const uint dLastStage = dSurf.info.w + dSurf.extra.x;
		for( uint dsi = dSurf.info.w; dsi < dLastStage; ++dsi )
		{
			rtStage_t dS;
			if( dSurfIsDyn )
			{
				dS = t_DynStages[dsi];
			}
			else
			{
				dS = t_Stages[dsi];
			}
			float stageTexA = 1.0;
			const float4 dSrc = RtEvaluateStageEx( dS, dSt, dStPerUnit, rayFootprint, dVcol, dir, stageTexA );
			if( blendColor )
			{
				if( decalCount < 4u )
				{
					hitColor = RtBlend( hitColor, dSrc, dS.image.y );
					decalCount++;
				}
				if( decalCount >= 4u )
				{
					dq.Abort();
					return true;
				}
			}
			else
			{
				const float roughAlpha = saturate( stageTexA * dVcol.a * g_Rt.shadeParms.z );
				if( roughAlpha > 0.0 )
				{
					const float invA = 1.0 - roughAlpha;
					decalRoughRemain *= invA;
					decalRoughTerm = decalRoughTerm * invA + dRough * roughAlpha;
				}
				break;
			}
		}
	}
	return anyHit;
}

float RtEdgeFade( float2 px, float2 size )		// ssr_trace.cs.hlsl's SsrEdgeFade
{
	const float border = max( g_Ssr.parms1.z * size.y, 1e-3 );
	return smoothstep( 0.0, border, px.x ) * ( 1.0 - smoothstep( size.x - border, size.x, px.x ) ) *
		   smoothstep( 0.0, border, px.y ) * ( 1.0 - smoothstep( size.y - border, size.y, px.y ) );
}

// ---- TRACK K ( 2026-12-13 ): the reflection a reflecting hit shows in the picture ----
// A hit on a material that takes screen-space reflections ( keyword ssr ) shows, on the screen, last frame's picture along
// its own mirror direction; the fill gave it the baked probe instead, so a glossy wall behind an object came out with
// another reflection than the same wall beside the gap. The fill takes that reflection as the tracer does: one more ray
// finds the point the hit reflects; where the depth buffer holds that very point its colour is last frame's chain, at the
// level of the hit's roughness lobe over the ray's length ( ssr_trace.cs.hlsl, the blur ). Returns the share that colour
// takes: 0 where the point is hidden or off the view ( the caller keeps the probe there ). outPoint is the point and
// outPixel its view pixel and the depth there, for the fog on the way to it.
// Known limit ( Neon's review, 2026-12-13 ): only this frame's depth is tested, not last frame's as the tracer tests it, so
// a point that something covered a frame ago shows that thing's colour for one frame
float RtScreenBounce( float3 hitPos, float3 geomN, float3 mirrorDir, float hitRoughness, out float3 outColour, out float3 outPoint, out float3 outPixel )
{
	outColour = float3( 0.0, 0.0, 0.0 );
	outPoint = hitPos;
	outPixel = float3( 0.0, 0.0, 0.0 );
	RayDesc ray2;
	ray2.Origin = hitPos + geomN * g_Rt.rtParms1.x;
	ray2.Direction = mirrorDir;
	ray2.TMin = 0.02;
	ray2.TMax = min( g_Rt.rtParms0.z, g_Ssr.parms0.x );		// the tracer's longest ray, with its fade at the end
	uint inst2;
	uint prim2;
	float2 bary2;
	float t2;
	if( !RtTracePrimary( ray2, inst2, prim2, bary2, t2 ) )
	{
		return 0.0;
	}
	const float3 x = ray2.Origin + ray2.Direction * t2;
	outPoint = x;
	const float4 clip = SsrRtClip( g_Ssr, x );
	if( !( clip.w > g_Ssr.eye.w * 1.01 ) )
	{
		return 0.0;								// behind the eye
	}
	const float2 px = float2( ( clip.x / clip.w * 0.5 + 0.5 ) * g_Ssr.viewSize.x, ( 0.5 - clip.y / clip.w * 0.5 ) * g_Ssr.viewSize.y );
	if( !( px.x >= 0.0 && px.y >= 0.0 && px.x < g_Ssr.viewSize.x && px.y < g_Ssr.viewSize.y ) )
	{
		return 0.0;								// off the view
	}
	const int2 pixel = int2( px );
	const float sceneZ = SsrRtLoadDepth0( g_Ssr, t_Depth0, pixel );
	if( !( sceneZ > SSR_DEPTH_FAR ) )
	{
		return 0.0;
	}
	// on the screen where the depth pixel's point lies on the plane of the triangle the ray hit: a surface seen at a slant
	// changes its depth by many units a pixel, its distance from its own plane by none ( half the tracer's thickness )
	const rtInstanceData_t hitInst2 = t_Instances[inst2];
	const float3 n2 = RtComputeWorldGeomNormal( hitInst2, hitInst2.meta.x + prim2, t_Tris[hitInst2.meta.x + prim2].xyz );
	// the eye must look at the side of the triangle the ray met ( a two-sided sheet shows its other face to the eye ), and
	// not along it: seen edge-on, a point far in front of the plane still lies near it ( Neon's review, 2026-12-13 )
	const float3 toX = x - g_Ssr.eye.xyz;
	const float eyeCos = dot( n2, toX ) * rsqrt( max( dot( toX, toX ), 1e-8 ) );
	if( !( dot( n2, ray2.Direction ) * eyeCos > 0.0 ) )
	{
		return 0.0;
	}
	const float3 seen = SsrRtUnproject( g_Ssr, float3( float2( pixel ) + 0.5, sceneZ ) );
	const float sceneDist = SsrRtDistance( g_Ssr, sceneZ );
	const float tolerance = 0.5 * ( g_Ssr.parms0.w + g_Ssr.parms1.x * sceneDist );
	if( !( abs( sceneDist - clip.w ) <= tolerance / max( abs( eyeCos ), 0.15 ) ) )
	{
		return 0.0;								// hidden: the depth there is another surface's, however near the plane
	}
	const float onScreen = ( 1.0 - smoothstep( 0.5 * tolerance, tolerance, abs( dot( seen - x, n2 ) ) ) ) * smoothstep( 0.05, 0.15, abs( eyeCos ) );
	if( !( onScreen > 0.0 ) )
	{
		return 0.0;								// hidden: another surface stands at that pixel
	}
	// last frame's picture: through last frame's matrix into the chain's view
	const float4 x1 = float4( x, 1.0 );
	const float4 prevClip = float4( dot( g_Ssr.prevClipFromWorld[0], x1 ), dot( g_Ssr.prevClipFromWorld[1], x1 ),
									dot( g_Ssr.prevClipFromWorld[2], x1 ), dot( g_Ssr.prevClipFromWorld[3], x1 ) );
	if( !( prevClip.w > g_Ssr.eye.w * 1.01 ) )
	{
		return 0.0;								// behind last frame's near plane
	}
	const float2 q = float2( ( prevClip.x / prevClip.w * 0.5 + 0.5 ) * g_Ssr.chain.x, ( 0.5 - prevClip.y / prevClip.w * 0.5 ) * g_Ssr.chain.y );
	if( !( q.x >= 0.0 && q.y >= 0.0 && q.x <= g_Ssr.chain.x && q.y <= g_Ssr.chain.y ) )
	{
		return 0.0;
	}
	// one edge fade ( the nearer of this frame's and last frame's edges ) and the fade at the ray's end, as the tracer;
	// tested before the chain is read
	const float ending = 1.0 - smoothstep( 1.0 - max( g_Ssr.parms1.w, 1e-4 ), 1.0, t2 / max( g_Ssr.parms0.x, 1e-4 ) );
	const float share = onScreen * ending * min( RtEdgeFade( px, g_Ssr.viewSize.xy ), RtEdgeFade( q, g_Ssr.chain.xy ) );
	if( !( share > 0.0 ) )
	{
		return 0.0;
	}
	outPixel = float3( px, sceneZ );
	const float alpha = hitRoughness * hitRoughness;
	const float tanHalf = alpha * sqrt( g_Ssr.parms2.z / max( 1.0 - 1.41421356 * alpha * alpha, 0.05 ) );
	const float tanLobe = 2.0 * tanHalf / max( 1.0 - tanHalf * tanHalf, 0.05 );
	const float radiusPixels = t2 * tanLobe * g_Ssr.parms2.w * ( g_Ssr.chain.y * g_Ssr.viewSize.w ) / max( prevClip.w, 1e-3 );
	const float level = clamp( log2( max( 2.0 * radiusPixels, 1.0 ) ) - 1.0, 0.0, float( g_Ssr.parms3.w ) );
	outColour = t_Chain.SampleLevel( s_LinearClamp, clamp( q, float2( 0.5, 0.5 ), g_Ssr.chain.xy - 0.5 ) * g_Ssr.chain.zw, level ).rgb;
	return share;
}

[numthreads( 32, 1, 1 )]
void main( uint3 dispatchId : SV_DispatchThreadID )
{
	const uint idx = dispatchId.y * 32768u + dispatchId.x;
	const uint missCount = t_MissCounter[0];
	if( idx >= missCount )
	{
		return;
	}

	const uint packed = t_MissList[idx];
	const int2 h = int2( int( packed & 0x3FFFu ), int( ( packed >> 14u ) & 0x3FFFu ) );
	const uint subIdx = ( packed >> 28u ) & 3u;
	const bool isPpr = ( ( packed >> 30u ) & 1u ) != 0u;
	const int2 pixel = min( h * 2 + int2( int( subIdx & 1u ), int( subIdx >> 1u ) ), int2( g_Ssr.viewSize.xy ) - 1 );

	const float z0 = SsrRtLoadDepth0( g_Ssr, t_Depth0, pixel );
	float4 normalRoughness = SsrRtLoadNormalRoughness( g_Ssr, t_Normals, pixel );
	if( isPpr )
	{
		normalRoughness.w = max( normalRoughness.w - 2.0, 0.0 );
	}
	const float3 position = SsrRtUnproject( g_Ssr, float3( float2( pixel ) + 0.5, z0 ) );
	const float3 surfNormal = normalRoughness.xyz;
	const float3 toPixel = normalize( position - g_Ssr.eye.xyz );
	const float distance0 = SsrRtDistance( g_Ssr, z0 );

	float3 reflN = surfNormal;
	float3 originN = float3( 0.0, 0.0, 0.0 );
	bool foundPlane = false;
	if( isPpr && g_Rt.counts2.z > 0u )
	{
		const uint numPlanes = min( g_Rt.counts2.z, 8u );
		float bestDist = max( 2.0, 0.005 * distance0 );
		float3 bestPlaneN = surfNormal;
		for( uint pi = 0u; pi < numPlanes; ++pi )
		{
			const float4 pl = g_Rt.pprPlanes[pi];
			const float pd = abs( dot( pl.xyz, position ) + pl.w );
			if( pd < bestDist && dot( pl.xyz, surfNormal ) > 0.25 )
			{
				bestDist = pd;
				bestPlaneN = pl.xyz;
				foundPlane = true;
			}
		}
		if( foundPlane )
		{
			reflN = bestPlaneN;
			originN = bestPlaneN;
		}
	}
	if( !foundPlane )
	{
		originN = RtReconstructDepthGeomNormal( pixel, position, distance0, surfNormal );
	}

	float3 dir = reflect( toPixel, reflN );
	const float gDotD = dot( dir, originN );
	if( gDotD < 0.02 )
	{
		dir = normalize( dir + originN * ( 0.02 - gDotD ) );
	}
	const float3 origin = position + originN * max( g_Ssr.parms1.y * distance0, g_Rt.rtParms1.x );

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
			const float3 firstHitGeomN = RtComputeWorldGeomNormal( firstInst, firstTri, t_Tris[firstTri].xyz );
			if( abs( dot( firstHitGeomN, originN ) ) > 0.95 )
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
		else if( debugMode == 2 || isPpr )
		{
			// where every planar texel is traced ( modes 4, 5: r_pprRays ) "the ray found nothing" is a result and carries a
			// trace of coverage, so that the resolve weighs it with its neighbours; left at 0 it was skipped as untraced and
			// a hit beside it spread 2 to 3 pixels into the empty part ( Neon's review, 2026-12-13 )
			u_Trace[h] = ( isPpr && debugMode >= 4 ) ? float4( 0.0, 0.0, 0.0, 1e-4 ) : float4( 0.0, 0.0, 0.0, 0.0 );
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
	const rtVertex_t v0 = RtLoadVertex( inst.meta.y, vi.x );
	const rtVertex_t v1 = RtLoadVertex( inst.meta.y, vi.y );
	const rtVertex_t v2 = RtLoadVertex( inst.meta.y, vi.z );

	const float2 st0 = float2( v0.normalS.w, v0.tangentT.w );
	const float2 st1 = float2( v1.normalS.w, v1.tangentT.w );
	const float2 st2 = float2( v2.normalS.w, v2.tangentT.w );
	const float2 st = b.x * st0 + b.y * st1 + b.z * st2;
	const float4 vcol = b.x * RtUnpackColor( v0.color ) + b.y * RtUnpackColor( v1.color ) + b.z * RtUnpackColor( v2.color );

	const float3 p0W = RtTransformPoint( inst.modelToWorld, v0.pos );
	const float3 p1W = RtTransformPoint( inst.modelToWorld, v1.pos );
	const float3 p2W = RtTransformPoint( inst.modelToWorld, v2.pos );
	const float3 crossW = cross( p1W - p0W, p2W - p0W );
	const float worldArea = length( crossW );
	const float uvArea = abs( ( st1.x - st0.x ) * ( st2.y - st0.y ) - ( st2.x - st0.x ) * ( st1.y - st0.y ) );
	const float stPerUnit = sqrt( uvArea / max( worldArea, 1e-12 ) );
	const float rAlpha = normalRoughness.w * normalRoughness.w;
	const float rTanHalf = rAlpha * sqrt( g_Ssr.parms2.z / max( 1.0 - 1.41421356 * rAlpha * rAlpha, 0.05 ) );
	const float rTanLobe = 2.0 * rTanHalf / max( 1.0 - rTanHalf * rTanHalf, 0.05 );
	const float pixelFoot = ( distance0 + tHit ) / max( g_Ssr.parms2.w, 1.0 );
	const float rayFootprint = max( pixelFoot, 2.5 * tHit * rTanLobe );

	const float3 localT = b.x * v0.tangentT.xyz + b.y * v1.tangentT.xyz + b.z * v2.tangentT.xyz;
	const float3 localB = b.x * v0.bitangent.xyz + b.y * v1.bitangent.xyz + b.z * v2.bitangent.xyz;
	const float3 localN = b.x * v0.normalS.xyz + b.y * v1.normalS.xyz + b.z * v2.normalS.xyz;
	const float3 wVN = RtTransformNormal( inst.modelToWorld, localN );
	float3 worldGeomN;
	if( ( inst.meta.y & ( RT_ANIM_VERT_BIT | RT_PRESKIN_VERT_BIT ) ) != 0u )
	{
		const float3 animGn = -crossW;
		const float animGnLen2 = dot( animGn, animGn );
		worldGeomN = ( animGnLen2 > 1e-20 ) ? ( animGn * rsqrt( animGnLen2 ) ) : wVN;
	}
	else
	{
		worldGeomN = RtTransformNormal( inst.modelToWorld, triRec.xyz );
	}
	if( dot( worldGeomN, dir ) > 0.0 )
	{
		worldGeomN = -worldGeomN;
	}
	const bool flipNormal = ( dot( wVN, worldGeomN ) < 0.0 );

	// The fill stands beside screen-space reflections, and those show every surface as the EYE sees it: its highlights, its
	// Fresnel and its own reflections are the eye's, copied from the picture. A hit shaded from the reflected ray ( the mirror's
	// own view ) is the truer mirror image but does not match its neighbours: a glossy wall or a mover's side came out with a
	// highlight the picture beside it has not ( 2026-12-13, r_ssrRtEyeShade ). So a hit that faces the eye is shaded from the
	// eye; one that faces away from it ( an underside only the mirror sees ) keeps the ray's view, there being no eye's view of it
	const uint shadeFlags = uint( g_Rt.shadeParms.w + 0.5 );		// 1 the eye's view, 2 the chain is bound and whole
	const bool useChain = ( shadeFlags & 2u ) != 0u;
	float3 shadeV = -dir;
	if( ( shadeFlags & 1u ) != 0u )
	{
		const float3 toEye = g_Ssr.eye.xyz - hitPos;
		const float toEyeLen2 = dot( toEye, toEye );
		if( toEyeLen2 > 1e-8 )
		{
			const float3 eyeDir = toEye * rsqrt( toEyeLen2 );
			// the ray's view never lies behind the face and the eye's lies in front of it wherever the weight is above 0, so
			// their blend is never the zero vector. Two cases keep the ray's view ( Neon's review, 2026-12-13 ): the two views
			// nearly opposed along the face ( their blend would swing through the face's normal in a thin strip ), and a hit
			// behind the eye's plane ( it is in no screen-space reflection, so there is nothing beside it to match )
			float eyeFacing = saturate( dot( worldGeomN, eyeDir ) * 8.0 );
			eyeFacing *= smoothstep( -0.75, -0.25, dot( -dir, eyeDir ) );
			eyeFacing *= smoothstep( 0.0, g_Ssr.eye.w * 4.0, SsrRtClip( g_Ssr, hitPos ).w );
			shadeV = normalize( lerp( -dir, eyeDir, eyeFacing ) );
		}
	}

	float3 hitColor = float3( 0.0, 0.0, 0.0 );
	float3 debugNormal = worldGeomN;

	const uint numInter = surf.info.y & RT_SURF_COUNT_MASK;
	const bool receivesLight = ( surf.info.y & RT_SURF_RECEIVES_LIGHT ) != 0u;
	const uint areaIdx = inst.meta.z & 0xFFFFu;
	const uint surfSpectrum = surf.extra.y & 0xFFFFu;
	const uint lastInter = surf.info.x + numInter;

	const bool decalEligible = ( g_Rt.counts2.w != 0u ) && ( ( surf.info.y & RT_SURF_SKY ) == 0u ) && ( numInter > 0u )
		&& all( hitPos >= g_Rt.decalBoundsMin.xyz ) && all( hitPos <= g_Rt.decalBoundsMax.xyz );	// no distance cut: a decal 512 units along the ray dropped out of the fill and drew the occluder's outline ( 2026-12-13 )
	float decalRoughRemain = 1.0;
	float decalRoughTerm = 0.0;
	bool decalColorNeeded = decalEligible;
	if( decalEligible && g_Rt.shadeParms.z > 0.0 )
	{
		float3 unusedDecalCol = float3( 0.0, 0.0, 0.0 );
		decalColorNeeded = RtQueryDecals( false, origin, dir, tHit, hitPos, worldGeomN, rayFootprint, decalRoughRemain, decalRoughTerm, unusedDecalCol );
	}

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
		const float bumpScale = max( length( I.bumpS.xy ), length( I.bumpT.xy ) );
		const float texLod = clamp( log2( max( rayFootprint * stPerUnit * texScale * I.vertexColor.z, 1.0 ) ), 0.0, I.diffuseColor.w );
		const float bumpLod = clamp( log2( max( rayFootprint * stPerUnit * bumpScale * I.vertexColor.w, 1.0 ) ), 0.0, I.specularColor.w );

		const float4 bumpMap = t_Tex2D[NonUniformResourceIndex( I.images.x )].SampleLevel( s_Material, bumpUV, bumpLod );
		const float4 YCoCG = t_Tex2D[NonUniformResourceIndex( I.images.y )].SampleLevel( s_Material, baseUV, texLod );
		const float4 specMapSRGB = t_Tex2D[NonUniformResourceIndex( I.images.z )].SampleLevel( s_Material, specUV, texLod );
		// RT_INTER_DIFFUSE_BC7: BC7_SRGB, hardware-linearized on sample ( no YCoCg decode, no sRGB conversion )
		const float3 diffuseMap = ( ( I.images.w & RT_INTER_DIFFUSE_BC7 ) != 0u ) ? YCoCG.rgb : sRGBToLinearRGB( ConvertYCoCgToRGB( YCoCG ) );

		float3 localBump;
		localBump.xy = bumpMap.wy - 0.5;
		localBump.z = sqrt( abs( dot( localBump.xy, localBump.xy ) - 0.25 ) );
		localBump = normalize( localBump );

		const float rtSpecScale = max( g_Rt.pbrScaleParms.x, 0.0 );
		const float rtRoughScale = ( g_Rt.pbrScaleParms.y > 0.0 ) ? g_Rt.pbrScaleParms.y : 1.0;

		float3 diffuseNoSpec = diffuseMap;
		float baseRough = max( 0.045, ApplyGlobalRoughnessScale( specMapSRGB.r, rtRoughScale ) );
		float metallic = ( ( I.images.w & RT_INTER_SCALAR_METALLIC ) != 0u )
			? ( float( ( I.images.w >> 8u ) & 255u ) * ( 1.0 / 255.0 ) )
			: specMapSRGB.g;
		float3 diffuseColor = diffuseMap * ( 1.0 - metallic );
		float3 specularColor = lerp( float3( 0.04, 0.04, 0.04 ), diffuseMap, metallic );
		float hitAO = specMapSRGB.b;

		const bool hasDualLayer = ( surf.extra.z != RT_NO_INDEX );
		float3 effDiffStage = I.diffuseColor.rgb;
		float3 effSpecStage = I.specularColor.rgb * rtSpecScale;
		float bumpVar = bumpMap.x;
		if( hasDualLayer )
		{
			rtDualLayer_t DL;
			if( surfIsDyn )
			{
				DL = t_DynDualLayers[surf.extra.z];
			}
			else
			{
				DL = t_DualLayers[surf.extra.z];
			}
			const bool dlHasRmaodB = ( DL.images.w & 1u ) != 0u;
			const bool dlBlendFromRed = ( DL.images.w & 4u ) != 0u;
			const bool dlHasRmaodA = ( DL.images.w & 16u ) != 0u;
			const bool dlDiffBIsYCoCg = ( DL.images.w & 32u ) != 0u;
			const bool dlDiffBIsLinearBC7 = ( DL.images.w & 64u ) != 0u;

			const float2 bumpBUV = RtStageUV( st, DL.bumpS, DL.bumpT );
			const float2 diffBUV = RtStageUV( st, DL.diffuseS, DL.diffuseT );
			const float diffBMaxDim = float( 1u << ( ( DL.images.w >> 8u ) & 15u ) );
			const float diffBMaxMip = float( ( DL.images.w >> 12u ) & 15u );
			const float bumpBMaxDim = float( 1u << ( ( DL.images.w >> 16u ) & 15u ) );
			const float bumpBMaxMip = float( ( DL.images.w >> 20u ) & 15u );
			const float texScaleB = max( length( DL.diffuseS.xy ), length( DL.diffuseT.xy ) );
			const float bumpScaleB = max( length( DL.bumpS.xy ), length( DL.bumpT.xy ) );
			const float texLodB = clamp( log2( max( rayFootprint * stPerUnit * texScaleB * diffBMaxDim, 1.0 ) ), 0.0, diffBMaxMip );
			const float bumpLodB = clamp( log2( max( rayFootprint * stPerUnit * bumpScaleB * bumpBMaxDim, 1.0 ) ), 0.0, bumpBMaxMip );

			const float4 bumpMapB = t_Tex2D[NonUniformResourceIndex( DL.images.x )].SampleLevel( s_Material, bumpBUV, bumpLodB );
			const float4 diffRawB = t_Tex2D[NonUniformResourceIndex( DL.images.y )].SampleLevel( s_Material, diffBUV, texLodB );
			const float4 specMapBSRGB = t_Tex2D[NonUniformResourceIndex( DL.images.z )].SampleLevel( s_Material, diffBUV, texLodB );
			const float3 diffuseMapB = dlDiffBIsLinearBC7 ? diffRawB.rgb : ( dlDiffBIsYCoCg ? sRGBToLinearRGB( ConvertYCoCgToRGB( diffRawB ) ) : sRGBToLinearRGB( diffRawB.rgb ) );

			float3 localBumpB;
			localBumpB.xy = bumpMapB.wy - 0.5;
			localBumpB.z = sqrt( abs( dot( localBumpB.xy, localBumpB.xy ) - 0.25 ) );
			localBumpB = normalize( localBumpB );

			const float hA = dlHasRmaodA ? specMapSRGB.a : 0.5;
			const float hB = dlHasRmaodB ? specMapBSRGB.a : 0.5;
			const float dlMask = dlBlendFromRed ? vcol.r : vcol.a;
			const float dlW = RtDualLayerHeightWeight( hA, hB, dlMask, dlHasRmaodA || dlHasRmaodB, DL.diffuseColor.w, DL.specularColor.w );

			localBump = normalize( lerp( localBump, localBumpB, dlW ) );
			bumpVar = lerp( bumpVar, bumpMapB.x, dlW );

			const float baseRoughB = max( 0.045, ApplyGlobalRoughnessScale( specMapBSRGB.r, rtRoughScale ) );
			const float metallicB = specMapBSRGB.g;
			const float3 diffuseColorB = diffuseMapB * ( 1.0 - metallicB );
			const float3 specularColorB = lerp( float3( 0.04, 0.04, 0.04 ), diffuseMapB, metallicB );
			const float hitAOB = specMapBSRGB.b;

			diffuseColor = lerp( diffuseColor, diffuseColorB, dlW );
			diffuseNoSpec = lerp( diffuseNoSpec, diffuseMapB, dlW );
			specularColor = lerp( specularColor, specularColorB, dlW );
			baseRough = lerp( baseRough, baseRoughB, dlW );
			metallic = lerp( metallic, metallicB, dlW );
			hitAO = lerp( hitAO, hitAOB, dlW );
			effDiffStage = lerp( effDiffStage, DL.diffuseColor.rgb, dlW );
			effSpecStage = lerp( effSpecStage, DL.specularColor.rgb * rtSpecScale, dlW );
		}

		// WP-RR1 (C-03): negate only the normal axis on backface hits, preserving T/B bump relief matching R_ReverseTriangles
		const float nSign = flipNormal ? -1.0 : 1.0;
		const float3 nModel = localBump.x * localT + localBump.y * localB + ( localBump.z * nSign ) * localN;
		const float3 worldN = RtTransformNormal( inst.modelToWorld, nModel );
		debugNormal = worldN;

		if( decalRoughRemain < 0.9999 )
		{
			baseRough = max( 0.045, baseRough * decalRoughRemain + decalRoughTerm );
		}

		const float specAAAdd = min( NormalVarianceKernel( bumpVar ) + 0.00035 + 0.02 * ( baseRough * baseRough ) * ( baseRough * baseRough ), 0.18 );
		const float hitRoughness = ApplySpecularAA( baseRough, specAAAdd );
		const float rr = hitRoughness * hitRoughness;
		const float energyFactor = 1.0 / max( EnvBRDFEnergyApprox( hitRoughness, 0.0 ), 1e-3 ) - 1.0;
		const float3 vcolMod = vcol.rgb * I.vertexColor.x + I.vertexColor.y;

		const float3 V = shadeV;
		const float vdotN = clamp( dot( worldN, V ), 0.001, 1.0 );
		const float2 envBRDF = t_BrdfLut.SampleLevel( s_LinearClamp, float2( max( vdotN, 0.0 ), hitRoughness ), 0.0 ).rg;
		const float3 singleScatterSpec = specularColor * envBRDF.x + envBRDF.y;
		const float singleScatterEnergy = envBRDF.x + envBRDF.y;
		const float multiScatterEnergy = 1.0 - singleScatterEnergy;
		const float3 averageFresnel = specularColor + ( 1.0 - specularColor ) * ( 1.0 / 21.0 );
		const float3 multiScatterSpec = singleScatterSpec * averageFresnel / max( 1.0 - multiScatterEnergy * averageFresnel, 1e-4 );
		const float3 specularScatter = singleScatterSpec + multiScatterSpec * multiScatterEnergy;

		const float specAO_hit = ComputeSpecularAO( vdotN, hitAO, hitRoughness );
		const bool hasSpecEnv = any( effSpecStage > 0.0 );

		const bool hasProbes = ( g_Rt.probeParms0.y + g_Rt.probeParms0.z + g_Rt.probeParms0.w ) > 0.0;
		const bool hasProbeSh = hasProbes || ( dot( g_Rt.probeSh[0].xyz, g_Rt.probeSh[0].xyz ) > 0.0 );
		const bool canMarchDepth = hasProbes && ( g_Rt.probeParms1.x > 0.0 );
		const bool useLightGrid = ( g_Rt.probeParms1.y > 0.5 ) && ( areaIdx < g_Rt.counts.y ) && ( t_GridAreas[areaIdx].image.y != 0u );

		float3 baseIrr;
		if( useLightGrid )
		{
			baseIrr = RtEvaluateLightGrid( t_GridAreas[areaIdx], hitPos, worldN );
		}
		else if( hasProbeSh )
		{
			baseIrr = max( RtEvalShDiffuseL2( g_Rt.probeSh, worldN ) / PI, 0.0 );
		}
		else
		{
			baseIrr = g_Rt.rtParms1.z.xxx;
		}
		const float3 diffuseAO = ( g_Rt.probeParms1.w > 0.5 ) ? ( hitAO / max( 1.0 - saturate( diffuseColor ) * ( 1.0 - hitAO ), 1e-4 ) ) : hitAO.xxx;
		const float3 diffuseEnergy = hasSpecEnv ? saturate( 1.0 - specularScatter ) : float3( 1.0, 1.0, 1.0 );
		hitColor += diffuseColor * diffuseEnergy * diffuseAO * effDiffStage * ( baseIrr * g_Rt.rtParms1.w ) * vcolMod;
		if( hasSpecEnv )
		{
			const float3 rRaw = reflect( -V, worldN );
			const float gDotR = dot( rRaw, worldGeomN );
			const float3 rClamped = ( gDotR < 0.0 ) ? ( rRaw - gDotR * worldGeomN ) : rRaw;
			const float3 rSafe = ( dot( rClamped, rClamped ) > 1e-6 ) ? normalize( rClamped ) : worldN;
			const float3 domR = normalize( lerp( rSafe, worldN, rr ) );

			float horiz = saturate( 1.0 + 1.3 * min( dot( rRaw, worldN ), dot( rRaw, worldGeomN ) ) );
			horiz *= horiz;

			if( hasProbes )
			{
				const float irradianceLum = dot( baseIrr, float3( 0.2126, 0.7152, 0.0722 ) );
				const float specGate = smoothstep( 0.0, 0.005, irradianceLum );
				float specVisibility = lerp( specGate, 1.0, metallic );

				if( g_Rt.probeParms1.z > 0.5 && useLightGrid )
				{
					const float3 probeIrr = max( RtEvalShDiffuseL2( g_Rt.probeSh, worldN ) / PI, 0.0 );
					const float probeIrrLum = dot( probeIrr, float3( 0.2126, 0.7152, 0.0722 ) );
					if( probeIrrLum > 0.0 && irradianceLum > 0.0 )
					{
						specVisibility = min( specVisibility, saturate( irradianceLum / max( probeIrrLum, 1e-4 ) ) );
					}
				}

				const bool ssrWeightFix = ( shadeFlags & 8u ) != 0u;
				const bool isSsrMat = ( I.images.w & RT_INTER_SSR ) != 0u;
				float3 probeSpecWeight = specularScatter * ( effSpecStage * g_Rt.probeParms0.x ) * horiz * vcolMod;
				float3 screenSpecW;
				if( ssrWeightFix )
				{
					screenSpecW = min( specularScatter * effSpecStage * horiz * vcolMod, float3( 0.9, 0.9, 0.9 ) );
				}
				else
				{
					if( isSsrMat )
					{
						probeSpecWeight = min( probeSpecWeight, float3( 0.9, 0.9, 0.9 ) );
					}
					screenSpecW = probeSpecWeight;
				}
				const float3 effProbeW = probeSpecWeight * ( specVisibility * specAO_hit );

				// the hit's own screen-space reflection ( RtScreenBounce ), under the tracer's roughness cutoff and its fade;
				// its share comes off the probe's, as in the forward shader's tap ( ssr_tap.inc.hlsl )
				float screenShare = 0.0;
				float3 screenColour = float3( 0.0, 0.0, 0.0 );
				float3 screenPoint = hitPos;
				float3 screenPixel = float3( 0.0, 0.0, 0.0 );
				if( useChain && isSsrMat && max( screenSpecW.r, max( screenSpecW.g, screenSpecW.b ) ) > 0.015 )
				{
					const float bounceFade = 1.0 - smoothstep( g_Ssr.parms0.y - g_Ssr.parms0.z, g_Ssr.parms0.y, hitRoughness );
					if( bounceFade > 0.0 )
					{
						screenShare = bounceFade * RtScreenBounce( hitPos, worldGeomN, rSafe, hitRoughness, screenColour, screenPoint, screenPixel );
					}
				}
				// the probe's march and its taps are skipped where the screen covers the reflection
				const bool needProbe = ( screenShare < 0.999 );
				const bool doSecondBounce = needProbe && max( effProbeW.r, max( effProbeW.g, effProbeW.b ) ) > 0.015;

				const float MAX_REFLECTION_LOD = float( NUM_RADIANCE_MIPS - 1 );
				float mip = hitRoughness * MAX_REFLECTION_LOD;
				float reflOcc2 = 1.0;
				float reflHitDist2 = canMarchDepth ? g_Rt.probeParms1.x : 256.0;
				float3 parDir = domR;
				if( canMarchDepth && doSecondBounce && hitRoughness < 0.35 && g_Rt.shadeParms.y > 0.5 && g_Rt.probePos[0].w > 0.0 )
				{
					parDir = RtParallaxCorrectAndOcclude( hitPos, domR, g_Rt.probePos[0].xyz, g_Rt.probeParms1.x, hitRoughness, g_Rt.decalBoundsMin.w, reflOcc2, reflHitDist2 );
					mip = min( MAX_REFLECTION_LOD, mip + hitRoughness * saturate( reflHitDist2 / max( g_Rt.probeParms1.x, 1e-4 ) ) * 2.0 );
				}
				const float3 probeHitPos = hitPos + domR * reflHitDist2;
				const float3 d0 = probeHitPos - g_Rt.probePos[0].xyz;
				const float3 d1 = probeHitPos - g_Rt.probePos[1].xyz;
				const float3 d2 = probeHitPos - g_Rt.probePos[2].xyz;
				const float d0Len2 = dot( d0, d0 );
				const float d1Len2 = dot( d1, d1 );
				const float d2Len2 = dot( d2, d2 );
				const float3 dir0 = ( canMarchDepth && doSecondBounce && g_Rt.probePos[0].w > 0.0 && d0Len2 > 1e-8 ) ? ( d0 * rsqrt( d0Len2 ) ) : parDir;
				const float3 dir1 = ( canMarchDepth && doSecondBounce && g_Rt.probePos[1].w > 0.0 && d1Len2 > 1e-8 ) ? ( d1 * rsqrt( d1Len2 ) ) : parDir;
				const float3 dir2 = ( canMarchDepth && doSecondBounce && g_Rt.probePos[2].w > 0.0 && d2Len2 > 1e-8 ) ? ( d2 * rsqrt( d2Len2 ) ) : parDir;

				float3 radiance = float3( 0.0, 0.0, 0.0 );
				if( needProbe && g_Rt.probeParms0.y > 0.0 )
				{
					radiance += t_RadianceCube0.SampleLevel( s_LinearClamp, dir0, mip ).rgb * g_Rt.probeParms0.y;
				}
				if( needProbe && g_Rt.probeParms0.z > 0.0 )
				{
					radiance += t_RadianceCube1.SampleLevel( s_LinearClamp, dir1, mip ).rgb * g_Rt.probeParms0.z;
				}
				if( needProbe && g_Rt.probeParms0.w > 0.0 )
				{
					radiance += t_RadianceCube2.SampleLevel( s_LinearClamp, dir2, mip ).rgb * g_Rt.probeParms0.w;
				}

				float3 probeFogIn2 = float3( 0.0, 0.0, 0.0 );
				float probeFogT2 = 1.0;
				if( isSsrMat && doSecondBounce && froxelFogParms.boundsParms.w > 0.0 && froxelFogParms.fogParms.y == 0.0 )
				{
					FroxelMarchReflectedSegment( t_FroxelResolved, hitPos, probeHitPos, 4, probeFogIn2, probeFogT2 );
				}

				const float3 probeTerm = ( radiance * specVisibility * reflOcc2 * probeFogT2 + probeFogIn2 ) * specAO_hit;
				float3 screenTerm = screenColour;
				if( screenShare > 0.0 && froxelFogParms.fogParms.x > 0.0 && froxelFogParms.boundsParms.w > 0.0 && froxelFogParms.fogParms.y == 0.0 )
				{
					// the fog between the hit and the point, as the tracer treats its own hit ( ssr_trace.cs.hlsl, WP-R7 ): added to
					// a chain that holds last frame's picture without its fog ( boundsParms.w 2 ); a chain that kept its fog has the
					// eye's fog to the point taken out first ( Neon's review, 2026-12-13 )
					float3 bounceFogIn = float3( 0.0, 0.0, 0.0 );
					float bounceFogT = 1.0;
					FroxelMarchReflectedSegment( t_FroxelResolved, hitPos, screenPoint, 4, bounceFogIn, bounceFogT );
					if( froxelFogParms.boundsParms.w > 1.5 )
					{
						screenTerm = bounceFogIn + screenTerm * bounceFogT;
					}
					else
					{
						const float4 fogAtPoint = FroxelFogSample( saturate( screenPixel.xy * g_Ssr.viewSize.zw ), FroxelFogViewDepth( screenPixel.z ) );
						const float unfogScale = min( bounceFogT / max( fogAtPoint.a, 0.02 ), 12.0 );
						screenTerm = bounceFogIn + max( screenTerm - fogAtPoint.rgb, 0.0 ) * unfogScale;
					}
				}
				hitColor += probeTerm * probeSpecWeight * ( 1.0 - screenShare ) + screenTerm * screenSpecW * screenShare;
			}
			else
			{
				float3 specIrr = baseIrr;
				if( useLightGrid && max( specularColor.r, max( specularColor.g, specularColor.b ) ) > 0.1 )
				{
					specIrr = RtEvaluateLightGrid( t_GridAreas[areaIdx], hitPos, domR );
				}
				hitColor += specIrr * g_Rt.rtParms1.w * specularScatter * specAO_hit * horiz * effSpecStage * vcolMod;
			}
		}

		if( receivesLight )
		{
			const float4 P4 = float4( hitPos, 1.0 );
			const float microCone = ( g_Rt.shadeParms.x > 0.0 && hitAO < 0.999 ) ? LK_MicroShadowCone( hitAO, rr * rr ) : 0.0;
			uint lightHits = 0u;

			for( uint li = 0u; li < g_Rt.counts.x && lightHits < RT_MAX_LIGHTS_PER_HIT; li++ )
			{
				const rtLightCull_t lc = t_RtLightCull[li];
				if( ( lc.meta.x >> 16u ) != surfSpectrum )
				{
					continue;
				}
				if( any( hitPos < lc.boundsMin.xyz ) || any( hitPos > lc.boundsMax.xyz ) )
				{
					continue;
				}
				if( !RtLightCullReachesInstance( li, lc, inst ) )
				{
					continue;
				}
				const rtLight_t L = t_RtLights[li];
				const bool isAmbient = ( L.meta.x & RT_LIGHT_AMBIENT ) != 0u;
				const bool parallel = ( L.meta.x & RT_LIGHT_PARALLEL ) != 0u;
				const bool isPointLight = ( L.meta.x & RT_LIGHT_POINT ) != 0u && !parallel;
				float3 toLight = float3( 0.0, 0.0, 1.0 );
				float lightDist = 0.0;
				float3 Lvec = float3( 0.0, 0.0, 1.0 );
				float ldotN = 0.0;
				float gdotL = 0.0;
				float facingGate = 0.0;
				if( !isAmbient )
				{
					toLight = L.originInvRadiusSq.xyz - hitPos;
					lightDist = length( toLight );
					Lvec = ( lightDist > 1e-4 ) ? ( toLight / lightDist ) : float3( 0.0, 0.0, 1.0 );
					ldotN = saturate( dot( worldN, Lvec ) );
					gdotL = dot( worldGeomN, Lvec );
					facingGate = saturate( 1.0 + 8.0 * gdotL );
					if( ldotN <= 0.0 || facingGate <= 0.0 )
					{
						continue;
					}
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

				if( isAmbient )
				{
					hitColor += diffuseNoSpec * I.diffuseColor.rgb * lightColor * vcolMod;
					continue;
				}

				const float3 hv = V + Lvec;
				const float hvLen2 = dot( hv, hv );
				const float3 H = ( hvLen2 > 1e-8 ) ? ( hv * rsqrt( hvLen2 ) ) : worldN;
				const float hdotN = saturate( dot( worldN, H ) );
				const float vdotH = saturate( dot( V, H ) );
				const float D = Distribution_GGX( hdotN, rr );
				const float Vis = Visibility_SmithGGXHammon( vdotN, ldotN, rr );
				const float3 F = Fresnel_Schlick( specularColor, vdotH );
				float3 specLight = D * Vis * F * ldotN * effSpecStage;
				specLight = min( specLight * ( 1.0 + specularColor * energyFactor ), float3( 64.0, 64.0, 64.0 ) );

				const bool legacyNoSpec = ( L.meta.x & RT_LIGHT_NOSPECULAR ) != 0u;
				const bool bounceNoSpec = ( L.meta.x & RT_LIGHT_BOUNCE_NOSPEC ) != 0u;
				if( legacyNoSpec || bounceNoSpec )
				{
					specLight = float3( 0.0, 0.0, 0.0 );
				}
				const float3 dCol = legacyNoSpec ? diffuseNoSpec : diffuseColor;
				float3 diffLight = dCol * ldotN * effDiffStage;
				if( !legacyNoSpec && !bounceNoSpec && any( effSpecStage > 0.0 ) )
				{
					diffLight *= saturate( 1.0 - F );
				}
				const float microShadow = ( microCone > 0.0 ) ? LK_MicroShadow( microCone, vdotN, ldotN, g_Rt.shadeParms.x ) : 1.0;
				float3 contrib = ( diffLight + specLight ) * ( facingGate * microShadow ) * lightColor * vcolMod;
				if( max( contrib.r, max( contrib.g, contrib.b ) ) < 0.002 )
				{
					continue;
				}

				if( ( L.meta.x & RT_LIGHT_SHADOWS ) != 0u )
				{
					float atlasShadow = 1.0;
					if( RtTryAtlasShadow( L, hitPos, worldGeomN, toLight, Lvec, pixel, atlasShadow ) )
					{
						if( atlasShadow <= 0.001 )
						{
							continue;
						}
						contrib *= atlasShadow;
					}
					else
					{
						const float grazingLift = ( gdotL < 0.0 ) ? ( -gdotL * 16.0 ) : 0.0;
						const float3 shadowOffset = worldGeomN * ( g_Rt.rtParms1.y + grazingLift );
						const float3 shadowOrigin = hitPos + shadowOffset;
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
							maxSDist = max( lightDist - dot( shadowOffset, Lvec ) - endMargin, 0.0 );
						}
						if( !RtShadowRay( shadowOrigin, Lvec, maxSDist, L.meta.y ) )
						{
							continue;
						}
					}
				}

				hitColor += contrib;
				lightHits++;
			}
		}
	}

	// a cube stage looks along the view: the eye's, like the lit stages, except on the sky, which lies at no place and is
	// seen along the ray itself ( Neon's review, 2026-12-13 )
	const float3 stageDir = ( ( surf.info.y & RT_SURF_SKY ) != 0u ) ? dir : -shadeV;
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
		const float4 src = RtEvaluateStage( S, st, stPerUnit, rayFootprint, vcol, stageDir );
		hitColor = RtBlend( hitColor, src, S.image.y );
	}

	// Blend lights (after unlit stages, matching BlendLight() raster order & lightgrid_shade.cs.hlsl)
	const uint totalLights = g_Rt.counts.x + g_Rt.counts2.x;
	if( receivesLight && g_Rt.counts2.x > 0u )
	{
		const float4 P4 = float4( hitPos, 1.0 );
		for( uint bi = g_Rt.counts.x; bi < totalLights; bi++ )
		{
			const rtLightCull_t lc = t_RtLightCull[bi];
			if( ( lc.meta.x >> 16u ) != surfSpectrum )
			{
				continue;
			}
			if( any( hitPos < lc.boundsMin.xyz ) || any( hitPos > lc.boundsMax.xyz ) )
			{
				continue;
			}
			if( !RtLightCullReachesInstance( bi, lc, inst ) )
			{
				continue;
			}
			const rtLight_t BL = t_RtLights[bi];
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

	if( decalColorNeeded )
	{
		float unusedRemain = 1.0;
		float unusedRough = 0.0;
		RtQueryDecals( true, origin, dir, tHit, hitPos, worldGeomN, rayFootprint, unusedRemain, unusedRough, hitColor );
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
	const float rtRoughFade = 1.0 - smoothstep( max( maxRough - 0.1, 0.0 ), max( maxRough, 1e-4 ), normalRoughness.w );
	const float rtEndFade = 1.0 - smoothstep( 0.8, 1.0, saturate( tHit / max( ray.TMax, 1e-4 ) ) );

	if( isPpr )
	{
		const float rtConf = ( g_Rt.rtParms0.x >= g_Ssr.parms0.y - 1e-4 ) ? rtEndFade : ( rtRoughFade * rtEndFade );
		u_Trace[h] = float4( hitColor * rtConf, rtConf );
	}
	else
	{
		const float rtConf = ( g_Rt.rtParms0.x >= g_Ssr.parms0.y - 1e-4 ) ? rtEndFade : ( rtRoughFade * rtEndFade );
		const float4 ssrVal = u_Trace[h];
		const float thresh = max( g_Rt.rtParms0.y, 1e-4 );
		const float ssrA = ( debugMode == 2 ) ? 0.0 : ssrVal.a;
		const float ssrW = ( debugMode == 2 ) ? 0.0 : saturate( ssrA / thresh );
		const float3 ssrCol = ( ssrA > 1e-5 ) ? ( ssrVal.rgb / ssrA ) : float3( 0.0, 0.0, 0.0 );
		const float3 merged = lerp( hitColor, ssrCol, ssrW );
		const float mergedConf = lerp( rtConf, max( ssrA, rtConf ), ssrW );
		u_Trace[h] = float4( merged * mergedConf, mergedConf );
	}
}
