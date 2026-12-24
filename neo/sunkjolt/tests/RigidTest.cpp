#include "../SJ_Collider.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <initializer_list>

namespace
{
#define REQUIRE( x ) do { if ( !( x ) ) { std::fprintf( stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #x ); return false; } } while ( false )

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

sjRigidInput_t Crate()
{
	sjRigidInput_t r{};
	r.mass = 300;
	r.center[2] = 2;
	r.inertia[0][0] = 1300;
	r.inertia[1][1] = 2000;
	r.inertia[2][2] = 2500;
	r.gravity[2] = -1066;
	r.mask = 3;
	return r;
}

sjColliderEdit_t Place( sjShapeRef_t shape, unsigned index, const sjRigidInput_t* r, float height )
{
	sjColliderEdit_t e{};
	e.shape = shape;
	e.slot = index;
	e.serial = 3 * SJ_CLIP_SLOTS + index;
	e.spawn = 100 + index;
	e.contents = 1;
	e.material = 19;
	e.clipId = -3;
	e.axis[0][0] = e.axis[1][1] = e.axis[2][2] = 1;
	e.origin[2] = height;
	e.motion = r ? SJ_RIGID : SJ_FIXED;
	e.rigid = r;
	return e;
}

bool Load( int threads, sjShapeRef_t& box )
{
	const sjMapVertex_t v[] = { { -128, -128, 0 }, { 128, -128, 0 }, { 128, 128, 0 }, { -128, 128, 0 } };
	const unsigned indices[] = { 0, 1, 2, 3, 0, 1, 2, 3 };
	const sjMapPolygon_t polygons[] = { { 0, 4, 13, 1, 11, { 0, 0, 1 } }, { 4, 4, 14, 2, 12, { 0, 0, 1 } } };
	const char* error;
	unsigned failed;
	const sjMapInput_t in{ v, indices, polygons, 4, 8, 2 };
	REQUIRE( SJ_LoadMap( in, threads, error, failed ) );
	sjMapStats_t stats;
	sjShapeRef_t mesh;
	REQUIRE( SJ_MapStats( stats ) && SJ_ModelCollider( stats.generation, in, mesh, error ) && !SJ_CanSimulate( mesh ) );
	REQUIRE( SJ_TraceCollider( stats.generation, Box(), box, error ) && SJ_CanSimulate( box ) );
	return true;
}

bool Landing( int threads, int hz, float& result )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto r = Crate();
	r.mask = 2;
	auto e = Place( shape, 51, &r, 128 );
	const char* error;
	sjRigidFrame_t f;
	const unsigned map = shape.map;
	REQUIRE( SJ_UpdateColliders( map, &e, 1, hz, error ) );
	sjColliderStats_t stats;
	REQUIRE( SJ_ColliderStats( stats ) && stats.rigids == 1 && stats.awake == 1 && stats.steps == 0 );
	const float top[] = { 1, 1, 200 }, bottom[] = { 1, 1, -40 };
	sjColliderHit_t hit;
	REQUIRE( SJ_ColliderRay( top, bottom, { 1, 0, 0, 0, e.serial }, hit ) && std::abs( hit.hit.point[2] - 132 ) < .01f );
	bool impact = false, asleep = false;
	for ( int i = 0; i < hz * 3; ++i )
	{
		REQUIRE( SJ_StepColliders( map, nullptr, 0, hz, f, error ) && f.numPoses == 1 && f.poses[0].slot == e.slot );
		for ( unsigned j = 0; j < f.numContacts; ++j )
		{
			const auto& c = f.contacts[j];
			REQUIRE( c.serial == e.serial && !c.otherSerial && c.hit.polygonID == 14 && c.hit.materialID == 12 && c.hit.contents == 2 );
			REQUIRE( c.hit.normal[2] > .99f && std::abs( c.velocity[2] + c.approach ) < .1f );
			if ( c.approach > 400 && c.impulse > 1 && c.energy > 1 ) impact = true;
		}
		if ( f.poses[0].sleeping )
		{
			asleep = true;
			result = f.poses[0].origin[2];
			break;
		}
	}
	REQUIRE( impact && asleep && std::abs( result ) < .12f );
	REQUIRE( SJ_ColliderStats( stats ) && !stats.awake );
	const unsigned steps = stats.steps;
	REQUIRE( SJ_StepColliders( map, nullptr, 0, hz, f, error ) && !f.numPoses && !f.numContacts );
	REQUIRE( SJ_ColliderStats( stats ) && stats.steps == steps );
	// Player and actor proxies change even on an idle map. They must
	// not republish the entire sleeping set when the solver did no work.
	auto proxy = Place( shape, 52, nullptr, 500 );
	proxy.motion = SJ_PROXY;
	REQUIRE( SJ_StepColliders( map, &proxy, 1, hz, f, error ) && !f.numPoses && !f.numContacts );
	proxy.origin[0] += 1.0f;
	REQUIRE( SJ_StepColliders( map, &proxy, 1, hz, f, error ) && !f.numPoses && !f.numContacts );
	REQUIRE( SJ_ColliderStats( stats ) && !stats.awake );
	// A mask change must invalidate the sleeping manifold, even with the
	// previous spawn pose still in this metadata-only edit.
	r.mask = 4;
	REQUIRE( SJ_StepColliders( map, &e, 1, hz, f, error ) && f.numPoses == 1 && !f.numContacts );
	REQUIRE( f.poses[0].origin[2] < result && f.poses[0].linear[2] < 0 );
	REQUIRE( SJ_FreeMap() && !SJ_CanSimulate( shape ) );
	return true;
}

