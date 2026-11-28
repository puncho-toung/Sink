// msaa_resolve.vs.hlsl - WP-J17, MSAA's resolves ( msaa_resolve.ps.hlsl, the colour; msaa_depth_resolve.ps.hlsl, the depth and
// the normals ): one triangle over the target from SV_VertexID, no vertex buffer; the pass's viewport and scissor cut it to
// the main view's rectangle.

// *INDENT-OFF*
struct VS_OUT
{
	float4 position	: SV_Position;
};
// *INDENT-ON*

void main( uint vertexId : SV_VertexID, out VS_OUT result )
{
	// the three corners of a full-screen triangle: ( 0, 0 ), ( 2, 0 ), ( 0, 2 ) in the target's unit square
	const float2 uv = float2( float( ( vertexId << 1 ) & 2 ), float( vertexId & 2 ) );
	result.position = float4( uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0 );
}
