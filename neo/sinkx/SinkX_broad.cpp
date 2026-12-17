/*
===========================================================================

SinkX Deterministic Physics Engine
Hierarchical ordered index sets, conservative outward fat bounds,
and binary AVL dynamic broad-phase tree (M1-C).

===========================================================================
*/

#include "SinkX_broad.h"

#include <float.h>
#include <string.h>

#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace
{
inline uint32 FloatToBits( const float f )
{
	uint32 bits = 0U;
	memcpy( &bits, &f, sizeof( bits ) );
	return bits;
}

inline float BitsToFloat( const uint32 bits )
{
	float f = 0.0f;
	memcpy( &f, &bits, sizeof( f ) );
	return f;
}

inline uint64 DoubleToBits( const double d )
{
	uint64 bits = 0ULL;
	memcpy( &bits, &d, sizeof( bits ) );
	return bits;
}

inline double BitsToDouble( const uint64 bits )
{
	double d = 0.0;
	memcpy( &d, &bits, sizeof( d ) );
	return d;
}

inline bool IsFiniteF32( const float f )
{
	return ( FloatToBits( f ) & 0x7F800000U ) != 0x7F800000U;
}

inline bool IsFiniteF64( const double d )
{
	return ( DoubleToBits( d ) & 0x7FF0000000000000ULL ) != 0x7FF0000000000000ULL;
}

inline float CanonicalZeroF32( const float f )
{
	const uint32 bits = FloatToBits( f );
	if( ( bits & 0x7F800000U ) == 0U )
	{
		return 0.0f;
	}
	return f;
}

inline double ApplyDazF64( const double d )
{
	const uint64 bits = DoubleToBits( d );
	if( ( bits & 0x7FF0000000000000ULL ) == 0ULL )
	{
		return 0.0;
	}
	return d;
}

inline uint32 Ctz64( const uint64 x )
{
#ifdef _MSC_VER
	unsigned long idx = 0UL;
	_BitScanForward64( &idx, x );
	return (uint32)idx;
#else
	return (uint32)__builtin_ctzll( x );
#endif
}

inline void SatInc( uint64& counter )
{
	if( counter < UINT64_MAX )
	{
		++counter;
	}
}

inline void SatAdd( uint64& dst, const uint64 delta )
{
	if( delta >= ( UINT64_MAX - dst ) )
	{
		dst = UINT64_MAX;
	}
	else
	{
		dst += delta;
	}
}

// ============================================================================
// Outward Binary64 Arithmetic under SX_MXCSR_PHYSICS (DAZ + FTZ + RN)
// ============================================================================

// Under DAZ/FTZ, binary64 subnormals flush to zero, so adjacent steps across zero
// jump directly between 0.0 and +-DBL_MIN (0x0010000000000000 / 0x8010000000000000).
inline double NextUpF64( const double v )
{
	if( !IsFiniteF64( v ) )
	{
		return v;
	}
	const double dv = ApplyDazF64( v );
	if( dv == 0.0 )
	{
		return BitsToDouble( 0x0010000000000000ULL );
	}
	const uint64 bits = DoubleToBits( dv );
	if( bits == 0x8010000000000000ULL )
	{
		return 0.0;
	}
	if( dv > 0.0 )
	{
		return BitsToDouble( bits + 1ULL );
	}
	return BitsToDouble( bits - 1ULL );
}

inline double NextDownF64( const double v )
{
	if( !IsFiniteF64( v ) )
	{
		return v;
	}
	const double dv = ApplyDazF64( v );
	if( dv == 0.0 )
	{
		return BitsToDouble( 0x8010000000000000ULL );
	}
	const uint64 bits = DoubleToBits( dv );
	if( bits == 0x0010000000000000ULL )
	{
		return 0.0;
	}
	if( dv < 0.0 )
	{
		return BitsToDouble( bits + 1ULL );
	}
	return BitsToDouble( bits - 1ULL );
}

inline double AddUpD( const double aIn, const double bIn )
{
	const double a = ApplyDazF64( aIn );
	const double b = ApplyDazF64( bIn );
	if( !IsFiniteF64( a ) || !IsFiniteF64( b ) )
	{
		return a + b;
	}
	const double s = a + b;
	if( !IsFiniteF64( s ) )
	{
		return s;
	}
	if( s == 0.0 )
	{
		if( a == -b )
		{
			return 0.0;
		}
		return ( a > -b ) ? BitsToDouble( 0x0010000000000000ULL ) : 0.0;
	}
	// Knuth TwoSum: exact residual e = (a + b) - s under RN64 with contraction off.
	const double bb = s - a;
	const double e = ( a - ( s - bb ) ) + ( b - bb );
	return ( e > 0.0 ) ? NextUpF64( s ) : s;
}

inline double AddDownD( const double aIn, const double bIn )
{
	const double a = ApplyDazF64( aIn );
	const double b = ApplyDazF64( bIn );
	if( !IsFiniteF64( a ) || !IsFiniteF64( b ) )
	{
		return a + b;
	}
	const double s = a + b;
	if( !IsFiniteF64( s ) )
	{
		return s;
	}
	if( s == 0.0 )
	{
		if( a == -b )
		{
			return 0.0;
		}
		return ( a < -b ) ? BitsToDouble( 0x8010000000000000ULL ) : 0.0;
	}
	const double bb = s - a;
	const double e = ( a - ( s - bb ) ) + ( b - bb );
	return ( e < 0.0 ) ? NextDownF64( s ) : s;
}

inline double SubUpD( const double a, const double b )
{
	return AddUpD( a, -b );
}

inline double SubDownD( const double a, const double b )
{
	return AddDownD( a, -b );
}

inline void TwoProdBoundsD( const double aIn, const double bIn, double& outLo, double& outHi )
{
	const double a = ApplyDazF64( aIn );
	const double b = ApplyDazF64( bIn );
	if( !IsFiniteF64( a ) || !IsFiniteF64( b ) )
	{
		const double p = a * b;
		outLo = p;
		outHi = p;
		return;
	}
	if( ( a == 0.0 ) || ( b == 0.0 ) )
	{
		outLo = 0.0;
		outHi = 0.0;
		return;
	}

	const double p = a * b;
	if( !IsFiniteF64( p ) )
	{
		outLo = p;
		outHi = p;
		return;
	}
	if( p == 0.0 )
	{
		const bool pos = ( ( a > 0.0 ) == ( b > 0.0 ) );
		outLo = pos ? 0.0 : BitsToDouble( 0x8010000000000000ULL );
		outHi = pos ? BitsToDouble( 0x0010000000000000ULL ) : 0.0;
		return;
	}

	const double absA = ( a < 0.0 ) ? -a : a;
	const double absB = ( b < 0.0 ) ? -b : b;
	if( ( absA >= 1e140 ) || ( absB >= 1e140 ) || ( absA <= 1e-140 ) || ( absB <= 1e-140 ) )
	{
		outLo = NextDownF64( p );
		outHi = NextUpF64( p );
		return;
	}

	// Veltkamp-Dekker exact split (2^27 + 1) with -ffp-contract=off.
	static constexpr double SPLIT = 134217729.0;
	const double ca = SPLIT * a;
	const double ah = ca - ( ca - a );
	const double al = a - ah;

	const double cb = SPLIT * b;
	const double bh = cb - ( cb - b );
	const double bl = b - bh;

	const double e = ( ( ( ah * bh - p ) + ( ah * bl ) ) + ( al * bh ) ) + ( al * bl );
	outLo = ( e < 0.0 ) ? NextDownF64( p ) : p;
	outHi = ( e > 0.0 ) ? NextUpF64( p ) : p;
}

inline double MulUpD( const double a, const double b )
{
	double lo = 0.0;
	double hi = 0.0;
	TwoProdBoundsD( a, b, lo, hi );
	return hi;
}

inline double MulDownD( const double a, const double b )
{
	double lo = 0.0;
	double hi = 0.0;
	TwoProdBoundsD( a, b, lo, hi );
	return lo;
}

inline double SqrtUpD( const double x )
{
	if( !IsFiniteF64( x ) || ( x < 0.0 ) )
	{
		return BitsToDouble( SX_QNAN_F64_BITS );
	}
	if( x == 0.0 )
	{
		return 0.0;
	}
	const double r = SX_SqrtD( x );
	if( !IsFiniteF64( r ) )
	{
		return r;
	}
	if( MulDownD( r, r ) < x )
	{
		return NextUpF64( r );
	}
	return r;
}

struct sxIntervalD_t
{
	double	lo;
	double	hi;
};

inline sxIntervalD_t IntervalAdd( const sxIntervalD_t& a, const sxIntervalD_t& b )
{
	sxIntervalD_t r;
	r.lo = AddDownD( a.lo, b.lo );
	r.hi = AddUpD( a.hi, b.hi );
	return r;
}

inline sxIntervalD_t IntervalSub( const sxIntervalD_t& a, const sxIntervalD_t& b )
{
	sxIntervalD_t r;
	r.lo = SubDownD( a.lo, b.hi );
	r.hi = SubUpD( a.hi, b.lo );
	return r;
}

inline sxIntervalD_t IntervalMul( const sxIntervalD_t& a, const sxIntervalD_t& b )
{
	double l0, h0, l1, h1, l2, h2, l3, h3;
	TwoProdBoundsD( a.lo, b.lo, l0, h0 );
	TwoProdBoundsD( a.lo, b.hi, l1, h1 );
	TwoProdBoundsD( a.hi, b.lo, l2, h2 );
	TwoProdBoundsD( a.hi, b.hi, l3, h3 );

	double mn = ( l0 < l1 ) ? l0 : l1;
	if( l2 < mn ) { mn = l2; }
	if( l3 < mn ) { mn = l3; }

	double mx = ( h0 > h1 ) ? h0 : h1;
	if( h2 > mx ) { mx = h2; }
	if( h3 > mx ) { mx = h3; }

	sxIntervalD_t r;
	r.lo = mn;
	r.hi = mx;
	return r;
}

struct sxIntervalMat3D_t
{
	sxIntervalD_t	m[3][3];	// m[basisAxis][worldComponent], matching idMat3::operator*(idVec3)
};

inline bool BuildQuatIntervalMat3( const idQuat& q, sxIntervalMat3D_t& out )
{
	if( !IsFiniteF32( q.x ) || !IsFiniteF32( q.y ) || !IsFiniteF32( q.z ) || !IsFiniteF32( q.w ) )
	{
		return false;
	}
	const double x = (double)q.x;
	const double y = (double)q.y;
	const double z = (double)q.z;
	const double w = (double)q.w;

	const double x2 = x + x;
	const double y2 = y + y;
	const double z2 = z + z;

	sxIntervalD_t xx, xy, xz, yy, yz, zz, wx, wy, wz;
	TwoProdBoundsD( x, x2, xx.lo, xx.hi );
	TwoProdBoundsD( x, y2, xy.lo, xy.hi );
	TwoProdBoundsD( x, z2, xz.lo, xz.hi );
	TwoProdBoundsD( y, y2, yy.lo, yy.hi );
	TwoProdBoundsD( y, z2, yz.lo, yz.hi );
	TwoProdBoundsD( z, z2, zz.lo, zz.hi );
	TwoProdBoundsD( w, x2, wx.lo, wx.hi );
	TwoProdBoundsD( w, y2, wy.lo, wy.hi );
	TwoProdBoundsD( w, z2, wz.lo, wz.hi );

	const sxIntervalD_t one = { 1.0, 1.0 };

	// Exact idQuat::ToMat3 basis image equations (idlib/math/Quat.cpp:99-110).
	out.m[0][0] = IntervalSub( one, IntervalAdd( yy, zz ) );
	out.m[0][1] = IntervalSub( xy, wz );
	out.m[0][2] = IntervalAdd( xz, wy );

	out.m[1][0] = IntervalAdd( xy, wz );
	out.m[1][1] = IntervalSub( one, IntervalAdd( xx, zz ) );
	out.m[1][2] = IntervalSub( yz, wx );

	out.m[2][0] = IntervalSub( xz, wy );
	out.m[2][1] = IntervalAdd( yz, wx );
	out.m[2][2] = IntervalSub( one, IntervalAdd( xx, yy ) );

	for( int i = 0; i < 3; ++i )
	{
		for( int j = 0; j < 3; ++j )
		{
			if( !IsFiniteF64( out.m[i][j].lo ) || !IsFiniteF64( out.m[i][j].hi ) )
			{
				return false;
			}
		}
	}
	return true;
}

inline void TransformIntervalVec3(
	const sxIntervalD_t in[3],
	const idVec3& origin,
	const sxIntervalMat3D_t& mat,
	sxIntervalD_t out[3] )
{
	for( int k = 0; k < 3; ++k )
	{
		sxIntervalD_t acc = { (double)origin[k], (double)origin[k] };
		for( int j = 0; j < 3; ++j )
		{
			acc = IntervalAdd( acc, IntervalMul( in[j], mat.m[j][k] ) );
		}
		out[k] = acc;
	}
}

// Binary64 surface area in exact M1-C §4.1 order: 2 * ((x*y + y*z) + z*x).
inline double TreeBoxAreaD( const sxBounds_t& b )
{
	const double x = (double)b[1].x - (double)b[0].x;
	const double y = (double)b[1].y - (double)b[0].y;
	const double z = (double)b[1].z - (double)b[0].z;
	const double xy = x * y;
	const double yz = y * z;
	const double zx = z * x;
	const double sum = ( xy + yz ) + zx;
	return 2.0 * sum;
}

inline sxBounds_t CanonicalizeBounds( const sxBounds_t& b )
{
	sxBounds_t out;
	out[0].x = CanonicalZeroF32( b[0].x );
	out[0].y = CanonicalZeroF32( b[0].y );
	out[0].z = CanonicalZeroF32( b[0].z );
	out[1].x = CanonicalZeroF32( b[1].x );
	out[1].y = CanonicalZeroF32( b[1].y );
	out[1].z = CanonicalZeroF32( b[1].z );
	return out;
}

inline bool RayBoundsIntersectCoreD(
	const sxBounds_t& box,
	const idVec3& origin,
	const idVec3& dir,
	const double tauMax,
	double& outEnter )
{
	double enter = 0.0;
	double exit = tauMax;

	for( int axis = 0; axis < 3; ++axis )
	{
		const double o = (double)origin[axis];
		const double d = (double)dir[axis];
		const double lo = (double)box[0][axis];
		const double hi = (double)box[1][axis];

		if( d == 0.0 )
		{
			if( ( o < lo ) || ( o > hi ) )
			{
				return false;
			}
		}
		else
		{
			const double t0 = ( lo - o ) / d;
			const double t1 = ( hi - o ) / d;
			const double tMin = ( t0 <= t1 ) ? t0 : t1;
			const double tMax = ( t0 <= t1 ) ? t1 : t0;

			if( tMin > enter )
			{
				enter = tMin;
			}
			if( tMax < exit )
			{
				exit = tMax;
			}
			if( enter > exit )
			{
				return false;
			}
		}
	}

	outEnter = ( enter == 0.0 ) ? 0.0 : enter;
	return true;
}

inline bool BoundsExactEqual( const sxBounds_t& a, const sxBounds_t& b )
{
	return ( FloatToBits( a[0].x ) == FloatToBits( b[0].x ) ) &&
		   ( FloatToBits( a[0].y ) == FloatToBits( b[0].y ) ) &&
		   ( FloatToBits( a[0].z ) == FloatToBits( b[0].z ) ) &&
		   ( FloatToBits( a[1].x ) == FloatToBits( b[1].x ) ) &&
		   ( FloatToBits( a[1].y ) == FloatToBits( b[1].y ) ) &&
		   ( FloatToBits( a[1].z ) == FloatToBits( b[1].z ) );
}
} // namespace

