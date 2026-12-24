	// A single t in (0,1) must explain A, M and B as independent
	// binary32 roundings of three points on one segment. Keep the
	// stored positions. Topology and local geometry checks follow.
	static bool RoundedSegment( const point_t& a, const point_t& b, const point_t& m )
	{
		struct cell_t { double lo, hi; bool closed; };
		auto cell = []( float v ) -> cell_t
		{
			unsigned bits;
			memcpy( &bits, &v, sizeof( bits ) );
			const int e = int( ( bits >> 23 ) & 255 );
			double up = std::ldexp( 1.0, std::max( e, 1 ) - 151 );
			double down = e > 1 && !( bits & 0x7fffffU ) ? .5 * up : up;
			if ( bits >> 31 ) std::swap( up, down );
			return { v - down, v + up, !( bits & 1U ) };
		};
		// Parameter (p-x)/(y-x), y>x. Cell endpoints have <=25
		// significand bits, so these six products are exact in binary64.
		struct bound_t { double p, x, y; bool closed; };
		auto compare = []( bound_t l, bound_t r )
		{
			expansion_t<6> q;
			q.Add( l.p * r.y );
			q.Add( -l.p * r.x );
			q.Add( -l.x * r.y );
			q.Add( -r.p * l.y );
			q.Add( r.p * l.x );
			q.Add( r.x * l.y );
			return q.count ? ( q.parts[q.count - 1] > 0 ? 1 : -1 ) : 0;
		};
		bound_t lo{ 0, 0, 1, false }, hi{ 1, 0, 1, false };
		for ( int k = 0; k < 3; ++k )
		{
			if ( a[k] == b[k] )
			{
				if ( a[k] != m[k] ) return false;
				continue;
			}
			const float s = a[k] < b[k] ? 1.0f : -1.0f;
			const auto u = cell( s * a[k] ), v = cell( s * b[k] ), w = cell( s * m[k] );
			const bool closed = u.closed && v.closed && w.closed;
			const bound_t lower{ w.lo, u.hi, v.hi, closed };
			const bound_t upper{ w.hi, u.lo, v.lo, closed };
			const int l = compare( lower, lo ), h = compare( upper, hi );
			if ( l > 0 ) lo = lower;
			else if ( !l ) lo.closed &= lower.closed;
			if ( h < 0 ) hi = upper;
			else if ( !h ) hi.closed &= upper.closed;
		}
		const int cmp = compare( lo, hi );
		return a != m && b != m && ( cmp < 0 || ( !cmp && lo.closed && hi.closed ) );
	}

	struct open_t { unsigned first, end, uses; };
	unsigned Source( unsigned i ) const { return triangles[edges[i].triangle].mUserData; }

	// Find the other boundary neighbor of M in the original CM loop.
	static point_t Divider( const sjMapInput_t& input, const sjMapPolygon_t& face, const point_t& m, const point_t& outer )
	{
		auto point = [&]( unsigned i ) -> point_t
		{
			const auto* v = input.vertices[input.indices[face.firstIndex + i % face.numIndices]].xyz;
			return { v[0], v[1], v[2] };
		};
		for ( unsigned i = 0; i < face.numIndices; ++i )
			if ( point( i ) == m )
			{
				const auto prev = point( i + face.numIndices - 1 ), next = point( i + 1 );
				if ( prev == outer ) return next;
				if ( next == outer ) return prev;
			}
		return m;
	}

	// Three edges must form one oriented cycle. Adjacent short faces
	// must share an actual continuing divider. Never bridge a gap by
	// proximity alone. Bound local slope as well as global roundoff.
	bool Continuous( const sjMapInput_t& input, unsigned ab, unsigned am, unsigned mb, unsigned mid ) const
	{
		const auto &e = edges[ab], &l = edges[am], &r = edges[mb];
		const auto &a = points[e.a], &b = points[e.b], &m = points[mid];
		auto from = []( const edge_t& edge ) { return edge.reversed ? edge.b : edge.a; };
		auto to = []( const edge_t& edge ) { return edge.reversed ? edge.a : edge.b; };
		const auto &first = e.reversed ? l : r, &second = e.reversed ? r : l;
		if ( to( e ) != from( first ) || to( first ) != from( second ) || to( second ) != from( e ) ) return false;
		const auto &p = sources[Source( ab )], &q = sources[Source( am )], &s = sources[Source( mb )];
		if ( &p == &q || &p == &s || &s == &q ) return false;
		int axis = 0;
		for ( int k = 0; k < 3; ++k )
		{
			if ( p.normal[k] != q.normal[k] || p.normal[k] != s.normal[k] ) return false;
			if ( std::abs( p.normal[k] ) > std::abs( p.normal[axis] ) ) axis = k;
		}
		const auto d = Divider( input, q, m, a );
		if ( d == m || d != Divider( input, s, m, b ) ) return false;
		const auto& c = points[triangles[e.triangle].mIdx[( e.side + 2 ) % 3]];
		const int side = Turn( a, b, c, axis );
		if ( !side || Turn( a, m, c, axis ) != side || Turn( m, b, c, axis ) != side ||
			 Turn( a, m, d, axis ) != -side || Turn( m, b, d, axis ) != -side ) return false;
		// A rounding interval alone could cover a real bend in a tiny
		// panel far from the origin. Cap both the change of direction
		// and displacement using the native CM near-normal and snap
		// scales. These limits only veto an already certified cycle.
		constexpr double maxSine = .0001, maxOffset = .01; // Doom units for offset
		double u[3], v[3], uu = 0, vv = 0, dot = 0, length2 = 0;
		for ( int k = 0; k < 3; ++k )
		{
			u[k] = double( m[k] ) - a[k];
			v[k] = double( b[k] ) - m[k];
			uu += u[k] * u[k];
			vv += v[k] * v[k];
			dot += u[k] * v[k];
			length2 += ( u[k] + v[k] ) * ( u[k] + v[k] );
		}
		double cross2 = 0;
		for ( int k = 0; k < 3; ++k )
		{
			const int j = ( k + 1 ) % 3;
			const double x = u[k] * v[j] - v[k] * u[j];
			cross2 += x * x;
		}
		return dot > 0 && cross2 <= maxSine * maxSine * uu * vv && cross2 <= maxOffset * maxOffset * length2;
	}

	void Rounded( const sjMapInput_t& input, std::vector<open_t>& open )
	{
		// Exact sweep owns every line with multiple intervals. Only an
		// isolated geometric edge (possibly paired) is eligible here.
		if ( open.size() < 3 ) return;
		struct incidence_t { unsigned count = 0, segment[2]{}; };
		std::vector<incidence_t> at( points.size() );
		using pair_t = std::array<unsigned, 2>;
		auto pair = []( unsigned a, unsigned b ) -> pair_t { return { std::min( a, b ), std::max( a, b ) }; };
		auto key = [&]( const open_t& o ) { return pair( edges[o.first].a, edges[o.first].b ); };
		std::sort( open.begin(), open.end(), [&]( const open_t& a, const open_t& b ) { return key( a ) < key( b ); } );
		for ( unsigned i = 0; i < open.size(); ++i )
			for ( unsigned v : key( open[i] ) )
			{
				auto& x = at[v];
				if ( x.count < 2 ) x.segment[x.count] = i;
				++x.count;
			}
		struct candidate_t { unsigned mid, whole, left, right; };
		std::vector<candidate_t> candidates;
		for ( unsigned m = 0; m < at.size(); ++m )
		{
			if ( at[m].count != 2 ) continue;
			auto i = at[m].segment[0], j = at[m].segment[1];
			auto outer = [&]( unsigned index )
			{
				const auto& e = edges[open[index].first];
				return e.a == m ? e.b : e.a;
			};
			const auto target = pair( outer( i ), outer( j ) );
			auto o = std::lower_bound( open.begin(), open.end(), target,
				[&]( const open_t& x, const pair_t& y ) { return key( x ) < y; } );
			if ( o == open.end() || key( *o ) != target ) continue;
			const auto& e = edges[o->first];
			if ( !RoundedSegment( points[e.a], points[e.b], points[m] ) ) continue;
			if ( e.a != outer( i ) ) std::swap( i, j );
			++o->uses;
			++open[i].uses;
			++open[j].uses;
			candidates.push_back( { m, unsigned( o - open.begin() ), i, j } );
		}
		for ( const auto& c : candidates )
		{
			const auto &whole = open[c.whole], &left = open[c.left], &right = open[c.right];
			if ( whole.uses != 1 || left.uses != 1 || right.uses != 1 ) continue;
			bool continuous = false;
			for ( unsigned i = whole.first; i < whole.end; ++i )
			for ( unsigned j = left.first; j < left.end; ++j )
			for ( unsigned k = right.first; k < right.end; ++k )
				continuous |= Continuous( input, i, j, k, c.mid );
			if ( continuous )
				for ( unsigned i = whole.first; i < whole.end; ++i ) cuts.push_back( { c.mid, i } );
		}
	}
