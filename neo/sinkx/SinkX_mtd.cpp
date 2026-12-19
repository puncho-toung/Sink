/*
===========================================================================

SinkX Deterministic Physics Engine
Overlap depth / minimum translation distance between two convex pieces (M1-D2).

Every predicate first runs in outward-rounded binary64 interval arithmetic on
the represented affine expression (binary64 transform coefficients applied to
stored binary32 vertices). When the enclosure cannot decide a sign it is
recomputed from the same dyadic leaves with fixed-limb signed exact dyadics
held in the query workspace. Exhaustion yields SX_MTD_INDETERMINATE.

===========================================================================
*/

#include "SinkX_mtd_local.h"

#include <string.h>

using namespace sxMtd;

/*
===============================================================================

	Posed geometry in A's COM frame

===============================================================================
*/

template<class AL>
static auto PosedV( const AL& al, const int p, const uint32 i )
{
	return V3Add( al.RV( p, i ), al.T( p ) );
}

template<class AL>
static auto FaceNormal( const AL& al, const int p, const uint32 f )
{
	const sxMtdFace_t& face = al.q->ws->faces[p][f];
	auto n = V3Cross( al.RVD( p, face.verts[1], face.verts[0] ), al.RVD( p, face.verts[2], face.verts[0] ) );
	if( ( face.flags & 1U ) != 0U )
	{
		return V3Neg( n );
	}
	return n;
}

template<class AL>
static auto EdgeVec( const AL& al, const int p, const uint32 e )
{
	const sxMtdEdge_t& edge = al.q->ws->edges[p][e];
	return al.RVD( p, edge.verts[1], edge.verts[0] );
}

/*
================================================
mtdAxis_t
Candidate direction key: family 0 = A face, 1 = B face, 2 = edge pair
(featA, featB), 3 = coplanar-flat in-plane normal (featA = side, featB =
edge). neg selects -raw; ia / ib are the A-minimizing and B-maximizing
vertices of the directed exit.
================================================
*/
struct mtdAxis_t
{
	uint32	family;
	uint32	featA;
	uint32	featB;
	uint32	sense;
	uint32	neg;
	uint32	ia;
	uint32	ib;
};

struct mtdBest_t
{
	bool		valid;
	bool		zero;
	mtdAxis_t	ax;
};

static mtdAxis_t MakeAxis( const uint32 family, const uint32 featA, const uint32 featB )
{
	mtdAxis_t ax;
	ax.family = family;
	ax.featA = featA;
	ax.featB = featB;
	ax.sense = 0U;
	ax.neg = 0U;
	ax.ia = 0U;
	ax.ib = 0U;
	return ax;
}

template<class AL>
static auto AxisRaw( const AL& al, const mtdAxis_t& ax )
{
	if( ax.family <= 1U )
	{
		return FaceNormal( al, static_cast<int>( ax.family ), ax.featA );
	}
	if( ax.family == 2U )
	{
		return V3Cross( EdgeVec( al, 0, ax.featA ), EdgeVec( al, 1, ax.featB ) );
	}
	return V3Cross( FaceNormal( al, 0, 0U ), EdgeVec( al, static_cast<int>( ax.featA ), ax.featB ) );
}

template<class AL>
static auto AxisDir( const AL& al, const mtdAxis_t& ax )
{
	auto k = AxisRaw( al, ax );
	if( ax.neg != 0U )
	{
		return V3Neg( k );
	}
	return k;
}

// Directed exit numerator (b_max - a_min) . dir for the stored extreme vertices.
template<class AL, class V>
static auto AxisP( const AL& al, const mtdAxis_t& ax, const V& dir )
{
	return V3Dot( V3Add( V3Sub( al.RV( 1, ax.ib ), al.RV( 0, ax.ia ) ), V3Sub( al.T( 1 ), al.T( 0 ) ) ), dir );
}

/*
===============================================================================

	Publication (M1-D2 §4.1)

===============================================================================
*/

// Direction of an exact vector as binary64, scaled so the largest component is near one.
static bool ExVecToDouble( mtdQuery_t& q, const mtdV3_t<mtdEx_t>& v, double out[3] )
{
	const mtdEx_t* c[3] = { &v.x, &v.y, &v.z };
	uint64 w[3] = { 0, 0, 0 };
	int64 e[3] = { 0, 0, 0 };
	bool nz[3] = { false, false, false };
	bool any = false;
	int64 top = 0;
	for( int k = 0; k < 3; k++ )
	{
		if( c[k]->r < 0 )
		{
			return false;
		}
		const sxMtdDyadic_t& d = q.ws->exact[c[k]->r];
		if( d.used == 0U )
		{
			continue;
		}
		const uint32 u = d.used;
		uint64 win;
		int64 base;
		if( u >= 2U )
		{
			win = ( static_cast<uint64>( d.limbs[u - 1U] ) << 32 ) | d.limbs[u - 2U];
			base = 32 * static_cast<int64>( u - 2U );
		}
		else
		{
			win = d.limbs[0];
			base = 0;
		}
		uint32 bl = MBitLen64( win );
		if( bl > 53U )
		{
			win >>= ( bl - 53U );
			base += static_cast<int64>( bl - 53U );
			bl = 53U;
		}
		w[k] = win;
		e[k] = static_cast<int64>( d.exp2 ) + base;
		nz[k] = true;
		const int64 t = e[k] + static_cast<int64>( bl );
		if( !any || t > top )
		{
			top = t;
		}
		any = true;
	}
	if( !any )
	{
		return false;
	}
	for( int k = 0; k < 3; k++ )
	{
		out[k] = 0.0;
		if( !nz[k] )
		{
			continue;
		}
		const int64 sh = e[k] - top;
		if( sh < -1000 )
		{
			continue;
		}
		const double scale = MB2D( static_cast<uint64>( sh + 1023 ) << 52 );
		const double mag = static_cast<double>( static_cast<int64>( w[k] ) ) * scale;
		out[k] = ( q.ws->exact[c[k]->r].sign != 0U ) ? -mag : mag;
	}
	return true;
}

