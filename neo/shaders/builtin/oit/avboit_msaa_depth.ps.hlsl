// avboit_msaa_depth.ps.hlsl - Wave 4D ( AVBOIT ) Pass 0:
// Pre-resolve farthest scene depth (MSAA 2x2 or single-sample 2x2 / 1x) into 1x D32 for Pass 3 hardware depth testing.

#define AVBOIT_NO_DRAW_BINDINGS
#define AVBOIT_CUSTOM_VIEW_CB
#include "builtin/oit/avboit_common.inc.hlsl"

// *INDENT-OFF*
struct AvboitMsaaDepthCB
{
	int2	viewOrigin;
	int2	viewMax;
	uint	sampleCount;
	uint	isHalfRes;
	uint	pad0;
	uint	pad1;
};
VK_PUSH_CONSTANT ConstantBuffer<AvboitMsaaDepthCB> pcMsaaDepth : register( b0 );

#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
Texture2DMS<float>	t_MsaaDepth		: register( t0 );
#else
Texture2D<float>	t_CurrentDepth	: register( t0 );
#endif
// *INDENT-ON*

float main( in float4 position : SV_Position ) : SV_Depth
{
	const int2 localPx = int2( position.xy );
	const int2 vpMin = pcMsaaDepth.viewOrigin;
	const int2 vpMax = pcMsaaDepth.viewMax;

#if ID_REVERSED_Z
	float farZ = 1.0;
#else
	float farZ = 0.0;
#endif

#if defined( USE_MSAA_DEPTH ) && USE_MSAA_DEPTH
	const int n = clamp( int( pcMsaaDepth.sampleCount ), 1, 8 );
	if( pcMsaaDepth.isHalfRes != 0u )
	{
		const int2 basePx = vpMin + localPx * 2;
		[unroll]
		for( int dy = 0; dy < 2; ++dy )
		{
			[unroll]
			for( int dx = 0; dx < 2; ++dx )
			{
				const int2 p = clamp( basePx + int2( dx, dy ), vpMin, vpMax );
				[loop]
				for( int s = 0; s < n; ++s )
				{
					const float z = t_MsaaDepth.Load( p, s );
					#if ID_REVERSED_Z
					farZ = min( farZ, z );
					#else
					farZ = max( farZ, z );
					#endif
				}
			}
		}
	}
	else
	{
		const int2 p = clamp( vpMin + localPx, vpMin, vpMax );
		[loop]
		for( int s = 0; s < n; ++s )
		{
			const float z = t_MsaaDepth.Load( p, s );
			#if ID_REVERSED_Z
			farZ = min( farZ, z );
			#else
			farZ = max( farZ, z );
			#endif
		}
	}
#else
	if( pcMsaaDepth.isHalfRes != 0u )
	{
		const int2 basePx = vpMin + localPx * 2;
		[unroll]
		for( int dy = 0; dy < 2; ++dy )
		{
			[unroll]
			for( int dx = 0; dx < 2; ++dx )
			{
				const int2 p = clamp( basePx + int2( dx, dy ), vpMin, vpMax );
				const float z = t_CurrentDepth.Load( int3( p, 0 ) );
				#if ID_REVERSED_Z
				farZ = min( farZ, z );
				#else
				farZ = max( farZ, z );
				#endif
			}
		}
	}
	else
	{
		const int2 p = clamp( vpMin + localPx, vpMin, vpMax );
		farZ = t_CurrentDepth.Load( int3( p, 0 ) );
	}
#endif
	return farZ;
}
