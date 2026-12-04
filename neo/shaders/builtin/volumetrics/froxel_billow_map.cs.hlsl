// froxel_billow_map.cs.hlsl - the map of the map-wide mist's top ( track M, lane L B2; the owner's ruling 37, "Shaded billows: rebuild them
// the right way, then show me" ). Per texel, the blanket's top noise ( MediaSlotNoiseGrad, the slot the field kernel draws the top with:
// MediaLayerEdgeNoise ) at the texel's centre in the noise's own plan coordinates ( q = world xy - the drift ), cut at two texels ( width: every
// octave at the ruled keys, six texels a finest cell ): x n - 0.5, yz its gradient over the base frequency ( dn/dq / f0 ), w 1. Stored about
// the mean and in base-frequency units ( Neon's design read ): the half float keeps its finest steps there, and the sampler's black border
// ( s0 ) reads as the flat mean top. The billows' self-shadow forms ( froxel_inject_shadow_billows.cs.hlsl, t23 ) read it where a lamp's
// shadow segment crosses the mist's mean top. renderer/Passes/FroxelMediaLayers.cpp makes it again only when the eye's q leaves the middle
// half of the map or a noise key changes ( CheckBillowMap ). It includes the noise slots alone and reads no other resource.

#include "vulkan.hlsli"
#include "builtin/media/media_noise.inc.hlsl"

struct billowMapConstants_t
{
	float4	corner;		// xy q at texel ( 0, 0 )'s corner, z the spacing ( units a texel ), w the size ( texels a side )
	float4	kind;		// MediaSlotNoiseGrad's kind: x the type, y 0, z the octaves, w the metric ( the layer's noise3 lanes )
	float4	shape;		// its shape: x the frequency ( edge.z ), y the gain ( noise3.z ), z 0, w 0 ( no bias: the blanket's )
	float4	cut;		// x the cut width ( two texels ), yzw 0
	uint4	seed;		// x the seed ( MediaLayerSeed ), yzw 0
};

// *INDENT-OFF*
cbuffer c_BillowMap : register( b0 )
{
	billowMapConstants_t mapConstants;
};
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Map : register( u0 );
// *INDENT-ON*

[numthreads( 8, 8, 1 )]
void main( uint3 id : SV_DispatchThreadID )
{
	const uint size = uint( mapConstants.corner.w );
	if( id.x >= size || id.y >= size )
	{
		return;
	}
	const float2 q = mapConstants.corner.xy + ( float2( id.xy ) + 0.5 ) * mapConstants.corner.z;
	const float4 ng = MediaSlotNoiseGrad( mapConstants.kind, mapConstants.shape, q, mapConstants.seed.x, mapConstants.cut.x );
	u_Map[ id.xy ] = float4( ng.x - 0.5, ng.yz / mapConstants.shape.x, 1.0 );
}
