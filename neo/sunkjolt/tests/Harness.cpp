#include "Replay.h"
#include "../SJ_Probe.h"
#include <Jolt/ConfigurationString.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/RegisterTypes.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

bool SJ_CoreTests( idSJRuntime& runtime );
bool SJ_FastBall( idSJRuntime& runtime );
bool SJ_GameFixtures( idSJRuntime& runtime );
bool SJ_StackBaseline( idSJRuntime& runtime );
bool SJ_SlopeBaseline( idSJRuntime& runtime );

namespace
{
using namespace JPH;
int checks = 0, failures = 0;
#define CHECK( x ) do { ++checks; if ( !( x ) ) { ++failures; fprintf( stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #x ); } } while ( false )

void ExerciseJobs( idSJRuntime& runtime, int total )
{
	idSJFloatScope fp;
	auto& jobs = *runtime.Jobs();
	CHECK( jobs.GetMaxConcurrency() == total );
	JobSystem::Barrier* barrier = jobs.CreateBarrier();
	CHECK( barrier != nullptr );
	if ( !barrier ) return;
	std::atomic<int> ready{ 0 }, failed{ 0 };
	std::atomic<bool> release{ total == 1 };
	const auto caller = std::this_thread::get_id();
	const int count = total == 1 ? 1 : total - 1;
	for ( int i = 0; i < count; ++i )
	{
		auto job = jobs.CreateJob( "SJ worker check", Color::sGreen, [&]
		{
			if ( !idSJFloatScope::Valid() || ( std::this_thread::get_id() == caller ) != ( total == 1 ) ) ++failed;
			++ready;
			while ( !release.load() ) std::this_thread::yield();
		} );
		barrier->AddJob( job );
	}
	if ( total != 1 )
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds( 5 );
		while ( ready != count && std::chrono::steady_clock::now() < deadline ) std::this_thread::yield();
		CHECK( ready == count );
		release = true;
	}
	jobs.WaitForJobs( barrier );
	jobs.DestroyBarrier( barrier );
	CHECK( ready == count && failed == 0 );
}

float Flight( idSJRuntime& runtime, int hz )
{
	idSJFloatScope fp;
	idSJWorld world;
	if ( !world.Init( runtime ) ) return 0;
	auto& system = world.physics;
	const auto& cfg = system.GetPhysicsSettings();
	CHECK( cfg.mNumVelocitySteps == 10 && cfg.mNumPositionSteps == 3 );
	CHECK( cfg.mPenetrationSlop == 0.002f && cfg.mSpeculativeContactDistance == 0.008f );
	CHECK( cfg.mBaumgarte == 0.45f && cfg.mMinVelocityForRestitution == 1.651f );
	CHECK( system.GetGravity() == Vec3( 0, 0, -27.0764f ) );
	CHECK( !world.Step( runtime, 0 ) && !world.Step( runtime, -1 ) );
	BodyCreationSettings d( new BoxShape( Vec3::sReplicate( 0.25f ), SJ_RADIUS ), RVec3::sZero(),
		Quat::sIdentity(), EMotionType::Dynamic, SJ_MOVING );
	SJ_ApplyBodySettings( d );
	CHECK( d.mApplyGyroscopicForce && d.mEnhancedInternalEdgeRemoval );
	CHECK( d.mLinearDamping == 0 && d.mAngularDamping == 0 );
	CHECK( d.mMaxLinearVelocity == 406.4f && d.mMaxAngularVelocity == 100 );
	BodyInterface& bodies = system.GetBodyInterface();
	const BodyID id = bodies.CreateAndAddBody( d, EActivation::Activate );
	CHECK( !id.IsInvalid() );
	if ( id.IsInvalid() ) return 0;
	for ( int i = 0; i < hz; ++i )
	{
		if ( !world.Step( runtime, hz ) ) { CHECK( false ); return 0; }
	}
	CHECK( std::abs( bodies.GetLinearVelocity( id ).GetZ() + 27.0764f ) < 0.00005f );
	const float z = bodies.GetPosition( id ).GetZ();
	// Sum the 120 semi-implicit Euler increments, including the first kick.
	CHECK( std::abs( z + 27.0764f * 121.0f / 240.0f ) < 0.00005f );
	return z;
}

