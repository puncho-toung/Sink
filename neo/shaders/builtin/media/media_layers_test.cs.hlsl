// media_layers_test.cs.hlsl - the GPU test of the layer core ( track M, WP-M1a ): one thread a case of the model's table
// ( renderer/MediaLayersCases.h, uploaded by the console command mediaLayersTest gpu ), writing the optical depth, the
// step count and the two noise cuts. A development blob: it is compiled from shaders_dev.cfg, not shaders.cfg.
// Its only include is the layer core: that it compiles is the check that the core needs nothing of any other pass.

#include "builtin/media/media_layers.inc.hlsl"

struct mediaLayerTestCase_t
{
	float4	shape;		// the layer, as mediaLayerCore_t
	float4	span;
	float4	edge;
	float4	edge2;
	float4	from;		// xyz p0, w the step cap
	float4	to;			// xyz p1, w the horizontal footprint
	float4	footprint;	// x the vertical footprint; lane L S1: y 1 = the plain slab's closed form ( MediaLayerSlabDepth ), z its tail, w its reachRoot; 2 = an fBm slot's n and gradient ( MediaSlotNoiseGrad )
	float4	info;		// M1c: the layer's new lanes ( mediaLayerCore_t )
	float4	noise3;
	float4	noise1;
	float4	shape1;
	float4	noise2;
	float4	shape2;
};

// *INDENT-OFF*
StructuredBuffer<mediaLayerTestCase_t> t_Cases : register( t0 );
RWStructuredBuffer<float4> u_Out : register( u0 );
// *INDENT-ON*

[numthreads( 64, 1, 1 )]
void main( uint3 id : SV_DispatchThreadID )
{
	uint count;
	uint stride;
	t_Cases.GetDimensions( count, stride );
	if( id.x >= count )
	{
		return;
	}
	const mediaLayerTestCase_t tc = t_Cases[ id.x ];
	mediaLayerCore_t L;
	L.shape = tc.shape;
	L.span = tc.span;
	L.edge = tc.edge;
	L.edge2 = tc.edge2;
	L.info = tc.info;
	L.noise3 = tc.noise3;
	L.noise1 = tc.noise1;
	L.shape1 = tc.shape1;
	L.noise2 = tc.noise2;
	L.shape2 = tc.shape2;
	if( tc.footprint.y > 1.5 )
	{
		// lane L S1 ( the billows ): an fBm slot's n and gradient ( MediaSlotNoiseGrad ): kind in noise1, shape in shape1, q from.xy,
		// the seed from.z, the cut width to.w
		u_Out[ id.x ] = MediaSlotNoiseGrad( tc.noise1, tc.shape1, tc.from.xy, uint( tc.from.z ), tc.to.w );
		return;
	}
	if( tc.footprint.y > 0.5 )
	{
		// lane L S1: the plain slab's closed form; its noise line in shape2.xy ( the slab reads no density slot )
		const float slab = MediaLayerSlabDepth( L, tc.from.xyz, tc.to.xyz, L.span.w, tc.footprint.z, tc.footprint.w, tc.shape2.xy );
		u_Out[ id.x ] = float4( slab, 0.0, 0.0, 0.0 );
		return;
	}
	float3 stepInfo;
	const float tau = MediaLayerOpticalDepth( L, tc.from.xyz, tc.to.xyz, int( tc.from.w ), tc.to.w, tc.footprint.x, 1.0, stepInfo );
	u_Out[ id.x ] = float4( tau, stepInfo );
}
