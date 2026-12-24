#include "../SJ_Map.h"
#include "../SJ_Probe.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace
{
int checks, failures;
#define CHECK( x ) do { ++checks; if ( !( x ) ) { ++failures; std::fprintf( stderr, "MapTest:%d failed %s\n", __LINE__, #x ); } } while ( false )

const float start[] = { 5.25f, -3.125f, 96.0f };
const float nanPoint[] = { std::numeric_limits<float>::quiet_NaN(), 0, 64 };

// Inputs die on return, before the first ray or drop. The mesh must own
// both its vertices and the metadata used for native surface lookup.
bool Load( int concurrency, float z, unsigned id )
{
	const sjMapVertex_t corners[] = { { { -128, -128, z } }, { { -128, 128, z } },
		{ { 128, 128, z } }, { { 128, -128, z } } };
	const unsigned indices[] = { 0, 1, 2, 3 };
	const sjMapPolygon_t polygon{ 0, 4, id, 0x201, 137, { 0, 0, 1 } };
	const char* error;
	unsigned failed;
	return SJ_LoadMap( { corners, indices, &polygon, 4, 4, 1 }, concurrency, error, failed );
}

bool Down( const float from[3], float z, sjMapHit_t& hit )
{
	const float end[] = { from[0], from[1], z };
	return SJ_MapRay( from, end, hit );
}

void Lifecycle()
{
	const char* error;
	unsigned failed;
	sjMapHit_t hit;
	sjMapStats_t stats;
	sjMapDrop_t drop;
	sjProbe_t probe;
	CHECK( SJ_FreeMap() && !SJ_MapStats( stats ) );
	CHECK( !Down( start, 0, hit ) && !SJ_MapDrop( start, drop ) );
	CHECK( !SJ_LoadMap( {}, 0, error, failed ) && error && !SJ_MapStats( stats ) );
	const sjMapPolygon_t bad{ 0, 3, 93, 1, 12, { 0, 0, 1 } };
	CHECK( !SJ_LoadMap( { nullptr, nullptr, &bad, 0, 0, 1 }, 4, error, failed ) && error && failed == 93 );
	CHECK( !SJ_MapStats( stats ) && SJ_RunProbe( probe ) && probe.workers == 3 );
	const sjMapVertex_t v[] = { { { 0, 0, 0 } }, { { 0, 32, 0 } }, { { 32, 0, 0 } } };
	const unsigned invalid[] = { 0, 1, 3 };
	CHECK( !SJ_LoadMap( { v, invalid, &bad, 3, 3, 1 }, 4, error, failed ) && failed == 93 );
	CHECK( error && std::strstr( error, "out of range" ) && !SJ_MapStats( stats ) );
	CHECK( SJ_LoadMap( {}, 1, error, failed ) && !error && SJ_MapStats( stats ) );
	CHECK( stats.mesh.triangles == 0 && !Down( start, 0, hit ) && !SJ_MapDrop( start, drop ) );
	CHECK( SJ_FreeMap() );
	unsigned generation = stats.generation;
	float serialHeight = 0.0f;
	for ( int i = 0; i < 8; ++i )
	{
		const int concurrency = i % 2 ? 4 : 1;
		const unsigned polygon = 500 + i;
		const float z = i / 2 * 4.0f;
		CHECK( Load( concurrency, z, polygon ) );
		CHECK( !Load( 1, 20, 9 ) );
		CHECK( SJ_MapStats( stats ) && stats.generation == ++generation && stats.concurrency == concurrency );
		CHECK( stats.mesh.triangles == 2 && stats.mesh.vertices == 4 && stats.polygons == 1 );
		CHECK( !Down( nanPoint, -10, hit ) && !SJ_MapDrop( nanPoint, drop ) );
		CHECK( !Down( start, start[2], hit ) && !Down( start, 45, hit ) );
		CHECK( Down( start, -10, hit ) && std::abs( hit.point[2] - z ) < .001f );
		CHECK( hit.polygonID == polygon && hit.materialID == 137 && hit.contents == 0x201 && hit.normal[2] > 0.999f );
		const float below[] = { start[0], start[1], -10.0f };
		CHECK( !SJ_MapRay( below, start, hit ) && !SJ_MapRay( start, nanPoint, hit ) );
		CHECK( SJ_RunProbe( probe ) && probe.workers == concurrency - 1 && probe.sleeping );
		CHECK( SJ_MapDrop( start, drop ) && drop.landed && drop.sleeping && std::abs( drop.height - z - 4 ) < .1f );
		if ( i % 2 ) CHECK( drop.height == serialHeight );
		else serialHeight = drop.height;
		CHECK( Down( start, -10, hit ) && hit.polygonID == polygon && SJ_MapStats( stats ) && stats.generation == generation );
		CHECK( SJ_FreeMap() && SJ_FreeMap() && !SJ_MapStats( stats ) );
	}
	CHECK( SJ_RunProbe( probe ) && probe.workers == 3 );
}

// Use an off-centre point to avoid rays exactly along triangle diagonals.
void Room()
{
	sjMapVertex_t corners[8]{};
	for ( unsigned i = 0; i < 8; ++i )
		for ( unsigned axis = 0; axis < 3; ++axis )
			corners[i].xyz[axis] = i & ( 1U << axis ) ? 128.0f : -128.0f;
	sjMapPolygon_t faces[6]{};
	unsigned indices[24]{};
	for ( unsigned i = 0; i < 6; ++i )
	{
		const unsigned axis = i / 2, side = i % 2;
		const unsigned origin = side << axis, u = 1U << ( ( axis + 1 ) % 3 ), v = 1U << ( ( axis + 2 ) % 3 );
		indices[4 * i] = origin;
		indices[4 * i + 1] = origin | u;
		indices[4 * i + 2] = origin | u | v;
		indices[4 * i + 3] = origin | v;
		faces[i] = { 4 * i, 4, i, 1U << i, 200 + i, {} };
		faces[i].normal[axis] = side ? -1.0f : 1.0f;
	}
	const char* error;
	unsigned failed;
	CHECK( SJ_LoadMap( { corners, indices, faces, 8, 24, 6 }, 4, error, failed ) );
	for ( unsigned i = 0; i < 6; ++i )
	{
		const unsigned axis = i / 2;
		const float sign = i % 2 ? 1.0f : -1.0f;
		float end[] = { start[0], start[1], start[2] };
		end[axis] = sign * 256;
		sjMapHit_t hit;
		CHECK( SJ_MapRay( start, end, hit ) && hit.polygonID == i && hit.materialID == 200 + i && hit.contents == ( 1U << i ) );
		CHECK( std::abs( hit.point[axis] - sign * 128 ) < .001f && hit.normal[axis] * sign < -.99999f );
		CHECK( !SJ_MapRay( end, start, hit ) );
	}
	CHECK( SJ_FreeMap() );
}
}

int main()
{
	Lifecycle();
	Room();
	std::printf( "MapTest %d checks, %d failures\n", checks, failures );
	return failures ? 1 : 0;
}
