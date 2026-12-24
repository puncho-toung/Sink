#include "SJ_WorldMesh.h"

#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SubShapeID.h>
#include <Jolt/AABBTree/TriangleCodec/TriangleCodecIndexed8BitPackSOA4Flags.h>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <Jolt/Core/StaticArray.h>
#include <Jolt/Core/UnorderedMap.h>

namespace
{
using point_t = std::array<float, 3>;
using loop_t = std::vector<unsigned>;

// Hashes accelerate lookup only. Key equality is exact and all output
// ordering follows the input, independent of bucket order or collisions.
struct keyHash_t
{
	template<class T>
	JPH::uint64 operator()( const T& key ) const
	{
		return JPH::HashBytes( key.data(), unsigned( key.size() * sizeof( key[0] ) ) );
	}
};

// A bit test before arithmetic keeps DAZ from silently welding a denormal
// to zero. CM vertices with either sign of zero denote the same point.
bool Valid( float x )
{
	unsigned bits;
	memcpy( &bits, &x, sizeof( bits ) );
	bits &= 0x7fffffffU;
	return !bits || ( bits >= 0x00800000U && bits < 0x7f800000U );
}

// Every pair product of binary32 inputs is exact in binary64. TwoSum
// retains their low parts, including cancellation at extreme scales.
template<int N>
struct expansion_t
{
	double parts[N];
	int count = 0;

	void Add( double q )
	{
		int out = 0;
		for ( int i = 0; i < count; ++i )
		{
			const double sum = q + parts[i], p = sum - q;
			const double err = ( q - ( sum - p ) ) + ( parts[i] - p );
			if ( err != 0 ) parts[out++] = err;
			q = sum;
		}
		if ( q != 0 ) parts[out++] = q;
		count = out;
	}
};

int CrossSign( const point_t& a, const point_t& b, const point_t& c, const point_t& d, int x, int y )
{
	const double l = ( double( b[x] ) - a[x] ) * ( double( d[y] ) - c[y] );
	const double r = ( double( b[y] ) - a[y] ) * ( double( d[x] ) - c[x] );
	if ( std::abs( l - r ) > 8 * DBL_EPSILON * ( std::abs( l ) + std::abs( r ) ) ) return l > r ? 1 : -1;
	expansion_t<8> sum;
	sum.Add( double( b[x] ) * d[y] );
	sum.Add( -double( b[x] ) * c[y] );
	sum.Add( -double( a[x] ) * d[y] );
	sum.Add( double( a[x] ) * c[y] );
	sum.Add( -double( b[y] ) * d[x] );
	sum.Add( double( b[y] ) * c[x] );
	sum.Add( double( a[y] ) * d[x] );
	sum.Add( -double( a[y] ) * c[x] );
	return sum.count ? ( sum.parts[sum.count - 1] > 0 ? 1 : -1 ) : 0;
}

int Turn( const point_t& a, const point_t& b, const point_t& c, int axis )
{
	return CrossSign( a, b, a, c, ( axis + 1 ) % 3, ( axis + 2 ) % 3 );
}

#include "SJ_Seams.inl"
#include "SJ_Sheets.inl"

struct cook_t
{
	JPH::UnorderedMap<point_t, unsigned, keyHash_t> weld;
	std::vector<point_t> points;
	JPH::UnorderedMap<loop_t, unsigned, keyHash_t> footprints;
	std::vector<sjMapPolygon_t> sources;
	std::vector<unsigned> opposite;
	bool hasPairs = false;
	struct merged_t { unsigned first, count; };
	JPH::UnorderedMap<unsigned, merged_t> mergedFaces;
	std::vector<std::pair<unsigned, sjMapPolygon_t>> aliases;
	JPH::MeshShapeSettings mesh;
	seams_t seams{ points, mesh.mIndexedTriangles, opposite, sources };

