// lightgrid_shade_standin.cs.hlsl - WP-J33, the light grid by rays: bite 6's stand-in shade, for the speed trial and the
// geometry gate; part C replaces it by the shade programs ( lightgrid_shade.cs, LL_EvaluateRecord ). One thread a ray.
//
// RB_SHADE_STANDIN: at a hit, each light of the surface's list whose bounds hold the hit adds its colour x N.L x a
// quadratic falloff, behind one shadow ray to the light if it casts shadows ( casters by the scene's RB_MASK_CASTER,
// from both sides; a non-opaque caster is taken as it comes until part C's alpha test ). Each additive surface the
// trace crossed adds a small constant. Not the bake's light: a load of the same shape ( a light loop, the shadow rays )
// for timing it.
// RB_SHADE_NOSHADOW: the same without shadow rays ( a later bounce's shape, its grid read left out ).
// RB_SHADE_DISTANCE: red the hit's distance x RB_DISTANCE_SCALE ( a half float holds 65,504 ), green 1 on a front face, blue 1 on a hit; 0 for a miss ( rayCompare ).

// Part C: the scene's tables come from raybake.inc.hlsl ( RB_SCENE ), as the shade programs take them; the stand-in stays
// for rayInfo's comparison of the two shades' cost.

#define RB_SCENE 1
#include "global_inc.hlsl"
#include "raybake.inc.hlsl"

StructuredBuffer<uint4>			t_Hits		: register( t2 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_LightList	: register( t5 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<bakeLight_t>	t_Lights	: register( t6 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<float4>		u_Radiance	: register( u0 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<uint>		u_Counters	: register( u1 VK_DESCRIPTOR_SET( 0 ) );

[numthreads( 64, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID )
{
	const uint probe = groupId.y;
	const uint r = groupId.x * 64 + threadId.x;
	const uint index = probe * bc.batch.w + r;

	const uint4 hit = t_Hits[index];
	float3 radiance = float3( 0, 0, 0 );
	uint shadowRays = 0;

	if( hit.x != RB_NO_HIT )
	{
		const float t = asfloat( hit.y );
		if( bc.mode.x == RB_SHADE_DISTANCE )
		{
			radiance = float3( t * RB_DISTANCE_SCALE, ( hit.w & 0x80000000u ) != 0 ? 1.0 : 0.0, 1.0 );
		}
		else
		{
			uint side;
			const float3 dir = RB_RayDirection( r, side );
			const float3 pos = t_Probes[probe].xyz + dir * t;
			const float4 tri = t_Tris[hit.x];
			float3 n = tri.xyz;
			if( dot( n, dir ) > 0.0 )
			{
				n = -n;		// a two-sided surface seen from behind
			}
			const uint4 surf = t_Surfaces[asuint( tri.w )].lights;

			for( uint i = 0; i < surf.y; i++ )
			{
				const bakeLight_t light = t_Lights[t_LightList[surf.x + i]];
				if( any( pos < light.boundsMin.xyz ) || any( pos > light.boundsMax.xyz ) )
				{
					continue;
				}
				const uint lflags = asuint( light.originFlags.w );
				float3 toLight = light.originFlags.xyz - pos;
				const float dist = length( toLight );
				toLight /= max( dist, 1e-4 );
				float nDotL = dot( n, toLight );
				if( ( lflags & RB_LIGHT_AMBIENT ) != 0 )
				{
					nDotL = 1.0;
				}
				if( nDotL <= 0.0 )
				{
					continue;
				}
				const float fall = saturate( 1.0 - dist / max( light.boundsMin.w, 1.0 ) );
				if( fall <= 0.0 )
				{
					continue;		// past the light's reach: a light's falloff is 0 there, no shadow ray needed
				}
				float visible = 1.0;
				if( bc.mode.x == RB_SHADE_STANDIN && ( lflags & RB_LIGHT_SHADOWS ) != 0 )
				{
					RayDesc sray;
					sray.Origin = pos + n * bc.parms.y;
					sray.Direction = toLight;
					sray.TMin = 0.0;
					sray.TMax = max( dist - bc.parms.y, 0.0 );
					RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> sq;
					sq.TraceRayInline( t_Scene, RAY_FLAG_NONE, RB_MASK_CASTER, sray );
					while( sq.Proceed() )
					{
						if( sq.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE )
						{
							sq.CommitNonOpaqueTriangleHit();	// part C: the caster's alpha test
						}
					}
					visible = ( sq.CommittedStatus() == COMMITTED_NOTHING ) ? 1.0 : 0.0;
					shadowRays++;
				}
				radiance += light.color.rgb * ( nDotL * fall * fall * visible );
			}
			radiance *= 0.5;		// a grey surface
			radiance += ( hit.w & 0x7FFFFFFFu ) * 0.01;
		}
	}

	// part D: the census ( RB_EXTRA_CENSUS ): blue's sign marks a ray that crossed a translucent surface the scene leaves out
	// ( within a unit beyond its hit: decals lie on walls ); blue stays 1 on a hit and becomes -0.5 on a miss
	if( bc.mode.x == RB_SHADE_DISTANCE && ( bc.extra.w & RB_EXTRA_CENSUS ) != 0 && ( hit.w & RB_HIT_LEFTOUT ) != 0 )
	{
		radiance.b = ( hit.x != RB_NO_HIT ) ? -1.0 : -0.5;
	}

	u_Radiance[index] = float4( radiance, 0.0 );

	const uint numShadow = WaveActiveSum( shadowRays );
	if( WaveIsFirstLane() )
	{
		InterlockedAdd( u_Counters[RB_COUNT_SHADOW], numShadow );
	}
}
