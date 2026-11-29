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

// C++ mirror: softParticleParms_t in neo/renderer/RenderBackend.h (32 bytes)
struct softParticleParms_t
{
	float4 softParms;	// x = invDistance (1 / D), y = blendRule (0..3), z = depthZ (P[14]), w = depthW (P[10])
	float4 nearParms;	// x = nearStart, y = invNearLength (0 = off), z = debugMode (0 off, 1 fade grey, 2 soft green, 3 hard red), w = 0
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
	const float denominator = deviceDepth + softParticleParms.softParms.w;
	return ( denominator * softParticleParms.softParms.z > 0.0 ) ? softParticleParms.softParms.z / denominator : 1e30;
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
	const float fDepth = saturate( ( sceneDepth - fragDepth ) * softParticleParms.softParms.x );
	const float fNear  = ( softParticleParms.nearParms.y > 0.0 ) ? saturate( ( fragDepth - softParticleParms.nearParms.x ) * softParticleParms.nearParms.y ) : 1.0;
	return fDepth * fNear;
}

float4 SoftParticleApply( float4 color, float4 svPosition )
{
	const float debugMode = softParticleParms.nearParms.z;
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

	const float rule = softParticleParms.softParms.y;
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