// Rotates an A-frame direction through A's COM-to-world basis (unless already world) and normalizes.
static bool FinishNormal( mtdQuery_t& q, const double dIn[3], const bool world, idVec3& out )
{
	double m = 0.0;
	for( int k = 0; k < 3; k++ )
	{
		const double a = MAbs( dIn[k] );
		m = ( a > m ) ? a : m;
	}
	if( !( m > 0.0 ) || !MFinite( m ) )
	{
		return false;
	}
	const sxVec3d_t d = MV( dIn[0] / m, dIn[1] / m, dIn[2] / m );
	sxVec3d_t wv = world ? d : MRotD( q.worldBasis, d );
	double wm = MAbs( wv.x );
	wm = ( MAbs( wv.y ) > wm ) ? MAbs( wv.y ) : wm;
	wm = ( MAbs( wv.z ) > wm ) ? MAbs( wv.z ) : wm;
	if( !( wm > 0.0 ) || !MFinite( wm ) )
	{
		return false;
	}
	wv = MV( wv.x / wm, wv.y / wm, wv.z / wm );
	const double len2 = ( ( wv.x * wv.x ) + ( wv.y * wv.y ) ) + ( wv.z * wv.z );
	const double len = SX_SqrtD( len2 );
	if( !( len > 0.0 ) || !MFinite( len ) )
	{
		return false;
	}
	const float fx = static_cast<float>( wv.x / len );
	const float fy = static_cast<float>( wv.y / len );
	const float fz = static_cast<float>( wv.z / len );
	if( !MFiniteF( fx ) || !MFiniteF( fy ) || !MFiniteF( fz ) )
	{
		return false;
	}
	out.x = MCanonF( fx );
	out.y = MCanonF( fy );
	out.z = MCanonF( fz );
	return true;
}

template<class FN>
static bool PublishNormal( mtdQuery_t& q, const FN& dirFn, const bool negate, idVec3& out )
{
	if( q.fail )
	{
		return false;
	}
	double d[3] = { 0.0, 0.0, 0.0 };
	bool have = false;
	{
		const mtdIvAlg_t ia = { &q };
		const mtdV3_t<mtdIv_t> v = dirFn( ia );
		const mtdIv_t c[3] = { v.x, v.y, v.z };
		bool ok = true;
		double m = 0.0;
		for( int k = 0; k < 3; k++ )
		{
			if( !MFinite( c[k].lo ) || !MFinite( c[k].hi ) )
			{
				ok = false;
				break;
			}
			d[k] = ( 0.5 * c[k].lo ) + ( 0.5 * c[k].hi );
			const double a = MAbs( d[k] );
			m = ( a > m ) ? a : m;
		}
		if( ok && m > 0.0 )
		{
			for( int k = 0; k < 3; k++ )
			{
				const double width = c[k].hi - c[k].lo;
				if( !MFinite( width ) || width > m * MTD_DIR_REL_WIDTH )
				{
					ok = false;
				}
			}
			have = ok;
		}
	}
	if( !have )
	{
		q.diag.exactFallbacks++;
		const mtdExAlg_t ea = { &q };
		const mtdV3_t<mtdEx_t> v = dirFn( ea );
		if( q.fail || !ExVecToDouble( q, v, d ) )
		{
			return false;
		}
	}
	if( negate )
	{
		d[0] = -d[0];
		d[1] = -d[1];
		d[2] = -d[2];
	}
	return FinishNormal( q, d, false, out );
}

/*
================
DepthCmp

sign( d - m ) for d = a + sigma * sqrt( X / Y ), X >= 0, Y > 0, compared
exactly through squares of nonnegative quantities.
================
*/
template<class FA, class FX, class FY>
static int DepthCmp( mtdQuery_t& q, const int sigma, const FA& fa, const FX& fx, const FY& fy, const double m )
{
	const int su = MSign( q, [&]( const auto& al ) { return fa( al ) - al.D( m ); } );
	if( su == MTD_FAIL )
	{
		return MTD_FAIL;
	}
	if( sigma > 0 )
	{
		if( su > 0 )
		{
			return 1;
		}
		if( su == 0 )
		{
			const int sx = MSign( q, fx );
			return ( sx == MTD_FAIL ) ? MTD_FAIL : ( ( sx > 0 ) ? 1 : 0 );
		}
		return MSign( q, [&]( const auto& al )
		{
			const auto u = fa( al ) - al.D( m );
			return fx( al ) - ( ( u * u ) * fy( al ) );
		} );
	}
	if( su < 0 )
	{
		return -1;
	}
	if( su == 0 )
	{
		const int sx = MSign( q, fx );
		return ( sx == MTD_FAIL ) ? MTD_FAIL : ( ( sx > 0 ) ? -1 : 0 );
	}
	return MSign( q, [&]( const auto& al )
	{
		const auto u = fa( al ) - al.D( m );
		return ( ( u * u ) * fy( al ) ) - fx( al );
	} );
}

static double MidBelow( const uint32 bits )
{
	return ( MFloatBitsToDouble( bits - 1U ) + MFloatBitsToDouble( bits ) ) * 0.5;
}

/*
================
PublishDepth

Certified binary32 round-to-nearest-even of a positive depth: the largest
normal float whose lower midpoint does not exceed d, with exact ties to even.
Unpublishable (subnormal-small or overflowing) depths fail.
================
*/
template<class FA, class FX, class FY>
static bool PublishDepth( mtdQuery_t& q, const int sigma, const FA& fa, const FX& fx, const FY& fy, float& out )
{
	int c = DepthCmp( q, sigma, fa, fx, fy, MidBelow( MTD_FLT_MIN_BITS ) );
	if( c == MTD_FAIL || c < 0 )
	{
		return false;
	}
	const double overflowMid = MFloatBitsToDouble( MTD_FLT_MAX_BITS ) + 0x1p+103;
	c = DepthCmp( q, sigma, fa, fx, fy, overflowMid );
	if( c == MTD_FAIL || c >= 0 )
	{
		return false;
	}
	uint32 lo = MTD_FLT_MIN_BITS;
	uint32 hi = MTD_FLT_MAX_BITS;
	while( lo < hi )
	{
		const uint32 mid = lo + ( ( hi - lo + 1U ) >> 1 );
		c = DepthCmp( q, sigma, fa, fx, fy, MidBelow( mid ) );
		if( c == MTD_FAIL )
		{
			return false;
		}
		if( c >= 0 )
		{
			lo = mid;
		}
		else
		{
			hi = mid - 1U;
		}
	}
	c = DepthCmp( q, sigma, fa, fx, fy, MidBelow( lo ) );
	if( c == MTD_FAIL )
	{
		return false;
	}
	if( c == 0 && ( lo & 1U ) != 0U )
	{
		lo--;
	}
	const float f = MB2F( lo );
	if( !MFiniteF( f ) || !( f > 0.0f ) )
	{
		return false;
	}
	out = f;
	return true;
}

/*
===============================================================================

	SAT over face axes and admissible edge pairs (M1-D2 §4.2)

===============================================================================
*/

