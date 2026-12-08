// shadow_cache_copy_inst.vs.hlsl - vertex stage of batched instanced shadow-cache tile copy.
#include <shadow_cache_copy.cb.h>

// *INDENT-OFF*
#ifdef SPIRV

[[vk::push_constant]] ConstantBuffer<ShadowCacheCopyBatchConstants> g_Batch;

#else

cbuffer g_Batch : register( b0 )
{
	ShadowCacheCopyBatchConstants g_Batch;
}

#endif

StructuredBuffer<ShadowCacheCopyConstants> t_Instances : register( t1 );

struct VS_OUT
{
	float4 posClip					: SV_Position;
	nointerpolation int4 tileData	: TEXCOORD0;
	nointerpolation int4 srcData	: TEXCOORD1;
};
// *INDENT-ON*

void main( uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID, out VS_OUT result )
{
	const ShadowCacheCopyConstants inst = t_Instances[g_Batch.baseInstance + instanceId];
	static const float2 kCorners[6] =
	{
		float2( 0.0, 0.0 ), float2( 1.0, 0.0 ), float2( 0.0, 1.0 ),
		float2( 0.0, 1.0 ), float2( 1.0, 0.0 ), float2( 1.0, 1.0 )
	};
	const float2 q = kCorners[vertexId];
	const float2 px = float2( inst.tileOrigin ) + q * ( float )inst.tileRes;

	result.posClip = float4( ( px.x * g_Batch.invAtlasSize.x ) * 2.0 - 1.0, 1.0 - ( px.y * g_Batch.invAtlasSize.y ) * 2.0, 0.0, 1.0 );
	result.tileData = int4( inst.tileOrigin, inst.res, inst.tileRes );
	result.srcData = int4( inst.sourceOrigin, inst.wrap );
}