bool Inputs( int threads, int hz )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto a = Crate(), b = Crate();
	a.center[0] = 1;
	a.inertia[0][1] = a.inertia[1][0] = 100;
	a.force[0] = 300 * hz;
	a.torque[0] = 1300 * hz;
	a.torque[1] = 100 * hz;
	b.gravity[2] = 0;
	b.gravity[1] = 600;
	sjColliderEdit_t e[] = { Place( shape, 3, &a, 100 ), Place( shape, 91, &b, 100 ) };
	e[1].origin[0] = 40;
	const unsigned map = shape.map;
	const char* error;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( map, e, 2, hz, f, error ) && f.numPoses == 2 );
	REQUIRE( f.poses[0].slot == 3 && f.poses[1].slot == 91 );
	const auto first = f.poses[0];
	REQUIRE( std::abs( first.linear[0] - 1 ) < .001f && std::abs( first.angular[0] - 1 ) < .001f && std::abs( first.angular[1] ) < .001f );
	REQUIRE( std::abs( first.origin[1] + 2 * first.axis[2][1] + first.axis[0][1] ) < .001f );
	REQUIRE( std::abs( f.poses[1].linear[1] * hz - 600 ) < .01f && f.poses[1].linear[2] == 0 );
	REQUIRE( SJ_StepColliders( map, nullptr, 0, hz, f, error ) && f.numPoses == 2 && std::abs( f.poses[0].linear[0] - 1 ) < .001f );
	// Preflight rejects the whole batch before retiring the valid first body.
	const auto saved = e[0];
	e[0].shape.index = 0;
	b.inertia[1][1] = -1;
	const auto rejected = SJ_StepColliders( map, e, 2, hz, f, error );
	REQUIRE( rejected.status == sjUpdateResult_t::Rejected && rejected.slot == 91 && !f.numPoses && !f.numContacts );
	b = Crate();
	b.gravity[0] = std::numeric_limits<float>::quiet_NaN();
	REQUIRE( !SJ_UpdateColliders( map, e, 2, hz, error ) );
	sjColliderStats_t stats;
	REQUIRE( SJ_ColliderStats( stats ) && stats.created == 2 && !stats.destroyed && stats.steps == 2 );
	e[0] = saved;
	a = Crate();
	a.mass *= 2;
	a.center[0] = 1;
	REQUIRE( SJ_StepColliders( map, e, 1, hz, f, error ) && f.numPoses == 2 );
	REQUIRE( std::abs( f.poses[0].linear[0] - 1 ) < .001f && f.poses[0].linear[2] < 2.5f * first.linear[2] );
	a.resetPose = a.resetVelocity = a.setSleep = a.sleeping = true;
	e[0].origin[2] = 50;
	REQUIRE( SJ_StepColliders( map, e, 1, hz, f, error ) && f.numPoses == 2 );
	REQUIRE( f.poses[0].sleeping && std::abs( f.poses[0].origin[2] - 50 ) < .001f && f.poses[0].linear[2] == 0 );
	return SJ_FreeMap();
}

bool Support( int threads, bool recreate = false, bool reverse = false )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto r = Crate();
	sjColliderEdit_t e[] = { Place( shape, 17, reverse ? &r : nullptr, reverse ? 34 : 30 ),
		Place( shape, 19, reverse ? nullptr : &r, reverse ? 30 : 34 ) };
	const char* error;
	sjRigidFrame_t f;
	bool asleep = false;
	for ( int i = 0; i < 180; ++i )
	{
		REQUIRE( SJ_StepColliders( shape.map, e, i ? 0 : 2, 60, f, error ) && f.numPoses == 1 );
		if ( f.poses[0].sleeping )
		{
			asleep = true;
			break;
		}
	}
	REQUIRE( asleep );
	e[reverse ? 1 : 0].shape.index = 0;
	if ( recreate ) r.mass *= 2;
	REQUIRE( SJ_StepColliders( shape.map, e, recreate ? 2 : 1, 60, f, error ) && f.numPoses == 1 );
	REQUIRE( !f.poses[0].sleeping && f.poses[0].linear[2] < -10 && !f.numContacts );
	return SJ_FreeMap();
}

// An explicit sleep command applies after all automatic neighbor
// wakes, regardless of the relative slot of the refiltered support.
bool CommandOrder( int threads, bool reverse )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto r = Crate();
	r.sleeping = true;
	sjColliderEdit_t e[] = { Place( shape, 1, reverse ? &r : nullptr, reverse ? 34 : 30 ),
		Place( shape, 2, reverse ? nullptr : &r, reverse ? 30 : 34 ) };
	const char* error;
	REQUIRE( SJ_UpdateColliders( shape.map, e, 2, 60, error ) );
	e[reverse ? 1 : 0].contents = 3;
	r.setSleep = true;
	sjRigidFrame_t frame;
	REQUIRE( SJ_StepColliders( shape.map, e, 2, 60, frame, error ) && frame.numPoses == 1 );
	REQUIRE( frame.poses[0].sleeping );
	return SJ_FreeMap();
}

bool ShiftCenter( int threads )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto r = Crate();
	r.gravity[2] = 0;
	r.angular[2] = 1;
	auto e = Place( shape, 1, &r, 50 );
	const char* error;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( shape.map, &e, 1, 120, f, error ) && f.numPoses == 1 );
	r.center[0] = 2;
	REQUIRE( SJ_StepColliders( shape.map, &e, 1, 120, f, error ) && f.numPoses == 1 );
	const auto& p = f.poses[0];
	REQUIRE( std::abs( p.linear[0] + 2 * std::sin( 1.0f / 120 ) ) < .001f );
	REQUIRE( std::abs( p.linear[1] - 2 * std::cos( 1.0f / 120 ) ) < .001f );
	REQUIRE( std::abs( p.angular[2] - 1 ) < .001f );
	return SJ_FreeMap();
}