void SelfTest()
{
	CHECK( VerifyJoltVersionID() );
	CHECK( std::abs( SJ_METERS * 1066 - 27.0764f ) < 0.000002f );
	CHECK( std::abs( 40 * SJ_KG - 18.1436948f ) < 0.000002f );
#ifdef JPH_USE_SSE
	const unsigned incoming = _mm_getcsr();
	_mm_setcsr( 0x3f81U );
	{
		idSJFloatScope outer;
		CHECK( _mm_getcsr() == 0x9fc0U );
		_mm_setcsr( 0x9fc1U );
		{ idSJFloatScope inner; CHECK( _mm_getcsr() == 0x9fc0U ); }
		CHECK( _mm_getcsr() == 0x9fc1U );
	}
	CHECK( _mm_getcsr() == 0x3f81U );
	_mm_setcsr( incoming );
#endif
	idSJRuntime runtime, other;
	CHECK( !runtime.Init( 0 ) && !runtime.Init( 33 ) );
	for ( int n : { 1, 4 } )
	{
		const bool started = runtime.Init( n );
		CHECK( started );
		if ( !started ) return;
		CHECK( !runtime.Init( n ) && !other.Init( 1 ) );
		{
			idSJWorld invalid;
			CHECK( !invalid.Init( other ) && !invalid.Step( runtime, 60 ) );
		}
		ExerciseJobs( runtime, n );
		CHECK( SJ_GameFixtures( runtime ) );
		if ( n == 4 ) CHECK( SJ_FastBall( runtime ) );
		const float z60 = Flight( runtime, 60 );
		const float z120 = Flight( runtime, 120 );
		CHECK( z60 == z120 );
		CHECK( runtime.Shutdown() && runtime.WorkersStarted() == n - 1 && runtime.WorkersExited() == n - 1 );
		CHECK( runtime.Shutdown() && !runtime.Jobs() && !runtime.Temp() );
	}
	for ( int i = 0; i < 3; ++i )
	{
		sjProbe_t probe = {};
#ifdef JPH_USE_SSE
		const unsigned previous = _mm_getcsr();
		_mm_setcsr( 0x5f82U );
#endif
		const bool passed = SJ_RunProbe( probe );
#ifdef JPH_USE_SSE
		const unsigned restored = _mm_getcsr();
		_mm_setcsr( previous );
		CHECK( restored == 0x5f82U );
#endif
		CHECK( passed && probe.workers == 3 && probe.sleeping );
		printf( "drop %d height=%.7f u sleeping=%d workers=%d\n", i, probe.heightUnits, probe.sleeping, probe.workers );
	}
}

