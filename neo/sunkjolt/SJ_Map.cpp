#include "SJ_Map.h"
#include "SJ_Colliders.h"
#include "SJ_Probe.h"
#include "SJ_Ragdoll.h"
#include "SJ_WorldMesh.h"

#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>

namespace
{
using namespace JPH;

BodyID AddWorld( idSJWorld& world, const Shape* shape )
{
	BodyCreationSettings ground( shape, RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, SJ_STATIC );
	SJ_ApplyBodySettings( ground );
	return world.physics.GetBodyInterface().CreateAndAddBody( ground, EActivation::DontActivate );
}

struct sjMap_t
{
	// Release all worlds and all shape refs before unregistering Jolt.
	std::unique_ptr<idSJRuntime> runtime;
	idSJWorldMesh mesh;
	idSJColliders entities;
	idSJWorld world;
	BodyID ground;
	sjMapStats_t stats{};

	~sjMap_t()
	{
		entities.SetFluidQueryCallback( world.physics, nullptr, nullptr );
		entities.ClearRagdolls( world.physics );
	}
};

// Only load, teardown and console diagnostics enter this lock. Probes share
// the process-wide factory and job system, never concurrent temp allocations.
std::mutex owner;
std::unique_ptr<sjMap_t> active;
unsigned generation = 0;

bool ValidPoint( const float v[3] )
{
	constexpr float limit = 65504.0f / SJ_METERS;
	return v && std::abs( v[0] ) <= limit && std::abs( v[1] ) <= limit && std::abs( v[2] ) <= limit;
}

RVec3 Position( const float v[3] )
{
	return RVec3( v[0], v[1], v[2] ) * SJ_METERS;
}
}

bool SJ_LoadMapEx( const sjMapInput_t& input, int concurrency, unsigned maxBodies, const char*& error, unsigned& polygon )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	polygon = ~0U;
	error = "previous map still active";
	if ( active ) return false;
	// Even a never-initialized PhysicsSystem frees its contact caches.
	// Register the allocator before constructing any world, including on
	// the first call in a fresh process with a rejected worker count.
	auto runtime = std::make_unique<idSJRuntime>();
	error = "Jolt startup";
	if ( !runtime->Init( concurrency, maxBodies ) ) return false;
	auto next = std::make_unique<sjMap_t>();
	next->runtime = std::move( runtime );
	if ( !next->mesh.Build( input, next->stats.mesh, next->runtime->Jobs() ) )
	{
		error = next->mesh.LastError();
		polygon = next->mesh.LastFailedPolygon();
		return false;
	}
	error = "physics world";
	if ( !next->world.Init( *next->runtime, maxBodies, true ) ) return false;
	if ( next->mesh.Shape() )
	{
		error = "static body";
		next->ground = AddWorld( next->world, next->mesh.Shape() );
		if ( next->ground.IsInvalid() ) return false;
	}
	next->entities.Attach( next->world, next->mesh );
	next->stats.generation = ++generation;
	next->stats.polygons = input.numPolygons;
	next->stats.maxBodies = next->world.physics.GetMaxBodies();
	next->stats.numBodies = next->world.physics.GetNumBodies();
	next->stats.concurrency = concurrency;
	active = std::move( next );
	error = nullptr;
	return true;
}

bool SJ_LoadMap( const sjMapInput_t& input, int concurrency, const char*& error, unsigned& polygon )
{
	return SJ_LoadMapEx( input, concurrency, 8192U, error, polygon );
}

bool SJ_FreeMap()
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( !active ) return true;
	active->entities.SetFluidQueryCallback( active->world.physics, nullptr, nullptr );
	active->entities.ClearRagdolls( active->world.physics );
	auto runtime = std::move( active->runtime );
	active.reset();
	return runtime->Shutdown();
}

bool SJ_MapStats( sjMapStats_t& out )
{
	std::lock_guard<std::mutex> guard( owner );
	if ( !active )
	{
		out = sjMapStats_t{};
		return false;
	}
	out = active->stats;
	out.numBodies = active->world.physics.GetNumBodies();
	return true;
}