// A clock hold must not discard a sleeping prop's support wake.
bool HeldSupport( int threads, int action )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto r = Crate();
	r.sleeping = true;
	sjColliderEdit_t e[] = { Place( shape, 1, nullptr, 30 ), Place( shape, 2, &r, 34 ) };
	const char* error;
	sjRigidFrame_t frame;
	REQUIRE( SJ_UpdateColliders( shape.map, e, 2, 60, error ) );
	r.held = true;
	if ( action == 0 ) e[0].shape.index = 0;
	REQUIRE( SJ_StepColliders( shape.map, e, 2, 60, frame, error ) && !frame.numPoses );
	if ( action != 0 )
	{
		if ( action == 2 ) e[0].contents = 4;
		else e[0].shape.index = 0;
		if ( action == 3 ) r.mass *= 2;
		REQUIRE( SJ_StepColliders( shape.map, e, 2, 60, frame, error ) && !frame.numPoses );
	}
	REQUIRE( SJ_StepColliders( shape.map, nullptr, 0, 60, frame, error ) && !frame.numPoses );
	r.held = false;
	r.setSleep = action == 4;
	REQUIRE( SJ_StepColliders( shape.map, e + 1, 1, 60, frame, error ) && frame.numPoses == 1 );
	if ( r.setSleep ) REQUIRE( frame.poses[0].sleeping && frame.poses[0].linear[2] == 0 );
	else REQUIRE( !frame.poses[0].sleeping && frame.poses[0].linear[2] < -10 );
	return SJ_FreeMap();
}

bool FractionalRate( int threads )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto r = Crate();
	r.resetPose = r.resetVelocity = true;
	const auto e = Place( shape, 0, &r, 100 );
	const char* error;
	sjRigidFrame_t f;
	for ( float hz : { 59.94f, 119.88f } )
	{
		REQUIRE( SJ_StepColliders( shape.map, &e, 1, hz, f, error ) && f.numPoses == 1 );
		const float v = -1066.0f / hz;
		const float expected = 100.0f + v / hz * ( hz <= 60.0f ? .75f : 1.0f );
		REQUIRE( std::abs( f.poses[0].linear[2] - v ) < .0001f && std::abs( f.poses[0].origin[2] - expected ) < .0001f );
	}
	for ( float hz : { 0.0f, -1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() } )
	{
		REQUIRE( !SJ_UpdateColliders( shape.map, &e, 1, hz, error ) );
		REQUIRE( !SJ_StepColliders( shape.map, &e, 1, hz, f, error ) && !f.numPoses );
	}
	return SJ_FreeMap();
}

bool SmallTensor( int threads )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto cube = Box();
	for ( int i = 0; i < 8; ++i )
	{
		cube.vertices[i].xyz[0] /= 8;
		cube.vertices[i].xyz[1] /= 6;
		cube.vertices[i].xyz[2] /= 4;
	}
	const char* error;
	REQUIRE( SJ_TraceCollider( shape.map, cube, shape, error ) );
	auto r = Crate();
	r.center[2] = .5f;
	r.mass = .001f;
	for ( int i = 0; i < 3; ++i ) r.inertia[i][i] = r.mass / 6;
	r.torque[2] = 120 * r.inertia[2][2];
	REQUIRE( SJ_CanSimulate( shape, &r ) );
	const auto e = Place( shape, 0, &r, 80 );
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( shape.map, &e, 1, 120, f, error ) && f.numPoses == 1 );
	REQUIRE( std::abs( f.poses[0].angular[2] - 1 ) < .001f );
	r.inertia[0][1] = r.inertia[1][0] = r.inertia[0][0];
	REQUIRE( !SJ_CanSimulate( shape, &r ) && !SJ_UpdateColliders( shape.map, &e, 1, 120, error ) );
	return SJ_FreeMap();
}

bool MixedWake( int threads )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto r = Crate();
	r.sleeping = true;
	auto first = Place( shape, 1, &r, 34 );
	const char* error;
	REQUIRE( SJ_UpdateColliders( shape.map, &first, 1, 60, error ) );
	sjColliderEdit_t batch[] = { Place( shape, 2, nullptr, 30 ), Place( shape, 3, &r, 34 ) };
	batch[1].origin[0] = 50;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( shape.map, batch, 2, 60, f, error ) && f.numPoses == 2 );
	REQUIRE( !f.poses[0].sleeping && f.poses[1].sleeping && f.numContacts );
	return SJ_FreeMap();
}

bool LightContact( int threads )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto a = Crate();
	a.mass = .1f;
	for ( int i = 0; i < 3; ++i ) a.inertia[i][i] /= 3000;
	a.linear[0] = 100;
	auto b = a;
	b.noContact = true;
	sjColliderEdit_t e[] = { Place( shape, 2, &a, 0 ), Place( shape, 5, &b, 0 ) };
	e[0].origin[0] = -40;
	e[1].origin[0] = 40;
	const char* error;
	sjRigidFrame_t f;
	for ( int i = 0; i < 4; ++i )
	{
		REQUIRE( SJ_StepColliders( shape.map, e, i ? 0 : 2, 60, f, error ) && f.numPoses == 2 );
		unsigned touching = 0;
		for ( unsigned j = 0; j < f.numContacts; ++j )
		{
			const auto& c = f.contacts[j];
			REQUIRE( !c.ccd && c.substep <= 1 && ( !c.touching || c.substep == 1 ) );
			if ( !c.fresh && c.touching ) touching |= c.serial == e[0].serial ? 1 : 2;
		}
		if ( i > 0 ) REQUIRE( touching == 3 );
	}
	REQUIRE( f.poses[0].linear[0] < 85 && f.poses[1].linear[0] > 90 );
	return SJ_FreeMap();
}

