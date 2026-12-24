#include "Replay.h"
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

namespace
{
using namespace JPH;
struct sjVector_t
{
	float x, y, z;
	Vec3 Value() const { return Vec3( x, y, z ); }
	Vec3 Meters() const { return SJ_METERS * Value(); }
};
struct sjShape_t { unsigned count; sjVector_t vertices[8]; };
struct sjBody_t
{
	unsigned shape, motion, flags, material;
	float kg;
	sjVector_t position;
	float rotation[4];
	sjVector_t linear, angular;
};
struct sjCommand_t { unsigned tick, op, logical, arg; sjVector_t a, b; };
struct sjMaterial_t { float stat, kinetic; };
template<typename T> struct sjView_t
{
	const T* data;
	size_t count;
	template<size_t N> constexpr sjView_t( const T ( &items )[N] ) : data( items ), count( N ) {}
};
struct sjScene_t
{
	const char* name;
	unsigned id, variant, duration, laws, warmup, measureAt;
	sjVector_t gravity;
	float maxRestitution;
	sjView_t<sjBody_t> bodies;
	sjView_t<sjShape_t> shapes;
	sjView_t<sjCommand_t> commands;
	sjView_t<sjMaterial_t> materials;
};
#include "LegacyScenes.inl"

enum { CREATE, DESTROY, VELOCITY, IMPULSE, WAKE, CHECKPOINT };

struct sjReplayWorld_t final : ContactListener
{
	const sjScene_t* source = nullptr;

	void Material( const Body& a, const Body& b, ContactSettings& settings ) const
	{
		const auto coefficient = [this]( const Body& body )
		{
			return source->materials.data[source->bodies.data[body.GetUserData()].material].stat;
		};
		settings.mCombinedStaticFriction = std::sqrt( coefficient( a ) * coefficient( b ) );
	}
	void OnContactAdded( const Body& a, const Body& b, const ContactManifold&, ContactSettings& s ) override { Material( a, b, s ); }
	void OnContactPersisted( const Body& a, const Body& b, const ContactManifold&, ContactSettings& s ) override { Material( a, b, s ); }

	idSJWorld world;
	std::vector<BodyID> ids;
	std::vector<RefConst<Shape>> shapes;

	bool Init( const idSJRuntime& runtime, const sjScene_t& scene )
	{
		if ( !world.Init( runtime ) ) return false;
		source = &scene;
		world.physics.SetContactListener( this );
		auto settings = world.physics.GetPhysicsSettings();
		settings.mSJSupportedDamping = ( scene.laws & 1U ) != 0;
		world.physics.SetPhysicsSettings( settings );
		world.physics.SetGravity( scene.gravity.Meters() );
		ids.resize( scene.bodies.count );
		for ( size_t i = 0; i < scene.shapes.count; ++i )
		{
			const sjShape_t& asset = scene.shapes.data[i];
			if ( asset.count == 8 )
			{
				const Vec3 half = asset.vertices[0].Meters().Abs();
				for ( const auto& v : asset.vertices )
				{
					if ( v.Meters().Abs() != half ) return false;
				}
				shapes.emplace_back( new BoxShape( half, SJ_RADIUS ) );
			}
			else if ( asset.count == 6 )
			{
				Vec3 vertices[6];
				for ( unsigned k = 0; k < 6; ++k ) vertices[k] = asset.vertices[k].Meters();
				ConvexHullShapeSettings hull( vertices, 6, SJ_RADIUS );
				auto built = hull.Create();
				if ( built.HasError() ) return false;
				shapes.push_back( built.Get() );
			}
			else return false;
		}
		return true;
	}

