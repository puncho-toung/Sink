#include "../SJ_Colliders.h"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

namespace
{
using namespace JPH;
#define REQUIRE( x ) do { if ( !( x ) ) { fprintf( stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #x ); return false; } } while ( false )

sjTraceInput_t Box()
{
	return { 1, 8, 12, 6, true,
		{ { -4, -3, 0 }, { 4, -3, 0 }, { 4, 3, 0 }, { -4, 3, 0 },
		  { -4, -3, 4 }, { 4, -3, 4 }, { 4, 3, 4 }, { -4, 3, 4 } },
		{ {}, { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
		  { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } },
		{ { { 0, 0, -1 }, 4, { -4, -3, -2, -1 } }, { { 0, 0, 1 }, 4, { 5, 6, 7, 8 } },
		  { { 0, -1, 0 }, 4, { 1, 10, -5, -9 } }, { { 1, 0, 0 }, 4, { 2, 11, -6, -10 } },
		  { { 0, 1, 0 }, 4, { 3, 12, -7, -11 } }, { { -1, 0, 0 }, 4, { 4, 9, -8, -12 } } } };
}

sjColliderEdit_t Place( sjShapeRef_t shape, unsigned slot, sjMotion_t motion )
{
	sjColliderEdit_t e{};
	e.serial = 0x100000000ULL + slot;
	e.slot = slot;
	e.spawn = 0x10000 + slot;
	e.contents = 1;
	e.clipId = -7;
	e.material = 137;
	e.motion = motion;
	e.shape = shape;
	e.axis[0][0] = e.axis[1][1] = e.axis[2][2] = 1;
	return e;
}

const float top[] = { 1, .5f, 32 }, bottom[] = { 1, .5f, -32 };

bool Start( int concurrency, unsigned& map )
{
	const sjMapVertex_t v[] = { { -32, -32, -12 }, { 32, -32, -12 }, { 32, 32, -12 }, { -32, 32, -12 } };
	const unsigned indices[] = { 0, 1, 2, 3 };
	const sjMapPolygon_t floor{ 0, 4, 93, 1, 123, { 0, 0, 1 } };
	const char* error;
	unsigned failed;
	REQUIRE( SJ_LoadMap( { v, indices, &floor, 4, 4, 1 }, concurrency, error, failed ) && !error );
	sjMapStats_t stats;
	REQUIRE( SJ_MapStats( stats ) && stats.generation && stats.concurrency == concurrency );
	map = stats.generation;
	return true;
}

bool Registry( int concurrency )
{
	unsigned map;
	REQUIRE( Start( concurrency, map ) );
	const char* error;
	sjShapeRef_t a, b, copy;
	REQUIRE( SJ_TraceCollider( map, Box(), a, error ) && !error && a.map == map && a.index );
	auto in = Box();
	in.edges[0][0] = in.faces[1].edges[15] = 999;
	in.vertices[31].xyz[2] = std::numeric_limits<float>::quiet_NaN();
	REQUIRE( SJ_TraceCollider( map, in, copy, error ) && copy.index == a.index );
	in.faces[1].edges[1] = 0;
	REQUIRE( !SJ_TraceCollider( map, in, copy, error ) && error && !copy.index );
	in = Box();
	for ( int i = 4; i < 8; ++i ) in.vertices[i].xyz[2] = 2;
	REQUIRE( SJ_TraceCollider( map, in, b, error ) && b.index != a.index );
	REQUIRE( SJ_ModelCollider( map, {}, copy, error ) && !copy.index && !error );
	sjColliderStats_t stats;
	REQUIRE( SJ_ColliderStats( stats ) && stats.shapes == 2 && stats.reused == 1 );

	sjColliderEdit_t rows[] = { Place( a, 0, SJ_PROXY ), Place( b, 7, SJ_FIXED ) };
	auto& front = rows[0];
	auto& rear = rows[1];
	front.origin[2] = 8;
	front.group = -3;
	front.owner = 0x20004;
	front.contents = 0x20;
	REQUIRE( SJ_UpdateColliders( map, rows, 2, 60, error ) && !error );
	sjColliderHit_t hit;
	sjColliderQuery_t q{ 0x21, 0, 0, 0, 0 };
	auto ray = [&]() { return SJ_ColliderRay( top, bottom, q, hit ); };
	REQUIRE( ray() && hit.serial == front.serial && hit.spawn == front.spawn && hit.map == map && hit.slot == 0 && hit.clipId == -7 );
	REQUIRE( hit.hit.polygonID == 1 && hit.hit.contents == 0x20 && hit.hit.materialID == 137 && hit.hit.normal[2] > .999f );
	REQUIRE( std::abs( hit.hit.point[2] - 12 ) < .001f );
	sjMapHit_t floor;
	REQUIRE( SJ_MapRay( top, bottom, floor ) && floor.polygonID == 93 && std::abs( floor.point[2] + 12 ) < .001f );
	q.mask = 1;
	REQUIRE( ray() && hit.serial == rear.serial && std::abs( hit.hit.point[2] - 2 ) < .001f );
	q.mask = 0x21;
	q.group = -3;
	REQUIRE( ray() && hit.serial == rear.serial );
	q.group = 3;
	REQUIRE( ray() && hit.serial == front.serial );
	q.group = 0;
	for ( unsigned excluded : { front.owner, front.spawn } )
	{
		q.pass = excluded;
		REQUIRE( ray() && hit.serial == rear.serial );
		q.pass = 0;
		q.passOwner = excluded;
		REQUIRE( ray() && hit.serial == front.serial );
		q.pass = 0x30009;
		REQUIRE( ray() && hit.serial == rear.serial );
		q.passOwner = 0;
	}
	q.pass = front.spawn + 0x10000;
	REQUIRE( ray() && hit.serial == front.serial );
	q.pass = 0;
	q.only = rear.serial;
	REQUIRE( ray() && hit.serial == rear.serial );
	q.mask = 0x20;
	REQUIRE( !ray() && !hit.serial );
	q = {};
	REQUIRE( !ray() );
	q.mask = ~0U;
	REQUIRE( !SJ_ColliderRay( top, top, q, hit ) && !SJ_ColliderRay( nullptr, top, q, hit ) );

	// No partial withdrawal or metadata change if a later edit is invalid.
	auto drop = front;
	drop.shape.index = 0;
	auto rejected = [&]( sjColliderEdit_t bad )
	{
		const sjColliderEdit_t batch[] = { drop, bad };
		return !SJ_UpdateColliders( map, batch, 2, 60, error ) && error && ray() && hit.serial == front.serial;
	};
	auto bad = rear;
	bad.shape = a;
	REQUIRE( rejected( bad ) );
	bad = rear; ++bad.spawn;
	REQUIRE( rejected( bad ) );
	bad = rear; bad.serial -= SJ_CLIP_SLOTS;
	REQUIRE( rejected( bad ) );
	bad = rear; ++bad.shape.map;
	REQUIRE( rejected( bad ) );
	bad = rear; bad.axis[2][2] = -1;
	REQUIRE( rejected( bad ) );
	bad = rear; bad.origin[0] = std::numeric_limits<float>::infinity();
	REQUIRE( rejected( bad ) );
	bad = rear; bad.slot = 65536;
	REQUIRE( rejected( bad ) && rejected( front ) );
	REQUIRE( !SJ_UpdateColliders( map, nullptr, 1, 60, error ) && !SJ_UpdateColliders( map, rows, 2, 0, error ) );
	REQUIRE( SJ_ColliderStats( stats ) && stats.created == 2 && !stats.destroyed && !stats.steps );

	front.material = 75;
	front.clipId = -9;
	front.origin[2] = 10;
	front.continuous = true;
	REQUIRE( SJ_UpdateColliders( map, &front, 1, 60, error ) && ray() && hit.hit.materialID == 75 && hit.clipId == -9 );
	REQUIRE( SJ_ColliderStats( stats ) && stats.snaps == 1 && !stats.steps && stats.proxies == 1 && stats.fixed == 1 );
	front.shape = b;
	front.serial += SJ_CLIP_SLOTS;
	REQUIRE( SJ_UpdateColliders( map, &front, 1, 60, error ) && ray() && std::abs( hit.hit.point[2] - 12 ) < .001f );
	REQUIRE( !SJ_UpdateColliders( map, &drop, 1, 60, error ) && ray() && hit.serial == front.serial );
	front.motion = SJ_FIXED;
	REQUIRE( SJ_UpdateColliders( map, &front, 1, 60, error ) );
	REQUIRE( SJ_ColliderStats( stats ) && stats.fixed == 2 && !stats.proxies && stats.created == 4 && stats.destroyed == 2 );
	front.shape.index = 0;
	REQUIRE( SJ_UpdateColliders( map, &front, 1, 60, error ) && ray() && hit.serial == rear.serial );
	front.shape = a;
	const auto staleShape = SJ_UpdateColliders( map, &front, 1, 60, error );
	REQUIRE( staleShape.status == sjUpdateResult_t::Rejected && staleShape.slot == front.slot );
	front.shape = b;
	++front.spawn;
	REQUIRE( !SJ_UpdateColliders( map, &front, 1, 60, error ) && ray() && hit.serial == rear.serial );
	--front.spawn;
	front.origin[2] = 0;
	front.contents = rear.contents;
	front.serial = rear.serial;
	REQUIRE( !SJ_UpdateColliders( map, &front, 1, 60, error ) );
	front.serial = rear.serial - rear.slot;
	front.serial += 2 * SJ_CLIP_SLOTS;
	REQUIRE( SJ_UpdateColliders( map, &front, 1, 60, error ) && ray() && hit.serial == rear.serial );
	REQUIRE( SJ_FreeMap() && !ray() && !SJ_ColliderStats( stats ) && !stats.shapes );
	REQUIRE( !SJ_UpdateColliders( map, rows, 2, 60, error ) && error );
	unsigned next;
	REQUIRE( Start( concurrency, next ) && next != map );
	REQUIRE( !SJ_TraceCollider( map, Box(), copy, error ) && error && !copy.index );
	REQUIRE( SJ_TraceCollider( next, Box(), copy, error ) && copy.index == a.index );
	auto stale = Place( a, 0, SJ_FIXED );
	REQUIRE( !SJ_UpdateColliders( next, &stale, 1, 60, error ) && !ray() );
	REQUIRE( SJ_FreeMap() );
	return true;
}

bool Models( int concurrency )
{
	unsigned map;
	REQUIRE( Start( concurrency, map ) );
	const sjMapVertex_t v[] = { { -8, -8, 2 }, { 8, -8, 2 }, { 8, 8, 2 }, { -8, 8, 2 },
		{ -8, -8, 0 }, { 8, -8, 0 }, { 8, 8, 0 }, { -8, 8, 0 } };
	const unsigned indices[] = { 0, 1, 2, 3, 4, 5, 6, 7 };
	const sjMapPolygon_t p[] = { { 0, 4, 41, 0x20, 78, { 0, 0, 1 } }, { 4, 4, 47, 1, 91, { 0, 0, 1 } } };
	sjShapeRef_t shape;
	const char* error;
	REQUIRE( SJ_ModelCollider( map, { v, indices, p, 8, 8, 2 }, shape, error ) && shape.index );
	auto e = Place( shape, 10, SJ_MOVER );
	e.contents = 0x21;
	e.origin[2] = 6;
	REQUIRE( SJ_UpdateColliders( map, &e, 1, 60, error ) );
	sjColliderHit_t hit;
	sjColliderQuery_t q{ 1, 0, 0, 0, 0 };
	auto ray = [&]() { return SJ_ColliderRay( top, bottom, q, hit ); };
	// A front polygon filtered by its own contents cannot hide a valid hit
	// farther away on the same mesh. The clip gate is independent.
	REQUIRE( ray() && hit.hit.polygonID == 47 && hit.hit.materialID == 91 && hit.hit.contents == 1 );
	REQUIRE( std::abs( hit.hit.point[2] - 6 ) < .001f );
	q.mask = 0x20;
	REQUIRE( ray() && hit.hit.polygonID == 41 && hit.hit.materialID == 78 );
	e.contents = 1;
	REQUIRE( SJ_UpdateColliders( map, &e, 1, 60, error ) && !ray() );
	q.mask = 0x21;
	REQUIRE( ray() && hit.hit.polygonID == 41 );
	REQUIRE( !SJ_ColliderRay( bottom, top, q, hit ) );
	e.continuous = true;
	e.origin[2] = 8;
	REQUIRE( SJ_UpdateColliders( map, &e, 1, 60, error ) && ray() && std::abs( hit.hit.point[2] - 10 ) < .001f );
	REQUIRE( SJ_FreeMap() );
	return true;
}

bool Population( int concurrency )
{
	unsigned map;
	REQUIRE( Start( concurrency, map ) );
	const char* error;
	sjShapeRef_t shape;
	REQUIRE( SJ_TraceCollider( map, Box(), shape, error ) );
	std::vector<sjColliderEdit_t> batch;
	for ( unsigned i = 0; i < 300; ++i )
	{
		auto e = Place( shape, i, i < 10 ? SJ_MOVER : SJ_FIXED );
		e.origin[0] = 16.0f * i;
		e.continuous = true;
		batch.push_back( e );
	}
	REQUIRE( SJ_UpdateColliders( map, batch.data(), 300, 60, error ) );
	sjColliderStats_t stats;
	REQUIRE( SJ_ColliderStats( stats ) && stats.fixed == 290 && stats.movers == 10 && stats.created == 300 && !stats.steps );
	for ( int i = 0; i < 10; ++i ) batch[i].origin[2] += 2;
	REQUIRE( SJ_UpdateColliders( map, batch.data(), 10, 60, error ) );
	REQUIRE( SJ_UpdateColliders( map, batch.data(), 10, 60, error ) );
	REQUIRE( SJ_UpdateColliders( map, nullptr, 0, 60, error ) );
	batch[0].origin[1] = -0.0f;
	REQUIRE( SJ_UpdateColliders( map, batch.data(), 1, 60, error ) );
	REQUIRE( SJ_ColliderStats( stats ) && stats.targets == 10 && stats.steps == 1 && !stats.snaps && !stats.destroyed );
	sjColliderHit_t hit;
	const sjColliderQuery_t all{ ~0U, 0, 0, 0, 0 };
	REQUIRE( SJ_ColliderRay( top, bottom, all, hit ) && hit.slot == 0 && std::abs( hit.hit.point[2] - 6 ) < .001f );

	// The live population would exceed this world's 8192 bodies. None of
	// the preceding removals may publish, even with a valid final edit.
	std::vector<sjColliderEdit_t> excess;
	excess.push_back( batch[0] );
	excess[0].shape.index = 0;
	for ( unsigned i = 300; i < 8500; ++i ) excess.push_back( Place( shape, i, SJ_FIXED ) );
	REQUIRE( !SJ_UpdateColliders( map, excess.data(), unsigned( excess.size() ), 60, error ) && error );
	REQUIRE( SJ_ColliderRay( top, bottom, all, hit ) && hit.slot == 0 );
	REQUIRE( SJ_ColliderStats( stats ) && stats.created == 300 && !stats.destroyed );
	// Fill all available IDs. A same-size replacement at capacity must
	// be possible without briefly requiring twice the ID space.
	for ( unsigned i = 300; i < 8191; ++i )
	{
		batch.push_back( Place( shape, i, SJ_FIXED ) );
		batch.back().origin[0] = 16.0f * i;
	}
	REQUIRE( SJ_UpdateColliders( map, batch.data(), unsigned( batch.size() ), 60, error ) );
	for ( auto& item : batch ) item.serial += SJ_CLIP_SLOTS;
	REQUIRE( SJ_UpdateColliders( map, batch.data(), unsigned( batch.size() ), 60, error ) );
	REQUIRE( SJ_ColliderStats( stats ) && stats.created == 16382 && stats.destroyed == 8191 );
	REQUIRE( SJ_ColliderRay( top, bottom, all, hit ) && hit.serial == batch.front().serial );
	auto rotated = batch.front();
	rotated.continuous = false;
	rotated.axis[0][0] = rotated.axis[0][1] = rotated.axis[1][1] = .7071f;
	rotated.axis[1][0] = -.7071f;
	REQUIRE( SJ_UpdateColliders( map, &rotated, 1, 60, error ) );
	rotated.axis[1][0] = -.7f;
	REQUIRE( !SJ_UpdateColliders( map, &rotated, 1, 60, error ) );

	REQUIRE( SJ_FreeMap() );
	return true;
}

bool ProxyChurn( int concurrency )
{
	unsigned map;
	REQUIRE( Start( concurrency, map ) );
	const char* error;
	sjShapeRef_t shape;
	REQUIRE( SJ_TraceCollider( map, Box(), shape, error ) );
	constexpr unsigned count = 320, cycles = 100;
	std::vector<sjColliderEdit_t> batch( count );
	for ( unsigned i = 0; i < count; ++i )
	{
		batch[i] = Place( shape, i, SJ_PROXY );
		batch[i].origin[0] = 16.0f * i;
		batch[i].continuous = true;
	}
	// More cumulative creations than the world's body budget. No mover or
	// physics step is available to rebalance the broad phase between edits.
	sjColliderHit_t hit;
	const sjColliderQuery_t all{ ~0U, 0, 0, 0, 0 };
	for ( unsigned round = 0; round < cycles; ++round )
	{
		for ( auto& e : batch )
		{
			e.shape = shape;
			e.serial += SJ_CLIP_SLOTS;
			e.origin[2] = 0;
		}
		REQUIRE( SJ_UpdateColliders( map, batch.data(), count, 60, error ) );
		for ( auto& e : batch ) e.origin[2] = 2;
		REQUIRE( SJ_UpdateColliders( map, batch.data(), count, 60, error ) );
		REQUIRE( SJ_ColliderRay( top, bottom, all, hit ) && hit.serial == batch[0].serial && std::abs( hit.hit.point[2] - 6 ) < .001f );
		for ( auto& e : batch ) e.shape.index = 0;
		REQUIRE( SJ_UpdateColliders( map, batch.data(), count, 60, error ) && !SJ_ColliderRay( top, bottom, all, hit ) );
	}
	sjColliderStats_t stats;
	REQUIRE( SJ_ColliderStats( stats ) && stats.created == count * cycles && stats.destroyed == stats.created );
	REQUIRE( stats.snaps == stats.created && !stats.steps && !stats.targets && !stats.proxies && !stats.movers && stats.shapes == 1 );
	REQUIRE( SJ_FreeMap() );
	return true;
}

bool Push( idSJRuntime& runtime, int hz )
{
	idSJFloatScope fp;
	idSJColliders registry;
	idSJWorld world;
	REQUIRE( world.Init( runtime ) );
	world.physics.SetGravity( Vec3::sZero() );
	auto& bodies = world.physics.GetBodyInterface();
	unsigned shape;
	const char* error;
	REQUIRE( registry.Trace( Box(), shape, error ) );
	auto e = Place( { 1, shape }, 23, SJ_MOVER );
	e.continuous = true;
	auto apply = [&]() { return registry.Apply( world, runtime, 1, &e, 1, hz, error ); };
	REQUIRE( apply() && !registry.Stats().steps );
	BodyIDVector ids;
	world.physics.GetBodies( ids );
	REQUIRE( ids.size() == 1 );
	const BodyID mover = ids[0];

	// Start within the speculative margin of the +X face. With no gravity
	// and zero initial speed, the crate can gain momentum only from contact.
	BodyCreationSettings crate( new BoxShape( Vec3::sReplicate( 1.5f * SJ_METERS ), SJ_RADIUS ),
		Vec3( 5.51f, 0, 2 ) * SJ_METERS, Quat::sIdentity(), EMotionType::Dynamic, SJ_MOVING );
	SJ_ApplyBodySettings( crate );
	const BodyID rigid = bodies.CreateAndAddBody( crate, EActivation::Activate );
	REQUIRE( !rigid.IsInvalid() && bodies.GetLinearVelocity( rigid ) == Vec3::sZero() );
	e.origin[0] = 1;
	REQUIRE( apply() && registry.Stats().targets == 1 && registry.Stats().steps == 1 );
	REQUIRE( bodies.GetLinearVelocity( rigid ).GetX() > 0.5f * hz * SJ_METERS );
	REQUIRE( bodies.GetPosition( rigid ).GetX() > 6.0f * SJ_METERS );
	const Vec3 target = Vec3::sAxisX() * SJ_METERS;
	REQUIRE( bodies.GetPosition( mover ).IsClose( target, 1.0e-12f ) );
	REQUIRE( bodies.GetLinearVelocity( mover ) == Vec3::sZero() && bodies.GetAngularVelocity( mover ) == Vec3::sZero() );
	REQUIRE( !bodies.IsActive( mover ) );
	REQUIRE( world.Step( runtime, hz ) && bodies.GetPosition( mover ).IsClose( target, 1.0e-12f ) );

	// A snap must not step the rigid. A subsequent quarter turn must
	// publish the accepted basis and leave no angular extrapolation.
	const Vec3 before = bodies.GetPosition( rigid );
	e.continuous = false;
	e.origin[0] = -20;
	REQUIRE( apply() && registry.Stats().snaps == 1 && registry.Stats().steps == 1 );
	REQUIRE( bodies.GetPosition( rigid ) == before );
	e.continuous = true;
	e.axis[0][0] = e.axis[1][1] = 0;
	e.axis[0][1] = 1;
	e.axis[1][0] = -1;
	REQUIRE( apply() && registry.Stats().targets == 2 && registry.Stats().steps == 2 );
	REQUIRE( ( bodies.GetRotation( mover ) * Vec3::sAxisX() ).IsClose( Vec3::sAxisY(), 1.0e-10f ) );
	REQUIRE( bodies.GetAngularVelocity( mover ) == Vec3::sZero() && world.Step( runtime, hz ) );
	const float start[] = { -20, 10, 2 }, end[] = { -20, -10, 2 };
	sjColliderHit_t hit;
	REQUIRE( registry.Ray( world, start, end, { 1, 0, 0, 0, 0 }, hit ) && hit.serial == e.serial );
	REQUIRE( hit.hit.polygonID == 3 && hit.hit.normal[1] > .999f && std::abs( hit.hit.point[1] - 4 ) < .001f );
	return true;
}
}

int main()
{
	for ( int concurrency : { 1, 4 } )
	{
		if ( !Registry( concurrency ) || !Models( concurrency ) || !Population( concurrency ) || !ProxyChurn( concurrency ) )
		{
			SJ_FreeMap();
			return 1;
		}
		idSJRuntime runtime;
		if ( !runtime.Init( concurrency ) || !Push( runtime, 60 ) || !Push( runtime, 120 ) || !runtime.Shutdown() ) return 1;
	}
	puts( "ColliderTest passed, 1T/4T, 8191 replacements, 320 x 100 proxy cycles, 60/120 Hz crate pushes" );
	return 0;
}