// Adding a shared tangential velocity to a centered, head-on collision
// must translate the witness without changing the impulse or adding spin.
bool DriftingPair( int threads )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto a = Crate(), b = Crate();
	a.gravity[2] = b.gravity[2] = 0;
	a.linear[0] = b.linear[0] = 1200;
	a.linear[1] = 2400;
	b.linear[1] = -2400;
	sjColliderEdit_t e[] = { Place( shape, 1, &a, 50 ), Place( shape, 2, &b, 50 ) };
	e[0].origin[1] = -15;
	e[1].origin[1] = 15;
	const char* error;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( shape.map, e, 2, 120, f, error ) && f.numPoses == 2 && f.numContacts == 2 );
	REQUIRE( f.contacts[0].ccd && std::abs( f.contacts[0].hit.point[0] - 6 ) < .01f );
	for ( int i = 0; i < 2; ++i )
	{
		const auto& p = f.poses[i];
		REQUIRE( std::abs( p.angular[2] ) < .002f && std::abs( p.linear[1] ) < .01f );
		REQUIRE( std::abs( p.linear[0] - 1200 ) < .01f );
	}
	return SJ_FreeMap();
}

// Resolve moves only the caster past the exact impact time. Even
// when the target moves away, obey the smaller penetration allowance.
bool Overtake( int threads, bool thin )
{
	sjShapeRef_t box;
	REQUIRE( Load( threads, box ) );
	const char* error;
	auto target = box;
	auto a = Crate(), b = Crate();
	a.gravity[2] = b.gravity[2] = 0;
	a.linear[0] = 2400;
	b.linear[0] = thin ? -600 : 1800;
	const float half = thin ? .125f : 4.0f;
	if ( thin )
	{
		auto sheet = Box();
		for ( int i = 0; i < 8; ++i ) sheet.vertices[i].xyz[0] *= half / 4;
		REQUIRE( SJ_TraceCollider( box.map, sheet, target, error ) );
		b.inertia[1][1] = b.mass * ( 4 + half * half ) / 3;
		b.inertia[2][2] = b.mass * ( 9 + half * half ) / 3;
	}
	sjColliderEdit_t e[] = { Place( box, 1, &a, 50 ), Place( target, 2, &b, 50 ) };
	e[1].origin[0] = 5 + half;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( box.map, e, 2, 120, f, error ) && f.numPoses == 2 && f.numContacts == 2 );
	REQUIRE( f.contacts[0].ccd && std::abs( f.contacts[0].approach - ( thin ? 3000 : 600 ) ) < .01f );
	const float overlap = 4 + half - ( f.poses[1].origin[0] - f.poses[0].origin[0] );
	const float budget = thin ? .25f * half : .002f / .0254f;
	REQUIRE( overlap >= -.0001f && overlap <= budget + .0001f );
	return SJ_FreeMap();
}

// A third cast must never extend an earlier stop. A slow peer has
// already advanced during integration. Two fast peers may close less
// than a body's cast threshold, but more than the penetration allowance.
bool PeerTravel( int threads, int scenario, bool reverse )
{
	const float start[][3] = { { -16, 0, 16 }, { 0, 16.5f }, { 0, 8.5f } };
	const float speed[][3] = { { 2400, 1200, -3600 }, { 1200, 120 }, { 2400, 2280 } };
	const int count = scenario == 0 ? 3 : 2;
	sjShapeRef_t box;
	REQUIRE( Load( threads, box ) );
	sjRigidInput_t r[] = { Crate(), Crate(), Crate() };
	sjColliderEdit_t e[3]{};
	for ( int i = 0; i < count; ++i )
	{
		const int j = reverse ? count - 1 - i : i;
		r[i].gravity[2] = 0;
		r[i].linear[0] = speed[scenario][j];
		e[i] = Place( box, i + 1, &r[i], 50 );
		e[i].origin[0] = start[scenario][j];
	}
	const char* error;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( box.map, e, count, 120, f, error ) && int( f.numPoses ) == count );
	auto x = [&]( int i ) { return f.poses[reverse ? count - 1 - i : i].origin[0]; };
	for ( int i = 1; i < count; ++i )
	{
		const float gap = x( i ) - x( i - 1 ) - 8;
		REQUIRE( gap >= -.002f / .0254f - .0001f );
		if ( i == count - 1 ) REQUIRE( gap < .0001f );
	}
	REQUIRE( f.numContacts == 2 && f.contacts[0].ccd );
	if ( scenario == 0 ) REQUIRE( std::abs( x( 1 ) - 2 ) < .001f );
	if ( scenario == 1 ) REQUIRE( std::abs( x( 1 ) - 17.5f ) < .001f );
	return SJ_FreeMap();
}

// A slower target may already have advanced. A stopped one can shorten
// a sweep that originally had a later hit, or no relative hit at all.
bool StopTravel( int threads, bool reverse, bool chain )
{
	sjShapeRef_t box;
	REQUIRE( Load( threads, box ) );
	const float start[] = { -23.2f, -4, 12 };
	const float speed[] = { 4320, 2400, 1200 };
	const int count = chain ? 3 : 2;
	sjRigidInput_t r[] = { Crate(), Crate(), Crate() };
	sjColliderEdit_t e[4]{};
	for ( int i = 0; i < count; ++i )
	{
		const int j = reverse ? count - 1 - i : i;
		r[i].gravity[2] = 0;
		r[i].linear[0] = chain ? speed[j] : ( j ? -120 : 1200 );
		e[i] = Place( box, i + 1, &r[i], 50 );
		e[i].origin[0] = chain ? start[j] : ( j ? 18.5f : 0 );
	}
	if ( chain )
	{
		e[3] = Place( box, 4, nullptr, 50 );
		e[3].origin[0] = 22;
	}
	const char* error;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( box.map, e, chain ? 4 : 2, 120, f, error ) && int( f.numPoses ) == count );
	auto x = [&]( int i ) { return f.poses[reverse ? count - 1 - i : i].origin[0]; };
	for ( int i = 1; i < count; ++i )
	{
		const float gap = x( i ) - x( i - 1 ) - 8;
		REQUIRE( gap >= -.002f / .0254f - .0001f && gap < .001f );
	}
	if ( chain )
	{
		REQUIRE( std::abs( x( 2 ) - 14 ) < .08f );
		REQUIRE( f.numContacts == 1 && f.contacts[0].otherSerial == e[3].serial );
	}
	else REQUIRE( f.numContacts == 2 && std::abs( x( 1 ) - 17.5f ) < .001f );
	return SJ_FreeMap();
}