	bool Topology( const sjScene_t& scene, const sjCommand_t& c )
	{
		if ( c.logical >= ids.size() ) return false;
		BodyID& id = ids[c.logical];
		BodyInterface& bodies = world.physics.GetBodyInterface();
		if ( c.op == DESTROY )
		{
			if ( id.IsInvalid() ) return false;
			bodies.RemoveBody( id );
			bodies.DestroyBody( id );
			id = BodyID();
			return true;
		}
		const sjBody_t& d = scene.bodies.data[c.logical];
		if ( !id.IsInvalid() || d.shape >= shapes.size() || d.material >= scene.materials.count ||
			d.flags || ( d.motion != 0 && d.motion != 2 ) ) return false;
		const bool moving = d.motion == 2;
		const auto& q = d.rotation;
		BodyCreationSettings settings( shapes[d.shape], d.position.Meters(), Quat( q[0], q[1], q[2], q[3] ).Normalized(),
			moving ? EMotionType::Dynamic : EMotionType::Static, moving ? SJ_MOVING : SJ_STATIC );
		SJ_ApplyBodySettings( settings );
		settings.mUserData = c.logical;
		settings.mRestitution = scene.maxRestitution;
		settings.mFriction = scene.materials.data[d.material].kinetic;
		settings.mAllowSleeping = ( scene.laws & 2U ) != 0;
		if ( moving )
		{
			if ( !( d.kg > 0.0f ) ) return false;
			settings.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
			settings.mMassPropertiesOverride.mMass = d.kg;
			settings.mLinearVelocity = d.linear.Meters();
			settings.mAngularVelocity = d.angular.Value();
		}
		id = bodies.CreateAndAddBody( settings, moving ? EActivation::Activate : EActivation::DontActivate );
		return !id.IsInvalid();
	}
};

// The recorder saves states, not creation order or the input schedule. Rebuild
// the exact body topology in a second world, including deleted slots, before
// restoring. The command cursor and queued impulse belong to the harness.
bool Restore( const idSJRuntime& runtime, std::unique_ptr<sjReplayWorld_t>& active, const sjScene_t& scene, unsigned& cursor, std::vector<unsigned>& pending, sjRun_t& run )
{
	StateRecorderImpl saved;
	// The command stream is immutable. Store indices into it instead of
	// copying platform-dependent structures into the checkpoint.
	saved.Write( cursor );
	const uint32_t queued = static_cast<uint32_t>( pending.size() );
	saved.Write( queued );
	for ( unsigned index : pending ) saved.Write( index );
	active->world.physics.SaveState( saved );
	if ( saved.IsFailed() || !saved.GetDataSize() ) return false;
	run.snapshotBytes += static_cast<unsigned>( saved.GetDataSize() );
	pending.clear();
	cursor = 0;
	saved.Rewind();
	uint32_t n = 0;
	saved.Read( cursor );
	saved.Read( n );
	if ( saved.IsFailed() || cursor > scene.commands.count || n > cursor ) return false;
	for ( uint32_t k = 0; k < n; ++k )
	{
		uint32_t index = 0;
		saved.Read( index );
		if ( saved.IsFailed() || index >= cursor || scene.commands.data[index].op != IMPULSE ) return false;
		pending.push_back( index );
	}
	auto next = std::make_unique<sjReplayWorld_t>();
	if ( !next->Init( runtime, scene ) ) return false;
	for ( unsigned k = 0; k < cursor; ++k )
	{
		const auto& c = scene.commands.data[k];
		if ( ( c.op == CREATE || c.op == DESTROY ) && !next->Topology( scene, c ) ) return false;
	}
	if ( next->ids != active->ids ) return false;
	if ( !next->world.physics.RestoreState( saved ) || saved.IsFailed() ) return false;
	active.swap( next );
	return true;
}

// Inspect after Update, in logical ID order. Hash explicit components only,
// never SIMD padding, addresses, broadphase traversal or callback order.
bool Sample( sjReplayWorld_t& state, const sjScene_t& scene, sjRun_t& run )
{
	uint64_t hash = 14695981039346656037ULL;
	const auto append = [&]( uint32_t word )
	{
		if ( scene.id == 12 ) run.continuation.push_back( word );
		hash = ( hash ^ word ) * 1099511628211ULL;
	};
	const auto& bodies = state.world.physics.GetBodyInterface();
	run.awake = 0;
	for ( size_t j = 0; j < state.ids.size(); ++j )
	{
		const BodyID id = state.ids[j];
		append( id.GetIndexAndSequenceNumber() );
		if ( id.IsInvalid() || !scene.bodies.data[j].motion ) continue;
		RVec3 p;
		Quat q;
		Vec3 v, w;
		bodies.GetPositionAndRotation( id, p, q );
		bodies.GetLinearAndAngularVelocity( id, v, w );
		const bool awake = bodies.IsActive( id );
		run.awake += awake;
		append( awake );
		for ( float value : { p.GetX(), p.GetY(), p.GetZ(), q.GetX(), q.GetY(), q.GetZ(), q.GetW(),
			v.GetX(), v.GetY(), v.GetZ(), w.GetX(), w.GetY(), w.GetZ() } )
		{
			if ( !std::isfinite( value ) ) return false;
			uint32_t bits;
			memcpy( &bits, &value, sizeof( bits ) );
			append( bits );
		}
		run.maxMotion = std::max( run.maxMotion, v.Length() );
	}
	// A matching pose alone cannot detect nondeterministic event ordering
	// or stale wake impulses. Include every public event field in the comparison.
	auto& events = state.world.physics.GetSJEvents();
	if ( !std::is_sorted( events.begin(), events.end() ) ) return false;
	append( state.world.physics.GetSJArchiveSize() );
	append( uint32_t( events.size() ) );
	for ( const auto& e : events )
	{
		append( e.mPair.GetBody1ID().GetIndexAndSequenceNumber() );
		append( e.mPair.GetBody2ID().GetIndexAndSequenceNumber() );
		append( e.mPair.GetSubShapeID1().GetValue() );
		append( e.mPair.GetSubShapeID2().GetValue() );
		append( e.mPointIndex ); append( e.mStep ); append( e.mNew ); append( e.mMover );
		for ( float value : { e.mPoint.GetX(), e.mPoint.GetY(), e.mPoint.GetZ(),
			e.mNormal.GetX(), e.mNormal.GetY(), e.mNormal.GetZ(), e.mImpulse, e.mSignedWork, e.mSlip, e.mApproach } )
		{
			if ( !std::isfinite( value ) ) return false;
			uint32_t bits;
			memcpy( &bits, &value, sizeof( bits ) );
			append( bits );
		}
	}
	run.ticks.push_back( hash );
	return true;
}
}

