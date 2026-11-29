// ExactCore part C1 -- keys, points and portable integers (M2.1).
// Arithmetic uses unsigned limbs throughout. Unsigned division and magnitude gcd
// also cover the signed minima, without ever forming their signed absolute value.
#ifndef EXACT_PART_C1_ARITH_H
#define EXACT_PART_C1_ARITH_H

#include <cstdint>
#include <cstddef>
#include <cmath>
#include "C0_decls.h"

namespace exact {
namespace detail {

// Converting a high-bit-set unsigned limb with a cast is implementation-defined
// in C++17. Both casts here are in range, and the subtraction is representable.
inline int64_t SignedLimb( uint64_t v ) {
    return v <= UINT64_C(0x7fffffffffffffff) ? static_cast<int64_t>( v ) :
        -1 - static_cast<int64_t>( ~v );
}

template <size_t N> struct Words { uint64_t w[N]; };

template <size_t N> inline int UnsignedCmp( const Words<N>& a, const Words<N>& b ) {
    for ( size_t i = N; i != 0; --i ) {
        if ( a.w[i - 1] != b.w[i - 1] ) { return a.w[i - 1] < b.w[i - 1] ? -1 : 1; }
    }
    return 0;
}
template <size_t N> inline Words<N> WordAdd( Words<N> a, const Words<N>& b ) {
    uint64_t carry = 0;
    for ( size_t i = 0; i < N; ++i ) {
        const uint64_t s = a.w[i] + b.w[i];
        const uint64_t t = s + carry;
        carry = static_cast<uint64_t>( s < a.w[i] || t < s );
        a.w[i] = t;
    }
    return a;
}
template <size_t N> inline Words<N> WordSub( Words<N> a, const Words<N>& b ) {
    uint64_t borrow = 0;
    for ( size_t i = 0; i < N; ++i ) {
        const uint64_t s = a.w[i] - b.w[i];
        const uint64_t t = s - borrow;
        borrow = static_cast<uint64_t>( a.w[i] < b.w[i] || s < borrow );
        a.w[i] = t;
    }
    return a;
}
template <size_t N> inline Words<N> WordNeg( Words<N> a ) {
    Words<N> one = {}; one.w[0] = 1;
    for ( size_t i = 0; i < N; ++i ) { a.w[i] = ~a.w[i]; }
    return WordAdd( a, one );
}
template <size_t N> inline Words<N> WordShl( const Words<N>& a, uint32_t s ) {
    Words<N> out = {};
    const size_t whole = s / 64;
    const uint32_t bits = s % 64;
    for ( size_t i = whole; i < N; ++i ) {
        out.w[i] = a.w[i - whole] << bits;
        if ( bits != 0 && i > whole ) { out.w[i] |= a.w[i - whole - 1] >> ( 64 - bits ); }
    }
    return out;
}
template <size_t N> inline Words<N> WordShr( const Words<N>& a, uint32_t s ) {
    Words<N> out = {};
    const size_t whole = s / 64;
    const uint32_t bits = s % 64;
    for ( size_t i = 0; i + whole < N; ++i ) {
        out.w[i] = a.w[i + whole] >> bits;
        if ( bits != 0 && i + whole + 1 < N ) { out.w[i] |= a.w[i + whole + 1] << ( 64 - bits ); }
    }
    return out;
}
template <size_t N> inline uint32_t WordBits( const Words<N>& a ) {
    for ( size_t i = N; i != 0; --i ) {
        if ( a.w[i - 1] != 0 ) {
            uint64_t v = a.w[i - 1];
            uint32_t bits = 0;
            while ( v != 0 ) { ++bits; v >>= 1; }
            return static_cast<uint32_t>( ( i - 1 ) * 64 ) + bits;
        }
    }
    return 0;
}
// Align the divisor's highest bit, then subtract and shift down. All shifts
// preserve the unsigned divisor, and no extra carry bit in a remainder is needed.
template <size_t N> inline Words<N> UnsignedDiv( Words<N> n, const Words<N>& d, Words<N>* rem ) {
    Words<N> q = {};
    if ( UnsignedCmp( n, d ) >= 0 ) {
        uint32_t shift = WordBits( n ) - WordBits( d );
        Words<N> step = WordShl( d, shift );
        for ( ;; ) {
            if ( UnsignedCmp( n, step ) >= 0 ) {
                n = WordSub( n, step );
                q.w[shift / 64] |= UINT64_C(1) << ( shift % 64 );
            }
            if ( shift == 0 ) { break; }
            --shift;
            step = WordShr( step, 1 );
        }
    }
    *rem = n;
    return q;
}
template <size_t N> inline Words<N> UnsignedGcd( Words<N> a, Words<N> b ) {
    while ( WordBits( b ) != 0 ) {
        Words<N> rem;
        UnsignedDiv( a, b, &rem );
        a = b; b = rem;
    }
    return a;
}
template <size_t N> inline Words<N> SignedDiv( Words<N> n, Words<N> d ) {
    const bool ns = ( n.w[N - 1] >> 63 ) != 0;
    const bool ds = ( d.w[N - 1] >> 63 ) != 0;
    if ( ns ) { n = WordNeg( n ); }
    if ( ds ) { d = WordNeg( d ); }
    Words<N> rem;
    Words<N> q = UnsignedDiv( n, d, &rem );
    if ( ns != ds ) {
        q = WordNeg( q );
        if ( WordBits( rem ) != 0 ) { Words<N> one = {}; one.w[0] = 1; q = WordSub( q, one ); }
    }
    return q;
}
inline Words<2> Bits128( I128 a ) { return {{ a.lo, static_cast<uint64_t>( a.hi ) }}; }
inline I128 Value128( const Words<2>& a ) { return { a.w[0], SignedLimb( a.w[1] ) }; }
inline Words<4> Bits256( I256 a ) { return {{ a.w[0], a.w[1], a.w[2], a.w[3] }}; }
inline I256 Value256( const Words<4>& a ) { return {{ a.w[0], a.w[1], a.w[2], a.w[3] }}; }
inline Words<2> Magnitude( I128 a ) { return a.hi < 0 ? WordNeg( Bits128( a ) ) : Bits128( a ); }

inline uint64_t AbsU64( int64_t v ) {
    const uint64_t u = static_cast<uint64_t>( v );
    return v < 0 ? UINT64_C(0) - u : u;
}
inline uint64_t Gcd64( uint64_t a, uint64_t b ) {
    while ( b != 0 ) { const uint64_t r = a % b; a = b; b = r; }
    return a;
}
inline I128 FromI64( int64_t v ) { return { static_cast<uint64_t>( v ), v < 0 ? -1 : 0 }; }
inline I128 Add( I128 a, I128 b ) { return Value128( WordAdd( Bits128( a ), Bits128( b ) ) ); }
inline I128 Sub( I128 a, I128 b ) { return Value128( WordSub( Bits128( a ), Bits128( b ) ) ); }
inline I128 Neg( I128 a ) { return Value128( WordNeg( Bits128( a ) ) ); }
inline int Sign( I128 a ) { return a.hi < 0 ? -1 : ( a.hi != 0 || a.lo != 0 ? 1 : 0 ); }
inline I128 Shl( I128 a, uint32_t s ) { return Value128( WordShl( Bits128( a ), s ) ); }
inline I128 Shr( I128 a, uint32_t s ) {
    Words<2> words = Bits128( a );
    if ( a.hi >= 0 ) { return Value128( WordShr( words, s ) ); }
    // Complement, logical shift, complement implements floor division for negatives.
    words.w[0] = ~words.w[0]; words.w[1] = ~words.w[1];
    words = WordShr( words, s );
    words.w[0] = ~words.w[0]; words.w[1] = ~words.w[1];
    return Value128( words );
}
inline I128 DivFloor( I128 n, I128 d ) { return Value128( SignedDiv( Bits128( n ), Bits128( d ) ) ); }
inline I128 Gcd( I128 a, I128 b ) { return Value128( UnsignedGcd( Magnitude( a ), Magnitude( b ) ) ); }
inline bool FitsI64( I128 a ) {
    return ( a.hi == 0 && a.lo <= UINT64_C(0x7fffffffffffffff) ) ||
        ( a.hi == -1 && a.lo >= UINT64_C(0x8000000000000000) );
}
inline I256 Widen( I128 a ) {
    const uint64_t fill = a.hi < 0 ? UINT64_MAX : 0;
    return {{ a.lo, static_cast<uint64_t>( a.hi ), fill, fill }};
}
inline bool Narrow( I256 a, I128* out ) {
    const uint64_t fill = ( a.w[1] >> 63 ) != 0 ? UINT64_MAX : 0;
    if ( a.w[2] != fill || a.w[3] != fill ) { return false; }
    *out = { a.w[0], SignedLimb( a.w[1] ) };
    return true;
}
inline I256 Add( I256 a, I256 b ) { return Value256( WordAdd( Bits256( a ), Bits256( b ) ) ); }
inline I256 Sub( I256 a, I256 b ) { return Value256( WordSub( Bits256( a ), Bits256( b ) ) ); }
inline int Cmp( I256 a, I256 b ) {
    const bool as = ( a.w[3] >> 63 ) != 0, bs = ( b.w[3] >> 63 ) != 0;
    return as != bs ? ( as ? -1 : 1 ) : UnsignedCmp( Bits256( a ), Bits256( b ) );
}
inline int Sign( I256 a ) {
    return ( a.w[3] >> 63 ) != 0 ? -1 : ( ( a.w[0] | a.w[1] | a.w[2] | a.w[3] ) != 0 ? 1 : 0 );
}
inline I256 DivFloor( I256 n, I256 d ) { return Value256( SignedDiv( Bits256( n ), Bits256( d ) ) ); }
// Base 2^32 schoolbook: product + digit + carry <= 2^64 - 1.
inline I256 Mul( I128 a, I128 b ) {
    const Words<2> ua = Magnitude( a ), ub = Magnitude( b );
    uint64_t ad[4], bd[4], digits[8] = {};
    for ( uint32_t i = 0; i < 4; ++i ) {
        ad[i] = ( ua.w[i / 2] >> ( ( i % 2 ) * 32 ) ) & UINT64_C(0xffffffff);
        bd[i] = ( ub.w[i / 2] >> ( ( i % 2 ) * 32 ) ) & UINT64_C(0xffffffff);
    }
    for ( uint32_t i = 0; i < 4; ++i ) {
        uint64_t carry = 0;
        for ( uint32_t j = 0; j < 4; ++j ) {
            const uint64_t t = ad[i] * bd[j] + digits[i + j] + carry;
            digits[i + j] = t & UINT64_C(0xffffffff);
            carry = t >> 32;
        }
        digits[i + 4] = carry;
    }
    Words<4> result = {};
    for ( uint32_t i = 0; i < 4; ++i ) { result.w[i] = digits[2 * i] | ( digits[2 * i + 1] << 32 ); }
    if ( ( a.hi < 0 ) != ( b.hi < 0 ) ) { result = WordNeg( result ); }
    return Value256( result );
}
inline I128 MulI64( I128 a, int64_t b, bool* overflow ) {
    const I256 wide = Mul( a, FromI64( b ) );
    I128 out = { wide.w[0], SignedLimb( wide.w[1] ) };
    if ( !Narrow( wide, &out ) ) { *overflow = true; }
    return out; // Low 128 bits on failure; the caller's sticky flag records it.
}

inline bool PointBudget( const Point& p ) {
    return AbsU64( p.x ) <= 132096 && AbsU64( p.y ) <= 132096 && AbsU64( p.z ) < ( UINT64_C(1) << 18 );
}
inline bool PlaneBudget( const Plane& p ) {
    return AbsU64( p.a ) < ( UINT64_C(1) << 31 ) && AbsU64( p.b ) < ( UINT64_C(1) << 31 ) &&
        AbsU64( p.c ) < ( UINT64_C(1) << 31 ) && AbsU64( p.d ) < ( UINT64_C(1) << 50 );
}
inline bool RPointBudget( const RPoint& p ) {
    return AbsU64( p.x ) < ( UINT64_C(1) << 56 ) && AbsU64( p.y ) < ( UINT64_C(1) << 56 ) &&
        AbsU64( p.z ) < ( UINT64_C(1) << 56 ) && p.w >= 1 && static_cast<uint64_t>( p.w ) < ( UINT64_C(1) << 37 );
}
// Divide magnitudes before imposing the output budget. This admits very large
// unreduced inputs, including MIN128, when their canonical form is small.
inline bool ReducedMagnitude( I128 value, const Words<2>& g, uint64_t limit, uint64_t* out ) {
    Words<2> rem;
    const Words<2> q = UnsignedDiv( Magnitude( value ), g, &rem );
    if ( q.w[1] != 0 || q.w[0] >= limit ) { return false; }
    *out = q.w[0];
    return true;
}
inline Status CanonPlane( I128 a, I128 b, I128 c, I128 d, Plane* key, int* orient ) {
    const Words<2> g = UnsignedGcd( UnsignedGcd( Magnitude( a ), Magnitude( b ) ), Magnitude( c ) );
    if ( WordBits( g ) == 0 ) { return DEGENERATE; }
    Words<2> rem;
    UnsignedDiv( Magnitude( d ), g, &rem );
    if ( WordBits( rem ) != 0 ) { return BADINPUT; }
    uint64_t av, bv, cv, dv;
    if ( !ReducedMagnitude( a, g, UINT64_C(1) << 31, &av ) ||
         !ReducedMagnitude( b, g, UINT64_C(1) << 31, &bv ) ||
         !ReducedMagnitude( c, g, UINT64_C(1) << 31, &cv ) ||
         !ReducedMagnitude( d, g, UINT64_C(1) << 50, &dv ) ) { return OUT_OF_RANGE; }
    const int sign = Sign( c ) != 0 ? Sign( c ) : ( Sign( b ) != 0 ? Sign( b ) : Sign( a ) );
    const Plane result = { static_cast<int64_t>( av ) * Sign( a ) * sign,
        static_cast<int64_t>( bv ) * Sign( b ) * sign, static_cast<int64_t>( cv ) * Sign( c ) * sign,
        static_cast<int64_t>( dv ) * Sign( d ) * sign };
    *key = result;
    if ( orient != nullptr ) { *orient = sign; }
    return OK;
}
inline Status CanonPoint( I128 x, I128 y, I128 z, I128 w, RPoint* out ) {
    if ( Sign( w ) == 0 ) { return DEGENERATE; }
    const Words<2> g = UnsignedGcd( UnsignedGcd( Magnitude( x ), Magnitude( y ) ),
        UnsignedGcd( Magnitude( z ), Magnitude( w ) ) );
    uint64_t xv, yv, zv, wv;
    if ( !ReducedMagnitude( x, g, UINT64_C(1) << 56, &xv ) ||
         !ReducedMagnitude( y, g, UINT64_C(1) << 56, &yv ) ||
         !ReducedMagnitude( z, g, UINT64_C(1) << 56, &zv ) ||
         !ReducedMagnitude( w, g, UINT64_C(1) << 37, &wv ) ) { return OUT_OF_RANGE; }
    const int sign = Sign( w );
    *out = { static_cast<int64_t>( xv ) * Sign( x ) * sign, static_cast<int64_t>( yv ) * Sign( y ) * sign,
        static_cast<int64_t>( zv ) * Sign( z ) * sign, static_cast<int64_t>( wv ) };
    return OK;
}
inline int64_t Coordinate( const RPoint& p, int axis ) { return axis == 0 ? p.x : ( axis == 1 ? p.y : p.z ); }
inline int CmpCoord( const RPoint& p, const RPoint& q, int axis ) {
    return exact::Cmp( exact::Mul( Coordinate( p, axis ), q.w ), exact::Mul( Coordinate( q, axis ), p.w ) );
}
inline I128 Determinant( int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f,
                         int64_t g, int64_t h, int64_t i, bool* overflow ) {
    return Add( Sub( MulI64( Sub( exact::Mul( e, i ), exact::Mul( f, h ) ), a, overflow ),
        MulI64( Sub( exact::Mul( d, i ), exact::Mul( f, g ) ), b, overflow ) ),
        MulI64( Sub( exact::Mul( d, h ), exact::Mul( e, g ) ), c, overflow ) );
}
inline Status Pencil( const Plane& f, const Plane& h, const Point& w, Plane* out ) {
    if ( !PointBudget( w ) || !PlaneBudget( f ) || !PlaneBudget( h ) ) { return OUT_OF_RANGE; }
    // With these budgets each term and their sum have magnitude below 2^52.
    const int64_t fh = h.a * w.x + h.b * w.y + h.c * w.z - h.d;
    const int64_t ff = f.a * w.x + f.b * w.y + f.c * w.z - f.d;
    return CanonPlane( Sub( exact::Mul( fh, f.a ), exact::Mul( ff, h.a ) ),
        Sub( exact::Mul( fh, f.b ), exact::Mul( ff, h.b ) ),
        Sub( exact::Mul( fh, f.c ), exact::Mul( ff, h.c ) ),
        Sub( exact::Mul( fh, f.d ), exact::Mul( ff, h.d ) ), out, nullptr );
}
inline I128 DivideMagnitude( I128 value, const Words<2>& g ) {
    Words<2> rem;
    Words<2> q = UnsignedDiv( Magnitude( value ), g, &rem );
    if ( value.hi < 0 ) { q = WordNeg( q ); }
    return Value128( q );
}
inline Status MakeLineKey( const RPoint& p, const RPoint& q, LineKey* out ) {
    I128 dir[3];
    Words<2> g = {};
    for ( int i = 0; i < 3; ++i ) {
        dir[i] = Sub( exact::Mul( Coordinate( q, i ), p.w ), exact::Mul( Coordinate( p, i ), q.w ) );
        g = UnsignedGcd( g, Magnitude( dir[i] ) );
    }
    if ( WordBits( g ) == 0 ) { return DEGENERATE; }
    int first = 0;
    while ( Sign( dir[first] ) == 0 ) { ++first; }
    const bool flip = Sign( dir[first] ) < 0;
    LineKey result = {};
    int axis = 0;
    for ( int i = 0; i < 3; ++i ) {
        dir[i] = DivideMagnitude( dir[i], g );
        if ( flip ) { dir[i] = Neg( dir[i] ); }
        if ( !FitsI64( dir[i] ) ) { return OUT_OF_RANGE; }
        result.dir[i] = SignedLimb( dir[i].lo );
        if ( AbsU64( result.dir[i] ) > AbsU64( result.dir[axis] ) ) { axis = i; }
    }
    I128 coord[4];
    for ( int i = 0; i < 3; ++i ) {
        coord[i] = Sub( exact::Mul( Coordinate( p, i ), result.dir[axis] ),
            exact::Mul( Coordinate( p, axis ), result.dir[i] ) );
    }
    coord[3] = exact::Mul( p.w, result.dir[axis] );
    g = UnsignedGcd( UnsignedGcd( Magnitude( coord[0] ), Magnitude( coord[1] ) ),
        UnsignedGcd( Magnitude( coord[2] ), Magnitude( coord[3] ) ) );
    const bool pointFlip = Sign( coord[3] ) < 0;
    for ( int i = 0; i < 4; ++i ) {
        coord[i] = DivideMagnitude( coord[i], g );
        if ( pointFlip ) { coord[i] = Neg( coord[i] ); }
    }
    result.x = coord[0]; result.y = coord[1]; result.z = coord[2]; result.w = coord[3];
    *out = result;
    return OK;
}
inline int CmpLineKey( const LineKey& a, const LineKey& b ) {
    for ( int i = 0; i < 3; ++i ) {
        if ( a.dir[i] != b.dir[i] ) { return a.dir[i] < b.dir[i] ? -1 : 1; }
    }
    int cmp = exact::Cmp( a.x, b.x ); if ( cmp != 0 ) { return cmp; }
    cmp = exact::Cmp( a.y, b.y ); if ( cmp != 0 ) { return cmp; }
    cmp = exact::Cmp( a.z, b.z ); if ( cmp != 0 ) { return cmp; }
    return exact::Cmp( a.w, b.w );
}

// e = floor(log2(n/d)); m = roundEven((n/d)*2^(precision-1-e)).
// The shifted numerator needs at most 116 bits, even for full int64 inputs.
// m is representable in the target type (also when rounding carries a bit),
// and ldexp only scales it within the normal exponent range.
template <typename T, int Precision> inline T RoundedRatio( int64_t value, int64_t denominator ) {
    if ( value == 0 ) { return T(0); }
    Words<2> n = {{ AbsU64( value ), 0 }}, d = {{ static_cast<uint64_t>( denominator ), 0 }};
    int exponent = static_cast<int>( WordBits( n ) ) - static_cast<int>( WordBits( d ) );
    if ( exponent >= 0 ) {
        if ( UnsignedCmp( n, WordShl( d, static_cast<uint32_t>( exponent ) ) ) < 0 ) { --exponent; }
    } else {
        if ( UnsignedCmp( WordShl( n, static_cast<uint32_t>( -exponent ) ), d ) < 0 ) { --exponent; }
    }
    const int shift = Precision - 1 - exponent;
    if ( shift >= 0 ) { n = WordShl( n, static_cast<uint32_t>( shift ) ); }
    else { d = WordShl( d, static_cast<uint32_t>( -shift ) ); }
    Words<2> remainder;
    const Words<2> quotient = UnsignedDiv( n, d, &remainder );
    uint64_t mantissa = quotient.w[0];
    const int half = UnsignedCmp( remainder, WordSub( d, remainder ) );
    if ( half > 0 || ( half == 0 && ( mantissa & 1 ) != 0 ) ) { ++mantissa; }
    const T result = std::ldexp( static_cast<T>( mantissa ), -shift );
    return value < 0 ? -result : result;
}
struct CrcTable { uint32_t values[256]; };
inline constexpr CrcTable BuildCrcTable() {
    CrcTable table = {};
    for ( uint32_t i = 0; i < 256; ++i ) {
        uint32_t value = i;
        for ( int bit = 0; bit < 8; ++bit ) { value = ( value >> 1 ) ^ ( ( value & 1 ) != 0 ? UINT32_C(0xedb88320) : 0 ); }
        table.values[i] = value;
    }
    return table;
}
inline constexpr CrcTable crcTable = BuildCrcTable();

} // namespace detail

inline I128 Mul( int64_t a, int64_t b ) {
    // Four base-2^32 products, with every intermediate fitting uint64.
    const uint64_t ua = detail::AbsU64( a ), ub = detail::AbsU64( b );
    const uint64_t mask = UINT64_C(0xffffffff);
    const uint64_t low = ( ua & mask ) * ( ub & mask );
    const uint64_t middle = ( ua >> 32 ) * ( ub & mask ) + ( low >> 32 );
    const uint64_t top = ( ua & mask ) * ( ub >> 32 ) + ( middle & mask );
    I128 result = { ( top << 32 ) | ( low & mask ),
        detail::SignedLimb( ( ua >> 32 ) * ( ub >> 32 ) + ( middle >> 32 ) + ( top >> 32 ) ) };
    if ( ( a < 0 ) != ( b < 0 ) ) { result = detail::Neg( result ); }
    return result;
}
inline int Cmp( I128 a, I128 b ) {
    if ( a.hi != b.hi ) { return a.hi < b.hi ? -1 : 1; }
    return a.lo == b.lo ? 0 : ( a.lo < b.lo ? -1 : 1 );
}
inline Status PlaneFromPoints( const Point& p0, const Point& p1, const Point& p2, Plane* key, int* orient ) {
    if ( !detail::PointBudget( p0 ) || !detail::PointBudget( p1 ) || !detail::PointBudget( p2 ) ) { return OUT_OF_RANGE; }
    const int64_t ux = p1.x - p0.x, uy = p1.y - p0.y, uz = p1.z - p0.z;
    const int64_t vx = p2.x - p0.x, vy = p2.y - p0.y, vz = p2.z - p0.z;
    // Point differences are below 2^20; cross components and this dot fit int64.
    const int64_t a = uy * vz - uz * vy, b = uz * vx - ux * vz, c = ux * vy - uy * vx;
    const I128 d = detail::Add( detail::Add( Mul( a, p0.x ), Mul( b, p0.y ) ), Mul( c, p0.z ) );
    return detail::CanonPlane( detail::FromI64( a ), detail::FromI64( b ), detail::FromI64( c ), d, key, orient );
}
inline int Side( const Plane& key, const RPoint& p ) {
    const I128 ax = Mul( key.a, p.x ), by = Mul( key.b, p.y ), cz = Mul( key.c, p.z ), dw = Mul( key.d, p.w );
    if ( detail::PlaneBudget( key ) && detail::RPointBudget( p ) ) {
        return detail::Sign( detail::Sub( detail::Add( detail::Add( ax, by ), cz ), dw ) );
    }
    return detail::Sign( detail::Sub( detail::Add( detail::Add( detail::Widen( ax ), detail::Widen( by ) ),
        detail::Widen( cz ) ), detail::Widen( dw ) ) );
}
inline Status Intersect3( const Plane& p, const Plane& q, const Plane& r, RPoint* out ) {
    if ( !detail::PlaneBudget( p ) || !detail::PlaneBudget( q ) || !detail::PlaneBudget( r ) ) { return OUT_OF_RANGE; }
    bool overflow = false;
    const I128 w = detail::Determinant( p.a, p.b, p.c, q.a, q.b, q.c, r.a, r.b, r.c, &overflow );
    if ( detail::Sign( w ) == 0 ) { return DEGENERATE; }
    const I128 x = detail::Determinant( p.d, p.b, p.c, q.d, q.b, q.c, r.d, r.b, r.c, &overflow );
    const I128 y = detail::Determinant( p.a, p.d, p.c, q.a, q.d, q.c, r.a, r.d, r.c, &overflow );
    const I128 z = detail::Determinant( p.a, p.b, p.d, q.a, q.b, q.d, r.a, r.b, r.d, &overflow );
    if ( overflow ) { return OUT_OF_RANGE; }
    return detail::CanonPoint( x, y, z, w, out );
}
inline void ToFloat( const RPoint& p, float out[3] ) {
    out[0] = detail::RoundedRatio<float, 24>( p.x, p.w );
    out[1] = detail::RoundedRatio<float, 24>( p.y, p.w );
    out[2] = detail::RoundedRatio<float, 24>( p.z, p.w );
}
inline void ToDouble( const RPoint& p, double out[3] ) {
    out[0] = detail::RoundedRatio<double, 53>( p.x, p.w );
    out[1] = detail::RoundedRatio<double, 53>( p.y, p.w );
    out[2] = detail::RoundedRatio<double, 53>( p.z, p.w );
}
inline uint32_t Crc32( uint32_t crc, const void* data, size_t bytes ) {
    const unsigned char* input = static_cast<const unsigned char*>( data );
    crc ^= UINT32_C(0xffffffff);
    for ( size_t i = 0; i < bytes; ++i ) { crc = detail::crcTable.values[( crc ^ input[i] ) & 255] ^ ( crc >> 8 ); }
    return crc ^ UINT32_C(0xffffffff);
}
inline uint32_t PlaneHash( const Plane& key ) {
    const int64_t values[4] = { key.a, key.b, key.c, key.d };
    unsigned char bytes[32];
    for ( uint32_t i = 0; i < 4; ++i ) {
        const uint64_t word = static_cast<uint64_t>( values[i] );
        for ( uint32_t j = 0; j < 8; ++j ) { bytes[8 * i + j] = static_cast<unsigned char>( ( word >> ( 8 * j ) ) & 255 ); }
    }
    return Crc32( 0, bytes, 32 );
}

} // namespace exact

#endif // EXACT_PART_C1_ARITH_H