	// Only exceptional merged entity faces reach this path. Try a fan
	// first, then split into smaller contiguous polygons. A single fan
	// may be impossible when both opposite edges retain seam vertices.
	// One memoized split per interval bounds the search to O(n^3), n<=64.
	bool AddMerged( const JPH::StaticArray<unsigned, 64>& loop, const sjMapPolygon_t& p, int axis, unsigned source, merged_t back )
	{
		const auto normal = JPH::DVec3( p.normal[0], p.normal[1], p.normal[2] ).Normalized();
		const unsigned n = unsigned( loop.size() );
		if ( mesh.mIndexedTriangles.size() > INT32_MAX - ( n - 2 ) ) return false;
		const unsigned first = unsigned( mesh.mIndexedTriangles.size() );
		auto point = [&]( unsigned i )
		{
			const auto& v = points[loop[i]];
			return JPH::DVec3( v[0], v[1], v[2] );
		};
		auto valid = [&]( unsigned a, unsigned b, unsigned c )
		{
			if ( !Turn( points[loop[a]], points[loop[b]], points[loop[c]], axis ) ) return false;
			const auto cross = ( point( b ) - point( a ) ).Cross( point( c ) - point( a ) );
			if ( cross.LengthSq() == 0 ) return false;
			const auto delta = ( cross.Normalized() - normal ).Abs();
			return delta[0] <= .01 && delta[1] <= .01 && delta[2] <= .01;
		};
		auto emit = [&]( unsigned a, unsigned b, unsigned c )
		{
			const unsigned index = unsigned( mesh.mIndexedTriangles.size() );
			mesh.mIndexedTriangles.emplace_back( loop[a], loop[b], loop[c], 0, source );
			if ( ( a + 1 ) % n == b ) seams.Add( index, 0 );
			if ( ( b + 1 ) % n == c ) seams.Add( index, 1 );
			if ( ( c + 1 ) % n == a ) seams.Add( index, 2 );
		};
		if ( back.count )
		{
			// A reversed sheet must use precisely the same physical
			// diagonals. Validate each against this front's own normal.
			if ( back.count != n - 2 ) return false;
			for ( unsigned i = 0; i < back.count; ++i )
			{
				const auto& t = mesh.mIndexedTriangles[back.first + i];
				unsigned local[3];
				for ( unsigned k = 0; k < 3; ++k )
				{
					auto it = std::find( loop.begin(), loop.end(), t.mIdx[2 - k] );
					if ( it == loop.end() ) return false;
					local[k] = unsigned( it - loop.begin() );
				}
				if ( !valid( local[0], local[1], local[2] ) ) return false;
				emit( local[0], local[1], local[2] );
			}
			return true;
		}

		// A zero entry means unsolved, 255 means no valid subdivision.
		// All interior split indices are in [1, 62].
		unsigned char split[64][64] = {};
		auto solve = [&]( auto&& self, unsigned a, unsigned c ) -> bool
		{
			if ( c == a + 1 ) return true;
			auto& choice = split[a][c];
			if ( choice ) return choice != 255;
			for ( unsigned b = c - 1; b > a; --b )
			{
				if ( valid( a, b, c ) && self( self, a, b ) && self( self, b, c ) )
				{
					choice = static_cast<unsigned char>( b );
					return true;
				}
			}
			choice = 255;
			return false;
		};
		if ( !solve( solve, 0, n - 1 ) ) return false;
		auto publish = [&]( auto&& self, unsigned a, unsigned c ) -> void
		{
			if ( c == a + 1 ) return;
			const unsigned b = split[a][c];
			self( self, a, b );
			self( self, b, c );
			emit( a, b, c );
		};
		publish( publish, 0, n - 1 );
		mergedFaces.try_emplace( source, merged_t{ first, n - 2 } );
		return true;
	}