// The grazing blocker consumes very little normal travel. Its extra
// tangential motion must not place it inside the approaching prop.
bool GrazingStop( int threads, bool reverse )
{
	sjShapeRef_t box;
	REQUIRE( Load( threads, box ) );
	auto a = Crate(), b = Crate();
	a.gravity[2] = b.gravity[2] = 0;
	a.linear[0] = 3600;
	b.linear[0] = -2400;
	b.linear[1] = 120;
	sjColliderEdit_t e[] = { Place( box, 1, reverse ? &b : &a, 50 ),
		Place( box, 2, reverse ? &a : &b, 50 ), Place( box, 3, nullptr, 50 ) };
	e[reverse ? 1 : 0].origin[0] = -33;
	e[2].origin[0] = -10;
	e[2].origin[1] = 6.49f;
	const char* error;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( box.map, e, 3, 120, f, error ) && f.numPoses == 2 );
	const float gap = f.poses[reverse ? 0 : 1].origin[0] - f.poses[reverse ? 1 : 0].origin[0] - 8;
	// At t=.49 the blocker is at x=-9.8. It then moves along
	// (-20,1) by the allowed slop. The other cast ends at its
	// original .5 limit, x=-18, without its obsolete impulse.
	const float expected = .2f - ( .002f / .0254f ) * 20 / std::sqrt( 401.0f );
	REQUIRE( std::abs( gap - expected ) < .001f );
	REQUIRE( std::abs( f.poses[reverse ? 1 : 0].origin[0] + 18 ) < .001f );
	REQUIRE( f.numContacts == 1 && f.contacts[0].otherSerial == e[2].serial );
	return SJ_FreeMap();
}

bool HiddenBody( int threads )
{
	sjShapeRef_t box;
	REQUIRE( Load( threads, box ) );
	auto r = Crate();
	r.gravity[2] = 0;
	r.linear[2] = -2400;
	auto e = Place( box, 1, &r, 10 );
	e.contents = 0;
	const char* error;
	sjRigidFrame_t f;
	// A hidden prop still falls onto the world using its own mask.
	REQUIRE( SJ_StepColliders( box.map, &e, 1, 120, f, error ) && f.numPoses == 1 );
	REQUIRE( std::abs( f.poses[0].origin[2] ) < .08f && f.numContacts == 1 && !f.contacts[0].otherSerial );
	const float start[] = { 0, 0, 20 }, end[] = { 0, 0, -10 };
	sjColliderHit_t hit;
	REQUIRE( !SJ_ColliderRay( start, end, { 1, 0, 0, 0, e.serial }, hit ) );
	e.contents = 1;
	REQUIRE( SJ_UpdateColliders( box.map, &e, 1, 120, error ) );
	REQUIRE( SJ_ColliderRay( start, end, { 1, 0, 0, 0, e.serial }, hit ) && hit.hit.point[2] < 4.1f );
	sjColliderStats_t stats;
	REQUIRE( SJ_ColliderStats( stats ) && stats.rigids == 1 && stats.created == 1 && !stats.destroyed );
	return SJ_FreeMap();
}

bool DeferredImpact( int threads, bool reverse )
{
	sjShapeRef_t box;
	REQUIRE( Load( threads, box ) );
	auto r = Crate();
	r.gravity[2] = 0;
	r.linear[2] = -2400;
	const int top = reverse ? 0 : 1;
	sjColliderEdit_t e[] = { Place( box, 1, &r, 10 ), Place( box, 2, &r, 10 ) };
	e[top].origin[2] = 14.6f;
	const char* error;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( box.map, e, 2, 120, f, error ) && f.numPoses == 2 );
	REQUIRE( f.numContacts == 1 && f.contacts[0].serial == e[1 - top].serial && !f.contacts[0].otherSerial );
	REQUIRE( std::abs( f.poses[top].origin[2] - f.poses[1 - top].origin[2] - 4 ) < .001f );
	REQUIRE( std::abs( f.poses[top].linear[2] + 2400 ) < .01f );
	// The secondary stop only clips travel. The next substep must
	// resolve the collision and report the pair, without tunnelling.
	REQUIRE( SJ_StepColliders( box.map, nullptr, 0, 120, f, error ) && f.numPoses == 2 );
	bool found = false;
	for ( unsigned i = 0; i < f.numContacts; ++i )
		if ( f.contacts[i].serial == e[top].serial && f.contacts[i].otherSerial == e[1 - top].serial && f.contacts[i].impulse > 0 ) found = true;
	REQUIRE( found && std::abs( f.poses[top].linear[2] ) < .01f && f.poses[top].origin[2] > 3.9f );
	return SJ_FreeMap();
}

