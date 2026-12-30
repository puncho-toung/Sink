#include "../SJ_Colliders.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace
{
using namespace JPH;

#define REQUIRE( x ) do { if ( !( x ) ) { std::fprintf( stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #x ); return false; } } while ( false )

sjTraceInput_t MakeBox( float hx, float hy, float hz )
{
	return { 1, 8, 12, 6, true,
		{ { -hx, -hy, 0 }, { hx, -hy, 0 }, { hx, hy, 0 }, { -hx, hy, 0 },
		  { -hx, -hy, 2 * hz }, { hx, -hy, 2 * hz }, { hx, hy, 2 * hz }, { -hx, hy, 2 * hz } },
		{ {}, { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
		  { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } },
		{ { { 0, 0, -1 }, 4, { -4, -3, -2, -1 } }, { { 0, 0, 1 }, 4, { 5, 6, 7, 8 } },
		  { { 0, -1, 0 }, 4, { 1, 10, -5, -9 } }, { { 1, 0, 0 }, 4, { 2, 11, -6, -10 } },
		  { { 0, 1, 0 }, 4, { 3, 12, -7, -11 } }, { { -1, 0, 0 }, 4, { 4, 9, -8, -12 } } } };
}

sjRigidInput_t MakeRigid( float mass, float hx, float hy, float hz )
{
	sjRigidInput_t r{};
	r.mass = mass;
	r.center[2] = hz;
	const float sx = 2.0f * hx, sy = 2.0f * hy, sz = 2.0f * hz;
	r.inertia[0][0] = mass * ( sy * sy + sz * sz ) / 12.0f;
	r.inertia[1][1] = mass * ( sx * sx + sz * sz ) / 12.0f;
	r.inertia[2][2] = mass * ( sx * sx + sy * sy ) / 12.0f;
	r.gravity[2] = -1066.0f;
	r.mask = 3;
	return r;
}

sjColliderEdit_t MakeEdit( sjShapeRef_t shape, unsigned slot, unsigned spawn, int clipId,
	sjMotion_t motion, const sjRigidInput_t* r, float x, float y, float z )
{
	sjColliderEdit_t e{};
	e.shape = shape;
	e.slot = slot;
	e.serial = 3ULL * SJ_CLIP_SLOTS + slot;
	e.spawn = spawn;
	e.contents = 1;
	e.material = 19;
	e.clipId = clipId;
	e.axis[0][0] = e.axis[1][1] = e.axis[2][2] = 1.0f;
	e.origin[0] = x;
	e.origin[1] = y;
	e.origin[2] = z;
	e.motion = motion;
	e.rigid = r;
	return e;
}

const sjRigidPose_t* FindPose( const sjRigidFrame_t& f, std::uint64_t serial )
{
	for ( unsigned i = 0; i < f.numPoses; ++i )
		if ( f.poses[i].serial == serial ) return &f.poses[i];
	return nullptr;
}

const sjRigidPose_t* FindPoseBySpawn( const sjRigidFrame_t& f, unsigned spawn )
{
	for ( unsigned i = 0; i < f.numPoses; ++i )
		if ( f.poses[i].spawn == spawn ) return &f.poses[i];
	return nullptr;
}

bool LoadTestMap( int threads, bool wallPosX, bool wallNegX, sjShapeRef_t& boxShape )
{
	std::vector<sjMapVertex_t> v = {
		{ -512, -512, 0 }, { 512, -512, 0 }, { 512, 512, 0 }, { -512, 512, 0 }
	};
	std::vector<unsigned> indices = { 0, 1, 2, 3 };
	std::vector<sjMapPolygon_t> polygons = {
		{ 0, 4, 1, 1, 11, { 0, 0, 1 } }
	};
	if ( wallPosX )
	{
		const unsigned base = unsigned( v.size() );
		v.push_back( { 64, -256, 0 } );
		v.push_back( { 64, -256, 256 } );
		v.push_back( { 64, 256, 256 } );
		v.push_back( { 64, 256, 0 } );
		const unsigned first = unsigned( indices.size() );
		indices.push_back( base + 0 );
		indices.push_back( base + 1 );
		indices.push_back( base + 2 );
		indices.push_back( base + 3 );
		polygons.push_back( { first, 4, 2, 1, 12, { -1, 0, 0 } } );
	}
	if ( wallNegX )
	{
		const unsigned base = unsigned( v.size() );
		v.push_back( { -64, -256, 0 } );
		v.push_back( { -64, 256, 0 } );
		v.push_back( { -64, 256, 256 } );
		v.push_back( { -64, -256, 256 } );
		const unsigned first = unsigned( indices.size() );
		indices.push_back( base + 0 );
		indices.push_back( base + 1 );
		indices.push_back( base + 2 );
		indices.push_back( base + 3 );
		polygons.push_back( { first, 4, 3, 1, 13, { 1, 0, 0 } } );
	}
	const char* error = nullptr;
	unsigned failed = ~0u;
	const sjMapInput_t in{ v.data(), indices.data(), polygons.data(),
		unsigned( v.size() ), unsigned( indices.size() ), unsigned( polygons.size() ) };
	REQUIRE( SJ_LoadMap( in, threads, error, failed ) && !error );
	sjMapStats_t stats{};
	REQUIRE( SJ_MapStats( stats ) );
	REQUIRE( SJ_TraceCollider( stats.generation, MakeBox( 12, 12, 12 ), boxShape, error ) && !error );
	REQUIRE( SJ_CanSimulate( boxShape ) );
	return true;
}

// 1. PushMotor: stacked & row 2x44 lb crates pushed in +X; heavy 5000 lb and
// wall-blocked crates stall without exploding; 0 leftover constraints.
bool TestPushMotor( int threads )
{
	const float maxPushForce = 0.8f * 1066.0f * 100.0f;
	const char* error = nullptr;
	sjRigidFrame_t f{};

	// Part A: 2x44 lb stacked crates pushed smoothly in +X.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto rBot = MakeRigid( 44.0f, 12, 12, 12 );
		auto rTop = MakeRigid( 44.0f, 12, 12, 12 );
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 101, -1, SJ_RIGID, &rBot, 0.0f, 0.0f, 0.0f ),
			MakeEdit( box, 2, 102, -1, SJ_RIGID, &rTop, 0.0f, 0.0f, 24.05f )
		};
		REQUIRE( SJ_UpdateColliders( box.map, e, 2, 60, error ) );
		for ( int i = 0; i < 180; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			bool a0 = false, a1 = false;
			if ( SJ_QueryRigidAsleep( e[0].serial, a0 ) && SJ_QueryRigidAsleep( e[1].serial, a1 ) && a0 && a1 ) break;
		}
		sjRigidPose_t lastBot{}, lastTop{};
		for ( int i = 0; i < 60; ++i )
		{
			sjActorPush_t push{};
			push.actorSerial = 1000;
			push.rigidSerial = e[0].serial;
			push.dir[0] = 1.0f;
			push.desiredSpeed = 120.0f;
			push.maxForce = maxPushForce;
			REQUIRE( SJ_QueueActorPush( box.map, push ) );
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			const auto* p0 = FindPose( f, e[0].serial );
			const auto* p1 = FindPose( f, e[1].serial );
			REQUIRE( p0 && p1 );
			lastBot = *p0;
			lastTop = *p1;
			REQUIRE( lastBot.linear[0] < 135.0f && lastBot.linear[0] > -5.0f );
		}
		REQUIRE( lastBot.origin[0] > 20.0f );
		REQUIRE( lastTop.origin[0] > 15.0f );
		REQUIRE( std::abs( lastBot.origin[2] ) < 1.0f );
		REQUIRE( lastTop.origin[2] > 20.0f );
		REQUIRE( SJ_FreeMap() );
	}

	// Part B: 2x44 lb row crates pushed smoothly in +X.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto rA = MakeRigid( 44.0f, 12, 12, 12 );
		auto rB = MakeRigid( 44.0f, 12, 12, 12 );
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 101, -1, SJ_RIGID, &rA, 0.0f, 0.0f, 0.0f ),
			MakeEdit( box, 2, 102, -1, SJ_RIGID, &rB, 24.5f, 0.0f, 0.0f )
		};
		REQUIRE( SJ_UpdateColliders( box.map, e, 2, 60, error ) );
		for ( int i = 0; i < 120; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			bool a0 = false, a1 = false;
			if ( SJ_QueryRigidAsleep( e[0].serial, a0 ) && SJ_QueryRigidAsleep( e[1].serial, a1 ) && a0 && a1 ) break;
		}
		sjRigidPose_t lastA{}, lastB{};
		for ( int i = 0; i < 60; ++i )
		{
			sjActorPush_t push{};
			push.actorSerial = 1000;
			push.rigidSerial = e[0].serial;
			push.dir[0] = 1.0f;
			push.desiredSpeed = 120.0f;
			push.maxForce = maxPushForce;
			REQUIRE( SJ_QueueActorPush( box.map, push ) );
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			const auto* p0 = FindPose( f, e[0].serial );
			const auto* p1 = FindPose( f, e[1].serial );
			REQUIRE( p0 && p1 );
			lastA = *p0;
			lastB = *p1;
		}
		REQUIRE( lastA.origin[0] > 20.0f && lastB.origin[0] > 40.0f );
		REQUIRE( SJ_FreeMap() );
	}

	// Part C: Heavy 5000 lb crate stalls on floor friction; wall-blocked crate stalls without exploding.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, true, false, box ) );
		auto rHeavy = MakeRigid( 5000.0f, 12, 12, 12 );
		auto rBlocked = MakeRigid( 44.0f, 12, 12, 12 );
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 201, -1, SJ_RIGID, &rHeavy, -60.0f, -64.0f, 0.0f ),
			MakeEdit( box, 2, 202, -1, SJ_RIGID, &rBlocked, 51.5f, 64.0f, 0.0f )
		};
		REQUIRE( SJ_UpdateColliders( box.map, e, 2, 60, error ) );
		for ( int i = 0; i < 180; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			bool a0 = false, a1 = false;
			if ( SJ_QueryRigidAsleep( e[0].serial, a0 ) && SJ_QueryRigidAsleep( e[1].serial, a1 ) && a0 && a1 ) break;
		}
		sjRigidPose_t lastHeavy{}, lastBlocked{};
		for ( int i = 0; i < 30; ++i )
		{
			sjActorPush_t pHeavy{};
			pHeavy.actorSerial = 1001;
			pHeavy.rigidSerial = e[0].serial;
			pHeavy.dir[0] = 1.0f;
			pHeavy.desiredSpeed = 120.0f;
			pHeavy.maxForce = maxPushForce;
			REQUIRE( SJ_QueueActorPush( box.map, pHeavy ) );

			sjActorPush_t pBlocked{};
			pBlocked.actorSerial = 1002;
			pBlocked.rigidSerial = e[1].serial;
			pBlocked.dir[0] = 1.0f;
			pBlocked.desiredSpeed = 200.0f;
			pBlocked.maxForce = maxPushForce;
			REQUIRE( SJ_QueueActorPush( box.map, pBlocked ) );

			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			const auto* h = FindPose( f, e[0].serial );
			const auto* b = FindPose( f, e[1].serial );
			REQUIRE( h && b );
			lastHeavy = *h;
			lastBlocked = *b;
		}
		REQUIRE( std::abs( lastHeavy.origin[0] - ( -60.0f ) ) < 0.25f );
		REQUIRE( std::abs( lastHeavy.linear[0] ) < 2.0f );
		REQUIRE( lastBlocked.origin[0] <= 52.5f && lastBlocked.origin[0] >= 50.0f );
		REQUIRE( std::abs( lastBlocked.linear[0] ) < 5.0f );
		REQUIRE( SJ_FreeMap() );
	}

	// Part D: Direct check that 0 constraints remain after step & barge impulse imparts +X velocity.
	{
		idSJRuntime runtime;
		REQUIRE( runtime.Init( threads ) );
		{
			idSJFloatScope fp;
			idSJWorld world;
			idSJWorldMesh mesh;
			idSJColliders registry;
			sjMeshStats_t mstats{};
			const sjMapVertex_t v[] = { { -256, -256, 0 }, { 256, -256, 0 }, { 256, 256, 0 }, { -256, 256, 0 } };
			const unsigned idx[] = { 0, 1, 2, 3 };
			const sjMapPolygon_t poly{ 0, 4, 1, 1, 11, { 0, 0, 1 } };
			REQUIRE( mesh.Build( { v, idx, &poly, 4, 4, 1 }, mstats, runtime.Jobs() ) );
			REQUIRE( world.Init( runtime ) );
			BodyCreationSettings ground( mesh.Shape(), RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, SJ_STATIC );
			SJ_ApplyBodySettings( ground );
			REQUIRE( !world.physics.GetBodyInterface().CreateAndAddBody( ground, EActivation::DontActivate ).IsInvalid() );
			registry.Attach( world, mesh );

			unsigned shapeIdx = 0;
			REQUIRE( registry.Trace( MakeBox( 12, 12, 12 ), shapeIdx, error ) );
			auto r = MakeRigid( 44.0f, 12, 12, 12 );
			auto e = MakeEdit( { 1, shapeIdx }, 4, 301, -1, SJ_RIGID, &r, 0.0f, 0.0f, 0.0f );
			REQUIRE( registry.Apply( world, runtime, 1, &e, 1, 60, error, &f ) );

			sjActorPush_t push{};
			push.actorSerial = 1003;
			push.rigidSerial = e.serial;
			push.dir[0] = 1.0f;
			push.desiredSpeed = 100.0f;
			push.maxForce = maxPushForce;
			push.bargeImpulse[0] = 44.0f * 40.0f;
			push.bargePoint[2] = 12.0f;
			REQUIRE( registry.QueueActorPush( push ) );
			REQUIRE( registry.Apply( world, runtime, 1, nullptr, 0, 60, error, &f ) );
			REQUIRE( world.physics.GetConstraints().empty() );
			const auto* p = FindPose( f, e.serial );
			REQUIRE( p && p->linear[0] > 30.0f );
		}
		REQUIRE( runtime.Shutdown() );
	}

	// Part E: Ungranted slowmo tick (SJ_UpdateColliders, frame == nullptr) must preserve queued
	// actor actions until the next SJ_StepColliders, while SJ_ClearActorActions explicitly clears them.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto r = MakeRigid( 44.0f, 12, 12, 12 );
		auto e = MakeEdit( box, 6, 302, -1, SJ_RIGID, &r, 0.0f, 0.0f, 0.0f );
		REQUIRE( SJ_UpdateColliders( box.map, &e, 1, 60, error ) );
		for ( int i = 0; i < 180; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			bool asleep = false;
			if ( SJ_QueryRigidAsleep( e.serial, asleep ) && asleep ) break;
		}

		// Queue push, call SJ_UpdateColliders (ungranted tick), then step -> push must still fire!
		sjActorPush_t push{};
		push.actorSerial = 1004;
		push.rigidSerial = e.serial;
		push.bargeImpulse[0] = 44.0f * 60.0f;
		push.bargePoint[2] = 12.0f;
		REQUIRE( SJ_QueueActorPush( box.map, push ) );
		REQUIRE( SJ_UpdateColliders( box.map, nullptr, 0, 60, error ) );
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		const auto* p = FindPose( f, e.serial );
		REQUIRE( p && p->linear[0] > 30.0f );

		// Re-settle, then queue push + weight and explicitly clear via SJ_ClearActorActions.
		r.setSleep = true;
		r.sleeping = true;
		REQUIRE( SJ_StepColliders( box.map, &e, 1, 60, f, error ) );
		REQUIRE( SJ_QueueActorPush( box.map, push ) );
		sjActorWeight_t w{};
		w.rigidSerial = e.serial;
		w.point[2] = 24.0f;
		w.force[0] = 500.0f * 1066.0f;
		w.wakeSupport = true;
		REQUIRE( SJ_QueueActorWeight( box.map, w ) );
		SJ_ClearActorActions( box.map );
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		bool asleep = false;
		REQUIRE( SJ_QueryRigidAsleep( e.serial, asleep ) && asleep && f.numPoses == 0 );
		REQUIRE( SJ_FreeMap() );
	}
	return true;
}

