// SJ0 scene inputs reconstructed from SinkX M3-E, F6-F9. All source lengths
// are Doom units and these legacy masses are already kg. Gameplay producers
// and controller response belong to later stages.
#include "../SJ_Runtime.h"
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <cmath>
#include <cstdio>

namespace
{
using namespace JPH;
#define REQUIRE( x ) do { if ( !( x ) ) { fprintf( stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #x ); return false; } } while ( false )

BodyID Box( idSJWorld& world, Vec3 center, Vec3 half, float kg = 0, float friction = 0.6f, bool prescribed = false )
{
	const auto type = prescribed ? EMotionType::Kinematic : kg ? EMotionType::Dynamic : EMotionType::Static;
	BodyCreationSettings s( new BoxShape( half * SJ_METERS, SJ_RADIUS ), RVec3( center * SJ_METERS ),
		Quat::sIdentity(), type, type == EMotionType::Static ? SJ_STATIC : SJ_MOVING );
	SJ_ApplyBodySettings( s );
	s.mFriction = friction;
	if ( kg )
	{
		s.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
		s.mMassPropertiesOverride.mMass = kg;
	}
	BodyID id = world.physics.GetBodyInterface().CreateAndAddBody( s, type == EMotionType::Static ? EActivation::DontActivate : EActivation::Activate );
	if ( type == EMotionType::Dynamic && !id.IsInvalid() )
	{
		BodyLockRead lock( world.physics.GetBodyLockInterface(), id );
		if ( !lock.Succeeded() || std::abs( kg * lock.GetBody().GetMotionProperties()->GetInverseMass() - 1 ) > 1e-6f ) return {};
	}
	return id;
}

// Sweep the actual registered shape from its current pose without moving it.
// Gap comparisons allow the Jolt cast tolerance (0.0001 m).
bool Sweep( idSJWorld& world, BodyID id, Vec3 delta, BodyID obstacle, float gap )
{
	auto& bodies = world.physics.GetBodyInterface();
	const auto shape = bodies.GetShape( id );
	const RShapeCast cast( shape, Vec3::sReplicate( 1 ), bodies.GetCenterOfMassTransform( id ), delta * SJ_METERS );
	ClosestHitCollisionCollector<CastShapeCollector> hit;
	world.physics.GetNarrowPhaseQuery().CastShape( cast, {}, RVec3::sZero(), hit, {}, {}, IgnoreSingleBodyFilter( id ) );
	if ( obstacle.IsInvalid() ) return !hit.HadHit();
	return hit.HadHit() && hit.mHit.mBodyID2 == obstacle &&
		std::abs( hit.mHit.mFraction * delta.Length() - gap ) * SJ_METERS <= 0.0001f;
}

bool Ground( idSJWorld& world, bool ice = false )
{
	return !Box( world, Vec3( 0, 0, -8 ), Vec3( 256, 128, 8 ), 0, ice ? 0 : 0.6f ).IsInvalid();
}

bool PushLane( idSJRuntime& runtime, int count, float kg, bool backed, bool ice )
{
	idSJWorld world;
	if ( !world.Init( runtime ) ) return false;
	auto& bodies = world.physics.GetBodyInterface();
	const Vec3 cube = Vec3::sReplicate( 16 );
	REQUIRE( Ground( world, ice ) );
	REQUIRE( !Box( world, Vec3( -56.25f, 16, 7.875f ), Vec3( 39.75f, 24, 8 ) ).IsInvalid() );
	const Vec3 start( -32.75f, 16, 16.125f + 37 );
	const BodyID actor = Box( world, start, Vec3( 16, 16, 37 ), 0, 0.6f, true );
	REQUIRE( !actor.IsInvalid() );
	BodyID crates[5];
	for ( int i = 0; i < count; ++i )
	{
		crates[i] = Box( world, Vec3( i * 32.125f, 0, 16.125f ), cube, kg );
		REQUIRE( !crates[i].IsInvalid() );
	}
	if ( backed )
	{
		const auto wall = Box( world, Vec3( 152.625f, 0, 48 ), Vec3( 8, 48, 48 ), 0, 0 );
		REQUIRE( !wall.IsInvalid() && Sweep( world, crates[4], Vec3::sAxisX(), wall, .125f ) );
	}
	REQUIRE( world.Step( runtime, 60 ) );
	REQUIRE( Sweep( world, actor, Vec3::sAxisX() * ( 95 * .017f ), crates[0], .75f ) );
	// The prescribed endpoint includes .25 u of native clearance. The
	// separate 95 u/s push intent awaits the player bridge.
	const RVec3 end( ( start + .5f * Vec3::sAxisX() ) * SJ_METERS );
	bodies.MoveKinematic( actor, end, Quat::sIdentity(), 1.0f / 60 );
	REQUIRE( world.Step( runtime, 60 ) );
	bodies.SetLinearVelocity( actor, Vec3::sZero() );
	REQUIRE( world.Step( runtime, 60 ) );
	return ( bodies.GetPosition( actor ) - end ).Length() < 1e-6f;
}

bool Throw( idSJRuntime& runtime )
{
	idSJWorld world;
	if ( !world.Init( runtime ) ) return false;
	auto& bodies = world.physics.GetBodyInterface();
	const Vec3 cube = Vec3::sReplicate( 16 );
	REQUIRE( !Box( world, Vec3( 60, 64, 44.125f ), Vec3( 112, 112, 8 ), 0, 0 ).IsInvalid() );
	BodyID pile[2][3];
	for ( int lane = 0; lane < 2; ++lane )
		for ( int i = 0; i < 3; ++i )
		{
			pile[lane][i] = Box( world, Vec3( i * 32.125f, lane * 128.0f, 68.25f ), cube, 20 );
			REQUIRE( !pile[lane][i].IsInvalid() );
		}
	// Prescribe only the pre-release pose. Do not force any pile member asleep.
	const Vec3 eye( -106.125f, 0, 68.25f );
	const BodyID striker = Box( world, eye + 72 * Vec3::sAxisX(), cube, 20, .6f, true );
	REQUIRE( !striker.IsInvalid() );
	// Require sleep before the prescribed release without forcing activation state.
	int sleeping[2] = {};
	for ( int tick = 1; tick <= 40; ++tick )
	{
		REQUIRE( world.Step( runtime, 60 ) );
		if ( tick < 39 ) continue;
		for ( auto& lane : pile ) for ( BodyID id : lane )
		{
			if ( !bodies.IsActive( id ) ) ++sleeping[tick - 39];
			REQUIRE( bodies.GetLinearVelocity( id ).Length() < 1e-5f && bodies.GetAngularVelocity( id ).Length() < 1e-5f );
		}
	}
	REQUIRE( Sweep( world, striker, 3 * Vec3::sAxisX(), pile[0][0], 2.125f ) );
	bodies.SetMotionType( striker, EMotionType::Dynamic, EActivation::Activate );
	bodies.AddImpulse( striker, Vec3::sAxisX() * ( 5000 * SJ_METERS ) );
	REQUIRE( ( bodies.GetLinearVelocity( striker ) - Vec3::sAxisX() * ( 250 * SJ_METERS ) ).Length() < 1e-6f );
	REQUIRE( bodies.GetAngularVelocity( striker ) == Vec3::sZero() );
	float witness = 0;
	for ( int tick = 41; tick <= 43; ++tick )
	{
		REQUIRE( world.Step( runtime, 60 ) );
		REQUIRE( bodies.GetLinearVelocity( pile[0][0] ).GetX() > 0 );
		for ( BodyID id : pile[1] )
		{
			const float speed = bodies.GetLinearVelocity( id ).Length();
			REQUIRE( speed < 1e-5f && bodies.GetAngularVelocity( id ).Length() < 1e-5f );
			if ( speed > witness ) witness = speed;
		}
	}
	const float farSpeed = bodies.GetLinearVelocity( pile[0][2] ).GetX();
	printf( "F7 60 Hz sleep39=%d/6 sleep40=%d/6 farVx43=%.6f u/s peakWitness=%.9g u/s\n",
		sleeping[0], sleeping[1], farSpeed / SJ_METERS, witness / SJ_METERS );
	return sleeping[0] == 6 && sleeping[1] == 6 && farSpeed > 0;
}

// F8 is a target stream and geometric exclusion test only. No servo, no
// teleports, and no advancing a freely falling body as if it were held.
bool Carry( idSJRuntime& runtime, float kg, float distance, bool wall, bool reverse )
{
	idSJWorld world;
	if ( !world.Init( runtime ) ) return false;
	REQUIRE( Ground( world ) );
	const Vec3 eye( -72, 0, 68.25f );
	const Vec3 start = eye + 72 * Vec3::sAxisX();
	BodyID crate, obstacle;
	for ( int i = 0; i < 2; ++i )
	{
		if ( i == int( reverse ) ) crate = Box( world, start, Vec3::sReplicate( 16 ), kg );
		else if ( wall ) obstacle = Box( world, Vec3( 0, 24.625f, 72 ), Vec3( 40, 8, 40 ), 0, 0 );
	}
	REQUIRE( !crate.IsInvalid() && ( !wall || !obstacle.IsInvalid() ) );
	for ( int tick = 2; tick <= ( wall ? 61 : 121 ); ++tick )
	{
		const Vec3 newEye = eye + Vec3( wall && tick >= 26 ? 4.0f : 0, distance, 0 );
		const Vec3 delta = newEye + 72 * Vec3::sAxisX() - start;
		REQUIRE( Sweep( world, crate, delta, obstacle, .625f * delta.Length() / distance ) );
	}
	return true;
}

bool Blast( idSJRuntime& runtime )
{
	const Vec3 origin( 0, 0, 96 );
	const float kg[] = { 10, 100 };
	Vec3 twin[2];
	for ( int trial = 0; trial < 3; ++trial )
	{
		idSJWorld world;
		if ( !world.Init( runtime ) ) return false;
		auto& bodies = world.physics.GetBodyInterface();
		REQUIRE( Ground( world ) );
		const bool occluded = trial == 2;
		if ( occluded ) REQUIRE( !Box( world, Vec3( -32, 0, 96 ), Vec3( 1, 16, 16 ) ).IsInvalid() );
		BodyID id[2];
		Vec3 expected[2];
		for ( int i = 0; i < 2; ++i )
		{
			const Vec3 delta( i ? -64.0f : 64.0f, 0, 0 );
			id[i] = Box( world, origin + delta, Vec3::sReplicate( 4 ), kg[i] );
			REQUIRE( !id[i].IsInvalid() );
			RayCastResult hit;
			REQUIRE( world.physics.GetNarrowPhaseQuery().CastRay( RRayCast( RVec3( origin * SJ_METERS ), delta * SJ_METERS ), hit ) );
			const bool visible = hit.mBodyID == id[i];
			REQUIRE( visible == !( occluded && i == 1 ) );
			const Vec3 impulse = ( delta.Normalized() + .45f * Vec3::sAxisZ() ).Normalized() * ( 10000 * .1f * SJ_METERS );
			if ( trial && visible ) bodies.AddImpulse( id[i], impulse );
			const float horizontal = 1000 * SJ_METERS / ( kg[i] * std::sqrt( 1 + .45f * .45f ) );
			expected[i] = trial && visible ? Vec3( i ? -horizontal : horizontal, 0, .45f * horizontal ) : Vec3::sZero();
			REQUIRE( ( bodies.GetLinearVelocity( id[i] ) - expected[i] ).Length() < 1e-6f );
		}
		for ( int tick = 1; tick <= 3; ++tick ) REQUIRE( world.Step( runtime, 60 ) );
		for ( int i = 0; i < 2; ++i )
		{
			const Vec3 v = bodies.GetLinearVelocity( id[i] );
			if ( !trial ) twin[i] = v;
			REQUIRE( ( v - twin[i] - expected[i] ).Length() < 1e-6f && bodies.GetAngularVelocity( id[i] ) == Vec3::sZero() );
		}
	}
	return true;
}
}

bool SJ_GameFixtures( idSJRuntime& runtime )
{
	idSJFloatScope fp;
	REQUIRE( PushLane( runtime, 5, 20, false, true ) && PushLane( runtime, 5, 20, true, true ) );
	REQUIRE( PushLane( runtime, 1, 500, false, true ) && PushLane( runtime, 5, 20, false, false ) );
	for ( int kg : { 20, 40, 100, 970, 971, 1000, 1020 } ) REQUIRE( PushLane( runtime, 1, float( kg ), false, true ) );
	REQUIRE( Throw( runtime ) );
	for ( int kg : { 5, 20, 80 } ) for ( int d : { 4, 64 } ) REQUIRE( Carry( runtime, float( kg ), float( d ), false, false ) );
	for ( int kg : { 5, 80 } ) for ( bool reverse : { false, true } ) REQUIRE( Carry( runtime, float( kg ), 16, true, reverse ) );
	REQUIRE( Blast( runtime ) );
	return true;
}
#undef REQUIRE
