/*
===========================================================================

SinkX Deterministic Physics Engine
Scalar support and warm-started GJK distance between two convex pieces (M1-B §4.3).

The Voronoi reducers and the walk keep example 05's branch order, comparisons and
constants. The adaptation is the posed-array type, the B-to-A normal, retained
barycentrics, radius-offset witnesses and the certified status epilogue.

===========================================================================
*/

#include "SinkX_gjk.h"

#include <string.h>

static const double SX_GJK_REL_EPSILON = 1e-10;
static const double SX_GJK_NEAR_ZERO = 1e-12;
static const double SX_GJK_EPS = 0x1.0p-52;

// Private renamed donor vector type: binary64, explicit zero construction.
class sxGjkVec_t
{
public:
	double			x;
	double			y;
	double			z;

					sxGjkVec_t() : x( 0.0 ), y( 0.0 ), z( 0.0 ) {}
					sxGjkVec_t( const double x_, const double y_, const double z_ ) : x( x_ ), y( y_ ), z( z_ ) {}
	explicit		sxGjkVec_t( const sxVec3d_t& v ) : x( v.x ), y( v.y ), z( v.z ) {}

	double			operator*( const sxGjkVec_t& a ) const { return ( ( x * a.x ) + ( y * a.y ) ) + ( z * a.z ); }
	sxGjkVec_t		operator*( const double a ) const { return sxGjkVec_t( x * a, y * a, z * a ); }
	sxGjkVec_t		operator+( const sxGjkVec_t& a ) const { return sxGjkVec_t( x + a.x, y + a.y, z + a.z ); }
	sxGjkVec_t		operator-( const sxGjkVec_t& a ) const { return sxGjkVec_t( x - a.x, y - a.y, z - a.z ); }
	sxGjkVec_t		Cross( const sxGjkVec_t& a ) const { return sxGjkVec_t( y * a.z - z * a.y, z * a.x - x * a.z, x * a.y - y * a.x ); }
	double			LengthSqr() const { return ( ( x * x ) + ( y * y ) ) + ( z * z ); }
	sxVec3d_t		ToD() const { sxVec3d_t v; v.x = x; v.y = y; v.z = z; return v; }
};

struct sxGjkCorner_t
{
	sxGjkVec_t	w;
	int32		a;
	int32		b;
};

enum sxGjkExit_t
{
	SX_GJK_EXIT_CONTAIN,
	SX_GJK_EXIT_ROLLBACK,
	SX_GJK_EXIT_NEAR_ZERO,
	SX_GJK_EXIT_LIMIT,
	SX_GJK_EXIT_KNOWN,
	SX_GJK_EXIT_REL,
	SX_GJK_EXIT_AFFINE
};

static inline double GAbs( const double v )
{
	return ( v < 0.0 ) ? -v : v;
}

static inline double GMax( const double a, const double b )
{
	return ( a > b ) ? a : b;
}

static inline bool GFinite( const double v )
{
	uint64 bits;
	memcpy( &bits, &v, sizeof( bits ) );
	return ( bits & 0x7FF0000000000000ULL ) != 0x7FF0000000000000ULL;
}

static inline sxVec3d_t GV( const double x, const double y, const double z )
{
	sxVec3d_t v;
	v.x = x;
	v.y = y;
	v.z = z;
	return v;
}

static inline sxVec3d_t GRotate( const sxVec3d_t r[3], const sxVec3d_t& v )
{
	return GV( ( ( r[0].x * v.x ) + ( r[1].x * v.y ) ) + ( r[2].x * v.z ),
			   ( ( r[0].y * v.x ) + ( r[1].y * v.y ) ) + ( r[2].y * v.z ),
			   ( ( r[0].z * v.x ) + ( r[1].z * v.y ) ) + ( r[2].z * v.z ) );
}

