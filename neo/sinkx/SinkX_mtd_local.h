/*
===========================================================================

SinkX Deterministic Physics Engine
Private internal declarations shared across SinkX_mtd*.cpp.

===========================================================================
*/

#ifndef SINKX_MTD_LOCAL_H
#define SINKX_MTD_LOCAL_H

#include "SinkX_mtd.h"

#include <string.h>

namespace sxMtd
{

constexpr int		MTD_FAIL = 2;
constexpr int		MTD_UNDECIDED = 3;
constexpr int		MTD_CONTINUE = 0;
constexpr int		MTD_SEPARATE = 1;

constexpr int64		MTD_EXP_LIMIT = 1LL << 28;
constexpr double		MTD_TINY = 0x1p-1020;
constexpr double		MTD_SUM_MIN = 0x1p-900;
constexpr double		MTD_SUM_MAX = 0x1p+1000;
constexpr double		MTD_PROD_MIN = 0x1p-450;
constexpr double		MTD_PROD_MAX = 0x1p+450;
constexpr double		MTD_SPLIT = 134217729.0;
constexpr double		MTD_DIR_REL_WIDTH = 0x1p-40;
constexpr double		MTD_QUAT_UNIT_TOL = 4e-7;
constexpr uint32		MTD_GENERATED_KEY = 0x01000000U;
constexpr uint32		MTD_FLT_MIN_BITS = 0x00800000U;
constexpr uint32		MTD_FLT_MAX_BITS = 0x7F7FFFFFU;

/*
===============================================================================

	Bit-level helpers

===============================================================================
*/

inline uint64 MD2B( const double v )
{
	uint64 b;
	memcpy( &b, &v, sizeof( b ) );
	return b;
}

inline double MB2D( const uint64 b )
{
	double v;
	memcpy( &v, &b, sizeof( v ) );
	return v;
}

inline uint32 MF2B( const float v )
{
	uint32 b;
	memcpy( &b, &v, sizeof( b ) );
	return b;
}

inline float MB2F( const uint32 b )
{
	float v;
	memcpy( &v, &b, sizeof( v ) );
	return v;
}

inline bool MFinite( const double v )
{
	return ( MD2B( v ) & 0x7FF0000000000000ULL ) != 0x7FF0000000000000ULL;
}

inline bool MFiniteF( const float v )
{
	return ( MF2B( v ) & 0x7F800000U ) != 0x7F800000U;
}

inline double MAbs( const double v )
{
	return MB2D( MD2B( v ) & 0x7FFFFFFFFFFFFFFFULL );
}

inline double MInf()
{
	return MB2D( 0x7FF0000000000000ULL );
}

double MFloatBitsToDouble( const uint32 b );

inline double MFloatToDouble( const float f )
{
	return MFloatBitsToDouble( MF2B( f ) );
}

// Canonical result float: zeros and subnormals publish as +0.
inline float MCanonF( const float f )
{
	if( ( MF2B( f ) & 0x7F800000U ) == 0U )
	{
		return 0.0f;
	}
	return f;
}

uint32 MLowBit( const uint64 m );
uint32 MBitLen64( uint64 v );

inline sxVec3d_t MV( const double x, const double y, const double z )
{
	sxVec3d_t v;
	v.x = x;
	v.y = y;
	v.z = z;
	return v;
}

// Same operation order as SX_GJK_Distance: R[0]x + R[1]y + R[2]z.
inline sxVec3d_t MRotD( const sxVec3d_t r[3], const sxVec3d_t& v )
{
	return MV( ( ( r[0].x * v.x ) + ( r[1].x * v.y ) ) + ( r[2].x * v.z ),
			   ( ( r[0].y * v.x ) + ( r[1].y * v.y ) ) + ( r[2].y * v.z ),
			   ( ( r[0].z * v.x ) + ( r[1].z * v.y ) ) + ( r[2].z * v.z ) );
}

inline sxVec3d_t MRotTD( const sxVec3d_t r[3], const sxVec3d_t& v )
{
	return MV( ( ( r[0].x * v.x ) + ( r[0].y * v.y ) ) + ( r[0].z * v.z ),
			   ( ( r[1].x * v.x ) + ( r[1].y * v.y ) ) + ( r[1].z * v.z ),
			   ( ( r[2].x * v.x ) + ( r[2].y * v.y ) ) + ( r[2].z * v.z ) );
}

/*
===============================================================================

	Outward binary64 intervals

	Every primitive endpoint steps one representable value outward unless the
	operation is certified exact (TwoSum / Dekker product on point operands in
	a safe exponent range). Endpoints never enter the subnormal range, so the
	physics FTZ/DAZ mode cannot shrink an enclosure. Overflow gives the whole
	line, which never decides a sign.

===============================================================================
*/

struct mtdIv_t
{
	double	lo;
	double	hi;
};

inline mtdIv_t IvMake( const double lo, const double hi )
{
	mtdIv_t v;
	v.lo = lo;
	v.hi = hi;
	return v;
}

inline mtdIv_t IvPoint( const double v )
{
	return IvMake( v, v );
}

inline mtdIv_t IvWhole()
{
	return IvMake( -MInf(), MInf() );
}

inline bool IvIsZero( const mtdIv_t& a )
{
	return ( a.lo == 0.0 ) && ( a.hi == 0.0 );
}

inline bool IvIsPoint( const mtdIv_t& a )
{
	return a.lo == a.hi;
}

inline double IvUp( const double x )
{
	if( MAbs( x ) < MTD_TINY )
	{
		return MTD_TINY;
	}
	const uint64 b = MD2B( x );
	return ( x > 0.0 ) ? MB2D( b + 1ULL ) : MB2D( b - 1ULL );
}

inline double IvDown( const double x )
{
	if( MAbs( x ) < MTD_TINY )
	{
		return -MTD_TINY;
	}
	const uint64 b = MD2B( x );
	return ( x > 0.0 ) ? MB2D( b - 1ULL ) : MB2D( b + 1ULL );
}

inline mtdIv_t IvFinish( const double lo, const double hi )
{
	if( !MFinite( lo ) || !MFinite( hi ) )
	{
		return IvWhole();
	}
	return IvMake( IvDown( lo ), IvUp( hi ) );
}

mtdIv_t operator+( const mtdIv_t& a, const mtdIv_t& b );
mtdIv_t operator-( const mtdIv_t& a );
mtdIv_t operator-( const mtdIv_t& a, const mtdIv_t& b );
mtdIv_t operator*( const mtdIv_t& a, const mtdIv_t& b );
int IvSign( const mtdIv_t& v );

/*
===============================================================================

	Query context and exact dyadic registers

===============================================================================
*/

struct mtdQuery_t
{
	sxMtdWorkspace_t*	ws;
	const sxHull_t*		hull[2];
	sxVec3d_t			worldBasis[3];
	uint64				freeMask;
	uint32				exactOps;
	uint32				forceOps;
	bool				fail;
	sxMtdDiagnostics_t	diag;
};

void MExhaust( mtdQuery_t& q );
void MFailGeometry( mtdQuery_t& q );
bool MOpTick( mtdQuery_t& q );
void DyCopy( sxMtdDyadic_t& d, const sxMtdDyadic_t& a );
bool DySetDouble( sxMtdDyadic_t& d, const double v );
bool DySetFloat( sxMtdDyadic_t& d, const float v );
bool DyAdd( mtdQuery_t& q, sxMtdDyadic_t& d, const sxMtdDyadic_t& a, const sxMtdDyadic_t& b, const bool flipB );
bool DyMul( mtdQuery_t& q, sxMtdDyadic_t& d, const sxMtdDyadic_t& a, const sxMtdDyadic_t& b );
int ExAlloc( mtdQuery_t* q );

/*
================================================
mtdEx_t
Owning handle on one workspace exact register; released on destruction.
================================================
*/
struct mtdEx_t
{
	mtdQuery_t*	q;
	int			r;