static void ProjectIv( mtdQuery_t& q, const int p, const mtdV3_t<mtdIv_t>& dir )
{
	const mtdIvAlg_t ia = { &q };
	const uint32 n = q.hull[p]->numVerts;
	for( uint32 i = 0; i < n; i++ )
	{
		const mtdIv_t v = V3Dot( ia.RV( p, i ), dir );
		q.ws->projLo[p][i] = v.lo;
		q.ws->projHi[p][i] = v.hi;
	}
}

// Extreme vertex along AxisDir( ax ) from the streamed enclosures; exact ties keep the lowest ID.
static int Extreme( mtdQuery_t& q, const int p, const mtdAxis_t& ax, const bool wantMax )
{
	if( ax.family == static_cast<uint32>( p ) )
	{
		const sxMtdFace_t& f = q.ws->faces[p][ax.featA];
		const bool onFace = ( q.hull[p]->kind == SX_HULL_FLAT ) || ( wantMax == ( ax.neg == 0U ) );
		if( onFace && f.vertexMask != 0ULL )
		{
			return static_cast<int>( MLowBit( f.vertexMask ) );
		}
	}
	const uint32 n = q.hull[p]->numVerts;
	const double* lo = q.ws->projLo[p];
	const double* hi = q.ws->projHi[p];
	double bound = wantMax ? lo[0] : hi[0];
	for( uint32 i = 1; i < n; i++ )
	{
		if( wantMax )
		{
			bound = ( lo[i] > bound ) ? lo[i] : bound;
		}
		else
		{
			bound = ( hi[i] < bound ) ? hi[i] : bound;
		}
	}
	int best = -1;
	for( uint32 i = 0; i < n; i++ )
	{
		const bool cand = wantMax ? !( hi[i] < bound ) : !( lo[i] > bound );
		if( !cand )
		{
			continue;
		}
		if( best < 0 )
		{
			best = static_cast<int>( i );
			continue;
		}
		const uint32 b = static_cast<uint32>( best );
		const int s = MSign( q, [&]( const auto& al ) { return V3Dot( al.RVD( p, i, b ), AxisDir( al, ax ) ); } );
		if( s == MTD_FAIL )
		{
			return -1;
		}
		if( wantMax ? ( s > 0 ) : ( s < 0 ) )
		{
			best = static_cast<int>( i );
		}
	}
	return best;
}

// Tests one directed axis. best == NULL only certifies separation.
static int TestAxis( mtdQuery_t& q, const mtdAxis_t& ax, mtdBest_t* best, mtdAxis_t& sep )
{
	q.diag.testedAxes++;
	const int s = MSign( q, [&]( const auto& al )
	{
		const auto d = AxisDir( al, ax );
		return AxisP( al, ax, d );
	} );
	if( s == MTD_FAIL )
	{
		return MTD_FAIL;
	}
	if( s < 0 )
	{
		sep = ax;
		return MTD_SEPARATE;
	}
	if( best == NULL )
	{
		return MTD_CONTINUE;
	}
	if( !best->valid )
	{
		best->valid = true;
		best->zero = ( s == 0 );
		best->ax = ax;
		return MTD_CONTINUE;
	}
	if( best->zero )
	{
		return MTD_CONTINUE;
	}
	if( s == 0 )
	{
		best->zero = true;
		best->ax = ax;
		return MTD_CONTINUE;
	}
	const mtdAxis_t& bx = best->ax;
	const int c = MSign( q, [&]( const auto& al )
	{
		const auto dn = AxisDir( al, ax );
		const auto pn = AxisP( al, ax, dn );
		const auto db = AxisDir( al, bx );
		const auto pb = AxisP( al, bx, db );
		return ( ( pn * pn ) * V3Dot( db, db ) ) - ( ( pb * pb ) * V3Dot( dn, dn ) );
	} );
	if( c == MTD_FAIL )
	{
		return MTD_FAIL;
	}
	if( c < 0 )
	{
		best->ax = ax;
	}
	return MTD_CONTINUE;
}

// Projects both cores on a line (ax0.neg already canonical) and tests sense 0 then sense 1.
static int SenseAxes( mtdQuery_t& q, const mtdAxis_t& ax0, mtdBest_t* best, mtdAxis_t& sep )
{
	{
		const mtdIvAlg_t ia = { &q };
		const mtdV3_t<mtdIv_t> dir = AxisDir( ia, ax0 );
		ProjectIv( q, 0, dir );
		ProjectIv( q, 1, dir );
	}
	const int minA = Extreme( q, 0, ax0, false );
	const int maxA = Extreme( q, 0, ax0, true );
	const int minB = Extreme( q, 1, ax0, false );
	const int maxB = Extreme( q, 1, ax0, true );
	if( minA < 0 || maxA < 0 || minB < 0 || maxB < 0 )
	{
		return MTD_FAIL;
	}
	mtdAxis_t a0 = ax0;
	a0.sense = 0U;
	a0.ia = static_cast<uint32>( minA );
	a0.ib = static_cast<uint32>( maxB );
	const int r = TestAxis( q, a0, best, sep );
	if( r != MTD_CONTINUE )
	{
		return r;
	}
	mtdAxis_t a1 = ax0;
	a1.sense = 1U;
	a1.neg = ax0.neg ^ 1U;
	a1.ia = static_cast<uint32>( maxA );
	a1.ib = static_cast<uint32>( minB );
	return TestAxis( q, a1, best, sep );
}

static int CanonAxis( mtdQuery_t& q, mtdAxis_t& ax )
{
	const int c = CanonSign( q, [&]( const auto& al ) { return AxisRaw( al, ax ); } );
	if( c == MTD_FAIL )
	{
		return MTD_FAIL;
	}
	if( c == 0 )
	{
		MFailGeometry( q );
		return MTD_FAIL;
	}
	ax.neg = ( c < 0 ) ? 1U : 0U;
	return MTD_CONTINUE;
}

static int FaceAxes( mtdQuery_t& q, const uint32 family, mtdBest_t* best, mtdAxis_t& sep )
{
	const uint32 nf = q.ws->numFaces[family];
	for( uint32 f = 0; f < nf; f++ )
	{
		mtdAxis_t ax = MakeAxis( family, f, 0U );
		if( CanonAxis( q, ax ) != MTD_CONTINUE )
		{
			return MTD_FAIL;
		}
		const int r = SenseAxes( q, ax, best, sep );
		if( r != MTD_CONTINUE )
		{
			return r;
		}
	}
	return MTD_CONTINUE;
}