// ============================================================================
// Hierarchical 64-bit Ordered Index Set
// ============================================================================

uint32 SX_OrderedSetWordCount( const uint32 capacity )
{
	if( capacity == 0U )
	{
		return 0U;
	}
	uint32 levelWords = ( capacity + 63U ) >> 6;
	uint32 total = levelWords;
	while( levelWords > 1U )
	{
		levelWords = ( levelWords + 63U ) >> 6;
		total += levelWords;
	}
	return total;
}

uint32 SX_OrderedSetStorageBytes( const uint32 capacity )
{
	if( capacity == 0U )
	{
		return (uint32)sizeof( sxOrderedSetHeader_t );
	}
	return (uint32)sizeof( sxOrderedSetHeader_t ) + SX_OrderedSetWordCount( capacity ) * (uint32)sizeof( uint64 );
}

void SX_OrderedSetBind( sxOrderedSet_t& set, const uint32 capacity, uint64* backingWords )
{
	set.count = 0U;
	set.capacity = capacity;
	set.numLevels = 0U;
	set.reserved = 0U;
	for( uint32 i = 0U; i < 4U; ++i )
	{
		set.levelOffset[i] = 0U;
		set.levelWords[i] = 0U;
	}
	set.words = backingWords;

	if( ( capacity == 0U ) || ( backingWords == NULL ) )
	{
		return;
	}

	uint32 w = ( capacity + 63U ) >> 6;
	uint32 offset = 0U;
	uint32 lvl = 0U;
	for( ;; )
	{
		set.levelOffset[lvl] = offset;
		set.levelWords[lvl] = w;
		offset += w;
		++lvl;
		if( ( w <= 1U ) || ( lvl >= 4U ) )
		{
			break;
		}
		w = ( w + 63U ) >> 6;
	}
	set.numLevels = lvl;
}

bool sxOrderedSet_t::Contains( const uint32 idx ) const
{
	if( ( idx >= capacity ) || ( words == NULL ) )
	{
		return false;
	}
	return ( ( words[levelOffset[0] + ( idx >> 6 )] >> ( idx & 63U ) ) & 1ULL ) != 0ULL;
}

bool sxOrderedSet_t::Set( const uint32 idx )
{
	if( ( idx >= capacity ) || ( words == NULL ) )
	{
		return false;
	}
	uint32 wIdx = idx >> 6;
	const uint64 mask = 1ULL << ( idx & 63U );
	uint64* const leafWords = words + levelOffset[0];
	if( ( leafWords[wIdx] & mask ) != 0ULL )
	{
		return false;
	}
	const bool wasZero = ( leafWords[wIdx] == 0ULL );
	leafWords[wIdx] |= mask;
	++count;

	if( wasZero )
	{
		for( uint32 lvl = 1U; lvl < numLevels; ++lvl )
		{
			const uint32 bit = wIdx & 63U;
			wIdx >>= 6;
			uint64* const sumWords = words + levelOffset[lvl];
			const bool parentWasZero = ( sumWords[wIdx] == 0ULL );
			sumWords[wIdx] |= ( 1ULL << bit );
			if( !parentWasZero )
			{
				break;
			}
		}
	}
	return true;
}

bool sxOrderedSet_t::Clear( const uint32 idx )
{
	if( ( idx >= capacity ) || ( words == NULL ) )
	{
		return false;
	}
	uint32 wIdx = idx >> 6;
	const uint64 mask = 1ULL << ( idx & 63U );
	uint64* const leafWords = words + levelOffset[0];
	if( ( leafWords[wIdx] & mask ) == 0ULL )
	{
		return false;
	}
	leafWords[wIdx] &= ~mask;
	--count;

	if( leafWords[wIdx] == 0ULL )
	{
		for( uint32 lvl = 1U; lvl < numLevels; ++lvl )
		{
			const uint32 bit = wIdx & 63U;
			wIdx >>= 6;
			uint64* const sumWords = words + levelOffset[lvl];
			sumWords[wIdx] &= ~( 1ULL << bit );
			if( sumWords[wIdx] != 0ULL )
			{
				break;
			}
		}
	}
	return true;
}

