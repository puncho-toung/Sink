// froxel_skymask_resolve.ps.hlsl - Track B.1a: resolves 1x _fogSkyMask (R8_UNORM) from _fogSkyMaskMsaa
// when Pass-2 depth prepass was replaced by msaa_depth_resolve. Returns 1.0 only where all SAMPLE_COUNT
// samples mark sky (min across samples), matching conservative pixel-center sky coverage.

#include "vulkan.hlsli"

#ifndef SAMPLE_COUNT
	#define SAMPLE_COUNT 4
#endif

// *INDENT-OFF*
Texture2DMS<float> t_SkyMaskMsaa : register( t0 );

struct PS_IN
{
	float4 posClip	: SV_Position;
	float2 uv		: TEXCOORD0;
};
// *INDENT-ON*

float main( PS_IN fragment ) : SV_Target0
{
	const int2 pix = int2( fragment.posClip.xy );
	float sky = t_SkyMaskMsaa.Load( pix, 0 ).r;
	[unroll]
	for( int s = 1; s < SAMPLE_COUNT; s++ )
	{
		sky = min( sky, t_SkyMaskMsaa.Load( pix, s ).r );
	}
	return sky;
}