bool FallingColumns( int threads, bool reverse, bool filtered )
{
	sjShapeRef_t box;
	REQUIRE( Load( threads, box ) );
	// Several independent columns straddle job batches. Every initial
	// sweep hits only the floor. A masked pair may pass through each other.
	constexpr int height = 10, columns = 8, count = height * columns;
	sjRigidInput_t r[count];
	sjColliderEdit_t e[count];
	for ( int i = 0; i < count; ++i )
	{
		const int j = reverse ? count - 1 - i : i;
		r[i] = Crate();
		r[i].gravity[2] = 0;
		r[i].linear[2] = -8400;
		if ( filtered && j % height != 0 ) r[i].mask = 2;
		e[i] = Place( box, i + 1, &r[i], 10 + 4.6f * ( j % height ) );
		e[i].origin[0] = -70 + 20 * ( j / height );
	}
	const char* error;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( box.map, e, count, 120, f, error ) && f.numPoses == count );
	REQUIRE( int( f.numContacts ) == ( filtered ? count : columns ) );
	for ( int i = 0; i < count; ++i )
	{
		const int j = reverse ? count - 1 - i : i;
		const float level = filtered ? 0.0f : 4.0f * ( j % height );
		REQUIRE( std::abs( f.poses[i].origin[2] - level ) < .081f );
	}
	return SJ_FreeMap();
}

bool Crossing( int threads, bool reverse )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto a = Crate(), b = Crate(), outlier = Crate();
	a.gravity[2] = b.gravity[2] = outlier.gravity[2] = 0;
	a.linear[0] = 4800;
	b.linear[1] = 3600;
	outlier.linear[0] = 15000;
	// Their ordinary sweeps miss each other's starting boxes. The faster
	// caster has zero travel along the actual impact normal. A later fixed
	// surface is directly in its path, and must lose to the crossing pair.
	sjColliderEdit_t e[] = { Place( shape, 1, &a, 50 ), Place( shape, 3, &b, 50 ),
		Place( shape, 5, nullptr, 50 ), Place( shape, 9, &outlier, 50 ) };
	if ( reverse )
	{
		e[0].rigid = &b;
		e[1].rigid = &a;
	}
	e[reverse ? 1 : 0].origin[0] = -20;
	e[reverse ? 0 : 1].origin[1] = -18;
	e[2].origin[0] = 18;
	e[3].origin[1] = 100;
	const char* error;
	sjRigidFrame_t f;
	REQUIRE( SJ_StepColliders( shape.map, e, 4, 120, f, error ) && f.numPoses == 3 );
	REQUIRE( f.numContacts == 2 && f.contacts[0].otherSerial == e[1].serial && f.contacts[1].otherSerial == e[0].serial );
	REQUIRE( f.contacts[0].fresh && f.contacts[0].ccd && f.contacts[0].approach > 3500 && f.contacts[0].substep == 0 );
	REQUIRE( f.poses[reverse ? 1 : 0].origin[0] < 0 && f.poses[2].origin[0] > 120 );
	return SJ_FreeMap();
}

bool ClockGrants( int threads )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto slow = Crate(), fast = Crate();
	slow.gravity[2] = fast.gravity[2] = 0;
	slow.linear[0] = 60;
	fast.linear[0] = 120;
	sjColliderEdit_t e[] = { Place( shape, 2, &slow, 50 ), Place( shape, 8, &fast, 50 ) };
	e[1].origin[1] = 40;
	const char* error;
	sjRigidFrame_t f;
	sjColliderStats_t stats;
	for ( int i = 0; i < 32; ++i )
	{
		slow.held = !( i & 1 );
		slow.force[0] = slow.held ? 60000.0f : 0.0f;
		REQUIRE( SJ_StepColliders( shape.map, e, i ? 1 : 2, 60, f, error ) && f.numPoses == ( slow.held ? 1u : 2u ) );
		const auto& active = f.poses[f.numPoses - 1];
		REQUIRE( active.serial == e[1].serial && std::abs( active.origin[0] - 2 * ( i + 1 ) ) < .001f );
		const float x = float( ( i + 1 ) / 2 );
		if ( !slow.held )
		{
			REQUIRE( f.poses[0].serial == e[0].serial && std::abs( f.poses[0].origin[0] - x ) < .001f );
			REQUIRE( std::abs( f.poses[0].linear[0] - 60 ) < .001f );
		}
		const float top[] = { x, 0, 80 }, bottom[] = { x, 0, 10 };
		sjColliderHit_t hit;
		REQUIRE( SJ_ColliderRay( top, bottom, { 1, 0, 0, 0, e[0].serial }, hit ) && hit.serial == e[0].serial );
		REQUIRE( SJ_ColliderStats( stats ) && stats.rigids == 2 && stats.awake == f.numPoses && stats.created == 2 && !stats.destroyed );
	}

	// A fast body still strikes the held clip. Only the fast participant
	// gets a report, and its incoming speed excludes the held host velocity.
	slow.held = true;
	fast.resetPose = fast.resetVelocity = true;
	e[1].origin[1] = 0;
	fast.linear[0] = 2400;
	REQUIRE( SJ_StepColliders( shape.map, e, 2, 60, f, error ) && f.numPoses == 1 && f.numContacts );
	REQUIRE( f.contacts[0].serial == e[1].serial && f.contacts[0].otherSerial == e[0].serial );
	REQUIRE( std::abs( f.contacts[0].approach - 2400 ) < .01f && f.poses[0].origin[0] < 9 );
	slow.mask = 4;
	REQUIRE( SJ_StepColliders( shape.map, e, 2, 60, f, error ) && f.numPoses == 1 && !f.numContacts );
	REQUIRE( f.poses[0].origin[0] > 30 );
	slow.held = false;
	slow.sleeping = true;
	REQUIRE( SJ_StepColliders( shape.map, e, 1, 60, f, error ) && f.numPoses == 2 && f.poses[0].sleeping );
	REQUIRE( std::abs( f.poses[0].origin[0] - 16 ) < .001f && f.poses[0].linear[0] == 0 );
	REQUIRE( SJ_ColliderStats( stats ) && stats.created == 2 && !stats.destroyed && stats.awake == 1 );
	return SJ_FreeMap();
}

