// ExactCore part C0 -- declarations (WP2.0). Do not edit outside TC8's rule (a change after 2C-2 goes through the director).
//
// Source: STAGES/00-CONTRACTS.md TC8 (verbatim) with the director's amendments (STAGES/01-DIRECTOR-LOG.md: 2C-2 "TC8
// amendment" OUT_OF_RANGE; 2C-0 CR0.1 P3 as coverage; 2C-5 CR5.1 P6 closed over exposed plus cell-plane faces; 2C-S R-S.1
// general bounds, R-S.2 split face roles, R-S.3 triple range), plus 2C-2 SC2.2-SC2.4 (STAGES/2C-2/00-PLAN.md section 2).
//
// Part conventions (every 2C-2 part, C0-C4 and T0-T8):
//  - an include guard EXACT_PART_<NAME>_H, the system headers it needs, then the parts it builds on, each as a line of its
//    own `#include "<part>.h"`, then the code. WP2.1 concatenates the parts in the plan's order (rev R: ExactCore.h: C0 C1 C2;
//    ExactTerrain.h: T0 T1 T2m T4 T5 T7 XSplit T3m) and drops every line `#include "<part>.h"` that names a part
//    (tests/assemble_exact.py).
//  - TC8: C++17; includes only <cstdint>, <cstddef>, <cmath>; no STL, exceptions, RTTI, allocation, globals with
//    constructors, long double or compiler extensions (no __int128); every entry point writes caller buffers; namespace
//    exact. Every function is inline, every table constexpr (SC2.2). No identifier of the core is spelled OVERFLOW: MSVC's
//    <math.h> defines that SVID macro, so the enumerator is OUT_OF_RANGE and no part may #undef it (director's log). TC4's
//    text code word "overflow" is unchanged.
//  - TUs that include the core build with FP contraction off (-ffp-contract=off; MSVC without /fp:contract), TC2.
#ifndef EXACT_PART_C0_DECLS_H
#define EXACT_PART_C0_DECLS_H

#include <cstdint>
#include <cstddef>
#include <cmath>

