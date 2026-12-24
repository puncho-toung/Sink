#include "SJ_TraceShape.h"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SubShapeID.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace
{
using namespace JPH;

// Numeric traceModel_t values. The Jolt library does not include idLib.
constexpr int BOX = 1, POLYGON = 7, POLYGON_VOLUME = 8, CUSTOM = 9;

bool Valid( float value )
{
	// Test before DAZ can silently turn a denormal into zero.
	unsigned bits;
	memcpy( &bits, &value, sizeof( bits ) );
	bits &= 0x7fffffffU;
	return !bits || ( bits >= 0x00800000U && bits < 0x7f800000U );
}

// SetupTrmModel uses the original face planes as its convex brush.
// CM snapping and Shrink() can leave the copied corners off those planes.
// Recover each corner from its best-conditioned incident triple. A missing
// intersection, a changed incidence or a failed support test is an error.
bool BrushCorners( const sjTraceInput_t& in, const unsigned* incident, DVec3* points, double tolerance )
{
	constexpr double limit = 65504.0 / SJ_METERS;
	double minShrink = -limit, maxShrink = limit;
	// Intersect the feasible interval for lower <= slope * m <= upper.
	auto constrain = [&]( double slope, double lower, double upper )
	{
		if ( slope == 0 ) return lower <= 0 && upper >= 0;
		double& high = slope > 0 ? maxShrink : minShrink;
		double& low = slope > 0 ? minShrink : maxShrink;
		if ( high * slope > upper ) high = upper / slope;
		if ( low * slope < lower ) low = lower / slope;
		return minShrink <= maxShrink;
	};
	DVec3 normals[16], shifts[32];
	int spare = -1;
	for ( int i = 0; i < in.numFaces; ++i )
	{
		const auto& f = in.faces[i];
		normals[i] = DVec3( f.normal[0], f.normal[1], f.normal[2] );
		if ( !Valid( f.dist ) || !normals[i].IsNormalized( 1.0e-4 ) ) return false;
	}
	for ( int v = 0; v < in.numVertices; ++v )
	{
		if ( !incident[v] )
		{
			spare = v;
			continue;
		}
		int ids[16], n = 0;
		auto sum = DVec3::sZero();
		for ( int i = 0; i < in.numFaces; ++i )
		{
			if ( !( incident[v] & ( 1U << i ) ) ) continue;
			ids[n++] = i;
			sum += normals[i];
		}
		shifts[v] = sum;
		// The planes were rounded to float independently. A determinant
		// at that precision cannot locate a split along its edge. Keep
		// the original point unless a triple resolves all three axes.
		double best = 8 * FLT_EPSILON;
		auto corner = points[v], cornerShift = sum;
		for ( int a = 0; a < n; ++a )
		for ( int b = a + 1; b < n; ++b )
		for ( int c = b + 1; c < n; ++c )
		{
			const int i = ids[a], j = ids[b], k = ids[c];
			const auto cross = normals[j].Cross( normals[k] );
			const double det = normals[i].Dot( cross );
			if ( std::abs( det ) <= best ) continue;
			best = std::abs( det );
			const auto bCross = normals[k].Cross( normals[i] ), cCross = normals[i].Cross( normals[j] );
			corner = ( cross * in.faces[i].dist + bCross * in.faces[j].dist + cCross * in.faces[k].dist ) / det;
			cornerShift = ( cross + bCross + cCross ) / det;
		}
		// Small plane residuals alone cannot bound tangential drift.
		// Undo the same m on the three planes and the source point.
		// Their pre-shrink difference must fit CM snap/reuse per axis.
		for ( int k = 0; k < 3; ++k )
		{
			if ( !( std::abs( corner[k] ) <= limit ) ) return false;
			const double offset = corner[k] - points[v][k];
			if ( !constrain( cornerShift[k] - sum[k], -0.11 - tolerance - offset, 0.11 + tolerance - offset ) ) return false;
		}
		for ( int j = 0; j < v; ++j )
			if ( incident[j] && ( points[j] - corner ).Length() <= tolerance ) return false;

		for ( int i = 0; i < in.numFaces; ++i )
		{
			const auto normal = normals[i];
			const double dist = in.faces[i].dist;
			const bool onFace = ( incident[v] & ( 1U << i ) ) != 0;
			const double planeError = normal.Dot( corner ) - dist;
			if ( planeError > tolerance || ( onFace && planeError < -tolerance ) ) return false;

			// Require one common native clipshrink for the entire source.
			// Before Shrink(m), x was x' + m * sum(incident normals)
			// and d was d' + m. Only TrmFromModel's convex flag proves
			// the .01 u front bound. For mesh reconstruction GetVertex
			// can snap .01 and reuse .1 u per axis in either direction.
			const double error = normal.Dot( points[v] ) - dist;
			const double slope = normal.Dot( sum ) - 1;
			const double snap = 0.11 * ( std::abs( normal[0] ) + std::abs( normal[1] ) + std::abs( normal[2] ) );
			const double upper = ( in.convex ? 0.01 : snap ) + tolerance - error;
			const double lower = -snap - tolerance - error;
			if ( !constrain( slope, onFace ? lower : -DBL_MAX, upper ) ) return false;
		}
		points[v] = corner;
	}
	// Moveable and MoveableItem shrink in multiples of CM_CLIP_EPSILON.
	if ( std::ceil( 4 * minShrink ) > std::floor( 4 * maxShrink ) ) return false;
	if ( spare < 0 ) return true;

	// CM merging may leave unused points on old edges. Shrink moves
	// only referenced corners. Require all spares on pre-shrink edges
	// for the same feasible m, without scanning a potentially huge range.
	auto seams = [&]( double m )
	{
		if ( m < minShrink || m > maxShrink ) return false;
		DVec3 before[32];
		for ( int i = 0; i < in.numVertices; ++i )
		{
			if ( !incident[i] ) continue;
			const auto& xyz = in.vertices[i].xyz;
			before[i] = DVec3( xyz[0], xyz[1], xyz[2] ) + shifts[i] * m;
		}
		for ( int i = 0; i < in.numVertices; ++i )
		{
			if ( incident[i] ) continue;
			bool found = false;
			for ( int j = 1; j <= in.numEdges; ++j )
			{
				const auto a = before[in.edges[j][0]], d = before[in.edges[j][1]] - a;
				const auto delta = points[i] - a;
				if ( d.LengthSq() == 0 ) continue;
				const double t = delta.Dot( d ) / d.LengthSq();
				if ( t > 0 && t < 1 && ( delta - d * t ).Length() <= tolerance )
				{
					found = true;
					break;
				}
			}
			if ( !found ) return false;
		}
		return true;
	};
	if ( seams( 0 ) ) return true;
	// A spare on an old edge satisfies n dot x = d' + m on its
	// incident planes up to snap/reuse (< .25 u for a unit normal).
	for ( int i = 0; i < in.numFaces; ++i )
	{
		const double estimate = normals[i].Dot( points[spare] ) - in.faces[i].dist;
		const double m = std::floor( 4 * estimate ) * 0.25;
		if ( seams( m ) || seams( m + 0.25 ) ) return true;
	}
	return false;
}

// A closed shell alone does not authorize filling its convex hull. Each
// oriented plane must support all vertices and every projected edge must
// support its entire face (a local turn test would accept a star).
bool Supports( const DVec3* points, int count, const unsigned* incident, const unsigned* loop, int n,
			   DVec3& normal, double tolerance, int& sense )
{
	// Shrink() moves corners by the sum of incident normals without
	// updating face directions. Use the current loop for the plane and
	// the supplied normal only to choose the outward sense.
	const auto origin = points[loop[0]];
	DVec3 area = DVec3::sZero();
	for ( int j = 1; j + 1 < n; ++j )
		area += ( points[loop[j]] - origin ).Cross( points[loop[j + 1]] - origin );
	const double orientation = area.Dot( normal );
	// CM and procedural loops can use opposite conventions, but a
	// single closed shell cannot change winding sense between faces.
	if ( orientation == 0 || sense * orientation < 0 ) return false;
	sense = orientation > 0 ? 1 : -1;
	normal = sense > 0 ? area.Normalized() : -area.Normalized();
	// Rotations are rounded in the native (possibly offset) float frame.
	// This allowance affects certification only, never hull simplification.
	for ( int k = 0; k < 3; ++k ) tolerance += FLT_EPSILON * std::abs( origin[k] * normal[k] );
	bool depth = false;
	for ( int i = 0; i < count; ++i )
	{
		if ( !incident[i] ) continue;
		const double h = normal.Dot( points[i] - origin );
		if ( h > tolerance ) return false;
		if ( h < -tolerance ) depth = true;
	}
	if ( !depth ) return false;

	for ( int i = 0; i < n; ++i )
	{
		const auto a = points[loop[i]];
		if ( std::abs( normal.Dot( a - origin ) ) > tolerance ) return false;
		const auto side = normal.Cross( points[loop[( i + 1 ) % n]] - a );
		// A rounded edge split can land on either side of the line.
		// Compare perpendicular distance, and require a strict interior
		// witness on every edge so a collapsed or reversed run fails.
		const double band = tolerance * side.Length();
		bool interior = false;
		for ( int j = 0; j < n; ++j )
		{
			if ( j == i || j == ( i + 1 ) % n ) continue;
			const double d = sense * side.Dot( points[loop[j]] - a );
			if ( d < -band ) return false;
			if ( d > band ) interior = true;
		}
		if ( !interior ) return false;
	}
	return true;
}
}