				mtdEx_t() : q( NULL ), r( -1 ) {}
	explicit	mtdEx_t( mtdQuery_t* query ) : q( query ), r( ExAlloc( query ) ) {}
				mtdEx_t( const mtdEx_t& o ) : q( o.q ), r( ExAlloc( o.q ) )
	{
		if( r >= 0 )
		{
			if( o.r >= 0 )
			{
				DyCopy( q->ws->exact[r], q->ws->exact[o.r] );
			}
			else
			{
				MExhaust( *q );
			}
		}
	}
				mtdEx_t( mtdEx_t&& o ) noexcept : q( o.q ), r( o.r )
	{
		o.r = -1;
	}
				~mtdEx_t()
	{
		Release();
	}

	mtdEx_t&	operator=( mtdEx_t&& o ) noexcept
	{
		if( this != &o )
		{
			Release();
			q = o.q;
			r = o.r;
			o.r = -1;
		}
		return *this;
	}

	mtdEx_t&	operator=( const mtdEx_t& o )
	{
		if( this != &o )
		{
			mtdEx_t t( o );
			*this = static_cast<mtdEx_t&&>( t );
		}
		return *this;
	}

	void		Release()
	{
		if( r >= 0 )
		{
			q->freeMask |= ( 1ULL << r );
			r = -1;
		}
	}
};

mtdEx_t ExBinary( const mtdEx_t& a, const mtdEx_t& b, const int op );
mtdEx_t operator+( const mtdEx_t& a, const mtdEx_t& b );
mtdEx_t operator-( const mtdEx_t& a, const mtdEx_t& b );
mtdEx_t operator*( const mtdEx_t& a, const mtdEx_t& b );
mtdEx_t operator-( const mtdEx_t& a );
int ExSign( const mtdEx_t& e );

/*
===============================================================================

	Generic vectors and arithmetic algebras

	Geometry is written once as templates over an algebra: mtdIvAlg_t reads the
	cached outward enclosures, mtdExAlg_t rebuilds the same expression exactly
	from the binary64 / binary32 leaves.

===============================================================================
*/

template<class N>
struct mtdV3_t
{
	N	x;
	N	y;
	N	z;
};

template<class N>
inline mtdV3_t<N> V3Add( const mtdV3_t<N>& a, const mtdV3_t<N>& b )
{
	return { a.x + b.x, a.y + b.y, a.z + b.z };
}

template<class N>
inline mtdV3_t<N> V3Sub( const mtdV3_t<N>& a, const mtdV3_t<N>& b )
{
	return { a.x - b.x, a.y - b.y, a.z - b.z };
}

template<class N>
inline mtdV3_t<N> V3Neg( const mtdV3_t<N>& a )
{
	return { -a.x, -a.y, -a.z };
}

template<class N>
inline mtdV3_t<N> V3Scale( const mtdV3_t<N>& a, const N& s )
{
	return { a.x * s, a.y * s, a.z * s };
}

template<class N>
inline N V3Dot( const mtdV3_t<N>& a, const mtdV3_t<N>& b )
{
	return ( ( a.x * b.x ) + ( a.y * b.y ) ) + ( a.z * b.z );
}

template<class N>
inline mtdV3_t<N> V3Cross( const mtdV3_t<N>& a, const mtdV3_t<N>& b )
{
	return { ( a.y * b.z ) - ( a.z * b.y ), ( a.z * b.x ) - ( a.x * b.z ), ( a.x * b.y ) - ( a.y * b.x ) };
}

template<class N>
inline N V3Comp( const mtdV3_t<N>& v, const int c )
{
	if( c == 0 )
	{
		return N( v.x );
	}
	if( c == 1 )
	{
		return N( v.y );
	}
	return N( v.z );
}

// Basis image of a local vector in the piece's A-frame placement: R[0]x + R[1]y + R[2]z.
template<class AL, class N>
inline mtdV3_t<N> MRot( const AL& al, const int p, const mtdV3_t<N>& v )
{
	const sxVec3d_t* b = al.q->ws->basis[p];
	return {
		( ( al.D( b[0].x ) * v.x ) + ( al.D( b[1].x ) * v.y ) ) + ( al.D( b[2].x ) * v.z ),
		( ( al.D( b[0].y ) * v.x ) + ( al.D( b[1].y ) * v.y ) ) + ( al.D( b[2].y ) * v.z ),
		( ( al.D( b[0].z ) * v.x ) + ( al.D( b[1].z ) * v.y ) ) + ( al.D( b[2].z ) * v.z )
	};
}

struct mtdIvAlg_t
{
	mtdQuery_t*	q;

