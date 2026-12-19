/*
===========================================================================

SinkX Deterministic Physics Engine
Overlap depth / MTD: outward binary64 interval arithmetic, fixed-limb
exact dyadic arithmetic, and physical topology builders (M1-D2 §4.1).

===========================================================================
*/

#include "SinkX_mtd_local.h"

#include <string.h>

namespace sxMtd
{

// Exact binary32 -> binary64 widening that does not depend on DAZ for subnormal inputs.
double MFloatBitsToDouble( const uint32 b )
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

uint32 MLowBit( const uint64 m )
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

uint32 MBitLen64( uint64 v )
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

mtdIv_t operator+( const mtdIv_t& a, const mtdIv_t& b )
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

mtdIv_t operator-( const mtdIv_t& a )
{
	return IvMake( -a.hi, -a.lo );
}

mtdIv_t operator-( const mtdIv_t& a, const mtdIv_t& b )
{
	return a + ( -b );
}

mtdIv_t operator*( const mtdIv_t& a, const mtdIv_t& b )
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

int IvSign( const mtdIv_t& v )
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

void MExhaust( mtdQuery_t& q )
{
	q.fail = true;
	q.diag.exhausted = 1U;
}

void MFailGeometry( mtdQuery_t& q )
{
	q.fail = true;
}

bool MOpTick( mtdQuery_t& q )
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

void DyCopy( sxMtdDyadic_t& d, const sxMtdDyadic_t& a )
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

bool DySetDouble( sxMtdDyadic_t& d, const double v )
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

bool DySetFloat( sxMtdDyadic_t& d, const float v )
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

bool DyAdd( mtdQuery_t& q, sxMtdDyadic_t& d, const sxMtdDyadic_t& a, const sxMtdDyadic_t& b, const bool flipB )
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

bool DyMul( mtdQuery_t& q, sxMtdDyadic_t& d, const sxMtdDyadic_t& a, const sxMtdDyadic_t& b )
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

int ExAlloc( mtdQuery_t* q )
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

mtdEx_t ExBinary( const mtdEx_t& a, const mtdEx_t& b, const int op )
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

mtdEx_t operator+( const mtdEx_t& a, const mtdEx_t& b )
{
	return ExBinary( a, b, 0 );
}

mtdEx_t operator-( const mtdEx_t& a, const mtdEx_t& b )
{
	return ExBinary( a, b, 1 );
}

mtdEx_t operator*( const mtdEx_t& a, const mtdEx_t& b )
{
	return ExBinary( a, b, 2 );
}

mtdEx_t operator-( const mtdEx_t& a )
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

int ExSign( const mtdEx_t& e )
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

bool BuildTopology( mtdQuery_t& q, const int p )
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

} // namespace sxMtd