static inline sxVec3d_t GRotateT( const sxVec3d_t r[3], const sxVec3d_t& v )
{
	return GV( ( ( r[0].x * v.x ) + ( r[0].y * v.y ) ) + ( r[0].z * v.z ),
			   ( ( r[1].x * v.x ) + ( r[1].y * v.y ) ) + ( r[1].z * v.z ),
			   ( ( r[2].x * v.x ) + ( r[2].y * v.y ) ) + ( r[2].z * v.z ) );
}

void SX_PoseToXform( const sxPose_t& pose, sxHullXform_t& out )
{
	const double x = pose.orientation.x;
	const double y = pose.orientation.y;
	const double z = pose.orientation.z;
	const double w = pose.orientation.w;
	const double x2 = x + x;
	const double y2 = y + y;
	const double z2 = z + z;
	const double xx = x * x2;
	const double xy = x * y2;
	const double xz = x * z2;
	const double yy = y * y2;
	const double yz = y * z2;
	const double zz = z * z2;
	const double wx = w * x2;
	const double wy = w * y2;
	const double wz = w * z2;
	out.basis[0] = GV( 1.0 - ( yy + zz ), xy - wz, xz + wy );
	out.basis[1] = GV( xy + wz, 1.0 - ( xx + zz ), yz - wx );
	out.basis[2] = GV( xz - wy, yz + wx, 1.0 - ( xx + yy ) );
	out.origin = GV( pose.position.x, pose.position.y, pose.position.z );
}

void SX_HullTransform( const sxHull_t& hull, const sxHullXform_t& xf, sxVec3d_t* outVerts )
{
	const uint32 n = ( hull.numVerts <= SX_MAX_HULL_VERTS ) ? hull.numVerts : SX_MAX_HULL_VERTS;
	for( uint32 i = 0; i < n; i++ )
	{
		const sxVec3d_t local = GV( hull.x[i], hull.y[i], hull.z[i] );
		const sxVec3d_t r = GRotate( xf.basis, local );
		outVerts[i] = GV( r.x + xf.origin.x, r.y + xf.origin.y, r.z + xf.origin.z );
	}
}

uint32 SX_HullSupport( const sxVec3d_t* verts, uint32 numVerts, const sxVec3d_t& dir, double& outScore )
{
	if( ( verts == NULL ) || ( numVerts == 0U ) )
	{
		outScore = 0.0;
		return 0U;
	}
	uint32 best = 0;
	double bestScore = ( ( verts[0].x * dir.x ) + ( verts[0].y * dir.y ) ) + ( verts[0].z * dir.z );
	for( uint32 i = 1; i < numVerts; i++ )
	{
		const double s = ( ( verts[i].x * dir.x ) + ( verts[i].y * dir.y ) ) + ( verts[i].z * dir.z );
		if( s > bestScore )
		{
			bestScore = s;
			best = i;
		}
	}
	outScore = bestScore;
	return best;
}

static uint32 GSupportMin( const sxVec3d_t* verts, const uint32 numVerts, const sxGjkVec_t& dir, double& outScore )
{
	if( ( verts == NULL ) || ( numVerts == 0U ) )
	{
		outScore = 0.0;
		return 0U;
	}
	uint32 best = 0;
	double bestScore = sxGjkVec_t( verts[0] ) * dir;
	for( uint32 i = 1; i < numVerts; i++ )
	{
		const double s = sxGjkVec_t( verts[i] ) * dir;
		if( s < bestScore )
		{
			bestScore = s;
			best = i;
		}
	}
	outScore = bestScore;
	return best;
}