	mtdIv_t		D( const double v ) const
	{
		return IvPoint( v );
	}

	mtdIv_t		F( const float v ) const
	{
		return IvPoint( MFloatToDouble( v ) );
	}

	mtdV3_t<mtdIv_t> LV( const int p, const uint32 i ) const
	{
		const sxHull_t& h = *q->hull[p];
		return { F( h.x[i] ), F( h.y[i] ), F( h.z[i] ) };
	}

	mtdV3_t<mtdIv_t> RV( const int p, const uint32 i ) const
	{
		const double* c = q->ws->vertIv[p][i];
		return { IvMake( c[0], c[1] ), IvMake( c[2], c[3] ), IvMake( c[4], c[5] ) };
	}

	mtdV3_t<mtdIv_t> RVD( const int p, const uint32 i, const uint32 j ) const
	{
		return V3Sub( RV( p, i ), RV( p, j ) );
	}

	mtdV3_t<mtdIv_t> T( const int p ) const
	{
		const sxVec3d_t& o = q->ws->origin[p];
		return { IvPoint( o.x ), IvPoint( o.y ), IvPoint( o.z ) };
	}
};

struct mtdExAlg_t
{
	mtdQuery_t*	q;

	mtdEx_t		D( const double v ) const
	{
		mtdEx_t e( q );
		if( e.r >= 0 && !DySetDouble( q->ws->exact[e.r], v ) )
		{
			MExhaust( *q );
		}
		return e;
	}

