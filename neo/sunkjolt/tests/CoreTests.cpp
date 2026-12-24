// sunkJolt core regression tests. These exercise the production world and jobs.
#include "../SJ_Runtime.h"
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
using namespace JPH;
#define REQUIRE( expr ) do { if ( !( expr ) ) { fprintf( stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #expr ); return false; } } while ( false )

// Shape dimensions and pose in engine units. Mass and velocities in SI.
BodyID Add( idSJWorld& w, Vec3 p, Vec3 half, float kg, bool sphere = false, bool sleep = true, float friction = .6f )
{
	const EMotionType type = kg > 0 ? EMotionType::Dynamic : kg < 0 ? EMotionType::Kinematic : EMotionType::Static;
	RefConst<Shape> shape;
	if ( sphere ) shape = new SphereShape( half.GetX() * SJ_METERS );
	else shape = new BoxShape( half * SJ_METERS, SJ_RADIUS );
	BodyCreationSettings s( shape, p * SJ_METERS, Quat::sIdentity(), type, kg == 0 ? SJ_STATIC : SJ_MOVING );
	SJ_ApplyBodySettings( s );
	s.mAllowSleeping = sleep;
	s.mFriction = friction;
	if ( kg > 0 )
	{
		s.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
		s.mMassPropertiesOverride.mMass = kg;
	}
	return w.physics.GetBodyInterface().CreateAndAddBody( s, kg == 0 ? EActivation::DontActivate : EActivation::Activate );
}

BodyID Ground( idSJWorld& w, float kg = 0 )
{
	return Add( w, Vec3( 0, 0, -16 ), Vec3( 512, 512, 16 ), kg );
}

// A cold 68-point chain exercises the harder iterative side independently
// of a gently loaded crossover. It must stay upright and reach natural sleep.
bool TallStack( idSJRuntime& rt )
{
	idSJWorld w;
	REQUIRE( w.Init( rt ) );
	REQUIRE( !Ground( w ).IsInvalid() );
	auto& b = w.physics.GetBodyInterface();
	BodyID ids[17];
	for ( int i = 0; i < 17; ++i )
	{
		ids[i] = Add( w, Vec3( 0, 0, 16 + 32 * i ), Vec3::sReplicate( 16 ), 40 * SJ_KG );
		REQUIRE( !ids[i].IsInvalid() );
	}
	float peak = 0;
	int sleep = 0;
	for ( int t = 1; t <= 600; ++t )
	{
		REQUIRE( w.Step( rt, 60 ) );
		if ( t == 1 ) REQUIRE( w.physics.GetSJStats().mIterative == 2 );
		bool awake = false;
		for ( int i = 0; i < 17; ++i )
		{
			Vec3 delta = b.GetPosition( ids[i] ) / SJ_METERS - Vec3( 0, 0, 16 + 32 * i );
			REQUIRE( delta.Length() < 16 );
			peak = std::max( peak, delta.Length() );
			awake |= b.IsActive( ids[i] );
		}
		if ( !awake && !sleep ) sleep = t;
		if ( sleep ) REQUIRE( !awake );
	}
	printf( "Cold 17-crate tower, peak 3D excursion %.6f u, asleep tick %d\n", peak, sleep );
	return sleep > 0 && sleep < 120;
}

bool Crossover( idSJRuntime& rt )
{
	idSJWorld w;
	REQUIRE( w.Init( rt ) );
	auto& bodies = w.physics.GetBodyInterface();
	REQUIRE( !Ground( w ).IsInvalid() );
	BodyID supports[16];
	supports[0] = Add( w, Vec3( 0, 0, 8 ), Vec3( 96, 96, 8 ), 160, false, false );
	for ( int i = 0; i < 15; ++i )
		supports[i + 1] = Add( w, Vec3( 40 * ( i % 4 ) - 60, 40 * ( i / 4 ) - 60, 32 ),
			Vec3::sReplicate( 16 ), 20, false, false );
	for ( BodyID id : supports ) REQUIRE( !id.IsInvalid() );
	for ( int i = 0; i < 12; ++i ) REQUIRE( w.Step( rt, 120 ) );
	Vec3 reference[16];
	for ( int i = 0; i < 16; ++i ) reference[i] = bodies.GetPosition( supports[i] );
	BodyID load;
	float drift = 0;
	int direct = 0, iterative = 0;
	for ( int tick = 0; tick < 121; ++tick )
	{
		if ( tick == 1 )
		{
			load = Add( w, Vec3( 60, 60, 32 ), Vec3::sReplicate( 16 ), 20, true, false );
			REQUIRE( !load.IsInvalid() );
		}
		if ( tick == 61 )
		{
			bodies.RemoveBody( load );
			bodies.DestroyBody( load );
		}
		REQUIRE( w.Step( rt, 120 ) );
		const auto& stats = w.physics.GetSJStats();
		const bool loaded = tick >= 1 && tick < 61;
		if ( stats.mPoints != unsigned( loaded ? 65 : 64 ) || stats.mDirect != unsigned( !loaded ) || stats.mIterative != unsigned( loaded ) )
			fprintf( stderr, "D12 tick %d points %u direct %u iterative %u fallback %u\n", tick, stats.mPoints, stats.mDirect, stats.mIterative, stats.mFailed );
		REQUIRE( stats.mPoints == unsigned( loaded ? 65 : 64 ) && stats.mFailed == 0 );
		REQUIRE( stats.mDirect == unsigned( !loaded ) && stats.mIterative == unsigned( loaded ) );
		direct += stats.mDirect;
		iterative += stats.mIterative;
		for ( int i = 0; i < 16; ++i )
		{
			float motion = ( bodies.GetPosition( supports[i] ) - reference[i] ).Length() / SJ_METERS;
			REQUIRE( std::isfinite( motion ) );
			drift = std::max( drift, motion );
		}
	}
	printf( "D12 64 -> 65 -> 64 points, direct %d iterative %d, peak 3D shift %.8g u\n", direct, iterative, drift );
	return drift <= .1f;
}