bool Mover( int threads )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto r = Crate();
	r.gravity[2] = 0;
	sjColliderEdit_t e[] = { Place( shape, 2, nullptr, 50 ), Place( shape, 8, &r, 50 ) };
	auto& mover = e[0];
	mover.motion = SJ_MOVER;
	mover.continuous = true;
	mover.origin[0] = -20;
	const char* error;
	sjRigidFrame_t f;
	sjColliderStats_t stats;
	REQUIRE( SJ_UpdateColliders( shape.map, e, 2, 60, error ) );
	mover.origin[0] = -8.01f;
	REQUIRE( SJ_UpdateColliders( shape.map, e, 1, 60, error ) );
	REQUIRE( SJ_ColliderStats( stats ) && !stats.steps && !stats.targets && stats.awake == 1 );
	mover.origin[0] += 1;
	REQUIRE( SJ_StepColliders( shape.map, e, 1, 60, f, error ) && f.numPoses == 1 && f.numContacts );
	REQUIRE( f.contacts[0].otherSerial == mover.serial && f.contacts[0].hit.normal[0] > .99f && f.contacts[0].approach > 55 );
	REQUIRE( f.poses[0].linear[0] > 55 && SJ_ColliderStats( stats ) && stats.steps == 1 && stats.targets == 1 );
	const float x = f.poses[0].origin[0];
	REQUIRE( SJ_StepColliders( shape.map, nullptr, 0, 60, f, error ) && f.numPoses == 1 && f.poses[0].origin[0] > x );
	REQUIRE( SJ_ColliderStats( stats ) && stats.steps == 2 && stats.targets == 1 && stats.awake == 1 );
	return SJ_FreeMap();
}

// Move a prescribed ceiling down into a stack. There is no solution
// satisfying both the ceiling and the floor. The lower crate must
// stay on the collidable side of the floor, independent of ID order.
bool Squeeze( int threads, int count, bool reverse, bool tilted, bool offset )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto r = Crate();
	if ( offset ) r.center[2] = 1.5f;
	sjColliderEdit_t edits[6];
	for ( int i = 0; i <= count; ++i )
	{
		const int level = reverse ? count - i : i;
		edits[i] = Place( shape, i + 1, level == count ? nullptr : &r, 4 * level + .01f );
	}
	auto& ceiling = edits[reverse ? 0 : count];
	const auto& bottom = edits[reverse ? count : 0];
	ceiling.motion = SJ_PROXY;
	if ( tilted )
	{
		ceiling.axis[0][0] = ceiling.axis[2][2] = std::cos( .1f );
		ceiling.axis[2][0] = std::sin( .1f );
		ceiling.axis[0][2] = -ceiling.axis[2][0];
	}
	const char* error;
	sjRigidFrame_t frame;
	REQUIRE( SJ_UpdateColliders( shape.map, edits, count + 1, 120, error ) );
	bool compressed = false, seen = false;
	for ( int tick = 0; tick < 120; ++tick )
	{
		ceiling.origin[2] = 4 * count + .5f - std::fmin( tick * .12f, 3.6f );
		REQUIRE( SJ_StepColliders( shape.map, &ceiling, 1, 120, frame, error ) );
		for ( unsigned i = 0; i < frame.numPoses; ++i )
		{
			const auto& pose = frame.poses[i];
			if ( pose.slot != bottom.slot ) continue;
			seen = true;
			// The radius is 2, centered on the geometry even if the
			// mass is offset. Allow the normal 25% cast penetration.
			REQUIRE( pose.origin[2] + 2 * pose.axis[2][2] >= 1.5f - .01f );
		}
		for ( unsigned i = 0; i < frame.numContacts; ++i )
			if ( frame.contacts[i].otherSerial == ceiling.serial ) compressed = true;
	}
	REQUIRE( compressed && seen );
	return SJ_FreeMap();
}

// Two fixed sides and a prescribed moving ceiling. A nearly singular
// exact solve can launch the crate out of the trough along its free
// axis even when all imposed motion is vertical.
bool Trough( int threads, bool reverse, bool swap, float slope )
{
	const float h = 128 * slope, d = std::sqrt( 1 + slope * slope );
	const sjMapVertex_t v[] = { { -128, -128, h }, { 0, -128, 0 }, { 0, 128, 0 },
		{ -128, 128, h }, { 128, -128, h }, { 128, 128, h } };
	const unsigned indices[] = { 0, 1, 2, 3, 1, 4, 5, 2 };
	sjMapPolygon_t polygons[] = { { 0, 4, 13, 1, 11, { slope / d, 0, 1 / d } },
		{ 4, 4, 14, 1, 12, { -slope / d, 0, 1 / d } } };
	if ( swap )
	{
		std::swap( polygons[0], polygons[1] );
		std::swap( polygons[0].polygonID, polygons[1].polygonID );
	}
	const sjMapInput_t in{ v, indices, polygons, 6, 8, 2 };
	const char* error;
	unsigned failed;
	sjMapStats_t stats;
	sjShapeRef_t box;
	REQUIRE( SJ_LoadMap( in, threads, error, failed ) && SJ_MapStats( stats ) );
	REQUIRE( SJ_TraceCollider( stats.generation, Box(), box, error ) );
	auto r = Crate();
	const float start = 4 * slope + .01f;
	const int base = reverse ? 1 : 0;
	sjColliderEdit_t edits[2];
	edits[base] = Place( box, base + 1, &r, start );
	auto& ceiling = edits[1 - base];
	ceiling = Place( box, 2 - base, nullptr, start + 4.5f );
	ceiling.motion = SJ_PROXY;
	REQUIRE( SJ_UpdateColliders( box.map, edits, 2, 120, error ) );
	bool left = false, right = false, compressed = false, seen = false;
	sjRigidFrame_t frame;
	for ( int tick = 0; tick < 240; ++tick )
	{
		ceiling.origin[2] = start + 4.5f - std::min( .12f * std::min( tick, 239 - tick ), 3.6f );
		REQUIRE( SJ_StepColliders( box.map, &ceiling, 1, 120, frame, error ) );
		for ( unsigned i = 0; i < frame.numPoses; ++i )
		{
			const auto& pose = frame.poses[i];
			if ( pose.slot != edits[base].slot ) continue;
			seen = true;
			const float x = pose.origin[0] + 2 * pose.axis[2][0];
			const float y = pose.origin[1] + 2 * pose.axis[2][1];
			const float z = pose.origin[2] + 2 * pose.axis[2][2];
			REQUIRE( z >= slope * std::abs( x ) && std::abs( y ) < 3 );
		}
		for ( unsigned i = 0; i < frame.numContacts; ++i )
		{
			const auto& c = frame.contacts[i];
			compressed |= c.otherSerial == ceiling.serial;
			left |= !c.otherSerial && c.hit.normal[0] > .5f;
			right |= !c.otherSerial && c.hit.normal[0] < -.5f;
		}
	}
	REQUIRE( left && right && compressed && seen );
	return SJ_FreeMap();
}

