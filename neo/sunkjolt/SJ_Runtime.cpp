#include "SJ_Runtime.h"
#include "SJ_Probe.h"

#include <Jolt/Core/Factory.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Physics/PhysicsUpdateContext.h>
#include <optional>
#include <system_error>

namespace
{
// Protect Jolt's singleton factory from a second owner. No lock in Update.
std::atomic_flag registered = ATOMIC_FLAG_INIT;
thread_local std::optional<idSJFloatScope> workerScope;
}

idSJFloatScope::idSJFloatScope() noexcept
{
#ifdef JPH_USE_SSE
	saved = _mm_getcsr();
	_mm_setcsr( 0x9fc0U );
#endif
}

idSJFloatScope::~idSJFloatScope() noexcept
{
#ifdef JPH_USE_SSE
	_mm_setcsr( saved );
#endif
}

bool idSJFloatScope::Valid()
{
#ifdef JPH_USE_SSE
	// Permit arithmetic to set the six sticky status flags.
	return ( _mm_getcsr() & ~0x3fU ) == 0x9fc0U;
#else
	return true;
#endif
}

bool idSJRuntime::Init( int concurrency )
{
	idSJFloatScope fp;
	if ( concurrency < 1 || concurrency > JPH::PhysicsUpdateContext::cMaxConcurrency || registered.test_and_set() )
	{
		return false;
	}
	if ( JPH::Factory::sInstance || !JPH::VerifyJoltVersionID() )
	{
		registered.clear();
		return false;
	}
	JPH::RegisterDefaultAllocator();
	JPH::Factory::sInstance = new JPH::Factory();
	JPH::RegisterTypes();
	temp = new JPH::TempAllocatorImpl( 32U << 20 );
	started = 0;
	exited = 0;
	faults = 0;
	jobs = new JPH::JobSystemThreadPool();
	jobs->SetThreadInitFunction( [this]( int )
	{
		workerScope.emplace();
		if ( !idSJFloatScope::Valid() ) ++faults;
		++started;
	} );
	jobs->SetThreadExitFunction( [this]( int )
	{
		if ( !idSJFloatScope::Valid() ) ++faults;
		workerScope.reset();
		++exited;
	} );
#if defined(__cpp_exceptions) && __cpp_exceptions
	try
	{
#endif
		jobs->Init( JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, concurrency - 1 );
#if defined(__cpp_exceptions) && __cpp_exceptions
	}
	catch ( const std::system_error& )
	{
		Shutdown();
		return false;
	}
#endif
	if ( jobs->GetMaxConcurrency() != concurrency )
	{
		Shutdown();
		return false;
	}
	return true;
}

bool idSJRuntime::Shutdown()
{
	if ( !jobs ) return true;
	idSJFloatScope fp;
	const int expected = jobs->GetMaxConcurrency() - 1;
	// Joining can execute remaining jobs on this thread.
	delete jobs;
	jobs = nullptr;
	const bool ok = started == expected && exited == expected && faults == 0 && temp->IsEmpty();
	delete temp;
	temp = nullptr;
	JPH::UnregisterTypes();
	delete JPH::Factory::sInstance;
	JPH::Factory::sInstance = nullptr;
	registered.clear();
	return ok;
}

bool idSJWorld::Init( const idSJRuntime& runtime )
{
	if ( initialized || !runtime.Jobs() ) return false;
	idSJFloatScope fp;
	// Match Jolt's two locks per thread to our configured pool. Hosts may
	// have many more hardware threads and Update takes every stripe at idle.
	const auto locks = JPH::GetNextPowerOf2( 2U * runtime.Jobs()->GetMaxConcurrency() );
	physics.Init( 8192, locks, 32768, 16384, *this, *this, *this );
	physics.SetGravity( JPH::Vec3( 0.0f, 0.0f, -27.0764f ) );
	JPH::PhysicsSettings settings = physics.GetPhysicsSettings();
	settings.mSJEnabled = true;
	settings.mNumVelocitySteps = 10;
	settings.mNumPositionSteps = 3;
	settings.mBaumgarte = 0.45f;
	settings.mPenetrationSlop = 0.002f;
	settings.mSpeculativeContactDistance = 0.008f;
	settings.mMinVelocityForRestitution = 1.651f;
	physics.SetPhysicsSettings( settings );
	initialized = true;
	return true;
}

bool idSJWorld::Step( idSJRuntime& runtime, float hz )
{
	if ( !initialized || !runtime.Jobs() || !SJ_ValidRate( hz ) ) return false;
	idSJFloatScope fp;
	updateError = physics.Update( 1.0f / hz, hz <= 60 ? 2 : 1, runtime.Temp(), runtime.Jobs() );
	return updateError == JPH::EPhysicsUpdateError::None && runtime.Temp()->IsEmpty();
}

void SJ_ApplyBodySettings( JPH::BodyCreationSettings& settings )
{
	settings.mLinearDamping = 0.0f;
	settings.mAngularDamping = 0.0f;
	settings.mApplyGyroscopicForce = true;
	settings.mEnhancedInternalEdgeRemoval = true;
	settings.mMaxLinearVelocity = 406.4f;
	settings.mMaxAngularVelocity = 100.0f;
	settings.mFriction = 0.6f;
}

bool SJ_ProbeWorld( idSJRuntime& runtime, sjProbe_t& out )
{
	using namespace JPH;
	idSJWorld world;
	if ( !world.Init( runtime ) ) return false;
	BodyInterface& bodies = world.physics.GetBodyInterface();
	BodyCreationSettings floor( new BoxShape( Vec3( 4, 4, 0.5f ), SJ_RADIUS ),
		RVec3( 0, 0, -0.5f ), Quat::sIdentity(), EMotionType::Static, SJ_STATIC );
	BodyCreationSettings crate( new BoxShape( Vec3::sReplicate( 16.0f * SJ_METERS ), SJ_RADIUS ),
		RVec3( 0, 0, 144.0f * SJ_METERS ), Quat::sIdentity(), EMotionType::Dynamic, SJ_MOVING );
	SJ_ApplyBodySettings( crate );
	crate.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
	crate.mMassPropertiesOverride.mMass = 40.0f * SJ_KG;
	out.stage = "create";
	const BodyID ground = bodies.CreateAndAddBody( floor, EActivation::DontActivate );
	const BodyID box = bodies.CreateAndAddBody( crate, EActivation::Activate );
	if ( ground.IsInvalid() || box.IsInvalid() ) return false;
	out.stage = "step";
	bool landed = false;
	for ( int i = 0; i < 180; ++i )
	{
		if ( !world.Step( runtime, 60 ) )
		{
			out.updateError = static_cast<unsigned>( world.updateError );
			return false;
		}
		for ( const auto& hit : world.physics.GetSJEvents() )
			if ( hit.mApproach > world.physics.GetPhysicsSettings().mMinVelocityForRestitution && hit.mImpulse > 0 ) landed = true;
		if ( landed && bodies.GetLinearVelocity( box ).GetZ() > SJ_METERS )
			return false;
	}
	if ( !landed || world.physics.GetSJArchiveSize() != 1 ) return false;
	out.heightUnits = bodies.GetPosition( box ).GetZ() / SJ_METERS;
	out.sleeping = !bodies.IsActive( box );
	return true;
}
