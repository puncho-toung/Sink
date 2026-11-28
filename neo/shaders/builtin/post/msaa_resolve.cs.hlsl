// msaa_resolve.cs.hlsl - WP-J17's timing prototype ( not the package ): the weighted resolve of the main view's
// multisampled HDR colour into _currentRenderHDR ( plans/renderer-upgrade/picture-2026-11-25/sections/06-antialiasing.md,
// "MSAA", the design's step 6 ). Each sample is weighted w = 1 / ( 1 + E * max( r, g, b ) ), E the exposure the tonemap
// applies; the pixel is sum( w * c ) / sum( w ): a resolve in roughly tonemapped space that returns linear HDR, so one
// sample of a lamp beside three of a dark wall does not own the pixel as a box resolve's mean lets it ( the bright edge
// would alias again after the tonemap ). Alpha is the plain mean. One thread a pixel, 8 x 8 a group; SAMPLE_COUNT 2, 4, 8.

#include "vulkan.hlsli"

// *INDENT-OFF*
struct MsaaResolveConstants
{
	int2	size;		// the output's size
	float	exposure;	// E
	float	pad;
};
VK_PUSH_CONSTANT ConstantBuffer<MsaaResolveConstants> g_Resolve : register( b0 );

#ifndef SAMPLE_COUNT
	#define SAMPLE_COUNT 4
#endif

Texture2DMS<float4> t_Color : register( t0 );		// the multisampled colour
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Output : register( u0 );		// _currentRenderHDR
// *INDENT-ON*

[numthreads( 8, 8, 1 )]
void main( uint3 globalId : SV_DispatchThreadID )
{
	const int2 pixel = int2( globalId.xy );
	if( pixel.x >= g_Resolve.size.x || pixel.y >= g_Resolve.size.y )
	{
		return;
	}

	float3 sum = float3( 0.0, 0.0, 0.0 );
	float weights = 0.0;
	float alpha = 0.0;

	[unroll]
	for( int s = 0; s < SAMPLE_COUNT; s++ )
	{
		float4 c = t_Color.Load( pixel, s );
		c.rgb = max( c.rgb, float3( 0.0, 0.0, 0.0 ) );
		const float w = 1.0 / ( 1.0 + g_Resolve.exposure * max( c.r, max( c.g, c.b ) ) );
		sum += c.rgb * w;
		weights += w;
		alpha += c.a;
	}

	u_Output[pixel] = float4( sum / weights, alpha * ( 1.0 / SAMPLE_COUNT ) );
}