// 2. StandingWeightSleepGuard: sleeping crate stays asleep when wakeSupport=false,
// wakes and responds when wakeSupport=true.
bool TestStandingWeightSleepGuard( int threads )
{
	sjShapeRef_t box{};
	REQUIRE( LoadTestMap( threads, false, false, box ) );
	const char* error = nullptr;
	sjRigidFrame_t f{};
	auto r = MakeRigid( 44.0f, 12, 12, 12 );
	auto e = MakeEdit( box, 5, 401, -1, SJ_RIGID, &r, 0.0f, 0.0f, 0.0f );
	REQUIRE( SJ_UpdateColliders( box.map, &e, 1, 60, error ) );
	bool asleep = false;
	for ( int i = 0; i < 180; ++i )
	{
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		if ( SJ_QueryRigidAsleep( e.serial, asleep ) && asleep ) break;
	}
	REQUIRE( asleep );

	sjColliderStats_t statsBefore{};
	REQUIRE( SJ_ColliderStats( statsBefore ) && statsBefore.awake == 0 );
	for ( int i = 0; i < 10; ++i )
	{
		sjActorWeight_t w{};
		w.rigidSerial = e.serial;
		w.point[0] = 10.0f;
		w.point[2] = 24.0f;
		w.force[2] = -180.0f * 1066.0f;
		w.wakeSupport = false;
		REQUIRE( SJ_QueueActorWeight( box.map, w ) );
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		REQUIRE( f.numSleepEvents == 0 );
		REQUIRE( SJ_QueryRigidAsleep( e.serial, asleep ) && asleep );
	}
	sjColliderStats_t statsAfter{};
	REQUIRE( SJ_ColliderStats( statsAfter ) && statsAfter.awake == 0 && statsAfter.steps == statsBefore.steps );

	// Now queue standing weight with wakeSupport = true (off-center load + slight shear).
	sjActorWeight_t wakeW{};
	wakeW.rigidSerial = e.serial;
	wakeW.point[0] = 10.0f;
	wakeW.point[2] = 24.0f;
	wakeW.force[0] = 200.0f * 1066.0f;
	wakeW.force[2] = -180.0f * 1066.0f;
	wakeW.wakeSupport = true;
	REQUIRE( SJ_QueueActorWeight( box.map, wakeW ) );
	REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
	REQUIRE( f.numSleepEvents == 1 && f.sleepEvents[0].serial == e.serial && !f.sleepEvents[0].asleep );
	REQUIRE( SJ_QueryRigidAsleep( e.serial, asleep ) && !asleep );
	const auto* p = FindPose( f, e.serial );
	REQUIRE( p && p->linear[0] > 1.0f );

	REQUIRE( SJ_FreeMap() );
	return true;
}

