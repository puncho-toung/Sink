// WP-SPRITE-FX (Stage 4): Screen-aligned quad VS driven by projected OBB NDC bounds (no vertex buffer).

#include "builtin/post/fx_volume_cb.h"

// *INDENT-OFF*
cbuffer c_FxVolume : register( b0 )
{
	FxVolumeConstants g_Fx;
};

struct VS_OUT
{
	float4 position : SV_Position;
};
// *INDENT-ON*

void main( uint vertexId : SV_VertexID, out VS_OUT result )
{
	const float x = ( ( vertexId & 1u ) != 0u ) ? g_Fx.screenRect.z : g_Fx.screenRect.x;
	const float y = ( ( vertexId & 2u ) != 0u ) ? g_Fx.screenRect.w : g_Fx.screenRect.y;
	result.position = float4( x, y, 0.0, 1.0 );
}
