// lightgrid_trace.cs.hlsl - WP-J33, the light grid by rays ( bakeLightGrids rays ): the trace. One thread a ray of a face
// texel ( raybake.inc.hlsl gives the order and the directions ), from its probe: the nearest visible triangle and, along
// the ray up to it, the additive surfaces it crosses. Out: a hit record a ray.
//
// Visible instances are the opaque ones ( RB_MASK_OPAQUE ) and the non-opaque ones ( RB_MASK_ALPHA: alpha-tested surfaces
// and casters that spare a light ): a non-opaque candidate is committed when its surface's alpha test passes ( part C,
// bite 7: RB_AlphaPasses, the coverage stage the depth fill draws, at the footprint of the ray's texel ). The additive
// surfaces ( RB_MASK_ADDITIVE ) are found by a second query ended at the hit, every candidate accepted; their count is
// summed here, their stages' colour at the footprint of the ray's texel ( bite 8 ), and added by the shade after the hit's
// unlit stages.
//
// Built only for Vulkan ( SPIR-V ): the DXIL and DXBC runs compile shaders.cfg, which holds no line of this folder.

#define RB_SCENE 1
#define RB_FILTER_DEPTH	0.25	// part E: how far behind the hit's plane a filter surface with a polygon offset may lie
#include "global_inc.hlsl"
#include "raybake.inc.hlsl"