// Signed Gauss-map pruned edge pairs in (edgeA, edgeB) order.
static int EdgePairs( mtdQuery_t& q, mtdBest_t* best, mtdAxis_t& sep )
{
	const mtdIvAlg_t ia = { &q };
	const uint32 nA = q.ws->numEdges[0];
	const uint32 nB = q.ws->numEdges[1];
	for( uint32 ea = 0; ea < nA; ea++ )
	{
		const sxMtdEdge_t& EA = q.ws->edges[0][ea];
		const mtdV3_t<mtdIv_t> eAiv = EdgeVec( ia, 0, ea );
		for( uint32 eb = 0; eb < nB; eb++ )
		{
			const sxMtdEdge_t& EB = q.ws->edges[1][eb];
			const mtdV3_t<mtdIv_t> kiv = V3Cross( eAiv, EdgeVec( ia, 1, eb ) );
			auto kFn = [&]( const auto& al ) { return V3Cross( EdgeVec( al, 0, ea ), EdgeVec( al, 1, eb ) ); };

			// exact parallel test: an uncertain cross is never discarded
			const int s0 = IvSign( kiv.x );
			const int s1 = IvSign( kiv.y );
			const int s2 = IvSign( kiv.z );
			const bool knownNonzero = ( s0 == 1 || s0 == -1 || s1 == 1 || s1 == -1 || s2 == 1 || s2 == -1 );
			if( !knownNonzero )
			{
				bool parallel = ( s0 == 0 && s1 == 0 && s2 == 0 );
				if( !parallel )
				{
					const int c = CanonSign( q, kFn );
					if( c == MTD_FAIL )
					{
						return MTD_FAIL;
					}
					parallel = ( c == 0 );
				}
				if( parallel )
				{
					q.diag.parallelEdgePairs++;
					continue;
				}
			}

			uint32 wv[4];
			int side[4];
			int sg[4];
			int nw = 0;
			for( int slot = 0; slot < 2; slot++ )
			{
				if( EA.wings[slot] != SX_MTD_NO_FACE )
				{
					wv[nw] = EA.wings[slot];
					side[nw] = 0;
					nw++;
				}
			}
			for( int slot = 0; slot < 2; slot++ )
			{
				if( EB.wings[slot] != SX_MTD_NO_FACE )
				{
					wv[nw] = EB.wings[slot];
					side[nw] = 1;
					nw++;
				}
			}
			bool anyPos = false;
			bool anyNeg = false;
			for( int t = 0; t < nw; t++ )
			{
				const uint32 base = ( side[t] == 0 ) ? EA.verts[0] : EB.verts[0];
				const int s = IvSign( V3Dot( ia.RVD( side[t], wv[t], base ), kiv ) );
				sg[t] = ( s == MTD_UNDECIDED ) ? MTD_UNDECIDED : ( ( side[t] == 0 ) ? s : -s );
				anyPos = anyPos || ( sg[t] == 1 );
				anyNeg = anyNeg || ( sg[t] == -1 );
			}
			if( anyPos && anyNeg )
			{
				q.diag.outsideEdgePairs++;
				continue;
			}
			for( int t = 0; t < nw; t++ )
			{
				if( sg[t] != MTD_UNDECIDED )
				{
					continue;
				}
				const int sd = side[t];
				const uint32 w = wv[t];
				const uint32 base = ( sd == 0 ) ? EA.verts[0] : EB.verts[0];
				const int s = MSign( q, [&]( const auto& al ) { return V3Dot( al.RVD( sd, w, base ), kFn( al ) ); } );
				if( s == MTD_FAIL )
				{
					return MTD_FAIL;
				}
				sg[t] = ( sd == 0 ) ? s : -s;
			}
			bool allPos = true;
			bool allNeg = true;
			bool nonNeg = true;
			bool nonPos = true;
			for( int t = 0; t < nw; t++ )
			{
				allPos = allPos && ( sg[t] > 0 );
				allNeg = allNeg && ( sg[t] < 0 );
				nonNeg = nonNeg && ( sg[t] >= 0 );
				nonPos = nonPos && ( sg[t] <= 0 );
			}
			if( allPos || allNeg )
			{
				q.diag.strictEdgePairs++;
				mtdAxis_t ax = MakeAxis( 2U, ea, eb );
				ax.neg = allNeg ? 1U : 0U;
				ax.ia = EA.verts[0];
				ax.ib = EB.verts[0];
				const int c = CanonSign( q, kFn );
				if( c == MTD_FAIL )
				{
					return MTD_FAIL;
				}
				ax.sense = ( ( ax.neg != 0U ) == ( c < 0 ) ) ? 0U : 1U;
				const int r = TestAxis( q, ax, best, sep );
				if( r != MTD_CONTINUE )
				{
					return r;
				}
			}
			else if( nonNeg || nonPos )
			{
				q.diag.boundaryEdgePairs++;
			}
			else
			{
				q.diag.outsideEdgePairs++;
			}
		}
	}
	return MTD_CONTINUE;
}

static void SetResult( sxMtd_t& res, const uint32 status, const float depth )
{
	res.status = status;
	res.depth = MCanonF( depth );
}

static bool PublishSeparated( mtdQuery_t& q, const mtdAxis_t& sep, sxMtd_t& res )
{
	if( !PublishNormal( q, [&]( const auto& al ) { return AxisDir( al, sep ); }, false, res.normal ) )
	{
		return false;
	}
	SetResult( res, SX_MTD_SEPARATED, 0.0f );
	return true;
}

// Coplanar parallel flats: shared perpendicular, then every in-plane boundary normal of both loops.
static int ParallelFlats( mtdQuery_t& q, sxMtd_t& res )
{
	mtdAxis_t sep = MakeAxis( 0U, 0U, 0U );
	mtdAxis_t ax0 = MakeAxis( 0U, 0U, 0U );
	if( CanonAxis( q, ax0 ) != MTD_CONTINUE )
	{
		return MTD_FAIL;
	}
	int r = SenseAxes( q, ax0, NULL, sep );
	for( uint32 sd = 0; sd < 2U && r == MTD_CONTINUE; sd++ )
	{
		const uint32 ne = q.ws->numEdges[sd];
		for( uint32 e = 0; e < ne && r == MTD_CONTINUE; e++ )
		{
			mtdAxis_t ax = MakeAxis( 3U, sd, e );
			if( CanonAxis( q, ax ) != MTD_CONTINUE )
			{
				return MTD_FAIL;
			}
			r = SenseAxes( q, ax, NULL, sep );
		}
	}
	if( r == MTD_FAIL )
	{
		return MTD_FAIL;
	}
	if( r == MTD_SEPARATE )
	{
		return PublishSeparated( q, sep, res ) ? MTD_SEPARATE : MTD_FAIL;
	}
	if( !PublishNormal( q, [&]( const auto& al ) { return AxisDir( al, ax0 ); }, false, res.normal ) )
	{
		return MTD_FAIL;
	}
	SetResult( res, SX_MTD_TOUCHING, 0.0f );
	return MTD_SEPARATE;
}