void sxOrderedSet_t::ResetTouchedOnly()
{
	if( ( count == 0U ) || ( words == NULL ) )
	{
		return;
	}

	if( numLevels == 1U )
	{
		words[levelOffset[0]] = 0ULL;
	}
	else if( numLevels == 2U )
	{
		uint64 top = words[levelOffset[1]];
		words[levelOffset[1]] = 0ULL;
		while( top != 0ULL )
		{
			const uint32 b0 = Ctz64( top );
			top &= ( top - 1ULL );
			words[levelOffset[0] + b0] = 0ULL;
		}
	}
	else if( numLevels == 3U )
	{
		uint64 w2 = words[levelOffset[2]];
		words[levelOffset[2]] = 0ULL;
		while( w2 != 0ULL )
		{
			const uint32 b2 = Ctz64( w2 );
			w2 &= ( w2 - 1ULL );
			uint64 w1 = words[levelOffset[1] + b2];
			words[levelOffset[1] + b2] = 0ULL;
			const uint32 base1 = b2 << 6;
			while( w1 != 0ULL )
			{
				const uint32 b1 = Ctz64( w1 );
				w1 &= ( w1 - 1ULL );
				words[levelOffset[0] + base1 + b1] = 0ULL;
			}
		}
	}
	else if( numLevels == 4U )
	{
		uint64 w3 = words[levelOffset[3]];
		words[levelOffset[3]] = 0ULL;
		while( w3 != 0ULL )
		{
			const uint32 b3 = Ctz64( w3 );
			w3 &= ( w3 - 1ULL );
			uint64 w2 = words[levelOffset[2] + b3];
			words[levelOffset[2] + b3] = 0ULL;
			const uint32 base2 = b3 << 6;
			while( w2 != 0ULL )
			{
				const uint32 b2 = Ctz64( w2 );
				w2 &= ( w2 - 1ULL );
				const uint32 idx2 = base2 + b2;
				uint64 w1 = words[levelOffset[1] + idx2];
				words[levelOffset[1] + idx2] = 0ULL;
				const uint32 base1 = idx2 << 6;
				while( w1 != 0ULL )
				{
					const uint32 b1 = Ctz64( w1 );
					w1 &= ( w1 - 1ULL );
					words[levelOffset[0] + base1 + b1] = 0ULL;
				}
			}
		}
	}
	count = 0U;
}

uint32 sxOrderedSet_t::FindFirstAtOrAfter( const uint32 start ) const
{
	if( ( count == 0U ) || ( start >= capacity ) || ( words == NULL ) )
	{
		return SX_ABSENT_INDEX;
	}

	const uint32 w0 = start >> 6;
	const uint64 lowMask = ~0ULL << ( start & 63U );
	const uint64 leafVal = words[levelOffset[0] + w0] & lowMask;
	if( leafVal != 0ULL )
	{
		const uint32 found = ( w0 << 6 ) + Ctz64( leafVal );
		return ( found < capacity ) ? found : SX_ABSENT_INDEX;
	}

	uint32 curWord = w0;
	for( uint32 lvl = 1U; lvl < numLevels; ++lvl )
	{
		const uint32 parentWord = curWord >> 6;
		const uint32 bitInParent = curWord & 63U;
		if( bitInParent < 63U )
		{
			const uint64 rem = words[levelOffset[lvl] + parentWord] & ( ~0ULL << ( bitInParent + 1U ) );
			if( rem != 0ULL )
			{
				uint32 nextChild = ( parentWord << 6 ) + Ctz64( rem );
				for( uint32 d = lvl; d > 0U; --d )
				{
					const uint64 childWord = words[levelOffset[d - 1U] + nextChild];
					nextChild = ( nextChild << 6 ) + Ctz64( childWord );
				}
				return ( nextChild < capacity ) ? nextChild : SX_ABSENT_INDEX;
			}
		}
		curWord = parentWord;
	}

	return SX_ABSENT_INDEX;
}

// ============================================================================
// Conservative Outward Bounds & Motion Allowance (M1-C §4)
// ============================================================================

bool SX_BoundsIsValid( const sxBounds_t& b )
{
	for( int i = 0; i < 3; ++i )
	{
		if( !IsFiniteF32( b[0][i] ) || !IsFiniteF32( b[1][i] ) )
		{
			return false;
		}
		if( b[0][i] > b[1][i] )
		{
			return false;
		}
	}
	return true;
}

bool SX_BoundsOverlapClosed( const sxBounds_t& a, const sxBounds_t& b )
{
	return ( a[1].x >= b[0].x ) && ( a[0].x <= b[1].x ) &&
		   ( a[1].y >= b[0].y ) && ( a[0].y <= b[1].y ) &&
		   ( a[1].z >= b[0].z ) && ( a[0].z <= b[1].z );
}

bool SX_BoundsContainsClosed( const sxBounds_t& outer, const sxBounds_t& inner )
{
	return ( outer[0].x <= inner[0].x ) && ( inner[1].x <= outer[1].x ) &&
		   ( outer[0].y <= inner[0].y ) && ( inner[1].y <= outer[1].y ) &&
		   ( outer[0].z <= inner[0].z ) && ( inner[1].z <= outer[1].z );
}

sxBounds_t SX_BoundsUnion( const sxBounds_t& a, const sxBounds_t& b )
{
	sxBounds_t u;
	u[0].x = ( a[0].x < b[0].x ) ? a[0].x : b[0].x;
	u[0].y = ( a[0].y < b[0].y ) ? a[0].y : b[0].y;
	u[0].z = ( a[0].z < b[0].z ) ? a[0].z : b[0].z;
	u[1].x = ( a[1].x > b[1].x ) ? a[1].x : b[1].x;
	u[1].y = ( a[1].y > b[1].y ) ? a[1].y : b[1].y;
	u[1].z = ( a[1].z > b[1].z ) ? a[1].z : b[1].z;
	return CanonicalizeBounds( u );
}

static bool BoundsExpandOutwardCore( const sxBounds_t& inBounds, const double margin, sxBounds_t& outBounds )
{
	if( !SX_BoundsIsValid( inBounds ) || !IsFiniteF64( margin ) || ( margin < 0.0 ) )
	{
		return false;
	}

	sxBounds_t res;
	for( int k = 0; k < 3; ++k )
	{
		const double lo = SubDownD( (double)inBounds[0][k], margin );
		const double hi = AddUpD( (double)inBounds[1][k], margin );
		const float fLo = SX_RoundDownF32( lo );
		const float fHi = SX_RoundUpF32( hi );
		if( !IsFiniteF32( fLo ) || !IsFiniteF32( fHi ) || ( fLo > fHi ) )
		{
			return false;
		}
		res[0][k] = CanonicalZeroF32( fLo );
		res[1][k] = CanonicalZeroF32( fHi );
	}
	outBounds = res;
	return true;
}

bool SX_BoundsExpandOutward( const sxBounds_t& inBounds, const double margin, sxBounds_t& outBounds )
{
	sxFpScope_t fp;
	return BoundsExpandOutwardCore( inBounds, margin, outBounds );
}

bool SX_BoundsTransformOutward( const sxBounds_t& localBounds, const idVec3& origin, const idMat3& axis, sxBounds_t& outBounds )
{
	sxFpScope_t fp;
	if( !SX_BoundsIsValid( localBounds ) )
	{
		return false;
	}
	if( !IsFiniteF32( origin.x ) || !IsFiniteF32( origin.y ) || !IsFiniteF32( origin.z ) )
	{
		return false;
	}
	for( int j = 0; j < 3; ++j )
	{
		if( !IsFiniteF32( axis[j].x ) || !IsFiniteF32( axis[j].y ) || !IsFiniteF32( axis[j].z ) )
		{
			return false;
		}
	}

	sxBounds_t res;
	for( int k = 0; k < 3; ++k )
	{
		double wLo = (double)origin[k];
		double wHi = (double)origin[k];
		for( int j = 0; j < 3; ++j )
		{
			const double m = (double)axis[j][k];
			const double a = (double)localBounds[0][j];
			const double b = (double)localBounds[1][j];
			double termLo = 0.0;
			double termHi = 0.0;
			if( m >= 0.0 )
			{
				termLo = MulDownD( a, m );
				termHi = MulUpD( b, m );
			}
			else
			{
				termLo = MulDownD( b, m );
				termHi = MulUpD( a, m );
			}
			wLo = AddDownD( wLo, termLo );
			wHi = AddUpD( wHi, termHi );
		}
		const float fLo = SX_RoundDownF32( wLo );
		const float fHi = SX_RoundUpF32( wHi );
		if( !IsFiniteF32( fLo ) || !IsFiniteF32( fHi ) || ( fLo > fHi ) )
		{
			return false;
		}
		res[0][k] = CanonicalZeroF32( fLo );
		res[1][k] = CanonicalZeroF32( fHi );
	}
	outBounds = res;
	return true;
}

