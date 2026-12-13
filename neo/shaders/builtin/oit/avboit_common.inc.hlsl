// avboit_common.inc.hlsl - Wave 4D ( AVBOIT ): shared constants, buffers and helpers for
// adaptive voxel-based order-independent transparency of particle quads.
//
// VK_BINDING shifts ( compileshaders.cmake ): t +0, s +128, b +256, u +384.

#ifndef AVBOIT_COMMON_INC_HLSL
#define AVBOIT_COMMON_INC_HLSL

#include "global_inc.hlsl"

#define AVBOIT_SLICES               64u
#define AVBOIT_EXTINCTION_SCALE     4096.0
#define AVBOIT_INV_EXTINCTION_SCALE ( 1.0 / 4096.0 )

// *INDENT-OFF*
#ifndef AVBOIT_CUSTOM_VIEW_CB
struct AvboitViewCB
{
	int4	viewOriginSize;		// xy = viewport origin ( x1, y1 ), zw = viewport size ( vpW, vpH )
	uint4	gridParms;			// x = viewGridW, y = viewGridH, z = slices, w = hasTransmittance ( 0 / 1 )
	float4	sliceParms;			// x = sliceBias, y = 1 / sliceBias, z = 1 / sliceStep, w = 1 / slices
	float4	depthParms;			// xy = projZTerms ( depthZ, depthW ), zw = ( vpW / ( 8 * allocGridW ), vpH / ( 8 * allocGridH ) )
	float4	uvClampMax;			// xy = ( ( viewGridW - 0.5 ) / allocGridW, ( viewGridH - 0.5 ) / allocGridH ), zw = ( 0.5 / allocGridW, 0.5 / allocGridH )
	float4	splatScaleOffset;	// xy = clipXY scale, zw = clipXY offset ( Pass 1 1/8 viewport alignment )
	float4	softViewParms;		// x = depthZ, y = depthW, z = nearStart, w = invNearLength ( 0 = off )
	float4	psxDistortions;		// view PSX distortions
	float4	projMatrixW;		// projectionMatrix row 3 ( psxVertexJitter )
	uint4	msaaParms;			// x = sampleCount, y = debugMode, z = hasAccumGlow, w = allocGridW
	float4	accumScaleOffset;	// xy = clipXY scale, zw = clipXY offset ( Pass 3 half-res viewport alignment )
	float4	accumToView;		// xy = (2,2) half-res or (1,1) full-res, zw = (isHalfRes ? 1 : 0, 0)
};

VK_BINDING( 256, 0 )
cbuffer c_AvboitView : register( b0 )
{
	AvboitViewCB g_AvboitView;
};

float AvboitViewDepth( float deviceDepth )
{
	const float denominator = deviceDepth + g_AvboitView.depthParms.y;
	return ( denominator * g_AvboitView.depthParms.x > 0.0 ) ? ( g_AvboitView.depthParms.x / denominator ) : 1e30;
}

float AvboitSliceOf( float viewZ )
{
	return min( float( g_AvboitView.gridParms.z ), log( 1.0 + max( viewZ, 0.0 ) * g_AvboitView.sliceParms.y ) * g_AvboitView.sliceParms.z );
}

float AvboitSampleTransmittance( Texture3D<float> transTex, SamplerState linearClamp, float2 viewUV, float viewZ )
{
	if( g_AvboitView.gridParms.w == 0u )
	{
		return 1.0;
	}
	const float2 uv = clamp( viewUV * g_AvboitView.depthParms.zw, g_AvboitView.uvClampMax.zw, g_AvboitView.uvClampMax.xy );
	const float s = AvboitSliceOf( viewZ );
	const float w = ( max( s, 1.0 ) - 0.5 ) * g_AvboitView.sliceParms.w;
	const float samp = transTex.SampleLevel( linearClamp, float3( uv, w ), 0.0 );
	return lerp( 1.0, samp, saturate( s ) );
}

float AvboitSoftParticleFade( float fragViewZ, float sceneDeviceZ, float invSoftDist )
{
	if( invSoftDist <= 0.0 )
	{
		return 1.0;
	}
	const float sceneViewZ = AvboitViewDepth( sceneDeviceZ );
	const float fDepth = saturate( ( sceneViewZ - fragViewZ ) * invSoftDist );
	const float fNear = ( g_AvboitView.softViewParms.w > 0.0 )
						? saturate( ( fragViewZ - g_AvboitView.softViewParms.z ) * g_AvboitView.softViewParms.w )
						: 1.0;
	return fDepth * fNear;
}
#endif

#ifndef AVBOIT_NO_DRAW_BINDINGS
struct AvboitDrawData
{
	float4	mvp[4];
	float4	texMatrixS;
	float4	texMatrixT;
	float4	vertexColorModulate;
	float4	vertexColorAdd;
	float4	color;
	float4	localViewOrigin;
	float4	alphaTestParms;		// x = alphaTest threshold
	float4	softStageParms;		// x = 0, y = invSoftDistance ( 0 = off ), z = softBlendRule, w = 0
	float4	miscParms;			// x = fogKind ( -1, 0, 1, 2 ), y = premulOrSrcAlphaMul ( 0/1 ), z = isAdditive ( 0/1 ), w = glowSlot ( -1 = no glow )
};

StructuredBuffer<AvboitDrawData> t_Draws : register( t0 );

struct AvboitPushCB
{
	uint	drawIndex;
	uint	passMode;			// 0 = 1/8 splat, 1 = 1x accum/additive
	uint	pad0;
	uint	pad1;
};

VK_PUSH_CONSTANT ConstantBuffer<AvboitPushCB> pcAvboit : register( b2 );
#endif
// *INDENT-ON*

#endif // AVBOIT_COMMON_INC_HLSL
