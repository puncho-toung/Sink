// avboit_composite.vs.hlsl - Wave 4D ( AVBOIT ) Pass 4:
// Fullscreen triangle vertex shader from SV_VertexID (no vertex buffer).

// *INDENT-OFF*
struct VS_OUT
{
	float4 position	: SV_Position;
};
// *INDENT-ON*

void main( uint vertexId : SV_VertexID, out VS_OUT result )
{
	const float2 uv = float2( float( ( vertexId << 1 ) & 2 ), float( vertexId & 2 ) );
	result.position = float4( uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0 );
}
