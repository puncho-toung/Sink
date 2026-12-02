// lightgrid_resolve.cs.hlsl - WP-J33, the light grid by rays: the resolve. One thread a face texel: the mean of its
// sub-rays' radiance, rounded to half floats, out as RGBA16 ( alpha 0 ) at the texel's place in the batch's faces
// ( probe, side, row, column ). The read-back keeps RGB and sets a texel with a non-finite channel to 0 in all three,
// as the capture's read-back does ( D17 ), and counts it.

#include "raybake.inc.hlsl"

StructuredBuffer<float4>		t_Radiance	: register( t0 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<uint2>		u_Faces		: register( u0 VK_DESCRIPTOR_SET( 0 ) );

[numthreads( 64, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID )
{
	const uint probe = groupId.y;
	const uint texel = groupId.x * 64 + threadId.x;		// 6 F F texels a probe, a multiple of 64
	const uint numSub = bc.batch.y * bc.batch.y;
	const uint first = probe * bc.batch.w + texel * numSub;

	float3 sum = float3( 0, 0, 0 );
	for( uint s = 0; s < numSub; s++ )
	{
		sum += t_Radiance[first + s].rgb;
	}
	const float3 mean = sum / float( numSub );

	u_Faces[probe * bc.mode.w + texel] = uint2( f32tof16( mean.r ) | ( f32tof16( mean.g ) << 16 ), f32tof16( mean.b ) );
}
