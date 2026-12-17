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

#include "SinkX_mtd.h"

#include <string.h>

static constexpr int		MTD_FAIL = 2;
static constexpr int		MTD_UNDECIDED = 3;
static constexpr int		MTD_CONTINUE = 0;
static constexpr int		MTD_SEPARATE = 1;

static constexpr int64		MTD_EXP_LIMIT = 1LL << 28;
static constexpr double		MTD_TINY = 0x1p-1020;
static constexpr double		MTD_SUM_MIN = 0x1p-900;
static constexpr double		MTD_SUM_MAX = 0x1p+1000;
static constexpr double		MTD_PROD_MIN = 0x1p-450;
static constexpr double		MTD_PROD_MAX = 0x1p+450;
static constexpr double		MTD_SPLIT = 134217729.0;
static constexpr double		MTD_DIR_REL_WIDTH = 0x1p-40;
static constexpr double		MTD_QUAT_UNIT_TOL = 4e-7;
static constexpr uint32		MTD_GENERATED_KEY = 0x01000000U;
static constexpr uint32		MTD_FLT_MIN_BITS = 0x00800000U;
static constexpr uint32		MTD_FLT_MAX_BITS = 0x7F7FFFFFU;

/*
===============================================================================

	Bit-level helpers

===============================================================================
*/

static inline uint64 MD2B( const double v )
{
	uint64 b;
	memcpy( &b, &v, sizeof( b ) );
	return b;
}

static inline double MB2D( const uint64 b )
{
	double v;
	memcpy( &v, &b, sizeof( v ) );
	return v;
}

static inline uint32 MF2B( const float v )
{
	uint32 b;
	memcpy( &b, &v, sizeof( b ) );
	return b;
}

static inline float MB2F( const uint32 b )
{
	float v;
	memcpy( &v, &b, sizeof( v ) );
	return v;
}

static inline bool MFinite( const double v )
{
	return ( MD2B( v ) & 0x7FF0000000000000ULL ) != 0x7FF0000000000000ULL;
}

static inline bool MFiniteF( const float v )
{
	return ( MF2B( v ) & 0x7F800000U ) != 0x7F800000U;
}

static inline double MAbs( const double v )
{
	return MB2D( MD2B( v ) & 0x7FFFFFFFFFFFFFFFULL );
}

static inline double MInf()
{
	return MB2D( 0x7FF0000000000000ULL );
}

// Exact binary32 -> binary64 widening that does not depend on DAZ for subnormal inputs.
static double MFloatBitsToDouble( const uint32 b )
{
	if( ( b & 0x7F800000U ) == 0U )
	{
		const uint32 m = b & 0x007FFFFFU;
		if( m == 0U )
		{
			return 0.0;
		}
		const double v = static_cast<double>( static_cast<int32>( m ) ) * 0x1p-149;
		return ( ( b & 0x80000000U ) != 0U ) ? -v : v;
	}
	return static_cast<double>( MB2F( b ) );
}

static inline double MFloatToDouble( const float f )
{
	return MFloatBitsToDouble( MF2B( f ) );
}

// Canonical result float: zeros and subnormals publish as +0.
static inline float MCanonF( const float f )
{
	if( ( MF2B( f ) & 0x7F800000U ) == 0U )
	{
		return 0.0f;
	}
	return f;
}

static uint32 MLowBit( const uint64 m )
{
	for( uint32 i = 0; i < 64U; i++ )
	{
		if( ( m & ( 1ULL << i ) ) != 0ULL )
		{
			return i;
		}
	}
	return 64U;
}

static uint32 MPopCount( uint64 m )
{
	uint32 c = 0;
	while( m != 0ULL )
	{
		m &= m - 1ULL;
		c++;
	}
	return c;
}

static uint32 MBitLen64( uint64 v )
{
	uint32 n = 0;
	while( v != 0ULL )
	{
		v >>= 1;
		n++;
	}
	return n;
}

// Order-preserving integer key of a binary32 value (both zeros map to 0).
static int64 MFloatKey( const float f )
{
	const uint32 b = MF2B( f );
	if( ( b & 0x7FFFFFFFU ) == 0U )
	{
		return 0;
	}
	return ( ( b & 0x80000000U ) != 0U ) ? -static_cast<int64>( b & 0x7FFFFFFFU ) : static_cast<int64>( b );
}

static inline sxVec3d_t MV( const double x, const double y, const double z )
{
	sxVec3d_t v;
	v.x = x;
	v.y = y;
	v.z = z;
	return v;
}

// Same operation order as SX_GJK_Distance: R[0]x + R[1]y + R[2]z.
static inline sxVec3d_t MRotD( const sxVec3d_t r[3], const sxVec3d_t& v )
{
	return MV( ( ( r[0].x * v.x ) + ( r[1].x * v.y ) ) + ( r[2].x * v.z ),
			   ( ( r[0].y * v.x ) + ( r[1].y * v.y ) ) + ( r[2].y * v.z ),
			   ( ( r[0].z * v.x ) + ( r[1].z * v.y ) ) + ( r[2].z * v.z ) );
}

static inline sxVec3d_t MRotTD( const sxVec3d_t r[3], const sxVec3d_t& v )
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

static inline mtdIv_t IvMake( const double lo, const double hi )
{
	mtdIv_t v;
	v.lo = lo;
	v.hi = hi;
	return v;
}