bool idSJTraceShape::Build( const sjTraceInput_t& in )
{
	idSJFloatScope fp;
	auto reject = [&]( const char* reason ) { error = reason; return false; };
	const int nv = in.numVertices, ne = in.numEdges, nf = in.numFaces;
	if ( in.type < BOX || in.type > CUSTOM || nv < 3 || nv > 32 || ne < 3 || ne > 32 || nf < 1 || nf > 16 )
		return reject( "invalid trace type or count" );

	const bool flat = in.type == POLYGON;
	const bool volume = !flat && ( in.type != CUSTOM || in.convex );
	const bool brush = in.type == CUSTOM && in.convex;
	if ( flat && ( nf != 2 || ne != nv || in.convex ) ) return reject( "invalid trace polygon" );
	if ( volume && ( ( !in.convex && in.type != POLYGON_VOLUME ) || nv < 4 || nf < 4 ) )
		return reject( "invalid trace solid topology" );

	DVec3 points[32];
	DVec3 lo, hi;
	for ( int i = 0; i < nv; ++i )
	{
		const auto& v = in.vertices[i].xyz;
		for ( float x : v )
			if ( !Valid( x ) || std::abs( x ) * SJ_METERS > 65504.0f ) return reject( "invalid trace vertex" );
		points[i] = DVec3( v[0], v[1], v[2] );
		for ( int j = 0; j < i; ++j )
			if ( points[j] == points[i] ) return reject( "duplicate trace vertex" );
		lo = i ? DVec3::sMin( lo, points[i] ) : points[i];
		hi = i ? DVec3::sMax( hi, points[i] ) : points[i];
	}
	const double tolerance = 0x1p-20 * std::max( 1.0, ( hi - lo ).Length() );
	bool referenced[32] = {};
	for ( int i = 1; i <= ne; ++i )
	{
		const int a = in.edges[i][0], b = in.edges[i][1];
		if ( a < 0 || b < 0 || a >= nv || b >= nv || a == b ) return reject( "invalid trace edge endpoints" );
		for ( int j = 1; j < i; ++j )
		{
			const int c = in.edges[j][0], d = in.edges[j][1];
			if ( ( a == c && b == d ) || ( a == d && b == c ) ) return reject( "duplicate trace edge" );
		}
		referenced[a] = referenced[b] = true;
	}
	int active = nv;
	for ( int i = 0; i < nv; ++i )
	{
		if ( referenced[i] ) continue;
		if ( !brush ) return reject( "unused trace vertex" );
		--active;
	}
	if ( volume && active - ne + nf != 2 ) return reject( "invalid trace solid topology" );

	unsigned incident[32] = {};
	unsigned used[33][2] = {};
	unsigned indices[16 * 16], count = 0;
	sjMapPolygon_t polygons[16];
	Vec3 directions[16];
	for ( int i = 0; i < nf; ++i )
	{
		const auto& f = in.faces[i];
		if ( f.numEdges < 3 || f.numEdges > 16 ) return reject( "invalid trace face size" );
		for ( float x : f.normal )
			if ( !Valid( x ) ) return reject( "invalid trace normal" );
		DVec3 normal( f.normal[0], f.normal[1], f.normal[2] );
		if ( normal.LengthSq() == 0 ) return reject( "zero trace normal" );
		normal = normal.Normalized();
		polygons[i] = { count, unsigned( f.numEdges ), unsigned( i ), 0, 0, { f.normal[0], f.normal[1], f.normal[2] } };

		int first = -1, end = -1;
		unsigned corners = 0;
		// VolumeFromPolygon stores the generated back as -N-1,
		// -N-2, ... instead of walking those edges in reverse.
		bool back = in.type == POLYGON_VOLUME && i == 1;
		for ( int j = 0; back && j < f.numEdges; ++j ) back = f.edges[j] == -( f.numEdges + j + 1 );
		for ( int j = 0; j < f.numEdges; ++j )
		{
			const int s = f.edges[back ? f.numEdges - 1 - j : j];
			if ( s == 0 || s < -ne || s > ne ) return reject( "invalid signed trace edge" );
			const int e = std::abs( s );
			const int a = in.edges[e][s < 0], b = in.edges[e][s > 0];
			if ( ( j && end != a ) || ( corners & ( 1U << a ) ) ) return reject( "broken trace face loop" );
			if ( used[e][s < 0] ) return reject( "repeated directed trace edge" );
			used[e][s < 0] = 1U << i;
			corners |= 1U << a;
			incident[a] |= 1U << i;
			if ( !j ) first = a;
			end = b;
			indices[count++] = unsigned( a );
		}
		if ( first != end ) return reject( "open trace face loop" );
		directions[i] = Vec3( normal );
	}
	bool closed = active >= 4 && nf >= 4 && active - ne + nf == 2;
	for ( int i = 1; i <= ne; ++i )
	{
		if ( !used[i][0] && !used[i][1] ) return reject( "unused trace edge" );
		if ( !used[i][0] || !used[i][1] )
		{
			if ( volume || flat ) return reject( "unpaired trace edge" );
			closed = false;
		}
	}
	if ( closed )
	{
		unsigned connected = 1;
		for ( int pass = 0; pass < nf; ++pass )
		{
			const unsigned old = connected;
			for ( int j = 1; j <= ne; ++j )
			{
				const unsigned pair = used[j][0] | used[j][1];
				if ( pair & connected ) connected |= pair;
			}
			if ( old == connected ) break;
		}
		closed = connected == ( 1U << nf ) - 1;
	}
	if ( volume && !closed ) return reject( "disconnected trace solid" );

	// A custom trace can miss CM's convex flag solely due to a snapped
	// corner. Recover its surfaces only with a complete brush certificate.
	// It stays an oriented mesh. A genuine concavity retains its own loops.
	bool certified = closed;
	if ( certified && in.type == CUSTOM ) certified = BrushCorners( in, incident, points, tolerance );
	int sense = 0;
	for ( int i = 0; certified && i < nf; ++i )
	{
		DVec3 normal( directions[i] );
		certified = Supports( points, nv, incident, indices + polygons[i].firstIndex,
			in.faces[i].numEdges, normal, tolerance, sense );
		if ( !brush ) directions[i] = Vec3( normal );
	}
	if ( !volume )
	{
		if ( flat && !directions[0].IsClose( -directions[1], 1.0e-8f ) ) return reject( "trace polygon has no reverse normal" );
		sjMeshStats_t stats;
		sjMapInput_t input = { in.vertices, indices, polygons, unsigned( nv ), count, unsigned( nf ) };
		sjMapVertex_t recovered[32];
		if ( certified )
		{
			for ( int i = 0; i < nv; ++i )
				for ( int j = 0; j < 3; ++j ) recovered[i].xyz[j] = float( points[i][j] );
			input.vertices = recovered;
		}
		if ( !mesh.Build( input, stats ) )
		{
			input.vertices = in.vertices;
			if ( !certified || !mesh.Build( input, stats ) ) return reject( mesh.LastError() );
		}
		solid = nullptr;
		numNormals = 0;
		error = "";
		return true;
	}
	if ( !certified ) return reject( "trace face does not support convex volume" );
	if ( brush )
	{
		lo = hi = points[indices[0]];
		for ( int i = 0; i < nv; ++i )
		{
			if ( !referenced[i] ) continue;
			lo = DVec3::sMin( lo, points[i] );
			hi = DVec3::sMax( hi, points[i] );
		}
	}

	// Rotate() retains TRM_BOX and Shrink() may leave stale bounds. Only
	// eight distinct actual axis-aligned corners certify a Jolt box.
	bool box = in.type == BOX && nv == 8 && ne == 12 && nf == 6;
	for ( int i = 0; box && i < nv; ++i )
		for ( int j = 0; j < 3; ++j )
			if ( points[i][j] != lo[j] && points[i][j] != hi[j] ) box = false;

	const auto center = ( lo + hi ) * 0.5;
	ShapeRefC next;
	if ( box )
	{
		const Vec3 half( ( hi - lo ) * ( 0.5 * SJ_METERS ) );
		if ( half.ReduceMin() <= 0 ) return reject( "collapsed trace box" );
		next = new BoxShape( half, SJ_RADIUS );
	}
	else
	{
		// Recenter before narrowing so distant offsets do not enlarge
		// Jolt's coplanar tolerance. Keep the hull's actual mass center.
		ConvexHullShapeSettings hull;
		hull.mPoints.reserve( nv );
		for ( int i = 0; i < nv; ++i )
			if ( referenced[i] ) hull.mPoints.emplace_back( ( points[i] - center ) * SJ_METERS );
		hull.mMaxConvexRadius = SJ_RADIUS;
		hull.mMaxErrorConvexRadius = SJ_RADIUS;
		hull.mHullTolerance = float( tolerance * SJ_METERS );
		const auto result = hull.Create();
		if ( result.HasError() ) return reject( "Jolt rejected trace hull" );
		next = result.Get();
	}
	if ( !( next->GetVolume() > 0 ) || !( next->GetInnerRadius() > 0 ) )
		return reject( "collapsed trace solid" );
	const Vec3 offset( center * SJ_METERS );
	if ( offset != Vec3::sZero() ) next = new RotatedTranslatedShape( offset, Quat::sIdentity(), next.GetPtr() );

	solid = std::move( next );
	mesh = idSJWorldMesh();
	numNormals = nf;
	std::copy_n( directions, nf, normals );
	error = "";
	return true;
}

int idSJTraceShape::Face( JPH::SubShapeID id, JPH::Vec3Arg modelNormal ) const
{
	if ( !solid )
	{
		const auto* p = mesh.Source( id );
		return p ? int( p->polygonID ) : -1;
	}
	int face = -1;
	for ( int i = 0; i < numNormals; ++i )
	{
		if ( !normals[i].IsClose( modelNormal, 1.0e-8f ) ) continue;
		if ( face != -1 ) return -1;
		face = i;
	}
	return face;
}