RWStructuredBuffer<uint4>		u_Hits		: register( u0 VK_DESCRIPTOR_SET( 0 ) );	// x triangle ( RB_NO_HIT ), y asuint( t ), z barycentrics as two halves, w additive count | front face << 31
RWStructuredBuffer<uint>		u_Counters	: register( u1 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<float4>		u_Additive	: register( u2 VK_DESCRIPTOR_SET( 0 ) );	// bite 8: [2 x ray] what the additive surfaces before the hit add; part E: [2 x ray + 1] the filters' slope over the hit

[numthreads( 64, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint3 threadId : SV_GroupThreadID )
{
	const uint probe = groupId.y;
	const uint r = groupId.x * 64 + threadId.x;		// the rays of a probe are a multiple of 64 ( 6 F F, F >= 32 )
	const uint index = probe * bc.batch.w + r;

	uint side;
	RayDesc ray;
	ray.Direction = RB_RayDirection( r, side );
	ray.Origin = t_Probes[probe].xyz;
	ray.TMin = RB_RayTMin( ray.Direction, side );
	ray.TMax = 1e30;

	const uint flags = ( ( bc.mode.y & RB_TRACE_CULL ) != 0 ) ? RAY_FLAG_CULL_BACK_FACING_TRIANGLES : RAY_FLAG_NONE;

	uint rejected = 0;
	RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
	q.TraceRayInline( t_Scene, flags, RB_MASK_OPAQUE | RB_MASK_ALPHA, ray );
	while( q.Proceed() )
	{
		if( q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE )
		{
			const uint tri = q.CandidateInstanceID() + q.CandidatePrimitiveIndex();
			const uint surface = asuint( t_Tris[tri].w );
			if( RB_AlphaPasses( t_Surfaces[surface].extra.x, tri, q.CandidateTriangleBarycentrics(), q.CandidateTriangleRayT() * bc.parms.z ) )
			{
				q.CommitNonOpaqueTriangleHit();
			}
			else
			{
				rejected++;
			}
		}
	}

	uint4 hit = uint4( RB_NO_HIT, asuint( 1e30 ), 0, 0 );
	const bool sceneHit = ( q.CommittedStatus() == COMMITTED_TRIANGLE_HIT );
	float hitT = sceneHit ? q.CommittedRayT() : 1e30;		// part E ( Neon ): q need not live past here
	uint hitTri = sceneHit ? q.CommittedInstanceID() + q.CommittedPrimitiveIndex() : RB_NO_HIT;
	float2 hitBary = sceneHit ? q.CommittedTriangleBarycentrics() : float2( 0.0, 0.0 );
	bool hitFront = sceneHit && q.CommittedTriangleFrontFace();

	// part G ( Neon G1 ): a closed areaportal ( RB_MASK_PORTAL, black ) stops the ray from the probe on, near plane or not: the
	// capture's view never floods past it, however near it lies
	{
		RayDesc portalRay = ray;
		portalRay.TMin = 0.0;
		portalRay.TMax = hitT;
		RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_FORCE_OPAQUE> qp;
		qp.TraceRayInline( t_Scene, RAY_FLAG_NONE, RB_MASK_PORTAL, portalRay );
		qp.Proceed();
		if( qp.CommittedStatus() == COMMITTED_TRIANGLE_HIT )
		{
			hitT = qp.CommittedRayT();
			hitTri = qp.CommittedInstanceID() + qp.CommittedPrimitiveIndex();
			hitBary = qp.CommittedTriangleBarycentrics();
			hitFront = true;
		}
	}

	// review stage 2 ( the probes behind walls, stage 1's 4c ): the capture culls a world surface's back face and draws behind
	// it only the areas its portal flood reached from the probe, and a room behind a wall's back is not one of them: black. So
	// the first world surface the ray meets, when it is a back face before the hit, ends the ray as a miss ( black, the far
	// plane ). World = the area models, opaque and one-sided ( RB_MASK_WORLD ); an entity model's back face stays culled, as in
	// the capture. Only where the primary rays cull ( bc.mode.y ), never in the census
	uint worldBack = 0;
	if( ( bc.extra.w & RB_EXTRA_WORLD_BACK ) != 0 && ( bc.mode.y & RB_TRACE_CULL ) != 0 && hitT > ray.TMin )
	{
		RayDesc backRay = ray;
		backRay.TMax = hitT * 0.9999;		// ( Neon ) the range is closed: a face flush behind the hit is not before it
		// a back face of the probe's own area stays culled, as in the capture, which draws the probe's own area whole ( a patch
		// or a mesh of the room seen from behind ); one of another area is black ( the capture's flood rarely reaches it )
		const int probeArea = int( t_Probes[probe].w );
		const bool allAreas = ( bc.extra.w & RB_EXTRA_WORLD_BACK_ALL ) != 0;
		RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_FORCE_NON_OPAQUE> qb;
		qb.TraceRayInline( t_Scene, RAY_FLAG_CULL_FRONT_FACING_TRIANGLES, RB_MASK_WORLD, backRay );
		while( qb.Proceed() )
		{
			const uint btri = qb.CandidateInstanceID() + qb.CandidatePrimitiveIndex();
			const int bArea = int( t_Surfaces[asuint( t_Tris[btri].w )].lights.w >> RB_SURF_AREA_SHIFT ) - 1;
			if( allAreas || bArea < 0 || probeArea < 0 || bArea != probeArea )
			{
				qb.CommitNonOpaqueTriangleHit();
			}
		}
		if( qb.CommittedStatus() == COMMITTED_TRIANGLE_HIT )
		{
			hitT = qb.CommittedRayT();		// the additive surfaces end here ( the capture draws nothing beyond )
			hitTri = RB_NO_HIT;
			worldBack = 1;
		}
	}

	const bool isHit = ( hitTri != RB_NO_HIT );
	if( worldBack != 0 )
	{
		hit.y = asuint( hitT );		// ( Neon ) a fog volume's far face beyond the back face is not drawn ( RB_FogVolumes reads it )
	}
	bool front = false;
	if( isHit )
	{
		// part D ( Neon D6 ): an unlit two-sided surface has no back face ( the census )
		front = hitFront || ( t_Surfaces[asuint( t_Tris[hitTri].w )].lights.w & RB_SURF_TWO_SIDED ) != 0;
		hit.x = hitTri;
		hit.y = asuint( hitT );
		// review stage 2 ( half B, the metal tile's second candidate ): the barycentrics as two 16-bit UNORMs ( a step of 1.5e-5
		// everywhere, against a half's 4.9e-4 near 1, rounded to nearest; RB_HitBarycentrics reads them )
		hit.z = RB_PackBarycentrics( hitBary );
		hit.w = front ? 0x80000000u : 0u;
	}

	// the additive surfaces before the hit
	RayDesc addRay = ray;
	// review stage 1: a closed portal met nearer than the near plane leaves hitT below TMin, and a ray query's TMin must not
	// exceed its TMax ( VUID-RuntimeSpirv-OpRayQueryInitializeKHR-06350 ): the range is held at TMin ( empty ), here and below
	addRay.TMax = max( hitT, addRay.TMin );
	RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> qa;
	qa.TraceRayInline( t_Scene, flags, RB_MASK_ADDITIVE, addRay );		// culled as the primary ray
	uint additive = 0;
	float3 additiveColor = float3( 0.0, 0.0, 0.0 );
	while( qa.Proceed() )
	{
		// not committed: every candidate adds, in any order ( bite 8: its unlit stages' colour )
		additive++;
		const uint atri = qa.CandidateInstanceID() + qa.CandidatePrimitiveIndex();
		additiveColor += RB_AdditiveColor( t_Surfaces[asuint( t_Tris[atri].w )], atri, qa.CandidateTriangleBarycentrics(), qa.CandidateTriangleRayT() * bc.parms.z );
	}
	// part D: the census asks whether the ray crossed a translucent surface the scene leaves out, up to a unit beyond its hit
	if( ( bc.extra.w & RB_EXTRA_CENSUS ) != 0 )
	{
		additive = min( additive, 0x3FFFFFFFu );
		RayDesc leftRay = ray;
		leftRay.TMax = isHit ? max( hitT + 1.0, leftRay.TMin ) : 1e30;
		RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> ql;
		ql.TraceRayInline( t_Scene, RAY_FLAG_CULL_BACK_FACING_TRIANGLES, RB_MASK_LEFTOUT, leftRay );	// a decal seen from behind is culled, as in a capture
		bool crossed = false;
		while( ql.Proceed() )
		{
			crossed = true;
			ql.Abort();
		}
		hit.w |= crossed ? RB_HIT_LEFTOUT : 0u;
	}
	hit.w |= min( additive, 0x7FFFFFFFu );
	// part E: the filter surfaces ( stain decals, sorted at or before SS_DECAL ) over the hit, seen from behind culled as in a
	// capture ( a two-sided one's instance culls nothing ). Every one in front of the hit; one behind it only when it has a
	// polygon offset, faces as the hit's surface ( within about 25 degrees ) and lies within RB_FILTER_DEPTH units of its
	// plane ( a decal on its wall: Neon's review, the window no longer reaches trim or a far wall's decal ). They multiply,
	// so any order; a miss has nothing below them
	float3 filterSlope = float3( 1.0, 1.0, 1.0 );
	uint filters = 0;
	if( isHit && ( bc.extra.w & RB_EXTRA_FILTERS ) != 0 )
	{
		const float3 hitN = t_Tris[hitTri].xyz;
		const float cosHit = abs( dot( ray.Direction, hitN ) );
		RayDesc filterRay = ray;
		filterRay.TMax = max( hitT + min( RB_FILTER_DEPTH / max( cosHit, 0.05 ), 1.0 ), filterRay.TMin );
		RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> qf;
		qf.TraceRayInline( t_Scene, RAY_FLAG_CULL_BACK_FACING_TRIANGLES, RB_MASK_FILTER, filterRay );
		while( qf.Proceed() )
		{
			const uint ftri = qf.CandidateInstanceID() + qf.CandidatePrimitiveIndex();
			const bakeSurface_t fsurf = t_Surfaces[asuint( t_Tris[ftri].w )];
			const float ft = qf.CandidateTriangleRayT();
			if( ft > hitT && ( ( fsurf.lights.w & RB_SURF_POLYGON_OFFSET ) == 0 || dot( t_Tris[ftri].xyz, hitN ) < 0.9 ) )
			{
				continue;
			}
			filters++;
			filterSlope *= RB_FilterSlope( fsurf, ftri, qf.CandidateTriangleBarycentrics(), ft * bc.parms.z );
		}
	}
	u_Additive[index * 2] = float4( additiveColor, 0.0 );
	u_Additive[index * 2 + 1] = float4( filterSlope, 0.0 );

	u_Hits[index] = hit;

	const uint numHits = WaveActiveCountBits( isHit );
	const uint numFront = WaveActiveCountBits( front );
	const uint numAdditive = WaveActiveSum( additive );
	const uint numRejected = WaveActiveSum( rejected );
	const uint numFilters = WaveActiveSum( filters );
	const uint numRays = WaveActiveCountBits( true );
	const uint numWorldBack = WaveActiveSum( worldBack );
	if( WaveIsFirstLane() )
	{
		InterlockedAdd( u_Counters[RB_COUNT_WORLDBACK], numWorldBack );
		InterlockedAdd( u_Counters[RB_COUNT_PRIMARY], numRays );
		InterlockedAdd( u_Counters[RB_COUNT_HITS], numHits );
		InterlockedAdd( u_Counters[RB_COUNT_FRONT], numFront );
		InterlockedAdd( u_Counters[RB_COUNT_ADDITIVE], numAdditive );
		InterlockedAdd( u_Counters[RB_COUNT_ALPHA], numRejected );
		InterlockedAdd( u_Counters[RB_COUNT_FILTER], numFilters );
	}
}