	const char* Add( const sjMapInput_t& in, const sjMapPolygon_t& p, sjMeshStats_t& stats, bool entity )
	{
		if ( p.numIndices < 3 || p.numIndices > 64 || p.firstIndex > in.numIndices || p.numIndices > in.numIndices - p.firstIndex )
			return "invalid CM polygon index span";
		int axis = 0;
		double norm2 = 0;
		for ( int k = 0; k < 3; ++k )
		{
			if ( !Valid( p.normal[k] ) ) return "invalid CM normal";
			if ( std::abs( p.normal[k] ) > std::abs( p.normal[axis] ) ) axis = k;
			norm2 += double( p.normal[k] ) * p.normal[k];
		}
		if ( norm2 == 0 ) return "zero CM normal";
		const size_t pointStart = points.size();
		JPH::StaticArray<unsigned, 64> loop;
		double lo = DBL_MAX, hi = -DBL_MAX;
		for ( unsigned i = 0; i < p.numIndices; ++i )
		{
			const unsigned index = in.indices[p.firstIndex + i];
			if ( index >= in.numVertices ) return "CM vertex out of range";
			point_t v;
			double h = 0;
			for ( int k = 0; k < 3; ++k )
			{
				const float f = in.vertices[index].xyz[k];
				if ( !Valid( f ) || std::abs( f ) * SJ_METERS > 65504.0f ) return "invalid or out-of-range mesh coordinate";
				v[k] = f == 0 ? 0 : f;
				h += double( v[k] ) * p.normal[k];
			}
			lo = std::min( lo, h );
			hi = std::max( hi, h );
			const auto entry = weld.try_emplace( v, unsigned( points.size() ) );
			if ( entry.second ) points.push_back( v );
			const unsigned id = entry.first->second;
			if ( std::find( loop.begin(), loop.end(), id ) != loop.end() ) return "repeated CM corner";
			loop.push_back( id );
		}
		// CreatePatchPolygons accepts a fourth corner within 0.1 u of
		// the other three. GetVertex then snaps by 0.01 u and reuses
		// vertices within 0.1 u per component. Both extrema can move.
		// Bound the change in projected span without moving any corner.
		const double l1 = std::abs( double( p.normal[0] ) ) + std::abs( double( p.normal[1] ) ) + std::abs( double( p.normal[2] ) );
		const bool merged = hi - lo > 0.1f * std::sqrt( norm2 ) + 2 * ( 0.01f + 0.1f ) * l1;
		if ( merged && !entity ) return "CM vertex span exceeds patch and vertex reuse bounds";

		// Every boundary edge must support every corner. A local turn check
		// alone would admit self-intersecting star windings.
		int sign = 0;
		const unsigned n = p.numIndices;
		for ( unsigned i = 0; i < n; ++i )
		{
			const auto& a = points[loop[i]];
			const auto& b = points[loop[( i + 1 ) % n]];
			const int x = ( axis + 1 ) % 3, y = ( axis + 2 ) % 3;
			if ( a[x] == b[x] && a[y] == b[y] ) return "collapsed projected edge";
			for ( unsigned j = 2; j < n; ++j )
			{
				const int turn = Turn( a, b, points[loop[( i + j ) % n]], axis );
				if ( turn && sign && turn != sign ) return "nonconvex or crossed CM winding";
				if ( turn ) sign = turn;
			}
		}
		if ( !sign )
		{
			// Legacy model merges can leave zero-area records. Prove
			// collinearity in 3D before excluding one from entity contacts.
			if ( !entity ) return "collinear CM polygon";
			for ( unsigned j = 2; j < n; ++j )
				for ( int k = 0; k < 3; ++k )
					if ( Turn( points[loop[0]], points[loop[1]], points[loop[j]], k ) )
						return "CM polygon perpendicular to its normal";
			while ( points.size() > pointStart )
			{
				weld.erase( points.back() );
				points.pop_back();
			}
			++stats.degenerate;
			return nullptr;
		}
		if ( sign != ( p.normal[axis] > 0 ? 1 : -1 ) ) std::reverse( loop.begin(), loop.end() );
		auto least = [&]( unsigned a, unsigned b ) { return points[a] < points[b]; };
		std::rotate( loop.begin(), std::min_element( loop.begin(), loop.end(), least ), loop.end() );

		// The key ignores only exact straight-through boundary subdivisions.
		// Opposing fronts remain distinct because Jolt simulates one side.
		loop_t key;
		key.reserve( n );
		for ( unsigned i = 0; i < n; ++i )
		{
			const auto& a = points[loop[( i + n - 1 ) % n]];
			const auto& b = points[loop[i]];
			const auto& c = points[loop[( i + 1 ) % n]];
			if ( Turn( a, b, c, axis ) || Turn( a, b, c, ( axis + 1 ) % 3 ) || Turn( a, b, c, ( axis + 2 ) % 3 ) )
				key.push_back( loop[i] );
		}
		// The host has already applied the fixed world mask. One physical
		// skin per front, attributed to the lowest included native ID.
		const unsigned source = unsigned( sources.size() );
		// Pair only exact opposite footprints. Reversal leaves the
		// canonical first corner in place. Save the index before insert
		// since a hash-table resize can invalidate the iterator.
		std::reverse( key.begin() + 1, key.end() );
		const auto other = footprints.find( key );
		const unsigned mate = other == footprints.end() ? ~0U : other->second;
		std::reverse( key.begin() + 1, key.end() );
		const auto owner = footprints.try_emplace( std::move( key ), source );
		if ( !owner.second )
		{
			const auto& first = sources[owner.first->second];
			if ( first.materialID != p.materialID || first.contents != p.contents )
			{
				++stats.conflicting;
				if ( first.contents != p.contents ) aliases.emplace_back( owner.first->second, p );
			}
			// Discard any subdivisions contributed only by a duplicate.
			while ( points.size() > pointStart )
			{
				weld.erase( points.back() );
				points.pop_back();
			}
			++stats.duplicates;
			return nullptr;
		}

		opposite.push_back( mate );
		if ( mate != ~0U )
		{
			opposite[mate] = source;
			hasPairs = true;
		}

		// TryMergePolygons can keep the first plane when combining faces
		// whose normal components differ by up to 0.01. A large merged
		// footprint can therefore exceed the original patch span.
		const auto paired = mergedFaces.find( mate );
		if ( merged || paired != mergedFaces.end() )
		{
			if ( mate != ~0U && paired == mergedFaces.end() ) return "incompatible merged CM fronts";
			const merged_t back = mate == ~0U ? merged_t{} : paired->second;
			if ( !AddMerged( loop, p, axis, source, back ) ) return "CM vertex span exceeds patch and merge bounds";
			sources.push_back( p );
			return nullptr;
		}

		// Clip convex ears in canonical order, retaining collinear seam
		// vertices. Never leave a zero-area remainder along the opposite edge.
		sources.push_back( p );
		JPH::StaticArray<bool, 64> boundary;
		for ( unsigned i = 0; i < n; ++i ) boundary.push_back( true );
		while ( loop.size() > 2 )
		{
			const unsigned size = unsigned( loop.size() );
			unsigned i = 0;
			for ( ; i < size; ++i )
			{
				const unsigned a = loop[i], b = loop[( i + 1 ) % size], c = loop[( i + 2 ) % size];
				if ( !Turn( points[a], points[b], points[c], axis ) ) continue;
				if ( size > 3 )
				{
					unsigned j = 3;
					while ( j < size && !Turn( points[a], points[c], points[loop[( i + j ) % size]], axis ) ) ++j;
					if ( j == size ) continue;
				}
				if ( mesh.mIndexedTriangles.size() >= INT32_MAX ) return "too many triangles for Jolt";
				const unsigned tri = unsigned( mesh.mIndexedTriangles.size() );
				mesh.mIndexedTriangles.emplace_back( a, b, c, 0, source );
				if ( boundary[i] ) seams.Add( tri, 0 );
				if ( boundary[( i + 1 ) % size] ) seams.Add( tri, 1 );
				if ( size == 3 && boundary[( i + 2 ) % size] ) seams.Add( tri, 2 );
				boundary[i] = false; // The new a-c diagonal is internal.
				boundary.erase( boundary.begin() + ( i + 1 ) % size );
				loop.erase( loop.begin() + ( i + 1 ) % size );
				break;
			}
			if ( i == size ) return "could not triangulate CM face";
		}
		return nullptr;
	}