static bool PolyPoly( mtdQuery_t& q, sxMtd_t& res )
{
	const sxHull_t& hA = *q.hull[0];
	const sxHull_t& hB = *q.hull[1];
	if( hA.kind == SX_HULL_FLAT && hB.kind == SX_HULL_FLAT )
	{
		const int c = CanonSign( q, [&]( const auto& al ) { return V3Cross( FaceNormal( al, 0, 0U ), FaceNormal( al, 1, 0U ) ); } );
		if( c == MTD_FAIL )
		{
			return false;
		}
		if( c == 0 )
		{
			return ParallelFlats( q, res ) != MTD_FAIL;
		}
	}
	mtdBest_t best;
	best.valid = false;
	best.zero = false;
	best.ax = MakeAxis( 0U, 0U, 0U );
	mtdAxis_t sep = MakeAxis( 0U, 0U, 0U );
	int r = FaceAxes( q, 0U, &best, sep );
	if( r == MTD_CONTINUE )
	{
		r = FaceAxes( q, 1U, &best, sep );
	}
	if( r == MTD_CONTINUE )
	{
		r = EdgePairs( q, &best, sep );
	}
	if( r == MTD_FAIL || q.fail )
	{
		return false;
	}
	if( r == MTD_SEPARATE )
	{
		return PublishSeparated( q, sep, res );
	}
	if( !best.valid )
	{
		return false;
	}
	const mtdAxis_t bx = best.ax;
	auto dirFn = [&]( const auto& al ) { return AxisDir( al, bx ); };
	if( !PublishNormal( q, dirFn, false, res.normal ) )
	{
		return false;
	}
	if( best.zero )
	{
		SetResult( res, SX_MTD_TOUCHING, 0.0f );
		return true;
	}
	auto fa = [&]( const auto& al ) { return al.D( 0.0 ); };
	auto fx = [&]( const auto& al )
	{
		const auto d = AxisDir( al, bx );
		const auto p = AxisP( al, bx, d );
		return p * p;
	};
	auto fy = [&]( const auto& al )
	{
		const auto d = AxisDir( al, bx );
		return V3Dot( d, d );
	};
	float depth = 0.0f;
	if( !PublishDepth( q, 1, fa, fx, fy, depth ) )
	{
		return false;
	}
	SetResult( res, SX_MTD_OVERLAP, depth );
	return true;
}

/*
===============================================================================

	Analytic balls (M1-D2 §4.3)

===============================================================================
*/

static bool BallBall( mtdQuery_t& q, sxMtd_t& res )
{
	const float ra = q.hull[0]->radius;
	const float rb = q.hull[1]->radius;
	auto vFn = [&]( const auto& al ) { return V3Sub( PosedV( al, 0, 0U ), PosedV( al, 1, 0U ) ); };
	auto sFn = [&]( const auto& al )
	{
		const auto v = vFn( al );
		return V3Dot( v, v );
	};
	auto rFn = [&]( const auto& al ) { return al.F( ra ) + al.F( rb ); };
	auto oneFn = [&]( const auto& al ) { return al.D( 1.0 ); };
	auto zeroFn = [&]( const auto& al ) { return al.D( 0.0 ); };
	const int c = MSign( q, [&]( const auto& al )
	{
		const auto r = rFn( al );
		return sFn( al ) - ( r * r );
	} );
	if( c == MTD_FAIL )
	{
		return false;
	}
	if( c >= 0 )
	{
		if( !PublishNormal( q, vFn, false, res.normal ) )
		{
			return false;
		}
		SetResult( res, ( c > 0 ) ? SX_MTD_SEPARATED : SX_MTD_TOUCHING, 0.0f );
		return true;
	}
	const int s0 = MSign( q, sFn );
	if( s0 == MTD_FAIL )
	{
		return false;
	}
	float depth = 0.0f;
	if( s0 == 0 )
	{
		// coincident centers: canonical world +X, depth rA + rB
		if( !PublishDepth( q, -1, rFn, zeroFn, oneFn, depth ) )
		{
			return false;
		}
		const double px[3] = { 1.0, 0.0, 0.0 };
		if( !FinishNormal( q, px, true, res.normal ) )
		{
			return false;
		}
		SetResult( res, SX_MTD_OVERLAP, depth );
		return true;
	}
	if( !PublishDepth( q, -1, rFn, sFn, oneFn, depth ) || !PublishNormal( q, vFn, false, res.normal ) )
	{
		return false;
	}
	SetResult( res, SX_MTD_OVERLAP, depth );
	return true;
}

/*
================================================
mtdCand_t
Closest-point feature on the polytope core: type 0 = face projection,
1 = edge interior, 2 = vertex.
================================================
*/
struct mtdCand_t
{
	int		type;
	uint32	id;
};

// Squared distance numerator X and denominator Y for the closest-point candidate.
template<class AL>
static auto CandX( const AL& al, const int bp, const int pp, const mtdCand_t& cd )
{
	const auto c = PosedV( al, bp, 0U );
	if( cd.type == 0 )
	{
		const sxMtdFace_t& face = al.q->ws->faces[pp][cd.id];
		const auto h = V3Dot( V3Sub( c, PosedV( al, pp, face.verts[0] ) ), FaceNormal( al, pp, cd.id ) );
		return h * h;
	}
	if( cd.type == 1 )
	{
		const sxMtdEdge_t& edge = al.q->ws->edges[pp][cd.id];
		const auto x = V3Cross( V3Sub( c, PosedV( al, pp, edge.verts[0] ) ), EdgeVec( al, pp, cd.id ) );
		return V3Dot( x, x );
	}
	const auto w = V3Sub( c, PosedV( al, pp, cd.id ) );
	return V3Dot( w, w );
}

template<class AL>
static auto CandY( const AL& al, const int pp, const mtdCand_t& cd )
{
	if( cd.type == 0 )
	{
		const auto k = FaceNormal( al, pp, cd.id );
		return V3Dot( k, k );
	}
	if( cd.type == 1 )
	{
		const auto e = EdgeVec( al, pp, cd.id );
		return V3Dot( e, e );
	}
	return al.D( 1.0 );
}

