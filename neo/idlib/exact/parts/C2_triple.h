// ExactCore part C2 -- canonical lattice triples and the engine float plane (M2.2).
#ifndef EXACT_PART_C2_TRIPLE_H
#define EXACT_PART_C2_TRIPLE_H

#include <cstdint>
#include <cstddef>
#include <cmath>
#include "C0_decls.h"
#include "C1_arith.h"

namespace exact {
namespace detail {

// All narrowing below has a mathematical bound at its call site. It is not a
// fallible range check: only the public Plane and final coordinate budgets fail.
inline I128 TripleLow128( I256 a ) { return { a.w[0], SignedLimb( a.w[1] ) }; }
inline int64_t TripleLow64( I256 a ) { return SignedLimb( a.w[0] ); }
inline I256 TripleNeg( I256 a ) { return Sub( I256{}, a ); }
inline I256 TripleDot( const Point& a, const Point& b ) {
    // Every component is below 2^63; each product fits I128, their sum I256.
    return Add( Add( Widen( exact::Mul( a.x, b.x ) ), Widen( exact::Mul( a.y, b.y ) ) ),
        Widen( exact::Mul( a.z, b.z ) ) );
}
inline Point TripleNegPoint( const Point& p ) { return { -p.x, -p.y, -p.z }; }
inline bool TripleFirstNegative( const Point& p ) {
    return ( p.x != 0 ? p.x : ( p.y != 0 ? p.y : p.z ) ) < 0;
}
inline bool TripleLexLess( const Point& a, const Point& b ) {
    return a.x != b.x ? a.x < b.x : ( a.y != b.y ? a.y < b.y : a.z < b.z );
}

inline int64_t TripleBezout( int64_t a, int64_t b, int64_t* s, int64_t* t ) {
    // |a|, |b| < 2^31. Euclidean remainders and coefficient magnitudes stay
    // <= max(|a|,|b|); even the unreduced q*coefficient is below 2^62, and
    // its subtraction below 2^63. The caller excludes a=b=0.
    int64_t r0 = static_cast<int64_t>( AbsU64( a ) ), r1 = static_cast<int64_t>( AbsU64( b ) );
    int64_t s0 = 1, s1 = 0, t0 = 0, t1 = 1;
    while ( r1 != 0 ) {
        const int64_t q = r0 / r1;
        const int64_t r2 = r0 - q * r1, s2 = s0 - q * s1, t2 = t0 - q * t1;
        r0 = r1; r1 = r2; s0 = s1; s1 = s2; t0 = t1; t1 = t2;
    }
    *s = a < 0 ? -s0 : s0;
    *t = b < 0 ? -t0 : t0;
    return r0;
}

inline int64_t TripleShear( I256 dot, I256 norm ) {
    // ceil(dot/norm - 1/2), retaining the positive half-boundary. During
    // reduction |v| < 2^63, |u| >= 1, so the quotient fits int64.
    return TripleLow64( TripleNeg( DivFloor( Sub( norm, Add( dot, dot ) ), Add( norm, norm ) ) ) );
}
inline Point TripleSubtractMultiple( const Point& v, int64_t m, const Point& u ) {
    // |m|, |u_i| < 2^63; products and subtractions fit I128. Gauss reduction
    // never increases the largest norm (<2^63), hence final components fit.
    return { SignedLimb( Sub( FromI64( v.x ), exact::Mul( m, u.x ) ).lo ),
        SignedLimb( Sub( FromI64( v.y ), exact::Mul( m, u.y ) ).lo ),
        SignedLimb( Sub( FromI64( v.z ), exact::Mul( m, u.z ) ).lo ) };
}

inline void TripleBasis( const Plane& key, Point* outU, Point* outV, Point* outE ) {
    Point u, v, e;
    if ( key.a == 0 && key.b == 0 ) {
        u = { 1, 0, 0 }; v = { 0, 1, 0 }; e = { 0, 0, 1 };
    } else {
        int64_t s, t, r, z;
        const int64_t g = TripleBezout( key.a, key.b, &s, &t );
        TripleBezout( g, key.c, &r, &z );
        // Bezout coefficients <2^31: products <2^62. These give u x v=n
        // and n.e=1. Initial Euclidean norms <2^63 (squares <2^126).
        u = { key.b / g, -key.a / g, 0 };
        v = { s * key.c, t * key.c, -g };
        e = { s * r, t * r, z };
    }
    for ( ;; ) {
        I256 a = TripleDot( u, u ), b = TripleDot( v, v );
        if ( Cmp( a, b ) > 0 ) { const Point w = u; u = v; v = w; a = b; }
        const int64_t m = TripleShear( TripleDot( u, v ), a );
        if ( m == 0 ) { break; }
        v = TripleSubtractMultiple( v, m, u );
    }

    // Put A=|u|², B=|v|², D=u.v, N=|n|²<3*2^62. Reducedness gives
    // N=AB-D² >= 3AB/4, hence A<2^32 and B<2^64. Components <2^32;
    // sums/differences below 2^33. Every shortest vector is among these four
    // directions (and their negatives). Each companion preserves a basis.
    const Point candidates[4] = { u, v, { u.x + v.x, u.y + v.y, u.z + v.z },
        { u.x - v.x, u.y - v.y, u.z - v.z } };
    const Point companions[4] = { v, u, v, v };
    const I256 shortest = TripleDot( u, u );
    Point best = TripleFirstNegative( u ) ? TripleNegPoint( u ) : u;
    Point companion = v;
    for ( int i = 1; i < 4; ++i ) {
        Point p = candidates[i];
        if ( Cmp( TripleDot( p, p ), shortest ) != 0 ) { continue; }
        if ( TripleFirstNegative( p ) ) { p = TripleNegPoint( p ); }
        if ( TripleLexLess( p, best ) ) { best = p; companion = companions[i]; }
    }
    u = best; v = companion;
    // Cross terms <2^65, and the result is exactly +/-n. The last nonzero
    // coordinate of a canonical n is positive, so its sign decides orientation.
    const I128 cross = key.c != 0 ? Sub( exact::Mul( u.x, v.y ), exact::Mul( u.y, v.x ) ) :
        ( key.b != 0 ? Sub( exact::Mul( u.z, v.x ), exact::Mul( u.x, v.z ) ) :
          Sub( exact::Mul( u.y, v.z ), exact::Mul( u.z, v.y ) ) );
    if ( Sign( cross ) < 0 ) { v = TripleNegPoint( v ); }
    v = TripleSubtractMultiple( v, TripleShear( TripleDot( u, v ), shortest ), u );
    *outU = u; *outV = v; *outE = e;
}

inline void TripleProjection( const Point& e, const Point& u, const Point& v,
                              I256* alpha, I256* beta ) {
    // Here |e_i|<2^62, |u_i|,|v_i|<2^32. All dot sums <2^96 and Gram
    // entries <2^64 fit I128; products and differences are below 2^161.
    const I128 eu = TripleLow128( TripleDot( e, u ) ), ev = TripleLow128( TripleDot( e, v ) );
    const I128 a = TripleLow128( TripleDot( u, u ) ), b = TripleLow128( TripleDot( v, v ) );
    const I128 dot = TripleLow128( TripleDot( u, v ) );
    *alpha = Sub( Mul( eu, b ), Mul( ev, dot ) );
    *beta = Sub( Mul( ev, a ), Mul( eu, dot ) );
}
inline I256 TripleRound( I256 numerator, I256 denominator ) {
    // floor(n/d+1/2); twice the largest numerator here is below 2^162.
    return DivFloor( Add( Add( numerator, numerator ), denominator ), Add( denominator, denominator ) );
}
inline Point TripleReduceOrigin( const Point& e, const Point& u, const Point& v, I256 n2 ) {
    I256 alpha, beta;
    TripleProjection( e, u, v, &alpha, &beta );
    // Dual basis lengths <=2/(sqrt(3)|u|), and |e|<2^63: rounded
    // coefficients <2^64, fitting I128. Each product below is <2^96.
    const I128 ru = TripleLow128( TripleRound( alpha, n2 ) );
    const I128 rv = TripleLow128( TripleRound( beta, n2 ) );
    // e' = n/N + residual_u*u + residual_v*v, both residuals in [-1/2,1/2).
    // Thus |e'| <= 1+(|u|+|v|)/2 <2^33, so final narrowing is exact.
    return { TripleLow64( Sub( Sub( Widen( FromI64( e.x ) ), Mul( ru, FromI64( u.x ) ) ), Mul( rv, FromI64( v.x ) ) ) ),
        TripleLow64( Sub( Sub( Widen( FromI64( e.y ) ), Mul( ru, FromI64( u.y ) ) ), Mul( rv, FromI64( v.y ) ) ) ),
        TripleLow64( Sub( Sub( Widen( FromI64( e.z ) ), Mul( ru, FromI64( u.z ) ) ), Mul( rv, FromI64( v.z ) ) ) ) };
}

inline float TripleFloatAdd( float a, float b ) { volatile float r = a + b; return r; }
inline float TripleFloatSub( float a, float b ) { volatile float r = a - b; return r; }
inline float TripleFloatMul( float a, float b ) { volatile float r = a * b; return r; }
inline float TripleFloatDiv( float a, float b ) { volatile float r = a / b; return r; }

inline void TripleFixNormal( float& x, float& y, float& z ) {
    // rbdoom-p2b-s1/neo/idlib/math/Vector.h:644-740, identical branch order.
    if ( x == 0.0f ) {
        if ( y == 0.0f ) {
            if ( z > 0.0f ) { if ( z != 1.0f ) { z = 1.0f; return; } }
            else { if ( z != -1.0f ) { z = -1.0f; return; } }
            return;
        } else if ( z == 0.0f ) {
            if ( y > 0.0f ) { if ( y != 1.0f ) { y = 1.0f; return; } }
            else { if ( y != -1.0f ) { y = -1.0f; return; } }
            return;
        }
    } else if ( y == 0.0f ) {
        if ( z == 0.0f ) {
            if ( x > 0.0f ) { if ( x != 1.0f ) { x = 1.0f; return; } }
            else { if ( x != -1.0f ) { x = -1.0f; return; } }
            return;
        }
    }
    if ( std::fabs( x ) == 1.0f ) {
        if ( y != 0.0f || z != 0.0f ) { y = z = 0.0f; return; }
        return;
    } else if ( std::fabs( y ) == 1.0f ) {
        if ( x != 0.0f || z != 0.0f ) { x = z = 0.0f; return; }
        return;
    } else if ( std::fabs( z ) == 1.0f ) {
        if ( x != 0.0f || y != 0.0f ) { x = y = 0.0f; return; }
        return;
    }
}

} // namespace detail

inline Status CanonicalTriple( const Plane& key, int orient, Triple* out ) {
    if ( orient != 1 && orient != -1 ) { return BADINPUT; }
    const uint64_t g = detail::Gcd64( detail::Gcd64( detail::AbsU64( key.a ), detail::AbsU64( key.b ) ),
        detail::AbsU64( key.c ) );
    if ( g != 1 || !( key.c > 0 || ( key.c == 0 && ( key.b > 0 || ( key.b == 0 && key.a > 0 ) ) ) ) ) {
        return BADINPUT;
    }
    if ( !detail::PlaneBudget( key ) ) { return OUT_OF_RANGE; }
    Point u, v, e;
    detail::TripleBasis( key, &u, &v, &e );
    const Point n = { key.a, key.b, key.c };
    const detail::I256 n2 = detail::TripleDot( n, n );
    e = detail::TripleReduceOrigin( e, u, v, n2 );
    detail::I256 alpha, beta;
    detail::TripleProjection( e, u, v, &alpha, &beta );
    // After reducing e, |alpha|,|beta| <= N/2 <2^63. Scaling by |d|<2^50
    // gives <2^113, and rounding coefficients of -d*alpha/N gives <2^50.
    const detail::I256 da = detail::Mul( detail::TripleLow128( alpha ), detail::FromI64( -key.d ) );
    const detail::I256 db = detail::Mul( detail::TripleLow128( beta ), detail::FromI64( -key.d ) );
    const int64_t ru = detail::TripleLow64( detail::TripleRound( da, n2 ) );
    const int64_t rv = detail::TripleLow64( detail::TripleRound( db, n2 ) );
    // Q=d*e and both corrections are <2^83, summed in I128. Their result
    // P0=F+delta_u*u+delta_v*v has |delta|<=1/2 and |F|<=|d|, hence
    // |P0|<2^51. Adding basis components <2^32 still stays below 2^52.
    const Point p = {
        detail::SignedLimb( detail::Add( detail::Add( Mul( key.d, e.x ), Mul( ru, u.x ) ), Mul( rv, v.x ) ).lo ),
        detail::SignedLimb( detail::Add( detail::Add( Mul( key.d, e.y ), Mul( ru, u.y ) ), Mul( rv, v.y ) ).lo ),
        detail::SignedLimb( detail::Add( detail::Add( Mul( key.d, e.z ), Mul( ru, u.z ) ), Mul( rv, v.z ) ).lo ) };
    Triple result = {{ { p.x + u.x, p.y + u.y, p.z + u.z }, p, { p.x + v.x, p.y + v.y, p.z + v.z } }};
    if ( orient == -1 ) { const Point swap = result.p[0]; result.p[0] = result.p[2]; result.p[2] = swap; }
    for ( int i = 0; i < 3; ++i ) {
        if ( detail::AbsU64( result.p[i].x ) >= ( UINT64_C(1) << 24 ) ||
             detail::AbsU64( result.p[i].y ) >= ( UINT64_C(1) << 24 ) ||
             detail::AbsU64( result.p[i].z ) >= ( UINT64_C(1) << 24 ) ) { return OUT_OF_RANGE; }
    }
    *out = result;
    return OK;
}

inline void EngineFloatPlane( const Triple& t, float out[4] ) {
    // Plane.h:325-334, Vector.h:515-523,763-766,795-804. Volatile stores
    // explicitly round every arithmetic operation to binary32 and prevent FMA.
    const float px = static_cast<float>( t.p[1].x ), py = static_cast<float>( t.p[1].y ), pz = static_cast<float>( t.p[1].z );
    const float ux = detail::TripleFloatSub( static_cast<float>( t.p[0].x ), px );
    const float uy = detail::TripleFloatSub( static_cast<float>( t.p[0].y ), py );
    const float uz = detail::TripleFloatSub( static_cast<float>( t.p[0].z ), pz );
    const float vx = detail::TripleFloatSub( static_cast<float>( t.p[2].x ), px );
    const float vy = detail::TripleFloatSub( static_cast<float>( t.p[2].y ), py );
    const float vz = detail::TripleFloatSub( static_cast<float>( t.p[2].z ), pz );
    float x = detail::TripleFloatSub( detail::TripleFloatMul( uy, vz ), detail::TripleFloatMul( uz, vy ) );
    float y = detail::TripleFloatSub( detail::TripleFloatMul( uz, vx ), detail::TripleFloatMul( ux, vz ) );
    float z = detail::TripleFloatSub( detail::TripleFloatMul( ux, vy ), detail::TripleFloatMul( uy, vx ) );
    const float sqr = detail::TripleFloatAdd( detail::TripleFloatAdd( detail::TripleFloatMul( x, x ),
        detail::TripleFloatMul( y, y ) ), detail::TripleFloatMul( z, z ) );
    // Math.h:527-531; Math.cpp:50-52. std::sqrt(float) is the sqrtf overload.
    volatile float inv = sqr > 0x1p-126f ? std::sqrt( detail::TripleFloatDiv( 1.0f, sqr ) ) : 1e30f;
    x = detail::TripleFloatMul( x, inv ); y = detail::TripleFloatMul( y, inv ); z = detail::TripleFloatMul( z, inv );
    const float length = detail::TripleFloatMul( inv, sqr );
    // Plane.h:285-299: fixing runs even when length is zero. In that case
    // FromPoints leaves d unassigned; the replica's explicit convention is +0.
    detail::TripleFixNormal( x, y, z );
    const float d = length == 0.0f ? 0.0f : -detail::TripleFloatAdd(
        detail::TripleFloatAdd( detail::TripleFloatMul( x, px ), detail::TripleFloatMul( y, py ) ),
        detail::TripleFloatMul( z, pz ) );
    out[0] = x; out[1] = y; out[2] = z; out[3] = d;
}

} // namespace exact

#endif // EXACT_PART_C2_TRIPLE_H
