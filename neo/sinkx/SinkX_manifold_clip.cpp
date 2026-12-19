/*
===========================================================================

SinkX Deterministic Physics Engine
Manifolds: exact orientation predicates, 2D chart clipping, witness/axis
face selection, exposed edge pairs, rim and lower-dimensional clipping.

===========================================================================
*/

#include "SinkX_manifold_local.h"

#include <string.h>

namespace sxManifold
{

/*
==============================================================================

	Portable exact integer arithmetic (132 words, base 2^32, signed magnitude)

	A finite binary64 value scaled by 2^1074 is an integer below 2^2098, so a
	coordinate difference fits 66 words, a product 132 words, and an orientation
	determinant or the sum of two determinant magnitudes fits 4,224 bits.

==============================================================================
*/

static void MBigZero( uint32* a )
{
	memset( a, 0, SX_MF_W * sizeof( uint32 ) );
}

static bool MBigIsZero( const uint32* a )
{
	for( uint32 i = 0; i < SX_MF_W; i++ )
	{
		if( a[i] != 0U )
		{
			return false;
		}
	}
	return true;
}

static int MBigCmp( const uint32* a, const uint32* b )
{
	for( uint32 i = SX_MF_W; i > 0U; i-- )
	{
		if( a[i - 1U] != b[i - 1U] )
		{
			return ( a[i - 1U] < b[i - 1U] ) ? -1 : 1;
		}
	}
	return 0;
}

// out = a + b (elementwise, aliasing allowed).
static void MBigAddMag( uint32* out, const uint32* a, const uint32* b )
{
	uint64 carry = 0ULL;
	for( uint32 i = 0; i < SX_MF_W; i++ )
	{
		const uint64 t = ( uint64 )a[i] + ( uint64 )b[i] + carry;
		out[i] = ( uint32 )t;
		carry = t >> 32;
	}
}

// out = a - b with a >= b (elementwise, aliasing allowed).
static void MBigSubMag( uint32* out, const uint32* a, const uint32* b )
{
	uint64 borrow = 0ULL;
	for( uint32 i = 0; i < SX_MF_W; i++ )
	{
		const uint64 sub = ( uint64 )b[i] + borrow;
		const uint64 ai = ( uint64 )a[i];
		if( ai >= sub )
		{
			out[i] = ( uint32 )( ai - sub );
			borrow = 0ULL;
		}
		else
		{
			out[i] = ( uint32 )( ( ai + 0x100000000ULL ) - sub );
			borrow = 1ULL;
		}
	}
}

// Signed a + b (or a - b when subtract), signed magnitude; out may alias a or b.
static void MBigSigned( uint32* out, bool& outNeg, const uint32* a, const bool aNeg, const uint32* b, const bool bNegIn, const bool subtract )
{
	const bool bNeg = subtract ? !bNegIn : bNegIn;
	if( aNeg == bNeg )
	{
		MBigAddMag( out, a, b );
		outNeg = aNeg;
	}
	else if( MBigCmp( a, b ) >= 0 )
	{
		MBigSubMag( out, a, b );
		outNeg = aNeg;
	}
	else
	{
		MBigSubMag( out, b, a );
		outNeg = bNeg;
	}
	if( MBigIsZero( out ) )
	{
		outNeg = false;
	}
}

// out = a * b; out must not alias a or b; the product must fit 132 words.
static void MBigMul( uint32* out, const uint32* a, const uint32* b )
{
	MBigZero( out );
	uint32 la = 0;
	uint32 lb = 0;
	uint32 blo = SX_MF_W;
	for( uint32 i = 0; i < SX_MF_W; i++ )
	{
		if( a[i] != 0U )
		{
			la = i + 1U;
		}
		if( b[i] != 0U )
		{
			lb = i + 1U;
			if( blo == SX_MF_W )
			{
				blo = i;
			}
		}
	}
	if( la == 0U || lb == 0U || la + lb > SX_MF_W )
	{
		return;
	}
	for( uint32 i = 0; i < la; i++ )
	{
		if( a[i] == 0U )
		{
			continue;
		}
		uint64 carry = 0ULL;
		for( uint32 j = blo; j < lb; j++ )
		{
			const uint64 t = ( uint64 )a[i] * ( uint64 )b[j] + ( uint64 )out[i + j] + carry;
			out[i + j] = ( uint32 )t;
			carry = t >> 32;
		}
		uint32 p = i + lb;
		while( carry != 0ULL && p < SX_MF_W )
		{
			const uint64 t = ( uint64 )out[p] + carry;
			out[p] = ( uint32 )t;
			carry = t >> 32;
			p++;
		}
	}
}

static uint32 MBigBitLen( const uint32* a )
{
	for( uint32 i = SX_MF_W; i > 0U; i-- )
	{
		const uint32 w = a[i - 1U];
		if( w != 0U )
		{
			uint32 bits = 0;
			uint32 t = w;
			while( t != 0U )
			{
				bits++;
				t >>= 1;
			}
			return 32U * ( i - 1U ) + bits;
		}
	}
	return 0U;
}

// a <<= k in place (bits shifted beyond the buffer are discarded).
static void MBigShl( uint32* a, const uint32 k )
{
	if( k == 0U )
	{
		return;
	}
	const uint32 ws = k >> 5;
	const uint32 bs = k & 31U;
	for( uint32 i = SX_MF_W; i > 0U; i-- )
	{
		const uint32 dst = i - 1U;
		uint32 v = 0U;
		if( dst >= ws )
		{
			const uint32 src = dst - ws;
			v = ( bs != 0U ) ? ( a[src] << bs ) : a[src];
			if( bs != 0U && src > 0U )
			{
				v |= a[src - 1U] >> ( 32U - bs );
			}
		}
		a[dst] = v;
	}
}

// Exact integer image of a binary64 value scaled by 2^1074.
static void MBigFromDouble( uint32* a, const double d, bool& neg )
{
	MBigZero( a );
	uint64 bits;
	memcpy( &bits, &d, sizeof( bits ) );
	neg = ( bits >> 63 ) != 0ULL;
	const uint32 e = ( uint32 )( ( bits >> 52 ) & 0x7FFULL );
	uint64 m = bits & 0xFFFFFFFFFFFFFULL;
	if( e == 0U )
	{
		neg = false;
		return;
	}
	m |= 1ULL << 52;
	const uint32 shift = e - 1U;
	const uint32 w = shift >> 5;
	const uint32 b = shift & 31U;
	const uint64 lowPart = ( m & 0xFFFFFFFFULL ) << b;
	const uint64 highPart = ( m >> 32 ) << b;
	const uint64 t = highPart + ( lowPart >> 32 );
	if( w < SX_MF_W )
	{
		a[w] = ( uint32 )lowPart;
	}
	if( w + 1U < SX_MF_W )
	{
		a[w + 1U] = ( uint32 )t;
	}
	if( w + 2U < SX_MF_W )
	{
		a[w + 2U] = ( uint32 )( t >> 32 );
	}
}

// Exact sign of (bx-ax)(py-ay) - (by-ay)(px-ax); the determinant is left in exact[outBuf].
static int MExactOrient( sxManifoldWorkspace_t& ws, const double ax, const double ay, const double bx, const double by,
						 const double px, const double py, const uint32 outBuf, bool& outNeg )
{
	bool n0 = false;
	bool n1 = false;
	bool nA = false;
	bool nB = false;
	bool nC = false;
	bool nD = false;
	MBigFromDouble( ws.exact[0], bx, n0 );
	MBigFromDouble( ws.exact[1], ax, n1 );
	MBigSigned( ws.exact[2], nA, ws.exact[0], n0, ws.exact[1], n1, true );
	MBigFromDouble( ws.exact[0], py, n0 );
	MBigFromDouble( ws.exact[1], ay, n1 );
	MBigSigned( ws.exact[3], nB, ws.exact[0], n0, ws.exact[1], n1, true );
	MBigFromDouble( ws.exact[0], by, n0 );
	MBigFromDouble( ws.exact[1], ay, n1 );
	MBigSigned( ws.exact[4], nC, ws.exact[0], n0, ws.exact[1], n1, true );
	MBigFromDouble( ws.exact[0], px, n0 );
	MBigFromDouble( ws.exact[1], ax, n1 );
	MBigSigned( ws.exact[5], nD, ws.exact[0], n0, ws.exact[1], n1, true );
	MBigMul( ws.exact[6], ws.exact[2], ws.exact[3] );
	MBigMul( ws.exact[7], ws.exact[4], ws.exact[5] );
	const bool n6 = ( nA != nB ) && !MBigIsZero( ws.exact[6] );
	const bool n7 = ( nC != nD ) && !MBigIsZero( ws.exact[7] );
	MBigSigned( ws.exact[outBuf], outNeg, ws.exact[6], n6, ws.exact[7], n7, true );
	if( MBigIsZero( ws.exact[outBuf] ) )
	{
		return 0;
	}
	return outNeg ? -1 : 1;
}

/*
==============================================================================

	Chart predicates

==============================================================================
*/

// Binary64 filter: true when the sign of det is certain under the outward error bound.
static bool MOrientFilter( const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p, double& det )
{
	const double l = ( b.x - a.x ) * ( p.y - a.y );
	const double r = ( b.y - a.y ) * ( p.x - a.x );
	det = l - r;
	const double sum = MAbs( l ) + MAbs( r );
	if( !MFinite( det ) || !MFinite( sum ) || !( sum >= SX_MF_TINY ) )
	{
		return false;
	}
	const double bound = SX_MF_CCW_ERR * sum;
	return ( det > bound ) || ( -det > bound );
}

// Sign of orient(a,b,p) on the exact dyadic chart coordinates.
int MOrient( mfCtx_t& c, const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p )
{
	c.diag->sideTests++;
	double det = 0.0;
	if( MOrientFilter( a, b, p, det ) )
	{
		return ( det > 0.0 ) ? 1 : -1;
	}
	c.diag->exactPredicateFallbacks++;
	bool neg = false;
	return MExactOrient( *c.ws, a.x, a.y, b.x, b.y, p.x, p.y, 8U, neg );
}

// Crossing fraction d0 / ( d0 - d1 ) of p0->p1 on the line ab; endpoints are strictly opposite.
// An ambiguous ratio is divided exactly and rounded once to nearest-even.
static double MFraction( mfCtx_t& c, const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b,
						 const sxManifoldChartVertex_t& p0, const sxManifoldChartVertex_t& p1 )
{
	double d0 = 0.0;
	double d1 = 0.0;
	const bool ok0 = MOrientFilter( a, b, p0, d0 );
	const bool ok1 = MOrientFilter( a, b, p1, d1 );
	if( ok0 && ok1 )
	{
		const double t = d0 / ( d0 - d1 );
		return ( t < 0.0 ) ? 0.0 : ( ( t > 1.0 ) ? 1.0 : t );
	}
	c.diag->exactQuotients++;
	sxManifoldWorkspace_t& ws = *c.ws;
	bool n0 = false;
	bool n1 = false;
	MExactOrient( ws, a.x, a.y, b.x, b.y, p0.x, p0.y, 10U, n0 );
	MExactOrient( ws, a.x, a.y, b.x, b.y, p1.x, p1.y, 11U, n1 );
	uint32* den = ws.exact[8];
	uint32* rem = ws.exact[9];
	MBigAddMag( den, ws.exact[10], ws.exact[11] );
	memcpy( rem, ws.exact[10], SX_MF_W * sizeof( uint32 ) );
	if( MBigIsZero( rem ) || MBigIsZero( den ) )
	{
		return 0.0;
	}
	const uint32 lenDen = MBigBitLen( den );
	const uint32 lenRem = MBigBitLen( rem );
	if( lenRem > lenDen )
	{
		return 1.0;
	}
	const uint32 k = lenDen - lenRem;
	MBigShl( rem, k );
	int32 e = -( int32 )k;
	if( MBigCmp( rem, den ) < 0 )
	{
		MBigShl( rem, 1U );
		e--;
	}
	uint64 m = 0ULL;
	for( uint32 i = 0; i < 54U; i++ )
	{
		m <<= 1;
		if( MBigCmp( rem, den ) >= 0 )
		{
			MBigSubMag( rem, rem, den );
			m |= 1ULL;
		}
		MBigShl( rem, 1U );
	}
	const uint64 roundBit = m & 1ULL;
	m >>= 1;
	const bool sticky = !MBigIsZero( rem );
	if( roundBit != 0ULL && ( sticky || ( m & 1ULL ) != 0ULL ) )
	{
		m++;
	}
	if( m == ( 1ULL << 53 ) )
	{
		m >>= 1;
		e++;
	}
	const int32 biased = e + 1023;
	if( biased <= 0 )
	{
		return 0.0;
	}
	if( biased >= 1023 )
	{
		return 1.0;
	}
	const uint64 bits = ( ( uint64 )biased << 52 ) | ( m & 0xFFFFFFFFFFFFFULL );
	double out;
	memcpy( &out, &bits, sizeof( out ) );
	return out;
}

bool MInside( const int8* row, const uint32 m )
{
	for( uint32 j = 0; j < m; j++ )
	{
		if( row[j] < 0 )
		{
			return false;
		}
	}
	return true;
}

static uint32 MCoincident( const sxManifoldChartVertex_t* poly, const uint32 m, const sxManifoldChartVertex_t& p )
{
	for( uint32 j = 0; j < m; j++ )
	{
		if( poly[j].x == p.x && poly[j].y == p.y )
		{
			return j;
		}
	}
	return SX_MF_NONE;
}

int32 MFindEdge( const sxHull_t& h, const uint32 a, const uint32 b )
{
	const uint32 lo = ( a < b ) ? a : b;
	const uint32 hi = ( a < b ) ? b : a;
	int32 l = 0;
	int32 r = ( int32 )h.numEdges - 1;
	while( l <= r )
	{
		const int32 mid = l + ( ( r - l ) >> 1 );
		const uint32 e0 = h.edgeVerts[mid][0];
		const uint32 e1 = h.edgeVerts[mid][1];
		if( e0 == lo && e1 == hi )
		{
			return mid;
		}
		if( e0 < lo || ( e0 == lo && e1 < hi ) )
		{
			l = mid + 1;
		}
		else
		{
			r = mid - 1;
		}
	}
	return -1;
}

// §4.3: oriented CCW chart loop of one face, starting at its least vertex ID, with registered edge IDs.
bool MBuildChart( mfCtx_t& c, const uint32 s, const uint32 face, sxManifoldChartVertex_t* out, uint32& outCount, const bool checkConvex )
{
	const mfSide_t& sd = c.side[s];
	const sxHull_t& h = *sd.hull;
	if( face >= h.numFaces )
	{
		return false;
	}
	const uint32 n = h.faceCount[face];
	const uint32 first = h.faceFirst[face];
	if( n < 3U || n > SX_MANIFOLD_CHART_VERTS )
	{
		return false;
	}
	sxManifoldChartVertex_t tmp[SX_MANIFOLD_CHART_VERTS];
	for( uint32 i = 0; i < n; i++ )
	{
		const uint32 id = h.faceVerts[first + i];
		MChartPoint( c, sd.v[id], id, tmp[i] );
	}
	double area = 0.0;
	for( uint32 i = 0; i < n; i++ )
	{
		const uint32 j = ( i + 1U ) % n;
		area += ( tmp[i].x * tmp[j].y ) - ( tmp[j].x * tmp[i].y );
	}
	if( !MFinite( area ) || area == 0.0 )
	{
		return false;
	}
	uint32 order[SX_MANIFOLD_CHART_VERTS];
	for( uint32 i = 0; i < n; i++ )
	{
		order[i] = ( area > 0.0 ) ? i : ( n - 1U - i );
	}
	uint32 least = 0;
	for( uint32 i = 1; i < n; i++ )
	{
		least = ( tmp[order[i]].vertex < tmp[order[least]].vertex ) ? i : least;
	}
	for( uint32 i = 0; i < n; i++ )
	{
		out[i] = tmp[order[( least + i ) % n]];
	}
	for( uint32 i = 0; i < n; i++ )
	{
		const int32 e = MFindEdge( h, out[i].vertex, out[( i + 1U ) % n].vertex );
		if( e < 0 )
		{
			return false;
		}
		out[i].nextEdge = ( uint8 )e;
	}
	if( checkConvex )
	{
		for( uint32 i = 0; i < n; i++ )
		{
			const uint32 i1 = ( i + 1U ) % n;
			for( uint32 j = 0; j < n; j++ )
			{
				if( j == i || j == i1 )
				{
					continue;
				}
				if( MOrient( c, out[i], out[i1], out[j] ) <= 0 )
				{
					return false;
				}
			}
		}
	}
	outCount = n;
	return true;
}

// Lifts a chart point (an original vertex of the other body) onto a footprint: an original vertex or edge
// match uses that primitive directly, otherwise the least-ID anchored triangle fan with signed-area barycentrics.
bool MLift( mfCtx_t& c, const sxManifoldChartVertex_t* poly, const uint32 m, const int8* row,
				   const sxManifoldChartVertex_t& p, sxVec3d_t& out )
{
	uint32 zeros = 0;
	uint32 zj = 0;
	for( uint32 j = 0; j < m; j++ )
	{
		if( row[j] == 0 )
		{
			if( zeros == 0U )
			{
				zj = j;
			}
			zeros++;
		}
	}
	if( zeros >= 2U )
	{
		const uint32 v = MCoincident( poly, m, p );
		if( v != SX_MF_NONE )
		{
			out = poly[v].p;
			return true;
		}
	}
	else if( zeros == 1U )
	{
		const sxManifoldChartVertex_t& a = poly[zj];
		const sxManifoldChartVertex_t& b = poly[( zj + 1U ) % m];
		out = MLerp( a.p, b.p, MSegParam( a, b, p ) );
		return true;
	}
	const sxManifoldChartVertex_t& o = poly[0];
	for( uint32 t = 1; t + 1U < m; t++ )
	{
		const sxManifoldChartVertex_t& q1 = poly[t];
		const sxManifoldChartVertex_t& q2 = poly[t + 1U];
		if( MOrient( c, o, q1, q2 ) <= 0 )
		{
			continue;
		}
		if( MOrient( c, q1, q2, p ) < 0 || MOrient( c, q2, o, p ) < 0 || MOrient( c, o, q1, p ) < 0 )
		{
			continue;
		}
		const double area = MDet( o, q1, q2 );
		if( !( area > 0.0 ) )
		{
			continue;
		}
		const double lO = MDet( q1, q2, p ) / area;
		const double l1 = MDet( q2, o, p ) / area;
		const double l2 = MDet( o, q1, p ) / area;
		out = MV( ( ( o.p.x * lO ) + ( q1.p.x * l1 ) ) + ( q2.p.x * l2 ),
				  ( ( o.p.y * lO ) + ( q1.p.y * l1 ) ) + ( q2.p.y * l2 ),
				  ( ( o.p.z * lO ) + ( q1.p.z * l1 ) ) + ( q2.p.z * l2 ) );
		return true;
	}
	return false;
}

bool MChartAgree( const mfCtx_t& c, const sxVec3d_t& p, const sxVec3d_t& q )
{
	const double tol = c.side[0].T + c.side[1].T;
	const double dx = MDot( p, c.t1 ) - MDot( q, c.t1 );
	const double dy = MDot( p, c.t2 ) - MDot( q, c.t2 );
	return MAbs( dx ) <= tol && MAbs( dy ) <= tol;
}

/*
==============================================================================

	Closed boundary-form clip (§4.3)

==============================================================================
*/

// Incident face (chart[1]) against reference face (chart[0]): incident vertices inside every closed reference
// side, reference vertices inside every closed incident side, then proper crossings of original edges.
bool MFaceClip( mfCtx_t& c, const uint32 ref )
{
	const uint32 inc = 1U - ref;
	sxManifoldWorkspace_t& ws = *c.ws;
	sxManifoldChartVertex_t* R = ws.chart[0];
	sxManifoldChartVertex_t* I = ws.chart[1];
	uint32 m = 0;
	uint32 k = 0;
	if( !MBuildChart( c, ref, c.side[ref].face, R, m, true ) || !MBuildChart( c, inc, c.side[inc].face, I, k, true ) )
	{
		return false;
	}
	const uint32 fA = c.side[0].face;
	const uint32 fB = c.side[1].face;
	for( uint32 i = 0; i < k; i++ )
	{
		for( uint32 j = 0; j < m; j++ )
		{
			ws.sideIR[i][j] = ( int8 )MOrient( c, R[j], R[( j + 1U ) % m], I[i] );
		}
	}
	for( uint32 j = 0; j < m; j++ )
	{
		for( uint32 i = 0; i < k; i++ )
		{
			ws.sideRI[j][i] = ( int8 )MOrient( c, I[i], I[( i + 1U ) % k], R[j] );
		}
	}
	uint8 partner[SX_MANIFOLD_CHART_VERTS];
	uint8 suppressed[SX_MANIFOLD_CHART_VERTS];
	memset( partner, ( int )SX_MF_NONE, sizeof( partner ) );
	memset( suppressed, 0, sizeof( suppressed ) );
	bool ok = true;

	// incident vertices inside all closed reference sides
	for( uint32 i = 0; i < k && ok; i++ )
	{
		if( !MInside( ws.sideIR[i], m ) )
		{
			continue;
		}
		const uint64 keyI = MVertexKey( c, inc, I[i].vertex, fA, fB );
		const uint32 j = MCoincident( R, m, I[i] );
		sxVec3d_t opposite;
		if( j != SX_MF_NONE )
		{
			const uint64 keyR = MVertexKey( c, ref, R[j].vertex, fA, fB );
			if( keyR < keyI )
			{
				partner[j] = ( uint8 )i;
				continue;
			}
			suppressed[j] = 1U;
			opposite = R[j].p;
		}
		else if( !MLift( c, R, m, ws.sideIR[i], I[i], opposite ) )
		{
			ok = false;
			break;
		}
		MEmitCore( c, inc, I[i].p, opposite, keyI );
	}

	// reference vertices inside all closed incident sides
	for( uint32 j = 0; j < m && ok; j++ )
	{
		if( suppressed[j] != 0U || !MInside( ws.sideRI[j], k ) )
		{
			continue;
		}
		const uint64 keyR = MVertexKey( c, ref, R[j].vertex, fA, fB );
		sxVec3d_t opposite;
		if( partner[j] != SX_MF_NONE )
		{
			opposite = I[partner[j]].p;
		}
		else if( !MLift( c, I, k, ws.sideRI[j], R[j], opposite ) )
		{
			ok = false;
			break;
		}
		MEmitCore( c, ref, R[j].p, opposite, keyR );
	}

	// proper crossings of original edges
	for( uint32 i = 0; i < k && ok; i++ )
	{
		const uint32 i1 = ( i + 1U ) % k;
		for( uint32 j = 0; j < m; j++ )
		{
			const uint32 j1 = ( j + 1U ) % m;
			const int s0 = ws.sideIR[i][j];
			const int s1 = ws.sideIR[i1][j];
			if( s0 * s1 >= 0 )
			{
				continue;
			}
			const int r0 = ws.sideRI[j][i];
			const int r1 = ws.sideRI[j1][i];
			if( r0 * r1 >= 0 )
			{
				continue;
			}
			const double tInc = MFraction( c, R[j], R[j1], I[i], I[i1] );
			const double tRef = MFraction( c, I[i], I[i1], R[j], R[j1] );
			const sxVec3d_t pInc = MLerp( I[i].p, I[i1].p, tInc );
			const sxVec3d_t pRef = MLerp( R[j].p, R[j1].p, tRef );
			if( !MChartAgree( c, pInc, pRef ) )
			{
				ok = false;
				break;
			}
			const uint32 eA = ( inc == 0U ) ? I[i].nextEdge : R[j].nextEdge;
			const uint32 eB = ( inc == 0U ) ? R[j].nextEdge : I[i].nextEdge;
			MEmitCore( c, inc, pInc, pRef, MFeature( c, SX_FEATURE_EDGE_EDGE, eA, eB, fA, fB ) );
		}
	}
	return ok && !c.numeric;
}

// Rank-one (segment) or point incident feature of side 1-ref against a prebuilt reference chart.
static bool MRankOneClipWithChart( mfCtx_t& c, const uint32 ref, const sxManifoldChartVertex_t* R, const uint32 m )
{
	const uint32 s = 1U - ref;
	const mfSide_t& sd = c.side[s];
	sxManifoldWorkspace_t& ws = *c.ws;
	const uint32 fA = ( ref == 0U ) ? c.side[0].face : ( c.side[0].certified ? c.side[0].face : SX_ABSENT_FACE );
	const uint32 fB = ( ref == 1U ) ? c.side[1].face : ( c.side[1].certified ? c.side[1].face : SX_ABSENT_FACE );
	sxManifoldChartVertex_t P[2];
	uint32 np = 0;
	int32 segEdge = -1;
	if( sd.extremeCount == 1U )
	{
		MChartPoint( c, sd.v[sd.extremeIds[0]], sd.extremeIds[0], P[0] );
		np = 1;
	}
	else if( sd.extremeCount == 2U )
	{
		segEdge = MFindEdge( *sd.hull, sd.extremeIds[0], sd.extremeIds[1] );
		if( segEdge < 0 )
		{
			return false;
		}
		const uint32 v0 = sd.hull->edgeVerts[segEdge][0];
		const uint32 v1 = sd.hull->edgeVerts[segEdge][1];
		MChartPoint( c, sd.v[v0], v0, P[0] );
		MChartPoint( c, sd.v[v1], v1, P[1] );
		P[0].nextEdge = ( uint8 )segEdge;
		P[1].nextEdge = ( uint8 )segEdge;
		if( P[0].x == P[1].x && P[0].y == P[1].y )
		{
			return false;
		}
		np = 2;
	}
	else
	{
		return false;
	}
	for( uint32 q = 0; q < np; q++ )
	{
		for( uint32 j = 0; j < m; j++ )
		{
			ws.sideIR[q][j] = ( int8 )MOrient( c, R[j], R[( j + 1U ) % m], P[q] );
		}
	}
	uint8 partner[SX_MANIFOLD_CHART_VERTS];
	uint8 suppressed[SX_MANIFOLD_CHART_VERTS];
	memset( partner, ( int )SX_MF_NONE, sizeof( partner ) );
	memset( suppressed, 0, sizeof( suppressed ) );
	bool ok = true;

	// incident endpoints inside all closed reference sides
	for( uint32 q = 0; q < np && ok; q++ )
	{
		if( !MInside( ws.sideIR[q], m ) )
		{
			continue;
		}
		const uint64 keyP = MVertexKey( c, s, P[q].vertex, fA, fB );
		const uint32 j = MCoincident( R, m, P[q] );
		sxVec3d_t opposite;
		if( j != SX_MF_NONE )
		{
			const uint64 keyR = MVertexKey( c, ref, R[j].vertex, fA, fB );
			if( keyR < keyP )
			{
				partner[j] = ( uint8 )q;
				continue;
			}
			suppressed[j] = 1U;
			opposite = R[j].p;
		}
		else if( !MLift( c, R, m, ws.sideIR[q], P[q], opposite ) )
		{
			ok = false;
			break;
		}
		MEmitCore( c, s, P[q].p, opposite, keyP );
	}
	if( np == 1U )
	{
		for( uint32 j = 0; j < m && ok; j++ )
		{
			if( partner[j] != SX_MF_NONE )
			{
				MEmitCore( c, ref, R[j].p, P[0].p, MVertexKey( c, ref, R[j].vertex, fA, fB ) );
			}
		}
		return ok && !c.numeric;
	}

	// reference vertices on the closed segment
	const bool spanX = MAbs( P[1].x - P[0].x ) >= MAbs( P[1].y - P[0].y );
	for( uint32 j = 0; j < m; j++ )
	{
		ws.sideRI[j][0] = ( int8 )MOrient( c, P[0], P[1], R[j] );
	}
	for( uint32 j = 0; j < m && ok; j++ )
	{
		if( suppressed[j] != 0U || ws.sideRI[j][0] != 0 )
		{
			continue;
		}
		const double lo = spanX ? ( ( P[0].x < P[1].x ) ? P[0].x : P[1].x ) : ( ( P[0].y < P[1].y ) ? P[0].y : P[1].y );
		const double hi = spanX ? ( ( P[0].x < P[1].x ) ? P[1].x : P[0].x ) : ( ( P[0].y < P[1].y ) ? P[1].y : P[0].y );
		const double v = spanX ? R[j].x : R[j].y;
		if( v < lo || v > hi )
		{
			continue;
		}
		const sxVec3d_t opposite = ( partner[j] != SX_MF_NONE ) ? P[partner[j]].p : MLerp( P[0].p, P[1].p, MSegParam( P[0], P[1], R[j] ) );
		MEmitCore( c, ref, R[j].p, opposite, MVertexKey( c, ref, R[j].vertex, fA, fB ) );
	}

	// proper crossings of the segment with reference edges
	for( uint32 j = 0; j < m && ok; j++ )
	{
		const uint32 j1 = ( j + 1U ) % m;
		if( ws.sideIR[0][j] * ws.sideIR[1][j] >= 0 || ws.sideRI[j][0] * ws.sideRI[j1][0] >= 0 )
		{
			continue;
		}
		const double tSeg = MFraction( c, R[j], R[j1], P[0], P[1] );
		const double tRef = MFraction( c, P[0], P[1], R[j], R[j1] );
		const sxVec3d_t pS = MLerp( P[0].p, P[1].p, tSeg );
		const sxVec3d_t pR = MLerp( R[j].p, R[j1].p, tRef );
		if( !MChartAgree( c, pS, pR ) )
		{
			ok = false;
			break;
		}
		const uint32 eA = ( s == 0U ) ? ( uint32 )segEdge : R[j].nextEdge;
		const uint32 eB = ( s == 0U ) ? R[j].nextEdge : ( uint32 )segEdge;
		MEmitCore( c, s, pS, pR, MFeature( c, SX_FEATURE_EDGE_EDGE, eA, eB, fA, fB ) );
	}
	return ok && !c.numeric;
}

static bool MRankOneClip( mfCtx_t& c, const uint32 ref )
{
	sxManifoldChartVertex_t* R = c.ws->chart[0];
	uint32 m = 0U;
	if( !MBuildChart( c, ref, c.side[ref].face, R, m, true ) )
	{
		return false;
	}
	return MRankOneClipWithChart( c, ref, R, m );
}

/*
==============================================================================

	Extremes, witness faces and exposed edges (§4.2, §4.3)

==============================================================================
*/

// A's least and B's greatest core projection on n; vertices within delta of each extreme.
void MExtremes( mfCtx_t& c )
{
	for( uint32 s = 0; s < 2U; s++ )
	{
		mfSide_t& sd = c.side[s];
		double best = MDot( sd.v[0], c.n );
		for( uint32 i = 1; i < sd.numVerts; i++ )
		{
			const double p = MDot( sd.v[i], c.n );
			if( ( s == 0U ) ? ( p < best ) : ( p > best ) )
			{
				best = p;
			}
		}
		sd.extreme = best;
		sd.extremeCount = 0U;
		sd.extremeIds[0] = SX_MF_NONE;
		sd.extremeIds[1] = SX_MF_NONE;
		for( uint32 i = 0; i < sd.numVerts; i++ )
		{
			const double p = MDot( sd.v[i], c.n );
			const double d = ( s == 0U ) ? ( p - best ) : ( best - p );
			if( d <= c.delta )
			{
				if( sd.extremeCount < 2U )
				{
					sd.extremeIds[sd.extremeCount] = i;
				}
				sd.extremeCount++;
			}
		}
	}
}

// Per-piece tolerance T = max( 2^-20 L, max residual ) + delta (§4.2 item 2); fills planeDist with residual-free
// signed distances of point pl when requested. Returns T.
double MPieceTolerance( const mfCtx_t& c, const mfSide_t& sd )
{
	const sxHull_t& h = *sd.hull;
	double L = 1.0;
	for( uint32 i = 0; i < h.numVerts; i++ )
	{
		L = MMax( L, MMax( MAbs( ( double )h.x[i] ), MMax( MAbs( ( double )h.y[i] ), MAbs( ( double )h.z[i] ) ) ) );
	}
	double rho = 0.0;
	if( sd.hasFaces )
	{
		for( uint32 f = 0; f < h.numFaces; f++ )
		{
			const sxVec3d_t N = MV( h.plane[f][0], h.plane[f][1], h.plane[f][2] );
			const double hh = h.plane[f][3];
			const double nl = SX_SqrtD( MDot( N, N ) );
			for( uint32 k = 0; k < h.faceCount[f]; k++ )
			{
				const uint32 v = h.faceVerts[h.faceFirst[f] + k];
				const double r = ( MDot( N, MV( h.x[v], h.y[v], h.z[v] ) ) - hh ) / nl;
				rho = MMax( rho, MAbs( r ) );
			}
		}
	}
	return MMax( 0x1.0p-20 * L, rho ) + c.delta;
}

// Desired outward direction in piece coordinates: -n on A, +n on B.
static sxVec3d_t MDesiredLocal( const mfCtx_t& c, const uint32 s )
{
	const sxVec3d_t want = ( s == 0U ) ? MScale( c.n, -1.0 ) : c.n;
	return MRotateT( c.side[s].xf.basis, want );
}

// Flat sidedness: the single face presents the side facing the desired direction.
double MFlatFlip( const mfSide_t& sd, const sxVec3d_t& dl )
{
	if( sd.hull->kind != SX_HULL_FLAT )
	{
		return 1.0;
	}
	const sxVec3d_t N = MV( sd.hull->plane[0][0], sd.hull->plane[0][1], sd.hull->plane[0][2] );
	return ( MDot( N, dl ) < 0.0 ) ? -1.0 : 1.0;
}

uint32 MPickFaceCore( const double* d, const double* a, const uint32 numFaces, const double T, bool& outIsHint )
{
	outIsHint = false;
	uint32 minFace = SX_ABSENT_FACE;
	double minPD = 0.0;
	for( uint32 i = 0; i < numFaces; i++ )
	{
		if( d[i] >= -T )
		{
			const double pd = ( d[i] < 0.0 ) ? -d[i] : d[i];
			if( minFace == SX_ABSENT_FACE || pd < minPD )
			{
				minFace = i;
				minPD = pd;
			}
		}
	}
	if( minFace == SX_ABSENT_FACE )
	{
		outIsHint = true;
		if( numFaces == 0U )
		{
			return SX_ABSENT_FACE;
		}
		uint32 best = 0;
		for( uint32 i = 1; i < numFaces; i++ )
		{
			if( d[i] > d[best] )
			{
				best = i;
			}
		}
		return best;
	}
	uint32 best = minFace;
	double bestAlign = a[minFace];
	bool have = false;
	for( uint32 i = 0; i < numFaces; i++ )
	{
		bool eligible = ( i == minFace );
		if( !eligible && d[i] >= -T )
		{
			const double pd = ( d[i] < 0.0 ) ? -d[i] : d[i];
			eligible = ( pd - minPD ) < T;
		}
		if( !eligible )
		{
			continue;
		}
		if( !have || a[i] > bestAlign )
		{
			best = i;
			bestAlign = a[i];
			have = true;
		}
	}
	return best;
}

// §4.2 items 1-4: PhysX shortlist over the core witness, then loop membership certification.
void MSelectWitnessFace( mfCtx_t& c, const uint32 s )
{
	mfSide_t& sd = c.side[s];
	sd.T = MPieceTolerance( c, sd );
	if( !sd.hasFaces )
	{
		return;
	}
	const sxHull_t& h = *sd.hull;
	const uint32 nf = h.numFaces;
	const sxVec3d_t pl = MRotateT( sd.xf.basis, MSub( sd.core, sd.xf.origin ) );
	const sxVec3d_t dl = MDesiredLocal( c, s );
	const double flip = MFlatFlip( sd, dl );
	double align[SX_MAX_HULL_FACES];
	double* dist = c.ws->planeDist;
	for( uint32 f = 0; f < nf; f++ )
	{
		const sxVec3d_t N = MV( h.plane[f][0], h.plane[f][1], h.plane[f][2] );
		const double hh = h.plane[f][3];
		const double nl = SX_SqrtD( MDot( N, N ) );
		dist[f] = flip * ( ( MDot( N, pl ) - hh ) / nl );
		align[f] = flip * ( MDot( N, dl ) / nl );
	}
	bool hint = false;
	const uint32 face = MPickFaceCore( dist, align, nf, sd.T, hint );
	if( face >= nf )
	{
		return;
	}
	sd.face = face;
	sd.align = align[face];
	if( hint || !( MAbs( dist[face] ) <= sd.T ) )
	{
		return;
	}
	const sxVec3d_t N = MV( h.plane[face][0], h.plane[face][1], h.plane[face][2] );
	const uint32 cnt = h.faceCount[face];
	const uint32 first = h.faceFirst[face];
	for( uint32 k = 0; k < cnt; k++ )
	{
		const uint32 va = h.faceVerts[first + k];
		const uint32 vb = h.faceVerts[first + ( k + 1U ) % cnt];
		const sxVec3d_t a = MV( h.x[va], h.y[va], h.z[va] );
		const sxVec3d_t b = MV( h.x[vb], h.y[vb], h.z[vb] );
		const sxVec3d_t out = MCross( MSub( b, a ), N );
		const double ol = SX_SqrtD( MDot( out, out ) );
		if( !( ol > 0.0 ) )
		{
			return;
		}
		if( !( MDot( out, MSub( pl, a ) ) / ol <= sd.T ) )
		{
			return;
		}
	}
	sd.certified = 1U;
}

// §4.5 item 2: faces incident to the extreme features, greatest outward alignment, ties lowest ID.
void MSelectAxisFace( mfCtx_t& c, const uint32 s )
{
	mfSide_t& sd = c.side[s];
	sd.T = MPieceTolerance( c, sd );
	if( !sd.hasFaces )
	{
		return;
	}
	const sxHull_t& h = *sd.hull;
	const sxVec3d_t dl = MDesiredLocal( c, s );
	const double flip = MFlatFlip( sd, dl );
	const uint32 numIds = ( sd.extremeCount < 2U ) ? sd.extremeCount : 2U;
	uint32 best = SX_ABSENT_FACE;
	double bestAlign = 0.0;
	for( uint32 f = 0; f < h.numFaces; f++ )
	{
		bool incident = false;
		for( uint32 k = 0; k < h.faceCount[f] && !incident; k++ )
		{
			const uint32 v = h.faceVerts[h.faceFirst[f] + k];
			for( uint32 q = 0; q < numIds; q++ )
			{
				incident = incident || ( v == sd.extremeIds[q] );
			}
		}
		if( !incident )
		{
			continue;
		}
		const sxVec3d_t N = MV( h.plane[f][0], h.plane[f][1], h.plane[f][2] );
		const double a = flip * ( MDot( N, dl ) / SX_SqrtD( MDot( N, N ) ) );
		if( best == SX_ABSENT_FACE || a > bestAlign )
		{
			best = f;
			bestAlign = a;
		}
	}
	if( best == SX_ABSENT_FACE )
	{
		return;
	}
	sd.face = best;
	sd.align = bestAlign;
	sd.certified = ( bestAlign > 0.0 ) ? 1U : 0U;
}

double MSegDistSqr( const sxVec3d_t& p, const sxVec3d_t& a, const sxVec3d_t& b )
{
	const sxVec3d_t d = MSub( b, a );
	const double dd = MDot( d, d );
	double t = ( dd > 0.0 ) ? MDot( MSub( p, a ), d ) / dd : 0.0;
	t = ( t < 0.0 ) ? 0.0 : ( ( t > 1.0 ) ? 1.0 : t );
	const sxVec3d_t q = MLerp( a, b, t );
	const sxVec3d_t r = MSub( p, q );
	return MDot( r, r );
}

// Two exposed edges with interior closest parameters and a proper chart crossing emit one kind-2 pair.
// Returns true when that pair was constructed (whether or not it was admitted).
bool MExposedEdgePair( mfCtx_t& c, const bool useWitness )
{
	const mfSide_t& A = c.side[0];
	const mfSide_t& B = c.side[1];
	if( A.extremeCount != 2U || B.extremeCount != 2U || !A.hasFaces || !B.hasFaces )
	{
		return false;
	}
	const int32 eA = MFindEdge( *A.hull, A.extremeIds[0], A.extremeIds[1] );
	const int32 eB = MFindEdge( *B.hull, B.extremeIds[0], B.extremeIds[1] );
	if( eA < 0 || eB < 0 )
	{
		return false;
	}
	const sxVec3d_t a0 = A.v[A.hull->edgeVerts[eA][0]];
	const sxVec3d_t a1 = A.v[A.hull->edgeVerts[eA][1]];
	const sxVec3d_t b0 = B.v[B.hull->edgeVerts[eB][0]];
	const sxVec3d_t b1 = B.v[B.hull->edgeVerts[eB][1]];
	const sxVec3d_t d1 = MSub( a1, a0 );
	const sxVec3d_t d2 = MSub( b1, b0 );
	const sxVec3d_t r = MSub( a0, b0 );
	const double aa = MDot( d1, d1 );
	const double ee = MDot( d2, d2 );
	const double bb = MDot( d1, d2 );
	const double cc = MDot( d1, r );
	const double ff = MDot( d2, r );
	const double denom = aa * ee - bb * bb;
	if( !( aa > 0.0 ) || !( ee > 0.0 ) || !( denom > SX_MF_PARALLEL_REL * aa * ee ) )
	{
		return false;
	}
	const double s = ( bb * ff - cc * ee ) / denom;
	const double t = ( aa * ff - bb * cc ) / denom;
	if( !( s > 0.0 && s < 1.0 && t > 0.0 && t < 1.0 ) )
	{
		return false;
	}
	const sxVec3d_t pA = MLerp( a0, a1, s );
	const sxVec3d_t pB = MLerp( b0, b1, t );
	if( useWitness )
	{
		if( !( MSegDistSqr( A.core, a0, a1 ) <= A.T * A.T ) || !( MSegDistSqr( B.core, b0, b1 ) <= B.T * B.T ) )
		{
			return false;
		}
		if( !( MAbs( MDot( MSub( pA, pB ), c.n ) - c.U ) <= A.T + B.T ) )
		{
			return false;
		}
	}
	sxManifoldChartVertex_t ca0;
	sxManifoldChartVertex_t ca1;
	sxManifoldChartVertex_t cb0;
	sxManifoldChartVertex_t cb1;
	MChartPoint( c, a0, A.hull->edgeVerts[eA][0], ca0 );
	MChartPoint( c, a1, A.hull->edgeVerts[eA][1], ca1 );
	MChartPoint( c, b0, B.hull->edgeVerts[eB][0], cb0 );
	MChartPoint( c, b1, B.hull->edgeVerts[eB][1], cb1 );
	if( MOrient( c, cb0, cb1, ca0 ) * MOrient( c, cb0, cb1, ca1 ) >= 0 )
	{
		return false;
	}
	if( MOrient( c, ca0, ca1, cb0 ) * MOrient( c, ca0, ca1, cb1 ) >= 0 )
	{
		return false;
	}
	const uint32 fA = A.certified ? A.face : SX_ABSENT_FACE;
	const uint32 fB = B.certified ? B.face : SX_ABSENT_FACE;
	c.edgeA = eA;
	c.edgeB = eB;
	MEmitCore( c, 0U, pA, pB, MFeature( c, SX_FEATURE_EDGE_EDGE, ( uint32 )eA, ( uint32 )eB, fA, fB ) );
	return true;
}

/*
==============================================================================

	Sole witness fallback (§4.5 item 1)

==============================================================================
*/

void MSole( mfCtx_t& c )
{
	if( !c.haveWitness )
	{
		return;
	}
	idVec3 lA;
	idVec3 lB;
	float g = 0.0f;
	if( !MGap( c.frame, c.nW, c.wA, c.wB, lA, lB, g ) )
	{
		return;
	}
	const double allow = ( c.eta + c.convErr ) + 0x1.0p-23 * MAbs( c.distance ) + 0x1.0p-126;
	if( !( MAbs( ( double )g - c.distance ) <= allow ) )
	{
		return;
	}
	const uint32 fA = c.side[0].certified ? c.side[0].face : SX_ABSENT_FACE;
	const uint32 fB = c.side[1].certified ? c.side[1].face : SX_ABSENT_FACE;
	// the witnesses already carry their radius offsets: never offset them again
	MEmit( c, c.wA, c.wB, MFeature( c, SX_FEATURE_SOLE, SX_ABSENT_ID, SX_ABSENT_ID, fA, fB ) );
}

/*
==============================================================================

	Lower-dimensional and subdivided rim clipping (§4.3)

==============================================================================
*/

static inline bool MIsExtremeVert( const mfCtx_t& c, const uint32 s, const uint32 vid )
{
	const mfSide_t& sd = c.side[s];
	const double p = MDot( sd.v[vid], c.n );
	const double d = ( s == 0U ) ? ( p - sd.extreme ) : ( sd.extreme - p );
	return d <= c.delta;
}

// Collects registered edges of a straight exposed rim (all extreme vertices collinear in chart).
static bool MCollectStraightRimEdges( mfCtx_t& c, const uint32 s, uint8* outEdges, uint32& outCount )
{
	const mfSide_t& sd = c.side[s];
	const sxHull_t& h = *sd.hull;
	outCount = 0U;
	if( !sd.hasFaces || sd.extremeCount < 2U )
	{
		return false;
	}
	if( sd.extremeCount == 2U )
	{
		const int32 e = MFindEdge( h, sd.extremeIds[0], sd.extremeIds[1] );
		if( e < 0 )
		{
			return false;
		}
		outEdges[0] = ( uint8 )e;
		outCount = 1U;
		return true;
	}
	sxManifoldChartVertex_t pts[SX_MAX_HULL_VERTS];
	uint32 np = 0U;
	for( uint32 i = 0; i < sd.numVerts; i++ )
	{
		if( MIsExtremeVert( c, s, i ) )
		{
			MChartPoint( c, sd.v[i], i, pts[np++] );
		}
	}
	if( np < 3U )
	{
		return false;
	}
	// Find two distinct chart points to define the line, then require all others collinear
	uint32 anchor = 1U;
	while( anchor < np && pts[anchor].x == pts[0].x && pts[anchor].y == pts[0].y )
	{
		anchor++;
	}
	if( anchor >= np )
	{
		return false;
	}
	for( uint32 i = 1U; i < np; i++ )
	{
		if( i == anchor )
		{
			continue;
		}
		if( MOrient( c, pts[0], pts[anchor], pts[i] ) != 0 )
		{
			return false;
		}
	}
	for( uint32 e = 0; e < h.numEdges; e++ )
	{
		if( MIsExtremeVert( c, s, h.edgeVerts[e][0] ) && MIsExtremeVert( c, s, h.edgeVerts[e][1] ) )
		{
			outEdges[outCount++] = ( uint8 )e;
		}
	}
	return outCount > 0U;
}

// Clips a rank-one, point, or straight subdivided exposed rim on side 1-ref against ref's face.
bool MRankOneOrRimClip( mfCtx_t& c, const uint32 ref )
{
	const uint32 s = 1U - ref;
	mfSide_t& sd = c.side[s];
	if( sd.extremeCount == 1U || sd.extremeCount == 2U )
	{
		return MRankOneClip( c, ref );
	}
	uint8 edges[SX_MAX_HULL_EDGES];
	uint32 numEdges = 0U;
	if( !MCollectStraightRimEdges( c, s, edges, numEdges ) )
	{
		return false;
	}
	sxManifoldChartVertex_t* R = c.ws->chart[0];
	uint32 m = 0U;
	if( !MBuildChart( c, ref, c.side[ref].face, R, m, true ) )
	{
		return false;
	}
	const uint32 savedCount = sd.extremeCount;
	const uint32 savedId0 = sd.extremeIds[0];
	const uint32 savedId1 = sd.extremeIds[1];
	bool anyOk = false;
	for( uint32 k = 0; k < numEdges; k++ )
	{
		const uint32 e = edges[k];
		sd.extremeCount = 2U;
		sd.extremeIds[0] = sd.hull->edgeVerts[e][0];
		sd.extremeIds[1] = sd.hull->edgeVerts[e][1];
		if( MRankOneClipWithChart( c, ref, R, m ) )
		{
			anyOk = true;
		}
		if( c.overflow || c.numeric )
		{
			break;
		}
	}
	sd.extremeCount = savedCount;
	sd.extremeIds[0] = savedId0;
	sd.extremeIds[1] = savedId1;
	return anyOk && !c.numeric;
}

bool MOnChartSeg( const sxManifoldChartVertex_t& a, const sxManifoldChartVertex_t& b, const sxManifoldChartVertex_t& p )
{
	const bool spanX = MAbs( b.x - a.x ) >= MAbs( b.y - a.y );
	const double lo = spanX ? ( ( a.x < b.x ) ? a.x : b.x ) : ( ( a.y < b.y ) ? a.y : b.y );
	const double hi = spanX ? ( ( a.x < b.x ) ? b.x : a.x ) : ( ( a.y < b.y ) ? b.y : a.y );
	const double v = spanX ? p.x : p.y;
	return v >= lo && v <= hi;
}

static void MEmitCoincidentPair( mfCtx_t& c, const uint32 vA, const uint32 vB, const uint32 fA, const uint32 fB )
{
	const uint64 keyA = MVertexKey( c, 0U, vA, fA, fB );
	const uint64 keyB = MVertexKey( c, 1U, vB, fA, fB );
	if( keyA < keyB )
	{
		MEmitCore( c, 0U, c.side[0].v[vA], c.side[1].v[vB], keyA );
	}
	else
	{
		MEmitCore( c, 1U, c.side[1].v[vB], c.side[0].v[vA], keyB );
	}
}

// Lower-dimensional exposed feature pairs when no certified face clip applies:
// point-point, point-segment, parallel overlapping segments, endpoint touches, and subdivided rims.
bool MExposedLowerDim( mfCtx_t& c, const bool useWitness )
{
	const mfSide_t& A = c.side[0];
	const mfSide_t& B = c.side[1];
	if( !A.hasFaces || !B.hasFaces )
	{
		return false;
	}
	const uint32 fA = A.certified ? A.face : SX_ABSENT_FACE;
	const uint32 fB = B.certified ? B.face : SX_ABSENT_FACE;

	// Point vs point
	if( A.extremeCount == 1U && B.extremeCount == 1U )
	{
		const uint32 vA = A.extremeIds[0];
		const uint32 vB = B.extremeIds[0];
		const sxVec3d_t pA = A.v[vA];
		const sxVec3d_t pB = B.v[vB];
		if( !MChartAgree( c, pA, pB ) )
		{
			return false;
		}
		if( useWitness )
		{
			const sxVec3d_t dA = MSub( pA, A.core );
			const sxVec3d_t dB = MSub( pB, B.core );
			if( !( MDot( dA, dA ) <= A.T * A.T ) || !( MDot( dB, dB ) <= B.T * B.T ) )
			{
				return false;
			}
			if( !( MAbs( MDot( MSub( pA, pB ), c.n ) - c.U ) <= A.T + B.T ) )
			{
				return false;
			}
		}
		MEmitCoincidentPair( c, vA, vB, fA, fB );
		return !c.numeric;
	}

	// Point vs segment (or straight rim)
	if( A.extremeCount == 1U || B.extremeCount == 1U )
	{
		const uint32 pSide = ( A.extremeCount == 1U ) ? 0U : 1U;
		const uint32 eSide = 1U - pSide;
		const mfSide_t& sp = c.side[pSide];
		const mfSide_t& se = c.side[eSide];
		const uint32 vP = sp.extremeIds[0];
		uint8 edges[SX_MAX_HULL_EDGES];
		uint32 numEdges = 0U;
		if( !MCollectStraightRimEdges( c, eSide, edges, numEdges ) )
		{
			return false;
		}
		if( useWitness )
		{
			const sxVec3d_t dP = MSub( sp.v[vP], sp.core );
			if( !( MDot( dP, dP ) <= sp.T * sp.T ) )
			{
				return false;
			}
		}
		sxManifoldChartVertex_t cP;
		MChartPoint( c, sp.v[vP], vP, cP );
		bool emitted = false;
		for( uint32 k = 0; k < numEdges; k++ )
		{
			const uint32 e = edges[k];
			const uint32 ev0 = se.hull->edgeVerts[e][0];
			const uint32 ev1 = se.hull->edgeVerts[e][1];
			sxManifoldChartVertex_t c0;
			sxManifoldChartVertex_t c1;
			MChartPoint( c, se.v[ev0], ev0, c0 );
			MChartPoint( c, se.v[ev1], ev1, c1 );
			if( MOrient( c, c0, c1, cP ) != 0 || !MOnChartSeg( c0, c1, cP ) )
			{
				continue;
			}
			if( useWitness && !( MSegDistSqr( se.core, c0.p, c1.p ) <= se.T * se.T ) )
			{
				continue;
			}
			if( cP.x == c0.x && cP.y == c0.y )
			{
				MEmitCoincidentPair( c, ( pSide == 0U ) ? vP : ev0, ( pSide == 0U ) ? ev0 : vP, fA, fB );
				emitted = true;
			}
			else if( cP.x == c1.x && cP.y == c1.y )
			{
				MEmitCoincidentPair( c, ( pSide == 0U ) ? vP : ev1, ( pSide == 0U ) ? ev1 : vP, fA, fB );
				emitted = true;
			}
			else
			{
				const sxVec3d_t pOther = MLerp( c0.p, c1.p, MSegParam( c0, c1, cP ) );
				if( MChartAgree( c, cP.p, pOther ) )
				{
					MEmitCore( c, pSide, cP.p, pOther, MVertexKey( c, pSide, vP, fA, fB ) );
					emitted = true;
				}
			}
		}
		return emitted && !c.numeric;
	}

	// Segment / straight rim vs segment / straight rim
	uint8 edgesA[SX_MAX_HULL_EDGES];
	uint8 edgesB[SX_MAX_HULL_EDGES];
	uint32 nEA = 0U;
	uint32 nEB = 0U;
	if( !MCollectStraightRimEdges( c, 0U, edgesA, nEA ) || !MCollectStraightRimEdges( c, 1U, edgesB, nEB ) )
	{
		return false;
	}
	bool emitted = false;
	for( uint32 ia = 0; ia < nEA; ia++ )
	{
		const uint32 ea = edgesA[ia];
		const uint32 va0 = A.hull->edgeVerts[ea][0];
		const uint32 va1 = A.hull->edgeVerts[ea][1];
		sxManifoldChartVertex_t ca0;
		sxManifoldChartVertex_t ca1;
		MChartPoint( c, A.v[va0], va0, ca0 );
		MChartPoint( c, A.v[va1], va1, ca1 );
		if( ca0.x == ca1.x && ca0.y == ca1.y )
		{
			continue;
		}
		for( uint32 ib = 0; ib < nEB; ib++ )
		{
			const uint32 eb = edgesB[ib];
			const uint32 vb0 = B.hull->edgeVerts[eb][0];
			const uint32 vb1 = B.hull->edgeVerts[eb][1];
			sxManifoldChartVertex_t cb0;
			sxManifoldChartVertex_t cb1;
			MChartPoint( c, B.v[vb0], vb0, cb0 );
			MChartPoint( c, B.v[vb1], vb1, cb1 );
			if( cb0.x == cb1.x && cb0.y == cb1.y )
			{
				continue;
			}
			const int oB0 = MOrient( c, ca0, ca1, cb0 );
			const int oB1 = MOrient( c, ca0, ca1, cb1 );
			const int oA0 = MOrient( c, cb0, cb1, ca0 );
			const int oA1 = MOrient( c, cb0, cb1, ca1 );

			if( oB0 == 0 && oB1 == 0 )
			{
				// Collinear parallel segments on the same line: intersect along greater span, tie X
				const bool spanX = MAbs( ca1.x - ca0.x ) >= MAbs( ca1.y - ca0.y );
				const double aVal0 = spanX ? ca0.x : ca0.y;
				const double aVal1 = spanX ? ca1.x : ca1.y;
				const double bVal0 = spanX ? cb0.x : cb0.y;
				const double bVal1 = spanX ? cb1.x : cb1.y;
				const bool flipA = aVal0 > aVal1;
				const bool flipB = bVal0 > bVal1;
				const sxManifoldChartVertex_t& aLo = flipA ? ca1 : ca0;
				const sxManifoldChartVertex_t& aHi = flipA ? ca0 : ca1;
				const sxManifoldChartVertex_t& bLo = flipB ? cb1 : cb0;
				const sxManifoldChartVertex_t& bHi = flipB ? cb0 : cb1;
				const double avLo = flipA ? aVal1 : aVal0;
				const double avHi = flipA ? aVal0 : aVal1;
				const double bvLo = flipB ? bVal1 : bVal0;
				const double bvHi = flipB ? bVal0 : bVal1;
				const double ovLo = ( avLo > bvLo ) ? avLo : bvLo;
				const double ovHi = ( avHi < bvHi ) ? avHi : bvHi;
				if( ovLo > ovHi )
				{
					continue;
				}
				const double ends[2] = { ovLo, ovHi };
				const uint32 nEnds = ( ovHi > ovLo ) ? 2U : 1U;
				for( uint32 q = 0; q < nEnds; q++ )
				{
					const double ev = ends[q];
					const bool hitALo = ( ev == avLo );
					const bool hitAHi = ( ev == avHi );
					const bool hitBLo = ( ev == bvLo );
					const bool hitBHi = ( ev == bvHi );
					const bool hitA = hitALo || hitAHi;
					const bool hitB = hitBLo || hitBHi;
					if( hitA && hitB )
					{
						const sxManifoldChartVertex_t& pa = hitALo ? aLo : aHi;
						const sxManifoldChartVertex_t& pb = hitBLo ? bLo : bHi;
						if( MChartAgree( c, pa.p, pb.p ) )
						{
							MEmitCoincidentPair( c, pa.vertex, pb.vertex, fA, fB );
							emitted = true;
						}
					}
					else if( hitA )
					{
						const sxManifoldChartVertex_t& pa = hitALo ? aLo : aHi;
						const sxVec3d_t pB = MLerp( cb0.p, cb1.p, MSegParam( cb0, cb1, pa ) );
						if( MChartAgree( c, pa.p, pB ) )
						{
							MEmitCore( c, 0U, pa.p, pB, MVertexKey( c, 0U, pa.vertex, fA, fB ) );
							emitted = true;
						}
					}
					else if( hitB )
					{
						const sxManifoldChartVertex_t& pb = hitBLo ? bLo : bHi;
						const sxVec3d_t pA = MLerp( ca0.p, ca1.p, MSegParam( ca0, ca1, pb ) );
						if( MChartAgree( c, pA, pb.p ) )
						{
							MEmitCore( c, 1U, pb.p, pA, MVertexKey( c, 1U, pb.vertex, fA, fB ) );
							emitted = true;
						}
					}
				}
			}
			else if( oB0 * oB1 < 0 && oA0 * oA1 < 0 )
			{
				const double tA = MFraction( c, cb0, cb1, ca0, ca1 );
				const double tB = MFraction( c, ca0, ca1, cb0, cb1 );
				const sxVec3d_t pA = MLerp( ca0.p, ca1.p, tA );
				const sxVec3d_t pB = MLerp( cb0.p, cb1.p, tB );
				if( MChartAgree( c, pA, pB ) )
				{
					if( !useWitness || MAbs( MDot( MSub( pA, pB ), c.n ) - c.U ) <= A.T + B.T )
					{
						MEmitCore( c, 0U, pA, pB, MFeature( c, SX_FEATURE_EDGE_EDGE, ea, eb, fA, fB ) );
						emitted = true;
					}
				}
			}
			else
			{
				// Endpoint touch between non-collinear segments
				const sxManifoldChartVertex_t aPts[2] = { ca0, ca1 };
				const sxManifoldChartVertex_t bPts[2] = { cb0, cb1 };
				const int oA[2] = { oA0, oA1 };
				const int oB[2] = { oB0, oB1 };
				bool handledB[2] = { false, false };
				for( uint32 p = 0; p < 2U; p++ )
				{
					if( oA[p] != 0 || !MOnChartSeg( cb0, cb1, aPts[p] ) )
					{
						continue;
					}
					if( aPts[p].x == cb0.x && aPts[p].y == cb0.y )
					{
						handledB[0] = true;
						MEmitCoincidentPair( c, aPts[p].vertex, cb0.vertex, fA, fB );
						emitted = true;
					}
					else if( aPts[p].x == cb1.x && aPts[p].y == cb1.y )
					{
						handledB[1] = true;
						MEmitCoincidentPair( c, aPts[p].vertex, cb1.vertex, fA, fB );
						emitted = true;
					}
					else
					{
						const sxVec3d_t pB = MLerp( cb0.p, cb1.p, MSegParam( cb0, cb1, aPts[p] ) );
						if( MChartAgree( c, aPts[p].p, pB ) )
						{
							MEmitCore( c, 0U, aPts[p].p, pB, MVertexKey( c, 0U, aPts[p].vertex, fA, fB ) );
							emitted = true;
						}
					}
				}
				for( uint32 p = 0; p < 2U; p++ )
				{
					if( handledB[p] || oB[p] != 0 || !MOnChartSeg( ca0, ca1, bPts[p] ) )
					{
						continue;
					}
					const sxVec3d_t pA = MLerp( ca0.p, ca1.p, MSegParam( ca0, ca1, bPts[p] ) );
					if( MChartAgree( c, pA, bPts[p].p ) )
					{
						MEmitCore( c, 1U, bPts[p].p, pA, MVertexKey( c, 1U, bPts[p].vertex, fA, fB ) );
						emitted = true;
					}
				}
			}
			if( c.overflow || c.numeric )
			{
				return false;
			}
		}
	}
	return emitted && !c.numeric;
}

} // namespace sxManifold