bool SX_BoundsFromShapeOutward(
	const sxShape_t& shape,
	const sxHull_t* hulls,
	const uint32 hullCap,
	const sxPose_t& shapeToBody,
	const sxPose_t& bodyPose,
	sxBounds_t& outTight )
{
	sxFpScope_t fp;
	if( ( hulls == NULL ) || ( shape.count == 0U ) || ( shape.count > SX_MAX_SHAPE_PIECES ) )
	{
		return false;
	}
	if( !IsFiniteF32( shapeToBody.position.x ) || !IsFiniteF32( shapeToBody.position.y ) || !IsFiniteF32( shapeToBody.position.z ) ||
		!IsFiniteF32( bodyPose.position.x ) || !IsFiniteF32( bodyPose.position.y ) || !IsFiniteF32( bodyPose.position.z ) )
	{
		return false;
	}

	sxIntervalMat3D_t matShapeToBody;
	sxIntervalMat3D_t matBodyToWorld;
	if( !BuildQuatIntervalMat3( shapeToBody.orientation, matShapeToBody ) ||
		!BuildQuatIntervalMat3( bodyPose.orientation, matBodyToWorld ) )
	{
		return false;
	}

	bool anyVert = false;
	double worldLo[3] = { 0.0, 0.0, 0.0 };
	double worldHi[3] = { 0.0, 0.0, 0.0 };

	for( uint32 pIdx = 0U; pIdx < shape.count; ++pIdx )
	{
		const sxPiece_t& piece = shape.pieces[pIdx];
		// Hull IDs are 1-based immutable asset IDs (M1-0 §2).
		if( ( piece.hull == 0U ) || ( piece.hull > hullCap ) )
		{
			return false;
		}
		if( !IsFiniteF32( piece.pieceToShape.position.x ) ||
			!IsFiniteF32( piece.pieceToShape.position.y ) ||
			!IsFiniteF32( piece.pieceToShape.position.z ) )
		{
			return false;
		}

		const sxHull_t& hull = hulls[piece.hull - 1U];
		if( !IsFiniteF32( hull.radius ) || ( hull.radius < 0.0f ) )
		{
			return false;
		}
		const uint32 numVerts = ( hull.kind == SX_HULL_BALL ) ? 1U : (uint32)hull.numVerts;
		if( ( numVerts == 0U ) || ( numVerts > SX_MAX_HULL_VERTS ) )
		{
			return false;
		}

		sxIntervalMat3D_t matPieceToShape;
		if( !BuildQuatIntervalMat3( piece.pieceToShape.orientation, matPieceToShape ) )
		{
			return false;
		}

		const double radius = (double)hull.radius;
		for( uint32 v = 0U; v < numVerts; ++v )
		{
			const float vx = hull.x[v];
			const float vy = hull.y[v];
			const float vz = hull.z[v];
			if( !IsFiniteF32( vx ) || !IsFiniteF32( vy ) || !IsFiniteF32( vz ) )
			{
				return false;
			}

			sxIntervalD_t pPiece[3] =
			{
				{ (double)vx, (double)vx },
				{ (double)vy, (double)vy },
				{ (double)vz, (double)vz }
			};
			sxIntervalD_t pShape[3];
			sxIntervalD_t pBody[3];
			sxIntervalD_t pWorld[3];

			TransformIntervalVec3( pPiece, piece.pieceToShape.position, matPieceToShape, pShape );
			TransformIntervalVec3( pShape, shapeToBody.position, matShapeToBody, pBody );
			TransformIntervalVec3( pBody, bodyPose.position, matBodyToWorld, pWorld );

			for( int k = 0; k < 3; ++k )
			{
				const double lo = SubDownD( pWorld[k].lo, radius );
				const double hi = AddUpD( pWorld[k].hi, radius );
				if( !IsFiniteF64( lo ) || !IsFiniteF64( hi ) )
				{
					return false;
				}
				if( !anyVert )
				{
					worldLo[k] = lo;
					worldHi[k] = hi;
				}
				else
				{
					if( lo < worldLo[k] ) { worldLo[k] = lo; }
					if( hi > worldHi[k] ) { worldHi[k] = hi; }
				}
			}
			anyVert = true;
		}
	}

	if( !anyVert )
	{
		return false;
	}

	sxBounds_t res;
	for( int k = 0; k < 3; ++k )
	{
		const float fLo = SX_RoundDownF32( worldLo[k] );
		const float fHi = SX_RoundUpF32( worldHi[k] );
		if( !IsFiniteF32( fLo ) || !IsFiniteF32( fHi ) || ( fLo > fHi ) )
		{
			return false;
		}
		res[0][k] = CanonicalZeroF32( fLo );
		res[1][k] = CanonicalZeroF32( fHi );
	}
	outTight = res;
	return true;
}

bool SX_ComputeSurfaceSpeedBound( const sxVelocity_t& vel, const float surfaceRadius, double& outSpeed )
{
	sxFpScope_t fp;
	if( !IsFiniteF32( vel.linear.x ) || !IsFiniteF32( vel.linear.y ) || !IsFiniteF32( vel.linear.z ) ||
		!IsFiniteF32( vel.angular.x ) || !IsFiniteF32( vel.angular.y ) || !IsFiniteF32( vel.angular.z ) ||
		!IsFiniteF32( surfaceRadius ) || ( surfaceRadius < 0.0f ) )
	{
		return false;
	}

	const double vx = (double)vel.linear.x;
	const double vy = (double)vel.linear.y;
	const double vz = (double)vel.linear.z;
	const double vSq = AddUpD( AddUpD( MulUpD( vx, vx ), MulUpD( vy, vy ) ), MulUpD( vz, vz ) );
	const double vMag = SqrtUpD( vSq );

	const double wx = (double)vel.angular.x;
	const double wy = (double)vel.angular.y;
	const double wz = (double)vel.angular.z;
	const double wSq = AddUpD( AddUpD( MulUpD( wx, wx ), MulUpD( wy, wy ) ), MulUpD( wz, wz ) );
	const double wMag = SqrtUpD( wSq );

	const double s = AddUpD( vMag, MulUpD( (double)surfaceRadius, wMag ) );
	if( !IsFiniteF64( s ) )
	{
		return false;
	}
	outSpeed = s;
	return true;
}

static bool ComputeFatBoundsCore(
	const sxBounds_t& tightBox,
	const double surfaceSpeed,
	const double forecastTravel,
	const float dt,
	const float contactDrop,
	float& outLookAhead,
	sxBounds_t& outFatBox )
{
	if( !SX_BoundsIsValid( tightBox ) ||
		!IsFiniteF64( surfaceSpeed ) || ( surfaceSpeed < 0.0 ) ||
		!IsFiniteF64( forecastTravel ) || ( forecastTravel < 0.0 ) ||
		!IsFiniteF32( dt ) || ( dt <= 0.0f ) ||
		!IsFiniteF32( contactDrop ) || ( contactDrop < 0.0f ) )
	{
		return false;
	}

	// M1-C §4.4: L = upF( max( clamp( 0.25 * s, 8, 256 ), 2 * s * h, 2 * d ) )
	double clampedTerm = MulUpD( SX_LOOKAHEAD_SEC, surfaceSpeed );
	if( clampedTerm < SX_MIN_LOOKAHEAD )
	{
		clampedTerm = SX_MIN_LOOKAHEAD;
	}
	else if( clampedTerm > SX_MAX_LOOKAHEAD )
	{
		clampedTerm = SX_MAX_LOOKAHEAD;
	}

	const double twoTickTerm = MulUpD( MulUpD( 2.0, surfaceSpeed ), (double)dt );
	const double twoForecastTerm = MulUpD( 2.0, forecastTravel );

	double maxTerm = clampedTerm;
	if( twoTickTerm > maxTerm )
	{
		maxTerm = twoTickTerm;
	}
	if( twoForecastTerm > maxTerm )
	{
		maxTerm = twoForecastTerm;
	}

	const float lookAhead = SX_RoundUpF32( maxTerm );
	if( !IsFiniteF32( lookAhead ) )
	{
		return false;
	}

	// r = contactDrop / 2 (exact exponent shift in binary64).
	const double r = (double)contactDrop * 0.5;
	const double margin = AddUpD( (double)lookAhead, r );
	sxBounds_t fat;
	if( !BoundsExpandOutwardCore( tightBox, margin, fat ) )
	{
		return false;
	}

	outLookAhead = CanonicalZeroF32( lookAhead );
	outFatBox = fat;
	return true;
}

bool SX_ComputeFatBounds(
	const sxBounds_t& tightBox,
	const double surfaceSpeed,
	const double forecastTravel,
	const float dt,
	const float contactDrop,
	float& outLookAhead,
	sxBounds_t& outFatBox )
{
	sxFpScope_t fp;
	return ComputeFatBoundsCore( tightBox, surfaceSpeed, forecastTravel, dt, contactDrop, outLookAhead, outFatBox );
}