// Positive multiple of ( c - q ).
template<class AL>
static auto CandDir( const AL& al, const int bp, const int pp, const mtdCand_t& cd )
{
	const auto c = PosedV( al, bp, 0U );
	if( cd.type == 0 )
	{
		const sxMtdFace_t& face = al.q->ws->faces[pp][cd.id];
		const auto k = FaceNormal( al, pp, cd.id );
		const auto h = V3Dot( V3Sub( c, PosedV( al, pp, face.verts[0] ) ), k );
		return V3Scale( k, h );
	}
	if( cd.type == 1 )
	{
		const sxMtdEdge_t& edge = al.q->ws->edges[pp][cd.id];
		const auto w = V3Sub( c, PosedV( al, pp, edge.verts[0] ) );
		const auto e = EdgeVec( al, pp, cd.id );
		return V3Sub( V3Scale( w, V3Dot( e, e ) ), V3Scale( e, V3Dot( w, e ) ) );
	}
	return V3Sub( c, PosedV( al, pp, cd.id ) );
}

// Projection of the center onto face f lies in the face: same side as each edge's wing, or on the line.
static int CenterInFace( mtdQuery_t& q, const int bp, const int pp, const uint32 f )
{
	const uint32 ne = q.ws->numEdges[pp];
	for( uint32 e = 0; e < ne; e++ )
	{
		const sxMtdEdge_t& edge = q.ws->edges[pp][e];
		int slot = -1;
		if( edge.faces[0] == f )
		{
			slot = 0;
		}
		else if( edge.faces[1] == f )
		{
			slot = 1;
		}
		if( slot < 0 )
		{
			continue;
		}
		const uint32 a = edge.verts[0];
		const uint32 b = edge.verts[1];
		const uint32 w = edge.wings[slot];
		const int sc = MSign( q, [&]( const auto& al )
		{
			const auto pa = PosedV( al, pp, a );
			return V3Dot( V3Cross( al.RVD( pp, b, a ), V3Sub( PosedV( al, bp, 0U ), pa ) ), FaceNormal( al, pp, f ) );
		} );
		if( sc == MTD_FAIL )
		{
			return MTD_FAIL;
		}
		if( sc == 0 )
		{
			continue;
		}
		const int sw = MSign( q, [&]( const auto& al )
		{
			return V3Dot( V3Cross( al.RVD( pp, b, a ), al.RVD( pp, w, a ) ), FaceNormal( al, pp, f ) );
		} );
		if( sw == MTD_FAIL )
		{
			return MTD_FAIL;
		}
		if( sw != sc )
		{
			return 0;
		}
	}
	return 1;
}

static bool BallPoly( mtdQuery_t& q, const int bp, sxMtd_t& res )
{
	const int pp = 1 - bp;
	const bool ballIsB = ( bp == 1 );
	const sxHull_t& hp = *q.hull[pp];
	const float radius = q.hull[bp]->radius;
	auto rFn = [&]( const auto& al ) { return al.F( radius ); };
	const uint32 nF = q.ws->numFaces[pp];
	const uint32 nE = q.ws->numEdges[pp];
	const uint32 nV = hp.numVerts;

	if( hp.kind == SX_HULL_SOLID )
	{
		// interior center: least inward slack h = ( p - c ) . k / |k| over all physical faces
		bool inside = true;
		int bestF = -1;
		bool bestZero = false;
		for( uint32 f = 0; f < nF && inside; f++ )
		{
			const int s = MSign( q, [&]( const auto& al )
			{
				const sxMtdFace_t& face = al.q->ws->faces[pp][f];
				return V3Dot( V3Sub( PosedV( al, pp, face.verts[0] ), PosedV( al, bp, 0U ) ), FaceNormal( al, pp, f ) );
			} );
			if( s == MTD_FAIL )
			{
				return false;
			}
			if( s < 0 )
			{
				inside = false;
				break;
			}
			if( bestF < 0 )
			{
				bestF = static_cast<int>( f );
				bestZero = ( s == 0 );
				continue;
			}
			if( bestZero )
			{
				continue;
			}
			if( s == 0 )
			{
				bestF = static_cast<int>( f );
				bestZero = true;
				continue;
			}
			const uint32 g = static_cast<uint32>( bestF );
			const int c = MSign( q, [&]( const auto& al )
			{
				const sxMtdFace_t& ff = al.q->ws->faces[pp][f];
				const sxMtdFace_t& fg = al.q->ws->faces[pp][g];
				const auto c0 = PosedV( al, bp, 0U );
				const auto kf = FaceNormal( al, pp, f );
				const auto kg = FaceNormal( al, pp, g );
				const auto hf = V3Dot( V3Sub( PosedV( al, pp, ff.verts[0] ), c0 ), kf );
				const auto hg = V3Dot( V3Sub( PosedV( al, pp, fg.verts[0] ), c0 ), kg );
				return ( ( hf * hf ) * V3Dot( kg, kg ) ) - ( ( hg * hg ) * V3Dot( kf, kf ) );
			} );
			if( c == MTD_FAIL )
			{
				return false;
			}
			if( c < 0 )
			{
				bestF = static_cast<int>( f );
			}
		}
		if( inside )
		{
			if( bestF < 0 )
			{
				return false;
			}
			const uint32 g = static_cast<uint32>( bestF );
			auto fx = [&]( const auto& al )
			{
				const sxMtdFace_t& fg = al.q->ws->faces[pp][g];
				const auto h = V3Dot( V3Sub( PosedV( al, pp, fg.verts[0] ), PosedV( al, bp, 0U ) ), FaceNormal( al, pp, g ) );
				return h * h;
			};
			auto fy = [&]( const auto& al )
			{
				const auto k = FaceNormal( al, pp, g );
				return V3Dot( k, k );
			};
			float depth = 0.0f;
			if( !PublishDepth( q, 1, rFn, fx, fy, depth ) )
			{
				return false;
			}
			if( !PublishNormal( q, [&]( const auto& al ) { return FaceNormal( al, pp, g ); }, ballIsB, res.normal ) )
			{
				return false;
			}
			SetResult( res, SX_MTD_OVERLAP, depth );
			return true;
		}
	}

	// exterior center, or a flat: closest point on the finite core, ties face < edge < vertex < ID
	mtdCand_t best;
	best.type = -1;
	best.id = 0U;
	auto consider = [&]( const mtdCand_t& cd ) -> int
	{
		if( best.type < 0 )
		{
			best = cd;
			return MTD_CONTINUE;
		}
		const mtdCand_t bc = best;
		const int c = MSign( q, [&]( const auto& al )
		{
			return ( CandX( al, bp, pp, cd ) * CandY( al, pp, bc ) ) - ( CandX( al, bp, pp, bc ) * CandY( al, pp, cd ) );
		} );
		if( c == MTD_FAIL )
		{
			return MTD_FAIL;
		}
		if( c < 0 )
		{
			best = cd;
		}
		return MTD_CONTINUE;
	};
	for( uint32 f = 0; f < nF; f++ )
	{
		const int in = CenterInFace( q, bp, pp, f );
		if( in == MTD_FAIL )
		{
			return false;
		}
		if( in == 1 )
		{
			mtdCand_t cd;
			cd.type = 0;
			cd.id = f;
			if( consider( cd ) == MTD_FAIL )
			{
				return false;
			}
		}
	}
	for( uint32 e = 0; e < nE; e++ )
	{
		const uint32 a = q.ws->edges[pp][e].verts[0];
		const int t0 = MSign( q, [&]( const auto& al )
		{
			return V3Dot( V3Sub( PosedV( al, bp, 0U ), PosedV( al, pp, a ) ), EdgeVec( al, pp, e ) );
		} );
		if( t0 == MTD_FAIL )
		{
			return false;
		}
		if( t0 <= 0 )
		{
			continue;
		}
		const int t1 = MSign( q, [&]( const auto& al )
		{
			const auto ev = EdgeVec( al, pp, e );
			return V3Dot( ev, ev ) - V3Dot( V3Sub( PosedV( al, bp, 0U ), PosedV( al, pp, a ) ), ev );
		} );
		if( t1 == MTD_FAIL )
		{
			return false;
		}
		if( t1 <= 0 )
		{
			continue;
		}
		mtdCand_t cd;
		cd.type = 1;
		cd.id = e;
		if( consider( cd ) == MTD_FAIL )
		{
			return false;
		}
	}
	for( uint32 v = 0; v < nV; v++ )
	{
		mtdCand_t cd;
		cd.type = 2;
		cd.id = v;
		if( consider( cd ) == MTD_FAIL )
		{
			return false;
		}
	}
	if( best.type < 0 )
	{
		return false;
	}
	const mtdCand_t bc = best;
	auto fx = [&]( const auto& al ) { return CandX( al, bp, pp, bc ); };
	auto fy = [&]( const auto& al ) { return CandY( al, pp, bc ); };
	const int sx = MSign( q, fx );
	if( sx == MTD_FAIL )
	{
		return false;
	}
	float depth = 0.0f;
	if( sx == 0 )
	{
		if( hp.kind != SX_HULL_FLAT )
		{
			MFailGeometry( q );
			return false;
		}
		// center on the flat: canonical plane perpendicular, depth r
		mtdAxis_t ax = MakeAxis( static_cast<uint32>( pp ), 0U, 0U );
		if( CanonAxis( q, ax ) != MTD_CONTINUE )
		{
			return false;
		}
		auto zeroFn = [&]( const auto& al ) { return al.D( 0.0 ); };
		auto oneFn = [&]( const auto& al ) { return al.D( 1.0 ); };
		if( !PublishDepth( q, -1, rFn, zeroFn, oneFn, depth ) )
		{
			return false;
		}
		if( !PublishNormal( q, [&]( const auto& al ) { return AxisDir( al, ax ); }, ballIsB, res.normal ) )
		{
			return false;
		}
		SetResult( res, SX_MTD_OVERLAP, depth );
		return true;
	}
	const int c = MSign( q, [&]( const auto& al )
	{
		const auto r = rFn( al );
		return fx( al ) - ( ( r * r ) * fy( al ) );
	} );
	if( c == MTD_FAIL )
	{
		return false;
	}
	if( !PublishNormal( q, [&]( const auto& al ) { return CandDir( al, bp, pp, bc ); }, ballIsB, res.normal ) )
	{
		return false;
	}
	if( c >= 0 )
	{
		SetResult( res, ( c > 0 ) ? SX_MTD_SEPARATED : SX_MTD_TOUCHING, 0.0f );
		return true;
	}
	if( !PublishDepth( q, -1, rFn, fx, fy, depth ) )
	{
		return false;
	}
	SetResult( res, SX_MTD_OVERLAP, depth );
	return true;
}

