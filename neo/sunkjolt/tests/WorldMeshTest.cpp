#include "../SJ_WorldMesh.h"

#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace
{
using namespace JPH;
#define REQUIRE( x ) do { if ( !( x ) ) { fprintf( stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #x ); return false; } } while ( false )

struct input_t
{
	std::vector<sjMapVertex_t> v;
	std::vector<unsigned> indices;
	std::vector<sjMapPolygon_t> polygons;

	sjMapInput_t Input() const
	{
		return { v.data(), indices.data(), polygons.data(), unsigned( v.size() ), unsigned( indices.size() ), unsigned( polygons.size() ) };
	}

	void Face( unsigned id, std::initializer_list<sjMapVertex_t> corners, float nz = 1, unsigned bits = 1, unsigned material = 42 )
	{
		polygons.push_back( { unsigned( indices.size() ), unsigned( corners.size() ), id, bits, material, { 0, 0, nz } } );
		for ( auto& p : corners )
		{
			indices.push_back( unsigned( v.size() ) );
			v.push_back( p );
		}
	}
};

const sjMapPolygon_t* Ray( const idSJWorldMesh& m, Vec3 start, Vec3 delta, SubShapeID* saved = nullptr )
{
	ClosestHitCollisionCollector<CastRayCollector> hit;
	RayCastSettings settings;
	settings.mBackFaceModeTriangles = EBackFaceMode::IgnoreBackFaces;
	m.Shape()->CastRay( RayCast( start * SJ_METERS, delta * SJ_METERS ), settings, {}, hit );
	if ( !hit.HadHit() ) return nullptr;
	if ( saved ) *saved = hit.mHit.mSubShapeID2;
	return m.Source( hit.mHit.mSubShapeID2 );
}

bool Provenance()
{
	idSJWorldMesh m;
	sjMeshStats_t stats;
	SubShapeID id;
	{
		input_t f;
		f.Face( 3, { { 0, 0, 0 }, { 0, 8, 0 }, { 8, 8, 0 }, { 8, 0, 0 } }, 1, 0x1001, 99 );
		f.Face( 7, { { 8, 8, 0 }, { -0.0f, 8, 0 }, { 0, 0, 0 }, { 4, 0, 0 }, { 8, 0, 0 } }, 1, 0x1001, 99 );
		f.Face( 83, { { 0, 0, 0 }, { 0, 8, 0 }, { 8, 8, 0 }, { 8, 0, 0 } }, -2, 0x1001, 99 );
		REQUIRE( m.Build( f.Input(), stats ) && stats.triangles == 4 && stats.vertices == 4 && stats.duplicates == 1 && !stats.conflicting );
		const auto* a = Ray( m, Vec3( 1, 2, 1 ), Vec3( 0, 0, -2 ), &id );
		const auto* b = Ray( m, Vec3( 1, 2, -1 ), Vec3( 0, 0, 2 ) );
		REQUIRE( a && a->polygonID == 3 && a->contents == 0x1001 && a->materialID == 99 && b && b->polygonID == 83 );
	}
	REQUIRE( m.Source( id )->polygonID == 3 );
	input_t layers;
	for ( unsigned i = 0; i < 3; ++i )
		layers.Face( i, { { 0, 0, 0 }, { 8, 0, 0 }, { 0, 8, 0 } }, 1, i == 1 ? 0x20 : 1, i == 2 ? 40 : 10 );
	REQUIRE( m.Build( layers.Input(), stats ) && stats.vertices == 3 && stats.triangles == 1 && stats.duplicates == 2 && stats.conflicting == 2 );
	AllHitCollisionCollector<CastRayCollector> hits;
	m.Shape()->CastRay( RayCast( Vec3( 1, 1, 1 ) * SJ_METERS, Vec3( 0, 0, -2 ) * SJ_METERS ), {}, {}, hits );
	REQUIRE( hits.mHits.size() == 1 );
	const auto* p = m.Source( hits.mHits[0].mSubShapeID2 );
	REQUIRE( p && p->polygonID == 0 && p->materialID == 10 && p->contents == 1 );
	REQUIRE( !Ray( m, Vec3( 1, 1, -1 ), Vec3( 0, 0, 2 ) ) );
	REQUIRE( m.Build( layers.Input(), stats, nullptr, sjMeshSource::EntityCM ) && stats.triangles == 1 );
	REQUIRE( Ray( m, Vec3( 1, 1, 1 ), Vec3( 0, 0, -2 ), &id ) );
	REQUIRE( m.Source( id, 1 )->polygonID == 0 && m.Source( id, 0x20 )->polygonID == 1 && !m.Source( id, 8 ) );
	input_t merged;
	for ( float z : { 1.0f, -1.0f } )
		merged.Face( z > 0 ? 1 : 2, { { 0, 0, 0 }, { 50, 0, 0 }, { 100, 0, 0 }, { 100, 100, .5f }, { 0, 100, 0 } }, z );
	// Only legacy entity CM allows an independently certified merged fan.
	REQUIRE( !m.Build( merged.Input(), stats ) );
	merged.Face( 3, { { 1, 1, 0 }, { 2, 2, 0 }, { 3, 3, 0 } } );
	REQUIRE( m.Build( merged.Input(), stats, nullptr, sjMeshSource::EntityCM ) && stats.triangles == 6 && stats.degenerate == 1 );
	for ( int x = 15; x < 100; x += 13 )
	{
		RayCastResult a, b;
		const Vec3 from = Vec3( float( x ), 45, 1 ) * SJ_METERS;
		const Vec3 delta = Vec3( 0, 0, -2 ) * SJ_METERS;
		REQUIRE( m.Shape()->CastRay( RayCast( from, delta ), {}, a ) );
		REQUIRE( m.Shape()->CastRay( RayCast( from + delta, -delta ), {}, b ) );
		REQUIRE( std::abs( a.mFraction + b.mFraction - 1 ) < 1.0e-5f );
	}
	// No single fan covers this wound front without degeneracies.
	// Subdivision of both opposite boundaries must survive in both senses.
	input_t split;
	for ( float z : { 1.0f, -1.0f } )
		split.Face( z > 0 ? 1 : 2, { { 0, 0, 0 }, { 32, 0, 0 }, { 64, 0, 0 }, { 96, 0, 0 },
			{ 96, 96, .75f }, { 64, 96, .5f }, { 32, 96, .25f }, { 0, 96, 0 } }, z );
	REQUIRE( m.Build( split.Input(), stats, nullptr, sjMeshSource::EntityCM ) && stats.triangles == 12 &&
		stats.vertices == 8 && stats.degenerate == 0 );
	for ( int x = 9; x < 90; x += 7 )
	{
		RayCastResult a, b;
		const Vec3 from = Vec3( float( x ), 53, 2 ) * SJ_METERS;
		const Vec3 delta = Vec3( 0, 0, -4 ) * SJ_METERS;
		const auto* front = Ray( m, Vec3( float( x ), 53, 2 ), Vec3( 0, 0, -4 ) );
		const auto* back = Ray( m, Vec3( float( x ), 53, -2 ), Vec3( 0, 0, 4 ) );
		REQUIRE( front && back && front->polygonID == 1 && back->polygonID == 2 );
		REQUIRE( m.Shape()->CastRay( RayCast( from, delta ), {}, a ) );
		REQUIRE( m.Shape()->CastRay( RayCast( from + delta, -delta ), {}, b ) );
		REQUIRE( std::abs( a.mFraction + b.mFraction - 1 ) < 1.0e-5f );
	}
	input_t repeat;
	repeat.Face( 1, { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } );
	REQUIRE( !m.Build( repeat.Input(), stats, nullptr, sjMeshSource::EntityCM ) );
	merged.v[3].xyz[2] = 10;
	REQUIRE( !m.Build( merged.Input(), stats, nullptr, sjMeshSource::EntityCM ) );
	return true;
}

bool Geometry()
{
	idSJWorldMesh m;
	sjMeshStats_t stats;
	input_t f;
	f.Face( 11, { { 0, 0, 0 }, { 4, 0, 0 }, { 8, 0, 0 }, { 8, 4, 0 }, { 8, 8, 0 }, { 4, 8, 0 }, { 0, 8, 0 }, { 0, 4, 0 } } );
	REQUIRE( m.Build( f.Input(), stats ) && stats.vertices == 8 && stats.triangles == 6 );
	SubShapeID id;
	REQUIRE( Ray( m, Vec3( 1, 2, 1 ), Vec3( 0, 0, -2 ), &id ) != nullptr );
	const auto* original = m.Shape();
	const auto* owner = m.Source( id );
	auto reject = [&]( sjMapInput_t in )
	{
		return !m.Build( in, stats ) && *m.LastError() && m.Shape() == original && m.Source( id ) == owner;
	};
	auto in = f.Input();
	in.indices = nullptr;
	REQUIRE( reject( in ) );
	f.indices.back() = 100;
	REQUIRE( reject( f.Input() ) && m.LastFailedPolygon() == 11 );
	f.indices.back() = 7;
	f.polygons[0].firstIndex = ~0U;
	REQUIRE( reject( f.Input() ) );
	f.polygons[0].firstIndex = 0;
	f.polygons[0].normal[2] = 0;
	REQUIRE( reject( f.Input() ) );
	f.polygons[0].normal[2] = 1;
	f.v[0].xyz[0] = std::numeric_limits<float>::quiet_NaN();
	REQUIRE( reject( f.Input() ) );
	f.v[0].xyz[0] = 0;
	// A patch may span 0.1 u before each endpoint moves up to
	// 0.01 + 0.1 u along Z in GetVertex. 0.33 exceeds that bound.
	f.v[0].xyz[2] = 0.33f;
	REQUIRE( reject( f.Input() ) );
	f.v[0].xyz[2] = 0;
	f.polygons.push_back( f.polygons.front() );
	REQUIRE( reject( f.Input() ) );
	input_t bad;
	bad.Face( 51, { { 0, 0, 0 }, { 3, 3, 0 }, { 0, 3, 0 }, { 3, 0, 0 } } );
	REQUIRE( reject( bad.Input() ) );
	bad = {};
	bad.Face( 52, { { 0, 0, 0 }, { 3, 0, 0 }, { 1, 1, 0 }, { 3, 3, 0 }, { 0, 3, 0 } } );
	REQUIRE( reject( bad.Input() ) );
	bad = {};
	bad.Face( 53, { { 0, 0, 0 }, { 2, 0, 0 }, { 4, 0, 0 } } );
	REQUIRE( reject( bad.Input() ) && stats.degenerate == 1 );
	bad = {};
	bad.Face( 54, { { 0, 0, 0 }, { 2, 0, 0 }, { 0, 0, 0 } } );
	REQUIRE( reject( bad.Input() ) );
	// Three distinct collinear grid points after Jolt's 21-bit compression.
	bad = {};
	bad.Face( 55, { { 0, 0, 0 }, { 100, 0, 0 }, { 50, .0001f, 0 } } );
	bad.Face( 56, { { 0, 10000, 0 }, { 4, 10000, 0 }, { 4, 10004, 0 } } );
	REQUIRE( reject( bad.Input() ) && m.LastFailedPolygon() == 55 );
	// A straight-through projected corner with real out-of-plane
	// displacement must survive both triangulation and duplicate removal.
	input_t bent;
	bent.Face( 1, { { 0, 0, 0 }, { 4, 0, .125f }, { 8, 0, 0 }, { 8, 8, 0 }, { 0, 8, 0 } } );
	bent.Face( 2, { { 0, 0, 0 }, { 8, 0, 0 }, { 8, 8, 0 }, { 0, 8, 0 } } );
	REQUIRE( m.Build( bent.Input(), stats ) && stats.triangles == 5 && stats.vertices == 5 && !stats.duplicates );
	RayCastResult raised;
	REQUIRE( m.Shape()->CastRay( RayCast( Vec3( 4.1f, .1f, .2f ) * SJ_METERS, Vec3( 0, 0, -.1f ) * SJ_METERS ), {}, raised ) );
	REQUIRE( m.Source( raised.mSubShapeID2 )->polygonID == 1 );
	input_t ring;
	for ( int i = -32; i < 32; ++i )
	{
		ring.v.push_back( { { float( i ), float( i * i ), 0 } } );
		ring.indices.push_back( unsigned( i + 32 ) );
	}
	ring.polygons.push_back( { 0, 64, 200, 1, 7, { 0, 0, -1 } } );
	REQUIRE( m.Build( ring.Input(), stats ) && stats.triangles == 62 );
	input_t wall;
	wall.Face( 2, { { 2, 0, 0 }, { 2, 8, 0 }, { 2, 8, 8 }, { 2, 0, 8 } }, 0 );
	wall.polygons[0].normal[0] = -1;
	REQUIRE( m.Build( wall.Input(), stats ) && !*m.LastError() && m.LastFailedPolygon() == ~0U );
	REQUIRE( Ray( m, Vec3( 0, 3, 4 ), Vec3( 4, 0, 0 ) ) && !Ray( m, Vec3( 4, 3, 4 ), Vec3( -4, 0, 0 ) ) );
	REQUIRE( m.Build( {}, stats ) && !m.Shape() && !m.Source( {} ) && !stats.vertices && !stats.triangles );
	return true;
}

bool Grid( idSJRuntime& runtime )
{
	constexpr unsigned side = 64;
	input_t grid;
	for ( unsigned y = 0; y < side; ++y )
		for ( unsigned x = 0; x < side; ++x )
		{
			const float a = 8.0f * x, b = 8.0f * y;
			const unsigned i = y * side + x;
			grid.Face( 2 * i, { { a, b, -0.0f }, { a + 8, b, 0 }, { a + 8, b + 8, 0 }, { a, b + 8, 0 } }, 1, 0x401, i );
		}
	idSJWorldMesh a, b;
	sjMeshStats_t stats;
	REQUIRE( a.Build( grid.Input(), stats ) && stats.vertices == ( side + 1 ) * ( side + 1 ) && stats.triangles == 2 * side * side );
	for ( size_t i = 0; i < grid.indices.size(); i += 4 ) std::reverse( grid.indices.begin() + i, grid.indices.begin() + i + 4 );
	REQUIRE( b.Build( grid.Input(), stats, runtime.Jobs() ) && stats.validationBatches == 4 && b.Shape()->GetStats().mNumTriangles == stats.triangles );
	for ( unsigned i = 0; i < side * side; ++i ) for ( float f : { 2.0f, 6.0f } )
	{
		SubShapeID id1, id2;
		const Vec3 start( 8.0f * ( i % side ) + f, 8.0f * ( i / side ) + 4, 1 );
		const auto* p = Ray( a, start, Vec3( 0, 0, -2 ), &id1 );
		const auto* q = Ray( b, start, Vec3( 0, 0, -2 ), &id2 );
		REQUIRE( p && q && p->polygonID == i * 2 && q->materialID == i && p->contents == 0x401 && id1 == id2 );
	}
	// Fail immediately in each worker batch (triangles 2048, 4097,
	// 6144). A fast worker may finish before the owner starts its own
	// batch. Match serial failure order and retain the published shape.
	const auto* previous = b.Shape();
	for ( unsigned i : { 1024U, 2049U, 3073U } )
	{
		auto& thin = grid.polygons[i];
		thin.numIndices = 3;
		const unsigned j = thin.firstIndex;
		const float x = float( i );
		grid.v[grid.indices[j]] = { { x, 0, 0 } };
		grid.v[grid.indices[j + 1]] = { { x + 100, 0, 0 } };
		grid.v[grid.indices[j + 2]] = { { x + 50, .0001f, 0 } };
	}
	for ( unsigned i = 0; i < 3; ++i )
	{
		const float x = float( i * 16 );
		grid.Face( 10000 + i, { { x, 10000, 0 }, { x + 8, 10000, 0 }, { x + 8, 10008, 0 } } );
	}
	REQUIRE( !b.Build( grid.Input(), stats ) && b.LastFailedPolygon() == 2048 && b.Shape() == previous );
	for ( int n = 0; n < 8; ++n )
	{
		REQUIRE( !b.Build( grid.Input(), stats, runtime.Jobs() ) && b.LastFailedPolygon() == 2048 && b.Shape() == previous );
		REQUIRE( stats.validationBatches == 4 && !stats.duplicates && !stats.splits );
	}
	return true;
}

bool SheetTopology()
{
	idSJWorldMesh mesh;
	sjMeshStats_t stats;
	input_t f;
	// Adjacent mirrored panels on z=x/3. The shared endpoints at
	// x=32 are rounded to binary32, so the panels are not exactly flat.
	auto panel = [&]( float x, float z, float y, float w )
	{
		for ( float sign : { 1.f, -1.f } )
		{
			f.Face( unsigned( f.polygons.size() ), { { x, 0, z }, { y, 0, w }, { y, 64, w }, { x, 64, z } }, sign * ( y - x ) );
			f.polygons.back().normal[0] = sign * ( z - w );
		}
	};
	panel( 0, 0, 32, 32.f / 3 );
	panel( 32, 32.f / 3, 96, 32 );
	REQUIRE( mesh.Build( f.Input(), stats ) );
	REQUIRE( stats.vertices == 6 && stats.triangles == 8 && stats.sheetCopies == 6 );

	// Cross three double-sided sheets on one axis. Each of the six
	// fronts needs exactly six vertices, including two at the crossing.
	f = {};
	for ( int n = 1; n <= 3; ++n )
	{
		const float z = n == 1 ? 0.f : 16.f, x = n == 2 ? 0.f : 16.f;
		panel( -x, -z, 0, 0 );
		panel( 0, 0, x, z );
		REQUIRE( mesh.Build( f.Input(), stats ) );
		REQUIRE( stats.triangles == unsigned( 8 * n ) && stats.vertices + stats.sheetCopies == unsigned( 12 * n ) );
	}
	return true;
}

bool SeamTopology()
{
	idSJWorldMesh m;
	sjMeshStats_t stats;
	// Exercise all three boundary splits of one original triangle, first
	// on XY and then in a plane with non-axis-aligned supporting lines.
	input_t f;
	f.Face( 0, { { 0, 0, 0 }, { 8, 0, 0 }, { 0, 8, 0 } } );
	f.Face( 1, { { 0, 0, 0 }, { 4, 0, 0 }, { 4, -8, 0 } } );
	f.Face( 2, { { 4, 0, 0 }, { 8, 0, 0 }, { 4, -8, 0 } } );
	f.Face( 3, { { 8, 0, 0 }, { 4, 4, 0 }, { 8, 8, 0 } } );
	f.Face( 4, { { 4, 4, 0 }, { 0, 8, 0 }, { 8, 8, 0 } } );
	f.Face( 5, { { 0, 8, 0 }, { 0, 4, 0 }, { -8, 4, 0 } } );
	f.Face( 6, { { 0, 4, 0 }, { 0, 0, 0 }, { -8, 4, 0 } } );
	REQUIRE( m.Build( f.Input(), stats ) && stats.splits == 3 && stats.ambiguous == 0 && stats.triangles == 10 );
	for ( const Vec3 p : { Vec3( 1, 1, 2 ), Vec3( 6, 1, 2 ), Vec3( 1, 6, 2 ) } )
	{
		const auto* owner = Ray( m, p, Vec3( 0, 0, -4 ) );
		REQUIRE( owner && owner->polygonID == 0 );
	}
	for ( auto& v : f.v )
	{
		const float x = v.xyz[0], y = v.xyz[1];
		v = { { x + y, 2 * x + 3 * y, x - 2 * y } };
	}
	for ( auto& p : f.polygons ) { p.normal[0] = -7; p.normal[1] = 3; }
	REQUIRE( m.Build( f.Input(), stats ) && stats.splits == 3 && stats.triangles == 10 );

	// A quad refined on all four sides must retain every child.
	f = {};
	f.Face( 0, { { 0, 0, 0 }, { 8, 0, 0 }, { 8, 8, 0 }, { 0, 8, 0 } } );
	for ( unsigned i = 0; i < 4; ++i )
	{
		const auto a = f.v[i], b = f.v[( i + 1 ) % 4];
		const float x = ( a.xyz[0] + b.xyz[0] ) / 2, y = ( a.xyz[1] + b.xyz[1] ) / 2;
		const sjMapVertex_t v{ { x, y, 0 } }, c{ { 2 * x - 4, 2 * y - 4, 0 } };
		f.Face( 2 * i + 1, { a, v, c } );
		f.Face( 2 * i + 2, { v, b, c } );
	}
	REQUIRE( m.Build( f.Input(), stats ) && stats.splits == 4 && stats.triangles == 14 && m.Shape()->GetStats().mNumTriangles == 14 );

	// An exact hard crease and a parallel near miss must stay separate.
	f = {};
	f.Face( 1, { { 0, 0, 0 }, { 16, 0, 0 }, { 0, 16, 0 } } );
	f.Face( 2, { { 0, 0, 0 }, { 8, 0, 0 }, { 0, 0, 8 } }, 0 );
	f.polygons.back().normal[1] = 1;
	f.Face( 3, { { 8, -.0001f, 0 }, { 16, -.0001f, 0 }, { 16, -8, 0 } } );
	REQUIRE( m.Build( f.Input(), stats ) && !stats.splits && !stats.ambiguous );
	// A third incidence on the left half blocks the entire long edge.
	f.Face( 4, { { 0, 0, 0 }, { 8, 0, 0 }, { 0, -8, 0 } } );
	f.Face( 5, { { 8, 0, 0 }, { 16, 0, 0 }, { 16, -8, 0 } } );
	REQUIRE( m.Build( f.Input(), stats ) && !stats.splits && stats.ambiguous == 3 );

	// Independent rounding can bend an otherwise continuous divider
	// more than a few relative ulps at a translated world position.
	auto offsetSeam = [&]( float base, float len, float height, float mx, float my )
	{
		f = {};
		const sjMapVertex_t a{ { 0, base, 0 } }, b{ { len, base + height, 0 } }, m{ { mx, my, 0 } };
		const sjMapVertex_t d{ { len / 2, base - len, 0 } };
		f.Face( 0, { a, b, { 0, base + len, 0 } } );
		f.Face( 1, { m, a, d } );
		f.Face( 2, { b, m, d } );
	};
	offsetSeam( 4096, 64, 1, 64.f / 3, 4096.f + 1.f / 3 );
	REQUIRE( m.Build( f.Input(), stats ) && stats.splits == 1 && stats.triangles == 4 );
	offsetSeam( 4096, 64, 1, 64.f / 3, 4096.f + 1.f / 3 + .002f );
	REQUIRE( m.Build( f.Input(), stats ) && !stats.splits );

	// This crossing needs the independently rounded middle point too.
	offsetSeam( 4095, 64, 2, 256.f / 7, 4096.f + 1.f / 7 );
	REQUIRE( m.Build( f.Input(), stats ) && stats.splits == 1 && stats.triangles == 4 );
	// Extreme translations can make an ulp larger than a real feature.
	offsetSeam( 65536, 16, 1, 16.f / 3, 65536.f + 1.f / 3 );
	REQUIRE( m.Build( f.Input(), stats ) && !stats.splits );
	offsetSeam( 1048576, 4096, 1, 4096.f / 3, 1048576.f + 1.f / 3 );
	REQUIRE( m.Build( f.Input(), stats ) && !stats.splits );

	// The 64-corner native input limit must not truncate the cooked fan.
	constexpr unsigned count = 1024;
	f = {};
	f.Face( 0, { { -16, 0, 0 }, { 0, 0, 0 }, { 0, count, 0 }, { -16, count, 0 } } );
	for ( unsigned i = 0; i < count; ++i )
	{
		const float y = float( i );
		f.Face( i + 1, { { 0, y, 0 }, { 16, y, 0 }, { 16, y + 1, 0 }, { 0, y + 1, 0 } } );
	}
	REQUIRE( m.Build( f.Input(), stats ) && stats.splits == count - 1 && stats.triangles == 3 * count + 1 );
	for ( unsigned i = 0; i < count; ++i )
	{
		const auto* p = Ray( m, Vec3( -.25f, i + .5f, 1 ), Vec3( 0, 0, -2 ) );
		REQUIRE( p && p->polygonID == 0 );
	}
	return true;
}

bool Traverse( idSJRuntime& runtime, const Shape* shape, float side, float dir, bool sphere, QuatArg rotation = Quat::sIdentity(), Vec3Arg offset = Vec3::sZero() )
{
	idSJWorld world;
	REQUIRE( world.Init( runtime ) );
	// Mirror gravity as well as the body when traversing the underside.
	world.physics.SetGravity( rotation * world.physics.GetGravity() * side );
	auto settings = world.physics.GetPhysicsSettings();
	settings.mSJSupportedDamping = false;
	world.physics.SetPhysicsSettings( settings );
	auto& bodies = world.physics.GetBodyInterface();
	BodyCreationSettings floor( shape, RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, SJ_STATIC );
	SJ_ApplyBodySettings( floor );
	if ( !sphere ) floor.mFriction = 0;
	const auto ground = bodies.CreateAndAddBody( floor, EActivation::DontActivate );
	REQUIRE( !ground.IsInvalid() );
	// Cross the T just off the common vertex and between substep centers.
	const Vec3 start = rotation * Vec3( -59.75f * dir, .125f, 4 * side ) + offset;
	const auto* moving = sphere ? static_cast<const Shape*>( new SphereShape( 4 * SJ_METERS ) ) :
		static_cast<const Shape*>( new BoxShape( Vec3::sReplicate( 4 * SJ_METERS ), SJ_RADIUS ) );
	BodyCreationSettings body( moving, start * SJ_METERS, rotation * Quat::sRotation( Vec3::sAxisZ(), sphere ? 0 : .23f ), EMotionType::Dynamic, SJ_MOVING );
	SJ_ApplyBodySettings( body );
	REQUIRE( floor.mEnhancedInternalEdgeRemoval && body.mEnhancedInternalEdgeRemoval );
	body.mAllowSleeping = false;
	body.mLinearVelocity = rotation * Vec3( 120 * dir * SJ_METERS, 0, 0 );
	if ( sphere ) body.mAngularVelocity = rotation * Vec3( 0, 30 * dir * side, 0 );
	const auto id = bodies.CreateAndAddBody( body, EActivation::Activate );
	REQUIRE( !id.IsInvalid() );
	float horizontal = 0, load = 0;
	for ( int i = 1; i <= 60; ++i )
	{
		REQUIRE( world.Step( runtime, 60 ) );
		const Vec3 expected = start + rotation * Vec3( 2 * dir * i, 0, 0 );
		REQUIRE( ( bodies.GetPosition( id ) / SJ_METERS - expected ).Length() < .1f );
		REQUIRE( ( bodies.GetLinearVelocity( id ) - body.mLinearVelocity ).Length() < .5f * SJ_METERS );
		for ( const auto& e : world.physics.GetSJEvents() )
		{
			const auto normal = rotation.Conjugated() * e.mNormal * ( e.mPair.GetBody1ID() == ground ? side : -side );
			REQUIRE( ( normal - Vec3::sAxisZ() ).Length() < .02f );
			horizontal += e.mImpulse * std::hypot( normal.GetX(), normal.GetY() );
			load += e.mImpulse;
		}
	}
	REQUIRE( load > 0 && horizontal < .002f * load );
	return true;
}

bool SeamMotion( idSJRuntime& runtime )
{
	for ( bool tee : { false, true } ) for ( bool paired : { false, true } )
	{
		input_t f;
		auto tile = [&]( float x1, float y1, float x2, float y2 )
		{
			for ( int i = 0; i <= int( paired ); ++i )
				f.Face( unsigned( f.polygons.size() ), { { x1, y1, 0 }, { x2, y1, 0 }, { x2, y2, 0 }, { x1, y2, 0 } }, i ? -1 : 1 );
		};
		tile( -96, -48, 0, 48 );
		if ( tee ) { tile( 0, -48, 96, 0 ); tile( 0, 0, 96, 48 ); }
		else tile( 0, -48, 96, 48 );
		idSJWorldMesh m;
		sjMeshStats_t stats;
		REQUIRE( m.Build( f.Input(), stats ) && stats.splits == unsigned( tee ) * ( 1 + unsigned( paired ) ) );
		REQUIRE( !stats.ambiguous && !stats.duplicates && stats.triangles == 2 * f.polygons.size() + stats.splits );
		for ( int i = 0; i <= int( paired ); ++i ) for ( float dir : { -1.f, 1.f } ) for ( bool sphere : { false, true } )
			REQUIRE( Traverse( runtime, m.Shape(), i ? -1.f : 1.f, dir, sphere ) );
	}
	return true;
}

bool RoundedSeams( idSJRuntime& runtime )
{
	// A shared seam re-rounded to binary32 after a 30 degree yaw or
	// a 20 degree pitch. Translation keeps the T away from the origin.
	const Vec3 offset( 51.25f, -21.125f, 19.75f );
	for ( Quat rotation : { Quat::sRotation( Vec3::sAxisZ(), DegreesToRadians( 30.f ) ),
						   Quat::sRotation( Vec3::sAxisX(), DegreesToRadians( 20.f ) ) } )
	{
		input_t f;
		f.Face( 0, { { -96, -48, 0 }, { 0, -48, 0 }, { 0, 48, 0 }, { -96, 48, 0 } } );
		f.Face( 1, { { 0, -48, 0 }, { 96, -48, 0 }, { 96, 0, 0 }, { 0, 0, 0 } } );
		f.Face( 2, { { 0, 0, 0 }, { 96, 0, 0 }, { 96, 48, 0 }, { 0, 48, 0 } } );
		for ( auto& v : f.v )
		{
			const Vec3 p = rotation * Vec3( v.xyz[0], v.xyz[1], 0 ) + offset;
			v = { { p.GetX(), p.GetY(), p.GetZ() } };
		}
		const Vec3 up = rotation * Vec3::sAxisZ();
		for ( auto& p : f.polygons ) for ( int k = 0; k < 3; ++k ) p.normal[k] = up[k];
		idSJWorldMesh m;
		sjMeshStats_t stats;
		for ( unsigned mask : { 0U, 1U, 6U, 7U } )
		{
			input_t sheet = f;
			for ( unsigned i = 0; i < 3; ++i ) if ( mask & ( 1U << i ) )
			{
				auto p = f.polygons[i];
				p.polygonID += 3;
				for ( float& v : p.normal ) v = -v;
				sheet.polygons.push_back( p );
			}
			REQUIRE( m.Build( sheet.Input(), stats ) );
			REQUIRE( stats.splits == 1 + ( mask & 1 ) && !stats.ambiguous );
			REQUIRE( stats.triangles == 2 * sheet.polygons.size() + stats.splits );
			for ( float side : { 1.f, -1.f } ) for ( float dir : { -1.f, 1.f } ) for ( bool sphere : { false, true } )
				if ( side > 0 || mask == 7 )
					REQUIRE( Traverse( runtime, m.Shape(), side, dir, sphere, rotation, offset ) );
		}
		// The same closed cycle with a real two-thousandth-unit bend
		// is outside the rounding intervals. Do not fill the sliver.
		for ( unsigned i : { 7U, 8U } ) f.v[i].xyz[0] += .002f;
		REQUIRE( m.Build( f.Input(), stats ) && stats.splits == 0 );
	}
	return true;
}

bool Seam( idSJRuntime& runtime )
{
	input_t f;
	f.Face( 1, { { -96, -48, 0 }, { 0, -48, 0 }, { 0, 48, 0 }, { -96, 48, 0 } } );
	f.Face( 6, { { -0.0f, 48, 0 }, { 96, 48, 0 }, { 96, -48, 0 }, { 0, -48, 0 } } );
	idSJWorldMesh m;
	sjMeshStats_t stats;
	REQUIRE( m.Build( f.Input(), stats ) && stats.vertices == 6 && stats.triangles == 4 );
	idSJWorld world;
	REQUIRE( world.Init( runtime ) );
	auto settings = world.physics.GetPhysicsSettings();
	settings.mSJSupportedDamping = false;
	world.physics.SetPhysicsSettings( settings );
	auto& bodies = world.physics.GetBodyInterface();
	BodyCreationSettings floor( m.Shape(), RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, SJ_STATIC );
	SJ_ApplyBodySettings( floor );
	floor.mFriction = 0;
	REQUIRE( !bodies.CreateAndAddBody( floor, EActivation::DontActivate ).IsInvalid() );
	BodyCreationSettings crate( new BoxShape( Vec3::sReplicate( 4 * SJ_METERS ), SJ_RADIUS ),
		Vec3( -60, 7, 4 ) * SJ_METERS, Quat::sIdentity(), EMotionType::Dynamic, SJ_MOVING );
	SJ_ApplyBodySettings( crate );
	REQUIRE( crate.mEnhancedInternalEdgeRemoval );
	crate.mLinearVelocity = Vec3( 120 * SJ_METERS, 0, 0 );
	crate.mAllowSleeping = false;
	const auto id = bodies.CreateAndAddBody( crate, EActivation::Activate );
	REQUIRE( !id.IsInvalid() );
	for ( int i = 0; i < 60; ++i )
	{
		REQUIRE( world.Step( runtime, 60 ) );
		const auto p = bodies.GetPosition( id ) / SJ_METERS;
		REQUIRE( std::abs( p.GetZ() - 4 ) < .1f && std::abs( p.GetY() - 7 ) < .01f );
		REQUIRE( std::abs( p.GetX() - ( -60 + 2 * ( i + 1 ) ) ) < .01f );
	}
	return true;
}
}

int main()
{
	idSJFloatScope fp;
	idSJRuntime runtime;
	if ( !runtime.Init( 4 ) ) return 2;
	const bool ok = Provenance() && Geometry() && Grid( runtime ) && Seam( runtime ) && SheetTopology() && SeamTopology() && SeamMotion( runtime ) && RoundedSeams( runtime );
	if ( !runtime.Shutdown() ) return 3;
	printf( "WorldMeshTest %s\n", ok ? "passed" : "failed" );
	return ok ? 0 : 1;
}