sxStatus_t SX_ChargeAcceptedTravel( float& travelSinceInsert, const double acceptedTravel )
{
	sxFpScope_t fp;
	if( !IsFiniteF32( travelSinceInsert ) || ( travelSinceInsert < 0.0f ) ||
		!IsFiniteF64( acceptedTravel ) || ( acceptedTravel < 0.0 ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const double sum = AddUpD( (double)travelSinceInsert, acceptedTravel );
	const float next = SX_RoundUpF32( sum );
	if( !IsFiniteF32( next ) )
	{
		return SX_NUMERICAL_FAILURE;
	}
	travelSinceInsert = CanonicalZeroF32( next );
	return SX_OK;
}

double SX_RayUnboundedMax()
{
	return BitsToDouble( 0x7FF0000000000000ULL );
}

bool SX_RayBoundsIntersectD(
	const sxBounds_t& box,
	const idVec3& origin,
	const idVec3& dir,
	const double tauMax,
	double& outEnter )
{
	sxFpScope_t fp;
	if( !SX_BoundsIsValid( box ) ||
		!IsFiniteF32( origin.x ) || !IsFiniteF32( origin.y ) || !IsFiniteF32( origin.z ) ||
		!IsFiniteF32( dir.x ) || !IsFiniteF32( dir.y ) || !IsFiniteF32( dir.z ) )
	{
		return false;
	}
	const uint64 tauBits = DoubleToBits( tauMax );
	const bool tauPosInf = ( tauBits == 0x7FF0000000000000ULL );
	if( !tauPosInf && ( !IsFiniteF64( tauMax ) || ( tauMax < 0.0 ) ) )
	{
		return false;
	}
	return RayBoundsIntersectCoreD( box, origin, dir, tauMax, outEnter );
}

// ============================================================================
// Binary AVL Dynamic Broad Phase (sxBroadPhase_t)
// ============================================================================

sxBroadPhase_t::sxBroadPhase_t()
	: header{ SX_ABSENT_INDEX, SX_ABSENT_INDEX, 0U, 0U }
	, nodes( NULL )
	, dfsStack( NULL )
	, rayEnters( NULL )
	, bitmapBacking( NULL )
	, partnerSets( NULL )
	, changedProxies{}
	, queryHits{}
	, markedRows{}
	, capacity( 0U )
	, nodeCount( 0U )
	, wordsPerSet( 0U )
	, initialized( false )
	, counters{}
{
}

sxBroadPhase_t::~sxBroadPhase_t()
{
	Shutdown();
}

static constexpr uint64 SX_BROAD_MAX_BITMAP_BYTES = 16ULL * 1024ULL * 1024ULL;

sxStatus_t sxBroadPhase_t::Init( const uint32 bodyCap )
{
	sxFpScope_t fp;

	if( initialized )
	{
		Shutdown();
	}

	// Zero all fields cleanly even if caller poisoned raw struct memory before Init.
	header.root = SX_ABSENT_INDEX;
	header.freeInternal = SX_ABSENT_INDEX;
	header.leafCount = 0U;
	header.reserved = 0U;
	nodes = NULL;
	dfsStack = NULL;
	rayEnters = NULL;
	bitmapBacking = NULL;
	partnerSets = NULL;
	memset( &changedProxies, 0, sizeof( changedProxies ) );
	memset( &queryHits, 0, sizeof( queryHits ) );
	memset( &markedRows, 0, sizeof( markedRows ) );
	capacity = 0U;
	nodeCount = 0U;
	wordsPerSet = 0U;
	initialized = false;
	memset( &counters, 0, sizeof( counters ) );

	if( ( bodyCap == 0U ) || ( bodyCap > ( 1U << SX_HANDLE_INDEX_BITS ) ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const uint64 totalNodes64 = (uint64)bodyCap * 2ULL - 1ULL;
	const uint32 wps = SX_OrderedSetWordCount( bodyCap );
	// 3 persistent batch sets (changedProxies, queryHits, markedRows) + bodyCap row-partner sets.
	const uint64 totalSetCount64 = (uint64)bodyCap + 3ULL;
	const uint64 totalBitmapWords64 = totalSetCount64 * (uint64)wps;

	if( ( totalNodes64 > 0xFFFFFFFFULL ) ||
		( totalBitmapWords64 > ( SX_BROAD_MAX_BITMAP_BYTES / sizeof( uint64 ) ) ) ||
		( totalBitmapWords64 > ( (uint64)SIZE_MAX / sizeof( uint64 ) ) ) )
	{
		return SX_CAPACITY;
	}

	const uint32 totalNodes = (uint32)totalNodes64;

	nodes = static_cast<sxTreeNode_t*>( Mem_ClearedAlloc( (size_t)totalNodes * sizeof( sxTreeNode_t ), TAG_PHYSICS ) );
	dfsStack = static_cast<uint32*>( Mem_ClearedAlloc( (size_t)bodyCap * sizeof( uint32 ), TAG_PHYSICS ) );
	rayEnters = static_cast<double*>( Mem_ClearedAlloc( (size_t)bodyCap * sizeof( double ), TAG_PHYSICS ) );
	bitmapBacking = static_cast<uint64*>( Mem_ClearedAlloc( (size_t)totalBitmapWords64 * sizeof( uint64 ), TAG_PHYSICS ) );
	partnerSets = static_cast<sxOrderedSet_t*>( Mem_ClearedAlloc( (size_t)bodyCap * sizeof( sxOrderedSet_t ), TAG_PHYSICS ) );

	if( ( nodes == NULL ) || ( dfsStack == NULL ) || ( rayEnters == NULL ) ||
		( bitmapBacking == NULL ) || ( partnerSets == NULL ) )
	{
		Shutdown();
		return SX_CAPACITY;
	}

	capacity = bodyCap;
	nodeCount = totalNodes;
	wordsPerSet = wps;

	uint64* cursor = bitmapBacking;
	SX_OrderedSetBind( changedProxies, bodyCap, cursor );
	cursor += wps;
	SX_OrderedSetBind( queryHits, bodyCap, cursor );
	cursor += wps;
	SX_OrderedSetBind( markedRows, bodyCap, cursor );
	cursor += wps;

	for( uint32 i = 0U; i < bodyCap; ++i )
	{
		SX_OrderedSetBind( partnerSets[i], bodyCap, cursor );
		cursor += wps;
	}

	ResetEmptyTree();
	initialized = true;
	return SX_OK;
}

void sxBroadPhase_t::Shutdown()
{
	if( partnerSets != NULL )
	{
		Mem_Free16( partnerSets );
		partnerSets = NULL;
	}
	if( bitmapBacking != NULL )
	{
		Mem_Free16( bitmapBacking );
		bitmapBacking = NULL;
	}
	if( rayEnters != NULL )
	{
		Mem_Free16( rayEnters );
		rayEnters = NULL;
	}
	if( dfsStack != NULL )
	{
		Mem_Free16( dfsStack );
		dfsStack = NULL;
	}
	if( nodes != NULL )
	{
		Mem_Free16( nodes );
		nodes = NULL;
	}

	header.root = SX_ABSENT_INDEX;
	header.freeInternal = SX_ABSENT_INDEX;
	header.leafCount = 0U;
	header.reserved = 0U;
	memset( &changedProxies, 0, sizeof( changedProxies ) );
	memset( &queryHits, 0, sizeof( queryHits ) );
	memset( &markedRows, 0, sizeof( markedRows ) );
	capacity = 0U;
	nodeCount = 0U;
	wordsPerSet = 0U;
	initialized = false;
	memset( &counters, 0, sizeof( counters ) );
}

void sxBroadPhase_t::ResetEmptyTree()
{
	header.root = SX_ABSENT_INDEX;
	header.freeInternal = ( capacity > 1U ) ? capacity : SX_ABSENT_INDEX;
	header.leafCount = 0U;
	header.reserved = 0U;

	for( uint32 i = 0U; i < capacity; ++i )
	{
		nodes[i].box.Zero();
		nodes[i].parent = SX_ABSENT_INDEX;
		nodes[i].left = SX_ABSENT_INDEX;
		nodes[i].right = SX_ABSENT_INDEX;
		nodes[i].height = 0U;
		nodes[i].minBody = SX_BodyHandleInvalid();
	}

	for( uint32 i = capacity; i < nodeCount; ++i )
	{
		nodes[i].box.Zero();
		nodes[i].parent = ( i + 1U < nodeCount ) ? ( i + 1U ) : SX_ABSENT_INDEX;
		nodes[i].left = SX_ABSENT_INDEX;
		nodes[i].right = SX_ABSENT_INDEX;
		nodes[i].height = 0U;
		nodes[i].minBody = SX_BodyHandleInvalid();
	}
}

void sxBroadPhase_t::ResetStepCounters()
{
	memset( &counters, 0, sizeof( counters ) );
}

void sxBroadPhase_t::FoldCountersIntoStats( sxStats_t& stats ) const
{
	SatAdd( stats.bodiesVisited, counters.bodiesVisited );
	SatAdd( stats.boundsReinserted, counters.boundsReinserted );
}

uint32 sxBroadPhase_t::AllocInternalNode()
{
	const uint32 id = header.freeInternal;
	header.freeInternal = nodes[id].parent;
	nodes[id].parent = SX_ABSENT_INDEX;
	nodes[id].left = SX_ABSENT_INDEX;
	nodes[id].right = SX_ABSENT_INDEX;
	nodes[id].height = 0U;
	nodes[id].minBody = SX_BodyHandleInvalid();
	nodes[id].box.Zero();
	return id;
}

void sxBroadPhase_t::FreeInternalNode( const uint32 nodeIdx )
{
	nodes[nodeIdx].box.Zero();
	nodes[nodeIdx].left = SX_ABSENT_INDEX;
	nodes[nodeIdx].right = SX_ABSENT_INDEX;
	nodes[nodeIdx].height = 0U;
	nodes[nodeIdx].minBody = SX_BodyHandleInvalid();
	nodes[nodeIdx].parent = header.freeInternal;
	header.freeInternal = nodeIdx;
}

void sxBroadPhase_t::RefitNode( const uint32 nodeIdx )
{
	sxTreeNode_t& n = nodes[nodeIdx];
	const sxTreeNode_t& l = nodes[n.left];
	const sxTreeNode_t& r = nodes[n.right];
	n.box = SX_BoundsUnion( l.box, r.box );
	n.height = 1U + ( ( l.height >= r.height ) ? l.height : r.height );
	n.minBody = ( SX_CompareHandles( l.minBody, r.minBody ) <= 0 ) ? l.minBody : r.minBody;
}

uint32 sxBroadPhase_t::RotateRight( const uint32 z )
{
	const uint32 gp = nodes[z].parent;
	const uint32 y = nodes[z].left;
	const uint32 t2 = nodes[y].right;

	nodes[y].parent = gp;
	if( gp == SX_ABSENT_INDEX )
	{
		header.root = y;
	}
	else if( nodes[gp].left == z )
	{
		nodes[gp].left = y;
	}
	else
	{
		nodes[gp].right = y;
	}

	nodes[y].right = z;
	nodes[z].parent = y;

	nodes[z].left = t2;
	nodes[t2].parent = z;

	// Refit demoted node before promoted node (M1-C §4.3).
	RefitNode( z );
	RefitNode( y );
	return y;
}

uint32 sxBroadPhase_t::RotateLeft( const uint32 z )
{
	const uint32 gp = nodes[z].parent;
	const uint32 y = nodes[z].right;
	const uint32 t2 = nodes[y].left;

	nodes[y].parent = gp;
	if( gp == SX_ABSENT_INDEX )
	{
		header.root = y;
	}
	else if( nodes[gp].left == z )
	{
		nodes[gp].left = y;
	}
	else
	{
		nodes[gp].right = y;
	}

	nodes[y].left = z;
	nodes[z].parent = y;

	nodes[z].right = t2;
	nodes[t2].parent = z;

	// Refit demoted node before promoted node (M1-C §4.3).
	RefitNode( z );
	RefitNode( y );
	return y;
}

void sxBroadPhase_t::RebalanceUp( uint32 cur )
{
	while( cur != SX_ABSENT_INDEX )
	{
		RefitNode( cur );
		const uint32 left = nodes[cur].left;
		const uint32 right = nodes[cur].right;
		const int balance = (int)nodes[left].height - (int)nodes[right].height;

		if( balance > 1 )
		{
			const uint32 ll = nodes[left].left;
			const uint32 lr = nodes[left].right;
			if( nodes[ll].height < nodes[lr].height )
			{
				RotateLeft( left );
			}
			cur = RotateRight( cur );
		}
		else if( balance < -1 )
		{
			const uint32 rl = nodes[right].left;
			const uint32 rr = nodes[right].right;
			if( nodes[rr].height < nodes[rl].height )
			{
				RotateRight( right );
			}
			cur = RotateLeft( cur );
		}

		cur = nodes[cur].parent;
	}
}

sxStatus_t sxBroadPhase_t::InsertLeafCore( const sxBodyHandle_t body, const sxBounds_t& fatBox )
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( !SX_HandleValid( body ) || !SX_BoundsIsValid( fatBox ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const uint32 slot = SX_HandleIndex( body );
	if( slot >= capacity )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( SX_HandleValid( nodes[slot].minBody ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const sxBounds_t cleanBox = CanonicalizeBounds( fatBox );
	nodes[slot].box = cleanBox;
	nodes[slot].parent = SX_ABSENT_INDEX;
	nodes[slot].left = SX_ABSENT_INDEX;
	nodes[slot].right = SX_ABSENT_INDEX;
	nodes[slot].height = 0U;
	nodes[slot].minBody = body;

	if( header.root == SX_ABSENT_INDEX )
	{
		header.root = slot;
		header.leafCount = 1U;
		return SX_OK;
	}

	if( header.freeInternal == SX_ABSENT_INDEX )
	{
		nodes[slot].minBody = SX_BodyHandleInvalid();
		nodes[slot].box.Zero();
		return SX_CAPACITY;
	}

	uint32 cur = header.root;
	while( cur >= capacity )
	{
		const uint32 l = nodes[cur].left;
		const uint32 r = nodes[cur].right;
		const double costL = TreeBoxAreaD( SX_BoundsUnion( nodes[l].box, cleanBox ) ) - TreeBoxAreaD( nodes[l].box );
		const double costR = TreeBoxAreaD( SX_BoundsUnion( nodes[r].box, cleanBox ) ) - TreeBoxAreaD( nodes[r].box );

		if( costL < costR )
		{
			cur = l;
		}
		else if( costR < costL )
		{
			cur = r;
		}
		else
		{
			cur = ( SX_CompareHandles( nodes[l].minBody, nodes[r].minBody ) <= 0 ) ? l : r;
		}
	}

	const uint32 sibling = cur;
	const uint32 oldParent = nodes[sibling].parent;
	const uint32 newParent = AllocInternalNode();

	// Splice old leaf LEFT, new leaf RIGHT (M1-C §4.1).
	nodes[newParent].parent = oldParent;
	nodes[newParent].left = sibling;
	nodes[newParent].right = slot;
	nodes[sibling].parent = newParent;
	nodes[slot].parent = newParent;

	if( oldParent == SX_ABSENT_INDEX )
	{
		header.root = newParent;
	}
	else if( nodes[oldParent].left == sibling )
	{
		nodes[oldParent].left = newParent;
	}
	else
	{
		nodes[oldParent].right = newParent;
	}

	++header.leafCount;
	RebalanceUp( newParent );
	return SX_OK;
}

sxStatus_t sxBroadPhase_t::InsertLeaf( const sxBodyHandle_t body, const sxBounds_t& fatBox )
{
	sxFpScope_t fp;
	return InsertLeafCore( body, fatBox );
}

sxStatus_t sxBroadPhase_t::RemoveLeafCore( const sxBodyHandle_t body )
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( !SX_HandleValid( body ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const uint32 slot = SX_HandleIndex( body );
	if( slot >= capacity )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( nodes[slot].minBody != body )
	{
		return SX_STALE;
	}

	if( slot == header.root )
	{
		nodes[slot].box.Zero();
		nodes[slot].parent = SX_ABSENT_INDEX;
		nodes[slot].left = SX_ABSENT_INDEX;
		nodes[slot].right = SX_ABSENT_INDEX;
		nodes[slot].height = 0U;
		nodes[slot].minBody = SX_BodyHandleInvalid();
		header.root = SX_ABSENT_INDEX;
		header.leafCount = 0U;
		return SX_OK;
	}

	const uint32 parent = nodes[slot].parent;
	const uint32 grandParent = nodes[parent].parent;
	const uint32 sibling = ( nodes[parent].left == slot ) ? nodes[parent].right : nodes[parent].left;

	if( grandParent == SX_ABSENT_INDEX )
	{
		header.root = sibling;
		nodes[sibling].parent = SX_ABSENT_INDEX;
	}
	else
	{
		if( nodes[grandParent].left == parent )
		{
			nodes[grandParent].left = sibling;
		}
		else
		{
			nodes[grandParent].right = sibling;
		}
		nodes[sibling].parent = grandParent;
	}

	nodes[slot].box.Zero();
	nodes[slot].parent = SX_ABSENT_INDEX;
	nodes[slot].left = SX_ABSENT_INDEX;
	nodes[slot].right = SX_ABSENT_INDEX;
	nodes[slot].height = 0U;
	nodes[slot].minBody = SX_BodyHandleInvalid();

	FreeInternalNode( parent );
	--header.leafCount;

	if( grandParent != SX_ABSENT_INDEX )
	{
		RebalanceUp( grandParent );
	}
	return SX_OK;
}

sxStatus_t sxBroadPhase_t::RemoveLeaf( const sxBodyHandle_t body )
{
	sxFpScope_t fp;
	return RemoveLeafCore( body );
}

bool sxBroadPhase_t::HasLeaf( const sxBodyHandle_t body ) const
{
	if( !initialized || !SX_HandleValid( body ) )
	{
		return false;
	}
	const uint32 slot = SX_HandleIndex( body );
	if( slot >= capacity )
	{
		return false;
	}
	return nodes[slot].minBody == body;
}

sxStatus_t sxBroadPhase_t::GetLeafBounds( const sxBodyHandle_t body, sxBounds_t& outBox ) const
{
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( !SX_HandleValid( body ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	const uint32 slot = SX_HandleIndex( body );
	if( slot >= capacity )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( nodes[slot].minBody != body )
	{
		return SX_STALE;
	}
	outBox = nodes[slot].box;
	return SX_OK;
}

sxStatus_t sxBroadPhase_t::UpdateBodyBounds(
	const sxBodyHandle_t body,
	const sxBounds_t& tightBox,
	const double surfaceSpeed,
	const double forecastTravel,
	const float dt,
	const float contactDrop,
	const bool forceTeleport,
	float& travelSinceInsert,
	float& lookAhead,
	sxBounds_t& fatBounds,
	sxBroadMoveOutcome_t& outOutcome,
	bool& outNotifyPairs )
{
	sxFpScope_t fp;
	outNotifyPairs = false;

	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( !SX_HandleValid( body ) || !SX_BoundsIsValid( tightBox ) ||
		!IsFiniteF64( surfaceSpeed ) || ( surfaceSpeed < 0.0 ) ||
		!IsFiniteF64( forecastTravel ) || ( forecastTravel < 0.0 ) ||
		!IsFiniteF32( dt ) || ( dt <= 0.0f ) ||
		!IsFiniteF32( contactDrop ) || ( contactDrop < 0.0f ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const uint32 slot = SX_HandleIndex( body );
	if( slot >= capacity )
	{
		return SX_INVALID_ARGUMENT;
	}

	SatInc( counters.bodiesVisited );

	if( !SX_HandleValid( nodes[slot].minBody ) )
	{
		float newLookAhead = 0.0f;
		sxBounds_t newFat;
		if( !ComputeFatBoundsCore( tightBox, surfaceSpeed, forecastTravel, dt, contactDrop, newLookAhead, newFat ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		const sxStatus_t st = InsertLeafCore( body, newFat );
		if( st != SX_OK )
		{
			return st;
		}
		travelSinceInsert = 0.0f;
		lookAhead = newLookAhead;
		fatBounds = newFat;
		MarkProxyChanged( slot );
		SatInc( counters.initialInserts );
		outOutcome = SX_BROAD_MOVE_INSERTED;
		outNotifyPairs = true;
		return SX_OK;
	}

	if( nodes[slot].minBody != body )
	{
		return SX_STALE;
	}

	if( !forceTeleport )
	{
		if( !IsFiniteF32( travelSinceInsert ) || ( travelSinceInsert < 0.0f ) ||
			!IsFiniteF32( lookAhead ) || ( lookAhead < 0.0f ) || !SX_BoundsIsValid( fatBounds ) )
		{
			return SX_INVALID_ARGUMENT;
		}

		// Step 1: fast scalar certificate check (<= is valid, zero tree edits).
		const double spentPlusForecast = AddUpD( (double)travelSinceInsert, forecastTravel );
		if( spentPlusForecast <= (double)lookAhead )
		{
			SatInc( counters.freeMoves );
			outOutcome = SX_BROAD_MOVE_FREE_SCALAR;
			outNotifyPairs = false;
			return SX_OK;
		}

		// Step 2: scalar expired -> closed containment check of expand(T, d + r) in fatBounds.
		SatInc( counters.containmentChecks );
		const double r = (double)contactDrop * 0.5;
		const double reqMargin = AddUpD( forecastTravel, r );
		sxBounds_t reqBox;
		if( !BoundsExpandOutwardCore( tightBox, reqMargin, reqBox ) )
		{
			return SX_NUMERICAL_FAILURE;
		}
		if( SX_BoundsContainsClosed( fatBounds, reqBox ) )
		{
			SatInc( counters.freeMoves );
			outOutcome = SX_BROAD_MOVE_FREE_CONTAINED;
			outNotifyPairs = false;
			return SX_OK;
		}
	}

	// Escape or explicit teleport -> rebase and reinsert using the same leaf slot.
	float newLookAhead = 0.0f;
	sxBounds_t newFat;
	if( !ComputeFatBoundsCore( tightBox, surfaceSpeed, forecastTravel, dt, contactDrop, newLookAhead, newFat ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	const sxStatus_t remSt = RemoveLeafCore( body );
	if( remSt != SX_OK )
	{
		return remSt;
	}
	const sxStatus_t insSt = InsertLeafCore( body, newFat );
	if( insSt != SX_OK )
	{
		return insSt;
	}

	travelSinceInsert = 0.0f;
	lookAhead = newLookAhead;
	fatBounds = newFat;
	MarkProxyChanged( slot );
	SatInc( counters.boundsReinserted );
	outOutcome = SX_BROAD_MOVE_REBASED;
	outNotifyPairs = true;
	return SX_OK;
}

sxStatus_t sxBroadPhase_t::RecertifyAcceptedPath(
	const sxBounds_t& startTightBox,
	const sxBounds_t& installedFatBox,
	const double forecastTravel,
	const double acceptedTravel,
	const float contactDrop,
	bool& outNeedsRevalidate,
	bool& outEscapedFatBox,
	sxBounds_t& outRequiredBox ) const
{
	sxFpScope_t fp;
	outNeedsRevalidate = false;
	outEscapedFatBox = false;
	outRequiredBox.Zero();

	if( !SX_BoundsIsValid( startTightBox ) || !SX_BoundsIsValid( installedFatBox ) ||
		!IsFiniteF64( forecastTravel ) || ( forecastTravel < 0.0 ) ||
		!IsFiniteF64( acceptedTravel ) || ( acceptedTravel < 0.0 ) ||
		!IsFiniteF32( contactDrop ) || ( contactDrop < 0.0f ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	const double r = (double)contactDrop * 0.5;
	const double reqMargin = AddUpD( acceptedTravel, r );
	if( !BoundsExpandOutwardCore( startTightBox, reqMargin, outRequiredBox ) )
	{
		return SX_NUMERICAL_FAILURE;
	}

	outEscapedFatBox = !SX_BoundsContainsClosed( installedFatBox, outRequiredBox );
	outNeedsRevalidate = ( acceptedTravel > forecastTravel ) || outEscapedFatBox;
	return SX_OK;
}

void sxBroadPhase_t::QueryBoxIntoHits( const sxBounds_t& queryBox )
{
	if( header.root == SX_ABSENT_INDEX )
	{
		return;
	}

	uint32 sp = 0U;
	dfsStack[sp++] = header.root;

	while( sp > 0U )
	{
		const uint32 id = dfsStack[--sp];
		SatInc( counters.treeNodeTests );

		if( !SX_BoundsOverlapClosed( nodes[id].box, queryBox ) )
		{
			continue;
		}
		if( id < capacity )
		{
			queryHits.Set( id );
		}
		else
		{
			dfsStack[sp++] = nodes[id].right;
			dfsStack[sp++] = nodes[id].left;
		}
	}
}

sxStatus_t sxBroadPhase_t::QueryBox(
	const sxBounds_t& queryBox,
	sxBodyHandle_t* outHits,
	const uint32 outCapacity,
	uint32& outRequired )
{
	sxFpScope_t fp;
	outRequired = 0U;

	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( !SX_BoundsIsValid( queryBox ) || ( ( outCapacity > 0U ) && ( outHits == NULL ) ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( header.root == SX_ABSENT_INDEX )
	{
		return SX_OK;
	}

	QueryBoxIntoHits( queryBox );
	outRequired = queryHits.Count();

	if( outRequired > outCapacity )
	{
		queryHits.ResetTouchedOnly();
		return SX_CAPACITY;
	}

	uint32 idx = 0U;
	for( uint32 s = queryHits.FindFirst(); s != SX_ABSENT_INDEX; s = queryHits.FindNext( s ) )
	{
		outHits[idx++] = nodes[s].minBody;
	}
	queryHits.ResetTouchedOnly();
	return SX_OK;
}

sxStatus_t sxBroadPhase_t::QueryRay(
	const idVec3& origin,
	const idVec3& dir,
	const double tauMax,
	sxRayHit_t* outHits,
	const uint32 outCapacity,
	uint32& outRequired )
{
	sxFpScope_t fp;
	outRequired = 0U;

	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( !IsFiniteF32( origin.x ) || !IsFiniteF32( origin.y ) || !IsFiniteF32( origin.z ) ||
		!IsFiniteF32( dir.x ) || !IsFiniteF32( dir.y ) || !IsFiniteF32( dir.z ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	// Accept finite tauMax >= 0 or +Inf (explicitly unbounded); reject NaN, -Inf, negative.
	const uint64 tauBits = DoubleToBits( tauMax );
	const bool tauPosInf = ( tauBits == 0x7FF0000000000000ULL );
	if( !tauPosInf && ( !IsFiniteF64( tauMax ) || ( tauMax < 0.0 ) ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( ( outCapacity > 0U ) && ( outHits == NULL ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( header.root == SX_ABSENT_INDEX )
	{
		return SX_OK;
	}

	uint32 sp = 0U;
	dfsStack[sp++] = header.root;

	while( sp > 0U )
	{
		const uint32 id = dfsStack[--sp];
		SatInc( counters.treeNodeTests );

		double enter = 0.0;
		if( !RayBoundsIntersectCoreD( nodes[id].box, origin, dir, tauMax, enter ) )
		{
			continue;
		}
		if( id < capacity )
		{
			queryHits.Set( id );
			rayEnters[id] = enter;
		}
		else
		{
			dfsStack[sp++] = nodes[id].right;
			dfsStack[sp++] = nodes[id].left;
		}
	}

	outRequired = queryHits.Count();
	if( outRequired > outCapacity )
	{
		queryHits.ResetTouchedOnly();
		return SX_CAPACITY;
	}

	uint32 idx = 0U;
	for( uint32 s = queryHits.FindFirst(); s != SX_ABSENT_INDEX; s = queryHits.FindNext( s ) )
	{
		outHits[idx].body = nodes[s].minBody;
		outHits[idx].reserved = 0U;
		outHits[idx].enter = rayEnters[s];
		++idx;
	}
	queryHits.ResetTouchedOnly();
	return SX_OK;
}

bool sxBroadPhase_t::EvaluatePairPredicate( const sxBroadBodyView_t& bodies, const uint32 slotA, const uint32 slotB ) const
{
	if( !initialized || ( slotA >= slotB ) || ( slotB >= capacity ) || ( slotB >= bodies.capacity ) )
	{
		return false;
	}
	if( ( bodies.flags == NULL ) || ( bodies.groups == NULL ) )
	{
		return false;
	}

	const sxBodyHandle_t hA = nodes[slotA].minBody;
	const sxBodyHandle_t hB = nodes[slotB].minBody;
	if( !SX_HandleValid( hA ) || !SX_HandleValid( hB ) )
	{
		return false;
	}

	if( bodies.slotMeta != NULL )
	{
		if( ( bodies.slotMeta[slotA].state != SX_SLOT_LIVE ) ||
			( bodies.slotMeta[slotA].generation != SX_HandleGen( hA ) ) ||
			( bodies.slotMeta[slotB].state != SX_SLOT_LIVE ) ||
			( bodies.slotMeta[slotB].generation != SX_HandleGen( hB ) ) )
		{
			return false;
		}
	}

	const uint32 flagsA = bodies.flags[slotA];
	const uint32 flagsB = bodies.flags[slotB];
	if( ( ( flagsA | flagsB ) & SX_BODY_NO_CONTACT ) != 0U )
	{
		return false;
	}

	if( ( bodies.groups[slotA] & bodies.groups[slotB] ) == 0U )
	{
		return false;
	}

	const uint32 motionA = flagsA & SX_BODY_MOTION_MASK;
	const uint32 motionB = flagsB & SX_BODY_MOTION_MASK;
	if( ( motionA != SX_MOTION_RIGID ) && ( motionB != SX_MOTION_RIGID ) )
	{
		return false;
	}

	return SX_BoundsOverlapClosed( nodes[slotA].box, nodes[slotB].box );
}

void sxBroadPhase_t::BeginBatch()
{
	if( !initialized )
	{
		return;
	}
	if( !markedRows.IsEmpty() )
	{
		for( uint32 lo = markedRows.FindFirst(); lo != SX_ABSENT_INDEX; lo = markedRows.FindNext( lo ) )
		{
			partnerSets[lo].ResetTouchedOnly();
		}
		markedRows.ResetTouchedOnly();
	}
	changedProxies.ResetTouchedOnly();
	queryHits.ResetTouchedOnly();
}

void sxBroadPhase_t::MarkProxyChanged( const uint32 slot )
{
	if( initialized && ( slot < capacity ) )
	{
		changedProxies.Set( slot );
	}
}

void sxBroadPhase_t::MarkCandidatePair( const uint32 slotA, const uint32 slotB )
{
	if( !initialized || ( slotA == slotB ) || ( slotA >= capacity ) || ( slotB >= capacity ) )
	{
		return;
	}
	const uint32 lo = ( slotA < slotB ) ? slotA : slotB;
	const uint32 hi = ( slotA < slotB ) ? slotB : slotA;
	markedRows.Set( lo );
	partnerSets[lo].Set( hi );
}

sxStatus_t sxBroadPhase_t::ReconcilePairs(
	const sxBroadBodyView_t& bodies,
	const sxBroadPairVisitFn_t visitFn,
	void* const userData )
{
	sxFpScope_t fp;
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( bodies.flags == NULL ) || ( bodies.groups == NULL ) || ( bodies.capacity < capacity ) )
	{
		return SX_INVALID_ARGUMENT;
	}

	// Zero-visit idle path: check only the two ordered-set headers.
	if( changedProxies.IsEmpty() && markedRows.IsEmpty() )
	{
		return SX_OK;
	}

	SatInc( counters.reconcileBatches );

	// Step 1: for each changed live proxy, query its final box and mark (lo, hi).
	for( uint32 slot = changedProxies.FindFirst(); slot != SX_ABSENT_INDEX; slot = changedProxies.FindNext( slot ) )
	{
		if( !SX_HandleValid( nodes[slot].minBody ) )
		{
			continue;
		}
		QueryBoxIntoHits( nodes[slot].box );
		for( uint32 hit = queryHits.FindFirst(); hit != SX_ABSENT_INDEX; hit = queryHits.FindNext( hit ) )
		{
			if( hit == slot )
			{
				continue;
			}
			const uint32 lo = ( slot < hit ) ? slot : hit;
			const uint32 hi = ( slot < hit ) ? hit : slot;
			markedRows.Set( lo );
			partnerSets[lo].Set( hi );
		}
		queryHits.ResetTouchedOnly();
	}

	// Step 2: drain marked rows in ascending (lo, hi) order and deliver final presence/absence once.
	for( uint32 lo = markedRows.FindFirst(); lo != SX_ABSENT_INDEX; lo = markedRows.FindNext( lo ) )
	{
		sxOrderedSet_t& rowSet = partnerSets[lo];
		for( uint32 hi = rowSet.FindFirst(); hi != SX_ABSENT_INDEX; hi = rowSet.FindNext( hi ) )
		{
			SatInc( counters.pairsEvaluated );
			const bool present = EvaluatePairPredicate( bodies, lo, hi );
			if( visitFn != NULL )
			{
				sxBroadPairDelta_t delta;
				delta.bodyA = nodes[lo].minBody;
				delta.bodyB = nodes[hi].minBody;
				delta.slotA = lo;
				delta.slotB = hi;
				delta.present = present ? 1U : 0U;
				delta.reserved = 0U;
				visitFn( userData, delta );
			}
		}
		rowSet.ResetTouchedOnly();
	}

	markedRows.ResetTouchedOnly();
	changedProxies.ResetTouchedOnly();
	return SX_OK;
}

sxStatus_t sxBroadPhase_t::EnumerateAllPairs(
	const sxBroadBodyView_t& bodies,
	const sxBroadPairVisitFn_t visitFn,
	void* const userData,
	uint64* const outPairCount )
{
	sxFpScope_t fp;
	if( outPairCount != NULL )
	{
		*outPairCount = 0ULL;
	}
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( bodies.flags == NULL ) || ( bodies.groups == NULL ) || ( bodies.capacity < capacity ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( header.leafCount < 2U )
	{
		return SX_OK;
	}

	uint64 emitted = 0ULL;
	for( uint32 slot = 0U; slot < capacity; ++slot )
	{
		if( !SX_HandleValid( nodes[slot].minBody ) )
		{
			continue;
		}
		QueryBoxIntoHits( nodes[slot].box );
		for( uint32 hit = queryHits.FindFirstAtOrAfter( slot + 1U ); hit != SX_ABSENT_INDEX; hit = queryHits.FindNext( hit ) )
		{
			SatInc( counters.pairsEvaluated );
			if( EvaluatePairPredicate( bodies, slot, hit ) )
			{
				++emitted;
				if( visitFn != NULL )
				{
					sxBroadPairDelta_t delta;
					delta.bodyA = nodes[slot].minBody;
					delta.bodyB = nodes[hit].minBody;
					delta.slotA = slot;
					delta.slotB = hit;
					delta.present = 1U;
					delta.reserved = 0U;
					visitFn( userData, delta );
				}
			}
		}
		queryHits.ResetTouchedOnly();
	}

	if( outPairCount != NULL )
	{
		*outPairCount = emitted;
	}
	return SX_OK;
}

sxStatus_t sxBroadPhase_t::RebuildFromSavedFatBounds(
	const sxBodyHandle_t* handles,
	const sxBounds_t* fatBounds,
	const uint32 count )
{
	sxFpScope_t fp;
	if( !initialized )
	{
		return SX_NOT_INITIALIZED;
	}
	if( ( count > 0U ) && ( ( handles == NULL ) || ( fatBounds == NULL ) ) )
	{
		return SX_INVALID_ARGUMENT;
	}
	if( count > capacity )
	{
		return SX_CAPACITY;
	}

	// Validate inputs before resetting existing tree.
	for( uint32 i = 0U; i < count; ++i )
	{
		if( !SX_HandleValid( handles[i] ) || !SX_BoundsIsValid( fatBounds[i] ) )
		{
			return SX_INVALID_ARGUMENT;
		}
		const uint32 slot = SX_HandleIndex( handles[i] );
		if( slot >= capacity )
		{
			return SX_INVALID_ARGUMENT;
		}
		if( ( i > 0U ) && ( SX_HandleIndex( handles[i - 1U] ) >= slot ) )
		{
			return SX_INVALID_ARGUMENT;
		}
	}

	// Clear candidate/query scratch without wiping pending changedProxies so post-load discovery retains dirty work.
	if( !markedRows.IsEmpty() )
	{
		for( uint32 lo = markedRows.FindFirst(); lo != SX_ABSENT_INDEX; lo = markedRows.FindNext( lo ) )
		{
			partnerSets[lo].ResetTouchedOnly();
		}
		markedRows.ResetTouchedOnly();
	}
	queryHits.ResetTouchedOnly();
	ResetEmptyTree();

	for( uint32 i = 0U; i < count; ++i )
	{
		const sxStatus_t st = InsertLeafCore( handles[i], fatBounds[i] );
		if( st != SX_OK )
		{
			ResetEmptyTree();
			return st;
		}
	}
	return SX_OK;
}

bool sxBroadPhase_t::VerifyInvariants( uint32* const outMaxHeight ) const
{
	if( outMaxHeight != NULL )
	{
		*outMaxHeight = 0U;
	}
	if( !initialized )
	{
		return false;
	}

	const uint32 maxInternal = ( capacity > 0U ) ? ( capacity - 1U ) : 0U;

	// Verify internal free list has no cycles and every free node is clean.
	uint32 freeCount = 0U;
	uint32 f = header.freeInternal;
	while( f != SX_ABSENT_INDEX )
	{
		if( ( f < capacity ) || ( f >= nodeCount ) || ( freeCount >= maxInternal ) )
		{
			return false;
		}
		if( SX_HandleValid( nodes[f].minBody ) ||
			( nodes[f].left != SX_ABSENT_INDEX ) ||
			( nodes[f].right != SX_ABSENT_INDEX ) ||
			( nodes[f].height != 0U ) )
		{
			return false;
		}
		++freeCount;
		f = nodes[f].parent;
	}

	if( header.leafCount == 0U )
	{
		if( ( header.root != SX_ABSENT_INDEX ) || ( freeCount != maxInternal ) )
		{
			return false;
		}
		for( uint32 i = 0U; i < capacity; ++i )
		{
			if( SX_HandleValid( nodes[i].minBody ) )
			{
				return false;
			}
		}
		return true;
	}

	if( ( header.root >= nodeCount ) || ( nodes[header.root].parent != SX_ABSENT_INDEX ) )
	{
		return false;
	}

	// Stackless parent-pointer traversal verifying full binary tree, AVL heights, unions, and minima.
	uint32 visitedLeaves = 0U;
	uint32 visitedInternal = 0U;
	uint32 cur = header.root;
	uint32 prev = SX_ABSENT_INDEX;
	const uint32 stepLimit = 4U * nodeCount + 4U;
	uint32 steps = 0U;

	while( cur != SX_ABSENT_INDEX )
	{
		if( ++steps > stepLimit )
		{
			return false;
		}

		const sxTreeNode_t& n = nodes[cur];
		if( cur < capacity )
		{
			// Leaf invariants.
			if( !SX_HandleValid( n.minBody ) ||
				( SX_HandleIndex( n.minBody ) != cur ) ||
				( n.left != SX_ABSENT_INDEX ) ||
				( n.right != SX_ABSENT_INDEX ) ||
				( n.height != 0U ) ||
				!SX_BoundsIsValid( n.box ) )
			{
				return false;
			}
			++visitedLeaves;
			prev = cur;
			cur = n.parent;
		}
		else
		{
			if( ( n.left >= nodeCount ) || ( n.right >= nodeCount ) || ( n.left == n.right ) )
			{
				return false;
			}
			if( ( nodes[n.left].parent != cur ) || ( nodes[n.right].parent != cur ) )
			{
				return false;
			}

			if( prev == n.parent )
			{
				// Descending from parent -> go left.
				prev = cur;
				cur = n.left;
			}
			else if( prev == n.left )
			{
				// Returning from left -> go right.
				prev = cur;
				cur = n.right;
			}
			else if( prev == n.right )
			{
				// Returning from right -> verify internal node against both children.
				const sxTreeNode_t& l = nodes[n.left];
				const sxTreeNode_t& r = nodes[n.right];

				const sxBounds_t expectedUnion = SX_BoundsUnion( l.box, r.box );
				const uint32 expectedHeight = 1U + ( ( l.height >= r.height ) ? l.height : r.height );
				const sxBodyHandle_t expectedMin = ( SX_CompareHandles( l.minBody, r.minBody ) <= 0 ) ? l.minBody : r.minBody;
				const int balance = (int)l.height - (int)r.height;

				if( !BoundsExactEqual( n.box, expectedUnion ) ||
					( n.height != expectedHeight ) ||
					( n.minBody != expectedMin ) ||
					( balance < -1 ) || ( balance > 1 ) )
				{
					return false;
				}
				++visitedInternal;
				prev = cur;
				cur = n.parent;
			}
			else
			{
				return false;
			}
		}
	}

	if( ( visitedLeaves != header.leafCount ) ||
		( visitedInternal + 1U != header.leafCount ) ||
		( visitedInternal + freeCount != maxInternal ) )
	{
		return false;
	}

	// Verify exact count of live leaves in leaf range [0, capacity).
	uint32 arrayLiveLeaves = 0U;
	for( uint32 i = 0U; i < capacity; ++i )
	{
		if( SX_HandleValid( nodes[i].minBody ) )
		{
			++arrayLiveLeaves;
		}
	}
	if( arrayLiveLeaves != header.leafCount )
	{
		return false;
	}

	if( outMaxHeight != NULL )
	{
		*outMaxHeight = nodes[header.root].height;
	}
	return true;
}

uint64 sxBroadPhase_t::ComputeTreeFingerprint() const
{
	sxStreamSink_t sink;
	SX_SinkInitHash( sink );
	SX_SinkU32( sink, capacity );
	SX_SinkU32( sink, nodeCount );
	SX_SinkU32( sink, header.root );
	SX_SinkU32( sink, header.freeInternal );
	SX_SinkU32( sink, header.leafCount );
	SX_SinkU32( sink, header.reserved );

	for( uint32 i = 0U; i < nodeCount; ++i )
	{
		SX_SinkU32( sink, nodes[i].parent );
		SX_SinkU32( sink, nodes[i].left );
		SX_SinkU32( sink, nodes[i].right );
		SX_SinkU32( sink, nodes[i].height );
		SX_SinkU32( sink, nodes[i].minBody.bits );
		SX_SinkBounds( sink, nodes[i].box );
	}
	return sink.hash;
}