// Closest point to the origin on triangle abc by its Voronoi regions (donor lines 307-377).
static int GClosestOnTriangle( const sxGjkVec_t& a, const sxGjkVec_t& b, const sxGjkVec_t& c, int* keep, double* weight )
{
	const sxGjkVec_t ab = b - a;
	const sxGjkVec_t ac = c - a;
	const double d1 = -( ab * a ), d2 = -( ac * a );
	const double d3 = -( ab * b ), d4 = -( ac * b );
	const double d5 = -( ab * c ), d6 = -( ac * c );
	const double va = d3 * d6 - d5 * d4;
	const double vb = d5 * d2 - d1 * d6;
	const double vc = d1 * d4 - d3 * d2;
	double num = 0.0;
	double den = 1.0;
	if( d1 <= 0.0 && d2 <= 0.0 )
	{
		keep[0] = 0;
		weight[0] = 1.0;
		return 1;
	}
	if( d3 >= 0.0 && d4 <= d3 )
	{
		keep[0] = 1;
		weight[0] = 1.0;
		return 1;
	}
	if( d6 >= 0.0 && d5 <= d6 )
	{
		keep[0] = 2;
		weight[0] = 1.0;
		return 1;
	}
	if( vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 )
	{
		keep[0] = 0;
		keep[1] = 1;
		num = d1;
		den = d1 - d3;
	}
	else if( vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 )
	{
		keep[0] = 0;
		keep[1] = 2;
		num = d2;
		den = d2 - d6;
	}
	else if( va <= 0.0 && d4 >= d3 && d5 >= d6 )
	{
		keep[0] = 1;
		keep[1] = 2;
		num = d4 - d3;
		den = ( d4 - d3 ) + ( d5 - d6 );
	}
	else if( va + vb + vc > 0.0 )
	{
		keep[0] = 0;
		keep[1] = 1;
		keep[2] = 2;
		weight[1] = vb / ( va + vb + vc );
		weight[2] = vc / ( va + vb + vc );
		weight[0] = 1.0 - weight[1] - weight[2];
		return 3;
	}
	else
	{
		keep[0] = 0;
		weight[0] = 1.0;
		return 1;
	}
	weight[1] = den > 0.0 ? num / den : 0.0;
	weight[0] = 1.0 - weight[1];
	return 2;
}

static const int sxGjkTetFaces[4][4] = { { 0, 1, 2, 3 }, { 0, 3, 1, 2 }, { 0, 2, 3, 1 }, { 1, 3, 2, 0 } };

// Shrinks s[] to the sub-simplex carrying its closest point (donor lines 381-451). Returns false on
// tetrahedron containment; certified reports whether every strict same-side test exceeds its error bound.
static bool GSimplexReduce( sxGjkCorner_t* s, int& n, double* lambda, bool& certified )
{
	int keep[3] = { 0, 1, 2 };
	double weight[3] = { 1.0, 0.0, 0.0 };
	int num = 1;
	certified = false;
	if( n == 2 )
	{
		const sxGjkVec_t ab = s[1].w - s[0].w;
		const double t = ab.LengthSqr() > 0.0 ? -( s[0].w * ab ) / ab.LengthSqr() : 0.0;
		keep[0] = t >= 1.0 ? 1 : 0;
		if( t > 0.0 && t < 1.0 )
		{
			num = 2;
			weight[0] = 1.0 - t;
			weight[1] = t;
		}
	}
	else if( n == 3 )
	{
		num = GClosestOnTriangle( s[0].w, s[1].w, s[2].w, keep, weight );
	}
	else if( n == 4 )
	{
		double bestDistSqr = -1.0;
		bool allCertain = true;
		for( int f = 0; f < 4; f++ )
		{
			const int* fv = sxGjkTetFaces[f];
			const sxGjkVec_t e0 = s[fv[1]].w - s[fv[0]].w;
			const sxGjkVec_t e1 = s[fv[2]].w - s[fv[0]].w;
			const sxGjkVec_t nrm = e0.Cross( e1 );
			const sxGjkVec_t opp = s[fv[3]].w - s[fv[0]].w;
			const double sideO = -( nrm * s[fv[0]].w );
			const double sideC = nrm * opp;
			const double nLen = SX_SqrtD( nrm.LengthSqr() );
			const double errO = 64.0 * SX_GJK_EPS * ( SX_SqrtD( e0.LengthSqr() ) * SX_SqrtD( e1.LengthSqr() ) + nLen ) * SX_SqrtD( s[fv[0]].w.LengthSqr() );
			const double errC = 64.0 * SX_GJK_EPS * ( SX_SqrtD( e0.LengthSqr() ) * SX_SqrtD( e1.LengthSqr() ) + nLen ) * SX_SqrtD( opp.LengthSqr() );
			if( sideO * sideC > 0.0 )
			{
				allCertain = allCertain && GAbs( sideO ) > errO && GAbs( sideC ) > errC;
				continue;
			}
			int fk[3];
			double fw[3];
			const int fn = GClosestOnTriangle( s[fv[0]].w, s[fv[1]].w, s[fv[2]].w, fk, fw );
			sxGjkVec_t p;
			for( int i = 0; i < fn; i++ )
			{
				p = p + s[fv[fk[i]]].w * fw[i];
			}
			if( bestDistSqr < 0.0 || p.LengthSqr() < bestDistSqr )
			{
				bestDistSqr = p.LengthSqr();
				num = fn;
				for( int i = 0; i < fn; i++ )
				{
					keep[i] = fv[fk[i]];
					weight[i] = fw[i];
				}
			}
		}
		if( bestDistSqr < 0.0 )
		{
			certified = allCertain;
			return false;
		}
	}
	sxGjkCorner_t kept[3];
	for( int i = 0; i < num; i++ )
	{
		kept[i] = s[keep[i]];
	}
	for( int i = 0; i < num; i++ )
	{
		s[i] = kept[i];
		lambda[i] = weight[i];
	}
	n = num;
	return true;
}

