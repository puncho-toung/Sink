#include "../SJ_TraceShape.h"

#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <cmath>
#include <cstdio>
#include <limits>

namespace
{
using namespace JPH;
#define REQUIRE( x ) do { if ( !( x ) ) { fprintf( stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #x ); return false; } } while ( false )

sjTraceInput_t Box()
{
	sjTraceInput_t in = {};
	in.type = 1;
	in.convex = true;
	in.numVertices = 8;
	in.numEdges = 12;
	in.numFaces = 6;
	for ( int i = 0; i < 4; ++i )
	{
		const float x = ( i == 1 || i == 2 ) ? 8.0f : -8.0f, y = ( i & 2 ) ? 6.0f : -6.0f;
		in.vertices[i] = { x, y, 0 };
		in.vertices[4 + i] = { x, y, 64 };
		in.edges[1 + i][0] = i;
		in.edges[1 + i][1] = ( i + 1 ) % 4;
		in.edges[5 + i][0] = 4 + i;
		in.edges[5 + i][1] = 4 + ( i + 1 ) % 4;
		in.edges[9 + i][0] = i;
		in.edges[9 + i][1] = 4 + i;
	}
	in.faces[0] = { { 0, 0, -1 }, 4, { -4, -3, -2, -1 } };
	in.faces[1] = { { 0, 0, 1 }, 4, { 5, 6, 7, 8 } };
	in.faces[2] = { { 0, -1, 0 }, 4, { 1, 10, -5, -9 } };
	in.faces[3] = { { 1, 0, 0 }, 4, { 2, 11, -6, -10 } };
	in.faces[4] = { { 0, 1, 0 }, 4, { 3, 12, -7, -11 } };
	in.faces[5] = { { -1, 0, 0 }, 4, { 4, 9, -8, -12 } };
	return in;
}

bool Solids( const idSJRuntime& runtime )
{
	idSJTraceShape shape;
	auto in = Box();
	REQUIRE( shape.Build( in ) && shape.IsSolid() );
	REQUIRE( shape.Shape()->GetSubType() == EShapeSubType::RotatedTranslated );
	const auto* translated = static_cast<const RotatedTranslatedShape*>( shape.Shape() );
	REQUIRE( translated->GetInnerShape()->GetSubType() == EShapeSubType::Box );
	REQUIRE( shape.Face( {}, Vec3::sAxisZ() ) == 1 && shape.Face( {}, -Vec3::sAxisY() ) == 2 );
	REQUIRE( shape.Face( {}, Vec3( 1, 1, 0 ).Normalized() ) == -1 );
	const auto center = Vec3( 0, 0, 32 ) * SJ_METERS;
	REQUIRE( shape.Shape()->GetCenterOfMass().IsClose( center, 1.0e-12f ) );
	REQUIRE( shape.Shape()->GetLocalBounds().mMax.IsClose( Vec3( 8, 6, 32 ) * SJ_METERS, 1.0e-12f ) );

	idSJWorld world;
	REQUIRE( world.Init( runtime ) );
	auto& bodies = world.physics.GetBodyInterface();
	const Vec3 origin( 3, 5, 7 );
	const Quat rotation = Quat::sRotation( Vec3::sAxisX(), 0.5f * JPH_PI );
	const Body* body = bodies.CreateBody( { shape.Shape(), origin, rotation, EMotionType::Kinematic, SJ_MOVING } );
	REQUIRE( body && body->GetPosition().IsClose( origin, 1.0e-12f ) );
	REQUIRE( body->GetCenterOfMassPosition().IsClose( origin + rotation * center, 1.0e-12f ) );
	bodies.DestroyBody( body->GetID() );

	for ( auto& v : in.vertices ) v.xyz[2] -= 32;
	REQUIRE( shape.Build( in ) && shape.Shape()->GetSubType() == EShapeSubType::Box );
	const auto turn = Quat::sRotation( Vec3::sAxisZ(), 0.4f );
	auto rotate = [&]( float* v )
	{
		const auto p = turn * Vec3( v[0], v[1], v[2] );
		for ( int i = 0; i < 3; ++i ) v[i] = p[i];
	};
	for ( int i = 0; i < in.numVertices; ++i ) rotate( in.vertices[i].xyz );
	for ( int i = 0; i < in.numFaces; ++i ) rotate( in.faces[i].normal );
	REQUIRE( shape.Build( in ) && shape.Shape()->GetSubType() == EShapeSubType::ConvexHull );
	REQUIRE( shape.Face( {}, turn * Vec3::sAxisY() ) == 4 );

	// A tetrahedron's center of mass differs from its bounds center.
	const float u = 1.0f / std::sqrt( 3.0f );
	sjTraceInput_t tetra = { 9, 4, 6, 4, true,
		{ { 10, 20, 30 }, { 18, 20, 30 }, { 10, 28, 30 }, { 10, 20, 38 } },
		{ {}, { 0, 1 }, { 1, 2 }, { 2, 0 }, { 0, 3 }, { 1, 3 }, { 2, 3 } },
		{ { { 0, 0, -1 }, 3, { -3, -2, -1 }, -30 }, { { 0, -1, 0 }, 3, { 1, 5, -4 }, -20 },
		  { { u, u, u }, 3, { 2, 6, -5 }, 68 * u }, { { -1, 0, 0 }, 3, { 3, 4, -6 }, -10 } } };
	REQUIRE( shape.Build( tetra ) && shape.IsSolid() );
	REQUIRE( shape.Shape()->GetCenterOfMass().IsClose( Vec3( 12, 22, 32 ) * SJ_METERS, 1.0e-12f ) );
	REQUIRE( shape.Face( {}, Vec3::sReplicate( 1 ).Normalized() ) == 2 );

	// Simulate idTraceModel::Shrink on a tetrahedron. Stored face normals
	// are unchanged, though the three axis-aligned faces have tilted.
	auto shrunk = tetra;
	const float d = 0.25f / std::sqrt( 3.0f );
	for ( int i = 0; i < 4; ++i )
		for ( int k = 0; k < 3; ++k )
			shrunk.vertices[i].xyz[k] += ( i == k + 1 ? 0.0f : 0.25f ) - ( i ? d : 0.0f );
	for ( int i = 0; i < 4; ++i ) shrunk.faces[i].dist -= 0.25f;
	REQUIRE( shape.Build( shrunk ) && shape.IsSolid() );
	const float side = 8 - 0.75f - 0.25f / u;
	const auto com = Vec3( 10.25f, 20.25f, 30.25f ) + Vec3::sReplicate( side / 4 );
	REQUIRE( shape.Shape()->GetCenterOfMass().IsClose( com * SJ_METERS, 1.0e-12f ) );
	REQUIRE( shape.Face( {}, -Vec3::sAxisZ() ) == 0 );
	shrunk.vertices[0].xyz[0] += 1;
	REQUIRE( !shape.Build( shrunk ) );

	// A closed, correctly paired but dented base must never be filled in.
	tetra.numVertices = 5;
	tetra.numEdges = 9;
	tetra.numFaces = 6;
	tetra.vertices[4] = { 12, 22, 31 };
	for ( int i = 0; i < 3; ++i )
	{
		tetra.edges[7 + i][0] = i;
		tetra.edges[7 + i][1] = 4;
	}
	const float h = 1.0f / std::sqrt( 5.0f ), k = 1.0f / std::sqrt( 18.0f );
	tetra.faces[0] = { { h, 0, -2 * h }, 3, { -3, 9, -7 }, -50 * h };
	tetra.faces[4] = { { -k, -k, -4 * k }, 3, { -2, 8, -9 }, -158 * k };
	tetra.faces[5] = { { 0, h, -2 * h }, 3, { -1, 7, -8 }, -40 * h };
	REQUIRE( !shape.Build( tetra ) );
	tetra.convex = false;
	REQUIRE( shape.Build( tetra ) && !shape.IsSolid() );
	return true;
}

bool ObliqueSplits( bool fan )
{
	idSJTraceShape shape;
	for ( float mirror : { 1.0f, -1.0f } )
	{
		// Split (0,0,0) -> (3,1,0). Choose a normalized float normal
		// for which the x:y ratio remains exactly 1:-3.
		const float p = 0.3162278f, q = 1.0f / std::sqrt( 22.0f );
		sjTraceInput_t in = { 9, 5, 7, 4, true,
			{ { 0, 0, 0 }, { 3, mirror, 0 }, { 0, 3 * mirror, 0 }, { 0, 0, 3 }, { 1, mirror / 3, 0 } },
			{ {}, { 0, 4 }, { 4, 1 }, { 1, 2 }, { 2, 0 }, { 0, 3 }, { 1, 3 }, { 2, 3 } },
			{ { { 0, 0, -1 }, 4, { -4, -3, -2, -1 }, 0 },
			  { { p, -3 * p * mirror, 0 }, 4, { 1, 2, 6, -5 }, 0 },
			  { { 2 * q, 3 * q * mirror, 3 * q }, 3, { 3, 7, -6 }, 9 * q },
			  { { -1, 0, 0 }, 3, { 4, 5, -7 }, 0 } } };
		if ( fan )
		{
			// Separately rounded normals on two coplanar triangles.
			// Their apparent intersection at the origin is spurious.
			in.vertices[4] = { 1.5f, 0.5f * mirror, 0 };
			in.numEdges = 8;
			in.numFaces = 5;
			in.edges[8][0] = 4;
			in.edges[8][1] = 3;
			in.faces[1] = { { p, -3 * p * mirror, 0 }, 3, { 1, 8, -5 }, 0 };
			in.faces[4] = { { std::nextafter( p, 1.0f ), -3 * p * mirror, 0 }, 3, { 2, 6, -8 }, 0 };
		}
		REQUIRE( shape.Build( in ) && shape.IsSolid() );
		REQUIRE( shape.Shape()->GetCenterOfMass().IsClose( Vec3( .75f, mirror, .75f ) * SJ_METERS, 1.0e-12f ) );
		if ( fan )
		{
			// Just above the rank cutoff, a tiny plane correction can
			// imply a spurious half-unit slide along the shared edge.
			auto drift = in;
			drift.faces[4].normal[0] = p + 2.0e-6f;
			drift.faces[4].dist = drift.faces[4].normal[0] - p;
			REQUIRE( !shape.Build( drift ) );
		}
		in.vertices[4].xyz[1] += 0.02f * mirror;
		REQUIRE( !shape.Build( in ) );
	}
	return true;
}

bool BrushAndShell()
{
	idSJTraceShape shape;
	auto in = Box();
	in.type = 9;
	const float distances[] = { 0, 64, 6, 8, 6, 8 };
	for ( int i = 0; i < 6; ++i ) in.faces[i].dist = distances[i];
	// An off-plane corner and a spare point on a merged edge. The
	// collision surface must remain on the native brush plane.
	in.vertices[4].xyz[2] -= 0.007f;
	in.vertices[0].xyz[2] = in.vertices[1].xyz[2] = -0.005f;
	in.vertices[8] = { 0, -6, -0.005f };
	in.numVertices = 9;
	REQUIRE( shape.Build( in ) && shape.IsSolid() );
	const auto* original = shape.Shape();
	const auto max = original->GetCenterOfMass() + original->GetLocalBounds().mMax;
	REQUIRE( max.IsClose( Vec3( 8, 6, 64 ) * SJ_METERS, 1.0e-12f ) );
	// A redundant seam is left at the old endpoint height by Shrink.
	auto shrunk = Box();
	shrunk.type = 9;
	shrunk.numVertices = 9;
	shrunk.vertices[8] = { 0, -6, 0 };
	for ( int i = 0; i < 6; ++i ) shrunk.faces[i].dist = distances[i] - 0.25f;
	for ( int i = 0; i < 8; ++i )
	{
		auto& v = shrunk.vertices[i].xyz;
		v[0] += v[0] > 0 ? -0.25f : 0.25f;
		v[1] += v[1] > 0 ? -0.25f : 0.25f;
		v[2] += i < 4 ? 0.25f : -0.25f;
	}
	idSJTraceShape seam;
	REQUIRE( seam.Build( shrunk ) && seam.IsSolid() );
	shrunk.vertices[9] = { 0, 6.25f, -0.25f };
	shrunk.numVertices = 10;
	REQUIRE( !seam.Build( shrunk ) ); // The two spares imply different m.
	in.vertices[8].xyz[1] = -4;
	REQUIRE( !shape.Build( in ) && shape.Shape() == original );
	in.numVertices = 8;
	in.faces[1].dist = 65;
	REQUIRE( !shape.Build( in ) );
	in.faces[1].dist = std::numeric_limits<float>::quiet_NaN();
	REQUIRE( !shape.Build( in ) );

	// Alternating octahedron facets doubled in reverse have Euler
	// characteristic two and exactly paired edges, but leave four holes.
	sjTraceInput_t doubled = {};
	doubled.type = 2;
	doubled.convex = true;
	doubled.numVertices = 6;
	doubled.numEdges = 12;
	doubled.numFaces = 8;
	for ( int i = 0; i < 6; ++i ) doubled.vertices[i].xyz[i / 2] = i % 2 ? -1.0f : 1.0f;
	for ( int i = 0; i < 4; ++i )
	{
		const int a = i & 1, b = i >> 1, c = a ^ b;
		const int v[] = { a, 2 + b, 4 + c };
		const int e = 1 + 3 * i;
		for ( int j = 0; j < 3; ++j )
		{
			doubled.edges[e + j][0] = v[j];
			doubled.edges[e + j][1] = v[( j + 1 ) % 3];
		}
		auto& f = doubled.faces[2 * i];
		f = { { a ? -1.0f : 1.0f, b ? -1.0f : 1.0f, c ? -1.0f : 1.0f }, 3, { e, e + 1, e + 2 } };
		doubled.faces[2 * i + 1] = { { f.normal[0], f.normal[1], f.normal[2] }, 3, { -e - 2, -e - 1, -e } };
	}
	REQUIRE( !shape.Build( doubled ) && shape.Shape() == original );

	// BoxShape caps its radius at the thinnest half extent. Exercise
	// the actual GJK core, including the zero-thickness reduced axis.
	in = Box();
	for ( int i = 0; i < 8; ++i ) in.vertices[i].xyz[2] = i < 4 ? -0.025f : 0.025f;
	REQUIRE( shape.Build( in ) && shape.Shape()->GetSubType() == EShapeSubType::Box );
	const auto* box = static_cast<const BoxShape*>( shape.Shape() );
	ConvexShape::SupportBuffer buffer;
	const auto* core = box->GetSupportFunction( ConvexShape::ESupportMode::ExcludeConvexRadius, buffer, Vec3::sReplicate( 1 ) );
	REQUIRE( core->GetConvexRadius() == box->GetHalfExtent().GetZ() && core->GetSupport( Vec3::sAxisZ() ).GetZ() == 0 );
	return true;
}

int Ray( const idSJTraceShape& shape, float z )
{
	ClosestHitCollisionCollector<CastRayCollector> hit;
	RayCastSettings settings;
	settings.mBackFaceModeTriangles = EBackFaceMode::IgnoreBackFaces;
	shape.Shape()->CastRay( RayCast( Vec3( 1, 2, z ) * SJ_METERS, Vec3( 0, 0, -2 * z ) * SJ_METERS ), settings, {}, hit );
	return hit.HadHit() ? shape.Face( hit.mHit.mSubShapeID2, Vec3::sZero() ) : -1;
}

bool MeshPlanes()
{
	// A tapered solid whose native CM flag was cleared by a snapped
	// corner just over .01 u in front. Shrink changes the two cap vertex
	// heights by a different amount than their corresponding planes.
	auto in = Box();
	in.type = 9;
	in.convex = false;
	const float u = 1.0f / std::sqrt( 5.0f );
	for ( int i = 0; i < 8; ++i )
	{
		auto& v = in.vertices[i].xyz;
		const bool top = i >= 4;
		v[0] = std::copysign( ( top ? 7.0f : 5.0f ) - 0.5f * u, v[0] );
		v[1] = std::copysign( ( top ? 5.0f : 3.0f ) - 0.5f * u, v[1] );
		v[2] = ( top ? 1.75f : -1.75f ) + 0.5f * u;
	}
	in.vertices[0].xyz[0] -= 0.02f;
	in.faces[0].dist = in.faces[1].dist = 1.75f;
	for ( int i = 2; i < 6; ++i )
	{
		auto& f = in.faces[i];
		f.normal[0] *= 2 * u;
		f.normal[1] *= 2 * u;
		f.normal[2] = -u;
		f.dist = ( i % 2 ? 12.0f : 8.0f ) * u - 0.25f;
	}

	idSJTraceShape shape;
	REQUIRE( shape.Build( in ) && !shape.IsSolid() && shape.Shape()->GetSubType() == EShapeSubType::Mesh );
	REQUIRE( Ray( shape, 5 ) == 1 && Ray( shape, -5 ) == 0 );
	const auto bounds = shape.Shape()->GetLocalBounds();
	REQUIRE( std::abs( bounds.mMax.GetZ() / SJ_METERS - 1.75f ) < .001f );
	REQUIRE( std::abs( bounds.mMin.GetZ() / SJ_METERS + 1.75f ) < .001f );
	in.convex = true;
	REQUIRE( !shape.Build( in ) ); // The original solid gate stays strict.
	in.convex = false;
	in.faces[3].dist += 1;
	REQUIRE( shape.Build( in ) && !shape.IsSolid() );
	REQUIRE( std::abs( shape.Shape()->GetLocalBounds().mMax.GetZ() / SJ_METERS - in.vertices[4].xyz[2] ) < .001f );
	return true;
}

bool Surfaces()
{
	idSJTraceShape shape;
	auto in = Box();
	in.type = 7;
	in.convex = false;
	in.numVertices = in.numEdges = 4;
	in.numFaces = 2;
	in.faces[1] = { { 0, 0, 1 }, 4, { 1, 2, 3, 4 } };
	REQUIRE( shape.Build( in ) && !shape.IsSolid() );
	REQUIRE( Ray( shape, 2 ) == 1 && Ray( shape, -2 ) == 0 );
	in.faces[1].normal[2] = -1;
	REQUIRE( !shape.Build( in ) && Ray( shape, 2 ) == 1 );
	in.type = 9;
	in.numFaces = 1;
	REQUIRE( shape.Build( in ) && Ray( shape, 2 ) == -1 && Ray( shape, -2 ) == 0 );
	in = Box();
	in.type = 9;
	in.convex = false;
	REQUIRE( shape.Build( in ) && !shape.IsSolid() && shape.Shape()->GetSubType() == EShapeSubType::Mesh );
	in = Box();
	in.type = 8;
	in.convex = false;
	// Native VolumeFromPolygon stores the generated reverse side in
	// increasing slot order. Use top as the source instead of bottom.
	for ( int i = 0; i < 8; ++i ) in.vertices[i].xyz[2] *= -1;
	in.faces[0] = { { 0, 0, 1 }, 4, { 1, 2, 3, 4 } };
	in.faces[1] = { { 0, 0, -1 }, 4, { -5, -6, -7, -8 } };
	for ( int i = 0; i < 4; ++i )
	{
		auto& f = in.faces[2 + i];
		f = { { f.normal[0], f.normal[1], 0 }, 4, { -( i + 1 ), 9 + i, 5 + i, -( 9 + ( i + 1 ) % 4 ) } };
	}
	REQUIRE( shape.Build( in ) && shape.IsSolid() );
	return true;
}

bool Invalid()
{
	idSJTraceShape shape;
	const auto box = Box();
	REQUIRE( shape.Build( box ) );
	const auto* original = shape.Shape();
	auto reject = [&]( sjTraceInput_t bad )
	{
		return !shape.Build( bad ) && *shape.LastError() && shape.Shape() == original && shape.Face( {}, Vec3::sAxisZ() ) == 1;
	};
	auto in = box;
	in.type = 0;
	REQUIRE( reject( in ) );
	in = box; in.numVertices = 33;
	REQUIRE( reject( in ) );
	in = box; in.numEdges = 33;
	REQUIRE( reject( in ) );
	in = box; in.numFaces = 17;
	REQUIRE( reject( in ) );
	in = box; in.faces[0].numEdges = 17;
	REQUIRE( reject( in ) );
	for ( int bad : { 0, 13, -13, std::numeric_limits<int>::min(), -3, 4 } )
	{
		in = box; in.faces[0].edges[0] = bad;
		REQUIRE( reject( in ) );
	}
	in = box; in.edges[2][1] = 8;
	REQUIRE( reject( in ) );
	in = box; in.vertices[0] = in.vertices[2];
	REQUIRE( reject( in ) );
	in = box; in.vertices[1].xyz[0] = std::numeric_limits<float>::quiet_NaN();
	REQUIRE( reject( in ) );
	in = box; in.faces[3].normal[1] = std::numeric_limits<float>::infinity();
	REQUIRE( reject( in ) );
	in = box; in.faces[0].normal[2] = 1;
	REQUIRE( reject( in ) );
	in = box; in.vertices[0].xyz[2] = 20;
	REQUIRE( reject( in ) );
	in = box; in.faces[2] = in.faces[4];
	REQUIRE( reject( in ) );
	in = box; in.convex = false;
	REQUIRE( reject( in ) );
	return true;
}
}

int main()
{
	idSJRuntime runtime;
	if ( !runtime.Init( 1 ) ) return 1;
	const bool fan = ObliqueSplits( true ), split = ObliqueSplits( false );
	if ( !fan || !split || !Solids( runtime ) || !BrushAndShell() || !MeshPlanes() || !Surfaces() || !Invalid() ) return 1;
	if ( !runtime.Shutdown() ) return 1;
	puts( "TraceShapeTest passed, solids, shells, shrink, support, provenance and invalid inputs" );
	return 0;
}
