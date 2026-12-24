// Repair T-junctions on flat sheets without moving a CM corner, welding
// near misses, or replacing a warped patch's original interior diagonals.
struct seams_t
{
	const std::vector<point_t>& points;
	JPH::IndexedTriangleList& triangles;
	const std::vector<unsigned>& opposite;
	const std::vector<sjMapPolygon_t>& sources;

	struct edge_t
	{
		unsigned a, b, triangle, activeSlot;
		unsigned char mask, side;
		bool reversed, blocked;
	};
	struct event_t { unsigned vertex, edge; };
	std::vector<edge_t> edges;
	std::vector<event_t> events, cuts;
	loop_t active;

	seams_t( const std::vector<point_t>& p, JPH::IndexedTriangleList& t, const std::vector<unsigned>& o,
			 const std::vector<sjMapPolygon_t>& s ) :
		points( p ), triangles( t ), opposite( o ), sources( s ) {}

	void Add( unsigned tri, unsigned char side )
	{
		const auto& t = triangles[tri];
		unsigned a = t.mIdx[side], b = t.mIdx[( side + 1 ) % 3];
		const bool reversed = points[b] < points[a];
		if ( reversed ) std::swap( a, b );
		unsigned char mask = 0;
		for ( int i = 0; i < 3; ++i ) if ( points[a][i] != points[b][i] ) mask |= 1 << i;
		edges.push_back( { a, b, tri, 0, mask, side, reversed, false } );
	}

	// Lexicographically positive directions make the first varying
	// component strictly positive. Compare fixed coordinates, then the
	// exact slope and intercept in each remaining projection. No rounded
	// ratios, and no dependence on vertex numbering or insertion order.
	int Compare( const edge_t& e, const edge_t& f ) const
	{
		if ( e.mask != f.mask ) return int( e.mask ) - f.mask;
		if ( e.a == f.a && e.b == f.b ) return 0;
		const auto &a = points[e.a], &b = points[e.b], &c = points[f.a], &d = points[f.b];
		for ( int y = 0; y < 3; ++y )
			if ( !( e.mask & ( 1 << y ) ) && a[y] != c[y] ) return a[y] < c[y] ? -1 : 1;
		const int x = e.mask & 1 ? 0 : e.mask & 2 ? 1 : 2;
		for ( int y = x + 1; y < 3; ++y )
			if ( e.mask & ( 1 << y ) )
			{
				if ( int sign = CrossSign( a, b, c, d, x, y ) ) return -sign;
				if ( e.a != f.a )
					if ( int sign = CrossSign( a, b, a, c, x, y ) ) return -sign;
			}
		return 0;
	}

	static bool Coplanar( const point_t& a, const point_t& b, const point_t& c, const point_t& d )
	{
		for ( int k = 0; k < 3; ++k )
			if ( a[k] == b[k] && a[k] == c[k] ) return a[k] == d[k];
		return !VolumeSign( a, b, c, d );
	}

	static int VolumeSign( const point_t& a, const point_t& b, const point_t& c, const point_t& d )
	{
		// Exact 4x4 homogeneous determinant. The first two factors
		// multiply exactly and fma recovers the third product's tail.
		expansion_t<48> sum;
		auto det = [&]( const point_t& u, const point_t& v, const point_t& w )
		{
			for ( int i = 0; i < 3; ++i ) for ( int j = 1; j <= 2; ++j )
			{
				const double p = double( u[i] ) * v[( i + j ) % 3];
				const double r = j == 1 ? w[( i + 2 ) % 3] : -w[( i + 1 ) % 3];
				const double product = p * r;
				sum.Add( std::fma( p, r, -product ) );
				sum.Add( product );
			}
		};
		det( a, b, c );
		det( b, a, d );
		det( a, c, d );
		det( c, b, d );
		return sum.count ? ( sum.parts[sum.count - 1] > 0 ? 1 : -1 ) : 0;
	}

	// A valid sheet has one owner on either side of the line, with
	// opposite traversal. One or both sides may have an explicit reverse
	// companion covering the same interval. Never split a crease.
	bool Sheet() const
	{
		const auto& first = edges[active[0]];
		const auto &a = points[first.a], &b = points[first.b];
		auto apex = [&]( const edge_t& e ) -> const point_t& { return points[triangles[e.triangle].mIdx[( e.side + 2 ) % 3]]; };
		const auto& c = apex( first );
		int axis = 0;
		while ( axis < 3 && !Turn( a, b, c, axis ) ) ++axis;
		if ( axis == 3 ) return false;
		const edge_t* owners[4] = {};
		unsigned mask = 0;
		for ( unsigned index : active )
		{
			const auto& e = edges[index];
			const auto& d = apex( e );
			if ( &e != &first && !Coplanar( a, b, c, d ) ) return false;
			const int turn = Turn( a, b, d, axis );
			if ( !turn ) return false;
			const unsigned i = ( turn > 0 ? 2 : 0 ) + e.reversed;
			owners[i] = &e;
			mask |= 1 << i;
		}
		if ( active.size() == 2 ) return mask == 6 || mask == 9;
		auto paired = [&]( unsigned i )
		{
			const auto *front = owners[i], *back = owners[i + 1];
			return front && back && front->a == back->a && front->b == back->b &&
				opposite[triangles[front->triangle].mUserData] == triangles[back->triangle].mUserData;
		};
		if ( active.size() == 3 )
			return ( paired( 0 ) && ( mask & 12 ) ) || ( paired( 2 ) && ( mask & 3 ) );
		return paired( 0 ) && paired( 2 );
	}