// 3. CarryServo: lifts 40 lb crate against real gravity, checks SJ_CanLiftRigid,
// release clears mSJVolatile and lets crate fall and sleep, plus moverFrameSleepOk.
bool TestCarryServo( int threads )
{
	sjShapeRef_t box{};
	REQUIRE( LoadTestMap( threads, false, false, box ) );
	const char* error = nullptr;
	sjRigidFrame_t f{};
	auto r40 = MakeRigid( 40.0f, 12, 12, 12 );
	auto r80 = MakeRigid( 80.0f, 12, 12, 12 );
	auto r150 = MakeRigid( 150.0f, 12, 12, 12 );
	sjColliderEdit_t e[] = {
		MakeEdit( box, 1, 501, -1, SJ_RIGID, &r40, 0.0f, 0.0f, 0.0f ),
		MakeEdit( box, 2, 502, -1, SJ_RIGID, &r80, 64.0f, 0.0f, 0.0f ),
		MakeEdit( box, 3, 503, -1, SJ_RIGID, &r150, 128.0f, 0.0f, 0.0f )
	};
	REQUIRE( SJ_UpdateColliders( box.map, e, 3, 60, error ) );
	REQUIRE( SJ_CanLiftRigid( e[0].serial, 100.0f, 1.0f ) );
	REQUIRE( SJ_CanLiftRigid( e[1].serial, 100.0f, 1.0f ) );
	REQUIRE( !SJ_CanLiftRigid( e[2].serial, 100.0f, 1.0f ) );
	REQUIRE( SJ_CanLiftRigid( e[2].serial, 100.0f, 1.6f ) );

	// Settle all three first.
	for ( int i = 0; i < 180; ++i )
	{
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		bool a0 = false, a1 = false, a2 = false;
		if ( SJ_QueryRigidAsleep( e[0].serial, a0 ) && SJ_QueryRigidAsleep( e[1].serial, a1 ) &&
			 SJ_QueryRigidAsleep( e[2].serial, a2 ) && a0 && a1 && a2 ) break;
	}

	// Verify M6: maxForce = 0.0f, strengthMod = 0.0f (and maxForce < 0.0f with strengthMod = 0.0f)
	// legitimately produce ZERO lift force instead of falling back to full strength.
	{
		sjCarryDrive_t zeroDrive{};
		zeroDrive.rigidSerial = e[0].serial;
		zeroDrive.targetPos[0] = 24.0f;
		zeroDrive.targetPos[2] = 72.0f;
		zeroDrive.carrierMass = 100.0f;
		zeroDrive.strengthMod = 0.0f;
		zeroDrive.maxForce = 0.0f;
		zeroDrive.maxSpin = 12.0f;
		zeroDrive.damping = 0.5f;
		zeroDrive.active = true;
		REQUIRE( SJ_SetCarryDrive( box.map, zeroDrive ) );
		for ( int i = 0; i < 30; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			const auto* p = FindPose( f, e[0].serial );
			REQUIRE( p && std::abs( p->origin[2] ) < 0.25f && std::abs( p->origin[0] ) < 0.25f );
		}

		// Also verify auto-derived maxForce (< 0) respects strengthMod == 0.0f (does NOT replace with 1.0f).
		zeroDrive.maxForce = -1.0f;
		REQUIRE( SJ_SetCarryDrive( box.map, zeroDrive ) );
		for ( int i = 0; i < 30; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			const auto* p = FindPose( f, e[0].serial );
			REQUIRE( p && std::abs( p->origin[2] ) < 0.25f && std::abs( p->origin[0] ) < 0.25f );
		}
		SJ_ClearCarryDrive( box.map, e[0].serial );
	}

	// Engage HL2 carry servo on 40 lb crate targeting (24, 0, 72) rotated 45 deg around Z.
	sjCarryDrive_t drive{};
	drive.rigidSerial = e[0].serial;
	drive.targetPos[0] = 24.0f;
	drive.targetPos[1] = 0.0f;
	drive.targetPos[2] = 72.0f;
	const float c45 = std::cos( 0.78539816339f );
	const float s45 = std::sin( 0.78539816339f );
	drive.targetAxis[0][0] = c45;  drive.targetAxis[0][1] = s45;
	drive.targetAxis[1][0] = -s45; drive.targetAxis[1][1] = c45;
	drive.targetAxis[2][2] = 1.0f;
	drive.carrierMass = 100.0f;
	drive.strengthMod = 1.0f;
	drive.maxForce = -1.0f;
	drive.maxSpin = 12.0f;
	drive.damping = 0.5f;
	drive.active = true;
	REQUIRE( SJ_SetCarryDrive( box.map, drive ) );

	sjRigidPose_t lifted{};
	for ( int i = 0; i < 90; ++i )
	{
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		const auto* p = FindPose( f, e[0].serial );
		REQUIRE( p && !p->sleeping );
		lifted = *p;
	}
	REQUIRE( std::abs( lifted.origin[0] - 24.0f ) < 1.5f );
	REQUIRE( std::abs( lifted.origin[2] - 72.0f ) < 1.5f );
	REQUIRE( std::abs( lifted.axis[0][0] - c45 ) < 0.08f && std::abs( lifted.axis[0][1] - s45 ) < 0.08f );

	// Release carry drive: crate must fall under real gravity and sleep normally.
	SJ_ClearCarryDrive( box.map, e[0].serial );
	bool landedAsleep = false;
	sjRigidPose_t finalPose{};
	for ( int i = 0; i < 240; ++i )
	{
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		if ( const auto* p = FindPose( f, e[0].serial ) ) finalPose = *p;
		bool asleep = false;
		if ( SJ_QueryRigidAsleep( e[0].serial, asleep ) && asleep )
		{
			landedAsleep = true;
			break;
		}
	}
	REQUIRE( landedAsleep && std::abs( finalPose.origin[2] ) < 0.25f );
	REQUIRE( SJ_FreeMap() );

	// Direct verification of mSJVolatile clearing & moverFrameSleepOk behavior.
	{
		idSJRuntime runtime;
		REQUIRE( runtime.Init( threads ) );
		{
			idSJFloatScope fp;
			idSJWorld world;
			idSJWorldMesh mesh;
			idSJColliders registry;
			sjMeshStats_t mstats{};
			const sjMapVertex_t v[] = { { -256, -256, 0 }, { 256, -256, 0 }, { 256, 256, 0 }, { -256, 256, 0 } };
			const unsigned idx[] = { 0, 1, 2, 3 };
			const sjMapPolygon_t poly{ 0, 4, 1, 1, 11, { 0, 0, 1 } };
			REQUIRE( mesh.Build( { v, idx, &poly, 4, 4, 1 }, mstats, runtime.Jobs() ) );
			REQUIRE( world.Init( runtime ) );
			BodyCreationSettings ground( mesh.Shape(), RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, SJ_STATIC );
			SJ_ApplyBodySettings( ground );
			REQUIRE( !world.physics.GetBodyInterface().CreateAndAddBody( ground, EActivation::DontActivate ).IsInvalid() );
			registry.Attach( world, mesh );

			unsigned boxIdx = 0, moverIdx = 0;
			REQUIRE( registry.Trace( MakeBox( 12, 12, 12 ), boxIdx, error ) );
			REQUIRE( registry.Trace( MakeBox( 32, 32, 4 ), moverIdx, error ) );

			auto rCrate = MakeRigid( 40.0f, 12, 12, 12 );
			rCrate.moverFrameSleepOk = true;
			sjColliderEdit_t edits[] = {
				MakeEdit( { 1, moverIdx }, 1, 601, -1, SJ_MOVER, nullptr, 0.0f, 0.0f, 10.0f ),
				MakeEdit( { 1, boxIdx }, 2, 602, -1, SJ_RIGID, &rCrate, 0.0f, 0.0f, 18.05f )
			};
			REQUIRE( registry.Apply( world, runtime, 1, edits, 2, 60, error, &f ) );

			// Carry drive sets contact mSJVolatile and disables sleeping; ClearCarryDrive restores both.
			sjCarryDrive_t d{};
			d.rigidSerial = edits[1].serial;
			d.targetPos[2] = 60.0f;
			d.carrierMass = 100.0f;
			d.strengthMod = 1.0f;
			d.maxForce = -1.0f;
			d.damping = 0.5f;
			d.active = true;
			REQUIRE( registry.SetCarryDrive( world.physics, d ) );
			REQUIRE( registry.Apply( world, runtime, 1, nullptr, 0, 60, error, &f ) );

			BodyIDVector ids;
			world.physics.GetBodies( ids );
			Body* crateBody = nullptr;
			for ( BodyID id : ids )
			{
				Body* b = world.physics.GetBodyLockInterfaceNoLock().TryGetBody( id );
				if ( b && b->IsDynamic() ) crateBody = b;
			}
			REQUIRE( crateBody != nullptr );
			REQUIRE( !crateBody->GetAllowSleeping() );
			REQUIRE( crateBody->GetMotionProperties()->mSJ.mVolatile );

			registry.ClearCarryDrive( world.physics, edits[1].serial );
			REQUIRE( crateBody->GetAllowSleeping() );
			REQUIRE( !crateBody->GetMotionProperties()->mSJ.mVolatile );

			// With moverFrameSleepOk = true, crate falls back onto stationary SJ_MOVER and sleeps!
			bool sleptOnMover = false;
			for ( int i = 0; i < 300; ++i )
			{
				REQUIRE( registry.Apply( world, runtime, 1, nullptr, 0, 60, error, &f ) );
				if ( !crateBody->IsActive() )
				{
					sleptOnMover = true;
					break;
				}
			}
			REQUIRE( sleptOnMover );
		}
		REQUIRE( runtime.Shutdown() );
	}
	return true;
}

// 4. MoverCrush: dynamic crate pinned between static wall and approaching SJ_MOVER
// emits sjCrushEvent_t with squeezeForce > thresholdForce; open-space push emits 0 crushes.
bool TestMoverCrush( int threads )
{
	const char* error = nullptr;
	sjRigidFrame_t f{};

	// Part A: Pinned between static wall at x = -64 and approaching mover from +X.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, true, box ) );
		auto r = MakeRigid( 40.0f, 12, 12, 12 );
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 701, -1, SJ_RIGID, &r, -51.5f, 0.0f, 0.0f ),
			MakeEdit( box, 2, 702, -1, SJ_MOVER, nullptr, -26.0f, 0.0f, 0.0f )
		};
		e[1].continuous = true;
		REQUIRE( SJ_UpdateColliders( box.map, e, 2, 60, error ) );

		bool crushed = false;
		sjCrushEvent_t captured{};
		for ( int i = 0; i < 15; ++i )
		{
			e[1].origin[0] -= 3.0f;
			REQUIRE( SJ_StepColliders( box.map, &e[1], 1, 60, f, error ) );
			if ( f.numCrushes > 0 )
			{
				REQUIRE( f.numCrushes == 1 );
				captured = f.crushes[0];
				crushed = true;
				break;
			}
		}
		REQUIRE( crushed );
		REQUIRE( captured.rigidSerial == e[0].serial );
		REQUIRE( captured.rigidSpawn == e[0].spawn );
		REQUIRE( captured.moverSerial == e[1].serial );
		REQUIRE( captured.moverSpawn == e[1].spawn );
		const float expectedThreshold = 5.0f * 40.0f * 1066.0f;
		REQUIRE( std::abs( captured.thresholdForce - expectedThreshold ) < 1.0f );
		REQUIRE( captured.squeezeForce > captured.thresholdForce );
		REQUIRE( SJ_FreeMap() );
	}

	// Part B: Open-space push by mover with no opposing wall emits 0 crushes.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto r = MakeRigid( 40.0f, 12, 12, 12 );
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 711, -1, SJ_RIGID, &r, 0.0f, 0.0f, 0.0f ),
			MakeEdit( box, 2, 712, -1, SJ_MOVER, nullptr, 26.0f, 0.0f, 0.0f )
		};
		e[1].continuous = true;
		REQUIRE( SJ_UpdateColliders( box.map, e, 2, 60, error ) );
		for ( int i = 0; i < 15; ++i )
		{
			e[1].origin[0] -= 3.0f;
			REQUIRE( SJ_StepColliders( box.map, &e[1], 1, 60, f, error ) );
			REQUIRE( f.numCrushes == 0 );
		}
		REQUIRE( SJ_FreeMap() );
	}
	return true;
}

