// ---- TRACK T ( WP-T1 ) ----
// softparticle.inc.hlsl - scene-depth and near-camera fade for soft particles.
// Caller must #define SOFT_PARTICLE_SET (3 without fog, 4 with fog) before including.
// VK_BINDING shifts: t +0 (t16 -> 16), b +256 (b2 -> 258).

#ifndef SOFTPARTICLE_INC_HLSL
#define SOFTPARTICLE_INC_HLSL

#ifndef SOFT_PARTICLE_SET
#error softparticle.inc.hlsl: define SOFT_PARTICLE_SET before the include
#endif

#include "vulkan.hlsli"

// C++ mirror: softParticleParms_t in neo/renderer/RenderBackend.h (16 bytes): per-VIEW values only, written once a view.
// WP-SFX2 (SFX-D6/D8): per-stage values live in pc.rpTexGen0T.xyz ( x invDistance, y blendRule, z debug; .w is WP-SFX1 uniformSpriteFrame );
// the caller includes renderParmSet4.inc.hlsl before this file, so pc is in scope here.
struct softParticleParms_t
{
	float4 viewParms;	// x = depthZ ( P[14] ), y = depthW ( P[10] ), z = nearStart, w = invNearLength ( 0 = off )
};

VK_BINDING( 258, SOFT_PARTICLE_SET )
cbuffer c_SoftParticleParms : register( b2 )
{
	softParticleParms_t softParticleParms;
};

VK_BINDING( 16, SOFT_PARTICLE_SET )
Texture2D<float> t_SoftParticleDepth : register( t16 );

// Matches FroxelFogViewDepth (froxel_fog.inc.hlsl): handles reversed-Z sky (0) and forward-Z far (1) without div-by-zero or NaN.
float SoftParticleViewDepth( float deviceDepth )
{
	const float denominator = deviceDepth + softParticleParms.viewParms.y;
	return ( denominator * softParticleParms.viewParms.x > 0.0 ) ? softParticleParms.viewParms.x / denominator : 1e30;
}

// Matches FroxelFogPixelViewDepth: SPIR-V SV_Position.w is 1/clip_w; D3D12/DXIL SV_Position.w is clip_w (never invert on DXIL).
float SoftParticlePixelViewDepth( float4 svPosition )
{
#if defined( SPIRV )
	return 1.0 / svPosition.w;
#else
	return SoftParticleViewDepth( svPosition.z );
#endif
}

float SoftParticleFade( float4 svPosition )
{
	const float sceneDepth = SoftParticleViewDepth( t_SoftParticleDepth.Load( int3( int2( svPosition.xy ), 0 ) ) );
	const float fragDepth  = SoftParticlePixelViewDepth( svPosition );
	const float fDepth = saturate( ( sceneDepth - fragDepth ) * pc.rpTexGen0T.x );
	const float fNear  = ( softParticleParms.viewParms.w > 0.0 ) ? saturate( ( fragDepth - softParticleParms.viewParms.z ) * softParticleParms.viewParms.w ) : 1.0;
	return fDepth * fNear;
}

float4 SoftParticleApply( float4 color, float4 svPosition )
{
	const float debugMode = pc.rpTexGen0T.z;
	if( debugMode >= 1.5 )
	{
		// 2 = soft (green), 3 = marked but hard (red); no depth load so safe even when depth is invalid
		return ( debugMode < 2.5 ) ? float4( 0.0, 1.0, 0.0, 1.0 ) : float4( 1.0, 0.0, 0.0, 1.0 );
	}

	const float f = SoftParticleFade( svPosition );
	if( debugMode >= 0.5 )
	{
		return float4( f, f, f, 1.0 );
	}

	const float rule = pc.rpTexGen0T.y;
	if( rule < 0.5 )
	{
		color.a *= f;
	}
	else if( rule < 1.5 )
	{
		color.rgb *= f;
	}
	else if( rule < 2.5 )
	{
		color.rgb = lerp( float3( 1.0, 1.0, 1.0 ), color.rgb, f );
	}
	else
	{
		color *= f;
	}
	return color;
}

#endif // SOFTPARTICLE_INC_HLSL
// ---- END TRACK T ----
