// msaa_copy.ps.hlsl - WP-J17 phase B, a multisampled main view's copy of the screen for its reflection stages ( RenderBackend.cpp,
// MsaaCopyColor ): the multisampled colour drawn so far into _currentRender, one sample a pixel, where every other view blits
// _currentRenderHDR there. COPY_MEAN 0 takes sample 0, a picture of one sample a pixel as a view without MSAA has; 1 the plain
// mean of the samples. The values are copied as the blit copies them. SAMPLE_COUNT 2, 4, 8.

#include "vulkan.hlsli"

#ifndef SAMPLE_COUNT
	#define SAMPLE_COUNT 4
#endif

// *INDENT-OFF*
Texture2DMS<float4> t_Color : register( t0 );
// *INDENT-ON*

float4 main( in float4 position : SV_Position ) : SV_Target0
{
	const int2 pixel = int2( position.xy );
#if COPY_MEAN
	float4 sum = float4( 0.0, 0.0, 0.0, 0.0 );
	[unroll]
	for( int s = 0; s < SAMPLE_COUNT; s++ )
	{
		sum += t_Color.Load( pixel, s );
	}
	return sum * ( 1.0 / SAMPLE_COUNT );
#else
	return t_Color.Load( pixel, 0 );
#endif
}