// 5. WPAD9SleepEvents: drop -> settles -> 1 sleep event; idle -> 0 events;
// wake -> 1 wake event; withdraw/destroy -> 0 spurious events; query + overflow counter.
bool TestWPAD9SleepEvents( int threads )
{
	sjShapeRef_t box{};
	REQUIRE( LoadTestMap( threads, false, false, box ) );
	const char* error = nullptr;
	sjRigidFrame_t f{};
	auto r = MakeRigid( 44.0f, 12, 12, 12 );
	auto e = MakeEdit( box, 10, 801, -1, SJ_RIGID, &r, 0.0f, 0.0f, 64.0f );

	REQUIRE( SJ_GetSleepEventsDropped() == 0 );
	REQUIRE( SJ_StepColliders( box.map, &e, 1, 60, f, error ) );
	REQUIRE( f.numSleepEvents == 0 && f.totalSleepEventsDropped == 0 );
	bool asleep = true;
	REQUIRE( SJ_QueryRigidAsleep( e.serial, asleep ) && !asleep );

	unsigned sleepCount = 0;
	for ( int i = 0; i < 240; ++i )
	{
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		for ( unsigned j = 0; j < f.numSleepEvents; ++j )
		{
			REQUIRE( f.sleepEvents[j].serial == e.serial );
			REQUIRE( f.sleepEvents[j].spawn == e.spawn );
			REQUIRE( f.sleepEvents[j].slot == e.slot );
			REQUIRE( f.sleepEvents[j].asleep );
			++sleepCount;
		}
		if ( sleepCount > 0 ) break;
	}
	REQUIRE( sleepCount == 1 );
	REQUIRE( SJ_QueryRigidAsleep( e.serial, asleep ) && asleep );

	// Subsequent idle ticks emit 0 sleep events and do not advance solver steps.
	sjColliderStats_t statsIdleStart{};
	REQUIRE( SJ_ColliderStats( statsIdleStart ) && statsIdleStart.awake == 0 );
	for ( int i = 0; i < 20; ++i )
	{
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		REQUIRE( f.numSleepEvents == 0 && f.numPoses == 0 );
	}
	sjColliderStats_t statsIdleEnd{};
	REQUIRE( SJ_ColliderStats( statsIdleEnd ) && statsIdleEnd.steps == statsIdleStart.steps );

	// Impulse wake emits exactly 1 wake event (asleep == false).
	sjActorPush_t wake{};
	wake.actorSerial = 1005;
	wake.rigidSerial = e.serial;
	wake.bargeImpulse[0] = 44.0f * 80.0f;
	wake.bargePoint[2] = 12.0f;
	REQUIRE( SJ_QueueActorPush( box.map, wake ) );
	REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
	REQUIRE( f.numSleepEvents == 1 );
	REQUIRE( f.sleepEvents[0].serial == e.serial && !f.sleepEvents[0].asleep );
	REQUIRE( SJ_QueryRigidAsleep( e.serial, asleep ) && !asleep );

	// Explicit setSleep on an awake crate emits asleep == true even when !advance.
	r.setSleep = true;
	r.sleeping = true;
	REQUIRE( SJ_StepColliders( box.map, &e, 1, 60, f, error ) );
	REQUIRE( f.numSleepEvents == 1 && f.sleepEvents[0].asleep );
	REQUIRE( SJ_QueryRigidAsleep( e.serial, asleep ) && asleep );

	// Withdrawing/destroying emits 0 spurious wake events and QueryRigidAsleep returns false.
	e.shape.index = 0;
	REQUIRE( SJ_StepColliders( box.map, &e, 1, 60, f, error ) );
	REQUIRE( f.numSleepEvents == 0 );
	REQUIRE( !SJ_QueryRigidAsleep( e.serial, asleep ) );

	// B4: Runtime-spawned sleeping rigid (freshRigid during SJ_StepColliders) MUST emit { asleep = true }.
	{
		auto rSleep = MakeRigid( 44.0f, 12, 12, 12 );
		rSleep.sleeping = true;
		auto eSleep = MakeEdit( box, 11, 802, -1, SJ_RIGID, &rSleep, 0.0f, 0.0f, 0.0f );
		REQUIRE( SJ_StepColliders( box.map, &eSleep, 1, 60, f, error ) );
		REQUIRE( f.numSleepEvents == 1 );
		REQUIRE( f.sleepEvents[0].serial == eSleep.serial && f.sleepEvents[0].spawn == eSleep.spawn &&
				 f.sleepEvents[0].slot == eSleep.slot && f.sleepEvents[0].asleep );
		REQUIRE( SJ_QueryRigidAsleep( eSleep.serial, asleep ) && asleep );
		// Next idle tick emits 0 events.
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		REQUIRE( f.numSleepEvents == 0 );

		// Carbon #2: Same-tick pose-reset while sleeping (!create && resetPose + setSleep/sleeping)
		// MUST emit { asleep = true } for the new pose so obstacles don't ghost at the old pose.
		eSleep.origin[0] = 64.0f;
		eSleep.origin[1] = 32.0f;
		rSleep.resetPose = true;
		rSleep.setSleep = true;
		rSleep.sleeping = true;
		REQUIRE( SJ_StepColliders( box.map, &eSleep, 1, 60, f, error ) );
		REQUIRE( f.numSleepEvents == 1 );
		REQUIRE( f.sleepEvents[0].serial == eSleep.serial && f.sleepEvents[0].asleep );
		const auto* movedPose = FindPose( f, eSleep.serial );
		REQUIRE( movedPose && std::abs( movedPose->origin[0] - 64.0f ) < 0.01f && std::abs( movedPose->origin[1] - 32.0f ) < 0.01f );
		REQUIRE( SJ_QueryRigidAsleep( eSleep.serial, asleep ) && asleep );
		// Next idle tick emits 0 events.
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		REQUIRE( f.numSleepEvents == 0 );

		// Map-load sleeping spawn via SJ_UpdateColliders (frame == nullptr) seeds silently.
		auto rMapSleep = MakeRigid( 44.0f, 12, 12, 12 );
		rMapSleep.sleeping = true;
		auto eMapSleep = MakeEdit( box, 12, 803, -1, SJ_RIGID, &rMapSleep, -64.0f, 0.0f, 0.0f );
		REQUIRE( SJ_UpdateColliders( box.map, &eMapSleep, 1, 60, error ) );
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		REQUIRE( f.numSleepEvents == 0 );
		REQUIRE( SJ_QueryRigidAsleep( eMapSleep.serial, asleep ) && asleep );
	}

	// Forced overflow test hook advances monotonic counter and propagates to frame & stats.
	SJ_TestAdvanceSleepEventsDropped( 3 );
	REQUIRE( SJ_GetSleepEventsDropped() == 3 );
	REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
	REQUIRE( f.totalSleepEventsDropped == 3 );
	sjColliderStats_t statsDropped{};
	REQUIRE( SJ_ColliderStats( statsDropped ) && statsDropped.sleepEventsDropped == 3 );

	REQUIRE( SJ_FreeMap() );
	REQUIRE( SJ_GetSleepEventsDropped() == 0 );
	return true;
}

// 6. SaveRestoreParity: mixed SJ_RIGID (active + slowmo held), SJ_MOVER (kinematic),
// SJ_PROXY (kinematic), and SJ_FIXED (static) -> save blob A -> restore onto fresh world
// (reversed slot order and flipped initial held state) -> 0 Debug JPH_ASSERTs, byte-identical
// blob A == blob B, AND bit-identical continuation including releasing the held slowmo rigid.
bool TestSaveRestoreParity( int threads )
{
	const char* error = nullptr;
	sjRigidFrame_t f{};
	std::vector<std::uint8_t> blobA, blobB;
	sjRigidPose_t endA1{}, endA2{}, endA3{};

	// World A
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto r1 = MakeRigid( 44.0f, 12, 12, 12 );
		r1.linear[0] = 35.0f;
		r1.angular[1] = 1.5f;
		auto r2 = MakeRigid( 60.0f, 12, 12, 12 );
		r2.linear[0] = -25.0f;
		r2.angular[2] = -2.0f;
		auto r3 = MakeRigid( 30.0f, 12, 12, 12 );
		r3.linear[1] = 20.0f;
		r3.angular[0] = 1.2f;
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 901, -1, SJ_RIGID, &r1, 0.0f, 0.0f, 48.0f ),
			MakeEdit( box, 2, 902, -2, SJ_RIGID, &r2, 14.0f, 4.0f, 82.0f ),
			MakeEdit( box, 3, 903, -3, SJ_RIGID, &r3, -80.0f, 0.0f, 64.0f ),
			MakeEdit( box, 4, 904, -4, SJ_MOVER, nullptr, 120.0f, 0.0f, 0.0f ),
			MakeEdit( box, 5, 905, -5, SJ_PROXY, nullptr, 180.0f, 0.0f, 0.0f ),
			MakeEdit( box, 6, 906, -6, SJ_FIXED, nullptr, 240.0f, 0.0f, 0.0f )
		};
		REQUIRE( SJ_UpdateColliders( box.map, e, 6, 60, error ) );
		for ( int i = 0; i < 10; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		}
		// Place rigid #3 into slowmo held state (Dynamic -> Kinematic) for ticks 10..19.
		r3.held = true;
		REQUIRE( SJ_StepColliders( box.map, &e[2], 1, 60, f, error ) );
		for ( int i = 11; i < 20; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		}

		// Two-pass save contract: query size, reject undersized, then write full blob.
		std::size_t sizeA = 0;
		REQUIRE( SJ_SaveStateBlob( box.map, nullptr, 0, sizeA ) && sizeA > 24 );
		blobA.resize( sizeA );
		std::size_t outSize = 0;
		REQUIRE( !SJ_SaveStateBlob( box.map, blobA.data(), sizeA - 1, outSize ) && outSize == sizeA );
		REQUIRE( SJ_SaveStateBlob( box.map, blobA.data(), blobA.size(), outSize ) && outSize == sizeA );

		// Continue World A: 10 ticks with #3 still held, then release #3 and step 30 more ticks.
		for ( int i = 0; i < 10; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			REQUIRE( FindPoseBySpawn( f, 903 ) == nullptr );
		}
		r3.held = false;
		r3.linear[1] = -15.0f;
		r3.angular[0] = 0.75f;
		REQUIRE( SJ_StepColliders( box.map, &e[2], 1, 60, f, error ) );
		for ( int i = 0; i < 29; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		}
		const auto* p1 = FindPoseBySpawn( f, 901 );
		const auto* p2 = FindPoseBySpawn( f, 902 );
		const auto* p3 = FindPoseBySpawn( f, 903 );
		REQUIRE( p1 && p2 && p3 );
		endA1 = *p1;
		endA2 = *p2;
		endA3 = *p3;
		REQUIRE( SJ_FreeMap() );
	}

	// World B: fresh world, create entities in reversed slot order (including kinematic mover/proxy,
	// static fixed, and rigid #3 initially unheld, then also verify restoring when #3 starts held).
	for ( int initialHeld3 : { 0, 1 } )
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto r1 = MakeRigid( 44.0f, 12, 12, 12 );
		auto r2 = MakeRigid( 60.0f, 12, 12, 12 );
		auto r3 = MakeRigid( 30.0f, 12, 12, 12 );
		r3.held = ( initialHeld3 != 0 );
		// Reversed/scrambled slots and creation order to test BodyID re-keying by (spawn, clipId, motion).
		auto e6 = MakeEdit( box, 2, 906, -6, SJ_FIXED, nullptr, 240.0f, 0.0f, 0.0f );
		auto e5 = MakeEdit( box, 3, 905, -5, SJ_PROXY, nullptr, 180.0f, 0.0f, 0.0f );
		auto e4 = MakeEdit( box, 4, 904, -4, SJ_MOVER, nullptr, 120.0f, 0.0f, 0.0f );
		auto e3 = MakeEdit( box, 5, 903, -3, SJ_RIGID, &r3, -80.0f, 0.0f, 10.0f );
		auto e2 = MakeEdit( box, 6, 902, -2, SJ_RIGID, &r2, 0.0f, 0.0f, 10.0f );
		auto e1 = MakeEdit( box, 7, 901, -1, SJ_RIGID, &r1, 50.0f, 0.0f, 10.0f );
		REQUIRE( SJ_UpdateColliders( box.map, &e6, 1, 60, error ) );
		REQUIRE( SJ_UpdateColliders( box.map, &e5, 1, 60, error ) );
		REQUIRE( SJ_UpdateColliders( box.map, &e4, 1, 60, error ) );
		REQUIRE( SJ_UpdateColliders( box.map, &e3, 1, 60, error ) );
		REQUIRE( SJ_UpdateColliders( box.map, &e2, 1, 60, error ) );
		REQUIRE( SJ_UpdateColliders( box.map, &e1, 1, 60, error ) );

		// Corrupt magic & truncated blob must fail cleanly without damaging world.
		std::vector<std::uint8_t> bad = blobA;
		bad[0] ^= 0xFFu;
		REQUIRE( !SJ_RestoreStateBlob( box.map, bad.data(), bad.size(), error ) && error );
		REQUIRE( !SJ_RestoreStateBlob( box.map, blobA.data(), 12, error ) && error );

		// Restore valid blob A (must succeed with 0 JPH_ASSERTs on Kinematic/Static/held bodies!).
		REQUIRE( SJ_RestoreStateBlob( box.map, blobA.data(), blobA.size(), error ) && !error );

		// Save immediately into blob B and assert byte-for-byte equality!
		std::size_t sizeB = 0;
		REQUIRE( SJ_SaveStateBlob( box.map, nullptr, 0, sizeB ) && sizeB == blobA.size() );
		blobB.resize( sizeB );
		std::size_t outSize = 0;
		REQUIRE( SJ_SaveStateBlob( box.map, blobB.data(), blobB.size(), outSize ) && outSize == sizeB );
		REQUIRE( std::memcmp( blobA.data(), blobB.data(), blobA.size() ) == 0 );

		// Continue World B identically: 10 ticks with #3 still held, then release #3 and step 30 more ticks.
		for ( int i = 0; i < 10; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			REQUIRE( FindPoseBySpawn( f, 903 ) == nullptr );
		}
		r3.held = false;
		r3.linear[1] = -15.0f;
		r3.angular[0] = 0.75f;
		REQUIRE( SJ_StepColliders( box.map, &e3, 1, 60, f, error ) );
		for ( int i = 0; i < 29; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		}
		const auto* p1 = FindPoseBySpawn( f, 901 );
		const auto* p2 = FindPoseBySpawn( f, 902 );
		const auto* p3 = FindPoseBySpawn( f, 903 );
		REQUIRE( p1 && p2 && p3 );
		auto samePose = []( const sjRigidPose_t& a, const sjRigidPose_t& b ) -> bool
		{
			return std::memcmp( a.origin, b.origin, sizeof( a.origin ) ) == 0 &&
				   std::memcmp( a.axis, b.axis, sizeof( a.axis ) ) == 0 &&
				   std::memcmp( a.linear, b.linear, sizeof( a.linear ) ) == 0 &&
				   std::memcmp( a.angular, b.angular, sizeof( a.angular ) ) == 0 &&
				   a.sleeping == b.sleeping;
		};
		REQUIRE( samePose( endA1, *p1 ) );
		REQUIRE( samePose( endA2, *p2 ) );
		REQUIRE( samePose( endA3, *p3 ) );
		REQUIRE( SJ_FreeMap() );
	}
	return true;
}