bool SJ_MapRay( const float start[3], const float end[3], sjMapHit_t& out )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	out = {};
	if ( !active || active->ground.IsInvalid() || !ValidPoint( start ) || !ValidPoint( end ) ) return false;
	const RRayCast ray( Position( start ), Position( end ) - Position( start ) );
	if ( ray.mDirection.LengthSq() == 0.0f ) return false;
	ClosestHitCollisionCollector<CastRayCollector> result;
	RayCastSettings settings;
	settings.mBackFaceModeTriangles = EBackFaceMode::IgnoreBackFaces;
	struct groundFilter_t final : BodyFilter
	{
		BodyID ground;
		bool ShouldCollide( const BodyID& id ) const override { return id == ground; }
	} filter;
	filter.ground = active->ground;
	active->world.physics.GetNarrowPhaseQuery().CastRay( ray, settings, result, {}, {}, filter );
	if ( !result.HadHit() || result.mHit.mBodyID != active->ground ) return false;
	const auto* p = active->mesh.Source( result.mHit.mSubShapeID2 );
	if ( !p ) return false;
	// World model zero is an unwrapped mesh at identity. Use the actual
	// decoded surface normal so the diagnostic can detect a flipped face.
	const auto point = ray.GetPointOnRay( result.mHit.mFraction );
	const auto normal = active->mesh.Shape()->GetSurfaceNormal( result.mHit.mSubShapeID2, point );
	for ( int i = 0; i < 3; ++i )
	{
		out.point[i] = point[i] / SJ_METERS;
		out.normal[i] = normal[i];
	}
	out.polygonID = p->polygonID;
	out.materialID = p->materialID;
	out.contents = p->contents;
	return true;
}

bool SJ_MapDrop( const float start[3], sjMapDrop_t& out )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	out = {};
	if ( !active || !active->mesh.Shape() || !ValidPoint( start ) ) return false;
	// Share the cooked shape, not body IDs, contacts, sleep state or timers.
	auto& runtime = *active->runtime;
	idSJWorld test;
	if ( !test.Init( runtime ) || AddWorld( test, active->mesh.Shape() ).IsInvalid() ) return false;
	auto& bodies = test.physics.GetBodyInterface();
	BodyCreationSettings crate( new BoxShape( Vec3::sReplicate( 4.0f * SJ_METERS ), SJ_RADIUS ),
		Position( start ), Quat::sIdentity(), EMotionType::Dynamic, SJ_MOVING );
	SJ_ApplyBodySettings( crate );
	const BodyID box = bodies.CreateAndAddBody( crate, EActivation::Activate );
	if ( box.IsInvalid() ) return false;
	for ( int frame = 0; frame < 180; ++frame )
	{
		if ( !test.Step( runtime, 60 ) ) return false;
		for ( const auto& hit : test.physics.GetSJEvents() )
			if ( hit.mApproach > 1.0f && hit.mImpulse > 0 ) out.landed = true;
	}
	out.height = bodies.GetPosition( box ).GetZ() / SJ_METERS;
	out.sleeping = !bodies.IsActive( box );
	if ( !out.landed || !out.sleeping ) return false;

	constexpr int samples = 2048;
	const auto begin = std::chrono::steady_clock::now();
	for ( int i = 0; i < samples; ++i )
		if ( !test.Step( runtime, 60 ) ) return false;
	out.idleMicros = std::chrono::duration<double, std::micro>( std::chrono::steady_clock::now() - begin ).count() / samples;
	return !bodies.IsActive( box ) && out.height == bodies.GetPosition( box ).GetZ() / SJ_METERS;
}

bool SJ_RunProbe( sjProbe_t& out )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	idSJRuntime local;
	out = {};
	out.stage = "startup";
	if ( !active && !local.Init( 4 ) ) return false;
	auto& runtime = active ? *active->runtime : local;
	if ( !SJ_ProbeWorld( runtime, out ) ) return false;
	out.stage = "shutdown";
	if ( !active && !local.Shutdown() ) return false;
	out.workers = active ? runtime.WorkersStarted() : runtime.WorkersExited();
	out.stage = "landing";
	return out.sleeping && out.heightUnits >= 15.9f && out.heightUnits <= 16.1f;
}

bool SJ_TraceCollider( unsigned map, const sjTraceInput_t& input, sjShapeRef_t& shape, const char*& error )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	shape = { map, 0 };
	error = "stale collider map";
	return active && active->stats.generation == map && active->entities.Trace( input, shape.index, error );
}

bool SJ_ModelCollider( unsigned map, const sjMapInput_t& input, sjShapeRef_t& shape, const char*& error )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	shape = { map, 0 };
	error = "stale collider map";
	return active && active->stats.generation == map &&
		active->entities.Model( input, active->runtime->Jobs(), shape.index, error );
}

bool SJ_CompoundCollider( unsigned map, const sjCompoundPart_t* parts, unsigned numParts, sjShapeRef_t& shape, const char*& error )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	shape = { map, 0 };
	error = "stale collider map";
	return active && active->stats.generation == map &&
		active->entities.Compound( map, parts, numParts, shape.index, error );
}

sjUpdateResult_t SJ_UpdateColliders( unsigned map, const sjColliderEdit_t* edits, unsigned count, float hz, const char*& error )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	error = "stale collider map";
	if ( !active || active->stats.generation != map ) return { sjUpdateResult_t::Rejected };
	return active->entities.StepWithRagdolls( active->world, *active->runtime, map, edits, count, hz, error );
}

