#include "../SJ_WorldMesh.h"
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/TriangleShape.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollideConvexVsTriangles.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <cmath>
#include <cstdio>

namespace
{
using namespace JPH;
#define REQUIRE( condition ) do { if ( !( condition ) ) { std::fprintf( stderr, "MapSweepTest:%d failed %s\n", __LINE__, #condition ); return false; } } while ( false )

// Tilted boxes on a large floor face. A reversed face axis picks the
// top of the box for manifold clipping and drives it through the floor.
// The expected witness follows from the support distance to the plane.
bool InteriorFloor()
{
	const Vec3 half = Vec3( 10.5f, 17.5f, 13.0f ) * SJ_METERS;
	RefConst<BoxShape> box = new BoxShape( half, SJ_RADIUS );
	RefConst<TriangleShape> triangle = new TriangleShape( Vec3( 512, -16, 0 ) * SJ_METERS,
		Vec3( 1536, -16, 0 ) * SJ_METERS, Vec3( 1536, 2064, 0 ) * SJ_METERS );
	struct pose_t { Vec3 center; Quat rotation; };
	const pose_t poses[] = {
		{ Vec3( 27.9257317f, 26.4896259f, .342345178f ), Quat( -.0239685103f, -.00228928542f, .930908144f, -.364458919f ) },
		{ Vec3( 26.8150978f, 23.9245014f, .342587084f ), Quat( -.0121928677f, -.0180349126f, .615535676f, .787808239f ) },
		{ Vec3( 25.0481186f, 20.3266125f, .339913696f ), Quat( -.0187559314f, .00254195137f, .200516641f, -.979507446f ) }
	};
	CollideShapeSettings settings;
	settings.mSJCheckTriangleFace = true;
	settings.mMaxSeparationDistance = .008f;
	settings.mCollectFacesMode = ECollectFacesMode::CollectFaces;
	for ( const auto& pose : poses )
	{
		ClosestHitCollisionCollector<CollideShapeCollector> hit;
		CollisionDispatch::sCollideShapeVsShape( box, triangle, Vec3::sOne(), Vec3::sOne(),
			Mat44::sRotation( pose.rotation ), Mat44::sTranslation( -pose.center ),
			SubShapeIDCreator(), SubShapeIDCreator(), settings, hit );
		const float depth = half.Dot( ( pose.rotation.Conjugated() * Vec3::sAxisZ() ).Abs() ) - pose.center.GetZ();
		REQUIRE( hit.HadHit() && hit.mHit.mPenetrationAxis.Normalized().GetZ() < -.999f );
		REQUIRE( std::abs( hit.mHit.mPenetrationDepth - depth ) < .0001f );
		REQUIRE( std::abs( hit.mHit.mContactPointOn2.GetZ() + pose.center.GetZ() ) < .0001f );
	}
	return true;
}

// The box center is above the plane, but the tilted end reaches
// underneath the exposed edge. Its shortest exit is along the box
// normal. Treating it as a floor overlap adds almost a metre of depth.
bool UndersideRim()
{
	RefConst<BoxShape> plank = new BoxShape( Vec3( 1, .2f, .1f ), SJ_RADIUS );
	RefConst<TriangleShape> floor = new TriangleShape( Vec3( 0, -2, 0 ), Vec3( 4, 0, 0 ), Vec3( 0, 2, 0 ) );
	CollideShapeSettings settings;
	settings.mSJCheckTriangleFace = true;
	settings.mMaxSeparationDistance = .008f;
	settings.mCollectFacesMode = ECollectFacesMode::CollectFaces;
	for ( float roll : { 0.0f, JPH_PI / 18 } )
	for ( float angle : { JPH_PI / 6, JPH_PI / 4, JPH_PI / 3 } )
	for ( float offset : { -.005f, 0.0f, .01f, .02f } )
	{
		const float sine = std::sin( angle ), cosine = std::cos( angle );
		const float width = .1f * std::cos( roll ) + .2f * std::sin( roll );
		const float x = -( .08f * cosine + width ) / sine + offset;
		const auto rotation = Quat::sRotation( Vec3::sAxisY(), angle ) * Quat::sRotation( Vec3::sAxisX(), roll );
		ClosestHitCollisionCollector<CollideShapeCollector> hit;
		CollisionDispatch::sCollideShapeVsShape( plank, floor, Vec3::sOne(), Vec3::sOne(),
			Mat44::sRotation( rotation ), Mat44::sTranslation( Vec3( -x, 0, -.08f ) ),
			SubShapeIDCreator(), SubShapeIDCreator(), settings, hit );
		REQUIRE( hit.HadHit() );
		REQUIRE( hit.mHit.mPenetrationAxis.Normalized().Dot( Vec3( sine, 0, cosine ) ) > .9999f );
		// Separated cores use GJK's rounded edge. Once the cores
		// overlap, EPA measures the full supporting plane instead.
		const float rounding = offset <= 0 ? SJ_RADIUS * ( std::sin( roll ) + std::cos( roll ) - 1 ) : 0;
		REQUIRE( std::abs( hit.mHit.mPenetrationDepth - ( offset * sine - rounding ) ) < .0001f );
	}
	return true;
}

// Same finite edge and witnesses, once exposed and once shared.
// Enhanced edge removal collects both. Only the exposed edge has an
// underside and the reported depth must follow the selected axis.
bool EdgeMask()
{
	RefConst<BoxShape> box = new BoxShape( Vec3( 9.5f, 17.5f, 10.5f ) * SJ_METERS, SJ_RADIUS );
	const Quat rotation( -.7028140426f, .08633645624f, .7008467913f, .08609478176f );
	const Vec3 center( 19.17661285f, 12.92635536f, .2032899112f );
	CollideShapeSettings settings;
	settings.mSJCheckTriangleFace = true;
	settings.mMaxSeparationDistance = .008f;
	settings.mCollectFacesMode = ECollectFacesMode::CollectFaces;
	settings.mActiveEdgeMode = EActiveEdgeMode::CollideWithAll;
	for ( uint8 edges : { 0, 3, 7 } )
	{
		ClosestHitCollisionCollector<CollideShapeCollector> hit;
		CollideConvexVsTriangles query( box, Vec3::sOne(), Vec3::sOne(), Mat44::sRotation( rotation ),
			Mat44::sTranslation( -center ), SubShapeID(), settings, hit );
		query.Collide( Vec3( 512, -16, 0 ) * SJ_METERS, Vec3( 1536, -16, 0 ) * SJ_METERS,
			Vec3( 1536, 2064, 0 ) * SJ_METERS, edges, SubShapeID() );
		REQUIRE( hit.HadHit() );
		const auto& h = hit.mHit;
		const Vec3 axis = h.mPenetrationAxis.Normalized();
		REQUIRE( edges == 7 ? axis.GetZ() > .01f : axis.GetZ() < -.999f );
		REQUIRE( std::abs( ( h.mContactPointOn1 - h.mContactPointOn2 ).Dot( axis ) - h.mPenetrationDepth ) < .0001f );
	}
	return true;
}

// An intentionally unstitched T, rotated through all three world axes.
// Include explicit reverse companions to exercise the two-sided case.
bool Sweep( idSJRuntime& runtime, unsigned axis, bool mirror, bool reverseLeft, bool reverseRight, int& impacts, int& rims, int& traversals )
{
	const bool twoSided = reverseLeft && reverseRight;
	const unsigned u = ( axis + 1 ) % 3;
	const unsigned v = ( axis + 2 ) % 3;
	sjMapVertex_t vertices[12]{};
	unsigned indices[12]{};
	sjMapPolygon_t polygons[6]{};
	unsigned count = 0, next = 0;
	auto tile = [&]( float x0, float y0, float x1, float y1 )
	{
		const unsigned first = next;
		for ( unsigned i = 0; i < 4; ++i )
		{
			vertices[next].xyz[u] = i == 1 || i == 2 ? x1 : x0;
			vertices[next].xyz[v] = i < 2 ? y0 : y1;
			indices[next] = next;
			++next;
		}
		const bool paired = x0 < 0 ? reverseLeft : reverseRight;
		for ( unsigned k = 0; k < ( paired ? 2U : 1U ); ++k )
		{
			polygons[count] = { first, 4, count, 1, 5, {} };
			polygons[count++].normal[axis] = k ? -1.0f : 1.0f;
		}
	};
	tile( -128, -64, 0, 64 );
	tile( 0, -64, 128, 0 );
	tile( 0, 0, 128, 64 );
	idSJWorldMesh mesh;
	sjMeshStats_t stats;
	REQUIRE( mesh.Build( { vertices, indices, polygons, next, next, count }, stats, runtime.Jobs() ) );
	REQUIRE( stats.splits == ( reverseLeft ? 2U : 1U ) && stats.ambiguous == 0 );
	idSJWorld world;
	REQUIRE( world.Init( runtime ) );
	auto settings = world.physics.GetPhysicsSettings();
	settings.mSJMapRigids = true;
	world.physics.SetPhysicsSettings( settings );
	world.physics.SetGravity( Vec3::sZero() );
	auto& bodies = world.physics.GetBodyInterface();
	ShapeRefC surface = mesh.Shape();
	if ( mirror )
	{
		auto scale = Vec3::sReplicate( 1 );
		scale.SetComponent( u, -1.f );
		surface = new ScaledShape( mesh.Shape(), scale );
	}
	BodyCreationSettings sheet( surface, RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, SJ_STATIC );
	SJ_ApplyBodySettings( sheet );
	sheet.mFriction = 0;
	REQUIRE( !bodies.CreateAndAddBody( sheet, EActivation::DontActivate ).IsInvalid() );
	// The ball covers 100 u in a single substep, enough to cross the
	// entire shell. Check seam, junction, off-centre and near-edge hits.
	for ( float side : { 1.0f, -1.0f } )
	{
		if ( !twoSided && side < 0 ) continue;
		for ( float x : { -32.0f, -0.125f, 0.0f, 0.125f, 32.0f } )
		for ( float y : { -12.0f, 0.0f, 12.0f } )
		{
			auto point = Vec3::sZero();
			point.SetComponent( axis, side * 40.0f );
			point.SetComponent( u, x );
			point.SetComponent( v, y );
			BodyCreationSettings ball( new SphereShape( SJ_METERS ), point * SJ_METERS, Quat::sIdentity(), EMotionType::Dynamic, SJ_MOVING );
			SJ_ApplyBodySettings( ball );
			ball.mFriction = 0;
			ball.mMotionQuality = EMotionQuality::LinearCast;
			ball.mLinearVelocity.SetComponent( axis, -side * 12000.0f * SJ_METERS );
			const auto id = bodies.CreateAndAddBody( ball, EActivation::Activate );
			REQUIRE( !id.IsInvalid() && world.Step( runtime, 120 ) );
			const auto landed = bodies.GetPosition( id ) / SJ_METERS;
			REQUIRE( landed[axis] * side > 0.75f && landed[axis] * side < 1.1f );
			REQUIRE( std::abs( landed[u] - x ) < .005f && std::abs( landed[v] - y ) < .005f );
			bool stopped = false;
			for ( const auto& contact : world.physics.GetSJEvents() )
			{
				if ( contact.IsCCD() && contact.mImpulse > 0.0f )
				{
					REQUIRE( std::abs( contact.mNormal[axis] ) > .9999f );
					stopped = true;
				}
			}
			REQUIRE( stopped && bodies.GetLinearVelocity( id ).Length() < SJ_METERS );
			++impacts;
			bodies.RemoveBody( id );
			bodies.DestroyBody( id );
		}
	}
	// A real perimeter must still stop a mover overlapping the sheet's
	// plane, even while its centre moves slightly away from that plane.
	for ( float side : { 1.0f, -1.0f } )
	{
		if ( !twoSided && side < 0 ) continue;
		for ( bool round : { false, true } )
		{
			auto start = Vec3::sZero();
			start.SetComponent( u, -138 );
			start.SetComponent( v, 2 );
			start.SetComponent( axis, side );
			const Shape* shape = round ? static_cast<const Shape*>( new SphereShape( 4 * SJ_METERS ) ) :
				static_cast<const Shape*>( new BoxShape( Vec3::sReplicate( 4 * SJ_METERS ), SJ_RADIUS ) );
			BodyCreationSettings mover( shape, start * SJ_METERS, Quat::sIdentity(), EMotionType::Dynamic, SJ_MOVING );
			SJ_ApplyBodySettings( mover );
			mover.mFriction = 0;
			mover.mMotionQuality = EMotionQuality::LinearCast;
			mover.mLinearVelocity.SetComponent( axis, 12 * side * SJ_METERS );
			mover.mLinearVelocity.SetComponent( u, 3600 * SJ_METERS );
			const auto id = bodies.CreateAndAddBody( mover, EActivation::Activate );
			REQUIRE( !id.IsInvalid() && world.Step( runtime, 120 ) );
			REQUIRE( bodies.GetPosition( id )[u] / SJ_METERS < -128 );
			bool rim = false;
			for ( const auto& hit : world.physics.GetSJEvents() )
				if ( hit.IsCCD() && hit.mImpulse > 0 && std::abs( hit.mNormal[u] ) > .8f ) rim = true;
			REQUIRE( rim );
			++rims;
			bodies.RemoveBody( id );
			bodies.DestroyBody( id );
		}
	}
	// Tangential CCD uses Jolt's active-edge table. Exercise both sides
	// just inside the normal contact slop at 10 units per substep.
	for ( float side : { 1.0f, -1.0f } )
	{
		if ( !twoSided && side < 0 ) continue;
		for ( float lift : { -.002f, 0.0f, .002f } )
		for ( float sign : { -1.0f, 1.0f } )
		for ( float y : { 0.0f, 8.0f } )
		for ( bool round : { false, true } )
		{
			auto start = Vec3::sZero();
			start.SetComponent( axis, side * 3.96f );
			start.SetComponent( u, sign * -55.0f );
			start.SetComponent( v, y );
			const Shape* shape = round ? static_cast<const Shape*>( new SphereShape( 4 * SJ_METERS ) ) :
				static_cast<const Shape*>( new BoxShape( Vec3::sReplicate( 4 * SJ_METERS ), SJ_RADIUS ) );
			BodyCreationSettings mover( shape, start * SJ_METERS, Quat::sIdentity(), EMotionType::Dynamic, SJ_MOVING );
			SJ_ApplyBodySettings( mover );
			mover.mFriction = 0;
			mover.mMotionQuality = EMotionQuality::LinearCast;
			mover.mLinearVelocity.SetComponent( u, sign * 1200.0f * SJ_METERS );
			mover.mLinearVelocity.SetComponent( axis, side * lift * 120 * SJ_METERS );
			const auto id = bodies.CreateAndAddBody( mover, EActivation::Activate );
			REQUIRE( !id.IsInvalid() );
			// Inward motion is stopped by the supporting contact at time
			// zero. The tangential component must remain unimpeded.
			const float travel = lift < 0 ? 0.f : lift;
			for ( int step = 1; step <= 11; ++step )
			{
				REQUIRE( world.Step( runtime, 120 ) );
				const auto position = bodies.GetPosition( id ) / SJ_METERS;
				const auto velocity = bodies.GetLinearVelocity( id ) / SJ_METERS;
				REQUIRE( std::abs( position[u] - sign * ( 10 * step - 55 ) ) < .01f );
				REQUIRE( std::abs( position[axis] - start[axis] - side * travel * step ) < .01f && std::abs( position[v] - y ) < .01f );
				REQUIRE( std::abs( velocity[u] - sign * 1200 ) < .1f && std::abs( velocity[axis] - side * travel * 120 ) < .1f );
			}
			bodies.RemoveBody( id );
			bodies.DestroyBody( id );
			++traversals;
		}
	}
	return true;
}
}

int main()
{
	idSJFloatScope fp;
	idSJRuntime runtime;
	if ( !runtime.Init( 4 ) ) return 2;
	if ( !InteriorFloor() || !UndersideRim() || !EdgeMask() ) return 1;
	int impacts = 0, rims = 0, traversals = 0;
	for ( bool mirror : { false, true } )
	for ( unsigned axis = 0; axis < 3; ++axis )
		for ( bool reverseLeft : { false, true } )
			for ( bool reverseRight : { false, true } )
				if ( !Sweep( runtime, axis, mirror, reverseLeft, reverseRight, impacts, rims, traversals ) ) return 1;
	if ( !runtime.Shutdown() || impacts != 450 || rims != 60 || traversals != 720 ) return 3;
	std::printf( "MapSweepTest %d normal impacts, %d exposed rims, zero tunnels, %d tangential traversals\n", impacts, rims, traversals );
	return 0;
}