	mtdEx_t		F( const float v ) const
	{
		mtdEx_t e( q );
		if( e.r >= 0 && !DySetFloat( q->ws->exact[e.r], v ) )
		{
			MExhaust( *q );
		}
		return e;
	}

	mtdV3_t<mtdEx_t> LV( const int p, const uint32 i ) const
	{
		const sxHull_t& h = *q->hull[p];
		return { F( h.x[i] ), F( h.y[i] ), F( h.z[i] ) };
	}

	mtdV3_t<mtdEx_t> RV( const int p, const uint32 i ) const
	{
		return MRot( *this, p, LV( p, i ) );
	}

	// Vertex difference through the shared basis: the piece translation cancels identically.
	mtdV3_t<mtdEx_t> RVD( const int p, const uint32 i, const uint32 j ) const
	{
		return MRot( *this, p, V3Sub( LV( p, i ), LV( p, j ) ) );
	}

	mtdV3_t<mtdEx_t> T( const int p ) const
	{
		const sxVec3d_t& o = q->ws->origin[p];
		return { D( o.x ), D( o.y ), D( o.z ) };
	}
};

// Sign of one expression: interval filter, then exact dyadic recomputation from the leaves.
template<class FN>
inline int MSign( mtdQuery_t& q, const FN& fn )
{
	if( q.fail )
	{
		return MTD_FAIL;
	}
	{
		const mtdIvAlg_t ia = { &q };
		const int s = IvSign( fn( ia ) );
		if( s != MTD_UNDECIDED )
		{
			return s;
		}
	}
	q.diag.exactFallbacks++;
	const mtdExAlg_t ea = { &q };
	const mtdEx_t e = fn( ea );
	if( q.fail || e.r < 0 )
	{
		if( !q.fail )
		{
			MExhaust( q );
		}
		return MTD_FAIL;
	}
	return ExSign( e );
}

// Sign of the first nonzero component in X,Y,Z order (0 for the zero vector).
template<class FN>
inline int CanonSign( mtdQuery_t& q, const FN& vecFn )
{
	if( q.fail )
	{
		return MTD_FAIL;
	}
	int ivS[3];
	{
		const mtdIvAlg_t ia = { &q };
		const auto iv = vecFn( ia );
		ivS[0] = IvSign( iv.x );
		ivS[1] = IvSign( iv.y );
		ivS[2] = IvSign( iv.z );
	}
	if( ivS[0] != MTD_UNDECIDED && ivS[0] != 0 )
	{
		return ivS[0];
	}
	bool haveEx = false;
	mtdEx_t exX;
	mtdEx_t exY;
	mtdEx_t exZ;
	auto ensureEx = [&]() -> bool
	{
		if( !haveEx )
		{
			haveEx = true;
			q.diag.exactFallbacks++;
			const mtdExAlg_t ea = { &q };
			auto ev = vecFn( ea );
			if( q.fail || ev.x.r < 0 || ev.y.r < 0 || ev.z.r < 0 )
			{
				if( !q.fail )
				{
					MExhaust( q );
				}
				return false;
			}
			exX = static_cast<mtdEx_t&&>( ev.x );
			exY = static_cast<mtdEx_t&&>( ev.y );
			exZ = static_cast<mtdEx_t&&>( ev.z );
		}
		return true;
	};
	for( int c = 0; c < 3; c++ )
	{
		int s = ivS[c];
		if( s == MTD_UNDECIDED )
		{
			if( !ensureEx() )
			{
				return MTD_FAIL;
			}
			const mtdEx_t& comp = ( c == 0 ) ? exX : ( ( c == 1 ) ? exY : exZ );
			s = ExSign( comp );
		}
		if( s != 0 )
		{
			return s;
		}
	}
	return 0;
}

bool BuildTopology( mtdQuery_t& q, const int p );

} // namespace sxMtd

#endif // SINKX_MTD_LOCAL_H