struct Listener final : ContactListener
{
	int slept = 0;
	void OnContactSleep( const SubShapeIDPair& ) override { ++slept; }
};

bool Archive( idSJRuntime& rt )
{
	Listener listener;
	idSJWorld w;
	REQUIRE( w.Init( rt ) );
	w.physics.SetContactListener( &listener );
	auto& b = w.physics.GetBodyInterface();
	const BodyID floor = Ground( w );
	REQUIRE( !floor.IsInvalid() );
	BodyID ids[4];
	for ( int i = 0; i < 4; ++i )
	{
		ids[i] = Add( w, Vec3( i * 60, 0, 16 ), Vec3::sReplicate( 16 ), 20 );
		REQUIRE( !ids[i].IsInvalid() );
	}
	for ( int i = 0; i < 60; ++i ) REQUIRE( w.Step( rt, 60 ) );
	REQUIRE( listener.slept == 4 && w.physics.GetSJArchiveSize() == 4 && w.physics.GetSJEvents().empty() );
	StateRecorderImpl saved;
	w.physics.SaveState( saved );
	REQUIRE( !saved.IsFailed() );
	b.ActivateBody( ids[2] );
	REQUIRE( w.Step( rt, 120 ) );
	REQUIRE( w.physics.GetSJStats().mRestored == 1 && w.physics.GetSJArchiveSize() == 3 );
	const auto first = b.GetPosition( ids[2] );
	// An abandoned teleport must not invalidate the restored timeline.
	b.SetPosition( ids[2], Vec3( 0, 0, 70 * SJ_METERS ), EActivation::DontActivate );
	saved.Rewind();
	REQUIRE( w.physics.RestoreState( saved ) && !saved.IsFailed() );
	REQUIRE( w.physics.GetSJArchiveSize() == 4 && !b.IsActive( ids[2] ) );
	REQUIRE( w.physics.GetSJEvents().empty() );
	b.ActivateBody( ids[2] );
	REQUIRE( w.Step( rt, 120 ) );
	REQUIRE( b.GetPosition( ids[2] ) == first && w.physics.GetSJStats().mRestored == 1 );
	b.SetPositionAndRotation( ids[0], Vec3( 0, 0, 70 * SJ_METERS ), Quat::sIdentity(), EActivation::DontActivate );
	REQUIRE( w.physics.GetSJArchiveSize() == 2 );
	b.SetShape( ids[3], new SphereShape( 16 * SJ_METERS ), true, EActivation::DontActivate );
	REQUIRE( w.physics.GetSJArchiveSize() == 1 );
	b.RemoveBody( ids[1] );
	b.DestroyBody( ids[1] );
	REQUIRE( w.physics.GetSJArchiveSize() == 0 );
	BodyID replacement = Add( w, Vec3( 60, 0, 16 ), Vec3::sReplicate( 16 ), 20 );
	REQUIRE( replacement.GetIndex() == ids[1].GetIndex() && replacement != ids[1] );
	REQUIRE( w.Step( rt, 60 ) && w.physics.GetSJStats().mRestored == 0 );
	for ( int i = 0; i < 60; ++i ) REQUIRE( w.Step( rt, 60 ) );
	REQUIRE( w.physics.GetSJArchiveSize() == 2 );
	b.InvalidateContactCache( floor );
	REQUIRE( w.physics.GetSJArchiveSize() == 0 );
	b.RemoveBody( replacement );
	Body* detached = b.UnassignBodyID( replacement );
	REQUIRE( detached && b.AssignBodyID( detached, replacement ) );
	b.AddBody( replacement, EActivation::Activate );
	REQUIRE( w.Step( rt, 120 ) );
	{
		BodyLockRead lock( w.physics.GetBodyLockInterface(), replacement );
		REQUIRE( lock.Succeeded() && !lock.GetBody().IsCollisionCacheInvalid() );
	}
	printf( "Archive cold-cache wake, saved sleep, teleport, shape, slot reuse and shared floor purge passed\n" );
	return true;
}

