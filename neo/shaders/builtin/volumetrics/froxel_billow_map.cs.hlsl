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
#include "builtin/media/stir_field.inc.hlsl"

struct billowMapConstants_t
{
	float4	corner;		// xy q at texel ( 0, 0 )'s corner, z the spacing ( units a texel ), w the size ( texels a side )
	float4	kind;		// MediaSlotNoiseGrad's kind: x the type, y 0, z the octaves, w the metric ( the layer's noise3 lanes )
	float4	shape;		// its shape: x the frequency ( edge.z ), y the gain ( noise3.z ), z 0, w 0 ( no bias: the blanket's )
	float4	cut;		// x the cut width ( two texels ), yzw 0
	uint4	seed;		// x the seed ( MediaLayerSeed ), yzw 0
	float4	swirlStir;	// x = numEddies (t8), y = numStirTiles (t9/t10), z = blanket top drift, w = clearScale
	float4	relOrigin;	// xy = renderOrigin.xy, z = blanket z in relative frame, w = speedClearScale
};

// *INDENT-OFF*
cbuffer c_BillowMap : register( b0 )
{
	billowMapConstants_t mapConstants;
};
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Map : register( u0 );
StructuredBuffer<swirlEddy_t> t_SwirlEddies : register( t8 );
Texture2DArray<float2> t_StirTiles : register( t9 );
StructuredBuffer<mediaStirTileGpu_t> t_StirTileMeta : register( t10 );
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

	g_MediaSteerOverride = float4( 0.0, 0.0, 0.0, 0.0 );
	g_MediaNoiseShift = float2( 0.0, 0.0 );

	float reliefScale = 1.0;
	const uint numEddies = min( uint( max( mapConstants.swirlStir.x, 0.0 ) + 0.5 ), 16u );
	const uint numStirTiles = min( uint( max( mapConstants.swirlStir.y, 0.0 ) + 0.5 ), 32u );
	if( numEddies > 0u || numStirTiles > 0u )
	{
		const float3 relPos = float3( q.x + mapConstants.swirlStir.z - mapConstants.relOrigin.x, q.y - mapConstants.relOrigin.y, mapConstants.relOrigin.z );
		float4 eddyFlow = float4( 0.0, 0.0, 0.0, 0.0 );
		[loop]
		for( uint e = 0u; e < numEddies; e++ )
		{
			eddyFlow += SteerableEvalEddy( relPos, t_SwirlEddies[ e ] );
		}
		float2 stirDisp;
		float stirDiv;
		float stirCurl;
		SampleStirTileField( t_StirTiles, t_StirTileMeta, numStirTiles, relPos.xy, stirDisp, stirDiv, stirCurl );
		g_MediaNoiseShift = -stirDisp;
		const float2 flow = eddyFlow.xy + 0.25 * stirDisp;
		const float speed = length( flow );
		if( speed > 1e-4 )
		{
			g_MediaSteerOverride = float4( flow / speed, clamp( 1.0 + speed, 1.0, 4.0 ), eddyFlow.w + 0.5 * stirCurl );
		}
		if( dot( stirDisp, stirDisp ) > 1e-8 || abs( stirDiv ) > 1e-5 )
		{
			reliefScale = clamp( 1.0 - mapConstants.swirlStir.w * stirDiv - mapConstants.relOrigin.w * length( stirDisp ), 0.05, 1.75 );
		}
	}

	const float4 ng = MediaSlotNoiseGrad( mapConstants.kind, mapConstants.shape, q, mapConstants.seed.x, mapConstants.cut.x );
	const float rel = ( ng.x - 0.5 ) * reliefScale;
	const float2 grad = ( ng.yz / mapConstants.shape.x ) * reliefScale;
	u_Map[ id.xy ] = float4( rel, grad, 1.0 );
}
