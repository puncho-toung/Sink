#include "../SJ_Runtime.h"
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
using namespace JPH;

BodyID Box( idSJWorld& world, Vec3Arg center, Vec3Arg half, QuatArg q, float pounds, bool sleep = true )
{
	const bool movable = pounds > 0.0f;
	BodyCreationSettings body( new BoxShape( half * SJ_METERS, SJ_RADIUS ), center * SJ_METERS, q,
		movable ? EMotionType::Dynamic : EMotionType::Static, movable ? SJ_MOVING : SJ_STATIC );
	SJ_ApplyBodySettings( body );
	body.mAllowSleeping = sleep;
	if ( movable )
	{
		body.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
		body.mMassPropertiesOverride.mMass = pounds * SJ_KG;
	}
	return world.physics.GetBodyInterface().CreateAndAddBody( body, movable ? EActivation::Activate : EActivation::DontActivate );
}

// The archived F3 uses kg. This separate SJ1 baseline uses pounds and starts
// flush so the reported displacement excludes any deliberate opening gap.
bool Stack( idSJRuntime& runtime )
{
	idSJWorld world;
	if ( !world.Init( runtime ) ) return false;
	const Quat q = Quat::sIdentity();
	if ( Box( world, Vec3( 0, 0, -16 ), Vec3( 256, 256, 16 ), q, 0 ).IsInvalid() ) return false;
	const float lb[] = { 40, 800, 16000 };
	BodyID boxes[3];
	for ( int j = 0; j < 3; ++j )
	{
		boxes[j] = Box( world, Vec3( 0, 0, 16.0f + 32 * j ), Vec3::sReplicate( 16 ), q, lb[j] );
		if ( boxes[j].IsInvalid() ) return false;
	}
	float peak = 0;
	for ( int t = 0; t < 600; ++t )
	{
		if ( !world.Step( runtime, 60 ) ) return false;
		for ( int j = 0; j < 3; ++j )
		{
			const float height = world.physics.GetBodyInterface().GetPosition( boxes[j] ).GetZ() / SJ_METERS;
			if ( !std::isfinite( height ) ) return false;
			peak = std::max( peak, std::abs( height - ( 16.0f + 32 * j ) ) );
		}
	}
	printf( "SJ1 baseline F3 40/800/16000 lb peak vertical drift %.6f u (target <0.05)\n", peak );
	return peak < 0.05f;
}

bool Slope( idSJRuntime& runtime, float degrees )
{
	idSJWorld world;
	if ( !world.Init( runtime ) ) return false;
	const Quat q = Quat::sRotation( Vec3::sAxisY(), DegreesToRadians( degrees ) );
	if ( Box( world, q * Vec3( 0, 0, -16 ), Vec3( 512, 512, 16 ), q, 0 ).IsInvalid() ) return false;
	const auto box = Box( world, q * Vec3( 0, 0, 16 ), Vec3::sReplicate( 16 ), q, 40, false );
	if ( box.IsInvalid() ) return false;
	float drift = 0;
	auto& bodies = world.physics.GetBodyInterface();
	for ( int t = 0; t < 3600; ++t )
	{
		if ( !world.Step( runtime, 60 ) || !bodies.IsActive( box ) ) return false;
		float x = bodies.GetPosition( box ).Dot( q * Vec3::sAxisX() ) / SJ_METERS;
		if ( !std::isfinite( x ) ) return false;
		drift = std::max( drift, std::abs( x ) );
	}
	printf( "SJ1 baseline F4 %g degrees, kinetic friction 0.6, 60 s awake peak tangent drift %.9g u\n", degrees, drift );
	return drift == 0.0f;
}

// M4-A F10. Six thin walls, one continuous world per axis, no teleport,
// respawn or manual position correction. Only the prescribed input changes.
bool FastBall( idSJRuntime& runtime, int axis )
{
	idSJWorld world;
	if ( !world.Init( runtime ) ) return false;
	world.physics.SetGravity( Vec3::sZero() );
	for ( int k = 0; k < 3; ++k )
	{
		Vec3 half = Vec3::sReplicate( 201 );
		half.SetComponent( k, 0.5f );
		for ( float side : { -200.5f, 200.5f } )
		{
			Vec3 center = Vec3::sZero();
			center.SetComponent( k, side );
			if ( Box( world, center, half, Quat::sIdentity(), 0 ).IsInvalid() ) return false;
		}
	}
	BodyCreationSettings d( new SphereShape( SJ_METERS ), RVec3::sZero(), Quat::sIdentity(), EMotionType::Dynamic, SJ_MOVING );
	SJ_ApplyBodySettings( d );
	d.mFriction = 0;
	d.mRestitution = 0;
	d.mAllowSleeping = false;
	d.mMotionQuality = EMotionQuality::LinearCast;
	d.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
	d.mMassPropertiesOverride.mMass = 1;
	auto& bodies = world.physics.GetBodyInterface();
	const BodyID ball = bodies.CreateAndAddBody( d, EActivation::Activate );
	if ( ball.IsInvalid() ) return false;
	int hits = 0, ccd = 0;
	float sign = 1;
	for ( int t = 1; t <= 10000; ++t )
	{
		Vec3 v = Vec3::sZero();
		v.SetComponent( axis, sign * 3600.0f );
		v.SetComponent( ( axis + 1 ) % 3, ( t & 1 ) ? 4800.0f : -4800.0f );
		bodies.SetLinearAndAngularVelocity( ball, v * SJ_METERS, Vec3::sZero() );
		if ( !world.Step( runtime, 60 ) ) return false;
		for ( const auto& e : world.physics.GetSJEvents() )
			if ( e.IsCCD() )
			{
				if ( !( e.mImpulse > 0 && e.mSignedWork > 0 && e.mPair.GetBody1ID() < e.mPair.GetBody2ID() ) ) return false;
				++ccd;
			}
		const Vec3 p = bodies.GetPosition( ball ) / SJ_METERS;
		if ( !( p.Abs().ReduceMax() < 200.0f ) ) return false;
		if ( t >= 4 && ( t - 4 ) % 7 == 0 )
		{
			if ( !( sign * p[axis] > 198.0f ) ) return false;
			++hits;
			sign = -sign;
		}
	}
	printf( "F10 axis=%d ticks=10000 verified wall approaches=%d CCD impulses=%d escapes=0\n", axis, hits, ccd );
	return hits == 1429 && ccd == hits;
}
}

bool SJ_StackBaseline( idSJRuntime& runtime )
{
	idSJFloatScope fp;
	return Stack( runtime );
}

bool SJ_SlopeBaseline( idSJRuntime& runtime )
{
	idSJFloatScope fp;
	return Slope( runtime, -35.0f ) && Slope( runtime, 35.0f );
}

bool SJ_FastBall( idSJRuntime& runtime )
{
	idSJFloatScope fp;
	for ( int i = 0; i < 3; ++i )
	{
		if ( !FastBall( runtime, i ) ) return false;
	}
	return true;
}