unsigned SJ_SceneCount() { return static_cast<unsigned>( std::size( legacy ) ); }
const char* SJ_SceneName( unsigned index ) { return index < SJ_SceneCount() ? legacy[index].name : nullptr; }

bool SJ_Replay( idSJRuntime& runtime, unsigned index, bool restore, sjRun_t& run )
{
	if ( index >= SJ_SceneCount() || !runtime.Jobs() ) return false;
	idSJFloatScope fp;
	const auto& scene = legacy[index];
	auto state = std::make_unique<sjReplayWorld_t>();
	if ( !state->Init( runtime, scene ) ) return false;
	Vec3 slopeReference = Vec3::sZero();
	std::vector<double> times, idle, kick;
	const bool pile = scene.id == 102;
	const bool checkpoint = scene.id == 12;
	BodyID retired;
	times.reserve( scene.duration );
	run = {};
	run.ticks.reserve( scene.duration );
	std::vector<unsigned> pending;
	for ( unsigned tick = 0; tick < scene.duration; ++tick )
	{
		while ( run.commands < scene.commands.count && scene.commands.data[run.commands].tick == tick )
		{
			const auto& c = scene.commands.data[run.commands++];
			if ( c.logical >= state->ids.size() ) return false;
			const auto id = state->ids[c.logical];
			if ( c.op != CREATE && c.op != CHECKPOINT && id.IsInvalid() ) return false;
			switch ( c.op )
			{
			case CREATE:
			case DESTROY:
				if ( checkpoint && c.op == DESTROY && c.logical == 3 ) retired = id;
				if ( !state->Topology( scene, c ) ) return false;
				if ( checkpoint && c.op == CREATE && c.logical == 7 )
				{
					const BodyID replacement = state->ids[7];
					if ( retired.IsInvalid() || retired.GetIndex() != replacement.GetIndex() || retired == replacement ) return false;
				}
				break;
			case VELOCITY:
				state->world.physics.GetBodyInterface().SetLinearAndAngularVelocity( id, c.a.Meters(), c.b.Value() );
				++run.kicks;
				break;
			case IMPULSE:
				pending.push_back( run.commands - 1 );
				break;
			case WAKE:
				state->world.physics.GetBodyInterface().ActivateBody( id );
				break;
			case CHECKPOINT:
				++run.checkpoints;
				if ( c.arg == 1 && ( !pending.empty() || run.awake != 0 ) ) return false;
				if ( c.arg == 2 && ( pending.size() != 1 || scene.commands.data[pending[0]].logical != 2 ||
					state->world.physics.GetBodyInterface().GetLinearVelocity( state->ids[1] ).GetX() <= 300.0f * SJ_METERS ||
					state->world.physics.GetBodyInterface().IsActive( state->ids[2] ) ) ) return false;
				if ( restore && !Restore( runtime, state, scene, run.commands, pending, run ) ) return false;
				break;
			default:
				return false;
			}
		}
		for ( unsigned queued : pending )
		{
			const auto& c = scene.commands.data[queued];
			state->world.physics.GetBodyInterface().AddImpulse( state->ids[c.logical], c.b.Meters(), c.a.Meters() );
		}
		pending.clear();
		const bool active = state->world.physics.GetNumActiveBodies( EBodyType::RigidBody ) != 0;
		const auto begin = std::chrono::steady_clock::now();
		if ( !state->world.Step( runtime, 60 ) ) return false;
		const auto end = std::chrono::steady_clock::now();
		const double us = std::chrono::duration<double, std::micro>( end - begin ).count();
		if ( tick >= scene.measureAt )
		{
			if ( pile && tick >= 3060 ) kick.push_back( us );
			else if ( pile && tick >= 2460 )
			{
				idle.push_back( us );
				if ( active ) ++run.idleAwake;
			}
			else if ( !pile || tick < 660 )
			{
				times.push_back( us );
				run.activeSteps += active;
			}
		}
		if ( !Sample( *state, scene, run ) ) return false;
		if ( scene.id == 2 && !run.awake && !run.firstSleep ) run.firstSleep = tick + 1;
		if ( scene.id == 5 )
		{
			BodyInterface& bodies = state->world.physics.GetBodyInterface();
			const auto id = state->ids[1];
			const Vec3 p = bodies.GetPosition( id ) / SJ_METERS;
			run.distance = p.GetX();
			run.transverse = std::max( run.transverse, std::abs( p.GetY() ) );
			if ( !run.stop && std::abs( bodies.GetLinearVelocity( id ).GetX() ) < SJ_METERS )
			{
				run.stop = tick + 1;
				run.atStop = run.distance;
			}
			if ( run.stop ) run.creep = std::max( run.creep, std::abs( run.distance - run.atStop ) );
		}
		if ( scene.id == 4 && scene.variant == 0 && tick >= 59 )
		{
			const auto id = state->ids[1];
			const Vec3 pos = state->world.physics.GetBodyInterface().GetPosition( id );
			const auto& q = scene.bodies.data[0].rotation;
			const Vec3 tangent = Quat( q[0], q[1], q[2], q[3] ).Normalized() * Vec3::sAxisX();
			if ( tick == 59 ) slopeReference = pos;
			run.creep = std::max( run.creep, std::abs( tangent.Dot( pos - slopeReference ) ) / SJ_METERS );
		}
		if ( pile )
		{
			const auto& stats = state->world.physics.GetSJStats();
			run.split += stats.mSplit;
			run.fallback += stats.mFailed;
			if ( tick >= scene.measureAt && !run.awake && !run.firstSleep ) run.firstSleep = tick + 1;
		}
		if ( checkpoint && tick == 92 &&
			state->world.physics.GetBodyInterface().GetLinearVelocity( state->ids[2] ).GetY() <= 0.0f ) return false;
		if ( scene.id == 11 && scene.variant == 0 && tick + 1 >= scene.warmup && run.awake != 0 ) return false;
		if ( scene.id == 11 && scene.variant == 1 && tick >= scene.measureAt && run.ticks[tick] != run.ticks[tick - 1] ) return false;
	}
	if ( run.commands != scene.commands.count || times.empty() ) return false;
	const auto median = []( std::vector<double>& samples )
	{
		auto middle = samples.begin() + samples.size() / 2;
		std::nth_element( samples.begin(), middle, samples.end() );
		return *middle;
	};
	run.medianUs = median( times );
	if ( pile )
	{
		if ( times.size() != 600 || idle.size() != 600 || kick.size() != 600 ) return false;
		run.idleUs = median( idle );
		run.kickUs = median( kick );
	}
	return true;
}