bool SJ_CanSimulate( sjShapeRef_t shape, const sjRigidInput_t* mass )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == shape.map && active->entities.CanSimulate( shape.index, mass );
}

sjUpdateResult_t SJ_StepColliders( unsigned map, const sjColliderEdit_t* edits, unsigned count, float hz, sjRigidFrame_t& frame, const char*& error )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	frame = {};
	error = "stale collider map";
	if ( !active || active->stats.generation != map ) return { sjUpdateResult_t::Rejected };
	return active->entities.StepWithRagdolls( active->world, *active->runtime, map, edits, count, hz, error, &frame );
}

bool SJ_ColliderRay( const float start[3], const float end[3], const sjColliderQuery_t& query, sjColliderHit_t& hit )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	hit = {};
	return active && active->entities.Ray( active->world, start, end, query, hit );
}

bool SJ_ColliderStats( sjColliderStats_t& stats )
{
	std::lock_guard<std::mutex> guard( owner );
	stats = active ? active->entities.Stats() : sjColliderStats_t{};
	return active != nullptr;
}

bool SJ_QueryRigidAsleep( std::uint64_t serial, bool& asleep )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->entities.QueryRigidAsleep( active->world.physics, serial, asleep );
}

std::uint64_t SJ_GetSleepEventsDropped()
{
	std::lock_guard<std::mutex> guard( owner );
	return active ? active->entities.SleepEventsDropped() : 0;
}

void SJ_TestAdvanceSleepEventsDropped( std::uint64_t delta )
{
	std::lock_guard<std::mutex> guard( owner );
	if ( active ) active->entities.TestAdvanceSleepEventsDropped( delta );
}

bool SJ_QueueActorPush( unsigned map, const sjActorPush_t& push )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map && active->entities.QueueActorPush( push );
}

bool SJ_QueueActorWeight( unsigned map, const sjActorWeight_t& weight )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map && active->entities.QueueActorWeight( weight );
}

void SJ_ClearActorActions( unsigned map )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( active && active->stats.generation == map )
	{
		active->entities.ClearActorActions();
	}
}

bool SJ_SetCarryDrive( unsigned map, const sjCarryDrive_t& drive )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map && active->entities.SetCarryDrive( active->world.physics, drive );
}

void SJ_ClearCarryDrive( unsigned map, std::uint64_t rigidSerial )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( active && active->stats.generation == map )
	{
		active->entities.ClearCarryDrive( active->world.physics, rigidSerial );
	}
}

bool SJ_CanLiftRigid( std::uint64_t rigidSerial, float carrierMass, float strengthMod )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->entities.CanLiftRigid( rigidSerial, carrierMass, strengthMod );
}

bool SJ_SaveStateBlob( unsigned map, std::uint8_t* buffer, std::size_t capacity, std::size_t& outSize )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	outSize = 0;
	return active && active->stats.generation == map &&
		active->entities.SaveStateBlob( active->world.physics, buffer, capacity, outSize );
}

bool SJ_SaveStateBlobStream( unsigned map, void ( *sink )( const void* data, std::size_t size, void* user ), void* user )
{
	if ( sink == nullptr ) return false;
	std::vector<std::uint8_t> blob;
	{
		std::lock_guard<std::mutex> guard( owner );
		idSJFloatScope fp;
		if ( !active || active->stats.generation != map ||
			 !active->entities.BuildStateBlob( active->world.physics, blob ) )
		{
			return false;
		}
	}
	// Invoke caller sink outside the non-recursive owner mutex so errors/callbacks never deadlock.
	sink( blob.empty() ? nullptr : blob.data(), blob.size(), user );
	return true;
}

bool SJ_RestoreStateBlob( unsigned map, const std::uint8_t* data, std::size_t size, const char*& error )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	error = "stale collider map";
	return active && active->stats.generation == map &&
		active->entities.RestoreStateBlob( active->world.physics, active->ground, data, size, error );
}

bool SJ_RegisterRagdollDef( unsigned map, const sjRagdollDef_t& def, unsigned& outDefIndex, const char*& error )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	outDefIndex = 0;
	error = "stale collider map";
	if ( !active || active->stats.generation != map ) return false;
	return active->entities.Ragdolls().RegisterDef( active->entities, map, def, outDefIndex, error );
}

bool SJ_CreateRagdoll( unsigned map, const sjRagdollCreate_t& create, unsigned& outHandle, const char*& error )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	outHandle = 0;
	error = "stale collider map";
	if ( !active || active->stats.generation != map ) return false;
	return active->entities.Ragdolls().Create( active->world.physics, create, outHandle, error );
}