bool Motion( idSJRuntime& rt )
{
	idSJWorld w;
	REQUIRE( w.Init( rt ) );
	auto& b = w.physics.GetBodyInterface();
	REQUIRE( !Ground( w ).IsInvalid() );
	auto id = Add( w, Vec3( 0, 0, 16 ), Vec3::sReplicate( 16 ), 10, true, false, 0 );
	REQUIRE( !id.IsInvalid() );
	b.SetLinearVelocity( id, Vec3( 2, 0, 0 ) );
	b.SetAngularVelocity( id, Vec3( 0, 0, 3 ) );
	REQUIRE( w.Step( rt, 120 ) );
	REQUIRE( std::abs( b.GetLinearVelocity( id ).GetX() - 2 ) < 1e-5f );
	REQUIRE( w.Step( rt, 120 ) );
	REQUIRE( std::abs( b.GetLinearVelocity( id ).GetX() - 2 * std::exp( -1.0f / 120 ) ) < 1e-5f );
	REQUIRE( std::abs( b.GetAngularVelocity( id ).GetZ() - ( 3 * std::exp( -4.0f / 120 ) - .1f / 120 ) ) < 1e-5f );
	b.SetLinearVelocity( id, Vec3( 2, 0, 6 ) );
	REQUIRE( w.Step( rt, 120 ) );
	REQUIRE( b.GetLinearVelocity( id ).GetX() == 2 && std::abs( b.GetLinearVelocity( id ).GetZ() - ( 6 - 27.0764f / 120 ) ) < 1e-5f );
	for ( int i = 0; i < 20; ++i ) REQUIRE( w.Step( rt, 120 ) );
	REQUIRE( b.GetLinearVelocity( id ).GetX() == 2 );
	return true;
}

bool Impact( idSJRuntime& rt, bool direct )
{
	idSJWorld w;
	REQUIRE( w.Init( rt ) );
	auto s = w.physics.GetPhysicsSettings();
	s.mSJDirectSolve = direct;
	s.mSJSupportedDamping = false;
	s.mNumVelocitySteps = 1;
	w.physics.SetPhysicsSettings( s );
	auto& b = w.physics.GetBodyInterface();
	REQUIRE( !Ground( w ).IsInvalid() );
	const BodyID id = Add( w, Vec3( 0, 0, 16 ), Vec3::sReplicate( 16 ), 10, true, false );
	REQUIRE( !id.IsInvalid() );
	b.SetLinearAndAngularVelocity( id, Vec3( 1, 0, -4 ), Vec3( 0, 0, 2 ) );
	REQUIRE( w.Step( rt, 120 ) );
	const auto& stats = w.physics.GetSJStats();
	REQUIRE( stats.mPoints == 1 && stats.mDirect == unsigned( direct ) && stats.mCold == unsigned( !direct ) );
	REQUIRE( b.GetLinearVelocity( id ).GetX() < .99f && std::abs( b.GetLinearVelocity( id ).GetZ() ) < 1e-5f );
	REQUIRE( b.GetAngularVelocity( id ).GetZ() < 2.0f );
	const auto& events = w.physics.GetSJEvents();
	REQUIRE( events.size() == 1 && events[0].mNew && !events[0].mMover );
	const float speed = 4 + 27.0764f / 120;
	REQUIRE( std::abs( events[0].mImpulse - 10 * speed ) < 1e-4f );
	REQUIRE( std::abs( events[0].mSignedWork - 5 * speed * speed ) < 1e-3f );
	ContactConstraintManager::SJImpulse pair[] = { events[0], events[0] };
	pair[1].mSignedWork *= -0.5f;
	REQUIRE( ContactConstraintManager::sDissipatedEnergy( pair, pair + 2 ) == 0.5f * pair[0].mSignedWork );
	pair[1].mSignedWork *= 3;
	REQUIRE( ContactConstraintManager::sDissipatedEnergy( pair, pair + 2 ) == 0 );
	return true;
}

bool SleepVeto( idSJRuntime& rt )
{
	idSJWorld w;
	REQUIRE( w.Init( rt ) );
	auto& b = w.physics.GetBodyInterface();
	REQUIRE( !Ground( w, -1 ).IsInvalid() );
	auto box = Add( w, Vec3( 0, 0, 16 ), Vec3::sReplicate( 16 ), 20 );
	REQUIRE( !box.IsInvalid() );
	for ( int i = 0; i < 300; ++i )
	{
		REQUIRE( w.Step( rt, 60 ) && b.IsActive( box ) );
		const auto& events = w.physics.GetSJEvents();
		REQUIRE( !events.empty() && events[0].mMover && std::is_sorted( events.begin(), events.end() ) );
	}
	return true;
}
}

bool SJ_CoreTests( idSJRuntime& rt )
{
	idSJFloatScope fp;
	bool ok = Crossover( rt );
	ok &= TallStack( rt );
	ok &= Archive( rt );
	ok &= Impact( rt, false );
	ok &= Impact( rt, true );
	ok &= Motion( rt );
	ok &= SleepVeto( rt );
	return ok;
}