void Replay( bool performance )
{
	CHECK( SJ_SceneCount() == 14 );
	std::vector<sjRun_t> baseline( SJ_SceneCount() );
	for ( int n : { 1, 4 } )
	{
		idSJRuntime runtime;
		const bool started = runtime.Init( n );
		CHECK( started );
		if ( !started ) return;
		for ( unsigned i = 0; i < SJ_SceneCount(); ++i )
		{
			sjRun_t run;
			const char* name = SJ_SceneName( i );
			const bool ok = SJ_Replay( runtime, i, false, run );
			CHECK( ok && !run.ticks.empty() && run.maxMotion > 0.0f );
			printf( "%dT %-25s ticks=%zu commands=%u awake=%u p50_us=%.3f hash=%016llx\n",
				n, name, run.ticks.size(), run.commands, run.awake, run.medianUs,
				static_cast<unsigned long long>( run.ticks.empty() ? 0 : run.ticks.back() ) );
			fflush( stdout );
			if ( !ok ) continue;
			if ( !strcmp( name, "F2_ten_crates" ) )
			{
				printf( "F2 first sleep %u ticks\n", run.firstSleep );
				CHECK( run.firstSleep > 0 && run.firstSleep < 60 && run.awake == 0 );
			}
			if ( !strcmp( name, "F4_awake_slope" ) )
			{
				printf( "F4 30 degree awake, peak creep after first second %.9g u\n", run.creep );
				CHECK( run.creep == 0 && run.awake == 1 );
			}
			if ( performance && n == 4 && !strcmp( name, "F11_A_500_sleepers" ) ) CHECK( run.medianUs <= 2.0 );
			if ( !strncmp( name, "F5_", 3 ) )
			{
				printf( "%s stop %u distance %.7g u sideways %.7g u post-stop %.7g u\n",
					name, run.stop, run.distance, run.transverse, run.creep );
				if ( !strcmp( name, "F5_coulomb_slide" ) )
				{
					CHECK( run.stop == 45 && run.creep <= 0.1f );
					CHECK( std::abs( run.distance - 148.428125f ) <= 0.5f && run.transverse <= 0.1f );
				}
				else CHECK( run.stop > 0 && run.stop < 45 && run.distance > 0 && run.distance < 148.428125f );
			}
			if ( !strcmp( name, "S2_500_pile" ) ) CHECK( run.kicks == 246 && run.ticks.size() == 3660 );
			if ( !strcmp( name, "F12_continuation" ) )
			{
				sjRun_t restored;
				CHECK( SJ_Replay( runtime, i, true, restored ) );
				CHECK( restored.checkpoints == 2 && restored.snapshotBytes > 0 );
				CHECK( run.ticks == restored.ticks );
				CHECK( !run.continuation.empty() && run.continuation == restored.continuation );
				printf( "F12 checkpoint data %u bytes, compared %zu state words\n", restored.snapshotBytes, run.continuation.size() );
			}
			if ( run.idleUs > 0.0 )
			{
				printf( "S2 first sleep %u ticks, split solves %u, direct fallbacks %u\n", run.firstSleep, run.split, run.fallback );
				CHECK( run.split > 0 && run.firstSleep > 0 && run.firstSleep <= 2460 );
				if ( performance && n == 4 ) CHECK( run.medianUs < 1500.0 && run.idleUs <= 2.0 );
				CHECK( run.activeSteps > 0 && run.idleAwake == 0 );
				printf( "S2 first 600 steps, active=%u idle_awake=%u idle_p50_us=%.3f kick_p50_us=%.3f\n",
					run.activeSteps, run.idleAwake, run.idleUs, run.kickUs );
			}
			if ( i == 1 ) CHECK( baseline[0].ticks != run.ticks );
			if ( n == 1 ) baseline[i] = run;
			else
			{
				const auto& first = baseline[i].ticks;
				if ( first != run.ticks )
				{
					size_t k = 0;
					while ( k < first.size() && k < run.ticks.size() && first[k] == run.ticks[k] ) ++k;
					fprintf( stderr, "%s first divergence at tick %zu\n", name, k + 1 );
				}
				CHECK( first == run.ticks );
				CHECK( baseline[i].continuation == run.continuation );
			}
		}
		CHECK( runtime.Shutdown() );
	}
}
}

int main( int argc, char** argv )
{
	printf( "%s\n", JPH::GetConfigurationString() );
	if ( argc == 1 || ( argc == 2 && !strcmp( argv[1], "--self-test" ) ) ) SelfTest();
	const bool performance = argc == 2 && !strcmp( argv[1], "--performance" );
	if ( argc == 1 || performance || ( argc == 2 && !strcmp( argv[1], "--replay" ) ) ) Replay( performance );
	if ( argc == 1 || ( argc == 2 && !strcmp( argv[1], "--sj1-baseline" ) ) )
	{
		idSJRuntime runtime;
		if ( !runtime.Init( 4 ) ) return 2;
		CHECK( SJ_StackBaseline( runtime ) );
		CHECK( SJ_SlopeBaseline( runtime ) );
		CHECK( SJ_CoreTests( runtime ) );
		CHECK( runtime.Shutdown() );
	}
	if ( !checks )
	{
		fprintf( stderr, "Usage: sjharness [--self-test|--replay|--performance|--sj1-baseline]\n" );
		return 2;
	}
	printf( "sjharness %d checks, %d failures\n", checks, failures );
	return failures ? 1 : 0;
}