bool Pairs( int threads )
{
	sjShapeRef_t shape;
	REQUIRE( Load( threads, shape ) );
	auto a = Crate(), b = Crate();
	a.gravity[2] = b.gravity[2] = 0;
	a.linear[0] = 2400;
	b.linear[0] = -2400;
	sjColliderEdit_t e[] = { Place( shape, 1, &a, 50 ), Place( shape, 3, &b, 50 ) };
	const char* error;
	sjRigidFrame_t f;
	for ( int mode = 0; mode < 5; ++mode )
	{
		e[0].origin[0] = -16;
		e[1].origin[0] = 16;
		e[0].owner = mode == 0 ? e[1].spawn : 0;
		e[0].group = e[1].group = mode == 1 ? 2 : 0;
		b.mask = mode == 2 ? 4 : 1;
		a.mask = mode == 3 ? 4 : 1;
		a.resetPose = b.resetPose = a.resetVelocity = b.resetVelocity = true;
		REQUIRE( SJ_StepColliders( shape.map, e, 2, 60, f, error ) && f.numPoses == 2 );
		if ( mode < 4 )
		{
			REQUIRE( !f.numContacts && f.poses[0].origin[0] > 0 && f.poses[1].origin[0] < 0 );
			continue;
		}
		REQUIRE( f.numContacts >= 2 && f.poses[0].origin[0] < 0 && f.poses[1].origin[0] > 0 );
		const auto& first = f.contacts[0];
		const auto& last = f.contacts[f.numContacts - 1];
		REQUIRE( first.serial == e[0].serial && first.otherSerial == e[1].serial && first.otherClipId == -3 );
		REQUIRE( last.serial == e[1].serial && last.otherSerial == e[0].serial );
		REQUIRE( first.hit.normal[0] < -.99f && last.hit.normal[0] > .99f && first.approach > 4000 );
	}
	return SJ_FreeMap();
}
}

int main()
{
	float serial[2]{};
	for ( int threads : { 1, 4 } )
	{
		for ( int hz : { 60, 120 } )
		{
			float result;
			if ( !Landing( threads, hz, result ) || !Inputs( threads, hz ) ) return 1;
			if ( threads == 1 ) serial[hz == 120] = result;
			else if ( serial[hz == 120] != result ) return 1;
		}
		for ( int scenario : { 0, 1, 2 } )
			for ( bool reverse : { false, true } )
				if ( !PeerTravel( threads, scenario, reverse ) ) return 1;
		for ( bool reverse : { false, true } )
			if ( !Support( threads, true, reverse ) || !CommandOrder( threads, reverse ) ||
				!GrazingStop( threads, reverse ) || !DeferredImpact( threads, reverse ) ) return 1;
		for ( bool reverse : { false, true } )
			for ( bool mode : { false, true } )
				if ( !StopTravel( threads, reverse, mode ) || !FallingColumns( threads, reverse, mode ) ) return 1;
		for ( int count : { 1, 2, 3, 5 } )
			for ( bool reverse : { false, true } )
				for ( bool tilted : { false, true } )
					for ( bool offset : { false, true } )
						if ( !Squeeze( threads, count, reverse, tilted, offset ) ) return 1;
		for ( float slope : { 1.25f, 1.5f, 1.75f, 2.0f } )
			for ( bool reverse : { false, true } )
				for ( bool swap : { false, true } )
					if ( !Trough( threads, reverse, swap, slope ) ) return 1;
		for ( int action = 0; action < 5; ++action )
			if ( !HeldSupport( threads, action ) ) return 1;
		if ( !ShiftCenter( threads ) || !HiddenBody( threads ) ) return 1;
		if ( !ClockGrants( threads ) || !Mover( threads ) ||
			!FractionalRate( threads ) || !SmallTensor( threads ) || !MixedWake( threads ) || !Support( threads ) ||
			!Pairs( threads ) || !LightContact( threads ) || !DriftingPair( threads ) ||
			!Overtake( threads, false ) || !Overtake( threads, true ) ||
			!Crossing( threads, false ) || !Crossing( threads, true ) ) return 1;
	}
	std::puts( "RigidTest passed, 1T/4T, 60/120 Hz, intake, CCD, sleep, masks, COM/inertia, wake and events" );
	return 0;
}