static inline mtdIv_t IvPoint( const double v )
{
	return IvMake( v, v );
}

static inline mtdIv_t IvWhole()
{
	return IvMake( -MInf(), MInf() );
}

static inline bool IvIsZero( const mtdIv_t& a )
{
	return ( a.lo == 0.0 ) && ( a.hi == 0.0 );
}

static inline bool IvIsPoint( const mtdIv_t& a )
{
	return a.lo == a.hi;
}

static inline double IvUp( const double x )
{
	if( MAbs( x ) < MTD_TINY )
	{
		return MTD_TINY;
	}
	const uint64 b = MD2B( x );
	return ( x > 0.0 ) ? MB2D( b + 1ULL ) : MB2D( b - 1ULL );
}

static inline double IvDown( const double x )
{
	if( MAbs( x ) < MTD_TINY )
	{
		return -MTD_TINY;
	}
	const uint64 b = MD2B( x );
	return ( x > 0.0 ) ? MB2D( b - 1ULL ) : MB2D( b + 1ULL );
}

static inline mtdIv_t IvFinish( const double lo, const double hi )
{
	if( !MFinite( lo ) || !MFinite( hi ) )
	{
		return IvWhole();
	}
	return IvMake( IvDown( lo ), IvUp( hi ) );
}

static bool MSumExact( const double a, const double b, const double s )
{
	if( a == -b )
	{
		return s == 0.0;
	}
	if( a == 0.0 || b == 0.0 )
	{
		return true;
	}
	const double aa = MAbs( a );
	const double ab = MAbs( b );
	if( aa < MTD_SUM_MIN || aa > MTD_SUM_MAX || ab < MTD_SUM_MIN || ab > MTD_SUM_MAX )
	{
		return false;
	}
	const double bb = s - a;
	const double err = ( a - ( s - bb ) ) + ( b - bb );
	return err == 0.0;
}

static bool MProdExact( const double a, const double b, const double p )
{
	const double aa = MAbs( a );
	const double ab = MAbs( b );
	if( aa < MTD_PROD_MIN || aa > MTD_PROD_MAX || ab < MTD_PROD_MIN || ab > MTD_PROD_MAX )
	{
		return false;
	}
	const double ca = MTD_SPLIT * a;
	const double ahi = ca - ( ca - a );
	const double alo = a - ahi;
	const double cb = MTD_SPLIT * b;
	const double bhi = cb - ( cb - b );
	const double blo = b - bhi;
	const double err = ( ( ( ( ahi * bhi ) - p ) + ( ahi * blo ) ) + ( alo * bhi ) ) + ( alo * blo );
	return err == 0.0;
}

static mtdIv_t operator+( const mtdIv_t& a, const mtdIv_t& b )
{
	if( IvIsZero( a ) )
	{
		return b;
	}
	if( IvIsZero( b ) )
	{
		return a;
	}
	if( IvIsPoint( a ) && IvIsPoint( b ) )
	{
		const double s = a.lo + b.lo;
		if( MFinite( s ) && MSumExact( a.lo, b.lo, s ) )
		{
			return IvPoint( ( s == 0.0 ) ? 0.0 : s );
		}
	}
	return IvFinish( a.lo + b.lo, a.hi + b.hi );
}

static mtdIv_t operator-( const mtdIv_t& a )
{
	return IvMake( -a.hi, -a.lo );
}

static mtdIv_t operator-( const mtdIv_t& a, const mtdIv_t& b )
{
	return a + ( -b );
}

static mtdIv_t operator*( const mtdIv_t& a, const mtdIv_t& b )
{
	if( IvIsZero( a ) || IvIsZero( b ) )
	{
		return IvPoint( 0.0 );
	}
	if( IvIsPoint( a ) && IvIsPoint( b ) )
	{
		const double p = a.lo * b.lo;
		if( MFinite( p ) && MProdExact( a.lo, b.lo, p ) )
		{
			return IvPoint( p );
		}
	}
	const double p0 = a.lo * b.lo;
	const double p1 = a.lo * b.hi;
	const double p2 = a.hi * b.lo;
	const double p3 = a.hi * b.hi;
	if( !MFinite( p0 ) || !MFinite( p1 ) || !MFinite( p2 ) || !MFinite( p3 ) )
	{
		return IvWhole();
	}
	double lo = p0;
	double hi = p0;
	lo = ( p1 < lo ) ? p1 : lo;
	hi = ( p1 > hi ) ? p1 : hi;
	lo = ( p2 < lo ) ? p2 : lo;
	hi = ( p2 > hi ) ? p2 : hi;
	lo = ( p3 < lo ) ? p3 : lo;
	hi = ( p3 > hi ) ? p3 : hi;
	return IvFinish( lo, hi );
}

static int IvSign( const mtdIv_t& v )
{
	if( v.lo > 0.0 )
	{
		return 1;
	}
	if( v.hi < 0.0 )
	{
		return -1;
	}
	if( IvIsZero( v ) )
	{
		return 0;
	}
	return MTD_UNDECIDED;
}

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

static void MExhaust( mtdQuery_t& q )
{
	q.fail = true;
	q.diag.exhausted = 1U;
}

static void MFailGeometry( mtdQuery_t& q )
{
	q.fail = true;
}

static bool MOpTick( mtdQuery_t& q )
{
	if( q.forceOps != 0U && q.exactOps >= q.forceOps )
	{
		return false;
	}
	q.exactOps++;
	return true;
}

