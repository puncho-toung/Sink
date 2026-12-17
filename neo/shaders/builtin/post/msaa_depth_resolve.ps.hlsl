// msaa_depth_resolve.ps.hlsl - Track B.1a: resolves single-sampled _currentDepth from multisampled _msaaDepth
// when G-buffer and motion vectors are not needed, replacing the single-sampled Pass-2 depth prepass.
// Computes conservative farthest depth across SAMPLE_COUNT samples (min under ID_REVERSED_Z, max otherwise).

#include "vulkan.hlsli"

#ifndef SAMPLE_COUNT
	#define SAMPLE_COUNT 4
#endif

// *INDENT-OFF*
Texture2DMS<float> t_MsaaDepth : register( t0 );
// *INDENT-ON*

float main( in float4 position : SV_Position ) : SV_Depth
{
	const int2 pixel = int2( position.xy );
	float depth = t_MsaaDepth.Load( pixel, 0 ).r;
	[unroll]
	for( int s = 1; s < SAMPLE_COUNT; s++ )
	{
		const float sampleDepth = t_MsaaDepth.Load( pixel, s ).r;
#if ID_REVERSED_Z
		depth = min( depth, sampleDepth );
#else
		depth = max( depth, sampleDepth );
#endif
	}
	return depth;
}