static void GClearResult( sxGjkResult_t& out, const uint32 iterations, const uint32 status )
{
	memset( ( void* )&out, 0, sizeof( out ) );
	out.distance = 0.0;
	out.iterations = iterations;
	out.status = status;
}

static bool GHullUsable( const sxHull_t& h )
{
	if( h.numVerts < 1U || h.numVerts > SX_MAX_HULL_VERTS || h.kind > SX_HULL_BALL )
	{
		return false;
	}
	const double r = h.radius;
	return GFinite( r ) && r >= 0.0;
}

static sxStatus_t GJK_DistanceInACore( const sxHull_t& hullA, const sxHullXform_t& xfA, const sxHull_t& hullB, const sxHullXform_t& xfB,
									   const sxSimplexCache_t& cache, sxGjkResult_t& out )
{
	if( !GHullUsable( hullA ) || !GHullUsable( hullB ) || cache.count > 4U )
	{
		return SX_INVALID_ARGUMENT;
	}
	const int numA = hullA.numVerts;
	const int numB = hullB.numVerts;
	for( uint32 k = 0; k < 4U; k++ )
	{
		if( k < cache.count )
		{
			if( cache.a[k] >= numA || cache.b[k] >= numB )
			{
				return SX_INVALID_ARGUMENT;
			}
			for( uint32 j = 0; j < k; j++ )
			{
				if( cache.a[j] == cache.a[k] && cache.b[j] == cache.b[k] )
				{
					return SX_INVALID_ARGUMENT;
				}
			}
		}
		else if( cache.a[k] != 0U || cache.b[k] != 0U )
		{
			return SX_INVALID_ARGUMENT;
		}
	}
	if( cache.reserved[0] != 0U || cache.reserved[1] != 0U || cache.reserved[2] != 0U )
	{
		return SX_INVALID_ARGUMENT;
	}

	sxVec3d_t va[SX_MAX_HULL_VERTS];
	sxVec3d_t vb[SX_MAX_HULL_VERTS];
	double maxComp = 0.0;
	for( int i = 0; i < numA; i++ )
	{
		const sxVec3d_t local = GV( hullA.x[i], hullA.y[i], hullA.z[i] );
		const sxVec3d_t r = GRotate( xfA.basis, local );
		va[i] = GV( r.x + xfA.origin.x, r.y + xfA.origin.y, r.z + xfA.origin.z );
		maxComp = GMax( maxComp, GMax( GAbs( va[i].x ), GMax( GAbs( va[i].y ), GAbs( va[i].z ) ) ) );
	}
	for( int i = 0; i < numB; i++ )
	{
		const sxVec3d_t local = GV( hullB.x[i], hullB.y[i], hullB.z[i] );
		const sxVec3d_t r = GRotate( xfB.basis, local );
		vb[i] = GV( r.x + xfB.origin.x, r.y + xfB.origin.y, r.z + xfB.origin.z );
		maxComp = GMax( maxComp, GMax( GAbs( vb[i].x ), GMax( GAbs( vb[i].y ), GAbs( vb[i].z ) ) ) );
	}
	const double rA = hullA.radius;
	const double rB = hullB.radius;
	const double rSum = rA + rB;
	if( !GFinite( maxComp ) )
	{
		GClearResult( out, 0U, SX_GJK_INDETERMINATE );
		return SX_OK;
	}

	// two point cores: the center difference is the whole answer
	if( numA == 1 && numB == 1 )
	{
		const sxGjkVec_t d = sxGjkVec_t( va[0] ) - sxGjkVec_t( vb[0] );
		const double dSqr = d.LengthSqr();
		if( !( dSqr > 0.0 ) )
		{
			GClearResult( out, 1U, SX_GJK_OVERLAP );
			return SX_OK;
		}
		const double U = SX_SqrtD( dSqr );
		const sxGjkVec_t n = d * ( 1.0 / U );
		const double rSqr = rSum * rSum;
		uint32 status = SX_GJK_SEPARATED;
		double g = U - rSum;
		if( ( dSqr == rSqr ) && ( g == 0.0 ) )
		{
			status = SX_GJK_TOUCHING;
		}
		else if( ( dSqr < rSqr ) && ( g < 0.0 ) )
		{
			status = SX_GJK_OVERLAP;
		}
		else if( !( ( dSqr > rSqr ) && ( g > 0.0 ) ) )
		{
			GClearResult( out, 1U, SX_GJK_INDETERMINATE );
			return SX_OK;
		}
		memset( ( void* )&out, 0, sizeof( out ) );
		out.distance = g;
		out.normal = n.ToD();
		out.witnessA = ( sxGjkVec_t( va[0] ) - n * rA ).ToD();
		out.witnessB = ( sxGjkVec_t( vb[0] ) + n * rB ).ToD();
		out.iterations = 1U;
		out.status = status;
		out.simplex.count = 1U;
		return SX_OK;
	}

	sxGjkCorner_t s[4];
	double lambda[4] = { 1.0, 0.0, 0.0, 0.0 };
	int n = ( cache.count > 0U ) ? ( int )cache.count : 1;
	for( int k = 0; k < n; k++ )
	{
		s[k].a = cache.count ? cache.a[k] : 0;
		s[k].b = cache.count ? cache.b[k] : 0;
		s[k].w = sxGjkVec_t( va[s[k].a] ) - sxGjkVec_t( vb[s[k].b] );
	}
	sxGjkCorner_t best[3];
	double bestLambda[3] = { 1.0, 0.0, 0.0 };
	int bestNum = 0;
	double bestDistSqr = 1e300;
	sxGjkVec_t bestV;
	sxGjkExit_t exitReason = SX_GJK_EXIT_LIMIT;
	bool containCertified = false;
	uint32 iterations = 1;
	for( ; ; iterations++ )
	{
		if( !GSimplexReduce( s, n, lambda, containCertified ) )
		{
			exitReason = SX_GJK_EXIT_CONTAIN;
			break;
		}
		sxGjkVec_t v;
		for( int k = 0; k < n; k++ )
		{
			v = v + s[k].w * lambda[k];
		}
		if( v.LengthSqr() >= bestDistSqr )
		{
			n = bestNum;
			for( int k = 0; k < n; k++ )
			{
				s[k] = best[k];
				lambda[k] = bestLambda[k];
			}
			exitReason = SX_GJK_EXIT_ROLLBACK;
			break;
		}
		bestDistSqr = v.LengthSqr();
		bestV = v;
		bestNum = n;
		for( int k = 0; k < n; k++ )
		{
			best[k] = s[k];
			bestLambda[k] = lambda[k];
		}
		if( bestDistSqr < SX_GJK_NEAR_ZERO )
		{
			exitReason = SX_GJK_EXIT_NEAR_ZERO;
			break;
		}
		if( iterations >= SX_GJK_MAX_ITERATIONS )
		{
			exitReason = SX_GJK_EXIT_LIMIT;
			break;
		}
		double scoreA;
		double scoreB;
		const int ia = ( int )GSupportMin( va, ( uint32 )numA, v, scoreA );
		const int ib = ( int )SX_HullSupport( vb, ( uint32 )numB, v.ToD(), scoreB );
		bool known = false;
		for( int k = 0; k < n; k++ )
		{
			known |= ( s[k].a == ia && s[k].b == ib );
		}
		const sxGjkVec_t w = sxGjkVec_t( va[ia] ) - sxGjkVec_t( vb[ib] );
		if( known )
		{
			exitReason = SX_GJK_EXIT_KNOWN;
			break;
		}
		if( bestDistSqr - ( v * w ) <= SX_GJK_REL_EPSILON * bestDistSqr )
		{
			exitReason = SX_GJK_EXIT_REL;
			break;
		}
		if( n >= 2 )
		{
			const sxGjkVec_t d = w - s[0].w;
			const sxGjkVec_t e = s[1].w - s[0].w;
			const sxGjkVec_t nrm = e.Cross( n == 3 ? s[2].w - s[0].w : d );
			if( ( n == 2 && nrm.LengthSqr() <= 1e-20 * e.LengthSqr() * d.LengthSqr() )
					|| ( n == 3 && ( nrm * d ) * ( nrm * d ) <= 1e-20 * nrm.LengthSqr() * d.LengthSqr() ) )
			{
				exitReason = SX_GJK_EXIT_AFFINE;
				break;
			}
		}
		s[n].w = w;
		s[n].a = ia;
		s[n].b = ib;
		n++;
	}

	if( exitReason == SX_GJK_EXIT_CONTAIN )
	{
		GClearResult( out, iterations, containCertified ? SX_GJK_OVERLAP : SX_GJK_INDETERMINATE );
		return SX_OK;
	}
	if( exitReason == SX_GJK_EXIT_LIMIT || n < 1 || n > 3 )
	{
		GClearResult( out, iterations, SX_GJK_INDETERMINATE );
		return SX_OK;
	}

	// witnesses from the accepted corners and weights, before they are discarded
	sxGjkVec_t cA;
	sxGjkVec_t cB;
	double lamSum = 0.0;
	bool lamOk = true;
	for( int k = 0; k < n; k++ )
	{
		const double l = lambda[k];
		lamOk = lamOk && GFinite( l ) && l >= 0.0;
		lamSum += l;
		cA = cA + sxGjkVec_t( va[s[k].a] ) * l;
		cB = cB + sxGjkVec_t( vb[s[k].b] ) * l;
	}
	const sxGjkVec_t vp = cA - cB;
	const double USqr = vp.LengthSqr();
	if( !lamOk || GAbs( lamSum - 1.0 ) > 16.0 * SX_GJK_EPS || !GFinite( USqr ) || !( USqr > 0.0 ) )
	{
		GClearResult( out, iterations, SX_GJK_INDETERMINATE );
		return SX_OK;
	}
	const double U = SX_SqrtD( USqr );
	const sxGjkVec_t nrm = vp * ( 1.0 / U );
	const double S = GMax( GMax( 1.0, U ), GMax( rSum, maxComp ) );
	const double eta = 128.0 * SX_GJK_EPS * S;
	// On extended faces (S >> U), Voronoi barycentric reduction shifts n tangentially
	// up to O(relEps * S), opening U - lower while keeping gLo certified on tight eta.
	const double etaQual = eta + 4.0 * SX_GJK_REL_EPSILON * S;
	const sxGjkVec_t dv = vp - bestV;
	const double dvMax = GMax( GAbs( dv.x ), GMax( GAbs( dv.y ), GAbs( dv.z ) ) );
	// support lower bound at the returned direction (B toward A is +nrm; A's least projection minus B's greatest)
	double minA;
	double maxB;
	GSupportMin( va, ( uint32 )numA, nrm, minA );
	SX_HullSupport( vb, ( uint32 )numB, nrm.ToD(), maxB );
	const double nLen = SX_SqrtD( nrm.LengthSqr() );
	const double lower = ( minA - maxB ) / nLen;
	if( dvMax > SX_GJK_REL_EPSILON * U + eta || !( U - lower <= SX_GJK_REL_EPSILON * U + etaQual ) || !GFinite( lower ) )
	{
		GClearResult( out, iterations, SX_GJK_INDETERMINATE );
		return SX_OK;
	}
	const double g = U - rSum;
	const double gLo = ( lower - rSum ) - eta;
	const double gHi = g + eta;
	uint32 status;
	if( gLo > 0.0 )
	{
		status = SX_GJK_SEPARATED;
	}
	else if( gHi < 0.0 && lower - eta > 0.0 )
	{
		status = SX_GJK_OVERLAP;
	}
	else
	{
		GClearResult( out, iterations, SX_GJK_INDETERMINATE );
		return SX_OK;
	}
	memset( ( void* )&out, 0, sizeof( out ) );
	out.distance = g;
	out.normal = nrm.ToD();
	out.witnessA = ( cA - nrm * rA ).ToD();
	out.witnessB = ( cB + nrm * rB ).ToD();
	out.iterations = iterations;
	out.status = status;
	out.simplex.count = ( uint8 )n;
	for( int k = 0; k < n; k++ )
	{
		out.simplex.a[k] = ( uint8 )s[k].a;
		out.simplex.b[k] = ( uint8 )s[k].b;
	}
	return SX_OK;
}