/*
===============================================================================

	Query driver

===============================================================================
*/

static void SetIndeterminate( sxMtd_t& res )
{
	res.normal.x = 0.0f;
	res.normal.y = 0.0f;
	res.normal.z = 0.0f;
	res.depth = 0.0f;
	res.status = SX_MTD_INDETERMINATE;
}

static bool MPoseOk( const sxPose_t& p )
{
	if( !MFiniteF( p.position.x ) || !MFiniteF( p.position.y ) || !MFiniteF( p.position.z ) ||
			!MFiniteF( p.orientation.x ) || !MFiniteF( p.orientation.y ) || !MFiniteF( p.orientation.z ) || !MFiniteF( p.orientation.w ) )
	{
		return false;
	}
	const double x = p.orientation.x;
	const double y = p.orientation.y;
	const double z = p.orientation.z;
	const double w = p.orientation.w;
	const double len2 = ( ( ( x * x ) + ( y * y ) ) + ( z * z ) ) + ( w * w );
	if( !( len2 > 0.0 ) )
	{
		return false;
	}
	const double len = SX_SqrtD( len2 );
	return MAbs( len - 1.0 ) <= MTD_QUAT_UNIT_TOL;
}

static bool MtdCore( mtdQuery_t& q, sxMtd_t& res )
{
	// outward enclosures of basis * v for every live vertex (translation kept separately)
	const mtdIvAlg_t ia = { &q };
	for( int p = 0; p < 2; p++ )
	{
		const uint32 n = q.hull[p]->numVerts;
		for( uint32 i = 0; i < n; i++ )
		{
			const mtdV3_t<mtdIv_t> r = MRot( ia, p, ia.LV( p, i ) );
			double* c = q.ws->vertIv[p][i];
			c[0] = r.x.lo;
			c[1] = r.x.hi;
			c[2] = r.y.lo;
			c[3] = r.y.hi;
			c[4] = r.z.lo;
			c[5] = r.z.hi;
		}
		q.ws->numFaces[p] = 0U;
		q.ws->numEdges[p] = 0U;
	}
	const bool ballA = ( q.hull[0]->kind == SX_HULL_BALL );
	const bool ballB = ( q.hull[1]->kind == SX_HULL_BALL );
	if( ballA && ballB )
	{
		return BallBall( q, res );
	}
	if( !ballA && !BuildTopology( q, 0 ) )
	{
		return false;
	}
	if( !ballB && !BuildTopology( q, 1 ) )
	{
		return false;
	}
	if( ballA || ballB )
	{
		return BallPoly( q, ballA ? 0 : 1, res );
	}
	return PolyPoly( q, res );
}