void SJ_DestroyRagdoll( unsigned map, unsigned handle )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( active && active->stats.generation == map )
	{
		active->entities.Ragdolls().Destroy( active->world.physics, active->entities, handle );
	}
}

bool SJ_SetRagdollPose( unsigned map, unsigned handle, const sjRagdollPartPose_t* poses, unsigned numParts, bool wake )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map &&
		active->entities.Ragdolls().SetPose( active->world.physics, active->entities, handle, poses, numParts, wake );
}

bool SJ_QueueRagdollImpulse( unsigned map, unsigned handle, const sjRagdollImpulse_t& impulse )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map &&
		active->entities.Ragdolls().QueueImpulse( active->world.physics, handle, impulse );
}

bool SJ_WakeRagdoll( unsigned map, unsigned handle )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map &&
		active->entities.Ragdolls().Wake( active->world.physics, handle );
}

bool SJ_PutRagdollToRest( unsigned map, unsigned handle )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map &&
		active->entities.Ragdolls().PutToRest( active->world.physics, handle );
}

bool SJ_SetRagdollImpactEnabled( unsigned map, unsigned handle, bool enabled )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map &&
		active->entities.Ragdolls().SetImpactEnabled( handle, enabled );
}

bool SJ_QueryRagdollFrame( unsigned map, sjRagdollFrame_t& outFrame )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	outFrame = {};
	if ( !active || active->stats.generation != map ) return false;
	active->entities.Ragdolls().QueryFrame( active->world.physics, active->entities, active->entities.Ground(), outFrame );
	return true;
}

unsigned SJ_GetActiveRagdollCount( unsigned map )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( !active || active->stats.generation != map ) return 0u;
	return active->entities.Ragdolls().ActiveCount( active->world.physics );
}

bool SJ_SetRagdollMasks( unsigned map, unsigned handle, unsigned clipMask, unsigned contents )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map &&
		active->entities.Ragdolls().SetMasks( active->world.physics, active->entities, handle, clipMask, contents );
}

bool SJ_SetRagdollVelocity( unsigned map, unsigned handle, int partIdx, const float linear[3], const float angular[3], bool setLinear, bool setAngular )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map &&
		active->entities.Ragdolls().SetVelocity( active->world.physics, handle, partIdx, linear, angular, setLinear, setAngular );
}

bool SJ_SetRagdollGravityFactor( unsigned map, unsigned handle, float gravityFactor )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map &&
		active->entities.Ragdolls().SetGravityFactor( active->world.physics, handle, gravityFactor );
}

bool SJ_SetRagdollHeld( unsigned map, unsigned handle, bool held )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	return active && active->stats.generation == map &&
		active->entities.Ragdolls().SetHeld( active->world.physics, handle, held );
}

void SJ_SetRagdollDefaultGravity( unsigned map, const float gravity[3] )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( active && active->stats.generation == map && gravity )
	{
		active->entities.SetDefaultGravity( active->world.physics, gravity );
	}
}

void SJ_SetRagdollSettleTime( unsigned map, float settleTimeSec )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( !active || active->stats.generation != map ) return;
	const float clamped = std::isfinite( settleTimeSec ) ? std::clamp( settleTimeSec, 0.5f, 30.0f ) : 5.0f;
	auto settings = active->world.physics.GetPhysicsSettings();
	if ( settings.mSJRagdollSettleTime != clamped )
	{
		settings.mSJRagdollSettleTime = clamped;
		active->world.physics.SetPhysicsSettings( settings );
	}
}

void SJ_SetFluidQueryCallback( unsigned map, sjFluidQueryFn_t fn, void* user )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( active && active->stats.generation == map )
	{
		active->entities.SetFluidQueryCallback( active->world.physics, fn, user );
	}
}

void SJ_SetFluidQueryStamp( unsigned map, std::uint64_t stamp )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( active && active->stats.generation == map )
	{
		active->entities.SetFluidQueryStamp( stamp );
	}
}

void SJ_SeedFluidSleepState( unsigned map )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( active && active->stats.generation == map )
	{
		active->entities.SeedFluidSleepState( active->world.physics );
	}
}

bool SJ_GetRagdollDefPartMasses( unsigned map, unsigned defIndex, float* outMassesLb, unsigned maxParts, unsigned& outCount )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	outCount = 0;
	if ( !active || active->stats.generation != map ) return false;
	return active->entities.Ragdolls().GetDefPartMasses( defIndex, outMassesLb, maxParts, outCount );
}

bool SJ_SetRagdollPartMass( unsigned map, unsigned handle, int partIdx, float massLb )
{
	std::lock_guard<std::mutex> guard( owner );
	idSJFloatScope fp;
	if ( !active || active->stats.generation != map ) return false;
	return active->entities.Ragdolls().SetPartMass( active->world.physics, handle, partIdx, massLb );
}