static void DyZero( sxMtdDyadic_t& d )
{
	d.used = 0;
	d.sign = 0;
	d.exp2 = 0;
	d.pad = 0;
}

static void DyCopy( sxMtdDyadic_t& d, const sxMtdDyadic_t& a )
{
	for( uint32 i = 0; i < a.used; i++ )
	{
		d.limbs[i] = a.limbs[i];
	}
	d.used = a.used;
	d.sign = a.sign;
	d.exp2 = a.exp2;
	d.pad = 0;
}

// Trims high zero limbs and reduces the significand to odd.
static bool DyNormalize( sxMtdDyadic_t& d, uint32 n )
{
	while( n > 0U && d.limbs[n - 1U] == 0U )
	{
		n--;
	}
	if( n == 0U )
	{
		DyZero( d );
		return true;
	}
	uint32 tzl = 0;
	while( d.limbs[tzl] == 0U )
	{
		tzl++;
	}
	uint32 tzb = 0;
	uint32 x = d.limbs[tzl];
	while( ( x & 1U ) == 0U )
	{
		x >>= 1;
		tzb++;
	}
	if( tzl != 0U || tzb != 0U )
	{
		const uint32 m = n - tzl;
		for( uint32 i = 0; i < m; i++ )
		{
			uint32 v = d.limbs[i + tzl] >> tzb;
			if( tzb != 0U && ( i + tzl + 1U ) < n )
			{
				v |= d.limbs[i + tzl + 1U] << ( 32U - tzb );
			}
			d.limbs[i] = v;
		}
		n = m;
		while( n > 0U && d.limbs[n - 1U] == 0U )
		{
			n--;
		}
		const int64 e = static_cast<int64>( d.exp2 ) + static_cast<int64>( tzl ) * 32 + static_cast<int64>( tzb );
		if( e > MTD_EXP_LIMIT || e < -MTD_EXP_LIMIT )
		{
			return false;
		}
		d.exp2 = static_cast<int32>( e );
	}
	d.used = static_cast<uint16>( n );
	d.pad = 0;
	return true;
}

static bool DySetBits( sxMtdDyadic_t& d, const uint64 mant, const int32 exp2, const uint32 sign )
{
	d.limbs[0] = static_cast<uint32>( mant );
	d.limbs[1] = static_cast<uint32>( mant >> 32 );
	d.exp2 = exp2;
	d.sign = static_cast<uint8>( sign & 1U );
	return DyNormalize( d, 2U );
}

static bool DySetDouble( sxMtdDyadic_t& d, const double v )
{
	const uint64 b = MD2B( v );
	const uint32 e = static_cast<uint32>( ( b >> 52 ) & 0x7FFULL );
	if( e == 0x7FFU )
	{
		return false;
	}
	uint64 m = b & 0x000FFFFFFFFFFFFFULL;
	int32 ex = -1074;
	if( e != 0U )
	{
		m |= 1ULL << 52;
		ex = static_cast<int32>( e ) - 1075;
	}
	return DySetBits( d, m, ex, static_cast<uint32>( b >> 63 ) );
}

static bool DySetFloat( sxMtdDyadic_t& d, const float v )
{
	const uint32 b = MF2B( v );
	const uint32 e = ( b >> 23 ) & 0xFFU;
	if( e == 0xFFU )
	{
		return false;
	}
	uint64 m = b & 0x007FFFFFU;
	int32 ex = -149;
	if( e != 0U )
	{
		m |= 1ULL << 23;
		ex = static_cast<int32>( e ) - 150;
	}
	return DySetBits( d, m, ex, b >> 31 );
}

static void DyShiftInto( uint32* dst, const sxMtdDyadic_t& a, const uint32 shift, const uint32 len )
{
	for( uint32 i = 0; i < len; i++ )
	{
		dst[i] = 0U;
	}
	const uint32 ls = shift >> 5;
	const uint32 bs = shift & 31U;
	for( uint32 i = 0; i < a.used; i++ )
	{
		const uint32 v = a.limbs[i];
		dst[i + ls] |= v << bs;
		if( bs != 0U )
		{
			dst[i + ls + 1U] |= v >> ( 32U - bs );
		}
	}
}