namespace exact {

// ---- TC8 ---------------------------------------------------------------------------------------------------------------
constexpr uint32_t EXACT_CORE_VERSION = 1;
enum Status : uint32_t { OK = 0, DEGENERATE, OUT_OF_RANGE, CAPACITY, NONCONVEX, NONCONFORMING, BADINPUT };

// Input budget (SC2.2, stated as general predicates per R-S.1; the terrain client's tighter TC1 table is in ExactTerrain.h).
// Every entry point accepts
//   Point   |x|, |y| <= 2^17 + 2^10, |z| < 2^18                       (TC1's map frame)
//   RPoint  |x|, |y|, |z| < 2^56, 1 <= w < 2^37, canonical (TC2)
//   Plane   |a|, |b|, |c| < 2^31, |d| < 2^50, canonical (TC2)
//   Triple  every coordinate of magnitude < 2^24 (float-exact; R-S.3)
// and returns OUT_OF_RANGE outside it, never an approximation. Map-frame points whose piece edges are <= 2^13 per axis (R-S.1)
// and terrain inputs under TC1 always stay inside. Products inside the budget: Side < 2^89, coordinate compares < 2^93,
// Cramer numerators < 2^115 (each of three terms < 2^113) in I128; squared edge lengths, 4x4 homogeneous determinants and
// edge x edge separating axes <= 2^210 in detail::I256.
struct I128   { uint64_t lo; int64_t hi; };            // value = hi * 2^64 + lo (two's complement)
inline I128 Mul( int64_t a, int64_t b );               // exact
inline int  Cmp( I128 a, I128 b );                     // -1, 0, +1
struct Point  { int64_t x, y, z; };
struct RPoint { int64_t x, y, z, w; };                 // TC2 canonical form: (x/w, y/w, z/w), w >= 1, gcd(x, y, z, w) = 1
struct Plane  { int64_t a, b, c, d; };                 // TC2 key: a x + b y + c z = d, gcd(|a|, |b|, |c|) = 1,
                                                       // c > 0, or c = 0 and b > 0, or c = b = 0 and a > 0
struct Triple { Point p[3]; };                         // Valve 220 text order

// p0, p1, p2 integer; key = reduced (p1 - p0) x (p2 - p0) in canonical sign, d = key . p0; orient = +1 iff the reduced cross
// product equals the key's normal (else -1). Collinear: DEGENERATE. Outside the budget: OUT_OF_RANGE.
inline Status   PlaneFromPoints( const Point& p0, const Point& p1, const Point& p2, Plane* key, int* orient );
// TC2 canonical triple (M2.2): reduced basis (u, v) of the plane lattice with |u|^2 <= |v|^2 (ties: lexicographically smaller
// u), first non-zero component of u positive, u x v = +n, and the tie rule u . v in (-|u|^2/2, |u|^2/2] (director's log);
// P0 = Q + floor(alpha + 1/2) u + floor(beta + 1/2) v at the foot F = d n / |n|^2; orient +1 -> (P0 + u, P0, P0 + v),
// orient -1 -> (P0 + v, P0, P0 + u). Non-canonical key or orient not +-1: BADINPUT; a coordinate reaching 2^24: OUT_OF_RANGE.
inline Status   CanonicalTriple( const Plane& key, int orient, Triple* out );
inline uint32_t PlaneHash( const Plane& key );         // clients intern with their own table; Crc32( 0, LE bytes of a, b, c, d )
inline int      Side( const Plane& key, const RPoint& p );    // -1, 0, +1, exact: sign( a x + b y + c z - d w )
inline Status   Intersect3( const Plane& p, const Plane& q, const Plane& r, RPoint* out );   // DEGENERATE when det = 0
// Bit-exact idPlane::FromPoints of the triple (TC2): float cross, idVec3::Normalize with InvSqrt = sqrtf( 1.0f / x ),
// FixDegenerateNormal, d = -( n . p2 ). Floor-class predictions and tests only.
inline void     EngineFloatPlane( const Triple& t, float out[4] );
inline void     ToFloat( const RPoint& p, float out[3] );     // correctly rounded (round half to even) per coordinate
inline void     ToDouble( const RPoint& p, double out[3] );   // correctly rounded (round half to even) per coordinate
inline uint32_t Crc32( uint32_t crc, const void* data, size_t bytes );   // zlib; Crc32( 0, ... ) starts

// The general split and validation API (Face, Piece, PieceSet, SplitParams, ConformingSplit, Check, Violation,
// ValidatePieces, P1-P7, FACE_TAG_CLOSING, FACE_ROLE_SPLIT) is shelved in tests/shelf/C0s_general.h (rev R, TC8 as
// amended: the shipped header is terrain-only; R3 dropped the conforming split from the production path).

// ---- SC2.3 core helpers (not for clients) ------------------------------------------------------------------------------
namespace detail {
using exact::Mul;
using exact::Cmp;

struct I256 { uint64_t w[ 4 ]; };                     // two's complement, w[ 0 ] least significant (SC2.2: four 64-bit limbs)

// I128. Add, Sub, Neg and Shl wrap modulo 2^128 (callers stay inside the budget); no function has undefined behaviour.
inline I128     FromI64( int64_t v );
inline I128     Add( I128 a, I128 b );
inline I128     Sub( I128 a, I128 b );
inline I128     Neg( I128 a );
inline int      Sign( I128 a );                       // -1, 0, +1
inline I128     MulI64( I128 a, int64_t b, bool* overflow );   // exact a * b; sets *overflow (never clears it) if it leaves I128
inline I128     Shl( I128 a, uint32_t s );            // s < 128
inline I128     Shr( I128 a, uint32_t s );            // s < 128, arithmetic: floor( a / 2^s )
inline I128     DivFloor( I128 n, I128 d );           // floor( n / d ); d != 0 and not ( n = -2^127, d = -1 )
inline I128     Gcd( I128 a, I128 b );                // >= 0, Gcd( 0, 0 ) = 0; |a|, |b| < 2^127
inline bool     FitsI64( I128 a );

// I256 (schoolbook).
inline I256     Mul( I128 a, I128 b );                // exact
inline I256     Add( I256 a, I256 b );                // wraps modulo 2^256
inline I256     Sub( I256 a, I256 b );                // wraps modulo 2^256
inline int      Cmp( I256 a, I256 b );                // -1, 0, +1
inline int      Sign( I256 a );                       // -1, 0, +1
inline I256     DivFloor( I256 n, I256 d );           // floor( n / d ); d != 0 and not ( n = -2^255, d = -1 )
inline I256     Widen( I128 a );                      // WP2.0 addition: sign extension
inline bool     Narrow( I256 a, I128* out );          // WP2.0 addition: false (out untouched) when a does not fit I128

// int64.
inline uint64_t AbsU64( int64_t v );                  // WP2.0 addition: |v|, exact for INT64_MIN
inline uint64_t Gcd64( uint64_t a, uint64_t b );      // Gcd64( 0, 0 ) = 0

// Canonical forms (TC2).
// Key of a x + b y + c z = d: divide by g = gcd(|a|, |b|, |c|), canonical sign; *orient (may be null) = +1 when the key equals
// (a, b, c, d) / g, -1 when it is its negation. (a, b, c) = 0: DEGENERATE; g does not divide d (no integer point): BADINPUT;
// key outside the budget: OUT_OF_RANGE.
inline Status   CanonPlane( I128 a, I128 b, I128 c, I128 d, Plane* key, int* orient );
// (x/w, y/w, z/w) divided by gcd(x, y, z, w), w made positive. w = 0: DEGENERATE; outside the RPoint budget: OUT_OF_RANGE.
inline Status   CanonPoint( I128 x, I128 y, I128 z, I128 w, RPoint* out );
// -1, 0, +1 of p[ axis ] / p.w against q[ axis ] / q.w (axis 0 = x, 1 = y, 2 = z), cross-multiplied; w >= 1.
inline int      CmpCoord( const RPoint& p, const RPoint& q, int axis );
// The plane F(h, w) f - F(f, w) h (F = a x + b y + c z - d) through f cap h and the integer point w, canonicalized (orient
// dropped). Zero plane (w on f and h both, or f = h): DEGENERATE; w outside the Point budget or key outside it: OUT_OF_RANGE.
inline Status   Pencil( const Plane& f, const Plane& h, const Point& w, Plane* out );
// Line key: dir = the primitive integer direction with first non-zero component positive; (x, y, z, w) = the canonical
// rational point (gcd 1, w > 0) where the line meets the coordinate plane normal to its dominant axis (largest |dir|, ties
// to the lowest axis), so that coordinate is 0. Two collinear segments have equal keys. p = q: DEGENERATE; dir outside
// int64: OUT_OF_RANGE.
struct LineKey  { int64_t dir[ 3 ]; I128 x, y, z, w; };
inline Status   MakeLineKey( const RPoint& p, const RPoint& q, LineKey* out );
inline int      CmpLineKey( const LineKey& a, const LineKey& b );   // total order: dir[ 0 .. 2 ], x, y, z, w; 0 iff the same line

} // namespace detail

} // namespace exact

#endif // EXACT_PART_C0_DECLS_H
