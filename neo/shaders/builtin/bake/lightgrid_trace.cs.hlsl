// lightgrid_trace.cs.hlsl - WP-J33, the light grid by rays ( bakeLightGrids rays ): the trace program. Part A's stub:
// one ray a thread against the bake's scene, its hit distance out ( -1 for a miss ). It holds the bake target's place
// in the build ( bake.cfg, a SPIR-V-only ShaderMake run at shader model 6.0 ) and shows the target compiles ray queries;
// part B writes the trace itself ( the face texel's directions, the hit record for the shade program ).
//
// Built only for Vulkan ( SPIR-V ): the DXIL and DXBC runs compile shaders.cfg, which holds no line of this folder.

#include "vulkan.hlsli"

struct bakeRay_t
{
	float4	originTMin;		// xyz world origin, w the ray's start distance
	float4	dirTMax;		// xyz unit direction, w the ray's end distance
};

RaytracingAccelerationStructure	t_Scene		: register( t0 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<bakeRay_t>		t_Rays		: register( t1 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<float>		u_HitT		: register( u0 VK_DESCRIPTOR_SET( 0 ) );

[numthreads( 64, 1, 1 )]
void main( uint3 id : SV_DispatchThreadID )
{
	uint numRays, stride;
	t_Rays.GetDimensions( numRays, stride );
	if( id.x >= numRays )
	{
		return;
	}

	const bakeRay_t ray = t_Rays[id.x];
	RayDesc desc;
	desc.Origin = ray.originTMin.xyz;
	desc.TMin = ray.originTMin.w;
	desc.Direction = ray.dirTMax.xyz;
	desc.TMax = ray.dirTMax.w;

	RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
	q.TraceRayInline( t_Scene, RAY_FLAG_NONE, 0xFF, desc );
	while( q.Proceed() )
	{
		// FORCE_OPAQUE: no candidate stops the walk; part B's alpha test goes here once a flag lets candidates through
	}

	u_HitT[id.x] = ( q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ) ? q.CommittedRayT() : -1.0;
}
