#ifndef SLOT_RMAOD_INC_HLSL
#define SLOT_RMAOD_INC_HLSL

// WP-SLOT ( Phase 4 Wave 4A ): per-material _rmaod alpha slot helpers (raw linear .a via specMapSRGB.a)
// Modes active in Wave 4A: 1 = offset (lean Form A), 2 = pom (heavy ray-march + self-shadow),
// 3 = curvature (lean diffuse N.L shaping), 4 = caustics (lean receiver mask).

static const int SLOT_KIND_OFFSET		= 1;
static const int SLOT_KIND_CURVATURE	= 2;
static const int SLOT_KIND_CAUSTICS		= 3;

float3 SlotSafeNormalize( float3 v, float3 fallback )
{
	const float l2 = dot( v, v );
	return ( l2 > 1e-12 ) ? ( v * rsqrt( l2 ) ) : fallback;
}

void SlotPomComputeMipAndFade( float2 dUVdx, float2 dUVdy, Texture2D specTex, float depth, out float outMip, out float outFade )
{
	uint w = 1u;
	uint h = 1u;
	specTex.GetDimensions( w, h );
	const float2 texSize = float2( max( w, 1u ), max( h, 1u ) );
	const float2 dTexX = dUVdx * texSize;
	const float2 dTexY = dUVdy * texSize;
	const float rho2 = max( dot( dTexX, dTexX ), dot( dTexY, dTexY ) );
	outMip = max( 0.5 * log2( max( rho2, 1e-8 ) ), 0.0 );
	const float maxTexelStep = sqrt( max( rho2, 1.0 ) );
	const float reliefTexels = ( depth * max( texSize.x, texSize.y ) ) / maxTexelStep;
	outFade = saturate( ( reliefTexels - 0.5 ) / 1.5 );
}

void SlotPomMarch( float2 uv, float2 dUVdx, float2 dUVdy, float3 viewTS, float4 slotParms, Texture2D specTex, SamplerState samp,
	out float2 outUV, out float outHeight, out float outMip, out float outFade )
{
	SlotPomComputeMipAndFade( dUVdx, dUVdy, specTex, slotParms.x, outMip, outFade );
	if( slotParms.x <= 0.0 || outFade <= 0.001 )
	{
		outUV = uv;
		outHeight = specTex.SampleLevel( samp, uv, outMip ).a;
		return;
	}

	const int steps = clamp( int( lerp( slotParms.z, slotParms.y, saturate( viewTS.z ) ) + 0.5 ), 4, 32 );
	const float vz = max( viewTS.z, 0.2 );
	const float2 maxOffset = -( viewTS.xy / vz ) * ( slotParms.x * outFade );
	const float2 stepUV = maxOffset / float( steps );
	const float stepH = 1.0 / float( steps );

	float curLayerH = 1.0;
	float2 curUV = uv;
	float curTexH = specTex.SampleLevel( samp, curUV, outMip ).a;
	float prevLayerH = curLayerH;
	float2 prevUV = curUV;
	float prevTexH = curTexH;

	[loop]
	for( int i = 0; i < steps; i++ )
	{
		if( curTexH >= curLayerH )
		{
			break;
		}
		prevLayerH = curLayerH;
		prevUV = curUV;
		prevTexH = curTexH;
		curUV += stepUV;
		curLayerH -= stepH;
		curTexH = specTex.SampleLevel( samp, curUV, outMip ).a;
	}

	const float afterDepth = curTexH - curLayerH;
	const float beforeDepth = prevTexH - prevLayerH;
	const float denom = afterDepth - beforeDepth;
	const float weight = ( abs( denom ) > 1e-5 ) ? saturate( afterDepth / denom ) : 0.0;
	outUV = lerp( curUV, prevUV, weight );
	outHeight = lerp( curLayerH, prevLayerH, weight );
}

float SlotPomSelfShadow( float2 uv, float surfH, float3 lightTS, float4 slotParms, float mip, float pomFade, Texture2D specTex, SamplerState samp )
{
	if( slotParms.w <= 0.0 || pomFade <= 0.001 || surfH >= 0.999 || lightTS.z <= 0.001 || dot( lightTS.xy, lightTS.xy ) < 1e-8 )
	{
		return 1.0;
	}

	const float2 shadowDir = ( lightTS.xy / max( lightTS.z, 0.15 ) ) * ( ( 1.0 - surfH ) * slotParms.x * pomFade );
	float maxOccl = 0.0;

	[unroll]
	for( int i = 1; i <= 4; i++ )
	{
		const float f = 0.25 * float( i );
		const float rayH = lerp( surfH, 1.0, f );
		const float sampH = specTex.SampleLevel( samp, uv + shadowDir * f, mip ).a;
		const float occl = max( sampH - rayH, 0.0 ) * ( 1.0 - 0.5 * f );
		maxOccl = max( maxOccl, occl );
	}

	const float vis = 1.0 - saturate( maxOccl * 4.5 );
	return lerp( 1.0, vis, saturate( slotParms.w ) * pomFade );
}

float2 SlotOffsetUV( float2 uv, float3 viewTS, float hRaw, float depth )
{
	return uv - viewTS.xy * ( ( 1.0 - hRaw ) * depth );
}

float SlotCurvatureLdotN( float ldotN, float aRaw, float concaveG, float convexG )
{
	const float k = clamp( ( aRaw - ( 128.0 / 255.0 ) ) * ( 255.0 / 127.0 ), -1.0, 1.0 );
	const float g = ( k < 0.0 ) ? concaveG : convexG;
	return ( g > 0.0 && ldotN > 0.0 ) ? pow( max( ldotN, 1e-6 ), exp2( -g * k ) ) : ldotN;
}

float3 SlotCausticsApplyMask( float3 causticRGB, float aRaw, float strength )
{
	return lerp( float3( 1.0, 1.0, 1.0 ), causticRGB, saturate( aRaw * saturate( strength ) ) );
}

#endif // SLOT_RMAOD_INC_HLSL