// 7. WorldMeshMixedTolerance: worldPolygons boundary enforces Strict validation on
// worldspawn faces (index < worldPolygons) while allowing EntityCM tolerance for welded
// static-prop faces (index >= worldPolygons) without aborting SJ_LoadMap.
bool TestWorldMeshMixedTolerance( int threads )
{
	const char* error = nullptr;
	unsigned failed = ~0u;

	// Polygon 0: worldspawn floor quad (valid Strict)
	// Polygon 1: collinear zero-area prop face (rejected in Strict, skipped in EntityCM)
	// Polygon 2: merged prop quad with 0.5 u out-of-plane warp within 0.01 normal tolerance
	//            (rejected in Strict patch bound, subdivided via AddMerged in EntityCM)
	// Polygon 3: valid prop quad at z = 24
	const sjMapVertex_t verts[] = {
		// Poly 0: floor quad z = 0
		{ -512, -512, 0 }, { 512, -512, 0 }, { 512, 512, 0 }, { -512, 512, 0 },
		// Poly 1: collinear degenerate prop triangle
		{ 0, 0, 10 }, { 10, 0, 10 }, { 20, 0, 10 },
		// Poly 2: merged prop quad (x in [100,200], y in [0,100], slight 0.5u corner drop -> normal delta <= 0.005)
		{ 100, 0, 12 }, { 200, 0, 12 }, { 200, 100, 11.5f }, { 100, 100, 12 },
		// Poly 3: valid prop quad at z = 24
		{ -64, -64, 24 }, { 64, -64, 24 }, { 64, 64, 24 }, { -64, 64, 24 }
	};
	const unsigned indices[] = {
		0, 1, 2, 3,
		4, 5, 6,
		7, 8, 9, 10,
		11, 12, 13, 14
	};
	const sjMapPolygon_t polygons[] = {
		{ 0, 4, 1, 1, 11, { 0, 0, 1 } },
		{ 4, 3, 2, 1, 12, { 0, 0, 1 } },
		{ 7, 4, 3, 1, 13, { 0, 0, 1 } },
		{ 11, 4, 4, 1, 14, { 0, 0, 1 } }
	};

	// Without worldPolygons boundary (default ~0u = all Strict), polygon 2 fails as collinear.
	sjMapInput_t strictIn{ verts, indices, polygons, 15, 15, 4 };
	REQUIRE( !SJ_LoadMap( strictIn, threads, error, failed ) && error && failed == 2 );

	// With worldPolygons = 1, worldspawn (index 0) stays Strict while props (index >= 1) use EntityCM!
	sjMapInput_t mixedIn{ verts, indices, polygons, 15, 15, 4, 1u };
	REQUIRE( SJ_LoadMap( mixedIn, threads, error, failed ) && !error );
	sjMapStats_t stats{};
	REQUIRE( SJ_MapStats( stats ) && stats.mesh.degenerate == 1 && stats.mesh.triangles == 6 );

	// Ray hits prop quad at z = 24 (polygonID 4) and floor at z = 0 (polygonID 1).
	sjMapHit_t hit{};
	const float startProp[3] = { 0, 0, 40 }, endProp[3] = { 0, 0, -10 };
	REQUIRE( SJ_MapRay( startProp, endProp, hit ) && hit.polygonID == 4 );
	const float startFloor[3] = { -200, 0, 40 }, endFloor[3] = { -200, 0, -10 };
	REQUIRE( SJ_MapRay( startFloor, endFloor, hit ) && hit.polygonID == 1 );
	const float startMerged[3] = { 150, 50, 40 }, endMerged[3] = { 150, 50, -10 };
	REQUIRE( SJ_MapRay( startMerged, endMerged, hit ) && hit.polygonID == 3 );

	REQUIRE( SJ_FreeMap() );
	return true;
}