static bool DyAdd( mtdQuery_t& q, sxMtdDyadic_t& d, const sxMtdDyadic_t& a, const sxMtdDyadic_t& b, const bool flipB )
{
	if( !MOpTick( q ) )
	{
		return false;
	}
	const uint8 sb = ( b.used != 0U ) ? static_cast<uint8>( b.sign ^ ( flipB ? 1U : 0U ) ) : static_cast<uint8>( 0U );
	if( a.used == 0U )
	{
		DyCopy( d, b );
		d.sign = sb;
		return true;
	}
	if( b.used == 0U )
	{
		DyCopy( d, a );
		return true;
	}
	const int32 e = ( a.exp2 < b.exp2 ) ? a.exp2 : b.exp2;
	const int64 sha = static_cast<int64>( a.exp2 ) - e;
	const int64 shb = static_cast<int64>( b.exp2 ) - e;
	const int64 maxShift = 32 * static_cast<int64>( SX_MTD_EXACT_LIMBS );
	if( sha > maxShift || shb > maxShift )
	{
		return false;
	}
	const uint32 la = a.used + static_cast<uint32>( sha >> 5 ) + 1U;
	const uint32 lb = b.used + static_cast<uint32>( shb >> 5 ) + 1U;
	const uint32 n = ( la > lb ) ? la : lb;
	if( n + 1U > SX_MTD_EXACT_LIMBS )
	{
		return false;
	}
	uint32* s0 = q.ws->stage[0];
	uint32* s1 = q.ws->stage[1];
	DyShiftInto( s0, a, static_cast<uint32>( sha ), n );
	DyShiftInto( s1, b, static_cast<uint32>( shb ), n );
	if( a.sign == sb )
	{
		uint64 carry = 0;
		for( uint32 i = 0; i < n; i++ )
		{
			const uint64 t = static_cast<uint64>( s0[i] ) + static_cast<uint64>( s1[i] ) + carry;
			d.limbs[i] = static_cast<uint32>( t );
			carry = t >> 32;
		}
		d.limbs[n] = static_cast<uint32>( carry );
		d.sign = a.sign;
	}
	else
	{
		int cmp = 0;
		for( uint32 i = n; i-- > 0U; )
		{
			if( s0[i] != s1[i] )
			{
				cmp = ( s0[i] > s1[i] ) ? 1 : -1;
				break;
			}
		}
		if( cmp == 0 )
		{
			DyZero( d );
			return true;
		}
		const uint32* big = ( cmp > 0 ) ? s0 : s1;
		// puncho - Join 92: renamed from 'small' (MSVC rpcndr.h defines `#define small char`)
		const uint32* smaller = ( cmp > 0 ) ? s1 : s0;
		int64 borrow = 0;
		for( uint32 i = 0; i < n; i++ )
		{
			int64 t = static_cast<int64>( big[i] ) - static_cast<int64>( smaller[i] ) - borrow;
			borrow = 0;
			if( t < 0 )
			{
				t += 0x100000000LL;
				borrow = 1;
			}
			d.limbs[i] = static_cast<uint32>( t );
		}
		d.limbs[n] = 0U;
		d.sign = ( cmp > 0 ) ? a.sign : sb;
	}
	d.exp2 = e;
	return DyNormalize( d, n + 1U );
}

static bool DyMul( mtdQuery_t& q, sxMtdDyadic_t& d, const sxMtdDyadic_t& a, const sxMtdDyadic_t& b )
{
	if( !MOpTick( q ) )
	{
		return false;
	}
	if( a.used == 0U || b.used == 0U )
	{
		DyZero( d );
		return true;
	}
	const uint32 n = static_cast<uint32>( a.used ) + static_cast<uint32>( b.used );
	if( n > SX_MTD_EXACT_LIMBS )
	{
		return false;
	}
	const int64 e = static_cast<int64>( a.exp2 ) + static_cast<int64>( b.exp2 );
	if( e > MTD_EXP_LIMIT || e < -MTD_EXP_LIMIT )
	{
		return false;
	}
	for( uint32 i = 0; i < n; i++ )
	{
		d.limbs[i] = 0U;
	}
	for( uint32 i = 0; i < a.used; i++ )
	{
		const uint64 ai = a.limbs[i];
		uint64 carry = 0;
		for( uint32 j = 0; j < b.used; j++ )
		{
			const uint64 t = ( ai * static_cast<uint64>( b.limbs[j] ) ) + static_cast<uint64>( d.limbs[i + j] ) + carry;
			d.limbs[i + j] = static_cast<uint32>( t );
			carry = t >> 32;
		}
		d.limbs[i + b.used] = static_cast<uint32>( carry );
	}
	d.sign = static_cast<uint8>( a.sign ^ b.sign );
	d.exp2 = static_cast<int32>( e );
	return DyNormalize( d, n );
}

static int ExAlloc( mtdQuery_t* q )
{
	if( q == NULL || q->fail )
	{
		return -1;
	}
	for( int i = 0; i < static_cast<int>( SX_MTD_EXACT_REGS ); i++ )
	{
		const uint64 bit = 1ULL << i;
		if( ( q->freeMask & bit ) != 0ULL )
		{
			q->freeMask &= ~bit;
			return i;
		}
	}
	MExhaust( *q );
	return -1;
}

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

static mtdEx_t ExBinary( const mtdEx_t& a, const mtdEx_t& b, const int op )
{
	mtdQuery_t* q = ( a.q != NULL ) ? a.q : b.q;
	mtdEx_t d( q );
	if( q == NULL )
	{
		return d;
	}
	if( d.r < 0 || a.r < 0 || b.r < 0 )
	{
		if( !q->fail )
		{
			MExhaust( *q );
		}
		return d;
	}
	sxMtdDyadic_t* x = q->ws->exact;
	bool ok;
	if( op == 2 )
	{
		ok = DyMul( *q, x[d.r], x[a.r], x[b.r] );
	}
	else
	{
		ok = DyAdd( *q, x[d.r], x[a.r], x[b.r], op == 1 );
	}
	if( !ok )
	{
		MExhaust( *q );
	}
	return d;
}

static mtdEx_t operator+( const mtdEx_t& a, const mtdEx_t& b )
{
	return ExBinary( a, b, 0 );
}

static mtdEx_t operator-( const mtdEx_t& a, const mtdEx_t& b )
{
	return ExBinary( a, b, 1 );
}

static mtdEx_t operator*( const mtdEx_t& a, const mtdEx_t& b )
{
	return ExBinary( a, b, 2 );
}