	// Validation is independent per triangle. Keep the weld and triangle
	// emission in CM order and reduce failures by first triangle, never by
	// which worker happened to finish first.
	unsigned Validate( JPH::JobSystem* jobs, unsigned& lanes ) const
	{
		// Mirror the bundled mesh codec's grid once at load. Its pairwise
		// equality test alone misses three distinct collinear grid points,
		// and its general build error would lose the source polygon ID.
		const float levels = JPH::TriangleCodecIndexed8BitPackSOA4Flags::COMPONENT_MASK;
		JPH::AABox bounds;
		for ( const auto& v : mesh.mTriangleVertices ) bounds.Encapsulate( JPH::Vec3( v ) );
		const auto scale = JPH::Vec3::sReplicate( levels ) / JPH::Vec3::sMax( bounds.GetSize(), JPH::Vec3::sReplicate( 1.0e-20f ) );
		const auto step = bounds.GetSize() / levels;
		const unsigned count = unsigned( mesh.mIndexedTriangles.size() );
		auto check = [&]( unsigned begin, unsigned end )
		{
			auto decoded = [&]( unsigned i )
			{
				const auto grid = ( JPH::Vec3( mesh.mTriangleVertices[i] ) - bounds.mMin ) * scale + JPH::Vec3::sReplicate( .5f );
				return bounds.mMin + JPH::Vec3( grid.ToInt().ToFloat() ) * step;
			};
			for ( unsigned i = begin; i < end; ++i )
			{
				const auto& t = mesh.mIndexedTriangles[i];
				const auto& p = sources[t.mUserData];
				auto front = [&]( JPH::Vec3 a, JPH::Vec3 b, JPH::Vec3 c )
				{
					const auto cross = ( b - a ).Cross( c - a );
					const double facing = double( cross.GetX() ) * p.normal[0] + double( cross.GetY() ) * p.normal[1] + double( cross.GetZ() ) * p.normal[2];
					return !cross.IsNearZero() && facing > 0;
				};
				const auto& v = mesh.mTriangleVertices;
				if ( !front( JPH::Vec3( v[t.mIdx[0]] ), JPH::Vec3( v[t.mIdx[1]] ), JPH::Vec3( v[t.mIdx[2]] ) ) ||
					 !front( decoded( t.mIdx[0] ), decoded( t.mIdx[1] ), decoded( t.mIdx[2] ) ) )
				{
					return i;
				}
			}
			return count;
		};
		constexpr unsigned minBatch = 2048;
		lanes = jobs ? std::min( unsigned( jobs->GetMaxConcurrency() ), count / minBatch ) : 0;
		if ( lanes <= 1 )
		{
			lanes = 1;
			return check( 0, count );
		}
		JPH::Array<unsigned> failed( lanes, count );
		auto* barrier = jobs->CreateBarrier();
		if ( !barrier )
		{
			lanes = 1;
			return check( 0, count );
		}
		const unsigned batch = count / lanes;
		auto run = [&]( unsigned lane )
		{
			failed[lane] = check( lane * batch, lane + 1 == lanes ? count : ( lane + 1 ) * batch );
		};
		for ( unsigned i = 1; i < lanes; ++i )
		{
			// Register before dispatch. AddJob can skip an already-finished
			// job, leaving its writes outside the barrier's synchronization.
			auto job = jobs->CreateJob( "sunkJolt mesh validation", JPH::Color::sGreen, [i, &run] { run( i ); }, 1 );
			barrier->AddJob( job );
			job.RemoveDependency();
		}
		run( 0 );
		jobs->WaitForJobs( barrier );
		jobs->DestroyBarrier( barrier );
		return *std::min_element( failed.begin(), failed.end() );
	}
};
}