// 8. Round2Regressions: covers B1 (cBroadPhaseBit), B2 (joltBytes==0 + mid-contact
// truncation + clean rebuild/step), B3 (unmatched saved record + unmatched active rigid),
// M1 (heterogeneous gravities in reversed slot order), M2 (QueryRigidAsleep while held),
// M3 + Carbon MAJOR-3 (CanLiftRigid & ClearCarryDrive while held + save while carrying),
// M4 (pending sleep/wake transition preserved across restore), and duplicate pushes +
// NaN/zero-dir validation in QueueActorPush / QueueActorWeight.
bool TestRound2Regressions( int threads )
{
	const char* error = nullptr;
	sjRigidFrame_t f{};
	auto samePose = []( const sjRigidPose_t& a, const sjRigidPose_t& b ) -> bool
	{
		return std::memcmp( a.origin, b.origin, sizeof( a.origin ) ) == 0 &&
			   std::memcmp( a.axis, b.axis, sizeof( a.axis ) ) == 0 &&
			   std::memcmp( a.linear, b.linear, sizeof( a.linear ) ) == 0 &&
			   std::memcmp( a.angular, b.angular, sizeof( a.angular ) ) == 0 &&
			   a.sleeping == b.sleeping;
	};
	constexpr std::size_t kStateHeaderBytes = 20;
	constexpr std::size_t kStateSlotBytesV3 = 16;
	constexpr std::size_t kStateSlotBytesV4 = 32;
	constexpr std::size_t kStateSlotBytesV5 = 53;
	auto readU32LE = []( const std::vector<std::uint8_t>& buf, std::size_t off ) -> std::uint32_t
	{
		return std::uint32_t( buf[off + 0] ) |
			   ( std::uint32_t( buf[off + 1] ) << 8 ) |
			   ( std::uint32_t( buf[off + 2] ) << 16 ) |
			   ( std::uint32_t( buf[off + 3] ) << 24 );
	};
	auto slotBytesForBlob = [&]( const std::vector<std::uint8_t>& buf ) -> std::size_t
	{
		const std::uint32_t ver = readU32LE( buf, 4 );
		return ( ver == 3u ) ? kStateSlotBytesV3 : ( ver == 4u ) ? kStateSlotBytesV4 : kStateSlotBytesV5;
	};
	auto writeU32LE = []( std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v )
	{
		buf[off + 0] = std::uint8_t( v & 0xFFu );
		buf[off + 1] = std::uint8_t( ( v >> 8 ) & 0xFFu );
		buf[off + 2] = std::uint8_t( ( v >> 16 ) & 0xFFu );
		buf[off + 3] = std::uint8_t( ( v >> 24 ) & 0xFFu );
	};
	auto saveBlob = []( unsigned map, std::vector<std::uint8_t>& out ) -> bool
	{
		std::size_t sz = 0;
		if ( !SJ_SaveStateBlob( map, nullptr, 0, sz ) || sz == 0 ) return false;
		out.resize( sz );
		std::size_t written = 0;
		return SJ_SaveStateBlob( map, out.data(), out.size(), written ) && written == sz;
	};

	// (1) B1: cBroadPhaseBit set in saved bodyIDRaw rejected cleanly without touching live world.
	// (2a) B2: joltBytes == 0 rejected cleanly without touching live world.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto r = MakeRigid( 44.0f, 12, 12, 12 );
		r.linear[0] = 25.0f;
		auto e = MakeEdit( box, 1, 1001, -1, SJ_RIGID, &r, 0.0f, 0.0f, 64.0f );
		REQUIRE( SJ_StepColliders( box.map, &e, 1, 60, f, error ) );
		std::vector<std::uint8_t> validBlob;
		REQUIRE( saveBlob( box.map, validBlob ) );

		// Set BodyID::cBroadPhaseBit (bit 31) in record 0's bodyIDRaw at offset kStateHeaderBytes + 8.
		std::vector<std::uint8_t> badBroadPhase = validBlob;
		REQUIRE( badBroadPhase.size() >= kStateHeaderBytes + kStateSlotBytesV5 );
		badBroadPhase[kStateHeaderBytes + 8 + 3] |= 0x80u;
		REQUIRE( !SJ_RestoreStateBlob( box.map, badBroadPhase.data(), badBroadPhase.size(), error ) && error );

		// Live world must remain untouched.
		sjColliderStats_t stats{};
		bool asleep = true;
		REQUIRE( SJ_ColliderStats( stats ) && stats.rigids == 1 && stats.awake == 1 );
		REQUIRE( SJ_QueryRigidAsleep( e.serial, asleep ) && !asleep );

		// Build a blob with valid header + 1 matching slot record and joltBytes == 0.
		const std::size_t kJoltLenOff = kStateHeaderBytes + slotBytesForBlob( validBlob );
		std::vector<std::uint8_t> zeroJolt( validBlob.begin(), validBlob.begin() + kJoltLenOff + 4 );
		writeU32LE( zeroJolt, kJoltLenOff, 0u );
		REQUIRE( !SJ_RestoreStateBlob( box.map, zeroJolt.data(), zeroJolt.size(), error ) && error );

		// Live world must still remain untouched and step normally.
		REQUIRE( SJ_ColliderStats( stats ) && stats.rigids == 1 && stats.awake == 1 );
		REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		const auto* p = FindPose( f, e.serial );
		REQUIRE( p && p->origin[0] > 0.5f );
		REQUIRE( SJ_FreeMap() );
	}

	// (2b) B2: truncated mid-contact Jolt blob rejected cleanly, and subsequent rebuild + Step
	// succeeds with 0 JPH_ASSERTs (including Debug mode).
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto rBot = MakeRigid( 44.0f, 12, 12, 12 );
		auto rTop = MakeRigid( 44.0f, 12, 12, 12 );
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 1011, -1, SJ_RIGID, &rBot, 0.0f, 0.0f, 200.0f ),
			MakeEdit( box, 2, 1012, -2, SJ_RIGID, &rTop, 0.0f, 0.0f, 300.0f )
		};
		REQUIRE( SJ_UpdateColliders( box.map, e, 2, 60, error ) );
		std::vector<std::uint8_t> airBlob;
		REQUIRE( saveBlob( box.map, airBlob ) );
		const std::size_t kJoltLenOff = kStateHeaderBytes + 2 * slotBytesForBlob( airBlob );
		const std::size_t airJoltBytes = airBlob.size() - ( kJoltLenOff + 4 );
		REQUIRE( airJoltBytes > 32 );
		const std::size_t contactsStart = airJoltBytes - 16; // 4 bodyPairs + 4 CCD + 4 SJArchive + 4 Constraints

		// Reposition crates onto floor stacked so real contacts populate ManifoldCache.
		e[0].origin[2] = 0.0f;
		e[1].origin[2] = 24.02f;
		rBot.resetPose = true;
		rTop.resetPose = true;
		REQUIRE( SJ_StepColliders( box.map, e, 2, 60, f, error ) );
		rBot.resetPose = false;
		rTop.resetPose = false;
		for ( int i = 0; i < 15; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		}
		std::vector<std::uint8_t> contactBlob;
		REQUIRE( saveBlob( box.map, contactBlob ) );
		const std::size_t contactJoltBytes = contactBlob.size() - ( kJoltLenOff + 4 );
		REQUIRE( contactJoltBytes > contactsStart + 80 );

		// Truncate at 3 distinct offsets inside the Contacts + SJArchive section:
		// 1) mid-num_body_pairs, 2) mid-manifold/contact points, 3) near SJArchive/CCD tail.
		const std::size_t truncLens[] = {
			contactsStart + 2,
			( contactsStart + contactJoltBytes - 4 ) / 2,
			contactJoltBytes - 6
		};
		for ( int pass = 0; pass < 3; ++pass )
		{
			const std::size_t newJoltLen = truncLens[pass];
			std::vector<std::uint8_t> trunc( contactBlob.begin(), contactBlob.begin() + kJoltLenOff + 4 + newJoltLen );
			writeU32LE( trunc, kJoltLenOff, std::uint32_t( newJoltLen ) );
			REQUIRE( !SJ_RestoreStateBlob( box.map, trunc.data(), trunc.size(), error ) && error );

			// Rebuild entities cleanly after failed restore and step -> must succeed with 0 assertions!
			e[0].serial += SJ_CLIP_SLOTS;
			e[1].serial += SJ_CLIP_SLOTS;
			e[0].origin[2] = 0.0f;
			e[1].origin[2] = 24.05f;
			REQUIRE( SJ_UpdateColliders( box.map, e, 2, 60, error ) );
			for ( int i = 0; i < 10; ++i )
			{
				REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			}
			const auto* p0 = FindPose( f, e[0].serial );
			const auto* p1 = FindPose( f, e[1].serial );
			REQUIRE( p0 && p1 && std::abs( p0->origin[2] ) < 1.0f && p1->origin[2] > 20.0f );
		}
		REQUIRE( SJ_FreeMap() );
	}

	// (3) B3: unmatched saved record rejected before modifying live world, plus
	// unmatched active & sleeping live rigids stay valid across restore.
	{
		std::vector<std::uint8_t> blob1, blob2;
		{
			sjShapeRef_t box{};
			REQUIRE( LoadTestMap( threads, false, false, box ) );
			auto r1 = MakeRigid( 44.0f, 12, 12, 12 );
			r1.linear[0] = 15.0f;
			auto e1 = MakeEdit( box, 1, 1101, -1, SJ_RIGID, &r1, 0.0f, 0.0f, 64.0f );
			REQUIRE( SJ_StepColliders( box.map, &e1, 1, 60, f, error ) );
			for ( int i = 0; i < 5; ++i ) REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			REQUIRE( saveBlob( box.map, blob1 ) );

			auto r2 = MakeRigid( 44.0f, 12, 12, 12 );
			auto e2 = MakeEdit( box, 2, 1102, -2, SJ_RIGID, &r2, 80.0f, 0.0f, 64.0f );
			REQUIRE( SJ_StepColliders( box.map, &e2, 1, 60, f, error ) );
			REQUIRE( saveBlob( box.map, blob2 ) );
			REQUIRE( SJ_FreeMap() );
		}

		// World with only spawn 1101 rejects blob2 (unmatched saved spawn 1102) without damage.
		{
			sjShapeRef_t box{};
			REQUIRE( LoadTestMap( threads, false, false, box ) );
			auto r1 = MakeRigid( 44.0f, 12, 12, 12 );
			r1.linear[0] = 20.0f;
			auto e1 = MakeEdit( box, 1, 1101, -1, SJ_RIGID, &r1, 0.0f, 0.0f, 48.0f );
			REQUIRE( SJ_StepColliders( box.map, &e1, 1, 60, f, error ) );
			REQUIRE( !SJ_RestoreStateBlob( box.map, blob2.data(), blob2.size(), error ) && error );
			sjColliderStats_t stats{};
			bool asleep = true;
			REQUIRE( SJ_ColliderStats( stats ) && stats.rigids == 1 && stats.awake == 1 );
			REQUIRE( SJ_QueryRigidAsleep( e1.serial, asleep ) && !asleep );
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			REQUIRE( FindPose( f, e1.serial ) != nullptr );

			// Now add unmatched active rigid (1103), unmatched sleeping rigid (1104), and mover (1105).
			auto rActive = MakeRigid( 44.0f, 12, 12, 12 );
			rActive.linear[0] = 35.0f;
			rActive.angular[2] = 1.25f;
			auto rSleep = MakeRigid( 44.0f, 12, 12, 12 );
			rSleep.sleeping = true;
			sjColliderEdit_t extra[] = {
				MakeEdit( box, 3, 1103, -3, SJ_RIGID, &rActive, -100.0f, 0.0f, 80.0f ),
				MakeEdit( box, 4, 1104, -4, SJ_RIGID, &rSleep, 120.0f, 0.0f, 0.0f ),
				MakeEdit( box, 5, 1105, -5, SJ_MOVER, nullptr, 200.0f, 0.0f, 0.0f )
			};
			REQUIRE( SJ_StepColliders( box.map, extra, 3, 60, f, error ) );
			bool activeAsleep = true, sleepAsleep = false;
			REQUIRE( SJ_QueryRigidAsleep( extra[0].serial, activeAsleep ) && !activeAsleep );
			REQUIRE( SJ_QueryRigidAsleep( extra[1].serial, sleepAsleep ) && sleepAsleep );

			// Restore blob1 (matches 1101; leaves 1103 active, 1104 sleeping, 1105 mover unmatched).
			REQUIRE( SJ_RestoreStateBlob( box.map, blob1.data(), blob1.size(), error ) && !error );
			REQUIRE( SJ_QueryRigidAsleep( extra[0].serial, activeAsleep ) && !activeAsleep );
			REQUIRE( SJ_QueryRigidAsleep( extra[1].serial, sleepAsleep ) && sleepAsleep );
			float xStart = -100.0f;
			for ( int i = 0; i < 20; ++i )
			{
				REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			}
			const auto* pActive = FindPose( f, extra[0].serial );
			REQUIRE( pActive && pActive->origin[0] > xStart + 5.0f );
			REQUIRE( SJ_FreeMap() );
		}
	}

	// (4) M1: heterogeneous gravities in reversed slot order preserve exact per-body gravity.
	{
		std::vector<std::uint8_t> gravBlob;
		sjRigidPose_t endA1{}, endA2{}, endA3{};
		{
			sjShapeRef_t box{};
			REQUIRE( LoadTestMap( threads, false, false, box ) );
			auto r1 = MakeRigid( 44.0f, 12, 12, 12 );
			r1.gravity[0] = 0.0f; r1.gravity[1] = 0.0f; r1.gravity[2] = -1066.0f;
			auto r2 = MakeRigid( 44.0f, 12, 12, 12 );
			r2.gravity[0] = 450.0f; r2.gravity[1] = 0.0f; r2.gravity[2] = -250.0f;
			auto r3 = MakeRigid( 44.0f, 12, 12, 12 );
			r3.gravity[0] = 0.0f; r3.gravity[1] = 0.0f; r3.gravity[2] = -533.0f;
			sjColliderEdit_t e[] = {
				MakeEdit( box, 1, 1201, -1, SJ_RIGID, &r1, 0.0f, 0.0f, 220.0f ),
				MakeEdit( box, 2, 1202, -2, SJ_RIGID, &r2, 80.0f, 0.0f, 220.0f ),
				MakeEdit( box, 3, 1203, -3, SJ_RIGID, &r3, -80.0f, 0.0f, 220.0f )
			};
			REQUIRE( SJ_UpdateColliders( box.map, e, 3, 60, error ) );
			for ( int i = 0; i < 10; ++i ) REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			REQUIRE( saveBlob( box.map, gravBlob ) );
			for ( int i = 0; i < 30; ++i ) REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			const auto* p1 = FindPoseBySpawn( f, 1201 );
			const auto* p2 = FindPoseBySpawn( f, 1202 );
			const auto* p3 = FindPoseBySpawn( f, 1203 );
			REQUIRE( p1 && p2 && p3 );
			REQUIRE( p2->origin[0] > 100.0f );
			REQUIRE( p3->origin[2] > p1->origin[2] + 15.0f );
			endA1 = *p1; endA2 = *p2; endA3 = *p3;
			REQUIRE( SJ_FreeMap() );
		}
		{
			sjShapeRef_t box{};
			REQUIRE( LoadTestMap( threads, false, false, box ) );
			auto r1 = MakeRigid( 44.0f, 12, 12, 12 );
			r1.gravity[0] = 0.0f; r1.gravity[1] = 0.0f; r1.gravity[2] = -1066.0f;
			auto r2 = MakeRigid( 44.0f, 12, 12, 12 );
			r2.gravity[0] = 450.0f; r2.gravity[1] = 0.0f; r2.gravity[2] = -250.0f;
			auto r3 = MakeRigid( 44.0f, 12, 12, 12 );
			r3.gravity[0] = 0.0f; r3.gravity[1] = 0.0f; r3.gravity[2] = -533.0f;
			// Reversed slot order: slot 1 gets custom angled gravity r2 first!
			sjColliderEdit_t e[] = {
				MakeEdit( box, 1, 1202, -2, SJ_RIGID, &r2, 80.0f, 0.0f, 220.0f ),
				MakeEdit( box, 2, 1203, -3, SJ_RIGID, &r3, -80.0f, 0.0f, 220.0f ),
				MakeEdit( box, 3, 1201, -1, SJ_RIGID, &r1, 0.0f, 0.0f, 220.0f )
			};
			REQUIRE( SJ_UpdateColliders( box.map, e, 3, 60, error ) );
			REQUIRE( SJ_RestoreStateBlob( box.map, gravBlob.data(), gravBlob.size(), error ) && !error );
			for ( int i = 0; i < 30; ++i ) REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			const auto* p1 = FindPoseBySpawn( f, 1201 );
			const auto* p2 = FindPoseBySpawn( f, 1202 );
			const auto* p3 = FindPoseBySpawn( f, 1203 );
			REQUIRE( p1 && p2 && p3 );
			REQUIRE( samePose( endA1, *p1 ) );
			REQUIRE( samePose( endA2, *p2 ) );
			REQUIRE( samePose( endA3, *p3 ) );
			REQUIRE( SJ_FreeMap() );
		}
	}

	// (5) M2: SJ_QueryRigidAsleep respects slowmo s.rigid.held.
	// (6) M3 + Carbon MAJOR-3: SJ_CanLiftRigid returns true while held; SJ_ClearCarryDrive
	//     while held and saving while carrying both allow the body to sleep normally afterwards.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto rAwake = MakeRigid( 40.0f, 12, 12, 12 );
		auto rSleep = MakeRigid( 40.0f, 12, 12, 12 );
		rSleep.sleeping = true;
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 1301, -1, SJ_RIGID, &rAwake, 0.0f, 0.0f, 64.0f ),
			MakeEdit( box, 2, 1302, -2, SJ_RIGID, &rSleep, 96.0f, 0.0f, 0.0f )
		};
		REQUIRE( SJ_StepColliders( box.map, e, 2, 60, f, error ) );
		bool asleepAwake = true, asleepSleep = false;
		REQUIRE( SJ_QueryRigidAsleep( e[0].serial, asleepAwake ) && !asleepAwake );
		REQUIRE( SJ_QueryRigidAsleep( e[1].serial, asleepSleep ) && asleepSleep );

		// Freeze both with held = true -> awake stays asleep=false, sleeping stays asleep=true.
		rAwake.held = true;
		rSleep.held = true;
		REQUIRE( SJ_StepColliders( box.map, e, 2, 60, f, error ) );
		REQUIRE( SJ_QueryRigidAsleep( e[0].serial, asleepAwake ) && !asleepAwake );
		REQUIRE( SJ_QueryRigidAsleep( e[1].serial, asleepSleep ) && asleepSleep );

		// Carbon MAJOR-3: SJ_CanLiftRigid allows held TIME_GROUP1 rigid when mass fits.
		REQUIRE( SJ_CanLiftRigid( e[0].serial, 100.0f, 1.0f ) );
		REQUIRE( !SJ_CanLiftRigid( e[0].serial, 20.0f, 1.0f ) );

		// Release hold, engage carry drive, re-freeze with held = true, clear carry while held,
		// then release hold -> crate must fall and sleep normally!
		rAwake.held = false;
		REQUIRE( SJ_StepColliders( box.map, &e[0], 1, 60, f, error ) );
		sjCarryDrive_t drive{};
		drive.rigidSerial = e[0].serial;
		drive.targetPos[2] = 48.0f;
		drive.carrierMass = 100.0f;
		drive.strengthMod = 1.0f;
		drive.maxForce = -1.0f;
		drive.maxSpin = 12.0f;
		drive.damping = 0.5f;
		drive.active = true;
		REQUIRE( SJ_SetCarryDrive( box.map, drive ) );
		for ( int i = 0; i < 20; ++i ) REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );

		rAwake.held = true;
		REQUIRE( SJ_StepColliders( box.map, &e[0], 1, 60, f, error ) );
		SJ_ClearCarryDrive( box.map, e[0].serial );
		rAwake.held = false;
		REQUIRE( SJ_StepColliders( box.map, &e[0], 1, 60, f, error ) );

		bool sleptAfterHeldClear = false;
		for ( int i = 0; i < 300; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			if ( SJ_QueryRigidAsleep( e[0].serial, asleepAwake ) && asleepAwake )
			{
				sleptAfterHeldClear = true;
				break;
			}
		}
		REQUIRE( sleptAfterHeldClear );

		// Now save while actively carrying, restore onto fresh world, and verify it falls & sleeps.
		REQUIRE( SJ_SetCarryDrive( box.map, drive ) );
		for ( int i = 0; i < 25; ++i ) REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
		std::vector<std::uint8_t> carryBlob;
		REQUIRE( saveBlob( box.map, carryBlob ) );
		REQUIRE( SJ_FreeMap() );

		REQUIRE( LoadTestMap( threads, false, false, box ) );
		rAwake.held = false;
		rSleep.held = false;
		sjColliderEdit_t eFresh[] = {
			MakeEdit( box, 1, 1301, -1, SJ_RIGID, &rAwake, 0.0f, 0.0f, 0.0f ),
			MakeEdit( box, 2, 1302, -2, SJ_RIGID, &rSleep, 96.0f, 0.0f, 0.0f )
		};
		REQUIRE( SJ_UpdateColliders( box.map, eFresh, 2, 60, error ) );
		REQUIRE( SJ_RestoreStateBlob( box.map, carryBlob.data(), carryBlob.size(), error ) && !error );
		bool sleptAfterCarryRestore = false;
		for ( int i = 0; i < 300; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			if ( SJ_QueryRigidAsleep( eFresh[0].serial, asleepAwake ) && asleepAwake )
			{
				sleptAfterCarryRestore = true;
				break;
			}
		}
		REQUIRE( sleptAfterCarryRestore );
		REQUIRE( SJ_FreeMap() );
	}

	// (7) M4: pending sleep AND pending wake transitions (reportedAsleep != !IsActive())
	// saved before SJ_StepColliders still emit on the next Step after restore.
	for ( int testPendingWake : { 0, 1 } )
	{
		std::vector<std::uint8_t> pendingBlob;
		{
			sjShapeRef_t box{};
			REQUIRE( LoadTestMap( threads, false, false, box ) );
			auto r = MakeRigid( 44.0f, 12, 12, 12 );
			r.sleeping = ( testPendingWake != 0 );
			auto e = MakeEdit( box, 4, 1401, -1, SJ_RIGID, &r, 0.0f, 0.0f, 0.0f );
			// Seed reportedAsleep via SJ_UpdateColliders (no initial event), then step once cleanly.
			REQUIRE( SJ_UpdateColliders( box.map, &e, 1, 60, error ) );
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			REQUIRE( f.numSleepEvents == 0 );

			// Flip sleep state via SJ_UpdateColliders (frame == nullptr -> candidate queued, not emitted yet).
			r.setSleep = true;
			r.sleeping = ( testPendingWake == 0 );
			REQUIRE( SJ_UpdateColliders( box.map, &e, 1, 60, error ) );
			REQUIRE( saveBlob( box.map, pendingBlob ) );
			REQUIRE( SJ_FreeMap() );
		}
		{
			sjShapeRef_t box{};
			REQUIRE( LoadTestMap( threads, false, false, box ) );
			auto r = MakeRigid( 44.0f, 12, 12, 12 );
			auto e = MakeEdit( box, 8, 1401, -1, SJ_RIGID, &r, 0.0f, 0.0f, 0.0f );
			REQUIRE( SJ_UpdateColliders( box.map, &e, 1, 60, error ) );
			REQUIRE( SJ_RestoreStateBlob( box.map, pendingBlob.data(), pendingBlob.size(), error ) && !error );

			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			REQUIRE( f.numSleepEvents == 1 );
			REQUIRE( f.sleepEvents[0].spawn == 1401 );
			REQUIRE( f.sleepEvents[0].asleep == ( testPendingWake == 0 ) );

			// Next tick emits no duplicate event.
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			REQUIRE( f.numSleepEvents == 0 );
			REQUIRE( SJ_FreeMap() );
		}
	}

	// (8) Duplicate pushes to the same rigid in one tick + NaN/zero-dir rejection
	// in SJ_QueueActorPush / SJ_QueueActorWeight.
	{
		const float qnan = std::numeric_limits<float>::quiet_NaN();
		sjRigidPose_t dupPoseA{}, dupPoseB{};
		for ( int run = 0; run < 2; ++run )
		{
			sjShapeRef_t box{};
			REQUIRE( LoadTestMap( threads, false, false, box ) );
			auto r = MakeRigid( 44.0f, 12, 12, 12 );
			r.sleeping = true;
			auto e = MakeEdit( box, 1, 1501, -1, SJ_RIGID, &r, 0.0f, 0.0f, 0.0f );
			REQUIRE( SJ_UpdateColliders( box.map, &e, 1, 60, error ) );

			// Invalid NaN & zero-dir push/weight inputs must be rejected cleanly.
			sjActorPush_t badPush{};
			badPush.actorSerial = 2001;
			badPush.rigidSerial = e.serial;
			badPush.dir[0] = qnan;
			badPush.desiredSpeed = 100.0f;
			badPush.maxForce = 50000.0f;
			REQUIRE( !SJ_QueueActorPush( box.map, badPush ) );

			badPush = {};
			badPush.actorSerial = 2001;
			badPush.rigidSerial = e.serial;
			badPush.dir[0] = 1.0f;
			badPush.desiredSpeed = qnan;
			badPush.maxForce = 50000.0f;
			REQUIRE( !SJ_QueueActorPush( box.map, badPush ) );

			badPush = {};
			badPush.actorSerial = 2001;
			badPush.rigidSerial = e.serial;
			badPush.dir[0] = 1.0f;
			badPush.desiredSpeed = 100.0f;
			badPush.maxForce = qnan;
			REQUIRE( !SJ_QueueActorPush( box.map, badPush ) );

			badPush.maxForce = -1.0f;
			REQUIRE( !SJ_QueueActorPush( box.map, badPush ) );

			badPush = {};
			badPush.actorSerial = 2001;
			badPush.rigidSerial = e.serial;
			badPush.bargeImpulse[0] = qnan;
			REQUIRE( !SJ_QueueActorPush( box.map, badPush ) );

			badPush = {};
			badPush.actorSerial = 2001;
			badPush.rigidSerial = e.serial;
			badPush.bargePoint[2] = qnan;
			REQUIRE( !SJ_QueueActorPush( box.map, badPush ) );

			// Zero direction with non-zero motor request must be rejected.
			badPush = {};
			badPush.actorSerial = 2001;
			badPush.rigidSerial = e.serial;
			badPush.desiredSpeed = 120.0f;
			badPush.maxForce = 50000.0f;
			REQUIRE( !SJ_QueueActorPush( box.map, badPush ) );

			sjActorWeight_t badWeight{};
			badWeight.rigidSerial = e.serial;
			badWeight.point[0] = qnan;
			badWeight.force[2] = -1000.0f;
			badWeight.wakeSupport = true;
			REQUIRE( !SJ_QueueActorWeight( box.map, badWeight ) );

			badWeight = {};
			badWeight.rigidSerial = e.serial;
			badWeight.point[2] = 24.0f;
			badWeight.force[2] = qnan;
			badWeight.wakeSupport = true;
			REQUIRE( !SJ_QueueActorWeight( box.map, badWeight ) );

			// Sleeping crate must remain untouched after rejected calls.
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			bool asleep = false;
			REQUIRE( SJ_QueryRigidAsleep( e.serial, asleep ) && asleep && f.numPoses == 0 );

			// Queue duplicate pushes with identical (rigidSerial, actorSerial) in one tick.
			sjActorPush_t pA{};
			pA.actorSerial = 2002;
			pA.rigidSerial = e.serial;
			pA.dir[0] = 1.0f;
			pA.desiredSpeed = 120.0f;
			pA.maxForce = 0.8f * 1066.0f * 100.0f;
			pA.bargeImpulse[0] = 44.0f * 20.0f;
			pA.bargePoint[2] = 12.0f;
			sjActorPush_t pB{};
			pB.actorSerial = 2002;
			pB.rigidSerial = e.serial;
			pB.dir[1] = 1.0f;
			pB.desiredSpeed = 80.0f;
			pB.maxForce = 0.8f * 1066.0f * 100.0f;
			pB.bargeImpulse[1] = 44.0f * 15.0f;
			pB.bargePoint[2] = 12.0f;
			REQUIRE( SJ_QueueActorPush( box.map, pA ) );
			REQUIRE( SJ_QueueActorPush( box.map, pB ) );
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			const auto* p = FindPose( f, e.serial );
			REQUIRE( p && p->linear[0] > 10.0f && p->linear[1] > 10.0f );
			if ( run == 0 ) dupPoseA = *p;
			else dupPoseB = *p;
			REQUIRE( SJ_FreeMap() );
		}
		REQUIRE( samePose( dupPoseA, dupPoseB ) );
	}

	return true;
}

