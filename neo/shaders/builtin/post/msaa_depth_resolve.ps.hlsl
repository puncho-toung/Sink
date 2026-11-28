// msaa_depth_resolve.ps.hlsl - WP-J17, MSAA's depth and normals resolve, right behind the G-buffer pass of a multisampled main
// view: the one single-sampled depth every screen-space reader takes ( the Hi-Z and through it the reflections, the fog's
// columns and apply, the bloom's fog glow; SSAO; the motion vectors and TAA; the post-process stages' depth test; the debug
// views ), written into _currentDepth by SV_Depth, and the normals into _currentNormals ( SSAO, the reflection stages, the
// retro looks ). Both come from the pixel's nearest sample, so SSAO never pairs one surface's depth with another's normal,
// and an edge pixel is the foreground's for the motion vectors. With RESOLVE_SKY the fog's sky mask too, from the same sample,
// so the fog's apply fogs a pixel as the sky exactly where its depth is the sky's. SAMPLE_COUNT 2, 4, 8.

#include "vulkan.hlsli"

#ifndef SAMPLE_COUNT
	#define SAMPLE_COUNT 4
#endif

// *INDENT-OFF*
Texture2DMS<float> t_Depth : register( t0 );		// the depth aspect of the multisampled depth
Texture2DMS<float4> t_Normals : register( t1 );
#if RESOLVE_SKY
	Texture2DMS<float4> t_SkyMask : register( t2 );
#endif

struct PS_OUT
{
	float4 normals : SV_Target0;
#if RESOLVE_SKY
	float4 sky : SV_Target1;
#endif
	float depth : SV_Depth;
};
// *INDENT-ON*

void main( in float4 position : SV_Position, out PS_OUT result )
{
	const int2 pixel = int2( position.xy );

	float nearest = t_Depth.Load( pixel, 0 );
	int nearestSample = 0;
	[unroll]
	for( int s = 1; s < SAMPLE_COUNT; s++ )
	{
		const float depth = t_Depth.Load( pixel, s );
		if( DEPTH_CONVENTION_NEARER( depth, nearest ) )
		{
			nearest = depth;
			nearestSample = s;
		}
	}

	result.depth = nearest;
	result.normals = t_Normals.Load( pixel, nearestSample );
#if RESOLVE_SKY
	result.sky = t_SkyMask.Load( pixel, nearestSample );
#endif
}