static sxStatus_t MtdRun( const sxHull_t& hullA, const sxPose_t& pieceToComA, const sxPose_t& comWorldA,
						  const sxHull_t& hullB, const sxPose_t& pieceToComB, const sxPose_t& comWorldB,
						  sxMtd_t& outMtd, sxMtdWorkspace_t& ws, sxMtdDiagnostics_t* outDiag )
{
	mtdQuery_t q;
	q.ws = &ws;
	q.hull[0] = &hullA;
	q.hull[1] = &hullB;
	q.freeMask = ~0ULL;
	q.exactOps = 0U;
	q.forceOps = ws.forceExactExhaustOps;
	q.fail = false;
	memset( &q.diag, 0, sizeof( q.diag ) );

	// same relative placement as SX_GJK_Distance: widen, subtract world COMs, then apply R_A^T
	sxHullXform_t pa;
	sxHullXform_t pb;
	sxHullXform_t wa;
	sxHullXform_t wb;
	SX_PoseToXform( pieceToComA, pa );
	SX_PoseToXform( pieceToComB, pb );
	SX_PoseToXform( comWorldA, wa );
	SX_PoseToXform( comWorldB, wb );
	const sxVec3d_t dWorld = MV( wb.origin.x - wa.origin.x, wb.origin.y - wa.origin.y, wb.origin.z - wa.origin.z );
	const sxVec3d_t tRel = MRotTD( wa.basis, dWorld );
	sxVec3d_t rRel[3];
	for( int k = 0; k < 3; k++ )
	{
		rRel[k] = MRotTD( wa.basis, wb.basis[k] );
	}
	for( int k = 0; k < 3; k++ )
	{
		ws.basis[0][k] = pa.basis[k];
		ws.basis[1][k] = MRotD( rRel, pb.basis[k] );
		q.worldBasis[k] = wa.basis[k];
	}
	const sxVec3d_t off = MRotD( rRel, pb.origin );
	ws.origin[0] = pa.origin;
	ws.origin[1] = MV( tRel.x + off.x, tRel.y + off.y, tRel.z + off.z );

	sxMtd_t res;
	SetIndeterminate( res );
	if( !MtdCore( q, res ) || q.fail )
	{
		SetIndeterminate( res );
	}
	res.normal.x = MCanonF( res.normal.x );
	res.normal.y = MCanonF( res.normal.y );
	res.normal.z = MCanonF( res.normal.z );
	res.depth = MCanonF( res.depth );
	outMtd = res;

	if( outDiag != NULL )
	{
		*outDiag = q.diag;
	}
	return SX_OK;
}

// Caller passed no workspace: a query-local one, kept out of the main entry frame.
static sxStatus_t MtdRunLocal( const sxHull_t& hullA, const sxPose_t& pieceToComA, const sxPose_t& comWorldA,
							   const sxHull_t& hullB, const sxPose_t& pieceToComB, const sxPose_t& comWorldB,
							   sxMtd_t& outMtd, sxMtdDiagnostics_t* outDiag )
{
	sxMtdWorkspace_t local;
	SX_MTD_WorkspaceInit( local );
	return MtdRun( hullA, pieceToComA, comWorldA, hullB, pieceToComB, comWorldB, outMtd, local, outDiag );
}

static bool MHullStructOk( const sxHull_t& h )
{
	if( h.numVerts < 1U || h.numVerts > SX_MAX_HULL_VERTS || h.kind > SX_HULL_BALL )
	{
		return false;
	}
	if( h.numFaces > SX_MAX_HULL_FACES || h.numEdges > SX_MAX_HULL_EDGES || h.numLoop > SX_MAX_HULL_LOOPS )
	{
		return false;
	}
	if( !MFiniteF( h.radius ) || h.radius < 0.0f )
	{
		return false;
	}
	for( uint32 i = 0; i < h.numVerts; i++ )
	{
		if( !MFiniteF( h.x[i] ) || !MFiniteF( h.y[i] ) || !MFiniteF( h.z[i] ) )
		{
			return false;
		}
	}
	if( h.kind == SX_HULL_BALL )
	{
		return ( h.numVerts == 1U ) && ( h.numFaces == 0U ) && ( h.numEdges == 0U ) && ( h.radius > 0.0f );
	}
	if( h.numFaces < 1U )
	{
		return false;
	}
	if( h.kind == SX_HULL_FLAT )
	{
		if( h.numFaces != 1U )
		{
			return false;
		}
	}
	else if( h.numVerts < 4U || h.numFaces < 4U )
	{
		return false;
	}
	for( uint32 f = 0; f < h.numFaces; f++ )
	{
		const uint32 cnt = h.faceCount[f];
		const uint32 first = h.faceFirst[f];
		if( cnt < 3U || first + cnt > h.numLoop )
		{
			return false;
		}
		for( int k = 0; k < 4; k++ )
		{
			if( !MFiniteF( h.plane[f][k] ) )
			{
				return false;
			}
		}
		if( h.plane[f][0] == 0.0f && h.plane[f][1] == 0.0f && h.plane[f][2] == 0.0f )
		{
			return false;
		}
		for( uint32 k = 0; k < cnt; k++ )
		{
			if( h.faceVerts[first + k] >= h.numVerts )
			{
				return false;
			}
		}
	}
	for( uint32 e = 0; e < h.numEdges; e++ )
	{
		if( h.edgeVerts[e][0] >= h.edgeVerts[e][1] || h.edgeVerts[e][1] >= h.numVerts )
		{
			return false;
		}
		if( h.edgeFaces[e][0] >= h.numFaces )
		{
			return false;
		}
		if( h.edgeFaces[e][1] != SX_MTD_NO_FACE && h.edgeFaces[e][1] >= h.numFaces )
		{
			return false;
		}
	}
	return true;
}

void SX_MTD_WorkspaceInit( sxMtdWorkspace_t& ws )
{
	memset( &ws, 0, sizeof( ws ) );
}

sxStatus_t SX_MTD_Query( const sxHull_t& hullA, const sxPose_t& pieceToComA, const sxPose_t& comWorldA,
						 const sxHull_t& hullB, const sxPose_t& pieceToComB, const sxPose_t& comWorldB,
						 sxMtd_t& outMtd, sxMtdWorkspace_t* workspace, sxMtdDiagnostics_t* outDiag )
{
	sxFpScope_t fp;
	if( !MHullStructOk( hullA ) || !MHullStructOk( hullB ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( !MPoseOk( pieceToComA ) || !MPoseOk( comWorldA ) || !MPoseOk( pieceToComB ) || !MPoseOk( comWorldB ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( workspace == NULL )
	{
		return MtdRunLocal( hullA, pieceToComA, comWorldA, hullB, pieceToComB, comWorldB, outMtd, outDiag );
	}
	return MtdRun( hullA, pieceToComA, comWorldA, hullB, pieceToComB, comWorldB, outMtd, *workspace, outDiag );
}