static mtdEx_t operator-( const mtdEx_t& a )
{
	mtdEx_t d( a );
	if( d.r >= 0 )
	{
		sxMtdDyadic_t& v = d.q->ws->exact[d.r];
		if( v.used != 0U )
		{
			v.sign = static_cast<uint8>( v.sign ^ 1U );
		}
	}
	return d;
}

static int ExSign( const mtdEx_t& e )
{
	const sxMtdDyadic_t& v = e.q->ws->exact[e.r];
	if( v.used == 0U )
	{
		return 0;
	}
	return ( v.sign != 0U ) ? -1 : 1;
}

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
static mtdV3_t<N> V3Add( const mtdV3_t<N>& a, const mtdV3_t<N>& b )
{
	return { a.x + b.x, a.y + b.y, a.z + b.z };
}

template<class N>
static mtdV3_t<N> V3Sub( const mtdV3_t<N>& a, const mtdV3_t<N>& b )
{
	return { a.x - b.x, a.y - b.y, a.z - b.z };
}

template<class N>
static mtdV3_t<N> V3Neg( const mtdV3_t<N>& a )
{
	return { -a.x, -a.y, -a.z };
}

template<class N>
static mtdV3_t<N> V3Scale( const mtdV3_t<N>& a, const N& s )
{
	return { a.x * s, a.y * s, a.z * s };
}

template<class N>
static N V3Dot( const mtdV3_t<N>& a, const mtdV3_t<N>& b )
{
	return ( ( a.x * b.x ) + ( a.y * b.y ) ) + ( a.z * b.z );
}

template<class N>
static mtdV3_t<N> V3Cross( const mtdV3_t<N>& a, const mtdV3_t<N>& b )
{
	return { ( a.y * b.z ) - ( a.z * b.y ), ( a.z * b.x ) - ( a.x * b.z ), ( a.x * b.y ) - ( a.y * b.x ) };
}

template<class N>
static N V3Comp( const mtdV3_t<N>& v, const int c )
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
static mtdV3_t<N> MRot( const AL& al, const int p, const mtdV3_t<N>& v )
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
static int MSign( mtdQuery_t& q, const FN& fn )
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
static int CanonSign( mtdQuery_t& q, const FN& vecFn )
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

/*
===============================================================================

	Physical topology (M1-D2 §4.1)

	Incidence and side predicates are affine invariants of the represented
	pieces (the binary64 bases have positive determinant), so they are decided
	exactly on the stored binary32 local vertices.

===============================================================================
*/

static int LCrossComp( mtdQuery_t& q, const int p, const uint32 i, const uint32 j, const uint32 k, const int c )
{
	return MSign( q, [&]( const auto& al )
	{
		const auto a = al.LV( p, i );
		return V3Comp( V3Cross( V3Sub( al.LV( p, j ), a ), V3Sub( al.LV( p, k ), a ) ), c );
	} );
}

// 1 collinear, 0 not, MTD_FAIL.
static int LCollinear( mtdQuery_t& q, const int p, const uint32 i, const uint32 j, const uint32 k )
{
	for( int c = 0; c < 3; c++ )
	{
		const int s = LCrossComp( q, p, i, j, k, c );
		if( s == MTD_FAIL )
		{
			return MTD_FAIL;
		}
		if( s != 0 )
		{
			return 0;
		}
	}
	return 1;
}

static int LOrient3( mtdQuery_t& q, const int p, const uint32 i, const uint32 j, const uint32 k, const uint32 m )
{
	return MSign( q, [&]( const auto& al )
	{
		const auto a = al.LV( p, i );
		return V3Dot( V3Cross( V3Sub( al.LV( p, j ), a ), V3Sub( al.LV( p, k ), a ) ), V3Sub( al.LV( p, m ), a ) );
	} );
}

// In-plane side of m against directed line a->b, measured along the raw triple normal.
static int LSide( mtdQuery_t& q, const int p, const uint32 a, const uint32 b, const uint32 m, const uint32* tri )
{
	return MSign( q, [&]( const auto& al )
	{
		const auto t0 = al.LV( p, tri[0] );
		const auto n = V3Cross( V3Sub( al.LV( p, tri[1] ), t0 ), V3Sub( al.LV( p, tri[2] ), t0 ) );
		const auto va = al.LV( p, a );
		return V3Dot( V3Cross( V3Sub( al.LV( p, b ), va ), V3Sub( al.LV( p, m ), va ) ), n );
	} );
}

// Lowest-ID noncollinear triple of the vertices in mask, lexicographic. 1 found, 0 none, MTD_FAIL.
static int LowestTriple( mtdQuery_t& q, const int p, const uint64 mask, uint32* tri )
{
	for( uint32 i = 0; i < 64U; i++ )
	{
		if( ( mask & ( 1ULL << i ) ) == 0ULL )
		{
			continue;
		}
		for( uint32 j = i + 1U; j < 64U; j++ )
		{
			if( ( mask & ( 1ULL << j ) ) == 0ULL )
			{
				continue;
			}
			for( uint32 k = j + 1U; k < 64U; k++ )
			{
				if( ( mask & ( 1ULL << k ) ) == 0ULL )
				{
					continue;
				}
				const int c = LCollinear( q, p, i, j, k );
				if( c == MTD_FAIL )
				{
					return MTD_FAIL;
				}
				if( c == 0 )
				{
					tri[0] = i;
					tri[1] = j;
					tri[2] = k;
					return 1;
				}
			}
		}
	}
	return 0;
}

