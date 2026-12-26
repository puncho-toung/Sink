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
	float4	localViewOrigin;	// w = 1.0 UNTOUCHED (F2 P1-8: 4D length in avboit_splat.vs.hlsl)
	float4	alphaTestParms;		// x = alphaTest threshold, y = emissiveScale (1.0 default), zw = (cols, rows)
	float4	softStageParms;		// x = signed frameCount (+ = loop, - = non-loop), y = invSoftDistance ( 0 = off ), z = softBlendRule, w = uniformContinuousFrame
	float4	miscParms;			// x = fogKind ( -1, 0, 1, 2 ), y = premulOrSrcAlphaMul ( 0/1 ), z = stageFlags (bits 0..4), w = glowSlot ( -1 = no glow )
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

// WP-SFX1 Stage 1A (F2 P0-1) + WP-SFX3: shared flipbook & linear stage texture sampler for BOTH Pass 1 splat and Pass 3/4b accum
float4 AvboitSampleStageTexture( Texture2D t_StageTex, SamplerState s_Stage, float2 uv, float2 uvDx, float2 uvDy, uint framePack, AvboitDrawData draw, float4 fragColor, out float outRawAlpha )
{
	const uint sFlags = uint( draw.miscParms.z + 0.5 );
	const bool isLinearStage = ( ( sFlags & 16u ) != 0u );
	const bool texAlreadyLinear = ( ( sFlags & 8u ) != 0u );

	if( ( sFlags & 1u ) != 0u )
	{
		const float2 grid = max( draw.alphaTestParms.zw, float2( 1.0, 1.0 ) );
		const float2 invGrid = 1.0 / grid;
		const float2 cellDx = uvDx * invGrid;
		const float2 cellDy = uvDy * invGrid;

		uint texW = 1u;
		uint texH = 1u;
		t_StageTex.GetDimensions( texW, texH );
		const float2 texSize = max( float2( texW, texH ), float2( 1.0, 1.0 ) );
		const float2 insetBase = 0.5 / texSize;
		const float mipScale = max( 1.0, max( length( cellDx / max( insetBase * 2.0, 1e-6 ) ),
											  length( cellDy / max( insetBase * 2.0, 1e-6 ) ) ) );
		const float2 inset = min( insetBase * mipScale, invGrid * 0.49 );

		uint f0, f1;
		float blendFrac;
		if( ( sFlags & 2u ) != 0u )
		{
			f0 = framePack & 0xFFFu;
			f1 = ( framePack >> 12u ) & 0xFFFu;
			blendFrac = ( ( sFlags & 4u ) != 0u ) ? ( float( framePack >> 24u ) * ( 1.0 / 255.0 ) ) : 0.0;
		}
		else
		{
			const float cf = max( draw.softStageParms.w, 0.0 );
			const bool isLoop = ( draw.softStageParms.x >= 0.0 );
			const uint total = max( uint( abs( draw.softStageParms.x ) + 0.5 ), 1u );
			f0 = min( uint( floor( cf ) ), total - 1u );
			f1 = isLoop ? ( ( f0 + 1u ) % total ) : min( f0 + 1u, total - 1u );
			blendFrac = ( ( sFlags & 4u ) != 0u ) ? frac( cf ) : 0.0;
		}

		const uint gridX = max( uint( grid.x + 0.5 ), 1u );
		const float2 localUV = saturate( uv );
		const float2 uv0 = ( float2( f0 % gridX, f0 / gridX ) * invGrid ) + lerp( inset, invGrid - inset, localUV );
		const float4 texel0 = t_StageTex.SampleGrad( s_Stage, uv0, cellDx, cellDy );
		float rawA = texel0.a * fragColor.a;

		float4 c0;
		if( isLinearStage )
		{
			const float3 baseLin0 = texAlreadyLinear ? texel0.rgb : sRGBToLinearRGB( texel0.rgb );
			c0 = float4( baseLin0 * fragColor.rgb, saturate( rawA ) );
		}
		else if( texAlreadyLinear )
		{
			c0 = float4( saturate( texel0.rgb * fragColor.rgb ), saturate( rawA ) );
		}
		else
		{
			c0 = sRGBAToLinearRGBA( texel0 * fragColor );
		}

		[branch]
		if( blendFrac > 0.0 )
		{
			const float2 uv1 = ( float2( f1 % gridX, f1 / gridX ) * invGrid ) + lerp( inset, invGrid - inset, localUV );
			const float4 texel1 = t_StageTex.SampleGrad( s_Stage, uv1, cellDx, cellDy );
			const float rawA1 = texel1.a * fragColor.a;
			float4 c1;
			if( isLinearStage )
			{
				const float3 baseLin1 = texAlreadyLinear ? texel1.rgb : sRGBToLinearRGB( texel1.rgb );
				c1 = float4( baseLin1 * fragColor.rgb, saturate( rawA1 ) );
			}
			else if( texAlreadyLinear )
			{
				c1 = float4( saturate( texel1.rgb * fragColor.rgb ), saturate( rawA1 ) );
			}
			else
			{
				c1 = sRGBAToLinearRGBA( texel1 * fragColor );
			}
			rawA = lerp( rawA, rawA1, blendFrac );
			c0 = lerp( c0, c1, blendFrac );
		}

		outRawAlpha = rawA;
		return c0;
	}

	const float4 texel = t_StageTex.SampleGrad( s_Stage, uv, uvDx, uvDy );
	outRawAlpha = texel.a * fragColor.a;
	if( isLinearStage )
	{
		const float3 baseLin = texAlreadyLinear ? texel.rgb : sRGBToLinearRGB( texel.rgb );
		return float4( baseLin * fragColor.rgb, saturate( outRawAlpha ) );
	}
	else if( texAlreadyLinear )
	{
		return float4( saturate( texel.rgb * fragColor.rgb ), saturate( outRawAlpha ) );
	}
	return sRGBAToLinearRGBA( texel * fragColor );
}
#endif
// *INDENT-ON*

#endif // AVBOIT_COMMON_INC_HLSL
