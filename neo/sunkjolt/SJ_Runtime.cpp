#include "SJ_Runtime.h"
#include "SJ_Probe.h"

#include <Jolt/Core/Factory.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Physics/PhysicsUpdateContext.h>
#include <algorithm>
#include <optional>
#include <system_error>
#if defined(__linux__)
#include <fstream>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <vector>
#elif defined(_WIN32)
#if !defined(_WIN32_WINNT) || (_WIN32_WINNT < 0x0601)
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vector>
#endif

struct sjLlcAffinity_t
{
	bool active = false;
#if defined(__linux__)
	cpu_set_t mask;
#elif defined(_WIN32)
	GROUP_AFFINITY groupMask{};
#endif
};

namespace
{
// Protect Jolt's singleton factory from a second owner. No lock in Update.
std::atomic_flag registered = ATOMIC_FLAG_INIT;
thread_local std::optional<idSJFloatScope> workerScope;

#if defined(__linux__)
bool ParseCpuList( const std::string& text, cpu_set_t& out )
{
	CPU_ZERO( &out );
	std::size_t pos = 0;
	const std::size_t n = text.size();
	bool any = false;
	while ( pos < n )
	{
		while ( pos < n && ( text[pos] == ',' || text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n' || text[pos] == '\r' ) )
		{
			++pos;
		}
		if ( pos >= n ) break;
		if ( text[pos] < '0' || text[pos] > '9' ) return false;
		int start = 0;
		while ( pos < n && text[pos] >= '0' && text[pos] <= '9' )
		{
			if ( start < CPU_SETSIZE ) start = start * 10 + ( text[pos] - '0' );
			++pos;
		}
		int end = start;
		if ( pos < n && text[pos] == '-' )
		{
			++pos;
			if ( pos >= n || text[pos] < '0' || text[pos] > '9' ) return false;
			end = 0;
			while ( pos < n && text[pos] >= '0' && text[pos] <= '9' )
			{
				if ( end < CPU_SETSIZE ) end = end * 10 + ( text[pos] - '0' );
				++pos;
			}
		}
		if ( end < start ) return false;
		for ( int cpu = start; cpu <= end && cpu < CPU_SETSIZE; ++cpu )
		{
			CPU_SET( cpu, &out );
			any = true;
		}
	}
	return any;
}

bool ReadSysfsCpuList( const std::string& path, cpu_set_t& out )
{
	std::ifstream f( path );
	if ( !f ) return false;
	std::string line;
	if ( !std::getline( f, line ) ) return false;
	return ParseCpuList( line, out );
}
#elif defined(_WIN32)
int PopCountMask( KAFFINITY mask )
{
	int count = 0;
	while ( mask != 0 )
	{
		mask &= ( mask - 1 );
		++count;
	}
	return count;
}
#endif

std::unique_ptr<sjLlcAffinity_t> DetectLlcAffinity( int concurrency )
{
	if ( concurrency <= 1 ) return nullptr;
#if defined(__linux__)
	cpu_set_t allowed;
	CPU_ZERO( &allowed );
	if ( sched_getaffinity( 0, sizeof( cpu_set_t ), &allowed ) != 0 ) return nullptr;
	const int allowedCount = CPU_COUNT( &allowed );
	if ( allowedCount <= concurrency ) return nullptr;

	int curCpu = sched_getcpu();
	if ( curCpu < 0 || curCpu >= CPU_SETSIZE || !CPU_ISSET( curCpu, &allowed ) )
	{
		curCpu = -1;
		for ( int c = 0; c < CPU_SETSIZE; ++c )
		{
			if ( CPU_ISSET( c, &allowed ) )
			{
				curCpu = c;
				break;
			}
		}
		if ( curCpu < 0 ) return nullptr;
	}

	cpu_set_t rawLlc;
	if ( !ReadSysfsCpuList( "/sys/devices/system/cpu/cpu" + std::to_string( curCpu ) + "/cache/index3/shared_cpu_list", rawLlc ) )
	{
		return nullptr;
	}

	cpu_set_t llcMask;
	CPU_ZERO( &llcMask );
	CPU_AND( &llcMask, &rawLlc, &allowed );
	const int llcCount = CPU_COUNT( &llcMask );
	if ( llcCount < concurrency || llcCount >= allowedCount ) return nullptr;

	cpu_set_t coreMask;
	cpu_set_t seen;
	CPU_ZERO( &coreMask );
	CPU_ZERO( &seen );
	for ( int c = 0; c < CPU_SETSIZE; ++c )
	{
		if ( !CPU_ISSET( c, &llcMask ) || CPU_ISSET( c, &seen ) ) continue;
		CPU_SET( c, &coreMask );
		CPU_SET( c, &seen );
		cpu_set_t siblings;
		if ( ReadSysfsCpuList( "/sys/devices/system/cpu/cpu" + std::to_string( c ) + "/topology/thread_siblings_list", siblings ) )
		{
			CPU_OR( &seen, &seen, &siblings );
		}
	}
	if ( CPU_COUNT( &coreMask ) >= concurrency )
	{
		llcMask = coreMask;
	}

	auto out = std::make_unique<sjLlcAffinity_t>();
	CPU_ZERO( &out->mask );
	out->mask = llcMask;
	out->active = true;
	return out;
#elif defined(_WIN32)
	PROCESSOR_NUMBER procNum{};
	GetCurrentProcessorNumberEx( &procNum );
	GROUP_AFFINITY allowed{};
	if ( !GetThreadGroupAffinity( GetCurrentThread(), &allowed ) ) return nullptr;
	const int allowedCount = PopCountMask( allowed.Mask );
	if ( allowedCount <= concurrency ) return nullptr;
	const KAFFINITY curBit = ( procNum.Number < sizeof( KAFFINITY ) * 8 ) ? ( KAFFINITY( 1 ) << procNum.Number ) : KAFFINITY( 0 );
	if ( curBit == 0 ) return nullptr;

	DWORD bytes = 0;
	GetLogicalProcessorInformationEx( RelationCache, nullptr, &bytes );
	if ( GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes == 0 ) return nullptr;
	std::vector<unsigned char> buf( bytes );
	if ( !GetLogicalProcessorInformationEx( RelationCache, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>( buf.data() ), &bytes ) )
	{
		return nullptr;
	}

	DWORD offset = 0;
	while ( offset + sizeof( DWORD ) * 2 <= bytes )
	{
		const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>( buf.data() + offset );
		if ( info->Size == 0 || offset + info->Size > bytes ) break;
		if ( info->Relationship == RelationCache && info->Cache.Level == 3 )
		{
			const GROUP_AFFINITY& ga = info->Cache.GroupMask;
			if ( ga.Group == procNum.Group && ga.Group == allowed.Group && ( ga.Mask & curBit ) != 0 )
			{
				const KAFFINITY intersected = ga.Mask & allowed.Mask;
				const int llcCount = PopCountMask( intersected );
				if ( llcCount >= concurrency && llcCount < allowedCount )
				{
					auto out = std::make_unique<sjLlcAffinity_t>();
					out->active = true;
					out->groupMask = {};
					out->groupMask.Group = allowed.Group;
					out->groupMask.Mask = intersected;
					return out;
				}
				break;
			}
		}
		offset += info->Size;
	}
	return nullptr;
#else
	return nullptr;
#endif
}

class idSJCallerLlcScope
{
public:
	idSJCallerLlcScope( const sjLlcAffinity_t* affinity, bool engage ) noexcept
	{
		if ( !engage || !affinity || !affinity->active ) return;
#if defined(__linux__)
		CPU_ZERO( &savedMask );
		if ( sched_getaffinity( 0, sizeof( cpu_set_t ), &savedMask ) == 0 &&
			sched_setaffinity( 0, sizeof( cpu_set_t ), &affinity->mask ) == 0 )
		{
			restored = true;
		}
#elif defined(_WIN32)
		if ( SetThreadGroupAffinity( GetCurrentThread(), &affinity->groupMask, &savedMask ) != 0 )
		{
			restored = true;
		}
#endif
	}

	~idSJCallerLlcScope() noexcept
	{
		if ( !restored ) return;
#if defined(__linux__)
		(void)sched_setaffinity( 0, sizeof( cpu_set_t ), &savedMask );
#elif defined(_WIN32)
		(void)SetThreadGroupAffinity( GetCurrentThread(), &savedMask, nullptr );
#endif
	}

	idSJCallerLlcScope( const idSJCallerLlcScope& ) = delete;
	idSJCallerLlcScope& operator=( const idSJCallerLlcScope& ) = delete;

private:
	bool restored = false;
#if defined(__linux__)
	cpu_set_t savedMask;
#elif defined(_WIN32)
	GROUP_AFFINITY savedMask{};
#endif
};
}

idSJRuntime::idSJRuntime() = default;

idSJRuntime::~idSJRuntime()
{
	Shutdown();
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

bool idSJRuntime::Init( int concurrency, unsigned maxBodies )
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
	const std::size_t clampedBodies = std::clamp( maxBodies, 4096U, 32768U );
	const std::size_t tempBytes = std::max<std::size_t>( 32U << 20, clampedBodies * 2048ULL );
	temp = new JPH::TempAllocatorImpl( static_cast<JPH::uint>( tempBytes ) );
	started = 0;
	exited = 0;
	faults = 0;
	llcAffinity = DetectLlcAffinity( concurrency );
	jobs = new JPH::JobSystemThreadPool();
	jobs->SetThreadInitFunction( [this]( int )
	{
#if defined(__linux__)
		if ( llcAffinity && llcAffinity->active )
		{
			(void)pthread_setaffinity_np( pthread_self(), sizeof( cpu_set_t ), &llcAffinity->mask );
		}
#elif defined(_WIN32)
		if ( llcAffinity && llcAffinity->active )
		{
			(void)SetThreadGroupAffinity( GetCurrentThread(), &llcAffinity->groupMask, nullptr );
		}
#endif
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
	if ( !jobs )
	{
		llcAffinity.reset();
		return true;
	}
	idSJFloatScope fp;
	const int expected = jobs->GetMaxConcurrency() - 1;
	// Joining can execute remaining jobs on this thread.
	delete jobs;
	jobs = nullptr;
	llcAffinity.reset();
	const bool ok = started == expected && exited == expected && faults == 0 && temp->IsEmpty();
	delete temp;
	temp = nullptr;
	JPH::UnregisterTypes();
	delete JPH::Factory::sInstance;
	JPH::Factory::sInstance = nullptr;
	registered.clear();
	return ok;
}

bool idSJWorld::Init( const idSJRuntime& runtime, unsigned maxBodies, bool usePrescribedLayer )
{
	if ( initialized || !runtime.Jobs() ) return false;
	idSJFloatScope fp;
	numLayers = usePrescribedLayer ? 3u : 2u;
	maxBodies = std::clamp( maxBodies, 4096U, 32768U );
	const unsigned maxPairs = maxBodies * 4U;
	const unsigned maxConstraints = maxBodies * 2U;
	// Match Jolt's two locks per thread to our configured pool. Hosts may
	// have many more hardware threads and Update takes every stripe at idle.
	const auto locks = JPH::GetNextPowerOf2( 2U * runtime.Jobs()->GetMaxConcurrency() );
	physics.Init( maxBodies, locks, maxPairs, maxConstraints, *this, *this, *this );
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
	updateError = JPH::EPhysicsUpdateError::None;
	if ( !initialized || !runtime.Jobs() || !SJ_ValidRate( hz ) ) return false;
	idSJFloatScope fp;
	idSJCallerLlcScope callerLlc( runtime.LlcAffinity(), physics.GetNumActiveBodies( JPH::EBodyType::RigidBody ) > 0 );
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