static uint64 LoopMask( const sxHull_t& h, const uint32 f, bool& ok )
{
	uint64 mask = 0;
	ok = true;
	const uint32 first = h.faceFirst[f];
	const uint32 cnt = h.faceCount[f];
	for( uint32 t = 0; t < cnt; t++ )
	{
		const uint32 v = h.faceVerts[first + t];
		const uint64 bit = 1ULL << ( v & 63U );
		if( v >= h.numVerts || ( mask & bit ) != 0ULL )
		{
			ok = false;
		}
		mask |= bit;
	}
	return mask;
}

static bool LoopAdjacent( const sxHull_t& h, const uint32 f, const uint32 a, const uint32 b )
{
	const uint32 first = h.faceFirst[f];
	const uint32 cnt = h.faceCount[f];
	for( uint32 t = 0; t < cnt; t++ )
	{
		const uint32 x = h.faceVerts[first + t];
		const uint32 y = h.faceVerts[first + ( ( t + 1U ) % cnt )];
		if( ( x == a && y == b ) || ( x == b && y == a ) )
		{
			return true;
		}
	}
	return false;
}

static void SetFace( sxMtdFace_t& f, const uint64 mask, const uint32 key, const uint32* tri, const uint32 flags )
{
	f.vertexMask = mask;
	f.orderKey = key;
	f.verts[0] = static_cast<uint8>( tri[0] );
	f.verts[1] = static_cast<uint8>( tri[1] );
	f.verts[2] = static_cast<uint8>( tri[2] );
	f.flags = static_cast<uint8>( flags );
}

static void SetEdge( sxMtdEdge_t& e, const uint32 a, const uint32 b, const uint32 f0, const uint32 f1, const uint32 w0, const uint32 w1 )
{
	e.verts[0] = static_cast<uint8>( ( a < b ) ? a : b );
	e.verts[1] = static_cast<uint8>( ( a < b ) ? b : a );
	e.faces[0] = static_cast<uint8>( f0 );
	e.faces[1] = static_cast<uint8>( f1 );
	e.wings[0] = static_cast<uint8>( w0 );
	e.wings[1] = static_cast<uint8>( w1 );
	e.pad[0] = 0;
	e.pad[1] = 0;
}

static void SortEdges( sxMtdEdge_t* edges, const uint32 n )
{
	for( uint32 i = 1; i < n; i++ )
	{
		const sxMtdEdge_t e = edges[i];
		const uint32 key = ( static_cast<uint32>( e.verts[0] ) << 8 ) | e.verts[1];
		uint32 j = i;
		while( j > 0U && ( ( static_cast<uint32>( edges[j - 1U].verts[0] ) << 8 ) | edges[j - 1U].verts[1] ) > key )
		{
			edges[j] = edges[j - 1U];
			j--;
		}
		edges[j] = e;
	}
}

static void SortFaces( sxMtdFace_t* faces, const uint32 n )
{
	for( uint32 i = 1; i < n; i++ )
	{
		const sxMtdFace_t f = faces[i];
		uint32 j = i;
		while( j > 0U && faces[j - 1U].orderKey > f.orderKey )
		{
			faces[j] = faces[j - 1U];
			j--;
		}
		faces[j] = f;
	}
}

// Fast certification of the authored solid topology. 1 certified, 0 not certified, MTD_FAIL.
static int TopoSolidFast( mtdQuery_t& q, const int p )
{
	const sxHull_t& h = *q.hull[p];
	sxMtdFace_t* faces = q.ws->faces[p];
	sxMtdEdge_t* edges = q.ws->edges[p];
	const uint32 nV = h.numVerts;
	const uint32 nF = h.numFaces;
	const uint32 nE = h.numEdges;
	if( nF < 4U || nF > SX_MAX_HULL_FACES || nE < 6U || nE > SX_MAX_HULL_EDGES )
	{
		return 0;
	}
	for( uint32 f = 0; f < nF; f++ )
	{
		const uint32 first = h.faceFirst[f];
		const uint32 cnt = h.faceCount[f];
		bool ok;
		const uint64 loopMask = LoopMask( h, f, ok );
		if( cnt < 3U || !ok )
		{
			return 0;
		}
		uint32 tri[3];
		const int found = LowestTriple( q, p, loopMask, tri );
		if( found != 1 )
		{
			return found;
		}
		int outSide = 0;
		for( uint32 m = 0; m < nV; m++ )
		{
			if( m == tri[0] || m == tri[1] || m == tri[2] )
			{
				continue;
			}
			const int s = LOrient3( q, p, tri[0], tri[1], tri[2], m );
			if( s == MTD_FAIL )
			{
				return MTD_FAIL;
			}
			if( ( loopMask & ( 1ULL << m ) ) != 0ULL )
			{
				if( s != 0 )
				{
					return 0;
				}
			}
			else
			{
				if( s == 0 || ( outSide != 0 && s != outSide ) )
				{
					return 0;
				}
				outSide = s;
			}
		}
		if( outSide == 0 )
		{
			return 0;
		}
		// strict convex single traversal: every loop edge keeps all other loop vertices strictly on one side
		int turn = 0;
		for( uint32 t = 0; t < cnt; t++ )
		{
			const uint32 a = h.faceVerts[first + t];
			const uint32 b = h.faceVerts[first + ( ( t + 1U ) % cnt )];
			for( uint32 u = 0; u < cnt; u++ )
			{
				const uint32 m = h.faceVerts[first + u];
				if( m == a || m == b )
				{
					continue;
				}
				const int s = LSide( q, p, a, b, m, tri );
				if( s == MTD_FAIL )
				{
					return MTD_FAIL;
				}
				if( s == 0 || ( turn != 0 && s != turn ) )
				{
					return 0;
				}
				turn = s;
			}
		}
		SetFace( faces[f], loopMask, f, tri, ( outSide > 0 ) ? 1U : 0U );
	}
	for( uint32 e = 0; e < nE; e++ )
	{
		const uint32 v0 = h.edgeVerts[e][0];
		const uint32 v1 = h.edgeVerts[e][1];
		const uint32 f0 = h.edgeFaces[e][0];
		const uint32 f1 = h.edgeFaces[e][1];
		if( v0 >= v1 || v1 >= nV || f0 >= f1 || f1 >= nF )
		{
			return 0;
		}
		if( !LoopAdjacent( h, f0, v0, v1 ) || !LoopAdjacent( h, f1, v0, v1 ) )
		{
			return 0;
		}
		const uint64 line = ( 1ULL << v0 ) | ( 1ULL << v1 );
		const uint32 w0 = MLowBit( faces[f0].vertexMask & ~line );
		const uint32 w1 = MLowBit( faces[f1].vertexMask & ~line );
		if( w0 >= 64U || w1 >= 64U )
		{
			return 0;
		}
		SetEdge( edges[e], v0, v1, f0, f1, w0, w1 );
	}
	SortEdges( edges, nE );
	for( uint32 e = 1; e < nE; e++ )
	{
		if( edges[e].verts[0] == edges[e - 1U].verts[0] && edges[e].verts[1] == edges[e - 1U].verts[1] )
		{
			return 0;
		}
	}
	q.ws->numFaces[p] = static_cast<uint16>( nF );
	q.ws->numEdges[p] = static_cast<uint16>( nE );
	return 1;
}