	// Equal-coordinate events form a single transition. A last-blocked
	// marker excludes entire affected edges in O(1) per endpoint even
	// when thousands of coincident intervals are simultaneously active.
	void Sweep( unsigned start, unsigned end, sjMeshStats_t& stats )
	{
		events.clear();
		for ( unsigned i = start; i < end; ++i )
		{
			events.push_back( { edges[i].a, i } );
			events.push_back( { edges[i].b, i } );
		}
		std::sort( events.begin(), events.end(), [&]( event_t x, event_t y ) { return points[x.vertex] < points[y.vertex]; } );
		unsigned blocked = ~0U;
		for ( size_t i = 0; i < events.size(); )
		{
			const unsigned v = events[i].vertex;
			do
			{
				const unsigned index = events[i++].edge;
				auto& e = edges[index];
				if ( v == e.a )
				{
					e.activeSlot = unsigned( active.size() );
					active.push_back( index );
				}
				else
				{
					active[e.activeSlot] = active.back();
					edges[active.back()].activeSlot = e.activeSlot;
					active.pop_back();
					if ( blocked != ~0U && !( points[blocked] < points[e.a] ) )
					{
						e.blocked = true;
						++stats.ambiguous;
					}
				}
			} while ( i < events.size() && events[i].vertex == v );
			const size_t n = active.size();
			if ( n < 2 ) continue;
			if ( n > 4 || !Sheet() )
			{
				if ( n > 2 ) blocked = v;
				continue;
			}
			const unsigned next = events[i].vertex;
			for ( unsigned index : active )
			{
				if ( edges[index].a != v ) cuts.push_back( { v, index } );
				if ( edges[index].b != next ) cuts.push_back( { next, index } );
			}
		}
	}

	#include "SJ_RoundedSeams.inl"

	bool Split( const sjMapInput_t& input, sjMeshStats_t& stats )
	{
		std::sort( edges.begin(), edges.end(), [&]( const edge_t& a, const edge_t& b ) { return Compare( a, b ) < 0; } );
		std::vector<open_t> open;
		for ( unsigned i = 0, end; i < edges.size(); i = end )
		{
			bool varies = false;
			for ( end = i + 1; end < edges.size() && !Compare( edges[i], edges[end] ); ++end )
				varies |= edges[i].a != edges[end].a || edges[i].b != edges[end].b;
			if ( varies ) Sweep( i, end, stats );
			else if ( end == i + 1 || ( end == i + 2 && opposite[Source( i )] == Source( i + 1 ) ) )
				open.push_back( { i, end, 0 } );
		}
		Rounded( input, open );
		cuts.erase( std::remove_if( cuts.begin(), cuts.end(), [&]( event_t c ) { return edges[c.edge].blocked; } ), cuts.end() );
		if ( cuts.empty() ) return true;
		std::sort( cuts.begin(), cuts.end(), [&]( event_t x, event_t y )
		{
			const auto &e = edges[x.edge], &f = edges[y.edge];
			if ( e.triangle != f.triangle ) return e.triangle < f.triangle;
			if ( e.side != f.side ) return e.side < f.side;
			return e.reversed ? points[y.vertex] < points[x.vertex] : points[x.vertex] < points[y.vertex];
		} );
		cuts.erase( std::unique( cuts.begin(), cuts.end(), []( event_t x, event_t y )
			{ return x.edge == y.edge && x.vertex == y.vertex; } ), cuts.end() );
		if ( cuts.size() > INT32_MAX - triangles.size() ) return false;

		// Split a boundary triangle into a fan from its opposite corner.
		// If several sides need cuts, find the remaining incident triangle
		// once per original side (at most three scans). Preserve owner order.
		JPH::IndexedTriangleList result;
		result.reserve( triangles.size() + cuts.size() );
		size_t i = 0;
		for ( unsigned j = 0; j < triangles.size(); ++j )
		{
			const auto& t = triangles[j];
			const size_t start = result.size();
			result.push_back( t );
			while ( i < cuts.size() && edges[cuts[i].edge].triangle == j )
			{
				const unsigned index = cuts[i].edge, side = edges[index].side;
				unsigned a = t.mIdx[side], b = t.mIdx[( side + 1 ) % 3];
				size_t k = start;
				unsigned s = 0;
				for ( ; k < result.size(); ++k )
				{
					const auto* v = result[k].mIdx;
					for ( s = 0; s < 3; ++s ) if ( v[s] == a && v[( s + 1 ) % 3] == b ) break;
					if ( s != 3 ) break;
				}
				if ( k == result.size() ) return false;
				const unsigned c = result[k].mIdx[( s + 2 ) % 3];
				do
				{
					const unsigned v = cuts[i++].vertex;
					result.emplace_back( a, v, c, t.mMaterialIndex, t.mUserData );
					a = v;
				} while ( i < cuts.size() && cuts[i].edge == index );
				result[k] = JPH::IndexedTriangle( a, b, c, t.mMaterialIndex, t.mUserData );
			}
		}
		stats.splits = unsigned( cuts.size() );
		triangles = std::move( result );
		return true;
	}
};