// 9. Neon physics improvements: directional mover-crush backstop DFS (FS1-3),
//    100 lb far-range gravity-priority carry lift (FS1-6/FS1-17/NM-13),
//    and stationary SJ_PROXY kinematic sleep (FS1-1).
bool TestNeonPhysicsImprovements( int threads )
{
	const char* error = nullptr;
	sjRigidFrame_t f{};

	// (A) Two free crates pushed in open space by an SJ_MOVER must emit ZERO crushes (FS1-3).
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto rA = MakeRigid( 40.0f, 12, 12, 12 );
		auto rB = MakeRigid( 40.0f, 12, 12, 12 );
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 1601, -1, SJ_RIGID, &rA,   0.0f, 0.0f, 0.0f ),
			MakeEdit( box, 2, 1602, -1, SJ_RIGID, &rB, -24.5f, 0.0f, 0.0f ),
			MakeEdit( box, 3, 1603, -1, SJ_MOVER, nullptr, 26.0f, 0.0f, 0.0f )
		};
		e[2].continuous = true;
		REQUIRE( SJ_UpdateColliders( box.map, e, 3, 60, error ) );
		for ( int i = 0; i < 15; ++i )
		{
			e[2].origin[0] -= 3.0f;
			REQUIRE( SJ_StepColliders( box.map, &e[2], 1, 60, f, error ) );
			REQUIRE( f.numCrushes == 0 );
		}
		REQUIRE( SJ_FreeMap() );
	}

	// (B) Two crates pushed in a chain against a static wall at x = -64 MUST trigger crush via backstop DFS.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, true, box ) );
		auto rA = MakeRigid( 40.0f, 12, 12, 12 );
		auto rB = MakeRigid( 40.0f, 12, 12, 12 );
		sjColliderEdit_t e[] = {
			MakeEdit( box, 1, 1611, -1, SJ_RIGID, &rB, -51.5f, 0.0f, 0.0f ),
			MakeEdit( box, 2, 1612, -1, SJ_RIGID, &rA, -27.0f, 0.0f, 0.0f ),
			MakeEdit( box, 3, 1613, -1, SJ_MOVER, nullptr, -2.0f, 0.0f, 0.0f )
		};
		e[2].continuous = true;
		REQUIRE( SJ_UpdateColliders( box.map, e, 3, 60, error ) );
		bool crushed = false;
		for ( int i = 0; i < 15; ++i )
		{
			e[2].origin[0] -= 3.0f;
			REQUIRE( SJ_StepColliders( box.map, &e[2], 1, 60, f, error ) );
			if ( f.numCrushes > 0 )
			{
				REQUIRE( f.crushes[0].squeezeForce > f.crushes[0].thresholdForce );
				crushed = true;
				break;
			}
		}
		REQUIRE( crushed );
		REQUIRE( SJ_FreeMap() );
	}

	// (C) 100 lb crate carried to a far horizontal+vertical target with maxForce = -1.0f
	//     must preserve vertical lift (FS1-6 gravity-priority 2*g*m clamp) and reach target.
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		auto r100 = MakeRigid( 100.0f, 12, 12, 12 );
		auto e = MakeEdit( box, 1, 1621, -1, SJ_RIGID, &r100, 0.0f, 0.0f, 0.0f );
		REQUIRE( SJ_UpdateColliders( box.map, &e, 1, 60, error ) );

		sjCarryDrive_t drive{};
		drive.rigidSerial = e.serial;
		drive.targetPos[0] = 96.0f;
		drive.targetPos[1] = 0.0f;
		drive.targetPos[2] = 48.0f;
		drive.carrierMass = 100.0f;
		drive.strengthMod = 1.0f;
		drive.maxForce = -1.0f;
		drive.maxSpin = 12.0f;
		drive.damping = 0.5f;
		drive.active = true;
		REQUIRE( SJ_SetCarryDrive( box.map, drive ) );

		sjRigidPose_t lifted{};
		for ( int i = 0; i < 90; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			const auto* p = FindPose( f, e.serial );
			REQUIRE( p && !p->sleeping );
			lifted = *p;
		}
		REQUIRE( lifted.origin[2] > 42.0f );
		REQUIRE( std::abs( lifted.origin[0] - 96.0f ) < 4.0f );
		REQUIRE( std::abs( lifted.origin[2] - 48.0f ) < 4.0f );
		SJ_ClearCarryDrive( box.map, e.serial );
		REQUIRE( SJ_FreeMap() );
	}

	// (D) Stationary SJ_PROXY platform lets a resting crate sleep without moverFrameSleepOk (FS1-1).
	{
		sjShapeRef_t box{};
		REQUIRE( LoadTestMap( threads, false, false, box ) );
		sjShapeRef_t platShape{};
		REQUIRE( SJ_TraceCollider( box.map, MakeBox( 32, 32, 4 ), platShape, error ) );

		auto rCrate = MakeRigid( 40.0f, 12, 12, 12 );
		rCrate.moverFrameSleepOk = false;
		sjColliderEdit_t e[] = {
			MakeEdit( platShape, 1, 1631, -1, SJ_PROXY, nullptr, 0.0f, 0.0f, 10.0f ),
			MakeEdit( box, 2, 1632, -1, SJ_RIGID, &rCrate, 0.0f, 0.0f, 20.0f )
		};
		REQUIRE( SJ_UpdateColliders( box.map, e, 2, 60, error ) );

		bool sleptOnProxy = false;
		for ( int i = 0; i < 240; ++i )
		{
			REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 60, f, error ) );
			bool asleep = false;
			if ( SJ_QueryRigidAsleep( e[1].serial, asleep ) && asleep )
			{
				sleptOnProxy = true;
				break;
			}
		}
		REQUIRE( sleptOnProxy );
		REQUIRE( SJ_FreeMap() );
	}

	return true;
}
}

int main()
{
	for ( int threads : { 1, 4 } )
	{
		if ( !TestPushMotor( threads ) ||
			 !TestStandingWeightSleepGuard( threads ) ||
			 !TestCarryServo( threads ) ||
			 !TestMoverCrush( threads ) ||
			 !TestWPAD9SleepEvents( threads ) ||
			 !TestSaveRestoreParity( threads ) ||
			 !TestWorldMeshMixedTolerance( threads ) ||
			 !TestRound2Regressions( threads ) ||
			 !TestNeonPhysicsImprovements( threads ) )
		{
			SJ_FreeMap();
			return 1;
		}
	}
	std::puts( "SJ23Tests passed, 1T/4T: PushMotor, StandingWeightSleepGuard, CarryServo, MoverCrush, WPAD9SleepEvents, SaveRestoreParity, WorldMeshMixedTolerance, Round2Regressions, NeonPhysicsImprovements" );
	return 0;
}