// Extreme collinear vertices of mask along its first varying local coordinate in X,Y,Z order.
static bool LineExtremes( const sxHull_t& h, const uint64 mask, uint32& outLo, uint32& outHi )
{
	const float* coord[3] = { h.x, h.y, h.z };
	for( int c = 0; c < 3; c++ )
	{
		uint32 iMin = 64U;
		uint32 iMax = 64U;
		int64 kMin = 0;
		int64 kMax = 0;
		for( uint32 i = 0; i < h.numVerts; i++ )
		{
			if( ( mask & ( 1ULL << i ) ) == 0ULL )
			{
				continue;
			}
			const int64 k = MFloatKey( coord[c][i] );
			if( iMin == 64U || k < kMin )
			{
				iMin = i;
				kMin = k;
			}
			if( iMax == 64U || k > kMax )
			{
				iMax = i;
				kMax = k;
			}
		}
		if( iMin != 64U && kMin != kMax )
		{
			outLo = iMin;
			outHi = iMax;
			return true;
		}
	}
	return false;
}

// Bounded local reconstruction of the physical facets and maximal edges of a solid.
static bool TopoSolidCold( mtdQuery_t& q, const int p )
{
	const sxHull_t& h = *q.hull[p];
	sxMtdFace_t* faces = q.ws->faces[p];
	sxMtdEdge_t* edges = q.ws->edges[p];
	const uint32 nV = h.numVerts;
	uint32 nPF = 0;
	for( uint32 i = 0; i < nV; i++ )
	{
		for( uint32 j = i + 1U; j < nV; j++ )
		{
			for( uint32 k = j + 1U; k < nV; k++ )
			{
				const uint64 tri = ( 1ULL << i ) | ( 1ULL << j ) | ( 1ULL << k );
				bool known = false;
				for( uint32 f = 0; f < nPF; f++ )
				{
					if( ( faces[f].vertexMask & tri ) == tri )
					{
						known = true;
						break;
					}
				}
				if( known )
				{
					continue;
				}
				const int col = LCollinear( q, p, i, j, k );
				if( col == MTD_FAIL )
				{
					return false;
				}
				if( col == 1 )
				{
					continue;
				}
				bool pos = false;
				bool neg = false;
				uint64 mask = tri;
				for( uint32 m = 0; m < nV && !( pos && neg ); m++ )
				{
					if( m == i || m == j || m == k )
					{
						continue;
					}
					const int s = LOrient3( q, p, i, j, k, m );
					if( s == MTD_FAIL )
					{
						return false;
					}
					if( s > 0 )
					{
						pos = true;
					}
					else if( s < 0 )
					{
						neg = true;
					}
					else
					{
						mask |= 1ULL << m;
					}
				}
				if( pos && neg )
				{
					continue;
				}
				if( !pos && !neg )
				{
					MFailGeometry( q );
					return false;
				}
				if( nPF >= SX_MAX_HULL_FACES )
				{
					MExhaust( q );
					return false;
				}
				const uint32 t3[3] = { i, j, k };
				SetFace( faces[nPF], mask, MTD_GENERATED_KEY | ( i << 12 ) | ( j << 6 ) | k, t3, pos ? 1U : 0U );
				nPF++;
			}
		}
	}
	// a physical face containing an entire original noncollinear loop takes the lowest such face ID
	for( uint32 f = 0; f < h.numFaces; f++ )
	{
		bool ok;
		const uint64 loopMask = LoopMask( h, f, ok );
		if( !ok )
		{
			continue;
		}
		uint32 tri[3];
		const int found = LowestTriple( q, p, loopMask, tri );
		if( found == MTD_FAIL )
		{
			return false;
		}
		if( found == 0 )
		{
			continue;
		}
		for( uint32 g = 0; g < nPF; g++ )
		{
			if( ( loopMask & ~faces[g].vertexMask ) == 0ULL )
			{
				if( faces[g].orderKey >= MTD_GENERATED_KEY )
				{
					faces[g].orderKey = f;
				}
				break;
			}
		}
	}
	SortFaces( faces, nPF );
	uint32 nE = 0;
	for( uint32 a = 0; a < nPF; a++ )
	{
		for( uint32 b = a + 1U; b < nPF; b++ )
		{
			const uint64 common = faces[a].vertexMask & faces[b].vertexMask;
			if( MPopCount( common ) < 2U )
			{
				continue;
			}
			uint32 lo = 0;
			uint32 hi = 0;
			if( !LineExtremes( h, common, lo, hi ) )
			{
				MFailGeometry( q );
				return false;
			}
			const uint32 wa = MLowBit( faces[a].vertexMask & ~common );
			const uint32 wb = MLowBit( faces[b].vertexMask & ~common );
			if( wa >= 64U || wb >= 64U )
			{
				MFailGeometry( q );
				return false;
			}
			if( nE >= SX_MAX_HULL_EDGES )
			{
				MExhaust( q );
				return false;
			}
			SetEdge( edges[nE], lo, hi, a, b, wa, wb );
			nE++;
		}
	}
	SortEdges( edges, nE );
	q.ws->numFaces[p] = static_cast<uint16>( nPF );
	q.ws->numEdges[p] = static_cast<uint16>( nE );
	return true;
}

