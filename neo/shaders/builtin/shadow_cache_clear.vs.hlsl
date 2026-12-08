// shadow_cache_clear.vs.hlsl - depth-only (PS = nullptr) full-screen triangle at z = 1.0 for static shadow cache clears.

float4 main( uint vertexId : SV_VertexID ) : SV_Position
{
	const float2 uv = float2( float( ( vertexId << 1 ) & 2 ), float( vertexId & 2 ) );
	return float4( uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 1.0, 1.0 );
}
