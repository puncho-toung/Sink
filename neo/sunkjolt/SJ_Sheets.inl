// Continuous casts use MeshShape's active-edge bits. An edge incident to
// both faces of a double-sided sheet has four users and Jolt marks all four
// active. Keep one welded index per connected front at each affected vertex.
// A coplanar single-sided neighbor must join its matching side too.
struct sheets_t
{
	struct corner_t
	{
		unsigned triangle, side, parent, output;
	};
	struct spoke_t
	{
		unsigned vertex, neighbor, apex, corner;
		bool incoming;
	};

	std::vector<corner_t> corners;
	std::vector<spoke_t> spokes;

	unsigned Root( unsigned i )
	{
		while ( corners[i].parent != i )
		{
			corners[i].parent = corners[corners[i].parent].parent;
			i = corners[i].parent;
		}
		return i;
	}

	void Join( unsigned a, unsigned b )
	{
		a = Root( a );
		b = Root( b );
		corners[std::max( a, b )].parent = std::min( a, b );
	}

	bool Separate( const std::vector<point_t>& points, const std::vector<unsigned>& opposite,
		JPH::MeshShapeSettings& mesh )
	{
		auto& triangles = mesh.mIndexedTriangles;
		std::vector<unsigned char> split( points.size(), 0 );
		for ( const auto& t : triangles )
			if ( opposite[t.mUserData] != ~0U )
				for ( unsigned i : t.mIdx ) split[i] = 1;

		for ( unsigned i = 0; i < triangles.size(); ++i )
		{
			const auto* v = triangles[i].mIdx;
			for ( unsigned k = 0; k < 3; ++k )
			{
				if ( !split[v[k]] ) continue;
				if ( corners.size() == ~0U ) return false;
				const unsigned c = unsigned( corners.size() );
				corners.push_back( { i, k, c, ~0U } );
				const unsigned a = v[( k + 1 ) % 3], b = v[( k + 2 ) % 3];
				spokes.push_back( { v[k], a, b, c, false } );
				spokes.push_back( { v[k], b, a, c, true } );
			}
		}
		std::sort( spokes.begin(), spokes.end(), []( const spoke_t& a, const spoke_t& b )
		{
			return a.vertex == b.vertex ? a.neighbor < b.neighbor : a.vertex < b.vertex;
		} );
		for ( size_t i = 0, end; i < spokes.size(); i = end )
		{
			const auto& first = spokes[i];
			for ( end = i + 1; end < spokes.size() && first.vertex == spokes[end].vertex &&
					first.neighbor == spokes[end].neighbor; ++end ) {}
			if ( end - i < 2 ) continue;
			const auto &a = points[first.vertex], &b = points[first.neighbor];
			auto source = [&]( const spoke_t& s ) { return triangles[corners[s.corner].triangle].mUserData; };
			auto match = [&]( size_t start, size_t n )
			{
				if ( n < 2 || n > 4 ) return;
				unsigned mates[4]{};
				// Three or four owners can represent two panels, one
				// or both mirrored. Let Jolt classify the actual dihedral
				// angle, including a rounded or slightly warped plane.
				unsigned pairs = 0;
				for ( size_t j = 0; j < n; ++j )
				for ( size_t k = j + 1; k < n; ++k )
				{
					const auto &l = spokes[start + j], &r = spokes[start + k];
					if ( l.incoming != r.incoming && opposite[source( l )] == source( r ) ) ++pairs;
				}
				for ( size_t j = 0; j < n; ++j )
				for ( size_t k = j + 1; k < n; ++k )
				{
					const auto &left = spokes[start + j], &right = spokes[start + k];
					if ( left.incoming == right.incoming ) continue;
					const unsigned src = source( left ), dst = source( right );
					if ( opposite[src] == dst ) continue;
					const auto &c = points[left.apex], &d = points[right.apex];
					if ( seams_t::Coplanar( a, b, c, d ) )
					{
						// Never reconnect back-to-back faces around the rim.
						int axis = 0;
						while ( axis < 3 && !Turn( a, b, c, axis ) ) ++axis;
						if ( axis == 3 || Turn( a, b, c, axis ) == Turn( a, b, d, axis ) ) continue;
					}
					else if ( n > 2 && src != dst && pairs != n - 2 ) continue;
					mates[j] |= 1U << k;
					mates[k] |= 1U << j;
				}
				for ( size_t j = 0; j < n; ++j )
					for ( size_t k = j + 1; k < n; ++k )
						if ( mates[j] == ( 1U << k ) && mates[k] == ( 1U << j ) )
							Join( spokes[start + j].corner, spokes[start + k].corner );
			};
			if ( end - i <= 4 )
			{
				match( i, end - i );
				continue;
			}
			// At a crossing, partition by exact unoriented plane around
			// this edge first. The first nonzero normal component selects
			// a common half-circle. Work stays O(n log n) at high valence.
			auto sign = [&]( const spoke_t& s )
			{
				for ( int axis = 0; axis < 3; ++axis )
					if ( int t = Turn( a, b, points[s.apex], axis ) ) return t;
				return 0;
			};
			auto less = [&]( const spoke_t& x, const spoke_t& y )
			{
				const int sx = sign( x ), sy = sign( y );
				if ( !sx || !sy ) return !sx && sy;
				return sx * sy * seams_t::VolumeSign( a, b, points[x.apex], points[y.apex] ) < 0;
			};
			std::sort( spokes.begin() + i, spokes.begin() + end, less );
			for ( size_t start = i, stop; start < end; start = stop )
			{
				for ( stop = start + 1; stop < end && !less( spokes[start], spokes[stop] ); ++stop ) {}
				if ( sign( spokes[start] ) ) match( start, stop - start );
			}
		}

		// Assign indices in triangle order. The actual SI coordinates stay
		// identical, including at the boundary with unpaired polygons.
		for ( auto& c : corners )
		{
			auto& index = triangles[c.triangle].mIdx[c.side];
			auto& output = corners[Root( c.parent )].output;
			if ( output == ~0U )
			{
				if ( split[index] == 1 )
				{
					output = index;
					split[index] = 2;
				}
				else
				{
					if ( mesh.mTriangleVertices.size() >= INT32_MAX ) return false;
					output = unsigned( mesh.mTriangleVertices.size() );
					const auto copy = mesh.mTriangleVertices[index];
					mesh.mTriangleVertices.push_back( copy );
				}
			}
			index = output;
		}
		return true;
	}
};