// Flat: single face; maximal boundary edges merge collinear intermediates; wing slot 1 is absent (255).
static bool TopoFlat( mtdQuery_t& q, const int p )
{
	const sxHull_t& h = *q.hull[p];
	sxMtdFace_t* faces = q.ws->faces[p];
	sxMtdEdge_t* edges = q.ws->edges[p];
	const uint32 n = h.numVerts;
	if( n < 3U || h.numFaces != 1U || h.faceCount[0] != n )
	{
		MFailGeometry( q );
		return false;
	}
	bool ok;
	const uint64 mask = LoopMask( h, 0U, ok );
	if( !ok )
	{
		MFailGeometry( q );
		return false;
	}
	uint32 tri[3];
	const int found = LowestTriple( q, p, mask, tri );
	if( found != 1 )
	{
		if( found == 0 )
		{
			MFailGeometry( q );
		}
		return false;
	}
	const int o = LCrossComp( q, p, tri[0], tri[1], tri[2], 2 );
	if( o == MTD_FAIL )
	{
		return false;
	}
	SetFace( faces[0], mask, 0U, tri, ( o < 0 ) ? 1U : 0U );

	const uint32 first = h.faceFirst[0];
	uint32 corners[SX_MAX_HULL_VERTS];
	uint32 nc = 0;
	for( uint32 t = 0; t < n; t++ )
	{
		const uint32 a = h.faceVerts[first + ( ( t + n - 1U ) % n )];
		const uint32 b = h.faceVerts[first + t];
		const uint32 c = h.faceVerts[first + ( ( t + 1U ) % n )];
		const int s = LCrossComp( q, p, a, b, c, 2 );
		if( s == MTD_FAIL )
		{
			return false;
		}
		if( s != 0 )
		{
			corners[nc++] = b;
		}
	}
	if( nc < 3U )
	{
		MFailGeometry( q );
		return false;
	}
	for( uint32 s = 0; s < nc; s++ )
	{
		const uint32 a = corners[s];
		const uint32 b = corners[( s + 1U ) % nc];
		const uint32 lo = ( a < b ) ? a : b;
		const uint32 hi = ( a < b ) ? b : a;
		uint32 wing = 64U;
		for( uint32 m = 0; m < n && wing == 64U; m++ )
		{
			if( m == lo || m == hi )
			{
				continue;
			}
			const int side = LCrossComp( q, p, lo, hi, m, 2 );
			if( side == MTD_FAIL )
			{
				return false;
			}
			if( side != 0 )
			{
				wing = m;
			}
		}
		if( wing == 64U )
		{
			MFailGeometry( q );
			return false;
		}
		SetEdge( edges[s], lo, hi, 0U, SX_MTD_NO_FACE, wing, SX_MTD_NO_FACE );
	}
	SortEdges( edges, nc );
	q.ws->numFaces[p] = 1U;
	q.ws->numEdges[p] = static_cast<uint16>( nc );
	return true;
}

static bool BuildTopology( mtdQuery_t& q, const int p )
{
	const sxHull_t& h = *q.hull[p];
	if( h.kind == SX_HULL_FLAT )
	{
		return TopoFlat( q, p );
	}
	const int fast = TopoSolidFast( q, p );
	if( fast == 1 )
	{
		return true;
	}
	if( fast == MTD_FAIL || q.fail )
	{
		return false;
	}
	if( p == 0 )
	{
		q.diag.reconstructionsA = 1U;
	}
	else
	{
		q.diag.reconstructionsB = 1U;
	}
	return TopoSolidCold( q, p );
}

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