sxStatus_t SX_GJK_Distance( const sxHull_t& hullA, const sxPose_t& pieceToComA, const sxPose_t& comWorldA,
							const sxHull_t& hullB, const sxPose_t& pieceToComB, const sxPose_t& comWorldB,
							const sxSimplexCache_t& cache, sxGjkResult_t& out )
{
	sxFpScope_t fp;
	sxHullXform_t pa;
	sxHullXform_t pb;
	sxHullXform_t wa;
	sxHullXform_t wb;
	SX_PoseToXform( pieceToComA, pa );
	SX_PoseToXform( pieceToComB, pb );
	SX_PoseToXform( comWorldA, wa );
	SX_PoseToXform( comWorldB, wb );
	// B's COM in A's COM frame: widen, subtract world origins, then apply R_A^T
	const sxVec3d_t dWorld = GV( wb.origin.x - wa.origin.x, wb.origin.y - wa.origin.y, wb.origin.z - wa.origin.z );
	const sxVec3d_t tRel = GRotateT( wa.basis, dWorld );
	sxVec3d_t rRel[3];
	for( int k = 0; k < 3; k++ )
	{
		rRel[k] = GRotateT( wa.basis, wb.basis[k] );
	}
	sxHullXform_t xfB;
	for( int k = 0; k < 3; k++ )
	{
		xfB.basis[k] = GRotate( rRel, pb.basis[k] );
	}
	const sxVec3d_t off = GRotate( rRel, pb.origin );
	xfB.origin = GV( tRel.x + off.x, tRel.y + off.y, tRel.z + off.z );
	return GJK_DistanceInACore( hullA, pa, hullB, xfB, cache, out );
}

sxStatus_t SX_GJK_DistanceInA( const sxHull_t& hullA, const sxHullXform_t& xfA, const sxHull_t& hullB, const sxHullXform_t& xfB,
							   const sxSimplexCache_t& cache, sxGjkResult_t& out )
{
	sxFpScope_t fp;
	return GJK_DistanceInACore( hullA, xfA, hullB, xfB, cache, out );
}