bool idSJWorldMesh::Build( const sjMapInput_t& input, sjMeshStats_t& stats, JPH::JobSystem* jobs, sjMeshSource source )
{
	idSJFloatScope fp;
	stats = {};
	error = "";
	failedPolygon = ~0U;
	if ( ( input.numVertices && !input.vertices ) || ( input.numIndices && !input.indices ) || ( input.numPolygons && !input.polygons ) )
	{
		error = "missing CM input array";
		return false;
	}
	cook_t cook;
	const unsigned maxVertices = std::min( input.numVertices, input.numIndices );
	cook.points.reserve( maxVertices );
	cook.weld.reserve( maxVertices );
	cook.footprints.reserve( input.numPolygons );
	cook.sources.reserve( input.numPolygons );
	cook.opposite.reserve( input.numPolygons );
	cook.seams.edges.reserve( input.numIndices );
	for ( unsigned i = 0; i < input.numPolygons; ++i )
	{
		const auto& p = input.polygons[i];
		failedPolygon = p.polygonID;
		if ( i && input.polygons[i - 1].polygonID >= p.polygonID )
		{
			error = "CM polygon IDs must be strictly increasing";
			return false;
		}
		const bool entity = ( source == sjMeshSource::EntityCM ) || ( i >= input.worldPolygons );
		if ( const char* why = cook.Add( input, p, stats, entity ) )
		{
			error = why;
			++stats.degenerate;
			return false;
		}
	}
	failedPolygon = ~0U;
	auto& mesh = cook.mesh;
	JPH::ShapeRefC next;
	if ( !mesh.mIndexedTriangles.empty() )
	{
		if ( !cook.seams.Split( input, stats ) )
		{
			error = "CM seam subdivision failed";
			return false;
		}
		mesh.mTriangleVertices.reserve( cook.points.size() );
		for ( const auto& v : cook.points )
			mesh.mTriangleVertices.emplace_back( v[0] * SJ_METERS, v[1] * SJ_METERS, v[2] * SJ_METERS );
		if ( cook.hasPairs && !sheets_t().Separate( cook.points, cook.opposite, mesh ) )
		{
			error = "CM sheet indexing exceeds Jolt limits";
			return false;
		}
		// Fill default settings explicitly. The convenience constructor
		// sanitizes away degenerates before callers can detect missing faces.
		mesh.mPerTriangleUserData = true;
		mesh.mActiveEdgeCosThresholdAngle = 0.996194698f; // cos(5 degrees)
		const unsigned failed = cook.Validate( jobs, stats.validationBatches );
		if ( failed < mesh.mIndexedTriangles.size() )
		{
			failedPolygon = cook.sources[mesh.mIndexedTriangles[failed].mUserData].polygonID;
			error = "triangle collapsed or reversed in SI or on Jolt mesh grid";
			++stats.degenerate;
			return false;
		}
		auto built = mesh.Create();
		if ( built.HasError() )
		{
			error = "Jolt rejected mesh data or triangle quantization";
			return false;
		}
		next = built.Get();
		if ( next->GetStats().mNumTriangles != mesh.mIndexedTriangles.size() )
		{
			error = "Jolt changed the triangle count";
			return false;
		}
		stats.vertices = unsigned( cook.points.size() );
		stats.sheetCopies = unsigned( mesh.mTriangleVertices.size() ) - stats.vertices;
		stats.triangles = unsigned( mesh.mIndexedTriangles.size() );
	}
	shape = std::move( next );
	sources.swap( cook.sources );
	aliases.clear();
	aliases.reserve( cook.aliases.size() );
	for ( const auto& entry : cook.aliases ) aliases.push_back( { entry.first, entry.second } );
	return true;
}

const sjMapPolygon_t* idSJWorldMesh::Source( JPH::SubShapeID id ) const
{
	if ( !shape ) return nullptr;
	const auto* mesh = static_cast<const JPH::MeshShape*>( shape.GetPtr() );
	const unsigned source = mesh->GetTriangleUserData( id );
	return source < sources.size() ? &sources[source] : nullptr;
}

const sjMapPolygon_t* idSJWorldMesh::Source( JPH::SubShapeID id, unsigned mask ) const
{
	const auto* p = Source( id );
	if ( !p || ( p->contents & mask ) ) return p;
	const unsigned index = unsigned( p - sources.data() );
	for ( const auto& alias : aliases )
		if ( alias.source == index && ( alias.polygon.contents & mask ) ) return &alias.polygon;
	return nullptr;
}
